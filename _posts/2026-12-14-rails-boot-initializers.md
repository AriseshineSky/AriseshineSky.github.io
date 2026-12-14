---
title: "Rails 怎么启动：三段 initializer 与一次 tsort"
date: 2026-12-14 09:20:00 -0600
categories: [rails, internals]
tags: [rails, railties, boot, initializers, tsort, zeitwerk, middleware]
description: >-
  bin/rails server 背后没有魔法，只有一条被 tsort 排过序的 initializer 链表：Bootstrap 一段、每个 railtie 一段、
  Finisher 一段。initialize! 只做四件事，@ran 让整条链在一个进程里只跑一次，group: :all 让它无视分组。
  本文对着 railties 8.1.3 的行号拆开这套机制，说清 @initialized 到底防住哪一类重复启动
  （多进程、fork、并发线程、半截 boot 都不在它管辖内），并给出四条自检命令。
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
- **`@initialized` 只防"同一个实例、同一个进程、第二次调用"**：多进程（cluster / Sidekiq / runner）、同进程第二个 Application 实例、并发线程、以及 `@ran` 置位前的半截 boot，它一个都挡不住。
- **拼错的 `before:`/`after:` 不会报错**，那条边被静默丢弃——"顺序莫名其妙"通常就是这么来的。

<details markdown="1">
<summary>English</summary>

`bin/rails server` looks like a black box: hundreds of initializers, plus questions like "why didn't mine run" and "why is the order reversed". It only uses three mechanisms — **three concatenated segments, TSort topological ordering, and `before:`/`after:` as edges** — plus two flags (`@initialized`, `@ran`).

- `initialize!` does four things: refuse double init, `run_initializers(group, self)`, set `@initialized`, return self.
- The chain is **three segments**: `Bootstrap.initializers_for(self)` + each railtie's own + `Finisher.initializers_for(self)`.
- Ordering is **TSort**, not array order; `before:`/`after:` add edges and `run_initializers` walks with `tsort_each`.
- **`@ran` makes initializers run once per process**; a later `initialize!` with any group does nothing but set `@initialized`.
- `group: :all` matches **every** group — that's how `load_active_support`, `set_eager_load` and `bootstrap_hook` behave.
- Initializer names are **cross-gem slots**, not local order: `setup_once_autoloader` is `after: :set_eager_load_paths, before: :bootstrap_hook`.
- **`@initialized` only guards a second call on the same instance in the same process**: extra processes (cluster, Sidekiq, runner), a second Application instance, concurrent threads, and a half-finished boot before `@ran` is set are all outside its reach.
- **A misspelled `before:`/`after:` does not raise** — the edge is dropped silently, which is where "the order makes no sense" usually comes from.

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

还有一条默认边，文档里几乎不提：**声明时不给 `before:`，DSL 会自动补一条 `after: <同一个 railtie 里上一条>`**。

```ruby
# railties/lib/rails/initializable.rb:130-136
def initializer(name, opts = {}, &blk)
  raise ArgumentError, "A block must be passed when defining an initializer" unless blk
  opts[:after] ||= initializers.last&.name unless initializers.has?(opts[:before])
  initializers << Initializer.new(
    name, nil, before: opts[:before], after: opts[:after], group: opts[:group], &blk
  )
end
```

源码：`railties/lib/rails/initializable.rb:130-136`。

所以"默认按声明顺序跑"是真的，只是它由一条边实现，而不是数组下标：

- 默认边的另一端是**同一个 railtie 内**的上一条，不是全局上一条；跨段顺序来自拼接（`Bootstrap` → 各 railtie → `Finisher`）之后 tsort 的遍历起点；
- 显式 `before:` / `after:` 只覆盖这一条默认边，别的边不受影响；
- 因此"写在后面却先跑"只会发生在你显式给了边的时候。

这就是为什么：

- 顺序不能靠"我写在别人的后面"来**保证**——补一句 `before: :bootstrap_hook`，声明位置就不再决定位置；
- 引用了不存在的名字**不会**报错：`@resolve` 是 `Hash.new { Set.new }`（`railties/lib/rails/initializable.rb:44-45`），查不到就是空集，边被静默丢弃；只有成环才抛 `TSort::Cyclic`。这是"顺序莫名其妙"最常见的来源，第六节第 4 条命令专门查它；
- `group` 只过滤"跑不跑"，**不影响排序**——所有 initializer 都参与建图，只是执行时按 group 过滤。

<details markdown="1">
<summary>English</summary>

`run_initializers` returns early when `@ran` is defined, then walks `initializers.tsort_each` and runs only those whose `belongs_to?(group)` is true. `Collection` includes Ruby's `TSort`, and `before:`/`after:` merely add an edge (`tsort_each_child` walks `@order[name]` and resolves each name).

There is also an implicit edge nobody documents: `initializer` fills in `after: <previous name in the same railtie>` when no `before:` is given, so declaration order is a real edge rather than a convention.

Consequences: explicit `before:`/`after:` override that default edge — that is the only way a later declaration can run earlier; a missing name is **dropped silently**, because `@resolve` is a `Hash.new { Set.new }`, so the edge resolves to nothing and only an actual cycle raises `TSort::Cyclic`; and `group` filters execution only — every initializer participates in the graph regardless of group.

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

## 六、四条自检命令

```bash
# 1. 整条链的名字（按执行顺序）
bin/rails runner 'Rails.application.initializers.tsort_each { |i| puts i.name }'

# 2. 只看某个 group 会跑哪些
bin/rails runner 'Rails.application.initializers.tsort_each { |i| puts i.name if i.belongs_to?(:after_initialize) }'

# 3. 谁依赖谁（某个名字的边）
bin/rails runner 'i = Rails.application.initializers.find { |x| x.name == :setup_once_autoloader }; p i.before, i.after'

# 4. 找悬挂边：拼错的 before/after 不报错，只会静默失效
bin/rails runner 'c = Rails.application.initializers; c.tsort_each { |i| [i.before, i.after].compact.each { |d| puts "#{i.name} -> #{d} (missing)" unless c.has?(d) } }'
```

第 1 条能跑通，说明你理解了 tsort；能解释第 1 条的输出里为什么 `:load_environment_hook` 排在很前面，说明你理解了 `group: :all` 与边的关系。第 4 条输出为空，说明没有拼错名字的边——`has?` 只查名字表（`railties/lib/rails/initializable.rb:95-97`），不会因为默认 proc 而误报。

<details markdown="1">
<summary>English</summary>

Three checks: list the chain in execution order via `tsort_each`; filter by group with `belongs_to?`; and print a single initializer's `before`/`after` edges. If the first one runs, you understand the tsort; if you can explain why `:load_environment_hook` lands early, you understand how `group: :all` interacts with the edges.

</details>

## 七、@initialized 到底防住了哪一类"重复启动"

答案很短：**同一个 Application 实例、同一个进程、第二次调用**。这三条边界代码里没有一行去强制，只能靠约定守住。

```ruby
# railties/lib/rails/application.rb:107-109
def initialize(initial_variable_values = {}, &block)
  super()
  @initialized       = false
```

```ruby
# railties/lib/rails/application.rb:131-134
def initialized?
  @initialized
end
```

源码：`railties/lib/rails/application.rb:107-109`、`railties/lib/rails/application.rb:131-134`。`application.rb` 与 `initializable.rb` 里**没有一把锁**（`grep -c Mutex` 都是 0），所以并发也不在它的能力范围内；`Rails.application=` 只是一个 `attr_writer`（`railties/lib/rails.rb:42`），换个实例就换了一个 `@initialized`。

| 重复启动的形态 | 挡住？ | 机制 | 正确做法 |
| --- | --- | --- | --- |
| 同进程第二次 `Rails.application.initialize!` | 是 | `railties/lib/rails/application.rb:441` 抛 `RuntimeError`（消息是字符串，没有专门的异常类） | 只留一个 boot 入口，例如 `config/environment.rb` |
| 换 group 再调一次 | 是 | `@initialized` 与 group 无关 | 分组只在第一次调用时有意义 |
| 先 `initialize!(:custom)` 再 `initialize!` | 是，但更糟 | 第一次就置了 `@ran` 与 `@initialized`，默认链**永远不会跑** | 不要用非默认 group 做"部分 boot" |
| 同进程第二个 Application 实例 | 否 | `@initialized` 是实例变量（`:109`），新实例从 `false` 开始 | 一个进程一个 Application；要重来就换进程 |
| 多进程：cluster 不开 preload、Sidekiq、`rails runner` 循环、并行测试 | 否 | 每个进程各有一份 `@initialized`，各跑一遍 | 把"每进程一次"当契约 |
| Puma `preload_app!` + fork | 否（这是想要的） | 子进程继承 `@ran = true`，initializer 不重跑；连接/线程/文件句柄也不会重建 | `on_worker_boot` 里重建连接 |
| Spring 之类的 preloader | 否 | 父进程 boot 一次，命令在 fork 里跑；改代码换的是 preloader 进程 | 同上：别把进程状态放在 fork 之前 |
| 两个线程同时 `initialize!` | 否 | 检查与置位之间没有锁（TOCTOU） | 在起线程之前 boot |
| initializer 中途抛异常后重试 | 否，而且会重复副作用 | `@ran = true` 在循环**之后**（`railties/lib/rails/initializable.rb:100-106`），`@initialized` 也在 `run_initializers` 返回之后（`railties/lib/rails/application.rb:443`） | initializer 要幂等；副作用挪到 `after_initialize` 之后 |
| 同名 initializer 注册两次（gem 被两条 load path 各 require 一次） | 否 | 名字只用来连边：`@resolve[name]` 是可容纳多个对象的 Set（`railties/lib/rails/initializable.rb:73-79`），tsort 按对象遍历 | 名字加前缀；用第六节第 1 条命令数一遍 |
| 绕过 `initialize!` 直接调 `run_initializers` | 部分 | 第一次会真跑并置 `@ran`；之后 `initialize!` 只把 `@initialized` 置真，什么也不跑 | 别直接调（`# :nodoc:`） |
| 开发期 `reload!` | 无关 | 只重跑 `to_prepare` 回调（`railties/lib/rails/application/finisher.rb:72-74`），initializer 不重跑 | `to_prepare` 块必须幂等 |
| `require` 同一个文件两次 | 无关 | Ruby 的 require 锁，与 `@initialized` 无关 | — |

两个由代码位置决定的结论：

1. **`@ran` 置位在循环之后**。跑到一半炸了不会被记住，下次从头再来，前面已经产生副作用的 initializer 会执行第二遍——这是唯一真正危险的重试路径，也是"initializer 要幂等"的硬理由。
2. **`@initialized` 只拦"调用"，不拦"执行"**。第二次什么也没做，真正的原因是 `run_initializers` 第一行的 `@ran`（`railties/lib/rails/initializable.rb:100-106`）；`@initialized` 的作用只是把"静默无操作"升级成"直接报错"。

顺带说清 `after_initialize` 的归属：它不是 initializer，而是 lazy load hook——`config.after_initialize` 注册到 `ActiveSupport.on_load(:after_initialize)`（`railties/lib/rails/railtie/configuration.rb:70-72`），由 `finisher_hook` 触发一次（`railties/lib/rails/application/finisher.rb:92-94`）。

```ruby
Rails.application.initialized?                          # => true
Rails.application.instance_variable_get(:@ran)          # => true
Rails.application.initialize!                           # RuntimeError: Application has been already initialized.
```

<details markdown="1">
<summary>English · What the guard actually covers</summary>

Its scope is one instance, one process, one call site. `@initialized` is a plain ivar set in `initialize` and read by `initialized?`; there is no mutex anywhere in `application.rb` or `initializable.rb`, and `Rails.application=` is just an `attr_writer`, so swapping the instance also swaps the flag.

It raises (a bare string, hence `RuntimeError`) on a second `initialize!` on the same instance — including with a different group, and including the pathological case where the first call used a custom group, which permanently marks the app initialized and @ran while the default chain never ran.

It cannot see: other processes (cluster without preload, Sidekiq, `rails runner`, parallel tests); forked children under `preload_app!` (they inherit `@ran`, so initializers do *not* re-run, but neither do connections or threads); a second Application instance; two threads racing the check; duplicate registrations of the same initializer name (names order the graph, they do not dedupe it); or a boot that fails halfway, because `@ran = true` runs *after* the loop and `@initialized` after that, so a retry replays every initializer that already produced side effects.

Two consequences follow from those line positions: a half-finished boot is not remembered, which is the only genuinely dangerous retry path; and `@ran`, not `@initialized`, is what makes a second call a no-op — `@initialized` only turns silence into an exception.

Also worth locating: `config.after_initialize` is not an initializer but a lazy load hook registered on `:after_initialize` and fired once by `finisher_hook`.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 我的 initializer 不跑 | 写了但没进链（没在 Railtie/Engine/Application 里注册），或 group 不匹配 | 用自检命令 1 确认它是否在列表里 |
| 顺序和我写的不一致 | 顺序由边决定：`initializer` 会隐式补一条 `after: <同组上一条>`（`railties/lib/rails/initializable.rb:130-136`），显式 `before:`/`after:` 可覆盖它 | 用显式边固定位置，别依赖「看起来相邻」 |
| 第二次 `initialize!` 没反应 | `@ran` 已设置 | 换进程；测试里别指望重跑 |
| 想在所有 group 都跑 | 需要 `group: :all` | 注意它会跳过 group 过滤，容易在测试里意外执行 |
| 升级 Rails 后行号全错 | 行号随版本漂 | 重跑 `tools/source_index.py --ref <新 tag>` |
| 报错 `Application has been already initialized.` | 同进程第二次调用 `initialize!`（`environment.rb` 被 `load` 两次、test helper 又调一次） | 只留一个 boot 入口；测试里只 `require "rails_helper"` |
| 启动失败后重试，副作用出现两次 | `@ran` 在循环之后才置位，半截 boot 不被记住 | initializer 写成幂等；副作用挪到 `after_initialize` 之后 |
| cluster 下每个 worker 都跑一遍 initializer | `@initialized` 是进程内状态，看不到 fork 出来的子进程 | 把"每进程一次"当契约，连接/线程在 `on_worker_boot` 重建 |
| 写了 `after: :拼错的名字`，顺序没变也不报错 | 未知名字的边被静默丢弃 | 用第六节第 4 条命令找悬挂边 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| My initializer never runs | Not registered into the chain, or the group doesn't match | Use check 1 to see whether it's in the list |
| Order differs from file order | Edges decide: `initializer` adds an implicit `after: <previous in the same railtie>`, which explicit edges override | Pin it with explicit edges |
| A second `initialize!` does nothing | `@ran` is already set | New process; don't expect re-runs in tests |
| It must run for every group | Needs `group: :all` | Remember it bypasses group filtering, which can surprise tests |
| Line numbers broke after a Rails upgrade | Line numbers drift | Re-run `tools/source_index.py --ref <new tag>` |
| Raises `Application has been already initialized.` | A second `initialize!` in the same process (`environment.rb` loaded twice, a test helper calling it again) | Keep one boot entry point; tests just `require "rails_helper"` |
| A failed boot retried twice runs side effects twice | `@ran` is set after the loop, so a half-finished boot is not remembered | Make initializers idempotent; move side effects after `after_initialize` |
| Every cluster worker runs the initializers | `@initialized` is per-process state and cannot see forked children | Treat "once per process" as the contract; reconnect in `on_worker_boot` |
| `after: :typo` changes nothing and raises nothing | Unknown names are dropped silently | Use self-check 4 to find dangling edges |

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
| `railties/lib/rails/application.rb` | L107-L109 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application.rb#L107-L109) |
| `railties/lib/rails/application.rb` | L131-L134 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application.rb#L131-L134) |
| `railties/lib/rails/application.rb` | L440-L445 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application.rb#L440-L445) |
| `railties/lib/rails/application.rb` | L441 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application.rb#L441) |
| `railties/lib/rails/application.rb` | L443 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application.rb#L443) |
| `railties/lib/rails/application.rb` | L447-L451 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application.rb#L447-L451) |
| `railties/lib/rails/initializable.rb` | L44-L45 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/initializable.rb#L44-L45) |
| `railties/lib/rails/initializable.rb` | L63-L68 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/initializable.rb#L63-L68) |
| `railties/lib/rails/initializable.rb` | L73-L79 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/initializable.rb#L73-L79) |
| `railties/lib/rails/initializable.rb` | L95-L97 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/initializable.rb#L95-L97) |
| `railties/lib/rails/initializable.rb` | L100-L104 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/initializable.rb#L100-L104) |
| `railties/lib/rails/initializable.rb` | L100-L106 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/initializable.rb#L100-L106) |
| `railties/lib/rails/initializable.rb` | L130-L136 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/initializable.rb#L130-L136) |
| `railties/lib/rails/application/bootstrap.rb` | L13-L19 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application/bootstrap.rb#L13-L19) |
| `railties/lib/rails/application/bootstrap.rb` | L95 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application/bootstrap.rb#L95) |
| `railties/lib/rails.rb` | L42 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails.rb#L42) |
| `railties/lib/rails/application/finisher.rb` | L72-L74 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application/finisher.rb#L72-L74) |
| `railties/lib/rails/application/finisher.rb` | L92-L94 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application/finisher.rb#L92-L94) |
| `railties/lib/rails/railtie/configuration.rb` | L70-L72 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/railtie/configuration.rb#L70-L72) |

<!-- source-index:end -->
