---
title: "生命周期与清理：status 是脚本，销毁是一次条件 destroy"
date: 2026-12-14 18:20:00 -0600
categories: [rails, internals]
tags: [rails, actionmailbox, lifecycle, status, incineration, cleanup, enum]
description: >-
  InboundEmail 的 status 是一次单向旅程：pending → processing → delivered/bounced/failed。焚毁只是一个条件
  destroy!：due?（超过 incinerate_after）且 processed?，其余情况静默跳过。
---

> 素材：`actionmailbox` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[一封入站邮件怎么走到 process](/posts/actionmailbox-inbound-email/)（状态怎么被推）、[从队列到 process](/posts/actionmailbox-queue-routing-incineration/)（什么时候排焚毁）。

状态机 + 清理是 Action Mailbox 的"收尾系统"：状态决定两条回调要不要跑，清理决定记录能活多久。
这一篇把状态的写入点与焚毁的判定条件放在一起看，顺便解释"为什么有时候焚毁任务什么都不做"。

## TL;DR

- 状态是 `enum :status, %i[pending processing delivered failed bounced]`（`inbound_email.rb:31`），存在一个整数列里。
- 写入点只有三处：`perform_processing` 开头 `processing!`、成功 `delivered!`、异常 `failed!`；另外 Router 未命中时 `bounced!`。
- `processed?` 覆盖 `delivered`/`bounced`/`failed` 三种终态——它是"可以焚毁"的条件。
- 焚毁实现是一个命令对象（`Incineration#run`）：**`destroy! if due? && processed?`**——两个条件都满足才删。
- `due?` 是 `updated_at < incinerate_after.ago.end_of_day`，所以是"按天对齐"的延迟，不是精确 N 天。
- `IncinerationJob.schedule` 用 `set(wait: incinerate_after)` 排队，并对 `RecordNotFound` 做 `discard_on`——记录早被删就直接丢弃。

<details markdown="1">
<summary>English</summary>

Status moves one way (pending → processing → terminal), written in three places plus the router's bounce. Incineration is a command object whose `run` destroys only when the record is both due (older than `incinerate_after`, aligned to end of day) and processed, and the job discards itself when the record is already gone.

</details>

## 一、状态的四个写入点

```ruby
# actionmailbox/app/models/action_mailbox/inbound_email.rb:31
enum :status, %i[ pending processing delivered failed bounced ]
```

源码：`actionmailbox/app/models/action_mailbox/inbound_email.rb:31`。

| 写入点 | 位置 | 触发条件 |
| --- | --- | --- |
| `processing!` | `Base#track_status_of_inbound_email` | `perform_processing` 开始 |
| `delivered!` | 同上 | `process` 正常返回且未 bounce |
| `failed!` | 同上（rescue 分支） | `process` 抛异常且未被 `rescue_from` 处理 |
| `bounced!` | Router 未命中 / `bounce_with` | 找不到路由或显式退信 |

所以 `status` 不是"用户可编辑的字段"，而是**执行过程的副产物**。想改状态应该重新 `route`，而不是 `update(status:)`。

`processed?` 的定义（enum 生成）覆盖三个终态：

```ruby
# 概念等价于
processed? == delivered? || bounced? || failed?
```

这也是 [Routable](/posts/actionmailbox-queue-routing-incineration/) 用 `pending?` 做守卫、[Incineratable](/posts/actionmailbox-queue-routing-incineration/) 用 `processed?` 做条件的原因——**两个回调读同一个字段的不同取值**。

<details markdown="1">
<summary>English</summary>

Status is written by the processing wrapper (processing/delivered/failed) and by the router (bounced); `processed?` covers the three terminal states, which is what the routable and incineratable callbacks key on.

</details>

## 二、焚毁：两个条件

```ruby
# app/models/action_mailbox/inbound_email/incineratable/incineration.rb:11-25
def run
  @inbound_email.destroy! if due? && processed?
end

private
  def due?
    @inbound_email.updated_at < ActionMailbox.incinerate_after.ago.end_of_day
  end

  def processed?
    @inbound_email.processed?
  end
```

源码：`actionmailbox/app/models/action_mailbox/inbound_email/incineratable/incineration.rb:11-25`。

两个条件缺一不可：

| 条件 | 含义 | 不满足时 |
| --- | --- | --- |
| `processed?` | 已到终态 | 静默跳过（邮件可能还在处理） |
| `due?` | 超过 `incinerate_after` 且跨过当天结束 | 静默跳过（还没到时间） |

注意 `due?` 用的是 **`updated_at`**，不是 `created_at`——所以状态变化会重置计时。`end_of_day` 意味着"按天对齐"：
配置 30 天时，实际可能在 30～31 天之间的某个时刻被删。

`destroy!`（带 bang）意味着删除失败会抛错——但 job 里没有 rescue，所以失败会走 Active Job 的失败流程（[retry/discard](/posts/activejob-retry-discard/)）。

<details markdown="1">
<summary>English</summary>

Both conditions must hold: processed, and `updated_at` older than `incinerate_after` aligned to end of day. Because it uses `updated_at`, status changes reset the clock.

</details>

## 三、任务：定时 + 容错

```ruby
# app/jobs/action_mailbox/incineration_job.rb:12-19
def self.schedule(inbound_email)
  set(wait: ActionMailbox.incinerate_after).perform_later(inbound_email)
end

def perform(inbound_email)
  inbound_email.incinerate
end
```

源码：`actionmailbox/app/jobs/action_mailbox/incineration_job.rb:12-19`。

两个细节：

1. **`set(wait:)`** 是"排在未来"的语义（不是 `perform_later` 立即执行），所以队列里会看到一条 `scheduled_at` 很远的任务；
2. **`discard_on ActiveRecord::RecordNotFound`**：记录在排队期间被别的路径删掉时，任务自己丢弃，不报错。

`queue_as { ActionMailbox.queues[:incineration] }` 让焚毁可以走独立队列——大批量清理不应该和路由抢 worker。

<details markdown="1">
<summary>English</summary>

The job is scheduled in the future with `set(wait:)`, discards itself when the record is gone, and can use a dedicated queue so bulk cleanup doesn't starve routing.

</details>

## 四、验证

```ruby
# lifecycle_probe.rb —— bin/rails runner
ie = ActionMailbox::InboundEmail.create_and_extract_message_id!(source)
puts ie.status                     # "pending"
puts ie.processed?                 # false

ie.route                            # 触发路由与执行
ie.reload
puts ie.status                     # delivered / bounced / failed
puts ie.processed?                 # true

# 焚毁条件
puts ActionMailbox.incinerate       # 开关
puts ActionMailbox.incinerate_after # 延迟
ie.incinerate                       # 未到期 → 什么都不做
puts ActionMailbox::InboundEmail.exists?(ie.id)  # true
```

最后两行是"静默跳过"的直接证据：**调用焚毁不等于删除**，要看两个条件。

<details markdown="1">
<summary>English</summary>

The probe walks pending → terminal, then shows that calling `incinerate` before it is due leaves the record intact.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 记录永远不删 | `incinerate` 关闭或 `processed?` 为假 | 检查开关与状态 |
| 刚处理就被删 | `incinerate_after` 太短 | 调大延迟 |
| 焚毁任务堆积 | 队列未消费 | 检查 `queues[:incineration]` |
| 手动改了 status 导致不焚毁 | 绕过了 `processed?` 语义 | 重新 route，不要手改 |
| 想保留邮件做审计 | 焚毁会删原文 | 关闭焚毁或另存 blob |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Records never deleted | Incineration off, or not processed | Check the switch and status |
| Deleted too soon | Short `incinerate_after` | Increase it |
| Incineration jobs pile up | Queue not consumed | Check `queues[:incineration]` |
| Manual status edit blocks cleanup | Bypasses `processed?` semantics | Re-route instead |
| Need an audit trail | Incineration removes the source | Disable it, or archive the blob |

</details>

## 参考

- `actionmailbox` 8.1.3：`app/models/action_mailbox/inbound_email.rb`（`enum :status`）、`app/models/action_mailbox/inbound_email/incineratable/incineration.rb`（`run`、`due?`、`processed?`）、`app/jobs/action_mailbox/incineration_job.rb`（`schedule`、`discard_on`）。
- [一封入站邮件怎么走到 process](/posts/actionmailbox-inbound-email/) · [从队列到 process](/posts/actionmailbox-queue-routing-incineration/) · [retry/discard](/posts/activejob-retry-discard/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `inbound_email.rb` | L31 | [查看](https://github.com/rails/rails/blob/v8.1.3/inbound_email.rb#L31) |
| `actionmailbox/app/models/action_mailbox/inbound_email.rb` | L31 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/app/models/action_mailbox/inbound_email.rb#L31) |
| `actionmailbox/app/models/action_mailbox/inbound_email/incineratable/incineration.rb` | L11-L25 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/app/models/action_mailbox/inbound_email/incineratable/incineration.rb#L11-L25) |
| `actionmailbox/app/jobs/action_mailbox/incineration_job.rb` | L12-L19 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/app/jobs/action_mailbox/incineration_job.rb#L12-L19) |

<!-- source-index:end -->
