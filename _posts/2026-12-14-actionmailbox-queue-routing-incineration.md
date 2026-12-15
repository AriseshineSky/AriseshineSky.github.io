---
title: "从队列到 process：route_later 与焚毁任务"
date: 2026-12-14 16:45:00 -0600
categories: [rails, internals]
tags: [rails, actionmailbox, routing-job, activejob, incineration, callbacks, async]
description: >-
  ingress 只负责入库，路由是异步的：after_create_commit 触发 route_later → RoutingJob → InboundEmail#route。
  处理完成后还有一条尾巴：after_update_commit 在 processed? 时排一个焚毁任务。
---

> 素材：`actionmailbox` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[入库](/posts/actionmailbox-ingress-persistence/)（一行 + 一个 blob）、[一封入站邮件怎么走到 process](/posts/actionmailbox-inbound-email/)（`Base.receive` 之后）、[Active Job 入队](/posts/activejob-perform-later/)。

入站邮件的处理是**两条异步链**：一条把邮件送去路由与执行，一条在完成后把它焚毁。
两条都挂在模型的 commit 回调上，所以"什么时候发生"取决于事务何时提交——这也是为什么 ingress 能快速返回 200。

## TL;DR

- `Routable`（`routable.rb`）在 `after_create_commit` 里 `route_later, if: :pending?`——**入库即排路由**。
- `route_later` 只是 `ActionMailbox::RoutingJob.perform_later self`；job 的 `perform` 就是 `inbound_email.route`。
- `route` 委托给 `ApplicationMailbox.route`，也就是 [Router 的 detect](/posts/actionmailbox-inbound-email/)。
- `RoutingJob` 的队列来自 `ActionMailbox.queues[:routing]`（可单独配置队列名）。
- `Incineratable` 在 `after_update_commit` 里 `incinerate_later, if: processed?`——**处理完成后才排焚毁**。
- 焚毁延迟由 `ActionMailbox.incinerate_after`（默认 30 天）控制，`ActionMailbox.incinerate` 可整体关闭。
- 所以 `status` 不只是状态，它还是**两个回调的条件**：`pending?` 决定要不要路由，`processed?` 决定要不要焚毁。

<details markdown="1">
<summary>English</summary>

Ingress only stores the email; routing is asynchronous via `after_create_commit :route_later, if: :pending?`, which enqueues `RoutingJob`, whose `perform` calls `inbound_email.route` → `ApplicationMailbox.route`. After processing, `after_update_commit` schedules incineration when the status becomes processed, delayed by `incinerate_after` (default 30 days). Status is therefore not just a label — it gates both callbacks.

</details>

## 一、路由：入库即排队

```ruby
# actionmailbox/app/models/action_mailbox/inbound_email/routable.rb:9-21
included do
  after_create_commit :route_later, if: :pending?
end

def route_later
  ActionMailbox::RoutingJob.perform_later self
end

def route
  ApplicationMailbox.route self
end
```

源码：`actionmailbox/app/models/action_mailbox/inbound_email/routable.rb:9-21`。

三个设计点：

1. **`after_create_commit` 而不是 `after_create`**：路由必须等入库事务提交之后，否则 job 可能读不到记录；
2. **`if: :pending?`**：只有刚落库（`pending`）的才路由——避免把已处理/已退信的邮件重新送进路由；
3. **`route` 只是委托**：真正的匹配逻辑在 `ApplicationMailbox`（继承自 `ActionMailbox::Base` 的 `Routing` concern）。

```ruby
# actionmailbox/app/jobs/action_mailbox/routing_job.rb:7-12
class RoutingJob < ActiveJob::Base
  queue_as { ActionMailbox.queues[:routing] }

  def perform(inbound_email)
    inbound_email.route
  end
end
```

源码：`actionmailbox/app/jobs/action_mailbox/routing_job.rb:7-12`。

`queue_as` 用 block 而不是符号，所以能在运行期读配置——`ActionMailbox.queues` 允许你把入站路由放进独立队列，
与业务队列隔离（邮件洪峰不会挤掉订单任务）。

<details markdown="1">
<summary>English</summary>

Routing runs after the insert commits, only for pending records, and simply delegates to `ApplicationMailbox.route`. `RoutingJob` reads its queue from configuration at runtime so inbound mail can live in its own queue.

</details>

## 二、焚毁：处理完的尾巴

```ruby
# actionmailbox/app/models/action_mailbox/inbound_email/incineratable.rb:9-20
included do
  after_update_commit :incinerate_later, if: -> { ActionMailbox.incinerate && status_previously_changed? && processed? }
end

def incinerate_later
  ActionMailbox::IncinerationJob.schedule self
end

def incinerate
  Incineration.new(self).run
end
```

源码：`actionmailbox/app/models/action_mailbox/inbound_email/incineratable.rb:9-20`。

三个条件缺一不可：

| 条件 | 含义 |
| --- | --- |
| `ActionMailbox.incinerate` | 全局开关（生产应当开） |
| `status_previously_changed?` | 只在状态**刚变**时排，而不是每次 update |
| `processed?` | 只有处理完成才焚毁 |

`IncinerationJob.schedule`（而不是 `perform_later`）是"定时任务"的语义：按 `ActionMailbox.incinerate_after`（默认 30 天）排队。
焚毁会删掉 `InboundEmail` 行与它的 `raw_email` blob——这也解释了为什么"入站邮件不会无限堆积"。

<details markdown="1">
<summary>English</summary>

Incineration requires the global switch, a status change and a processed status, and is scheduled rather than performed immediately, honouring `incinerate_after` (30 days by default). It removes both the row and the raw email blob.

</details>

## 三、两条链与 status 的关系

```text
ingress ──create──> InboundEmail(pending) ──after_create_commit──> RoutingJob
                                                                      │
                                                        route → mailbox.process
                                                                      │
                                             processed! (delivered/bounced/failed)
                                                                      │
                                          after_update_commit ──> IncinerationJob
```

`processed?` 的定义覆盖 `delivered`/`bounced`/`failed` 三种终态——[状态那篇](/posts/actionmailbox-inbound-email/)里的 `track_status_of_inbound_email` 负责把状态推到终态，
这里只负责"终态之后排焚毁"。两条链靠 `status` 解耦：即使路由 job 丢了，记录也停在 `pending`（可被排查），而不是消失。

<details markdown="1">
<summary>English</summary>

The two chains are decoupled by status: creation schedules routing, and reaching a terminal status schedules incineration. A lost job leaves the row pending and inspectable rather than gone.

</details>

## 四、验证

```ruby
# routing_probe.rb —— bin/rails runner
ie = ActionMailbox::InboundEmail.create_and_extract_message_id!(source)
puts ie.status                            # "pending"
puts ActionMailbox::RoutingJob.queue_name # 来自 ActionMailbox.queues[:routing]

# 手动跑一次 route（相当于 job 的 perform）
ie.route
puts ie.reload.status                     # delivered / bounced / failed

# 焚毁条件
puts ActionMailbox.incinerate             # true/false
puts ActionMailbox.incinerate_after
```

第二段之后如果再 `ie.update!(...)`，会触发 `incinerate_later`（若状态已 processed 且刚变化）。

<details markdown="1">
<summary>English</summary>

The probe shows the pending status, the routing queue name, a manual `route` producing a terminal status, and the incineration settings.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 邮件一直 `pending` | 队列没消费 / RoutingJob 丢失 | 检查队列与 worker |
| 邮件洪峰挤掉业务任务 | 共用队列 | `ActionMailbox.queues[:routing]` 单独队列 |
| 行数无限增长 | `incinerate` 关闭 | 打开并确认定时任务在跑 |
| 处理后立刻被删（想留证据） | `incinerate_after` 太短 | 调大，或关闭焚毁 |
| 路由重复执行 | 手动调 `route` 且状态仍是 pending | 用状态守卫，别重复调 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Stuck in `pending` | Queue not consumed | Check workers and queue |
| Mail floods starve other jobs | Shared queue | Use a dedicated routing queue |
| Rows grow forever | Incineration off | Enable it and verify the scheduler |
| Deleted too soon | Short `incinerate_after` | Raise it, or disable |
| Routing runs twice | Manual `route` while pending | Guard by status |

</details>

## 参考

- `actionmailbox` 8.1.3：`app/models/action_mailbox/inbound_email/routable.rb`、`app/models/action_mailbox/inbound_email/incineratable.rb`、`app/jobs/action_mailbox/routing_job.rb`、`app/jobs/action_mailbox/incineration_job.rb`。
- [入库](/posts/actionmailbox-ingress-persistence/) · [一封入站邮件怎么走到 process](/posts/actionmailbox-inbound-email/) · [Active Job](/posts/activejob-perform-later/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actionmailbox/app/models/action_mailbox/inbound_email/routable.rb` | L9-L21 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/app/models/action_mailbox/inbound_email/routable.rb#L9-L21) |
| `actionmailbox/app/jobs/action_mailbox/routing_job.rb` | L7-L12 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/app/jobs/action_mailbox/routing_job.rb#L7-L12) |
| `actionmailbox/app/models/action_mailbox/inbound_email/incineratable.rb` | L9-L20 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/app/models/action_mailbox/inbound_email/incineratable.rb#L9-L20) |

<!-- source-index:end -->
