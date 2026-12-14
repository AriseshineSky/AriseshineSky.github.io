---
title: "Rails 怎么启动：三段 initializer 与一次 tsort"
date: 2026-12-14 09:20:00 -0600
categories: [rails, internals]
tags: [rails, railties, boot, initializers, tsort, zeitwerk, middleware]
description: >-
  bin/rails server 背后没有魔法，只有一条被 tsort 排过序的 initializer 链表：Bootstrap 一段、每个 railtie 一段、
  Finisher 一段。initialize! 只做四件事，@ran 让整条链在一个进程里只跑一次，group: :all 让它无视分组。
  本文对着 railties 8.1.3 的行号拆开这套机制，并给出三条自检命令。
---

> 素材：`railties` 8.1.3（本机 gem），模型层那两篇在 [Active Record 省掉了什么](/posts/rails-active-record-missing-patterns/)。
> 行号以 **rails 8.1.3** 为准，文末有源码索引钉住 tag。组件总览见 [Rails 源码地图](/learning/rails-source-map/)。

`bin/rails server` 常被当成黑盒：几百个 initializer、"为什么我的 initializer 没跑"、"为什么顺序反了"。
其实它只用了三个机制——**三段拼接、TSort 拓扑排序、每条 initializer 的 `before:`/`after:` 是边**——
加上两个状态位（`@initialized` 与 `@ran`）。把这五个东西记住，剩下的都是名字。

## TL;DR

- `Rails::Application#initialize!` 只做四件事：拒绝重复初始化、`run_initializers(group, self)`、置 `@initialized`、返回 self。
- 整条链由**三段拼成**：`Bootstrap.initializers_for(self)` + 每个 railtie 自己的 + `Finisher.initializers_for(self)`。
- 排序不是数组顺序，是 **TSort**：`before:` / `after:` 各加一条边，`run_initializers` 用 `tsort_each` 遍历。
- **`@ran` 让 initializer 在一个进程里只跑一次**：第一次 `initialize!` 之后，任何 group 都不会再执行；再调只是把 `@initialized` 置真。
- `group: :all` 的 initializer 在**任何** group 下都会命中——`load_active_support`、`set_eager_load`、`bootstrap_hook` 都是这一类。
- initializer 的名字是**跨 gem 的插槽**，不是本地顺序：`setup_once_autoloader` 就是 `after: :set_eager_load_paths, before: :bootstrap_hook`。

<details markdown="1">
<summary>English</summary>

`bin/rails server` looks like a black box: hundreds of initializers, plus questions like "why didn't mine run" and "why is the order reversed". It only uses three mechanisms — **three concatenated segments, TSort topological ordering, and `before:`/`after:` as edges** — plus two flags (`@initialized`, `@ran`).

- `initialize!` does four things: refuse double init, `run_initializers(group, self)`, set `@initialized`, return self.
- The chain is **three segments**: `Bootstrap.initializers_for(self)` + each railtie's own + `Finisher.initializers_for(self)`.
- Ordering is **TSort**, not array order; `before:`/`after:` add edges and `run_initializers` walks with `tsort_each`.
- **`@ran` makes initializers run once per process**; a later `initialize!` with any group does nothing but set `@initialized`.
- `group: :all` matches **every** group — that's how `load_active_support`, `set_eager_load` and `bootstrap_hook` behave.
- Initializer names are **cross-gem slots**, not local order: `setup_once_autoloader` is `after: :set_eager_load_paths, before: :bootstrap_hook`.

</details>

## 一、initialize! 的四个动作

```ruby
# railties/lib/rails/application.rb:440-445
def initialize!(group = :default) # :nodoc:
  raise "Application has been already initialized." if @initialized
  run_initializers(group, self)
  @initialized = true
  self
end
```

源码：`railties/lib/rails/application.rb:440-445`。

四行代码，四个判据：

1. `@initialized` 为真就**直接抛字符串**（不是异常类），所以重复 `initialize!` 的报错长这样：`Application has been already initialized.`；
2. 真正的执行在 `run_initializers`；
3. `@initialized = true` 只影响"能不能再进来"，不影响已经跑过什么；
4. 返回 self，所以可以链式调用。

## 二、三段拼接：initializer 从哪来

```ruby
# railties/lib/rails/application.rb:447-451
def initializers # :nodoc:
  Bootstrap.initializers_for(self) +
  railties_initializers(super) +
  Finisher.initializers_for(self)
end
```

源码：`railties/lib/rails/application.rb:447-451`。

- `Bootstrap`：logger、error reporter、cache、`setup_once_autoloader`、`bootstrap_hook` 这一批；
- `railties_initializers(super)`：每个 railtie（engine、ActiveRecord、ActionPack……）注册在类上的 initializer，被插进同一条链；
- `Finisher`：`setup_main_autoloader`、`build_middleware_stack`、`run_prepare_callbacks`、eager load、`after_initialize`。

所以"Engine 只是多带一批 initializer 的 Railtie"这句话在代码上就是：**第二段是 N 个 railtie 的集合**，它们共享同一条排序图。

<details markdown="1">
<summary>English</summary>

`initialize!` has four one-line judgements: `@initialized` raises a bare string (so the error reads `Application has been already initialized.`), execution happens in `run_initializers`, `@initialized = true` only gates re-entry, and it returns self for chaining.

The chain is assembled from three segments: `Bootstrap` (logger, error reporter, cache, `setup_once_autoloader`, `bootstrap_hook`), `railties_initializers(super)` (every railtie's class-level initializers), and `Finisher` (`setup_main_autoloader`, `build_middleware_stack`, `run_prepare_callbacks`, eager load, `after_initialize`). "An Engine is a Railtie with extra initializers" is literally this: the second segment is N railties sharing one sorted graph.

</details>

## 三、排序：tsort_each 与两条边

```ruby
# railties/lib/rails/initializable.rb:100-104
def run_initializers(group = :default, *args)
  return if instance_variable_defined?(:@ran)
  initializers.tsort_each do |initializer|
    initializer.run(*args) if initializer.belongs_to?(group)
```

源码：`railties/lib/rails/initializable.rb:100-104`。

`initializers` 是个 `Collection`，`tsort_each` 来自 Ruby 的 `TSort` 模块。每条 initializer 声明时给的 `before:` / `after:` 只做一件事：**往边表里加一条依赖边**。

```ruby
# railties/lib/rails/initializable.rb:63-68
alias :tsort_each_node :each
def tsort_each_child(initializer, &block)
  @order[initializer.name].each do |name|
    @resolve[name].each(&block)
  end
```

源码：`railties/lib/rails/initializable.rb:63-68`。

这就是为什么：

- 顺序**不能**靠"我写在别人的后面"决定——写在后面但依赖倒置，tsort 照样把它排前面；
- 引用了不存在的名字会得到 `TSort::Cyclic` 或找不到节点的错误，而不是静默跳过；
- `group` 只过滤"跑不跑"，**不影响排序**——所有 initializer 都参与建图，只是执行时按 group 过滤。

<details markdown="1">
<summary>English</summary>

`run_initializers` returns early when `@ran` is defined, then walks `initializers.tsort_each` and runs only those whose `belongs_to?(group)` is true. `Collection` includes Ruby's `TSort`, and `before:`/`after:` merely add an edge (`tsort_each_child` walks `@order[name]` and resolves each name).

Consequences: declaring an initializer later in the file does **not** make it run later; a missing name produces a cyclic/missing-node error rather than silence; and `group` filters execution only — every initializer participates in the graph regardless of group.

</details>

## 四、@ran：一个进程只跑一次

```ruby
return if instance_variable_defined?(:@ran)
```

这一行比 `@initialized` 更值得记住。它在 `Rails::Initializable` 里，`@ran` 由 `run_initializers` 自己设置，结果是：

- 第一次 `initialize!` 跑完之后，**再调 `initialize!` 不会重跑任何 initializer**（哪怕换了 group）；
- 测试里想"重新初始化一次"是做不到的，只能换进程（或换 `Rails.application` 实例）；
- 这是 `rails runner` / `rails server` 行为差异的一部分来源：runner 自己 `boot_application!`，server 把 boot 交给 `config.ru`。

一个常见误解是"`@initialized` 阻止了第二次执行"。其实 `@initialized` 只在 `initialize!` 开头抛错；真正让 initializer 不再运行的，是 `run_initializers` 第一行的 `@ran`。

<details markdown="1">
<summary>English</summary>

That early return is more important than `@initialized`: once `run_initializers` has set `@ran`, **no further `initialize!` re-runs anything**, even with a different group. You cannot "re-initialize" in tests without a new process or a new application instance — and `@initialized` only raises at the top of `initialize!`; `@ran` is what actually stops execution.

</details>

## 五、group: :all 与跨 gem 的插槽

`Bootstrap` 里有三条典型的 `group: :all`：

```ruby
# railties/lib/rails/application/bootstrap.rb:13-19
initializer :load_environment_hook, group: :all do end
initializer :load_active_support, group: :all do
initializer :set_eager_load, group: :all do
```

源码：`railties/lib/rails/application/bootstrap.rb:13-19`。

`group: :all` 的含义是"任何 group 都算命中"。所以调试时用 `initialize!(:_)` 这类怪 group 也能把大部分 initializer 跑起来——但 `belongs_to?` 只做两件事：group 为 `:all` 命中，或 group 相等命中。

跨 gem 插槽最典型的例子是 `setup_once_autoloader`：

```ruby
# railties/lib/rails/application/bootstrap.rb:95
initializer :setup_once_autoloader, after: :set_eager_load_paths, before: :bootstrap_hook do
```

源码：`railties/lib/rails/application/bootstrap.rb:95`。

它同时用了 `after:` 和 `before:`，也就是说**它的位置由别人的名字决定**，而不是由它在文件里的行号决定。这也是为什么读 Rails 时要按"boot 时间轴"读，而不是顺着 `engine.rb` 从上往下读。

<details markdown="1">
<summary>English</summary>

`group: :all` means "matches any group", which is why `:load_environment_hook`, `load_active_support` and `set_eager_load` behave the way they do: `belongs_to?` is true when the group is `:all` or equal.

The clearest cross-gem slot is `setup_once_autoloader`, declared with both `after: :set_eager_load_paths` and `before: :bootstrap_hook` — its position is decided by other people's names, not by its line in the file. That is why Rails source is read along the boot timeline rather than top-down through `engine.rb`.

</details>

## 六、三条自检命令

```bash
# 1. 整条链的名字（按执行顺序）
bin/rails runner 'Rails.application.initializers.tsort_each { |i| puts i.name }'

# 2. 只看某个 group 会跑哪些
bin/rails runner 'Rails.application.initializers.tsort_each { |i| puts i.name if i.belongs_to?(:after_initialize) }'

# 3. 谁依赖谁（某个名字的边）
bin/rails runner 'i = Rails.application.initializers.find { |x| x.name == :setup_once_autoloader }; p i.before, i.after'
```

第 1 条能跑通，说明你理解了 tsort；能解释第 1 条的输出里为什么 `:load_environment_hook` 排在很前面，说明你理解了 `group: :all` 与边的关系。

<details markdown="1">
<summary>English</summary>

Three checks: list the chain in execution order via `tsort_each`; filter by group with `belongs_to?`; and print a single initializer's `before`/`after` edges. If the first one runs, you understand the tsort; if you can explain why `:load_environment_hook` lands early, you understand how `group: :all` interacts with the edges.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 我的 initializer 不跑 | 写了但没进链（没在 Railtie/Engine/Application 里注册），或 group 不匹配 | 用自检命令 1 确认它是否在列表里 |
| 顺序和我写的不一致 | 顺序由 `before:`/`after:` 的边决定，不是数组顺序 | 补 `before:`/`after:`，别靠位置 |
| 第二次 `initialize!` 没反应 | `@ran` 已设置 | 换进程；测试里别指望重跑 |
| 想在所有 group 都跑 | 需要 `group: :all` | 注意它会跳过 group 过滤，容易在测试里意外执行 |
| 升级 Rails 后行号全错 | 行号随版本漂 | 重跑 `tools/source_index.py --ref <新 tag>` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| My initializer never runs | Not registered into the chain, or the group doesn't match | Use check 1 to see whether it's in the list |
| Order differs from file order | Edges (`before:`/`after:`) decide, not array position | Add explicit edges; don't rely on placement |
| A second `initialize!` does nothing | `@ran` is already set | New process; don't expect re-runs in tests |
| It must run for every group | Needs `group: :all` | Remember it bypasses group filtering, which can surprise tests |
| Line numbers broke after a Rails upgrade | Line numbers drift | Re-run `tools/source_index.py --ref <new tag>` |

</details>

## 参考

- `railties` 8.1.3：`lib/rails/application.rb`（`initialize!` 与 `initializers`）、`lib/rails/initializable.rb`（`Initializer`、`Collection`、`run_initializers`）、`lib/rails/application/bootstrap.rb` 与 `finisher.rb`（两段的 initializer 清单）。
- [Rails 源码地图](/learning/rails-source-map/)：十二个组件的章节与进度。
- [Rails 启动与装配研究](/learning/rails-railties/)：本组件页的分章与阅读顺序。

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `railties/lib/rails/application.rb` | L440-L445 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application.rb#L440-L445) |
| `railties/lib/rails/application.rb` | L447-L451 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application.rb#L447-L451) |
| `railties/lib/rails/initializable.rb` | L63-L68 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/initializable.rb#L63-L68) |
| `railties/lib/rails/initializable.rb` | L100-L104 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/initializable.rb#L100-L104) |
| `railties/lib/rails/application/bootstrap.rb` | L13-L19 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application/bootstrap.rb#L13-L19) |
| `railties/lib/rails/application/bootstrap.rb` | L95 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application/bootstrap.rb#L95) |

<!-- source-index:end -->
