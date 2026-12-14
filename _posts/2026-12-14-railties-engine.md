---
title: "Rails::Engine：gem 怎么变成半个应用"
date: 2026-12-14 13:15:00 -0600
categories: [rails, internals]
tags: [rails, railties, engine, initializers, isolate-namespace, mountable, gems]
description: >-
  Engine 就是"多带一批 initializer 的 Railtie"：它在 bootstrap 前挂 load/autoload/eager 路径，
  在 finisher 前把 config/routes.rb 塞进 routes_reloader，最后用 engines_blank_point 标一个"所有 engine 都跑完了"的空位。
---

> 素材：`railties` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 相关：[initializer 链](/posts/rails-boot-initializers/)（引擎的 initializer 就插在那条链里）、[config.ru 之后](/posts/actionpack-config-ru-engine-call/)（Engine 的 `call`）。

写 gem 的人迟早要写 Engine；读 Rails 的人迟早要搞清"两个 engine 的 initializer 谁先跑"。
答案都在 `engine.rb` 的十几个 `initializer` 声明里——它没有新机制，只是**把 Railtie 的能力组织成一套固定顺序**。

## TL;DR

- Engine 是 `Railtie` 的子类，额外提供：`isolate_namespace`、`routes`、`app_middleware`、`endpoint`、以及一批 initializer。
- 三个"挂路径"的 initializer 都在 `before: :bootstrap_hook`：`set_load_path`（570）、`set_autoload_paths`（577）、`set_eager_load_paths`（585）。
- `make_routes_lazy`（590）在开发环境换 `route_set_class`；`add_routing_paths`（594）把 `config/routes.rb` 塞进 `app.routes_reloader`。
- `add_locales` / `add_view_paths` / `add_mailer_preview_paths` / `add_fixture_paths` 各挂一类路径。
- `engines_blank_point`（655）是**空 initializer**，作用是"所有 engine 的 initializer 都跑完了"的锚点——`before:`/`after:` 可以拿它对位。
- `isolate_namespace`（384）负责常量隔离 + 路由 helper 前缀；它不是 initializer，是类定义时执行的。

<details markdown="1">
<summary>English</summary>

An Engine is a Railtie with extra machinery: `isolate_namespace`, `routes`, `app_middleware`, `endpoint`, and a batch of initializers. Three path initializers run `before: :bootstrap_hook` (load path, autoload paths, eager-load paths); `make_routes_lazy` swaps the route set in development and `add_routing_paths` feeds `config/routes.rb` into the reloader; locales, view paths, mailer previews and fixtures each have their own; and `engines_blank_point` is an empty initializer that marks "all engines have run", giving `before:`/`after:` a stable anchor. `isolate_namespace` runs at class definition time, not in an initializer.

</details>

## 一、Engine 相对 Railtie 多了什么

```ruby
# railties/lib/rails/engine.rb:384
def isolate_namespace(mod)
```

源码：`railties/lib/rails/engine.rb:384`。

```ruby
# :544
def routes(&block)
  @routes ||= config.route_set_class.new_with_config(config)
```

源码：`railties/lib/rails/engine.rb:544-546`。

四样东西：

| 成员 | 作用 |
| --- | --- |
| `isolate_namespace` | 把 engine 的类放进独立命名空间，并给路由 helper 加前缀 |
| `routes` | 每个 engine 有自己的 `RouteSet`（不是全局那张） |
| `app_middleware` | engine 可以往中间件栈里插自己的中间件 |
| `endpoint` | 默认 `routes`，可被 `config.endpoint` 覆盖 |

所以"engine 是半个应用"不是比喻：它有**自己的路由表、自己的中间件、自己的命名空间**，只是共用宿主的进程与连接。

<details markdown="1">
<summary>English</summary>

`isolate_namespace` gives constants and route helpers a prefix; `routes` gives the engine its own route set; `app_middleware` lets it insert middleware; `endpoint` defaults to its routes. That is why an engine is half an application: own routing, own middleware, own namespace, shared process.

</details>

## 二、那些 initializer 都在干什么

```ruby
# :570 / :577 / :585
initializer :set_load_path, before: :bootstrap_hook do |app|
initializer :set_autoload_paths, before: :bootstrap_hook do
initializer :set_eager_load_paths, before: :bootstrap_hook do
```

源码：`railties/lib/rails/engine.rb:570-572`。

三件事、同一个位置（`before: :bootstrap_hook`）：**在 boot 钩子之前把路径都挂好**，这样后续 initializer 与 `to_prepare` 才能找到常量。

```ruby
# :590 / :594
initializer :make_routes_lazy, before: :bootstrap_hook do |app|
initializer :add_routing_paths do |app|
```

源码：`railties/lib/rails/engine.rb:590-592`。

`add_routing_paths` 做的是"把 engine 的 `config/routes.rb` 追加进 `app.routes_reloader`"——这就是 `mount MyEngine::Engine => "/my"` 之后，
宿主能加载到 engine 路由的原因。顺序上它在 `make_routes_lazy` 之后（后者已经把 `route_set_class` 换掉了）。

```ruby
# :655
initializer :engines_blank_point do
```

源码：`railties/lib/rails/engine.rb:655`。

**空 body**，但它是整条链里最有用的锚点：任何"必须等所有 engine 都就绪"的代码，写 `initializer :x, after: :engines_blank_point` 即可，
不用去猜某个具体 engine 的名字。

<details markdown="1">
<summary>English</summary>

The three path initializers all run before the bootstrap hook, so constants are findable later. `add_routing_paths` appends the engine's `config/routes.rb` to `app.routes_reloader` (after `make_routes_lazy` replaced the route set class). `engines_blank_point` has an empty body but is the most useful anchor: anything that must wait for every engine uses `after: :engines_blank_point`.

</details>

## 三、顺序是怎么被保证的

Engine 没有新的排序机制——它复用 [initializer 那套 tsort](/posts/rails-boot-initializers/)：

- 类级 `initializer` 声明进的是**同一条链**（`railties_initializers(super)` 会把每个 railtie 的插进来）；
- `before:` / `after:` 名字是**跨 gem 的插槽**，所以 `after: :engines_blank_point` 能对位于引擎；
- 同名 initializer 不会报错，会各跑一遍——所以自定义 initializer 命名要带命名空间（如 `my_engine.setup`）。

一个小实验：在自定义 engine 里加

```ruby
initializer "my_engine.audit", after: :engines_blank_point do
  Rails.logger.info "all engines ready"
end
```

它一定在所有 engine 的路径/路由挂完之后执行。

<details markdown="1">
<summary>English</summary>

There is no new ordering machinery: class-level `initializer` declarations join the same chain, `before:`/`after:` are cross-gem slots, and duplicate names simply run multiple times — so namespace your initializer names and anchor on `engines_blank_point` when you need "all engines ready".

</details>

## 四、验证

```ruby
# engine_probe.rb —— bin/rails runner
names = Rails.application.initializers.map(&:name)
puts names.grep(/engine|routes|autoload/).inspect
puts names.index(:engines_blank_point) > names.index(:set_autoload_paths)   # true
puts MyEngine::Engine.routes.class
puts MyEngine::Engine.endpoint.equal?(MyEngine::Engine.routes)              # true
```

第二行证明"空位在挂路径之后"；第三、四行证明每个 engine 有自己的 RouteSet。

<details markdown="1">
<summary>English</summary>

The probe lists the engine-related initializers in order, confirms the blank point comes after path setup, and shows each engine owns its route set and endpoint.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| engine 的路由 404 | 没 `mount`，或 `add_routing_paths` 没跑到 | 检查 `mount` 与 `config/routes.rb` 是否存在 |
| 想在所有 engine 就绪后执行 | 缺锚点 | `after: :engines_blank_point` |
| 两个 engine 的 initializer 顺序不定 | 都用了相同名字 | 命名空间化，并显式 `before:`/`after:` |
| 常量冲突 | 没用 `isolate_namespace` | 加上，或改命名空间 |
| engine 的中间件不生效 | 插到了 `app_middleware` 之外 | 用 `config.middleware` 或 `app_middleware` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Engine routes 404 | Not mounted, or routing paths never added | Check `mount` and the engine's routes file |
| Need to run after all engines | No anchor | Use `after: :engines_blank_point` |
| Engine initializer order is unstable | Duplicate names | Namespace them and add edges |
| Constant conflicts | No `isolate_namespace` | Isolate, or rename |
| Engine middleware ignored | Not registered | Use `config.middleware` / `app_middleware` |

</details>

## 参考

- `railties` 8.1.3：`lib/rails/engine.rb`（`isolate_namespace`、`routes`、initializer 清单、`engines_blank_point`）。
- [Rails 怎么启动](/posts/rails-boot-initializers/) · [config.ru 之后](/posts/actionpack-config-ru-engine-call/)
- [Rails 源码地图](/learning/rails-source-map/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `railties/lib/rails/engine.rb` | L384 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/engine.rb#L384) |
| `railties/lib/rails/engine.rb` | L544-L546 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/engine.rb#L544-L546) |
| `railties/lib/rails/engine.rb` | L570-L572 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/engine.rb#L570-L572) |
| `railties/lib/rails/engine.rb` | L590-L592 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/engine.rb#L590-L592) |
| `railties/lib/rails/engine.rb` | L655 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/engine.rb#L655) |

<!-- source-index:end -->
