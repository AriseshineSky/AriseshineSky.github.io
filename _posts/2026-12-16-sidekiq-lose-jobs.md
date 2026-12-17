---
title: "Sidekiq 会丢任务吗？七条丢失路径与可控边界"
date: 2026-12-16 15:55:00 -0600
categories: [sidekiq, reliability]
tags: [sidekiq, redis, reliability, at-least-once, retry, dead-set, persistence, outbox, idempotency]
description: >-
  会。Sidekiq 的 at-least-once 是有条件的：BasicFetch 的 BRPOP 弹出即离开 Redis、没有真正的 ack；
  kill -9/OOM/VM 崩溃、Redis 重启或异步复制丢数据、retry/schedule 搬运窗口、dead set 截断、
  retry:false/中间件吞异常、连接超时与事务提交前入队，都会让任务消失。这篇把七条路径逐条对到源码，
  再给“效率 Job”与“不能丢 Job”两套边界和兜底方案。
---

> 本栏目第 11 篇 · 对照 `sidekiq 8.1.8`（`v8.1.8`）、Redis 7.2.5 / 官方文档（访问日期 **2026-12-16**）。
> 前文：[Redis 数据模型](/posts/sidekiq-redis-data-model/)（key 与结构）、
> [at-least-once 与 retry/dead](/posts/sidekiq-delivery-semantics/)（重试与幂等）。
> 相关专栏：[Redis 深度研究](/learning/redis/)、[生产队列取证手册](/learning/sidekiq-forensics/)。

先给结论：**Sidekiq 会丢任务，而且开源版（OSS）的 `BasicFetch` 在"进程被强杀"
和"Redis 丢数据"两类场景下并不提供 at-least-once 保证。**

"Sidekiq 是 at-least-once"说的是：**作业抛异常会重试**，以及**进程能走完优雅关闭时会把在途作业推回队列**。
但取活是 `BRPOP`，作业在弹出那一刻就离开了 Redis；`acknowledge` 是空方法，Redis 里没有任何"在途记录"。
所以从 `BRPOP` 到执行完成之间，进程消失或 Redis 丢数据，任务就没了——代码里没有东西能把它找回来。

## TL;DR

| 路径 | 会发生什么 | 结果 | 兜底 |
| --- | --- | --- | --- |
| **1. 进程强杀/崩溃**：`kill -9`、OOM、segfault、部署时 SIGKILL | `BRPOP` 已弹出，没有 ack 记录；`hard_shutdown` 走不到 | **丢**在途任务 | 优雅 TERM + `-t` 超时；K8s `terminationGracePeriodSeconds` 大于超时；幂等 + 对账；Pro reliable fetch 缩小窗口 |
| **2. Redis 丢数据**：无持久化、RDB 间隔、AOF `everysec` 丢秒级、异步复制 failover、淘汰/`FLUSH`、临时卷 | `queue:*` / `schedule` / `retry` / `dead` 全在 Redis | **丢**排队中的任务；恢复旧备份还会重复 | AOF + RDB + 持久卷 + 备份；复制/Sentinel/Cluster；`maxmemory-policy noeviction`；关键任务走 DB outbox |
| **3. retry/schedule 搬运窗口**：`ZREM` 与 `client.push` 之间崩溃或 Redis 错误 | Lua 先 `zrange` + `zrem` 一条，Ruby 再 push | 当前这一条**丢** | OSS 无自动补偿；监控/对账；关键调度任务用 outbox/DB 队列 |
| **4. 重试耗尽 / dead set 上限** | 默认 25 次后进 dead；dead 10,000 条或 180 天截断 | 超过上限或到期后被清掉 | 监控 dead/retry；`sidekiq_retries_exhausted` 告警；死信归档 |
| **5. 显式丢弃/中间件吞异常** | `retry: false`、`:discard`、`dead: false`、server middleware 不 yield/吞异常 | 任务静默消失或被杀 | 代码审查 + 测试；明确哪些 Job 允许丢 |
| **6. 入队端失败/事务回滚** | Redis 连接错误、调用方没重试；或 DB 事务回滚但 Sidekiq 已入队 | 前者**丢**，后者是幽灵任务 | 事务提交后再入队 / outbox；幂等键；失败重试与告警 |
| **7. 其他** | malformed JSON 直接进 dead；dead 手动删除；`maxmemory` OOM 拒写 | 不会自动恢复或写入失败 | 入队校验；`noeviction`；容量/内存监控 |

一句话版本：**Sidekiq 不是"零丢失"队列；它是"重试 + 优雅关闭 + 幂等"的 at-least-once 系统，
且强杀/Redis 故障/人为配置会把它变成 at-most-once 或静默丢弃。** 不能丢的任务要加数据库 outbox、
幂等、对账或换用数据库/共识型任务系统。

<details markdown="1">
<summary>English</summary>

Yes — Sidekiq can lose jobs. OSS `BasicFetch` pops with `BRPOP` and its `acknowledge` is a no-op, so nothing in Redis records in-flight work. Loss paths: process kill/OOM/crash; Redis data loss (persistence gaps, async replication failover, eviction, flush, ephemeral volume); the scheduled/retry promotion window (`ZREM` then `client.push`); retry exhaustion and dead-set cap/expiry; explicit discard or middleware swallowing exceptions; enqueue failure or transaction rollback; malformed JSON and manual deletion. "At-least-once" only covers exceptions and graceful shutdown. For jobs that must not be lost, use a transactional DB outbox, idempotency, reconciliation, or a durable DB-backed queue.

</details>

## 一、先说清楚：at-least-once 到底覆盖什么

取活在 `lib/sidekiq/fetch.rb:48-49`：

```ruby
queue, job = redis { |conn| conn.blocking_call(TIMEOUT, "brpop", *qs, TIMEOUT) }
```

`BRPOP` 返回时，这条 JSON 已经从 `queue:default` 里消失。Processor 执行完会调 `uow.acknowledge`（`lib/sidekiq/processor.rb:220-223`），
但 BasicFetch 的 `acknowledge` 是空方法（`lib/sidekiq/fetch.rb:15-18`）：

```ruby
def acknowledge
  # nothing to do
end
```

所以 OSS 的 `ack` 只是留给 Pro/Wrapper 的接口；**没有 Redis 在途表，也没有自动找回机制**。
两条路径仍有保证：

1. 作业抛异常 → `JobRetry` 写入 `retry` zset，之后再来；
2. 进程收到 TERM 且在 `-t` 时间内能完成关闭 → 在途作业被推回队列（可能重复）。

不在这两条里的情况就要单独审计。

<details markdown="1">
<summary>English · What at-least-once actually covers</summary>

`BRPOP` (`lib/sidekiq/fetch.rb:48-49`) removes the JSON from Redis immediately. The Processor calls `uow.acknowledge` (`lib/sidekiq/processor.rb:220-223`), but BasicFetch's `acknowledge` is empty (`lib/sidekiq/fetch.rb:15-18`), so OSS keeps no in-flight record in Redis. Guarantees cover: exceptions (written to the `retry` zset) and graceful TERM shutdown (in-flight jobs requeued, possibly duplicated). Everything else needs separate auditing.

</details>

## 二、路径 1：进程没有优雅退出（强杀 / OOM / SIGKILL）

`Processor` 在 TERM 时并不是立刻杀线程：Manager 等 `-t`（默认 25 秒，`lib/sidekiq/config.rb:16`）；
超时后 `hard_shutdown` 先把在途作业 `bulk_requeue` 回 Redis，再 `processor.kill`（`lib/sidekiq/manager.rb:87-111`）：

```ruby
# lib/sidekiq/manager.rb:101-107
# Re-enqueue unfinished jobs
# NOTE: You may notice that we may push a job back to redis before
# the thread is terminated. This is ok because Sidekiq's
# contract says that jobs are run AT LEAST once. ...
capsule.fetcher.bulk_requeue(jobs)
```

这段注释把取舍说得很明白：**宁可跑两次，也不能丢任务**。但前提是进程能走到 `hard_shutdown`。

以下情况走不到这里，在途作业直接消失：

- `kill -9`、容器被平台强杀；
- OOM killer（进程/容器内存超限）；
- Ruby VM segfault、原生扩展崩溃；
- Kubernetes 的 `terminationGracePeriodSeconds` 小于 Sidekiq 的 `-t`（例如 `-t 25` 而 K8s 只给 10 秒，
  TERM 后 10 秒就 SIGKILL，Manager 还没来得及 requeue）。

**实践**：

- Sidekiq `-t` 与平台终止宽限对齐：`terminationGracePeriodSeconds > -t + 几秒`（例如 `-t 25`，K8s 给 60）；
- 先 `TSTP`（quiet：停止取新任务，在途继续）再 `TERM`，给在途任务时间；
- 在 `SIGTERM`/shutdown 逻辑里避免长阻塞；长任务拆小或用 IterableJob；
- 如果任务不能丢：幂等 + 对账；Pro 的 reliable fetch 会在 Redis 中保留在途记录直到确认，缩小进程崩溃窗口，
  但仍不能防 Redis 丢数据。

<details markdown="1">
<summary>English · Path 1: ungraceful process exit</summary>

Sidekiq's TERM path waits `-t` seconds (default 25, `lib/sidekiq/config.rb:16`); on timeout, `hard_shutdown` requeues in-flight jobs before killing threads (`lib/sidekiq/manager.rb:87-111`). If the process never reaches shutdown — `kill -9`, OOM kill, VM segfault, or Kubernetes `terminationGracePeriodSeconds` shorter than `-t` — in-flight jobs are lost because `BRPOP` already removed them. Align `-t` with platform grace, use TSTP→TERM, keep jobs idempotent/reconciled; Pro reliable fetch narrows the process-crash window but cannot protect against Redis data loss.

</details>

## 三、路径 2：Redis 自己丢数据

Sidekiq 的所有任务状态都在 Redis：`queue:*`（List）、`schedule` / `retry` / `dead`（ZSet）、
`processes` / `stat:*`（详见 [Redis 数据模型](/posts/sidekiq-redis-data-model/)）。**Redis 空 = 队列空**。

常见丢数据场景：

| 场景 | 会丢掉什么 | 关键配置/动作 |
| --- | --- | --- |
| 没有持久化或卷是临时的 | 全部 queued/scheduled/retry/dead | AOF + RDB；持久卷；备份 |
| RDB 快照间隔 | 上次快照之后的写入 | 降低 RDB 间隔或启用 AOF；接受快照窗口 |
| AOF `appendfsync everysec` | OS/电源故障下最多约 1 秒写入 | 可评估 `always`（更慢）；至少不要 `no` |
| 主从异步复制 + failover | 已确认但未复制到 replica 的写入 | `WAIT`/`min-replicas-to-write` 缩小窗口；不能清零 |
| Redis 被 `FLUSHALL`/清空 | 全部 | ACL/禁用危险命令、审批流程、备份 |
| `maxmemory` 触发淘汰 | 被淘汰的 key（可能整个 queue/retry） | 锁/队列/任务数据用 `maxmemory-policy noeviction` |
| 恢复旧备份 | 恢复点之后的写入丢失；旧已完成后任务可能复活 | 备份 + 幂等；记录恢复点 |
| 容器/存储故障 | 取决于持久化和副本 | 多可用区、持久卷、告警与演练 |

Redis 官方文档明确说复制是异步的，failover 总存在丢写窗口；这也是 Sentinel/Cluster 提升的是**可用性**，
不是强一致/零丢失。细节见 [Redis 全景](/posts/redis-overview/) 与 [Redis Cluster](/posts/redis-cluster/)。

<details markdown="1">
<summary>English · Path 2: Redis loses data</summary>

All Sidekiq job state lives in Redis (`queue:*`, `schedule`, `retry`, `dead`, process/stat keys). Empty Redis means empty queues. Loss sources: no persistence or ephemeral volume, RDB snapshot gaps, AOF `everysec` losing up to ~1 second on OS/power failure, async replication failover losing acknowledged writes, `FLUSHALL`, eviction under `maxmemory-policy`, restoring stale backups (lost writes + resurrected completed jobs). Use AOF/RDB + persistent volume + backups, replication/Sentinel/Cluster, `maxmemory-policy noeviction` for queue/lock keys, and idempotency. Redis replication/failover improves availability, not strong durability.

</details>

## 四、路径 3：retry / schedule 搬运窗口

重试和定时任务不是直接回队列，而是存在 `retry` / `schedule` zset 里，由调度线程搬运：
`SETS = %w[retry schedule]`（`lib/sidekiq/scheduled.rb:8`）。

搬运逻辑（`lib/sidekiq/scheduled.rb:13-20`、`:29-40`）：

```ruby
# 1) Lua：在 Redis 端取一条到期任务并 ZREM
local jobs = redis.call("zrange", key, "-inf", now, "byscore", "limit", 0, 1)
if jobs[1] then
  redis.call("zrem", key, jobs[1])
  return jobs[1]
end

# 2) Ruby：再 push 到目标队列
while !@done && (job = zpopbyscore(conn, keys: [sorted_set], argv: [Time.now.to_f.to_s]))
  @client.push(Sidekiq.load_json(job))
end
```

源码注释（`lib/sidekiq/scheduled.rb:34-37`）直接承认这个风险："one at a time to reduce the risk of something
going wrong between the time jobs are popped from the scheduled queue and when they are pushed onto a work
queue and losing the jobs."

也就是说：

- `ZREM` 已经执行、`@client.push` 还没成功时，进程崩溃或 Redis 连接异常，**当前这条任务从 zset 消失且没进队列**；
- 一次只搬一条，是为了把可能的损失限制在一条，而不是消除这个窗口；
- 这不是 retry 异常路径，不会增加 `retry_count`，也不会进 dead；
- 大规模依赖 `perform_in` / 重试的任务要关注这个窗口；关键任务需要 outbox/对账或更耐久的队列。

<details markdown="1">
<summary>English · Path 3: retry/schedule promotion window</summary>

Scheduled/retry jobs live in `retry`/`schedule` zsets and are promoted by the scheduler (`SETS = %w[retry schedule]`, `lib/sidekiq/scheduled.rb:8`). A Lua script atomically does `ZRANGE` + `ZREM` for one due job (`:13-20`), then Ruby calls `@client.push` (`:29-40`). If the process crashes or Redis errors after `ZREM` and before the push, that job is lost. The source comment (`:34-37`) explicitly says one-at-a-time reduces, not eliminates, this loss window. It does not increment retry count or enter dead.

</details>

## 五、路径 4：重试耗尽、dead set 上限与显式丢弃

### 5.1 重试与 dead

- 默认 25 次重试（`lib/sidekiq/job_retry.rb:73`），四次方退避 + 抖动（`lib/sidekiq/job_retry.rb:202-207`）；
- `retry_for` 可按时间窗口耗尽（`lib/sidekiq/job_retry.rb:181-188`）；
- 失败到上限或超时间 → `retries_exhausted` → `send_to_morgue` 写入 dead（`lib/sidekiq/job_retry.rb:250-273`、`:285-294`）；
- dead 默认上限 **10,000 条** 或 **180 天**（`lib/sidekiq/config.rb:35-36`），写入时 `MULTI` 里同时按 score 过期和按 rank 截断
  （`lib/sidekiq/job_retry.rb:288-294`）。**第 10,001 条进来时挤掉最旧的**，即使它没到 180 天。

所以"进 dead"不等于"永久保留"：dead 只是最后一道有限期缓存，不是归档系统。超过上限/期限后任务会消失。

### 5.2 不进入重试的情况

| 配置/行为 | 结果 |
| --- | --- |
| `sidekiq_options retry: false` | 不重试、不进 dead，作业消失（`lib/sidekiq/job_retry.rb:128-134`） |
| `sidekiq_options retry: 0` | 第一次失败直接进 dead（不重试但保留尸体） |
| `sidekiq_retry_in` 返回 `:discard` / `:kill` | 丢弃 / 进 dead（`lib/sidekiq/job_retry.rb:190-198`） |
| `sidekiq_retries_exhausted` 返回 `:discard` 或 `dead: false` | 丢弃（`lib/sidekiq/job_retry.rb:264-269`） |
| malformed JSON | 直接写 dead，不重试（`lib/sidekiq/processor.rb:173-186`） |
| server middleware 不 `yield` 或吞掉异常 | Processor 认为成功，`ack = true`（`lib/sidekiq/processor.rb:191-196`），任务实际没做或失败也不重试 |
| ActiveJob 的 `retry_on`/`discard_on` | Sidekiq 只看 wrapper：ActiveJob 吞掉异常则 Sidekiq 成功；ActiveJob 自己重试可能不走 Sidekiq retry |

这些不一定都是"bug"——例如 `retry: false` 是给"允许丢"的任务用的——但必须显式选择，不能误用。

<details markdown="1">
<summary>English · Path 4: retry exhaustion, dead limits, explicit discard</summary>

Default 25 retries (`lib/sidekiq/job_retry.rb:73`), `retry_for` time budget (`:181-188`), then dead (`:250-273`, `:285-294`). Dead is capped at 10,000 jobs or 180 days (`lib/sidekiq/config.rb:35-36`, `lib/sidekiq/job_retry.rb:288-294`); the 10,001st entry evicts the oldest, so dead is not durable archival storage. `retry: false` discards without dead (`:128-134`); `retry: 0` goes straight to dead; `sidekiq_retry_in` `:discard`/`:kill`, `sidekiq_retries_exhausted` `:discard`/`dead: false` drop the job; malformed JSON goes straight to dead (`lib/sidekiq/processor.rb:173-186`); server middleware that doesn't yield or swallows exceptions makes the job look successful (`lib/sidekiq/processor.rb:191-196`). ActiveJob retries/discards live inside the wrapper and can hide failures from Sidekiq.

</details>

## 六、路径 5：入队端失败与事务顺序

### 6.1 事务回滚/提交前入队

原生 Sidekiq 的 `perform_async` 会立刻写 Redis：如果它发生在数据库事务内部，事务回滚时任务已经入队，
DB 没有对应数据（幽灵任务/后续失败），不是"丢任务"但会造成脏任务；反过来如果为了等提交延后入队，
进程在提交后、入队前崩溃，就会丢任务。

- ActiveJob 的 Sidekiq adapter 声明 `enqueue_after_transaction_commit? = true`（`lib/active_job/queue_adapters/sidekiq_adapter.rb:55-60`），
  由 Rails 事务钩子处理"提交后入队"；
- 原生 `Sidekiq::Job` 没有这个行为，需要自己用 `after_commit` 或 outbox。

### 6.2 Redis 连接失败/网络超时

`perform_async` 最终调用 Redis `LPUSH`/pipeline：

- Redis 不可达/超时：客户端抛异常，调用方没重试则任务**没入队**；
- 命令实际已执行但回复丢失：调用方看到异常并重试 → 可能重复入队（幂等键解决）；
- 调用方把异常吞掉/返回成功：最危险，任务"看起来成功"但不存在。

### 6.3 Outbox：不能丢的任务必须靠数据库

如果任务不能丢（支付、发货、账单、数据同步等），**不要只依赖 Redis 队列**：

```text
DB 事务：
  INSERT business_data ...
  INSERT outbox_jobs (job_type, payload, status='pending', idempotency_key)
COMMIT
→ relay worker / SDK 扫描 pending 行：
    Sidekiq job 入队（带 idempotency_key / outbox_id）
    标记 dispatched_at / 由 job 成功回写 done
→ 定期对账：pending 但未入队/长时间未完成的重发
→ Sidekiq job 本身幂等（唯一键/状态机/条件更新）
```

这样即使 Redis 丢数据、Sidekiq 进程崩溃、入队网络超时，数据库里的 outbox 行还在，可以重放；
代价是要写 outbox 表、relay 和幂等逻辑。若不想自己写，直接用数据库队列（如 Solid Queue）承载
"不能丢"的关键任务，把 Redis 留给缓存/非关键任务。

<details markdown="1">
<summary>English · Path 5: enqueue failures and transaction ordering</summary>

Native `perform_async` writes to Redis immediately: inside a DB transaction it can enqueue before rollback; delaying until after commit can lose the job if the process dies between commit and enqueue. ActiveJob's Sidekiq adapter sets `enqueue_after_transaction_commit? = true` (`lib/active_job/queue_adapters/sidekiq_adapter.rb:55-60`); native Sidekiq jobs need `after_commit` or an outbox. Redis errors/timeouts can mean "not enqueued" or "enqueued but reply lost"; callers that swallow errors lose jobs silently. For must-not-lose jobs use a transactional DB outbox relayed to Sidekiq with idempotency keys and reconciliation, or use a durable DB-backed queue.

</details>

## 七、能不能做到不丢？按任务等级定边界

| 任务级别 | 可接受什么 | 建议方案 |
| --- | --- | --- |
| **可丢/可重建**（缓存刷新、报表预计算、推荐更新） | 丢了下次再算 | `retry: false` 或少量重试；保留日志/指标 |
| **可重试/需幂等**（邮件、通知、普通同步） | 偶尔重复，不允许静默丢弃 | 重试 + 幂等键 + dead 告警 + `retry: 3~10`；监控 retry/dead |
| **不能丢**（支付、订单、库存、账单） | 不丢、可重复执行也不能错 | DB outbox + 幂等 + 对账；或数据库队列/Solid Queue；Redis 只做加速 |
| **必须严格顺序/事务** | 不支持或需要额外锁 | 数据库事务/单队列串行/共识队列，不要用多线程 Sidekiq 假设顺序 |

### 7.1 Redis 侧 checklist

- `maxmemory-policy noeviction`；给 `maxmemory` 留出 fork/COW/AOF 缓冲；
- 启用持久化（AOF `everysec` 或更强 + RDB）和持久卷；定期备份并**演练恢复**；
- 生产用 Sentinel/Cluster 做 HA，理解异步复制仍会丢写；监控复制延迟/角色切换；
- 不要把缓存和队列/锁混在同一实例的淘汰策略下；
- 监控 evictions、`used_memory`、`blocked_clients`、重启次数、replication lag。

### 7.2 Sidekiq 侧 checklist

- `-t` 与 K8s `terminationGracePeriodSeconds`/preStop 对齐；写清部署信号顺序（TSTP → TERM）；
- 监控 `Sidekiq::Stats`、RetrySet/DeadSet 大小、队列延迟、心跳；dead 增长告警；
- 对 `retry: false` / `:discard` / 中间件吞异常做代码审查与测试；
- 关键任务用 outbox + 幂等；不要仅依赖 dead set 当归档；
- 若使用 Pro：reliable fetch 减少进程崩溃窗口；仍要自己保证 Redis 持久化和业务幂等。

<details markdown="1">
<summary>English · Setting boundaries by job criticality</summary>

Categorize jobs: discardable/rebuildable (cache refresh, reports); retryable/idempotent (emails, notifications) with retry budgets, idempotency keys and dead-set alerts; must-not-lose (payments, orders, inventory) with DB outbox + idempotency + reconciliation or a DB-backed queue; strict ordering/transactions require DB/consensus queues, not multi-threaded Sidekiq assumptions. Redis checklist: `noeviction`, persistence + persistent volume + tested backups, Sentinel/Cluster with awareness that async replication can lose writes, separate cache/queue/lock policies, monitor evictions/memory/restarts/lag. Sidekiq checklist: align `-t` with platform grace and TSTP→TERM, monitor stats/retry/dead/latency/heartbeats, audit `retry: false`/`:discard`/swallowing middleware, use outbox/idempotency for critical work, and remember Pro reliable fetch only narrows the crash window.

</details>

## 参考

- 源码：`sidekiq 8.1.8`（`v8.1.8`）：`fetch.rb`、`processor.rb`、`manager.rb`、`job_retry.rb`、`scheduled.rb`、`config.rb`、`active_job/queue_adapters/sidekiq_adapter.rb`
- 站内：[Sidekiq 的 Redis 数据模型](/posts/sidekiq-redis-data-model/)、[Sidekiq 的 at-least-once](/posts/sidekiq-delivery-semantics/)、[Sidekiq 的内存与释放](/posts/sidekiq-memory-allocation-free-path/)
- Redis：[Redis persistence](https://redis.io/docs/latest/operate/oss_and_stack/management/persistence/)、[Redis replication](https://redis.io/docs/latest/operate/oss_and_stack/management/replication/)、[Sentinel](https://redis.io/docs/latest/operate/oss_and_stack/management/sentinel/)、[Key eviction](https://redis.io/docs/latest/develop/reference/eviction/)
- 专栏：[Redis 深度研究](/learning/redis/)、[生产队列取证手册](/learning/sidekiq-forensics/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`sidekiq/sidekiq@v8.1.8`](https://github.com/sidekiq/sidekiq/tree/v8.1.8)（Sidekiq 8.1.8）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `lib/sidekiq/fetch.rb` | L15-L18 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/fetch.rb#L15-L18) |
| `lib/sidekiq/fetch.rb` | L48-L49 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/fetch.rb#L48-L49) |
| `lib/sidekiq/processor.rb` | L173-L186 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/processor.rb#L173-L186) |
| `lib/sidekiq/processor.rb` | L191-L196 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/processor.rb#L191-L196) |
| `lib/sidekiq/processor.rb` | L220-L223 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/processor.rb#L220-L223) |
| `lib/sidekiq/config.rb` | L16 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/config.rb#L16) |
| `lib/sidekiq/config.rb` | L35-L36 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/config.rb#L35-L36) |
| `lib/sidekiq/manager.rb` | L87-L111 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/manager.rb#L87-L111) |
| `lib/sidekiq/scheduled.rb` | L8 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/scheduled.rb#L8) |
| `lib/sidekiq/scheduled.rb` | L13-L20 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/scheduled.rb#L13-L20) |
| `lib/sidekiq/scheduled.rb` | L34-L37 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/scheduled.rb#L34-L37) |
| `lib/sidekiq/job_retry.rb` | L73 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/job_retry.rb#L73) |
| `lib/sidekiq/job_retry.rb` | L128-L134 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/job_retry.rb#L128-L134) |
| `lib/sidekiq/job_retry.rb` | L181-L188 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/job_retry.rb#L181-L188) |
| `lib/sidekiq/job_retry.rb` | L190-L198 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/job_retry.rb#L190-L198) |
| `lib/sidekiq/job_retry.rb` | L202-L207 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/job_retry.rb#L202-L207) |
| `lib/sidekiq/job_retry.rb` | L250-L273 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/job_retry.rb#L250-L273) |
| `lib/sidekiq/job_retry.rb` | L264-L269 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/job_retry.rb#L264-L269) |
| `lib/sidekiq/job_retry.rb` | L288-L294 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/job_retry.rb#L288-L294) |
| `lib/active_job/queue_adapters/sidekiq_adapter.rb` | L55-L60 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/active_job/queue_adapters/sidekiq_adapter.rb#L55-L60) |

<!-- source-index:end -->
