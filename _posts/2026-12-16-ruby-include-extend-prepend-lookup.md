---
title: "Ruby 的 include、extend、prepend 与方法查找链"
date: 2026-12-16 01:30:00 +0800
categories: [ruby, internals]
tags: [ruby, module, include, extend, prepend, ancestors, singleton-class, method-lookup, concern]
description: >-
  `include`、`extend`、`prepend` 都在改方法查找链，但改的位置完全不同：一个进实例链、一个进单例类、
  一个插到类前面。这篇把三种操作的祖先链顺序、super 行为、钩子（append_features/extend_object）、
  extend self 和 ActiveSupport::Concern 的用法放在一起，配可复现的 ancestors 输出与踩坑表。
---

> 前置：[ActiveSupport::Concern：三段式到底在 append_features 里做了什么](/posts/activesupport-concern/) ·
> [CRuby 的类是怎么构建出来的](/posts/cruby-class-building/) ·
> 专栏：[Ruby 源码研究](/learning/ruby/)、[Active Support 工具箱研究](/learning/rails-activesupport/)。
> 实测环境：Ruby 3.3.8；Rails 侧 `activesupport` 8.1.3（Concern 行号以该版本为准）。

`include`、`extend`、`prepend` 经常被简化成"`include` 加实例方法、`extend` 加类方法"，
但这句话既不全对，也解释不了 `super` 为什么能穿到下一层、`extend A, B` 的顺序为什么和两次 `extend`
相反、以及为什么定义 Concern 要用 `extend ActiveSupport::Concern` 而不是 `include`。

这三个操作改的都是**方法查找链**，只是插入点不同。把祖先链画出来，后面的行为就都能推出来。

## TL;DR

| 操作 | 接收者 | 方法放到哪 | 查找位置 | 钩子 |
| --- | --- | --- | --- | --- |
| `include M` | 类 / 模块 | `M` 的实例方法成为接收者实例的方法 | 类自身方法之后、父类之前；**后 include 的排前面** | `M.append_features` → `M.included` |
| `prepend M` | 类 / 模块 | 同上，但插在类**前面** | 类自身方法之前；后 prepend 的排前面 | `M.prepend_features` → `M.prepended` |
| `extend M` | 任意对象 / 类 / 模块 | `M` 的实例方法成为接收者的**单例方法** | 对象单例类里，先于其类；对类而言就是类方法 | `M.extend_object` → `M.extended` |

- `include` 不改接收者自己的方法，也不给接收者加类方法；`extend` 只影响接收者本身（对类就是类方法），不影响它的实例。
- `prepend` 用来**拦截/包装**已有方法，方法里 `super` 会继续往祖先链下一层找。
- `super` 永远从"当前方法 owner 在查找链中的下一个位置"继续，不会重新从 receiver 开头找。
- 顺序很好记但容易写反：`include A; include B` → `[C, B, A]`；`extend A; extend B` → 单例链 `[B, A]`；但 `extend A, B` → `[A, B]`。
- `extend self` 让模块的实例方法同时可作模块方法；`module_function` 则是复制并私有化实例版本。
- 定义 Concern 必须 `extend ActiveSupport::Concern`；用 Concern 用 `include MyConcern` 或 `prepend MyConcern`；`extend MyConcern` 会绕过 Concern 的 `included`/`ClassMethods` 钩子。

<details markdown="1">
<summary>English</summary>

`include M` inserts `M`'s instance methods into the receiver's instance lookup chain; `prepend M` inserts them before the receiver; `extend M` adds them to the receiver's singleton class (class methods for a class, singleton methods for an object). `super` continues from the next position after the current method's owner. Order: repeated `include`/`extend`/`prepend` put the latest first, while `extend A, B` produces `[A, B]` (opposite of two separate `extend` calls). `extend self` exposes module instance methods as module methods; `module_function` copies and privatizes instance versions. Defining a Concern uses `extend ActiveSupport::Concern`; using one uses `include`/`prepend`, while `extend MyConcern` bypasses Concern's hooks.

</details>

## 一、先看方法查找链：单例类 + ancestors

Ruby 里每个对象都有一个隐式的**单例类**（singleton class / eigenclass）。调用 `obj.foo` 时，查找顺序大致是：

```text
obj 的单例类（对象级 extend 或 class << obj 里的方法、模块）
  → obj 的类
  → prepend 到类前面的模块
  → 类自身定义的方法
  → include 到类里的模块（后 include 的先查）
  → 父类，重复以上
  → Object → Kernel → BasicObject
```

调类方法 `SomeClass.foo` 时，receiver 是类对象本身，走它自己的单例类：

```text
SomeClass 的单例类（def self.foo、通过 extend 混入的模块）
  → 父类的单例类
  → Class → Module → Object → Kernel → BasicObject
```

直接打印出来：

```ruby
module A; def who = :A; end
module B; def who = :B; end
module P; def who = [:P, super]; end

class C
  include A
  include B
  prepend P
  def who = [:C, super]
end

p C.ancestors
# [P, C, B, A, Object, Kernel, BasicObject]

p C.new.who
# [:P, [:C, [:B, [:A, nil]]]]
```

`C.new.who` 从 `P` 开始，`super` 依次穿到 `C`、`B`、`A`；每个方法里 `super` 找的是**自己 owner 之后**的下一个定义，不是重新从 `P` 开头。

几个工具方法：

```ruby
C.ancestors                  # 完整查找链（类 + 模块 + 父类）
C.included_modules           # 只看 include 进来的模块
C.singleton_class.ancestors  # 类方法查找链
C.new.method(:who).owner     # 实际命中的模块/类
C.method(:new).owner         # Class
C.instance_method(:who).owner
```

注意：这里说的是**方法查找链**。常量查找是"词法作用域优先，再查 ancestors"，和这里不是同一条链。

<details markdown="1">
<summary>English · Lookup chain</summary>

Every object has a singleton class. `obj.foo` looks up through the object's singleton class, then its class, prepended modules, its own methods, included modules (last included first), then superclasses down to Object/Kernel/BasicObject. Class methods start in the class's singleton class. `super` resumes after the current method's owner rather than restarting at the receiver. `C.ancestors`, `C.singleton_class.ancestors`, and `method(:foo).owner` expose the chain. Constant lookup is lexical-first and is a separate mechanism.

</details>

## 二、`include`：把模块混进实例方法链

```ruby
module Greetable
  def greet = "hello"
end

class User
  include Greetable
end

User.ancestors              # [User, Greetable, Object, Kernel, BasicObject]
User.new.greet              # "hello"
User.new.is_a?(Greetable)   # true
User.greet                  # NoMethodError（实例方法，不是类方法）
```

### 2.1 顺序与嵌套

```ruby
class C
  include A
  include B
end
C.ancestors # [C, B, A, ...] —— 后 include 的 B 先查
```

如果 `M` 自己又 `include N`：

```ruby
module N; def n = :n; end
module M
  include N
  def m = :m
end

class D
  include M
end

D.ancestors # [D, M, N, Object, Kernel, BasicObject]
D.new.n     # :n
```

`include M` 会把 `M` 及其已包含的依赖一起放进祖先链；重复 include 同一模块不会重复插入，已经存在就跳过。

### 2.2 钩子：`append_features` 与 `included`

`include` 一个模块 `M` 时，Ruby 实际调用：

```text
M.append_features(D)   # 把 M 插入 D 的祖先链；默认实现就是 super
  → M.included(D)      # 常用的"混入后做什么"钩子
```

在 `included` 里可以做宿主类级别的初始化，比如 `base.extend SomeClassMethods`、`base.class_eval do ... end`。如果覆盖了 `append_features` 却不调 `super`，模块本身不会被真正 include 进去。

<details markdown="1">
<summary>English · include</summary>

`include M` puts `M`'s instance methods after the class's own methods but before its superclass; last included wins; including a module also brings in its included modules. It calls hooks `M.append_features(D)` then `M.included(D)`. `included(base)` is where modules commonly extend class methods or run `base.class_eval`.

</details>

## 三、`extend`：把方法加到接收者的单例类

```ruby
module Formatting
  def format_name = name.upcase
end

class User
  extend Formatting
  def self.label = "User"

  def initialize(name)
    @name = name
  end
  attr_reader :name
end

User.format_name         # "USER"：类方法
User.label               # "User"：自己定义的类方法
User.new.format_name     # NoMethodError：实例拿不到
User.new.name            # "alice"
```

`extend` 把模块放进接收者的**单例类**的祖先链：

```ruby
User.singleton_class.ancestors
# [#<Class:User>, Formatting, #<Class:Object>, ..., Class, Module, ...]
```

对**任意对象**也可以 `extend`：

```ruby
obj = Object.new
obj.extend(Greetable)
obj.greet   # "hello" —— 只有这一个对象会
```

### 3.1 `def self.foo`、`class_methods` 与 `extend` 的区别

```ruby
module M
  def self.foo = :foo   # 只定义在模块 M 自己身上
end

class User
  include M
end

M.foo       # :foo
User.foo    # NoMethodError
```

- `def self.foo` 在模块体内：方法属于模块对象本身，不会传给 include 它的类。
- `include M`：只把 `M` 的实例方法给类的实例，不会变成类方法。
- `extend M`：把 `M` 的实例方法变成接收者（类或对象）的单例方法。
- Concern 里要定义"被 include 后成为宿主类方法的方法"，用 `class_methods do ... end`（内部生成 `ClassMethods` 再由 Concern 在 include 时 `base.extend`）。

### 3.2 `extend` 的顺序陷阱

```ruby
class A
  extend X
  extend Y
end
# 单例链: [#<Class:A>, Y, X, ...] —— 后 extend 的 Y 先查

class B
  extend X, Y
end
# 单例链: [#<Class:B>, X, Y, ...] —— 参数顺序相反！
```

`extend X, Y` 是逐个对参数倒序做 `extend_object` 再统一调用 `extended`，所以链里的顺序和两次分开 `extend` 相反。不要靠记忆，直接看：

```ruby
B.singleton_class.ancestors
```

### 3.3 `extend self` 与 `module_function`

工具模块常见两种写法：

```ruby
module MathHelpers
  extend self

  def double(x) = x * 2
end

MathHelpers.double(3) # 6 —— 模块自己也能调用
```

`extend self` 就是把模块作为对象 `extend` 自己，因此实例方法同时成为模块方法。另一种是 `module_function`：

```ruby
module MathHelpers2
  module_function

  def double(x) = x * 2
end

MathHelpers2.double(3) # 6
```

区别：`module_function` 会把方法复制成模块单例方法，并把实例版本设为 `private`；`extend self` 则保持实例方法 public，只是额外可用作模块方法（也常用于模块内的 `def self.helper` 需求）。

### 3.4 `extend` 的钩子与 Concern 的关系

`extend M` 调用的是：

```text
M.extend_object(obj)   # 默认行为：把 M 放进 obj 的单例类
  → M.extended(obj)    # 钩子
```

它**不会**调用 `append_features` 或 `included`。这就是为什么 `extend ActiveSupport::Concern` 的钩子能生效、而 `include ActiveSupport::Concern` 不行，也是为什么 `class Host; extend MyConcern; end` 不会跑 Concern 的 `included` 块和 `ClassMethods`。

<details markdown="1">
<summary>English · extend</summary>

`extend M` adds `M`'s instance methods to the receiver's singleton class: class methods for a class, singleton methods for one object. `def self.foo` inside a module only defines a method on the module itself; `include` doesn't make class methods; `extend` does. Repeated `extend X; extend Y` yields `[Y, X]` in the singleton chain, while `extend X, Y` yields `[X, Y]`. `extend self` makes module instance methods callable on the module; `module_function` copies them to the module singleton and privatizes the instance versions. `extend` calls `extend_object` then `extended`, not `append_features`/`included`, which is why it bypasses Concern hooks.

</details>

## 四、`prepend`：插到类前面，用来拦截/包装

```ruby
module Logging
  def save
    puts "before save"
    result = super
    puts "after save"
    result
  end
end

class Post
  prepend Logging

  def save = :saved
end

Post.ancestors # [Logging, Post, Object, Kernel, BasicObject]
Post.new.save
# before save
# saved
# after save
```

- `prepend M` 把 `M` 放在类自身**前面**，所以 `M#save` 先命中，`super` 再进 `Post#save`。
- 多个 prepend：`prepend A; prepend B` → `[B, A, C, ...]`，后 prepend 的先查。
- 钩子：`M.prepend_features(C)` → `M.prepended(C)`。
- 和 `include` 一样，`prepend` 也可以用于 Concern；`ActiveSupport::Concern` 支持 `prepended do ... end`，并把 `ClassMethods` prepend 到宿主的单例类。
- 与 `alias_method_chain` 相比，`prepend + super` 不需要重命名原方法，调用链更清晰，也不会污染原方法的可见性。

<details markdown="1">
<summary>English · prepend</summary>

`prepend M` places `M` before the receiver in the ancestor chain, so its methods intercept the receiver's methods and `super` calls into the class implementation. Last prepended runs first. Hooks are `prepend_features` then `prepended`. Concerns support `prepend` and `prepended do ... end`, prepending `ClassMethods` to the host's singleton class as well.

</details>

## 五、把三者放在一张表里

| 想做什么 | 写法 | 例子 |
| --- | --- | --- |
| 让类的**实例**获得一组方法 | `include M` | `class User; include Greetable; end` |
| 让类本身获得一组**类方法** | `extend M` | `class User; extend Formatting; end` |
| 只让**某一个对象**获得方法 | `obj.extend(M)` | 测试替身、临时对象扩展 |
| 覆盖/包装类已有方法并可 `super` | `prepend M` | 日志、权限、降级、兼容补丁 |
| 模块方法（同时保留实例方法） | `extend self` | 工具模块 |
| 模块方法（实例版本 private） | `module_function` | 工具模块 |
| 定义可混入的 Concern | `extend ActiveSupport::Concern` | `module Trackable` |
| 使用 Concern | `include MyConcern` / `prepend MyConcern` | 模型/控制器里 |

<details markdown="1">
<summary>English · Choosing the operation</summary>

`include` for instance behavior; `extend M` for class methods or one object's singleton methods; `obj.extend(M)` for a single object; `prepend` to wrap/override with `super`; `extend self` or `module_function` for utility modules; `extend ActiveSupport::Concern` to define a Concern and `include`/`prepend` to use it.

</details>

## 六、`ActiveSupport::Concern` 为什么必须 `extend`

定义 Concern：

```ruby
module Trackable
  extend ActiveSupport::Concern

  included do
    # 在宿主类上下文执行，比如 has_many / validates / scope
  end

  class_methods do
    def tracked? = true
  end

  def track! = :tracked
end

class Post
  include Trackable
end

Post.tracked?      # true
Post.new.track!    # :tracked
```

`extend ActiveSupport::Concern` 做两件事：

1. 把 Concern 的实例方法（`append_features`、`prepend_features`、`included`、`prepended`、`class_methods`）加到 `Trackable` 的**单例类**，于是这些成为 `Trackable` 自己的模块方法/DSL；
2. 触发 `ActiveSupport::Concern.extended(Trackable)`（`activesupport/lib/active_support/concern.rb:125-127`），给 `Trackable` 初始化 `@_dependencies = []`。

之后 `Post.include(Trackable)` 时，Ruby 调用的是被 Concern 覆盖过的 `Trackable.append_features(Post)`（`activesupport/lib/active_support/concern.rb:129-140`）：

```text
先 include @_dependencies 里的依赖
  → super（普通 Module#append_features，把 Trackable 插入 Post 的 ancestors）
  → Post.extend ClassMethods（如果存在）
  → Post.class_eval(&@_included_block)
```

而 `include ActiveSupport::Concern` 是错的：它不触发 `extended` 钩子（没有 `@_dependencies`），不给模块安装 `included`/`class_methods` DSL，还会把 Concern 的内部方法混进将来包含它的类的实例里。`prepend ActiveSupport::Concern` 同理也不对；`prepend`/`include` 是拿来用**已经定义好的** Concern 的：

```ruby
class Post
  include Trackable
  # 或
  # prepend Trackable
end
```

如果一个 Concern 依赖另一个 Concern，在模块体里写 `include OtherConcern` 即可：因为 `Trackable` 也有 `@_dependencies`，`OtherConcern.append_features(Trackable)` 会走进"base 也是 Concern"的分支，只记录依赖，等真正 include 到宿主时再展开。细节见 [ActiveSupport::Concern：三段式到底在 append_features 里做了什么](/posts/activesupport-concern/)。

<details markdown="1">
<summary>English · Why ActiveSupport::Concern must be extended</summary>

`extend ActiveSupport::Concern` makes Concern's helper methods (`append_features`, `prepend_features`, `included`, `prepended`, `class_methods`) singleton methods of your module and runs the `extended` hook that initializes `@_dependencies` (`activesupport/lib/active_support/concern.rb:125-127`). Then `include Trackable` invokes the overridden `append_features` (`activesupport/lib/active_support/concern.rb:129-140`): include dependencies, `super`, extend `ClassMethods`, class_eval the `included` block. `include ActiveSupport::Concern` has neither effect and leaks internals into host instances. Use `include`/`prepend` to consume a Concern; `extend MyConcern` bypasses Concern hooks.

</details>

## 七、运行时探针

```ruby
# module_probe.rb
module A; def who = :A; end
module B; def who = :B; end
module P; def who = [:P, super]; end

class C
  include A
  include B
  prepend P

  def who = [:C, super]
end

puts C.ancestors.inspect
# [P, C, B, A, Object, Kernel, BasicObject]
puts C.new.who.inspect
# [:P, [:C, [:B, [:A, nil]]]]

module M
  def hi = :hi
end

class D
  extend M
end

puts D.hi.inspect                      # :hi
puts D.new.respond_to?(:hi).inspect    # false
puts D.singleton_class.ancestors.first(3).inspect
# [#<Class:D>, M, #<Class:Object>]

module Bad
  include ActiveSupport::Concern   # 反例
end

puts Bad.instance_variable_get(:@_dependencies).inspect # nil
```

`C.ancestors` 的顺序就是 `super` 的顺序；`D.singleton_class.ancestors` 说明 `extend` 只进了类方法链；`Bad` 的 `@_dependencies` 是 `nil`，证明 `include ActiveSupport::Concern` 并没有把它变成 Concern。

<details markdown="1">
<summary>English · Runtime probe</summary>

The probe prints `C.ancestors` (`[P, C, B, A, ...]`) and the `super` chain from `who`; shows `extend M` adding `M` to `D.singleton_class.ancestors` while `D.new` does not respond to `hi`; and shows `include ActiveSupport::Concern` leaves `@_dependencies` nil.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| `User.greet` 报 `NoMethodError` | `include` 只给实例方法 | 要类方法用 `extend M`，或在 Concern 里用 `class_methods` |
| 对象的实例方法被 `extend` 后拿不到 | `extend M` 加到对象/类的单例类 | 给实例用 `include M` |
| 两个模块都定义同名方法，想控制谁先 | 查找顺序由 include/prepend 顺序决定 | 后 include 优先、后 prepend 优先；用 `ancestors` 验证 |
| 想包装已有方法但不敢重命名 | 需要 `super` 链 | 用 `prepend Logging`，方法内 `super` |
| 定义 Concern 后 `included` 块没执行 | 用了 `include ActiveSupport::Concern` | 改为 `extend ActiveSupport::Concern` |
| `extend MyConcern` 后 `included`/`ClassMethods` 没生效 | `extend` 不走 `append_features` | 用 `include MyConcern` / `prepend MyConcern` |
| `extend A, B` 顺序和预期相反 | 参数顺序与连续 `extend` 相反 | 看 `singleton_class.ancestors`，或拆成两次 `extend` |
| `super` 找不到方法 | 当前方法 owner 后面没有同名方法 | 用 `method(:foo).owner` 看链，确认是否有拼写或模块顺序问题 |

<details markdown="1">
<summary>English · Troubleshooting</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| `User.greet` raises `NoMethodError` | `include` only adds instance methods | Use `extend M`, or `class_methods` in a Concern |
| Instance methods missing after `extend M` | `extend` adds to singleton class | Use `include M` for instances |
| Two modules define the same method; wrong winner | Lookup order follows include/prepend order | Last include/prepend wins; verify with `ancestors` |
| Wrapping an existing method without aliases | Need a `super` chain | `prepend` a module and call `super` |
| Concern `included` block never runs | Used `include ActiveSupport::Concern` | Change to `extend ActiveSupport::Concern` |
| `extend MyConcern` skips `included`/`ClassMethods` | `extend` doesn't call `append_features` | Use `include`/`prepend` for the Concern |
| `extend X; extend Y` order vs `extend X, Y` | Argument order is reversed | Check `singleton_class.ancestors` |
| `super` cannot find a method | No same-name method after current owner | Inspect `method(:foo).owner` |

</details>

## 参考

- [ActiveSupport::Concern：三段式到底在 append_features 里做了什么](/posts/activesupport-concern/)
- [CRuby 的类是怎么构建出来的：从 rb_define_class 到 defineclass 指令](/posts/cruby-class-building/)
- [Ruby 源码研究](/learning/ruby/) · [Active Support 工具箱研究](/learning/rails-activesupport/)
- `activesupport` 8.1.3：`lib/active_support/concern.rb`（`extended`、`append_features`、`prepend_features`）

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（Rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activesupport/lib/active_support/concern.rb` | L125-L127 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/concern.rb#L125-L127) |
| `activesupport/lib/active_support/concern.rb` | L129-L140 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/concern.rb#L129-L140) |

<!-- source-index:end -->
