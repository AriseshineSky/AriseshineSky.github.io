# 21 · Database Logging（数据库日志与预写日志）

> CMU 15-445/645 · Fall 2025 · Lecture #21 · 2025-11-17
> 官方：[slides](https://15445.courses.cs.cmu.edu/fall2025/slides/21-logging.pdf) · [notes](https://15445.courses.cs.cmu.edu/fall2025/notes/21-logging.pdf) · [video](https://www.youtube.com/watch?v=CedEy54pe3g)
> 本地原文：`raw/text/notes-clean/21.txt` → 逐字重排；字幕 `raw/text/transcript-clean/21.txt`

**一句话**：恢复要同时兑现「说了提交就一定在盘上」和「中止了不许留痕」，分别由 redo 与 undo 完成；WAL 用「日志先于数据页 + STEAL + NO-FORCE」把随机写换成顺序写，代价是恢复变成重放。

## 1. 问题从哪来

T1 在 buffer pool 里把 A 从 1 改成 2，COMMIT，DBMS 回了「成功」。此时 A 只活在 DRAM 那一页里，断电后磁盘上还是 1。commit 不是内部记账，而是对外承诺：从它返回那刻起数据必须扛得住掉电。恢复因此要维持两条不变量：已告知提交的修改崩溃后必须还在（durability），中止事务的修改不许留在盘上（atomicity）。

原语只有两个：UNDO（撤销未完成/已中止事务的影响）与 REDO（重放已提交事务的影响）；组合方式由 buffer pool 的两个策略决定。

朴素方案一：提交时把该事务改过的页立刻刷盘，且从不写出未提交的页（NO-STEAL + FORCE）。不需要 undo 也不需要 redo，恢复「什么都不做」。前提很硬：**一个事务的写集必须全部装得下内存**。同页混着 T1（未提交）与 T2（要提交）时更尴尬：要么等 T1，要么复制一份页只写 T2 的改动。

朴素方案二：不写日志，靠「影子副本 + 指针切换」保证原子性。

## 2. 核心机制

### 2.1 STEAL 与 FORCE

STEAL 问「能不能把未提交事务改过的脏页换出、覆盖磁盘上最近一次已提交版本」；FORCE 问「提交返回前是否必须把脏页都刷盘」。两个开关决定恢复要动用哪些原语（见第 3 节）。只有 NO-STEAL + FORCE 与 STEAL + NO-FORCE 值得实现：前者恢复最简单，后者运行最快。

### 2.2 Shadow Paging 与 Journal File

shadow paging 维护两份页表：master 只含已提交数据，shadow 承接未提交修改；读事务走 master，写事务只在 shadow 上 copy-on-write，提交时原子切换 root 指针。

```
        DB root（单页，可原子覆盖）
          |
   +------+------+
   |             |
 master       shadow        <- 提交只改 root 指针
 page table   page table
```

恢复时 UNDO 是丢掉 shadow，REDO 不需要；多页修改也获得「一次原子写全部生效」。代价是拷贝页表贵（只复制被改叶子的路径）、提交要随机写 root + 页表 + 脏页、COW 造成碎片、多写者要页级锁或 group commit——所以 LMDB 只允许一个写事务。

SQLite 2010 年前的 rollback mode：改页前把**原始页**拷进 journal，恢复时无条件盖回；所以它允许 STEAL，代价是单写者、提交仍为随机写。

### 2.3 WAL：把随机写换成顺序写

规则只有一句：**日志记录必须先于对应的数据页到达稳定存储**。

```
append:  <T1 BEGIN> <T1,A,1,2> <T1,B,5,9> <T1 COMMIT>   -> log buffer
                                                          | group commit / 写满
                                                          v
                                                     WAL on disk
apply:   A=2, B=9 in buffer pool  --（可延迟、可换出）-->  data pages
```

三条协议：先把日志追加到 log buffer 再改页；页落盘前其 `pageLSN` 必须 ≤ `flushedLSN`，否则先刷日志（要写进 buffer pool 的换出路径）；提交返回前必须刷到 COMMIT 为止。

每次提交都 fsync 会把吞吐钉在千级 TPS，于是有 **group commit**：提交请求等一小段固定窗口（课堂举例毫秒级），把多个事务的日志合成一次顺序写、一次 fsync。

四个水位线把「谁在盘上」变成可比较的数字：

| 名字 | 位置 | 含义 |
|---|---|---|
| `flushedLSN` | 内存 | 已落盘的最后一条日志 |
| `pageLSN` | 页头 | 最后一次修改该页的日志 |
| `recLSN` | 脏页表 | 该页变脏的第一条日志 |
| `lastLSN` | 事务表 | 该事务最新一条日志 |

`pageLSN ≤ flushedLSN` 时页可安全换出；第 22 讲用它判断 redo 该不该重放。

### 2.4 日志粒度

```
UPDATE foo SET val = XYZ WHERE id = 1;

physical:       <T1, Table=X, Page=99, Offset=1024, Before=ABC, After=XYZ>
logical:        <T1, Query="UPDATE foo SET val=XYZ WHERE id=1">
physiological:  <T1, Table=X, Page=99, Slot=1, Before=ABC, After=XYZ>
```

logical 最小，一条 UPDATE 改十亿行也只写一条，但要求重放可复现：`now()`、`random()` 要给出与当初相同的值，并发顺序也得还原，原本跑一小时的查询恢复时还得再跑一小时。physical 最笨重，改一字节也要一条。physiological 折中：定位到页 + slot 但不规定页内偏移，页因此可被整理，绝大多数系统选它。

### 2.5 Checkpoint 与抖动

日志会无限增长；跑十年没做过 checkpoint 的库，恢复就得读十年日志。checkpoint 把脏页刷盘并在日志里留下起点，同时服务日志截断与恢复时间。

最朴素的是 **sharp / blocking checkpoint**：暂停新事务、等活跃事务结束、刷日志与脏页、写 `<CHECKPOINT>` 并刷盘、恢复执行。一致性没得挑：此前提交的事务直接忽略，之后提交的要 redo，之后没提交的要 undo。

抖动三个来源：**停顿与脏页量成正比**；**一次刷空缓存**，常用页被刷出去，紧接着一批查询全 miss；**频率两难**，太频繁则反复刷同一批页（写放大）并每次制造 IO 脉冲，太稀疏则单次停顿更长、恢复更慢。三者叠加即周期性 latency 尖刺加吞吐下坠。

缓解都是把脉冲摊平：改用 fuzzy checkpoint（事务不停，用 BEGIN/END 两条日志带 ATT/DPT 快照，见第 22 讲）、限制刷脏速率并拉长到间隔、按「累计写了多少 WAL」触发。

## 3. 对比与权衡

| 方案 | 运行时写 IO | 恢复 | 内存要求 | 实现复杂度 | 什么时候选它 |
|---|---|---|---|---|---|
| NO-STEAL + FORCE | 提交随机写全部脏页，最慢 | 无需 undo/redo，最快 | 写集放得下 | 最低 | 教学、嵌入式小库、写集小 |
| Shadow Paging | 提交随机写 root + 页表 + 脏页 | 丢 shadow 即可 | 需页表副本 | 中 | 读多写少、要瞬间恢复、单写者 |
| Journal File | 改页前多一次顺序写 | 盖回原页 | 低 | 低 | 单写者嵌入式 |
| WAL | 追加顺序写 + 提交 fsync | 重放日志，较慢 | 低 | 高 | 通用 OLTP，默认答案 |

| STEAL | FORCE | 需要 undo | 需要 redo | 什么时候选它 |
|---|---|---|---|---|
| 否 | 是 | 否 | 否 | 想清楚代价后仍要「零恢复时间」 |
| 否 | 否 | 否 | 是 | 不许换出脏页，但提交不刷页 |
| 是 | 是 | 是 | 否 | 大 buffer pool、提交必须落盘（少见） |
| 是 | 否 | 是 | 是 | WAL 标准配置，运行时最快 |

## 4. 关键数字

- 页大小：课堂以 **4KB / 8KB** 为例；硬件通常只保证 **4KB** 原子写。
- 值得实现的组合：**2** 种。
- 日志粒度：**3** 种。
- 一条 update 日志至少 **4** 类字段：事务 ID、对象 ID、before、after。
- group commit 窗口：课堂举例**毫秒级**；「事务往返 50ms 内算好」是经验值。

## 5. 工程视角

- **PostgreSQL**（参数名属工程背景）：`wal_level` 定日志详细度；`synchronous_commit` 控制提交是否等本地 fsync（`off` 就是有窗口的持久）；`full_page_writes` 让 checkpoint 后首次修改某页时把整页写进 WAL，用写放大换「页内撕裂无法重放」的保险。checkpoint 由 `checkpoint_timeout` 与 `max_wal_size` 触发。
- **抖动看哪里**：`pg_stat_bgwriter` 中 `checkpoints_req`（被 WAL 量逼出来的）远多于 `checkpoints_timed`，说明 `max_wal_size` 太小；`buffers_checkpoint` 占多数说明刷页几乎全靠 checkpoint，而非后台 `buffers_clean`。
- **InnoDB 的 redo 是环形文件**：写满必须推进 checkpoint，容量看 `innodb_redo_log_capacity`；太小会让检查点追着写，被迫压缩 `log sequence number` 与 `last checkpoint at` 的差距。`innodb_flush_log_at_trx_commit=1` 才是每次提交都 fsync。
- **LSM 仍需要 WAL**：MemTable 在内存不持久，刷成 SSTable 后才能截断日志；CDC 也是同一份日志的副产物，所以 `wal_level` 一改，下游工具行为就变。
- 建议：先量「提交等 fsync 的占比」与「checkpoint 期间 IO 队列深度」；抖动来自一次刷太多页时，调 `checkpoint_completion_target` 比换硬件有效。

## 6. 常见误区

1. **「用了 WAL 就不丢已提交事务」** → 只有 COMMIT 记录 fsync 成功才算数；`synchronous_commit=off` 之类都留了窗口。
2. **「日志和数据页一起刷就行」** → 顺序单向：日志可先于数据页，反之不行。
3. **「Shadow paging 不用恢复所以更好」** → 成本挪到提交路径（随机写 + 页表拷贝 + 碎片）。
4. **「logical 日志更小所以更好」** → 它要求重放确定性，且重放等于重跑查询。
5. **「checkpoint 越频繁越安全」** → 更频繁只带来更多重复写与停顿。

## 7. 自测

**Q1**：STEAL 打开后为什么必须 undo？
<details>答案：未提交脏页可能已覆盖磁盘上已提交版本，只能靠 before value 改回。</details>

**Q2**：NO-STEAL + FORCE 为何要求写集放得下内存？
<details>答案：提交前不许写出未提交脏页，改过的页必须同时驻留 buffer pool。</details>

**Q3**：`pageLSN > flushedLSN` 意味着什么？
<details>答案：该页最后一次修改的日志还在内存；换出前必须先刷日志到至少 pageLSN。</details>

**Q4**：group commit 优化哪段延迟？
<details>答案：把 N 个事务的日志合成一次顺序写 + 一次 fsync，摊薄成本，代价是排队。</details>

**Q5**：physiological 为什么成主流？
<details>答案：按页 + slot 定位，重放不依赖页内偏移，页可被整理。</details>

**Q6**：sharp checkpoint 为何造成抖动？
<details>答案：它暂停事务并集中刷脏页，制造 IO 脉冲又清空缓存；频繁写放大，稀疏则恢复更慢。</details>

## 8. 与其它讲的关系

- 依赖：[第 04 讲](04-memory-management.md) 的 buffer pool 与换出策略（STEAL 改的就是换出条件）、[第 20 讲](20-mvcc.md) 的 MVCC（旧版本省掉 before value）。
- 被谁用：[第 22 讲](22-crash-recovery.md) 把 LSN、checkpoint、日志格式拼成 ARIES；[第 23 讲](23-distributed-databases-1.md) 的复制本质是把 WAL 发给别的节点；[第 24 讲](24-distributed-databases-2.md) 的 2PC 要把决策写进日志。
- 对照：Project #1 的 buffer pool 要做 WAL，必须能查 `pageLSN` 才能决定某页能否换出。

## 9. 术语速查

- `WAL` — 预写日志 — 日志先落盘，数据页后落盘。
- `STEAL / NO-STEAL` — 窃取 / 不窃取 — 能否换出脏页。
- `FORCE / NO-FORCE` — 强制 / 非强制 — 提交时是否必须刷脏页。
- `UNDO / REDO` — 撤销 / 重做 — 保证原子性 / 保证持久性。
- `LSN` — 日志序号 — 日志的单调递增地址；`pageLSN` 记在页头。
- `checkpoint` — 检查点 — 限定恢复要回看多远的日志。
