---
title: "CRuby 的类与单例类：同一个 RClass，差在 FL_SINGLETON、attached_object 和谁给谁当类"
date: 2026-12-21 10:30:00 -0600
categories: [ruby, internals]
tags: [ruby, cruby, source-code, object-model, rclass, singleton-class, metaclass, method-lookup, gc]
description: >-
  普通类和单例类在 C 层是同一个 `T_CLASS` 结构、同一个 160 字节槽位，连 `rb_classext_t` 都是同一张表；
  区别集中在三点：`FL_SINGLETON` 这一位、classext 里三分 union 选了哪一格，
  以及类对象的 `RBasic.klass` 指向谁。顺着这三个点往下：
  两条构造路径（`make_metaclass` / `make_singleton_class`）、
  两条方法入口（`def m` 与 `def self.m`）、两条 super 链、`class_real` 为什么总把单例类跳掉，
  以及为什么单例类不能 `new`、不能继承、不能复制，却能把宿主对象牢牢钉在堆上。
---

> 源码：[ruby/ruby](https://github.com/ruby/ruby)，commit `e83592ba14`（`ruby 4.1.0dev`，2026-11-02），行号以该版本为准，文末有 permalink 索引。
> 术语地图：[CRuby 内部术语地图](/posts/cruby-internals-glossary/)。
> 实验：本机用该 commit 自编的 `ruby 4.1.0dev` 跑出，输出贴在对应小节。
>
> 分工（避免和已有几篇重复）：
> 类对象的字段全表与 `rb_classext_t` 布局在 [CRuby 的类对象结构](/posts/cruby-rclass-classext-singleton/)；
> 方法表 `m_tbl`、方法项与 `super` 的查找算法在 [CRuby 的方法存在哪、怎么找](/posts/cruby-methods-memory-model/)；
> `include` / `extend` / `prepend` 的祖先链在 [Ruby 的 include、extend、prepend 与方法查找链](/posts/ruby-include-extend-prepend-lookup/)；
> `RBasic` 这个堆对象公共头（`flags` + `klass`）的定义在 [术语地图 · 堆对象的前缀 RBasic](/posts/cruby-internals-glossary/#12-堆对象的前缀rbasic)；实例侧的 `RObject`、对象分配与 `object_id` 在 [CRuby 的对象结构](/posts/cruby-object-rbasic-robject/)。
> **这篇只回答一个问题**：普通类和单例类在 CRuby 里到底哪里不一样？

## TL;DR

- **它们是同一种堆对象**：都是 `T_CLASS`，都走 `RClass` + 紧邻的 `rb_classext_t`，实测槽位都是 160 字节。区别在 flags 的第 1 位 `FL_SINGLETON`（`class.c:41-47`、`include/ruby/internal/fl_type.h:352`），以及 `rb_classext_t` 里的三分 union 走了哪一格（`internal/class.h:57-70`）。
- **union 的三格是三个身份**：普通类用 `as.class`（`allocator` + `classpath`），单例类用 `as.singleton_class`（`attached_object` + `reserved`），iclass 用 `as.iclass`（`includer` + `refinement_iclasses`）。`RCLASS_SINGLETON_P` 就是 `T_CLASS && FL_SINGLETON`（`internal/class.h:511-516`），`RCLASS_ATTACHED_OBJECT` 只对单例类有意义（`internal/class.h:225`）。
- **构造分两条路**：给类对象造元类走 `make_metaclass`（super 是父类的元类，`class.c:1300-1329`）；给普通实例造单例类走 `make_singleton_class`（super 是它原来的类，并把对象的 [`RBasic.klass`](/posts/cruby-internals-glossary/#12-堆对象的前缀rbasic) 改写成新类，`class.c:1338-1365`）。类对象在定义结束时就有元类，普通实例则要等到第一次 `singleton_class` / `def o.x` / `extend` 才懒创建（`class.c:2922-2960`）。
- **`CLASS_OF` 与 `.class` 是两套答案**：`CLASS_OF(o)` 是方法查找起点，`extend` 之后确实变成 `#<Class:o>`；但 `Object#class` 走 `rb_obj_class` → `class_real`，会跳过所有 `T_ICLASS | FL_SINGLETON`（`object.c:248-291`），所以 `o.class` 仍是 `Object`，`A.singleton_class.class` 仍是 `Class`。
- **类方法住在元类的 `m_tbl`，实例方法住在类的 `m_tbl`**：`def self.x` 编译成 `definesmethod`，最终 `rb_singleton_class(obj)` 再插方法（`insns.def:839-845`、`vm_insnhelper.c:6275-6294`）；`def x` 插当前 cref 的类。两边各有自己的 `m_tbl`、`const_tbl`、`fields_obj`。
- **类方法能继承，是因为元类的 super 镜像了类的 super**：`#<Class:C> -> #<Class:P> -> #<Class:Object> -> #<Class:BasicObject> -> Class`；实例的单例类则是 `#<Class:o> -> A -> Object`。`extend` 做的事是往单例类的祖先链里插模块的 iclass（`eval.c:1939-1943`），模块的方法表本身不变。
- **单例类被三条路挡住**：不能分配实例（`Class#new` 特判 + `class_get_alloc_func` 抛错，`object.c:2206-2209`、`object.c:2293-2296`）、不能当父类（`class.c:838-849`）、不能被复制（`class.c:913-922`）。它自己也占着 `allocator` 那一格 union，所以 `RCLASS_ALLOCATOR` 直接断言非单例（`internal/class.h:641-654`）。
- **复制普通对象时 clone 与 dup 的分叉就发生在这里**：`clone` 调用 `rb_singleton_class_clone_and_attach` 把单例类复制一份并挂到副本上（`object.c:496-504`、`class.c:1180-1239`）；`dup` 直接用真实类分配，丢掉单例方法（`object.c:606-623`）。类对象的 clone/dup 则都会重建元类（`class.c:1081-1084`），所以类方法不会丢。
- **GC 把这对互指看成强引用**：对象头 `RBasic.klass` 指向单例类，单例类的 `attached_object` 又指回对象；GC 对 `FL_SINGLETON` 的类会额外标 `RCLASS_ATTACHED_OBJECT`（`gc.c:3850-3853`），compaction 时也会更新这个指针（`gc.c:5427-5429`）。所以只要单例类还活着，宿主对象就不会被回收。

<details markdown="1">
<summary>English · TL;DR</summary>

A normal class and a singleton class are the same `T_CLASS` heap object with the same 160-byte slot and the same `rb_classext_t`. What differs is one flag (`FL_SINGLETON`), which arm of the three-way `as` union in `rb_classext_t` is active, and who points at whom through `RBasic.klass`.

Classes are built by `make_metaclass`, whose metaclass superclass is the superclass's metaclass; ordinary objects get a singleton class lazily through `make_singleton_class`, whose superclass is the object's original class and which rewrites the object's [`RBasic.klass`](/posts/cruby-internals-glossary/#12-堆对象的前缀rbasic). `CLASS_OF` follows that rewritten pointer, while `Object#class` goes through `rb_obj_class` → `class_real` and skips both `T_ICLASS` and `FL_SINGLETON`.

Class methods live in the metaclass's `m_tbl`; `def self.x` compiles to `definesmethod`, which resolves `rb_singleton_class(obj)` before adding the method. Each class-like object has its own method table, constant table, and fields object. Metaclass superclass chains mirror class superclass chains, which is why class methods are inherited. `extend` inserts the module's iclass into the singleton class's ancestor chain.

A singleton class cannot allocate instances, be subclassed, or be copied; and because `attached_object` shares storage with the normal class's `allocator` slot, `RCLASS_ALLOCATOR` asserts the receiver is not a singleton. `clone` copies an object's singleton class while `dup` drops it. GC marks `attached_object` for singleton classes, so the mutual reference between an object and its singleton class keeps both alive.

</details>

## 零、先把三个名字分开：普通类、单例类、iclass

Ruby 里“类”这个词至少指三种 C 结构：

| Ruby 层的名字 | CRuby 类型 | flags | 它是什么 |
| --- | --- | --- | --- |
| 普通类 `A` | `T_CLASS` | 无 `FL_SINGLETON` | 表示一种类型，`m_tbl` 放实例方法，有 allocator 和类名 |
| 单例类 `#<Class:A>` / `#<Class:#<A:…>>` | `T_CLASS` | `FL_SINGLETON` | 只属于一个对象（`attached_object`），`m_tbl` 放这个对象专属的方法 |
| iclass（include/extend/prepend 插入的节点） | `T_ICLASS` | 无 `FL_SINGLETON` | 祖先链里的“模块代理”，共享模块的 `m_tbl`，记录 `includer` |

前两种在 C 里同型，只差一位 flag；第三种是另一个内置类型，`RCLASS_SINGLETON_P` 明确要求 `T_CLASS`，所以 `T_ICLASS` 和 `T_MODULE` 永远不会被当成单例类（`internal/class.h:511-516`、`class.c:66-72` 的注释还专门解释 `T_MODULE` 的保留位是为了让 `rb_class_real` 不会误判）。

这也解释了两个日常困惑：

1. `class << obj` 打开的是单例类，不是 iclass；`extend M` 是“先确保 `obj` 有单例类，再把 `M` 的 iclass 插进这个单例类的祖先链”；
2. `nil.singleton_class` 返回的是 `NilClass`，一个普通类，`NilClass.singleton_class?` 是 `false`（`class.c:2896-2903` 的 `special_singleton_class_of`）。`nil` / `true` / `false` 没有各自独立的单例类，它们的“单例类”就是自己的类。

```ruby
class A
  def m = :instance_m
  def self.cm = :class_cm
end

p [A.singleton_class?, A.singleton_class.singleton_class?]
p A.singleton_class.attached_object.equal?(A)
p [A.name, A.singleton_class.name]
p [A.to_s, A.singleton_class.to_s]
p(begin; A.attached_object; rescue => e; [e.class, e.message]; end)
```

```text
[false, true]
true
["A", nil]
["A", "#<Class:A>"]
[TypeError, "'A' is not a singleton class"]
```

要点：

- `A` 不是单例类，`A.singleton_class` 才是；`A.singleton_class.singleton_class?` 仍是 `true`——单例类自己也是类，也可以有单例类（元元类）。
- `attached_object` 是单例类独有的字段：`#<Class:A>` 的宿主是 `A`；普通类没有这个字段，在 Ruby 层调用 `attached_object` 会抛 `TypeError`（`class.c:2403-2421` 的 `rb_class_attached_object`）。
- 单例类没有自己的类名：`A.name` 是 `"A"`，`A.singleton_class.name` 是 `nil`；`to_s` 只是用 `attached_object` 拼出 `#<Class:A>`（`object.c:1804-1822`）。

## 一、同一套内存结构：一个 bit，一个 union 分支

先看类型定义。`RClass` 本体只有 `RBasic` 和 `object_id`，所有“类的家当”都在紧跟其后的 `rb_classext_t` 里（`internal/class.h:90-97`）：

```c
struct RClass {
    struct RBasic basic;
    VALUE object_id;
};

struct RClass_and_rb_classext_t {
    struct RClass rclass;
    rb_classext_t classext;
};
```

`rb_classext_t` 的字段列表在 [类对象结构](/posts/cruby-rclass-classext-singleton/) 已经逐项拆过；这里只盯住和单例类有关的那一段 union（`internal/class.h:57-70`）：

```c
union {
    struct {
        rb_alloc_func_t allocator;
        VALUE classpath;
    } class;
    struct {
        VALUE attached_object;
        VALUE reserved;
    } singleton_class;
    struct {
        const VALUE includer;
        VALUE refinement_iclasses;
    } iclass;
} as;
```

三格共用同一块内存，这个设计本身就是“一个 `RClass` 三种身份”的 C 语言表达：

- 普通类需要**分配器**和**类路径**；
- 单例类不需要分配器（本来就不允许实例化），它需要的是**宿主对象**；
- iclass 需要的是**从哪个类 include 进来**（`includer`）和 refinement 信息。

对应到宏：

```c
/* internal/class.h:204-225 节选 */
#define RCLASS_SUPER(c)   (RCLASS_EXT_READABLE(c)->super)
#define RCLASS_M_TBL(c)   (RCLASS_EXT_READABLE(c)->m_tbl)
#define RCLASS_CLASSPATH(c) (RCLASS_EXT_READABLE(c)->as.class.classpath)
#define RCLASS_ATTACHED_OBJECT(c) (RCLASS_EXT_PRIME(c)->as.singleton_class.attached_object)
#define RCLASS_INCLUDER(c) (RCLASS_EXT_PRIME(c)->as.iclass.includer)
```

而判断身份只需要看 flag（`internal/class.h:511-516`）：

```c
static inline bool
RCLASS_SINGLETON_P(VALUE klass)
{
    RUBY_ASSERT(RB_TYPE_P(klass, T_CLASS) || RB_TYPE_P(klass, T_MODULE) || RB_TYPE_P(klass, T_ICLASS));
    return RB_BUILTIN_TYPE(klass) == T_CLASS && FL_TEST_RAW(klass, FL_SINGLETON);
}
```

`FL_SINGLETON` 就是 `RUBY_FL_USER1`（`include/ruby/internal/fl_type.h:352`），在 `class.c:41-55` 的 T_CLASS flags 注释里正好是 bit 1。两种对象都由 `class_alloc0` 分配（`class.c:578-636`）：它按类型和 `FL_SHAREABLE` 填 flags，再清空整个 prime classext；单例类的额外步骤只是 `FL_SET(klass, FL_SINGLETON)`（`class.c:1305`、`class.c:1342`）。

因为 `allocator` 和 `attached_object` 落在 union 的同一偏移，所以对单例类读 `allocator` 会读到宿主对象指针——这就是 `RCLASS_ALLOCATOR` / `RCLASS_SET_ALLOCATOR` 要 `RUBY_ASSERT(!RCLASS_SINGLETON_P(klass))` 的原因（`internal/class.h:641-655`）。同理，`classpath` 和 `attached_object` 也重叠，所以单例类不能走 `RCLASS_CLASSPATH`，命名逻辑要单独分支：

```c
/* class.c:654-661 */
static VALUE
class_owner_name(VALUE klass)
{
    if (!RCLASS_SINGLETON_P(klass)) return rb_class_path(klass);

    VALUE obj = RCLASS_ATTACHED_OBJECT(klass);
    return (RB_TYPE_P(obj, T_CLASS) || RB_TYPE_P(obj, T_MODULE)) ? rb_class_path(obj) : rb_any_to_s(obj);
}
```

实测堆上的形态——两者的 `type` 都是 `"CLASS"`，`slot_size` 都是 160，唯一显眼的标记是单例类多了 `"singleton":true`，少了 `name`：

```ruby
require 'objspace'

class A
  @c_ivar = :iv
  CONST = :const
  def m = :m
  def self.cm = :cm
end

puts ObjectSpace.dump(A)
puts ObjectSpace.dump(A.singleton_class)
```

```text
{"address":"0x7fceb788a080", "type":"CLASS", "shape_id":9, "slot_size":160, "class":"0x7fceb788a120", "variation_count":0, "superclass":"0x7fceb78200e0", "name":"A", "references":["0x7fceb78200e0", "0x7fceb79000a0", "0x7fceb7838f00", "0x7fceb78b1888", "0x7fceb78bfb90"], "memsize":306, "flags":{"wb_protected":true, "age":0, "shareable":true}}
{"address":"0x7fceb788a120", "type":"CLASS", "shape_id":0, "slot_size":160, "class":"0x7fceb788a1c0", "variation_count":1, "superclass":"0x7fceb7820540", "real_class_name":"Class", "singleton":true, "references":["0x7fceb788a080", "0x7fceb7820540", "0x7fceb79000c8", "0x7fceb7819c40"], "memsize":233, "flags":{"wb_protected":true, "age":0, "shareable":true}}
```

三个细节对上了源码：

- `A` 的 `"class"` 地址 `0x…a120` 正好是 `A.singleton_class` 的地址——类对象的 `RBasic.klass` 就是它的元类；
- `A.singleton_class` 的 `"references"` 第一个地址 `0x…a080` 是 `A` 自己，对应 `attached_object`；
- dump 里的 `"singleton":true` 由 `rb_class_singleton_p(obj)` 加上（`ext/objspace/objspace_dump.c:587-588`）。

## 二、两条构造路径：类在定义时配好元类，实例懒创建

`rb_classext_t` 一样、flag 一样，差别在**谁在什么时候、用什么 super 造出这个单例类**。`class.c` 里并排两个构造函数，正好代表了类对象和普通实例这两条路径。

### 2.1 `make_metaclass`：给类对象造元类

`make_metaclass` 定义在 `class.c:1300-1329`，核心是：

```c
/* class.c:1310-1322 节选 */
if (META_CLASS_OF_CLASS_CLASS_P(klass)) {
    SET_METACLASS_OF(klass, metaclass);
    SET_METACLASS_OF(metaclass, metaclass);
}
else {
    VALUE tmp = METACLASS_OF(klass);
    SET_METACLASS_OF(klass, metaclass);
    SET_METACLASS_OF(metaclass, ENSURE_EIGENCLASS(tmp));
}

super = RCLASS_SUPER(klass);
while (RB_TYPE_P(super, T_ICLASS)) super = RCLASS_SUPER(super);
class_associate_super(metaclass, super ? ENSURE_EIGENCLASS(super) : rb_cClass, true);
```

四个动作：

1. 造一个 `T_CLASS` 并打上 `FL_SINGLETON`、把 `attached_object` 指向 `klass`（`class.c:1303-1308`）；
2. 把 `klass` 的 `RBasic.klass` 改成这个元类——注意 `METACLASS_OF(k)` 宏就是 `RBASIC(k)->klass`（`class.c:84-85`），`SET_METACLASS_OF` 就是 `RBASIC_SET_CLASS`，所以类对象的 `klass` 真的被写了；
3. 元类自己的 `klass` 指向“原来 `klass` 的类”的元类（`ENSURE_EIGENCLASS(tmp)`）；对 `Class` 自己则是自指（`META_CLASS_OF_CLASS_CLASS_P`）；
4. 元类的 super 指向**父类的元类**：先跳过 `T_ICLASS`，再 `ENSURE_EIGENCLASS(super)`；如果父类为空（`BasicObject`），super 取 `rb_cClass`。

这条路径不懒：`rb_define_class_id` 建完类就调用 `rb_make_metaclass`（`class.c:1509-1517`），`Class.new` 在 `rb_class_s_new` 里也调用一次（`object.c:2218-2227`）。所以 Ruby 里能看到的每个类对象，基本在定义完成时就已经“属于”自己的元类了。

> 小坑：在 `make_metaclass` 之前，`rb_class_boot` 只是把新建的类对象的 `RBasic.klass` 暂时设成 `rb_cClass`（`class_alloc0(T_CLASS, rb_cClass, …)`）；`rb_make_metaclass` 会把它改写成元类。不要把中间态和最终态混在一起看。

### 2.2 `make_singleton_class`：给普通对象造单例类

普通对象一开始 `RBasic.klass` 就是它的类，没有专门的“元类”；直到某个操作需要单例类，`singleton_class_of` 才检查并调用 `rb_make_metaclass`（`class.c:2922-2960`）：

```c
/* class.c:2956-2960 节选 */
klass = METACLASS_OF(obj);
if (!(RCLASS_SINGLETON_P(klass) &&
    RCLASS_ATTACHED_OBJECT(klass) == obj)) {
    klass = rb_make_metaclass(obj, klass);
}
```

`rb_make_metaclass` 根据 `BUILTIN_TYPE(obj)` 分派（`class.c:1498-1506`）：是 `T_CLASS` 就走 `make_metaclass`，否则走 `make_singleton_class`。后者的关键代码（`class.c:1338-1364`）：

```c
/* class.c:1340-1363 节选 */
VALUE orig_class = METACLASS_OF(obj);
VALUE klass = class_alloc0(T_CLASS, rb_cClass, FL_TEST_RAW(orig_class, RCLASS_BOXABLE));
FL_SET(klass, FL_SINGLETON);
...
class_associate_super(klass, orig_class, true);
...
RBASIC_SET_CLASS(obj, klass);
rb_singleton_class_attached(klass, obj);
...
SET_METACLASS_OF(klass, METACLASS_OF(rb_class_real(orig_class)));
```

和 `make_metaclass` 对照，差别一目了然：

| | `make_metaclass(klass)` | `make_singleton_class(obj)` |
| --- | --- | --- |
| 宿主 | 一个 `T_CLASS` 对象 | 任意非立即值、非 `T_CLASS` 对象（含 `T_MODULE`） |
| super | 父类的元类（跳过 iclass） | 宿主原来的类 `orig_class` |
| 是否改写宿主的 `klass` | 是，`klass.klass = metaclass` | 是，`RBASIC_SET_CLASS(obj, klass)` |
| 新单例类自己的 `klass` | 元类的元类，或 `Class` 自指 | `orig_class` 真实类的元类 |
| 时机 | 类定义时（`rb_define_class_id` / `Class.new`） | 懒创建（第一次需要时） |

`RBASIC_SET_CLASS(obj, klass)` 是普通对象和类对象最直观的差别之一：一旦给普通对象创建单例类，它的对象头 `klass` 就真的变了，方法查找也从这一刻起从单例类开始。看 dump 里 `"class"` 地址的变化（`memsize` 32 不变）：

```ruby
require 'objspace'
o = Object.new
puts ObjectSpace.dump(o)
o.define_singleton_method(:x) { :x }
puts ObjectSpace.dump(o)
```

```text
{"address":"0x7fceb7838fa0", "type":"OBJECT", ..., "class":"0x7fceb78200e0", ..., "memsize":32, ...}
{"address":"0x7fceb7838fa0", "type":"OBJECT", ..., "class":"0x7fceb788a260", ..., "memsize":32, ...}
```

对象自身一个字节没多，只是 `"class"` 指向的新单例类的地址变了。

### 2.3 元类自己也有单例类：`ensure_eigenclass`

`Object#singleton_class` 走 `rb_singleton_class(obj)` → `singleton_class_of(obj, true)`（`class.c:3018-3022`）。这个 `true` 是 `ensure_eigenclass`：当 `obj` 是类时，拿到它的单例类之后，还要确保**这个单例类自己也属于它自己的单例类**（`class.c:2966-2969`）：

```c
if (ensure_eigenclass && RB_TYPE_P(obj, T_CLASS)) {
    /* ensures an exposed class belongs to its own eigenclass */
    (void)ENSURE_EIGENCLASS(klass);
}
```

所以每当你对类对象调用一次 `singleton_class`，元类链就往上再长一层：

```ruby
class A; end
p A.singleton_class
p A.singleton_class.singleton_class
p A.singleton_class.singleton_class.singleton_class
```

```text
#<Class:A>
#<Class:#<Class:A>>
#<Class:#<Class:#<Class:A>>>
```

这也解释了为什么不能靠 `.class` 穷尽元类：`A.singleton_class.class` 永远是 `Class`，`class_real` 会一路跳过所有 `FL_SINGLETON`。要看真正的结构只能看 `RBasic.klass`（或者 dump 里的 `"class"`）。

### 2.4 立即值与特殊常量：不是所有对象都有单例类

`singleton_class_of` 开头的 `switch` 把所有特殊情况都拦下来了（`class.c:2926-2948`）：

```ruby
p [nil, true, false].map(&:singleton_class)
p [nil, true, false].map { |v| v.singleton_class.singleton_class? }
[1, 1.5, :sym].each do |v|
  p(begin; v.singleton_class; rescue => e; [e.class, e.message]; end)
end
```

```text
[NilClass, TrueClass, FalseClass]
[false, false, false]
[TypeError, "can't define singleton"]
[TypeError, "can't define singleton"]
[TypeError, "can't define singleton"]
```

- `nil`、`true`、`false` 走 `special_singleton_class_of` 返回 `NilClass` / `TrueClass` / `FalseClass`，它们是普通类，没有 `FL_SINGLETON`；
- `Integer`、`Float`、`Symbol` 直接抛 `TypeError: can't define singleton`；
- `String` 还要额外检查：chilled string 先 mutate，fstring（`RSTRING_FSTR`）同样抛 `can't define singleton`（`class.c:2941-2947`）。

这也埋着一个陷阱：`nil.define_singleton_method(:foo) { 1 }` 会成功，因为 `singleton_class_of(nil)` 返回的是 `NilClass`，实际改的是 `NilClass` 的方法表。别在立即值上这么干。

## 三、`klass` 指针与 `.class`：为什么 `A.class` 永远是 `Class`

理解单例类最容易绕晕的地方，是把两个问题混成一个：

1. **方法查找从哪开始？** → `CLASS_OF(obj)`，也就是 `RBasic.klass`；
2. **Ruby 的 `.class` / `instance_of?` 认为它是什么类？** → `rb_obj_class(obj)`，要经过 `class_real`。

`class_real` 的逻辑很短（`object.c:248-291`）：

```c
static inline VALUE
fake_class_p(VALUE klass)
{
    ...
    return FL_TEST_RAW(klass, T_ICLASS | FL_SINGLETON);
}

static inline VALUE
class_real(VALUE cl)
{
    while (RB_UNLIKELY(fake_class_p(cl))) {
        cl = RCLASSEXT_SUPER(RCLASS_EXT_PRIME(cl));
    }
    return cl;
}

VALUE
rb_obj_class(VALUE obj)
{
    VALUE cl = CLASS_OF(obj);
    if (cl) cl = class_real(cl);
    return cl;
}
```

注意它不是看 `klass` 指针跳，而是沿 `super` 链一直爬到第一个“非 iclass、非单例类”的节点。这就是为什么：

- `o` 有单例类之后 `CLASS_OF(o)` 是 `#<Class:o>`，但 `o.class` 沿 `super` 爬回 `Object`；
- `A` 的 `RBasic.klass` 是 `#<Class:A>`，但 `A.class` 从 `#<Class:A>` 沿元类 super 链爬到 `Class`；
- `A.singleton_class.class` 也从元元类一路爬回 `Class`。

对比 `is_a?` / `kind_of?`：它直接用 `CLASS_OF(obj)` 走祖先链（`object.c:964-1001`），所以会把单例类和 iclass 都算进去；`instance_of?` 则用 `rb_obj_class`（`object.c:908-913`），于是忽略单例类。实测：

```ruby
class A; end
o = Object.new
p [A.class, A.singleton_class.class, o.class]

module M; def mm = :mm; end
o.extend(M)
p [o.class, o.singleton_class.class, o.singleton_class.ancestors.take(3)]
p [o.instance_of?(Object), o.is_a?(M), A.instance_of?(Class)]
```

```text
[Class, Class, Object]
[Object, Class, [#<Class:#<Object:0x00007f3c01238420>>, M, Object]]
[true, true, true]
```

另外，`A.methods(false)` 之所以列出的是类方法，也是因为 `rb_obj_methods` 把 `CLASS_OF(obj)` 当查找起点（`class.c:2700-2709`）：对 `A` 来说 `CLASS_OF(A)` 就是 `#<Class:A>`，它的 `m_tbl` 里装的正是类方法；而 `A.instance_methods(false)` 查的是 `A` 自己的 `m_tbl`。

## 四、两张方法表：`def m` 与 `def self.m` 各自落在哪

普通类和它的单例类各有自己的 `m_tbl`、`const_tbl`、`fields_obj`。它们不会混：

```ruby
class A
  def m = :instance_m
  def self.cm = :class_cm
end

p [A.instance_methods(false), A.singleton_methods(false)]
p [A.instance_method(:m).owner, A.method(:cm).owner]
p [A.new.respond_to?(:cm), A.respond_to?(:m)]
```

```text
[[:m], [:cm]]
[A, #<Class:A>]
[false, false]
```

`def m` 的 owner 是 `A`，`def self.cm` 的 owner 是 `#<Class:A>`；实例拿不到类方法，类对象也拿不到实例方法——因为两次方法查找的起点分别是 `CLASS_OF(instance)`（`A`）和 `CLASS_OF(A)`（`#<Class:A>`）。

### 4.1 各种写法分别把方法插进哪张表

| 写法 | 落到哪个类的 `m_tbl` | 源码路径 |
| --- | --- | --- |
| `class D; def m; end; end` | `D` | 当前 cref 的类（`vm_insnhelper.c:6285-6287`） |
| `def self.m; end` / `def D.m; end` | `#<Class:D>` | 编译为 `definesmethod`（`compile.c:11697-11705`），执行 `vm_define_method(..., TRUE)`（`insns.def:839-845`），内部 `rb_singleton_class(obj)`（`vm_insnhelper.c:6275-6294`） |
| `class << self; def m; end; end` | `#<Class:D>` | `class <<` 把当前默认定义类切到单例类，随后走非 singleton 的 `CREF_CLASS_FOR_DEFINITION`（`vm_insnhelper.c:6285-6287`） |
| `D.define_singleton_method(:m) {}` | `#<Class:D>` | `rb_obj_define_method` 先 `rb_singleton_class(obj)`（`proc.c:3278-3285`） |
| `obj.instance_eval { def m; end }` | `#<Class:obj>` | 块内 `self` 与默认定义类变为单例类 |
| `obj.extend(M)` | 模块 `M` 的 iclass 插入 `#<Class:obj>` 的祖先链 | `rb_extend_object` → `rb_include_module(rb_singleton_class(obj), module)`（`eval.c:1939-1943`） |
| `extend self`（在模块 `N` 内） | 同上，把 `N` 的 iclass 插进 `#<Class:N>` 的祖先链 | `Object#extend` → `rb_obj_extend`（`eval.c:2004-2024`） |
| `module_function :m` | `N` 的实例方法设为 private，同时把同一方法项插进 `#<Class:N>` 的 `m_tbl` | `vm_method.c:3559-3580` |

实测各种写法：

```ruby
class D
  def self.via_self = :a
  class << self
    def via_class_self = :b
  end
end
def D.via_explicit = :c
D.define_singleton_method(:via_define) { :d }
D.instance_eval { def via_instance_eval = :e }

module N
  def via_extend_self = :f
  extend self
  def via_module_function = :g
  module_function :via_module_function
end

p D.singleton_methods(false).sort
p D.instance_methods(false)
p D.singleton_methods(false).sort.all? { |n| D.method(n).owner == D.singleton_class }
p [N.singleton_methods(false), N.singleton_methods.sort]
p [N.instance_methods(false), N.private_instance_methods(false)]
p [N.method(:via_extend_self).owner, N.method(:via_module_function).owner]
```

```text
[:via_class_self, :via_define, :via_explicit, :via_instance_eval, :via_self]
[]
true
[[:via_module_function], [:via_extend_self, :via_module_function]]
[[:via_extend_self], [:via_module_function]]
[N, #<Class:N>]
```

解释两个容易误解的点：

- `extend self` 没有把方法“复制”进 `#<Class:N>.m_tbl`；它只是把 `N` 自己作为模块 include 进 `#<Class:N>` 的祖先链。所以 `N.method(:via_extend_self).owner` 是 `N`，不是 `#<Class:N>`；`N.singleton_methods`（默认递归）把它列出来，但 `N.singleton_methods(false)` 不列——`false` 只看单例类自己的 origin 表，不递归到 iclass（`class.c:2796-2811`）。
- `module_function :via_module_function` 不同：它真的把同一个 method entry 再设置到 `rb_singleton_class(module)`（`vm_method.c:3580`），所以 owner 是 `#<Class:N>`，且实例方法副本变成 private（`instance_methods(false)` 里看不到，`private_instance_methods(false)` 里能看到）。

### 4.2 常量、类实例变量也各放各的

`rb_classext_t` 里 `const_tbl`、`fields_obj` 也是每个类对象独立的；单例类有自己的一份。因此在 `class << self` 里写常量或 `@ivar`，落在单例类上，不在宿主类上：

```ruby
class A
  @on_class = :c
  class << self
    @on_singleton = :s
    Z = :z
  end
end

p [A.instance_variables, A.singleton_class.instance_variables]
p [A.const_defined?(:Z, false), A.singleton_class.const_defined?(:Z, false)]
```

```text
[[:@on_class], [:@on_singleton]]
[false, true]
```

## 五、两条 super 链：类方法为什么能继承

### 5.1 类对象的元类链镜像类本身的继承链

`make_metaclass` 里给元类选 super 的逻辑是（`class.c:1320-1322`）：

```c
super = RCLASS_SUPER(klass);
while (RB_TYPE_P(super, T_ICLASS)) super = RCLASS_SUPER(super);
class_associate_super(metaclass, super ? ENSURE_EIGENCLASS(super) : rb_cClass, true);
```

父类是 `P` 时，`C.singleton_class` 的 super 就是 `P.singleton_class`；`BasicObject` 没有父类，所以 `#<Class:BasicObject>` 的 super 落到 `Class`。于是一条完整的元类链是：

```ruby
class A; end
k = A.singleton_class
4.times do
  puts "#{k.inspect} -> #{k.superclass.inspect}"
  k = k.superclass
end
```

```text
#<Class:A> -> #<Class:Object>
#<Class:Object> -> #<Class:BasicObject>
#<Class:BasicObject> -> Class
Class -> Module
```

为什么类方法能“继承”？因为 `B < A` 时 `B.singleton_class` 的 super 是 `A.singleton_class`，方法查找从 `B.singleton_class` 往上走就找到了 `A.singleton_class` 里的 `def self.cm`：

```ruby
class P
  def self.pm = :pm
end
module M; def from_m = :m; end
class C < P
  extend M
end

p C.singleton_class.superclass.equal?(P.singleton_class)
p [C.respond_to?(:pm), C.method(:pm).owner]
p C.singleton_class.ancestors.take(6)
```

```text
true
[true, #<Class:P>]
[#<Class:C>, M, #<Class:P>, #<Class:Object>, #<Class:BasicObject>, Class]
```

注意 `C.singleton_class.ancestors` 里 `M` 出现在 `#<Class:C>` 和 `#<Class:P>` 之间：`C` 里 `extend M` 把 `M` 的 iclass 插进了 `C` 的单例类祖先链，所以 `C` 以及 `C` 的子类都能调用 `from_m`。`C.singleton_methods`（默认递归）会包含 `[:from_m, :pm]`，而 `C.singleton_methods(false)` 是 `[]`——它们都不在 `#<Class:C>` 自己的 `m_tbl` 里。

### 5.2 普通实例的单例类 super 是它原来的类

`make_singleton_class` 用 `class_associate_super(klass, orig_class, true)`（`class.c:1353`），所以 `o.singleton_class` 的 super 是 `o` 创建时的类；`extend M` 再往这条链上插 iclass：

```ruby
o = Object.new
sc = o.singleton_class
o.extend(M)
p sc.ancestors.take(3)
p [sc.superclass, o.class, o.is_a?(M), o.method(:from_m).owner]
```

```text
[#<Class:#<Object:0x00007f9ee0638720>>, M, Object]
[Object, Object, true, M]
```

这里 `sc.superclass` 返回 `Object` 而不是 `M`，因为 `Module#superclass` 读的是预先铺平的 `RCLASS_SUPERCLASSES`，那份数组只记 `T_CLASS -> T_CLASS` 的继承关系，跳过模块（`object.c:2400-2420`）；要看包含模块的完整链得用 `ancestors`。

## 六、单例类被挡住的几条路

### 6.1 不能实例化

`Class#new` 在 `rb_class_s_new` 里直接检查 self（`object.c:2206-2209`）：

```c
// #<Class:Class> is an ancestor of every metaclass, so this also receives Foo.singleton_class.new
if (self != rb_cClass) {
    rb_raise(rb_eTypeError, "can't create instance of singleton class");
}
```

`Class#allocate` 也会在 `class_get_alloc_func` 里检查 `RCLASS_SINGLETON_P(klass)`（`object.c:2293-2296`）：

```c
if (RCLASS_SINGLETON_P(klass)) {
    rb_raise(rb_eTypeError, "can't create instance of singleton class");
}
```

更底层地，`RCLASS_ALLOCATOR` / `RCLASS_SET_ALLOCATOR` 都断言 receiver 不是单例类（`internal/class.h:641-655`），因为 union 里 `allocator` 的位置被 `attached_object` 占了。

### 6.2 不能当父类

`rb_check_inheritable` 检查 super 不能是单例类（`class.c:838-849`）：

```c
if (RCLASS_SINGLETON_P(super)) {
    rb_raise(rb_eTypeError, "can't make subclass of singleton class");
}
```

### 6.3 单例类自己不能被复制

`class_init_copy_check` 对 `orig` 是单例类的情况直接抛错（`class.c:913-922`）；`Module#clone` / `Module#dup` 都会走 `rb_mod_init_copy`，先撞上这道检查：

```ruby
class A; def self.cm = :cm; end
a = A.new
def a.only_me = :only

def try
  yield
rescue => e
  [e.class, e.message]
end

p try { A.singleton_class.allocate }
p try { A.singleton_class.new }
p try { Class.new(A.singleton_class) }
p try { A.singleton_class.clone }
p try { A.singleton_class.dup }
```

```text
[TypeError, "can't create instance of singleton class"]
[TypeError, "can't create instance of singleton class"]
[TypeError, "can't make subclass of singleton class"]
[TypeError, "can't copy singleton class"]
[TypeError, "can't copy singleton class"]
```

### 6.4 但普通对象的 `clone` / `dup` 差别就在单例类

- `clone` 会复制对象已有的单例类：`rb_obj_clone_setup` 先 `rb_singleton_class_clone_and_attach(obj, clone)`，再把副本的 `RBasic.klass` 设成新单例类（`object.c:496-504`）；克隆函数在 `class.c:1180-1239`，会复制 `m_tbl`、常量表、字段并把 `attached_object` 改挂到副本上；
- `dup` 不走这条路：它用 `rb_obj_class(obj)`（真实类）分配，再 `init_copy`，不会复制单例类（`object.c:606-623`）。

所以单例方法在 `clone` 上保留，在 `dup` 上消失：

```ruby
b = a.clone
c = a.dup
p [b.singleton_methods(false), b.singleton_class.attached_object.equal?(b)]
p [c.singleton_methods(false), c.singleton_class.attached_object.equal?(c)]
```

```text
[[:only_me], true]
[[], true]
```

类对象的 `clone` / `dup` 则特殊一点：`rb_mod_init_copy` 发现克隆体的 `CLASS_OF(clone)` 不是单例类时，会调用 `rb_singleton_class_clone(orig)` 把原类的元类也复制一份并挂到克隆类上（`class.c:1081-1084`），所以 `A.clone` 和 `A.dup` 都还能响应类方法 `cm`：

```ruby
p [A.clone.singleton_methods(false), A.dup.singleton_methods(false)]
```

```text
[[:cm], [:cm]]
```

## 七、GC 与 freeze：互指的一对与一起冻结

### 7.1 单例类钉住宿主对象

对象头 `RBasic.klass` 指向单例类；单例类的 `as.singleton_class.attached_object` 又指回对象，这是一对**互相引用**的强引用。GC 标记对象时会先标 `RBASIC(obj)->klass`（`gc.c:3847`），遇到 `T_CLASS` 且 `FL_SINGLETON` 时，再把 `attached_object` 也标上（`gc.c:3850-3853`）；compaction 搬动对象时也会同步更新 `attached_object`（`gc.c:5427-5429`）。

```ruby
o = Object.new
sc = o.singleton_class
oid = o.object_id
o = nil
GC.start
p [sc.attached_object.class, sc.attached_object.object_id == oid]
```

```text
[Object, true]
```

把 `o` 的局部变量置空也不够，因为 `sc`（单例类）还在，它的 `attached_object` 会把 `o` 标回来。反过来，宿主对象活着时通过 `RBasic.klass` 也一直引用着单例类；这对对象要死一起死。

### 7.2 冻结对象会连同单例类一起冻结

`singleton_class_of` 里如果发现宿主已经被冻结，会把刚拿到/创建的单例类也冻结（`class.c:2961-2964`）；`rb_freeze_singleton_class` 还会沿着 `RBasic.klass` 把整条单例类链都冻结（`class.c:2982-2995`），由 `variable.c:2121-2123` 在 `rb_obj_freeze_inline` 的路径上触发。实测：

```ruby
o = Object.new
def o.x = :x
o.freeze
p [o.frozen?, o.singleton_class.frozen?]
```

```text
[true, true]
```

## 八、总表与结论速记

| 维度 | 普通类（如 `A`） | 单例类（如 `#<Class:A>`、`#<Class:o>`） |
| --- | --- | --- |
| 内置类型 | `T_CLASS` | `T_CLASS`，同一 `RClass` + `rb_classext_t`，槽位同为 160B |
| 身份 flag | 无 `FL_SINGLETON` | `FL_SINGLETON`（bit 1） |
| `classext.as` | `as.class.allocator` + `as.class.classpath` | `as.singleton_class.attached_object` + `reserved` |
| 宿主 | 无；代表一个类型 | 唯一宿主：`attached_object` |
| 构造 | `rb_class_boot` + `rb_make_metaclass`（定义时） | `make_metaclass`（给类）/ `make_singleton_class`（给实例，懒创建） |
| `super` | 父类（跳过 iclass） | 类的元类：父类的元类；实例：原来的类 |
| 自己的 `RBasic.klass` | 指向自己的元类 | 指向元元类 / 真实类的元类；`class_real` 会跳过 |
| `m_tbl` | 实例方法 | 类方法 / 单例方法；`extend` 的模块经 iclass 进入祖先链 |
| 命名 | `name` 为类名，`to_s` 为类名 | `name` 为 `nil`，`to_s` 为 `#<Class:…>` |
| `obj.class` | `Class`（经 `class_real`） | `Class`（`class_real` 跳过所有单例类） |
| `new` / `allocate` | 正常分配（除非 `allocator` 未定义） | `TypeError: can't create instance of singleton class` |
| 继承 | 可以，除非 `Class` / `BasicObject` 等 | `TypeError: can't make subclass of singleton class` |
| 复制自身 | 可以；clone/dup 会复制元类 | `TypeError: can't copy singleton class` |
| 复制宿主对象 | 不适用 | 宿主 `clone` 复制单例类；宿主 `dup` 丢掉它 |
| GC | 通过常量/引用存活 | `attached_object` 强引用宿主；宿主 `klass` 强引用单例类 |
| 立即值 | — | `nil/true/false` 返回各自的普通类；`Integer/Float/Symbol` 抛 `TypeError` |

**结论速记**：

- 普通类和单例类在 CRuby 里是同一个 `T_CLASS` + `RClass` + `rb_classext_t`，差在 `FL_SINGLETON` 这一位和 `as` union 选了哪一格；
- 类对象的 `RBasic.klass` 是它的元类，所以 `def self.x` 落在元类的 `m_tbl`；普通实例的 `RBasic.klass` 平时是真实类，直到需要单例类时才被 `make_singleton_class` 改写；
- `CLASS_OF` / `class_real` 是两套答案：前者决定方法查找起点，后者让 `.class` 和 `instance_of?` 跳过单例类与 iclass；
- 元类的 super 是父类的元类，因此类方法继承；实例单例类的 super 是原来的类，`extend` 只是往这条链上插模块 iclass；
- 单例类不能 `new`、不能继承、不能复制自身，因为它占着 `allocator` 那一格 union，且 `FL_SINGLETON` 是它的身份；
- GC 把对象与单例类看作互指的强引用，单例类活着就能钉住宿主对象；冻结对象时也会把单例类链一起冻结。

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@e83592ba14`](https://github.com/ruby/ruby/tree/e83592ba14)。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `class.c` | L41-L47 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L41-L47) |
| `class.c` | L41-L55 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L41-L55) |
| `class.c` | L66-L72 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L66-L72) |
| `class.c` | L84-L85 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L84-L85) |
| `class.c` | L578-L636 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L578-L636) |
| `class.c` | L838-L849 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L838-L849) |
| `class.c` | L913-L922 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L913-L922) |
| `class.c` | L1081-L1084 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L1081-L1084) |
| `class.c` | L1180-L1239 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L1180-L1239) |
| `class.c` | L1300-L1329 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L1300-L1329) |
| `class.c` | L1303-L1308 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L1303-L1308) |
| `class.c` | L1305 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L1305) |
| `class.c` | L1320-L1322 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L1320-L1322) |
| `class.c` | L1338-L1364 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L1338-L1364) |
| `class.c` | L1338-L1365 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L1338-L1365) |
| `class.c` | L1342 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L1342) |
| `class.c` | L1353 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L1353) |
| `class.c` | L1498-L1506 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L1498-L1506) |
| `class.c` | L1509-L1517 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L1509-L1517) |
| `class.c` | L2403-L2421 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L2403-L2421) |
| `class.c` | L2700-L2709 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L2700-L2709) |
| `class.c` | L2796-L2811 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L2796-L2811) |
| `class.c` | L2896-L2903 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L2896-L2903) |
| `class.c` | L2922-L2960 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L2922-L2960) |
| `class.c` | L2926-L2948 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L2926-L2948) |
| `class.c` | L2941-L2947 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L2941-L2947) |
| `class.c` | L2961-L2964 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L2961-L2964) |
| `class.c` | L2966-L2969 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L2966-L2969) |
| `class.c` | L2982-L2995 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L2982-L2995) |
| `class.c` | L3018-L3022 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L3018-L3022) |
| `include/ruby/internal/fl_type.h` | L352 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/fl_type.h#L352) |
| `internal/class.h` | L57-L70 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/class.h#L57-L70) |
| `internal/class.h` | L90-L97 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/class.h#L90-L97) |
| `internal/class.h` | L225 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/class.h#L225) |
| `internal/class.h` | L511-L516 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/class.h#L511-L516) |
| `internal/class.h` | L641-L654 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/class.h#L641-L654) |
| `internal/class.h` | L641-L655 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/class.h#L641-L655) |
| `object.c` | L248-L291 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/object.c#L248-L291) |
| `object.c` | L496-L504 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/object.c#L496-L504) |
| `object.c` | L606-L623 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/object.c#L606-L623) |
| `object.c` | L908-L913 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/object.c#L908-L913) |
| `object.c` | L964-L1001 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/object.c#L964-L1001) |
| `object.c` | L1804-L1822 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/object.c#L1804-L1822) |
| `object.c` | L2206-L2209 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/object.c#L2206-L2209) |
| `object.c` | L2218-L2227 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/object.c#L2218-L2227) |
| `object.c` | L2293-L2296 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/object.c#L2293-L2296) |
| `object.c` | L2400-L2420 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/object.c#L2400-L2420) |
| `insns.def` | L839-L845 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/insns.def#L839-L845) |
| `vm_insnhelper.c` | L6275-L6294 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_insnhelper.c#L6275-L6294) |
| `vm_insnhelper.c` | L6285-L6287 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_insnhelper.c#L6285-L6287) |
| `eval.c` | L1939-L1943 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/eval.c#L1939-L1943) |
| `eval.c` | L2004-L2024 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/eval.c#L2004-L2024) |
| `gc.c` | L3847 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc.c#L3847) |
| `gc.c` | L3850-L3853 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc.c#L3850-L3853) |
| `gc.c` | L5427-L5429 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc.c#L5427-L5429) |
| `ext/objspace/objspace_dump.c` | L587-L588 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/ext/objspace/objspace_dump.c#L587-L588) |
| `compile.c` | L11697-L11705 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/compile.c#L11697-L11705) |
| `proc.c` | L3278-L3285 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/proc.c#L3278-L3285) |
| `vm_method.c` | L3559-L3580 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_method.c#L3559-L3580) |
| `vm_method.c` | L3580 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_method.c#L3580) |
| `variable.c` | L2121-L2123 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/variable.c#L2121-L2123) |

<!-- source-index:end -->

## 参考

- CRuby `e83592ba14`：`class.c`、`internal/class.h`、`object.c`、`gc.c`、`eval.c`、`proc.c`、`vm_method.c`、`vm_insnhelper.c`、`insns.def`、`compile.c`、`variable.c`、`ext/objspace/objspace_dump.c`
- 关联：[类对象结构：RClass、rb_classext_t 与单例类](/posts/cruby-rclass-classext-singleton/)、[CRuby 的方法存在哪、怎么找](/posts/cruby-methods-memory-model/)、[Ruby 的 include、extend、prepend 与方法查找链](/posts/ruby-include-extend-prepend-lookup/)
