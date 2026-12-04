# 10 · Index Concurrency Control（索引并发控制：latch 与 B+Tree 加锁协议）

> CMU 15-445/645 · Fall 2025 · Lecture #10 · 2025-09-29
> 官方：[slides](https://15445.courses.cs.cmu.edu/fall2025/slides/10-indexconcurrency.pdf) · [notes](https://15445.courses.cs.cmu.edu/fall2025/notes/10-indexconcurrency.pdf) · [video](https://www.youtube.com/watch?v=YgOvfXl6pss)
> 本地原文：`raw/text/notes-clean/10.txt` → 逐字重排；字幕 `raw/text/transcript-clean/10.txt`

**一句话**：latch 是 worker 间保护**内存数据结构**的短临界区原语，lock 是事务间保护**逻辑内容**的高层原语；本讲只做前者：用 latch crabbing 在 B+Tree 上「拿子放父」，再用乐观协议把「每次写都锁根」挪成「叶子不安全才重试」。

## 1. 问题从哪来

前九讲的数据结构默认单线程。要用满多核、在 IO 停顿时空出 CPU，就得让多个 worker 同时读写同一棵树；给整棵树一把读写锁最省事，但那把 B+Tree 退化成单线程。

正确性有两种口径。**逻辑正确性**（读到该读的数据）属于事务层，第 17 讲之后才管；本讲只管**物理正确性**：指针不悬空、不读到被就地改写的节点，即「不 segfault」，不保证「读到刚写的记录」。

## 2. 核心机制

### 2.1 Latch 不是 Lock

| 维度 | Lock | Latch |
|---|---|---|
| 保护对象 | 逻辑内容（tuple / table） | 内存结构（页、节点、slot） |
| 持有者 | 事务 | worker |
| 持有时长 | 整个事务 | 一次临界区，纳秒到微秒 |
| 模式 | S / X / 意向锁 | READ / WRITE |
| 死锁处理 | 管理器检测、超时、中止 | **无检测**，靠编码约定 |
| 状态存放 | 锁管理器 | 页头 |

「latch 没有死锁检测」是后面所有协议的前提：出了环没人来救，只能靠**获取顺序**（自上而下）或**拿不到就重试**规避。

### 2.2 三种 latch 实现

目标是空间小（按字节算）、无竞争时快、去中心化、不进内核。

**TAS spin latch**：一条 CAS 反复抢同一个内存字。无竞争时就是一条指令；有竞争时所有线程烧同一个 cache line，NUMA 上还要跨 socket 读，而 OS 看它在跑，不会换下去。

**Blocking OS mutex**：Linux 的 futex = 用户态 spin latch + 内核 mutex。抢不到用户态那把就下陷内核，抢不到就被 deschedule，等条件变量唤醒。简单，但每次 lock/unlock 约 25 ns，内核还要用自己的锁保护等待队列。

**Reader-Writer latch**：带读计数、写标记和两个等待队列，读读兼容、有写者时读者排队以免饿死；策略分读者优先、写者优先、公平。它以上面两种为原语，元数据更大。

### 2.3 哈希表：同向遍历所以不会死锁

所有线程同向遍历、一次只碰一页，因此不会出现「A 等 B、B 等 A」。粒度三选一：全局 latch（等于单线程）、**页 latch**（进页前加、离页前放）、**slot latch**（并发最高，但每 slot 都带元数据，slot 小时 latch 可能和 key 一样大）。

resize 取全局写 latch 即可；静态哈希还能完全无锁：线性探测的插入就是对空 slot 做一次 CAS，失败就探下一个。

### 2.4 B+Tree：latch crabbing

要防两件事：两个线程同时改一个节点；一个线程遍历时另一个正在分裂 / 合并，使它跟到悬空指针或读不到刚被搬走的 key。

三步：拿父节点 → 拿子节点 → **若子节点 safe 就放掉所有祖先**。safe 只看操作类型：插入「没满」、删除「超过半满」；读不改变大小，不用判。

```
悲观 insert(25)：W 表示写 latch
   [root] W  ──►  [B] W  (B 能吸收上推的分裂键, 放掉 root)
                    │
                    ▼
                  [C] W ──► [F] W  (F 会分裂, 必须留住 C)
   插入完成, 自下而上释放 F → C        释放顺序只影响性能
```

先放靠近根的 latch，能更早放行访问另一侧子树的线程；先放子节点没用，别人还没走到那里。

代价是**每次写都拿根节点写 latch**，高并发下根就是串行点。**乐观协议**改成：按 find 拿 READ latch 到叶子，再对叶子升 WRITE；叶子 safe 就改，不安全就**放掉全部 latch、用悲观协议重来**。分裂合并本就稀少，赌对了省掉一路排他锁。有的实现支持原地 READ 升 WRITE，但要防升级死锁。

### 2.5 叶子扫描：唯一会真死锁的地方

范围扫描沿 sibling 横着走，于是出现**两个方向**的加锁：T1 从 B 扫到 C，T2 从 C 扫到 B，各持一把等对方。latch 无死锁检测，只能约定**兄弟 latch 用 no-wait**：拿不到就释放已持有的、放弃并重试。等多久可按「已做多少工作」调。

写入侧还有配套机制：worker 用**私有 write-set** 记下改了哪些节点和 key，操作结束才放写 latch；中途拿不到 latch 就按 write-set 回滚退出，避免暴露只改了一半的分隔键。

## 3. 对比与权衡

| 实现 | 无竞争开销 | 竞争时行为 | 空间 | 什么时候选它 |
|---|---|---|---|---|
| TAS spin latch | 一条 CAS | 自旋烧 CPU，NUMA 更差 | 几字节 | 临界区极短、竞争低的页内保护 |
| OS mutex (futex) | 约 25 ns | 睡眠让出 CPU，唤醒有延迟 | 内核对象 + 用户态字 | 临界区可能长、竞争不可预测 |
| Reader-Writer latch | 一次原子 + 计数 | 读者并行，写者独占 | 计数 + 两个队列 | 读多写少的节点、页 |
| Optimistic crabbing | 全程 READ + 叶子 WRITE | 分裂时整条路径重来 | 同上 | 分裂稀少、读多写少 |

| 维度 | 悲观 crabbing | 乐观 crabbing |
|---|---|---|
| 下行 latch | 全 WRITE | 全 READ，叶子升 WRITE |
| 根节点 | 每次写都独占 | 只在重试时独占 |
| 失败代价 | 无 | 整条路径白拿 |
| 什么时候选它 | 写密集、分裂频繁 | 读多写少、分裂罕见 |

## 4. 关键数字

- OS mutex 一次 lock/unlock 约 **25 ns**（notes 给的量级）。
- latch 的空间目标按**字节**计，因为要嵌进每个页 / 节点。
- safe 判定：插入看「未满」，删除看「超过半满」（至少撑得住一次借或并）。
- 悲观协议下每次写至少拿一次根节点写 latch，并发上限由根决定；读不需要 safe 判定。

## 5. 工程视角

- **InnoDB**：B+Tree latch 与事务锁是两套东西。索引页有 rw-lock，行锁记在记录头与锁系统；`SHOW ENGINE INNODB STATUS` 的 `SEMAPHORES` 段 `os_waits` 高说明是 latch 争用而非行锁等待，调隔离级别没用。
- **PostgreSQL**：buffer pool 用 LWLock 保护页内容（wait event 是 `LWLock:BufferContent`），access 层另有 per-buffer pin。该 wait event 多说明热页被反复短锁，而非长事务。
- **线上症状**：QPS 上不去但 CPU 有富余，先怀疑热点页 / 根节点 latch；并发升高后延迟反而上升，多半是乐观重试率上升，批量建索引比加线程有效。
- **一条建议**：单调递增主键会让最右叶子持续分裂并排队等 latch；插入密集的表应分散主键或改成批量导入 + 建索引。

## 6. 常见误区

1. **「latch 死锁会被 DBMS 检测并回滚」** → 那是 lock。latch 没有锁管理器，环只能靠获取顺序或 no-wait 重试规避。
2. **「乐观协议总是更快」** → 每次重试都放弃整条路径，分裂频繁时比悲观慢得多。
3. **「叶子扫描不用加锁」** → 读也要 latch，否则可能读到分裂一半的节点或跟到悬空指针。
4. **「slot latch 一定优于页 latch」** → slot 很小时 latch 元数据可能和 key 一样大。
5. **「latch 拿得越久越安全」** → 持有跨 IO 或跨事务会把整棵树拖成串行，长保护是 lock 的职责。

## 7. 自测

**Q1**：latch 与 lock 各保护什么、持有多久？
<details>答案：latch 保护内存数据结构（页、节点），只持有一次临界区；lock 保护逻辑内容（tuple、表），持有整个事务，由锁管理器做死锁检测与回滚。</details>

**Q2**：为什么 latch crabbing 释放祖先的顺序不影响正确性，却影响性能？
<details>答案：持有子节点 latch 时别人到不了该祖先下的其他路径，正确性已保住；先放靠近根的 latch 能更早放行访问另一侧子树的线程。</details>

**Q3**：safe 的判定为什么插入与删除不同？
<details>答案：插入的风险是写满分裂，故「未满」即 safe；删除的风险是低于半满要借或并，故「超过半满」即 safe。两者都是「变更不会上推到父节点」。</details>

**Q4**：乐观协议什么情况下退化，退化后做什么？
<details>答案：叶子不安全（要分裂 / 合并）时，之前拿的 READ latch 全失效，必须释放并用悲观协议拿写 latch 重走。</details>

**Q5**：叶子扫描为什么会死锁？
<details>答案：扫叶沿 sibling 横向加锁，树内则是自上而下，两个方向相遇成环；latch 无死锁检测，所以兄弟 latch 用 no-wait，拿不到就按 write-set 回滚重试。</details>

**Q6**：静态哈希表为何能无锁插入？
<details>答案：线性探测的插入等价于「把空 slot 原子换成 tuple」，一次 CAS 即可；失败说明别人先占了，继续探下一个 slot。</details>

## 8. 与其它讲的关系

- 依赖：[第 08 讲](08-b-plus-trees.md) 的分裂 / 合并与 safe 判据，[第 09 讲](09-index-families.md) 的 skip list 无锁插入（同一种「原子改指针」思路），[第 04 讲](04-memory-management.md) 的 latch 与 pin 之别。
- 被谁用：第 17–18 讲的事务锁常与本讲 latch 混谈，那里才是死锁检测的主场；Project #2 Task #4 加的就是这套协议。
- 对照：Project #2 要求先做对单线程的 split / merge 再加并发；把小页（如 512B）跑出分裂是很实用的调试手段。

## 9. 术语速查

- `latch` — 闩 — worker 间的短临界区原语，只有 READ / WRITE 两模式。
- `lock` — 锁 — 事务间的逻辑保护，有 S / X / 意向锁。
- `latch crabbing / coupling` — 螃蟹式加锁 — 拿子放父，safe 才放祖先。
- `safe node` — 安全节点 — 本次操作不会分裂 / 合并的节点。
- `optimistic latching` — 乐观闩 — 先按读路径下行，叶子不安全才重试。
- `no-wait mode` — 不等待模式 — 拿不到兄弟 latch 就放弃重试。
- `write-set` — 写集合 — worker 私有记录本次修改，失败时回滚。
