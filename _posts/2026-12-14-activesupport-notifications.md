---
title: "ActiveSupport::Notifications：没人订阅时它几乎不花钱"
date: 2026-12-14 09:40:00 -0600
categories: [rails, internals]
tags: [rails, activesupport, instrumentation, notifications, profiling, sql-active-record, subscribers]
description: >-
  instrument 的第一行是 notifier.listening?(name)：没有订阅者时它直接 yield，连计时都不做。有人订阅时才会
  build handle、读 CLOCK_MONOTONIC、记异常、发事件。本文拆开这条路径、两种 block 签名、Subscriber 的命名约定，
  以及 sql.active_record 的 payload 到底给了什么。
---

> 素材：`activesupport` 与 `activerecord` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[一个请求穿过中间件栈](/posts/rails-request-through-middleware/)——栈里的耗时就是从这儿来的。

Rails 的性能分析几乎都走同一扇门：`ActiveSupport::Notifications`。它有三个名字（`instrument` / `subscribe` / `Subscriber`），
一个事件对象，和一条**被低估的优化**——没人订阅时，`instrument` 不测量、不建对象、只把 block 执行一遍。

## TL;DR

- `instrument` 的第一行是 `if notifier.listening?(name)`：**没人订阅就只 `yield`**，不取时间、不建事件对象。
- 有人订阅时才 `build_handle` → `start` → `yield` → `ensure finish`；计时用 `Process.clock_gettime(Process::CLOCK_MONOTONIC, :float_millisecond)`。
- block 抛异常时，`payload[:exception]` 与 `payload[:exception_object]` 会被写进事件，然后**原样再抛**——所以订阅者能看到失败的调用。
- `subscribe` 收 String 或 Regexp；block 收 1 个参数（Event 对象）或 5 个（`name, start, finish, id, payload`）。
- `ActiveSupport::Subscriber` 是类式写法：`attach_to :action_controller` + `def process_action(event)`，方法名 `xxx` 对应事件 `xxx.action_controller`。
- Fanout 遍历订阅者时**逐个 rescue 再聚合后抛**：一个订阅者炸了不会阻止其它订阅者执行，但异常最终仍会冒泡（多个时包成 `InstrumentationSubscriberError`）。
- `sql.active_record` 的 payload 有 `sql`、`name`、`binds`、`type_casted_binds`、`cached`、`connection_id` 等字段——`connection_id` 是定位"谁占着连接"的关键。

<details markdown="1">
<summary>English</summary>

Almost all Rails profiling goes through `ActiveSupport::Notifications`: three names (`instrument`, `subscribe`, `Subscriber`), one event object, and one underrated optimization — **with no subscribers, `instrument` measures nothing and only runs the block**.

- `instrument` starts with `if notifier.listening?(name)`; nobody listening means a bare `yield`.
- With listeners it does `build_handle` → `start` → `yield` → `ensure finish`, timing with `Process::CLOCK_MONOTONIC` in float milliseconds.
- On an exception the payload gets `:exception` and `:exception_object`, and the error is re-raised — subscribers can see failures.
- `subscribe` takes a String or Regexp; the block receives either one Event or five positional arguments.
- `ActiveSupport::Subscriber` maps `def process_action(event)` to `process_action.action_controller`.
- Fanout rescues each subscriber so the rest still run, then **re-raises the collected failures** (`InstrumentationSubscriberError` when several).
- `sql.active_record` carries `sql`, `name`, `binds`, `type_casted_binds`, `cached` and `connection_id` — the last one identifies the connection.

</details>

## 一、instrument 的成本模型

```ruby
# activesupport/lib/active_support/notifications.rb:208-214
def instrument(name, payload = {})
  if notifier.listening?(name)
    instrumenter.instrument(name, payload) { yield payload if block_given? }
  else
    yield payload if block_given?
  end
end
```

源码：`activesupport/lib/active_support/notifications.rb:208-214`。

这一行 `listening?` 决定了整个成本模型：**框架可以在热路径上到处 `instrument`，代价是没人订阅时的一次 hash 查询**。
所以看到 `instrument("sql.active_record")` 包着每一次查询不要惊讶——它默认是近乎免费的。

有人订阅之后才走真正的测量：

```ruby
# activesupport/lib/active_support/notifications/instrumenter.rb:54-68
def instrument(name, payload = {})
  handle = build_handle(name, payload)
  handle.start
  begin
    yield payload if block_given?
  rescue Exception => e
    payload[:exception] = [e.class.name, e.message]
    payload[:exception_object] = e
    raise e
  ensure
    handle.finish
  end
```

源码：`activesupport/lib/active_support/notifications/instrumenter.rb:54-68`。

两个细节：`ensure` 保证失败的调用也发事件（调试时非常有用），而 `rescue Exception` 说明**连 `Interrupt`、`SystemExit` 都会进事件**。

计时用的是单调时钟：

```ruby
# :204
Process.clock_gettime(Process::CLOCK_MONOTONIC, :float_millisecond)
```

源码：`activesupport/lib/active_support/notifications/instrumenter.rb:200-206`。

这就是为什么它不受系统时间调整影响——`Time.now` 会跳，`CLOCK_MONOTONIC` 不会。

<details markdown="1">
<summary>English</summary>

The `listening?` check is the whole cost model: frameworks can instrument hot paths for the price of a hash lookup when nobody listens. With listeners, `instrument` builds a handle, starts, yields, records `:exception` / `:exception_object` on failure (via `rescue Exception`, so even `Interrupt` is captured), re-raises, and finishes in `ensure` — meaning failed calls still emit events.

Timing uses `Process::CLOCK_MONOTONIC` in float milliseconds, which is why it is immune to wall-clock adjustments.

</details>

## 二、两种订阅签名

```ruby
# 5 个参数：name, start, finish, id, payload
ActiveSupport::Notifications.subscribe("sql.active_record") do |name, started, finished, id, payload|
  next if payload[:cached]
  if (finished - started) > 100
    puts "#{(finished - started).round(1)}ms #{payload[:sql][0, 80]}"
  end
end

# 1 个参数：Event 对象（自带 name / time / transaction_id / payload / duration）
ActiveSupport::Notifications.subscribe(/render/) do |event|
  puts "#{event.name} #{(event.end - event.start).round(2)}ms"
end
```

`subscribe` 也接受正则，所以 `/render/` 能一次覆盖 `render_template`、`render_partial`、`render_collection`。

<details markdown="1">
<summary>English</summary>

A five-argument block gets `name, start, finish, id, payload`; a one-argument block gets an `Event` with `name`, `time`, `transaction_id`, `payload` and duration helpers. Passing a Regexp subscribes to every matching event, so `/render/` covers `render_template`, `render_partial` and `render_collection` at once.

</details>

## 三、Subscriber：把订阅写成类

```ruby
class SlowSqlSubscriber < ActiveSupport::Subscriber
  attach_to :sql          # 命名空间
  def active_record(event) # → sql.active_record
    # ...
  end
end
```

`attach_to` 在 `activesupport/lib/active_support/subscriber.rb:35` 记录命名空间并遍历已有方法注册；之后新加的方法由 `method_added`（`:69`）自动挂上。
命名规则是 `def <event>_<namespace>` 的反向：**方法名 + 命名空间拼出事件名**。好处是订阅者能继承、能复用、能被显式卸载（`detach_from`）。

<details markdown="1">
<summary>English</summary>

`attach_to` records the namespace and registers every existing method; methods added later are hooked by `method_added`. The method name plus namespace form the event name (`def active_record(event)` under `attach_to :sql` → `sql.active_record`), which gives subscribers inheritance, reuse and explicit detachment.

</details>

## 四、Fanout：先跑完，再把异常抛出来

`Fanout#publish`（`activesupport/lib/active_support/notifications/fanout.rb:311`）遍历匹配的订阅者时，会经过
`iterate_guarding_exceptions`（`:20-45`），它分三种情况：

| 订阅者数量 | 行为 |
| --- | --- |
| 0 | 什么都不做 |
| 1 | **不 rescue**，异常原样冒出 |
| ≥2 | 逐个 `rescue Exception` 收集，跑完后再抛：单个异常直接抛它，多个包成 `InstrumentationSubscriberError`（带 `exceptions` 数组与第一个异常作为 `cause`） |

所以准确的说法是：**一个订阅者炸了不会阻止其它订阅者执行，但不会静默**——异常最终仍会冒泡到 `instrument` 的调用点。
这意味着两件事：订阅者里的异常会打断正在被观测的那段代码（除非它自己 rescue），而且多个订阅者的异常会合并成一个，
真实错误藏在 `exceptions` 里。写生产订阅者时，第一条规矩仍然是**自己 rescue 并记日志**，但理由是"别影响业务代码"，不是"框架会吞"。

源码：`activesupport/lib/active_support/notifications/fanout.rb:20-45`。

<details markdown="1">
<summary>English</summary>

Fanout publishes through `iterate_guarding_exceptions`, which branches on count: zero does nothing, one does **not** rescue (the exception propagates), and two or more rescue each subscriber, finish the loop, then re-raise — a single failure as itself, several wrapped in `InstrumentationSubscriberError` carrying `exceptions` and the first as `cause`. So a broken subscriber neither blocks the others nor stays silent; subscriber exceptions still reach the `instrument` call site, which is why production subscribers rescue and log themselves.

</details>

## 五、`sql.active_record` 给了什么

```ruby
# activerecord/lib/active_record/connection_adapters/abstract_adapter.rb:1205-1215
def log(sql, name = "SQL", binds = [], type_casted_binds = [], async: false, allow_retry: false, &block)
  ...
  payload = {
    sql:               sql,
    ...
    binds:             binds,
    type_casted_binds: type_casted_binds,
```

源码：`activerecord/lib/active_record/connection_adapters/abstract_adapter.rb:1205-1215`。

实际 payload 里还有 `name`（`User Load`、`SCHEMA`、`TRANSACTION`）、`cached`（QueryCache 命中时为真）、以及 **`connection_id`**。
最后一个是排查连接池问题的关键：`stat` 只告诉你"有几条连接被占"，`connection_id` 告诉你"这条 SQL 是哪条连接跑的"。

事件名本身在 `activerecord/lib/active_record/connection_adapters/abstract_adapter.rb:1207` 注册（`"sql.active_record"`），所以订阅它和订阅 `render` 没有区别——都是同一个 Fanout。

<details markdown="1">
<summary>English</summary>

The payload carries `sql`, `name` (`User Load`, `SCHEMA`, `TRANSACTION`), `binds`, `type_casted_binds`, `cached` (QueryCache hit) and `connection_id`. The last one is the missing half of pool debugging: `stat` says how many connections are held, `connection_id` says which connection ran a statement. The event name is registered in the same `log` method, so subscribing to it is no different from subscribing to `render`.

</details>

## 六、三种立刻能用的诊断

```ruby
# 1) 慢 SQL（排除缓存命中）
ActiveSupport::Notifications.subscribe("sql.active_record") do |_, s, f, _, p|
  next if p[:cached] || p[:name] == "SCHEMA"
  warn "#{(f - s).round(1)}ms #{p[:sql][0, 120]}" if f - s > 100
end

# 2) 每个 controller action 的耗时分布（按 action 聚合）
ActiveSupport::Notifications.subscribe("process_action.action_controller") do |_, s, f, _, p|
  key = "#{p[:controller]}##{p[:action]}"
  STATS[key] = (STATS[key] || []).push(f - s)
end

# 3) 视图渲染慢在哪一层
ActiveSupport::Notifications.subscribe(/render_/) do |e|
  slow = e.end - e.start
  warn "#{e.name} #{slow.round(1)}ms #{e.payload[:identifier]}" if slow > 50
end
```

这套写法比在中间件里手写计时更好：**事件已经带好了上下文**（controller/action/SQL/identifier），你不用自己拼。

<details markdown="1">
<summary>English</summary>

Three patterns worth keeping: slow SQL with `cached`/`SCHEMA` filtered out; per-action latency aggregation over `process_action.action_controller`; and render-layer timing over `/render_/` using `payload[:identifier]`. They beat hand-rolled middleware timers because the events already carry context.

</details>

## 要做什么

| 场景 | 动作 |
| --- | --- |
| 想知道框架里到底有哪些事件 | 在 boot 后打 `ActiveSupport::Notifications.notifier.listeners_for('sql.active_record')`，或从 `instrument` 的调用点反查 |
| 订阅者异常打断了业务代码 | 异常会冒泡（多个包成 `InstrumentationSubscriberError`） | 在订阅块内自己 `rescue` 并记录，别让它影响被观测的代码 |
| 生产开订阅后变慢 | 订阅的写法要在热路径上尽量轻（别在 `sql.active_record` 里做 JSON 序列化） |
| 定位连接泄漏 | 用 `payload[:connection_id]` 关联到具体请求 |
| 想看某个中间件耗时 | 中间件需要 `build_instrumented` 才有 `process_middleware.action_dispatch` 事件 |

<details markdown="1">
<summary>English</summary>

| Situation | Action |
| --- | --- |
| Want to know which events exist | Inspect `listeners_for('sql.active_record')` after boot, or work back from `instrument` call sites |
| A subscriber exception breaks the observed code | Exceptions propagate (wrapped when several) | Rescue and log inside the block |
| Production got slower after subscribing | Keep subscribers cheap on hot paths (no JSON serialisation inside `sql.active_record`) |
| Tracking a connection leak | Correlate `payload[:connection_id]` with the request |
| Want per-middleware timing | Middleware must be instrumented (`process_middleware.action_dispatch`) |

</details>

## 参考

- `activesupport` 8.1.3：`lib/active_support/notifications.rb`（`instrument`、`subscribe`、`instrumenter`）、`notifications/instrumenter.rb`（计时与异常）、`notifications/fanout.rb`（publish 与逐个 rescue）、`subscriber.rb`（`attach_to`、`method_added`）。
- `activerecord` 8.1.3：`lib/active_record/connection_adapters/abstract_adapter.rb`（`log` 的 payload 与事件名）。
- 下一篇：[AttributeSet 与脏检查](/posts/activemodel-attribute-set-dirty/)——`changes_to_save` 决定了写哪些列。

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activesupport/lib/active_support/notifications.rb` | L208-L214 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/notifications.rb#L208-L214) |
| `activesupport/lib/active_support/notifications/instrumenter.rb` | L54-L68 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/notifications/instrumenter.rb#L54-L68) |
| `activesupport/lib/active_support/notifications/instrumenter.rb` | L200-L206 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/notifications/instrumenter.rb#L200-L206) |
| `activesupport/lib/active_support/subscriber.rb` | L35 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/subscriber.rb#L35) |
| `activesupport/lib/active_support/notifications/fanout.rb` | L20-L45 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/notifications/fanout.rb#L20-L45) |
| `activesupport/lib/active_support/notifications/fanout.rb` | L311 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/notifications/fanout.rb#L311) |
| `activerecord/lib/active_record/connection_adapters/abstract_adapter.rb` | L1205-L1215 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract_adapter.rb#L1205-L1215) |
| `activerecord/lib/active_record/connection_adapters/abstract_adapter.rb` | L1207 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract_adapter.rb#L1207) |

<!-- source-index:end -->
