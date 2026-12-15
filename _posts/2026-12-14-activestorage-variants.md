---
title: "变体：key 是 blob key 加一个 SHA256，processed? 就是问 service"
date: 2026-12-14 17:35:00 -0600
categories: [rails, internals]
tags: [rails, activestorage, variant, variation, digest, processed, transform]
description: >-
  变体不是数据库记录：它的 key 是 variants/<blob.key>/<SHA256(variation.key)>，是否已处理就是 service.exist?(key)。
  于是"幂等"来自对象存储本身，VariantRecord 只是给预处理场景留的缓存。
---

> 素材：`activestorage` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[三张表与直传](/posts/activestorage-blob-attachment-variant/)（三张表）、[Service 与 URL](/posts/activestorage-service-urls/)（URL 从哪来）。

`post.image.variant(resize_to_limit: [100, 100])` 返回的不是文件，也不是记录，而是一个**惰性描述**。
它凭什么"处理过一次就不再处理"？答案不在数据库，而在 storage：**key 是确定性的，存在即已处理**。

## TL;DR

- `Variant` 只持有 `blob` 与 `variation`（两个对象），没有 id、没有表。
- `key`（`activestorage/app/models/active_storage/variant.rb:73`）= `"variants/#{blob.key}/#{SHA256(variation.key)}"`——确定性，同参数必同 key。
- `processed?`（`:107`）就是 `service.exist?(key)`：**不做记录，直接问存储**。
- `process`（`:111`）走 `blob.open { |input| variation.transform(input) { |out| service.upload(key, out, ...) } }`。
- `VariantRecord` 只在"预处理"（`preprocessed`）时写，用来记 digest；不预处理时完全靠 `service.exist?`。
- 所以清理变体要删对象（`variant.destroy` → `service.delete(key)`），而不是删一行。

<details markdown="1">
<summary>English</summary>

A variant is a lazy description holding a blob and a variation. Its key is `variants/<blob.key>/<SHA256(variation.key)>`, so it is deterministic; `processed?` is literally `service.exist?(key)`, and `process` opens the blob, transforms, and uploads. `VariantRecord` only appears when preprocessing, so cleanup deletes objects rather than rows.

</details>

## 一、key：确定性组合

```ruby
# activestorage/app/models/active_storage/variant.rb:73-75
def key
  "variants/#{blob.key}/#{OpenSSL::Digest::SHA256.hexdigest(variation.key)}"
end
```

源码：`activestorage/app/models/active_storage/variant.rb:73-75`。

两段拼起来：

| 部分 | 来源 | 变化条件 |
| --- | --- | --- |
| `blob.key` | blob 的 storage key（上传时生成） | 文件换了 |
| `SHA256(variation.key)` | variation 的序列化（尺寸、格式、变换器） | 参数变了 |

`variation.key` 本身是"变换描述"的规范化字符串，所以 `resize_to_limit: [100, 100]` 与 `[100,100]` 得到同一个 digest。
**参数顺序不同则 key 不同**——这是"看起来一样却没命中缓存"的常见原因。

<details markdown="1">
<summary>English</summary>

The key combines the blob key with a SHA256 of the normalised variation description, so identical parameters hit the same object while different spellings or orders do not.

</details>

## 二、processed? 就是问存储

```ruby
# :107-113
def processed?
  service.exist?(key)
end

def process
  blob.open do |input|
    variation.transform(input) do |output|
      service.upload(key, output, content_type: content_type)
    end
  end
end
```

源码：`activestorage/app/models/active_storage/variant.rb:107-113`。

两个后果：

1. **不需要数据库**：变体是否已处理，完全由对象是否存在决定——所以清空存储等于清空变体缓存；
2. **`processed` 是幂等的**：`process unless processed?`（`:65`），并发时可能重复处理一次，但 key 相同、结果覆盖，不会错。

`blob.open` 会先把原文件下载到临时文件（[上传那篇](/posts/activestorage-upload-unfurl/)），再交给变换器；
变换器在 `variation.transform` 里以流的方式产出，最后 `service.upload`。

<details markdown="1">
<summary>English</summary>

Idempotence comes from the storage: `processed?` checks existence, so wiping the bucket wipes the cache, and concurrent processing just overwrites the same key.

</details>

## 三、VariantRecord：只在预处理时存在

```ruby
# variant_with_record.rb:39-45
def processed?
def process
```

源码：`activestorage/app/models/active_storage/variant_with_record.rb:39-45`。

`variant_with_record` 是"记录感知"的变体：它先查 `variant_records`（按 `variation_digest` 唯一索引），
有记录就直接用，没有才处理并写入。这样做的收益：

- **能列出"已生成哪些变体"**（数据可查，而不是靠遍历桶）；
- **能级联清理**（删 blob 时连带删记录）；
- 代价是多一次数据库查询。

所以默认（不预处理）用 `Variant`，需要"可枚举/可清理"时用 `preprocessed: true`。

<details markdown="1">
<summary>English</summary>

`variant_with_record` consults `variant_records` first, trading a query for enumerability and cascade cleanup; the plain variant relies solely on storage existence.

</details>

## 四、验证

```ruby
# variant_probe.rb —— bin/rails runner
blob = ActiveStorage::Blob.create_and_upload!(io: StringIO.new("x"), filename: "a.png", content_type: "image/png")

v1 = blob.variant(resize_to_limit: [100, 100])
v2 = blob.variant(resize_to_limit: [100, 100])
puts v1.key == v2.key            # true（确定性）
puts v1.key[0, 30]

puts v1.processed?               # false（还没处理）
# v1.processed                   # 需要 image processor，实际不会在这里跑

puts v1.variation.key[0, 40]     # variation 的规范化描述
```

后两行说明：**key 相同、processed? 由存储回答**——这正是"变体不需要表"的原因。

<details markdown="1">
<summary>English</summary>

The probe shows identical keys for identical parameters, a false `processed?` before processing, and the variation's normalised description.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 改了参数但看到旧图 | 参数规范化后 key 未变（或前端缓存） | 确认参数差异；用 `variant` 的新参数 |
| 存储里变体越积越多 | 没有清理策略 | 定期清 `variants/` 前缀，或改 `preprocessed` 用记录 |
| 变体 404 | 对象被删但页面仍引用 | 重新 `processed` 生成 |
| 同一图生成两份 | 参数写法不同（顺序/类型） | 统一参数写法 |
| 变体处理很慢 | 每次请求都处理 | 预处理（`preprocessed: true`）+ 后台 job |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Old image after changing params | Normalised key unchanged | Verify the parameters actually differ |
| Variant objects pile up | No cleanup policy | Sweep the `variants/` prefix, or preprocess |
| Variant 404s | Object deleted | Reprocess |
| Two copies of one image | Different parameter spellings | Standardise them |
| Slow first render | Processing on demand | Preprocess in a job |

</details>

## 参考

- `activestorage` 8.1.3：`app/models/active_storage/variant.rb`（`key`、`processed?`、`process`、`destroy`）、`app/models/active_storage/variant_with_record.rb`、`app/models/active_storage/variant_record.rb`。
- [三张表与直传](/posts/activestorage-blob-attachment-variant/) · [Service 与 URL](/posts/activestorage-service-urls/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activestorage/app/models/active_storage/variant.rb` | L73 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/app/models/active_storage/variant.rb#L73) |
| `activestorage/app/models/active_storage/variant.rb` | L73-L75 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/app/models/active_storage/variant.rb#L73-L75) |
| `activestorage/app/models/active_storage/variant.rb` | L107-L113 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/app/models/active_storage/variant.rb#L107-L113) |
| `activestorage/app/models/active_storage/variant_with_record.rb` | L39-L45 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/app/models/active_storage/variant_with_record.rb#L39-L45) |

<!-- source-index:end -->
