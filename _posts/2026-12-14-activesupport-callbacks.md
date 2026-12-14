---
title: "Callbacks：define_callbacks 生成的五个方法，与一条按需接上的链"
date: 2026-12-14 12:30:00 -0600
categories: [rails, internals]
tags: [rails, activesupport, callbacks, metaprogramming, define-callbacks, before-action, after-commit]
description: >-
  define_callbacks :save 会现场生成五个方法，其中 _run_save_callbacks 一开始只是一个 yield——空链的开销接近零。
  等第一次 set_callback，set_callbacks 才把 _run_save_callbacks 换成真正的执行器（alias 到 _run_save_callbacks!）。
  这就是"有回调才付钱"的实现。
---

> 素材：`activesupport` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 相关：[Concern](/posts/activesupport-concern/)（同一层元编程）、[事务与回调](/posts/activerecord-transactions-callbacks/)（`after_commit` 用同一套机器）。

`before_action`、`after_commit`、`around_save` 全是同一套机器：`define_callbacks` 建链、`set_callback` 加节点、`run_callbacks` 跑链。
最有意思的不是链本身，而是**空链的零成本**——这是 Rails 敢在热路径上到处插钩子的原因。

## TL;DR

- `define_callbacks :save` 用 `module_eval` **现场生成五个方法**：`_run_save_callbacks`（初始是 `yield if block_given?`）、`_run_save_callbacks!`（转调 `run_callbacks`）、`self._save_callbacks`、`self._save_callbacks=`、`_save_callbacks`。
- 生成完立刻 `set_callbacks name, CallbackChain.new(...)`，对自己与所有 `descendants` 都生效。
- **第一次有回调加入时**，`set_callbacks` 才把 `_run_<name>_callbacks` alias 到 `_run_<name>_callbacks!`——所以没有回调的类调用它只是一次 `yield`。
- `run_callbacks(kind)` 是执行入口；`set_callback` / `skip_callback` 改的是链。
- `terminator` 决定"提前停止"的条件（默认是 `throw :abort` 或回调返回 `false` 的语义），这也是 `before_action` 里 `render` 后能中断的原因。
- 回调的 `:if` / `:unless` 在**执行时**求值（`evaluate_conditionals`），不是注册时。

<details markdown="1">
<summary>English</summary>

`before_action`, `after_commit` and `around_save` all ride the same machinery: `define_callbacks` builds a chain, `set_callback` adds nodes, `run_callbacks` runs it. The interesting part is the zero cost of an empty chain: `define_callbacks` generates five methods, and `_run_<name>_callbacks` starts as a bare `yield`. Only when the first callback is added does `set_callbacks` alias it to the real executor. `terminator` decides what stops the chain (`throw :abort`, falsy results), and `:if`/`:unless` are evaluated at run time.

</details>

## 一、五个方法是怎么生成的

```ruby
# activesupport/lib/active_support/callbacks.rb:902-936
def define_callbacks(*names)
  options = names.extract_options!

  names.each do |name|
    name = name.to_sym

    module_eval <<-RUBY, __FILE__, __LINE__ + 1
      def _run_#{name}_callbacks
        yield if block_given?
      end
      silence_redefinition_of_method(:_run_#{name}_callbacks)

      def _run_#{name}_callbacks!(&block)
        run_callbacks #{name.inspect}, &block
      end

      def self._#{name}_callbacks
        get_callbacks(#{name.inspect})
      end
      ...
```

源码：`activesupport/lib/active_support/callbacks.rb:902-936`。

五个方法各有用处：

| 方法 | 用途 |
| --- | --- |
| `_run_<name>_callbacks` | **调用点**用的方法（一开始只是 `yield`） |
| `_run_<name>_callbacks!` | 真正的执行器，转调 `run_callbacks` |
| `self._<name>_callbacks` | 读整条链（类方法） |
| `self._<name>_callbacks=` | 换整条链（类方法） |
| `_<name>_callbacks` | 实例上读链 |

`define_callbacks` 之后紧接着对 `([self] + self.descendants)` 调 `set_callbacks`——所以**子类也拿到同一条链的副本**，
这也是为什么在父类 `define_callbacks`、在子类 `set_callback` 是常见写法。

<details markdown="1">
<summary>English</summary>

Five generated methods: the caller-facing `_run_<name>_callbacks` (initially a bare yield), the real executor `_run_<name>_callbacks!`, class-level getter/setter for the whole chain, and an instance reader. Then `set_callbacks` runs for self and every descendant, so subclasses start with a copy of the chain.

</details>

## 二、零成本空链：set_callbacks 里的 alias

```ruby
# :943-958
def set_callbacks(name, callbacks) # :nodoc:
  ...
  callbacks_was = self.__callbacks[name.to_sym]
  if (callbacks_was.nil? || callbacks_was.empty?) && !callbacks.empty?
    alias_method("_run_#{name}_callbacks", "_run_#{name}_callbacks!")
  end
  self.__callbacks[name.to_sym] = callbacks
  self.__callbacks
end
```

源码：`activesupport/lib/active_support/callbacks.rb:943-958`。

这一行的条件很精确：**`callbacks_was` 为空（或不存在）而新的非空** 时才 alias。
反过来（把回调全删光）并不会把 alias 撤回去——所以"删完还能跑一次空链"，只是链本身空了。

效果是：

- 一个从没注册过回调的类，`_run_<name>_callbacks` 就是 `yield if block_given?`——**没有对象分配、没有栈遍历**；
- 一旦有了回调，同名方法变成真正的执行器，之后每次调用都会过 `CallbackSequence`。

这也是为什么 Rails 可以在 `save`、`render`、`process_action` 里都插上 `run_callbacks` 而不担心性能。

<details markdown="1">
<summary>English</summary>

The alias only happens when the chain goes from empty to non-empty, so classes that never register callbacks keep the trivial `yield` version — no allocation, no traversal — while classes with callbacks get the real sequence. Removing all callbacks does not revert the alias, so you still pay for an empty traversal.

</details>

## 三、执行：run_callbacks 与 terminator

```ruby
# :97
def run_callbacks(kind, type = nil)
```

源码：`activesupport/lib/active_support/callbacks.rb:97`。

`run_callbacks` 做三件事：取链、按 `type` 过滤（`:before`/`:after`/`:around`）、构造 `CallbackSequence` 逐个执行。

`terminator` 决定"什么时候停"。默认的语义是：**before 回调 `throw :abort` 或返回 `false` 时停止**——
这正是 `before_action` 里 `render` + `return`（实际是 `performed?` 检查）能中断后续回调的底层机制。

`set_callback`（`:739`）/ `skip_callback`（`:788`）只操作链，不触碰 `_run_*`；
所以"运行时动态加回调"是安全的，但**它会影响所有实例**（链在类上）。

<details markdown="1">
<summary>English</summary>

`run_callbacks` fetches the chain, filters by type and builds a `CallbackSequence`. The terminator decides when to stop — by default a before callback that aborts or returns false — which is the mechanism behind `before_action` short-circuiting. `set_callback`/`skip_callback` only mutate the chain, so adding callbacks at runtime is safe but applies to every instance.

</details>

## 四、验证

```ruby
# callbacks_probe.rb —— bin/rails runner
class Probe
  extend ActiveSupport::Concern
  include ActiveSupport::Callbacks
  define_callbacks :work

  set_callback :work, :before, :a
  set_callback :work, :after,  :b

  def a = puts("before")
  def b = puts("after")

  def go = run_callbacks(:work) { puts "body" }
end

Probe.new.go
# before / body / after

puts Probe._work_callbacks.size            # 2（链上两个节点）
puts Probe.new.method(:_run_work_callbacks).source_location.inspect
# 指向 _run_work_callbacks!（已被 alias），而不是初始的 yield 版本
```

最后一行是关键证据：**回调注册之后，`_run_work_callbacks` 指向的是执行器**；
把 `set_callback` 两行删掉再跑，它会指向 `callbacks.rb` 里那段 `module_eval` 生成的 `yield` 版本。

<details markdown="1">
<summary>English</summary>

The probe runs a two-node chain and, crucially, inspects `:_run_work_callbacks` — after registration it points at the executor; with the `set_callback` lines removed it points at the generated `yield` version.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 回调顺序和声明顺序不一致 | 默认按注册顺序执行；父类的先于子类；`prepend: true` 会插到最前 | 明确用 `prepend: true`，或调整定义位置 |
| `before_action` 里 `render` 后仍继续 | 没有 `return`/`performed?` 检查 | 用 `render ... and return`，或依赖 `performed?` 守卫 |
| 动态加回调影响了别的实例 | 链在类上 | 用实例级钩子或参数化回调 |
| 回调不生效 | `define_callbacks` 定义在别的类/命名空间 | 检查 `_<name>_callbacks` 是否为空 |
| 想临时跳过回调 | — | `skip_callback`，或 `ActiveSupport::Callbacks` 的 `set_callback(..., unless:)` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Callback order surprises | Before callbacks run in reverse registration order | Use `prepend: true` |
| Chain continues after `render` | No `return`/`performed?` guard | `render ... and return` |
| Adding a callback affected other instances | The chain is class-level | Use instance-level hooks or parameterised callbacks |
| Callbacks never run | `define_callbacks` lives elsewhere | Check `_<name>_callbacks` |
| Need to skip temporarily | — | `skip_callback`, or `unless:` |

</details>

## 参考

- `activesupport` 8.1.3：`lib/active_support/callbacks.rb`（`define_callbacks`、`set_callbacks`、`run_callbacks`、`set_callback`、`skip_callback`）。
- [Concern](/posts/activesupport-concern/) · [事务与回调](/posts/activerecord-transactions-callbacks/)
- [Rails 源码地图](/learning/rails-source-map/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activesupport/lib/active_support/callbacks.rb` | L97 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/callbacks.rb#L97) |
| `activesupport/lib/active_support/callbacks.rb` | L902-L936 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/callbacks.rb#L902-L936) |
| `activesupport/lib/active_support/callbacks.rb` | L943-L958 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/callbacks.rb#L943-L958) |

<!-- source-index:end -->
