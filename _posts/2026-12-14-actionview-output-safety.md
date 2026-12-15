---
title: "输出与安全：转义发生在编译产物里，raw 不是消毒"
date: 2026-12-14 12:40:00 -0600
categories: [rails, internals]
tags: [rails, actionview, xss, escaping, safe-buffer, output-buffer, erb]
description: >-
  ERB 把 <%= %> 编译成 @output_buffer.append=，把 <%== %> 编译成 safe_expr_append=——转义不是运行时判断，而是编译时就选好了方法。
  raw 只是 html_safe 的别名，它不消毒任何东西；html_safe 是一句"我保证安全"的承诺。
---

> 素材：`actionview` 8.1.3、`activesupport` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[模板怎么变成一个方法](/posts/actionview-template-compilation/)（这段代码就是编译产物）、[视图上下文](/posts/actionview-view-context/)（`output_buffer` 从哪来）。

XSS 在 Rails 里的根因通常只有一句话：**有人调了 `raw` 或 `html_safe`**。要理解为什么这一句会出问题，得先知道转义发生在哪一层——
不是运行时靠 `html_safe?` 判断，而是**编译期就决定了调用 `append=` 还是 `safe_expr_append=`**。

## TL;DR

- `<%= expr %>` 编译成 `@output_buffer.append=(expr)` → **会转义**；`<%== expr %>` 编译成 `.safe_expr_append=(expr)` → **不转义**。
- 模板里的字面文本编译成 `.safe_append='...'`——它本来就是模板作者写的 HTML，不需要转义。
- `OutputBuffer#<<`（即 `append=`）的逻辑是：`value.html_safe? ? value : ERB::Util.unwrapped_html_escape(value)`。
- `raw(x)` 等价于 `x.to_s.html_safe`：**它不是消毒，只是把"已安全"的标签贴上去**。
- `html_safe` 是承诺，不是检查——对用户输入调用它，等于关掉这条路线上所有的转义。
- `safe_join` 会对数组每个元素做同样的判断，是"拼 HTML 片段"的正确工具。

<details markdown="1">
<summary>English</summary>

`<%= %>` compiles to `append=`, which escapes; `<%== %>` compiles to `safe_expr_append=`, which does not; literal template text compiles to `safe_append=`, since it *is* HTML the author wrote. `append=` escapes anything not already `html_safe?`. `raw` is `to_s.html_safe` — a label, not a sanitiser — and calling `html_safe` on user input disables escaping for that value everywhere. `safe_join` applies the same per-element rule when composing markup.

</details>

## 一、编译期就选好了方法

```ruby
# actionview/lib/action_view/template/handlers/erb/erubi.rb:47-56
def add_expression(indicator, code)
  flush_newline_if_pending(src)

  with_buffer do
    if (indicator == "==") || @escape
      src << ".safe_expr_append="
    else
      src << ".append="
    end
```

源码：`actionview/lib/action_view/template/handlers/erb/erubi.rb:47-56`。

这段是 ERB 的 `add_expression`：**表达式输出用哪个方法，由 indicator 决定**。

| 模板写法 | 编译成 | 是否转义 |
| --- | --- | --- |
| `<%= user.name %>` | `.append=(...)` | ✅ |
| `<%== raw_html %>` | `.safe_expr_append=(...)` | ❌ |
| 字面 HTML（`<div>`） | `.safe_append='<div>'` | ❌（但它是作者写的） |

所以"Rails 自动转义"的真正含义是：**你写 `<%= %>` 时，编译器替你选了会转义的那个方法**。
一旦你写 `<%== %>`，或者把值 `html_safe` 之后再交给 `<%= %>`，这条保护就没了——后者更隐蔽，因为模板看起来完全正常。

<details markdown="1">
<summary>English</summary>

The choice happens in the compiler: `add_expression` emits `safe_expr_append=` for `<%== %>` (and when escaping is disabled) and `append=` otherwise; literal text uses `safe_append=`. So "Rails escapes automatically" really means the compiler picked the escaping method for you, and both `<%== %>` and pre-marking a value `html_safe` opt out of it.

</details>

## 二、OutputBuffer：转义的那一行

```ruby
# actionview/lib/action_view/buffers.rb:42-61
def <<(value)
  unless value.nil?
    value = value.to_s
    @raw_buffer << if value.html_safe?
      value
    else
      ERB::Util.unwrapped_html_escape(value)
    end
  end
  self
end
alias :concat :<<
alias :append= :<<

def safe_concat(value)
  @raw_buffer << value
  self
end
alias :safe_append= :safe_concat
```

源码：`actionview/lib/action_view/buffers.rb:42-61`。

三个方法、三种含义：

| 方法 | 行为 |
| --- | --- |
| `<<` / `append=` | 不安全的就转义 |
| `safe_append=` / `safe_concat` | 原样写入（字面模板文本用） |
| `safe_expr_append=` | 原样写入（`<%== %>` 用） |

注意 `value.html_safe?` 这个判断——**它是"要不要转义"的唯一依据**。所以 `html_safe` 的调用点就是安全边界：
往一个字符串上贴了这个标签，之后所有 `append=` 都会放行它。

<details markdown="1">
<summary>English</summary>

Three methods with three meanings: `append=` escapes unless the value is already safe, `safe_append=` writes as-is (literal template text), `safe_expr_append=` writes as-is for `<%== %>`. `html_safe?` is the only gate, which makes every `html_safe` call a security boundary.

</details>

## 三、raw、safe_join 与 SafeBuffer

```ruby
# actionview/lib/action_view/helpers/output_safety_helper.rb:18 / 33
def raw(stringish)
def safe_join(array, sep = $,)
```

源码：`actionview/lib/action_view/helpers/output_safety_helper.rb:18`。

```ruby
# activesupport/lib/active_support/core_ext/string/output_safety.rb:7 / 79 / 241
def html_safe?
def concat(value)
def html_safe
```

源码：`activesupport/lib/active_support/core_ext/string/output_safety.rb:7`。

三者的分工：

- **`raw`**：`stringish.to_s.html_safe`。它什么都不检查——名字里的 "raw" 容易被误读成"已经处理过"；
- **`safe_join`**：对数组每个元素按 `html_safe?` 决定是否转义，再拼起来。拼 HTML 片段应该用它，而不是 `array.join.html_safe`；
- **`SafeBuffer#concat`**（`activesupport/lib/active_support/core_ext/string/output_safety.rb:79`）：连 `String#concat` 都改成隐式转义插值参数，所以即使你拿的是 SafeBuffer，往里面拼用户输入也不会漏。

`html_safe`（`:241`）只是 `String#html_safe` 的实现：返回一个 `SafeBuffer`。**它不做任何消毒**（sanitize 是另一个 API，`sanitize` / `strip_tags`），
所以对用户输入调它等于主动关掉保护。

<details markdown="1">
<summary>English</summary>

`raw` is `to_s.html_safe` with no checks; `safe_join` escapes per element and is the right way to compose fragments; `SafeBuffer#concat` even escapes interpolated arguments. `html_safe` returns a `SafeBuffer` and performs no sanitisation — that is `sanitize`/`strip_tags` — so calling it on user input disables protection on purpose.

</details>

## 四、验证

```ruby
# safety_probe.rb —— bin/rails runner
view = ApplicationController.new.view_context
evil = %(<script>alert(1)</script>)

puts ActionView::OutputBuffer.new.tap { |b| b << evil }.to_s       # 转义
puts ActionView::OutputBuffer.new.tap { |b| b.safe_append= evil }.to_s  # 原样
puts view.raw(evil)                                                  # 原样（危险）
puts evil.html_safe?                                                 # false
puts view.raw(evil).html_safe?                                       # true
puts view.safe_join([evil, "<b>ok</b>".html_safe])                   # 第一个转义、第二个保留
```

关键三行：**`<<` 转义、`safe_append=` 原样、`raw` 把 `html_safe?` 变成 true**。

<details markdown="1">
<summary>English</summary>

The probe shows `<<` escaping, `safe_append=` writing raw, and `raw` flipping `html_safe?` to true, plus `safe_join` escaping per element.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 页面出现用户输入的 HTML | 用了 `raw` / `html_safe` / `<%== %>` | 去掉其中之一；需要富文本用 `sanitize` |
| 想渲染一段可信 HTML | 模板片段来自你自己 | 放进 partial，别 `html_safe` 拼字符串 |
| 拼接多个片段出错 | `join` 之后 `html_safe` | 用 `safe_join` |
| `sanitize` 还是漏 | 允许的标签/属性过宽 | 收紧 `tags:`/`attributes:` 白名单 |
| 测试没发现 XSS | 只测了正常输入 | 加一条带 `<script>` 的断言，检查输出里是 `&lt;script&gt;` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| User HTML appears on the page | `raw`, `html_safe`, or `<%== %>` | Remove the opt-out; use `sanitize` for rich text |
| Need to render trusted markup | It's your own template | Use a partial, not string concatenation |
| Joining fragments breaks escaping | `join` then `html_safe` | Use `safe_join` |
| `sanitize` still leaks | Tags/attributes allowlist too wide | Tighten it |
| Tests miss XSS | Only happy inputs | Assert that `<script>` becomes `&lt;script&gt;` |

</details>

## 参考

- `actionview` 8.1.3：`lib/action_view/template/handlers/erb/erubi.rb`（`add_expression`）、`lib/action_view/buffers.rb`（`<<`、`safe_append=`、`safe_expr_append=`）、`lib/action_view/helpers/output_safety_helper.rb`（`raw`、`safe_join`）。
- `activesupport` 8.1.3：`lib/active_support/core_ext/string/output_safety.rb`（`html_safe?`、`SafeBuffer#concat`、`html_safe`）。
- [模板怎么变成一个方法](/posts/actionview-template-compilation/) · [Action View 源码研究](/learning/rails-actionview/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actionview/lib/action_view/template/handlers/erb/erubi.rb` | L47-L56 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/template/handlers/erb/erubi.rb#L47-L56) |
| `actionview/lib/action_view/buffers.rb` | L42-L61 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/buffers.rb#L42-L61) |
| `actionview/lib/action_view/helpers/output_safety_helper.rb` | L18 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/helpers/output_safety_helper.rb#L18) |
| `activesupport/lib/active_support/core_ext/string/output_safety.rb` | L7 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/core_ext/string/output_safety.rb#L7) |
| `activesupport/lib/active_support/core_ext/string/output_safety.rb` | L79 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/core_ext/string/output_safety.rb#L79) |

<!-- source-index:end -->
