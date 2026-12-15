---
title: "邮件模板与附件：mail 里排的那七步"
date: 2026-12-14 15:35:00 -0600
categories: [rails, internals]
tags: [rails, actionmailer, templates, attachments, multipart, mail-gem, rendering]
description: >-
  mail 方法不是"发一封邮件"，而是一段固定流程：套默认值、定 charset、绑定投递方式、渲染模板、拼 parts、
  包 inline 附件、定 content-type、排序。附件必须在 mail 之前加——之后就只剩一个会抛错的代理。
---

> 素材：`actionmailer` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 相关：[出站链路](/posts/actionmailer-delivery-pipeline/)（`deliver_now` 之后）、[模板查找](/posts/actionview-template-lookup/)（邮件复用同一套查找）、[Active Storage](/posts/activestorage-blob-attachment-variant/)（附件存哪）。

`mail` 是 Action Mailer 里唯一有实质逻辑的方法。它把"渲染模板"和"组装 MIME"这两件事串起来，
顺序很重要——`attachments` 在 `mail` 前后返回的是两个不同的对象，就是这个顺序的直接后果。

## TL;DR

- `mail`（`actionmailer/lib/action_mailer/base.rb:865`）七步：`apply_defaults` → 设 charset → `wrap_delivery_behavior!` → 写 headers → **`collect_responses`（渲染模板）** → `create_parts_from_responses` → `wrap_inline_attachments` → 定 content-type → 排序 parts。
- 模板查找由 `ActionMailer::Collector` 负责（`collector.rb` 的 `any` / `custom`），按 format 选模板。
- `attachments`（`:756`）：`mail` **之前**返回真实 `Mail::Message#attachments`；之后返回 `LateAttachmentsProxy`，再赋值直接抛 `RuntimeError`。
- 有附件时 content-type 自动变 `multipart/mixed`；有 inline 附件时是 `multipart/related`。
- `mail` 会被幂等调用：`@_mail_was_called` 为真且无新 header/block 时直接返回已有 message。
- 所以"在方法末尾再 `attachments[...]=`"是不可行的——这是框架级的约束，不是风格问题。

<details markdown="1">
<summary>English</summary>

`mail` is a fixed seven-step pipeline: defaults, charset, delivery behaviour, headers, **template rendering**, part assembly, inline attachment wrapping, content-type, then part sorting. Templates are located by `ActionMailer::Collector`. `attachments` returns the real collection before `mail` and a `LateAttachmentsProxy` after it, where assignment raises. Attachments make the message `multipart/mixed`, inline ones `multipart/related`, and `mail` is idempotent once `@_mail_was_called` is set.

</details>

## 一、mail 的七步

```ruby
# actionmailer/lib/action_mailer/base.rb:865-894
def mail(headers = {}, &block)
  return message if @_mail_was_called && headers.blank? && !block

  content_type = headers[:content_type]
  headers = apply_defaults(headers)
  message.charset = charset = headers[:charset]

  wrap_delivery_behavior!(headers[:delivery_method], headers[:delivery_method_options])
  assign_headers_to_message(message, headers)

  responses = collect_responses(headers, &block)
  @_mail_was_called = true

  create_parts_from_responses(message, responses)
  wrap_inline_attachments(message)

  message.content_type = set_content_type(message, content_type, headers[:content_type])
  message.charset      = charset
  ...
  message
end
```

源码：`actionmailer/lib/action_mailer/base.rb:865-894`。

| 步骤 | 作用 |
| --- | --- |
| `apply_defaults` | 套类级 `default from:/reply_to:` 等 |
| `wrap_delivery_behavior!` | 绑定投递方式（[出站那篇](/posts/actionmailer-delivery-pipeline/)的 `delivery_handler`） |
| `assign_headers_to_message` | subject/to/cc/bcc/date 写进 `Mail::Message` |
| `collect_responses` | **渲染模板**（text/html 可能各一份） |
| `create_parts_from_responses` | 把渲染结果变成 MIME parts |
| `wrap_inline_attachments` | 把 inline 附件包成 `multipart/related` |
| `set_content_type` | 按是否有附件/是否 multipart 决定类型 |

注意 charset 被设了两次（开头与结尾）：中间渲染可能改动它，最后再对齐一次。

<details markdown="1">
<summary>English</summary>

Defaults, delivery behaviour, headers, rendering, part creation, inline wrapping, content type and sorting. Charset is set twice because rendering can change it.

</details>

## 二、attachments：前后两个对象

```ruby
# :756-766
def attachments
  if @_mail_was_called
    LateAttachmentsProxy.new(@_message.attachments)
  else
    @_message.attachments
  end
end
```

源码：`actionmailer/lib/action_mailer/base.rb:756-766`。

```ruby
# :769-777
class LateAttachmentsProxy < SimpleDelegator
  def inline; self end
  def []=(_name, _content); _raise_error end
```

源码：`actionmailer/lib/action_mailer/base.rb:769-777`。

两个要点：

1. **`mail` 之前**：`attachments["a.pdf"] = File.read(...)` 正常，因为 parts 还没生成；
2. **`mail` 之后**：拿到的是一个只读代理，`[]=` 直接抛 `RuntimeError`（消息里明确写 "Can't add attachments after `mail` was called"）。

所以正确写法永远是：

```ruby
def welcome(user)
  attachments["invoice.pdf"] = File.read(path)
  attachments.inline["logo.png"] = File.read(logo_path)
  mail(to: user.email, subject: "Welcome")
end
```

反过来，`mail` 之后再改 `attachments` 在测试里可能"看起来没报错"（因为代理允许读），但一旦赋值就炸。

<details markdown="1">
<summary>English</summary>

Before `mail` you get the real collection; after it you get a read-only proxy whose `[]=` raises. Attach first, then call `mail`.

</details>

## 三、模板是怎么被选中的

`collect_responses` 内部用 `ActionMailer::Collector`（`collector.rb`）：
`any` 收集所有格式的模板，`custom(mime)` 指定某一种。查找走的是同一个 `lookup_context`（[模板查找那篇](/posts/actionview-template-lookup/)），
所以邮件模板的"就近优先"规则与视图完全一致：`mailers/user_mailer/welcome.html.erb`。

一个实用推论：**邮件也可以只给 block 不给模板**（`mail { |format| format.text { render plain: "hi" } }`），
这时 `collect_responses` 直接收集 block 的返回值，不查文件。

<details markdown="1">
<summary>English</summary>

`Collector#any`/`custom` resolve templates through the same lookup context as views, so mailer templates follow identical precedence. A block can replace the template entirely.

</details>

## 四、验证

```ruby
# mailer_probe.rb —— bin/rails runner
class ProbeMailer < ActionMailer::Base
  default from: "a@example.com"

  def welcome
    attachments["a.txt"] = "hello"
    attachments.inline["logo.png"] = "x"
    mail(to: "b@example.com", subject: "hi") do |format|
      format.text { render plain: "body" }
    end
  end
end

m = ProbeMailer.welcome.message
puts m.multipart?.inspect                 # true（有附件）
puts m.attachments.map(&:filename).inspect
puts m.content_type                       # multipart/mixed（含 inline 时为 related/mixed 视结构）

# 之后再赋值会抛
begin
  ProbeMailer.welcome.attachments["late.txt"] = "x"
rescue RuntimeError => e
  puts "late attachment raises"
end
```

最后一段依赖"先 `message` 触发了 `mail`"，所以赋值落在代理上——这正是线上偶发 `RuntimeError` 的来源。

<details markdown="1">
<summary>English</summary>

The probe builds a multipart message with a regular and an inline attachment, prints the structure, then shows the late-attachment RuntimeError once `message` has triggered `mail`.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| `Can't add attachments after mail` | 在 `mail` 之后赋值 | 把附件放到 `mail` 前 |
| 附件名乱码 | 非 ASCII 文件名没编码 | 用 `Mail` 的自动编码，别手动拼 header |
| 邮件只有纯文本 | 只有 `.text.erb` | 加 `.html.erb` 或显式 `format` |
| inline 图片不显示 | content-type 或 cid 不匹配 | 用 `attachments.inline["logo.png"]` + `image_tag attachments["logo.png"].url` |
| `default from:` 不生效 | 被 `mail(from:)` 覆盖 | 检查是否有显式 from |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| `Can't add attachments after mail` | Assigning late | Attach before `mail` |
| Garbled attachment names | Manual header encoding | Let Mail encode |
| Text-only emails | No HTML template | Add one, or set `format` |
| Inline images missing | content-type/cid mismatch | Use `attachments.inline` and its `url` |
| `default from:` ignored | Overridden by `mail(from:)` | Check for an explicit from |

</details>

## 参考

- `actionmailer` 8.1.3：`lib/action_mailer/base.rb`（`mail`、`attachments`、`LateAttachmentsProxy`、`collect_responses`）、`lib/action_mailer/collector.rb`。
- [出站链路](/posts/actionmailer-delivery-pipeline/) · [模板查找](/posts/actionview-template-lookup/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actionmailer/lib/action_mailer/base.rb` | L756-L766 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/base.rb#L756-L766) |
| `actionmailer/lib/action_mailer/base.rb` | L769-L777 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/base.rb#L769-L777) |
| `actionmailer/lib/action_mailer/base.rb` | L865 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/base.rb#L865) |
| `actionmailer/lib/action_mailer/base.rb` | L865-L894 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/base.rb#L865-L894) |

<!-- source-index:end -->
