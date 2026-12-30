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
Jemma 在 RubyConf AU 2023 的同一主题演讲里给了修复后的实测：YJIT 的 ivar get 相对解释器从 **3.76x 提升到 5.42x**，相对 shape 前的 YJIT 约快 **45%**。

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

Update #13 posted YJIT-bench results with regressions (e.g. `getivar` interp/yjit from 9.95 to 1.01). Maxime suggested a draft PR and checking for side exits. The team first realized they had benchmarked in debug mode; in release mode, setting class ivars was indeed slower: YJIT calls out to `rb_vm_setinstancevariable`, and the new C code spilled values to the stack. Maxime suspected `getivar` side exits more than the spills. Update #25 reports the fix: YJIT's ivar guard went from **3 comparisons + 4 memory reads** to **1 comparison + 1 memory read**. In the RubyConf AU 2023 version of the talk, Jemma gives the post-fix numbers: YJIT's ivar get goes from **3.76x to 5.42x** faster than the interpreter, about **45% faster** than pre-shapes YJIT.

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

RubyConf AU 2023 的演讲还补了两个 issue 数字里不太显眼的收益：

- **3.1 分配对象时要先把内联槽填成 `Qundef`**（`instance_variables` 靠扫描非 undef 槽判断哪些 ivar 存在）；shape 树本身已经描述了完整字段链，3.2 之后不再需要这轮填充。现代源码里只剩 `RUBY_DEBUG` 构建在分配后做 `ptr[i] = Qundef` 的检查性初始化（`gc.c:1301-1314`）。
- **容量与变量宽度分配（VWA）的 size pool 是 shape 的一部分**：同一个 shape 保证内嵌/外挂与槽布局一致，JIT 才能省掉额外的布局检查；演讲里把这一点和 YJIT 的 ivar get 汇编变短直接联系起来。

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

The RubyConf AU 2023 talk adds two less obvious benefits not visible in the issue numbers: in Ruby 3.1, object allocation filled inline slots with `Qundef` so `instance_variables` could scan for non-undef slots; with shapes the field chain is already known, so 3.2 drops that initialization (modern source only keeps a debug-only `ptr[i] = Qundef` check under `RUBY_DEBUG`, `gc.c:1301-1314`). And the capacity/size pool from variable-width allocation is encoded in the shape, which guarantees the same embedded/extended layout for equal shapes and lets JITs omit extra layout checks.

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

反过来的建议也值得记：RubyConf AU 2023 的 Q&A 里有人问，要不要把 `if/else` 里两种不同顺序的 ivar 赋值改成统一顺序；Jemma 的回答是**不要只为了 shape 去改**——如果改完确实更好读、更好维护，那是代码质量的理由；单纯为了 shape 硬凑顺序不值得。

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

A related counterpoint from the RubyConf AU 2023 Q&A: asked whether to reorder ivar assignments in an `if/else` to unify shapes, Jemma said **not to change code just for shapes** — if the reordered version is genuinely clearer and easier to maintain, that is the reason to change it, not shape-friendliness alone.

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

- 前史（2020-05，Boulder Ruby）：[Don't @ me! Instance Variable Performance in Ruby](https://www.youtube.com/watch?v=HEFBDqly4ms)（Aaron Patterson，1:53:24，含问答；RubyKaigi Takeout 2020 的场次页见 [speakers#tenderlove](https://rubykaigi.org/2020-takeout/speakers#tenderlove)）。从一个“很奇怪的 benchmark”（约 8:55）讲到当时的实例变量实现：`T_OBJECT` 的字段表、编译产物里的 inline cache（约 1:04）、以及他提的提速补丁（约 1:18）——shape 要解决的就是这一堆。**注意**：RubyKaigi 官方频道标为 “Don't @ me!” 的两个上传（[EN](https://www.youtube.com/watch?v=4ysxA8DDplQ)、[JA](https://www.youtube.com/watch?v=iDW93fAp2I8)）的画面和字幕实际是《Reducing Memory by Using More Memory: Concurrent Compaction in Ruby》（GC compaction），不是这场 ivar 演讲；这场只找到 Boulder Ruby 这份录像。
- [RubyKaigi 2022 — Implementing Object Shapes in CRuby](https://rubykaigi.org/2022/presentations/jemmaissroff.html)（Jemma Issroff；页面带 [录像](https://www.youtube.com/watch?v=So-KvN3p-eE) 与 [Slides](https://docs.google.com/presentation/d/1tVWltL9-jcrPuTrxjGz1YAxqnYnZ8z1_ipYms6HWSfw/edit)）。讲 CRuby 的 shape 实现、为什么做、实现细节。
- [EuRuko 2022 — Implementing Object Shapes in CRuby](https://2022.euruko.org/schedule/day-1/jemma-issroff/)：同一主题的 EuRuko 场次页面。
- [RubyConf AU 2023 — Implementing Object Shapes for CRuby](https://www.youtube.com/watch?v=0lg9Y8gj3FI)（Jemma Issroff，34:38）。Ruby 3.2 发布后的版本：前半用「3.1 的类级 ivar 名表 + 类作缓存 key」对照 shape 树，后半讲 frozen 检查移出快路径、去掉对象分配时的 `Qundef` 填充、容量/size pool 对 YJIT 的意义，以及 YJIT ivar get 相对解释器 3.76x → 5.42x（相对 shape 前约 +45%）的实测。注意它是 3.2 时代录像：当时 frozen 还是「走 frozen edge 建新节点」，和 §六 里 4.1 的 frozen 位不同。
- [RubyConf 2022 — Don't @ me! Faster Instance Variables with Object Shapes](https://www.youtube.com/watch?v=ZaHd5MDJRBw)（Aaron Patterson，33:59，Confreaks 录像）。合入后的走查，和 Jemma 的三场互为对照：root shape → edge 的转移、inline cache 以 shape ID 为 key（19:36）、frozen 与 extended 各走一条 shape 转移（23:09、29:50）；结尾数字与 Jemma AU 2023 是同一组——相对 shape 前的 YJIT 快约 45%，JIT 相对解释器读 ivar 从 3.7x 变成 5.4x（33:10–33:34）。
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

- Background, 2020-05 (Boulder Ruby): [Don't @ me! Instance Variable Performance in Ruby](https://www.youtube.com/watch?v=HEFBDqly4ms) (Aaron Patterson, 1:53:24 with Q&A; the RubyKaigi Takeout 2020 session page is [speakers#tenderlove](https://rubykaigi.org/2020-takeout/speakers#tenderlove)). Starts from a very strange benchmark (~8:55), walks the ivar implementation of the time — the `T_OBJECT` field table, the inline cache in compiled code (~1:04) — and closes with the speed-up patch he proposed (~1:18); this is the pile of problems Object Shapes was meant to solve. **Caveat**: the two RubyKaigi channel uploads titled “Don't @ me!” ([EN](https://www.youtube.com/watch?v=4ysxA8DDplQ), [JA](https://www.youtube.com/watch?v=iDW93fAp2I8)) actually play “Reducing Memory by Using More Memory: Concurrent Compaction in Ruby” (GC compaction) — frames and captions both confirm it; the Boulder Ruby recording is the only one found for this ivar talk.
- [RubyKaigi 2022 — Implementing Object Shapes in CRuby](https://rubykaigi.org/2022/presentations/jemmaissroff.html) (Jemma Issroff; page includes [video](https://www.youtube.com/watch?v=So-KvN3p-eE) and [slides](https://docs.google.com/presentation/d/1tVWltL9-jcrPuTrxjGz1YAxqnYnZ8z1_ipYms6HWSfw/edit)).
- [EuRuko 2022 — Implementing Object Shapes in CRuby](https://2022.euruko.org/schedule/day-1/jemma-issroff/): same talk at EuRuko.
- [RubyConf AU 2023 — Implementing Object Shapes for CRuby](https://www.youtube.com/watch?v=0lg9Y8gj3FI) (Jemma Issroff, 34:38). Recorded after Ruby 3.2 shipped: compares 3.1's class-level ivar-name table/cache keyed on class with shape trees, then covers moving the frozen check off the fast path, removing allocation-time `Qundef` filling, what capacity/size pools mean for YJIT, and YJIT ivar get improving from 3.76x to 5.42x faster than the interpreter (~45% faster than pre-shapes YJIT). Caveat: it is a 3.2-era recording where frozen still created a new shape via a frozen edge, unlike the 4.1 frozen bit in §6.
- [RubyConf 2022 — Don't @ me! Faster Instance Variables with Object Shapes](https://www.youtube.com/watch?v=ZaHd5MDJRBw) (Aaron Patterson, 33:59, Confreaks). The post-merge walkthrough, a good companion to Jemma's talks: root shape → edge transitions, inline cache keyed by shape ID (19:36), frozen and extended each taking their own shape transition (23:09, 29:50); the closing numbers match Jemma's AU 2023 talk — YJIT ~45% faster than pre-shapes YJIT, and JIT vs interpreter ivar reads going from 3.7x to 5.4x (33:10–33:34).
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

### 9.0 实验准备：三个观测钩子和一个读完整 32 位的 helper

`ObjectSpace.dump(obj)` 里的 `"shape_id"` 只打印 `rb_obj_shape_id(obj) & SHAPE_ID_OFFSET_MASK`（`ext/objspace/objspace_dump.c:414-418`），也就是只有低 19 位的节点下标；要看容量、frozen、layout 得自己读 `RBasic.flags` 高 32 位。下面这个 64 位平台的小 helper 会贯穿 §9.1-§9.7：

```ruby
require 'objspace'
require 'fiddle'

def full_shape_id(obj)
  addr = Integer(ObjectSpace.dump(obj)[/"address":"(0x[0-9a-f]+)"/, 1])
  flags = Fiddle::Pointer.new(addr)[0, 8].unpack1("Q")
  flags >> 32
end

def decode_shape_id(id)
  {
    offset: id & ((1 << 19) - 1),        # 0-18
    capacity: (id >> 19) & 0x7f,          # 19-25
    complex: (id >> 26) & 1,              # 26
    frozen: (id >> 27) & 1,               # 27
    object_id: (id >> 28) & 1,            # 28
    layout: %w[robject rclass extended other][(id >> 29) & 3], # 29-30
  }
end

def describe(id)
  d = decode_shape_id(id)
  format("0x%08x offset=%d cap=%d complex=%d frozen=%d object_id=%d layout=%s",
         id, d[:offset], d[:capacity], d[:complex], d[:frozen], d[:object_id], d[:layout])
end
```

> 32 位平台没有"flags 高 32 位"这回事：`RBASIC_SHAPE_ID_FIELD` 为 1，`RBasic` 多一个独立的 `shape_id` 字段（`include/ruby/internal/core/rbasic.h:58-62`、`include/ruby/internal/core/rbasic.h:94-96`），上面的 helper 只适用于 64 位。本文输出都在 `x86_64-linux` 的 `ruby 4.1.0dev (2026-11-02 e83592ba14) +PRISM`（与源码同一 commit）上跑出；**shape 树是全局的**，`require` 的库会先占掉若干节点，所以不同进程里绝对 offset 会变，观察相对变化和 `since:` 输出才有意义。

### 9.1 第一站：`shape.h`——先认清那 32 位

先读 `shape.h:23-37` 的位图注释和 `shape.h:41-78` 的掩码定义。32 位从低到高是六段：

| 位 | 掩码/标志 | 含义 |
| --- | --- | --- |
| 0-18 | `SHAPE_ID_OFFSET_MASK` | `rb_shape_tree.shape_list` 的下标；`SHAPE_BUFFER_SIZE = 1 << 19`，共 524,288 个槽，最大值 `MAX_SHAPE_ID` 是 `shape.c:33` 的哨兵值减一 |
| 19-25 | `SHAPE_ID_CAPACITY_MASK` | 对象当前的内嵌槽容量（7 位，最大 127） |
| 26 | `SHAPE_ID_FL_COMPLEX` | 已退化成 `st_table` |
| 27 | `SHAPE_ID_FL_FROZEN` | 冻结（或 shareable），写路径拒绝修改 |
| 28 | `SHAPE_ID_FL_HAS_OBJECT_ID` | 走过 `SHAPE_OBJ_ID` 转移、字段 0 被 `object_id` 占用 |
| 29-30 | `SHAPE_ID_LAYOUT_MASK` | 0=`robject`、1=`rclass`、2=`extended`、3=`other` |

`rb_shape` 节点只有 7 个字段（`shape.h:109-123`），读源码时可以把它们分成三组：

- **树结构**：`edges`（0、低位打了 `1` 标记的单孩子指针、或 `id_table`）、`edge_name`（进入本节点的 ivar ID）、`parent_offset`（父节点下标）、`type`（`SHAPE_ROOT` / `SHAPE_IVAR` / `SHAPE_OBJ_ID`）。`RSHAPE(shape_id)` 就是拿低 19 位下标去全局数组里取节点（`shape.h:273-279`）。
- **布局**：`next_field_index` 是沿这条链一共插入的字段数，`capacity` 是走到这个节点至少需要多少槽。根节点 `next_field_index=0`，`ROOT_SHAPE_WITH_OBJ_ID=1` 的节点 `next_field_index=1`（`shape.c:1654-1669`）。
- **查询加速**：`ancestor_index` 指向祖先红黑树里的条目，字段数 ≥ 10 后才建（`shape.c:32`、`shape.c:481-503`）。

宏层面的对应关系是：`RSHAPE_LEN(shape_id)` 返回 `next_field_index`，`RSHAPE_INDEX(shape_id)` 返回 `len - 1`（`shape.h:391-414`）。所以"第 n 个插入的 ivar 下标是 n-1"不是约定，而是这行减法；有 `object_id` 时它占掉字段 0，后续 ivar 的 `len` 整体 +1、下标也整体 +1。`shape.h:328-364` 则把容量位换算成 slot 字节数：`sizeof(RBasic) + capacity * sizeof(VALUE)`。

**实验 9.1：一个对象的 32 位怎么变**

（下面每段代码都接着 9.0 的 helper 运行。）

```ruby
o = Object.new
puts "empty  #{describe(full_shape_id(o))}"
o.instance_variable_set(:@a, 1)
puts "@a     #{describe(full_shape_id(o))}"
o.instance_variable_set(:@b, 2)
puts "@a,@b  #{describe(full_shape_id(o))}"
o.freeze
puts "frozen #{describe(full_shape_id(o))}"
x = Object.new
before = full_shape_id(x)
x.object_id
puts "object_id:"
puts "  before #{describe(before)}"
puts "  after  #{describe(full_shape_id(x))}"
```

本机输出：

```text
empty  0x00100000 offset=0 cap=2 complex=0 frozen=0 object_id=0 layout=robject
@a     0x00100009 offset=9 cap=2 complex=0 frozen=0 object_id=0 layout=robject
@a,@b  0x0010000a offset=10 cap=2 complex=0 frozen=0 object_id=0 layout=robject
frozen 0x0810000a offset=10 cap=2 complex=0 frozen=1 object_id=0 layout=robject
object_id:
  before 0x00100000 offset=0 cap=2 complex=0 frozen=0 object_id=0 layout=robject
  after  0x10100001 offset=1 cap=2 complex=0 frozen=0 object_id=1 layout=robject
```

怎么读：

- `Object.new` 是 `0x00100000`：`offset=0` 指向根节点，`cap=2` 来自 32 字节 slot（16 字节 `RBasic` + 2×8 字节）。**空对象的 shape 不是 0，而是 0x00100000**——容量位是对象自己的属性。
- 加 `@a`、`@b` 时只有 `offset` 从 0 → 9 → 10 跳；`cap` 不变，说明它们复用同一个 32 字节对象槽。offset 的绝对值从 9 开始是因为启动时 `require` 已经建了若干节点。
- `freeze` 从 `0x0010000a` 变成 `0x0810000a`：只有 bit 27（`0x08000000`）翻转，节点下标还是 10。4.1 的 frozen 是一位标志；2022 提案里它还是树上的节点/根，3.3/3.4 也还是会建新节点（对比见 [shape 系统的边界](/posts/cruby-shape-system/)）。
- 调 `object_id` 从 `0x00100000` 变成 `0x10100001`：bit 28 置位（`0x10000000`），同时 offset 跳到 1，因为 `SHAPE_OBJ_ID` 是 root 的第一条边、占掉字段 0。

### 9.2 第二站：`shape.c` 前半——全局树怎么长出来

- **初始化**（`shape.c:1602-1670`）：`Init_default_shapes` 先算 `max_capacity = (rb_gc_max_allocation_size() - sizeof(RBasic)) / sizeof(VALUE)` 并截到 `SHAPE_ID_CAPACITY_MAX=127`；`HAVE_MMAP` 下 `mmap` 映射 `SHAPE_BUFFER_SIZE * sizeof(rb_shape_t)` 的 `shape_list`，以及 `REDBLACK_CACHE_SIZE` 的祖先缓存区。接着创建根节点（`capacity=0`、`type=SHAPE_ROOT`、offset 0），再用内部 ID `id_object_id` 在根下建第一个孩子（`SHAPE_OBJ_ID`，offset 1）。这就是提案 note #25 里"用 mmap 按需分配 shape 列表"的落地：虚拟地址预留 524k 个槽，物理页用到才映射。
- **分配节点**（`shape.c:437-451`、`shape.c:512-523`）：`shape_alloc` 用 CAS 递增全局 `shape_next_id`，超过 `MAX_SHAPE_ID` 返回 NULL（形状用尽，调用方转 complex）；`rb_shape_alloc_new_child` 在 `next_field_index >= capacity` 时用 `shape_grow_capa` 算下一个 size class 的容量，并把 `next_field_index` 设为 parent+1；`next_field_index > ANCESTOR_CACHE_THRESHOLD`（10）时把祖先链插进红黑树。
- **找边/建边**（`shape.c:626-690`）：`get_next_shape_internal` 先看 `shape->edges`。为 0 时直接写 `TAG_SINGLE_CHILD(new_shape)`（指针最低位置 1）；只有一个孩子时比较 `child->edge_name == id`，命中即返回；有第二个孩子时把单孩子指针升级成 `rb_managed_id_table_new(2)`，插入旧孩子和新孩子。多孩子后哈希查找；没找到且 `new_variations_allowed` 为真才建新节点，否则返回 NULL。多 Ractor 路径（`shape.c:555-624`）对 `edges` 做 CAS，失败就 `goto retry`，并且复制 `id_table` 而不是原地改。
- **上限、计数与警告**（`shape.c:754-803`）：`shape_get_next` 先检查 `next_field_index >= rb_shape_max_capacity()`（127）返回 NULL；再算 `allow_new_shape = RCLASS_VARIATION_COUNT(klass) < SHAPE_MAX_VARIATIONS`；新节点建出来后会更新 `RCLASS_MAX_IV_COUNT(klass)`（决定以后该类实例分配多大，见 §9.5），`variation_created` 为真时递增 `variation_count`，达到 8 且开了 `-W:performance` 就打那条建议在 `initialize` 里按固定顺序定义 ivar 的警告。

**实验 9.2：全局树共享与分叉**

```ruby
require 'json'

def nodes(since)
  ObjectSpace.dump_shapes(output: :string, since: since).lines.map do |line|
    s = JSON.parse(line)
    { id: s["id"], type: s["shape_type"], edge: s["edge_name"], parent: s["parent_id"] }
  end
end

start = RubyVM.stat(:next_shape_id)
class User; end
class Product; end

u0 = User.new
puts "start=#{start} User.new new=#{nodes(start).inspect}"

n = RubyVM.stat(:next_shape_id)
u1 = User.new
u1.instance_variable_set(:@demo_name, "Alice")
puts "@demo_name new=#{nodes(n).inspect}"

n = RubyVM.stat(:next_shape_id)
u1.instance_variable_set(:@demo_age, 32)
puts "@demo_age new=#{nodes(n).inspect}"

n = RubyVM.stat(:next_shape_id)
u2 = User.new
u2.instance_variable_set(:@demo_name, "Bob")
u2.instance_variable_set(:@demo_age, 25)
puts "u2 same order new=#{nodes(n).inspect}"

n = RubyVM.stat(:next_shape_id)
p1 = Product.new
p1.instance_variable_set(:@demo_price, 100)
puts "Product @demo_price new=#{nodes(n).inspect}"
```

输出：

```text
start=13 User.new new=[]
@demo_name new=[{id: 13, type: "IVAR", edge: "@demo_name", parent: 0}]
@demo_age new=[{id: 14, type: "IVAR", edge: "@demo_age", parent: 13}]
u2 same order new=[]
Product @demo_price new=[{id: 15, type: "IVAR", edge: "@demo_price", parent: 0}]
```

怎么读：

1. `User.new` 不产生 shape 节点：类本身不在创建实例时生成 ivar 的形状，第一次 `instance_variable_set` 才走 `get_next_shape_internal`。
2. `@demo_name` 从 root（id 0）长出新孩子 13，`edge_name` 是 `@demo_name`，`shape_type` 是 `IVAR`。
3. `@demo_age` 挂在 13 下面成为 14，`parent_id=13`——插入顺序就是链上的深度。
4. 第二个 `User` 按相同顺序写入时，`nodes(n)` 是空的，两个对象都落在节点 14。树是**全局**的，共享只看 ivar 顺序，不看类。
5. `Product` 的 `@demo_price` 也从 root 分叉，得到另一个孩子 15，和 13 是兄弟。

注意 `ObjectSpace.dump_shapes` 只给节点下标和边名，不给容量/frozen 那些对象自己的位；这正说明"节点描述字段顺序，`shape_id` 高位描述对象属性"。

### 9.3 第三站：`shape.c` 后半——转移、查询与退化

- **加 ivar**（`shape.c:893-907`）：`rb_obj_shape_transition_add_ivar` 取对象当前 shape，先经 `obj_get_owner_class`（`shape.c:805-825`）找"哪个类的 variation_count 要加"——普通对象用 `rb_obj_class`，类/模块的 `imemo_fields` 用其单例类；然后 `shape_get_next(RSHAPE(shape), SHAPE_IVAR, klass, id, true)`。成功时返回 `SHAPE_ID(next_shape, original_shape_id)`：低位换成新节点下标，高位（capacity/layout/object_id/frozen）保持原样（`shape.c:381-387`）。返回 NULL 时调用 `rb_shape_transition_complex`（`shape.h:510-523`），把 shape 变成 `ROOT_COMPLEX_SHAPE_ID`、保留 layout/capacity/object_id。
- **删 ivar**（`shape.c:827-861`、`shape.c:863-891`）：`remove_shape_recursive` 沿着 `parent_offset` 找到目标 ivar 的节点，返回它的父节点；递归 unwind 时对路径上剩下的每个 ivar 重新 `shape_get_next`，重建一条不含被删 ivar 的链。`variable.c:1744-1793` 再按 `RSHAPE_INDEX(removed_shape)` 把后面的字段 `MEMMOVE` 左移一格；如果移动后字段数等于对象的 embedded capacity，会立刻把字段从 `imemo_fields` 拷回对象体内并改回 `robject` layout（`variable.c:1776-1787`）。所以"删一个 ivar 再按原名赋值"不是回到原下标，而是把它加到链尾。
- **object_id**（`shape.c:692-710`、`shape.c:712-726`）：`rb_shape_transition_object_id` 在 root 下找/建 `SHAPE_OBJ_ID` 边（root 的第一条边，固定占字段 0），成功后置 `HAS_OBJECT_ID` 位；`rb_shape_object_id` 反向从当前链找到那个节点，供 `object_id_get` 读取字段 0。之后的 ivar 下标全部 +1。
- **查下标**（`shape.c:923-1048`）：`rb_shape_find_ivar` 先查祖先红黑树（`ancestor_index && next_field_index >= 10`），查到就返回最近的定义节点；否则沿 `parent_offset` 线性回溯 `shape_find_ivar`。`rb_shape_get_iv_index` 取该节点的 `RSHAPE_INDEX`（`len-1`）。给 IC miss 用的 `rb_shape_get_iv_index_with_hint` 会带着上次缓存的 `(index, shape_offset)` 提示：先让当前节点和 hint 节点各自上爬，找到共同祖先就直接用 hint 里的下标；它只允许走 `ANCESTOR_SEARCH_MAX_DEPTH=2` 层（有祖先缓存时），避免 hint 离得太远反而更慢。
- **退化**：`shape_get_next` 返回 NULL 时，add 走 complex transition；`variable.c:1704-1715` 的 `rb_obj_convert_too_complex` 会把现有字段搬进 `st_table` 并把 layout 改成 `extended`。`SHAPE_MAX_VARIATIONS` 的计数在类上（`internal/class.h:78`），不是对象上。

**实验 9.3：顺序、删除与前进下标**

```ruby
def show(label, obj)
  puts format("%-13s %s ivars=%s", label, describe(full_shape_id(obj)), obj.instance_variables.inspect)
end

class A; def initialize; @a = 1; @b = 2; end; end
class B; def initialize; @b = 1; @a = 2; end; end
show("A(@a,@b)", A.new)
show("B(@b,@a)", B.new)

r = Object.new
%i[@a @b @c].each { |iv| r.instance_variable_set(iv, 1) }
show("before remove", r)
r.remove_instance_variable(:@b)
show("remove @b", r)
r.instance_variable_set(:@b, 2)
show("re-add @b", r)
```

输出：

```text
A(@a,@b)      0x0010000a offset=10 cap=2 complex=0 frozen=0 object_id=0 layout=robject ivars=[:@a, :@b]
B(@b,@a)      0x0010000c offset=12 cap=2 complex=0 frozen=0 object_id=0 layout=robject ivars=[:@b, :@a]
before remove 0x4010000d offset=13 cap=2 complex=0 frozen=0 object_id=0 layout=extended ivars=[:@a, :@b, :@c]
remove @b     0x0010000e offset=14 cap=2 complex=0 frozen=0 object_id=0 layout=robject ivars=[:@a, :@c]
re-add @b     0x4010000f offset=15 cap=2 complex=0 frozen=0 object_id=0 layout=extended ivars=[:@a, :@c, :@b]
```

怎么读：

- `A` 和 `B` 是两次不同的分叉：`@a,@b` 得到节点 10，`@b,@a` 得到节点 12；类不同倒无所谓，顺序不同就一定是不同节点。
- `r` 有 3 个 ivar 时因为 embedded capacity=2，第 3 个字段放到 `imemo_fields`，layout 位从 `robject`（0）变成 `extended`（2），所以 shape 以 `0x4...` 开头。
- 删掉 `@b` 后节点变成 14、字段数回到 2，对象立刻重新内嵌（layout 回到 `robject`，`0x001...`）；`instance_variables` 的顺序从 `[:@a, :@b, :@c]` 变成 `[:@a, :@c]`。
- 再写 `@b` 时它被放到链尾，顺序是 `[:@a, :@c, :@b]`，shape 节点 15、layout 又是 `extended`。`@b` 的值下标从 1 变成 2，这就是"不要把 `remove_instance_variable` 放在热路径上"的源码依据。

### 9.4 第四站：对象头与 inline cache——`shape.h` + `vm_insnhelper.c` + `variable.c`

- **对象头里的 32 位**：64 位平台 `SHAPE_FLAG_SHIFT = 64 - 32 = 32`、`SHAPE_FLAG_MASK` 保留低 32 位 flags（`shape.h:96-98`）；`RBASIC_SHAPE_ID` 就是 `RBASIC(obj)->flags >> 32`（`shape.h:154-164`），`RBASIC_SHAPE_ID_FOR_READ` 再按 `SHAPE_ID_READ_ONLY_MASK` 清掉 `FROZEN|CAPACITY|HAS_OBJECT_ID|LAYOUT`（`shape.h:166-172`、`shape.h:86-92`）。写回有两条路：`RBASIC_SET_FULL_SHAPE_ID` 覆盖整 32 位（`shape.h:178-188`），`RBASIC_SET_SHAPE_ID` 只覆盖语义位、保留当前对象的 `LAYOUT|CAPACITY` 私有位（`shape.h:250-259`）。这个区分是 §9.6 类 shape 镜像的关键，也让 GC compaction 改容量时不会把节点语义冲掉。32 位平台则走 `RBasic` 额外字段（`include/ruby/internal/core/rbasic.h:58-62`、`include/ruby/internal/core/rbasic.h:94-96`）。
- **两个 64 位 IC 缓存**：`rb_getivar_cache` 打包 `{ attr_index_t index; shape_id_t shape_offset; }`，`rb_setivar_cache` 打包 `{ index; source_shape_offset; dest_shape_offset; }`（`shape.h:595-665`）。`rb_setivar_cache_revalidate` 做三件事：把当前 shape 用 `SHAPE_ID_WRITE_MASK` 规范化（保留 frozen，清掉 capacity/object_id/layout）后与 `source_shape_offset` 比较；检查 `cache.index < RSHAPE_CAPACITY(fields_shape_id)`（容量不够就强制走慢路径搬家）；命中则返回 `rb_shape_transition_offset(shape_id, cache.dest_shape_offset)`，即保留当前 flags、只换节点下标（`shape.h:667-693`）。注意缓存里存的是 **offset**（19 位节点下标），不是完整 `shape_id`；完整 shape 的比较只在 JIT 里出现。
- **读快路径** `vm_insnhelper.c:1242-1384`：先按类型选 `fields_obj`（`T_OBJECT` 用 `ROBJECT_FIELDS_OBJ(obj)`，`T_CLASS/T_MODULE` 用 `RCLASS_WRITABLE_FIELDS_OBJ(obj)`），再取 `RBASIC_SHAPE_ID_FOR_READ(fields_obj)` 和 `rb_imemo_fields_ptr(fields_obj)`。解包 IC 后 `cache.shape_offset == shape_id` 一次比较（`vm_insnhelper.c:1286-1296`）：命中时 `cache.index == ATTR_INDEX_NOT_SET` 表示该 ivar 不存在、返回默认值，否则直接 `ivar_list[cache.index]`。miss 时若 complex 走 `st_lookup`；否则 `rb_shape_get_iv_index_with_hint` 查树，把新 `(shape_offset,index)` 写成 `rb_getivar_cache_pack`，找不到则写 `(shape_id, ATTR_INDEX_NOT_SET)` 让下次命中"确定不存在"。
- **写快路径** `vm_insnhelper.c:1620-1645` 和 `vm_insnhelper.c:1484-1522`：`vm_setivar` 只处理 `T_OBJECT` 的命中路径——校验 `rb_setivar_cache` 后直接把值写进 `rb_imemo_fields_ptr(fields_obj)[cache.index]`，若 shape 变了同时更新 `obj` 和可能分离的 `fields_obj` 的 shape（`vm_insnhelper.c:1499-1506`）；非 `T_OBJECT` 分别走 `vm_setivar_class`（`vm_insnhelper.c:1426-1455`）和 `vm_setivar_default`（`vm_insnhelper.c:1457-1482`）。miss 的 `vm_setivar_slowpath`（`vm_insnhelper.c:1390-1412`）调用 `rb_ivar_set_index` 完成真正的加 ivar/搬家，记下 `previous_shape_id` 和 `next_shape_id`，只要不是 complex 就打包新的 `rb_setivar_cache` 写回指令的 IVC 槽。
- **冷路径的四种走法**（`variable.c:1599-1642`、`variable.c:1973-2057`）：`rb_ivar_lookup` 是无 IC 的查值；`obj_field_set` 按 `target_shape_id` 的 index 与当前 `RSHAPE_LEN` 比较——`index < len` 覆盖已有槽；`index == len == capacity` 追加到当前 `imemo_fields`/内嵌槽；`index >= capacity` 走 `imemo_fields_copy_append` 换更大的 `fields_obj` 并把 layout 改成 `extended`；complex 则退到 `st_insert`。

**实验 9.4：子类共享同一个 shape 与字节码里的 IC 槽**

```ruby
class Hoge
  def initialize; @a = 1; @b = 2; end
end
class Fuga < Hoge; end

h = Hoge.new
f = Fuga.new
puts "Hoge.new: #{describe(full_shape_id(h))}"
puts "Fuga.new: #{describe(full_shape_id(f))}"
puts "same shape_id? #{full_shape_id(h) == full_shape_id(f)}"

puts "--- ISeq ---"
puts RubyVM::InstructionSequence.compile(<<~'CODE').disasm
  class Foo
    def initialize; @a = 1; @b = 2; end
    def a; @a; end
  end
CODE
```

本机输出（节选）：

```text
Hoge.new: 0x0010000a offset=10 cap=2 complex=0 frozen=0 object_id=0 layout=robject
Fuga.new: 0x0010000a offset=10 cap=2 complex=0 frozen=0 object_id=0 layout=robject
same shape_id? true
...
== disasm: #<ISeq:initialize@<compiled>:2 (2,2)-(2,37)>
0000 putobject_INT2FIX_1_                                             (   2)[LiCa]
0001 setinstancevariable                    :@a, <is:0>
0004 putobject                              2
0006 dup
0007 setinstancevariable                    :@b, <is:1>
0010 leave                                  [Re]

== disasm: #<ISeq:a@<compiled>:3 (3,2)-(3,16)>
0000 getinstancevariable                    :@a, <is:0>               (   3)[LiCa]
0003 leave                                  [Re]
```

怎么读：

- `Hoge.new` 和 `Fuga.new` 的完整 32 位 shape 都是 `0x0010000a`，尽管 `h.class` 和 `f.class` 不同。若沿用旧的"类指针 + class serial"缓存，`Fuga.new` 在 `Hoge#initialize` 的 IC 上会 miss；shape 方案只比一个整数，子类对象也能命中（对应提案 §2.2 的 `vm_ivar_init_subclass` 2.15x）。
- 反汇编里的 `<is:0>` / `<is:1>` 是每条指令自己的 IVC 内联缓存槽下标（`insns.def:207-230` 的 `(ID id, IVC ic)`）。缓存不是存在对象里，也不是存在类里，而是存在 ISeq/指令调用点；`initialize` 的 `@a` 和 `a` 里的 `@a` 各自有槽，但都能凭 shape 判断是否命中。

### 9.5 第五站：容量、内嵌与 GC——`variable.c` + `gc.c`

- **容量与 slot 大小**：`rb_shape_embedded_capacity` 从位 19-25 取容量（`shape.h:327-331`），`rb_shape_slot_size = sizeof(RBasic) + capacity * sizeof(VALUE)`（`shape.h:333-337`），`rb_shape_capacity_for_slot_size` 反过来把 slot 字节数换算成容量并截到 127（`shape.h:356-364`）。64 位上 `sizeof(RBasic)=16`，所以 32 字节 slot 恰好 2 个内嵌字段。
- **分配时先按类见过的最大字段数定槽**：`gc.c:1289-1330` 的 `rb_class_allocate_instance_capa` 用 `RCLASS_MAX_IV_COUNT(klass)`；如果超过 `rb_shape_max_capacity()` 直接 `class_allocate_complex_instance`，否则算 `robject_embedded_size(max_iv_count)` 调 `rb_newobj_of_with_shape(klass, T_OBJECT, rb_shape_transition_robject(0), size)`。`newobj_body` 在拿到 GC 实际 size class 后用 `rb_shape_transition_slot_size` 改写 capacity 位再写入对象头（`gc.c:1174-1183`）。`RCLASS_MAX_IV_COUNT` 是 `shape_get_next` 里随新 shape 的 `next_field_index` 增大的（`shape.c:781-784`），所以**同一个类的第一个实例可能小，后面实例会更大**；在 `initialize` 里顺序定义全部 ivar 会让后续实例一开始就有足够内嵌槽（提案里"固定顺序"的机制层理由）。
- **内嵌 ↔ 外挂**：写路径见 `variable.c:1999-2057`；第 3 个 ivar 超过 capacity 后 `imemo_fields_copy_append` 分配 `imemo_fields`，`RBASIC_SET_FULL_SHAPE_ID(obj, rb_shape_transition_layout(target, SHAPE_ID_LAYOUT_EXTENDED))` 把 layout 改成 extended。反向有两处：删 ivar 后字段数降到内嵌容量时，`variable.c:1776-1787` 立即收回对象体内；GC compaction 搬动对象时如果新 slot 够大，`gc.c:4820-4847` 也会收回字段并改回 `robject`。GC 标记只需看 layout 位：embedded 循环标 `as.ary[0..len)`，extended 只标 `as.extended` 这个 `imemo_fields`（`gc.c:3940-3956`）。
- **freeze 与 object_id 的位**：`rb_obj_freeze_inline` 同时置 `RUBY_FL_FREEZE` 和 shape 的 `SHAPE_ID_FL_FROZEN`（`variable.c:2098-2125`、`shape.h:504-507`）；类/模块冻结时还会递归冻结 `fields_obj` 并镜像回来。`object_id` 走 `SHAPE_OBJ_ID` 转移并在字段 0 写入 ID（`gc.c:2416-2433`、`shape.c:692-710`）。
- **complex 退化**：`shape_get_next` 因变体数/容量/节点耗尽返回 NULL 后，add 返回 complex shape（`shape.c:893-907`）；写路径首次转 complex 用 `variable.c:1704-1715` 把已有字段搬进 `st_table` 并把 layout 改 `extended`；第 8 次变体警告在 `shape.c:786-799`（默认 `-W:performance` 才打印）。

**实验 9.5：容量、第 3 个 ivar 搬家、删掉再收回**

```ruby
def show(label, obj)
  slot = ObjectSpace.dump(obj)[/"slot_size":(\d+)/, 1]
  puts format("%-22s %s slot=%s", label, describe(full_shape_id(obj)), slot)
end

class T
  def initialize; @a = @b = @c = @d = @e = nil; end
end
show("T.new (5 ivars)", T.new)

class U; end
u = U.allocate
show("U.allocate empty", u)
u.instance_variable_set(:@a, 1)
u.instance_variable_set(:@b, 2)
show("U + 2 ivars", u)
u.instance_variable_set(:@c, 3)
show("U + 3 ivars", u)

r = Object.new
%i[@a @b @c].each { |iv| r.instance_variable_set(iv, 1) }
show("R + 3 ivars", r)
r.remove_instance_variable(:@c)
show("R remove @c", r)
```

输出：

```text
T.new (5 ivars)        0x0030000d offset=13 cap=6 complex=0 frozen=0 object_id=0 layout=robject slot=64
U.allocate empty       0x00100000 offset=0 cap=2 complex=0 frozen=0 object_id=0 layout=robject slot=32
U + 2 ivars            0x0010000f offset=15 cap=2 complex=0 frozen=0 object_id=0 layout=robject slot=32
U + 3 ivars            0x40100010 offset=16 cap=2 complex=0 frozen=0 object_id=0 layout=extended slot=32
R + 3 ivars            0x40100010 offset=16 cap=2 complex=0 frozen=0 object_id=0 layout=extended slot=32
R remove @c            0x0010000f offset=15 cap=2 complex=0 frozen=0 object_id=0 layout=robject slot=32
```

怎么读：

- `T.new` 一出生就是 `slot=64`、`cap=6`（5 个 ivar 需要的槽被 size class 向上取整到 64 字节，16 字节头之外 6×8=48），所以 5 个 ivar 全部内嵌、layout 还是 `robject`。
- `U.allocate` 分配时 `max_iv_count=0`，按 32 字节槽、`cap=2`；加 2 个 ivar 仍 `robject`；第 3 个 ivar `index=2 >= cap=2`，转到 `imemo_fields`，完整 shape 从 `0x0010000f` 变成 `0x40100010`（layout=extended）。注意 `slot=32` 一直是 32：字段搬到外挂的 `imemo_fields`，对象本体大小不变。
- `R + 3 ivars` 和 `U + 3 ivars` 落在同一个 shape 节点 16（全局共享）；删掉 `@c` 后字段数回到 2，命中 `variable.c:1776-1787` 的立即重新内嵌，layout 回 `robject`，节点回到 15（这是之前 `U + 2 ivars` 的节点）。

**实验 9.5b：第 9 次分叉退化成 `st_table`**

```ruby
class W; end
9.times do |i|
  w = W.allocate
  w.instance_variable_set(:@a, i)
  w.instance_variable_set(:"@b#{i}", i)
  puts format("W#%d %s", i, describe(full_shape_id(w)))
end
```

运行 `ruby -W:performance`（默认不显示警告）输出：

```text
warning: The class W reached 8 shape variations, instance variables accesses will be slower and memory usage increased.
It is recommended to define instance variables in a consistent order, for instance by eagerly defining them all in the #initialize method.
W#0 0x0010000a offset=10 cap=2 complex=0 frozen=0 object_id=0 layout=robject
W#1 0x0010000b offset=11 cap=2 complex=0 frozen=0 object_id=0 layout=robject
W#2 0x0010000c offset=12 cap=2 complex=0 frozen=0 object_id=0 layout=robject
W#3 0x0010000d offset=13 cap=2 complex=0 frozen=0 object_id=0 layout=robject
W#4 0x0010000e offset=14 cap=2 complex=0 frozen=0 object_id=0 layout=robject
W#5 0x0010000f offset=15 cap=2 complex=0 frozen=0 object_id=0 layout=robject
W#6 0x00100010 offset=16 cap=2 complex=0 frozen=0 object_id=0 layout=robject
W#7 0x00100011 offset=17 cap=2 complex=0 frozen=0 object_id=0 layout=robject
W#8 0x44100000 offset=0 cap=2 complex=1 frozen=0 object_id=0 layout=extended
```

`W#0..W#7` 每个 `@b#{i}` 都让 `@a` 这个节点多分叉一次，前 8 个实例还能拿到正常节点；第 9 个（`i=8`）因为 `variation_count >= 8` 拿不到新节点，`complex=1`、节点下标退回 root 0、layout 变 `extended`。`0x44100000` 就是 `ROOT_COMPLEX_SHAPE_ID | capacity(2) << 19 | layout extended` 的组合——这时字段存进 `st_table`，读写不再走下标快路径。

### 9.6 第六站：类对象与 complex——`shape.c` + `variable.c` + `internal/class.h`

- **类对象的结构**：`RClass` 自己只有 `RBasic basic` + `VALUE object_id`（`internal/class.h:90-96`），ivar/内部属性放在紧挨着的 `rb_classext_t::fields_obj`（`internal/class.h:39-85`，行 42），另外两个相关字段是 `max_iv_count`（行 77）和 `variation_count`（行 78）。类对象自己的 `shape_id` 高位是"rclass + 18 槽容量"，低位节点下标来自 `fields_obj`。
- **拼装规则**（`shape.c:402-421`）：`rb_obj_shape_id(obj)` 对 `T_CLASS/T_MODULE` 单独走一段：取当前的 `RCLASS_WRITABLE_FIELDS_OBJ(obj)`；若 `fields_obj` 存在，就把它的 shape 用 `& ~(LAYOUT|CAPACITY)` 去掉私有段，得到"字段链语义"；再把类对象自己的 layout 和 capacity 或上去。也就是说，**类与它的 `fields_obj` 共享同一个 shape 树节点，但 shape_id 不同**（布局和容量属于各自对象）。`rb_shape_layout` 对 boxable 类还可能是 `LAYOUT_OTHER`（`shape.c:1231`），这也说明布局位不能直接从 `fields_obj` 抄。
- **写入镜像**（`variable.c:4551-4623`、`variable.c:4625-4644`）：`class_ivar_set` 先 `rb_class_ensure_writable`，调 `class_fields_ivar_set` 在 `fields_obj` 上走 `generic_shape_ivar` / `obj_field_set` 的同一套逻辑（不够容量就 `imemo_fields_copy_append`，complex 就 `st_insert`），然后 `RCLASS_WRITABLE_SET_FIELDS_OBJ` 换新 `fields_obj`；最后 `RBASIC_SET_SHAPE_ID(obj, RBASIC_SHAPE_ID(new_fields_obj))` 把 `fields_obj` 的语义位镜像到类头上。因为 `RBASIC_SET_SHAPE_ID` 用 `SHAPE_ID_FL_PRIVATE_MASK` 保留了类自己的 layout|capacity，结果正好是 `rclass | 18 slots | fields_obj 的节点下标`。源码里那句 TODO 是在承认"一个类可能有多个 `fields_obj`（namespaced / 多 shape）时该选哪一个还没定"，但常见单 `fields_obj` 场景下这条镜像成立。
- **类 ivar 快路径**：`rb_ivar_get_at`（`variable.c:1652-1685`）对 `T_CLASS/T_MODULE` 直接 `RCLASS_WRITABLE_FIELDS_OBJ(obj)` 后按 `index` 取 `rb_imemo_fields_ptr(fields_obj)[index]`；`vm_getivar` 的类分支在 `vm_insnhelper.c:1254-1275`，写快路径 `vm_setivar_class` 在 `vm_insnhelper.c:1426-1455`。两者都读 `fields_obj` 的 shape，但类自己的 shape 必须可被 `rb_obj_shape_id` 正确拼装/镜像，供那些只拿到类对象的调用方（如 JIT 的 `rb_obj_shape_id(comptime_receiver)`、`ObjectSpace.dump`）使用。
- **单例类也一样**：`class << K; @y = 2; end` 的 `K.singleton_class` 也是 `T_CLASS` + `RCLASS_SINGLETON_P`，走同一条路径；`internal/class.h:62-65` 的 singleton `as.singleton_class` union 只影响 attached_object 等字段，不影响 shape 拼装。

**实验 9.6：类 shape 与实例 shape 共享节点、不同私有位**

```ruby
class K
  @x = 1
end
o = Object.new
o.instance_variable_set(:@x, 1)
puts "class K  #{describe(full_shape_id(K))}"
puts "object   #{describe(full_shape_id(o))}"
puts "K's @x = #{K.instance_variable_get(:@x).inspect}"

class << K; @y = 2; end
puts "singleton class #{describe(full_shape_id(K.singleton_class))}"
```

输出：

```text
class K  0x20900009 offset=9 cap=18 complex=0 frozen=0 object_id=0 layout=rclass
object   0x00100009 offset=9 cap=2 complex=0 frozen=0 object_id=0 layout=robject
K's @x = 1
singleton class 0x2090000a offset=10 cap=18 complex=0 frozen=0 object_id=0 layout=rclass
```

怎么读：

- 类和实例的 `offset` 都是 9，说明 `@x` 在全局树上就是同一个节点（从 root 加 `@x` 的那条边）；但 `cap` 分别是 18 和 2、layout 分别是 `rclass` 和 `robject`，所以完整 shape_id 是 `0x20900009` 和 `0x00100009`。"共享 shape 节点"和"共享 shape_id"不是一回事。
- `K` 的 `cap=18` 来自类对象 160 字节 slot：`(160 - 16) / 8 = 18`；所以类加上几个 ivar 时容量位通常不会变，容量抖动主要在普通对象和 `fields_obj` 上。
- `singleton class` 的 `@y` 得到节点 10、同样是 `rclass` + 18 槽，说明 `class << K` 不是特例。

### 9.7 第七站：JIT、观测与测试

- **YJIT 的 shape guard**：多态链上限 `GET_IVAR_MAX_DEPTH = 8`、`SET_IVAR_MAX_DEPTH = 8`（`yjit/src/codegen.rs:2905-2909`），超过就退化成调用 `rb_ivar_get` / `rb_ivar_set` 的 C 代码（megamorphic）。`gen_get_ivar`（`yjit/src/codegen.rs:2929-3017`）在编译期用 `comptime_receiver` 的 shape 调 `rb_shape_get_iv_index` 得到下标；生成代码先 `guard_object_is_heap`，再 `Opnd::mem(SHAPE_ID_NUM_BITS, recv, shape_id_offset)` 读对象头的 32 位 shape 字段（64 位上 offset 4 字节，由 `shape.c:1050-1054` 的 `rb_shape_id_offset()` 算出；32 位平台则指向独立字段），和 `rb_obj_shape_id(comptime_receiver)` 做一次 `cmp`，不匹配就 side-exit 到下一段 guard/解释器。若编译期该 ivar 不存在，就直接压 `nil`（因为 guard 已确定 shape）。
- **写 ivar 的 JIT 特化**（`yjit/src/codegen.rs:3187-3346`）：编译期发现 receiver 是没有该 ivar 的 `T_OBJECT` 时，直接调用 `rb_shape_transition_add_ivar_no_warnings(current_shape_id, ivar_name, klass)` 预计算 `next_shape_id` 和 `ivar_index`；若结果为 complex 就放弃特化。生成的代码同样只做一次 shape guard；命中 `(None, Some((next_shape_id, ivar_index)))` 分支时直接把 `next_shape_id` store 回对象头，再按 `ivar_index` 写值（`yjit/src/codegen.rs:3319-3341`）；已有 ivar 的 `(Some(index), _)` 分支只写值、不改 shape。这正是提案 note #25 说"YJIT ivar 守卫从 3 比较 + 4 内存读变成 1 比较 + 1 内存读"的现代代码形态。
- **观测**：`vm.c:879-915` 把 `RubyVM.stat(:next_shape_id)` 映射到 `rb_shapes_count()`（`shape.c:343-347`），把 `:shape_cache_size` 映射到红黑缓存大小；`ObjectSpace.dump` 里的 `shape_id` 是 `rb_obj_shape_id(obj) & SHAPE_ID_OFFSET_MASK`（`ext/objspace/objspace_dump.c:414-418`），所以只有节点下标；`ObjectSpace.dump_shapes(output: :string, since: n)` 由 `ext/objspace/objspace_dump.c:830-876` 逐节点输出 JSON，入口在 `ext/objspace/objspace_dump.c:933-940`。调试用的 `RubyVM::Shape`（`RubyVM::Shape.of(obj)`、`transition_tree`、`shapes_available` 等）只在 `SHAPE_DEBUG`（`VM_CHECK_MODE > 0`）构建里由 `shape.c:1672-1716` 注册，默认构建里是 `NameError`。
- **回归测试地图**：`test/ruby/test_shapes.rb:120-176`（`test_complex`、`test_ordered_alloc_is_not_complex`、`test_max_iv_count` 等）、`test/ruby/test_shapes.rb:254-303`（`use_all_shapes_then_freeze`、`run_out_of_shape_for_object`、`run_out_of_shape_for_class_ivar`）、`test/ruby/test_shapes.rb:701-782`（`object_id` 转移与 complex 组合）、`test/ruby/test_shapes.rb:1034-1080`（`shape_order`、`iv_index`、`remove_then_add_again`）。

**实验 9.7：`RubyVM.stat` 与 `ObjectSpace.dump_shapes` 看树增长**

```ruby
class P
  def initialize
    @probe_a = 1
    @probe_b = 2
  end
end

before = RubyVM.stat(:next_shape_id)
o = P.new
after = RubyVM.stat(:next_shape_id)
puts "next_shape_id: #{before} -> #{after}"
dump = ObjectSpace.dump(o)
puts "ObjectSpace.dump: shape_id=#{dump[/"shape_id":(\d+)/, 1]} " \
     "slot_size=#{dump[/"slot_size":(\d+)/, 1]} ivars=#{dump[/"ivars":(\d+)/, 1]}"
puts "dump_shapes(since: #{before}):"
puts ObjectSpace.dump_shapes(output: :string, since: before)
```

输出（每行 JSON 可能因地址/进程不同而变，结构相同）：

```text
next_shape_id: 9 -> 11
ObjectSpace.dump: shape_id=10 slot_size=32 ivars=2
dump_shapes(since: 9):
{"address":"0x7f7644000120", "type":"SHAPE", "id":9, "parent_id":0, "depth":2, "shape_type":"IVAR","edge_name":"@probe_a", "edges":1, "memsize":32}
{"address":"0x7f7644000140", "type":"SHAPE", "id":10, "parent_id":9, "depth":3, "shape_type":"IVAR","edge_name":"@probe_b", "edges":0, "memsize":32}
```

怎么读：

- 创建 `P.new` 前 `next_shape_id=9`（下一个可用 id，等价于已分配节点数）；创建后变成 11，说明这次分配了 id 9 和 10 两个节点。对象自己的 `shape_id` 是最后一个节点 10，而不是 11。
- `ObjectSpace.dump` 的 `shape_id=10` 只是低 19 位下标（跟 `dump_shapes` 的 id 对齐）；它的 `slot_size=32`、`ivars=2` 说明两个 ivar 都内嵌。
- `dump_shapes` 每行给出 `id/parent_id/depth/shape_type/edge_name/edges/memsize`。根节点 depth=1，所以第一个 ivar 节点 depth=2、第二个 depth=3；`@probe_a` 节点的 `edges=1` 表示它下面挂着一个孩子（`@probe_b`），`@probe_b` 的 `edges=0` 说明它是叶子。用 `since:` 只看某次操作之后的节点，比每次打印整棵树省事，也更容易写进测试。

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

如果只挑两个实验跑，建议先跑 9.1 的 32 位翻转（看清冻结/object_id/容量位）和 9.2 的 `ObjectSpace.dump_shapes`（看清全局树共享与分叉）；其余实验分别对应删除后下标前移、子类共享 shape 与 ISeq IC 槽、容量搬家与 complex 退化、类 shape 镜像、以及 `RubyVM.stat`/`dump_shapes` 观测。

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

Section 9.0 defines a small Fiddle helper (64-bit only) that reads the high 32 bits of `RBasic.flags` and decodes offset/capacity/complex/frozen/object_id/layout. Each stop then includes a runnable experiment with real output from the same commit:

- bit flips for empty → `@a` → `@b` → `freeze` → `object_id`;
- global tree growth/sharing via `ObjectSpace.dump_shapes`;
- insertion order and remove-then-add index shift;
- `Hoge`/`Fuga` sharing one shape plus ISeq `<is:n>` inline-cache slots;
- slot capacity, embedded→extended at the third ivar, immediate re-embedding after removal, and the 8-variation complex fallback;
- the `T_CLASS` mirror (`rclass` capacity 18 vs `robject` capacity 2 on the same node);
- `RubyVM.stat(:next_shape_id)` and `ObjectSpace.dump_shapes` diagnostics.

</details>

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@e83592ba14`](https://github.com/ruby/ruby/tree/e83592ba14)（`ruby 4.1.0dev`，2026-11-02）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `gc.c` | L1174-L1183、L1289-L1330、L1301-L1314、L2416-L2433、L3940-L3956、L4820-L4847 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc.c#L1174-L1183) |
| `ext/objspace/objspace_dump.c` | L414-L418、L830-L876、L933-L940 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/ext/objspace/objspace_dump.c#L414-L418) |
| `include/ruby/internal/core/rbasic.h` | L58-L62、L94-L96 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/internal/core/rbasic.h#L58-L62) |
| `shape.h` | L23-L37、L41-L78、L86-L92、L96-L98、L109-L123、L154-L164、L166-L172、L178-L188、L250-L259、L273-L279、L327-L331、L328-L364、L333-L337、L356-L364、L391-L414、L504-L507、L510-L523、L595-L665、L667-L693 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/shape.h#L23-L37) |
| `shape.c` | L32、L33、L343-L347、L381-L387、L402-L421、L437-L451、L481-L503、L512-L523、L555-L624、L626-L690、L692-L710、L712-L726、L754-L803、L781-L784、L786-L799、L805-L825、L827-L861、L863-L891、L893-L907、L923-L1048、L1050-L1054、L1231、L1602-L1670、L1654-L1669、L1672-L1716 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/shape.c#L32) |
| `variable.c` | L1599-L1642、L1652-L1685、L1704-L1715、L1744-L1793、L1776-L1787、L1973-L2057、L1999-L2057、L2098-L2125、L4551-L4623、L4625-L4644 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/variable.c#L1599-L1642) |
| `internal/class.h` | L39-L85、L62-L65、L78、L90-L96 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/class.h#L39-L85) |
| `vm_insnhelper.c` | L1242-L1384、L1254-L1275、L1286-L1296、L1291、L1390-L1412、L1426-L1455、L1457-L1482、L1484-L1522、L1499-L1506、L1620-L1645 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_insnhelper.c#L1242-L1384) |
| `insns.def` | L207-L230 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/insns.def#L207-L230) |
| `yjit/src/codegen.rs` | L2905-L2909、L2929-L3017、L3187-L3346、L3319-L3341 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/yjit/src/codegen.rs#L2905-L2909) |
| `vm.c` | L879-L915 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm.c#L879-L915) |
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
