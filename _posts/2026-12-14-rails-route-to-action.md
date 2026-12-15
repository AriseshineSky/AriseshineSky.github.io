---
title: "从路由到 action：五步 dispatch 与 process_action 的覆盖链"
date: 2026-12-14 10:15:00 -0600
categories: [rails, internals]
tags: [rails, actionpack, dispatch, process-action, callbacks, rescue-from, instrumentation]
description: >-
  路由命中之后只剩五步：set_request!、set_response!、process、commit_flash、to_a。真正复杂的是 process_action
  的覆盖链——Instrumentation、Rescue、Callbacks 依次包住 super，顺序由 include 顺序决定。这也解释了
  rescue_from 为什么抓不到中间件的异常。
---

> 素材：`actionpack` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[Rails 8.1 的路由匹配](/posts/rails-routing-gtg/)（谁被选中）、[一个请求穿过中间件栈](/posts/rails-request-through-middleware/)（选之前）。

路由匹配只决定"交给谁"，之后是控制器自己的事。这一段代码不长，但它是**回调、异常处理、instrumentation 三种机制的汇合点**——
所以"为什么 `rescue_from` 抓不到中间件的异常""为什么 around_action 里 `response_body` 还没值"这类问题，答案都在覆盖链的顺序里。

## TL;DR

- `Dispatcher#serve` 只有四行：取 `params[:action]`、`controller.make_response!`、`controller.dispatch(...)`。
- `Metal#dispatch` 固定五步：`set_request!` → `set_response!` → `process(name)` → `request.commit_flash` → `to_a`。
- `process` 先 `_find_action_name`（找不到抛 `ActionNotFound`），再调 `process_action`。
- `process_action` 是一条 `super` 链，嵌套顺序由 **include 顺序**决定：后 include 的在外层。`ActionController::Base` 里是 `AbstractController::Callbacks`（306）→ `Rescue`（308）→ `Instrumentation`（311），所以 instrument 最外、rescue 居中、callbacks 最内。
- 默认 `method_for_action` 只认两种：公开的 action 方法，或 `action_missing`（隐式 render 由 `ImplicitRender` 覆盖它）。
- `rescue_from` 只覆盖 action 及其下游（模板、查询），**中间件的异常在它之外**——因为整条中间件栈在 controller 之前。

<details markdown="1">
<summary>English</summary>

Route matching decides *who* handles a request; everything after is the controller's own work, and that is where callbacks, exception handling and instrumentation meet. `Dispatcher#serve` is four lines; `Metal#dispatch` is five fixed steps; `process` resolves the action name and calls `process_action`, which is a `super` chain whose nesting is decided by **include order** — later includes sit further out. In `ActionController::Base` that order is Callbacks (306), Rescue (308), Instrumentation (311), so instrumentation is outermost, rescue in the middle, callbacks innermost.

Two consequences worth remembering: `method_for_action` only accepts a public action method or `action_missing` (which `ImplicitRender` overrides), and `rescue_from` only covers the action and its downstream — middleware exceptions happen before the controller exists.

</details>

## 一、Dispatcher 四行

```ruby
# actionpack/lib/action_dispatch/routing/route_set.rb:46-52
def serve(req)
  params     = req.path_parameters
  controller = controller req
  res        = controller.make_response! req
  dispatch(controller, params[:action], req, res)
end
```

源码：`actionpack/lib/action_dispatch/routing/route_set.rb:46-52`。

`controller req` 就是 `req.controller_class`（`:60-62`），也就是把路径参数里的 `controller` 常量化成类。
`make_response!` 建一个 `ActionDispatch::Response`，`dispatch` 只是转手：

```ruby
# :64-66
def dispatch(controller, action, req, res)
  controller.dispatch(action, req, res)
end
```

源码：`actionpack/lib/action_dispatch/routing/route_set.rb:64-66`。

四行的意义：**路由层不理解 action**，它只负责把"类 + action 名 + request/response"这三样凑齐。

<details markdown="1">
<summary>English</summary>

`serve` resolves the controller class from path parameters, builds a response, and hands the triple (class, action name, request/response) to `dispatch`. The routing layer deliberately knows nothing about actions.

</details>

## 二、Metal#dispatch 五步

```ruby
# actionpack/lib/action_controller/metal.rb:249-255
def dispatch(name, request, response) # :nodoc:
  set_request!(request)
  set_response!(response)
  process(name)
  request.commit_flash
  to_a
end
```

源码：`actionpack/lib/action_controller/metal.rb:249-255`。

五步各有不可换的位置：

| 步骤 | 作用 | 为什么在这里 |
| --- | --- | --- |
| `set_request!` | 把 request 挂到 controller，并把 controller 反挂到 `request.controller_instance` | 后面的 `params`/`session` 都靠它 |
| `set_response!` | 设置 response（已有的话先关掉旧 body） | `process` 里 `render` 要往里写 |
| `process(name)` | 找 action、跑覆盖链 | 唯一会执行业务代码的一步 |
| `commit_flash` | 把 flash 的改动写回 session | 必须在响应生成后、返回前 |
| `to_a` | 变成 Rack 三元组 `[status, headers, body]` | 交给中间件栈 |

注意 `commit_flash` 在 `process` **之后**：这就是"flash 在 action 里读得到、写回要等最后"的原因。

<details markdown="1">
<summary>English</summary>

Five steps with fixed positions: attach the request (and back-reference the controller on it), set the response, run `process`, commit the flash, then convert to a Rack triple. `commit_flash` runs **after** `process`, which is why flash is readable inside the action but only persisted on the way out.

</details>

## 三、process：找到 action

```ruby
# actionpack/lib/abstract_controller/base.rb:145-152
def process(action, ...)
  @_action_name = action.to_s

  unless action_name = _find_action_name(@_action_name)
    raise ActionNotFound.new("The action '#{action}' could not be found for #{self.class.name}", self, action)
  end

  @_response_body = nil
  process_action(action_name, ...)
end
```

源码：`actionpack/lib/abstract_controller/base.rb:145-152`。

`_find_action_name` 最终落到 `method_for_action`：

```ruby
# :281-288
def method_for_action(action_name)
  if action_method?(action_name)
    action_name
  elsif respond_to?(:action_missing, true)
    "_handle_action_missing"
  end
end
```

源码：`actionpack/lib/abstract_controller/base.rb:281-288`。

`action_methods` 是"公开实例方法 − `internal_methods`"（`:93`/`:163`），所以**私有方法永远不会被路由到**——
这既是安全边界，也是 `hide_action` 这类旧 API 存在过的原因。`ImplicitRender` 会覆盖 `method_for_action`，
在找不到 action 时返回 `"default_render"`，这才是"没有对应 action 也能渲染同名模板"的实现位置。

<details markdown="1">
<summary>English</summary>

`process` resolves the action name and raises `ActionNotFound` if it can't. `method_for_action` accepts a public action method, or `action_missing`; `action_methods` is public instance methods minus internals, so private methods are never routable — a security boundary, and the reason the old `hide_action` API existed. `ImplicitRender` overrides `method_for_action` to return `"default_render"` when no action exists, which is how a template can render without one.

</details>

## 四、process_action 覆盖链：顺序由 include 决定

```ruby
# actionpack/lib/action_controller/base.rb:306-311
include AbstractController::Callbacks
...
include Rescue
...
include Instrumentation
```

源码：`actionpack/lib/action_controller/base.rb:306-311`。

Ruby 的规则是：**后 include 的模块在 ancestors 里更靠前**，所以 `process_action` 的调用顺序是
`Instrumentation → Rescue → Callbacks → … → AbstractController#process_action → send_action`。

```ruby
# 每个模块都只是"包住 super"
# instrumentation.rb:59-86
def process_action(*)
  ...
  ActiveSupport::Notifications.instrument("process_action.action_controller", raw_payload) do |payload|
    result = super
  ...

# rescue.rb:35-40
def process_action(*)
  super
rescue Exception => exception
  request.env["action_dispatch.show_detailed_exceptions"] ||= show_detailed_exceptions?
  rescue_with_handler(exception) || raise
```

源码：`actionpack/lib/action_controller/metal/instrumentation.rb:59-86`。

由此得到三个常见问题的答案：

- **为什么 `rescue_from` 抓不到中间件的异常**：Rescue 在 controller 里，中间件在 controller 之外；
- **为什么 `process_action.action_controller` 的 payload 里有 status**：Instrumentation 在最外层，`super` 返回后 response 已经成型；
- **为什么 `before_action` 里 `response_body` 总是 nil**：Callbacks 在 Render 之内，渲染还没发生。

别背这个顺序，直接查：

```bash
bin/rails runner 'puts ActionController::Base.ancestors.take(12)'
```

<details markdown="1">
<summary>English</summary>

Ruby puts the **last included module first** in the ancestors chain, so `process_action` nests as Instrumentation → Rescue → Callbacks → … → `AbstractController#process_action` → `send_action`. Each module just wraps `super`: instrumentation publishes `process_action.action_controller` and reads the status after `super`; rescue wraps `super` in `rescue_with_handler`. Hence three answers — `rescue_from` can't see middleware errors (it lives inside the controller), the event payload has a status (instrumentation is outermost), and `before_action` sees a nil `response_body` (rendering hasn't happened). Don't memorise it; print `ActionController::Base.ancestors`.

</details>

## 五、自检与排查

```bash
# 1) 覆盖链的真实顺序
bin/rails runner 'puts ActionController::Base.ancestors.take(15)'

# 2) 某个 controller 实际可路由的 action（公开实例方法减去内部方法）
bin/rails runner 'p UsersController.action_methods.to_a'

# 3) 一次请求都触发了哪些事件（含 process_action）
bin/rails runner 'ActiveSupport::Notifications.subscribe(/action_controller/) { |*, p| puts p[:controller] }'
```

第 2 条命令在排查 "为什么这个 action 404" 时最有用：私有方法、`internal_methods` 里的名字、以及被 `ImplicitRender` 接管的空 action，都会在这里现形。

<details markdown="1">
<summary>English</summary>

Three checks: the real ancestors order; the routable action set for a controller (public instance methods minus internals), which is the fastest way to debug a 404; and a subscription over `/action_controller/` to see which events a request fires.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| action 明明存在却 404 | 方法是 private，或名字落在 `internal_methods` 里 | 用 `action_methods` 确认；改成 public 或显式 `expose` |
| `rescue_from` 抓不到异常 | 异常发生在中间件里 | 在中间件里处理，或改用 `ShowExceptions` 的 `exceptions_app` |
| `before_action` 里拿不到 `response_body` | Callbacks 在渲染之内 | 改到 `after_action`，或直接读 `response` |
| 想统计每个 action 的耗时 | 默认就有 `process_action.action_controller` | 订阅它（见 [Notifications](/posts/activesupport-notifications/)） |
| flash 在 action 里写了但页面没显示 | `commit_flash` 在 `process` 之后 | 检查是否有中间件提前短路了响应 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| An action exists but 404s | It's private, or its name is in `internal_methods` | Check `action_methods`; make it public or expose it |
| `rescue_from` misses an error | The error happened in middleware | Handle it there, or use `exceptions_app` |
| `before_action` has no `response_body` | Callbacks run inside rendering | Use `after_action`, or read `response` |
| Want per-action timings | `process_action.action_controller` already exists | Subscribe to it |
| Flash written in the action never shows | `commit_flash` runs after `process` | Check for a middleware short-circuit |

</details>

## 参考

- `actionpack` 8.1.3：`lib/action_dispatch/routing/route_set.rb`（`Dispatcher`）、`lib/action_controller/metal.rb`（`dispatch`）、`lib/abstract_controller/base.rb`（`process`、`method_for_action`、`action_methods`）、`lib/action_controller/metal/{rescue,instrumentation,rendering}.rb`、`lib/action_controller/base.rb`（include 顺序）。
- [Rails 源码地图](/learning/rails-source-map/) · [Action Pack 源码研究](/learning/rails-actionpack/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actionpack/lib/action_dispatch/routing/route_set.rb` | L46-L52 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_dispatch/routing/route_set.rb#L46-L52) |
| `actionpack/lib/action_dispatch/routing/route_set.rb` | L64-L66 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_dispatch/routing/route_set.rb#L64-L66) |
| `actionpack/lib/action_controller/metal.rb` | L249-L255 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_controller/metal.rb#L249-L255) |
| `actionpack/lib/abstract_controller/base.rb` | L145-L152 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/abstract_controller/base.rb#L145-L152) |
| `actionpack/lib/abstract_controller/base.rb` | L281-L288 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/abstract_controller/base.rb#L281-L288) |
| `actionpack/lib/action_controller/base.rb` | L306-L311 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_controller/base.rb#L306-L311) |
| `actionpack/lib/action_controller/metal/instrumentation.rb` | L59-L86 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_controller/metal/instrumentation.rb#L59-L86) |

<!-- source-index:end -->
