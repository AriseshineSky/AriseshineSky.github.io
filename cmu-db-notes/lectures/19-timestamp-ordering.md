# 19 · Timestamp Ordering（时间戳排序）

> CMU 15-445/645 · Fall 2025 · Lecture #19 · 2025-11-10
> 官方：[slides](https://15445.courses.cs.cmu.edu/fall2025/slides/19-timestampordering.pdf) · [notes](https://15445.courses.cs.cmu.edu/fall2025/notes/19-timestampordering.pdf) · [video](https://www.youtube.com/watch?v=risHwKeWbBM)
> 本地原文：`raw/text/notes-clean/19.txt` → 逐字重排；字幕 `raw/text/transcript-clean/19.txt`

**一句话**：时间戳排序不靠锁，用单调递增的时间戳给事务定序，读写时校验对象上的 R-TS/W-TS，冲突就中止；OCC 把校验推到提交前，用私有工作区换锁等待，代价是浪费留到最后一刻。

## 1. 问题从哪来

2PL 假设事务会冲突，先加锁；但多数事务很短、访问集不相交，加解锁本身成了纯开销。于是换个假设——**冲突稀少**，先让大家跑，冲突在访问或提交时再发现。

T/O 用时间戳决定串行顺序：每个事务 `Ti` 拿到唯一、单调递增的 `TS(Ti)`；若 `TS(Ti) < TS(Tj)`，调度必须等价于 `Ti` 在 `Tj` 之前执行的串行顺序。对象头里因此多出两类字段：最后读它的最大时间戳 `R-TS`、最后写它的时间戳 `W-TS`。

时间戳可来自系统时钟（用 UTC 避免回拨）、逻辑计数器（溢出与分布式难同步）或两者混合。PostgreSQL 的事务 ID 是 32 位，会回绕，必须专门处理。

## 2. 核心机制

### 2.1 基本 T/O：读写各一条校验规则

Fall 2025 notes 只写 OCC；下面这套读写校验是经典教材内容，属同族前置定义，notes 未展开。

```
Read(X):
  if TS(Ti) < W-TS(X):        # 想读的值已被更年轻的事务写过
      abort(Ti)
  else:
      R-TS(X) = max(R-TS(X), TS(Ti))
      return X

Write(X):
  if TS(Ti) < R-TS(X):        # 更年轻的事务已经读过旧值
      abort(Ti)
  if TS(Ti) < W-TS(X):        # 更年轻的事务已经写过
      abort(Ti)               # 或按 Thomas Rule 忽略这次写
  else:
      W-TS(X) = TS(Ti)
      write X
```

直觉都是「不能穿越到未来」：读不能读到比自己的新版本，写不能覆盖已被更年轻事务读过的值。代价是冲突即中止重启。

### 2.2 Thomas Write Rule：过期写直接丢弃

`TS(Ti) < W-TS(X)` 意味着更年轻的事务已写过 X，它的值才是最终值；`Ti` 这次写会被覆盖，属**过期写**。Thomas 规则不中止，而是**忽略**：

```
if TS(Ti) < W-TS(X):
    ignore Write(X)      # 不 abort，也不改 W-TS
```

这提高并发，但产生**视图可串行化而非冲突可串行化**的调度：`Ti → Tj` 的边仍在，只是 `Ti` 的写被丢掉，最终读值与某串行序一致。它只对盲写安全。

### 2.3 OCC 三阶段

OCC（optimistic concurrency control）给每个事务一个**私有工作区**：

1. **Read phase**：读到的元组复制进工作区，写只改工作区；要可重复读就连读也复制。记录 read set / write set。
2. **Validation phase**：提交时分配时间戳，检查读写集冲突，通过才允许安装。
3. **Write phase**：把工作区改动原子写回全局库并打写时间戳；失败则中止重启。

工作区里的写记为 `∞`，表示「改了但未提交」。

```
时刻   T1                         T2                    全局 A
 t1    BEGIN, R(A)=123                                 A=123, W-TS=0
 t2                               BEGIN, R(A)=123
 t3                               VALIDATE -> TS=1
 t4                               WRITE（无写）COMMIT     A=123
 t5    W(A)=456（工作区, W-TS=∞）
 t6    R(A)=456（读自己的工作区）
 t7    VALIDATE -> TS=2
 t8    WRITE, COMMIT                                    A=456, W-TS=2
```

物理上 T1 先开始，逻辑上 T2 先提交、拿更小时间戳，串行序是 T2 → T1；时间戳在校验阶段才分配，正是为了允许重排。

### 2.4 校验：向前看还是向后看

设提交事务为 `Ti`，`TS(Ti) < TS(Tj)` 时必须满足三者之一：

1. `Ti` 的写阶段在 `Tj` 的读阶段开始前完成——纯串行。
2. `Ti` 的写阶段在 `Tj` 的写阶段前完成，且 `WriteSet(Ti) ∩ ReadSet(Tj) = ∅`——`Tj` 没读过我要改的。
3. `Ti` 的读阶段在 `Tj` 的读阶段结束前完成，且两个写集、写集与读集的交集都为空。

**Forward validation** 检查尚未提交的活跃事务，未校验者时间戳为 `∞`，所以提交者一定更「老」。**Backward validation** 检查本事务开始后已提交的事务，同样三条；它更常见，因为对方的读写集不再变化。

校验与写回可串行（全局 latch），也可按 key 字典序并行。OCC 的痛点：私有工作区要**整元组复制**、校验/写是瓶颈、中止发生在做完所有工作之后。

### 2.5 幻读与索引锁

一旦有插入/删除，范围扫描就会出问题：

```
T1: BEGIN
T1: SELECT COUNT(*) FROM people WHERE status='paid';   -- 99
T2: BEGIN; INSERT INTO people VALUES (101,'DJCache','paid'); COMMIT;
T1: SELECT COUNT(*) FROM people WHERE status='paid';   -- 100
T1: COMMIT
```

T1 第一次只锁住已存在的 99 条，锁不住「还不存在的第 100 条」，这就是**幻读**（phantom read）。冲突可串行化只对固定对象集合成立。

四种解法：锁全表（最贵）、提交时重放扫描（内存库常用）、谓词锁（精确但难实现）、**索引锁**（最常用）。索引锁把范围映射到 B+Tree 键区间：

- **Key-Value lock**：锁单个键，不存在的值用虚拟键；
- **Gap lock**：锁两键之间的间隙，挡住插入；
- **Key-Range lock**：锁「键 + 到下一键的间隙」，如 `[14, 16)`；
- **Hierarchical locking**：在索引页或区间上加 IX，减少往返。

没有索引只能锁全表，这就是范围查询在 serializable 下特别慢的原因。

### 2.6 隔离级别：把保证调低

SQL-92 用「禁止哪些异常」定义四档，且基于 2PL：

| 级别 | 脏读 | 不可重复读 | 丢失更新 | 幻读 |
|---|---|---|---|---|
| SERIALIZABLE | 否 | 否 | 否 | 否 |
| REPEATABLE READ | 否 | 否 | 否 | 可能 |
| READ COMMITTED | 否 | 可能 | 可能 | 可能 |
| READ UNCOMMITTED | 可能 | 可能 | 可能 | 可能 |

「可能」不是「一定」：没有并发事务时任何级别都等价于串行。用 `SET TRANSACTION ISOLATION LEVEL` 设置；PostgreSQL、Oracle、SQL Server 默认 READ COMMITTED，MySQL InnoDB 默认 REPEATABLE READ。

## 3. 对比与权衡

| 协议 | 冲突发现时机 | 读开销 | 写开销 | 中止代价 | 什么时候选它 |
|---|---|---|---|---|---|
| 基本 T/O | 每次读写校验 | 低（读时间戳） | 低 | 立即中止，浪费小 | 冲突极少、事务短 |
| OCC | 提交时校验 | 高（复制工作区） | 高（安装前校验） | 做完才中止，浪费大 | 只读多、访问集不相交 |
| 2PL | 加锁时阻塞 | 中（锁管理） | 中 | 可能级联回滚 | 冲突较多、要稳定延迟 |

| 防幻读方案 | 开销 | 精度 | 什么时候选它 |
|---|---|---|---|
| 锁全表 | 最低并发 | 过杀 | 批处理、DDL |
| 重放扫描 | 提交时多跑一遍 | 高 | 内存库、短事务 |
| 谓词锁 | 高，难实现 | 精确 | 研究系统、Precision locking |
| 索引锁 | 中 | 依赖索引 | 通用 OLTP，InnoDB 的选择 |

## 4. 关键数字

- 幻读：`status='paid'` 的人数从 **99** 变成 **100**。
- OCC 由 H. T. Kung 于 **1981** 年在 CMU 提出。
- PostgreSQL 事务 ID 为 **32** 位，会回绕，需要 freeze。
- SQL-92 定义 **4** 档隔离级别，但漏掉了快照隔离下的写偏斜。

## 5. 工程视角

纯 T/O 在生产中很少见，原因不是理论不对，而是工程代价：

- **中止太晚**：OCC 等事务跑完才校验，冲突时前面的 CPU 与 IO 全废；高竞争下重试风暴打穿吞吐。2PL 拿不到锁就停。
- **时间戳分配是单点**：全局计数器要原子自增，多核与分布式下都是瓶颈；用物理时钟则受偏移与回拨影响。
- **长事务饿死**：反复被更年轻的事务顶掉，需要应用层退避。
- **真实系统是混合体**：MVCC 管可见性，冲突交给 2PL、OCC 或 SSI。PostgreSQL 的 `SERIALIZABLE` 是 **SSI**（SI 加读写依赖检测，SIREAD 可能误报）；Oracle 的 `SERIALIZABLE` 实际是快照隔离；Hekaton 是 MV-OCC；InnoDB 默认 RR，用 next-key lock 防幻读，但普通 `SELECT` 走快照读，仍可能写偏斜。
- **可观测性与建议**：PostgreSQL 看 `pg_stat_database.xact_rollback` 与 `could not serialize access`；MySQL 看 `innodb_trx` 与 `data_lock_waits`。序列化失败必须重试；先量冲突率，冲突一高就退回 2PL 或 MVCC + 行锁。

## 6. 常见误区

1. **「T/O 不加锁，所以不阻塞」** → 校验、分配时间戳、写回仍用 latch，冲突还会重启。
2. **「OCC 一定比 2PL 快」** → 低冲突时快；高冲突时「做完再回滚」更浪费。
3. **「Thomas 规则能救所有盲写」** → 只丢弃过期写，只保证视图可串行化。
4. **「REPEATABLE READ 就是可串行化」** → 仍允许幻读，快照隔离下还允许写偏斜。
5. **「PostgreSQL 的 SERIALIZABLE 是纯 2PL」** → 它是 SSI，失败会报序列化错误。

## 7. 自测

**Q1**：T/O 的读规则为什么看 `W-TS`，写规则为什么还要看 `R-TS`？
<details>答案：读不能读到比自己新的版本；写不能覆盖已被更年轻事务读过的旧值。</details>

**Q2**：Thomas Write Rule 何时生效？改变了哪个性质？
<details>答案：`TS(Ti) < W-TS(X)` 时忽略写；只保证视图可串行化。</details>

**Q3**：OCC 为什么在提交时才分配时间戳？
<details>答案：先开始的不一定先完成；提交时分配才能让先提交者拿小时间戳。</details>

**Q4**：Forward 与 Backward validation 的区别？哪个更常用？
<details>答案：前者查活跃未提交事务，后者查开始后已提交事务；后者更常用，因为对方读写集不变。</details>

**Q5**：索引锁如何防幻读？没有索引退化成什么？
<details>答案：用键、间隙或键区间锁住范围，让插入落不进已扫描区间；没有索引只能锁全表。</details>

**Q6**：为什么生产系统很少用纯 T/O？
<details>答案：中止晚、时间戳分配成瓶颈、只读事务也要校验、长事务易饿死；实际多用 MVCC 加 2PL/OCC/SSI。</details>

## 8. 与其它讲的关系

- 依赖：[第 17 讲](17-concurrency-control-theory.md) 的可串行化、[第 18 讲](18-two-phase-locking.md) 的 2PL 对照、[第 10 讲](10-index-concurrency-control.md) 的 B+Tree（索引锁落点）。
- 被谁用：[第 20 讲](20-mvcc.md) 把「时间戳决定可见性」扩展成多版本；第 21 讲把隔离级别映射到实现。
- 对照：Project #4 可用 2PL 或 T/O；OCC 校验适合练事务提交路径。

## 9. 术语速查

- `timestamp ordering (T/O)` — 时间戳排序 — 用时间戳定序，冲突即中止。
- `R-TS / W-TS` — 读时间戳 / 写时间戳 — 对象上记录的最后访问时间。
- `Thomas Write Rule` — 托马斯写规则 — 过期写直接忽略，不中止。
- `OCC` — 乐观并发控制 — 私有工作区 + 校验 + 写回。
- `read / validation / write phase` — 读 / 校验 / 写阶段 — OCC 的三段。
- `forward / backward validation` — 向前 / 向后校验 — 查活跃 / 已提交事务。
- `phantom read` — 幻读 — 同一范围两次扫描行数不同。
- `predicate lock` — 谓词锁 — 按 WHERE 条件锁逻辑区域。
- `index locking` — 索引锁 — 用键、间隙防插入。
- `isolation level` — 隔离级别 — 用允许的异常换并发。
