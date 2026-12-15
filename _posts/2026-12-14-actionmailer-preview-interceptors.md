---
title: "Mailer Preview 与 Interceptor：没有请求也能看邮件，发送前还能改"
date: 2026-12-14 15:40:00 -0600
categories: [rails, internals]
tags: [rails, actionmailer, preview, interceptor, observer, mail-gem, development]
description: >-
  Preview 是"用一组参数渲染邮件并展示"的普通类，名字去掉 Preview 后缀就是 URL 里那段；Interceptor 注册在 Mail 全局，
  在真正投递前拿到 message 并可以修改——两者解决的是不同阶段的问题。
---

> 素材：`actionmailer` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 相关：[出站链路](/posts/actionmailer-delivery-pipeline/)（`deliver_now` 里 interceptor 何时生效）、[模板与附件](/posts/actionmailer-templates-attachments/)（`mail` 之前）。

开发邮件最烦的两件事：**没有真实请求怎么渲染**、**怎么在不改业务代码的前提下拦截所有邮件**。
Rails 的答案分别是 `ActionMailer::Preview` 与 `Mail` 的 interceptor，前者是应用层，后者挂在 Mail gem 上。

## TL;DR

- `Preview.call(email, params)`（`actionmailer/lib/action_mailer/preview.rb:88`）三行：`new(params)` → `public_send(email)` → `inform_preview_interceptors(message)`。
- `preview_name`（`:116`）= 类名去掉 `Preview` 后缀再 `underscore`，所以 `UserMailerPreview` → `user_mailer`，即 URL 里的那一段。
- `find(preview)`（`:111`）按 `preview_name` 找类；`emails` 列出所有可预览的方法名。
- `register_interceptor`（`actionmailer/lib/action_mailer/base.rb:548`）就是把类注册到 `Mail.register_interceptor`——**全局**，对 `deliver_now` 与 `deliver_later` 都生效。
- Preview interceptor 只在预览时生效（`preview_interceptors`），不会影响真实发送。
- 因为 interceptor 拿到的是 `Mail::Message`，它可以改 header、加附件、甚至**换成另一个收件人**——这是"测试环境拦截所有邮件"的实现方式。

<details markdown="1">
<summary>English</summary>

`Preview.call` instantiates, invokes the mailer method and runs preview interceptors; `preview_name` is the class name minus `Preview`, underscored, which is the URL segment. `register_interceptor` hooks into Mail globally, so it applies to immediate and enqueued delivery, and preview interceptors only fire during previews. Since interceptors receive the `Mail::Message`, they can rewrite headers, add attachments, or redirect recipients.

</details>

## 一、Preview：三行

```ruby
# actionmailer/lib/action_mailer/preview.rb:88-94
def call(email, params = {})
  preview = new(params)
  message = preview.public_send(email)
  inform_preview_interceptors(message)
  message
end
```

源码：`actionmailer/lib/action_mailer/preview.rb:88-94`。

三行各有含义：

1. **`new(params)`**：preview 类可以带参数（来自 URL query），所以能给模板塞不同数据；
2. **`public_send(email)`**：preview 里的方法就是"一个场景"，通常直接调 mailer 并 `.message`；
3. **`inform_preview_interceptors`**：只在预览时跑 `preview_interceptors`，与真实发送的 interceptor 分开。

命名规则在 `preview_name`：

```ruby
# :116-118
def preview_name
  name.delete_suffix("Preview").underscore
end
```

源码：`actionmailer/lib/action_mailer/preview.rb:116-118`。

所以 `UserMailerPreview` → `user_mailer`，访问 `/rails/mailers/user_mailer/welcome` 就见 `welcome` 这个方法。

<details markdown="1">
<summary>English</summary>

Instantiation with params, invoking the scenario method, then preview-only interceptors. The class name minus `Preview`, underscored, is the URL segment.

</details>

## 二、Interceptor：挂在 Mail 上

```ruby
# actionmailer/lib/action_mailer/base.rb:548-550
def register_interceptor(interceptor)
  Mail.register_interceptor(observer_class_for(interceptor))
end
```

源码：`actionmailer/lib/action_mailer/base.rb:548-550`。

`observer_class_for` 允许传类、字符串或符号（字符串会被 camelize 再 constantize）。
注册之后，**每封经过 Mail 投递的邮件**都会在发送前调用 `delivering_email(message)`：

```ruby
class DeliveryInterceptor
  def self.delivering_email(message)
    message.subject = "[test] #{message.subject}"
  end
end
ActionMailer::Base.register_interceptor(DeliveryInterceptor)
```

三个实际用途：

| 用途 | 做法 |
| --- | --- |
| 测试环境拦截全部邮件 | interceptor 里改收件人，或直接 `message.perform_deliveries = false` |
| 统一加前缀/密送 | 改 `subject`/`bcc` |
| 审计日志 | 记录 message_id、收件人、大小 |

`observer`（`register_observer`）与 interceptor 的区别只在时机：**observer 在投递之后**（`delivered_email`），
适合统计与日志；interceptor 在投递之前，适合修改。

<details markdown="1">
<summary>English</summary>

Registering delegates to Mail, whose `delivering_email(message)` hook runs before every delivery — useful for rewriting recipients in test, prefixing subjects, or auditing. Observers run after delivery and are for logging rather than mutation.

</details>

## 三、两者的边界

| | Preview | Interceptor |
| --- | --- | --- |
| 生效范围 | 只有 `/rails/mailers` 页面 | 所有 Mail 投递 |
| 能否改 message | 能（preview interceptor） | 能 |
| 是否发信 | 不发 | 不影响是否发，只改内容 |
| 典型误用 | 在 preview 类里写业务逻辑 | 在其中做耗时操作（每封信都跑） |

一个容易忽略的点：**preview 的 `call` 不走 `deliver_now`**，所以它不会触发 `deliver.action_mailer` 事件，
也不会经过 delivery method。想让 preview 里的改动影响真实发送，必须用全局 interceptor。

<details markdown="1">
<summary>English</summary>

Previews only exist on the mailers page and never send; interceptors apply to every delivery and can mutate the message. A preview's `call` never reaches `deliver_now`, so it neither emits `deliver.action_mailer` nor touches the delivery method.

</details>

## 四、验证

```ruby
# preview_probe.rb —— bin/rails runner
puts UserMailerPreview.preview_name          # "user_mailer"
puts UserMailerPreview.emails.first(3).inspect
puts UserMailerPreview.find("user_mailer")&.name

msg = UserMailerPreview.call("welcome")
puts msg.subject
puts msg.to.inspect

# 全局 interceptor
class Prefix
  def self.delivering_email(m) = m.subject = "[x] #{m.subject}"
end
ActionMailer::Base.register_interceptor(Prefix)
puts UserMailer.welcome.message.subject     # 前缀只在投递前加，这里看不到
```

最后一行要注意：**interceptor 在 `mail` 之后、投递之前跑**，所以直接看 `.message` 看不到改动——
只有真正 `deliver_now` 时才会生效。

<details markdown="1">
<summary>English</summary>

The probe resolves preview names and calls a scenario; the final line shows that interceptor mutations appear only at delivery time, not on `message` itself.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| `/rails/mailers` 里没有我的 preview | 类名/文件名不符合约定 | 放 `test/mailers/previews` 或 `app/mailers`，命名 `XxxPreview` |
| preview 打不开 | 方法名不是 public 实例方法 | 改成 public |
| 测试环境邮件真发出去 | 没注册 interceptor / 没关 `perform_deliveries` | interceptor 或配置关掉 |
| interceptor 改了但没生效 | 在 `deliver_later` 的 job 里看 message | 它只在投递时跑 |
| observer 拿不到数据 | 与 interceptor 混淆 | observer 用 `delivered_email` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Preview missing from the mailers page | Naming/location | Use `XxxPreview` in the previews path |
| Preview won't open | Method isn't a public instance method | Make it public |
| Tests actually send | No interceptor and deliveries enabled | Intercept, or disable deliveries |
| Interceptor changes invisible | You inspected `message` | It runs at delivery time |
| Observer has no data | Confused with interceptor | Implement `delivered_email` |

</details>

## 参考

- `actionmailer` 8.1.3：`lib/action_mailer/preview.rb`（`call`、`find`、`preview_name`）、`lib/action_mailer/base.rb`（`register_interceptor`、`register_observer`、`observer_class_for`）。
- [出站链路](/posts/actionmailer-delivery-pipeline/) · [模板与附件](/posts/actionmailer-templates-attachments/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actionmailer/lib/action_mailer/preview.rb` | L88 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/preview.rb#L88) |
| `actionmailer/lib/action_mailer/preview.rb` | L88-L94 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/preview.rb#L88-L94) |
| `actionmailer/lib/action_mailer/preview.rb` | L116-L118 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/preview.rb#L116-L118) |
| `actionmailer/lib/action_mailer/base.rb` | L548 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/base.rb#L548) |
| `actionmailer/lib/action_mailer/base.rb` | L548-L550 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/base.rb#L548-L550) |

<!-- source-index:end -->
