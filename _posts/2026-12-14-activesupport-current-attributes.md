---
title: "CurrentAttributes：请求内全局变量放在哪，以及谁负责清空"
date: 2026-12-14 10:25:00 -0600
categories: [rails, internals]
tags: [rails, activesupport, current-attributes, execution-context, executor, middleware, thread-safety]
description: >-
  CurrentAttributes 不是全局变量，也不是线程变量：它的实例存在 ExecutionContext 的一张表里，由 executor 的
  to_run / to_complete 负责压栈与清空。本文拆开这层存储、attribute 生成的方法、以及 reload 时的清空点，
  并说明为什么跨线程不会自动共享。
---

> 素材：`activesupport` 8.1.3、`railties` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 相关：[ActiveSupport::Notifications](/posts/activesupport-notifications/)（同一个 Context 层）、[中间件栈](/posts/rails-request-through-middleware/)（executor 的位置）。

`Current` 是 Rails 应用里最常见的"请求内全局变量"写法，但它既不是 `Thread.current`，也不是类变量。
搞清它的存储位置，才能回答三个问题：**为什么后台线程里读不到、为什么 reload 之后值没了、为什么在 executor 之外调用会拿到上一轮的残留**。

## TL;DR

- 实例不是类单例，而是 `ExecutionContext` 里的一张 `current_attributes_instances` 表，key 是 `Current` 的类名符号。
- `instance` 是"当前执行上下文里这个类的唯一实例"：`current_instances[key] ||= new`。
- `attribute :foo` 一次性生成类方法与实例方法（`Current.foo` 转发给 `Current.instance.foo`），并且**保留名受限**（`set`、`reset`、`instance` 等不能当属性）。
- 生命周期由 railties 挂在 executor 上：`to_run` 里 push context，`to_complete` 里 `clear_all` + pop。
- `before_class_unload`（reload）也会 `clear_all`——所以开发环境改代码后 `Current` 的值会消失，这是设计。
- 跨线程不共享：新线程拿到的是自己的 ExecutionContext（`IsolatedExecutionState`），不是父线程的那份。

<details markdown="1">
<summary>English</summary>

`Current` is not a global and not a thread variable: instances live in a table inside `ExecutionContext`, keyed by the class name symbol. `instance` is "the one instance of this class in the current execution context"; `attribute` generates class and instance accessors (with reserved names rejected); and the lifecycle is attached to the executor — `to_run` pushes a context and `to_complete` clears CurrentAttributes and pops. Reload clears them too, and new threads get their own context rather than inheriting the parent's.

</details>

## 一、存储：ExecutionContext 的一张表

```ruby
# activesupport/lib/active_support/current_attributes.rb:103-105
def instance
  current_instances[current_instances_key] ||= new
end

# :169-175
def current_instances
  ExecutionContext.current_attributes_instances
end

def current_instances_key
  @current_instances_key ||= name.to_sym
end
```

源码：`activesupport/lib/active_support/current_attributes.rb:103-105`。

三个要点：

1. **key 是类名**（`Current` → `:Current`），所以多个 Current 类（`Current`、`CurrentUser`、`CurrentTenant`）各自一份，互不干扰；
2. **懒建**（`||= new`），没被用到就不会构造；
3. **存在 ExecutionContext 里**，而 ExecutionContext 本身是 `IsolatedExecutionState` 承载的——所以它是"当前线程/执行单元"的，而不是进程级的。

`ExecutionContext` 的 `push` 会保存旧表并换一张新表（`activesupport/lib/active_support/execution_context.rb:14-17`），`pop` 再换回来（`:21-22`）。这解释了为什么嵌套的 `executor.wrap` 里 `Current` 是隔离的。

<details markdown="1">
<summary>English</summary>

The instance table is keyed by the class name, so several Current classes coexist; creation is lazy; and storage lives in `ExecutionContext`, which itself rides on `IsolatedExecutionState`. `ExecutionContext#push` swaps in a fresh table and `pop` restores the previous one, which is why nested `executor.wrap` blocks get isolated `Current` values.

</details>

## 二、attribute：生成两组方法，并挡掉保留名

```ruby
# :115-120
def attribute(*names, default: NOT_SET)
  invalid_attribute_names = names.map(&:to_sym) & INVALID_ATTRIBUTE_NAMES
  if invalid_attribute_names.any?
    raise ArgumentError, "Restricted attribute names: #{invalid_attribute_names.join(", ")}"
  end
```

源码：`activesupport/lib/active_support/current_attributes.rb:115-120`。

`INVALID_ATTRIBUTE_NAMES`（`:97`）包含 `set`、`reset`、`resets`、`instance`、`before_reset`、`after_reset`、`reset_all`、`clear_all`——
这些是类上的 API，如果允许当属性，`Current.set` 会被属性读方法覆盖，行为会变得不可预测。

`attribute` 之后会生成：

- **类方法** `Current.foo` / `Current.foo=`（转发到 `instance`）；
- **实例方法** `foo` / `foo=`（真正存值的地方）；
- 可选的 `default:`：proc 每次构造时调用，其它值 `dup` 一份——所以默认值不会被多个请求共享。

`set` 与 `reset` 是"批量"版本：

```ruby
# :223-230
def set(attributes, &block)
  with(**attributes, &block)
end

def reset
  run_callbacks :reset do
    self.attributes = resolve_defaults
  end
end
```

源码：`activesupport/lib/active_support/current_attributes.rb:223-230`。

`reset` 会触发 `:reset` 回调（`before_reset` / `after_reset`），这也是"在 reset 时做清理"的官方入口。

<details markdown="1">
<summary>English</summary>

`attribute` rejects reserved names (the class-level API would otherwise be shadowed by an attribute reader) and generates both class-level delegators and instance-level accessors, with `default:` resolved per instance (procs are called, other values duplicated). `set` is a batch wrapper around `with`, and `reset` runs the `:reset` callbacks — the sanctioned hook for cleanup.

</details>

## 三、生命周期：executor 的 to_run / to_complete

```ruby
# railties 侧的 initializer
# activesupport/lib/active_support/railtie.rb:49-63
initializer "active_support.reset_execution_context" do |app|
  app.reloader.before_class_unload do
    ActiveSupport::CurrentAttributes.clear_all
    ActiveSupport::ExecutionContext.flush
    ActiveSupport.event_reporter.clear_context
  end

  app.executor.to_run do
    ActiveSupport::ExecutionContext.push
  end

  app.executor.to_complete do
    ActiveSupport::CurrentAttributes.clear_all
    ActiveSupport::ExecutionContext.pop
    ActiveSupport.event_reporter.clear_context
  end
```

源码：`activesupport/lib/active_support/railtie.rb:49-63`。

这段代码是 `Current` 全部"魔法"的来源：

| 时机 | 发生什么 |
| --- | --- |
| 请求开始（`to_run`） | push 一个新的 ExecutionContext（空表） |
| 请求结束（`to_complete`） | `clear_all` 把所有 Current 实例丢掉，然后 pop 回上一个 context |
| reload（`before_class_unload`） | 同样 `clear_all` + flush |

注意 `to_complete` 在 **body 关闭时**才跑（[中间件那篇](/posts/rails-request-through-middleware/)里的 `state.complete!`），
所以流式响应期间 `Current` 还没被清空——这就是"流式接口里 `Current` 里居然还有值"的原因。

`executor` 是谁调的？就是 `ActionDispatch::Executor` 这个中间件。**没有 executor.wrap 的代码（后台任务、`rails runner`、裸线程）不会有这套生命周期**。

<details markdown="1">
<summary>English</summary>

The lifecycle lives entirely in an initializer: reload clears everything and flushes; `to_run` pushes a fresh ExecutionContext; `to_complete` clears CurrentAttributes and pops. Because completion happens when the response body closes, streaming requests keep their `Current` values until the body finishes. The executor is driven by `ActionDispatch::Executor`, so background jobs, `rails runner` and bare threads get none of this unless they wrap themselves.

</details>

## 四、三个必须知道的边界

**1. 跨线程不共享。** 新线程的 `IsolatedExecutionState` 是空的，`Current.user` 会是 `nil`。要把上下文带进线程，得显式传值或自己 `executor.wrap`。

**2. `Current` 不是缓存。** 它适合放"这个请求的身份/租户/请求 ID"，不适合放大对象（ActiveRecord 关系、文件句柄），因为它的寿命跨越整个请求，而且 reload 时会整体丢弃。

**3. 后台任务的清空要自己做。** 一个常驻线程里连续跑多个 job 时，上一个 job 的 `Current` 会残留：

```ruby
# 在 job 包装层里
ActiveSupport::ExecutionContext.push rescue nil
begin
  # job 本体
ensure
  ActiveSupport::CurrentAttributes.clear_all
  ActiveSupport::ExecutionContext.pop rescue nil
end
```

更稳的做法是让 job 框架（Sidekiq middleware、Solid Queue 的 executor 集成）用 `Rails.application.executor.wrap` 包住每个 job——
这样 `to_run`/`to_complete` 自然生效。

<details markdown="1">
<summary>English</summary>

Three boundaries: threads don't share the context (a new thread sees `nil`; pass values explicitly or wrap it yourself); `Current` is not a cache (identity/tenant/request-id yes, big objects no, since it lives for the whole request and is discarded on reload); and long-lived background workers must clear it themselves — ideally by having the job framework wrap each job in `Rails.application.executor.wrap`, which makes `to_run`/`to_complete` do the work.

</details>

## 五、验证

```ruby
# current_attrs.rb —— bin/rails runner current_attrs.rb
class Current < ActiveSupport::CurrentAttributes
  attribute :request_id, default: -> { "default" }
end

Current.request_id = "r1"
puts Current.request_id                       # r1

Rails.application.executor.wrap do
  puts Current.request_id                     # nil（新 context）
  Current.request_id = "r2"
  puts Current.request_id                     # r2
end
puts Current.request_id                       # r1（外层 context 恢复）

Thread.new { puts Current.request_id.inspect }.join   # nil（线程不共享）
```

四行输出正好对应四个机制：**懒建 + 默认值**、**push 隔离**、**pop 恢复**、**线程不共享**。

<details markdown="1">
<summary>English</summary>

The four outputs map to four mechanisms: lazy creation with defaults, push isolation, pop restoration, and no thread sharing.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 后台线程里 `Current.user` 为 nil | ExecutionContext 不跨线程 | 显式传值，或在线程内 `executor.wrap` |
| 常驻 worker 里上下文串了 | 没有清理上一个 job | 用 `executor.wrap` 包 job，或手动 `clear_all` + pop |
| 开发环境改代码后 `Current` 值没了 | `before_class_unload` 里 `clear_all` | 正常行为；别把不可重建的状态放进去 |
| 流式响应里 `Current` 一直有值 | `to_complete` 等 body 关闭 | 需要更早清理就在响应前手动 `reset` |
| `Current.set` 报参数错 | 属性名撞上保留名 | 换名（`Current.request_id` 而不是 `Current.set`） |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| `Current.user` is nil in a thread | Context isn't shared across threads | Pass values, or wrap the thread |
| Context leaks between jobs | Nothing clears the previous job | Wrap each job in `executor.wrap`, or clear manually |
| Values vanish after editing code | `clear_all` on `before_class_unload` | Expected; don't store unrecoverable state |
| Streaming keeps `Current` alive | `to_complete` waits for the body | Call `reset` earlier if needed |
| `Current.set` raises about names | Attribute collides with a reserved name | Rename the attribute |

</details>

## 参考

- `activesupport` 8.1.3：`lib/active_support/current_attributes.rb`（`instance`、`attribute`、`set`、`reset`、`clear_all`）、`lib/active_support/execution_context.rb`（`push`/`pop`）、`lib/active_support/railtie.rb`（executor 钩子）。
- [ActiveSupport::Notifications](/posts/activesupport-notifications/)：同一个 ExecutionContext 承载的观测层。
- [一个请求穿过中间件栈](/posts/rails-request-through-middleware/)：executor 的位置决定了这套生命周期。

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activesupport/lib/active_support/current_attributes.rb` | L103-L105 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/current_attributes.rb#L103-L105) |
| `activesupport/lib/active_support/current_attributes.rb` | L115-L120 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/current_attributes.rb#L115-L120) |
| `activesupport/lib/active_support/current_attributes.rb` | L223-L230 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/current_attributes.rb#L223-L230) |
| `activesupport/lib/active_support/execution_context.rb` | L14-L17 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/execution_context.rb#L14-L17) |
| `activesupport/lib/active_support/railtie.rb` | L49-L63 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/railtie.rb#L49-L63) |

<!-- source-index:end -->
