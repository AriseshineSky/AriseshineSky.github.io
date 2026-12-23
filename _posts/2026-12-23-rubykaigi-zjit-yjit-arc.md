---
title: "从 YJIT 到 ZJIT：Ruby JIT 的四年，从 90% 覆盖率到 lite frames"
date: 2026-12-23 11:00:00 +0800
categories: [rubykaigi, jit-vm]
tags: [rubykaigi, ruby, yjit, zjit, rjit, jit, compiler, deoptimization]
description: >-
  2023–2026 的 RubyKaigi 把 Ruby JIT 的路线换了一次：YJIT 靠消灭 side exit 把指令覆盖率从约 90% 拉到 99%，
  Rails 快 1.7–1.8 倍；随后开发停在 Ruby 3.4，ZJIT 从零用 SSA IR 重写，2026 年 lite frames 把方法调用
  约 40 次帧字段写压到 3 次。这篇按机制把八场 talk 串起来。
---

> 本栏目第 2 篇 · 素材：RubyKaigi 2023–2026 的 JIT / 编译器相关 talk（视频与时间戳见各节）。
> 专栏导航：[RubyKaigi 精读](/learning/rubykaigi/) · 四年总览：[RubyKaigi 2023–2026 技术地图](/posts/rubykaigi-2023-2026-technical-map/)。

Ruby 的 JIT 在四年里换了一次路线。2023–2024 的故事是 YJIT 怎么从实验特性变成生产默认——靠的是基准、覆盖率、寄存器分配和内存治理这些工程活；2025 年 RubyKaigi 同时出现了两个转折：YJIT 的 deoptimization 把"投机—撤销"机制讲透，以及 ZJIT 从零开始重写成教科书式的 SSA 方法级 JIT。2026 年，Kokubun 在 talk 里把时间节点说死了：YJIT 开发停在 Ruby 3.4，Ruby 4.0 起只开发 ZJIT，两者都保持可选开关（`2:51`–`3:03`）。

这篇不按年份流水账，而是按 JIT 必须回答的五个问题来组织：怎么度量、怎么编译、哪些指令会掉回解释器、假设失效了怎么办、方法调用为什么贵。

## TL;DR

- **YJIT 的 Rails 1.7–1.8× 来自消灭 side exit**：Ruby 3.3 改成调用解释器自己的 `vm_sendish`、能编过 megamorphic inline cache 与异常处理器，指令覆盖率从约 90% 到 99%（`11:44`–`19:38`）；栈操作数寄存器分配又省掉大量内存写（`20:09`–`21:49`）。
- **JIT 敢投机，是因为能撤销**：常量内联后重定义会被改写成 `jmp` 跳板（`7:23`–`9:15`）；line `TracePoint` 会强制大量 side exit（`10:00`–`11:10`）；Ruby 3.4 在 `binding` 物化时丢弃寄存器版代码（`11:30`–`13:13`）。
- **ZJIT 换了架构而不是换技巧**：放弃 YJIT 的 lazy basic block versioning，改用 SSA HIR/LIR 与标准 pass，换取低风险、可维护、社区可参与（`16:08`–`18:35`）。早期递归 fib 比 YJIT 再快约 60%（`19:51`–`22:13`），但 2026 年仍然是"中等有效"——C 内建方法挡住常量折叠与标量替换。
- **方法调用贵在预写帧字段**：解释器一次调用约 40 次内存写（`8:57`–`9:07`），YJIT 寄存器分配降到 12 次写 + 2 次寄存器写（`10:10`–`11:08`），ZJIT 的 lite frames 复用 `jit_return` 字段后只剩 3 次（`21:04`–`22:46`）。

<details markdown="1">
<summary>English · TL;DR</summary>

- **YJIT's 1.7–1.8× on Rails came from eliminating side exits**: Ruby 3.3 calls the interpreter's own `vm_sendish`, compiles past megamorphic inline caches and exception handlers, lifting coverage from ~90% to 99%; stack-operand register allocation removes more memory traffic.
- **Speculation is safe because it can be revoked**: redefining an inlined constant rewrites machine code to a `jmp` trampoline; line `TracePoint`s force side exits; Ruby 3.4 discards register-based code when a `binding` materializes.
- **ZJIT changes architecture, not tricks**: it abandons lazy basic block versioning for an SSA HIR/LIR and standard passes for lower risk and maintainability. Early recursive fib is ~60% faster than YJIT, but in 2026 ZJIT is still "medium effective" because C built-ins block constant folding and scalar replacement.
- **Method calls are expensive because of eager frame-field writes**: ~40 memory writes per call, 12 writes + 2 registers under YJIT, and 3 writes with ZJIT lite frames reusing `jit_return`.

</details>

## 一、2023：YJIT 投产靠的是度量、内存和 Rust 的边界

**Optimizing YJIT's Performance, from Inception to Production**（Keynote，Maxime Chevalier-Boisvert，49:24，[视频](https://www.youtube.com/watch?v=X0JRhh8w_4I)）给出的不是"YJIT 很快"，而是它的度量方法：

- 基准分三层：headline 档用不是团队自己写的 gem，micro 档做微基准，other 档放 optcarrot 这类程序；跑基准要求裸机、关 turbo boost 和 ASLR、绑单核（`22:34`–`27:41`）。
- 墙钟时间噪声大，所以看 `--yjit-stats` 里的 `ratio_in_yjit`——有多少 YARV 指令是在 JIT 代码里执行的；`send` 是最大的退出原因（`28:28`–`31:51`）。
- 生产数字：Shopify Storefront 有 220+ gem、4.5M 站点、75M req/min、1.27M req/s、$197B GMV，YJIT 端到端加速从 2023-01 的 6% 走到 18%（`32:44`–`36:06`）。调用阈值设到约 1000，因为 Shopify 每 15 分钟部署一次，warmup 窗口很短（`39:26`–`39:52`）。
- 内存治理：`mmap` 一大块 `PROT_NONE` 保留区，用的时候再 `mprotect`，加上 Ruby 3.2 的 code GC；每个 YJIT 上下文的 `ctx` 是 29 个不含指针的字节（`41:04`–`46:41`）。Ruby 3.3 才有 `--yjit-pause` / `RubyVM::YJIT.resume`。

**Fitting Rust YJIT into CRuby**（Alan Wu，[视频](https://www.youtube.com/watch?v=GI7vvAgP_Qs)）讲的是另一种工程现实：把 YJIT 从 C 迁到 Rust 之后，性能不是主要矛盾，"融入"才是。

- 构建从源安装现在需要 Rust 工具链；增量开发用 `make` + `cargo`，release 直接 `rustc` 从头编（`10:54`–`12:00`）。
- C 语义和 Rust 不是一一对应：`argc` 是有符号 `int`，`-1` 表示可变参数（`15:11`–`17:32`）；Rust 用 `usize` 索引、整数不隐式转换；`&mut T` 的独占规则表达不了 JIT 保留的图。
- 结论：`RefCell` 把检查推到运行时、还要手算约束、费内存，所以只能局部 `unsafe` 换回灵活性（`18:25`–`26:26`）。

<details markdown="1">
<summary>English · 1. 2023: production YJIT is measurement, memory and Rust boundaries</summary>

**Optimizing YJIT's Performance (keynote)** is about methodology: external gem benchmarks, `ratio_in_yjit` instead of noisy wall-clock time, bare-metal pinned runs with turbo boost and ASLR off, and production numbers (75M req/min, 1.27M req/s, $197B GMV, 6% → 18% end-to-end). Memory hygiene uses `mmap` + `PROT_NONE` + on-demand `mprotect` plus code GC; the JIT context is 29 pointer-free bytes. The call threshold is ~1000 because Shopify deploys every 15 minutes.

**Fitting Rust YJIT into CRuby** is about integration: C's signed `argc` (`-1` for varargs), `usize` indexing, `&mut T` exclusivity that cannot express retained graphs, and `RefCell`'s runtime and memory cost, which leaves localized `unsafe` as the answer.

</details>

## 二、RJIT：把"怎么写 JIT"做成教程

**Ruby JIT Hacking Guide**（Takashi Kokubun，[视频](https://www.youtube.com/watch?v=mlcQ8DErvVs)）介绍了 Ruby 3.3 的 RJIT：纯 Ruby 写 JIT，替换掉依赖外部 C 编译器的 MJIT，同时给第三方一个受支持的自定义 JIT 入口（`1:49`–`3:51`）。

三个可以直接试的开关与 API：

```bash
# 构建时带 Rust 会启用 YJIT；运行时显式开
ruby --yjit -e 'p RubyVM::YJIT.enabled?'

# RJIT 的调试入口：先暂停，加载自定义 JIT，再恢复
ruby --rjit-pause -e 'p RubyVM::RJIT'

# 看 YJIT 为每个方法生成的机器码（2025 deopt talk 里也用它）
ruby --yjit --yjit-dump-disasm -e 'puts 1 + 2'
```

talk 里最值钱的不是编码表，而是三个坑：

1. **side exit 要和热代码分开**。MJIT 慢的一个原因是把太多代码塞进同一批内存页；把溢出路径放到另一页，JIT 可以忽略兼容性、把其他情况都委托给解释器（`17:04`–`20:45`）。
2. **方法/常量重定义必须让已编代码失效**，CME invalidate 钩子就是常量内联的前提（`20:48`–`22:37`）。
3. **寄存器分配要分层**。Ruby 3.3 把栈操作数放进 `esi`/`edi`，局部变量仍留在内存，因为 `binding` 和 `debug_inspector` 会读它们（`22:42`–`27:36`）；`yield` 需要 polymorphic inline cache，按块 split 才能去掉检查。

<details markdown="1">
<summary>English · 2. RJIT: making "how to write a JIT" a tutorial</summary>

RJIT is a Ruby-written JIT replacing MJIT and giving third parties a supported hook (`--rjit-pause`, `RubyVM::RJIT.resume`). The real lessons are side-exit layout (keep cold overflow paths on separate pages), invalidation on method/constant redefinition (CME invalidate), and layered register allocation: Ruby 3.3 puts stack operands in `esi`/`edi` while locals stay in memory because `binding` and `debug_inspector` read them; `yield` needs a polymorphic inline cache, split per block to avoid the check.

</details>

## 三、2024：消灭 side exit，Rails 快 1.7–1.8 倍

**YJIT Makes Rails 1.7x Faster**（Takashi Kokubun，[视频](https://www.youtube.com/watch?v=osK8F__0FVI)）是这条线里最实用的一场：标题说 1.7×，当天数据是 1.8×（`0:21`–`0:26`），Shopify Storefront 生产约快 17%（`2:11`–`2:19`）。

机制上有四件事：

- **side exit 截断整个已编译区域**。遇到不支持的指令（例子是 keyword rest pattern）时，YJIT 退出后方法剩下部分都不再编译，JIT ratio 只有 33%（`9:09`–`9:57`）。
- **调用解释器自己的 `vm_sendish`**。借 MJIT 的思路，不再从 `send` 退出，而是调用解释器的 send 实现，让后面的 `dup` / `setinstancevariable` / `leave` 继续编译，ratio 从 33% 到 100%（`11:44`–`13:04`）；生产覆盖率约从 90% 到 99%（`13:09`–`13:36`）。
- **megamorphic 与异常处理器也能编**。缓存链满了不再结束编译；异常在 Ruby 里是控制流（`break` 用 `throw` + catch table），3.2 异常处理器覆盖约 60%，3.3 能到 100%（`14:02`–`19:38`）。
- **寄存器分配**。栈值不再每条指令经 VM 栈内存中转（`20:09`–`21:49`）；局部变量寄存器化在 3.4 合并，并用钩子在 `Kernel#binding` / `Proc#new` 把环境逃逸到堆时重新同步（`22:06`–`23:19`）。

怎么开也有标准答案：Ruby 3.3 起可以用 `RubyVM::YJIT.enable`，Rails 7.2 会生成一个调用它的 initializer，于是 YJIT 成为事实上的生产默认（`3:14`–`4:16`）。`--yjit-exec-mem-size` 在 3.3.1 默认 48 MB（3.3.0 是 64 MB），但每个代码对象的元数据还会额外占 64–96 MB（`4:57`–`6:33`）。

<details markdown="1">
<summary>English · 3. 2024: eliminating side exits, Rails 1.7–1.8× faster</summary>

The headline speedup came from eliminating side exits. Unsupported instructions truncated the compiled region (JIT ratio 33%); borrowing MJIT's idea of calling the interpreter's `vm_sendish` lets the rest of the method compile (33% → 100%), lifting production coverage from ~90% to 99%. Ruby 3.3 also compiles past megamorphic inline-cache chains and compiles exception handlers (~60% → 100% coverage), and a stack-operand register allocator removes per-instruction memory traffic; local-variable registers follow in 3.4 with re-sync hooks for `binding`/`Proc#new`. `RubyVM::YJIT.enable` exists from 3.3 and Rails 7.2 calls it from an initializer; `--yjit-exec-mem-size` defaults to 48 MB in 3.3.1 while per-code metadata can add 64–96 MB.

</details>

## 四、2025：deoptimization——能随时退回解释器才敢投机

**Deoptimization: How YJIT Speeds Up Ruby by Slowing Down**（Takashi Kokubun，[视频](https://www.youtube.com/watch?v=bvK86pmU-Oc)）系统讲了 JIT 的"撤销"机制。基准上 YJIT 约是解释器的 2 倍，Shopify 最高流量 storefront 平均 18%、某个区域 33%（`2:47`–`4:32`）；`--enable-yjit=dev` 的 `ruby -v` 会显示 `+YJIT dev` 并能开 `--yjit-dump-disasm`（`6:09`–`6:57`）。

重要的是它怎么处理 Ruby 的动态性：

- **常量内联可撤销**。`Foo = 1` 被内联成机器整数 3（`(n << 1) | 1`）；重定义常量时把那条指令改写成 `jmp` 到 trampoline，重新进入解释器（`7:23`–`9:15`）。
- **line TracePoint 是 JIT 的敌人**。它能在字节码之间改局部变量，所以打开后数千处代码都被迫写成跳到解释器的 side exit（`10:00`–`11:10`）。
- **binding 会读取任意调用者栈帧**。Ruby 3.4 因此把局部变量放寄存器，并在 `binding` 物化时丢弃已编代码（`11:30`–`13:13`）。
- **单例类会悄然改变方法查找**。在 String 上定义单例方法可能让假定的 `String#+` 失效；3.4 追踪 String/Array/Hash 的单例类创建，跳过类型检查、出现时再失效（`13:17`–`16:21`）。
- **内联跳过压帧会破坏 backtrace**。`String#setbyte` 内联后非法索引的 backtrace 错了；lazy frame 用程序计数器做 key，记录 receiver 的栈位置与方法项，多态调用点就 side exit（`16:24`–`20:12`）。
- **C→Ruby 调用很贵**。纯 Ruby `Array#each` 微基准更快、规模上更慢，所以只在 YJIT 开启时才把 C 版换成 Ruby 版，并用 `Primitive.attr! :c_trace` 标记 C 入口，让 backtrace 仍显示 `-e` 而不是内部 Ruby 文件（`20:14`–`25:56`）。

<details markdown="1">
<summary>English · 4. 2025 deoptimization: speculation is safe only if it can fall back</summary>

YJIT is ~2× the interpreter on the Rails benchmark and 18% average / 33% in one storefront region. Its revocation machinery covers: constant inlining rewritten to a `jmp` trampoline on redefinition; line TracePoints that force thousands of interpreter side exits; Ruby 3.4 keeping locals in registers and discarding code when a binding materializes; singleton-class creation on String/Array/Hash invalidating assumed operations; lazy frame pushes keyed by program counter to keep backtraces right after inlined C calls; and a Ruby `Array#each` used only under YJIT because C→Ruby crossing is costly, with `Primitive.attr! :c_trace` keeping backtrace labels honest.

</details>

## 五、2025–2026：ZJIT 的 SSA 路线与"中等有效"的现状

**ZJIT: Building a Next Generation Ruby JIT**（Maxime Chevalier-Boisvert，[视频](https://www.youtube.com/watch?v=1CCDuRW0OLk)）解释了为什么要推倒重来：YJIT 的收益在递减，简单循环仍比 JavaScript 慢一个数量级；ZJIT 用方法级编译 + SSA IR + 标准 pass，目标是能用 20 年的 CRuby 编译器（`10:43`–`15:00`）。YARV 是 CISC 风格、指令大，对解释器好、对 JIT 不友好，所以 ZJIT 先把 YARV 降到 SSA HIR/LIR，再生成机器码（`16:08`–`18:35`）。

两个具体设计：

- **JIT-to-JIT 调用走 CPU 的 `call`/`ret` 与 C 栈**，只在退回解释器时付代价；递归 fib 上 YJIT 约解释器的 10 倍，ZJIT 再快约 60%（`19:51`–`22:13`）。
- **可序列化机器码**。99.99% 的部署代码没变，如果把编译结果落盘、启动时用迷你链接器修指针，就能免掉部署后的 warmup，也让更高优化档变得划算（`22:53`–`25:11`）。

**The design and implementation of ZJIT & the next five years**（Max Bernstein，[视频](https://www.youtube.com/watch?v=ypRKTCHnrtc)）是 2026 年的进度检查。关键事实：

- 编译前解释器先收集类型与对象 shape，假设失效就退回解释器（`2:19`–`2:39`）。
- 对 `initialize` 连续设置 `@a/@b/@c`，HIR 会插 shape 检查、写屏障和一串 shape 转换；计划直接跳到最终 shape、去掉中间 shape-ID 的存储（`5:44`–`7:08`）。
- 常量折叠已能工作：`1 + 2` 折成 `3`，ivar 访问变成直接槽位 load，store-to-load forwarding 去掉重复 load（`16:40`–`17:11`）。
- **但 C 内建挡住大收益**：`[1, 2].min` 退化成对 `Array#min` 的 C 调用并分配数组（`12:41`–`13:45`）；`Array#include?` 的计划是改写为 Ruby 再内联、展开两元素循环并常量折叠；`Range#each` 是一大坨 C 代码，JIT 无法推理（`14:26`–`16:01`）；`Struct.new`/`initialize` 仍走 C 调用，所以分配还不能标量替换（`19:00`–`19:12`）。
- 想要运行时配合的三件事：**无 C 调用的分配**、**后台线程编译 + 惰性指针切换**、以及更丰富的类型事实（`24:27`–`24:39`）。

<details markdown="1">
<summary>English · 5. 2025–2026: ZJIT's SSA route and "medium effective" reality</summary>

ZJIT abandons YJIT's lazy basic block versioning for a method-based SSA IR with standard passes, aiming for a CRuby compiler that lasts 20+ years. YARV's CISC-style instructions suit the interpreter but not a JIT, so ZJIT lowers to SSA HIR/LIR first. Two design bets: JIT-to-JIT calls use the CPU `call`/`ret` and C stack (recursive fib ~60% faster than YJIT), and serializable machine code would skip warmup after redeploy and justify higher tiers.

The 2026 status talk shows constant folding, shape-specialized ivars and store-to-load forwarding working, while C built-ins block bigger wins: `[1, 2].min` still calls `Array#min` and allocates, `Range#each` is a mass of C code the JIT cannot reason about, and `Struct.new`/`initialize` still prevents scalar replacement. ZJIT wants allocation without a C call, background compilation with lazy pointer swap, and richer type facts from the runtime.

</details>

## 六、2026：lite frames——方法调用从约 40 次写压到 3 次

**Lightning-Fast Method Calls with Ruby 4.1 ZJIT**（Takashi Kokubun，[视频](https://www.youtube.com/watch?v=diUK3OmCTF0)）把方法调用的开销拆到了内存写层面：

| 路径 | 内存写次数 | 说明 |
| --- | --- | --- |
| 解释器调用 | 约 40 | env（method entry、block handler、flags）、control frame（PC、SP、iseq、self、EP、block code、jit_return）、线程 CFP 指针（`8:57`–`9:07`） |
| YJIT（3.3 栈操作数 + 3.4 局部变量寄存器化） | 12 次写 + 2 次寄存器写 | `10:10`–`11:08` |
| ZJIT（lite frames 前） | 10 次写，但同时写 VM 栈和 C 栈 | 调用者变深后退化，可能比 YJIT 慢（`15:20`–`16:52`） |
| ZJIT lite frames | 3 次 | 复用未使用的 `jit_return` 槽位存 `zjit_frame`，元数据惰性物化（`21:04`–`22:46`） |

早期结果：少 side-exit 的基准约 **+2%**，方法调用微基准约 **+5%**，仍有约 10% 的 profile 周期花在帧写入代码里（`25:19`–`26:26`）。这场也顺带确认了 Ruby 4.0/4.1 的版本策略：YJIT 停止开发，只保留 `--yjit`；ZJIT 从 Ruby 4.0 起单独演进（`2:51`–`3:03`）。另外 Kokubun 提到 Ruby 4.0.3 本周发布，含一个只影响 `Marshal.load` 不可信数据的 ERB 安全修复（`0:36`–`0:44`）。

<details markdown="1">
<summary>English · 6. 2026 lite frames: from ~40 writes per call to 3</summary>

The interpreter does ~40 memory writes per call (env, control frame fields, thread CFP pointer). YJIT with stack-operand and local-variable register allocation gets to 12 writes + 2 registers. ZJIT before lite frames does 10 writes but spills to both the VM stack and C stack, degrading as callers deepen. Lite frames reuse the unused `jit_return` slot for a `zjit_frame` and materialize metadata lazily, cutting the total to 3 writes. Early results: ~2% on low-side-exit benchmarks and ~5% on method-call microbenchmarks, with ~10% of profiled cycles still in frame-writing code. Also confirmed: YJIT development stopped at Ruby 3.4; Ruby 4.0+ develops only ZJIT, both optional.

</details>

## 七、要做什么

| 场景 | 动作 |
| --- | --- |
| 想确认 JIT 是否真的开着 | `ruby --yjit -e 'p RubyVM::YJIT.enabled?'`；Ruby 3.3+ 可用 `RubyVM::YJIT.enable`（Rails 7.2 的 initializer 已调用） |
| 要判断 JIT 收益 | 看 `--yjit-stats` 的 `ratio_in_yjit`；`send` 是最大退出原因，`--yjit-dump-disasm` 可看单方法机器码 |
| 评估 side exit 与覆盖率 | 优先消除不支持指令引起的截断；异常处理器、megamorphic cache 与 keyword rest pattern 是常见来源 |
| 线上内存敏感 | 记住 `--yjit-exec-mem-size` 只管代码体积，元数据还要 64–96 MB；code GC 与 `PROT_NONE` 惰性映射是配套 |
| 打开 line TracePoint 前 | 准备接受大量 side exit：TracePoint 会迫使 JIT 代码跳到解释器，别在生产随手开 |
| 试 ZJIT | 2025 年 `--zjit` 已存在但不可用于生产；ZJIT 目标是无 C 调用分配、后台编译与更丰富的类型事实 |
| 关注 Ruby 4.1 | lite frames 把方法调用帧写入压到 3 次，但吞吐收益还取决于内联与反优化配合 |

<details markdown="1">
<summary>English · What to do</summary>

| Case | Action |
| --- | --- |
| Check whether JIT is on | `ruby --yjit -e 'p RubyVM::YJIT.enabled?'`; Ruby 3.3+ has `RubyVM::YJIT.enable` (Rails 7.2 calls it in an initializer) |
| Judge JIT gains | Watch `ratio_in_yjit` in `--yjit-stats`; `send` is the top exit reason; `--yjit-dump-disasm` shows machine code |
| Evaluate side exits | Unsupported instructions truncate whole regions; exception handlers, megamorphic caches and keyword rest patterns are common sources |
| Tight memory | `--yjit-exec-mem-size` bounds code only; metadata can add 64–96 MB; code GC and lazy `PROT_NONE` mappings are part of the story |
| Before enabling line TracePoint | Expect many side exits; line TracePoints force interpreter fallbacks — don't enable casually in production |
| Try ZJIT | `--zjit` existed in 2025 but was not production-ready; goals are allocation without C calls, background compilation and richer type facts |
| Watch Ruby 4.1 | Lite frames cut frame writes to 3, but throughput gains depend on inlining and deoptimization |

</details>

## 参考

- [Optimizing YJIT's Performance, from Inception to Production](https://www.youtube.com/watch?v=X0JRhh8w_4I)，RubyKaigi 2023
- [Fitting Rust YJIT into CRuby](https://www.youtube.com/watch?v=GI7vvAgP_Qs)，RubyKaigi 2023
- [Ruby JIT Hacking Guide](https://www.youtube.com/watch?v=mlcQ8DErvVs)，RubyKaigi 2023
- [YJIT Makes Rails 1.7x Faster](https://www.youtube.com/watch?v=osK8F__0FVI)，RubyKaigi 2024
- [Deoptimization: How YJIT Speeds Up Ruby by Slowing Down](https://www.youtube.com/watch?v=bvK86pmU-Oc)，RubyKaigi 2025
- [ZJIT: Building a Next Generation Ruby JIT](https://www.youtube.com/watch?v=1CCDuRW0OLk)，RubyKaigi 2025
- [The design and implementation of ZJIT & the next five years](https://www.youtube.com/watch?v=ypRKTCHnrtc)，RubyKaigi 2026
- [Lightning-Fast Method Calls with Ruby 4.1 ZJIT](https://www.youtube.com/watch?v=diUK3OmCTF0)，RubyKaigi 2026
- 字幕归档：`talks/rubykaigi/<year>/<video-id>.md`
