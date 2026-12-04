# 18 · Two-Phase Locking（两阶段锁）

> CMU 15-445/645 · Fall 2025 · Lecture #18 · 2025-11-05
> 官方：[slides](https://15445.courses.cs.cmu.edu/fall2025/slides/18-twophaselocking.pdf) · [notes](https://15445.courses.cs.cmu.edu/fall2025/notes/18-twophaselocking.pdf) · [video](https://www.youtube.com/watch?v=drStlhNbfHI)
> 本地原文：`raw/text/notes-clean/18.txt` → 逐字重排；字幕 `raw/text/transcript-clean/18.txt`

**一句话**：2PL 用「增长期只加锁、收缩期只放锁」这一条纪律，把运行时的加锁顺序约束成无环依赖图；它不预知 SQL，靠 lock manager 现算，代价是级联回滚与死锁，于是派生出 strict/rigorous 变体与 wait-die、wound-wait 两类预防策略。

## 1. 问题从哪来

第 17 讲的依赖图是事后验证。真实 DBMS 不知道下一条 SQL 读什么，必须**边跑边保证**：访问前向集中式 **lock manager** 申请，由它决定授予还是阻塞。

锁与闩（latch）是两套东西：

| 维度 | Lock | Latch |
|---|---|---|
| 保护对象 | 数据库内容 | 内存数据结构 |
| 持有时间 | 整个事务 | 临界区，尽量短 |
| 模式 | S / X / 意向锁 | 读 / 写 |
| 死锁 | 等待图、超时 | 靠编码纪律 |

只有锁还不够。T1 对 A 加 X 锁、读改写、**解锁**；T2 改写 A；T1 再读值就变了——锁给了互斥，却没规定「何时能放」，这正是 2PL 要补的。

## 2. 核心机制

### 2.1 两种锁与锁管理器

**S-LOCK** 用于读，可多个事务同时持有；**X-LOCK** 用于写，持有期间别人 S/X 都拿不到。兼容矩阵只有 S-S 兼容。

事务可**升级**（S→X），升级也可能被拒或死锁。lock manager 内部是哈希表加等待队列，记录谁持锁、谁在等；它**不需要持久化**，崩溃后清空。

### 2.2 2PL：一条纪律换来无环

- **Growing（增长期）**：可以申请新锁、可以升级。
- **Shrinking（收缩期）**：从释放第一把锁开始，只能放锁或降级。

```
锁数量
  ▲        ╱▔▔▔╲
  │      ╱       ╲
  │    ╱           ╲
  └────────────────────▶ 时间
     Growing   Shrinking
```

正确性：把「拿到最后一把锁的时刻」当逻辑提交点，冲突边都从较早者指向较晚者，形成无环偏序，拓扑排序就是等价串行顺序。论证只依赖「先加后放」。

三个代价：

1. **级联回滚**：T1 写 A 后提前放锁但未结束，T2 读写 A；T1 回滚，T2 也得回滚。
2. **死锁**：各持一把、各等对方即成环。
3. **限制并发**：有些可串行化调度 2PL 不允许，生产接受这个损失。

### 2.3 四个变体

| 变体 | 规则 | 级联回滚 | 死锁 | 并发 |
|---|---|---|---|---|
| Basic 2PL | 释放第一把锁后进入收缩期 | 可能 | 可能 | 最高 |
| Conservative 2PL | 开始前拿齐**全部**锁 | 无 | 无 | 最低 |
| Strict 2PL | 持有所有 **X 锁**到结束，S 锁可提前放 | 无 | 可能 | 中 |
| Rigorous 2PL | 所有锁都持有到结束 | 无 | 可能 | 低 |

Conservative 是教材变体：开始前拿齐锁，无「持一半再等」的环，死锁为零；但要预知完整读写集，只适合存储过程。

差别要记准：**Strict 提前放 S 锁**，别人仍不能写（X 锁还在），所以无脏读/级联，但两次读之间别人可能已提交写，**不可重复读仍可能发生**；Rigorous 连 S 锁都不放，才可重复读。notes #18 说 strict「只释放 S 锁因而重新引入脏读」，与标准定义相反，课堂也说要更正；以「Strict 持 X 锁到结束」为准。

### 2.4 死锁：检测还是预防

**检测**维护 **waits-for graph**：`Ti → Tj` 表示 Ti 在等 Tj 释放锁。后台线程周期性找环，找到就选**牺牲者**回滚。查得勤烧 CPU，查得懒则事务白等；常用先查 2-cycle 再查全图。

牺牲者通常组合考虑年龄、进度、已持锁数、连带回滚多少事务、历史上被重启过几次（防饿死）。回滚可全事务，也可回到 **savepoint** 后重放。

**预防**不建图，在申请冲突锁时决定谁死；时间戳越老优先级越高：

- **Wait-Die（老等少）**：请求者更老就等，更年轻就自己 abort。
- **Wound-Wait（少等老）**：请求者更老就把持有者「打伤」回滚，更年轻就等。

```
T1(老) 持 X(A)；T2(少) 请求 X(A)
Wait-Die  : T2 年轻 -> abort
Wound-Wait: T1 更老 -> 打伤 T2

T2(少) 持 X(A)；T1(老) 请求 X(A)
Wait-Die  : T1 更老 -> 等待
Wound-Wait: T1 更老 -> 打伤 T2
```

无死锁的原因：等待只沿优先级**一个方向**发生，不可能成环。重启沿用**原时间戳**，否则越重启越年轻，最终被饿死。

### 2.5 锁层次与意向锁

一行一个锁不可扩展：改十亿条元组要十亿次请求。于是有**锁层次**：database → table → page → tuple → attribute；越粗锁越少、并发越差。

表级 X 锁隐含锁住所有后代；但事务只在行级加锁时，别人想加表级 X 锁，DBMS 不能遍历全表检查，于是用**意向锁**作提示：

- **IS**：后代将加 S 锁；**IX**：后代将加 X（或 S）锁；**SIX**：本节点整体 S，后代还要 X（读全表 + 改几行）。

规则：加 S/IS 要求父节点至少 IS；加 X/IX/SIX 要求父节点至少 IX。SIX 与 IS 兼容，与 IX、S、SIX、X 冲突。

例：T1 扫全表改一行 → 表级 **SIX** + 该行 **X**；T2 读一行 → 表级 **IS** + 行 **S**（与 SIX 兼容）；T3 扫全表 → 表级 **S** 与 SIX 冲突，等 T1 提交。

### 2.6 应用层：显式锁提示

SQL 通常不写 lock/unlock，DBMS 从语句推断。但读后立刻写需要提示，否则先拿 S 锁再升级 X 可能失败或死锁：

```sql
SELECT * FROM accounts WHERE id = 42 FOR UPDATE;   -- 直接拿 X 锁
SELECT * FROM accounts WHERE id = 42 FOR SHARE;    -- MySQL 用 LOCK IN SHARE MODE
SELECT * FROM jobs WHERE status = 'ready' LIMIT 1
  FOR UPDATE SKIP LOCKED;                          -- 队列：跳过被锁住的行
```

`SKIP LOCKED` 让同一查询两次结果不同，但对取任务队列正合适：拿不到就交给别的 worker。

## 3. 对比与权衡

| 变体 | 级联回滚 | 死锁 | 并发 | 什么时候选它 |
|---|---|---|---|---|
| Basic 2PL | 可能 | 可能 | 最高 | 教学、能容忍级联 |
| Conservative 2PL | 无 | 无 | 最低 | 读写集可预知、批处理 |
| Strict 2PL | 无 | 可能 | 中 | 要避免级联又不想太保守 |
| Rigorous 2PL | 无 | 可能 | 低 | 工业默认，实现最简单 |

| 死锁策略 | 额外结构 | 触发时机 | 什么时候选它 |
|---|---|---|---|
| 检测 | waits-for graph | 成环后 | 冲突分布不可预测的 OLTP |
| Wait-Die | 事务时间戳 | 申请冲突锁时 | 老事务多、希望老事务优先 |
| Wound-Wait | 事务时间戳 | 申请冲突锁时 | 短事务多、希望快速清场 |

## 4. 关键数字

- 锁层次 **5** 级：database、table、page、tuple、attribute；table 与 tuple 最常用。
- 改 **10 亿**条元组若逐条加锁，就要 **10 亿**次 lock manager 请求，还没算锁表上的 latch。
- 2PL 由 IBM 于 **1976** 年在 System R 中提出。
- 牺牲者选择没有统一公式；PostgreSQL 的 `deadlock_timeout` 是「等多久才去查环」的旋钮（默认 1 秒，典型值）。

## 5. 工程视角

- **InnoDB 锁的是索引记录，不是行**。`WHERE` 列有索引时只锁那条索引记录；没索引时扫描过的每条记录都被锁，表现成「改一行锁全表」。排查用 `data_locks`、`data_lock_waits`。
- **间隙锁与 next-key lock**：REPEATABLE READ 下范围扫描加 next-key lock，即「记录锁 + 记录之前的间隙锁」，阻止别人插入，从而防幻读。间隙锁之间不冲突，只与插入意向锁冲突；这是两个事务各持相邻间隙锁、插入时却死锁的原因。READ COMMITTED 下间隙锁基本关闭，幻读重新出现。
- **意向锁是表级的**：InnoDB 加行锁前先加表级 IS/IX，`data_locks` 里常见 `IX` 与 `RECORD` 并存；看到 IX 别误以为锁了整表。
- **InnoDB 不做锁升级**：行锁再多也不升级成表锁；「锁升级卡顿」通常是 SQL Server 的问题。
- **死锁检测默认开启**（`innodb_deadlock_detect=ON`），成环即回滚代价较小者；关掉只能靠 `innodb_lock_wait_timeout` 超时。
- 建议：先看 `data_lock_waits.LOCK_DATA` 与 SQL，确认缺不缺索引，再决定加索引或拆事务。

## 6. 常见误区

1. **「用了 2PL 就不会死锁」** → 2PL 只保证可串行化，不保证无环等待。
2. **「Strict 2PL 连不可重复读也防住了」** → 它只保证 X 锁持有到结束，S 锁可提前放。
3. **「意向锁会阻塞行操作」** → IS/IX 之间大多兼容，真正冲突的是 S/X。
4. **「间隙锁只锁间隙」** → next-key lock 同时覆盖记录与其前间隙。
5. **「死锁检测越频繁越好」** → 遍历等待图烧 CPU，常用「先 2-cycle 再全图」折中。

## 7. 自测

**Q1**：收缩期从哪一刻开始？为什么不能先放再拿？
<details>答案：释放第一把锁时开始。先放再拿会产生双向依赖，依赖图可能成环。</details>

**Q2**：Basic 2PL 为什么允许级联回滚？
<details>答案：允许结束前放 X 锁，别人可读未提交写；写者回滚时读者也得回滚。</details>

**Q3**：Strict 与 Rigorous 的差别？
<details>答案：Strict 只持 X 锁到结束，允许不可重复读；Rigorous 持全部锁到结束，额外保证可重复读。</details>

**Q4**：Wait-Die 下年轻事务请求老事务的锁会怎样？
<details>答案：直接 abort。等待只允许「老等少」一个方向，优先级偏序不可能成环。</details>

**Q5**：IS、IX、SIX 各表达什么？
<details>答案：IS/IX 表示后代将加 S/X；SIX 表示本节点 S、后代还要 X。表级 X 已隐含锁住全部后代。</details>

**Q6**：`SELECT ... FOR UPDATE` 解决什么问题？
<details>答案：避免「先 S 后升级 X」失败或死锁；直接以 X 锁读，拿不到就早失败。</details>

## 8. 与其它讲的关系

- 依赖：[第 17 讲](17-concurrency-control-theory.md) 的冲突可串行化与 strict 定义、[第 10 讲](10-index-concurrency-control.md) 的 latch（对照 lock）。
- 被谁用：[第 19 讲](19-timestamp-ordering.md) 的 OCC 是「不加锁」对照组；[第 20 讲](20-mvcc.md) 仍用 2PL 保护写-写；第 21 讲用 2PL 变体实现隔离级别。
- 对照：Project #4 的 lock manager 要实现 S/X、意向锁、等待队列与死锁检测。

## 9. 术语速查

- `S-LOCK / X-LOCK` — 共享 / 排他 — 读读兼容，其余互斥。
- `lock manager` — 锁管理器 — 集中记录持有与等待。
- `growing / shrinking phase` — 增长 / 收缩期 — 只加锁 / 只放锁。
- `conservative 2PL` — 保守 2PL — 开始前拿齐锁，无死锁。
- `strict / rigorous 2PL` — 严格 / 强严格 — 持 X 锁 / 持全部锁到结束。
- `cascading abort` — 级联回滚 — 读脏数据引发的一串回滚。
- `waits-for graph` — 等待图 — 检测死锁的有向图。
- `wait-die / wound-wait` — 老等少 / 少等老 — 时间戳预防。
- `intention lock` — 意向锁 — 表级声明后代加锁。
- `next-key lock` — 临键锁 — 记录锁 + 间隙锁。
