---
title: Action Text 研究
icon: fas fa-edit
blurb: 富文本存成 HTML 后怎么还原成对象：has_rich_text 的反射、Content 的解析与 sanitize、附件如何从 blob 变成可渲染的 attachable、纯文本转换与加密存储。
order: 16
group: rails
---

Action Text 在 8.1.3 里 `lib` 加 `app` 一共 32 个 `.rb`、约 2000 行，比同门任何一个组件都小，
但它是 Rails 里唯一一处**同时压着 Nokogiri、GlobalID 与 Active Storage** 的代码：正文是 HTML 字符串，
引用附件的是一个签过名的字符串（`attachable_sgid`），文件本身在第三张表里。三个东西都是字符串，
所以"富文本"这个词容易让人以为有个结构化的文档模型——其实没有，只有一段 HTML 和几个约定好的标签名。

它真正做的事只有两件：**把一段 HTML 变成 `ActionText::Content`**，以及**把 `attachable_sgid` 换回对象**。
前者在 `Content#initialize` 里完成（`Fragment.wrap` 加两步规范化），全程只碰字符串与 Nokogiri 节点树；
后者在 `Content#attachables` 里完成（`Attachable.from_node` → `GlobalID::Locator.locate_signed`），
是一次签名校验加一次数据库查询。两者唯一的交汇点是 `ActionText::Attachment`：它同时握着 HTML 侧的
`node` 与对象侧的 `attachable`，`to_html` 用前者，`to_plain_text` 用后者。

因此读它的顺序应该是**先数据形状，再节点树，最后才是渲染与转换**：`has_rich_text` 决定了正文落在哪张表的哪一行
（一个属性一行，多态指向宿主），`Content`/`Fragment` 决定了这一行怎么被解析成节点树，附件、渲染、纯文本、
加密四章都只是在这棵树上做替换或在替换时多走一步。反过来从 Trix 的 JavaScript 入手，会看到一堆
`data-trix-attachment` 的 JSON，却不知道它们在服务端被翻译成了什么。

对照版本：**actiontext 8.1.3**（本机 `/home/sky/.rbenv/versions/3.3.8/lib/ruby/gems/3.3.0/gems/actiontext-8.1.3`，
Ruby 3.3.8）。与 Active Record 不同，它的模型（`RichText`、`EncryptedRichText`）、helper 与视图都在 `app/` 下，
只有 `Content`、`Fragment`、`Attachment`、`Attachable` 这些在 `lib/action_text/` 里；文中所有 `path:line`
都按该版本用 `sed -n 'LINEp'` 逐行核对过，路径前缀省略版本号：`actiontext/lib/...` 实际对应
`actiontext-8.1.3/lib/...`。另外两处容易白找：`engine.rb` 里 `require "action_text/trix"` 的 `action_text/trix.rb`
并不在本 gem 内，而在独立的 `action_text-trix` gem（本机 2.1.19）里；Trix 的适配代码在本 gem 内只剩
`app/assets/javascripts/actiontext.js` 与 `app/javascript/actiontext/` 下那两个模块。

## 分章

1. `has_rich_text`：一条 `has_one` 反射和一行记录 —— 它不建表也不建类型，只是用 `class_eval` 在宿主类上定义三个方法
   （`content` 的方法体是 `rich_text_content || build_rich_text_content`，所以读一个从未写过的属性拿到的是内存里
   新建的 `RichText`，不是 `nil`），然后声明一条 `has_one :"rich_text_content"`：scope 固定 `where(name: name)`、
   `as: :record` 走多态、`autosave: true` 保证保存宿主时顺带存正文、`dependent: :destroy` 负责清理。这条反射出现在
   `reflect_on_all_associations(:has_one)` 里（不是 `reflect_on_attachment`，那是 Active Storage 的表），
   `rich_text_association_names` 就是按 `rich_text_` 前缀从这张表里筛出来的，`with_all_rich_text` 与
   `with_rich_text_content_and_embeds` 两个 scope 只是把筛出来的名字交给 `includes`。
   `RichText` 侧关键的四行是：`serialize :body, coder: ActionText::Content`（正文进出库都过一次
   `Content.load`/`Content.dump`）、`belongs_to :record, polymorphic: true, touch: true`（与宿主唯一的外键关系）、
   `has_many_attached :embeds`、以及 `before_validation` 里从 `body.attachables.grep(ActiveStorage::Blob)` 回填 `embeds`——
   也就是说"正文里有哪些附件"不是另存的字段，而是每次校验前从 HTML 重新解析出来的。表只有三列实质内容：
   `name`、`body`、多态的 `record`，加一条 `[record_type, record_id, name]` 唯一索引，所以一个记录的同一个属性
   永远只有一行。`RichText` 与 `EncryptedRichText` 都继承自抽象的 `ActionText::Record`，而这张表没有 `type` 列，
   两个类查的是同一张表，区别只在模型类上有没有 `encrypts`。（[已发布：富文本与 sgid](/posts/actiontext-rich-text/)）
   - `actiontext/lib/action_text/attribute.rb:53` — `has_rich_text(name, encrypted:, strict_loading:, store_if_blank:)` 的入参表
   - `actiontext/lib/action_text/attribute.rb:86` — `has_one :"rich_text_#{name}", -> { where(name: name) }, ... as: :record, autosave: true`
   - `actiontext/app/models/action_text/rich_text.rb:39` — `serialize :body, coder: ActionText::Content`
   - `actiontext/app/models/action_text/rich_text.rb:57` — `before_validation` 里用 `body.attachables.grep(ActiveStorage::Blob)` 回填 `embeds`
   - 表结构在 `actiontext/db/migrate/20180528164100_create_action_text_tables.rb:13`：`[record_type, record_id, name]` 唯一索引

2. `Content`：包在 Nokogiri 文档片外面的一层壳 —— `Content` 自己不存 HTML，也不存节点，只存一个
   `ActionText::Fragment`（`attr_reader :fragment`），然后把 `Rendering`、`Serialization`、`ContentHelper`
   三个模块 include 进来：依次给 `render`、`load`/`dump`、sanitize 与附件渲染。构造是两步：
   `fragment_by_canonicalizing_content` 先做附件规范化（Trix 的 `<figure>` 换成 `<action-text-attachment>`，
   再清空其 `inner_html`），再做 gallery 规范化；`canonicalize: false` 时只 `Fragment.wrap`，适用于已经把节点树
   整理好的内部调用。`Fragment` 才是真正对着 Nokogiri 的那层：`find_all` 直接是 `source.css(selector)`，
   `replace` 先 `dup` 一份 source 再对每个命中的节点做替换（所以原 `Content` 不变），`to_html`/`to_plain_text`
   各自 memoize 一次结果。两个最容易被误读的方法是 `to_s` 与 `to_html`：`to_html` 只是 `fragment.to_html`，
   而 `to_s` 是 `to_rendered_html_with_layout`——先 `render layout: "action_text/contents/content"` 把正文套进
   `<div class="trix-content">`，再经过 sanitize 与附件渲染，所以 `to_s` 慢、`to_html` 快，两者输出也不同。
   `to_plain_text` 则是"先替换附件、再转纯文本"：`render_attachments(with_full_attributes: false)` 把每个附件节点
   换成它的纯文本表示，剩下的交给 `PlainTextConversion`。（[已发布：Action Text 的 Content](/posts/actiontext-content/)）
   - `actiontext/lib/action_text/content.rb:24` — `class Content` 与它 include 的三个模块
   - `actiontext/lib/action_text/content.rb:40` — `initialize`：`options.with_defaults! canonicalize: true` 的两条分支
   - `actiontext/lib/action_text/content.rb:132` — `to_plain_text`：`render_attachments(with_full_attributes: false, &:to_plain_text).fragment.to_plain_text`
   - `actiontext/lib/action_text/content.rb:158` — `to_s` 走 `to_rendered_html_with_layout`，不是 `to_html`
   - 节点操作在 `actiontext/lib/action_text/fragment.rb:41`（`replace` 先 `dup` 再 `css(selector).each`）

3. 附件替换：`sgid` 怎样变回对象 —— HTML 里的附件就是一个空标签
   `<action-text-attachment sgid="...">…</action-text-attachment>`（标签名是 `mattr_accessor`，可被
   `config.action_text.attachment_tag_name` 改掉）。`Content#attachments` 找出所有这种节点包成 `Attachment`，
   `#attachables` 则跳过 `Attachment` 直接对节点调 `Attachable.from_node`，并按 `@attachables ||=` memoize——
   所以同一个 `Content` 上第二次调 `attachables` 不会再去查库。`from_node` 是一条四级 fallback 链：
   先用 `sgid` 走 `GlobalID::Locator.locate_signed(..., for: "attachable")`，失败再试 `ContentAttachment`
   （`content-type` 匹配 `/html/`）、`RemoteImage`（`content-type` 匹配 `^image`），都不行才退化成
   `MissingAttachable`——它只解析 sgid 拿到类名，用来选 missing 的 partial，不查库。`attachable_sgid` 本身是
   `to_sgid(expires_in: nil, for: "attachable")`：永不过期、purpose 固定为 `attachable`，因此不能拿去当
   blob 的 signed_id 用；校验侧 `from_attachable_sgid` 把 `RecordNotFound` 吞成 `nil` 的是私有方法
   `attachable_from_sgid`，所以"附件被删了"表现为 missing 而不是 500。真正把节点写回去的是
   `render_attachments`：它 `fragment.replace(Attachment.tag_name)`，顺手把节点上的 `content` 属性 sanitize 一遍，
   block 的返回值决定替换成什么——渲染、纯文本、Trix HTML 三条路都复用这一个方法。（[已发布：附件替换的四级回退](/posts/actiontext-attachment-resolution/)）
   - `actiontext/lib/action_text/content.rb:87` — `attachables`：`attachment_nodes.map { |node| Attachable.from_node(node) }`
   - `actiontext/lib/action_text/attachable.rb:31` — `from_node` 的四级 fallback（sgid → ContentAttachment → RemoteImage → MissingAttachable）
   - `actiontext/lib/action_text/attachable.rb:79` — `attachable_sgid`：`to_sgid(expires_in: nil, for: LOCATOR_NAME)`
   - `actiontext/lib/action_text/attachable.rb:43` — `from_attachable_sgid`：`locate_signed` / `locate_many_signed`，取不到抛 `RecordNotFound`
   - 替换发生在 `actiontext/lib/action_text/content.rb:98`（`render_attachments` 里的 `fragment.replace`）

4. 渲染：hidden input 加 sanitize 边界 —— `rich_textarea_tag` 的输出顺序是**先 input 后 editor**：一个
   `<input type="hidden">` 带 `value.try(:to_trix_html)`，一个 `<trix-editor input="trix_input_N">` 指向它，
   默认 id 是 `trix_input_#{ActionText::TagHelper.id += 1}`（类级计数器，所以同一页多个编辑器不会撞 id），
   `data-direct-upload-url` / `data-blob-url-template` 两个 data 属性也在这里注入。读出来的方向：`RichText#to_s`
   会走 `Content#to_s` → `render layout: "action_text/contents/content"` → 落在 `app/views/action_text/contents/_content.html.erb`
   那一行 `<%= render_action_text_content(content) %>`，layout 文件本身只有一个 `<div class="trix-content">`。
   `render_action_text_content` 的顺序不能反：先 `render_action_text_attachments`（把每个附件节点换成对应 partial
   渲染出来的 `<figure>`，gallery 单独一轮）再 `sanitize_action_text_content`——也就是说附件 partial 的输出也要过
   sanitize。sanitize 的白名单在 `sanitizer_allowed_tags` / `sanitizer_allowed_attributes`：默认取
   `Rails::HTML4::Sanitizer.safe_list_sanitizer` 的名单，再**追加** `action-text-attachment`、`figure`、`figcaption`
   与 `Attachment::ATTRIBUTES` 全部属性名；`ActionText::ContentHelper.allowed_tags=` 与 `scrubber=` 是留给宿主收缩或
   放宽这个边界的入口；`config.action_text.sanitizer_vendor` 换的是 sanitizer 实现，而名单派生自
   `sanitizer.class`，所以换了 vendor 名单会跟着一起换。（[已发布：渲染边界与 sanitize](/posts/actiontext-rendering-sanitize/)）
   - `actiontext/app/helpers/action_text/tag_helper.rb:36` — `rich_textarea_tag(name, value = nil, options = {}, &block)`
   - `actiontext/app/helpers/action_text/tag_helper.rb:49` — `hidden_field_tag(name, value.try(:to_trix_html) || value, id: options[:input], form: form)`
   - `actiontext/app/helpers/action_text/content_helper.rb:14` — `render_action_text_content`：先渲染附件，再 `sanitize_action_text_content`
   - `actiontext/app/helpers/action_text/content_helper.rb:28` — `sanitize_action_text_content`：`sanitizer.sanitize(content.to_html, ...).html_safe`
   - 白名单追加在 `actiontext/app/helpers/action_text/content_helper.rb:68` 与 `:73`；视图只有一行，见 `actiontext/app/views/action_text/contents/_content.html.erb:1`

5. 纯文本与 HTML 转换：两条单向、不可逆的规则表 —— 两个模块都是"节点名 → 方法名"的分派：
   `PlainTextConversion#plain_text_for_node` 拼出 `:plain_text_for_#{node.name}_node`，`respond_to?` 命中就调，
   否则退化成 `child_values.join`；`HtmlConversion` 更薄，只有 `node_to_html`、`fragment_for_html`、`create_element` 三个函数。纯文本侧的实现是**自底向上**的：`BottomUpReducer` 先 DFS 出后序序列，
   再把每个节点的子节点结果喂给 `plain_text_for_*`，所以 `h1`/`p` 追加两个换行、`div` 一个、`br` 一个、
   `script`/`style` 直接返回空串、`blockquote` 在首尾各插一个弯引号、`li` 按父列表类型给 `1.` 或 `•` 并按嵌套深度
   缩进、`figcaption` 包成 `[...]`；最后统一 `chomp("")` 去掉尾部换行。差异的关键在于**转义方向**：
   `to_plain_text` 的结果是**未转义**的纯文本（文档注释里明写了 `"&lt;script&gt;"` 会变回 `<script>`，
   要渲染必须再 sanitize 一次），而 `to_html` 是经 `AS_HTML` 序列化的 HTML，标签与实体都保持 HTML 语义——
   一段带 `<script>` 的正文 `to_html` 会把 `<script>` 原样吐回来（`to_plain_text` 则直接把它删掉），
   两者都不做 sanitize，可执行内容的边界一律在上一章的 `content_helper.rb` 里。用 Fragment 直接验一下
   `"<h1>Hi</h1><div>a</div><ul><li>x</li><li>y</li><ol><li>z</li></ol></ul><blockquote>q</blockquote><figcaption>c</figcaption>"`，
   纯文本得到 `"Hi\n\na\n• x\n• y\n\n  1. z\n\n“q”\n\n[c]"`：`h1` 两个换行、`div` 一个换行、嵌套 `ol` 前面
   还多一个换行、嵌套 `li` 缩进两格、`blockquote` 包弯引号、`figcaption` 包方括号，而末尾的换行被 `chomp("")` 吃掉。（[已发布：纯文本转换](/posts/actiontext-plain-text-conversion/)）
   - `actiontext/lib/action_text/plain_text_conversion.rb:9` — `node_to_plain_text`：`BottomUpReducer` + `remove_trailing_newlines`
   - `actiontext/lib/action_text/plain_text_conversion.rb:40` — `plain_text_for_block`：`h1`/`p` 追加 `"\n\n"` 的那条规则
   - `actiontext/lib/action_text/plain_text_conversion.rb:82` — `plain_text_for_li_node`：bullet、缩进与行尾换行
   - `actiontext/lib/action_text/html_conversion.rb:9` — `node_to_html`：`save_with: Nokogiri::XML::Node::SaveOptions::AS_HTML`
   - 分派与 reducer 在 `actiontext/lib/action_text/plain_text_conversion.rb:17` 与 `:126`；`fragment_for_html` 在 `actiontext/lib/action_text/html_conversion.rb:13`

6. 加密富文本：同表、另一个模型类 —— `encrypts :body` 只有一行，但它挂在**模型类**上而不是属性声明上：
   `has_rich_text :content, encrypted: true` 做的事只是把 `has_one` 的 `class_name` 从 `ActionText::RichText`
   换成 `ActionText::EncryptedRichText`，其余三个方法、scope、表、唯一索引都不变。因为迁移里没有 `type` 列，
   `EncryptedRichText < RichText` 并不构成 STI 分流，两个类查同一张 `action_text_rich_texts`——读的时候要自己保证
   走对类。`ActionText::Encryption` 是被 `prepend` 到 `ActiveRecord::Base` 上的（引擎的 `action_text.attribute`
   initializer 里），它改写的是 `encrypt`/`decrypt` 两个实例方法：先 `transaction do super end`，再
   `encrypt_rich_texts if has_encrypted_rich_texts?`，而 `encryptable_rich_texts` 是"把 `rich_text_association_names`
   逐个 `send` 出去、`find_all` 出 `is_a?(ActionText::EncryptedRichText)` 的那些"——也就是说 `record.encrypt`
   会连正文一起加密，靠的是这条反射清单，不是遍历表。副作用值得先知道：`encrypts` 默认非确定性，
   所以加密后的 `body` 不能用 SQL 的 `LIKE`/`=` 检索，全文搜索只能落到宿主表的其他列或外部索引上。（[已发布：加密富文本](/posts/actiontext-encrypted-rich-text/)）
   - `actiontext/app/models/action_text/encrypted_rich_text.rb:6` — `class EncryptedRichText < RichText`，下一行只有 `encrypts :body`
   - `actiontext/lib/action_text/attribute.rb:85` — `rich_text_class_name = encrypted ? "ActionText::EncryptedRichText" : "ActionText::RichText"`
   - `actiontext/lib/action_text/encryption.rb:7` — `encrypt`：`transaction` 里先 `super`，再 `encrypt_rich_texts if has_encrypted_rich_texts?`
   - `actiontext/lib/action_text/encryption.rb:34` — `encryptable_rich_texts`：按 `rich_text_association_names` 逐个 `send` 再筛类型
   - `prepend` 发生在 `actiontext/lib/action_text/engine.rb:32`；`decrypt` 是同一文件的 `:14`

7. 编辑器集成：`figure` 与 `action-text-attachment` 的互转 —— 浏览器里的 Trix 提交的是 `<figure data-trix-attachment='{...}'>`，
   服务端存的是 `<action-text-attachment sgid="...">`，转换点只有一个：`Content` 构造时的 canonicalize 链
   （`fragment_by_canonicalizing_attachments` = 先 `fragment_by_converting_trix_attachments` 再
   `fragment_by_minifying_attachments`）。转换靠 `TrixAttachment`：`SELECTOR` 是 `[data-trix-attachment]`，
   属性表 `ATTRIBUTES` 是 camelCase（`contentType`、`filesize`、`previewable`……），而 `Attachment::ATTRIBUTES`
   是 dashed（`content-type`、`content`），两套名字之间的翻译就是"能不能 round-trip"的全部难点；
   `data-trix-attributes` 里单独放 `caption` 与 `presentation` 两个"组合属性"。回程是 `Content#to_trix_html`：
   把每个附件 `to_trix_attachment`（`Attachment` 的 `full_attributes` 加上渲染出来的 `content`）再序列化。
   表单提交这一侧，Action Text 只做两件事：输出 `<input type="hidden" name="...">` 与带
   `input="trix_input_N"` 的 `<trix-editor>`；hidden input 与编辑器状态的同步是 Trix 自己的行为，服务端只收到
   一段 HTML。文件上传则是 `actiontext.js` 里 `trix-attachment-add` 的处理：拿 `data-direct-upload-url` 直传，
   成功后 `resolve({ sgid: attributes.attachable_sgid, url: createBlobUrl(...) })` 交给 `attachment.setAttributes`，
   所以最终进 HTML 的 `sgid` 就是服务端 `attachable_sgid` 的原文，中间没有任何额外编码。（[已发布：编辑器集成](/posts/actiontext-editor-integration/)）
   - `actiontext/lib/action_text/trix_attachment.rb:8` — `SELECTOR = "[data-trix-attachment]"`
   - `actiontext/lib/action_text/trix_attachment.rb:11` — `ATTRIBUTES`（camelCase）与 `COMPOSED_ATTRIBUTES`
   - `actiontext/lib/action_text/attachments/trix_conversion.rb:13` — `fragment_by_converting_trix_attachments`：`Fragment.wrap(content).replace(TrixAttachment::SELECTOR)`
   - `actiontext/lib/action_text/content.rb:135` — `to_trix_html`：`render_attachments(&:to_trix_attachment).to_html`
   - canonicalize 的顺序在 `actiontext/lib/action_text/attachment.rb:27`；直传回调在 `actiontext/app/assets/javascripts/actiontext.js:922`

## 阅读顺序

**1 是入口**，不读它后面每一章都会缺一个上下文：`with_rich_text_content` 为什么能省 N+1、为什么读一个空属性
得到的是对象而不是 `nil`、为什么删宿主会连正文一起删，答案都在那一条 `has_one` 的选项里。**2 必须紧接 1**：
它是"一段字符串"与"一棵节点树"的分界，`to_s` 与 `to_html` 的区别不搞清楚，后面写任何实验都会得到
"为什么我拿到的 HTML 多了个 div"这类假 bug。

**3 与 4 是一对，但顺序不能反**：3 讲的是"节点里的 `sgid` 怎么变成对象"，4 讲的是"对象怎么被渲染回节点"，
先有 `attachable_sgid` 的生成与校验，才谈得上 partial 里 `attachment.attachable` 拿到什么。**5 相对独立**，
可以把 `PlainTextConversion` 单拎出来读，但它依赖 2 的 `Fragment`——`to_plain_text` 的入口是 `Content`，
真正的递归在 `BottomUpReducer`。**6 依赖 1**：不明白 `has_rich_text` 只是换了个 `class_name`，会以为加密正文
是另一张表。**7 最后读**，它同时用到 2（canonicalize）、3（sgid）与 4（`to_trix_html` 与 hidden input 的 id 约定），
是前面几章的一次汇合；而且它是唯一一章可以只靠读 JavaScript 验证的。

一条自检，`bin/rails runner` 里跑，输出应该和 1-3 章的说法逐条对上：

```ruby
class Message < ApplicationRecord
  has_rich_text :content
end

p Message.reflect_on_all_associations(:has_one).map(&:name)   # 包含 :rich_text_content
p Message.rich_text_association_names                          # [:rich_text_content]

html = %Q(<h1>Hi</h1><action-text-attachment sgid="#{ActiveStorage::Blob.first.attachable_sgid}"></action-text-attachment>)
content = ActionText::Content.new(html)
p content.class                        # ActionText::Content
p content.fragment.class               # ActionText::Fragment
p content.to_html                      # 附件节点被 minify 成空标签
p content.attachables.first.class      # ActiveStorage::Blob（一次 locate_signed）
p content.to_plain_text                # "Hi\n\n[文件名]"：h1 两个换行，附件那段是它的纯文本表示
p ActionText::Content.new("<h1>Hi</h1>").to_plain_text  # "Hi"：末尾换行被 chomp("") 去掉
p content.to_s.include?("trix-content")  # true：to_s 走了 layout
```

`reflect_on_all_associations` 里找不到 `rich_text_content`，说明 `has_rich_text` 的 `class_eval` 没生效
（多半是模型没加载）；`attachables` 拿到 `MissingAttachable` 而不是 `Blob`，回去看 3 里 `to_sgid` 的
`for: "attachable"` 是否被别的 purpose 覆盖了。

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（Rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `actiontext/lib/action_text/attribute.rb` | L53、L85、L86 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/lib/action_text/attribute.rb#L53) |
| `actiontext/app/models/action_text/rich_text.rb` | L39、L57 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/app/models/action_text/rich_text.rb#L39) |
| `actiontext/db/migrate/20180528164100_create_action_text_tables.rb` | L13 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/db/migrate/20180528164100_create_action_text_tables.rb#L13) |
| `actiontext/lib/action_text/content.rb` | L24、L40、L87、L98、L132、L135、L158 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/lib/action_text/content.rb#L24) |
| `actiontext/lib/action_text/fragment.rb` | L41 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/lib/action_text/fragment.rb#L41) |
| `actiontext/lib/action_text/attachable.rb` | L31、L43、L79 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/lib/action_text/attachable.rb#L31) |
| `actiontext/app/helpers/action_text/tag_helper.rb` | L36、L49 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/app/helpers/action_text/tag_helper.rb#L36) |
| `actiontext/app/helpers/action_text/content_helper.rb` | L14、L28、L68 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/app/helpers/action_text/content_helper.rb#L14) |
| `actiontext/lib/action_text/plain_text_conversion.rb` | L9、L17、L40、L82 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/lib/action_text/plain_text_conversion.rb#L9) |
| `actiontext/lib/action_text/html_conversion.rb` | L9、L13 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/lib/action_text/html_conversion.rb#L9) |
| `actiontext/app/models/action_text/encrypted_rich_text.rb` | L6 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/app/models/action_text/encrypted_rich_text.rb#L6) |
| `actiontext/lib/action_text/encryption.rb` | L7、L34 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/lib/action_text/encryption.rb#L7) |
| `actiontext/lib/action_text/engine.rb` | L32 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/lib/action_text/engine.rb#L32) |
| `actiontext/lib/action_text/trix_attachment.rb` | L8、L11 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/lib/action_text/trix_attachment.rb#L8) |
| `actiontext/lib/action_text/attachments/trix_conversion.rb` | L13 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/lib/action_text/attachments/trix_conversion.rb#L13) |
| `actiontext/lib/action_text/attachment.rb` | L27 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/lib/action_text/attachment.rb#L27) |

<!-- source-index:end -->
