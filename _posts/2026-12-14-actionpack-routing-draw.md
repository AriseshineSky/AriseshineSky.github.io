---
title: "routes.rb 是怎么被执行的：draw 的三个动作与一次 instance_exec"
date: 2026-12-14 14:10:00 -0600
categories: [rails, internals]
tags: [rails, actionpack, routing, route-set, mapper, named-routes, reloading]
description: >-
  RouteSet#draw 只做三件事：clear!（重载时）、eval_block（把 config/routes.rb 的 block instance_exec 到 Mapper 上）、
  finalize!（补跑 engine append 的 block，只跑一次）。命名路由与重复检测都在 add_route 里。
---

> 素材：`actionpack` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 相关：[路由匹配](/posts/rails-routing-gtg/)（匹配那侧）、[Engine](/posts/railties-engine/)（engine 的 routes 怎么插进来）。

`config/routes.rb` 里那句 `Rails.application.routes.draw do ... end` 看起来像一个 DSL 文件，其实只是**一个被 `instance_exec` 的 block**。
理解这一点，"为什么重载会清掉我的自定义路由""为什么 `resources` 生成的名字重复会报错""为什么 engine 的 block 只跑一次"都有答案。

## TL;DR

- `draw`（`:457`）三步：`clear!`（除非禁用了清理）→ `eval_block(block)` → `finalize!`（除非禁用）。
- `eval_block`（`:472`）做的是 `Mapper.new(self)` + `instance_exec(&block)`，所以 block 里的 `get`/`resources` 都是 Mapper 的方法。
- `finalize!`（`:482`）把 `@append` 里的 block（engine 追加的）跑一遍，并用 `@finalized` 保证**只跑一次**。
- `clear!`（`:489`）清空 `named_routes`/`set`/`formatter`/`@polymorphic_mappings`，然后**重跑 `@prepend`**。
- `add_route`（`:643`）校验名字格式与重复，把 route 塞进 `@set`，再登记到 `named_routes`。
- 所以开发环境改 routes 的代价是"清空 + 重新执行整个 block"，不是增量修改。

<details markdown="1">
<summary>English</summary>

`draw` clears (unless disabled), evaluates the block through a `Mapper` with `instance_exec`, then finalizes the appended blocks once. `eval_block` is where the DSL becomes method calls; `add_route` validates names, adds to the route set and registers the named route. Reloading therefore rebuilds the whole table rather than patching it.

</details>

## 一、draw：三步

```ruby
# actionpack/lib/action_dispatch/routing/route_set.rb:457-462
def draw(&block)
  clear! unless @disable_clear_and_finalize
  eval_block(block)
  finalize! unless @disable_clear_and_finalize
  nil
end
```

源码：`actionpack/lib/action_dispatch/routing/route_set.rb:457-462`。

三个动作各有分工：

| 动作 | 时机 | 作用 |
| --- | --- | --- |
| `clear!` | 每次 draw（首次除外也有开销） | 清空旧表，重跑 prepend 的 block |
| `eval_block` | 总是 | 执行 `config/routes.rb` 的 block |
| `finalize!` | 每次 draw | 补跑 `@append`（engine 的），只一次 |

`@disable_clear_and_finalize` 是给 engine 用的：engine 在宿主 draw 过程中追加 block 时，不能触发清理。

<details markdown="1">
<summary>English</summary>

`clear!` wipes and replays prepended blocks, `eval_block` runs the file's block, and `finalize!` replays appended (engine) blocks exactly once. `@disable_clear_and_finalize` exists so engines can append while the host is drawing.

</details>

## 二、eval_block：DSL 的真身

```ruby
# :472-480
def eval_block(block)
  mapper = Mapper.new(self)
  if default_scope
    mapper.with_default_scope(default_scope, &block)
  else
    mapper.instance_exec(&block)
  end
end
```

源码：`actionpack/lib/action_dispatch/routing/route_set.rb:472-480`。

`instance_exec` 是关键：**block 里的 `self` 变成 Mapper 实例**，所以 `get "/x"` 调的是 `Mapper#get`，`resources` 调的是 `Mapper#resources`。
`default_scope`（`scope` 包裹或 engine 的 `isolate_namespace`）会先套一层，所以 block 里的路径自动带前缀。

一路往下：

```text
eval_block → Mapper#match (:1837) → Mapper#add_route (:2195) → Mapping.build (:90) → RouteSet#add_route (:643)
```

源码：`actionpack/lib/action_dispatch/routing/route_set.rb:643-656`。

`Mapping.build` 负责把 `path` 解析成 Journey AST（`Journey::Parser.parse`），并绑定 controller/action/约束。

<details markdown="1">
<summary>English</summary>

`instance_exec` rebinds `self` to the Mapper, so the DSL is just method calls; `default_scope` applies engine/scope prefixes. The chain goes match → add_route → Mapping.build (which parses the path into a Journey AST) → RouteSet#add_route.

</details>

## 三、add_route：命名与重复

```ruby
# :643-656
def add_route(mapping, name)
  raise ArgumentError, "Invalid route name: '#{name}'" unless name.blank? || name.to_s.match(/^[_a-z]\w*$/i)

  if name && named_routes[name]
    raise ArgumentError, "Invalid route name, already in use: '#{name}' \n" ...
  end

  route = @set.add_route(name, mapping)
  named_routes[name] = route if name
```

三个检查/登记：

1. **名字必须是合法标识符**（`/^[_a-z]\w*$/i`），否则 `ArgumentError`；
2. **重名直接抛错**（就是那句"you may have defined two routes with the same name"），所以 `resources :posts` 之后不能再手动 `get ..., as: :posts`；
3. `named_routes` 是 `NamedRouteCollection`，为每个名字生成 `xxx_path`/`xxx_url`。

还有一条弃用警告：**路径里用动态 `:controller` 段**（`/:controller/:action`）在 Rails 9 会移除。

<details markdown="1">
<summary>English</summary>

Names must be valid identifiers, duplicates raise immediately (so a manual `as:` can't reuse a `resources` name), and `named_routes` builds the `_path`/`_url` helpers. Dynamic `:controller` segments are deprecated.

</details>

## 四、clear! 与 reload

```ruby
# :489-496
def clear!
  @finalized = false
  named_routes.clear
  set.clear
  formatter.clear
  @polymorphic_mappings.clear
  @prepend.each { |blk| eval_block(blk) }
end
```

源码：`actionpack/lib/action_dispatch/routing/route_set.rb:489-496`。

四张表被清：命名路由、Journey 的 route set、formatter（path/url 生成）、多态映射。
注意 **`@prepend` 会重跑**——这是 `prepend` 的语义："每次都先执行"。`@append` 不在这里跑（它属于 `finalize!`）。

所以开发环境改 `routes.rb` 是"**整表重建**"：所有 helper 方法重新定义（旧的不会删，只是被覆盖），`route_set` 换新对象。
这也是为什么"路由很多时首次请求慢"——重建成本与路由数量成正比。

<details markdown="1">
<summary>English</summary>

`clear!` empties four structures (named routes, the route set, the formatter, polymorphic mappings) and replays prepended blocks. `@append` is handled by `finalize!`. Reloading rebuilds the entire table, so cost scales with route count.

</details>

## 五、验证

```ruby
# routes_probe.rb —— bin/rails runner
set = Rails.application.routes
puts set.named_routes.names.size            # 命名路由数量
puts set.routes.size                        # Journey 里的 route 数
puts set.named_routes.respond_to?(:users_path)

# 手动 draw 一次，观察数量变化
before = set.routes.size
set.draw { get "/probe", to: "probe#index", as: :probe }
puts set.routes.size - before               # +1
puts set.named_routes.respond_to?(:probe_path)  # true
```

第二段在开发环境会**重建整张表**——所以 `before/after` 的差是 1，但耗时是整表级的。

<details markdown="1">
<summary>English</summary>

The probe prints route counts and then draws one extra route, showing the +1 and the new named helper — while the underlying work is a full rebuild.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 路由重名报错 | `add_route` 的重复检查 | 改 `as:`，或用 `resources` 的 `only/except` |
| helper 方法名冲突 | `named_routes` 后定义覆盖前者 | 改名或加前缀（`scope as:`） |
| engine 的路由重复出现 | 自行调了 `draw` 且没禁用清理 | 用 `append`/`prepend`，别在宿主 draw 里手动 draw |
| 开发环境首次请求慢 | `clear!` + 整表重建 | 预期；路由多时考虑拆分 |
| 动态 `:controller` 段告警 | Rails 9 将移除 | 改成显式 controller |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Duplicate route name | `add_route`'s check | Rename `as:`, or restrict `resources` |
| Helper name collisions | Later definition wins | Rename, or prefix with `scope as:` |
| Engine routes duplicated | Manual `draw` without disabling clear | Use `append`/`prepend` |
| Slow first request in dev | Full rebuild | Expected; split large route files |
| Dynamic `:controller` warning | Removed in Rails 9 | Use explicit controllers |

</details>

## 参考

- `actionpack` 8.1.3：`lib/action_dispatch/routing/route_set.rb`（`draw`、`eval_block`、`finalize!`、`clear!`、`add_route`）、`lib/action_dispatch/routing/mapper.rb`（`match`、`add_route`、`Mapping.build`）。
- [Rails 8.1 的路由匹配](/posts/rails-routing-gtg/) · [Engine](/posts/railties-engine/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actionpack/lib/action_dispatch/routing/route_set.rb` | L457-L462 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_dispatch/routing/route_set.rb#L457-L462) |
| `actionpack/lib/action_dispatch/routing/route_set.rb` | L472-L480 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_dispatch/routing/route_set.rb#L472-L480) |
| `actionpack/lib/action_dispatch/routing/route_set.rb` | L489-L496 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_dispatch/routing/route_set.rb#L489-L496) |
| `actionpack/lib/action_dispatch/routing/route_set.rb` | L643-L656 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_dispatch/routing/route_set.rb#L643-L656) |

<!-- source-index:end -->
