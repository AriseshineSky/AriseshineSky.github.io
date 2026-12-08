---
title: "Sidekiq 调优与排错：内存膨胀、队列延迟与升级到 8"
date: 2026-12-09 03:00:00 +0800
categories: [sidekiq, tuning]
tags: [sidekiq, performance, memory, troubleshooting, upgrade]
description: >-
  队列延迟的两种来源（生产快于消费 / 作业本身慢）对应完全不同的修法；RSS 只涨不降多数是
  分配器与堆碎片而不是 Sidekiq 泄漏。附一张从症状到命令的表、`on_complex_arguments` 等 8.x 默认变化，
  以及 Batches / Rate Limiting / Unique Jobs 该买还是自己写。钉 8.1.8。
---

> 本栏目第 8 篇 · 素材：[Problems and Troubleshooting](https://github.com/sidekiq/sidekiq/wiki/Problems-and-Troubleshooting)、[Memory](https://github.com/sidekiq/sidekiq/wiki/Memory)、[Scaling](https://github.com/sidekiq/sidekiq/wiki/Scaling)、[FAQ](https://github.com/sidekiq/sidekiq/wiki/FAQ)、[Best Practices](https://github.com/sidekiq/sidekiq/wiki/Best-Practices)、[Batches](https://github.com/sidekiq/sidekiq/wiki/Batches)、[Ent Rate Limiting](https://github.com/sidekiq/sidekiq/wiki/Ent-Rate-Limiting)、[Ent Unique Jobs](https://github.com/sidekiq/sidekiq/wiki/Ent-Unique-Jobs)、[Pro Expiring Jobs](https://github.com/sidekiq/sidekiq/wiki/Pro-Expiring-Jobs)、[Iteration](https://github.com/sidekiq/sidekiq/wiki/Iteration)、[Job Format](https://github.com/sidekiq/sidekiq/wiki/Job-Format)、[Profiling](https://github.com/sidekiq/sidekiq/wiki/Profiling)，访问日期 2026-12-08（wiki commit `28cef14`）。
> 专栏导航：[Sidekiq 从入门到精通](/learning/sidekiq/)。

排障最容易犯的错是"症状即诊断"：看到队列积压就加线程，看到 RSS 涨就重启，看到作业重复就买 Unique Jobs。这三件事在 wiki 里是三个页面、三套机制，而最详细的一页（Problems and Troubleshooting，389 行）读起来像一堆互不相干的 FAQ。这篇按"先分类、再取证、最后动手"重排：一张从症状到命令的表，队列延迟的四种成因与各自证据，RSS 为什么在 Ruby 里天然只涨不降，8.x 改掉的默认值，以及 Pro/Ent 四个付费能力各自解决什么、明确不解决什么。行号以本机 `gem unpack sidekiq-8.1.8` 为准。

## TL;DR

- 队列延迟只看 `Sidekiq::Queue#latency`（队尾那条作业的 `enqueued_at` 到现在的秒数，`lib/sidekiq/api.rb:324`）；`Stats#default_queue_latency` 只覆盖 default 一个队列（`lib/sidekiq/api.rb:87`）。
- 四类延迟成因：生产快于消费、单个作业太长、权重采样饿死某个队列、Redis 或网络本身慢。证据分别是 `enqueued` 上涨、`workers_size` 打满而 `processed` 不涨、只有某几个队列的 latency 高。
- RSS 只涨不降多数不是泄漏：第一手段是 `MALLOC_ARENA_MAX=2`，彻底一点换 jemalloc（`Memory.md` 的 "Optimization" 一节）；判断泄漏看 `GC.stat(:heap_live_slots)`，不是看 RSS。
- 8.x 默认 `on_complex_arguments: :raise`（`lib/sidekiq/config.rb:19`），参数里出现 `Time`、`Symbol`、ActiveRecord 对象时客户端直接 `ArgumentError`；`created_at` 与 `enqueued_at` 是整数毫秒（`lib/sidekiq/job_util.rb:61`）；server 硬性要求 Redis 7.0.0 以上（`lib/sidekiq/cli.rb:78`）。
- 8.0 新增的 Profiling 是唯一能拿到调用栈的工具：`SomeJob.set(profile: "token").perform_async` 触发 Vernier，数据存 Redis 24 小时（`lib/sidekiq/profiler.rb:8`）。
- `unique` 不等于幂等：Unique Jobs 只挡"第二次 push"，挡不住 at-least-once 的第二次执行；Rate Limiting 不是背压，它不减少从队列取走的作业数。

<details markdown="1">
<summary>English</summary>

- Queue latency means exactly one thing: `Sidekiq::Queue#latency`, the age in seconds of the oldest entry at the tail of the list (`lib/sidekiq/api.rb:324`). `Stats#default_queue_latency` covers only the `default` queue (`lib/sidekiq/api.rb:87`).
- Four causes: production outpacing consumption, single jobs that run too long, weight-based sampling starving a queue, and slow Redis or network. The evidence is a rising `enqueued` count, `workers_size` pinned while `processed` stalls, and high latency on only a few queues.
- RSS that only grows is usually not a leak: start with `MALLOC_ARENA_MAX=2`, jemalloc is the thorough fix (`Memory.md`, "Optimization"). Leaks are identified with `GC.stat(:heap_live_slots)`, not RSS.
- 8.x defaults `on_complex_arguments: :raise` (`lib/sidekiq/config.rb:19`), so `Time`, `Symbol` or ActiveRecord objects in arguments raise `ArgumentError` on the client; `created_at` and `enqueued_at` are integer milliseconds (`lib/sidekiq/job_util.rb:61`); the server hard-requires Redis 7.0.0 or newer (`lib/sidekiq/cli.rb:78`).
- Profiling, new in 8.0, is the only tool that gives you a call stack: `SomeJob.set(profile: "token").perform_async` runs Vernier and stores the result for 24 hours (`lib/sidekiq/profiler.rb:8`).
- `unique` is not idempotency: Unique Jobs blocks a second `push`, not the second execution that at-least-once allows. Rate limiting is not backpressure either; it does not reduce how many jobs leave the queue.

</details>

## 一、先分清三种病：队列延迟、单作业慢、进程本身

三个阶段里只有 Redis 是共享状态，所以"变慢"必须落在某一层上。三种病各有指标，混着看就会得出"加机器没用"的结论。

| 症状 | 先看什么 | 判据 |
| --- | --- | --- |
| 队列积压，latency 单调上涨 | `Queue#latency`、`Stats#enqueued` | latency 与 enqueued 同向涨，`workers_size` 已到 `total_concurrency` |
| latency 正常但吞吐低 | `Stats#workers_size`、日志里 `done` 的 `elapsed` | 线程都 busy，`processed` 增速不变，说明每个作业本身慢 |
| 队列空、进程在但没动静 | `Stats#processes_size`、进程 hash 的 `beat` | 60 秒内没有 `beat`，进程已死或卡死 |

`latency` 的实现只有四行（`lib/sidekiq/api.rb:324`）：读队尾（`lindex -1`，最老的一条），取 `enqueued_at` 与现在的时间差。`calculate_latency` 在没有 `enqueued_at` 时退回 `created_at`（`lib/sidekiq/api.rb:25`），8.x 的整数毫秒除以 1000（`lib/sidekiq/api.rb:34`），旧的 Float 秒也兼容（`lib/sidekiq/api.rb:29`）。最后一条对升级很关键：滚动升级期间同一个 Redis 里两种格式并存，自己算延迟的脚本必须两支都认。

```ruby
q = Sidekiq::Queue.new("critical")
format("%-20s size=%-8d latency=%.1fs", q.name, q.size, q.latency)   # 每队列两次往返
Sidekiq::Stats.new.queue_summaries.each { |s| puts [s.name, s.size, s.latency].join(" ") }
```

`Stats` 分两段：`fetch_stats_fast!` 一次 pipeline 七条命令，恒定开销（`lib/sidekiq/api.rb:144`）；`enqueued` 与 `workers_size` 出自 `fetch_stats_slow!`，复杂度是进程数加队列数（`lib/sidekiq/api.rb:183`）。`queue_summaries` 用一次 pipeline 取完所有队列长度（`lib/sidekiq/api.rb:109`），比 `Sidekiq::Queue.all.each` 逐队列往返便宜得多。而 Web UI 首页的 latency 用的是 `default_queue_latency`，只读 `queue:default`（`lib/sidekiq/api.rb:153`），所以自定义队列积压时首页可能一片绿。

进程活着与否看心跳：`<identity>` hash 带 `beat`、`busy`、`concurrency`、`rss`，并 `expire 60`（`lib/sidekiq/launcher.rb:174-185`），心跳周期 10 秒。60 秒没刷新就是死进程，跟"作业慢"是两回事。

<details markdown="1">
<summary>English</summary>

Only Redis is shared across the three stages, so "it got slow" has to land on one layer. Three illnesses, three sets of metrics; mixing them produces the classic "adding machines didn't help".

| Symptom | Look at | Criterion |
| --- | --- | --- |
| Backlog with latency climbing | `Queue#latency`, `Stats#enqueued` | both rise together, `workers_size` equals `total_concurrency` |
| Normal latency, low throughput | `Stats#workers_size`, the `elapsed` on `done` lines | every thread busy, `processed` flat, so each job is slow |
| Empty queues, process idle | `Stats#processes_size`, the `beat` timestamp | no `beat` within 60 seconds: dead or wedged |

`latency` is four lines (`lib/sidekiq/api.rb:324`): read the tail (`lindex -1`, the oldest entry), then subtract `enqueued_at` from now. `calculate_latency` falls back to `created_at` (`lib/sidekiq/api.rb:25`), divides 8.x integer milliseconds by 1000 (`lib/sidekiq/api.rb:34`) and still handles the old Float seconds (`lib/sidekiq/api.rb:29`). That last point matters during a rolling upgrade, when both formats coexist in one Redis, so any script of your own must accept both.

```ruby
q = Sidekiq::Queue.new("critical")
format("%-20s size=%-8d latency=%.1fs", q.name, q.size, q.latency)   # two round trips
Sidekiq::Stats.new.queue_summaries.each { |s| puts [s.name, s.size, s.latency].join(" ") }
```

`Stats` has two halves: `fetch_stats_fast!` is one pipeline of seven commands with constant cost (`lib/sidekiq/api.rb:144`); `enqueued` and `workers_size` come from `fetch_stats_slow!` at O(processes + queues) (`lib/sidekiq/api.rb:183`). `queue_summaries` fetches every queue length in one pipeline (`lib/sidekiq/api.rb:109`), far cheaper than looping `Sidekiq::Queue.all.each`. The dashboard latency is `default_queue_latency`, which reads only `queue:default` (`lib/sidekiq/api.rb:153`), so a backlog on a custom queue can leave the dashboard green.

Liveness comes from the heartbeat: the `<identity>` hash holds `beat`, `busy`, `concurrency`, `rss` and expires after 60 seconds (`lib/sidekiq/launcher.rb:174-185`), refreshed every 10 seconds. No refresh for 60 seconds means a dead process, which is not the same problem as a slow job.

</details>

## 二、内存：RSS 为什么不降

先给数字，避免把正常当异常：最小 Sidekiq 进程约 30 MB，跑 Rails 加应用代码的典型进程 300-500 MB，1-2 GB 也不罕见（`Memory.md` 第一段）。判据是形状而不是绝对值：到平台期后走平是正常，斜着往上爬才是问题。

Ruby 进程的内存分三层，只有第一层跟"泄漏"有关：

1. **活对象**：真正还被引用的对象。这一层涨才是泄漏，`GC.stat(:heap_live_slots)` 会一直涨。
2. **堆碎片**：对象死了，但它们的 slot 散落在不同 page 上，GC 收不回整页，堆只扩张不收缩。
3. **分配器 arena**：glibc 给每个线程开 arena，从 OS 拿到的内存释放后基本不还给 OS，RSS 只增不减。

wiki 把第 3 层写成头号原因："On Linux, glibc clashes very badly with Ruby's multithreading and bloats quickly. Set `MALLOC_ARENA_MAX=2`."，并在 `Memory.md` 的 "Optimization" 里称它是最接近银弹的环境变量（Heroku 上 `heroku config:set MALLOC_ARENA_MAX=2`）。更彻底的是换 jemalloc，同页写 "Ruby 2.7 works great with jemalloc 5.x"。代价要自己承担：arena 从每线程一个降到 2 个，多线程分配就要抢同一把锁，CPU 密集且线程多的应用可能掉吞吐，所以顺序是先量、再改、改完同时看吞吐与 RSS 两条曲线。jemalloc 的具体接法（`LD_PRELOAD` 还是重编 Ruby）wiki 未说明。

第 2 层全是应用代码，Problems and Troubleshooting 的 "Memory bloat" 一节列了四类：

| 写法 | 后果 | 改法 |
| --- | --- | --- |
| `Product.search(...).blank?` | 把上万条结果实例化再丢掉 | `.count == 0` |
| `User.all.each` | 整表进内存 | `find_each` 或 `in_batches` |
| 反复批量读不清理 | 查询缓存攒结果集（Rails 5.0 起后台作业默认开启） | `ActiveRecord::Base.uncached { }` 或 `clear_query_cache` |
| 长作业加 APM | trace 攒到作业结束才上传 | Datadog 的 `tracing.partial_flush.enabled = true` |

都排除掉之后才轮到堆 dump：`ObjectSpace.dump_all(output: f, full: true)` 写文件，再用 reap 解析。四类里最隐蔽的是查询缓存，它不是 bug 而是设计，所以块内的查询 `find_each` 也救不了。

观测 RSS 不需要额外组件：心跳把它写进进程 hash 的 `rss` 字段（`lib/sidekiq/launcher.rb:172`）。取法随平台变：Linux 读 `/proc/<pid>/status` 的 `VmRSS`，macOS 和 BSD 走 `ps -o rss`，其余平台返回 0（`lib/sidekiq/launcher.rb:235`）。非 Linux 基础镜像里这个字段恒为 0，别当成"零内存"。

何时重启，wiki 没给阈值。Enterprise swarm 给了工程化答案：环境变量 `SIDEKIQ_MAXMEM_MB`，父进程盯着子进程 RSS，超限就发 USR2 让它滚动重启（Ent Multi-Process，"Memory Monitoring"）。自己搭就照这个形状：阈值明显高于平台期，触发滚动重启而不是 `kill -9`。但重启是止血不是修复，重启周期在缩短说明是第 1 层的泄漏。

<details markdown="1">
<summary>English</summary>

Start with numbers so normal does not look like a bug: the smallest process is around 30 MB, a typical Rails process 300-500 MB, and 1-2 GB is not unusual (`Memory.md`, first paragraph). The signal is the shape, not the value: flat after a plateau is normal, a monotonic climb is not.

Ruby process memory has three layers, and only the first is about leaks:

1. **Live objects**: still referenced. Growth here is a leak, and `GC.stat(:heap_live_slots)` grows forever.
2. **Heap fragmentation**: objects die, but their slots are scattered across pages, so GC cannot free whole pages and the heap only grows.
3. **Allocator arenas**: glibc opens an arena per thread; memory taken from the OS is rarely returned, so RSS ratchets up.

The wiki names layer 3 as the top cause: "On Linux, glibc clashes very badly with Ruby's multithreading and bloats quickly. Set `MALLOC_ARENA_MAX=2`", and `Memory.md`'s "Optimization" section calls it the closest thing to a silver bullet (on Heroku, `heroku config:set MALLOC_ARENA_MAX=2`). The thorough fix is jemalloc: "Ruby 2.7 works great with jemalloc 5.x". The trade-off is yours: going from one arena per thread to two means threads contend on one lock, so CPU-heavy, high-thread apps can lose throughput. Measure, change, then watch both throughput and RSS. How to wire jemalloc (`LD_PRELOAD` or rebuilding Ruby) is not documented on the wiki.

Layer 2 is all application code; "Memory bloat" in Problems and Troubleshooting lists four kinds:

| Code | Result | Fix |
| --- | --- | --- |
| `Product.search(...).blank?` | instantiates 10,000 rows, then drops them | `.count == 0` |
| `User.all.each` | whole table in memory | `find_each` or `in_batches` |
| Repeated batched reads, no cleanup | the query cache accumulates result sets (on by default for jobs since Rails 5.0) | `ActiveRecord::Base.uncached { }` or `clear_query_cache` |
| Long jobs plus APM | traces accumulate until the job ends | Datadog's `tracing.partial_flush.enabled = true` |

Only after those do you reach heap dumps: `ObjectSpace.dump_all(output: f, full: true)` and reap. The sneakiest is the query cache: a design, not a bug, so `find_each` does not save queries inside the block.

RSS observation needs no extra component: the heartbeat writes it into the process hash (`lib/sidekiq/launcher.rb:172`). Collection is platform-specific: Linux reads `VmRSS` from `/proc/<pid>/status`, macOS and BSD shell out to `ps -o rss`, everything else returns 0 (`lib/sidekiq/launcher.rb:235`). On a non-Linux base image the field is always 0, not zero memory.

When to restart has no threshold on the wiki. Enterprise swarm offers the engineering answer: `SIDEKIQ_MAXMEM_MB`; the parent watches child RSS and, above the limit, sends USR2 so the child rolls over (Ent Multi-Process, "Memory Monitoring"). Copy that shape: a threshold clearly above the plateau, and a rolling restart rather than `kill -9`. Restarting is a tourniquet, not a fix; a shrinking restart interval means a layer-1 leak.

</details>

## 三、队列延迟的四个原因与四条对策

延迟高和延迟高不是一回事。四种成因的证据各不相同，认错就会做无效动作：加线程、加内存、换 Redis 都试一遍。

**原因一：生产快于消费。** 证据是 latency 与 `enqueued` 同向单调上涨，且 `workers_size` 已经顶到 `total_concurrency`。这是唯一"加机器有用"的情形。判据很朴素：全部线程在跑时 CPU 应该高但不到 100%，长期不到 50% 说明还有余量（`Scaling.md`，"Find your concurrency sweet spot"）。调并发用 `RAILS_MAX_THREADS` 而不是 `-c`，因为 Rails 用同一个变量决定 `database.yml` 的 pool，两个数天然一致。

**原因二：单个作业太长。** 证据是 latency 在涨但 `processed` 增速没变，TTIN 打出来所有线程停在同一个 `perform` 里。默认并发 5、关停超时 25 秒（`lib/sidekiq/config.rb:15`），所以超过 30 秒的作业在部署时一定会被打断重跑（FAQ，"long-running jobs"）。两条对策：把大作业扇出成小作业（`Scaling.md` 的第一条建议），或改成 `Sidekiq::IterableJob`（7.3 起），让它能在迭代边界打断并带游标重入。Iterable 还有个常被忽略的开关 `max_iteration_runtime`（`lib/sidekiq/config.rb:22`）：超过这个秒数，作业在当前这次迭代结束时被打断、重新排到队尾；判定在 `lib/sidekiq/job/iterable.rb:277`，只在 `each_iteration` 之间生效，不会切断一次迭代中间。

```ruby
Sidekiq.configure_server { |config| config[:max_iteration_runtime] = 300 }  # 默认 nil，即不打断
```

**原因三：权重采样把某个队列饿死。** 证据很特征：只有一两个队列 latency 高，其余正常，且总是那几个。机制在 `queues=`：队列名按权重被重复塞进数组（`lib/sidekiq/capsule.rb:60`），每轮 fetch 前 `shuffle` 再 `uniq`（`lib/sidekiq/fetch.rb:79`），于是权重 1 的队列在总权重 6 的配置里只有约 1/6 的轮次被排在最前；而 `BRPOP` 一次只取一条（`lib/sidekiq/fetch.rb:39`），取空就阻塞 2 秒（`lib/sidekiq/fetch.rb:13`）。对策两条：所有队列权重写 0，切成 strict 严格顺序（`lib/sidekiq/capsule.rb:72`）；或把长作业、高内存作业拆到独立进程，各自用 `-q` 只订阅自己的队列（`Scaling.md`，"Assign queues to dedicated processes"）。

**原因四：Redis 或网络本身慢。** 证据：应用侧连接超时，`redis-cli --latency` 的 p99 抖动，`SLOWLOG GET 10` 里有大 key 操作，`INFO` 里 `blocked_clients` 接近总线程数。wiki 的态度很明确，"Redis is almost never the problem when scaling Sidekiq"（`Scaling.md`），所以先排除前三项再考虑分片。有一个配置必须查：`maxmemory_policy` 不是 `noeviction` 时启动会打警告（`lib/sidekiq/cli.rb:81`），因为内存打满时 LRU 会直接驱逐队列数据，作业不是变慢而是消失。

还有一类"延迟"不属于上面四种：定时作业。`schedule` 集合靠每个进程随机轮询搬进队列，间隔是进程数乘以 `average_scheduled_poll_interval`（默认 5 秒，`lib/sidekiq/scheduled.rb:175`），30 个进程时平均 150 秒才有人看一眼。所以 `perform_in(10.seconds)` 的作业晚两三分钟是设计行为，不是 fetch 卡了。

| 证据 | 结论 | 动作 |
| --- | --- | --- |
| latency 与 enqueued 同涨，线程打满 | 产能不足 | 加进程；用 `RAILS_MAX_THREADS` 调并发 |
| latency 涨、processed 不动、TTIN 停在同一个栈 | 单作业太长 | 扇出；IterableJob 加 `max_iteration_runtime` |
| 只有固定某几个队列 latency 高 | 权重饿死 | 权重全 0 转 strict；或拆独立进程用 `-q` |
| 连接超时、`--latency` 抖动、`blocked_clients` 高 | Redis 或网络 | 先确认 `maxmemory_policy noeviction`；再考虑分片 |
| 定时作业普遍晚几分钟 | poll 间隔 | 调小 `average_scheduled_poll_interval` |

<details markdown="1">
<summary>English</summary>

High latency is not one thing. The four causes have different evidence, and picking the wrong one buys you a round of useless actions: more threads, more RAM, a new Redis.

**Cause 1: production outpaces consumption.** Latency and `enqueued` climb together and `workers_size` already equals `total_concurrency`. This is the only case where more machines help. The rule of thumb is simple: with every thread working, CPU should be high but below 100%; persistently under 50% means headroom (`Scaling.md`, "Find your concurrency sweet spot"). Tune with `RAILS_MAX_THREADS` rather than `-c`, because Rails uses the same variable for the `database.yml` pool, so both numbers agree by construction.

**Cause 2: single jobs run too long.** Latency grows while `processed` keeps its pace, and TTIN shows every thread parked in the same `perform`. Concurrency defaults to 5 and the shutdown timeout to 25 seconds (`lib/sidekiq/config.rb:15`), so anything over 30 seconds is guaranteed to be interrupted and re-run on deploys (FAQ, "long-running jobs"). Two fixes: fan large jobs out into small ones (`Scaling.md`'s first recommendation), or switch to `Sidekiq::IterableJob` (since 7.3) so the job stops at an iteration boundary and resumes from a cursor. One Iterable knob gets missed, `max_iteration_runtime` (`lib/sidekiq/config.rb:22`): past that many seconds the job is interrupted at the end of the current iteration and re-enqueued at the back of the queue; the check is at `lib/sidekiq/job/iterable.rb:277`, only between `each_iteration` calls.

```ruby
Sidekiq.configure_server { |config| config[:max_iteration_runtime] = 300 }  # nil by default: never interrupt
```

**Cause 3: weight sampling starves a queue.** The signature is unmistakable: one or two queues are slow, the rest are fine, and it is always the same ones. The mechanism is `queues=`, where names are repeated into an array by weight (`lib/sidekiq/capsule.rb:60`) and then `shuffle`d and `uniq`'d before every fetch (`lib/sidekiq/fetch.rb:79`), so in a total-weight-6 config a weight-1 queue is ordered first in roughly 1/6 of rounds. Meanwhile `BRPOP` takes one job (`lib/sidekiq/fetch.rb:39`) and blocks 2 seconds on empty (`lib/sidekiq/fetch.rb:13`). Two fixes: all weights 0 for strict ordering (`lib/sidekiq/capsule.rb:72`), or move long and memory-heavy work to dedicated processes that subscribe with `-q` (`Scaling.md`, "Assign queues to dedicated processes").

**Cause 4: Redis or the network is slow.** Connection timeouts in the app, jittery p99 from `redis-cli --latency`, big-key operations in `SLOWLOG GET 10`, and `blocked_clients` in `INFO` close to total threads. The wiki is blunt: "Redis is almost never the problem when scaling Sidekiq" (`Scaling.md`), so rule out the first three before sharding. One config must be checked: with `maxmemory_policy` other than `noeviction`, Sidekiq warns at boot (`lib/sidekiq/cli.rb:81`), because an LRU policy evicts queue data under pressure, so jobs do not slow down, they disappear.

One kind of "latency" fits none of the above: scheduled jobs. The `schedule` set is drained by a random poll from each process, at an interval of process count times `average_scheduled_poll_interval` (default 5 seconds, `lib/sidekiq/scheduled.rb:175`). With 30 processes one check happens every 150 seconds on average, so a `perform_in(10.seconds)` job arriving two minutes late is by design, not a stuck fetch.

| Evidence | Conclusion | Action |
| --- | --- | --- |
| latency and enqueued rise, threads pinned | not enough capacity | add processes; tune with `RAILS_MAX_THREADS` |
| latency up, processed flat, TTIN shows one stack | jobs too long | fan out; IterableJob plus `max_iteration_runtime` |
| only specific queues are slow | weight starvation | all weights 0 for strict; or dedicated processes with `-q` |
| timeouts, `--latency` jitter, high `blocked_clients` | Redis or network | confirm `maxmemory_policy noeviction` first; then shard |
| scheduled jobs uniformly late | poll interval | lower `average_scheduled_poll_interval` |

</details>

## 四、升级到 8

升级的实际工作量比版本号小，但每处都是"静默行为变化"，不读代码不会在测试里暴露。

**1. `Sidekiq::Worker` 是 `Sidekiq::Job` 的别名。** 现在只剩一行常量赋值（`lib/sidekiq/worker_compatibility_alias.rb:12`），所以旧代码能跑。但 Best Practices 直接要求把 "worker" 这个词从词汇表里删掉（进程、线程、作业、作业类各指一物），新代码不该再引入旧名字。

**2. `created_at` 与 `enqueued_at` 是整数毫秒。** 写入点在 `lib/sidekiq/job_util.rb:61`，Job Format 页的样例是 `1234567890123`。影响面在 Sidekiq 之外：任何读 payload 算延迟的脚本、把时间戳落库的监控、按 `enqueued_at` 排序的报表都要改。读取侧要两支都认（`lib/sidekiq/api.rb:29`），否则滚动升级期间老作业算出的延迟会差三个数量级。

**3. `on_complex_arguments: :raise` 是默认值。** `lib/sidekiq/config.rb:19` 写死 `:raise`，校验在 `lib/sidekiq/job_util.rb:35`：参数出现非 JSON 原生类型就直接抛 `ArgumentError`，消息里给出关闭开关 `Sidekiq.strict_args!(false)`。这比静默 `to_s` 好得多，`#<Quote:0x00007f...>` 进了队列没有任何办法救回来。迁移期的折中是初始化里先 `Sidekiq.strict_args!(:warn)`，收一周日志。

**4. Redis 必须 7.0.0 以上。** 启动时硬检查，版本不够直接 `raise`（`lib/sidekiq/cli.rb:78`），不会半启动。同一个方法里还有两条：`maxmemory_policy` 不是 `noeviction` 时告警（`lib/sidekiq/cli.rb:81`），每个 capsule 的 Redis 池大小必须不小于它的并发（`lib/sidekiq/cli.rb:96`），否则 `ArgumentError`。

| 检查项 | 命令 | 通过标准 |
| --- | --- | --- |
| 旧名字 | `grep -rn "Sidekiq::Worker" app lib` | 新代码用 `Sidekiq::Job` |
| 复杂参数 | 先 `:warn` 观察一周 | 日志无 `must be native JSON types` |
| 时间戳消费方 | `grep -rn "enqueued_at\|created_at" app lib script` | 全按整数毫秒处理 |
| Redis 版本 | `redis-cli info server \| grep redis_version` | 7.0.0 以上 |
| Redis 策略 | `redis-cli config get maxmemory-policy` | `noeviction` |
| 连接池 | 启动日志有无 `Pool size too small` | 每 capsule 池不小于并发 |
| 关停窗口 | 部署平台给进程的时间 | `-t` 加 5 秒，默认 30 |

最后一行最容易被漏：`-t` 默认 25 秒（`lib/sidekiq/config.rb:16`），信号窗口必须比它长 5 秒，否则 TERM 之后作业还没跑完就被平台 SIGKILL，"部署时作业重复执行"不是 retry 的锅。

<details markdown="1">
<summary>English</summary>

The real work is smaller than the version bump suggests, but every item is a silent behaviour change that tests will not surface.

**1. `Sidekiq::Worker` is an alias of `Sidekiq::Job`.** A single constant assignment (`lib/sidekiq/worker_compatibility_alias.rb:12`), so old code runs. Best Practices nevertheless asks you to drop the word "worker" (process, thread, job, job class each mean one thing), so new code should not reintroduce the old name.

**2. `created_at` and `enqueued_at` are integer milliseconds.** Written at `lib/sidekiq/job_util.rb:61`; the Job Format page shows `1234567890123`. The blast radius is outside Sidekiq: any script computing latency from the payload, any monitoring storing the timestamp, any report sorting by `enqueued_at`. Readers must accept both formats (`lib/sidekiq/api.rb:29`), or latency for pre-upgrade jobs is off by three orders of magnitude during a rolling deploy.

**3. `on_complex_arguments: :raise` is the default.** `lib/sidekiq/config.rb:19` pins `:raise`; validation at `lib/sidekiq/job_util.rb:35` raises `ArgumentError` for any non-JSON-native argument, with `Sidekiq.strict_args!(false)` in the message as the opt-out. That beats silent `to_s`: once `#<Quote:0x00007f...>` is in the queue there is no way back. A reasonable compromise is `Sidekiq.strict_args!(:warn)` in an initializer for a week.

**4. Redis must be 7.0.0 or newer.** Checked at boot; an older server raises (`lib/sidekiq/cli.rb:78`), so you never end up half-started. The same method warns when `maxmemory_policy` is not `noeviction` (`lib/sidekiq/cli.rb:81`) and raises `ArgumentError` when a capsule's pool is smaller than its concurrency (`lib/sidekiq/cli.rb:96`).

| Check | Command | Pass condition |
| --- | --- | --- |
| Old name gone | `grep -rn "Sidekiq::Worker" app lib` | new code uses `Sidekiq::Job` |
| Complex arguments | run with `:warn` for a week | no `must be native JSON types` in logs |
| Timestamp consumers | `grep -rn "enqueued_at\|created_at" app lib script` | everything assumes integer ms |
| Redis version | `redis-cli info server \| grep redis_version` | 7.0.0 or newer |
| Redis policy | `redis-cli config get maxmemory-policy` | `noeviction` |
| Pool sizing | boot log for `Pool size too small` | each capsule pool >= concurrency |
| Shutdown window | what your platform allows | `-t` plus 5 seconds (30 by default) |

The last row is the one people miss: `-t` defaults to 25 seconds (`lib/sidekiq/config.rb:16`), so the signal window must be five seconds longer. Otherwise the platform SIGKILLs the process mid-job after TERM and you get duplicate executions on every deploy, which is not the retry subsystem's fault.

</details>

## 五、调试工具箱

按"从便宜到贵"排，前两个足以解决大多数线上问题。

**1. TTIN：唯一能看见线程停在哪一行的工具。** `kill -TTIN <pid>` 把进程里所有线程的 backtrace 打进 logger（`Signals.md`，"TTIN"）。三种读法：所有线程在 `pthread_cond_wait` 是空闲，说明问题是没作业而不是作业慢；多个线程停在同一个 `perform` 的同一行是那个作业慢；停在 `getaddrinfo` 或 `Net::HTTP` 是缺超时。第三类最常见，Problems and Troubleshooting 的 "Frozen Processes" 把 DNS 解析和无超时的 HTTP 调用列为首因，并给了兜底：进程完全不听信号时用 GDB 的 `thread apply all bt`。

**2. 日志里的 `elapsed`。** 每条作业日志的 `done` 与 `fail` 都带耗时（`lib/sidekiq/job_logger.rb:19`），按作业类聚合就能排出"谁慢"，不用装 APM。要安静可按作业压级别（`lib/sidekiq/job_logger.rb:43`），要细节用 `-v` 把 logger 降到 DEBUG（`lib/sidekiq/cli.rb:406`）；systemd 的 `DEBUG_INVOCATION=1` 等价。

**3. Profiling（8.0）。** 只有它能给出调用栈。用法是入队时塞一个标记，谁打的标记就归谁：`SomeJob.set(profile: "mike").perform_async(user_id)`。插入点在 dispatch 链第四层（`lib/sidekiq/processor.rb:125`），payload 里没有 `profile` 就只是 `yield`（`lib/sidekiq/profiler.rb:21`）。结果写进 Redis 的 `"#{token}-#{jid}"` hash 和 `profiles` 有序集合，并 `EXPIRE 86400`（`lib/sidekiq/profiler.rb:8`）；只存成功作业的数据，失败的照常重试（`lib/sidekiq/profiler.rb:48`）。三个约束：要装 `gem "vernier"`（Ruby 3.2.1 以上）；不要给所有作业默认开启，数据大且拖慢执行；Web UI 点 View 会把 profile 上传到 profiler.firefox.com，介意就在 `config/routes.rb` 里设 `config[:profile_store_url] = nil`。

**4. `Sidekiq::API` 手工查。** `Queue#latency`、`Stats`、`SortedSet.new("retry")`、`ProcessSet` 都在 `api.rb`。注意文件头的声明：服务端从不用这个 API，数据操作全部直连 Redis（`lib/sidekiq/api.rb:13`）。所以它是运维工具，不要在业务代码里调，尤其别在作业里遍历 `SortedSet`。

**5. Metrics。** `ExecutionTracker` 每次 flush 把执行统计写进 `j|<bucket>` hash，1 分钟桶保留 8 小时、10 分钟桶保留 3 天（`lib/sidekiq/metrics/tracking.rb:54`）；查询用 `Sidekiq::Metrics::Query#top_jobs`（`lib/sidekiq/metrics/query.rb:37`），Web UI 的 Metrics 页就是它。失败作业的耗时不计入平均，因为其运行时间不可预测（`lib/sidekiq/metrics/tracking.rb:31`）。

**6. `GC.stat` 与对象分配。** wiki 未说明，但它是把"泄漏"和"碎片"分开的唯一办法：`heap_live_slots` 单调上涨是真泄漏；`heap_live_slots` 走平而 RSS 上涨是碎片或 arena；`total_allocated_objects` 一直涨是正常的。

```ruby
class HeapProbe
  include Sidekiq::Job
  def perform
    s = GC.stat
    warn [s[:heap_live_slots], s[:heap_allocated_pages], s[:malloc_increase_bytes], s[:gc_time]].inspect
  end
end
```

`pages` 只增不减而 `live` 走平，基本可以判定为碎片：直接去调 `MALLOC_ARENA_MAX` 或换 jemalloc，不用继续翻代码。

<details markdown="1">
<summary>English</summary>

Ordered from cheapest to most expensive; the first two solve most production problems.

**1. TTIN: the only way to see which line a thread is on.** `kill -TTIN <pid>` dumps every thread's backtrace to the logger (`Signals.md`, "TTIN"). Three readings: all threads in `pthread_cond_wait` means idle, so the problem is no work rather than slow work; several threads on the same line of one `perform` means that job is slow; parked in `getaddrinfo` or `Net::HTTP` means a missing timeout. The third is most common, and "Frozen Processes" names DNS resolution and timeout-free HTTP as the top causes, with a fallback: when the process ignores signals entirely, use GDB's `thread apply all bt`.

**2. `elapsed` in the log.** Every `done` and `fail` line carries the duration (`lib/sidekiq/job_logger.rb:19`), so grouping by job class ranks slow jobs without an APM. Quiet the log per job with `log_level` (`lib/sidekiq/job_logger.rb:43`), or get more with `-v`, which drops the logger to DEBUG (`lib/sidekiq/cli.rb:406`); systemd's `DEBUG_INVOCATION=1` does the same.

**3. Profiling (8.0).** The only tool that yields a call stack. Tag the job at enqueue time, and the tag identifies who asked: `SomeJob.set(profile: "mike").perform_async(user_id)`. It hooks into the fourth layer of the dispatch chain (`lib/sidekiq/processor.rb:125`) and simply yields when the payload has no `profile` (`lib/sidekiq/profiler.rb:21`). Results go to the Redis hash `"#{token}-#{jid}"` plus a `profiles` sorted set, with `EXPIRE 86400` (`lib/sidekiq/profiler.rb:8`); only successful jobs are stored, and failures retry as usual (`lib/sidekiq/profiler.rb:48`). Three constraints: install `gem "vernier"` (Ruby 3.2.1+); never turn it on by default, since data is large and it slows execution; clicking View uploads to profiler.firefox.com, so set `config[:profile_store_url] = nil` in `config/routes.rb` if that is unacceptable.

**4. `Sidekiq::API` by hand.** `Queue#latency`, `Stats`, `SortedSet.new("retry")`, `ProcessSet` all live in `api.rb`. Note the header: the server never uses this API, and all data manipulation goes directly to Redis (`lib/sidekiq/api.rb:13`). It is an operations tool, not application code, and never iterate a `SortedSet` inside a job.

**5. Metrics.** `ExecutionTracker` flushes execution stats into `j|<bucket>` hashes, kept 8 hours at one-minute granularity and 3 days at ten-minute granularity (`lib/sidekiq/metrics/tracking.rb:54`); query with `Sidekiq::Metrics::Query#top_jobs` (`lib/sidekiq/metrics/query.rb:37`), which is what the Web UI Metrics tab uses. Failed jobs' durations are excluded from averages because their runtimes are unpredictable (`lib/sidekiq/metrics/tracking.rb:31`).

**6. `GC.stat` and allocation.** Not covered by the wiki, but the only way to separate a leak from fragmentation: `heap_live_slots` climbing monotonically is a real leak; `heap_live_slots` flat while RSS climbs is fragmentation or arenas; `total_allocated_objects` always climbing is normal.

```ruby
class HeapProbe
  include Sidekiq::Job
  def perform
    s = GC.stat
    warn [s[:heap_live_slots], s[:heap_allocated_pages], s[:malloc_increase_bytes], s[:gc_time]].inspect
  end
end
```

`pages` only growing with `live` flat is a fragmentation verdict: tune `MALLOC_ARENA_MAX` or switch to jemalloc instead of reading more application code.

</details>

## 六、Pro / Ent：买什么，不解决什么

四个付费能力都是"少写一点代码"，不是"多一层保证"。分清楚这一点，才不会在架构评审上把它们当成不变式。

| 能力 | 解决什么 | 明确不解决 |
| --- | --- | --- |
| Batches | 一组作业的完成回调、进度、失败聚合 | 回调不保证只跑一次；作业死掉批次永远不结束 |
| Rate Limiting | 跨进程共享的并发、桶、窗口限流 | 不是背压，不减队列长度 |
| Unique Jobs | 窗口内不重复入队 | 不是幂等，不阻止重复执行 |
| Expiring Jobs | 过期后不再开始执行 | 不打断正在跑的作业 |

**Batches** 给的是 `bid` 与 `on(:success, ...)`：一组并行作业全部完成后触发回调，成功后批次数据在 Redis 留 24 小时供轮询，未完成的 30 天后过期（`Batches.md`，"Linger and Expiration"）。三个明确不解决的问题：任一作业进 dead，整个批次永远不 success 也不跑回调（同页 "Death"）；手动删掉作业会让批次永远等一个不存在的作业，中止要用作业自己 cancel（同页 "Manually deleting a job for a batch"）；它跟 ActiveJob 不搭，ActiveJob 的 retry 在 Sidekiq 眼里是成功，批次会提前判定完成（同页 "Notes"）。另外别给批次里的作业关 retry，失败了作业就消失，批次再也不可能成功。

**Rate Limiting** 的接口是 `Sidekiq::Limiter.concurrent`、`.bucket`、`.window`，跨所有连同一 Redis 的进程共享，阻塞等待而不轮询（`Ent-Rate-Limiting.md`，"Concurrent"）。它不是背压，理由就在 wiki 那段话里：并发限流器不限制从队列取走多少作业，20 个线程照样取 20 个，只有 5 个能进 `within_limit` 块，其余 15 个等到 `wait_timeout` 抛 `OverLimit` 并重试（同页）。也就是说队列长度、latency、worker 占用都不会因为它下降，被限住的作业只是"执行但没干活"。真正的背压是减并发、延迟投递，或在 client 侧直接拒绝。代价：限流对 Redis 特别重，量大时配独立 Redis（同页 "Redis"）；限流器对时钟敏感，所有机器必须 NTP。

**Unique Jobs** 的键是 `(class, args, queue)`，`unique_for` 必填且窗口必须有限长，否则进程崩溃留下的锁永不释放（`Ent-Unique-Jobs.md`）。wiki 对它的定位写得很直白："best effort, not a 100% guarantee"。三个细节：定时作业的窗口包含 delay，`perform_in(1.hour)` 加 `unique_for: 10.minutes` 就是 70 分钟；重试中的作业仍持锁，手动从 retry 集合删掉不释放锁；自动进 dead 会释放锁，手动 kill 不会。`unique_until: :start` 用"开始执行前解锁"换掉完成与解锁之间的竞态，代价是失败的作业不重新取锁、可能被重复入队。

它挡不住执行层面的重复：unique 只作用于 push 那一刻，而 at-least-once 意味着同一次 push 也可能跑两次（`Best-Practices.md` 第 2 条）。幂等要靠数据库唯一约束、`INSERT ... ON CONFLICT`、状态机的前置条件判断，不能靠 unique 锁。

**Expiring Jobs** 只保证"过期前开始执行"，`expires_in` 必须是相对时间，已经开始跑的作业不会被打断（`Pro-Expiring-Jobs.md`）。它认识定时作业：两小时后执行、一小时过期，实际是三小时后过期（同页）。一个反直觉的边角：批次里过期的作业算成功，批次也计为成功（同页 "Caveats"）。

| 需求 | 买 | 自己写 |
| --- | --- | --- |
| 一组作业完成后回调 | Batches | Redis 计数加 `DECR`，"谁是最后一个"的竞态自己处理 |
| 第三方 API 限速 | `Sidekiq::Limiter` | Redis 令牌桶加 Lua，注意时钟与集群 |
| 不重复入队 | Unique Jobs（best effort） | `SET NX EX` 加释放策略，同样是 best effort |
| 过期即丢弃 | Expiring Jobs | `perform` 开头比 `enqueued_at + ttl`，无额外状态 |

最后一行的"自己写"其实更可靠：判断放在 `perform` 第一行，不需要额外 Redis 键，也不依赖 Pro 的 fetch 路径。买的价值在"少写代码加有人支持"，不在"更强的保证"。

<details markdown="1">
<summary>English</summary>

All four paid features let you write less code; none adds a guarantee. Keeping that straight stops them from becoming invariants in a design review.

| Feature | Solves | Explicitly does not solve |
| --- | --- | --- |
| Batches | completion callback, progress and failure rollup for a group | callbacks are not once-only; a dead job means the batch never ends |
| Rate Limiting | cross-process shared concurrency, bucket and window limits | not backpressure, does not shorten the queue |
| Unique Jobs | no duplicate enqueue inside a window | not idempotency, does not prevent duplicate execution |
| Expiring Jobs | no execution that starts after expiry | does not interrupt a running job |

**Batches** gives you a `bid` and `on(:success, ...)`: a callback once a set of parallel jobs completes. Successful batch data lingers 24 hours for polling; unfinished batches expire after 30 days (`Batches.md`, "Linger and Expiration"). Three things it does not solve: any job that dies means the batch never succeeds and the callback never runs (same page, "Death"); deleting a job by hand leaves the batch waiting forever, so cancel through the job instead (same page, "Manually deleting a job for a batch"); and it does not work well with ActiveJob, because an ActiveJob retry looks like success and the batch finishes early (same page, "Notes"). Also never disable retries on batch jobs: the failing job disappears and the batch can never succeed.

**Rate Limiting** is `Sidekiq::Limiter.concurrent`, `.bucket` and `.window`, shared by every process on the same Redis, blocking instead of polling (`Ent-Rate-Limiting.md`, "Concurrent"). Why it is not backpressure is in the wiki's own sentence: the concurrent limiter does not limit how many jobs are taken from the queue. Twenty threads still take twenty jobs; only five enter `within_limit` while fifteen wait up to `wait_timeout`, then raise `OverLimit` and retry (same page). Queue depth, latency and worker occupancy do not drop, so the throttled jobs are "executing without working". Real backpressure means lower concurrency, delayed enqueue, or rejection on the client. Cost: rate limiting is unusually hard on Redis, so give it its own instance at scale (same page, "Redis"), and limiters are clock-sensitive, so every machine needs NTP.

**Unique Jobs** keys on `(class, args, queue)`; `unique_for` is mandatory and the window must be finite, or a crashed process leaves a lock forever (`Ent-Unique-Jobs.md`). The wiki states its status plainly: "best effort, not a 100% guarantee". Three details: a scheduled job's window includes the delay, so `perform_in(1.hour)` with `unique_for: 10.minutes` is 70 minutes; a job awaiting retry still holds the lock, and removing it from the retry set by hand does not release it; a job that dies automatically releases the lock, a manually killed one does not. `unique_until: :start` trades the finish/unlock race for the risk that a failed job does not reacquire the lock and can be enqueued twice.

What it cannot stop is execution-level duplication: uniqueness applies at `push`, while at-least-once means one push can execute twice (`Best-Practices.md`, rule 2). Idempotency lives in database unique constraints, `INSERT ... ON CONFLICT`, or precondition checks in a state machine, not in a uniqueness lock.

**Expiring Jobs** guarantees only that a job starts before it expires; `expires_in` must be relative and a running job is never interrupted (`Pro-Expiring-Jobs.md`). It understands scheduled jobs: run in two hours with a one-hour expiry expires three hours from now (same page). One counter-intuitive corner: a job that expires inside a batch counts as success, and so does the batch (same page, "Caveats").

| Need | Buy | Write |
| --- | --- | --- |
| Callback when a group finishes | Batches | Redis counter plus `DECR`; you own the "who is last" race |
| Third-party API throttling | `Sidekiq::Limiter` | Redis token bucket in Lua; mind clocks and clusters |
| No duplicate enqueue | Unique Jobs (best effort) | `SET NX EX` plus a release policy, equally best effort |
| Drop jobs that expired | Expiring Jobs | compare `enqueued_at + ttl` at the top of `perform` |

The last row's DIY option is arguably more reliable: the check sits on the first line of `perform`, needs no extra Redis keys, and does not depend on Pro's fetch path. What you buy is less code and a support contract, not a stronger guarantee.

</details>

## 参考

- [Problems and Troubleshooting](https://github.com/sidekiq/sidekiq/wiki/Problems-and-Troubleshooting)、[Memory](https://github.com/sidekiq/sidekiq/wiki/Memory)、[Scaling](https://github.com/sidekiq/sidekiq/wiki/Scaling)、[FAQ](https://github.com/sidekiq/sidekiq/wiki/FAQ)、[Best Practices](https://github.com/sidekiq/sidekiq/wiki/Best-Practices)、[Signals](https://github.com/sidekiq/sidekiq/wiki/Signals)、[Profiling](https://github.com/sidekiq/sidekiq/wiki/Profiling)、[Iteration](https://github.com/sidekiq/sidekiq/wiki/Iteration)、[Job Format](https://github.com/sidekiq/sidekiq/wiki/Job-Format)、[Batches](https://github.com/sidekiq/sidekiq/wiki/Batches)、[Ent Rate Limiting](https://github.com/sidekiq/sidekiq/wiki/Ent-Rate-Limiting)、[Ent Unique Jobs](https://github.com/sidekiq/sidekiq/wiki/Ent-Unique-Jobs)、[Pro Expiring Jobs](https://github.com/sidekiq/sidekiq/wiki/Pro-Expiring-Jobs)、[Ent Multi-Process](https://github.com/sidekiq/sidekiq/wiki/Ent-Multi-Process)，访问日期 2026-12-08，wiki commit `28cef14`。
- 源码：`sidekiq 8.1.8`，`gem unpack sidekiq-8.1.8` 到 `/tmp/sidekiq-8.1.8/`；正文行号以该目录为准，文末索引给 permalink。

<details markdown="1">
<summary>English</summary>

- [Problems and Troubleshooting](https://github.com/sidekiq/sidekiq/wiki/Problems-and-Troubleshooting), [Memory](https://github.com/sidekiq/sidekiq/wiki/Memory), [Scaling](https://github.com/sidekiq/sidekiq/wiki/Scaling), [FAQ](https://github.com/sidekiq/sidekiq/wiki/FAQ), [Best Practices](https://github.com/sidekiq/sidekiq/wiki/Best-Practices), [Signals](https://github.com/sidekiq/sidekiq/wiki/Signals), [Profiling](https://github.com/sidekiq/sidekiq/wiki/Profiling), [Iteration](https://github.com/sidekiq/sidekiq/wiki/Iteration), [Job Format](https://github.com/sidekiq/sidekiq/wiki/Job-Format), [Batches](https://github.com/sidekiq/sidekiq/wiki/Batches), [Ent Rate Limiting](https://github.com/sidekiq/sidekiq/wiki/Ent-Rate-Limiting), [Ent Unique Jobs](https://github.com/sidekiq/sidekiq/wiki/Ent-Unique-Jobs), [Pro Expiring Jobs](https://github.com/sidekiq/sidekiq/wiki/Pro-Expiring-Jobs), [Ent Multi-Process](https://github.com/sidekiq/sidekiq/wiki/Ent-Multi-Process), accessed 2026-12-08, wiki commit `28cef14`.
- Source: `sidekiq 8.1.8`, unpacked with `gem unpack sidekiq-8.1.8` to `/tmp/sidekiq-8.1.8/`; line numbers refer to that directory and the index at the end gives permalinks.

</details>

<!-- source-index:begin -->

## 源码索引

对照版本：[`sidekiq/sidekiq@v8.1.8`](https://github.com/sidekiq/sidekiq/tree/v8.1.8)（Sidekiq 8.1.8）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `lib/sidekiq/api.rb` | L13、L25、L29、L34、L87、L109、L144、L153、L183、L324 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/api.rb#L13) |
| `lib/sidekiq/config.rb` | L15、L16、L19、L22 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/config.rb#L15) |
| `lib/sidekiq/job_util.rb` | L35、L61 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/job_util.rb#L35) |
| `lib/sidekiq/cli.rb` | L78、L81、L96、L406 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/cli.rb#L78) |
| `lib/sidekiq/profiler.rb` | L8、L21、L48 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/profiler.rb#L8) |
| `lib/sidekiq/launcher.rb` | L172、L174-L185、L235 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/launcher.rb#L172) |
| `lib/sidekiq/job/iterable.rb` | L277 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/job/iterable.rb#L277) |
| `lib/sidekiq/capsule.rb` | L60、L72 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/capsule.rb#L60) |
| `lib/sidekiq/fetch.rb` | L13、L39、L79 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/fetch.rb#L13) |
| `lib/sidekiq/scheduled.rb` | L175 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/scheduled.rb#L175) |
| `lib/sidekiq/worker_compatibility_alias.rb` | L12 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/worker_compatibility_alias.rb#L12) |
| `lib/sidekiq/job_logger.rb` | L19、L43 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/job_logger.rb#L19) |
| `lib/sidekiq/processor.rb` | L125 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/processor.rb#L125) |
| `lib/sidekiq/metrics/tracking.rb` | L31、L54 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/metrics/tracking.rb#L31) |
| `lib/sidekiq/metrics/query.rb` | L37 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/metrics/query.rb#L37) |

<!-- source-index:end -->
