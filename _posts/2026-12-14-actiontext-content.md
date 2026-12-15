---
title: "Action Text 的 Content：包在 Nokogiri 片段外面的一层壳"
date: 2026-12-14 16:25:00 -0600
categories: [rails, internals]
tags: [rails, actiontext, content, nokogiri, canonicalize, attachables, plain-text]
description: >-
  Content 不存 HTML 字符串，也不存节点，只存一个 Nokogiri fragment；initialize 时先把附件与画廊规范化为标准标签，
  之后 links / attachables / to_plain_text 都是在这个 fragment 上查询与遍历。
---

> 素材：`actiontext` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[富文本与 sgid](/posts/actiontext-rich-text/)（RichText 关联）、[模板编译](/posts/actionview-template-compilation/)（`to_s` 之后被谁使用）。

`post.body` 返回 `RichText`，但真正干活的是 `RichText#body` 里的 `ActionText::Content`。
它是个很薄的壳：**一个 Nokogiri fragment + 一组查询/转换方法**。薄到读一遍就能记住，但它的 `initialize` 有个关键动作。

## TL;DR

- `Content` 的唯一状态是 `@fragment`（`:27`），一个 `ActionText::Fragment`（Nokogiri 文档片）。
- `new(content, canonicalize: true)`（`:42-49`）：默认**先规范化**——把附件标签与画廊标签统一成标准形式，再 `wrap`。
- `canonicalize: false` 时直接 `Fragment.wrap(content)`——用于"不要动我的 HTML"的场景。
- 转换方法都委托给 fragment：`blank?`/`present?`/`html_safe` 走 `to_html`（`:26`），避免带上布局。
- `links`（`:56`）抽所有 `<a href>`；`attachables`（`:87`）按标签解析 sgid；`to_plain_text`（`:131`）走节点分派。
- `to_html`（`:139`）= **原始 fragment 输出**；`to_s`（`:158`）= **经 partial + layout 渲染并 sanitize 的结果**——两者不是同一层。

<details markdown="1">
<summary>English</summary>

`Content` holds one thing: a Nokogiri fragment. Its constructor canonicalizes attachments and galleries first (unless disabled), delegates `blank?`/`present?`/`html_safe` to `to_html`, and exposes `links`, `attachables`, `to_plain_text`, `to_html` and `to_s` as queries and conversions over that fragment.

</details>

## 一、只存一个 fragment

```ruby
# actiontext/lib/action_text/content.rb:24-27
class Content
  include Rendering, Serialization, ContentHelper

  attr_reader :fragment
```

源码：`actiontext/lib/action_text/content.rb:24-27`。

```ruby
# :42-49
def initialize(content = nil, options = {})
  options.with_defaults! canonicalize: true

  if options[:canonicalize]
    @fragment = self.class.fragment_by_canonicalizing_content(content)
  else
    @fragment = ActionText::Fragment.wrap(content)
  end
end
```

源码：`actiontext/lib/action_text/content.rb:42-49`。

三个要点：

1. **不是 String**：`to_s` 是"导出"，不是"内部表示"；
2. **不是节点数组**：`fragment` 是一个文档片对象，查询靠 `find_all`；
3. **`canonicalize` 默认开**：见下一节，这是它能正确处理附件的关键。

`delegate :blank?, :empty?, :html_safe, :present?, to: :to_html`（`:26`）——注意委托目标是 `to_html` 而不是 `to_s`，
注释里写明是为了"avoid including the layout"（`to_html` 走渲染器，`to_s` 直接返回字符串）。

<details markdown="1">
<summary>English</summary>

The state is a fragment, not a string. Predicates delegate to `to_html` rather than `to_s` so no layout is involved.

</details>

## 二、canonicalize：把附件标签统一

```ruby
# :33-39
def self.fragment_by_canonicalizing_content(content)
  fragment = ActionText::Attachment.fragment_by_canonicalizing_attachments(content)
  fragment = ActionText::AttachmentGallery.fragment_by_canonicalizing_attachment_galleries(fragment)
  fragment
end
```

源码：`actiontext/lib/action_text/content.rb:33-39`。

两层规范化：

| 步骤 | 处理 |
| --- | --- |
| `Attachment.fragment_by_canonicalizing_attachments` | 把 `<action-text-attachment>` 的变体统一（含旧格式兼容） |
| `AttachmentGallery.fragment_by_canonicalizing_attachment_galleries` | 把连续的附件节点包成画廊结构 |

为什么必须做：编辑器（Trix）与直接写 HTML 的路径产出的标签形状不同，**不规范化就会出现"同样的附件两种 DOM"**，
后续 `attachables` 与渲染会分叉。所以 `canonicalize` 是"输入归一化"的一步，不是可选优化。

<details markdown="1">
<summary>English</summary>

Attachments and galleries are normalised into their canonical shapes because the editor and hand-written HTML produce different markup; without it the same attachment has two DOM forms and later parsing diverges.

</details>

## 三、三个查询

```ruby
# :56 / :87 / :131
def links
def attachables
def to_plain_text
```

源码：`actiontext/lib/action_text/content.rb:56`。

| 方法 | 做什么 | 典型用途 |
| --- | --- | --- |
| `links` | `fragment.find_all("a[href]")` 去重 | 校验、外链统计 |
| `attachables` | 按 `sgid` 解析出对象 | 预加载附件、权限检查 |
| `to_plain_text` | 节点名 → 文本的递归分派 | 搜索索引、通知、摘要 |

`attachables` 是"解析而非查询"（[富文本那篇](/posts/actiontext-rich-text/)里强调过）：HTML 里每个附件标签都被解析一次，
失效的 sgid 直接跳过——所以正文看起来还在、附件列表却可能为空。

`to_plain_text` 的分派在 `PlainTextConversion` 里：`br` → `\n`、块级元素之间加空行、图片等非文本节点用 alt 或直接丢弃。
它是**单向、不可逆**的——纯文本不能还原回富文本。

<details markdown="1">
<summary>English</summary>

`links` queries anchors, `attachables` parses sgids into records (skipping invalid ones), and `to_plain_text` dispatches per node name, one-way and irreversible.

</details>

## 四、输出：to_html 与 to_s

```ruby
# :139 / :158
def to_html
def to_s
```

源码：`actiontext/lib/action_text/content.rb:139-141`、`actiontext/lib/action_text/content.rb:158-160`。

| 方法 | 输出 | 何时用 |
| --- | --- | --- |
| `to_html` | fragment 的原始 HTML（不渲染 partial、不 sanitize） | `as_json`、比较 |
| `to_s` | 经 `action_text/contents/content` partial + layout **渲染并 sanitize** | 视图输出、`RichText#to_s` |

所以"`to_s` 是原始字符串"是错的：它的文档例子明确写着
`<div onclick='action()'>safe<script>unsafe</script></div>` → `<div>safeunsafe</div>`。
真正的原始输出是 `to_html`；`RichText` 的 `body` 列存的是编辑器的 `to_trix_html`
（[富文本那篇](/posts/actiontext-rich-text/)），也不是 `to_s`。

<details markdown="1">
<summary>English</summary>

`to_html` is the raw fragment output (no partial, no sanitising), while `to_s` renders through the content partial and layout, which is where sanitising happens.

</details>

## 五、验证

```ruby
# content_probe.rb —— bin/rails runner
html = '<div>hi <action-text-attachment sgid="abc"></action-text-attachment></div>'
c = ActionText::Content.new(html)

puts c.class                              # ActionText::Content
puts c.fragment.class                     # ActionText::Fragment
puts c.to_s[0, 40]
puts c.links.inspect                      # []
puts c.attachables.inspect                # []（sgid 无效被跳过）
puts c.to_plain_text                      # "hi"
puts c.blank?                             # false（委托 to_html）

# 关掉规范化
raw = ActionText::Content.new(html, canonicalize: false)
puts raw.to_s.include?("action-text-attachment")
```

对比最后两段：**规范化会重写标签，`canonicalize: false` 原样保留**。

<details markdown="1">
<summary>English</summary>

The probe inspects the fragment, shows invalid sgids being skipped, that predicates delegate to `to_html`, and the difference `canonicalize: false` makes.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 附件列表为空 | sgid 无效或被删 | 检查签名密钥与 blob |
| 同样的附件两种结构 | 绕过了规范化 | 别自己拼 HTML；用 `Content.new` 默认路径 |
| 搜索里出现标签 | 用了 `to_html`/`as_json` | 用 `to_plain_text` |
| `blank?` 对纯空白为 true | 委托 `to_html` | 符合预期；要判原始字符串用 `to_s.blank?` |
| 输出没 sanitize | 用了 `to_html` | 用 `to_s`（走 partial 渲染） |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Empty attachables | Invalid or deleted sgid | Check keys and blobs |
| Two DOM shapes for one attachment | Canonicalisation bypassed | Build through `Content.new` |
| Markup in search results | Used `to_s` | Use `to_plain_text` |
| `blank?` true for whitespace | Delegates to `to_html` | Expected |
| No layout when rendering | Used `to_s` | Use `to_html` |

</details>

## 参考

- `actiontext` 8.1.3：`lib/action_text/content.rb`（`initialize`、`fragment_by_canonicalizing_content`、`links`、`attachables`、`to_plain_text`、`to_html`、`to_s`）、`lib/action_text/plain_text_conversion.rb`。
- [富文本与 sgid](/posts/actiontext-rich-text/) · [Rails 源码地图](/learning/rails-source-map/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actiontext/lib/action_text/content.rb` | L24-L27 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/lib/action_text/content.rb#L24-L27) |
| `actiontext/lib/action_text/content.rb` | L33-L39 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/lib/action_text/content.rb#L33-L39) |
| `actiontext/lib/action_text/content.rb` | L42-L49 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/lib/action_text/content.rb#L42-L49) |
| `actiontext/lib/action_text/content.rb` | L56 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/lib/action_text/content.rb#L56) |
| `actiontext/lib/action_text/content.rb` | L139-L141 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/lib/action_text/content.rb#L139-L141) |
| `actiontext/lib/action_text/content.rb` | L158-L160 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/lib/action_text/content.rb#L158-L160) |

<!-- source-index:end -->
