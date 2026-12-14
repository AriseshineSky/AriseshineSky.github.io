---
title: "异常与 CSRF：为什么 rescue_from 吃不到中间件的异常"
date: 2026-12-14 14:00:00 -0600
categories: [rails, internals]
tags: [rails, actionpack, exceptions, show-exceptions, csrf, forgery-protection, middleware]
description: >-
  异常处理有三层，从外到内是 ShowExceptions、DebugExceptions、controller 里的 rescue_from；越靠内看到的异常越少。
  CSRF 则完全不是中间件：它是 before_action，依赖更外层的 session 与 cookies。
---

> 素材：`actionpack` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 相关：[中间件栈](/posts/rails-request-through-middleware/)（三层的位置）、[render 的三层覆写](/posts/actionpack-rendering-response/)（`DoubleRenderError` 从哪来）。

"异常没被 `rescue_from` 抓到"和"CSRF token 无效却没人报错"是同一类问题：**你以为它在这一层，其实它在另一层**。
这一篇按"从外到内"把异常处理拆成三层，再说清 CSRF 到底挂在哪儿。

## TL;DR

- `ShowExceptions`（最外）：`rescue Exception` → `ExceptionWrapper` → 写两个 env 键 → `wrapper.show?` 真则渲染错误页，否则**原样 re-raise**。
- `DebugExceptions`（内一层）：处理 404（下游返回 `X-Cascade: pass` 时抛 `RoutingError`），并在本地请求时渲染详细页。
- `rescue_from`（最内）：在 controller 的 `Rescue#process_action` 里包 `super`，所以**只覆盖 action 及其下游**。
- `action_dispatch.report_exception` 由 ShowExceptions 设置，error reporter 据此决定是否上报。
- CSRF 不是中间件：`protect_from_forgery` 只是 `before_action :verify_authenticity_token` + `after_action :verify_same_origin_request`。
- `verified_request?` 的判定是"GET/HEAD 直接通过；否则必须 origin 合法 **且** 有任一有效 token"。

<details markdown="1">
<summary>English</summary>

Three layers from outside in: `ShowExceptions` rescues everything, wraps it in an `ExceptionWrapper`, sets two env keys and either renders an error page or re-raises; `DebugExceptions` handles 404s (`X-Cascade: pass` becomes `RoutingError`) and local detail pages; `rescue_from` sits inside the controller, so it only covers the action and downstream. CSRF is not middleware at all — `protect_from_forgery` is a before_action, which is why it depends on the outer session/cookies.

</details>

## 一、ShowExceptions：最外层

```ruby
# actionpack/lib/action_dispatch/middleware/show_exceptions.rb:31-45
def call(env)
  @app.call(env)
rescue Exception => exception
  request = ActionDispatch::Request.new env
  backtrace_cleaner = request.get_header("action_dispatch.backtrace_cleaner")
  wrapper = ExceptionWrapper.new(backtrace_cleaner, exception)
  request.set_header "action_dispatch.exception", wrapper.unwrapped_exception
  request.set_header "action_dispatch.report_exception", !wrapper.rescue_response?

  if wrapper.show?(request)
    render_exception(request.dup, wrapper)
  else
    raise exception
  end
end
```

源码：`actionpack/lib/action_dispatch/middleware/show_exceptions.rb:31-45`。

四个判断点：

1. **`rescue Exception`**：连 `SystemExit` 之类也会被包住（是否再抛由 `show?` 决定）；
2. **`set_header "action_dispatch.exception"`**：下游（error reporter、`DebugExceptions`）读这个键；
3. **`report_exception`**：`rescue_response?` 为假（非 4xx/5xx 常见异常）时才上报；
4. **`wrapper.show?`**：为真才渲染错误页，否则 re-raise——**所以生产环境未捕获异常最终会冒到 Rack**。

<details markdown="1">
<summary>English</summary>

It rescues everything, stores the unwrapped exception and a report flag in env, and renders only when `show?` is true — otherwise it re-raises, which is why uncaught exceptions surface to Rack in production.

</details>

## 二、DebugExceptions：404 与本地详细页

```ruby
# actionpack/lib/action_dispatch/middleware/debug_exceptions.rb:30 / :58
def call(env)
...
def render_exception(request, exception, wrapper)
```

源码：`actionpack/lib/action_dispatch/middleware/debug_exceptions.rb:30`。

它比 ShowExceptions 更靠内，负责两件具体事：

- **把"没匹配到路由"变成 `RoutingError`**：路由返回 `X-Cascade: pass` 时，它主动抛 `ActionController::RoutingError`（所以 404 有时是 500 的来源）；
- **本地请求时渲染详细错误页**（`consider_all_requests_local`）。

它在栈里的位置就在 `ShowExceptions` 内侧（见 [中间件顺序](/posts/rails-request-through-middleware/) 的表），所以它抛出的异常会被外面接住。

<details markdown="1">
<summary>English</summary>

It sits inside `ShowExceptions`: it turns an unmatched route (`X-Cascade: pass`) into `RoutingError` and renders detail pages for local requests. Its exceptions are caught by the outer layer.

</details>

## 三、rescue_from：只覆盖 action

```ruby
# actionpack/lib/action_controller/metal/rescue.rb:35-40
def process_action(*)
  super
rescue Exception => exception
  request.env["action_dispatch.show_detailed_exceptions"] ||= show_detailed_exceptions?
  rescue_with_handler(exception) || raise
end
```

源码：`actionpack/lib/action_controller/metal/rescue.rb:35-40`。

`|| raise` 意味着**没声明的异常继续冒泡**——于是它会被 `DebugExceptions` / `ShowExceptions` 接住。
这就是为什么：

- `rescue_from` 抓不到中间件的异常（中间件在 controller 之外）；
- 但能抓到 action 里、模板里、以及 `after_action` 里的异常（它们在 `super` 之内）；
- `rescue_from StandardError` 会顺带吞掉很多本应用作 500 的东西。

<details markdown="1">
<summary>English</summary>

`Rescue#process_action` wraps `super` and re-raises unhandled exceptions, so middleware errors never reach it while action, template and after_action errors do. Declaring `rescue_from StandardError` swallows far more than intended.

</details>

## 四、CSRF：不是中间件，是 before_action

```ruby
# actionpack/lib/action_controller/metal/request_forgery_protection.rb:206
def protect_from_forgery(options = {})
```

源码：`actionpack/lib/action_controller/metal/request_forgery_protection.rb:206`。

```ruby
# actionpack/lib/action_controller/railtie.rb:106-107
if app.config.action_controller.default_protect_from_forgery
  protect_from_forgery with: :exception
```

源码：`actionpack/lib/action_controller/railtie.rb:106-107`。

大多数应用里的 `protect_from_forgery` 来自 **railtie 默认**，不是你自己写的。它做两件事：

| 动作 | 内容 |
| --- | --- |
| `before_action :verify_authenticity_token` | 校验 token/origin，失败按 `with:` 处理（`:exception`/`:reset_session`/`:null_session`） |
| `after_action :verify_same_origin_request` | 校验跨站重定向 |

判定逻辑很短：

```ruby
# :470-473
def verified_request?
  request.get? || request.head? || !protect_against_forgery? ||
    (valid_request_origin? && any_authenticity_token_valid?)
end
```

源码：`actionpack/lib/action_controller/metal/request_forgery_protection.rb:470-473`。

三个要点：

1. **GET/HEAD 直接通过**——所以"GET 请求能改数据"才是真漏洞（CSRF 只保护非幂等方法）；
2. **必须 origin 合法**（`valid_request_origin?`）——`Origin`/`Referer` 缺失或跨站会失败；
3. **任一 token 有效即可**：`form_authenticity_param` 或 `X-CSRF-Token` 头（源码里 `request_authenticity_tokens` 返回这两个）。

它在栈的哪个位置？**不在栈里**——它是 controller 的 before_action，而它依赖的 session/cookies 在中间件栈更外层（`Cookies`/`Flash` 之后）。
这也解释了为什么"session 读不到时 CSRF 一定失败"。

<details markdown="1">
<summary>English</summary>

`protect_from_forgery` is usually the railtie default and consists of a before_action plus an after_action. `verified_request?` passes GET/HEAD outright, otherwise requires a valid origin **and** any valid token (`form_authenticity_param` or `X-CSRF-Token`). It lives in the controller, so it depends on session/cookies from the outer middleware.

</details>

## 五、验证

```ruby
# exception_probe.rb —— bin/rails runner
# 依次看三层：controller 之内 / 中间件 / 最外
begin
  UsersController.action(:index).call(Rack::MockRequest.env_for("/users"))
rescue => e
  puts "bubbled: #{e.class}"
end

# CSRF 判定
req = ActionDispatch::TestRequest.create
req.request_method = "GET"
puts UsersController.new.send(:verified_request?).inspect rescue puts "needs request setup"
```

更直接的方式是在 `config/consider_all_requests_local` 的两种取值下各请求一次错误页面，
观察"详细页"与"静态错误页"的差别——那就是 `ShowExceptions#wrapper.show?` 的两个分支。

<details markdown="1">
<summary>English</summary>

Rack-level calls show how far an exception bubbles, and toggling `consider_all_requests_local` shows the two branches of `wrapper.show?`.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| `rescue_from` 没生效 | 异常来自中间件 | 在中间件里处理，或用 `exceptions_app` |
| 生产看到裸异常页 | `show?` 为假且无人接 | 配 `config.exceptions_app`，或加 `rescue_from` |
| 404 变成 500 | `DebugExceptions` 抛了 `RoutingError` | 检查路由与 `X-Cascade` |
| CSRF 一直失败 | session 不可用，或 origin 缺失 | 检查 `Cookies`/`Flash` 中间件与代理头 |
| API 想关 CSRF | 非浏览器客户端 | `skip_before_action :verify_authenticity_token`，并改用 token 认证 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| `rescue_from` misses an error | It came from middleware | Handle it there, or use `exceptions_app` |
| A raw exception page in production | `show?` false and nothing caught it | Configure `exceptions_app` |
| A 404 becomes a 500 | `DebugExceptions` raised `RoutingError` | Check routes and `X-Cascade` |
| CSRF always fails | No session, or missing origin | Check `Cookies`/`Flash` and proxy headers |
| Disable CSRF for an API | Non-browser client | Skip the before_action and use token auth |

</details>

## 参考

- `actionpack` 8.1.3：`lib/action_dispatch/middleware/show_exceptions.rb`、`lib/action_dispatch/middleware/debug_exceptions.rb`、`lib/action_controller/metal/rescue.rb`、`lib/action_controller/metal/request_forgery_protection.rb`、`lib/action_controller/railtie.rb`（默认 `protect_from_forgery`）。
- [中间件栈](/posts/rails-request-through-middleware/) · [render 的三层覆写](/posts/actionpack-rendering-response/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actionpack/lib/action_dispatch/middleware/show_exceptions.rb` | L31-L45 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_dispatch/middleware/show_exceptions.rb#L31-L45) |
| `actionpack/lib/action_dispatch/middleware/debug_exceptions.rb` | L30 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_dispatch/middleware/debug_exceptions.rb#L30) |
| `actionpack/lib/action_controller/metal/rescue.rb` | L35-L40 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_controller/metal/rescue.rb#L35-L40) |
| `actionpack/lib/action_controller/metal/request_forgery_protection.rb` | L206 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_controller/metal/request_forgery_protection.rb#L206) |
| `actionpack/lib/action_controller/metal/request_forgery_protection.rb` | L470-L473 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_controller/metal/request_forgery_protection.rb#L470-L473) |
| `actionpack/lib/action_controller/railtie.rb` | L106-L107 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_controller/railtie.rb#L106-L107) |

<!-- source-index:end -->
