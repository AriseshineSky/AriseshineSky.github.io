---
title: "富文本的渲染边界：rich_textarea_tag 先 input 后 editor，sanitize 发生在渲染里"
date: 2026-12-14 16:40:00 -0600
categories: [rails, internals]
tags: [rails, actiontext, rendering, trix, sanitize, form-helper, direct-upload]
description: >-
  rich_textarea_tag 的输出顺序是 hidden input 在前、trix-editor 在后——因为提交的是 input，编辑器只是视图。
  而 sanitize 不在 to_s 里做，而在渲染 content partial 时由 sanitizer 完成。
---

> 素材：`actiontext` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[Content 的壳](/posts/actiontext-content/)（`to_html` 与 `to_s` 的分工）、[附件替换](/posts/actiontext-attachment-resolution/)（附件怎么渲染）。

富文本的"渲染"其实有两个方向：**编辑器（表单）**与**展示（正文）**。它们分别由 `rich_textarea_tag` 与
`Content#to_s`（走 partial 渲染）负责，而 sanitize 只发生在后者。

## TL;DR

- `rich_textarea_tag`（`actiontext/app/helpers/action_text/tag_helper.rb:36`）的输出是 **`input_tag + editor_tag`**：先 hidden input，再 `<trix-editor>`。
- 提交的是 **input**；`trix-editor` 只是可视化层，它通过 `options[:input]` 与 input 绑定（id 名形如 `trix_input_N`）。
- 它固定带两个 data 属性：`data-direct-upload-url`（`rails_direct_uploads_url`）与 `data-blob-url-template`（`:signed_id`/`:filename` 模板）——这就是 Trix 里拖拽上传能工作的原因。
- 展示侧：`Content#to_s` = `to_rendered_html_with_layout`（partial + layout），**sanitize 在这一步完成**；`to_html` 不做。
- 所以"我存进去的 HTML 被改了"通常发生在**输出**，不是输入。
- 表单里用 `form.rich_text_area :body` → 走 `ActionView::Helpers::Tags::ActionText`，最终仍调用同一个 `rich_textarea_tag`。

<details markdown="1">
<summary>English</summary>

`rich_textarea_tag` emits the hidden input first and the `<trix-editor>` second, because the input is what submits while the editor is the view; the editor binds to it via an id. It always carries `data-direct-upload-url` and `data-blob-url-template`, which is what makes drag-and-drop uploads work. On the display side, `to_s` renders through the content partial and layout, and sanitising happens there — `to_html` does not sanitise.

</details>

## 一、先 input 后 editor

```ruby
# actiontext/app/helpers/action_text/tag_helper.rb:36-51
def rich_textarea_tag(name, value = nil, options = {}, &block)
  value = capture(&block) if value.nil? && block_given?
  options = options.symbolize_keys
  form = options.delete(:form)

  options[:input] ||= "trix_input_#{ActionText::TagHelper.id += 1}"
  options[:class] ||= "trix-content"

  options[:data] ||= {}
  options[:data][:direct_upload_url] ||= main_app.rails_direct_uploads_url
  options[:data][:blob_url_template] ||= main_app.rails_service_blob_url(":signed_id", ":filename")

  editor_tag = content_tag("trix-editor", "", options)
  input_tag = hidden_field_tag(name, value.try(:to_trix_html) || value, id: options[:input], form: form)

  input_tag + editor_tag
end
```

源码：`actiontext/app/helpers/action_text/tag_helper.rb:36-51`。

四个要点：

1. **id 自增**（`TagHelper.id += 1`）：同一页面多个富文本编辑器不会撞 id；
2. **`value.try(:to_trix_html)`**：RichText 有专门的编辑器序列化（Trix 的 HTML 方言），**不是 `to_s`**；
3. **`data-*` 两个属性**是前端上传能力的开关（[直传协议](/posts/activestorage-direct-upload-protocol/)）；
4. **返回顺序 input 在前**：因为表单提交的是 input 的 value，编辑器只负责把内容同步回去。

如果你只想要"能提交的隐藏域"，可以用 `hidden_field` 自己写——但会失去 Trix 的初始内容与上传配置。

<details markdown="1">
<summary>English</summary>

Ids are unique per page, the value uses `to_trix_html` (Trix's dialect, not `to_s`), the two data attributes wire up direct uploads, and the input comes first because it is what submits.

</details>

## 二、展示侧：to_s 走渲染

```ruby
# actiontext/lib/action_text/content.rb:139-145 / :158-160
def to_html
  fragment.to_html
end

def to_rendered_html_with_layout
  render layout: "action_text/contents/content", partial: to_partial_path, formats: :html, locals: { content: self }
end

def to_s
  to_rendered_html_with_layout
end
```

源码：`actiontext/lib/action_text/content.rb:139-145`。

| 方法 | 做不做 sanitize | 用途 |
| --- | --- | --- |
| `to_html` | 不做（原样输出 fragment） | `as_json`、比较、存储以外的场景 |
| `to_s` | **做**（partial 里走 sanitizer） | 页面展示 |

所以"存进去的 `<script>` 会怎样"取决于你**怎么输出**：`<%= @post.body %>` 走 `to_s`（安全），
`<%= @post.body.to_html.html_safe %>` 就绕过了 sanitize。

这也是 `content.rb` 里那句注释的含义：`Content` 的 `to_s` 文档例子会剥掉 `onclick` 与 `<script>`——那不是 `to_s` 自己做的，是 partial 渲染时做的。

<details markdown="1">
<summary>English</summary>

`to_html` emits the fragment verbatim; `to_s` renders a partial, and the partial is where sanitising happens. Which one you print decides whether sanitising applies.

</details>

## 三、表单集成：`rich_text_area`

```ruby
# :59-72（Tags::ActionText）
def render(&block)
  options = @options.stringify_keys
  add_default_name_and_field(options)
  options["input"] ||= dom_id(object, [options["id"], :trix_input].compact.join("_")) if object
  html_tag = @template_object.rich_textarea_tag(options.delete("name"), options.fetch("value") { value }, options.except("value"), &block)
  error_wrapping(html_tag)
end
```

源码：`actiontext/app/helpers/action_text/tag_helper.rb:59-72`。

`form.rich_text_area :body` 的路径是：`Tags::ActionText#render` → 生成 name/id → `rich_textarea_tag` → `error_wrapping`（把校验错误包进 wrapper）。
所以它和普通字段一样参与 `form_with` 的命名、`errors` 的 `field_with_errors` 包装，只是多了一个编辑器。

<details markdown="1">
<summary>English</summary>

The form helper computes name/id, delegates to `rich_textarea_tag`, and wraps errors, so it behaves like any other field plus an editor.

</details>

## 四、验证

```ruby
# render_probe.rb —— bin/rails runner
view = ApplicationController.new.view_context
html = view.rich_textarea_tag("post[body]", "<div>hi</div>")
puts html.index("hidden") < html.index("trix-editor")   # true（input 在前）
puts html.include?("data-direct-upload-url")            # true
puts html.include?("trix_input_")                       # true

c = ActionText::Content.new("<div onclick='x()'>a<script>b</script></div>")
puts c.to_html.include?("onclick")                       # true（原样）
puts c.to_s.include?("onclick")                          # false（渲染时被 sanitize）
```

最后两行是本篇核心：**同一段内容，`to_html` 与 `to_s` 的安全语义完全不同**。

<details markdown="1">
<summary>English</summary>

The probe prints the tag order and data attributes, then contrasts `to_html` (keeps `onclick`) with `to_s` (sanitised during rendering).

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 编辑器里没有初始内容 | 传的是 `to_s` 而不是 `to_trix_html` | 交给 helper，别手写 input |
| 拖拽上传报错 | 缺 `data-direct-upload-url` | 用 `rich_textarea_tag` 的默认属性 |
| 页面出现 `<script>` | 用了 `to_html` + `html_safe` | 用 `to_s`（走 partial 渲染） |
| 多个编辑器互相串内容 | 手写了相同 `input` id | 让 helper 生成 id |
| 校验错误不显示 | 绕过了 `error_wrapping` | 用 `form.rich_text_area` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| No initial content in the editor | Passed `to_s` instead of `to_trix_html` | Let the helper build it |
| Drag-and-drop upload fails | Missing `data-direct-upload-url` | Use the helper's defaults |
| `<script>` appears on the page | `to_html` plus `html_safe` | Use `to_s` |
| Editors share content | Duplicate `input` ids | Let the helper assign ids |
| Validation errors not shown | Bypassed `error_wrapping` | Use `form.rich_text_area` |

</details>

## 参考

- `actiontext` 8.1.3：`app/helpers/action_text/tag_helper.rb`（`rich_textarea_tag`、`Tags::ActionText#render`）、`lib/action_text/content.rb`（`to_html`、`to_rendered_html_with_layout`、`to_s`）。
- [Content 的壳](/posts/actiontext-content/) · [直传协议](/posts/activestorage-direct-upload-protocol/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actiontext/app/helpers/action_text/tag_helper.rb` | L36 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/app/helpers/action_text/tag_helper.rb#L36) |
| `actiontext/app/helpers/action_text/tag_helper.rb` | L36-L51 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/app/helpers/action_text/tag_helper.rb#L36-L51) |
| `actiontext/app/helpers/action_text/tag_helper.rb` | L59-L72 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/app/helpers/action_text/tag_helper.rb#L59-L72) |
| `actiontext/lib/action_text/content.rb` | L139-L145 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/lib/action_text/content.rb#L139-L145) |

<!-- source-index:end -->
