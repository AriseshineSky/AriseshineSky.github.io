---
title: "Sidekiq 的 at-least-once：retry、dead set 与幂等怎么做"
date: 2026-12-08 22:00:00 +0800
categories: [sidekiq, reliability]
tags: [sidekiq, reliability, retry, idempotency, redis]
description: >-
  Sidekiq 只承诺 at-least-once：从 BRPOP 到 ack 之间窗口里进程消失，作业就会再来一次。
  本文把窗口、TERM 的三种结局、25 次指数退避与 dead set 的上限算清楚，再给出幂等的四条工程手段；
  Pro 的 reliable fetch 为什么把窗口缩小。钉 8.1.8。
---

> 本栏目第 3 篇 · 素材：[Error Handling](https://github.com/sidekiq/sidekiq/wiki/Error-Handling)、[Reliability](https://github.com/sidekiq/sidekiq/wiki/Reliability) 等官方 wiki，访问日期 2026-12-08（wiki commit `28cef14`）。
> 专栏导航：[Sidekiq 从入门到精通](/learning/sidekiq/)。
> 源码：`sidekiq` 标签 `v8.1.8`，commit `1b9e2c30c`，正文里的 `file:line` 均以此版本为准。

「Sidekiq 是 at-least-once」几乎出现在所有介绍文章的第三段，但这条保证是分片的：作业抛异常，一定会重试；进程被 TERM 超时强杀，作业被推回队列；进程被 `kill -9` 或 OOM 杀掉，作业直接消失。前两条给你重复，第三条给你丢失。

这篇按源码把链路走一遍：窗口有多长、TERM 的三种结局落在哪个方法、`(retry_count ** 4) + 15 + rand(10) * (retry_count + 1)` 每一项在算什么、25 次之后 dead set 的 10,000 条与 180 天怎么同时生效。默认值只有两个来源：wiki 页面（带访问日期）或 `lib/sidekiq/*.rb:行号`；wiki 没写清楚的，文中写「wiki 未说明」。

## TL;DR

- **窗口在 BRPOP 那一刻打开**：取活是 `conn.blocking_call(TIMEOUT, "brpop", *qs, TIMEOUT)`（`lib/sidekiq/fetch.rb:48-49`），而 basic fetch 的 `acknowledge` 是空方法（`lib/sidekiq/fetch.rb:16-18`）。作业离开 Redis 到执行完，没有任何 Redis 状态记录它。
- **崩溃与 `kill -9` 会丢作业**：segfault、VM 崩溃、因 CPU 或内存限额被杀，执行中的作业丢失（Error Handling 的 Process Crashes 一节）。
- **TERM 给 25 秒**（`lib/sidekiq/config.rb:16`）：超时后 Manager 先把作业 RPUSH 回原队列，再 raise `Sidekiq::Shutdown` 打死线程（`lib/sidekiq/manager.rb:87-111`），被强杀的作业不 ack（`lib/sidekiq/processor.rb:197-200`）。推回在 kill 之前，同一 jid 可能并发执行。
- **默认 25 次重试，退避是四次方**：`DEFAULT_MAX_RETRY_ATTEMPTS = 25`（`lib/sidekiq/job_retry.rb:73`），`delay = (count**4) + 15`（`lib/sidekiq/job_retry.rb:238-239`）再加抖动（`lib/sidekiq/job_retry.rb:202-203`）；wiki 表格合计 20 天 10 小时 17 分 0 秒。
- **`retry: false` 是消失，`retry: 0` 是直进 dead**；全局 `max_retries: 0` 只改默认值，显式 `retry: 5` 不受影响。
- **dead set 是硬上限**：10,000 条或 180 天（`lib/sidekiq/config.rb:35-36`），超出时按 score 从旧到新截断（`lib/sidekiq/job_retry.rb:288-294`），没到期的也会被挤掉。

<details markdown="1">
<summary>English</summary>

- **The window opens at BRPOP**: fetch is `conn.blocking_call(TIMEOUT, "brpop", *qs, TIMEOUT)` (`lib/sidekiq/fetch.rb:48-49`), and basic fetch's `acknowledge` is a no-op (`lib/sidekiq/fetch.rb:16-18`). Nothing in Redis records the job between popping and finishing.
- **Crashes and `kill -9` lose jobs**: segfaults, VM crashes, and CPU or memory-limit kills drop whatever is in flight (Error Handling, Process Crashes).
- **TERM grants 25 seconds** (`lib/sidekiq/config.rb:16`). Past that the Manager RPUSHes in-flight jobs back and only then raises `Sidekiq::Shutdown` into the thread (`lib/sidekiq/manager.rb:87-111`); the killed job is not acknowledged (`lib/sidekiq/processor.rb:197-200`). The push precedes the kill, so one jid can run twice at once.
- **25 retries by default, quartic backoff**: `DEFAULT_MAX_RETRY_ATTEMPTS = 25` (`lib/sidekiq/job_retry.rb:73`), `delay = (count**4) + 15` (`lib/sidekiq/job_retry.rb:238-239`) plus jitter (`lib/sidekiq/job_retry.rb:202-203`); the wiki table totals 20d 10h 17m 0s.
- **`retry: false` discards, `retry: 0` goes straight to dead**; a global `max_retries: 0` only changes the default, an explicit `retry: 5` still retries five times.
- **The dead set is a hard cap**: 10,000 entries or 180 days (`lib/sidekiq/config.rb:35-36`), trimmed oldest-first by score on overflow (`lib/sidekiq/job_retry.rb:288-294`).

</details>

## 一、at-least-once 从哪里来：BRPOP 之后、ack 之前

```ruby
queue, job = redis { |conn| conn.blocking_call(TIMEOUT, "brpop", *qs, TIMEOUT) }
UnitOfWork.new(queue, job, config) if queue
```

`lib/sidekiq/fetch.rb:48-49`（`TIMEOUT = 2`，`lib/sidekiq/fetch.rb:13`）。BRPOP 是「弹出并返回」：命令返回的同一瞬间，这条 JSON 已经不在 `queue:default` 里了。Processor 执行完调 ack，而 ack 是：

```ruby
def acknowledge
  # nothing to do
end
```

`lib/sidekiq/fetch.rb:16-18`。所以对 basic fetch，「ack」不是一次 Redis 写操作，是空方法；Processor 里那句 `uow.acknowledge if ack`（`lib/sidekiq/processor.rb:220-223`）什么都不做，只是把「该不该确认」留给 Pro 的 fetch 策略去实现。

窗口就是这两点之间。窗口里进程消失，作业不会自己回到 Redis，也没有任何东西记得它。Error Handling 的 Process Crashes 写成两种情况：进程 segfault 或 Ruby VM 崩溃，执行中的作业丢失；进程因 CPU 或内存限额被 kill，同样丢失——因为取活用与 Resque 完全相同的 Redis 逻辑（[Error Handling](https://github.com/sidekiq/sidekiq/wiki/Error-Handling)，2026-12-08）。

于是有两个「至少一次」：

- 作业**抛异常**：JobRetry 捕获，写进 retry 集合，会再来一次（第三节）。
- 进程**没跑完收尾**：`kill -9`、OOM、VM 崩溃，basic fetch 下作业直接消失，这一次是 at-most-once。

Best Practices 第 2 条说得准确：「Sidekiq will execute your job **at least** once, not **exactly** once... Redis can go down between the point where your job finished but before Sidekiq has acknowledged it in Redis.」后半句讲的是另一种重复：作业跑完了、Redis 没记上，于是重跑。而 basic fetch 的「记上」根本不存在，所以 at-least-once 只覆盖「作业抛错」和「进程还能执行 shutdown」两条路径。Processor 的注释也承认缺口：意外异常不 ack，注释写的是「so it can be rescued when using Sidekiq Pro」（`lib/sidekiq/processor.rb:213-218`）。

<details markdown="1">
<summary>English</summary>

Fetch is two lines (`lib/sidekiq/fetch.rb:48-49`, `TIMEOUT = 2` at `lib/sidekiq/fetch.rb:13`). BRPOP pops and returns atomically: the JSON leaves `queue:default` the instant it returns. The Processor calls ack afterwards, and basic fetch's ack is empty (`lib/sidekiq/fetch.rb:16-18`), so `uow.acknowledge if ack` (`lib/sidekiq/processor.rb:220-223`) does nothing for it — the check only exists for Pro's fetch strategies.

The window is "BRPOP returned" to "the job finished", and inside it nothing in Redis remembers the job. Error Handling's Process Crashes section lists both cases: segfault or VM crash loses in-flight jobs, and a kill for CPU or memory limits loses them too, because fetching uses the same Redis logic as Resque ([Error Handling](https://github.com/sidekiq/sidekiq/wiki/Error-Handling), accessed 2026-12-08).

So there are two "at least once" cases: the job **raises** (JobRetry catches it and writes a retry, so it runs again), and the process **never finishes cleanup** (`kill -9`, OOM, VM crash — the job vanishes, making that instance at-most-once). Best Practices phrases it precisely: "at least once, not exactly once... Redis can go down between the point where your job finished but before Sidekiq has acknowledged it in Redis." The second half is the opposite duplication. With basic fetch there is no acknowledgement to lose, so the guarantee covers "the job raised" and "the process reached shutdown", not a VM-level death. The Processor comment admits the gap: unexpected exceptions are not acknowledged "so it can be rescued when using Sidekiq Pro" (`lib/sidekiq/processor.rb:213-218`).

</details>

## 二、TERM 的三种结局

TSTP 只是 quiet：停止取新作业，手上的继续跑，进程不退出，要退出还得再发 TERM（[Signals](https://github.com/sidekiq/sidekiq/wiki/Signals)，2026-12-08）。部署时先 TSTP 再 TERM，就是把「停止取活」和「给活留时间」分开。

TERM 有 `-t` 的时限，默认 25 秒（`lib/sidekiq/config.rb:16`）。Launcher 用它算 deadline（`lib/sidekiq/launcher.rb:57-58`），Manager 在 deadline 前等线程结束，等不到就 `hard_shutdown`（`lib/sidekiq/manager.rb:51-65`）。

**1. 25 秒内做完。** 正常返回，`ack = true`，basic fetch 下 ack 是空操作，作业结束，Processed 加一。

**2. 超过 25 秒。** `hard_shutdown` 先收集 `p.job`，按队列分组 RPUSH 回原队列（`lib/sidekiq/manager.rb:87-107`、`lib/sidekiq/fetch.rb:52-65`），然后向线程 `raise ::Sidekiq::Shutdown`（`lib/sidekiq/processor.rb:51-61`）；Processor 的 `rescue Sidekiq::Shutdown` 分支明确不 ack（`lib/sidekiq/processor.rb:197-200`）。

**3. 根本走不到 shutdown。** `kill -9`、OOM、VM 崩溃：没有 RPUSH，作业消失。

第 2 种里 Manager 的注释值得整段抄：

```ruby
# NOTE: You may notice that we may push a job back to redis before
# the thread is terminated. This is ok because Sidekiq's
# contract says that jobs are run AT LEAST once. Process termination
# is delayed until we're certain the jobs are back in Redis because
# it is worse to lose a job than to run it twice.
```

`lib/sidekiq/manager.rb:102-106`。三件事：推回在 kill 之前；推回是唯一目的；「宁可跑两次」是设计选择，不是 bug。

二次入队有三个后果。**顺序变了**：RPUSH 到队尾（`lib/sidekiq/fetch.rb:24-28`），不是原来的位置。**可能并发**：推回之后、旧线程真正死掉之前，另一个进程可以用 BRPOP 取到同一份 JSON 立刻开跑，同一 jid 两份副本同时执行。**计数上不算失败**：这条路不经过 JobRetry，`retry_count` 不变（`lib/sidekiq/job_retry.rb:162-168` 只在 `process_retry` 里动它），不烧重试预算；但 `stats` 的 `ensure` 无条件 `PROCESSED.incr`，所以被强杀的作业也照样记一次 Processed；若 `Shutdown` 落在 `stats` 块内，它又是 `Exception`（`Sidekiq::Shutdown < Interrupt`，`lib/sidekiq.rb:158`），会先命中 `rescue Exception` 的 `FAILURE.incr`（`lib/sidekiq/processor.rb:293-297`）。这两次计数 wiki 未说明，是从源码读出来的。

<details markdown="1">
<summary>English</summary>

TSTP only quiets: it stops fetching, in-flight jobs continue, and the process stays up until TERM arrives ([Signals](https://github.com/sidekiq/sidekiq/wiki/Signals), accessed 2026-12-08). TERM honours `-t`, default 25 seconds (`lib/sidekiq/config.rb:16`); the Launcher turns it into a deadline (`lib/sidekiq/launcher.rb:57-58`), and the Manager either waits for threads or calls `hard_shutdown` (`lib/sidekiq/manager.rb:51-65`).

Three outcomes: (1) the job finishes inside 25 seconds, ack is a no-op, Processed increments; (2) the job overruns, so `hard_shutdown` RPUSHes `p.job` back onto its queue (`lib/sidekiq/manager.rb:87-107`, `lib/sidekiq/fetch.rb:52-65`) and then raises `::Sidekiq::Shutdown` into the thread (`lib/sidekiq/processor.rb:51-61`), whose `rescue` branch does not acknowledge (`lib/sidekiq/processor.rb:197-200`); (3) shutdown is never reached — `kill -9`, OOM, VM crash — and the job is simply gone.

The Manager comment is worth quoting: pushing back happens before termination because "Sidekiq's contract says that jobs are run AT LEAST once", and termination waits until jobs are in Redis since "it is worse to lose a job than to run it twice" (`lib/sidekiq/manager.rb:102-106`).

Re-enqueueing changes order (RPUSH goes to the tail, `lib/sidekiq/fetch.rb:24-28`), enables concurrency (another process can BRPOP the same JSON before the old thread dies), and does not count as a failure: the path bypasses JobRetry, so `retry_count` is untouched (`lib/sidekiq/job_retry.rb:162-168`) and no retry budget is spent. It does move counters: `stats` calls `PROCESSED.incr` unconditionally in `ensure`, so a killed job still counts as processed; and when `Shutdown` lands inside the `stats` block it hits `FAILURE.incr` first, being an `Exception` (`Sidekiq::Shutdown < Interrupt`, `lib/sidekiq.rb:158`) (`lib/sidekiq/processor.rb:293-297`). The wiki says nothing about those counters; this is read from source.

</details>

## 三、retry：25 次、四次方退避，以及两个 `0`

默认 25 次（`DEFAULT_MAX_RETRY_ATTEMPTS = 25`，`lib/sidekiq/job_retry.rb:73`），约 20 天。公式来自 Error Handling：

```
(retry_count ** 4) + 15 + (rand(10) * (retry_count + 1))
```

（[Error Handling](https://github.com/sidekiq/sidekiq/wiki/Error-Handling)，2026-12-08）四项各管一件事：`retry_count ** 4` 是「前松后紧」的来源，count 为 0、1、2、3、4 时这项是 0、1、16、81、256；`+ 15` 是基数秒，count=0 时 delay 就是 15 秒；`rand(10)` 是 0 到 9，防止同一批失败作业同时回来；`* (retry_count + 1)` 让抖动随次数放大，count=24 时 wiki 公式的上限是 9 × 25 = 225 秒。

wiki 给的前几个值 15、16、31、96、271 正好等于 `count**4 + 15`；表格第一行 20 秒 = 15 + 5，表注写明「按 `rand(10)` 恒为 5 计算」。

源码两行的分布与公式略有出入：

```ruby
jitter = rand(10 * (count + 1))
retry_at = Time.now.to_f + delay + jitter
...
delay = (count**4) + 15
```

`lib/sidekiq/job_retry.rb:202-203`、`lib/sidekiq/job_retry.rb:238-239`。`rand(10 * (count + 1))` 是 `[0, 10(count+1))` 上的均匀整数，期望 5(count+1) − 0.5；wiki 的 `rand(10) * (count + 1)` 期望 4.5(count+1)。count=24 时两者期望差 12 秒，相对 3 天 20 小时可以忽略，算容量时用源码这版。

第 26 次失败才进 dead：`count >= max_retry_attempts` 就 `retries_exhausted`（`lib/sidekiq/job_retry.rb:186-188`）。`count` 是「已经失败过几次」——第一次失败写 `failed_at`、`retry_count = 0`，之后每次加一（`lib/sidekiq/job_retry.rb:162-168`），所以 0 到 24 是 25 次重试。失败作业不是直接回队列，而是 `zadd("retry", retry_at, payload)`（`lib/sidekiq/job_retry.rb:205-207`），由调度线程送回。

### 3.1 `retry: 0` 与 `max_retries: 0` 不是一回事

| 配置 | 生效位置 | 第一次失败后 |
| --- | --- | --- |
| `sidekiq_options retry: false` | 作业自己 | 不进 retry，也不进 dead，作业消失 |
| `sidekiq_options retry: 0` | 作业自己 | 立刻 `retries_exhausted`，进 dead |
| `:max_retries: 0`（`sidekiq.yml`） | 全局默认 | 对没写数字的作业等价于上一行；`retry: 5` 不受影响 |

`retry: false` 走 `raise e unless msg["retry"]`（`lib/sidekiq/job_retry.rb:133`），global 分支只调 death handler（`lib/sidekiq/job_retry.rb:96-104`），Job Lifecycle 的说法是「completely ephemeral, not in Retry or Dead」。`retry: 0` 里 0 在 Ruby 是 truthy，照样进 `process_retry`，`retry_attempts_from(0, 25)` 返回 0（`lib/sidekiq/job_retry.rb:297-303`），`0 >= 0` 成立，直接进 dead——跳过重试、保留尸体。

全局那项来自 `@max_retries = Sidekiq.default_configuration[:max_retries] || DEFAULT_MAX_RETRY_ATTEMPTS`（`lib/sidekiq/job_retry.rb:77`）：0 是 truthy，不会被 `||` 吃掉；但 `retry_attempts_from` 只在作业的 `retry` 不是整数时才用这个默认值，所以 `max_retries: 0` 改的是默认值，不是策略。

7.1.3 起还有 `retry_for: 48.hours`，按时间而不是次数，与计数互斥——设了它只看 `failed_at + retry_for` 是否已过（`lib/sidekiq/job_retry.rb:181-188`）。两个钩子：`sidekiq_retry_in` 返回正整数秒、`:kill` 或 `:discard`，返回 nil 用默认退避（`lib/sidekiq/job_retry.rb:219-248`；`:kill`/`:discard` 是 v6.5.2 加的，第三个参数 `jobhash` 是 v7.0.8 加的）；`sidekiq_retries_exhausted` 在进 dead **之前**调用，返回 `:discard` 或作业写了 `dead: false` 就被丢掉（`lib/sidekiq/job_retry.rb:250-273`）。

### 3.2 retry 集合与调度轮询

调度线程只轮询两个集合：`SETS = %w[retry schedule]`（`lib/sidekiq/scheduled.rb:8`），每条一次 Lua 的 `zrange` + `zrem`，然后 `client.push`（`lib/sidekiq/scheduled.rb:13-18`、`lib/sidekiq/scheduled.rb:39`）。所以「delay 到了」不等于「马上重试」，还差一次轮询：平均间隔 = 进程数 × `average_scheduled_poll_interval`（默认 5 秒，`lib/sidekiq/config.rb:18`，见 `lib/sidekiq/scheduled.rb:182-183`），实际睡眠在进程数少于 10 时是 0.5 到 1.5 倍，10 个以上是 0 到 2 倍（`lib/sidekiq/scheduled.rb:152-159`）；单进程即 2.5 到 7.5 秒。

这也解释 wiki 里两个不完全一致的数字：Best Practices 第 3 条说「about 21 days」，Automatic job retry 一节说「approximately 20 days」，同页表格合计 20 天 10 小时 17 分 0 秒——表格只是 25 个退避的累加，不含轮询延迟；21 天与 20 天的差异从哪来，wiki 未说明。另外 `sidekiq_options retry_queue: 'bulk'` 会把重试挪到别的队列（`msg["queue"] = (msg["retry_queue"] || queue)`，`lib/sidekiq/job_retry.rb:152`）。

<details markdown="1">
<summary>English</summary>

25 retries by default (`lib/sidekiq/job_retry.rb:73`), about 20 days. The formula is `(retry_count ** 4) + 15 + (rand(10) * (retry_count + 1))` ([Error Handling](https://github.com/sidekiq/sidekiq/wiki/Error-Handling), accessed 2026-12-08). The quartic term makes the curve flat then steep (0, 1, 16, 81, 256 for counts 0-4); `+ 15` is the base in seconds; `rand(10)` de-synchronises a failing batch; `* (retry_count + 1)` scales jitter, 9 × 25 = 225 seconds at count 24. The wiki's 15, 16, 31, 96, 271 are exactly `count**4 + 15`, and the table's first row of 20 seconds is 15 + 5 under the note's assumption that `rand(10)` is 5.

The source differs slightly: `jitter = rand(10 * (count + 1))`, `retry_at = Time.now.to_f + delay + jitter`, `delay = (count**4) + 15` (`lib/sidekiq/job_retry.rb:202-203`, `lib/sidekiq/job_retry.rb:238-239`). That jitter is uniform over `[0, 10(count+1))` with mean 5(count+1) − 0.5, versus 4.5(count+1) for the wiki expression — 12 seconds apart at count 24. Negligible against 3d 20h, but use the source version when sizing.

The 26th failure dies: `count >= max_retry_attempts` triggers `retries_exhausted` (`lib/sidekiq/job_retry.rb:186-188`). `count` is "how many times it has failed": the first failure writes `failed_at` and `retry_count = 0`, later ones increment (`lib/sidekiq/job_retry.rb:162-168`), so 0 through 24 is 25 retries. Failures are not requeued directly: `zadd("retry", retry_at, payload)` (`lib/sidekiq/job_retry.rb:205-207`) and the scheduler brings them back.

Three similar settings differ. `retry: false` hits `raise e unless msg["retry"]` (`lib/sidekiq/job_retry.rb:133`) and the global branch only runs death handlers (`lib/sidekiq/job_retry.rb:96-104`) — Job Lifecycle calls it "completely ephemeral, not in Retry or Dead". `retry: 0` is truthy, so it enters `process_retry`, `retry_attempts_from(0, 25)` returns 0 (`lib/sidekiq/job_retry.rb:297-303`) and `0 >= 0` lands it in dead. The global `@max_retries = ... || DEFAULT_MAX_RETRY_ATTEMPTS` (`lib/sidekiq/job_retry.rb:77`) survives `||` because 0 is truthy, but it only applies when the job's `retry` is not an integer, so `max_retries: 0` changes a default, not a policy.

Since 7.1.3 `retry_for: 48.hours` retries by duration; the two modes are mutually exclusive (`lib/sidekiq/job_retry.rb:181-188`). `sidekiq_retry_in` returns seconds, `:kill`, `:discard`, or nil for the default (`lib/sidekiq/job_retry.rb:219-248`; the symbols arrived in v6.5.2, the `jobhash` argument in v7.0.8), and `sidekiq_retries_exhausted` runs **before** dead, where `:discard` (or `dead: false`) drops the job (`lib/sidekiq/job_retry.rb:250-273`).

The scheduler polls only `SETS = %w[retry schedule]` (`lib/sidekiq/scheduled.rb:8`), popping one entry per Lua `zrange` + `zrem` and calling `client.push` (`lib/sidekiq/scheduled.rb:13-18`, `lib/sidekiq/scheduled.rb:39`). So "the delay expired" is not "it runs now": one poll interval is added. The average is process count × `average_scheduled_poll_interval` (default 5, `lib/sidekiq/config.rb:18`, see `lib/sidekiq/scheduled.rb:182-183`), with actual sleeps of 0.5x-1.5x below ten processes and 0x-2x above (`lib/sidekiq/scheduled.rb:152-159`) — 2.5 to 7.5 seconds for a single process. That explains the wiki's "about 21 days" in Best Practices versus "approximately 20 days" in Automatic job retry and the table's 20d 10h 17m 0s: the table sums 25 backoffs only. Where 21 days comes from, the wiki does not say. Finally `retry_queue` redirects retries (`lib/sidekiq/job_retry.rb:152`).

</details>

## 四、dead set：10,000 条与 180 天，谁先到

`dead_max_jobs: 10_000`、`dead_timeout_in_seconds: 180 * 24 * 60 * 60`（`lib/sidekiq/config.rb:35-36`）。180 天 = 15,552,000 秒；wiki 的写法是「limited by default to 10,000 jobs or 6 months so it doesn't grow infinitely」（[Error Handling](https://github.com/sidekiq/sidekiq/wiki/Error-Handling)，2026-12-08）。

写入不是单纯 zadd，而是一个 MULTI 里的三步：zadd、按 score 清掉过期、按 rank 截断（`lib/sidekiq/job_retry.rb:288-294`）。第三行 `zremrangebyrank("dead", 0, -10_000)` 只保留 score 最大的 10,000 条，score 是 `Time.now.to_f`，也就是死亡时间。所以第 10,001 条进来时被挤掉的是**最旧的**那条，即使它才死了一周：10,000 是硬上限，「6 个月」是另一侧，两者取先到的那个。

读它：

```ruby
ds = Sidekiq::DeadSet.new
ds.size
ds.select { |job| job.display_class == "FixedWorker" && job.args[0] == 123 }.map(&:retry)
```

（[API](https://github.com/sidekiq/sidekiq/wiki/API)，2026-12-08）几个源码细节：`#each` 从 score 末尾往回分页，每页 50 条（`lib/sidekiq/api.rb:771-791`），默认顺序是「最近死的在前」；`#retry` 先把 `retry_count` 减一再 push（`lib/sidekiq/api.rb:644-650`），`retry_all` 同理（`lib/sidekiq/api.rb:741-743`），注释是「Manual retries should not count against the retry limit」——手动重试不烧预算，否则从 dead 捞出来的作业可能一次都跑不成就又死回去。只有 `retry` 为 0 或更大的作业才进 dead，`retry: false` 的永远不会出现在这里（[Error Handling](https://github.com/sidekiq/sidekiq/wiki/Error-Handling)，2026-12-08）。

使用边界也写在同一份源码里：`api.rb` 开头就说「This API should never be used within application code for business logic」（`lib/sidekiq/api.rb:9-16`）。`Sidekiq::DeadSet` 是运维工具，业务代码里读写的是 Redis 里同一个 sort set，代价和一致性得自己负责。

<details markdown="1">
<summary>English</summary>

`dead_max_jobs: 10_000` and `dead_timeout_in_seconds: 180 * 24 * 60 * 60` (`lib/sidekiq/config.rb:35-36`), i.e. 15,552,000 seconds; the wiki says "limited by default to 10,000 jobs or 6 months so it doesn't grow infinitely" ([Error Handling](https://github.com/sidekiq/sidekiq/wiki/Error-Handling), accessed 2026-12-08).

Insertion is a three-step MULTI (`lib/sidekiq/job_retry.rb:288-294`): zadd, trim by score against the timeout, trim by rank against the cap. That last step keeps only the 10,000 highest scores, and the score is the death time, so entry 10,001 evicts the **oldest** one even if it died last week. 10,000 is a hard cap and the 6-month window is the other bound; whichever comes first wins.

Reading it uses `Sidekiq::DeadSet#size` and `#select` plus `#retry` ([API](https://github.com/sidekiq/sidekiq/wiki/API), accessed 2026-12-08). In source: `#each` pages backwards from the end in blocks of 50 (`lib/sidekiq/api.rb:771-791`), so newest death first; `#retry` decrements `retry_count` before pushing (`lib/sidekiq/api.rb:644-650`) and `retry_all` does the same (`lib/sidekiq/api.rb:741-743`) because "Manual retries should not count against the retry limit" — otherwise a rescued job could die again without ever completing. Only jobs with `retry` of 0 or more reach dead.

There is also a boundary in the same file: `api.rb` opens with "This API should never be used within application code for business logic" (`lib/sidekiq/api.rb:9-16`). `Sidekiq::DeadSet` is an operations tool; calling it from business code means owning the cost and consistency of the same sorted set.

</details>

## 五、幂等的四条工程手段

Best Practices 第 2 条把话说死了：「Sidekiq will execute your job **at least** once, not **exactly** once. Even a job which has completed can be re-run.」（[Best Practices](https://github.com/sidekiq/sidekiq/wiki/Best-Practices)，2026-12-08）那段例子是退款：先 `void_transaction`，再发邮件；邮件渲染抛异常，重试时 `void_transaction` 会被再调一次。

**1. 业务唯一键 + 唯一索引。** 让数据库拒绝第二次写入，而不是靠应用判断「我是不是跑过」。

```ruby
class RefundJob
  include Sidekiq::Job

  def perform(charge_id)
    refund = Refund.find_or_create_by!(charge_id: charge_id)  # charge_id 上有唯一索引
    return if refund.status == "done"
    Gateway.void(charge_id)          # 网关侧也带幂等键
    refund.update!(status: "done")
  end
end
```

唯一索引管「不许有第二行」，`status` 管「这一行推到哪一步」。两者缺一不可：只有唯一索引，第二次执行会拿到同一行然后重复调网关；只有 status，两个进程同时读到 `pending` 就会同时往下走。

**2. 状态机守卫。** 用条件更新让只有一个执行者能推进状态：

```ruby
updated = Order.where(id: order_id, status: "pending").update_all(status: "processing")
return if updated.zero?
```

影响行数是 0 就说明别人推进过，直接退出。Error Handling 的 Ethos 一节给的正是这个方向：retry 只处理**意外**错误，业务上预期会失败的情况用状态机（[Error Handling](https://github.com/sidekiq/sidekiq/wiki/Error-Handling)，2026-12-08）。

**3. 去重表或幂等键。** 用业务键占位，占不到就跳过：

```ruby
claimed = Sidekiq.redis { |c| c.set("idem:refund:#{charge_id}", "1", nx: true, ex: 604_800) }
return unless claimed
```

两个坑。**不要用 jid 去重**：重试沿用同一个 jid（`process_retry` 只改 `retry_count`、`error_message` 这些字段，`lib/sidekiq/job_retry.rb:149-207`），拿 jid 当「已处理」标记会把正常重试也挡掉。**占位要先于工作、失败时释放或带状态**，否则第一次失败就把自己的重试锁在门外——那是用幂等换来了 at-most-once。

**4. 不可重入的外部调用单独抽出来。** 把「要做什么」先落库，再由另一个作业去调外部服务：

```ruby
Order.transaction do
  order.update!(status: "refunded")
  Outbox.create!(kind: "refund_email", payload: { order_id: order.id })
end
```

事务保证「状态」和「待发送」一起提交，投递作业只负责投递，失败重试的也只是投递。配合外部服务的幂等键，重复调用就退化成幂等调用。顺序问题同样重要：先做的副作用不会因为后面抛异常而回滚，要么放进事务，要么让它本身可重入。

<details markdown="1">
<summary>English</summary>

Best Practices is blunt: "Sidekiq will execute your job **at least** once, not **exactly** once. Even a job which has completed can be re-run." ([Best Practices](https://github.com/sidekiq/sidekiq/wiki/Best-Practices), accessed 2026-12-08) Its example is a refund: `void_transaction` first, then email; when the email raises, the retry calls `void_transaction` again.

Four techniques. **A business key plus a unique index** lets the database reject the second write: insert (or find) the refund row under a unique index on `charge_id`, return if `status == "done"`, call the gateway, then mark it done. The index prevents a second row, `status` records progress; you need both, because with only the index a rerun finds the row and calls the gateway again, and with only `status` two processes both read `pending` and proceed.

**A state-machine guard** uses a conditional update (`update_all` from `pending` to `processing`) and returns when zero rows change. Error Handling's Ethos points the same way: retries are for **unexpected** errors, and expected business failures belong in a state machine ([Error Handling](https://github.com/sidekiq/sidekiq/wiki/Error-Handling), accessed 2026-12-08).

**A deduplication table or idempotency key** claims a business key with `SET NX EX` and skips when the claim fails. Two traps: **never dedupe on jid**, because retries reuse the same jid (`process_retry` only rewrites `retry_count`, `error_message` and friends, `lib/sidekiq/job_retry.rb:149-207`), so a jid marker blocks the legitimate retry; and **claim before the work, release or version on failure**, otherwise the first failure locks out its own retry — at-most-once bought with idempotency.

**Isolate non-reentrant external calls** by persisting intent in the same transaction as the state change (an outbox row) and letting another job deliver it, so only delivery is retried, ideally with the provider's own idempotency key. Ordering matters too: side effects already performed are not rolled back when you raise later, so either put them in the transaction or make them reentrant.

</details>

## 六、Pro 与 Enterprise：窗口能缩小，不能消失

basic fetch 的问题是结构性的：BRPOP 一返回，作业就不在 Redis 里了。Pro 的 `super_fetch` 换成 LMOVE，把作业留在 Redis 的私有队列，进程死掉后私有队列被回收、残留作业推回公共队列（[Reliability](https://github.com/sidekiq/sidekiq/wiki/Reliability)、[Pro Reliability Server](https://github.com/sidekiq/sidekiq/wiki/Pro-Reliability-Server)，2026-12-08）。

恢复流程有四个可回查的条件：进程心跳 60 秒过期；孤儿检查最多每分钟一次；每小时一次全库 SCAN（key 多时可能耗时数秒）；恢复时间「might recover jobs in 5 minutes or 3 hours, there's no guarantee」，重启进程是最快的触发方式。毒丸（poison pill）：同一个作业在 72 小时内被回收 3 次就判定为毒丸，直接进 dead；回调 `config.super_fetch! { |jobstr, pill| ... }` 里 `pill` 非 nil 就是这次被杀掉的那个。

代价写在 Limitations：Redis 阻塞命令的限制让它必须轮询队列而不是阻塞等待，M 个队列 × N 个进程 = 每秒 M×N 次 Redis 调用；官方建议每个进程只处理 3 到 4 个队列，或者拆进程。

client 侧是另一条独立链路。`Sidekiq::Client.reliable_push!` 在网络失败时把作业放进进程内内存队列，连接恢复后补发；限制是只保留最后 1,000 次 push、进程重启即丢、不支持 Batches、要等下一次 push 才会排空（[Pro Reliability Client](https://github.com/sidekiq/sidekiq/wiki/Pro-Reliability-Client)，2026-12-08）。`scheduler` 也有一条：默认调度是「弹出 + 入队」两次网络往返，Pro 用 Lua 原子化，副作用是 client middleware 在入队时不执行，且 Redis Cluster 下不安全（[Reliability](https://github.com/sidekiq/sidekiq/wiki/Reliability)，2026-12-08）。

Enterprise 的 unique jobs 要单独说清楚，因为它最容易被当成幂等：唯一性按 `(class, args, queue)` 判定，锁有 TTL（`unique_for` 必填，防止进程崩溃后锁永久占用）。页面自己写着「Design your jobs so that uniqueness is considered best effort, not a 100% guarantee」；锁过期而作业还在重试，第二份就能入队；手动从 retry 里删掉作业也不会释放锁（[Ent Unique Jobs](https://github.com/sidekiq/sidekiq/wiki/Ent-Unique-Jobs)，2026-12-08）。定时作业的窗口是 delay 加 `unique_for`：`perform_in(1.hour)` 配 10 分钟就是 70 分钟。

一句话：unique jobs 防的是**重复入队**，不是**重复执行**。执行到一半进程死掉、锁已过期、或者从 dead 里手动重跑，都会让 `perform` 跑第二次。它和幂等是两层，不能互相替代。

<details markdown="1">
<summary>English</summary>

Basic fetch's problem is structural: once BRPOP returns, the job is not in Redis. Pro's `super_fetch` uses LMOVE and keeps jobs in per-process private queues; when a process dies, its queue is reclaimed and lingering jobs go back to the public queues ([Reliability](https://github.com/sidekiq/sidekiq/wiki/Reliability), [Pro Reliability Server](https://github.com/sidekiq/sidekiq/wiki/Pro-Reliability-Server), accessed 2026-12-08).

Recovery has four checkable conditions: the process heartbeat must be 60 seconds expired, the orphan check runs at most once a minute, a full SCAN runs hourly (seconds of work on a large keyspace), and recovery "might recover jobs in 5 minutes or 3 hours, there's no guarantee" — restarting the process is the fastest trigger. A poison pill is a job recovered three times in 72 hours; it is killed into the dead set, and the `super_fetch!` callback receives it as a non-nil `pill`.

The cost is in Limitations: Redis blocking-command limits force polling, so M queues across N processes means M×N calls per second; the guidance is 3-4 queues per process or specialised processes.

The client path is separate. `Sidekiq::Client.reliable_push!` buffers failed pushes in an in-process in-memory queue and replays them, keeping only the last 1,000 pushes, losing them on restart, not supporting Batches, and draining only on the next push ([Pro Reliability Client](https://github.com/sidekiq/sidekiq/wiki/Pro-Reliability-Client), accessed 2026-12-08). The scheduler has its own gap: the default pops and enqueues in two round trips while Pro does it atomically in Lua, at the cost of skipping client middleware and being unsafe with Redis Cluster ([Reliability](https://github.com/sidekiq/sidekiq/wiki/Reliability), accessed 2026-12-08).

Enterprise unique jobs is most often mistaken for idempotency. Uniqueness is keyed on `(class, args, queue)` with a mandatory TTL (`unique_for`), so a crashed process cannot hold a lock forever. The page says it outright: "Design your jobs so that uniqueness is considered best effort, not a 100% guarantee"; if the lock expires while a job is still retrying, a second copy can be enqueued, and deleting a job from retry by hand does not release the lock ([Ent Unique Jobs](https://github.com/sidekiq/sidekiq/wiki/Ent-Unique-Jobs), accessed 2026-12-08). For scheduled jobs the window is delay plus `unique_for`: `perform_in(1.hour)` with 10 minutes is 70 minutes.

In one sentence: unique jobs prevent **duplicate enqueues**, not **duplicate executions**. A process dying mid-job, an expired lock, or a manual rerun from dead all let `perform` run twice. It is a different layer, and neither replaces the other.

</details>

## 要做什么

| 场景 | 动作 |
| --- | --- |
| 作业要绝对不丢 | 上 Pro 的 `config.super_fetch!`，并接受「可能是几分钟后」的恢复延迟 |
| 作业超过 25 秒 | 显式设 `-t`，确认平台宽限期大于它；超时部分会被推回并重跑 |
| 部署窗口 | TSTP 开始、TERM 结束；不要在 TERM 之后才去排空队列 |
| 预期内的失败 | 用状态机，不要 raise 进 retry（Error Handling 的 Ethos） |
| 只想跑一次、不要尸体 | `retry: false`；要尸体进 dead 用 `retry: 0` |
| 重试太密或太久 | 调 `retry` 次数，或用 `retry_for` 按时间；退避公式不要改 |
| 重试拖垮主队列 | `retry_queue: 'bulk'`，把重试挪到低优先级队列 |
| dead 里翻旧账 | `Sidekiq::DeadSet` + `select` + `#retry`，会退还一次重试预算 |
| 怕 dead 挤爆 Redis | 调小 `dead_max_jobs`，或把 `dead: false` 用在噪音作业上 |

<details markdown="1">
<summary>English</summary>

| Case | Action |
| --- | --- |
| Jobs must never be lost | Enable Pro's `config.super_fetch!` and accept minutes of recovery delay |
| Jobs exceed 25 seconds | Set `-t` explicitly and make sure the platform grace period is larger |
| Deploy window | TSTP to start, TERM to end; do not drain after TERM |
| Expected failures | Use a state machine, do not raise into retry (Error Handling's Ethos) |
| Run once, no corpse | `retry: false`; use `retry: 0` when the corpse should reach dead |
| Retries too dense or too long | Change the count or use `retry_for`; leave the formula alone |
| Retries starve the main queue | `retry_queue: 'bulk'` to move them to a low-priority queue |
| Working through dead | `Sidekiq::DeadSet` + `select` + `#retry`, which refunds one retry |
| Dead set bloating Redis | Lower `dead_max_jobs`, or set `dead: false` on noisy jobs |

</details>

> 理论侧：这篇讨论的「消息会重复」在分布式系统里有完整的词汇表——多数派、线性一致性、
> 幂等去重表。见 [分布式系统 · MIT 6.5840](/learning/distributed/)，其中 Lab 2 的 exactly-once KV
> 就是本文第五节「幂等四条手段」的最小可运行版本。选课理由见
> [四门公开课，补上仓库里缺的四层](/posts/four-courses-roadmap/)。

## 参考

- [Error Handling](https://github.com/sidekiq/sidekiq/wiki/Error-Handling)：retry 公式、25 次、dead set、Process Crashes，访问日期 2026-12-08
- [Job Lifecycle](https://github.com/sidekiq/sidekiq/wiki/Job-Lifecycle)、[Best Practices](https://github.com/sidekiq/sidekiq/wiki/Best-Practices)、[FAQ](https://github.com/sidekiq/sidekiq/wiki/FAQ)、[Signals](https://github.com/sidekiq/sidekiq/wiki/Signals)、[API](https://github.com/sidekiq/sidekiq/wiki/API)，访问日期 2026-12-08
- [Reliability](https://github.com/sidekiq/sidekiq/wiki/Reliability)、[Pro Reliability Server](https://github.com/sidekiq/sidekiq/wiki/Pro-Reliability-Server)、[Pro Reliability Client](https://github.com/sidekiq/sidekiq/wiki/Pro-Reliability-Client)、[Ent Unique Jobs](https://github.com/sidekiq/sidekiq/wiki/Ent-Unique-Jobs)，访问日期 2026-12-08
- 源码：`sidekiq` `v8.1.8`，commit `1b9e2c30c`（`gem unpack sidekiq-8.1.8`）

<!-- source-index:begin -->

## 源码索引

对照版本：[`sidekiq/sidekiq@v8.1.8`](https://github.com/sidekiq/sidekiq/tree/v8.1.8)（sidekiq 8.1.8）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `lib/sidekiq/fetch.rb` | L13、L16-L18、L24-L28、L48-L49、L52-L65 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/fetch.rb#L13) |
| `lib/sidekiq/config.rb` | L16、L18、L35-L36 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/config.rb#L16) |
| `lib/sidekiq/manager.rb` | L51-L65、L87-L107、L87-L111、L102-L106 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/manager.rb#L51-L65) |
| `lib/sidekiq/processor.rb` | L51-L61、L197-L200、L213-L218、L220-L223、L293-L297 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/processor.rb#L51-L61) |
| `lib/sidekiq/job_retry.rb` | L73、L77、L96-L104、L133、L149-L207、L152、L162-L168、L181-L188、L186-L188、L202-L203、L205-L207、L219-L248、L238-L239、L250-L273、L288-L294、L297-L303 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/job_retry.rb#L73) |
| `lib/sidekiq/launcher.rb` | L57-L58 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/launcher.rb#L57-L58) |
| `lib/sidekiq.rb` | L158 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq.rb#L158) |
| `lib/sidekiq/scheduled.rb` | L8、L13-L18、L39、L152-L159、L182-L183 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/scheduled.rb#L8) |
| `lib/sidekiq/api.rb` | L9-L16、L644-L650、L741-L743、L771-L791 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/api.rb#L9-L16) |

<!-- source-index:end -->
