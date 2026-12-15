---
title: "job 的可观测性：一套事件、一个 LogSubscriber"
date: 2026-12-14 19:00:00 -0600
categories: [rails, internals]
tags: [rails, activejob, instrumentation, notifications, logging, observability, events]
description: >-
  Active Job 的所有可观测性都来自一个私有方法 instrument：它把每个动作包成 <operation>.active_job 事件。
  LogSubscriber 只是这些事件的默认订阅者——所以"日志"与"监控"是同一套东西。
---

> 素材：`activejob` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[Notifications](/posts/activesupport-notifications/)（事件系统本身）、[perform_later](/posts/activejob-perform-later/)（各个动作）。

job 出问题时，第一反应是看日志；但真正可复用的东西是**事件**。Active Job 的每个关键动作都会发一个 `<operation>.active_job`，
默认日志只是其中一个订阅者——换成你的监控，一行都不用改。

## TL;DR

- `instrument(operation, payload)`（`activejob/lib/active_job/instrumentation.rb:29`）把动作包成 `"#{operation}.active_job"` 事件，并附带 `job`、`job_id`、`queue_name`、`arguments`（已序列化）等 payload。
- 事件清单：`enqueue`、`enqueue_at`、`enqueue_all`、`perform_start`、`perform`、`enqueue_retry`、`retry_stopped`、`discard`。
- `enqueue_all` 有专门实现（`instrument_enqueue_all`，`:6`），因为它要一次上报整批。
- `LogSubscriber`（`log_subscriber.rb`）为每个事件定义同名方法：`enqueue`（`:9`）、`perform`（`:86`）、`enqueue_retry`（`:106`）等。
- 因为日志是订阅者，**关掉日志不影响事件**；反过来，自定义订阅者也不会影响日志格式。
- `perform` 事件里有 `duration`（由 `instrument` 计算），这就是"job 耗时"最直接的来源。

<details>
<summary>English</summary>

Every observable action is wrapped by one private `instrument` into `<operation>.active_job` events with the job, id, queue and serialised arguments. The log subscriber is merely one listener, so replacing logging with metrics needs no code change, and the `perform` event's duration is the canonical job timing.

</details>

## 一、一个方法，全部事件

```ruby
# activejob/lib/active_job/instrumentation.rb:29-38
def instrument(operation, payload = {}, &block) # :nodoc:
  ...
  ActiveSupport::Notifications.instrument("#{operation}.active_job", payload) do |payload|
```

源码：`activejob/lib/active_job/instrumentation.rb:29-38`。

payload 里通常有：

| 字段 | 内容 |
| --- | --- |
| `job` | job 实例（未序列化） |
| `job_id` | UUID |
| `queue_name` | 队列名 |
| `arguments` | **序列化后**的参数（GlobalID） |
| `executions` | 执行次数 |
| `duration` | 仅 `perform` 有 |

`arguments` 是序列化后的形态，所以订阅者里做脱敏要看 GID 而不是对象。

<details markdown="1">
<summary>English</summary>

The payload carries the job instance, id, queue, serialised arguments and execution count; `duration` appears on `perform` only, and argument redaction must handle GlobalIDs.

</details>

## 二、事件清单与订阅

| 事件 | 何时 |
| --- | --- |
| `enqueue.active_job` | `perform_later` 入队 |
| `enqueue_at.active_job` | 定时入队 |
| `enqueue_all.active_job` | `perform_all_later` 批量 |
| `perform_start.active_job` | 即将执行 `perform` |
| `perform.active_job` | 执行结束（含失败） |
| `enqueue_retry.active_job` | `retry_on` 重投 |
| `retry_stopped.active_job` | 达到上限 |
| `discard.active_job` | `discard_on` 丢弃 |

订阅示例（统计慢 job）：

```ruby
ActiveSupport::Notifications.subscribe("perform.active_job") do |name, start, finish, id, payload|
  slow = (finish - start) > 5
  Rails.logger.warn("slow job #{payload[:job].class} #{payload[:duration]}s") if slow
end
```

注意 `payload[:job]` 是**实例**，只在同一进程内可用；跨进程聚合要靠 `job_id`/`queue_name`。

<details markdown="1">
<summary>English</summary>

Eight events cover enqueueing, execution, retries and discards. Subscribers get the instance plus its id and queue; cross-process aggregation must key on the id.

</details>

## 三、LogSubscriber：默认订阅者

```ruby
# activejob/lib/active_job/log_subscriber.rb:9 / :29 / :49 / :76 / :86 / :106
def enqueue(event)
def enqueue_at(event)
def enqueue_all(event)
def perform_start(event)
def perform(event)
def enqueue_retry(event)
```

源码：`activejob/lib/active_job/log_subscriber.rb:9`。

它的每个方法名与事件名一一对应（`ActiveSupport::Subscriber` 的命名约定，[Notifications 那篇](/posts/activesupport-notifications/)的 `attach_to`）。
所以：

- **改日志格式** = 覆盖/替换 `LogSubscriber`；
- **加监控** = 加一个订阅者，两者互不干扰；
- **关日志**（`config.active_job.logger = nil`）不会丢事件。

`enqueue_all` 单独实现，是因为批量入队要一行汇总（`enqueued_jobs_message`，`:262`）而不是 N 行。

<details markdown="1">
<summary>English</summary>

LogSubscriber maps one method per event; replacing log formatting and adding metrics are independent, and disabling the logger doesn't remove events. `enqueue_all` gets its own summarised line.

</details>

## 四、验证

```ruby
# job_events_probe.rb —— bin/rails runner
ActiveJob::Base.queue_adapter = :inline
events = []
sub = ActiveSupport::Notifications.subscribe(/\.active_job\z/) { |name, *_, p| events << [name, p[:job_id]] }

class ProbeJob < ActiveJob::Base
  def perform = nil
end
ProbeJob.perform_later

puts events.map(&:first).uniq.inspect
# 预期包含 perform_start.active_job / perform.active_job / enqueue.active_job（顺序取决于适配器）
ActiveSupport::Notifications.unsubscribe(sub)
```

用 `:inline` 能一次看到"入队 + 执行"两类事件；用 `:test` 则只有入队类。

<details markdown="1">
<summary>English</summary>

With the inline adapter one enqueue produces both enqueue and perform events; the test adapter only produces enqueue ones.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 想看 job 耗时 | 自己包计时 | 订阅 `perform.active_job` 的 `duration` |
| 日志里没有 job | 事件没发（适配器绕过） | 确认走 `perform_later` |
| 参数脱敏没生效 | payload 里是序列化后的参数 | 处理 GID 形态 |
| 批量入队日志刷屏 | 逐条打印 | 用 `enqueue_all` 事件汇总 |
| 想在失败时告警 | 只看日志 | 订阅 `retry_stopped`/`perform` 的 `exception_object` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Need job timings | Hand-rolled timing | Subscribe to `perform.active_job`'s `duration` |
| No job in the logs | Events never fired | Ensure `perform_later` is used |
| Redaction doesn't work | Arguments are serialised | Handle the GID form |
| Log spam on bulk enqueue | Per-job lines | Use the `enqueue_all` event |
| Want failure alerts | Only logs | Subscribe to `retry_stopped`/`perform` exceptions |

</details>

## 参考

- `activejob` 8.1.3：`lib/active_job/instrumentation.rb`（`instrument`、`instrument_enqueue_all`）、`lib/active_job/log_subscriber.rb`。
- [Notifications](/posts/activesupport-notifications/) · [perform_later](/posts/activejob-perform-later/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activejob/lib/active_job/instrumentation.rb` | L29 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/instrumentation.rb#L29) |
| `activejob/lib/active_job/instrumentation.rb` | L29-L38 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/instrumentation.rb#L29-L38) |
| `activejob/lib/active_job/log_subscriber.rb` | L9 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/log_subscriber.rb#L9) |

<!-- source-index:end -->
