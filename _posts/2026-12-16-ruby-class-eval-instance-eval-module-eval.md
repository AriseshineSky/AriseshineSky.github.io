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

| API | 可调用对象 | 块内 `self` | `def foo` 定义到 | 块内 `define_method`/`attr_*`/`include` | 字符串形式 | 传参 |
| --- | --- | --- | --- | --- | --- | --- |
| `class_eval` | 类/模块 | 接收者 | 接收者的**实例方法** | 接收者的实例方法 | ✅ | block 收接收者 |
| `module_eval` | 类/模块 | 接收者 | 接收者的实例方法 | 接收者的实例方法 | ✅ | block 收接收者 |
| `instance_eval` | **任意对象** | 接收者 | 接收者的**单例方法**（类接收者 → 类方法） | 若接收者是类/模块，则是**实例方法**（它们是 Module 的方法，作用于 `self`） | ✅ | block 收接收者 |
| `instance_exec` | 任意对象 | 接收者 | 接收者的单例方法 | 同上 | ❌ | 传自定义参数 |
| `class_exec` / `module_exec` | 类/模块 | 接收者 | 接收者的实例方法 | 接收者的实例方法 | ❌ | 传自定义参数 |

- **`class_eval` 和 `module_eval` 是同一个方法**：`Module.instance_method(:class_eval) == Module.instance_method(:module_eval)` 为 `true`；只是按接收者类型选名字更自然。
- **`class_eval`/`module_eval` 是"改类体上下文"**；**`instance_eval` 是"改任意对象的单例上下文"**。
- **一条规则**：`def` 看 **definee**（`class_eval` 时是类本身，`instance_eval` 时是单例类），而 `define_method`/`attr_*`/`include`/`alias_method` 是普通方法调用，看 **`self`**。所以在类对象上 `instance_eval { def x }` 是类方法，`instance_eval { define_method(:x) }` 是实例方法。
- **只有 `instance_eval`/`instance_exec` 会让 `self` 与 definee 分叉**（`class_eval` 和 `singleton_class.class_eval` 里两者指向同一个对象）——坑只出在这一族 API 上。机制上它们与 `class_eval` 只差一个 `singleton` 布尔（见 3.1）。
- 连带的三个坑：`private` 也跟 definee 走（`instance_eval { private; def x }` 是**私有类方法**）；`alias_method` 跟 `self` 走（无法给刚定的类方法起别名）；私有单例方法不出现在 `singleton_methods` 里。
- **`define_method` 与 `def` 的差别不是语法糖**：能捕获局部变量、方法名可运行时计算；但不能 `yield`（解析期 `SyntaxError: Invalid yield`）、不能隐式 `super`、且 block 的宽松 arity 会被丢弃（"no tricks"，`proc.c:209-233`）。详见第四节。
- `instance_eval`/`class_eval` 的 block 形式保留**定义 block 时的词法常量作用域**；string 形式按接收者的命名空间查常量（Ruby 3.3.8 实测，见第三节）。
- **`@x` 永远读写当前 `self` 的实例变量**：`S.class_eval { @x = 1 }` 把 `@x` 存在类对象 `S` 上；`def self.get_x = @x` 虽然定义在 `#<Class:S>`，调用 `S.get_x` 时新栈帧的 `self` 是接收者 `S`，所以读到 `S` 的 `@x`。子类 `T < S` 调用 `T.get_x` 时 `self` 是 `T`，读的是 `T` 自己的 `@x`（见 2.2）。
- 优先用 block + `define_method`/`class_exec`/`instance_exec`；string eval 只在必须生成整段代码时用，并传 `__FILE__`/`__LINE__`。

<details markdown="1">
<summary>English</summary>

All three APIs change `self` to the receiver. On a class receiver, `class_eval`/`instance_eval` have the same `self` (= the class), but `def foo` defines an **instance method** in `class_eval`/`module_eval`, while in `instance_eval` it defines a **singleton method** (a class method for a class receiver). `define_method`/`attr_accessor` inside `instance_eval` are ordinary calls on `self` (the class/module), so they define instance methods, unlike `def`. `class_eval` and `module_eval` are the same Module method; `instance_eval` exists on any object; `instance_exec`/`class_exec`/`module_exec` pass custom arguments and have no string form. Block forms keep the lexical constant scope of the block; string forms evaluate using the receiver's namespace (observed on Ruby 3.3.8). Prefer blocks and explicit `define_method`/`class << self`; use string eval only with `__FILE__`/`__LINE__` and never with untrusted input. Class-level instance variables follow the same rule: `S.class_eval { @x = 1 }` stores `@x` on the class object `S`, and although `def self.get_x` is defined on `#<Class:S>`, calling `S.get_x` makes the frame's `self` the receiver `S`, so the body's `@x` reads `S`'s instance variable; `T.get_x` for `T < S` has `self = T` and reads `T`'s own `@x`.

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

### 2.2 为什么类方法能读 `@x`：ivar 永远查当前 `self`

上面的 `S.get_x` 能读到 `S.class_eval { @x = 1 }` 设的值，并没有“类方法能访问类字段”这种特殊规则。
**`@x` 就是普通实例变量：字节码只把它编译成“对当前 `self` 读写 ivar”；谁在那一刻是 `self`，就读写谁的 ivar。**
`class_eval` 的 block 里 `self` 是类对象 `S`，所以 `@x` 落在 `S` 这个对象上；
`S.get_x` 的方法条目虽然放在 `#<Class:S>` 的 `m_tbl`，但调用时新栈帧的 `self` 仍然是接收者 `S`。

| 代码 | 当时 `self` 是谁 | 结果 |
| --- | --- | --- |
| `S.class_eval { @x = 1 }` | `S`（类对象，`T_CLASS`） | `@x` 存进 `S` 的类扩展字段 `fields_obj` |
| `def self.get_x = @x` | 定义时 `self` 是 `S`；`self.` 编译成 `definesmethod` | 方法条目进 `#<Class:S>` 的 `m_tbl` |
| `S.get_x` 里的 `@x` | 调用栈帧的 `self` 是接收者 `S` | 读 `S` 的 `@x` → `1` |

#### ① `@x = 1`：写进 `S` 的类字段，不是 `S.new` 的 ivar

`S.class_eval do ... end` 的 block 形式走 `yield_under`（`vm_eval.c:2195`），它把捕获块重新绑定到接收者（`vm_eval.c:2230`）：

```c
/* vm_eval.c:2230 */
new_captured.self = self;   /* self 是 class_eval 的接收者 S */

/* vm_eval.c:2237 */
cref = vm_cref_push(ec, self, ep, TRUE, singleton);
```

块里的 `@x = 1` 编译成 `setinstancevariable`（`insns.def:222-230`），指令实现直接取当前帧的 `GET_SELF()`：

```c
/* insns.def:222-230 */
setinstancevariable
(ID id, IVC ic)
(VALUE val)
()
{
    vm_setinstancevariable(GET_ISEQ(), GET_SELF(), id, val, ic);
}
```

`vm_setinstancevariable` 对 `T_CLASS`/`T_MODULE` 走 fast path `vm_setivar_class`；
miss 后落到 `vm_setivar_slowpath_ivar` / `rb_ivar_set`（`vm_insnhelper.c:1691-1718`、`vm_insnhelper.c:1467-1505`）。
普通对象与类对象的差别在 `ivar_set` 的分派（`variable.c:1997-2014`）：

```c
/* variable.c:1997-2014 */
switch (BUILTIN_TYPE(obj)) {
  case T_OBJECT:
    return obj_ivar_set(obj, id, val);
  case T_CLASS:
  case T_MODULE:
    {
        IVAR_ACCESSOR_SHOULD_BE_MAIN_RACTOR(id);
        bool dontcare;
        return class_ivar_set(obj, id, val, &dontcare);
    }
  default:
    return generic_ivar_set(obj, id, val);
}
```

`class_ivar_set` 从 `RCLASS_WRITABLE_FIELDS_OBJ(obj)` 取 `fields_obj`（`variable.c:4599-4617`），
这个 `fields_obj` 挂在类对象自己的 `rb_classext_t` 上（`internal/class.h:558-563`）。
所以 `S.instance_variables == [:@x]`；而 `S.new` 是另一个 `T_OBJECT`，走 `obj_ivar_set` 写它自己的 ivar 表，
`S.new.instance_variables == []`。

#### ② `def self.get_x`：方法条目进 `#<Class:S>`，不是 `S` 的实例方法表

`def self.get_x = @x` 的 AST 是 `NODE_DEFS`；compiler 先编译 receiver（`self` → 当前的 `S`），再发 `definesmethod`（`compile.c:11376-11390`）：

```c
/* compile.c:11376-11390 */
case NODE_DEFS:{
  ID mid = RNODE_DEFS(node)->nd_mid;
  const rb_iseq_t * singleton_method_iseq = NEW_ISEQ(RNODE_DEFS(node)->nd_defn,
                                                     rb_id2str(mid),
                                                     ISEQ_TYPE_METHOD, line);
  CHECK(COMPILE(ret, "defs: recv", RNODE_DEFS(node)->nd_recv));
  ADD_INSN2(ret, node, definesmethod, ID2SYM(mid), singleton_method_iseq);
  ...
}
```

`definesmethod` 弹出栈上的 `obj`（此刻是 `S`），调用 `vm_define_method(..., TRUE)`（`insns.def:833-839`）：

```c
/* vm_insnhelper.c:6018-6037 */
if (is_singleton) {
    klass = rb_singleton_class(obj); /* class and frozen checked in this API */
    visi = METHOD_VISI_PUBLIC;
}
else {
    klass = CREF_CLASS_FOR_DEFINITION(cref);
    visi = vm_scope_visibility_get(ec);
}
...
rb_add_method_iseq(klass, id, (const rb_iseq_t *)iseqval, cref, visi);
```

`rb_singleton_class` 通过 `singleton_class_of(obj, true)` 取得或创建 `S` 的单例类（`class.c:2916-2920`）；
`rb_add_method_iseq` → `rb_method_entry_make` 把方法条目插入该类的 `m_tbl`（`vm_method.c:1588-1611`、`vm_method.c:1439`）。
`S` 这个对象的方法查找链从 `#<Class:S>` 开始，所以 `S.get_x` 找得到；
`S.new` 的查找链从 `S` 的实例方法表开始，没有 `get_x`。

#### ③ 调用 `S.get_x`：栈帧的 `self` 是接收者 `S`

方法定义在哪张表，不影响方法体里的 `self` 是谁。Ruby 推入方法调用帧时，把 `calling->recv` 作为新帧的 `self`：

```c
/* vm_insnhelper.c:3483-3496 */
vm_push_frame(ec, iseq, VM_FRAME_MAGIC_METHOD | VM_ENV_FLAG_LOCAL, calling->recv,
              calling->block_handler, (VALUE)me,
              ISEQ_BODY(iseq)->iseq_encoded + opt_pc, sp,
              local_size - param_size,
              ISEQ_BODY(iseq)->stack_max);
```

调用 `S.get_x` 时 `calling->recv == S`，所以方法体执行时 `GET_SELF()` 仍是 `S`（不是 `#<Class:S>`）。
方法体里的 `@x` 编译成 `getinstancevariable`，同样使用 `GET_SELF()`：

```c
/* insns.def:209-218 */
getinstancevariable
(ID id, IVC ic)
()
(VALUE val)
{
    val = vm_getinstancevariable(GET_ISEQ(), GET_SELF(), id, ic);
}
```

读路径 `vm_getivar` 对 `T_CLASS`/`T_MODULE` 也是取 `RCLASS_WRITABLE_FIELDS_OBJ(obj)`（`vm_insnhelper.c:1255-1295`）；
没有 `fields_obj` 时走 `rb_ivar_lookup`，同样从类的 `fields_obj` 找（`variable.c:1433-1454`）。
于是 `S.get_x` 读的正是 ① 写进 `S` 的 `fields_obj` 的 `@x`，返回 `1`。

反过来，若写成 `S.class_eval { def get_x = @x }`（没有 `self.`），`get_x` 是实例方法；
`S.new.get_x` 时 `self` 是那个实例，读的是实例自己的 `@x`（通常是 `nil`），和 `S` 的类实例变量无关。

#### ④ 换成子类调用：方法继承，ivar 不继承

```ruby
class T < S; end
T.get_x                         # => nil
T.instance_variable_set(:@x, 2)
T.get_x                         # => 2   self 是 T，读 T 的 @x
S.get_x                         # => 1   self 是 S，读 S 的 @x
```

`T.get_x` 能调到这个方法，是因为 `#<Class:T>` 的父类链里有 `#<Class:S>`（单例类的继承）；
但方法体里的 `self` 是接收者 `T`，`@x` 在 `T` 的 `fields_obj` 里查，所以不会因为 `S` 有 `@x` 就读到 `1`。
类实例变量（`@x`）不随类继承，这一点和 `@@x` 的类变量表查找不同。

### 2.3 常量查找：block 带词法作用域，string 按接收者命名空间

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

`@x` always reads/writes the current `self`: inside the block `self` is the class object `S`, so `@x = 1` is stored on `S` (`T_CLASS` path via `RCLASS_WRITABLE_FIELDS_OBJ`, `vm_insnhelper.c:1286`). `def self.get_x` is a singleton method on `#<Class:S>` (`vm_define_method`, `vm_insnhelper.c:6018-6037`), but calling `S.get_x` pushes a method frame whose `self` is the receiver `S` (`vm_insnhelper.c:3491`), and `getinstancevariable` uses `GET_SELF()` (`insns.def:209-218`). Thus `S.get_x` returns `S`'s `@x`; for `class T < S; end`, `T.get_x` has `self = T` and reads `T`'s own `@x` (nil unless set), because class-level instance variables are not inherited.

</details>

## 三、一条规则：`def` 看 definee，方法调用看 `self`

这一节只需要记住一件事：**`self` 和"方法定义到哪张表"不是同一个东西**。三个概念经常被混成一团：

| 概念 | 由谁决定 | `class_eval` 时 | `instance_eval` 时 | 影响什么 |
| --- | --- | --- | --- | --- |
| `self` | 接收者 | 类 `C` | 类 `C`（相同！） | 裸方法调用、`@ivar`、常量查找起点 |
| **definee / cref** | `class_eval` 传"类本身"，`instance_eval` 传"`C` 的单例类" | `C` | `singleton_class(C)` | **`def`**、无参的 `private`/`public`/`protected` |
| `Module.nesting` | block **定义处**的词法作用域 | 不变 | 不变（`instance_eval` 里仍是定义处的 `[]`） | 常量查找（block 形式） |

在类对象上调用这两个 API，`self` **完全一样**（都是 `C`），差的是 definee。所以"为什么 `def` 跑到类方法去了"的答案不在 `self` 上，而在 cref 上。

### 3.1 机制：同一个函数，一个布尔参数

CRuby 里 `class_eval` 和 `instance_eval` 走的是同一条路，只差一个 `singleton` 标志（`vm_eval.c:2339-2341`、`vm_eval.c:2408-2410`）：

```c
/* Module#class_eval / #module_eval */
return specific_eval(argc, argv, mod,  FALSE, ...);   /* vm_eval.c:2408-2410 */

/* BasicObject#instance_eval */
return specific_eval(argc, argv, self, TRUE,  ...);   /* vm_eval.c:2339-2341 */
```

`specific_eval` 把 block 交给 `yield_under(self, singleton, ...)`（`vm_eval.c:2276-2280`），后者用这个布尔去 push 新的 cref（`vm_eval.c:2237`）：

```c
cref = vm_cref_push(ec, self, ep, TRUE, singleton);
```

`singleton = TRUE` 时 cref 落在 `C` 的单例类上，`def` 就写进单例方法表；`FALSE` 时落在 `C` 上，写进实例方法表。**这一个布尔就是"坑"的全部来源。**

顺带说明另外两件事的来源：`class_eval` 与 `module_eval` 在 C 里注册的是同一个函数（`vm_eval.c:2902-2903`），所以它们永远等价；`instance_eval` 注册在 `BasicObject` 上（`vm_eval.c:2885`），因此任何对象都有。

### 3.2 判定表（Ruby 3.3.8 实测）

下面的"落到"列由 `instance_methods(false)` / `singleton_methods(false)` 实际打印得出，不是推演：

| 写法 | 落到 | 说明 |
| --- | --- | --- |
| `C.class_eval { def a; end }` | `C#a` | 实例方法 |
| `C.instance_eval { def a; end }` | `C.a` | **单例方法**（类方法），cref = 单例类 |
| `C.instance_exec { def a; end }` | `C.a` | 与上一行同一路径 |
| `C.class_eval { define_method(:a) {} }` | `C#a` | 方法调用，作用于 `self` = C |
| `C.instance_eval { define_method(:a) {} }` | `C#a` | **最常见的坑**：仍作用于 `self` = C |
| `C.singleton_class.class_eval { def a; end }` | `C.a` | 此时 self 与 cref 都是单例类 |
| `C.singleton_class.class_eval { define_method(:a) {} }` | `C.a` | 两者一致，所以不坑 |
| `C.class_eval { def self.a; end }` | `C.a` | `def self.` 显式指定 |
| `C.instance_eval { def self.a; end }` | `C.a` | `self` 就是 C |
| `C.class_eval { define_singleton_method(:a) {} }` | `C.a` | 显式接收者，跨上下文稳定 |
| `C.class_eval { attr_accessor :x }` | `C#x` / `C#x=` | 实例访问器 |
| `C.instance_eval { attr_accessor :x }` | `C#x` / `C#x=` | **坑**：不是类级访问器 |
| `C.instance_eval { include M }` | `M` 进 `C` 的实例方法链 | `C.new.m` 可用；不是"扩展 C 自己" |
| `C.instance_eval { def a; end; alias_method :b, :a }` | `NameError` | `alias_method` 在 `C` 上找**实例方法** `a`，找不到 |

一句话总结这张表：**`def` 跟 cref 走，其余全部跟 `self` 走。**

### 3.3 三个连带陷阱

**① `private` 也跟 cref 走，所以能"私有化"类方法——但它在 `instance_eval` 里管不到 `define_method`。**

```ruby
class A; end
A.instance_eval { private; def h = :h }
A.respond_to?(:h)                            # false
A.singleton_class.private_method_defined?(:h) # true
A.send(:h)                                   # :h

class B; end
B.instance_eval { private; define_method(:h) { :h } }
B.private_instance_methods(false)            # []（define_method 走后仍是 public）
B.public_instance_methods(false)             # [:h]
```

准确的规则分两步，缺一步就会推错：

1. 无参 `private` 修改的是**当前 cref 的默认可见性**；
2. `def` 用 cref 的默认可见性，`define_method` 用 **`self` 那个类的**默认可见性。

在 `instance_eval` 里两步指向不同的对象，所以出现上面那一幕（单例类被设成 private，`C` 没有）。而在 `class_eval` 里两者都是 `C`，于是 `private; define_method(:x)` **确实**得到私有实例方法：

```ruby
class D; end
D.class_eval { private; define_method(:h) { :h } }
D.private_instance_methods(false)  # => [:h]
D.public_instance_methods(false)   # => []
```


**② `alias_method` 跟 `self` 走，不能给刚 `def` 出来的类方法起别名。** 要别名类方法，得把上下文换到单例类：

```ruby
C.instance_eval { def a; end; alias_method :b, :a }  # NameError: undefined method `a'
C.singleton_class.class_eval { alias_method :b, :a } # 正确
```

**③ 被 `private` 定义成私有的单例方法，`singleton_methods` 里看不见。** `A.singleton_methods(false)` 返回 `[]`，但方法确实存在。判断"到底定义没定义"要用 `respond_to?`（私有方法返回 false）配合 `singleton_class.private_method_defined?`，或直接 `send` 试一下。这条会让"我明明定义了"的排查走偏一整轮。

### 3.4 三条正确写法

| 目标 | 写法 | 不要用 |
| --- | --- | --- |
| 定义**实例**方法 | `class_eval` + `def` 或 `define_method` | `instance_eval` + `def` |
| 定义**类**方法 / 类级 `attr_accessor` | `class << self` 内部；或 `def self.x`；或 `define_singleton_method(:x)` | `instance_eval` + `attr_accessor` |
| 让一段 block 以某个对象为 `self` 求值（DSL） | `instance_eval` / `instance_exec`，块里**只调方法、不写 `def`** | 在 DSL 块里 `def` |

`class << self` 之所以"不坑"，是因为它把 `self` 和 cref **同时**换成单例类，3.2 表里的两个概念重新对齐了：

```ruby
class Config
  class << self
    attr_accessor :timeout   # 定义的是 Config.timeout / Config.timeout=
    def load! = :loaded
  end
end

Config.timeout = 30
Config.timeout                     # 30
Config.new.respond_to?(:timeout)   # false
```

对比 `Config.instance_eval { attr_accessor :timeout }`：`self` 仍是 `Config` 类对象，得到的是**实例访问器** `Config#timeout`。

### 3.5 一段自检代码

不确定某个上下文里发生了什么时，把两张方法表打印出来就够了（Ruby 3.3.8 实跑输出在注释里）：

```ruby
k = Class.new
k.instance_eval { def a; end; define_method(:b) {} }

p k.instance_methods(false)                 # => [:b]
p k.singleton_methods(false)                # => [:a]
p k.new.respond_to?(:a), k.respond_to?(:b)  # => false, false（互相都调不到）
p k.respond_to?(:a)                         # => true
```

`instance_methods` 里出现 `:b`、`singleton_methods` 里出现 `:a`——**同一段 `instance_eval` 里，两种定义进了两张表**。如果这个输出和你的预期不符，说明本节那条规则没套对，而不是 Ruby 有问题。

## 四、`define_method` 详解

`define_method` 是"用数据定义方法"的唯一入口：方法名可以是运行时算出来的字符串，方法体可以是闭包。它和 `def` 的差别**不是语法糖**——下面每一条都实测于 Ruby 3.3.8，坑集中在前四条。它在 C 层怎么取可见性、和 `cref` 的关系，见 [继承、include 与可见性的 C 层实现](/posts/ruby-include-extend-prepend-lookup/)（该文第八节）。

### 4.1 签名、实参类型与返回值

```ruby
class C; end
C.define_method(:a) { 1 }          # 直接调用即可：define_method 是 Module 的 public 方法
C.define_method(:b, proc { 2 })    # 接受 Proc
C.define_method(:c, lambda { 3 })  # 接受 lambda
C.define_method(:d, C.instance_method(:a))  # 接受 UnboundMethod（owner 需兼容）
```

| 第二个实参 | 结果 |
| --- | --- |
| 不传（只给 block） | ✅ 正常 |
| `proc { ... }` | ✅ 正常，但**宽松 arity 会被丢掉**（见 4.3） |
| `lambda { ... }` | ✅ 正常 |
| `SomeClass.instance_method(:m)` | ✅ 正常（`UnboundMethod`，owner 是目标类的祖先时可用） |
| `obj.method(:m)` | ❌ `TypeError: bind argument must be a subclass of ...`——已绑定的 `Method` 不能跨无关类使用 |
| `:to_s`（Symbol） | ❌ `TypeError` |

返回值是**方法名符号**（`# => :a`）。另外 `define_method` 在 3.3.8 上是 `Module` 的 **public** 方法（`Module.public_method_defined?(:define_method) # => true`），所以 `C.define_method(:x) { }` 不需要 `send`；反倒是 `private`、`public`、`protected`、`module_function` 这些是私有的（`include`/`prepend`/`attr_*` 和它一样是 public），别把两者记混。

### 4.2 闭包：它能捕获局部变量（`def` 不能）

这是它存在的理由，也是它唯一的"超能力"：

```ruby
counter = 0
klass = Class.new
klass.define_method(:bump) { counter += 1 }
klass.new.bump   # => 1
klass.new.bump   # => 2
counter          # => 2（方法体捕获的是同一个局部变量）
```

但捕获的是**变量**，不是"当时的值"。所以循环里生成方法有一个经典陷阱：

```ruby
klass = Class.new
for i in 1..3
  klass.define_method("f#{i}") { i }
end
[klass.new.f1, klass.new.f2, klass.new.f3]   # => [3, 3, 3]

klass2 = Class.new
(1..3).each { |i| klass2.define_method("g#{i}") { i } }
[klass2.new.g1, klass2.new.g2, klass2.new.g3] # => [1, 2, 3]
```

`for` 不创建新作用域，三个 block 共享同一个 `i`；`each` 的 block 参数每次迭代都是新绑定。修法：用 `each`，或在循环体里先 `value = i` 再捕获 `value`。

### 4.3 参数：block 参数成为方法参数，且**没有 tricks**

先把两个词说清楚，后面的表才看得懂。

**arity（元数）**是一个可调用对象"声明要几个参数"，`Proc#arity` / `Method#arity` 返回它：
固定 n 个必选参数时返回 `n`；有可选参数或 `*rest` 时返回 `-(必选数 + 1)`，负号表示"至少这么多、上不封顶或可省略"。

```ruby
lambda { |a, b| }.arity        # => 2
lambda { |a, b = 1| }.arity    # => -2   至少 1 个
proc   { |*a| }.arity          # => -1   0 个以上
proc   { |a, b = 1| }.arity    # => 1    注意：非 lambda 的 proc 不按 -(n+1) 报
```

**严格性**说的是：实参个数和 arity 对不上时，**报错还是将就**。Ruby 里有两套规则：

| 调用时的情况 | 宽松（普通 `proc`、block） | 严格（`lambda`、`def` 方法） |
| --- | --- | --- |
| 少传：`f.call(1)`（声明了 a、b 两个参数） | 补 `nil`：`[1, nil]` | `ArgumentError (given 1, expected 2)` |
| 多传：`f.call(1, 2, 3)` | 多余的丢掉：`[1, 2]` | `ArgumentError (given 3, expected 2)` |
| 只传一个数组：`f.call([1, 2])` | **自动拆开**：`a = 1, b = 2` | `ArgumentError (given 1, expected 2)` |

block 之所以默认宽松，是为了 `each`/`map` 好用：`[[1, 2], [3, 4]].each { |a, b| }` 能直接拆数组，少给一个参数也不报错。
方法则必须严格，否则调用方传错参数会被悄悄吞掉。

`define_method` 的"**没有 tricks**"就是指：不管你交给它的是宽松的 proc 还是 block，**生成的方法一律走严格规则**，和 `def` 一样。实测（Ruby 3.3.8）：

```ruby
pr = proc { |a, b| [a, b] }
k  = Class.new
k.define_method(:m, pr)
o  = k.new

pr.call(1)                          # => [1, nil]          proc 本身仍然宽松
o.m(1)                              # ArgumentError (given 1, expected 2)
o.m(1, 2, 3)                        # ArgumentError (given 3, expected 2)
o.m([1, 2])                         # ArgumentError (given 1, expected 2) 不再自动拆数组
pr.lambda?                          # => false
o.method(:m).to_proc.lambda?        # => true             变成方法后就是 lambda 语义
```

注意被改变的是**新方法**，传进去的 `pr` 对象本身不受影响，`pr.call(1)` 照样返回 `[1, nil]`。

最容易踩到的地方是把这种方法再当 block 用，丢掉了"自动拆数组"：

```ruby
add = proc { |a, b| a + b }
k.define_method(:add, add)

[[1, 2], [3, 4]].map(&add)                 # => [3, 7]
[[1, 2], [3, 4]].map(&o.method(:add))      # ArgumentError (given 1, expected 2)

k.define_method(:add2) { |(a, b)| a + b }  # 想要拆数组，就在参数里显式写解构
[[1, 2], [3, 4]].map(&o.method(:add2))     # => [3, 7]
```

（`Hash#map` 是例外：当 block 的 arity 大于 1 时，它会把键值拆成两个实参传，所以 `{x: 1}.map(&o.method(:m))` 返回 `[[:x, 1]]`；但 `Hash#each` 仍把 `[k, v]` 当单个数组 yield，`{x: 1}.each(&o.method(:m))` 会报 `ArgumentError`。上面 `add` 里做的是 `a + b`，对符号键本来就会在方法体内抛 `NoMethodError`，不能用来测这条规则。）

Ruby 官方文档里的原话是"`define_method` is treated the same as method definition. The defined method has no tricks."（`proc.c:209-233`）——意思是**传进去的 block 是宽松的 proc 也没用**，生成的方法一律严格。下表是各种参数写法的实测结果：

| 写法 | 结果（实测） |
| --- | --- |
| <code>define_method(:m) { &#124;a, b&#124; }</code> | `arity == 2`，只传 1 个 → `ArgumentError` |
| <code>define_method(:m) { &#124;a = 5&#124; }</code> | 可选参数：`m` → 5，`m(2)` → 2 |
| <code>define_method(:m) { &#124;a, k: 7&#124; }</code> | 关键字参数可用；`parameters` 为 `[[:req, :a], [:key, :k]]` |
| <code>define_method(:m, proc { &#124;a, b&#124; })</code> | **仍然严格**：`ArgumentError`（这才是 "no tricks" 的含义） |
| `instance_method(:m).arity` | 与 `def` 一致（`|a, b = 2, k: 3|` → `-2`） |

所以"block 是宽松的、所以 define_method 也宽松"是**错的**；反过来，"block 里的默认值/关键字参数会被保留"是**对的**。

### 4.4 四个只能靠实测知道的坑

**① `yield` 不能用——而且是解析期就炸。**

```ruby
class C
  define_method(:x) { yield }   # SyntaxError: Invalid yield
end
```

在新方法里要接 block，必须写成 `|&blk|` 然后 `blk.call`。这条错在没有运行时提示，只有语法错误，很容易让人以为"定义写错了"。

**② 隐式 `super` 不支持，必须显式传参。**

```ruby
RuntimeError: implicit argument passing of super from method defined by
define_method() is not supported. Specify all arguments explicitly.
```

（`vm_insnhelper.c:5139-5143`）所以 `super` 要写成 `super()` 或 `super(name)`；想"原样转发"只能手写参数列表。

**③ `return` 是从**方法**返回，不是抛 `LocalJumpError`。**

```ruby
C.define_method(:r) { return 1 }
C.new.r    # => 1
```

这和"普通 proc 里 `return` 会 `LocalJumpError`"的记忆冲突，但在 `define_method` 里 `return` 的语义就是方法返回。

**④ 可见性：默认 public，`private def` 那套写法在这里不成立。**

```ruby
C.define_method(:x) { 1 }
C.private_instance_methods(false)   # => []
C.send(:private, :x)                # 定义之后再改
C.private_instance_methods(false)   # => [:x]
C.new.respond_to?(:x)               # => false
C.new.respond_to?(:x, true)         # => true
```

注意 `class_eval { private; define_method(:x) {} }` 也是私有的（此时 `private` 与 `define_method` 都指向 `C`，见 3.3①）；只有在 `instance_eval` 里两者才会分叉。

### 4.5 与 `def` 的对照

| 维度 | `def` | `define_method` |
| --- | --- | --- |
| 捕获局部变量 | ❌ | ✅ |
| 方法名来源 | 源码里写死 | 运行时计算（字符串/符号） |
| `yield` | ✅ | ❌ `SyntaxError: Invalid yield` |
| 隐式 `super` | ✅ | ❌ `RuntimeError`，必须显式传参 |
| arity 严格性（参数个数不对时报错还是将就，见 4.3） | 严格：少传、多传都 `ArgumentError` | 同样严格：即使传入的是宽松的 `proc`，生成的方法也是 lambda 语义，不补 `nil`、不丢多余参数、不自动拆数组 |
| `return` | 从方法返回 | 从方法返回 |
| `__method__` | 方法名 | 方法名（实测 `:who`） |
| 重定义警告（`$VERBOSE=true`） | 有 | 有（两种方式都会警告） |
| 可见性 | `private def` 可用 | 定义后 `private :name` |
| 定义到哪张表 | 看 **definee**（见第三节） | 看 **`self`**（见第三节） |
| 调用开销 | 基准 | 本机 5M 次：0.133s vs 0.141s（+6%，无 YJIT） |

最后两行是本文上半部分的落点：**同一个上下文里，`def` 和 `define_method` 会进不同的表**，原因就是前者看 cref、后者看 self。

### 4.6 什么时候用哪个

- **用 `define_method`**：方法名是算出来的（`"find_by_#{attr}"`）、批量生成一族方法、把已有方法"搬"到另一个类（`instance_method`）、在 `included`/`class_methods` 里按配置生成。
- **用 `def`**：需要 `yield`、需要隐式 `super`、或方法体长到需要堆栈里能看出源码行号（`define_method` 的 block 位置也能定位，但可读性差）。
- **两者都不合适**：需要生成整段带 `if`/`rescue` 的代码时，用字符串 `class_eval` 并传 `__FILE__, __LINE__`（见第五节）。

### 4.7 自检片段

```ruby
k = Class.new
k.define_method(:m) { |a, b = 2, kw: 3| [a, b, kw] }
k.define_method(:takes_block) { |&blk| blk.call }

p k.instance_method(:m).arity        # => -2
p k.instance_method(:m).parameters   # => [[:req, :a], [:opt, :b], [:key, :kw]]
p k.new.m(1)                         # => [1, 2, 3]
p k.new.takes_block { :ok }          # => :ok
```

<details markdown="1">
<summary>English · `define_method` in detail</summary>

`define_method` takes a name plus a block, a `Proc`, a `lambda`, or an `UnboundMethod` (an already-bound `Method` raises `TypeError` unless the target class is compatible; a Symbol also raises). It returns the name symbol and, on 3.3.8, is a **public** method of `Module`, unlike the private `private`/`include`.

Its reason to exist is closure capture: the body sees local variables, which `def` cannot do. Capture is by variable, not by value — hence the `for` loop trap (`[3,3,3]`) versus `each` (`[1,2,3]`).

Parameter semantics come from Ruby's rule that "define_method is treated the same as method definition; the defined method has no tricks" (`proc.c:209-233`): a lenient `proc` still produces a strict method, though default values and keyword parameters survive. "Arity" is how many arguments a callable declares (`-(required + 1)` when optional or rest parameters exist); "strictness" is what happens on a mismatch: a plain proc pads with `nil`, drops extras and auto-splats a single array, while a lambda or method raises `ArgumentError`. A method made by `define_method` follows the strict rule (its `to_proc.lambda?` is `true`), so `[[1, 2]].map(&obj.method(:add))` fails where `map(&add_proc)` works; write `|(a, b)|` to destructure explicitly.

Four traps: `yield` is a parse-time `SyntaxError: Invalid yield`, so take `|&blk|`; implicit `super` raises `RuntimeError` (`vm_insnhelper.c:5139-5143`), so pass arguments explicitly; `return` inside the body returns from the method rather than raising `LocalJumpError`; and visibility defaults to public, so use `private :name` afterwards (inside `class_eval`, a preceding `private` does apply, because cref and self coincide there).

Against `def`: closure yes/no, dynamic names, no `yield`, no implicit `super`, identical strictness and `__method__`, warnings on both under `$VERBOSE`, and — back to section 3 — `def` respects the definee while `define_method` respects `self`.

</details>

## 五、block 还是 string？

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

## 六、`instance_eval` 与 DSL、私有方法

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

## 七、`instance_exec` / `class_exec` / `module_exec`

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

## 八、Rails 源码里的真实用法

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

## 九、踩坑清单

| 写法 | 结果 | 建议 |
| --- | --- | --- |
| `C.instance_eval { def foo; end }` | 定义类方法 `C.foo` | 若想要实例方法，用 `class_eval` |
| `C.instance_eval { define_method(:foo) {} }` | 定义实例方法 `C#foo`，不是 `C.foo` | 想定义类方法用 `class << self; def foo; end; end` |
| `C.instance_eval { attr_accessor :x }` | 定义实例方法 `C#x/C#x=` | 类级配置用 `class << self`；`C.class_eval { attr_accessor :x }` 是实例访问器 |
| `C.class_eval("...")` 未传 filename/lineno | 报错指向 `(eval)`，难以排查 | 传 `__FILE__, __LINE__ + 1`，或改用 block/define_method |
| 在 `class_eval` block 中引用外层常量 | 按 block 定义处的词法作用域查找，不是按接收者类 | 需要接收者常量时用完整常量名或 string/显式查找 |
| 在 `instance_eval` 中调用外部方法 | `self` 已变，裸方法调用找不到外层方法 | 把外层对象作为参数传入或使用 `instance_exec` |
| `C.instance_eval { private; def h; end }` | **私有类方法**：`C.respond_to?(:h)` 为 false，只能 `C.send(:h)` | 想让实例方法私有，用 `class_eval` + `private` |
| `C.instance_eval { def a; end; alias_method :b, :a }` | `NameError`：`alias_method` 找的是实例方法 | 用 `C.singleton_class.class_eval { alias_method :b, :a }` |
| 用 `C.singleton_methods` 判断类方法是否存在 | 私有单例方法**不会出现**在这里 | 用 `respond_to?` + `singleton_class.private_method_defined?` |
| `define_method(:x) { yield }` | 解析期 `SyntaxError: Invalid yield` | 改为 <code>define_method(:x) { &#124;&amp;blk&#124; blk.call }</code> |
| `define_method(:x) { super }` | `RuntimeError`：不支持隐式 super | 显式写 `super()` 或 `super(args)` |
| `define_method(:x, obj.method(:m))` | `TypeError`：已绑定的 Method 不能用 | 用 `Klass.instance_method(:m)`（UnboundMethod） |
| 在 `for` 循环里 `define_method` 捕获循环变量 | 所有方法都返回最后一个值（`[3,3,3]`） | 用 `each`，或在循环体内先赋给局部变量 |
| 运行时反复 `class_eval` 重定义方法 | 方法重定义警告/并发风险/缓存失效 | 启动时定义；动态场景优先 `define_method` |
| 用 `class_eval`/`instance_eval` 执行外部输入 | 代码注入 | 永远不要；这是 `eval` 家族的安全红线 |

<details markdown="1">
<summary>English · Pitfalls checklist</summary>

`C.instance_eval { def foo }` defines a class method; `C.instance_eval { define_method(:foo) {} }` defines an instance method; use `class << self` for class-level accessors. Always pass filename/lineno to string eval or use block/define_method. Block constant lookup uses the block's lexical scope, not the receiver. `instance_eval` changes `self`, so bare method calls resolve on the receiver. Avoid redefining methods at runtime and never evaluate untrusted input.

</details>

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@85ddef263a`](https://github.com/ruby/ruby/tree/85ddef263a)（CRuby 4.0.3（commit 85ddef263a））。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `proc.c` | L209-L233 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/proc.c#L209-L233) |
| `vm_eval.c` | L2195 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/vm_eval.c#L2195) |
| `vm_eval.c` | L2230 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/vm_eval.c#L2230) |
| `vm_eval.c` | L2237 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/vm_eval.c#L2237) |
| `vm_eval.c` | L2276-L2280 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/vm_eval.c#L2276-L2280) |
| `vm_eval.c` | L2339-L2341 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/vm_eval.c#L2339-L2341) |
| `vm_eval.c` | L2408-L2410 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/vm_eval.c#L2408-L2410) |
| `vm_eval.c` | L2885 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/vm_eval.c#L2885) |
| `vm_eval.c` | L2902-L2903 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/vm_eval.c#L2902-L2903) |
| `insns.def` | L209-L218 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/insns.def#L209-L218) |
| `insns.def` | L222-L230 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/insns.def#L222-L230) |
| `insns.def` | L833-L839 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/insns.def#L833-L839) |
| `vm_insnhelper.c` | L1255-L1295 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/vm_insnhelper.c#L1255-L1295) |
| `vm_insnhelper.c` | L1286 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/vm_insnhelper.c#L1286) |
| `vm_insnhelper.c` | L1467-L1505 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/vm_insnhelper.c#L1467-L1505) |
| `vm_insnhelper.c` | L1691-L1718 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/vm_insnhelper.c#L1691-L1718) |
| `vm_insnhelper.c` | L3491 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/vm_insnhelper.c#L3491) |
| `vm_insnhelper.c` | L5139-L5143 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/vm_insnhelper.c#L5139-L5143) |
| `vm_insnhelper.c` | L6018-L6037 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/vm_insnhelper.c#L6018-L6037) |
| `variable.c` | L1433-L1454 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/variable.c#L1433-L1454) |
| `variable.c` | L1997-L2014 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/variable.c#L1997-L2014) |
| `variable.c` | L4599-L4617 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/variable.c#L4599-L4617) |
| `internal/class.h` | L558-L563 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/internal/class.h#L558-L563) |
| `compile.c` | L11376-L11390 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/compile.c#L11376-L11390) |
| `class.c` | L2916-L2920 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/class.c#L2916-L2920) |
| `vm_method.c` | L1439 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/vm_method.c#L1439) |
| `vm_method.c` | L1588-L1611 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/vm_method.c#L1588-L1611) |

<!-- source-index:end -->

## 参考

- [Ruby `Module#class_eval` / `class_exec` / `module_eval` / `module_exec` 文档](https://docs.ruby-lang.org/en/master/Module.html)
- [Ruby `BasicObject#instance_eval` / `instance_exec` 文档](https://docs.ruby-lang.org/en/master/BasicObject.html)
- [Ruby `Module#define_method` 文档](https://docs.ruby-lang.org/en/master/Module.html#method-i-define_method) — 参数形式与「no tricks」的说明
- [Ruby 的 include、extend、prepend 与方法查找链](/posts/ruby-include-extend-prepend-lookup/)
- [ActiveSupport::Concern：三段式到底在 append_features 里做了什么](/posts/activesupport-concern/)
- 站内案例：[routes.draw](/posts/actionpack-routing-draw/)、[ActiveJob queue_as](/posts/activejob-queue-naming/)、[ActiveStorage has_one_attached](/posts/activestorage-has-one-attached/)、[ActionView 模板编译](/posts/actionview-template-compilation/)
