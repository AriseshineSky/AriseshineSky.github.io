---
title: "executor 与 reloader：两个匿名子类，一个请求的生命周期"
date: 2026-12-14 13:35:00 -0600
categories: [rails, internals]
tags: [rails, railties, executor, reloader, middleware, interlock, concurrency]
description: >-
  Rails 在 boot 时 new 出两个匿名子类：Application 的 executor 与 reloader，后者持有前者的引用。
  executor 负责每请求的 state 与回调，reloader 在它之上加了"卸载类"的能力。两者都靠匿名子类 + 钩子，不改基类。
---

> 素材：`railties` 8.1.3、`activesupport` 8.1.3、`actionpack` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 相关：[中间件栈](/posts/rails-request-through-middleware/)（executor 的位置）、[Zeitwerk](/posts/railties-zeitwerk-autoloaders/)（reload 清谁）。

前面几篇反复出现 executor：`CurrentAttributes` 的清空、连接租约的归还、`to_prepare` 的时机都挂在它身上。
这一篇把它收束成一张图：**boot 时创建什么、每请求做什么、reload 时多做什么**。

## TL;DR

- `@executor = Class.new(ActiveSupport::Executor)`、`@reloader = Class.new(ActiveSupport::Reloader)`，并且 `@reloader.executor = @executor`（`railties/lib/rails/application.rb:120-122`）。
- 用匿名子类而不是直接改基类：每个应用一份独立的回调链，互不污染。
- `executor.run!` 跑 `to_run` 回调并返回 state；`executor.complete!` 跑 `to_complete`；中间件 `ActionDispatch::Executor` 负责配对。
- `ActiveSupport::Reloader` 是 `Executor` 的子类，多了 `class_unload!`（拿 interlock 锁 → 跑 `:class_unload` 回调）与 `complete!` 后置的 `self.class.reloaded!`。
- `ActionDispatch::Reloader < Executor` 只是一个子类——行为来自 `ActiveSupport::Reloader` 的钩子，而不是自己写逻辑。
- `configure_executor_for_concurrency` 决定要不要加 `InterlockHook`（默认，reloading 开时）或 `MonitorHook`（`allow_concurrency == false`）。

<details markdown="1">
<summary>English</summary>

At boot, Application news up two anonymous subclasses — `@executor = Class.new(ActiveSupport::Executor)` and `@reloader = Class.new(ActiveSupport::Reloader)` with `@reloader.executor = @executor` — so each app gets its own callback chains. `executor.run!` runs `to_run` hooks and returns a state; `complete!` runs `to_complete`; `ActionDispatch::Executor` pairs them. `Reloader` adds `class_unload!` (interlock lock, then the `:class_unload` callbacks) and `reloaded!` after completion. `ActionDispatch::Reloader` is a subclass with no logic of its own, and `configure_executor_for_concurrency` decides between `InterlockHook` and `MonitorHook`.

</details>

## 一、boot 时创建的两个对象

```ruby
# railties/lib/rails/application.rb:100 / 120-122
attr_reader :reloaders, :reloader, :executor, :autoloaders
...
@executor          = Class.new(ActiveSupport::Executor)
@reloader          = Class.new(ActiveSupport::Reloader)
@reloader.executor = @executor
```

源码：`railties/lib/rails/application.rb:100`。

三行为什么重要：

1. **匿名子类**：`to_run`/`to_complete`/`to_prepare` 都注册在**这一份**子类上，所以"这个应用的回调"不会泄漏到别的应用（多应用同进程时关键）；
2. **`reloader.executor = executor`**：reload 时的 `class_unload!` 要借 executor 的 state（保证卸载发生在请求之外）；
3. `attr_reader` 暴露它们，所以你能 `Rails.application.executor.to_run { }` 加自己的钩子——这也是很多 gem 的做法。

<details markdown="1">
<summary>English</summary>

Anonymous subclasses keep each application's hooks separate; `reloader.executor = executor` lets unloading borrow the executor's state; and the readers are public, which is how gems add their own `to_run`/`to_complete` hooks.

</details>

## 二、每请求：run! / complete!

```ruby
# activesupport/lib/active_support/reloader.rb:121-138
def run! # :nodoc:
  super
  release_unload_lock!
end

def class_unload!(&block) # :nodoc:
  require_unload_lock!
  run_callbacks(:class_unload, &block)
end

def complete! # :nodoc:
  super
  self.class.reloaded!
ensure
  release_unload_lock!
```

源码：`activesupport/lib/active_support/reloader.rb:121-138`。

`Reloader` 相对 `Executor` 只加了两件事：

| 方法 | 作用 |
| --- | --- |
| `class_unload!` | 先拿 interlock 的"卸载锁"，再跑 `:class_unload` 回调（Zeitwerk 就是在这一步清常量） |
| `complete!` 里的 `reloaded!` | 请求结束后通知"发生过 reload"，让后续请求重建视图类等缓存 |

`ActionDispatch::Reloader` 本身没有逻辑：

```ruby
# actionpack/lib/action_dispatch/middleware/reloader.rb:12
class Reloader < Executor
end
```

源码：`actionpack/lib/action_dispatch/middleware/reloader.rb:12`。

它继承 `Executor` 中间件（`run!`/`complete!` 配对），但因为 `app.reloader` 是 `ActiveSupport::Reloader` 实例，
所以 `complete!` 里会多跑 `reloaded!`——**行为全部来自注入的 executor 对象，不是中间件类**。

<details markdown="1">
<summary>English</summary>

`Reloader` adds two things: `class_unload!` (take the interlock lock, then run `:class_unload` callbacks, where Zeitwerk clears constants) and `reloaded!` inside `complete!`. The middleware `ActionDispatch::Reloader` has no logic — behaviour comes from the injected `ActiveSupport::Reloader` instance.

</details>

## 三、并发钩子：InterlockHook 还是 MonitorHook

```ruby
# railties/lib/rails/application/finisher.rb:120-139
initializer :configure_executor_for_concurrency do |app|
  if config.allow_concurrency == false
    app.executor.register_hook(MonitorHook.new, outer: true)
  elsif config.allow_concurrency == :unsafe
    # Do nothing, even if we know this is dangerous.
  else
    if config.reloading_enabled?
      app.executor.register_hook(InterlockHook, outer: true)
    end
  end
end
```

源码：`railties/lib/rails/application/finisher.rb:120-139`。

三档语义：

| 配置 | 钩子 | 效果 |
| --- | --- | --- |
| `allow_concurrency = false` | `MonitorHook` | 请求串行（用 monitor），最安全最慢 |
| `:unsafe` | 无 | 完全并发，旧的"true"行为 |
| 默认（`nil`/true） | `InterlockHook`（仅 reloading 开时） | 并发 + reload 期间与卸载互斥 |

`outer: true` 表示钩子包住**整条**回调链（最先执行、最后收尾），所以锁的粒度是"整个请求"。

<details markdown="1">
<summary>English</summary>

Three modes: `MonitorHook` when concurrency is disabled (serialised), nothing for `:unsafe`, and `InterlockHook` by default when reloading is enabled — concurrent requests that are excluded during unloading. `outer: true` wraps the whole callback chain.

</details>

## 四、验证

```ruby
# executor_probe.rb —— bin/rails runner
puts Rails.application.executor.class       # 匿名子类
puts Rails.application.reloader.class
puts Rails.application.reloader.executor.equal?(Rails.application.executor)  # true

events = []
Rails.application.executor.to_run     { events << :run }
Rails.application.executor.to_complete { events << :complete }

Rails.application.executor.wrap { events << :body }
p events                                     # [:run, :body, :complete]
```

`wrap` 是最小复现：`to_run` → body → `to_complete`。请求里发生的事与它完全一样，只是由中间件驱动。

<details markdown="1">
<summary>English</summary>

The probe shows the anonymous classes, that the reloader holds the executor, and `wrap` producing run → body → complete, the same sequence a request drives through middleware.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 想在每个请求前后做事 | 没有钩子 | `executor.to_run` / `to_complete` |
| 想在 reload 后重建缓存 | 没挂 `to_prepare` | `Rails.application.reloader.to_prepare { }` |
| 后台线程里 `Current` 为空 | 没包 `executor.wrap` | 在线程/job 内 wrap |
| reload 与请求打架 | 没启用 interlock | 保持默认并发配置，别设 `:unsafe` |
| 生产环境没有 reloader 中间件 | `reloading_enabled?` 为 false | 预期行为 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Need work before/after each request | No hook | `executor.to_run` / `to_complete` |
| Caches must rebuild after reload | No `to_prepare` | `reloader.to_prepare { }` |
| `Current` is empty in a thread | Not wrapped | Wrap the thread/job |
| Reload races requests | Interlock disabled | Keep the default concurrency config |
| No reloader middleware in production | Reloading is off | Expected |

</details>

## 参考

- `railties` 8.1.3：`lib/rails/application.rb`（`executor`、`reloader` 的创建）、`lib/rails/application/finisher.rb`（`configure_executor_for_concurrency`）。
- `activesupport` 8.1.3：`lib/active_support/reloader.rb`（`run!`、`class_unload!`、`complete!`）。
- `actionpack` 8.1.3：`lib/action_dispatch/middleware/reloader.rb`、`lib/action_dispatch/middleware/executor.rb`。
- [一个请求穿过中间件栈](/posts/rails-request-through-middleware/) · [Zeitwerk](/posts/railties-zeitwerk-autoloaders/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `railties/lib/rails/application.rb` | L100 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application.rb#L100) |
| `railties/lib/rails/application.rb` | L120-L122 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application.rb#L120-L122) |
| `activesupport/lib/active_support/reloader.rb` | L121-L138 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/reloader.rb#L121-L138) |
| `actionpack/lib/action_dispatch/middleware/reloader.rb` | L12 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_dispatch/middleware/reloader.rb#L12) |
| `railties/lib/rails/application/finisher.rb` | L120-L139 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application/finisher.rb#L120-L139) |

<!-- source-index:end -->
