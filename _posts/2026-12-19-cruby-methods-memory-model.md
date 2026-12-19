---
title: "CRuby 的方法存在哪、怎么找：m_tbl、方法查找、super 与变量内存模型"
date: 2026-12-19 10:30:00 -0600
categories: [ruby, internals]
tags: [ruby, cruby, source-code, object-model, method-table, method-lookup, super, memory-model, iclass, singleton-class]
description: >-
  把 CRuby 的对象模型拆成内存里的指针：实例方法在类的 m_tbl，方法项和方法体分开存，
  super 从当前方法项而不是接收者重新查；@、@@、常量和局部变量各住一处——
  类体里的临时变量在栈帧 ep 上，方法/块的局部变量也在栈帧，逃逸的块才把 env 搬到堆。
  配类、模块、iclass、单例类、instance 的总图与 C 源码位置。
---

> 源码：[ruby/ruby](https://github.com/ruby/ruby)，commit `e83592ba14`（`ruby 4.1.0dev`）。行号以该版本为准，文末有 permalink 索引。
> 关联篇：[CRuby 的类是怎么构建出来的](/posts/cruby-class-building/)（类与 iclass 的构造）、
> [Ruby 的 include、extend、prepend 与方法查找链](/posts/ruby-include-extend-prepend-lookup/)（祖先链的 Ruby 视角）。
> 实验用本机同一 commit 的 `./ruby` 跑出，输出贴在对应小节。

## TL;DR

- **类/模块/iclass 都有 `m_tbl`**（`ID → rb_method_entry_t*`），`callable_m_tbl` 和 `cc_tbl` 只是查找缓存；方法体在 `rb_method_definition_t` 里，可被多条 entry 共享（alias、可见性修改、模块方法补全）。
- **普通方法调用**：`CLASS_OF(recv)` → `rb_callable_method_entry(klass, mid)` → 先查 `cc_tbl` 快路径，miss 才进 `search_method0` 的 `for (klass; klass = RCLASS_SUPER(klass))` 循环；命中节点写入 `defined_class`。
- **`super` 不看接收者**：从当前栈帧保存的方法项 `me` 出发，`klass = RCLASS_SUPER(RCLASS_ORIGIN(me->defined_class))`，方法名用 `me->def->original_id`（所以 alias 后 super 仍找原名）。
- **`include` 插 iclass（共享模块的 `m_tbl`），`prepend` 先把类自己的 `m_tbl` 搬到 origin iclass 再插模块**——这就是 `origin` 与 `super` 各管一件事的原因：`super` 管往哪走，`origin` 管这个节点“算谁”。
- **变量各住一处**：实例变量 `@x` 在对象自己的 shape/fields；类实例变量 `@x` 在类的 `classext.fields_obj`；类变量 `@@x` 也在 `fields_obj` 但沿祖先链找目标；常量在 `const_tbl`；**类体里的临时变量是类体栈帧的局部变量**，不在类对象上，`def` 看不到，`define_method` 的块可以捕获它。

<details markdown="1">
<summary>English · TL;DR</summary>

Every class/module/iclass has an `m_tbl` (`ID → rb_method_entry_t*`); `rb_callable_method_entry_t` adds a `defined_class` for dispatch, while the body lives in a reference-counted `rb_method_definition_t` that can be shared across entries. Normal lookup starts at `CLASS_OF(recv)`, checks the per-class `cc_tbl` cache, then walks `RCLASS_SUPER` in `search_method0`. `super` starts from the current frame's method entry, uses `RCLASS_SUPER(RCLASS_ORIGIN(me->defined_class))` and `me->def->original_id`. `include` inserts an iclass sharing the module's `m_tbl`; `prepend` first moves the class's own table into an origin iclass. Instance variables live in the object's shape/fields, class instance variables and class variables in the class's `fields_obj`, constants in `const_tbl`, and class-body locals on the class-body VM frame — not on the class object.

</details>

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
    VALUE flags;                       // 低两位存可见性，另有 basic/cached 等位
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

`rb_method_entry_alloc` 在 `vm_method.c:1233-1250` 用 `SHAREABLE_IMEMO_NEW(..., imemo_ment, ...)` 分配 entry，`rb_method_definition_create` 在 `vm_method.c:1221-1230` 用 `ZALLOC` 分配定义，并把 `reference_count` 置初值；`rb_add_method` 入口创建 def 后，`rb_method_definition_set` 里调 `method_definition_addref`（`vm_method.c:1066-1077`）增引用，所以两条 entry 可以指向同一份 def。重定义同名方法时先 `rb_method_entry_make` 里找到旧 entry、比较旧 def、发出 redefined 警告，然后建新 entry 覆盖 `m_tbl` 槽位；旧 def 的引用计数减到 0 才释放（`vm_method.c:948-972`）。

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

### 5.2 类实例变量 `@x`、类变量 `@@x`、常量 `X`

三个都“挂在类上”，但存储和查找规则完全不同：

| 写法 | 存在哪 | 查找 / 继承 | 源码 |
| --- | --- | --- | --- |
| `class Body; @c = 1; end` | `Body` 的 `rb_classext_t.fields_obj`（值也是 `imemo_fields`，有 shape） | 只查 `Body` 自己；`Child` 看不到 `Body` 的 `@c` | `variable.c:4551-4643`、`variable.c:4647-4655`；`internal/class.h:42` |
| `class Body; @@v = 1; end` | `Body` 的 `fields_obj`（class variable 用类 ID 作字段名） | 从当前类沿 `RCLASS_SUPER` 找第一个有它的 `fields_obj`；找到就读写那个 target 的 slot；找不到才在当前类新建 | `variable.c:4189-4217` 的 `cvar_lookup_at`/`CVAR_FOREACH_ANCESTORS`，`variable.c:4263-4321` 的 `rb_cvar_set` |
| `class Body; C = 1; end` | `Body` 的 `rb_classext_t.const_tbl`（`ID → rb_const_entry_t`） | 词法 `cref` + 祖先链 `rb_const_search_from`；`Body::C` 从 Body 表查 | `variable.c:4691-4695`、`variable.c:3394-3464`、`variable.c:3953-3958` |

`class C` 体里 `@x = 1` 的 `self` 是类对象 C，`setinstancevariable` 指令的 `GET_SELF()` 也是 C（`insns.def:208-230`），所以 `rb_ivar_set` 走 `T_CLASS/T_MODULE` 分支 `class_ivar_set`（`variable.c:4551-4643`）：

```c
static attr_index_t
class_ivar_set(VALUE obj, ID id, VALUE val, bool *new_ivar)
{
    const VALUE original_fields_obj = RCLASS_WRITABLE_FIELDS_OBJ(obj);
    VALUE new_fields_obj = 0;
    attr_index_t index = class_fields_ivar_set(obj, original_fields_obj, id, val,
                                               rb_multi_ractor_p(), &new_fields_obj, new_ivar);
    if (new_fields_obj != original_fields_obj) {
        RCLASS_WRITABLE_SET_FIELDS_OBJ(obj, new_fields_obj);
    }
    RBASIC_SET_SHAPE_ID(obj, RBASIC_SHAPE_ID(new_fields_obj));
    return index;
}
```

类变量 `@@x` 的存储也在 `fields_obj`，但**不是按 `@@` 名字独立表**，而是 `rb_class_ivar_set(target, id, val)` 用同一个 `id` 写进 `target` 的字段，且写入前 `CVAR_LOOKUP` 决定 target（`variable.c:4263-4284`）：

```text
class A; @@v = 1; end        class B < A; end
A.fields_obj ──► imemo_fields { @@v → 1 }
B.fields_obj ──► ∅（没有自己的 @@v slot）
                                  │
B.class_variable_set(:@@v, 2) ────┘
  CVAR_LOOKUP: B 自己没有 → 沿 B.super 找到 A
  target = A → class_fields_ivar_set(A, :@@v, 2) → 改 A 的 fields_obj
  cvc_tbl 更新 + global_cvar_state++

A.class_variable_get(:@@v) # => 2
B.instance_variable_get(:@v) # => nil（B 没有 @v；类实例变量不继承）
```

`cvar_lookup_at` 对 `T_ICLASS` 的处理（`variable.c:4189-4206`）也解释了为什么 include 的模块的 `@@v` 会落在模块自己的 `fields_obj` 上，而 `prepend` 的 origin iclass 如果 `RICLASS_IS_ORIGIN_P` 会直接跳过。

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

`body_temp` 是**类体那一次方法调用的局部变量**：它住在 `class Body ... end` 的类体帧 `ep[-3]` 这类槽位里，`class Body` 的类体本身就是一个 ISeq（`defineclass` 执行它，像普通方法一样压帧；`vm_insnhelper.c:5924` 附近的 `vm_define_class`）。方法 `m` 有一个全新的局部变量作用域，`def` 不会关闭类体帧的 `ep`，所以 `defined?(body_temp)` 是 `nil`，硬写 `body_temp` 会抛 `NameError`。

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

方法 `m` 里的 `method_local` 同理：`m` 的 ISeq 的 `local_table` 记录名字与数量（`vm_core.h:541`、`vm_core.h:560`，`local_table_size`），运行时值在 `m` 的栈帧 `ep[-3]` 起始的连续 slot 里；`getlocal` / `setlocal` 指令直接用 `idx` 和 `level` 访问（`insns.def:77-99`）。栈本身挂在 `rb_execution_context_t` 的 `vm_stack`/`cfp`（`vm_core.h:1090-1095`）；逃逸环境由 `vm_env_new` 分配（`vm_core.h:1759-1768`）：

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

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@e83592ba14`](https://github.com/ruby/ruby/tree/e83592ba14)。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `class.c` | L1696-L1722、L1820-L1919、L1865-L1879、L1969-L1994、L1996-L2011、L2149-L2168 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L1696-L1722) |
| `internal/class.h` | L39-L56、L42、L203-L213 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/class.h#L39-L56) |
| `vm_method.c` | L876-L894、L948-L972、L1066-L1077、L1221-L1230、L1233-L1250、L1252-L1265、L1373-L1384、L1492-L1625、L1599、L1776-L1793、L1796-L1807、L1891-L1917、L1944-L1991、L2029-L2056、L2058-L2088、L2090-L2107、L2188-L2191 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_method.c#L876-L894) |
| `method.h` | L55-L69、L71-L77、L117-L132、L187-L210 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/method.h#L55-L69) |
| `vm_insnhelper.c` | L513-L547、L816-L828、L2096-L2150、L2393-L2401、L2395、L5199-L5213、L5231-L5324、L5905-L5913、L5924、L6442-L6465 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_insnhelper.c#L513-L547) |
| `vm_eval.c` | L332-L354、L863-L895 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_eval.c#L332-L354) |
| `vm_core.h` | L541、L560、L956-L967、L1090-L1095、L1408-L1414、L1521-L1524、L1529-L1534、L1735-L1750、L1759-L1768 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L541) |
| `include/ruby/internal/core/robject.h` | L51-L75 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/core/robject.h#L51-L75) |
| `shape.h` | L115-L125、L154-L164 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/shape.h#L115-L125) |
| `variable.c` | L1600-L1627、L1991-L1997、L2000-L2040、L2020、L2130-L2147、L2150-L2155、L3394-L3464、L3953-L3958、L4189-L4206、L4189-L4217、L4263-L4284、L4263-L4321、L4551-L4643、L4647-L4655、L4691-L4695 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/variable.c#L1600-L1627) |
| `insns.def` | L77-L99、L208-L230 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/insns.def#L77-L99) |

<!-- source-index:end -->

## 参考

- [CRuby 的类是怎么构建出来的](/posts/cruby-class-building/)
- [Ruby 的 include、extend、prepend 与方法查找链](/posts/ruby-include-extend-prepend-lookup/)
- [YARV 字节码：指令流、操作数与 dispatch 循环](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/cruby-notes/03-bytecode.md)（ISeq / 栈帧 / 局部变量下标）
- CRuby 源码：`method.h`、`internal/class.h`、`shape.h`、`vm_method.c`、`vm_insnhelper.c`、`variable.c`、`class.c`、`insns.def`（commit `e83592ba14`）
