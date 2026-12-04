# 05 · Database Storage II（日志结构存储与页内布局）

> CMU 15-445/645 · Fall 2025 · Lecture #05 · 2025-09-10
> 官方：[slides](https://15445.courses.cs.cmu.edu/fall2025/slides/05-storage2.pdf) · [notes](https://15445.courses.cs.cmu.edu/fall2025/notes/05-storage2.pdf) · [video](https://www.youtube.com/watch?v=2_sTdS4h-bY)
> 本地原文：`raw/text/notes-clean/05.txt` → 逐字重排；字幕 `raw/text/transcript-clean/05.txt`

**一句话**：槽页假设能原地改写；一旦底层只能追加（HDFS、Colossus、对象存储），就要换成 memtable → SSTable → compaction 的日志结构——随机写变顺序写，代价是写放大、读放大、空间放大三笔账同时背上。

## 1. 问题从哪来

tuple-oriented 用 RID 定位：page directory 找页、读进 buffer pool、slot array 找偏移。读要跨三层，真正的问题是**更新**：放得下就原地覆盖，放不下就标记删除、另处插入。三种损耗：

- **碎片**：slot array 从前向后长、tuple 从后向前长，两者对不齐，页中间留下用不掉的空隙。
- **无用 I/O**：改 8 字节也要读整页（8 KB 或 16 KB），非易失存储是块寻址。
- **随机 I/O**：一次改 20 条 tuple，最坏分布在 20 个页上，就要跳 20 次。

HDFS、Colossus、S3 Express 只允许创建新对象和追加，连「覆盖页里某个字节」都不存在。

## 2. 核心机制

### 2.1 buffer pool 的三个补丁

前提：**DBMS 知道查询计划，OS 不知道**。

- **multiple buffer pools**：按 database/表/页类型拆池，减少 LRU 元数据争用；页到池用 object id（控制细、有开销）或 `hash(page_id) % n`。
- **pre-fetching**：按计划预取下一批页。索引扫描取的是「逻辑上的下一个叶子页」，未必物理相邻。
- **scan sharing**：第二个查询挂到已有游标、扫完再补前段。它复用扫描过程而非结果。DB2、MSSQL、Teradata、Postgres 支持，Oracle 只对相同查询生效。

### 2.2 写路径：memtable → SSTable

日志结构只认 `PUT(key, tuple)` 与 `DELETE(key)`；逻辑上的「改」就是再 PUT 一次。每条日志带 key、操作类型、tuple 内容。

写先进 **memtable**（B+Tree、skip list、trie 都行），内存里可原地改，同一 key 改 100 次只留最后一次。满了就 **flush**：扫叶子层、按 key 排序、顺序写出 **SSTable**，fsync，换新 memtable。SSTable **不可变**：读不用加 latch，也匹配只支持 PUT 的对象存储。

```
 应用写入                 内存                 磁盘（只追加）
 PUT(k101,a2) ─┐     +--------------+      L0: [a..m] [e..t] [b..q]   ← 区间可重叠
 DEL(k103)   ──┼───► |  MemTable    | 满   L1: [a..f] [g..m] [n..z]   ← 同层不重叠
 PUT(k102,b1) ─┘     | k → (op,val) | ───► L2: [a..z]（更大、更旧）
                     +--------------+ flush
```

真实系统会先写 WAL 再改 memtable，否则崩溃会丢未 flush 的数据；第 21 讲展开。

### 2.3 读路径：从新到旧

先查 memtable，命中即返回；否则按**新 → 旧**扫 SSTable。L0 是 flush 产物、区间重叠，最坏全查；L1 以下同层不重叠，每层最多一个候选；文件内有序，二分。

**SummaryTable** 记每个文件的 min/max key 和每层一个 filter（如 Bloom）。filter 只有假阳性，所以只能省 I/O。

```cpp
// 找到第一个版本就停：越新的层越靠前
std::optional<Tuple> Get(const Key& k) {
  if (auto v = memtable_.Get(k)) return v->IsDelete() ? std::nullopt : v->tuple;
  for (auto& level : levels_) {                 // level[0] 最新
    for (auto& f : level) {                     // L0 内按时间新→旧
      if (!f.MayContain(k)) continue;           // min/max + Bloom
      if (auto v = f.BinarySearch(k))           // 文件内有序
        return v->IsDelete() ? std::nullopt : v->tuple;
    }
  }
  return std::nullopt;
}
```

`DELETE` 写 tombstone。读到它必须**立即返回不存在**，否则会读到已删除的旧值。

### 2.4 compaction

后台用 sort-merge 把多个 SSTable 合成一个，每 key 只留最新版本：两个游标从文件头开始，key 小的直接输出；相等时留较新文件的那条；tombstone 在确认更下层没有旧版本时才可以丢弃。

- **leveled**：分层，每层有大小上限；L0 可重叠，L1 以下必须不重叠。合并要切开目标层的重叠区间，可能整层重写（字幕例子：L1 有 10 GB，一次 compaction 读 10 GB、写 10 GB）。读放大低，写放大高。
- **universal**：只有一个层，按时间排；总大小超阈值或重叠区间太多时合并相邻 run。写放大低，但同层重叠，读、空间放大高，适合只关心最近数据的时序负载。

### 2.5 index-organized storage

第三条路改「谁是主体」：表就是索引，tuple 直接当索引的 value。页内仍像槽页，但头部是按 key 排序的 **key → offset array**。查找是「走树 + 叶子内二分 + 取 tuple」，省掉第二次查找；代价是维护树平衡，见第 08 讲。

## 3. 对比与权衡

- **写放大 W** = 实际写盘字节 / 逻辑写入字节。flush 算一次，之后每下沉一层再重写一次。
- **读放大 R** = 一次点查触达的 SSTable 数。下界是 L0 文件数 + 层数。
- **空间放大 S** = 磁盘占用 / 逻辑数据量，来自旧版本和 tombstone。

它们互相交换：memtable 调大 → W 降，但内存占用与恢复时间升；leveled → S、R 低，W 高；universal → W 低，S、R 高。硬约束是 **tombstone 必须活到最底层**，否则老值会「复活」，S 因此有下界。

| 维度 | tuple-oriented（槽页 + heap） | index-organized（聚簇 B+Tree） | log-structured（LSM） |
|---|---|---|---|
| 点查 | 索引 → RID → 页 → slot，两次查找 | 一次树遍历，叶子即数据 | memtable + 多层 SSTable |
| 范围扫描 | 索引扫 + 大量随机回表 | 叶子链表顺序扫，最优 | 每层都扫，L0 可能多文件 |
| 写一条 | 读整页原地改，可能页分裂 | 读整页，维护树平衡 | 追加日志，顺序写 |
| 空间放大 | 低（页内碎片） | 中（填充率约 70%） | 高（旧版本 + tombstone） |
| 并发读 | 需页 latch | 需树 latch（第 10 讲） | SSTable 不可变，几乎无锁 |
| 什么时候选它 | 通用 OLTP、更新频繁、要二级索引 | 主键点查/范围扫为主，想省回表 | 写吞吐优先、只追加存储、时序数据 |

| compaction | 读放大 | 写放大 | 空间放大 | 什么时候选它 |
|---|---|---|---|---|
| leveled | 低（每层至多一个文件） | 高（可能整层重写） | 低 | 读多写少、要稳定尾延迟、数据长期保留 |
| universal | 高（L0 区间重叠） | 低 | 高 | 写多读少、只查最近数据（时序、日志） |

## 4. 关键数字

- SSTable 两条不变量：文件内有序、不可变；L0 可重叠，L1 以下不可重叠。
- LSM 论文 1996 年发表；作者 O'Neil 也是 LRU-K 的作者，两个想法都是「额外元数据换 I/O」。
- 一次改 20 条 tuple，最坏跳 20 个页（notes 原例）。
- 读放大的最坏值 ≈ L0 文件数 + 层数；filter 只减少常数项。
- RocksDB 默认 leveled，也支持 universal；它是 LevelDB 的 fork，第一处改动是去掉 mmap、换回自己的 buffer pool。
- memtable 容量是工程参数（RocksDB 叫 `write_buffer_size`），默认值随版本变。

## 5. 工程视角

- **RocksDB / LevelDB**：WAL → memtable（skip list）→ immutable memtable → L0 → compaction。看每层文件数与 compaction pending；写 P99 抖动而 CPU 不高，通常是 compaction 抢磁盘带宽。调参先加 `write_buffer_size`、`max_write_buffer_number`，再动 `max_bytes_for_level_base`；先改层数往往把写放大推得更糟。
- **InnoDB**：不是 LSM，是 index-organized。主键叶子就是行数据，二级索引叶子存主键值，所以按二级索引 `select *` 要查两棵树——「回表」的来源。16 KB 页、聚簇索引、二级索引隐含主键互相牵连。
- **PostgreSQL**：heap + 独立索引，没有聚簇索引（`CLUSTER` 只重排一次）。更新写新版本、索引指向新 RID，旧版本留给 vacuum——症状是「索引没问题，表在膨胀」。
- **SQLite**：默认 `rowid` 表就是 index-organized，`rowid` 是隐藏主键。
- **可执行的一条**：磁盘占用长期高于逻辑数据量时，先查 tombstone 保留策略和最底层 compaction 是否跟得上，别先怀疑压缩算法。

## 6. 常见误区

1. **「LSM 写快，写多就该用」** → 快只在顺序写这一段；compaction 持续吃 I/O 和 CPU，写入越猛读延迟越抖。
2. **「删除就是释放空间」** → 只写 tombstone，空间要等它沉到最底层，大批删除后磁盘不降反升。
3. **「memtable 越大越好」** → 写放大降了，但重启重放更久、block cache 变小。
4. **「Bloom filter 能证明 key 不存在」** → 只有假阳性：「可能存在」仍要读，「不存在」才能跳过。
5. **「index-organized 一定更快」** → 少一次查找，但写要维护树平衡；二级索引存主键，主键越长索引越大。

## 7. 自测

**Q1**：为什么 L0 允许区间重叠，L1 以下不允许？
<details>答案：L0 是 memtable 直接 flush 的，只保证单文件有序，不同时间的文件必然重叠；L1+ 是 compaction 输出，合并时切开了重叠区间。所以 L0 要全查，L1+ 每层只查一个文件。</details>

**Q2**：`PUT` 之后，这个 key 的旧版本何时真正消失？
<details>答案：包含它的那层被 compaction 合并、新文件落盘且元数据切换之后。恢复要处理「半完成 compaction」。</details>

**Q3**：memtable 容量翻倍，W/R/S 怎么变？
<details>答案：W 降（flush 变少，同 key 多次修改先在内存合并）；R 略降（L0 文件变少）；S 短期略降。代价是内存与恢复时间上升。</details>

**Q4**：leveled 与 universal 的写放大差异来自哪一步？
<details>答案：leveled 为保证下层不重叠，可能重写目标层大部分文件；universal 只合并相邻 run，代价是同层重叠、读要查更多文件。</details>

**Q5**：读到 tombstone 为什么不能继续往旧层找？
<details>答案：会读到删除前的旧值，让删除失效。只有 compaction 确认更下层没有旧版本时，tombstone 才能丢。</details>

**Q6**：index-organized 省掉的是哪次 I/O？
<details>答案：省掉「索引叶子给 RID，再按 RID 去 heap 页取 tuple」的第二次查找。但叶子更大，分裂合并要搬数据。</details>

**Q7**：为什么 scan sharing 不是结果缓存？
<details>答案：复用的是扫描过程（已读进池的页、游标位置），不是查询结果；谓词和聚合仍要自己算，只是不必重新开扫。</details>

## 8. 与其它讲的关系

- 依赖：[第 03 讲](03-database-storage-1.md) 的 page / slotted page / RID，[第 04 讲](04-memory-management.md) 的 buffer pool 与替换策略。
- 被谁用：第 06 讲推广到列存与压缩；第 08 讲的 B+Tree 是 index-organized 的具体实现；第 10 讲讲树的并发；第 21、22 讲补 WAL 与恢复。
- 对照：Project #1 实现 buffer pool（§2.1 的优化都建立在它之上）；Project #2 实现 B+Tree（§2.5 的结构）。课程没有 LSM 作业。

## 9. 术语速查

- `memtable` — 内存有序表 — 承接写入，可原地改，满后 flush。
- `SSTable` — 有序字符串表 — 按 key 排序、不可变。
- `compaction` — 合并 — sort-merge，只留最新版本。
- `leveled compaction` — 分层合并 — L1+ 不重叠。
- `universal compaction` — 通用合并 — 单层按大小/重叠触发，写低。
- `tombstone` — 墓碑 — 删除标记，最底层才消失。
- `write / read / space amplification` — 写/读/空间放大 — 逻辑写与物理写之比、一次点查读的文件数、磁盘与逻辑数据之比。
- `SummaryTable` — 摘要表 — 每文件 min/max key + 每层 key filter。
