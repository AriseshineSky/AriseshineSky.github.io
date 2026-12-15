---
title: "Action Mailer 的一条邮件：message 从哪来，deliver_later 走哪去"
date: 2026-12-14 11:15:00 -0600
categories: [rails, internals]
tags: [rails, actionmailer, mail, delivery, interceptor, activejob, callbacks]
description: >-
  Notifier.welcome(...) 返回的不是字符串而是一个 MessageDelivery 包装：它持有 mailer 实例与 action 参数，
  deliver_now 才真正处理并发送，deliver_later 把同样的参数丢给 MailDeliveryJob。三个方法名差一个感叹号，
  语义差在"跳过 perform_deliveries 检查"。
---

> 素材：`actionmailer` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 组件总览：[Rails 源码地图](/learning/rails-source-map/)；异步机制见 [事务与回调](/posts/activerecord-transactions-callbacks/)（`deliver_later` 与 after_commit 的关系同一类问题）。

邮件链路是 Rails 里少数"三层库叠在一起"的地方：Action Mailer 包 Mail gem，Mail gem 再包 delivery method。
搞清每层负责什么，才能回答"我的 interceptor 为什么没跑""deliver_later 为什么丢了我刚改的 message"。

## TL;DR

- `Notifier.welcome(user)` 返回 **`ActionMailer::MessageDelivery`**，不是 `Mail::Message`；它只是把 `(mailer 类, action, 参数)` 记下来。
- `deliver_now`：拿 `processed_mailer`（懒建、`mailer.process(action, *args)`）→ `handle_exceptions` → `run_callbacks(:deliver)` → `message.deliver`。
- `deliver_now!` 与 `deliver_now` 的差别只在最后一步：`deliver!` 跳过 `perform_deliveries` 与 `raise_delivery_errors` 检查。
- `deliver_later` 不发送，只 `enqueue_delivery :deliver_now`，参数丢给 `ActionMailer::MailDeliveryJob`；**参数是唯一传递物**。
- 所以"先访问 message 再 `deliver_later`"会直接抛错——本地的修改没法传给 job。
- `wrap_delivery_behavior` 才是真正绑定投递方式的地方：`delivery_handler = self`，按 symbol/class 选 Mail 的 delivery_method。
- `deliver.action_mailer` 事件在 `deliver_mail` 里发出，payload 有 mailer/message_id/subject/to/from 等。

<details markdown="1">
<summary>English</summary>

`Notifier.welcome(user)` returns a **`MessageDelivery`**, not a `Mail::Message`: it only records the mailer class, action and arguments. `deliver_now` builds the processed mailer lazily, runs `handle_exceptions` and the `:deliver` callbacks, then calls `message.deliver`; `deliver_now!` differs only in using `deliver!`, which skips the `perform_deliveries`/`raise_delivery_errors` checks. `deliver_later` sends nothing — it enqueues `MailDeliveryJob` with the same arguments, which is why touching the message first raises. `wrap_delivery_behavior` binds the delivery method (`delivery_handler = self`), and `deliver.action_mailer` is emitted in `deliver_mail` with the usual payload fields.

</details>

## 一、返回值只是一个包装

```ruby
# actionmailer/lib/action_mailer/message_delivery.rb:168-173
def processed_mailer
  @processed_mailer ||= @mailer_class.new.tap do |mailer|
    mailer.process @action, *@args
  end
end
```

源码：`actionmailer/lib/action_mailer/message_delivery.rb:168-173`。

`Notifier.welcome(user)` 触发的是 `method_missing` → 构造 `MessageDelivery.new(self, :welcome, user)`。
**此时 mailer 方法还没执行**，`Mail::Message` 也还不存在——`processed_mailer` 被调用时才 `process`。
这解释了两件事：

- 大邮件模板不会在"生成邮件对象"时渲染；
- `deliver_later` 之前访问 `message` 会触发渲染，然后再入队就晚了。

## 二、deliver_now：四层嵌套

```ruby
# :157-163
def deliver_now
  processed_mailer.handle_exceptions do
    processed_mailer.run_callbacks(:deliver) do
      message.deliver
    end
  end
end
```

源码：`actionmailer/lib/action_mailer/message_delivery.rb:157-163`。

从外到内四层，各自负责一件事：

| 层 | 负责 | 失败时 |
| --- | --- | --- |
| `handle_exceptions` | 把异常交给 mailer 类（`rescue_from`） | 按 mailer 的声明处理 |
| `run_callbacks(:deliver)` | `before_action` / `after_action`（`ActionMailer::Callbacks`） | 回调链中断 |
| `message.deliver` | **Mail gem** 的投递，内部调 delivery method | 由 `raise_delivery_errors` 决定是否抛 |
| `deliver_mail` | 只在 `wrap_delivery_behavior` 那侧包 instrumentation | 不影响投递 |

`deliver_now!`（`:145`）把最后一步换成 `message.deliver!`：**跳过 `perform_deliveries` 开关**（测试环境常用）。

<details markdown="1">
<summary>English</summary>

Four nested layers: the mailer's exception handling, the `:deliver` callbacks, Mail's `deliver` (which calls the delivery method), and instrumentation inside `deliver_mail`. `deliver_now!` swaps the last step for `deliver!`, bypassing the `perform_deliveries` switch.

</details>

## 三、deliver_later：只传参数

```ruby
# :136-138
def deliver_later(options = {})
  enqueue_delivery :deliver_now, options
end
```

源码：`actionmailer/lib/action_mailer/message_delivery.rb:136-138`。

`enqueue_delivery` 先检查 `processed?`，是就直接抛：

> "You've accessed the message before asking to deliver it later … Only the mailer method *arguments* are passed with the delivery job!"

这是整个 Action Mailer 最容易踩的坑：**`deliver_later` 只传参数**，本地改过的 message（改主题、加附件、改收件人）不会进 job。

job 本身很短：

```ruby
# actionmailer/lib/action_mailer/mail_delivery_job.rb:11-30
class MailDeliveryJob < ActiveJob::Base # :nodoc:
  queue_as do
    mailer_class = arguments.first.constantize
    mailer_class.deliver_later_queue_name
  end

  rescue_from StandardError, with: :handle_exception_with_mailer_class

  def perform(mailer, mail_method, delivery_method, args:, kwargs: nil, params: nil)
```

源码：`actionmailer/lib/action_mailer/mail_delivery_job.rb:11-30`。

三件事：**队列名由 mailer 类决定**（`deliver_later_queue_name`）、**异常交回 mailer 类处理**（所以 `rescue_from` 对后台投递同样有效）、
`params` 支持 parameterized mailer。

<details markdown="1">
<summary>English</summary>

`deliver_later` only enqueues; if the message was already processed it raises, because only the arguments travel with the job. `MailDeliveryJob` derives its queue from `deliver_later_queue_name`, routes exceptions back to the mailer class (so `rescue_from` still applies), and supports parameterized mailers.

</details>

## 四、投递方式与 interceptor 挂在哪

```ruby
# actionmailer/lib/action_mailer/delivery_methods.rb:57-67
def wrap_delivery_behavior(mail, method = nil, options = nil) # :nodoc:
  method ||= delivery_method
  mail.delivery_handler = self

  case method
  when NilClass
    raise "Delivery method cannot be nil"
  when Symbol
    if klass = delivery_methods[method]
      mail.delivery_method(klass, (send(:"#{method}_settings") || {}).merge(options || {}))
```

源码：`actionmailer/lib/action_mailer/delivery_methods.rb:57-67`。

这段是"Rails 把 Mail gem 接上自己的配置"的位置：`delivery_handler = self` 让 Mail 在投递时回调 mailer 实例（`deliver_mail`），
于是 `deliver.action_mailer` 事件才能在 **Mail 真正投递时**发出。

interceptor 与 observer 是另一套机制：`register_interceptor`（`actionmailer/lib/action_mailer/base.rb:548`）把对象注册到 Mail 的全局列表，
**作用点在 Mail gem 内部**（`Mail::Message#deliver` 前后），所以：

- 它们对 `deliver_now` 与 `deliver_later` 都生效（job 里也是 `message.send(:deliver_now)`）；
- 但如果绕过 Mail（自己调 SMTP 客户端），它们不会执行；
- `preview_interceptors` 只在 preview 场景生效，是另一张表。

<details markdown="1">
<summary>English</summary>

`wrap_delivery_behavior` is where Rails wires Mail to its configuration: `delivery_handler = self` lets Mail call back into the mailer, which is how `deliver.action_mailer` fires *at delivery time*. Interceptors and observers are registered on Mail's global lists and act inside Mail's `deliver`, so they apply to both immediate and enqueued delivery — but not if you bypass Mail entirely.

</details>

## 五、验证

```ruby
# mail_probe.rb —— bin/rails runner
deliveries = []
ActiveSupport::Notifications.subscribe("deliver.action_mailer") { |*_, p| deliveries << p[:subject] }

mail = Notifier.welcome(User.first)      # 还没处理
puts mail.class                           # ActionMailer::MessageDelivery
puts mail.message.subject                 # 这里才触发 process
mail.deliver_now
puts deliveries.inspect

begin
  m = Notifier.welcome(User.first)
  m.message          # 先访问，触发 process
  m.deliver_later    # 同一个对象再入队 => 直接 raise
rescue => e
  puts e.message     # => "You've accessed the message before asking to deliver it later..."
end

# 换一个新对象就没事：每次调用都返回新的 MessageDelivery
Notifier.welcome(User.first).deliver_later
```

最后一段的对比很关键：**`deliver_later` 本身不报错，报错的是"同一个对象先访问过 message 再入队"**。

<details markdown="1">
<summary>English</summary>

The probe shows the wrapper class, that `message` triggers processing, the `deliver.action_mailer` payload, and that the error belongs to "accessed message then enqueued" — not to `deliver_later` itself.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| `deliver_later` 抛"accessing message before" | 同一个对象先读了 `message` | 入队前别碰 message；要改内容就改 mailer 方法 |
| 后台投递报错没有 `rescue_from` | job 里异常交回 mailer 类 | 确认 `rescue_from` 写在 mailer 上 |
| 测试环境真的发出去了 | `deliver_now!` 跳过 `perform_deliveries` | 测试用 `deliver_now` 或设 `perform_deliveries = false` |
| interceptor 没执行 | 绕过了 Mail gem | 走 `message.deliver`，别自己拼 SMTP |
| 队列名不对 | `deliver_later_queue_name` 未设 | 在 mailer 或全局配置里指定 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| `deliver_later` raises about accessing the message | The same object touched `message` first | Don't touch it; change the mailer method instead |
| Background delivery ignores `rescue_from` | Exceptions route back to the mailer class | Declare `rescue_from` on the mailer |
| Test environment actually sends | `deliver_now!` bypasses `perform_deliveries` | Use `deliver_now`, or disable deliveries |
| Interceptors don't run | Mail was bypassed | Deliver through `message.deliver` |
| Wrong queue | `deliver_later_queue_name` unset | Configure it on the mailer or globally |

</details>

## 参考

- `actionmailer` 8.1.3：`lib/action_mailer/message_delivery.rb`（`deliver_now`、`deliver_later`、`processed_mailer`）、`lib/action_mailer/base.rb`（`deliver_mail`、`register_interceptor`）、`lib/action_mailer/delivery_methods.rb`（`wrap_delivery_behavior`）、`lib/action_mailer/mail_delivery_job.rb`。
- [事务与回调](/posts/activerecord-transactions-callbacks/)：为什么 `deliver_later` 常被放进 `after_commit`。
- [Rails 源码地图](/learning/rails-source-map/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actionmailer/lib/action_mailer/message_delivery.rb` | L136-L138 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/message_delivery.rb#L136-L138) |
| `actionmailer/lib/action_mailer/message_delivery.rb` | L157-L163 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/message_delivery.rb#L157-L163) |
| `actionmailer/lib/action_mailer/message_delivery.rb` | L168-L173 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/message_delivery.rb#L168-L173) |
| `actionmailer/lib/action_mailer/mail_delivery_job.rb` | L11-L30 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/mail_delivery_job.rb#L11-L30) |
| `actionmailer/lib/action_mailer/delivery_methods.rb` | L57-L67 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/delivery_methods.rb#L57-L67) |
| `actionmailer/lib/action_mailer/base.rb` | L548 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/base.rb#L548) |

<!-- source-index:end -->
