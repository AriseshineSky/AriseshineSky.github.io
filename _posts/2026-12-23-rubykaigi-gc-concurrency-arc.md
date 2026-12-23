---
title: "从 MMTk 到并行 Hash：Ruby 内存与并发的下一站"
date: 2026-12-23 12:00:00 +0800
categories: [rubykaigi, gc-memory]
tags: [rubykaigi, ruby, gc, mmtk, ractor, gvl, hash, concurrency, memory]
description: >-
  2023–2026 四届 RubyKaigi 的 GC 与并发主线：MMTk 从慢一倍追到接近默认 GC（16 worker 下 38.5ms→11.9ms），
  模块化 GC 把收集器变成可加载共享库，写屏障校验 GC 一次找出 30 个 bug；并发侧 TruffleRuby 的并行 Hash
  与 Karafka 的线程协调 Ractor 池给出两个可落地的模式，而 Ractor-local GC 仍未发布。
---

> 本栏目第 3 篇 · 素材：RubyKaigi 2023–2026 的 GC、内存、Ractor 与并发相关 talk（链接与时间戳见正文）。
> 专栏导航：[RubyKaigi 精读](/learning/rubykaigi/) · 四年总览：[RubyKaigi 2023–2026 技术地图](/posts/rubykaigi-2023-2026-technical-map/)。

Ruby 的内存和并发在 2023–2026 这四年里走到同一个瓶颈上：**CRuby 的堆是全局共享的**。只要堆共享，GC 就要在收集时停掉所有线程和 Ractor；只要 GVL 存在，Ruby 线程就只能并发不能并行；而对象一旦移动或跨线程共享，C 扩展、写屏障和引用更新就全部要跟上。

这四年里所有看起来零散的项目——MMTk、模块化 GC、Ractor-local GC、写屏障校验、TruffleRuby 的并发 Hash、Karafka 的 Ractor 池——其实都在回答同一个问题：**怎么在不破坏 Ruby 语义和兼容性的前提下，把"共享"拆小。** 本文按这条线索把这几年最值钱的几场串起来。

## TL;DR

- **MMTk 从"能跑"走到"接近默认"**：2023 年还比内置 GC 慢、Immix 在 Rails 上崩溃；2026 年 16 个 MMTK worker 把 38.5 ms 的 GC 周期压到 11.9 ms，bump-pointer 分配快路径让字符串基准快约 4%，但 ActiveRecord 基准默认 GC 148 ms vs Ruby-heap MMTK 233 ms，还差分代回收 Sticky Immix。
- **模块化 GC 是承重变更**：`gc.c` 拆成 VM↔GC 接口层和默认收集器 `default.c`（2025），替代收集器作为共享库加载；没有这个接口，MMTk 和后面的写屏障校验 GC 都落不了地。
- **写屏障校验把极难复现的 GC bug 变成测试项**：`WB check` 只做验证不做优化，快照对象引用、记录每次屏障、复查新引用，一次找出 30 个真实 bug（约一半是 Ruby 4 新引入的），`make test-all` 约一分半。
- **减少共享才敢并行**：TruffleRuby 的 Hash 只在多线程可达那一刻切换并发存储策略，单线程路径零回退，44 线程扩展约 20–22 倍；Karafka 的常驻 Ractor 池把 CPU 密集反序列化拉到约 2–5.7 倍，前提是 deserializer 返回冻结数据。
- **但 Ractor-local GC 还没发布**：2023/2024 已经确认共享堆导致全 Ractor GC 停顿和页竞争，2026 年仍明确说 Ractor-local GC "还在做"；今天的 Ractor 适合切出局部后台子系统，不适合把整个 Rails 迁过去。

<details markdown="1">
<summary>English · TL;DR</summary>

- **MMTk went from "boots" to "almost on par"**: in 2023 it was slower than the built-in GC and Immix crashed on Rails; in 2026, 16 MMTK workers cut a 38.5 ms GC cycle to 11.9 ms, a bump-pointer fast path is ~4% faster on strings, but ActiveRecord still shows 148 ms (default) vs 233 ms (Ruby-heap MMTK) and generational Sticky Immix is missing.
- **Modular GC is the load-bearing change**: `gc.c` split into the VM↔GC layer and the default collector `default.c` (2025), and alternative collectors load as shared libraries; without this interface neither MMTk nor the validating GC could ship.
- **Write-barrier validation turns rare GC bugs into a test**: `WB check` validates without optimizing; it snapshots references, records every barrier, and re-checks new references, finding 30 real bugs (~half new in Ruby 4) in a ~90-second `make test-all`.
- **Less sharing enables parallelism**: TruffleRuby switches a Hash to concurrent storage only when it becomes multi-thread reachable, with zero single-threaded regression and ~20–22× scaling at 44 threads; Karafka's persistent Ractor pool gives ~2–5.7× on CPU-bound deserialization, requiring frozen deserializer output.
- **Ractor-local GC is still unreleased**: 2023/2024 established that a shared heap causes stop-the-world GC and page contention; 2026 still says Ractor-local GC is being worked on. Ractors are for carving out local background subsystems, not migrating a whole Rails app.

</details>

## 一、2023：MMTk 与 Ruby GC 的 29 年假设

**Plug & Play Garbage Collection with MMTk**（Matt Valentine-House，[视频](https://www.youtube.com/watch?v=chhNDhyPbyc)）先讲历史：Ruby 0.95（1995-12）的内存管理只有 562 行，后来长到 14,000 多行；`RVALUE` + free-list 和 1960 年代 Lisp 论文的 mark/sweep 仍能认出来（`1:00`–`2:47`）。

每一代 GC 都往 VM 里钉进一个新的假设：

| 版本 | 引入的机制 | 带来的新假设 / 代价 |
| --- | --- | --- |
| 1.9.3（2011） | 惰性 sweeping | 暂停短了，吞吐略降（`2:50`–`4:48`） |
| 2.1 | 分代 GC | 要写屏障和 remembered set；C 扩展没有写屏障，于是 Ruby 把"无屏障保护对象"钉成永不晋升、每次扫描（`5:08`–`6:56`） |
| 2.2（2014） | 增量标记 | 需要三色抽象（`7:02`–`7:36`） |
| 2.7（2019） | 压缩（compaction） | C 扩展要么提供引用更新回调，要么对象被 pinned（`8:43`–`9:40`） |
| 3.0 | 压缩与 sweep 交错 | 打破"sweep 期间对象不移动"假设，需要读屏障；代价是吞吐下降，所以默认不开压缩（`10:00`–`11:56`） |
| 3.2 | 变长分配（VWA） | 对象大小按 size pool 分档 |

MMTk 的目标是让收集器可插拔：`--mmtk` 启用，`--mmtk-plan=` 选 plan（`--version` 会显示 `+mmtk[MarkSweep]`），当时 Rails 能在 MarkSweep 下启动，Immix 在 Rails 上崩溃，整个 MMTk 比内置 GC 慢，而且很多测试失败（`22:02`–`23:25`）。但把 mark 和 move 的 C 扩展回调合成一个 tracing 回调，是后面能继续推进的关键（`26:27`–`26:43`）。

<details markdown="1">
<summary>English · 1. 2023: MMTk and 29 years of GC assumptions</summary>

Ruby's GC grew from 562 lines in Ruby 0.95 to over 14,000, accumulating assumptions: generational GC requires write barriers and remembered sets (C extensions without barriers forced unprotected objects to be never-promoted and always scanned); incremental marking needs tri-colour abstraction; compaction needs C extensions to opt in with reference-update callbacks or stay pinned; Ruby 3.0 interleaving compaction with sweep added a read barrier, so compaction stays off by default; Ruby 3.2 added variable-width allocation. MMTk exposes `--mmtk` and `--mmtk-plan=`; at that point Rails booted under MarkSweep, Immix crashed on Rails, and MMTk was slower than the built-in GC. Merging mark and move callbacks into one tracing callback was an important enabler.

</details>

## 二、2025：模块化 GC 与 Ractor-local GC 的方向

2025 年出现了两个关键变化。第一，**模块化 GC** 落地：`gc.c` 拆成 VM↔GC 接口层，默认收集器搬进 `default.c`，替代收集器可以作为共享库加载（见 2026 年 **Building the Next-Generation Garbage Collector in Ruby** `[1:38]`–`[1:53]` 的回顾）。第二，**Ractor-local GC** 被正式摆上台面（Koichi Sasada，**Toward Ractor local GC**，[视频](https://www.youtube.com/watch?v=3KR1udGT7co)）——但到 2026 年仍然明确说 "still something that is being worked on"，尚未进入任何生产 Ruby 版本（[Ragent talk](https://www.youtube.com/watch?v=aStK7eUy3sI) `[12:08]`–`[12:19]`）。

为什么难？2023 年 **Ractor reconsidered** 已经给出过证据：4 个 Ractor 在纯 CPU 方法上能到 3.7 倍，但一个分配循环（4 个对象 × 10M）比单线程**慢 2 倍**（`10:57`–`12:12`），因为 Ractor 共享堆，GC 收集时要停掉所有 Ractor（`12:21`–`14:21`）。2024 年 **Ractor Enhancements** 进一步做了受控实验：N 个 Ractor 与 N 个线程各分配 100 个数组，Ractor 触发多得多的 GC（`26:40`–`28:09`），根因是页归属——三个 Ractor 各缓存一页后，第四个 Ractor 不 GC 就无处分配，而线程之间可以复用槽位、页不能（`28:15`–`29:34`）。

同一时期，**SDB: Efficient Ruby Stack Scanning Without the GVL**（Mike Yang，[视频](https://www.youtube.com/watch?v=vJHqrRQoJsU)）从另一个方向证明了"少拿锁"的可行性：1 ms 采样、<3% CPU、不拿 GVL，只读取 `iseq` 这一个硬件原子读的字段、只扫存活线程、避开可移动对象，所以 `GC.compact` 安全（`11:30`–`17:25`）。代价是承认与 VM 更新栈之间不是严格线程安全（`16:11`–`17:25`），但在 `homeland` 上 1 ms 采样只增加 0.5% 延迟，而 Vernier 1.0 约 10%（`18:31`–`22:18`）。

<details markdown="1">
<summary>English · 2. 2025: modular GC and the Ractor-local GC direction</summary>

In 2025 modular GC shipped: `gc.c` split into the VM↔GC interface and the default collector moved into `default.c`, so alternative collectors load as shared libraries. Ractor-local GC was formally presented (Koichi Sasada, "Toward Ractor local GC"), but by 2026 it is still unreleased.

The obstacle was already visible in 2023: four Ractors scale 3.7× on CPU-bound work, but an allocation loop is 2× slower than single-threaded because the shared heap forces a stop-the-world GC across all Ractors. The 2024 enhancements talk showed page ownership is the cause: Ractors trigger far more GCs for the same allocation work, and page-level caching does not share like thread slots. SDB's 2025 stack scanner shows a different way to hold fewer locks: 1 ms sampling with <3% CPU and no GVL by reading only the hardware-atomic `iseq` word, scanning live threads and avoiding movable objects; it admits relaxed thread safety but adds only 0.5% latency on `homeland` vs ~10% for Vernier 1.0.

</details>

## 三、2026：下一代 GC 的数字

**Building the Next-Generation Garbage Collector in Ruby**（Peter Zhu，[视频](https://www.youtube.com/watch?v=9nL0BUC9GlU)）是这四年 GC 线的进度条，给出了到目前为止最完整的一组数字：

| 项目 | 数值 | 时间戳 |
| --- | --- | --- |
| 默认 GC 的槽位大小 | 40 / 80 / 160 / 320 / 640 字节（2 的幂），>640B 走系统 malloc | `11:07`–`11:15` |
| 16 个 MMTK worker 的 GC 周期 | 顺序 38.5 ms → 11.9 ms（"over three times faster"） | `9:45`–`10:53` |
| 上一年 MMTK 与默认 GC 对比 | "somewhere around twice as slow" | `12:30`–`12:40` |
| Immix 堆划分 | 32 KB block，只压缩最碎的 block | `13:30`–`13:47` |
| bump-pointer 快路径 | 字符串基准约 +4% | `17:49`–`18:49` |
| 新 Ruby heap 目标 | 60% 使用 / 40% 空，低于 20% 空触发防抖，高于 65% 空释放 | `20:31`–`21:40` |
| ActiveRecord 基准 | 默认 148 ms / Ruby-heap MMTK 233 ms / MemBalancer 845 ms；内存 68 / 86 / 77 MB | `22:04`–`22:45` |
| 默认 GC 晋升 | 存活 3 次 GC 后晋升为 old | `24:48` |
| 下一步 | Sticky Immix 分代回收（目前每次 MMTK GC 都是 major） | `23:24` |

也就是说，MMTk 已经追到**同量级**，但还没有赢：默认 GC 在 ActiveRecord 上仍快约 1.6 倍，内存也更省；MMTk 的优势在多 worker 的并行收集和可插拔性。要真正反超，需要把每次 GC 都是 major 的分代回收补上（Sticky Immix），再把分配路径从"调用进 Rust"变成免函数调用的快路径。

<details markdown="1">
<summary>English · 3. 2026: numbers from the next-generation GC</summary>

Default GC allocates in powers of two from 40 bytes up to 640 bytes (larger goes to malloc); MMTK splits the heap into 32 KB Immix blocks and only compacts fragmented ones. With 16 MMTK workers a 38.5 ms GC cycle takes 11.9 ms, over 3× faster; last year MMTK was still ~2× slower than default. The bump-pointer fast path makes strings ~4% faster; the new Ruby heap targets 60% used / 40% empty, never lets empty space fall below 20%, and releases when free space exceeds 65%. ActiveRecord still shows default 148 ms vs Ruby-heap MMTK 233 ms vs MemBalancer 845 ms, and 68/86/77 MB memory. Default GC promotes after 3 surviving cycles, while every MMTK GC is still a major GC; Sticky Immix is the planned next win.

</details>

## 四、写屏障校验 GC：把复现不了的 bug 变成测试项

**A Write Barrier Validating GC for Ruby**（John Hawthorn，[视频](https://www.youtube.com/watch?v=0avLqPbQO1k)）起点是一个真实事故：2019 年 `Hash#transform_values` 为了更快，被改成就地写值而不是调用 `rb_hash_aset`；2.7 发布约三个月后出现崩溃，而且不是在下次 GC，是在**下下次**（`2:30`–`4:07`）。

Ruby 的写屏障 API 有三个形状：`rb_obj_written(old, new)`、同时交换指针的 `rb_obj_write`（推荐），以及只收父对象的 "remember" 变体（`7:21`–`7:59`）——原台词有些被字幕吞掉，名字以源码为准。

`WB check` 的做法是把"验证"做成一个模块化的 epsilon GC（只 malloc、从不释放）：

1. 它建立在模块化 GC API（约 60 个 `rb_gc_*` 函数）之上（`14:03`–`14:06`）。
2. 快照时挂进 `gc_mark_children` 的 mark 回调，把对象当时的引用收进全局链表；之后每次写屏障记录追加到另一条链表（`15:42`–`16:08`）。
3. 复查：每个新引用要么在快照里，要么被某次屏障覆盖，否则就是 bug。

两个重要的边界条件：写 `class` 字段是安全的（类永生），只有 String 和 Array 被硬编码忽略（`18:02`–`18:25`）；分配后、下次分配前 GC 不会跑，所以这段时间填字段可以不加屏障，V8 对这段 grace period 有断言（`18:34`–`19:10`）。

结果：**找出并修了 30 个 bug**，约一半是 Ruby 4 新引入的（`24:03`–`24:15`）。talk 还提出三个下一步：debug 专用的 `gc_might_allocate` 标注、V8 式"此处无需屏障"断言、以及带引用计数味道的 GC stress（`26:33`–`27:13`）。

<details markdown="1">
<summary>English · 4. Write-barrier-validating GC: turning unreproducible bugs into tests</summary>

The trigger was a real incident: `Hash#transform_values` was optimized in 2019 to assign in place instead of `rb_hash_aset`, and about three months after Ruby 2.7 shipped it crashed — not on the next GC but the GC after that.

Ruby's barrier APIs are `rb_obj_written(old, new)`, `rb_obj_write` (also swaps the pointer; recommended), and a remember variant taking only the parent. `WB check` is a modular epsilon GC built on ~60 `rb_gc_*` functions: it snapshots an object's references via a mark callback, appends every barrier record to another list, then verifies every new reference was either in the snapshot or covered by a barrier. Writing the `class` field is safe (classes live forever) and only String/Array are hardcoded as ignored; after allocation the GC cannot run until the next allocation, so filling fields without a barrier is legal during that grace period. It found 30 bugs, about half new in Ruby 4, with `make test-all` taking ~90 seconds. Proposals include a debug-only `gc_might_allocate` annotation, a V8-style "no barrier needed" assertion, and reference-counting-flavoured GC stress.

</details>

## 五、并发：从 GVL 到并行 Hash 与线程协调 Ractor

### 5.1 GVL 与调度器

**Understanding the Ruby Global VM Lock by observing it**（Ivo Anjo，2023，[视频](https://www.youtube.com/watch?v=rI4XlFvMNEw)）说明 GVL 保护的是 VM 自身，不是业务代码：一个线程从 100,000 往下数到 0 得到 `100_011` 是合法的 Ruby 结果（`8:44`–`10:03`）。线程按 100 ms 量子轮转；一个轮询 `google.com` 的线程单独跑 17 req/s，加一个 CPU 忙线程后 1.5 秒只完成 2 次请求（`19:57`–`21:09`）。Ruby 3.2 的 C 层 GVL instrumentation + `gvl-tracing` / Perfetto 才让这些等待可见（`11:20`–`12:40`）。

2026 年 **Ruby's Scheduler: Improving I/O**（Luke Gruber，[视频](https://www.youtube.com/watch?v=eyve2hnHaMU)）把问题推到调度器设计：Ruby 是 100 ms 量子的轮转 FIFO，I/O 返回的线程排到队尾（`0:59`–`1:31`、`3:25`–`4:36`）；Go 用 10 ms 量子 + per-P run-next 槽，Python 在 I/O 返回 5 ms 后发 GIL-drop 请求（`9:58`–`13:32`）；提案是 M:N 用户态线程 + 三级 MLFQ（`13:41`–`16:00`），但前提是先有可复现的调度基准（`19:37`–`20:21`）。

### 5.2 并行 Hash：只在需要时付钱

**Making Hash Parallel, Thread-Safe and Fast!**（Benoit Daloze，2026，[视频](https://www.youtube.com/watch?v=wX_FkKkFWmY)）是这届最优雅的并发设计。背景：CRuby 的 GVL 让 Hash 线程安全但从不并行；TruffleRuby 没有 GVL，Hash 必须真正并发，但又不能拖慢单线程代码。

解法是第四种存储策略（前三种：empty、packed 最多约 3 项、buckets 保序但会静默丢写）：

- 只有当 hash 通过已有的 "became multi-thread reachable" 钩子变得多线程可达时，才在仍只有一个线程持有引用时切换（`14:47`–`15:48`）。
- 并发存储由三块组成：lock-free buckets（2001 论文）、每个 bucket 的锁自由操作（2001）、lock-free 双向插入顺序链表（2005 论文，需要 `prev` 才能 O(1) 删除）（`16:38`–`16:57`）。
- 布局锁（Cohen & Petrank 2017）支持读/写/改布局三种模式：读是乐观的加一个 flag 检查，写者设置 per-thread flag，改布局时先让读失效并等待在写的写者退出（`18:07`–`19:40`）。

基准：65,000 键、80% 读 / 10% 写 / 10% 删、1–44 线程，互斥锁在每种配置下都比无同步基线慢，而 layout lock / lightweight layout lock / stamp lock 在 44 线程扩展到约 20–22 倍（`19:59`–`21:22`）；标准单线程基准没有差异（`21:38`）。16 线程 × 1,000 个不同键的压力测试里，CRuby 得到 16,000，JRuby 和旧 TruffleRuby 会丢写或报内部错误（`9:32`–`10:04`）。

### 5.3 Ractor：局部成功，而不是全面替代

**Ractor reconsidered**（Koichi Sasada，2023，[视频](https://www.youtube.com/watch?v=Id706gYi3wk)）与 **Ractor Enhancements, 2024**（[视频](https://www.youtube.com/watch?v=hzuNr0VnuKM)）给出一条清晰的时间线：M:N 调度 + 显式同步协议后，环形消息基准在 1,000/10,000 个 Ractor 下比线程快约 100 倍（2023 `23:27`–`25:56`）；2024 年提出 `Ractor#interrupt_exec` 做跨 Ractor `require`，并复用原生定时线程做 `Timeout`（100 万次零秒超时从约 5 分钟降到 3 分 3 秒，`22:45`–`24:03`）；但 50,000 个 Ractor 创建在 GC 开启时显著更慢（`25:11`–`29:34`）。

2026 年 **Thread-Coordinated Ractors: The Pattern That Delivers**（Maciej Mensfeld，[视频](https://www.youtube.com/watch?v=Sr4lZctcVIg)）是第一个生产形态：Karafka 把 CPU 密集的 deserialization 放进由单个协调线程喂数据的常驻 Ractor 池，用户代码不需要写 Ractor-safe。数字：合成数据 5 个 Ractor 约 2 倍（最好 3.5 倍）；真实生产 payload 约 5.7 倍（`16:35`–`18:26`），但 `[18:26]` 另一处也报 8 个 Ractor 约 3.1 倍，字幕存在歧义。限制很实在：JSON/CSV/ERB/YAML 可用，MessagePack 不行，Avro 要约 25 行补丁，JSON Schema / dry-validation 不行；它要求 deserializer 返回冻结数据，以 opt-in 形式发布（`21:21`–`26:52`）。

而 **Million-Agent Ruby: Ractor-Local GC in the Age of AI**（Justin Bowen，2026，[视频](https://www.youtube.com/watch?v=aStK7eUy3sI)）把 Ractor 当成 agent 编排的隔离单元：端口/消息 API 是 Ruby 3→4 的破坏性变化（`9:13`–`9:21`），三种跨 Ractor 数据共享方式（shareable/frozen 引用传递、copy 深拷贝、move 所有权转移）（`11:17`–`12:30`），工具以冻结 proc 共享（`16:49`–`17:11`）；但它也承认 **Ractor-local GC 仍未落地**（`12:08`–`12:19`），demo 中原本要展示的基准在台上崩了（`26:21`），建议不要明天就把 Rails 迁过去，先切出 ractor-safe 的后台任务或子系统（`22:19`–`23:11`）。

另外 **Namespace, What and Why**（Satoshi Tagomori，2024，[视频](https://www.youtube.com/watch?v=M4MDbxuFZyc)）提供了另一种隔离：每次 `require` 选一个命名空间，用 `Module` 子类 + 每命名空间 `rb_classext_t` 副本，把常量表和 monkey patch 限定在空间内（`16:30`–`25:14`）；代价是 C 扩展的 `dlopen` 与符号冲突要单独处理（`18:41`–`20:00`）。

<details markdown="1">
<summary>English · 5. Concurrency: from GVL to parallel Hash and coordinated Ractors</summary>

**GVL and scheduler.** The GVL protects VM state, not application state, and its 100 ms round-robin is unfair: one polling thread hits 17 req/s alone, 2 requests in 1.5 s with a CPU-bound thread added; Ruby 3.2's instrumentation makes the waiting visible in Perfetto. The 2026 scheduler talk compares Ruby's 100 ms round-robin FIFO (I/O-woken threads requeue at the tail) with Go's 10 ms quantum + per-P run-next slot and Python's GIL-drop request 5 ms after I/O return, and proposes M:N user threads plus a three-level MLFQ — pending reproducible benchmarks.

**Parallel Hash.** TruffleRuby, which has no GVL, switches a Hash to a fourth concurrent storage strategy only when it becomes multi-thread reachable while one thread still holds the only reference. The strategy combines lock-free buckets, a lock-free insertion-order doubly linked list and a layout lock with read/write/layout-change modes. At 65k keys, 80% reads / 10% writes / 10% deletes, 44 threads scale ~20–22×, while a mutex is slower than the unsynchronized baseline in every configuration; single-threaded benchmarks show no difference. A 16-thread distinct-key stress test gives 16,000 in CRuby, while JRuby and old TruffleRuby lose writes or raise.

**Ractors.** After M:N scheduling and explicit sync protocols, the ring benchmark is ~100× faster than threads with 1,000–10,000 Ractors; 2024 adds `Ractor#interrupt_exec` for cross-Ractor `require` and reuses the native timer thread for timeouts (1M zero-second timeouts from ~5 min to 3m03s), while creating 50,000 Ractors with GC stays slow due to page ownership. The 2026 production pattern is Karafka's persistent Ractor pool fed by a coordinating thread: ~2× synthetic (best 3.5×), ~5.7× on real payloads, but requiring frozen deserializer output and with limited gem compatibility. The Million-Agent talk confirms Ractor-local GC is still unreleased and recommends carving out ractor-safe background subsystems rather than moving Rails wholesale. Namespace offers another kind of isolation: per-namespace `rb_classext_t` copies and load-time namespace selection, with C-extension loading still the hard part.

</details>

## 六、要做什么

| 场景 | 动作 |
| --- | --- |
| 想知道 MMTk 能不能上生产 | 2026 年仍是实验：默认 GC 在 ActiveRecord 上 148ms vs Ruby-heap MMTK 233ms；关注 Sticky Immix 与免 C 调用分配 |
| 写 C 扩展 | 用 `rb_obj_write`（同时换指针）而不是手写屏障；避免 `RARRAY_PTR`、`RHASH_TABLE`、`Data_Wrap_Struct`，用 `rb_array_entry`/`rb_hash_*` 与现代 TypedData 标志 |
| 排查 GC bug | 试试 `WB check` 式验证：快照 + 屏障记录 + 复查；确保 `gc_mark_children` 与写屏障成对 |
| 想让线程/进程并行 | 先量 GVL 等待：用 GVL instrumentation 或 Vernier；CPU 密集把线程换进程，IO 密集看 fiber scheduler |
| 想在多线程里用 Hash | 记住 CRuby 只有 GVL 下的线程安全、没有并行；TruffleRuby 新版已有并发 Hash，单线程路径无回退 |
| 想试 Ractor | 从 CPU 密集、无 IO 的局部模块开始（如 Karafka deserialization）；对象要冻结/可共享，别指望 Ractor-local GC 已发布 |
| 调度器/延迟问题 | 知道 Ruby 是 100ms 轮转 FIFO；I/O 唤醒线程会排队，不能把 `Thread#priority` 当抢占式调度 |

<details markdown="1">
<summary>English · What to do</summary>

| Case | Action |
| --- | --- |
| Is MMTk production-ready? | Still experimental in 2026: ActiveRecord 148 ms default vs 233 ms Ruby-heap MMTK; watch Sticky Immix and allocation without C calls |
| Writing a C extension | Use `rb_obj_write` (swap + barrier), avoid `RARRAY_PTR`, `RHASH_TABLE` and `Data_Wrap_Struct`; use `rb_array_entry`, `rb_hash_*` and modern TypedData flags |
| Debugging GC bugs | Use a `WB check`-style validator: snapshot + barrier records + re-check; keep `gc_mark_children` and barriers paired |
| Want real parallelism | Measure GVL wait first (GVL instrumentation or Vernier); CPU-bound moves threads to processes, I/O-bound looks at fiber scheduler |
| Multi-threaded Hash | In CRuby the GVL gives thread safety, not parallelism; new TruffleRuby has a concurrent Hash with zero single-thread regression |
| Trying Ractors | Start with CPU-bound, I/O-free subsystems (e.g. Karafka deserialization); objects must be frozen/shareable; do not expect Ractor-local GC yet |
| Scheduler/latency issues | Ruby is a 100 ms round-robin FIFO; I/O-woken threads requeue; `Thread#priority` is not preemption |

</details>

## 参考

- [Plug & Play Garbage Collection with MMTk](https://www.youtube.com/watch?v=chhNDhyPbyc)，RubyKaigi 2023
- [Understanding the Ruby Global VM Lock by observing it](https://www.youtube.com/watch?v=rI4XlFvMNEw)，RubyKaigi 2023
- [Ractor reconsidered](https://www.youtube.com/watch?v=Id706gYi3wk)，RubyKaigi 2023
- [Ractor Enhancements, 2024](https://www.youtube.com/watch?v=hzuNr0VnuKM)，RubyKaigi 2024
- [Namespace, What and Why](https://www.youtube.com/watch?v=M4MDbxuFZyc)，RubyKaigi 2024
- [Modular Garbage Collectors in Ruby](https://www.youtube.com/watch?v=04axm4JcaT4)，RubyKaigi 2025
- [Toward Ractor local GC](https://www.youtube.com/watch?v=3KR1udGT7co)，RubyKaigi 2025
- [SDB: Efficient Ruby Stack Scanning Without the GVL](https://www.youtube.com/watch?v=vJHqrRQoJsU)，RubyKaigi 2025
- [Building the Next-Generation Garbage Collector in Ruby](https://www.youtube.com/watch?v=9nL0BUC9GlU)，RubyKaigi 2026
- [A Write Barrier Validating GC for Ruby](https://www.youtube.com/watch?v=0avLqPbQO1k)，RubyKaigi 2026
- [Million-Agent Ruby: Ractor-Local GC in the Age of AI](https://www.youtube.com/watch?v=aStK7eUy3sI)，RubyKaigi 2026
- [Thread-Coordinated Ractors: The Pattern That Delivers](https://www.youtube.com/watch?v=Sr4lZctcVIg)，RubyKaigi 2026
- [Making Hash Parallel, Thread-Safe and Fast!](https://www.youtube.com/watch?v=wX_FkKkFWmY)，RubyKaigi 2026
- [Ruby's Scheduler: Improving I/O](https://www.youtube.com/watch?v=eyve2hnHaMU)，RubyKaigi 2026
- 字幕归档：`talks/rubykaigi/<year>/<video-id>.md`
