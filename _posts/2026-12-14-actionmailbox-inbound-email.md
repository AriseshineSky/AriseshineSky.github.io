---
title: "Action Mailbox：一封入站邮件怎么走到 process"
date: 2026-12-14 11:35:00 -0600
categories: [rails, internals]
tags: [rails, actionmailbox, inbound-email, routing, mailbox, active-storage, webhooks]
description: >-
  入站邮件被存成一条 InboundEmail（原文是 Active Storage 附件），由 Router 按收件人匹配到某个 Mailbox 类，
  再走 Base.receive → perform_processing → 状态机（processing/delivered/bounced/failed）→ process。
  理解这条链路，才能答对"为什么我的 mailbox 没被调用、为什么状态一直是 processing"。
---

> 素材：`actionmailbox` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 相关：[Action Mailer 的一条邮件](/posts/actionmailer-delivery-pipeline/)（出站）、[Active Storage 的三张表](/posts/activestorage-blob-attachment-variant/)（原文存哪）。

Action Mailbox 是"入站"的那一半：外部把邮件 POST 给你的 Rails 应用（或通过 IMAP/Postfix 转发），它负责落库、路由、执行。
它的模型极少（一张 inbound_emails 表），但状态和回调的时序很讲究。

## TL;DR

- 一封入站邮件先变成 `ActionMailbox::InboundEmail` 一行，**原文作为 Active Storage 附件**（`has_one_attached :raw_email`）。
- `Router#route` 只做两件事：`routes.detect { |r| r.match?(inbound_email) }` 找 mailbox 类，找到就 `receive`，找不到就 `bounced!` 并抛 `RoutingError`。
- 路由 DSL 是 `routing all: :forwards` 或 `route /support@/ => :support`，本质是"地址（字符串或正则）→ mailbox 类名"的列表。
- `Base.receive` → `perform_processing`：包一层 `process.action_mailbox` 事件、跑 `track_status_of_inbound_email`、`run_callbacks :process`、最后调子类的 `process`。
- 状态只有四个：`processing!` / `delivered!` / `bounced!` / `failed!`；**`process` 正常返回且没 bounce 就自动 delivered**。
- 想主动退信：`bounce_with(mail)`（异步）或 `bounce_now_with(mail)`（同步），两者都会先把状态置为 bounced。

<details markdown="1">
<summary>English</summary>

An inbound email becomes an `InboundEmail` row whose **raw source is an Active Storage attachment**. `Router#route` detects the first matching route, calls `receive` on that mailbox class, or bounces and raises `RoutingError`. Routing maps addresses (string or regex) to mailbox classes. `Base.receive` → `perform_processing` instruments `process.action_mailbox`, tracks status, runs `:process` callbacks, then calls the subclass's `process`. Statuses are `processing`/`delivered`/`bounced`/`failed`, and a clean `process` that didn't bounce is marked delivered automatically.

</details>

## 一、落库：一行记录 + 一个附件

```ruby
# actionmailbox/app/models/action_mailbox/inbound_email.rb:30
has_one_attached :raw_email, service: ActionMailbox.storage_service
```

源码：`actionmailbox/app/models/action_mailbox/inbound_email.rb:30`。

原文（RFC 822 那一坨）不进数据库列，而是走 Active Storage——所以 `InboundEmail` 表很窄，只有状态、message_id、来源等元数据。
这也意味着：**清理 inbound_emails 时要连带清附件**，否则 blobs 会堆积。

<details markdown="1">
<summary>English</summary>

The raw RFC 822 source is an Active Storage attachment, not a column, so the table stays narrow (status, message id, provenance). Cleaning up inbound emails must therefore purge attachments too, or blobs accumulate.

</details>

## 二、路由：一个 detect

```ruby
# actionmailbox/lib/action_mailbox/router.rb:25-37
def route(inbound_email)
  if mailbox = mailbox_for(inbound_email)
    mailbox.receive(inbound_email)
  else
    inbound_email.bounced!

    raise RoutingError
  end
end

def mailbox_for(inbound_email)
  routes.detect { |route| route.match?(inbound_email) }&.mailbox_class
end
```

源码：`actionmailbox/lib/action_mailbox/router.rb:25-37`。

三个要点：

1. **第一条命中的路由胜出**（`detect` 短路），所以 `routing` 里的顺序有意义；
2. 没有命中不是静默丢弃，而是 `bounced!` + 抛 `RoutingError`——**你会看到 500，也会看到状态变化**；
3. 路由是 `ActionMailbox::Base.routing` 收集的（`actionmailbox/lib/action_mailbox/routing.rb:12-24`），`route(inbound_email)` 只是委托给 router。

<details markdown="1">
<summary>English</summary>

First match wins (`detect`), so order in `routing` matters. No match is not silent: the email is bounced and `RoutingError` is raised. `Base.routing` collects the routes; `route` just delegates to the router.

</details>

## 三、执行：process 的六层

```ruby
# actionmailbox/lib/action_mailbox/base.rb:78-99
def self.receive(inbound_email)
  new(inbound_email).perform_processing
end
...
def perform_processing # :nodoc:
  ActiveSupport::Notifications.instrument "process.action_mailbox", instrumentation_payload do
    track_status_of_inbound_email do
      run_callbacks :process do
        process
      end
    end
```

源码：`actionmailbox/lib/action_mailbox/base.rb:78-99`。

从外到内：

| 层 | 作用 |
| --- | --- |
| `instrument "process.action_mailbox"` | 可订阅的事件（含 mailbox 与 inbound_email） |
| `track_status_of_inbound_email` | `processing!` → yield → 没 bounce 就 `delivered!`；异常则 `failed!` |
| `run_callbacks :process` | `before_processing` / `after_processing` 等回调 |
| `process` | **子类实现**，也就是你写的那段 |
| `rescue_with_handler` | `rescue_from` 在 mailbox 类上生效 |

注意最后那条：`rescue_with_handler(exception) || raise` 意味着**异常默认会冒泡**（返回 500），只有声明了 `rescue_from` 才被吞。
这与"邮件系统应该吞掉一切"的直觉相反，是故意的：入站邮件失败要能被看见。

<details markdown="1">
<summary>English</summary>

Six layers: instrumentation, status tracking (`processing` → `delivered` unless bounced, `failed` on error), `:process` callbacks, the subclass's `process`, and `rescue_with_handler` with `|| raise` — so exceptions propagate by default and only declared `rescue_from` swallows them. That is deliberate: inbound failures should be visible.

</details>

## 四、退信与状态

```ruby
# :101-111
def bounce_with(message)
  inbound_email.bounced!
  message.deliver_later
end

def bounce_now_with(message)
  inbound_email.bounced!
  message.deliver_now
end
```

源码：`actionmailbox/lib/action_mailbox/base.rb:101-111`。

`bounce_with` 先把状态置 bounced，再**异步**发退信（走 [Action Mailer 的 deliver_later](/posts/actionmailer-delivery-pipeline/)），
`bounce_now_with` 同步发。两者都会让 `track_status_of_inbound_email` 在返回时**不再标 delivered**——因为它检查了 `bounced?`。

五个状态（`enum :status, %i[pending processing delivered failed bounced]`）的语义值得记牢：

| 状态 | 何时 |
| --- | --- |
| `pending` | 刚落库、还没被路由（`enum :status` 的第一个值，`actionmailbox/app/models/action_mailbox/inbound_email.rb:31`） |
| `processing` | `perform_processing` 开始时 |
| `delivered` | `process` 正常返回且未 bounce |
| `bounced` | 找不到路由，或显式 `bounce_with` |
| `failed` | `process` 抛异常且未被 `rescue_from` 处理 |

<details markdown="1">
<summary>English</summary>

`bounce_with` marks bounced then enqueues the bounce mail; `bounce_now_with` sends synchronously. Both prevent the automatic `delivered!` because status tracking checks `bounced?`. The four statuses map to: processing (start), delivered (clean return, no bounce), bounced (no route or explicit bounce), failed (unhandled exception).

</details>

## 五、验证

```ruby
# mailbox_probe.rb —— bin/rails runner
mail = Mail.new(to: "support@example.com", from: "a@b.com", subject: "hi", body: "hello")
inbound = ActionMailbox::InboundEmail.create_and_extract_message_id!(mail.to_s)

puts inbound.status                      # pending（`actionmailbox/app/models/action_mailbox/inbound_email/message_id.rb:16` 建行）
ActionMailbox::Base.route(inbound)
puts inbound.reload.status               # delivered / bounced / failed
puts ActionMailbox::Base.mailbox_for(inbound).inspect
```

测试里更常用 `ActionMailbox::TestHelper#create_inbound_email_from_mail` 与 `assert_emails`，
但上面这段能直接看到"路由 → 执行 → 状态"三步的结果。

<details markdown="1">
<summary>English</summary>

The probe creates an inbound email from a `Mail` object, routes it, and prints status before/after plus the matched mailbox class — the three steps (route, execute, status) in one view.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| mailbox 没被调用 | 路由没命中（地址格式/正则不对） | 用 `Base.mailbox_for(inbound)` 检查；注意顺序 |
| 状态一直 `processing` | `process` 卡住或进程被杀 | 检查外部调用超时；加超时与日志 |
| 收到的邮件 500 | 没有 `rescue_from`，异常冒泡 | 显式声明 `rescue_from`，并决定 bounce 还是 fail |
| 原文找不到 | 附件被清但记录还在 | 清理时 `purge` 附件；或把原文保留期写进策略 |
| 测试里发不出去 | 入站测试需要专用 helper | 用 `ActionMailbox::TestHelper`，别真的 POST |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Mailbox never runs | No route matched (address or regex) | Inspect `Base.mailbox_for`; remember order matters |
| Stuck in `processing` | `process` hung or killed | Add timeouts and logging around external calls |
| Inbound returns 500 | No `rescue_from`, so it raises | Declare `rescue_from` and decide bounce vs fail |
| Raw source missing | Attachment purged, row kept | Purge attachments when cleaning; define retention |
| Tests can't send | Inbound needs the test helper | Use `ActionMailbox::TestHelper`, don't POST |

</details>

## 参考

- `actionmailbox` 8.1.3：`app/models/action_mailbox/inbound_email.rb`、`lib/action_mailbox/router.rb`（`route`、`mailbox_for`）、`lib/action_mailbox/router/route.rb`、`lib/action_mailbox/routing.rb`、`lib/action_mailbox/base.rb`（`receive`、`perform_processing`、`bounce_with`）。
- [Action Mailer 的一条邮件](/posts/actionmailer-delivery-pipeline/) · [Active Storage 的三张表](/posts/activestorage-blob-attachment-variant/)
- [Rails 源码地图](/learning/rails-source-map/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actionmailbox/app/models/action_mailbox/inbound_email.rb` | L30 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/app/models/action_mailbox/inbound_email.rb#L30) |
| `actionmailbox/app/models/action_mailbox/inbound_email.rb` | L31 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/app/models/action_mailbox/inbound_email.rb#L31) |
| `actionmailbox/lib/action_mailbox/router.rb` | L25-L37 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/lib/action_mailbox/router.rb#L25-L37) |
| `actionmailbox/lib/action_mailbox/routing.rb` | L12-L24 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/lib/action_mailbox/routing.rb#L12-L24) |
| `actionmailbox/lib/action_mailbox/base.rb` | L78-L99 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/lib/action_mailbox/base.rb#L78-L99) |
| `actionmailbox/lib/action_mailbox/base.rb` | L101-L111 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/lib/action_mailbox/base.rb#L101-L111) |
| `actionmailbox/app/models/action_mailbox/inbound_email/message_id.rb` | L16 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/app/models/action_mailbox/inbound_email/message_id.rb#L16) |

<!-- source-index:end -->
