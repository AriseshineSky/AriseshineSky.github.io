# 24 · Distributed Database Systems II（分布式数据库（二）：原子提交、CAP 与分布式 Join）

> CMU 15-445/645 · Fall 2025 · Lecture #24 · 2025-12-01
> 官方：[slides](https://15445.courses.cs.cmu.edu/fall2025/slides/24-distributed2.pdf) · [notes](https://15445.courses.cs.cmu.edu/fall2025/notes/24-distributed2.pdf) · [video](https://www.youtube.com/watch?v=pQh5fka3FC0)
> 本地原文：`raw/text/notes-clean/24.txt` → 逐字重排；字幕 `raw/text/transcript-clean/24.txt`

**一句话**：跨节点提交要把「全票通过」变成一次不可反悔的决定：2PC 用全票换简单，代价是阻塞与协调者单点；Paxos/Raft 用多数派换可用；分析型的瓶颈则从 join 算法变成 shuffle。

## 1. 问题从哪来

第 23 讲把数据切开了，但事务碰到两个分片时谁说了算还没解决。

朴素做法一：各分片自己提交。T 在 A 分片扣款成功、在 B 分片入账失败，钱就消失了；反过来凭空多一笔。这就是部分提交，原子性在节点边界上断掉。

朴素做法二：先做一处、成功再通知别人。通知可能丢或晚到，接收方重启后不知道该不该补做。

所以需要一个协议让所有参与者对「提交还是中止」达成一致，且决定不可反悔；这叫原子提交（atomic commit），分布式系统课里叫共识（consensus）——都是给一组操作定一个所有节点都认的顺序。

## 2. 核心机制

### 2.1 共同结构与三条性质

每个节点上有一个 **RM（resource manager）** 管本地数据与锁，协议只负责让这些 RM 对结局达成一致。

```
   working ──commit request──> prepared ──all yes──> committed
      |                          |                     |
      |                     any no / timeout            |
      v                          v                     v
   aborted <──────────────────────┘                  (终态)
```

三条性质：**stability** 决定做出后不能改；**consistency** 恢复后所有 RM 结局相同；**liveness** 只要足够多节点活着就能推进，哪怕一直 abort。

### 2.2 2PC：全票通过

协调者发 `Prepare`，参与者检查约束、锁、日志后回 `OK` 或 `Abort`；全 OK 发 `Commit`，否则发 `Abort`。

```
client        coordinator            participants
  |--commit-->|                          |
  |           |--prepare--------------->|  P1  P2  P3
  |           |<--ok-------------------|  ok  ok  ok
  |           |--commit--------------->|
  |           |<--ok-------------------|
  |<--ack-----|                          |
```

细节：任一参与者回 `Abort`，协调者立刻进中止阶段并**立即**回应用「已中止」，不等其余投票与回滚。参与者崩溃未投票，协调者当它投了 abort。投票与决定都要写日志，否则重启后不知道自己投过什么。

**阻塞点**：协调者在发出 Prepare 之后、决定落盘之前崩溃。参与者已投 OK、锁未释放，既不能提交（不知别人投了什么）也不能单方面中止（可能有人已收到 Commit）。协调者本身也是单点，它挂了期间资源全锁住。

两个优化：**early prepare voting**（确定是最后一条查询时把票搭在响应里）、**early acknowledgement**（拿到全票先回应用「已提交」）。

### 2.3 Paxos / Raft：多数派

Paxos 把角色换成 proposer 与 acceptor：proposer 提议一个值（如「提交」），acceptor 若没答应过更高编号的提议就同意，多数派同意即通过。它不要求全票，少数节点挂掉仍能推进。Raft 是工程化版本：选 leader 负责提议、定期续租，选举时日志最完整的节点胜出。

两者与 2PC 的关系有个精确说法：**2PC 是 Paxos 的退化情形**（`2F+1` 个协调者取 `F=0`）。所以 2PC 少一次往返、快，但不耐协调者故障；Paxos/Raft 多一次往返，换到「多数派活着就能继续」。

### 2.4 CAP 与 PACELC

CAP：线性一致、可用、分区容忍三者不可同时满足。分区不是可选项，所以真正的选择是分区时选 C 还是 A。

- 选 C（传统库与 NewSQL）：少数派停写，等多数派恢复。
- 选 A（多数 NoSQL）：两侧继续写，恢复后合并冲突（后写者赢最常见）。

PACELC 补上平时那一半：**P**artition 时在 **A**/**C** 之间选，**E**lse 在 **L**（延迟）与 **C** 之间选。同步复制在 E 段选 C，Kafka `acks=all` 同理，Redis 异步复制选 L。

### 2.5 两条工程路线：Percolator 与 Calvin

（本讲 notes 未展开，属旧版课程与工业界背景。）

**Percolator**（Google，建在 Bigtable 上）本质是 2PC + 全局时间戳服务：先在本地写锁与带时间戳的数据，全部成功才提交；时间戳服务提供快照读的一致性点。协调职责分散到客户端，代价是每次提交要走时间戳服务，还要后台清锁。

**Calvin** 走确定性路线：定序器先给事务分配全局顺序并写日志，各节点按同一顺序确定性执行。顺序事先定好，执行阶段不需要分布式锁或 2PC；代价是事务必须在定序前知道读写集，冲突只能中止重排。

### 2.6 分布式 Join

先把两张表的相关元组弄到同一节点，再跑第 12 讲的三种本地 join。四种情形按代价排序：

1. 一侧全量复制、另一侧按 join key 分区 → 各节点本地 join 后汇总。
2. 两侧都按 join key 分区且边界对齐 → 同样本地 join。
3. 分区键不同但一侧很小 → **broadcast join**，退化成情形 1。
4. 都不按 join key 分区且都很大 → **shuffle join**：按 join key 重分区后退化成情形 2；磁盘放不下就失败。

```
shuffle join:
  node1 [R@p1] [R@p2]   --hash(k)-->  node1 收 k∈[0,3)
  node2 [R@p3] [R@p4]                 node2 收 k∈[4,7)
  各自本地 join，再汇总到协调节点 union
```

**semi-join** 是省搬运的常用手段：先在一侧算出需要的 key 集合（甚至只发 Bloom filter），另一侧过滤后再搬。**shuffle** 是通用算子，等价于第 14 讲的 repartition exchange：让上下两个 stage 的并行度解耦，也能在发现倾斜后重新分区。分析型负载的真瓶颈往往不是 join 算法，而是 shuffle 的字节数。

## 3. 对比与权衡

| 协议 | 往返 | 协调者故障 | 需要全票 | 什么时候选它 |
|---|---|---|---|---|
| 2PC | 少（2 轮） | 阻塞，等人恢复 | 是 | 同机房、故障少、要低延迟 |
| Paxos | 多（提议 + 接受） | 多数派活着即可 | 否 | 跨机房、要容忍少数派故障 |
| Raft | 多（含选主） | 多数派活着即可 | 否 | 同上，实现更成熟 |

| Join 情形 | 网络搬运量 | 前置条件 | 什么时候选它 |
|---|---|---|---|
| 一侧复制 + 一侧分区 | 最小 | 有天然小表 | 维表 join |
| 双侧同键分区 | 最小 | 建表时按 join key 分区 | 查询模式固定 |
| broadcast | 小表 × 节点数 | 一侧足够小 | 小表 join 大表 |
| shuffle | 两表都重分布 | 无 | 临时大表 join，最贵 |

## 4. 关键数字

- 协议时间线：2PC **1970s**、3PC **1983**、Viewstamped Replication **1988**、Paxos **1989**、Raft **2013**。
- Paxos 用 `2F+1` 个协调者，容忍 `F` 个故障；2PC 相当于 `F=0`。
- 法定人数惯例：`R + W > N` 才能保证读写集合相交。
- 分布式 join **4** 种情形，只有前两种不必搬数据。

## 5. 工程视角

- **MySQL 半同步**：主库提交后等至少一个从库确认收到 binlog 才返回；`rpl_semi_sync_source_timeout` 超时后退化成异步——在延迟与不丢之间留了自动降级开关。要真不丢，还得 `sync_binlog=1` 且从库 relay log 刷盘，否则「收到」不等于「持久」。
- **Kafka 与 2PC**：Kafka 的事务不是跨系统 2PC，而是 transaction coordinator + markers + 幂等 producer，把一批消息与消费位点原子写进同一分区日志；跨库与 Kafka 的一致仍要 2PC 或 outbox。它用 KRaft 管元数据，那是共识不是事务提交。
- **Spanner / CockroachDB / TiDB**：都用多数派复制 + leader 租约提交，用 TrueTime 或混合逻辑时钟排序；跨分片事务仍是 2PC，只是协调者被复制，不再单点。
- **HTAP**：TiDB 用 TiKV 存行、TiFlash 存列副本，靠 Raft 学日志同步；SingleStore 用行存 + 列存两套引擎。共同点是把 OLAP 隔离到列式副本。
- 建议：先确认跨分片事务比例与机房拓扑。同机房冲突少时 2PC 两次往返通常比 Paxos 划算；跨地域先算光速，再决定是否拆小事务。

## 6. 常见误区

1. **「2PC 保证强一致所以更好」** → 它只保证原子提交，协调者挂了两个阶段都动不了。
2. **「Paxos 能替代 2PC 的一切」** → 约束与唯一键检查必须在提议前完成，多数派通过后无法反悔。
3. **「CAP 可以放弃 P」** → 分区是物理事实，只能选分区时的 C 或 A。
4. **「半同步等于不丢」** → 超时退化异步，且「收到日志」与「落盘」是两件事。
5. **「分布式 join 的瓶颈是算法」** → 通常是 shuffle 的搬运量与倾斜。

## 7. 自测

**Q1**：2PC 从哪一刻开始阻塞？
<details>答案：参与者投 OK 后、决定落盘前，既不能提交也不能单方面中止。</details>

**Q2**：参与者崩溃时为何默认它投 abort？
<details>答案：无法确认它是否写了本地；放行提交可能造成部分提交。</details>

**Q3**：Paxos 为何能在少数节点故障时继续？
<details>答案：只要多数派同意；两个多数派必相交，不会出现相反决定。</details>

**Q4**：CAP 里的 C 指什么？
<details>答案：线性一致：写完成后后续读都能看到该写或其后的写，读返回后不会倒退。</details>

**Q5**：PACELC 的 E 段说什么？
<details>答案：无分区时仍要在延迟与一致性间取舍，同步复制选 C 付 L。</details>

**Q6**：广播 join 与 shuffle join 的边界？
<details>答案：一侧小到能复制到所有节点就广播；两侧都大且都不按 join key 分区才需 shuffle。</details>

## 8. 与其它讲的关系

- 依赖：[第 23 讲](23-distributed-databases-1.md) 的分区与复制、[第 21 讲](21-write-ahead-logging.md) 的日志（投票与决定要落盘）、[第 12 讲](12-join-algorithms.md) 的本地 join。
- 被谁用：[第 25 讲](25-systems-potpourri.md) 把这里的取舍落到 PostgreSQL、MySQL、ClickHouse、Redis 的具体选择上。
- 对照：Project #4 的 2PL 是单机版；锁表换成跨节点协调就是 2PC 的骨架。

## 9. 术语速查

- `2PC` — 两阶段提交 — prepare 投票 + commit/abort。
- `coordinator / participant` — 协调者 / 参与者 — 前者拍板，后者投票。
- `Paxos / Raft` — 共识协议 — 多数派同意即可推进。
- `leader lease` — 领导者租约 — 租期内只有一个 leader。
- `CAP / PACELC` — — 分区时 C/A，否则 L/C。
- `Percolator` — — Bigtable 上的 2PC + 全局时间戳。
- `Calvin` — 确定性执行 — 先定序，再确定性执行。
- `broadcast / shuffle join` — 广播 / 重分区 — 搬运方式不同。
- `semi-join` — 半连接 — 只搬需要的 key 或 Bloom filter。
