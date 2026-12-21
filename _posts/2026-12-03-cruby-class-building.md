---
title: "CRuby 的类是怎么构建出来的：从 rb_define_class 到 defineclass 指令"
date: 2026-12-03 13:00:00 -0600
categories: [ruby, internals]
tags: [ruby, cruby, source-code, object-model, class, method-table, iclass]
description: >-
  `class Foo` 这一行在 CRuby 里到底发生了什么：defineclass 指令 → rb_define_class_id →
  rb_class_new → 分配 RClass 与 rb_classext_t、注册常量、挂方法表。再解释 include/prepend
  为什么能在 ancestors 里"插队"（iclass），以及单例类是怎么凭空造出来的。
---

> 对照版本：**CRuby 4.0.3**，源码钉在 [`ruby/ruby@v4.0.3`](https://github.com/ruby/ruby/tree/v4.0.3)。
> 术语地图：[CRuby 内部术语地图](/posts/cruby-internals-glossary/)。
> 三篇之三：之一 [八个关键机制](/posts/cruby-eight-mechanisms/) / 之二 [怎么跑起来](/posts/cruby-runtime-pipeline/) / **本篇**。
> 配套：[CRuby 的方法存在哪、怎么找：m_tbl、方法查找、super 与变量内存模型](/posts/cruby-methods-memory-model/)（方法项/定义体、cc_tbl 缓存、super 与栈帧/变量位置）。

## 零、两条路，一套数据结构

建一个类在 CRuby 里有两条入口：

- **Ruby 语法**：`class Foo; ...; end` —— 编译成 `defineclass` 指令，运行时由 `vm_define_class()` 处理。
- **C API**：`rb_define_class("Foo", rb_cObject)` —— 直接调 `class.c` 里的函数。

两条路最后都落到同一个函数：`rb_class_new()`（`class.c:971`）。也就是说**语法糖和 C API 没有分叉**，
C 扩展作者看到的行为和 Ruby 代码完全一致。

## 一、RClass 的内存布局：一半是对象，一半是扩展

类本身也是对象，所以开头是 `RBasic`（`flags` + `klass`）加一个 `object_id`（`internal/class.h:137-144`）。
类特有的部分在**独立的 `rb_classext_t`** 里（`internal/class.h:79-132`）——这个"拆出去"的设计是为了让
`RClass` 保持小、让扩展字段可以整体换掉，也给 Ruby Box 留出按 box 换 classext 的余地：

```c
struct rb_classext_struct {
    const rb_box_t *box;          /* internal/class.h:80：Ruby Box 的 classext */
    VALUE super;                  /* :81：父类 */
    VALUE fields_obj;             /* :82：类实例变量/类变量的字段对象 */
    struct rb_id_table *m_tbl;    /* :83：所有方法（实例方法） */
    struct rb_id_table *const_tbl;/* :84：常量表 */
    struct rb_id_table *callable_m_tbl;  /* :85：public/protected 方法的可调用缓存 */
    VALUE cc_tbl;                 /* :86：方法调用缓存 */
    struct rb_id_table *cvc_tbl;  /* :87：类变量查找缓存 */
    const VALUE origin_;          /* :109：iclass 链的"原始类"指针 */
    const VALUE refined_class;    /* :110：refinement */
    union {
        struct { rb_alloc_func_t allocator; } class;
        struct { VALUE attached_object; } singleton_class; /* :116 */
        struct { const VALUE includer; } iclass;
    } as;
    ...
};
```

这些字段撑起了 Ruby 的类系统：

| 字段 | 作用 | 对应你看到的现象 |
| --- | --- | --- |
| `super` | 父类，或 include/prepend 生成的 iclass | `Foo.superclass`、`ancestors` |
| `fields_obj` | 类对象自己的字段：`@x`（类实例变量）与 `@@x`（类变量） | `Foo.instance_variables`、`Foo.class_variables` |
| `m_tbl` | 这个类/模块的全部方法（ID → `rb_method_entry_t`） | `Foo.instance_methods` |
| `const_tbl` | 这个类/模块下定义的常量 | `Foo::BAR`、`Module#constants` |
| `callable_m_tbl` | public/protected 方法的可调用缓存，不改变 `m_tbl` 的存储 | 方法查找的 fast path |
| `origin_` | 指向"原始类"，用于 include/prepend 生成的 iclass | `ancestors` 里那些看不见的条目 |
| `as.singleton_class.attached_object` | 单例类挂着的对象 | `Foo.singleton_class.attached_object` |

## 二、Ruby 路径：`class Foo` 是一条指令

```console
$ ruby -e 'puts RubyVM::InstructionSequence.compile("module M; end\nclass Foo; include M; end").disasm' | grep -E "defineclass"
0003 defineclass                            :M, <module:M>, 2
0011 defineclass                            :Foo, <class:Foo>, 0
```

`defineclass` 的三个操作数：**名字（ID）**、**类体的 ISeq**、**标志位**。标志位区分"新建 class /
打开已有 class / 定义 module"（`VM_DEFINECLASS_TYPE_*`）。

处理这条指令的是 `vm_insnhelper.c:5924` 的 `vm_define_class()`：

1. 在 `cbase`（当前词法作用域）里按名字查常量；
2. 找不到就 `rb_define_class_id()` 新建，找到了就检查是不是 class（不是就 `TypeError`）；
3. 把类推入"类体"的帧，执行那个 ISeq——**类体本身就是一个普通的方法体**，`def` 只是往类上挂方法。

第 2 步有个容易忽略的语义：**重新打开一个类时不会重建**，`class Foo` 第二次执行只是"进类体"。这也是
monkey patch 能工作的原因，也是"为什么 `class Foo` 里的常量查找走词法作用域"的根源。

## 三、C 路径：三个函数

```c
VALUE rb_define_class(const char *name, VALUE super) {          /* class.c:1593 */
    ...
    klass = rb_define_class_id(id, super);                      /* class.c:1563 */
    rb_const_set(rb_cObject, id, klass);
    return klass;
}

VALUE rb_class_new(VALUE super) {                               /* class.c:971 */
    // 校验 super 是 Class、不是 BasicObject、不是 singleton class
    // 分配 RClass + rb_classext_t，建方法表、常量表、iclass
}
```

三个函数各管一段：`rb_class_new` 负责**分配与初始化**（方法表在 `class.c:850` 的
`class_initialize_method_table()` 里建），`rb_define_class_id` 负责**建类 + 处理继承**，
`rb_define_class` 负责**注册到 `Object` 的常量表**（所以顶层类都挂在 `Object` 下）。

C 扩展里 `rb_define_class_under(mod, "Foo", super)` 就是同一套，只是常量挂在 `mod` 而不是 `Object`。

## 四、include / prepend：ancestors 里的"插队"是怎么实现的

这是 CRuby 类系统里最反直觉的一块。先看现象：

```console
$ ruby -e 'module M; def m; end; end
  class Foo; include M; def bar; end; end
  p Foo.ancestors
  p Foo.singleton_class.ancestors.first(3)'
[Foo, M, Object, Kernel, BasicObject]
[#<Class:Foo>, #<Class:Object>, #<Class:BasicObject>]
```

`Foo.ancestors` 里 `M` 在 `Foo` 之后、`Object` 之前——但 `Foo.superclass` 仍然是 `Object`，
`M` 并没有被"塞进" `superclass` 链。CRuby 的做法是**为 include 生成一个隐藏的 iclass**：

- 建一个"内部类"（iclass），它的方法表指向 `M` 的方法表，`super` 指向 `Foo` 原来的 `super`（`Object`）；
- 把 `Foo` 的 `super` 改成这个 iclass；
- iclass 不会出现在 `ObjectSpace` 的正常遍历里，也会被 `ancestors` 展开成 `M`。

于是"祖先链"其实是一条**混合链**：`RClass` 与 iclass 交替出现。但这里有两个不同的指针，
必须分开看，否则 `origin_` 很容易被误读成"父类指针"：

| 指针 | 回答的问题 | 典型指向 | 谁在用 |
| --- | --- | --- | --- |
| `RCLASS_SUPER(c)` | **顺序**：祖先链里的下一个节点是谁 | 父类、下一个 iclass、单例类 | 方法查找、`super`、`ancestors` |
| `RCLASS_ORIGIN(c)` | **身份**：这个节点代表哪个"真实类/模块" | 普通类指自己；iclass 指它代理的模块/原始类 | `owner`、方法定义/删除、缓存、clone |
| `RCLASS_INCLUDER(iclass)` | **来源**：谁 include/prepend 了我 | 执行 include/prepend 的类 | 诊断、移除/回溯 |
| `RBASIC_CLASS(iclass)` | 我暴露的是谁的方法表 | 被 include/prepend 的模块 | `m_tbl` 的身份 |

`origin_` 不是"谁 include 了我"；那是 `includer`。`origin_` 的默认值是**自己**：
`class_alloc0` 里 `RCLASS_SET_ORIGIN(obj, obj)`，所以普通类/模块的
`RCLASS_ORIGIN(C) == C`（`class.c:812`、`internal/class.h:232`）。只有在
include/prepend/clone 需要让一个 iclass 代表某个原始类/模块时，它才指向别处。

#### 4.1 include：一个 iclass 代理，`super` 指向原来的父类

`include M` 时，`do_include_modules_at` 新建一个 `T_ICLASS`（`class.c:1941`）：

```text
Foo (RClass, origin=Foo)
  RCLASS_SUPER ──► iclass(M)
                     ├─ RBasic.klass     = M        （这个 iclass 暴露谁的方法表）
                     ├─ RCLASS_M_TBL     = M.m_tbl
                     ├─ RCLASS_ORIGIN    = M        （身份：它代表模块 M）
                     ├─ RCLASS_INCLUDER  = Foo      （来源：谁 include 了 M）
                     └─ RCLASS_SUPER     = Object   （顺序：Foo 原来的父类）
```

对应 `rb_include_class_new`（`class.c:1759-1783`）：新 iclass 的 `m_tbl` 直接指向模块的
`m_tbl`，`const_tbl`/`cvc_tbl` 共享，`RBASIC_CLASS(iclass)` 设成模块，`origin` 先设成自己；
`do_include_modules_at` 再把它插到 `Foo` 和 `Object` 之间（`class.c:1940-1954`）。
所以：

- `Foo.ancestors` 是 `[Foo, M, Object]`，但 `Foo.superclass` 仍是 `Object`：`superclass`
  会跳过 iclass，找真实父类；
- `Foo.instance_method(:m).owner` 是 `M`，不是 `#<ICLASS>`：方法项的 `defined_class`
  会经 `RCLASS_ORIGIN` 还原成模块；
- `Foo#bar` 里的 `super` 从 `Foo.super`（也就是 `iclass(M)`）开始，所以先到 `M#bar`；
- `M#bar` 里的 `super` 从 `iclass(M).super` 开始，也就是 `Object`，**不会**回到 `Foo#bar`。
  include 是"插在类后面"，不是包在类外面；这也是 include 不能包装类方法的原因。

#### 4.2 prepend：先把类自己的方法搬到 origin iclass，再把模块插到前面

`prepend` 不是简单地把 iclass 放在类前面。它先调用 `ensure_origin(klass)`
（`class.c:2026-2046`），把类自己的方法表搬到一条新的 origin iclass 上：

```text
prepend 之前：
Foo (origin=Foo, m_tbl=Foo methods, super=Object)

ensure_origin(Foo) 之后：
Foo (origin=O, m_tbl=空, super=O) ──► O (origin=O, m_tbl=Foo methods, super=Object) ──► Object
```

然后再把 `P` 的 iclass 插到 `Foo` 和 `O` 之间（`class.c:2049-2061`）：

```text
Foo (origin=O, m_tbl=空) ──► iclass(P) ──► O (origin=O, m_tbl=Foo methods) ──► Object
                               │
                               ├─ RBASIC.klass = P
                               ├─ m_tbl = P.m_tbl
                               ├─ origin = P
                               ├─ includer = Foo
                               └─ super = O
```

`ensure_origin` 的作用就是给"被 prepend 的类的原始方法"一个可寻址的身份：`Foo` 变成入口壳，
`O` 才是 `Foo` 原始方法的 owner，`RCLASS_ORIGIN(Foo) = O`。于是：

- `Foo.ancestors` 是 `[P, Foo, Object]`（`O` 被显示成 `Foo`）；
- `Foo.instance_method(:bar).owner` 是 `P`；
- `P#bar` 的 `super` 从 `iclass(P).super` 开始，也就是 `O`，所以能调到 `Foo` 的原始 `bar`；
- `Foo` 原始 `bar` 的 `super` 从 `O.super` 开始，也就是 `Object`，不会回到 `P`。
  这就是 prepend 能"包装"类方法、而 include 不能的原因。

```console
$ ruby -e 'module P; def bar; :p; end; end
  class Foo; def bar; :f; end; end
  Foo.prepend(P)
  p Foo.ancestors, Foo.instance_method(:bar).owner'
[P, Foo, Object, Kernel, BasicObject]
P
```

`ensure_origin` 会把新生成的 origin iclass 标记成 `iclass_is_origin`，并清空 `Foo.m_tbl`；
这些细节在 `RCLASS_SET_ORIGIN` / `RICLASS_OWNS_M_TBL_P` 里（`internal/class.h:677-709`）。
`origin_` 是"我是谁的原始方法表"，`super` 是"我后面是谁"——prepend 正是把这两件事拆开：
`Foo.origin = O`，但 `Foo.super = iclass(P)`。

#### 4.3 `origin_` 在别处怎么被使用

`RCLASS_ORIGIN` 不是给 `ancestors` 用的；它主要出现在四类地方：

1. **还原真实类**：`rb_class_real` 会跳过 `T_ICLASS` 和 `FL_SINGLETON`，`Object#class`、
   `class_path` 都靠它（`object.c:283-311`）。`Foo.ancestors` 里那个显示成 `Foo` 的节点，
   内部可能是一个 `T_ICLASS`，`RCLASS_ORIGIN` 让它重新指向 `Foo`。
2. **方法归属**：方法查找在 iclass 上找到方法表后，`owner`/`defined_class` 要还原成模块；
   `remove_method` 也会先 `klass = RCLASS_ORIGIN(klass)` 再改方法表
   （`vm_method.c:1287`、`vm_method.c:2091`）。
3. **`instance_methods(false)`**：不递归时，如果 `RCLASS_ORIGIN(mod) != mod`（prepend 过的类），
   会先把 `mod` 换成 origin，再列原始方法（`class.c:2449-2457`）。
4. **clone**：复制一个带 include/prepend 的类时，要重建整条 origin 链；`class.c:1176-1229`
   里 `origin[1] = RCLASS_ORIGIN(p)` 就是在记录"旧 iclass 的 origin 对应哪个新 origin"，
   最后把 clone 的 `origin_` 接回去。这段不是普通 include 路径，而是 clone 路径。

`origin_` 和 `super` 的差别可以压成一句话：**`super` 决定方法查找往哪走，`origin_` 决定
"走到这个节点时，它算谁"。** 把 `super` 当 origin，会得到错误的 `owner`；把 `origin` 当 super，
会跳过祖先链里的模块。


方法表本身是 `rb_id_table`（ID → `rb_method_entry_t`，`method.h:55`；调用用的是 cme，
`method.h:63`）。插方法就是往这张表里写一条，所以 `define_method` 在运行时才确定方法名——它绕过的
只是"编译期知道名字"这一层，不是方法表的机制。

## 五、单例类：需要时凭空造一个

`obj.singleton_class` / `def self.foo` 用到的东西由 `class.c:2917` 的 `rb_singleton_class()` 实现。
但这里要分成两种对象看，因为类对象的单例类（metaclass）和普通对象的单例类不是同一条构造路径：

| 对象 | 构造函数 | `super` 指向 | `attached_object` |
| --- | --- | --- | --- |
| 普通对象 `obj` | `make_singleton_class`（`class.c:1411-1424`） | `obj` 原来的类 | `obj` |
| 类对象 `C` | `make_metaclass`（`class.c:1375-1402`） | `C` 的父类的单例类 | `C` |
| 单例类自己 | 再次 `make_metaclass` | 上一层单例类的单例类 | 这个单例类 |

共同点是：单例类也是一个 `T_CLASS`，只是 `RBasic.flags` 里多了一位 `FL_SINGLETON`
（`internal/class.h:529-533` 的 `RCLASS_SINGLETON_P` 就是查这一位），并且
`rb_classext_t.as.singleton_class.attached_object` 指回它挂着的对象
（`internal/class.h:116`、`internal/class.h:245`）。第一次需要时才创建；`rb_singleton_class_get`
对没有单例类的对象返回 `nil`（`class.c:2903-2914`），`C.singleton_class` 才会真的造。

```console
$ ruby -e 'class Foo; end; p Foo.singleton_class.ancestors.first(3), Foo.singleton_class.superclass'
[#<Class:Foo>, #<Class:Object>, #<Class:BasicObject>]
#<Class:Object>
```

类对象的单例类，`super` 指向"父类的单例类"（`make_metaclass` 里的
`class_associate_super(metaclass, super ? ENSURE_EIGENCLASS(super) : rb_cClass, true)`，
`class.c:1393-1395`），这就是类方法能继承的原因：`class B < A` 之后，`B.singleton_class.superclass`
就是 `A.singleton_class`，`B.foo` 沿这条链找到 `A` 的单例方法。普通对象的单例类则把 `super`
指向对象原来的类（`make_singleton_class` 用 `class_boot_boxable(orig_class)`，`class.c:1413-1414`），
所以 `obj.singleton_class.ancestors` 是 `[#<Class:obj>, ObjClass, ...]`。

一张指针图：

```text
C (T_CLASS, FL_SINGLETON=0)
  RBasic.klass ───────────────► #<Class:C> (T_CLASS, FL_SINGLETON=1)
  RBasic.flags                 │
  RClass.object_id              │  attached_object ──────────► C
  RCLASS_EXT(C) ──┐             │  super ────────────────────► #<Class:Super>
                  ▼             │  m_tbl ────────────────────► class methods
        rb_classext_t           │  const_tbl ─────────────────► singleton constants
        super ──────────────────┘  fields_obj ────────────────► singleton-class @x
        m_tbl ──► instance methods
        fields_obj ──► class @x / @@x
```

注意 `C` 的 `RBasic.klass` 在单例类创建后指向 `#<Class:C>`，不是 `Class`；`Class` 只是
`#<Class:C>` 的 `super` 链上某处会出现的"类的类"。这就是"类方法其实是单例类的实例方法"的指针含义。

## 六、类对象自己的状态：`@x`、类方法与单例类

### 6.1 类对象的 `@x` 存在 `fields_obj`，不在实例的字段里

`class C; @x = 1; end` 里的 `self` 是类对象 `C`，`getinstancevariable` / `setinstancevariable`
指令拿的也是 `GET_SELF()`（`insns.def:209-229`、`vm_insnhelper.h:129`）。所以 `@x` 落在 `C` 这个
`T_CLASS` 对象上，而不是 `C.new` 的实例上：

```ruby
class C
  @x = 1
end

C.instance_variable_get(:@x)   # => 1
C.new.instance_variable_get(:@x) # => nil
```

`rb_ivar_set` 对 `T_CLASS`/`T_MODULE` 走 `class_ivar_set`
（`variable.c:2001-2013`、`variable.c:4599-4617`），后者把值写进
`rb_classext_t.fields_obj`（`internal/class.h:82`）。`fields_obj` 不是一个裸 `st_table`，而是
和普通对象共用的 `imemo_fields`：里面有 shape ID，值放在内联数组、堆数组或 too-complex 的
`st_table` 里（`variable.c:4525-4595`、`internal/imemo.h:247-302`）。第一次写字段时
`RCLASS_WRITABLE_ENSURE_FIELDS_OBJ` 才创建它（`internal/class.h:547-556`），所以一个没有类实例变量
的类，`fields_obj` 可以是 `NULL`。

```text
C (RClass)
  └─ RCLASS_EXT(C) ──► rb_classext_t
                         fields_obj ──► imemo_fields
                                          shape_id ──► @x 的索引
                                          values[0] = 1

C.new (RObject)
  └─ RBasic.klass ──► C
     shape_id/fields ──► 它自己的 @x（没有继承 C 的 @x）
```

这就是"类实例变量不继承"的物理原因：`C` 的 `fields_obj` 在 `C` 的 classext 里，`D < C` 的
classext 是另一块，`D` 没有指向 `C.fields_obj` 的指针；`D.instance_variable_get(:@x)` 找不到，
也不会沿 `super` 去读 `C` 的字段。类变量则不同，下一节会看到它专门沿祖先链查找。

### 6.2 实例方法、类方法、类对象的实例方法

先把三个容易混的名字拆开：

| 写法 | 方法表 | `owner` | 谁能调用 |
| --- | --- | --- | --- |
| `C.instance_methods` / `C#foo` | `RCLASS_M_TBL(C)` | `C` | `C.new.foo` |
| `C.foo`（类方法） | `RCLASS_M_TBL(C.singleton_class)` | `#<Class:C>` | `C.foo` |
| `C.singleton_class.instance_methods` | 同一张单例类方法表 | `#<Class:C>` | `C.foo` |
| `C.singleton_class.singleton_class.instance_methods` | 元-元类的方法表 | `#<Class:#<Class:C>>` | `C.singleton_class.foo` |

`def foo` 和 `def self.foo` 在字节码层就是两条不同指令：

```text
def foo; end        → definemethod  :foo, <iseq>    （insns.def:823-830）
def self.foo; end   → definesmethod :foo, <iseq>    （insns.def:832-839）
```

两条指令的定义在 `insns.def:823-839`。两者都进 `vm_define_method`（`vm_insnhelper.c:6018-6037`），差别只在 `is_singleton`：

- `def foo`：`klass = CREF_CLASS_FOR_DEFINITION(cref)`，即**词法作用域里的类** `C`；插进 `C.m_tbl`。
- `def self.foo`：`klass = rb_singleton_class(obj)`，`obj` 是 `self`（这里是 `C`）；插进
  `C.singleton_class.m_tbl`。
- `def obj.foo`：同 `definesmethod`，`obj` 是任意对象；对类对象就是类方法，对普通对象就是该对象的
  单例方法。
- `class << self; def foo; end; end`：`defineclass` 把单例类压成类体帧的 `self`（`insns.def:807-818`），
  于是 `def foo` 的 `cref` 类就是那个单例类，效果与 `def self.foo` 相同。

`m_tbl` 是 `rb_id_table`（ID → `rb_method_entry_t`），`callable_m_tbl` 是它的 public/protected
可调用缓存（`internal/class.h:83-85`）；方法项本身记录 `defined_class`、`called_id`、`owner`
和 `def`（`method.h:55-65`）。插入一条方法就是 `rb_id_table_insert` 加写屏障
（`vm_method.c:768-786`），所以 `define_method` 只是把"名字在运行时才确定"这件事补上，
并没有换一套存储。

```text
C.m_tbl ───────────────► foo  (instance method, owner C)
C.singleton_class.m_tbl ► bar  (class method, owner #<Class:C>)
        ▲
        │ attached_object = C
C.singleton_class.super ─► A.singleton_class
                              └─ m_tbl ─► A.bar（B.bar 沿 super 找到这里）
```

类方法继承不是复制方法表，而是换一条 `super` 指针：`B.singleton_class.superclass == A.singleton_class`。
所以 `B.bar` 的 `owner` 仍然是 `#<Class:A>`，`B.singleton_class.instance_methods(false)` 里也
不会出现 `bar`。

### 6.3 单例类的单例类：再往上还有一层

类对象本身也有单例类，所以 `C.singleton_class.singleton_class` 不是语法错误，而是
`#<Class:#<Class:C>>`。`make_metaclass` 对 metaclass 也执行 `SET_METACLASS_OF(metaclass,
ENSURE_EIGENCLASS(tmp))`（`class.c:1388-1390`），于是这条链可以一直往上：

```text
C ──RBasic.klass──► #<Class:C> ──RBasic.klass──► #<Class:#<Class:C>> ──► ...
                         │                              │
                  attached_object=C            attached_object=#<Class:C>
```

这层有什么用？把单例类赋给一个局部变量再定义方法：

```ruby
meta = C.singleton_class
def meta.foo; end
C.singleton_class.foo # => :foo
```

`foo` 放在元-元类上，不是 `C.foo`。同理，`class << self; class << self; def x; end; end; end`
比普通类方法再高一层。日常几乎不用，但它解释了为什么 `C.singleton_class.singleton_class` 不是
`nil`，以及为什么"类的单例类"本身也能有实例变量——`class << self; @x = 1; end` 写的是
`#<Class:C>` 的 `fields_obj`，不是 `C` 的。

### 6.4 单例类里的变量与常量怎么放

| 写法 | 落在哪 | 读法 |
| --- | --- | --- |
| `class << C; @x = 1; end` | `C.singleton_class` 的 `fields_obj` | `C.singleton_class.instance_variable_get(:@x)` |
| `class << C; @@x = 1; end` | 单例类的 `fields_obj`，走 cvar 查找 | `C.singleton_class.class_variable_get(:@@x)`（少用；在顶层 `class << C` 里会报 cvar toplevel，需在类上下文里打开） |
| `class << C; X = 1; end` | 单例类的 `const_tbl` | `C.singleton_class::X` |
| `def C.foo; end` | 单例类 `m_tbl` | `C.foo` |
| `C.singleton_class.class_eval { def bar; end }` | 单例类 `m_tbl` | `C.bar` |

这里的关键不是"单例类特殊"，而是**单例类也是一个类对象**：它有 `fields_obj`、`m_tbl`、
`const_tbl`，只是 `attached_object` 指向 `C`、`FL_SINGLETON` 为真、`super` 指向父类的单例类。
所以你在 `class << self` 里写 `@x`/`@@x`/`X`/`def`，走的还是同一套 T_CLASS 代码路径，
只是 `self` 和 `cref` 换成了单例类。

## 七、`self`、顶层与 `Object`

### 7.1 `self` 是当前帧的字段

`self` 不在 EC 的全局变量里，也不在线程里；它在每个 `rb_control_frame_t` 上
（`vm_core.h:911-922` 的 `self` 字段）。`putself` 指令只是 `val = GET_SELF()`，
`GET_SELF()` 展开成 `GET_CFP()->self`（`insns.def:338-345`、`vm_insnhelper.h:129`）。
方法调用时新帧的 `self` 是接收者；类体帧的 `self` 是类对象；`class << self` 的类体帧
`self` 是单例类。于是同一段 `@x = 1`：

- 在实例方法里：写到接收者的字段；
- 在 `class C` 体里：写到 `C` 的 `fields_obj`；
- 在 `class << self` 体里：写到 `C.singleton_class` 的 `fields_obj`；
- 在顶层：写到 `main` 对象。

`self` 不是词法变量，但它由帧携带；block 捕获的是定义时的 `self`（通过环境指针），
所以 `instance_eval` / `class_eval` 改的是 block 执行时的 `self`，不改 `cref`。这一点在
`def` 上尤其明显：**`def` 用 `cref` 决定方法挂到哪个类，不用 `self`**。

### 7.2 `def` 用 `cref`，`def self` 才用 `self`

`vm_define_method` 的非单例分支是：

```c
/* vm_insnhelper.c:6028-6037（节选） */
klass = CREF_CLASS_FOR_DEFINITION(cref);
visi = vm_scope_visibility_get(ec);
...
rb_add_method_iseq(klass, id, (const rb_iseq_t *)iseqval, cref, visi);
```

`CREF_CLASS_FOR_DEFINITION` 在 `eval_intern.h:192-201`：普通 cref 返回 `cref->klass_or_self`，
单例 cref 返回 `rb_singleton_class(cref->klass_or_self)`。所以：

- `class C; def foo; end; end`：cref 的类是 `C`，`foo` 进 `C.m_tbl`。
- `class C; def self.foo; end; end`：`definesmethod` 走 `rb_singleton_class(self)`，进
  `C.singleton_class.m_tbl`。
- `class << self; def foo; end; end`：类体帧的 `self` 是单例类，`cref` 的类也是单例类，
  非单例 `def` 直接进单例类 `m_tbl`。
- 顶层 `def foo; end`：顶层 `cref` 的类是 `Object`，所以 `foo` 进 `Object.m_tbl`，且顶层
  cref 的可见性被设成 `METHOD_VISI_PRIVATE`（`vm.c:4532-4537`），因此它是 `Object` 的
  **private** 实例方法，不是 `main` 的单例方法。`method(:foo).owner` 是 `Object`。

### 7.3 顶层到底有什么

顶层 `self` 是 `main` 对象：`Init_top_self` 用 `rb_obj_alloc(rb_cObject)` 造一个普通 `Object`
实例（`vm.c:4781-4787`），VM 初始化时把顶层帧的 `cfp->self` 指向它（`vm.c:4529-4534`）。
所以顶层既不是"一个特殊的类"，也不是"没有 self"：

| 顶层写法 | `self` | 实际落在哪 | 读法 / 结果 |
| --- | --- | --- | --- |
| `@x = 1` | `main` | `main` 的字段（`RObject`/shape） | `self.instance_variables` 有 `:@x`；`Object.instance_variables` 为空 |
| `def foo; end` | `main` | `Object.m_tbl`，private | `Object.private_instance_methods(false).include?(:foo)` |
| `def self.foo; end` | `main` | `main` 的单例类 `m_tbl` | `method(:foo).owner` 是 `#<Class:#<Object:...>>` |
| `X = 1` | `main` | `Object.const_tbl` | `Object::X` |
| `@@x = 1` | `main` | 抛 `RuntimeError` | `class variable access from toplevel` |
| `class << self; def foo; end; end` | `#<Class:main>` | `main` 的单例类 `m_tbl` | `Object.private_instance_methods(false)` 不含 `foo` |

`@@x` 的报错来自 `vm_get_cvar_base`：它沿 `cref` 往上找，直到没有 `CREF_NEXT` 的顶层 cref，
如果 `top_level_raise` 为真就抛 `class variable access from toplevel`
（`vm_insnhelper.c:1210-1234`）。换句话说，类变量必须有一个"类/模块"作为查找基，顶层 `main`
只是一个对象，不是 cvar 的命名空间。

顶层方法为什么是 `Object` 的 private 方法，而不是 `main` 的单例方法？因为 `def` 看的是
`CREF_CLASS_FOR_DEFINITION(cref)`，顶层 cref 的 `klass_or_self` 是 `Object`；`main` 只是
`cfp->self`。这也解释了为什么顶层方法在任何对象里都能调用——它是 `Object` 的 private 实例方法，
而 `main` 的单例类只影响 `def self.foo` / `class << self` 这一路。

### 7.4 类变量与类实例变量的对照

| 维度 | `@x`（类实例变量） | `@@x`（类变量） | `X`（常量） |
| --- | --- | --- | --- |
| 存储 | 类对象的 `fields_obj` | 类对象的 `fields_obj`，ID 是 class ID | 类的 `const_tbl` |
| 查找 | 只看当前类对象，不沿 `super` | 沿祖先链 + `cvc_tbl` 缓存 | 词法 `cref` + 祖先链 |
| 继承 | **不继承**，子类看不到父类的 `@x` | 在祖先里找到就共享；在子类新定义则落在子类 | 查找继承，不是复制 |
| 赋值 | 只改当前类 | 找到祖先定义就改祖先的 slot；找不到才在子类新建 | 在 `const_tbl` 里新增/覆盖 |
| 顶层 | `main` 的实例变量 | 顶层直接报错 | `Object` 的常量 |
| 单例类 | `class << C; @x` 存在 `C.singleton_class` | `class << C; @@x` 存在单例类（需在类上下文，顶层会报错），少用 | `class << C; X` 存在单例类 `const_tbl` |

类变量共享的物理过程可以直接看 `rb_cvar_set`（`variable.c:4247-4300`）：

1. `CVAR_LOOKUP` 先查 `cvar_lookup_at(klass, id)`，再沿 `RCLASS_SUPER` 找祖先
   （`variable.c:4206-4217`）；
2. 找到 `target` 就写 `target` 的 `rb_class_ivar_set`（同一个 `fields_obj` 机制），找不到才写当前类；
3. 写成功后更新 `cvc_tbl` 缓存，并递增 `global_cvar_state`；
4. `cvar_overtaken` 处理 include/prepend 后"同一个 `@@x` 出现在两个模块"的冲突。

所以：

```ruby
class A
  @@x = 1
end
class B < A
end
B.class_variable_set(:@@x, 2)
A.class_variable_get(:@@x) # => 2，B 改的是 A 的 slot
```

这和 `@x` 的行为正好相反：

```ruby
class A
  @x = 1
end
class B < A
end
B.instance_variable_get(:@x) # => nil，B 没有 A 的 @x
```

`cvc_tbl` 只是一个缓存，不是第二份存储；真正的值仍在目标类的 `fields_obj` 里。`rb_cvar_get`
最终走 `find_cvar`/`CVAR_LOOKUP` 找到 `target`，再从 `target` 的字段里取值
（`variable.c:4219-4231`、`variable.c:4303-4315`）。这也是为什么类变量在大型继承树里会有
"改父类影响所有子类"的语义，而类实例变量天然是 per-class 的。

## 八、常量表：`class Foo::Bar` 与词法作用域

常量不是全局字典，而是**每个类/模块一张表**（`const_tbl`）。找常量时沿两条路径同时找：

1. **词法作用域链**（`cref`：编译期记录的嵌套模块）；
2. **祖先链**（`Foo.ancestors` 里每个类的 `const_tbl`）。

这两条路同时进行、谁先命中谁赢，就是"`Foo::BAR` 和 `BAR` 在类体里查的不一样"的原因。
`Object.const_source_location(:Foo)` 能告诉你常量定义在哪——它查的是常量表里存的 source location。

## 九、把两条路并成一张图

```
class Foo; include M; def bar; end; end
        │
        ├─ 编译：defineclass :Foo, <class:Foo>, 0   （vm_insnhelper.c:5924 处理）
        │
        ├─ vm_define_class → rb_define_class_id（class.c:1563）
        │                    └→ rb_class_new（class.c:971）
        │                         ├ 分配 RClass + rb_classext_t（internal/class.h:79-144）
        │                         ├ 建方法表（class.c:850）、常量表
        │                         └ super = Object
        ├─ include M → rb_include_module（class.c:1800）→ 生成 iclass 插进祖先链
        ├─ def bar → 方法表插入（vm_method.c:777 的 rb_method_table_insert0）
        └─ end → 类体帧弹栈，defineclass 把类压回栈上作为表达式的值
```

## 结论速记

- 类对象 = `RBasic` + `object_id` + `rb_classext_t`（`super` / `fields_obj` / `m_tbl` / `const_tbl` / `origin_` / `as.singleton_class.attached_object`）。
- `class Foo` 是一条 `defineclass` 指令（`vm_insnhelper.c:5924`），类体本身就是一段 ISeq。
- C API 三件套：`rb_define_class`（注册常量）→ `rb_define_class_id`（建类+继承）→ `rb_class_new`（分配）。
- 两条路最后都走 `rb_class_new`，所以 C 扩展的行为与 Ruby 代码完全一致。
- `include` 不改进 `superclass`，而是生成 iclass 插进祖先链（`origin_` 负责回指）；`prepend` 是镜像。
- 类对象的 `@x` 存在 `rb_classext_t.fields_obj`，子类不继承；`@@x` 存在同一块字段对象里，但查找沿祖先链、赋值可能改到父类。
- `def foo` 用 `cref` 把方法插进 `C.m_tbl`；`def self.foo` 用 `self` 把方法插进 `C.singleton_class.m_tbl`。
- 单例类是"按需分配"的：`FL_SINGLETON` + `attached_object` + `super` 指向父类的单例类，这就是类方法可继承的原因。
- `self` 是每个控制帧的字段；顶层 `self` 是 `main` 对象，`def foo` 进 `Object` 的 private 方法表，`@@x` 在顶层直接报错。
- 常量是每类一张表，查找走"词法作用域 + 祖先链"双路。

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@v4.0.3`](https://github.com/ruby/ruby/tree/v4.0.3)（CRuby 4.0.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `class.c` | L812、L850、L971、L1176-L1229、L1375-L1402、L1388-L1390、L1393-L1395、L1411-L1424、L1413-L1414、L1759-L1783、L1940-L1954、L1941、L2026-L2046、L2049-L2061、L2449-L2457、L2903-L2914、L2917 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/class.c#L812) |
| `internal/class.h` | L79-L132、L82、L83-L85、L116、L137-L144、L232、L245、L529-L533、L547-L556、L677-L709 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/internal/class.h#L79-L132) |
| `vm_insnhelper.c` | L1210-L1234、L5924、L6018-L6037 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/vm_insnhelper.c#L1210-L1234) |
| `object.c` | L283-L311 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/object.c#L283-L311) |
| `vm_method.c` | L768-L786、L1287、L2091 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/vm_method.c#L768-L786) |
| `method.h` | L55、L55-L65、L63 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/method.h#L55) |
| `insns.def` | L209-L229、L338-L345、L807-L818、L823-L839 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/insns.def#L209-L229) |
| `vm_insnhelper.h` | L129 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/vm_insnhelper.h#L129) |
| `variable.c` | L2001-L2013、L4206-L4217、L4219-L4231、L4247-L4300、L4303-L4315、L4525-L4595、L4599-L4617 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/variable.c#L2001-L2013) |
| `internal/imemo.h` | L247-L302 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/internal/imemo.h#L247-L302) |
| `vm_core.h` | L911-L922 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/vm_core.h#L911-L922) |
| `eval_intern.h` | L192-L201 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/eval_intern.h#L192-L201) |
| `vm.c` | L4529-L4534、L4532-L4537、L4781-L4787 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/vm.c#L4529-L4534) |

<!-- source-index:end -->
