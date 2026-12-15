---
title: "测试入站邮件：三个工厂方法，与一个会漏掉路由的默认值"
date: 2026-12-14 18:25:00 -0600
categories: [rails, internals]
tags: [rails, actionmailbox, testing, test-helper, fixtures, inbound-email, routing]
description: >-
  TestHelper 提供 create_* 与 receive_* 两组方法：前者只入库，后者入库并立即 route。默认 status 是 :processing，
  所以间接跳过了 pending → 那条自动排路由的回调——这是最容易误判"测试没走路由"的地方。
---

> 素材：`actionmailbox` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[入库](/posts/actionmailbox-ingress-persistence/)（`create_and_extract_message_id!`）、[从队列到 process](/posts/actionmailbox-queue-routing-incineration/)（`route_later` 的条件）。

测入站邮件只需要问两个问题：**邮件进得来吗**（入库）与**进来后路由对吗**（route）。
`ActionMailbox::TestHelper` 给了两组方法对应这两个问题，而它们之间的差别只在一个默认参数。

## TL;DR

- `create_inbound_email_from_mail`（`:63`）/ `_from_fixture`（`:9`）/ `_from_source`（`:72`）：**只入库**，返回记录。
- `receive_inbound_email_from_*`（`:79-95`）：入库后 `.tap(&:route)`——**同步路由**，不走 job。
- 三个工厂方法默认 `status: :processing`——于是 `pending?` 为假，**`route_later` 不会自动排**。
- 所以想要"生产路径"（排队 → job → 路由）要显式传 `status: :pending`，或直接断言 `RoutingJob` 入队。
- fixture 走 `ActionMailbox::FixtureSet`（放在 `test/fixtures/action_mailbox/inbound_emails/`）。
- 断言侧：`assert_emails`（Action Mailer）与 mailbox 的 `delivered?`/`bounced?` 状态一起用。

<details>
<summary>English</summary>

The helper offers two families: `create_*` inserts only, while `receive_*` inserts and immediately routes. All three factories default to `status: :processing`, which makes `pending?` false and therefore bypasses the `route_later` callback — pass `:pending` when you want the production path.

</details>

## 一、两组方法

```ruby
# actionmailbox/lib/action_mailbox/test_helper.rb:63-77
def create_inbound_email_from_mail(status: :processing, **mail_options, &block)
  mail = Mail.new(mail_options, &block)
  mail[:bcc].include_in_headers = true if mail[:bcc]
  create_inbound_email_from_source mail.to_s, status: status
end

def create_inbound_email_from_source(source, status: :processing)
  ActionMailbox::InboundEmail.create_and_extract_message_id! source, status: status
end
```

源码：`actionmailbox/lib/action_mailbox/test_helper.rb:63-77`。

```ruby
# :85-87
def receive_inbound_email_from_mail(**kwargs, &block)
  create_inbound_email_from_mail(**kwargs, &block).tap(&:route)
end
```

源码：`actionmailbox/lib/action_mailbox/test_helper.rb:85-87`。

| 方法 | 入库 | 路由 | 用途 |
| --- | --- | --- | --- |
| `create_*` | ✅ | ❌（除非 status: :pending 触发回调） | 只测入库/幂等 |
| `receive_*` | ✅ | ✅ 同步 `.route` | 测路由与 `process` |

`receive_*` 的 `.route` 是**同步调用**（直接 `ApplicationMailbox.route`），不走 `RoutingJob`——所以它测不到"队列没消费"这类问题。

<details markdown="1">
<summary>English</summary>

`create_*` inserts only; `receive_*` also calls `route` synchronously, so it exercises the router and the mailbox but never the job.

</details>

## 二、默认 status 的陷阱

```ruby
def create_inbound_email_from_source(source, status: :processing)
```

`create_and_extract_message_id!` 会原样传 `status` 给 `create!`，而 [Routable](/posts/actionmailbox-queue-routing-incineration/) 的回调是：

```ruby
after_create_commit :route_later, if: :pending?
```

于是：

- `status: :processing`（默认）→ `pending?` 假 → **不排 `RoutingJob`**；
- `status: :pending` → 排 job（测试里通常用 test adapter，可以断言入队）。

这不是 bug，而是"测试常想直接控制执行时机"。但如果你在测"生产链路"，默认值会让你误以为"路由没生效"。

<details markdown="1">
<summary>English</summary>

The default `:processing` skips the `route_later` callback because it requires `pending?`; pass `:pending` to exercise the enqueueing path.

</details>

## 三、fixture 与断言

```ruby
# :9-...
def create_inbound_email_from_fixture(fixture_name, status: :processing)
```

源码：`actionmailbox/lib/action_mailbox/test_helper.rb:9`。

fixture 从 `ActionMailbox::FixtureSet` 读原始邮件（默认目录 `test/fixtures/action_mailbox/inbound_emails/`），
所以"一封真实邮件"可以进版本库，用名字引用。

典型测试结构：

```ruby
class SupportMailboxTest < ActionMailbox::TestCase
  test "routes support mail" do
    receive_inbound_email_from_mail(
      to: "support@example.com",
      from: "user@example.com",
      subject: "help",
      body: "please"
    )
    assert_equal "delivered", ActionMailbox::InboundEmail.last.status
  end
end
```

`ActionMailbox::TestCase` 继承 `ActiveSupport::TestCase` 并 include 了 helper，所以不需要手动 include。

<details markdown="1">
<summary>English</summary>

Fixtures come from `ActionMailbox::FixtureSet`, and `ActionMailbox::TestCase` already includes the helper, so tests can use real emails stored in the repo.

</details>

## 四、验证

```ruby
# mailbox_test_probe.rb —— bin/rails runner
ActiveJob::Base.queue_adapter = :test
adapter = ActiveJob::Base.queue_adapter

src_a = "To: support@example.com\r\nSubject: a\r\n\r\nbody A"
src_b = "To: support@example.com\r\nSubject: b\r\n\r\nbody B"

# 1) 不传 status（真实默认）→ pending → after_create_commit 排 RoutingJob
ActionMailbox::InboundEmail.create_and_extract_message_id!(src_a)

# 2) helper 的默认 :processing → pending? 为假 → 不排
ActionMailbox::InboundEmail.create_and_extract_message_id!(src_b, status: :processing)

puts adapter.enqueued_jobs.size        # 1（只有第一条排了）
puts ActionMailbox::InboundEmail.pluck(:status).sort.inspect  # ["pending", "processing"]
```

真实测试里更常用：

```ruby
assert_enqueued_with(job: ActionMailbox::RoutingJob) do
  create_inbound_email_from_mail(to: "support@example.com", from: "u@example.com", subject: "hi", body: "x", status: :pending)
end
```

<details markdown="1">
<summary>English</summary>

The probe contrasts the real default (pending, which enqueues a `RoutingJob`) with the helper's default (`:processing`, which does not), and shows the assertion style used in real tests.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 测试里没触发路由 | 用了 `create_*` 的默认 `:processing` | 用 `receive_*`，或传 `status: :pending` |
| 想测 job 排队 | `receive_*` 同步执行 | 用 `create_*` + `assert_enqueued_with` |
| fixture 找不到 | 目录不对 | 放 `test/fixtures/action_mailbox/inbound_emails/` |
| 断言状态失败 | `route` 抛异常导致 `failed` | 检查 mailbox 里 `rescue_from` |
| Bcc 丢了 | Mail 默认不把 bcc 写进 header | helper 已处理；自己构造时加 `include_in_headers` |

<details>
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Routing never runs in tests | The default `:processing` of `create_*` | Use `receive_*`, or pass `:pending` |
| Want to assert enqueueing | `receive_*` runs synchronously | `create_*` plus `assert_enqueued_with` |
| Fixtures not found | Wrong directory | `test/fixtures/action_mailbox/inbound_emails/` |
| Status assertion fails | `route` raised, marking failed | Check `rescue_from` in the mailbox |
| Bcc missing | Mail omits it by default | The helper handles it; set `include_in_headers` yourself |

</details>

## 参考

- `actionmailbox` 8.1.3：`lib/action_mailbox/test_helper.rb`（`create_*`、`receive_*`、默认 `status`）、`lib/action_mailbox/test_case.rb`、`lib/action_mailbox/fixture_set.rb`。
- [入库](/posts/actionmailbox-ingress-persistence/) · [从队列到 process](/posts/actionmailbox-queue-routing-incineration/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actionmailbox/lib/action_mailbox/test_helper.rb` | L9 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/lib/action_mailbox/test_helper.rb#L9) |
| `actionmailbox/lib/action_mailbox/test_helper.rb` | L63-L77 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/lib/action_mailbox/test_helper.rb#L63-L77) |
| `actionmailbox/lib/action_mailbox/test_helper.rb` | L85-L87 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/lib/action_mailbox/test_helper.rb#L85-L87) |

<!-- source-index:end -->
