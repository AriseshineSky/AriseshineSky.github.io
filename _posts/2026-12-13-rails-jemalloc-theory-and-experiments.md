---
title: "Rails 为什么该换 jemalloc：理论、实测与真实负载"
date: 2026-12-13 00:20:00 -0600
categories: [ruby, gc]
tags: [ruby, rails, jemalloc, glibc, memory, rss, puma, sidekiq, malloc]
description: >-
  换 jemalloc 不是"性能优化"，是 RSS 治理。本文把 Rails 进程的内存拆成两套账本（Ruby 堆与
  malloc），讲清 glibc 在多线程长寿命进程里的四个结构性账单，再用同一份 Rails 8.1.3 负载做
  libmalloc / jemalloc 5.3.1 对照实测，最后给 Linux 上线参数与"什么时候不该换"。
---

> 口径先说清楚：**实测在 macOS 15.5 / arm64（10 核 16 GB）上做**，基线是 Apple libmalloc，对照组是 Homebrew jemalloc 5.3.1，Ruby 3.3.8，Rails 8.1.3 + sqlite3。生产里要对比的是 **glibc**，两者不是同一个基线——第四、七节把"实测能证明什么"和"只能在 Linux 上验证什么"分开写。理论部分不重复讲源码：分配器内部见 [jemalloc 与内存管理研究](/learning/jemalloc/)，glibc 那份见 [malloc 的一条完整路径](/posts/malloc-memory-management-glibc/)。
> 站内相关：[CRuby GC 内部](/posts/cruby-gc-internals/)、[堆内存与 RSS](/posts/why-heap-linux-memory/)、[ISMM 2025 重做 CRuby GC](/posts/ismm2025-reworking-cruby-gc/)。

先给结论，再给理由：**在 Rails 这类"长寿命 + 多线程 + 大对象多 + 多进程 fork"的进程里，jemalloc 的主要收益不是更快，而是让 RSS 更接近"你真正在用的内存"。** 本机实测这个差距是 10–14%；在 glibc 上，多线程场景的差距通常更大，因为 glibc 的 arena 机制会把"曾经的峰值"留在 RSS 里——这一条只能由你在目标机器上验证（第七节给了脚本）。

**先把"大对象"钉死尺寸，否则上面这句话没法证伪。** CRuby 里"大"是三个不相干的门槛，混着说会得出互相矛盾的结论：

| 门槛 | 数值（64 位） | 越过它意味着什么 |
| --- | --- | --- |
| GC 对象槽上限（VWA） | **640 B**——`RVARGC_MAX_ALLOCATE_SIZE`，即五档 slot 里最大的那档（40/80/160/320/640，`HEAP_COUNT=5`、`BASE_SLOT_SIZE=40`） | 数据还能不能内联进 GC 的 64 KB 页。内联 → 归 `ObjectSpace.memsize_of_all` 管，分配器碰不到；否则整个对象走 malloc，记进 `GC.stat[:malloc_increase_bytes]` 这本账 |
| 内核页 | **4 KiB** | fork 的 CoW 粒度：比它小的内存和几百个邻居共享一页，脏一个等于脏整页 |
| 分配器的"大块" | glibc **128 KiB** 起（`mp_.mmap_threshold`，可动态涨到 32 MB）；jemalloc **16 KiB** 起（large 段起点，`SC_LARGE_MINCLASS = 1 << (LG_PAGE + SC_LG_NGROUP)`） | 越过它就不再走 tcache/slab：glibc 改走 mmap（`free` 能还内核），jemalloc 改走独立 extent（还不还看 `dirty_decay_ms`） |

三档管三件事。本文说"大对象多"，指的是**后两档**：压在 malloc 上、且尺寸跨过 4 KiB / 16 KiB 的那些分配——视图渲染出的整页 HTML、`JSON.generate` 的字符串、`mysql2`/`pg` 的结果集缓冲、`vips` 的像素缓冲。

单个 Ruby 对象的内联边界长这样（本机 ruby 3.3.8，与第四节实测同版本）：

| 类型 | 内联上限 | 超过之后 |
| --- | --- | --- |
| `String` | 正文 ≈ **615 B** | 正文整块落 malloc，只剩 40 B 头在 slot 里 |
| `Array` | ≈ **78 个元素** | 元素缓冲落 malloc，扩容时整块搬家 |
| `Hash` | 表头在 slot 内 | 键值数组（`ar_table`/`st_table`）一直是 malloc，扩容翻倍 |
| `Time` / `Struct` / `RUBY_TYPED_EMBEDDABLE` | 小结构内联 | 超出就 `xcalloc` 一块 |

两条推论，本文后面都要用到：

1. **对 fork 的 CoW，方向是反的。** 4 KiB 以下的对象和几百个邻居挤在同一页，改一个就脏整页；4 KiB 以上独占页、边界干净。所以吃亏的不是"大对象多"，而是"大小混页 + 长寿"——这正是 6.2 节 `preload_app!` 的机制。
2. **jemalloc 能帮到的是中间那段。** 640 B 以下它只能改"每档 slot 的隐性浪费"（4.2 节 `boot` 的 7.6 MB 有一部分来自这里）；4 KiB–128 KiB 才是它的主场；16 KiB 以上的大块，`dirty_decay_ms` 比换不换分配器更值钱（第五节）。

自检两行就够：

```ruby
require "objspace"
ObjectSpace.memsize_of("x" * 615)   # => 640：整块在 slot 里
ObjectSpace.memsize_of("x" * 616)   # => 657：40 B 头留在 slot，正文外挂到 malloc
```

<details markdown="1">
<summary>English · How big is a "large object"</summary>

"Large" is three unrelated thresholds in CRuby, and mixing them produces contradictions:

**640 B — the largest GC slot.** `RVARGC_MAX_ALLOCATE_SIZE` is the top of five variable-width slots (40/80/160/320/640 B, `HEAP_COUNT=5`, `BASE_SLOT_SIZE=40`). Data that fits stays inline in a 64 KB GC page and is invisible to the allocator; data that does not makes the whole object a malloc allocation, counted in `GC.stat[:malloc_increase_bytes]`.

**4 KiB — the kernel page.** Below it an object shares a page with hundreds of neighbours, so touching one dirties the whole page for every forked process; above it the object owns its pages and CoW is cheaper, not costlier.

**128 KiB (glibc `mp_.mmap_threshold`, dynamic up to 32 MB) / 16 KiB (jemalloc large classes).** Past these a request leaves tcache and slabs: glibc switches to mmap and can return memory to the kernel on `free`; jemalloc switches to a dedicated extent, which comes back only on decay.

Inline limits measured on ruby 3.3.8: strings hold ~615 bytes of body, arrays ~78 elements, hashes keep their header inline while the pair arrays stay in malloc, and embeddable typed data (Time, Struct) is copied into the slot.

Two consequences used later: for fork CoW the small objects are the liability, not the large ones, so "large objects" is the wrong suspect — "mixed page sizes that stay alive" is; and jemalloc's real territory is the 4 KiB–128 KiB band, where 640 B-class objects only contribute per-slot waste.

</details>

## TL;DR

- **两套账本**：Ruby 的对象住在 GC 自己管理的 64 KB 页里（不走 malloc），所以 jemalloc 管不到"Ruby 对象"；它管的是 `xmalloc` 的缓冲、字符串体、数组/哈希扩容、`JSON`、`mysql2`/`pg` 结果集、`vips` 图像缓冲——**恰好是 Rails 里体积最大的那部分**。
- **CRuby 自己就在意分配器的 size class**：启动时会用 `malloc_usable_size` 探一遍 64/56/48 字节的浪费，注释里直接写着"glibc 2.35 vs jemalloc 5"（`gc.c:426-451`）。分配器的尺寸分类决定了每个对象的隐性浪费，这不是玄学。
- **glibc 的四个账单**：8×CPU 个 arena（各持一把锁、各自留空闲块）、128 KiB 起并可动态上调到 32 MB 的 mmap 阈值、`free` 不还给内核只留在 arena、tcache 只覆盖小尺寸。多线程下 RSS ≈ **所有 arena 的空闲量之和**。
- **jemalloc 的四个对冲**：size class 把请求折成标准尺寸、per-thread tcache、arena/slab/extent 三层复用、**decay 归还**（`dirty_decay_ms` 默认 10 s，可设 0 立即归还）。
- **本机实测**（3 次取中位数）：启动 RSS −9.8%、渲染 2000 次 −9.8%、混合 churn −14.1%、8 线程 churn 只 −1.3%。**线程场景没赢**，因为 libmalloc 本身已有 per-thread magazine——这就是"必须在自己基线上测"的证据。
- **调优比选型更值钱**：线程场景下 `dirty_decay_ms:0` 把 RSS 从 122.5 MB 压到 90.2 MB（−26%），`narenas:2` 压到 93.8 MB。**脏页才是 RSS 的大头，不是活对象**（`active` 只有 ~54 MB）。

<details markdown="1">
<summary>English · TL;DR</summary>

- **Two ledgers.** Ruby objects live in GC-managed 64 KB pages (not malloc), so jemalloc cannot manage them; it manages `xmalloc` buffers, string bodies, array/hash growth, `JSON`, `mysql2`/`pg` result sets and `vips` image buffers — exactly the large allocations in a Rails process.
- **CRuby is itself allocator-aware:** at startup it probes `malloc_usable_size` at 64/56/48 bytes and its comment names "glibc 2.35 vs jemalloc 5" (`gc.c:426-451`).
- **glibc's four bills:** arenas at 8×CPU each holding free chunks, a 128 KiB mmap threshold that can grow to 32 MB, `free` returning memory to arenas rather than the kernel, and a tcache that only covers small sizes. Under threads, RSS approaches the sum of every arena's slack.
- **jemalloc's four hedges:** size classes, per-thread tcaches, arena/slab/extent reuse, and **decay-based return** (`dirty_decay_ms`, default 10 s, 0 = immediate).
- **Measured here** (median of 3): boot −9.8%, 2000 renders −9.8%, mixed churn −14.1%, 8-thread churn only −1.3% — libmalloc already has per-thread magazines, which is exactly why you measure on your own baseline.
- **Tuning beats selection:** in the threaded case `dirty_decay_ms:0` took RSS from 122.5 MB to 90.2 MB (−26%) and `narenas:2` to 93.8 MB. Dirty pages, not live objects, dominate RSS (`active` was only ~54 MB).

</details>

## 一、先把两笔账分开

一个 Rails 进程的 RSS 至少有五块，混着看就永远得不出结论：

| 组成 | 谁在管 | 本机启动时 | 换分配器会影响吗 |
| --- | --- | --- | --- |
| 可执行文件与共享库（libvips、openssl、libyaml…） | 动态链接器 | ~25–35 MB | 不影响 |
| Ruby 活对象（slot、字符串、哈希…） | CRuby GC 的 64 KB 页 | `memsize_of_all` ≈ 15 MB | **不直接影响**（页不是 malloc 来的） |
| malloc 里的活内存（C 扩展缓冲、大字符串体…） | 分配器 | jemalloc 报 `allocated` ≈ 38.5 MB | 部分影响（尺寸分类的浪费） |
| 分配器的空闲/脏页 | 分配器 | jemalloc `resident − active` ≈ 11–36 MB | **主要战场** |
| 线程栈、GC 页的 tomb 等 | 内核 + CRuby | 视线程数 | 间接 |

实测启动时：RSS 79 MB，`ObjectSpace.memsize_of_all` 只有 15 MB。**80% 的 RSS 根本不在这张表的第二行**。所以"Ruby 对象多不多"和"RSS 高不高"经常不是一回事——这也是为什么先开源码、再调 GC 参数、最后才换分配器，顺序反了会白忙。

Ruby 侧的机制细节（页、size pool、bitmap）见 [GC 笔记第 2 篇](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-gc-notes/02-objects-and-pages.md)；本文只关心"哪些内存躺在 malloc 里"。

<details markdown="1">
<summary>English · Split the ledgers first</summary>

Five components share one RSS number: shared libraries and the executable; live Ruby objects inside GC-managed 64 KB pages; live malloc memory (C-extension buffers, large string bodies); allocator slack — free and dirty pages; and thread stacks plus GC tombstones.

At boot here: RSS 79 MB while `ObjectSpace.memsize_of_all` reports 15 MB. Four fifths of RSS is not in the "Ruby objects" row at all, so "many objects" and "high RSS" are different questions — and the tuning order (source → GC params → allocator) is not arbitrary.

</details>

## 二、理论（一）：glibc 为什么在 Rails 里吃亏

本站的 glibc 笔记已经逐行读过 `malloc.c`，这里只取与 Rails 直接相关的四个结论：

**1）arena 数量是 8×CPU，每个 arena 各自持有空闲块。** 主线程用主 arena，其余线程按需新建（笔记里实测 16 线程建出 15 个 arena）。Rails 一台 8 核机器里 Puma 开 8 个 worker × 5 线程、Sidekiq 再开 10 线程——glibc 会给你最多 64 个 arena。每个 arena 曾经分配过的峰值都留在自己的 top chunk 与 bin 里，`free` 之后**不还给内核**。RSS 于是变成"历史上各线程峰值之和"，而不是"当前活跃内存"。

Heroku 的运维文档把这个现象写得很直白：glibc 用多个内存池，在**线程化程序**里能减少锁竞争，但代价是"更高的内存占用，尤其是那些大量创建销毁线程并在线程里分配内存的程序"；他们从 2019-09-24 起给新应用默认设 `MALLOC_ARENA_MAX=2`（[Tuning glibc Memory Behavior](https://devcenter.heroku.com/articles/tuning-glibc-memory-behavior)）。

**2）mmap 阈值是动态的，只会往上长。** `mp_.mmap_threshold` 默认 128 KiB，`free` 大块时 glibc 会**上调**阈值（最多到 32 MB，`DEFAULT_MMAP_THRESHOLD_MAX`），目的是减少 mmap/munmap 系统调用。副作用：一旦你的应用出现过几次 2 MB 的 `JSON.generate` 或图片缓冲，阈值就永久抬高，此后这些大块改从 arena 切，**再也不走 munmap**。

**3）`M_TRIM_THRESHOLD` 只修剪 top chunk。** 堆顶之外的碎片（被小对象夹住的空闲块）根本不会被归还——这正是"跑了一周 RSS 只涨不跌"的经典形态。

**4）tcache 只覆盖小尺寸且深度有限。** 小对象路径很快，但一旦 rusage 混入中等尺寸（1–64 KB，Rails 里字符串缓冲与结果集正好在这段），请求就落到 arena 的 bin 上，加锁并长期持有。

一句话概括：**glibc 的优化目标是"分配吞吐"，不是"RSS 可预测"。** 单进程短命脚本无所谓；Rails 这种要跑几个月、还要被 cgroup 内存限制盯着看的进程，就很难受。

<details markdown="1">
<summary>English · Why glibc hurts in Rails</summary>

Four facts from the glibc walkthrough matter here: arenas number 8×CPU and each keeps its own free chunks (freed memory returns to the arena, not the kernel), so RSS ends up being the sum of per-thread historical peaks; the mmap threshold starts at 128 KiB and is **raised** on large frees (up to 32 MB), after which big buffers stop being `munmap`ed; `M_TRIM_THRESHOLD` only trims the top chunk, so interior fragmentation is permanent; and tcache covers only small sizes, pushing 1–64 KiB requests (string buffers, result sets) into locked bins.

glibc optimises allocation throughput, not predictable RSS. Heroku's own documentation says exactly this and defaults new apps to `MALLOC_ARENA_MAX=2`.

</details>

## 三、理论（二）：jemalloc 的四个对冲

对应上面四条，jemalloc 的设计（[jemalloc 笔记](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/jemalloc-notes)）：

| glibc 的问题 | jemalloc 的做法 |
| --- | --- |
| arena 只增不减，空闲块不归还 | **decay 机制**：脏页按 sigmoid 衰减在 `dirty_decay_ms`（默认 10 s）内归还；设 0 立即 `madvise` |
| 动态 mmap 阈值会让大块永久留在 arena | **oversize_threshold**（默认 8 MiB）把超大请求隔离到专用 arena；small/large/huge 三档不混 |
| 碎片夹在中间无法回收 | **size class**（36 个 bin，8B~16 KiB 精细划分）让同类尺寸复用同一 slab，减少夹心 |
| 多线程锁竞争 → 多开 arena → 更多空闲 | **tcache**（per-thread，LIFO）+ 每 CPU 的 arena，锁密度低，因此不需要靠"多开 arena"换吞吐 |

还有一个容易被忽略的好处：**jemalloc 会把账本交给你**。`MALLOC_CONF=stats_print:true` 会在退出时打印 `allocated / active / resident / metadata / retained`，`active − allocated` 就是"活对象之外的浪费"，`resident − active` 就是"脏页 + 元数据"。RSS 高的原因从此可以定量，而不是猜。glibc 侧的 `malloc_stats` 与 `malloc_info` 也能看，但粒度差一截（本站 glibc 笔记有对照）。

顺带一个 Ruby 侧的佐证：CRuby 启动时用 `malloc_usable_size` 探测 64/56/48 字节的浪费量，注释明确写"glibc 2.35 与 jemalloc 5 都测过"（`gc.c:426-451`）。**分配器的 size class 直接改变 Ruby 每个对象的隐性开销**，这是换分配器能影响"纯 Ruby 侧"的唯一通道。

<details markdown="1">
<summary>English · jemalloc's four hedges</summary>

Decay-based purging returns dirty pages within `dirty_decay_ms` (default 10 s, 0 = immediate) instead of leaving them in arenas; `oversize_threshold` (8 MiB default) isolates huge requests; 36 size classes let same-sized objects share slabs instead of sandwiching fragmentation; and per-thread tcaches plus per-CPU arenas mean less lock pressure, so throughput no longer has to be bought with more arenas.

It also hands you the books: `MALLOC_CONF=stats_print:true` prints `allocated / active / resident / metadata / retained`, turning "why is RSS high" into arithmetic. And CRuby itself probes the allocator's size classes at startup (`gc.c:426-451`), naming glibc 2.35 and jemalloc 5 — the one channel through which the allocator touches pure-Ruby overhead.

</details>

## 四、实验：同一份 Rails 负载，两个分配器

### 4.1 协议

- 应用：`rails new --minimal`（Rails 8.1.3，sqlite3），一张 `products` 表 **50,000 行**，每行含 ~200 字符 description。
- 负载五种，全部走真实 Rails 栈（ActiveRecord 查询 + ActionView 渲染 ERB + JSON 序列化）或纯分配压测：

| 模式 | 做什么 | 观察 |
| --- | --- | --- |
| `boot` | 只启动 | 基线 RSS（代码 + 库 + GC 页） |
| `render` | 2000 次：查 20 条 + 渲染 ERB + `JSON.generate` | 请求路径的稳态 |
| `churn` | 10 万次混合尺寸（32 B – 96 KB）字符串/数组/哈希分配，保留 2000 个 | 碎片与复用 |
| `threads` | 8 线程 × 上述 churn | 多线程 arena/tcache |
| `mixed` | render + churn + render | 最接近真实长跑 |

- 每个组合跑 3 次取中位数；每次 `GC.start` 后再读 RSS（`ps -o rss=`）与 `GC.stat`。
- jemalloc 用 `DYLD_INSERT_LIBRARIES=/opt/homebrew/lib/libjemalloc.dylib` 注入，并开 `stats_print`。

<details markdown="1">
<summary>English · Protocol</summary>

A `--minimal` Rails 8.1.3 app with sqlite3 and 50,000 product rows, five workloads (`boot`, `render` = 2000 rounds of query + ERB + JSON, `churn` = 100k mixed-size allocations retaining 2000, `threads` = the same across 8 threads, `mixed`), three repetitions each, median, RSS read after `GC.start` via `ps -o rss=`. jemalloc injected with `DYLD_INSERT_LIBRARIES` plus `MALLOC_CONF=stats_print:true`.

</details>

### 4.2 结果（KB → MB，中位数）

| 模式 | libmalloc（基线） | jemalloc 5.3.1 | Δ |
| --- | --- | --- | --- |
| `boot` | 78,800 KB / 77.0 MB | 71,040 KB / 69.4 MB | **−9.8%**（−7.6 MB） |
| `render` ×2000 | 103,312 KB / 100.9 MB | 93,200 KB / 91.0 MB | **−9.8%**（−9.9 MB） |
| `churn` 100k | 87,168 KB / 85.1 MB | 74,896 KB / 73.1 MB | **−14.1%**（−12.0 MB） |
| `threads` 8× | 118,512 KB / 115.7 MB | 116,960 KB / 114.2 MB | −1.3%（−1.5 MB） |
| `mixed` | 109,248 KB / 106.7 MB | 97,488 KB / 95.2 MB | **−10.8%**（−11.5 MB） |

耗时基本不变（render 2.13 s vs 2.08 s；churn 15.0 s vs 14.85 s；threads 15.11 s vs 14.82 s）——**这不是一个吞吐优化**，差异都在噪音内。

三个必须一起读的数字：

1. `boot` 就少 7.6 MB。这部分**与负载无关**，纯粹来自元数据布局与尺寸分类，说明"jemalloc 只有在高负载下才有用"是错的。
2. `churn` 少 12 MB（−14%），但 `threads` 只少 1.5 MB。**为什么？** 因为 macOS 的 libmalloc 本来就有 per-thread magazine，多线程下它并没有 glibc 那种"arena 爆炸"；而 glibc 恰恰有。所以这条曲线在 Linux 上形状很可能不同——**本机数据不能替你下 glibc 的结论**。
3. jemalloc 自己报的账（`threads` 模式，字节换算成 MiB）：`allocated` 47.3 MB、`active` 53.7 MB、`resident` 89.9 MB、`metadata` 4.4 MB。也就是说 **~36 MB 是"脏页还没归还"**，而不是活内存。下一节就是专门压这部分。

<details markdown="1">
<summary>English · Results</summary>

Boot −9.8% (7.6 MB, load-independent), 2000 renders −9.8%, churn −14.1%, 8-thread churn only −1.3%, mixed −10.8%; wall-clock differences are inside noise, so this is not a throughput optimisation.

Three numbers to read together: the boot delta proves the win isn't load-dependent; the threaded case barely moves because libmalloc already has per-thread magazines where glibc has arenas — so this curve will look different on Linux and the local run cannot settle the glibc question; and jemalloc's own stats in the threaded case (`allocated` 47.3 MiB, `active` 53.7 MiB, `resident` 89.9 MiB) show ~36 MiB of unreturned dirty pages.

</details>

### 4.3 局限性（必须写明）

- **基线不是 glibc**：macOS 的 libmalloc 与 glibc 的 arena/mmap 策略差别很大。本文的百分比只能当"方向与量级"，不能当"你在 Linux 上会得到 10%"。
- **sqlite 不是 MySQL/PG**：真实生产里 `mysql2`/`pg` 的结果集缓冲更大，jemalloc 的收益更容易放大。
- **合成负载**：`churn` 的尺寸分布是人为的；如果你线上的分配就是集中在 8–128 B，差距会比这里小。
- **`churn` 的尺寸没有分档**：脚本从 32 B 到 64 KiB 一把抓，正好横跨上面三档门槛（640 B / 4 KiB / 16 KiB），所以 −14.1% 是三个区段混起来的和。若把纯小对象（32 B–1 KiB，走 tcache/slab）与纯大对象（16–64 KiB，走 extent）分开测，两段的差很可能符号都不同——这是留给下一次实验的预测，本文没有验证。
- 单机、空载、16 GB 内存、无 cgroup：生产里 RSS 的目标由 limit 决定，而不是"越低越好"。

## 五、调优实验：脏页才是大头

同一份 `threads` 负载（10 万次 × 8 线程），只改 `MALLOC_CONF`：

| `MALLOC_CONF` | RSS | jemalloc `active` | `resident` | `metadata` |
| --- | --- | --- | --- | --- |
| 默认（`dirty_decay_ms:10000`） | 122.5 MB | 53.7 MB | 89.9 MB | 4.4 MB |
| `dirty_decay_ms:0`（立即归还） | **90.2 MB** | 52.5 MB | 57.0 MB | 4.5 MB |
| `narenas:2` | 93.8 MB | 51.7 MB | 63.9 MB | 2.1 MB |

`churn` 单线程场景同理但幅度小：79.8 → 76.5 MB（`dirty_decay_ms:0`），`narenas:2` 几乎不变但把 `metadata` 从 3.5 MB 砍到 2.0 MB。

两条可执行的结论：

1. **默认的 10 秒 decay 对"内存敏感"的部署太长了**。容器 limit 逼近时，`dirty_decay_ms:0`（或 100–1000）比换分配器更直接，代价是更多 `madvise` 系统调用——在本机这种量级上看不出耗时差，但在高 QPS 下要压测确认。
2. **arena 少了省元数据，但可能伤并发**。`narenas:2` 在 8 线程下并没有变慢（本机），`metadata` 直接减半；生产上建议 `narenas:2~4` 起步做 A/B。

## 六、真实负载：Rails 里的 malloc 流量从哪来

理论要落到"哪一行代码在分配"，才有说服力。按进程角色拆：

### 6.1 Puma（web 请求路径）

| 分配源 | 走向 | jemalloc 是否有感 |
| --- | --- | --- |
| 请求体 / query 参数解析 | `String` + `Hash`，多为小对象 | 小（走 tcache/size class） |
| ActiveRecord 实例化 | 每行一个对象 + `attributes` 哈希 | 中（哈希表扩容走 malloc） |
| 结果集缓冲 | `mysql2`/`pg` 原生扩展在 C 里 malloc | **大**（最容易被碎片化） |
| ERB / ActionView 渲染 | 输出 `String` 反复 `<<`，扩容即 realloc | **大**（1–64 KB 段） |
| `JSON.generate` | 单个大 buffer | **大** |
| 图片/文件处理 | `vips`/`ImageMagick` 缓冲 | 极大，但建议拆到独立 worker |
| 缓存序列化 | `Marshal`/`MessagePack` buffer | 中 |

结论：**一个详情页可能触发几 MB 的中等尺寸分配**，而这正是 glibc 的 mmap 阈值与 bin 之间最不舒服的区间。

### 6.2 Puma cluster + `preload_app!`

fork 之后父子进程共享只读页，写时复制（COW）才开始分离。jemalloc 在这里有两个细节：

- GC 页与 malloc 的脏页越多，fork 后被写的页越多，**实际内存 = 名义 RSS × 共享比例**；压住脏页（`dirty_decay_ms`）能让 worker 间的共享保持更久。
- Linux 上可开 `background_thread:true` 把归还放到后台线程，避免 `free` 路径抖动（macOS 不支持，所以本机没测）。

### 6.3 Sidekiq

每个 job 一次 `JSON.parse` + 结果对象 + 可能的图片缓冲；fork 出的 worker 常驻数月。**RSS 单调上涨、重启就恢复**的经典形态，多半是"脏页 + 碎片"而不是内存泄漏——判定方法见下一节，不要先改代码。

### 6.4 判定：是泄漏，还是碎片？

三步，按成本从低到高：

1. 对比 `ObjectSpace.memsize_of_all`（Ruby 活对象）与 RSS 的比值。若比值长期 < 20%，对象侧没问题。
2. 打开 `MALLOC_CONF=stats_print:true` 采样：`active` 稳定、`resident` 上涨 = 脏页/碎片；`allocated` 持续上涨 = 真泄漏（大概率在 C 扩展或保留的引用）。
3. `GC.start` + `GC.compact` 各跑一次再看 RSS。若明显下降，是 Ruby 侧碎片；若不动，去查 malloc。

## 七、Linux 上线：怎么复现、怎么灰度

**第一步：在你的目标机器上拿到基线。** 同样的脚本换个注入方式即可（脚本在第 8 节）：

```bash
# Debian/Ubuntu
apt-get install -y libjemalloc2
LD_PRELOAD=/usr/lib/x86_64-linux-gnu/libjemalloc.so.2 \
MALLOC_CONF="stats_print:true" bundle exec ruby bench/work.rb threads 100000
```

**第二步：只改一个变量。** 先用 `MALLOC_ARENA_MAX=2` 稳住 glibc（Heroku 从 2019 年起默认如此；注意：**用了 jemalloc 之后 `MALLOC_ARENA_MAX` 就无效了**，两者不要同时调），再和 jemalloc 对比。

**第三步：用同一份压测与同一条 RSS 采集口径。** 判据建议：

- 峰值 RSS 下降 ≥ 10%，且 p99 延迟不变差（> 5% 就要停）；
- 24 小时长跑后 RSS 斜率变平（这是碎片治理的真正目标）；
- 灰度一个 worker / 一个 Sidekiq 进程，观察一周再全量。

**推荐的起步参数**（Linux，按你的压测调整）：

```bash
MALLOC_CONF="background_thread:true,dirty_decay_ms:1000,muzzy_decay_ms:0,narenas:2,stats_print:false"
```

含义：后台线程归还、脏页 1 秒内衰减、不用 muzzy（等价更早归还）、arena 收敛到 2 个、关掉统计开销。**注意 `stats_print:false` 只是省退出时的打印，运行时想看账本可用 `MALLOC_CONF=stats_print:true` 单独采样一次。**

## 八、什么时候不该换

- **进程短命**（CLI、rake 任务、一次性脚本）：启动开销与元数据都回来了，收益接近零。
- **内存本来就不是瓶颈**：如果 CPU 是你的 limit，换分配器不会帮你。
- **已经用 `MALLOC_ARENA_MAX=2` 且 RSS 长跑平稳**：先把现有证据拿出来，别为了"最佳实践"引入新变量。
- **跑在多语言/多运行时共享镜像里**：`LD_PRELOAD` 是进程级的，会影响同容器里的一切（包括 Python/Node 进程）。
- **依赖了 glibc 特有行为的 native 扩展**：极少，但要在预发环境验证；尤其关注用了 `malloc_usable_size`、`mallopt`、`fork` 后大量分配的扩展。

反过来，**最该换的是这三种**：RSS 长期贴近容器 limit；Puma worker + Sidekiq 长跑后 RSS 单调上涨；大量中等尺寸分配（JSON、图片、结果集）。

## 九、验收清单

1. `boot` RSS 下降（本机 −7.6 MB）：证明装的是真分配器，不是心理作用。
2. `active` 与 `resident` 的缺口 < 20%：证明脏页归还生效。
3. 长跑 24 h 后 RSS 斜率 ≈ 0：碎片治理到位。
4. p99 延迟不回退（≤ 5% 波动）。
5. 灰度进程的 RSS 与对照进程有可重复的差（不是单次采样）。
6. `MALLOC_ARENA_MAX` 与 jemalloc 没有同时设置。
7. 容器 `limit` 留有 30% 余量（jemalloc 的 `metadata` 与迁移期双份都会吃内存）。
8. 监控里有 RSS、`active`、`resident` 三条线，而不是只有 RSS。

<details markdown="1">
<summary>English · When not to switch, and acceptance</summary>

Skip it for short-lived processes, memory-insensitive workloads, setups already stable with `MALLOC_ARENA_MAX=2`, multi-runtime containers (LD_PRELOAD is process-wide), and native extensions relying on glibc internals. Switch when RSS hugs the container limit, workers grow monotonically, or medium-sized allocations dominate.

Acceptance: boot RSS drops (proving real injection), `active` vs `resident` gap under 20%, flat RSS slope after 24 h, p99 unchanged, reproducible deltas across grey-release processes, `MALLOC_ARENA_MAX` unset, 30% headroom under the limit, and all three memory metrics monitored.

</details>

## 附：可复现的最小脚本

```ruby
# bench/work.rb — 在任意 Rails 应用里跑：ruby bench/work.rb <mode> <n>
require_relative "../config/environment"; require "objspace"
class Product < ActiveRecord::Base; end
MODE, N = (ARGV[0] || "boot"), (ARGV[1] || 2000).to_i

def rss_mb = `ps -o rss= -p #{Process.pid}`.to_i / 1024.0
def snap(label)
  GC.start
  printf("%-6s rss=%.1fMB live=%dKB\n", label, rss_mb, ObjectSpace.memsize_of_all / 1024)
end

def churn(iterations, retain)
  kept = []
  iterations.times do |i|
    size = [32, 96, 256, 1024, 4096, 16_384, 65_536][i % 7]
    s = "x" * (size + rand(size / 2 + 1))
    h = { i: i, n: s.bytesize, a: s.byteslice(0, size / 2).chars }
    kept << [s, h] if i % 7 == 0
    kept.shift if kept.size > retain
    GC.start if (i % 2_000).zero?
  end
end

snap("boot")
case MODE
when "churn"   then churn(N, 2_000)
when "threads" then 8.times.map { Thread.new { churn(N / 8, 300) } }.each(&:join)
end
snap("done")
```

```bash
# 对照跑：基线 vs jemalloc（Linux）
ruby bench/work.rb threads 100000
LD_PRELOAD=/usr/lib/x86_64-linux-gnu/libjemalloc.so.2 ruby bench/work.rb threads 100000
```

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@85ddef263a`](https://github.com/ruby/ruby/tree/85ddef263a)（CRuby 4.0.3（commit 85ddef263a））。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `gc.c` | L426-L451 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/gc.c#L426-L451) |
| `gc.c` | L3327-L3373 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/gc.c#L3327-L3373) |
| `gc/default/default.c` | L189-L190 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/gc/default/default.c#L189-L190) |
| `gc/default/default.c` | L677 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/gc/default/default.c#L677) |
| `gc/default/default.c` | L2217-L2238 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/gc/default/default.c#L2217-L2238) |
| `gc/default/default.c` | L9561 | [查看](https://github.com/ruby/ruby/blob/85ddef263a/gc/default/default.c#L9561) |

<!-- source-index:end -->