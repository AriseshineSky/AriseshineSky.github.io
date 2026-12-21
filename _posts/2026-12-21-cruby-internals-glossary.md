---
title: "CRuby 内部术语地图：对象系统、shape、方法查找、GC 与 VM"
date: 2026-12-21 11:00:00 -0600
categories: [ruby, internals]
tags: [ruby, cruby, source-code, object-model, shape, method-lookup, gc, iseq, yjit]
description: >-
  把 CRuby 源码里最容易混在一起的术语串成一张地图：VALUE/RBasic/T_* 是对象系统，
  shape 是一棵把 ivar 名字变成固定下标的转移树，RClass + m_tbl + iclass 决定方法查找，
  ISeq/cfp/ep 承载执行，heap page + mark-sweep-compact + 写屏障支撑 GC。
  每个词给一句话定义、关键源码入口和可复制的探针。
---

> 源码：[ruby/ruby](https://github.com/ruby/ruby)，commit `e83592ba14`（`ruby 4.1.0dev`，2026-11-02）。
> 正文里的行号以该版本为准，文末有 permalink 索引；探针都用本机同一 commit 的 `./ruby` 跑出。
>
> 这是一张**术语地图**，不是单点深入。对应的详版：
> [方法存在哪、怎么找](/posts/cruby-methods-memory-model/)、
> [类对象结构](/posts/cruby-rclass-classext-singleton/)、
> [类与单例类](/posts/cruby-class-vs-singleton-class/)、
> [CRuby 的对象结构](/posts/cruby-object-rbasic-robject/)、
> [实例变量与 shape](/posts/cruby-ivar-shape-fields/)、
> [shape 系统的边界](/posts/cruby-shape-system/)、
> [执行上下文与帧链](/posts/cruby-execution-context-frames/)、
> [环境指针 ep](/posts/cruby-ep-environment-pointer/)、
> [块环境逃逸](/posts/cruby-block-env-escape/)、
> [CRuby GC 内部](/posts/cruby-gc-internals/)；
> 完整阅读路线见文末 [§十、下一步怎么读](#十下一步怎么读)。

## TL;DR

- **Ruby 的值统一是 `VALUE`**——一个和指针同宽的无符号整数，不是指针；64 位 Linux（LP64）上是 `unsigned long`，8 字节 / 64 位。`nil/true/false`、Fixnum、Flonum、静态 symbol 直接编码在字里；其余才是 GC 堆上的对象，开头固定是 `RBasic { flags, klass }`，`flags` 低 5 位是 `T_*` 类型（`include/ruby/internal/value.h:102-110`、`include/ruby/internal/core/rbasic.h:81-92`、`include/ruby/internal/value_type.h:113-146`）。
- **ivar 不靠哈希表存**。每个对象有一个 32 位的 `shape_id`：低 19 位是 shape 树节点下标，高 13 位还编码容量、frozen、complex、物理布局。shape 树每插一个 ivar 长一个节点，节点里的 `next_field_index - 1` 就是字段下标；所以 `@a,@b` 和 `@b,@a` 是两条分支，第 9 个变体会退化成 `st_table`（`shape.h:23-38`、`shape.h:115-125`、`shape.c:893-907`）。
- **类不是胖结构体，而是 `RClass` + `rb_classext_t` 两半**。方法表 `m_tbl`、常量表 `const_tbl`、方法缓存 `cc_tbl`、`fields_obj`、`super`、`origin_` 都在紧挨着的 classext 里；`include` 插一个共享模块 `m_tbl` 的 `T_ICLASS`，`prepend` 先把类自己的 `m_tbl` 搬进 origin iclass 再插模块。类方法住在类对象的单例类里（`internal/class.h:39-102`）。
- **方法查找先看 receiver 的 `klass`，再看调用点的内联缓存，最后才走 `RCLASS_SUPER` 循环**：`CLASS_OF(recv)` → `cd->cc`（`rb_callcache`：klass + cme + 调用处理器）→ 类级 `cc_tbl` → `search_method0` 沿祖先链查 `m_tbl`。`super` 不看 receiver：它从当前帧保存的方法项 `me` 出发，用 `me->def->original_id` 和 `RCLASS_SUPER(RCLASS_ORIGIN(me->defined_class))` 继续找（`vm_insnhelper.c:2379-2390`、`vm_method.c:1891-1917`、`vm_insnhelper.c:5231-5281`）。
- **代码是 ISeq，执行靠帧**：Prism AST 编译成 ISeq（字节码 `iseq_encoded` + 局部变量表 + catch table + 内联缓存槽 `call_data`）；每个栈帧 `rb_control_frame_t` 有 `pc/sp/iseq/self/ep`，局部变量就在 `ep` 指向的槽里；`rb_execution_context_t` 把栈、帧链和当前 Fiber 串起来（`vm_core.h:440`、`vm_core.h:956-967`、`vm_core.h:1090-1103`）。
- **GC 是分页的 mark-sweep-compact**：对象住在 64 KiB 的 `heap_page` 里，页面维护 mark/remembered/shareable 位图；默认 GC 支持分代（minor/major）、增量标记、写屏障和可选的 compaction，并通过 `gc/gc_impl.h` 允许替换实现（MMTk 是实验实现）。Ractor 跨对象空间时靠 `RUBY_FL_SHAREABLE` 和 shareable/shrf 位图（`gc/README.md:5-8`、`gc/default/default.c:1145-1190`）。

<details markdown="1">
<summary>English · TL;DR</summary>

A Ruby value is a machine-word `VALUE`: immediates encode their value directly, heap objects start with `RBasic { flags, klass }` where the low bits of `flags` hold the `T_*` type. Instance variables are not hashed: a 32-bit `shape_id` packs a shape-tree node index plus capacity, frozen, complex and physical-layout bits. Each shape node is one ivar insertion, and `next_field_index - 1` is the slot index, so insertion order creates different branches.

Classes are split into `RClass` plus an adjacent `rb_classext_t` holding `m_tbl`, `const_tbl`, `cc_tbl`, `fields_obj`, `super` and `origin_`. `include` inserts a `T_ICLASS` sharing the module's `m_tbl`; `prepend` first moves the class's own table into an origin iclass. Method lookup goes receiver class → per-call-site `rb_callcache` → class `cc_tbl` → `search_method0` over `RCLASS_SUPER`; `super` starts from the frame's method entry and `RCLASS_SUPER(RCLASS_ORIGIN(me->defined_class))`.

Code compiles from Prism AST to ISeq (bytecode plus local table, catch table and inline-cache slots) and runs in `rb_control_frame_t` frames with `pc/sp/iseq/self/ep`, owned by an execution context/fiber. The default GC is a paged mark-sweep-compact collector with generations, incremental marking, write barriers, optional compaction and a modular-GC interface. Ractors cross object spaces through shareable objects and shareable/shrf bitmaps.

</details>

## 零、先给整张地图

读 CRuby 源码最容易迷路的地方，是同一个词在不同层出现：`klass`、`shape`、`frame`、`mark` 都既是数据结构名，又指一套机制。先按「它回答哪个问题」分层：

| 层 | 回答的问题 | 关键类型 | 源码入口 |
| --- | --- | --- | --- |
| 前端 | 这段文本长什么样 | Prism AST | `prism_compile.c:661` |
| 编译产物 | 怎么执行 | ISeq / YARV 字节码 | `vm_core.h:440`、`vm_core.h:610` |
| 对象系统 | 值是什么、ivar 放哪 | `VALUE`、`RBasic`、`RObject` | `include/ruby/internal/value.h:40`、`include/ruby/internal/core/robject.h:51-75` |
| 形状系统 | ivar 的顺序、下标、容量 | `rb_shape`、`shape_id` | `shape.h:115-125`、`shape.c:893-907` |
| 类与方法 | 名字解析成哪个方法 | `RClass`、`rb_classext_t`、`m_tbl`、`cc_tbl` | `internal/class.h:39-102`、`vm_method.c:1891-1917` |
| 执行 | 现在跑到哪、局部变量在哪 | `rb_control_frame_t`、`ep`、`ec` | `vm_core.h:956-967`、`vm_core.h:1090-1103` |
| 内存 | 什么时候回收、怎么回收 | `heap_page`、mark/remembered 位图 | `gc/default/default.c:1145-1190` |
| 加速与并发 | 怎么更快、怎么并行 | 内联缓存、YJIT/ZJIT、GVL、Ractor、Fiber | `vm_callinfo.h:292-310`、`vm.c:538-580` |

一句话串起来：

> Ruby 代码编译成一串 ISeq 指令；每条指令在当前栈帧里对 `VALUE` 操作；`VALUE` 要么是立即数，要么指向以 `RBasic` 开头的堆对象；对象的行为由 `klass` 出发的方法查找决定；对象的 ivar 布局由 `shape` 描述；所有堆对象由 GC 统一管理。

下面按这个顺序逐层拆词。

## 一、对象系统：`VALUE`、`RBasic`、`T_*`

### 1.1 `VALUE` 不是指针

C 扩展拿到的 Ruby 对象统一是 `VALUE`，它不是指针，而是和指针同宽的无符号整数：64 位 Linux（LP64）上 `sizeof(long) == sizeof(void *) == 8`，预处理器走 `SIZEOF_LONG == SIZEOF_VOIDP` 这一支，typedef 成 `unsigned long`（`include/ruby/internal/value.h:102-110`），即 **8 字节 / 64 位（两个 32 位字）**；Windows 64 位（LLP64）的 `long` 只有 4 字节，会落到 `unsigned LONG_LONG`（`include/ruby/internal/value.h:112-121`）。它只有两种形态：

1. **立即值（immediate / special const）**：值直接编码在字里，堆上没有对象；
2. **堆对象**：`VALUE` 是 GC 堆里一个对齐槽位的地址。

64 位、开启 `USE_FLONUM` 时，低位编码是这样（`include/ruby/internal/special_consts.h:97-106`）：

```text
false  = 0x00      nil = 0x04      true = 0x14      undef = 0x24
Fixnum = (n << 1) | 1
Flonum = 指针里的几位旋转编码 double
Symbol = 0x0c 标记的静态 symbol
```

所以 `object_id` 在很多情况下就是把这些位直接读出来：

```console
$ ./ruby -e 'p [1.object_id, 1.0.object_id, true.object_id]'
[3, -36028797018963966, 20]
```

`1` 的 `object_id` 是 `3`，因为 Fixnum 编码是 `(1 << 1) | 1`；`true` 是 `0x14 = 20`；Flonum 的 `object_id` 是个巨大的负数。这直接解释了两件事：小整数运算不分配；`object_id` 不是持久化的唯一 ID——立即值才有“值即 id”的性质（同一个值永远同一个 ID），堆对象每个实例 ID 不同，且不同进程也不同。

立即值没有 `klass` 字段，那 `nil.class` 怎么来的？`CLASS_OF` 对立即值做了分支兜底（`include/ruby/internal/globals.h:173-196`）：`false/nil/true` 分别返回 `FalseClass/NilClass/TrueClass`，Fixnum 返回 `Integer`，静态 symbol 返回 `Symbol`，Flonum 返回 `Float`。只有堆对象才读 `RBasic.klass`。

### 1.2 堆对象的前缀：`RBasic`

所有堆对象开头都是：

```c
struct RBasic {
    VALUE flags;
    const VALUE klass;
};
```

`flags` 不是只存类型：分代晋升位 `RUBY_FL_PROMOTED`、frozen、WB protected、shareable，以及低 5 位的 `T_*` 类型位都在里面；mark 位不在 `flags`，而在 `heap_page` 的 `mark_bits` 位图里（`gc/default/default.c:1177-1191`）。`klass` 是它的类，C 里声明成 `const`；普通对象在 Ruby 层不能换类，但 `RBasic.klass` 会在第一次创建单例类时被 `make_singleton_class` 改写成新的单例类（见 [类与单例类](/posts/cruby-class-vs-singleton-class/)）。

`RBasic` 是堆对象的**公共头**，不是对象标识（identity）：对象身份由 `VALUE` 槽位地址表达，`object_id` 从它派生；`RBasic` 只回答「这个堆槽位的开头长什么样、它的类是谁」。实例侧的 `RObject` 身体、分配路径与 `object_id` 细节见 [CRuby 的对象结构](/posts/cruby-object-rbasic-robject/)。

`T_*` 类型枚举定义了对象在 C 层的“具体形态”，例如 `T_OBJECT` 是普通 `RObject`，`T_STRING` 是 `RString`，`T_CLASS`/`T_MODULE` 都是 `RClass`，`T_ICLASS` 是 include 产生的隐藏类，`T_IMEMO` 装 ISeq、方法项、callcache 这类 VM 内部对象（`include/ruby/internal/value_type.h:113-146`）。`T_NONE` 是已回收槽位，`T_MOVED` 是 compaction 期间的转发标记，之后讲 GC 会再遇到。

普通对象 `RObject` 的身子是 `RBasic` + 一块字段区：

```c
struct RObject {
    struct RBasic basic;
    union {
        VALUE ary[1];   // ivar 内嵌在对象槽里
        VALUE extended; // 太大或太复杂时指向外部 fields 对象
    } as;
};
```

ivar 少的时候直接内嵌在对象槽位里；分配器按槽位大小算出可容纳的内嵌字段容量（`rb_shape_capacity_for_slot_size`，`shape.h:356-364`），ivar 太多、或者对象太复杂，就退化成 `as.extended` 指向另一块 `imemo_fields`（`include/ruby/internal/core/robject.h:51-75`，详见 [实例变量存在哪](/posts/cruby-ivar-shape-fields/)）。这也是为什么「一切皆对象」不等于「一切一样大」：CRuby 的堆槽位是变长的。

### 1.3 类也是对象

`Class` 和 `Module` 的实例在 C 层都是 `RClass`（`T_CLASS` / `T_MODULE`），所以类本身也有 `RBasic`、也有 `klass` 指针。一个类对象的 `klass` 指向它的**单例类**（singleton class）；类方法就住在这个单例类的 `m_tbl` 里，`def self.foo` 的 `Method#owner` 是 `#<Class:Foo>`。

Ruby 层的 `obj.class` 会故意跳过单例类与 `T_ICLASS`，返回“你眼里”的类；而 VM 里的 `CLASS_OF(obj)` 返回的是 `RBasic.klass`，extend 之后它就是单例类。这两个词不要混，展开见 [类对象结构](/posts/cruby-rclass-classext-singleton/) 与 [类与单例类](/posts/cruby-class-vs-singleton-class/)。

## 二、Shape 系统：ivar 怎么从名字变成下标

### 2.1 要解决的问题

如果每个对象都用一个哈希表存 `@x => value`，读一个 ivar 要做一次哈希查找，还多一次内存分配。Shape 的思路是把「ivar 名字集合 + 插入顺序」规范化成一棵树上的节点，对象只存一个 32 位的 `shape_id`；读 `@x` 时沿着 shape 树找到字段下标，然后直接按 `对象地址 + 下标` 取槽位。

`shape_id` 的 32 位被拆成几段（`shape.h:23-38`）：

```text
0-18   shape 树节点下标（最多 2^19 个节点）
19-25  内嵌字段容量（7 位）
26     complex：退化成 st_table
27     frozen：只读
28     has_object_id：有过 object_id 转移
29-30  物理布局：RObject / RClass / extended / other
```

64 位平台上，这 32 位塞在 `RBasic.flags` 的高 32 位里；32 位平台才多一个独立的 `shape_id` 字段（`include/ruby/internal/core/rbasic.h:58-62`、`shape.h:154-164`）。所以 `flags` 既是 GC/frozen 标志的来源，也是 shape 的存放处——改 shape 就是改对象头。

### 2.2 Shape 树：每个节点是一次 ivar 插入

`rb_shape_t` 的关键字段（`shape.h:115-125`）：

- `edges`：从当前节点出发、按 ivar ID 索引的孩子表（单孩子时用标记压缩，多孩子才建 `id_table`）；
- `edge_name`：从父节点走到当前节点用的是哪个 ivar 名字；
- `parent_offset`：父节点是谁；
- `next_field_index`：下一个可用的字段下标，`RSHAPE_INDEX = next_field_index - 1`；
- `capacity`：当前布局的槽位容量；
- `type`：`SHAPE_ROOT` / `SHAPE_IVAR` / `SHAPE_OBJ_ID`。

插入一个 ivar 就走 `rb_obj_shape_transition_add_ivar`：拿对象的当前 shape，查/建「加这个 ivar」的子节点；成功就把对象迁移到新节点，失败（变体太多或容量到顶）就转到 complex 布局（`shape.c:893-907`）。每个类最多容忍 `SHAPE_MAX_VARIATIONS = 8` 个 shape 变体，达到上限会转成 `st_table` 并打性能警告（`shape.h:99`、`shape.c:755-800`）。

因为节点是按插入顺序展开的，`@a, @b` 和 `@b, @a` 是树上的两个不同分支，字段下标也不同。用 `RubyVM.stat(:next_shape_id)` 可以直接看到新节点的产生：

```console
$ ./ruby -e '
p RubyVM.stat(:next_shape_id)
class P1; def initialize; @a = 1; @b = 2; end; end
P1.new
p RubyVM.stat(:next_shape_id)
class P2; def initialize; @b = 2; @a = 1; end; end
P2.new
p RubyVM.stat(:next_shape_id)'
11
13
15
```

两次都是新建两个转移节点，但第二条路径不共享第一条的节点——所以是 13、15，而不是 13、14。实际项目里「同一个类的实例按不同顺序赋 ivar」会让 shape 树分叉、缓存不友好，这也是「在 `initialize` 里一次性按固定顺序定义所有 ivar」这条建议的底层原因。

再记两个和 shape 强相关的特性：

- **`freeze`**：仍会在 `flags` 里置 `RUBY_FL_FREEZE`，同时在 `shape_id` 里置 `FROZEN` 位；两者都不产生新 shape 节点（`variable.c:2098-2118`）；
- **`object_id`**：会走一次 `SHAPE_OBJ_ID` 转移，占掉字段 0，之后的 ivar 下标整体后移。

这两点的版本差异和 T_CLASS 的特殊布局在 [shape 系统的边界](/posts/cruby-shape-system/) 里细讲，这里只要知道：**shape 同时描述字段顺序、容量和几个对象级标志位，不只是“字段名的集合”**。

## 三、类、模块与方法查找

### 3.1 `RClass` + `rb_classext_t`

`RClass` 本身很小：`RBasic` + `object_id`；真正的家当在紧跟着分配的 `rb_classext_t` 里（`internal/class.h:90-102`）。在 64 位平台上这个组合必须 ≤ 256 字节，好塞进固定 size class（`internal/class.h:104-108`）。

`rb_classext_t` 的关键字段（`internal/class.h:39-86`）：

| 字段 | 作用 |
| --- | --- |
| `m_tbl` | 实例方法表：`ID -> rb_method_entry_t*` |
| `const_tbl` | 常量表：`ID -> rb_const_entry_t *`（含值、可见性、定义位置） |
| `callable_m_tbl` | 补全了 `defined_class` 的方法项缓存 |
| `cc_tbl` | 类级方法调用缓存：`ID -> { cme, cc... }` |
| `super` | 祖先链上的下一站（可能是类、模块或 `T_ICLASS`） |
| `origin_` | 这个类自己的“原始”节点；空的话等于自己 |
| `fields_obj` | 类自身的 ivar（以及其他内部属性）的底层 fields 对象 |
| `cvc_tbl` | 类变量查找缓存：记录类变量落在哪个 target 上，不是值本身 |
| union | 按普通类 / 单例类 / iclass 分身的联合体 |

注意 `class` / `singleton_class` / `iclass` 的 union 三选一：普通类用 `as.class`（`allocator` / `classpath`），单例类用 `as.singleton_class`（`attached_object` / `reserved`），iclass 用 `as.iclass`（`includer` / `refinement_iclasses`）——三条分支共用同一块存储，普通类并不会去读 `attached_object`（那一格与 `allocator` 重叠）。`RCLASS_BOXABLE` 的内置类还会分配更大的 `RClass_boxable`（多一个 `box_classext_tbl`）。`RClass` 的关键字段与 `m_tbl` 的细节见 [类对象结构](/posts/cruby-rclass-classext-singleton/) 和 [方法存在哪、怎么找](/posts/cruby-methods-memory-model/)。

### 3.2 `m_tbl`、方法项与方法体

`m_tbl` 是 `rb_id_table`（ID 的开放寻址表），值是一个方法项：

```c
typedef struct rb_method_entry_struct {
    VALUE flags;                 // 可见性等
    VALUE defined_class;         // 方法在哪个类/iclass 上被找到
    struct rb_method_definition_struct *def; // 方法体
    ID called_id;
    VALUE owner;
} rb_method_entry_t;
```

`rb_callable_method_entry_t` 是同一组字段的“可调用”版本，`defined_class` 是 `const`（`method.h:55-69`）。方法体 `def` 用引用计数共享：alias、改可见性、模块方法补全可以产生多个 entry 指向同一个 `def`。`def->type` 区分 Ruby 方法（`ISEQ`）、C 方法（`CFUNC`）、`attr_reader`（`IVAR`）、`attr_writer`/`attr_accessor`（`ATTRSET`）、`define_method`（`BMETHOD`）、alias、`method_missing` 包装、refinement 等（`method.h:117-132`）。方法项的 `flags` 里可见性位在 `IMEMO_FL_USER0|USER1`，不是最低两位。

**include / prepend / origin** 是方法查找的另一半：

- `include M`：创建一个 `T_ICLASS` 插进祖先链，iclass 的 `m_tbl` 直接指向模块的 `m_tbl`（`class.c:1697-1703`、`class.c:1737-1744`）。所以 `M` 的方法不复制，改模块方法对所有 includer 生效。
- `prepend M`：先调用 `ensure_origin`，把类自己的 `m_tbl` 搬进一个 origin iclass，再把 `M` 插到类前面（`class.c:1970-1991`、`class.c:1996-2010`）。这保证 `prepend` 的模块排在类自己的方法之前，而类自己的方法还能靠 `origin` 被找到。
- 读链的两个宏：`RCLASS_SUPER(c)` 取下一站，`RCLASS_ORIGIN(c)` 取原始节点，`RCLASS_M_TBL(c)` 取方法表（`internal/class.h:204-213`）。

`super` 之所以需要 `origin`，是因为它从「当前方法项所在的类」往祖先链后面走，而不是从 receiver 的类重新开始。`include` / `extend` / `prepend` 的 Ruby 视角见 [include、extend、prepend 与方法查找链](/posts/ruby-include-extend-prepend-lookup/)，`super` 的逐帧过程见 [方法存在哪、怎么找](/posts/cruby-methods-memory-model/)。

### 3.3 一次方法调用发生了什么

以 `obj.foo(1)` 为例：

1. **找 receiver 的类**：`CLASS_OF(recv)`；如果 `recv` 是立即值，走上一节的映射。
2. **查调用点内联缓存**：每条 `send` 指令的 `call_data` 里有 `ci`（调用信息：方法名、参数个数、标志）和 `cc`（`rb_callcache`）。`vm_search_method_fastpath` 先看 `cd->cc` 是否命中当前 `klass`；命中就直接取缓存的调用处理器（`vm_insnhelper.c:2379-2390`、`vm_callinfo.h:292-310`）。
3. **慢路径查类级缓存**：miss 时走 `rb_vm_search_method_slowpath`（`vm_insnhelper.c:2263`），最终到 `callable_method_entry_or_negative`（`vm_method.c:2109-2169`，`rb_callable_method_entry` 在 `:2188` 转发到这里）。它先无锁读类的 `cc_tbl`（`ID -> rb_class_cc_entries`）；没有或已失效才拿 VM 锁，调用 `search_method`。
4. **沿祖先链查 `m_tbl`**：`search_method0` 就是一行循环：

   ```c
   for (; klass; klass = RCLASS_SUPER(klass)) {
       if ((me = lookup_method_table(klass, id)) != 0) break;
   }
   ```

   找到时把当时的 `klass` 写进 `defined_class`（`vm_method.c:1891-1917`）。找不到则生成一个 negative cme，供后续快速返回 `NoMethodError`（`vm_method.c:2090-2107`）。
5. **分发**：`vm_sendish` 拿到 `cc` 后调用 `vm_cc_call(cc)(ec, cfp, &calling)`，由缓存里的 handler 执行具体的调用路径（`vm_insnhelper.c:6364-6396`）。

`rb_callcache` 同时缓存 `klass`、`cme_` 和 `call_`（一个 `vm_call_handler` 函数指针）；如果 `foo` 被重定义、undef 或删除，方法缓存失效会沿 `cc_tbl`、`m_tbl`、`callable_m_tbl` 和旧 callcache 传播，并把 `METHOD_ENTRY_INVALIDATED` 置上，下一次调用自然回落到慢路径（`vm_callinfo.h:292-310`、`vm_method.c:314-320`）。

### 3.4 `super` 从当前方法项出发

`super` 的查找不重新从 receiver 开始。`vm_search_super_method` 从当前帧拿到方法项 `me`，用：

- 方法名 `me->def->original_id`（所以 alias 之后 `super` 仍找原名）；
- 起点 `RCLASS_SUPER(RCLASS_ORIGIN(me->defined_class))`（当前方法项的定义类，先回到 origin，再往上一层）。

见 `vm_insnhelper.c:5231-5281` 和 `vm_insnhelper.c:5199-5213`。这个设计让 `prepend`、`include`、alias 下的 `super` 语义仍然稳定。

拿一个包含 `include` 和 `prepend` 的例子验证：

```console
$ ./ruby -e '
module M
  def greet = "M"
end
module P
  def greet = "P->" + super
end
class A
  def greet = "A"
end
class B < A
  include M
  prepend P
end
p B.ancestors
p B.new.greet
p B.instance_method(:greet).owner
p B.new.method(:greet).owner'
[P, B, M, A, Object, Kernel, BasicObject]
"P->M"
P
P
```

`B.ancestors` 是 `[P, B, M, A, ...]`：`P#greet` 调 `super`，从 `P` 的 `defined_class` 往后走，先跳过 `B`（没有 `greet`）再到 `M`，所以输出 `"P->M"` 而不是 `"P->A"`。`owner` 是 `P`，说明方法来自 prepend 的模块。这也是为什么单看 `superclass` 不够，方法查找看的是 `ancestors`/`RCLASS_SUPER` 链。

## 四、常量与词法作用域

常量不是全局一张哈希表。每个类/模块的 `const_tbl` 存在 `rb_classext_t` 里，查找入口是 `rb_const_get_0`，它经 `rb_const_search`（负责 Object 回退）调到 `rb_const_search_from`；后者先沿当前类和 `RCLASS_SUPER` 链查，遇到 `T_ICLASS` 时用 `RBASIC(tmp)->klass` 回到模块本体查，遇到有 origin 的类则跳过（让 prepended 模块优先），支持 `autoload` 和 `const_missing`（`variable.c:3377-3464`）。常量查找与词法作用域的逐项拆解见 [方法存在哪、怎么找](/posts/cruby-methods-memory-model/)。

而「写在代码里的 `FOO` 去哪找」由**词法作用域**决定，C 层用 `rb_cref_t` 表示：一个指向外层的链，带着 `klass_or_self`、refinements、scope visibility（`method.h:45-51`）。`Module.nesting`、`module A; class B; FOO; end; end` 的行为都来自这串 cref，而不是运行时栈。

编译期还为常量路径生成内联缓存：`iseq_inline_constant_cache` 保存路径 segments（如 `FOO::BAR`），`entry` 里有 `value`、填充时的 `ic_cref`、以及所属 Ractor（`vm_core.h:261-290`）。`opt_getconstant_path` 命中时直接返回缓存值；常量被重新赋值/删除时缓存失效。`RubyVM.stat` 里的 `constant_cache_invalidations` 和 `constant_cache_misses` 就是这两个计数。

## 五、ISeq、字节码与栈帧

### 5.1 从源码到 ISeq

4.x 默认前端是 Prism：它把源码解析成 AST；编译入口 `pm_compile_node` 是一个按节点类型分派的大 `switch`（`prism_compile.c:661`），作用域入口 `pm_iseq_new_with_opt` 把 AST 包成 ISeq（`iseq.c:1284-1290`）。每个方法、block、类体、顶层代码各自对应一个 ISeq。整条流水线见 [CRuby 运行时流水线](/posts/cruby-runtime-pipeline/)，字节码与 ISeq 的细节见 `cruby-notes/` 第 2–4 章。

ISeq 在 C 层是 `T_IMEMO` 对象（`rb_iseq_struct`，`vm_core.h:610-613`），指向 `rb_iseq_constant_body`（`vm_core.h:440`）。里面最重要的东西：

- `iseq_encoded`：指令字 + 操作数的扁平数组；
- `local_table`：编译期就定好的「槽号 → 局部变量名（ID）」数组，槽号就是下标（`vm_core.h:541`）；
- `param`：参数布局（lead/opt/rest/post/kw/block）；
- `catch_table`：异常/`break`/`next` 的跳转表；
- `is_entries` 与 `call_data`：内联常量/ivar/方法缓存槽（`vm_core.h:555-556`）；
- `insns_info`：行号、TracePoint 事件位置。

看一个方法：

```console
$ ./ruby -e 'def demo(n) = n * 2
puts RubyVM::InstructionSequence.of(method(:demo)).disasm'
== disasm: #<ISeq:demo@-e:1 (1,0)-(1,19)>
local table (size: 1, argc: 1 [opts: 0, rest: -1, post: 0, block: -1, kw: -1@-1, kwrest: -1])
[ 1] n@0<Arg>
0000 getlocal_WC_0                          n@0                       (   1)[Ca]
0002 putobject                              2
0004 opt_mult                               <calldata!mid:*, argc:1, ARGS_SIMPLE>[CcCr]
0006 leave                                  [Re]
```

指令定义在 `insns.def`；`vm_exec_core` 是执行循环（`vm_exec.c:45`）。通用 `getlocal` 的 C 实现是 `*(vm_get_ep(GET_EP(), level) - idx)`（`insns.def:77-85`），`getlocal_WC_0` 是 `level=0` 的特化形式——局部变量就是 `ep` 环境指针下面的一段槽位。`opt_mult` 操作数里的 `<calldata!mid:*...>` 就是调用点内联缓存；方括号里的 `[Ca]`/`[CcCr]`/`[Re]` 是该指令挂的 TracePoint 事件位（`RUBY_EVENT_CALL` / `C_CALL|C_RETURN` / `RETURN`，打印逻辑见 `iseq.c:2929-2946`），不是 backtrace 标记。

### 5.2 帧、环境指针与执行上下文

执行时每个调用对应一个 `rb_control_frame_t`：

```c
typedef struct rb_control_frame_struct {
    const VALUE *pc;        // 下一条指令
    VALUE *sp;              // 栈顶
    const rb_iseq_t *_iseq; // 当前 ISeq
    VALUE self;             // 当前 self
    const VALUE *ep;        // 环境指针：局部变量/外层变量
    const void *block_code; // block 的代码
    void *jit_return;       // JIT 返回地址
} rb_control_frame_t;
```

见 `vm_core.h:956-967`。`self` 在帧里，不在 `ep` 的局部变量槽里；`ep` 负责局部变量和块捕获的外层环境。

帧链挂在 `rb_execution_context_t` 上：它持有 `vm_stack`、当前 `cfp`、中断标志、`fiber_ptr`、`thread_ptr`、Fiber 局部存储等（`vm_core.h:1090-1103`）。`ec`、`vm_stack`、`cfp` 的完整拆解见 [执行上下文与帧链](/posts/cruby-execution-context-frames/)，Thread 和 Fiber 的 C 层差别见 [Fiber C 内部](/posts/ruby-fiber-c-internals/)：Thread 是 OS 线程 + GVL 的所有者，Fiber 是在同一个线程里切换的协作式执行上下文，有自己的栈（`cont.c:281`）。块逃逸时环境从栈搬到堆、`ep` 与 `captured_block` 的关系，在 [环境指针 ep](/posts/cruby-ep-environment-pointer/) 和 [块环境逃逸](/posts/cruby-block-env-escape/) 里有逐行拆解。

## 六、GC：页面、位图、分代与写屏障

### 6.1 堆是按页组织的

默认 GC 的算法是 **mark-sweep-compact**（`gc/README.md:5-8`）；同时 CRuby 通过 `gc/gc_impl.h` 抽象出模块化 GC 接口，MMTk 是仓库里的实验实现（`gc/gc_impl.h:54-60`）。默认实现把堆切成 64 KiB 的页面（`gc/default/default.c:1009-1011`、`gc/default/default.c:1086-1087`），每页有固定的 `slot_size` 和 `total_slots`，对象分配在槽位里；页面还带 mark/marking/remembered/shareable 等位图（`gc/default/default.c:1145-1190`）。对象分配入口是 `rb_gc_impl_new_obj`（`gc/gc_impl.h:80-81`）。GC 的完整机制见 [CRuby GC 内部](/posts/cruby-gc-internals/) 与 [ISMM 2025：重做 CRuby GC](/posts/ismm2025-reworking-cruby-gc/)。

关键术语：

- **RVALUE / slot**：GC 堆里的槽位；对象就住在槽位里，槽位大小可变；
- **heap page**：一组槽位的容器，位图按页管理；
- **mark**：从根（VM 栈、帧链、全局变量、类表、注册的 C 全局地址等）出发遍历可达对象，把 mark 位图置位（`gc_mark`，`gc/default/default.c:6485`）；
- **sweep**：扫描页面，回收未标记槽位，把空闲区域串成 `free_region`（`gc_sweep`，`gc/default/default.c:6142`）；
- **lazy sweeping**：不一定要在一次暂停里扫完，后续分配可以继续推进 `gc_sweep_continue`；
- **compact**：移动存活对象、压缩页面碎片，移动期间旧位置写 `T_MOVED` 转发（`include/ruby/internal/value_type.h:143`）；`GC.compact` 是显式入口。

### 6.2 分代、增量标记与写屏障

默认 GC 不是每次都全量扫：

- **minor GC / major GC**：对象有 2 位年龄，存活足够久被提升为 old（`RVALUE_OLD_AGE 3`，`gc/default/default.c:1135-1137`）。minor GC 只从 young 对象和 remembered 的 old 对象出发标记；major GC 做全量标记。
- **增量标记（incremental marking）**：把标记拆成小步，在分配之间推进，降低单次停顿。
- **写屏障（write barrier）**：当程序修改对象引用时，`rb_gc_impl_writebarrier` 根据当前是分代还是增量标记，把边记录进 remembered 位图或补标（`gc/default/default.c:8560-8605`）。这就是为什么 `a.x = b` 不只是普通赋值——C 扩展必须用 `RB_OBJ_WRITE` / `rb_gc_writebarrier` 而不是裸赋值，否则老对象指向新对象的边可能被 young GC 漏掉。
- **WB unprotected**：有些对象（或 C 扩展直接持有的结构）不遵守写屏障协议，GC 会用更保守的方式处理；`RUBY_FL_WB_PROTECTED` 记录状态（`include/ruby/internal/fl_type.h:186`）。

观察 GC 的常用入口：

```console
$ ./ruby -e '
p GC.stat.slice(:count, :minor_gc_count, :major_gc_count, :heap_live_slots, :total_allocated_objects)
a = Array.new(100_000) { |i| "s#{i}" }
p GC.stat.slice(:count, :minor_gc_count, :major_gc_count, :heap_live_slots, :total_allocated_objects)
p GC.latest_gc_info.slice(:major_by, :gc_by, :state)'
{count: 0, minor_gc_count: 0, major_gc_count: 0, heap_live_slots: 8437, total_allocated_objects: 8437}
{count: 5, minor_gc_count: 4, major_gc_count: 1, heap_live_slots: 118607, total_allocated_objects: 208455}
{major_by: nil, gc_by: :newobj, state: :sweeping}
```

分配 10 万个字符串触发了 4 次 minor + 1 次 major；最后 `state: :sweeping` 说明 lazy sweeping 还没扫完。线上排查内存问题时，`GC.stat` 的 `heap_live_slots`、`major_gc_count`、`total_allocated_objects` 和 `GC.latest_gc_info` 的触发原因比「调大 heap」更有信息量。

### 6.3 Ractor 与对象空间

Ractor 之间默认不能共享可变对象；能跨 Ractor 的必须是 shareable（冻结/不可变或通过 `Ractor.make_shareable` 转换）。底层用 `RUBY_FL_SHAREABLE` 和一个遍历标记（`ractor.c:2011-2018`、`include/ruby/internal/fl_type.h:253`）。4.1 的默认 GC 支持 per-Ractor objspace（`rb_gc_impl_multi_objspace_p` 返回 true，`gc/default/default.c:9607-9611`），所以页面位图里还有 `shareable_bits` 和 `shref_bits`，写屏障在 shareable 对象指向不可共享对象时更新 shref（`gc/default/default.c:8560-8605`）。单对象空间实现（如 MMTk）则用另一种方式维护跨 Ractor 根。

## 七、JIT 与并发术语

- **YJIT**：用 Rust 写的 JIT，热 ISeq 达到调用阈值后编译成本地代码（`vm.c:538-550`、`yjit.c:360`）；依赖内联缓存和 `rb_callcache`，方法失效时通过 `rb_yjit_cme_invalidate` 通知 JIT。
- **ZJIT**：下一代 JIT，流程是先按 profile 阈值把指令重写成 `zjit_*` 收集类型信息，再按调用阈值编译（`vm.c:568-580`、`zjit.c:155`）。
- **GVL（Global VM Lock）**：CRuby 线程模型里，一个线程必须持有 GVL 才能执行 Ruby 代码；阻塞操作（IO 等）和某些 C 函数会释放 GVL，让其他线程跑（`thread.c:31-40`）。所以 Ruby 线程适合 IO 并发，不是 Ruby 代码的 CPU 并行。
- **Ractor**：隔离的 Actor，通过消息传递和 shareable 对象交互；有独立对象空间后可以真正并行，代价是共享规则更严格。
- **Fiber**：线程内的协作式执行单元，有自己的栈和 `ec`，适合实现非阻塞 IO 调度（Fiber Scheduler）。Fiber 的 C 结构见 [Fiber C 内部](/posts/ruby-fiber-c-internals/)，调度器钩子见 [Fiber Scheduler 的 C 层桥接](/posts/ruby-fiber-scheduler-c-internals/)。

## 八、术语速查表

| 术语 | 一句话 | 关键位置 |
| --- | --- | --- |
| `VALUE` | 一个与指针同宽的无符号整数（64 位 Linux 是 `unsigned long`，8 字节），可能是立即值或堆对象地址 | `include/ruby/internal/value.h:102-110` |
| immediate | 编码在 `VALUE` 位里的值（Fixnum/Flonum/symbol/true/nil 等） | `include/ruby/internal/special_consts.h:97-106` |
| `RBasic` | 所有堆对象的固定前缀：`flags` + `klass`（mark 位在 heap page 位图，不在 flags） | `include/ruby/internal/core/rbasic.h:81-92` |
| `T_*` | 对象在 C 层的具体形态，存在 `flags` 低位 | `include/ruby/internal/value_type.h:113-146` |
| `RObject` | 普通对象：`RBasic` + 内嵌/外部 ivar 字段区 | `include/ruby/internal/core/robject.h:51-75` |
| `shape_id` | 32 位打包值：树节点下标 + 容量 + frozen/complex/layout | `shape.h:23-38` |
| shape transition | 每插入一个 ivar 建一个树节点，节点给出字段下标 | `shape.c:893-907` |
| `RClass` | 类对象本体，只有 `RBasic` + `object_id` | `internal/class.h:90-102` |
| `rb_classext_t` | 类的扩展：方法表、常量表、缓存、super、origin、fields | `internal/class.h:39-86` |
| `m_tbl` | 类/模块/iclass 的方法表（`ID -> method entry`） | `internal/class.h:43` |
| method entry / cme | 方法项；cme 额外带 `defined_class` 供分发 | `method.h:55-69` |
| `T_ICLASS` | include/prepend 插入祖先链的隐藏类，共享模块的 `m_tbl` | `class.c:1697-1703` |
| `origin` | 类自己的原始节点，`prepend` 后类本体在它后面 | `class.c:1970-1991` |
| singleton class | 类对象的 `klass` 指向的单例类，类方法的家 | `internal/class.h:62-65` |
| `cc_tbl` | 类级方法缓存；`rb_callcache` 是调用点级内联缓存 | `vm_callinfo.h:292-310` |
| `cref` | 词法作用域链（类/self、refinements、visibility） | `method.h:45-51` |
| `const_tbl` | 类/模块的常量表；查找结合 cref 与祖先链 | `variable.c:3377-3464` |
| ISeq | 编译产物：字节码 + 元数据 + 内联缓存槽 | `vm_core.h:440`、`vm_core.h:610` |
| `cfp` / `ep` | 栈帧 / 环境指针（局部变量与外层环境） | `vm_core.h:956-967` |
| `ec` | 执行上下文：VM 栈、帧链、Fiber/Thread 归属 | `vm_core.h:1090-1103` |
| `specval` / `envval` | `ep[-1]`（块处理器/prev_ep/box）与 `ep[1]`（逃逸后的 `imemo_env`） | `vm_core.h:1529-1532`、`vm_core.h:1669-1723` |
| `imemo_env` | 堆上的 `rb_env_t`，块/Proc 捕获的局部变量环境 | `vm_core.h:1408-1414`、`vm.c:1208-1213` |
| `bmethod` | `define_method` 生成的方法帧：`self` 用调用者，`specval` 用捕获的 `ep` | `vm_insnhelper.c:4212-4222` |
| heap page | 64 KiB GC 页面，按槽位分配并维护位图 | `gc/default/default.c:1145-1190` |
| mark/sweep/compact | 三阶段：标可达、扫垃圾、可选移动压缩 | `gc/README.md:5-8` |
| write barrier | 记录跨代/增量标记期间的引用写入 | `gc/default/default.c:8560-8605` |
| YJIT / ZJIT | 按调用阈值把热 ISeq 编译为本地代码 | `vm.c:538-580` |
| GVL | 线程执行 Ruby 代码前必须持有的全局锁 | `thread.c:31-40` |

## 九、几条容易记错的点

1. **「对象就是一个结构体指针」**——不成立。Fixnum、Flonum、symbol、nil/true/false 没有堆对象；`VALUE` 不是指针，也不一定能解引用。
2. **「shape 是每个类一张 ivar 表」**——不准确。shape 树是全局共享的，节点只描述字段顺序；容量、frozen、layout 等位在对象的 `shape_id` 里。`@a,@b` 和 `@b,@a` 走不同分支。
3. **「方法查找从 receiver 的类一路往上找」**——漏了缓存和 `defined_class`；`super` 更是从当前方法项和 `origin` 出发，不是从 receiver 重新开始。
4. **「GC 每次都是 stop-the-world 扫完」**——默认 GC 有 minor/major、增量标记、lazy sweeping 和可选 compaction；写屏障必须由修改引用的代码维护。
5. **「常量查找就是沿 superclass」**——还受词法 cref、refinements、autoload 和 `const_missing` 影响；热点路径还会被内联常量缓存命中。
6. **「YJIT 编译后永远有效」**——方法重定义会使 cme/callcache 失效并通知 JIT；JIT 代码也会走 side exit 回退到解释器。

## 十、下一步怎么读

先按这张地图选一个问题往下钻：

- **ivar 与布局**：[Object Shapes 提案](/posts/cruby-object-shapes-proposal/) → [实例变量存在哪](/posts/cruby-ivar-shape-fields/) → [shape 系统的边界](/posts/cruby-shape-system/)
- **方法与类**：[方法存在哪、怎么找](/posts/cruby-methods-memory-model/) → [类对象结构](/posts/cruby-rclass-classext-singleton/) → [类与单例类](/posts/cruby-class-vs-singleton-class/) → [类是怎么构建的](/posts/cruby-class-building/) → [include/extend/prepend 与方法查找链](/posts/ruby-include-extend-prepend-lookup/)
- **执行与变量**：[执行上下文与帧链](/posts/cruby-execution-context-frames/) → [环境指针 ep](/posts/cruby-ep-environment-pointer/) → [块环境逃逸](/posts/cruby-block-env-escape/) → [运行时流水线](/posts/cruby-runtime-pipeline/)
- **GC**：[CRuby GC 内部](/posts/cruby-gc-internals/) → [ISMM 2025：重做 CRuby GC](/posts/ismm2025-reworking-cruby-gc/)
- **并发与 JIT**：[Fiber C 内部](/posts/ruby-fiber-c-internals/) → [Fiber Scheduler](/posts/ruby-fiber-scheduler-c-internals/)；YJIT/ZJIT 的源码入口见本篇 §七与 `cruby-notes/README.md`
- **专题**：[Ruby::Box 命名空间隔离](/posts/ruby-box-namespace/)；全部源码笔记见 [CRuby 源码笔记](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/cruby-notes) 和 [Ruby 源码研究](/learning/ruby/)。

自己动手观察的三个最小命令：

```bash
# 1. 立即值编码
ruby -e 'p [1.object_id, 1.0.object_id, true.object_id]'

# 2. 看一个方法的 ISeq 与内联缓存槽
ruby -e 'def demo(n) = n * 2; puts RubyVM::InstructionSequence.of(method(:demo)).disasm'

# 3. 看 shape 树增长与 GC 计数
ruby -e 'p RubyVM.stat(:next_shape_id); class P; def initialize; @a=1; @b=2; end; end; P.new; p RubyVM.stat(:next_shape_id)'
ruby -e 'GC.start; p GC.stat.slice(:count, :minor_gc_count, :major_gc_count, :heap_live_slots)'
```

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@e83592ba14`](https://github.com/ruby/ruby/tree/e83592ba14)。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `include/ruby/internal/value.h` | L40、L102-L110、L112-L121 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/value.h#L40) |
| `include/ruby/internal/core/rbasic.h` | L58-L62、L81-L92 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/core/rbasic.h#L58-L62) |
| `include/ruby/internal/value_type.h` | L113-L146、L143 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/value_type.h#L113-L146) |
| `shape.h` | L23-L38、L99、L115-L125、L154-L164、L356-L364 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/shape.h#L23-L38) |
| `shape.c` | L755-L800、L893-L907 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/shape.c#L755-L800) |
| `internal/class.h` | L39-L86、L39-L102、L43、L62-L65、L90-L102、L104-L108、L204-L213 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/class.h#L39-L86) |
| `vm_insnhelper.c` | L2263、L2379-L2390、L4212-L4222、L5199-L5213、L5231-L5281、L6364-L6396 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_insnhelper.c#L2263) |
| `vm_method.c` | L314-L320、L1891-L1917、L2090-L2107、L2109-L2169 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_method.c#L314-L320) |
| `vm_core.h` | L261-L290、L440、L541、L555-L556、L610、L610-L613、L956-L967、L1090-L1103、L1408-L1414、L1529-L1532、L1669-L1723 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L261-L290) |
| `gc/README.md` | L5-L8 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc/README.md#L5-L8) |
| `gc/default/default.c` | L1009-L1011、L1086-L1087、L1135-L1137、L1145-L1190、L1177-L1191、L6142、L6485、L8560-L8605、L9607-L9611 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc/default/default.c#L1009-L1011) |
| `prism_compile.c` | L661 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/prism_compile.c#L661) |
| `include/ruby/internal/core/robject.h` | L51-L75 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/core/robject.h#L51-L75) |
| `vm_callinfo.h` | L292-L310 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_callinfo.h#L292-L310) |
| `vm.c` | L538-L550、L538-L580、L568-L580、L1208-L1213 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm.c#L538-L550) |
| `include/ruby/internal/special_consts.h` | L97-L106 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/special_consts.h#L97-L106) |
| `include/ruby/internal/globals.h` | L173-L196 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/globals.h#L173-L196) |
| `variable.c` | L2098-L2118、L3377-L3464 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/variable.c#L2098-L2118) |
| `method.h` | L45-L51、L55-L69、L117-L132 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/method.h#L45-L51) |
| `class.c` | L1697-L1703、L1737-L1744、L1970-L1991、L1996-L2010 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L1697-L1703) |
| `iseq.c` | L1284-L1290、L2929-L2946 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/iseq.c#L1284-L1290) |
| `vm_exec.c` | L45 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_exec.c#L45) |
| `insns.def` | L77-L85 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/insns.def#L77-L85) |
| `cont.c` | L281 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L281) |
| `gc/gc_impl.h` | L54-L60、L80-L81 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc/gc_impl.h#L54-L60) |
| `include/ruby/internal/fl_type.h` | L186、L253 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/fl_type.h#L186) |
| `ractor.c` | L2011-L2018 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/ractor.c#L2011-L2018) |
| `yjit.c` | L360 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/yjit.c#L360) |
| `zjit.c` | L155 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/zjit.c#L155) |
| `thread.c` | L31-L40 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/thread.c#L31-L40) |

<!-- source-index:end -->
