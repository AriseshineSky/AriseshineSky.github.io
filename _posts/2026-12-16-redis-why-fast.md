---
title: "Redis 为什么快：和谁比、快在哪、成本在哪"
date: 2026-12-16 15:20:00 -0600
categories: [redis, performance]
tags: [redis, performance, memory, event-loop, benchmarking, memcached, database]
description: >-
  “Redis 快”是对比句：比关系数据库的 SQL 路径快，比磁盘/跨进程访问快，但不一定比本地缓存快，
  也不一定比多线程 Memcached 吞吐高。这篇拆开 Redis 快在内存、数据结构、事件循环、原子命令、
  协议与 pipeline，再列出会把它变慢的边界：网络 RTT、大 key、慢命令、阻塞脚本、持久化与单核。
---

> 专栏入口：[Redis 深度研究](/learning/redis/)。
> 官方文档访问日期 **2026-12-16**；本机 `redis-server 7.2.5`。
> 上一篇：[Redis 全景：应用场景、优势与局限](/posts/redis-overview/)；下一篇：[单线程与多核](/posts/redis-single-thread-and-multicore/)。

"Redis 为什么快？"如果只答"因为它是内存数据库"，只回答了四分之一。Redis 的快是**和访问路径相比**的：
和关系数据库的 SQL 层 + 磁盘/缓冲池相比，和跨进程 RPC 相比，和落盘队列相比；但它和本地进程内缓存比，
还要多一次网络 RTT；和 Memcached 比，也不一定在所有 workload 上吞吐更高。

这篇先定义"和谁比"，再拆 Redis 内部的快路径，最后列会把快变成慢的边界。

## TL;DR

- Redis 快是**对比**：比走 SQL/磁盘的数据库快两三个数量级；比本地内存缓存慢在多了网络 RTT；比多线程
  Memcached 不一定吞吐更高，Redis 的强项是数据结构、原子脚本、持久化和集群能力。
- 快在五件事：**全内存**、**为操作定制的数据结构**、**单线程事件循环 + 非阻塞 I/O**、**原子命令/Lua
  省掉应用层锁与多次 RTT**、**简单协议 + pipeline**。
- 单线程命令执行避免了锁竞争和上下文切换，也让"一条命令原子"成立；代价是慢命令会阻塞所有客户端，
  且一个实例只能用满一个核执行命令（I/O 线程只分担网络读写，见下一篇）。
- 会变慢的地方：网络 RTT（尤其跨 AZ）、连接池耗尽/频繁重连、单命令 round trip、大 key、`KEYS`/
  全量遍历、长 Lua、持久化 `fork`/fsync、内存换页、淘汰抖动、单核 CPU 饱和、TLS、pipeline 没用上。
- 性能测试要测 **p50/p99 + 真实读写比例 + 真实 value 大小 + 真实并发连接 + 是否 pipeline**；
  只跑 `redis-benchmark -t set,get` 的 QPS 不能代表生产。

<details markdown="1">
<summary>English</summary>

"Redis is fast" is comparative: faster than SQL/disk-backed databases by orders of magnitude, slower than an in-process cache because of a network RTT, and not necessarily higher throughput than a multi-threaded Memcached. Inside Redis the fast path is RAM, operation-specific data structures, a single-threaded event loop with nonblocking I/O, atomic commands/Lua that avoid application locks and extra round trips, and a simple protocol with pipelining. It gets slow with network RTT (cross-AZ), connection pool exhaustion, large keys, `KEYS`/full scans, long Lua, persistence fork/fsync, memory pressure, single-core saturation and TLS. Benchmarks must use realistic values, ratios, concurrency and p99.

</details>

## 一、和谁比？

| 对比对象 | Redis 的位置 | 主要差异 |
| --- | --- | --- |
| **MySQL / PostgreSQL** | 简单 key 访问快 1–3 个数量级；复杂查询不占优 | DB 要解析 SQL、执行计划、维护索引/Buffer Pool/WAL/事务隔离；Redis 是内存结构直接操作；但 DB 有 SQL/JOIN/强事务/持久化 |
| **本地进程内缓存**（如 Ruby Hash/`Concurrent::Map`/Caffeine） | 本地缓存更快 | 本地缓存没有网络 RTT 和序列化，但无法跨进程共享、容量受进程限制、缓存一致性和失效困难 |
| **Memcached** | 两者都是内存缓存；Redis 功能面更广 | Memcached 多线程模型在超大并发/简单 KV 下吞吐可能更高；Redis 单线程命令执行、支持更多数据结构和脚本，Redis 6+ 可用 I/O 线程优化网络 |
| **Kafka / RabbitMQ** | 消息场景不是同一层 | Kafka 为高吞吐日志流设计，持久化/分区/消费组更强；Redis Streams/Pub/Sub 更轻量，适合小规模或低延迟场景 |
| **磁盘数据库/对象存储** | 访问延迟完全不同 | Redis 内存操作；磁盘系统有持久化保证但延迟高 |

所以正确的表述是：**Redis 适合把"按 key 的低延迟访问与原子操作"从数据库/磁盘路径里拿出来的场景**，
而不是笼统地说"Redis 比数据库快，所以数据库没用"。

<details markdown="1">
<summary>English · Compared with what?</summary>

Redis is 1–3 orders of magnitude faster than SQL/disk databases for simple key access, but lacks SQL/JOIN/strong analytics. An in-process cache is faster (no network RTT) but cannot be shared across processes easily. Memcached may beat Redis in simple KV throughput under very high concurrency, while Redis offers richer structures and scripting. Kafka/RabbitMQ serve different messaging semantics; Redis Streams/PubSub are lighter. The right framing is moving key-addressed low-latency operations out of the database path, not replacing databases.

</details>

## 二、Redis 快在哪：五条路径

### 2.1 全内存访问

Redis 的工作数据集常驻内存，操作不需要磁盘 seek、页缓存换入或 SQL 层的解析/优化。
持久化（RDB/AOF）发生在后台或可配置的 fsync 中，不逐条走磁盘路径（`appendfsync always` 除外）。

注意：内存快不代表没有成本——大 key、频繁分配/释放、内存碎片、过期删除和 `fork` 的 COW
都会影响延迟。

### 2.2 数据结构与命令是一起设计的

Redis 不是"把任意对象序列化扔进一个 dict"：

- String：二进制安全，适合缓存、计数（`INCR`）、位图（Bitmap）；
- Hash：字段级读写（`HGET/HSET`），适合对象与计数；
- List：双端队列，适合轻量队列/最新列表；
- Set：去重与集合运算；
- ZSet：跳表 + 哈希，适合排行榜、范围查询、延迟队列；
- Stream：追加日志 + 消费组；
- HyperLogLog：基数估算，固定内存；
- Geo：基于 ZSet 的位置查询。

这些结构直接提供 O(1)/O(logN) 操作，应用不需要把大对象读回来再算，从而省掉 RTT、网络带宽和
应用层 CPU。

### 2.3 单线程事件循环 + 非阻塞 I/O

Redis 主线程通过 `epoll`/`kqueue` 等多路复用监听大量连接，事件就绪后读取命令、执行、写回。
单线程执行命令的好处：

- 不需要对共享数据结构加锁，没有锁竞争/死锁；
- 没有线程切换和缓存行在核间迁移；
- 命令天然是原子的：`INCR`、`SET NX`、`LPUSH` 不会和另一条命令交错；
- 模型简单，延迟可预测（没有锁等待）。

但这是"命令执行单线程"，不是"整个进程只有一个线程"：
Redis 4.0 起有后台线程做 `UNLINK`/异步释放、关闭文件、AOF fsync 等；Redis 6.0 起有可选的
`io-threads` 做网络读写和协议解析；RDB/AOF rewrite 还会 `fork` 子进程。命令执行本体仍然由主线程
串行完成，详见 [单线程与多核](/posts/redis-single-thread-and-multicore/)。

### 2.4 原子命令、Lua 与"少一次 RTT"

很多 Redis 场景的性能收益不是执行快，而是**把多次操作合成一次**：

- 应用里 `GET` → 判断 → `SET` 需要 2 次以上 RTT，而且并发下有竞态；`SET NX PX` 一条命令一次往返；
- 库存"检查 + 扣减"用 Lua/Function 在服务端原子完成，避免应用锁和重试；
- 排行榜更新 + 读取可以用 pipeline 批量发送，减少系统调用与网络往返；
- 用 `MSET`/`MGET`/`ZADD` 批量命令减少 round trip。

关键指标是**RTT 次数**而不是 Redis 单条命令的纳秒数：一次跨 AZ RTT 可能是 1–5 ms，而 Redis 内部
`GET` 只有微秒级。

### 2.5 协议与 pipeline

RESP 协议简单、解析快；客户端可以在一个 TCP 连接上 pipeline 多条命令，Redis 按序处理并批量返回。
慢客户端或未用 pipeline 是常见"Redis 看起来慢"的原因：应用每次只发一条命令、等回复、再发下一条，
RTT 被放大 N 倍；连接池还会成为并发瓶颈。

<details markdown="1">
<summary>English · The five fast paths</summary>

1. Data lives in RAM; operations avoid disk seek, SQL parsing/planning and page faults.
2. Data structures are purpose-built (String, Hash, List, Set, ZSet, Stream, HyperLogLog, Geo), enabling server-side O(1)/O(logN) operations and avoiding RTT/app CPU.
3. One event-loop thread executes commands, removing locks/context switches and making single commands atomic; I/O threads and background threads are separate from command execution.
4. Atomic commands, Lua/Functions and multi-key commands collapse multiple round trips; network RTT often dominates.
5. RESP is simple, pipelining and multiplexing amortize syscalls/RTT.

</details>

## 三、什么情况下 Redis 会变慢

### 3.1 网络与连接

- 跨可用区/跨地域 RTT 成为主要延迟；
- 每条命令一次 round trip，没有用 pipeline；
- 连接池过小/租借等待、连接泄漏或频繁重连；
- TLS 握手/加解密开销；
- 输出缓冲区大（慢客户端/大结果集）。

### 3.2 慢命令与大 key

- `KEYS *`、`FLUSHALL`、`FLUSHDB`、`SAVE`、`DEBUG SLEEP` 等阻塞主线程；
- `HGETALL`/`SMEMBERS`/`LRANGE` 遍历大集合；
- 大 key 的 `DEL`/过期删除造成长尾（可用 `UNLINK` 异步释放）；
- 大 Lua 脚本/长时间 `EVAL`/FCall 阻塞所有请求；
- `SORT`、`ZUNIONSTORE` 等 O(N)/O(N logN) 操作。

用 `SLOWLOG GET`、`LATENCY DOCTOR`、`INFO commandstats`、`MEMORY USAGE`、`redis-cli --bigkeys`
定位，不要把大 key 留到生产才发现。

### 3.3 持久化与 fork

- `BGSAVE`/AOF rewrite 需要 `fork`，会复制页表并 COW；内存大、写入频繁时会造成延迟毛刺；
- `appendfsync always` 每条写命令同步磁盘，吞吐下降；
- AOF rewrite 期间的 I/O/CPU 占用；
- 磁盘慢或写满会导致 fsync/写入阻塞。

### 3.4 内存与淘汰

- 达到 `maxmemory` 后触发淘汰，淘汰本身消耗 CPU，也可能把热点/业务 key 淘汰；
- 内存换页（swap）会让延迟爆炸；
- 碎片率高（`mem_fragmentation_ratio`）导致额外内存；
- 过期 key 集中投放过快，主动过期/惰性删除产生抖动。

### 3.5 单核 CPU 饱和与热 key

- 所有命令在单线程执行，单实例的 CPU 上限就是单核；`INFO` 的 `used_cpu_sys/user` 可以看出饱和；
- 单个 key 极高 QPS 会打满一个分片（Cluster 也无法把单 key 拆开）；需要本地缓存/分片 key/读写优化；
- 多核 CPU 不会自动让一个 Redis 实例的命令执行并行——要用多实例/Cluster。

<details markdown="1">
<summary>English · What makes Redis slow</summary>

Network RTT (especially cross-AZ), per-command round trips without pipelining, pool exhaustion/reconnects, TLS, and large output buffers. Blocking/slow commands (`KEYS`, `FLUSHALL`, `SAVE`), huge collections, big-key deletes/expiry, long Lua. Persistence fork/COW and fsync latency. Memory pressure, eviction, fragmentation and swapping. Single-core CPU saturation and hot keys — one Redis instance's command execution cannot use multiple cores; scale with multiple instances/Cluster.

</details>

## 四、怎么正确测 Redis

1. **先测网络基线**：`redis-cli --latency` / 客户端到 Redis 的 RTT，空载 p99 是多少。
2. **再测真实 workload**：读写比例、value 大小分布（小对象/大 Hash/大 String）、key 分布（是否有热 key）、连接数、是否 pipeline。
3. **看分位数，不只看平均值**：吞吐（ops/s）要配 p99/p999 延迟；关注尖刺是否来自 fork/fsync/过期/淘汰。
4. **控制客户端瓶颈**：单线程客户端/单连接会成为瓶颈，使用连接池与多线程客户端；benchmark 时让压测端足够。
5. **线上观测**：`SLOWLOG`、`LATENCY`、`INFO`（`instantaneous_ops_per_sec`、`used_cpu_*`、`memory`、`stats`）、
   `CLIENT LIST`、`COMMANDSTATS`、`--hotkeys`/`--bigkeys`（按需，避免业务高峰）。

> 不要拿单机 `redis-benchmark -t set,get` 的数字直接承诺生产容量；真实瓶颈常常是 RTT、连接池、
> 大 key 和应用序列化。

<details markdown="1">
<summary>English · How to benchmark</summary>

Measure network baseline first, then realistic workload (read/write mix, value sizes, hot keys, concurrency, pipelining). Track p99/p999 and spikes from fork/fsync/expiry/eviction, not only average throughput. Make sure the benchmark client itself is not the bottleneck. In production watch SLOWLOG, LATENCY, INFO, CLIENT LIST, COMMANDSTATS, hot/big keys.

</details>

## 参考

- [Redis 官方文档](https://redis.io/docs/latest/)
- [Redis data types](https://redis.io/docs/latest/develop/data-types/)
- [Redis latency monitoring](https://redis.io/docs/latest/operate/oss_and_stack/management/optimization/latency/)
- [Redis 6.0 IO threads（redis.conf 注释）](https://github.com/redis/redis/blob/7.2.5/redis.conf)
- 专栏其他章节：[Redis 单线程与多核](/posts/redis-single-thread-and-multicore/)、[Redis 锁](/posts/redis-distributed-lock/)、[Redis Cluster](/posts/redis-cluster/)
