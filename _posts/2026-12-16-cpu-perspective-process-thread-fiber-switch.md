---
title: "CPU 眼里的进程、线程、Fiber 切换：寄存器、栈、TLB 与缓存"
date: 2026-12-16 16:20:00 -0600
categories: [engineering, language-design]
tags: [cpu, context-switch, process, thread, fiber, tlb, cache, scheduler, abi, linux, coroutine]
description: >-
  CPU 硬件本身不认识进程、线程或 Fiber；它只看到指令流、寄存器、栈指针、页表和特权级。
  切换成本不是“保存几个寄存器”这么简单：进程切换要换 CR3/页表（PCID 决定 TLB 是否失效），
  线程切换共享地址空间但仍有内核态切换、TLS 与缓存污染，Fiber 切换只是用户态换栈和 7 个寄存器。
  这篇从 CPU/硬件视角对照三者，整理公开 benchmark、talk/blog 与本地测量方法。
---

> 专栏：[协程实现研究](/learning/coroutine/)（专题）。
> 前置：[协程的统一模型](/posts/coroutine-unified-model/)、[Ruby Fiber 的 C 层解剖](/posts/ruby-fiber-c-internals/)、
> [Linux 的阻塞/非阻塞 IO 与 CPU 调度](/posts/linux-blocking-nonblocking-io-cpu-scheduling/)。
> 相关：[Ruby Fiber 生态实战](/posts/ruby-fiber-ecosystem-rails-falcon/)、[并行计算 · CS149](/learning/parallel/)。

"线程切换比进程切换快，Fiber 比线程更快"——这句话是对的，但只说"因为保存/恢复寄存器少"不够。
要站到 CPU 的角度看：**硬件没有进程/线程/Fiber 的概念**，它只执行当前指令流，使用当前寄存器、
栈指针、页表（MMU）和特权级。所谓"切换"，是软件（内核调度器或用户态 runtime）决定把哪一份
寄存器/栈/页表状态装回硬件，以及要不要经过内核、要不要换地址空间、会不会破坏 TLB 和缓存。

## TL;DR

| 维度 | 进程切换 | 线程切换（同进程） | Fiber 切换（同线程） |
| --- | --- | --- | --- |
| 地址空间 | 不同 `mm_struct`，通常要换 CR3/页表 | 共享同一 `mm_struct`，不换页表 | 同一 OS 线程，不换地址空间 |
| 特权级/内核 | 用户→内核→用户（syscall/中断）+ 调度器 | 同左：仍要进内核、调度器 | **纯用户态**，无 syscall/中断/特权级切换 |
| 内核栈 | 切换到目标 task 的内核栈 | 切换到目标线程的内核栈 | 不涉及内核栈 |
| CPU 寄存器 | 用户态全部状态（通用、PC/RSP、标志、FPU/SIMD 按需） | 同左，外加线程 TLS（x86-64 FS/GS base） | 只保存 ABI 规定的 callee-saved（如 x86-64 的 rbx/rbp/r12–r15）+ RSP；RIP 由 `call`/`ret` 负责 |
| TLB | CR3 切换；有 PCID/ASID 时可保留标签，否则 TLB 冲刷/失效 | 同一地址空间，TLB 通常保留 | 同一地址空间，TLB 保留 |
| 缓存 | 换进程可能污染 L1/L2/L3 | 同核线程共享缓存；不同线程工作集互相驱逐 | 同线程内换栈/工作集，仍会驱逐缓存，但没有内核/TLB 开销 |
| 调度 | 内核调度器（EEVDF/CFS）、可抢占、时间片、跨核迁移 | 同左 | 用户态协作式调度（resume/yield/transfer），不可抢占、不并行 |
| 直接成本 | 约 1–3 µs 量级（微基准；受 CPU/内核/缓解措施影响） | 约 1–2 µs 量级（与进程差距取决于 TLB/PCID/迁移；微基准可差 5–20%） | 数十 ns（C 汇编 ~8 ns；Ruby Fiber transfer 43–61 ns/resume-yield ~100 ns 量级） |
| 间接成本 | TLB miss、页面表遍历、缓存失效、跨核迁移、页错误 | 缓存工作集互相驱逐、跨核迁移、TLS 切换 | 缓存工作集/分支预测变化；栈内存占用；阻塞 C 调用会卡整个线程 |
| 并行性 | 可多核并行 | 可多核并行 | 不并行（同一 OS 线程），CPU 密集不会变快 |

核心结论：**进程 vs 线程的主要硬件差别是地址空间（CR3/页表/TLB）；线程 vs Fiber 的主要差别是
是否进入内核、是否让出整个 OS 线程，以及保存多少用户态状态。** 真实成本往往由 TLB/缓存/调度等
**间接成本**主导，而不是保存寄存器的几条指令。

<details markdown="1">
<summary>English</summary>

The CPU has no concept of process, thread or fiber: it executes the current instruction stream using registers, stack pointer, page tables (MMU) and privilege level. A process switch changes address space (`mm_struct`, CR3/page table; PCID keeps tagged TLB entries if enabled), kernel stack, registers, TLS and goes through kernel mode/scheduler. A same-process thread switch shares the address space (no CR3/TLB flush) but still enters the kernel, switches kernel stack/registers/TLS and is scheduled/preempted. A fiber switch is pure user space: save callee-saved registers + stack pointer, swap stacks and return into the other context; no syscall, privilege change, kernel stack, CR3/TLB switch or preemption, and no parallelism. Direct costs: process/thread ~1–3 µs, fiber tens of ns (e.g. Ruby transfer 43–61 ns); indirect costs (TLB misses, cache pollution, migration) often dominate real workloads.

</details>

## 一、CPU 硬件到底看到了什么

从 ISA/硬件角度，一个正在执行的任务就是一组架构状态：

```text
PC/RIP（下一条指令）
通用寄存器 rax..r15
栈指针 RSP / 帧指针 RBP
标志寄存器 RFLAGS / 条件码
SIMD/FPU 状态（XMM/YMM/ZMM、x87 控制字、MXCSR）
段寄存器/线程本地存储基址（x86-64 的 FS/GS base）
页表根（CR3，MMU 用它做虚拟地址翻译）
特权级（ring 0 内核 / ring 3 用户）
性能/调试/控制寄存器、MSR…
```

CPU 不认识"进程 ID"或"线程 ID"：这些是内核软件概念。所谓"切换"在硬件层面就是：
**把另一组架构状态装回 CPU，并让它从另一条指令流继续执行**。但硬件只提供原语：

- `syscall`/`sysret`、中断/异常：用户态 ↔ 内核态；
- `CR3` 写入 + `PCID`/`ASID` + TLB：切换地址空间/标记 TLB 条目；
- `swapgs`：切换内核/线程相关的 GS 基址（x86-64）；
- `XSAVE/XRSTOR`（或 lazy FPU）：保存/恢复浮点/SIMD 状态；
- `iret`/`sysret`：恢复用户态 PC/RFLAGS/RSP；
- `call/ret`、`push/pop`、寄存器读写：普通指令，Fiber 切换只用这些。

CPU 不知道你在"切进程"还是"切线程"；区别全在**内核/用户态软件选择恢复哪些状态、是否换页表**。

## 二、进程切换：换地址空间是最大差异

Linux 里进程和线程都是 `task_struct`，区别在于是否共享 `mm_struct`（地址空间）等资源。
一次典型的进程切换路径（简化）：

```text
用户态 A 执行
  → 系统调用 / 时钟中断（ring3 → ring0；保存用户上下文）
  → 陷入内核，保存 A 的用户寄存器到 A 的内核栈
  → 调度器决定运行 B（schedule()）
  → context_switch()：
       switch_mm(A.mm, B.mm)   ← 关键：切换页表/CR3
         - 不同 mm 时写 CR3；PCID 给 TLB 条目打标签，避免全量 flush（CPU/内核支持时）
         - KPTI 等安全缓解措施可能增加页表切换/CR3 写入次数
       switch_to(A, B)         ← 切换内核栈、callee-saved 寄存器、TLS/FS/GS 等
  → 返回用户态 B（iret/sysret；按需恢复 FPU/SIMD：XSAVE/XRSTOR、lazy restore）
```

关键成本：

1. **模式切换**：用户→内核→用户（syscall/中断 + 返回），安全缓解（KPTI、IBRS/IBPB、retpoline 等）
   会增加每次进入内核/切换的固定开销；不同 CPU/内核/云环境差异很大。
2. **地址空间切换**：写 CR3/换页表，TLB 需要失效或按 PCID 打标签；没有 PCID 时 TLB 基本要清空，
   之后 B 访问代码/数据/栈都会触发 TLB miss（页表遍历）。
3. **缓存污染**：A 的代码/数据/栈占据 L1/L2/L3；切到 B 后要重新填充；如果 B 在另一个核，
   还要从别的核/内存拉缓存行；SMT 兄弟线程共享 L1/L2 会互相争抢。
4. **内核栈/寄存器/TLS/FPU**：保存恢复是软件工作；FPU/SIMD 状态大的进程（AVX-512 等）恢复更贵，
   通常用 lazy/`XSAVE` 优化。
5. **调度与迁移**：选下一个 task、runqueue、跨核迁移、负载均衡、IPI 唤醒、C-state 退出延迟。

**为什么微基准里进程和线程只差一点点？** 同进程线程不换 CR3/TLB，但微基准往往两个线程共享
极少工作集、cache 命中率接近 100%，且没有跨核迁移；真实业务里不同任务的工作集和调度行为
会让缓存/TLB 间接成本远大于寄存器保存。经典论文 [Quantifying the Cost of Context Switch][rochester]
和 Tsuna 的测试都强调：直接成本约 1–3 µs，间接缓存成本可能高两个数量级。

## 三、线程切换：不换页表，但仍进内核、换 TLS、共享地址空间

线程（NPTL/pthread）在 Linux 上是 `clone(CLONE_VM|CLONE_FS|CLONE_FILES|CLONE_SIGHAND|CLONE_THREAD|...)`
创建的 task，共享：

- 虚拟地址空间（`mm_struct`、页表）→ **不换 CR3/TLB**；
- 进程的堆、全局变量、文件描述符、信号处理等；
- 同一个物理内存映射和大部分 cache 工作集（但仍可能工作集冲突）。

线程独有/切换要处理：

- 内核 `task_struct`、内核栈、调度状态；
- 用户寄存器、栈指针、返回地址；
- **TLS 基址**（x86-64 FS/GS base；`errno`、线程局部存储随线程切换）；
- FPU/SIMD 状态（按需保存/恢复）；
- 调度器仍要运行：线程阻塞/唤醒（futex、条件变量、`pthread_mutex` 争用）、时间片抢占、
  跨核迁移；每次从用户态阻塞或让出都至少要系统调用/内核路径。

**线程切换的硬件差异**：省了页表/CR3/TLB 切换，但保留了特权级切换、内核栈/寄存器、调度、
缓存工作集切换。若线程被调度到不同 CPU 核，缓存/TLB（每个核私有 L1/L2 + TLB）仍需重新填充，
成本可能接近甚至超过同核进程切换。

### 3.1 `futex` 与线程同步

用户态线程同步（mutex/condvar）通过 **futex** 实现：

- 无竞争：用户态原子操作（`cmpxchg`）完成，不进入内核；
- 有竞争：`futex(FUTEX_WAIT)` 进入内核，task 睡眠（`S`），`schedule()` 切走；
- 唤醒：`futex(FUTEX_WAKE)` 唤醒等待者回 runqueue；
- glibc 自适应/自旋策略可能先在用户态 `pause` 短暂自旋，避免立即睡眠；
- 这意味着"线程切换"的成本可能包含 futex 系统调用 + 调度延迟 + 上下文切换，而不是一个固定常数。

## 四、Fiber 切换：CPU 看到的只是"换栈 + ret"

有栈协程（Fiber/goroutine/C++ coroutine 的某些实现）在用户态保存自己的机器栈。
以 Ruby CRuby 的 `coroutine_transfer` 为例（x86-64）：

```text
调用方执行 call coroutine_transfer(&old_ctx, &new_ctx)
  → 返回地址（RIP）被 call 压入旧栈
  → coroutine_transfer 只保存 callee-saved 寄存器到旧 context：
       rbx, rbp, r12, r13, r14, r15, rsp
  → 从 new context 恢复 rsp 和 callee-saved 寄存器
  → ret：从新栈弹出返回地址，跳到 new context 之前挂起的位置继续
```

CPU 硬件看到的只是：

- 普通函数调用/返回（`call`/`ret`） + 若干寄存器读写/栈指针切换；
- **没有 `syscall`/中断**，没有 ring 切换；
- **没有内核栈切换**，没有调度器；
- **没有 CR3 写/页表切换**，TLB 保留；
- **没有 TLS/FS/GS 切换**：Fiber 共享所在线程的 TLS、errno、文件描述符、堆；
- 没有时间片/抢占：cooperative，必须显式 `resume/yield/transfer` 才切换；
- 不会跨核并行：同一时刻同一 OS 线程只有一个 Fiber 在跑。

因此直接成本 = 几个寄存器 + 一次 `ret` + 少量指针赋值，量级是 **几十纳秒**；
但间接成本仍存在：

- 切换到另一个 Fiber 的栈/闭包/工作集，仍可能造成 L1/L2 缓存污染；
- Fiber 栈本身占内存（Ruby：机器栈 512 KiB + VM 栈 128 KiB + guard page ≈ 644 KiB 虚拟，RSS 约 12 KiB/个；`Fiber.new` 不分配栈，首次 resume 才从池里借）；
- 单个线程被阻塞 C 调用卡住时，该线程上所有 Fiber 都被卡住（Fiber 不是并行/抢占）。

<details markdown="1">
<summary>English · Process vs thread vs fiber at CPU level</summary>

Process switch: user→kernel entry, scheduler, `switch_mm` (CR3/page table; TLB flush or PCID tagged), `switch_to` (kernel stack/registers/TLS), FPU/SIMD lazy restore, return to user; dominates with TLB/cache pollution and migration costs.

Thread switch: shares `mm_struct` (no CR3/TLB switch), but still enters kernel, switches kernel stack/registers/TLS (FS/GS base), schedules/preempts, and futex contention adds syscall + scheduler latency; cache working sets still interfere.

Fiber switch: pure user-space `call coroutine_transfer` saves callee-saved registers (rbx/rbp/r12–r15/rsp) and `ret`s into another stack; no syscall, privilege change, kernel stack, CR3/TLB switch, TLS switch, or preemption; ~tens of ns direct cost; cooperative, no parallelism; still has cache working-set effects and fixed stack memory cost.

</details>

## 五、成本对比与公开资料

### 5.1 数字怎么读

不同机器/内核/安全缓解/虚拟化下的绝对数字差异很大，**看量级和比例**：

| 来源 | 测量内容 | 数字 |
| --- | --- | --- |
| [Eli Bendersky, 2018](https://eli.thegreenplace.net/2018/measuring-context-switching-and-memory-overheads-for-linux-threads/) | Linux 线程 ping-pong（pipe/futex）、单核 pin | 约 **1.2–1.5 µs/switch**（直接成本）；不 pin ~2.2 µs；Go goroutine channel ~**170 ns** |
| [Tsuna, 2010](https://blog.tsunanet.net/2010/11/how-long-does-it-take-to-make-context.html) | futex ping-pong，多代 Intel CPU | 未 pin 进程 ~3–4.5 µs；pin 后进程 ~1.3–1.9 µs、线程 ~1.1–1.7 µs；线程比进程快约 5–20% |
| [Li, Ding & Shen, 2007](https://www.cs.rochester.edu/~kshen/papers/expcs2007.pdf) | 上下文切换直接 + 间接成本 | 直接约 3.8 µs；工作集超过 L2 一半后间接成本急剧上升（缓存污染可高两个数量级） |
| [lmbench (McVoy & Staelin, 1996)](https://www.usenix.org/legacy/publications/library/proceedings/sd96/full_papers/mcvoy.pdf) | `lat_ctx` 等 OS 微基准 | 经典进程/线程上下文切换测量方法，包含 pipe/cache 污染讨论 |
| 本站 [协程统一模型](/posts/coroutine-unified-model/) / [Fiber C 层](/posts/ruby-fiber-c-internals/) | 本机 i7-10700 / Linux 6.18 / Ruby 3.3.8 / 4.1.0dev | C 手写汇编切换 **7.7 ns**；Ruby `Fiber#transfer` **43–61 ns**、`resume/yield` **65–106 ns**；Thread Queue 交接 **3.0–3.2 µs**；Thread.new+join 28.4 µs；Fiber.new+resume 1.37 µs |
| [AppFolio, 2019](https://engineering.appfolio.com/appfolio-engineering/2019/10/15/more-fiber-benchmarking) · [Paolino, 2026](https://paolino.me/ruby-concurrency-what-actually-happens/) | Ruby Fiber vs Thread 基准（Samuel Williams 参与） | Fiber 创建/切换均显著快于 Thread；社区总结为切换约 10×、创建约 20×（具体数字随版本/环境变） |

注意：

- 微基准测的是**直接成本**（保存/恢复 + 内核/同步原语），没有包含真实业务的工作集切换、cache/TLB 冷启动、调度公平性；真实系统里间接成本可能占主导。
- 数字随 CPU 代际（PCID、漏洞缓解、缓存大小）、内核版本、虚拟化（steal）、CPU 频率/节能、是否 pin 核变化很大。
- Fiber 的 43–61 ns 是**同线程换栈**；goroutine 的 170 ns 包含 Go runtime 调度/通道同步，两者不是完全同类。

### 5.2 公开 talk / video / blog / 书

**经典 benchmark 与文章**

- Eli Bendersky, [Measuring context switching and memory overheads for Linux threads](https://eli.thegreenplace.net/2018/measuring-context-switching-and-memory-overheads-for-linux-threads/)（2018）
  以及同作者的 [launching Linux threads/processes with clone](https://eli.thegreenplace.net/2018/launching-linux-threads-and-processes-with-clone/)；方法清楚、代码可跑。
- Tsuna, [How long does it take to make a context switch?](https://blog.tsunanet.net/2010/11/how-long-does-it-take-to-make-context.html)（2010，2011/2013 更新）
  用 futex ping-pong 对比进程/线程，讨论 CPU affinity、TLB/cache 污染；代码在 GitHub `tsuna/contextswitch`。
- Chuanpeng Li, Chen Ding, Kai Shen, [Quantifying the Cost of Context Switch](https://www.cs.rochester.edu/~kshen/papers/expcs2007.pdf)（USENIX ExpCS 2007）
  重点量化**间接成本**：工作集超过缓存容量后切换开销暴增。
- Larry McVoy & Carl Staelin, [lmbench: Portable Tools for Performance Analysis](https://www.usenix.org/legacy/publications/library/proceedings/sd96/full_papers/mcvoy.pdf)（USENIX 1996）
  经典 `lat_ctx` 基准与测量陷阱。
- Remzi & Andrea Arpaci-Dusseau, [Operating Systems: Three Easy Pieces](https://pages.cs.wisc.edu/~remzi/OSTEP/)（免费 PDF）
  进程/线程、上下文切换、调度章节；配 CS:APP 第 8 章（异常控制流/上下文切换）。
- Linux Kernel Labs: [SO2 Lecture 03 — Processes](https://linux-kernel-labs.github.io/refs/heads/master/so2/lec3-processes.html)
  用户态→内核态→进程切换、`switch_mm`/`switch_to` 概念。
- [kernel-internals.org: Life of a Context Switch](https://kernel-internals.org/sched/context-switch/) ·
  [codingconfessions: Linux Context Switching Internals](https://blog.codingconfessions.com/p/linux-context-switching-internals)
  较新的图解文章（注意第三方文章细节以内核源码为准）。

**Fiber / 用户态调度与性能 talk**

- Samuel Williams, [Fibers Are the Right Solution](https://www.youtube.com/watch?v=qKQcUDEo-ZI)（RubyConf/RubyKaigi 系演讲，2019）
  以及博客版 [Fibers Are the Right Solution](https://www.codeotaku.com/journal/2018-11/fibers-are-the-right-solution/index)；
  讨论 Fiber 的低成本、协作调度、与 Thread/Process 的取舍。
- Paul Turner (Google), [User-level threads....... with threads](https://www.youtube.com/watch?v=KXuZi9aeGTw)（Linux Plumbers 2013）
  内核协作式线程切换、<200 ns 目标、M:N 调度；是现代 goroutine/Fiber 调度与内核切换成本的重要参考。
- AppFolio Engineering, [More Fiber Benchmarking](https://engineering.appfolio.com/appfolio-engineering/2019/10/15/more-fiber-benchmarking)（2019）
  Ruby Fiber 与 Thread 实测。
- Brendan Gregg, [Off-CPU Analysis](https://www.brendangregg.com/offcpuanalysis.html) 与
  [Off-CPU Flame Graphs](https://www.brendangregg.com/FlameGraphs/offcpuflamegraphs.html)
  从"任务不在 CPU 上"的角度看上下文切换、阻塞、调度延迟；[CPU Utilization is Wrong](https://www.brendangregg.com/blog/2017-05-09/cpu-utilization-is-wrong.html) 讲 IPC/缓存停顿。
- 站内：[Ruby Fiber 的 C 层解剖](/posts/ruby-fiber-c-internals/)、[协程的统一模型](/posts/coroutine-unified-model/)、
  [Ruby Fiber 生态](/posts/ruby-fiber-ecosystem-rails-falcon/)、[Linux IO 与 CPU 调度](/posts/linux-blocking-nonblocking-io-cpu-scheduling/)。

<details markdown="1">
<summary>English · Numbers and public resources</summary>

Public microbenchmarks: Eli Bendersky (2018) ~1.2–1.5 µs per Linux thread switch pinned, ~2.2 µs unpinned, Go goroutine channel ~170 ns; Tsuna (2010) ~1.3–1.9 µs process / ~1.1–1.7 µs thread pinned, 5–20% gap, ~3–4.5 µs unpinned; Li/Ding/Shen (2007) ~3.8 µs direct plus indirect cache costs up to two orders of magnitude when working set exceeds cache; lmbench (1996) `lat_ctx` methodology. Our repo benchmarks: hand-written C context switch 7.7 ns, Ruby Fiber transfer 43–61 ns, resume/yield 65–106 ns, Ruby Thread queue handoff ~3 µs, Thread.new 28 µs. Caveats: direct vs indirect costs, hardware/kernel/mitigations/affinity/virtualization; benchmarks are synthetic. Talks/blogs: Samuel Williams "Fibers Are the Right Solution", Paul Turner "User-level threads... with threads", AppFolio fiber benchmarking, Brendan Gregg off-CPU analysis, OSTEP/CS:APP, Linux Kernel Labs, lmbench, Rochester context-switch cost paper.

</details>

## 六、怎么自己量：命令与指标

```bash
# 1) 看上下文切换/迁移/缺页/分支/缓存指标
perf stat -e context-switches,cpu-migrations,page-faults,cycles,instructions,\
branch-misses,dTLB-load-misses,iTLB-load-misses -p <pid> sleep 5

# 2) 每个线程的切换与运行队列等待
pidstat -w -t 1 -p <pid>         # voluntary/involuntary context switches
cat /proc/<pid>/schedstat        # 运行时间/runqueue 等待/slice 次数

# 3) 调度延迟/离核时间
perf sched latency -p <pid>
offcputime-bpfcc -p <pid> 10      # BPF (root)
runqlat-bpfcc 10                  # 等 CPU 的延迟分布

# 4) 直接基准方法
# - 两线程用 pipe/futex ping-pong，pin 到同一核 (taskset -c 0)，测总时间/2
# - 同进程线程 vs 两进程（fork）对比
# - Fiber: 比较 Fiber#resume/yield/transfer 与 Queue/Thread handoff
# - 注意：冷缓存/真实工作集会放大间接成本
```

一个可复现的最小对比思路：

```text
总耗时 / 迭代次数 / 2 ≈ 每次切换直接成本
- 同核 pin，避免迁移
- 两线程 ping-pong（pipe/futex） vs 两进程 pipe/futex vs Fiber transfer
- 再用 perf stat 看 context-switches、cpu-migrations、dTLB misses、cache misses
```

## 七、结论

1. **CPU 不区分进程/线程/Fiber**：它只执行当前指令流，使用寄存器/栈/页表/特权级；
   "切换"是软件装回不同的架构状态。
2. **进程 vs 线程**的硬件核心差异是地址空间（CR3/页表/TLB）；线程切换省掉换页表，
   但仍要进内核、换内核栈/TLS、走调度器，真实成本还受缓存与核迁移影响。
3. **线程 vs Fiber**的差异是是否进入内核以及保存多少状态：Fiber 只做用户态寄存器保存 + 换栈，
   所以是几十纳秒量级；代价是协作式、不可抢占、不并行，以及阻塞 C 调用会卡整条线程。
4. **微基准的数字不能直接套生产**：直接成本 µs vs ns 的差距，在真实工作负载里会被 cache/TLB/
   调度/锁争用重新放大；要结合 `perf stat`、`offcputime`、应用 spans 看实际瓶颈。
5. **选型**：需要并行/抢占/隔离 → 进程或线程；需要海量 IO 等待的高并发 → Fiber/事件循环
   （前提是整条链路的库都配合）；极端低延迟的用户态调度 → 参考 Paul Turner/M:N 协程思路，
   但接受复杂性。

## 参考

- [Eli Bendersky: Measuring context switching and memory overheads for Linux threads](https://eli.thegreenplace.net/2018/measuring-context-switching-and-memory-overheads-for-linux-threads/)
- [Tsuna: How long does it take to make a context switch?](https://blog.tsunanet.net/2010/11/how-long-does-it-take-to-make-context.html)
- [Li, Ding, Shen: Quantifying the Cost of Context Switch (ExpCS 2007)](https://www.cs.rochester.edu/~kshen/papers/expcs2007.pdf)
- [lmbench: Portable Tools for Performance Analysis (USENIX 1996)](https://www.usenix.org/legacy/publications/library/proceedings/sd96/full_papers/mcvoy.pdf)
- [OSTEP](https://pages.cs.wisc.edu/~remzi/OSTEP/) · [Linux Kernel Labs: Processes](https://linux-kernel-labs.github.io/refs/heads/master/so2/lec3-processes.html)
- [Samuel Williams: Fibers Are the Right Solution](https://www.youtube.com/watch?v=qKQcUDEo-ZI) · [blog](https://www.codeotaku.com/journal/2018-11/fibers-are-the-right-solution/index)
- [Paul Turner: User-level threads....... with threads](https://www.youtube.com/watch?v=KXuZi9aeGTw)
- [AppFolio: More Fiber Benchmarking](https://engineering.appfolio.com/appfolio-engineering/2019/10/15/more-fiber-benchmarking)
- [Brendan Gregg: Off-CPU Analysis](https://www.brendangregg.com/offcpuanalysis.html) · [Off-CPU Flame Graphs](https://www.brendangregg.com/FlameGraphs/offcpuflamegraphs.html)
- 站内：[Ruby Fiber 的 C 层解剖](/posts/ruby-fiber-c-internals/)、[协程的统一模型](/posts/coroutine-unified-model/)、[Linux IO 与 CPU 调度](/posts/linux-blocking-nonblocking-io-cpu-scheduling/)
