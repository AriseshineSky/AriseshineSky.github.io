# 14 · Query Execution II（并行执行：进程模型 / exchange / Morsel 调度）

> CMU 15-445/645 · Fall 2025 · Lecture #14 · 2025-10-22
> 官方：[slides](https://15445.courses.cs.cmu.edu/fall2025/slides/14-queryexecution2.pdf) · [notes](https://15445.courses.cs.cmu.edu/fall2025/notes/14-queryexecution2.pdf) · [video](https://www.youtube.com/watch?v=Kzf1hGjtZOU)
> 本地原文：`raw/text/notes-clean/14.txt` → 逐字重排；字幕 `raw/text/transcript-clean/14.txt`

**一句话**：并行执行把一个查询切成多个 worker：进程/线程模型决定谁被调度，exchange 决定数据怎么汇合，morsel 调度决定如何在不抢全局锁的前提下让所有核都忙；而磁盘本身不并行时，加 worker 只会更慢。

## 1. 问题从哪来

前面所有执行讨论都假设单 worker。真实系统把数据摊到多个 CPU 核、插槽、GPU、磁盘或机器上，为的是处理单机放不下的数据、提高性能、增加冗余。并行分两类：**inter-query** 让不同查询同时跑，提吞吐；**intra-query** 让一个查询内部并行，降延迟。

并行与分布式要分清：并行资源物理上很近、高速互联、通信便宜可靠；分布式可能跨机架或数据中心、走慢网，通信成本与故障不可忽略。对应用两者都应是单一逻辑库：同一条 SQL 结果必须相同。

## 2. 核心机制

### 2.1 进程模型：谁在跑查询

- **Process per worker**：每个 worker 是独立 OS 进程，靠 OS 调度器分派，全局结构放共享内存。单进程崩溃不拖垮全库，但共享页要复制、共享内存难维护。DB2、Postgres、Oracle 是代表。
- **Thread per worker**：单进程多线程，DBMS 自己调度（可能保留 dispatcher 线程）。上下文切换更便宜、无需共享内存段；代价是一个线程崩溃可能带走整个进程。近二十五年的系统基本都这样，但**线程模型不等于支持 intra-query 并行**：MySQL 能并发跑很多查询，单条查询仍只用一个 worker。
- **Embedded**：DBMS 跑在应用地址空间，线程与调度由应用负责；SQLite、RocksDB、DuckDB。

调度上 DBMS 比 OS 知道得多：几个 task、几个核、绑哪些核、输出写哪，都由它决定。

### 2.2 Inter-query：查询之间并行

多个查询同时跑，提高吞吐。只读几乎不需协调；并发写要处理冲突（第 17 讲）。多数系统先来先服务。

### 2.3 Intra-operator：水平切数据，用 exchange 汇合

把一个算子拆成独立实例，各处理不相交的数据子集（按页、范围或哈希），再插入 **exchange** 做汇合。exchange 是执行器引入、关系代数里没有的屏障：等所有孩子交齐才让上层继续。

```
        Project
           |
        Exchange  (Gather：3 路合成 1 路)
        /   |   \
   Filter Filter Filter
     |      |      |
   A#1    A#2    A#3        <- 同一张表的三段
```

三种 exchange：

- **Gather**：多流合成一流，最常见；PostgreSQL 的 `Gather` 就是它。
- **Distribute**：一个输入流拆成多个输出流。
- **Repartition**：多输入多输出，数量不必相等，用来调并行度；BigQuery 每个 pipeline 后都做一次，便于运行时扩缩。

exchange 不一定阻塞：上层能边收边算时（如流式聚合）可流水，只有 join build 侧必须等齐。

### 2.4 并行算子：以 grace hash join 为例

分区阶段本身可并行；之后每个 worker 负责一对分区做 build/probe，哈希已把可能匹配的元组送到同一分区，**worker 间无需通信**。哈希表可全局也可私有，后者更快但更占内存。扫描按页切、聚合先局部再合并，同理。

### 2.5 垂直并行与 bushy

**Inter-operator（垂直）并行**让不同 worker 同时跑计划的不同段，不物化、直接流水，流处理最常用；例子是一个 worker 做 join，另一个对输出调用慢 UDF。代价是跨 worker 拷贝，比融合进循环贵。

**Bushy** 混合两者：4 表 join 切成 4 个 fragment，`A⋈B` 与 `C⋈D` 同时跑再汇合。并行度高但搜索空间大，只有 SQL Server、DB2、Oracle 常生成；多数系统仍给 left-deep。

### 2.6 Morsel 调度：共享状态下的替代方案

有些算子必须共享全局哈希表或聚合表，用互斥锁保护会让所有核排队等同一把锁，加核反而更慢。**Morsel-driven** 把输入切成小片（morsel）放进无锁队列，固定 worker pool 抢；每个 worker 对分到的 morsel 建**私有**状态，最后合并。热路径无全局锁，粒度小所以负载均衡好，也便于绑 NUMA 本地内存。该模型由 HyPer 提出、DuckDB 采用；notes 未展开，属工程实践。

**NUMA** 下每个 socket 有本地内存，跨 socket 访问更慢；让 worker 只读本地分区、写本地内存即可避免，前提是表按 range/hash 分区。

### 2.7 I/O 并行：磁盘不并行，CPU 再多也没用

多 worker 不会提升磁盘带宽，甚至更差：同时访问磁盘不同段会把顺序 IO 变成随机 IO。

- **RAID 0**：条带化，页轮流落盘，带宽随盘数增长；丢一块盘就丢对应分片（课堂 6 页 3 盘例子是三分之一）。
- **RAID 1**：镜像，每页写所有盘，读可选副本均衡；写要等所有副本落盘，写慢但持久性最好。
- 硬件 RAID 对 DBMS 透明；软件实现（如 Oracle）能感知盘位置与故障影响，更灵活但少见。
- **Database partitioning**：按库、表、范围或哈希把数据切到不同盘，应用仍只看到逻辑表；恢复日志通常仍共享。

## 3. 对比与权衡

| 进程模型 | 上下文切换 | 崩溃隔离 | 共享状态 | 什么时候选它 |
|---|---|---|---|---|
| Process per worker | 贵 | 好，崩溃不影响全库 | 需共享内存 | 追求稳定、代码基于 fork |
| Thread per worker | 便宜 | 差，线程崩溃可能带走进程 | 天然共享 | 现代单机 DBMS 默认 |
| Embedded | 由应用决定 | 由应用决定 | 同地址空间 | 单机分析、库内嵌到应用 |

| 并行方式 | 并行度来源 | 协调成本 | 什么时候选它 |
|---|---|---|---|
| Intra-operator | 切数据 | 一次屏障 | 大表扫描、分区友好的 join（最常用） |
| Inter-operator | 不同段同时跑 | 跨 worker 拷贝 | 慢 UDF、流式处理 |
| Bushy | 上述两者混合 | 多个 exchange | 高端系统、复杂多表 join |

| Exchange | 输入到输出 | 什么时候用 |
|---|---|---|
| Gather | 多到一 | 汇总结果、单点输出 |
| Distribute | 一到多 | 把单流拆给多个 worker |
| Repartition | 多到多 | 改变并行度、按 key 重分布 |

## 4. 关键数字

- 课堂 RAID 例子：**6** 页、**3** 盘；RAID 0 丢一盘损失三分之一。
- 并行 hash join 每个 worker 负责**一对**分区，分区数即并行度上限。
- bushy 例子把 4 张表的 join 切成 **4** 个 fragment。
- 水平并行的示例把表 A 切成 **3** 段，交给 **3** 个 worker。

## 5. 工程视角

- **PostgreSQL**：进程模型，并行查询靠 `Gather` / `Gather Merge` 汇合；`max_parallel_workers_per_gather` 控制单查询 worker 数，表可覆盖。每个 worker 是独立进程，共享状态走共享内存，扩 worker 的收益比线程模型更早饱和。
- **Spark**：exchange 就是 shuffle，`spark.sql.shuffle.partitions` 决定并行度；分区太多碎、太少倾斜，AQE 会在运行时合并小分区。
- **Trino**：stage 间用 exchange 物化，stage 内 pipeline 并行；partition 数就是 task 数，广播 join 是 Distribute 的变体。
- **DuckDB**：morsel-driven，线程数默认跟随核数，这是它单机多核扩展性好的原因之一。
- **MySQL**：只支持 inter-query 并行，单条查询固定一个 worker，所以大分析查询打不过列存系统。
- **一条建议**：先确认瓶颈是 CPU 还是 IO。`EXPLAIN (ANALYZE, BUFFERS)` 里 worker 的 `actual time` 重叠不多、或 `Buffers` 很高，说明并行没起来或卡在 IO；此时加 worker 只会加重竞争。

## 6. 常见误区

1. **「多线程等于查询内并行」** → 线程模型只说明请求怎么承载；MySQL 并发很多查询，单查询仍单 worker。
2. **「worker 越多越快」** → 磁盘是瓶颈时更慢，锁竞争与拷贝也吃收益。
3. **「exchange 一定阻塞」** → 只有 pipeline breaker 要等齐，流式算子可边收边算。
4. **「并行 hash join 要共享哈希表」** → 分区把匹配元组送到同一 worker 后，每个 worker 可完全私有。
5. **「分区只影响存储」** → 它还决定并行度、NUMA 亲和与倾斜。
6. **「RAID 0 只是更快」** → 无冗余，丢一盘丢对应分片。

## 7. 自测

**Q1**：process 与 thread per worker 的故障边界？
<details>答案：进程模型下单个 worker 崩溃只影响自己；线程模型下一个线程崩溃可能带走整个进程。线程切换更便宜。</details>

**Q2**：Gather、Distribute、Repartition 各改变什么？
<details>答案：Gather 多流合一；Distribute 一流拆多；Repartition 多流重分布，可改变并行度。</details>

**Q3**：并行 hash join 为什么不需要 worker 通信？
<details>答案：同一哈希函数把两表的匹配元组送到同一分区，每个 worker 只处理自己那对分区。</details>

**Q4**：互斥锁何时让扩展性归零？morsel 怎么绕开？
<details>答案：所有 worker 都更新同一张全局表时，锁把并行变成串行。morsel 切小片、每 worker 建私有状态，最后合并。</details>

**Q5**：NUMA 为什么影响并行查询？
<details>答案：跨 socket 访存更慢；worker 读到远端内存时延迟与带宽都变差。按分区绑定本地内存可避免。</details>

**Q6**：RAID 0 与 RAID 1 的取舍？
<details>答案：RAID 0 条带化，带宽高但无冗余；RAID 1 镜像，读可均衡、持久性好，但写慢、容量利用率低。</details>

## 8. 与其它讲的关系

- 依赖：[第 13 讲](13-query-execution-1.md) 的 pipeline 与 pipeline breaker（exchange 切的就是 pipeline）、[第 12 讲](12-join-algorithms.md) 的 grace hash join（并行版按分区拆）。
- 被谁用：第 17 讲的并发写冲突；分布式数据库把 partition 与 exchange 扩到多机。
- 对照：Project #3 只做单线程 executor；并行执行是后续工程问题。

## 9. 术语速查

- `inter-query / intra-query` — 查询间 / 内并行 — 吞吐 vs 延迟。
- `exchange` — 交换算子 — 汇合或切分 worker 的数据流。
- `Gather / Distribute / Repartition` — 汇总 / 分发 / 重分布。
- `intra-operator` — 算子内并行 — 同一算子切数据。
- `inter-operator` — 算子间并行 — 不同段同时跑。
- `bushy parallelism` — 浓密并行 — 水平与垂直混合。
- `morsel` — 数据片 — 小任务单元，配无锁队列。
- `NUMA` — 非统一内存访问 — 跨 socket 访存更慢。
- `RAID 0 / 1` — 条带 / 镜像 — 带宽与冗余的取舍。
