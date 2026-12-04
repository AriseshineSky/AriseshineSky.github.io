# 17 · Concurrency Control Theory（并发控制理论）

> CMU 15-445/645 · Fall 2025 · Lecture #17 · 2025-11-03
> 官方：[slides](https://15445.courses.cs.cmu.edu/fall2025/slides/17-concurrencycontrol.pdf) · [notes](https://15445.courses.cs.cmu.edu/fall2025/notes/17-concurrencycontrol.pdf) · [video](https://www.youtube.com/watch?v=tMFAgvDViAI)
> 本地原文：`raw/text/notes-clean/17.txt` → 逐字重排；字幕 `raw/text/transcript-clean/17.txt`

**一句话**：并发控制要在运行时把多个事务的交错执行变成某个串行顺序的等价物；本讲给出「正确」的判据——冲突可串行化，用依赖图判环验证，并划清 serial / conflict / view 三层边界。

## 1. 问题从哪来

两个事务同时改同一条数据。T1 读到余额 100，判断够付 25，写回 75；T2 同时也读到 100，同样判断、同样写回 75。两笔支付都发生了，账上只少了 25，这是**丢失更新**（lost update）。另一边的崩溃问题（转账只改了一半就断电）归恢复管，本讲只处理并发。

最笨但正确的方案是**串行执行 + 全库影子拷贝**：一次只跑一个事务，开始时复制整个库，成功切文件，失败丢掉脏副本。影子分页（shadow paging）确实同时给出原子性与持久性，但每个事务复制全库、放弃并行。目标是：允许交错，结果等价于某种串行执行，且没有事务被饿死（fairness）。

交错会带来**临时不一致**（转账中途多出 25 块），这不可避免也无害；有害的是事务结束后仍存在的**永久不一致**。另外，DBMS 只对库内读写负责，事务里发出的邮件、调用的支付接口回滚不了。

## 2. 核心机制

### 2.1 事务与 ACID 的准确含义

事务是命名对象（属性、元组、页、表皆可）上的读写序列，`BEGIN` 开始，`COMMIT` / `ABORT` 结束。ACID 是四条性质：

- **Atomicity**：全做或全不做，实现只有 logging（有序账本 + undo）与 shadow paging 两条路。
- **Consistency**：若事务单独执行与初始状态都一致，结束后仍一致；约束（主键、`CHECK`、触发器）由应用声明，DBMS 只在事务边界检查。
- **Isolation**：每个事务看起来像独占系统。
- **Durability**：提交后的效果扛住断电与 OS 崩溃，且不能有撕裂更新（torn update）。

两条原子性路线差别在「何时付钱」：

| 方案 | 运行时开销 | 恢复开销 | 什么时候选它 |
|---|---|---|---|
| Logging（WAL） | 顺序追加日志，随机写页被推迟 | 崩溃后要 replay，可能很久 | 通用首选，几乎所有生产 DBMS |
| Shadow paging | 每次改页都要拷贝、提交要原子切换指针 | 瞬间恢复，丢掉未提交页即可 | 崩溃极频繁、恢复时间比吞吐更重要 |

现代系统基本不用它，只有 LMDB、CouchDB 还在用；WAL 见第 22 讲。

### 2.2 三种冲突，就是三种线上事故

冲突的条件：属于不同事务、作用在同一对象、至少一个是写。

```
读-写 (R-W)  Unrepeatable Read：同一事务两次读同一对象，值变了
写-读 (W-R)  Dirty Read：读到了别人未提交的写
写-写 (W-W)  Lost Update：覆盖了别人未提交的写
```

以账户 A 初值 10 为例（分号表示并发推进）：

```
T1 R(A)=10 ; T2 W(A)=19, COMMIT ; T1 R(A)=19          -> 不可重复读
T1 W(A)=12 ; T2 R(A)=12, W(A)=14, COMMIT ; T1 ROLLBACK -> 脏读且无法撤销
T1 W(A)=10,W(B)=Alice ; T2 W(A)=19,W(B)=Bob,COMMIT
T1 COMMIT                                              -> 两笔更新各丢一半
```

读-读不冲突。幻读与写偏斜分别在 19、20 讲处理。

### 2.3 可串行化：从「交换操作」到「判环」

三个层次先分清：

- **Serial schedule**：不同事务的操作不交错。
- **Equivalent schedules**：对任何初始状态，两个调度效果完全相同。
- **Serializable schedule**：等价于**某个**串行执行。

两个调度**冲突等价**当且仅当：涉及相同事务的相同操作，且每对冲突操作的先后一致。S 冲突可串行化，当且仅当它与某个串行调度冲突等价。直觉判定是「交换相邻的不冲突操作能否换成串行」；事务一多不可行，于是用**依赖图 / 优先图**（dependency graph）：

- 每个事务一个节点；
- 若 `Oi` 属 `Ti`、`Oj` 属 `Tj`、两者冲突且 `Oi` 在前，则加边 `Ti → Tj`；
- **有环 ⇔ 不可冲突串行化**。

一个必出环的例子：

```
T1: R(A) W(A)                 R(B) W(B)
T2:          R(A) W(A) R(B) W(B)
                |          |
                +--> T1 -> T2   (T1 写 A 在前，T2 读 A 在后)
                     T2 -> T1   (T2 写 B 在前，T1 读 B 在后)
```

两条边方向相反，环成立，所以这个交错不等价于 T1→T2 或 T2→T1 任一串行顺序。三事务也可能无环：

```
T1: R(A) W(A) ... R(B) W(B)
T2:      R(A) W(A)
T3:              R(A) W(A)
边：T1→T2 (W(A) 先于 T2 的 R(A))，T1→T3，T2→T3
拓扑序：T1, T2, T3，与 BEGIN 的先后无关
```

只有冲突边方向作数。

### 2.4 strict / recoverable / cascadeless：三组容易背反的定义

这三个词描述「能不能读到/覆盖未提交数据」，不是「等不等价于串行」：

- **Recoverable（可恢复）**：若 `Tj` 读了 `Ti` 写过的对象，`Ti` 必须在 `Tj` 提交前提交。只约束提交顺序，允许脏读，仍可能级联回滚。
- **Cascadeless（无级联回滚）**：只能读**已提交**事务写的数据，禁止脏读本身，比 recoverable 强。
- **Strict（严格）**：写过的值在提交/中止前既不能被读、也不能被覆盖；恢复时只还原原值，不用追依赖链。

包含关系：`Strict ⊂ Cascadeless ⊂ Recoverable`。`Strict` 与冲突可串行化正交：前者管「何时能看」，后者管「顺序对不对」，Strong Strict 2PL 一次钉死两者。strict 定义在 notes #18，另两词属教材标准定义。

### 2.5 视图可串行化：更宽，但没人能高效实施

**视图可串行化**（view serializability）只要求三件事一致：读初始值、读某事务写的值、写最终值；比冲突可串行化宽，额外允许**盲写**（blind write，不读就覆盖）。

典型例子：`T1: R(A) W(A)`，`T2: W(A)`，`T3: W(A)`，交错后 T1 与 T2 成环，但最终 A 只由 T3 决定，故视图等价于某串行执行。难在「应用是否在意中间被覆盖的值」必须理解语义，判定也无法高效实施。

```
All Schedules
 └── View Serializable        （更宽，不可高效判定）
      └── Conflict Serializable   （生产系统实际支持的）
           └── Serial
```

## 3. 对比与权衡

| 判据 | 允许的调度 | 能否运行时验证 | 什么时候选它 |
|---|---|---|---|
| Serial | 最少 | 显然可以 | 只做基线、单线程测试 |
| Conflict serializable | 中等 | 可以（依赖图 / 锁 / 时间戳） | 所有声称 serializable 的 DBMS |
| View serializable | 最多 | 不能（需应用语义，NP-hard） | 只用于理论分析 |

| 原子性方案 | CPU / IO | 恢复 | 什么时候选它 |
|---|---|---|---|
| WAL | 提交时顺序写日志，页可延迟刷 | 需要 redo/undo，可能较长 | 吞吐优先的 OLTP |
| Shadow paging | 每次写页都复制，提交切指针 | 近乎瞬时 | 崩溃频繁、恢复时间敏感 |

## 4. 关键数字

- 转账：余额 100，支付 25 后写回 75；两笔并发应剩 50，丢失更新后是 75。
- 利息例子：A、B 各 1000，T1 转 100，T2 加 6% 利息；正确总和 `2000 × 1.06 = 2120`。
- 两种合法串行结果：T1 先得 `A=954, B=1166`；T2 先得 `A=960, B=1160`。
- 坏交错得 `A=954, B=1160`，总和 2114，少 6。

## 5. 工程视角

- **默认隔离级别不是 serializable**：PostgreSQL、Oracle、SQL Server 默认 READ COMMITTED，MySQL InnoDB 默认 REPEATABLE READ。
- **Oracle 的 SERIALIZABLE 实际是快照隔离（SI）**，课堂点名的「撒谎」案例；PostgreSQL 9.1 后用 SSI 实现真正的 `SERIALIZABLE`，代价是序列化失败，应用必须重试。
- **InnoDB 死锁日志**是假设被打破的直接证据：`SHOW ENGINE INNODB STATUS` 的 `LATEST DETECTED DEADLOCK` 段给出谁持锁、谁等锁、谁是牺牲者。超时看 `innodb_lock_wait_timeout`（典型值 50 秒），开关是 `innodb_deadlock_detect`。
- **长事务是隐形杀手**：快照不释放，undo 无法回收。查 `innodb_trx.trx_started` 或 `pg_stat_activity.xact_start`。
- 建议：确认业务需要哪档隔离级别；开 `SERIALIZABLE` 后把序列化失败当可重试错误。

## 6. 常见误区

1. **「ACID 的 C 由 DBMS 保证」** → 约束由应用声明，只在事务边界检查。
2. **「可串行化 = 按提交顺序执行」** → 只要求等价于某个串行顺序，物理顺序可重排。
3. **「没环就一定对」** → 依赖图只覆盖读-写冲突，幻读、写偏斜另需谓词锁或版本规则。
4. **「strict 和 serializable 是一回事」** → 前者管可见性，后者管顺序等价。

## 7. 自测

**Q1**：为什么「交换相邻的不冲突操作」能判定冲突等价？
<details>答案：互换不改变任何事务读到的值和最终写，能换成串行即冲突等价。</details>

**Q2**：依赖图的边由什么产生？
<details>答案：两个操作同对象、至少一个写，且 `Ti` 更早。</details>

**Q3**：recoverable、cascadeless、strict 的强弱与各自禁止的事？
<details>答案：Strict ⊂ Cascadeless ⊂ Recoverable：分别禁覆盖未提交数据、禁读未提交数据、只要求写者先提交。</details>

**Q4**：shadow paging 为何恢复快、运行时慢？
<details>答案：运行时复制页、提交切指针；恢复只需丢弃未提交页，无需 replay。</details>

**Q5**：视图可串行化但冲突不可串行化的调度长什么样？
<details>答案：含盲写，最终值只由最后的盲写者决定；图有环但读写结果仍与某串行序一致。</details>

**Q6**：为什么不实现视图可串行化？
<details>答案：要理解应用语义（哪些中间值重要），从读写序列推不出；判定也不能在线做。</details>

## 8. 与其它讲的关系

- 依赖：[第 03 讲](03-database-storage-1.md) 的页结构、[第 10 讲](10-index-concurrency-control.md) 的 latch（与本讲的 lock 要区分）。
- 被谁用：[第 18 讲](18-two-phase-locking.md) 用锁生成冲突可串行化调度；[第 19 讲](19-timestamp-ordering.md) 用时间戳做同一件事；[第 20 讲](20-mvcc.md) 用多版本绕开读写互斥；第 22 讲用 WAL 兑现原子性与持久性。
- 对照：Project #4 的 lock manager 与死锁检测，以本节定义为验收标准。

## 9. 术语速查

- `transaction` — 事务 — 一组读写操作，最小变更单位。
- `conflict serializable` — 冲突可串行化 — 冲突等价于某串行调度，依赖图无环。
- `dependency graph` — 依赖图 — 节点是事务，边是冲突先后。
- `unrepeatable read` — 不可重复读 — 同一事务两次读同一对象结果不同（R-W）。
- `dirty read` — 脏读 — 读到未提交的写（W-R）。
- `lost update` — 丢失更新 — 覆盖别人未提交的写（W-W）。
- `recoverable / cascadeless / strict` — 依次更强的可见性约束。
- `view serializable` — 视图可串行化 — 工程不用。
