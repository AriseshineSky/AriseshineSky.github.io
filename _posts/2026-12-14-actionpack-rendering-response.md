---
title: "render 的三层覆写：抽象层定协议，Metal 加检查，ActionView 接模板"
date: 2026-12-14 13:40:00 -0600
categories: [rails, internals]
tags: [rails, actionpack, rendering, implicit-render, double-render, response-body, controller]
description: >-
  render 在三个不同层各被覆写一次：AbstractController 负责归一化参数，ActionController::Metal 只加一条 DoubleRenderError 检查，
  ActionView::Rendering 把模板渲染接进来。没有 action、没有模板时，ImplicitRender 兜底成 default_render。
---

> 素材：`actionpack` 8.1.3、`actionview` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 相关：[从路由到 action](/posts/rails-route-to-action/)（process_action 覆盖链）、[模板编译](/posts/actionview-template-compilation/)（`render_to_body` 之后）。

`render` 是 Rails 里最典型的**模板方法模式**：同一个方法名，在三个层各覆写一次，每层只加一件事。
理解这条链，就能回答"为什么二次 render 报 DoubleRenderError""为什么没有 action 也能渲染同名模板"。

## TL;DR

- 抽象层 `AbstractController::Rendering#render`（`:26`）负责归一化：`_normalize_render`（`:114`）把 `render :show`、`render partial:`、`render json:` 统一成 options。
- `ActionController::Metal::Rendering#render`（`:171`）只多一行：**`raise DoubleRenderError if response_body`**。
- `ActionView::Rendering#render_to_body`（`:119`）才真正接模板：`_render_template` 用 `view_context` + `lookup_context` + `ActionView::Renderer`。
- `render_to_body`（metal `:191`）的兜底是 `super || _render_in_priorities(options) || " "`——空响应永远不会是 `nil`。
- 没有 action 方法时，`ImplicitRender#method_for_action`（`:56`）返回 `"default_render"`，于是同名模板会被渲染。
- `default_render` 的四种分叉：有模板 → 渲染；有其它格式模板 → `UnknownFormat`；浏览器请求 → `MissingExactTemplate`；其余 → `head :no_content`。

<details markdown="1">
<summary>English</summary>

`render` is a textbook template method: the abstract layer normalises arguments, `ActionController::Metal` adds exactly one check (`DoubleRenderError` when a response body exists), and `ActionView::Rendering#render_to_body` connects templates via `view_context`/`lookup_context`/`Renderer`. Metal's `render_to_body` falls back to `super || _render_in_priorities(options) || " "` so an empty response is never nil. Without an action method, `ImplicitRender#method_for_action` returns `"default_render"`, which then branches four ways.

</details>

## 一、抽象层：归一化

```ruby
# actionpack/lib/abstract_controller/rendering.rb:26 / :114
def render(*args, &block)
...
def _normalize_render(*args, &block) # :nodoc:
```

源码：`actionpack/lib/abstract_controller/rendering.rb:26`。

这一层不渲染任何东西，只做两件事：

1. 把各种调用形式（`render :show`、`render partial: "x"`、`render json: obj`、`render plain:`）归一化成 options；
2. 设好 `@_rendered_format` 之类的上下文，然后调 `render_to_body(options)`。

```ruby
# :50
def render_to_body(options = {})
```

源码：`actionpack/lib/abstract_controller/rendering.rb:50`。

`render_to_body` 是留给下层覆写的钩子——抽象层自己返回 `nil`。

<details markdown="1">
<summary>English</summary>

The abstract layer renders nothing: it normalises call forms into options and calls `render_to_body`, which is the hook lower layers override.

</details>

## 二、Metal：只加一条检查

```ruby
# actionpack/lib/action_controller/metal/rendering.rb:171-173
def render(*args)
  raise ::AbstractController::DoubleRenderError if response_body
  super
end
```

源码：`actionpack/lib/action_controller/metal/rendering.rb:171-173`。

**整个 Metal 层的 `render` 只有这一行逻辑**：已经有 `response_body` 就抛错。这解释了两件事：

- "一个请求只能渲染一次"不是抽象层的规矩，而是这一行；
- `redirect_to` 之后再 `render` 也会炸，因为 `redirect_to` 也设置了 `response_body`。

```ruby
# :191-193
def render_to_body(options = {}) # :nodoc:
  super || _render_in_priorities(options) || " "
end
```

源码：`actionpack/lib/action_controller/metal/rendering.rb:191-193`。

末尾的 `" "` 很关键：**响应体永远不为 `nil`**，否则 Rack 会抱怨 body 缺失。`_render_in_priorities` 处理 `render json:`/`xml:` 这类"注册过 renderer 的优先级"。

<details markdown="1">
<summary>English</summary>

Metal's `render` is one guard: a set `response_body` raises `DoubleRenderError`, which is also why `redirect_to` followed by `render` fails. `render_to_body` never returns nil — `_render_in_priorities` handles registered renderers and `" "` is the floor.

</details>

## 三、ActionView 层：接模板

```ruby
# actionview/lib/action_view/rendering.rb:119
def render_to_body(options = {})
```

源码：`actionview/lib/action_view/rendering.rb:119`。

```ruby
# :127
def _render_template(options)
```

源码：`actionview/lib/action_view/rendering.rb:127`。

这一层是 `ActionController::Base` 通过 `include ActionView::Layouts` 借进来的（见 [Base 的模块拼装](/posts/activerecord-base-module-assembly/) 里同样的 include 机制）。
它做三件事：

1. `_process_options`：处理 `status` / `content_type` / `location`；
2. `view_context` + `lookup_context`：拿到视图对象与查找上下文；
3. `ActionView::Renderer#render_to_object`：真正渲染模板，返回 body。

所以"controller 还是 view 在渲染"的答案是：**controller 调 `render_to_body`，实现却在 `ActionView::Rendering` 里**，交接面就这么窄。

<details markdown="1">
<summary>English</summary>

`ActionView::Rendering` is included into the controller and implements `render_to_body`: process options, build `view_context`/`lookup_context`, and render through `ActionView::Renderer`. The hand-off is exactly one method.

</details>

## 四、ImplicitRender：没有 action 也能渲染

```ruby
# actionpack/lib/action_controller/metal/implicit_render.rb:56-60
def method_for_action(action_name)
  super || if template_exists?(action_name.to_s, _prefixes)
             "default_render"
           end
end
```

源码：`actionpack/lib/action_controller/metal/implicit_render.rb:56-60`。

`method_for_action` 找不到 action 方法时返回 `"default_render"`——而 `default_render` 是 `ImplicitRender` 自己定义的私有方法，
所以 `process_action` 的 `send_action` 会调用它，它再决定：

```ruby
# :37-56
def default_render
  if template_exists?(action_name.to_s, _prefixes, variants: request.variant)
    render
  elsif any_templates?(action_name.to_s, _prefixes)
    raise ActionController::UnknownFormat, message
  elsif interactive_browser_request?
    raise ActionController::MissingExactTemplate.new(...)
  else
    logger.info "No template found ... rendering head :no_content"
    super
  end
end
```

源码：`actionpack/lib/action_controller/metal/implicit_render.rb:37-56`。

| 场景 | 结果 |
| --- | --- |
| 有匹配模板 | 正常渲染 |
| 有同名但格式不符的模板 | `UnknownFormat` |
| 浏览器请求 + 完全没模板 | `MissingExactTemplate` |
| 非浏览器（API/JSON） | `head :no_content` |

这四条就是"为什么我的空 action 返回 204 而不是 500"。

<details markdown="1">
<summary>English</summary>

`method_for_action` returns `"default_render"` when no action exists, and `default_render` branches four ways: render the template, raise `UnknownFormat` when only other-format templates exist, raise `MissingExactTemplate` for browsers, and `super` (a 204) otherwise.

</details>

## 五、验证

```ruby
# render_probe.rb —— bin/rails runner
c = UsersController.new
c.set_request!(ActionDispatch::TestRequest.create)
c.set_response!(ActionDispatch::TestResponse.new)

body = c.render_to_string(template: "users/show") rescue nil
puts body.class

# 二次 render
c2 = UsersController.new
c2.set_request!(ActionDispatch::TestRequest.create)
c2.set_response!(ActionDispatch::TestResponse.new)
c2.render(plain: "a")
begin
  c2.render(plain: "b")
rescue AbstractController::DoubleRenderError
  puts "double render raises"
end
```

第一段验证"渲染结果可以返回字符串"（`render_to_string` 也是这条链），第二段验证 Metal 那条检查。

<details markdown="1">
<summary>English</summary>

The probe renders to a string through the same chain and then triggers `DoubleRenderError` on a second render.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| `DoubleRenderError` | 一个请求里 render/redirect 两次 | 加 `return` 或用 `performed?` 守卫 |
| 空响应是 204 | `default_render` 的兜底 | 加模板或显式 `render` |
| `UnknownFormat` | 有同名模板但格式不符 | 检查 `formats` 与模板后缀 |
| 自定义 renderer 不生效 | 没注册到 `_renderers` | 用 `ActionController::Renderers.add` |
| `render_to_body` 返回 nil | 覆写时忘了调 super | 保留末尾的 `|| " "` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| `DoubleRenderError` | Two renders/redirects in one request | `return`, or guard with `performed?` |
| Empty response is 204 | `default_render` fallback | Add a template or render explicitly |
| `UnknownFormat` | Template exists for another format | Check `formats` and suffixes |
| A custom renderer does nothing | Not registered | `ActionController::Renderers.add` |
| `render_to_body` returns nil | Override forgot `super` | Keep the `|| " "` floor |

</details>

## 参考

- `actionpack` 8.1.3：`lib/abstract_controller/rendering.rb`（`render`、`render_to_body`、`_normalize_render`）、`lib/action_controller/metal/rendering.rb`（`render` 的 DoubleRenderError、`render_to_body`）、`lib/action_controller/metal/implicit_render.rb`（`default_render`、`method_for_action`）。
- `actionview` 8.1.3：`lib/action_view/rendering.rb`（`render_to_body`、`_render_template`）。
- [从路由到 action](/posts/rails-route-to-action/) · [模板怎么变成一个方法](/posts/actionview-template-compilation/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actionpack/lib/abstract_controller/rendering.rb` | L26 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/abstract_controller/rendering.rb#L26) |
| `actionpack/lib/abstract_controller/rendering.rb` | L50 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/abstract_controller/rendering.rb#L50) |
| `actionpack/lib/action_controller/metal/rendering.rb` | L171-L173 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_controller/metal/rendering.rb#L171-L173) |
| `actionpack/lib/action_controller/metal/rendering.rb` | L191-L193 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_controller/metal/rendering.rb#L191-L193) |
| `actionview/lib/action_view/rendering.rb` | L119 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/rendering.rb#L119) |
| `actionview/lib/action_view/rendering.rb` | L127 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/rendering.rb#L127) |
| `actionpack/lib/action_controller/metal/implicit_render.rb` | L37-L56 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_controller/metal/implicit_render.rb#L37-L56) |
| `actionpack/lib/action_controller/metal/implicit_render.rb` | L56-L60 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_controller/metal/implicit_render.rb#L56-L60) |

<!-- source-index:end -->
