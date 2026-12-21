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
> 术语地图：[CRuby 内部术语地图](/posts/cruby-internals-glossary/)。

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

## 八、C 层实现：继承链、`T_ICLASS` 与方法表项的可见性位

前面七节都是"从 Ruby 看会发生什么"。这一节换到 C：`ancestors` 那张顺序表在内核里到底是什么结构，`private` 改的到底是哪一位，以及 `define_method` 为什么在 `class_eval` 里听话、在 `instance_eval` 里不听话。

### 8.1 三个结构体

一个类在 C 里是 `struct RClass` + `rb_classext_t`；方法表是 `ID → rb_method_entry_t *` 的哈希；方法体（ISeq 或 cfunc）单独放在 `rb_method_definition_t` 里。

```text
class C  ──►  struct RClass / rb_classext_t
                ├─ super   ──► 父类，或 include/prepend 产生的 T_ICLASS
                ├─ m_tbl   ──► id_table：ID(:foo) → rb_method_entry_t*
                └─ origin_ ──► 指向自己；被 prepend 时指向"搬出去的原件"

rb_method_entry_t（一个名字一项，method.h:55-61）
  ┌────────────────────────────────────────────────────────┐
  │ flags          ← 低两位是可见性（METHOD_ENTRY_VISI）      │
  │ defined_class  ← 真正定义它的类（可能是一个 T_ICLASS）     │
  │ def            → rb_method_definition_t（方法体，可共享）  │
  │ called_id / owner                                       │
  └────────────────────────────────────────────────────────┘
```

`anchors`：`RCLASS_SUPER`（`internal/class.h:222`）、`RCLASS_ORIGIN`（`:232`）、`rb_method_entry_t`（`method.h:55-61`）。

### 8.2 `include`：插一个 `T_ICLASS`，不动模块本体

`rb_include_module`（`class.c:1800`）→ `do_include_modules_at`（`:1877`）。关键动作是 `rb_include_class_new(module, super_class)`（`:1759`）：为被包含的模块造一个 **`T_ICLASS` 副本**，它的 `m_tbl` 直接**指向模块自己的方法表**（不复制条目），然后把这个副本插进父类链。

```text
class C < Base; include M; end

C ──super──► #<ICLASS M> ──super──► Base ──► Object
│              │                     │
C 的 m_tbl     M 的 m_tbl（共享）      Base 的 m_tbl

查找 :m 时：C 里没有 → ICLASS(M) 命中有 → defined_class 记成那个 ICLASS
（C 在 M 前面，所以 C 自己定义的同名方法优先——这就是 include 不覆盖类自身方法的原因）
```

### 8.3 `prepend`：先把"原件"搬走，再插到前面

`prepend` 的顺序和 `include` 不同，靠 `ensure_origin`（`class.c:2027`）实现：

```text
prepend M 之前：   D ──super──► Base        D.m_tbl = { :m => D 的实现 }

ensure_origin(D)：
  ① origin = T_ICLASS，接管 D 原来的 m_tbl
  ② D.m_tbl 清空；D.origin_ = origin；origin.super = Base；D.super = origin

再插 ICLASS(M)（插在 D 与 super 之间）：
  D ──► ICLASS(M) ──► origin(D 的原方法) ──► Base
        ▲
        └─ search_method0 从 D 出发，D 的表已空，于是先命中 M

ancestors 呈现：[M, D, Base]（Ruby 层看到的名字顺序）
```

**这就解释了 prepend 为什么能"拦截"**：不是它优先级更高，而是**D 自己的方法被搬进了 origin**，链上先遇到的是 M 的 `T_ICLASS`。`rb_prepend_module` 见 `class.c:2050`。

### 8.4 查找：一条 `for` 循环走完 super 链

`search_method0`（`vm_method.c:1685`）是整个方法查找的核心：

```c
for (; klass; klass = RCLASS_SUPER(klass)) {
    if ((me = lookup_method_table(klass, id)) != 0) break;
}
if (defined_class_ptr) *defined_class_ptr = klass;
```

`lookup_method_table`（`:1253`）就是查那张 id_table。循环结束时 `klass` 停在"命中的那一格"——它可能是类，也可能是 `T_ICLASS`，这就是 `me->defined_class` 的由来。`ancestors`、`super`、`instance_method(:x).owner` 全部是这条链的不同投影。

### 8.5 可见性存在"方法表项"上，不在方法体上

`rb_method_visibility_t` 只有四个值（`method.h:31-37`）：`UNDEF 0`、`PUBLIC 1`、`PRIVATE 2`、`PROTECTED 3`，两个 bit。`METHOD_ENTRY_VISI(me)`（`method.h:71`）从 `me->flags` 里取这两位：

```text
        rb_method_definition_t（方法体：ISeq / cfunc，一份）
                 ▲                 ▲
        ┌────────┘                 └────────┐
  me #1: :m  flags=PUBLIC      me #2: :m  flags=PRIVATE
        └────────── 同一个 def，两个表项 ──────────┘
```

所以 `private :m` / `public :m` 这类写法**不重新编译方法**，只改表项的标志位（`rb_method_entry_set(klass, id, me, visi)`，`method.h:228` 声明）。这也是 `alias_method`、`define_method` 能"同一份代码、不同可见性"的原因。

### 8.6 无参 `private`：它改的是 cref 里的词法状态

`rb_mod_private`（`vm_method.c:2968`）→ `set_visibility`（`:2837`）：

```c
static VALUE
set_visibility(int argc, const VALUE *argv, VALUE module, rb_method_visibility_t visi)
{
    if (argc == 0) {
        scope_visibility_check();
        rb_scope_visibility_set(visi);   /* 没有参数：换成"默认可见性" */
        return Qnil;
    }
    set_method_visibility(module, argc, argv, visi);  /* 有参数：改已有表项 */
    ...
}
```

`rb_scope_visibility_set`（`:2252`）→ `vm_cref_set_visibility`（`:2244`）只做一件事：把 `rb_vm_cref()->scope_visi` 写成新值。而 `scope_visi` 是 **`rb_cref_t` 的字段**（`method.h:45-50`），也就是"当前词法作用域的默认可见性"。

**结论**：无参 `private` 不是"把类设成私有"，而是"把当前 cref 的默认值改成 private"，供**之后**的 `def` / `define_method` 读取。它是作用域状态，不是类属性。

### 8.7 调用点：一次检查，三种结果

方法能不能被调用，不在定义处决定，而在调用处由 `rb_method_call_status`（`vm_eval.c:833`）判断：

```text
visi == PUBLIC                        → OK
visi == PRIVATE  && scope == CALL_PUBLIC → method_missing（MISSING_PRIVATE）
visi == PROTECTED && scope == CALL_PUBLIC:
      defined_class = me->owner       （若是 T_ICLASS，取 RBASIC(->klass)）
      self.is_a?(defined_class) ? OK : MISSING_PROTECTED
```

所以 **protected 不是"别人不能调"，而是"接收者必须是同一族"**——C 层就是一次 `rb_obj_is_kind_of`。另外还有一个特例：`original_id == method_missing` 时直接放行，否则 `private` 的 `method_missing` 会再也调不到。

### 8.8 `define_method` 如何与这一切协同

定义路径有两条，最后汇到同一个地方：

```text
  def foo ...                     define_method(:foo) { ... }
      │                                   │
  rb_scope_visibility_get()      rb_vm_cref_in_context(mod, mod)
  （读 cref.scope_visi）             ├─ 找到 → CREF_SCOPE_VISI(cref)
      │                             └─ 找不到 → { PUBLIC, FALSE }
      └──────────────┬────────────────────┘
                     ▼
      rb_add_method(_iseq)(klass, id, ..., visi)     ← 可见性由这里落位
                     ▼
              rb_method_entry_t.flags
```

`rb_mod_define_method`（`proc.c:2529`）只有 10 行，但它解释了本栏目前一篇（[eval 的区别](/posts/ruby-class-eval-instance-eval-module-eval/)）里那个"奇怪"的现象：

```c
const rb_cref_t *cref = rb_vm_cref_in_context(mod, mod);
const rb_scope_visibility_t default_scope_visi = {METHOD_VISI_PUBLIC, FALSE};
const rb_scope_visibility_t *scope_visi = &default_scope_visi;

if (cref) scope_visi = CREF_SCOPE_VISI(cref);
return rb_mod_define_method_with_visibility(argc, argv, mod, scope_visi);
```

`rb_vm_cref_in_context(mod, mod)` 要求**当前 cref 的定义上下文正好是 `mod`**。于是三种写法分叉：

| 写法 | cref 是否等于 `mod` 的 cref | 结果 |
| --- | --- | --- |
| `class C; private; define_method(:h)` | 是 | **private** |
| `C.class_eval { private; define_method(:h) }` | 是（cref 被换成 C） | **private** |
| `C.instance_eval { private; define_method(:h) }` | 否（cref 是单例类） | **public** |
| `Other.call(C)` 里 `C.define_method(:x)` | 否 | **public** |

实测（Ruby 3.3.8）：

```ruby
class E; end
class F; def self.go(m) = m.define_method(:x) { :x }; end
F.go(E);                       E.public_instance_methods(false)   # => [:x]
class G; private; define_method(:h) { :h }; end
                               G.private_instance_methods(false)  # => [:h]
class H; end
H.class_eval { private; define_method(:i) { :i } }
                               H.private_instance_methods(false)  # => [:i]
class I; end
I.instance_eval { private; define_method(:j) { :j } }
                               I.public_instance_methods(false)   # => [:j]
```

最后一行就是"`instance_eval` 里 `self` 与 cref 分叉"的 C 层原因：`private` 改的是**单例类**的 cref，而 `define_method` 要找的是 **`I` 的** cref，找不到就用默认的 PUBLIC。

`define_method` 内部还有两条分支：传 `Method`/`UnboundMethod` 时走 `rb_method_entry_set(mod, id, method->me, visi)`（`proc.c:2465`，直接复用已有表项），传 block 时走 `rb_add_method(mod, id, VM_METHOD_TYPE_BMETHOD, procval, visi)`（`:2479`，新造一个 BMethod 定义）。两条分支都吃同一份 `scope_visi->method_visi`。

### 8.9 一张对照表

| Ruby 写法 | C 入口 | 改了什么 |
| --- | --- | --- |
| `class C < Base` | `rb_define_class` → `rb_class_new` | 设 `super` |
| `include M` | `rb_include_module`（`class.c:1800`） | 插一个 `T_ICLASS(M)` 到 super 链 |
| `prepend M` | `rb_prepend_module`（`:2050`） | `ensure_origin` 搬走原表，再插 `T_ICLASS(M)` |
| `extend M` | `rb_extend_object` | 对单例类做 include |
| `private` / `public` / `protected`（无参） | `set_visibility`（`vm_method.c:2837`） | 改 `cref.scope_visi`（词法默认值） |
| `private :m`（带参） | `set_method_visibility`（`:2808`） | 改已有 `me->flags` 的两位 |
| `define_method(:m)` | `rb_mod_define_method`（`proc.c:2529`） | 取 cref 的 visi → `rb_add_method` |
| `obj.m`（调用） | `rb_method_call_status`（`vm_eval.c:833`） | 只读 `me->flags`，不写 |

<details markdown="1">
<summary>English · The C layer</summary>

A class is `struct RClass` plus `rb_classext_t`: `super` points at the parent (or at a `T_ICLASS`), `m_tbl` is an `ID → rb_method_entry_t *` table, and `origin_` points at itself unless `prepend` moved the original table aside. A method entry holds `flags` (the low two bits are visibility), `defined_class`, and a pointer to a shared method definition, so one body can back several entries with different visibility.

`include` calls `rb_include_class_new` (`class.c:1759`) to make a `T_ICLASS` that shares the module's method table, then splices it after the class. `prepend` (`:2050`) first calls `ensure_origin` (`:2027`), which moves the class's own table into an origin `T_ICLASS` and clears the class, then splices the module in front — which is why the prepended module is found first, not because of priority.

Lookup is a loop in `search_method0` (`vm_method.c:1685`) walking `RCLASS_SUPER` and stopping at the first `T_ICLASS` or class that has the ID; the stop position becomes `defined_class`.

Visibility lives on the *entry*, not the body (`METHOD_ENTRY_VISI`, `method.h:71`), so `private :m` only flips two bits. A bare `private` is different: it writes `cref.scope_visi` (`vm_method.c:2244-2256`), a lexical default that later `def`/`define_method` read.

Call-time checking is `rb_method_call_status` (`vm_eval.c:833`): private on a public call goes to `method_missing`; protected additionally requires `self` to be a kind of the owner's class — literally one `rb_obj_is_kind_of`.

`define_method` (`proc.c:2529`) asks `rb_vm_cref_in_context(mod, mod)` for a cref whose definition context is that module. Found → use its `scope_visi`; not found → default PUBLIC. That single branch explains why `class_eval { private; define_method }` is private while `instance_eval { private; define_method }` is public, and why calling `OtherClass.define_method` from elsewhere always yields a public method. Verified on ruby 3.3.8.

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

### CRuby 源码索引

第八节引用的是 CRuby，版本与 [CRuby 源码笔记](/learning/cruby/) 不同，单列一张表：`ruby/ruby` commit `85ddef263a`（CRuby 4.0.3）。行号以该 commit 为准。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `internal/class.h` | L222 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/internal/class.h#L222) |
| `internal/class.h` | L232 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/internal/class.h#L232) |
| `method.h` | L31-L42 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/method.h#L31-L42) |
| `method.h` | L45-L50 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/method.h#L45-L50) |
| `method.h` | L55-L61 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/method.h#L55-L61) |
| `method.h` | L71 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/method.h#L71) |
| `method.h` | L228 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/method.h#L228) |
| `class.c` | L1759-L1770 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/class.c#L1759-L1770) |
| `class.c` | L1800-L1835 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/class.c#L1800-L1835) |
| `class.c` | L1877-L1920 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/class.c#L1877-L1920) |
| `class.c` | L2027-L2050 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/class.c#L2027-L2050) |
| `class.c` | L2050-L2080 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/class.c#L2050-L2080) |
| `vm_method.c` | L1253-L1260 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/vm_method.c#L1253-L1260) |
| `vm_method.c` | L1685-L1712 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/vm_method.c#L1685-L1712) |
| `vm_method.c` | L2244-L2256 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/vm_method.c#L2244-L2256) |
| `vm_method.c` | L2808-L2835 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/vm_method.c#L2808-L2835) |
| `vm_method.c` | L2837-L2848 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/vm_method.c#L2837-L2848) |
| `vm_method.c` | L2968-L2972 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/vm_method.c#L2968-L2972) |
| `vm_eval.c` | L833-L880 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/vm_eval.c#L833-L880) |
| `proc.c` | L2421-L2430 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/proc.c#L2421-L2430) |
| `proc.c` | L2465-L2481 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/proc.c#L2465-L2481) |
| `proc.c` | L2529-L2541 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/proc.c#L2529-L2541) |

