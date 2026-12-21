---
title: "CRuby 的类对象结构：RClass、rb_classext_t 与单例类"
date: 2026-12-19 07:00:00 -0600
categories: [ruby, internals]
tags: [ruby, cruby, source-code, object-model, rclass, classext, singleton-class, method-table]
description: >-
  类也是对象，但它的“身体”只有 4 个字：`RBasic` + `object_id`，真正的家当全在紧跟着的 `rb_classext_t` 里——
  `m_tbl`、`const_tbl`、`callable_m_tbl`、`cc_tbl`、`cvc_tbl`、`fields_obj`、`super`、`origin_`，
  以及一个按“自己是普通类 / 单例类 / iclass”分身的 union。再造一层：类对象的 `klass` 指向它的单例类，
  于是 `#<Class:Body> → #<Class:Object> → Class` 这条链把“类方法”安放好了。
---

> 源码：[ruby/ruby](https://github.com/ruby/ruby)，commit `e83592ba14`（`ruby 4.1.0dev`）。行号以该版本为准，文末有 permalink 索引。
> 母篇：[CRuby 的方法存在哪、怎么找](/posts/cruby-methods-memory-model/)。
> 邻篇：[实例变量与 shape](/posts/cruby-ivar-shape-fields/)（`fields_obj` 的底层）、
> [执行上下文与帧链](/posts/cruby-execution-context-frames/)、[环境指针 ep](/posts/cruby-ep-environment-pointer/)。
> 实验输出均来自本机同一 commit 的 `./ruby`。

## TL;DR

- **`RClass` 只有 `RBasic basic; VALUE object_id;`**（`internal/class.h:90-97`），其余字段全在紧邻的 `rb_classext_t` 里。`RClass_and_rb_classext_t` 把它们拼成一个连续分配，并要求总大小 ≤ 256 字节以便塞进固定 size class（`internal/class.h:99-108`）。
- **“类扩展”是一个 30 多个字段的结构**：`m_tbl`/`const_tbl`/`callable_m_tbl`/`cc_tbl`/`cvc_tbl`/`fields_obj`/`super`/`origin_`/`refined_class`/`superclasses`/`subclasses`，加一个三分身的 union（普通类、单例类、iclass）（`internal/class.h:39-86`）。
- **类对象的 `klass` 是它的单例类**：`Body` 的 `RBasic.klass` 是 `#<Class:Body>`；单例类自己也是个 `T_CLASS`，它的 `klass` 指向更高一层的元类（Ruby 层的 `.class` 只给 `Class`，因为 `class_real` 会跳过单例类）。`Body.singleton_class.attached_object == Body`（`internal/class.h:225`）。
- **类实例方法在 `Body.m_tbl`，类方法在 `#<Class:Body>.m_tbl`**：`def self.cm` 的 `Method#owner` 是 `#<Class:Body>`。
- **`o.class` 会撒谎**：`CLASS_OF(o)` 确实是 `#<Class:o>`（extend 之后），但 `rb_obj_class` 会走 `class_real` 跳过 iclass 与单例类（`object.c:259-291`）。
- **Ruby::Box 让一个类有多份 classext**：`RClass_boxable` 多一个 `box_classext_tbl`（`internal/class.h:110-113`），prime classext 之外的按 Box 懒创建。

<details markdown="1">
<summary>English · TL;DR</summary>

A class object is a small `RClass` (just `RBasic` plus `object_id`) glued to a large `rb_classext_t` that holds the method table, constant table, caches, fields object, superclass, origin and a union that specializes for plain classes, singleton classes and iclasses. A class object's `klass` points at its own singleton class, which is how class methods get a home, and `attached_object` points back. `o.class` deliberately hides singleton classes through `class_real`, even though `CLASS_OF` returns the singleton. Ruby::Box adds a per-box classext table so one class can have several extensions.

</details>

## 零、为什么把 `RClass` 拆成两半

```c
struct RClass {
    struct RBasic basic;
    VALUE object_id;
};

struct RClass_and_rb_classext_t {
    struct RClass rclass;
    rb_classext_t classext;
};

// Assert that classes can be embedded in heaps[3] (256B slot size on 64-bit).
STATIC_ASSERT(sizeof_rb_classext_t, sizeof(struct RClass_and_rb_classext_t) <= 256);
```

两个动机：

1. **GC 需要一个固定前缀**：`RBasic` 必须在最前面，`object_id` 为了省一次查找也放进来；
2. **Box/Ractor 需要“同一类、多份扩展”**：prime classext 是“在 root box / 创建者 ractor 里看到的那一份”，其它 Box 里的扩展走 `box_classext_tbl` 懒创建。所以 C 代码里到处是 `RCLASS_EXT_PRIME(c)` 与 `RCLASS_EXT_READABLE(c)` 的区分（`internal/class.h:123-124`）。

实测一个空类和它的单例类都占 **160 字节**的槽位（`slot_size:160`），说明这个结构确实被塞进了一个固定 size class。

## 一、`rb_classext_t`：一张字段表管完所有“类的东西”

```c
struct rb_classext_struct {
    const rb_box_t *box;
    VALUE super;
    VALUE fields_obj;      // 类实例变量 / 类变量 / 其它内部属性
    struct rb_id_table *m_tbl;            // ID → rb_method_entry_t *
    struct rb_id_table *const_tbl;        // ID → 常量值
    struct rb_id_table *callable_m_tbl;   // ID → rb_callable_method_entry_t *
    VALUE cc_tbl;          // ID → { cme, [cc1, cc2, ...] }
    VALUE cvc_tbl;         // 类变量缓存
    VALUE *superclasses;
    VALUE subclasses;
    const VALUE origin_;
    const VALUE refined_class;
    union {
        struct { rb_alloc_func_t allocator; VALUE classpath; } class;
        struct { VALUE attached_object; VALUE reserved; } singleton_class;
        struct { const VALUE includer; VALUE refinement_iclasses; } iclass;
    } as;
    rb_serial_t owner_ractor_id;
    uint16_t superclass_depth;
    attr_index_t max_iv_count;
    uint8_t variation_count;
    /* 6 个 bitfield：permanent_classpath / shared_const_tbl / iclass_is_origin /
       iclass_origin_shared_mtbl / superclasses_with_self / expect_no_ivar */
};
```

按用途分四组（和母篇 §七的表对得上）：

| 组 | 字段 | 谁在读 |
| --- | --- | --- |
| 查找 | `m_tbl`、`callable_m_tbl`、`cc_tbl` | `rb_callable_method_entry`、inline cache |
| 命名 | `const_tbl`、`as.class.classpath` | 常量查找、`Module#name` |
| 继承 | `super`、`superclasses`、`subclasses`、`superclass_depth` | `ancestors`、`<`、`super` |
| 自己 | `fields_obj`、`origin_`、`refined_class`、`as.*`、`owner_ractor_id`、`max_iv_count` | ivar、prepend、refine、Ractor、分配 |

几个“看名字猜不到”的：

- **`callable_m_tbl` 不是方法表**，而是“可调用的方法项”缓存：`m_tbl` 里可能是 `ZSUPER`/`UNDEF`/`MISSING` 这类不能直接 call 的条目，`callable_m_tbl` 记录“沿祖先链解析后真正该调用的那个 `cme`”。母篇 §2.4 有展开。
- **`cvc_tbl` 缓存的是“类变量落在哪个 target 上”**，不是值；值在 `fields_obj` 里（母篇 §5.2）。
- **`superclass_depth` 是祖先链深度**，`superclasses` 是预先铺平的祖先数组——`Module#<`、`Method#super_method` 的判定不用每次爬链。
- **`origin_` 永远是 `const VALUE`**：一旦 prepend，类自己的 `m_tbl` 会被搬到 origin iclass 上，`RCLASS_ORIGIN(c)` 之后不再变（`internal/class.h:213`）。

## 二、类对象也是个普通对象：它的 `klass` 是单例类

`class Body; end` 建完之后：

```text
Body (T_CLASS, 160 字节槽位)
  RBasic.flags   = T_CLASS | FL_SHAREABLE | ... | shape_id(10)
  RBasic.klass ───────────────► #<Class:Body>   (T_CLASS, FL_SINGLETON, 自己的 klass 又是更上一层元类)
  object_id
  classext
    super        ─────────────► Object
    m_tbl        ─────────────► {:m => entry}
    const_tbl    ─────────────► {:CONST => ...}
    fields_obj   ─────────────► imemo_fields（@c_ivar / @@c_var）
    as.class.allocator ───────► Body.new 用的 alloc 函数
    as.singleton_class.attached_object ──► Body（在 #<Class:Body> 那份里）
```

造单例类有两条路径，差别很关键（`class.c:1300-1329`、`class.c:1338-1365`）：

```c
static VALUE
make_metaclass(VALUE klass)          // 给“类”造单例类
{
    VALUE metaclass = class_boot_boxable(Qundef, FL_TEST_RAW(klass, RCLASS_BOXABLE));
    FL_SET(metaclass, FL_SINGLETON);
    rb_singleton_class_attached(metaclass, klass);
    ...
    super = RCLASS_SUPER(klass);
    while (RB_TYPE_P(super, T_ICLASS)) super = RCLASS_SUPER(super);
    class_associate_super(metaclass, super ? ENSURE_EIGENCLASS(super) : rb_cClass, true);
    ...
}

static inline VALUE
make_singleton_class(VALUE obj)      // 给“实例”造单例类
{
    VALUE orig_class = METACLASS_OF(obj);
    VALUE klass = class_alloc0(T_CLASS, rb_cClass, ...);
    FL_SET(klass, FL_SINGLETON);
    class_associate_super(klass, orig_class, true);
    RBASIC_SET_CLASS(obj, klass);            // ← 真的改对象的 klass
    rb_singleton_class_attached(klass, obj);
    ...
}
```

- `make_metaclass` 只改 `METACLASS_OF(klass)` 这个旁路指针，**不动类对象的 `klass`**——因为类对象的 `klass` 本来就该是它的单例类；
- `make_singleton_class` 给实例造单例类时，会把 `RBASIC_SET_CLASS(obj, klass)` 写进对象头。也就是说 `extend` 之后 `CLASS_OF(o)` 真的变了。

```ruby
m = Module.new { def x = :x }
o = Object.new
o.extend(m)
p o.singleton_class.ancestors.take(3)
p o.singleton_class.instance_method(:x).owner.equal?(m)
p o.class                       # => Object  ← 但 CLASS_OF(o) 已经是 #<Class:o>
```

```text
{ancestors: [#<Class:#<Object:0x00000001009a8240>>, #<Module:0x00000001009f7a80>, Object]}
{owner: true}
Object
```

`o.class` 之所以还返回 `Object`，是因为 `rb_obj_class` 走 `class_real` 跳过 `T_ICLASS | FL_SINGLETON`（`object.c:259-291`）：

```c
VALUE
rb_obj_class(VALUE obj)
{
    VALUE cl = CLASS_OF(obj);
    if (cl) {
        cl = class_real(cl);
    }
    return cl;
}
```

这也是 `Object#is_a?`/`instance_of?` 与 `CLASS_OF` 不一致的根源：前者用“真实类”，后者是“实际接收方法查找的类”。

## 三、单例类的层次：`#<Class:Body>` 上面还有三层

```ruby
k = Body.singleton_class
4.times { print k.inspect, " -> "; k = k.superclass; puts k.inspect }
```

```text
#<Class:Body> -> #<Class:Object>
#<Class:Object> -> #<Class:BasicObject>
#<Class:BasicObject> -> Class
Class -> Module
```

而 `#<Class:Body>` 自己也是个类对象，它也有自己的 `klass`——那个元类在 Ruby 层基本不可见，因为 `Body.singleton_class.class` 走 `rb_obj_class` → `class_real`，会一路跳过 `FL_SINGLETON` 直到 `Class`。所以“元类的元类是什么”在 Ruby 里问不出准确答案，只能看 `RBasic.klass`（`_dump` 的 `"class"` 字段就是它）。

这套“类 → 单例类 → 元单例类”的结构解释了三条日常经验：

| 现象 | 原因 |
| --- | --- |
| 类方法能被“继承” | 子类的单例类 `super` 指向父类的单例类 |
| `def self.cm` 的 owner 是 `#<Class:Body>` | 方法插进的是单例类的 `m_tbl` |
| `class << self; def helper; end` 与 `def self.helper` 等价 | 两者都是往 `#<Class:Body>.m_tbl` 插一条 `me` |

## 四、实测：一个类对象在堆里长什么样

```ruby
def dump(o) = (s = +""; ObjectSpace._dump(o, s); s)
def brief(o)
  s = dump(o)
  {
    type: s[/"type":"(\w+)"/, 1], shape_id: s[/"shape_id":(\d+)/, 1],
    slot_size: s[/"slot_size":(\d+)/, 1], variation_count: s[/"variation_count":(\d+)/, 1],
    singleton: s[/"singleton":(\w+)/, 1], superclass: s[/"superclass":"(0x\h+)"/, 1],
    name: s[/"name":"([^"]+)"/, 1],
    references: s[/"references":\[([^\]]*)\]/, 1].to_s.split(",").size,
    memsize: s[/"memsize":(\d+)/, 1],
  }
end

class Body
  @c_ivar = :class_ivar
  @@c_var = :class_var
  CONST = :body_const
  def m = :m
  def self.cm = :cm
end

p Body: brief(Body)
p singleton: brief(Body.singleton_class)
```

```text
{Body:      {type: "CLASS", shape_id: "10", slot_size: "160", variation_count: "0", superclass: "0x1007000c0", name: "Body",     references: 6,   memsize: "306"}}
{singleton: {type: "CLASS", shape_id: "0",  slot_size: "160", variation_count: "1", singleton: "true", superclass: "0x100700520", name: nil,    references: 4,   memsize: "233"}}
```

要点：

- **`shape_id` 也管类**：`Body` 有 `@c_ivar`、`@@c_var` 两个字段，shape_id = 10——和“两个 ivar 的普通对象”用的是同一棵 shape 树，因为 `fields_obj` 就是 `imemo_fields`（邻篇）。
- **`references` 里 6 个指针**对应 `super`、`m_tbl`、`const_tbl`、`fields_obj`、`cc_tbl`、`callable_m_tbl` 这类“类活着就活着”的对象。
- **`memsize` 不等于槽位**：`306 = 160（槽位）+ 表 + 字符串`。空类只有 184；下面这个有 100 个方法 + 100 个常量的类到了 6416：

```ruby
class Empty; end
p empty: brief(Empty)

class Many
  100.times { |i| define_method(:"m#{i}") { i } }
  100.times { |i| const_set(:"C#{i}", i) }
  20.times { |i| instance_variable_set(:"@v#{i}", i) }
end
p many: brief(Many)
```

```text
{empty: {type: "CLASS", shape_id: "0",  slot_size: "160", variation_count: "0", superclass: "0x1007000c0", name: "Empty", references: 2,   memsize: "184"}}
{many:  {type: "CLASS", shape_id: "30", slot_size: "160", variation_count: "0", superclass: "0x1007000c0", name: "Many",  references: 203, memsize: "6416"}}
```

`references` 从 2 涨到 203，涨的几乎全是 `const_tbl` 里的常量值与每个方法项对应的 ISeq——**类的 `memsize` 本质上是它指向的那些表与 ISeq 的大小**。

- **单例类在 `_dump` 里有专门的标记**：`"singleton":true`，`superclass` 是 `#<Class:Object>` 的地址，`references` 第一个就是 `Body` 自己（`attached_object`）。

`class << Body; @meta_ivar = 1; end` 写的是**另一份** `fields_obj`：

```ruby
class << Body; @meta_ivar = 1; end
p Body.singleton_class.instance_variables   # => [:@meta_ivar]
p Body.instance_variables                   # => [:@c_ivar]
```

## 五、`super` 与 `origin_`：`m_tbl` 会被搬走

`RCLASS_SUPER` / `RCLASS_M_TBL` / `RCLASS_ORIGIN` 都是读 `classext` 的宏（`internal/class.h:204-213`）：

```c
#define RCLASS_SUPER(c)    (RCLASS_EXT_READABLE(c)->super)
#define RCLASS_M_TBL(c)    (RCLASS_EXT_READABLE(c)->m_tbl)
#define RCLASS_CONST_TBL(c) (RCLASS_EXT_READABLE(c)->const_tbl)
#define RCLASS_ORIGIN(c)   (RCLASS_EXT_READABLE(c)->origin_)
```

`prepend` 发生时，类自己的 `m_tbl` 会被“搬进”一个新造的 origin iclass，`RCLASS_ORIGIN(Body)` 从此指向它，`Body.m_tbl` 变成空表，模块的 iclass 插在中间。这就是为什么 `super` 要用 `RCLASS_ORIGIN`——否则从 prepend 进来的方法看 `super` 会绕回自己（母篇 §3.3、§4.2）。

## 六、一个类的“面积”从哪来：槽位固定，表会涨

| 类 | 槽位 | memsize | 说明 |
| --- | --- | --- | --- |
| `Empty` | 160 | 184 | 只有 classext + 一个空 `m_tbl` |
| `Body`（1 方法 / 1 常量 / 2 字段） | 160 | 306 | 每个 `id_table` 有自己的桶 |
| `Many`（100 方法 / 100 常量 / 20 字段） | 160 | 6416 | `m_tbl` 与 `const_tbl` 的桶撑大 |
| `Body.singleton_class` | 160 | 233 | 独立的 classext，`attached_object` 指回 `Body` |

结论：**槽位是常数，增长都在类扩展指向的表里**。`define_method` 100 次不会让类对象变大，只会让 `m_tbl` 变大，这让“热类常驻老年代”的成本可预测，也让 inline cache 的失效点集中在表上。

## 七、结论速记

- `RClass` = `RBasic` + `object_id`；家当在紧邻的 `rb_classext_t`。
- classext 四组字段：查找（`m_tbl`/`callable_m_tbl`/`cc_tbl`）、命名（`const_tbl`/`classpath`）、继承（`super`/`superclasses`/`subclasses`）、自己（`fields_obj`/`origin_`/union/Ractor）。
- 类对象的 `klass` = 它的单例类；实例的 `klass` 在 `extend` 之后也会变成它的单例类，但 `o.class` 会跳过。
- `prepend` 把 `m_tbl` 搬到 origin iclass，`RCLASS_ORIGIN` 从此固定。
- 类对象的槽位固定，方法/常量/字段都长在它指向的表里。

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@e83592ba14`](https://github.com/ruby/ruby/tree/e83592ba14)（ruby 4.1.0dev）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `internal/class.h` | L39-L86 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/class.h#L39-L86) |
| `internal/class.h` | L90-L97 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/class.h#L90-L97) |
| `internal/class.h` | L99-L108 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/class.h#L99-L108) |
| `internal/class.h` | L110-L113 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/class.h#L110-L113) |
| `internal/class.h` | L123-L124 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/class.h#L123-L124) |
| `internal/class.h` | L204-L213 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/class.h#L204-L213) |
| `internal/class.h` | L213 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/class.h#L213) |
| `internal/class.h` | L225 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/class.h#L225) |
| `object.c` | L259-L291 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/object.c#L259-L291) |
| `class.c` | L1300-L1329 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L1300-L1329) |
| `class.c` | L1338-L1365 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L1338-L1365) |

<!-- source-index:end -->

## 参考

- CRuby `e83592ba14`：`internal/class.h`、`class.c`、`object.c`、`shape.c`、`variable.c`、`insns.def`
- 关联：[方法存在哪、怎么找](/posts/cruby-methods-memory-model/)、[实例变量与 shape](/posts/cruby-ivar-shape-fields/)、[CRuby 的类是怎么构建出来的](/posts/cruby-class-building/)、[CRuby 的类与单例类](/posts/cruby-class-vs-singleton-class/)