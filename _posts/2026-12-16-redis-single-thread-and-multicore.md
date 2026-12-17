---
title: "Redis 单线程与多核：主线程、I/O 线程和后台线程到底谁在干活"
date: 2026-12-16 15:30:00 -0600
categories: [redis, performance]
tags: [redis, threading, event-loop, io-threads, multicore, bio, latency]
description: >-
  “Redis 是单线程”只说了命令执行这一半：主线程跑事件循环并串行执行命令；Redis 4.0 起有 bio 后台线程
  做异步释放/关闭文件/fsync；Redis 6.0 起可选 io-threads 分担网络读写与协议解析；RDB/AOF rewrite 会 fork。
  这篇解释为什么这样设计、单实例为什么吃不满多核、以及多核应该怎么扩（多实例/Cluster/客户端路由）。
---

> 专栏入口：[Redis 深度研究](/learning/redis/)。
> 对照：本机 `redis-server 7.2.5` 的 `redis.conf` 与官方文档（访问日期 **2026-12-16**）。
> 上一篇：[Redis 为什么快](/posts/redis-why-fast/)；下一篇：[Redis 锁](/posts/redis-distributed-lock/)。

面试里经常问："Redis 不是单线程吗？那多核 CPU 上怎么办？"更准确的回答是：

> **Redis 的"命令执行"是单线程的；"整个进程"并不是只有一个线程。**
> 网络 I/O、后台释放、文件关闭、AOF fsync、RDB/AOF rewrite 的子进程，都在主线程之外完成。

这个区分决定了：为什么单条命令是原子的、为什么大 key 会卡住所有人、为什么单实例吃不满多核、
以及多核场景该用多实例还是 Cluster。

## TL;DR

- **主线程**：跑事件循环（`epoll`/`kqueue`），读取/解析/执行命令、维护 key space、处理过期/淘汰等；
  **命令执行串行**，所以单条命令和 Lua 脚本是原子的。
- **后台线程（bio，4.0 起）**：异步 lazy-free（`UNLINK`、`FLUSHALL ASYNC`）、关闭大文件、部分 fsync 等；
  **不参与命令执行**。
- **I/O 线程（6.0 起，可选）**：`io-threads N` 让多个线程并行做 socket 读写/协议解析/写回复；
  `io-threads-do-reads no` 是默认值（官方注释称读线程化通常收益不大）；命令执行仍是主线程。
  4 核建议 2–3 个 I/O 线程，8 核建议 6 个（`redis.conf` 注释）。I/O 线程不改变"命令串行执行"。
- **RDB/AOF rewrite**：`fork` 子进程做快照/重写，主线程短暂停顿 + 页表 COW 带来的内存/延迟成本。
- **单实例只能吃满一个核执行命令**；多核靠**多实例 + 客户端分片/Redis Cluster**，I/O 线程只帮网络，
  不帮 CPU 密集的命令执行。
- 会阻塞主线程的：`KEYS`、大集合全量操作、长 Lua、`SAVE`、`DEBUG SLEEP`、集中过期/淘汰、`fork` 抖动；
  `BLPOP/BRPOP` 阻塞的是**客户端**，主线程仍继续服务其他客户端。

<details markdown="1">
<summary>English</summary>

"Single-threaded Redis" means single-threaded command execution, not a single thread per process. The main thread runs the event loop and executes commands serially (making single commands and Lua atomic). Since 4.0, background `bio` threads handle lazy free (`UNLINK`, `FLUSHALL ASYNC`), closing files, AOF fsync work. Since 6.0, optional I/O threads (`io-threads`, `io-threads-do-reads`) parallelize socket read/write and protocol work while command execution stays serial; official redis.conf suggests 2–3 I/O threads on 4 cores and 6 on 8 cores. RDB/AOF rewrites fork a child (brief pause + COW cost). One instance can only use one core for command execution; scale multi-core with multiple instances/Cluster, because I/O threads do not parallelize commands. Blocking main-thread operations include `KEYS`, huge collection scans, long Lua, `SAVE`, `DEBUG SLEEP`, mass expiry/eviction and fork stalls; `BLPOP/BRPOP` block the client, not the server.

</details>

## 一、进程里到底有哪些线程

| 角色 | 何时存在 | 做什么 | 是否影响命令执行 |
| --- | --- | --- | --- |
| **主线程（main thread）** | 始终 | 事件循环、命令执行、管理数据结构、持久化协调 | 是，所有命令都在这里 |
| **I/O 线程（io-threads）** | `io-threads > 1` 时（6.0+） | 并行读 socket、解析协议、写回复 | 否，最终仍把命令交给主线程执行 |
| **bio 线程** | 4.0+ | lazy free、关闭文件、部分 fsync 等后台任务 | 否 |
| **fork 子进程** | RDB/AOF rewrite | 写快照/重写 AOF | 主线程 `fork` 瞬间暂停；COW 影响内存 |
| **模块/扩展线程** | 加载了模块（如 Search/JSON 等）时 | 模块自己的后台任务 | 取决于模块实现 |

### 1.1 主线程：事件循环 + 串行执行

主线程流程可以简化成：

```text
epoll/kqueue 等待事件
  → 接受连接
  → 读请求 & 解析 RESP
  → 在主线程执行命令（查 dict/操作数据结构/过期检查）
  → 把回复写入输出缓冲区
  → 写回 socket
  → 处理定时任务（serverCron：过期抽样、统计、持久化协调、集群心跳等）
```

命令"串行"带来的直接收益：

- 数据结构不需要锁，操作没有锁竞争；
- 单条命令原子：`INCR`、`SET NX`、`ZADD` 不会与另一条命令交错；
- Lua/Function 执行期间相当于把整段脚本当成一条命令，阻塞所有其他命令；
- 不需要考虑线程间共享对象一致性，调试简单。

### 1.2 I/O 线程：只分担网络，不分担命令

Redis 6.0 引入 `io-threads`：

```conf
# redis.conf（7.2.5）注释摘要
# 4 核机器建议 2-3 个 I/O 线程；8 核建议 6 个
# io-threads 4
# io-threads 默认为 1（关闭）
# 默认只用线程做写；开启 io-threads-do-reads yes 才会把读和协议解析也线程化
# 注意：官方注释说“通常线程化读帮助不大”
```

关键点：

- `io-threads N` 只影响**网络读写/协议解析/回复写回**，不并行执行命令；
- `io-threads-do-reads` 默认 `no`；官方注释明确说通常提升有限；
- 该配置在 7.2.5 不能运行时 `CONFIG SET`，且当时与 TLS 不兼容（以你的 Redis 版本 `redis.conf` 为准）；
- Redis 仍只有一个主线程改数据，所以 CPU 密集的命令执行无法靠 `io-threads` 扩展。

用 `redis-cli INFO threads`（若版本支持）或 `CONFIG GET io-threads` 可确认当前设置。

### 1.3 bio 后台线程：让"删除大对象/关文件"不堵主线程

`UNLINK`、`FLUSHALL ASYNC`、`FLUSHDB ASYNC`、大对象释放、关闭文件、部分 AOF fsync 等工作被交给
background I/O（bio）线程。典型例子：

- `DEL big_key` 会同步释放内存，可能阻塞；`UNLINK big_key` 只解除引用，后台线程释放；
- 大 key 过期时也有惰性/异步释放问题。

注意：`UNLINK` 只是把"释放"移出主线程，**key 的元数据和引用解除仍在主线程**；
大量异步释放也会带来内存/CPU 峰值，需要控制节奏。

### 1.4 fork 子进程：RDB 快照与 AOF rewrite

`BGSAVE`/AOF rewrite 通过 `fork` 创建子进程，子进程共享父进程页表并写磁盘。
成本：

- `fork` 本身会短暂阻塞主线程，页表越大越久；
- 写入继续发生时触发 COW，内存可能接近翻倍（取决于写模式）；
- 子进程写盘 I/O 会与主线程争用磁盘/CPU；
- AOF rewrite 期间还会产生 rewrite buffer。

所以大内存实例在高峰写时做 `BGSAVE`/rewrite，常见延迟尖刺来源之一是 fork/COW，不一定是命令慢。

<details markdown="1">
<summary>English · Threads in a Redis process</summary>

Main thread: event loop + serial command execution + serverCron. Optional I/O threads (6.0+): socket read/write and protocol work, configured via `io-threads` (1 = off); official redis.conf suggests 2–3 on 4 cores, 6 on 8 cores; `io-threads-do-reads` defaults to no and is usually not a big win; commands still run on the main thread. bio threads (4.0+): lazy free (`UNLINK`, `FLUSHALL ASYNC`), closing files, some fsync work. Forked child: RDB snapshot / AOF rewrite, with brief fork pause and copy-on-write memory cost. Modules may add their own threads.

</details>

## 二、为什么命令执行要单线程

### 2.1 收益：无锁、原子、低开销

如果让多线程并发执行命令，就需要：

- 对每个 key/全局数据结构加锁或分段锁；
- 处理 `MULTI/EXEC`、Lua、`WATCH`、过期、淘汰、复制、AOF 等跨结构一致性；
- 处理上下文切换和缓存行竞争；
- 设计更复杂的内存分配和统计。

单线程把这些都消掉了：网络线程只做 I/O，主线程对数据有唯一修改权。对于"每条命令很短、
key 分散、内存访问"的 workload，这比多线程加锁更快。

### 2.2 代价：单核实上界 + 慢命令阻塞所有人

- 单实例的吞吐上限 ≈ 单核每秒能执行多少命令 + 网络 I/O；
- 一条 `KEYS *` 会让所有客户端等待（所有命令排在它后面）；
- 长 Lua 脚本本质上是一条超长命令；
- 大内存实例的 fork/COW 会带来不可控的尾延迟；
- 多核机器上如果你只跑一个 Redis 实例，`top` 里它最多接近 100% 单核，其他核闲置。

<details markdown="1">
<summary>English · Why single-threaded commands</summary>

Serial execution removes locks, cross-structure consistency problems, context switches and cache-line contention, giving atomic single commands and simple Lua semantics. The cost is a single-core ceiling per instance and head-of-line blocking by slow commands, plus fork/COW tail latency on large instances.

</details>

## 三、多核 CPU 上 Redis 怎么工作

### 3.1 单实例：命令执行只吃一个核

即使机器有 32 核，单个 Redis 实例的**命令执行**仍在一个主线程上。CPU 增加不会线性提高单实例 QPS；
`io-threads` 可以缓解网络读写瓶颈，但治不了 CPU 密集命令（大 Lua、大量 `HGETALL`、高 QPS 简单命令）。

判断瓶颈：

```bash
redis-cli INFO cpu
# used_cpu_sys / used_cpu_user：持续快速上涨说明主线程 CPU 吃紧
redis-cli INFO stats
# instantaneous_ops_per_sec、rejected_connections
redis-cli --latency
redis-cli SLOWLOG GET 10
```

### 3.2 多核的正确姿势：多实例 + 分片

要在多核上扩展，需要让**每个 CPU 核跑独立的 Redis 实例**，数据按 key 分片：

| 方案 | 做法 | 优点 | 代价 |
| --- | --- | --- | --- |
| **客户端分片** | 按 key hash 到自己维护的多个单实例/主从 | 简单、无集群协议 | 客户端要自己路由/扩缩容、多 key 操作受限 |
| **Redis Cluster** | 16384 slots 分到多个 master，每个 master 一主多从 | 服务端管理分片 + 故障转移，客户端自动重定向 | 运维复杂、跨 slot 限制、resharding、客户端必须支持集群 |
| **代理层** | Twemproxy/Envoy/自研代理 | 应用透明 | 代理本身要 HA/扩容、多 key/事务语义受限 |
| **读写分离** | 主写从读，客户端/代理路由只读请求 | 读多写少时扩展读 | 异步复制有延迟；从库可读旧数据；写仍单主 |
| **多实例按业务隔离** | 缓存、队列、锁、会话各自独立实例 | 故障隔离、按用途配置淘汰策略/持久化 | 机器/实例数增加，连接配置变多 |

**Cluster 是多核实现在服务端的主要答案**，但它不是"自动把单实例变多线程"：每个 master 仍是单线程
命令执行，只是多个 master 分别占不同核。热点 key 仍然会打满一个 master（Cluster 无法拆单 key）。

### 3.3 客户端与部署注意

- 客户端要开多连接/连接池并正确 pipeline；压测时用多线程客户端；
- 不要在 32 核机器上给每个 Redis 实例配 32 个 I/O 线程（会过度订阅）；
  `io-threads` 数量按核数与网络压力保守配；
- 多实例同机部署要限制内存并留出 `fork`/AOF rewrite 的余量；
- 容器/云上注意 CPU limit、NUMA、网络与磁盘；`maxmemory` 与内存 limit 保持一致；
- 高可用用 Sentinel（非集群）或 Cluster（内置 failover），不要只靠单机重启。

<details markdown="1">
<summary>English · Multi-core Redis</summary>

A single instance's command execution uses one core; more cores do not automatically speed it up and `io-threads` only addresses network work. Scale by running multiple instances and sharding keys: client-side sharding, Redis Cluster (16384 slots, built-in failover), proxy layers, read replicas, or separate instances per use case. Each cluster master still executes commands on one thread, so a hot key can saturate one master. Size `io-threads` conservatively; configure clients with pools/pipelining and benchmark with multi-threaded clients.

</details>

## 四、哪些命令会阻塞主线程

| 操作 | 行为 | 替代/缓解 |
| --- | --- | --- |
| `KEYS *` | 遍历全部 key，阻塞 | `SCAN` 增量遍历 |
| `HGETALL`/`SMEMBERS`/`LRANGE` 大集合 | O(N) 在内存中遍历 | 分批 `HSCAN`/`SSCAN`/限制范围、拆分结构 |
| `FLUSHALL` / `FLUSHDB` | 同步删除所有数据，阻塞 | `ASYNC` 变体 + `UNLINK` 语义 |
| `DEL` 大 key | 同步释放 | `UNLINK` 异步释放 |
| `SAVE` | 同步写 RDB，阻塞 | `BGSAVE`（fork 仍短暂停顿） |
| 长 Lua / Function / 大 `EVAL` | 执行期间独占主线程 | 拆分脚本、限制循环/数据量 |
| `SORT`、`ZUNIONSTORE` 等 | O(N)/O(N logN) | 预计算、分页、放到离线/副本 |
| `DEBUG SLEEP` | 人为阻塞 | 生产禁用 |
| `BLPOP`/`BRPOP` | 阻塞的是**客户端连接** | 主线程仍服务其他客户端；注意连接占用与超时 |
| `WAIT` | 客户端等待复制确认 | 合理设置副本数与超时 |

<details markdown="1">
<summary>English · Main-thread blockers</summary>

`KEYS`, big `HGETALL`/`SMEMBERS`/`LRANGE`, synchronous `FLUSHALL`/`FLUSHDB`, `DEL` of big keys, `SAVE`, long Lua/Functions, `SORT`/`ZUNIONSTORE`, `DEBUG SLEEP` all block the main thread. Use `SCAN`, `UNLINK`, `BGSAVE`, bounded scripts, async flush and batching instead. `BLPOP`/`BRPOP` block only the client connection, not the event loop.

</details>

## 参考

- Redis 7.2.5 `redis.conf`（`io-threads`、`io-threads-do-reads` 注释；`redis-server --version`）
- [Redis 官方文档：latency](https://redis.io/docs/latest/operate/oss_and_stack/management/optimization/latency/)
- [Redis 6.0 release notes / IO threads](https://github.com/redis/redis/releases)
- [Redis 官方文档：persistence](https://redis.io/docs/latest/operate/oss_and_stack/management/persistence/)
- 专栏：[Redis 为什么快](/posts/redis-why-fast/)、[Redis Cluster](/posts/redis-cluster/)
