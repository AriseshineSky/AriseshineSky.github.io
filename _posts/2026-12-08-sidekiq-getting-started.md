---
title: "Sidekiq 入门：从第一个 Worker 到上线前的 checklist"
date: 2026-12-08 20:00:00 +0800
categories: [sidekiq, basics]
tags: [sidekiq, ruby, rails, background-jobs, redis]
description: >-
  三段结构（client / Redis / server）、`include Sidekiq::Job` 的最小写法、参数为什么只能是 JSON 类型、
  `bundle exec sidekiq` 怎么配，以及上线前必须确认的五件事。钉 Sidekiq 8.1.8。
---

> 本栏目第 1 篇 · 素材：[Sidekiq wiki](https://github.com/sidekiq/sidekiq/wiki)，访问 2026-12-08（wiki commit `28cef14`）；源码 `sidekiq 8.1.8`。
> 专栏导航：[Sidekiq 从入门到精通](/learning/sidekiq/)。

入门文档只有三页，但它略过了所有会在线上咬人的细节：参数为什么不能传 ActiveRecord 对象、`jid` 是谁生成的、`concurrency` 和数据库连接池是什么关系、作业为什么会跑两次。这篇把三页 wiki 补成一条能执行的路径。版本钉在 **Sidekiq 8.1.8**（`lib/sidekiq/version.rb`）；wiki 没有版本号，所以引用带页面链接与访问日期 **2026-12-08**（wiki commit `28cef14`），源码给 `file:line`，文末有 permalink 索引。素材没写的，文中写"wiki 未说明"。

## TL;DR

- 三段：client 把一次调用变成 JSON 塞进 Redis，Redis 是唯一有状态的部分，server 进程取回 JSON、实例化 job class、调 `perform`（The-Basics.md）。
- 一个 job class = `include Sidekiq::Job` + 实例方法 `perform`；入队用类方法 `perform_async`（Getting-Started.md）。
- 参数只能是 JSON 原生类型（string/integer/float/boolean/null/array/hash，hash key 必须是 String）；symbol、`Date`、`Time`、AR 对象都不行（Best-Practices.md:19）。
- payload 最少五个字段：`class` / `jid` / `args` / `created_at` / `enqueued_at`；`jid` 是 `SecureRandom.hex(12)` 的 24 位十六进制（Job-Format.md；`lib/sidekiq/job_util.rb:57`）。
- 默认 concurrency 5、shutdown timeout 25 秒、`average_scheduled_poll_interval` 5、dead 上限 10 000 个 / 6 个月、`on_complex_arguments: :raise`（`lib/sidekiq/config.rb:15-36`）。
- 语义是 at-least-once：作业可能跑两次，`perform` 必须幂等（Best-Practices.md:35）。

<details markdown="1">
<summary>English</summary>

Three parts: the client turns a call into JSON and pushes it to Redis, Redis is the only stateful component, and the server pulls the JSON, instantiates the job class and calls `perform` (The-Basics.md). A job class is `include Sidekiq::Job` plus an instance method `perform`, enqueued with the class method `perform_async` (Getting-Started.md).

Arguments must be native JSON types (string/integer/float/boolean/null/array/hash, with String keys); symbols, `Date`, `Time` and ActiveRecord objects are rejected (Best-Practices.md:19). A payload has at least `class`, `jid`, `args`, `created_at`, `enqueued_at`, where `jid` is `SecureRandom.hex(12)` (`lib/sidekiq/job_util.rb:57`). Defaults: concurrency 5, shutdown timeout 25 seconds, `average_scheduled_poll_interval` 5, dead capped at 10,000 jobs / 6 months, `on_complex_arguments: :raise` (`lib/sidekiq/config.rb:15-36`). The guarantee is at-least-once, so `perform` must be idempotent (Best-Practices.md:35).

</details>

## 一、Sidekiq 解决的是什么问题

wiki 把架构切成三段（The-Basics.md:1-20）：**client** 跑在 puma/passenger 进程里，负责把调用变成 Hash、序列化成 JSON、push 进 Redis；**Redis** 存 job 数据和运行时数据，是唯一有状态的部分，丢了就等于作业丢了；**server** 是 `bundle exec sidekiq` 起的独立进程，boot 整个 Rails，所以 job 里能用 ActiveRecord 和全部 gem。两种入队写法完全等价：`MyJob.perform_async(1, 2, 3)` 与 `Sidekiq::Client.push('class' => MyJob, 'args' => [1, 2, 3])`（The-Basics.md:5-9）。

进程模型是"一个进程内多线程"（`README.md:10-11`），默认 5 个线程就是 5 个作业并行，一个进程崩掉只影响手上这几个；这也是 Sidekiq 要求代码线程安全、而 Resque 不要求的原因（FAQ.md:3-7）。

和 ActiveJob 的差别不在 API，而在作业活在哪：

| adapter | 作业在哪跑 | 进程重启后 | 定时作业 |
| --- | --- | --- | --- |
| `:async` | 同进程线程池（[async_adapter.rb:5-13](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/queue_adapters/async_adapter.rb#L5-L13)） | 未执行的丢失 | 支持（内存排队） |
| `:inline` | 入队即同步执行（[inline_adapter.rb:5-12](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/queue_adapters/inline_adapter.rb#L5-L12)） | 没有排队 | `enqueue_at` 抛 `NotImplementedError`（[inline_adapter.rb:18-20](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/queue_adapters/inline_adapter.rb#L18-L20)） |
| `:sidekiq` | 独立进程，跨进程经 Redis | 作业还在 Redis | 支持 |

wiki 说 Rails 默认 `:async`（Active-Job.md:5）；8.1.3 的 railtie 实际是 test 环境 `:test`、其余 `:async`（[railtie.rb:47](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/railtie.rb#L47)）。两者都在进程内，都扛不住重启，这就是 `:sidekiq` 的理由。

不该用它的场景同样明确：作业丢了无所谓的开发/测试通知，`:async` 就够，少一个 Redis 依赖；需要 exactly-once 的资金与库存操作，它不提供，只能在数据库层做幂等或唯一约束；亚秒级、和请求同生死的计算，同步做或 `:inline`；CPU 密集且机器已满，加线程只是互抢 CPU；单次超过 30 秒，wiki 建议改用 Iteration（FAQ.md:147-155）；团队没有 Redis 运维能力时，引入的是一个有状态依赖而不是一个 gem。

<details markdown="1">
<summary>English</summary>

The wiki cuts the architecture into three parts (The-Basics.md:1-20): the **client** runs inside puma/passenger, turns a call into a Hash, serializes it to JSON and pushes it into Redis; **Redis** holds job and runtime data and is the only stateful part, so losing it loses jobs; the **server** is a separate process started with `bundle exec sidekiq` that boots all of Rails, so jobs can use ActiveRecord and every gem. The two enqueue spellings are equivalent: `MyJob.perform_async(1, 2, 3)` and `Sidekiq::Client.push('class' => MyJob, 'args' => [1, 2, 3])` (The-Basics.md:5-9).

The model is many threads in one process (`README.md:10-11`), so five threads mean five parallel jobs and a crash costs only those; that is why Sidekiq demands thread-safe code and Resque does not (FAQ.md:3-7). The ActiveJob difference is not the API but where the job lives:

| adapter | Where it runs | After a restart | Scheduled |
| --- | --- | --- | --- |
| `:async` | thread pool in-process ([async_adapter.rb:5-13](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/queue_adapters/async_adapter.rb#L5-L13)) | pending jobs dropped | yes, in memory |
| `:inline` | runs on enqueue ([inline_adapter.rb:5-12](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/queue_adapters/inline_adapter.rb#L5-L12)) | nothing queued | `enqueue_at` raises `NotImplementedError` ([inline_adapter.rb:18-20](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/queue_adapters/inline_adapter.rb#L18-L20)) |
| `:sidekiq` | separate process via Redis | job stays in Redis | yes |

The wiki says Rails defaults to `:async` (Active-Job.md:5); in 8.1.3 the railtie uses `:test` in the test env and `:async` otherwise ([railtie.rb:47](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/railtie.rb#L47)). Both are in-process and neither survives a restart, which is the reason `:sidekiq` exists. When not to use it: dev/test notifications nobody minds losing — `:async` is enough and drops a dependency; money or inventory needing exactly-once — not offered, enforce it in the database; sub-second work tied to the request — do it inline; CPU-bound work on a saturated box — threads just fight over the CPU; anything over 30 seconds — the wiki points at Iteration (FAQ.md:147-155); and a team without Redis operational skills is adding a stateful dependency, not a gem.

</details>

## 二、第一个 Worker

```bash
bundle add sidekiq
bin/rails generate sidekiq:job hard
bundle exec sidekiq
```

生成器把文件写到 `app/sidekiq/hard_job.rb`：目录默认 `app/sidekiq`（`lib/generators/sidekiq/job_generator.rb:67`），文件名在 `lib/generators/sidekiq/job_generator.rb:19` 拼出，同时按测试框架生成 test 或 spec（`lib/generators/sidekiq/job_generator.rb:24-30`）。

```ruby
# app/sidekiq/hard_job.rb
class HardJob
  include Sidekiq::Job

  def perform(name, count)
    # do something
  end
end
```

`perform` 是实例方法，`perform_async` 是类方法，`args` 会被展开成 `perform` 的位置参数（Getting-Started.md）：

```ruby
HardJob.perform_async("bob", 5)      # 立刻入队，返回 jid
HardJob.perform_in(5 * 60, "bob", 5) # 5 分钟后；Rails 里可写 5.minutes
```

参数为什么只能是 JSON 类型：client 用 `JSON.dump` 写进 Redis，server 用 `JSON.load` 读回来（Best-Practices.md:19）。不在这七种原生类型里的值，要么 dump 时变成 `to_s` 的垃圾（`#<Quote:0x0...>`），要么丢信息。8.1.8 在入队前就拦住：`verify_json` 取 `on_complex_arguments` 默认值 `:raise`，发现非原生类型直接抛 `ArgumentError`，错误消息里点名具体值和类（`lib/sidekiq/job_util.rb:21-40`；`lib/sidekiq/config.rb:19`）。检查是递归的，Hash 的 key 必须是 String（`lib/sidekiq/job_util.rb:100-101`）。想降级用 `Sidekiq.strict_args!(:warn)`，关掉用 `Sidekiq.strict_args!(false)`（`lib/sidekiq.rb:85`）。

| 传给 `perform_async` 的值 | 结果 | 到 `perform` 里 |
| --- | --- | --- |
| `"bob"` / `5` / `1.5` / `true` / `nil` | 通过 | 原值 |
| `["a", 1]` / `{"id" => 42}` | 通过 | 原值 |
| `:sym` / `Time.now` / `Date.today` | `ArgumentError` | 不会到 |
| ActiveRecord 对象 | `ArgumentError` | 不会到 |
| `{"id": 42}`（符号 key） | `ArgumentError` | 不会到 |

正确做法是传 ID，到 `perform` 里再查（Best-Practices.md:5-17）。除了序列化，还有第二个理由：队列积压时那行数据可能已经变了，把状态放进 payload 等于存一个过期快照。

<details markdown="1">
<summary>English</summary>

```bash
bundle add sidekiq
bin/rails generate sidekiq:job hard
bundle exec sidekiq
```

The generator writes `app/sidekiq/hard_job.rb`: directory defaults to `app/sidekiq` (`lib/generators/sidekiq/job_generator.rb:67`), filename assembled at `lib/generators/sidekiq/job_generator.rb:19`, plus a test or spec for your framework (`lib/generators/sidekiq/job_generator.rb:24-30`).

```ruby
# app/sidekiq/hard_job.rb
class HardJob
  include Sidekiq::Job

  def perform(name, count)
    # do something
  end
end
```

`perform` is an instance method, `perform_async` is a class method, and `args` is splatted into `perform` (Getting-Started.md):

```ruby
HardJob.perform_async("bob", 5)      # 立刻入队，返回 jid
HardJob.perform_in(5 * 60, "bob", 5) # 5 分钟后；Rails 里可写 5.minutes
```

Arguments are JSON-only because the client writes them with `JSON.dump` and the server reads them with `JSON.load` (Best-Practices.md:19); anything outside the seven native types either degenerates into `to_s` garbage (`#<Quote:0x0...>`) or loses data. Version 8.1.8 stops it before the push: `verify_json` reads `on_complex_arguments`, default `:raise`, and raises `ArgumentError` naming the offending value and class (`lib/sidekiq/job_util.rb:21-40`; `lib/sidekiq/config.rb:19`). The check is recursive and hash keys must be Strings (`lib/sidekiq/job_util.rb:100-101`). `Sidekiq.strict_args!(:warn)` downgrades it and `Sidekiq.strict_args!(false)` disables it (`lib/sidekiq.rb:85`).

| Value passed in | Result | What `perform` sees |
| --- | --- | --- |
| `"bob"` / `5` / `1.5` / `true` / `nil` | accepted | the same value |
| `["a", 1]` / `{"id" => 42}` | accepted | the same value |
| `:sym` / `Time.now` / `Date.today` | `ArgumentError` | never runs |
| an ActiveRecord object | `ArgumentError` | never runs |
| `{"id": 42}` (symbol key) | `ArgumentError` | never runs |

Pass an ID and look the record up in `perform` (Best-Practices.md:5-17). Beyond serialization, by the time the queue drains that row may have changed, so state in the payload is a stale snapshot.

</details>

## 三、入队那一刻发生了什么

一次 `perform_async` 最终是 Redis 里的一个字符串，字段最少五个（Job-Format.md）：

```json
{
  "class": "HardJob",
  "jid": "b4a577edbccf1d805744efa9",
  "args": ["bob", 5],
  "created_at": 1234567890123,
  "enqueued_at": 1234567890123
}
```

`jid` 来自 `SecureRandom.hex(12)`：12 字节、24 个十六进制字符（`lib/sidekiq/job_util.rb:57`），是你在日志和 Web UI 里定位单次执行的钥匙。`created_at` 由 `now_in_millis` 填（`lib/sidekiq/job_util.rb:61`）。8.0 起所有 `*_at` 都是整数毫秒，之前是浮点秒（Job-Format.md "Changes"），自己解析 payload 时会被这一点咬到。

`Sidekiq::Client#push` 只有五步（`lib/sidekiq/client.rb:101-110`）：`normalize_item` 校验并补字段（合并 job class 的 `sidekiq_options`，默认值来自 `{"retry" => true, "queue" => "default"}`，`lib/sidekiq.rb:93-95`；补 `jid`、`created_at`，`class`/`queue` 转字符串，`lib/sidekiq/job_util.rb:43-63`）→ client middleware 链（任一环返回 `nil` 就不入队，`push` 返回 `nil`）→ `verify_json` → `raw_push`（单个 `pipelined` 块，`lib/sidekiq/client.rb:260-267`）→ 返回 `jid`。

`raw_push` 只有两个分支（`lib/sidekiq/client.rb:284-304`）：带 `at` 的 `zadd` 进 `schedule` sorted set；不带 `at` 的 `sadd` 进 `queues` 集合再 `lpush` 到 `queue:<name>`。所以定时作业到点前根本没有 `enqueued_at`，这个字段是真正进队列时才补的（Job-Format.md）。

低层 API 也很直接：`Sidekiq::Client.push("class" => "HardJob", "args" => ["bob", 5])`；批量则用 `Sidekiq::Client.push_bulk("class" => "HardJob", "args" => [["bob", 1], ["bob", 2], ["bob", 3]])`（The-Basics.md:9；Bulk-Queueing.md）。`push_bulk` 省的是网络往返而不是内存：按 `batch_size` 切片、每片一次 `raw_push`，默认 1000，带 `at` 时默认 100（`lib/sidekiq/client.rb:160`），返回 jid 数组，被 middleware 拦掉的位置是 `nil`（`lib/sidekiq/client.rb:180-182`）。`HardJob.perform_bulk` 是它的薄包装（`lib/sidekiq/job.rb:332`），wiki 明说这条路径对 ActiveJob 无效（Bulk-Queueing.md）。

<details markdown="1">
<summary>English</summary>

One `perform_async` ends up as a string in Redis with at least five fields (Job-Format.md):

```json
{
  "class": "HardJob",
  "jid": "b4a577edbccf1d805744efa9",
  "args": ["bob", 5],
  "created_at": 1234567890123,
  "enqueued_at": 1234567890123
}
```

`jid` comes from `SecureRandom.hex(12)` — 12 bytes, 24 hex characters (`lib/sidekiq/job_util.rb:57`) — and is the key for finding one execution in logs and the Web UI; `created_at` is filled by `now_in_millis` (`lib/sidekiq/job_util.rb:61`). Since 8.0 every `*_at` is integer milliseconds instead of float seconds (Job-Format.md, "Changes"), which bites anyone parsing payloads. `Sidekiq::Client#push` has five steps (`lib/sidekiq/client.rb:101-110`): `normalize_item` validates and fills the payload (merging the job class's `sidekiq_options`, whose defaults are `{"retry" => true, "queue" => "default"}`, `lib/sidekiq.rb:93-95`; adding `jid` and `created_at`; stringifying `class`/`queue`, `lib/sidekiq/job_util.rb:43-63`) → client middleware (any link returning `nil` skips the push and `push` returns `nil`) → `verify_json` → `raw_push` in a single `pipelined` block (`lib/sidekiq/client.rb:260-267`) → return the `jid`.

`raw_push` has two branches (`lib/sidekiq/client.rb:284-304`): a job with `at` is `zadd`-ed to the `schedule` sorted set; a job without it is `sadd`-ed into `queues` and `lpush`-ed onto `queue:<name>`. A scheduled job therefore has no `enqueued_at` until it actually lands on a queue (Job-Format.md).

The low-level API is just a Hash: `Sidekiq::Client.push("class" => "HardJob", "args" => ["bob", 5])`, and bulk is `Sidekiq::Client.push_bulk("class" => "HardJob", "args" => [["bob", 1], ["bob", 2], ["bob", 3]])` (The-Basics.md:9; Bulk-Queueing.md). `push_bulk` saves round trips, not memory: it slices by `batch_size`, one `raw_push` per slice, default 1000 and 100 when `at` is set (`lib/sidekiq/client.rb:160`), returning an array of jids with `nil` where middleware stopped a job (`lib/sidekiq/client.rb:180-182`). `HardJob.perform_bulk` wraps it (`lib/sidekiq/job.rb:332`), and the wiki notes it does not work with ActiveJob (Bulk-Queueing.md).

</details>

## 四、跑起来：配置与命令

`config/sidekiq.yml` 是可选的，只在要改并发、命名队列这类选项时才需要（Advanced-Options.md:5-16）：

```yaml
---
:concurrency: 5
production:
  :concurrency: 10
:queues:
  - critical
  - default
  - low
```

环境子段覆盖顶层值；默认位置是 `config/sidekiq.yml`，也会自动找 `sidekiq.yml.erb`（`lib/sidekiq/cli.rb:279`），所以 YAML 里能写 ERB；命令行参数优先于文件（Advanced-Options.md:20）。常用参数见 `lib/sidekiq/cli.rb:352-398`：

```bash
bundle exec sidekiq                                        # 只吃 default 队列
bundle exec sidekiq -C config/sidekiq.yml -c 5 -q default  # 显式配置、5 线程、只跑 default
bundle exec sidekiq -C config/sidekiq.yml -q critical -q default -q low
RAILS_MAX_THREADS=3 bundle exec sidekiq                    # 并发跟随环境变量
```

`-q` 可带权重（`-q critical,3`），`-r` 指 Rails 根目录或要 require 的文件，`-e` 指环境，`-t` 是关闭超时（小于 3 直接报错，`lib/sidekiq/cli.rb:341`），`-g` 打进程标签。容易忽略的一点：不给 `-q`、yml 里也没有 `:queues` 时只处理 `default`（`lib/sidekiq/cli.rb:289`），其他队列的作业会一直排着，看起来像"Sidekiq 不干活"。Web UI 单独挂载，默认没有鉴权：在 `config/routes.rb` 里 `require "sidekiq/web"`，再在 `draw` 块里 `mount Sidekiq::Web => "/sidekiq"`（Getting-Started.md:9-18）。生产环境要在前面加一层，路由 constraint 或 Rack 中间件都行（Monitoring.md:66-104），因为它能重放、删除作业，页面里还有作业参数（开了 `backtrace` 时连错误栈）。

最后是并发与连接池，这里有两个池，别混：`concurrency` 决定一个进程开几个线程，默认 5（Advanced-Options.md:138；`lib/sidekiq/config.rb:15`），wiki 不建议超过 50（Advanced-Options.md:145）；ActiveRecord 的 `pool` 必须至少等于线程数，否则线程排队等连接，表现为"很慢但 CPU 空闲"（Advanced-Options.md:145-152）；Redis 连接 wiki 只给公式 `server_connections = concurrency + redis_reserved`（FAQ.md:216-222），`redis_reserved` 取值 wiki 未说明。Rails 5 之后 `RAILS_MAX_THREADS` 可以同时喂两边，所以最省事的组合是 `pool: <%= ENV['RAILS_MAX_THREADS'] || 10 %>` 配 `RAILS_MAX_THREADS=10 bundle exec sidekiq`。

<details markdown="1">
<summary>English</summary>

`config/sidekiq.yml` is optional, needed only for advanced settings such as concurrency and named queues (Advanced-Options.md:5-16):

```yaml
---
:concurrency: 5
production:
  :concurrency: 10
:queues:
  - critical
  - default
  - low
```

Environment subsections override the top level; the default location is `config/sidekiq.yml` and `sidekiq.yml.erb` is picked up too (`lib/sidekiq/cli.rb:279`), so the YAML can contain ERB; command-line flags beat the file (Advanced-Options.md:20). Common flags are in `lib/sidekiq/cli.rb:352-398`:

```bash
bundle exec sidekiq                                        # 只吃 default 队列
bundle exec sidekiq -C config/sidekiq.yml -c 5 -q default  # 显式配置、5 线程、只跑 default
bundle exec sidekiq -C config/sidekiq.yml -q critical -q default -q low
RAILS_MAX_THREADS=3 bundle exec sidekiq                    # 并发跟随环境变量
```

`-q` takes a weight (`-q critical,3`), `-r` points at a Rails root or a file to require, `-e` sets the environment, `-t` is the shutdown timeout (below 3 it is rejected, `lib/sidekiq/cli.rb:341`), `-g` tags the process. An easy miss: with no `-q` and no `:queues` in the YAML only `default` is processed (`lib/sidekiq/cli.rb:289`), so jobs on other queues sit in Redis and Sidekiq looks idle. The Web UI is mounted separately with no authentication by default: `require "sidekiq/web"` in `config/routes.rb`, then `mount Sidekiq::Web => "/sidekiq"` inside the `draw` block (Getting-Started.md:9-18). In production it needs a layer in front, a routing constraint or Rack middleware (Monitoring.md:66-104), because it can replay and delete jobs and its pages show job arguments (plus backtraces when `backtrace` is on). Finally concurrency versus pools, which are two different things: `concurrency` sets the thread count per process, default 5 (Advanced-Options.md:138; `lib/sidekiq/config.rb:15`), and the wiki advises against going above 50 (Advanced-Options.md:145); ActiveRecord's `pool` must be at least the thread count or threads queue for connections and you see "slow with an idle CPU" (Advanced-Options.md:145-152); for Redis the wiki only gives `server_connections = concurrency + redis_reserved` (FAQ.md:216-222), leaving `redis_reserved` unstated. Since Rails 5, `RAILS_MAX_THREADS` can feed both sides, so the cheapest setup is `pool: <%= ENV['RAILS_MAX_THREADS'] || 10 %>` with `RAILS_MAX_THREADS=10 bundle exec sidekiq`.

</details>

## 五、上线前 checklist

1. **幂等。** 只保证 at-least-once：作业跑完但还没在 Redis 里 ack 时 Redis 挂了，重启后它会再跑（Best-Practices.md:35）。做法：数据库唯一约束或 upsert 兜底；状态机守卫（`UPDATE ... WHERE state = 'pending'`，看影响行数决定是否继续）；把发信、调支付这类外部副作用放最后。重试会带 `retry_count`，所以"第几次"是可读的（Job-Format.md "Retries"）。
2. **retry 与 dead。** 默认 `retry: true`，25 次、约 21 天（`lib/sidekiq/job_retry.rb:73`；Error-Handling.md:15），之后进 dead；dead 默认上限 10 000 个、保留 6 个月（`lib/sidekiq/config.rb:35-36`；Error-Handling.md:101）。两个容易写反的开关：`retry: 0` 是不重试、直接进 dead（还能在 UI 里重放），`retry: false` 是失败就放弃、连 dead 都不进（`lib/sidekiq/job_retry.rb:133`）。
3. **超时。** `timeout` 默认 25 秒（`lib/sidekiq/config.rb:16`）。收到 TERM 后给 25 秒，还在跑的作业被推回队列，等重启再跑一遍——这就是第二次执行的来源（FAQ.md:147-153）。超过 30 秒的作业要么改 Iteration，要么明确接受被重跑。
4. **队列命名。** 队列名是路由，不是优先级魔法：作业进哪个队列由 `sidekiq_options queue:` 或 `set(queue:)` 决定，进程只消费启动参数里列出的队列（Active-Job.md "Queues"）。确认每个队列都有消费者、`retry_queue` 不是黑洞、不要用动态环境值当队列名（除非确实按机器分片，FAQ.md:155-172）。
5. **可观测性。** Web UI 必须鉴权（Monitoring.md:66）；至少要能看到队列延迟、`retry` 与 `dead` 的 size、进程心跳。`/sidekiq` 里的 payload 含作业参数（开了 `backtrace` 时还有错误栈），等于一个只读数据库视图。

<details markdown="1">
<summary>English</summary>

1. **Idempotency.** Only at-least-once is guaranteed: if Redis dies after the job finished but before the ack, it runs again on restart (Best-Practices.md:35). Use a unique constraint or upsert as a backstop, a state-machine guard (`UPDATE ... WHERE state = 'pending'` and branch on the affected rows), and put external side effects last. Retries carry `retry_count`, so the attempt number is readable (Job-Format.md, "Retries").
2. **retry and dead.** The default `retry: true` means 25 attempts over roughly 21 days (`lib/sidekiq/job_retry.rb:73`; Error-Handling.md:15), then the dead set; dead holds 10,000 jobs for 6 months by default (`lib/sidekiq/config.rb:35-36`; Error-Handling.md:101). Two switches that get confused: `retry: 0` means no retries and straight to dead (still replayable from the UI), while `retry: false` gives up on failure and skips dead entirely (`lib/sidekiq/job_retry.rb:133`).
3. **Timeout.** `timeout` defaults to 25 seconds (`lib/sidekiq/config.rb:16`). After TERM you get 25 seconds, then running jobs are pushed back and rerun after restart — the source of the second execution (FAQ.md:147-153). Anything over 30 seconds becomes an Iteration, or you accept the rerun.
4. **Queue naming.** Queue names are routing, not priority magic: the queue comes from `sidekiq_options queue:` or `set(queue:)`, and a process consumes only the queues named at startup (Active-Job.md, "Queues"). Make sure every queue has a consumer, `retry_queue` is not a black hole, and queue names avoid dynamic values unless you really shard by machine (FAQ.md:155-172).
5. **Observability.** The Web UI must be authenticated (Monitoring.md:66); at minimum watch queue latency, the sizes of `retry` and `dead`, and process heartbeats. `/sidekiq` exposes job arguments (and backtraces when `backtrace` is on), which is a read-only view of your database.

</details>

## 六、五个常见误解

**"一个作业只执行一次。"** 不成立，见上一节；at-least-once 是设计选择（Best-Practices.md:35）。

**"参数可以是任意 Ruby 对象。"** 不成立，JSON 只有那七种类型，8.1.8 默认直接 `raise`（`lib/sidekiq/job_util.rb:21-40`）。ActiveJob 的 Global ID 是另一套序列化，只对 ActiveJob 生效，不改变 Sidekiq 的边界。

**"并发越大越好。"** 不成立。wiki 不建议超过 50（Advanced-Options.md:145），而且每加一个线程，数据库连接池和 Redis 连接都要跟着加。

**"Web UI 可以裸奔。"** 不成立。`mount Sidekiq::Web` 没有鉴权，任何能访问该路径的人都能重放、删除、读参数（Monitoring.md:66）。

**"Sidekiq 8 里还能 `include Sidekiq::Worker`。"** 部分成立，但别这么写。`lib/sidekiq/worker.rb` 在 8.1.8 已不存在，只剩兼容别名 `Worker = Job`（`lib/sidekiq/worker_compatibility_alias.rb`），所以 `include Sidekiq::Worker` 不报错、行为与 `Sidekiq::Job` 完全一样。但文档和测试 API 只认后者：测试里用 `Sidekiq::Job.drain_all` 和 `Sidekiq::Job.clear_all`（`lib/sidekiq/test_api.rb:307`、`lib/sidekiq/test_api.rb:302`）。顺手指出一处过时素材：wiki 的 Testing 页仍写 `Sidekiq::Worker.drain_all`（Testing.md:120、134），那是 6.3 之前的写法。

<details markdown="1">
<summary>English</summary>

**"A job runs exactly once."** False, see above; at-least-once is a design choice (Best-Practices.md:35). **"Arguments can be any Ruby object."** False; JSON has seven types and 8.1.8 raises by default (`lib/sidekiq/job_util.rb:21-40`). ActiveJob's Global ID is a separate serialization that applies only to ActiveJob and does not move Sidekiq's boundary. **"More concurrency is always better."** False. The wiki advises against going above 50 (Advanced-Options.md:145), and every extra thread needs database and Redis connections to match. **"The Web UI can be left open."** False. `mount Sidekiq::Web` has no authentication, so anyone who reaches the path can replay, delete and read arguments (Monitoring.md:66). **"Sidekiq 8 still lets you `include Sidekiq::Worker`."** Partly true, but do not write it. `lib/sidekiq/worker.rb` no longer exists in 8.1.8; only the compatibility alias `Worker = Job` remains (`lib/sidekiq/worker_compatibility_alias.rb`), so `include Sidekiq::Worker` works and behaves exactly like `Sidekiq::Job`. Documentation and the test API only know the latter: use `Sidekiq::Job.drain_all` and `Sidekiq::Job.clear_all` in tests (`lib/sidekiq/test_api.rb:307`, `lib/sidekiq/test_api.rb:302`). One stale source: the wiki's Testing page still says `Sidekiq::Worker.drain_all` (Testing.md:120, 134), a pre-6.3 spelling.

</details>

## 要做什么

| 场景 | 动作 | 验证方式 |
| --- | --- | --- |
| 新建后台作业 | `bin/rails generate sidekiq:job hard`，实现 `perform` | 文件落在 `app/sidekiq/hard_job.rb` |
| 传对象进作业 | 改传 `id`，在 `perform` 里 `find` | 传 `Time.now` 应抛 `ArgumentError` |
| 延后执行 | `HardJob.perform_in(300, "bob", 5)` | Web UI 的 Scheduled 页出现该 `jid` |
| 换队列 | `sidekiq_options queue: :critical`，并把 `critical` 写进 `-q` 或 yml | 该队列有消费者、延迟不涨 |
| 调大并发 | 同时改 `-c`、`RAILS_MAX_THREADS`、`database.yml` 的 `pool` | 三处数字一致 |
| 上线前核对 | 按第五节五项逐条过 | 每项有对应代码或配置 |
| 测试清队列 | `Sidekiq::Job.clear_all`（清空）或 `.drain_all`（立即执行） | 测试之间不串作业 |

<details markdown="1">
<summary>English</summary>

| Case | Action | How to verify |
| --- | --- | --- |
| Add a job | `bin/rails generate sidekiq:job hard`, implement `perform` | file lands at `app/sidekiq/hard_job.rb` |
| Pass an object | pass the `id` and `find` it in `perform` | `Time.now` must raise `ArgumentError` |
| Delay a job | `HardJob.perform_in(300, "bob", 5)` | that `jid` appears on the Scheduled page |
| Another queue | `sidekiq_options queue: :critical` plus `-q` or a yml entry | the queue has a consumer and flat latency |
| Raise concurrency | change `-c`, `RAILS_MAX_THREADS` and `database.yml` `pool` together | all three numbers match |
| Pre-launch review | walk the five items in section five | each has code or config behind it |
| Clean up in tests | `Sidekiq::Job.clear_all` (drop) or `.drain_all` (run now) | jobs do not leak between tests |

</details>

## 参考

- [Getting Started](https://github.com/sidekiq/sidekiq/wiki/Getting-Started)、[The Basics](https://github.com/sidekiq/sidekiq/wiki/The-Basics)、[Best Practices](https://github.com/sidekiq/sidekiq/wiki/Best-Practices)、[Job Format](https://github.com/sidekiq/sidekiq/wiki/Job-Format)、[Active Job](https://github.com/sidekiq/sidekiq/wiki/Active-Job)、[Advanced Options](https://github.com/sidekiq/sidekiq/wiki/Advanced-Options)、[Error Handling](https://github.com/sidekiq/sidekiq/wiki/Error-Handling)、[Monitoring](https://github.com/sidekiq/sidekiq/wiki/Monitoring)、[FAQ](https://github.com/sidekiq/sidekiq/wiki/FAQ)、[Bulk Queueing](https://github.com/sidekiq/sidekiq/wiki/Bulk-Queueing)、[Testing](https://github.com/sidekiq/sidekiq/wiki/Testing)，访问 2026-12-08（wiki commit `28cef14`）。
- 源码：`gem unpack sidekiq -v 8.1.8`，本机解包在 `/tmp/sidekiq-8.1.8/lib/sidekiq/`，正文行号以 8.1.8 为准。
- Rails 侧对照：`activejob 8.1.3`（async / inline adapter 与 railtie 的默认值）。
- 版本要求：Redis 7.0+ / Valkey 7.2+ / Dragonfly 1.27+，Ruby MRI 3.2+ 或 JRuby 9.4+，Rails 与 ActiveJob 7.0+（`README.md:17-20`）。

<details markdown="1">
<summary>English</summary>

- [Getting Started](https://github.com/sidekiq/sidekiq/wiki/Getting-Started), [The Basics](https://github.com/sidekiq/sidekiq/wiki/The-Basics), [Best Practices](https://github.com/sidekiq/sidekiq/wiki/Best-Practices), [Job Format](https://github.com/sidekiq/sidekiq/wiki/Job-Format), [Active Job](https://github.com/sidekiq/sidekiq/wiki/Active-Job), [Advanced Options](https://github.com/sidekiq/sidekiq/wiki/Advanced-Options), [Error Handling](https://github.com/sidekiq/sidekiq/wiki/Error-Handling), [Monitoring](https://github.com/sidekiq/sidekiq/wiki/Monitoring), [FAQ](https://github.com/sidekiq/sidekiq/wiki/FAQ), [Bulk Queueing](https://github.com/sidekiq/sidekiq/wiki/Bulk-Queueing), [Testing](https://github.com/sidekiq/sidekiq/wiki/Testing), accessed 2026-12-08 (wiki commit `28cef14`).
- Source: `gem unpack sidekiq -v 8.1.8`, unpacked at `/tmp/sidekiq-8.1.8/lib/sidekiq/`; line numbers refer to 8.1.8. Rails side: `activejob 8.1.3` (async / inline adapters and the railtie default).
- Requirements: Redis 7.0+ / Valkey 7.2+ / Dragonfly 1.27+, Ruby MRI 3.2+ or JRuby 9.4+, Rails and Active Job 7.0+ (`README.md:17-20`).

</details>

<!-- source-index:begin -->

## 源码索引

对照版本：[`sidekiq/sidekiq@v8.1.8`](https://github.com/sidekiq/sidekiq/tree/v8.1.8)（sidekiq 8.1.8）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `lib/sidekiq/job_util.rb` | L21-L40、L43-L63、L57、L61、L100-L101 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/job_util.rb#L21-L40) |
| `lib/sidekiq/config.rb` | L15、L15-L36、L16、L19、L35-L36 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/config.rb#L15) |
| `README.md` | L10-L11、L17-L20 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/README.md#L10-L11) |
| `lib/generators/sidekiq/job_generator.rb` | L19、L24-L30、L67 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/generators/sidekiq/job_generator.rb#L19) |
| `lib/sidekiq.rb` | L85、L93-L95 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq.rb#L85) |
| `lib/sidekiq/client.rb` | L101-L110、L160、L180-L182、L260-L267、L284-L304 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/client.rb#L101-L110) |
| `lib/sidekiq/job.rb` | L332 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/job.rb#L332) |
| `lib/sidekiq/cli.rb` | L279、L289、L341、L352-L398 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/cli.rb#L279) |
| `lib/sidekiq/job_retry.rb` | L73、L133 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/job_retry.rb#L73) |
| `lib/sidekiq/test_api.rb` | L302、L307 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/test_api.rb#L302) |

<!-- source-index:end -->
