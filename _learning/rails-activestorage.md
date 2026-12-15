---
title: Active Storage 研究
icon: fas fa-hdd
blurb: 上传一个文件到底发生了什么：Blob/Attachment/VariantRecord 三张表、has_one_attached 的反射、直传与签名、Service 接口与 Disk/S3、变体处理链，以及清理与镜像。
order: 15
group: rails
---

Active Storage 的源码比同门的 Action Mailer 小得多，8.1.3 里 `lib` 加 `app` 一共不到 80 个 `.rb`，
但它是 Rails 里少见的**四层同时耦合**的组件：三张表（blobs / attachments / variant_records）决定数据形状，
`has_one_attached` 生成的 Active Record 反射决定方法长什么样，Service 层决定字节流去了哪里，
签名路由决定浏览器怎么拿到 URL。任何一处单独看都很简单，四处一起看才解释得通"上传一个文件到底发生了什么"。

读它的入口不是 `Blob`，而是 `has_one_attached`：一个 `has_one_attached :avatar` 在模型上留下四样东西——
一对读写方法、一个 `has_one :avatar_attachment` 关联、一个 `has_one :avatar_blob` 穿透关联、以及一条
写进 `attachment_reflections` 的 `HasOneAttachedReflection`。剩下的一切都挂在这四样上：
`avatar.attach(io)` 生成一个 `Changes::CreateOne`，`after_save` 把它落成 `Blob` + `Attachment` 两行，
`after_commit` 才真的把字节推给 Service，`after_create_commit` 再顺手排上 identify、analyze 和变体预生成。
所以"为什么测试里传完文件 `blob.analyzed?` 还是 false"这类问题，答案几乎总在这条回调链的某一环上。

第二个容易踩的地方是**签名有两个 purpose**。`blob.signed_id` 默认 `purpose: :blob_id`，永久有效，
用来在表单里引用一个 blob；而直传 URL 里的 token 是 `purpose: :blob_token`、带 `expires_in` 的短命串，
`ActiveStorage.service_urls_expire_in` 默认只有 5 分钟。两者都由 `ActiveStorage.verifier` 签发，
但拿一个去验另一个只会得到 `InvalidSignature`，控制器的 `head :not_found` 就是这么来的。

第三处是 Service 层的"接口薄、实现厚"。`ActiveStorage::Service` 基本只有一组 `raise NotImplementedError`，
真正的语义分散在 `DiskService`（两级目录分片 + MD5 校验）、`S3Service`（presigned PUT、单段/多段上传）
和 `MirrorService`（主服务 + 若干镜像，`upload`/`delete` 并发下发）里。
读接口只能知道"有哪些动作"，读实现才知道"为什么 key 是 base36、为什么目录要 `key[0..1]/key[2..3]`"。

对照版本：**activestorage 8.1.3**（本机 `/home/sky/.rbenv/versions/3.3.8/lib/ruby/gems/3.3.0/gems/activestorage-8.1.3`，
Ruby 3.3.8）。与 Active Record 不同，Active Storage 的模型与控制器不在 `lib` 下，而在 `app/models`、
`app/controllers`，只有 Service、Analyzer、Previewer、Transformer 和 Engine 在 `lib` 里——这一点不先记住，
会以为 `ActiveStorage::Blob` 是个纯 `lib` 类。文中所有 `path:line` 都按该版本用 `sed -n` 逐行核对过，
路径前缀省略版本号：`activestorage/app/...` 实际对应 `activestorage-8.1.3/app/...`。
`config/routes.rb` 在该 gem 里也是真实存在的文件（不是宿主应用的 `config/routes.rb`），路由表就写在那里。

## 分章

1. 三个模型：一个文件被拆成三行记录 —— 数据形状是全部推理的起点。`Blob` 是"文件本身"：`key`（service 上的路径）、
   `filename`、`content_type`、`byte_size`、`checksum`、`service_name`，外加一个 `metadata` 序列化列
   （`analyzed`/`identified`/`composed` 这三个标记就藏在里面，代码里明确标了 FIXME：它们本该是独立列）。
   `Attachment` 是"谁在什么位置用了这个 blob"：`record` 多态 + `name`（就是 `:avatar`）+ `blob_id`，
   唯一索引落在 `[record_type, record_id, name, blob_id]` 上，所以同一个 blob 可以被多个 record 共享。
   `VariantRecord` 只在 `ActiveStorage.track_variants` 打开时才有意义：它用 `variation_digest` 记住"这个 blob 的这组变换处理过了"，
   自己再 `has_one_attached :image`——变体的产物又是一个普通 blob，于是三张表自洽地闭合成一张图。
   `service_name` 的两级来源也在这里：`class_attribute :services` 是全局注册表（由 `Service::Registry` 填），
   `after_initialize` 在没赋值时兜底成类级默认 service，per-attachment 的 `service:` 选项则经由反射写进 `service_name`。（[已发布：Active Storage 的三张表与直传](/posts/activestorage-blob-attachment-variant/)）
   - `activestorage/app/models/active_storage/blob.rb:22` — `class ActiveStorage::Blob < ActiveStorage::Record`，`has_secure_token :key, length: 28`
   - `activestorage/app/models/active_storage/blob.rb:60` — `validates :service_name, presence: true`（`composed` 时豁免 checksum 校验）
   - `activestorage/app/models/active_storage/attachment.rb:25` — `belongs_to :record, polymorphic: true, touch: ActiveStorage.touch_attachment_records`
   - `activestorage/app/models/active_storage/variant_record.rb:5` — `has_one_attached :image`：变体记录自己也挂一个附件

2. `has_one_attached` 与反射：一条宏生成了什么 —— 这个宏本体不到 50 行，但它是整章的枢纽。
   先用 `class_eval` 字符串定义 `avatar` / `avatar=` 两个方法（`=` 不写库，只往 `attachment_changes` 里塞
   `CreateOne` 或 `DeleteOne`），再 `has_one :avatar_attachment`（带 `-> { where(name: name) }` scope、
   `dependent: :destroy`）、`has_one :avatar_blob through:`、`scope :with_attached_avatar`，
   最后 `after_save` 保存变更、`after_commit(on: %i[create update])` 才上传。
   真正的信号在末尾：`ActiveRecord::Reflection.create(:has_one_attached, ...)` 把 `{dependent:, service_name:}` 塞进反射的 options，
   再由 `add_attachment_reflection` 写进模型自己的 `attachment_reflections` 表——`reflect_on_attachment(:avatar)` 查的就是它。
   注意这里的 `dependent: :purge_later` **不是** Active Record 的 dependent：它只是反射里的一个选项值，
   由 `Attachment#dependent` 在销毁后读出来，交给 `purge_dependent_blob_later` 决定要不要连带清 blob。
   同理 `attached?` 不做任何查询上的优化，它只是 `attachment.present?`——但 `attachment` 会优先看内存里的 `change`。（[已发布：has_one_attached 生成了什么](/posts/activestorage-has-one-attached/)）
   - `activestorage/lib/active_storage/attached/model.rb:108` — `def has_one_attached(name, dependent: :purge_later, service: nil, strict_loading: false)`
   - `activestorage/lib/active_storage/attached/model.rb:128` — `has_one :"#{name}_attachment", -> { where(name: name) }, dependent: :destroy`
   - `activestorage/lib/active_storage/attached/model.rb:150` — `ActiveRecord::Reflection.create(:has_one_attached, name, nil, { dependent:, service_name: }, self)`
   - `activestorage/app/models/active_storage/attachment.rb:154` — `def dependent`：从 `record.attachment_reflections[name].options` 反查选项

3. 上传：`unfurl` 与 `upload` 的分界 —— 一次同步上传走的是 `create_and_upload!`，它等于
   `create_after_unfurling!` 之后再来一次 `upload_without_unfurling`。`create_after_unfurling!` 只做
   "build + `unfurl` + `save!`"，而 `unfurl` 是**纯本地**动作：5 MB 一段读一遍算 base64 MD5 当 checksum、
   用 Marcel 从内容猜 content_type、取 `io.size`、置 `identified = true`。换句话说 `create_after_unfurling!`
   结束时库里有行、service 上没有文件——这正是"先建 blob 再上传"能防住 key 冲突的原因。
   字节真正出门只在一处：`upload_without_unfurling` 里那句 `service.upload key, io, checksum:, **service_metadata`，
   而 `service_metadata` 决定 `disposition: :attachment` 还是 `:inline`（依据 `content_types_allowed_inline`）。
   identify 与 analyze 是两件事：`identify` 只补 `content_type`（`identify_without_saving` 只下载前 4 KB），
   `analyze` 才是跑 Analyzer 填 `metadata`（宽高、时长、EXIF）。后者的触发点不在 Blob 里，而在
   `Attachment` 的 `after_create_commit`：`analyze_later unless blob.analyzed?`，是否内联取决于 `analyzer_class.analyze_later?`。（[已发布：上传的两半](/posts/activestorage-upload-unfurl/)）
   - `activestorage/app/models/active_storage/blob.rb:94` — `create_after_unfurling!`：`build_after_unfurling(...).tap(&:save!)`
   - `activestorage/app/models/active_storage/blob.rb:269` — `unfurl`：checksum / content_type / byte_size / `identified = true` 一次性写好
   - `activestorage/app/models/active_storage/blob.rb:276` — `upload_without_unfurling`：唯一一处 `service.upload key, io`
   - `activestorage/app/models/active_storage/attachment.rb:36` — `after_create_commit :mirror_blob_later, :analyze_blob_later, :transform_variants_later`

4. 直传：签名、`purpose` 与过期 —— 直传的协议是两段式。浏览器先 `POST /rails/active_storage/direct_uploads`
   带上 `filename`/`byte_size`/`checksum`/`content_type`，控制器只调 `create_before_direct_upload!`（`create!`，不含文件）
   然后返回三样东西：`signed_id`、`direct_upload.url`、`direct_upload.headers`。URL 来自
   `blob.service_url_for_direct_upload`，即 `service.url_for_direct_upload key, expires_in:, content_type:, content_length:, checksum:`。
   在 `DiskService` 里这个 URL 就是一个 `ActiveStorage.verifier.generate(..., expires_in:, purpose: :blob_token)` 生成的 token，
   拼到 `update_rails_disk_service_url` 上，之后 `PUT /disk/:encoded_token` 再验回来；`S3Service` 则是 presigned PUT
   （`presigned_url :put`），把 `content_length`、`content_md5` 签进 URL 并把 `content-length` 列进 `whitelist_headers`，
   于是长度或校验和不对的字节由 S3 直接拒掉。
   第二段是表单提交 `signed_id`，`Attachment` 侧走 `find_signed!(..., purpose: :blob_id)` 换回 Blob。
   两个 purpose 的默认寿命完全不同：`:blob_id` 不过期（除非显式传 `expires_in`），`:blob_token` 默认只活
   `ActiveStorage.service_urls_expire_in`（5 分钟）——所以"上传卡了十分钟再提交"必然 404。（[已发布：直传协议](/posts/activestorage-direct-upload-protocol/)）
   - `activestorage/app/controllers/active_storage/direct_uploads_controller.rb:7` — `def create`：先建 blob，再渲染 `signed_id` + 直传 URL
   - `activestorage/app/models/active_storage/blob.rb:242` — `service_url_for_direct_upload(expires_in: ActiveStorage.service_urls_expire_in)`
   - `activestorage/app/models/active_storage/blob.rb:183` — `signed_id(purpose: :blob_id, expires_in: nil, expires_at: nil)`
   - `activestorage/lib/active_storage/service/disk_service.rb:86` — `url_for_direct_upload`：`purpose: :blob_token` + `expires_in` 的 verifier token

5. Service 层：一个接口四个实现 —— `ActiveStorage::Service` 是个纯契约类，`upload`/`download`/`download_chunk`/
   `compose`/`delete`/`delete_prefixed`/`exist?`/`url_for_direct_upload` 全部 `raise NotImplementedError`，
   少数几个有默认实现：`open` 交给 `ActiveStorage::Downloader`（开 `Tempfile`、边下边写、按 checksum 校验，
   `verify: false` 可关），`url` 按 `public?` 分派给 `private_url`/`public_url`，`headers_for_direct_upload` 返回 `{}`。
   所以实现方最少只需保证 `download` 在无 block 时返回完整字符串。
   `Service::Registry#fetch` 把 `config/storage.yml` 的配置按名字缓存成实例，
   `Blob#service` 就是 `services.fetch(service_name)`——这也解释了为什么 `service_name` 必须存在。
   `DiskService` 的目录分片只有一行：`folder_for(key) = [key[0..1], key[2..3]].join("/")`，
   于是 key 为 base36（`SecureRandom.base36(28)`）时，任何单目录最多约 1296 个文件；所有路径都必须过 `path_for`，
   它先拒绝含 `.`/`..` 段的 key，再 `File.expand_path` 并校验结果仍在 `root` 内——方法上方的注释明说，
   整个 DiskService 的路径穿越防护就只有这一处。
   上传完成后 `ensure_integrity_of` 会用 `OpenSSL::Digest::MD5.file(...).base64digest` 对比 checksum，不符就删文件抛 `IntegrityError`。
   `S3Service` 的重点在 `upload_with_single_part` 与 `upload_with_multipart` 的分岔（阈值来自
   `upload: { multipart_threshold: }`，默认 100 MB），以及直传只签 `:put` 并靠 `whitelist_headers: ["content-length"]`
   把长度约束一起签进去。（[已发布：Service 与 URL 签名](/posts/activestorage-service-urls/)）
   - `activestorage/lib/active_storage/service.rb:71` — `Service#upload`：只有 `raise NotImplementedError`，接口即文档
   - `activestorage/lib/active_storage/service/registry.rb:10` — `Registry#fetch(name)`：按 `storage.yml` 名缓存服务实例
   - `activestorage/lib/active_storage/service/disk_service.rb:195` — `folder_for(key)`：`[key[0..1], key[2..3]].join("/")`
   - `activestorage/lib/active_storage/service/s3_service.rb:83` — `url_for_direct_upload`：`presigned_url :put` + `content_length`/`content_md5`

6. 变体：digest、key 与三段管线 —— `variant`/`preview`/`representation` 三者最终都落到
   `process unless processed?`：`processed?` 在 `Variant` 里只是 `service.exist?(key)`，
   在 `VariantWithRecord` 里则是"能不能按 `variation_digest` 找到记录"。key 的构成是
   `"variants/#{blob.key}/#{SHA256(variation.key)}"`，而 `variation.key` 本身是 verifier 签过的
   `purpose: :variation` 消息——所以 URL 里的 `variation_key` 可以安全地当参数收，验不过就 404；
   `variation.digest` 则是 `SHA1.base64digest(Marshal.dump(transformations))`，专门给
   `variant_records.variation_digest` 做唯一索引，两者不是同一个东西，别混。
   处理链是三段而不是一段：Analyzer 把非图片 blob 的元数据补出来（`identified` 之外），
   Previewer 把视频/PDF 变成一张图（基类 `preview` 只 `raise NotImplementedError`，子类负责用 `draw` 调 ffmpeg/
   mupdf 落成 tempfile），Transformer 才真正改像素
   （`ImageProcessingTransformer#process` 校验方法名与参数后交给 `image_processing`）。
   `Variation#transform` 在这一层套了 `transform.active_storage` 事件，所以数"一次变体处理跑了几次 ImageMagick"
   只能靠订阅这个事件，不能靠 `service.upload` 的次数。（[已发布：变体的 key 与 processed?](/posts/activestorage-variants/)）
   - `activestorage/app/models/active_storage/variant.rb:67` — `def processed`：`process unless processed?`
   - `activestorage/app/models/active_storage/variant.rb:73` — `key`：`variants/<blob.key>/<SHA256(variation.key)>`
   - `activestorage/app/models/active_storage/variation.rb:79` — `digest`：`SHA1.base64digest Marshal.dump(transformations)`
   - `activestorage/lib/active_storage/transformers/image_processing_transformer.rb:19` — `process(file, format:)`：真正的像素操作入口

7. 路由与清理：`/rails/active_storage/*` 背后是谁 —— 路由表不在宿主应用里，而在 gem 自己的 `config/routes.rb`，
   由 `ActiveStorage::Engine` 初始化时设好 `routes_prefix`（默认 `/rails/active_storage`）并调 `draw_routes`
   （`config.active_storage.draw_routes = false` 可以整段关掉）。表里其实只有 9 条：blobs 的 redirect/proxy/无前缀 redirect、
   representations 的 redirect/proxy/无前缀 redirect、disk 的 show/update、以及 `POST /direct_uploads`。两组控制器都是"验签 → 换 URL"：
   `SetBlob#set_blob` 用 `find_signed!(params[:signed_blob_id] || params[:signed_id])` 拿 blob，
   `Representations::BaseController#set_representation` 再 `@blob.representation(params[:variation_key]).processed`，
   任何 `InvalidSignature` 都直接 `head :not_found`。所以"永久链接"是永久的**签名**，不是永久的**存储 URL**：
   redirect controller 每次都现签一个短命 service URL 再 302。
   清理有两条正交的线：blob 侧 `purge` 先 `destroy` 记录再删文件（`rescue ActiveRecord::InvalidForeignKey`，
   所以还挂着附件时不会炸），`purge_later` 只是排一个 `PurgeJob`；attachment 侧则靠
   `after_destroy_commit :purge_dependent_blob_later`，它读第 2 章那条反射里的 `dependent` 选项——
   默认 `:purge_later`，改成 `dependent: :destroy` 就只删附件留 blob。镜像同理：
   `mirror_later` 只在 service 响应 `mirror_later` 时才动手，`MirrorService#mirror` 会先跳过已经存在的目标，
   再把剩下的 `upload` 并发跑掉并统一 `value!`。（[已发布：路由与清理](/posts/activestorage-routes-cleanup/)）
   - `activestorage/lib/active_storage/engine.rb:124` — `ActiveStorage.routes_prefix = app.config.active_storage.routes_prefix || "/rails/active_storage"`
   - `activestorage/config/routes.rb:5` — `get "/blobs/redirect/:signed_id/*filename" => "active_storage/blobs/redirect#show"`
   - `activestorage/app/controllers/active_storage/representations/base_controller.rb:13` — `set_representation`：`@blob.representation(params[:variation_key]).processed`
   - `activestorage/app/models/active_storage/blob.rb:335` — `def purge`：`destroy` 之后才 `delete`，并吞掉 `InvalidForeignKey`
   - `activestorage/lib/active_storage/service/mirror_service.rb:66` — `def mirror(key, checksum:)`：跳过已有、其余并发上传

## 阅读顺序

**1 与 2 必须连着读，而且 2 先于 3**：第 1 章给数据形状，第 2 章给"方法从哪来"。跳过反射直接看上传流程，
`attachment_changes`、`after_commit` 的 `upload`、`dependent` 的反查会同时失去落点——那三处都只认反射里的名字与选项。
**3 是第 4 章的前置**：直传只是把 `unfurl` 拆成"客户端算 checksum、服务端 `create!`"，不理解 `upload_without_unfurling`
就分不清"库里有行"和"service 上有文件"这两个状态。

**5 相对独立，但建议放在 4 之后**：`url_for_direct_upload` 的签名语义（`purpose` 与 `expires_in`）在控制器那侧看不出来，
必须下到 Service 实现里才明白为什么 token 会过期。**6 放在 5 后面读**：变体的两套摘要（`variation.key` 的签名 vs
`variation.digest` 的 SHA1）都建立在 Service 的 `key`/`exist?` 语义上，先读会以为是重复设计。
**7 最后读**：它是前六章的汇合点——路由验证第 4 章的签名、`purge` 消费第 2 章的 `dependent`、镜像消费第 5 章的 Service 接口。

读第 2 章时就可以跑下面这段自检，输出应该和文中的描述逐条对上
（`reflect_on_attachment` 返回的 `options` 里就是 `has_one_attached` 收到的关键字）：

```ruby
# bin/rails runner
refl = User.reflect_on_attachment(:avatar)
p refl.class            # ActiveStorage::Reflection::HasOneAttachedReflection
p refl.macro            # :has_one_attached
p refl.options          # {dependent: :purge_later, service_name: nil}

user = User.create!(avatar: File.open("tmp/a.png"))
p user.avatar.attached?                              # true
p user.avatar.attachment.class                       # ActiveStorage::Attachment
p user.avatar.blob.service.class                     # ActiveStorage::Service::DiskService
p user.avatar.blob.service.send(:path_for, user.avatar.blob.key)  # root/<k0k1>/<k2k3>/<key>
p user.avatar.variant(resize_to_limit: [100, 100]).key            # variants/<key>/<sha256>
```

`path_for` 打出来的两级目录对不上，说明第 5 章的 `folder_for` 还没读；
`variant.key` 里出现的是 `variation.key`（签名串）而不是 `variation.digest`（SHA1），两者混淆的话第 6 章会整段读错。

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（Rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `activestorage/app/models/active_storage/blob.rb` | L22、L60、L94、L183、L242、L269、L276、L335 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/app/models/active_storage/blob.rb#L22) |
| `activestorage/app/models/active_storage/attachment.rb` | L25、L36、L154 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/app/models/active_storage/attachment.rb#L25) |
| `activestorage/app/models/active_storage/variant_record.rb` | L5 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/app/models/active_storage/variant_record.rb#L5) |
| `activestorage/lib/active_storage/attached/model.rb` | L108、L128、L150 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/lib/active_storage/attached/model.rb#L108) |
| `activestorage/app/controllers/active_storage/direct_uploads_controller.rb` | L7 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/app/controllers/active_storage/direct_uploads_controller.rb#L7) |
| `activestorage/lib/active_storage/service/disk_service.rb` | L86、L195 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/lib/active_storage/service/disk_service.rb#L86) |
| `activestorage/lib/active_storage/service.rb` | L71 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/lib/active_storage/service.rb#L71) |
| `activestorage/lib/active_storage/service/registry.rb` | L10 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/lib/active_storage/service/registry.rb#L10) |
| `activestorage/lib/active_storage/service/s3_service.rb` | L83 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/lib/active_storage/service/s3_service.rb#L83) |
| `activestorage/app/models/active_storage/variant.rb` | L67、L73 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/app/models/active_storage/variant.rb#L67) |
| `activestorage/app/models/active_storage/variation.rb` | L79 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/app/models/active_storage/variation.rb#L79) |
| `activestorage/lib/active_storage/transformers/image_processing_transformer.rb` | L19 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/lib/active_storage/transformers/image_processing_transformer.rb#L19) |
| `activestorage/lib/active_storage/engine.rb` | L124 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/lib/active_storage/engine.rb#L124) |
| `activestorage/config/routes.rb` | L5 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/config/routes.rb#L5) |
| `activestorage/app/controllers/active_storage/representations/base_controller.rb` | L13 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/app/controllers/active_storage/representations/base_controller.rb#L13) |
| `activestorage/lib/active_storage/service/mirror_service.rb` | L66 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/lib/active_storage/service/mirror_service.rb#L66) |

<!-- source-index:end -->
