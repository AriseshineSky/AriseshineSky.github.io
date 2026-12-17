---
title: "Sidekiq 的 Redis 数据模型：五种 key 决定了你能查什么"
date: 2026-12-08 23:00:00 +0800
categories: [sidekiq, redis]
tags: [sidekiq, redis, api, observability, data-model]
description: >-
  `queue:*` 是 list，`schedule`/`retry`/`dead` 是 sorted set，加上 `processes` 与 `stat:*`，一共五种结构。
  讲清每种 key 的写入点、`Sidekiq::API` 里对应的类、8.0 把 `*_at` 改成整数毫秒后的读写变化。钉 8.1.8。
---

> 本栏目第 4 篇 · 素材：[Using Redis](https://github.com/sidekiq/sidekiq/wiki/Using-Redis)、[Job Format](https://github.com/sidekiq/sidekiq/wiki/Job-Format)、[API](https://github.com/sidekiq/sidekiq/wiki/API)、[Monitoring](https://github.com/sidekiq/sidekiq/wiki/Monitoring)、[Memory](https://github.com/sidekiq/sidekiq/wiki/Memory)、[Problems and Troubleshooting](https://github.com/sidekiq/sidekiq/wiki/Problems-and-Troubleshooting)，访问日期 2026-12-08（wiki commit `28cef14`）。
> 专栏导航：[Sidekiq 从入门到精通](/learning/sidekiq/)。
> 源码：`sidekiq` 标签 `v8.1.8`，正文里的 `file:line` 均以此版本为准。
> 任务会不会因为这些 key 消失而丢失：见 [Sidekiq 会丢任务吗](/posts/sidekiq-lose-jobs/)。

Using Redis 页第一句是 "Sidekiq uses Redis to store all of its job and operational data"，然后直接跳到 `REDIS_URL` 与 `maxmemory-policy`，全文没列过一个 key。API 页按对象讲，`Queue`、`ScheduledSet`、`RetrySet`、`DeadSet`、`ProcessSet`、`Stats` 各一段，也没说这些对象背后是什么 Redis 类型。于是最常见的排障动作——连上 Redis 敲 `KEYS '*'`——没有文档可对照。

这篇按 key 重新排一遍：谁写、写什么、哪个类读、读出来的数字为什么可能不准。五种结构之外还有几个附属 key，单独一张表，因为它们正是"照 wiki 抄脚本却无效"的来源。

## TL;DR

- 五个家族：`queue:<name>` 是 list；`schedule`/`retry`/`dead` 是 sorted set；`processes` 是 set、`<identity>` 是 hash；`stat:*` 是字符串计数器。另有 `queues` set 当队列注册表。
- 入队只碰三处：`SADD queues`、`LPUSH queue:<name>`、有 `at` 时改走 `ZADD schedule`（`lib/sidekiq/client.rb:284-304`）；取活只有一条 `BRPOP`（`lib/sidekiq/fetch.rb:48`）。
- zset 的 score 一直是 **float 秒**，8.1.8 没改（`lib/sidekiq/client.rb:286`、`lib/sidekiq/job_retry.rb:206`）。8.0 改成整数毫秒的只是 payload 的 `created_at`/`enqueued_at`/`failed_at`/`retried_at`，`at` 参数仍是秒（`lib/sidekiq/job.rb:258-263`）。
- `schedule` 里的 payload **不含 `at` 字段**，时间只存在 score 上（`lib/sidekiq/client.rb:287-288`）；要读就用 `SortedEntry#at`（`lib/sidekiq/api.rb:610-612`）。
- `busy` 是心跳时刻的内存快照，`BEAT_PAUSE = 10`（`lib/sidekiq/launcher.rb:87`），而 wiki 与两处源码注释还写着 "5 seconds"（`lib/sidekiq/api.rb:1283-1288`、`lib/sidekiq/launcher.rb:204-206`）。

<details markdown="1">
<summary>English</summary>

- Five families: `queue:<name>` is a list; `schedule`/`retry`/`dead` are sorted sets; `processes` is a set with one `<identity>` hash per process; `stat:*` are string counters. A `queues` set acts as the registry.
- Enqueue touches three places: `SADD queues`, `LPUSH queue:<name>`, or `ZADD schedule` when `at` is present (`lib/sidekiq/client.rb:284-304`); fetching is one `BRPOP` (`lib/sidekiq/fetch.rb:48`).
- Sorted-set scores have always been **float seconds**, including 8.1.8 (`lib/sidekiq/client.rb:286`, `lib/sidekiq/job_retry.rb:206`). The 8.0 millisecond change only covered the payload fields `created_at`/`enqueued_at`/`failed_at`/`retried_at`; the `at` argument is still seconds (`lib/sidekiq/job.rb:258-263`).
- A job inside `schedule` carries **no `at` field**; the time lives only in the score (`lib/sidekiq/client.rb:287-288`). Read it with `SortedEntry#at` (`lib/sidekiq/api.rb:610-612`).
- `busy` is an in-memory snapshot from heartbeat time, `BEAT_PAUSE = 10` (`lib/sidekiq/launcher.rb:87`), while the wiki and two source comments still say "5 seconds" (`lib/sidekiq/api.rb:1283-1288`, `lib/sidekiq/launcher.rb:204-206`).

</details>

## 一、五种 key 一览

所有 key 名都是代码里写死的字符串，没有可配置前缀——Using Redis 因此明确写 "Cluster is NOT appropriate for Sidekiq"，理由是 "a few very hot keys which are constantly changing"。

| key 模式 | 类型 | 谁写 | 谁读 | 对应的 Ruby 类 |
| --- | --- | --- | --- | --- |
| `queues` | set | `SADD`（`lib/sidekiq/client.rb:295`） | `SSCAN` 列队列（`lib/sidekiq/api.rb:293-295`） | `Sidekiq::Queue.all` |
| `queue:<name>` | list | `LPUSH`（`lib/sidekiq/client.rb:301`） | `BRPOP`（`lib/sidekiq/fetch.rb:48`） | `Sidekiq::Queue` |
| `schedule` | zset | `ZADD`（`lib/sidekiq/client.rb:286`） | Lua `ZRANGE ... BYSCORE` + `ZREM`（`lib/sidekiq/scheduled.rb:13-21`） | `Sidekiq::ScheduledSet` |
| `retry` | zset | `ZADD`（`lib/sidekiq/job_retry.rb:206`） | 同一个 Lua（`lib/sidekiq/scheduled.rb:7`） | `Sidekiq::RetrySet` |
| `dead` | zset | `ZADD`（`lib/sidekiq/job_retry.rb:290`、`lib/sidekiq/processor.rb:179`） | 只有 Web UI 与 API | `Sidekiq::DeadSet` |
| `processes` | set | `SADD`（`lib/sidekiq/launcher.rb:176`） | `SSCAN`（`lib/sidekiq/api.rb:1041-1046`） | `Sidekiq::ProcessSet` |
| `<identity>` | hash | `HSET` 七个字段（`lib/sidekiq/launcher.rb:178-185`） | `HMGET`（`lib/sidekiq/api.rb:998-1002`） | `Sidekiq::Process` |
| `stat:processed`、`stat:failed` | string | `INCRBY`（`lib/sidekiq/launcher.rb:127`、`131`） | `GET`（`lib/sidekiq/api.rb:147-148`） | `Sidekiq::Stats` |

后三种是运维面的：`processes` 与 `<identity>` 回答"谁在跑"，`stat:*` 回答"跑了多少"，都不属于某一条作业。另外四个 key 排障时一定会遇到：

| key 模式 | 类型 | 谁写 | 谁读 |
| --- | --- | --- | --- |
| `<identity>:work` | hash | 心跳 `UNLINK` + `HSET`（`lib/sidekiq/launcher.rb:158-166`） | `Sidekiq::WorkSet#each`（`lib/sidekiq/api.rb:1260-1281`） |
| `<identity>-signals` | list | `LPUSH`（`lib/sidekiq/api.rb:1227-1233`） | 心跳 `RPOP`（`lib/sidekiq/launcher.rb:186`） |
| `stat:processed:<YYYY-MM-DD>` | string | `INCRBY` + `EXPIRE`（`lib/sidekiq/launcher.rb:128-129`） | `Sidekiq::Stats::History`（`lib/sidekiq/api.rb:243-262`） |
| `paused` | set | 只有 Pro 写；OSS 的 `Queue#paused?` 恒为 `false`（`lib/sidekiq/api.rb:315-317`） | `SISMEMBER`（`lib/sidekiq/api.rb:118`） |

同理还有 `it-<jid>`（IterableJob 取消标记，`lib/sidekiq/client.rb:64-73`）与 `dear-leader`（Enterprise leader，`lib/sidekiq/api.rb:1099-1105`）：一个版本写、另一个版本只读。

<details markdown="1">
<summary>English</summary>

Every key name is a hard-coded string with no configurable prefix, which is why Using Redis states "Cluster is NOT appropriate for Sidekiq": Sidekiq "has a few very hot keys which are constantly changing".

| Key pattern | Type | Writer | Reader | Ruby class |
| --- | --- | --- | --- | --- |
| `queues` | set | `SADD` (`lib/sidekiq/client.rb:295`) | `SSCAN` for listings (`lib/sidekiq/api.rb:293-295`) | `Sidekiq::Queue.all` |
| `queue:<name>` | list | `LPUSH` (`lib/sidekiq/client.rb:301`) | `BRPOP` (`lib/sidekiq/fetch.rb:48`) | `Sidekiq::Queue` |
| `schedule` | zset | `ZADD` (`lib/sidekiq/client.rb:286`) | Lua `ZRANGE ... BYSCORE` + `ZREM` (`lib/sidekiq/scheduled.rb:13-21`) | `Sidekiq::ScheduledSet` |
| `retry` | zset | `ZADD` (`lib/sidekiq/job_retry.rb:206`) | The same Lua (`lib/sidekiq/scheduled.rb:7`) | `Sidekiq::RetrySet` |
| `dead` | zset | `ZADD` (`lib/sidekiq/job_retry.rb:290`, `lib/sidekiq/processor.rb:179`) | Web UI and API only | `Sidekiq::DeadSet` |
| `processes` | set | `SADD` (`lib/sidekiq/launcher.rb:176`) | `SSCAN` (`lib/sidekiq/api.rb:1041-1046`) | `Sidekiq::ProcessSet` |
| `<identity>` | hash | `HSET` of seven fields (`lib/sidekiq/launcher.rb:178-185`) | `HMGET` (`lib/sidekiq/api.rb:998-1002`) | `Sidekiq::Process` |
| `stat:processed`, `stat:failed` | string | `INCRBY` (`lib/sidekiq/launcher.rb:127`, `131`) | `GET` (`lib/sidekiq/api.rb:147-148`) | `Sidekiq::Stats` |

The last three are operational: `processes` and `<identity>` answer "who is running", `stat:*` answers "how much ran". Four more keys appear in every incident:

| Key pattern | Type | Writer | Reader |
| --- | --- | --- | --- |
| `<identity>:work` | hash | `UNLINK` + `HSET` in the heartbeat (`lib/sidekiq/launcher.rb:158-166`) | `Sidekiq::WorkSet#each` (`lib/sidekiq/api.rb:1260-1281`) |
| `<identity>-signals` | list | `LPUSH` (`lib/sidekiq/api.rb:1227-1233`) | `RPOP` in the heartbeat (`lib/sidekiq/launcher.rb:186`) |
| `stat:processed:<YYYY-MM-DD>` | string | `INCRBY` + `EXPIRE` (`lib/sidekiq/launcher.rb:128-129`) | `Sidekiq::Stats::History` (`lib/sidekiq/api.rb:243-262`) |
| `paused` | set | Pro only; OSS `Queue#paused?` is always `false` (`lib/sidekiq/api.rb:315-317`) | `SISMEMBER` (`lib/sidekiq/api.rb:118`) |

The same pattern covers `it-<jid>` (IterableJob cancellation, `lib/sidekiq/client.rb:64-73`) and `dear-leader` (Enterprise leader, `lib/sidekiq/api.rb:1099-1105`): one edition writes what the other merely reads.

</details>

## 二、`queue:<name>`：`LPUSH` 入队，`BRPOP` 取活

入队只有一个方法，两分支（`lib/sidekiq/client.rb:283-305`），无 `at` 的那支是队列的全部写入逻辑：

```ruby
def atomic_push(conn, payloads)
  if payloads.first.key?("at")
    conn.zadd("schedule", payloads.flat_map { |hash|
      at = hash["at"].to_s
      # ActiveJob sets enqueued_at but the job has not been enqueued yet
      hash = hash.except("enqueued_at", "at")
      [at, Sidekiq.dump_json(hash)]
    })
  else
    now = ::Process.clock_gettime(::Process::CLOCK_REALTIME, :millisecond) # milliseconds since the epoch
    grouped_queues = payloads.group_by { |job| job["queue"] }
    conn.sadd("queues", grouped_queues.keys)
    grouped_queues.each do |queue, grouped_payloads|
      to_push = grouped_payloads.map { |entry|
        entry["enqueued_at"] = now
        Sidekiq.dump_json(entry)
      }
      conn.lpush("queue:#{queue}", to_push)
    end
  end
end
```

`LPUSH` 压表头、`BRPOP` 取表尾，合起来就是 FIFO：表尾是最老的一条，也是下一个被取走的。这条顺序决定两件事。队列长度就是 `LLEN`（`lib/sidekiq/api.rb:310-312`）；延迟是"现在减去表尾那条的入队时间"，读法是一行 `LINDEX queue:<name> -1` 加解析（`lib/sidekiq/api.rb:324-332`）。而 `Sidekiq::Queue#each` 从表头往后翻页，每页 50 条 `LRANGE`（`lib/sidekiq/api.rb:334-357`），所以 `Sidekiq::Queue.new.first` 拿到的是**最新**入队的那条，查最老的要自己 `lindex -1`。

`queues` 这个 set 只在 `atomic_push` 里 `SADD`，只有 `Queue#clear` 会 `SREM`（`lib/sidekiq/api.rb:370-378`）；清空后的队列名字还在，`Queue.all` 照样列出它，因为它就是 `SSCAN queues`。删单条是 `LREM queue:<name> 1 <payload>`（`lib/sidekiq/api.rb:530-535`），O(n)——在十万条的队列上从 Web UI 删一条慢是 list 的代价，不是 bug。`push_bulk` 复用同一条路，按队列分组后一次 `LPUSH` 塞多个值，整批仍是一条 pipeline，里面没有 `MULTI`（`lib/sidekiq/client.rb:297-302`）。

<details markdown="1">
<summary>English</summary>

Enqueueing is one method with two branches (`lib/sidekiq/client.rb:283-305`), quoted above; the non-`at` branch is the entire queue write path. `LPUSH` writes at the head and `BRPOP` reads from the tail, which gives FIFO: the tail holds the oldest job and is popped next. Two consequences. Queue length is `LLEN` (`lib/sidekiq/api.rb:310-312`), and latency is "now minus the tail entry's enqueue time", read with a single `LINDEX queue:<name> -1` plus a JSON parse (`lib/sidekiq/api.rb:324-332`). Meanwhile `Sidekiq::Queue#each` pages forward from the head, 50 entries per `LRANGE` (`lib/sidekiq/api.rb:334-357`), so `Sidekiq::Queue.new.first` is the **newest** job; the oldest needs an explicit `lindex -1`.

The `queues` set is only `SADD`-ed in `atomic_push`, and only `Queue#clear` removes a member (`lib/sidekiq/api.rb:370-378`); an emptied queue keeps its name and `Queue.all` still lists it, because that is just `SSCAN queues`. Deleting one job is `LREM queue:<name> 1 <payload>` (`lib/sidekiq/api.rb:530-535`), O(n) — slow deletion from a 100k queue is a property of lists, not a bug. `push_bulk` reuses the path, grouping by queue and pushing several values per `LPUSH`; the batch is still one pipeline with no `MULTI` (`lib/sidekiq/client.rb:297-302`).

</details>

## 三、`schedule`/`retry`/`dead`：score 是时间

三个 zset 的 score 都是 Unix 时间戳，单位秒、类型 float。源码注释很直白："A job's score in Redis is the time at which it should be processed"（`lib/sidekiq/scheduled.rb:30`）。写入点各一个：

- `schedule`：client 侧，`at` 存在时 `ZADD schedule <at> <json>`，并先把 `at`/`enqueued_at` 从 payload 删掉（`lib/sidekiq/client.rb:284-291`）。**所以 schedule 里的 job 没有 `at` 字段**，时间只活在 score 上。
- `retry`：`retry_at = Time.now.to_f + delay + jitter`，再 `ZADD retry retry_at.to_s payload`（`lib/sidekiq/job_retry.rb:202-207`）；`delay` 是 `(count ** 4) + 15` 或 `sidekiq_retry_in` 的返回值，`jitter` 是 `rand(10 * (count + 1))`（`lib/sidekiq/job_retry.rb:238-239`）。
- `dead`：`now = Time.now.to_f`，然后一个 `MULTI` 发三条：`ZADD dead now payload`、`ZREMRANGEBYSCORE dead -inf (now - 180天)`、`ZREMRANGEBYRANK dead 0 -10000`（`lib/sidekiq/job_retry.rb:288-294`）；JSON 解析失败那条路一样（`lib/sidekiq/processor.rb:173-186`）。

搬运用 Lua，一次一条（`lib/sidekiq/scheduled.rb:13-21`）：

```lua
local key, now = KEYS[1], ARGV[1]
local jobs = redis.call("zrange", key, "-inf", now, "byscore", "limit", 0, 1)
if jobs[1] then
  redis.call("zrem", key, jobs[1])
  return jobs[1]
end
```

`now` 由 Ruby 传 `Time.now.to_f.to_s`（`lib/sidekiq/scheduled.rb:38`）。一条一条搬是为了"pop 与 push 之间出错最多丢一条"（注释在 `lib/sidekiq/scheduled.rb:32-35`）。`schedule` 与 `retry` 共用这段代码，集合列表是 `SETS = %w[retry schedule]`（`lib/sidekiq/scheduled.rb:7`），dead 不在其中——dead 里的作业永远不会自动复活。

API 侧三处行为和 score 直接相关。`JobSet#each` 从 `page = -1` 起往上翻，先取最后 50 个（分数最高）再 `reverse_each` 倒着 yield（`lib/sidekiq/api.rb:771-790`），所以 `ScheduledSet.new.first` 是**最远**的一条，要最早的一条得用 `fetch(0..Float::INFINITY)`，走 `ZRANGE ... BYSCORE` 升序返回（`lib/sidekiq/api.rb:799-822`）。`SortedEntry#score` 是 `Float(@score)`、`#at` 是 `Time.at(score).utc`（`lib/sidekiq/api.rb:601-612`）。`remove_job` 用 `MULTI` 先 `ZRANGE` 同分段再 `ZREMRANGEBYSCORE` 整段删，把不匹配的同分成员 `ZADD` 放回去（`lib/sidekiq/api.rb:835-877`）——同一个 score 上有多个作业时，删一个会短暂把其余的取出再写回。

<details markdown="1">
<summary>English</summary>

All three sets use a Unix timestamp in seconds, typed float, as the score: "A job's score in Redis is the time at which it should be processed" (`lib/sidekiq/scheduled.rb:30`). One writer each:

- `schedule`: on the client, `at` becomes `ZADD schedule <at> <json>` after stripping `at`/`enqueued_at` from the payload (`lib/sidekiq/client.rb:284-291`), so **a scheduled job has no `at` field** and the time exists only in the score.
- `retry`: `retry_at = Time.now.to_f + delay + jitter`, then `ZADD retry retry_at.to_s payload` (`lib/sidekiq/job_retry.rb:202-207`); `delay` is `(count ** 4) + 15` or whatever `sidekiq_retry_in` returned, `jitter` is `rand(10 * (count + 1))` (`lib/sidekiq/job_retry.rb:238-239`).
- `dead`: `now = Time.now.to_f`, then one `MULTI` with `ZADD dead now payload`, `ZREMRANGEBYSCORE dead -inf (now - 180 days)` and `ZREMRANGEBYRANK dead 0 -10000` (`lib/sidekiq/job_retry.rb:288-294`); the malformed-JSON path does the same (`lib/sidekiq/processor.rb:173-186`).

Movement is the Lua above, one job at a time (`lib/sidekiq/scheduled.rb:13-21`), with `Time.now.to_f.to_s` passed from Ruby (`lib/sidekiq/scheduled.rb:38`). One at a time bounds the damage: a crash between pop and push risks a single job (`lib/sidekiq/scheduled.rb:32-35`). `schedule` and `retry` share this code via `SETS = %w[retry schedule]` (`lib/sidekiq/scheduled.rb:7`); dead is absent, so dead jobs never revive on their own.

Three API behaviours follow. `JobSet#each` starts at `page = -1` and walks backwards, taking the last 50 entries and yielding them with `reverse_each` (`lib/sidekiq/api.rb:771-790`), so `ScheduledSet.new.first` is the **farthest** entry; the earliest needs `fetch(0..Float::INFINITY)`, which uses `ZRANGE ... BYSCORE` ascending (`lib/sidekiq/api.rb:799-822`). `SortedEntry#score` is `Float(@score)` and `#at` is `Time.at(score).utc` (`lib/sidekiq/api.rb:601-612`). `remove_job` runs a `MULTI` that `ZRANGE`s the score and `ZREMRANGEBYSCORE`s the group, then `ZADD`s non-matching siblings back (`lib/sidekiq/api.rb:835-877`), so deleting one of several equal-score jobs briefly removes and restores the others.

</details>

## 四、`processes` 与心跳：一个进程一个 key

进程身份是三个字段拼的字符串（`lib/sidekiq/component.rb:74-76`）：

```ruby
def identity
  @@identity ||= "#{hostname}:#{::Process.pid}:#{process_nonce}"
end
```

即 `hostname:pid:12位hex`。`hostname` 优先取 `ENV["DYNO"]`（`lib/sidekiq/component.rb:70-72`），因为 Heroku 上多个 dyno 同主机名；`process_nonce` 是 `SecureRandom.hex(6)` 的类变量。`identity` 是 memoize 的类变量，OSS 里没有 fork 后重置的钩子；Ent `sidekiqswarm` fork 后是否重复，wiki 未说明。

心跳每 10 秒一轮（`lib/sidekiq/launcher.rb:87-93`），每轮写四样：`UNLINK` + `HSET <identity>:work`（带 60 秒过期，`lib/sidekiq/launcher.rb:158-166`）；`SADD processes` 加 `HSET <identity>` 的 `info`/`concurrency`/`busy`/`beat`/`rtt_us`/`quiet`/`rss`，再 `EXPIRE 60`；最后 `RPOP <identity>-signals`（`lib/sidekiq/launcher.rb:174-187`）。四个要点：

1. **`expire 60` 是唯一的活性判据**。`kill -9` 之后 key 还会活 60 秒，Busy 页要多等一分钟才干净。`ProcessSet#cleanup` 用 `SET process_cleanup 1 NX EX 60` 限流，再对 `HGET <identity> info` 为 nil 的成员 `SREM`（`lib/sidekiq/api.rb:1017-1035`）；正常退出走 `clear_heartbeat`，先 `flush_stats` 再 `SREM processes` 加 `UNLINK <identity>:work`（`lib/sidekiq/launcher.rb:102-116`）。
2. **`quiet` 是字符串** `"true"`/`"false"`（`@done.to_s`，`lib/sidekiq/launcher.rb:184`），`Process#stopping?` 用 `== "true"` 判定（`lib/sidekiq/api.rb:1217-1219`）。TSTP 之后它立刻变真，但进程还在跑手上的作业：quiet 不等于停了。
3. **`beat` 是 float 秒**（`lib/sidekiq/launcher.rb:181`），不是 8.0 之后的整数毫秒；读回时 `beat.to_f`（`lib/sidekiq/api.rb:1006`）。`started_at` 同理（`lib/sidekiq/launcher.rb:258`）。
4. **信号走 list**：`Process#quiet!` 是 `LPUSH <identity>-signals "TSTP"` 加 `EXPIRE 60`（`lib/sidekiq/api.rb:1227-1233`），心跳末尾 `RPOP` 取回再 `Process.kill` 自己（`lib/sidekiq/launcher.rb:186`、`194`）。这是 API 能代替信号用于 Windows、JRuby、Heroku 的原因（API 页 Processes 一节）。

wiki 排障页那段清理"僵尸进程"的脚本写的是 `r.expire("#{pro}:workers", 60)`（Problems and Troubleshooting，末尾）。8.1 的 work key 已经是 `<identity>:work`（`lib/sidekiq/launcher.rb:159`），照抄只会延长一个不存在的 key；`expire(pro, 60)` 那行仍有效，进程 hash 的名字没变。另外 `to_data` 里的 `queues`/`weights` 标着 "TODO deprecated, remove in 9.0"（`lib/sidekiq/launcher.rb:264-269`），8.1.8 仍在写，判断某进程处理哪些队列应该读 `capsules`。

<details markdown="1">
<summary>English</summary>

A process identity joins three fields (`lib/sidekiq/component.rb:74-76`, code above): `hostname:pid:12-hex-nonce`. `hostname` prefers `ENV["DYNO"]` (`lib/sidekiq/component.rb:70-72`) because several Heroku dynos share a hostname; `process_nonce` is a memoized `SecureRandom.hex(6)`. `identity` is a memoized class variable with no post-fork reset in OSS; whether Enterprise `sidekiqswarm` duplicates it after `fork` is not documented on the wiki.

The heartbeat runs every 10 seconds (`lib/sidekiq/launcher.rb:87-93`) and writes four things: `UNLINK` plus `HSET <identity>:work` with a 60-second TTL (`lib/sidekiq/launcher.rb:158-166`); `SADD processes` plus `HSET <identity>` of `info`/`concurrency`/`busy`/`beat`/`rtt_us`/`quiet`/`rss` and `EXPIRE 60`; finally `RPOP <identity>-signals` (`lib/sidekiq/launcher.rb:174-187`). Four consequences:

1. **`expire 60` is the only liveness signal.** After `kill -9` the keys live on for 60 seconds, so the Busy page stays dirty for a minute. `ProcessSet#cleanup` throttles with `SET process_cleanup 1 NX EX 60` and `SREM`s members whose `HGET <identity> info` is nil (`lib/sidekiq/api.rb:1017-1035`); a clean exit goes through `clear_heartbeat`: `flush_stats`, then `SREM processes` and `UNLINK <identity>:work` (`lib/sidekiq/launcher.rb:102-116`).
2. **`quiet` is a string**, `"true"`/`"false"` (`@done.to_s`, `lib/sidekiq/launcher.rb:184`), compared with `== "true"` in `Process#stopping?` (`lib/sidekiq/api.rb:1217-1219`). After TSTP it flips at once while in-flight jobs keep running: quiet is not stopped.
3. **`beat` is float seconds** (`lib/sidekiq/launcher.rb:181`), not the post-8.0 integer milliseconds, read back with `beat.to_f` (`lib/sidekiq/api.rb:1006`); `started_at` likewise (`lib/sidekiq/launcher.rb:258`).
4. **Signals travel through a list**: `Process#quiet!` is `LPUSH <identity>-signals "TSTP"` plus `EXPIRE 60` (`lib/sidekiq/api.rb:1227-1233`), and the heartbeat ends with `RPOP` and a self-`Process.kill` (`lib/sidekiq/launcher.rb:186`, `194`). That is why the API can stand in for signals on Windows, JRuby and Heroku (API page, Processes).

The wiki's lingering-process cleanup snippet uses `r.expire("#{pro}:workers", 60)` (Problems and Troubleshooting, near the end). In 8.1 the work key is `<identity>:work` (`lib/sidekiq/launcher.rb:159`), so that line only touches a key that no longer exists; `expire(pro, 60)` still works because the process hash kept its name. Also note `to_data` marks `queues`/`weights` as "TODO deprecated, remove in 9.0" (`lib/sidekiq/launcher.rb:264-269`): 8.1.8 still writes them, and `capsules` is the field to read for "which queues does this process serve".

</details>

## 五、`stat:*` 与计数器：`busy` 为什么是估计值

`stat:processed` 与 `stat:failed` 只加不减。写入在心跳里（`lib/sidekiq/launcher.rb:118-137`）：`FAILURE.reset` 与 `PROCESSED.reset` 取走并清零计数，然后一条 pipeline 发 `INCRBY stat:processed`、`INCRBY stat:processed:<UTC 日期>`、`EXPIRE`（5 年，`lib/sidekiq/launcher.rb:13`）、`INCRBY stat:failed` 同三项。数据源是两个内存计数器（`lib/sidekiq/processor.rb:281-282`），在 `Processor#stats` 的 `ensure` 里自增（`lib/sidekiq/processor.rb:285-299`），所以一次崩溃最多丢一个心跳周期的计数，10 秒。清零只有一个入口：`Stats#reset` 发 `MSET stat:processed 0 stat:failed 0`（`lib/sidekiq/api.rb:214-227`）。`Stats::History` 靠按天的 key 画曲线（`lib/sidekiq/api.rb:243-262`）。`busy` 是另一回事，三条事实叠出来的估计值：

1. 进程 hash 里的 `busy` 是 `curstate.size`（`lib/sidekiq/launcher.rb:183`），`curstate` 是心跳那一刻 `WORK_STATE` 的拷贝（`lib/sidekiq/launcher.rb:153-155`）；两次心跳之间 10 秒，它不动。
2. `Stats#workers_size` 把所有 `<identity>` 的 `busy` 求和（`lib/sidekiq/api.rb:183-203`），包括已经死掉、hash 还没过期的进程：崩溃后 60 秒内偏高。
3. 心跳写入失败走 `rescue` 分支，只把计数补回内存，不重写 `busy`（`lib/sidekiq/launcher.rb:195-201`）：Redis 抖动时它停在旧值。

`Sidekiq::WorkSet#size` 也是同样的求和（`lib/sidekiq/api.rb:1289-1302`），注释自称 "only as accurate as Sidekiq's heartbeat, which happens every 5 seconds"，而代码是 10 秒（`lib/sidekiq/launcher.rb:87`）——6.x 的残留，`lib/sidekiq/launcher.rb:204-206` 的 RTT 注释也是同一句旧话。`enqueued` 也不含 retry 与 scheduled，只是所有 `queue:*` 的 `LLEN` 之和（`lib/sidekiq/api.rb:188-201`）；API 页 Stats 一节明确写 "does NOT include retries and scheduled jobs"。

<details markdown="1">
<summary>English</summary>

`stat:processed` and `stat:failed` only increase. The write is in the heartbeat (`lib/sidekiq/launcher.rb:118-137`): `FAILURE.reset` and `PROCESSED.reset` take and zero the in-memory counters, then one pipeline issues `INCRBY stat:processed`, `INCRBY stat:processed:<UTC date>`, `EXPIRE` (five years, `lib/sidekiq/launcher.rb:13`), and the same three for `failed`. The counters live at `lib/sidekiq/processor.rb:281-282` and are incremented in the `ensure` of `Processor#stats` (`lib/sidekiq/processor.rb:285-299`), so a crash loses at most one heartbeat period, 10 seconds. There is one reset path: `Stats#reset` issues `MSET stat:processed 0 stat:failed 0` (`lib/sidekiq/api.rb:214-227`). `Stats::History` reads the per-day keys (`lib/sidekiq/api.rb:243-262`). `busy` is an estimate produced by three facts:

1. The hash field is `curstate.size` (`lib/sidekiq/launcher.rb:183`), and `curstate` is a copy of `WORK_STATE` from heartbeat time (`lib/sidekiq/launcher.rb:153-155`); it does not move for 10 seconds.
2. `Stats#workers_size` sums `busy` over every `<identity>` (`lib/sidekiq/api.rb:183-203`), dead processes with unexpired hashes included: it reads high for up to 60 seconds after a crash.
3. A failed heartbeat write hits `rescue`, which restores counters in memory but does not rewrite `busy` (`lib/sidekiq/launcher.rb:195-201`), so Redis trouble freezes it at the old value.

`Sidekiq::WorkSet#size` sums the same fields (`lib/sidekiq/api.rb:1289-1302`) and its comment still claims "only as accurate as Sidekiq's heartbeat, which happens every 5 seconds" while the code sleeps 10 (`lib/sidekiq/launcher.rb:87`); the RTT comment at `lib/sidekiq/launcher.rb:204-206` repeats the stale figure. `enqueued` excludes retries and scheduled jobs and is just the sum of `LLEN` over `queue:*` (`lib/sidekiq/api.rb:188-201`); the API page says so outright.

</details>

## 六、8.0 的时间戳变化：整数毫秒，但不含 score 与 `at`

Job Format 页的 Changes 一节是一手材料：

> Before 8.0, Sidekiq used epoch seconds as a Float, `1234567890.123`, for all `*_at` timestamps. Sidekiq 8.0 changes all `*_at` timestamps to use Integer millseconds since epoch. Instead of `1234567890.123`, the value will be `1234567890123`. This was done to avoid floating point numbers (which have a long, sad history in JSON and JS).

原文说的是 payload 里的字段，实际范围比"所有时间"窄：

| 字段 | 8.1.8 的单位 | 写入点 | 读回 |
| --- | --- | --- | --- |
| `created_at` | 整数毫秒 | `lib/sidekiq/job_util.rb:61-66` | `lib/sidekiq/api.rb:507-509` |
| `enqueued_at` | 整数毫秒 | `lib/sidekiq/client.rb:293` | `lib/sidekiq/api.rb:501-505` |
| `failed_at`、`retried_at`、`discarded_at` | 整数毫秒 | `lib/sidekiq/job_retry.rb:170-176`、`193` | `lib/sidekiq/api.rb:489-499` |
| `at`（入参） | **秒**，float | `lib/sidekiq/job.rb:258-263` | 不读：写进 schedule 前已删（`lib/sidekiq/client.rb:287-288`） |
| zset score | **秒**，float | `lib/sidekiq/client.rb:286`、`lib/sidekiq/job_retry.rb:206` | `lib/sidekiq/api.rb:601-612` |
| `beat`、`started_at` | **秒**，float | `lib/sidekiq/launcher.rb:181`、`258` | `lib/sidekiq/api.rb:1006` |

兼容读靠类型判断而不是数值大小（`lib/sidekiq/api.rb:576-583`）：`is_a?(Float)` 走老格式 `Time.at(timestamp)`，否则按 `Time.at(ts / 1000, ts % 1000, :millisecond)` 解析；`calculate_latency` 用同一套分流（`lib/sidekiq/api.rb:22-36`）。这意味着脚本自己往 payload 塞一个**整数秒**的 `created_at` 会被当成毫秒，解析成 1970 年。

对自建监控与修数脚本的三条影响：

1. **score 不能和 `*_at` 相减**。`SortedEntry#at` 已经做了 `Time.at(score)`（`lib/sidekiq/api.rb:610-612`）；直接拿 `entry.score` 与 `entry["failed_at"]` 比大小会差 1000 倍，重试排序全错。
2. **`at` 参数仍是秒**。`perform_in(300)` 的 300 是秒，`perform_at(Time.now.to_f + 30)` 也是秒（`lib/sidekiq/job.rb:258-263`），而同一次调用写出的 `created_at` 是毫秒；算延迟时两个数不能混。
3. **`perform_bulk` 的示例也还是秒**：`at: [Time.now.to_f + 30, Time.now.to_f + 60]`（`lib/sidekiq/job.rb:330`），8.0 的改动没碰它。

<details markdown="1">
<summary>English</summary>

The Changes section of Job Format is the primary source, quoted above. It talks about payload fields, and the real scope is narrower than "all timestamps":

| Field | Unit in 8.1.8 | Writer | Reader |
| --- | --- | --- | --- |
| `created_at` | integer ms | `lib/sidekiq/job_util.rb:61-66` | `lib/sidekiq/api.rb:507-509` |
| `enqueued_at` | integer ms | `lib/sidekiq/client.rb:293` | `lib/sidekiq/api.rb:501-505` |
| `failed_at`, `retried_at`, `discarded_at` | integer ms | `lib/sidekiq/job_retry.rb:170-176`, `193` | `lib/sidekiq/api.rb:489-499` |
| `at` (argument) | **seconds**, float | `lib/sidekiq/job.rb:258-263` | never read: stripped before `ZADD` (`lib/sidekiq/client.rb:287-288`) |
| zset score | **seconds**, float | `lib/sidekiq/client.rb:286`, `lib/sidekiq/job_retry.rb:206` | `lib/sidekiq/api.rb:601-612` |
| `beat`, `started_at` | **seconds**, float | `lib/sidekiq/launcher.rb:181`, `258` | `lib/sidekiq/api.rb:1006` |

Compatibility is decided by type, not magnitude (`lib/sidekiq/api.rb:576-583`): `is_a?(Float)` takes the old `Time.at(timestamp)` path, anything else is parsed as `Time.at(ts / 1000, ts % 1000, :millisecond)`. `calculate_latency` splits the same way (`lib/sidekiq/api.rb:22-36`). A script that writes **integer seconds** into `created_at` therefore gets January 1970 back.

Three consequences for homemade monitoring and repair scripts:

1. **Never subtract a score from a `*_at` field.** `SortedEntry#at` already applies `Time.at(score)` (`lib/sidekiq/api.rb:610-612`); comparing `entry.score` with `entry["failed_at"]` is off by 1000x and misorders every retry.
2. **The `at` argument is still seconds.** `perform_in(300)` means 300 seconds and `perform_at(Time.now.to_f + 30)` is seconds too (`lib/sidekiq/job.rb:258-263`), while the `created_at` written by the same call is milliseconds; latency maths cannot mix them.
3. **The `perform_bulk` example is seconds as well**: `at: [Time.now.to_f + 30, Time.now.to_f + 60]` (`lib/sidekiq/job.rb:330`), untouched by the 8.0 change.

</details>

## 七、用 `Sidekiq::API` 自己查：四个片段

API 页的定位很直白："The Web UI uses the API exclusively - anything you can do in the UI can be scripted with the API"。四段都能直接用 `ruby` 跑，只依赖 `sidekiq` gem：

```ruby
require "sidekiq/api"

Sidekiq.configure_client do |config|
  config.redis = { url: ENV.fetch("REDIS_URL", "redis://localhost:6379/0") }
end
```

**1 队列长度与延迟**。`queue_summaries` 一条 pipeline 里对每个队列发 `LLEN`、`LINDEX -1`、`SISMEMBER paused`（`lib/sidekiq/api.rb:108-141`）：

```ruby
Sidekiq::Stats.new.queue_summaries.first(5).each do |q|
  printf("%-20s size=%-8d latency=%.1fs paused=%s\n", q.name, q.size, q.latency, q.paused?)
end
```

**2 scheduled 里最早的一条**。`each`/`first` 是从最高分往前翻的，要最早的一条必须走 `BYSCORE`：

```ruby
ss = Sidekiq::ScheduledSet.new
earliest = ss.fetch(0..Float::INFINITY).first      # 升序，见 api.rb:799-822
puts earliest ? "#{earliest.display_class} at #{earliest.at} jid=#{earliest.jid}" : "empty"
```

**3 找某个人的重试**。`scan` 在 Redis 侧按 glob 过滤原始 JSON，比全量 `select` 快得多（API 页 Scan 一节）：

```ruby
Sidekiq::RetrySet.new.scan("\"class\":\"ChargeCustomerJob\"").select { |job|
  job.args[0] == 42                                # 人的 id 在参数里，glob 看不到
}.each do |job|
  puts [job.jid, job.score, job["retry_count"], job["error_class"]].join(" ")
end
```

**4 清理 dead**。`DeadSet#kill` 自带裁剪，`#trim` 可以单独再裁一次（`lib/sidekiq/api.rb:939-948`）：

```ruby
ds = Sidekiq::DeadSet.new
ds.select { |job| job.display_class == "BrokenJob" && job.failed_at < Time.now - 7 * 86_400 }
  .each(&:delete)
ds.trim
puts "dead size = #{ds.size}"
```

四条注意：`scan`/`select` 都是无锁遍历，边删边扫会漏（API 页 Notes 写的 "without locks"、"best effort"）；`DeadSet#size` 是 `ZCARD`，随时会变；`job.delete` 在 sorted set 上走 `delete_by_jid`，先 `ZRANGE` 同分再比对 `jid`（`lib/sidekiq/api.rb:889-906`），别在十万条的 dead 里逐条删，宁可 `clear`；API 不该出现在应用代码里，源码第一段注释就把这条写死了（`lib/sidekiq/api.rb:9-16`）。

<details markdown="1">
<summary>English</summary>

The API page is explicit: "The Web UI uses the API exclusively - anything you can do in the UI can be scripted with the API". All four snippets run under plain `ruby` with the `sidekiq` gem (setup: `require "sidekiq/api"` plus `Sidekiq.configure_client { |c| c.redis = { url: ... } }`).

**1 Queue size and latency.** `queue_summaries` pipelines `LLEN`, `LINDEX -1` and `SISMEMBER paused` per queue (`lib/sidekiq/api.rb:108-141`); `printf` over the first five by size is enough for a dashboard.

**2 Earliest scheduled entry.** `each`/`first` walk from the highest score backwards, so the earliest needs `fetch(0..Float::INFINITY).first`, which returns ascending (`lib/sidekiq/api.rb:799-822`); `earliest.at` gives the time and `earliest.jid` the identity.

**3 One person's retries.** `scan("\"class\":\"ChargeCustomerJob\"")` filters raw JSON inside Redis, then `select { |job| job.args[0] == 42 }` narrows by argument — the glob cannot see into `args` (API page, Scan). Print `job.jid`, `job.score`, `job["retry_count"]`, `job["error_class"]`.

**4 Clean the dead set.** `DeadSet#kill` trims automatically and `#trim` can be called on its own (`lib/sidekiq/api.rb:939-948`); select the jobs you mean, `each(&:delete)`, then `ds.trim`.

Four caveats: `scan`/`select` are lock-free traversals and deletions during iteration get missed (API page Notes: "without locks", "best effort"); `DeadSet#size` is `ZCARD` and moves under you; `job.delete` on a sorted set goes through `delete_by_jid`, which `ZRANGE`s the score and compares `jid` (`lib/sidekiq/api.rb:889-906`), so prefer `clear` over deleting one by one in a 100k-entry set; and the API does not belong in application code, per the first comment in the file (`lib/sidekiq/api.rb:9-16`).

</details>

## 参考

- [Using Redis](https://github.com/sidekiq/sidekiq/wiki/Using-Redis)、[Job Format](https://github.com/sidekiq/sidekiq/wiki/Job-Format)、[API](https://github.com/sidekiq/sidekiq/wiki/API)、[Monitoring](https://github.com/sidekiq/sidekiq/wiki/Monitoring)、[Memory](https://github.com/sidekiq/sidekiq/wiki/Memory)、[Problems and Troubleshooting](https://github.com/sidekiq/sidekiq/wiki/Problems-and-Troubleshooting)，访问日期 2026-12-08，wiki commit `28cef14`；源码 `sidekiq` 标签 `v8.1.8`（`gem unpack sidekiq-8.1.8`），行号对 `lib/sidekiq/`

<details markdown="1">
<summary>English</summary>

- [Using Redis](https://github.com/sidekiq/sidekiq/wiki/Using-Redis), [Job Format](https://github.com/sidekiq/sidekiq/wiki/Job-Format), [API](https://github.com/sidekiq/sidekiq/wiki/API), [Monitoring](https://github.com/sidekiq/sidekiq/wiki/Monitoring), [Memory](https://github.com/sidekiq/sidekiq/wiki/Memory), [Problems and Troubleshooting](https://github.com/sidekiq/sidekiq/wiki/Problems-and-Troubleshooting), accessed 2026-12-08, wiki commit `28cef14`; source `sidekiq` tag `v8.1.8` (`gem unpack sidekiq-8.1.8`), line numbers refer to `lib/sidekiq/`.

</details>

<!-- source-index:begin -->

## 源码索引

对照版本：[`sidekiq/sidekiq@v8.1.8`](https://github.com/sidekiq/sidekiq/tree/v8.1.8)（Sidekiq 8.1.8）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `lib/sidekiq/client.rb` | L64-L73、L283-L305、L284-L291、L284-L304、L286、L287-L288、L293、L295、L297-L302、L301 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/client.rb#L64-L73) |
| `lib/sidekiq/fetch.rb` | L48 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/fetch.rb#L48) |
| `lib/sidekiq/job_retry.rb` | L170-L176、L202-L207、L206、L238-L239、L288-L294、L290 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/job_retry.rb#L170-L176) |
| `lib/sidekiq/job.rb` | L258-L263、L330 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/job.rb#L258-L263) |
| `lib/sidekiq/api.rb` | L9-L16、L22-L36、L108-L141、L118、L147-L148、L183-L203、L188-L201、L214-L227、L243-L262、L293-L295、L310-L312、L315-L317、L324-L332、L334-L357、L370-L378、L489-L499、L501-L505、L507-L509、L530-L535、L576-L583、L601-L612、L610-L612、L771-L790、L799-L822、L835-L877、L889-L906、L939-L948、L998-L1002、L1006、L1017-L1035、L1041-L1046、L1099-L1105、L1217-L1219、L1227-L1233、L1260-L1281、L1283-L1288、L1289-L1302 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/api.rb#L9-L16) |
| `lib/sidekiq/launcher.rb` | L13、L87、L87-L93、L102-L116、L118-L137、L127、L128-L129、L153-L155、L158-L166、L159、L174-L187、L176、L178-L185、L181、L183、L184、L186、L195-L201、L204-L206、L258、L264-L269 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/launcher.rb#L13) |
| `lib/sidekiq/scheduled.rb` | L7、L13-L21、L30、L32-L35、L38 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/scheduled.rb#L7) |
| `lib/sidekiq/processor.rb` | L173-L186、L179、L281-L282、L285-L299 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/processor.rb#L173-L186) |
| `lib/sidekiq/component.rb` | L70-L72、L74-L76 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/component.rb#L70-L72) |
| `lib/sidekiq/job_util.rb` | L61-L66 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/job_util.rb#L61-L66) |

<!-- source-index:end -->
