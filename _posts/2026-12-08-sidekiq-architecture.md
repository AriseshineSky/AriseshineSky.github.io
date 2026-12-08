---
title: "Sidekiq 架构：client / Redis / server 三段落到了哪些类上"
date: 2026-12-08 21:00:00 +0800
categories: [sidekiq, internals]
tags: [sidekiq, ruby, architecture, redis, concurrency]
description: >-
  一条作业从 `perform_async` 到 `perform` 穿过哪些对象：Client 的五步入队、CLI→Config→Launcher→
  Manager→Processor 的启动顺序、BasicFetch 的 BRPOP、Processor 的 ack 时机，以及 7.0 起的 Capsule。钉 8.1.8。
---

> 本栏目第 2 篇 · 素材：[The Basics](https://github.com/sidekiq/sidekiq/wiki/The-Basics)、[Job Lifecycle](https://github.com/sidekiq/sidekiq/wiki/Job-Lifecycle)、[Scaling](https://github.com/sidekiq/sidekiq/wiki/Scaling)，Sidekiq wiki（访问日期 2026-12-08，wiki commit `28cef14`）。
> 专栏导航：[Sidekiq 从入门到精通](/learning/sidekiq/)。

wiki 把 Sidekiq 讲成三段：client、Redis、server（The Basics）。这段话能背下来，但它没说清"段"落在哪个类上：
`perform_async` 之后是谁在动、`bundle exec sidekiq` 之后谁先醒、作业失败时是哪一行决定它进 retry 而不是 dead。
这些只能读源码，所以本文按 8.1.8 的实际代码走一遍：client 侧五个动作、server 启动的六层调用、
`BasicFetch` 那一条 `BRPOP`、`Processor#process` 里 `ack` 在什么位置置真，以及 7.0 就引入、
Capsule 是 7.0 引入的（8.0.9 起 `Sidekiq::Process` 才暴露它的数据）。行号以本机 `gem unpack sidekiq-8.1.8` 为准。

## TL;DR

- 三条数据流：client 只做 `LPUSH queue:<name>`（`client.rb:301`），server 只做 `BRPOP`（`fetch.rb:48`），心跳每 10 秒 `SADD processes` 并 `HSET <identity>`（`launcher.rb:87`、`176`、`178`）。
- `Client#push` 五步：`normalize_item` → client middleware → `verify_json` → `raw_push` → 返回 `jid`（`client.rb:101`）；只有 `raw_push` 碰 Redis，且是一次 pipeline（`client.rb:260`）。
- 启动顺序：`CLI#run` 先 `parse` 建好 Config 与默认 capsule，再 `Launcher#run` → 每 capsule 一个 `Manager` → `Manager` 造 `concurrency` 个 `Processor`（`cli.rb:42`、`122`、`launcher.rb:28`、`manager.rb:34`）。
- 空闲进程不轮询：`BRPOP` 在 Redis 侧阻塞 2 秒（`fetch.rb:13`、`48`）；轮询只发生在 schedule/retry 集合上，间隔随进程数放大（`scheduled.rb:129`、`182`）。
- `ack` 仅在 `dispatch` 与 server middleware 正常返回后置真（`processor.rb:196`），retry 的 `ZADD` 已成功时也置真（`processor.rb:206`–`209`），`Shutdown` 与未知异常不置真，靠 `Manager#hard_shutdown` 推回（`manager.rb:107`）。

<details markdown="1">
<summary>English</summary>

- Three data flows: the client only does `LPUSH queue:<name>` (`client.rb:301`), the server only does `BRPOP` (`fetch.rb:48`), and the heartbeat does `SADD processes` plus `HSET <identity>` every 10 seconds (`launcher.rb:87`, `176`, `178`).
- `Client#push` has five steps: `normalize_item`, client middleware, `verify_json`, `raw_push`, return the `jid` (`client.rb:101`). Only `raw_push` touches Redis, in a single pipeline (`client.rb:260`).
- Boot order: `CLI#run` calls `parse` to build the Config and default capsule, then `Launcher#run`, one `Manager` per capsule, and `concurrency` Processors per `Manager` (`cli.rb:42`, `122`, `launcher.rb:28`, `manager.rb:34`).
- Idle processes do not poll: `BRPOP` blocks inside Redis for 2 seconds (`fetch.rb:13`, `48`). Polling only covers the scheduled/retry sets, scaled by process count (`scheduled.rb:129`, `182`).
- `ack` becomes true only after `dispatch` and the server middleware chain return (`processor.rb:196`), and also once the retry `ZADD` succeeded (`processor.rb:206`–`209`). `Shutdown` and unexpected exceptions leave it false; `Manager#hard_shutdown` pushes those jobs back (`manager.rb:107`).

</details>

## 一、三条数据流

两端没有"作业对象"在传递：client 把 Hash 序列化成 JSON 字符串塞进 list，server 把它当字符串取出再解析（`client.rb:294`、`processor.rb:174`）。三条流互不重叠：

```
client process (puma / rake)          server process (bundle exec sidekiq)
+--------------------------+          +----------------------------------------+
| MyJob.perform_async      |          | CLI#run -> Launcher#run                |
|  -> Client#push (5 steps)|          |   heartbeat thread (every 10s)         |
|  -> verify_json          |          |   Scheduled::Poller                    |
|  -> atomic_push          |          |   Manager#start (per capsule)          |
+------------+-------------+          |     Processor x concurrency            |
             |                        +-------------------+--------------------+
             | (1) enqueue                                | (2) fetch
             | LPUSH queue:<name>                         | BRPOP queue:<name>
             v                                            v
+------------------------------ Redis -----------------------------------+
| list queue:<name>  zset schedule/retry/dead  set queues, processes     |
| hash <identity>:work  string stat:processed / stat:failed              |
+------------------------------------------------------------------------+
                                    ^
             (3) heartbeat: SADD processes + HSET <identity>, every 10s
```

- **(1) enqueue**：`perform_async` 把参数并进 `@opts` 再调 `client_push`（`job.rb:196`、`369`），最终落在 `Client#push`。
- **(2) fetch**：`Processor` 线程调 `capsule.fetcher.retrieve_work`（`processor.rb:93`），`BasicFetch` 换成一条 `BRPOP`。
- **(3) heartbeat**：`Launcher` 每 10 秒 `beat` 一次（`launcher.rb:87`–`93`），写 busy 状态、进程身份、RSS 并 `RPOP` 信号列表（`launcher.rb:174`–`188`）。注意 `Sidekiq.redis` 取的是当前线程绑定的 capsule 的池，不是全局池（`sidekiq.rb:77`、`config.rb:167`）。

<details markdown="1">
<summary>English</summary>

No "job object" crosses the boundary: the client serializes a Hash into a JSON string and pushes it onto a list; the server pulls the string and parses it (`client.rb:294`, `processor.rb:174`). Three flows, no overlap:

```
client process (puma / rake)          server process (bundle exec sidekiq)
+--------------------------+          +----------------------------------------+
| MyJob.perform_async      |          | CLI#run -> Launcher#run                |
|  -> Client#push (5 steps)|          |   heartbeat thread (every 10s)         |
|  -> verify_json          |          |   Scheduled::Poller                    |
|  -> atomic_push          |          |   Manager#start (per capsule)          |
+------------+-------------+          |     Processor x concurrency            |
             |                        +-------------------+--------------------+
             | (1) enqueue                                | (2) fetch
             | LPUSH queue:<name>                         | BRPOP queue:<name>
             v                                            v
+------------------------------ Redis -----------------------------------+
| list queue:<name>  zset schedule/retry/dead  set queues, processes     |
| hash <identity>:work  string stat:processed / stat:failed              |
+------------------------------------------------------------------------+
                                    ^
             (3) heartbeat: SADD processes + HSET <identity>, every 10s
```

- **(1) enqueue**: `perform_async` merges args into `@opts` and calls `client_push` (`job.rb:196`, `369`), ending in `Client#push`.
- **(2) fetch**: a `Processor` thread calls `capsule.fetcher.retrieve_work` (`processor.rb:93`); `BasicFetch` turns that into one `BRPOP`.
- **(3) heartbeat**: `Launcher` calls `beat` every 10 seconds (`launcher.rb:87`–`93`), writing busy state, identity and RSS, and `RPOP`-ing the signal list (`launcher.rb:174`–`188`). `Sidekiq.redis` resolves to the current thread's capsule pool, not a global one (`sidekiq.rb:77`, `config.rb:167`).

</details>

## 二、client 侧：五步、一次 pipeline

`Client#push` 十一行，五件事一件不少（`client.rb:101`–`111`）：

```ruby
def push(item)
  normed = normalize_item(item)                     # 1
  payload = middleware.invoke(item["class"], normed, normed["queue"], @redis_pool) do
    normed                                          # 2
  end
  if payload
    verify_json(payload)                            # 3
    raw_push([payload])                             # 4
    payload["jid"]                                  # 5
  end
end
```

**1 `normalize_item`**（`job_util.rb:43`）：`validate` 检查 `class`/`args`/`at` 的类型（`job_util.rb:12`），合并作业类的默认 `sidekiq_options`（`job_util.rb:48`），拒绝空队列名（`job_util.rb:52`），补 `jid = SecureRandom.hex(12)`（`job_util.rb:57`），`class`/`queue` 转 String（`job_util.rb:58`），最后写 `created_at`——8.0 后是**整数毫秒**（`job_util.rb:61`、`65`）。

**2 client middleware**（`client.rb:103`）：拿到未序列化的 Hash，可加字段，也可不 `yield` 直接丢弃，此时 `push` 返回 `nil`（`client.rb:106`）。wiki Middleware 页同此说法。

**3 `verify_json`**（`job_util.rb:21`）：递归类型表（`job_util.rb:80`–`111`）拦下 `Date`、`Time`、Symbol、AR 对象，`Float::INFINITY` 也算不安全（`job_util.rb:82`）。默认 `:raise`（`config.rb:19`），报错信息给出开关 `Sidekiq.strict_args!(false)`（`job_util.rb:31`）；6.x 是静默转字符串，7.0 才改成默认报错。

**4 `raw_push`**（`client.rb:260`）才是 I/O：`pool.with` 里 `conn.pipelined { atomic_push }`。`atomic_push` 按有没有 `at` 分两支（`client.rb:284`）：有 `at` 就 `ZADD schedule`，序列化前删掉 `at`/`enqueued_at`（`client.rb:285`–`291`）；没有 `at` 就先取一次毫秒时间戳，按队列分组，`SADD queues` 再逐队列 `LPUSH queue:<name>`（`client.rb:292`–`304`）。所以一次入队是一条 pipeline 里的 1 个 SADD + 1 个 LPUSH，没有 `MULTI`；`raw_push` 还带 failover，命中 `READONLY`/`NOREPLICAS`/`UNBLOCKED` 时关连接重试一次（`client.rb:267`–`276`）。

**5** 返回 `payload["jid"]`（`client.rb:109`）。**`push_bulk`** 复用同一条路，只是切片后逐片 pipeline（`client.rb:165`、`175`）：切片 1000，带 `at` 时降到 100（`client.rb:161`）；`spread_interval` 把批次 `at` 随机摊开，下限 5 秒（`client.rb:154`），与 `at` 互斥（`client.rb:150`）。

<details markdown="1">
<summary>English</summary>

`Client#push` is eleven lines doing five things (`client.rb:101`–`111`):

```ruby
def push(item)
  normed = normalize_item(item)                     # 1
  payload = middleware.invoke(item["class"], normed, normed["queue"], @redis_pool) do
    normed                                          # 2
  end
  if payload
    verify_json(payload)                            # 3
    raw_push([payload])                             # 4
    payload["jid"]                                  # 5
  end
end
```

**1 `normalize_item`** (`job_util.rb:43`): `validate` checks the types of `class`/`args`/`at` (`job_util.rb:12`), merges the job class's default `sidekiq_options` (`job_util.rb:48`), rejects an empty queue (`job_util.rb:52`), adds `jid = SecureRandom.hex(12)` (`job_util.rb:57`), stringifies `class`/`queue` (`job_util.rb:58`), and writes `created_at` as **integer milliseconds** since 8.0 (`job_util.rb:61`, `65`).

**2 client middleware** (`client.rb:103`): it sees the un-serialized Hash, may add fields, and may drop the job by not yielding, in which case `push` returns `nil` (`client.rb:106`). The wiki's Middleware page agrees.

**3 `verify_json`** (`job_util.rb:21`): a recursive type table (`job_util.rb:80`–`111`) rejects `Date`, `Time`, Symbol, AR objects, and `Float::INFINITY` (`job_util.rb:82`). The default is `:raise` (`config.rb:19`) and the message names `Sidekiq.strict_args!(false)` (`job_util.rb:31`); 6.x silently stringified, 7.0 made raising the default.

**4 `raw_push`** (`client.rb:260`) is the I/O: `pool.with` around `conn.pipelined { atomic_push }`. `atomic_push` branches on `at` (`client.rb:284`): with `at`, `ZADD schedule` after stripping `at`/`enqueued_at` (`client.rb:285`–`291`); without it, one millisecond timestamp, grouping by queue, `SADD queues`, then `LPUSH queue:<name>` per queue (`client.rb:292`–`304`). One enqueue is one pipeline with one SADD and one LPUSH, no `MULTI`. `raw_push` also carries failover: on `READONLY`/`NOREPLICAS`/`UNBLOCKED` it closes and retries once (`client.rb:267`–`276`).

**5** returns `payload["jid"]` (`client.rb:109`). **`push_bulk`** reuses the path, slicing and pipelining per slice (`client.rb:165`, `175`): slice 1000, or 100 with `at` (`client.rb:161`); `spread_interval` spreads `at` values randomly, floored at 5 seconds (`client.rb:154`), and is mutually exclusive with `at` (`client.rb:150`).

</details>

## 三、server 启动顺序：从 CLI 到第 N 个线程

`bundle exec sidekiq` 进 `Sidekiq::CLI`，`run` 在一个方法里做完了配置、校验、起线程（`cli.rb:42`）：

| 顺序 | 位置 | 做的事 |
| --- | --- | --- |
| 1 | `CLI#parse`（`cli.rb:23`） | 读 YAML（`-C`）、合并 CLI 选项：`-c` 设并发（`cli.rb:353`），`-q` 设队列与权重（`cli.rb:365`），`RAILS_MAX_THREADS` 仅在无 `-c` 时生效（`cli.rb:290`） |
| 2 | `cli.rb:294` | 写进**默认 capsule**：`default_capsule.queues=` / `.concurrency=`；YAML 的 `:capsules:` 段逐个 `config.capsule(name)`（`cli.rb:301`） |
| 3 | `cli.rb:50`–`68` | 注册 `INT/TERM/TSTP/TTIN/INFO` trap，写进 pipe 由主线程读（`cli.rb:127`） |
| 4 | `cli.rb:76`–`97` | 取 Redis `INFO`：版本 ≥ 7.0.0，`maxmemory_policy` 非 `noeviction` 告警，每个 capsule 池大小 ≥ 并发 |
| 5 | `cli.rb:109` | `fire_event(:startup)`，此后才真正多线程；随后 `Launcher.new(@config)`（`cli.rb:122`） |

`Launcher#initialize` 给每个 capsule 造一个 `Manager`（`launcher.rb:28`），再造一个 `Scheduled::Poller`（`launcher.rb:31`）。`Launcher#run` 四行，顺序不能换（`launcher.rb:38`–`44`）：

1. `Sidekiq.freeze!`（`launcher.rb:40`）：冻结配置，此后 `configure_server` 的块不再执行。
2. `safe_thread("heartbeat", ...)`（`launcher.rb:41`）：心跳线程先起。
3. `@poller.start`（`launcher.rb:42`）：调度轮询开跑。
4. `@managers.each(&:start)`（`launcher.rb:43`）：每个 capsule 的 Processor 线程最后起。

`freeze!` 先于线程：冻结后 `configure_server` 的块不再执行、`@config_blocks` 被丢弃（`sidekiq.rb:114`–`117`），运行期改不了配置。心跳先于 Processor，是为了进程上线即可见于 Web UI、空闲时也能收信号；它每 10 秒一轮（`launcher.rb:87`），`beat` 只改进程标题（`launcher.rb:97`），写入在 `heartbeat`：`unlink` + `hset <identity>:work`（`launcher.rb:157`–`167`），`sadd processes` + `hset <identity> info/concurrency/busy/beat/rtt_us/quiet/rss` 加 `expire 60`（`launcher.rb:174`–`185`），最后 `rpop <identity>-signals`，拿到信号就 `Process.kill` 自己（`launcher.rb:186`、`194`）。`TSTP` 几秒内生效就是因为 trap 只写 Redis，由心跳取回。

"并发"只在 `Manager#initialize` 落地（`manager.rb:26`–`37`）：`@count = capsule.concurrency`，然后 `@count.times { @workers << Processor.new(...) }`。`Processor` 对象构造时就建好，线程在 `Manager#start` 才起（`manager.rb:39`、`processor.rb:68`）。

<details markdown="1">
<summary>English</summary>

`bundle exec sidekiq` enters `Sidekiq::CLI`, whose `run` does configuration, validation and thread startup in one method (`cli.rb:42`):

| Order | Location | What happens |
| --- | --- | --- |
| 1 | `CLI#parse` (`cli.rb:23`) | Reads YAML (`-C`), merges CLI options: `-c` sets concurrency (`cli.rb:353`), `-q` sets queues and weights (`cli.rb:365`), `RAILS_MAX_THREADS` only without `-c` (`cli.rb:290`) |
| 2 | `cli.rb:294` | Writes the **default capsule**: `default_capsule.queues=` / `.concurrency=`; each YAML `:capsules:` entry becomes `config.capsule(name)` (`cli.rb:301`) |
| 3 | `cli.rb:50`–`68` | Traps `INT/TERM/TSTP/TTIN/INFO` into a pipe read by the main thread (`cli.rb:127`) |
| 4 | `cli.rb:76`–`97` | Redis `INFO`: version ≥ 7.0.0, warn on `maxmemory_policy` other than `noeviction`, per-capsule pool size ≥ concurrency |
| 5 | `cli.rb:109` | `fire_event(:startup)`, only now multi-threaded; then `Launcher.new(@config)` (`cli.rb:122`) |

`Launcher#initialize` builds one `Manager` per capsule (`launcher.rb:28`) and one `Scheduled::Poller` (`launcher.rb:31`). `Launcher#run` is four lines whose order matters (`launcher.rb:38`–`44`):

1. `Sidekiq.freeze!` (`launcher.rb:40`): configuration is frozen; `configure_server` blocks stop running.
2. `safe_thread("heartbeat", ...)` (`launcher.rb:41`): the heartbeat thread starts first.
3. `@poller.start` (`launcher.rb:42`): schedule/retry polling begins.
4. `@managers.each(&:start)` (`launcher.rb:43`): the Processor threads start last.

`freeze!` precedes the threads: afterwards `configure_server` blocks stop running and `@config_blocks` is dropped (`sidekiq.rb:114`–`117`), so runtime reconfiguration is impossible. The heartbeat starts before the Processors so the process is visible in the Web UI immediately and can take signals while idle; it loops every 10 seconds (`launcher.rb:87`), `beat` only rewrites the process title (`launcher.rb:97`), and `heartbeat` does the writes: `unlink` + `hset <identity>:work` (`launcher.rb:157`–`167`), `sadd processes` + `hset <identity> info/concurrency/busy/beat/rtt_us/quiet/rss` with `expire 60` (`launcher.rb:174`–`185`), then `rpop <identity>-signals` and `Process.kill` itself (`launcher.rb:186`, `194`). `TSTP` lands within seconds because the trap only writes Redis and the heartbeat picks it up.

Concurrency becomes real only in `Manager#initialize` (`manager.rb:26`–`37`): `@count = capsule.concurrency`, then `@count.times { @workers << Processor.new(...) }`. The `Processor` objects are constructed immediately but their threads start in `Manager#start` (`manager.rb:39`, `processor.rb:68`).

</details>

## 四、fetch：一条 BRPOP，没有轮询

`Capsule#fetcher` 是唯一入口，默认 `BasicFetch`，允许 `config[:fetch_class]` 替换、`config[:fetch_setup]` 二次配置（`capsule.rb:45`–`51`）。接口只有三个方法：`retrieve_work`、`bulk_requeue`、可选 `setup`。取活的全部实现是（`fetch.rb:39`–`50`）：

```ruby
queue, job = redis { |conn| conn.blocking_call(TIMEOUT, "brpop", *qs, TIMEOUT) }
UnitOfWork.new(queue, job, config) if queue
```

`TIMEOUT = 2`（`fetch.rb:13`），注释写明用途：每几秒醒一次看进程是否在关停（`fetch.rb:11`）。所以空闲进程的成本是"每线程每 2 秒一条 `BRPOP`"，且这条命令阻塞在 Redis 侧，不占 Ruby 的 CPU。

队列顺序每轮由 `queues_cmd` 重算（`fetch.rb:79`–`87`）：strict 直接返回固定数组，其余 `shuffle` 后 `uniq`。权重不在命令里，而是构造时按权重把队列名重复进 `@queues`（`capsule.rb:67`–`69`），再靠 shuffle 前置——即 wiki Reliability 页"weighted random"描述的采样行为。

`UnitOfWork#acknowledge` 是空方法（`fetch.rb:16`），这一行就是 at-least-once 的来源：`BRPOP` 取走即删除，此后崩溃则作业在 Redis 里已不存在。`requeue` 是 `RPUSH` 回原队列（`fetch.rb:24`），`bulk_requeue` 按队列分组一次 pipeline 推回（`fetch.rb:52`–`72`）。

`poll_interval_average` 与取队列无关，管的是"谁去把 `schedule`/`retry` 里到期的作业搬进队列"。`Scheduled::Poller` 每轮先算间隔（`scheduled.rb:129`）：有配置用配置，否则 `进程数 × average_scheduled_poll_interval`，后者默认 5 秒（`scheduled.rb:175`、`182`；`config.rb:18`）；进程数少于 10 时睡眠在平均值 ±50%（`scheduled.rb:152`–`154`），10 个以上取 `0..2×平均值`（`scheduled.rb:158`）；启动还额外等 `INITIAL_WAIT = 10` 秒（`scheduled.rb:74`、`223`）。30 个进程时平均每 150 秒才有一个进程去看一次 `schedule`，不会出现"每进程每秒轮询 Redis"。

<details markdown="1">
<summary>English</summary>

`Capsule#fetcher` is the single entry point: `BasicFetch` by default, replaceable via `config[:fetch_class]` and tunable via `config[:fetch_setup]` (`capsule.rb:45`–`51`). The interface has three methods: `retrieve_work`, `bulk_requeue`, optional `setup`. Fetching is exactly (`fetch.rb:39`–`50`):

```ruby
queue, job = redis { |conn| conn.blocking_call(TIMEOUT, "brpop", *qs, TIMEOUT) }
UnitOfWork.new(queue, job, config) if queue
```

`TIMEOUT = 2` (`fetch.rb:13`); the comment states the purpose: wake every few seconds to see whether the process is shutting down (`fetch.rb:11`). An idle process therefore costs one `BRPOP` per thread per 2 seconds, blocking inside Redis rather than burning CPU.

Queue order is recomputed each round by `queues_cmd` (`fetch.rb:79`–`87`): strict returns the fixed array, others `shuffle` then `uniq`. Weights are not in the command: queue names are repeated into `@queues` by weight at construction (`capsule.rb:67`–`69`) and shuffling puts heavy queues first, which is the sampling behaviour the wiki's Reliability page calls "weighted random".

`UnitOfWork#acknowledge` is empty (`fetch.rb:16`), and that line is the origin of at-least-once: `BRPOP` removes the job, so a later crash loses it from Redis. `requeue` is an `RPUSH` back to the queue (`fetch.rb:24`), and `bulk_requeue` groups by queue and pushes back in one pipeline (`fetch.rb:52`–`72`).

`poll_interval_average` has nothing to do with fetching; it decides which process moves due jobs out of `schedule`/`retry`. `Scheduled::Poller` computes the interval each round (`scheduled.rb:129`): an explicit setting wins, otherwise `process_count × average_scheduled_poll_interval`, defaulting to 5 seconds (`scheduled.rb:175`, `182`; `config.rb:18`); under 10 processes the sleep is ±50% of the average (`scheduled.rb:152`–`154`), at 10+ it is `0..2 × average` (`scheduled.rb:158`); startup adds `INITIAL_WAIT = 10` seconds (`scheduled.rb:74`, `223`). With 30 processes one check happens every 150 seconds on average, not per process per second.

</details>

## 五、Processor 执行一个作业：ack 在哪一行置真

`process_one` 五行（`processor.rb:86`–`90`）：`fetch` 然后 `process`；取到作业时若已 `@done`，它 `requeue` 并返回 `nil`（`processor.rb:104`–`112`）。`process` 是最值得读的方法（`processor.rb:167`–`225`）：先解析 JSON，失败是一条特殊路径（`ZADD dead`、裁剪 dead 集合、照样 `acknowledge`，`processor.rb:173`–`186`），然后：

```ruby
ack = false
Thread.handle_interrupt(IGNORE_SHUTDOWN_INTERRUPTS) do
  Thread.handle_interrupt(ALLOW_SHUTDOWN_INTERRUPTS) do
    dispatch(job_hash, queue, jobstr) do |instance|
      config.server_middleware.invoke(instance, job_hash, queue) do
        execute_job(instance, job_hash["args"])
      end
    end
    ack = true
  rescue Sidekiq::JobRetry::Handled   # retry 已落库 → ack，随后重新抛出
    ack = true
    ...
  rescue Sidekiq::Shutdown            # 不 ack，由 hard_shutdown 推回
  end
ensure
  uow.acknowledge if ack
end
```

两层 `Thread.handle_interrupt` 是为关停：执行期间 `Shutdown` 被推迟到 `dispatch` 返回后抛出，抛出时 `ack` 仍是 `false`（`processor.rb:189`–`200`）。`dispatch` 是六层嵌套 yield：job logger → retry 全局兜底 → stats → profiler → Rails reloader → 实例化（`processor.rb:137`–`153`）。实例化三行值得单记：`Object.const_get`、`klass.new`、`instance.jid = job_hash["jid"]`（`processor.rb:147`–`149`），所以实例每次新建，实例变量不跨作业保留。server middleware 在 `processor.rb:192`，`perform` 在 `execute_job` 里就一行 `instance.perform(*cloned_args)`（`processor.rb:228`）。注意 `BasicFetch` 的 `acknowledge` 是空方法（`fetch.rb:16`），所以这个 `ack` 对内置 fetch 只是记账；真正靠它决定"作业还在不在 Redis"的是 Pro 换掉 fetch 之后。

失败分支的关键是"谁已经把作业写回去了"：`JobRetry#local` 捕获后调 `process_retry`（`job_retry.rb:148`），后者填 `retry_count`、`failed_at`/`retried_at`、`error_class`、`error_message`（`job_retry.rb:156`–`176`），再 `ZADD retry`，score 为 `now + delay + jitter`（`job_retry.rb:203`–`206`）。只有这步成功，`JobRetry::Handled` 才冒到 `process` 并置 `ack = true`（`processor.rb:206`–`209`）——retry 已落库，原 list 条目可以删。超过 25 次（`job_retry.rb:73`）转 `ZADD dead`（`job_retry.rb:290`）。`Shutdown` 与 retry 子系统之外的异常故意不 ack（`processor.rb:197`、`213`），由 `Manager#hard_shutdown` 的 `bulk_requeue` 兜底（`manager.rb:101`–`107`）；注释那句 "it is worse to lose a job than to run it twice" 就是取舍声明（`manager.rb:103`–`106`）。

`stats` 维护 `WORK_STATE`（Busy 页）、`PROCESSED`、`FAILURE`（`processor.rb:285`–`299`），只在内存累加，由心跳的 `flush_stats` 写入 `stat:processed`/`stat:failed`（`launcher.rb:118`–`139`）；崩溃最多丢 10 秒计数，与"作业不丢"是两件事。

<details markdown="1">
<summary>English</summary>

`process_one` is five lines (`processor.rb:86`–`90`): `fetch`, then `process`; if a job arrives when the processor is already `@done`, it is requeued and `nil` is returned (`processor.rb:104`–`112`). `process` is the method to read (`processor.rb:167`–`225`): JSON is parsed first, and a parse failure is special (`ZADD dead`, trim the dead set, still `acknowledge`, `processor.rb:173`–`186`). Then:

```ruby
ack = false
Thread.handle_interrupt(IGNORE_SHUTDOWN_INTERRUPTS) do
  Thread.handle_interrupt(ALLOW_SHUTDOWN_INTERRUPTS) do
    dispatch(job_hash, queue, jobstr) do |instance|
      config.server_middleware.invoke(instance, job_hash, queue) do
        execute_job(instance, job_hash["args"])
      end
    end
    ack = true
  rescue Sidekiq::JobRetry::Handled   # retry stored -> ack, then re-raise
    ack = true
    ...
  rescue Sidekiq::Shutdown            # no ack; hard_shutdown requeues
  end
ensure
  uow.acknowledge if ack
end
```

The two `Thread.handle_interrupt` layers are for shutdown: `Shutdown` is deferred until `dispatch` returns, and at that point `ack` is still `false` (`processor.rb:189`–`200`). `dispatch` is six nested yields: job logger, global retry wrapper, stats, profiler, Rails reloader, instantiation (`processor.rb:137`–`153`). Instantiation is three lines worth memorising: `Object.const_get`, `klass.new`, `instance.jid = job_hash["jid"]` (`processor.rb:147`–`149`), so instances are fresh per execution and no state survives. Server middleware runs at `processor.rb:192`, and `perform` is one line in `execute_job`: `instance.perform(*cloned_args)` (`processor.rb:228`). Note that `BasicFetch`'s `acknowledge` is empty (`fetch.rb:16`), so for the built-in fetch this `ack` is bookkeeping; it decides whether the job is still in Redis only once Pro replaces the fetch strategy.

The failure branch hinges on who already wrote the job back: `JobRetry#local` rescues and calls `process_retry` (`job_retry.rb:148`), which fills `retry_count`, `failed_at`/`retried_at`, `error_class`, `error_message` (`job_retry.rb:156`–`176`), then `ZADD retry` with score `now + delay + jitter` (`job_retry.rb:203`–`206`). Only after that succeeds does `JobRetry::Handled` reach `process` and set `ack = true` (`processor.rb:206`–`209`): the retry is stored, so the list entry can go. Past 25 attempts (`job_retry.rb:73`) the job goes to `ZADD dead` (`job_retry.rb:290`). `Shutdown` and exceptions escaping the retry subsystem deliberately skip the ack (`processor.rb:197`, `213`) and rely on `Manager#hard_shutdown`'s `bulk_requeue` (`manager.rb:101`–`107`); the comment "it is worse to lose a job than to run it twice" is the trade-off in code (`manager.rb:103`–`106`).

`stats` maintains `WORK_STATE` (the Busy page), `PROCESSED` and `FAILURE` (`processor.rb:285`–`299`), in memory only, flushed by the heartbeat into `stat:processed`/`stat:failed` (`launcher.rb:118`–`139`). A crash loses at most 10 seconds of counts, which is separate from losing jobs.

</details>

## 六、Capsule：队列集合 + 并发 + fetch 策略

wiki 写的是 "Starting in 7.0"（Advanced Options），`Changes.md` 的 7.0.0 条目里也只有 "Embedded mode! / Capsules!!"。所以说"8.0 的 Capsule"并不准确：8.0.9 的变化是 `Sidekiq::Process` 开始暴露 capsule 数据，`queues`/`weights` 在 8.1 从 Redis 移除（Changes.md，8.0.9）。

一个 capsule 是三样东西：带权重的队列集合、并发、fetch 实例。默认 capsule 懒创建（`config.rb:131`–`144`），`Config#concurrency=`、`#queues=` 这些老 API 全转发到它（`config.rb:89`–`117`），所以单 capsule 的心智模型与 6.x 一致：

```ruby
Sidekiq.configure_server do |config|
  config.capsule("unsafe") do |cap|
    cap.concurrency = 1
    cap.queues = %w[queue_a queue_b]        # strict
    # cap.queues = %w[queue_a,3 queue_b,1]  # weighted
  end
end
```

赋值 `queues=` 会重算 `mode`：全 0 是 `:strict`，全 1 是 `:random`，其余 `:weighted`（`capsule.rb:60`–`78`）——这就是为什么"随机顺序"要把所有权重写成 1 而不是留空。每个 capsule 有独立 Redis 池，大小等于它的并发（`capsule.rb:99`–`103`），CLI 因此逐个检查池大小（`cli.rb:95`）。

启动形态是树不是链：`Launcher` 持一组 `Manager`，每个 `Manager` 持一组 `Processor`（`launcher.rb:28`、`manager.rb:32`）。两个 capsule 各 `concurrency = 5` 时，进程里有 10 个 Processor 线程、10 条 `BRPOP`，`total_concurrency` 是 10（`config.rb:97`）。

<details markdown="1">
<summary>English</summary>

The wiki says "Starting in 7.0" (Advanced Options), and `Changes.md` lists only "Embedded mode! / Capsules!!" under 7.0.0. Calling Capsules an 8.0 feature is inaccurate: 8.0.9 is when `Sidekiq::Process` began exposing capsule data, and `queues`/`weights` are removed from Redis in 8.1 (Changes.md, 8.0.9).

A capsule is three things: a weighted queue set, a concurrency, a fetcher. The default capsule is created lazily (`config.rb:131`–`144`), and the old `Config#concurrency=`/`#queues=` API forwards to it (`config.rb:89`–`117`), so the single-capsule model matches 6.x:

```ruby
Sidekiq.configure_server do |config|
  config.capsule("unsafe") do |cap|
    cap.concurrency = 1
    cap.queues = %w[queue_a queue_b]        # strict
    # cap.queues = %w[queue_a,3 queue_b,1]  # weighted
  end
end
```

Assigning `queues=` recomputes `mode`: all zeros is `:strict`, all ones is `:random`, everything else `:weighted` (`capsule.rb:60`–`78`), which is why random order means writing all weights as 1 rather than omitting them. Each capsule gets its own Redis pool sized to its concurrency (`capsule.rb:99`–`103`), so the CLI validates every pool (`cli.rb:95`).

Startup is a tree, not a chain: `Launcher` holds `Manager`s, each holding `Processor`s (`launcher.rb:28`, `manager.rb:32`). Two capsules with `concurrency = 5` mean 10 Processor threads, 10 `BRPOP`s and `total_concurrency` of 10 (`config.rb:97`).

</details>

## 七、Embedding 与 Pro / Ent 的替换点

**Embedding（7.0+）** 复用同一棵启动树，只是绕过 `CLI`：`Sidekiq.configure_embed` 把默认并发压到 2、执行一遍已登记的 `configure_server` 块、返回一个 `Embedded` 实例（`sidekiq.rb:136`–`146`）；`Embedded#run` 做 housekeeping、检查 Redis 版本与 `maxmemory_policy`，然后 `Launcher.new(@config, embedded: true).run`（`embedded.rb:15`–`24`、`36`–`58`）。`embedded: true` 只影响两处：不改进程标题、不自己 `Process.kill` 处理信号（`launcher.rb:98`、`194`）。wiki Embedding 页写清了边界：信号归宿主、不读 `config/sidekiq.yml` 与命令行、`Sidekiq.server?` 返回 `false`（`CLI` 未定义，`sidekiq.rb:57`）、建议并发 1–2（GVL），且 Puma phased restart 与 Ent rolling restart 都不支持。

**Pro 换的是 fetch 那一步，不是整条架构**。`super_fetch` 用 `LMOVE` 把作业留在 Redis，崩溃后靠孤儿回收补上，代价是无法阻塞只能轮询（wiki Reliability）。这个接缝在 OSS 里已预留：`Capsule#fetcher` 认 `config[:fetch_class]`（`capsule.rb:47`），Pro 只是换一个实现了同样三个方法的类。同页写明 reliable scheduler 用 Lua 原子搬迁，代价是 client middleware 不执行、Redis Cluster 下不安全。

**Ent multi-process** 在启动树外面再套一层：`sidekiqswarm` 是父进程，fork 出 N 个子进程，各自走一遍 `CLI#run`（wiki Ent Multi-Process）。本文的启动顺序对 swarm 仍成立，只是每棵树属于一个子进程。

一个空白：Capsule 与 Pro `super_fetch` 能否组合、多 capsule 下孤儿回收如何分配，wiki 未说明，8.1.8 的 OSS 源码也没有对应实现（Pro 不在本机）。

<details markdown="1">
<summary>English</summary>

**Embedding (7.0+)** reuses the same startup tree, bypassing `CLI`: `Sidekiq.configure_embed` lowers default concurrency to 2, runs the registered `configure_server` blocks and returns an `Embedded` instance (`sidekiq.rb:136`–`146`); `Embedded#run` does housekeeping, checks the Redis version and `maxmemory_policy`, then calls `Launcher.new(@config, embedded: true).run` (`embedded.rb:15`–`24`, `36`–`58`). `embedded: true` changes exactly two things: no process title rewrite and no self-`Process.kill` for signals (`launcher.rb:98`, `194`). The wiki's Embedding page states the boundaries: the host owns signals, `config/sidekiq.yml` and CLI flags are ignored, `Sidekiq.server?` is `false` because `CLI` is undefined (`sidekiq.rb:57`), concurrency 1–2 is recommended (GVL), and neither Puma phased restarts nor Enterprise rolling restarts are supported.

**Pro replaces fetch, not the architecture.** `super_fetch` uses `LMOVE` to keep jobs in Redis and recovers orphans after a crash; the cost is that it cannot block, so it polls (wiki Reliability). The seam already exists in OSS: `Capsule#fetcher` honours `config[:fetch_class]` (`capsule.rb:47`), so Pro supplies another class with the same three methods. The same page notes the reliable scheduler moves jobs atomically with Lua, at the cost of skipping client middleware and being unsafe on Redis Cluster.

**Enterprise multi-process** wraps a layer around the tree: `sidekiqswarm` is a parent that forks N children, each running `CLI#run` (wiki Ent Multi-Process). The boot order above still holds per child; the parent adds memory limits and restarts.

One gap: whether Capsules compose with Pro's `super_fetch`, and how orphan recovery is distributed across capsules, is not documented on the wiki, and the 8.1.8 OSS tree has no implementation (Pro is not on this machine).

</details>

## 参考

- [The Basics](https://github.com/sidekiq/sidekiq/wiki/The-Basics)、[Job Lifecycle](https://github.com/sidekiq/sidekiq/wiki/Job-Lifecycle)、[Advanced Options](https://github.com/sidekiq/sidekiq/wiki/Advanced-Options)、[Scaling](https://github.com/sidekiq/sidekiq/wiki/Scaling)、[Reliability](https://github.com/sidekiq/sidekiq/wiki/Reliability)、[Embedding](https://github.com/sidekiq/sidekiq/wiki/Embedding)、[Ent Multi-Process](https://github.com/sidekiq/sidekiq/wiki/Ent-Multi-Process)，访问日期 2026-12-08，wiki commit `28cef14`。源码：`sidekiq 8.1.8`，`gem unpack sidekiq-8.1.8` 到 `/tmp/sidekiq-8.1.8/lib/sidekiq/`；行号指该目录，相关文件：`client.rb`（101/139/260/284）、`job_util.rb`（12/21/43）、`cli.rb`（42/117）、`launcher.rb`（38/89）、`manager.rb`（26/39/87）、`processor.rb`（67/167/227）、`fetch.rb`（13/39/52/79）、`capsule.rb`（45/60/99）、`job_retry.rb`（73/148/206/290）、`scheduled.rb`（74/129/175/182）、`config.rb`（15–19/97/131/167）、`embedded.rb`（15）、`sidekiq.rb`（57/77/114/136）。

<details markdown="1">
<summary>English</summary>

- [The Basics](https://github.com/sidekiq/sidekiq/wiki/The-Basics), [Job Lifecycle](https://github.com/sidekiq/sidekiq/wiki/Job-Lifecycle), [Advanced Options](https://github.com/sidekiq/sidekiq/wiki/Advanced-Options), [Scaling](https://github.com/sidekiq/sidekiq/wiki/Scaling), [Reliability](https://github.com/sidekiq/sidekiq/wiki/Reliability), [Embedding](https://github.com/sidekiq/sidekiq/wiki/Embedding), [Ent Multi-Process](https://github.com/sidekiq/sidekiq/wiki/Ent-Multi-Process), accessed 2026-12-08, wiki commit `28cef14`. Source: `sidekiq 8.1.8`, unpacked with `gem unpack sidekiq-8.1.8` to `/tmp/sidekiq-8.1.8/lib/sidekiq/`; all line numbers refer to that directory. Files: `client.rb` (101/139/260/284), `job_util.rb` (12/21/43), `cli.rb` (42/117), `launcher.rb` (38/89), `manager.rb` (26/39/87), `processor.rb` (67/167/227), `fetch.rb` (13/39/52/79), `capsule.rb` (45/60/99), `job_retry.rb` (73/148/206/290), `scheduled.rb` (74/129/175/182), `config.rb` (15–19/97/131/167), `embedded.rb` (15), `sidekiq.rb` (57/77/114/136).
</details>

<!-- source-index:begin -->

## 源码索引

对照版本：[`sidekiq/sidekiq@v8.1.8`](https://github.com/sidekiq/sidekiq/tree/v8.1.8)（Sidekiq 8.1.8）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `client.rb` | L101、L103、L106、L109、L150、L154、L161、L165、L260、L267、L284、L285、L292、L294、L301 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/client.rb#L101) |
| `fetch.rb` | L11、L13、L16、L24、L39、L48、L52、L79 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/fetch.rb#L11) |
| `launcher.rb` | L28、L31、L38、L40、L41、L42、L43、L87、L97、L98、L118、L157、L174、L186 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/launcher.rb#L28) |
| `cli.rb` | L23、L42、L50、L76、L95、L109、L122、L127、L290、L294、L301、L353、L365 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/cli.rb#L23) |
| `manager.rb` | L26、L32、L34、L39、L101、L103、L107 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/manager.rb#L26) |
| `scheduled.rb` | L74、L129、L152、L158、L175 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/scheduled.rb#L74) |
| `processor.rb` | L68、L86、L93、L104、L137、L147、L167、L173、L174、L189、L192、L196、L197、L206、L228、L285 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/processor.rb#L68) |
| `job.rb` | L196 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/job.rb#L196) |
| `sidekiq.rb` | L57、L77、L114、L136 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/sidekiq.rb#L57) |
| `config.rb` | L18、L19、L89、L97、L131、L167 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/config.rb#L18) |
| `job_util.rb` | L12、L21、L31、L43、L48、L52、L57、L58、L61、L80、L82 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/job_util.rb#L12) |
| `capsule.rb` | L45、L47、L60、L67、L99 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/capsule.rb#L45) |
| `job_retry.rb` | L73、L148、L156、L203、L290 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/job_retry.rb#L73) |
| `embedded.rb` | L15 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/embedded.rb#L15) |

<!-- source-index:end -->
