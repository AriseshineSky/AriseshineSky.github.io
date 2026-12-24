---
title: "Object Shapes 提案（Feature #18776）：一棵全局 shape 树、inline cache 与 16→32 位的取舍"
date: 2026-12-21 12:25:00 -0600
categories: [ruby, internals]
tags: [ruby, cruby, object-shapes, shape, feature-18776, inline-cache, yjit, object-model]
description: >-
  这是 shape 系列的「设计前传」：2022 年 Jemma Issroff、Aaron Patterson、Eileen Uchitelle 在
  Feature #18776 里提出的 Object Shapes 原始设计。从「每个对象一个 shape、每次赋 ivar 走树的一次转移」讲起，
  到 inline cache 只比 shape ID、跨类共享 shape 的命中、frozen/embedded 编码进 shape，
  再到 16 位 65,536 上限的争论、shape GC 与最终落地的 32 位方案。
---

> 素材：[Feature #18776: Object Shapes](https://bugs.ruby-lang.org/issues/18776)（Jemma Issroff 提出，与 Aaron Patterson、Eileen Uchitelle 合作；2022 年开的 issue，含 #note-1 至 #note-27 的实现更新与评审讨论）。
> 合入提交：[`9ddfd2ca004d1952be79cf1b84c52c79a55978f4`](https://github.com/ruby/ruby/commit/9ddfd2ca004d1952be79cf1b84c52c79a55978f4)（Ruby 3.2 周期）。
> 站内相关（实现侧）：[实例变量存在哪：shape、内联字段与 imemo_fields](/posts/cruby-ivar-shape-fields/)、
> [CRuby shape 系统的边界](/posts/cruby-shape-system/)、[CRuby 内部术语地图](/posts/cruby-internals-glossary/)。
> 源码导读地图：文末 [§九](#九cruby-shape-源码导读地图) 把这篇的每个概念落到现代 CRuby 的文件与行号上。

现有两篇 shape 笔记讲的是「现代 CRuby 里的 shape 长什么样、读写路径怎么走」。这篇补的是更前面的部分：
**2022 年 Object Shapes 被提出时，设计者想解决什么问题、做了哪些取舍、评审里被追问了什么。**
读完之后再看现代实现里的 `shape_id` 布局、8 次分叉上限和 T_CLASS 镜像，会更容易明白它们各自在防什么。

## TL;DR

- **Object Shapes 是一棵全局的 shape 树**：每个对象有一个 shape，shape 代表一组属性（哪些实例变量、是否 frozen 等）；每设置一个新的实例变量，对象沿树上的边**转移**到一个新 shape。顺序相同，最终 shape 相同——与类无关。
- **核心收益是 inline cache（IC）的 key 从「类 + class serial」变成「shape ID」**：校验只需要比较一个 shape ID；`Hoge` 与子类 `Fuga` 的实例只要 ivar 顺序相同就共享 shape，IC 可以跨类命中。
- **把更多东西编码进 shape 可以减少运行时检查**：frozen、embedded/extended 都可以是 shape 的属性，frozen 检查只在 cache miss 时做；JIT 也能按 shape 生成更短的守卫代码。
- **原始实现把 shape ID 放进对象头**：64 位平台上 Ractor 已占用 flags 的高 32 位，所以只能用 `T_OBJECT` 头部原本空着的 16 位——上限约 **65,536** 个 shape。实测 Discourse ≈3.5k、RailsBench ≈4k、Shopify monolith 测试套件 ≈40k，于是有了 **shape GC** 回收复用 ID 的设计。
- **评审后改成 32 位**：非 debug 的 64 位构建用 32 位 shape ID（debug / Ractor check 模式才退回 16 位并把高 16 位留给 Ractor ID），统一存到 flags 高 32 位，并用 `mmap` 按需分配 shape 列表。
- **性能结论**：微基准 `vm_ivar` 1.09x、`vm_ivar_generic_set` 1.49x、`vm_ivar_init_subclass` 2.15x；RailsBench 10 次平均 1890.58 → 1904.25 rps（+0.7%）；空脚本内存 +0.5%；YJIT 的 ivar 守卫从「3 次比较 + 4 次内存读」缩成「1 次比较 + 1 次内存读」。
- **实践启示**：同一类的实例可能因为「懒初始化 ivar 的调用顺序不同」而长出多个 shape；把 ivar 在 `initialize` 里按固定顺序一次定义完，能让同类实例共享 shape 与缓存。

<details markdown="1">
<summary>English</summary>

Object Shapes is a global shape tree: every object has a shape representing a set of attributes (which instance variables are set, whether the object is frozen, etc.); assigning a new instance variable transitions the object along one edge to a new shape. Same assignment order ⇒ same final shape, independent of class.

The main win is that the inline cache key changes from "class + class serial" to "shape ID": validation is a single shape-ID comparison, and `Hoge` and its subclass `Fuga` share a shape whenever their ivar orders match, so ICs hit across classes. Encoding more facts into the shape removes runtime checks: frozen and embedded/extended become shape properties, frozen checks happen only on cache misses, and JITs can emit shorter guards.

The original patch stored the shape ID in the object header. On 64-bit platforms the upper 32 flags bits were already used by Ractors, so `T_OBJECT` used 16 otherwise-unused header bits — about 65,536 shapes. Measured counts: Discourse ≈3.5k, RailsBench ≈4k, Shopify's monolith test suite ≈40k; hence shape GC to recycle IDs.

After review the ID became 32 bits on non-debug 64-bit builds (debug/Ractor-check mode falls back to 16 bits and reserves the other 16 for the Ractor ID), stored uniformly in the upper 32 flags bits, with an `mmap`-backed lazily paged shape list.

Results: microbenchmarks `vm_ivar` 1.09x, `vm_ivar_generic_set` 1.49x, `vm_ivar_init_subclass` 2.15x; RailsBench 10-run mean 1890.58 → 1904.25 rps (+0.7%); empty-script memory +0.5%; YJIT's ivar guard shrank from 3 comparisons + 4 memory reads to 1 comparison + 1 memory read.

Practical takeaway: instances of one class can end up with multiple shapes when lazily memoized ivars are initialized in different orders; defining all ivars in a consistent order in `initialize` lets instances share shapes and caches.

</details>

## 一、问题背景：Object Shapes 从哪来

issue 开头先把来源交代清楚：Object Shapes 是一种**表示对象属性的技术**，其他语言实现里已经在用，包括
TruffleRuby 和 V8；Chris Seaton 在 [RubyKaigi 2021 Keynote](https://rubykaigi.org/2021-takeout/presentations/chrisgseaton.html)
里讲过 object shapes，Maxime Chevalier-Boisvert 在
[RubyKaigi 2021 的分享](https://www.youtube.com/watch?v=PBVLf3yfMs8&t=1100s) 后半段讲了它对 YJIT 的影响。
更早的源头是 Self 语言（Smalltalk 的直接后裔）的实现论文（[Self bibliography](https://bibliography.selflanguage.org/_static/implementation.pdf)）。

原始设计的核心机制一句话：**每个对象有一个 shape，shape 是树上的节点，树上的每条边代表一次属性转移**。
更具体地说：给对象设置一个实例变量，就会从它当前的 shape 长出一条出边；这条边就是被设置的那个实例变量。

```ruby
class Foo
  def initialize
    # 此时实例是 root shape（ID 0）
    @a = 1  # 通过边 @a 转移到 ID 1
    @b = 2  # 通过边 @b 转移到 ID 2
  end
end

foo = Foo.new
```

`foo` 初始化时在根 shape（ID 0，代表没有任何 ivar 的空对象）；第一次 `@a = 1` 让它沿 `@a` 转移到 ID 1，
再沿 `@b` 转移到 ID 2。之后再给 `@a` 赋别的值，shape **仍然是 ID 2**，因为 ID 2 这个 shape 已经包含 `@a` 了。

**全局只有一棵 shape 树**：经历相同转移顺序的对象，最终落在同一个 shape 上。issue 里的第二个例子：

```ruby
class Bar
  def initialize
    @a = 1  # 走之前 Foo 已经创建的 @a 边 → ID 1
    @c = 1  # 新边 @c → ID 3
    @b = 1  # 新边 @b → ID 4
  end
end
```

`Foo` 和 `Bar` 共享前两步里的 `@a` 转移（ID 1），后面分叉。也就是说：**shape 与类无关，只与「按什么顺序设置了哪些 ivar」有关**。

### inline cache 长什么样

对实例变量写入，IC 里存三样东西：

```text
class Foo
  def initialize
    @a = 1  # IC shape_id: 0, next shape: 1, iv index 0
    @b = 1  # IC shape_id: 1, next shape: 2, iv index 1
  end

  def a
    @a      # IC shape_id: 2, iv index 0
  end
end
```

写入 IC 以**当前 shape ID 为 key**，记录「目标 shape」和「ivar 下标」；读取 IC 同样以 shape ID 为 key，记录 ivar 下标。
和旧的「类 + class serial」缓存相比，校验从「读对象的类、比较类指针、比较 serial、再比较 IC entry」变成了「读对象头的 shape ID、比较一个整数」。

<details markdown="1">
<summary>English</summary>

The issue opens with lineage: Object Shapes is a technique for representing an object's properties, already used by other language implementations including TruffleRuby and V8. Chris Seaton covered object shapes in his [RubyKaigi 2021 Keynote](https://rubykaigi.org/2021-takeout/presentations/chrisgseaton.html), and Maxime Chevalier-Boisvert discussed the YJIT implications in the latter part of [her RubyKaigi 2021 talk](https://www.youtube.com/watch?v=PBVLf3yfMs8&t=1100s). The idea originates in the Self language implementation.

In one sentence: every object has a shape, shapes are nodes in a tree, and every edge is an attribute transition. Setting an instance variable on an object creates an outgoing edge from its current shape; the edge is the ivar being set.

```ruby
class Foo
  def initialize
    # currently the root shape (ID 0)
    @a = 1  # transition via edge @a to ID 1
    @b = 2  # transition via edge @b to ID 2
  end
end

foo = Foo.new
```

`foo` starts at the root shape (ID 0, an empty object); `@a = 1` transitions via `@a` to ID 1, then `@b = 2` to ID 2. Assigning `@a` again keeps shape ID 2, because shape 2 already contains `@a`.

There is one global shape tree: objects that undergo the same transitions in the same order end up at the same shape. The `Bar` example shares the first `@a` transition with `Foo` (ID 1), then branches via `@c` (ID 3) and `@b` (ID 4). In other words, shapes are independent of class; they depend only on which ivars were set and in what order.

### What the inline cache looks like

For instance variable writers the IC stores the current shape ID, the destination shape and the ivar index:

```text
class Foo
  def initialize
    @a = 1  # IC shape_id: 0, next shape: 1, iv index 0
    @b = 1  # IC shape_id: 1, next shape: 2, iv index 1
  end

  def a
    @a      # IC shape_id: 2, iv index 0
  end
end
```

The writer IC uses the current shape ID as key and records the next shape and ivar index; the reader IC uses the shape ID as key and records the ivar index. Validation shrinks from "read the class, compare the class pointer, compare the class serial, check the IC entry" to "read the shape ID from the object header, compare one integer".

</details>

## 二、Rationale：为什么要换掉「按类缓存」

原始提案给了四条理由，放在一起看就是一份「旧缓存哪里疼」的清单。

### 2.1 简化缓存校验（Simplify caching）

旧实现以接收者的类为缓存 key。类的地址会被复用，所以还必须给每个类维护一个递增的 **class serial**，缓存校验要同时比较类指针和 serial。shape 实现不依赖类：**只需要检查 shape ID 就能判断缓存是否有效**。

### 2.2 缓存命中（Cache hits）

按相同顺序设置属性的对象会共享 shape，子类也会：

```ruby
class Hoge
  def initialize
    @a = 1
    @b = 2
  end
end

class Fuga < Hoge; end

hoge = Hoge.new
fuga = Fuga.new
```

`hoge` 和 `fuga` 共享同一个 shape ID，因此 `initialize` 里的 inline cache 在两种对象上都能命中。旧实现以类为 key：
`Hoge` 的类指针与 `Fuga` 的类指针不同，`Fuga.new` 在原先的缓存上会 miss。issue 还提到一个备选方案：
**如果性能测试显示缓存命中率没有实质提升**，可以把类编码进 shape 树，使命中率与旧实现等价；到那时甚至能去掉
`RBasic` 里的 class 指针，回收或复用那块内存。

### 2.3 减少运行时检查（Decreases runtime checking）

非 ivar 的属性也可以编码进 shape。原始提案里 frozen 就是 shape 的一部分，于是 **frozen 检查可以只发生在 cache miss 时**：

```ruby
class Toto
  def set_a
    @a = 1  # cache: shape 0, next shape 1, IV idx 0
  end
end

toto = Toto.new   # shape 0
toto.set_a        # shape 1

toto = Toto.new   # shape 0
toto.freeze       # shape 2
toto.set_a        # cache miss，抛异常
```

没有 shape 时，每次设置实例变量都要检查对象 frozen；有 shape 后，只有 miss 路径需要查。同样，每个 shape 也隐含了对象是
**embedded 还是 extended**——JIT 可以据此生成特化代码。

### 2.4 类实例变量可以存进数组（Class ivars can be stored in an array）

`T_CLASS` / `T_MODULE` 实例当时无法用 `T_OBJECT` 那种「ivar 下标表 + 数组」优化，只能走 `st_table`。提案认为可以借 shape 让类的实例变量也改用数组存储，从而省内存（当时尚未实测）。
这条在后续更新里被确认是一条独立路线：评审 note #25 说类 ivar 的写入因为没有 IC 走了慢路径、`vm_ivar_of_class_set` 略慢是预期内的，
John Hawthorn 计划把类的实例变量改成数组存储，之后类 ivar 也能吃到 shape 的缓存快路径。

<details markdown="1">
<summary>English</summary>

### 2.1 Simplify caching

The old cache keyed on the receiver's class; because class addresses can be reused, it also needed an incrementing **class serial** per class, so validation compared both the class pointer and the serial. Shapes do not depend on the class: checking the shape ID is enough to know whether the cache is valid.

### 2.2 Cache hits

Objects that set properties in the same order share shapes — including subclasses:

```ruby
class Hoge
  def initialize
    @a = 1
    @b = 2
  end
end

class Fuga < Hoge; end

hoge = Hoge.new
fuga = Fuga.new
```

`hoge` and `fuga` share the same shape ID, so inline caches in `initialize` hit for both. Under the old scheme the cache keyed on the class, so `Fuga.new` missed. The issue notes a fallback: if measurements showed no substantial cache-hit gain, the class could be encoded in the shape tree to reach the old hit rate, at which point the class pointer could even be removed from `RBasic` to reclaim or reuse its memory.

### 2.3 Decreases runtime checks

Non-ivar attributes can live in the shape. In the original proposal frozen is part of the shape, so **frozen is checked only on a cache miss**:

```ruby
class Toto
  def set_a
    @a = 1  # cache: shape 0, next shape 1, IV idx 0
  end
end

toto = Toto.new   # shape 0
toto.set_a        # shape 1

toto = Toto.new   # shape 0
toto.freeze       # shape 2
toto.set_a        # cache miss, raises
```

Without shapes every ivar write checks frozen; with shapes only the miss path does. Each shape also implies whether the object is embedded or extended, which JITs can exploit with specialized code.

### 2.4 Class instance variables can be stored in an array

`T_CLASS` / `T_MODULE` instances could not use the `T_OBJECT` ivar-index-table-plus-array optimization and fell back to `st_table`. The proposal suggested using shapes so class instance variables can also use arrays and possibly reduce memory use (untested at the time). Update #25 confirmed this as a follow-up: class ivar writes had no inline cache and took the slow path (making `vm_ivar_of_class_set` slightly slower, as expected); John Hawthorn planned to re-implement class ivars with arrays so they can later benefit from shapes.

</details>

## 三、实现细节：shape 数组、对象头与 65,536 个 ID

原始实现的几个关键决定：

- shape 是树的节点；为了快速按 ID 查找 shape，VM 里额外维护一个 **weak array**，**shape ID 就是数组下标**，下标存在对象上。
- 对 `T_OBJECT`，shape ID 存在对象头的空闲位里。64 位系统上对象头的高 32 位被 Ractor 使用；为了同时支持 32 位和 64 位，只能用低 32 位以内的空间——`T_OBJECT` 头部高 20 位原本没用，于是拿高 16 位存 shape ID（选 16 位是因为可以用 `uint16_t`，掩码更简单）。
- 于是上限约 **65,536 个 shape**。在真实应用里量了一下：Discourse ≈ **3.5k**、RailsBench ≈ **4k**、Shopify monolith 的测试套件 ≈ **40k**。因此提案明确要做 **shape GC** 来回收不再使用的 shape ID。
- 即使如此，理论上仍可能用尽 shape ID；一旦全部 ID 都被占用，需要新 shape 的对象将**永远命中不了 inline cache**（提案原话）。

评审 comment 补充了几个当时的实现细节：最初找到未用 ID 用的是**线性扫描**，等 shape GC 稳定后再换成 bitmap 之类的结构；
shape 结构在早期原型里有 `flags`、`parent`（指针，主要用于 GC）、`edges`（`rb_id_table *`）、`iv_table`、`edge_name`；
note #13 的更新里补上了「用新的 IMEMO 类型表示 shape，因此 shape 可以被 GC 回收，回收的 ID 之后可以复用」。

<details markdown="1">
<summary>English</summary>

Key decisions in the original implementation:

- Shapes are tree nodes; for fast lookup they also live in a **weak array** on the VM, where **the shape ID is the array index** and the ID is stored on each object.
- For `T_OBJECT`, the ID sits in unused header bits. On 64-bit systems the upper 32 flag bits are used by Ractors; to support both 32-bit and 64-bit, only the bottom 32 bits are available — and the top 20 bits of `T_OBJECT` headers were unused, so the top 16 bits hold the shape ID (16 bits because `uint16_t` and simple masking).
- That limits the VM to about **65,536 shapes**. Measurements: Discourse ≈3.5k, RailsBench ≈4k, Shopify's monolith test suite ≈40k. The proposal therefore planned **shape GC** to recycle unused shape IDs.
- Even so, an application could theoretically run out; once all IDs are in use, objects needing new shapes will never hit an inline cache.

Comments add implementation details: initially unused IDs were found with a **linear scan**, to be replaced by something like a bitmap once shape GC was trusted; the early `rb_shape` struct had `flags`, a `parent` pointer (mainly for GC), `edges` (`rb_id_table *`), `iv_table` and `edge_name`. Update #13 added a new IMEMO type to represent shapes so shapes can be garbage collected and collected IDs reused.

</details>

## 四、评审焦点：16 位够不够、YJIT 慢了多少、frozen 怎么算

issue 的评论区比正文更像一次完整的设计评审，几个关键争论值得记下来。

### 4.1 16 位 vs 32 位

byroot（Jean Boussier）直接质疑：64 位时代 32 位系统还有多少？能不能让 32 位构建的对象稍微大一点，换取两边都用 32 位 shape ID？
Jemma 的回答是 32 位支持当然越省事越好，但当时决定先让 shape 在 32 位机器上能用、暂不担心；
byroot 接着担心落地上限：**Shopify monolith 已经用到约 40k，离 64k 的 65,536 并不宽裕**。Jemma 解释那是做 shape GC 之前的统计，
而且 ~40k 是**历史上出现过的总数**，不是当前存活数；有 shape GC 后存活数应该更少。
这也是 note #25 里最终把 64 位非 debug 构建的 shape ID 扩到 **32 位**的直接背景。

### 4.2 YJIT 为什么先变慢了

note #13 的更新贴出了 YJIT-bench 数据，出现明显回退（比如 `getivar` 的 interp/yjit 从 9.95 掉到 1.01）。Maxime 提议开 draft PR 并检查是不是大量 side-exit；
实现方先发现是误用 debug 模式跑的数据，换 release 模式后确认**设置类 ivar 确实更慢**：YJIT 调用 `rb_vm_setinstancevariable`，
分支上的 C 代码让编译器把数据 spill 到了栈上。Maxime 认为 spill 影响应该不大，更可疑的是 `getivar` 的 side-exit；
后续 note #25 显示修复完成，YJIT 里 ivar 的守卫比较指令从 **3 次比较 + 4 次内存读**减少为 **1 次比较 + 1 次内存读**。

### 4.3 naruse 的合并标准

naruse 强调 Ruby 用在大量生产环境，非可选特性必须 production-ready：不能有性能或内存上的「无条件 downside」；
代码复杂度上升也是 downside，只有能换来足够性能收益才接受。Object Shapes 本身很复杂，所以**合入前必须证明相对复杂度有性能收益**。
最终 note #25 的总结正是按这个标准交卷：多处微基准提升、RailsBench 略有提升、空脚本内存开销 +0.5%、快路径的判断变少。

### 4.4 frozen root shape 与「懒初始化导致多个 shape」

- Dan0042 担心 frozen 作为独立的 root 会造出很多没人用的 shape（`@a,@b,@c,@d` 再 `freeze`）。Aaron 解释：**frozen 之后不能加 ivar**，
  所以不会真的长出 6-9 那种节点；之所以有一个「frozen root shape」，是因为大量字符串字面量（`frozen_string_literals`）从 root 直接到 frozen，
  预分配一个单例 shape 可以避免给它们每个都建 generic ivar 表；其余 frozen 确实是在节点上体现。这个讨论也解释了后来为什么 frozen 从「新节点」变成「一位标志」的演进动机（现代实现见 [shape 系统的边界](/posts/cruby-shape-system/)）。
- masterleep 问：**不同顺序调用 memoized 方法，会不会让同一个类的实例有多个 shape？** 回答是「会」。
  这是使用层面最实用的一条：同一个类的实例可能因为懒初始化顺序不同而落在不同的 shape 上，固定顺序定义 ivar 才能最大化共享。
- Dan0042 还问 `rb_shape_get_iv_index` 每次沿链表找下标会不会有缓存局部性问题；Aaron 回答它很少被调用——**ivar 下标存在 IC 里**，只有在 cache miss 时才走这里，用内存换 miss 路径成本。
- Chris Seaton 提到同一套「shape」思路可用于关键字的 hash（keyword arguments/splat 时把值数组 + shape ID 传在栈上，避免分配 hash）；Aaron 认为对当前 kwarg 没影响，但在 splat 场景下是有意思的方向。

<details markdown="1">
<summary>English</summary>

The comment thread is a full design review. The key debates:

### 4.1 16 bits vs 32 bits

byroot asked how relevant 32-bit systems are and whether 32-bit builds could grow objects slightly to allow 32-bit shape IDs everywhere. Jemma said simpler is better but they wanted shapes working on 32-bit for now. byroot then worried about headroom: the Shopify monolith had already seen ~40k shapes against 64k. Jemma clarified that number predated shape GC and was the total ever seen, not the live count; live shapes should drop with GC. This is the direct background for update #25 moving 64-bit non-debug builds to **32-bit** shape IDs.

### 4.2 Why YJIT initially regressed

Update #13 posted YJIT-bench results with regressions (e.g. `getivar` interp/yjit from 9.95 to 1.01). Maxime suggested a draft PR and checking for side exits. The team first realized they had benchmarked in debug mode; in release mode, setting class ivars was indeed slower: YJIT calls out to `rb_vm_setinstancevariable`, and the new C code spilled values to the stack. Maxime suspected `getivar` side exits more than the spills. Update #25 reports the fix: YJIT's ivar guard went from **3 comparisons + 4 memory reads** to **1 comparison + 1 memory read**.

### 4.3 naruse's merge bar

naruse stressed that Ruby runs in many production environments, so a non-optional feature must be production-ready: no unconditional downsides in CPU performance or memory, and code complexity is itself a downside that only pays off with enough performance gain. Update #25 meets that bar: microbenchmark gains, a slightly faster RailsBench, +0.5% empty-script memory overhead, and fewer checks on the fast path.

### 4.4 Frozen root shape and lazy-initialization shapes

Dan0042 worried that representing frozen as a separate root creates lots of unused shapes (`@a,@b,@c,@d` then `freeze`). Aaron explained that **you cannot add ivars after freezing**, so shapes 6-9 never appear; a pre-allocated "frozen root shape" exists because many literals (with `frozen_string_literals`) go from root straight to frozen and would otherwise each need a generic ivar table; other frozen shapes are still leaf nodes. This also explains the later evolution from "new node per frozen" to "one frozen bit" (see [shape system boundaries](/posts/cruby-shape-system/)).

masterleep asked whether calling memoized methods in different orders gives instances of the same class multiple shapes — answer: **yes**. This is the most practical takeaway: instances of one class can land on different shapes depending on lazy initialization order; define ivars in a fixed order to maximize sharing.

Dan0042 also asked whether walking the linked list in `rb_shape_get_iv_index` hurts locality; Aaron replied it is rarely called — **the ivar index is stored in the inline cache** and the lookup only happens on cache misses, trading memory for miss cost.

Chris Seaton noted shapes could also apply to keyword argument hashes (passing values plus a shape ID on the stack for splat cases instead of allocating a hash); Aaron thought it has no impact on current kwargs but is interesting for the splat case.

</details>

## 五、第二次更新：32 位、mmap 与性能数字

note #25 是合并前的最终更新，做了三件关键改动：

1. **非 debug 的 64 位机器上 shape ID 扩到 32 位**；debug 模式下会打开 Ractor check mode，Ractor ID 要占一半 flags 位，所以 debug 构建只能用 16 位 shape ID，另 16 位留给 Ractor ID。
2. **shape ID 统一存到对象 flags 字段的高 32 位**：从堆上分配的所有对象，shape ID 都在同一位置，查 shape ID 的代码更简单，JIT 生成的机器码也更简单。
3. 在支持 `mmap` 的平台上**用 `mmap` 分配 shape 列表**：物理页按需映射，只有真正用到的部分才占内存。

性能结果（issue 里的原始数据）：

| 指标 | 结果 |
| --- | --- |
| `vm_ivar`（微基准） | 1.09x |
| `vm_ivar_generic_set` | 1.49x（给 generic ivar 加了 inline cache） |
| `vm_ivar_init_subclass` | 2.15x（子类可以命中同一 shape 的缓存） |
| RailsBench（10 次平均） | 1890.58 → 1904.25 rps（约 +0.7%） |
| 空脚本常驻内存 | 29,107,814 → 29,273,293 bytes（约 +0.5%） |
| YJIT ivar 守卫 | 1 比较 + 1 内存读（master 为 3 比较 + 4 内存读） |

同一次更新还列了「复杂度下降」的证据：移除了类上的 `iv_index` 表，换成与对象类型无关的 shape 树；快路径去掉了 frozen 检查、class serial 检查和
`vm_ic_entry_p` 检查，只留 shape 检查。快路径示意（省略断言/调试计数器）：

```c
/* master：嵌套 LIKELY，检查 frozen、IC entry、class_serial，再判断容量 */
if (LIKELY(!RB_OBJ_FROZEN_RAW(obj))) {
    if (LIKELY(vm_ic_entry_p(ic) &&
               ic->entry->class_serial == RCLASS_SERIAL(RBASIC(obj)->klass))) {
        if (UNLIKELY(index >= ROBJECT_NUMIV(obj))) rb_init_iv_list(obj);
        VALUE *ptr = ROBJECT_IVPTR(obj);
        RB_OBJ_WRITE(obj, &ptr[index], val);
        return val;
    }
}

/* shapes：先比 shape_id，再按目标 shape 换 id、写槽 */
shape_id_t shape_id = ROBJECT_SHAPE_ID(obj);
if (shape_id == source_shape_id) {
    if (dest_shape_id != shape_id) {
        if (UNLIKELY(index >= ROBJECT_NUMIV(obj))) rb_init_iv_list(obj);
        ROBJECT_SET_SHAPE_ID(obj, dest_shape_id);
    }
    VALUE *ptr = ROBJECT_IVPTR(obj);
    RB_OBJ_WRITE(obj, &ptr[index], val);
    return val;
}
```

代价也要记一笔：类实例变量（`@c_ivar`）此前没有 inline cache，一直走非缓存慢路径；shape 让这条慢路径略慢，
所以 `vm_ivar_of_class_set` 在更新里反而小幅退步（数据里约 1.03x 反向），后续由 John Hawthorn 的类 ivar 数组化计划解决。

<details markdown="1">
<summary>English</summary>

Update #25 right before merge made three key changes:

1. **32-bit shape IDs on non-debug 64-bit builds**; debug builds enable Ractor check mode, which uses half of the flags bits for the Ractor ID, so debug builds keep 16-bit shape IDs with 16 bits reserved for Ractors.
2. **Store the shape ID uniformly in the upper 32 bits of the object's flags field** for all heap-allocated objects — one location simplifies lookup code and JIT-generated machine code.
3. **Use `mmap` for the shape list** where available, so physical pages are mapped lazily.

Results (from the issue):

| Metric | Result |
| --- | --- |
| `vm_ivar` microbenchmark | 1.09x |
| `vm_ivar_generic_set` | 1.49x (inline caches added for generic ivars) |
| `vm_ivar_init_subclass` | 2.15x (subclasses hit the same shape cache) |
| RailsBench (10-run mean) | 1890.58 → 1904.25 rps (~+0.7%) |
| Empty-script RSS | 29,107,814 → 29,273,293 bytes (~+0.5%) |
| YJIT ivar guard | 1 comparison + 1 memory read (master: 3 comparisons + 4 memory reads) |

The update also documents reduced complexity: the class's `iv_index` table is gone, replaced by a type-independent shape tree; the fast path drops the frozen check, class serial check and `vm_ic_entry_p` check in favor of a shape check. The fast paths look like:

```c
/* master: nested LIKELYs checking frozen, IC entry, class_serial, then capacity */
if (LIKELY(!RB_OBJ_FROZEN_RAW(obj))) {
    if (LIKELY(vm_ic_entry_p(ic) &&
               ic->entry->class_serial == RCLASS_SERIAL(RBASIC(obj)->klass))) {
        if (UNLIKELY(index >= ROBJECT_NUMIV(obj))) rb_init_iv_list(obj);
        VALUE *ptr = ROBJECT_IVPTR(obj);
        RB_OBJ_WRITE(obj, &ptr[index], val);
        return val;
    }
}

/* shapes: compare shape_id, transition the id, write the slot */
shape_id_t shape_id = ROBJECT_SHAPE_ID(obj);
if (shape_id == source_shape_id) {
    if (dest_shape_id != shape_id) {
        if (UNLIKELY(index >= ROBJECT_NUMIV(obj))) rb_init_iv_list(obj);
        ROBJECT_SET_SHAPE_ID(obj, dest_shape_id);
    }
    VALUE *ptr = ROBJECT_IVPTR(obj);
    RB_OBJ_WRITE(obj, &ptr[index], val);
    return val;
}
```

One cost: class instance variables (`@c_ivar`) had no inline cache and always took the uncached slow path; shapes made that slow path slightly slower, so `vm_ivar_of_class_set` regressed slightly in the measurements — addressed later by John Hawthorn's follow-up to store class ivars in arrays.

</details>

## 六、合入之后：现代 CRuby 里的 shape 和这份提案差多少

note #27 记录了合入提交 [`9ddfd2ca`](https://github.com/ruby/ruby/commit/9ddfd2ca004d1952be79cf1b84c52c79a55978f4)（Ruby 3.2 周期），提交说明与提案一致：shape 表示 ivar 与 frozenness，
不同类/类型的对象可以共享同一个 shape，用于提升 IC 命中并为 JIT 生成更高效机器码；同时加入了 `RubyVM::Shape` 系列调试方法。共同作者：Aaron Patterson、Eileen Uchitelle、John Hawthorn。

从 Ruby 3.2 到如今的 4.1，shape 的实现细节又走了很远。原始提案里的几个点在现代源码里对应的形态（细节见两篇实现笔记）：

| 原始提案（#18776） | 现代实现（CRuby 4.1，见站内实现笔记） |
| --- | --- |
| shape ID 16 位（后改 32 位），主要是树节点下标 | 32 位打包：低 19 位节点下标（`SHAPE_BUFFER_SIZE = 1<<19`，约 52 万节点）、19–25 位内嵌容量（上限 127）、26–30 位 complex/frozen/object_id/layout 标志 |
| frozen 是 shape 树上的状态（后改为节点/标志位） | frozen 是 `shape_id` 里的一位，和 `RBasic.flags` 的 frozen 位并存；只读路径会清掉该位做比较 |
| 没有提到容量与「第 3 个 ivar 搬家」 | `shape_id` 带 7 位容量；容量 2 的对象第 3 个 ivar 转 `imemo_fields`（extended）；类对象容量 18 |
| 没有提到每类 shape 变化上限 | 每个类最多 8 次 shape 变化（`SHAPE_MAX_VARIATIONS`），第 9 次退化成 `st_table` 并给出 `-W:performance` 警告 |
| 没有提到类 shape 的拼装 | `T_CLASS`/`T_MODULE` 的 shape 由「类自己的 layout+容量」与 `fields_obj` 的树节点拼出来 |
| shape GC 计划回收 ID | 现代实现里有 `ObjectSpace.dump_shapes`、`RubyVM.stat(:next_shape_id)` 等观测手段，具体回收策略以当前源码为准 |

<details markdown="1">
<summary>English</summary>

Note #27 records the merge commit [`9ddfd2ca`](https://github.com/ruby/ruby/commit/9ddfd2ca004d1952be79cf1b84c52c79a55978f4) (Ruby 3.2 cycle), matching the proposal: a shape represents ivars and frozenness, objects of different classes/types can share a shape, improving IC hits and enabling more efficient JIT code; it also added `RubyVM::Shape` debugging methods. Co-authors: Aaron Patterson, Eileen Uchitelle, John Hawthorn.

From Ruby 3.2 to today's 4.1, implementation details moved on. How the proposal's points map to modern code (details in the two implementation notes):

| Original proposal (#18776) | Modern CRuby 4.1 (see implementation notes) |
| --- | --- |
| 16-bit shape ID (later 32-bit), mostly a tree node index | 32-bit packed: low 19 bits node index (`SHAPE_BUFFER_SIZE = 1<<19`, ~524k nodes), bits 19–25 embedded capacity (max 127), bits 26–30 complex/frozen/object_id/layout flags |
| frozen is shape-tree state (later a node/flag) | frozen is one bit of `shape_id` alongside `RBasic.flags`' frozen bit; read paths mask it out for comparisons |
| No capacity / "third ivar moves" story | `shape_id` carries 7 capacity bits; a capacity-2 object moves its third ivar into `imemo_fields`; classes have capacity 18 |
| No per-class variation limit | Each class tolerates 8 shape variations (`SHAPE_MAX_VARIATIONS`); the 9th falls back to `st_table` with a `-W:performance` warning |
| No class-shape composition | `T_CLASS`/`T_MODULE` shapes combine the object's own layout+capacity with the `fields_obj` tree node |
| Shape GC planned to recycle IDs | Modern tools include `ObjectSpace.dump_shapes` and `RubyVM.stat(:next_shape_id)`; consult current source for the exact recycling policy |

</details>

## 七、可以直接抄的结论

| 场景 | 动作 |
| --- | --- |
| 写一个带多个 ivar 的类 | 在 `initialize` 里按固定顺序一次性赋值，让同类实例落在同一个 shape 上 |
| 用 memoized / 懒初始化 ivar | 注意调用顺序不同会让同类的实例产生多个 shape；尽量保证顺序稳定 |
| 继承体系里的 `initialize` | 子类与父类按相同顺序赋 ivar 时共享 shape，IC 可以跨类命中（文档里 `vm_ivar_init_subclass` 2.15x 的来源） |
| 类实例变量 | 写法同普通 ivar；历史上类 ivar 曾走非缓存慢路径，shape 化后才有机会走缓存（现代实现里类 shape 是拼出来的） |
| 出现 `-W:performance` 的 shape 警告 | 说明该类分叉超过 8 次，检查是否有不同顺序/不同分支的 ivar 定义 |
| 自定义容器或 DSL 动态设 ivar | 想清楚是否会产生大量 shape；全局 shape 节点数有上限（现代实现约 52 万节点） |
| 读过时的 shape 文章 | 注意区分「2022 原始提案（16 位、shape GC 计划、frozen 作节点/根）」和「现代 32 位打包 shape_id」两套描述 |

<details markdown="1">
<summary>English</summary>

| Scenario | Action |
| --- | --- |
| A class with several ivars | Assign all ivars in a fixed order inside `initialize` so instances share one shape |
| Memoized / lazily initialized ivars | Different call orders give instances of the same class multiple shapes; keep the order stable |
| `initialize` in a hierarchy | When subclasses assign ivars in the same order as the parent, shapes are shared and ICs hit across classes (source of the 2.15x `vm_ivar_init_subclass` result) |
| Class instance variables | Same syntax; historically class ivars took the uncached slow path and only benefit from shapes in modern implementations |
| Seeing the `-W:performance` shape warning | The class exceeded 8 shape variations; audit inconsistent or conditional ivar definitions |
| Custom containers or DSLs setting ivars dynamically | Consider how many shapes they create; global shape-node count is bounded (~524k nodes in modern CRuby) |
| Reading older shape articles | Distinguish the 2022 proposal (16-bit IDs, planned shape GC, frozen as node/root) from the modern 32-bit packed `shape_id` |

</details>

## 八、官方资料与延伸阅读

这篇文章的素材来自 issue 本身，下面把与 CRuby shape system 直接相关的**官方来源**整理出来，按可查性排序。

### 8.1 ruby/ruby 的 issue 与 PR（一手实现记录）

| 来源 | 内容 |
| --- | --- |
| [Feature #18776: Object Shapes](https://bugs.ruby-lang.org/issues/18776) | 原始提案与 #note-1–#note-27 的实现更新、评审讨论（本文主要素材，2022-05 提出） |
| [PR #6248](https://github.com/ruby/ruby/pull/6248) | Draft PR of the object shapes implementation（2022-08-17 的初版草稿） |
| [PR #6386](https://github.com/ruby/ruby/pull/6386) | Implement Object Shapes（2022-09-26 合入，即 commit `9ddfd2ca`） |
| [PR #6637](https://github.com/ruby/ruby/pull/6637) | Implement object shapes for T_CLASS and T_MODULE（John Hawthorn，2022-10-31 合入；类/模块的 shape 拼装来源） |
| [PR #6758](https://github.com/ruby/ruby/pull/6758) | Differentiate T_OBJECT shapes from other objects（Aaron Patterson，2022-11-18 合入） |
| [PR #6868](https://github.com/ruby/ruby/pull/6868) | ObjectSpace.dump_all: dump shapes as well（2022-12-08 合入，诊断工具） |
| [PR #6870](https://github.com/ruby/ruby/pull/6870) | Set max_iv_count (used for object shapes) based on inline caches（2022-12-06 合入） |
| [PR #6894](https://github.com/ruby/ruby/pull/6894) | Update shape capacity when removing ivar and rewriting shape transitions（2022-12-10 合入） |
| [PR #6931](https://github.com/ruby/ruby/pull/6931) | Transition complex objects to "too complex" shape（2022-12-15 合入；对应现代实现的 complex / 变体上限退化） |
| [PR #8744](https://github.com/ruby/ruby/pull/8744) | Speed up instance variable cache misses（2023-10-24 合入；祖先索引优化，对应字段数 ≥ 10 的祖先缓存） |
| [PR #8799](https://github.com/ruby/ruby/pull/8799) | Handle running out of shapes in `Object#dup`（2023-10-31 合入；shape 用尽/边界场景） |

### 8.2 官方文档与发布说明

- [Ruby 3.2 NEWS](https://docs.ruby-lang.org/en/3.2/NEWS_md.html) 的 Object Shapes 条目：
  > Added a new instance variable caching mechanism, called object shapes, which improves inline cache hits for most objects and allows us to generate very efficient JIT code. Objects whose instance variables are defined in a consistent order will see the most performance benefits.
- [Ruby 3.2.0 Released](https://www.ruby-lang.org/en/news/2022/12/25/ruby-3-2-0-released/)：发布公告里提到 "YJIT is now optimized to take advantage of object shapes"。
- [Ruby 3.3 NEWS](https://docs.ruby-lang.org/en/3.3/NEWS_md.html)：`defined?(@ivar)` 也借 Object Shapes 做了优化。
- [RubyVM::Shape 官方文档（3.2）](https://docs.ruby-lang.org/en/3.2/RubyVM/Shape.html)：合入时提供的 shape 调试 API；该文档页在 3.4 起不再存在，现代的观测方式见 [shape 系统的边界](/posts/cruby-shape-system/) 里的 `ObjectSpace.dump_shapes` / `RubyVM.stat(:next_shape_id)`。

### 8.3 官方会议演讲

- [RubyKaigi 2022 — Implementing Object Shapes in CRuby](https://rubykaigi.org/2022/presentations/jemmaissroff.html)（Jemma Issroff；页面带 [录像](https://www.youtube.com/watch?v=So-KvN3p-eE) 与 [Slides](https://docs.google.com/presentation/d/1tVWltL9-jcrPuTrxjGz1YAxqnYnZ8z1_ipYms6HWSfw/edit)）。讲 CRuby 的 shape 实现、为什么做、实现细节。
- [EuRuko 2022 — Implementing Object Shapes in CRuby](https://2022.euruko.org/schedule/day-1/jemma-issroff/)：同一主题的 EuRuko 场次页面。
- 前置背景（提案里引用，见 §一）：[Chris Seaton — RubyKaigi 2021 Keynote](https://rubykaigi.org/2021-takeout/presentations/chrisgseaton.html)、[Maxime Chevalier-Boisvert — RubyKaigi 2021 talk](https://www.youtube.com/watch?v=PBVLf3yfMs8&t=1100s)。

### 8.4 一线工程博客与社区文章

- **Rails at Scale（Shopify Ruby/Rails Infra 团队博客，作者含 CRuby committer）**：[Performance impact of the memoization idiom on modern Ruby](https://railsatscale.com/2023-10-24-memoization-pattern-and-object-shapes/)（2023-10-24）。
  实测了 memoization 对 shape 的影响：一个类有 n 个懒初始化 ivar 时，shape 数最多按 `1 + !n` 增长（1 个 → 2 种、2 个 → 4 种、5 个 → 最多 121 种）；
  稳定 shape 与不稳定 shape 的基准是 15.34M vs 13.26M i/s（约 1.16x 慢），ivar 加到 25 个（ActiveRecord::Base 的规模）后变成 14.25M vs 5.82M i/s（约 2.45x 慢）；
  YJIT 的多态 IC 在 3.2 能记录最多 20 个 shape，3.3 降到 5 个；shape 太多时类会退到 `SHAPE_TOO_COMPLEX` 的 hash 存储。
- **Rails at Scale**：[How ZJIT removes redundant object loads and stores](https://railsatscale.com/2026-03-18-how-zjit-removes-redundant-object-loads-and-stores/)（2026-03-18）：ZJIT 的冗余 load/store 消除直接利用对象 shape 信息，展示了 shape 在 JIT 优化里的后续价值。
- **社区（非官方）**：[Writing Object Shape friendly code in Ruby](https://island94.org/2023/10/writing-object-shape-friendly-code-in-ruby)（Ben Sheldon，2023-10）：从应用代码角度总结 shape 友好的写法。

<details markdown="1">
<summary>English</summary>

This post draws on the issue itself; below are the **official sources** directly related to the CRuby shape system, ordered by how close they are to the implementation.

### 8.1 ruby/ruby issues and PRs (first-hand implementation record)

| Source | What it is |
| --- | --- |
| [Feature #18776: Object Shapes](https://bugs.ruby-lang.org/issues/18776) | Original proposal plus notes #1–#27 (implementation updates and review); the main source of this post |
| [PR #6248](https://github.com/ruby/ruby/pull/6248) | Draft PR of the object shapes implementation (2022-08-17) |
| [PR #6386](https://github.com/ruby/ruby/pull/6386) | Implement Object Shapes (merged 2022-09-26, commit `9ddfd2ca`) |
| [PR #6637](https://github.com/ruby/ruby/pull/6637) | Implement object shapes for T_CLASS and T_MODULE (John Hawthorn, merged 2022-10-31; origin of the class/module shape composition) |
| [PR #6758](https://github.com/ruby/ruby/pull/6758) | Differentiate T_OBJECT shapes from other objects (Aaron Patterson, merged 2022-11-18) |
| [PR #6868](https://github.com/ruby/ruby/pull/6868) | ObjectSpace.dump_all: dump shapes as well (merged 2022-12-08; debugging tooling) |
| [PR #6870](https://github.com/ruby/ruby/pull/6870) | Set max_iv_count (used for object shapes) based on inline caches (merged 2022-12-06) |
| [PR #6894](https://github.com/ruby/ruby/pull/6894) | Update shape capacity when removing ivar and rewriting shape transitions (merged 2022-12-10) |
| [PR #6931](https://github.com/ruby/ruby/pull/6931) | Transition complex objects to "too complex" shape (merged 2022-12-15; origin of the modern complex/variation-limit fallback) |
| [PR #8744](https://github.com/ruby/ruby/pull/8744) | Speed up instance variable cache misses (merged 2023-10-24; ancestor index for shapes with ≥ 10 fields) |
| [PR #8799](https://github.com/ruby/ruby/pull/8799) | Handle running out of shapes in `Object#dup` (merged 2023-10-31; exhaustion edge case) |

### 8.2 Official docs and release notes

- [Ruby 3.2 NEWS](https://docs.ruby-lang.org/en/3.2/NEWS_md.html) Object Shapes entry:
  > Added a new instance variable caching mechanism, called object shapes, which improves inline cache hits for most objects and allows us to generate very efficient JIT code. Objects whose instance variables are defined in a consistent order will see the most performance benefits.
- [Ruby 3.2.0 Released](https://www.ruby-lang.org/en/news/2022/12/25/ruby-3-2-0-released/): the announcement notes "YJIT is now optimized to take advantage of object shapes".
- [Ruby 3.3 NEWS](https://docs.ruby-lang.org/en/3.3/NEWS_md.html): `defined?(@ivar)` is optimized with Object Shapes.
- [RubyVM::Shape docs (3.2)](https://docs.ruby-lang.org/en/3.2/RubyVM/Shape.html): debugging API added at merge time; the page no longer exists from 3.4, and modern observability (`ObjectSpace.dump_shapes`, `RubyVM.stat(:next_shape_id)`) is covered in [shape system boundaries](/posts/cruby-shape-system/).

### 8.3 Official conference talks

- [RubyKaigi 2022 — Implementing Object Shapes in CRuby](https://rubykaigi.org/2022/presentations/jemmaissroff.html) (Jemma Issroff; page includes [video](https://www.youtube.com/watch?v=So-KvN3p-eE) and [slides](https://docs.google.com/presentation/d/1tVWltL9-jcrPuTrxjGz1YAxqnYnZ8z1_ipYms6HWSfw/edit)).
- [EuRuko 2022 — Implementing Object Shapes in CRuby](https://2022.euruko.org/schedule/day-1/jemma-issroff/): same talk at EuRuko.
- Background talks cited by the proposal (see §1): [Chris Seaton — RubyKaigi 2021 Keynote](https://rubykaigi.org/2021-takeout/presentations/chrisgseaton.html), [Maxime Chevalier-Boisvert — RubyKaigi 2021 talk](https://www.youtube.com/watch?v=PBVLf3yfMs8&t=1100s).

### 8.4 First-party engineering blogs and community posts

- **Rails at Scale (Shopify Ruby/Rails Infra team blog, authors include CRuby committers)**: [Performance impact of the memoization idiom on modern Ruby](https://railsatscale.com/2023-10-24-memoization-pattern-and-object-shapes/) (2023-10-24). Measurements: a class with n lazily initialized ivars can grow up to `1 + !n` shapes (1 → 2, 2 → 4, 5 → at most 121); stable vs unstable shapes is 15.34M vs 13.26M i/s (~1.16x slower), and with 25 ivars (ActiveRecord::Base scale) 14.25M vs 5.82M i/s (~2.45x slower); YJIT's polymorphic IC recorded up to 20 shapes in 3.2, reduced to 5 in 3.3; too many shapes fall back to the `SHAPE_TOO_COMPLEX` hash storage.
- **Rails at Scale**: [How ZJIT removes redundant object loads and stores](https://railsatscale.com/2026-03-18-how-zjit-removes-redundant-object-loads-and-stores/) (2026-03-18): ZJIT's load/store elimination uses object shape information, showing the follow-on value in JIT optimization.
- **Community (unofficial)**: [Writing Object Shape friendly code in Ruby](https://island94.org/2023/10/writing-object-shape-friendly-code-in-ruby) (Ben Sheldon, 2023-10): shape-friendly patterns from an application-code perspective.

</details>

## 九、CRuby shape 源码导读地图

把提案里的概念落到今天的源码上，按「先读哪、再读哪」排成一条路线。对照版本固定为
[`ruby/ruby@e83592ba14`](https://github.com/ruby/ruby/tree/e83592ba14)（`ruby 4.1.0dev`，2026-11-02，与
[实例变量存在哪](/posts/cruby-ivar-shape-fields/) 同一份源码；[shape 系统的边界](/posts/cruby-shape-system/)
用的是更晚的 `e51fcfbc30`，`rb_shape` 字段命名和行号会有少量偏移）。正文行号以该 commit 为准，文末索引给 permalink。

```text
shape.h  32 位 shape_id 的位图 / rb_shape / rb_getivar_cache / rb_setivar_cache
  │
  ├─ shape.c   Init_default_shapes → shape_alloc → get_next_shape_internal
  │            → shape_get_next → rb_shape_get_iv_index / remove
  ├─ vm_insnhelper.c   vm_getivar / vm_setivar / slowpath（解释器 IC 快路径）
  ├─ variable.c        rb_ivar_lookup / obj_field_set / class_ivar_set / freeze / delete
  ├─ gc.c              分配容量、mark、compaction 收回字段、object_id
  ├─ internal/class.h  fields_obj / max_iv_count / variation_count
  ├─ yjit/src/codegen.rs  gen_get_ivar / gen_set_ivar 的 shape guard
  └─ ext/objspace + test/ruby/test_shapes.rb  观测、调试与回归测试
```

### 9.1 第一站：`shape.h`——先认清那 32 位

- 位图定义在 `shape.h:23-37`：0-18 是树节点下标，19-25 是内嵌容量，26 complex，27 frozen，28 有过 `object_id`，29-30 是物理布局。提案里 16 位/65,536 的争论，落地后变成了这段位域。
- 节点结构 `rb_shape` 与 `enum shape_type` 在 `shape.h:109-123`（`edges`、`edge_name`、`ancestor_index`、`parent_offset`、`next_field_index`、`capacity`、`type`）；全局的 `rb_shape_tree_t` 在 `shape.h:135-139`。根 shape、带 `object_id` 的根、变体上限分别在 `shape.h:99-107`。
- 配套的容量/下标宏：`shape.h:328-364` 把容量位换算成 slot 字节数，`shape.h:391-414` 给出 `RSHAPE_CAPACITY` / `RSHAPE_LEN` / `RSHAPE_INDEX`。先记住 `RSHAPE_INDEX = RSHAPE_LEN - 1`，再看后面的转移就顺了。

### 9.2 第二站：`shape.c` 前半——全局树怎么长出来

- **初始化**：`shape.c:1602-1670` 的 `Init_default_shapes` 就是提案 note #25 的落地——`mmap` 按 `SHAPE_BUFFER_SIZE` 映射 shape 列表、root 固定在 0、root 的第一个孩子是 `SHAPE_OBJ_ID` 节点（`ROOT_SHAPE_WITH_OBJ_ID = 1`）。
- **分配节点**：`shape.c:437-451` 的 `shape_alloc` 用 CAS 递增 `shape_next_id`，超过 `MAX_SHAPE_ID` 返回 NULL（形状用尽）；`shape.c:525-553` 的 `rb_shape_alloc_new_child` 在字段数超过容量时调用 `shape_grow_capa`，超过 10 个字段时建祖先索引。
- **找边/建边**：`shape.c:626-690` 的 `get_next_shape_internal` 是核心：`edges` 为 0 时直接把打 tag 的子节点指针写进去，有第二个孩子才升级成 `id_table`；变体受限或全局节点用尽时返回 NULL。多 Ractor 下的 CAS 版本在 `shape.c:555-624`。
- **上限与警告**：`shape.c:754-803` 的 `shape_get_next` 检查 127 字段上限、`SHAPE_MAX_VARIATIONS`，更新类的 `max_iv_count`，第 8 次变体时打 `-W:performance` 警告。常量定义在 `shape.c:23-34`。

### 9.3 第三站：`shape.c` 后半——转移、查询与退化

- **加 ivar / 删 ivar**：`shape.c:893-907` 的 `rb_obj_shape_transition_add_ivar` 找不到/建不出新节点时退回 `shape.h:510-523` 的 complex；删除走 `shape.c:863-891`，内部递归重建链在 `shape.c:827-861`（所以删了再加会改下标）。
- **object_id**：`shape.c:692-710` 的 `rb_shape_transition_object_id` 把 `SHAPE_OBJ_ID` 作为 root 第一条边、占掉字段 0；反查在 `shape.c:712-726`。
- **查下标**：`shape.c:923-977` 的 `rb_shape_get_iv_index_with_hint` 是 IC miss 时的路径（用上次的 shape 提示缩短回溯）；`shape.c:980-1048` 是 `shape_find_ivar` / `rb_shape_find_ivar` / `rb_shape_get_iv_index`。字段数 ≥ 10 才用的祖先红黑树在 `shape.c:481-503`。

### 9.4 第四站：对象头与 inline cache——`shape.h` + `vm_insnhelper.c` + `variable.c`

- **对象头读写**：`shape.h:154-172` 的 `RBASIC_SHAPE_ID` / `_FOR_READ`，`shape.h:178-188` 写入 flags 高 32 位；`shape.h:240-259` 的 `RBASIC_SET_SHAPE_ID` 只覆盖语义位、保留对象自己的 layout+capacity。32 位平台多出来的独立字段在 `include/ruby/internal/core/rbasic.h:58-62` 和 `include/ruby/internal/core/rbasic.h:94-96`。
- **规范化掩码与缓存**：`shape.h:86-92` 定义读写两种 mask；`shape.h:595-665` 是 `rb_getivar_cache` / `rb_setivar_cache` 的 64 位打包，`shape.h:667-693` 是写缓存校验（比较的是清掉非规范位后的 shape offset）。
- **解释器快路径**：`insns.def:207-230` 的两条指令分别进入 `vm_insnhelper.c:1242-1384` 的 `vm_getivar`（命中只比 `cache.shape_offset == shape_id`）和 `vm_insnhelper.c:1620-1645` 的写入入口；`vm_setivar` 在 `vm_insnhelper.c:1484-1522`，类分支在 `vm_insnhelper.c:1426-1455`、默认对象分支在 `vm_insnhelper.c:1457-1482`，miss 写回缓存在 `vm_insnhelper.c:1390-1412`。
- **冷路径与四条写路径**：`variable.c:1599-1642` 是 `rb_ivar_lookup`；`variable.c:1973-1997` 的 `generic_shape_ivar` 与 `variable.c:1999-2057` 的 `obj_field_set` 覆盖「覆盖已有槽、追加、换 `imemo_fields`、退化 `st_table`」四种情况。

### 9.5 第五站：容量、内嵌与 GC——`variable.c` + `gc.c`

- **分配时定容量**：`gc.c:1289-1330` 的 `rb_class_allocate_instance_capa` 用类上的 `RCLASS_MAX_IV_COUNT` 算 slot 大小；`gc.c:1174-1183` 的 `newobj_body` 再按实际 slot 大小重写 capacity 位。
- **内嵌/外挂切换与收回**：写路径在 `variable.c:1999-2057`；GC 标记只看 layout 位，`gc.c:3940-3956`；compaction 时如果容量够了把 `imemo_fields` 收回对象体内，`gc.c:4820-4847`；slot 大小变化改写 capacity 位在 `shape.h:542-546`。
- **三个非规范位**：freeze 只翻一位，`variable.c:2098-2125` + `shape.h:504-507`；object_id 的转移与写入在 `gc.c:2416-2433`；complex 退化在 `variable.c:1704-1715`，8 次变体警告在 `shape.c:786-799`。

### 9.6 第六站：类对象与 complex——`shape.c` + `variable.c` + `internal/class.h`

- 类上的三个相关字段在 `internal/class.h:39-85` 的 `rb_classext_struct`：`fields_obj`（行 42）、`max_iv_count`（行 77）、`variation_count`（行 78）。
- **拼装规则**：`shape.c:402-421` 的 `rb_obj_shape_id` 把类自己的 layout+capacity 与 `fields_obj` 的节点下标拼在一起；写入时 `variable.c:4625-4644` 的 `class_ivar_set` 把 `fields_obj` 的 shape 镜像到类头上（含那句 TODO）。
- **类 ivar 快路径**：读用 `variable.c:1652-1685` 的 `rb_ivar_get_at` 直接按下标取 `fields_obj[index]`；解释器里的类分支在读 `vm_insnhelper.c:1254-1275`、写 `vm_insnhelper.c:1426-1455`。

### 9.7 第七站：JIT、观测与测试

- **YJIT**：`yjit/src/codegen.rs:2905-2909` 的多态链上限 8；`yjit/src/codegen.rs:2929-3017` 的 `gen_get_ivar` 把 shape guard 编成一次比较；`yjit/src/codegen.rs:3187-3346` 的 `gen_set_ivar` 在需要转移时直接写回 `next_shape_id`。
- **观测**：`vm.c:879-915` 暴露 `RubyVM.stat(:next_shape_id)` / `shape_cache_size`；`ext/objspace/objspace_dump.c:414-418` 是对象 dump 里的 `shape_id`；`ext/objspace/objspace_dump.c:830-876` 输出单个 shape 节点 JSON，入口在 `ext/objspace/objspace_dump.c:933-940`；调试用的 `RubyVM::Shape` 只在 `SHAPE_DEBUG` 构建里由 `shape.c:1672-1716` 注册。
- **测试**：`test/ruby/test_shapes.rb:120-176`（complex / max_iv_count）、`test/ruby/test_shapes.rb:254-303`（用尽 shape / 类 ivar）、`test/ruby/test_shapes.rb:701-782`（object_id + complex）、`test/ruby/test_shapes.rb:1034-1080`（顺序、下标、删了再加）。

### 9.8 把提案段落和源码对上

| 提案里的点 | 现代源码先看 |
| --- | --- |
| 全局 shape 树与「一次 ivar 一条边」 | `shape.h:109-123`、`shape.c:626-690` |
| inline cache 只比 shape ID | `shape.h:667-693`、`vm_insnhelper.c:1291` |
| 16 位 → 32 位与 flags 高位 | `shape.h:23-37`、`include/ruby/internal/core/rbasic.h:58-62` |
| frozen 作为 shape 属性 | `shape.h:504-507`、`variable.c:2098-2125` |
| `mmap` 按需分配 shape 列表 | `shape.c:1602-1670` |
| 类实例变量数组化与镜像 | `shape.c:402-421`、`variable.c:4625-4644` |
| shape 观测与回收 | `vm.c:879-915`、`ext/objspace/objspace_dump.c:933-940` |

<details markdown="1">
<summary>English</summary>

This map pins the modern implementation to `ruby/ruby@e83592ba14` (`ruby 4.1.0dev`, 2026-11-02) and orders the reading path by topic:

1. **`shape.h`** — the 32-bit layout comment, `rb_shape`, the transition tree global, capacity/slot macros, and `RSHAPE_INDEX`.
2. **`shape.c`, first half** — `Init_default_shapes` (mmap, root, OBJ_ID root), `shape_alloc` (CAS id allocation, exhaustion), `rb_shape_alloc_new_child` (capacity growth, ancestor index), `get_next_shape_internal` (tagged single child, upgrade to `id_table`), and the limit/variation warning checks.
3. **`shape.c`, second half** — add/remove ivar transitions, the `SHAPE_OBJ_ID` transition, `rb_shape_get_iv_index_with_hint`, ivar lookup, and the red-black ancestor cache.
4. **Object header + inline cache** — `RBASIC_SHAPE_ID` and set helpers, packed read/write caches, `vm_getivar`/`vm_setivar` fast paths in `vm_insnhelper.c`, and the cold write paths in `variable.c`.
5. **Capacity, GC and flags** — allocation sizing from `max_iv_count`, marking by layout bit, compaction re-embedding, freeze/object_id/complex transitions.
6. **Classes and complex fallback** — `rb_classext_struct` fields, `rb_obj_shape_id` composition, `class_ivar_set` mirroring, and `rb_ivar_get_at`.
7. **JIT, observability, tests** — YJIT shape guards, `RubyVM.stat(:next_shape_id)`, `ObjectSpace.dump_shapes`, and `test/ruby/test_shapes.rb`.

A final mapping table ties each proposal topic (global tree, IC key, 16→32 bits, frozen, mmap, class ivars, diagnostics) to the exact files and lines.

</details>

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@e83592ba14`](https://github.com/ruby/ruby/tree/e83592ba14)（`ruby 4.1.0dev`，2026-11-02）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `shape.h` | L23-L37、L86-L92、L99-L107、L109-L123、L135-L139、L154-L172、L178-L188、L240-L259、L328-L364、L391-L414、L504-L507、L510-L523、L542-L546、L595-L665、L667-L693 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/shape.h#L23-L37) |
| `shape.c` | L23-L34、L402-L421、L437-L451、L481-L503、L525-L553、L555-L624、L626-L690、L692-L710、L712-L726、L754-L803、L786-L799、L827-L861、L863-L891、L893-L907、L923-L977、L980-L1048、L1602-L1670、L1672-L1716 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/shape.c#L23-L34) |
| `include/ruby/internal/core/rbasic.h` | L58-L62、L94-L96 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/core/rbasic.h#L58-L62) |
| `insns.def` | L207-L230 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/insns.def#L207-L230) |
| `vm_insnhelper.c` | L1242-L1384、L1254-L1275、L1291、L1390-L1412、L1426-L1455、L1457-L1482、L1484-L1522、L1620-L1645 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_insnhelper.c#L1242-L1384) |
| `variable.c` | L1599-L1642、L1652-L1685、L1704-L1715、L1973-L1997、L1999-L2057、L2098-L2125、L4625-L4644 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/variable.c#L1599-L1642) |
| `gc.c` | L1174-L1183、L1289-L1330、L2416-L2433、L3940-L3956、L4820-L4847 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc.c#L1174-L1183) |
| `internal/class.h` | L39-L85 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/class.h#L39-L85) |
| `yjit/src/codegen.rs` | L2905-L2909、L2929-L3017、L3187-L3346 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/yjit/src/codegen.rs#L2905-L2909) |
| `vm.c` | L879-L915 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm.c#L879-L915) |
| `ext/objspace/objspace_dump.c` | L414-L418、L830-L876、L933-L940 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/ext/objspace/objspace_dump.c#L414-L418) |
| `test/ruby/test_shapes.rb` | L120-L176、L254-L303、L701-L782、L1034-L1080 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/test/ruby/test_shapes.rb#L120-L176) |

<!-- source-index:end -->

## 参考

- [Feature #18776: Object Shapes](https://bugs.ruby-lang.org/issues/18776)（含 #note-1 至 #note-27 的实现更新与评审）
- [合入提交 9ddfd2ca004d1952be79cf1b84c52c79a55978f4](https://github.com/ruby/ruby/commit/9ddfd2ca004d1952be79cf1b84c52c79a55978f4)
- 原始提案引用的背景：
  - [Chris Seaton — RubyKaigi 2021 Keynote](https://rubykaigi.org/2021-takeout/presentations/chrisgseaton.html)
  - [Maxime Chevalier-Boisvert — RubyKaigi 2021 talk（YJIT 与 object shapes 部分）](https://www.youtube.com/watch?v=PBVLf3yfMs8&t=1100s)
  - [Self: The Power of Simplicity / Self implementation bibliography](https://bibliography.selflanguage.org/_static/implementation.pdf)
  - [TruffleRuby](https://github.com/oracle/truffleruby) · [V8](https://v8.dev/)
- 站内实现笔记：[CRuby 的实例变量存在哪](/posts/cruby-ivar-shape-fields/) · [CRuby shape 系统的边界](/posts/cruby-shape-system/) · [CRuby 内部术语地图](/posts/cruby-internals-glossary/)
