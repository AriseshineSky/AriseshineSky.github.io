---
title: "论文解读：Reworking Memory Management in CRuby（ISMM ’25）"
date: 2026-12-07 10:00:00 -0600
categories: [ruby, gc]
tags: [ruby, cruby, gc, mmtk, paper, ismm, copy-gc, write-barrier]
description: >-
  Wang、Blackburn、Zhu、Valentine-House 在 ISMM '25 上的实践报告：为了让 CRuby 支持可插拔 GC，
  他们把 30 年里"对象 40 字节、堆不移动"的假设一条条挖出来，列成 11 个挑战与教训。本文按
  "挑战 → 做法 → 我实测到的证据"重排，并补上 4.0.3 里的落地检查（GC.config、gc_impl.h、610 字节嵌入边界）。
---

> 论文：*Reworking Memory Management in CRuby: A Practitioner Report*
> Kunshan Wang（ANU / 北京）、Stephen M. Blackburn（Google / ANU）、Peter Zhu（Shopify）、
> Matthew Valentine-House（Shopify）。ISMM ’25，2025-06-17，首尔，13 页。
> DOI [10.1145/3735950.3735960](https://doi.org/10.1145/3735950.3735960) ·
> [PDF](https://www.steveblackburn.org/pubs/papers/ruby-ismm-2025.pdf)（CC BY 4.0）
>
> 落地检查用的版本：**CRuby 4.0.3**（源码钉 [`ruby/ruby@v4.0.3`](https://github.com/ruby/ruby/tree/v4.0.3)）。
> 术语地图：[CRuby 内部术语地图](/posts/cruby-internals-glossary/)。
> 这篇属于 [CRuby GC 源码研究](/learning/ruby-gc/) 专栏，和 [GC 全景](/posts/cruby-gc-internals/)、
> 以及 `ruby-gc-notes/` 的 01-11 章互为"为什么 / 怎么做"两面。

## 零、一句话结论

**这篇论文的价值不在"提出了新 GC 算法"，而在"把 CRuby 30 年积累的隐式假设做成了清单"。**

作者没有写一个新收集器去替换 CRuby 的，而是**把 CRuby 改造成能跑别的收集器**（以 MMTk 为目标），
并且要求：改动要进主线、默认 GC 性能不能退化、要支持多个 GC、还要支持**拷贝式** GC。
最后一步是关键——因为"对象不动"这件事早就被写进了运行时、扩展 API、甚至 Ruby 语言本身。

结果是：重构在 2024 年底进了 Ruby 3.4，`GC.config` 多了一个 `implementation` 键，而你今天可以写：

```console
$ ruby -e 'p GC.config'
{rgengc_allow_full_mark: true, implementation: "default"}
$ ruby -e 'p GC.config[:implementation]'
"default"        # 换实现 = 换这个模块
```

（实测于本机 CRuby 4.0.3。）

## 一、起点：一个 40 字节的世界

CRuby 最初的堆只有一种槽位：**40 字节的 RVALUE**。对象大于 40 字节怎么办？**用 malloc 在外面再要一块**，
RVALUE 里留一个指针。这个决定带来了三个后果（§1、§2.1）：

1. **内部碎片**（40 字节装不满就浪费）；
2. **局部性差**（对象头和载荷分居两处）；
3. **malloc / free 的运行时开销**——而且这个开销**不可并行扩展**（见下面的 Table 1）。

因为它**不移动**，还顺带允许了"原生代码直接持有堆指针"（C 扩展、`VALUE` 直接解引用），
于是后面所有"支持拷贝 GC"的努力都要先解决这件事。

演化时间线（论文里散落各节，我整理成一条）：

| 版本 | 年份 | 变化 |
| --- | --- | --- |
| 2.1.0 | 2013 | 分代 GC（RGenGC），写屏障开始逐步插入 |
| 2.7.0 | 2019 | 支持**压缩**（Edwards 双指算法），引入 pinning |
| 3.0 | 2020 | Ractor（真并行），GIL 之外的新约束 |
| 3.2.0 | 2022 | Variable Width Allocation（VWA），上限从 40 B 抬到 **640 B** |
| 3.4 | 2024 | **本篇的可插拔 GC 接口进主线**（Feature #20470） |

## 二、目标：四条硬约束

论文把"什么算成功"写成 R1-R4（§3），这四条决定了后面所有取舍：

- **R1 进主线**：不另开分支，必须尊重 Ruby 语义、不降低默认性能；
- **R2 默认 GC 不退化**：旧收集器必须还在、还要一样快；
- **R3 支持多个第三方 GC**，不是一个；
- **R4 支持拷贝 GC**——这一条才是真正的工作量，因为它要求把"对象地址不变"的所有依赖翻出来。

工程上他们没有一次性重构，而是**四步递进**（§3）：

1. **NoGC**（只分配不回收，类似 OpenJDK 的 Epsilon）——先把**分配接口**切出来；
2. **非移动 GC**（MarkSweep）——切出"与 mutator 同步"和"根扫描"的接口；
3. **拷贝 GC**（Immix）——处理**转发（forwarding）与 pinning**；
4. **分代 GC**（StickyImmix）——处理**写屏障**与"写屏障未保护对象"。

这个顺序值得记住：**每一小步都在暴露下一层的隐式假设**，而不是先设计完美接口再迁代码。

## 三、十一个挑战：一条条"假设"被挖出来

论文主体是 §4 的 Challenge/Lesson 对，我按"它对你写 Ruby 的影响"重排。

### 3.1 让所有线程停下（§4.1）

GC 需要"一致点"（所有 mutator 停下）。理论上这是难点，CRuby 里反而最容易：**它有一把全局 GIL**，
Ractor 也只是每个 Ractor 一个执行上下文、仍受同一把 GIL 约束。所以"yield 所有 mutator"是现成的。

**含义**：CRuby 的并发模型简单到"为 GC 省事"，这也是它能较早支持并行 GC 的原因；代价是 GIL 本身
限制了并行（Ractor 是唯一出口）。

### 3.2 保守栈扫描（§4.2）

堆根有两类：Ruby 栈（好扫）和**原生栈**（C 的局部变量可能直接持有 `VALUE`，而 C 编译器不生成栈图）。
于是栈上的字是"模糊引用"：**可能是对象，也可能是数字**。两条硬性要求随之而来：

- 可能是引用 → 目标对象必须**保活**；
- 可能是数字 → 不能改写那个字 → 目标对象**不能被移动**（要 pin）。

论文的做法：复用 CRuby 已有的保守扫描 + **VO-bit**（valid object 位图，判断"这个地址真的是堆对象吗"）
+ **pinning roots**（新增的一类根，只 pin 不 mark，且必须在其他根之前处理）。

### 3.3 对象扫描：GC 语义泄漏进了类型声明（§4.3）

这是全文我最喜欢的一节。CRuby 的扫描方式是**每种类型自己写标记函数**：

```c
void foo_mark(struct Foo *obj) {
    rb_gc_mark_movable(obj->field1);   /* 不 pin，允许移动 */
    rb_gc_mark(obj->field2);           /* pin 住 */
    if (obj->status) rb_gc_mark_movable(obj->field3);
}
```

问题不在性能，而在**抽象泄漏**：`rb_gc_mark` / `rb_gc_mark_movable` 的选择等于把"这个 GC 会不会移动
对象"写进了**每一个类型声明**，包括第三方 gem 的 `rb_data_type_t`。换 GC 算法 = 改所有类型。

论文的对策是**声明式标记**：类型只列出引用字段的偏移，GC 自己决定怎么处理：

```c
RUBY_REFERENCES(enumerator_refs) = {
    RUBY_REF_EDGE(struct enumerator, obj),
    RUBY_REF_EDGE(struct enumerator, args),
    ...
};
```

目前上游只用它改造了 `enumerator` 一个类型（可增量引入，和旧写法共存），**完全 GC 无关化仍是未来工作**。

### 3.4 引用入队：字段地址拿不到（§4.4）

MMTk 默认用 **Edge-Slot enqueuing**（队列里放"字段的地址"，移动时直接改这个字段）。而 CRuby 的
visitor 只给你**子对象的地址**（`rb_gc_mark(child)`），不给"父对象里那个字段的地址"。
于是两边对不上。

解法是在 MMTk 里补一种 **Node-ObjRef 入队**（记"对象"而不是"字段槽"），让 VM 在扫描每个对象时自己
决定用哪种。代价是移动后的字段更新要靠"先 `rb_gc_mark_movable()`，再 `rb_gc_location()`"两步。

### 3.5 finalization 与 off-heap 内存：全文最狠的一节（§4.5）

因为 40 字节的限制，**几乎每个 Ruby 对象都可能带一块 malloc 缓冲**（String、Array、MatchData、
Hash、甚至普通对象涨字段）。于是"对象死亡时释放那块内存"变成了 `obj_free` 的普遍职责——
**几乎所有死对象都要被访问一遍**。

这和现代收集器的前提正面冲突：高性能 GC 都建立在**弱分代假设**上（大多数对象很快死，死对象不必访问）。

更糟的是 `free` **不随线程数扩展**。论文的 Table 1（1 亿个 32 B 对象，毫秒）：

| 线程 | glibc | jemalloc | tcmalloc | mimalloc |
| --- | --- | --- | --- | --- |
| 1 | 1263 | 3935 | 4988 | 903 |
| 2 | 5002 | 11719 | 13539 | 493 |
| 4 | 6790 | 22478 | 17295 | 265 |
| 10 | 9400 | 23350 | 24195 | 230 |
| 100 | 11260 | — | 24195 | 228 |

注意方向：**glibc/jemalloc/tcmalloc 越并行越慢**（分配器内部的锁竞争），只有 mimalloc 是反的。
也就是说"给 GC 加线程"可能让它更慢——论文用 eBPF 抓出的 Figure 1 就是这件事：`obj_free` 单线程
40.5 ms，多线程 61.9 ms。

**这条直接决定了项目的优先级**：作者说，"如果 finalization 是瓶颈，那么改 GC 算法本身不会有任何
可见收益"。于是他们做了 `imemo:strbuf` / `imemo:objbuf`——把 String / Array / MatchData 的载荷搬进
**堆内对象**（类似 Java 的 `byte[]` / `Object[]`），这样它们不再需要 finalizer。

> 这部分**没有上游**：它依赖"GC 能分配 >640 B 的对象"，而默认 GC 还不行。所以它现在只是论文里的
> 一个可行性与收益证明。

### 3.6 拷贝 GC 与 pinning：PPP（§4.6）

CRuby 2.7 的压缩用 Edwards 双指算法，前提是"先完整 trace 一遍，把不能动的对象 pin 住"。
换成通用拷贝 GC 就麻烦了：**一个子对象要不要 pin，取决于任意一个父对象的类型**，而父对象可能还没扫到。

论文引入 **PPP（potentially pinning parents）**：把所有"可能有不可更新字段"的对象记进全局表；
GC 开始前先遍历它，把它们的子对象**只 pin 不 mark**（把 pinning 与 liveness 分开）。
好处是"不可达的 pinned 对象照样被回收"。

现实约束：`nokogiri`、`json` 这些仍在维护的 gem 在 2025 年**仍不完全支持移动 GC**（§4.6 结尾）。
所以任何面向 CRuby 的收集器都必须支持 pinning——这条路被第三方代码锁住了。

### 3.7 全局弱表（§4.7）

CRuby 的弱表（实例变量表、finalizer 表、冻结字符串表、符号表）不是 Java 那种"GC 自动清空"的弱引用，
而是**靠 finalizer 清理**。推论极其昂贵：**因为任何对象都可能被某个弱表引用，所以所有对象都必须可终结**
——又回到 3.5 的死结。

论文实现了新方案：GC 找到存活对象后，**并行**遍历弱表删除指向死对象的条目（已上游；目前压缩 GC 用它，
普通 GC 还在用 finalizer 路径）。同时给默认 GC 加了 `rb_gc_mark_weak`，让它真懂弱引用语义
（目前只用于 `WeakMap`）。

### 3.8 用对象地址做哈希（§4.8）

有些弱表用**对象身份**做键，而身份哈希是"对象的地址"。对象一移动，哈希表就废了。

CRuby 的临时解法是"pin 住有 finalizer 的对象"、"把外部实例变量表里移动过的条目删掉重插"。
MMTk 侧则直接**重建整张表**（用转发指针）。论文说这"并不比默认 GC 更优雅"，但避免了 pinning。

标准解法是 **address-based hashing**：第一次取哈希时返回地址并置位；第一次移动时把这枚哈希存到对象
前面额外的一个字里。代价是**每个对象要两个额外 bit**，而 CRuby 的 flags 已经没位置了，
只能用旁路元数据 → **2/64 = 3% 的空间开销**。这也列进了未来工作。

### 3.9 写屏障与分代（§4.9）

好消息：CRuby 从 2.1 起就有分代与写屏障，**大部分字段更新已经有屏障**，所以接分代收集器最省事。
坏消息是 **WB-unprotected 对象**：2.1 时为了渐进上线，"允许部分对象完全没有写屏障"。

论文的处理很粗暴但有效：**每次 minor GC 开始时，把所有成熟、存活、未保护对象的字段当作根**。
好处是完全不用改收集器；代价是这些对象每次 minor 都要被扫。

为什么不能彻底消灭 WB-unprotected？因为**公开 API 会把未加屏障的字段指针泄漏给 C 扩展**
（如 `RARRAY_PTR`），老扩展照用不误——CRuby 必须保持兼容。

> 这一节和 `ruby-gc-notes/04-mark-writebarrier.md` 是一体两面：那边讲"屏障怎么工作"，
> 这里讲"为什么永远会有漏屏障的对象"。

### 3.10 性能分析：工具先行（§4.10）

MMTk 用 **USDT + eBPF**（`bpftrace`）把每个 work packet 的耗时打出来，导入 Perfetto 看时间线。
正是这张图（Figure 1）让他们发现 `obj_free` 主导 GC 时间，并且**并行化后更慢**。

**Lesson 11 值得抄进任何性能项目**：先把可视化做出来，再决定优化什么。

### 3.11 分配快路径（§4.11）

CRuby 用 **free-list 分配器**（复用槽位），而高性能 GC 通常用 **bump-pointer**（顺序分配，局部性更好）。
换分配器不难，难在**快路径必须内联**。论文最初的 API 版本带来了 **3–4% 的分配开销**，
最后把 bump-pointer 快路径用 C 直接写进 CRuby，只在慢路径回调 MMTk。

## 四、落地检查：4.0.3 里能看到什么

论文说接口进了 3.4。我在 4.0.3 上把"证据"逐个找了一遍：

**（1）运行时开关**

```console
$ ruby -e 'p GC.config'
{rgengc_allow_full_mark: true, implementation: "default"}
```

**（2）接口头文件**：`gc/gc_impl.h:9` 的注释直接写着 Feature #20470，函数一律带 `GC_IMPL_FN` 限定符：

```c
/* gc/gc_impl.h:9   —— Header for GC implementations introduced in [Feature #20470] */
#ifdef BUILDING_MODULAR_GC
# define GC_IMPL_FN
#else
# define GC_IMPL_FN static     /* 默认 GC 与 gc.c 同编译单元，便于内联 */
#endif

GC_IMPL_FN void *rb_gc_impl_objspace_alloc(void);   /* gc/gc_impl.h:36 */
GC_IMPL_FN void rb_gc_impl_init(void);              /* gc/gc_impl.h:40 */
```

**（3）调度方式**：非模块化构建时直接 `#include "gc/default/default.c"`；模块化构建时用 `dlopen`
加载实现，并通过一张函数表间接调用（`gc.c:861` 起）：

```c
# define rb_gc_impl_objspace_alloc rb_gc_functions.objspace_alloc
# define rb_gc_impl_init          rb_gc_functions.init
# define rb_gc_impl_start         rb_gc_functions.start
```

**（4）默认实现与 MMTk 实现都在树里**：`gc/default/default.c:9550` 与 `gc/mmtk/mmtk.c:483`
各自实现同一个 `rb_gc_impl_init()`。

**（5）论文说的 640 B 与"载荷在堆内"**：用 `ObjectSpace` 量，边界非常清楚——
字符串载荷 ≤ **615 B** 时装进 640 字节槽位，**616 B** 起对象退回 40 字节槽 + 堆外 malloc 缓冲：

```console
$ ruby -robjspace -e 'print [610,615,616,700,1000].map { |n|
    "#{n}B→slot#{ObjectSpace.dump("x"*n)[/"slot_size":(\d+)/,1]}/#{ObjectSpace.memsize_of("x"*n)}" }'
610B→slot640/640  615B→slot640/640  616B→slot40/657  700B→slot40/741  1000B→slot40/1041
```

这条 616 字节的线，就是论文 3.5 节所说"几乎所有对象都可能带堆外缓冲"的物理位置；
也是 `imemo:strbuf` 想消灭的东西。

## 五、论文的局限与未做的事

诚实地列出来（论文自己也写了，§5）：

- **没有跑标准 benchmark 套件**。这是"实践报告"，重点是挑战与教训，不是"MMTk 比默认 GC 快多少"。
  唯一带数字的评测是 Table 1 与 Figure 1，都是微基准。
- **MMTk 绑定没有作为默认选项**，`GC.config[:implementation]` 在默认构建里只有 `"default"`。
- **`imemo:strbuf` / `imemo:objbuf` 没有上游**（受 640 B 限制）。
- **声明式标记只用于 `enumerator`**，绝大多数类型仍是手写 mark/compact 函数。
- **address-based hashing 只是计划**，还要解决 flags 位不够的问题。
- 论文提到的其他遗留问题：对象容量暴露了 free-list 的槽位大小（实现细节泄漏到语言层）、
  zombie 对象阻塞及时回收、以及 `RARRAY_PTR` 这类 API 让 WB-unprotected 永远存在。

## 六、十一条 Lesson 的浓缩

| # | 教训 | 一句话 |
| --- | --- | --- |
| 1 | GIL 让 mutator 同步变简单 | 简单并发模型是 GC 的隐藏红利 |
| 2 | 保守栈扫描可以复用 | 但要求"VO-bit + pinning"两件套 |
| 3 | per-type mark 函数把 GC 语义放进类型声明 | 换算法 = 改所有类型（含第三方） |
| 4 | visitor 不给字段地址 | 与 Edge-Slot 入队模型冲突，需 Node-ObjRef |
| 5 | 40 字节的初始选择迫使几乎所有对象用堆外内存 | 于是所有死对象都要被访问 → 反分代 |
| 5b | `free` 不随线程扩展 | 并行 GC 可能更慢（40.5 → 61.9 ms） |
| 6 | 有的字段就是不能更新（`u3` 联合体、老 C 扩展） | 拷贝 GC 必须支持 pinning（PPP） |
| 7 | 弱表靠 finalizer 清理 | 于是"所有对象都需可终结" |
| 8 | 地址当哈希键 | 移动后要 rehash；标准解法要 2 bit（3% 空间） |
| 9 | 已有写屏障 + 通用 remembering barrier | 接分代最容易；但 WB-unprotected 永远存在 |
| 10 | 把 WB-unprotected 的字段当根 | 简单、不用改收集器 |
| 11 | eBPF + Perfetto 先看清瓶颈 | 否则优化错地方 |
| 12 | 分配快路径必须内联 | API 抽象带来 3-4% 开销 |

## 七、对写作/使用 Ruby 的人意味着什么

**（1）写 C 扩展**：`RB_OBJ_WRITE` 不是可选项；如果你用 `RARRAY_PTR` 这类"拿裸指针"的老 API，
你就在为"CRuby 永远需要 WB-unprotected"贡献一份力量。移动 GC 能否普及，取决于扩展生态；
2025 年还有 `nokogiri`、`json` 不支持移动。

**（2）写 Ruby 业务代码**：这条 616 字节的线是你能摸到的：大字符串必然带堆外缓冲，
它们死亡时要走 `obj_free`，而 `obj_free` 是 GC 时间的大头（论文实测）。所以"少造大字符串、
尽量复用 buffer"不是玄学，是直接作用在 GC 的 finalization 路径上。

**（3）读源码**：从这里开始读 `gc/gc_impl.h`（接口）→ `gc/default/default.c`（旧实现）→
`gc/mmtk/mmtk.c`（新实现），比从 `gc.c` 一头扎进 9000 行要清楚得多。

**（4）如果自己写语言运行时**：论文的核心警告是——**"对象大小固定、堆不移动"这种早期简化，
会在十年后变成整个运行时的枷锁**。它的表述是"a vicious cycle"，而且作者认为这类选择一旦错过抽象
窗口期，就再也补不回抽象层。

## 结论速记

- 论文是"实践报告"：**11 个挑战 + 12 条教训**，讲的是把一个 30 年的运行时改造成可插拔 GC 的过程。
- 核心冲突只有一句话：**"对象 40 字节 + 不移动 + 用 malloc 兜底" 的早期选择，让分代/拷贝/并行 GC
  处处受限**。
- 最贵的不是标记，而是 **finalization**：几乎所有对象都可能有堆外缓冲，`free` 又不随线程扩展
  （1 亿个 32 B 对象：glibc 单线程 1263 ms → 100 线程 11260 ms；mimalloc 反向 903 → 228）。
- 落地证据（4.0.3 实测）：`GC.config[:implementation]`、`gc/gc_impl.h` 的 `GC_IMPL_FN` 接口、
  `gc.c` 的函数表、`gc/mmtk/mmtk.c` 在树里。
- 嵌入边界实测：String 载荷 **≤615 B 进 640 字节槽，≥616 B 退回 40 字节槽 + 堆外缓冲**。
- 未做的事：benchmark 评测、MMTk 默认启用、`imemo:strbuf/objbuf` 上游、声明式 marking 普及、
  address-based hashing。

## 延伸阅读

- 论文 PDF：<https://www.steveblackburn.org/pubs/papers/ruby-ismm-2025.pdf>（CC BY 4.0）
- DOI：[10.1145/3735950.3735960](https://doi.org/10.1145/3735950.3735960)
- 工程侧：[ruby/ruby Feature #20470](https://bugs.ruby-lang.org/issues/20470)（modular GC）
- [MMTk 项目](https://mmtk.io) · [MMTk 论文（ICSE 2004）](https://doi.org/10.1109/ICSE.2004.1317436)
- 本专栏：[CRuby GC 全景](/posts/cruby-gc-internals/) ·
  [写屏障逐层拆解](/learning/ruby-gc/) · VWA 的工程说明：
  [Optimizing Ruby's Memory Layout](https://shopify.engineering/ruby-variable-width-allocation)

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@v4.0.3`](https://github.com/ruby/ruby/tree/v4.0.3)（CRuby 4.0.3，commit `85ddef263a`；论文本身按 §节号引用）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `gc/gc_impl.h` | L9 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/gc/gc_impl.h#L9) |
| `gc.c` | L861 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/gc.c#L861) |
| `gc/default/default.c` | L9550 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/gc/default/default.c#L9550) |
| `gc/mmtk/mmtk.c` | L483 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/gc/mmtk/mmtk.c#L483) |

<!-- source-index:end -->
