---
title: "Sidekiq 的定时、中间件与 ActiveJob：`perform_in` 之后发生了什么"
date: 2026-12-09 01:00:00 +0800
categories: [sidekiq, scheduling]
tags: [sidekiq, activejob, middleware, scheduling, rails]
description: >-
  `perform_in` 只是把 `at` 写进 payload 再 `zadd` 到 schedule，真正搬运靠约 5 秒一次的调度轮询。
  加上 client/server 两条中间件链、ActiveJob 包装后的 payload、`IterableJob`，
  以及 Enterprise 的 periodic/unique 与它们的边界。钉 8.1.8。
---

> 本栏目第 6 篇 · 素材：[Scheduled Jobs](https://github.com/sidekiq/sidekiq/wiki/Scheduled-Jobs)、[Middleware](https://github.com/sidekiq/sidekiq/wiki/Middleware)、[Active Job](https://github.com/sidekiq/sidekiq/wiki/Active-Job)、[Job Format](https://github.com/sidekiq/sidekiq/wiki/Job-Format)、[Iteration](https://github.com/sidekiq/sidekiq/wiki/Iteration)、[Bulk Queueing](https://github.com/sidekiq/sidekiq/wiki/Bulk-Queueing)、[Ent Periodic Jobs](https://github.com/sidekiq/sidekiq/wiki/Ent-Periodic-Jobs)、[Ent Unique Jobs](https://github.com/sidekiq/sidekiq/wiki/Ent-Unique-Jobs)，访问日期 2026-12-08（wiki commit `28cef14`）。
> 专栏导航：[Sidekiq 从入门到精通](/learning/sidekiq/)。

`perform_in(3.hours)` 看起来像"3 小时后执行"，但它没有注册定时器，也没有线程盯着这个作业：它把绝对时间写进 payload 的 `at`、把整条 JSON `ZADD` 进 Redis 的 `schedule`、返回 `jid`，然后就结束了。之后的 3 小时里没有任何人记得它，直到某个进程的调度线程醒过来，发现 score 已过期，把它搬回队列。

这条链路上有三处容易讲错：`at` 到底以什么单位存、轮询的"5 秒"是单进程还是集群、作业被搬运时会不会再走一遍 client 中间件。本文按 8.1.8 的代码逐段核对，再把中间件、ActiveJob 包装、`IterableJob` 和 Enterprise 的 periodic/unique 接到同一条时间线上。行号以本机 `gem unpack sidekiq-8.1.8` 为准；wiki 没写清的地方直接标"wiki 未说明"。

## TL;DR

- `perform_in` / `perform_at` 是同一个方法（`lib/sidekiq/job.rb:251-254`）：`at` 取 `interval.to_f`，小于 `1_000_000_000` 当相对秒数，否则当绝对时间戳；只在 `ts > now` 时写入，过去时间直接当普通入队（`lib/sidekiq/job.rb:258-264`）。
- 带 `at` 的 payload 走 `ZADD schedule`，score 是 `at.to_s`，写之前把 `at` 和 `enqueued_at` 从 JSON 删掉（`lib/sidekiq/client.rb:284-291`）——队列里的 payload 永远没有 `at`，时间只活在 zset score 里。
- 轮询默认 `average_scheduled_poll_interval: 5`（`lib/sidekiq/config.rb:18`），但真实间隔是 `进程数 × 5` 秒再随机化（`lib/sidekiq/scheduled.rb:175-191`）；"5 秒"是集群平均，不是单进程节拍，wiki 原话是 "not meant to be second-precise"。
- client 中间件在 `Client#push` 里（`lib/sidekiq/client.rb:101-107`），server 中间件在 `Processor#process` 里包住 `execute_job`（`lib/sidekiq/processor.rb:191-194`）；作业从 schedule 被搬运时会再走一次 `Client#push`，所以 client 中间件对定时作业执行两次。
- ActiveJob 把作业包成 `class` = wrapper、`wrapped` = 真实类、`args` = `[job.serialize]`（wiki Job Format；适配器 `lib/active_job/queue_adapters/sidekiq_adapter.rb:63-78`）；wiki 给的开销是比原生 API 多约 30%，同一张表算是 19.0s vs 25.6s。
- Ent periodic 最快一分钟一次、不回填、只有 leader 入队；unique 只防重复入队，`unique_for` 是 TTL 不是互斥锁，两者都不提供 exactly-once。

<details markdown="1">
<summary>English</summary>

- `perform_in` and `perform_at` are the same method (`lib/sidekiq/job.rb:251-254`): `at` uses `interval.to_f`, treats values below `1_000_000_000` as relative seconds and everything else as absolute, and is only written when `ts > now`; past times are pushed as ordinary jobs (`lib/sidekiq/job.rb:258-264`).
- A payload with `at` goes through `ZADD schedule` with `at.to_s` as the score, after deleting both `at` and `enqueued_at` from the JSON (`lib/sidekiq/client.rb:284-291`). The queued payload never contains `at`; the time lives only in the sorted-set score.
- Polling defaults to `average_scheduled_poll_interval: 5` (`lib/sidekiq/config.rb:18`), but the actual sleep is `process_count * 5` seconds plus randomization (`lib/sidekiq/scheduled.rb:175-191`). Five seconds is a cluster average, not a per-process beat; the wiki says the scheduler is "not meant to be second-precise".
- Client middleware runs inside `Client#push` (`lib/sidekiq/client.rb:101-107`); server middleware wraps `execute_job` inside `Processor#process` (`lib/sidekiq/processor.rb:191-194`). Promoting a scheduled job calls `Client#push` again, so client middleware runs twice.
- ActiveJob wraps a job as `class` = wrapper, `wrapped` = the real class, `args` = `[job.serialize]` (wiki Job Format; adapter `lib/active_job/queue_adapters/sidekiq_adapter.rb:63-78`). The wiki quotes about 30% overhead; the same table shows 19.0s versus 25.6s.
- Ent periodic jobs run at most once a minute, never backfill, and are enqueued only by the leader. Unique jobs only prevent duplicate enqueues: `unique_for` is a TTL, not a mutex. Neither gives exactly-once.

</details>

## 一、`perform_in` 的路径：`at` 只活到 `zadd` 那一刻

两个入口共用一份实现，`at` 把相对秒数与绝对时间归一成浮点秒数；三个结论直接来自这十几行。**没有时区参与**：`Time`、`ActiveSupport::Duration`、整数都被 `.to_f` 压成 epoch 秒，wiki 的 Timezones 一节讲的就是这件事（issue #1689）。`1_000_000_000` 是"相对/绝对"分界，约等于 2001-09-09；比它小的绝对时间会被当成"从现在起 N 秒"，比它大的相对秒数（约 31 年）会被当成绝对时间。**过去时间不写 `at`**：`ts > now` 为假时这个键根本不进 `@opts`，`perform_async` 走普通 `LPUSH`，这就是 wiki 说的 "Jobs which are scheduled in the past are enqueued for immediate execution"。

```ruby
# MyJob.perform_in(3.hours, "mike", 1)
# lib/sidekiq/job.rb:251-264
def perform_in(interval, *args)
  at(interval).perform_async(*args)
end
alias_method :perform_at, :perform_in

def at(interval)
  int = interval.to_f
  now = Time.now.to_f
  ts = ((int < 1_000_000_000) ? now + int : int)
  # Optimization to enqueue something now that is scheduled to go out now or in the past
  @opts["at"] = ts if ts > now
  self
end
```

带 `at` 的 payload 随后进入 `Client#push`，由 `atomic_push` 分出 `ZADD` 分支。**`at` 不写进 JSON**：它只作为 zset score 存在，所以队列里的 payload 和普通作业一样没有 `at`；wiki Job Format 的 Scheduled Jobs 一节展示 `"at": 1234567890.123`，那是入队前的形态。**`enqueued_at` 被删掉**则因为 ActiveJob 序列化时会带它，而此刻作业还没入队，真正的值由 else 分支在搬运时写入（`lib/sidekiq/client.rb:296-301`）。

```ruby
# lib/sidekiq/client.rb:284-291
def atomic_push(conn, payloads)
  if payloads.first.key?("at")
    conn.zadd("schedule", payloads.flat_map { |hash|
      at = hash["at"].to_s
      # ActiveJob sets enqueued_at but the job has not been enqueued yet
      hash = hash.except("enqueued_at", "at")
      [at, Sidekiq.dump_json(hash)]
    })
  end
end
```

搬运在调度线程里（`lib/sidekiq/scheduled.rb:29-41`）：Lua 原子地 `ZRANGE ... BYSCORE` 加 `ZREM` 取出一条（`lib/sidekiq/scheduled.rb:13-19`、`lib/sidekiq/scheduled.rb:52-60`），然后 `@client.push(Sidekiq.load_json(job))`。这里调的是完整 `Client#push` 而非 `raw_push`，于是 **client 中间件再跑一遍**；第一次入队时 `class` 是 Class 对象，搬运时已 JSON 化成 String，中间件必须两种都认（wiki Middleware 明确写了这一点）。按 8.1.8 代码，若中间件第二次返回 `false`/`nil`，作业已经 `ZREM` 掉了，`push` 返回 nil，这条作业就消失——wiki 没写这个后果，是从 `lib/sidekiq/scheduled.rb:52-60` 与 `lib/sidekiq/client.rb:101-107` 推出来的。

8.0 的单位变化要分清对象：`created_at`、`enqueued_at`、`failed_at`、`retried_at` 改成整数毫秒（wiki Job Format, Changes；`lib/sidekiq/job_util.rb:61-67`），但 **`at` 仍是秒**，因为它是 zset score，比较对象是 `Time.now.to_f`（`lib/sidekiq/scheduled.rb:36`），retry 的 `ZADD` 也用 `Time.now.to_f + delay + jitter`（`lib/sidekiq/job_retry.rb:202-206`）。把 `at` 写成毫秒，作业会排到几万年以后。

<details markdown="1">
<summary>English</summary>

Both entry points share one implementation, and `at` normalizes relative seconds and absolute times into float epoch seconds (code identical to the Ruby block above). Three conclusions follow. No time zone is involved: `Time`, `ActiveSupport::Duration` and integers all collapse to epoch seconds through `.to_f`, which is the wiki's Timezones note (issue #1689). `1_000_000_000` is the relative/absolute boundary, roughly 2001-09-09, so an absolute time below it is read as "N seconds from now" and a relative interval above it (about 31 years) as absolute. A past time writes no `at` at all: when `ts > now` is false the key never enters `@opts`, `perform_async` does a plain `LPUSH`, and that is the wiki's "Jobs which are scheduled in the past are enqueued for immediate execution".

`atomic_push` (`lib/sidekiq/client.rb:284-291`) shows two details. `at` is not written into the JSON: it exists only as the zset score, so a queued payload looks like an ordinary job with no `at` key; the wiki's `"at": 1234567890.123` is the pre-enqueue form. And `enqueued_at` is removed because ActiveJob sets it during serialization even though the job is not enqueued yet; the real value is written by the `else` branch at promotion (`lib/sidekiq/client.rb:296-301`).

Promotion happens in the scheduler thread (`lib/sidekiq/scheduled.rb:29-41`): a Lua script atomically does `ZRANGE ... BYSCORE` plus `ZREM` for one entry (`lib/sidekiq/scheduled.rb:13-19`, `lib/sidekiq/scheduled.rb:52-60`), then calls `@client.push(Sidekiq.load_json(job))`. That is the full `Client#push`, so client middleware runs a second time; `class` is a String by then, so middleware must accept both forms. According to the 8.1.8 code, if middleware returns `false`/`nil` on the second call the job has already been `ZREM`ed and is gone. The wiki does not document that; it follows from those two files. Keep the 8.0 unit change straight: `created_at`, `enqueued_at`, `failed_at` and `retried_at` moved to integer milliseconds (wiki Job Format, Changes; `lib/sidekiq/job_util.rb:61-67`), but `at` stays in seconds because it is a zset score compared against `Time.now.to_f` (`lib/sidekiq/scheduled.rb:36`), and retry's `ZADD` also uses `Time.now.to_f + delay + jitter` (`lib/sidekiq/job_retry.rb:202-206`). Milliseconds in `at` schedule the job tens of thousands of years out.

</details>

## 二、调度轮询：5 秒是集群平均，不是单进程节拍

调度线程启动时先睡一轮，再进入"扫一遍、随机睡、再扫"的循环（`lib/sidekiq/scheduled.rb:96-107`）。首轮是 10 秒加 0–5 秒随机，那 10 秒只在 `poll_interval_average` 未设置时加，目的是等心跳把进程数写进 Redis（`lib/sidekiq/scheduled.rb:218-227`）。之后每次睡多久由 `进程数 × 基数` 决定，再用随机数打散；下表的"集群平均间隔"始终是 5 秒，因为每个进程在 `N*M` 秒窗口里随机睡一次（注释见 `lib/sidekiq/scheduled.rb:129-174`）。

```ruby
# lib/sidekiq/scheduled.rb:175-191
def scaled_poll_interval(process_count)
  process_count * @config[:average_scheduled_poll_interval]
end

# lib/sidekiq/scheduled.rb:129-150
interval = poll_interval_average(count)
if count < 10
  interval * @rnd.rand + interval.to_f / 2   # 0.5x .. 1.5x
else
  interval * @rnd.rand * 2                   # 0 .. 2x
end
```

| 进程数 N | 单进程平均 sleep | 单进程实际区间 | 集群平均间隔 |
| --- | --- | --- | --- |
| 1 | 5s | 2.5s–7.5s | 5s |
| 5 | 25s | 12.5s–37.5s | 5s |
| 30 | 150s | 0s–300s | 5s |

进程少于 10 个时额外加 50%，否则两个进程都随机到 8 秒就会错过 5 秒的平均值。这也解释了**不要在多进程集群里设 `poll_interval_average`**：它是"每个进程"的间隔，30 个进程各设 15 秒等于每秒查两次 Redis；`average_scheduled_poll_interval` 才是参与 `N × 间隔` 缩放的基数，wiki 给的调法就是改后者（Scheduled Jobs, Checking for New Jobs）。

为什么不做成秒级精确，注释给了两个理由：轮询成本与 thundering herd。一次轮询要对 `retry` 和 `schedule` 两个 zset 各跑一条 Lua（`SETS = %w[retry schedule]`，`lib/sidekiq/scheduled.rb:8`），每取出一条就 `Client#push` 一次，积压 10 万个到期作业就是 10 万次往返，不是一次批量；随机化则避免所有进程在同一秒醒来。wiki 因此把话说死："Sidekiq's scheduler is **not** meant to be second-precise"，默认约 5 秒（5.1 之前 15 秒），同样适用于 retry 队列。

工程推论：`perform_in(60)` 落在 60 秒之后的第一个轮询点，单进程最坏约 67.5 秒；`perform_in(1.second)` 与 `perform_async` 没区别，因为 `at` 早已过期。需要秒级准时的场景（对账窗口、整点抢购）不能靠 scheduler，只能外部 cron 加 `perform_async` 或自己起线程——wiki 在 Ent Periodic Jobs 的 Limitations 里也是这么建议的。

<details markdown="1">
<summary>English</summary>

The scheduler sleeps once at boot, then loops "scan, sleep randomly, scan" (`lib/sidekiq/scheduled.rb:96-107`). The first sleep is 10 seconds plus 0–5 random seconds; the 10 seconds only apply when `poll_interval_average` is unset, so the heartbeat has time to register the process count (`lib/sidekiq/scheduled.rb:218-227`). After that, each sleep is `process_count * base`, randomized. The code is identical to the Ruby block above.

| Processes N | Mean sleep per process | Actual range | Cluster mean gap |
| --- | --- | --- | --- |
| 1 | 5s | 2.5s–7.5s | 5s |
| 5 | 25s | 12.5s–37.5s | 5s |
| 30 | 150s | 0s–300s | 5s |

Below 10 processes the interval gets a 50% boost, otherwise two processes could both pick 8 seconds and miss a 5 second average. This is also why you should not set `poll_interval_average` on a multi-process cluster: it is a per-process interval, so 30 processes at 15 seconds hit Redis twice a second. `average_scheduled_poll_interval` is the base that participates in the `N × interval` scaling, and that is what the wiki tells you to tune (Scheduled Jobs, Checking for New Jobs).

The comments give two reasons against second-level precision: polling cost and the thundering herd. One poll runs a Lua script against both `retry` and `schedule` (`SETS = %w[retry schedule]`, `lib/sidekiq/scheduled.rb:8`), and every popped job costs one `Client#push`, so a 100,000-job backlog means 100,000 round trips rather than a batch. Randomization keeps every process from waking in the same second. Hence the wiki: "Sidekiq's scheduler is **not** meant to be second-precise", roughly every 5 seconds by default (15 before 5.1), and the same applies to retries.

The practical consequence: `perform_in(60)` lands on the first poll after 60 seconds, up to about 67.5 seconds on a single process, and `perform_in(1.second)` is indistinguishable from `perform_async` because `at` is already past. Second-level accuracy needs an external cron plus `perform_async`, or a dedicated thread, as the wiki also suggests in Ent Periodic Jobs, Limitations.

</details>

## 三、中间件：两条链，一个 `Chain` 类

Sidekiq 的中间件照抄 Rack 的形状，但分成两条互不相交的链：**client 链**在序列化之后、写 Redis 之前运行，可以改 payload 也可以阻止入队；**server 链**包住 `perform`，可以设上下文、抓异常、计时。wiki 的一句话是 client "runs before the pushing of the job to Redis"，server "runs 'around' job processing"。

client 链的签名是 `call(job_class_or_string, job, queue, redis_pool)`，必须 `yield` 并返回块的值；返回 `false`/`nil` 就不会 `raw_push`，`perform_async` 得到 nil。server 链的签名是 `call(job_instance, job_payload, queue)`，在 `Processor#process` 里包住 `execute_job`（`lib/sidekiq/processor.rb:191-196`）。这里有个不对称：client 不 `yield` 是"作业不入队"，server 不 `yield` 或吞掉异常是"作业算成功"——`dispatch` 正常返回后 `ack = true`（`lib/sidekiq/processor.rb:196`），basic fetch 的 `acknowledge` 又是空方法，作业就此消失。所以 server 中间件里 `rescue => e; log(e); end` 等于把失败改成成功，重试不会发生。

```ruby
# client: lib/sidekiq/client.rb:101-107
def push(item)
  normed = normalize_item(item)
  payload = middleware.invoke(item["class"], normed, normed["queue"], @redis_pool) { normed }
  if payload
    verify_json(payload)
    raw_push([payload])
    payload["jid"]
  end
end

# server: lib/sidekiq/processor.rb:191-196
dispatch(job_hash, queue, jobstr) do |instance|
  config.server_middleware.invoke(instance, job_hash, queue) do
    execute_job(instance, job_hash["args"])
  end
end
ack = true
```

两条链共用一个 `Sidekiq::Middleware::Chain`。`add` 会先 `remove` 同名类再追加（`lib/sidekiq/middleware/chain.rb:139-143`），所以重复初始化不会叠加；`prepend`、`insert_before`、`insert_after`、`remove` 用来处理顺序冲突。`invoke` 每条 entry 实例化后递归 `traverse`（`lib/sidekiq/middleware/chain.rb:180-206`），`make_new` 每作业调用一次，所以中间件实例不能跨作业存状态；要共享计数器就放到类变量或外部对象。`include Sidekiq::ServerMiddleware`（client 侧是 `Sidekiq::ClientMiddleware`，目前同一个模块）提供 `config`、`logger`、`redis`、`redis_pool`（`lib/sidekiq/middleware/modules.rb:4-21`），Sidekiq 7 起必须 include 其中之一。

| 用途 | 放哪条链 | 注意 |
| --- | --- | --- |
| 租户/语言上下文 | client 写入、server 读出 | 定时作业搬运时没有请求上下文，第二次调用不能依赖 `Current` |
| 指标与耗时 | server | 要区分抛异常与正常返回，否则耗时偏短 |
| 统一日志 | server | 不要吞异常；日志设备异常会改变重试行为 |
| 过滤/丢弃作业 | client | 返回 nil 即不入队；对定时作业等于在搬运时丢弃 |
| `ActiveSupport::CurrentAttributes` | client + server | 6.3 起用 `Sidekiq::CurrentAttributes.persist`，两条链各装一个中间件 |

注册位置有个常见错误：server 进程里的作业也会入队新作业，所以 client 链要在 `configure_client` 和 `configure_server` 里各注册一次，wiki 的 "Client middleware registered in both places" 讲的就是这个。顺序方面 `bundle exec sidekiq -v` 会打印两条链，冲突时用 `insert_before`/`insert_after` 而不是靠加载顺序。最后，Capsule（8.0）会为每个 capsule 复制一份全局链（`lib/sidekiq/capsule.rb:80-91`），全局注册对每个 capsule 都生效；能否给单个 capsule 单独加，wiki 未说明。

<details markdown="1">
<summary>English</summary>

Sidekiq copies Rack's shape but splits it into two disjoint chains. The client chain runs after serialization and before Redis, and may rewrite the payload or stop the push. The server chain wraps `perform`, for context, exception capture and timing. The wiki's one-liner: client "runs before the pushing of the job to Redis", server "runs 'around' job processing". The code for both hooks is identical to the Ruby block above.

The client signature is `call(job_class_or_string, job, queue, redis_pool)`; it must `yield` and return the block's value, and returning `false`/`nil` skips `raw_push`. The server signature is `call(job_instance, job_payload, queue)`. The asymmetry matters: a client middleware that does not `yield` means "do not enqueue", while a server middleware that does not `yield`, or swallows an exception, means "the job succeeded". Once `dispatch` returns, `ack = true` (`lib/sidekiq/processor.rb:196`), and basic fetch's `acknowledge` is a no-op, so the job is gone. A `rescue => e; log(e); end` in server middleware converts failure into success and no retry happens.

Both chains share `Sidekiq::Middleware::Chain`. `add` removes any entry with the same class first (`lib/sidekiq/middleware/chain.rb:139-143`), so re-running initializers does not stack middleware; `prepend`, `insert_before`, `insert_after` and `remove` settle ordering conflicts. `invoke` instantiates every entry and recurses through `traverse` (`lib/sidekiq/middleware/chain.rb:180-206`), and `make_new` runs once per job, so instances cannot hold state across jobs. `include Sidekiq::ServerMiddleware` (client side uses `Sidekiq::ClientMiddleware`; today the same module) provides `config`, `logger`, `redis` and `redis_pool` (`lib/sidekiq/middleware/modules.rb:4-21`); since Sidekiq 7 you must include one of them. The table above lists typical uses and traps; remember that jobs running inside the server also enqueue jobs, so the client chain must be registered in both `configure_client` and `configure_server` (wiki, "Client middleware registered in both places").

A common registration mistake: jobs running inside the server also enqueue new jobs, so register the client chain in both `configure_client` and `configure_server`; the wiki's "Client middleware registered in both places" covers this. For ordering, `bundle exec sidekiq -v` prints both chains, and `insert_before`/`insert_after` beat relying on load order. Capsules (8.0) copy the global chain per capsule (`lib/sidekiq/capsule.rb:80-91`), so global registration reaches every capsule; whether a single capsule can add its own middleware is not documented on the wiki.

</details>

## 四、ActiveJob：包装后的 payload 与 30% 开销

把 `config.active_job.queue_adapter` 设成 `:sidekiq` 后，`ExampleJob.perform_later(args)` 不会直接调 `ExampleJob#perform`。适配器造一个 `Sidekiq::ActiveJob::Wrapper` 作业，把 `job.serialize` 塞进参数（`lib/active_job/queue_adapters/sidekiq_adapter.rb:63-78`）：

```ruby
# lib/active_job/queue_adapters/sidekiq_adapter.rb:63-78
def enqueue(job)
  options = {wrapped: job.class, queue: job.queue_name}
  options[:profile] = job.profile if job.respond_to?(:profile) && !job.profile.nil?

  wrapper = Sidekiq::ActiveJob::Wrapper.set(options)
  job.provider_job_id = wrapper.perform_async(job.serialize)
end
```

所以侧 job 的 `perform` 是在 `ActiveJob::Base.execute` 里被调用的，异常、反序列化、`retry_on` 都归 ActiveJob 管；Sidekiq 只看到 wrapper。wiki Job Format 给的完整 payload（原文 `jid` 行有一句 `// Note different JID` 注释，这里移到正文说明）：

```json
{
  "class": "ActiveJob::QueueAdapters::SidekiqAdapter::JobWrapper",
  "wrapped": "SomeWorker",
  "queue": "default",
  "args": [{
    "job_class": "SomeWorker",
    "job_id": "b4a577edbccf1d805744efa9",
    "provider_job_id": null,
    "queue_name": "default",
    "priority": null,
    "arguments": ["some", ["argument", "value"]],
    "executions": 0,
    "locale": "en",
    "attempt_number": 1
  }],
  "retry": true,
  "wait": "0.1",
  "jid": "d774900367dc8b2962b2479c",
  "created_at": 1234567890123,
  "locale": "en",
  "enqueued_at": 1234567890123,
  "error_message": null,
  "error_class": null,
  "failed_at": null,
  "retry_count": 0,
  "retried_at": null
}
```

逐层读：外层 `class` 是 wrapper，`wrapped` 是真实作业类；`normalize_item` 优先用 `wrapped` 的 `sidekiq_options` 合并默认值（`lib/sidekiq/job_util.rb:46-49`），所以 `class MyJob < ActiveJob::Base` 里的 `sidekiq_options retry: 3` 能生效，`verify_json` 报错时也用 `wrapped` 做作业名（`lib/sidekiq/job_util.rb:22`）。`args` 只有一个元素，就是 `job.serialize`，ActiveJob 只序列化它认识的键（`lib/active_job/queue_adapters/sidekiq_adapter.rb:64-65` 的注释）。内层 `job_id` 是 ActiveJob 的 ID，外层 `jid` 是 Sidekiq 的；`provider_job_id` 入队时是 null，执行时由 `Wrapper#perform` 用当前 `jid` 补上，所以 `perform_later` 返回对象上的 `provider_job_id` 就是 Sidekiq 的 `jid`。外层 `wait`、`locale`、`error_*`、`retry_count` 是 Sidekiq payload 的普通字段，来自入队选项或当时快照；8.1.8 适配器自己只写 `wrapped`、`queue`、`profile` 和（定时时的）`at`，不要把这份 JSON 当成固定输出。

类名有个版本漂移：wiki 写 `ActiveJob::QueueAdapters::SidekiqAdapter::JobWrapper`，而 8.1.8 里真正的类是 `Sidekiq::ActiveJob::Wrapper`，`JobWrapper` 只是常量别名（`lib/active_job/queue_adapters/sidekiq_adapter.rb:118`），用于让旧 payload 还能被 `Object.const_get` 解析。新作业在 Redis 里会写成 `"class": "Sidekiq::ActiveJob::Wrapper"`，升级后读旧队列靠别名兼容；这一点 wiki 未说明。开销方面，wiki 的 Performance 一节引 mperham 的 Rails 8.0 benchmark：ActiveJob 比原生 `Sidekiq::Job` 多约 30%，同一张表是 50 万个空作业 19.0s vs 25.6s（约 35%），Solid Queue 是 293s。绝对差值约每作业 13 微秒，贵在 `job.serialize`、wrapper 常量解析、`ActiveJob::Base.execute` 的反序列化与回调；每秒几千个短作业的 fan-out 会实打实占 CPU，几万/秒以下则无关紧要。

该绕过 ActiveJob 的场合：作业量极大、参数简单、不需要 GlobalID、不需要 `retry_on`/`discard_on`、也不打算换 adapter。该保留的场合：ActionMailer 的 `deliver_later`、要传 ActiveRecord 对象、团队统一用 AJ 异常 API、未来可能换 Solid Queue。另外适配器声明 `enqueue_after_transaction_commit?` 为 true（`lib/active_job/queue_adapters/sidekiq_adapter.rb:58-61`），事务里 `perform_later` 会等到提交后才入队；原生 `Sidekiq::Job` 没有这个行为，迁移时容易把"事务回滚但作业已入队"的 bug 带过来。反序列化失败也不一样：记录被删后 `perform(user)` 抛 `ActiveJob::DeserializationError`，要用 `rescue_from` 接，而不是 `find_by` 返回 nil。

<details markdown="1">
<summary>English</summary>

With `config.active_job.queue_adapter = :sidekiq`, `ExampleJob.perform_later(args)` does not call `ExampleJob#perform` directly. The adapter builds a `Sidekiq::ActiveJob::Wrapper` job and puts `job.serialize` into its arguments (`lib/active_job/queue_adapters/sidekiq_adapter.rb:63-78`; code identical to the Ruby block above). The real `perform` runs inside `ActiveJob::Base.execute`, so exceptions, deserialization and `retry_on` belong to ActiveJob; Sidekiq only sees the wrapper.

The wiki's Job Format page gives the full payload shown above (the original has a `// Note different JID` comment on the `jid` line). Layer by layer: the outer `class` is the wrapper, `wrapped` is the real job class. `normalize_item` merges `wrapped`'s `sidekiq_options` over the defaults first (`lib/sidekiq/job_util.rb:46-49`), which is why `sidekiq_options retry: 3` inside an Active Job works, and `verify_json` also uses `wrapped` for the job name (`lib/sidekiq/job_util.rb:22`). `args` has exactly one element, `job.serialize`; ActiveJob only serializes keys it recognises (comment at `lib/active_job/queue_adapters/sidekiq_adapter.rb:64-65`). The inner `job_id` is ActiveJob's id, the outer `jid` is Sidekiq's; `provider_job_id` is null at enqueue time and filled by `Wrapper#perform` with the current `jid`. The outer `wait`, `locale`, `error_*` and `retry_count` are ordinary Sidekiq payload keys captured at enqueue time; the 8.1.8 adapter itself writes only `wrapped`, `queue`, `profile` and, for scheduled jobs, `at`. Treat the JSON as a wiki snapshot, not fixed output.

The class name drifted: the wiki shows `ActiveJob::QueueAdapters::SidekiqAdapter::JobWrapper`, but in 8.1.8 the real class is `Sidekiq::ActiveJob::Wrapper`, with `JobWrapper` kept as a constant alias (`lib/active_job/queue_adapters/sidekiq_adapter.rb:118`) so old payloads still resolve through `Object.const_get`. New jobs are written as `"class": "Sidekiq::ActiveJob::Wrapper"`; the alias keeps pre-upgrade queues readable. The wiki does not mention this.

On cost, the wiki's Performance section cites mperham's Rails 8.0 benchmark: Active Job adds about 30% over the native `Sidekiq::Job` API. The same table shows 500,000 no-op jobs at 19.0s versus 25.6s (about 35%), with Solid Queue at 293s. The delta is roughly 13 microseconds per job, spent in `job.serialize`, wrapper constant lookup, and ActiveJob's deserialization and callbacks. Bypass ActiveJob when volume is high, arguments are simple, and you need neither GlobalID nor `retry_on`/`discard_on` semantics nor adapter portability. Keep it for `deliver_later`, ActiveRecord arguments, a team-standard exception API, or a possible move to Solid Queue.

The adapter also declares `enqueue_after_transaction_commit?` as true (`lib/active_job/queue_adapters/sidekiq_adapter.rb:58-61`), so `perform_later` inside a transaction waits for commit; native `Sidekiq::Job` has no such behaviour, an easy bug to carry over ("transaction rolled back but the job was enqueued"). Deserialization differs too: after the record is deleted, `perform(user)` raises `ActiveJob::DeserializationError`, which needs `rescue_from` rather than a `find_by` nil check.

</details>

## 五、批量与迭代：`push_bulk` 省往返，`IterableJob` 省重跑

`push_bulk` 和 `perform_bulk` 解决网络往返，不是调度精度。`push_bulk` 接一个 Hash，`args` 是数组的数组，其余键复制给每个作业，每个作业仍单独走 client 中间件、单独拿 `jid`（`lib/sidekiq/client.rb:139-195`）。返回 jid 数组，被中间件拦掉的对应 nil，所以长度可能小于输入——wiki 的说法是 "The number of jobs pushed can be less than the number given"。`perform_bulk` 是 6.3 加的薄包装（`lib/sidekiq/job.rb:332-334`）。

```ruby
# inside a loader job: 1000 jobs in one round trip
rows = SomeModel.limit(1000).offset(idx * 1000).pluck(:id)
Sidekiq::Client.push_bulk("class" => SomeJob, "args" => rows.map { |id| [id] })
SomeJob.perform_bulk([[1], [2], [3]], batch_size: 500)
```

批量参数在 8.1.8 里比 wiki 更细：默认 `batch_size` 1000，但**带 `at` 时降到 100**，注释说 "adding to sorted sets is more costly"（`lib/sidekiq/client.rb:159`）；还有 `spread_interval`，把作业随机摊到一段时间上，且最小按 5 秒算，因为再小也快不过调度轮询（`lib/sidekiq/client.rb:152-157`）。`spread_interval` 在 Bulk Queueing 页没有出现，wiki 未说明。

`IterableJob` 解决另一类问题：作业太大，进程重启或部署时不想从第 0 条重来。7.3 起 `include Sidekiq::IterableJob`（`lib/sidekiq/iterable_job.rb:36-39`）会同时引入 `Sidekiq::Job` 与迭代子系统，要求实现 `build_enumerator(*args, cursor:)`（返回 Enumerator，逐项 yield `(item, updated_cursor)`）与 `each_iteration(item, *args)`：

```ruby
class PostCreator
  include Sidekiq::IterableJob

  def build_enumerator(start_at, count, **kwargs)
    array_enumerator((start_at...(start_at + count)).to_a, **kwargs)
  end

  def each_iteration(pid, *_args)
    Post.create!(id: pid, title: "Post #{pid}")
  end
end
```

游标存在 Redis 的 `it-<jid>` 里，字段是 `ex`（执行次数）、`c`（JSON 化的游标）、`rt`（累计运行秒数）（wiki Iteration, How It Works）。写回时机是**每 5 秒或抛异常时**（`lib/sidekiq/job/iterable.rb:193`、`lib/sidekiq/job/iterable.rb:215-217`），所以崩溃最多回退 5 秒进度，重复处理若干条，`each_iteration` 仍然要幂等。状态在 `on_complete` 后删除，作业死掉则 30 天后过期（`STATE_TTL`，`lib/sidekiq/job/iterable.rb:196`）。

每轮迭代后检查 `interrupted?`，为真就 flush 游标并 `raise Sidekiq::Job::Interrupted`（`lib/sidekiq/job/iterable.rb:254-259`），重试子系统忽略这个异常，作业重新入队并从下一个游标继续，所以部署时的 TERM 不会把 100 万行回填打回起点。`max_iteration_runtime` 是 8.x 配置，默认 nil（`lib/sidekiq/config.rb:22`），语义是**整个作业的运行时长上限**，不是单轮：`should_interrupt?` 比较 `mono_now - @_start_time`（`lib/sidekiq/job/iterable.rb:276-279`）。超过后不立刻砍断，而是在当前迭代结束时中断并重新入队。它和 `-t 25` 是两件事：后者是关闭时给线程的宽限，单轮超过 25 秒只会打一条 warn 日志（`lib/sidekiq/job/iterable.rb:244-252`），但进程可能被 systemd/k8s `kill -9`，游标回退到上一个保存点。

适用：全表回填、CSV/API 分页、任何"跑 10 分钟以上但可拆成 N 条"的作业。不适用：总时长小于 30 秒（每 5 秒一次 Redis 写、每轮一次 `interrupted?` 都是净开销）、必须严格顺序且不能重复的作业、无法定义游标的作业（比如一次外部 API 调用）。

<details markdown="1">
<summary>English</summary>

`push_bulk` and `perform_bulk` attack network round trips, not scheduling accuracy. `push_bulk` takes a Hash whose `args` is an array of arrays, duplicates every other key per job, and still runs client middleware and allocates a `jid` per job (`lib/sidekiq/client.rb:139-195`). It returns an array of jids, with nil where middleware stopped a job, so the length can be shorter than the input; the wiki says "The number of jobs pushed can be less than the number given". `perform_bulk` is the 6.3 thin wrapper (`lib/sidekiq/job.rb:332-334`); the code is identical to the Ruby block above.

In 8.1.8 the batching is finer than the wiki: the default `batch_size` is 1000 but drops to 100 when `at` is present because "adding to sorted sets is more costly" (`lib/sidekiq/client.rb:159`). There is also `spread_interval`, which scatters jobs over a window and is clamped to at least 5 seconds because nothing beats the poll interval (`lib/sidekiq/client.rb:152-157`). `spread_interval` does not appear on the Bulk Queueing page; the wiki does not document it.

`IterableJob` solves a different problem: a job too large to restart from row zero on deploy or crash. Since 7.3, `include Sidekiq::IterableJob` (`lib/sidekiq/iterable_job.rb:36-39`) pulls in both `Sidekiq::Job` and the iteration subsystem, and requires `build_enumerator(*args, cursor:)` returning an Enumerator that yields `(item, updated_cursor)`, plus `each_iteration(item, *args)`. The example is identical to the Ruby block above.

The cursor lives in Redis under `it-<jid>` with fields `ex` (executions), `c` (JSON cursor) and `rt` (cumulative runtime seconds) (wiki Iteration, How It Works). It is flushed every 5 seconds or on an exception (`lib/sidekiq/job/iterable.rb:193`, `lib/sidekiq/job/iterable.rb:215-217`), so a crash rewinds at most 5 seconds and reprocesses a few items; `each_iteration` must still be idempotent. State is deleted after `on_complete` and expires after 30 days if the job dies (`STATE_TTL`, `lib/sidekiq/job/iterable.rb:196`).

After every iteration Sidekiq checks `interrupted?`; when true it flushes the cursor and raises `Sidekiq::Job::Interrupted` (`lib/sidekiq/job/iterable.rb:254-259`). The retry subsystem ignores that exception, and the job is re-enqueued to resume from the next cursor, so a TERM during deploy does not restart a million-row backfill. `max_iteration_runtime` is an 8.x option, nil by default (`lib/sidekiq/config.rb:22`), and caps the whole job runtime, not one iteration: `should_interrupt?` compares `mono_now - @_start_time` (`lib/sidekiq/job/iterable.rb:276-279`). It does not cut the current item; the job stops after that iteration and is re-enqueued. It is unrelated to `-t 25`: the latter is the shutdown grace period, and an iteration longer than 25 seconds only logs a warning (`lib/sidekiq/job/iterable.rb:244-252`), while the supervisor may still `kill -9` the process and rewind the cursor. Use it for full-table backfills and paginated work, not for jobs under 30 seconds, strictly ordered work, or jobs with no definable cursor.

</details>

## 六、Pro/Ent：periodic 与 unique 的边界

**Ent periodic jobs** 是 cron，注册写在 server initializer 里，第一个参数是 cron 表达式，第二个是类名字符串，第三个是选项：

```ruby
Sidekiq.configure_server do |config|
  config.periodic do |mgr|
    mgr.register("0 * * * *", "SomeHourlyWorkerClass")
    mgr.register("* * * * *", "SomeWorkerClass", retry: 2, queue: "foo")
    mgr.register("0 4 * * *", "TokyoWorker", tz: ActiveSupport::TimeZone.new("Tokyo"))
  end
end
```

约束逐条来自 Ent Periodic Jobs：**集群级、单点入队**——只有一个 leader 进程创建作业，1 个或 100 个进程都不重复，配置全局，不能每台机器不同；leader 进入 quiet 仍继续入队，只有 shutdown 才停。**最快一分钟**——crontab 最小粒度是分钟，要 15 秒一次只能自己写线程，或用 meta-job 在 0/15/30/45 秒各排一个。**不回填**——停机期间错过的时间点不补，作者建议把作业写成"处理最近 N 小时"而不是"只处理上一小时"。**选项覆盖类内设置**——`job_options` 覆盖 `sidekiq_options`；参数必须静态，boot 时求值，所以 `'args' => ["zero"]` 可以，运行期算出来的不行。**类名传字符串**——Rails 6 起 initializer 不允许加载应用类，2.0.1 之后必须 `"SomeWorkerClass"`。**时区**——默认跟随 Ruby 进程 TZ，2.2.1 起可以 per-job `tz:` 或 `mgr.tz=`，但 `tz` 不写进 payload，时区一多很难推理。另外 8.0.1 起 Web UI 的 Cron 页可手动 enqueue、pause、unpause；7.1.0 起 cron 作业可以是 ActiveJob；注册错误可用 `Sidekiq::Periodic::ConfigTester#verify` 在集成测试里抓出来。

**Ent unique jobs** 是入队去重，不是分布式锁。启用要显式调 `Sidekiq::Enterprise.unique!`（测试环境通常跳过），每个作业声明 `unique_for`：

```ruby
class MyJob
  include Sidekiq::Job
  sidekiq_options unique_for: 10.minutes

  def perform(...)
  end
end
```

语义按 Ent Unique Jobs：唯一键是 `(class, args, queue)`，同样参数推到不同队列算两个作业；7.0.3 起可用 `sidekiq_unique_context(job)` 改写上下文，但对 ActiveJob 无效。`unique_for` 是 TTL，必须有，否则进程崩溃后锁永不过期；10 分钟的锁意味着作业重试超过 10 分钟第二份就能入队，所以 "Design your jobs so that uniqueness is considered best effort, not a 100% guarantee"。**定时作业的锁包含延迟**：`perform_in(1.hour)` 加 `unique_for: 10.minutes` 会锁 70 分钟，直到成功执行或 70 分钟过去。**重试期间仍持锁**：pending retry 时同参数推不进来；手动从 retry 队列删除作业不会解锁；自动死亡的作业会解锁，Web UI 手动 kill 的不会。`unique_until` 默认 `:success`（成功才解锁，抛异常进 retry 也继续锁），可选 `:start`（开始执行前解锁，代价是"执行完到解锁"之间的竞态，wiki 建议除非确认受影响否则别用）。绕过用 `MyWorker.set(unique_for: false).perform_async(...)`，`set` 能覆盖任意作业选项。**可靠性**：唯一性检查是 push 之前的一次额外 Redis 调用，不受 `reliable_push` 保护，Redis 网络错误会直接把异常抛给 web 进程。

两者的边界要分开说。periodic 不保证 exactly-once：它保证"同一时刻只有一个进程在创建作业"，不保证"每个时间点恰好一个作业"；leader 切换或进程被 kill 的瞬间，wiki 未说明其行为，也没有 backfill 兜底。unique 只作用于 `push` 这一步：它挡不住同一作业被执行两次（at-least-once、TERM 推回、锁过期后的重试都会重复执行），所以它不是幂等实现，只是"减少重复入队"的优化；真正的幂等仍要落在数据库唯一约束、状态机或 `INSERT ... ON CONFLICT` 上。一个反直觉的组合：unique + periodic 不能保证"每分钟只有一个作业在跑"，只能保证"这一分钟的 enqueue 不会因上一次没跑完而叠加"；如果作业执行超过一分钟，下一分钟的 enqueue 会被上一分钟的锁挡掉，这次调度静默丢失，且 wiki 未说明会补。

<details markdown="1">
<summary>English</summary>

**Ent periodic jobs** are cron. Registration sits in a server initializer: a cron expression, a class name string, then options; the code is identical to the Ruby block above. The constraints come from Ent Periodic Jobs. Cluster-wide, single enqueuer: only the leader creates jobs, so 1 or 100 processes produce no duplicates; configuration is global, and a quiet leader keeps enqueuing until shutdown. One minute minimum: crontab granularity is a minute, so every 15 seconds needs your own thread or a meta-job at 0/15/30/45. No backfill: missed slots are not replayed; process the last N hours rather than only the last hour. Options override the class: `job_options` beat `sidekiq_options`, and arguments are static and evaluated at boot. Pass the class name as a String, because since Rails 6 initializers may not load application classes. Time zones follow the Ruby process TZ by default; since 2.2.1 a per-job `tz:` or a global `mgr.tz=` is available, and `tz` is not written into the payload. Since 8.0.1 the Web UI Cron tab can manually enqueue, pause and unpause; since 7.1.0 cron jobs may be Active Jobs; registration mistakes can be caught with `Sidekiq::Periodic::ConfigTester#verify`.

**Ent unique jobs** deduplicate enqueues; they are not a distributed lock. Enable the subsystem with `Sidekiq::Enterprise.unique!` (usually skipped in test), then declare a window per job; the code is identical to the Ruby block above. The key is `(class, args, queue)`, so the same args on another queue are a different job; since 7.0.3 `sidekiq_unique_context(job)` can rewrite it, but not for Active Jobs. `unique_for` is a mandatory TTL, so a crashed process cannot hold a lock forever; a 10 minute lock means a job retrying longer than 10 minutes allows a second copy, hence "Design your jobs so that uniqueness is considered best effort, not a 100% guarantee". A scheduled job's lock includes the delay: `perform_in(1.hour)` plus `unique_for: 10.minutes` locks for 70 minutes. Retries keep the lock: removing a job from the retry queue by hand does not release it; jobs that die automatically release it, jobs killed by hand in the Web UI do not. `unique_until` defaults to `:success`; `:start` unlocks just before execution and reintroduces the finish-to-unlock race. Bypass with `MyWorker.set(unique_for: false).perform_async(...)`. The uniqueness check is an extra Redis call before push, not covered by `reliable_push`, so a network error surfaces in the web process.

Keep the boundaries separate. Periodic does not guarantee exactly-once: it guarantees one process creates jobs at a time, not exactly one job per slot; leader handover and kills are not documented, and there is no backfill. Unique only covers `push`: it cannot stop the same job from running twice (at-least-once, TERM push-back and retries after lock expiry all duplicate execution), so it is not idempotency, only fewer duplicate enqueues. Real idempotency still belongs in unique indexes, state machines or `INSERT ... ON CONFLICT`. One counter-intuitive combination: unique plus periodic does not guarantee "only one job runs per minute", only that this minute's enqueue does not stack on the previous one. If a run takes longer than a minute, the next enqueue is blocked by the previous lock, that tick is silently lost, and the wiki does not say it is replayed.

</details>

## 参考

- [Scheduled Jobs](https://github.com/sidekiq/sidekiq/wiki/Scheduled-Jobs)、[Middleware](https://github.com/sidekiq/sidekiq/wiki/Middleware)、[Active Job](https://github.com/sidekiq/sidekiq/wiki/Active-Job)、[Job Format](https://github.com/sidekiq/sidekiq/wiki/Job-Format)、[Iteration](https://github.com/sidekiq/sidekiq/wiki/Iteration)、[Bulk Queueing](https://github.com/sidekiq/sidekiq/wiki/Bulk-Queueing)、[Ent Periodic Jobs](https://github.com/sidekiq/sidekiq/wiki/Ent-Periodic-Jobs)、[Ent Unique Jobs](https://github.com/sidekiq/sidekiq/wiki/Ent-Unique-Jobs)，访问日期 2026-12-08，wiki commit `28cef14`。
- [mperham 的 Rails 8.0 benchmark gist](https://gist.github.com/mperham/42307b8b135cd546ed68550e9af8a631)，Active Job 与原生 API、Solid Queue 的 50 万空作业对比。
- 源码：`sidekiq 8.1.8`，`gem unpack sidekiq-8.1.8` 到 `/tmp/sidekiq-8.1.8/`；正文行号以该目录为准，文末索引给 permalink。

<details markdown="1">
<summary>English</summary>

- [Scheduled Jobs](https://github.com/sidekiq/sidekiq/wiki/Scheduled-Jobs), [Middleware](https://github.com/sidekiq/sidekiq/wiki/Middleware), [Active Job](https://github.com/sidekiq/sidekiq/wiki/Active-Job), [Job Format](https://github.com/sidekiq/sidekiq/wiki/Job-Format), [Iteration](https://github.com/sidekiq/sidekiq/wiki/Iteration), [Bulk Queueing](https://github.com/sidekiq/sidekiq/wiki/Bulk-Queueing), [Ent Periodic Jobs](https://github.com/sidekiq/sidekiq/wiki/Ent-Periodic-Jobs), [Ent Unique Jobs](https://github.com/sidekiq/sidekiq/wiki/Ent-Unique-Jobs), accessed 2026-12-08, wiki commit `28cef14`.
- [mperham's Rails 8.0 benchmark gist](https://gist.github.com/mperham/42307b8b135cd546ed68550e9af8a631), comparing Active Job, the native API and Solid Queue on 500,000 no-op jobs. Source: `sidekiq 8.1.8`, unpacked with `gem unpack sidekiq-8.1.8` to `/tmp/sidekiq-8.1.8/`; line numbers refer to that directory and the index at the end gives permalinks.

</details>

<!-- source-index:begin -->

## 源码索引

对照版本：[`sidekiq/sidekiq@v8.1.8`](https://github.com/sidekiq/sidekiq/tree/v8.1.8)（Sidekiq 8.1.8）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `lib/sidekiq/job.rb` | L251-L254、L258-L264、L332-L334 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/job.rb#L251-L254) |
| `lib/sidekiq/client.rb` | L101-L107、L139-L195、L152-L157、L159、L284-L291、L296-L301 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/client.rb#L101-L107) |
| `lib/sidekiq/config.rb` | L18、L22 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/config.rb#L18) |
| `lib/sidekiq/scheduled.rb` | L8、L13-L19、L29-L41、L36、L52-L60、L96-L107、L129-L174、L175-L191、L218-L227 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/scheduled.rb#L8) |
| `lib/sidekiq/processor.rb` | L191-L194、L191-L196、L196 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/processor.rb#L191-L194) |
| `lib/active_job/queue_adapters/sidekiq_adapter.rb` | L58-L61、L63-L78、L64-L65、L118 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/active_job/queue_adapters/sidekiq_adapter.rb#L58-L61) |
| `lib/sidekiq/job_util.rb` | L22、L46-L49、L61-L67 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/job_util.rb#L22) |
| `lib/sidekiq/job_retry.rb` | L202-L206 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/job_retry.rb#L202-L206) |
| `lib/sidekiq/middleware/chain.rb` | L139-L143、L180-L206 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/middleware/chain.rb#L139-L143) |
| `lib/sidekiq/middleware/modules.rb` | L4-L21 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/middleware/modules.rb#L4-L21) |
| `lib/sidekiq/capsule.rb` | L80-L91 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/capsule.rb#L80-L91) |
| `lib/sidekiq/iterable_job.rb` | L36-L39 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/iterable_job.rb#L36-L39) |
| `lib/sidekiq/job/iterable.rb` | L193、L196、L215-L217、L244-L252、L254-L259、L276-L279 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/job/iterable.rb#L193) |

<!-- source-index:end -->
