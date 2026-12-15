---
title: "上传的两半：unfurl 算元数据，upload 只管搬字节"
date: 2026-12-14 15:55:00 -0600
categories: [rails, internals]
tags: [rails, activestorage, blob, upload, checksum, identify, service]
description: >-
  Blob#upload 其实是两步：unfurl 计算 checksum/content_type/byte_size，upload_without_unfurling 把字节交给 service。
  分开的意义在于"识别"（昂贵）与"搬运"（IO）可以各自跳过或重试。
---

> 素材：`activestorage` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[三张表与直传](/posts/activestorage-blob-attachment-variant/)（数据形状）、[Service 与 URL](/posts/activestorage-service-urls/)（字节最终去哪）。

`blob.upload(io)` 看起来是一次调用，实际是两个阶段：**算元数据**与**搬字节**。
这两件事的成本完全不同——一个要读整份文件，一个是网络/磁盘 IO——所以 Rails 把它们拆开，让调用方可以分别选择。

## TL;DR

- `upload(io, identify: true)`（`activestorage/app/models/active_storage/blob.rb:264-267`）只有两行：`unfurl io, identify:` 然后 `upload_without_unfurling io`。
- `unfurl`（`:269-275`）填四个字段：`checksum`（分块计算）、`content_type`（`identify` 为真才识别）、`byte_size`、`identified = true`。
- `upload_without_unfurling`（`:277-279`）只做一件事：`service.upload key, io, checksum:, **service_metadata`。
- 所以 **`checksum` 一定会算**（service 需要它做完整性校验），而 **content-type 识别可以跳过**（`identify: false`）。
- `create_and_upload!`（`:106`）等于 `new(...).tap(&:upload)`，再加上调用方 `record.attach(blob)`。
- `download`（`:287`）支持流式（给 block）与整体读入，`open`（`:309`）落到临时文件——大文件优先用后者。

<details markdown="1">
<summary>English</summary>

`upload` is two phases: `unfurl` computes checksum, content type, byte size and marks the blob identified; `upload_without_unfurling` hands bytes to the service. The checksum is always computed because the service needs it, while content-type identification can be skipped. `create_and_upload!` is just `new(...).tap(&:upload)`, and large files should prefer `open` (tempfile) over `download` (in-memory).

</details>

## 一、两半

```ruby
# activestorage/app/models/active_storage/blob.rb:264-279
def upload(io, identify: true)
  unfurl io, identify: identify
  upload_without_unfurling io
end

def unfurl(io, identify: true) # :nodoc:
  self.checksum     = compute_checksum_in_chunks(io)
  self.content_type = extract_content_type(io) if content_type.nil? || identify
  self.byte_size    = io.size
  self.identified   = true
end

def upload_without_unfurling(io) # :nodoc:
  service.upload key, io, checksum: checksum, **service_metadata
end
```

源码：`activestorage/app/models/active_storage/blob.rb:264-279`。

| 字段 | 谁算 | 能否跳过 |
| --- | --- | --- |
| `checksum` | `compute_checksum_in_chunks`（分块 MD5） | 不能（service 需要） |
| `content_type` | `extract_content_type`（读文件头） | `identify: false` 且已给 `content_type` |
| `byte_size` | `io.size` | 不能 |
| `identified` | 固定置 true | — |

`identify: false` 的实际用途：你已经知道类型（比如前端传了 content_type），不想让 Rails 再读一遍文件头。
大文件上这能省一次完整读取。

<details markdown="1">
<summary>English</summary>

`unfurl` fills checksum (chunked MD5), content type (unless skipped), byte size and the identified flag; `upload_without_unfurling` just pushes bytes with the checksum. Skipping identification saves a full read when you already know the type.

</details>

## 二、create_and_upload! 的关系

```ruby
# :106-...
def create_and_upload!(key: nil, io:, filename:, content_type: nil, metadata: nil, service_name: nil, identify: true, record: nil)
```

源码：`activestorage/app/models/active_storage/blob.rb:106`。

它的流程是"建行 → 上传 → 绑定"三步（[三张表那篇](/posts/activestorage-blob-attachment-variant/)）：`new(...)` 生成 key、`save!` 写 blob 行、`upload(io)` 传字节，
最后如果给了 `record:` 就 `record.attach(self)`。

所以：

- **`record:` 参数只是便利**，不传也能事后 `attach`；
- **上传失败会留下没有文件的行**（先落库的代价），要靠 `purge` 清理。

<details markdown="1">
<summary>English</summary>

`create_and_upload!` creates the row, uploads bytes and optionally attaches to a record; a failed upload leaves a row without an object, which `purge` cleans up.

</details>

## 三、读回来：download 与 open

```ruby
# :287 / :309
def download(&block)
def open(tmpdir: nil, &block)
```

源码：`activestorage/app/models/active_storage/blob.rb:287`。

| 方法 | 行为 | 内存 |
| --- | --- | --- |
| `download`（无 block） | 整个文件读进内存返回 | 与文件同大 |
| `download { |chunk| ... }` | 流式 yield 分块 | 一个 chunk |
| `open` | 下载到临时文件并 yield `File` | 极低 |

大文件处理（比如交给图像处理库）应该用 `open`：它先落地到 `Dir.tmpdir`（文件名带 `ActiveStorage-` 前缀），
处理完自动清理。这也是 `Variant` 处理器内部的做法。

<details markdown="1">
<summary>English</summary>

`download` returns the whole file or streams chunks; `open` downloads to a tempfile and yields a `File`, which is what image processing should use.

</details>

## 四、验证

```ruby
# blob_upload_probe.rb —— bin/rails runner
io = StringIO.new("hello world")
blob = ActiveStorage::Blob.new(filename: "a.txt", service_name: ActiveStorage::Blob.service.name)

blob.unfurl(io)
puts blob.checksum                      # base64 的 MD5
puts blob.byte_size                     # 11
puts blob.identified                    # true

# identify: false 且已给 content_type 时不会重读文件头
io2 = StringIO.new("x")
b2 = ActiveStorage::Blob.new(filename: "b.bin", content_type: "application/octet-stream")
b2.unfurl(io2, identify: false)
puts b2.content_type                    # application/octet-stream

blob.upload_without_unfurling(StringIO.new("hello world"))
puts blob.service.exist?(blob.key)      # true（已写进存储）
```

第二段与第一段的对比就是"识别可跳过、校验和不可跳过"。

<details>
<summary>English</summary>

The probe shows unfurl filling the metadata, identification being skippable when the type is known, and the raw upload writing to the service.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 上传大文件内存暴涨 | `download` 整体读入 | 用 `open` 或流式 `download { }` |
| content-type 不对 | 文件头识别失败或没给类型 | 显式传 `content_type:` 或 `identify: false` |
| S3 报 checksum 不匹配 | 上传前后内容变了，或分块计算有误 | 别在上传过程中改 io |
| 上传失败留下脏行 | 先落库的代价 | 定期 `Blob.unattached` 清理 |
| 重复上传同一文件 | 没有按 checksum 去重 | 自己按 `checksum` 查已有 blob |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Memory spikes on big files | `download` loads everything | Use `open` or streaming |
| Wrong content type | Identification failed, or missing type | Pass `content_type:` or `identify: false` |
| Checksum mismatch on S3 | The io changed mid-upload | Don't mutate the io while uploading |
| Orphan rows after failures | Row-first design | Clean up unattached blobs |
| Duplicate uploads | No checksum dedup | Query existing blobs by checksum |

</details>

## 参考

- `activestorage` 8.1.3：`app/models/active_storage/blob.rb`（`upload`、`unfurl`、`upload_without_unfurling`、`create_and_upload!`、`download`、`open`）。
- [三张表与直传](/posts/activestorage-blob-attachment-variant/) · [Service 与 URL](/posts/activestorage-service-urls/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activestorage/app/models/active_storage/blob.rb` | L106 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/app/models/active_storage/blob.rb#L106) |
| `activestorage/app/models/active_storage/blob.rb` | L264-L267 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/app/models/active_storage/blob.rb#L264-L267) |
| `activestorage/app/models/active_storage/blob.rb` | L264-L279 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/app/models/active_storage/blob.rb#L264-L279) |
| `activestorage/app/models/active_storage/blob.rb` | L287 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/app/models/active_storage/blob.rb#L287) |

<!-- source-index:end -->
