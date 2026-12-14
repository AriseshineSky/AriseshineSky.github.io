---
title: "一个请求穿过 Rails 的中间件栈：Executor 的位置是谁定的"
date: 2026-12-14 09:35:00 -0600
categories: [rails, internals]
tags: [rails, actionpack, railties, middleware, rack, executor, reloader, request-lifecycle]
description: >-
  Rails 的中间件栈是启动时按顺序拼出来的数组，Executor 的位置由 railties 决定而不是 actionpack：它在 ServerTiming、
  Runtime、RequestId 之前，因此除了极少数前置中间件，整个请求都在 executor 里跑。本文拆开 build 的两种形态、
  默认栈的顺序、以及 reloader 与 Rack::Lock 为什么"有时在有时不在"。
---

> 素材：`actionpack` 与 `railties` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准，文末源码索引钉住 tag。
> 组件总览：[Rails 源码地图](/learning/rails-source-map/)；启动阶段见 [Rails 怎么启动](/posts/rails-boot-initializers/)。

中间件栈最容易误解的一点：它不是 Rack 的约定，而是 **Rails 启动时拼好的一只洋葱**。你在 `config/application.rb` 里
`config.middleware.use` 的那个中间件，位置不是"追加到末尾"这么简单——它插进的是一个由 railties 决定顺序的数组，
而 **`ActionDispatch::Executor` 的位置决定了"请求内的代码在什么上下文里跑"**。

## TL;DR

- 栈的构建就一句：`klass.new(app, *args, &block)`；`build_instrumented` 只是再包一层 `InstrumentationProxy`，事件名 `process_middleware.action_dispatch`。
- 默认栈的顺序由 `Rails::Application::DefaultMiddlewareStack` 决定，典型前缀是：`Rack::Lock`（仅当 `allow_concurrency == false`）→ **`ActionDispatch::Executor`** → `ServerTiming` → `Rack::Runtime` → `MethodOverride` → `RequestId` → `RemoteIp` → `Logger` → `ShowExceptions` → `DebugExceptions` → `ActionableExceptions`（仅当 `consider_all_requests_local`）→ `Reloader`（仅当 `reloading_enabled?`）→ `Callbacks` → `Cookies` …
- `Executor` 在几乎所有中间件**之前**，所以请求里的 logger、异常上报、回调、reloader 都在它的 state 里跑。
- `Executor#call` 做两件事：`@executor.run!(reset: true)` 拿 state，然后在响应结束时 `state.complete!`——用 Rack 3 的 `rack.response_finished`，没有就用 `Rack::BodyProxy` 包 body。
- `Rack::Lock` 和 `Reloader` 是**条件插入**的：前者因为并发不安全，后者因为生产环境不需要重载。这解释了"为什么我本地有 13 个中间件、线上只有 11 个"。

<details markdown="1">
<summary>English</summary>

The middleware stack is not a Rack convention; it is **an onion assembled at boot**, and the position of `ActionDispatch::Executor` decides what context request code runs in.

- Building is one line: `klass.new(app, *args, &block)`; `build_instrumented` adds an `InstrumentationProxy` with the event name `process_middleware.action_dispatch`.
- The default order is decided by `Rails::Application::DefaultMiddlewareStack`: `Rack::Lock` (only when `allow_concurrency == false`) → **`ActionDispatch::Executor`** → `ServerTiming` → `Runtime` → `MethodOverride` → `RequestId` → `RemoteIp` → `Logger` → `ShowExceptions` → `DebugExceptions` → `ActionableExceptions` (local requests only) → `Reloader` (only when reloading) → `Callbacks` → `Cookies` …
- Because `Executor` sits before almost everything, logging, error reporting, callbacks and the reloader all run inside its state.
- `Executor#call` takes a state with `run!(reset: true)` and completes it when the response finishes — via Rack 3's `rack.response_finished`, else by wrapping the body in `Rack::BodyProxy`.
- `Rack::Lock` and `Reloader` are **conditionally inserted**, which is why local and production stacks have different lengths.

</details>

## 一、栈的两行实现

```ruby
# actionpack/lib/action_dispatch/middleware/stack.rb:43-49
def build(app)
  klass.new(app, *args, &block)
end

def build_instrumented(app)
  InstrumentationProxy.new(build(app), inspect)
end
```

源码：`actionpack/lib/action_dispatch/middleware/stack.rb:43-49`。

中间件在 Rails 里没有基类、没有注册表：它只是一个**接受 `app` 并返回可 `call` 对象**的类。`use` 记录的是
`klass`、参数和 block，`build` 时才实例化。`build_instrumented` 用于 `config.action_dispatch.show_middleware_instrumentation`
之类的场景，给每个中间件包一层，发出 `process_middleware.action_dispatch` 事件。

<details markdown="1">
<summary>English</summary>

Middleware has no base class and no registry: it is just a class that takes `app` and returns something callable. `use` records the class, arguments and block; instantiation happens in `build`, one line. `build_instrumented` wraps each middleware to emit `process_middleware.action_dispatch`.

</details>

## 二、默认顺序：Executor 排在哪里

```ruby
# railties/lib/rails/application/default_middleware_stack.rb:46-51
middleware.use ::Rack::Lock
...
middleware.use ::ActionDispatch::Executor, app.executor

middleware.use ::ActionDispatch::ServerTiming if config.server_timing
middleware.use ::Rack::Runtime
```

源码：`railties/lib/rails/application/default_middleware_stack.rb:46-51`。

注意这里是 **railties** 在决定顺序，不是 actionpack——actionpack 只提供中间件，railties 负责编排。完整前缀（按代码顺序）：

| # | 中间件 | 条件 |
| --- | --- | --- |
| 1 | `Rack::Lock` | 仅 `allow_concurrency == false` |
| 2 | **`ActionDispatch::Executor`** | 总是 |
| 3 | `ActionDispatch::ServerTiming` | `config.server_timing` |
| 4 | `Rack::Runtime` | 总是 |
| 5 | `Rack::MethodOverride` | 非 api_only |
| 6 | `ActionDispatch::RequestId` | 总是 |
| 7 | `ActionDispatch::RemoteIp` | 总是 |
| 8 | `Rails::Rack::SilenceRequest` | 配置了健康检查路径 |
| 9 | `Rails::Rack::Logger` | 总是 |
| 10 | `ActionDispatch::ShowExceptions` | 总是 |
| 11 | `ActionDispatch::DebugExceptions` | 总是 |
| 12 | `ActionDispatch::ActionableExceptions` | `consider_all_requests_local` |
| 13 | `ActionDispatch::Reloader` | `reloading_enabled?` |
| 14 | `ActionDispatch::Callbacks` | 总是 |
| 15 | `ActionDispatch::Cookies` | 非 api_only |

`Executor` 在第 2 位意味着：**从 logger 到 controller 到 view，全在 executor 的 state 里**。这就是为什么
`ActiveSupport::CurrentAttributes`、连接租约的自动归还、`to_prepare` 回调的执行时机，都"看起来是自动的"——它们在栈的下游。

<details markdown="1">
<summary>English</summary>

The ordering is decided by **railties**, not actionpack: actionpack supplies middleware, railties arranges it. `Executor` is second (after an optional `Rack::Lock`), so everything from the logger down through controllers and views runs inside its state — which is why `CurrentAttributes`, automatic connection release and `to_prepare` timing look automatic. They are simply downstream of that position.

</details>

## 三、Executor 自己只做两件事

```ruby
# actionpack/lib/action_dispatch/middleware/executor.rb:13-22
def call(env)
  state = @executor.run!(reset: true)
  if response_finished = env["rack.response_finished"]
    response_finished << proc { state.complete! }
  end
```

源码：`actionpack/lib/action_dispatch/middleware/executor.rb:13-22`。

两件事：**开始**（`run!(reset: true)`，`reset: true` 表示先清空上一个请求留下的 state）与**结束**
（把 `complete!` 挂到响应完成时）。Rack 3 提供了 `rack.response_finished`，所以优先用它；没有这个 key 时，
下面的代码会把 body 包进 `Rack::BodyProxy`，在 body 关闭时 `complete!`：

```ruby
# :26-30
unless response_finished
  response << ::Rack::BodyProxy.new(response.pop) { state.complete! }
end
```

源码：`actionpack/lib/action_dispatch/middleware/executor.rb:26-30`。

这也解释了一个常见困惑：**流式响应正在发送时，请求还没"结束"**——executor 的 state 要等 body 真的关掉才 complete。
所以 streaming 场景里，`ensure` 类钩子的时机与普通响应不同。

<details markdown="1">
<summary>English</summary>

`call` does two things: start (`run!(reset: true)`, clearing the previous request's state) and finish (attaching `complete!` to response completion). It prefers Rack 3's `rack.response_finished`; otherwise it wraps the body in `Rack::BodyProxy` and completes on close. That explains a common confusion: with streaming responses the request is not "finished" until the body closes, so `ensure`-style hooks fire at a different moment.

</details>

## 四、条件插入：为什么本地和线上的栈不一样

`Rack::Lock` 只在 `config.allow_concurrency == false` 时插入——即"用户明确关闭了并发"。`Reloader` 只在
`config.reloading_enabled?` 时插入（生产默认关闭）。所以：

- 本地有 `Reloader`、线上没有：`to_prepare` 回调和常量重载只在开发生效；
- 关了并发才有 `Rack::Lock`：反过来，线上永远是并发的，`Rack::Lock` 不在栈里；
- `ActionableExceptions` 只在 `consider_all_requests_local` 时插入：线上不会给用户一个"点这里执行修复命令"的按钮。

这三条是"环境差异"最常见的来源，比 `RAILS_ENV` 分支更隐蔽，因为它们不出现在你的代码里。

<details markdown="1">
<summary>English</summary>

`Rack::Lock` is inserted only when concurrency is explicitly disabled, and `Reloader` only while reloading is enabled (off in production). Hence local and production stacks differ: `to_prepare` and constant reloading exist only in development; `Rack::Lock` appears only in the non-concurrent case; and `ActionableExceptions` exists only for local requests. These are the most common "environment differences", and they are invisible in application code.

</details>

## 五、把中间件插对位置

```ruby
# config/application.rb
config.middleware.insert_before 0, MyMiddleware          # 最外层（连 Rack::Lock 之前）
config.middleware.insert_before ActionDispatch::Executor, MyEarlyMiddleware
config.middleware.insert_after  ActionDispatch::Cookies, MyCookieMiddleware
config.middleware.use MyLateMiddleware                   # 追加到栈末（最内层）
```

判断标准只有一条：**你需要什么已经发生了**。

- 需要原始 `env`、不想要 Rails 的异常处理 → 插在最外层（`insert_before 0`）；
- 需要 `CurrentAttributes` 已就绪、又要在 controller 之前 → 放在 `Executor` 之后；
- 需要 session/cookie 已经解析 → 放在 `Cookies` 之后。

如果中间件依赖"每次部署后重载"（比如从数据库读配置），它必须放在 `Reloader` 之内，否则开发环境下拿不到新值。

<details markdown="1">
<summary>English</summary>

The only criterion is **what must already have happened**: use `insert_before 0` for raw `env` without Rails error handling; place after `Executor` when `CurrentAttributes` must be ready but the controller hasn't run; place after `Cookies` when session parsing is required. A middleware that must see reloaded state (e.g. config from the database) has to sit inside `Reloader`, or development won't pick up changes.

</details>

## 六、自检

```bash
# 当前环境的完整栈（顺序即执行顺序）
bin/rails middleware

# 只看某个中间件的位置
bin/rails middleware | grep -nE "Executor|Reloader|Rack::Lock"
```

`bin/rails middleware` 打印的是 `Rails.application.middleware` 的**已构建**结果，所以条件插入的差异会直接体现在里面。
线上和本地各跑一遍、diff 一下，比读代码更快发现"环境差异"。

<details markdown="1">
<summary>English</summary>

`bin/rails middleware` prints the built stack, so conditional insertions show up directly. Run it locally and in production and diff the two — faster than reading the code to find environment differences.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 中间件没生效 | 插在了错误的相对位置（被更外层短路） | `bin/rails middleware` 确认位置，用 `insert_before` 指定锚点 |
| 开发正常、线上异常 | `Reloader` / `ActionableExceptions` / `Rack::Lock` 条件差异 | 对比两个环境的 `bin/rails middleware` |
| 请求内 `CurrentAttributes` 为空 | 中间件插在 `Executor` 之前 | 移到 `Executor` 之后 |
| 流式响应里清理逻辑执行太早/太晚 | executor 的 state 在 body 关闭时才 complete | 用 `rack.response_finished` 或 body 关闭钩子 |
| 想知道每个中间件耗时 | 默认没有 instrumentation | 用 `build_instrumented` 的 `process_middleware.action_dispatch`，或接 Notifications（下一篇） |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Middleware has no effect | Wrong relative position, short-circuited by something outer | Check `bin/rails middleware`; anchor with `insert_before` |
| Works in dev, breaks in production | `Reloader` / `ActionableExceptions` / `Rack::Lock` conditions | Diff the built stacks of both environments |
| `CurrentAttributes` empty in a request | Middleware placed before `Executor` | Move it after `Executor` |
| Streaming cleanup runs too early/late | Executor state completes when the body closes | Use `rack.response_finished` or a body close hook |
| Need per-middleware timings | Not instrumented by default | Use `build_instrumented`'s `process_middleware.action_dispatch`, or Notifications (next post) |

</details>

## 参考

- `railties` 8.1.3：`lib/rails/application/default_middleware_stack.rb`（顺序与条件插入）。
- `actionpack` 8.1.3：`lib/action_dispatch/middleware/stack.rb`（`build` / `build_instrumented`）、`lib/action_dispatch/middleware/executor.rb`（`call` 与 `complete!`）。
- 下一篇：[ActiveSupport::Notifications](/posts/activesupport-notifications/)——栈里每个中间件的耗时就是从这儿来的。

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actionpack/lib/action_dispatch/middleware/stack.rb` | L43-L49 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_dispatch/middleware/stack.rb#L43-L49) |
| `railties/lib/rails/application/default_middleware_stack.rb` | L46-L51 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application/default_middleware_stack.rb#L46-L51) |
| `actionpack/lib/action_dispatch/middleware/executor.rb` | L13-L22 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_dispatch/middleware/executor.rb#L13-L22) |
| `actionpack/lib/action_dispatch/middleware/executor.rb` | L26-L30 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_dispatch/middleware/executor.rb#L26-L30) |

<!-- source-index:end -->
