---
title: "ActiveSupport::Concern：三段式到底在 append_features 里做了什么"
date: 2026-12-14 11:55:00 -0600
categories: [rails, internals]
tags: [rails, activesupport, concern, metaprogramming, module, dependencies]
description: >-
  Concern 不是语法糖，而是把"include 一个模块"拆成三件事：带依赖一起 include、extend ClassMethods、执行 included block。
  三件事都发生在 append_features 里，而依赖收集发生在"模块自己还在定义中"的那一刻。
---

> 素材：`activesupport` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 相关：[Callbacks](/learning/rails-activesupport/)（同一套元编程手法的另一半）、[Rails 源码地图](/learning/rails-source-map/)、[Ruby 的 include、extend、prepend 与方法查找链](/posts/ruby-include-extend-prepend-lookup/)（前置的模块与查找链）。

Rails 里几乎每个 `module X extend ActiveSupport::Concern` 都长一个样：`included do ... end`、`class_methods do ... end`、再 `include` 别的 concern。
这套写法之所以能工作，全靠 `append_features` 里的两份逻辑：**依赖收集**与**依赖展开**。

## TL;DR

- Concern 的"三段"是：`included` block（在 base 上 `class_eval`）、`ClassMethods`（`extend` 到 base）、以及 instance 方法（普通 `super`）。
- `append_features(base)` 有两个分支：**base 也是 Concern（正在被定义）** → 把 self 记进它的 `@_dependencies` 并返回 `false`（不真的 include）；
  **base 是普通类** → 先逐个 `include` 依赖、再 `super`、再 `extend ClassMethods`、最后 `class_eval` included block。
- 所以 `module A; include B::Concern; end` 里的 `B` 不会立刻生效——它只是被记成 A 的依赖。
- `included(base = nil, &block)` 支持两种调用形式：定义时给 block，或 `included` 不传参时返回已有 block（用于 `class_eval`）。
- 重复 include 会被 `return false if base < self` 挡住——幂等，但不是"重复执行 block"。

<details markdown="1">
<summary>English</summary>

`Concern` is not sugar: it splits "include a module" into three jobs — include dependencies first, `extend ClassMethods`, then `class_eval` the `included` block — all inside `append_features`. The dependency collection happens earlier, when the concerned module is itself being defined: including another Concern there just records a dependency. Real inclusion skips duplicates (`return false if base < self`), so it is idempotent without re-running blocks.

</details>

## 一、append_features 的两个分支

```ruby
# activesupport/lib/active_support/concern.rb:129-140
def append_features(base) # :nodoc:
  if base.instance_variable_defined?(:@_dependencies)
    base.instance_variable_get(:@_dependencies) << self
    false
  else
    return false if base < self
    @_dependencies.each { |dep| base.include(dep) }
    super
    base.extend const_get(:ClassMethods) if const_defined?(:ClassMethods)
    base.class_eval(&@_included_block) if instance_variable_defined?(:@_included_block)
  end
end
```

源码：`activesupport/lib/active_support/concern.rb:129-140`。

两个分支的目的完全不同：

| 分支 | 触发场景 | 行为 |
| --- | --- | --- |
| base 有 `@_dependencies` | **Concern 定义期间** `include` 另一个 Concern | 只登记依赖，返回 `false`（Ruby 不会真的 include） |
| base 是普通类 | 真正被混入 | 依赖 → `super` → `ClassMethods` → included block |

`@_dependencies` 从哪来？`extend ActiveSupport::Concern` 时，Concern 会给这个模块设一个空数组。
于是"Concern 里 include Concern"变成了**依赖声明**，而不是立即展开——这就是 Rails 里 `included do ... end` 里写 `include Foo` 与模块体里写 `include Foo` 行为不同的原因。

<details markdown="1">
<summary>English</summary>

The branches serve different purposes: while a Concern is being *defined*, including another Concern only appends it to `@_dependencies` and returns `false` (so Ruby doesn't include it yet). On a real class, dependencies are included first, then `super`, then `ClassMethods` is extended, then the `included` block is evaluated. `extend ActiveSupport::Concern` sets up the empty array that makes this deferral possible.

</details>

## 二、included 与 class_methods

```ruby
# :158-...
def included(base = nil, &block)
  if base.nil?
    if instance_variable_defined?(:@_included_block)
      raise MultipleIncludedBlocks
    end
    @_included_block = block
  else
    super
  end
end
```

源码：`activesupport/lib/active_support/concern.rb:158-168`。

```ruby
# :209
def class_methods(&class_methods_module_definition)
```

源码：`activesupport/lib/active_support/concern.rb:209`。

两个 API 各自只有一件事：

- `included do ... end`：**把 block 存起来**，等真正 include 到普通类时再 `class_eval`。所以 block 里的 `has_many`、`validates` 写在"使用者的类上下文"里；
- `class_methods do ... end`：定义一个 `ClassMethods` 模块，真正 include 时 `base.extend` 它——所以那些方法成为**类方法**。

`MultipleIncludedBlocks` 这个异常值得记：**一个 Concern 只能有一个 `included` block**，第二个会直接抛错（而不是默默覆盖）。

<details markdown="1">
<summary>English</summary>

`included(block)` stores the block for later `class_eval` in the including class's context (which is why `has_many` inside it works); a second block raises `MultipleIncludedBlocks`. `class_methods` builds the `ClassMethods` module that gets `extend`ed on inclusion.

</details>

## 三、依赖顺序的坑

```ruby
module A
  extend ActiveSupport::Concern
  include B          # 只是登记依赖
  included { has_many :things }
end

class Post
  include A          # 这里才真正 include B，然后跑 A 的 included block
end
```

依赖是**按登记顺序**展开的（`@_dependencies.each`），而且发生在 `super` 与 included block **之前**。
所以：

- `B` 的 `included` block 先于 `A` 的 block 执行，如果两者都定义同名方法，**后 include 的（A）覆盖前面的**；
- 依赖里如果也用 `class_methods`，扩展顺序同样是 `B` 再 `A`；
- 如果 `B` 依赖 `A` 同时 `A` 依赖 `B`，就会形成环——Ruby 的 include 不会报错，但依赖展开会在运行时表现为"少了一半方法"。

<details markdown="1">
<summary>English</summary>

Dependencies expand in registration order, before `super` and before the `included` block. So `B`'s block runs before `A`'s, later includes override earlier ones, and mutual dependencies produce an `include` cycle that Ruby won't complain about but which silently loses methods.

</details>

## 四、验证

```ruby
# concern_probe.rb —— bin/rails runner
module Trackable
  extend ActiveSupport::Concern

  included do
    attr_accessor :tracked
    puts "included block in #{self}"
  end

  class_methods do
    def tracked? = true
  end

  def track! = (self.tracked = true)
end

class Widget
  include Trackable
end

puts Widget.tracked?            # true（ClassMethods 被 extend）
puts Widget.new.track!          # true（instance 方法来自 super）
```

想观察依赖分支，可以在 Concern 里加 `puts` 到 `append_features` 前后，或在模块体里 `include` 另一个 Concern，
然后看"什么时候打印"——**模块体里 include 时不打印，class include 时才打印**，这就是依赖收集的证据。

<details markdown="1">
<summary>English</summary>

The probe shows the three parts working together. To observe the dependency branch, put a `puts` in the included block and include another Concern inside the module body: nothing prints until a real class includes it.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| Concern 里的 `has_many` 没生效 | 写在了模块体而不是 `included` block 里 | 移到 `included do ... end` |
| 类方法找不到 | 定义成了 `def self.x` 而不是 `class_methods` | 用 `class_methods`，否则不会 extend |
| 第二个 `included` block 抛错 | Concern 只允许一个 | 合并到一个 block |
| 方法被"覆盖一半" | 依赖环 | 拆开依赖，或用 `prepend` 明确顺序 |
| 重复 include 想重新执行 | include 幂等 | 用 `included` 的显式调用或单独初始化钩子 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| `has_many` inside a Concern does nothing | Written in the module body | Move it into `included do ... end` |
| Class methods missing | Defined as `def self.x` | Use `class_methods` |
| Second `included` block raises | Only one allowed | Merge them |
| Half the methods missing | Dependency cycle | Break the cycle, or use `prepend` |
| Re-including to re-run setup | Include is idempotent | Use an explicit initialiser hook |

</details>

## 参考

- `activesupport` 8.1.3：`lib/active_support/concern.rb`（`append_features`、`included`、`class_methods`、`prepend_features`）。
- [Rails 源码地图](/learning/rails-source-map/) · [ActiveSupport 源码研究](/learning/rails-activesupport/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activesupport/lib/active_support/concern.rb` | L129-L140 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/concern.rb#L129-L140) |
| `activesupport/lib/active_support/concern.rb` | L158-L168 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/concern.rb#L158-L168) |
| `activesupport/lib/active_support/concern.rb` | L209 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/concern.rb#L209) |

<!-- source-index:end -->
