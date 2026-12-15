---
title: "Active Storage 的三张表与直传：blob 先落库，文件后上去"
date: 2026-12-14 11:20:00 -0600
categories: [rails, internals]
tags: [rails, activestorage, blob, attachment, variant, direct-upload, signed-id]
description: >-
  Active Storage 不是"把文件存数据库"，而是三张表分工：blobs 记元数据、attachments 把 blob 挂到记录上、
  variant_records 记处理过的变体。直传的顺序也因此确定：先 create_before_direct_upload! 建一行 blob，
  拿到签名 URL 让浏览器直接传，最后再用 signed_id 绑定。
---

> 素材：`activestorage` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 相关：[MessageVerifier](/posts/activesupport-message-verifier/)（`signed_id` 就是它）、[模板查找](/posts/actionview-template-lookup/)（`url_for` 生成附件 URL）。

Active Storage 的很多困惑来自一个错位：**文件和记录不是一起写的**。blob 先落库（只有元数据），
文件由 service 上传（本机磁盘、S3、GCS），最后 attachments 表把两者绑起来。理解这个顺序，才能解释"为什么上传失败还留了一条 blob""为什么直传要两趟请求"。

## TL;DR

- 三张表：`active_storage_blobs`（文件元数据 + key）、`active_storage_attachments`（多态：record ↔ blob）、`active_storage_variant_records`（处理过的变体，digest 唯一）。
- `has_one_attached :avatar` 生成的是 `ActiveStorage::Attached::One`，不是关联方法本身；`has_many_attached` 对应对 `Many`。
- 服务端上传：`create_and_upload!` 先建 blob、再 `upload(io)`，最后 `record.attach(blob)`。
- **直传是两趟**：`create_before_direct_upload!` 先建"空 blob"→ `service_url_for_direct_upload` 给签名 URL → 浏览器 PUT → 前端把 `signed_id` 提交给后端 attach。
- `signed_id`（`activestorage/app/models/active_storage/blob.rb:183`）用 `signed_id_verifier` 签主键，所以前端拿到的 ID 不能伪造、也不能越权 attach 别人的 blob。
- 变体：`variant(resize: ...)` 得到 `Variant`，只有 `processed` 时才写 `variant_records`（`digest` 唯一索引防重复处理）。

<details markdown="1">
<summary>English</summary>

Three tables split the job: blobs hold metadata and a storage key, attachments are the polymorphic join between a record and a blob, and variant_records memoise processed variants by digest. `has_one_attached` yields `Attached::One` (not a plain association). Server-side uploads do `create_and_upload!` (blob row, then storage, then attach). Direct uploads take two round trips: `create_before_direct_upload!` creates the blob row, `service_url_for_direct_upload` returns a signed URL for the browser to PUT to, and the client submits the `signed_id` for attaching. `signed_id` signs the primary key, so the client cannot forge or hijack another row's blob.

</details>

## 一、三张表各管什么

| 表 | 模型 | 内容 |
| --- | --- | --- |
| `active_storage_blobs` | `ActiveStorage::Blob` | `key`（storage 里的路径）、`filename`、`byte_size`、`checksum`、`content_type`、`metadata` |
| `active_storage_attachments` | `ActiveStorage::Attachment` | `record_type`/`record_id`（多态）+ `blob_id` + `name`（哪个附件位） |
| `active_storage_variant_records` | `ActiveStorage::VariantRecord` | `blob_id` + `variation_digest`，唯一索引，避免同一变体处理两次 |

附件位的声明在 `attached/model.rb`：

```ruby
# activestorage/lib/active_storage/attached/model.rb:108
def has_one_attached(name, dependent: :purge_later, service: nil, strict_loading: false)
```

源码：`activestorage/lib/active_storage/attached/model.rb:108`。

`record.avatar` 返回 `Attached::One`，它代理 `attach`/`attached?`/`purge`。
`avatar.attach(io)` 与 `avatar = io` 两条路径最终都落到"建 blob + 建 attachment"。

## 二、服务端上传：先落库，再上传

```ruby
# activestorage/app/models/active_storage/blob.rb:106-108
def create_and_upload!(key: nil, io:, filename:, content_type: nil, metadata: nil, service_name: nil, identify: true, record: nil)
```

源码：`activestorage/app/models/active_storage/blob.rb:106-108`。

顺序（`Blob.create_and_upload!` → `new(...).tap(&:upload)`）：

1. `Blob.new(...)` 生成 `key`（`key` 是 storage 里的唯一路径）；
2. `save!` 写一行 blob（此时文件还未上传）；
3. `upload(io)`（`:264`）调 service 的 `upload`；
4. 回到调用方 `record.attach(blob)` 写 attachments。

所以**上传失败会留下一条没有文件的 blob**——这是"先落库"的代价，也是 `purge` 存在的原因。

<details markdown="1">
<summary>English</summary>

Server-side uploads create the blob row first (key generated, metadata saved), then push bytes through the service, then attach. A failed upload therefore leaves a blob row with no object behind it — the price of "row first", and the reason `purge` exists.

</details>

## 三、直传：两趟请求 + 一个签名的 ID

```ruby
# :117-121
def create_before_direct_upload!(key: nil, filename:, byte_size:, checksum:, content_type: nil, metadata: nil, service_name: nil, record: nil)
```

源码：`activestorage/app/models/active_storage/blob.rb:117-130`。

直传的完整流程：

| 步骤 | 谁做 | 用什么 |
| --- | --- | --- |
| 1. 建空 blob | 后端 | `Blob.create_before_direct_upload!` |
| 2. 拿签名 URL | 后端 → 前端 | `blob.service_url_for_direct_upload`（`:242`） |
| 3. PUT 文件 | 浏览器直连 storage | 上一步的 URL（带签名与过期） |
| 4. 提交 `signed_id` | 前端 → 后端 | `blob.signed_id`（`:183`） |
| 5. 绑定 | 后端 | `record.avatar.attach(signed_id)` |

两个安全点：

- **URL 是签过名、带过期时间的**，浏览器拿不到 storage 凭证；
- **`signed_id` 用 `signed_id_verifier`（`:140`）签主键**，所以前端不能拿别人的 blob id 来 attach——但也要注意：**签名只保证"这个 ID 是我签的"，不保证"这个人有权用它"**，权限仍要自己校验。

`create_before_direct_upload!` 还要求 `checksum`：前端算 md5 一并提交，storage 端可以校验完整性。

<details markdown="1">
<summary>English</summary>

Direct upload is five steps: create an empty blob, hand the browser a signed upload URL, let it PUT straight to storage, submit the `signed_id`, then attach. Two security properties: the URL is signed and expiring (no storage credentials in the browser), and `signed_id` signs the primary key so IDs can't be forged — though it authorises *the ID*, not the person, so authorisation is still yours.

</details>

## 四、变体：digest 去重

```ruby
# activestorage/app/models/active_storage/variant.rb
# （Variant#processed? / VariantRecord 的 digest 唯一索引）
```

`variant(resize_to_limit: [100, 100])` 产生一个 `Variant`，它记录 `variation_digest`。
第一次 `processed` 时才真的处理并写 `variant_records`；之后同一个 digest 直接复用。

所以：

- **变体不是"每次请求都重新处理"**，但有首次成本（需要 image processor）；
- 改 `variation_digest` 的输入（尺寸、格式）就会产生新记录，旧记录仍在；
- 清理靠 `purge` 或定期任务，不是自动的。

<details markdown="1">
<summary>English</summary>

A variant carries a `variation_digest`; the first `processed` call does the work and writes a `variant_record`, later calls reuse it. Changing the digest inputs (size, format) creates a new record and leaves the old one, so cleanup is explicit.

</details>

## 五、验证

```ruby
# as_probe.rb —— bin/rails runner（需要先配好 storage）
ActiveRecord::Base.logger = Logger.new($stdout)

blob = ActiveStorage::Blob.create_before_direct_upload!(
  filename: "a.txt", byte_size: 3, checksum: Digest::MD5.base64digest("abc"), content_type: "text/plain"
)
puts blob.persisted?                       # true
puts blob.service_url_for_direct_upload[0, 40]
puts blob.signed_id                        # 可被 attach 的签名 ID

user = User.first
user.avatar.attach(blob.signed_id)
puts user.avatar.attached?
puts user.avatar.blob.byte_size
```

三行关键输出：**空 blob 已经落库**、**签名 URL 可用**、**`signed_id` 能被 attach**。

<details markdown="1">
<summary>English</summary>

The probe confirms the empty blob is already persisted, that a signed upload URL is produced, and that the `signed_id` can be attached — the three properties that make direct upload work.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 有一堆没文件的 blob | 上传失败但行已建 | 定期 `Blob.unattached.where(created_at: ..).find_each(&:purge)` |
| 直传 403 | 签名 URL 过期或 checksum 不符 | 检查 `service_urls_expire_in` 与前端 md5 |
| `attach` 报找不到 blob | 传的是数字 id 而不是 `signed_id` | 用 `signed_id`，并校验归属 |
| 变体每次都处理 | 没开 `processed` 或 digest 变了 | 检查尺寸参数是否稳定 |
| 删除记录后文件还在 | `dependent:` 设成了 `purge_later` 但 job 没跑 | 检查 ActiveJob 后端与队列 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Blobs with no file | Upload failed after the row was created | Periodically purge unattached blobs |
| Direct upload 403 | Signed URL expired or checksum mismatch | Check expiry and the client-side md5 |
| `attach` can't find the blob | Sent a numeric id instead of `signed_id` | Use `signed_id` and verify ownership |
| Variants reprocess every time | Not processed, or unstable digest inputs | Check the variation parameters |
| Files remain after deleting a record | `purge_later` job never ran | Check the job backend and queue |

</details>

## 参考

- `activestorage` 8.1.3：`app/models/active_storage/blob.rb`（`create_and_upload!`、`create_before_direct_upload!`、`upload`、`signed_id`、`service_url_for_direct_upload`）、`app/models/active_storage/{attachment,variant_record}.rb`、`lib/active_storage/attached/model.rb`（`has_one_attached`/`has_many_attached`）。
- [MessageVerifier](/posts/activesupport-message-verifier/)：`signed_id` 的签名机制。
- [Rails 源码地图](/learning/rails-source-map/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activestorage/app/models/active_storage/blob.rb` | L106-L108 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/app/models/active_storage/blob.rb#L106-L108) |
| `activestorage/app/models/active_storage/blob.rb` | L117-L130 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/app/models/active_storage/blob.rb#L117-L130) |
| `activestorage/app/models/active_storage/blob.rb` | L183 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/app/models/active_storage/blob.rb#L183) |
| `activestorage/lib/active_storage/attached/model.rb` | L108 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/lib/active_storage/attached/model.rb#L108) |

<!-- source-index:end -->
