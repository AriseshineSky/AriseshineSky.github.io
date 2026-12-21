---
title: "CRuby 的对象结构：RBasic、RObject、对象分配与 object_id"
date: 2026-12-21 11:50:00 -0600
categories: [ruby, internals]
tags: [ruby, cruby, source-code, object-model, rbasic, robject, value, object-id, gc]
description: >-
  类篇讲的是 `RClass` + `rb_classext_t`，这篇讲实例这一侧：
  `VALUE` 的一个字里立即值与堆指针怎么分开，所有堆对象共用的 `RBasic` 头长什么样，
  `RObject` 的两个内嵌槽什么时候不够用、第三个 ivar 为什么就搬到 `imemo_fields`，
  `Object.new` 从 `Class#new` 到 GC 槽位之间走了哪几个函数，
  以及 `object_id` 为什么会在对象里占掉一个字段。和类篇、shape 篇、方法篇配套读。
---

> 源码：[ruby/ruby](https://github.com/ruby/ruby)，commit `e83592ba14`（`ruby 4.1.0dev`，2026-11-02），行号以该版本为准，文末有 permalink 索引。
> 实验：本机同一 commit 的 `./ruby` 加 `objspace` 扩展跑出，输出贴在对应小节。
>
> 对偶篇：[CRuby 的类对象结构：RClass、rb_classext_t 与单例类](/posts/cruby-rclass-classext-singleton/)、
> [CRuby 的类与单例类](/posts/cruby-class-vs-singleton-class/)——那两篇从「类」这一侧看对象模型；
> 这篇把镜头对准「实例」这一侧：`RBasic`、`RObject`、对象槽位、分配器与 `object_id`。
>
> 前置与展开：[CRuby 的方法存在哪、怎么找](/posts/cruby-methods-memory-model/)（§0 的速览版）、
> [实例变量存在哪：shape、内联字段与 imemo_fields](/posts/cruby-ivar-shape-fields/)（`RObject` 字段的读写路径）、
> [CRuby shape 系统的边界](/posts/cruby-shape-system/)（`shape_id` 的容量、frozen、object_id 位）、
> [CRuby 内部术语地图](/posts/cruby-internals-glossary/)（术语速查）。

## TL;DR

- **`VALUE` 是一个和指针同宽的无符号整数，不是指针**：64 位 Linux（LP64）上 `sizeof(long) == sizeof(void *) == 8`，typedef 成 `unsigned long`（`include/ruby/internal/value.h:102-110`）。不是堆指针的值是立即值 / 特殊常量（`nil`/`true`/`false`、Fixnum、Flonum、静态 symbol），它们直接编码在字里，其余才是 GC 堆槽位地址（`include/ruby/internal/special_consts.h:97-106`）。
- **所有堆对象开头都是 `RBasic { VALUE flags; const VALUE klass; }`**（`include/ruby/internal/core/rbasic.h:67-96`）。`flags` 低 5 位是 `T_*` 类型（`include/ruby/internal/value_type.h:111-146`），中间是 frozen、WB protected、shareable、promoted 等对象级标志，高 32 位在 64 位平台上塞 `shape_id`（`shape.h:154-188`）。mark 位不在 `flags`，在 `heap_page` 的位图里（`gc/default/default.c:1177-1191`）。
- **`klass` 声明成 `const`，但并非永远不变**：普通对象第一次需要单例类时，`make_singleton_class` 会调 `RBASIC_SET_CLASS(obj, klass)` 改写对象头的 `klass`（`internal/object.h:67-73`，详见 [类与单例类](/posts/cruby-class-vs-singleton-class/)）。这次改写走 `RB_OBJ_WRITTEN` 写屏障，不能裸赋值。
- **`RObject` 的身子是 `RBasic` + 一个 union**：`as.ary` 内嵌 ivar，`as.extended` 指向 `imemo_fields`（`include/ruby/internal/core/robject.h:51-75`）。`Object.new` 的槽位是 32 字节，`RBasic` 占 16 字节，容量公式 `(32 - 16) / 8 = 2`，所以前两个 ivar 内嵌，第三个搬进 `imemo_fields`，对象槽位数不变。
- **`RObject` 的字段可以内嵌、可以外挂、也可以退化成 `st_table`**；`ROBJECT_FIELDS_OBJ(obj)` 在 embedded 时直接返回 `obj` 自己，extended 时返回 `RObject.as.extended`（`shape.h:711-730`）。`shape_id` 的 layout 位（`29-30`）和容量位（`19-25`）就是读写路径的分叉依据（`shape.h:23-38`）。
- **`Object.new` 的分配链**：`Class#new` → `rb_class_new_instance_kw` → `rb_class_alloc` → `class_get_alloc_func` → 类的 `as.class.allocator`（默认 `rb_class_allocate_instance`）→ `rb_class_allocate_instance_capa` → 按 `RCLASS_MAX_IV_COUNT` 算字节数 → `rb_newobj_of_with_shape` → GC 按 size class 挑槽位并回写容量位（`object.c:2281-2301`、`gc.c:1289-1329`、`gc.c:1174-1183`、`gc/default/default.c:3630-3664`）。类的 `max_iv_count` 由 `initialize` 定义时估算（`vm_insnhelper.c:6294-6300`），所以 2/3/10 个 ivar 的类实测拿到 32/40/96 字节槽位。
- **`object_id` 对立即值是 `VALUE` 位模式本身；对堆对象则是一次 shape 转移**：第一次调用走 `SHAPE_OBJ_ID`，把生成的 id 放进字段 0（`gc.c:2415-2433`、`shape.c:692-710`），后面的 `@ivar` 下标整体 +1。`object_id` 对 `T_CLASS` / `T_MODULE` 例外，直接存在 `RClass.object_id` 字段里（`gc.c:2378-2392`）。
- **不是所有堆对象都是 `RObject`**：`RClass`、`RString`、`RArray`、`RTypedData` 都各自继承 `RBasic` 前缀；ivar 的取法由 `rb_obj_fields` 按类型分派（`variable.c:1403-1444`），`T_STRING`/`T_ARRAY` 这类没有专用 `fields_obj` 字段的类型走全局 `generic_fields_tbl_` 并缓存到 `ec->gen_fields_cache`。
- **GC 眼里的对象就是「槽位 + `RBasic` + 按 `T_*` 解释的身体」**：`T_OBJECT` 的标记分支只做一件事——embedded 就遍历 `as.ary[0..len)`，extended 就标 `as.extended`（`gc.c:3940-3956`）；compaction 时更新对象引用也按同一分支走（`gc.c:5513-5514`）。

<details markdown="1">
<summary>English · TL;DR</summary>

A `VALUE` is an unsigned integer the same width as a pointer, not a pointer itself. On 64-bit Linux (LP64) it is `unsigned long` (8 bytes); immediates encode values in their low bits, and everything else is a pointer to a GC slot whose first bytes are `RBasic { flags, klass }`. The low five bits of `flags` hold the `T_*` type; the remaining bits hold object flags, and on 64-bit builds the top 32 bits hold `shape_id`.

`RObject` extends `RBasic` with a union: embedded ivars in `as.ary` or an external `imemo_fields` in `as.extended`. `Object.new` gets a 32-byte slot, leaving room for two embedded fields; the third ivar moves the fields to an `imemo_fields` object without changing the slot size. `Object.new` flows from `Class#new` through `rb_class_alloc`, the class's `as.class.allocator` (`rb_class_allocate_instance`), `rb_class_allocate_instance_capa`, `rb_newobj_of_with_shape`, and the GC's size-class allocator; `RCLASS_MAX_IV_COUNT` (estimated from `initialize`) decides the requested slot size.

For immediate values, `object_id` is derived directly from the `VALUE` bits. For heap objects, the first `object_id` call transitions the object to a `SHAPE_OBJ_ID` shape, generates a multiple of 8, and stores it in field 0, shifting subsequent ivars by one. Classes and modules instead keep their id in `RClass.object_id`. Not every heap object is an `RObject`: strings, arrays, classes, and typed data all share the `RBasic` header and use type-specific field storage, dispatched by `rb_obj_fields`. GC marks a `T_OBJECT` by walking its embedded array or marking its `extended` `imemo_fields`, and updates references the same way during compaction.

</details>

## 零、对象在 CRuby 里的位置：一个字的世界

把 Ruby 的值从 C 层摊开看，只有两级：

```text
VALUE（64 位 Linux：unsigned long，8 字节）
  │
  ├─ 低位有标记：立即值，堆上没有对象
  │    nil / true / false / undef / Fixnum / Flonum / 静态 symbol
  │
  └─ 指向 GC 堆槽位（8 字节对齐）
        ┌────────────────────────────┐
        │ RBasic { flags, klass }    │  ← 所有堆对象共用
        ├────────────────────────────┤
        │ body（由 flags 低 5 位 T_* 决定）│
        └────────────────────────────┘
```

常见堆对象的 body 各不相同，但开头都是 `RBasic`（`include/ruby/internal/core/rbasic.h:67-96`）：

| 类型 | C 结构 | body 里放什么 | 源码 |
| --- | --- | --- | --- |
| `T_OBJECT` | `RObject` | `as.ary` 内嵌 ivar / `as.extended` 指向 `imemo_fields` | `include/ruby/internal/core/robject.h:51-75` |
| `T_CLASS` / `T_MODULE` | `RClass` + `rb_classext_t` | `m_tbl`、`const_tbl`、`super`、`fields_obj`… | `internal/class.h:90-102` |
| `T_STRING` | `RString` | `len` + 内嵌/堆上字符串字节 | `include/ruby/internal/core/rstring.h:196-208` |
| `T_ARRAY` | `RArray` | 内嵌/共享/堆上元素数组 | `include/ruby/internal/core/rarray.h:127-133` |
| `T_DATA` | `RTypedData` | `fields_obj` + data 指针 + `rb_data_type_t` | `include/ruby/internal/core/rtypeddata.h:397-404` |
| `T_IMEMO` | `RIMemo` 变体 | ISeq、方法项、callcache、`imemo_fields` 等 VM 内部对象 | `internal/imemo.h:32-49` |

类篇已经讲过右列中的 `RClass`；这一篇从左边开始，把 `RBasic` → `RObject` → 分配 → `object_id` 这条线走完。

## 一、`VALUE` 与立即值：没有 `RBasic` 的那一半

### 1.1 64 位 Linux 上 `VALUE` 是 8 字节

`VALUE` 不是 `void *`，而是和指针同宽的无符号整数。`include/ruby/internal/value.h` 按平台选 typedef：

```c
/* include/ruby/internal/value.h:102-110 */
#elif SIZEOF_LONG == SIZEOF_VOIDP
typedef unsigned long VALUE;
typedef unsigned long ID;
# define SIGNED_VALUE long
# define SIZEOF_VALUE SIZEOF_LONG
```

最常见的 64 位 Linux（x86_64 / aarch64，LP64）上 `sizeof(long) == sizeof(void *) == 8`，所以走这一支，`VALUE` 是 `unsigned long`，**8 字节 / 64 位**；Windows 64 位（LLP64）的 `long` 只有 4 字节，会落到 `unsigned LONG_LONG`（`include/ruby/internal/value.h:112-121`）；32 位平台则是 4 字节。

### 1.2 低位标记：立即值长什么样

`USE_FLONUM` 打开时，64 位的低 4 位布局是（`include/ruby/internal/special_consts.h:97-106`）：

```text
false  = 0x00       nil = 0x04       true = 0x14       undef = 0x24
Fixnum = (n << 1) | 1
Flonum = 指针里的几位旋转编码 double
Symbol = 0x0c 标记的静态 symbol
```

判定都是位运算（`include/ruby/internal/special_consts.h:246-330`）：

```c
RB_FIXNUM_P(obj)        ((obj) & 0x01)
RB_IMMEDIATE_P(obj)     ((obj) & 0x07)
RB_SPECIAL_CONST_P(obj) ((obj) == RUBY_Qfalse || RB_IMMEDIATE_P(obj))
RB_STATIC_SYM_P(obj)    ((obj & 0xff) == 0x0c)
RB_FLONUM_P(obj)        ((obj & 0x03) == 0x02)
```

所以 `VALUE` 的两种形态在 C 里只靠低位区分；`RBASIC(obj)` 只能在 `!RB_SPECIAL_CONST_P(obj)` 之后调用（`RBASIC_CLASS` 自己带了这个断言，`include/ruby/internal/core/rbasic.h:165-170`）。`rb_type` 会先兜底立即值：`false/nil/true/undef/Fixnum/symbol/Flonum` 分别映射成 `RUBY_T_*`，再对堆对象读 `RBASIC(obj)->flags & RUBY_T_MASK`（`include/ruby/internal/value_type.h:181-193`、`:224-252`）。

`nil.class`、`1.class` 这些映射也在 `CLASS_OF` 一侧处理：`rb_class_of` 对特殊常量直接返回内建类，对堆对象才读 `RBasic.klass`（`include/ruby/internal/globals.h:173-196`）。

### 1.3 `object_id` 对立即值就是把位读出来

`rb_obj_id` 只是把 `VALUE` 交给 `rb_find_object_id`（`gc.c:2559-2567`）：

```c
static VALUE
rb_find_object_id(void *objspace, VALUE obj, VALUE (*get_heap_object_id)(VALUE))
{
    if (SPECIAL_CONST_P(obj)) {
        return LONG2NUM((SIGNED_VALUE)obj);
    }

    return get_heap_object_id(obj);
}
```

实测（本机 64 位 Linux）：

```console
$ ./ruby --disable-gems -e 'p [nil.object_id, true.object_id, false.object_id,
  1.object_id, -1.object_id, 1.0.object_id]'
[4, 20, 0, 3, -1, -36028797018963966]
```

- `nil` 是 `0x04 = 4`，`true` 是 `0x14 = 20`，`false` 是 `0`；
- `1` 走 Fixnum 编码 `(1 << 1) | 1 = 3`；`-1` 是 `(-1 << 1) | 1 = -1`；
- `1.0` 是 Flonum，`VALUE` 里旋转编码了 double 的位，转成有符号数就是那个巨大的负数。

对立即值来说，**值就是对象，id 就是值本身**；它们没有 `RBasic`，也没有 `klass` 字段。堆对象才是下一节的事。

## 二、`RBasic`：所有堆对象的共同前缀

### 2.1 两个字段：`flags` 与 `klass`

定义在 `include/ruby/internal/core/rbasic.h:67-96`：

```c
struct
RUBY_ALIGNAS(SIZEOF_VALUE)
RBasic {
    VALUE flags;
    const VALUE klass;
#if RBASIC_SHAPE_ID_FIELD
    VALUE shape_id;
#endif
};
```

- `flags` 是 `VALUE` 而不是 enum，为了对齐；低 5 位是 `T_*` 类型，`RUBY_T_MASK = 0x1f`（`include/ruby/internal/value_type.h:111-146`），`RB_BUILTIN_TYPE` 就是 `RBASIC(obj)->flags & RUBY_T_MASK`（`include/ruby/internal/value_type.h:181-193`）。
- `flags` 的中段放 `FL_*` 对象级标志：`RUBY_FL_FREEZE = 1<<11`、`RUBY_FL_SHAREABLE = 1<<8`、WB protected、`RUBY_FL_PROMOTED` 等（`include/ruby/internal/fl_type.h:141-147`、`:186-212`、`:253-278`）。
- **mark 位不在 `flags`**：默认 GC 在 `heap_page` 里维护 `mark_bits` / `marking_bits` / `remembered_bits` 等位图（`gc/default/default.c:1177-1191`），`flags` 里只留对象自身的属性。
- `klass` 的类型也是 `VALUE`：所有「对象 → 类」的边都是 `VALUE → VALUE`，没有第二套指针类型。

### 2.2 `shape_id` 在 64 位藏在 `flags` 高位

32 位平台 `SIZEOF_VALUE < 8`，有独立的 `shape_id` 字段；64 位平台把 `shape_id` 塞进 `flags` 的高 32 位（`shape.h:154-188`）：

```c
static inline shape_id_t
RBASIC_SHAPE_ID(VALUE obj)
{
#if RBASIC_SHAPE_ID_FIELD
    return (shape_id_t)((RBASIC(obj)->shape_id));
#else
    return (shape_id_t)((RBASIC(obj)->flags) >> SHAPE_FLAG_SHIFT);
#endif
}
```

所以对象头里的 `flags` 同时承担两件事：低 32 位是 `T_*` + `FL_*`，高 32 位是 shape 的打包编码；`shape_id` 的低 19 位是 shape 树节点下标，19-25 位是容量，26-30 位是 complex / frozen / has_object_id / layout（`shape.h:23-38`）。改 shape 就是改对象头，不需要额外分配。

### 2.3 `klass` 的 const 与一次合法改写

头文件里 `const VALUE klass` 的注释说 Ruby 对象不能换类（`include/ruby/internal/core/rbasic.h:83-92`），但这说的是 Ruby 层的类身份；**对象头的 `klass` 指针确实会被一次合法改写**：普通对象第一次需要单例类时，`make_singleton_class` 把 `obj` 的 `klass` 指向新造的单例类（`RBASIC_SET_CLASS(obj, klass)`，`class.c:1358`）。这次写入不是裸赋值，而是走带写屏障的宏（`internal/object.h:54-73`）：

```c
static inline void
RBASIC_SET_CLASS_RAW(VALUE obj, VALUE klass)
{
    const VALUE *ptr = &RBASIC(obj)->klass;
    *(VALUE *)ptr = klass;
}

static inline void
RBASIC_SET_CLASS(VALUE obj, VALUE klass)
{
    VALUE oldv = RBASIC_CLASS(obj);
    RBASIC_SET_CLASS_RAW(obj, klass);
    RB_OBJ_WRITTEN(obj, oldv, klass);
}
```

`RB_OBJ_WRITTEN` 让 GC 知道「这个对象的 `klass` 边改了」，对老对象指向新对象的情况做写屏障。这也是为什么 C 扩展里不能随手 `RBASIC(obj)->klass = ...`；隐藏对象用 `RBASIC_CLEAR_CLASS`，也需要遵守同一套约定（`internal/object.h:61-73`）。

类对象的 `klass` 则从类构建时就指向自己的元类，元类也是 `T_CLASS`；这条链的完整结构在 [类对象结构](/posts/cruby-rclass-classext-singleton/) 和 [类与单例类](/posts/cruby-class-vs-singleton-class/) 里，本文只记住：**对象头里的 `klass` 是方法查找的起点，而 `Object#class` 会走 `class_real` 跳过单例类与 iclass**（`object.c:248-291`）。

## 三、`RObject`：两个内嵌槽，第三个开始搬家

### 3.1 结构

`RObject` 只比 `RBasic` 多一个 union（`include/ruby/internal/core/robject.h:51-75`）：

```c
struct RObject {
    struct RBasic basic;

    union {
        VALUE ary[1];   // ivar 内嵌在对象槽里
        VALUE extended; // 太大或太复杂时指向 imemo_fields
    } as;
};
```

注意 `ary[1]` 只是 C 的写法（GCC 对弹性数组成员的优化限制 + 零长数组兼容性），对象槽位可以比 `sizeof(struct RObject)` 更大；实际能放几个字段由 GC 分配的槽位大小决定。几个访问器把这件事封装起来（`shape.h:711-730`）：

```c
static inline VALUE
ROBJECT_FIELDS_OBJ(VALUE obj)
{
    return rb_obj_shape_embedded_p(obj) ? obj : ROBJECT(obj)->as.extended;
}

static inline VALUE *
ROBJECT_EMBEDDED_FIELDS(VALUE obj)
{
    return ROBJECT(obj)->as.ary;
}

static inline VALUE *
ROBJECT_FIELDS(VALUE obj)
{
    return ROBJECT_EMBEDDED_FIELDS(ROBJECT_FIELDS_OBJ(obj));
}
```

`ROBJECT_FIELDS_OBJ` 的巧妙点是：embedded 时直接返回 `obj` 自己，因为 `fields_ptr` 就藏在 `obj + sizeof(RBasic)` 后面；extended 时才返回 `as.extended`。`rb_obj_fields` 里 `T_OBJECT` 分支调的就是它（`variable.c:1412-1413`），后面的读写路径在 [实例变量存在哪](/posts/cruby-ivar-shape-fields/) 已逐行拆过。

### 3.2 为什么 `Object.new` 是 32 字节、只有 2 个内嵌槽

分配时请求的字节数由 `rb_obj_embedded_size(fields_count)` 算（`internal/object.h:83-90`）：

```c
static inline size_t
rb_obj_embedded_size(uint32_t fields_count)
{
    size_t size = offsetof(struct RObject, as.ary) + (sizeof(VALUE) * fields_count);
    if (size < sizeof(struct RObject)) size = sizeof(struct RObject);
    return size;
}
```

`offsetof(RObject, as.ary) = sizeof(RBasic) = 16`，每个字段 8 字节；`sizeof(struct RObject)` 是 24 字节，但 GC 的最小槽位是 32 字节（64 位 size class 列表 32/40/64/80/96/…，`gc/default/default.c:247-251`）。`Object.new` 没有已知的 ivar，所以请求 24 字节，向上取到 32 字节槽位，容量由 `rb_shape_capacity_for_slot_size(32)` 反推：(32 - 16) / 8 = 2 个字段（`shape.h:356-364`）。

实测（用 `json` 把 `ObjectSpace.dump` 里关键字段摘出来；`shape_id` 的具体数值会随解释器启动时创建过的 shape 数变化）：

```ruby
require 'objspace'
require 'json'

def show(label, obj)
  d = JSON.parse(ObjectSpace.dump(obj))
  p [label, d.slice("type", "shape_id", "slot_size", "embedded", "ivars", "memsize")]
end

o = Object.new
show(:empty, o)
o.instance_variable_set(:@a, 1)
o.instance_variable_set(:@b, 2)
show(:two_ivars, o)
o.instance_variable_set(:@c, 3)
show(:three_ivars, o)
```

```text
[:empty, {"type" => "OBJECT", "shape_id" => 0, "slot_size" => 32, "embedded" => true, "ivars" => 0, "memsize" => 32}]
[:two_ivars, {"type" => "OBJECT", "shape_id" => 14, "slot_size" => 32, "embedded" => true, "ivars" => 2, "memsize" => 32}]
[:three_ivars, {"type" => "OBJECT", "shape_id" => 15, "slot_size" => 32, "ivars" => 3, "memsize" => 32}]
```

- 前两个 ivar 内嵌在 `as.ary[0..1]`，`embedded` 为 `true`，槽位仍是 32 字节；
- 第三个 ivar 触发 layout 从 `ROBJECT` 切到 `EXTENDED`，`as.extended` 指向 `imemo_fields`（`variable.c:1554-1556`），所以 dump 里不再有 `"embedded":true`，且 `references` 里会多出那个 `imemo_fields`；
- `slot_size` 没变，`ObjectSpace.dump` 的 `"ivars"` 是 shape 的字段数（`RSHAPE_LEN`），`complex` 时才是 `st_table` 的条目数（`ext/objspace/objspace_dump.c:612-627`）。

### 3.3 类可以提前知道自己要多大：`max_iv_count`

对象分配时并不是从 `RObject` 随便挑一个 32 字节槽再慢慢升级；类上有一个 `max_iv_count` 提示。定义 `initialize` 时，`vm_define_method` 会在方法表插入后估算它写了多少个 ivar（`vm_insnhelper.c:6294-6300`）：

```c
if (id == idInitialize && RB_TYPE_P(klass, T_CLASS) &&
    !RCLASS_SINGLETON_P(klass) && !RCLASS_EXPECT_NO_IVAR(klass) &&
    (rb_get_alloc_func(klass) == rb_class_allocate_instance)) {
    RCLASS_SET_MAX_IV_COUNT(klass, rb_estimate_iv_count(klass, (const rb_iseq_t *)iseqval));
}
```

然后 `rb_class_allocate_instance` 直接用 `RCLASS_MAX_IV_COUNT(klass)` 请求槽位（`gc.c:1327-1329`）。实测：

```ruby
class Two
  def initialize; @a = 1; @b = 2; end
end
class Three
  def initialize; @a = 1; @b = 2; @c = 3; end
end
class Ten
  def initialize; @a = @b = @c = @d = @e = @f = @g = @h = @i = @j = 1; end
end

show(:Object, Object.new)
show(:Two, Two.new)
show(:Three, Three.new)
show(:Ten, Ten.new)
```

```text
[:Object, {"type" => "OBJECT", "shape_id" => 0, "slot_size" => 32, "embedded" => true, "ivars" => 0, "memsize" => 32}]
[:Two, {"type" => "OBJECT", "shape_id" => 14, "slot_size" => 32, "embedded" => true, "ivars" => 2, "memsize" => 32}]
[:Three, {"type" => "OBJECT", "shape_id" => 15, "slot_size" => 40, "embedded" => true, "ivars" => 3, "memsize" => 40}]
[:Ten, {"type" => "OBJECT", "shape_id" => 25, "slot_size" => 96, "embedded" => true, "ivars" => 10, "memsize" => 96}]
```

`Two` 要 2 个字段拿到 32 字节槽；`Three` 要 3 个字段拿到 40 字节槽；`Ten` 要 10 个字段拿到 96 字节槽。也就是说，如果 `initialize` 一次性按固定顺序定义 ivar，对象一开始就足够大，不用后续再外挂 `imemo_fields`；如果后来才在别的方法里加第二个、第三个 ivar，才会走 3.2 的搬迁路径。

## 四、一次 `Object.new` 经过哪些函数

把 3.3 的分配、初始化和 GC 槽位串起来，完整调用链是：

```text
Class#new (rb_class_new_instance_pass_kw)  object.c:2344-2353 (注册于 object.c:4702)
  → rb_class_alloc                          object.c:2281-2286
      → class_get_alloc_func            object.c:2289-2301
        → rb_get_alloc_func             vm_method.c:1874-1882
          → RCLASS_ALLOCATOR(klass)     internal/class.h:641-647
      → class_call_alloc_func           object.c:2314-2324
        → rb_class_allocate_instance    gc.c:1327-1329
          → rb_class_allocate_instance_capa  gc.c:1289-1323
            → robject_embedded_size(max_iv_count)
            → rb_newobj_of_with_shape(klass, T_OBJECT, ...)
              → rb_newobj               gc.c:1210-1217
                → newobj_body           gc.c:1174-1183
                  → rb_gc_impl_new_obj  gc/default/default.c:3630-3664
                    → 按 alloc_size 选 heap_idx / slot_size
    → rb_obj_call_init_kw(obj, ..., initialize)  → 调用 initialize
```

几个关键点：

1. **`Class#new` 分配完对象后才调 `initialize`**：`Class#new` 注册到 `rb_class_new_instance_pass_kw`（`object.c:4702`），它先 `rb_class_alloc(klass)`，再 `rb_obj_call_init_kw(obj, argc, argv, RB_PASS_CALLED_KEYWORDS)`（`object.c:2344-2353`；`rb_class_new_instance_kw` 在 `object.c:2356-2364` 是同一模式的显式 kw 版本）。`Class#allocate` 只做前半段，所以 `A.allocate` 不运行 `initialize`，`@ivar` 未赋值（读出来是 `nil`，`instance_variables` 仍是空的）。
2. **分配器由类持有，子类默认继承父类**：`rb_cBasicObject` 启动时 `RCLASS_SET_ALLOCATOR(rb_cBasicObject, rb_class_allocate_instance)`（`class.c:1456`）；定义新类（`Class.new` / `rb_class_boot`）时 `RCLASS_SET_ALLOCATOR(klass, RCLASS_ALLOCATOR(super))`（`class.c:752-755`，`rb_class_s_new` 在 `object.c:2218-2222` 也设一次）。所以 Ruby 普通对象默认都走 `rb_class_allocate_instance`，除非 C 扩展定义了自定义 allocator。
3. **单例类走不进这条路**：`class_get_alloc_func` 一开头就检查 `RCLASS_SINGLETON_P(klass)`，直接抛 `TypeError: can't create instance of singleton class`（`object.c:2293-2296`）；`RCLASS_ALLOCATOR` 宏自己也断言非单例（`internal/class.h:641-655`），因为 union 里 `allocator` 和 `attached_object` 共用一格。
4. **`RCLASS_MAX_IV_COUNT` 在进入 GC 前就决定了请求大小**：`rb_class_allocate_instance_capa` 在 `max_iv_count > rb_shape_max_capacity()` 时直接走 complex 分支（`gc.c:1293-1296`），否则算 `robject_embedded_size(max_iv_count)` 并 `rb_newobj_of_with_shape(klass, T_OBJECT, rb_shape_transition_robject(0), size)`（`gc.c:1298-1303`）。
5. **GC 选完实际槽位后要回写容量位**：`newobj_body` 拿到 `actual_alloc_size` 后调用 `rb_shape_transition_slot_size(shape_id, actual_alloc_size)`（`gc.c:1177-1183`），再用 `RBASIC_SET_FULL_SHAPE_ID_NO_CHECKS` 把 shape 写到对象头；这就是 3.3 里 `Three` 的 `shape_id` 容量位变成 3、`Ten` 变成 10 的地方。默认 GC 在 `rb_gc_impl_new_obj` 里用 `heap_idx_for_size` 选 page 的 size class，再把 `actual_alloc_size` 返回（`gc/default/default.c:3630-3664`）。

## 五、`object_id`：堆对象的第一次调用会改 shape

### 5.1 立即值与堆对象的分叉

`rb_obj_id` 先分叉：`SPECIAL_CONST_P(obj)` 直接把 `VALUE` 转成数字（见 §1.3）；堆对象进入 `object_id(obj)`（`gc.c:2435-2460`）。默认路径是 `object_id0`（`gc.c:2415-2433`）：

```c
static VALUE
object_id0(VALUE obj)
{
    VALUE id = Qfalse;
    shape_id_t shape_id = RBASIC_SHAPE_ID(obj);

    if (rb_shape_has_object_id(shape_id)) {
        return object_id_get(obj, shape_id);
    }

    shape_id_t object_id_shape_id = rb_obj_shape_transition_object_id(obj);

    id = generate_next_object_id();
    rb_obj_field_set(obj, object_id_shape_id, 0, id);

    RUBY_ASSERT(rb_obj_shape_has_id(obj));

    return id;
}
```

`generate_next_object_id()` 用原子计数器递增，再乘 `OBJ_ID_INCREMENT`（`gc.c:2355-2369`）：

```c
#define OBJ_ID_INCREMENT (RUBY_IMMEDIATE_MASK + 1)
#define LAST_OBJECT_ID() (object_id_counter * OBJ_ID_INCREMENT)
```

`RUBY_IMMEDIATE_MASK + 1` 在 `USE_FLONUM` 下是 `0x07 + 1 = 8`，所以堆对象的 id 总是 8 的倍数，不会和任何立即值的 id 冲突（立即值低位不是 `...000` 的堆对象 id 空间）。

`rb_obj_shape_transition_object_id` 在 shape 树上加一条 `SHAPE_OBJ_ID` 边（`shape.c:692-710`），然后 `rb_obj_field_set(..., 0, id)` 把 id 放进字段 0。于是第一次调用 `object_id` 会产生三个可见变化：shape 从 `0` 变成带 `HAS_OBJECT_ID` 的节点、`ivars` 计数字段 +1、字段 0 被 object_id 占用；后续 ivar 的下标整体后移（这就是 `object_id` 与写 ivar 交互的根源，详见 [shape 系统的边界](/posts/cruby-shape-system/) §6.2）。

实测：

```ruby
o = Object.new
show(:before_id, o)
id = o.object_id
show(:after_id, o)
p [id, id & 7]
```

```text
[:before_id, {"type" => "OBJECT", "shape_id" => 0, "slot_size" => 32, "embedded" => true, "ivars" => 0, "memsize" => 32}]
[:after_id, {"type" => "OBJECT", "shape_id" => 1, "slot_size" => 32, "embedded" => true, "ivars" => 1, "memsize" => 32}]
[8, 0]
```

注意 `ivars` 从 0 变成 1 并不表示 `@x` 被创建了：`ObjectSpace.dump` 这里数的是 shape 的 `RSHAPE_LEN`，`object_id` 占的是那个内部 `SHAPE_OBJ_ID` 字段，`o.instance_variables` 仍然是 `[]`。

### 5.2 类和模块是例外：`RClass.object_id` 字段

类/模块不能把 object_id 存进 shape 字段，因为 Ruby::Box 下同一类在不同 box 里可能有不同的 `fields_obj`；所以 `object_id` 对 `T_CLASS` / `T_MODULE` 走 `class_object_id`，直接读写 `RClass` 结构里那个 `object_id` 槽（`gc.c:2378-2392`）：

```c
static VALUE
class_object_id(VALUE klass)
{
    VALUE id = RUBY_ATOMIC_VALUE_LOAD(RCLASS(klass)->object_id);
    if (!id) {
        ...
        id = generate_next_object_id();
        VALUE existing_id = RUBY_ATOMIC_VALUE_CAS(RCLASS(klass)->object_id, 0, id);
        ...
    }
    return id;
}
```

这正好呼应 [类对象结构](/posts/cruby-rclass-classext-singleton/) 里 `RClass` 的第二个字段：`RBasic basic; VALUE object_id;`（`internal/class.h:90-97`）。普通对象的 object_id 在 shape/fields 里，类对象的 object_id 在 `RClass.object_id` 里，是同一个概念的两套存储。

## 六、ivar 不只在 `RObject` 里：`rb_obj_fields` 的类型分派

`RObject` 是普通实例的家，但 Ruby 的其他堆对象也都有 ivar（比如给字符串/数组加实例变量、给 `T_DATA` 对象加实例变量）。统一入口是 `rb_obj_fields(obj, field_name)`（`variable.c:1403-1444`），按 `BUILTIN_TYPE(obj)` 分派：

| 对象类型 | `rb_obj_fields` 取哪里 | 说明 |
| --- | --- | --- |
| `T_IMEMO` | 若 `IMEMO_TYPE_P(obj, imemo_fields)` 就返回 `obj` 自己 | fields 对象本身也走同一套读取 |
| `T_OBJECT` | `ROBJECT_FIELDS_OBJ(obj)` | embedded 返回 `obj`，extended 返回 `as.extended`（`shape.h:711-717`） |
| `T_CLASS` / `T_MODULE` | `RCLASS_WRITABLE_FIELDS_OBJ(obj)` | 类的 `fields_obj` 在 `rb_classext_t` 里 |
| `T_DATA` | `RTYPEDDATA(obj)->fields_obj` | TypedData 在结构里留了 `VALUE fields_obj`（`include/ruby/internal/core/rtypeddata.h:397-404`） |
| `T_STRUCT` | `RSTRUCT_FIELDS_OBJ(obj)` | 结构体也有自己的 fields_obj 指针 |
| 其他（`T_STRING` / `T_ARRAY` 等） | 全局 `generic_fields_tbl_`，结果缓存在 `ec->gen_fields_cache` | 这些对象没有专用 fields 字段，只能挂全局表；`rb_obj_gen_fields_p` 判断是否走这条路（`shape.h:470-483`） |

读一个字段时，先用 shape 找到字段下标，再从 `rb_obj_fields` 返回的字段持有者（embedded 时可能直接是 `obj` 自己，也可能是独立的 `imemo_fields`）里按下标取（`variable.c:1580-1597`）：

```c
VALUE
rb_obj_field_get(VALUE obj, shape_id_t target_shape_id)
{
    VALUE fields_obj = rb_obj_fields(obj, RSHAPE_EDGE_NAME(target_shape_id));

    if (UNLIKELY(rb_shape_complex_p(target_shape_id))) {
        st_table *fields_hash = rb_imemo_fields_complex_tbl(fields_obj);
        VALUE value = Qundef;
        st_lookup(fields_hash, RSHAPE_EDGE_NAME(target_shape_id), &value);
        return value;
    }

    attr_index_t index = RSHAPE_INDEX(target_shape_id);
    return rb_imemo_fields_ptr(fields_obj)[index];
}
```

这张表把「对象类系统」的两半接起来了：**`RBasic.klass` 决定方法查找，`shape` + `rb_obj_fields` 决定 ivar / 内部字段落在哪**。类对象的 `fields_obj` 也在 `RClass` 的 classext 里，和普通对象共享同一套 `imemo_fields` 和 shape 树；所以在 CRuby 里，“类也是对象”不只是 Ruby 语法糖，类对象的 ivar 和实例的 ivar 走的是同一套字段基础设施。

## 七、对象与 GC：GC 怎么读一个 `RObject`

`RObject` 的标记与压缩更新都依赖 `shape_id` 的 layout 位，分支很短（`gc.c:3940-3956`）：

```c
case T_OBJECT: {
    shape_id_t shape_id = RBASIC_SHAPE_ID(obj);
    if (rb_shape_embedded_p(shape_id)) {
        uint32_t len = RSHAPE_LEN(shape_id);
        const VALUE * const ptr = ROBJECT(obj)->as.ary;
        for (uint32_t i = 0; i < len; i++) {
            gc_mark_internal(ctx, ptr[i]);
        }
    }
    else {
        if (!ctx->checking_shareable) {
            gc_mark_internal(ctx, ROBJECT(obj)->as.extended);
        }
    }
    break;
}
```

- embedded：按 `RSHAPE_LEN(shape_id)` 遍历 `as.ary`；`RSHAPE_LEN` 是 shape 节点上的 `next_field_index`（`shape.h:115-125`），所以字段数量和顺序完全由 shape 决定；
- extended：只标 `as.extended` 那个 `imemo_fields`，`imemo_fields` 再按自己的 shape 标记其中的 `VALUE`；
- compaction 时 `rb_gc_update_object_references` 对 `T_OBJECT` 调 `gc_ref_update_object`（`gc.c:5513-5514`），同样根据 layout 处理内嵌或外部字段；
- 对象头的 `klass` 本身也在标记时被扫（`gc_mark_internal(ctx, RBASIC(obj)->klass)`），所以「对象 → 单例类 → attached_object → 对象」这条互指链会一起保活（详见 [类与单例类](/posts/cruby-class-vs-singleton-class/) 和 [CRuby 内部术语地图](/posts/cruby-internals-glossary/) §六）。

另外，修改对象头/字段时同样需要写屏障：`ROBJECT_SET_EXTENDED` 用 `RB_OBJ_WRITE`（`internal/object.h:75-81`），`RBASIC_SET_CLASS` 用 `RB_OBJ_WRITTEN`（`internal/object.h:67-73`）。这也是为什么 C 扩展里改 `klass`、`as.extended` 或 ivar 不能裸写指针。

## 八、对象侧 vs 类侧：一张对照表

把这篇和 [类对象结构](/posts/cruby-rclass-classext-singleton/)、[类与单例类](/posts/cruby-class-vs-singleton-class/) 拼在一起看：

| 维度 | 普通对象 `RObject` | 类对象 `RClass` | 单例类 |
| --- | --- | --- | --- |
| 公共前缀 | `RBasic { flags, klass }` | 同左 | 同左 |
| 类型 flag | `T_OBJECT` | `T_CLASS` / `T_MODULE` | `T_CLASS \| FL_SINGLETON` |
| 身体 | `as.ary` / `as.extended` | `RClass` 后紧跟 `rb_classext_t` | 同 `RClass`，union 走 `singleton_class` 分支 |
| ivar/字段 | 内嵌 / `imemo_fields` / `st_table`；字符串等走 generic 表 | `classext.fields_obj` | 独立的一份 `fields_obj`（`#<Class:o>` 的 ivar 在单例类上） |
| shape 布局 | `SHAPE_ID_LAYOUT_ROBJECT` / `EXTENDED` | `RCLASS` / `OTHER`（boxable） | 同 `RClass` |
| `klass` 指向 | 真实类；有单例类后指向 `#<Class:o>` | 自己的元类 `#<Class:A>` | 元元类 / 真实类的元类；`class_real` 会跳过 |
| 分配入口 | `rb_class_allocate_instance_capa` → GC size class | `rb_class_allocate_instance` 同样走这个入口 | `Class#new` / `class_get_alloc_func` 直接拒绝 |
| object_id | 立即值来自 `VALUE`；堆对象写入 shape 字段 0 | `RClass.object_id` 字段 | 同 `RClass`（`object_id` 也在 `RClass.object_id`） |
| GC | 按 layout 标 `as.ary` 或 `as.extended` | 标 `rb_classext_t` 的各张表，外加 `attached_object`（仅单例类） | 同左，且标 `attached_object` |

**结论速记**：

- `VALUE` 是 8 字节无符号整数（64 位 Linux）；立即值靠低位标记活在一个字里，堆对象靠 `RBasic { flags, klass }` 开头。
- `flags` 低 5 位是 `T_*`，高 32 位（64 位）是 `shape_id`，中间是对象标志；mark 位在 heap page 位图里。
- `RObject` 的字段布局由 shape 的 layout/capacity 位决定：内嵌 `as.ary`、外挂 `imemo_fields`、或退化成 `st_table`；`Object.new` 的 32 字节槽给两个内嵌字段。
- 对象分配是 `Class#new` → allocator → `rb_class_allocate_instance_capa` → GC size class → 回写容量位；`initialize` 的 `max_iv_count` 让类提前知道要多大。
- `object_id` 对立即值是位模式本身；对堆对象是一次 `SHAPE_OBJ_ID` 转移并把 id 存进字段 0；类和模块则用 `RClass.object_id`。
- 类侧和实例侧共享 `RBasic`、shape、`imemo_fields` 与 GC 标记框架：类篇讲 `RClass`/`rb_classext_t`，这篇讲 `RObject`/对象头/分配，两篇合起来才是完整的 CRuby 对象类系统。

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@e83592ba14`](https://github.com/ruby/ruby/tree/e83592ba14)。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `include/ruby/internal/value.h` | L102-L110 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/value.h#L102-L110) |
| `include/ruby/internal/value.h` | L112-L121 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/value.h#L112-L121) |
| `include/ruby/internal/special_consts.h` | L97-L106 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/special_consts.h#L97-L106) |
| `include/ruby/internal/special_consts.h` | L246-L330 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/special_consts.h#L246-L330) |
| `include/ruby/internal/core/rbasic.h` | L67-L96 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/core/rbasic.h#L67-L96) |
| `include/ruby/internal/core/rbasic.h` | L83-L92 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/core/rbasic.h#L83-L92) |
| `include/ruby/internal/core/rbasic.h` | L165-L170 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/core/rbasic.h#L165-L170) |
| `include/ruby/internal/value_type.h` | L111-L146 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/value_type.h#L111-L146) |
| `include/ruby/internal/value_type.h` | L181-L193 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/value_type.h#L181-L193) |
| `shape.h` | L23-L38 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/shape.h#L23-L38) |
| `shape.h` | L115-L125 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/shape.h#L115-L125) |
| `shape.h` | L154-L188 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/shape.h#L154-L188) |
| `shape.h` | L356-L364 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/shape.h#L356-L364) |
| `shape.h` | L470-L483 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/shape.h#L470-L483) |
| `shape.h` | L711-L717 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/shape.h#L711-L717) |
| `shape.h` | L711-L730 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/shape.h#L711-L730) |
| `gc/default/default.c` | L247-L251 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc/default/default.c#L247-L251) |
| `gc/default/default.c` | L1177-L1191 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc/default/default.c#L1177-L1191) |
| `gc/default/default.c` | L3630-L3664 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc/default/default.c#L3630-L3664) |
| `internal/object.h` | L54-L73 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/object.h#L54-L73) |
| `internal/object.h` | L61-L73 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/object.h#L61-L73) |
| `internal/object.h` | L67-L73 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/object.h#L67-L73) |
| `internal/object.h` | L75-L81 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/object.h#L75-L81) |
| `internal/object.h` | L83-L90 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/object.h#L83-L90) |
| `include/ruby/internal/core/robject.h` | L51-L75 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/core/robject.h#L51-L75) |
| `object.c` | L248-L291 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/object.c#L248-L291) |
| `object.c` | L2218-L2222 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/object.c#L2218-L2222) |
| `object.c` | L2281-L2301 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/object.c#L2281-L2301) |
| `object.c` | L2293-L2296 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/object.c#L2293-L2296) |
| `object.c` | L2344-L2353 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/object.c#L2344-L2353) |
| `object.c` | L2356-L2364 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/object.c#L2356-L2364) |
| `object.c` | L4702 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/object.c#L4702) |
| `gc.c` | L1174-L1183 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc.c#L1174-L1183) |
| `gc.c` | L1177-L1183 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc.c#L1177-L1183) |
| `gc.c` | L1289-L1329 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc.c#L1289-L1329) |
| `gc.c` | L1293-L1296 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc.c#L1293-L1296) |
| `gc.c` | L1298-L1303 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc.c#L1298-L1303) |
| `gc.c` | L1327-L1329 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc.c#L1327-L1329) |
| `gc.c` | L2355-L2369 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc.c#L2355-L2369) |
| `gc.c` | L2378-L2392 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc.c#L2378-L2392) |
| `gc.c` | L2415-L2433 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc.c#L2415-L2433) |
| `gc.c` | L2435-L2460 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc.c#L2435-L2460) |
| `gc.c` | L2559-L2567 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc.c#L2559-L2567) |
| `gc.c` | L3940-L3956 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc.c#L3940-L3956) |
| `gc.c` | L5513-L5514 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc.c#L5513-L5514) |
| `vm_insnhelper.c` | L6294-L6300 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_insnhelper.c#L6294-L6300) |
| `shape.c` | L692-L710 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/shape.c#L692-L710) |
| `variable.c` | L1403-L1444 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/variable.c#L1403-L1444) |
| `variable.c` | L1412-L1413 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/variable.c#L1412-L1413) |
| `variable.c` | L1554-L1556 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/variable.c#L1554-L1556) |
| `variable.c` | L1580-L1597 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/variable.c#L1580-L1597) |
| `internal/class.h` | L90-L97 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/class.h#L90-L97) |
| `internal/class.h` | L90-L102 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/class.h#L90-L102) |
| `internal/class.h` | L641-L655 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/class.h#L641-L655) |
| `include/ruby/internal/core/rstring.h` | L196-L208 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/core/rstring.h#L196-L208) |
| `include/ruby/internal/core/rarray.h` | L127-L133 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/core/rarray.h#L127-L133) |
| `include/ruby/internal/core/rtypeddata.h` | L397-L404 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/core/rtypeddata.h#L397-L404) |
| `internal/imemo.h` | L32-L49 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/imemo.h#L32-L49) |
| `include/ruby/internal/globals.h` | L173-L196 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/globals.h#L173-L196) |
| `include/ruby/internal/fl_type.h` | L141-L147 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/fl_type.h#L141-L147) |
| `class.c` | L752-L755 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L752-L755) |
| `class.c` | L1358 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L1358) |
| `class.c` | L1456 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L1456) |
| `ext/objspace/objspace_dump.c` | L612-L627 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/ext/objspace/objspace_dump.c#L612-L627) |

<!-- source-index:end -->

## 参考

- CRuby `e83592ba14`：`include/ruby/internal/value.h`、`include/ruby/internal/special_consts.h`、`include/ruby/internal/core/rbasic.h`、`include/ruby/internal/core/robject.h`、`internal/object.h`、`object.c`、`gc.c`、`gc/default/default.c`、`variable.c`、`shape.h`、`shape.c`、`vm_insnhelper.c`、`ext/objspace/objspace_dump.c`
- 关联：[CRuby 的类对象结构](/posts/cruby-rclass-classext-singleton/)、[CRuby 的类与单例类](/posts/cruby-class-vs-singleton-class/)、[CRuby 的方法存在哪、怎么找](/posts/cruby-methods-memory-model/)、[实例变量存在哪](/posts/cruby-ivar-shape-fields/)、[CRuby shape 系统的边界](/posts/cruby-shape-system/)、[CRuby 内部术语地图](/posts/cruby-internals-glossary/)
