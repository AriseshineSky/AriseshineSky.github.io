---
title: "直传协议：一次 POST 换一个 URL，和一条带 purpose 的 signed_id"
date: 2026-12-14 16:00:00 -0600
categories: [rails, internals]
tags: [rails, activestorage, direct-upload, signed-id, purpose, checksum, blob-args]
description: >-
  直传的协议就一个接口：POST /rails/active_storage/direct_uploads 带 filename/byte_size/checksum/content_type，
  换回 { url, headers, signed_id }。signed_id 带 purpose: :blob_id，所以它只能用来 attach，不能当通用凭证。
---

> 素材：`activestorage` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[三张表与直传](/posts/activestorage-blob-attachment-variant/)（整体流程）、[Service 与 URL](/posts/activestorage-service-urls/)（URL 从哪来）、[类型系统](/posts/activemodel-type-system/)（`params.expect`）。

直传（direct upload）是 Active Storage 里唯一"跨了前后端协议"的部分：浏览器先要一个上传地址，传完再把 ID 交回来。
这一篇只讲**协议本身**——请求体、响应体、以及那个容易忽略的 `purpose`。

## TL;DR

- 入口是一个 controller：`ActiveStorage::DirectUploadsController#create`（`:7`）。
- 请求体是 `blob: { filename, byte_size, checksum, content_type, metadata }`，由 `params.expect`（`blob_args`，`:13`）严格校验。
- 响应体是 blob 的 JSON + `signed_id` + `direct_upload: { url:, headers: }`。
- `checksum` 由**前端**算（Base64 的 MD5），后端只校验格式；它让 storage 能拒绝被篡改的内容。
- `signed_id`（`blob.rb:183`）默认 `purpose: :blob_id`——所以它**只能用于 attach**，不能拿来当通用下载凭证。
- `url` 与 `headers` 来自 service 的 `url_for_direct_upload` / `headers_for_direct_upload`（[见上篇](/posts/activestorage-service-urls/)）。
- 整条链路里**没有一次 Rails 经手文件字节**：字节从浏览器直接进存储。

<details markdown="1">
<summary>English</summary>

Direct upload is one endpoint: POST with filename/byte_size/checksum/content_type plus optional metadata, returning the blob JSON, a `signed_id` and `direct_upload: { url, headers }`. The checksum is client-computed so storage can reject tampered bodies, and `signed_id` carries `purpose: :blob_id`, restricting it to attaching rather than acting as a general credential. Rails never handles the bytes.

</details>

## 一、请求：四个必填 + metadata

```ruby
# activestorage/app/controllers/active_storage/direct_uploads_controller.rb:7-15
def create
  blob = ActiveStorage::Blob.create_before_direct_upload!(**blob_args)
  render json: direct_upload_json(blob)
end

private
  def blob_args
    params.expect(blob: [:filename, :byte_size, :checksum, :content_type, metadata: {}]).to_h.symbolize_keys
  end
```

源码：`activestorage/app/controllers/active_storage/direct_uploads_controller.rb:7-15`。

`params.expect` 是 8.x 推荐的强参数写法（[参数那篇](/posts/actionpack-params-strong-parameters/)）：**类型和存在性都严格检查**。
所以缺 `checksum` 会直接 400/422，而不是"建了一个没有校验和的 blob"。

四个字段的作用：

| 字段 | 作用 | 谁提供 |
| --- | --- | --- |
| `filename` | 展示名与扩展名 | 前端 |
| `byte_size` | 与实际上传长度比对 | 前端（`file.size`） |
| `checksum` | 内容完整性（MD5 base64） | 前端（读文件算） |
| `content_type` | 存储时写入的 MIME | 前端（`file.type`） |

`metadata` 可以带自定义键（例如 `{"width" => 100}`），会存进 blob 的 `metadata` 列。

<details markdown="1">
<summary>English</summary>

Four required fields plus metadata, strictly validated by `expect`: name, size, checksum and content type. The checksum is computed client-side and compared by storage.

</details>

## 二、响应：三个东西

```ruby
# :17-24
def direct_upload_json(blob)
  blob.as_json(root: false, methods: :signed_id).merge(direct_upload: {
    url: blob.service_url_for_direct_upload,
    headers: blob.service_headers_for_direct_upload
  })
end
```

源码：`activestorage/app/controllers/active_storage/direct_uploads_controller.rb:17-23`。

响应体形如：

```json
{
  "id": "prod...", "key": "...", "filename": "a.png", "byte_size": 1024,
  "checksum": "...", "content_type": "image/png",
  "signed_id": "eyJfcmFpbHMiOnsiZGF0YSI6...",
  "direct_upload": {
    "url": "https://bucket.s3...presigned",
    "headers": { "Content-Type": "image/png", "Content-MD5": "..." }
  }
}
```

三部分各有归属：

- **`signed_id`** 给前端**提交表单时**用（`record.avatar.attach(signed_id)`）；
- **`url`** 是 PUT/POST 的目标（S3 用 PUT，Disk 用 POST 到 `/rails/active_storage/disk/...`）；
- **`headers`** 必须原样带上，否则签名校验失败（尤其 `Content-MD5`）。

<details markdown="1">
<summary>English</summary>

The response carries the blob JSON with `signed_id`, the presigned `url` and the required `headers`; the client must send those headers verbatim or the signature check fails.

</details>

## 三、signed_id 的 purpose

```ruby
# activestorage/app/models/active_storage/blob.rb:183
def signed_id(purpose: :blob_id, expires_in: nil, expires_at: nil)
```

源码：`activestorage/app/models/active_storage/blob.rb:183`。

`purpose: :blob_id` 是关键：签名里带了这个 purpose，**attach 时也按同一个 purpose 验签**。
所以：

- 拿到 `signed_id` 不能直接换出一个下载 URL（purpose 不匹配）；
- 可以把 `expires_in:` 传进去做"限时上传"（例如上传会话 10 分钟有效）；
- 想给别的用途（比如 `purpose: :avatar_upload`），要自己在 attach 侧也传同一个 purpose。

这层设计的意义：**同一个签名机制，可以按用途发不同凭证**，而不是一把万能 token。

<details markdown="1">
<summary>English</summary>

`signed_id` signs with `purpose: :blob_id`, and attaching verifies the same purpose, so it can't be exchanged for a download URL. Passing `expires_in:` gives expiring upload sessions, and custom purposes must match on both sides.

</details>

## 四、验证

```ruby
# direct_upload_probe.rb —— bin/rails runner
blob = ActiveStorage::Blob.create_before_direct_upload!(
  filename: "a.txt", byte_size: 3,
  checksum: Digest::MD5.base64digest("abc"),
  content_type: "text/plain"
)

puts blob.persisted?                          # true（行已建，文件还没有）
puts blob.service_url_for_direct_upload[0, 50]
puts blob.service_headers_for_direct_upload.inspect
puts blob.signed_id[0, 20]

# 默认 purpose 能解开
puts ActiveStorage::Blob.find_signed!(blob.signed_id).id

# purpose 不匹配则不能用
begin
  ActiveStorage::Blob.find_signed!(blob.signed_id, purpose: :something_else)
rescue ActiveSupport::MessageVerifier::InvalidSignature
  puts "purpose mismatch"
end
```

第二行到第四行对应响应里的三样；最后一段证明 **purpose 是签名的组成部分**。

<details markdown="1">
<summary>English</summary>

The probe creates an empty blob, prints the upload URL, headers and signed id, then shows that a different purpose fails verification.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 直传 403/400 | 没带 `headers` 里的必需项 | 原样带上 `Content-MD5` 等 |
| 上传成功但 attach 失败 | `signed_id` 过期或 purpose 不符 | 检查 `expires_in:` 与 attach 的 purpose |
| checksum 不匹配 | 前端算的是 hex 而不是 base64 | 用 `base64(MD5)` |
| 大文件上传中断 | 没做分片 | Active Storage 不内置分片，需自己实现 |
| 想限制上传大小 | 没有服务端校验 | 在 controller/业务层校验 `byte_size` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| 403/400 on direct upload | Required headers missing | Send them verbatim |
| Upload succeeds, attach fails | `signed_id` expired or purpose mismatch | Check expiry and purpose |
| Checksum mismatch | Hex instead of base64 | Use base64(MD5) |
| Large uploads break | No built-in chunking | Implement multipart yourself |
| Want a size limit | No server-side check | Validate `byte_size` |

</details>

## 参考

- `activestorage` 8.1.3：`app/controllers/active_storage/direct_uploads_controller.rb`（`create`、`blob_args`、`direct_upload_json`）、`app/models/active_storage/blob.rb`（`create_before_direct_upload!`、`signed_id`、`service_url_for_direct_upload`）。
- [三张表与直传](/posts/activestorage-blob-attachment-variant/) · [Service 与 URL](/posts/activestorage-service-urls/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `blob.rb` | L183 | [查看](https://github.com/rails/rails/blob/v8.1.3/blob.rb#L183) |
| `activestorage/app/controllers/active_storage/direct_uploads_controller.rb` | L7-L15 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/app/controllers/active_storage/direct_uploads_controller.rb#L7-L15) |
| `activestorage/app/controllers/active_storage/direct_uploads_controller.rb` | L17-L23 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/app/controllers/active_storage/direct_uploads_controller.rb#L17-L23) |
| `activestorage/app/models/active_storage/blob.rb` | L183 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/app/models/active_storage/blob.rb#L183) |

<!-- source-index:end -->
