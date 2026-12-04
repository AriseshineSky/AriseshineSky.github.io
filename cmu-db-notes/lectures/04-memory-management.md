# 04 · Memory Management（Buffer Pool，内存与缓冲池管理）

> CMU 15-445/645 · Fall 2025 · Lecture #04 · 2025-09-08
> 官方：[slides](https://15445.courses.cs.cmu.edu/fall2025/slides/04-bufferpool.pdf) · [notes](https://15445.courses.cs.cmu.edu/fall2025/notes/04-bufferpool.pdf) · [video](https://www.youtube.com/watch?v=8-2yv4z0VZc)
> 本地原文：`raw/text/notes-clean/04.txt` → 逐字重排；字幕 `raw/text/transcript-clean/04.txt`

**一句话**：buffer pool 是 DBMS 在用户态自己实现的页缓存，靠 page table + dirty flag + pin count + 替换策略，把「数据比内存大」伪装成「数据都在内存」。它同时决定 spatial control（页在磁盘上放哪）与 temporal control（何时读入、何时写回）。

## 1. 问题从哪来

第 03 讲把数据切成 page，但没说 page 怎么进出内存。数据库远大于内存，必须有组件负责搬运，并让上层「看起来」数据都在内存——上层只拿到指针，不关心它来自哪里。

要优化的只有两件事：**spatial control**（页在磁盘上的位置，常一起访问的页应相邻，预取才有意义）与 **temporal control**（何时进内存、何时写回）。这就是 buffer pool manager 的职责。

## 2. 核心机制

### 2.1 结构与语义

buffer pool 是一块提前分配的大内存，切成固定大小的 frame 数组，每个 frame 装一页。请求某页时先查它在不在某个 frame，不在就从磁盘读进空闲 frame。

它是 **write-back cache**：修改只写内存并置脏位，不立刻下盘；相对的是 write-through（每次修改立即下盘）。write-back 是性能来源，也是崩溃一致性问题（WAL、checkpoint）的来源。

```
Execution Engine
     |  GetPage(page_id) -> Page*
     v
+---------------------------+       +--------------------------+
| Page Table (hash)         |       | Buffer Pool (frames)     |
| page_id -> frame, meta    | ----> | frame0: page7 d=1 pin=2  |
+---------------------------+       | frame1: page3 d=0 pin=0  |
     ^                              | frame2: (empty)          |
     |                              +--------------------------+
Page Directory (on disk)                    |  read/write
page_id -> (file, offset)                   v
                                      Database Files
```

内存不只给 tuple：排序/连接缓冲、查询缓存、日志缓冲、字典缓存都要内存，它们不一定由 buffer pool 支撑，可直接 `malloc`；理想是启动时一次要够。

### 2.2 三样元数据与两级保护

- **page table**：内存哈希表，page_id → frame；页在池中的顺序与磁盘无关，这层间接必需，用 latch 保护。
- **dirty flag**：被修改过就置位，换出前必须先写回。
- **pin / reference counter**：正在访问该页的线程数，访问前 `+1`、用完 `-1`；**pin > 0 禁止换出**，但不阻止其他事务并发访问（那是 lock 的事）。池满且全被 pin 时只能报 out-of-memory。

latch 保护内部数据结构的短临界区，**不需要回滚**；lock 保护逻辑内容，持有到事务结束，**必须可回滚**。page table 是 page_id → 内存 frame，重启失效；page directory 是 page_id → 磁盘文件位置，**必须持久化**。

### 2.3 为什么不用 OS 的页缓存

`mmap` 看似能省掉整个 BPM。notes 给四条反对理由：OS 可在任意时刻刷脏页，破坏事务安全；DBMS 不知道哪些页在内存，page fault 阻塞线程；访问可能触发 `SIGBUS`；OS 内部结构竞争与 TLB shootdown。DBMS 能做得更好的是按正确顺序刷脏页、专用预取、更好的替换策略、线程调度；`madvise/mlock/msync` 只能局部修补。

### 2.4 替换策略

换出谁是核心权衡：正确、准确、快、元数据少。

**LRU**（1965）记最后访问时间戳，换出最老的；要维护有序结构，每次访问都更新。**CLOCK**（1969）是近似：每页一个 reference bit，访问置 1；指针扫环，遇 1 清 0，遇 0 换出，指针位置保留。

```
evict():
  loop:
    p = frames[hand]; hand = (hand + 1) % N
    if p.pin > 0: continue        # 钉住，跳过
    if p.ref == 1: p.ref = 0; continue
    if p.dirty: write_back(p)     # 慢路径
    return p
```

两者都怕 **sequential flooding**：一次顺序扫描把「只读一次」的页灌满池子，挤掉热页。OLAP 下最近用过的页往往最该被换出，与 LRU 假设相反。

**LFU**（1971）换出访问次数最少的，能识别长期热门，但忽略时间、旧计数会压住新页。**LRU-K**（1993）记最近 K 次访问时间戳，用第 K 次的间隔预测下次访问，并配 ghost cache 记住刚换出的页。MySQL 的近似更便宜：一条链表两个入口，新页插 old 区头部，二次访问才晋升 young 区，换出取 old 区尾部——扫描页停在 old 区。**ARC**（2003，IBM）用 T1/T2 两个列表加 B1/B2 ghost，参数 p 控制比例；DB2、PostgreSQL、ZFS 有实现。

另两条工程手段：**per-query localization**（给大查询分配有限 ring buffer）与 **priority hints**（执行器告诉 BPM 哪些页重要）。

### 2.5 脏页、IO 调度与四个优化

换出干净页是 fast path，脏页是 slow path（先写回）。为避开这个代价，DBMS 做 **background writing**（定期提前刷脏页并清脏位），且**脏页必须在日志落盘之后才能写回**（WAL 规则，第 16 讲展开）。

OS 会重排、批量 IO 以最大化带宽，但不知道哪个请求更重要。DBMS 自己维护队列，按顺序 vs 随机、关键路径 vs 后台、表/索引/日志、事务信息、SLA 排优先级；多数系统用 `O_DIRECT` 绕过 OS page cache，避免一页存两份、两套替换策略打架（PostgreSQL 例外）。`fsync` 的坑：Linux 上因 EIO 失败会把脏页标为 clean，再调一次就返回成功。

四个优化：**multiple buffer pools**（按 object id 或 `hash(page_id) % n` 分池，降 latch 争用）；**prefetch**（按计划提前读扫描要用的页）；**scan sharing**（多查询共享游标，DB2/MSSQL/Teradata/PostgreSQL 支持，Oracle 只对相同查询）；**buffer pool bypass**（顺序扫描不把页放进池，Informix 叫 light scans）。

## 3. 对比与权衡

| 策略 | 元数据开销 | 抗扫描污染 | 实现复杂度 | 什么时候选它 |
|---|---|---|---|---|
| LRU | 时间戳 + 有序结构 | 差，一次扫描即冲干净 | 低 | 单查询、局部性强的嵌入式场景 |
| CLOCK | 每页 1 bit + 指针 | 差，与 LRU 同类 | 低 | 通用默认，PostgreSQL clock sweep |
| LFU | 每页计数器 | 好（只读一次的页计数低） | 中 | 频率稳定、几乎无扫描的缓存 |
| LRU-K | K 个时间戳 + ghost cache | 好，能识别一次性读 | 高 | 混合负载，可接受额外内存 |
| ARC | 两列表 + 两 ghost + p | 好，自适应 | 高 | 读写比例会漂移的通用系统 |

## 4. 关键数字

- LRU 1965、CLOCK 1969、LFU 1971、LRU-K 1993、ARC 2003（slides 标注的提出年份）。
- pin count > 0 的页禁止换出；池满且全被 pin 时抛 out-of-memory。
- 池大小、命中率阈值、MySQL old 区比例本讲原文未展开，属部署调参。

## 5. 工程视角

**PostgreSQL 用 clock sweep，看 `pg_stat_database`**：

```sql
SELECT blks_hit, blks_read,
       round(blks_hit * 100.0 / nullif(blks_hit + blks_read, 0), 4) AS hit_pct
FROM pg_stat_database WHERE datname = current_database();
```

`blks_hit / (blks_hit + blks_read)` 长期低于 99% 说明池子相对工作集太小，或有大范围扫描在冲刷。`pg_buffercache` 可逐页看 `relfilenode`、`usagecount` 与 `isdirty`。

**顺序扫描污染有专门对策**。PostgreSQL 对大表顺序扫描用小 ring buffer（`BAS_BULKREAD`，默认 256 KB，notes 未给），扫描页很快被复用而不挤占全池；VACUUM 也有独立 ring。典型症状：报表 SQL 跑完后 OLTP 的 p99 抖动、`blks_read` 飙升。

**MySQL 用参数暴露两段 LRU**：`innodb_buffer_pool_size` 定池大小，`innodb_buffer_pool_instances` 分池，`innodb_old_blocks_pct` 控制 old 区占比（默认值原文未给）；扫描页只在 old 区流转，即 notes 的近似 LRU-K。

**脏页写回要看 checkpoint 而非只看命中率**。写入速率超过磁盘能力时 checkpoint 会被迫同步刷脏页，表现为周期性 IO 尖峰。看 `pg_stat_bgwriter` 的 `buffers_checkpoint`、`buffers_clean`、`maxwritten_clean`：后者持续增长说明 background writer 一轮写页数被上限截断。

可执行建议：先量工作集再调池。用 `pg_buffercache` 统计 `count(*)` 与 `sum(isdirty)` 对比 `shared_buffers`；命中率尚可但读延迟高时，先查大扫描与缺失索引。

## 6. 常见误区

1. **「buffer pool 越大越好」** → 超过工作集后命中率不再上升，反而让 checkpoint 一次刷更多脏页，恢复时间变长。
2. **「命中率高就没有 IO 问题」** → 脏页比例高时写回与 checkpoint 仍造成停顿；读命中与写放大要分开看。
3. **「pin 住页等于锁住行」** → pin 只防换出，其他事务仍可并发读写同一页；一致性靠 lock/MVCC。
4. **「脏页可以直接丢弃」** → 必须先写回，且必须在日志落盘之后，否则崩溃后无法恢复。
5. **「顺序扫描只是慢一点」** → 它会把池子冲刷干净，连带拖慢其他查询，二级效应通常比扫描本身更贵。

## 7. 自测

**Q1. spatial control 与 temporal control 分别优化什么？**

<details>
答案：前者决定页在磁盘上的位置，让常一起访问的页相邻以利预取；后者决定何时读入、写回，目标是减少读盘停顿。
</details>

**Q2. 为什么是 write-back 而不是 write-through？**

<details>
答案：每次修改都下盘会让写延迟等于磁盘延迟，且同一页反复写；write-back 合并多次修改为一次写回，代价是必须用 dirty flag 与 WAL 保证一致性。
</details>

**Q3. pin count 与 dirty flag 各自阻止什么？**

<details>
答案：pin > 0 阻止换出（有人正拿指针），不阻止并发访问；dirty flag 不阻止换出，但要求换出前先写回。
</details>

**Q4. 什么是 sequential flooding？为什么 LRU 在 OLAP 下失效？**

<details>
答案：顺序扫描把大量只读一次的页灌进池子，挤掉热页。LRU 假设「最近访问过的最可能再被访问」，而扫描页恰恰不会再被用。
</details>

**Q5. CLOCK 相比 LRU 省了什么？代价是什么？**

<details>
答案：省掉每页时间戳与有序链表，只用 1 bit 加指针，均摊 O(1)。代价是精度下降：只知道「上次扫过以来是否被访问」，不知道先后顺序。
</details>

**Q6. 为什么多数 DBMS 用 O_DIRECT？**

<details>
答案：避免一页在 DBMS 池与 OS 缓存各存一份、两套替换策略冲突，并完全控制刷盘顺序与预取。
</details>

## 8. 与其它讲的关系

- **依赖**：第 03 讲的 page 与 page ID 是搬运单位，page table 的 key 就是 page ID。
- **被谁用**：第 05-07 讲的 heap file 与 B+Tree 每次访问节点都要 pin/unpin；第 09-10 讲的 executor 的 IO 代价就是未命中次数；第 15-16 讲的 WAL 规则约束脏页写回顺序。
- **对照**：Project #1 要实现 `BufferPoolManager`、`Page`、`FrameHeader`、`LRUKReplacer`，对应本讲的 frame 数组、page table、pin/dirty 与 LRU-K。

## 9. 术语速查

- `buffer pool` — 缓冲池 — 用户态分配的页缓存，由 frame 数组组成。
- `frame` — 帧 — 池中装一页的槽位，与 page 一一对应。
- `page table` — 页表 — page_id 到内存 frame 的映射，纯内存。
- `page directory` — 页目录 — page_id 到磁盘文件位置的映射，需持久化。
- `dirty flag` — 脏位 — 页被修改过，换出前必须写回。
- `pin count` — 引用计数 — 大于 0 时禁止换出。
- `latch` — 闩 — 保护内部结构的短临界区锁，不需要回滚。
- `sequential flooding` — 顺序扫描污染 — 一次性读的页冲掉热页。
- `LRU-K` — — 用第 K 次访问间隔预测下次访问，配 ghost cache。
- `ARC` — 自适应替换缓存 — 用 T1/T2 与 ghost 列表自适应 recency 与 frequency。
- `O_DIRECT` — 直接 IO — 绕过 OS page cache，由 DBMS 自己管缓存。
