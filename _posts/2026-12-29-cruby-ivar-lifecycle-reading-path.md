---
title: "沿着一个实例变量的生命周期读 CRuby：从 `@name = 'Sky'` 到 Shape IC"
date: 2026-12-29 13:00:00 -0600
categories: [ruby, internals]
tags: [ruby, cruby, source-code, object-model, shape, ivar, memory-model, inline-cache, ractor]
description: >-
  不要从 shape.c 第一行开始读。跟着一个实例变量走完创建、读取、修改、删除：
  `instance_variable_set` 和 `@name =` 是两条入口，后者编译成 `setinstancevariable`
  指令并自带每指令 IVC；两条路径在 `ivar_set` / shape 查询处汇合，再到 shape 树、
  `obj_field_set` 和 inline cache。源码钉在 `e83592ba14`，并用本机 `./ruby` 实测
  shape 分叉、删除后的重接与多 Ractor 的 atomic 边发布。
---

> 源码：[ruby/ruby](https://github.com/ruby/ruby)，commit `e83592ba14`（`ruby 4.1.0dev`，2026-11-02），行号以该版本为准，文末有 permalink 索引。
> 实验：本机同一 commit 的 `./ruby` + `objspace` 扩展；shape id 是进程内分配顺序，跨进程不可比，只看父子关系和分支结构。
>
> 站内分工（这一篇是“读法”篇，不重复其他篇已经逐行拆过的细节）：
> - 对象头、`RObject`、分配路径与 `object_id`：[CRuby 的对象结构](/posts/cruby-object-rbasic-robject/)；
> - 内联/外挂、四条写路径、GC 标记与 compaction：[实例变量存在哪](/posts/cruby-ivar-shape-fields/)；
> - 跨版本差异、127 个字段分水岭、8 次分叉退化、T_CLASS 的 shape 镜像：[CRuby shape 系统的边界](/posts/cruby-shape-system/)；
> - 原始设计动机、16→32 位之争、inline cache 提案：[Object Shapes 提案（Feature #18776）](/posts/cruby-object-shapes-proposal/)；
> - 术语速查：[CRuby 内部术语地图](/posts/cruby-internals-glossary/)。
>
> 这一篇把上面几篇串成一条可以照着追踪的调用链：一个 ivar 从“名字”变成“对象里的一个 VALUE”，
> 再被读出来、改掉、删掉，沿途每一步落在哪个函数、哪个结构、哪个缓存字段上。

## TL;DR

- **两条入口，不是同一条路径**：`obj.instance_variable_set(:@name, "Sky")` 是普通方法调用，落到 `rb_obj_ivar_set_m` → `rb_ivar_set` → `ivar_set`；`@name = "Sky"` 先被编译成一条 `setinstancevariable :@name, <is:0>` 指令，落到 `vm_setinstancevariable`，有每指令 IVC 快路径（`object.c:3124-3129`、`variable.c:2150-2155`、`insns.def:222-230`、`compile.c:11299-11308`）。
- **写的汇合点是 `ivar_set`，但 VM 快路径绕过它**：`vm_setivar` 先校验 IVC 里的 source shape offset、目标 index 和容量；命中就直接 `RB_OBJ_WRITE` 并改 shape id。不命中才走 `vm_setivar_slowpath` → `rb_ivar_set_index` → `ivar_set` → `obj_ivar_set`（`vm_insnhelper.c:1485-1522`、`vm_insnhelper.c:1391-1412`、`variable.c:2127-2161`）。
- **“加 ivar”是一次 shape 转移**：`generic_shape_ivar` 先查当前 shape 的父链有没有同名 ivar；没有才 `rb_obj_shape_transition_add_ivar`。`get_next_shape_internal` 在父节点的 `edges` 里查 `(parent shape, ID)`，有就复用，没有才分配一个新的 `rb_shape` 节点并把 `next_field_index` 加一（`variable.c:1974-1989`、`shape.c:627-690`、`shape.c:526-553`）。
- **shape 存布局，值不存 shape 里**：`rb_shape` 只有 `edges`、`edge_name`、`parent_offset`、`next_field_index`、`capacity`、`type`；值在 `RObject` 的内嵌数组或 `as.extended` 指向的 `imemo_fields` 里。读路径拿到的只是 `index = next_field_index - 1`（`shape.h:115-123`、`shape.h:711-716`、`shape.c:729-752`）。
- **读路径也是“比 shape + 取下标”**：`vm_getivar` 用 `RBASIC_SHAPE_ID_FOR_READ(fields_obj)` 和 IVC 里的 `shape_offset` 比较，命中直接 `ivar_list[cache.index]`；miss 用 `rb_shape_get_iv_index_with_hint` 查父链，查不到就缓存 `ATTR_INDEX_NOT_SET`。`instance_variable_get` 不走 IVC，直接 `rb_ivar_lookup` → `rb_shape_get_iv_index`（`vm_insnhelper.c:1242-1384`、`variable.c:1600-1650`）。
- **读取用父链，写入用 `edges`**：加 ivar 时在 `edges` 里找/建子节点；查 ivar 时沿 `parent_offset` 向上比对 `edge_name`。字段数超过 10 时，节点会建红黑树 ancestor cache，把查 ivar 从线性回溯降到一次树查找（`shape.c:32`、`shape.c:980-1048`）。
- **删除不删节点，而是重接一条分支**：`rb_obj_remove_instance_variable` → `rb_ivar_delete` → `rb_obj_shape_transition_remove_ivar`；`remove_shape_recursive` 把被删节点的父链重新拼成新 shape（可能复用已有节点，也可能新建并计入 variation），然后把字段数组左移；字段数缩回对象槽容量时还会重新内嵌（`variable.c:1718-1825`、`shape.c:828-891`）。
- **并发只影响“新建边”**：单 Ractor 下 `get_next_shape_internal` 直接读写 `shape->edges`；多 Ractor 下走 `get_next_shape_internal_atomic`：`shape_alloc` 原子领 ID，`edges` 用 CAS 发布，失败就 `goto retry`，保证同一 `(shape, id)` 只留下一条边（`vm_sync.h:42-54`、`shape.c:438-451`、`shape.c:556-624`）。
- **IC 不需要“失效通知”**：对象每次 shape 转移都会改自己的 `shape_id`，IC 里存着旧 `shape_offset`，下一次比较自然 miss 并重写。读路径的 mask 故意剥掉 frozen、capacity、object_id、layout 位；写路径保留 frozen 位，并额外检查容量（`shape.h:86-92`、`shape.h:595-693`）。
- **读源码的顺序**：先 `RBasic`/`RObject` 建立“值在哪”，再跟 `variable.c` 的读写，再看 `shape.h` 的 32 位布局与 `shape.c` 的转移/查询，最后才看 `vm_insnhelper.c` 的 IC。不要从 `shape.c` 第一行读——前三百多行大多是 ancestor 红黑树缓存的实现，主线从 `Init_default_shapes` 和 `get_next_shape_internal` 开始（`shape.c:1603-1670`、`shape.c:627-690`）。

<details markdown="1">
<summary>English · TL;DR</summary>

There are two entry points. `instance_variable_set` is a normal Ruby method call that ends at `rb_obj_ivar_set_m` → `rb_ivar_set` → `ivar_set`. `@name = "Sky"` is compiled into a `setinstancevariable` instruction and goes through `vm_setinstancevariable` with a per-instruction inline cache (IVC). The VM fast path `vm_setivar` compares the cached source shape offset and index, writes the value, and updates the shape id; only on a miss does it fall into `vm_setivar_slowpath` → `rb_ivar_set_index` → `ivar_set` → `obj_ivar_set`.

Adding an ivar is a shape transition. `generic_shape_ivar` first walks the current shape's parent chain to see whether the ivar already exists; if not, `rb_obj_shape_transition_add_ivar` calls `get_next_shape_internal`, which looks up `(parent_shape, ID)` in the parent's `edges`, reuses an existing child if present, and otherwise allocates a new `rb_shape` node and increments `next_field_index`. A shape stores only layout metadata; the value lives in the object's embedded fields or in an external `imemo_fields`, and the slot index is `next_field_index - 1`.

Reads compare `RBASIC_SHAPE_ID_FOR_READ(fields_obj)` with the cached shape offset and load `ivar_list[cache.index]` on a hit; on a miss they call `rb_shape_get_iv_index_with_hint`. Writes use `edges`; reads walk `parent_offset` and compare `edge_name`. Above ten fields, a red-black ancestor cache is built per shape node.

Deletion does not remove a shape node. `remove_shape_recursive` rebuilds a new shape by reattaching the remaining ivars under the removed ivar's parent, then `rb_ivar_delete` shifts the fields array left and may re-embed the fields into the object slot. Single-Ractor shape transitions use plain loads and stores; multi-Ractor transitions use `get_next_shape_internal_atomic`, where `shape_alloc` reserves ids atomically and `edges` is published with CAS, retrying on a lost race.

Inline caches need no invalidation protocol: every shape transition changes the object's shape id, so a stale cache entry simply mismatches and is rewritten. The read mask deliberately strips frozen, capacity, object-id and layout bits; the write mask keeps frozen and revalidates capacity separately.

</details>

## 零、先建立正确的心智模型：五个问题，一条路径

读实例变量实现时，先把“对象模型”拆成五个问题，而不是先背结构体字段：

| 问题 | 机制 | 源码入口 |
| --- | --- | --- |
| 实例变量叫什么？ | `ID`：`@name` 解析/编译后得到 interned ID | `object.c:2440-2452`（`check_setter_id`） |
| 变量值存在哪里？ | `RObject` 的内嵌字段，或 `as.extended` 指向的 `imemo_fields`；太复杂时是 `st_table` | `shape.h:711-716`、`variable.c:1403-1444` |
| 怎么知道变量在哪个位置？ | `rb_shape` 树节点 + 对象自己的 32 位 `shape_id` | `shape.h:23-38`、`shape.h:115-123` |
| 新增/删除变量时布局怎么变？ | `edges` 查找/创建转移；删除时重接父链得到另一个 shape | `shape.c:627-690`、`shape.c:828-891` |
| 为什么访问够快？ | 每条 ISeq 指令自带 IVC（或 `attr_*` 用 callcache `cc`），只比较 shape offset + index | `vm_insnhelper.c:1242-1384`、`vm_insnhelper.c:1485-1522` |

用一个最小的例子把路径画出来：

```ruby
class User
  def initialize
    @name = 'Sky'
    @age = 32
  end
end

user = User.new
```

抽象成“布局状态机”就是：

```text
User.new
  │
  ├─ 初始 shape S0（还没有 ivar）
  │
  ├─ set @name ──▶ S0 --(@name)--> S1，slot 0 写入 "Sky"
  │
  └─ set @age  ──▶ S1 --(@age)---> S2，slot 1 写入 32

最终对象：shape S2
  slot 0: @name = "Sky"
  slot 1: @age  = 32
```

注意这个简化模型里两个容易忽略的点，后面都会在源码里看到：

1. **shape 节点是全局共享的，shape id 不是**：节点只描述“父节点 + 边名 + 字段下标”；同一个节点可以被不同类的对象复用，但对象的 `shape_id` 还打包了容量、layout、frozen 等位（`shape.h:23-38`、`shape.h:240-258`）。
2. **`@name` 和动态 API 不是同一条调用栈**：`instance_variable_set` 是普通 Ruby 方法，每次都要走 C API 和 shape 查询；`@name =` 是 YARV 指令，有每指令的 inline cache。它们只在慢路径的 `ivar_set` / shape 查询处汇合。

## 一、入口分叉：动态 API 与 YARV 指令

### 1.1 `instance_variable_set` 是一次普通方法调用

`instance_variable_set` 注册在 `Kernel` 上，C 函数是 `rb_obj_ivar_set_m`（`object.c:3124-3129`）：

```c
static VALUE
rb_obj_ivar_set_m(VALUE obj, VALUE iv, VALUE val)
{
    ID id = id_for_var(obj, iv, instance);
    if (!id) id = rb_intern_str(iv);
    return rb_ivar_set(obj, id, val);
}
```

读这个函数先看参数——三个 `VALUE` 各是什么、谁保证它们有效，再看函数体：

| 参数 | 类型 | Ruby 层对应 | 函数里怎么用 |
| --- | --- | --- | --- |
| `obj` | `VALUE`，借用的 receiver 引用 | `obj.instance_variable_set` 里的 `obj`，任意对象 | ① 传给 `id_for_var`：名字非法时 `obj` 被放进 `NameError`（实测 `e.receiver.equal?(obj)` 为 `true`）；② 传给 `rb_ivar_set`：frozen/Ractor 检查，再按 `T_OBJECT`/`T_CLASS`/其它类型分派写入路径 |
| `iv` | `VALUE`，Symbol / String / 能 `to_str` 的对象 | 变量名，`:@a` 或 `"@a"` | `rb_check_id` 查 ID 但不 intern（未 intern 的字符串得 0；非 Symbol/String 且不能 `to_str` 时在这里抛 `TypeError`，`symbol.c:1306-1313`）；`rb_is_instance_id` / `rb_is_instance_name` 校验 `@` 前缀（`object.c:2435-2452`）；`id == 0` 时函数体补一次 `rb_intern_str(iv)` |
| `val` | `VALUE`，任意 Ruby 对象（含 `nil`/`false`） | 要写入的值，不复制、不检查类型 | 只被写进槽位；`rb_ivar_set` 原样返回它，函数返回值就是 `val` |
| 返回值 | `VALUE` | 与 `val` 同一个对象 | `obj.instance_variable_set(:@a, x).equal?(x)` 为 `true` |

`static` 且注册时 arity 写 2（`rb_define_method(rb_mKernel, "instance_variable_set", rb_obj_ivar_set_m, 2)`，`object.c:4609`）：参数个数由 VM 在进入前检查，所以函数体里没有 `argc`，也不判断参数是否存在；三个 `VALUE` 在调用期间都由调用者栈帧持有，不需要 `RB_GC_GUARD`。

这条路径做三件事：

1. `id_for_var` 展开为 `check_setter_id`：从 Symbol/String 里拿 ID，并检查它是不是合法的实例变量名（`object.c:2435-2452`）。名字不合法会抛 `NameError`；字符串尚未 intern 时 `rb_check_id` 返回 0，set 会补一次 `rb_intern_str`。
2. `rb_ivar_set` 先做可修改性检查，再按对象类型分派（`variable.c:2150-2155`、`variable.c:2127-2147`）。
3. 对普通 `T_OBJECT`，进入 `obj_ivar_set` → `generic_shape_ivar` → `obj_field_set`；对 `T_CLASS`/`T_MODULE` 走 `class_ivar_set_ractor_check` + `class_ivar_set`；其他类型走 `generic_ivar_set`（`variable.c:2134-2146`）。

读 API 对称，但更短：`instance_variable_get` → `rb_obj_ivar_get` → `rb_ivar_get` → `rb_ivar_lookup`（`object.c:3090-3098`、`variable.c:1645-1650`、`variable.c:1600-1642`）。`rb_ivar_lookup` 直接从 `fields_obj` 的 shape 里查下标；没有 per-call-site IVC，也没有“上次读到的位置”缓存。

```text
obj.instance_variable_set(:@name, "Sky")
  └─ rb_obj_ivar_set_m
       └─ rb_ivar_set
            └─ ivar_set
                 └─ obj_ivar_set
                      ├─ generic_shape_ivar
                      └─ obj_field_set

obj.instance_variable_get(:@name)
  └─ rb_obj_ivar_get
       └─ rb_ivar_get
            └─ rb_ivar_lookup
                 └─ rb_shape_get_iv_index + fields[index]
```

### 1.2 `@name = "Sky"` 编译成 `setinstancevariable`，自带 IVC

同样是赋值，写成源码里的 `@name = "Sky"`，编译阶段走的是另一条线。`compile.c` 在 `NODE_IASGN` 和 `NODE_IVAR` 节点上分别发 `setinstancevariable` / `getinstancevariable`，并为每个节点调用 `get_ivar_ic_value` 分配一个 IVC 槽位序号（`compile.c:2474-2477`、`compile.c:11299-11308`、`compile.c:11420-11428`）：

```text
== disasm: #<ISeq:initialize@...>
0000 dupchilledstring                       "Sky"
0002 setinstancevariable                    :@name, <is:0>
0005 putobject                              32
0007 dup
0008 setinstancevariable                    :@age, <is:1>
0011 leave

== disasm: #<ISeq:name@...>
0000 getinstancevariable                    :@name, <is:0>
0003 leave
```

`<is:0>` 就是指令操作数 `IVC ic`：它是指向 `iseq_inline_iv_cache_entry` 的指针（`vm_core.h:292-295`、`vm_core.h:1462-1468`、`insns.def:207-230`）。每个 ISeq 有一块 `is_entries[]`，编译时：

- `setinstancevariable` 的 IVC 初始化为 `IVAR_CACHE_INIT`（全 1），同时把 `iv_set_name` 设为 `:@name` 的 ID；
- `getinstancevariable` 的 IVC 初始化为 `ROOT_SHAPE_ID` + `ATTR_INDEX_NOT_SET`（`compile.c:2914-2928`）。

这里 `iv_set_name` 也不是运行期查表用的：`rb_estimate_iv_count` 在定义 `initialize` 时遍历它的 `ivc_size` 个槽，统计 setivar 的 `iv_set_name`，用来估算类的 `max_iv_count`，进而影响对象分配时的槽位大小（`iseq.c:3174-3202`）。所以“实例变量的故事”其实从对象分配前就开始了。

### 1.3 两条入口在哪里汇合

| 操作 | 入口 | 有 IVC 快路径？ | 慢路径汇合点 |
| --- | --- | --- | --- |
| `obj.instance_variable_set` | `rb_obj_ivar_set_m` → `rb_ivar_set` | 否 | `ivar_set` → `obj_ivar_set` |
| `@x = v` | `setinstancevariable` → `vm_setinstancevariable` | 是（每指令 IVC） | `vm_setivar_slowpath` → `rb_ivar_set_index` → `ivar_set` |
| `obj.instance_variable_get` | `rb_obj_ivar_get` → `rb_ivar_get` | 否 | `rb_ivar_lookup` → `rb_shape_get_iv_index` |
| `@x` | `getinstancevariable` → `vm_getinstancevariable` | 是（每指令 IVC） | `vm_getivar` miss → `rb_shape_get_iv_index_with_hint` |
| `attr_reader` 生成的方法 | `vm_call_ivar` → `vm_getivar(..., cc, TRUE, ...)` | 是（callcache `cc`） | 同上，缓存挂在 `cc->aux_` 而不是 IVC 上 |

最后一行顺带说明：`attr_reader` 不是“另一套 ivar 存储”，它只是把同一个 `vm_getivar` 的缓存位置换成了调用点的 callcache（`vm_insnhelper.c:4100-4143`）；`attr_writer` 也用 `vm_setivar` / `vm_setivar_class` / `vm_setivar_default`（`vm_insnhelper.c:4109-4143`）。后面讲 IC 时，把 `is_attr=true` 当成“缓存放在 `cc` 里的同款实现”即可。

## 二、对象内存布局：shape 描述布局，VALUE 在槽里

先回答“值存在哪”和“shape 管什么”。所有堆对象开头都是 `RBasic`（`flags` + `klass`）；普通对象 `RObject` 在后面接一个 union（`include/ruby/internal/core/rbasic.h:67-96`、`include/ruby/internal/core/robject.h:51-75`）：

```c
struct RObject {
    struct RBasic basic;      // flags（高 32 位藏 shape_id） + klass
    union {
        VALUE ary[1];         // 内联：ivar 直接塞在对象槽里
        VALUE extended;       // 外挂：指向一个 imemo_fields
    } as;
};
```

`ROBJECT_FIELDS_OBJ(obj)` 把两种情况统一成一个 `fields_obj`：内联时返回 `obj` 自己，外挂时返回 `RObject.as.extended`（`shape.h:711-716`）。而 `RObject` 的实际槽位大小由 GC 的 size class 决定：`Object.new` 是 32 字节，`RBasic` 占 16，剩下 16 字节正好两个 `VALUE`；所以前两个 ivar 内联，第三个开始才去申请 `imemo_fields`（容量公式 `(slot_size - sizeof(RBasic)) / sizeof(VALUE)` 在 `shape.h:356-364`；分配链和 `max_iv_count` 细节见 [对象结构篇](/posts/cruby-object-rbasic-robject/)）。

`shape_id` 是 32 位打包结构（`shape.h:23-38`）：

```text
0-18   SHAPE_ID_OFFSET_MASK    shape 树节点下标
19-25  SHAPE_ID_CAPACITY_MASK  对象内嵌字段容量
26     FL_COMPLEX              退化为 st_table
27     FL_FROZEN               写保护（frozen / shareable）
28     FL_HAS_OBJECT_ID        有 SHAPE_OBJ_ID 转移
29-30  LAYOUT_MASK             物理布局（robject/rclass/extended）
```

64 位平台上，它藏在 `RBasic.flags` 的高 32 位；32 位平台才有独立的 `shape_id` 字段（`shape.h:154-164`、`include/ruby/internal/core/rbasic.h:58-62`、`include/ruby/internal/core/rbasic.h:94-96`）。

关键点：**全局 shape 树节点只描述“布局顺序 + 容量基准”，对象的 `shape_id` 还混有 capacity / layout 等对象私有位，以及 frozen / object_id / complex 等状态位**。所以更新对象 shape 时，`RBASIC_SET_SHAPE_ID` 会保留原对象的私有位，只替换节点下标和公共标志（`shape.h:67-76`、`shape.h:240-258`）：

```c
// shape.h:250-258 的简化逻辑
(shape_id & ~SHAPE_ID_FL_PRIVATE_MASK) |
(RBASIC_SHAPE_ID(obj) & SHAPE_ID_FL_PRIVATE_MASK)
```

这也解释了为什么“两个不同类的对象可以共享 shape 树节点，但不一定共享完整 shape id”：类对象和普通对象的 capacity/layout 位不同（T_CLASS 的镜像在 [shape 边界篇](/posts/cruby-shape-system/) 有实测）。

真正放进 shape 节点的只有这些字段（`shape.h:115-123`）：

```c
struct rb_shape {
    VALUE edges;              // ID -> child shape；单孩子时是指针打标记
    ID edge_name;             // 从父节点连到这里的 ivar 名
    redblack_id_t ancestor_index;
    shape_id_t parent_offset; // 父节点在 shape_list 的下标
    attr_index_t next_field_index; // 当前有几个字段（ivar 或 object_id）
    attr_index_t capacity;         // 容量基准
    enum shape_type type : 8;      // ROOT / IVAR / OBJ_ID
};
```

值不在 shape 里。对象当前 shape 的 `next_field_index` 告诉 CRuby“字段数组有多长”，某个 ivar 的下标由节点自己的 `next_field_index - 1` 给出（`shape.c:729-752`）。下一节跟踪一次真实写入。

## 三、第一次写 `@name = "Sky"`：沿着写路径逐层看

假设 `user = User.new` 已经在执行 `initialize`，对象还是 root shape（没有 ivar），`setinstancevariable :@name, <is:0>` 的 IVC 还是 `IVAR_CACHE_INIT`。调用链如下：

```text
setinstancevariable :@name, <is:0>
  │ insns.def:222-230
  ▼
vm_setinstancevariable()                       vm_insnhelper.c:1620-1645
  │ unpack IVC; try vm_setivar()
  ├─ hit ──────────────────────────────────────▶ RB_OBJ_WRITE + 改 shape id
  │
  └─ miss ─▶ vm_setivar_slowpath()             vm_insnhelper.c:1391-1412
               └─ rb_ivar_set_index()          variable.c:2158-2161
                    └─ ivar_set()              variable.c:2130-2147
                         └─ obj_ivar_set()     variable.c:2060-2065
                              ├─ generic_shape_ivar()      variable.c:1974-1989
                              │    ├─ rb_shape_find_ivar()  (父链找名字)
                              │    └─ rb_obj_shape_transition_add_ivar()  shape.c:894-907
                              │         └─ shape_get_next() → get_next_shape_internal()
                              └─ obj_field_set()   variable.c:2000-2057
                                   └─ 写入 VALUE / 必要时换 imemo_fields / 转 complex
```

### 3.1 先试 VM 快路径：`vm_setivar`

`vm_setinstancevariable` 先从 `ic->value` 原子读出一个 64 位打包值，解成 `rb_setivar_cache`，然后调用 `vm_setivar`（`vm_insnhelper.c:1627-1644`、`vm_insnhelper.c:1485-1522`）。对 `T_OBJECT`，快路径只有三步：

1. 算 `shape_id = RBASIC_SHAPE_ID(obj)`；用 `rb_setivar_cache_revalidate(shape_id, shape_id, cache)` 检查缓存是否仍然匹配；
2. 匹配后从 `ROBJECT_FIELDS_OBJ(obj)` 取得字段数组，写 `RB_OBJ_WRITE(fields_obj, &fields[cache.index], val)`；
3. 如果目标 shape 和当前不同，就改对象的 shape id；外挂时同时改 `fields_obj` 的 shape id（`vm_insnhelper.c:1493-1506`）。

`rb_setivar_cache_revalidate` 的逻辑很短，但浓缩了整个“写缓存”的校验条件（`shape.h:669-693`）：

```c
shape_id_t normalized_shape_id = shape_id & SHAPE_ID_WRITE_MASK;
if (normalized_shape_id != cache.source_shape_offset) return INVALID_SHAPE_ID;
if (cache.index >= RSHAPE_CAPACITY(fields_shape_id)) return INVALID_SHAPE_ID;
return rb_shape_transition_offset(shape_id, cache.dest_shape_offset);
```

- `SHAPE_ID_WRITE_MASK` 剥掉 capacity、object_id、layout 位，保留 frozen、complex 和 offset（`shape.h:91-92`）。所以换了 layout/capacity 位的同类对象仍可能命中缓存，但 frozen 对象会被挡到慢路径由 `rb_check_ivar_modifiable` 抛错。
- `cache.index >= RSHAPE_CAPACITY(fields_shape_id)` 是“字段数刚好卡到容量边界”的情况：即使布局没变，也要慢路径扩容/外挂。
- 通过后返回 `rb_shape_transition_offset(shape_id, cache.dest_shape_offset)`：把当前对象的 flags 和缓存里的目标节点 offset 拼起来（`shape.h:525-531`）。

第一次执行时，IVC 是全 1 的 `IVAR_CACHE_INIT`，`rb_setivar_cache_unpack` 取出的 source/dest offset 显然对不上当前 root shape，`vm_setivar` 返回 `Qundef`，于是进入慢路径。注意：**第一次写入的 `rb_check_ivar_modifiable` 是在 `vm_setivar_slowpath` 里做的**，不是 `vm_setivar` 里；而 `rb_ivar_set`（动态 API 入口）则自己做这项检查（`variable.c:2152`、`vm_insnhelper.c:1396`）。

### 3.2 慢路径：先查 shape，再决定要不要转移

`vm_setivar_slowpath` 记录 `previous_shape_id`，调 `rb_ivar_set_index`（注意它直接进 `ivar_set`，不再重复冻结检查），写入后再读 `next_shape_id`，把 `previous_shape_id`、`next_shape_id` 和 `index` 打包回 IVC（`vm_insnhelper.c:1398-1405`）：

```c
shape_id_t previous_shape_id = RBASIC_SHAPE_ID(obj);
attr_index_t index = rb_ivar_set_index(obj, id, val);
shape_id_t next_shape_id = RBASIC_SHAPE_ID(obj);
if (!rb_shape_complex_p(next_shape_id)) {
    uint64_t packed_cache = rb_setivar_cache_pack(
        RSHAPE_OFFSET(previous_shape_id),
        RSHAPE_OFFSET(next_shape_id),
        index);
    vm_cache_attr_index_set(is_attr, ic, cc, packed_cache);
}
```

`rb_setivar_cache_pack` 把 `index`（`attr_index_t`）、source offset、dest offset 依次塞进 64 位（实际位宽是 `uint8 + 19 + 19`，由 `shape.h:637-665` 的移位拼装；`rb_setivar_cache_unpack` 反向取回）。到下一次 `User.new` 执行同一条 `setinstancevariable :@name` 时，source 匹配 root、dest 指向 `@name` 节点、容量足够，就再也不进 shape 树查找，直接写并改 shape id 了。

慢路径进入 `ivar_set` 后按类型分派；对于 `T_OBJECT` 是 `obj_ivar_set`（`variable.c:2134-2136`、`variable.c:2060-2065`）：

```text
obj_ivar_set(obj, id, val)
  ├─ generic_shape_ivar(obj, id)  →  target_shape_id, new_ivar
  └─ obj_field_set(obj, target_shape_id, id, val)
```

### 3.3 `generic_shape_ivar`：先查有没有，再决定转移

`generic_shape_ivar` 只做两件事（`variable.c:1974-1989`）：

```c
shape_id_t current_shape_id = RBASIC_SHAPE_ID(obj);
shape_id_t target_shape_id = current_shape_id;

if (!rb_shape_complex_p(current_shape_id)) {
    if (!rb_shape_find_ivar(current_shape_id, id, &target_shape_id)) {
        new_ivar = true;
        target_shape_id = rb_obj_shape_transition_add_ivar(obj, id);
    }
}
```

- 如果当前 shape 里已经有 `@name`，`rb_shape_find_ivar` 返回 true，`target_shape_id` 是“当前 shape 的 flags + 已有 `@name` 节点的 offset”；`obj_field_set` 就会发现 `index < RSHAPE_LEN(current)`，走覆盖分支。
- 如果没有，`rb_obj_shape_transition_add_ivar` 调 `shape_get_next`；`shape_get_next` 先检查当前字段数是否已到 max capacity，再检查类 variation 预算（`RCLASS_VARIATION_COUNT(klass) < SHAPE_MAX_VARIATIONS`，即最多 8 个，`shape.h:99`、`shape.c:755-803`、`shape.c:772-799`），再把 `get_next_shape_internal` 的结果包装成带当前对象 flags 的 `shape_id_t`（`shape.c:894-907`）。

`rb_shape_find_ivar` 本身也值得记一眼：它不是查 `edges`，而是沿 `parent_offset` 向上走；字段少时线性回溯，字段数达到 `ANCESTOR_CACHE_THRESHOLD`（10）后如果存在 `ancestor_index`，先在红黑树里查（`shape.c:32`、`shape.c:980-1048`）：

```c
// shape.c:729-752: 找到名字后，下标 = next_field_index - 1
while (shape->parent_offset != INVALID_SHAPE_ID) {
    if (shape->edge_name == id) {
        case SHAPE_IVAR:
            *value = shape->next_field_index - 1;
            return true;
        ...
    }
    shape = RSHAPE(shape->parent_offset);
}
```

这个“读走父链、写走 edges”的非对称，是后面理解 shape 树的最重要一句话：`edges` 是从父到子的正向索引，用来在添加字段时复用/创建子节点；`parent_offset` 是子到父的反向链，用来回答“这个对象当前布局里，某个名字排第几”。

### 3.4 `get_next_shape_internal`：在 `edges` 里查或建一条边

`shape_get_next` 调到 `get_next_shape_internal(shape, id, SHAPE_IVAR, &variation_created, allow_new_shape)`（`shape.c:755-803`、`shape.c:627-690`）。核心逻辑可以缩成：

```c
VALUE edges_table = shape->edges;

if (edges_table) {
    if (SINGLE_CHILD_P(edges_table)) {
        rb_shape_t *child = SINGLE_CHILD(edges_table);
        if (child->edge_name == id) res = child;          // 单孩子直接比 ID
    }
    else {
        if (rb_managed_id_table_lookup(edges_table, id, &lookup_result))
            res = (rb_shape_t *)lookup_result;            // 多孩子查 id_table
    }
}

if (!res) {
    if (!new_variations_allowed || rb_shapes_count() > MAX_SHAPE_ID) res = NULL;
    else {
        rb_shape_t *new_shape = rb_shape_alloc_new_child(id, shape, SHAPE_IVAR);
        if (!edges_table) {
            shape->edges = TAG_SINGLE_CHILD(new_shape);   // 第一个孩子：指针低位打 tag
        }
        else {
            // 第二个孩子开始才建/复制可被 GC 管理的 id_table
            if (SINGLE_CHILD_P(edges_table)) { ... 建表，插入旧孩子 ... }
            rb_managed_id_table_insert(shape->edges, new_shape->edge_name, new_shape);
            *variation_created = true;
        }
        res = new_shape;
    }
}
```

这里藏着四个设计点：

1. **同一个 `(parent shape, ID)` 只应该有一个子节点**：这样 `S2` 才能唯一表示“`@name` 后接 `@age`”的布局；不同顺序（`@age` 后接 `@name`）是另一条边、另一个节点。这也是为什么 `@a, @b` 和 `@b, @a` 下标可能相同但 layout/shape 不同。
2. **单孩子优化**：`edges` 只有 0 或 1 个孩子时，不用分配哈希表，直接把子节点指针的最低位打 `1` 当作 tag（`shape.c:25-31`、`shape.c:668-683`）。只有出现第二个孩子时才升级成 `rb_managed_id_table`（可被 GC 标记/移动）。
3. **variation 预算**：`variation_created` 在“父节点本来已有孩子（上一个孩子），现在又挂上一个新孩子”时置 true；父节点的第一个孩子不置 true。`shape_get_next` 据此增加类的 `RCLASS_VARIATION_COUNT`，并在达到 `SHAPE_MAX_VARIATIONS` 时发出性能警告（`shape.c:786-800`）。超过预算后 `get_next_shape_internal` 返回 NULL，调用方退到 `COMPLEX`（`st_table`），这就是“一个类 shape 分叉太多会变慢”的源头。
4. **节点里的布局计数**：`rb_shape_alloc_new_child` 继承父节点的 `capacity`，必要时用 `shape_grow_capa` 按 GC slot size 扩大容量（`shape.c:515-523`），然后把 `next_field_index` 设为父节点 + 1，并设置 `type`/`edge_name`/`parent_offset`（`shape.c:526-553`、`shape.c:438-451`）。`shape_alloc` 自身总是用原子 CAS 领一个新的 `shape_next_id`，因为 shape 树是全局的、且可能被多 Ractor 并发创建。

### 3.5 `obj_field_set`：把值放进正确的槽，或换一个容器

拿到 `target_shape_id` 后，`obj_field_set` 决定这次写属于哪一种（`variable.c:2000-2057`）：

| 情况 | 判据 | 动作 |
| --- | --- | --- |
| 覆盖已有字段 | `index < RSHAPE_LEN(current_shape_id)` | `RB_OBJ_WRITE(fields_obj, &fields[index], val)`；shape id 不变 |
| 在现有容量内追加 | `index == RSHAPE_LEN(current)` 且 `index < RSHAPE_CAPACITY(current)` | 写 `fields[index]`，`RBASIC_SET_SHAPE_ID(obj, target_shape_id)` |
| 容量不够，换 `imemo_fields` | `index >= RSHAPE_CAPACITY(current)` | `imemo_fields_copy_append` 分配更大的字段对象，`ROBJECT_SET_EXTENDED`，把 layout 位改成 `EXTENDED` |
| 已太复杂 | `rb_shape_complex_p(target_shape_id)` | `st_insert(rb_imemo_fields_complex_tbl(fields_obj), field_name, val)` |

两个分支的代码细节：

```c
// 覆盖（variable.c:2033-2036）
if (index < RSHAPE_LEN(current_shape_id)) {
    RB_OBJ_WRITE(fields_obj, &rb_imemo_fields_ptr(fields_obj)[index], val);
    return index;
}

// 追加但容量不够（variable.c:2041-2044）
if (UNLIKELY(index >= RSHAPE_CAPACITY(current_shape_id))) {
    fields_obj = imemo_fields_copy_append(obj, fields_obj, current_shape_id, target_shape_id, val);
    ROBJECT_SET_EXTENDED(obj, fields_obj);
    RBASIC_SET_FULL_SHAPE_ID(obj, rb_shape_transition_layout(target_shape_id, SHAPE_ID_LAYOUT_EXTENDED));
}
```

`imemo_fields_copy_append` 新建一个 `imemo_fields`，先 `MEMCPY` 旧字段再写新字段（`variable.c:1894-1912`）。注意它传入的 owner 是 `obj`，所以新字段对象知道自己的 owner，GC 标记/compaction 才能把它和对象绑定起来。写值必须用 `RB_OBJ_WRITE` / `RB_OBJ_WRITTEN`（写屏障）；在 `T_OBJECT` 内联时 `fields_obj == obj`，外挂时 `fields_obj` 是独立的 `imemo_fields`，但两种情况的 `rb_imemo_fields_ptr(fields_obj)` 都指向字段数组（`shape.h:422-431`）。

写成功后回到 `vm_setivar_slowpath`：记录 `previous_shape_id → next_shape_id` 的转移和下标，下一次同指令就能走快路径。你可以把它理解成：**第一次写入花一次 shape 树查找，换来之后每次只比一个 32 位 offset 和取一个数组下标**。

## 四、读 `@name`：一次 shape 比较，一次数组下标

读的路径在 `vm_getivar`（`vm_insnhelper.c:1242-1384`）。先按对象类型拿 `fields_obj`：

```c
switch (BUILTIN_TYPE(obj)) {
  case T_OBJECT:
    fields_obj = ROBJECT_FIELDS_OBJ(obj);       // 内联时就是 obj 自己
    break;
  case T_CLASS:
  case T_MODULE:
    if (!rb_class_owned_p(obj)) { ... goto general_path; }  // 非 owner 做 shareability 检查
    fields_obj = RCLASS_WRITABLE_FIELDS_OBJ(obj);
    break;
  default:
    fields_obj = rb_obj_fields(obj, id);
}
```

然后取出用于比较的 shape 和缓存（`vm_insnhelper.c:1284-1296`）：

```c
shape_id_t shape_id = RBASIC_SHAPE_ID_FOR_READ(fields_obj);
VALUE *ivar_list = rb_imemo_fields_ptr(fields_obj);
rb_getivar_cache cache = rb_getivar_cache_unpack(
    vm_cache_attr_index_atomic_read(is_attr, ic, cc));

if (LIKELY(cache.shape_offset == shape_id)) {
    if (cache.index == ATTR_INDEX_NOT_SET) return default_value; // nil
    val = ivar_list[cache.index];                               // 快路径
}
```

几个容易混淆的点：

- **读的是 `fields_obj` 的 shape，不一定是 `obj` 的 shape**：内联时 `fields_obj == obj` 是同一个值；外挂/类对象时读的是独立的 `imemo_fields` / `fields_obj`（`variable.c:1600-1627` 的动态读也这么做）。
- **`RBASIC_SHAPE_ID_FOR_READ` 会剥位**：`SHAPE_ID_READ_ONLY_MASK` 去掉 frozen、capacity、object_id、layout 位，只保留 offset 和 complex（`shape.h:86-90`、`shape.h:166-172`）。所以一个 frozen 对象和一个未 frozen 对象，只要字段布局相同，可以共享同一份读 IC；读路径不需要关心 frozen。
- **`cache.index == ATTR_INDEX_NOT_SET` 是负缓存**：`rb_getivar_cache` 的 `index` 是 `attr_index_t`（uint8），`ATTR_INDEX_NOT_SET` 为全 1。第一次读一个不存在的 ivar 时，miss 分支在 shape 树里找不到，就会把 `(shape_id, ATTR_INDEX_NOT_SET)` 写回 IVC；下次同 shape 直接返回 `default_value`（`getinstancevariable` 传的是 `Qnil`，见 `vm_insnhelper.c:1614-1617`），不用再走父链。
- **miss 分支**：如果不是 complex，调用 `rb_shape_get_iv_index_with_hint(shape_id, id, &cache.index, &cache.shape_offset)`。这个函数除了查父链，还利用上次的 `shape_offset`/`index` 做“近亲分支”的短路：当 shape 有 ancestor cache 且字段数 ≥ 10 时，先在最多 `ANCESTOR_SEARCH_MAX_DEPTH`（2）层祖先内试着匹配缓存的 `index_hint`；没命中再退回 `shape_get_iv_index` 沿父链查找。找到就打包回 IVC；找不到就写入 `(shape_id, ATTR_INDEX_NOT_SET)`（`shape.c:926-977`、`vm_insnhelper.c:1341-1365`）。
- **complex 分支**：`st_lookup(table, id, &val)`；命不中返回 `default_value`（`vm_insnhelper.c:1331-1340`）。

动态 API `instance_variable_get` 没有 IVC，所以直接走 `rb_ivar_lookup`（`variable.c:1600-1642`）：

```c
VALUE fields_obj = rb_obj_fields(obj, is_class ? 0 : id);
if (!fields_obj) return undef;
shape_id_t shape_id = RBASIC_SHAPE_ID(fields_obj);
if (rb_shape_complex_p(shape_id)) {
    st_lookup(...);
} else {
    attr_index_t index = 0;
    if (!rb_shape_get_iv_index(shape_id, id, &index)) return undef;
    val = rb_imemo_fields_ptr(fields_obj)[index];
}
```

所以两条读路径最终都回答同一个问题：“在 `shape` 的父链里，`id` 对应的节点的 `next_field_index - 1` 是多少？”区别只是 VM 路径把答案缓存在每条指令的 IVC 里，动态 API 每次都重新问一遍 shape 树。

## 五、修改与删除：覆盖、扩容、退化与重接

### 5.1 修改已有 ivar

如果 `@name` 已经在对象里（`generic_shape_ivar` 查到已有节点），`target_shape_id` 的 offset 和当前 shape 相同，`obj_field_set` 走 `index < RSHAPE_LEN(current)` 的覆盖分支：只写 `fields[index]`，不改 shape id。对于 `@name = new_value` 这条指令，对应的 `vm_setivar` 缓存里 `source_shape_offset == dest_shape_offset`，所以后续对象也命中同一条直接写路径；`rb_setivar_cache_revalidate` 的断言里明确允许 `source == dest`（`shape.h:686`、`vm_insnhelper.c:1500-1506`）。

### 5.2 新增 ivar 与“外挂”边界

新增 ivar 总是走 `generic_shape_ivar` 的 `rb_obj_shape_transition_add_ivar`。`Object.new` 初始槽位有 2 个内嵌位置；前两个 `@name`/`@age` 在容量内追加，第三个 `@email` 就会触发 `index >= RSHAPE_CAPACITY`，调用 `imemo_fields_copy_append` 并切到 `SHAPE_ID_LAYOUT_EXTENDED`。对象自己的槽位大小仍然是 32 字节——多出来的是一个独立的 `imemo_fields` 对象，而不是让对象变大（实测见下一节和 [实例变量存在哪](/posts/cruby-ivar-shape-fields/)）。

### 5.3 删除：不删树节点，而是换一条 shape

`obj.remove_instance_variable(:@name)` 的路径是（`variable.c:2591-2608`、`variable.c:1718-1825`）：

```text
rb_obj_remove_instance_variable
  └─ rb_ivar_delete
       ├─ rb_obj_shape_transition_remove_ivar(obj, id, &removed_shape_id)   shape.c:864-891
       │    └─ remove_shape_recursive()   shape.c:828-861
       ├─ 如果 new_shape 是 complex：st_delete
       └─ 否则：memmove 左移字段、更新 shape id、必要时重新内嵌
```

`remove_shape_recursive` 是“重建形状”而不是“删除节点”：它递归向上找到要删的 `id`；如果删的是中间节点，就用 `shape_get_next` 从新的父节点重新拼出后续字段的节点（`shape.c:837-853`）。这个过程中可能命中已有节点（复用），也可能创建新节点并消耗该类的 variation 预算；如果预算用完，`rb_obj_shape_transition_remove_ivar` 会返回 `rb_shape_transition_complex(original_shape_id)`（`shape.c:883-889`）。

拿到 `next_shape_id` 后，`rb_ivar_delete` 真正做的事是：

- `removed_index = RSHAPE_INDEX(removed_shape_id)` 就是被删字段的下标；
- `MEMMOVE(&fields[removed_index], &fields[removed_index + 1], ...)` 把后面的字段整体左移，再 `RBASIC_SET_SHAPE_ID(fields_obj, next_shape_id)`（`variable.c:1765-1774`）；
- 对于外挂的 `T_OBJECT`，如果新字段数等于对象槽的 embedded capacity，就把字段从 `imemo_fields` 拷回对象内嵌数组，清掉外挂指针，layout 改回 `SHAPE_ID_LAYOUT_ROBJECT`（`variable.c:1776-1787`）；
- 如果字段数变成 0，把 `fields_obj` 置空（需要时走 `rb_free_generic_ivar`），对象 shape 回到 root 的布局（`variable.c:1788-1792`）；
- 如果已经 complex，直接 `st_delete`（`variable.c:1748-1755`）。

注意一个实现注释：这里重新内嵌是因为 **YJIT 假设相同 shape 的对象具有相同的 embeddedness**（`variable.c:1776-1780`）。这属于“性能优化引出的不变量”，后面读 YJIT 时会再见到；先知道 shape 树和对象 layout 位必须保持一致。

## 六、并发：单 Ractor 为什么可以走普通路径

`shape.c` 里那条分支是理解 Ractor 同步的入口（`shape.c:627-631`）：

```c
if (rb_multi_ractor_p()) {
    return get_next_shape_internal_atomic(shape, id, shape_type, variation_created, new_variations_allowed);
}
```

### 6.1 单 Ractor：GVL + 单对象空间

`rb_multi_ractor_p()` 在只有一个 main Ractor 时返回 false（`vm_sync.h:40-54`）。此时：

- 所有 Ruby 线程的 C 代码仍受 GVL 串行化，`shape->edges` 的读写不会并发；
- 只有一个对象空间，shape 树是全局的，但所有 `get_next_shape_internal` 调用都在同一个 Ractor 的临界区里；
- 对象本身也不是共享对象，写对象字段不需要 CAS。

所以普通路径用 `shape->edges = ...` 直接赋值，单孩子直接打 tag，不建立哈希表。

### 6.2 多 Ractor：CAS 保护 `edges` 的发布

一旦存在多个 Ractor / 对象空间，`rb_multi_ractor_p()` 返回 true；不同 Ractor 可以同时修改全局 shape 树，即使 `(shape, id)` 相同也可能同时执行“查找不到 → 申请新节点 → 发布到父节点”的流程。`get_next_shape_internal_atomic` 用 CAS 把“查/建边”做成无锁的乐观重试循环（`shape.c:556-624`）：

```text
retry:
  edges_table = ATOMIC_LOAD(shape->edges)
  在 edges_table 中查找 id
  ├─ 找到 → return 已有 child
  └─ 找不到且允许新 variation：
        new_shape = rb_shape_alloc_new_child(...)   // shape_alloc 内用原子 CAS 领 ID
        准备 new_edges（单孩子 tag / 复制 id_table 或建表 + 插入）
        if (CAS(shape->edges, edges_table, new_edges) != edges_table)
            goto retry;                              // 别人先更新了，重读再找
        RB_OBJ_WRITTEN(shape_tree_obj, Qundef, new_edges);
        return new_shape;
```

两个并发场景可以说明它保证了什么：

- **同一 `(shape, id)` 竞争**：A、B 都从同一父节点加 `@same`，都先分配了候选节点；A 的 CAS 先成功，把 `edges` 指向 A 的节点；B 的 CAS 失败，回到 `retry` 后从新 `edges` 里找到了 A 的节点并返回——最终父节点只有一个 `@same` 孩子。B 已经通过 `shape_alloc` 预领的节点没有被任何 `edges` 引用，成为 shape 数组里的孤立节点（浪费一个 shape id，但不会污染布局）。
- **不同 id 竞争**：A 加了 `@a`，把父节点的 `edges` 从空变成单孩子 tag；B 加 `@b` 时 CAS 失败，重读看到单孩子是 `@a`，于是新建 `id_table`，先插入 `@a` 再插入自己的 `@b`，再次 CAS；成功者的表才会被发布。`variation_created` 只在父节点已有孩子、又要挂上一个新孩子时置 true（第一个孩子不置），所以竞争下也不会漏记类的 variation。

`shape_alloc` 本身也用原子循环领 `shape_next_id`（`shape.c:438-451`），这是 `rb_shape` 节点地址和下标能并发唯一的前提；而 `RB_OBJ_WRITTEN(shape_tree_obj, ...)` 则保证发布后的 `new_edges` 对 GC 可见，GC 的 `shape_tree_mark_and_move` 才能沿 `shape->edges` 标记/移动 `id_table`（`shape.c:325-335`、`shape.c:358-367`）。

### 6.3 对象/类侧的并发检查

shape 树之外，对象/类字段本身也有 Ractor 保护：

- `rb_check_ivar_modifiable` 检查对象是否 frozen，或 shape 的 `FL_FROZEN` 位（shareable 对象可能 unfrozen 但 shape frozen），后者抛 `RactorIsolationError`（`variable.c:2068-2084`）。
- 类的实例变量写入前有 `class_ivar_set_ractor_check`：非 owner Ractor 不能写其他 Ractor 创建的类/模块的 ivar（`variable.c:1273-1285`）。`class_ivar_set` 把 `rb_multi_ractor_p()` 作为 `concurrent` 传入 `class_fields_ivar_set`，后者在并发且原地修改已有 `fields_obj` 时用 `RB_OBJ_ATOMIC_WRITE`，在 complex 表可能重建时先 `rb_imemo_fields_clone`（`variable.c:4551-4623`、`variable.c:4626-4644`）。
- 读别的 Ractor 拥有的类时，`vm_getivar` 的 `T_CLASS`/`T_MODULE` 快路径直接 `goto general_path`，因为 owner 之外还要检查返回值的 `rb_ractor_shareable_p`（`vm_insnhelper.c:1254-1274`、`variable.c:1629-1639`）。

所以“单 Ractor 普通路径、多 Ractor atomic 路径”的背后并不是只看 shape 树，而是整个对象模型的分层：普通对象按对象空间隔离，类/模块和 shape 树是共享的，共享的地方要么用 owner 规则禁止写，要么用 CAS / 原子写 / 克隆。

## 七、Inline Cache：shape 是布局的“版本号”

最后把镜头拉回指令本身。`getinstancevariable` / `setinstancevariable` 的第二个操作数是 `IVC ic`（`insns.def:207-230`），而 `ic->value` 是一个 64 位整数，按指令类型解释成两种结构（`vm_core.h:292-295`、`shape.h:595-665`）：

| 指令 | 缓存结构 | 打包内容 | 初始化 |
| --- | --- | --- | --- |
| `getinstancevariable` | `rb_getivar_cache` | `shape_offset` + `index`（`index` 是 `uint8`） | `ROOT_SHAPE_ID` + `ATTR_INDEX_NOT_SET`（`compile.c:2924-2927`） |
| `setinstancevariable` | `rb_setivar_cache` | `index` + `source_shape_offset` + `dest_shape_offset` | `IVAR_CACHE_INIT`（`compile.c:2920-2923`） |

读写命中条件分别由 `shape.h:669-693` 的 `rb_setivar_cache_revalidate` 和 `vm_getivar` 里的 `cache.shape_offset == shape_id` 完成。它不需要像方法缓存那样在类变化时全局失效，原因是：

1. 每个对象的 `shape_id` 在每次新增/删除/改 layout 时都会变化；
2. IC 里缓存的是上一次的 `shape_offset`（和 setivar 的 source/dest offset）；
3. 下一条同指令遇到新对象，shape offset 不匹配就 miss，原地重写缓存。**shape id 本身就是布局版本号，缓存一致性由每次访问的比较保证，而不是由 invalidation 广播保证**。

这也回答了“为什么要用 Shape 而不是按类缓存”：

- 同一个类可以有多条 shape（不同初始化顺序、不同 `object_id`/frozen 状态等），按类缓存要存储/比较更多状态；
- 不同类的对象只要字段顺序和容量相同，可以共享同一个 shape 树节点，因此同一个 IC 可以同时服务不同类；
- 对读路径来说，`SHAPE_ID_READ_ONLY_MASK` 把 frozen、capacity、object_id、layout 位剥掉，只留会影响下标查找的 offset/complex，缓存命中率更高；
- 对写路径来说，要保留 frozen 位并额外检查容量，所以用了 `SHAPE_ID_WRITE_MASK` + `cache.index >= RSHAPE_CAPACITY(...)` 两道检查；
- 对 JIT 来说，shape id 也是对象布局的稳定键；解释器先把 IVC 走通，YJIT 再在这个基础上做自己的优化。本文只停在解释器这一层，不展开 YJIT 生成代码的细节。

## 八、把实验跑起来：shape 树、删除重接与共享 shape

下面这段只用默认的 `objspace` 扩展；`ObjectSpace.dump` 返回一个 JSON 字符串，`ObjectSpace.dump_shapes(output: :string)` 返回每一行一个 shape 节点的 JSON。注意 `dump` 里的 `shape_id` 只打印低 19 位节点下标（`ext/objspace/objspace_dump.c:414-417`），看不到完整的 32 位；要看完整编码可参考 [shape 系统边界篇](/posts/cruby-shape-system/) 的 C 扩展探针。`RubyVM::Shape` 是 `SHAPE_DEBUG` 构建才注册的调试接口，默认构建里 `defined?(RubyVM::Shape)` 是 `nil`（`shape.c:19-21`、`shape.c:1673-1716`）。

```ruby
require "objspace"
require "json"

class User
  def initialize
    @name = "Sky"
    @age = 32
  end
end

def snap(label, obj)
  d = JSON.parse(ObjectSpace.dump(obj))
  embedded = d["embedded"] == true
  puts format("%-18s shape_id=%-3d embedded=%-5s ivars=%d vars=%s",
              label, d["shape_id"], embedded, d["ivars"], obj.instance_variables.inspect)
end

u = User.new
snap("after new", u)
u.instance_variable_set(:@age, 33)
snap("overwrite @age", u)
u.instance_variable_set(:@email, "sky@example.com")
snap("add @email", u)
u.remove_instance_variable(:@name)
snap("remove @name", u)
u.remove_instance_variable(:@email)
snap("remove @email", u)
u.remove_instance_variable(:@age)
snap("remove @age", u)

puts "next_shape_id=#{RubyVM.stat(:next_shape_id)}"
puts "--- shapes (only @name/@age/@email + root) ---"
ObjectSpace.dump_shapes(output: :string).each_line do |line|
  s = JSON.parse(line)
  edge = s["edge_name"]
  next unless s["shape_type"] == "ROOT" || [:@name, :@age, :@email].include?(edge && edge.to_sym)
  puts format("id=%-2d parent=%-2s %-4s edge=%-7s depth=%d edges=%d",
              s["id"], s["parent_id"] || "-", s["shape_type"], edge || "-", s["depth"], s["edges"])
end
```

本机 `ruby 4.1.0dev (2026-11-02 e83592ba14)` 的输出（同一进程内；绝对 id 每次启动可能不同）：

```text
after new          shape_id=13  embedded=true  ivars=2 vars=[:@name, :@age]
overwrite @age     shape_id=13  embedded=true  ivars=2 vars=[:@name, :@age]
add @email         shape_id=14  embedded=false ivars=3 vars=[:@name, :@age, :@email]
remove @name       shape_id=16  embedded=true  ivars=2 vars=[:@age, :@email]
remove @email      shape_id=15  embedded=true  ivars=1 vars=[:@age]
remove @age        shape_id=0   embedded=true  ivars=0 vars=[]
next_shape_id=17
--- shapes (only @name/@age/@email + root) ---
id=0  parent=-  ROOT edge=-       depth=1 edges=8
id=2  parent=0  IVAR edge=@name   depth=2 edges=1
id=13 parent=2  IVAR edge=@age    depth=3 edges=1
id=14 parent=13 IVAR edge=@email  depth=4 edges=0
id=15 parent=0  IVAR edge=@age    depth=2 edges=1
id=16 parent=15 IVAR edge=@email  depth=3 edges=0
```

逐行读输出：

1. `User.new` 后 shape_id 是节点 13：路径 `root(0) → @name(2) → @age(13)`，两个字段内嵌（`embedded=true`，`slot_size` 仍是 32）。
2. `instance_variable_set(:@age, 33)` 覆盖已有字段，shape_id 不变，也不重新分配字段存储——对应 `obj_field_set` 的 `index < RSHAPE_LEN` 分支。
3. 新增 `@email` 超过两个内嵌容量：shape 变成节点 14（`13 → @email`），`embedded=false`，多了一个 `imemo_fields`。
4. 删除 `@name`：`remove_shape_recursive` 从 `@name(2) → @age(13) → @email(14)` 里删掉中间节点，重建出 `root → @age(15) → @email(16)`；字段数组左移，字段数回到 2，正好等于对象槽容量，于是重新内嵌（`embedded=true`）。注意节点 13/14 还在树里，别的对象仍可能使用它们。
5. 删除 `@email` 回到节点 15（`root → @age`），删除 `@age` 回到 root 0。`next_shape_id=17` 说明过程中新增了两个节点（15、16），而删除本身没有释放任何旧节点。

再跑一个更小的实验，验证“shape 不认类，只认布局”：

```ruby
require "objspace"
require "json"

class A
  def initialize = @x = 1
end

class B
  def initialize = @x = 1
end

class C
  def initialize
    @y = 1
    @x = 2
  end
end

[a = A.new, b = B.new, c = C.new].each do |o|
  d = JSON.parse(ObjectSpace.dump(o))
  puts format("%s: shape_id=%d slot_size=%d embedded=%s ivars=%d",
              o.class, d["shape_id"], d["slot_size"], d["embedded"] == true, d["ivars"])
end
```

```text
A: shape_id=13 slot_size=32 embedded=true ivars=1
B: shape_id=13 slot_size=32 embedded=true ivars=1
C: shape_id=15 slot_size=32 embedded=true ivars=2
```

`A` 和 `B` 是两个不同的类，但它们的实例都只有 `@x`，拿到同一个 shape_id（这是另一个进程，里面是 13）；`C` 的插入顺序是 `@y` 再 `@x`，走的是另一条分支（shape_id 15）。再次提醒：这些绝对数字是进程启动时 shape 分配顺序的副产品，没有跨进程意义；有意义的是“同一节点/不同分支”以及对象的 `embedded`、`ivars`、字段下标。

## 九、七天阅读计划：每次只追踪一个问题

把前面的调用链摊进七天，不要求一次读完 `shape.c`：

| 天 | 读什么 | 读完后应该能回答 | 对应源码入口 |
| --- | --- | --- | --- |
| Day 1 | `RBasic`、`RObject` | 值在哪、`shape_id` 藏在哪、为什么 `Object.new` 只有两个内嵌槽 | `include/ruby/internal/core/rbasic.h:67-96`、`include/ruby/internal/core/robject.h:51-75`、`shape.h:356-364`、`shape.h:711-716` |
| Day 2 | `variable.c` 的读写函数 | 动态 API 与 C API 分别怎么找到/写入字段；`obj_field_set` 的四种分支 | `variable.c:1600-1650`、`variable.c:1974-2057`、`variable.c:2127-2161` |
| Day 3 | `shape.h` | 32 位 `shape_id` 每一位是什么；`rb_shape` 有哪些字段；get/set IC 各打包了什么 | `shape.h:23-38`、`shape.h:115-123`、`shape.h:595-693` |
| Day 4 | `shape.c` 创建与转移 | root shape 怎么初始化；`get_next_shape_internal` 如何复用/创建边；单孩子 tag 与 id_table | `shape.c:1603-1670`、`shape.c:438-477`、`shape.c:526-624`、`shape.c:627-690` |
| Day 5 | shape 查询与删除 | 读为什么走父链；ancestor cache 何时启用；删除为什么重接 shape、何时重新内嵌 | `shape.c:729-752`、`shape.c:828-907`、`shape.c:926-1048`、`variable.c:1718-1825` |
| Day 6 | `vm_insnhelper.c` | `vm_getivar` / `vm_setivar` 的快慢路径边界；T_OBJECT / T_CLASS / 其他类型怎么分派 | `vm_insnhelper.c:1242-1384`、`vm_insnhelper.c:1391-1522`、`vm_insnhelper.c:1614-1645` |
| Day 7 | inline cache | IVC 何时初始化、何时写回；为什么 shape id 变化就能代替失效通知；`attr_reader` 的缓存为什么在 `cc` 上 | `insns.def:207-230`、`compile.c:2914-2928`、`vm_core.h:292-295`、`vm_callinfo.h:489-568`、`vm_insnhelper.c:4100-4143` |

读每个函数时，建议固定问五个问题（这也是这篇的写法）：

| 问题 | 以 `get_next_shape_internal` 为例 |
| --- | --- |
| Why | 为什么需要它？对象新增 ivar 时，需要从当前 shape 找到一个确定的下一个布局；节点全局复用，不能每个对象复制一份 shape。 |
| Input | 它依赖什么？`shape`（父节点）、`id`（ivar 名）、`shape_type`（IVAR / OBJ_ID）、`new_variations_allowed`，以及全局 `shape_list` / `shape_next_id`。 |
| Output | 它改变了什么？返回已有或新建的 `rb_shape_t *`；可能修改 `shape->edges`；设置 `*variation_created`；上游更新类的 `variation_count` / `max_iv_count`。 |
| Invariant | 它必须保证什么？同一个 `(shape, id)` 最多一个子节点；已发布节点不可变；`next_field_index == 父 + 1`；多 Ractor 下 CAS 只能有一个赢家；预算用完返回 NULL 表示退到 complex。 |
| Cost | 它付出了什么？每个新转移一个 `rb_shape` 节点；第二个孩子起一个 `id_table`；字段 > 10 后维护 ancestor 红黑树；多 Ractor 失败重试可能留下孤立候选节点；每类最多 8 个 variation，再往后是 `st_table`。 |

最后，三个容易白费时间的做法，可以避开：

- **不要从 `shape.c` 第一行开始读**：开头一大段是 ancestor 红黑树缓存的实现（`shape.c:23-310`），它是 field 数 > 10 后的优化，不是第一次创建 ivar 的主线。先读 `Init_default_shapes`（1603 起）和 `get_next_shape_internal`（627 起），再回头看红黑树。
- **不要把 shape 当成值存储**：shape 里只有布局和指针；写值发生在 `obj_field_set` / `vm_setivar` 的 `RB_OBJ_WRITE`。如果先盯着 `shape.c` 找“值在哪”，会找不到。
- **不要先跳到 YJIT**：先把解释器的 `vm_getivar` / `vm_setivar` + IVC 走一遍；这样后面看 YJIT 如何消费 `shape_id`、为什么 assumptions 依赖相同 shape 的 embeddedness（`variable.c:1776-1780` 的注释），才有参照系。

## 十、结论速记

- **两条入口**：`instance_variable_set` → `rb_obj_ivar_set_m` → `rb_ivar_set` → `ivar_set`；`@x =` → `setinstancevariable` → `vm_setinstancevariable` → IC / `vm_setivar_slowpath` → `ivar_set`。读侧同理，动态 API 走 `rb_ivar_lookup`，指令走 `vm_getivar` + IVC。
- **写路径**：IC 命中只需校验 source shape offset、index、容量，然后写值、改 shape id；miss 才查 shape 树、必要时转移，成功后把 `source offset + dest offset + index` 写回 IVC。
- **读路径**：IC 命中只需比较 normalized shape offset + 取 `ivar_list[index]`；miss 查父链/ancestor cache，找不到缓存负结果。
- **shape 树**：节点存布局（`edge_name`/`parent_offset`/`next_field_index`/`capacity`/`edges`），值存在对象的字段数组或 `imemo_fields`；加字段走 `edges`，查字段走 `parent_offset`，删除时重接父链而不是删节点。
- **并发**：单 Ractor 普通读写；多 Ractor 新建边走 `get_next_shape_internal_atomic`，`shape_alloc` 原子领 ID，`edges` 用 CAS 发布并重试；对象/类字段另有 frozen、owner、shareability 检查。
- **IC 的本质**：用 shape id 当布局版本号，缓存“上次的布局偏移 + 下标”，靠每次访问的比较自然失效；不同类可以共享节点，插入顺序决定分支，分叉过多（8 个 variation）退化为 `st_table`。
- **读法**：沿着 `@name = 'Sky'` 这一条生命周期读，遇到细节再横向查 `shape.h` 的位定义、`variable.c` 的字段存储、`gc.c` 的标记；一次只回答一个问题，不要一口气读完整个 `shape.c`。

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@e83592ba14`](https://github.com/ruby/ruby/tree/e83592ba14)（ruby 4.1.0dev）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `object.c` | L2435-L2452、L2440-L2452、L3090-L3098、L3124-L3129、L4609 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/object.c#L2435-L2452) |
| `variable.c` | L1273-L1285、L1403-L1444、L1600-L1627、L1600-L1642、L1600-L1650、L1629-L1639、L1645-L1650、L1718-L1825、L1748-L1755、L1765-L1774、L1776-L1780、L1776-L1787、L1788-L1792、L1894-L1912、L1974-L1989、L1974-L2057、L2000-L2057、L2060-L2065、L2068-L2084、L2127-L2147、L2127-L2161、L2134-L2136、L2134-L2146、L2150-L2155、L2152、L2591-L2608、L4551-L4623、L4626-L4644 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/variable.c#L1273-L1285) |
| `insns.def` | L207-L230、L222-L230 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/insns.def#L207-L230) |
| `compile.c` | L2474-L2477、L2914-L2928、L2920-L2923、L2924-L2927、L11299-L11308、L11420-L11428 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/compile.c#L2474-L2477) |
| `vm_insnhelper.c` | L1242-L1384、L1254-L1274、L1284-L1296、L1331-L1340、L1341-L1365、L1391-L1412、L1391-L1522、L1396、L1398-L1405、L1485-L1522、L1493-L1506、L1500-L1506、L1614-L1617、L1614-L1645、L1627-L1644、L4100-L4143、L4109-L4143 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_insnhelper.c#L1242-L1384) |
| `shape.c` | L19-L21、L23-L310、L25-L31、L32、L325-L335、L358-L367、L438-L451、L438-L477、L515-L523、L526-L553、L526-L624、L556-L624、L627-L631、L627-L690、L668-L683、L729-L752、L755-L803、L772-L799、L786-L800、L828-L891、L828-L907、L837-L853、L883-L889、L894-L907、L926-L977、L926-L1048、L980-L1048、L1603-L1670、L1673-L1716 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/shape.c#L19-L21) |
| `shape.h` | L23-L38、L67-L76、L86-L90、L86-L92、L91-L92、L99、L115-L123、L154-L164、L166-L172、L240-L258、L356-L364、L422-L431、L525-L531、L595-L665、L595-L693、L637-L665、L669-L693、L686、L711-L716 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/shape.h#L23-L38) |
| `vm_sync.h` | L40-L54、L42-L54 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_sync.h#L40-L54) |
| `symbol.c` | L1306-L1313 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/symbol.c#L1306-L1313) |
| `vm_core.h` | L292-L295、L1462-L1468 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L292-L295) |
| `iseq.c` | L3174-L3202 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/iseq.c#L3174-L3202) |
| `include/ruby/internal/core/rbasic.h` | L58-L62、L67-L96、L94-L96 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/core/rbasic.h#L58-L62) |
| `include/ruby/internal/core/robject.h` | L51-L75 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/core/robject.h#L51-L75) |
| `ext/objspace/objspace_dump.c` | L414-L417 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/ext/objspace/objspace_dump.c#L414-L417) |
| `vm_callinfo.h` | L489-L568 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_callinfo.h#L489-L568) |

<!-- source-index:end -->

## 参考

- CRuby `e83592ba14` 源码：`object.c`、`variable.c`、`shape.c`、`shape.h`、`insns.def`、`compile.c`、`vm_insnhelper.c`、`vm_core.h`、`vm_callinfo.h`、`vm_sync.h`、`iseq.c`、`include/ruby/internal/core/rbasic.h`、`include/ruby/internal/core/robject.h`、`ext/objspace/objspace_dump.c`
- Object Shapes 设计讨论：[Feature #18776: Object Shapes](https://bugs.ruby-lang.org/issues/18776)
- Ruby 4.0 `Object` API 文档：[docs.ruby-lang.org/en/4.0/Object.html](https://docs.ruby-lang.org/en/4.0/Object.html)
- Peter Zhu，CRuby C 扩展变量入门：[A Rubyist's Walk Along the C-side: Variables](https://blog.peterzhu.ca/ruby-c-ext-part-5/)
- 站内系列：[对象结构](/posts/cruby-object-rbasic-robject/) · [实例变量存在哪](/posts/cruby-ivar-shape-fields/) · [shape 系统的边界](/posts/cruby-shape-system/) · [Object Shapes 提案](/posts/cruby-object-shapes-proposal/) · [CRuby 内部术语地图](/posts/cruby-internals-glossary/)
