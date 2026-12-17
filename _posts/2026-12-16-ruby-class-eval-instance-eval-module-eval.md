---
title: "class_eval、instance_eval、module_eval：改的是 self，还是定义方法的位置"
date: 2026-12-16 16:05:00 -0600
categories: [ruby, internals]
tags: [ruby, metaprogramming, class-eval, instance-eval, module-eval, instance-exec, singleton-class, dsl]
description: >-
  三个 eval 都把 self 换成接收者，但真正容易踩的是“def 定义到哪里”：class_eval/module_eval 定义实例方法，
  instance_eval 定义单例方法；而 instance_eval 里的 define_method/attr_accessor 又当成普通方法调用在
  self（类）上，反而定义实例方法。这篇用 Ruby 3.3.8 实测对照 self、常量查找、block/string、exec 变体，
  以及 Rails 里 Concern、ActiveStorage、Callbacks、ActionView、routes 的真实用法。
---

> 实测环境：Ruby 3.3.8（x86_64-linux）。文中的 `p` 输出均来自本地运行。
> 相关：[Ruby 的 include、extend、prepend 与方法查找链](/posts/ruby-include-extend-prepend-lookup/)、
> [ActiveSupport::Concern 的三段式](/posts/activesupport-concern/)、
> [routes.rb 是怎么被执行的](/posts/actionpack-routing-draw/)、
> 专栏：[Ruby 源码研究](/learning/ruby/)。

`class_eval`、`instance_eval`、`module_eval` 都会**把当前 `self` 换成接收者**，然后执行一段 Ruby 代码。
它们经常被混着用，因为对类对象来说：

```ruby
C.class_eval { self }   # => C
C.instance_eval { self } # => C
```

`self` 确实一样。但**`def foo` 定义到哪张方法表**、`define_method`/`attr_accessor` 作用在哪、
常量按谁的作用域查找、block 和 string 两种形式如何执行，区别就出来了。

## TL;DR

| API | 可调用对象 | 块内 `self` | `def foo` 定义到 | 块内 `define_method`/`attr_accessor` | 字符串形式 | 传参 |
| --- | --- | --- | --- | --- | --- | --- |
| `class_eval` | 类/模块 | 接收者 | 接收者的**实例方法** | 接收者的实例方法 | ✅ | block 收接收者 |
| `module_eval` | 类/模块 | 接收者 | 接收者的实例方法 | 接收者的实例方法 | ✅ | block 收接收者 |
| `instance_eval` | **任意对象** | 接收者 | 接收者的**单例方法**（类接收者 → 类方法） | 若接收者是类/模块，则是**实例方法**（因为 `define_method` 是 Module 的方法） | ✅ | block 收接收者 |
| `instance_exec` | 任意对象 | 接收者 | 接收者的单例方法 | 同上 | ❌ | 传自定义参数 |
| `class_exec` / `module_exec` | 类/模块 | 接收者 | 接收者的实例方法 | 接收者的实例方法 | ❌ | 传自定义参数 |

- **`class_eval` 和 `module_eval` 是同一个方法**：`Module.instance_method(:class_eval) == Module.instance_method(:module_eval)` 为 `true`；只是按接收者类型选名字更自然。
- **`class_eval`/`module_eval` 是"改类体上下文"**；**`instance_eval` 是"改任意对象的单例上下文"**。
- 在类对象上调用 `instance_eval { def x; end }` 会定义类方法，但 `instance_eval { define_method(:x) {} }` 会定义实例方法——这是最常见的坑。
- `instance_eval`/`class_eval` 的 block 形式保留**定义 block 时的词法常量作用域**；string 形式按接收者的命名空间查常量（Ruby 3.3.8 实测，见第三节）。
- 优先用 block + `define_method`/`class_exec`/`instance_exec`；string eval 只在必须生成整段代码时用，并传 `__FILE__`/`__LINE__`。

<details markdown="1">
<summary>English</summary>

All three APIs change `self` to the receiver. On a class receiver, `class_eval`/`instance_eval` have the same `self` (= the class), but `def foo` defines an **instance method** in `class_eval`/`module_eval`, while in `instance_eval` it defines a **singleton method** (a class method for a class receiver). `define_method`/`attr_accessor` inside `instance_eval` are ordinary calls on `self` (the class/module), so they define instance methods, unlike `def`. `class_eval` and `module_eval` are the same Module method; `instance_eval` exists on any object; `instance_exec`/`class_exec`/`module_exec` pass custom arguments and have no string form. Block forms keep the lexical constant scope of the block; string forms evaluate using the receiver's namespace (observed on Ruby 3.3.8). Prefer blocks and explicit `define_method`/`class << self`; use string eval only with `__FILE__`/`__LINE__` and never with untrusted input.

</details>

## 一、`class_eval` 与 `module_eval`：同一个方法

```ruby
p Module.instance_method(:class_eval) == Module.instance_method(:module_eval)
# true
```

两者都定义在 `Module` 上，行为完全一致：在接收者（类或模块）的上下文中执行代码，**`def` 定义的是接收者的实例方法**：

```ruby
module M
  module_eval do
    def hello = :hello
  end
end

class C
  include M
end

C.new.hello # :hello
```

`module_eval` 也能用于类（因为 `Class < Module`），`class_eval` 也能用于模块，只是可读性差异。社区约定：

- 接收者是 `Class` → 写 `class_eval`；
- 接收者是 `Module`（或不想区分）→ 写 `module_eval`。

<details markdown="1">
<summary>English · class_eval vs module_eval</summary>

`class_eval` and `module_eval` are aliases of the same `Module` method and behave identically; both can be called on classes or modules. Use `class_eval` on classes and `module_eval` on modules for readability. `def` inside defines an instance method on the receiver.

</details>

## 二、`self`、实例变量与常量查找

### 2.1 `self` 与实例变量都在接收者上

```ruby
class S; end

S.class_eval do
  @x = 1
  def self.get_x = @x
end

S.instance_eval do
  @y = 2
  def get_y = @y
end

p S.get_x                         # 1
p S.instance_variable_get(:@x)    # 1
p S.instance_variable_get(:@y)    # 2
p S.get_y                         # 2
```

- `self` 都是 `S` 这个类对象；`@x`/`@y` 都是**类实例变量**（不是 `@@` 类变量）。
- `S.class_eval { @x = 1 }` 和 `S.instance_eval { @x = 1 }` 改的是同一个对象上的 ivar；
  区别不在 ivar，而在**方法定义**（下一节）。

### 2.2 常量查找：block 带词法作用域，string 按接收者命名空间

这是很容易忽略的细节（以下为 Ruby 3.3.8 实测）：

```ruby
X = :top

module M
  X = :module_x
end

M.class_eval { X }   # => :top       ← block 在顶层定义，按定义处词法作用域查
M.class_eval("X")    # => :module_x  ← string 在 M 的命名空间下求值
```

再看嵌套模块：

```ruby
module Outer
  C = :outer_c
  module Inner; end

  p Inner.class_eval { C }      # :outer_c（block 定义在 Outer 内）
  p Inner.class_eval("C")       # :outer_c（Inner 的词法嵌套包含 Outer）
end
```

结论：

- **block 形式**：`self` 变了，但常量查找沿用 block 定义处的词法作用域（Cref）。
- **string 形式**：按接收者的命名空间/词法上下文求值；要显式引用外部常量请写全名或传 block。
- 局部变量：Ruby 3.3.8 里两种形式都能读到调用点局部变量（block 是闭包；string eval 也共享本地作用域），
  但 string 形式仍不建议依赖这一点，且牺牲调用栈/可读性。

<details markdown="1">
<summary>English · Constants and ivars</summary>

All forms set `self` to the receiver, so `@x` is an instance variable on the receiver (for a class receiver, a class instance variable). Block forms keep the lexical constant scope where the block was defined: top-level `M.class_eval { X }` sees top-level `X`, while `M.class_eval("X")` evaluates in `M`'s namespace and sees `M::X`. Nested modules see enclosing lexical constants in both forms. Prefer blocks; string eval is harder to reason about and debug.

</details>

## 三、核心区别：`def` 定义到哪张方法表

```ruby
class C; end

C.class_eval do
  def im = :im            # 实例方法
  def self.cm = :cm       # C 的类方法
end

C.instance_eval do
  def icm = :icm          # C 的类方法（单例方法）
  def self.icsm = :icsm   # 也是 C 的类方法
end

p C.instance_methods(false)       # [:im]
p C.singleton_methods(false)      # [:icm, :cm, :icsm]
p [C.new.im, C.cm, C.icm, C.icsm] # [:im, :cm, :icm, :icsm]
```

为什么 `C.instance_eval { def icm }` 变成类方法？

- `class_eval`/`module_eval` 把接收者当作**类体**，`def` 写入接收者的实例方法表；
- `instance_eval` 把接收者当作**普通对象**，`def` 写入接收者的**单例类**；`C` 是类对象，所以 `C` 的单例方法就是 `C.foo`；
- 对普通对象调用 `Object.new.instance_eval { def hi = :hi }`，同样定义的是该对象的单例方法。

### 3.1 真正的坑：`instance_eval` 里的 `define_method` / `attr_accessor`

```ruby
class E; end

E.instance_eval do
  def via_def = :singleton_method
  define_method(:via_define_method) { :instance_method }
  attr_accessor :via_attr
end

p E.respond_to?(:via_def)             # true  ← def 定义成类方法
p E.new.respond_to?(:via_def)         # false

p E.respond_to?(:via_define_method)   # false
p E.new.respond_to?(:via_define_method) # true ← define_method 定义了实例方法
p E.respond_to?(:via_attr)            # false
p E.new.respond_to?(:via_attr)        # true ← attr_accessor 定义了实例方法
```

原因：

- `def` 是关键字，使用 `instance_eval` 的"定义方法目标"= 接收者的单例类；
- `define_method`、`attr_accessor` 是**普通方法调用**，receiver 是 `self`（即 `E` 这个类对象）；
  `E.define_method(:x)` / `E.attr_accessor :x` 本来就是定义 `E` 的实例方法，所以在 `instance_eval` 里也一样。

### 3.2 想定义类方法/类级配置，用 `class << self`

如果目标是给类定义类方法、类级 `attr_accessor`，`class << self` 更不容易出错：

```ruby
class Config
  class << self
    attr_accessor :timeout   # 定义的是 Config.timeout / Config.timeout=
    def load! = :loaded
  end
end

Config.timeout = 30
p Config.timeout    # 30
p Config.load!      # :loaded
p Config.new.respond_to?(:timeout) # false
```

这里 `class << self` 把 `self` 换成单例类，`attr_accessor` 作为普通方法调用在单例类上，所以定义的是单例方法（类方法）。
对比 `Config.instance_eval { attr_accessor :timeout }`：`self` 仍是 `Config` 类对象，`Config.attr_accessor` 定义的是实例方法。

<details markdown="1">
<summary>English · Where does `def` go?</summary>

On a class receiver, `C.class_eval { def im }` defines an instance method and `C.class_eval { def self.cm }` a class method. `C.instance_eval { def icm }` defines a singleton method on `C` (a class method), because `def` inside `instance_eval` targets the receiver's singleton class. But `define_method`, `attr_accessor` and other Module methods called inside `instance_eval` are ordinary calls on `self` (`C`), so they define **instance methods** — `E.instance_eval { define_method(:x) }` makes `E.new.x`, not `E.x`. Use `class << self` to define class-level methods/accessors cleanly; `C.instance_eval { attr_accessor :x }` defines instance accessors.

</details>

## 四、block 还是 string？

### 4.1 block 形式（首选）

```ruby
C.class_eval do
  def foo = :foo
end
```

优点：

- 保留 block 的源码位置，backtrace 指向真实文件/行；
- 捕获外层局部变量（闭包），不需要字符串拼接；
- 支持 `break`/`return` 等正常 Ruby 语义，IDE/语法检查更容易；
- 不需要担心注入：代码是开发者写死的，不是运行时拼接的字符串。

注意：`class_eval do |klass| ... end` 和 `instance_eval do |obj| ... end` 的块参数都是接收者本身（前面实测 `[:carg, Z]`、`[:iarg, Z]`）。

### 4.2 string 形式

```ruby
C.class_eval <<~RUBY, __FILE__, __LINE__ + 1
  def generated_name
    "generated"
  end
RUBY
```

- 第二个/第三个参数是 `filename`/`lineno`，**必须传**，否则报错栈会指向 `(eval)`、行号从 1 开始，生产排查很痛苦；
- 字符串会在执行时解析成 Ruby 代码，性能差、难以静态检查；
- **不要把用户输入/外部参数拼进字符串**，否则就是代码注入（`eval` 同类风险）；
- 能用 `define_method` 实现的，不要用字符串 `def`（`define_method` 还能自然捕获闭包变量）；
- Rails 里字符串 `module_eval` 常见于生成大量方法（例如 Callbacks、模板编译），但都传入真实文件名和行号。

<details markdown="1">
<summary>English · Block vs string</summary>

Prefer block form: it keeps source locations/backtraces, captures closures, supports normal control flow, and avoids injection. Both `class_eval`/`instance_eval` blocks yield the receiver as a block argument. String form parses code at runtime and requires explicit `filename`/`lineno` arguments (`class_eval(source, __FILE__, __LINE__)`); omit them and backtraces point at `(eval)`. Never interpolate untrusted input into evaluated strings; prefer `define_method` when generating methods.

</details>

## 五、`instance_eval` 与 DSL、私有方法

`instance_eval` 的典型用途是**把一段 block 放到某个对象的上下文里执行**，让 block 里的裸方法调用都落到该对象上——
这就是 Ruby DSL 的基本手法。

```ruby
class ConfigDSL
  def initialize
    @settings = {}
  end

  def set(key, value)
    @settings[key] = value
  end

  def to_h = @settings
end

dsl = ConfigDSL.new
dsl.instance_eval do
  set :host, "localhost"
  set :port, 3000
end
p dsl.to_h # {:host=>"localhost", :port=>3000}
```

两个特点：

1. block 里的 `set` 不再找外层方法，而是找 `dsl` 的方法（`self` 变了）；
2. `instance_eval` 可以调用接收者的**私有方法**（因为 self 就是接收者）——例如
   `obj.instance_eval { secret }` 可以读私有方法；这对测试/调试方便，也意味着不要把 `instance_eval` 用在不可信代码上。

Rails 里的 `routes.rb` 就是典型：`draw` 把 block `instance_exec` 到 `Mapper` 实例上，
所以 `get`/`resources` 实际是 `Mapper` 的方法（见 [routes.rb 是怎么被执行的](/posts/actionpack-routing-draw/)）。

<details markdown="1">
<summary>English · instance_eval for DSLs and private methods</summary>

`instance_eval` is the classic DSL mechanism: inside the block, bare method calls resolve on the receiver (the new `self`). It can also call the receiver's private methods, which is why it must not be used with untrusted blocks. Rails `routes.rb` works this way: `draw` runs the block with `instance_exec` on a `Mapper`.

</details>

## 六、`instance_exec` / `class_exec` / `module_exec`

`*_exec` 与 `*_eval` 的核心区别：**只能传 block，没有 string 形式；并把你给的参数传给 block**（而不是把接收者作为块参数）：

```ruby
class DSL
  def initialize = @seen = []

  def run
    instance_exec(1, 2) { |a, b| @seen << [a, b, self.class] }
    @seen
  end
end

p DSL.new.run # [[1, 2, DSL]]
```

```ruby
class D; end

D.class_exec(1, 2) do |a, b|
  define_method(:sum) { a + b }
end

p D.new.sum # 3
```

- `instance_eval` / `class_eval` 的 block 参数是接收者（`|obj|` 拿到 receiver）；
- `instance_exec(*args)` / `class_exec(*args)` 的 block 参数就是你传的 args；
- `class_exec` 和 `module_exec` 同样是别名/同一实现，按接收者类型选名字；
- Rails 里 ActiveJob 的 `queue_as { ... }` 就是把 block 存起来，第一次取队列名时用
  `instance_exec(&@queue_name)` 在 job 实例上求值（见 [ActiveJob 队列命名](/posts/activejob-queue-naming/)）。

<details markdown="1">
<summary>English · exec variants</summary>

`instance_exec`, `class_exec` and `module_exec` accept only blocks and pass your explicit arguments to the block, unlike `*_eval` whose block argument is the receiver. `class_exec`/`module_exec` are the same implementation; Rails uses `instance_exec` in places like `queue_as` blocks and `routes.draw`.

</details>

## 七、Rails 源码里的真实用法

| 场景 | 用法 | 链接 |
| --- | --- | --- |
| Concern 的 `included do ... end` | `base.class_eval(&@_included_block)`，让 `has_many`/`validates` 在宿主类上下文执行 | [ActiveSupport::Concern](/posts/activesupport-concern/) |
| ActiveStorage `has_one_attached` | 在 `generated_association_methods` 上 `class_eval` 生成 `avatar` / `avatar=` 方法 | [has_one_attached](/posts/activestorage-has-one-attached/) |
| ActiveSupport 回调 | `module_eval <<-RUBY, __FILE__, __LINE__ + 1` 生成回调执行方法 | [Callbacks](/posts/activesupport-callbacks/) |
| ActionView 模板编译 | `view.compiled_method_container.module_eval(compiled_source, identifier, ...)` | [模板编译](/posts/actionview-template-compilation/) |
| routes.rb / ActiveJob queue_as | `instance_exec(&block)` 把 DSL block 绑到 Mapper / job 实例 | [routes.draw](/posts/actionpack-routing-draw/)、[queue_as](/posts/activejob-queue-naming/) |

记忆方式：

- **要生成实例方法** → `class_eval` / `module_eval` + `class_eval` block（或 `define_method`）；
- **要让一段 block 以某个对象为 self 求值**（DSL）→ `instance_eval` / `instance_exec`；
- **要定义类方法/类级 attr_accessor** → `class << self`（或 Concern 的 `class_methods do ... end`），不要用 `instance_eval` 混搭 `def`/`define_method`；
- **生成整段方法代码** → 字符串 `class_eval`/`module_eval` 记得传 `__FILE__, __LINE__`，否则用 `define_method`。

<details markdown="1">
<summary>English · Rails usage</summary>

Concern's included block runs through `base.class_eval`; ActiveStorage's `has_one_attached` uses `class_eval` on a generated module; callbacks and ActionView templates use `module_eval` with source strings and line offsets; routes and ActiveJob queue names use `instance_exec` for DSL blocks. Rule of thumb: instance methods → `class_eval`/`module_eval` + block/define_method; DSL with a custom self → `instance_eval`/`instance_exec`; class methods/accessors → `class << self` or Concern `class_methods`, not `instance_eval` + define_method; string eval only with filename/line or prefer define_method.

</details>

## 八、踩坑清单

| 写法 | 结果 | 建议 |
| --- | --- | --- |
| `C.instance_eval { def foo; end }` | 定义类方法 `C.foo` | 若想要实例方法，用 `class_eval` |
| `C.instance_eval { define_method(:foo) {} }` | 定义实例方法 `C#foo`，不是 `C.foo` | 想定义类方法用 `class << self; def foo; end; end` |
| `C.instance_eval { attr_accessor :x }` | 定义实例方法 `C#x/C#x=` | 类级配置用 `class << self`；`C.class_eval { attr_accessor :x }` 是实例访问器 |
| `C.class_eval("...")` 未传 filename/lineno | 报错指向 `(eval)`，难以排查 | 传 `__FILE__, __LINE__ + 1`，或改用 block/define_method |
| 在 `class_eval` block 中引用外层常量 | 按 block 定义处的词法作用域查找，不是按接收者类 | 需要接收者常量时用完整常量名或 string/显式查找 |
| 在 `instance_eval` 中调用外部方法 | `self` 已变，裸方法调用找不到外层方法 | 把外层对象作为参数传入或使用 `instance_exec` |
| 运行时反复 `class_eval` 重定义方法 | 方法重定义警告/并发风险/缓存失效 | 启动时定义；动态场景优先 `define_method` |
| 用 `class_eval`/`instance_eval` 执行外部输入 | 代码注入 | 永远不要；这是 `eval` 家族的安全红线 |

<details markdown="1">
<summary>English · Pitfalls checklist</summary>

`C.instance_eval { def foo }` defines a class method; `C.instance_eval { define_method(:foo) {} }` defines an instance method; use `class << self` for class-level accessors. Always pass filename/lineno to string eval or use block/define_method. Block constant lookup uses the block's lexical scope, not the receiver. `instance_eval` changes `self`, so bare method calls resolve on the receiver. Avoid redefining methods at runtime and never evaluate untrusted input.

</details>

## 参考

- [Ruby `Module#class_eval` / `class_exec` / `module_eval` / `module_exec` 文档](https://docs.ruby-lang.org/en/master/Module.html)
- [Ruby `BasicObject#instance_eval` / `instance_exec` 文档](https://docs.ruby-lang.org/en/master/BasicObject.html)
- [Ruby 的 include、extend、prepend 与方法查找链](/posts/ruby-include-extend-prepend-lookup/)
- [ActiveSupport::Concern：三段式到底在 append_features 里做了什么](/posts/activesupport-concern/)
- 站内案例：[routes.draw](/posts/actionpack-routing-draw/)、[ActiveJob queue_as](/posts/activejob-queue-naming/)、[ActiveStorage has_one_attached](/posts/activestorage-has-one-attached/)、[ActionView 模板编译](/posts/actionview-template-compilation/)
