---
title: "CRuby 的方法存在哪、怎么找：m_tbl、方法查找、super 与变量内存模型"
date: 2026-12-19 10:30:00 -0600
categories: [ruby, internals]
tags: [ruby, cruby, source-code, object-model, method-table, method-lookup, super, memory-model, iclass, singleton-class]
description: >-
  从 C 的 `VALUE`/`RBasic` 看什么是 Ruby 对象；再拆对象模型：实例方法在类的 m_tbl，方法项和方法体分开存，
  super 从当前方法项而不是接收者重新查；@、@@、常量和局部变量各住一处——
  类体里的临时变量在栈帧 ep 上，方法/块的局部变量也在栈帧，逃逸的块才把 env 搬到堆。
  配类、模块、iclass、单例类、instance 的总图与 C 源码位置。
---

> 源码：[ruby/ruby](https://github.com/ruby/ruby)，commit `e83592ba14`（`ruby 4.1.0dev`）。行号以该版本为准，文末有 permalink 索引。
> 术语地图：[CRuby 内部术语地图](/posts/cruby-internals-glossary/)。
> 对象侧详版：[CRuby 的对象结构：RBasic、RObject、对象分配与 object_id](/posts/cruby-object-rbasic-robject/)。
> 关联篇：[CRuby 的类是怎么构建出来的](/posts/cruby-class-building/)（类与 iclass 的构造）、
> [Ruby 的 include、extend、prepend 与方法查找链](/posts/ruby-include-extend-prepend-lookup/)（祖先链的 Ruby 视角）。
> 本篇那张总图已拆成五篇详版：[执行上下文与帧链](/posts/cruby-execution-context-frames/)、
> [环境指针 ep](/posts/cruby-ep-environment-pointer/)、[实例变量与 shape](/posts/cruby-ivar-shape-fields/)、
> [类对象与 rb_classext_t](/posts/cruby-rclass-classext-singleton/)、[块环境逃逸](/posts/cruby-block-env-escape/)。
> 实验用本机同一 commit 的 `./ruby` 跑出，输出贴在对应小节。

## TL;DR

- **`self` 也不在 `ep` 的局部变量槽里**：它是每个 `rb_control_frame_t` 的 `VALUE self` 字段（`cfp[3]`），`GET_SELF()` 读它；块/Proc/Binding 把定义时的 `self` 存进 `rb_captured_block.self`，`instance_eval` 通过复制 captured block 替换 `self`（§八）。
- **C 里没有“对象类型”：所有 Ruby 值都是 `VALUE`**。立即值（`nil/true/false`、Fixnum、静态 symbol、flonum）直接编码在 `VALUE` 的位里；堆对象是 `VALUE` 指向的对齐槽位，开头是 `RBasic { flags, klass }`，`flags` 低 5 位存 `T_*` 类型。类也是一个 `T_CLASS` 堆对象。
- **除了 `m_tbl`，类扩展里还有 `const_tbl`、`callable_m_tbl`、`cc_tbl`、`cvc_tbl`**：底层都围绕 `rb_id_table`（ID → VALUE 的开放寻址表），需要 GC 可见时套成 `rb_managed_id_table` / `rb_marked_id_table`；复杂 ivar 与通用映射则用 `st_table`（§七）。
- **类/模块/iclass 都有 `m_tbl`**（`ID → rb_method_entry_t*`），`callable_m_tbl` 和 `cc_tbl` 只是查找缓存；方法体在 `rb_method_definition_t` 里，可被多条 entry 共享（alias、可见性修改、模块方法补全）。
- **普通方法调用**：`CLASS_OF(recv)` → `rb_callable_method_entry(klass, mid)` → 先查 `cc_tbl` 快路径，miss 才进 `search_method0` 的 `for (klass; klass = RCLASS_SUPER(klass))` 循环；命中节点写入 `defined_class`。
- **`super` 不看接收者**：从当前栈帧保存的方法项 `me` 出发，`klass = RCLASS_SUPER(RCLASS_ORIGIN(me->defined_class))`，方法名用 `me->def->original_id`（所以 alias 后 super 仍找原名）。
- **`include` 插 iclass（共享模块的 `m_tbl`），`prepend` 先把类自己的 `m_tbl` 搬到 origin iclass 再插模块**——这就是 `origin` 与 `super` 各管一件事的原因：`super` 管往哪走，`origin` 管这个节点“算谁”。
- **变量各住一处**：实例变量 `@x` 在对象自己的 shape/fields；类实例变量 `@x` 在类的 `classext.fields_obj`；类变量 `@@x` 也在 `fields_obj` 但沿祖先链找目标；常量在 `const_tbl`；**类体里的临时变量是类体栈帧的局部变量**，不在类对象上，`def` 看不到，`define_method` 的块可以捕获它。

<details markdown="1">
<summary>English · TL;DR</summary>

Every class/module/iclass has an `m_tbl` (`ID → rb_method_entry_t*`); `rb_callable_method_entry_t` adds a `defined_class` for dispatch, while the body lives in a reference-counted `rb_method_definition_t` that can be shared across entries. Normal lookup starts at `CLASS_OF(recv)`, checks the per-class `cc_tbl` cache, then walks `RCLASS_SUPER` in `search_method0`. `super` starts from the current frame's method entry, uses `RCLASS_SUPER(RCLASS_ORIGIN(me->defined_class))` and `me->def->original_id`. `include` inserts an iclass sharing the module's `m_tbl`; `prepend` first moves the class's own table into an origin iclass. Instance variables live in the object's shape/fields, class instance variables and class variables in the class's `fields_obj`, constants in `const_tbl`, and class-body locals on the class-body VM frame — not on the class object.

</details>

## 零、从 C 看：什么是 Ruby 对象，为什么类也是对象

### 0.1 `VALUE` 不是指针：一个机器字，两种世界

C 扩展和 CRuby 内部传递的“Ruby 对象”统一是 `VALUE`；按平台可能是 `uintptr_t`、`unsigned long` 或 `unsigned LONG_LONG`，总之**和指针同宽的无符号整数**（`include/ruby/internal/value.h:40`、`:63`、`:102-121`），不能假设它是 `void *`。

在**最常见的 64 位 Linux**（x86_64 / aarch64，LP64）上，`sizeof(long) == sizeof(void *) == 8`，预处理器会走 `SIZEOF_LONG == SIZEOF_VOIDP` 这一支，于是 `VALUE` 被 typedef 成 `unsigned long`（`include/ruby/internal/value.h:102-110`）：**占 8 字节、64 位，也就是两个 32 位“字”（doubleword）**，不是 16 字节。`ID` 同样走这一支，`SIGNED_VALUE` 是 `long`（`include/ruby/internal/value.h:103-106`）；Windows 64 位（LLP64）的 `long` 只有 4 字节而指针是 8 字节，会落到 `unsigned LONG_LONG`（`include/ruby/internal/value.h:112-121`），32 位平台则是 4 字节。无论哪个平台，`sizeof(VALUE) == sizeof(void *)`，且它是无符号整数类型而非 `void *` 指针类型。

本机 x86_64 Linux 构建（同一 commit）直接编译打印的结果：

```text
sizeof(VALUE)=8 sizeof(unsigned long)=8 sizeof(void*)=8 sizeof(ID)=8 sizeof(SIGNED_VALUE)=8 SIZEOF_VALUE=8
```

一个 `VALUE` 只有两种可能：

1. **立即值 / 特殊常量（immediate / special const）**：值本身编码在 `VALUE` 的位里，堆上**没有**对象；
2. **堆对象（heap object）**：`VALUE` 是 GC 堆里一个对齐槽位的地址，槽位开头是 `struct RBasic`。

64 位开启 `USE_FLONUM` 时，低位编码大致是（`include/ruby/internal/special_consts.h:97-106`）：

```text
64-bit VALUE 的低位

  ...0000 0000   RUBY_Qfalse = 0x00   false
  ...0000 0100   RUBY_Qnil   = 0x04   nil
  ...0001 0100   RUBY_Qtrue  = 0x14   true
  ...0010 0100   RUBY_Qundef = 0x24   内部哨兵（Ruby 代码看不到）
  ...xxxx xxx1   FIXNUM_FLAG = 0x01   小整数：(n << 1) | 1
  ...xxxx xx10   FLONUM_FLAG = 0x02   浮点数立即值（USE_FLONUM）
  ...xxxx 1100   SYMBOL_FLAG = 0x0c   静态 symbol（低 8 位 == 0x0c）
  其余对齐地址   heap pointer ──► GC 槽位里的 RBasic（flags, klass, ...）
```

判定的全部代码就是几个位运算（`include/ruby/internal/special_consts.h:246-330`）：

```c
RB_FIXNUM_P(obj)      ((obj) & 0x01)
RB_IMMEDIATE_P(obj)   ((obj) & 0x07)              // USE_FLONUM 时 IMMEDIATE_MASK = 0x07
RB_SPECIAL_CONST_P(obj) ((obj) == Qfalse || RB_IMMEDIATE_P(obj))
RB_STATIC_SYM_P(obj)  ((obj & 0xff) == 0x0c)
RB_FLONUM_P(obj)      ((obj & 0x03) == 0x02)
```

注意 `Qfalse == 0`，所以 `RB_SPECIAL_CONST_P` 必须把 `Qfalse` 单独列进条件；而 `Qnil`、`Qtrue`、`Qundef` 通过 `IMMEDIATE_MASK` 命中。Ruby 的“真值”判断也直接来自位运算：`RB_TEST(obj)` 就是 `obj & ~RUBY_Qnil`——只有 `Qfalse` 和 `Qnil` 得到 0（`include/ruby/internal/special_consts.h:138-160`）。

因为立即值没有 `RBasic`，取类之前必须先分支：`rb_class_of` 对非特殊常量读 `RBASIC_CLASS(obj)`，对 `nil/true/false`、Fixnum、静态 symbol、flonum 直接返回对应的内建类（`include/ruby/internal/globals.h:173-203`）：

```c
static inline VALUE
rb_class_of(VALUE obj)
{
    if (! RB_SPECIAL_CONST_P(obj)) {
        return RBASIC_CLASS(obj);            // 读 RBasic.klass
    }
    else if (obj == RUBY_Qfalse) return rb_cFalseClass;
    else if (obj == RUBY_Qnil)   return rb_cNilClass;
    else if (obj == RUBY_Qtrue)  return rb_cTrueClass;
    else if (RB_FIXNUM_P(obj))   return rb_cInteger;
    else if (RB_STATIC_SYM_P(obj)) return rb_cSymbol;
    else if (RB_FLONUM_P(obj))   return rb_cFloat;
}
```

`nil/true/false` 的单例类也走同一张映射表（`class.c:2895-2904`），而不是在堆上分配单例类。

### 0.2 堆对象：`RBasic` 头 + 类型决定的身体

`VALUE` 指向堆对象时，槽位开头一定是 `struct RBasic`（`include/ruby/internal/core/rbasic.h:67-96`）：

```c
struct RBasic {
    VALUE flags;          // 低 5 位是 T_* 类型；高位在 64 位放 shape_id；中间是 FL_* 标志
    const VALUE klass;    // 这个对象的类；创建后通过 RBASIC_SET_CLASS 设置
#if RBASIC_SHAPE_ID_FIELD
    VALUE shape_id;       // 32 位平台单独存；64 位从 flags 高位读
#endif
};

RBASIC(obj)       // (struct RBasic *)(obj)
RBASIC_CLASS(obj) // RBASIC(obj)->klass；调用方必须保证 !RB_SPECIAL_CONST_P(obj)
```

槽位大小按 GC 的 size class 取整（64 位是 32/40/64/80/96/128/160/…，`gc/default/default.c:247-251`），对象需要 `sizeof(RBasic) + capacity * 8` 字节，所以 `Object.new` 用 32 字节槽、内嵌 2 个字段（`shape.h:356-364`、`internal/object.h:83-90`）。`gc/default/default.c:1035` 的 `RVALUE_SLOT_SIZE`（`RBasic` + 3 个 `VALUE` = 40）只是默认 RVALUE 尺寸，不是最小槽位。`RBasic.flags` 的位布局是**示意图**（具体翻位见 `include/ruby/internal/fl_type.h:141-147`、`shape.h:154-164`）：

```text
一个堆槽位（按 VALUE 对齐）

  offset 0   VALUE flags
               ┌──────────────────────────────┬──────────────┬──────────────┐
               │ shape_id（64 位放 flags 高位）│ FL_* 标志位  │ T_* 低 5 位  │
               └──────────────────────────────┴──────────────┴──────────────┘
  offset 8   VALUE klass ───────────────► 类对象 / 单例类 /（部分内部对象为 0）
  offset 16  ... 类型专属的 body ...

  RObject (T_OBJECT) : RBasic + shape/fields（实例变量；无 object_id 字段）
  RString (T_STRING) : RBasic + 字符串数据（内嵌 / 堆上）
  RArray  (T_ARRAY)  : RBasic + 数组元素
  RClass  (T_CLASS)  : RBasic + object_id + rb_classext_t（super/m_tbl/fields_obj/...）
  T_MODULE           : 同 RClass 布局，但 flags 的类型是 T_MODULE
  T_IMEMO            : RBasic + imemo_type 专属 body（env/ment/iseq/fields/...）
```

`RClass` 和 `rb_classext_t` 是**相邻分配**的：`struct RClass_and_rb_classext_t { struct RClass rclass; rb_classext_t classext; }`（`internal/class.h:99-102`），`class_alloc0` 分配的就是这个整体（`class.c:586-604`）——这就是上一节 `RClass` 只有 `RBasic + object_id`、字段却在 `RCLASS_EXT(c)` 里的原因。`RBasic.klass` 的类型也是 `VALUE`，所以“对象有类”这条边本身也是 `VALUE → VALUE`，没有第二套指针类型。

C 里的类型问法有三档（`include/ruby/internal/value_type.h:111-146`、`:181-193`、`:224-252`、`:325-383`）：

| C 接口 | 接受特殊常量？ | 做什么 |
| --- | --- | --- |
| `RB_TYPE_P(obj, T_STRING)` | 是 | 常量分支先处理 `nil/true/false/Fixnum/Symbol/Float`，其余读 `flags & RUBY_T_MASK` |
| `rb_type(obj)` / `TYPE(obj)` | 是 | 特殊常量先映射成 `RUBY_T_NIL` 等，否则取 `RB_BUILTIN_TYPE(obj)` |
| `RB_BUILTIN_TYPE(obj)` | **否**（断言 `!RB_SPECIAL_CONST_P`） | 直接读 `RBASIC(obj)->flags & RUBY_T_MASK`（`0x1f`） |

`T_*` 类型值分布在 `flags` 低 5 位（`include/ruby/internal/value_type.h:113-146`）；`T_IMEMO` 的子类型由 `imemo_type` 区分（`internal/imemo.h:32-49`）：`T_OBJECT = 0x01`、`T_CLASS = 0x02`、`T_MODULE = 0x03`、`T_STRING = 0x05`、`T_ARRAY = 0x07`、`T_IMEMO = 0x1a`、`T_ICLASS = 0x1c`……类对象不是一种“特殊的 C 对象”：它和字符串、数组一样，是一个 `VALUE` 指向的堆槽位，只是 `flags` 低位的类型是 `T_CLASS`/`T_MODULE`，且类专属身体是 `RClass`。

### 0.3 类本身也是对象：从 `Class` 的启动代码看

“类也是对象”在 C 里的含义很具体：

- `rb_cBasicObject`、`rb_cObject`、`rb_cModule`、`rb_cClass` 都是普通 `VALUE`；`Init_class_hierarchy` 用 `boot_defclass` 逐个分配 `T_CLASS` 槽位（`class.c:1452-1484`）：

```c
rb_cBasicObject = boot_defclass("BasicObject", 0);
rb_cObject      = boot_defclass("Object", rb_cBasicObject);
rb_cModule      = boot_defclass("Module", rb_cObject);
rb_cClass       = boot_defclass("Class", rb_cModule);
...
RBASIC_SET_CLASS(rb_cClass,   rb_cClass);    // Class 的类是 Class
RBASIC_SET_CLASS(rb_cModule,  rb_cClass);    // Module 的类是 Class
RBASIC_SET_CLASS(rb_cObject,  rb_cClass);    // Object 的类是 Class
RBASIC_SET_CLASS(rb_cBasicObject, rb_cClass);
```

- 所以 `Class` 自己也是 `T_CLASS` 堆对象，它的 `RBasic.klass` 指向自己；`rb_cObject`、`rb_cModule` 的 `klass` 指向 `rb_cClass`。这条自指链让“类的类还是类”在 C 里闭合，不需要任何特殊类型。
- 用 `class Foo` 新建类时，`rb_define_class_id` 先 `rb_class_new(super)` 分配 `RClass`，再调用 `rb_make_metaclass`（`class.c:1509-1518`）为它建立单例类（metaclass）；`Foo` 的 `RBasic.klass` 变成了 `#<Class:Foo>`（`T_CLASS` + `FL_SINGLETON`，`internal/class.h:512-516`），而不是直接指向 `rb_cClass`。
- Ruby 层面看到 `Foo.class == Class`，是因为 `rb_obj_class` 不是直接返回 `RBasic.klass`，而是经过 `class_real` 跳过 `FL_SINGLETON` 与 `T_ICLASS` 壳（`object.c:247-290`）：

```text
Foo (T_CLASS, VALUE)              # 一个堆对象，RBasic.flags 是 T_CLASS
  ├─ RBasic.flags  ──► T_CLASS | FL_SINGLETON=0
  ├─ RBasic.klass ──► #<Class:Foo> (T_CLASS, FL_SINGLETON=1)
  │                      ├─ RBasic.klass ──► #<Class:#<Class:Foo>> (懒创建)
  │                      ├─ attached_object ──► Foo
  │                      └─ m_tbl ──► Foo 的类方法
  └─ rb_classext_t (紧挨着对象体) ──► super / m_tbl / fields_obj / const_tbl / origin_

rb_obj_class(Foo) ──► class_real(CLASS_OF(Foo)) ──► 跳过单例类/iclass ──► rb_cClass
```

这也解释了 C 里三个容易踩的点：

1. **`CLASS_OF(obj)` 不等于 `rb_obj_class(obj)`**：前者是 `rb_class_of` 的原始映射，对象有单例类时直接给它单例类（方法查找也从这里开始）；后者是 Ruby 语义的 `.class`，会经 `class_real` 剥掉单例类和 iclass。
2. **`RBasic.klass` 是 `const VALUE`**：类身份在对象生命周期里视为常量；唯一会把它指向新节点的是单例类的懒创建——`make_singleton_class` 调用 `rb_singleton_class_attached` 并把对象的 `RBasic.klass` 改为新建的 metaclass（`class.c:1337-1364`），之后就固定下来。
3. **`T_ICLASS` 也是堆上的 `RClass` 式节点**：它只是 `flags` 的类型为 `T_ICLASS`、`RBASIC(iclass)->klass` 指向被代理模块、`m_tbl` 共享模块方法表的隐藏类；`ancestors` 不直接显示它，`class_real` 也会跳过它。

## 一、先看总图：对象、类、模块、单例类、方法表

先把后面所有细节压缩成一张指针图。以这段 Ruby 为例：

```ruby
module Inc; def who = [:inc, super]; end
module Pre; def who = [:pre, super]; end
module Ext; def ext_m = :ext; end

class Parent
  def who = [:parent]
  def self.k = :parent_k
end

class Child < Parent
  include Inc
  prepend Pre
  def who = [:child, super]
  def self.k = [:child_k, super]
end

obj = Child.new
obj.extend(Ext)
```

运行结果（`./ruby`，CRuby 4.1.0dev）：

```console
$ ./ruby probe.rb
[Pre, Child, Inc, Parent, Object]
[#<Class:#<Child:0x...>>, Ext, Pre, Child, Inc]
[:pre, [:child, [:inc, [:parent]]]]
[:child_k, :parent_k]
Pre
#<Class:Child>
Ext
```

内存里的指针关系是：

```text
                          ┌──────────────────────────────────────────────┐
                          │ Child (RClass, 类对象, FL_SINGLETON=0)       │
                          │  RBasic.klass ──────────────► #<Class:Child> │
                          │  classext:                                    │
                          │    super ──► iclass(Pre) ──► origin(Child)    │
                          │                              ──► iclass(Inc)│
                          │                              ──► Parent      │
                          │    m_tbl ──► (prepend 后为空壳)              │
                          │    origin_ ──► origin(Child) 的 m_tbl        │
                          │    fields_obj ──► Child 的 @类实例变量/@@     │
                          │    const_tbl ──► Child 的常量                 │
                          └───────────────┬──────────────────────────────┘
                                          │ RBasic.klass
                                          ▼
                          ┌──────────────────────────────────────────────┐
                          │ #<Class:Child> (T_CLASS, FL_SINGLETON=1)     │
                          │  attached_object ───────────► Child          │
                          │  super ──────────────────────► #<Class:Parent>│
                          │  m_tbl ──────────────────────► Child 的类方法 │
                          │  fields_obj ─────────────────► class << Child │
                          │  const_tbl ──────────────────► 单例类的常量   │
                          └──────────────────────────────────────────────┘

obj = Child.new (RObject)
  RBasic.klass ──► #<Class:#<Child:...>> (为 extend Ext 建的单例类)
                       ├─ super ──► Child
                       └─ m_tbl / iclass(Ext) ──► ext_m
  shape_id + fields ──► obj 自己的实例变量（@x）

Child.new 没有 @x 时，RBasic.klass 直接指向 Child；
只有在 def obj.foo / obj.extend(Ext) / obj.singleton_class 之后才分配上面那层单例类。
```

几个容易看错的点：

1. **类本身也是对象**：`Child` 的 `RBasic.klass` 是 `#<Class:Child>`，所以“类方法”实际是单例类的实例方法。
2. **include 的模块不复制方法**：链上是 `T_ICLASS` 节点，它的 `m_tbl` 直接指向模块的 `m_tbl`（`class.c:1696-1722`）。
3. **prepend 的类会多出一个“空壳 + origin”**：`Child` 的入口节点 `m_tbl` 被清空，原来的方法表搬到 `origin` 节点，链变成 `Child → iclass(Pre) → origin(Child) → iclass(Inc) → Parent`。`ancestors` 会把 `origin(Child)` 显示成 `Child`，所以看见的是 `[Pre, Child, Inc, Parent,...]`（`class.c:2149-2168` 的过滤逻辑）。

对应 `rb_classext_t` 的定义（`internal/class.h:39-56`）：

```c
struct rb_classext_struct {
    const rb_box_t *box;
    VALUE super;                    // 祖先链的下一个节点
    VALUE fields_obj;               // 类对象的 @ivar / @@cvar 字段
    struct rb_id_table *m_tbl;      // ID → rb_method_entry_t*
    struct rb_id_table *const_tbl;
    struct rb_id_table *callable_m_tbl;
    VALUE cc_tbl;                   // 方法查找缓存：ID → { cme, [cc...] }
    VALUE cvc_tbl;                  // class variable 查找缓存
    ...
    const VALUE origin_;            // 被 prepend 时的原始方法表节点
    const VALUE refined_class;
    union {
        struct { ... } class;
        struct { VALUE attached_object; VALUE reserved; } singleton_class;
        struct { const VALUE includer; VALUE refinement_iclasses; } iclass;
    } as;
};
```

`RCLASS_SUPER`、`RCLASS_M_TBL`、`RCLASS_ORIGIN` 都只是从 `rb_classext_t` 取字段的宏（`internal/class.h:203-213`）。

## 二、方法存在哪：方法表、方法项、方法体是三层

### 2.1 `m_tbl` 是哈希表，不是方法对象数组

每个类/模块/iclass 的 `m_tbl` 是一张 `rb_id_table`，键是方法名（`ID`），值是 `rb_method_entry_t *`：

```text
Child.m_tbl (rb_id_table)
  :who   ──► rb_method_entry_t* ──► { flags, defined_class, def*, called_id, owner }
  :hello ──► rb_method_entry_t* ──► { ... }
```

`lookup_method_table` 只做一次表查询（`vm_method.c:1373-1384`）：

```c
static inline rb_method_entry_t *
lookup_method_table(VALUE klass, ID id)
{
    st_data_t body;
    struct rb_id_table *m_tbl = RCLASS_M_TBL(klass);
    if (rb_id_table_lookup(m_tbl, id, &body)) return (rb_method_entry_t *)body;
    return 0;
}
```

注意方法表存的是 **entry 指针**，不是 `rb_method_definition_t`。同一条方法体可以被多条 entry 指向：`alias`、只改可见性的 `private :m`、从模块补全 `defined_class` 的 callable entry 都是这样。

### 2.2 方法项 `rb_method_entry_t` 与方法体 `rb_method_definition_t`

`method.h:55-69` 定义了两份布局完全相同的 entry：

```c
typedef struct rb_method_entry_struct {
    VALUE flags;                       // 可见性在 IMEMO_FL_USER0|USER1，另有 basic/cached/invalidated 等位
    VALUE defined_class;               // 找到这条方法时所在的节点（T_CLASS / T_ICLASS）
    struct rb_method_definition_struct * const def; // 共享的方法体
    ID called_id;                      // 调用名（alias 时与 original_id 可不同）
    VALUE owner;                       // 方法所属的类/模块
} rb_method_entry_t;

typedef struct rb_callable_method_entry_struct { // 同布局，供调用路径做缓存
    VALUE flags;
    const VALUE defined_class;
    struct rb_method_definition_struct * const def;
    ID called_id;
    const VALUE owner;
} rb_callable_method_entry_t;
```

可见性不是方法体的属性，而是 entry 的 `flags` 的两个位（`method.h:71-77` 的 `METHOD_ENTRY_VISI` 读 `IMEMO_FL_USER0|USER1`）；所以 `private :foo` 不需要重编译方法体，只要改 entry 位。

方法体 `rb_method_definition_t` 在 `method.h:187-210`：

```c
struct rb_method_definition_struct {
    BITFIELD(rb_method_type_t, type, VM_METHOD_TYPE_MINIMUM_BITS); // ISEQ/CFUNC/IVAR/...
    unsigned int iseq_overload: 1;
    unsigned int no_redef_warning: 1;
    unsigned int aliased : 1;
    unsigned int uncached : 1;
    rb_atomic_t reference_count;        // 几条 entry 共享它
    union {
        rb_method_iseq_t iseq;          // { iseqptr, cref }
        rb_method_cfunc_t cfunc;        // { func, invoker, argc }
        rb_method_attr_t attr;          // attr_reader/writer: { id, location }
        rb_method_alias_t alias;        // { original_me }
        rb_method_refined_t refined;    // { orig_me }
        rb_method_bmethod_t bmethod;    // { proc, ... }
        rb_method_optimized_t optimized;
    } body;
    ID original_id;                     // super 用的“原始名字”
    VALUE original_module;
    uintptr_t method_serial;
    const rb_box_t *box;
};
```

`type` 枚举在 `method.h:117-132`：`ISEQ`（Ruby 方法）、`CFUNC`（C 函数）、`ATTRSET`、`IVAR`（attr_reader 的 getter）、`BMETHOD`（define_method 的 proc）、`ZSUPER`（`def m; super; end` 的占位）、`ALIAS`、`UNDEF`、`MISSING`、`REFINED` 等。一条 `attr_reader :x` 不需要一段 ISeq，它只是 `VM_METHOD_TYPE_IVAR` 的方法体，调用时直接按 ivar id 读字段。

一个实例方法、一个 alias、一个私有化后的同名入口，在内存里的形状：

```text
foo.m_tbl[:name] ──► entry A ──┐
                               ├─ def ══► rb_method_definition_t (type=ISEQ, reference_count=3)
bar.m_tbl[:alias] ─► entry B ──┤          ├─ original_id = :name
                               │          └─ body.iseq ──► rb_iseq_t (bytecode)
Child.m_tbl[:name] ► entry C ──┘
     ▲
     └─ 只是 flags/owner/defined_class 不同；把 entry A 的可见性改成 private 不影响 B/C 的方法体
```

### 2.3 `def` 到最后一步：入口函数和插入位置

Ruby 的 `def` 编译成 `definemethod` / `definesmethod`，最后都到 `vm_define_method`，再调用 `rb_add_method_iseq`（`vm_method.c:1796-1807`）→ `rb_add_method`（`vm_method.c:1776-1793`）→ `rb_method_entry_make`（`vm_method.c:1492-1625`）：

```text
def foo; ...; end
  └─ vm_define_method
       └─ rb_add_method_iseq(klass, mid, iseq, cref, visi)   vm_method.c:1796
            └─ rb_add_method(klass, mid, VM_METHOD_TYPE_ISEQ, ...) vm_method.c:1777
                 └─ rb_method_entry_make(...)
                      ├─ klass = RCLASS_ORIGIN(klass)           vm_method.c:1533
                      │    （prepend 过的类，方法真正写进 origin 节点）
                      ├─ mtbl = RCLASS_WRITABLE_M_TBL(klass)    vm_method.c:1538
                      ├─ rb_method_entry_create(...)            vm_method.c:1269
                      ├─ rb_method_definition_create(...)       vm_method.c:1221
                      ├─ rb_method_definition_set(me, def, ...) vm_method.c:1086
                      └─ rb_method_table_insert(klass, mtbl, mid, me) vm_method.c:877 → 1622
```

`rb_method_entry_alloc` 在 `vm_method.c:1233-1250` 用 `SHAREABLE_IMEMO_NEW(..., imemo_ment, ...)` 分配 entry，`rb_method_definition_create` 在 `vm_method.c:1221-1230` 用 `ZALLOC` 分配定义，并把 `reference_count` 置初值；`rb_add_method` 入口创建 def 后，`rb_method_definition_set` 里调 `method_definition_addref`（`vm_method.c:1066-1077`）增引用，所以两条 entry 可以指向同一份 def。重定义同名方法时，`rb_method_entry_make` 比较旧 def 并发出 redefined 警告（`vm_method.c:1540-1590`，整体 `:1492-1625`），再建新 entry 覆盖 `m_tbl` 槽位；旧 def 的引用计数减到 0 才 `SIZED_FREE`（`vm_method.c:947-970`）。

插入 `m_tbl` 时若目标是共享方法表的 iclass，`rb_method_table_insert0` 会沿 `RBASIC(table_owner)->klass` 找到真实模块做写屏障（`vm_method.c:876-894`）。

### 2.4 查找缓存：`callable_m_tbl`、`cc_tbl` 和 inline cache

`m_tbl` 是“定义表”，不是“调用表”。为了让每次调用不重复走祖先链，每个类还有两类缓存：

| 缓存 | 位置 | 内容 | 谁用 |
| --- | --- | --- | --- |
| `callable_m_tbl` | `rb_classext_t.callable_m_tbl` | 模块方法的 callable entry 补全结果（`defined_class` 从 0 补成 iclass） | `prepare_callable_method_entry`（`vm_method.c:1944-1991`） |
| `cc_tbl` | `rb_classext_t.cc_tbl` | `ID → { cme, [callcache...] }`：该名字的 callable entry + 各调用点的 inline cache | `cached_callable_method_entry`（`vm_method.c:2029-2056`）、`vm_populate_cc`（`vm_insnhelper.c:2096-2150`） |
| negative cme | VM 全局 `negative_cme_table` | “这个方法不存在”的哨兵 entry | `negative_cme`（`vm_method.c:2090-2107`） |

`cache_callable_method_entry`（`vm_method.c:2058-2088`）在多 Ractor 下复制 `cc_tbl`，单 Ractor 直接插入 `vm_ccs_create` 生成 `rb_class_cc_entries`；`METHOD_ENTRY_CACHED_SET` 把 entry 标为已缓存。方法重定义/删除/`include`/`prepend` 会让相关 `cc_tbl` 失效并递增全局 cvar/inline cache 状态（`rb_clear_method_cache` 的调用点在 `rb_method_entry_make` `vm_method.c:1599` 和 `do_include_modules_at` `class.c:1865-1879`）。

## 三、方法查找路径：从 `obj.foo` 到 `defined_class`

### 3.1 调用与查找的完整路径

普通调用（不是 `super`）的入口是 `vm_search_method`（`vm_insnhelper.c:2393-2401`）和 `rb_callable_method_entry`（`vm_method.c:2188-2191`）；它拆成“快路径命中缓存、慢路径走表”：

```text
obj.foo(args)
  │
  ├─ VM 指令 send / opt_send_without_block
  │    cd->ci: mid=:foo, argc...
  │    cd->cc: rb_callcache（调用点内联缓存）
  │
  ├─ vm_search_method(cfp, cd, recv)                  vm_insnhelper.c:2393
  │    klass = CLASS_OF(recv)
  │      ├─ 对象有单例类 → obj 的 RBasic.klass 就是单例类
  │      └─ 否则 → obj 的类（如 Child）
  │    cc = vm_search_method_fastpath(...)            vm_insnhelper.c:2382
  │      ├─ cc 命中（vm_cc_hit_p：klass / ci 对得上且未失效）→ 直接取 vm_cc_cme(cc)
  │      └─ miss → vm_search_method_slowpath0
  │
  ├─ rb_callable_method_entry(klass, mid)              vm_method.c:2188
  │    └─ callable_method_entry_or_negative             vm_method.c:2110
  │         ├─ 无锁读 klass->cc_tbl[mid]                vm_method.c:2128-2143
  │         │    └─ 命中且 entry 未失效 → 返回现有 cme（并写 defined_class）
  │         └─ 慢路径拿 VM 锁
  │              ├─ cached_callable_method_entry         vm_method.c:2029
  │              └─ 仍 miss：
  │                   search_method(klass, mid, &defined_class) vm_method.c:1891
  │                     └─ for (; klass; klass = RCLASS_SUPER(klass))
  │                          lookup_method_table(klass, mid)    vm_method.c:1373
  │                          └─ rb_id_table_lookup(RCLASS_M_TBL(klass), mid)
  │                     ├─ 命中 → defined_class = 停下的节点
  │                     ├─ 命中模块方法（entry->defined_class == 0）
  │                     │    → prepare_callable_method_entry 补出 iclass
  │                     └─ 未命中 → negative_cme(mid)
  │                   cache_callable_method_entry(...)        vm_method.c:2059
  │
  ├─ 可见性/调用范围检查：rb_method_call_status(ec, cme, scope, self)  vm_eval.c:863-895
  │    ├─ private + 显式接收者 → MISSING_PRIVATE → method_missing
  │    ├─ protected + 显式接收者 → 检查 self 是否 kind_of? owner（再查）
  │    └─ 未定义 → method_missing
  │
  └─ vm_call_general / vm_call_iseq_setup ...
       └─ 按 cme->def->type 分派：ISEQ 建栈帧，CFUNC 调 C 函数，
          IVAR/ATTRSET 直接读写字段，BMETHOD 调 proc...
```

可见性检查在 `rb_method_call_status`（`vm_eval.c:863-895`）：private/protected 在显式接收者调用时转成 `MISSING_PRIVATE` / `MISSING_PROTECTED`（protected 还要 `rb_obj_is_kind_of` 检查接收者与 owner），未定义则转 `method_missing`。

### 3.2 `search_method0` 只看两件事：表里有没有、super 往哪走

核心循环只有一句 `for`（`vm_method.c:1891-1917`）：

```c
static inline rb_method_entry_t*
search_method0(VALUE klass, ID id, VALUE *defined_class_ptr, bool skip_refined)
{
    rb_method_entry_t *me = NULL;

    for (; klass; klass = RCLASS_SUPER(klass)) {
        if ((me = lookup_method_table(klass, id)) != 0) {
            if (!skip_refined || me->def->type != VM_METHOD_TYPE_REFINED ||
                    me->def->body.refined.orig_me) {
                break;
            }
        }
    }
    if (defined_class_ptr) *defined_class_ptr = klass;
    return me;
}
```

注意三点：

1. **`klass` 的起点是 `CLASS_OF(recv)`**，不是 `rb_obj_class(recv)`：如果对象有单例类，起点就是那个单例类。`CLASS_OF` 直接取 `RBASIC(obj)->klass`（`vm_insnhelper.c:2395`）。
2. **`defined_class` 是“命中时停下的节点”**：如果命中一个模块的 iclass，`defined_class` 就是这个 iclass（不是模块对象本身）；模块方法的 entry 在定义时 `defined_class` 被 `filter_defined_class` 置为 0（`vm_method.c:1252-1265`），查找后由 `prepare_callable_method_entry` 补成实际 iclass（`vm_method.c:1944-1991`），这样调用栈和 `method(:foo).owner` 才能拿到正确的 `owner` / `defined_class`。
3. **`RCLASS_SUPER` 链是混合链**：`T_CLASS` 与 `T_ICLASS` 交替出现；`RCLASS_SUPER` 只负责“下一个节点”，而 `RCLASS_ORIGIN` 负责“这个节点代表谁”。

### 3.3 include / prepend 在链上留下的具体形状

`rb_include_class_new`（`class.c:1696-1722`）为被包含的模块造一张 `T_ICLASS`：

```c
VALUE
rb_include_class_new(VALUE module, VALUE super)
{
    VALUE klass = class_alloc(T_ICLASS, rb_cClass);
    RCLASS_SET_M_TBL(klass, RCLASS_WRITABLE_M_TBL(module)); // 共享模块 m_tbl，不复制
    RCLASS_SET_ORIGIN(klass, klass);
    ...
    RCLASS_SET_CVC_TBL(klass, RCLASS_WRITABLE_CVC_TBL(module));
    class_associate_super(klass, super, true);
    RBASIC_SET_CLASS(klass, module); // RBASIC(iclass)->klass 指向模块
    return (VALUE)klass;
}
```

`do_include_modules_at`（`class.c:1820-1919`）把它插进链；`prepend` 的入口 `rb_prepend_module` 在 `class.c:1996-2011`，先 `ensure_origin`（`class.c:1969-1994`）再插模块：

```text
class Child < Parent; include Inc; prepend Pre; end

prepend 之前：
  Child ──super──► iclass(Inc) ──super──► Parent
    └ m_tbl = Child 自己定义的方法

ensure_origin(Child)：
  ① O = class_alloc(T_ICLASS, Child)
  ② O.m_tbl     = Child.m_tbl          // 把 Child 原来的方法表搬过去
  ③ O.super     = iclass(Inc)
  ④ Child.super = O
  ⑤ Child.origin_ = O
  ⑥ Child.m_tbl = 新建空表

插 iclass(Pre)（do_include_modules_at）：
  Child ──super──► iclass(Pre) ──super──► O(origin=Child) ──super──► iclass(Inc) ──super──► Parent
    m_tbl=空       m_tbl=Pre.m_tbl        m_tbl=Child 原方法表        m_tbl=Inc.m_tbl
    origin=O       origin=自己
```

于是：

| 表达式 | 结果 | 原因 |
| --- | --- | --- |
| `Child.ancestors` | `[Pre, Child, Inc, Parent, ...]` | `rb_mod_ancestors` 跳过 `p != RCLASS_ORIGIN(p)` 的壳节点，并把 iclass 显示成 `RBASIC(iclass)->klass`（`class.c:2149-2168`） |
| `Child.new.method(:who).owner` | `Pre` | 第一个命中的是 `iclass(Pre)`，方法 entry 的 `owner` 是模块 Pre |
| `Pre#who` 的 `super` | 进 `Child` 原始 `who` | `vm_search_normal_superclass(me->defined_class)`：`RCLASS_ORIGIN(iclass(Pre))` 是它自己，`RCLASS_SUPER` 是 `O` |
| `Child` 原始 `who` 的 `super` | 进 `Inc#who`，再进 `Parent#who` | origin 节点的 `super` 是下一个 iclass/父类 |

## 四、`super`：从当前方法项出发，而不是从接收者重查

`super` 是 Ruby 里最容易被误解成“重新从 receiver 的类找同名方法”的语法。实际实现是：**当前帧里保存着被调用的那一条方法项 `me`，从 `me` 所属节点的下一格继续找**。

### 4.1 帧里怎么找到 `me`

每个 Ruby 方法调用的栈帧是 `rb_control_frame_t`（`vm_core.h:956-967`），其中的 `ep` 指向环境数据。`ep[-2]` 是 `VM_ENV_DATA_INDEX_ME_CREF`（`vm_core.h:1529-1534`），普通方法帧里存的是 `rb_callable_method_entry_t *`：

```text
rb_control_frame_t (当前帧)
  ├─ pc        → 当前字节码位置
  ├─ sp        → 操作数栈顶
  ├─ _iseq     → 当前 ISeq（local_table、bytecode）
  ├─ self      → 接收者
  ├─ ep        → 环境指针
  │
  └─ ep 指向的 VM stack 区域：
       高地址
         ...
       ep[ 1]  env      (imemo_env / Qundef，逃逸环境用)
       ep[ 0]  flags    (VM_ENV_FLAG_LOCAL / ESCAPED / ...)
       ep[-1]  specval  (prev_ep 或 special value)
       ep[-2]  me/cref  (当前方法的 rb_callable_method_entry_t*)
       ep[-3]  local_0  ◄── 第一个局部变量 (或参数)
       ep[-4]  local_1
       低地址 ...
```

`rb_vm_frame_method_entry(cfp)`（`vm_insnhelper.c:816-828`）从 `ep[-2]` 取 `me`；如果当前帧是 block 帧，会沿 `VM_ENV_PREV_EP` 往前找到定义该 block 的方法帧。`ep[-2]` 也可能存 `cref`（类体/顶层帧没有方法项），`check_method_entry` 用 `imemo_type` 区分。

### 4.2 `super` 的 C 路径

`vm_search_normal_superclass` 的规则就在 `vm_insnhelper.c:5199-5213`：先 `RCLASS_ORIGIN(defined_class)` 再取 `RCLASS_SUPER`（refinement iclass 另有分支）。指令 `invokesuper` 到 `rb_vm_invokesuper`（`vm_insnhelper.c:6442-6465`），再调 `vm_search_super_method`（`vm_insnhelper.c:5231-5324`）：

```text
super(args)
  ├─ insns.def: invokesuper
  ├─ rb_vm_invokesuper(ec, cfp, cd, blockiseq)        vm_insnhelper.c:6442
  │    └─ vm_sendish(..., mexp_search_super)
  │         └─ vm_search_super_method(cfp, cd, recv)  vm_insnhelper.c:5231
  │              ├─ me = rb_vm_frame_method_entry(cfp)       vm_insnhelper.c:816
  │              ├─ mid = me->def->original_id               vm_insnhelper.c:5264
  │              ├─ 当前类检查：recv 与 defined_class 的 kind_of 关系
  │              │
  │              ├─ klass = vm_search_normal_superclass(me->defined_class)  vm_insnhelper.c:5199
  │              │    ├─ 若 defined_class 是 refinement iclass：特殊处理
  │              │    └─ 否则：klass = RCLASS_ORIGIN(defined_class)
  │              │                return RCLASS_SUPER(klass)
  │              │
  │              ├─ cc = vm_search_method_fastpath(cfp, cd, klass)
  │              │    （从 klass 这一格开始，按普通查找找同名 mid）
  │              └─ 建 vm_cc_new(klass, cme, vm_call_super_method, cc_type_super)
  │
  └─ 找到 cme → vm_call_super_method → vm_call_method 按正常方法调用
     （没找到 → vm_call_method_missing）
```

C API 的 `super`（比如 `rb_call_super`）走另一条更直接的函数 `vm_call_super`（`vm_eval.c:332-354`），逻辑一模一样：

```c
klass = RCLASS_ORIGIN(me->defined_class);
klass = RCLASS_SUPER(klass);
id = me->def->original_id;
me = rb_callable_method_entry(klass, id);
if (!me) return method_missing(ec, recv, id, argc, argv, MISSING_SUPER, kw_splat);
return rb_vm_call_kw(ec, recv, id, argc, argv, me, kw_splat);
```

两个细节：

- **`original_id` 而不是 `called_id`**：`alias new_name old_name` 后，在 `new_name` 里写 `super`，找的是 `old_name` 之后的下一个实现（`me->def->original_id` 指向原始方法名）。
- **`RCLASS_ORIGIN` 必须先剥掉 prepend 壳**：如果当前方法定义在 `Child` 的 origin 节点上（`me->defined_class` 是 shell `Child`），`RCLASS_ORIGIN(Child)` 是 `O`，`O.super` 才是 `Inc`；如果直接取 `Child.super`，会错误地回到 prepend 的模块 `Pre`，造成循环。

用上面的 probe 看 `super` 的顺序：

```text
obj.who
  Pre#who        [:pre, super]      → 从 iclass(Pre) 的下一格 origin(Child)
    Child#who    [:child, super]    → 从 origin(Child) 的下一格 iclass(Inc)
      Inc#who    [:inc, super]      → 从 iclass(Inc) 的下一格 Parent
        Parent#who [:parent]
  => [:pre, [:child, [:inc, [:parent]]]]

Child.k
  #<Class:Child>#k  [:child_k, super]
    #<Class:Parent>#k  :parent_k
  => [:child_k, :parent_k]
```

类方法的 `super` 同样从 `me->defined_class`（这里是 `#<Class:Child>` 的 iclass/origin）沿单例类链往后走，所以会落到父类的单例类（`#<Class:Parent>`）上。

## 五、变量都住在哪：栈帧、对象字段、类扩展字段

先给一张总的内存地图，后面逐项拆：

```text
┌───────────────────────── 每个线程/执行上下文的一侧 ─────────────────────────┐
│ rb_execution_context_t (ec, vm_core.h:1090)                              │
│   vm_stack ─────────► 一段 VALUE 数组（当前 fiber/线程的 VM 栈）          │
│   cfp      ─────────► rb_control_frame_t 链（当前帧在最上面）             │
│                          │                                                │
│                          ▼                                                │
│   栈帧 #0 (类体 Body)                 栈帧 #1 (方法 Body#m)               │
│   ┌──────────────────────┐            ┌──────────────────────┐            │
│   │ self = Body          │            │ self = b             │            │
│   │ ep ──► ep[ 1] env    │            │ ep ──► ep[ 1] env    │            │
│   │       ep[ 0] flags   │            │       ep[ 0] flags   │            │
│   │       ep[-1] specval │            │       ep[-1] specval │            │
│   │       ep[-2] cref    │            │       ep[-2] me      │            │
│   │       ep[-3] body_temp  │          │       ep[-3] method_local │        │
│   │       ep[-4] tmp2    │            └──────────────────────┘            │
│   └──────────────────────┘                                                │
│        │ 被 define_method 块捕获 → 复制/逃逸到堆上的 imemo_env (rb_env_t) │
└───────────────────────────────────────────────────────────────────────────┘

┌───────────────────────────── GC 堆（对象） ────────────────────────────────┐
│ 实例 b (RObject)                                                          │
│   RBasic.klass ──► Body                                                  │
│   shape_id ──► shape(@inst → index 0)                                    │
│   fields ──► [ @inst 的值 ]   （内联在 RObject.as.ary，太大则 as.extended）│
│                                                                           │
│ 类对象 Body (RClass + rb_classext_t)                                      │
│   m_tbl    ──► {:m => entry, :dm => entry}                                │
│   fields_obj ──► imemo_fields：@c_ivar（类实例变量）与 @@c_var（类变量）  │
│   const_tbl  ──► {:BODY_CONST => ...}                                     │
│   super      ──► Object                                                   │
│   RBasic.klass ──► #<Class:Body>（类对象自己的单例类）                    │
│                                                                           │
│ #<Class:Body> (T_CLASS, FL_SINGLETON=1)                                   │
│   attached_object ──► Body                                                │
│   fields_obj ──► class << Body 里的 @x                                    │
│                                                                           │
│ 块逃逸环境 (imemo_env: rb_env_t)                                          │
│   flags, iseq ──► Body 类体的 ISeq, ep/env/env_size                       │
│   env ──► [ body_temp ]   ← define_method 的 proc 持有它，类体帧结束后仍在│
└───────────────────────────────────────────────────────────────────────────┘
```

局部变量落在 `ep[-3]` 以下：**最后声明的那一个贴着 `ep[-3]`，第一个在最低地址**，所以同一帧有 n 个局部变量时它们占 `ep[-(n+2)] … ep[-3]`（细节与 `getlocal` 操作数的换算见 ep 篇）。

图里每个方块都单独展开成了一篇（同一 commit `e83592ba14`）：

| 图上的方块 | 展开在哪 |
| --- | --- |
| `rb_execution_context_t` / `vm_stack` / `cfp` 链 | [执行上下文 ec 与帧链 cfp](/posts/cruby-execution-context-frames/) |
| 每帧的 `ep[1] … ep[-3]` 各是什么 | [环境指针 ep 解剖](/posts/cruby-ep-environment-pointer/) |
| 实例 `b` 的 `shape_id` / `fields` | [实例变量存在哪：shape 与 imemo_fields](/posts/cruby-ivar-shape-fields/) |
| 类对象 `Body` / `#<Class:Body>` | [类对象结构：RClass 与 rb_classext_t](/posts/cruby-rclass-classext-singleton/) |
| 块逃逸环境 `imemo_env` / `rb_env_t` | [块环境逃逸与 bmethod](/posts/cruby-block-env-escape/) |

### 5.1 实例变量 `@x`：对象的 shape + fields

每个普通对象是 `RObject`（`include/ruby/internal/core/robject.h:51-75`）：

```c
struct RObject {
    struct RBasic basic;     // flags + klass；shape_id 通过 RBASIC_SHAPE_ID 读（64 位从 flags 高位取）
    union {
        VALUE ary[1];        // 内联字段：对象槽够大时，ivar 直接放这里
        VALUE extended;      // 槽太小/太复杂时，指向更大的 imemo_fields 对象
    } as;
};
```

`RBASIC_SHAPE_ID` 在 32 位平台读 `RBasic.shape_id`，在 64 位平台从 `RBasic.flags` 高位取（`shape.h:154-164`）。

对象（和 class 的 `fields_obj`）的字段布局由 **shape** 描述：`shape_id` 是通往 shape 树的编号，`rb_shape_t`（`shape.h:115-125`）记录 `edges`（ivar ID → 下一个 shape）、`edge_name`、`next_field_index`、`capacity` 等。读取顺序在 `rb_ivar_lookup`（`variable.c:1600-1627`）：

```c
VALUE fields_obj = rb_obj_fields(obj, ...);      // T_OBJECT 取 ROBJECT_FIELDS_OBJ；类取 RCLASS_WRITABLE_FIELDS_OBJ
shape_id_t shape_id = RBASIC_SHAPE_ID(fields_obj);
if (rb_shape_complex_p(shape_id)) {              // 字段太多：退化成 st_table
    st_lookup(rb_imemo_fields_complex_tbl(fields_obj), id, &val);
} else {
    rb_shape_get_iv_index(shape_id, id, &index); // shape 里查到下标
    val = rb_imemo_fields_ptr(fields_obj)[index]; // 内联数组按下标取
}
```

写入路径：`rb_ivar_set`（`variable.c:2150-2155`）按类型分派到 `obj_ivar_set` / `class_ivar_set` / `generic_ivar_set`（`variable.c:2130-2147`）。普通对象走 `obj_field_set`（`variable.c:2000-2040`）：`index < len` 时 `RB_OBJ_WRITE` 覆盖旧 slot，否则追加并把 shape 推进到 `target_shape_id`；如果 shape 太复杂就转 `st_insert(rb_imemo_fields_complex_tbl(...), id, val)`（`variable.c:2020`）。`generic_ivar_set`（`variable.c:1991-1997`）用于 String/Array 等没有 `RObject` 布局的类型，字段对象是单独的 `imemo_fields`。

```text
两个对象共享同一套 shape：
对象 a (RObject) ── shape_id ──► shape [ :@a → idx 0 , :@b → idx 1 ]
  fields: [ 1, "x" ]              （内联 VALUE 数组 / 或指向 imemo_fields）
对象 b (RObject) ── shape_id ──► 同一个 shape id
  fields: [ 2, "y" ]
```

`@x` 永远是“这个对象自己的字段”：`Body.new` 的 `@inst` 在实例 b 的 fields；`Body` 的 `@c_ivar` 在 `Body` 的 `classext.fields_obj` 指向的 `imemo_fields` 里（见下）。

更细的版本（内联容量怎么算、shape 树怎么分叉、complex 模式、compaction 把字段收回槽内）见 [CRuby 的实例变量存在哪：shape、内联字段与 imemo_fields](/posts/cruby-ivar-shape-fields/)。

### 5.2 `fields_obj` 解剖：类实例变量 `@c_ivar` 与类变量 `@@c_var` 共用同一个 `imemo_fields`

先纠正一个容易产生的错觉：类对象没有“实例变量排一张表、类变量再排一张表”。`rb_classext_t` 里只有**一个** `fields_obj` 字段（`internal/class.h:39-56`）；`@c_ivar` 和 `@@c_var` 都是这同一个 `fields_obj` 里的 field，区别只在：

1. **ID 类别**：`@c_ivar` 是 instance ID（`rb_is_instance_id` 为真），`@@c_var` 是 class ID（`rb_is_class_id` 为真）；
2. **查找规则**：`@c_ivar` 只看当前类自己的 `fields_obj`；`@@c_var` 先沿 `RCLASS_SUPER` 找到定义它的祖先类 `target`，再读写 `target` 的 `fields_obj`。

#### (1) `fields_obj` 本身是什么

`fields_obj` 是一个 `VALUE`，指向堆上的 `T_IMEMO` 对象（`imemo_type == imemo_fields`），和 `RObject` 的 fields 布局一致（`internal/imemo.h:250-266` 有静态断言）：

```text
Body (T_CLASS 堆对象)
  ├─ RBasic.flags: T_CLASS | ... | shape_id  ← class 对象自己的 shape_id 镜像 fields_obj 的 shape
  ├─ RBasic.klass ──► #<Class:Body>
  └─ rb_classext_t
       fields_obj = VALUE ───────────────────────────────┐
                                                         ▼
                       imemo_fields (T_IMEMO 堆对象)
                         ├─ RBasic.flags: T_IMEMO | (imemo_fields << FL_USHIFT) | FL_SHAREABLE | shape_id
                         ├─ RBasic.klass = Body       ← owner：CLASS_OF(fields_obj) == Body
                         └─ struct rb_fields
                              union {
                                embed: fields[0] = :class_ivar   ← @c_ivar（index 0）
                                       fields[1] = :class_var    ← @@c_var（index 1）
                                complex: st_table { ID => VALUE } ← 字段太多时
                              }
```

创建代码在 `imemo.c:154-179`：

```c
static VALUE
imemo_fields_new(VALUE owner, shape_id_t shape_id, size_t size, bool is_shareable)
{
    VALUE flags = T_IMEMO | (imemo_fields << FL_USHIFT) | (is_shareable ? FL_SHAREABLE : 0);
    // imemo fields objects should always have "RObject" layout.
    shape_id = rb_shape_transition_robject(shape_id);
    return rb_newobj(GET_EC(), owner, flags, shape_id, true, size);
}
```

`owner` 作为 `rb_newobj` 的 `klass` 参数传入，所以 `RBASIC(fields_obj)->klass` 指向拥有它的类对象（`rb_imemo_fields_owner` 直接返回 `CLASS_OF(fields_obj)`，`internal/imemo.h:294-300`）。类是 `FL_SHAREABLE` 时，fields_obj 也带 `FL_SHAREABLE`。`rb_imemo_fields_ptr` 返回 `IMEMO_OBJ_FIELDS(fields_obj)->as.embed.fields`（`shape.h:422-431`）；complex 模式下 `rb_imemo_fields_complex_tbl` 返回同一个 union 地址上的 `as.complex.table`（`shape.h:695-709`）。GC 对 `imemo_fields` 的标记会先标 `RBasic.klass`（owner），再逐个标 `fields[]` 或 `st_table` 的值（`imemo.c:572-595`）。

类一开始没有字段时 `fields_obj` 可以为 `NULL`（`RCLASS_WRITABLE_ENSURE_FIELDS_OBJ` 提供按需创建，`internal/class.h:530-539`）；第一次写 `@c_ivar` 时 `class_fields_ivar_set` 才调用 `rb_imemo_fields_new(klass, ROOT_SHAPE_ID, true)`（`variable.c:4551-4554`）。

#### (2) 写入 `@c_ivar`：创建 fields_obj → shape 加边 → 写 slot

`class Body; @c_ivar = ...; end` 的 `self` 是类对象 `Body`，`setinstancevariable` 的 `GET_SELF()` 也是 `Body`（`insns.def:208-230`）；`rb_ivar_set` 的 `T_CLASS/T_MODULE` 分支调用 `class_ivar_set`（`variable.c:2130-2147`）：

```text
@c_ivar = :class_ivar
  │
  ├─ class_ivar_set_ractor_check(Body, :@c_ivar)   // 只对普通 ivar 检查跨 Ractor（variable.c:1273-1285）
  ├─ original = RCLASS_WRITABLE_FIELDS_OBJ(Body)   // 起初为 NULL
  └─ class_fields_ivar_set(Body, NULL, :@c_ivar, val, ...)  // variable.c:4550-4623
       ├─ fields_obj = rb_imemo_fields_new(Body, ROOT_SHAPE_ID, true)
       ├─ current_shape = RBASIC_SHAPE_ID(fields_obj) = ROOT_SHAPE_ID
       ├─ generic_shape_ivar(fields_obj, :@c_ivar, &new_ivar)
       │    ├─ rb_shape_find_ivar(ROOT, :@c_ivar) → miss
       │    └─ rb_obj_shape_transition_add_ivar(...) → shape S1（edge_name=:@c_ivar，index=0）
       ├─ index = RSHAPE_INDEX(S1) = 0
       ├─ fields = rb_imemo_fields_ptr(fields_obj)
       ├─ RB_OBJ_WRITE(fields_obj, &fields[0], :class_ivar)
       └─ new_ivar 为真 → RBASIC_SET_SHAPE_ID(fields_obj, S1)
  │
  ├─ 若新 fields_obj != 原 fields_obj（例如容量不足新分配）：
  │      RCLASS_WRITABLE_SET_FIELDS_OBJ(Body, new_fields_obj)   // internal/class.h:556-562
  └─ RBASIC_SET_SHAPE_ID(Body, RBASIC_SHAPE_ID(new_fields_obj)) // variable.c:4630-4643
```

两个关键点：

- **shape 边就是 ID → index 的映射**：`generic_shape_ivar`（`variable.c:1973-1989`）从 `fields_obj` 的 `RBASIC_SHAPE_ID` 出发，在全局 shape 树里走 `edges`；新 ivar 会 `rb_obj_shape_transition_add_ivar` 生成下一节点。`shape.c:1035-1048` 的 `rb_shape_get_iv_index` 就是按这条链找下标。
- **`fields_obj` 可能被替换**：`index >= capacity` 时，`imemo_fields_copy_append` 会分配更大的 `fields_obj` 并复制旧 `fields[]`；`class_ivar_set` 再把新指针写回 `rb_classext_t.fields_obj`。所以读代码时不要假设 `fields_obj` 指针永远不变（`variable.c:4562-4575`、`4635-4637`）。

如果字段数量超过 shape 模式能承受的范围，`class_fields_ivar_set` 会走 `imemo_fields_evacutate_to_complex`：`fields_obj` 的 shape 变成 `rb_shape_complex_p`，union 从 `embed.fields` 切换为 `as.complex.table`（`st_table`），后续 `st_insert(table, id, val)` 写入（`variable.c:4558-4568`、`4601-4622`）。此时 `rb_imemo_fields_ptr` 不再用于普通下标读，而是 `rb_imemo_fields_complex_tbl`（`shape.h:695-709`）。

#### (3) 写入 `@@c_var`：同一套 `class_fields_ivar_set`，只是先解析 target

`@@c_var = :class_var` 编译成 `setclassvariable`（`insns.def:232-256`）→ `rb_cvar_set(klass, id, val)`。它**不直接**用 `klass` 的 fields_obj，而是先 `CVAR_LOOKUP` 找到定义这个类变量的祖先类（`variable.c:4220-4247` 的 `CVAR_FOREACH_ANCESTORS` / `CVAR_LOOKUP`）：

```text
@@c_var = :class_var
  │
  ├─ CVAR_LOOKUP(Body, :@@c_var)
  │    ├─ cvar_lookup_at(Body, :@@c_var)  // 查 Body.fields_obj 有没有这个 ID（variable.c:4188-4206）
  │    └─ 没有 → 沿 cvar_front_klass(Body) 的 RCLASS_SUPER 往上找
  │                （cvar_front_klass 对普通类是 RCLASS_SUPER；对命名空间单例类特殊处理）
  ├─ 全都没有 → target = Body（variable.c:4270-4275）
  ├─ target 若是 T_ICLASS → target = RBASIC(target)->klass  // 类变量落在真实模块上
  ├─ bool new_cvar = rb_class_ivar_set(target, :@@c_var, :class_var)
  │    └─ class_ivar_set(target, :@@c_var, val)  // variable.c:4646-4655
  │         ├─ 复用同一个 Body.fields_obj
  │         ├─ generic_shape_ivar(fields_obj, :@@c_var) → shape S2（edge_name=:@@c_var，index=1）
  │         ├─ fields[1] = :class_var
  │         └─ RBASIC_SET_SHAPE_ID(fields_obj, S2); RBASIC_SET_SHAPE_ID(Body, S2)
  └─ 更新 cvc_tbl：
       rb_marked_id_table_lookup/insert(cvc_tbl, :@@c_var) → rb_cvar_class_tbl_entry
       { class_value=Body, global_cvar_state=GET_GLOBAL_CVAR_STATE() }
       new_cvar 为真 → ruby_vm_global_cvar_state++ 让旧缓存全部失效（variable.c:4285-4320）
```

所以最终内存里 `Body` 的同一个 `fields_obj` 形状是：

```text
shape tree:
  ROOT (len=0)
    └──:@c_ivar──► S1 (attr_index=0, len=1)
                      └──:@@c_var──► S2 (attr_index=1, len=2, next_field_index=2)

Body.fields_obj ──► imemo_fields
                       shape_id = S2
                       fields[0] = :class_ivar   (@c_ivar)
                       fields[1] = :class_var    (@@c_var)
```

而 `cvc_tbl` 只是缓存：它记住“`@@c_var` 在 Body 这个 target 上”，真正值仍在 `Body.fields_obj` 的 `fields[1]`。`rb_cvar_set` 后续遇到已有 entry 时只刷新 `ent->global_cvar_state`（`variable.c:4310-4313`），不改变字段存放位置。

#### (4) 读的时候：`@c_ivar` 只看自己，`@@c_var` 沿祖先找 target

**读 `@c_ivar`（类实例变量）**：`Body.instance_variable_get(:@c_ivar)` 最终走 `rb_ivar_lookup(Body, :@c_ivar, ...)`（`variable.c:1600-1627`）。对 `T_CLASS/T_MODULE`，`rb_obj_fields(obj, 0)` 返回 `RCLASS_WRITABLE_FIELDS_OBJ(Body)`（`variable.c:1402-1418`）；然后：

```c
shape_id_t shape_id = RBASIC_SHAPE_ID(fields_obj);
if (rb_shape_complex_p(shape_id)) {
    st_lookup(rb_imemo_fields_complex_tbl(fields_obj), id, &val);
} else {
    rb_shape_get_iv_index(shape_id, id, &index); // S2 查 :@c_ivar → index 0
    val = rb_imemo_fields_ptr(fields_obj)[index];
}
```

它**不会沿 `RCLASS_SUPER` 找**：子类 `Child` 没有自己的 `@c_ivar` 字段，`Child.instance_variable_get(:@c_ivar)` 是 `nil`；`Child` 的 `fields_obj` 是独立的一块（一开始就是 `NULL`/根 shape）。

**读 `@@c_var`（类变量）**：`rb_cvar_get(klass, id)` 走 `CVAR_LOOKUP`（`variable.c:4244-4247`）。从当前类（或单例类的 `cvar_front_klass`）开始，先查自己的 `fields_obj`，没有就沿 `RCLASS_SUPER` 找，找到的那个类就是 `target`；然后从 `target.fields_obj` 按同一个 ID 查 shape 下标取值。`T_ICLASS` 在 `cvar_lookup_at` 里会被还原到 `RBASIC(klass)->klass`，而 origin iclass 会直接跳过（`variable.c:4188-4206`）——这就是 include/prepend 后类变量落在模块/原始类上的原因。

```text
class Body
  @c_ivar = :class_ivar   → Body.fields_obj[0]
  @@c_var = :class_var    → Body.fields_obj[1]
class Child < Body; end
  Child.fields_obj 没有这两个 field
  Child.class_variable_get(:@@c_var)
    → CVAR_LOOKUP: Child 没有 → Child.super = Body 有
    → 返回 Body.fields_obj[1] = :class_var
  Child.class_variable_set(:@@c_var, :changed)
    → target = Body → 改 Body.fields_obj[1] = :changed
  Child.instance_variable_get(:@c_ivar)
    → 只看 Child.fields_obj → nil（不继承类实例变量）
```

#### (5) 同一个 fields_obj 里怎么区分两种变量：`instance_variables` 与 `class_variables`

因为 `@c_ivar` 和 `@@c_var` 在 `fields_obj` 里只是 key 不同的两个 field，Ruby 枚举时必须按 ID 类别过滤：

- `Object#instance_variables` → `rb_obj_instance_variables` 用 `rb_ivar_foreach` 遍历后，`ivar_i` 只保留 `rb_is_instance_id(key)` 的键（`variable.c:2510-2518`、`2538-2544`）；
- `Module#class_variables` → `rb_mod_class_variables` 走 `mod_cvar_of`/`mod_cvar_at`（后者会沿祖先找 target 的 fields_obj），再用 `cv_i` 只保留 `rb_is_class_id(key)` 的键（`variable.c:4388-4397`、`4400-4410`、`4472-4485`）。

用一个实际 probe 看（CRuby 4.1.0dev）：

```ruby
class Body
  @c_ivar = :class_ivar
  @@c_var = :class_var
end
class Child < Body; end

p Body.instance_variables      # => [:@c_ivar]
p Body.class_variables         # => [:@@c_var]
p Body.instance_variable_get(:@c_ivar)  # => :class_ivar
p Body.class_variable_get(:@@c_var)     # => :class_var
p Child.instance_variables     # => []
p Child.class_variables        # => [:@@c_var]（继承自 Body）
Child.class_variable_set(:@@c_var, :changed)
p Body.class_variable_get(:@@c_var)     # => :changed（改的是 Body 的 fields_obj[1]）
p Child.instance_variable_get(:@c_ivar) # => nil（Child 没有 @c_ivar）
```

最后记住一个特例：`class << Body; @x = 1; end` 的 `self` 是 `Body.singleton_class`（一个独立的 `T_CLASS` 堆对象），它的 `fields_obj` 在 `#<Class:Body>` 的 `rb_classext_t` 里，和 `Body.fields_obj` 是两块不同的 `imemo_fields`——所以 `Body.singleton_class.instance_variable_get(:@x) == 1`，而 `Body.instance_variable_get(:@x)` 不是它。

`rb_classext_t` 的完整字段表、单例类与类对象 `klass` 的关系见 [CRuby 的类对象结构：RClass、rb_classext_t 与单例类](/posts/cruby-rclass-classext-singleton/)。

### 5.3 类体里的临时变量：在类体栈帧，不在类对象上

这是最容易误以为“类变量”的地方。写：

```ruby
class Body
  body_temp = :kept_by_block   # ← 普通局部变量，不是 @ 也不是 @@
  @c_ivar = :class_ivar
  @@c_var = :class_var

  def m
    method_local = :local
    [defined?(body_temp), method_local, @inst]
  end

  define_method(:dm) { body_temp }
end

b = Body.new
p b.m          # => [nil, :local, nil]
p b.dm         # => :kept_by_block
p Body.instance_variables  # => [:@c_ivar]
p Body.class_variables     # => [@@c_var]
```

`body_temp` 是**类体那一次方法调用的局部变量**：它住在 `class Body ... end` 的类体帧 `ep[-3]` 这类槽位里，`class Body` 的类体本身就是一个 ISeq（`defineclass` 执行它，像普通方法一样压帧；`vm_define_class` 在 `vm_insnhelper.c:6181-6233`）。方法 `m` 有一个全新的局部变量作用域，`def` 不会关闭类体帧的 `ep`，所以 `defined?(body_temp)` 是 `nil`，硬写 `body_temp` 会抛 `NameError`。

但 `define_method(:dm) { body_temp }` 的块不同：块捕获定义处的作用域（`ep` 链）。当这个块被 proc 保存下来、类体帧已弹出后，CRuby 会把环境提升到堆上的 `imemo_env`（`rb_env_t`，`vm_core.h:1408-1414`）：

```text
类体帧 (Body 的 defineclass 帧)
  ep[-3] = :kept_by_block
  ep[-2] = cref
  ep[ 0] = flags
      │
      │  define_method(&block) 需要保留这个块
      ▼
  vm_env_new()（`vm_core.h:1759-1768`）分配 rb_env_t (imemo_env)
    flags / iseq(类体) / ep / env / env_size
    env ──► 堆上的 VALUE[]，复制局部变量
            └─ body_temp = :kept_by_block   ← 类体帧没了，值还在
```

所以严格说：

- `body_temp` 的“家在栈帧”，不在 `Body` 对象里；
- 没有块捕获时，类体结束后就随之消失；
- 被 `define_method` 的块捕获时，`body_temp` 的值被复制/提升到 `rb_env_t`（`imemo_env`）中，`Body.new.dm` 调的是 `VM_METHOD_TYPE_BMETHOD`（`def->body.bmethod.proc` 指向持有该环境的 Proc）；
- 这和 `@c_ivar` 完全不同：`@c_ivar` 在 `Body.fields_obj` 的 `imemo_fields` 里，`Body` 对象活着它就在。

### 5.4 方法局部变量、块逃逸与写屏障

方法 `m` 里的 `method_local` 同理：`m` 的 ISeq 的 `local_table` 记录名字与数量（`vm_core.h:541`、`vm_core.h:560`，`local_table_size`），运行时值是 `m` 栈帧里 `ep[-(n+2)]` 到 `ep[-3]` 这一段连续 slot——**第一个局部变量在最低地址，最后声明的那一个紧贴 `ep[-3]`**，`getlocal` / `setlocal` 的操作数就是 `n + 2 - i`（`insns.def:77-99`、`compile.c:1971-1980`）。栈本身挂在 `rb_execution_context_t` 的 `vm_stack`/`cfp`（`vm_core.h:1090-1095`）；逃逸环境由 `vm_env_new` 分配（`vm_core.h:1759-1768`）：

```c
DEFINE_INSN
getlocal (lindex_t idx, rb_num_t level) ()
(VALUE val)
{
    val = *(vm_get_ep(GET_EP(), level) - idx);   // vm_get_ep 沿 prev_ep 走 level 层
}
DEFINE_INSN
setlocal (lindex_t idx, rb_num_t level) (VALUE val) ()
{
    vm_env_write(vm_get_ep(GET_EP(), level), -(int)idx, val);
}
```

- `level = 0` 是当前方法/块自己的帧；`level > 0` 是外层块/定义帧（`vm_get_ep` 沿 `VM_ENV_DATA_INDEX_SPECVAL` 里的 `prev_ep` 走，`vm_insnhelper.c:5905-5913`）。
- 普通方法帧的局部变量直接在 VM 栈（`ec->vm_stack`）上，函数返回即滚栈，不需要 GC 单独追踪数组。
- 一旦块要离开当前帧（被保存成 Proc、被 `define_method` 持有、存进对象），环境就必须逃逸到堆；`vm_env_write` 在写逃逸环境时做 `rb_gc_writebarrier`（`vm_insnhelper.c:513-547`），并由 `VM_ENV_FLAG_ESCAPED` 标记（`vm_core.h:1521-1524`、`vm_core.h:1735-1750`）。
- 类变量、`@` 字段的写入走对象字段的写屏障（`RB_OBJ_WRITE`），与局部变量 env 的写屏障是两条独立的路径。

## 六、把类、模块、单例类、instance 的继承关系落到图上

最后用一张“按查找方向画”的图总结类之间、模块与类之间、类对象与单例类之间的关系（对应上面的 probe）：

```text
实例方法的查找链（obj = Child.new 且被 extend(Ext) 后）：

  obj (RObject)
   │ RBasic.klass
   ▼
  #<Class:obj> ──super──► Child ──super──► iclass(Pre) ──super──► origin(Child) ──super──► iclass(Inc) ──super──► Parent ──► Object ──► Kernel ──► BasicObject
     │                       │                    │                    │                     │
     └─ m_tbl: ext_m         │                    │                    └─ m_tbl: Child 原方法  └─ m_tbl: Inc.m_tbl
                             │                    └─ m_tbl: Pre.m_tbl
                             └─ m_tbl: 空（prepend 后；方法已搬到 origin）

  obj.extend(Ext) 把 Ext 做成 #<Class:obj> 的一个 iclass（extend 的插入属于单例类，不是 Child）：
  #<Class:obj> ── m_tbl / iclass(Ext) ──► Ext

类方法（Child.k）的查找链：

  Child (RClass)
   │ RBasic.klass
   ▼
  #<Class:Child> (T_CLASS, FL_SINGLETON=1, attached_object=Child)
   │ super
   ▼
  #<Class:Parent>
   │ super
   ▼
  #<Class:Object> ──► #<Class:BasicObject> ──► Class ──► Module ──► Object ──► ...
   │
   └─ m_tbl: Child 的类方法（def self.k）
      #<Class:Parent>.m_tbl: Parent 的类方法（def self.k）
```

记住两条规则，整张图就能自己画出来：

1. **任何对象都从它的 `RBasic.klass` 开始找方法**：普通对象从自己的单例类（若存在）→ 类 → 祖先；类对象从 `#<Class:Child>` → 父类的单例类 → `Class` → `Module` → `Object` → ...
2. **一个节点的方法表就是 `RCLASS_M_TBL(node)`**：`include`/`extend` 共享模块的 `m_tbl`（iclass 只是代理），`prepend` 给类加一个 origin iclass 来装原方法表；节点显示给 Ruby 的名字由 `RCLASS_ORIGIN` / `ancestors` 过滤，`super` 走 `RCLASS_SUPER(RCLASS_ORIGIN(...))`。

### 结论速记

- `m_tbl`（ID → `rb_method_entry_t*`）是定义表；`rb_method_definition_t` 是可共享的方法体；visibility 存在 entry 的 `flags` 里。
- `search_method0` 就是 `for (klass; klass; klass = RCLASS_SUPER(klass))`；命中节点返回 `defined_class`，模块 entry 补全为 iclass。
- 方法调用的第一层缓存是调用点的 inline cache，第二层是类上的 `cc_tbl`；miss 才真正查表，负结果也缓存为 `negative_cme`。
- `super` 从当前帧 `ep[-2]` 的方法项出发：`RCLASS_SUPER(RCLASS_ORIGIN(me->defined_class))` + `me->def->original_id`；不看 receiver。
- `@x`（对象/类的实例变量）住对象的 shape/fields 或类的 `fields_obj`；`@@x` 也住 `fields_obj` 但按祖先链找 target；常量在 `const_tbl`；类体局部变量在类体栈帧 `ep`，逃逸的块环境在 `imemo_env`/`rb_env_t`。
- `include` 插共享 `m_tbl` 的 iclass；`prepend` 先把原表搬进 origin iclass 再插模块；单例类让类方法可以沿 `#<Class:Child> → #<Class:Parent>` 继承。

## 七、m_tbl 之外：CRuby 的重要表家族与具体实现

`m_tbl` 不是孤立的。`rb_classext_t` 里一共挂了五张表指针/对象，VM 里还有几张全局表；它们的 key 都是 `ID`（少数是 `VALUE`），但实现只有两个底层原语：**`rb_id_table`**（专为 ID → VALUE 设计的开放寻址表）和 **`st_table`**（通用哈希表），再往上套了 GC 管理的 `rb_managed_id_table` / `rb_marked_id_table`。

### 7.1 先把表按“谁在用”分开

```text
rb_classext_t (每个类/模块/iclass 一份)
  ├─ m_tbl            struct rb_id_table *    ID → rb_method_entry_t*              （定义表）
  ├─ const_tbl        struct rb_id_table *    ID → rb_const_entry_t*               （常量定义表）
  ├─ callable_m_tbl   struct rb_id_table *    ID → rb_callable_method_entry_t*     （模块方法补全缓存）
  ├─ cc_tbl           VALUE (T_DATA)          ID → rb_class_cc_entries*            （方法调用缓存）
  ├─ cvc_tbl          VALUE (T_DATA)          ID → rb_cvar_class_tbl_entry*         （类变量解析缓存）
  └─ fields_obj       VALUE (imemo_fields)    field ID → VALUE                      （@ivar / @@cvar 值；复杂时内部 st_table）

rb_vm_t (VM 全局，vm_core.h:851-862)
  ├─ negative_cme_table  内嵌 struct rb_id_table   ID → 负缓存 cme（方法不存在）
  ├─ constant_cache      内嵌 struct rb_id_table   ID → set_table（哪些 ISeq 内联常量缓存用了它）
  ├─ ci_table            st_table                  callinfo 去重表
  └─ overloaded_cme_table st_table                 cme → overloaded cme

variable.c 全局
  ├─ rb_global_tbl       struct rb_id_table *      $gvar ID → rb_global_entry*
  └─ generic_fields_tbl_ st_table                  obj → imemo_fields（String/Array 等无内联槽对象的 ivar）

全局 shape 树
  └─ rb_shape_tree.shape_list[] 每个 rb_shape_t.edges = 单子节点 tag 或 rb_managed_id_table（ivar ID → 子 shape）
```

| 表 | 类型 | key → value | 读/写入口 | 失效/拷贝方式 |
| --- | --- | --- | --- | --- |
| `m_tbl` | `struct rb_id_table *` | `ID → rb_method_entry_t *` | `lookup_method_table`（`vm_method.c:1373-1384`）、`rb_method_table_insert`（`vm_method.c:876-894`） | 重定义/删除 `rb_clear_method_cache`；`prepend` 时整张表搬进 origin 并换成空表（`class.c:1969-1994`） |
| `const_tbl` | `struct rb_id_table *` | `ID → rb_const_entry_t *` | `const_lookup`（`variable.c:4676-4695`）、`const_tbl_update`（`variable.c:3977-4040` 附近） | 可 `shared_const_tbl` 与 iclass 共享；clone 时 `copy_tables` 复制（`class.c:953-987`） |
| `callable_m_tbl` | `struct rb_id_table *` | `ID → rb_callable_method_entry_t *` | `prepare_callable_method_entry`（`vm_method.c:1944-1991`） | 仅模块/iclass 需要；`defined_class` 补全结果缓存，随方法删除/重定义清理 |
| `cc_tbl` | `VALUE`，`T_DATA` 包装的 managed table | `ID → rb_class_cc_entries *` | `cached_callable_method_entry` / `cache_callable_method_entry`（`vm_method.c:2029-2088`） | 条目含 `cme` + 调用点 `rb_callcache*` 数组；多 Ractor 下先 dup 再改；失效时删 key 并 `vm_ccs_invalidate` |
| `cvc_tbl` | `VALUE`，`T_DATA` 包装的 marked table | `ID → rb_cvar_class_tbl_entry *` | `rb_cvar_set`（`variable.c:4285-4319`） | `global_cvar_state` 版本号判断失效；新增 class variable 时全局递增 |
| `rb_global_tbl` | `struct rb_id_table *`（全局静态） | `ID → rb_global_entry *` | `global_entry_lookup`（`variable.c:617-656`） | VM 生命周期；`variable.c:54`、`90` |
| `negative_cme_table` | 内嵌 `struct rb_id_table` | `ID → 负缓存 rb_callable_method_entry_t *` | `negative_cme`（`vm_method.c:2090-2107`） | VM 全局；方法被定义时按 id 删除（`vm_method.c:354-356`） |
| `constant_cache` | 内嵌 `struct rb_id_table` | `ID → st_table*`（IC 集合） | `rb_clear_constant_cache_for_id`（`vm_method.c:326-345`） | 常量重定义时精确失效 |
| shape `edges` | `VALUE`（tagged single child 或 managed id table） | `ID → rb_shape_t *` | `get_next_shape_internal`（`shape.c:561-619`） | 全局 shape 树；单子节点先 tag 在指针低位，超过一个子节点才分配 managed table |
| `generic_fields_tbl_` | `st_table *` | `VALUE obj → imemo_fields` | `rb_obj_fields_generic_uncached`（`variable.c:1372-1445`） | 由 `generic_fields_lock` 保护；GC 弱清扫；对象释放时 `st_delete`（`variable.c:1478-1484`） |

注意：`callable_m_tbl` 和 `cc_tbl` 都是“缓存”，不是第二份方法定义；真正的定义在 `m_tbl` 指向的 `rb_method_entry_t`（及其 `def`）里。删掉 `callable_m_tbl` 只是下次重新补全 `defined_class`，删掉 `cc_tbl` 只是下次重新查找并填充调用缓存。

### 7.2 底层原语一：`rb_id_table`（ID → VALUE，开放寻址 + 二次探测）

定义在 `id_table.h:7-17`：

```c
struct rb_id_table {
    int capa;   // 2 的幂（round_capa 后，最小 4）
    int num;    // 有效 key 数
    int used;   // 参与扩容阈值判断的已用计数（hash_table_raw_insert/delete 维护）
    void *buf;  // 所有区域共用一块 buffer
};
```

在 64 位平台，`buf` 是一整块按 `[VALUE values[capa] | id_key_t keys[capa] | collision bitmap]` 排列的连续内存（`id_table.c:30-55`）：

```text
rb_id_table (64-bit)
  ┌─ struct rb_id_table { capa, num, used, buf }
  │
  ▼
buf ──┬─ VALUES     : [ VALUE × capa ] → 直接取 ITEM_VALUE(tbl, i)
      ├─ KEYS       : [ id_key_t × capa ] → ITEM_GET_KEY；0 表示空
      └─ COLLISION  : [ uint8_t × ceil(capa/8) ] → 每个 slot 1 bit“探测链是否曾冲突”
```

32 位平台则是 `struct rb_id_item { id_key_t key; VALUE val; }` 数组，key 的低 1 位存 collision 标记（`id_table.c:85-108`）。ID 会先通过 `id2key(id)` 转成更窄的 `rb_id_serial_t`，空槽用 0 表示（`id_table.c:16-31`）。

查找用二次探测，并且用 `ITEM_COLLIDED` 判断“探测链是否终止”，所以删除只清 key/value，保留 collision 位作为探测链路标记，不需要 tombstone/rehash（`id_table.c:175-228`）：

```c
static int
hash_table_index(struct rb_id_table *tbl, id_key_t key)
{
    if (tbl->capa > 0) {
        int mask = tbl->capa - 1;
        int ix = key & mask;
        int d = 1;
        while (key != ITEM_GET_KEY(tbl, ix)) {
            if (!ITEM_COLLIDED(tbl, ix))
                return -1;            // 遇到没有冲突标记的空槽：key 不存在
            ix = (ix + d) & mask;    // 二次探测：+1, +2, +3...
            d++;
        }
        return ix;
    }
    return -1;
}
```

插入时若 `used + (used >> 1) >= capa`（约 2/3 负载）就扩容到 `round_capa(num + num/2)`，重放旧表（`id_table.c:230-253`）；`round_capa` 把容量规整成 `4 * 2^k`（4/8/16/…），于是 `capa - 1` 低位全 1，`key & mask` 才是合法的取模（`id_table.c:97-108`、`:175-187`）。`rb_id_table_lookup` / `insert` / `delete` 只是 `hash_table_index` + `hash_table_raw_insert` / `hash_delete_index` 的包装（`id_table.c:272-314`）。

**`rb_id_table` 自身不负责 GC**：它只存裸 `VALUE`，不知道 value 是不是 Ruby 对象。比如 `rb_method_table_insert0` 在插入后显式 `RB_OBJ_WRITTEN(table_owner, Qundef, (VALUE)me)`（`vm_method.c:885-893`）；`const_tbl` 的插入也走 `RB_OBJ_WRITTEN`（`variable.c:3900-3910` 附近）。如果表的值需要 GC 标记/压缩更新，就得用下面 7.4 的 managed/marked 包装，或者像 `generic_fields_tbl_` 那样交给专门的 weak sweep/compact 遍历。

### 7.3 底层原语二：`st_table`（通用哈希表）

当 key 不总是连续的小整数 ID、或 key/value 是任意 `st_data_t` 时，CRuby 用 `st_table`（`include/ruby/st.h:79-97`）：

```c
struct st_table {
    unsigned char entry_power, bin_power, size_ind;
    unsigned char rebuilds_num;
    unsigned int entries_start;
    const struct st_hash_type *type; // compare + hash 函数
    st_index_t num_entries;          // 条目数
    st_index_t entries_bound;
    st_table_entry *entries;         // [2^entry_power] entries，后面可选 bins 区
};
struct st_table_entry { st_hash_t hash; st_data_t key; st_data_t record; };
```

它使用 `type` 里的 `hash`/`compare` 回调（数字表是 `st_hashtype_num`，字符串表是 `type_strhash`，见 `st.c:139-163`），底层按 2 的幂容量分配 entries 和 bins；`st_lookup` / `st_insert` 在 `st.c:1147-1275`。`st_table` 是**通用容器**，典型落点：

- `imemo_fields` 的 too-complex 形态：当对象的 ivar 数量超过 shape 树能高效表达的范围，字段不再按 shape 下标内联，而是 `fields_obj` 里的 `st_table`（`rb_imemo_fields_complex_tbl`，`variable.c:1587-1592`、`variable.c:2012-2021`、`internal/imemo.h:250-264`）；
- 全局 `generic_fields_tbl_`：给 String/Array 等没有 `RObject` 字段槽的对象存 `imemo_fields`（`variable.c:69`、`variable.c:91`、`variable.c:1532`）；
- `RHash` 的“大表”模式：Ruby Hash 小的时候用内嵌 `ar_table`，条目变多/需要比较 `#hash` 时切成 `RHASH_ST_TABLE` 的 `st_table`（`hash.c:550-558`、`hash.c:762-802`）；
- `box_classext_tbl` 等 VM 内部映射（`internal/class.h:110-113`）。

```text
st_table（通用，key/value 都是 st_data_t）
  ┌─ st_table { type, num_entries, entries_bound, entries* }
  │
  ├─ type->hash(key) → 桶号；type->compare(key, entry.key) → 相等判断
  └─ entries[] ──► { hash, key, record }
```

而 `rb_id_table` 是专门为 `ID` 设计的：key 小、可以压成 serial、没有比较函数回调，所以用更省内存的单块 buffer + 位图 + 二次探测。**类扩展里的表全部是 `rb_id_table` 族；`st_table` 主要出现在需要任意 key 或复杂字段的场景。**

### 7.4 被 GC 管理的包装：managed / marked / cc_table

裸 `rb_id_table` 不能直接作为 Ruby 对象字段让 GC 看见，所以有三层包装：

#### (1) `rb_managed_id_table`：`T_DATA` 包一层 `rb_id_table`

`rb_managed_id_table_create` 用 `TypedData_Make_Struct(0, struct rb_id_table, type, tbl)` 分配一个 `T_DATA` 对象，再 `rb_id_table_init` 初始化内嵌表（`id_table.c:410-424`）；`rb_managed_id_table_type` 的 dmark 是 NULL、有 dsize/dfree，flags 带 `RUBY_TYPED_EMBEDDABLE | RUBY_TYPED_WB_PROTECTED | RUBY_TYPED_THREAD_SAFE_FREE`（`id_table.c:391-399`）：

```text
VALUE (T_DATA: rb_managed_id_table)
  └─ TypedData 内嵌 struct rb_id_table
       ├─ capa / num / used
       └─ buf ──► [values | keys | collision bitmap]
                  （value 是裸 VALUE，GC 不自动标记，调用者负责写屏障/标记）
```

`rb_managed_id_table_lookup/insert/foreach/delete` 只是先 `managed_id_table_ptr(table)` 取内表，再调 `rb_id_table_*`；`insert` 后 `RB_GC_GUARD(table)` 防止内嵌表扩容触发 GC 时 `table` 被回收（`id_table.c:452-494`）。

#### (2) `rb_marked_id_table`：mark + compact 的表

`rb_marked_id_table_type` 继承 `rb_managed_id_table_type`，并加上 `dmark = marked_id_table_mark`、`dcompact = marked_id_table_compact`（`id_table.c:496-548`）：

```c
static enum rb_id_table_iterator_result
marked_id_table_mark_i(VALUE val, void *data)
{
    rb_gc_mark_movable(val);       // 每个 value 都是 Ruby 对象/可移动对象
    return ID_TABLE_CONTINUE;
}
// dcompact 则逐个 rb_gc_location(value) 比较，再 rb_gc_update_moved(value)
```

插入接口 `rb_marked_id_table_insert` 会额外调用 `RB_OBJ_WRITTEN(table, Qundef, val)`（`id_table.c:551-556`），所以写屏障和 GC 标记都完整。

**`cvc_tbl` 用的就是它**：`rb_cvar_set` 里 `rb_marked_id_table_lookup/insert`（`variable.c:4290-4304`），value 指向 `struct rb_cvar_class_tbl_entry`（`SHAREABLE_IMEMO_NEW(..., imemo_cvar_entry, 0)`，`variable.c:4291`；结构见 `internal/class.h:31-37`）：

```c
struct rb_cvar_class_tbl_entry {
    VALUE imemo_flags;
    uint32_t index;
    rb_serial_t global_cvar_state; // 版本号：对不上就重查
    const rb_cref_t *cref;
    VALUE class_value;             // 解析到的目标类
};
```

`rb_cvar_set` 在新建 entry 时记下 `GET_GLOBAL_CVAR_STATE()`，之后如果 `new_cvar` 为真就 `ruby_vm_global_cvar_state++` 让所有旧 entry 失效（`variable.c:4294`、`4315-4320`）。这和 `m_tbl` 的失效逻辑不同：cvc 是**带版本号的解析缓存**。

#### (3) `cc_tbl`：自己的 `cc_table_type`，value 是 `rb_class_cc_entries`

`cc_tbl` 也是 `rb_managed_id_table` 的 `T_DATA`，但类型是 `cc_table_type`（`vm_method.c:125-135`），mark/free/memsize/compact 都是定制的：它遍历 values，把每个 `rb_class_cc_entries` 里的 `cme` 和 `entries[i].cc` 逐个 `rb_gc_mark_movable` / `rb_gc_update_moved`（`vm_method.c:25-123`）。

value 的结构在 `vm_callinfo.h:612-625`：

```c
struct rb_class_cc_entries {
    int capa;
    int len;
    const struct rb_callable_method_entry_struct *cme; // 方法项
    struct rb_class_cc_entries_entry {
        const struct rb_callcache *cc;                  // 调用点内联缓存
        unsigned int argc;
        unsigned short flag;
        unsigned short kw_len;
    } entries[FLEX_ARY_LEN];
};
```

所以 `cc_tbl` 不只是“ID → 一个 cme”，而是“**ID → 一个方法项 + 所有见过这个 (klass, mid) 调用组合的调用点缓存**”；`vm_ccs_push` 在条目数组里追加 `cc`，`vm_populate_cc` 在慢路径填充（`vm_insnhelper.c:1981-2028`、`vm_insnhelper.c:2096-2169`）。多 Ractor 下 `cache_callable_method_entry` 会先 `rb_vm_cc_table_dup` 再改，避免跨 Ractor 共享可写表（`vm_method.c:2078-2087`）。

#### (4) `callable_m_tbl` 和 `const_tbl` 就是裸 `rb_id_table *`

- `callable_m_tbl` 挂在 `rb_classext_t` 上，不单独包装成 `T_DATA`；它的 value 是 `rb_callable_method_entry_t*`，属于 `m_tbl` 同一批 imemo 对象。`prepare_callable_method_entry` 在 `defined_class` 的 `RCLASS_WRITABLE_CALLABLE_M_TBL` 里查/插（`vm_method.c:1957-1975`），插入后 `RB_OBJ_WRITTEN(defined_class, ...)`。
- `const_tbl` 同样是裸 `rb_id_table *`；`const_lookup` 在 `RB_VM_LOCKING()` 里查（`variable.c:4676-4695`）。它有 `shared_const_tbl` 标志：`rb_include_class_new` 会让 iclass 直接共享模块的 `const_tbl`（`class.c:1708-1714`），所以 `include` 模块后类常量查找能沿链看到模块常量。

### 7.5 shape 树也是一张“表”：`rb_shape_t.edges`

ivar 查找能 O(1) 按下标取，不只是 `fields` 数组的功劳；**ivar ID → 字段下标**的映射在全局 shape 树里。`rb_shape_t`（`shape.h:115-123`）的 `edges` 是：

```c
struct rb_shape {
    VALUE edges; // id_table from ID (ivar) to next shape；或 tagged single child
    ID edge_name;
    ...
    attr_index_t next_field_index;
    attr_index_t capacity;
    enum shape_type type : 8; // SHAPE_ROOT / SHAPE_IVAR / SHAPE_OBJ_ID
};
```

`edges` 优化成两种形态（`shape.c:561-619`）：

- 只有一个子节点：直接把子 shape 指针低位打 tag 存进 `edges`（`SINGLE_CHILD_P` / `TAG_SINGLE_CHILD`）；
- 多个子节点：分配 `rb_managed_id_table`，`ID → rb_shape_t*`，并在多 Ractor 下用 CAS 替换指针（`shape.c:600-617`）。

所以 `m_tbl` 的 `ID → method` 与 shape 的 `ID → next_shape` 都是 ID 表，但一个在类的 `classext` 上，一个挂在全局 `rb_shape_tree.shape_list` 的每个 shape 节点的 `edges` 上；`rb_shape_get_iv_index` 顺着这片树找下标，再落到对象的 `fields` 数组（`shape.h:284`、`variable.c:1622-1626`）。对象字段太多时 shape 不再展开，升级到 `SHAPE_ID_FL_COMPLEX`，这时 `fields_obj` 内部就改用 `st_table`（`variable.c:2012-2021`）。

### 7.6 一张表总结

```text
                      ┌─────────────────────────── rb_id_table ───────────────────────────┐
                      │ struct { capa, num, used, buf }; 开放寻址 + 二次探测 + 位图       │
                      │ 64-bit: [ values | keys | collision bitmap ]                      │
                      └───────────────┬───────────────────────────────┬───────────────────┘
                                      │                               │
                  裸指针（调用者负责标记/写屏障）            T_DATA 包装（GC 可见）
                  ┌───────────────────┴──────────────┐        ┌───────┴────────────────────┐
                  │ m_tbl / const_tbl /               │        │ rb_managed_id_table         │
                  │ callable_m_tbl /                  │        │   (dmark=NULL，手动负责)    │
                  │ rb_global_tbl /                   │        ├────────────────────────────┤
                  │ negative_cme_table /              │        │ rb_marked_id_table          │
                  │ constant_cache                    │        │   (dmark/dcompact: 值也是   │
                  └───────────────────────────────────┘        │    GC 对象；cvc_tbl 用它)   │
                                                               ├────────────────────────────┤
                                                               │ cc_table_type               │
                                                               │   (标记 cme + callcache；   │
                                                               │    cc_tbl 用它)             │
                                                               └────────────────────────────┘

                      ┌─────────────────────────── st_table ───────────────────────────┐
                      │ 通用 hash（hash/compare 回调、entries[] + bins）               │
                      │ 复杂对象字段（imemo_fields complex）/ generic_fields_tbl_ /    │
                      │ RHash 大表 / box_classext_tbl                                  │
                      └───────────────────────────────────────────────────────────────┘
```

## 八、`self` 在 C 层面是什么：当前控制帧里的一个 `VALUE`

`self` 不是 Ruby 的局部变量，也不在 `ep[-3]` 那些 slot 里；它是**每个 `rb_control_frame_t` 上的一个字段** `VALUE self`。C 层没有名为 `self` 的全局变量——同一线程里不同帧的 `self` 可以完全不同，方法调用时新帧的 `self` 就是接收者，块帧/类体帧/顶层帧各带各的。

### 8.1 帧结构：`self` 就是 `cfp[3]`

`rb_control_frame_t`（`vm_core.h:956-967`）：

```c
typedef struct rb_control_frame_struct {
    const VALUE *pc;        // cfp[0]
    VALUE *sp;              // cfp[1]
    const rb_iseq_t *_iseq; // cfp[2] -- use CFP_ISEQ(cfp) to read
    VALUE self;             // cfp[3] / block[0]
    const VALUE *ep;        // cfp[4] / block[1]
    const void *block_code; // cfp[5] / block[2]
    void *jit_return;       // cfp[6]
} rb_control_frame_t;
```

注意注释里的 `cfp[3] / block[0]`：`struct rb_captured_block` 的前三个字段正好是 `{ VALUE self; const VALUE *ep; union code; }`（`vm_core.h:923-931`），而 `VM_CFP_TO_CAPTURED_BLOCK(cfp)` 直接把 `&cfp->self` 强转成 `rb_captured_block *`（`vm.c:299-313`）：

```text
rb_control_frame_t                     struct rb_captured_block
  ┌──────────────────────────┐          ┌──────────────────────────┐
  │ pc                       │          │                          │
  │ sp                       │          │                          │
  │ _iseq                    │          │                          │
  │ self    (cfp[3]) ────────┼─────────►│ self   (block[0])        │
  │ ep      (cfp[4]) ────────┼─────────►│ ep     (block[1])        │
  │ block_code (cfp[5]) ─────┼─────────►│ code   (block[2])        │
  │ jit_return               │          └──────────────────────────┘
  └──────────────────────────┘
```

这就是为什么把一个 block 传给方法时不需要另建一个“self 对象”：block handler 指向的 `rb_captured_block` 就是当前帧的 `self`/`ep`/`block_code` 三个连续字段。`vm_push_frame` 初始化帧时把这几个字段一起写出（`vm_insnhelper.c:372-416`）。

`GET_SELF()` 宏只是读 `GET_CFP()->self`（`vm_insnhelper.h:132`）：

```c
#define GET_SELF() (COLLECT_USAGE_REGISTER_HELPER(SELF, GET, GET_CFP()->self))
```

`self` 是一个 `VALUE`，所以它也可能是立即值（例如 `1.instance_eval { self }` 的 `self` 是 Fixnum；`nil`/`true`/符号同理），不一定指向堆上的 `RBasic`。要拿类时用 `rb_obj_class(GET_SELF())` / `CLASS_OF(GET_SELF())`，后者会先区分 special const（`include/ruby/internal/globals.h:173-203`）。

### 8.2 各种上下文里 `self` 从哪里来

| 场景 | 帧里的 `self` | 谁写入 | 源码 |
| --- | --- | --- | --- |
| 普通 Ruby 方法 `obj.foo` | `obj`（`calling->recv`） | `vm_call_iseq_setup_normal` 调 `vm_push_frame(..., calling->recv, ...)` | `vm_insnhelper.c:3498-3511` |
| C 方法 `rb_define_method` | 接收者 `recv`（C 函数第一个参数也是 `self`） | `vm_call_cfunc_with_frame_` 压 C 帧后调用 `cfunc->invoker(recv, ...)` | `vm_insnhelper.c:3896-3917` |
| 类/模块体 `class Foo ... end` | `Foo` 类对象 | `defineclass` 指令以 `klass` 为 self 压类体帧 | `insns.def:802-825` |
| 顶层脚本 | `main` 对象（`th->top_self`） | `vm_set_top_stack` / 初始化时设置 `cfp->self` | `vm.c:942-955`、`vm.c:4982-4989` |
| 块字面量 `{ ... }` | 定义块时的 `captured.self` | `rb_captured_block.self` | `vm.c:299-313`、`vm_core.h:923-931` |
| `define_method` 出来的方法 | **调用时的接收者** `calling->recv` | `vm_call_bmethod_body` / `vm_call_iseq_bmethod` | `vm_insnhelper.c:4152-4168`、`4212-4216` |
| `instance_eval` / `instance_exec` 块 | 被求值的对象 `self` | `yield_under` 复制 captured block 并改 `new_captured.self` | `vm_eval.c:2233-2290`、`2390-2428` |
| `class_eval` / `module_eval` 块 | 类/模块对象 | 同上，`singleton = FALSE` | `vm_eval.c:2327-2332`、`2496-2538` |
| `eval` 字符串（带 binding/base block） | `vm_block_self(base_block)` | `vm_set_eval_stack` | `vm.c:958-966` |

几个关键实现细节：

**顶层 `self` 是 `main` 对象**：`Init_top_self` 用 `rb_obj_alloc(rb_cObject)` 造一个普通 `Object` 实例（`vm.c:5171-5177`），`rb_vm_top_self()` 从当前 box 取它（`vm.c:5161-5168`）；主线程创建时 `th->top_self = rb_vm_top_self()`，并把 `th->ec->cfp->self = th->top_self`（`vm.c:4976-4989`）。顶层方法 `def foo` 能用，不是因为 `main` 有方法表，而是因为顶层 cref 的类是 `Object`、`def` 把方法插进 `Object.m_tbl`（`vm_define_method` 用 `CREF_CLASS_FOR_DEFINITION(cref)`，`vm_insnhelper.c:6275-6295`）；`self` 只是调用时的 receiver `main`。

**块/Proc 的 `self` 是定义时捕获的**：`vm_proc_create_from_captured` 把 `captured->self` 复制进 `proc->block.as.captured.self`（`vm.c:1367-1381`）；`rb_vm_make_proc_lambda` 等也走这里。`Binding` 也保存 `cfp->self`（`vm.c:1820-1828`）。`vm_block_self` 从 `rb_block`/Proc 里取出这个 `self`（`vm_core.h:1993-2007`）；`rb_vm_invoke_proc` 调用普通 Proc 时传入 `vm_block_self(&proc->block)`（`vm.c:2110-2124`）。所以：

**`instance_eval` / `class_eval` 改的是块执行时的 `self`，不是块的词法 `cref`**：`yield_under` 对 incoming block 做一份 `new_captured = *captured`，然后只改 `new_captured.self = self`（`vm_eval.c:2233-2290`）；同时用 `vm_cref_push(ec, self, ep, TRUE, singleton)` 推入新的 cref 并替换 `SPECVAL` 里的 block handler。`instance_eval` 传 `singleton = TRUE`（`rb_obj_instance_eval_internal` → `specific_eval(..., TRUE, ...)`，`vm_eval.c:2390-2398`），因此 `def` 会看 singleton cref；但 `class_eval` 传 `singleton = FALSE`（`vm_eval.c:2496-2504`），`CREF_CLASS_FOR_DEFINITION(cref)`（`eval_intern.h:210-219`）决定方法挂到哪个类，而不是 `cfp->self`。如果只记一句话：**`self` 决定“发给谁的实例方法/ivar”，`cref` 决定“`def` 挂到哪个类/常量的词法范围”。**

**`define_method` 的 `self` 是动态接收者**：块本身当然捕获了定义处的 `self`，但 `vm_call_iseq_bmethod` 压 bmethod 帧时用的是 `calling->recv`（`vm_insnhelper.c:4212-4216`），`vm_call_bmethod_body` 传给 `vm_invoke_bmethod` 的也是 `calling->recv`（`vm_insnhelper.c:4152-4168`）。所以 `define_method { self }` 返回调用该方法的对象，而不是定义类的对象；这和普通 `Proc` 捕获固定 `self` 不同。

**C 方法的 `self`**：`rb_define_method` 注册的 C 函数签名第一个参数就是 `VALUE self`；VM 压一个 C 帧时把 `recv` 放进 `cfp->self`（`vm_insnhelper.c:3909-3917`），所以 C 方法内部调用 `rb_current_receiver()`、`rb_funcall` 的可见性判断、`rb_block_given_p` 等都看到同一个 receiver。C API 中直接读它是 `rb_current_receiver()`（`vm_eval.c:370-379`）：

```c
VALUE
rb_current_receiver(void)
{
    const rb_execution_context_t *ec = GET_EC();
    rb_control_frame_t *cfp;
    if (!ec || !(cfp = ec->cfp)) {
        rb_raise(rb_eRuntimeError, "no self, no life");
    }
    return cfp->self;
}
```

`rb_funcallv_scope` 在做 private/protected 可见性检查时也取 `VALUE self = ec->cfp->self` 作为当前 self（`vm_eval.c:1081-1099`）——C 函数里显式调 `rb_funcall(recv, ...)` 时，receiver 是参数传的 `recv`，但 `self`（用于判断 private 方法是否允许无接收者调用）是当前 C 帧的 `cfp->self`。

### 8.3 GC 与 `self`：帧里的 `self` 是 GC 根

因为 `self` 是 `VALUE`，GC 必须标记/移动它：

- 每个 VM 栈帧扫描时 `rb_gc_mark_movable_ctx(ctx, cfp->self)`（`vm.c:3982-3986`），compaction 时 `rb_gc_update_moved(&cfp->self)`（`vm.c:3912-3914`）；
- 线程的 `th->top_self` 也是根（`vm.c:4083`）；
- 块的 `rb_captured_block.self` / Proc 的 `proc->block.as.captured.self` 同样随 Proc/块环境被标记，C 层用 `RB_OBJ_WRITE` 写入（`vm.c:1367-1381`）；
- 因为 `self` 可以是 `nil`/Fixnum 等立即值，GC 标记函数会原样跳过 special const，不需要特殊处理。

### 8.4 `self` 与 `super` / 方法查找的关系（一句话版）

- **普通方法调用**：receiver 参数（`calling->recv`）成为新帧的 `self`；方法查找从 `CLASS_OF(recv)` 开始（§三）。
- **`super`**：不重新从 `self` 的类开头找，而是从当前帧 `ep[-2]` 保存的 `me` 出发，用 `me->defined_class` 的 `RCLASS_SUPER(RCLASS_ORIGIN(...))` 继续（§四）；`self` 仍是接收者，供 protected 检查和调用。
- **`def`**：不用 `self`，用 `cref` 的 `klass_or_self`（`CREF_CLASS_FOR_DEFINITION`，`eval_intern.h:210-219`、`vm_insnhelper.c:6275-6295`）；这解释了 `class C; class << self; def x; end; end; end` 的差别：`self` 是单例类，`cref` 的 singleton 标记由 `class << self` 的 `defineclass` 生成。

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@e83592ba14`](https://github.com/ruby/ruby/tree/e83592ba14)（ruby 4.1.0dev）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `include/ruby/internal/value.h` | L40、L102-L110、L103-L106、L112-L121 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/value.h#L40) |
| `include/ruby/internal/special_consts.h` | L97-L106、L138-L160、L246-L330 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/special_consts.h#L97-L106) |
| `include/ruby/internal/globals.h` | L173-L203 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/globals.h#L173-L203) |
| `class.c` | L586-L604、L953-L987、L1337-L1364、L1452-L1484、L1509-L1518、L1696-L1722、L1708-L1714、L1820-L1919、L1865-L1879、L1969-L1994、L1996-L2011、L2149-L2168、L2895-L2904 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L586-L604) |
| `include/ruby/internal/core/rbasic.h` | L67-L96 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/core/rbasic.h#L67-L96) |
| `gc/default/default.c` | L247-L251、L1035 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc/default/default.c#L247-L251) |
| `shape.h` | L115-L123、L115-L125、L154-L164、L284、L356-L364、L422-L431、L695-L709 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/shape.h#L115-L123) |
| `internal/object.h` | L83-L90 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/object.h#L83-L90) |
| `include/ruby/internal/fl_type.h` | L141-L147 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/fl_type.h#L141-L147) |
| `internal/class.h` | L31-L37、L39-L56、L99-L102、L110-L113、L203-L213、L512-L516、L530-L539 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/class.h#L31-L37) |
| `include/ruby/internal/value_type.h` | L111-L146、L113-L146 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/value_type.h#L111-L146) |
| `internal/imemo.h` | L32-L49、L250-L264、L250-L266、L294-L300 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/imemo.h#L32-L49) |
| `object.c` | L247-L290 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/object.c#L247-L290) |
| `vm_method.c` | L25-L123、L125-L135、L326-L345、L354-L356、L876-L894、L885-L893、L947-L970、L1066-L1077、L1221-L1230、L1233-L1250、L1252-L1265、L1373-L1384、L1492-L1625、L1540-L1590、L1599、L1776-L1793、L1796-L1807、L1891-L1917、L1944-L1991、L1957-L1975、L2029-L2056、L2029-L2088、L2058-L2088、L2078-L2087、L2090-L2107、L2188-L2191 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_method.c#L25-L123) |
| `method.h` | L55-L69、L71-L77、L117-L132、L187-L210 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/method.h#L55-L69) |
| `vm_insnhelper.c` | L372-L416、L513-L547、L816-L828、L1981-L2028、L2096-L2150、L2096-L2169、L2393-L2401、L2395、L3498-L3511、L3896-L3917、L3909-L3917、L4152-L4168、L4212-L4216、L5199-L5213、L5231-L5324、L5905-L5913、L6181-L6233、L6275-L6295、L6442-L6465 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_insnhelper.c#L372-L416) |
| `vm_eval.c` | L332-L354、L370-L379、L863-L895、L1081-L1099、L2233-L2290、L2327-L2332、L2390-L2398、L2496-L2504 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_eval.c#L332-L354) |
| `vm_core.h` | L541、L560、L923-L931、L956-L967、L1090-L1095、L1408-L1414、L1521-L1524、L1529-L1534、L1735-L1750、L1759-L1768、L1993-L2007 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L541) |
| `include/ruby/internal/core/robject.h` | L51-L75 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/core/robject.h#L51-L75) |
| `variable.c` | L54、L69、L91、L617-L656、L1372-L1445、L1402-L1418、L1478-L1484、L1532、L1587-L1592、L1600-L1627、L1622-L1626、L1973-L1989、L1991-L1997、L2000-L2040、L2012-L2021、L2020、L2130-L2147、L2150-L2155、L2510-L2518、L3900-L3910、L3977-L4040、L4188-L4206、L4220-L4247、L4244-L4247、L4285-L4319、L4290-L4304、L4291、L4294、L4310-L4313、L4388-L4397、L4551-L4554、L4558-L4568、L4562-L4575、L4676-L4695 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/variable.c#L54) |
| `imemo.c` | L154-L179、L572-L595 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/imemo.c#L154-L179) |
| `insns.def` | L77-L99、L208-L230、L232-L256、L802-L825 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/insns.def#L77-L99) |
| `shape.c` | L561-L619、L600-L617、L1035-L1048 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/shape.c#L561-L619) |
| `compile.c` | L1971-L1980 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/compile.c#L1971-L1980) |
| `id_table.h` | L7-L17 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/id_table.h#L7-L17) |
| `id_table.c` | L16-L31、L30-L55、L85-L108、L97-L108、L175-L228、L230-L253、L272-L314、L391-L399、L410-L424、L452-L494、L496-L548、L551-L556 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/id_table.c#L16-L31) |
| `include/ruby/st.h` | L79-L97 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/st.h#L79-L97) |
| `st.c` | L139-L163、L1147-L1275 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/st.c#L139-L163) |
| `hash.c` | L550-L558、L762-L802 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/hash.c#L550-L558) |
| `vm_callinfo.h` | L612-L625 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_callinfo.h#L612-L625) |
| `vm.c` | L299-L313、L942-L955、L958-L966、L1367-L1381、L1820-L1828、L2110-L2124、L3912-L3914、L3982-L3986、L4083、L4976-L4989、L4982-L4989、L5161-L5168、L5171-L5177 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm.c#L299-L313) |
| `vm_insnhelper.h` | L132 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_insnhelper.h#L132) |
| `eval_intern.h` | L210-L219 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/eval_intern.h#L210-L219) |

<!-- source-index:end -->

## 参考

- [CRuby 的类是怎么构建出来的](/posts/cruby-class-building/)
- [Ruby 的 include、extend、prepend 与方法查找链](/posts/ruby-include-extend-prepend-lookup/)
- [YARV 字节码：指令流、操作数与 dispatch 循环](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/cruby-notes/03-bytecode.md)（ISeq / 栈帧 / 局部变量下标）
- CRuby 源码：`method.h`、`internal/class.h`、`shape.h`、`vm_method.c`、`vm_insnhelper.c`、`variable.c`、`class.c`、`insns.def`（commit `e83592ba14`）
