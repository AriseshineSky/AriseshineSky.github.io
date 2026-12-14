---
title: "商品图管理：上万张 SKU 图的存储、派生、发布与一致性"
date: 2026-12-12 23:55:00 -0600
categories: [ruby, rails]
tags: [rails, active-storage, images, cdn, imgproxy, libvips, ecommerce, variant]
description: >-
  商品图和"一张头像"不是一个问题：它是 SKU × 颜色 × 角度 × 尺寸 × 格式的笛卡尔积，
  上万张图会同时压到存储、派生、CDN 缓存和一致性上。用 Active Storage v8.1.4.1 的源码讲清
  变体键怎么算、processed? 为什么会打一次网络往返、preprocessed 在什么时候才该开，
  再给一份按规模分档的决策表与十条失败模式。
---

> 素材：`rails/rails` v8.1.4.1（当前稳定版）的 Active Storage 源码；gem 版本抓自 rubygems.org API（2026-12-12）。
> 前一篇是全景：[Rails 资源管理全景](/posts/rails-asset-pipelines-2026/)，本篇只谈"很多张商品图"这一种。
> 站内相关：[Kamal 部署](/posts/kamal-2-12-deploy-internals/)（预编译与镜像）、[Solid Cable 4.1](/posts/solid-cable-4-1-internals/)（后台任务通道）。

"头像"和"商品图"看起来都是 `has_one_attached`，实际是两个工程问题。头像是一张图、一个用户、几乎不变；商品图是**笛卡尔积**：

```
对象数 ≈ SKU 数 × 每 SKU 图数 × 尺寸档 × 格式数
```

20,000 个 SKU、每个 5 张、4 个尺寸、3 种格式 = **120 万个派生对象**。这个量级下，"渲染时顺手 `variant.processed`"会直接把 p99 打到几秒，而"预生成全部"会让存储与队列成本失控。所以商品图的核心不是选 gem，而是**决定哪些东西不可变、哪些由谁按需生成**。

## TL;DR

- **源图不可变、派生可重算**：库里只存"源图 + 一张 recipe（裁剪框、焦点、目标尺寸）"，派生文件是缓存。recipe 变了就是新对象，不覆盖旧文件。
- **变体键是内容寻址的**：`variants/<blob.key>/<SHA256(variation.key)>`（`activestorage/app/models/active_storage/variant.rb:73-75`），同一个源图 + 同一个变换永远解析到同一个对象，天然幂等，也天然适合 CDN。
- **`track_variants` 默认是 `false`**（`activestorage/lib/active_storage/engine.rb:167`）。关着的时候 `processed?` 是一次 `service.exist?`——**每次渲染一次对象存储 HEAD**（`activestorage/app/models/active_storage/variant.rb:107-109`）。上万张图必须开它，走 `VariantWithRecord` 的数据库判定与 `create_or_find_by!`（`activestorage/app/models/active_storage/variant_with_record.rb:39-60`）。
- **`preprocessed:` 可以是 `Proc`**，不只是 `true`（`activestorage/app/models/active_storage/named_variant.rb:11-20`）。所以"只在商品上架时生成图"是一行代码，而不是一套自研流水线。
- **换图必须换 URL**：CDN 上给派生对象 `immutable` 长缓存，靠"新对象新 URL + 旧对象延迟 24h 回收"来保证一致性，而不是靠 purge。

<details markdown="1">
<summary>English · TL;DR</summary>

- **Sources are immutable, derivatives are caches.** Store the source plus one recipe (crop, focal point, target sizes); a changed recipe is a new object, never an overwrite.
- **Variant keys are content-addressed:** `variants/<blob.key>/<SHA256(variation.key)>` (`activestorage/app/models/active_storage/variant.rb:73-75`), so identical source + identical transformation always resolve to the same object — idempotent by construction, and CDN-friendly.
- **`track_variants` defaults to `false`** (`activestorage/lib/active_storage/engine.rb:167`). While off, `processed?` is a `service.exist?` call, i.e. **one object-storage HEAD per render** (`activestorage/app/models/active_storage/variant.rb:107-109`). At thousands of images, turn it on and use `VariantWithRecord`'s DB check with `create_or_find_by!` (`activestorage/app/models/active_storage/variant_with_record.rb:39-60`).
- **`preprocessed:` accepts a `Proc`**, not just `true` (`activestorage/app/models/active_storage/named_variant.rb:11-20`), so "generate images only when the product is published" is one line, not a custom pipeline.
- **Replacing an image must change its URL.** Serve derivatives with `immutable` long caching and rely on new-object-new-URL plus delayed cleanup, not on purges.

</details>

## 一、先算清楚规模，再选方案

三档现实规模，只有第三档需要"边缘按需裁剪"：

| 档位 | 规模假设 | 源图数 | 派生对象数（4 尺寸 × 3 格式） | 推荐架构 |
| --- | --- | --- | --- | --- |
| 小 | 500 SKU × 4 图 | 2,000 | 24,000 | Active Storage + `preprocessed: true`，源图与派生都放 S3 |
| 中 | 5,000 SKU × 5 图 | 25,000 | 300,000 | Active Storage + `track_variants` + 队列生成；CDN 只做缓存 |
| 大 | 50,000 SKU × 6 图 | 300,000 | 3,600,000 | 源图内容寻址存储 + **imgproxy/thumbor 按需裁剪** + CDN 命中率优先 |

存储账（自己代入实测值，别抄结论）：

```
源图   = 源图数 × 平均体积        # 2500px JPEG 质量 90，通常 0.6–1.5 MB
派生   = 源图数 × Σ(每档每格式体积)
总存储 ≈ 源图 + 派生             # 派生常常和源图同量级（AVIF/WebP 小，JPEG 大）
月流量 = 访问数 × 单次图片字节数   # 详情页 1 张 LCP 图 + 5 张缩略图 ≈ 250 KB
```

中间那档的典型值：25,000 源图 ≈ 25 GB 源 + ≈ 15–30 GB 派生。这个量级**没有任何理由**上按需裁剪——CDN 缓存 + 预生成更简单。

## 二、数据模型：三张表 + 一张 recipe

商品图管理最容易犯的错是把"业务语义"编码进文件名（`sku123_red_front_final_v2.jpg`）。一旦颜色名改了、SKU 拆了、要多语言 alt，文件名就变成不可维护的元数据仓库。

推荐的最小模型：

```ruby
class Product < ApplicationRecord
  has_many :product_images, -> { order(:position) }, dependent: :destroy
  has_many :variants
end

class ProductImage < ApplicationRecord
  belongs_to :product
  has_many :variant_images, dependent: :destroy
  has_many :variants, through: :variant_images

  has_one_attached :source                     # 只放原始文件
  # role:    hero | gallery | detail | swatch | packaging
  # status:  draft | approved | rejected
  # focal:   {x: 0.5, y: 0.4}  → 裁剪时保住主体
  # crop:    {aspect: "1:1", padding: 0.06}
  # alt:     {"zh-CN": "...", "en": "..."}
end

class VariantImage < ApplicationRecord
  belongs_to :variant
  belongs_to :product_image
end
```

三个设计决定值得解释：

1. **一张图可以被多个 SKU 复用**（多对多）。同一张"红色正面图"服务于 S/M/L 三个尺码变体，不该存三份。
2. **`role` + `position` 是业务语义，文件名不是**。前台按 `role` 取图（hero 用于 LCP、swatch 用于色卡），按 `position` 排序；`variant_images` 决定"选这个颜色时展示哪几张"。
3. **recipe 存在库里，派生文件不进库**。裁剪框、焦点、目标尺寸、水印开关都是数据；它们的哈希就是"这一版派生"的身份。recipe 改一次，旧派生整体作废（换 URL），不需要"覆盖文件"这种危险操作。

<details markdown="1">
<summary>English · Data model</summary>

Don't encode business meaning in filenames. Three tables plus a recipe: `product_images` carries `role` (hero/gallery/detail/swatch), `position`, `status` (draft/approved/rejected), focal point, crop, and per-locale `alt`; `variant_images` is the many-to-many between variants and images, so one red-front photo serves S/M/L; the recipe (crop, focal point, target sizes) lives in the database and its hash identifies a derivative generation — change the recipe and the old derivatives are invalidated by URL, never overwritten.

</details>

## 三、Active Storage 到底怎么处理"变体"

这一段是全文最该读的部分，因为它决定了你会不会在生产上踩到 30 倍的延迟。以下引用都钉在 v8.1.4.1。

**变体键**（`activestorage/app/models/active_storage/variant.rb:73-75`）：

```ruby
def key
  "variants/#{blob.key}/#{OpenSSL::Digest::SHA256.hexdigest(variation.key)}"
end
```

源图 `blob.key` 是内容寻址的（上传时随机生成但一旦生成不可变，见 `blob.rb` 的 key 生成），`variation.key` 是变换参数的规范化字符串。两者哈希 → 同一个键。这带来两个直接好处：**幂等**（重复请求不会生成第二份）、**可缓存**（URL 与内容绑定）。

**判定是否已生成**，两条路径：

```ruby
# 未开启 track_variants
def processed?
  service.exist?(key)          # ← 一次对象存储 HEAD，通常是 S3 往返 20–80ms
end

# 开启 track_variants 后走 VariantWithRecord
def processed?
  record.present?              # ← 一次数据库查询（可预加载）
end
```

对应 `activestorage/app/models/active_storage/variant.rb:107-109` 与 `activestorage/app/models/active_storage/variant_with_record.rb:39-41`。这就是**为什么商品列表页会慢**：每张图渲染一次 `service.exist?`。列表 20 个商品 × 主图 + 3 缩略图 = 80 次 HEAD，串起来就是几秒。

`track_variants` 的默认值在 `activestorage/lib/active_storage/engine.rb:167`：

```ruby
ActiveStorage.track_variants = app.config.active_storage.track_variants || false
```

打开它（`config.active_storage.track_variants = true`）之后，变体被记录成 `ActiveStorage::VariantRecord`（`activestorage/app/models/active_storage/variant_record.rb:3-5`，属于某个 blob），并且用 **`create_or_find_by!(variation_digest:)`** 写入（`activestorage/app/models/active_storage/variant_with_record.rb:56-60`）。这个选择很关键：并发两个请求同时要同一张派生图时，唯一约束会让第二个请求落到 `find_by`，而不是各上传一份。

**批量生成**走 `preprocessed:`：

```ruby
has_many_attached :images do |attachable|
  attachable.variant :card,   resize_to_fill: [400, 400],  format: :webp,
                              preprocessed: ->(record) { record.product.published? }
  attachable.variant :zoom,   resize_to_limit: [1600, 1600], format: :avif, preprocessed: true
end
```

`preprocessed:` 的取值在 `activestorage/app/models/active_storage/named_variant.rb:11-20` 被展开：`true`/`false`、**Symbol**（调用记录上的方法）、**Proc**（传入记录）。命中时由 `Attachment#transform_variants_later`（`activestorage/app/models/active_storage/attachment.rb:134-146`，挂在 `after_create_commit` 上）入队 `ActiveStorage::TransformJob`：

```ruby
class ActiveStorage::TransformJob < ActiveStorage::BaseJob
  queue_as { ActiveStorage.queues[:transform] }
  discard_on ActiveRecord::RecordNotFound, ActiveStorage::UnrepresentableError
  retry_on ActiveStorage::IntegrityError, attempts: 10, wait: :polynomially_longer
  def perform(blob, transformations)
    blob.representation(transformations).processed
  end
end
```

见 `activestorage/app/jobs/active_storage/transform_job.rb:3-11`。两件事值得注意：**它有自己的队列**（`ActiveStorage.queues[:transform]`，默认空哈希 → 落到默认队列，建议单独配置并限并发，否则批量导入会饿死主队列）；**它只重试 `IntegrityError`**，其他错误直接丢弃（`discard_on` 里的两类）。

**删除的边界**：`Blob#delete` 会顺带删掉 `variants/<key>/` 前缀（`activestorage/app/models/active_storage/blob.rb:338-341`），所以 purge 一个 blob 会连派生一起清。但**反过来不成立**：删 SKU 不会自动 purge 它的 blob，孤儿对象要靠定期对账任务发现。另外 `Blob#checksum`（`activestorage/app/models/active_storage/blob.rb:61`、`activestorage/app/models/active_storage/blob.rb:270`）是分块算出来的摘要，**可以**用来做"同图去重"，但 Active Storage 自己**不做**跨记录去重——要 dedupe 就在 attach 前 `Blob.find_by(checksum: ...)` 自己接。

<details markdown="1">
<summary>English · How Active Storage actually handles variants</summary>

Variant keys are `variants/<blob.key>/<SHA256(variation.key)>` (`activestorage/app/models/active_storage/variant.rb:73-75`), which makes generation idempotent and URLs cacheable.

Existence checks differ by mode: without `track_variants` (default `false`, `activestorage/lib/active_storage/engine.rb:167`) `processed?` is `service.exist?` — **one object-storage HEAD per rendered image** (`activestorage/app/models/active_storage/variant.rb:107-109`); with it enabled, a `VariantRecord` row answers the question (`activestorage/app/models/active_storage/variant_with_record.rb:39-41`) and `create_or_find_by!(variation_digest:)` (`:56-60`) makes concurrent first-renders collapse onto one upload.

`preprocessed:` expands to `true`/`false`, a Symbol, or a Proc (`activestorage/app/models/active_storage/named_variant.rb:11-20`); matches enqueue `ActiveStorage::TransformJob` from `Attachment#transform_variants_later` (`activestorage/app/models/active_storage/attachment.rb:134-146`). That job has its own `:transform` queue (config it, or bulk imports starve everything else) and only retries `IntegrityError` (`activestorage/app/jobs/active_storage/transform_job.rb:3-11`).

`Blob#delete` removes the `variants/<key>/` prefix (`activestorage/app/models/active_storage/blob.rb:338-341`), but deleting a SKU never purges its blob — orphans need a reconciliation job. `Blob#checksum` (`activestorage/app/models/active_storage/blob.rb:61`, `:270`) enables content dedupe, but Active Storage does not dedupe across records for you.

</details>

## 四、派生：预生成、按需，还是混合

三条路，判据是"对象数 × 变更频率"：

| 方案 | 机制 | 适合 | 代价 |
| --- | --- | --- | --- |
| **预生成矩阵** | `preprocessed` + 队列，把 4 尺寸 × 3 格式全烤出来 | 派生对象 < 50 万；尺寸档稳定；换图不频繁 | 存储与生成成本线性涨；改档位要全量重烤 |
| **按需 + CDN** | Rails 只签发 URL，裁剪由 imgproxy/thumbor 在边缘完成 | 对象数 > 100 万；多端多尺寸；档位常改 | 首次请求回源；需要签名与缓存策略；多一个服务 |
| **混合** | 主图（LCP、列表页）预生成；详情页放大图、UGC 场景按需 | 大多数中大型电商 | 两套策略要统一 URL 规则，容易分裂 |

混合方案的具体切法（我在生产里见过跑得最稳的一种）：

- **hero / card / swatch**：预生成，因为它们是首屏与列表页的关键路径，不能被回源延迟惩罚。
- **zoom / 详情放大 / 社媒分享图**：按需，因为访问频次低、尺寸可能随渠道变化。
- **UGC / 买家秀**：按需 + 强签名，不需要预先知道有哪些。

如果走按需，URL 签名是硬要求。imgproxy 的规则是 HMAC-SHA256 签名 URL 里的路径段，密钥（`IMGPROXY_KEY`/`IMGPROXY_SALT`）只存在于 Rails 与 imgproxy 两侧；Rails 侧用 `imgproxy` gem（3.0.0）生成。没有签名就等于给了全世界一个"任意尺寸任意裁剪"的 CPU 炸弹。

<details markdown="1">
<summary>English · Derivatives: pre-generate, on-the-fly, or both</summary>

Pre-generate the full matrix when derivative count stays under ~500k and the size ladder is stable; go on-the-fly (imgproxy/thumbor behind a CDN) past ~1M objects or when the ladder changes often; mix them by putting the critical path — hero, card, swatch — in the pre-generated set and letting zoom/zoom-in, social cards and UGC be generated on demand. On-the-fly without URL signing is a CPU bomb handed to the internet; the `imgproxy` gem (3.0.0) exists to sign those URLs with `IMGPROXY_KEY`/`IMGPROXY_SALT`.

</details>

## 五、发布与缓存：一致性靠 URL，不靠 purge

商品图最贵的事故不是"生成慢"，是"用户看到上一版的主图"，通常因为三件事同时发生：CDN 长缓存 + 换图沿用旧文件名 + purge 没打中。

正确做法是**把"换图"定义成"新建对象"**：

1. 新源图上传 → 新 blob key → 新变体 key → 新 URL。
2. 数据库里把 `product_images` 指向新记录，旧记录标 `retired_at`。
3. CDN 上派生对象发 `cache-control: public, max-age=31536000, immutable`——它们本来就是不可变的。
4. 24 小时后清理 `retired_at` 超期的 blob（`purge_later`，`activestorage/app/models/active_storage/blob.rb:352-356`），让 CDN 与浏览器缓存自然过期。

代价是"短期存在两份文件"，收益是**永远不需要 purge**。purge 是个本质上不可靠的操作：CDN 节点几十上百个、浏览器缓存你根本够不着。把一致性建立在"URL 变了"上，是唯一能收敛的做法。

三个边角：

- **未上架商品的图**不能是 `public: true`。用私有服务 + `redirect` 模式（签名 URL 默认 5 分钟过期），或者干脆 `proxy` 模式让 Rails 承担流量（小站可以，大站不行）。
- **惊群**：新品首发瞬间几百个请求同时要同一张 card 图。`track_variants` + `create_or_find_by!` 已经解决写入；但"生成中"的读请求仍会重复入队，最好在队列侧按 `(blob_id, variation_digest)` 做去重。
- **列表页必须预加载**：`Attachment#with_all_variant_records`（`activestorage/app/models/active_storage/attachment.rb:42-48`）一次把变体记录 join 进来，否则又是 N+1——区别只在这次是 N+1 个数据库查询而不是 N+1 个 S3 HEAD。

<details markdown="1">
<summary>English · Publishing and caching: consistency via URL, not purges</summary>

Treat "replace the image" as "create a new object": new blob, new derivative keys, new URL; repoint the row, mark the old one `retired_at`, serve derivatives `immutable`, and purge the retired blob 24h later (`activestorage/app/models/active_storage/blob.rb:352-356`). You briefly store two copies and never need a purge — which is the only version that converges, since purges cannot reach browser caches and often miss CDN nodes.

Three edges: unpublished products must not use `public: true` (signed redirect URLs, 5-minute default, or proxy mode); first-publish stampedes need queue-level dedupe keyed on `(blob_id, variation_digest)`; and list pages must use `with_all_variant_records` (`activestorage/app/models/active_storage/attachment.rb:42-48`) or trade N+1 S3 HEADs for N+1 queries.

</details>

## 六、入库质量：把人工审核变成可判定的关卡

商品图真正的成本大头是**返工**，而返工的原因是入库没有任何自动判定。一条能省掉大量人力的流水线至少做这些检查（全部可在 attach 前后的 Active Job 里跑）：

| 检查 | 判据 | 失败动作 |
| --- | --- | --- |
| 最小分辨率 | 长边 ≥ 1600px（电商缩放需要） | 拒收，回传原因 |
| 长宽比 | 与目标 `role` 一致（hero 1:1 或 4:3） | 自动 `resize_to_fill` + 焦点裁剪，标记"已自动处理" |
| 白底/透明 | 角像素与主体边缘色差阈值 | 主图不达标 → 打回 |
| EXIF 方向 | 自动 `auto_orient` | 直接修，不留人工 |
| 色彩空间 | 统一 sRGB（CMYK 会整体偏色） | 自动转换并记录 |
| 水印位置 | 相对主体框而不是绝对坐标 | 自动重打 |
| 文字可读性 | 图上文字区域对比度 | 打回重做 |
| 尺寸档覆盖 | 是否覆盖全部断点 | 生成缺失档 |

每市场还有硬规格（例：AliExpress 主图要求白底、长边 ≥ 1000px 且支持放大；Amazon 主图必须纯白 RGB 255,255,255，且商品占画面 ≥ 85%）。这些不是"设计偏好"，是**审核拒绝的直接原因**，所以应该写成流水线里的断言，而不是写进设计规范文档等人记。

<details markdown="1">
<summary>English · Ingest quality: turn review into assertions</summary>

The real cost is rework caused by ingesting unchecked images. Run these as Active Jobs around attach: minimum long edge (≥1600px), aspect ratio per role (auto `resize_to_fill` with focal point), white/transparent background detection for hero images, EXIF auto-orient, sRGB normalisation (CMYK shifts every colour), watermark placement relative to the subject box, text contrast, and coverage of the full size ladder. Marketplaces then add hard rules — AliExpress wants white background and ≥1000px with zoom; Amazon wants pure white and the product filling ≥85% of the frame — which belong in pipeline assertions, not in a design document nobody reads.

</details>

## 七、运维：三个必须能回答的问题

1. **"这批图什么时候能上架？"** —— 吞吐量。libvips 单核处理 6MP 图通常是个位数到十几张/秒（含读写），一个 4 核 worker 大致 20–50 张/秒；一万张源图 × 12 档 ≈ 12 万次变换 ≈ 1–2 小时。**先测，再排期**，别用别人的数字。队列要独立并发上限，别和邮件、webhook 抢。
2. **"为什么这张图 404 / 花屏？"** —— 可追溯性。每次生成记一条 `(blob_id, variation_digest, recipe_version, 状态, 耗时, 错误)`；线上问题八成出在"recipe 改了但派生没重算"。
3. **"存储为什么涨了 3 倍？"** —— 对账。按 `content_type`、`role`、`retired_at` 分组算总量；没开 checksum 去重的站点，重复上传通常占 15–40%。

## 八、十条失败模式（按踩到的概率排序）

1. 在请求线程里 `variant.processed`——首屏 3 秒起步。
2. 关着 `track_variants` 却依赖 `preprocessed`——每次渲染一次 S3 HEAD。
3. 同图重复上传、无 checksum 去重——存储与生成成本翻倍。
4. 换图沿用旧文件名——CDN `immutable` 让旧图存活一年。
5. 删 SKU 不 purge blob——孤儿对象 + 合规风险（用户注销后仍有可公开访问的图）。
6. EXIF 方向没处理——手机拍的图横竖颠倒。
7. CMYK/未统一色彩空间——主图整体偏色，跨渠道不一致。
8. 非等比缩放导致拉伸——应该 `resize_to_fill` + 焦点，而不是 `resize_to_limit` 硬塞。
9. 首屏 hero 图加了 `loading="lazy"`——LCP 立刻变差。
10. 首发并发时同一变体生成 N 份——没开 `track_variants`，或队列没按 `variation_digest` 去重。

## 九、什么时候该离开 Active Storage

Active Storage 解决的是"附件生命周期"，不是"图片平台"。出现下面任一情况，就该把商品图搬到自建的内容寻址存储 + 图片服务：

- 对象数 > 100 万，且需要**跨租户全局去重**（同一张供应商图被 50 个店铺用）。
- 需要**多套 recipe 并存 + 灰度**（新裁剪规则只对 10% 流量生效）。
- 需要**边缘裁剪**（不同国家、不同设备像素比）。
- 需要**把派生规格写进代码与 CI**，而不是散落在数据库里的人工配置。

替代方案与体量参考（2026-12-12）：

| 方案 | 版本 | 定位 |
| --- | --- | --- |
| [Shrine](https://github.com/shrinerb/shrine) | 3.12.1 | 显式派生（derivatives）管线，插件化，S3 友好；适合"想控制每一步"的团队 |
| [imgproxy](https://github.com/imgproxy/imgproxy) + [imgproxy gem](https://github.com/imgproxy/imgproxy.rb) | 3.0.0 | 自建按需裁剪，签名 URL，Apache-2.0 |
| [Thumbor](https://github.com/thumbor/thumbor) | — | Python 生态、滤镜丰富，MIT |
| [Cloudinary](https://github.com/cloudinary/cloudinary_gem) | 2.4.6 | 托管变换 + AI 裁剪，按量计费 |

## 十、验收清单

上生产前，这十条都能用命令或截图自证：

1. 列表页 20 个商品：SQL 查询数与 `S3 HEAD` 数都是常数（不随商品数增长）。
2. 打开 `track_variants` 后，重复访问同一张 card 图不再触发 `service.exist?`。
3. 新品首发：并发 100 请求同一变体，对象存储里只多出 1 个文件。
4. 换一张 hero 图后，HTML 里的 URL 变了，旧 URL 仍 200（24h 内），新 URL 立即是新图。
5. 删除商品后 24h，`pg_dump` 里无该 blob 记录，S3 里无该前缀。
6. 上传 2500px CMYK 手机图：自动转 sRGB、自动正向、生成全部档位。
7. 主图不是白底时，进审核队列而不是直接上架。
8. `variants/` 前缀的对象数 = 源图数 × 实际档位数（没有多余派生的漏网对象）。
9. 详情页 LCP 图：`fetchpriority="high"`、无 `loading="lazy"`、有宽高、有 `srcset`。
10. 关掉 CDN 回源后（模拟），列表页仍可用（降级到占位图），不出现 404 雪崩。

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.4.1`](https://github.com/rails/rails/tree/v8.1.4.1)（Rails 8.1.4.1）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activestorage/app/models/active_storage/variant.rb` | L73-L75 | [查看](https://github.com/rails/rails/blob/v8.1.4.1/activestorage/app/models/active_storage/variant.rb#L73-L75) |
| `activestorage/app/models/active_storage/variant.rb` | L107-L109 | [查看](https://github.com/rails/rails/blob/v8.1.4.1/activestorage/app/models/active_storage/variant.rb#L107-L109) |
| `activestorage/lib/active_storage/engine.rb` | L167 | [查看](https://github.com/rails/rails/blob/v8.1.4.1/activestorage/lib/active_storage/engine.rb#L167) |
| `activestorage/app/models/active_storage/variant_with_record.rb` | L39-L41 | [查看](https://github.com/rails/rails/blob/v8.1.4.1/activestorage/app/models/active_storage/variant_with_record.rb#L39-L41) |
| `activestorage/app/models/active_storage/variant_with_record.rb` | L39-L60 | [查看](https://github.com/rails/rails/blob/v8.1.4.1/activestorage/app/models/active_storage/variant_with_record.rb#L39-L60) |
| `activestorage/app/models/active_storage/variant_with_record.rb` | L56-L60 | [查看](https://github.com/rails/rails/blob/v8.1.4.1/activestorage/app/models/active_storage/variant_with_record.rb#L56-L60) |
| `activestorage/app/models/active_storage/named_variant.rb` | L11-L20 | [查看](https://github.com/rails/rails/blob/v8.1.4.1/activestorage/app/models/active_storage/named_variant.rb#L11-L20) |
| `activestorage/app/models/active_storage/variant_record.rb` | L3-L5 | [查看](https://github.com/rails/rails/blob/v8.1.4.1/activestorage/app/models/active_storage/variant_record.rb#L3-L5) |
| `activestorage/app/models/active_storage/attachment.rb` | L42-L48 | [查看](https://github.com/rails/rails/blob/v8.1.4.1/activestorage/app/models/active_storage/attachment.rb#L42-L48) |
| `activestorage/app/models/active_storage/attachment.rb` | L134-L146 | [查看](https://github.com/rails/rails/blob/v8.1.4.1/activestorage/app/models/active_storage/attachment.rb#L134-L146) |
| `activestorage/app/jobs/active_storage/transform_job.rb` | L3-L11 | [查看](https://github.com/rails/rails/blob/v8.1.4.1/activestorage/app/jobs/active_storage/transform_job.rb#L3-L11) |
| `activestorage/app/models/active_storage/blob.rb` | L61 | [查看](https://github.com/rails/rails/blob/v8.1.4.1/activestorage/app/models/active_storage/blob.rb#L61) |
| `activestorage/app/models/active_storage/blob.rb` | L270 | [查看](https://github.com/rails/rails/blob/v8.1.4.1/activestorage/app/models/active_storage/blob.rb#L270) |
| `activestorage/app/models/active_storage/blob.rb` | L338-L341 | [查看](https://github.com/rails/rails/blob/v8.1.4.1/activestorage/app/models/active_storage/blob.rb#L338-L341) |
| `activestorage/app/models/active_storage/blob.rb` | L352-L356 | [查看](https://github.com/rails/rails/blob/v8.1.4.1/activestorage/app/models/active_storage/blob.rb#L352-L356) |

<!-- source-index:end -->