---
title: "CRuby shape 系统的边界：freeze 是一位、object_id 是一次转移、第 127 个 ivar 是分水岭，类的 shape 是拼出来的"
date: 2026-12-19 23:30:00 -0600
categories: [ruby, internals]
tags: [ruby, cruby, shape, object-model, ivar, t-class, memory-model, source-code, yjit]
description: >-
  这是 shape 系列的第二篇：第一篇讲"ivar 怎么存"，这篇只讲边界与特例。
  实测 3.3.8 / 3.4.11 / 4.1.0dev 的差异（freeze 从"建新节点"变成"翻一位"，
  object_id 从"不改 shape"变成"一次树转移并占掉字段 0"）、126 与 127 个 ivar 之间的分水岭、
  一个类第 9 次 shape 分叉就退化成 st_table，以及 T_CLASS 的 shape 为什么是
  "类自己的布局+容量"与"fields_obj 的树节点"拼出来的——源码里那句
  `RBASIC_SET_SHAPE_ID(obj, RBASIC_SHAPE_ID(new_fields_obj))` 和它上面的 TODO。
---

> 源码：[ruby/ruby](https://github.com/ruby/ruby)，commit `e51fcfbc30`（`ruby 4.1.0dev`，2026-12-19），行号以该版本为准，文末有 permalink 索引。
> 术语地图：[CRuby 内部术语地图](/posts/cruby-internals-glossary/)。
> 实验：本机用该 commit 自编的 `ruby 4.1.0dev`，配一个 20 行的 C 扩展读 `flags >> 32`；对照 `3.3.8`、`3.4.11`。
>
> 设计前传：[Object Shapes 提案（Feature #18776）](/posts/cruby-object-shapes-proposal/)——2022 原始 issue 里的形状树、IC 与 16→32 位取舍；官方 PR、RubyKaigi 2022 演讲与 Rails at Scale 实测清单见 [提案篇 §八](/posts/cruby-object-shapes-proposal/)。
>
> 分工（避免和已有几篇重复）：
> 位布局与读写路径的逐行拆解在 [实例变量存在哪](/posts/cruby-ivar-shape-fields/)；
> 类对象的整体结构（`rb_classext_t` 的字段表、单例类层次）在 [CRuby 的类对象结构](/posts/cruby-rclass-classext-singleton/)；
> 方法表与 `super` 在 [方法存在哪、怎么找](/posts/cruby-methods-memory-model/)。
> **这篇只讲前面几篇没覆盖的部分**：跨版本的实际差异、容量与 127 的分水岭、8 次分叉后的退化，
> 以及 T_CLASS 那次"把 `fields_obj` 的 shape 抄到自己头上"的镜像——它是类 ivar 读取能走一次下标寻址的原因。

## TL;DR

- **`shape_id` 不是"对象 id"，是"对象布局+容量+三个标志位"的压缩编码。** 宽度一直是 32 位（64 位平台），但 **4.1 起这 32 位才拆成字段**——3.4 及以前它只是个 shape 树下标：`0-18` shape 树节点下标、`19-25` 内嵌字段容量、`26` complex（退化成 `st_table`）、`27` frozen、`28` 有过 `object_id`、`29-30` 物理布局（`robject`/`rclass`/`extended`）（`shape.h:24-37`）。
- **64 位平台上它塞在 `RBasic.flags` 的高 32 位**（`shape.h:156-168`、`shape.h:97-98`）；只有 32 位平台才多一个独立字段（`RBASIC_SHAPE_ID_FIELD`，`include/ruby/internal/core/rbasic.h:58-62`、`:94-96`）。
- **shape 树只描述"字段顺序"**：每个节点是"从父节点再插一个 ivar"的转移，节点里存 `next_field_index`、`parent_offset`、`edges`（单孩子时直接打标记，多于一个才建 `id_table`）（`shape.c:528-560`）。
- **插入顺序决定字段下标**：`@a,@b` 与 `@b,@a` 是树上两个分支，`RSHAPE_INDEX = next_field_index - 1`，所以内存布局不同（实测 `0x…75` vs `0x…77`）。
- **`freeze` 在 4.1 里只是翻一位**（`0x0010007a` → `0x0810007a`，节点不变）；3.3/3.4 里会**建一个新节点**（实测 `0xe9` → `0xea`）。
- **`object_id` 是一次树转移**：走到 `SHAPE_OBJ_ID` 节点并占掉字段 0，此后的 ivar 下标整体 +1（实测 `0x0010007a` → `0x1010007b`，`ivars` 从 1 变 2）。
- **一个类最多 8 个 shape 变化**（`SHAPE_MAX_VARIATIONS`），第 9 个直接退化成 `st_table`，并打一条 `-W:performance` 警告（实测 `0x44100000`，complex 位 + extended 布局）。
- **T_CLASS 的 shape 是"拼"出来的**：布局和容量取类对象自己的，节点下标取 `fields_obj` 的——`rb_obj_shape_id` 把 `fields_obj` 的 shape 剥掉 `LAYOUT|CAPACITY` 再或上去（`shape.c:406-424`）；写入时 `class_ivar_set` 直接 `RBASIC_SET_SHAPE_ID(obj, RBASIC_SHAPE_ID(new_fields_obj))`（`variable.c:4711-4716`），上面还留着一句 TODO 承认"命名空间/多 shape 的情况没想清楚"。
- **类 ivar 和实例 ivar 共享 shape 树节点，但不共享 shape id**：实测类与实例的 `@x` 都是节点 `0x94`，类的是 `0x20900094`（rclass + 18 槽容量），实例是 `0x00100094`（robject + 2 槽）。"同一个布局"和"同一个 id"是两件事。

<details markdown="1">
<summary>English · TL;DR</summary>

A 32-bit `shape_id` is a packed record: bits 0-18 index the shape tree, 19-25 hold the object's embedded field capacity, bit 26 marks a `st_table` fallback, 27 frozen, 28 "has had an object_id", and 29-30 the physical layout (`robject`/`rclass`/`extended`). On 64-bit builds it lives in the high half of `RBasic.flags`; only 32-bit builds get a dedicated field.

The tree only encodes field order: each node is one ivar insertion, storing `next_field_index`, `parent_offset`, and `edges` (tagged single child, upgraded to an `id_table` on the second child). Insertion order therefore is the field index — `@a,@b` and `@b,@a` are different branches.

In 4.1, `freeze` just sets a bit on the same node, while 3.3/3.4 allocated a frozen shape node. `object_id` performs a tree transition that consumes field slot 0, shifting later ivars by one. Each class tolerates 8 shape variations before falling back to `st_table` with a performance warning.

T_CLASS is the interesting case: `rb_obj_shape_id` composes the class's layout+capacity with the shape node taken from its `fields_obj`, and `class_ivar_set` mirrors that id onto the class. Class and instance ivars share tree nodes but not shape ids.

</details>

## 零、怎么验证的

三个钩子，都是现成的：

| 钩子 | 给什么 | 备注 |
| --- | --- | --- |
| `ObjectSpace.dump(obj)` | `shape_id` | 只给 `& SHAPE_ID_OFFSET_MASK` 后的下标（`ext/objspace/objspace_dump.c:415`），看不到容量/标志位 |
| `ObjectSpace.dump_shapes(output: :string, since: n)` | 整棵（或 `since` 之后新创建的）shape 树，每行一个 JSON 节点（`id`/`parent_id`/`depth`/`shape_type`/`edge_name`/`edges`） | 实验方法，签名不保证兼容；也支持 `output: :stdout` |
| `RubyVM.stat(:next_shape_id)` | 已分配节点数 / 下一个可用 shape id | 等价于 `rb_shapes_count()`；进程级单调计数，跨进程不可比 |
| `RubyVM::Shape.of(obj)` | 对象当前 shape 的 Struct（`id`/`offset`/`parent_offset`/`edge_name`/`next_field_index`/`embedded_capacity`/`type`/`capacity`，另有 `parent`/`edges`/`depth`/`complex?`/`layout`） | **只在 `SHAPE_DEBUG`（`VM_CHECK_MODE > 0`）构建存在**；默认构建里是 `NameError`，本文主线不依赖它 |

要看**完整的 32 位**，写个小 C 扩展就行——`RBasic.flags` 是公开的，高 32 位就是 shape：

```c
// 64 位平台：shape_id 在 flags 的高 32 位（shape.h:156-168）
static VALUE sid_shape_id(VALUE self, VALUE obj) {
    if (RB_SPECIAL_CONST_P(obj)) rb_raise(rb_eArgError, "special const");
    unsigned long long flags = (unsigned long long)RBASIC(obj)->flags;
    return ULL2NUM(flags >> 32);
}
```

后文所有 `0x...` 都是这个扩展在这台机器（arm64 macOS）上打出来的，`3.3.8` / `3.4.11` 用同一份 `sid.c` 各编译一次做对照。

### 0.1 本地实验设计：一个可复现的 `shape_demo.rb`

先澄清一个版本细节：`RubyVM::Shape.of(object)` 并不是默认 CRuby 里随手可用的稳定接口，而是 `SHAPE_DEBUG` 构建才注册的调试接口（本机默认 4.1.0dev 里 `defined?(RubyVM::Shape)` 返回 `nil`，见 §十三局限第 2 条）。所以下面这套本地实验只依赖三个默认可用的钩子：

- `RubyVM.stat(:next_shape_id)`：记录当前节点计数，作为 `since` 游标；
- `ObjectSpace.dump(obj)`：看某个对象的 `shape_id` 下标、`slot_size`、`ivars`；
- `ObjectSpace.dump_shapes(output: :string, since: cursor)`：只看游标之后新建的节点，避免每次打印整棵树。

如果你有 `SHAPE_DEBUG` 构建，可以额外在脚本里加一段：

```ruby
if defined?(RubyVM::Shape)
  s = RubyVM::Shape.of(u1)
  p [s.id, s.offset, s.edge_name, s.depth, s.layout]
  p s.parent
  p s.edges
end
```

主脚本如下（保存为 `shape_demo.rb`；故意用 `@demo_*` 这种不常见的 ivar 名）：

```ruby
require 'objspace'
require 'json'

class User; end
class Product; end

def brief(obj)
  d = JSON.parse(ObjectSpace.dump(obj))
  [d["shape_id"], d["slot_size"], d["ivars"], d["embedded"]]
end

def new_nodes(since)
  ObjectSpace.dump_shapes(output: :string, since: since).lines.map do |line|
    s = JSON.parse(line)
    [s["id"], s["shape_type"], s["edge_name"], s["parent_id"]]
  end
end

start = RubyVM.stat(:next_shape_id)
puts "start next_shape_id=#{start}"

u0 = User.new
puts "User.new brief=#{brief(u0).inspect} new=#{new_nodes(start).inspect}"

n = RubyVM.stat(:next_shape_id)
u1 = User.new
u1.instance_variable_set(:@demo_name, "Alice")
puts "u1 @demo_name brief=#{brief(u1).inspect} new=#{new_nodes(n).inspect}"

n = RubyVM.stat(:next_shape_id)
u1.instance_variable_set(:@demo_age, 32)
puts "u1 @demo_age brief=#{brief(u1).inspect} new=#{new_nodes(n).inspect}"

n = RubyVM.stat(:next_shape_id)
u2 = User.new
u2.instance_variable_set(:@demo_name, "Bob")
u2.instance_variable_set(:@demo_age, 25)
puts "u2 same layout brief=#{brief(u2).inspect} new=#{new_nodes(n).inspect}"

n = RubyVM.stat(:next_shape_id)
p1 = Product.new
p1.instance_variable_set(:@demo_price, 100)
puts "Product @demo_price brief=#{brief(p1).inspect} new=#{new_nodes(n).inspect}"
```

本机用同一 commit 的 `./ruby -robjspace` 跑出来（默认构建）：

```text
start next_shape_id=13
User.new brief=[0, 32, 0, true] new=[]
u1 @demo_name brief=[13, 32, 1, true] new=[[13, "IVAR", "@demo_name", 0]]
u1 @demo_age brief=[14, 32, 2, true] new=[[14, "IVAR", "@demo_age", 13]]
u2 same layout brief=[14, 32, 2, true] new=[]
Product @demo_price brief=[15, 32, 1, true] new=[[15, "IVAR", "@demo_price", 0]]
```

怎么读这五步：

1. **`User.new` 不产生 shape**：`brief` 的 `shape_id` 还是根 shape 0，`new=[]`。`User` 这个类本身不会创建 ivar shape 节点，节点是对象第一次写 ivar 时才长出来的。
2. **`@demo_name` 从根节点长出一个新分支**：节点 13 的 `shape_type` 是 `IVAR`、`edge_name` 是 `@demo_name`、`parent_id = 0`。
3. **`@demo_age` 在 13 下面继续挂**：节点 14 的 `parent_id = 13`，这就是「插入顺序就是下标顺序」的树形证据。
4. **第二个 `User` 按相同顺序写 ivar 复用节点 14**：`u2` 的 `shape_id` 仍是 14，`new=[]`。shape 树是**全局共享**的，不是每个类一棵；所以同类同顺序的对象会命中同一个节点。
5. **`Product` 的 `@demo_price` 从根节点另开分支**：节点 15 的 `parent_id = 0`，和 13 是兄弟节点。

两个容易踩的坑：

- **`@name` 这种常见 ivar 名可能已经有节点**。本机进程里 `require 'objspace'` / `require 'json'` 之后，全局树里已经有 `@name` 节点（id 2），所以直接写 `@name` 可能看到 `new=[]`，不是因为 shape 没生效，而是命中了既有边。实验要用不常见的名字，或每次看 `new_nodes` 的 `parent_id` / `edge_name` 而不是只看绝对 `next_shape_id`。
- **`next_shape_id` 是进程级的**。启动时的库、`require` 顺序、Ruby 版本都会改变起点（本例起点是 13）；它也不是某个对象的当前 shape_id。记录差值或 `since:` 结果，不要跨进程比较绝对数字。

---

## 一、shape 要解决的是什么问题

（这一节是给没读过 [实例变量存在哪](/posts/cruby-ivar-shape-fields/) 的人的准备；读过可跳到 §四。）

Ruby 的实例变量在 3.1 及之前是**每个对象一个 `st_table`**（或内嵌的小表）：`@a` 的存取 = 哈希查找。开销是"指针追逐 + 每个对象一份表头"。

shape 换了个思路：**把"这个对象有哪些 ivar、按什么顺序"从对象里拿出来，变成一棵全局共享的树**。对象只留一个整数（shape_id）；树节点上记录每个 ivar 的**下标**。

于是：

- 同一段代码创建出来的对象，因为 ivar 插入顺序一样，会**命中同一个节点**，字段下标一次算好；
- 读 ivar 变成"shape 里有 `@x` 吗 → 下标 i → 读第 i 个槽"；
- 不同顺序、不同数量的 ivar 就是树上的不同分支，天然区分。

一句话：**shape 是"字段布局"的哈希值**，而且是可结构共享的（相同前缀共享父节点）。

## 二、一个 shape_id 的 32 个比特

`shape.h:24-37` 的注释就是权威定义（逐位与读写的对应关系见 [实例变量存在哪 §一](/posts/cruby-ivar-shape-fields/)）。这里补的是**实测解码**，因为纸面规则和真实对象的差距常在这：

```text
 bit  0-18  SHAPE_ID_OFFSET_MASK       shape 树节点下标（SHAPE_BUFFER_SIZE = 1<<19）
 bit 19-25  SHAPE_ID_CAPACITY_MASK     内嵌字段容量（7 位，最大 127）
 bit    26  SHAPE_ID_FL_COMPLEX        对象已退化成 st_table
 bit    27  SHAPE_ID_FL_FROZEN         冻结（或已 shareable）
 bit    28  SHAPE_ID_FL_HAS_OBJECT_ID  有过 SHAPE_OBJ_ID 转移
 bit 29-30  SHAPE_ID_LAYOUT_MASK       物理布局：robot/ rclass / extended / other
```

实测解码（同一个脚本，4.1.0dev）：

```text
对象空                 0x00100000   offset=0   capacity=2   layout=robject
对象 1 个 ivar         0x00100074   offset=116 capacity=2   layout=robject
对象 2 个 ivar         0x00100075   offset=117 capacity=2   layout=robject
另一个顺序 @b,@a        0x00100077   offset=119 capacity=2   layout=robject
3 个 ivar（溢出内嵌）   0x40100079   offset=121 capacity=2   layout=extended
冻结后                 0x0810007a   offset=122 capacity=2   frozen=true
调过 object_id 后      0x1010007b   offset=123 capacity=2   object_id=true
类（无 ivar）          0x20900000   offset=0   capacity=18  layout=rclass
类 + @x                0x2090007a   offset=122 capacity=18  layout=rclass
类第 9 个 shape 变化   0x44100000   offset=0   capacity=2   complex=true, layout=extended
```

要点：

- **`capacity` 属于"这个对象"，不属于"这个节点"**。所以同一个节点下标可以配不同的容量（类 18 槽、实例 2 槽）——这就是为什么 `shape_id` 不能只存下标。
- **`layout` 决定 ivar 指针从哪来**：`robject` 直接从对象体内存；`extended` 从 `RObject::as.extended` 指向的 `fields_obj`；`rclass` 从 `RClass` 的 classext 里的 `fields_obj`（`shape.h:56-66`）。
- **`frozen`/`object_id`/`complex` 是"非规范"位**：读写路径会把它们清掉再比较，以提高 inline cache 命中——`SHAPE_ID_READ_ONLY_MASK` 清掉 `FROZEN|CAPACITY|OBJECT_ID|LAYOUT`，`SHAPE_ID_WRITE_MASK` 只保留 `FROZEN`（`shape.h:87-93`）。

### 2.1 为什么 32 位是"够用"的

`SHAPE_BUFFER_SIZE = 1 << 19 = 524288`。这是**全局**的 shape 节点上限（`shape.c:440-455` 分配失败后返回 NULL，调用方退化成 complex）。容量 7 位 = 127 个内嵌字段，超过就转 `extended`。布局 2 位正好四种。

代价是：`attr_index_t` 只有 8 位（`typedef uint8_t attr_index_t`，`shape.h:8`），**下标能表示到 255**；但真正的上限是容量那 7 位——`rb_shape_max_capacity()` 在初始化时就被截到 `SHAPE_ID_CAPACITY_MAX = 127`（`shape.c` 的 `Init_default_shapes`）。实测：

```text
126 个 ivar: shape=0x40100111  complex=false  slot=32  memsize=32
127 个 ivar: shape=0x44100000  complex=true   slot=32  memsize=32
200 个 ivar: shape=0x44100000  complex=true   slot=32  memsize=32
```

第 127 个字段不会抛异常，而是**静默退化成 `st_table`**（`shape.c:768-783`：`next_field_index >= rb_shape_max_capacity()` 时 `shape_get_next` 直接返回 NULL）。注意 `slot=32` 一直没变——超过内嵌容量后，字段在一个独立的 `imemo_fields` 里，对象本体还是 32 字节。

## 三、shape 树怎么长

### 3.0 `struct rb_shape` 逐字段详解

树节点只有 7 个字段（`shape.h:116-124`），一字不改抄下来：

```c
struct rb_shape {
    VALUE edges; // id_table from ID (ivar) to next shape
    rb_id_serial_t edge_serial; // rb_id_serial_t (ivar) for transition from parent to rb_shape
    redblack_id_t ancestor_index;
    shape_id_t parent_offset;
    attr_index_t next_field_index; // Fields are either ivars or internal properties like `object_id`
    attr_index_t capacity; // Total capacity of the object with this shape
    enum shape_type type : 8;
};

typedef struct rb_shape rb_shape_t;
```

64 位平台上这 7 个字段自然对齐后排进 **24 字节**：

| 偏移 | 大小 | 字段 | 存的是什么 |
| --- | --- | --- | --- |
| 0 | 8 | `edges` | 子节点：`0` / 打标记的单孩子指针 / `id_table` |
| 8 | 4 | `edge_serial` | 从父节点到这里的边名（ivar 的 serial，不是 `ID`） |
| 12 | 4 | `ancestor_index` | 全局红黑祖先缓存的节点号，`0` = 没有 |
| 16 | 4 | `parent_offset` | 父节点在 `shape_list` 里的下标；根节点是 `INVALID_SHAPE_ID` |
| 20 | 1 | `next_field_index` | 从根走到这里的字段数（= 自己那条边的下标 + 1） |
| 21 | 1 | `capacity` | 走这条路至少需要的内嵌槽容量 |
| 22 | 1 | `type : 8` | `SHAPE_ROOT` / `SHAPE_IVAR` / `SHAPE_OBJ_ID` |
| 23 | 1 | — | 尾部填充 |

自己量一遍最快——把几个 typedef 照抄进一个 `.c`，`offsetof` 一打就出来了：

把 `shape.h:8-9` 的 typedef 照抄（`attr_index_t = uint8_t`、`shape_id_t = uint32_t`）编译 `offsetof`，输出是：

```text
sizeof(struct rb_shape) = 24
edges=0  edge_serial=8  ancestor_index=12  parent_offset=16
next_field_index=20  capacity=21  type=22
```

**`edges`：三态值，不是普通指针。** 它有三种状态：`0`（还没有孩子，叶子）、`TAG_SINGLE_CHILD(child)`（恰好一个孩子，把节点指针的最低位或上 `0x1` 当标记）、以及一个受 GC 管理的 `id_table` 的 `VALUE`（两个孩子及以上，键是 `ID`，值是 `rb_shape_t *`）（`shape.c:25-31`）。之所以敢往指针上打标记，是因为节点住在 mmap 出来的 `shape_list` 里、从 GC 堆外分配，既不会搬移也保证偶数地址。这也决定了 GC 的标记方式：`shape_tree_mark_and_move` 只对**不是**单孩子标记的 `edges` 调 `rb_gc_mark_and_move(&cursor->edges)`，单孩子那条裸指针不碰（`shape.c:327-340`）。`rb_shape_memsize` 算的也正是「24 字节本体 + 多孩子时那张表的字节数」（`shape.c:1186-1195`）——这就是 §3.3 里 `memsize` 看到 24-44 的来源。

**`edge_serial`：边的名字，而且存的是 serial 不是 ID。** `rb_id_serial_t` 是 `uint32_t`，`rb_id_to_serial(id)` 把 `ID` 压成 serial（`ID` 的低位是 tag，去掉后剩下的序列号在同一次运行里与 `ID` 一一对应），树的查找全程只拿 serial 比，省掉每次移位还原。它有两条用途：向下找孩子时比 `child->edge_serial == serial`，向上找 ivar 定义时比 `shape->edge_serial == serial`。`SHAPE_ROOT` 的 `edge_serial` 是 0；`SHAPE_OBJ_ID` 那条边的 serial 来自内部 ID `rb_shape_tree.serial_object_id`（`shape.c:1643-1644`）。值得记一笔版本差：本系列[实例变量篇](/posts/cruby-ivar-shape-fields/) pin 的 `e83592ba14` 里这个字段还叫 `edge_name`、类型是完整的 `ID`（8 字节），后来才缩成 4 字节 serial，整节点相应从 **32 字节** 缩到 **24 字节**——在 524288 个节点的上限下，满树差了 4 MiB。

**`ancestor_index`：指向另一块 mmap 的整数句柄。** 它不是指针，而是全局红黑树缓存里的节点号（`id + 1`，`0` 表示 `LEAF`/没有），那张缓存是 `REDBLACK_CACHE_SIZE = SHAPE_BUFFER_SIZE * 32` 个节点的固定 mmap 区（`shape.c:23`、`shape.c:1647-1666`）。节点值里还塞了红黑着色位（`RED = 1 << 26`，正好落在 shape_id 的 complex 位位置上），所以取出来要先 `redblack_value()` 掩掉。写入时机在 `rb_shape_alloc_new_child`：`next_field_index > ANCESTOR_CACHE_THRESHOLD`（10）才调 `redblack_cache_ancestors`（`shape.c:543-547`）；后者递归继承父节点的树，只有 `SHAPE_IVAR` 才插入 `edge_serial → SHAPE_OFFSET(shape)`，非 `SHAPE_IVAR` 直接共用父节点的树号（`shape.c:483-506`）。查询侧是 `shape_cache_find_ivar`（`shape.c:994-1008`）。两个容易看漏的细节：(1) 建索引的条件是 `> 10`（第 11 个字段起），查询判断却是 `ancestor_index && next_field_index >= 10`，靠 `ancestor_index == 0` 兜住边界；(2) 一旦节点带了 `ancestor_index`，`rb_shape_find_ivar` 缓存未命中就直接返回 `false`，**不会**退回沿 `parent_offset` 的线性回溯（`shape.c:1025-1048`）——缓存的完整性是正确性前提。没有 mmap 的构建里 `redblack_cache_ancestors` 直接返回 `LEAF`，整个优化被编译掉；环境变量 `RUBY_SHAPE_REDBLACK_CACHE=disable` 也能关掉它。另外 `ANCESTOR_SEARCH_MAX_DEPTH = 2` 属于带 hint 的 `rb_shape_get_iv_index`（`shape.c:953-990`），和 `ancestor_index` 是两套机制，别混。

**`parent_offset`：数组下标，不是字节偏移。** `SHAPE_OFFSET(shape) = shape - rb_shape_tree.shape_list`（`shape.c:377-382`），建节点时写的是 `SHAPE_OFFSET(parent)`，flags 全被剥掉——节点的父指针不携带任何对象私有信息（容量、布局、frozen 都不该在这里）。名字里的 "offset" 指它在 `shape_list` 里的下标：整棵树的节点住在一块 `SHAPE_BUFFER_SIZE × sizeof(rb_shape_t)` 的连续 mmap 区（512Ki × 24B ≈ 12 MiB 虚拟地址，`shape.c:1626-1640`），节点地址 = 基址 + 下标 × 24，所以 32 位下标就够。根节点填 `INVALID_SHAPE_ID = SHAPE_BUFFER_SIZE - 1 = 0x7ffff`，于是所有向上回溯都能统一写成 `while (shape->parent_offset != INVALID_SHAPE_ID)`，不用单独判 root；也正因为 sentinel 是 `0x7ffff` 而不是 `0`，shape 0 只能属于 ROOT。节点从不释放、从不搬移，下标在 VM 生命周期内永远有效；代价是 `remove_instance_variable` 只能新建一条链（§四），旧节点留在数组里。

**`next_field_index`：既是「字段数」也是「下标 + 1」。** `SHAPE_ROOT` 是 0；每个 `SHAPE_IVAR` / `SHAPE_OBJ_ID` 孩子等于父节点 + 1（`shape.c:533-547`）。ivar 下标 = `RSHAPE_INDEX = next_field_index - 1`；`SHAPE_OBJ_ID` 走的是同一个自增分支，这就是「`object_id` 吃掉字段 0、后面 ivar 整体 +1」（§六）的代码依据。向上查找时它还用来剪枝：`while (depth > 0 && shape->next_field_index > index_hint)`（`shape.c:961`）。1 字节宽、理论到 255，但容量位先把它截在 127（§2.1）。

**`capacity`：这条路至少要多大的槽，不是某个对象的实际槽数。** 从父节点抄，只有当 `shape->next_field_index >= shape->capacity`（再加一个字段就装不下）时才调 `shape_grow_capa`，按 `rb_obj_embedded_size` 向上取到下一个 GC size class 能提供的容量（`shape.c:514-525`、`shape.c:536-539`）。对象的实际容量存在对象自己 `shape_id` 的 19-25 位（`SHAPE_ID_FL_PRIVATE_MASK`），可以比节点的大：空对象节点 capacity=0，而 32 字节槽的对象 capacity=2。源码注释写的是 "Total capacity of the object with this shape"，读的时候按「下界」理解才对。

**`type`：决定这条边消不消耗字段、进不进缓存。** `SHAPE_ROOT`(0) 只有节点 0，`parent_offset` 必须是 `INVALID_SHAPE_ID`，`rb_shape_alloc_new_child` 对它的分支是 `rb_bug("Unreachable")`；`SHAPE_IVAR`(1) 让 `next_field_index` 自增、可能扩 `capacity`，也是唯一被插进祖先缓存的类型；`SHAPE_OBJ_ID`(2) 与 `SHAPE_IVAR` 共享那段自增逻辑（所以它一样占槽），区别在于 `rb_shape_object_id` 会一路向上找 `type == SHAPE_OBJ_ID` 的节点，而 `shape_find_ivar` 命中时断言 `shape->type == SHAPE_IVAR`（`shape.c:1011-1016`）。

最后是三件**不在节点里**的事，正好解释了这 24 字节为什么能被所有类共享：类相关的信息（`RCLASS_VARIATION_COUNT` 之类）挂在类上；对象相关的位（frozen / has_object_id / 实际 capacity / layout）在对象 `shape_id` 的高位；字段值在对象槽或 `imemo_fields` 里。节点创建后除 `edges` 和 `ancestor_index` 的惰性写入外不再变化，而且 `ancestor_index` 没有显式初始化——`rb_shape_alloc_with_parent_offset` 只写 `edge_serial` / `next_field_index` / `parent_offset` / `edges`（`shape.c:456-466`），靠 `shape_list` 来自 mmap/xcalloc 的零页。

看完字段，还有三个值得单独拎的设计：

### 3.1 单孩子用指针打标记

第一次给某个 shape 加 ivar 时，不建哈希表，直接把子节点指针打上标记塞进 `edges`：

```c
// shape.c:629-699（单线程路径，节选）
rb_shape_t *new_shape = rb_shape_alloc_new_child(serial, shape, shape_type);

if (!edges_table) {
    // 没有孩子：直接把子节点指针打上标记塞进去
    shape->edges = TAG_SINGLE_CHILD(new_shape);
} else {
    if (SINGLE_CHILD_P(edges_table)) {
        // 第二个孩子：升级成 id_table
        rb_shape_t *old_child = SINGLE_CHILD(edges_table);
        VALUE new_edges = rb_managed_id_table_new(2);
        rb_managed_id_table_insert_serial(new_edges, old_child->edge_serial, (VALUE)old_child);
        RB_OBJ_WRITE(shape_tree_obj, &shape->edges, new_edges);
    }
    rb_managed_id_table_insert_serial(shape->edges, new_shape->edge_serial, (VALUE)new_shape);
    *variation_created = true;
}
```

绝大多数 shape 只有一两个孩子（"按某种顺序全都加一遍"），所以常用路径上没有哈希。实测启动时 `ROOT` 节点 `edges=20`（已经升级成表），而深层节点普遍 `edges=0` 或 `1`。

### 3.2 多 Ractor 时用 CAS 长树

单线程时直接改 `shape->edges`；检测到多 Ractor 时改走 `get_next_shape_internal_atomic`，对 `edges` 做 CAS，失败就 `goto retry`（`shape.c:629` 起）。shape 树是**全局共享**的，所以它必须能并发长——这点在 4.1 里是显式分支，不是靠 VM 锁。

### 3.3 字段数 ≥ 10 才有祖先索引

```c
#define ANCESTOR_CACHE_THRESHOLD 10
```

超过 10 个字段的节点会把祖先链上的 `edge_serial → 节点` 插进一棵全局红黑树（`shape.c:483-505`）。查 ivar 时先用红黑树找"最近的、定义了该 ivar 的祖先"（`shape.c:994-1008`）；只有没带索引的节点才沿 `parent_offset` 线性回溯（`shape.c:1009-1022`），而带索引却查不到时直接判否，不会退化（`shape.c:1025-1048`，见 §3.0）。

在本机这个只 `require "objspace"` + `require "json"` 的脚本里：`150` 个节点，`ROOT` 有 20 个孩子，最深链 `depth=49`（stdlib 里有些深链），节点 memsize 24-44 字节——24 是节点本体（§3.0），多出来的部分就是多孩子节点升级后的 `edges` 表（`shape.c:1186-1195`）。另外注意一旦节点带了 `ancestor_index`，缓存未命中就直接判否、不再线性回溯（`shape.c:1025-1048`），所以这里的「退化」只发生在 `ancestor_index == 0` 的节点上。

## 四、插入顺序就是字段下标

```ruby
class A; def initialize; @a = 1; @b = 2; end; end
class B; def initialize; @b = 1; @a = 2; end; end
```

```text
A(@a,@b)  0x00100075   offset=117
B(@b,@a)  0x00100077   offset=119
```

树上是两条分支：`ROOT --@a--> 117 --@b--> …` 和 `ROOT --@b--> 119 --@a--> …`。取下标用 `RSHAPE_INDEX`：

```c
static inline attr_index_t
RSHAPE_INDEX(shape_id_t shape_id)
{
    return RSHAPE_LEN(shape_id) - 1;   // next_field_index - 1
}
```

也就是说**字段下标 = 它在插入链上的深度 - 1**（有 `object_id` 时整体 +1，见 §六）。

这条推论很实用：**删除会改变顺序**。

```ruby
r = R.new
%i[@a @b @c].each { |iv| r.instance_variable_set(iv, 1) }  # [:@a, :@b, :@c]
r.remove_instance_variable(:@b)                             # 建新节点：[:@a, :@c]
r.instance_variable_set(:@b, 2)                             # [:@a, :@c, :@b]
```

实测三次的 shape 分别是 `0x…9a`、`0x…9b`、`0x…9c`——**`@b` 从下标 1 跑到下标 2**。`remove_instance_variable` 不是"删一格"，是"重建一条不含该 ivar 的链"（`shape.c:877-905`，`remove_shape_recursive`；搬移在 `variable.c:1780`），然后把后面的字段整体前移（`variable.c` 里 `MEMMOVE`）。

## 五、容量、内嵌与"第 3 个 ivar 就搬家"

一个对象能内嵌几个 ivar，由它的 **slot 大小**决定：`sizeof(RBasic) + capacity * 8`（`shape.h:377-382`）。在 64 位上是 16 字节头，所以 32 字节 slot = 2 个内嵌字段。

```text
空对象        slot=32 embedded=true
+@a           slot=32 embedded=true
+@b           slot=32 embedded=true
+@c           slot=32 embedded=false   → 0x40100079 (layout=extended)
```

到第 3 个字段时，对象不再内嵌，而是挂一个 `fields_obj`（`imemo_fields`）——节点照样是 shape 树上的节点，只是布局位从 `robject` 变成 `extended`。

### 5.1 新实例的大小由"类见过的最多字段数"决定

这条最容易忽略，但影响每个对象的分配（`gc.c:1311-1332`）：

```c
// gc.c:1311-1332
VALUE
rb_class_allocate_instance_capa(VALUE klass, attr_index_t max_iv_count)
{
    ...
    size_t size = robject_embedded_size(max_iv_count);
    obj = rb_newobj_of_with_shape(klass, T_OBJECT, rb_shape_transition_robject(0), size);
```

`rb_class_allocate_instance` 传的是 `RCLASS_MAX_IV_COUNT(klass)`（`gc.c:1351`），而这个值在 `shape_get_next` 里随新 shape 更新：

```c
// shape.c:795-797
if (new_shape->next_field_index > RCLASS_MAX_IV_COUNT(klass) && !RCLASS_EXPECT_NO_IVAR(klass)) {
    RCLASS_SET_MAX_IV_COUNT(klass, new_shape->next_field_index);
}
```

实测：

```text
class T; def initialize; @a=@b=@c=@d=@e=nil; end; end
T.new                                          → 0x00300078, capacity=6, slot=64
class U; end; u = U.allocate                   → 0x00100000, capacity=2
u.instance_variable_set(:@a, 1)                → 0x00100079, capacity=2
```

`T` 的实例一出生就带 6 个槽（5 个字段 + 1 余量），因为 `T` 的 `max_iv_count` 在第一次 `new` 时就已经是 5；而 `U.allocate` 出来的对象按 2 个槽分配，之后加字段就得搬家（重分配 + 复制）。

> 这就是"**在 `initialize` 里一次性定义所有 ivar**"这句老话的机制层解释：不是为了可读性，是让**之后创建的实例**一开始就有正确的内嵌容量。

### 5.2 GC 压缩会改容量位

`capacity` 存在 shape_id 里，但它其实是"这个对象当前占多大 slot"。GC 压缩（compaction）搬运对象时可能改变 slot 大小，于是要重写这一段：

```c
static inline shape_id_t
rb_shape_transition_slot_size(shape_id_t shape_id, size_t slot_size)
{
    return rb_shape_transition_capacity(shape_id, rb_shape_capacity_for_slot_size(slot_size));
}
```

（`shape.h:587-592`，调用点在 `gc.c` 的对象搬运里。）所以"shape_id 不可变"是错的：**布局位和容量位会被 GC 改写，只有节点下标部分代表语义**。

## 六、三个位，三次转移：frozen / object_id / complex

### 6.1 frozen：4.1 只翻一位，3.3 建新节点

```text
4.1.0dev:  unfrozen 0x0010007a → frozen 0x0810007a   （同一个 offset 122）
3.3.8:     unfrozen 0x000000e9 → frozen 0x000000ea   （offset 变了）
3.4.11:    unfrozen 0x000000e3 → frozen 0x000000e4
```

4.1 的实现是 `rb_shape_transition_frozen`：`return shape_id | SHAPE_ID_FL_FROZEN;`（`shape.h:549-553`）。`RBasic` 上的 `RUBY_FL_FREEZE` 和 shape 里的这一位是**两套**记录，读取路径会把 shape 的 FROZEN 位清掉（`READ_ONLY_MASK`），所以冻结不会污染 inline cache。

对类来说还要多做一步：**类的 `fields_obj` 也要冻**（`variable.c:2112-2146`），并且源码里留着

```c
// FIXME: How to do multi-shape?
RBASIC_SET_SHAPE_ID_ATOMIC(x, shape_id);
```

——因为一个类理论上可能对应多个 `fields_obj`（见 §七），这时候"把哪一个 shape 写到类头上"就没有唯一答案。

### 6.2 object_id：占掉字段 0，后面全体 +1

```text
before: 0x0010007a   offset=122  object_id=false   ivars=1
after : 0x1010007b   offset=123  object_id=true    ivars=2
```

`object_id` 是一次真实的树转移：`SHAPE_ROOT` 的第一个孩子就是 `SHAPE_OBJ_ID` 节点（`ROOT_SHAPE_WITH_OBJ_ID = 0x1`，`shape.h:104-108`），字段下标 0 归它。`ObjectSpace.dump` 里的 `ivars` 会从 1 变 2，就是这个原因——**不是多了个 ivar，是多了个内部字段**。

这也是 `SHAPE_ID_HAS_IVAR_MASK` 为什么要依赖 `ROOT_SHAPE_WITH_OBJ_ID==1`（`shape.h:80-85`）：靠"下标非 0"就能判断"有没有 ivar"，把 `object_id` 排除在外。

### 6.3 complex：一个类第 9 个 shape 变化就退化

```c
#define SHAPE_MAX_VARIATIONS 8            // shape.h:100
bool allow_new_shape = RCLASS_VARIATION_COUNT(klass) < SHAPE_MAX_VARIATIONS;   // shape.c:785
```

计数在**类**上（`rb_classext_t::variation_count`），意义是"这个类往 shape 树上分叉了几次"。超过 8 次以后，`shape_get_next` 返回 NULL，调用方转 complex：

```c
shape_id_t
rb_obj_shape_transition_add_ivar(VALUE obj, ID id)
{
    ...
    if (next_shape) {
        return SHAPE_ID(next_shape, original_shape_id);
    }
    else {
        return rb_shape_transition_complex(original_shape_id);   // shape.c:907-921
    }
}
```

complex 的 id 是 `layout | ROOT_COMPLEX_SHAPE_ID | capacity`，指向树的**根**（`shape.h:555-570`），数据挪进 `st_table`。实测：

```ruby
class W; end
9.times do |i|
  w = W.allocate
  w.instance_variable_set(:@a, i)
  w.instance_variable_set(:"@b#{i}", i)   # 在 @a 这个节点上不断分叉
end
```

```text
W#0..W#7  shape=0x…7c..0x…83   complex=false
W#8       shape=0x44100000     complex=true   (offset 0, layout=extended)

$ ruby -W:performance ...
warning: The class W reached 8 shape variations, instance variables accesses will be slower and memory usage increased.
It is recommended to define instance variables in a consistent order, for instance by eagerly defining them all in the #initialize method.
```

警告文本就是 `shape.c:803-812` 里那段 `rb_category_warn`。注意它挂在 `RB_WARN_CATEGORY_PERFORMANCE` 下，**默认不打印**，要 `-W:performance` 才看得到——这也是很多人"不知道为什么某个类的 ivar 读取忽然变慢"的原因。

## 七、T_CLASS 的那次"镜像"

前面说"对象只留一个整数"——**类对象其实是例外**：它有两个东西要管。

### 7.1 类对象长什么样

类的身体只有 `RBasic` + `object_id`，ivar 不在里面，而在紧跟着的 `rb_classext_t::fields_obj` 上（完整字段表见 [CRuby 的类对象结构](/posts/cruby-rclass-classext-singleton/)，`internal/class.h:39-83`）：

```c
struct rb_classext_struct {
    const rb_box_t *box;
    VALUE super;
    VALUE fields_obj;   // 字段（ivar 或内部属性）内联在这里
    ...
    attr_index_t max_iv_count;   // 决定新实例分配多大（§5.1）
    uint8_t variation_count;     // 决定何时退化 complex（§6.3）
    ...
};
```

这里有两个关键点：

1. **`fields_obj` 是一个 `imemo_fields`，它自己也有 shape**——就是普通对象的布局（`ROOT` 起步，每加一个类级 ivar 走一次转移）。
2. **它的偏移是固定的**：`shape.h:40` 的 `STATIC_ASSERT` 钉的是 `RObject::as.extended` 与 `RTypedData::fields_obj` 同偏移，类的 `fields_obj` 也在 classext 的固定位置——读取路径才能用同一个 `rb_imemo_fields_ptr()` 处理三种 holder。

### 7.2 拼装：布局取类，节点取 fields_obj

```c
// shape.c:406-424
shape_id_t
rb_obj_shape_id(VALUE obj)
{
    ...
    if (BUILTIN_TYPE(obj) == T_CLASS || BUILTIN_TYPE(obj) == T_MODULE) {
        VALUE fields_obj = RCLASS_READABLE_FIELDS_OBJ(obj);
        shape_id_t base = ROOT_SHAPE_ID;
        if (fields_obj) {
            // Remove the layout and capacity from the fields object. We want to
            // combine the shape tree state of the fields object with the layout
            // and object slot capacity of the class / module object.
            base = RBASIC_SHAPE_ID(fields_obj) & ~(SHAPE_ID_LAYOUT_MASK | SHAPE_ID_CAPACITY_MASK);
        }
        shape_id_t shape_id = RBASIC_SHAPE_ID(obj);
        return rb_shape_layout(shape_id) | (shape_id & SHAPE_ID_CAPACITY_MASK) | base;
    }
    return RBASIC_SHAPE_ID(obj);
}
```

三段或起来：

```text
       layout (2 bits)   容量 (7 bits)             节点下标 (19 bits)
类:    0b01 (rclass)  |  18                |  来自 fields_obj 的 shape 下标
      └─ 类的 slot 是 160 字节 → (160-16)/8 = 18
```

实测（`class K; @x = 1; end`）：

```text
class K @x        0x2090007a   layout=rclass    capacity=18   offset=122
plain object @x   0x0010007a   layout=robject   capacity=2    offset=122
```

**下标一样，说明它们共用同一个 shape 树节点**（"从 ROOT 加 `@x`"），但 id 不一样，因为布局和容量属于各自的对象。

### 7.3 写入：把 fields_obj 的 shape 抄到类头上

```c
// variable.c:4698-4717
static attr_index_t
class_ivar_set(VALUE obj, ID id, VALUE val, bool *new_ivar)
{
    rb_class_ensure_writable(obj);
    const VALUE original_fields_obj = RCLASS_WRITABLE_FIELDS_OBJ(obj);
    VALUE new_fields_obj = 0;
    attr_index_t index = class_fields_ivar_set(obj, original_fields_obj, id, val,
                                               rb_multi_ractor_p(), &new_fields_obj, new_ivar);
    if (new_fields_obj != original_fields_obj) {
        RCLASS_WRITABLE_SET_FIELDS_OBJ(obj, new_fields_obj);
    }

    // TODO: What should we set as the T_CLASS shape_id?
    // In most case we can replicate the single `fields_obj` shape
    // but in namespaced case? Perhaps INVALID_SHAPE_ID?
    RBASIC_SET_SHAPE_ID_ATOMIC(obj, RBASIC_SHAPE_ID(new_fields_obj));
    return index;
}
```

这就是"类对象自己的 `shape_id` 镜像 `fields_obj` 的 `shape`"的**全部实现**：一行赋值，加上一句作者自己都没想清楚的 TODO。

`RBASIC_SET_SHAPE_ID` 与 `RBASIC_SET_FULL_SHAPE_ID` 的区别在这里很关键：

```c
static inline void
RBASIC_SET_SHAPE_ID(VALUE obj, shape_id_t shape_id)
{
    RBASIC_SET_FULL_SHAPE_ID(obj, (
        (shape_id & ~SHAPE_ID_FL_PRIVATE_MASK) |      // 语义部分来自 fields_obj
        (RBASIC_SHAPE_ID(obj) & SHAPE_ID_FL_PRIVATE_MASK)  // 布局+容量保留类自己的
    ));
}
```

`SHAPE_ID_FL_PRIVATE_MASK = LAYOUT|CAPACITY`（`shape.h:77`）。所以那句赋值实际做的是：**语义位 = fields_obj 的，布局和容量位 = 类自己的**——跟 `rb_obj_shape_id` 的拼装规则完全对称。这两个函数是一对"压缩机 / 解压器"。

### 7.4 为什么非要镜像

因为**读路径**要用它做一次乘法式的定位：

```c
// variable.c:1666-1694（JIT 也在用）
VALUE
rb_ivar_get_at(VALUE obj, attr_index_t index, ID id)
{
    switch (BUILTIN_TYPE(obj)) {
      case T_CLASS:
      case T_MODULE:
        {
            VALUE fields_obj = RCLASS_WRITABLE_FIELDS_OBJ(obj);
            VALUE val = rb_imemo_fields_ptr(fields_obj)[index];   // 一次指针 + 一次下标
            ...
```

有了"类 shape = 布局 + 容量 + fields_obj 的节点"，任何拿到 `(obj, index)` 的调用方（词法作用域的 `@x` 访问、JIT 生成的代码、inline cache）都能**不查表**直接按下标取。如果类的 shape 不从 `fields_obj` 镜像，这条快路径就不成立：调用方只有类的 shape_id，却要猜 `fields_obj` 的节点。

其他几个配套细节：

- **类对象的 slot 比普通对象大得多**（160 字节 → 18 槽）。所以类的 `capacity` 位几乎不会因为加几个 ivar 就变化，容量抖动主要在 `fields_obj` 那一侧。
- **`RCLASS_BOXABLE`（`FL_USER4`）的类是例外**：`rb_shape_expected_layout` 对 boxable 的类返回 `SHAPE_ID_LAYOUT_OTHER`（`shape.c:1231`），debug 构建里有断言会检查"类的布局只能是 rclass 或 other"。
- **多 Ractor 下 classext 会被复制**（prime / writable）：`RCLASS_READABLE_FIELDS_OBJ` 读 prime、`RCLASS_WRITABLE_FIELDS_OBJ` 读可写副本，写时先 `rb_class_ensure_writable`（`variable.c:4700`）。所以"镜像"的目标是**当前 Ractor 能写的那个 fields_obj**。
- **类冻结时要连 `fields_obj` 一起冻**（§6.1），否则 `fields_obj` 还能被改，类的 shape 就名不副实。

### 7.5 单例类也一样

```text
class << K; end  (singleton class 设 @foo)   0x20900095   layout=rclass capacity=18
plain object @foo                            0x00100095   layout=robject capacity=2
```

单例类（`T_CLASS`，带 `RCLASS_SINGLETON_P`）走的是同一条路径：节点共享，布局不同。**不要**因此以为"类 ivar 和实例 ivar 会互相影响"——它们只在树节点这一层共享（只是"同样的插入顺序"），字段值完全在各自的 `fields_obj` / 对象体内。

## 八、读写路径上的成本

（四条写分支的逐行拆解在 [实例变量存在哪 §三](/posts/cruby-ivar-shape-fields/)；这里只标出**和 shape 编码直接相关**的三个成本点。）

```text
读:  obj  --shape_id-->  RBASIC_SHAPE_ID_FOR_READ(obj)   // 清掉 frozen/capacity/layout
         --rb_shape_find_ivar-->  节点（可能走红黑祖先索引）
         --RSHAPE_INDEX-->  index
         --rb_obj_fields(obj)--> fields_obj / obj 本体
         --ptr[index]--> VALUE
写:  同上前两步（用 SHAPE_ID_WRITE_MASK 保 frozen）
         --没有该 ivar?--> rb_obj_shape_transition_add_ivar(obj, id)
         --index >= capacity?--> imemo_fields_copy_append + 搬布局
         --RBASIC_SET_SHAPE_ID(obj, target)
```

三个可以量化的点：

1. **`(shape_offset, index)` 被打包进 64 位 inline cache**（`rb_getivar_cache`，`shape.h:640-683`）。命中条件是"当前 shape 规范化后等于缓存的 source offset"。所以 §二里说的"清掉非规范位"不是为了好看，是为了**让 frozen/object_id/capacity 的变化不打穿缓存**。
2. **写法还有第三条缓存**：`rb_setivar_cache` 存 `(source_offset, dest_offset, index)` 三元组，直接跳过"这次转移的目标节点是谁"的查表（`shape.h:685-712`）。
3. **字段数 ≥ 10 才开始建祖先索引**。少于 10 个字段时，查 ivar 就是沿父链慢慢走——这也是为什么"ivar 少的类"其实不慢：链短。

## 九、诊断手册

```ruby
require 'objspace'

# 1) 一个对象/类的 shape 下标
ObjectSpace.dump(obj)[/"shape_id":(\d+)/, 1]

# 2) 整棵 shape 树（找共享与分叉）
ObjectSpace.dump_shapes(output: :string)

# 3) 节点总数（定位"shape 泄漏"）
RubyVM.stat(:next_shape_id)
```

三条经验：

- **同一个类的实例形状应当收敛**。实测：1000 个按相同顺序设 ivar 的对象只新增 **1** 个 shape 节点；1000 个第一 ivar 名各不相同的对象新增 8 个节点后就退化成 `Object` 类的 complex（并打 8 variations 警告）。如果 `next_shape_id` 随请求量线性增长，去看是谁在动态拼 ivar 名。
- **看到 `complex_shape: true`** 就是该类的 ivar 已进 `st_table`（`ObjectSpace.dump` 里 `shape_id` 会是 0，因为 complex 位被掩掉了）。
- **`remove_instance_variable` 之后重新赋值会改下标**（§四）。如果某个热路径在做这个，考虑改成"置 nil"而不是删。

## 十、三个常见误解

| 误解 | 实际 |
| --- | --- |
| "shape 一样 = 同一个节点" | 反了。`@x` 在类和实例里是**同一个节点**，但 shape_id 不同（布局/容量位不同）。判等要看规范化后的 `RBASIC_SHAPE_ID_FOR_READ`。 |
| "`freeze` 会生成新的 shape" | 4.1 只翻一位（同 offset）；3.3/3.4 才会建新节点。跨版本对比代码时这条差异会咬人。 |
| "shape_id 不会变" | 会。GC 压缩会重写容量位（`rb_shape_transition_slot_size`）；`object_id`/`freeze`/超容量都会改。**稳定的只有"语义部分"**，这也正是 `READ_ONLY_MASK` 存在的理由。 |

## 十一、版本差异（自己实测）

| | 3.3.8 | 3.4.11 | 4.1.0dev |
| --- | --- | --- | --- |
| `shape_id` 宽度 | 32（64 位平台塞在 flags 高位） | 同左 | 32，但**分字段编码** |
| 空对象 shape | `0x00000005` | `0x00000003` | `0x00100000`（offset 0 + capacity 2） |
| `@x` | `0x000000e9` | `0x000000e3` | `0x0010007a` |
| freeze | `0x000000ea`（新节点） | `0x000000e4`（新节点） | `0x0810007a`（同节点 + bit27） |
| `object_id` 之后 | 不变（`0x00000005`） | 不变（`0x00000003`） | `0x10100001`（转移到 OBJ_ID 节点） |
| 类的 shape（`@x`） | `0x000000eb` | `0x000000e5` | `0x2090007a`（rclass + 18 槽 + 镜像节点） |
| 布局/容量在 id 里？ | 否（在 `rb_shape_t` 上） | 否 | **是** |

一句话：**3.x 的 `shape_id` 只是"树节点下标"，4.1 的 `shape_id` 是"节点下标 + 这个对象自己的物理属性"**。你在老文章里看到"shape_id 存在 flags 里，就是个 offset"仍然是对的——只是对 4.1 已经不完整。

## 十二、可执行清单

| 动作 | 理由 |
| --- | --- |
| 热类在 `initialize` 里按固定顺序定义所有 ivar | 决定后续实例的 slot 大小（§5.1），也避免 8 variations |
| 不要 `remove_instance_variable` 再重新赋值 | 会重建链、改下标（§四） |
| 少用"同名类 + 动态 ivar 名" | 每个新分支都是 shape 节点，8 次后整类退 complex（§6.3） |
| 生产环境加 `-W:performance` 到 staging 的启动参数里 | 8 variations 警告默认不打印（§6.3） |
| 监控 `RubyVM.stat(:next_shape_id)` 的增长曲线 | 形状泄漏最直接的症状（§九） |
| 用 `ObjectSpace.dump_shapes` 而不是猜 | 树结构可读，`parent_id`/`edge_name` 都在（§零） |
| 比较 shape 时先规范化 | `RBASIC_SHAPE_ID_FOR_READ` 会清掉 frozen/capacity/layout（§八） |

## 十三、局限

1. **这套编码是活代码**。`shape.h:24-37` 那个位图注释就是它目前的"规范"，而它在 3.4 → 4.1 之间已经改过一次（§十一的对照表就是证据）；`SHAPE_ID_NUM_BITS` 在 32 位平台会把 `shape_id` 拆成 `RBasic` 的独立字段（`include/ruby/internal/core/rbasic.h:58-62`、`:94-96`），此时"flags 高 32 位"的说法直接不成立。
2. **`RubyVM::Shape` 不是公开 API**。它在 `SHAPE_DEBUG`（`VM_CHECK_MODE > 0`）下才定义（`shape.c:1698-1741`），默认构建里 `NameError`。所以本文用 `ObjectSpace.dump*` + 自写扩展，避免依赖调试构建。
3. **8 variations 的计数在类上**，所以"同一个类被两种代码路径创建"也会累积；这解释了为什么有些 gem 在别人项目里会触发警告、在自己测试里不会。
4. **本文没有覆盖 ZJIT**。ZJIT 复用同一套 shape 与 `rb_getivar_cache`，但它是另一条代码路径；`rb_class_allocate_instance_capa` 旁边那段 `USE_ZJIT` 的快路径（`gc.c:1354-1370`）值得单独写。
<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@e51fcfbc30`](https://github.com/ruby/ruby/tree/e51fcfbc30)（（`ruby 4.1.0dev`，2026-12-19））。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `shape.h` | L8 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.h#L8) |
| `shape.h` | L8-L9 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.h#L8-L9) |
| `shape.h` | L24-L37 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.h#L24-L37) |
| `shape.h` | L40 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.h#L40) |
| `shape.h` | L56-L66 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.h#L56-L66) |
| `shape.h` | L77 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.h#L77) |
| `shape.h` | L80-L85 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.h#L80-L85) |
| `shape.h` | L87-L93 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.h#L87-L93) |
| `shape.h` | L97-L98 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.h#L97-L98) |
| `shape.h` | L104-L108 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.h#L104-L108) |
| `shape.h` | L116-L124 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.h#L116-L124) |
| `shape.h` | L156-L168 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.h#L156-L168) |
| `shape.h` | L377-L382 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.h#L377-L382) |
| `shape.h` | L549-L553 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.h#L549-L553) |
| `shape.h` | L555-L570 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.h#L555-L570) |
| `shape.h` | L587-L592 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.h#L587-L592) |
| `shape.h` | L640-L683 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.h#L640-L683) |
| `shape.h` | L685-L712 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.h#L685-L712) |
| `include/ruby/internal/core/rbasic.h` | L58-L62 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/include/ruby/internal/core/rbasic.h#L58-L62) |
| `shape.c` | L23 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.c#L23) |
| `shape.c` | L25-L31 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.c#L25-L31) |
| `shape.c` | L327-L340 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.c#L327-L340) |
| `shape.c` | L377-L382 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.c#L377-L382) |
| `shape.c` | L406-L424 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.c#L406-L424) |
| `shape.c` | L440-L455 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.c#L440-L455) |
| `shape.c` | L456-L466 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.c#L456-L466) |
| `shape.c` | L483-L505 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.c#L483-L505) |
| `shape.c` | L483-L506 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.c#L483-L506) |
| `shape.c` | L514-L525 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.c#L514-L525) |
| `shape.c` | L528-L560 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.c#L528-L560) |
| `shape.c` | L533-L547 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.c#L533-L547) |
| `shape.c` | L536-L539 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.c#L536-L539) |
| `shape.c` | L543-L547 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.c#L543-L547) |
| `shape.c` | L629 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.c#L629) |
| `shape.c` | L768-L783 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.c#L768-L783) |
| `shape.c` | L803-L812 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.c#L803-L812) |
| `shape.c` | L877-L905 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.c#L877-L905) |
| `shape.c` | L953-L990 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.c#L953-L990) |
| `shape.c` | L961 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.c#L961) |
| `shape.c` | L994-L1008 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.c#L994-L1008) |
| `shape.c` | L1009-L1022 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.c#L1009-L1022) |
| `shape.c` | L1011-L1016 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.c#L1011-L1016) |
| `shape.c` | L1025-L1048 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.c#L1025-L1048) |
| `shape.c` | L1186-L1195 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.c#L1186-L1195) |
| `shape.c` | L1231 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.c#L1231) |
| `shape.c` | L1626-L1640 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.c#L1626-L1640) |
| `shape.c` | L1643-L1644 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.c#L1643-L1644) |
| `shape.c` | L1647-L1666 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.c#L1647-L1666) |
| `shape.c` | L1698-L1741 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/shape.c#L1698-L1741) |
| `variable.c` | L1780 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/variable.c#L1780) |
| `variable.c` | L2112-L2146 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/variable.c#L2112-L2146) |
| `variable.c` | L4700 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/variable.c#L4700) |
| `variable.c` | L4711-L4716 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/variable.c#L4711-L4716) |
| `ext/objspace/objspace_dump.c` | L415 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/ext/objspace/objspace_dump.c#L415) |
| `gc.c` | L1311-L1332 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/gc.c#L1311-L1332) |
| `gc.c` | L1351 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/gc.c#L1351) |
| `gc.c` | L1354-L1370 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/gc.c#L1354-L1370) |
| `internal/class.h` | L39-L83 | [查看](https://github.com/ruby/ruby/blob/e51fcfbc30/internal/class.h#L39-L83) |

<!-- source-index:end -->
