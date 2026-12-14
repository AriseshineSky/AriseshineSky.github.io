---
title: "Rails 8.1 的路由匹配：没有回溯，只有 GTG 状态集"
date: 2026-12-14 09:55:00 -0600
categories: [rails, internals]
tags: [rails, actionpack, journey, routing, gtg, automaton, performance]
description: >-
  8.1 的 Journey 里已经没有回溯式识别器：Router#serve 先拿候选，再按 verb/约束过滤，最后交给 GTG 的
  memo 扫描逐字节走一遍状态集。glob 与 mount 这类未锚定路由不进 GTG，走正则兜底。本文拆开这条链路，
  并解释"路由优先级"到底由什么决定。
---

> 素材：`actionpack` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[一个请求穿过中间件栈](/posts/rails-request-through-middleware/)——栈的尽头就是这里。

路由常见误解：以为匹配是"按 `config/routes.rb` 的顺序逐条试"。真正的顺序由两件事决定：**`precedence` 排序**与
**GTG 里 memo 的先后**。而 8.1 已经把匹配换成了确定自动机（GTG：generalized transition graph）上的状态集模拟，
没有回溯——这既是性能来源，也解释了为什么某些看似"更具体"的路由不会赢。

## TL;DR

- 入口只有三步：`make_request` → 规范化 `PATH_INFO` → `@router.serve(req)`。
- `serve` 是个循环：`recognize` 交给它一条候选，它 `route.app.serve(req)`，返回头里带 `X-Cascade: pass` 就继续下一条，全不行就 404。
- `recognize` 做四件事：`filter_routes` 拿候选（memos）→ 并入 `custom_routes`（glob/mount，正则匹配）→ 按 verb 与约束 `route.matches?` 过滤 → 按 `precedence` 排序后逐条抽命名捕获。
- GTG 的构造在 `GTG::Builder#transition_table`：对 route 的 AST 做 followpos + 子集构造，产出确定的 dstate 表。
- 匹配是 `GTG::Simulator#memos`：按**字节**扫一遍 path，在接受的 state 上收集 memo——不是逐条 route 试。
- 记忆点：**未锚定的路由（`*glob`、`mount`）不进 GTG**，所以它们的优先级只能靠 `precedence` 与插入顺序。

<details markdown="1">
<summary>English</summary>

A common misconception: routing is not "try each line of `config/routes.rb` in order". The real order comes from **`precedence` sorting** and **memo order inside the GTG**. In 8.1 matching is a deterministic automaton (generalized transition graph) simulated over a state set, with no backtracking — that's where the performance comes from, and it explains why a seemingly more specific route sometimes loses.

- The entry point has three steps: `make_request`, normalise `PATH_INFO`, `@router.serve(req)`.
- `serve` loops: `recognize` hands it a candidate, it calls `route.app.serve(req)`, and a response carrying `X-Cascade: pass` means "try the next one"; otherwise 404.
- `recognize` filters candidates via `memos`, merges `custom_routes` (glob/mount, regex), filters by verb and constraints with `route.matches?`, then sorts by `precedence` and extracts named captures.
- `GTG::Builder#transition_table` builds the deterministic table from the route AST (followpos plus subset construction).
- `GTG::Simulator#memos` scans the path **byte by byte**, collecting memos at accepting states.
- Unanchored routes (`*glob`, `mount`) do not enter the GTG, so their priority relies on `precedence` and insertion order.

</details>

## 一、入口：三步到路由器

```ruby
# actionpack/lib/action_dispatch/routing/route_set.rb:903-907
def call(env)
  req = make_request(env)
  req.path_info = Journey::Router::Utils.normalize_path(req.path_info)
  @router.serve(req)
end
```

源码：`actionpack/lib/action_dispatch/routing/route_set.rb:903-907`。

注意 `normalize_path`：它处理 `//`、结尾斜杠这类差异，所以 `/users/` 与 `/users` 命中同一条路由。
`make_request` 把 env 包成 `ActionDispatch::Request`，后面所有匹配都基于这个对象。

<details markdown="1">
<summary>English</summary>

`call` normalises the path (collapsing `//`, trailing slashes) before delegating to `@router.serve`, and wraps env in `ActionDispatch::Request`. Every later step works on that request object.

</details>

## 二、serve 的循环与 X-Cascade

```ruby
# actionpack/lib/action_dispatch/journey/router.rb:30-42
def serve(req)
  recognize(req) do |route, parameters|
    req.path_parameters = parameters
    req.route = route

    _, headers, _ = response = route.app.serve(req)

    return response unless headers[Constants::X_CASCADE] == "pass"
  end

  [404, { Constants::X_CASCADE => "pass" }, ["Not Found"]]
end
```

源码：`actionpack/lib/action_dispatch/journey/router.rb:30-42`。

`X-Cascade: pass` 是 Rack 的约定：**"这条路由我不处理，继续往下"**。它也是 `mount` 与 engine 能"部分命中"的原因——
engine 内部的 `RouteSet` 没匹配上时返回 pass，外层就继续试下一条。

<details markdown="1">
<summary>English</summary>

`X-Cascade: pass` is the Rack convention for "not mine, keep going" — which is also how a `mount`ed engine can partially match and let the outer router continue.

</details>

## 三、recognize：候选从哪来

```ruby
# actionpack/lib/action_dispatch/journey/router.rb:43-58
def recognize(req, &block)
  req_params  = req.path_parameters
  path_info   = req.path_info
  script_name = req.script_name

  routes = filter_routes(path_info)

  custom_routes.each { |r|
    routes << r if r.path.match?(path_info)
  }

  if req.head?
    routes = match_head_routes(routes, req)
  else
    routes.select! { |r| r.matches?(req) }
  end
```

源码：`actionpack/lib/action_dispatch/journey/router.rb:43-58`。

四个步骤，每一步都可能把候选砍掉：

1. `filter_routes` 用 `simulator.memos(path)` 拿候选（memo 数组，不是布尔）；
2. `custom_routes` 是 glob / mount 这类未锚定路由，用正则单独补进来；
3. `matches?` 过滤 verb 与 constraints（`constraints: { subdomain: ... }` 在这里生效）；
4. 之后按 `precedence` 排序，逐条 `path.match` 抽命名捕获。

`HEAD` 请求有单独分支：Rails 允许它命中 `GET` 路由，所以不能直接沿用 verb 过滤的结果。

<details markdown="1">
<summary>English</summary>

Four steps, each able to drop candidates: `filter_routes` gets memos from the simulator (an array, not a boolean); `custom_routes` adds unanchored glob/mount routes by regex; `matches?` filters verb and constraints; then ordering by `precedence` and extraction of named captures. `HEAD` has its own branch because Rails lets it match `GET` routes.

</details>

## 四、GTG：先建自动机，再逐字节扫

```ruby
# actionpack/lib/action_dispatch/journey/gtg/builder.rb:21
def transition_table
```

源码：`actionpack/lib/action_dispatch/journey/gtg/builder.rb:21`。

`transition_table` 对每条 route 的 AST 做 followpos 计算，再加子集构造，得到**确定的**状态转移表。
匹配时不再"试 route"，而是：

```ruby
# actionpack/lib/action_dispatch/journey/gtg/simulator.rb:31
def memos(string)
```

源码：`actionpack/lib/action_dispatch/journey/gtg/simulator.rb:31`。

`memos` 从 `INITIAL_STATE` 开始，按字节推进 `tt.move(state, string, token, start_index, ...)`，
遇到接受态就收集 memo。两个后果：

- **复杂度与 path 长度线性相关**，与路由条数关系很小（路由多了只是状态表变大）；
- **没有回溯**，所以"先匹配到更长的前缀"这种事不会发生——能匹配什么，在自动机建成时就定了。

<details markdown="1">
<summary>English</summary>

`transition_table` runs followpos plus subset construction over each route AST to produce a deterministic table. Matching then walks the path byte by byte (`memos`), moving the state set and collecting memos at accepting states. Complexity is linear in path length rather than in route count, and there is no backtracking — what can match is fixed when the automaton is built.

</details>

## 五、"路由优先级"到底由什么决定

| 机制 | 管什么 | 你能否影响 |
| --- | --- | --- |
| `precedence` | 同一请求命中多条时的先后 | 间接：靠定义顺序与 `resources` 的生成顺序 |
| GTG memo 顺序 | 同一 path 在自动机里的接受顺序 | 不能，除非改路由形状 |
| `custom_routes` | glob / mount 这类未锚定路由 | 能：它们走正则，顺序按插入 |
| `constraints` | verb、subdomain、自定义 lambda | 能，但只做过滤不做排序 |

实践含义：**想控制优先级，优先改形状（加约束、拆命名空间），而不是指望"写前面就优先"**。
尤其是 `mount` 进来的 engine，它的路由优先级来自挂载点，不是来自 engine 内部的书写顺序。

<details markdown="1">
<summary>English</summary>

Priority comes from four mechanisms: `precedence` (ordering among multiple matches, influenced indirectly by definition order), GTG memo order (not controllable without changing route shapes), `custom_routes` (glob/mount, regex, insertion order), and `constraints` (filtering only, never ordering). Practical rule: control priority by changing the route's *shape* — constraints, namespaces — rather than by relying on "declared earlier wins". Mounted engines inherit priority from the mount point.

</details>

## 六、自检

```bash
# 路由表（含每个 route 的 verb、path、controller#action、名字）
bin/rails routes

# 只看某个 controller
bin/rails routes -c users

# 用 recognize 反查一条路径会命中谁（不经过 HTTP）
bin/rails runner 'p Rails.application.routes.recognize_path("/users/42", method: :get)'
```

`recognize_path` 走的是同一条 `@router.recognize` 链路，所以它给出的结果和线上一致——比自己猜"哪条更具体"可靠。

<details markdown="1">
<summary>English</summary>

`bin/rails routes` prints the table (verb, path, controller#action, name) and `recognize_path` exercises the same `@router.recognize` chain without HTTP, so its answer matches production — far better than guessing which route is "more specific".

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 两条路由都像该匹配，命中了"错"的那条 | 优先级由 precedence + memo 顺序决定 | 用 `recognize_path` 确认，再靠约束或命名空间收窄 |
| `mount` 的 engine 抢了外层的路由 | 挂载点的优先级高于外层后续定义 | 调整 `mount` 位置，或给外层路由加约束 |
| 带 `*glob` 的路由总是兜底 | 未锚定路由不进 GTG，只在 custom_routes 里兜 | 把 glob 放到最后定义，并确认没有更早的正则命中 |
| `HEAD` 请求行为异常 | HEAD 走单独分支，可命中 GET | 用 `recognize_path(method: :head)` 验证 |
| 路由很多但匹配慢 | 不是匹配慢，是自动机重建 | 检查是否在开发环境频繁 reload 路由 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Two plausible routes, the "wrong" one wins | Priority is precedence plus memo order | Verify with `recognize_path`, then narrow with constraints or namespaces |
| A mounted engine steals outer routes | The mount point outranks later definitions | Move the `mount`, or constrain the outer route |
| A `*glob` route always wins or always loses | Unanchored routes bypass the GTG | Declare globs last and check for earlier regex hits |
| `HEAD` behaves oddly | Separate branch, may match `GET` | Verify with `recognize_path(method: :head)` |
| Matching feels slow with many routes | Usually route rebuilding, not matching | Check for reload churn in development |

</details>

## 参考

- `actionpack` 8.1.3：`lib/action_dispatch/routing/route_set.rb`（`call`、`recognize_path`）、`lib/action_dispatch/journey/router.rb`（`serve`、`recognize`）、`journey/gtg/builder.rb`（`transition_table`）、`journey/gtg/simulator.rb`（`memos`）。
- 相关：[Rails 源码地图](/learning/rails-source-map/)、[一个请求穿过中间件栈](/posts/rails-request-through-middleware/)。

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actionpack/lib/action_dispatch/routing/route_set.rb` | L903-L907 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_dispatch/routing/route_set.rb#L903-L907) |
| `actionpack/lib/action_dispatch/journey/router.rb` | L30-L42 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_dispatch/journey/router.rb#L30-L42) |
| `actionpack/lib/action_dispatch/journey/router.rb` | L43-L58 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_dispatch/journey/router.rb#L43-L58) |
| `actionpack/lib/action_dispatch/journey/gtg/builder.rb` | L21 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_dispatch/journey/gtg/builder.rb#L21) |
| `actionpack/lib/action_dispatch/journey/gtg/simulator.rb` | L31 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_dispatch/journey/gtg/simulator.rb#L31) |

<!-- source-index:end -->
