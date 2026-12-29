---
title: "CRuby 的实例变量存在哪：shape、内联字段与 imemo_fields"
date: 2026-12-19 06:20:00 -0600
categories: [ruby, internals]
tags: [ruby, cruby, source-code, object-model, shape, ivar, memory-layout, gc]
description: >-
  一个对象拿到 `@x` 只有两种结局：塞进自己那 32/64 字节的槽位里（embedded），
  或者牵一个 `imemo_fields` 出去（extended），再复杂就退化成 `st_table`。
  三者的切换全写在一个 `shape_id` 里：低 19 位是 shape 树下标，中间 7 位是容量，
  再往上是 complex / frozen / object_id / layout 位。写路径、读路径、GC 标记与 compaction 都按它分支。
---

> 源码：[ruby/ruby](https://github.com/ruby/ruby)，commit `e83592ba14`（`ruby 4.1.0dev`）。行号以该版本为准，文末有 permalink 索引。
> 术语地图：[CRuby 内部术语地图](/posts/cruby-internals-glossary/)。
> 对象侧：[CRuby 的对象结构：RBasic、RObject、对象分配与 object_id](/posts/cruby-object-rbasic-robject/)（对象头、`RObject` 与分配路径）。
> 母篇：[CRuby 的方法存在哪、怎么找](/posts/cruby-methods-memory-model/)（§5.1、§5.2 是本篇的摘要版）。
> 邻篇：[类对象结构](/posts/cruby-rclass-classext-singleton/)（类的 `fields_obj` 也是同一套 `imemo_fields`）。
> 同系列：[CRuby shape 系统的边界](/posts/cruby-shape-system/)——跨版本差异（freeze 变成翻一位、`object_id` 占掉字段 0）、
> 第 127 个 ivar 的分水岭、一个类第 9 次分叉就退化，以及 T_CLASS 的 shape 为什么是拼出来的。
> 设计前传：[Object Shapes 提案（Feature #18776）](/posts/cruby-object-shapes-proposal/)——原始 issue 里的全局 shape 树、inline cache 与 16→32 位之争。
> 本篇只做一件事：把一个 ivar 从写进对象到被读出来，沿途碰到的结构逐个对上源码。
> 实验用本机同一 commit 的 `./ruby` 加 `objspace` 扩展跑出，输出原样贴在下面。

## TL;DR

- **`RObject` 只有两个槽之后的空间**：`RBasic`（16 字节）+ 一个 union `{ VALUE ary[1]; VALUE extended; }`。槽位是 GC 按 size class 给的，`Object.new` 是 32 字节。
- **`fields_obj` 不一定指向别人**：字段能内联时，`ROBJECT_FIELDS_OBJ(obj)` 直接返回 `obj` 自己；内联不下时返回 `RObject.as.extended` 指向的 `imemo_fields`（`shape.h:712-716`）。
- **`shape_id` 是 32 位的打包结构**：低 19 位 shape 树下标、19-25 位内联容量、26 位 complex、27 位 frozen、28 位 object_id、29-30 位 layout（`shape.h:24-37`）。
- **写一个 ivar 有四种走法**：覆盖已有 slot、追加到内联数组、`imemo_fields_copy_append` 换更大的 `fields_obj`、或者整体转 `st_table`（`variable.c:2000-2050`）。
- **GC 分支只有两行**：embedded 就循环标 `as.ary[0..len)`，extended 就标 `as.extended` 这个 imemo（`gc.c:3940-3956`）。
- **compaction 会把 extended 收回去**：搬完对象后如果容量够，直接把字段从 `fields_obj` 拷回槽内的 `as.ary`（`gc.c:4822-4835`）。

<details markdown="1">
<summary>English · TL;DR</summary>

An object's instance variables are either embedded in its own heap slot or stored in a separately allocated `imemo_fields` object; `ROBJECT_FIELDS_OBJ` returns the object itself in the embedded case, which is why both paths share one accessor. A 32-bit `shape_id` carries the shape-tree offset, the embedded capacity, and the complex/frozen/object-id/layout flags. Writes take one of four paths (overwrite, append in place, copy into a bigger fields object, or fall back to an `st_table`), reads branch on the complex bit, the GC marks either `as.ary` or `as.extended`, and compaction can move fields back into the slot.

</details>

## 零、一个对象槽位里到底有什么

```c
struct RObject {
    struct RBasic basic;     // flags（含 shape_id） + klass
    union {
        VALUE ary[1];        // 内联字段：对象槽够大时，ivar 直接放这里
        VALUE extended;      // 槽太小/太复杂时，指向 imemo_fields
    } as;
};
```

`Object.new` 的槽位在 64 位上实测是 **32 字节**：`RBasic` 占 16，剩下 16 字节正好两个 `VALUE`。这就是为什么“两个 ivar 还内联、第三个开始外挂”——容量公式是 `(slot_size - 16) / 8`。

```ruby
require "objspace"
[0, 1, 2, 3, 5, 64, 200].each do |n|
  o = Object.new
  n.times { |i| o.instance_variable_set(:"@v#{i}", i) }
  s = ObjectSpace.dump(o)
  puts format("ivars=%-3d shape_id=%-4s slot=%-3s embedded=%s%s",
              n, s[/"shape_id":(\d+)/, 1], s[/"slot_size":(\d+)/, 1],
              s[/"embedded":(\w+)/, 1] || "false",
              s.include?("complex_shape") ? " (complex)" : "")
end
```

```text
ivars=0   shape_id=0    slot=32  embedded=true
ivars=1   shape_id=9    slot=32  embedded=true
ivars=2   shape_id=10   slot=32  embedded=true
ivars=3   shape_id=11   slot=32  embedded=false        ← 这里开始外挂
ivars=5   shape_id=13   slot=32  embedded=false
ivars=64  shape_id=72   slot=32  embedded=false
ivars=200 shape_id=0    slot=32  embedded=false (complex)
```

注意 `slot_size` 一直是 32：**外挂不会让对象自己变大**，只是多了一个 `imemo_fields` 对象。`@v0..@v63` 的那条 `references` 里就是那个 imemo 的地址。

而如果类在分配时就知道“实例会有几个 ivar”，槽位会一次给足，继续内联：

```ruby
def info(o)
  s = ObjectSpace.dump(o)
  [s[/"shape_id":(\d+)/, 1], s[/"slot_size":(\d+)/, 1], s[/"embedded":(\w+)/, 1] || "extended"]
end
class Many
  def initialize
    @a, @b, @c, @d, @e = 1, 2, 3, 4, 5
  end
end
p first:  info(Many.new)
p second: info(Many.new)
o = Object.new
o.instance_variable_set(:@a, 1)
p adhoc: info(o)
```

```text
{first:  ["13", "64", "true"]}       # shape_id=13, slot=64, embedded=true
{second: ["13", "64", "true"]}
{adhoc:  ["9",  "32", "true"]}       # Object.new 临时加一个 ivar
```

`64 = 16 + 8*5`（向上取到 size class），来源是 `rb_class_allocate_instance_capa(klass, RCLASS_MAX_IV_COUNT(klass))` 与 `ruby_obj_embedded_size(fields_count)`（`gc.c:1289-1310`、`internal/object.h:83-90`）。

## 一、`shape_id` 的位布局

`shape_id` 在 64 位上塞进 `RBasic.flags` 的高 32 位（32 位平台另有 `RBasic.shape_id` 字段），读法是 `RBASIC(obj)->flags >> (64-32)`：

```c
// shape_id_t bits:
//      0-18 SHAPE_ID_OFFSET_MASK        shape 树里的下标，决定字段怎么排
//      19-25 SHAPE_ID_CAPACITY_MASK     这个对象的内联容量
//      26 SHAPE_ID_FL_COMPLEX           字段在 st_table 里
//      27 SHAPE_ID_FL_FROZEN            拒绝写字段（冻结 / shareable）
//      28 SHAPE_ID_FL_HAS_OBJECT_ID     走过 object_id 这条 transition
//      29-30 SHAPE_ID_LAYOUT_MASK       物理布局：ROBJECT / RCLASS / EXTENDED
```

由此得到几条“反直觉但一致”的规则：

- **同一个 `shape_id` 被多个对象共享**，因为它描述的是“布局”，不是值。1000 个都设了 `@a,@b` 的对象共用一个 shape。
- **`capacity` 是对象私有的**（同一 shape 的两个对象槽位可能不同大），所以 `SHAPE_ID_FL_PRIVATE_MASK = LAYOUT | CAPACITY`（`shape.h:76`），复制 shape 到 `imemo_fields` 时要把这两位剥掉。
- **`SHAPE_ID_READ_ONLY_MASK` 会清掉 frozen/capacity/object_id/layout**（`shape.h:88-92`）：解释器读 ivar 时这些位不影响命中，规范化之后缓存命中率更高；JIT 反而关心它们。

## 二、shape 树：加 ivar 是“加一条边”，查 ivar 是“往上走”

```c
struct rb_shape {
    VALUE edges;                  // id_table: ID → 下一个 shape
    ID edge_name;                 // 从父节点过来时用的那个 ivar 名
    redblack_id_t ancestor_index;
    shape_id_t parent_offset;
    attr_index_t next_field_index; // 下一个空闲下标
    attr_index_t capacity;
    enum shape_type type : 8;      // ROOT / IVAR / OBJ_ID
};
```

> 逐字段详解（字节偏移、`edges` 的三态、`ancestor_index` 的红黑缓存、`capacity` 为什么不是对象实际槽数）见 [shape 系统 §3.0](/posts/cruby-shape-system/#30-struct-rb_shape-逐字段详解)。注意本篇 pin 的 `e83592ba14` 里还是 `ID edge_name`（8 字节，节点 32 字节），那篇 pin 的 `e51fcfbc30` 已换成 `rb_id_serial_t edge_serial`（4 字节，节点 24 字节）。

两个方向，两套操作：

| 方向 | 做什么 | 代码 |
| --- | --- | --- |
| 加 ivar | `shape_get_next(parent, SHAPE_IVAR, klass, id)` 在 `edges` 里找边，没有就建新节点 | `shape.c:755`、`shape.c:894-918` |
| 查 ivar | 从当前 shape 沿 `parent_offset` 往上线性找；节点多了走 ancestor cache | `shape.c:995-1008`、`shape.c:1011-1030` |

“加”是树状分叉，“查”是沿父链回溯——所以**赋值顺序决定形状**：

```ruby
def sid(o) = ObjectSpace.dump(o)[/"shape_id":(\d+)/, 1]
a = Object.new; a.instance_variable_set(:@a, 1); a.instance_variable_set(:@b, 2)
b = Object.new; b.instance_variable_set(:@a, 1); b.instance_variable_set(:@b, 2)
c = Object.new; c.instance_variable_set(:@b, 2); c.instance_variable_set(:@a, 1)
p same_order: [sid(a), sid(b)], swapped: sid(c)
p ivars: [a.instance_variables, c.instance_variables]
```

```text
{same_order: ["10", "10"], swapped: "12"}
{ivars: [[:@a, :@b], [:@b, :@a]]}
```

`a`/`b` 共用 shape 10；`c` 只是换个顺序，就走到另一条分支 shape 12，**字段下标也不同**（`a` 是 0、`b` 是 1；`c` 里 `@b` 是 0、`@a` 是 1）。这就是“同一个类、同样的 ivar 集合、不同的 shape”的真实代价：inline cache 与 JIT 记录的 `(shape_id, index)` 对不上就得回退。

同一个类里出现太多这种“同集合不同顺序”的分支，CRuby 会直接警告——每个类的 shape 变体上限是 `SHAPE_MAX_VARIATIONS`（`shape.h:99`），超过就退化成 complex：

```ruby
class Foo; end
[:a, :b, :c, :d].permutation.each do |perm|
  o = Foo.new
  perm.each { |n| o.instance_variable_set(:"@#{n}", 1) }
end
```

```text
warning: The class Foo reached 8 shape variations, instance variables accesses will be slower and memory usage increased.
It is recommended to define instance variables in a consistent order, for instance by eagerly defining them all in the #initialize method.
```

判定与计数在 `shape_get_next`（`shape.c:772`、`shape.c:786-798`）：`RCLASS_VARIATION_COUNT(klass) < SHAPE_MAX_VARIATIONS` 才允许新建分支，创建后自增；到顶再在 `rb_warning_category_enabled_p(RB_WARN_CATEGORY_PERFORMANCE)` 时告警。所以“把 ivar 都在 `initialize` 里老老实实按同一个顺序赋值”不是洁癖，是能让 shape 树不长枝的唯一手段。

`objspace` 还能把整棵 shape 树倒出来（`ObjectSpace.dump_shapes(output: io, since: since_shape_id)`，底层是私有的 `_dump_shapes`，`ext/objspace/objspace_dump.c:934-940`）。设完 `@a`、`@b` 之后从 id 0 开始导：

```text
{"address":"0x1055ec120", "type":"SHAPE", "id":9, "parent_id":0, "depth":2, "shape_type":"IVAR","edge_name":"@a", "edges":1, "memsize":32}
{"address":"0x1055ec140", "type":"SHAPE", "id":10, "parent_id":9, "depth":3, "shape_type":"IVAR","edge_name":"@b", "edges":0, "memsize":32}
```

`edges` 就是“这个节点还分叉出几条”，`id=9` 有 1 条边（到 10），`id=10` 是叶子。

## 三、写路径：`obj_field_set` 的四条分支

```c
static attr_index_t
obj_field_set(VALUE obj, shape_id_t target_shape_id, ID field_name, VALUE val)
{
    VALUE fields_obj = ROBJECT_FIELDS_OBJ(obj);
    shape_id_t current_shape_id = RBASIC_SHAPE_ID(obj);
    ...
}
```

| 情况 | 判据 | 动作 |
| --- | --- | --- |
| 覆盖 | `index < RSHAPE_LEN(current)` | `RB_OBJ_WRITE(fields_obj, &ptr[index], val)`（带写屏障） |
| 追加 | `index == LEN` 且 `index < CAPACITY` | 写 `ptr[index]`，`RBASIC_SET_SHAPE_ID(obj, target)` |
| 换大容器 | `index >= CAPACITY` | `imemo_fields_copy_append` → `ROBJECT_SET_EXTENDED`，layout 转 `EXTENDED` |
| 太复杂 | `rb_shape_complex_p(target)` | `st_insert(rb_imemo_fields_complex_tbl(fields_obj), id, val)` |

第三、四条的代价可以直接用 `objspace` 看：字段对象的内存从内联（0 额外字节）跳到 80、136，最后 7272 字节（`st_table`）：

```ruby
[2, 3, 10, 200].each do |n|
  o = Object.new
  n.times { |i| o.instance_variable_set(:"@v#{i}", i) }
  extra = ObjectSpace.reachable_objects_from(o).reject { |r| Class === r }
  puts "#{n} ivars: 额外对象=#{extra.size} memsize=#{extra.map { |r| ObjectSpace.memsize_of(r) }.inspect}"
end
```

```text
2 ivars:   额外对象=0 memsize=[]
3 ivars:   额外对象=1 memsize=[80]
10 ivars:  额外对象=1 memsize=[136]
200 ivars: 额外对象=1 memsize=[7272]
```

`80 = 32 + 8*6` 左右（imemo 头 + 容量按 8 对齐），`7272` 是 `st_table` 的桶加上 ID/VALUE 对。**“ivar 多了变慢”不是玄学，是换了一次分配 + 一次字符串化 ID 的哈希**。

顺带一个容易忽略的判据：`imemo_fields` 是不是“算复杂”取决于 shape 的 complex 位，而不是字段数量本身（`gc.c:1597-1598`）：

```c
      case imemo_fields:
        return rb_obj_shape_complex_p(obj);
```

所以 `ObjectSpace.memsize_of` 之外，GC 也靠这同一个位决定要不要把 `fields_obj` 当成 `st_table` 去扫。

## 四、读路径：先问 shape，再按下标取

```c
VALUE
rb_ivar_lookup(VALUE obj, ID id, VALUE undef)
{
    int type = BUILTIN_TYPE(obj);
    bool is_class = type == T_CLASS || type == T_MODULE;
    VALUE fields_obj = rb_obj_fields(obj, is_class ? 0 : id);
    if (!fields_obj) return undef;

    shape_id_t shape_id = RBASIC_SHAPE_ID(fields_obj);
    VALUE val = undef;
    if (UNLIKELY(rb_shape_complex_p(shape_id))) {
        st_table *iv_table = rb_imemo_fields_complex_tbl(fields_obj);
        if (!rb_st_lookup(iv_table, (st_data_t)id, (st_data_t *)&val)) return undef;
    }
    else {
        attr_index_t index = 0;
        if (!rb_shape_get_iv_index(shape_id, id, &index)) return undef;
        val = rb_imemo_fields_ptr(fields_obj)[index];
    }
    ...
}
```

两个细节值得记：

- 读的是 `RBASIC_SHAPE_ID(fields_obj)`，不是 `obj` 的 shape。内联时两者是同一个对象（同一个值），外挂时 `fields_obj` 自己也带一份 shape（`SHAPE_ID_FL_PRIVATE_MASK` 之外的位共享）。这份“双份 shape”在 compaction 之后可能不同步过，所以 `shape.h:238-250` 有 `RBASIC_SET_SHAPE_ID_WITH_LAYOUT` 这种“保留 layout/capacity 位只改其余位”的写法。
- `rb_shape_get_iv_index` 用的是 shape 树的父链，不是 `edges`。`edges` 只在“加”的时候用。所以读一次 ivar 的复杂度是“父链长度”，节点超过 `ANCESTOR_CACHE_THRESHOLD`（10）时走 ancestor cache（`shape.c:32`、`shape.c:980-995`）。

## 五、GC：两条标记路径 + 一次“收回去”

标记（`gc.c:3940-3956`）短得不能再短：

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
            gc_mark_internal(ctx, ROBJECT(obj)->as.extended);   // 只标 imemo_fields 本身
        }
        break;
      }
```

extended 情况**不**在这里逐个标字段——`imemo_fields` 自己有标记函数，会标 owner 再标 `fields[]`；这保证“字段对象的生命周期与 owner 绑定”。

compaction 之后还有一步“如果槽位变大了，把字段收回来”（`gc.c:4822-4835`）：

```c
    if (!rb_shape_embedded_p(shape_id)) {
        UPDATE_IF_MOVED(objspace, ROBJECT(v)->as.extended);

        if (!rb_shape_complex_p(shape_id) && rb_shape_embedded_capacity(shape_id) >= RSHAPE_LEN(shape_id)) {
            VALUE *embedded_fields = ROBJECT_EMBEDDED_FIELDS(v);
            VALUE *extended_fields = ROBJECT_FIELDS(v);
            MEMCPY(embedded_fields, extended_fields, VALUE, RSHAPE_LEN(shape_id));
            shape_id = rb_shape_transition_robject(shape_id);
            RBASIC_SET_FULL_SHAPE_ID(v, shape_id);
            rb_gc_writebarrier_remember(v);
```

也就是说 **embedded / extended 不是“一生的决定”**：GC 搬动对象时槽位可能变大，字段就被搬回对象内部，`shape_id` 的 layout 位跟着改回去。

## 六、这套东西和类共用

`RCLASS_WRITABLE_FIELDS_OBJ(klass)` 返回的也是 `imemo_fields`，`imemo_fields_new(owner, shape_id, size, shareable)` 是同一个构造函数（`imemo.c:154-179`）：

```c
static VALUE
imemo_fields_new(VALUE owner, shape_id_t shape_id, size_t size, bool is_shareable)
{
    VALUE flags = T_IMEMO | (imemo_fields << FL_USHIFT) | (is_shareable ? FL_SHAREABLE : 0);
    shape_id = rb_shape_transition_robject(shape_id);
    return rb_newobj(GET_EC(), owner, flags, shape_id, true, size);
}
```

所以“类实例变量 `@c_ivar` 和类变量 `@@c_var` 共用一个 `fields_obj`”不是特例，而是**类的字段和对象的字段用的是同一套 shape 机制**，只是类的 `fields_obj` 永远是外挂的 `imemo_fields`（`RCLASS_WRITABLE_FIELDS_OBJ` 一开始为 `NULL`，第一次写才创建）。这部分母篇 §5.2 有逐步展开。

## 七、结论速记

- 对象槽 = `RBasic` + `as.ary[]`；`fields_obj` 在内联时就是对象自己。
- `shape_id` 打包：树下标 / 容量 / complex / frozen / object_id / layout。
- 加 ivar 走 `edges` 分叉，查 ivar 走父链回溯；**赋值顺序不同 = shape 不同**。
- 写有四条路：覆盖、追加、换容器、退化 `st_table`；只有换容器和 complex 会分配。
- GC 只看 layout 位；compaction 会把字段收回槽内。

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@e83592ba14`](https://github.com/ruby/ruby/tree/e83592ba14)（ruby 4.1.0dev）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `shape.h` | L24-L37 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/shape.h#L24-L37) |
| `shape.h` | L76 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/shape.h#L76) |
| `shape.h` | L88-L92 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/shape.h#L88-L92) |
| `shape.h` | L99 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/shape.h#L99) |
| `shape.h` | L238-L250 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/shape.h#L238-L250) |
| `shape.h` | L712-L716 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/shape.h#L712-L716) |
| `variable.c` | L2000-L2050 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/variable.c#L2000-L2050) |
| `gc.c` | L1289-L1310 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc.c#L1289-L1310) |
| `gc.c` | L1597-L1598 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc.c#L1597-L1598) |
| `gc.c` | L3940-L3956 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc.c#L3940-L3956) |
| `gc.c` | L4822-L4835 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc.c#L4822-L4835) |
| `internal/object.h` | L83-L90 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/object.h#L83-L90) |
| `shape.c` | L32 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/shape.c#L32) |
| `shape.c` | L755 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/shape.c#L755) |
| `shape.c` | L772 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/shape.c#L772) |
| `shape.c` | L786-L798 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/shape.c#L786-L798) |
| `shape.c` | L894-L918 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/shape.c#L894-L918) |
| `shape.c` | L980-L995 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/shape.c#L980-L995) |
| `shape.c` | L995-L1008 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/shape.c#L995-L1008) |
| `shape.c` | L1011-L1030 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/shape.c#L1011-L1030) |
| `ext/objspace/objspace_dump.c` | L934-L940 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/ext/objspace/objspace_dump.c#L934-L940) |
| `imemo.c` | L154-L179 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/imemo.c#L154-L179) |

<!-- source-index:end -->

## 参考

- CRuby `e83592ba14`：`shape.h`、`shape.c`、`variable.c`、`imemo.c`、`gc.c`、`internal/object.h`、`include/ruby/internal/core/robject.h`
- `ext/objspace/objspace_dump.c` 里的 `ObjectSpace.dump` / `dump_shapes`（内部调私有的 `_dump` / `_dump_shapes`，调试 shape 的现成工具）
- 关联：[方法存在哪、怎么找](/posts/cruby-methods-memory-model/)、[类对象结构](/posts/cruby-rclass-classext-singleton/)