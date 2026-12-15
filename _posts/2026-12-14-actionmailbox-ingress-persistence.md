---
title: "入站邮件入库：一行记录、一个 blob，和一次靠唯一索引的幂等"
date: 2026-12-14 16:15:00 -0600
categories: [rails, internals]
tags: [rails, actionmailbox, inbound-email, message-id, checksum, idempotency, active-storage]
description: >-
  所有 ingress 最后只共享一句话：create_and_extract_message_id!(source)。它算 SHA1、取 Message-ID、
  把原文存成 blob、写一行 InboundEmail，并靠 message_checksum 的唯一索引把重复投递变成 nil。
---

> 素材：`actionmailbox` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[一封入站邮件怎么走到 process](/posts/actionmailbox-inbound-email/)（整体链路）、[上传的两半](/posts/activestorage-upload-unfurl/)（blob 怎么建）。

五个 ingress 端点（SendGrid、Mailgun、Postmark、relay、测试）看起来各写各的，但**入库那一句完全相同**。
这一篇就看那一句：它做了四件事，其中一件（幂等）是邮件系统里最容易被忽略、又最容易在重投时暴露的。

## TL;DR

- 共享入口是 `InboundEmail.create_and_extract_message_id!(source, **options)`（`actionmailbox/app/models/action_mailbox/inbound_email/message_id.rb:16`）。
- 四步：算 `message_checksum`（原文 SHA1）→ 取 Message-ID（缺失则生成）→ 把原文存成 `raw_email` blob → `create!` 一行。
- **幂等靠 `message_checksum` 的唯一索引**：并发/重复投递撞索引时 `rescue ActiveRecord::RecordNotUnique` 返回 `nil`，不抛错。
- 原文存成 `message.eml`、`content_type: "message/rfc822"`，service 由 `ActionMailbox.storage_service` 决定。
- Message-ID 缺失时用 checksum 生成一个（日志里有 warning），所以**永远有一行有 ID**。
- 因此"同一封邮件被 SendGrid 重投三次"只会产生一行记录——这是设计，不是巧合。

<details markdown="1">
<summary>English</summary>

All ingresses share one call. It computes a SHA1 checksum of the source, extracts (or generates) the Message-ID, uploads the raw source as a blob, and creates the row; duplicates collide on the checksum unique index and are rescued into nil, which makes redelivery idempotent.

</details>

## 一、四步

```ruby
# actionmailbox/app/models/action_mailbox/inbound_email/message_id.rb:16-24
def create_and_extract_message_id!(source, **options)
  message_checksum = OpenSSL::Digest::SHA1.hexdigest(source)
  message_id = extract_message_id(source) || generate_missing_message_id(message_checksum)

  create! raw_email: create_and_upload_raw_email!(source),
    message_id: message_id, message_checksum: message_checksum, **options
rescue ActiveRecord::RecordNotUnique
  nil
end
```

源码：`actionmailbox/app/models/action_mailbox/inbound_email/message_id.rb:16-24`。

| 步骤 | 细节 |
| --- | --- |
| checksum | `SHA1(source)`——不是 MD5，也不是 Message-ID |
| Message-ID | `Mail.from_source(source).message_id`，缺失则用 checksum 生成 |
| raw_email | `create_and_upload!` 建 blob（`message.eml`、`message/rfc822`） |
| 写入 | `create!` 带 `message_checksum`，撞唯一索引就返回 nil |

```ruby
# :35-38
def create_and_upload_raw_email!(source)
  ActiveStorage::Blob.create_and_upload! io: StringIO.new(source), filename: "message.eml", content_type: "message/rfc822",
                                         service_name: ActionMailbox.storage_service
end
```

源码：`actionmailbox/app/models/action_mailbox/inbound_email/message_id.rb:35-38`。

注意 `service_name:`——入站邮件可以用与普通附件不同的存储（例如单独一个桶），由 `ActionMailbox.storage_service` 配置。

<details markdown="1">
<summary>English</summary>

Checksum is SHA1 of the raw source (not the Message-ID), the Message-ID is extracted or generated, the source becomes a `message.eml` blob on a configurable service, and the insert relies on the checksum unique index to reject duplicates.

</details>

## 二、幂等为什么重要

邮件投递是 **at-least-once**：SendGrid/Mailgun 超时会重投，relay 也可能重复调用。没有幂等，一次网络抖动就会产生两行记录、两次 `route`、两次 `process`——对"下单确认邮件"这种场景是灾难。

Rails 的做法很朴素：**给 checksum 建唯一索引，撞了就当作已处理**。

```ruby
rescue ActiveRecord::RecordNotUnique
  nil
end
```

返回 `nil` 而不是抛异常，是因为 ingress controller 只关心"HTTP 要回 200"——重投时回 500 会让对方继续重投，形成风暴。

代价也要知道：**checksum 相同但内容"有意不同"的邮件会被当成重复**（例如两个用户收到同一封模板邮件的原文完全一致时——实际几乎不可能，因为 Message-ID 不同，但 raw source 的 checksum 只看原文）。所以幂等的判定是"原文一模一样"，而非"语义重复"。

<details markdown="1">
<summary>English</summary>

Delivery is at-least-once, so duplicates are expected; the unique index on the checksum turns them into no-ops, and returning nil (rather than 500) prevents retry storms. The trade-off is that identity is byte-exactness of the source, not semantic equivalence.

</details>

## 三、Message-ID 的兜底

```ruby
# :28-33
def generate_missing_message_id(message_checksum)
  Mail::MessageIdField.new("<#{message_checksum}@#{::Socket.gethostname}.mail>").message_id.tap do |message_id|
    logger.warn "Message-ID couldn't be parsed or is missing. Generated a new Message-ID: #{message_id}"
  end
end
```

源码：`actionmailbox/app/models/action_mailbox/inbound_email/message_id.rb:28-33`。

两个细节：

- **用 checksum 当本地部分**：同一封缺 ID 的邮件重复投递会生成同一个 ID（进一步保证幂等）；
- **带主机名后缀**：形如 `@host.mail`，避免与真实 ID 空间冲突。

所以 `message_id` 在库里有唯一性语义，`message_checksum` 才是幂等键——两者不要混用。

<details markdown="1">
<summary>English</summary>

Missing IDs are generated from the checksum plus a hostname suffix, so redelivery of the same malformed message yields the same ID; the checksum remains the idempotency key.

</details>

## 四、验证

```ruby
# inbound_probe.rb —— bin/rails runner
source = File.read("tmp/sample.eml")

a = ActionMailbox::InboundEmail.create_and_extract_message_id!(source)
b = ActionMailbox::InboundEmail.create_and_extract_message_id!(source)

puts a&.id
puts b.inspect                       # nil（撞唯一索引）
puts ActionMailbox::InboundEmail.count
puts a.raw_email.attached?           # true
puts a.raw_email.content_type        # message/rfc822
puts a.message_checksum[0, 12]
```

第二行与第三行是重点：**重复投递返回 nil、库里仍只有一行**。

<details markdown="1">
<summary>English</summary>

The probe inserts the same source twice: the second returns nil and the count stays at one, while the raw email is attached with the rfc822 type.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 同一封邮件出现两行 | 没有唯一索引（迁移没跑全） | 检查 `message_checksum` 唯一索引 |
| ingress 一直 500 导致重投风暴 | 幂等之外抛错 | 让入库失败也返回 200/204，或修掉根因 |
| `message_id` 为 nil | 老数据或手工插入 | 用 `create_and_extract_message_id!` |
| 原文丢失 | 附件被清但行还在 | 清理时连带 `purge` raw_email |
| 入站邮件占了主存储 | 没配 `storage_service` | `ActionMailbox.storage_service = :inbound` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Duplicate rows per message | Missing unique index | Verify the checksum index |
| Retry storms after 500 | Failures outside the idempotent path | Return 200/204, or fix the cause |
| `message_id` is nil | Legacy or manual inserts | Use `create_and_extract_message_id!` |
| Raw source missing | Blob purged but row kept | Purge together with the row |
| Inbound mail fills the main bucket | No `storage_service` | Configure a separate service |

</details>

## 参考

- `actionmailbox` 8.1.3：`app/models/action_mailbox/inbound_email/message_id.rb`（`create_and_extract_message_id!`、`create_and_upload_raw_email!`、`generate_missing_message_id`）。
- [一封入站邮件怎么走到 process](/posts/actionmailbox-inbound-email/) · [上传的两半](/posts/activestorage-upload-unfurl/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actionmailbox/app/models/action_mailbox/inbound_email/message_id.rb` | L16 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/app/models/action_mailbox/inbound_email/message_id.rb#L16) |
| `actionmailbox/app/models/action_mailbox/inbound_email/message_id.rb` | L16-L24 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/app/models/action_mailbox/inbound_email/message_id.rb#L16-L24) |
| `actionmailbox/app/models/action_mailbox/inbound_email/message_id.rb` | L28-L33 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/app/models/action_mailbox/inbound_email/message_id.rb#L28-L33) |
| `actionmailbox/app/models/action_mailbox/inbound_email/message_id.rb` | L35-L38 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/app/models/action_mailbox/inbound_email/message_id.rb#L35-L38) |

<!-- source-index:end -->
