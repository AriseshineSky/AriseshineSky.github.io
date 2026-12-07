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
> 三篇之三：之一 [八个关键机制](/posts/cruby-eight-mechanisms/) / 之二 [怎么跑起来](/posts/cruby-runtime-pipeline/) / **本篇**。

## 零、两条路，一套数据结构

建一个类在 CRuby 里有两条入口：

- **Ruby 语法**：`class Foo; ...; end` —— 编译成 `defineclass` 指令，运行时由 `vm_define_class()` 处理。
- **C API**：`rb_define_class("Foo", rb_cObject)` —— 直接调 `class.c` 里的函数。

两条路最后都落到同一个函数：`rb_class_new()`（`class.c:971`）。也就是说**语法糖和 C API 没有分叉**，
C 扩展作者看到的行为和 Ruby 代码完全一致。

## 一、RClass 的内存布局：一半是对象，一半是扩展

类本身也是对象，所以开头是 `RBasic`（`flags` + `klass`）。类特有的部分在**独立的 `rb_classext_t`** 里
（`internal/class.h:133`）——这个"拆出去"的设计是为了让 `RClass` 保持小、让扩展字段可以整体换掉：

```c
struct rb_classext_struct {
    VALUE super;                  /* internal/class.h:81：父类 */
    struct rb_id_table *const_tbl;/* :84：常量表 */
    struct rb_id_table *callable_m_tbl;  /* 可调用方法（public/protected） */
    const VALUE origin_;          /* :109：iclass 链的"原始类"指针 */
    const VALUE refined_class;    /* :110：refinement */
    ...
};
```

四个字段撑起了 Ruby 的类系统：

| 字段 | 作用 | 对应你看到的现象 |
| --- | --- | --- |
| `super` | 父类 | `Foo.superclass` |
| `const_tbl` | 这个类/模块下定义的常量 | `Foo::BAR`、`Module#constants` |
| `callable_m_tbl` | 方法表（ID → method entry） | `Foo.instance_methods` |
| `origin_` | 指向"原始类"，用于 include/prepend 生成的 iclass | `ancestors` 里那些看不见的条目 |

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

于是"祖先链"其实是一条**混合链**：`RClass` 与 iclass 交替出现。`origin_` 字段就是用来从 iclass
找回到"My 是谁的 iclass"的——`class.c:1176` 附近的 `RCLASS_ORIGIN` 逻辑就是干这个的
（`origin[1] = RCLASS_ORIGIN(p)` 这类代码在调整整条链的 origin 指针）。

`prepend` 是同一个机制的镜像：iclass 插在**类的前面**，所以方法查找先命中模块。实测：

```console
$ ruby -e 'module P; def bar; :from_p; end; end
  class Foo; def bar; :from_foo; end; end
  Foo.prepend(P)
  p Foo.instance_method(:bar).owner, Foo.ancestors.first(3)'
P
[P, Foo, Object]
```

**`owner` 从 `Foo` 变成了 `P`，但 `Foo` 的方法还在**（它只是排到了后面）。这也是 `prepend` 比
`include` 更适合"包装已有实现"的原因：`super` 还能回调到类自己的版本。

方法表本身是 `rb_id_table`（ID → `rb_method_entry_t`，`method.h:55`；调用用的是 cme，
`method.h:63`）。插方法就是往这张表里写一条，所以 `define_method` 在运行时才确定方法名——它绕过的
只是"编译期知道名字"这一层，不是方法表的机制。

## 五、单例类：需要时凭空造一个

`obj.singleton_class` / `def self.foo` 用到的东西由 `class.c:2917` 的 `rb_singleton_class()` 实现：

- 每个对象有一个隐藏字段（`RBasic` 之外的 `flags` 里有一位 `FL_SINGLETON`）标记"这个类是单例类"；
- 对象第一次需要单例类时，分配一个 `RClass`，`klass` 指向对象的类，`super` 指向对象的类；
- 之后 `def self.foo` 就是把方法挂到单例类上。

```console
$ ruby -e 'class Foo; end; p Foo.singleton_class.ancestors.first(3), Foo.singleton_class.superclass'
[#<Class:Foo>, #<Class:Object>, #<Class:BasicObject>]
#<Class:Object>
```

单例类的 `superclass` 是"父类的单例类"，这就是类方法能继承的原因（`class B < A` 之后 `B.foo` 能找到
`A` 的单例方法）。

## 六、常量表：`class Foo::Bar` 与词法作用域

常量不是全局字典，而是**每个类/模块一张表**（`const_tbl`）。找常量时沿两条路径同时找：

1. **词法作用域链**（`cref`：编译期记录的嵌套模块）；
2. **祖先链**（`Foo.ancestors` 里每个类的 `const_tbl`）。

这两条路同时进行、谁先命中谁赢，就是"`Foo::BAR` 和 `BAR` 在类体里查的不一样"的原因。
`Object.const_source_location(:Foo)` 能告诉你常量定义在哪——它查的是常量表里存的 source location。

## 七、把两条路并成一张图

```
class Foo; include M; def bar; end; end
        │
        ├─ 编译：defineclass :Foo, <class:Foo>, 0   （vm_insnhelper.c:5924 处理）
        │
        ├─ vm_define_class → rb_define_class_id（class.c:1563）
        │                    └→ rb_class_new（class.c:971）
        │                         ├ 分配 RClass + rb_classext_t（internal/class.h:133）
        │                         ├ 建方法表（class.c:850）、常量表
        │                         └ super = Object
        ├─ include M → rb_include_module（class.c:1800）→ 生成 iclass 插进祖先链
        ├─ def bar → 方法表插入（class.c:229 的 rb_method_table_insert0）
        └─ end → 类体帧弹栈，defineclass 把类压回栈上作为表达式的值
```

## 结论速记

- 类对象 = `RBasic` + `rb_classext_t`（`super` / `const_tbl` / `callable_m_tbl` / `origin_` / `refined_class`）。
- `class Foo` 是一条 `defineclass` 指令（`vm_insnhelper.c:5924`），类体本身就是一段 ISeq。
- C API 三件套：`rb_define_class`（注册常量）→ `rb_define_class_id`（建类+继承）→ `rb_class_new`（分配）。
- 两条路最后都走 `rb_class_new`，所以 C 扩展的行为与 Ruby 代码完全一致。
- `include` 不改进 `superclass`，而是生成 iclass 插进祖先链（`origin_` 负责回指）。
- `prepend` 是同一个机制的镜像：模块排在类前面，`instance_method(:x).owner` 会变成模块。
- 单例类是"按需分配"的：`super` 指向父类的单例类，这就是类方法可继承的原因。
- 常量是每类一张表，查找走"词法作用域 + 祖先链"双路。

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@v4.0.3`](https://github.com/ruby/ruby/tree/v4.0.3)（CRuby 4.0.3（commit `85ddef263a`））。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `class.c` | L850 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/class.c#L850) |
| `class.c` | L971 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/class.c#L971) |
| `class.c` | L1176 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/class.c#L1176) |
| `class.c` | L2917 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/class.c#L2917) |
| `internal/class.h` | L133 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/internal/class.h#L133) |
| `vm_insnhelper.c` | L5924 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/vm_insnhelper.c#L5924) |
| `method.h` | L55 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/method.h#L55) |
| `method.h` | L63 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/method.h#L63) |

<!-- source-index:end -->
