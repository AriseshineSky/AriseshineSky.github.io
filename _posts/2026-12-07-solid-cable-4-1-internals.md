---
title: "Solid Cable 4.1：一个队列表、两个游标，和裁剪的代价"
date: 2026-12-07 10:00:00 +0800
categories: [rails-talks, deployment]
tags: [rails-talks, railsworld, solid-cable, action-cable, websocket, polling]
description: >-
  Solid Cable 4.1 用一张表替掉 Redis：写走一个队列加一个写入线程（批量 insert_all），读走一个监听线程加两个游标
  （全局 last_id 与每频道 channel_last_id），裁剪按写入量比例触发。默认轮询 100ms、保留 1 天、每批 100 条。
  三个坑：写入异常静默丢广播、只写不裁、迟到订阅者拿不到历史。
---

> 本栏目第 2 篇 · 素材：[A deep dive into Solid Cable](https://www.youtube.com/watch?v=9WEABvHEKws)，Rails World 2026，Nick Pezza（Solid Cable 作者），26:39。
> 专栏导航：[Rails World 精读](/learning/rails-talks/)。
> 源码：`rails/solid_cable` 标签 `v4.1.0`，commit `1e4217e51d`（`git clone --branch v4.1.0`）。

Rails 8 把"默认不需要 Redis"当成卖点，但 `solid_cable` 的 README 一直只说"尽管有轮询，性能在多数场景下与 Redis 相当"。这句是声明，不是证据。这场 talk 的价值在于：作者本人把轮询的代价、批量的收益、裁剪的机制都摆出来了，而且 4.1.0 的代码可以对得上。

这篇文章对着 `v4.1.0` 的源码拆四个问题：为什么是一张表、写怎么变成批量、读怎么不重复、删怎么不拖垮写入。最后是三个从代码里读出来的坑——它们比性能数字更值得记住。

## TL;DR

- **写是异步的**：`broadcast` 只把消息塞进队列就返回，真正的 `INSERT` 在名为 `solid_cable_writer` 的线程里用一条 `insert_all` 批量完成（`lib/solid_cable/batched_broadcaster.rb:25-31`、`app/models/solid_cable/message.rb:21-27`）。
- **读靠两个游标**：适配器实例记住全局 `last_id`（启动时取 `MAX(id)`，所以不会重放旧消息），每个订阅频道再记一个 `channel_last_id`（防止同一个频道重复投递）（`lib/action_cable/subscription_adapter/solid_cable.rb:149-151`、`:157-170`）。
- **默认轮询 100ms**，保留 1 天，每批裁 100 条（`lib/solid_cable/configuration.rb:22-26`、`28-29`、`39-44`）——这三个默认值决定了你的表有多大。
- **裁剪按写入量比例触发**（`TRIM_MULTIPLIER = 2`），只有在写之后才会裁（`lib/solid_cable/trimming.rb:8`、`:11-13`）：**只读不写的部署永远不裁**。

<details markdown="1">
<summary>English · TL;DR</summary>

- **Writes are asynchronous.** `broadcast` enqueues and returns; the actual `INSERT` happens on the `solid_cable_writer` thread as one batched `insert_all` (`lib/solid_cable/batched_broadcaster.rb:25-31`, `app/models/solid_cable/message.rb:21-27`).
- **Reads use two cursors.** The adapter keeps a global `last_id` seeded from `MAX(id)` (so nothing is replayed at boot) and a per-channel `channel_last_id` (so nothing is delivered twice) (`lib/action_cable/subscription_adapter/solid_cable.rb:149-151`, `:157-170`).
- **Defaults:** 100ms polling, 1 day retention, trim batches of 100 (`lib/solid_cable/configuration.rb:22-26`, `28-29`, `39-44`) — these three numbers decide how big your table gets.
- **Trimming is proportional to writes** (`TRIM_MULTIPLIER = 2`) and only fires after a write (`lib/solid_cable/trimming.rb:8`, `:11-13`): a deployment that stops writing never trims.

</details>

## 一、一张表，两个索引，一个哈希列

安装生成的表只有四列：

```ruby
# lib/generators/solid_cable/install/templates/db/cable_schema.rb:2-9
create_table "solid_cable_messages", force: :cascade do |t|
  t.binary "channel", limit: 1024, null: false
  t.binary "payload", limit: 536870912, null: false
  t.datetime "created_at", null: false
  t.integer "channel_hash", limit: 8, null: false
  t.index ["channel_hash"], name: "index_solid_cable_messages_on_channel_hash"
  t.index ["created_at"], name: "index_solid_cable_messages_on_created_at"
end
```

两个索引各自服务一条查询，这是设计的关键：

- `channel_hash` 索引服务轮询：`WHERE channel_hash IN (...) AND id > last_id ORDER BY id`（`app/models/solid_cable/message.rb:10-13`）。
- `created_at` 索引服务裁剪：`WHERE created_at < retention.ago`（`app/models/solid_cable/message.rb:7-9`）。

`channel` 明明是 1024 字节的 binary，为什么还要一个 `channel_hash`？因为索引键要小。1024 字节的 channel 直接进 B-tree，索引页里放不下几个条目；换成 8 字节整数后，每个索引页能装几百个键。哈希的算法也很直接：

```ruby
# app/models/solid_cable/message.rb:31-33
def channel_hash_for(channel)
  Digest::SHA256.digest(channel.to_s).unpack1("q>")
end
```

`q>` 是把 SHA-256 的前 8 字节当**有符号**大端整数解，注释里给了理由：Postgres 与 SQLite 都不支持无符号整数（`app/models/solid_cable/message.rb:29-30`）。代价是理论上存在 2⁻⁶⁴ 量级的碰撞——不构成工程问题，但它意味着"哈希相等"就是"频道相同"，实现里没有任何二次校验。

<details markdown="1">
<summary>English · Section 1</summary>

Four columns, and each index serves exactly one query: `channel_hash` for polling (`message.rb:10-13`), `created_at` for trimming (`message.rb:7-9`). The 1024-byte `channel` column can't be an index key — an 8-byte integer can. The hash is SHA-256 truncated to 8 bytes and unpacked as a **signed** big-endian integer because Postgres and SQLite have no unsigned integers (`message.rb:29-33`). Collisions are a 2⁻⁶⁴ concern, not an engineering one, but note there is no secondary verification: equal hash means equal channel.

</details>

## 二、写：一个队列，一个线程，一次 `insert_all`

`broadcast` 不做 IO：

```ruby
# lib/solid_cable/batched_broadcaster.rb:25-31
def broadcast(channel, payload)
  message = Message.new(channel:, payload:)

  queue.enq message
rescue ClosedQueueError
  raise Stopped, "Solid Cable writer has stopped"
end
```

队列后面是一个线程和一个"批满或到期"的收集逻辑：先把当前队列里已有的全部取走（非阻塞），再等到截止时间，然后一次性 flush（`lib/solid_cable/batched_broadcaster.rb:53-76`）。flush 本身是一条 `insert_all`，整批共用一个 `created_at`：

```ruby
# app/models/solid_cable/message.rb:21-27
def broadcast_batch(broadcasts)
  created_at = Time.current
  insert_all broadcasts.map { |message|
    { created_at:, channel: message.channel,
      payload: message.payload, channel_hash: channel_hash_for(message.channel) }
  }
end
```

三个默认参数决定了批的形态：`writer_batch_size` 默认 4，`writer_batch_delay` 默认 0.001 秒（`lib/solid_cable/configuration.rb:60-67`）。注意批量**不是开关**：适配器永远构造 `BatchedBroadcaster`（`lib/action_cable/subscription_adapter/solid_cable.rb:50-54`），能调的只有批大小和批延迟。这也解释了 4.1 的收益从哪来——高并发广播时，N 次 `INSERT` 变成一次往返。

<details markdown="1">
<summary>English · Section 2</summary>

`broadcast` only enqueues (`batched_broadcaster.rb:25-31`). A writer thread drains whatever is queued, waits until a deadline, then flushes once (`:53-76`) as a single `insert_all` sharing one `created_at` (`message.rb:21-27`). Defaults: `writer_batch_size` 4, `writer_batch_delay` 0.001s (`configuration.rb:60-67`). Batching is not a flag — the adapter always builds a `BatchedBroadcaster` (`subscription_adapter/solid_cable.rb:50-54`); only the two knobs are configurable. That is where 4.1's gain comes from: N round trips become one.

</details>

## 三、读：一个监听线程，两个游标

读路径是一个线程一个循环：

```ruby
# lib/action_cable/subscription_adapter/solid_cable.rb:100-110
def listen
  loop do
    begin
      instance = interruptible { Rails.application.executor.run! }
      with_polling_volume { broadcast_messages }
    ensure
      instance.complete! if instance
    end

    interruptible { sleep ::SolidCable.polling_interval }
  end
```

启动时的游标种子是"当前最大 id"：

```ruby
# lib/action_cable/subscription_adapter/solid_cable.rb:149-151
def last_message_id
  ::SolidCable::Message.maximum(:id) || 0
end
```

这一行决定了语义：**进程起来之前写进表里的消息不会被重放**。这跟 Redis pub/sub 一致（无持久化投递），但和很多人对"数据库里还留着消息"的直觉相反。新订阅一个频道时也一样，游标直接设成当前最大 id（`lib/action_cable/subscription_adapter/solid_cable.rb:132-134`）：**迟到的订阅者拿不到历史**。

投递时的两级过滤：

```ruby
# lib/action_cable/subscription_adapter/solid_cable.rb:157-170（节选）
broadcastable(channels.keys, last_id).each do |message|
  should_broadcast_message = false
  channels.compute_if_present(message.channel_hash) do |channel_last_id|
    break if channel_last_id >= message.id

    should_broadcast_message = true
    message.id
  end

  broadcast(message) if should_broadcast_message
  self.last_id = message.id
end
```

`last_id` 是全局的：一次查询把所有订阅频道的增量一次捞出，游标推进到最后一条。`channel_last_id` 是每频道的：同一个频道如果被重复处理（重连、游标回退），`>= message.id` 会把它挡掉。两级游标的差别是这样：全局游标省查询，频道游标保正确性。

<details markdown="1">
<summary>English · Section 3</summary>

One thread, one loop, sleep `polling_interval` (`:100-110`). The cursor starts at `MAX(id)` (`:149-151`), which fixes the semantics: **messages written before the process started are never replayed**, and a newly subscribed channel gets cursor = current max id (`:132-134`), so **late subscribers never see history** — same as Redis pub/sub, contrary to what "the rows are still in the table" suggests. Dispatch filters twice: the global `last_id` keeps the query incremental, the per-channel `channel_last_id` blocks duplicates on reconnects (`:157-170`).

</details>

## 四、裁剪：按写入量比例，只有写才触发

裁剪不是定时任务，而是写入的副作用：

```ruby
# lib/solid_cable/trimming.rb:5-21（节选）
TRIM_MULTIPLIER = 2

def track_writes(count)
  trim_batches(count).times { async { TrimJob.perform_now } }
end

def trim_batches(count)
  trims_per_write = (1 / SolidCable.trim_batch_size.to_f) * TRIM_MULTIPLIER
  batches = (count * trims_per_write).floor
  overflow_batch_chance = count * trims_per_write - batches
  batches += 1 if rand < overflow_batch_chance
  batches
end
```

意图写在注释里：每写一笔，就尝试删掉两笔，只要还有旧数据就持续给消息数施加下行压力（`lib/solid_cable/trimming.rb:5-7`）。实现是"分数批次 + 随机向上取整"，避免每批都触发一次删除。真正删的时候用 `SKIP LOCKED` 取一批 id，再按 id 删除：

```ruby
# app/jobs/solid_cable/trim_job.rb:5-10
def perform(trim_batch_size: ::SolidCable.trim_batch_size)
  ::SolidCable::Message.transaction do
    ids = ::SolidCable::Message.trimmable.non_blocking_lock.
          limit(trim_batch_size).pluck(:id)
    ::SolidCable::Message.where(id: ids).delete_all
  end
end
```

而 `TrimJob.perform_now` 跑在一个**单线程**池上：`Concurrent::FixedThreadPool.new(1, max_queue: 100, fallback_policy: :discard)`（`lib/solid_cable/batched_broadcaster.rb:16`）。两件事因此是串行的：裁剪任务之间、以及裁剪与其它 `async` 工作之间。队列满了就丢——这是对的取舍（裁剪不该阻塞广播），但要意识到"高写入 + 大保留期"时，裁剪的吞吐上限就是这个线程。

<details markdown="1">
<summary>English · Section 4</summary>

Trimming is a side effect of writing: for every write, try to delete twice as many rows, with fractional batches and random rounding (`trimming.rb:5-21`). The delete takes a batch of ids with `SKIP LOCKED` (`trim_job.rb:5-10`). `TrimJob.perform_now` runs on a **single-thread** pool (`batched_broadcaster.rb:16`), so trims serialise with each other and with other async work; the queue discards on overflow. Correct trade-off — trimming must not block broadcasts — but the trim throughput ceiling is that one thread.

</details>

## 五、配置与默认值

| 选项 | 默认值 | 作用 |
| --- | --- | --- |
| `polling_interval` | `0.1.seconds` | 每个进程的轮询间隔，直接决定空闲时的查询量 |
| `message_retention` | `1.day` | 早于它的消息可被裁剪 |
| `autotrim` | `true` | 关掉就得自己排 `TrimJob.perform_later` |
| `trim_batch_size` | `100`（小于 2 时回退 100） | 每次裁剪的条数 |
| `writer_batch_size` | `4` | 一批的目标条数 |
| `writer_batch_delay` | `0.001.seconds` | 等第二批的最长时间 |
| `silence_polling?` | `true` | 把轮询 SQL 从日志里静音 |
| `use_skip_locked` | `true` | 支持 `FOR UPDATE SKIP LOCKED` 的库上启用 |
| `connects_to` | 无 | 把 cable 表放到独立数据库 |
| `reconnect_attempts` | `1` | 轮询失败重连次数 |
| `encrypt?` | `false` | 启用 Active Record 加密（MessagePack + 压缩） |

<details markdown="1">
<summary>English · Configuration defaults</summary>

All values quoted from `lib/solid_cable/configuration.rb`: `polling_interval` 0.1s (`:22-26`), `message_retention` 1 day (`:27-29`), `autotrim` true (`:31-35`), `trim_batch_size` 100 with a `< 2` fallback (`:37-44`), `writer_batch_size` 4 and `writer_batch_delay` 0.001s (`:60-67`), `silence_polling` true (`:16-20`), `use_skip_locked` true (`:46-49`), `encrypt` false. Durations are parsed from strings like `"1.day"` by splitting on the last dot (`:95-101`).

</details>

## 六、三个坑（都从代码里读出来）

**1. 写入异常 = 广播静默丢失。** flush 用 `Rails.error.report` 兜住异常（`lib/solid_cable/batched_broadcaster.rb:78-85`），也就是说：插入失败时，`broadcast` 早已返回，调用方不会看到异常。只有在错误订阅器里才能发现。如果你的实时功能承载业务状态（不是"刷新一下就好"的 UI），这一点必须单独度量。

**2. 只写不裁，或者只读不裁。** `autotrim` 只在写之后触发（`lib/solid_cable/batched_broadcaster.rb:81`）。一个小时后没人再写、但也没人再读的频道，旧行会一直躺在表里；反过来，靠 `message_retention` 保底也需要有人继续写。手工路径是 `SolidCable::TrimJob.perform_later`（`README.md:132`），注意内部自动裁剪用的是 `perform_now`，两者不是同一条路径。

**3. 轮询是常数成本。** 默认 100ms 意味着**每个进程每秒 10 次查询**，与消息量无关。10 个 web 进程就是 100 QPS 的空转 SQL。这不是 bug，是设计：要降就把 `polling_interval` 调大（牺牲延迟），或者把表放到独立数据库（`connects_to`）。也正因为它是常数成本，"Solid Cable 性能接近 Redis"这句话的成立条件其实是**广播频率足够高**——安静的应用里，你付的是延迟与空转查询。

<details markdown="1">
<summary>English · Three pitfalls read from the code</summary>

1. **Writer failure = silently dropped broadcasts.** Flush rescues and reports via `Rails.error.report` (`:78-85`); `broadcast` has already returned, so callers never see the error.
2. **Trim only happens after a write** (`:81`). A channel that goes quiet stops trimming; the manual path is `TrimJob.perform_later` (`README.md:132`), different from the internal `perform_now`.
3. **Polling is a constant cost**: 100ms means 10 queries/second **per process** regardless of traffic; ten web processes idle at ~100 QPS of SQL. Raise `polling_interval` (paying latency) or move the table to its own database via `connects_to`.

</details>

## 要做什么

| 场景 | 动作 |
| --- | --- |
| 从 Redis 迁过来 | 先量广播峰值与可接受延迟，再决定 `polling_interval`；`message_retention` 按"峰值消息/秒 × 保留秒数"估算表大小 |
| 多进程部署 | 记住每个进程都在轮询：进程数 × (1 / polling_interval) 就是空转 QPS |
| 广播里带大对象 | 换成发 id、让前端再拉：payload 列上限 512MB（`cable_schema.rb:4`）但表是你的 |
| 需要"迟到者也能看到历史" | Solid Cable 不提供（`add_channel` 直接把游标设到最新）——要么自己查表，要么换 ChronoCable（本仓库 4.1.0 里没有，talk 里预告为独立实验 gem） |
| 实时功能承载业务状态 | 接 `Rails.error` 订阅器，把写入失败的广播记成指标 |
| 长期不写入的频道 | 定时任务里排 `SolidCable::TrimJob.perform_later`，别指望 `autotrim` |

<details markdown="1">
<summary>English · What to do</summary>

| Situation | Action |
| --- | --- |
| Migrating from Redis | Measure peak broadcast rate and tolerable latency first; size the table as messages/sec × retention |
| Multi-process deployment | Every process polls: processes × (1 / polling_interval) is your idle QPS |
| Large payloads | Send ids, let clients fetch; the column allows 512MB, your table doesn't |
| Need history for late subscribers | Not provided (cursor is set to the newest id on subscribe) — query the table yourself or look at ChronoCable (not in 4.1.0, previewed as a separate experimental gem) |
| Realtime carries business state | Subscribe to `Rails.error` and count dropped broadcasts |
| Channels that go quiet | Schedule `SolidCable::TrimJob.perform_later`; `autotrim` won't fire without writes |

</details>

## 关于 talk 里的基准数字

Nick 在台上给了与 Redis 对比的延迟/吞吐数字，并说明 4.1 的优化让 Solid Cable "接近 Redis，有时超过"。这些数字**无法从仓库验证**：`v4.1.0` 里只有 `bench/` 的历史结果与 README 的叙述（`README.md:141-292`），没有可复现 v4.1.0 的脚本输出。本文因此只保留可验证的机制部分，把数字当作"演讲者声明"而不是结论。同理，talk 提到的"4.1 里对 Action Cable 本身的一处修复"，在 `solid_cable` 仓库里查不到（这个标签不含 CHANGELOG，且 Action Cable 不在本仓库内），要确认得看 rails/rails 的提交。

<details markdown="1">
<summary>English · On the talk's benchmark numbers</summary>

Nick presented Redis comparisons on stage. Those numbers are **not verifiable from the repository**: `v4.1.0` ships a `bench/` app and README prose (`README.md:141-292`) but nothing that reproduces them. This post therefore keeps only the verifiable mechanics. The same applies to the "one fix inside Action Cable" mentioned on stage — it cannot be located in this repo (no CHANGELOG at this tag, and Action Cable lives in rails/rails).

</details>

## 参考

- [A deep dive into Solid Cable](https://www.youtube.com/watch?v=9WEABvHEKws)，Rails World 2026，Nick Pezza
- 源码：`rails/solid_cable` `v4.1.0`，commit `1e4217e51d`
- 元数据登记：`_data/rails_talks.yml`；字幕归档路径 `talks/2026/9WEABvHEKws.md`（`ruby tools/rails_talks.rb fetch --id 9WEABvHEKws` 生成）

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/solid_cable@1e4217e51db6e116318804776d30c3f4c2b776a4`](https://github.com/rails/solid_cable/tree/1e4217e51db6e116318804776d30c3f4c2b776a4)（solid_cable v4.1.0）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `lib/solid_cable/batched_broadcaster.rb` | L16 | [查看](https://github.com/rails/solid_cable/blob/1e4217e51db6e116318804776d30c3f4c2b776a4/lib/solid_cable/batched_broadcaster.rb#L16) |
| `lib/solid_cable/batched_broadcaster.rb` | L25-L31 | [查看](https://github.com/rails/solid_cable/blob/1e4217e51db6e116318804776d30c3f4c2b776a4/lib/solid_cable/batched_broadcaster.rb#L25-L31) |
| `lib/solid_cable/batched_broadcaster.rb` | L53-L76 | [查看](https://github.com/rails/solid_cable/blob/1e4217e51db6e116318804776d30c3f4c2b776a4/lib/solid_cable/batched_broadcaster.rb#L53-L76) |
| `lib/solid_cable/batched_broadcaster.rb` | L78-L85 | [查看](https://github.com/rails/solid_cable/blob/1e4217e51db6e116318804776d30c3f4c2b776a4/lib/solid_cable/batched_broadcaster.rb#L78-L85) |
| `lib/solid_cable/batched_broadcaster.rb` | L81 | [查看](https://github.com/rails/solid_cable/blob/1e4217e51db6e116318804776d30c3f4c2b776a4/lib/solid_cable/batched_broadcaster.rb#L81) |
| `app/models/solid_cable/message.rb` | L7-L9 | [查看](https://github.com/rails/solid_cable/blob/1e4217e51db6e116318804776d30c3f4c2b776a4/app/models/solid_cable/message.rb#L7-L9) |
| `app/models/solid_cable/message.rb` | L10-L13 | [查看](https://github.com/rails/solid_cable/blob/1e4217e51db6e116318804776d30c3f4c2b776a4/app/models/solid_cable/message.rb#L10-L13) |
| `app/models/solid_cable/message.rb` | L21-L27 | [查看](https://github.com/rails/solid_cable/blob/1e4217e51db6e116318804776d30c3f4c2b776a4/app/models/solid_cable/message.rb#L21-L27) |
| `app/models/solid_cable/message.rb` | L29-L30 | [查看](https://github.com/rails/solid_cable/blob/1e4217e51db6e116318804776d30c3f4c2b776a4/app/models/solid_cable/message.rb#L29-L30) |
| `lib/action_cable/subscription_adapter/solid_cable.rb` | L50-L54 | [查看](https://github.com/rails/solid_cable/blob/1e4217e51db6e116318804776d30c3f4c2b776a4/lib/action_cable/subscription_adapter/solid_cable.rb#L50-L54) |
| `lib/action_cable/subscription_adapter/solid_cable.rb` | L132-L134 | [查看](https://github.com/rails/solid_cable/blob/1e4217e51db6e116318804776d30c3f4c2b776a4/lib/action_cable/subscription_adapter/solid_cable.rb#L132-L134) |
| `lib/action_cable/subscription_adapter/solid_cable.rb` | L149-L151 | [查看](https://github.com/rails/solid_cable/blob/1e4217e51db6e116318804776d30c3f4c2b776a4/lib/action_cable/subscription_adapter/solid_cable.rb#L149-L151) |
| `lib/solid_cable/configuration.rb` | L22-L26 | [查看](https://github.com/rails/solid_cable/blob/1e4217e51db6e116318804776d30c3f4c2b776a4/lib/solid_cable/configuration.rb#L22-L26) |
| `lib/solid_cable/configuration.rb` | L60-L67 | [查看](https://github.com/rails/solid_cable/blob/1e4217e51db6e116318804776d30c3f4c2b776a4/lib/solid_cable/configuration.rb#L60-L67) |
| `lib/solid_cable/trimming.rb` | L5-L7 | [查看](https://github.com/rails/solid_cable/blob/1e4217e51db6e116318804776d30c3f4c2b776a4/lib/solid_cable/trimming.rb#L5-L7) |
| `lib/solid_cable/trimming.rb` | L8 | [查看](https://github.com/rails/solid_cable/blob/1e4217e51db6e116318804776d30c3f4c2b776a4/lib/solid_cable/trimming.rb#L8) |
| `message.rb` | L7-L9 | [查看](https://github.com/rails/solid_cable/blob/1e4217e51db6e116318804776d30c3f4c2b776a4/message.rb#L7-L9) |
| `message.rb` | L10-L13 | [查看](https://github.com/rails/solid_cable/blob/1e4217e51db6e116318804776d30c3f4c2b776a4/message.rb#L10-L13) |
| `message.rb` | L21-L27 | [查看](https://github.com/rails/solid_cable/blob/1e4217e51db6e116318804776d30c3f4c2b776a4/message.rb#L21-L27) |
| `message.rb` | L29-L33 | [查看](https://github.com/rails/solid_cable/blob/1e4217e51db6e116318804776d30c3f4c2b776a4/message.rb#L29-L33) |
| `batched_broadcaster.rb` | L16 | [查看](https://github.com/rails/solid_cable/blob/1e4217e51db6e116318804776d30c3f4c2b776a4/batched_broadcaster.rb#L16) |
| `batched_broadcaster.rb` | L25-L31 | [查看](https://github.com/rails/solid_cable/blob/1e4217e51db6e116318804776d30c3f4c2b776a4/batched_broadcaster.rb#L25-L31) |
| `configuration.rb` | L60-L67 | [查看](https://github.com/rails/solid_cable/blob/1e4217e51db6e116318804776d30c3f4c2b776a4/configuration.rb#L60-L67) |
| `subscription_adapter/solid_cable.rb` | L50-L54 | [查看](https://github.com/rails/solid_cable/blob/1e4217e51db6e116318804776d30c3f4c2b776a4/subscription_adapter/solid_cable.rb#L50-L54) |
| `trimming.rb` | L5-L21 | [查看](https://github.com/rails/solid_cable/blob/1e4217e51db6e116318804776d30c3f4c2b776a4/trimming.rb#L5-L21) |
| `trim_job.rb` | L5-L10 | [查看](https://github.com/rails/solid_cable/blob/1e4217e51db6e116318804776d30c3f4c2b776a4/trim_job.rb#L5-L10) |
| `README.md` | L132 | [查看](https://github.com/rails/solid_cable/blob/1e4217e51db6e116318804776d30c3f4c2b776a4/README.md#L132) |
| `README.md` | L141-L292 | [查看](https://github.com/rails/solid_cable/blob/1e4217e51db6e116318804776d30c3f4c2b776a4/README.md#L141-L292) |
| `cable_schema.rb` | L4 | [查看](https://github.com/rails/solid_cable/blob/1e4217e51db6e116318804776d30c3f4c2b776a4/cable_schema.rb#L4) |

<!-- source-index:end -->
