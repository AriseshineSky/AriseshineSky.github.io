---
title: "RubyKaigi 2023–2026：四年 228 场 talk 的技术地图"
date: 2026-12-23 10:00:00 +0800
categories: [rubykaigi, jit-vm]
tags: [rubykaigi, ruby, yjit, zjit, gc, ractor, parser]
description: >-
  RubyKaigi 官方频道 2023–2026 四届共 228 条视频，按技术问题重排：YJIT 的最后一里路到 ZJIT 重写、
  MMTk/模块化 GC 到可验证收集器、Ractor 与并行 Hash、解析器与类型系统、profiler 与 I/O。
  每条结论都带讲者、时长和字幕时间戳。
---

> 本栏目第 1 篇 · 素材：[RubyKaigi 官方频道](https://www.youtube.com/channel/UCBSg5zH-VFJ42BGQFk4VH2A) 2023–2026 四届播放列表（228 条），对应 [rubykaigi.org](https://rubykaigi.org) 的 talk 页面与字幕。
> 专栏导航：[RubyKaigi 精读](/learning/rubykaigi/)。

RubyKaigi 和 Rails World 看的是同一门语言的两端：Rails World 讨论应用怎么搭，RubyKaigi 讨论语言和运行时**正在变成什么**。把 2023–2026 四届 talk 按播放列表顺序看完会非常累——228 场里有 30 多场讲某个实验项目的趣味实现，也有真正改变 CRuby 默认值、内存布局和 JIT 架构的场次。本文按技术问题把这四年归成七条线，每条线给出可执行结论、硬数字和能回看的时间戳；完整 228 条的登记表在专栏首页。

## TL;DR

- **JIT 换了路线**：YJIT 2024 靠消灭 side exit 把指令覆盖率从约 90% 拉到 99%，Rails 快 1.7–1.8 倍；2026 年的 Talk 明确 YJIT 开发停在 Ruby 3.4，Ruby 4.x 起只做 ZJIT——一个从零写的 SSA 方法级 JIT。2026 年 ZJIT 用 lite frames 把方法调用约 40 次帧字段写压到 3 次。
- **GC 从插件变成接口**：2023 年 MMTk 还只是能启动 Rails、比默认 GC 慢的实验；2025 年模块化 GC 把默认收集器挪进 `default.c`；2026 年 MMTK 在 16 worker 下把 38.5 ms 的 GC 周期压到 11.9 ms，但仍差一代 Sticky Immix 分代回收。写屏障校验 GC（WB check）一次找出 30 个真实 bug。
- **并发在局部取得成功**：Hash 只有在多线程可达时才切换到并发存储策略，单线程零回退；Karafka 用线程协调的常驻 Ractor 池，在用户代码不改的前提下把 CPU 密集反序列化拉到约 2–5.7 倍。但 Ractor-local GC 仍未发布。
- **解析器的兼容性问题可以自动证明**：用主动自动机学习（VPA）对 `parse.y` 与 Prism 取语言对称差，任何差异都自带反例字符串；2025 年就找到了 `(a:` 这个 bug。
- **工具链的共识是"先修测量"**：Vernier、pf2、SDB 和 `debug.h` 的组合都在解决同一件事——Ruby 默认采样只看持 GVL 线程，IO 线程和 C 方法热点会从火焰图里消失。

<details markdown="1">
<summary>English · TL;DR</summary>

- **The JIT changed route.** In 2024 YJIT reached the headline Rails speedup by eliminating side exits, lifting instruction coverage from ~90% to 99% (1.7–1.8× on Rails). A 2025 talk states YJIT development stopped at Ruby 3.4; from Ruby 4.x the team develops only ZJIT, a from-scratch SSA method-based JIT. In 2026 ZJIT's lite frames cut a method call from ~40 frame-field writes to 3.
- **GC became an interface.** MMTk in 2023 could boot Rails but was slower than the default GC; modular GC in 2025 moved the default collector into `default.c`; in 2026 MMTK cut a 38.5 ms GC cycle to 11.9 ms with 16 workers but still lacks generational Sticky Immix. The write-barrier-validating GC found 30 real bugs.
- **Concurrency succeeded in pockets.** Hash switches to a concurrent storage strategy only once it becomes multi-thread reachable, so single-threaded code pays nothing; Karafka's thread-coordinated persistent Ractor pool gives ~2–5.7× on CPU-bound deserialization without changing user code. Ractor-local GC is still unreleased.
- **Parser compatibility can be proved automatically.** Active automata learning (VPA) over `parse.y` and Prism yields the symmetric difference as witness strings; in 2025 it found the `(a:` bug.
- **Tooling agrees on fixing measurement first.** Vernier, pf2, SDB and the `debug.h` APIs all address the same bias: Ruby's default sampling only sees the GVL-holding thread, so I/O threads and C-method hotspots disappear from flame graphs.

</details>

## 一、JIT：YJIT 的最后一里路，与 ZJIT 的重新开始

这四年 JIT 线最完整，也最能说明"性能工程"和"编译器研究"是两回事。

- **Optimizing YJIT's Performance, from Inception to Production**（Keynote，Maxime Chevalier-Boisvert，49:24，[2023](https://www.youtube.com/watch?v=X0JRhh8w_4I)）——YJIT 投产靠的不是某个新算法，而是三件工程决定：一套不是团队自己写的基准（yjit-bench 的 headline 档用外部 gem）、用 `ratio_in_yjit` 这类代理指标代替噪声很大的墙钟时间、以及 `mmap` + `PROT_NONE` + 按需 `mprotect` 加 code GC 的内存治理（`41:04`–`46:41`）。Shopify Storefront 的端到端加速从 2023-01 的 6% 走到 18%（`32:44`–`36:06`，75M req/min、1.27M req/s）。
- **Fitting Rust YJIT into CRuby**（Alan Wu，[2023](https://www.youtube.com/watch?v=GI7vvAgP_Qs)）——把 YJIT 从 C 改写为 Rust 的难点不在性能，而在"融入"：Rust 的 `usize` 索引与 C 的有符号 `argc`（`-1` 表示可变参数）语义不同，借用检查也表达不了 JIT 保留的图；结论是局部用 `unsafe` 换回来（`15:11`–`26:26`）。
- **Ruby JIT Hacking Guide**（Takashi Kokubun，[2023](https://www.youtube.com/watch?v=mlcQ8DErvVs)）——RJIT 用纯 Ruby 写了一个可替换的 JIT，配 `--rjit-pause` 与 `RubyVM::RJIT.resume` 开放给第三方（`15:38`–`16:53`）。真正的难点被拆得很清楚：side exit 要和热代码分页、方法/常量失效、以及 Ruby 3.3 开始把栈操作数放进寄存器、局部变量仍留内存（因为 `binding` 和 `debug_inspector` 会读）。
- **YJIT Makes Rails 1.7x Faster**（Takashi Kokubun，[2024](https://www.youtube.com/watch?v=osK8F__0FVI)）——为什么 3.3 能让 Rails 快 1.8 倍？不是新算法，而是消灭 side exit：遇到不支持的指令时以前会截断整个已编译区域，3.3 改成调用解释器自己的 `vm_sendish`、能编译跳过 megamorphic inline cache、能编译异常处理器，覆盖率从约 90% 走到 99%（`11:44`–`19:38`），再加栈操作数寄存器分配（`20:09`–`21:49`）。
- **Deoptimization: How YJIT Speeds Up Ruby by Slowing Down**（Takashi Kokubun，[2025](https://www.youtube.com/watch?v=bvK86pmU-Oc)）——JIT 之所以敢投机，是因为每处假设都留了可撤销的补丁点：常量被内联成机器码后重定义会改写成 `jmp` 跳板（`7:23`–`9:15`）；line TracePoint 会强制大量 side exit（`10:00`–`11:10`）；Ruby 3.4 为了支持 `binding` 把局部变量放寄存器并在物化时丢弃代码，还把 String/Array/Hash 的单例类创建纳入失效追踪（`11:30`–`16:21`）。
- **ZJIT: Building a Next Generation Ruby JIT**（Maxime Chevalier-Boisvert，[2025](https://www.youtube.com/watch?v=1CCDuRW0OLk)）——ZJIT 放弃 YJIT 的 lazy basic block versioning，回到教科书式的 SSA IR + 标准 pass，理由是风险低、可维护、社区能参与（`16:08`–`18:35`）。两个差异化目标：JIT-to-JIT 调用直接走 CPU `call`/`ret` 和 C 栈（递归 fib 比 YJIT 再快约 60%，`19:51`–`22:13`），以及可序列化机器码，让整套机群在部署后免 warmup（`22:53`–`25:11`）。
- **The design and implementation of ZJIT & the next five years**（Max Bernstein，[2026](https://www.youtube.com/watch?v=ypRKTCHnrtc)）——ZJIT 的现状是"中等有效"：常量折叠、shape 特化 ivar、store-to-load forwarding 已能工作（`16:40`–`17:11`），但 `[1, 2].min`、`Array#include?` 仍然是 C 调用与分配，`Struct.new` 也还不能标量替换（`12:41`–`19:12`）。路线来自 40 年动态语言编译器研究，下一步要的是无 C 调用的分配、后台线程编译与更丰富的类型事实。
- **Lightning-Fast Method Calls with Ruby 4.1 ZJIT**（Takashi Kokubun，[2026](https://www.youtube.com/watch?v=diUK3OmCTF0)）——一次解释器方法调用大约有 40 次内存写（env、control frame 的 PC/SP/iseq/self/EP/block code/jit_return，加线程的 CFP 指针，`8:57`–`9:07`）；YJIT 用寄存器分配降到 12 次写 + 2 次寄存器写，ZJIT 的 lite frames 复用未使用的 `jit_return` 字段存 `zjit_frame`，把总数压到 3 次（`21:04`–`22:46`），早期收益少 side-exit 基准约 2%、方法调用微基准约 5%。另外 2026 这场明确说了：**YJIT 开发停在 Ruby 3.4，Ruby 4.0 起只开发 ZJIT，两者都保持可选开关**（`2:51`–`3:03`）。

<details markdown="1">
<summary>English · 1. JIT: YJIT's last mile and ZJIT's restart</summary>

- **YJIT production keynote (2023)** — production readiness came from reproducible external benchmarks, `ratio_in_yjit` over noisy wall-clock time, and memory hygiene (`mmap` + `PROT_NONE` + on-demand `mprotect` + code GC). Shopify Storefront went from 6% (Jan 2023) to 18% end-to-end at 75M req/min.
- **Fitting Rust YJIT into CRuby (2023)** — the hard part was fitting into C: signed `argc` (`-1` for varargs), `usize` indexing, and borrow checking that cannot express graphs a JIT retains; the answer is localized `unsafe`.
- **Ruby JIT Hacking Guide (2023)** — RJIT is a Ruby-written JIT exposed via `--rjit-pause` / `RubyVM::RJIT.resume`; the real difficulties are side-exit layout, invalidation, and register allocation.
- **YJIT Makes Rails 1.7x Faster (2024)** — Ruby 3.3 lifted instruction coverage from ~90% to 99% by calling the interpreter's own `vm_sendish`, compiling past megamorphic caches and exception handlers; stack-operand register allocation removed per-instruction memory traffic.
- **Deoptimization (2025)** — speculation is safe because every assumption has a patch point: redefining an inlined constant rewrites the machine code to a trampoline, line TracePoints force side exits, and Ruby 3.4 discards code when a binding materializes.
- **ZJIT (2025)** — a textbook SSA method-based JIT replacing lazy basic block versioning for lower risk and maintainability; JIT-to-JIT calls use CPU `call`/`ret`, recursive fib is ~60% faster than YJIT, and serializable machine code would remove warmup after redeploys.
- **ZJIT design and next five years (2026)** — ZJIT is "medium effective": constant folding and shape-specialized ivars work, but C built-ins and allocation remain blockers.
- **Lightning-fast method calls with Ruby 4.1 ZJIT (2026)** — an interpreter call does ~40 memory writes; YJIT cuts it to 12 writes + 2 registers, ZJIT lite frames reuse `jit_return` to reach 3 writes. Explicitly: YJIT development stopped at Ruby 3.4; from Ruby 4.0 only ZJIT is developed, both optional.

</details>

## 二、GC 与内存：从 MMTk 插件到可验证、可并行的收集器

GC 这条线在四年里换了一个问题：从"能不能换掉 CRuby 的 GC"，变成"换掉之后怎么证明它正确"。

- **Plug & Play Garbage Collection with MMTk**（Matt Valentine-House，[2023](https://www.youtube.com/watch?v=chhNDhyPbyc)）——Ruby 的 GC 从 0.95 的 562 行长到 14,000 行，累积了"对象不移动、无读屏障"等大量假设（`1:00`–`2:47`）；MMTk 用 Rust + C 两层绑定把 Immix / LXR 插进来，但当时 Rails 能跑 MarkSweep、Immix 崩溃，整体比内置 GC 慢（`22:02`–`23:25`）。
- **Modular Garbage Collectors in Ruby**（Peter Zhu，[2025](https://www.youtube.com/watch?v=04axm4JcaT4)）——模块化 GC 落地：`gc.c` 拆成 VM↔GC 接口层与默认收集器 `default.c`，替代收集器可作为共享库加载。
- **Building the Next-Generation Garbage Collector in Ruby**（Peter Zhu，[2026](https://www.youtube.com/watch?v=9nL0BUC9GlU)）——MMTK 从"慢一倍"追到接近默认 GC：一个 38.5 ms 的 GC 周期在 16 个 MMTK worker 下变成 11.9 ms（`9:45`–`10:53`）；bump-pointer 分配快路径让字符串基准快约 4%（`17:49`–`18:49`）；新的 Ruby heap 把 65% 空页作为释放线（`20:31`–`21:40`）。但 ActiveRecord 基准里默认 GC 148 ms、Ruby heap MMTK 233 ms、MemBalancer 845 ms，内存 68/86/77 MB（`22:04`–`22:45`）——还差 Sticky Immix 分代回收（`23:24`）。
- **A Write Barrier Validating GC for Ruby**（John Hawthorn，[2026](https://www.youtube.com/watch?v=0avLqPbQO1k)）——漏写屏障是 Ruby GC 的经典 bug：非确定、常是 use-after-free、且多半在 C 代码。`WB check` 作为一个"只验证不优化"的 modular GC，先快照对象引用，再记录随后触发的每次写屏障，最后复查所有新引用是否被快照或屏障覆盖（`15:42`–`16:08`）；它一次找出 **30 个**真实 bug，约一半是 Ruby 4 新引入的（`24:03`–`24:15`），整套 `make test-all` 约一分半。
- **Reducing Implicit Allocations During Method Calling**（Jeremy Evans，[2024](https://www.youtube.com/watch?v=K7WK9NvNRzg)）——`m(*[], **{})` 在 3.2 要分配 4 个数组 + 1 个哈希，3.3 变成零（`1:34`–`2:30`）；3.4 加 `splatkw`、原地 concat、`pushtoarray` 等指令，把 splat 调用压到"最多一个数组、一个哈希"，匿名 `*`/`**` 转发可零分配（`17:34`–`28:39`）。
- **Speeding up Instance Variables with Red-Black Trees**（Aaron Patterson，[2024](https://www.youtube.com/watch?v=dDvyYVjS5b0)）——对象形状的父级查找原本是 O(n) 链；3.3 换成持久化 Okasaki 红黑树，未命中从线性降到 O(log n)（`25:15`–`29:48`）。
- **From Ruby 2 to 4: Updating a C extension for a Modern VM**（Ivo Anjo，[2026](https://www.youtube.com/watch?v=fHUbXcKBE1U)）——老 C 扩展即使还能编译，也会用 `RARRAY_PTR`、`RHASH_TABLE`、`Data_Wrap_Struct` 这些遗留 API 拖慢整个应用的 GC、内存与 Ractor 支持；Ruby 4 要的是 size pool、write barrier、`dcompact`、`RUBY_TYPED_FREE_IMMEDIATELY` 与 `RUBY_TYPED_EMBEDDABLE`。
- **Strings! Interpolation, Optimisation & Bugs**（Matt Valentine-House，[2024](https://www.youtube.com/watch?v=CLIqUDqVTC8)）——3.3 插值回归的根因是 2017 年的 `MIN_PRE_ALLOC_SIZE = 48` 分支把第一个插值字符串当缓冲复用；删掉它并改用内部 `rb_str_enc_copy_direct` 后，同桶插值快了近 2 倍（`9:50`–`22:30`）。

<details markdown="1">
<summary>English · 2. GC and memory: from MMTk plugin to verifiable, parallel collectors</summary>

- **MMTk (2023)** — Ruby's GC accumulated 29 years of assumptions; MMTk plugged Immix/LXR into CRuby, and at that point Rails booted under MarkSweep, Immix crashed, and MMTk was slower than the built-in GC.
- **Modular GC (2025)** — `gc.c` was split into the VM↔GC layer and `default.c`; alternative collectors load as shared libraries.
- **Next-generation GC (2026)** — MMTK went from ~2× slower to near default: a 38.5 ms GC cycle drops to 11.9 ms with 16 workers, bump-pointer allocation is ~4% faster on strings, a new Ruby heap releases below 20% empty; ActiveRecord still shows 148 ms default vs 233 ms Ruby-heap MMTK, and generational Sticky Immix is missing.
- **Write-barrier-validating GC (2026)** — `WB check` snapshots references, records every barrier, then re-checks that every new reference is covered; it found 30 real bugs (about half new in Ruby 4) and `make test-all` runs in ~90 s.
- **Implicit allocations (2024)** — `m(*[], **{})` went from 4 arrays + 1 hash (3.2) to zero (3.3); 3.4's `splatkw`, in-place concat and `pushtoarray` cap implicit allocations at one array and one hash, with anonymous `*`/`**` forwarding allocation-free.
- **Instance variables with red-black trees (2024)** — object-shape parent lookup changed from an O(n) chain to a persistent Okasaki red-black tree; misses become O(log n).
- **C extensions from Ruby 2 to 4 (2026)** — legacy APIs (`RARRAY_PTR`, `RHASH_TABLE`, `Data_Wrap_Struct`) still build but slow GC, memory and Ractors; use size pools, write barriers, `dcompact`, `RUBY_TYPED_FREE_IMMEDIATELY` and `RUBY_TYPED_EMBEDDABLE`.
- **Strings interpolation (2024)** — the 3.3 regression traced to a 2017 `MIN_PRE_ALLOC_SIZE = 48` branch; removing it and using internal `rb_str_enc_copy_direct` roughly doubled same-bucket interpolation speed.

</details>

## 三、并发与隔离：GVL、Ractor、Namespace 与并行 Hash

- **Understanding the Ruby Global VM Lock by observing it**（Ivo Anjo，[2023](https://www.youtube.com/watch?v=rI4XlFvMNEw)）——GVL 保护的是 VM 自身状态，不是你的业务代码；线程按 100 ms 时间片轮转，一个轮询 `google.com` 的线程单独跑能到 17 req/s，加一个 CPU 忙线程后 1.5 秒只完成 2 次请求（`19:57`–`21:09`）。Ruby 3.2 的 C 层 GVL instrumentation + `gvl-tracing` / Perfetto 让等待时间第一次可见（`11:20`–`12:40`）。
- **Ractor reconsidered**（Koichi Sasada，[2023](https://www.youtube.com/watch?v=Id706gYi3wk)）——Ractor 卡在"实现慢→没人试→没生态"的循环里。修完同步协议与 `Ractor::Selector`、加上 M:N 调度后，环形消息基准在 1,000/10,000 个 Ractor 下比线程快约 100 倍（`23:27`–`25:56`）；但共享堆导致 GC 停顿所有 Ractor，是最大障碍。
- **Ractor Enhancements, 2024**（Koichi Sasada，[2024](https://www.youtube.com/watch?v=hzuNr0VnuKM)）——提出 `Ractor#interrupt_exec` 做跨 Ractor 的 `require`、复用原生定时线程做 `Timeout`（1,000,000 次零秒超时从约 5 分钟降到 3 分 3 秒，`22:45`–`24:03`）；同时证实 50,000 个 Ractor 创建在开 GC 时显著更慢，根因是页归属竞争（`25:11`–`29:34`）。
- **Namespace, What and Why**（Satoshi Tagomori，[2024](https://www.youtube.com/watch?v=M4MDbxuFZyc)）——"Namespace on read" 在 `require` 时指定隔离空间，用 `Module` 子类 + 每命名空间的 `rb_classext_t` 副本，让同一进程里 oj 3.15/3.16、ActiveSupport 6.0/7.x 与各自的 `String#blank?` 并存（`7:43`–`9:27`）；C 扩展加载是主要难点。
- **Making Hash Parallel, Thread-Safe and Fast!**（Benoit Daloze，[2026](https://www.youtube.com/watch?v=wX_FkKkFWmY)）——TruffleRuby 没有 GVL，Hash 必须真正并发。做法是只在 hash 变为多线程可达的那一刻切到第四种存储策略（lock-free buckets + lock-free 插入顺序链表 + layout lock），之后单线程路径完全不变（`14:47`–`15:48`）；65,000 键、80% 读 / 10% 写 / 10% 删、44 线程下扩展约 20–22 倍，而互斥锁在每种配置下都比无同步基线慢（`19:59`–`21:22`）。
- **Thread-Coordinated Ractors: The Pattern That Delivers**（Maciej Mensfeld，[2026](https://www.youtube.com/watch?v=Sr4lZctcVIg)）——Karafka 的瓶颈是 CPU 密集反序列化，把这一步放进常驻 Ractor 池、由单个协调线程通过非阻塞队列喂数据；合成负载约 2 倍（最好 3.5 倍），真实生产 payload 约 5.7 倍（`16:35`–`18:26`），但要求 deserializer 返回冻结数据，且 MessagePack、dry-validation 等还不兼容（`21:21`–`22:16`）。
- **Ruby's Scheduler: Improving I/O**（Luke Gruber，[2026](https://www.youtube.com/watch?v=eyve2hnHaMU)）——Ruby 主 reactor 是 100 ms 量子的轮转队列，I/O 返回的线程会排到队尾；Go 用 10 ms 量子 + per-P run-next 槽，Python 在 I/O 返回 5 ms 后发 GIL-drop 请求（`9:58`–`13:32`）。提案是 M:N 用户态线程 + 三级 MLFQ，前提是先有可复现的调度基准。

<details markdown="1">
<summary>English · 3. Concurrency and isolation: GVL, Ractor, Namespace and parallel Hash</summary>

- **Observing the GVL (2023)** — the GVL protects the VM, not your application; 100 ms round-robin is unfair (one polling thread hits 17 req/s alone, 2 requests in 1.5 s with a CPU-bound thread added). Ruby 3.2's C-level GVL instrumentation makes the waiting visible in Perfetto.
- **Ractor reconsidered (2023)** — Ractors were stuck in a slow-implementation/no-adoption loop; after explicit sync protocols, `Ractor::Selector` and M:N scheduling, the ring benchmark is ~100× faster than threads at 1,000–10,000 Ractors, but stop-the-world shared-heap GC remains the blocker.
- **Ractor enhancements (2024)** — `Ractor#interrupt_exec` enables cross-Ractor `require`, a shared native timer thread cuts 1M zero-second timeouts from ~5 min to 3m03s, and creating 50,000 Ractors gets much slower with GC due to page ownership contention.
- **Namespace (2024)** — "Namespace on read" chooses an isolated space at `require` time; a `Module` subclass plus per-namespace `rb_classext_t` lets two gem versions and their monkey patches coexist in one process; C extensions are the hard part.
- **Parallel Hash (2026)** — TruffleRuby swaps a hash to a fourth concurrent storage strategy (lock-free buckets, lock-free insertion-order list, layout lock) only when it becomes multi-thread reachable, so single-threaded paths are untouched; 44 threads scale ~20–22×, while a mutex is slower than the unsynchronized baseline in every configuration.
- **Thread-coordinated Ractors (2026)** — Karafka moves CPU-bound deserialization into a persistent Ractor pool fed by a coordinating thread: ~2× synthetic (best 3.5×), ~5.7× on real payloads, at the cost of requiring frozen deserializer output and limited gem compatibility.
- **Ruby's scheduler (2026)** — Ruby is a 100 ms round-robin FIFO with requeue at the tail; Go uses a 10 ms quantum and a per-P run-next slot, Python requests a GIL drop 5 ms after I/O return. The proposal is M:N threads + a three-level MLFQ, pending benchmarks.

</details>

## 四、解析器与类型：两条路线，和一个自动判官

- **The future vision of Ruby Parser**（Yuichiro Kaneko，[2023](https://www.youtube.com/watch?v=IhfDsLx784g)）——LSP 错误恢复用"插入/删除最少 token"的自动机恢复（`6:48`–`9:31`）；`parse.y` 里约 13 个 lexer state 只为解决冲突，可以用非终结符属性（如 `do_allowed`）加优先级取代（`12:18`–`20:03`）；通用解析器需要把 209 个外部函数裁到最薄（`21:11`–`24:06`）。
- **Yet Another Ruby Parser**（Kevin Newton，[2023](https://www.youtube.com/watch?v=3vzpv9GZdLo)）——YARP（后来的 Prism）是手写递归下降、零 CRuby 头文件/`VALUE`/`ID`/`st_table` 依赖的解析器；缺 token 会插入并记录为 error，永不崩溃，永远返回带文件偏移的 AST（`5:24`–`9:48`），还自己写了正则 parser 处理 named capture（`21:06`–`21:57`）。Shopify/GitHub 全量代码与 top 100 gem 100% 可解析。
- **The grand strategy of Ruby Parser**（Yuichiro Kaneko，[2024](https://www.youtube.com/watch?v=CjYLcnlXO2Y)）——三个长期目标（工具基础、通用解析器、可维护文法）都要靠 LR 与解析器生成器；`parse.y` 的困难是"五难"里 LR 理论只覆盖一个，`lex_state` 有约 13 位状态，PSLR（scannerless parsing）的前提是 IELR（`14:36`–`19:33`）。
- **From LALR to IELR: A Lrama's Next Step**（Junichi Kobayashi，[2024](https://www.youtube.com/watch?v=8c7w7ecwGDc)）——Lrama 先算 LALR 表，再按 Canonical LR 重算 lookahead，只拆会冲突的状态；实现约 286 行（`19:37`–`21:16`），先落 IELR，再冲 PSLR。
- **Make Parsers Compatible Using Automata Learning**（Hiroya Fujinami，[2025](https://www.youtube.com/watch?v=GnQ03guf0fo)）——把每个 parser 当作它接受的语言，用 Angluin L* 学 VPA，两个自动机的对称差就是兼容性 bug 集合，每个差异自带一个反例字符串（`11:52`–`13:46`）；在受限字母表下找到了 Prism 把 `(a:` 解析成 symbol 的 bug（`26:05`–`26:29`）。局限是 L* 复杂度约 `alphabet × states²`，且只能判断接受/拒绝，不能保证 AST 相同。
- **Gradual typing for Ruby: comparing RBS and RBI/Sorbet**（Alexandre Terrasa，[2023](https://www.youtube.com/watch?v=GOC4BRJ-OPY)）——RBS 是外部 DSL、RBI 是 Ruby 内部 DSL，真正检查的是 Steep 与 Sorbet。Shopify 在 monolith 上选 Sorbet，是因为 Steep 在超大代码库上慢约 180 倍且规则不够严；Tapioca 反过来做"RBS 进、RBI 出"的桥。

<details markdown="1">
<summary>English · 4. Parsers and types: two routes and an automatic referee</summary>

- **Future vision of Ruby Parser (2023)** — LSP recovery by minimum token insert/delete; declarative non-terminal attributes plus precedence replace ~13 lexer states; the universal parser needs the 209 passed-in functions trimmed to a thin interface.
- **YARP (2023)** — a handwritten recursive-descent parser with no CRuby headers/VALUE/ID/st_table; missing tokens are inserted and recorded as errors, it never crashes and always returns an AST with file offsets; it even ships its own regexp parser for named captures and parses 100% of Shopify/GitHub/top-100-gems code.
- **Grand strategy (2024)** — LR plus parser generators underpin tooling, a universal parser and maintainability; the difficulty is that LR theory covers one of the "five calamities", and PSLR needs IELR.
- **Lrama IELR (2024)** — compute the LALR table, recompute lookaheads canonically and split only conflicting states (~286 lines); IELR first, PSLR next.
- **Automata learning (2025)** — learn a VPA for each parser with Angluin L*; the symmetric difference yields compatibility bugs with a witness string (`(a:` parsed as a symbol in Prism). Limits: ~alphabet × states² and accept/reject says nothing about AST equality.
- **Gradual typing RBS vs Sorbet (2023)** — RBS is an external DSL, RBI a Ruby DSL; Steep takes RBS, Sorbet takes RBI. Shopify chose Sorbet because Steep was ~180× slower on its monolith, and Tapioca bridges RBS in / RBI out.

</details>

## 五、Profiler、调试与可观测性：先修测量，再谈优化

- **Hacking and profiling Ruby for performance**（Daisuke Aritomo，[2023](https://www.youtube.com/watch?v=WPgor5jmcuE)）——`rb_profile_frames` 只返回持有 GVL 的线程栈，IO 线程会从火焰图里消失；受控实验里 5 秒 IO 完全不可见（`15:29`–`18:47`）。修复方向是 `rb_thread_profile_frames(thread)`，再用 GVL 等待时间决定进程/线程配比。
- **Vernier: A next generation profiler for CRuby**（John Hawthorn，[2024](https://www.youtube.com/watch?v=QSjN-H4hGsM)）——用独立 C 线程给 Ruby 线程发信号、结合 Ruby 3.2 GVL instrumentation 的状态（running/stalled/suspended），在 1 ms 间隔下不丢采样、不偏向 Ruby 代码；发现的 Bundler `String#split` 热点把 `bundle update` 从约 6 秒降到 5 秒，且收益是在关掉 profiler 后量的（`5:08`–`5:52`）。`profile.rb` TracePoint 在 fib 上慢 **500 倍**（`10:13`–`10:38`）。
- **The depths of profiling Ruby**（Daisuke Aritomo，[2024](https://www.youtube.com/watch?v=NkNlg8YdZHU)）——pf2 用 Linux `timer_create`/`SIGPROF` 做每内核线程 19 ms 采样，信号处理器只写预分配环形缓冲，退出后再拼 C/Ruby 栈；把 GVL 等待、GC 与 `rb_hash_aref` 这类 C 层方法都归因出来（`11:59`–`23:24`）。
- **Performance Bugs and Low-level Ruby Observability APIs**（Keynote，Ivo Anjo，[2025](https://www.youtube.com/watch?v=nSdkM-PEL6c)）——`debug.h` 与 `thread.h` 的底层 API 组合：`newobj` 事件只在分配后、`initialize` 前触发，回调里不能调 Ruby（`9:38`–`13:22`）；postponed job 从 C 回调回到安全点，上限 32 个且 GC 占一个（`21:09`–`27:30`）；GVL instrumentation 只允许 `resumed` 事件持锁执行（`37:15`–`43:44`）；最后用 107 行 APM 写出 release-GVL profiler，一次目录遍历恰好释放 GVL 180 次、对应 180 个文件（`44:04`–`50:41`）。
- **SDB: Efficient Ruby Stack Scanning Without the GVL**（Mike Yang，[2025](https://www.youtube.com/watch?v=vJHqrRQoJsU)）——1 ms 采样、<3% CPU、不拿 GVL：只读取 `iseq` 这一个硬件原子读的字段、只扫存活线程、避开可移动对象，所以 `GC.compact` 安全；代价是承认它与 VM 更新栈之间不是严格线程安全（`11:30`–`17:25`）。在 `homeland` 上 1 ms 采样只增 0.5% 延迟，而 Vernier 1.0 约 10%（`18:31`–`22:18`）。
- **Build a mini Ruby debugger in under 300 lines**（Stan Lo，[2023](https://www.youtube.com/watch?v=7uLFVL2KNXo)）与 **Code indexing: How language servers understand our code**（Vinicius Stock，[2023](https://www.youtube.com/watch?v=ks3tQojSJLU)）——调试器是 Binding + TracePoint + Reline；LSP 的 go-to-definition 是 AST 最具体覆盖节点 + 启动时建好、随编辑增量同步的全局常量索引。

<details markdown="1">
<summary>English · 5. Profilers, debugging and observability: fix measurement first</summary>

- **Hacking and profiling Ruby (2023)** — `rb_profile_frames` only returns the GVL-holding thread's stack, so a 5-second I/O call vanished from the flame graph; the fix is `rb_thread_profile_frames(thread)` plus using GVL wait time to size processes vs threads.
- **Vernier (2024)** — a native C thread signals Ruby threads and uses Ruby 3.2's GVL states (running/stalled/suspended) to sample every 1 ms without dropped samples or Ruby-code bias; finding the Bundler `String#split` hotspot cut `bundle update` from ~6 s to 5 s, measured with profiling off. `profile.rb` TracePoint is 500× slower on fib.
- **The depths of profiling Ruby (2024)** — pf2 samples every 19 ms via Linux `timer_create`/`SIGPROF`, writes to a preallocated ring buffer in the handler, then stitches C and Ruby stacks offline; GVL waits, GC and C-level methods like `rb_hash_aref` become attributable.
- **Observability APIs keynote (2025)** — combinations of `debug.h`/`thread.h` APIs: `newobj` fires after allocation but before `initialize` and must not call Ruby; postponed jobs return to a safe point (32 slots, GC occupies one); GVL instrumentation runs only `resumed` with the lock; a 107-line release-GVL profiler counted exactly 180 GVL releases for a 180-file directory listing.
- **SDB (2025)** — 1 ms sampling, <3% CPU, no GVL: reads only the hardware-atomic `iseq` word, scans live threads and avoids movable objects, so `GC.compact` is safe; it admits it is not strictly thread-safe against VM stack updates. On `homeland`, 1 ms sampling adds 0.5% latency vs ~10% for Vernier 1.0.
- **Mini debugger / code indexing (2023)** — Binding + TracePoint + Reline make a usable debugger in ~300 lines; LSP go-to-definition needs the most specific AST node plus a global, incrementally updated constant index.

</details>

## 六、Web 服务器、网络与 I/O

- **Unleashing the Power of Asynchronous HTTP with Ruby**（Samuel Williams，[2023](https://www.youtube.com/watch?v=SKNhyqHmqUo)）——HTTP 33 年演进的主线是并发：HTTP/1 串行、HTTP/2 在一条 TCP 上多路复用、HTTP/3 用 QUIC 去掉 TCP 队头阻塞；`async-http` 把 HTTP/1/HTTP/2 与双向流（含 WebSocket）压进十行调用，Falcon 就是建立在其上的 Rack server（`20:41`–`25:07`）。
- **Leveraging Falcon and Rails for Real-Time Interactivity**（Keynote，Samuel Williams，[2024](https://www.youtube.com/watch?v=YacN_phi_ME)）——Rack 继承 CGI 的严格请求/响应模型，服务器推送在结构上不可能（`10:26`–`10:55`）；`async` + `io-event` + fiber scheduler 让 timeout、IO、DNS、Mutex、Queue 内部都变成非阻塞（`17:19`–`18:52`）。Rails 7.1 加 Rack 3 streaming 与 per-fiber 请求、7.2 起 100% 兼容 Falcon（Action Cable 的 HTTP/1 内部服务器留到 Rails 8，`48:05`–`48:43`）。
- **Surviving Black Friday: 329 billion requests with Falcon!**（Samuel Williams 等，[2026](https://www.youtube.com/watch?v=NMruXY3TrpI)）——Shopify Storefront Renderer 从 Unicorn 迁 Falcon 的生产复盘，细节见[单篇精读](/posts/ruby-fiber-ecosystem-rails-falcon/)；关键经验是先以 "Unicorn mode"（每 worker 一个请求）安全上线，再按需对 IO-bound Long Task 放开并发。
- **An adventure of Happy Eyeballs**（Misaki Shioi，[2024](https://www.youtube.com/watch?v=HU-kfUxM2lc)）——`Socket.tcp` 的双栈连接改成 RFC 8305 状态机 + `IO.select`/`IO.pipe`，但代码从 43 行涨到 528 行、耗时翻倍，所以 `fast_fallback:` 默认开启但可关（`22:52`–`24:26`）；C 层 `TCPSocket.new` 在 2025 年补上（[Making TCPSocket.new "Happy"!](https://www.youtube.com/watch?v=b0BXNOLJ124)）。
- **Bringing Linux pidfd to Ruby**（Maciej Mensfeld，[2025](https://www.youtube.com/watch?v=c0IOtaaMzow)）——用 `pidfd` 替代信号与 wait 处理子进程退出，避免 PID 复用竞态；**The Less-Told Story of Socket Timeouts**（Misaki Shioi，[2026](https://www.youtube.com/watch?v=wXL_nLnc1TE)）与 **Rapid Start**（Kazuho Oku，[2026](https://www.youtube.com/watch?v=l7Tq2R-v7JI)）继续拆 socket 超时与连接启动延迟。

<details markdown="1">
<summary>English · 6. Web servers, networking and I/O</summary>

- **Async HTTP (2023)** — HTTP's 33-year history is a concurrency story: HTTP/1 serializes, HTTP/2 multiplexes over one TCP connection, HTTP/3 removes TCP head-of-line blocking with QUIC; `async-http` hides HTTP/1, HTTP/2 and bidirectional streams in a few lines, and Falcon is the Rack server on top.
- **Falcon keynote (2024)** — Rack inherits CGI's request/response model, so server push is structurally impossible; `async` + `io-event` + fiber scheduler make timeout, IO, DNS, mutex and queue non-blocking internally. Rails 7.1 adds Rack 3 streaming and per-fiber requests; 7.2 is 100% compatible with Falcon (Action Cable's HTTP/1 internal server moves in Rails 8).
- **Shopify BFCM with Falcon (2026)** — production migration from Unicorn: start in Unicorn mode (one request per worker), then open concurrency for IO-bound Long Tasks; details in the standalone deep dive.
- **Happy Eyeballs (2024)** — `Socket.tcp` becomes an RFC 8305 state machine over `IO.select`/`IO.pipe`; 43 → 528 lines and >2× runtime, so `fast_fallback:` is opt-out. C-level `TCPSocket.new` follows in 2025.
- **pidfd (2025)** — replace signal/wait child reaping with Linux `pidfd` to avoid PID-reuse races; socket timeout and Rapid Start talks continue in 2026.

</details>

## 七、工具链、gem 与嵌入式 Ruby

- **The Evolution of the CRuby Build System**（Yuta Saito，[2025](https://www.youtube.com/watch?v=SeaGU6OXnIw)）——`configure.ac` 近 6,000 行、要兼容 GNU make 4.4 / macOS 3.81 / BSD make / nmake、三套 include 模式、构建时间从不到 10 秒涨到 5 分钟以上（`8:26`–`15:34`）；提案是用 Ruby 描述构建图再生成传统 configure 脚本，让特性检测并行且可校验。
- **Speeding up Class#new**（Aaron Patterson，[2025](https://www.youtube.com/watch?v=vu89GT2q6ZI)）——把 `Class#new` 从 C 搬到 Ruby 并在调用点内联，用编译器原语绕过 `initialize` 私有/`allocate` 可 monkey-patch 的限制；3.5 相比 3.4 在 1 个位置参数 1.8×、3 个关键字 3.2×、10 个关键字 6.2×（`22:51`–`27:27`），代价是每个调用点多 122 字节且丢失 `Class#new` 栈帧。
- **Continuation is to be continued**（Masayuki Mizuno，[2025](https://www.youtube.com/watch?v=3F0aNCWjZT0)）——`callcc` 捕获整个续延（多 shot），适合把回溯 DSL 写成 Haskell 的 list monad；`shift`/`reset` 只捕获到 `reset` 边界，DSL 更简洁，即使底层仍用 `callcc` 实现也更快（`16:22`–`25:00`）。
- **Remembering Marshal**（Samuel Giddins，[2024](https://www.youtube.com/watch?v=mi6XhlDPmsA)）——Marshal 4.8 的 tag-length-value 格式里，`U` 标签会按常量名调用 `_load`，正是当年 Rails YAML RCE 的形状；RubyGems 需要读 Marshal quick spec，于是写了先解析成节点树、再按类/符号/ivar 白名单访问的 `Gem::SafeMarshal`（`16:07`–`27:53`）。
- **ASAN 与内存安全**（KJ Tsanaktsidis，[2024](https://www.youtube.com/watch?v=yM1us32z-9I)）——让 CRuby 在 ASAN 下跑通，要让 GC 识别 ASAN 的 fake stack、对 GC 大块内存做 poison/unpoison、并禁用基于 `setjmp`/`longjmp` 的 `callcc`；全套测试只挖出两个真实 bug，但把崩溃定位前移到首次违规（`13:47`–`21:32`）。
- **Bundler/RubyGems 与 gem**：**Faster Bundler, Happier Developers**（Edouard Chin，[2026](https://www.youtube.com/watch?v=5VxrqvwUy6g)）——连接池、并行 git clone、廉价版本比较，40 个 git gem 从十几秒到 <2 秒，详见[精读](/posts/faster-bundler/)；**Goodbye fat gem 2025**（Sutou Kouhei，[2025](https://www.youtube.com/watch?v=ZAONpE2JYw0)）与 **Road to Go gem**（Go Sueyoshi，[2025](https://www.youtube.com/watch?v=BefVCoM35XY)）分别讲预编译胖 gem 的平台矩阵与用 Go 写 Ruby 扩展的绑定生成。
- **嵌入式 Ruby**：SNES 上的 mruby/c（[2024](https://www.youtube.com/watch?v=iiauZuJnqlA)）初版单层滚动只有 8 fps，加 SA-1 协处理器与 65C816 编译优化后才约 3 倍；Dreamcast/Wii（[2024](https://www.youtube.com/watch?v=n4cIKfXytEI)）、PicoRuby 多 VM OS（[2026](https://www.youtube.com/watch?v=5ALU6VLv6TQ)）、Zilog Z80（[2026](https://www.youtube.com/watch?v=GTL5ADOO6pM)）与 NES（[2026](https://www.youtube.com/watch?v=ZcN3ablSUsY)）把同一条“最小 Ruby”路线铺到了各种硬件。

<details markdown="1">
<summary>English · 7. Toolchain, gems and embedded Ruby</summary>

- **CRuby build system (2025)** — `configure.ac` is nearly 6,000 lines, supports GNU make 4.4 / macOS 3.81 / BSD make / nmake, three include layouts, and build time grew from under 10 s to over 5 min; the proposal describes the build graph in Ruby and still emits a conventional configure script.
- **Class#new (2025)** — move `Class#new` from C to Ruby and inline it at call sites with compiler primitives; 3.5 vs 3.4 is 1.8× (one positional), 3.2× (three keywords), 6.2× (ten keywords), at +122 bytes per call site and one lost frame.
- **Continuation (2025)** — `callcc` captures the whole multi-shot continuation; `shift`/`reset` capture only up to the reset boundary, making backtracking DSLs simpler and faster even built on `callcc`.
- **Marshal (2024)** — Marshal 4.8's `U` tag calls `_load` on a named constant, the shape of the Rails YAML RCE; RubyGems' `Gem::SafeMarshal` parses to a node tree then visits behind allowlists.
- **ASAN (2024)** — make CRuby work under ASAN by teaching the GC about ASAN fake stacks, poisoning/unpoisoning GC blocks and disabling `callcc`; the full suite found only two real bugs, but moves detection to the first invalid access.
- **Bundler/gems** — Faster Bundler: connection pool, parallel git clone and cheap version comparison take 40 git gems from low teens of seconds to under 2 s; Goodbye fat gem 2025 and Road to Go gem cover precompiled fat gems and Go-written extensions.
- **Embedded Ruby** — mruby/c on SNES ran at 8 fps initially, ~3× with the SA-1 coprocessor and 65C816 compiler work; Dreamcast/Wii, PicoRuby multi-VM OS, Z80 and NES continue the smallest-Ruby line.

</details>

## 四届重点 talk 速查

| 年份 | 主题 | talk | 讲者 | 一句话结论 |
| --- | --- | --- | --- | --- |
| 2026 | JIT | [The design and implementation of ZJIT & the next five years](https://www.youtube.com/watch?v=ypRKTCHnrtc) | Max Bernstein | SSA 多层 IR 换更优代码，瓶颈在 C 内建与分配 |
| 2026 | JIT | [Lightning-Fast Method Calls with Ruby 4.1 ZJIT](https://www.youtube.com/watch?v=diUK3OmCTF0) | Takashi Kokubun | lite frames 把方法调用约 40 次写压到 3 次 |
| 2026 | GC | [Building the Next-Generation Garbage Collector in Ruby](https://www.youtube.com/watch?v=9nL0BUC9GlU) | Peter Zhu | MMTK 接近默认 GC，还差分代 Sticky Immix |
| 2026 | GC | [A Write Barrier Validating GC for Ruby](https://www.youtube.com/watch?v=0avLqPbQO1k) | John Hawthorn | 只验证的模块化 GC 找出 30 个 bug |
| 2026 | 并发 | [Making Hash Parallel, Thread-Safe and Fast!](https://www.youtube.com/watch?v=wX_FkKkFWmY) | Benoit Daloze | 多线程可达才切并发策略，单线程零回退 |
| 2026 | 并发 | [Thread-Coordinated Ractors](https://www.youtube.com/watch?v=Sr4lZctcVIg) | Maciej Mensfeld | 常驻 Ractor 池让反序列化快 2–5.7 倍 |
| 2025 | JIT | [Deoptimization](https://www.youtube.com/watch?v=bvK86pmU-Oc) | Takashi Kokubun | 敢投机因为每处假设都可撤销 |
| 2025 | JIT | [ZJIT: Building a Next Generation Ruby JIT](https://www.youtube.com/watch?v=1CCDuRW0OLk) | Maxime Chevalier-Boisvert | 教科书式 SSA 方法级 JIT，换长期可维护性 |
| 2025 | GC | [Modular Garbage Collectors in Ruby](https://www.youtube.com/watch?v=04axm4JcaT4) | Peter Zhu | 默认收集器挪进 `default.c` |
| 2025 | 工具 | [Performance Bugs and Low-level Ruby Observability APIs](https://www.youtube.com/watch?v=nSdkM-PEL6c) | Ivo Anjo | 底层 API 组合出 release-GVL profiler |
| 2024 | JIT | [YJIT Makes Rails 1.7x Faster](https://www.youtube.com/watch?v=osK8F__0FVI) | Takashi Kokubun | 消灭 side exit，覆盖率 90%→99% |
| 2024 | 工具 | [Vernier: A next generation profiler for CRuby](https://www.youtube.com/watch?v=QSjN-H4hGsM) | John Hawthorn | 独立 C 线程 + GVL 状态的无偏采样 |
| 2024 | 并发 | [Namespace, What and Why](https://www.youtube.com/watch?v=M4MDbxuFZyc) | Satoshi Tagomori | 加载时隔离空间，同进程多版本共存 |
| 2024 | 解析器 | [The grand strategy of Ruby Parser](https://www.youtube.com/watch?v=CjYLcnlXO2Y) | Yuichiro Kaneko | 三大目标都靠 LR 与生成器 |
| 2023 | JIT | [Optimizing YJIT's Performance](https://www.youtube.com/watch?v=X0JRhh8w_4I) | Maxime Chevalier-Boisvert | 可复现基准 + `ratio_in_yjit` + 内存治理 |
| 2023 | GC | [Plug & Play Garbage Collection with MMTk](https://www.youtube.com/watch?v=chhNDhyPbyc) | Matt Valentine-House | 把 Immix/LXR 插进 CRuby |
| 2023 | 并发 | [Ractor reconsidered](https://www.youtube.com/watch?v=Id706gYi3wk) | Koichi Sasada | 先修性能与人体工学，共享堆 GC 仍是障碍 |
| 2023 | 解析器 | [Yet Another Ruby Parser](https://www.youtube.com/watch?v=3vzpv9GZdLo) | Kevin Newton | 手写递归下降、零 CRuby 依赖、永不崩溃 |

<details markdown="1">
<summary>English · Key talks across four editions</summary>

| Year | Theme | Talk | Speaker | One-line conclusion |
| --- | --- | --- | --- | --- |
| 2026 | JIT | The design and implementation of ZJIT & the next five years | Max Bernstein | Multi-level SSA IR buys better code; C built-ins and allocation are the blockers |
| 2026 | JIT | Lightning-Fast Method Calls with Ruby 4.1 ZJIT | Takashi Kokubun | Lite frames cut ~40 frame writes per call to 3 |
| 2026 | GC | Building the Next-Generation Garbage Collector in Ruby | Peter Zhu | MMTK approaches default GC, still lacks generational Sticky Immix |
| 2026 | GC | A Write Barrier Validating GC for Ruby | John Hawthorn | A validation-only modular GC found 30 bugs |
| 2026 | Concurrency | Making Hash Parallel, Thread-Safe and Fast! | Benoit Daloze | Switch to concurrent storage only when multi-thread reachable; zero single-thread cost |
| 2026 | Concurrency | Thread-Coordinated Ractors | Maciej Mensfeld | Persistent Ractor pool gives 2–5.7× on deserialization |
| 2025 | JIT | Deoptimization | Takashi Kokubun | Speculation is safe because every assumption has a patch point |
| 2025 | JIT | ZJIT: Building a Next Generation Ruby JIT | Maxime Chevalier-Boisvert | A textbook SSA method JIT for long-term maintainability |
| 2025 | GC | Modular Garbage Collectors in Ruby | Peter Zhu | Default collector moves into `default.c` |
| 2025 | Tooling | Performance Bugs and Low-level Ruby Observability APIs | Ivo Anjo | Bottom-up APIs combine into a release-GVL profiler |
| 2024 | JIT | YJIT Makes Rails 1.7x Faster | Takashi Kokubun | Eliminating side exits lifts coverage from 90% to 99% |
| 2024 | Tooling | Vernier: A next generation profiler for CRuby | John Hawthorn | Unbiased sampling via a native C thread and GVL states |
| 2024 | Concurrency | Namespace, What and Why | Satoshi Tagomori | Chosen at load time, multiple gem versions coexist in one process |
| 2024 | Parsers | The grand strategy of Ruby Parser | Yuichiro Kaneko | All three goals rely on LR and parser generators |
| 2023 | JIT | Optimizing YJIT's Performance | Maxime Chevalier-Boisvert | Reproducible benchmarks + `ratio_in_yjit` + memory hygiene |
| 2023 | GC | Plug & Play Garbage Collection with MMTk | Matt Valentine-House | Plugs Immix/LXR into CRuby |
| 2023 | Concurrency | Ractor reconsidered | Koichi Sasada | Fix performance and ergonomics first; shared-heap GC remains the blocker |
| 2023 | Parsers | Yet Another Ruby Parser | Kevin Newton | Handwritten recursive descent, zero CRuby deps, never crashes |

</details>

## 值得单独读的几场

1. [从 YJIT 到 ZJIT：Ruby JIT 的四年，从 90% 覆盖率到 lite frames](/posts/rubykaigi-zjit-yjit-arc/) —— 把 2023–2026 八场 JIT/编译器 talk 串成一条机制线：side exit、deopt、SSA IR、C ABI 调用约定与 lite frames。
2. [从 MMTk 到并行 Hash：Ruby 内存与并发的下一站](/posts/rubykaigi-gc-concurrency-arc/) —— 模块化 GC、写屏障校验、Ractor-local GC、TruffleRuby 并发 Hash 与线程协调 Ractor 池。
3. **Surviving Black Friday: 329 billion requests with Falcon!**（Samuel Williams 等，2026）—— Shopify 生产迁移 Falcon 的复盘，细节已写进 [Ruby Fiber 生态实战](/posts/ruby-fiber-ecosystem-rails-falcon/)。
4. **Faster Bundler, Happier Developers**（Edouard Chin，2026）—— Bundler 4 的三处性能改造，见[精读](/posts/faster-bundler/)。

## 参考

- [RubyKaigi 官方 YouTube 频道](https://www.youtube.com/channel/UCBSg5zH-VFJ42BGQFk4VH2A)
- [RubyKaigi 2026](https://rubykaigi.org/2026/)、[2025](https://rubykaigi.org/2025/)、[2024](https://rubykaigi.org/2024/)、[2023](https://rubykaigi.org/2023/)
- 专栏首页：[RubyKaigi 精读](/learning/rubykaigi/)（228 条素材登记表）
- 每条 talk 的字幕归档：仓库 `talks/rubykaigi/<year>/<video-id>.md`（用 `ruby tools/rubykaigi.rb fetch` 生成）
