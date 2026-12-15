---
title: "Queue adapter：两个方法的契约，三种内置后端"
date: 2026-12-14 15:20:00 -0600
categories: [rails, internals]
tags: [rails, activejob, queue-adapter, async, inline, test-adapter, sidekiq]
description: >-
  Active Job 的后端契约只有两个方法：enqueue 与 enqueue_at。inline 直接 perform_now，async 用线程池，
  test 只往数组里记。换后端不改 job 代码，因为适配器就是一个对象。
---

> 素材：`activejob` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[perform_later 之后](/posts/activejob-perform-later/)（序列化契约）、[retry/discard](/posts/activejob-retry-discard/)（异常处理）。

"换队列后端"听起来像大工程，在 Active Job 里只是换一个对象：适配器只要有两个方法。
这一篇把契约、三种内置实现、以及"为什么测试里能断言入队"讲清楚。

## TL;DR

- 契约就两个方法：**`enqueue(job)` 与 `enqueue_at(job, timestamp)`**（`activejob/lib/active_job/queue_adapter.rb:71-75` 的 `queue_adapter?` 就是这么判断的）。
- `queue_adapter=`（`:49`）接受符号（`:sidekiq`）或对象，`queue_adapter`（`:34`）返回实例，`queue_adapter_name`（`:41`）给日志用。
- 符号通过 `QueueAdapters.lookup`（`activejob/lib/active_job/queue_adapters.rb:135`）解析：`const_get(name.camelize + "Adapter")`。
- `inline`：`enqueue` 直接 `job.perform_now`（同步，无队列）；
- `async`：进程内线程池（`enqueue_at` 用定时器），**单进程有效**；
- `test`：只写 `enqueued_jobs` 数组，不执行——这是 `assert_enqueued_with` 的基础。
- `enqueue` 返回 job 实例（不是 job id），所以失败时能拿到 `enqueue_error`。

<details markdown="1">
<summary>English</summary>

The adapter contract is two methods, `enqueue` and `enqueue_at`. `queue_adapter=` accepts a symbol or object, `queue_adapter` returns the instance and `queue_adapter_name` feeds logging; symbols resolve through `QueueAdapters.lookup` via `const_get`. `inline` runs `perform_now` directly, `async` uses an in-process thread pool (single-process only), and `test` just appends to `enqueued_jobs`, which backs `assert_enqueued_with`.

</details>

## 一、契约：两个方法

```ruby
# activejob/lib/active_job/queue_adapter.rb:71-75
QUEUE_ADAPTER_METHODS = [:enqueue, :enqueue_at].freeze

def queue_adapter?(object)
  QUEUE_ADAPTER_METHODS.all? { |meth| object.respond_to?(meth) }
end
```

源码：`activejob/lib/active_job/queue_adapter.rb:71-75`。

```ruby
# :34 / :41 / :49
def queue_adapter
def queue_adapter_name
def queue_adapter=(name_or_adapter)
```

源码：`activejob/lib/active_job/queue_adapter.rb:34`。

三件事：

1. **`queue_adapter?` 是最小校验**：只要对象有两个方法就能当适配器——所以自定义适配器可以是一个普通对象；
2. **`queue_adapter=` 支持符号**：内部走 `QueueAdapters.lookup`；
3. **`queue_adapter_name`** 用于日志/`provider_job_id` 归属，Sidekiq 适配器会在这里返回 `"Sidekiq"`。

```ruby
# activejob/lib/active_job/queue_adapters.rb:135
const_get(name.to_s.camelize << ADAPTER)
```

源码：`activejob/lib/active_job/queue_adapters.rb:135`。

`lookup` 的实现就是常量查找：`:sidekiq` → `ActiveJob::QueueAdapters::SidekiqAdapter`。所以"支持某后端"等价于"那个常量存在"。

<details markdown="1">
<summary>English</summary>

The contract check accepts any object with both methods, `queue_adapter=` resolves symbols to constants by camelising the name plus `Adapter`, and the name is used for logging and `provider_job_id` attribution.

</details>

## 二、三种内置后端

```ruby
# inline_adapter.rb:14-19
def enqueue(job) # :nodoc:
  job.perform_now
end

def enqueue_at(*) # :nodoc:
  raise NotImplementedError
end
```

源码：`activejob/lib/active_job/queue_adapters/inline_adapter.rb:14-19`。

| 适配器 | `enqueue` | `enqueue_at` | 用途 |
| --- | --- | --- | --- |
| `inline` | `job.perform_now`（同步） | 不支持 | 测试、脚本 |
| `async` | 线程池执行 | 定时器 + 线程池 | 开发、单进程 |
| `test` | 写入 `enqueued_jobs` | 同 | 断言入队 |
| `sidekiq` / `solid_queue` 等 | 推给后端 | 定时任务 | 生产 |

`async` 的关键限制和 [Action Cable 的 async adapter](/posts/actioncable-connection-channel/) 一样：**只在同一进程内有效**。
多 worker 部署时 `async` 会导致"任务看起来入队了但没人执行"——这就是默认环境要区分 `:async`（dev）与真实后端（production）的原因。

`test` adapter 是测试基础设施：

```ruby
# test_adapter.rb:19-20
def enqueued_jobs
  @enqueued_jobs ||= []
end
```

源码：`activejob/lib/active_job/queue_adapters/test_adapter.rb:19-20`。

`assert_enqueued_with(job: X)` 就是读这个数组。它也支持 `perform_enqueued_jobs` 开关，让"入队即执行"用于端到端测试。

<details markdown="1">
<summary>English</summary>

`inline` executes synchronously and refuses scheduling, `async` uses an in-process pool (single-process only, same caveat as Action Cable), and `test` records into `enqueued_jobs`, which is what `assert_enqueued_with` inspects.

</details>

## 三、切换与失败

```ruby
# config/application.rb
config.active_job.queue_adapter = :sidekiq
```

或在测试里逐例切换：

```ruby
class SomeTest < ActiveJob::TestCase
  def setup
    ActiveJob::Base.queue_adapter = :test
  end
end
```

失败处理在 `_raw_enqueue`（[入队那篇](/posts/activejob-perform-later/)）：

```ruby
# enqueuing.rb:132-141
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

所以适配器抛 `EnqueueError` 时**不会冒泡**，而是记在 `job.enqueue_error` 上、`successfully_enqueued` 保持 false。
这是"入队失败要不要重试"的决策点：`enqueue` 返回 job，你可以检查这两个字段。

<details markdown="1">
<summary>English</summary>

Failing adapters raise `EnqueueError`, which `_raw_enqueue` captures into `enqueue_error` while leaving `successfully_enqueued` false — the decision point for retrying an enqueue.

</details>

## 四、验证

```ruby
# adapter_probe.rb —— bin/rails runner
require "active_job"

class ProbeJob < ActiveJob::Base
  def perform(x) = puts("performed #{x}")
end

# inline：立刻执行
ActiveJob::Base.queue_adapter = :inline
ProbeJob.perform_later(1)

# test：只记录
ActiveJob::Base.queue_adapter = :test
job = ProbeJob.perform_later(2)
puts ActiveJob::Base.queue_adapter.enqueued_jobs.size
puts job.successfully_enqueued?
puts job.enqueue_error.inspect

# 契约检查
puts ActiveJob::Base.queue_adapter.class
puts ActiveJob::Base.queue_adapter.respond_to?(:enqueue)
```

四行结论：**inline 同步执行 / test 只记录 / 成功标记 / 适配器就是个普通对象**。

<details markdown="1">
<summary>English</summary>

The probe shows inline executing immediately, the test adapter recording without running, the success flag, and that an adapter is an ordinary object responding to `enqueue`.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 开发环境任务不执行 | `async` 需要进程存活 | 用 `inline`，或起真实后端 |
| 生产入队成功但没人处理 | 适配器与 worker 不匹配 | 确认 worker 连的是同一后端 |
| 测试断言不到入队 | 用了 inline/sidekiq | 切 `:test` |
| 自定义适配器不生效 | 缺 `enqueue_at` | 两个方法都要有 |
| 入队失败无感知 | `enqueue_error` 没检查 | 检查 `successfully_enqueued` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Jobs don't run in development | `async` needs a live process | Use inline, or run a real backend |
| Enqueued but never processed | Adapter/worker mismatch | Point workers at the same backend |
| Tests can't assert enqueues | Inline or real backend | Switch to `:test` |
| Custom adapter ignored | Missing `enqueue_at` | Implement both methods |
| Failed enqueues go unnoticed | `enqueue_error` unchecked | Check `successfully_enqueued` |

</details>

## 参考

- `activejob` 8.1.3：`lib/active_job/queue_adapter.rb`（`queue_adapter`、`queue_adapter=`、`queue_adapter?`）、`lib/active_job/queue_adapters.rb`（`lookup`）、`queue_adapters/{inline,async,test}_adapter.rb`、`lib/active_job/enqueuing.rb`（`_raw_enqueue`）。
- [perform_later 之后](/posts/activejob-perform-later/) · [Action Cable 的 adapter](/posts/actioncable-connection-channel/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activejob/lib/active_job/queue_adapter.rb` | L34 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/queue_adapter.rb#L34) |
| `activejob/lib/active_job/queue_adapter.rb` | L71-L75 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/queue_adapter.rb#L71-L75) |
| `activejob/lib/active_job/queue_adapters.rb` | L135 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/queue_adapters.rb#L135) |
| `activejob/lib/active_job/queue_adapters/inline_adapter.rb` | L14-L19 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/queue_adapters/inline_adapter.rb#L14-L19) |
| `activejob/lib/active_job/queue_adapters/test_adapter.rb` | L19-L20 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/queue_adapters/test_adapter.rb#L19-L20) |
| `activejob/lib/active_job/enqueuing.rb` | L132-L141 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/enqueuing.rb#L132-L141) |

<!-- source-index:end -->
