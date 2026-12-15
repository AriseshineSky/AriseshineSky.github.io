---
title: "编辑器集成：figure 与 action-text-attachment 的互转"
date: 2026-12-14 18:05:00 -0600
categories: [rails, internals]
tags: [rails, actiontext, trix, trix-attachment, figure, editor, canonicalize]
description: >-
  浏览器里的 Trix 提交 <figure data-trix-attachment>，服务端存的是 <action-text-attachment>。
  两者之间的翻译由 TrixAttachment（属性层）与 canonicalize（节点层）分担，方向不对称。
---

> 素材：`actiontext` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[Content 的壳](/posts/actiontext-content/)（canonicalize）、[附件替换](/posts/actiontext-attachment-resolution/)（sgid 解析）、[渲染边界](/posts/actiontext-rendering-sanitize/)（`to_trix_html`）。

富文本的"附件"在两个世界里形态不同：**编辑器里是 `<figure>`**（Trix 的富媒体节点），**数据库里是 `<action-text-attachment>`**。
理解这对映射，才能解释"为什么保存后 figure 变成了另一个标签"以及"为什么自定义属性会丢"。

## TL;DR

- 编辑器提交的是 `<figure data-trix-attachment="{...}" data-trix-attributes="{...}">`。
- 服务端 `Content` 构造时 canonicalize：`Attachment.fragment_by_canonicalizing_attachments` 把 figure 归一成 `action-text-attachment`。
- `TrixAttachment` 是**属性层**的翻译器：`from_attributes`（`:21`）把哈希变成节点，`attributes`/`to_html`（`:57`/`:61`）反向读回。
- 属性要经过三步处理：`transform_attribute_keys`（驼峰化）、`typecast_attribute_values`（类型转换）、再拆成 `data-trix-attachment` 与 `data-trix-attributes` 两份 JSON。
- 反向（服务端 → 编辑器）由 `RichText#to_trix_html` 负责，它内部走 `fragment_by_converting_trix_attachments` + `fragment_by_minifying_attachments`（`actiontext/lib/action_text/attachment.rb:28`）。
- 所以**两个方向的转换不是同一段代码**：一个是"编辑格式 → 存储格式"，另一个是"存储格式 → 编辑格式"。

<details markdown="1">
<summary>English</summary>

Trix submits `<figure data-trix-attachment>` nodes; canonicalisation turns them into `action-text-attachment` for storage, and `TrixAttachment` handles the attribute layer in both directions (key camelisation, typecasting, and splitting into the two data attributes). The reverse direction is `to_trix_html`, which converts and minifies attachments.

</details>

## 一、属性层：TrixAttachment

```ruby
# actiontext/lib/action_text/trix_attachment.rb:21-33
def from_attributes(attributes)
  attributes = process_attributes(attributes)

  trix_attachment_attributes = attributes.except(*COMPOSED_ATTRIBUTES)
  trix_attributes = attributes.slice(*COMPOSED_ATTRIBUTES)

  node = ActionText::HtmlConversion.create_element(TAG_NAME)
  node["data-trix-attachment"] = JSON.generate(trix_attachment_attributes)
  node["data-trix-attributes"] = JSON.generate(trix_attributes) if trix_attributes.any?

  new(node)
end
```

源码：`actiontext/lib/action_text/trix_attachment.rb:21-33`。

三步处理（`:35-48`）：

| 步骤 | 作用 | 例子 |
| --- | --- | --- |
| `transform_attribute_keys` | `underscore.camelize(:lower)` | `content_type` → `contentType` |
| `typecast_attribute_values` | 按类型表转换 | 字符串型 `width` → 整数 |
| 拆分 | 普通属性 vs `COMPOSED_ATTRIBUTES` | `caption` 属于后者 |

这样做的原因：Trix 的 JSON 约定是**驼峰键**，而 Rails 侧习惯下划线；`caption` 这类"组合属性"要单独放一层，
才能在编辑器里作为可编辑文本而不是附件元数据显示。

<details markdown="1">
<summary>English</summary>

Keys are camelised, values typecast, and composed attributes (like caption) split into a second data attribute so the editor treats them as editable text.

</details>

## 二、节点层：canonicalize 的方向

```ruby
# actiontext/lib/action_text/attachment.rb:26-30（canonicalize 的入口）
fragment_by_minifying_attachments(fragment_by_converting_trix_attachments(content))
```

源码：`actiontext/lib/action_text/attachment.rb:26-30`。

两个方法名说明了方向：

| 方法 | 从 | 到 |
| --- | --- | --- |
| `fragment_by_converting_trix_attachments` | Trix 的 `<figure>` | `action-text-attachment` |
| `fragment_by_minifying_attachments` | 展开的属性节点 | 精简形式（只留 sgid 等必要属性） |

所以"保存后标签变了"是**预期行为**：数据库里存的是规范化、最小化的形式，而不是编辑器提交的原样 HTML。
好处是存储稳定（同样的附件永远同样形状），代价是**自定义属性可能被裁掉**——需要保留的就放在 `data-trix-attributes` 里。

<details markdown="1">
<summary>English</summary>

Canonicalisation converts figure nodes into attachment nodes and then minimises their attributes, so stored HTML is stable but custom attributes can be trimmed unless they live in the right data attribute.

</details>

## 三、反向：to_trix_html

```ruby
# actiontext/app/models/action_text/rich_text.rb
# （to_trix_html 由 RichText 提供，供 rich_textarea_tag 使用）
```

[渲染那篇](/posts/actiontext-rendering-sanitize/)里提过：`rich_textarea_tag` 用 `value.try(:to_trix_html)` 作为初始内容。
它把 `action-text-attachment` 转回 `<figure data-trix-attachment>`，并附带附件 URL 等编辑器需要的属性。

注意它**不是** `to_s`（渲染+布局），也不是 `to_html`（原样片段），而是**第三种序列化**：

| 方法 | 输出目标 |
| --- | --- |
| `to_html` | 原样片段（比较、`as_json`） |
| `to_s` | 页面展示（partial + layout + sanitize） |
| `to_trix_html` | 编辑器初始值（figure + data 属性） |

三种输出并存，是"同一份内容、三种消费方"的直接体现。

<details markdown="1">
<summary>English</summary>

`to_trix_html` is a third serialisation for the editor's initial value, distinct from the raw fragment (`to_html`) and the rendered page output (`to_s`).

</details>

## 四、验证

```ruby
# trix_probe.rb —— bin/rails runner
trix = ActionText::TrixAttachment.from_attributes(
  "content_type" => "image/png", "filename" => "a.png", "filesize" => 100, "width" => 10, "height" => 10, "sgid" => "x"
)
puts trix.node["data-trix-attachment"]     # 驼峰键的 JSON
puts trix.node.name                        # "figure"

# 规范化：figure → action-text-attachment
html = %(<figure data-trix-attachment='{"sgid":"abc"}'></figure>)
c = ActionText::Content.new(%(<div>#{html}</div>))
puts c.to_html.include?("action-text-attachment")   # true
puts c.to_html.include?("<figure")                  # false（已被转换）
```

第二段是方向性的证据：**提交 figure，落库 attachment 节点**。

<details markdown="1">
<summary>English</summary>

The probe shows the camelised data attribute and that canonicalisation rewrites figure nodes into attachment nodes.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 自定义属性保存后丢失 | 被 minimize 裁掉 | 放 `data-trix-attributes`，或改 canonicalize |
| 编辑器打不开历史内容 | `to_trix_html` 缺属性 | 检查附件是否可解析（sgid） |
| 附件在编辑器里显示为纯文本 | 缺 `data-trix-attachment` | 用 `TrixAttachment.from_attributes` 生成 |
| 保存的 HTML 与提交的不同 | canonicalize 的正常行为 | 预期；比对请在 fixture 上做 |
| 三种输出混用导致样式问题 | `to_s` 被当编辑器值 | 编辑器用 `to_trix_html` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Custom attributes disappear | Minimisation | Use the composed data attribute |
| Editor won't load old content | Missing trix attributes | Check sgid resolution |
| Attachment renders as text | No `data-trix-attachment` | Build via `from_attributes` |
| Stored HTML differs from input | Canonicalisation | Expected |
| Styling issues | `to_s` used for the editor | Use `to_trix_html` |

</details>

## 参考

- `actiontext` 8.1.3：`lib/action_text/trix_attachment.rb`（`from_attributes`、`attributes`、`to_html`）、`lib/action_text/attachment.rb`（`fragment_by_converting_trix_attachments`、`fragment_by_minifying_attachments`）、`app/models/action_text/rich_text.rb`（`to_trix_html`）。
- [Content 的壳](/posts/actiontext-content/) · [渲染与 sanitize](/posts/actiontext-rendering-sanitize/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actiontext/lib/action_text/attachment.rb` | L26-L30 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/lib/action_text/attachment.rb#L26-L30) |
| `actiontext/lib/action_text/attachment.rb` | L28 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/lib/action_text/attachment.rb#L28) |
| `actiontext/lib/action_text/trix_attachment.rb` | L21-L33 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/lib/action_text/trix_attachment.rb#L21-L33) |

<!-- source-index:end -->
