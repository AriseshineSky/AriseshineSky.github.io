---
title: "Action Text：富文本是 HTML 字符串，附件靠 sgid 找回来"
date: 2026-12-14 11:40:00 -0600
categories: [rails, internals]
tags: [rails, actiontext, rich-text, trix, attachable, sgid, active-storage]
description: >-
  has_rich_text 生成一个 has_one 关联，body 列存的是 HTML 字符串，附件的引用是 <action-text-attachment sgid="...">。
  Content 负责解析、渲染与收集 attachables，sgid 用签名把 blob 或记录找回来——所以富文本的"嵌入"不是外键。
---

> 素材：`actiontext` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 相关：[Active Storage 的三张表](/posts/activestorage-blob-attachment-variant/)（附件存哪）、[MessageVerifier](/posts/activesupport-message-verifier/)（sgid 的签名）、[模板编译](/posts/actionview-template-compilation/)（渲染那一步）。

Action Text 只有三个概念：**RichText 记录**（一条正文）、**Content**（正文的解析与渲染）、**Attachable**（能被嵌进正文的东西）。
最容易误解的是第三点：嵌入不是外键数组，而是 HTML 里的一个标签加一个签名 ID。

## TL;DR

- `has_rich_text :body`（`attribute.rb:53`）生成 `has_one :rich_text`，指向 `ActionText::RichText`，`belongs_to :record`（多态）。
- 正文存在 `action_text_rich_texts.body`，是**HTML 字符串**，不是结构化数据。
- 附件在 HTML 里是 `<action-text-attachment sgid="...">`，`sgid`（signed global id）由签名保护，服务器据此找回 blob 或记录。
- `ActionText::Content` 包住这段 HTML，提供 `to_s`、`attachables`、`to_plain_text`。
- `RichText` 还有 `has_many_attached :embeds`（`:55`），用于"正文里的图片也走 Active Storage 的 blob 表"。
- 加密版本是 `ActionText::EncryptedRichText`，同一套接口，只是列被加密。

<details markdown="1">
<summary>English</summary>

Action Text has three ideas: a `RichText` record (one body), `Content` (parse and render it), and `Attachable` (things that can be embedded). The common misconception is embeddings being a column of foreign keys: they are a tag in the HTML plus a signed id. `has_rich_text` creates a polymorphic `has_one`; the body is an HTML string; attachments appear as `<action-text-attachment sgid="...">` and are resolved server-side by the signed global id. `Content` exposes `to_s`, `attachables` and `to_plain_text`, and `EncryptedRichText` is the same interface over encrypted columns.

</details>

## 一、关联是 has_one，正文是字符串

```ruby
# actiontext/lib/action_text/attribute.rb:53
def has_rich_text(name, encrypted: false, strict_loading: strict_loading_by_default, store_if_blank: true)
```

源码：`actiontext/lib/action_text/attribute.rb:53`。

```ruby
# actiontext/app/models/action_text/rich_text.rb:46-55
belongs_to :record, polymorphic: true, touch: true
...
has_many_attached :embeds
```

源码：`actiontext/app/models/action_text/rich_text.rb:46-55`。

两个设计后果：

1. **每个 model 只有一份富文本正文**（`has_one`），多段正文要声明多个 `has_rich_text :x`；
2. `touch: true`：改富文本会更新宿主记录的 `updated_at`——这既是"正文变了"的信号，也是缓存失效的来源。

`embeds` 是另一条线：正文里插入的图片/附件，其 blob 通过附件关联挂到 `RichText` 上，而不是挂到宿主 model。

<details markdown="1">
<summary>English</summary>

`has_rich_text` gives a polymorphic `has_one` with `touch: true`, so editing the body bumps the host's `updated_at` (a cache-invalidation signal). `embeds` is a separate attachment association on the `RichText` itself, so inline media belongs to the rich text rather than the host model.

</details>

## 二、Content：HTML 的包装

```ruby
# actiontext/lib/action_text/content.rb:24
class Content
```

源码：`actiontext/lib/action_text/content.rb:24`。

`Content` 是"这段 HTML 的对象形式"，主要三个方法：

| 方法 | 作用 |
| --- | --- |
| `to_s`（`:158`） | 原样 HTML（渲染时用） |
| `attachables`（`:87`） | 从 HTML 里抽出所有 `<action-text-attachment>`，解析出 Attachable 对象 |
| `to_plain_text` | 转纯文本（通知、摘要、搜索索引） |

关键点：**`attachables` 是解析出来的，不是查关联**。所以如果 HTML 里的 `sgid` 失效（签名不匹配、记录被删），
`attachables` 会拿不到东西——正文看起来还在，附件却空了。

<details markdown="1">
<summary>English</summary>

`Content` wraps the HTML: `to_s` for rendering, `attachables` parsing every `<action-text-attachment>` out of the markup, `to_plain_text` for notifications/search. Crucially, `attachables` is parsed, not queried — an invalid `sgid` (bad signature, deleted record) yields nothing while the markup survives.

</details>

## 三、sgid：签名 ID 的回程

正文里的一段典型 HTML：

```html
<action-text-attachment sgid="BAh7CEkiCGdpZAY6BkVUSSIsZ2lkOi8vYXBwL0FjdGl2ZVN0b3JhZ2U6OkJsb2IvMQY7AFRJIgxwdXJwb3NlBjsAVEkiD2F0dGFjaGFibGUGOwBE" content-type="image/png" url="..."></action-text-attachment>
```

`sgid` 是 **signed global id**：GlobalID 定位到具体记录（如 `ActiveStorage::Blob/1`），再套一层签名。
所以：

- 正文不存 blob id 明文，**改一个字符就解析失败**；
- 但 `sgid` 只保证"这条记录是我签的"，**不保证当前用户有权限访问**——权限仍要在渲染或下载时校验；
- blob 被 `purge` 后，`sgid` 依然能解析出 GID，但记录不存在，附件渲染为空。

<details markdown="1">
<summary>English</summary>

An `sgid` is a signed GlobalID: it locates a record (`ActiveStorage::Blob/1`) and adds a signature, so tampering fails to parse. It authenticates the record, not the viewer — authorisation still belongs to rendering/download. After a blob is purged the GID still parses but resolves to nothing, so the attachment renders empty.

</details>

## 四、验证

```ruby
# rich_text_probe.rb —— bin/rails runner
post = Post.first
post.update!(body: "<div>hello <strong>world</strong></div>")

puts post.body.class                       # ActionText::RichText
puts post.body.to_s
puts post.body.to_plain_text               # "hello world"
puts post.body.attachables.size            # 0（没有附件）

blob = ActiveStorage::Blob.create_and_upload!(io: StringIO.new("x"), filename: "x.png", content_type: "image/png")
post.update!(body: %(<div>pic <action-text-attachment sgid="#{blob.attachable_sgid}"></action-text-attachment></div>))
puts post.body.attachables.map { |a| a.class }   # [ActiveStorage::Blob]
puts post.reload.updated_at > post.created_at    # true（touch: true）
```

三行结论：**正文是 RichText 对象**、**attachables 来自 HTML 解析**、**改正文会 touch 宿主**。

<details markdown="1">
<summary>English</summary>

The probe shows the body is a `RichText`, that plain text conversion works, that `attachables` comes from parsing the markup (empty before, a blob after inserting an `sgid`), and that editing the body touches the host record.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 正文里的图片显示不出来 | `sgid` 失效或 blob 被清 | 检查签名密钥轮换与 blob 是否被 purge |
| 富文本更新不触发缓存失效 | 缓存 key 没带 `updated_at` | 用 `post.body.to_s` 或依赖 `touch: true` |
| 搜索结果里出现 HTML | 直接用了 `body` | 用 `to_plain_text` 建索引 |
| 多段正文不够用 | `has_one` 只能一个 | 声明多个 `has_rich_text :x` |
| 需要加密正文 | 用了默认 RichText | 用 `has_rich_text :body, encrypted: true` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Inline images break | Invalid `sgid` or purged blob | Check key rotation and purge policy |
| Rich text edits don't bust caches | Cache key omits `updated_at` | Include `body.to_s`, or rely on `touch: true` |
| HTML shows up in search | Indexed `body` directly | Index `to_plain_text` |
| One body isn't enough | `has_one` | Declare several `has_rich_text :x` |
| Need encryption | Default RichText | `has_rich_text :body, encrypted: true` |

</details>

## 参考

- `actiontext` 8.1.3：`lib/action_text/attribute.rb`（`has_rich_text`）、`lib/action_text/content.rb`（`attachables`、`to_s`）、`app/models/action_text/rich_text.rb`（`belongs_to :record`、`has_many_attached :embeds`）、`lib/action_text/attachable.rb`。
- [Active Storage 的三张表](/posts/activestorage-blob-attachment-variant/) · [MessageVerifier](/posts/activesupport-message-verifier/)
- [Rails 源码地图](/learning/rails-source-map/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `attribute.rb` | L53 | [查看](https://github.com/rails/rails/blob/v8.1.3/attribute.rb#L53) |
| `actiontext/lib/action_text/attribute.rb` | L53 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/lib/action_text/attribute.rb#L53) |
| `actiontext/app/models/action_text/rich_text.rb` | L46-L55 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/app/models/action_text/rich_text.rb#L46-L55) |
| `actiontext/lib/action_text/content.rb` | L24 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/lib/action_text/content.rb#L24) |

<!-- source-index:end -->
