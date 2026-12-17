---
title: "Redis 分布式锁：从 SET NX PX 到 Redlock，以及为什么还不够"
date: 2026-12-16 15:40:00 -0600
categories: [redis, locking]
tags: [redis, distributed-lock, redlock, lua, fencing-token, concurrency, consistency]
description: >-
  Redis 能当分布式锁，是因为 SET NX PX 在服务端原子执行、所有客户端共享同一状态、TTL 能在崩溃后自动
  释放。但单实例/主从切换/时钟/GC 停顿/网络分区会破坏互斥。这篇讲清 SET NX PX、Lua 释放、
  续期 watchdog、Redlock 与 Kleppmann 的批评、fencing token，以及锁用在“效率”还是“正确性”场景的边界。
---

> 专栏入口：[Redis 深度研究](/learning/redis/)。
> 官方文档：[Distributed Locks with Redis](https://redis.io/docs/latest/develop/clients/patterns/distributed-locks/)、
> [SET](https://redis.io/docs/latest/commands/set/)（访问日期 **2026-12-16**）；本机 Redis 7.2.5。
> 相关：[Redis 单线程与多核](/posts/redis-single-thread-and-multicore/)、[Redis Cluster](/posts/redis-cluster/)。

## TL;DR

- 最简单的 Redis 锁：
  ```text
  SET lock:key <unique-token> NX PX 30000
  ```
  `NX` 保证只有不存在时才能设置（互斥），`PX 30000` 给锁一个自动过期时间（防持有者崩溃后死锁），
  `<unique-token>` 标识持有者，释放时只能删自己的锁。
- 释放必须用 Lua 做 compare-and-delete（Redis 8.4 起有 `DELEX` 命令）：

  ```lua
  if redis.call("GET", KEYS[1]) == ARGV[1] then
    return redis.call("DEL", KEYS[1])
  else
    return 0
  end
  ```

  直接 `DEL` 可能删掉已经过期并被别人拿到的锁。
- Redis 能当分布式锁，是因为：命令在 Redis 服务端**原子执行**、所有客户端共享同一 key、TTL 自动兜底、
  单实例串行执行让多个 `SET NX` 竞争只有一个成功。
- **但 Redis 锁不是强一致锁**：
  - 单实例持锁后宕机/切主，异步复制可能没同步锁 key，新主上另一个客户端能拿到同一把锁；
  - TTL 到期 ≠ 业务一定结束：GC 停顿、网络延迟、时钟跳变、长任务都会让"两把锁同时有效"成为可能；
  - Redlock（N 个独立主，N/2+1 成功）解决部分单实例故障，但**没有 fencing token**，学界/业界批评集中在
    时钟、进程暂停与异步复制；官方文档也建议对正确性有要求的场景实现 **fencing token**。
- **效率锁 vs 正确性锁**：
  - 效率（避免重复计算/重复任务）：单实例 Redis 锁通常够用，接受极低概率重复，配合幂等；
  - 正确性（钱、库存、不可重复写）：需要资源侧校验 fencing token，或用数据库行锁/唯一约束/共识系统
    （etcd、ZooKeeper、Consul）；不要只靠 TTL + Redis 锁。
- 锁 key 不能被淘汰：`maxmemory-policy` 用 `noeviction`；Cluster 下锁 key 落在单 slot；TTL 必须设置；
  续期要在 token 匹配时进行，并设续期上限。

<details markdown="1">
<summary>English</summary>

The basic Redis lock is `SET lock_key token NX PX ttl`: NX gives mutual exclusion, PX auto-releases after a crash, and the token identifies the owner. Release must be atomic compare-and-delete via Lua (`if get == token then del`), or `DELEX` on Redis 8.4+. Redis works as a lock because commands execute atomically on a shared server and TTL provides liveness. But it is not strongly consistent: async replication/failover can lose the lock key, TTL can expire while the holder is paused (GC/network/clock), and Redlock's 5-master quorum still lacks fencing tokens — the official docs and Kleppmann critique recommend fencing tokens for correctness-critical work. Use single-instance Redis locks mainly for efficiency, alongside idempotency; for correctness use a fencing token validated by the resource or a consensus/DB-backed lock. Keep locks under `noeviction`, always set TTL, renew only if token matches.

</details>

## 一、什么时候需要分布式锁

单机多线程可以用机器内的 mutex；一旦变成多进程/多机/多实例，互斥状态必须放到共享存储里：

| 场景 | 需要什么 | Redis 锁是否合适 |
| --- | --- | --- |
| 防止同一任务被重复执行（cron、导入、定时任务） | 效率：重复执行代价高但可接受幂等 | 合适（配合幂等、TTL、心跳） |
| 防止缓存击穿时大量请求同时回源 | 效率：只让一个请求重建缓存 | 合适（TTL 短、失败降级） |
| 限流/单资源串行处理 | 效率/资源保护 | 可以用（或用 Lua 限流器） |
| 扣库存、支付、账务、不可重复写 | 正确性：绝不能同时修改 | 单靠 Redis 锁不够，需要 DB 行锁/唯一约束/fencing token/共识系统 |
| 长任务（分钟级以上） | 需要续期/任务状态/可恢复 | Redis 锁要 watchdog，且仍注意 TTL 与 fencing |

**先问自己：锁是为了效率还是为了正确性？** 这决定你能接受什么故障模型，也决定是否需要 Redlock/fencing。

<details markdown="1">
<summary>English · When do you need a distributed lock?</summary>

Use Redis locks when you need cross-process/cross-host mutual exclusion for efficiency (deduplicating cron/import work, cache stampede protection, resource serialization) and can tolerate rare duplicates via idempotency. For correctness-critical operations (payments, inventory, ledgers), a Redis TTL lock alone is insufficient: use DB row locks/unique constraints, fencing tokens, or a consensus system.

</details>

## 二、单实例 Redis 锁的正确写法

### 2.1 获取

```text
SET lock:order:42 9f6c1c2e-... NX PX 30000
```

| 参数 | 作用 |
| --- | --- |
| `lock:order:42` | 资源 key；Cluster 下同一把锁只落一个 slot |
| `9f6c1c2e-...` | 唯一 token（UUID/随机数），不能复用、不能用固定值 |
| `NX` | 只有 key 不存在时才设置；多个客户端并发时只有一个成功 |
| `PX 30000` | 30 秒自动过期，防止持有者崩溃后永久死锁 |

`SET` 带 `NX`/`PX` 是 Redis 2.6.12+ 的原子命令：设置值和设置过期在一条命令里完成，不存在
"先 SETNX 再 EXPIRE"之间崩溃导致永不过期的窗口。

### 2.2 释放：compare-and-delete

错误做法：

```text
# 错误：可能删掉别人的锁
DEL lock:order:42
```

如果客户端 A 的锁过期了，B 拿到了锁，A 执行完任务后 `DEL` 会删掉 B 的锁。
正确做法是 Lua 原子比较并删除（官方文档示例）：

```lua
-- KEYS[1] = lock key, ARGV[1] = my token
if redis.call("GET", KEYS[1]) == ARGV[1] then
  return redis.call("DEL", KEYS[1])
else
  return 0
end
```

Redis 8.4 增加了 `DELEX key IFEQ value` 命令（见官方 Distributed Locks 文档），
更早版本用上面的 Lua。也可以用两段式 `WATCH/MULTI`，但 Lua 更直接且一次往返完成。

### 2.3 续期 / watchdog

如果业务可能超过 TTL，需要在后台线程定期续期，而且**续期也必须校验 token**：

```lua
-- 只有 key 仍属于我时才延长 TTL
if redis.call("GET", KEYS[1]) == ARGV[1] then
  return redis.call("PEXPIRE", KEYS[1], ARGV[2])
else
  return 0
end
```

注意：

- 续期间隔要明显小于 TTL（例如 TTL 30s，每 10s 续一次）；
- 续期失败要停止业务或进入可中止状态；
- 续期必须有上限/可中断，避免死循环把锁永久续下去；
- 释放时停止续期；进程崩溃后靠 TTL 释放。

### 2.4 一个完整流程

```text
token = random()
ok = SET lock:job:<id> token NX PX 30000
if not ok: return busy / retry with jitter

start watchdog: every 10s, Lua renew if token matches
try:
  do_work()
finally:
  stop watchdog
  Lua release if token matches
```

<details markdown="1">
<summary>English · Correct single-instance lock</summary>

Acquire with `SET lock_key token NX PX 30000` (one atomic command; NX mutual exclusion, PX crash-safe expiry, random token identifies owner). Release with a Lua compare-and-delete (`if GET == token then DEL`) or `DELEX` in Redis 8.4+; never plain `DEL`. If work may outlast TTL, renew with a Lua script that checks the token and sets a new PEXPIRE, stop the watchdog on release/failure, and cap renewals.

</details>

## 三、为什么 Redis 能当分布式锁

1. **共享状态**：所有应用实例连接同一个 Redis，看到同一个 `lock:*` key；这是"分布式"互斥的物理基础。
2. **SET NX 原子性**：Redis 服务端单线程执行命令，多个客户端的 `SET NX` 串行判定，只有一个返回 OK。
   客户端本地锁/数据库唯一索引也能做互斥，但 Redis 提供低延迟、带 TTL 的通用实现。
3. **TTL 自动清理**：持锁进程崩溃/网络断开时，key 到期自动释放，避免永久死锁；这是 Redis 相对
   `flock`/内存锁的关键优势。
4. **Lua 原子释放/续期**：把"比较 token + 修改"合成一条命令，避免 GET/DEL 之间的竞态。
5. **部署简单**：不需要 ZooKeeper/etcd 那么重的共识集群（但代价是弱一致性，见下）。

<details markdown="1">
<summary>English · Why Redis can act as a distributed lock</summary>

All app instances share the same Redis key; `SET NX` is evaluated atomically by the single-threaded command loop so only one client wins; TTL releases the lock if the holder crashes; Lua makes compare-and-delete/renew atomic; deployment is lightweight compared with ZooKeeper/etcd. The tradeoff is weaker consistency under failover/partitions.

</details>

## 四、失败模式：Redis 锁什么时候失效

### 4.1 主从切换/异步复制丢锁

```text
A 在 master 上 SET lock:key A NX PX 30000 成功
master 在把锁复制到 replica 之前宕机
replica 被提升为 master（没有 lock:key）
B 在 new master 上 SET lock:key B NX ... 成功
→ A 和 B 同时持有同一资源的锁
```

Redis 官方 Distributed Locks 文档明确指出：单实例 + 异步 replicas 的故障转移**不能保证互斥**。
Sentinel/Cluster 的自动 failover 都可能触发这个窗口。

### 4.2 进程暂停 / GC / 网络延迟

客户端 A 拿到锁（TTL 30s），接着发生：

- JVM/Ruby GC 长停顿 35s；
- 容器被 CPU 限流/throttling；
- 网络延迟/分区导致续期失败；
- 本机时钟跳变（Redlock 依赖本地时钟速率误差小）。

TTL 到期后 B 拿到锁；A 恢复后以为锁还在，继续写资源。**TTL 保护了活性（锁最终能释放），但不保证
A 不会在过期后继续操作**。资源侧必须有能力拒绝过期持有者的写入（fencing token/版本号/条件更新）。

### 4.3 Redlock 的争议

Redis 官方文档提出 Redlock：部署 N（通常 5）个**互相独立**的 Redis master，客户端在多数
（N/2+1，至少 3）实例上以相同 key/token 加锁，且总耗时小于 TTL，才认为持有锁。

它解决的问题是单实例故障；但 Martin Kleppmann 在
[How to do distributed locking](https://martin.kleppmann.com/2016/02/08/how-to-do-distributed-locking.html)
中批评：

- **没有 fencing token**：锁过期后旧持有者仍可能写入；
- **依赖时钟**：节点时钟跳变/漂移会破坏有效期计算；
- **GC/进程暂停**同样会让锁在有效期内实际失去互斥；
- 对正确性场景，这些风险不可接受；Redlock 更适合"效率锁"。

antirez 的回应见 [Is Redlock safe?](https://antirez.com/news/101)。官方文档的 "Disclaimer about
consistency" 也建议：**对一致性有要求的场景实现 fencing token**，不要假设持有锁期间锁一直有效。

### 4.4 其他坑

| 坑 | 后果 | 处理 |
| --- | --- | --- |
| 不设置 TTL | 进程崩溃 → 永久死锁 | 必须 `PX`/`EX` 或 watchdog |
| 用固定 token / 空 token | 误删别人的锁无法检测 | 每次加锁生成唯一随机 token |
| `GET` 后 `DEL` 两段式 | 中间过期后被别人抢到，误删 | 用 Lua/`DELEX` 原子比较删除 |
| 锁 key 被淘汰 | 锁凭空消失，互斥失效 | `maxmemory-policy noeviction` |
| 续期不校验 token | 自己过期后仍把别人的锁续期 | Lua 比较 token 再 PEXPIRE |
| 锁粒度太粗 | 串行化严重、吞吐下降 | 按资源/用户/任务分 key，缩短临界区 |
| 用锁做长事务/长任务 | TTL/watchdog 复杂，失败恢复难 | 拆小步骤、状态机 + 幂等、任务队列 |

<details markdown="1">
<summary>English · Failure modes</summary>

Main failure modes: async replication/failover loses the lock key so two clients hold the lock; GC pause/CPU throttling/network delay/clock drift can outlast TTL while the old holder keeps working; Redlock's quorum still lacks fencing tokens and depends on clocks; missing TTL deadlocks; fixed token/GET+DEL races delete other clients' locks; eviction under maxmemory policy can remove lock keys. Use unique tokens, atomic Lua release, token-checked renewal, noeviction, and idempotency/fencing at the resource.

</details>

## 五、正确性场景：fencing token 与其他方案

### 5.1 Fencing token

锁服务每次成功加锁返回一个**单调递增**的 token（如 `1, 2, 3...`，可由 Redis `INCR` 或版本号生成），
客户端把 token 随请求传给资源；资源只接受比已见 token 更大的写入：

```text
A 拿到锁 token=1，GC 停顿
锁过期，B 拿到 token=2，写入资源（资源记录 max_token=2）
A 恢复，携带 token=1 写入 → 资源发现 1 < 2，拒绝
```

fencing token 是**资源侧的最终防线**：即使锁服务短暂失效，旧持有者也无法覆盖新持有者的结果。
数据库可以用 `UPDATE ... WHERE version = ?`、唯一约束、行锁等实现类似效果。

### 5.2 选型建议

| 场景 | 方案 |
| --- | --- |
| 只是避免重复计算/重复定时任务 | 单实例 Redis `SET NX PX` + 幂等 + 失败重试抖动 |
| 缓存击穿保护 | Redis 锁/单飞（singleflight）+ 短期 TTL，失败降级 |
| 跨服务协调/选主/强一致锁 | etcd、ZooKeeper、Consul 或数据库 advisory lock / 行锁 |
| 扣库存/支付/订单状态 | 数据库唯一约束/行锁/事务 + 幂等键；Redis 锁只做前置优化 |
| 多机重复任务但不可重复写 | Redis 锁 + fencing token/版本号 + 条件更新 |

**结论**：Redis 锁是"低延迟、带 TTL、够简单"的分布式互斥工具，适合效率场景；要把它用于正确性场景，
必须让资源端有 fencing token/条件写入/幂等，而不是相信"拿到锁就安全"。

<details markdown="1">
<summary>English · Fencing and alternatives</summary>

A fencing token is a monotonically increasing number returned by the lock service and sent with writes; the resource rejects stale tokens, so an expired holder cannot overwrite newer work. Use Redis locks for efficiency together with idempotency; for correctness use fencing/conditional writes, DB unique constraints/row locks/advisory locks, or consensus systems (etcd/ZooKeeper/Consul). Never treat "lock acquired" as proof that the lock remains valid until the write finishes.

</details>

## 参考

- [Distributed Locks with Redis](https://redis.io/docs/latest/develop/clients/patterns/distributed-locks/)
- [SET command](https://redis.io/docs/latest/commands/set/) · [DELEX command (Redis 8.4+)](https://redis.io/docs/latest/commands/delex/)
- [Martin Kleppmann: How to do distributed locking](https://martin.kleppmann.com/2016/02/08/how-to-do-distributed-locking.html)
- [antirez: Is Redlock safe?](https://antirez.com/news/101)
- [Redis replication](https://redis.io/docs/latest/operate/oss_and_stack/management/replication/)
- 专栏：[Redis Cluster](/posts/redis-cluster/)、[Redis 单线程与多核](/posts/redis-single-thread-and-multicore/)
