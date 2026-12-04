# 20 · Multi-Version Concurrency Control（多版本并发控制）

> CMU 15-445/645 · Fall 2025 · Lecture #20 · 2025-11-12
> 官方：[slides](https://15445.courses.cs.cmu.edu/fall2025/slides/20-multiversioning.pdf) · [notes](https://15445.courses.cs.cmu.edu/fall2025/notes/20-multiversioning.pdf) · [video](https://www.youtube.com/watch?v=tUFha9-DuSk)
> 本地原文：`raw/text/notes-clean/20.txt` → 逐字重排；字幕 `raw/text/transcript-clean/20.txt`

**一句话**：MVCC 让一次逻辑写产生多个物理版本，读按快照挑版本，于是读不阻塞写、写不阻塞读；代价是版本存储、垃圾回收、索引指针与删除标记全都要重新设计，而快照隔离留下的 write skew 只能靠 SSI 补。

## 1. 问题从哪来

单版本 + 2PL 下读写互斥，一个长报表事务能把整张表的写挡住。OCC 稍好，但要把整个元组复制进私有工作区，改一个字段也复制整行，内存与 CPU 都不划算。

MVCC 换个思路：**不覆盖旧值**。写产生新版本，读按「事务开始时能看到哪个版本」去挑；于是读不必等写，写也不必等读，只有写-写仍需协调

这不是新想法：1978 年 MIT 博士论文提出过，1980 年代初 DEC 的 Rdb/VMS 与 InterBase 最先落地，均出自 Jim Starkey。今天几乎每个新 DBMS 都带。

## 2. 核心机制

### 2.1 版本、时间戳与可见性

每个版本带 `begin-ts` 与 `end-ts`，表示可见区间；索引指向版本链**头**，链按时间戳排序。事务开始时拿时间戳，读时沿链找第一个满足条件的版本：

```
visible(v, TS):
    v.begin <= TS < v.end
    and (v.begin == TS or status(v.begin) == COMMITTED)
```

第二个条件不可少：仅有 begin/end 分不清「已提交」与「在跑/已回滚」，所以要**事务状态表**记录 Active、Committed、Aborted。

```
T1(TS=1): R(A) -> 读到 A0(0, ∞)
T2(TS=2): W(A) -> 新建 A1(2, ∞)，并把 A0 的 end 改成 2
T1 再 R(A) -> 仍是 A0，因为 1 < 2
```

T2 写 A 时 T1 不被阻塞，也看不到 A1。

### 2.2 三种版本存储

**Append-Only**：所有版本混在同一表空间，更新就是往空位追加新版本并维护链指针。

```
主表：A0($111) -> A1($222) -> A2($333)   （O2N，索引指向 A0）
     或 A2 -> A1 -> A0                   （N2O，索引指向 A2）
```

O2N 追加便宜、查最新要遍历；N2O 查最新 O(1)，但换头要改所有索引。多数事务只要最新版，故 N2O 更优。

**Time-Travel**：旧版本复制到单独的 time-travel 表，主表只留最新版；GC 只扫副表，代价是每次复制整个元组。

**Delta**：只把被改列的旧值写进 delta 记录（Oracle/MySQL 的 rollback segment），主表覆盖成新值；读旧版本反向应用 delta。写最快、读旧版最慢，是现代默认。

### 2.3 快照隔离与 write skew

**Snapshot Isolation（SI）**：事务开始时取一致快照，只看此前已提交的版本，不会出现「A 新、B 旧」的撕裂读。写冲突用 **first-writer-wins**：先提交者赢。

SI 防住脏读、不可重复读、幻读（快照固定），但防不住 **write skew**。例如值班表：

```sql
CREATE TABLE on_call (
  doctor_id INT PRIMARY KEY,
  on_call   BOOLEAN NOT NULL
);
INSERT INTO on_call VALUES (1, TRUE), (2, TRUE);
-- 业务约束：任何时刻至少 2 名医生 on_call
```

两个事务同时执行「先数人数，再把其中一个改成 false」：

```
T1: BEGIN;
T1: SELECT count(*) FROM on_call WHERE on_call;   -- 2，满足 >= 2
T2: BEGIN;
T2: SELECT count(*) FROM on_call WHERE on_call;   -- 也是 2
T1: UPDATE on_call SET on_call=false WHERE doctor_id=1;
T2: UPDATE on_call SET on_call=false WHERE doctor_id=2;
T1: COMMIT;
T2: COMMIT;
-- 结果：两行都是 false，on_call 人数为 0，约束被破坏
```

两事务改的是**不同行**，first-writer-wins 不触发，都能提交；但任何串行顺序都得不到这结果：T1 先提交，T2 再数只会看到 1。弹珠比喻同理：2 黑 2 白，各自翻色后仍是 2 黑 2 白。

修复要用 `SELECT ... FOR UPDATE` 或表级锁把「读-判断-写」串行化，或用 SSI 检测依赖后中止一方。

### 2.4 垃圾回收

版本可回收：没有活跃事务能看见它，或由已中止事务创建。两种粒度：

- **Tuple-level**：后台 vacuum 扫表，用 **dirty block bitmap** 跳过没改过的页；或 **cooperative cleaning** 遍历链时顺手清（只适合 O2N，没人读的「dusty corners」清不到）。
- **Transaction-level**：事务记录 read/write set，提交时交给集中式 vacuum 判断版本何时不可见；免全表扫描，但元数据更多。

工程上还维护 **watermark**：全局最小活跃时间戳，早于它的版本必无人可见。

### 2.5 索引管理

主键索引永远指向链头；更新主键列当作 DELETE + INSERT。二级索引有两个选择：

- **Logical pointer**：存固定逻辑 ID（如主键），再经一层映射找链头；换头不必改索引，InnoDB 二级索引就存主键值。
- **Physical pointer**：直接存链头地址；查得快，但每次换头要更新**所有**二级索引，写放大严重。

另一个坑是 **MVCC duplicate key**：索引不存版本信息，同一 key 在不同快照下可能指向不同逻辑元组（先删后插），所以必须支持重复键；一次查找返回多条，worker 沿指针找可见版本，唯一索引还要原子地检查再插入。

### 2.6 删除

逻辑删除先在最新版打标记，物理删除要等**所有版本不可见**。两种表示：**Deleted flag**（头或额外列标记）与 **Tombstone tuple**（空版本作链尾，省空间）。删除后无新版，写-写冲突消失。

### 2.7 与并发控制协议的组合

MVCC 只提供版本，不规定冲突怎么解，可以叠在三种协议上：

- **MVCC + 2PL**：读不加 S 锁，写仍加 X 锁；写-写阻塞，读-写不互斥。
- **MVCC + T/O**：按时间戳校验，写冲突即中止。
- **MVCC + OCC**：写进私有版本，提交时校验；Hekaton、DuckDB 如此。

## 3. 对比与权衡

| 版本存储 | 写开销 | 读最新版 | 读旧版本 | GC | 什么时候选它 |
|---|---|---|---|---|---|
| Append-Only | 复制整元组 | O2N 要遍历，N2O 为 O(1) | 遍历链 | 要扫主表 | 简单、批处理；Postgres 的包袱 |
| Time-Travel | 复制整元组到副表 | O(1) | 查副表 | 只扫副表 | 要时间旅行查询、GC 不想碰主表 |
| Delta | 只写改动列 | O(1) | 反向应用 delta | 可整段丢弃 | 通用 OLTP，Oracle/MySQL 的选择 |

| GC 方式 | 查找成本 | 覆盖范围 | 什么时候选它 |
|---|---|---|---|
| 后台 vacuum | 周期全表/脏页扫描 | 全部版本 | 通用，能清 dusty corners |
| Cooperative | 随读顺手清 | 只清被访问的链 | 读多、O2N、想省后台线程 |
| Transaction-level | 按事务读写集 | 该事务产生的版本 | 写多、元数据可承受 |

## 4. 关键数字

- MVCC 最早见于 **1978** 年 MIT 博士论文；**1980 年代**初 DEC 的 Rdb/VMS 与 InterBase 最早实现。
- MVCC 有 **5** 个设计维度：并发协议、版本存储、GC、索引、删除。
- write skew：约束要求至少 **2** 名医生值班，两个事务各改一人，最终 **0** 人。
- 弹珠：**2** 黑 **2** 白，各翻一种颜色后仍是 2 黑 2 白。

## 5. 工程视角

- **InnoDB 用 delta + undo log**：聚簇索引叶子就是行，隐藏列 `DB_TRX_ID` 与 `DB_ROLL_PTR`（指向 undo 记录）。更新只改最新版，旧列值进 rollback segment；读旧版本沿 `DB_ROLL_PTR` 反向拼出。可见性由 **read view**（`m_ids`、`up_limit_id`、`low_limit_id`）决定，不是比较 begin/end；二级索引存主键值（逻辑指针），改非主键列不必动它。
- **长事务会卡住 purge**：read view 不释放，undo 不能回收，`SHOW ENGINE INNODB STATUS` 的 `History list length` 持续上涨，undo 表空间膨胀。查 `information_schema.innodb_trx.trx_started`，别让报表事务跑太久。
- **PostgreSQL 用 append-only 堆表**：元组头有 `xmin`、`xmax`，旧版本留在堆里由 autovacuum 回收；HOT 更新可避免改索引。长事务抬高 `backend_xmin`，vacuum 不敢清，表现为 `n_dead_tup` 与表膨胀。`SERIALIZABLE` 由 SSI 实现。
- **Oracle 用 undo segment + SCN**：一致性读靠回滚段拼旧版本，长查询可能遇到 `ORA-01555: snapshot too old`，本质是 undo 被覆盖。
- **Uber 的 MySQL → PostgreSQL → MySQL 迁移**常被引用：append-only 与二级索引维护在该 workload 下膨胀更严重，最终迁回 MySQL；版本存储与索引指针会直接决定运维成本。
- 建议：先看长事务与回收滞后（`History list length`、`n_dead_tup`、undo 表空间）；MVCC 的问题多数不是版本太多，而是没人敢清。

## 6. 常见误区

1. **「MVCC 就是无锁」** → 写-写仍要锁或 first-writer-wins，索引与页仍有 latch。
2. **「REPEATABLE READ 等于可串行化」** → MySQL RR 的普通 `SELECT` 走快照读，仍可 write skew。
3. **「长事务只影响自己」** → 它拖住 GC，旧版本堆积，整库膨胀。
4. **「版本链头一定是最新版」** → 取决于 O2N/N2O；O2N 的头是最旧版本。
5. **「删除会立刻释放空间」** → 只是逻辑删除，要等所有版本不可见后由 GC 回收。

## 7. 自测

**Q1**：只有 begin-ts / end-ts 为什么不够？还需要什么？
<details>答案：无法判断创建者是否提交；需要事务状态表区分 Active/Committed/Aborted。</details>

**Q2**：Append-Only 的 O2N 与 N2O 各自代价？
<details>答案：O2N 追加便宜、查最新要遍历；N2O 查最新 O(1)、换头要改所有索引。</details>

**Q3**：快照隔离下两个事务改不同行，为什么还能破坏约束？
<details>答案：二者基于同一初始快照判断，写集不相交，first-writer-wins 不触发，结果不对应任何串行序。</details>

**Q4**：Delta storage 为什么写快读旧版本慢？
<details>答案：只记被改列的旧值，写少；读旧版本要反向逐条应用 delta。</details>

**Q5**：逻辑指针与物理指针对二级索引的影响？
<details>答案：逻辑指针存主键，换头不改索引；物理指针存链头地址，换头要更新所有二级索引。</details>

**Q6**：长事务为什么会造成表膨胀？
<details>答案：快照让旧版本仍可能可见，GC 不能回收，dead tuple/undo 持续堆积。</details>

## 8. 与其它讲的关系

- 依赖：[第 17 讲](17-concurrency-control-theory.md) 的隔离与冲突、[第 18 讲](18-two-phase-locking.md) 的锁、[第 19 讲](19-timestamp-ordering.md) 的时间戳与 OCC、[第 08 讲](08-b-plus-trees.md) 的索引结构。
- 被谁用：第 21 讲把 SI/SSI 放进隔离级别全景；第 22 讲的 recovery 要处理版本与 undo；分布式库用 MVCC + 全局时间戳做快照读。
- 对照：Project #4 要在 BusTub 里实现事务与锁；MVCC 的版本链、read view 是后续扩展方向。

## 9. 术语速查

- `MVCC` — 多版本并发控制 — 一个逻辑对象保留多个版本。
- `begin-ts / end-ts` — 版本可见区间 — 左闭右开。
- `txn status table` — 事务状态表 — 判断创建者是否提交。
- `snapshot isolation (SI)` — 快照隔离 — 看开始时的已提交快照。
- `write skew` — 写偏斜 — 各写一半、合起来破坏约束。
- `first-writer-wins` — 先写者赢 — SI 的写冲突规则。
- `version chain` — 版本链 — 按时间戳排序的链表。
- `append-only / time-travel / delta` — 追加 / 副表 / 增量。
- `vacuum / purge` — 回收旧版本 — 快照过期后清理。
- `tombstone` — 墓碑 — 表示逻辑删除的空版本。
