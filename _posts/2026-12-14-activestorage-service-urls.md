---
title: "Active Storage 的 URL：service_url 是签名链接，不是路由"
date: 2026-12-14 15:45:00 -0600
categories: [rails, internals]
tags: [rails, activestorage, service, signed-url, disk-service, s3, direct-upload]
description: >-
  blob.url 不产生 /rails/active_storage/... 路由，它请求 service 生成一个带过期时间的签名 URL。DiskService 用路由 + 签名，
  S3Service 用 presigned URL。想走应用代理就用 rails_blob_path——这两条路的权限模型完全不同。
---

> 素材：`activestorage` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[三张表与直传](/posts/activestorage-blob-attachment-variant/)（blob 与 attachment）、[MessageVerifier](/posts/activesupport-message-verifier/)（签名原语）。

`blob.url` 到底返回什么？答案取决于 service。这不是"Rails 生成一个链接"那么简单，
而是**把访问权交给存储层**：链接里有签名与过期时间，拿到就能直接读，不经过 Rails 的权限检查。
理解这一点，才能解释"为什么图片链接被转发了还能打开"以及"为什么生产要用代理路由"。

## TL;DR

- `Service#url`（`service.rb:119`）、`url_for_direct_upload`（`:138`）、`headers_for_direct_upload`（`:143`）是三个抽象方法，由具体 service 实现。
- **DiskService**（`disk_service.rb:86`）生成一个指向 `/rails/active_storage/disk/...` 的链接，带签名参数；
- **S3Service**（`s3_service.rb:83`）生成 **presigned URL**，签名由 S3 校验，不经过 Rails；
- 有效期来自 `ActiveStorage.service_urls_expire_in`（默认 **5 分钟**，`active_storage.rb:357`）。
- `service_urls_expire_in` 只影响 `service_url`/`url`，不影响 `rails_blob_path`（后者走应用路由 + 控制器鉴权）。
- 两条路的权限模型不同：**签名 URL = 持有即可访问**；**代理路由 = 每次请求都过应用**。
- 直传 URL 走 `url_for_direct_upload`，同样带签名与过期，且额外带 content-type/length/checksum 约束。

<details markdown="1">
<summary>English</summary>

`blob.url` asks the service for a signed link rather than producing a Rails route. DiskService returns a `/rails/active_storage/disk/...` URL with a signature; S3Service returns a presigned URL that S3 itself validates. Expiry comes from `ActiveStorage.service_urls_expire_in` (five minutes) and only affects `service_url`, not `rails_blob_path`, which goes through the application and its authorisation.

</details>

## 一、三个抽象方法

```ruby
# activestorage/lib/active_storage/service.rb:119 / :138 / :143
def url(key, **options)
def url_for_direct_upload(key, expires_in:, content_type:, content_length:, checksum:, custom_metadata: {})
def headers_for_direct_upload(key, filename:, content_type:, content_length:, checksum:, custom_metadata: {})
```

源码：`activestorage/lib/active_storage/service.rb:119`。

三个方法对应三种场景：

| 方法 | 用途 | 由谁验签 |
| --- | --- | --- |
| `url(key, expires_in:)` | 读文件 | service 自己（Disk）或存储（S3） |
| `url_for_direct_upload(...)` | 浏览器直传 | 同上，且校验 content-type/length/checksum |
| `headers_for_direct_upload(...)` | 直传时必须带的 header | 同上 |

`Service` 基类里这三个都是 `raise NotImplementedError`——所以**自定义 service 至少要实现 `url`**，直传再加另外两个。

<details markdown="1">
<summary>English</summary>

`url` for reading, `url_for_direct_upload` plus `headers_for_direct_upload` for direct uploads; the base class raises for all three, so a custom service must at least implement `url`.

</details>

## 二、Disk 与 S3：两种签名

```ruby
# service/disk_service.rb:86
def url_for_direct_upload(key, expires_in:, content_type:, content_length:, checksum:, custom_metadata: {})
```

源码：`activestorage/lib/active_storage/service/disk_service.rb:86`。

`DiskService` 的 `url` 生成的是**应用内路由**（`/rails/active_storage/disk/:encoded_key/:filename`），
其中 `:encoded_key` 是"签名过的 key + 过期时间"，由 `ActiveStorage::Service::DiskService` 用 `ActiveStorage.verifier` 签出来。
所以它虽然经过 Rails 路由，但**控制器只验签、不查权限**。

```ruby
# service/s3_service.rb:83
def url_for_direct_upload(key, expires_in:, content_type:, content_length:, checksum:, custom_metadata: {})
```

源码：`activestorage/lib/active_storage/service/s3_service.rb:83`。

`S3Service` 的 `url` 走 `Aws::S3::Presigner`，生成的是**存储域名下的链接**（`https://bucket.s3...`），
Rails 完全不参与。这也是"链接能被转发后继续访问"的根源——签名只保证"这条链接是这份凭证签的"，不保证"访问者有权限"。

<details markdown="1">
<summary>English</summary>

DiskService returns an app route whose token is a signed key plus expiry, verified by the controller without any authorisation check. S3Service returns a presigned storage URL that Rails never sees — which is why a forwarded link keeps working.

</details>

## 三、过期与两条路的选择

```ruby
# activestorage/lib/active_storage.rb:357
mattr_accessor :service_urls_expire_in, default: 5.minutes
```

源码：`activestorage/lib/active_storage.rb:357`。

| 方式 | 生成 | 权限 | 适用 |
| --- | --- | --- | --- |
| `blob.url` / `service_url` | service 签名的链接 | **持有即可访问** | 公开头像、CDN 缓存、短期展示 |
| `rails_blob_path(blob)` | 应用路由 | 每次请求过 controller（可加鉴权） | 私有附件、需要审计 |
| `rails_blob_path(blob, disposition: "attachment")` | 同上 | 同上 | 强制下载 |

关键判断：**如果你的附件需要按用户鉴权，就不能用 `service_url`**——它的签名里没有"谁"的信息。
这也是很多项目上线后才发现的漏洞：开发环境用 Disk（看起来像路由），生产换 S3（真签名 URL），权限模型悄悄变了。

<details markdown="1">
<summary>English</summary>

`service_url` is possession-based; `rails_blob_path` goes through the app and can enforce authorisation. Private attachments must not use `service_url`, and the dev-to-prod switch from Disk to S3 changes the permission model silently.

</details>

## 四、验证

```ruby
# service_probe.rb —— bin/rails runner
blob = ActiveStorage::Blob.create_and_upload!(io: StringIO.new("x"), filename: "a.txt", content_type: "text/plain")

puts blob.service.class                     # ActiveStorage::Service::DiskService / S3Service
puts blob.service_url[0, 80]                # 带签名的链接
puts ActiveStorage.service_urls_expire_in

# 对比代理路由
puts Rails.application.routes.url_helpers.rails_blob_path(blob, only_path: true)

# 直传
puts blob.service_url_for_direct_upload[0, 80]
```

第三行输出两种链接的差别：**一个指向存储（或 disk 签名路由），一个指向应用路由**。
真正需要鉴权的场景应该只用后者。

<details markdown="1">
<summary>English</summary>

The probe prints the service class, a signed URL, the expiry setting, the app-proxy path, and a direct-upload URL — showing the two distinct link families.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 私有文件被未授权访问 | 用了 `service_url` | 改 `rails_blob_path` + 鉴权 |
| 图片链接很快失效 | `service_urls_expire_in` 太短 | 调大，或改代理路由 |
| 生产链接打开 403 | S3 凭证/桶策略或签名过期 | 检查 `expires_in` 与 CORS |
| 直传 403 | 缺 `headers_for_direct_upload` 要求的 header | 前端带上 content-type/checksum |
| 自定义 service 不工作 | 没实现 `url` | 至少实现 `url`，直传再补两个 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Private files accessible | `service_url` used | Switch to `rails_blob_path` with auth |
| Links expire too fast | Small `service_urls_expire_in` | Raise it, or use the proxy route |
| 403 in production | Credentials, bucket policy, or expiry | Check expiry and CORS |
| Direct upload 403 | Missing required headers | Send content-type and checksum |
| Custom service fails | `url` not implemented | Implement it, plus the two upload methods |

</details>

## 参考

- `activestorage` 8.1.3：`lib/active_storage/service.rb`（`url`、`url_for_direct_upload`、`headers_for_direct_upload`）、`service/disk_service.rb`、`service/s3_service.rb`、`lib/active_storage.rb`（`service_urls_expire_in`）。
- [三张表与直传](/posts/activestorage-blob-attachment-variant/) · [MessageVerifier](/posts/activesupport-message-verifier/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `service.rb` | L119 | [查看](https://github.com/rails/rails/blob/v8.1.3/service.rb#L119) |
| `disk_service.rb` | L86 | [查看](https://github.com/rails/rails/blob/v8.1.3/disk_service.rb#L86) |
| `s3_service.rb` | L83 | [查看](https://github.com/rails/rails/blob/v8.1.3/s3_service.rb#L83) |
| `active_storage.rb` | L357 | [查看](https://github.com/rails/rails/blob/v8.1.3/active_storage.rb#L357) |
| `activestorage/lib/active_storage/service.rb` | L119 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/lib/active_storage/service.rb#L119) |
| `activestorage/lib/active_storage/service/disk_service.rb` | L86 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/lib/active_storage/service/disk_service.rb#L86) |
| `activestorage/lib/active_storage/service/s3_service.rb` | L83 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/lib/active_storage/service/s3_service.rb#L83) |
| `activestorage/lib/active_storage.rb` | L357 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/lib/active_storage.rb#L357) |

<!-- source-index:end -->
