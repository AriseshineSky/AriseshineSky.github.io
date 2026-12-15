---
title: "Active Job：perform_later 之后，参数被序列化成了什么"
date: 2026-12-14 11:45:00 -0600
categories: [rails, internals]
tags: [rails, activejob, serialization, globalid, retry, queue-adapter, background-jobs]
description: >-
  perform_later 只做三件事：实例化、enqueue、把 job 交给 adapter；真正跨进程传递的只有 serialize 出来的一份 hash
  （类名、参数、执行次数、locale、时区）。参数能不能传，取决于 GlobalID 能不能把它找回来——这就是 Active Job
  最常见的失败来源。
---

> 素材：`activejob` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 相关：[事务与回调](/posts/activerecord-transactions-callbacks/)（`after_commit` 里入队）、[Action Mailer](/posts/actionmailer-delivery-pipeline/)（`deliver_later` 就是 job）。

Active Job 是一个**序列化协议**，不是执行引擎：它把"类 + 参数"变成一份 JSON 友好的 hash，交给 adapter（Sidekiq、Solid Queue、async…），
再由 adapter 反向调用 `execute`。理解这份 hash，才能判断"这个参数能不能传""为什么重试次数不对""为什么时区变了"。

## TL;DR

- `perform_later` → `new(*args).enqueue`；`enqueue` 设置选项后走 `raw_enqueue`（`:enqueue` 回调 → `_raw_enqueue`）。
- `_raw_enqueue` 只看 `scheduled_at`：有就用 `queue_adapter.enqueue_at`，否则 `enqueue`。
- 跨进程传递的只有 `serialize` 的 hash：`job_class`、`job_id`、`queue_name`、`arguments`、`executions`、`exception_executions`、`locale`、`timezone`、`enqueued_at`、`scheduled_at`。
- **`arguments` 必须可序列化**：ActiveRecord 对象走 GlobalID（`gid://app/User/1`），所以未持久化的记录会在入队时报错。
- 执行侧 `execute(job_data)`：跑 `:execute` 回调 → `deserialize` → `perform_now`；`perform_now` 不经过 adapter。
- `retry_on` / `discard_on`（`activejob/lib/active_job/exceptions.rb:64`/`:109`）改变的是 `executions` 与 `exception_executions` 的计数，adapter 只是照单重投。

<details markdown="1">
<summary>English</summary>

Active Job is a serialisation protocol, not an execution engine: it turns class plus arguments into a JSON-friendly hash, hands it to an adapter, and later `execute`s the deserialised job. `perform_later` instantiates and enqueues; `_raw_enqueue` chooses `enqueue_at` or `enqueue`; the only thing crossing the process boundary is `serialize`'s hash (class, id, queue, arguments, executions, locale, timezone, timestamps). Arguments must be serialisable — records travel as GlobalIDs, so unsaved records fail at enqueue time. Execution runs `:execute` callbacks, deserialises, then `perform_now`.

</details>

## 一、入队：三步到 adapter

```ruby
# activejob/lib/active_job/enqueuing.rb:81 / 112-125
def perform_later(...)
...
def enqueue(options = {})
  set(options)
  self.successfully_enqueued = false

  raw_enqueue
  ...
private
  def raw_enqueue
    run_callbacks :enqueue do
      _raw_enqueue
    end
  end
```

源码：`activejob/lib/active_job/enqueuing.rb:81`。

```ruby
# :132-141
def _raw_enqueue
  if scheduled_at
    queue_adapter.enqueue_at self, scheduled_at.to_f
  else
    queue_adapter.enqueue self
  end

  self.successfully_enqueued = true
rescue EnqueueError => e
  self.enqueue_error = e
end
```

源码：`activejob/lib/active_job/enqueuing.rb:132-141`。

三个观察点：

1. **成功与否有标记**（`successfully_enqueued`）——所以测试里可以断言 `assert_enqueued_with`；
2. **`SetQueue`/`QueueAs` 之类在 `set(options)` 里生效**，`enqueue` 收到的 job 已带最终队列与优先级；
3. adapter 只实现两个方法（`activejob/lib/active_job/queue_adapters/abstract_adapter.rb:12`/`:16`：`enqueue`、`enqueue_at`），这就是"换后端不改代码"的边界。

<details markdown="1">
<summary>English</summary>

Enqueueing has three checkpoints: a success flag (`successfully_enqueued`), `set(options)` applying queue/priority before the adapter sees the job, and the adapter's two-method contract (`enqueue`, `enqueue_at`).

</details>

## 二、serialize：跨进程的全部信息

```ruby
# activejob/lib/active_job/core.rb:117-132
def serialize
  {
    "job_class"  => self.class.name,
    "job_id"     => job_id,
    "provider_job_id" => provider_job_id,
    "queue_name" => queue_name,
    "priority"   => priority,
    "arguments"  => serialize_arguments_if_needed(arguments),
    "executions" => executions,
    "exception_executions" => exception_executions,
    "locale"     => locale || I18n.locale.to_s,
    "timezone"   => timezone,
    "enqueued_at" => Time.now.utc.iso8601(9),
    "scheduled_at" => scheduled_at ? scheduled_at.utc.iso8601(9) : nil,
  }
end
```

源码：`activejob/lib/active_job/core.rb:117-132`。

值得逐条看的只有四个：

| 字段 | 为什么重要 |
| --- | --- |
| `arguments` | 走 `Arguments.serialize`（`activejob/lib/active_job/arguments.rb:34`），ActiveRecord 对象 → GlobalID 字符串 |
| `executions` / `exception_executions` | `retry_on` 的计数依据，**跨进程保存在后端** |
| `locale` / `timezone` | 捕获入队时的上下文，`around_perform` 会用它恢复 |
| `provider_job_id` | adapter 写入（如 Sidekiq 的 jid），用于对账 |

这条设计解释了 Active Job 的两条硬限制：**参数必须是可序列化的**（`IO`、`Proc`、未保存的记录都不行），
**参数一旦入队就不再是同一个对象**（重新执行时是 `find` 出来的新实例）。

<details markdown="1">
<summary>English</summary>

Four fields matter: `arguments` (GlobalID-encoded records), the execution counters that `retry_on` reads, the captured `locale`/`timezone`, and `provider_job_id` written by the adapter. Two hard limits follow: arguments must be serialisable, and once enqueued they are no longer the same objects — execution reloads them.

</details>

## 三、执行：execute 与 perform_now

```ruby
# activejob/lib/active_job/execution.rb:26-31
def execute(job_data) # :nodoc:
  ActiveJob::Callbacks.run_callbacks(:execute) do
    job = deserialize(job_data)
    job.perform_now
  end
end
```

源码：`activejob/lib/active_job/execution.rb:26-31`。

| 入口 | 经过 adapter | 序列化 | 典型用途 |
| --- | --- | --- | --- |
| `perform_now` | 否 | 否 | 测试、同步执行 |
| `perform_later` | 是 | 是 | 生产 |
| `execute(job_data)` | adapter 调它 | 反序列化 | 后端 worker |

注意 `perform_now` 也不做序列化检查——所以"本地跑得好、线上入队失败"是常见组合：本地 `perform_now` 绕过了 GlobalID 要求。

<details markdown="1">
<summary>English</summary>

`execute` runs the `:execute` callbacks, deserialises, then calls `perform_now`. `perform_now` bypasses both the adapter and serialisation, which is why "works locally, fails on enqueue" happens: local runs use `perform_now`.

</details>

## 四、重试是"计数 + 重新入队"

```ruby
# activejob/lib/active_job/exceptions.rb:64 / 109
def retry_on(*exceptions, wait: 3.seconds, attempts: 5, queue: nil, priority: nil, jitter: JITTER_DEFAULT, report: false)
...
def discard_on(*exceptions, report: false)
```

源码：`activejob/lib/active_job/exceptions.rb:64`。

`retry_on` 做三件事：捕获指定异常、给 `exception_executions` 加一、按 `wait`/`jitter` 重新 `enqueue`。
所以"重试次数"不是内存里的循环，而是**后端里那份 job_data 的计数字段**——这也意味着：

- 换 adapter 时计数字段要能被保留（多数 adapter 直接存整个 hash）；
- 手动清空后端队列会让计数归零；
- `attempts:` 是"总执行次数"，不是"额外重试次数"。

<details markdown="1">
<summary>English</summary>

`retry_on` catches the exception, increments `exception_executions`, and re-enqueues with the given wait and jitter. Retry counts therefore live in the serialised payload, not in memory: clearing the queue resets them, and `attempts:` counts total executions.

</details>

## 五、验证

```ruby
# aj_probe.rb —— bin/rails runner
class ProbeJob < ActiveJob::Base
  def perform(user)
    puts "performed #{user.class} #{user.id}"
  end
end

user = User.first
job = ProbeJob.perform_later(user)          # 入队（adapter 默认 async）
puts job.serialize.slice("job_class", "arguments", "executions").inspect
puts job.job_id

# 未持久化的记录：序列化会失败
begin
  ProbeJob.perform_later(User.new)
rescue => e
  puts e.class                             # ActiveJob::SerializationError
end

# perform_now 不序列化，所以能过
ProbeJob.perform_now(User.new)
```

第一段输出里 `arguments` 是 `[{"_aj_globalid" => "gid://app/User/1"}]`——这就是"参数被序列化"的具体样子。

<details markdown="1">
<summary>English</summary>

The probe prints the serialised job (arguments as `{"_aj_globalid" => ...}`), shows that an unsaved record raises a serialisation error at enqueue time, and that `perform_now` skips serialisation entirely.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 入队报 `SerializationError` | 参数里有 IO/Proc/未保存记录 | 传 id 或 `GlobalID`，在 `perform` 里重新查 |
| 重试次数不对 | `attempts:` 是总次数；或队列被清过 | 按总次数理解；别手清队列 |
| 后台时区错乱 | 入队与执行时区不同 | 依赖 job 捕获的 `timezone`，或全局统一 |
| 队列名改了但旧任务还进旧队列 | 旧 job_data 已带 `queue_name` | 迁移期保留旧队列消费者 |
| 想在事务提交后再入队 | `after_commit` 时机 | 放进 `after_commit` 或 `deliver_later` 的 hook |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| `SerializationError` on enqueue | IO, Proc, or unsaved record in arguments | Pass ids/GlobalIDs and reload in `perform` |
| Retry count looks wrong | `attempts:` counts total runs; or the queue was cleared | Read it as total; avoid clearing queues |
| Timezone drift | Enqueue and execution differ | Use the captured timezone, or normalise globally |
| Old jobs keep hitting the old queue | `queue_name` is part of the payload | Keep consumers for the old queue during migration |
| Need enqueue-after-commit | Transaction timing | Enqueue in `after_commit` |

</details>

## 参考

- `activejob` 8.1.3：`lib/active_job/enqueuing.rb`（`perform_later`、`enqueue`、`_raw_enqueue`）、`lib/active_job/core.rb`（`serialize`/`deserialize`）、`lib/active_job/execution.rb`（`execute`、`perform_now`）、`lib/active_job/arguments.rb`、`lib/active_job/exceptions.rb`（`retry_on`/`discard_on`）、`lib/active_job/queue_adapters/abstract_adapter.rb`。
- [Action Mailer](/posts/actionmailer-delivery-pipeline/) · [事务与回调](/posts/activerecord-transactions-callbacks/)
- [Rails 源码地图](/learning/rails-source-map/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activejob/lib/active_job/exceptions.rb` | L64 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/exceptions.rb#L64) |
| `activejob/lib/active_job/enqueuing.rb` | L81 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/enqueuing.rb#L81) |
| `activejob/lib/active_job/enqueuing.rb` | L132-L141 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/enqueuing.rb#L132-L141) |
| `activejob/lib/active_job/queue_adapters/abstract_adapter.rb` | L12 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/queue_adapters/abstract_adapter.rb#L12) |
| `activejob/lib/active_job/core.rb` | L117-L132 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/core.rb#L117-L132) |
| `activejob/lib/active_job/arguments.rb` | L34 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/arguments.rb#L34) |
| `activejob/lib/active_job/execution.rb` | L26-L31 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/execution.rb#L26-L31) |

<!-- source-index:end -->
