---
title: "Active Storage 的路由与清理：路由在 gem 里，清理靠 scope"
date: 2026-12-14 17:40:00 -0600
categories: [rails, internals]
tags: [rails, activestorage, routes, blob-controller, proxy, redirect, purge, cleanup]
description: >-
  /rails/active_storage/* 这一组路由不在宿主应用的 config/routes.rb 里，而在 gem 自己的 routes 文件里，由
  draw_routes 开关控制。清理侧则只有三件工具：purge、purge_later 与 unattached scope。
---

> 素材：`activestorage` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[Service 与 URL](/posts/activestorage-service-urls/)（签名 URL 两条路）、[三张表与直传](/posts/activestorage-blob-attachment-variant/)（数据形状）。

`rails_blob_path` 指向的控制器、`direct_uploads` 的端点、`/disk/` 的签名下载——这些路由都不在你的 `config/routes.rb` 里。
它们在 gem 里，由 `ActiveStorage.draw_routes` 决定是否加载。这一篇把路由表与清理工具一起说清。

## TL;DR

- 路由定义在 `activestorage/config/routes.rb`，整体包在 `scope ActiveStorage.routes_prefix`（默认 `/rails/active_storage`）里。
- 六组端点：`blobs/redirect`、`blobs/proxy`、`representations/{redirect,proxy}`、`disk/{show,update}`、`direct_uploads`。
- 文件末尾是 `end if ActiveStorage.draw_routes`——不加载路由时，`rails_blob_path` 之类 helper 会直接不存在。
- **redirect 与 proxy 的区别**：redirect 302 到存储的签名 URL；proxy 由 Rails 流式转发（可加鉴权）。
- 清理三件套：`Blob#purge`（立刻删）、`#purge_later`（后台删）、`Blob.unattached`（找孤立 blob）。
- 关联上的 `dependent: :purge_later` 才是默认清理路径，所以"删记录但文件还在"通常是 job 没跑。

<details markdown="1">
<summary>English</summary>

The routes live in the gem, scoped under `ActiveStorage.routes_prefix` and guarded by `ActiveStorage.draw_routes`. Six endpoint groups cover blobs (redirect/proxy), representations, disk service and direct uploads. Redirect issues a 302 to a signed URL, while proxy streams through Rails so authorisation can apply. Cleanup is `purge`, `purge_later` and the `unattached` scope, with `dependent: :purge_later` as the default path.

</details>

## 一、路由表

```ruby
# activestorage/config/routes.rb:3-16
Rails.application.routes.draw do
  scope ActiveStorage.routes_prefix do
    get "/blobs/redirect/:signed_id/*filename" => "active_storage/blobs/redirect#show", as: :rails_service_blob
    get "/blobs/proxy/:signed_id/*filename" => "active_storage/blobs/proxy#show", as: :rails_service_blob_proxy
    get "/blobs/:signed_id/*filename" => "active_storage/blobs/redirect#show"

    get "/representations/redirect/:signed_blob_id/:variation_key/*filename" => "active_storage/representations/redirect#show", as: :rails_blob_representation
    get "/representations/proxy/:signed_blob_id/:variation_key/*filename" => "active_storage/representations/proxy#show", as: :rails_blob_representation_proxy
    get "/representations/:signed_blob_id/:variation_key/*filename" => "active_storage/representations/redirect#show"

    get  "/disk/:encoded_key/*filename" => "active_storage/disk#show", as: :rails_disk_service
    put  "/disk/:encoded_token" => "active_storage/disk#update", as: :update_rails_disk_service
    post "/direct_uploads" => "active_storage/direct_uploads#create", as: :rails_direct_uploads
  end
```

源码：`activestorage/config/routes.rb:3-16`。

三组要点：

| 组 | 端点 | 用途 |
| --- | --- | --- |
| blob | `/blobs/{redirect,proxy}/:signed_id` | 访问原文件（无前缀的版本默认走 redirect） |
| representation | `/representations/{redirect,proxy}/:signed_blob_id/:variation_key` | 访问变体 |
| disk / direct | `/disk/:encoded_key`、`/direct_uploads` | DiskService 的读写；直传入口 |

注意 `:signed_id` 与 `:variation_key` 都在路径里：**URL 本身携带凭证**，所以 helper 生成时不需要再传 token。

`end if ActiveStorage.draw_routes`（文件末尾）解释了一个常见困惑：**在纯 API 应用里 `rails_blob_path` 报 undefined**——
那是因为路由没加载，helper 也就不存在。

<details markdown="1">
<summary>English</summary>

Three groups: blobs, representations and disk/direct uploads, all under one prefix. Credentials ride in the path (`signed_id`, `variation_key`), and when `draw_routes` is off the helpers themselves are undefined.

</details>

## 二、redirect 与 proxy

| 方式 | 行为 | 优点 | 缺点 |
| --- | --- | --- | --- |
| `rails_storage_redirect` | 302 到 service 的签名 URL | 不占 Rails 带宽 | 无法鉴权（持有即可访问） |
| `rails_storage_proxy` | Rails 流式转发 | 可加鉴权/审计 | 占带宽与 worker |

```ruby
# config/routes.rb（routes 文件里）
direct :rails_storage_proxy do |model, options|
  expires_in = options.delete(:expires_in) { ActiveStorage.urls_expire_in }
  ...
```

`rails_storage_proxy` 生成的是带 `expires_in` 的 signed_id（[签名机制](/posts/activestorage-service-urls/)），
再由 proxy 控制器读出并流式返回。所以"代理"并不改变凭证，只改变"谁来读字节"。

**选择判据**：公开资源用 redirect（省带宽），私有/需审计用 proxy。

<details markdown="1">
<summary>English</summary>

Redirect costs no Rails bandwidth but cannot authorise; proxy streams through Rails so authorisation and auditing apply. Both use the same expiring signed id.

</details>

## 三、清理：三件套

```ruby
# activestorage/app/models/active_storage/blob.rb:46 / :335 / :343
scope :unattached, -> { where.missing(:attachments) }
def purge
def purge_later
```

源码：`activestorage/app/models/active_storage/blob.rb:46`。

| 工具 | 作用 | 什么时候用 |
| --- | --- | --- |
| `blob.purge` | 立刻删对象 + 删行（含附件行） | 控制台手动、测试 |
| `blob.purge_later` | 排 `PurgeJob` | 默认（`dependent: :purge_later`） |
| `Blob.unattached` | `where.missing(:attachments)` | 定期清理孤立 blob |

`purge` 会先删 storage 里的对象再删数据库行——所以对象删除失败时行还在（可重试），反过来则会留下孤儿文件。
这也是为什么"删记录后文件还在"通常是 **job 没跑**（队列没消费），而不是 purge 逻辑有问题。

清理策略建议：

```ruby
# 每天清一次孤立 blob（例如直传后没提交表单的）
ActiveStorage::Blob.unattached
  .where("created_at < ?", 1.day.ago)
  .find_each(&:purge_later)
```

<details markdown="1">
<summary>English</summary>

`purge` deletes the object then the row; `purge_later` enqueues a job (the default via `dependent:`); `unattached` finds orphan blobs. Leftover files after deleting records usually mean the job never ran.

</details>

## 四、验证

```bash
# 1) 路由是否存在（API 应用里可能没有）
bin/rails routes | grep active_storage

# 2) helper 是否可用
bin/rails runner 'puts Rails.application.routes.url_helpers.respond_to?(:rails_blob_path)'

# 3) 孤立 blob 数量
bin/rails runner 'puts ActiveStorage::Blob.unattached.count'
```

第一条输出为空说明 `draw_routes` 关闭；第三条是清理任务的输入。

<details markdown="1">
<summary>English</summary>

Check the routes, whether the helper exists, and how many unattached blobs are waiting for cleanup.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| `rails_blob_path` 不存在 | `draw_routes` 关闭 | 打开配置，或改用 `service_url` |
| 私有附件被直接访问 | 用了 redirect | 换 `rails_storage_proxy` + 鉴权 |
| 文件没被删 | `purge_later` 的 job 没跑 | 检查队列与 `dependent:` |
| 磁盘被孤立 blob 占满 | 直传后未提交 | 定期 `unattached` 清理 |
| representation 404 | variant key 变了（参数改过） | 重新生成变体 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| `rails_blob_path` missing | `draw_routes` off | Enable it, or use `service_url` |
| Private files publicly reachable | Redirect path | Use the proxy plus authorisation |
| Files never deleted | Purge job not running | Check the queue and `dependent:` |
| Disk filled by orphans | Abandoned direct uploads | Sweep `unattached` |
| Representation 404 | Variation key changed | Regenerate the variant |

</details>

## 参考

- `activestorage` 8.1.3：`config/routes.rb`（blobs/representations/disk/direct_uploads、`rails_storage_proxy`/`rails_storage_redirect`）、`app/controllers/active_storage/blobs/{redirect,proxy}_controller.rb`、`app/models/active_storage/blob.rb`（`unattached`、`purge`、`purge_later`）。
- [Service 与 URL](/posts/activestorage-service-urls/) · [三张表与直传](/posts/activestorage-blob-attachment-variant/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activestorage/config/routes.rb` | L3-L16 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/config/routes.rb#L3-L16) |
| `activestorage/app/models/active_storage/blob.rb` | L46 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/app/models/active_storage/blob.rb#L46) |

<!-- source-index:end -->
