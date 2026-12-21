---
title: "Active Storage 编辑页上传为什么会清空附件：参数形状、signed_id 与队列命名"
date: 2026-12-21 08:00:00 -0600
categories: [ruby, notes]
tags: [remote-ruby, rails, active-storage, sidekiq, forms, performance, ruby]
description: >-
  同一张表单，单附件编辑安全、多附件编辑 purge 全部文件：multiple: true 生成
  name[]、Action View 补空 hidden 字段、has_many_attached 赋值即替换。读者能拿到
  params 真实形状、signed_id 重提交写法与变体首请求生成的取舍。
---

> 素材：Remote Ruby #351 — Stripe / File Upload / Sidekiq，[remoteruby.com/2260490/episodes/19130850](https://www.remoteruby.com/2260490/episodes/19130850)。
> 原文摘录：[Remote Ruby 技术摘录](/posts/remote-ruby-technical-notes/) · 源码对照：`rails/rails` v8.1.3（仅当引用 Rails 源码）。
> 说明：本文是单期精读；节目里的数字均为口播、未复现，正文标「口播」。

「编辑页上传」是所有人都写过的表单，也是所有人都会写错的那一类：**新建时正常，编辑一遍附件就没了**。这期把它拆成三个可验证的机制——HTML 的文件字段提交行为、Rails 生成的参数名与隐藏字段、Active Storage 的赋值语义——再加两个性能问题（N+1、变体首请求生成）和一条队列命名经验。

## TL;DR

- 单附件编辑天然安全，因为 **没有选择文件的 file input 根本不会被提交**（@00:20:54）——字段不在请求里，等于「不动」。
- 多附件会清空，是两件事叠加：`multiple: true` 让字段名变成 `name[]`（@00:21:46），Action View 又**只为多选 file 字段**补一个空的 hidden reset 字段（@00:22:04）；用户没选文件时提交的是空集合，而 `has_many_attached` 的赋值语义是**替换整个集合**（@00:22:49）。
- 源码链条（v8.1.3）：`railties/lib/rails/application/configuration.rb:256` 打开 `multiple_file_field_include_hidden`；`actionview/lib/action_view/helpers/tags/file_field.rb:16` 把隐藏字段放在文件字段**之前**；`activestorage/lib/active_storage/attached/model.rb:221` 用 `compact_blank` 消掉 `""`，`:225` 在结果为空时走 `DeleteMany`（即 purge）。
- 正解是把已有附件用 **signed ID 重新提交**（@00:23:30）：同名字段里字符串按 GlobalID 解析回已有附件，上传对象当新文件（@00:23:43、@00:23:59）。本地用 actionpack 8.1.3 复现，`params["post"]["images"]` 就是 `[String, ActionDispatch::Http::UploadedFile]` 的混合数组。
- `_destroy` **不适用于附件**：那是 `accepts_nested_attributes_for` 的约定（@00:26:49、@00:27:24）；单附件的删除按钮必须把空 hidden 字段放在 file 字段**之前**（@00:26:14）。
- 两个性能数字（口播）：渲染 50 条记录 = 50 次附件查询，用 `with_attached_*` 预加载（@00:37:49）；变体**第一次请求才生成**（@00:39:20），要上传时预生成并放到独立队列（@00:41:04）。队列命名可按紧急度（Sidekiq wiki）或按延迟（Gusto，30 秒 / 5 分钟，@00:43:50）。

<details markdown="1">
<summary>English</summary>

"Upload on the edit page" is a form everyone has written and almost everyone has got wrong: it works on create, and one edit wipes the attachments. The episode breaks it into three verifiable mechanisms — how a file input actually submits, what parameter names and hidden fields Rails generates, and what assignment means in Active Storage — plus two performance problems (N+1, first-request variant generation) and one lesson on queue naming.

- Single-attachment edits are safe by construction: **a file input with no selection is not submitted at all** (@00:20:54), so the field simply is not in the request.
- Multiple attachments get wiped by two things stacking: `multiple: true` turns the name into `name[]` (@00:21:46), and Action View adds an empty reset hidden field **only for multiple-select file fields** (@00:22:04). Submit with nothing chosen and you send an empty collection, while `has_many_attached` assignment **replaces the whole set** (@00:22:49).
- The source chain (v8.1.3): `railties/lib/rails/application/configuration.rb:256` enables `multiple_file_field_include_hidden`; `actionview/lib/action_view/helpers/tags/file_field.rb:16` renders the hidden field **before** the file input; `activestorage/lib/active_storage/attached/model.rb:221` drops `""` via `compact_blank`, and `:225` routes an empty result to `DeleteMany` (a purge).
- The fix is **re-submitting existing attachments by signed ID** (@00:23:30): within the same parameter name, strings resolve back to existing blobs while uploads become new files (@00:23:43, @00:23:59). Reproduced locally with actionpack 8.1.3: `params["post"]["images"]` is a mixed `[String, ActionDispatch::Http::UploadedFile]` array.
- `_destroy` **does not apply to attachments**; it belongs to `accepts_nested_attributes_for` (@00:26:49, @00:27:24). The single-attachment delete button must put an empty hidden field **before** the file input (@00:26:14), or the new upload is overwritten.
- Two performance numbers (spoken): rendering 50 records means 50 attachment queries, fixed by `with_attached_*` (@00:37:49); variants are **generated on first request** (@00:39:20), so pre-generate on upload in a separate queue (@00:41:04). Name queues by urgency (Sidekiq wiki) or by latency (Gusto: within 30 seconds, within 5 minutes; @00:43:50).

</details>

## 一、单附件为什么天生安全

> "A file input with no selection is not submitted at all" —— @00:20:54

这是 HTML 的基础行为，不是 Rails 的魔法：`<input type="file">` 在用户没选文件时，浏览器**不会为该字段发送任何 part**。于是服务端收到的 params 里根本没有这个键，`has_one_attached` 的 setter 也就不会被调用——附件保持原样。

```erb
<%# 只有一个附件：编辑时什么都不选 = 什么都不改 %>
<%= form_with model: @post do |form| %>
  <%= form.file_field :cover %>
<% end %>
```

反过来，只要表单里出现了这个键，语义就变成「设置」。这条差异是所有坑的源头：**HTML 表单没有「我不动这个字段」的表达方式，只有「不发这个字段」**——一旦为清空而发空值，就得确保它不被误读成「设置成空」。

<details markdown="1">
<summary>English</summary>

> "A file input with no selection is not submitted at all" — @00:20:54

That is plain HTML behaviour, not Rails magic: `<input type="file">` sends **no part at all** when the user picks nothing. The server-side params have no such key, so the `has_one_attached` setter never runs and the attachment stays as it was.

```erb
<%# 只有一个附件：编辑时什么都不选 = 什么都不改 %>
<%= form_with model: @post do |form| %>
  <%= form.file_field :cover %>
<% end %>
```

The moment the key appears in the form, the meaning becomes "set". That difference is the root of every trap here: **HTML forms cannot say "leave this field alone", only "do not send this field"** — send an empty value to clear something and you must be sure it is not read as "set to empty".

</details>

## 二、多附件为什么会被清空

两件事叠在一起：

1. `multiple: true` 让 form builder 把字段名生成成 `name[]`（@00:21:46）——标记成数组；
2. Rails 会为**多选文件字段**额外输出一个 hidden 的 reset 字段（@00:22:04）：

> "but only for multiple select file fields. And then that resets it" —— @00:22:04

于是「用户没选文件」也会提交一个空集合，而 Rails 6/6.1 之后 `has_many_attached` 的赋值语义是**替换整个集合**（@00:22:49）——所有图被 purge。

源码链条在 v8.1.3 里能一路跟到底：

| 步骤 | 位置 | 做什么 |
| --- | --- | --- |
| `load_defaults 7.0` 起 | `railties/lib/rails/application/configuration.rb:256` | `active_storage.multiple_file_field_include_hidden = true` |
| 插件初始化 | `activestorage/lib/active_storage/engine.rb:208` | 把它赋给 Action View 的 `FormHelper.multiple_file_field_include_hidden` |
| 渲染 file 字段 | `actionview/lib/action_view/helpers/tags/file_field.rb:16` | `multiple` 且有 `include_hidden` 时，隐藏字段**放在文件字段之前** |
| 赋值 | `activestorage/lib/active_storage/attached/model.rb:221` | `attachables = Array(attachables).compact_blank`，于是 `[""]` 变成 `[]` |
| 空集合 | 同上 `:225` | `attachables.none?` → `Changes::DeleteMany`，落库时删除全部附件 |

注意 `compact_blank` 这一步：提交的其实是 `[""]`，不是 `[]`。真正把「空字符串」变成「删除所有」的是这一行。我用本地 actionpack 8.1.3 复现参数形状（`Rack::MockRequest` 造 multipart body，走一遍 `ActionDispatch::Request#params`）：

```ruby
params["post"]["images"]                # 只有隐藏 reset 字段 => [""]
params["post"]["images"].map(&:class)   # reset + 一次上传
# => [String, ActionDispatch::Http::UploadedFile]
```

一个安全的写法是显式关掉这个隐藏字段（`include_hidden: false`，见下节代码），代价是「清空全部」不再能通过空提交表达。`include_hidden` 的默认值本身是 `false`（`actionview/lib/action_view/helpers/form_helper.rb:483`），是 `load_defaults 7.0` 之后由 Active Storage 把它打开的。**老项目升级后突然开始丢附件**，通常就是这一步默认值变了。

<details markdown="1">
<summary>English</summary>

Two things stack up:

1. `multiple: true` makes the form builder emit `name[]` (@00:21:46) — an array marker;
2. Rails adds a hidden reset field **for multiple-select file fields** (@00:22:04):

> "but only for multiple select file fields. And then that resets it" — @00:22:04

So "no file chosen" still submits an empty collection, and since Rails 6/6.1 `has_many_attached` assignment **replaces the whole set** (@00:22:49) — every image is purged.

The chain is traceable in v8.1.3:

| Step | Location | What it does |
| --- | --- | --- |
| Since `load_defaults 7.0` | `railties/lib/rails/application/configuration.rb:256` | sets `active_storage.multiple_file_field_include_hidden = true` |
| Engine initialisation | `activestorage/lib/active_storage/engine.rb:208` | assigns it to Action View's `FormHelper.multiple_file_field_include_hidden` |
| Rendering the field | `actionview/lib/action_view/helpers/tags/file_field.rb:16` | with `multiple` and `include_hidden`, the hidden field comes **before** the file input |
| Assignment | `activestorage/lib/active_storage/attached/model.rb:221` | `attachables = Array(attachables).compact_blank`, so `[""]` becomes `[]` |
| Empty set | same file `:225` | `attachables.none?` → `Changes::DeleteMany`, deleting every attachment on save |

Note the `compact_blank` step: what gets submitted is `[""]`, not `[]`. That one line turns "empty string" into "delete everything". I reproduced the parameter shape locally with actionpack 8.1.3 (building a multipart body via `Rack::MockRequest`, then `ActionDispatch::Request#params`):

```ruby
params["post"]["images"]                # 只有隐藏 reset 字段 => [""]
params["post"]["images"].map(&:class)   # reset + 一次上传
# => [String, ActionDispatch::Http::UploadedFile]
```

One safe option is to switch the hidden field off explicitly (`include_hidden: false`, see the next section), at the cost of losing "clear everything" via an empty submit. `include_hidden` defaults to `false` on its own (`actionview/lib/action_view/helpers/form_helper.rb:483`); Active Storage flips it on after `load_defaults 7.0`. **An older app that suddenly starts losing attachments after an upgrade** is usually hitting exactly this default change.

</details>

## 三、正解：把已有附件用 signed ID 重新提交

> "The workaround posts hidden inputs holding each file's signed global ID" —— @00:23:30

机制是「同一个参数名里混放两种值」：Rack 解析 multipart 时区分**上传文件对象**和**普通字符串**（@00:23:43）；字符串随后按 GlobalID 解析回已有附件，上传对象当作新文件（@00:23:59）。所以只要把「保留哪些」显式列出来，就不再依赖「空提交」这个危险的表达方式。

下面的写法是**示意**（结构与官方指南一致，不是节目里的完整代码）：

```erb
<%= form_with model: @post do |form| %>
  <%# 1. 已有附件：同名字段传 signed_id 字符串 %>
  <% @post.images.each do |image| %>
    <%= form.hidden_field :images, multiple: true, value: image.signed_id %>
  <% end %>
  <%# 2. 新文件：同一个 name[] 字段 %>
  <%= form.file_field :images, multiple: true, include_hidden: false %>
<% end %>
```

三点值得记：`value: image.signed_id` 生成 **signed ID 字符串**，`multiple: true` 让它也带 `[]`、与 `file_field` 同名——「混放」的前提；`include_hidden: false` 关掉 reset 字段，否则 `["", signed_id…]` 里多一个空串（会被 `compact_blank` 消掉，但排在第一位容易误判顺序）；想「只删某一张」时用 JS 把对应的 hidden 字段移除即可。

删除语义必须说清，因为它和 nested attributes 完全不同：

> "The `_destroy` convention belongs to accepts_nested_attributes_for and does not apply directly to Active Storage attachments" —— @00:26:49

`has_many_attached` 不是 nested attributes，所以没有 per-record 的 `_destroy`（@00:27:24）。要删只能：**不提交那张图的 signed ID**（集合替换时自然被删），或者显式 `attachment.purge`。

单附件的删除按钮还有个反直觉点：**必须在 file 字段之前插一个空 hidden 字段**（@00:26:14），否则新上传会被忽略。源码能解释：`has_one_attached` 的 setter 把 `nil` 或 `""` 当作删除（`activestorage/lib/active_storage/attached/model.rb:120`），而 Rack 对同名标量键**只保留最后一个值**。我本地造了两种 part 顺序验证：

```ruby
# 空 hidden 在前、file 在后 → 有上传时 file 胜出
{"post"=>{"cover"=>#<UploadedFile filename="a.png">}}
# file 在前、空 hidden 在后 → 空串胜出，附件被删
{"post"=>{"cover"=>""}}
```

所以顺序是语义：`hidden_field :cover, value: ""` 必须在 `file_field :cover` 之前。写成「删除按钮」时也要遵守同一条。

<details markdown="1">
<summary>English</summary>

> "The workaround posts hidden inputs holding each file's signed global ID" — @00:23:30

The mechanism is "two kinds of value under one parameter name": Rack distinguishes **uploaded file objects** from **plain strings** when parsing multipart (@00:23:43), then strings resolve back to existing blobs while uploads become new files (@00:23:59). Listing "what to keep" explicitly removes the need for the dangerous "submit nothing" idiom.

The template below is **illustrative** (same structure as the official guide, not the episode's full code):

```erb
<%= form_with model: @post do |form| %>
  <%# 1. 已有附件：同名字段传 signed_id 字符串 %>
  <% @post.images.each do |image| %>
    <%= form.hidden_field :images, multiple: true, value: image.signed_id %>
  <% end %>
  <%# 2. 新文件：同一个 name[] 字段 %>
  <%= form.file_field :images, multiple: true, include_hidden: false %>
<% end %>
```

Three things to remember: `value: image.signed_id` emits a **signed ID string**, and `multiple: true` gives it `[]`, so it shares the name with `file_field` — that is what makes the mixing work; `include_hidden: false` removes the reset field, otherwise an extra empty string leads `["", signed_id…]` (dropped by `compact_blank`, but confusing for ordering); to delete one image, remove its hidden field with JS.

Deletion semantics need stating, because they differ from nested attributes:

> "The `_destroy` convention belongs to accepts_nested_attributes_for and does not apply directly to Active Storage attachments" — @00:26:49

`has_many_attached` is not nested attributes, so there is no per-record `_destroy` (@00:27:24). To delete you either omit that blob's signed ID (the set replacement removes it) or call `attachment.purge` explicitly.

The single-attachment delete button is counter-intuitive: **put an empty hidden field before the file field** (@00:26:14), or the new upload gets ignored. The source explains it: the `has_one_attached` setter treats `nil` or `""` as a delete (`activestorage/lib/active_storage/attached/model.rb:120`), and Rack keeps only the **last** value for a duplicated scalar key. I built both orders locally:

```ruby
# 空 hidden 在前、file 在后 → 有上传时 file 胜出
{"post"=>{"cover"=>#<UploadedFile filename="a.png">}}
# file 在前、空 hidden 在后 → 空串胜出，附件被删
{"post"=>{"cover"=>""}}
```

Order is semantics: `hidden_field :cover, value: ""` must precede `file_field :cover`, including when it is a "delete" button.

</details>

## 四、N+1 与变体：两个都会在列表页爆

> "Rendering 50 reviews causes 50 attachment queries; a `with_attached_images` scope preloads them" —— @00:37:49

机制很直白：`has_many_attached :images` 是 `has_many :images_attachments` + `has_many :images_blobs` 两层，渲染 `post.images` 时每行记录都会查一次附件表、再查一次 blob 表——列表页渲染 50 条就是 50 次查询（口播）。`with_attached_*` 就是官方给的预加载 scope：

```ruby
Post.with_attached_images.order(created_at: :desc).limit(50)
# 生成的 scope：includes(images_attachments: :blob)（track_variants 时还有 variant_records）
```

源码在 `activestorage/lib/active_storage/attached/model.rb:235`；开启 `track_variants` 时 `includes` 会连 `variant_records`、`preview_image_attachment` 一起带上，因为视图里一定会用变体 URL。

变体是第二个坑，而且更阴：

> "Each 150px variant URL forces libvips to generate the variant on first request and persist it" —— @00:39:20

也就是说「上线后页面卡、图是破的」是预期现象：第一张列表页请求在同步生成缩略图。v8.1.3 的默认处理器是 libvips（`railties/lib/rails/application/configuration.rb:255`）。解法是**上传时预生成**，并且放到独立队列：

> "have a separate queue just for that so that it's not like the main jobs" —— @00:41:04

```ruby
class GenerateVariantsJob < ApplicationJob
  queue_as :variants
  def perform(blob) = blob.variant(resize_to_limit: [150, 150]).processed
end
# 上传后入队（create_and_upload! 的 blob 是持久化记录）
blob = ActiveStorage::Blob.create_and_upload!(io: file, filename: file.original_filename)
GenerateVariantsJob.perform_later(blob)
```

`processed` 是关键：`variant(...)` 只返回一个惰性对象，真正的生成发生在第一次被访问时；`processed`（`activestorage/app/models/active_storage/variant.rb:67`）会立刻跑一次处理器并落库变体记录。放在 `:variants` 队列的理由是**它和主业务共享不了 SLA**：一条图片任务跑 800 ms，不该挤掉通知或扣款。

<details markdown="1">
<summary>English</summary>

> "Rendering 50 reviews causes 50 attachment queries; a `with_attached_images` scope preloads them" — @00:37:49

The mechanism is plain: `has_many_attached :images` is `has_many :images_attachments` plus `has_many :images_blobs`, so rendering `post.images` for each row hits the attachment table and then the blob table — 50 rows on a list page means 50 queries (spoken). `with_attached_*` is the official preload scope:

```ruby
Post.with_attached_images.order(created_at: :desc).limit(50)
# 生成的 scope：includes(images_attachments: :blob)（track_variants 时还有 variant_records）
```

Source: `activestorage/lib/active_storage/attached/model.rb:235`. With `track_variants` on, the `includes` also pulls `variant_records` and `preview_image_attachment`, because the view will certainly use variant URLs.

Variants are the second trap and sneakier:

> "Each 150px variant URL forces libvips to generate the variant on first request and persist it" — @00:39:20

So "the page is slow and images are broken after deploy" is expected: the first list-page request generates thumbnails synchronously. v8.1.3 defaults to libvips (`railties/lib/rails/application/configuration.rb:255`). The fix is **pre-generating on upload**, in a separate queue:

> "have a separate queue just for that so that it's not like the main jobs" — @00:41:04

```ruby
class GenerateVariantsJob < ApplicationJob
  queue_as :variants
  def perform(blob) = blob.variant(resize_to_limit: [150, 150]).processed
end
# 上传后入队（create_and_upload! 的 blob 是持久化记录）
blob = ActiveStorage::Blob.create_and_upload!(io: file, filename: file.original_filename)
GenerateVariantsJob.perform_later(blob)
```

`processed` is the point: `variant(...)` returns a lazy object and generation happens on first access; `processed` (`activestorage/app/models/active_storage/variant.rb:67`) runs the processor immediately and persists the variant record. A `:variants` queue exists because **image jobs cannot share an SLA with business jobs**: an 800 ms image task should not crowd out notifications or payments.

</details>

## 五、队列命名：按紧急度还是按延迟

Sidekiq 的 Scaling wiki 给了一条朴素建议——**队列越少越好**，两三个就够；并且

> "Name your queues based on priority or urgency." — Sidekiq Scaling wiki

但它同时点了另一条路，也就是这期嘉宾提到的 Gusto 的做法：

> "Gusto's approach was like latency based queue names. So within 30 seconds, within five minutes and so on" —— @00:43:50

wiki 里的表述是 `within_30_seconds`、`within_5_minutes` 这类名字，理由是「这样一眼就能看出哪个队列优先、延迟到多少就不可接受」。两种流派的差别不在命名风格，而在**能不能直接算出容量预算**：

| 流派 | 例子 | 好处 | 代价 |
| --- | --- | --- | --- |
| 按紧急度 | `critical` / `default` / `low` | 语义通用，新人易理解 | 「critical 到底多 critical」说不清，SLA 无法量化 |
| 按延迟 | `within_30_seconds` / `within_5_minutes` | 每个队列自带 SLA，告警阈值可直接推导 | 业务变化时要重命名/迁移队列 |

从运维角度，按延迟命名还多一个收益：**自动扩缩容的指标可以直接选队列延迟**。wiki 明确说 Sidekiq 负载多是 I/O-bound，CPU 利用率低也可能积压，用队列延迟扩缩容比 CPU 更贴近真实需求；延迟型队列名等于把「可接受延迟」提前写进了名字里。

<details markdown="1">
<summary>English</summary>

Sidekiq's Scaling wiki offers a plain rule — **the fewer queues the better**, two or three are plenty — and then:

> "Name your queues based on priority or urgency." — Sidekiq Scaling wiki

But it also points at the other school, which is the one this episode's guest raised:

> "Gusto's approach was like latency based queue names. So within 30 seconds, within five minutes and so on" — @00:43:50

The wiki's examples are names like `within_30_seconds` and `within_5_minutes`, and the reason given is that you can immediately see which queue is priority and when latency becomes unacceptable. The difference is not naming taste but **whether you can compute a capacity budget**:

| School | Example | Upside | Cost |
| --- | --- | --- | --- |
| By urgency | `critical` / `default` / `low` | generic, easy for newcomers | "how critical is critical" is unanswerable; no quantifiable SLA |
| By latency | `within_30_seconds` / `within_5_minutes` | each queue carries its own SLA; alert thresholds follow | renaming/migrating queues when requirements shift |

Operationally, latency names pay off twice: **queue latency is the right autoscaling metric**. The wiki notes Sidekiq load is mostly I/O-bound, so CPU can look idle while queues back up, which makes queue latency closer to real demand than CPU; latency-shaped names bake the acceptable delay into the label.

</details>

## 要做什么

| 场景 | 动作 |
| --- | --- |
| 编辑页有多附件表单 | 为每个已有附件输出 `hidden_field :images, multiple: true, value: image.signed_id`，并给 `file_field` 加 `include_hidden: false` |
| 单附件要「删除」按钮 | 空 hidden 字段放在 file 字段**之前**（`:120` 把 `""` 当删除） |
| 列表页展示附件 | 关系链上加 `with_attached_images`（`:235`），并检查 `track_variants` 是否打开 |
| 首次上线图裂/卡顿 | 上传后入队 `GenerateVariantsJob`，用 `variant(...).processed` 预先落库 |
| 怀疑附件被误删 | 先看 `params` 里字段是 `[""]` 还是缺失；`[""]` 就是 DeleteMany 路径 |

<details markdown="1">
<summary>English</summary>

| Case | Action |
| --- | --- |
| An edit form with multiple attachments | Emit `hidden_field :images, multiple: true, value: image.signed_id` per existing blob, and pass `include_hidden: false` to `file_field` |
| A single-attachment "delete" button | Put the empty hidden field **before** the file input (`:120` treats `""` as delete) |
| Listing records with attachments | Add `with_attached_images` (`:235`) and check whether `track_variants` is on |
| Broken or slow images on first deploy | Enqueue `GenerateVariantsJob` after upload, using `variant(...).processed` |
| Suspecting lost attachments | Check whether the param is `[""]` or absent; `[""]` is the DeleteMany path |

</details>

## 参考

- [Remote Ruby #351 — Stripe / File Upload / Sidekiq](https://www.remoteruby.com/2260490/episodes/19130850)（口播时间戳以此为准）
- [Active Storage Overview](https://guides.rubyonrails.org/active_storage_overview.html)：`has_many_attached` 的替换语义与 signed ID 隐藏字段写法（§3.4）
- [ActiveStorage::Blob](https://api.rubyonrails.org/classes/ActiveStorage/Blob.html)：`signed_id`、`purge`、`purge_later`
- [Sidekiq wiki: Scaling](https://github.com/sidekiq/sidekiq/wiki/Scaling)：队列越少越好、按紧急度或延迟命名、用队列延迟扩缩容
- [Sidekiq wiki: Error Handling](https://github.com/sidekiq/sidekiq/wiki/Error-Handling)：重试与错误处理
- 站内：[Remote Ruby 技术摘录](/posts/remote-ruby-technical-notes/)（多期对照，含本期 §六）

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（Rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `railties/lib/rails/application/configuration.rb` | L255 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application/configuration.rb#L255) |
| `railties/lib/rails/application/configuration.rb` | L256 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application/configuration.rb#L256) |
| `actionview/lib/action_view/helpers/tags/file_field.rb` | L16 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/helpers/tags/file_field.rb#L16) |
| `activestorage/lib/active_storage/attached/model.rb` | L120 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/lib/active_storage/attached/model.rb#L120) |
| `activestorage/lib/active_storage/attached/model.rb` | L221 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/lib/active_storage/attached/model.rb#L221) |
| `activestorage/lib/active_storage/attached/model.rb` | L235 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/lib/active_storage/attached/model.rb#L235) |
| `activestorage/lib/active_storage/engine.rb` | L208 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/lib/active_storage/engine.rb#L208) |
| `actionview/lib/action_view/helpers/form_helper.rb` | L483 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/helpers/form_helper.rb#L483) |
| `activestorage/app/models/active_storage/variant.rb` | L67 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/app/models/active_storage/variant.rb#L67) |

<!-- source-index:end -->
