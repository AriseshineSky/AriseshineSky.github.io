---
title: "纯文本转换：自底向上 reduce，按节点名分派"
date: 2026-12-14 17:45:00 -0600
categories: [rails, internals]
tags: [rails, actiontext, plain-text, nokogiri, bottom-up-reducer, conversion, sanitize]
description: >-
  PlainTextConversion 用 BottomUpReducer 自底向上归约：每个节点按名字找 plain_text_for_<name>_node，找不到就
  拼接子节点。script/style 被显式清空，所以"富文本转纯文本"是不可逆的单向转换。
---

> 素材：`actiontext` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[Content 的壳](/posts/actiontext-content/)（fragment 与查询）、[渲染与 sanitize](/posts/actiontext-rendering-sanitize/)（输出侧）。

搜索索引、通知摘要、纯文本邮件——都需要把富文本变成字符串。Rails 的做法是一段很少被读的代码：
**自底向上归约 + 节点名分派**。它同时解释了"为什么 `<br>` 变成换行"和"为什么有些节点直接消失"。

## TL;DR

- 入口 `PlainTextConversion.node_to_plain_text(node)`：`BottomUpReducer#reduce` 归约，再 `remove_trailing_newlines`。
- 每个节点用 `plain_text_for_#{node.name}_node` 找处理方法（例如 `plain_text_for_br_node`）。
- 找不到处理方法 → 默认行为是**拼接子节点值**（`plain_text_for_child_values`）。
- `script` / `style` 被 alias 成 `plain_text_for_unsupported_node`，返回 `""`——**显式丢弃**。
- 块级元素（`div`/`p`/`li` 等）在 `plain_text_for_block` 里加换行边界。
- 整个转换是**单向**的：没有 `plain text → HTML` 的反向实现，因为信息已经丢了。

<details markdown="1">
<summary>English</summary>

`node_to_plain_text` reduces the tree bottom-up, dispatching per node name to `plain_text_for_<name>_node`, falling back to joining children; `script` and `style` map to an unsupported handler returning an empty string, and block elements add line boundaries. The conversion is one-way by construction.

</details>

## 一、自底向上归约

```ruby
# actiontext/lib/action_text/plain_text_conversion.rb:8-13
def node_to_plain_text(node)
  BottomUpReducer.new(node).reduce do |n, child_values|
    plain_text_for_node(n, child_values)
  end.then(&method(:remove_trailing_newlines))
end
```

源码：`actiontext/lib/action_text/plain_text_conversion.rb:8-13`。

`BottomUpReducer` 的语义：**先归约所有子节点，再归约父节点**。所以父节点拿到的是"已转好的子串数组"，
它只负责"这些子串怎么拼"。

对比常见做法（递归 + 全局 buffer）：自底向上让每个节点的转换**无副作用**，不依赖遍历状态，于是容易测试、也容易组合。

```ruby
# :15-24
def plain_text_for_node(node, child_values)
  if respond_to?(plain_text_method_for_node(node), true)
    send(plain_text_method_for_node(node), node, child_values)
  else
    plain_text_for_child_values(child_values)
  end
end

def plain_text_method_for_node(node)
  :"plain_text_for_#{node.name}_node"
end
```

源码：`actiontext/lib/action_text/plain_text_conversion.rb:15-24`。

## 二、按名字分派

| 节点 | 处理方法 | 结果 |
| --- | --- | --- |
| 未知/行内 | `plain_text_for_child_values` | `child_values.join` |
| `br` | `plain_text_for_br_node` | `"\n"` |
| 块级（`div`/`p`/`li`…） | `plain_text_for_block` | 子串 + 换行边界 |
| `img` | 有专门方法（alt 或丢弃） | 视实现 |
| `script` / `style` | **unsupported** | `""` |

`script`/`style` 的处理是显式 alias：

```ruby
# :31-34
def plain_text_for_unsupported_node(node, _child_values)
  ""
end

%i[ script style].each do |element|
  alias_method :"plain_text_for_#{element}_node", :plain_text_for_unsupported_node
end
```

源码：`actiontext/lib/action_text/plain_text_conversion.rb:31-34`。

这两行是安全边界的延伸：**转换成纯文本时，脚本内容不会泄漏到摘要里**（而 `to_html` 只是原样输出、`to_s` 靠 sanitizer）。

<details markdown="1">
<summary>English</summary>

Unknown and inline nodes join their children, `br` becomes a newline, block elements add boundaries, and `script`/`style` are explicitly mapped to an unsupported handler returning empty — so script contents never leak into summaries.

</details>

## 三、为什么不提供反向转换

`HtmlConversion` 只有 `node_to_html`（`html_conversion.rb`）与 `fragment_for_html`，没有"plain → rich"。
原因是**信息不可逆**：

- 段落的语义（`<p>` vs `<div>`）在纯文本里都变成换行；
- 内联样式、链接目标全部丢失；
- 附件在纯文本里只剩 `alt` 或占位。

所以需要"富文本的纯文本视图"时，正确做法是**每次从 HTML 现算**（`to_plain_text`），而不是先存纯文本再试图还原。

一个实用推论：做全文搜索时，索引 `to_plain_text` 而不是 `to_s`；但**高亮**要回到 HTML 上做（或对纯文本做二次匹配），因为两者结构不同。

<details markdown="1">
<summary>English</summary>

There is no inverse conversion because block semantics, links and attachments are lost; compute `to_plain_text` from HTML each time, index the plain text for search but highlight against the HTML.

</details>

## 四、验证

```ruby
# plain_text_probe.rb —— bin/rails runner
c = ActionText::Content.new("<div>a<br>b<script>alert(1)</script><p>c</p></div>")
puts c.to_plain_text.inspect

# 对比：to_html 保留脚本
puts c.to_html.include?("<script>")          # true
puts c.to_s.include?("<script>")             # false（渲染时 sanitize）

# 自定义节点
c2 = ActionText::Content.new('<action-text-attachment sgid="x"></action-text-attachment>')
puts c2.to_plain_text.inspect                # 通常是空串或占位
```

第一行输出能看到换行与"脚本消失"；最后一行说明附件在纯文本里几乎不留痕迹。

<details markdown="1">
<summary>English</summary>

The probe shows newlines, the removed script, the contrast with `to_html`/`to_s`, and that attachments leave almost nothing in plain text.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 搜索里出现 `<div>` | 索引了 `to_html`/`to_s` | 索引 `to_plain_text` |
| 摘要里出现脚本内容 | 用了自定义转换 | 走 `PlainTextConversion` |
| 段落粘连成一行 | 只处理了 `br` | 用内置转换（含块级边界） |
| 想从纯文本恢复富文本 | 不可逆 | 存 HTML，展示时再转 |
| 附件在纯文本里是空的 | 附件无文本表示 | 自定义 `plain_text_for_...` 或在索引侧补 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Markup in search results | Indexed `to_html`/`to_s` | Index `to_plain_text` |
| Script text in summaries | Custom conversion | Use `PlainTextConversion` |
| Paragraphs merged | Only `br` handled | Use the built-in conversion |
| Want plain → rich | Irreversible | Store HTML, convert on display |
| Attachments vanish | No text representation | Custom handler or index-time supplement |

</details>

## 参考

- `actiontext` 8.1.3：`lib/action_text/plain_text_conversion.rb`（`node_to_plain_text`、`plain_text_for_node`、`plain_text_for_unsupported_node`）、`lib/action_text/html_conversion.rb`。
- [Content 的壳](/posts/actiontext-content/) · [渲染与 sanitize](/posts/actiontext-rendering-sanitize/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actiontext/lib/action_text/plain_text_conversion.rb` | L8-L13 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/lib/action_text/plain_text_conversion.rb#L8-L13) |
| `actiontext/lib/action_text/plain_text_conversion.rb` | L15-L24 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/lib/action_text/plain_text_conversion.rb#L15-L24) |
| `actiontext/lib/action_text/plain_text_conversion.rb` | L31-L34 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/lib/action_text/plain_text_conversion.rb#L31-L34) |

<!-- source-index:end -->
