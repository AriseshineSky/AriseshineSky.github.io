---
title: "RubyConf 2026 运行时两讲：MMTk 接管 GC，Ractors 终于能用消息传递"
date: 2026-12-06 21:20:00 +0800
categories: [rubycentral, ruby-core]
tags: [rubycentral, rubyconf, gc, mmtk, ractors, ruby4]
description: >-
  Peter Zhu 讲 MMTk 如何用 moving Immix、bump-pointer 快路径和 Ruby heap，把与默认 GC 的差距
  从“慢一倍”拉到“接近持平”；Edy Silva 讲 Ractors 在 4.0 的 port、shareability 与仍受
  stop-the-world GC 拖累的边界。结论：MMTk 还不能上生产，Ractors 可先在旁路试点。
---

> 本栏目第 5 篇 · 素材：[Building the Next-Generation Garbage Collector in Ruby](https://www.youtube.com/watch?v=0t6cLIk1B5Y) 与 [Ractors in Ruby 4.0: Message Passing Without the Pain](https://www.youtube.com/watch?v=u7f-s_AJnXA)，RubyConf 2026。
> 专栏导航：[Ruby Central 精读](/learning/rubycentral/)。

## 引言：两场演讲，一条运行时主线

把两讲放在一起看，Ruby 4 之后的运行时层在做两件事：把 GC 变成可替换的部件，把“Ruby 代码不能并行”这条限制从 Ractor 这一侧拆掉。Peter Zhu 讲前者——MMTk 不是 CRuby 的新 GC 补丁，而是一个用 Rust 写的、语言无关的 GC 框架，通过 3.4 的 modular GC API 挂进 Ruby [7:42]。Edy Silva 讲后者——Ractors 在 4.0.2 上终于能在 CPU 密集的矩阵乘法里接近进程，但代价是 shareability 和一把仍然全局的 GC 锁 [5:46]。

三个判断，后面逐节给证据：

- **MMTk 现在不是默认 GC，也还不是更快的 GC。** 讲者自己的两个 benchmark（Active Record、RailsBench）里默认 GC 仍然赢，MMTk 只做到“接近”；可以跟进，不要上生产 [21:28]。
- **Ractors 已经可以试，但只适合旁路。** CPU 密集、输入可切分且可冻结的任务，用 Ractor pool 包住那一段；不要直接替换 Rails 的请求线程池 [17:11]。
- **两条线交汇在 GC。** Ractors 仍共享堆，一次 stop-the-world GC 会停掉所有 Ractor [19:57]；MMTk 要解决的正是这件事，但它目前还没有分代 [26:02]。

素材是两场演讲的录像字幕，引用格式为 `[分:秒]`。字幕由自动识别生成，术语会认错（Immix 被写成 imix/IMIX，malloc 被写成 maloc）；字幕没有讲到的机制，文中会明确写“演讲未给出”，不替讲者补。

<details markdown="1">
<summary>English</summary>

Read together, these talks describe one runtime story: make the GC replaceable, and remove the "Ruby code cannot run in parallel" constraint from the Ractor side. Peter Zhu covers the first — MMTk is not a patch to CRuby's GC but a language-agnostic GC framework written in Rust, plugged into Ruby through the modular GC API added in 3.4 [7:42]. Edy Silva covers the second — on 4.0.2, Ractors finally match processes on CPU-bound matrix multiplication, at the price of shareability rules and one still-global GC [5:46].

Three judgments, with evidence below:

- **MMTk is neither the default GC nor the faster GC today.** In both benchmarks shown (Active Record and RailsBench), the default GC still wins; MMTk only gets close. Track it, do not ship it [21:28].
- **Ractors are ready for a side path, not a rewrite.** Use a Ractor pool around a CPU-heavy, splittable, freezable stage; do not swap out Rails' request thread pool [17:11].
- **Both lines meet at the GC.** Ractors still share the heap, and one stop-the-world GC stops every Ractor [19:57]. That is what MMTk is meant to fix, but it has no generational collection yet [26:02].

The material is the talks' auto-generated captions, cited as `[mm:ss]`. Speech recognition mangles names (Immix appears as imix/IMIX, malloc as maloc). Where the captions do not cover a mechanism, this article says so instead of filling the gap.

</details>

## 一、MMTk 是什么：一个用 Rust 写的可替换 GC 框架

MMTk 的全称是 Memory Management Toolkit，由澳大利亚国立大学（ANU）开发，语言无关，用 Rust 实现，内部包含多种 GC 算法；它已经被集成进 OpenJDK、Julia、V8 和 Ruby [7:42]。对 Ruby 来说，关键不在于“又有一个 GC”，而在于它是一个**可替换的堆管理器**：VM 只要实现 MMTk 的 API，就能在多种算法之间选。

它进入 Ruby 的路径是 3.4 的 modular GC。第一步把原来全在 `gc.c` 里的实现拆开：`default.c` 装 mark-sweep-compact 的默认实现，`gc.c` 只剩 VM 与 GC 之间的那一层 [6:18]。第二步让默认 GC 能独立于 VM 编译，作为共享库加载，通过 GC API 与 VM 通信 [6:50]。MMTk 就是这套 API 下的另一个实现 [7:06]。

讲者给出的直接收益有三个，不是“算法更新潮”这种理由：可选算法更多（默认只有 mark-sweep-compact，MMTk 还有 semispace copying、Immix、LXR）[8:18]；能并行（默认 GC 完全单线程，MMTk 把标记/清扫拆成 work packet 分给多个 worker）[9:08]；对象尺寸不受档位限制（默认只有 12 档 slot，40B 到 1024B）[10:55]。

但“算法多”不等于“都能用”。Ruby VM 要求 GC 支持 pinning——把某些对象钉住、不许移动；native C 栈上的对象就属于不能动的那类。semispace copying 要求所有对象都能移动，因此在 Ruby 里直接被排除 [8:46]。标题里的“接管”是路线，不是现状：MMTk 目前只是 3.4 引入的可选实现 [2:01]，讲者只说它是团队正在做的另一个实现，没有给出成为默认的时间表 [7:11]。

<details markdown="1">
<summary>English</summary>

MMTk stands for Memory Management Toolkit. It is developed at the Australian National University, language-agnostic, written in Rust, and ships several GC algorithms; it has been integrated into OpenJDK, Julia, V8, and Ruby [7:42]. For Ruby, the point is not "another GC" but a **replaceable heap manager**: once a VM implements MMTk's API, it can choose among algorithms. It reached Ruby through modular GC in 3.4. First, the implementation that used to live entirely in `gc.c` was split: `default.c` holds the mark-sweep-compact collector, and `gc.c` becomes only the layer between the VM and the GC [6:18]. Second, the default GC was made buildable independently, loadable as a shared library and talking to the VM through a GC API [6:50]. MMTk is another implementation behind that same API [7:06].

The speaker names three concrete benefits: more algorithms (the default only has mark-sweep-compact; MMTk also offers semispace copying, Immix, and LXR) [8:18]; parallelism (the default is completely single-threaded, while MMTk splits marking and sweeping into work packets across workers) [9:08]; and no slot-size ceiling (the default has 12 slots from 40 B to 1,024 B) [10:55].

More algorithms does not mean all are usable. The Ruby VM requires pinning — marking certain objects immovable — and objects on the native C stack are in that category. Semispace copying requires every object to move, so Ruby cannot use it [8:46]. "Taking over" in the title is a direction, not the current state: MMTk is an opt-in implementation added in 3.4 [2:01]; the speaker describes it as the other implementation the team is actively working on and gives no timetable for it becoming the default [7:11].

</details>

## 二、CRuby 的默认 GC 到底卡在哪

先按讲者的定义：GC 不只回收对象，它有三项职责——分配对象、判断哪些还活着、回收死对象的内存 [2:37]。CRuby 的默认实现是 mark-sweep-compact，三个阶段：mark、sweep、compact；compact 是可选的，默认关闭，因为开销大 [3:06]。

标记从 roots 出发——全局变量、常量、栈上的对象——沿对象图走，把可达对象从灰标到黑，剩下的白色就是死的 [3:23]。sweep 扫描整个堆回收白色对象，同时释放它们占用的额外资源，比如额外分配的内存和打开的文件描述符 [4:36]。compact 把存活对象挪向堆的一端，减少碎片、改善 CPU cache 局部性，并把尾部连续内存还给系统 [5:01]。

第一个卡点是**单线程**。讲者的原话是默认 GC “completely singlethreaded”，而今天的机器有 6 到 32 个核 [9:08]。他给的 GC cycle profile 里，标记约占 2/3，清扫占 1/3 [9:31]；同一个 cycle 换到 16 个 MMTk worker 上，38.5ms 降到 11.9ms，三倍多 [10:36]。注意这是 GC cycle 的墙钟时间，不是应用的端到端延迟。

第二个卡点是**固定档位的分配器**。默认 GC 只有 12 档 slot，从 40B 到 1024B；对象放不进档位就浪费内存，超过 1024B 则要走 malloc 向系统要内存 [10:55]。free list 分配还有一个隐蔽成本：它要读刚刚分配出去的那个对象，才能把链表推进到下一格，这是一次昂贵的内存读 [17:21]。MMTk 用 bump pointer，只维护 cursor 和 limit 两个变量 [17:31]。

第三个特征不是“卡点”，而是默认 GC 的底牌：**分代**。默认 GC 把新对象标为 young，记录它活过了多少个 GC cycle，到 3 个就晋升为 old；minor GC 只扫 young，major GC 才扫全部 [24:09]。这条优化建立在“大多数对象死得早”的弱分代假设上，讲者说这对大多数应用成立 [23:20]。MMTk 目前没有这一层：sticky Immix 还没做，所以每一轮 MMTk GC 都是 major，扫所有对象 [26:02]。

需要说明字幕没有覆盖的部分：讲者没有讲 CRuby 的 page 结构（heap page 如何组织），只讲了 slot、free list 和堆增长；他也没有把默认 GC 描述成增量或并发标记，原话就是单线程 [9:08]。暂停时长分布同样没有给（演讲未给出量化），只给了单次 cycle 里 mark/sweep 的占比 [9:31]。Edy Silva 在另一场里把 Ruby 的 GC 称为 stop-the-world [26:08]，但两场都没有给暂停的 p50/p99。

<details markdown="1">
<summary>English</summary>

A GC does three jobs: allocate objects, decide which are alive, and reclaim dead ones [2:37]. CRuby's default is mark-sweep-compact, with mark, sweep, and compact phases; compaction is optional and off by default because it is expensive [3:06]. Marking starts from the roots — globals, constants, stack objects — walks the object graph, and turns reachable objects from gray to black; what stays white is dead [3:23]. Sweeping scans the heap, reclaims white objects, and releases their extra resources such as additional memory and open file descriptors [4:36]. Compaction slides live objects toward one end, reducing fragmentation, improving cache locality, and returning a contiguous chunk to the OS [5:01].

The first limit is **single-threaded execution**. The speaker's words are "completely singlethreaded", while machines today have 6 to 32 cores [9:08]. In his GC-cycle profile, marking takes about two thirds and sweeping one third [9:31]. The same cycle across 16 MMTk workers drops from 38.5 ms to 11.9 ms, more than three times faster [10:36]. That is GC-cycle wall time, not application latency.

The second limit is the **fixed-slot allocator**. The default GC has 12 slot sizes from 40 B to 1,024 B; an object that does not fit wastes space, and anything larger goes to malloc [10:55]. Free-list allocation also has a hidden cost: it must read the object it just handed out in order to advance the list, an expensive memory read [17:21]. MMTk's bump pointer only maintains a cursor and a limit [17:31].

The third trait is not a limit but the default GC's trump card: **generations**. New objects are marked young, their survival count is tracked, and after three cycles they are promoted to old; minor GCs scan only young objects, major GCs scan everything [24:09]. This relies on the weak generational hypothesis — most objects die young — which the speaker says holds for most applications [23:20]. MMTk lacks this layer: sticky Immix is missing, so every MMTk GC is a major GC that scans all objects [26:02]. Two gaps in the captions: the speaker does not describe CRuby's page structure, only slots, free lists, and heap growth; nor does he describe the default GC as incremental or concurrent — his words are single-threaded [9:08]. Pause distributions are not given either (no numbers in the talk), only the mark/sweep split within a cycle [9:31]. Edy Silva calls Ruby's GC stop-the-world in the other talk [26:08], but neither gives p50/p99 pauses.

</details>

## 三、接进 Ruby 的工程难点：字幕讲了两件半

接 MMTk 要回答五件事：对象 header 与布局、moving GC 和 C 栈/保守栈的冲突、write barrier、safepoint、最终 release 形态。Peter Zhu 的字幕只覆盖了其中两件半，剩下的必须标注为空白，不能替讲者补。

**第一件：不能动的对象。** Ruby VM 要求 GC 支持 pinning；native C 栈上的对象不能移动，所以任何“所有对象都必须能搬”的算法（semispace copying）都出局 [8:46]。这是 moving GC 与 C 栈冲突的具体形态。字幕没有展开 C 扩展如何注册根、保守栈扫描怎么做——它只把原因归到 native C 栈上的对象不能动 [8:55]。

**第二件：moving Immix。** Immix 比 mark-sweep-compact 强在两点。其一，它把标记和压缩合并：对象被标活的瞬间就搬走，因此一个对象只被扫一次；mark-sweep-compact 要先扫一遍标记、再扫一遍搬移 [12:24]。其二，它只压缩最碎的块：堆被切成 32KB 的 block，用上一轮 GC 的数据挑出碎片最严重的 block，只搬这些 block 里的对象，而不是把每个对象都当搬移候选 [13:00]。

去年的 MMTk 只有 non-moving Immix，所有对象都被 pin 住、不能动 [13:36]。今年加了 moving Immix 的 PR，但讲者自己说性能“有些 benchmark 略快、有些更慢”，并不是一个已经收尾的优化 [13:53]。这是“能移动”到“移动得划算”之间的差距。

**半件：VM 与 GC 的边界。** modular GC 把默认 GC 变成共享库，通过 API 与 VM 通信 [6:50]；MMTk 这一侧把工作拆成 work packet，交给多个 worker 线程并行跑 [9:47]。分配器也受这条边界影响：MMTk 的 bump pointer 起初每次分配都要调用 MMTk 库，函数调用开销抵消了收益；今年在 C binding 里加了快路径，字符串分配 benchmark 快 4% [17:43][18:26]。work packet 解释了并行从哪里来，但没有解释 GC 线程与 Ruby 线程如何协调——safepoint 在字幕里一次都没出现。

**字幕明确没有讲的部分：** 对象 header 在 MMTk 下怎么布局、write barrier 怎么实现、GC 与 VM 的 safepoint 如何握手、MMTk 什么时候进入正式 release 或成为默认。讲者只说到 MMTk 在 3.4 作为 modular GC 的可选项引入，当时比默认 GC 慢一倍 [2:01]；今年做了三项优化，仍然更慢 [22:35]。没有版本号，就没有“什么时候能用上”的答案——这是演讲的空白，不是可以外推的路线图。

<details markdown="1">
<summary>English</summary>

The usual outline here has five items: object headers and layout, moving GC versus the C stack/conservative stack, write barriers, safepoints, and the eventual release shape. Peter Zhu's captions cover two and a half. The rest must be marked as gaps rather than filled in. **One: objects that cannot move.** The Ruby VM requires pinning. Objects on the native C stack cannot move, which rules out any algorithm that requires every object to be movable, such as semispace copying [8:46]. That is the concrete form of the moving-GC/C-stack conflict. The captions do not explain how C extensions register roots or how conservative stack scanning works; they only attribute the constraint to native C stack objects [8:55].

**Two: moving Immix.** Immix beats mark-sweep-compact in two ways. It fuses marking and compaction: an object is moved the moment it is marked live, so it is scanned once, whereas mark-sweep-compact scans live objects once to mark and again to move [12:24]. And it compacts selectively: the heap is split into 32 KB blocks, previous-cycle data identifies the most fragmented blocks, and only objects in those blocks move [13:00].

Last year MMTk only had non-moving Immix, where every object was pinned [13:36]. This year's moving-Immix PR is mixed: slightly faster in some benchmarks and slower in others [13:53]. That is the gap between "objects can move" and "moving pays off".

**Half: the VM/GC boundary.** Modular GC turns the default collector into a shared library that talks to the VM through an API [6:50]; on the MMTk side, work is split into packets and run across worker threads [9:47]. Allocation feels the same boundary: MMTk's bump pointer initially called into the MMTk library on every allocation, and the call overhead cancelled the benefit; this year's fast path in the C binding made a string-allocation benchmark 4% faster [17:43][18:26]. The work packets explain where parallelism comes from, not how GC threads coordinate with Ruby threads — safepoints never appear in the captions. **What the captions do not cover:** object header layout under MMTk, write-barrier implementation, GC/safepoint handshakes, and when MMTk reaches a formal release or becomes the default. The speaker only says MMTk arrived in 3.4 as an opt-in modular GC and was twice as slow as the default [2:01]; this year's three improvements still leave it slower [22:35]. Without a version number there is no answer to "when can I use it" — that is a gap in the talk, not a roadmap to extrapolate.

</details>

## 四、对 Rails 应用意味着什么

先看讲者自己给的两个 benchmark。**Active Record**：MMTk 的 dynamic heap 单次迭代 845ms，换成 Ruby heap 增长算法后 233ms（快 3.6 倍）；默认 GC 只要 148ms，比 Ruby heap 再快 60% [21:28]。内存方面，dynamic heap 77MB，Ruby heap 86MB（+10%）；默认 GC 68MB，也就是说 Ruby heap 比默认多 26% [21:54]。

**RailsBench**：Ruby heap 的耗时约为 dynamic heap 的一半，默认 GC 仍然略快；Ruby heap 比默认多 27% 内存 [22:12]。

所以“换 GC = 免费提速”不成立。讲者的总结是 MMTk 的 Ruby 实现 “still a lot slower” [22:35]，尽管开头说今年已经“almost on par” [12:18]。这两句不矛盾：某些 benchmark 接近，但他展示的两个 Rails 相关 benchmark 都是默认 GC 赢，而且差距不是几个百分点（148 vs 233ms）。

机制上为什么不划算，有两个硬原因。第一，MMTk 没有分代：每一轮都扫全堆，堆越大、活得越久，这笔固定成本越明显 [26:02]。第二，堆增长算法如果照搬 MMTk 的 dynamic heap（mem balancer，为浏览器省内存设计），GC 会跑得太频繁；Ruby heap 就是为纠正这一点写的，目标 60% used / 40% empty，GC 后至少 20% empty 以避免 thrashing，超过 65% empty 才还内存 [19:28]。这两个都不是调参能解决的。

那哪些负载**可能**受益？从机制推，是多核、堆大、长驻、GC 占 wall time 比例高、分配尺寸杂（大量对象落在 40-1024B 的档位之外）的服务 [9:08]。对暂停敏感、瓶颈是单次 GC cycle 墙钟时间的服务，16 worker 把 38.5ms 压到 11.9ms 是实打实的方向 [10:36]。但这是**推论**，不是演讲的结论：字幕没有给出任何真实 Rails 应用的 MMTk 数据，只有 Active Record 和 RailsBench 两个 benchmark（演讲未给出更多）。

还有一条容易被忽略：默认 GC 自己也在动。讲者说一个月前默认 GC 也从 free list 换成了 bump pointer，这会进 Ruby 4.1 [15:35]。所以基线不是静止的——拿今天的 MMTk 和去年的 CRuby 比，会高估收益。对大多数请求型 Rails 应用，先等 MMTk 补上 sticky Immix，比现在迁移更划算 [22:53]。

<details markdown="1">
<summary>English</summary>

Start with the two benchmarks shown. **Active Record**: MMTk's dynamic heap takes 845 ms per iteration; the Ruby heap growth algorithm brings that to 233 ms (3.6x faster). The default GC takes 148 ms, another 60% faster than the Ruby heap [21:28]. On memory, the dynamic heap uses 77 MB and the Ruby heap 86 MB (+10%); the default uses 68 MB, so the Ruby heap needs 26% more than the default [21:54]. **RailsBench**: the Ruby heap takes about half the time of the dynamic heap, the default GC is still slightly faster, and the Ruby heap uses 27% more memory than the default [22:12].

So "swap the GC, get free speed" does not hold. The speaker's summary is that MMTk's Ruby implementation is "still a lot slower" [22:35], even though he says earlier it is "almost on par" [12:18]. Both can be true: some benchmarks are close, but the two Rails-related ones are won by the default GC, and not by a few percent (148 vs 233 ms).

Two hard reasons explain the gap. First, MMTk has no generations: every cycle scans the whole heap, and that fixed cost grows with heap size and object lifetime [26:02]. Second, reusing MMTk's dynamic heap (the mem-balancer algorithm designed to save memory in browsers) makes Ruby run GC far too often; the Ruby heap corrects that, targeting 60% used / 40% empty, requiring at least 20% empty after a cycle to avoid thrashing, and releasing memory only above 65% empty [19:28]. Neither is a tuning problem. Which workloads **might** benefit? Reasoning from the mechanics: multi-core machines, large and long-lived heaps, a high GC share of wall time, and mixed object sizes (many objects outside the 40-1,024 B slots) [9:08]. For pause-sensitive services whose bottleneck is the wall time of a single GC cycle, cutting 38.5 ms to 11.9 ms across 16 workers points in a real direction [10:36]. But this is an inference, not the talk's conclusion: the captions contain no MMTk data from a real Rails application, only the Active Record and RailsBench benchmarks (nothing more is given).

One more thing is easy to miss: the default GC is moving too. A month before the talk, it switched from a free list to a bump-pointer allocator, shipping in Ruby 4.1 [15:35]. The baseline is not standing still, so comparing today's MMTk with last year's CRuby overstates the gain. For most request-serving Rails apps, waiting for sticky Immix is a better trade than migrating now [22:53].

</details>

## 五、Ractors 在 4.0：消息传递模型与可用性边界

Ruby 原本有三个并发原语：process、thread、fiber。只有 process 是真并行 [3:48]；thread 和 fiber 都受 GVL 约束，一次只有一个线程能执行 Ruby 代码 [4:05]；fiber 还是协作式的，要自己让出 [4:18]。Ractor 是 actor model 的 Ruby 版 [4:39]：每个 Ractor 有自己的状态，彼此隔离，只通过消息通信；GVL 是 **per Ractor** 的，所以多个 Ractor 能真正并行，而且调度是 preemptive 的，不需要自己排 [5:04]。actor 的运行时结构就是 mailbox：消息入队，actor 一条条处理 [8:34]。

讲者用 ping/pong 演示了长驻 Ractor 的写法：一个循环阻塞在 receive 上，按消息类型决定回什么、什么时候退出 [11:11]。4.0 的变化，他没有给 changelog，只演示了 4.0.2 上的行为和 API，能确认的有三处：

- **性能**：在 14 核 M4 上，矩阵乘法用 Ractors 已经和 processes 接近。他第一次跑出坏结果是因为用错了 Ruby 版本，换到 4.0.2 后数字才合理 [5:46]。
- **API 形状**：`Ractor.new` 接一个 block [7:55]，`r.value` 等它跑完并取返回值 [9:43]；`Ractor.select` 像 `IO.select` 一样，等一组 Ractor 里先完成的那个 [10:28][10:42]。讲者没有展开 `select` 返回值的精确形状（字幕此处不清晰）。
- **port**：4.0 新增的 mailbox API。一个 Ractor 可以有多个 port，每个 Ractor 还有默认 port；发消息时把 sender 的 port 一起传过去，收的时候能知道是谁发的 [12:20][12:47]。

约束没有消失。跨 Ractor 的对象只有三条路：shareable（本身可共享，或用 `make_shareable` 深冻结）、copy、move [16:02]。整个应用必须 Ractor-safe；Rails 源码里的全局变量/类变量就是反例，讲者说框架不改写就用不了，Puma、Falcon 也因此没有采用 [15:41]。运行时还有一个坑：spawn 出去的 Ractor 必须等（`value` 或 `join`），否则主 Ractor 结束、VM 退出，结果拿不到 [14:02]。

最关键的限制在 GC：Ractors 仍共享 heap 和 GC，一次 stop-the-world GC 会把所有 Ractor 停住；讲者还观察到 Ractors 下 GC 被调用得比 fork 更频繁 [19:57]。他在结尾把“shared heap + stop-the-world GC”列为尚未解决的一项 [26:08]。所以 Ractor 解决的是“Ruby 代码不能并行”，不解决“GC 会停世界”。

<details markdown="1">
<summary>English</summary>

Ruby historically has three concurrency primitives: processes, threads, and fibers. Only processes run truly in parallel [3:48]; threads and fibers are constrained by the GVL, so only one thread executes Ruby code at a time [4:05], and fibers are cooperative and must yield [4:18]. A Ractor is Ruby's actor model [4:39]: each Ractor owns its state, is isolated, and communicates only by messages. The GVL is **per Ractor**, so multiple Ractors run in parallel with preemptive scheduling [5:04]. The runtime structure is a mailbox: messages are enqueued and handled one at a time [8:34]. The ping/pong example shows the long-lived pattern: a loop blocks on receive, decides what to reply based on the message, and exits on shutdown [11:11]. The talk gives no changelog for 4.0; it demonstrates behavior and APIs on 4.0.2. Three things are confirmed:

- **Performance**: on a 14-core M4, Ractors come close to processes on matrix multiplication. His first bad result came from running the wrong Ruby version; 4.0.2 produced sensible numbers [5:46].
- **API shape**: `Ractor.new` takes a block [7:55], `r.value` waits for it and returns the block's value [9:43]; `Ractor.select` waits, IO-select style, for whichever Ractor finishes first [10:28][10:42]. The speaker does not spell out the exact shape of `select`'s return value (unclear in the captions).
- **Ports**: the new mailbox API in 4.0. A Ractor can have several ports plus a default port; a sender passes its own port along, so the receiver knows who sent the message [12:20][12:47].

The constraints remain. An object crossing a Ractor boundary has three options: shareable (already shareable, or deep-frozen via `make_shareable`), copied, or moved [16:02]. The whole application must be Ractor-safe; globals and class variables in Rails are the counterexample, and the speaker says frameworks would need a massive rewrite, which is why Puma and Falcon have not adopted Ractors [15:41]. There is also a runtime trap: every spawned Ractor must be awaited (`value` or `join`), otherwise the main Ractor finishes, the VM exits, and the results are lost [14:02].

The biggest limitation is the GC: Ractors still share the heap and the collector, and one stop-the-world GC stops every Ractor; the speaker also observed GC running more often with Ractors than with forks [19:57]. He closes by listing "shared heap + stop-the-world GC" as unresolved [26:08]. Ractors fix "Ruby code cannot run in parallel"; they do not fix "the GC stops the world".

</details>

## 六、什么场景值得现在试 Ractors

值得试的形状很具体：**CPU 密集、数据可切分、每块输入能冻结**。讲者的矩阵乘法按行切分，每个 worker 算一段行，再把结果汇总回主 Ractor [7:07]。更接近生产的例子是 Karafka：反序列化占某些 workflow 的 80%~99% CPU [22:23]，作者把 Ractor pool 只放在反序列化这一段，后面的 worker pool 原样不动 [23:56]。这是最可复制的模式——旁路加速，不是替换架构。

不值得试的也很具体：共享大量可变状态（Rails 的类变量、全局配置）[17:11]；想把 Puma 的线程池直接换成 Ractor（讲者明确说没有 web server 这么做，Rails 要大改）[14:30]。关于 C 扩展，字幕没有展开“哪些扩展不是 Ractor-safe”，也没有给清单；它只给了一个总前提——整个应用必须 Ractor-safe [15:41]。这部分要按扩展自己的 Ractor 支持去查，演讲未给出（字幕此处不清晰）；关键路径上非 Ractor-safe 的 C 扩展越多，越不适合现在迁移。

最小可跑的示例，按 4.0 的 API 写：

```ruby
rows = [[1, 2, 3], [4, 5, 6], [7, 8, 9], [10, 11, 12]].map(&:freeze).freeze
workers = rows.each_slice(2).map do |slice|
  Ractor.new(slice.freeze) do |batch|
    batch.map { |row| row.map { |n| n * 2 } }
  end
end
p workers.flat_map(&:value)
```

这段代码在 4.0 上的前提，逐条对应字幕：

- **Ruby 4.0+**。讲者用的是 4.0.2 [6:38]；`Ractor#value` 是他演示的取值方式 [9:43]。本机只有 3.4，3.4 的对应方法是 `take` 而不是 `value`，示例按 4.0 写；语法在 3.4.11 上通过，把 `value` 换成 `take` 后实跑得到 `[[2, 4, 6], [8, 10, 12], [14, 16, 18], [20, 22, 24]]`。
- **输入必须 shareable**。`slice.freeze` 是这里的必要条件；不可共享的对象传给 `Ractor.new` 会报隔离错误 [16:02]。深层结构要 `Ractor.make_shareable`，它会深冻结整个对象 [18:56]。
- **主 Ractor 必须等**。`workers.flat_map(&:value)` 不只是取结果，也是让主 Ractor 等到所有 worker 结束；不等就可能拿不到结果 [14:02]。
- **接受 GC 会停住所有 Ractor**。这段代码算得再并行，遇到 stop-the-world GC 也会一起停 [19:57]。

如果数据不能冻结，就不要硬上 Ractor：copy 有成本，shareable 要求对象真的不再变；move 是第三条路，但字幕没有展开它的语义（字幕此处不清晰）[16:20]。这三条里没有一条是“加个参数就好”。

<details markdown="1">
<summary>English</summary>

The shape that works is specific: **CPU-bound, splittable, and freezable input**. The matrix example splits by rows; each worker computes a slice and returns it to the main Ractor [7:07]. The production-shaped example is Karafka: deserialization accounts for 80-99% of CPU in some workflows [22:23], and the author put a Ractor pool around only that stage while leaving the existing worker pool untouched [23:56]. That is the most reusable pattern — a side-path speedup, not an architecture swap.

The anti-patterns are equally specific: large amounts of shared mutable state (Rails class variables, global config) [17:11], and replacing Puma's thread pool with Ractors (the speaker says no web server does this, and Rails would need a massive rewrite) [14:30]. On C extensions, the captions do not discuss which extensions are not Ractor-safe and give no list; they only state the precondition that the whole app must be Ractor-safe [15:41]. Check each extension's own Ractor support; the talk does not cover it (unclear in the captions). The more non-Ractor-safe C extensions on the critical path, the less suitable Ractors are today.

A minimal example, written against the 4.0 API:

```ruby
rows = [[1, 2, 3], [4, 5, 6], [7, 8, 9], [10, 11, 12]].map(&:freeze).freeze
workers = rows.each_slice(2).map do |slice|
  Ractor.new(slice.freeze) do |batch|
    batch.map { |row| row.map { |n| n * 2 } }
  end
end
p workers.flat_map(&:value)
```

The preconditions on 4.0, mapped to the captions:

- **Ruby 4.0+**. The speaker runs 4.0.2 [6:38], and `Ractor#value` is how he retrieves results [9:43]. This machine only has 3.4, where the equivalent is `take`, not `value`; the example follows 4.0. Its syntax passes on 3.4.11, and replacing `value` with `take` produces `[[2, 4, 6], [8, 10, 12], [14, 16, 18], [20, 22, 24]]`.
- **Input must be shareable**. `slice.freeze` is required; passing a non-shareable object to `Ractor.new` raises an isolation error [16:02]. For nested structures use `Ractor.make_shareable`, which deep-freezes the object [18:56].
- **The main Ractor must wait**. `workers.flat_map(&:value)` does not just collect results; it makes the main Ractor wait for every worker. Without waiting, results can be lost [14:02].
- **Accept that GC stops every Ractor**. No matter how parallel the computation, a stop-the-world GC pauses all of them [19:57].

If the data cannot be frozen, do not force Ractors: copying costs, shareable requires the object to truly stop changing, and move is a third option whose semantics the captions do not spell out (unclear) [16:20]. None of those is a flag you can flip.

</details>

## 七、要做什么

顺序是：先观测，再隔离实验，最后才谈迁移。下面每一行都对应前面某一节的机制，不是通用建议。

| 你的应用 | 现在做什么 | 观察什么指标 |
| --- | --- | --- |
| 所有 Rails 应用 | 先量 GC，不换 GC：记录 `GC.stat[:time]`、`GC.stat[:count]`、`GC.stat[:major_gc_count]` 的增量 | GC 时间占请求 wall time 的比例；major GC 频率；p99 |
| 长驻、大堆、多核，GC 占比高 | 在 staging 跟进 sticky Immix/分代进展，暂不切默认 GC [22:53] | 同 workload 下 GC cycle 时间、RSS 峰值、吞吐 |
| 大量对象落在 40-1024B 档位之外 | 记录对象尺寸分布；把 MMTk 当候选，不当默认 [10:55] | 堆增长曲线；malloc 调用；RSS |
| CPU 密集、输入可切分、无共享可变状态 | 抽成纯函数，冻结输入，用 Ractor pool 只包这一段；先旁路，不动请求线程池 [23:56] | wall time、CPU 利用率、p99、GC 暂停次数 |
| 依赖类变量/全局配置/可变常量 | 先做 Ractor-safety 审计，不改架构 [17:11] | 审计清单里剩余的可变全局状态数量 |
| 反序列化/解析占 CPU 大头 | 照 Karafka 的模式：listener → Ractor pool → 原 worker pool [23:56] | 反序列化阶段耗时；端到端延迟；GC 次数 |

两条判定线：MMTk 只有在“GC 时间占 wall time 的比例”可测地高、且 sticky Immix 落地后才值得迁移；Ractors 只有在输入能冻结、且那一段是纯 Ruby CPU 工作时才值得抽出来。两条都不满足时，最值的动作是把 GC 和 CPU 的基线量出来，而不是换运行时。

<details markdown="1">
<summary>English</summary>

The order is: observe first, experiment in isolation second, migrate last. Every row maps to a mechanism from the sections above, not to generic advice.

| Your app | Do this now | Watch this |
| --- | --- | --- |
| Any Rails app | Measure the GC, do not swap it: track deltas of `GC.stat[:time]`, `GC.stat[:count]`, `GC.stat[:major_gc_count]` | GC time as a share of request wall time; major GC frequency; p99 |
| Long-lived, large heap, many cores, high GC share | Follow sticky Immix / generational progress on staging; do not switch the default GC yet [22:53] | GC cycle time on the same workload, RSS peak, throughput |
| Many objects outside the 40-1024 B slots | Record the object size distribution; treat MMTk as a candidate, not a default [10:55] | Heap growth curve, malloc calls, RSS |
| CPU-bound, splittable input, no shared mutable state | Extract a pure function, freeze the input, wrap only that stage in a Ractor pool; side path first, never the request thread pool [23:56] | Wall time, CPU utilisation, p99, GC pause count |
| Depends on class variables, globals, mutable constants | Run a Ractor-safety audit first; do not change the architecture [17:11] | Remaining mutable global state on the audit list |
| Deserialisation or parsing dominates CPU | Follow the Karafka shape: listener → Ractor pool → existing worker pool [23:56] | Time in the deserialisation stage, end-to-end latency, GC count |

Two decision lines: MMTk is worth migrating only when GC's share of wall time is measurably high and sticky Immix has landed; Ractors are worth extracting only when the input can be frozen and that stage is pure Ruby CPU work. If neither holds, the highest-value action is to measure the GC and CPU baseline, not to switch runtimes.

</details>

## 参考

- [Building the Next-Generation Garbage Collector in Ruby](https://www.youtube.com/watch?v=0t6cLIk1B5Y)，Peter Zhu，RubyConf 2026（2026-07-14）。关键数字：[10:36] 的 38.5ms→11.9ms。
- [Ractors in Ruby 4.0: Message Passing Without the Pain](https://www.youtube.com/watch?v=u7f-s_AJnXA)，Edy Silva，RubyConf 2026（2026-07-14）。关键限制：[19:57] 的共享堆与 STW GC。
- 字幕由 YouTube 自动生成，术语与数字可能有个别识别错误；引用以时间戳为准，回看录像即可核对。

<details markdown="1">
<summary>English</summary>

- [Building the Next-Generation Garbage Collector in Ruby](https://www.youtube.com/watch?v=0t6cLIk1B5Y), Peter Zhu, RubyConf 2026 (2026-07-14). Key number: 38.5 ms to 11.9 ms at [10:36].
- [Ractors in Ruby 4.0: Message Passing Without the Pain](https://www.youtube.com/watch?v=u7f-s_AJnXA), Edy Silva, RubyConf 2026 (2026-07-14). Key limitation: shared heap and STW GC at [19:57].
- The captions are YouTube auto-generated, so a term or number may be misrecognised; the timestamps are there so you can check against the recording.

</details>
