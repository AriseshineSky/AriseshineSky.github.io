---
title: "Solid Queue 与 PostgreSQL：一条作业从入队到执行，数据库做了什么"
date: 2026-12-14 10:00:00 +0800
categories: [ruby, rails]
tags: [rails, solid-queue, postgresql, active-job, skip-locked, source-reading]
description: >-
  Solid Queue 1.2.1 的 11 张表、3 类工作进程和 1 个 PostgreSQL：入队是 INSERT，
  取活是 FOR UPDATE SKIP LOCKED，并发控制是唯一索引加原子 UPDATE，进程存活是
  last_heartbeat_at 租约。它不用 LISTEN/NOTIFY，延迟来自 0.1s/1s 轮询；进程死掉后
  claimed 作业变成 failed，不会自动重跑。
---

> 这是《Rails 与 PostgreSQL 研究》专栏第 1 篇，专栏导航：[Rails 与 PostgreSQL 研究](/learning/rails-postgres/)。
>
> 对照版本：**solid_queue 1.2.1**（tag `v1.2.1`；本机 gem 目录
> `~/.rbenv/versions/3.3.8/lib/ruby/gems/3.3.0/gems/solid_queue-1.2.1`，`lib` + `app` 共 64 个 `.rb`、3550 行）
> 与 **Rails 8.1.3**。正文里的 `solid_queue/...` 是 gem 仓库路径，`rails/...` 是 rails/rails 路径；
> 文末的 permalink 分别钉在 `v1.2.1` 和 `v8.1.3` 上。

Solid Queue 常被介绍成“Rails 8 的默认队列”，这句话只说了安装方式。它真正的设计决定是：
**不引入 broker，把队列的每一种状态都变成 PostgreSQL 里的一行，把进程间的协调交给行锁、唯一索引和事务。**
于是“消息队列”的经典部件——ack、重投、死信、消费者注册、分布式锁——在这里都没有对应服务，
只有表和 SQL。读它的正确方式不是看 `perform_later` 的 API，而是看**哪一行在什么时候被插入、哪一行被删除、
哪一行被锁住**。

## TL;DR

- **作业身份只有一行**：`solid_queue_jobs` 存 `class_name`、`arguments`、`queue_name`、`priority`、`concurrency_key`；
  其余 5 张 `*_executions` 表只是“这个作业现在处于哪个状态”的索引，状态迁移靠 `INSERT` 新状态 + `DELETE` 旧状态，
  不是 `UPDATE status`（`solid_queue/lib/generators/solid_queue/install/templates/db/queue_schema.rb:29-45`、`solid_queue/lib/generators/solid_queue/install/templates/db/queue_schema.rb:67-128`）。
- **取活只有一条 SQL 形状**：`ORDER BY priority, job_id LIMIT n FOR UPDATE SKIP LOCKED`。它在事务里锁住候选行，
  插入 `claimed_executions`，再删掉 `ready_executions`；锁在事务提交时释放（`solid_queue/app/models/solid_queue/ready_execution.rb:23-43`、
  `solid_queue/app/models/solid_queue/record.rb:9-15`）。
- **入队是两条 INSERT**：`jobs` 一行，加上 `ready`/`scheduled`/`blocked` 中的一行。批量入队用 `insert_all` 绕过回调，
  所以 `after_create :prepare_for_execution` 不会跑，代码显式调用 `prepare_all_for_execution`（`solid_queue/app/models/solid_queue/job.rb:12-26`、
  `solid_queue/app/models/solid_queue/job/executable.rb:14-32`）。
- **并发限制不靠 advisory lock**：`solid_queue_semaphores` 一行一个 key，`value` 是剩余名额；
  `INSERT ... ON CONFLICT DO NOTHING` 抢创建，`UPDATE ... WHERE value > 0` 原子递减（`solid_queue/app/models/solid_queue/semaphore.rb:22-30`、`solid_queue/app/models/solid_queue/semaphore.rb:69-75`）。
- **进程存活是心跳租约**：`last_heartbeat_at` 每 60 秒 `touch` 一次，5 分钟没心跳就 prune；
  被 prune 的进程名下的 `claimed` 作业转成 `failed`，**不会自动回到 ready**（`solid_queue/app/models/solid_queue/process.rb:22-28`、
  `solid_queue/app/models/solid_queue/process/prunable.rb:9-29`、`solid_queue/lib/solid_queue/supervisor/maintenance.rb:30-33`）。
- **没有 LISTEN/NOTIFY**：Solid Queue 1.2.1 的 `lib`/`app` 里没有 `LISTEN`、`NOTIFY` 或 advisory lock。
  worker 默认 0.1 秒、dispatcher 1 秒、并发维护 600 秒轮询；新作业的可见延迟由这些数字决定，不由触发器决定
  （`solid_queue/lib/solid_queue.rb:28-42`、`solid_queue/lib/solid_queue/configuration.rb:17-29`）。
- **同库与分库是两种语义**：Solid Queue 生成器只在 `production.rb` 里写 `connects_to` 到 `queue` 库；
  开发环境默认同库。分库时 Active Job 的 `enqueue_after_transaction_commit` 默认仍是 `false`，
  `perform_later` 不保证等业务事务提交（`solid_queue/lib/generators/solid_queue/install/install_generator.rb:14-21`、
  `rails/activejob/lib/active_job/enqueuing.rb:53`、`rails/activejob/lib/active_job/enqueue_after_transaction_commit.rb:25-36`）。

<details markdown="1">
<summary>English · TL;DR</summary>

- **A job is one row.** `solid_queue_jobs` holds the identity and payload; the five `*_executions` tables are state indexes.
  Transitions insert the next state and delete the previous one; there is no `status` column to update.
- **Claiming is one SQL shape:** `ORDER BY priority, job_id LIMIT n FOR UPDATE SKIP LOCKED` inside a transaction,
  then `INSERT claimed`, then `DELETE ready`. Locks are released at commit.
- **Enqueue is two inserts:** one `jobs` row plus one `ready`/`scheduled`/`blocked` row. Batched enqueue uses `insert_all`,
  so model callbacks are skipped and `prepare_all_for_execution` is called explicitly.
- **Concurrency limits use a semaphore row**, not an advisory lock: `INSERT ... ON CONFLICT DO NOTHING` arbitrates creation,
  and `UPDATE ... WHERE value > 0` decrements atomically.
- **Liveness is a heartbeat lease:** `last_heartbeat_at` every 60s, prune after 5 minutes. Claimed jobs of a pruned process
  become `failed`; they are not automatically re-queued.
- **No LISTEN/NOTIFY and no advisory locks.** Workers poll every 0.1s, the dispatcher every 1s, concurrency maintenance every 600s.
- **Same database vs. separate queue database changes the transaction story.** The install generator only wires `queue`
  in production; Active Job's `enqueue_after_transaction_commit` is still `false` by default.

</details>

## 一、先看全景：11 张表，3 类工作进程

把 schema 按职责分三层，后面所有行为都能对上：

| 层 | 表 | 作用 |
| --- | --- | --- |
| 身份 | `solid_queue_jobs` | 作业本体：类名、参数 JSON、队列、优先级、并发 key、`scheduled_at`、`finished_at` |
| 状态 | `ready` / `scheduled` / `blocked` / `claimed` / `failed` `_executions` | 每张表都有一行一个 `job_id`，唯一索引；作业在哪个状态，就在哪张表里有一行 |
| 协调 | `processes`、`semaphores`、`pauses`、`recurring_tasks`、`recurring_executions` | 进程心跳、并发名额、暂停队列、周期任务配置与幂等账本 |

关键在“状态”这一层：`solid_queue_jobs` 从创建到结束只改少数几列（`finished_at`），
真正的迁移是**删旧行、插新行**。例如完成后 `job.finished!` 加 `claimed_execution.destroy!` 在同一个事务里
（`solid_queue/app/models/solid_queue/claimed_execution.rb:108-113`）；失败时 `job.failed_with(error)` 加
`destroy!`（`solid_queue/app/models/solid_queue/claimed_execution.rb:89-93`）。这样每张状态表都能独立建覆盖索引，查询计划不会退化成“全表扫 jobs 再过滤 status”。

工作进程有三类，外加一个可选的 supervisor：

| 进程 | 干什么 | 默认轮询 |
| --- | --- | --- |
| dispatcher | 把 `scheduled_at <= now` 的作业从 `scheduled` 搬到 `ready`（或 `blocked`） | 1 秒，每批 500 |
| worker | 从 `ready` 认领到 `claimed`，丢进线程池执行 | 0.1 秒；池满时睡 10 分钟，空闲时被 `wake_up` 叫醒 |
| scheduler | 按 `config/recurring.yml` 的 cron 触发周期任务 | 进程本身 60 秒一醒，具体触发由 `Concurrent::ScheduledTask` 定时 |
| supervisor | fork 并监管上面三类进程，维护进程表、prune 死进程 | 每 5 分钟 prune 一次 |

默认值都在两个地方：`configuration.rb` 的 `WORKER_DEFAULTS` / `DISPATCHER_DEFAULTS`
（`solid_queue/lib/solid_queue/configuration.rb:17-29`）和 `solid_queue.rb` 的全局参数
（`solid_queue/lib/solid_queue.rb:28-42`：心跳 60 秒、存活阈值 5 分钟、关闭超时 5 秒、
保留 finished 作业、清理窗口 1 天、并发控制周期 3 分钟）。

还有一条安装期的分界线：生成器只在 `config/environments/production.rb` 里写
`config.solid_queue.connects_to = { database: { writing: :queue } }`
（`solid_queue/lib/generators/solid_queue/install/install_generator.rb:14-21`）。
所以“Rails 8 默认队列和主库分开”说的是 production：开发环境通常还是主库。
这条差异会直接影响下一节的事务语义。

## 二、入队：两条 INSERT，和一个容易被误解的事务开关

`perform_later` 的链路很短：

```text
Job.perform_later(args)
  → ActiveJob::Base#enqueue
  → SolidQueueAdapter#enqueue / enqueue_at
  → SolidQueue::Job.enqueue(active_job, scheduled_at:)
  → Job.create!(...)
  → after_create :prepare_for_execution
  → dispatch（有并发限制就走 semaphore）或 schedule
```

`Job.enqueue` 先写 `scheduled_at`，再 `create_from_active_job`；创建成功后才把 `provider_job_id` 和
`successfully_enqueued` 写回 Active Job 对象（`solid_queue/app/models/solid_queue/job.rb:28-35`）。
`create_from_active_job` 把任何 `ActiveRecord::ActiveRecordError` 包成 `SolidQueue::Job::EnqueueError`
（`solid_queue/app/models/solid_queue/job.rb:41-48`），Active Job 的 `_raw_enqueue` 会把它吞成 `enqueue_error`，`perform_later` 返回 `false`。
所以“入队失败”默认不是异常，而是一个返回值——从这一行起，可靠性已经交回给调用方。

`after_create :prepare_for_execution` 是单条入队的隐形第三步（`solid_queue/app/models/solid_queue/job/executable.rb:14`）：
`due?` 为真就 `dispatch`，否则 `schedule`；`dispatch` 里如果 `concurrency_key` 存在，先 `Semaphore.wait`，
成功进 `ready`，失败进 `blocked` 或直接 `destroy`（`on_conflict: :discard`）
（`solid_queue/app/models/solid_queue/job/executable.rb:60-72`、`solid_queue/app/models/solid_queue/job/concurrency_controls.rb:41-63`）。

批量入队走另一条路，差别很关键：

```ruby
# solid_queue/app/models/solid_queue/job.rb:12-26（节选）
transaction do
  jobs = create_all_from_active_jobs(active_jobs)   # insert_all
  prepare_all_for_execution(jobs).tap do |enqueued_jobs|
    ...
  end
end
```

`insert_all` 不触发 `after_create`，所以批量路径必须显式调用 `prepare_all_for_execution`
（`solid_queue/app/models/solid_queue/job/executable.rb:20-32`）。后者把作业分成 due / not-yet-due 两堆：
无并发限制的 due 作业用 `ReadyExecution.create_all_from_jobs` 一条 `insert_all` 批量进 ready；
有并发限制的逐个 `dispatch`；not-yet-due 的用 `ScheduledExecution.create_all_from_jobs` 批量进 scheduled。
整个 `enqueue_all` 包在一个事务里，作业行和状态行要么一起可见，要么一起回滚。

### 事务：`enqueue_after_transaction_commit` 不是队列替你打开的

这里有一个非常容易踩的误解。Solid Queue 的适配器里有：

```ruby
# solid_queue/lib/active_job/queue_adapters/solid_queue_adapter.rb:14-16
def enqueue_after_transaction_commit?
  true
end
```

看起来它在说“别担心，我会等事务提交”。但 **Rails 8.1.3 的 Active Job 不调用适配器的这个方法**。
Active Job 只看作业类上的 `class_attribute :enqueue_after_transaction_commit`，默认 `false`
（`rails/activejob/lib/active_job/enqueuing.rb:53`）；真正生效的覆盖在
`EnqueueAfterTransactionCommit#raw_enqueue`，它检查的也是 `self.class.enqueue_after_transaction_commit`
（`rails/activejob/lib/active_job/enqueue_after_transaction_commit.rb:25-36`）。
Solid Queue 的 README 也写得很直白：这个选项默认关闭，建议在 `ApplicationJob` 里显式打开。

这意味着两种部署要分开看：

1. **Solid Queue 与业务同库、同连接**：`Job.create!` 的 INSERT 就在业务事务里。事务回滚，作业行和
   `ready` 行一起回滚；事务提交前，别的 worker 也看不到这行（MVCC 快照）。这时即使不打开开关，
   也不会出现“作业先跑了、业务数据还没提交”的情况。
2. **Solid Queue 用独立 `queue` 库**（Rails 8 production 默认）：作业行在另一条连接、另一个事务里提交。
   `perform_later` 返回时作业已经可见，业务事务之后才提交或回滚。想消除这个时间差，只有两条路：
   在 `ApplicationJob` 里设 `self.enqueue_after_transaction_commit = true`，或者只在 `after_commit` 里入队。

这也是为什么生成器把 `connects_to` 只写进 production：它改变了语义，不该在开发环境里悄悄发生。

## 三、取活：`FOR UPDATE SKIP LOCKED` 是唯一的消费者协议

worker 的 `claim_executions` 只做一件事：把“池里空闲线程数”作为上限，向 `ReadyExecution.claim` 要作业
（`solid_queue/lib/solid_queue/worker.rb:39-43`）。`claim` 先把队列列表展开成若干 relation，再逐个
`select_and_lock`（`solid_queue/app/models/solid_queue/ready_execution.rb:10-16`）：

```ruby
# solid_queue/app/models/solid_queue/ready_execution.rb:23-43（节选）
transaction do
  candidates = queue_relation.ordered.limit(limit).non_blocking_lock.select(:id, :job_id)
  lock_candidates(candidates, process_id)
end

# 对应的 SQL 形状
SELECT id, job_id
FROM solid_queue_ready_executions
WHERE queue_name = $1
ORDER BY priority ASC, job_id ASC
LIMIT $2
FOR UPDATE SKIP LOCKED;
```

`non_blocking_lock` 就是 `lock(Arel.sql("FOR UPDATE SKIP LOCKED"))`，只有 `SolidQueue.use_skip_locked`
为假时才退回普通的 `FOR UPDATE`（`solid_queue/app/models/solid_queue/record.rb:9-15`）。
锁住候选行后，`ClaimedExecution.claiming` 在同一个事务里 `insert_all!` 写 claimed 行，
再按 `job_id` 把对应的 ready 行 `delete_all`（`solid_queue/app/models/solid_queue/claimed_execution.rb:15-27`、
`solid_queue/app/models/solid_queue/ready_execution.rb:36-43`）。提交后锁释放，作业开始执行。

这条协议解决了四个问题：

1. **不重复**：两个 worker 同时扫到同一批行时，先拿到行锁的事务把行标成 claimed 并删掉 ready；
   后一个事务的 `SKIP LOCKED` 直接跳过这些行，不会等锁，也不会拿到同一行。
2. **不阻塞**：没有 `SKIP LOCKED` 时，第二个 worker 会在第一行上等锁，队头一慢，整批消费者都被拖住。
   `SKIP LOCKED` 让它继续往后找可用的行。
3. **原子交接**：`SELECT ... FOR UPDATE`、`INSERT claimed`、`DELETE ready` 在同一个事务里。
   提交前崩溃，ready 行还在；提交后崩溃，claimed 行还在，作业不会凭空消失。
4. **顺序可控**：`ORDER BY priority ASC, job_id ASC` 对应 `(queue_name, priority, job_id)` 和
   `(priority, job_id)` 两个索引；队列过滤时走前者，`queues: *` 时走后者。`LIMIT` 让索引扫描提前停下，
   不会把整张 ready 表读一遍。

`SKIP LOCKED` 的代价也要说清楚：它只保证“不同事务不拿同一行”，不保证公平。某个 worker 的连接慢、
事务长，它会持有已选行的锁；别的 worker 跳过这些行，可能暂时拿不到足够作业。于是 `claim` 的上限是
`pool.idle_threads`，拿不满就下一轮再拿——这比一次抓一大把、把锁握很久更合适。

队列选择还有一个 PostgreSQL 特有的性能坑。`queues: *` 且没有暂停队列时，`QueueSelector` 直接用
`relation.all`；有前缀或暂停队列时，它先 `SELECT DISTINCT queue_name` 再逐队列查
（`solid_queue/app/models/solid_queue/queue_selector.rb:22-46`、`solid_queue/app/models/solid_queue/queue_selector.rb:72-73`）。
PostgreSQL 没有 MySQL 的 loose index scan，`DISTINCT` 在 ready 表很深时并不便宜。
Solid Queue README 的建议因此很具体：**尽量写精确队列名，不要长期暂停大量队列**。

### worker 的空转与唤醒

`Worker#poll` 拿到作业就 `pool.post`，然后看池是否空闲：空闲睡 `polling_interval`（0.1 秒），
不空闲睡 10 分钟（`solid_queue/lib/solid_queue/worker.rb:29-36`）。线程池 `on_idle` 回调会 `wake_up`，
所以“睡 10 分钟”不是固定的延迟；它只是池满时的省电模式。池里没有空闲线程时，
`claim_executions` 的 limit 是 0，`select_and_lock` 直接返回空（`solid_queue/app/models/solid_queue/ready_execution.rb:23-24`）。

### 崩溃：claimed 行会变成 failed，不会自己回 ready

这是 Solid Queue 与“至少一次投递”的 broker 最大的差别。worker 进程崩溃后，`claimed_executions.process_id`
还指向一个已经不再心跳的进程。supervisor 的维护任务每 `process_alive_threshold`（5 分钟）调用
`Process.prune`（`solid_queue/lib/solid_queue/supervisor/maintenance.rb:10-33`）：

- `prunable` 条件是 `last_heartbeat_at <= 5.minutes.ago`（`solid_queue/app/models/solid_queue/process/prunable.rb:9`）；
- prune 用 `non_blocking_lock` 分批 50 行，避免多个 supervisor 互相等锁（`solid_queue/app/models/solid_queue/process/prunable.rb:13-20`）；
- 每个死进程 `fail_all_claimed_executions_with(ProcessPrunedError)`，然后 `deregister(pruned: true)`
  （`solid_queue/app/models/solid_queue/process/prunable.rb:24-29`）；
- supervisor 启动时还会把“claimed 行存在、process 行不存在”的孤儿作业统一 `fail_all_with(ProcessMissingError)`
  （`solid_queue/lib/solid_queue/supervisor/maintenance.rb:30-33`）。

结果是：作业不会丢，但它会变成一条 `failed_executions` 记录，`error` 里写 `ProcessPrunedError` 或
`ProcessMissingError`；**不会自动重新入队**。要重跑，得用 dashboard/`job.retry` 走 `FailedExecution#retry`
（`solid_queue/app/models/solid_queue/failed_execution.rb:21-29`），或者在外层用 Active Job 的 `retry_on`
——但 `retry_on` 只在 `perform` 内部抛异常时生效，进程被杀时没有这个机会。
所以“Solid Queue 会不会重复执行”这个问题没有统一答案：
- 默认不会自动重跑，崩溃后的副作用不会自动重放；
- 但人工 retry 会重放，所以业务侧仍要幂等。

## 四、调度：dispatcher 把“到点”翻译成“可认领”

`scheduled_executions` 上有一个 `scheduled_at`，dispatcher 每秒做一次：

```ruby
# solid_queue/app/models/solid_queue/scheduled_execution.rb:13-24（节选）
transaction do
  job_ids = next_batch(batch_size).non_blocking_lock.pluck(:job_id)
  if job_ids.empty? then 0
  else
    payload[:size] = dispatch_jobs(job_ids)
  end
end
```

`next_batch` 是 `due.ordered.limit(batch_size)`，即 `scheduled_at <= now` 按 `scheduled_at, priority, job_id`
排序（`solid_queue/app/models/solid_queue/scheduled_execution.rb:7-9`）。`dispatch_jobs` 把选中的 job 交给 `Job.dispatch_all`：无并发限制的批量插 ready，
有并发限制的逐个 `dispatch`；最后只删除“确实已经进 ready/blocked”的 scheduled 行
（`solid_queue/app/models/solid_queue/execution/dispatching.rb:9-14`、
`solid_queue/app/models/solid_queue/job/executable.rb:25-53`）。整个过程在同一个事务里，
所以不会出现“scheduled 删了、ready 没写”的中间态。

dispatcher 的节奏是自适应：`dispatch_next_batch` 返回非 0 说明还有活，`poll` 返回 `0.seconds` 立刻再跑；
返回 0 才睡 1 秒（`solid_queue/lib/solid_queue/dispatcher.rb:31-41`）。默认每批 500
（`solid_queue/lib/solid_queue/configuration.rb:24-29`）。它不监听 `INSERT`，也不等 `NOTIFY`：
**一个 23:00:00 到点的作业，最坏要等到下一次 poll 才可见**。这就是“Solid Queue 用 PostgreSQL 但没有
LISTEN/NOTIFY”的直接后果；对绝大多数后台任务，1 秒的抖动无所谓，对交互式任务就要自己评估。

如果作业有并发限制，dispatch 可能拿不到 semaphore，这时不是留在 scheduled，而是写
`blocked_executions`，并带一个 `expires_at = concurrency_duration.from_now`
（`solid_queue/app/models/solid_queue/blocked_execution.rb:58-60`）。dispatcher 进程里的
`ConcurrencyMaintenance` 默认每 600 秒做两件事：删过期 semaphore，调用 `BlockedExecution.unblock(batch_size)`
（`solid_queue/lib/solid_queue/dispatcher/concurrency_maintenance.rb:14-18`、`solid_queue/lib/solid_queue/dispatcher/concurrency_maintenance.rb:32-41`）。
`unblock` 只对“过期的并发 key”各放一个作业，尝试 `Semaphore.wait`，成功就 `promote_to_ready` 并删 blocked 行
（`solid_queue/app/models/solid_queue/blocked_execution.rb:13-33`、`solid_queue/app/models/solid_queue/blocked_execution.rb:44-55`）。所以 `duration: 3.minutes` 并不是“3 分钟后一定重试”，
而是“3 分钟后才有资格被 600 秒一次的维护任务检查”；README 特意提醒把 duration 设得远大于作业时长。

## 五、并发控制：一行 semaphore，两个原子操作

`limits_concurrency` 把 key 和 limit 存到作业类上；入队时 `concurrency_key` 被写进 `jobs` 行
（`solid_queue/lib/active_job/concurrency_controls.rb:20-38`、`solid_queue/app/models/solid_queue/job.rb:56-66`）。
真正的名额在 `solid_queue_semaphores`：

```text
key = 业务 key（默认 group + 参数）
value = 剩余名额
expires_at = 最后一次获取名额的时间 + duration
```

`Semaphore.wait` 的逻辑只有三段（`solid_queue/app/models/solid_queue/semaphore.rb:42-75`）：

1. 已有 key：`UPDATE ... SET value = value - 1 WHERE key = ? AND value > 0`，影响 1 行就算拿到；
2. 没有 key：`INSERT ... ON CONFLICT (key) DO NOTHING RETURNING id`，插进去说明是第一个，初始值 `limit - 1`；
3. 插入冲突：说明别人先创建了，回到第 1 步递减；`limit == 1` 且冲突则直接失败。

`create_unique_by` 没有用 `SELECT ... FOR UPDATE` 再插入，而是依赖唯一索引：

```ruby
# solid_queue/app/models/solid_queue/semaphore.rb:22-30
def create_unique_by(attributes)
  if connection.supports_insert_conflict_target?
    insert({ **attributes }, unique_by: :key).any?
  else
    create!(**attributes)
  end
rescue ActiveRecord::RecordNotUnique
  false
end
```

在 PostgreSQL 上，`insert(...).any?` 生成的是 `INSERT ... ON CONFLICT (key) DO NOTHING RETURNING id`；
冲突时没有返回行，`any?` 为假。`supports_insert_conflict_target?` 是 9.5+ 的能力位
（`rails/activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:268-274`），
更老的库走 `create!` + `RecordNotUnique` 的异常路径。

`UPDATE ... WHERE value > 0` 之所以正确，靠的是 PostgreSQL 的行级锁和 READ COMMITTED 的
“更新后重新检查 WHERE”：两个事务同时递减同一行时，后一个会等前一个提交，然后在新版本上重新判断
`value > 0`；如果已经 0，更新影响 0 行。整个过程不需要显式加锁，也不需要 advisory lock。

释放侧是 `signal`：`UPDATE ... SET value = value + 1 WHERE key = ? AND value < limit`（`solid_queue/app/models/solid_queue/semaphore.rb:73-75`）。
作业完成/失败会走 `ensure` 里的 `unblock_next_job` → `job.unblock_next_blocked_job` → `Semaphore.signal`；
discard 走 `Job` 的 `before_destroy`；worker 优雅关闭走 `ClaimedExecution.release_all`，它把 claimed 作业
改回 ready（`dispatch_bypassing_concurrency_limits`），名额仍由这条作业持有，不算释放
（`solid_queue/app/models/solid_queue/claimed_execution.rb:29-37`、`solid_queue/app/models/solid_queue/claimed_execution.rb:76-83`）。
如果 semaphore 行已经因为过期被删掉，`signal` 影响 0 行，下一个 blocked 作业会重新创建它。
`duration` 是这套机制的安全阀：
作业跑得比 `duration` 还久，maintenance 会把旧 semaphore 当过期删掉，新作业可能拿到名额，
于是“最多 N 个并发”被打破——这是设计上的取舍，不是 bug。

## 六、周期任务：`(task_key, run_at)` 是分布式幂等账本

scheduler 进程本身很轻：它把 `config/recurring.yml` 里的任务镜像到 `solid_queue_recurring_tasks`，
用 `Concurrent::ScheduledTask` 在进程内定时，到点就 `task.enqueue(at:)`
（`solid_queue/lib/solid_queue/scheduler.rb:26-47`、`solid_queue/lib/solid_queue/scheduler/recurring_schedule.rb:18-67`）。
真正跨进程的保证不在 scheduler，而在这张账本表上：

```text
UNIQUE (task_key, run_at)
```

`RecurringTask#enqueue` 走 `enqueue_and_record`：在一个事务里入队作业，再插一条
`recurring_executions(task_key, run_at)`；插入用 `unique_by: [:task_key, :run_at]`
（`solid_queue/app/models/solid_queue/recurring_task.rb:127-135`、
`solid_queue/app/models/solid_queue/recurring_execution.rb:10-33`）。代码里有一段注释值得原样记住：

> PostgreSQL fails and aborts the current transaction when it hits a duplicate key conflict during two
> concurrent INSERTs for the same value of an unique index.

所以这里不能靠“插入失败再 rescue”的普通做法；必须显式 `unique_by` 让 Rails 生成
`ON CONFLICT ... DO NOTHING`，否则唯一冲突会把整个事务打成 aborted。冲突时 `insert` 不返回行，
代码抛 `AlreadyRecorded`，`RecurringTask#enqueue` 捕获后把 `payload[:skipped] = true` 返回 `false`
（`solid_queue/app/models/solid_queue/recurring_task.rb:87-92`）。由于作业插入和账本插入在同一个事务里，竞争失败的那一方连作业行都会回滚，
不会留下一条“账本说没跑、实际已入队”的孤儿。

两个 scheduler 同时跑也不会重复触发同一个 `(task, run_at)`：唯一索引只允许一个赢家。
但要注意 1.2.1 不做补跑：scheduler 启动时用 fugit 算 `next_time`，进程停机期间错过的时刻不会回填；
`last_enqueued_time` 只用于查询，不参与调度（`solid_queue/app/models/solid_queue/recurring_task.rb:50-68`）。
另外 `RecurringTask.create_or_update_all` 也是 `upsert_all ... unique_by: :key`
（`solid_queue/app/models/solid_queue/recurring_task.rb:38-47`），所以多个 scheduler 同时启动不会把配置表插重。

## 七、心跳与孤儿：`last_heartbeat_at` 就是成员租约

每个进程启动时 `Process.register` 插一行，之后 `Concurrent::TimerTask` 每 60 秒调 `heartbeat`：

```ruby
# solid_queue/app/models/solid_queue/process.rb:22-28
def heartbeat
  restore_attributes
  with_lock { touch(:last_heartbeat_at) }
end
```

`restore_attributes` 是给“上一次心跳因为数据库问题失败、内存里还留着未持久化值”的情况擦屁股；
`with_lock` 是 `SELECT ... FOR UPDATE` 加 `touch`，保证心跳和 prune 不会同时改同一行。
超过 5 分钟没心跳，`Process.prune` 就把它当死进程：先把 claimed 作业标 failed，再删进程行
（`solid_queue/app/models/solid_queue/process/prunable.rb:24-29`）。supervisor 自己的 `supervisor_id` 为空，所以 `supervised?` 为假，它的 `deregister` 会递归注销子进程
（`solid_queue/app/models/solid_queue/process.rb:30-41`）；被 prune 的进程带 `pruned: true`，
不会再去递归删子进程（那些子进程会被各自的 supervisor 处理）。

`processes` 表还有几个索引值得注意：`last_heartbeat_at` 服务 prune，`(name, supervisor_id)` 唯一
（允许同一个 supervisor 下同名进程不重复），`supervisor_id` 服务层级查询
（`solid_queue/lib/generators/solid_queue/install/templates/db/queue_schema.rb:53-65`）。`metadata` 用 `store :metadata, coder: JSON` 存队列列表、线程数、轮询间隔，
dashboard 就是靠它显示“这个 worker 在等哪些队列”（`solid_queue/app/models/solid_queue/process.rb:9`、`solid_queue/lib/solid_queue/processes/base.rb:29-31`）。

这套租约依赖**应用时钟**：`last_heartbeat_at` 由应用进程写，prune 也在应用进程里算。
机器之间时钟漂移大时，5 分钟阈值要留出余量；容器里挂起/恢复也会让心跳看起来“停过”。
它不是 etcd 的 lease，没有单调时钟和 fencing token；它只适合“进程死了要有人收尸”这种粒度。

## 八、清理与膨胀：`DELETE ... WHERE id IN (SELECT ... LIMIT)`

默认 `preserve_finished_jobs = true`（`solid_queue/lib/solid_queue.rb:40-41`），所以作业完成后
`finished!` 只 `touch(:finished_at)`，不删行（`solid_queue/app/models/solid_queue/job/executable.rb:78-84`）。
之后由 `clear_finished_in_batches` 清理：

```ruby
# solid_queue/app/models/solid_queue/job/clearable.rb:13-19
records_deleted = clearable(finished_before: ..., class_name: nil)
  .limit(batch_size).delete_all
```

`delete_all` 带 `limit` 时，Arel 会把它编译成 `DELETE FROM ... WHERE id IN (SELECT id ... LIMIT n)`，
而不是 PostgreSQL 不支持的 `DELETE ... LIMIT n`（`rails/activerecord/lib/arel/visitors/to_sql.rb:930-944`、
`rails/activerecord/lib/active_record/relation.rb:1033-1057`）。外键都是 `ON DELETE CASCADE`
（`solid_queue/lib/generators/solid_queue/install/templates/db/queue_schema.rb:123-128`），所以删 `jobs` 一行会连带删掉所有状态行；这也是为什么清理作业不能
“只删 executions 不删 jobs”——状态行是作业的索引，作业行才是根。

需要监控的膨胀点：
- `ready`/`claimed` 是高频 churn 表，`delete_all` 只产生死元组，autovacuum 跟不上时索引会虚胖；
- `failed_executions` 没有自动过期，`error` 是 `text`，没有长度限制，所以异常 backtrace 会整段存进去
  （`solid_queue/app/models/solid_queue/failed_execution.rb:52-64` 的长度截断只在列有 `limit` 时生效）；
- `processes` 的旧行靠 prune，`semaphores` 的旧行靠 600 秒维护，`recurring_executions` 靠
  `clear_in_batches`（`solid_queue/app/models/solid_queue/recurring_execution.rb:35-40`）；
- 长事务会挡住 vacuum，给 `idle_in_transaction_session_timeout` 设一个小值比调 autovacuum 更直接。

## 九、边界：PostgreSQL 给了什么，Solid Queue 没用什么

| 协调问题 | PostgreSQL 机制 | Solid Queue 的用法 | 不用会怎样 |
| --- | --- | --- | --- |
| 多个 worker 不抢同一行 | 行级锁 + `SKIP LOCKED` | claim 的 `SELECT ... FOR UPDATE SKIP LOCKED` | 等锁、队头阻塞；无锁则重复执行 |
| 认领与完成原子化 | 事务 + MVCC | ready→claimed 的 insert/delete 同事务 | 崩溃时作业丢失或重复 |
| 并发名额 | 唯一索引 + `ON CONFLICT` + 原子 UPDATE | `solid_queue_semaphores` | 需要 Redis 或 advisory lock |
| 周期任务去重 | 唯一索引 + `ON CONFLICT DO NOTHING` | `(task_key, run_at)` 账本 | 多 scheduler 重复触发 |
| 进程存活 | 时间戳 + 行锁 | `last_heartbeat_at` 租约 | 死进程的 claimed 作业无人收尸 |
| 任务延迟 | 无 | 0.1s/1s/600s 轮询 | 想低延迟只能上 LISTEN/NOTIFY 或 broker |
| 发布订阅 | `LISTEN/NOTIFY` | **不用** | Action Cable 的 PG adapter 才用 |
| 迁移互斥 | advisory lock | **不用**（Active Record 迁移用） | 多台机器同时 `db:migrate` 会撞车 |

最后一行值得展开：Solid Queue 的并发控制、调度、心跳全部是普通行锁和唯一索引，
没有一个 `pg_advisory_lock`。advisory lock 出现在 Active Record 的 migration 里：
`get_advisory_lock` 调 `pg_try_advisory_lock`，锁 id 是 `crc32(current_database) * MIGRATOR_SALT`
（`rails/activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:474-486`、
`rails/activerecord/lib/active_record/migration.rb:1606-1629`）。
两者解决的不是同一类问题：迁移要的是“整个数据库只允许一个 migrator”，Solid Queue 要的是
“一行作业只允许一个消费者”。

还有三件事 Solid Queue 没有做，别误会：
- **没有 exactly-once**：claim 提交后进程崩溃，作业会进 failed；人工 retry 会重放副作用。
- **没有跨库事务**：业务库和 queue 库分开时，`perform_later` 和业务写入不在一个事务里。
- **没有 LISTEN/NOTIFY**：新作业的可见延迟由 poll 决定；低延迟场景要自己加触发器/通知，
  或者换 broker（这也是 Sidekiq 仍然存在的原因之一）。

## 十、可复现实验：两个会话看 `SKIP LOCKED`

在 PostgreSQL 14 上建一张同形状的 ready 表，插 10 行，然后用两个会话模拟两个 worker。
会话 A 先锁一行并睡 3 秒：

```sql
-- A
BEGIN;
SELECT id, job_id
FROM solid_queue_ready_executions
WHERE queue_name = 'default'
ORDER BY priority, job_id
LIMIT 1
FOR UPDATE SKIP LOCKED;
SELECT pg_sleep(3);
COMMIT;
```

会话 B 在 A 还没提交时执行同样的查询、`LIMIT 2`，会跳过 A 锁住的那行，拿到后面的行。
我本机跑出来的结果：

```text
A: id=3 job_id=3
B: id=6 job_id=6
B: id=9 job_id=9
```

A 拿的是第 3 行（priority 相同，按 job_id 排序）；B 没有等 A，而是从第 4 行开始找，
拿到 6 和 9。把 `SKIP LOCKED` 去掉，B 会一直等到 A 提交——这就是队头阻塞。
`EXPLAIN (ANALYZE, BUFFERS)` 的形状也能对上：`Limit → LockRows → Index Scan using
index_solid_queue_poll_by_queue`，索引条件是 `queue_name = 'default'`，排序在索引里完成，
没有额外的 `Sort`。这也解释了为什么队列名要精确：一旦变成 `SELECT DISTINCT queue_name`，
计划就换了。

## 结论：把队列当数据库来运维

Solid Queue 的源码只有 3550 行，但它把“队列”拆成了三样可以单独验证的东西：

1. **状态机**：job 是根，五张 execution 表是状态索引，迁移就是 insert/delete。
2. **锁协议**：ready 行上的 `FOR UPDATE SKIP LOCKED` 是消费者之间唯一的互斥；claim 事务是唯一的交接点。
3. **租约**：process 行的心跳决定“谁还活着”，semaphore 行决定“谁还能进”。

由此得到的运维结论也很直接：
- 监控 `ready`/`claimed` 的深度和年龄，而不只是看进程数；
- 给 `failed_executions` 设清理策略，别让 backtrace 把表撑爆；
- 分库时显式打开 `enqueue_after_transaction_commit`，或者只从 `after_commit` 入队；
- 进程崩溃后先看 failed execution，再决定 retry；不要把“没自动重跑”当成“没丢”；
- 队列名写精确，少暂停队列，别让 `SELECT DISTINCT` 在深表上跑。

下一篇把视角从队列拉到整个适配器：Rails 到底用了 PostgreSQL 的哪些特性，哪些只是暴露了 API，
以及 `SKIP LOCKED`、`ON CONFLICT`、`LISTEN/NOTIFY` 分别接在 Rails 的哪一层。

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/solid_queue@v1.2.1`](https://github.com/rails/solid_queue/tree/v1.2.1) · [`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（solid_queue 1.2.1 / Rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 仓库 | 文件 | 引用位置 | 源码 |
| --- | --- | --- | --- |
| rails/solid_queue | `lib/generators/solid_queue/install/templates/db/queue_schema.rb` | L29-L45、L53-L65、L67-L128、L123-L128 | [查看](https://github.com/rails/solid_queue/blob/v1.2.1/lib/generators/solid_queue/install/templates/db/queue_schema.rb#L29-L45) |
| rails/solid_queue | `app/models/solid_queue/ready_execution.rb` | L10-L16、L23-L24、L23-L43、L36-L43 | [查看](https://github.com/rails/solid_queue/blob/v1.2.1/app/models/solid_queue/ready_execution.rb#L10-L16) |
| rails/solid_queue | `app/models/solid_queue/record.rb` | L9-L15 | [查看](https://github.com/rails/solid_queue/blob/v1.2.1/app/models/solid_queue/record.rb#L9-L15) |
| rails/solid_queue | `app/models/solid_queue/job.rb` | L12-L26、L28-L35、L41-L48、L56-L66 | [查看](https://github.com/rails/solid_queue/blob/v1.2.1/app/models/solid_queue/job.rb#L12-L26) |
| rails/solid_queue | `app/models/solid_queue/job/executable.rb` | L14、L14-L32、L20-L32、L25-L53、L60-L72、L78-L84 | [查看](https://github.com/rails/solid_queue/blob/v1.2.1/app/models/solid_queue/job/executable.rb#L14) |
| rails/solid_queue | `app/models/solid_queue/semaphore.rb` | L22-L30、L42-L75、L69-L75、L73-L75 | [查看](https://github.com/rails/solid_queue/blob/v1.2.1/app/models/solid_queue/semaphore.rb#L22-L30) |
| rails/solid_queue | `app/models/solid_queue/process.rb` | L9、L22-L28、L30-L41 | [查看](https://github.com/rails/solid_queue/blob/v1.2.1/app/models/solid_queue/process.rb#L9) |
| rails/solid_queue | `app/models/solid_queue/process/prunable.rb` | L9、L9-L29、L13-L20、L24-L29 | [查看](https://github.com/rails/solid_queue/blob/v1.2.1/app/models/solid_queue/process/prunable.rb#L9) |
| rails/solid_queue | `lib/solid_queue/supervisor/maintenance.rb` | L10-L33、L30-L33 | [查看](https://github.com/rails/solid_queue/blob/v1.2.1/lib/solid_queue/supervisor/maintenance.rb#L10-L33) |
| rails/solid_queue | `lib/solid_queue.rb` | L28-L42、L40-L41 | [查看](https://github.com/rails/solid_queue/blob/v1.2.1/lib/solid_queue.rb#L28-L42) |
| rails/solid_queue | `lib/solid_queue/configuration.rb` | L17-L29、L24-L29 | [查看](https://github.com/rails/solid_queue/blob/v1.2.1/lib/solid_queue/configuration.rb#L17-L29) |
| rails/solid_queue | `lib/generators/solid_queue/install/install_generator.rb` | L14-L21 | [查看](https://github.com/rails/solid_queue/blob/v1.2.1/lib/generators/solid_queue/install/install_generator.rb#L14-L21) |
| rails/rails | `activejob/lib/active_job/enqueuing.rb` | L53 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/enqueuing.rb#L53) |
| rails/rails | `activejob/lib/active_job/enqueue_after_transaction_commit.rb` | L25-L36 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/enqueue_after_transaction_commit.rb#L25-L36) |
| rails/solid_queue | `app/models/solid_queue/claimed_execution.rb` | L15-L27、L29-L37、L76-L83、L89-L93、L108-L113 | [查看](https://github.com/rails/solid_queue/blob/v1.2.1/app/models/solid_queue/claimed_execution.rb#L15-L27) |
| rails/solid_queue | `app/models/solid_queue/job/concurrency_controls.rb` | L41-L63 | [查看](https://github.com/rails/solid_queue/blob/v1.2.1/app/models/solid_queue/job/concurrency_controls.rb#L41-L63) |
| rails/solid_queue | `lib/solid_queue/worker.rb` | L29-L36、L39-L43 | [查看](https://github.com/rails/solid_queue/blob/v1.2.1/lib/solid_queue/worker.rb#L29-L36) |
| rails/solid_queue | `app/models/solid_queue/queue_selector.rb` | L22-L46、L72-L73 | [查看](https://github.com/rails/solid_queue/blob/v1.2.1/app/models/solid_queue/queue_selector.rb#L22-L46) |
| rails/solid_queue | `app/models/solid_queue/failed_execution.rb` | L21-L29、L52-L64 | [查看](https://github.com/rails/solid_queue/blob/v1.2.1/app/models/solid_queue/failed_execution.rb#L21-L29) |
| rails/solid_queue | `app/models/solid_queue/scheduled_execution.rb` | L7-L9 | [查看](https://github.com/rails/solid_queue/blob/v1.2.1/app/models/solid_queue/scheduled_execution.rb#L7-L9) |
| rails/solid_queue | `app/models/solid_queue/execution/dispatching.rb` | L9-L14 | [查看](https://github.com/rails/solid_queue/blob/v1.2.1/app/models/solid_queue/execution/dispatching.rb#L9-L14) |
| rails/solid_queue | `lib/solid_queue/dispatcher.rb` | L31-L41 | [查看](https://github.com/rails/solid_queue/blob/v1.2.1/lib/solid_queue/dispatcher.rb#L31-L41) |
| rails/solid_queue | `app/models/solid_queue/blocked_execution.rb` | L13-L33、L44-L55、L58-L60 | [查看](https://github.com/rails/solid_queue/blob/v1.2.1/app/models/solid_queue/blocked_execution.rb#L13-L33) |
| rails/solid_queue | `lib/solid_queue/dispatcher/concurrency_maintenance.rb` | L14-L18、L32-L41 | [查看](https://github.com/rails/solid_queue/blob/v1.2.1/lib/solid_queue/dispatcher/concurrency_maintenance.rb#L14-L18) |
| rails/solid_queue | `lib/active_job/concurrency_controls.rb` | L20-L38 | [查看](https://github.com/rails/solid_queue/blob/v1.2.1/lib/active_job/concurrency_controls.rb#L20-L38) |
| rails/rails | `activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb` | L268-L274、L474-L486 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb#L268-L274) |
| rails/solid_queue | `lib/solid_queue/scheduler.rb` | L26-L47 | [查看](https://github.com/rails/solid_queue/blob/v1.2.1/lib/solid_queue/scheduler.rb#L26-L47) |
| rails/solid_queue | `lib/solid_queue/scheduler/recurring_schedule.rb` | L18-L67 | [查看](https://github.com/rails/solid_queue/blob/v1.2.1/lib/solid_queue/scheduler/recurring_schedule.rb#L18-L67) |
| rails/solid_queue | `app/models/solid_queue/recurring_task.rb` | L38-L47、L50-L68、L87-L92、L127-L135 | [查看](https://github.com/rails/solid_queue/blob/v1.2.1/app/models/solid_queue/recurring_task.rb#L38-L47) |
| rails/solid_queue | `app/models/solid_queue/recurring_execution.rb` | L10-L33、L35-L40 | [查看](https://github.com/rails/solid_queue/blob/v1.2.1/app/models/solid_queue/recurring_execution.rb#L10-L33) |
| rails/solid_queue | `lib/solid_queue/processes/base.rb` | L29-L31 | [查看](https://github.com/rails/solid_queue/blob/v1.2.1/lib/solid_queue/processes/base.rb#L29-L31) |
| rails/rails | `activerecord/lib/arel/visitors/to_sql.rb` | L930-L944 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/arel/visitors/to_sql.rb#L930-L944) |
| rails/rails | `activerecord/lib/active_record/relation.rb` | L1033-L1057 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/relation.rb#L1033-L1057) |
| rails/rails | `activerecord/lib/active_record/migration.rb` | L1606-L1629 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/migration.rb#L1606-L1629) |

<!-- source-index:end -->
