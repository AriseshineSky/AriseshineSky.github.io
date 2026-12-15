---
title: "config.ru 之后发生了什么：Engine#call 与三处 env 改写"
date: 2026-12-14 13:10:00 -0600
categories: [rails, internals]
tags: [rails, actionpack, railties, rack, engine, lazy-routes, request-lifecycle]
description: >-
  config.ru 只有一行 run Rails.application，而 call 不在 application.rb 里——它在 Engine 上：
  先 build_request（合并 env_config、包成 ActionDispatch::Request、挂上 routes），再把 req.env 交给中间件栈。
---

> 素材：`railties` 8.1.3、`actionpack` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 相关：[中间件栈](/posts/rails-request-through-middleware/)（call 之后）、[路由匹配](/posts/rails-routing-gtg/)（栈的终点）。

生成出来的 `config.ru` 只有 `require_relative "config/environment"` 和 `run Rails.application`。
但 `Rails.application.call` 并不在 `application.rb` 里——**`call` 是 `Rails::Engine` 的方法**，因为 Application 就是 Engine 的子类。
这一篇补上"Rack 协议与 Rails 应用的交界处"。

## TL;DR

- `Engine#call(env)` 只有两行：`req = build_request env`，然后 `app.call req.env`——**`app` 是中间件栈**。
- `build_request`（`:746`）做四件事：`env.merge!(env_config)`、包成 `ActionDispatch::Request`、`req.routes = routes`、记下 `engine_script_name`。
- `endpoint`（`:527`）决定栈的终点：**默认是 `routes`**，除非显式设过 `config.endpoint`。
- `env_config` 是"每次请求都要合并进 env 的额外键"，不是初始环境变量。
- 开发环境的 routes 是 `Engine::LazyRouteSet`：它的 `call` 先 `reload_routes_unless_loaded` 再走正常匹配。
- 所以"请求进入 Rails"的顺序是：`config.ru` → `Engine#call` → **中间件栈** → `routes` → controller。

<details markdown="1">
<summary>English</summary>

`config.ru` only runs `Rails.application`, and `call` lives on `Rails::Engine` (Application subclasses it): build a request, then hand `req.env` to the middleware stack. `build_request` merges `env_config`, wraps `ActionDispatch::Request`, attaches `routes` and records `engine_script_name`. `endpoint` defaults to `routes`, so the stack terminates there. Development uses a `LazyRouteSet` whose `call` reloads routes first. The order is: config.ru → Engine#call → middleware → routes → controller.

</details>

## 一、call：两行

```ruby
# railties/lib/rails/engine.rb:532-535
def call(env)
  req = build_request env
  app.call req.env
end
```

源码：`railties/lib/rails/engine.rb:532-535`。

两行各有一个关键点：

1. **`build_request` 返回的对象是 `ActionDispatch::Request`**，但下一行又把它拆回 `req.env`——因为中间件栈需要 Rack 的 env Hash；
2. **`app` 不是 `routes`，是中间件栈**。`app` 由 finisher 阶段的 `build_middleware_stack` 生成，终点是 `endpoint`。

```ruby
# :527-529
def endpoint
  self.class.endpoint || routes
end
```

源码：`railties/lib/rails/engine.rb:527-529`。

所以"能不能不用中间件栈"的答案是：可以，设 `config.endpoint`（测试里偶尔这么干），但正常路径永远是栈 + routes。

<details markdown="1">
<summary>English</summary>

`call` builds an `ActionDispatch::Request`, then passes `req.env` into `app` — and `app` is the middleware stack, not the routes. `endpoint` defaults to `routes` unless `config.endpoint` is set.

</details>

## 二、build_request：四处改写

```ruby
# :746-752
def build_request(env)
  env.merge!(env_config)
  req = ActionDispatch::Request.new env
  req.routes = routes
  req.engine_script_name = req.script_name
  req
end
```

源码：`railties/lib/rails/engine.rb:746-752`。

| 步骤 | 影响 |
| --- | --- |
| `env.merge!(env_config)` | 把 `config.force_ssl` 之类产生的额外键塞进 env |
| `ActionDispatch::Request.new` | 之后所有代码都用富对象，不再直接读 Hash |
| `req.routes = routes` | 让 `url_for` 能在没有 controller 的情况下生成路径 |
| `req.engine_script_name` | 挂载在子路径的 engine 需要知道前缀 |

**`env_config` 是实例方法，返回一个 memoized Hash**（`:538-540`），由 engine 的配置填充；
它不是 `ENV`，也不是 `env`——命名容易误导。

因为这四处改写发生在**中间件之前**，所以中间件里看到的 `env` 已经带上了 `action_dispatch.routes` 这类键。

<details markdown="1">
<summary>English</summary>

`build_request` merges `env_config` into env, wraps the request, attaches `routes` and records the script name. Because this happens before the middleware, every middleware already sees keys like `action_dispatch.routes`.

</details>

## 三、开发环境的 LazyRouteSet

```ruby
# railties/lib/rails/engine/lazy_route_set.rb:58-61
def call(req)
  Rails.application&.reload_routes_unless_loaded
  super
end
```

源码：`railties/lib/rails/engine/lazy_route_set.rb:58-61`。

`make_routes_lazy`（`railties/lib/rails/engine.rb:590`）在 bootstrap 阶段把 `route_set_class` 换成 `LazyRouteSet`——**只在开发/测试环境的条件里**。
它的 `call`（以及 `polymorphic_mappings`、`draw`）都先做一次"必要时重载"，所以：

- 改了 `config/routes.rb` 不用重启；
- 但**每个请求**都会过一次 `FileUpdateChecker`（有 mtime 缓存，开销很小）；
- 生产环境不换 `LazyRouteSet`，路由在 boot 时一次性加载——所以"路由表在哪一刻进内存"，开发和生产答案不同。

<details markdown="1">
<summary>English</summary>

`make_routes_lazy` swaps in `LazyRouteSet` during bootstrap, so `call` (and `polymorphic_mappings`, `draw`) reload routes when files changed. Each request pays a cheap mtime check; production keeps the normal route set loaded once at boot.

</details>

## 四、验证

```ruby
# engine_call_probe.rb —— bin/rails runner
app = Rails.application
puts app.class.ancestors.include?(Rails::Engine)     # true
puts app.endpoint.class                               # ActionDispatch::Routing::RouteSet
puts app.env_config.inspect[0, 80]

req = app.send(:build_request, Rack::MockRequest.env_for("/"))
puts req.class                                        # ActionDispatch::Request
puts req.routes.equal?(app.routes)                    # true
puts app.routes.class                                 # LazyRouteSet（开发）/ RouteSet（生产）
```

关键三行：**Application 是 Engine**、**endpoint 是 RouteSet**、**build_request 把 routes 挂到 request 上**。

<details markdown="1">
<summary>English</summary>

The probe confirms Application subclasses Engine, that `endpoint` is the route set, and that `build_request` attaches routes to the request — plus whether the lazy route set is in use.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 中间件读不到某些 env 键 | 它是 `env_config` 之外的键 | 用 `config.middleware` 之前加，或改 `env_config` |
| 改了 routes 必须重启 | 生产环境（非 LazyRouteSet） | 预期行为 |
| 开发改 routes 不生效 | 路由没被 reload | 检查 `reload_routes_unless_loaded` 与文件 mtime |
| engine 挂载后路径多了一层 | `engine_script_name` 与 `mount` 位置 | 检查 `script_name` 与 `mount` 的前缀 |
| 想绕过中间件做测试 | — | 设 `config.endpoint` 或直接 `routes.call(env)` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| A middleware can't see some env key | It isn't in `env_config` | Add it earlier in the stack, or extend `env_config` |
| Route changes require a restart | Production isn't lazy | Expected |
| Dev route edits don't apply | Routes weren't reloaded | Check the reload path and mtimes |
| Mounted engine paths have an extra prefix | `engine_script_name` / `mount` | Inspect the mount prefix |
| Want to bypass middleware in a test | — | Set `config.endpoint`, or call `routes.call(env)` |

</details>

## 参考

- `railties` 8.1.3：`lib/rails/engine.rb`（`call`、`build_request`、`endpoint`、`env_config`、`make_routes_lazy`）、`lib/rails/engine/lazy_route_set.rb`（`call`）。
- [一个请求穿过中间件栈](/posts/rails-request-through-middleware/) · [Rails 8.1 的路由匹配](/posts/rails-routing-gtg/)
- [Rails 源码地图](/learning/rails-source-map/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `railties/lib/rails/engine.rb` | L527-L529 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/engine.rb#L527-L529) |
| `railties/lib/rails/engine.rb` | L532-L535 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/engine.rb#L532-L535) |
| `railties/lib/rails/engine.rb` | L590 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/engine.rb#L590) |
| `railties/lib/rails/engine.rb` | L746-L752 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/engine.rb#L746-L752) |
| `railties/lib/rails/engine/lazy_route_set.rb` | L58-L61 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/engine/lazy_route_set.rb#L58-L61) |

<!-- source-index:end -->
