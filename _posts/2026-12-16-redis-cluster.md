---
title: "Redis Cluster：16384 个槽、MOVED/ASK、Gossip 与故障转移"
date: 2026-12-16 15:50:00 -0600
categories: [redis, cluster]
tags: [redis, cluster, sentinel, replication, failover, consistent-hashing, hash-slot, high-availability]
description: >-
  Redis Cluster 不是“把数据自动分到多台机器”这么简单：16384 个 hash slot、CRC16、hash tags、
  MOVED/ASK 重定向、集群总线 gossip、主从异步复制与自动 failover，以及跨 slot 操作的限制。
  这篇把 Cluster 与 Sentinel 的分工、分片规则、请求路由、迁移与故障转移串起来，并给出什么时候不该上 Cluster。
---

> 专栏入口：[Redis 深度研究](/learning/redis/)。
> 官方文档：[Redis cluster specification](https://redis.io/docs/latest/operate/oss_and_stack/reference/cluster-spec/)、
> [Scale with Redis Cluster](https://redis.io/docs/latest/operate/oss_and_stack/management/scaling/)、
> [High availability with Redis Sentinel](https://redis.io/docs/latest/operate/oss_and_stack/management/sentinel/)
> （访问日期 **2026-12-16**）。

单机 Redis 有两个天花板：**内存**和**单核 CPU**。复制 + Sentinel 能解决"机器挂了自动切换"，
但不能把数据分散到多台机器；Redis Cluster 同时解决**分片**和**高可用**，代价是多 key 限制、
客户端路由和运维复杂度。这篇按"为什么 → 怎么分 → 怎么路由 → 怎么迁移/故障转移 → 怎么选"展开。

## TL;DR

- **Sentinel vs Cluster**：
  - Sentinel：给**非集群**主从做监控、通知、自动 failover、客户端发现主节点；不负责分片；
  - Cluster：把 key space 分成 **16384 个 hash slot** 分给多个 master，每个 master 一主多从，
    内置节点发现/故障检测/failover；不需要 Sentinel。
- **路由**：`HASH_SLOT = CRC16(key) mod 16384`；带 `{...}` 的 key 只对第一个 `{}` 之间的子串做
  hash（**hash tags**），用来把相关 key 放到同一个 slot。
- **重定向**：节点不代理请求；slot 不在本节点时返回 `-MOVED <slot> <host:port>`（永久迁移）或
  `-ASK`（迁移中的临时重定向）；客户端应缓存 slot→node 映射并刷新。
- **集群总线**：节点间用 `port+10000`（默认，或 `cluster-port`）的二进制协议 + gossip 做节点发现、
  PING/PONG、故障检测、配置传播、Pub/Sub 传播与手动 failover。
- **复制仍是异步的**：Cluster spec 明确写着可能丢失已确认写入（last failover wins）；`WAIT`/
  `min-replicas-to-write` 只能缩小窗口，不是强一致。
- **限制**：多 key 命令/事务/Lua 必须所有 key 在同一 slot（否则 `CROSSSLOT`）；只支持 DB 0；
  `SELECT` 不可用；无跨 slot 事务；大 key/热 key 会打满单个分片；节点数建议规模约 ~1000（slot 数上限 16384 个 master）。
- **什么时候不用 Cluster**：数据量/吞吐单机 + 主从 Sentinel 足够；强依赖多 key 事务/Lua；
  没有支持 Cluster 的客户端；运维能力不足。先考虑一主多从 + 读写分离 + 业务拆分，再上 Cluster。

<details markdown="1">
<summary>English</summary>

Sentinel provides monitoring/failover/client discovery for a non-sharded primary-replica setup; Cluster shards data across masters with 16384 hash slots and built-in failover. Keys map to slots via `CRC16(key) mod 16384`, with `{hash_tag}` co-locating keys. Nodes don't proxy: clients get `-MOVED` (permanent) or `-ASK` (temporary migration) redirects and cache the slot map. Nodes communicate over the cluster bus (`port+10000` by default) with gossip for discovery/failure detection/failover. Replication is asynchronous and failover can lose acknowledged writes. Cluster limits: multi-key commands/transactions/Lua require one slot (`CROSSSLOT`), only DB 0, no cross-slot transactions, hot keys hit one master, and practical node counts are much lower than the 16384 theoretical max. Avoid Cluster when a single primary+replicas+Sentinel is enough, when multi-key transactions are central, or when clients/ops don't support it.

</details>

## 一、先分清 Sentinel 和 Cluster

| 能力 | 主从复制 + Sentinel | Redis Cluster |
| --- | --- | --- |
| 数据分片 | ❌ 单主保存全量数据 | ✅ 16384 slots 分到多个 master |
| 自动故障转移 | ✅ Sentinel 多数派判定 + 提升 replica | ✅ 集群节点内置 failover |
| 客户端发现 | 客户端连 Sentinel 问 master 地址 | 客户端连任意节点，按 MOVED/ASK 重定向并缓存 slot map |
| 多 key 限制 | 无（单实例内） | 同 slot 才行（hash tags 可聚合） |
| 运维复杂度 | 中 | 高（节点发现、slot 迁移、客户端、跨节点监控） |
| 适用规模 | 单机内存/CPU 够，只要 HA | 数据量/单核 CPU 超过单机，需要横向扩展 |

Sentinel 官方文档明确说它面向**非集群** Redis；Cluster 负责自己的 failover，不需要 Sentinel 来管理。

<details markdown="1">
<summary>English · Sentinel vs Cluster</summary>

Sentinel is HA for non-sharded Redis: monitoring, notifications, automatic failover, client discovery. Cluster adds sharding via hash slots plus built-in failover and redirect-based client routing. Sentinel doesn't shard; Cluster has its own failover; multi-key operations are unrestricted in standalone/Sentinel but constrained to one slot in Cluster.

</details>

## 二、Cluster 的分片模型：16384 个 hash slot

### 2.1 槽位计算与 hash tags

Cluster 的整个 key space 被分成 **16384 个 hash slots**（14 bit），每个 master 负责一部分槽：

```text
HASH_SLOT(key) = CRC16(key) mod 16384
```

- CRC16 使用 XMODEM 算法（poly `0x1021`，init `0x0000`，输出不反转，xor `0x0000`）；
- 槽位数 16384 是上限，理论上最多 16384 个 master（官方建议实际节点规模约 ~1000 量级）；
- **hash tags**：key 中第一个 `{` 和其右侧第一个 `}` 之间如果有非空子串，只对子串做 hash：

```text
{user:1000}:profile   → hash("user:1000")
{user:1000}:orders    → 同一个 slot
```

相关 key 放同一 slot，才能用 `MGET`、`SUNION`、`MULTI/EXEC`、Lua 脚本同时操作；否则报 `CROSSSLOT`。
注意：hash tag 不能滥用——把所有 key 都放进同一个 `{global}` 会让数据集中到一个分片，失去分片意义。

### 2.2 多 key、事务与 Lua 的限制

- 多 key 命令涉及的 key 必须落在同一 slot；
- `MULTI/EXEC` 事务必须在同一 slot（Cluster 不支持跨 slot 事务）；
- `EVAL`/FCall 的 `KEYS[]` 也必须同 slot；
- Cluster 只支持数据库 0，`SELECT` 命令不可用；
- `SCAN` 可按节点扫描；`CLUSTER COUNTKEYSINSLOT`/`CLUSTER GETKEYSINSLOT` 可查槽内 key；
- Pub/Sub 在 Cluster 中通过集群总线传播（3.0+ 支持；具体语义/版本差异查官方文档），但需注意订阅者连接节点与广播范围。

<details markdown="1">
<summary>English · Sharding model</summary>

There are 16384 hash slots; `HASH_SLOT = CRC16(key) mod 16384` (XMODEM CRC16). Hash tags hash only the substring between the first `{` and first `}` when non-empty, co-locating related keys. Multi-key commands, transactions and Lua scripts must touch one slot (else `CROSSSLOT`); only DB 0 exists and `SELECT` is unavailable. Avoid global hash tags that collapse everything into one shard.

</details>

## 三、客户端路由：MOVED 与 ASK

Cluster 节点**不代理**其他节点的请求。客户端把请求发给任意节点时：

1. 节点计算 key 的 slot；如果该 slot 自己负责 → 正常执行；
2. 如果 slot 由别的节点负责 → 返回：

   ```text
   -MOVED 3999 127.0.0.1:6381
   ```

   客户端（支持 cluster 的库）应缓存 `slot → node` 映射并重发到目标节点；映射过期时目标节点还会再回 `MOVED`，
   客户端可借机刷新整个拓扑（`CLUSTER SHARDS` / 旧版 `CLUSTER SLOTS`）。

3. **迁移进行中**：如果源节点上的 slot 正在向目标节点迁移，源节点对已迁走的 key 返回：

   ```text
   -ASK <slot> <target-host:port>
   ```

   `ASK` 是**临时**的：客户端先向目标节点发 `ASKING`，再发命令；目标节点只对本次查询处理，
   不改变客户端缓存的 slot 映射。迁移完成后才变成永久 `MOVED`。

4. 集群不可用时可能返回 `CLUSTERDOWN` / `TRYAGAIN`；`cluster-require-full-coverage` 控制某个 slot 不可用时
   整个集群是否拒绝服务（默认 yes 更保守）。

> 客户端如果不支持 Cluster，就会把 `MOVED` 当普通错误；生产前要确认客户端库支持 cluster/Sentinel 模式。

<details markdown="1">
<summary>English · Routing: MOVED and ASK</summary>

Nodes don't proxy. A node serving the key's slot responds normally; otherwise it returns `-MOVED slot host:port` (permanent ownership) and cluster-aware clients cache/refresh the slot map. During slot migration it may return `-ASK slot host:port`; the client sends `ASKING` then the command to the target, without updating its cached slot map. Other errors include `CLUSTERDOWN` and `TRYAGAIN`.

</details>

## 四、集群总线、Gossip 与故障转移

### 4.1 节点发现与集群总线

- 每个节点有 cluster bus 端口，默认 **client port + 10000**（例如 6379 → 16379），可用 `cluster-port` 覆盖；
- 节点之间用二进制协议通信：gossip（节点状态/拓扑传播）、PING/PONG、故障检测、配置更新、
  手动 failover、Pub/Sub 消息传播；
- `CLUSTER MEET` 让节点互相认识；`CLUSTER NODES` / `CLUSTER INFO` 查看状态；
- 节点 ID 稳定；重启后通过 `nodes.conf`（`cluster-config-file`）恢复身份。

### 4.2 主从复制与 failover

- 每个 master 可以挂一个或多个 replica；replica 默认只读（客户端可 `READONLY` 从 replica 读，
  但可能读到旧数据，客户端需自行权衡一致性）；
- 节点间异步复制；Cluster spec 的 "Write safety" 明确：分区/故障时存在丢失已确认写入的窗口，
  且采用 **last failover wins** 合并；
- 失败检测靠节点间心跳/PING 超时（`cluster-node-timeout`）；多数 master 认定某 master 失联后，
  它的 replica 会被提升；replica 通过 gossip 获得最新配置；
- `WAIT numreplicas timeout` 可让写入等待副本确认；`min-replicas-to-write` 可防止主节点在孤立时继续写
  （但会牺牲可用性）。

### 4.3 复制/落盘的边界

- 默认异步复制：master 回复客户端后、数据还没到 replica 时宕机 → 切换后丢失该写；
- RDB/AOF 持久化能减少重启丢数据，但不能把异步复制变成同步复制；
- 备份/恢复要在集群层面协调（各 master 的 RDB/AOF、slot 配置/节点身份）；
- 集群 failover 是**可用性**机制，不是**强一致性**协议。

<details markdown="1">
<summary>English · Cluster bus and failover</summary>

Nodes talk over the cluster bus (default port + 10000) using a binary protocol and gossip: discovery, PING/PONG, failure detection, config propagation, manual failover, Pub/Sub. Each master can have replicas (read-only by default; `READONLY` allows stale replica reads). Replication is asynchronous; the spec warns acknowledged writes can be lost on failover ("last failover wins"). `cluster-node-timeout` controls failure detection; `WAIT`/`min-replicas-to-write` narrow the loss window but trade availability. Cluster failover is availability, not strong consistency.

</details>

## 五、扩缩容与 slot 迁移

- 扩容：加新 master，把部分 slots 通过 `CLUSTER SETSLOT`（`MIGRATING`/`IMPORTING`）+ `MIGRATE`
  从旧节点搬到新节点；迁移按 key 逐个进行；
- 迁移时客户端可能收到 `ASK`；迁移完成后 slot 归属变化，后续收到 `MOVED`；
- 缩容：把某 master 的 slots 全部迁走并删除节点（注意它的 replica 也要处理）；
- 大 key 会让单次 `MIGRATE` 很慢/阻塞；迁移前用 `--bigkeys` 找大 key 并拆分；
- 迁移过程要监控：`CLUSTER INFO`（`cluster_state:ok`、`cluster_slots_assigned`、
  `cluster_known_nodes`、`cluster_size`）、`CLUSTER NODES`、迁移速率、客户端重定向比例；
- 常用工具/命令：`redis-cli --cluster create/add-node/reshard/check/fix`（不同版本命令细节有差异，生产前先在测试集群演练）；
- 客户端压力：resharding 时大量 `ASK/MOVED`，客户端要正确刷新拓扑，避免不断打错节点。

<details markdown="1">
<summary>English · Resharding</summary>

Add a master, move slots via `CLUSTER SETSLOT` (MIGRATING/IMPORTING) and `MIGRATE`, one key at a time. During migration clients get `ASK`; after completion they get `MOVED`. Watch big keys (slow migration), `CLUSTER INFO`, `CLUSTER NODES`, redirect rates and client topology refresh. `redis-cli --cluster create/add-node/reshard/check` helps, but rehearse in staging first.

</details>

## 六、Cluster 的代价与选型

### 6.1 什么时候需要 Cluster

- 单机内存放不下，且可以按 key 分片；
- 单核 CPU 成为瓶颈，需要多 master 分摊写/读命令；
- 需要自动 failover 且能接受 Cluster 的运维复杂度；
- 应用能接受多 key 限制（或能用 hash tags 聚合）。

### 6.2 什么时候先别上 Cluster

- 数据量小于单机可承受内存，单核 CPU 够用：**一主多从 + Sentinel** 更简单；
- 业务大量使用跨 key 事务/Lua/多 key 集合运算：Cluster 会迫使你重构；
- 存在超大 key/热 key：分片解决不了单 key 热点；
- 客户端/团队缺少 Cluster 运维经验：先做监控、连接池、慢查询、持久化/备份；
- 强一致/零丢失要求：Cluster 不提供，需换方案或接受丢失窗口。

### 6.3 生产清单

- 客户端支持 cluster + 正确处理 `MOVED/ASK/CLUSTERDOWN`；
- 设置 `cluster-node-timeout`、`cluster-require-full-coverage`、`cluster-migration-barrier` 等参数并理解取舍；
- 监控每个 master/replica 的角色、slot 分布、复制偏移/延迟、内存、CPU、慢查询、集群状态；
- 持久化 + 备份；测试恢复与 failover；避免在业务高峰做大 resharding；
- 统一 `maxmemory-policy`、密码/TLS、ACL；防止误把业务 key 当缓存淘汰；
- 容量规划按 **最重分片**，不是集群总内存；预留 fork/COW 与 AOF rewrite 内存。

<details markdown="1">
<summary>English · Costs and selection</summary>

Use Cluster when one host cannot hold the data or one core cannot handle command throughput and the workload can be sharded. Stay with primary/replica + Sentinel when a single instance fits, when cross-key transactions/Lua are central, or when clients/ops lack Cluster readiness. Production checklist: cluster-aware clients, timeout/full-coverage settings, per-node monitoring (roles, slots, replication lag, memory/CPU), persistence/backup/restore tests, staged resharding, consistent maxmemory policy, and capacity planning by the heaviest shard.

</details>

## 参考

- [Redis cluster specification](https://redis.io/docs/latest/operate/oss_and_stack/reference/cluster-spec/)
- [Scale with Redis Cluster](https://redis.io/docs/latest/operate/oss_and_stack/management/scaling/)
- [High availability with Redis Sentinel](https://redis.io/docs/latest/operate/oss_and_stack/management/sentinel/)
- [Redis replication](https://redis.io/docs/latest/operate/oss_and_stack/management/replication/)
- [Redis multi-key operations](https://redis.io/docs/latest/develop/using-commands/multi-key-operations/)
- 专栏：[Redis 锁](/posts/redis-distributed-lock/)、[Redis 单线程与多核](/posts/redis-single-thread-and-multicore/)
