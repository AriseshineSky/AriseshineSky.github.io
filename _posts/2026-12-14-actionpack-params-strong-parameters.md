---
title: "参数与 Strong Parameters：三次合并、一次裁剪，以及 8.x 的 expect"
date: 2026-12-14 12:10:00 -0600
categories: [rails, internals]
tags: [rails, actionpack, strong-parameters, params, mass-assignment, security, validation]
description: >-
  params 不是 Rack 给的 hash，而是 request_parameters.merge(query_parameters).merge!(path_parameters) 的结果，
  且会被缓存进 env。Strong Parameters 在它之上做一次递归裁剪：permit 返回新对象、丢掉未声明键，
  而 8.x 更推荐 expect（更严格的类型检查）。
---

> 素材：`actionpack` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 相关：[从路由到 action](/posts/rails-route-to-action/)（参数从哪一步进 controller）、[ActiveModel 的验证](/posts/activemodel-validations/)（裁剪之后才是验证）。

`params` 是 Rails 里被用得最多、被读得最少的对象。它其实只有三件事：**合并三种来源、缓存进 env、再被 Strong Parameters 裁剪一次**。
搞清合并顺序与 `permit` 的语义，就不会再写出 `params[:user][:admin] = true` 这类漏洞。

## TL;DR

- `parameters` = `request_parameters.merge(query_parameters)` 再 `merge!(path_parameters)`，**路由参数最后覆盖**，结果缓存进 `action_dispatch.request.parameters`。
- `path_parameters=` 会**先删掉缓存**再写——所以"改了路由参数却还读到旧 params"不会发生。
- `ActionController::Metal#params` 只是 `@_params ||= request.parameters`，没有任何过滤。
- `permit` 返回**新的** `Parameters`（`permitted?` 为 true）并按 filter 递归裁剪；没声明的 key 被丢弃并记录为 unpermitted。
- 8.x 推荐 `expect`（`strong_parameters.rb:772`）：它同时做 require 与 permit，且**类型检查更严格**（数组要写成 `[[:key]]` 才会接受数组）。
- `always_permitted_parameters` 默认是 `%w(controller action)`——这就是为什么这两个键从来不需要 permit。

<details markdown="1">
<summary>English</summary>

`params` merges three sources (`request_parameters.merge(query_parameters)` then `merge!(path_parameters)`, so routing wins), caches the result in `env`, and is then filtered by Strong Parameters. `path_parameters=` deletes the cache before writing, so stale merges can't happen. `permit` returns a **new** permitted object and recursively drops undeclared keys; 8.x prefers `expect`, which does require-plus-permit with stricter type checks (arrays need `[[:key]]`). `always_permitted_parameters` defaults to `%w(controller action)`.

</details>

## 一、三次合并与一次缓存

```ruby
# actionpack/lib/action_dispatch/http/parameters.rb:52-64
def parameters
  params = get_header("action_dispatch.request.parameters")
  return params if params

  params = begin
             request_parameters.merge(query_parameters)
           rescue EOFError
             query_parameters.dup
           end
  params.merge!(path_parameters)
  set_header("action_dispatch.request.parameters", params)
  params
end
alias :params :parameters
```

源码：`actionpack/lib/action_dispatch/http/parameters.rb:52-64`。

三个来源的优先级从低到高：**body（request_parameters）→ query → path**。
所以 `?controller=admin` 这种注入在路由命中之后无效——路由参数最后写入（这也是组件页里"路由参数永远最后覆盖"那条说法的出处）。

两个附带信息：

- `rescue EOFError`：body 解析失败时退回 query（请求体坏了不该让整个请求 500）；
- **结果被缓存进 env**：一次请求内重复读 `params` 不会重复解析，但也意味着**你改了不会自动生效**（除非直接改 hash）。

`path_parameters=`（`:67-80`）第一行是 `@env.delete("action_dispatch.request.parameters")`——**先失效缓存再写**，
所以路由重写之后 `params` 会重新合并。

<details markdown="1">
<summary>English</summary>

Priority is body < query < path, so `?controller=admin` cannot override routing. The `EOFError` rescue falls back to query when the body can't be parsed, and the merged result is cached in `env` — one request reads it once, and mutations don't propagate unless you touch the hash itself. `path_parameters=` deletes the cached key before writing, which is why a route rewrite is visible on the next `params` call.

</details>

## 二、permit：返回新对象、递归裁剪

```ruby
# actionpack/lib/action_controller/metal/strong_parameters.rb:668-670
def permit(*filters)
  permit_filters(filters, on_unpermitted: self.class.action_on_unpermitted_parameters, explicit_arrays: false)
end
```

源码：`actionpack/lib/action_controller/metal/strong_parameters.rb:668-670`。

`permit` 的语义有三条硬设定：

1. **不修改原对象**，返回一个新的 `Parameters`（`permitted? == true`）；
2. 只保留 filter 里声明的键，嵌套 hash 需要写成 `user: [:name, :email]`；
3. 没声明的键**被丢弃**，并按 `action_on_unpermitted_parameters` 记录或抛错（`:log` / `:raise` / `false`）。

`always_permitted_parameters`（`:263`）默认 `%w(controller action)`，所以这两个键不需要 permit——
这也是"为什么 `params.permit(:controller)` 看起来多余"的原因。

`require`（`:519`）只检查存在性：缺 key 抛 `ParameterMissing`，但**不检查类型**。

<details markdown="1">
<summary>English</summary>

`permit` doesn't mutate: it returns a new permitted object, keeps only declared keys (nested hashes need explicit key lists), and drops the rest while reporting them per `action_on_unpermitted_parameters`. `always_permitted_parameters` defaults to controller/action. `require` only checks presence — it never validates type.

</details>

## 三、8.x 的 expect 与旧写法的差别

```ruby
# :772 / :786
def expect(*filters)
def expect!(*filters)
```

源码：`actionpack/lib/action_controller/metal/strong_parameters.rb:772`。

文档里明确写了 `expect` 是**推荐的写法**，原因是 `require(...).permit(...)` 的两步写法有一个安全缺口：
`require` 通过之后、`permit` 之前，参数类型可能不是你假设的（比如传了字符串而不是 hash），从而触发 500。

`expect` 把两步合成一步，并且**对类型更严格**：

| 输入 | `expect(user: [:name])` | 说明 |
| --- | --- | --- |
| `{ user: { name: "x" } }` | ✅ | 单个对象 |
| `{ user: [{ name: "x" }] }` | ❌ `ParameterMissing` | 要数组必须写 `user: [[:name]]` |
| `{ user: "x" }` | ❌ | 不是 hash |

`expect!` 在失败时抛 `ParameterMissing`（而不是返回 nil），适合"缺了就该 400"的场景。

<details markdown="1">
<summary>English</summary>

The docs call `expect` the preferred API because `require(...).permit(...)` leaves a gap: between the two calls the value may not be the shape you assumed, producing a 500. `expect` fuses them and is stricter — an array must be declared as `[[:key]]`, and a scalar where a hash is expected fails. `expect!` raises instead of returning nil.

</details>

## 四、验证

```ruby
# params_probe.rb —— bin/rails runner（用一个 controller 实例）
c = UsersController.new
req = ActionDispatch::TestRequest.create
req.query_parameters = { "role" => "admin" }
req.request_parameters = { "user" => { "name" => "x", "role" => "admin" } }
req.path_parameters = { controller: "users", action: "create", role: "member" }
c.set_request!(req)

p c.params[:role]                       # "member"（path 覆盖 query）
p c.params.permit(user: [:name]).to_h   # {"user" => {"name" => "x"}}
p c.params.permit(user: [:name]).permitted?
p c.params.expect(user: [:name]).to_h rescue p $!.class
```

三行结论：**path 赢**、**permit 丢掉未声明键**、**expect 对形状更严格**。

<details markdown="1">
<summary>English</summary>

The probe shows path parameters winning, `permit` dropping undeclared keys, and `expect` rejecting shapes that `permit` would silently accept.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 表单参数被丢弃 | `permit` 没声明该键（或嵌套层级不对） | 用 `params.expect(...)` 写清结构 |
| 生产看不到 unpermitted 日志 | `action_on_unpermitted_parameters` 在非 local 环境是 `false` | 需要时显式设 `:log` |
| 参数里出现 `controller`/`action` | 这两个是 always permitted | 不是漏洞，但别直接透传给模型 |
| `require` 通过了却 500 | 类型不是预期的 hash | 改用 `expect`（类型更严格） |
| 改了 `path_parameters` 但 `params` 没变 | 缓存还在（手动改 env 时） | 通过 `path_parameters=` 赋值，或清掉 `action_dispatch.request.parameters` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Form params dropped | `permit` didn't declare the key (or nesting is wrong) | Use `params.expect(...)` to state the shape |
| No unpermitted logs in production | The setting is `false` outside local env | Enable `:log` explicitly if needed |
| `controller`/`action` appear in params | They're always permitted | Expected — just don't pass them to models |
| `require` passes, then a 500 | The value isn't the expected hash | Switch to `expect` |
| `path_parameters` change isn't visible | The cached merge is stale | Assign via `path_parameters=` |

</details>

## 参考

- `actionpack` 8.1.3：`lib/action_dispatch/http/parameters.rb`（`parameters`、`path_parameters=`）、`lib/action_controller/metal/strong_parameters.rb`（`permit`、`require`、`expect`、`always_permitted_parameters`）、`lib/action_controller/metal.rb`（`params`）。
- [从路由到 action](/posts/rails-route-to-action/) · [Action Pack 源码研究](/learning/rails-actionpack/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `strong_parameters.rb` | L772 | [查看](https://github.com/rails/rails/blob/v8.1.3/strong_parameters.rb#L772) |
| `actionpack/lib/action_dispatch/http/parameters.rb` | L52-L64 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_dispatch/http/parameters.rb#L52-L64) |
| `actionpack/lib/action_controller/metal/strong_parameters.rb` | L668-L670 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_controller/metal/strong_parameters.rb#L668-L670) |
| `actionpack/lib/action_controller/metal/strong_parameters.rb` | L772 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_controller/metal/strong_parameters.rb#L772) |

<!-- source-index:end -->
