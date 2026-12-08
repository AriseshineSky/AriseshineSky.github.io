---
title: "Sidekiq 的并发：线程池、fetch 与背压到底在限什么"
date: 2026-12-09 00:00:00 +0800
categories: [sidekiq, concurrency]
tags: [sidekiq, concurrency, threads, redis, throughput]
description: >-
  `concurrency: 5` 限的是同时在跑的作业数，不是 Redis 连接数，也不是 CPU。
  从 Manager 起 N 个 Processor、每个 Processor 一次只拿一个作业，到 Redis 连接池该开多大、
  队列延迟从哪里看，Capsule（7.0）如何按队列分组并发。钉 8.1.8。
---

> 本栏目第 5 篇 · 素材：[Scaling](https://github.com/sidekiq/sidekiq/wiki/Scaling)、[Advanced Options](https://github.com/sidekiq/sidekiq/wiki/Advanced-Options)、[Using Redis](https://github.com/sidekiq/sidekiq/wiki/Using-Redis)、[Problems and Troubleshooting](https://github.com/sidekiq/sidekiq/wiki/Problems-and-Troubleshooting)、[Metrics](https://github.com/sidekiq/sidekiq/wiki/Metrics)、[Reliability](https://github.com/sidekiq/sidekiq/wiki/Reliability)、[Ent Multi-Process](https://github.com/sidekiq/sidekiq/wiki/Ent-Multi-Process)，访问日期 2026-12-08（wiki commit `28cef14`）。
> 专栏导航：[Sidekiq 从入门到精通](/learning/sidekiq/)。
> 源码：`sidekiq` `v8.1.8`，commit `1b9e2c30c`，正文里的 `file:line` 均以此版本为准。

`concurrency` 常被同时当成三件事：CPU 核数、Redis 连接数、线程数。只有第三个对，而线程数又不等于吞吐——
线程在 `BRPOP` 里等作业时不产生吞吐，卡在慢 SQL 上时还占着名额。这篇把 `concurrency` 落到对象、连接池、
`BRPOP` 超时与队列延迟上，再讲 7.0 的 Capsule 怎样把"一个进程一种并发"拆成"一个队列集一种并发"。

## TL;DR

- `concurrency: 5`（`config.rb:15`）= 一个进程 5 个 Processor 线程、同时最多 5 个作业；不限 CPU 核数（MRI 一进程一核），不限 Redis 连接数，与 puma 线程数无关。
- 没有进程内作业队列：`Manager` 构造时建好 `concurrency` 个 `Processor`（`manager.rb:26`–`37`），`start` 才起线程（`manager.rb:39`、`processor.rb:67`），每个线程一次只要一个作业（`processor.rb:86`）。
- Redis 池按并发开：每 capsule 池 = 并发（`capsule.rb:99`–`102`），另有 10 条内部分池（`config.rb:171`–`178`）；`pool_timeout` 默认 1 秒（`redis_connection.rb:25`），启动时 `cli.rb:95`–`97` 拒绝"池比并发小"。
- fetch 不轮询：`BRPOP` 在 Redis 侧阻塞 2 秒（`fetch.rb:13`、`48`）；轮询的只有 schedule/retry，平均间隔 = 进程数 × `average_scheduled_poll_interval: 5`（`config.rb:18`、`scheduled.rb:182`）。
- OSS 没有队列上限也没有反压：client 无条件 `LPUSH`（`client.rb:292`–`304`），所以队列长度只能靠 `Queue#latency`（`api.rb:324`）观测，靠加进程或降单作业耗时处理。

<details markdown="1">
<summary>English</summary>

- `concurrency: 5` (`config.rb:15`) is five Processor threads and at most five running jobs per process. It caps neither CPU cores (one MRI process, one core) nor Redis connections, and is unrelated to puma threads.
- No in-process job queue: `Manager` builds `concurrency` `Processor` objects up front (`manager.rb:26`–`37`), `start` spawns their threads (`manager.rb:39`, `processor.rb:67`), each takes one job at a time (`processor.rb:86`).
- Redis pools follow concurrency: per-capsule pool equals its concurrency (`capsule.rb:99`–`102`), plus a 10-connection internal pool (`config.rb:171`–`178`). `pool_timeout` defaults to 1 second (`redis_connection.rb:25`); boot rejects a pool smaller than concurrency (`cli.rb:95`–`97`).
- Fetching does not poll: `BRPOP` blocks inside Redis for 2 seconds (`fetch.rb:13`, `48`). Only schedule/retry polls, averaging `process_count × average_scheduled_poll_interval: 5` (`config.rb:18`, `scheduled.rb:182`).
- OSS has no queue cap and no backpressure: the client `LPUSH`es unconditionally (`client.rb:292`–`304`), so length is observed via `Queue#latency` (`api.rb:324`) and fixed by more processes or shorter jobs.

</details>

## 一、`concurrency` 的准确含义

wiki 只给一句定义：控制单个进程可用线程数（Scaling）。默认 5 在 `config.rb:15`，被 `CLI#parse` 写进**默认
capsule**（`cli.rb:294`–`297`），被 `Manager` 读成线程数（`manager.rb:28`）。语义只有一个：同时在跑的作业数上限。

| 常被当成 | 实际关系 | 出处 |
| --- | --- | --- |
| CPU 核数 | 无关，MRI 一个进程只用一核 | Problems-and-Troubleshooting "Why isn't Sidekiq using all of the available cores?" |
| puma 线程数 | 无关，独立进程；只有 `RAILS_MAX_THREADS` 这个环境变量约定把两者绑到同一个数 | Scaling；`cli.rb:290` |
| Redis 连接数 | 间接：数据池 = 并发，另有固定 10 条内部池 | `capsule.rb:99`–`102`、`config.rb:171`–`178` |
| 关停超时 | `timeout: 25` 是 TERM 后等作业的截止时间，不是作业超时 | `config.rb:16`、`launcher.rb:57`–`58` |

最后一行最容易读反：Sidekiq 没有作业级超时，卡在 `Net::HTTP` 的作业会一直占着线程，`concurrency: 5` 于是变成
"4 个可用线程，直到重启"；排查靠 `TTIN` 打 backtrace（Problems-and-Troubleshooting）。改这个数优先级固定：
`-c`（`cli.rb:353`–`355`）> `RAILS_MAX_THREADS`（仅在无 `-c` 时，`cli.rb:290`）> YAML 的 `:concurrency:`。
wiki 只给边界：5 是起点（Scaling），判据是"线程全忙时 CPU 高但不满"，到 100% 就减、长期低于 50% 就加，
且不建议超过 50（Advanced Options）——经验值，照抄并标来源。

<details markdown="1">
<summary>English</summary>

The wiki gives one definition: the setting controlling threads available to one process (Scaling). The default 5 lives at
`config.rb:15`, is written into the **default capsule** by `CLI#parse` (`cli.rb:294`–`297`), and is read as a thread count
by `Manager` (`manager.rb:28`). One meaning: the cap on simultaneously running jobs.

| Often assumed | Actual relation | Source |
| --- | --- | --- |
| CPU cores | Unrelated; one MRI process uses one core | Problems-and-Troubleshooting, "Why isn't Sidekiq using all of the available cores?" |
| puma threads | Unrelated, separate process; only the `RAILS_MAX_THREADS` env convention ties both to one number | Scaling; `cli.rb:290` |
| Redis connections | Indirect: data pool equals concurrency, plus a fixed 10-connection internal pool | `capsule.rb:99`–`102`, `config.rb:171`–`178` |
| Shutdown timeout | `timeout: 25` is the post-TERM deadline, not a job timeout | `config.rb:16`, `launcher.rb:57`–`58` |

The last row is most often inverted: Sidekiq has no per-job timeout, so a job stuck in `Net::HTTP` holds its thread
forever and `concurrency: 5` becomes four usable threads until a restart; diagnose with `TTIN` backtraces
(Problems-and-Troubleshooting). Precedence is fixed: `-c` (`cli.rb:353`–`355`) beats `RAILS_MAX_THREADS` (only without
`-c`, `cli.rb:290`), which beats YAML `:concurrency:`. The wiki gives bounds only: 5 is the starting point (Scaling),
the test is "CPU high but not full while all threads are busy", and above 50 is discouraged (Advanced Options) —
experience, quoted as such.

</details>

## 二、线程池：`Manager` 起 N 个 `Processor`

"线程池"是个误导的比喻：没有池、没有任务队列，只有固定大小的工人集合，工人自己去 Redis 领活。
`Manager#initialize` 说完全部（`manager.rb:26`–`37`）：`@count = capsule.concurrency`，小于 1 直接抛
`ArgumentError`（`manager.rb:29`，所以 `-c 0` 是启动失败而不是"暂停"），然后 `@count.times { @workers <<
Processor.new(...) }`。对象构造时就建好，线程在 `Manager#start` 才起（`manager.rb:39`–`41` →
`processor.rb:67`–`69`），线程名带 capsule 名，`TTIN` 的 backtrace 因此能看出属于哪个 capsule。

- **线程绑定 capsule**：`Processor#run` 第一行 `Thread.current[:sidekiq_capsule] = @capsule`（`processor.rb:76`），
  `Capsule#redis_pool` 才能在任意 `Sidekiq.redis { }` 里取到正确的池（`capsule.rb:95`–`97`、`config.rb:167`–`169`）。
- **死一个补一个**：`processor_result` 删掉死掉的 worker，未 `@done` 且 `@count > @workers.size` 就新建并 `start`
  （`manager.rb:69`–`79`）。并发不因崩溃衰减，代价是那个作业可能跑了一半。
- **关停是推回**：`hard_shutdown` 先 `bulk_requeue` 再 `kill`，最多等 3 秒让 `ensure` 跑完（`manager.rb:87`–`119`）。

主循环五行（`processor.rb:73`–`90`）：`process_one until @done`，`process_one` = `fetch` + `process`；取到作业时
若已 `@done`，`j.requeue` 后返回 `nil`（`processor.rb:104`–`112`）。所以 `concurrency` 的成本是四条：线程栈随手
线性增长；数据库连接至少等于它，否则就是 Problems-and-Troubleshooting 里的 `ConnectionTimeoutError`；Redis 连接
等于它加 10；**CPU 不随之增长**。最后一条是本栏目前两篇的共识：MRI 上提高吞吐的单位是进程，不是线程。

<details markdown="1">
<summary>English</summary>

"A thread pool" misleads: no pool, no task queue, just a fixed set of workers that fetch their own work.
`Manager#initialize` says it all (`manager.rb:26`–`37`): `@count = capsule.concurrency`, below 1 raises `ArgumentError`
(`manager.rb:29`, so `-c 0` is a failed boot, not a pause), then `@count.times { @workers << Processor.new(...) }`.
Objects exist immediately; threads start in `Manager#start` (`manager.rb:39`–`41` → `processor.rb:67`–`69`), and the
thread name carries the capsule name so `TTIN` backtraces say which capsule.

- **Threads bind to a capsule**: the first line of `Processor#run` sets `Thread.current[:sidekiq_capsule] = @capsule`
  (`processor.rb:76`), so `Capsule#redis_pool` resolves the right pool inside any `Sidekiq.redis { }`
  (`capsule.rb:95`–`97`, `config.rb:167`–`169`).
- **A dead worker is replaced**: `processor_result` removes it and, unless `@done` and while
  `@count > @workers.size`, starts a new one (`manager.rb:69`–`79`). Concurrency never decays, at the cost of a half-run
  job.
- **Shutdown pushes jobs back**: `hard_shutdown` `bulk_requeue`s, then kills, waiting up to 3 seconds for `ensure`
  blocks (`manager.rb:87`–`119`).

The loop is five lines (`processor.rb:73`–`90`): `process_one until @done`, where `process_one` is `fetch` plus `process`;
a job arriving when `@done` is requeued and `nil` returned (`processor.rb:104`–`112`). So `concurrency` costs four
things: thread stacks grow linearly; database connections must be at least equal to it, else the
`ConnectionTimeoutError` in Problems-and-Troubleshooting; Redis connections equal it plus 10; and **CPU does not grow**.
Hence the conclusion shared with parts 1 and 2: on MRI the unit of throughput is the process, not the thread.

</details>

## 三、Redis 连接池要多大

一个 server 进程有**两个**池：**数据池，每 capsule 一个**，大小 = 该 capsule 并发（`capsule.rb:99`–`102`，注释
"pool 是懒的，别抠"）；**内部分池，全进程一个**，固定 10 条、名 `internal`（`config.rb:171`–`178`），供心跳、
调度轮询、Web UI 等非作业线程。默认值在 `redis_connection.rb`：`size` 兜底 5、`pool_timeout` 兜底 1 秒
（`redis_connection.rb:24`–`25`）、网络 `timeout` 兜底 3 秒，注释解释了为什么不用 redis-client 的 1 秒——"10-15
线程、100ms 时间片时偶发的 `ReadTimeoutError` 太容易踩"（`redis_connection.rb:27`–`33`）。

池不能小于并发，启动时一行拦住（`cli.rb:95`–`97`）：`raise ArgumentError, "Pool size too small for #{name}" if
cap.redis_pool.size < cap.concurrency`。理由是物理的：一次 `retrieve_work` 要在连接上阻塞最多 `TIMEOUT = 2` 秒
（`fetch.rb:13`、`48`），执行期间还会用同一池写 retry 与 `stat:*`（`launcher.rb:118`–`139`）；池小于并发时，其余
线程在 `pool.with` 上排队而不是向 Redis 要活，表现为"并发设了 10，实际只有 2 个作业在跑"。

总量是硬成本：一个 worker ≈ `concurrency + 10`，cap 内各 capsule 相加，每个 web/puma 进程再用 10 条
（`config.rb:167`–`169`）。两 capsule 各 5、2 worker + 2 web = `2 × 20 + 2 × 10 = 60`，按这个数买连接，也是 wiki
Heroku 段建议"把并发降到 3"省连接的原因（Problems-and-Troubleshooting "ERR max number of clients reached"）。
`ConnectionPool::TimeoutError` 就是池耗尽的症状：`connection_pool` 在 `pool_timeout` 内拿不到连接就抛。wiki 只写
了一半——Using Redis 说 pool timeout 默认 1 秒、可以把 `network_timeout` 与 `pool_timeout` 一起调大，并强调
"THIS IS A BANDAID"——但**没有点名异常类**（wiki 未说明 `ConnectionPool::TimeoutError`）。`config.redis=` 在池已
创建后会抛错并打印建池栈（`config.rb:147`–`161`），所以调参必须放在 `configure_server` 里。

<details markdown="1">
<summary>English</summary>

A server process has **two** pools: **a data pool per capsule**, sized to that capsule's concurrency
(`capsule.rb:99`–`102`, commented "the pool is lazy, don't be skimpy"); and **one internal pool per process**, fixed at
10 connections, named `internal` (`config.rb:171`–`178`), for the heartbeat, poller and Web UI. Defaults live in
`redis_connection.rb`: `size` falls back to 5, `pool_timeout` to 1 second (`redis_connection.rb:24`–`25`), network
`timeout` to 3 seconds, commented as "with 10-15 threads and a 100ms quantum, the occasional `ReadTimeoutError` is easy
to hit" (`redis_connection.rb:27`–`33`).

A smaller pool is rejected at boot (`cli.rb:95`–`97`): `raise ArgumentError, "Pool size too small for #{name}" if
cap.redis_pool.size < cap.concurrency`. The reason is physical: one `retrieve_work` blocks on a connection for up to
`TIMEOUT = 2` seconds (`fetch.rb:13`, `48`), and execution borrows from the same pool to write retries and `stat:*`
(`launcher.rb:118`–`139`). With a smaller pool, threads queue on `pool.with` instead of asking Redis for work —
"concurrency is 10 but only 2 jobs run".

Totals are hard cost: one worker is roughly `concurrency + 10`, summed over capsules, plus 10 per web/puma process
(`config.rb:167`–`169`). Two capsules at 5 with two workers and two web processes: `2 × 20 + 2 × 10 = 60`; buy that
many, which is why the wiki's Heroku section suggests dropping concurrency to 3 (Problems-and-Troubleshooting, "ERR max
number of clients reached"). `ConnectionPool::TimeoutError` is the symptom: `connection_pool` raises it when nothing
frees up within `pool_timeout`. The wiki covers half of it — Using Redis says the pool timeout defaults to 1 second and
suggests raising `network_timeout` and `pool_timeout` together, stressing "THIS IS A BANDAID" — but does **not** name the
exception class (the wiki does not say `ConnectionPool::TimeoutError`). `config.redis=` raises once the pool exists and
prints the stack that created it (`config.rb:147`–`161`), so tuning belongs in `configure_server`.

</details>

## 四、fetch：`BasicFetch` 的 `BRPOP` 与两个 poll interval

```ruby
def retrieve_work
  qs = queues_cmd
  if qs.size <= 0            # 队列全被 pause（Pro）时走 sleep
    sleep(TIMEOUT)
    return nil
  end
  queue, job = redis { |conn| conn.blocking_call(TIMEOUT, "brpop", *qs, TIMEOUT) }
  UnitOfWork.new(queue, job, config) if queue
end
```

`TIMEOUT = 2`（`fetch.rb:13`），注释给了理由：每几秒醒一次，好让线程检查进程是否在关停（`fetch.rb:11`–`12`）。
`blocking_call` 的两个 2 是同一件事的两侧：客户端读超时与 Redis 侧阻塞时长；两者相等，所以一次空转正好 2 秒，
不会出现客户端先超时却把阻塞命令留在服务端的空档。队列全 paused 时走 `sleep(TIMEOUT)` 那条（`fetch.rb:43`–`46`，
给 Pro 用，注释引 issue 4825）。

队列顺序每轮重算（`fetch.rb:79`–`87`）：`strict` 返回固定数组，其余 `shuffle` 后 `uniq`。权重不在命令行里，而是
构造时把队列名按权重**重复**进 `@queues`（`capsule.rb:60`–`70`）：`high,3 default,2 low,1` 展开成 6 个元素，shuffle
后 `high` 有 50% 概率排第一——Reliability 页的 "weighted random"，也是"随机顺序"要把所有权重写成 1 的原因
（`capsule.rb:71`–`77`）。空闲成本由此确定：每线程每 2 秒一次 `BRPOP` 往返，阻塞在 Redis 侧，不烧 Ruby 的 CPU。

`acknowledge` 是空方法（`fetch.rb:15`–`18`），`Processor#process` 在 `dispatch` 返回后才 `ack = true`
（`processor.rb:196`），`ensure` 里 `uow.acknowledge if ack`（`processor.rb:220`–`224`）。对 `BasicFetch` 这次调用
什么也不做，所以"ack 之后名额才释放"在 OSS 里没有额外含义：名额释放就是线程回到 `fetch`。

| 配置 | 默认 | 管什么 | 出处 |
| --- | --- | --- | --- |
| `average_scheduled_poll_interval` | 5 秒 | 每进程轮询 schedule/retry 的基准，实际 = 进程数 × 它 | `config.rb:18`、`scheduled.rb:182`–`184` |
| `poll_interval_average` | nil | 钉死平均间隔，不再按进程数放大 | `config.rb:17`、`scheduled.rb:175`–`177` |

`Poller` 每轮算睡眠（`scheduled.rb:129`–`159`）：少于 10 个进程睡在平均值 ±50%，10 个以上取 `0..2×`；启动额外等
`INITIAL_WAIT = 10` 秒，且只在 `poll_interval_average` 未设时等（`scheduled.rb:74`、`218`–`226`）。默认 5 秒、30 个
进程时平均每 150 秒才有一个进程看一眼 `schedule`；注释里的 "30 × 15 = 450 秒" 是把间隔调到 15 后的例子
（`scheduled.rb:162`–`173`）。所以 `perform_in(30.seconds)` 到期只是"可以被搬进队列"，搬运要等轮询；集群越大等
越久——这是设计（避免 N 个进程同时扫大 zset），wiki 未给量化承诺，150 秒是按源码公式的推算。

<details markdown="1">
<summary>English</summary>

```ruby
def retrieve_work
  qs = queues_cmd
  if qs.size <= 0            # every queue paused (Pro): sleep instead
    sleep(TIMEOUT)
    return nil
  end
  queue, job = redis { |conn| conn.blocking_call(TIMEOUT, "brpop", *qs, TIMEOUT) }
  UnitOfWork.new(queue, job, config) if queue
end
```

`TIMEOUT = 2` (`fetch.rb:13`), commented: wake every few seconds so the thread can check for shutdown
(`fetch.rb:11`–`12`). The two 2s are the two sides of one thing — client read timeout and Redis-side block duration —
and they match, so an idle round is exactly 2 seconds with no blocking command left server-side. When every queue is
paused the `sleep(TIMEOUT)` branch runs (`fetch.rb:43`–`46`, for Pro; the comment cites issue 4825).

Queue order is recomputed each round (`fetch.rb:79`–`87`): `strict` returns the fixed array, others `shuffle` then
`uniq`. Weights are not in the command; names are **repeated** into `@queues` by weight at construction
(`capsule.rb:60`–`70`), so `high,3 default,2 low,1` expands to six entries and shuffling puts `high` first half the time —
Reliability's "weighted random", and why random order means writing every weight as 1 (`capsule.rb:71`–`77`). Idle cost:
one `BRPOP` round trip per thread per 2 seconds, blocking inside Redis, burning no Ruby CPU.

`acknowledge` is empty (`fetch.rb:15`–`18`); `Processor#process` sets `ack = true` only after `dispatch` returns
(`processor.rb:196`) and calls `uow.acknowledge if ack` in `ensure` (`processor.rb:220`–`224`). For `BasicFetch` that does
nothing, so "the slot frees after ack" means nothing extra in OSS: the slot frees when the thread returns to `fetch`.

| Setting | Default | Purpose | Source |
| --- | --- | --- | --- |
| `average_scheduled_poll_interval` | 5 seconds | Base interval per process; actual = process count × it | `config.rb:18`, `scheduled.rb:182`–`184` |
| `poll_interval_average` | nil | Pins the average, no scaling by process count | `config.rb:17`, `scheduled.rb:175`–`177` |

The poller computes its sleep each round (`scheduled.rb:129`–`159`): under 10 processes, ±50% of the average; at 10+,
`0..2×`; startup adds `INITIAL_WAIT = 10` seconds, only when `poll_interval_average` is unset (`scheduled.rb:74`,
`218`–`226`). With the default 5 and 30 processes, one check happens every 150 seconds on average; the comment's
"30 × 15 = 450 seconds" assumes the interval was raised to 15 (`scheduled.rb:162`–`173`). So `perform_in(30.seconds)`
reaching `at` only makes the job eligible to be moved — the move waits for a poll, longer on bigger clusters, by design.
The wiki promises nothing quantitative; 150 seconds is arithmetic from source.

</details>

## 五、背压与队列延迟：队列长了意味着什么

**OSS 没有背压**。client 侧 `atomic_push` 无条件 `SADD queues` + `LPUSH queue:<name>`（`client.rb:292`–`304`），
没有 `LLEN` 检查、没有长度上限、没有拒绝路径；server 侧 `BRPOP` 也不看长度。wiki 没有"队列上限"或"背压"页面
（wiki 未说明），只有 Scaling 的容量建议。所以队列太长是**观测问题**，不是 Sidekiq 会替你处理的问题。

| 指标 | 源码 | 语义 | 成本 |
| --- | --- | --- | --- |
| `Stats#enqueued` | `api.rb:75`–`77` → `183`–`206` | 所有队列 `LLEN` 之和（`api.rb:201`），现算 | O(队列数) |
| `Queue#size` | `api.rb:310`–`312` | 单队列 `LLEN` | 1 次 |
| `Queue#latency` | `api.rb:324`–`332` | 现在 − 最老作业的 `enqueued_at` | 1 次 `LINDEX` |

`latency` 取 `lindex(queue, -1)`——**队尾**那条，看着反直觉，其实正是 FIFO 的证据：入队 `LPUSH` 进头部、出队
`BRPOP` 从尾部取，队尾即最老作业（`api.rb:326`）。`calculate_latency` 优先 `enqueued_at`、退化到 `created_at`；
8.0 后两者是整数毫秒，所以除以 `1000.0` 而非乘（`api.rb:25`–`36`）。批量看全部队列用 `queue_summaries`，一条
pipeline 取回所有 `LLEN` + `LINDEX`（`api.rb:109`–`140`）。

看延迟而不看长度，是因为长度会随批量导入冲高再回落，延迟只在真没人消费时单调上升。Scaling 说 Sidekiq 负载多数
是 I/O-bound，"CPU 低也可以有积压"，所以 autoscaling 用队列延迟而非 CPU；Monitoring 的示例是"最老作业等了 30 秒
就报警"。Metrics 页（7.0 的 Metrics tab）只覆盖**执行时间**直方图（`lib/sidekiq/metrics/`），不含队列延迟。

| 现象 | 含义 | 动作 |
| --- | --- | --- |
| `latency` 升，`busy < concurrency` | 线程没在跑活：卡在 fetch、被别的队列占住，或进程已 quiet | `TTIN` 看 backtrace，确认没有卡死的作业 |
| `latency` 升，`busy == concurrency` | 消费到顶 | 加进程优先于加线程；先确认 CPU 未满 |
| 单队列延迟高、其余正常 | 被慢作业堵住 | 拆队列到独立进程，或用下一节的 Capsule |
| 全体延迟高且 DB 慢 | 上游瓶颈 | 降总并发；wiki 原话是"没有 Sidekiq 侧的解法" |

<details markdown="1">
<summary>English</summary>

**OSS has no backpressure.** The client's `atomic_push` unconditionally does `SADD queues` plus `LPUSH queue:<name>`
(`client.rb:292`–`304`) — no `LLEN` check, no cap, no rejection — and `BRPOP` never inspects length. The wiki has no page
on queue caps or backpressure (the wiki does not say), only capacity advice in Scaling. "The queue is too long" is an
**observability** problem, not something Sidekiq handles.

| Metric | Source | Meaning | Cost |
| --- | --- | --- | --- |
| `Stats#enqueued` | `api.rb:75`–`77` → `183`–`206` | Sum of `LLEN` over all queues (`api.rb:201`), on demand | O(queues) |
| `Queue#size` | `api.rb:310`–`312` | `LLEN` of one queue | 1 call |
| `Queue#latency` | `api.rb:324`–`332` | now − the oldest job's `enqueued_at` | 1 `LINDEX` |

`latency` reads `lindex(queue, -1)` — the **tail**, which looks backwards but proves FIFO: `LPUSH` at the head, `BRPOP`
from the tail, so the tail is the oldest job (`api.rb:326`). `calculate_latency` prefers `enqueued_at`, falls back to
`created_at`; since 8.0 both are integer milliseconds, hence dividing by `1000.0` (`api.rb:25`–`36`). For every queue at
once, `queue_summaries` fetches all `LLEN` plus `LINDEX` in one pipeline (`api.rb:109`–`140`).

Latency beats length because length spikes and falls with a bulk import, while latency only climbs when nobody consumes.
Scaling says most Sidekiq load is I/O-bound, so "backlog with low CPU" is normal, making queue latency the autoscaling
metric and CPU a bad one; Monitoring's example alerts when the oldest job has waited 30 seconds. The Metrics page (the
7.0 tab) covers **execution time** histograms only (`lib/sidekiq/metrics/`), no queue latency.

| Symptom | Meaning | Action |
| --- | --- | --- |
| `latency` up, `busy < concurrency` | Threads not running jobs: stuck in fetch, held by another queue, or quiet | `TTIN` backtraces; confirm no hung job |
| `latency` up, `busy == concurrency` | Consumption maxed out | Add processes before threads; check CPU first |
| One queue slow, others fine | A slow job blocks a queue | Split it to its own process, or isolate with a Capsule |
| Everything slow and the DB is slow | Upstream bottleneck | Lower total concurrency; the wiki says Sidekiq cannot fix it |

</details>

## 六、Capsule（7.0）：一个队列集 + 一个并发 + 一个 fetch

版本先说清：Capsule 是 **7.0** 引入的——Advanced Options 写 "Starting in 7.0"，`Changes.md` 的 7.0.0 条目是
"Embedded mode! / Capsules!!"。8.0.9 的变化是 `Sidekiq::Process` 开始暴露 capsule 数据，8.1 又从 Redis 移除
`queues`/`weights`；两个都不是"引入 Capsule"。一个 capsule 就是三样东西，全在构造里（`capsule.rb:34`–`40`）：
`@queues` + `@weights`（队列集）、`@concurrency`（默认取 `config[:concurrency]`）、每 capsule 一个 fetch 实例
（`capsule.rb:45`–`51`，故各有一套 `queues_cmd` 与权重）。`queues=` 重算 `mode`：全 0 → `:strict`，全 1 →
`:random`，其余 `:weighted`（`capsule.rb:60`–`78`）。默认 capsule 是懒创建的 `"default"`
（`config.rb:131`–`144`），`Config#concurrency=`/`#queues=` 全转发给它（`config.rb:89`–`117`），老代码不用改。

```ruby
Sidekiq.configure_server do |config|
  config.capsule("unsafe") do |cap|
    cap.concurrency = 1                     # 串行：同一时刻只有一个作业
    cap.queues = %w[queue_a queue_b]        # strict
    # cap.queues = %w[queue_a,3 queue_b,1]  # weighted
  end
end
```

Ruby 与 YAML 两条路落到同一处：CLI 把 `-c` 写进默认 capsule，再把 YAML 的 `:capsules:` 逐项变成
`config.capsule(name)`（`cli.rb:294`–`305`）；`Launcher` 给**每个 capsule 一个 Manager**（`launcher.rb:28`–`30`），
于是每个 capsule 有独立的 `concurrency` 个 Processor、独立 fetch、独立 Redis 池（`capsule.rb:99`–`102`）、独立
middleware 链（`capsule.rb:83`–`93`）。`total_concurrency` 是它们之和（`config.rb:97`–`99`），也是进程标题
`[busy of total]` 的分母（`launcher.rb:19`）。

两个 capsule 各 5 并发 = 10 个线程、10 条 `BRPOP`、10 条连接、两个 Manager，但**共用一个 GVL 和一个核**。所以
Capsule 买的是隔离不是加速：`concurrency: 1` 保证某类作业不并行（第三方 API 不允许并发，或作业不可重入），代价是
那个线程空闲时也不借给别的队列。wiki 的警告是反方向："不要给每个队列都声明一个 capsule"（Advanced Options）。

<details markdown="1">
<summary>English</summary>

Version first: Capsules arrived in **7.0** — Advanced Options says "Starting in 7.0", and `Changes.md` lists "Embedded
mode! / Capsules!!" under 7.0.0. What changed in 8.0.9 is that `Sidekiq::Process` exposes capsule data, and 8.1 removed
`queues`/`weights` from Redis; neither introduces Capsules. A capsule is three things, all in the constructor
(`capsule.rb:34`–`40`): `@queues` plus `@weights` (the queue set), `@concurrency` (defaulting to `config[:concurrency]`),
and one fetcher per capsule (`capsule.rb:45`–`51`, hence its own `queues_cmd` and weights). `queues=` recomputes `mode`:
all zeros → `:strict`, all ones → `:random`, otherwise `:weighted` (`capsule.rb:60`–`78`). The default capsule is a lazily
created `"default"` (`config.rb:131`–`144`), and `Config#concurrency=`/`#queues=` forward to it (`config.rb:89`–`117`).

```ruby
Sidekiq.configure_server do |config|
  config.capsule("unsafe") do |cap|
    cap.concurrency = 1                     # serial: one job at a time
    cap.queues = %w[queue_a queue_b]        # strict
    # cap.queues = %w[queue_a,3 queue_b,1]  # weighted
  end
end
```

Ruby and YAML land in one place: the CLI writes `-c` into the default capsule, then turns each YAML `:capsules:` entry
into `config.capsule(name)` (`cli.rb:294`–`305`). `Launcher` builds **one Manager per capsule** (`launcher.rb:28`–`30`),
so each gets its own `concurrency` Processors, fetcher, Redis pool (`capsule.rb:99`–`102`) and middleware chains
(`capsule.rb:83`–`93`). `total_concurrency` is the sum (`config.rb:97`–`99`) and the denominator of the `[busy of total]`
title (`launcher.rb:19`).

Two capsules at 5 each mean 10 threads, 10 `BRPOP`s, 10 connections and two Managers — but **one GVL and one core**.
Capsules buy isolation, not speed: `concurrency: 1` guarantees a class of jobs never overlaps (a third-party API forbids
it, or the job is not reentrant), at the cost of never lending that thread to another queue. The wiki warns the other
way: "Do not declare a capsule for each queue" (Advanced Options).

</details>

## 七、Pro / Ent 对照：换掉 fetch、加进程、限流

| 能力 | 改哪一层 | 对并发的影响 | 代价 | 出处 |
| --- | --- | --- | --- | --- |
| Pro `super_fetch` | fetch 与 ack | 线程数不变，作业留在 Redis 直到 ack | 不能阻塞只能轮询，`M × N` 次/秒 | Reliability "Using super_fetch" |
| Pro reliable scheduler | 调度搬运 | 与并发无关，缩短 `at` 到入队的抖动 | Lua 原子搬迁，Redis Cluster 不安全 | Reliability "Reliable scheduler" |
| Ent multi-process | 进程层 | 总并发 = 子进程数 × 每进程 `concurrency` | 内存翻倍，需 `SIDEKIQ_MAXMEM_MB` | Ent Multi-Process |
| Ent rate limiting | 作业内部 | **不减少**被取走的作业数，只让多余线程等锁 | `wait_timeout` 后报 `OverLimit` 并重试 | Ent Rate Limiting "Concurrent" |

`super_fetch` 的关键差异是 `UnitOfWork#acknowledge` 从空方法变成真确认。OSS 的 `BRPOP` 取走即删（`fetch.rb:48`），
崩溃就丢；`LMOVE` 把作业留在 Redis，ack 后再删，崩溃后靠孤儿回收补上（Reliability "Using super_fetch"）。同一页
给了它的并发代价：阻塞原语承载不了保留语义，只能轮询，"M 个队列 × N 个进程 = 每秒 M×N 次 Redis 调用"，且对网络
延迟更敏感，队列多、并发高时可能出现空闲线程等不到作业。即它把丢作业的窗口换成 Redis 的 QPS 与延迟敏感度，线程
数仍是 `concurrency`，一个不多。

Ent multi-process（`sidekiqswarm`）才是 MRI 上真正"加并发"的手段：父进程 fork N 个子进程，每个走一遍完整的
`CLI#run`，于是各有自己的 `concurrency` 个线程和自己的 GVL。`SIDEKIQ_COUNT` 默认等于核数，`SIDEKIQ_COUNT=4` +
`-c 5` = 20 个作业真并行在 4 个核上（Ent Multi-Process）。wiki 的反直觉建议是"如果用 `-c`，不要设到 10 以上"。

Ent rate limiting 与背压的关系最易误解。concurrent limiter 明写："它**不限制**被执行的作业数量。有 20 个线程就会
取走 20 个作业，limiter 只让其中 5 个进入 `within_limit`，其余最多等 `wait_timeout` 秒后报错重试"（Ent Rate
Limiting "Concurrent"）。结果是线程被占着、队列延迟照样涨，只是对第三方的压力被限住：**限流不是背压**。

一个空白：多 capsule 与 `super_fetch` 组合时孤儿回收如何分配，wiki 未说明，8.1.8 的 OSS 源码也没有对应实现
（Pro 不在本机，无法核对）。能确认的只有接缝存在：`Capsule#fetcher` 认 `config[:fetch_class]`
（`capsule.rb:45`–`47`），所以每个 capsule 理论上可以各换一个 fetch 实现。

<details markdown="1">
<summary>English</summary>

| Capability | Layer changed | Effect on concurrency | Cost | Source |
| --- | --- | --- | --- | --- |
| Pro `super_fetch` | fetch plus ack | Thread count unchanged; jobs stay in Redis until ack | Cannot block, so it polls: `M × N` calls/second | Reliability, "Using super_fetch" |
| Pro reliable scheduler | Scheduled-job moving | Unrelated; shortens `at` to enqueue jitter | Atomic Lua move, unsafe on Redis Cluster | Reliability, "Reliable scheduler" |
| Ent multi-process | Process layer | Total = children × per-process `concurrency` | Doubles memory; needs `SIDEKIQ_MAXMEM_MB` | Ent Multi-Process |
| Ent rate limiting | Inside the job | Does **not** reduce jobs taken, only makes extra threads wait | `OverLimit` plus retry after `wait_timeout` | Ent Rate Limiting, "Concurrent" |

The key `super_fetch` difference is that `UnitOfWork#acknowledge` becomes a real confirmation instead of a no-op. OSS's
`BRPOP` deletes on fetch (`fetch.rb:48`), so a crash loses the job; `LMOVE` keeps it until ack, and orphan recovery fills
the gap after a crash (Reliability, "Using super_fetch"). The same page states the cost: the blocking primitive cannot
carry retention, so it must poll — "M queues × N processes = M×N Redis calls per second" — and it is more sensitive to
Redis latency, so with many queues and high concurrency idle threads can be starved. It trades the lost-job window for
Redis QPS; the thread count is still `concurrency`.

Ent multi-process (`sidekiqswarm`) is the real way to add concurrency on MRI: the parent forks N children, each runs a
full `CLI#run`, so each has its own `concurrency` threads and its own GVL. `SIDEKIQ_COUNT` defaults to the core count, so
`SIDEKIQ_COUNT=4` with `-c 5` means 20 jobs genuinely parallel on four cores (Ent Multi-Process). The wiki's
counterintuitive advice: "If you use `-c`, do not set it higher than 10".

Ent rate limiting is the most misunderstood relative of backpressure. Its concurrent limiter says it "does **not** limit
the number of jobs that will be executed. If you have 20 threads, 20 jobs will be taken; only 5 of those 20 will execute
the code inside `within_limit`, and the other 15 wait up to `wait_timeout` before erroring and retrying" (Ent Rate
Limiting, "Concurrent"). Threads stay occupied and queue latency still rises; only pressure on the third party is capped.
**Throttling is not backpressure.**

One gap: how orphan recovery is distributed when multiple capsules combine with `super_fetch` is not documented on the
wiki, and the 8.1.8 OSS tree has no implementation (Pro is not on this machine). The seam exists: `Capsule#fetcher`
honours `config[:fetch_class]` (`capsule.rb:45`–`47`), so in principle each capsule can swap in its own fetcher.

</details>

## 参考

- [Scaling](https://github.com/sidekiq/sidekiq/wiki/Scaling)、[Advanced Options](https://github.com/sidekiq/sidekiq/wiki/Advanced-Options)、[Using Redis](https://github.com/sidekiq/sidekiq/wiki/Using-Redis)、[Problems and Troubleshooting](https://github.com/sidekiq/sidekiq/wiki/Problems-and-Troubleshooting)、[Metrics](https://github.com/sidekiq/sidekiq/wiki/Metrics)、[Monitoring](https://github.com/sidekiq/sidekiq/wiki/Monitoring)、[Reliability](https://github.com/sidekiq/sidekiq/wiki/Reliability)、[Ent Multi-Process](https://github.com/sidekiq/sidekiq/wiki/Ent-Multi-Process)、[Ent Rate Limiting](https://github.com/sidekiq/sidekiq/wiki/Ent-Rate-Limiting)，访问日期 2026-12-08（wiki commit `28cef14`）
- 源码：`sidekiq` `v8.1.8`，commit `1b9e2c30c`（`gem unpack sidekiq-8.1.8`），行号以 `lib/sidekiq/` 下该版本为准

<details markdown="1">
<summary>English</summary>

- [Scaling](https://github.com/sidekiq/sidekiq/wiki/Scaling), [Advanced Options](https://github.com/sidekiq/sidekiq/wiki/Advanced-Options), [Using Redis](https://github.com/sidekiq/sidekiq/wiki/Using-Redis), [Problems and Troubleshooting](https://github.com/sidekiq/sidekiq/wiki/Problems-and-Troubleshooting), [Metrics](https://github.com/sidekiq/sidekiq/wiki/Metrics), [Monitoring](https://github.com/sidekiq/sidekiq/wiki/Monitoring), [Reliability](https://github.com/sidekiq/sidekiq/wiki/Reliability), [Ent Multi-Process](https://github.com/sidekiq/sidekiq/wiki/Ent-Multi-Process), [Ent Rate Limiting](https://github.com/sidekiq/sidekiq/wiki/Ent-Rate-Limiting), accessed 2026-12-08 (wiki commit `28cef14`).
- Source: `sidekiq` `v8.1.8`, commit `1b9e2c30c`, unpacked with `gem unpack sidekiq-8.1.8`; line numbers refer to that version under `lib/sidekiq/`.

</details>

<!-- source-index:begin -->

## 源码索引

对照版本：[`sidekiq/sidekiq@v8.1.8`](https://github.com/sidekiq/sidekiq/tree/v8.1.8)（Sidekiq 8.1.8）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `lib/sidekiq/config.rb` | L15、L16、L17、L18、L89、L97、L131、L147、L167、L171 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/config.rb#L15) |
| `lib/sidekiq/manager.rb` | L26、L28、L29、L39、L69、L87 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/manager.rb#L26) |
| `lib/sidekiq/processor.rb` | L67、L73、L76、L86、L104、L196、L220 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/processor.rb#L67) |
| `lib/sidekiq/capsule.rb` | L34、L45、L60、L71、L83、L95、L99 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/capsule.rb#L34) |
| `lib/sidekiq/redis_connection.rb` | L24、L25、L27 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/redis_connection.rb#L24) |
| `lib/sidekiq/cli.rb` | L95、L290、L294、L353 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/cli.rb#L95) |
| `lib/sidekiq/fetch.rb` | L11、L13、L15、L43、L48、L79 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/fetch.rb#L11) |
| `lib/sidekiq/scheduled.rb` | L74、L129、L162、L175、L182 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/scheduled.rb#L74) |
| `lib/sidekiq/client.rb` | L292 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/client.rb#L292) |
| `lib/sidekiq/api.rb` | L25、L75、L109、L201、L310、L324、L326 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/api.rb#L25) |
| `lib/sidekiq/launcher.rb` | L19、L28、L57、L118 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/launcher.rb#L19) |

<!-- source-index:end -->
