# 22 · Database Recovery（ARIES 崩溃恢复）

> CMU 15-445/645 · Fall 2025 · Lecture #22 · 2025-11-19
> 官方：[slides](https://15445.courses.cs.cmu.edu/fall2025/slides/22-recovery.pdf) · [notes](https://15445.courses.cs.cmu.edu/fall2025/notes/22-recovery.pdf) · [video](https://www.youtube.com/watch?v=X2jc4qalNy0)
> 本地原文：`raw/text/notes-clean/22.txt` → 逐字重排；字幕 `raw/text/transcript-clean/22.txt`

**一句话**：ARIES 用 analysis → redo → undo 三趟扫描把数据库恢复到崩溃瞬间，再回滚没提交的事务；LSN 族、ATT/DPT、CLR 让「重放历史」幂等、「撤销」可重放，于是恢复中再崩还能接着做。

## 1. 问题从哪来

第 21 讲的 WAL 只保证日志里有足够信息，没回答怎么用。崩溃现场是残缺的：一部分脏页落了盘、一部分没有；日志尾部可能是半条记录；ATT 与 DPT 随断电消失；还可能有一批 undo 做到一半。

最朴素的做法是「从日志开头重放，再把没提交的撤掉」，三个坑立刻暴露：

- **撤销会作用在错误的状态上**。undo 的语义是「把新值改回旧值」，假设那条修改已生效；若某页的修改没落盘、页上还是更早的值，撤销就会覆盖别人的合法修改。
- **不知道哪些页已经落盘**。日志里没有「这页刷过了」的记录，只能现场看页头。
- **undo 不幂等**。像「把 slot 标成空闲」这类操作重复执行会破坏结构；恢复中再崩就不知道撤到哪。

ARIES 是 IBM 1990 年代初为 DB2 做的方案，三条原则对应三个坑：WAL（STEAL + NO-FORCE）、redo 时**重复历史**、undo 时**也写日志**（CLR）。

## 2. 核心机制

### 2.1 LSN 与正常执行

每条日志有全局唯一、单调递增的 LSN，表示修改生效的物理顺序；事务时间戳表示逻辑顺序，两者不是一回事。

| 名字 | 位置 | 含义 |
|---|---|---|
| `flushedLSN` | 内存 | 已落盘的最后一条日志 |
| `pageLSN` | 页头 | 最后一次修改该页的日志 |
| `recLSN` | 脏页表 | 该页变脏的第一条日志 |
| `lastLSN` | 事务表 | 该事务最新一条日志 |
| `MasterRecord` | 磁盘 | 最近一次成功 checkpoint 的起点 |

提交：写 `<COMMIT>` → 刷到该记录 → 回应用「已提交」；随后补 `<TXN-END>` 表示此事务不会再有日志，它不必立刻刷盘。中止：写 `<ABORT>` → 沿 `prevLSN` 反向撤销，每撤一条写一条 CLR → 写 `<TXN-END>`。中止可立刻回应用，但**撤销期间不释放锁**，否则别人会改掉你正要恢复原值的记录。`prevLSN` 不是正确性必需而是性能必需：它把同一事务的日志串成链表。

### 2.2 CLR：让撤销可重放

CLR（compensation log record，补偿日志记录）字段与 update 相同，外加 `undoNextLSN`（下一条待撤销的 LSN）。三条语义：永不被 undo；redo 时照常重放；写它不必等刷盘。

它是「恢复中再崩」的答案：重启后 redo 会重放已写的 CLR（页上就是补偿后的值），再从 `undoNextLSN` 继续撤。没有 CLR 既不知道撤到哪，重复撤销还会破坏页结构。

### 2.3 ATT、DPT 与 Fuzzy Checkpoint

ATT 每事务一行：`transactionId`、`status`（Running / Committing / Undo Candidate）、`lastLSN`；见到 `<TXN-END>` 才删除。DPT 每脏页一行：`recLSN`，即该页变脏的第一条日志，不管修改来自运行中、已提交还是已中止事务。两表都在内存，必须被 checkpoint 持久化。

sharp checkpoint 要停世界，ARIES 用 **fuzzy**：事务照跑，只多记两条日志。

```
      ... <CHECKPOINT-BEGIN> ... <CHECKPOINT-END> ... crash
               |                        |
        拍 ATT+DPT 快照          把快照塞进这条记录
               |                        |
         MasterRecord = BEGIN 的 LSN
```

`BEGIN` 写下时拍快照，此后才开始的事务不进这份 ATT；`END` 携带快照；完成后 MasterRecord 指向 BEGIN 的 LSN，恢复从这里切入。代价是 checkpoint 期间有的页刷了、有的没刷、有的刷完又被改脏，所以恢复必须靠 `recLSN` 与 `pageLSN` 现场判断，不能假设「checkpoint 之后的修改都没落盘」。

### 2.4 Analysis：重建现场

从 MasterRecord 指向的 `BEGIN` 向后扫：见到 `TXN-END` 就从事务表删除；其他记录且事务不在表里，加入 ATT 并把状态记为 **UNDO**；见到 `COMMIT` 改状态；见到 update 且页不在 DPT，加入并把 `recLSN` 设成这条记录的 LSN。

扫完得到两个结论：ATT 里仍是 UNDO 的是 loser，必须回滚；DPT 里的页可能没落盘，必须检查。

### 2.5 Redo：重复历史

从 DPT 中最小的 `recLSN` 起向后扫，跳过三种情况：页不在 DPT；页在 DPT 但记录的 LSN 小于该页 `recLSN`；页的 `pageLSN` ≥ 该 LSN（这条要把页读回内存才知道）。否则重新应用，并把该页 `pageLSN` 设为该 LSN。redo 不写新日志、不强制刷盘；扫完给所有 COMMIT 状态事务补 `TXN-END`。

为什么必须重复历史，连已中止事务的修改也要重放？因为 undo 建立在「页上就是崩溃瞬间状态」之上。只有把全部修改（含 CLR）按原顺序重放一遍，这个前提才成立；否则撤销一条 update 时页上可能还是更早的版本，撤销会把后续合法修改一起抹掉。

### 2.6 Undo：回滚 loser

取 ATT 中所有 UNDO 状态事务里**最大的 lastLSN**，处理它，再取下一个最大值——全局仍是逆 LSN 顺序。每撤一条 update 写一条 CLR，`undoNextLSN` 指向该事务更早的记录；撤到 `BEGIN` 就补 `TXN-END`。全部完成后刷日志，才允许接受新事务。

恢复中再崩很干净：analysis 只读，重跑；redo 幂等（`pageLSN` 挡住重复应用），重跑；undo 有 CLR 与 `undoNextLSN`，重启后重放 CLR 再接着撤，不会 double-undo。

## 3. 对比与权衡

| 维度 | Shadow Paging | WAL + ARIES |
|---|---|---|
| 运行时写 | 随机写 root + 页表 + 脏页 | 追加顺序写日志 |
| 提交延迟 | 高（刷页表与脏页） | 低（刷到 COMMIT） |
| 崩溃后动作 | 丢 shadow，几乎零工作 | 三趟扫描，恢复慢 |
| 恢复中再崩 | 无此问题 | 靠 CLR + undoNextLSN 续做 |
| 什么时候选它 | 单写者、要瞬时恢复、写入不密集 | 通用 OLTP，默认答案 |

| 方案 | 停世界吗 | 需要记录什么 | 什么时候选它 |
|---|---|---|---|
| sharp / blocking | 停，等活跃事务结束 | 一条 `<CHECKPOINT>` | 教学、极简实现、能接受停顿 |
| 稍好的 blocking | 短暂暂停 | ATT + DPT 快照 | 停顿可量化、实现简单 |
| fuzzy | 不停 | BEGIN/END 两条 + 快照 | 生产系统，ARIES 的标准做法 |

## 4. 关键数字

- 三阶段：analysis / redo / undo，共 **3** 趟日志扫描。
- LSN 族 **5** 个：`flushedLSN`、`pageLSN`、`recLSN`、`lastLSN`、`MasterRecord`。
- redo 跳过条件 **3** 条，只有第三条需要把页读回内存。
- CLR 多一个字段 `undoNextLSN`，且永不被 undo。
- 原始论文 1992 年发表；各系统细节有差异，三阶段与 CLR 是共同骨架。

## 5. 工程视角

- **InnoDB**：redo 是「物理到页、页内逻辑」的记录，undo 是逻辑反向操作，分工正是 ARIES 的形态。恢复先 redo（从 checkpoint 的 LSN 起），再 undo 未提交事务；undo 本身也写 undo 记录，相当于 CLR。`innodb_force_recovery` 是分级跳过某些阶段强行启动的逃生阀。redo 修不了半页写坏，所以还有 doublewrite buffer。
- **PostgreSQL**：redo 从 checkpoint 记录的 redo 点开始；`full_page_writes` 让 checkpoint 后首次修改某页时把整页镜像写进 WAL，否则页内撕裂无法用字节级 redo 修好——这是它比教科书 ARIES 更啰嗦的地方。
- **恢复时间口径**：大致由「checkpoint 间隔 × 写入速率」决定，落成参数就是 `max_wal_size` 与 `checkpoint_timeout`。想让 RTO 变小，先把 checkpoint 间隔压下来，而不是先换 SSD。
- **线上症状**：启动日志里 redo 起点与终点相距很远、`pg_wal` 异常大、反复 crash-restart，通常说明 checkpoint 间隔过长或写入尖峰撑爆了 WAL。
- 建议：把崩溃恢复耗时当 SLA 测（kill -9 后计时），并确认 `fsync` 没关——关掉后不是恢复慢，而是页级损坏、恢复不了。

## 6. 常见误区

1. **「先 undo 再 redo 更快」** → 顺序反了会让撤销作用在未重放的状态上，破坏已提交数据。
2. **「CLR 只是审计日志」** → 它是恢复可续做的唯一依据，且必须被 redo 重放。
3. **「fuzzy checkpoint 完全不暂停」** → 仍要短暂拍 ATT/DPT 快照并写 BEGIN/END。
4. **「redo 可跳过已中止事务的修改」** → 必须重放，否则历史不完整，undo 的前提不成立。
5. **「shadow paging 没有恢复所以更好」** → 成本在提交路径，写密集不可行。

## 7. 自测

**Q1**：为什么 undo 必须在 redo 之后？
<details>答案：undo 假设页上就是崩溃瞬间状态；重放历史后前提才成立，否则撤销会覆盖合法值。</details>

**Q2**：redo 的三个跳过条件各省掉什么开销？
<details>答案：页不在 DPT、或记录 LSN 小于 recLSN，都可跳过不读页；只有 pageLSN 判断要读回页。</details>

**Q3**：CLR 里的 `undoNextLSN` 有什么用？
<details>答案：指向同一事务下一条待撤销记录，恢复中断后据此续做，不必重扫整条事务链。</details>

**Q4**：ATT 里为何会有已提交的事务？
<details>答案：提交只写 COMMIT，`TXN-END` 可能还没写；见到它之前仍占一行，状态为 COMMIT。</details>

**Q5**：fuzzy checkpoint 的 ATT 快照为何能漏掉新事务？
<details>答案：快照只描述 BEGIN 那一刻；之后开始的事务会在 analysis 扫日志时重新发现。</details>

**Q6**：恢复中再崩，三阶段各自怎么办？
<details>答案：analysis 只读重跑；redo 幂等重跑；undo 靠 CLR 续做。</details>

## 8. 与其它讲的关系

- 依赖：[第 21 讲](21-write-ahead-logging.md) 的 WAL、STEAL + NO-FORCE、LSN 与 checkpoint、[第 18 讲](18-two-phase-locking.md) 的锁（撤销期间不释放）。
- 被谁用：[第 23 讲](23-distributed-databases-1.md) 的复制把日志搬到别的节点重放；[第 24 讲](24-distributed-databases-2.md) 的 2PC 把 prepare/commit 决策写进同一套日志。
- 对照：Project #4 的事务管理器要能回滚，就必须有与 CLR 等价的东西——否则回滚本身不可重入。

## 9. 术语速查

- `ARIES` — 工业界恢复算法 — analysis → redo → undo。
- `ATT / DPT` — 活动事务表 / 脏页表 — 恢复要重建的两张表。
- `recLSN` — 页变脏的第一条日志 — redo 起点由它决定。
- `repeat history` — 重复历史 — 连中止事务的修改也重放。
- `CLR` — 补偿日志记录 — 撤销动作的日志，永不被 undo。
- `undoNextLSN` — 下一条待撤销记录 — 让 undo 可中断续做。
- `fuzzy checkpoint` — 模糊检查点 — 不停事务，靠快照恢复现场。
