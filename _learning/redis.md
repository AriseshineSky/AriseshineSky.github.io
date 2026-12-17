---
title: Redis 深度研究
icon: fas fa-bolt
blurb: 五篇把 Redis 从“缓存”还原成内存数据结构服务器：应用场景与局限、为什么快以及和谁比、单线程命令执行与多核/I/O 线程、SET NX PX 到 Redlock 的分布式锁、Sentinel 与 Cluster 的分片/路由/故障转移。
order: 27
group: systems
---

Redis 的文档很全，但常被拆成命令参考；真正影响架构决策的问题是跨文档的：
它适合放在哪一层？为什么快、快是相对谁？单线程到底指什么、多核怎么扩？锁为什么能分布式、
哪些故障会破坏互斥？Sentinel 和 Cluster 到底怎么分工？

这个专栏按"**场景与边界 → 性能模型 → 线程模型 → 锁 → 集群**"的顺序重排，尽量把每个结论落到
可验证的命令/配置/官方文档上。对照本机 **Redis 7.2.5**；官方文档访问日期 **2026-12-16**
（Redis 8.x 的变化会在对应章节单独标注，例如锁释放的 `DELEX`）。

## 分章

1. [Redis 全景：应用场景、优势与局限](/posts/redis-overview/) —
   缓存、会话、计数/限流、排行榜、锁、去重/基数统计、List/Streams/PubSub、Geo 各自适合什么；
   内存成本、持久化/复制窗口、单线程阻塞、Cluster 限制与“什么时候不该用 Redis”
2. [Redis 为什么快：和谁比、快在哪、成本在哪](/posts/redis-why-fast/) —
   与关系数据库、本地缓存、Memcached、Kafka/消息队列、磁盘系统分别比什么；内存、数据结构、
   事件循环、原子命令/Lua、协议与 pipeline；网络 RTT、大 key、慢命令、持久化 fork/fsync 的代价；
   怎么正确测 Redis（p99/真实 workload/pipeline）
3. [Redis 单线程与多核：主线程、I/O 线程和后台线程](/posts/redis-single-thread-and-multicore/) —
   主线程事件循环与串行命令执行；Redis 4.0 bio 线程（lazy free/close/fsync）、Redis 6.0 `io-threads`
   与 `io-threads-do-reads`；RDB/AOF rewrite 的 fork/COW；单实例只吃一个核、多核靠多实例/Cluster；
   哪些命令会阻塞主线程；`BLPOP` 阻塞的是客户端
4. [Redis 分布式锁：从 SET NX PX 到 Redlock，以及为什么还不够](/posts/redis-distributed-lock/) —
   `SET key token NX PX ttl`、Lua compare-and-delete（8.4+ `DELEX`）、watchdog 续期；为什么能当
   分布式锁；异步复制/主从切换/GC 停顿/时钟/网络分区下的失效模式；Redlock 算法与 Kleppmann 的批评；
   fencing token、效率锁 vs 正确性锁、DB 行锁/唯一约束/etcd 等替代方案
5. [Redis Cluster：16384 个槽、MOVED/ASK、Gossip 与故障转移](/posts/redis-cluster/) —
   Sentinel vs Cluster；`CRC16(key) mod 16384` 与 hash tags；多 key/事务/Lua 的同 slot 限制；
   MOVED/ASK 重定向与客户端 slot 缓存；集群总线（port+10000）、gossip、主从异步复制与 failover；
   resharding、`CLUSTER INFO`/`CLUSTER NODES`、什么时候不该上 Cluster

## 怎么读

- **只想选型/评审**：第 1 + 2 章，先确认场景、成本和它和谁比。
- **排查延迟/CPU/多核问题**：第 2 + 3 章，分清网络、单线程慢命令、fork/fsync、单核饱和与 I/O 线程。
- **要写锁/做幂等**：第 4 章；先判断是效率场景还是正确性场景，再决定是否加 fencing/换方案。
- **要上高可用/分片**：第 5 章；先看 Sentinel 是否够用，再评估 Cluster 的多 key 限制与运维成本。

## 站内相关

- [Sidekiq 的 Redis 数据模型](/posts/sidekiq-redis-data-model/) — `queue:*` List、`schedule/retry/dead` ZSet、
  `processes`/`stat:*`，以及 Sidekiq 在 Redis 上的数据结构
- [Sidekiq 的 at-least-once：retry、dead set 与幂等](/posts/sidekiq-delivery-semantics/) — Redis 重启/进程崩溃
  对任务可靠性的影响与幂等做法
- [Sidekiq 从入门到精通](/learning/sidekiq/) · [生产队列取证手册](/learning/sidekiq-forensics/)
- [生产可观测性](/learning/observability/) — APM 视角看 Redis/DB 调用
- [Rails 后端进阶地图](/learning/rails-backend/) — 把 Redis 放回 Rails/PostgreSQL/Sidekiq 的整体架构

## 参考口径

- 官方文档：[Redis Docs](https://redis.io/docs/latest/)、[Data types](https://redis.io/docs/latest/develop/data-types/)、
  [Persistence](https://redis.io/docs/latest/operate/oss_and_stack/management/persistence/)、
  [Replication](https://redis.io/docs/latest/operate/oss_and_stack/management/replication/)、
  [Sentinel](https://redis.io/docs/latest/operate/oss_and_stack/management/sentinel/)、
  [Cluster spec](https://redis.io/docs/latest/operate/oss_and_stack/reference/cluster-spec/)、
  [Distributed locks](https://redis.io/docs/latest/develop/clients/patterns/distributed-locks/)
- 本机：`redis-server 7.2.5`、`redis-cli 7.2.5`；`redis.conf` 的 `io-threads` 注释
