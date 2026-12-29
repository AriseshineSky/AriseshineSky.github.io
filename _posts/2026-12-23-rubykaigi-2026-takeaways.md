---
title: "RubyKaigi 2026 技术摘录：ZJIT 的第一年、MMTk 追平默认 GC、3290 亿请求，外加十场常青演讲"
date: 2026-12-23 08:30:00 -0600
categories: [ruby, notes]
tags: [ruby, cruby, rubykaigi, zjit, yjit, mmtk, gc, ractor, mruby, picoruby, parser, prism, rbs, typeprof, falcon, bundler, profiler, box, set]
description: >-
  RubyKaigi 2026（函馆）68 场里挑出 26 场硬货：ZJIT 的 SSA IR 与惰性帧、MMTk 从慢 2 倍追到基本持平、
  用验证型 GC 揪出 30 个写屏障 bug、Ruby::Box 的 CurrentBox 判定链、Matz 的 Spinel AOT 平均 11.6x、
  Core Set 把内存从 224 抠回 144 字节、FFX 用 FF50 魔数把类型提示走私给 ZJIT、Falcon 在 BFCM 扛住 3290 亿请求、
  Bundler 从 20 秒压到 10 秒、ext/profile 与 rrtrace 两条观测路线，外加十场往届必看的常青演讲。
---

> 素材：RubyKaigi 官方频道 `@rubykaigi4884`，全频道 941 个视频（2013–2026）。本届 **RubyKaigi 2026（函馆）**
> 上传了 68 个（5 场 keynote、1 场 Committers 圆桌、1 场 Lightning Talks + 61 场演讲）。
> 用 `yt-dlp` 拉全量清单，自动字幕转写其中 36 场（26 场本届 + 10 场往届），逐份压缩成摘录后再合并成文。
>
> **两条口径先说清楚**：
> 1. **不标时间戳**。转写拿到的自动字幕时间戳全部退化成 `[0:00]`/`[0:01]`，拿不到真实时间轴；与其标假时间，不如只给视频链接，定位靠场次标题。
> 2. **数字都是口播**。自动字幕有 ASR 错词（`T_NONE` 听成 `T9`、`Zeitwerk` 听成 `sidebar`、`Spinel` 听成 `Spinel`），
>    讲者现场自己也常改口（Matz 同页说过 11.6x 与 11.8x）。存疑处标了 `(?)`，引用前请回看原视频。

这是一份**技术摘录**，不是会议综述。颁奖、赞助、会场寒暄全部剔除；留下来的要么是机制，要么是数字。

## TL;DR

- **ZJIT 的第一年交了诚实的账**：SSA HIR + 多趟优化，canary 上 `include?`/`min`/`range#each` 仍落在 C 里无法折叠；讲者自嘲「在 optcarrot、railsbench 这种大基准上还没追上 YJIT」。**Ruby 3.4 之后停更 YJIT，Ruby 4.0 起只做 ZJIT**（§二）。
- **方法调用的胜负在「写几次内存」**：解释器一次调用要写十几处帧字段，YJIT 是 12 次内存写 + 2 次寄存器写，ZJIT 的惰性帧把它压到 **3 次**，换来 side exit 少的基准约 +2%、metacall 微基准约 +5%（§2.2）。
- **MMTk 从「慢约一倍」追到「基本持平」**：moving Immix + bump-pointer 分配 + 仿默认 GC 的 Ruby heap，把 ActiveRecord 基准从 845 ms 压到 233 ms——但默认 GC 只要 **148 ms**，内存还多 26%（§3.1）。
- **一个验证型 GC 揪出 30 个写屏障 bug**，约一半是 Ruby 4 新代码；作者 2019 年那个 `hash#transform_values` 原地改值的「经典漏屏障」也在这里被形式化（§3.2）。
- **Ruby::Box 的实现全在 `vm.c` 的 CurrentBox**：方法帧从 `MethodDefinition#box` 取，Class/Top 帧把 box 塞进原本浪费的 `specval`，`require` 期间靠 `BOX_REQUIRE` 帧标记 + `BoxLoader` 模块（§4.1）。
- **Matz 现场交出 AOT 编译器 Spinel**：Prism → 全程序类型分析 → 生成 C → `cc -O2`，`fib(40)` 10s / 1.7s / **0.23s**（CRuby / YJIT / Spinel），28 个基准平均 11.6x；明确不支持 eval、线程、`require`（§4.2）。
- **`Set` 变成核心类的账单精确到字节**：小 Set 200 → 224（先亏 12%）→ **144 字节**（省 28%），`SET_TABLE` 从 56 抠到 48 才保住 80 字节对象槽（§4.3）。
- **FFX 把类型提示走私给 ZJIT**：gem 安装期把 FFI 定义翻成 C 扩展，trampoline 偏移 4 字节处放 `FF50` 魔数 + 参数类型，ZJIT 编译时读出来直接发 `ffi_call`——`strlen` 5400 万 iter/s，首次快过手写 C 扩展（§4.5）。
- **Falcon 扛住 BFCM 3290 亿请求**，代价是三次全公司 scale test、一次全区域回滚（10 月 14 日）和自研 outbox 才把 Kafka 连接从「每 worker 一条」压下来（§6.1）。
- **往届十场常青**：Chris Seaton 的 shapes 演说（2021）、Jemma 的实现（2022）、tenderlove 的压缩 GC（2019）、Maxime 的 YJIT 首秀（2021）、Kokubun 的「Ruby 4 JIT 五道功课」（2022）、ioquatix 的 Fiber（2019）、KnuX 的 GVL 观测（2023）、Vernier（2024）、eregontp 的 TruffleRuby（2018）、Kaneko 的解析器大战略（2024）（§十）。

<details markdown="1">
<summary>English · TL;DR</summary>

RubyKaigi 2026 shipped ZJIT's first year (honestly reported: slower than YJIT on macro benchmarks), lazy frames cutting method-call frame writes from ~12 to 3, MMTk closing the gap to the default GC (233 ms vs 148 ms, still +26% memory), a write-barrier-validating GC that found 30 real bugs, Ruby::Box internals in `vm.c`, Matz's Spinel AOT compiler (11.6x average, `fib(40)` in 0.23 s), `Set` as a core class squeezed into 144 bytes, FFX smuggling type hints to ZJIT via an `FF50` magic marker, Falcon surviving 329B Black Friday requests, Bundler's 20s→10s install, and two new profiling approaches (`ext/profile`, rrtrace). Plus ten evergreen talks from 2018–2024.

</details>

## 一、这一届的地图

| 主题 | 场次 | 看哪几场 |
| --- | --- | --- |
| JIT / VM | 3 | ZJIT 路线图、ZJIT 惰性帧、ko1 的 astral（§二） |
| GC | 3 | MMTk 进展、写屏障验证 GC、Ractor-local GC（§三） |
| 语言与运行时 | 6 | Ruby::Box、Matz/Spinel、Core Set、并行 Hash、FFX、require hooks（§四） |
| 工具链 / 可观测 | 5 | Bundler 提速、ext/profile、实时观测、RBS 解析器、lexer 重构（§五） |
| 生产与并发 | 3 | Falcon 黑五、调度器、JRuby 二十年（§六） |
| 类型 | 2 | Type Guesser、TypeProf 实战（§七） |
| 边缘 / mruby | 2（另有 10 场同主题） | Uzumibi/mruby-edge、Ruby on NES（§八） |
| 发布工程 / AI | 2 | Ruby 发布流水线、LLM 自动优化（§九） |

68 场里我只深挖了 26 场，其余 42 场按标题列在文末附录——其中 `Whose Memory is it Anyway`（ZJIT 的内存模型）、`Thread-Coordinated Ractors`、`HTML-Aware ERB`、`Invariants in my own Ruby`（Monoruby）等几场按标题看也值回票价，只是当天没排进这批。

## 二、VM 与 JIT：ZJIT 的第一年

### 2.1 [The design and implementation of ZJIT & the next five years](https://www.youtube.com/watch?v=ypRKTCHnrtc) — Max Bernstein（27:13）

**一句话**：ZJIT 用高层 SSA IR 换编译期分析深度，路线图靠内联 → 逃逸分析 → 把 C 内建搬进 Ruby，目标「也许 5 倍」。

- 三段式：高层 SSA IR（HIR，保留 Ruby 语义 + 类型信息）→ 低层 IR（LIR，管数据搬运与 C 调用）→ 原生码。YJIT 追求「编译尽可能快」，ZJIT 故意多跑几趟分析与清理。
- 以 **object shape** 做特化：`initialize` 里每个 ivar 赋值原本都带 shape 检查与写屏障，HIR 能省掉中间检查并插 guard / patch point；假设失效就从 patch point 退回解释器。
- canary 对照法很直白：`[1, 2].min`、`include?`、求和循环——常量传播和 `1 + 2` 折叠已经能看，但 `min`/`include?`/`range#each` 仍落到 C 实现，`range#each` 是一大团 JIT 推不动的 C 代码。
- 在做的项目：方法内联（Kevin Menard）、轻量帧（见 2.2）、内存优化（Jacob，见附录 *Whose Memory is it Anyway*）、分配加速、FFI（见 4.5）。
- 反直觉结论：**要把 `include?`、`min/max`、`hash` 这些从 C 搬回 Ruby**，JIT 才有东西可优化；顺带提了后台线程编译 + 惰性换指针、预编译/静态类型 Ruby 等未验证方向。

**数字**：目标「也许 5x」；假设 80% 时间在 C 内建、20% 在 Ruby，则删光 Ruby 也只快 20%（讲者明说这个比例是编的）；self 从 2010 年起写 Ruby。

### 2.2 [Lightning-Fast Method Calls with Ruby 4.1 ZJIT](https://www.youtube.com/watch?v=diUK3OmCTF0) — Takashi Kokubun（29:09）

**一句话**：Ruby 4.1 的 ZJIT 用「惰性帧」把方法调用时的帧字段写入从十几次压到 **3 次**，难点变成「寄存器分配自由后如何随时定位栈与局部变量」。

- 方法调用慢，是因为帧字段要预先写满：env、控制帧（PC/SP/iseq/self/EP/block code/jit_return）再加线程指针。讲者的同一页里先算 40 次、后说 14 次，字幕自相矛盾 `(?)`。
- 现状：YJIT 在 3.3 上了栈操作数寄存器分配、3.4 上了局部变量寄存器分配，但大部分帧字段仍要写 → 12 次内存写 + 2 次寄存器写。ZJIT 原本是 10 次内存写，却同时写 VM 栈和 C 栈，调用者栈槽一多反而更慢。
- 提案（与 Alan Wu）：正常调用只写 1 个字段（复用 `jit_return` 存 ZJIT frame 指针），加 C 栈溢出与线程切换共 3 次写；元数据按需回填。
- 真正卡住的是 locals/stack：Aaron 重写的寄存器分配器让对象位置随时在寄存器与栈槽间搬家，必须记住每个对象的落点；PC/IC 协议已实现，SP/EP 与局部变量还没完。

**数字**：Ruby 3.4 后停止开发 YJIT、Ruby 4.0 起只做 ZJIT；ZJIT 部分微基准比 YJIT 快 10x/15x/40x；side exit 少的基准约 +2%、metacall 微基准约 +5%；Rails benchmark 约 10% cycles 落在可被惰性帧消除的开销上；本周发布 Ruby 4.0.3；YJIT 2023（3.1）首入、Rails 7.2 默认启用、生产期望 10–20%。

### 2.3 [The AST Galaxy to the Virtual Machine Blues](https://www.youtube.com/watch?v=Zyk5zREdX9M) — Koichi Sasada（30:32）

**一句话**：ko1 的 AST 框架 **astral** 把 C 编译器当部分求值器用，从树遍历解释器特化出专用 C 代码再编译；原型 **ABRuby** 由 1 人 + 2 个 AI agent 两周写成。

- 动机是「VM blues」：1.8 树遍历 → YARV 字节码 → 3.1 YJIT，层数越来越多，改语法要动后续所有阶段、改指令语义要跨多人协作。
- 理论依据是部分求值 + 第一 Futamura 投影；TruffleRuby 证明可行但背了整套 Java 基础设施，astral 想复用「每个平台都有的 C 编译器」做轻量版。
- 框架只要求使用者写节点定义 + 树遍历解释器；astrogen 生成 dispatcher 与部分求值器，用 Merkle hash 给子树起跨机器稳定的名字，单值节点生成专用 dispatcher 让 C 编译器内联，复合 AST 最终塌成 **3 条指令**。
- ABRuby 以 CRuby 扩展形式实现（复用 GC、正则、Bignum），为桥上自己的对象模型给每个对象加 wrapper，异常处理改成返回值风格（类似 Go）去掉 setjmp/longjmp，并加了类似 `opt_plus` 的类型特化节点。

**数字**：约 4,000 行节点定义 + 约 6,000 行 wrapper；1 人（作者）+ Claude Code + Codex，第一周几乎可用的解释器、第二周优化；Optcarrot 上 YJIT 约 4x、AOT 1.7x；AOT 编译全部源码 23 秒（Ruby 自身 4 秒），PGO 降到 10 秒；顺带试验了 RISC-V 后端。

## 三、GC：追平、验证、以及 Ractor 专属

### 3.1 [Building the Next-Generation Garbage Collector in Ruby](https://www.youtube.com/watch?v=9nL0BUC9GlU) — Peter Zhu（29:43）

**一句话**：MMTk 靠 moving Immix、bump-pointer 分配快路径和仿默认 GC 的「Ruby heap」策略，从慢一倍追到基本持平——但时间和内存都还略输。

- 默认 GC 是 mark-sweep-compact（compaction 默认关）；modular GC 把实现从 `gc.c` 拆到 `default.c`，通过 gc.c 里的 API 以共享库方式加载，MMTk 是第一个替代实现。
- MMTk 是 ANU 用 Rust 写的语言无关 GC 框架（OpenJDK/Julia/V8 都集成过）；Ruby 需要 **pinning**（C 栈上的对象不能动），所以 semi-space copying 这类算法用不了；默认 GC 完全单线程，MMTk 能并行：同周期单线程 38.5 ms、16 线程 11.9 ms（>3x），但 profile 显示大量 worker 在空转。
- 三项改进：**moving Immix**（标记时即移动、只压最碎的 32KB block）、C 绑定层的 **bump-pointer 分配快路径**（省掉进 Rust 的函数调用，字符串分配约 +4%）、**Ruby heap**（仿默认 GC 的堆增长策略，替掉过于激进的 MemBalancer）。
- 差距说得很直白：ActiveRecord 基准 845 ms → 233 ms（约 3.6x），**默认 GC 只要 148 ms**；内存 77 → 86 MB，默认 68 MB（比默认多约 26%）；RailsBench 耗时减半但内存多约 18%，合计仍差约 27%。
- 下一步：Sticky Immix（现在每次都是 major GC，无法只扫年轻对象）、更细的并行工作包、把 `malloc` 缓冲区改成 GC 对象、让 YJIT/ZJIT 内联分配快路径。

**数字**：槽位只能是 40 字节的 2 的幂（40/80/160/320/640），MMTk 支持任意大小；Ruby heap 目标 60% 占用 / 40% 空闲、GC 后至少留 20%、最多允许 65% 空闲；去年约慢 2 倍，今年接近持平。

### 3.2 [A Write Barrier Validating GC for Ruby](https://www.youtube.com/watch?v=0avLqPbQO1k) — John Hawthorn（27:51）

**一句话**：作者用 modular GC API 写了一个「逐个对象核对写屏障」的验证型 GC，在完整测试套件里找出并修掉 **30 个真实 bug**（约一半是 Ruby 4 新代码）。

- 开场是真事：他 2019 年优化 `hash#transform_values` 改成原地改值，随 Ruby 2.7 发布，三个月后 Alan 才发现特定指令序列会 `try to mark T_NONE`（字幕误作 `T9` `(?)`）崩溃——而且要等下一个 GC 周期才炸。
- 设计：先拍引用快照，再记录之后的写屏障，验证时重扫对象引用；既不在快照里也没被屏障记录的引用就是漏屏障。先用只 malloc 不释放的 epsilon GC 把 API 跑通，最后换成最朴素的 mark-sweep 才能跑完整测试套件，还意外白拿 ASAN 级别的内存安全检测。
- 两个容易被忽略的语义：**grace period**（新分配对象到下一次分配前的字段填充不需要屏障）与 **过早写屏障**（屏障在引用可达之前触发，GC 插进来会丢引用，需再加 dirty 状态复查，开销大所以 opt-in）。
- 副产品：`String`/`Array` 的 class 字段不写屏障（类几乎永生，硬编码忽略）；`hash/table` 扩容那「百分之一」会分配的场景想加 `gc_may_allocate` 注解（尚未实现）。

**数字**：约 60 个 GC API 函数；`make test-all` 约 1.5 分钟；修复 30 个 bug；分代 + 增量 GC 自 Ruby 2.0 起（讲者称分代约带来 10 倍收益）；演讲当天合入并尽快上 CI。

### 3.3 [Million-Agent Ruby: Ractor-Local GC in the Age of AI](https://www.youtube.com/watch?v=aStK7eUy3sI) — Justin Bowen（29:15）

**一句话**：用 Ractor 原生 Agent 框架 RAgents 演示 Ruby 4 的 Ractor port，论证「IO 等待交给 async、CPU 型工具调用交给 Ractor」。

- 区分得很清楚：线程与 fiber 支撑 async/Falcon，**Ractor 才是不经 fork 的真并行**；Ractor + fiber 的诉求是让数据竞争「响亮失败」而不是悄悄坏数据。
- Ruby 4 的 Ractor **port** 取代 Ruby 3 的旧消息接口（破坏性变更）：`spawn`/`send`/`receive`/`collect` + port 所有权；跨 Ractor 共享分三类——shareable（冻结按引用）、copy（可变数据深拷贝）、move（转移所有权）。
- 框架把 message 与 context 冻结、工具定义作为 Proc 共享，于是跨 Ractor 传参不用序列化；支持多 Agent 扇出汇回与流式 token。
- 判断很克制：不少 gem 还不 Ractor-safe，别明天就把 Rails 切过去，可以先拆出 Ractor-safe 的后台任务。**Ractor-local GC 仍在开发中、未进任何生产版 Ruby**；现场跑分数字在逐字稿里没出现 `(?)`。

## 四、语言与运行时：今年真正落地的东西

### 4.1 [The Journey of Box Building](https://www.youtube.com/watch?v=v_ZyGfyZXCY) — Satoshi Tagomori（48:39，Keynote）

**一句话**：Ruby 4.0 的实验特性 Ruby Box（原 Namespace）如何落地，主讲 `vm.c` 里「当前在哪个 box 执行」的判定链。

- 入口是 `Ruby::Box`，默认关闭，要 `RUBY_BOX=1` 启动；用途是隔离应用、库与 monkey patch（测试里只把要打补丁的用例放进 box；单进程内做 v1/v2 响应对比甚至蓝绿发布）。
- 组成三块：按 box 保存类与方法定义、在 box 内加载脚本与扩展库、管理并检测当前执行所在的 box。前两块在前两年讲过，这次讲第三块 **CurrentBox**。
- 判定规则：C 层先回找最近的 Ruby 帧，再沿 `prev_ep` 找到最近的局部作用域取 box；`MethodDefinition` 新增 `rb_box_t box` 成员，方法帧直接从 MethodEntry 追溯；**Ruby 4.0 起 Class/Top 帧把 box 存在 `specval`**——这些帧不可能传 block，原来的 block handler 槽位是浪费。
- `require` 期间 CurrentBox 还不能切，于是引入 **LoadingBox**：在 box 的 `require`（Cfunc 帧）上打 `BOX_REQUIRE` 帧标记，回溯到该帧用其 self 判目标；为绕开 RubyGems 覆盖过的 `require`，每个 box 创建时把 `BoxLoader` 模块 include 进该 box 的 `Object`。
- 时间线本身就是一条产品史：2023 年 RubyKaigi 上 shioyama 的 Multiverse Ruby 演讲（Day Zero）→ Day 11 首个 POC commit → Day 46 提 proposal → Day 78 在松江首讲 → Day 166 拿到 Ruby Association grant → 2 年 227 天后（去年圣诞）Ruby 4.0 发布。

**数字**：`env` 的 flags 共 32 位（16 位 frame magic = 15 位帧类型 + 1 位校验、8 位 frame flags、4 位 env flags、1 位让 GC 忽略的 tag）；讲者开发时每天看到约 10 次以上 `bug!` 崩溃报告；Sakura Internet 现有 3 位 Ruby committer。

### 4.2 [Matz Keynote](https://www.youtube.com/watch?v=frA3kqm1-rA) — Yukihiro "Matz" Matsumoto（55:34）

**一句话**：Matz 不谈语言规范，交出了新的 Ruby AOT 编译器 **Spinel**——一个多月里被 AI 写出来、能自举、28 个基准平均约 11.6 倍，同时坦白列出它离「能编译真实程序」还差什么。

- 前半场是 AI 如何改变他的干活方式：mruby 维护约 16 年、多年不提交 CRuby；去年 6 月起把 Emacs 封存，只用 Claude Code / CODEX 写代码，自己只出主意、定方向、挑毛病。他说以 Opus 4.5 为界模型「比自己聪明约 1.5~2 倍」，并重申「**永远不给 Ruby 加类型声明**」。
- 顺带被 AI 清掉的小 TODO：用 C 重写 mruby 的 `Set`（他一行 C 没写，只逐行 review）；Karatsuba 大整数（2024 年用 ChatGPT 折腾一个多月算错、更慢、更耗内存，今年换 Claude 15 分钟搞定，还顺手提议 Toom-3）。
- **Spinel**：Prism 解析 → 全程序类型分析 → 生成 C → `cc -O2` 编译成原生二进制，只依赖 libc/libm，自身用 Ruby 写且能自举。3 月 16 日动工，v1 约 18,000 行 C、两周跑通 Hello World 与 Fibonacci；v2 改写成 Ruby 用 2 天；v3 限定 Ruby 子集 1 天达到同等水平。
- 边界很硬：**不支持 eval 家族、线程与 Mutex、Shift_JIS 等编码（只 UTF-8/ASCII）、`require`**（但 `require_relative` 可以），元编程受限，Rails 现在编不了；定位是与 JIT 互补。「`hello.mrb` 只有 92 字节却要 1.4MB 运行时，Spinel 生成的 hello 是 16KB」——体积论据比倍数更有说服力。

**数字**：Life Game 86.7x、Ackermann 74.8x、Mandelbrot 58.1x、Fibonacci 34.2x、N-Queens 30.4x、Takeuchi 28.8x；数据结构 red-black tree 22.6x、splay tree 13.9x、Huffman 9.8x；实用向 JSON 10.1x、模板 6.2x、CSV 3.7x、word count 2.9x；现场 `fib(40)` 10s / 1.7s / 0.23s，Mandelbrot 3s → 0.094s；74 tests / 55 benchmarks，MIT，`github.com/matz/spinel`。

### 4.3 [Implementing Core Set](https://www.youtube.com/watch?v=f9bNhx9nIvc) — Jeremy Evans（28:51）

**一句话**：`Set` 从「Hash + 一堆 `true`」变成 Ruby 4.0 的 C 核心类：大 Set 省 1/3 内存、修掉 `add?` 的并发 bug，小 Set 的内存一点点抠回 80 字节槽。

- 历史：1.8.0 起是标准库（内部一个 Hash，value 全是 `true`），3.2 起自动加载，4.0 才真正写成 C 核心类。旧实现两个问题：每个元素的 value 槽纯浪费（大 Set 多占 **1/3** 内存）；`add?` 先 `include?` 再 `add`，两次查表且并发下可能都返回 `self`。
- 新结构 `SET_TABLE_ENTRY`/`SET_TABLE`：改动里约 1/3 是复制改造 hash 表函数（改前缀、换类型、删 value 相关），2/3 是用 C 重写 `Set` 方法，`add?` 变成单次 `set_table_insert_wb`（C 函数不释放 GVL，天然线程安全）。
- 代价是行为差异：冻结 Set 上调 `add?` 现在总抛 `FrozenError`（标准库只在元素不存在时才抛）；`Set` 内部对未冻结字符串 key 做冻结副本那套逻辑被证明无人依赖后删掉（进 4.1）。
- 内存账本：用 `embeddable` 类型标志 + variable width allocation 把表头嵌进对象槽；`WB protected` 标志要求所有写入走写屏障，入口只有 `set_table_insert_wb`，但 `set_initialize_copy`（`dup`/`clone`/`collect!`/`replace`）漏了一次，被 John Hawthorn 发现并用 `rb_gc_writebarrier_remember` 补上。

**数字**：标准库 40 + 160 = 200 字节；初版核心 88 + 64 = 224（反而贵 12%）；type flag 塞进类型指针低 2 位省 8 字节 → 80 字节槽、80 + 64 = 144（省 28%）；后来因 `T_DATA` 函数指针低位可能非零改用 general flags，Sean 把 bins 指针挪到 entries 之后把 `SET_TABLE` 从 56 压到 48 才保住 80 字节槽。兼容层 `Set::SubclassCompatible` + `Set.inherited` 钩子，新代码可继承 `CoreSet`。

### 4.4 [Making Hash Parallel, Thread-Safe and Fast!](https://www.youtube.com/watch?v=wX_FkKkFWmY) — Benoît Daloze（24:30）

**一句话**：TruffleRuby 加第四种存储策略 + layout lock，让 Hash 线程安全、读写并行，而单线程路径一行不改、零开销。

- 为什么非做不可：Hash 线程安全没有正式规范，但 CRuby 实际是——16 线程各写 1000 个 key 的 demo 在旧版 TruffleRuby/JRuby 上会丢写甚至崩；RubyGems 的 `tabs_for_name` 与 Psych 的 default proc 缓存都依赖它，又不能引入不随 Ruby 发行的 concurrent-ruby。
- 方案：empty / packed（≤3 项，不需要线程安全）/ buckets 之外新增 **concurrent** 策略，只在 Hash 变成多线程可达的那一刻切换（此时仍只有一个线程持引用，切换安全）；结构是桶数组 + 每桶无锁单向链表（2001 论文）+ 保序无锁双向链表（2005 论文）。
- 锁的选择：桶数组用 **layout lock**（Cohen & Petrank 2017）——读是乐观执行后查标志位，遇 layout change 重试；写时给自己打「正在写」标记防打断；`compare_by_identity` 这种整表 rehash 才独占。mutex 让并行归零、读写锁让写不并行，都不采用。

**数字**：65,000 key、80% 读 / 10% 写 / 10% 删、1~44 线程；layout lock 随线程扩展，44 线程约 20~22x（而非 44x）；经典单线程基准与「不安全版」无差异；97% Ruby spec；顺带的一张各家实现对照：Optcarrot 上 Ruby 4.0.2 解释器 90 fps、同版本 YJIT 300 fps、JRuby 约 225、GraalVM 约 320、TruffleRuby 约 1000。

### 4.5 [A Faster FFI](https://www.youtube.com/watch?v=UrZw_Iqfc8Y) — Aaron Patterson（31:33）

**一句话**：FFX 在 gem 安装期把 FFI 定义翻成带 JIT 提示的 C 扩展，ZJIT 直接发 `ffi_call`，于是「Ruby 调 C」第一次跑得比手写 C 扩展还快。

- FFI 是概念不是库：按 C calling convention 调别的语言（C/Rust/Zig 都行），Ruby 里的 ffi/fiddle 只是 libffi 的接口。好处是能用 Ruby 写替代实现、在 JRuby/TruffleRuby 上零转换直接跑。
- 为什么他平时不爱用：`strlen` 例子里 C 扩展快约 2.4x；Ruby→C 要把值从栈复制进寄存器（`vm_insnhelper` 里备了 0~15 个参数的复制函数）、unbox、走 `call_cfunc`、多压帧；FFI 还要运行时决定转换，工作量约两倍且拿不到编译期优化。
- 去年的 Fjit（纯 Ruby 的 JIT FFI DSL）比 FFI 快近 2 倍但依赖 RJIT，而 RJIT 已不在 Ruby 里，且依赖 `rb_control_frame_t` 等内部结构——此路不通。
- 新提案 **FFX**：保持 FFI 兼容 API，gem 安装时把 FFI 代码翻成 C 扩展并把类型信息塞给 JIT；JRuby/TruffleRuby 上不编 C、退回 FFI 代码。走私手法是 `naked` trampoline：首条指令跳到真实实现，**偏移 4 字节处放 magic `FF50` + 参数类型、返回类型、函数名**；ZJIT 编译调用时读那 4 字节识别 trampoline，`dlsym` 解析真实指针，在 HIR 里建 `ffi_call` 并插参数类型 guard。

**数字**：`strlen` 基准 FFI 约 1500 万 iter/s、C 扩展约 4500 万、FFX 约 5400 万；更贴近实际的 SQLite 扩展里 ZJIT + FFX 比 C 扩展快约 1.4x；目前只支持简单类型，回调等还没做。

### 4.6 [Require Hooks: Filling the Gap in Ruby's Extensibility](https://www.youtube.com/watch?v=QhIX0X-lfBA) — Vladimir Dementyev（29:09）

**一句话**：在 Ruby 里 hook 代码加载只能层层 patch `Kernel#require`，作者把加载流程抽象成三种 hook 做成通过 RubySpec 的 `require_hooks` gem，并呼吁核心给正式的 loader API。

- 生态现实：每个 Rails 应用都 patch 了 `Kernel#require`——Zeitwerk（字幕误作 `sidebar`）与 RubyGems 各自 alias 再包一层，完整应用里能叠上几十层。他参考 Perl 的 `@INC` 回调、Python 的 `meta_path`、Node 的 register hooks，把 require 画成 resolve → 已加载检查 → read → parse → compile → eval，每个箭头都是 hook 点。
- API 三种：`around_load`（读前/求值后，适合 instrumentation）、`source_transform`（source→source，Ruby Next 用）、`hijack_load`（拦全过程直接返回字节码）；都支持 include/exclude，且通过 RubySpec（只有 wrapped module 特例没实现）。现实用例已有 tapioca（把 RBS 转 RBI）、运行时 linter、类型系统、测试 mock。
- 实现叠了三套机制：patch `Kernel#require`；MRI 独有的 `load_iseq` 回调（bootsnap 已占用且无法链式，所以还要第三种 bootsnap patching）；`around_load` 其实是先编译求值再返回空 instruction sequence 骗过 Ruby。
- 性能真相：走 `load_iseq` 时开销几乎为零（12,000 文件）；走 `Kernel#require` 路径则明显，因为 `$LOADED_FEATURES` 只是数组，查重是 `include` 线性扫描，改它还会触发 CRuby 索引失效；JRuby 在 2,000 文件时已经明显退化。

**数字**：3 种注入机制、3 类 hook；配套发布 `require_profiler`（用 flame graph 看 boot 阶段谁加载了什么）；路线图是把 `loaded_features` 做成一等对象，再引入 Ruby loader 命名空间。

## 五、工具链与可观测性

### 5.1 [Faster Bundler, Happier Developers](https://www.youtube.com/watch?v=5VxrqvwUy6g) — Edouard Chin（28:50）

**一句话**：Bundler / RubyGems 用一串定点微优化（版本比较、并行 git clone、连接池、安装调度、全局 gem 缓存）把新 Rails 应用的 `bundle install` 从 20 秒压到 10 秒。

- 起点是度量：新 Rails 应用要下 125 个 gem、36 MB，按讲者网速 2 秒能下完，但 `bundle install` 花了 30 多秒。
- 最热的是 RubyGems 的 `<=>`：约 50 行、多重循环与分支，在 Shopify 超大 Gemfile 里被调用 **1400 万次**；改成实例化时生成整数 sort key、只比整数，定点基准快 5 倍以上。
- git gem 的 gemspec 原本串行拉取 → 并行 clone，10 个 git gem 从 10–12 秒降到 2 秒多；HTTP 连接池原本只有 1 个连接，所有 worker 抢锁空转，连接数对齐 jobs 后下载提速；安装调度去掉「等依赖装完才装自己」的串行等待，只对原生扩展保留。
- 新增 RubyGems 与 Bundler 共享、不按 Ruby 版本分目录的全局 gem 缓存（需 opt-in，下个大版本计划默认开）。
- 最后一个瓶颈是原生扩展编译，于是有 **CI Build Gem**：GitHub Actions 上按目标平台原生编译 → 跑测试 → 打包并验证可安装 → trusted publishing 免凭据发布，一行命令按 gemspec 生成 workflow。

**数字**：新 Rails 应用 20s → 10s；会场网络约 30s → 2.6x；40 个 git gem 快 6 倍（<2 秒）；249 个直接依赖的 AWS 基准快 37%；全部随 **Bundler/RubyGems 4.0.10** 发布（两边需同时升级）；预编译实验 13s → 3.8s。

### 5.2 [ext/profile, or How to Make Profilers Tell the Truth](https://www.youtube.com/watch?v=Mn0ohHoTmAQ) — Daisuke Aritomo（28:46）

**一句话**：现有采样 profiler 因为 `rb_profile_frames` 只遍历栈帧，对 `opt_plus` 这类特化指令「失明」；作者用「虚拟帧 + 把走栈推迟到 postponed job」补上盲区，并提议把 profiler 做成 CRuby 的 `ext/` 库。

- 现状盘点（6–7 个）：StackProf（传奇但式微）、Vernier（增长快，有 Sidekiq 集成）、PF2（作者自己的，能把 native 栈织进 Ruby 栈）、TDTraceRB/Datadog 等；共性都是每 1–10 ms 发信号，在信号处理里调 `rb_profile_frames` 走栈。
- 盲区演示：`Integer#+`、hash 查找、正则匹配被编译成特化指令（如 `opt_plus`）不建栈帧，火焰图里只剩三层 `block in main`。
- 第一招：从 PC 往前倒几个字节试解码，解出 `opt_plus` 就合成一个虚拟帧。但信号处理器里不能分配、不能缓存，一次采样花 1 ms 就能让程序慢一倍。
- 第二招：把 `rb_profile_frames` 劈成两半——信号处理器只记 CFP 与 PC 并触发 postponed job，真正走栈延后到安全点，于是可以按 CFP 查表缓存；代价是轻微 safepoint 偏置与少数只能丢弃的样本。
- 更长的战线：V8 已内联 `def m; 42; end` 这类方法（帧同样消失）；Ractor 与 M:N 线程让 CPU time profiling 更重要，但内核按 native thread 计时而 Ruby 线程会迁移，需要 CRuby 发 thread migration 事件。

**数字**：采样 1–10 ms（100–1,000 次/秒）；示例 100 样本里出现 42 次就是 42%；提案 **X-profile**——像 io/socket/date/coverage 一样放进 CRuby 的 `ext/`，可用 `internal/vm.h` 等私有头，用户 API 只有 start/stop，聚合与格式（StackProf marshal、Vernier 的 Firefox Profiler、PF2 的 pprof）留给现有 profiler。

### 5.3 [Chasing Real-Time Observability for CRuby](https://www.youtube.com/watch?v=JmMyaoYLHBA) — Shintaro Otsuka（28:42）

**一句话**：把每次方法调用变成 16 字节事件，经共享内存环形缓冲区送给独立可视化进程，用「分块聚合」把依赖前序状态的栈模拟并行化，做出 3D 实时可视化工具 **rrtrace**。

- 动机：profiler 只给统计、不实时，回答不了「按下这个按钮发生多少次方法调用」；现代开发机普遍 10+ 核（演示 16 核 MacBook、家里 32 线程），CRuby 在 GVL 下只用 1 核，剩下 15 核可以拿来观测。
- 采集：C 扩展用 TracePoint（C 侧还能拿 GC enter/exit）与 InternalThreadEvent（started/stopped/resumed/suspended/exited，Windows 不可用），事件压成每事件 **16 字节**定长块。
- 传输：共享内存 ring buffer，轻量互斥 + 一次原子索引写；关键语义是**不丢事件**——buffer 满时 C 扩展等待（背压，反过来会卡住 CRuby），可视化端整批取走优先腾空。
- 并行化是亮点：栈模拟必须顺序依赖前一条事件，于是按块聚合（记下每块「没能弹出的项」与「留在栈上的项」），块内独立并行、块边界顺序合并，最后并行回放。块大小可以开到 1000 甚至 10,000。

**数字**：fib(32) 约 30 层栈；1000 万次空函数调用微基准 + ab 压 Rails 吞吐；TracePoint 与取时间戳开销很大；多线程服务器上 ring buffer 发送成本明显（怀疑 cache miss，未验证）；不支持多进程与 Ractor；为防止内存爆炸按序丢弃已处理事件，所以暂停/回退在设计上不可能。

### 5.4 [Making the RBS Parser Faster](https://www.youtube.com/watch?v=MtcjbqF02U0) — Soutaro Matsumoto（27:59）

**一句话**：新 RBS 纯 C 解析器上线被报慢约 10%，作者先修 lexer 的编码不一致（+16%），再听原作者建议把 arena 从 mmap 换成 malloc（消掉重复 page fault），最后在五个数据集上全面快过 RBS 3.9，最高 1.67 倍。

- 背景：RBS 4.0 / Steep 2.0 主打 inline RBS 声明（`inline: true`，仍实验性）与面向 coding agent 的 `steep query`（hover/definition 输出 JSON，替代多次 grep）；解析器是纯 C、不用任何 Ruby API。
- 问题定位很干净：小文件最糟——`embedded.rbs` 仅 159 字节、`fiber/error.rbs` 374 字节，慢了约 5 倍，而 inline RBS 恰恰大量调用小输入。
- 第一刀：Instruments 调用树反转后最热的是一排 lexer 函数，根因是 `RBS peek` 假设 UTF-8 算码点、`RBS skip` 按编码算字节宽，二者不一致。把编码规范对齐全 Ruby（ASCII 兼容多字节可，UTF-16/32 不可），词法不需要真实码点，多字节统一返回码点 **12523**（日文「る」，Ruby 的首字），并把当前码点与字节宽缓存进 `Lexer`。
- 第二刀：原作者提示问题可能在自定义 arena。把 mmap/munmap 换成 malloc/free 后 glibc 复用而不立即还给 OS，重复解析小文件不再反复 page fault——**profiling 里根本看不出这条**，但它是最大收益。

**数字**：每字符 `char_width` 只算一次；core RBS 解析 +16%，对比 RBS 3.9：RBS core 1.67x、小文件从慢约 10 倍反超、整体最高约 1.6x；结论是「profiler 不是万能」。

### 5.5 [Liberating Ruby's Parser from Lexer Hacks](https://www.youtube.com/watch?v=7LcqQKGXj50) — Yudai Takada（26:25）

**一句话**：用 PSR（pseudo scanner）把 parser 的 LR 状态共享给 lexer，逐层拆开 `parser.y` 里 13 位标志、约 100 处赋值的 `lex_state`；看起来的语法歧义分六层，只有最后一层是真语义问题。

- 起因：`lex_state` 是 **13 位标志、约 100 处手工维护**，长期被批评把 lexer 与 parser 绑太死；更关键的是它把语法歧义、错误压缩伪影、语义问题全塞进同一个黑盒。
- 歧义实例：同一个 `*` 可以是乘法、数组 spread、`def f *a` 的 rest 参数；`{` 可以是 hash、block、command block；`<<` 可以是左移或 heredoc 开头。
- 思路：让 parser 与 lexer 共享 LR 状态、当前规则与位置，lexer 返回 token 前先问「parser 会不会接受它」（`state_accept_token` 查 action table 的 fiber 打包表），把单向信息流变双向，理论上 `lex_state` 这一层就该消失。
- 前五层：① parser 状态本身已有答案（`def` 后只接受方法名）；② 答案被 default reduction/空规则挡住，要沿 goto 表追空归约链；③ 仍需真实 parser 栈，用宏把栈指针交给 lexer；④ token 边界依赖 parser 上下文，需 pseudo scanner（`%token_pattern` 生成 NFA→DFA，运行时 `pseudo_scan` 最长匹配，处理 `foo:` 与 `foo :`）；⑤ LALR 合并状态破坏扫描决策，要上下文分类 + 构建期 inaccuracy 检测 + 状态分裂。
- 第六层是语义残渣：`last token type` 优先级最高，因为 `x << 0` 里 x 是局部变量则左移、是方法调用则可能是 heredoc——这不是语法层能解决的。

**数字**：6 层歧义归 3 大类；结论是 `lex_state` 大部分不必要，parser.y 内部可去掉、只在 API 边界按需计算。

## 六、生产与并发

### 6.1 [Surviving Black Friday: 329 billion requests with Falcon!](https://www.youtube.com/watch?v=NMruXY3TrpI) — Samuel Williams 等（28:40）

**一句话**：Shopify 在 BFCM 前把 storefront renderer 全量迁到 Falcon，一个周末扛住 3290 亿请求，途中踩到三个差点让项目下线的坑。

- Falcon 的分层：async container 拉起 worker 进程并在失败时重启；worker 内每请求一条 fiber，等 IO 时挂起去跑下一条；supervisor 是容器内独立进程，通过 async bus（Ruby RPC）做监控；long tasks 用必须 acquire 的 semaphore 做门禁——只有 IO 密集块释放 permit，CPU 请求不释放，因此默认行为与 Unicorn 等价。
- 前提是代码 fiber-safe：一个不做 yield 的阻塞系统调用会卡死该 worker 上所有 fiber，而 `rd-kafka`（C 包 librdkafka）、gRPC 都假设「线程即执行上下文」。
- 第四次 scale test 直接 lock up，查出三件事：`rd-kafka` 在 fiber 下 segfault；1GB 默认缓冲悄悄吃内存到被 K8s OOM kill；Spanner 的 gRPC 阻塞调用加 async 延迟处理信号，导致 SIGINT/SIGTERM 都退不出去；还有 silent death——`puts` 可能拆成「数据」与「换行」两次系统调用，信号落在中间就让 controller 永远等不到换行。
- 10 月 14 日决定全区域回滚 Unicorn，限一周修完；唯一无解的是 Kafka 连接数（Falcon 把流量均分给所有 worker，于是每 worker 一条连接、随 pod 数线性爆炸），于是做了 **outbox**：每个 pod 一个进程经 HTTP 收同 pod 所有 worker 的 Kafka 消息，合并成一条连接批量发。

**数字**：3290 亿请求/周末、峰值约 142 万 req/s（85M 请求/分钟）、12 万 long tasks/分钟、1.1 亿 Kafka 连接/分钟；P99 好 14%、全 fleet Kafka 连接少 35%、两个北美区域分别少 1.5x 与 1.9x；五次 scale test；10 月 14 日回滚、11 月 14 日 outbox 全网、11 月 28 日黑五；顺带解锁了 Rack 3 迁移。

### 6.2 [Ruby's Scheduler: Improving I/O](https://www.youtube.com/watch?v=eyve2hnHaMU) — Luke Gruber（22:07）

**一句话**：Ruby 调度器是 100 ms 量子的 FIFO round-robin，会把刚做完 IO 的线程排到队尾；讲者建议 MLFQ、缩短量子或 M:N 线程，但眼下最大障碍是几乎没有调度器基准。

- 机制：每个 reactor 一套 GVL + 一条 run queue，主 reactor 里每个 Ruby 线程背后一个 native 线程；`Thread#priority` 只改量子长度，永远不能在时间片中间抢占。
- 问题示例：T1 跑 10 ms（量子的 1/10）后做 IO，响应回来时被放到队尾，要等 T2 用完剩余时间片再加 T3、T4 各自的 100 ms；而刚做过 IO 的线程很可能马上再 IO。
- 其他语言：Go 量子 10 ms，有 run next 优先级槽（IO 返回或 channel 唤醒的 goroutine 先进该槽），每核一条队列；Python 线程从 IO 回来时每 5 ms 设一次 GIL drop 请求，响应性不错但没 FIFO 公平性、抢占更频繁。
- Ruby 三条路：改 M:N 线程（用户态切换更快，从而可缩小量子）、直接缩小默认量子、或 MLFQ（新线程与 IO 唤醒进高优先级队列并可抢占，用满时间片则降级，还要周期性 priority boost 防饿死）。

**数字**：默认量子 100 ms；拟议 MLFQ 3 条队列、例子中量子 10 ms；RubyBench 最近才新增 thread 分类，一个社区调度器 PR 因无从比较数字在 GitHub 上滞留；Go 量子 10 ms。

### 6.3 [Twenty Years of JRuby](https://www.youtube.com/watch?v=DV8K8gOyc98) — Charles Nutter（45:54，Keynote）

**一句话**：JRuby 二十年亲历史，从 2004 年 RubyConf 一见钟情到 Ruby 4 时代的 10.1 发布，并用对象布局、压缩指针与真实并行说明 JVM 路线仍值得一赌。

- 2004 年 Reston 的 RubyConf 只有 65 人、门票约 50 美元，走廊里正诞生 rake 与 RubyGems，DHH 首次讲 Rails，ko1 首次在美国讲 YARV。
- 为补齐 CRuby 能力，团队自建 String 与正则引擎（移植 Oniguruma）、POSIX IO 层、FFI，并移植 OpenSSL 扩展；技术里程碑是 2008 年首个把 AST 翻成 JVM 字节码的 Ruby JIT、2011 年推动 JVM 加入 invokedynamic、以及等到 Java 21（2023 年底）才有虚拟线程——如今 JRuby 可跑数十万 fiber 并支持 fiber scheduler。
- 并行实测：Ruby 4.0 的 `opt_new` 让 CRuby 对象分配基准达 1.46x（约 +30%）；同样 JSON 解析，CRuby Ractor 在 4 性能核 + 6 能效核机器上 3.7x，JRuby 线程在 20 核服务器上拿到 **20x**。
- 首次宣布 JRuby 10.1：对象从 32 字节降到 **24 字节**（flags 4→1 字节、锁 4→1 字节），叠加自 2006 年的 compressed oops 与 Java 25/26 的 Project Lilliput（对象头 12→4 字节）；空数组 CRuby 40 字节、JRuby 曾 48 字节，填满后 JRuby 数组约为 CRuby 一半，16 位小整数可塞进对象填充位。

**数字**：RubyConf 2004 65 人 / 50 美元；JavaOne 2006 1,800 人；RubyKaigi 2007 400 人；目前仅 1 名自筹资金的开发者，呼吁 10%–20% 时间或商业支持。

## 七、类型：三种「不写类型」的做法

### 7.1 [Good Enough Types: Heuristic Type Inference for Ruby](https://www.youtube.com/watch?v=LIvRHd0XLQ0) — Sangyong Sim（30:29）

**一句话**：Type Guesser 不要求写类型，用「方法调用集合」反推常量候选并叠加类型流与 ActiveRecord DSL 支持，把推理覆盖率从 10–20% 做到约 40%。

- 立场是「不想写类型，但想用类型信息」；对照生态：Steep/Sorbet 要显式声明、质量高；TypeProf 走类型流但大型应用里变慢、误报多；Solargraph 快但 Hash/Array 无类型变量；Ruby LSP 的 Guess Type 是最简启发式（变量叫 `user` 就找有没有 `User` 类）。
- 核心启发式来自 duck typing：收集每个变量/参数上调用的方法集合，若全项目只有唯一常量能响应这套方法，就判定是它（同时调 `comments` 和 `ingredients` 的只能是 `Recipe`）。
- 细化规则：父类与子类同时候选就收敛到父类；候选 ≤3 个给 union，≥4 个回退 `Untyped`（光 `+` 就有 String/Integer/Float/Array/Set 五个）；`Object` 实例方法（`==`、`to_s`）会命中所有常量，优化前 **约 60% 的慢推理**源自此，于是计算候选时剔除。
- gem 不预建 IR：Datadog gem 约 900 个 Ruby 文件，预推理太慢且爆内存，改为启动时只收方法定义、签名先标 `Unguessed`，被问到时再重解析并缓存；DSL 走「能运行时抓就抓（`User#name` 的列名），其余手写理解 Active Record DSL」。

**数字**：3 个大型 Rails 应用上 10–20% → 约 40% 覆盖率；含 Ruby LSP 启动 20 秒以内（LSP 自身约 10 秒），热缓存 <5 秒；也做了 MCP server 给 AI 当消费者，结论是跨文件任务略有帮助但工具调用次数暴涨、是否值得存疑。

### 7.2 [Practical TypeProf: Lessons from Analyzing Optcarrot](https://www.youtube.com/watch?v=lEJINmpCwNI) — Yusuke Endoh（31:27）

**一句话**：Endoh 用 TypeProf 分析约 6000 行的 Optcarrot，把 669 个误报清到 0 只花了 122 行改动（3 行 RBS 加 1 行 Ruby 就干掉绝大部分）。

- 定位：不写类型，靠抽象解释推断并给编辑器提供错误/跳转/补全；本次新进展包括大幅增强的 Type Narrowing、跟踪 `send`、Struct 字段类型、社区贡献的 `typeprof:ignore`、无参 `super`、RBS record 类型。
- 关键点法：数据汇聚又分发的地方就是 `fetch`、`CPU_STORE`、`PEEK16` 三个内存访问方法，各写 3 行 RBS 后 **669 → 177**。这些点靠作者直觉找到，他让 Claude Code 也找了一次，几分钟内就把 CPU fetch 排在第一。
- 根因法：某数组以 `nil` 初始化、长度 4，而 TypeProf 不知道下标只可能是 1/2/3，于是认为可能读到 `nil`，一路传播成满屏 NoMethodError；把 `nil` 改成 `0` 一行就 **669 → 175**。这个根因 Claude Code 没找到——「初始化成 nil 正是没想类型时的 Ruby 写法」。
- 剩余约 170 个手工压掉：给 `attr_reader` 传符号数组动态定义方法（最后手写 Config 类 RBS）、RBS 声明 `String|nil` 但块内保证非 nil 的 `StringScanner` 场景只能 `raise if x.nil?` 当注解、`String#unpack` 用 `typeprof:ignore` 屏蔽。

**数字**：55 行修改 + 67 行新增 = 122 行；横向对比 Steep 1429 行、Sorbet 1248 行（讲者自认不完全公平，后两者只是「让 AI 放手干」未精修）；检查耗时 Sorbet 0.24 s、TypeProf 1.3 s、Steep 略低于 2 s；Sorbet 开运行时检查有 72% 开销、关掉仍 17%，另两者为 0%；TypeProf 约 95% 推理落在非 untyped；MiniGit 实验里 Ruby+Steep 比纯 Ruby 贵 2–3 倍（Python+mypy 约 1.5 倍），他推测无注解 Ruby 反而适配 AI。

## 八、边缘与 mruby

### 8.1 [Uzumibi: Reinventing mruby for the Edges](https://www.youtube.com/watch?v=ribjS3gjAVo) — Uchio KONDO（29:13）

**一句话**：用 Rust 从零重写 mruby 运行时 `mruby-edge`，再配 Sinatra 风格框架 Uzumibi，把 Ruby 应用压到约 1.2 MB / 300 KB 跑上 Cloudflare Workers 等边缘平台。

- 演示的 wasm 未压缩约 **1.2 MB**，而常见 ruby.wasm 产物约 10 MB；原因是底层不是 CRuby.wasm，而是 2024 年起开发的 `mruby-edge`——完全用 Rust 写、为 WebAssembly 从零设计。
- 为什么不直接用 mruby：mruby 依赖 `setjmp`/`longjmp` 实现异常，而 Wasm 核心指令没有 goto 等价物，常规方案要背 Emscripten 运行时并强导出一批函数。
- 2024 年在冲绳的原型只能跑 Fibonacci；2025 年初重启后补上寄存器式 VM 的 IREP、callinfo、调用栈与单例类继承链，并把 `break`/block return 也按异常展开实现；标准库与测试大量交给 AI 生成。
- 设计取舍：只实现精选 Ruby 方法，非核心能力拆 crate 并用 Rust feature flag 裁剪（「不用的不编进去」）；Cloudflare 抽象也映射到 Firestore、Pub/Sub、IAP 等 Google 服务。

**数字**：Cloudflare 产物约 300 KB（未压缩）；约 84% 的 mruby 3.4 指令 `(?)`；主要短板是异步——Wasm 调 fetch 依赖 Asyncify 会让体积约增 1.5 倍，浏览器内异步 VM 概念验证已能让 Fibonacci 在每条指令间让出控制权，但生产级异步仍是课题。

### 8.2 [Ruby on NES - how to make the smallest ruby ever](https://www.youtube.com/watch?v=ZcN3ablSUsY) — Yutaka HARA（30:02）

**一句话**：NESRuby 用 cc65 写一个只跑 mruby 字节码的后端，在只有 2KB 内存的红白机上做出能玩的 Ruby 游戏，并演示「Ruby 跑在 Ruby 写的 NES 模拟器（Optcarrot）上」。

- NESRuby 是 cc65 编译的 mruby 字节码解释器，参考 mruby/c；目前没有 GC、Array、String，但够写简单游戏。动机来自 Optcarrot：如果游戏也用 Ruby 写，就能实现「Ruby 游戏跑在 Ruby 模拟器上」。
- NES 只有 2 KB 内存，mruby 与 mruby/c 都塞不下；于是复用 mruby 前端编成 `.mrb`，只把 mruby/c 的 VM 按 cc65 能力裁剪后移植，`.mrb` 转成 C 全局数组（首字节 82），解释器主循环是巨大 `switch`。
- 小整数专用指令把 3 字节压到 2 字节，覆盖 -1 与 0–7，没有 -2 或 8 以上，取舍据说是 Matz 的直觉；游戏 API 不走类/模块，而是把 `play_sound` 等定义成顶层方法，VM 只需实现 `OP_SSEND`，按方法名 Symbol 分支。
- `Symbol` 几乎照搬 mruby/c：给符号分配整数编号以便方法查找，普通符号表带简单哈希列，内建符号表按字典序排以便二分查找。

**数字**：Famicom 1983 年发售、2KB 内存；演示游戏 RubyCatcher 源码约 70 行；按 2KB 算，一个整数约 3 字节，Bullet 对象 x/y 加类型字节约 7 字节/颗，**约 300 颗子弹就爆内存**；倾向引用计数 GC，但每对象多 1 字节计数反而降低容量。

> 同主题还有 10 场没排进这批：PicoRuby.WASM 的 Funicular、PicoRuby 的两个 MQTT 演讲、PRK Firmware + R2P2 集成、ESP32 上的多 VM「操作系统」、mruby/c 多核、mruby on C#、Z80 上的 mruby、Sega Mega Drive/Dreamcast/Wii 上的 mruby、Wireshark 里的 mruby——见附录。

## 九、发布工程与 AI

### 9.1 [Ruby Releases Ruby](https://www.youtube.com/watch?v=XqrTiUqBdhc) — Hiroshi SHIBATA（31:20）

**一句话**：Ruby 的 CI、发布脚本和分发流水线几乎全用 Ruby 写，自动化后人类只剩「何时打 tag」与「何时发公告」两个决定。

- 双轨 CI：GitHub Actions（每个 commit 约 **120 个 job**，out-of-source build）与 RubyCI（聚合日志的 Rails 应用，in-source build）；实际跑测试是 akr 用 Ruby 写的 chkbuild，统一各平台日志格式并与上次结果 diff，日志 5 年仍可读。
- 机器用 mitamae（基于 mruby 的 Chef 风工具，可编成单个二进制交叉编译）声明式管理，连 S390X、ARM64 FreeBSD 也能复现同样环境；「在哪投预算、如何最大化覆盖率」仍是人的判断。
- 发布定义：打 tag 不算发布（常删 tag 重打），把包传上 S3 并发出公告才算；2024 年最痛苦时同时维护 4 个稳定分支，5–6 个提交者从傍晚做到午夜以后、一次 5–6 小时，此后全面自动化。
- 现在人类只做两个决定，其余全自动：构建工具链在 tool 目录，跨仓库由 GitHub Repository Dispatch 触发，按下 publish 后 Docker 镜像、Ruby 构建定义、ruby-lang.org 模板一并触发；release notes 脚本用 Bundler Inline + Octokit 从 commit 里启发式提取 PR 引用。

**数字**：2022 年 9 次/年 → 2024–2025 约 14–15 次/年（1.5x），安全发布涨 2–3 倍，发布总管一次工作 1 小时以内；RubyGems/Bundler 4.0 于 12 月 3 日发布、现到 4.0.10，两周一次；4.1 计划用自写的 YAML parser 替掉 psych/libyaml（已合入 master，下载量前 5000 的 gem 全部安装通过），并把 Sigstore 签名内建进 `gem push`。

### 9.2 [Autoresearching Ruby Performance with LLMs](https://www.youtube.com/watch?v=Fi3VHbAj58o) — Nate Berkopec（27:54）

**一句话**：实测用 Pi + pi-autoresearch 自动优化 Ruby 性能后，结论是「自动研究」能跑出更快数字，却常产出无法合并的代码，真正稀缺的是可自动验证的关卡与能审查的架构师。

- 背景是 Tobi 用 auto research 让 Liquid 快 50% 的 PR（约 30 个 commit）引爆热潮；Nate 复盘发现其依据「GC 占总 CPU 74%」忽略了新进程 GC 更频繁，属错误前提，最终未合并。
- 工具侧：Pi 开源、仅 4 个内置工具、系统提示约 1,000 token（对比 Claude Code 约 20,000），可修改自身；Shopify 的 David Cortez 写了 pi-autoresearch 扩展。实验用 Sidekiq 基准，基线 21,000 jobs/s。
- 自动优化确实改出了条纹锁（1 把全局锁变 16 把，3 行代码换成约 25 行）、用 `process.clock_gettime` 替换 `Time.now.to_i`（每 job 省 20 纳秒）等改动，但总收益仅约 **1%**，而 Mike Perham 不会为这点收益接受复杂度；Sidekiq 单 job 约 1,000 µs 花在 Redis、只有 50 µs 跑 Ruby，Ruby 侧理论上限只有 5%。
- 更大的问题是审查关卡：缓存、风险、测试覆盖（很多项目仅约 5%）、抄袭、内存、合规都未被 CI 覆盖。他引用「海盗与建筑师」分工，并说「没人因为开 PR 拿钱，大家是因为合并才拿钱」。
- 用闭环替代人工盯守：Ralph loop 以构建/测试为离散关卡，auto research 以线性分数为关卡；Intercom 称 20% PR 由 Claude 自动批准并合并、单 PR 成本减半且宕机少于一年前，同时每月 token 支出达数十万美元；Puma 8 的发版脚本、changelog 与升级指南也由 LLM 生成（原发版流程 16 步手工）。

**数字**：Pi 4 个工具、1,000 vs 20,000 token；Sidekiq 3→25 行、16 把锁、20ns、约 1%、1,000µs vs 50µs、理论上限 5%；建议从自己看得懂、关卡最少的小范围开始，把验证而非生成放在中心。

## 十、往届常青：十场现在看仍然值回票价

选片标准是「今天讲的内容还没过期，或者过期了但能当历史坐标」。顺序按主题而非届次。

| 年份 | 演讲 | 一句话为什么现在看 |
| --- | --- | --- |
| 2021 | [The Future Shape of Ruby Objects](https://www.youtube.com/watch?v=RqwVEw-Rd5c) — Chris Seaton（Keynote） | shapes 的原始 pitch：把 Ruby 的三类 what-if 检查压成一次机器字比较 |
| 2022 | [Implementing Object Shapes in CRuby](https://www.youtube.com/watch?v=So-KvN3p-eE) — Jemma Issroff | 形状系统落地的施工记录，`rb_shape` 40 字节那笔账只有这里有 |
| 2019 | [Compacting GC for MRI v2](https://www.youtube.com/watch?v=HgAZsg7D_Jo) — Aaron Patterson | 压缩 GC 三年攻坚复盘：pin 位图、hidden reference、`object_id` |
| 2021 | [YJIT - Building a new JIT Compiler inside CRuby](https://www.youtube.com/watch?v=PBVLf3yfMs8) — Maxime Chevalier-Boisvert | YJIT 的第一份公开设计文档，lazy BBV 与 stub/type guard |
| 2022 | [Towards Ruby 4 JIT](https://www.youtube.com/watch?v=Cbidkl6ApMM) — Takashi Kokubun | 五道功课（常量/局部变量/ivar/方法调用/GC），ZJIT 基本逐条兑现 |
| 2019 | [Fibers Are the Right Solution](https://www.youtube.com/watch?v=qKQcUDEo-ZI) — Samuel Williams | Fiber::Scheduler 与 Falcon 的设计原稿，也是「为什么 Ruby 优化了半天还是慢」的最短一课 |
| 2023 | [Understanding the Ruby Global VM Lock by observing it](https://www.youtube.com/watch?v=rI4XlFvMNEw) — Ivo Anjo | GVL instrumentation API + gvl-tracing，做多线程调优的入门标配 |
| 2024 | [Vernier: A next generation profiler for CRuby](https://www.youtube.com/watch?v=QSjN-H4hGsM) — John Hawthorn | 当代 profiler 的默认答案，讲清了「采样 profiler 为什么会撒谎」 |
| 2018 | [Parallel and Thread-Safe Ruby at High-Speed with TruffleRuby](https://www.youtube.com/watch?v=mRKjWrNJ8DI) — Benoit Daloze（Keynote） | 无 GVL 的真并行 + 按可达性加锁的另一条完整设计参照 |
| 2024 | [The grand strategy of Ruby Parser](https://www.youtube.com/watch?v=CjYLcnlXO2Y) — Yuichiro Kaneko | 解析器的三条长期目标与「五难」清单，Prism 之后再看更清楚 |

### 10.1 形状：从提案到落地（2021 + 2022）

- Seaton 的 keynote 把「Ruby 慢」归到每步都在问 what-if：对象冻结了吗、有没有预期的 ivar、是否被多 Ractor 共享。shape 是不可变元数据、有唯一 ID，**两个不同 class 的实例只要 ivar 与 frozen 状态相同就共享同一 shape**；添加 ivar 不改旧 shape，而是沿 transition 走到新 shape，于是「形状是否符合预期」化为一次机器字比较。TruffleRuby 上读写已有 ivar 只需 **3 条机器指令**，一次 shape 检查同时校验布局与类型。
- Jemma 的实现篇给了落地数字：`rb_shape` 恰好 **40 字节**塞进一个 RVALUE；64 位机上 32 个 flag bit 存 shape ID，可容纳 42 亿个 shape（32 位机 16 bit / 65,000 个），而 Rails bench 峰值约 10,000 个、Shopify 单体约 40,000 个，远低于上限；shape 列表平均多占约 500 KB。收益端：YJIT 生成汇编少 2 条指令、把 class/class serial/embedded 三项检查合成 1 次比较、内存读 3 次降到 1 次；`VM_IVAR_INIT_SUBCLASS` 微基准快 2 倍以上，railsbench 10 次平均 +2%。
- **今天的关系**：Ruby 3.2 正式引入 shapes；2026 年 ZJIT 的 HIR 特化、YJIT 的 shape guard、MMTk 讨论移动对象时都直接吃这套布局。

### 10.2 压缩 GC：pin 位图与被压缩的 `object_id`（2019）

- 两个堆：Ruby heap 存 RVALUE（槽固定 40 字节、每页约 16 KB、槽位有 free/live/**moved** 三态），系统堆存字符串/数组缓冲区；这个补丁先解决 Ruby heap。
- 算法是 **two-finger compaction**：左右两指针向中间扫，把存活对象搬进空槽并留下 forwarding 地址，第二趟遍历所有对象更新引用。讲者估计**引用更新占整个补丁约 80% 的工作量**，因为不同对象的引用保存方式各不相同。
- C 扩展的引用布局 GC 看不到，于是有 **pin 位图**：C 扩展用 `rb_gc_mark` 标记的对象会被 pin 而不搬移；还得处理「隐藏引用」（C 扩展持有却没 mark 的引用，会让移动后的对象悬空），讲者实际遇到 2 例，其中一例是 VM 的 instruction sequence mark array。为此给 C 扩展新增三项能力：标记可移动对象、用 `rb_gc_location` 查新地址、compaction 回调，并让 `object_id` 在对象移动后仍返回原值（维护全局表，开销大且麻烦）。
- **今天的关系**：`GC.compact` 自 Ruby 2.7 可用；2026 年的默认 GC 仍是 mark-sweep-compact，MMTk 的 moving Immix 把「标记时即移动」放进模块化 GC，并用 pinning 与并行处理同一批约束。

### 10.3 YJIT 与「Ruby 4 JIT 的五道功课」（2021 + 2022）

- Maxime 的 YJIT 首秀：**lazy basic block versioning** 以基本块而非方法为单位，按运行时类型复制、特化基本块，避免昂贵的全局类型分析；再用 lazy code generation 与 deferred compilation 把编译推迟到看见真实类型之后。四个真实基准（cyclone、liquid-render、activerecord、railsbench）上始终快于解释器与 MJIT；对比之下 TruffleRuby 要预热超过 2 分钟才达到 YJIT 的性能。
- 同一场列出 CRuby 的瓶颈，一年后全都进了 Kokubun 的「五道功课」：常量要内联并在重定义时失效；局部变量想放寄存器但 `binding.local_variable_get` 会迫使 deopt；ivar 访问想把 frozen/ivar index 等 **3 个检查合成 1 次字比较**（要等 shapes）；方法调用要省掉栈帧 push/pop（→ 2026 年的惰性帧）；GC 分配想在栈上分配甚至标量替换。
- 两个「当时 vs 现在」的坐标：YJIT 当时只支持 x86-64、无 code GC，3.2 计划 3 个月内补上并用 Rust 重写；当年说 Ruby 性能距 Java 还差近 10 倍，而 2026 年 YJIT 已进 Rails 默认、主线转向 ZJIT。

### 10.4 Fiber / GVL / TruffleRuby：并发的三条历史线

- **Fiber（2019）**：可扩展性不是「解释器够不够快」而是「阻塞 I/O 等多久」——60 秒样本里 10 秒在算、50 秒在等，把 Ruby 提速 10 倍只能把 10 秒变 1 秒；一条 CPU 指令约 1 ns、网络往返数十到数百 ms，收到一个包的时间里 CPU 能执行约 1,000 万条指令。MRI 侧改动极小：拦截 `wait_readable`/`wait_writable`，把 Fiber 交给每线程一个的事件循环。基准：8 进程约 60,000 req/s，靠线程并行会被 GVL 损掉约四分之三性能；10 万个 WebSocket 意味着 10 万进程/线程、100 GB 内存。
- **GVL 观测（2023）**：Ruby 3.2 新增 C 层的 GVL instrumentation API，配 gvl-tracing 录成 JSON 丢进 Perfetto 就能看见「谁在等锁」。三个实用结论：默认量子 100 ms，10 个线程时每个线程跑 100 ms、要等 900 ms；抓一个页面的循环单跑 17 req/s，加一个纯 CPU 计数线程后 1.5 秒只完成 2 个请求（noisy neighbor）；Ractor 每个各有一把 GVL，所以 3.2 起它已非进程全局。落地建议：别堆线程（4 vCPU / 8 GB 起步是 4 workers × 5 threads）、延迟敏感端点拆走、用单线程进程对照测。
- **TruffleRuby（2018）**：Optcarrot 上 CRuby 2.0 约 28 fps、2.6 preview 2 约 41 fps、开 MJIT 到 50 多 fps，TruffleRuby 热起来 170–200 fps、无界面近 300 fps。并发路线是「按可达性只对真被多线程访问到的对象加锁」——无脑加锁会慢到 2.5 倍，按可达性加锁几乎无差；44 核机器上 shared fixed 数组线性扩到 44 倍、读 300 亿元素/秒。CRuby 后来走了 YJIT/ZJIT + Ractor，这场正好提供另一边完整的设计参照。

### 10.5 Profiler：Vernier 与「采样为什么撒谎」（2024）

- 出身是内存问题：GitHub 最大应用的 heap dump 有 600 万行、约 2 GB，`ObjectSpace.trace_object_allocations` 只给分配点、给不出栈；于是有 stack table（把每个栈折成唯一整数、复用公共前缀、重复栈同号，且调用时不分配 Ruby 对象）。
- 为什么不全用 tracing：`profile.rb` 在 Fibonacci 上慢 **500 倍**，且只膨胀 Ruby 代码导致比例失真；Vernier 只用 tracing 拿 user timing 与 GC pause 事件，其余靠 1 ms 采样。
- 两个关键机制：订阅 Ruby 3.2 的 GVL instrumentation API，在 suspended 事件记一次 backtrace，等于免费记录线程阻塞期间的位置；改由**专用 native C 采样线程**发信号收样本，因此不丢样本、能采样所有线程与 Ractor。
- 收益形态：直接看出 GVL contention——Mastodon 里一个本该很快的请求被别的线程拖成 100–200 ms；处置是拆进程、少开线程或把热点抽成短命 Ractor。**今天的关系**：2026 年 `ext/profile` 那场治的 safepoint 偏置与虚拟帧问题，正是 Vernier 当年点名的遗留。

### 10.6 解析器：Lrama 与五难（2024）

- 三个长期目标：让 LSP/TypeProf/RuboCop 拿到好用的 AST、让 mruby 等实现复用同一个 parser、让语法与解析器可维护。选 LR 是因为它有真正的形式语言与自动机理论托底；PEG 的语法错误是「所有分支都失败」的结论，很难做错误容忍。
- 为什么必须用生成器：bugs #18080（带 block 的方法调用能否写在 pattern matching 左侧）要在有/无参数、有/无括号、有/无 block、`in`/`=>` 的组合里找冲突，人算不出来；生成器还能给新语法当 linter。`parse.y` 的 BNF 比手写 `prism.c` 的 `parse_conditional` 短一个数量级。
- Lrama：用 Ruby 写的 LR parser 生成器，**Ruby 3.3 起取代 Bison**（Bison 难加特性、Windows 上难装、构建环境依赖会在发版前炸测试），拿了第 16 届福冈 Ruby 奖；它自己的解析器也已从手写换成 Racc。
- 「五难」：LR 只是其一，其余是语义分析（局部变量表、class/def 上下文）、lexer 状态（约 13 位）、BNF 太原始（缺参数化规则）、Ripper。Universal parser 的进展是「所有节点共用一个 struct」的浪费已在 master 拆开，对 Ruby 对象的依赖只剩 `ID` 与 `rb_str_vcatf` 两处。**今天的关系**：2026 年的 `Liberating Ruby's Parser from Lexer Hacks` 正是这份路线图上「lexer 状态」那一格的续集，而 Prism 成了 Ruby 3.4 的默认解析器。

## 十一、时间有限的片单

| 你关心什么 | 只看这几场 | 为什么 |
| --- | --- | --- |
| CRuby 性能主线 | ZJIT 路线图 → ZJIT 惰性帧 → MMTk → 写屏障验证 GC | 四场构成 2026 年 CRuby 的核心叙事 |
| 想理解 Ruby 4 的新东西 | Box Building → Matz Keynote → Core Set | Ruby 4.0 的三个「看得见」的变化 |
| 做 Rails / 生产 | Falcon 黑五 → Bundler 提速 → 调度器 | 全是可复用的生产经验与数字 |
| 排查性能问题 | ext/profile → rrtrace → Vernier（2024） | profiler 的三代视角 |
| 写 native 扩展 / gem | FFX → Core Set → 从 Ruby 2 到 4 的 C 扩展（附录） | 写屏障、pin、JIT 提示的实操 |
| 类型系统 | TypeProf 实战 → Good Enough Types | 一个「少写注解」，一个「不写注解」 |
| 就想看情怀 | JRuby 二十年 → Ruby on NES | 二十年与 2KB 内存 |

## 十二、局限

1. **数字全是口播**。自动字幕会吞掉限定词（「约」「最多」「在我们机器上」），讲者也常在台上改口；文中标 `(?)` 处请回看原视频。任何基准要被引用，先自己复现。
2. **字幕是机器翻译**。26 场本届演讲里有 8 场是日语（`[JA]`），它们拿到的英文字幕本身已是机翻，再压成中文至少丢两层语义；专有名词（gem 名、人名、issue 号）我按上下文回查过，仍有残余风险。
3. **没有时间戳**。自动字幕的时间轴退化为 `[0:00]`，所以本文一个时间点都没标；想定位请直接看视频或配合章节。
4. **筛选必然有偏**。68 场里我深挖 26 场、往届 941 个里挑 10 场，全凭标题 + 讲者 + 摘要判断。附录那 42 场里肯定还有被我漏掉的硬货。

---

## 附录：本届未深挖的 42 场

| 演讲 | 链接 |
| --- | --- |
| Kingdom of the Machine: The Tale of Operators and Commands / Yuichiro Kaneko @spikeolaf | https://www.youtube.com/watch?v=lNaQkFMBXXo |
| From Live Code to Sound: Building a Ruby Live Coding Engine / Yuya Fujiwara @asonas | https://www.youtube.com/watch?v=imRwJGAx0Jw |
| Lightning Talks | https://www.youtube.com/watch?v=f9yIr_PPhAs |
| TutorialKit.rb: interactive Ruby gem docs powered by Wasm / Albert Pazderin @Bakaface | https://www.youtube.com/watch?v=U4knN1xBYR0 |
| Funicular: A Browser App Framework Powered by PicoRuby.WASM / Hitoshi HASUMI @hasumikin | https://www.youtube.com/watch?v=TjXGuKeT3mk |
| Exploring RuboCop with MCP / Koichi ITO @koic | https://www.youtube.com/watch?v=MWmult98UVg |
| mruby in the 8-bit world: mruby VM for Zilog Z80 / Yuji Yokoo @yujiyokoo | https://www.youtube.com/watch?v=GTL5ADOO6pM |
| Digits, Digits, and Digits / tomoya ishida @tompng | https://www.youtube.com/watch?v=32hm8H7zGpk |
| When Can You Skip a Test? Tracking Test Impact / Andrey Marchenko @anmarchenko | https://www.youtube.com/watch?v=0CFzEAa7UZU |
| (Re)make Regexp in Ruby: Democratizing internals for the JIT / Hiroya Fujinami @makenowjust | https://www.youtube.com/watch?v=xFfcQtrgYGU |
| The Less-Told Story of Socket Timeouts / Misaki Shioi @coe401_ | https://www.youtube.com/watch?v=wXL_nLnc1TE |
| Portable and Fast - How to implement a parallel test runner / Tsutomu Katsube @tikkss | https://www.youtube.com/watch?v=sVj-LFZZ488 |
| Guide to getting started walking source codes of CRuby / Yoh Osaki @youchan | https://www.youtube.com/watch?v=s3d3jwT2tW4 |
| Building a Standalone Ruby Programming Environment / Shunsuke Michii @harukasan | https://www.youtube.com/watch?v=rAA9WOJrhQo |
| mruby on C#: From VM Implementation to Game Scripting / hadashiA @hadashiA | https://www.youtube.com/watch?v=qhwJ8knBgGQ |
| Pure Ruby Apache Arrow reader/writer / Sutou Kouhei @ktou | https://www.youtube.com/watch?v=pUPV3sIjv9I |
| Keeping Ruby Running on Cygwin / Daisuke Fujimura @fd0 | https://www.youtube.com/watch?v=p9qlx4Zh61Q |
| The future of Ruby documentation / Stan Lo @_st0012 | https://www.youtube.com/watch?v=p98EFII5kxk |
| From C to Ruby: Porting Doom / Chris Hasiński @khasinski | https://www.youtube.com/watch?v=mmAzLFtbqfY |
| Rapid Start: Faster Internet Connections, with Ruby's Help / Kazuho Oku @kazuho | https://www.youtube.com/watch?v=l7Tq2R-v7JI |
| Native Multi-Core Support in mruby/c: Enhancing Performance / Kazuaki Tanaka @kaz0505 | https://www.youtube.com/watch?v=hStUZNrT01o |
| Extreme MQTT on PicoRuby / Ryosuke Uchida @ryosk7 | https://www.youtube.com/watch?v=gi343ShQpcs |
| From Formal Specification to Property Based Test / Masato Ohba @ohbarye | https://www.youtube.com/watch?v=gOtgQwLcVzo |
| From Ruby 2 to 4: Updating a C extension for a Modern VM / Ivo Anjo @KnuX | https://www.youtube.com/watch?v=fHUbXcKBE1U |
| Back to the roots of date / ODA Hirohito @jimlock | https://www.youtube.com/watch?v=cAHT7AjqnYA |
| Ruby the Hard Way: Writing Bytecode to Optimize Plain Ruby / Samuel Giddins @segiddins | https://www.youtube.com/watch?v=Xn5NIJdnToo |
| Thread-Coordinated Ractors: The Pattern That Delivers / Maciej Mensfeld @maciejmensfeld | https://www.youtube.com/watch?v=Sr4lZctcVIg |
| HTML-Aware ERB: The Path to Reactive Rendering / Marco Roth @marcoroth | https://www.youtube.com/watch?v=R7XsvVFvaPM |
| Invariants in my own Ruby: some things must never change / @s_isshiki1969 | https://www.youtube.com/watch?v=LWLbp58RBNs |
| Writing DSL for DSL: Catch Code as It's Born with TracePoint / Andrey Novikov @Envek | https://www.youtube.com/watch?v=K_XzFQdAuKY |
| Ruby Committers and the World / CRuby Committers @rubylangorg | https://www.youtube.com/watch?v=Jyqs30IX4iM |
| Integration of PRK Firmware and R2P2 / Hayao Kimura @hachiblog | https://www.youtube.com/watch?v=E6enkG97N68 |
| ruby.wasm also enables JavaScript to call Ruby libraries. / Shigeru Nakajima @ledsun | https://www.youtube.com/watch?v=AiXgUIom-78 |
| Whose Memory is it Anyway / Jacob Denbeaux @jacob-shops | https://www.youtube.com/watch?v=A5vgsvJ8tLQ |
| Building a Modern Ruby ＜-＞ C++ Toolchain / Charlie Savage @cfis | https://www.youtube.com/watch?v=-JT-VTCKhFs |
| PicoRuby for IoT: Connecting to the Cloud with MQTT / Yuhei Okazaki @Y_uuu | https://www.youtube.com/watch?v=9oBV3arkYPE |
| Pure Intonation on Browser: Building a Sequencer with Ruby / nagachika @nagachika | https://www.youtube.com/watch?v=6Z37qNuqo4c |
| PicoRuby as a Multi-VM Operating System / Katsuhiko Kageyama @kishima | https://www.youtube.com/watch?v=5ALU6VLv6TQ |
| Blazing-fast Code Indexing for Smarter Ruby Tools / Alexandre Terrasa @Morriar | https://www.youtube.com/watch?v=4ajEC_xI-3A |
| No Types Needed, Just Callable Method Check / Daichi Kamiyama @dak2 | https://www.youtube.com/watch?v=2pFLeprL184 |
| Smalruby: Visualizing Ruby with Bidirectional Transpiration / Kouji Takao @takaokouji | https://www.youtube.com/watch?v=25FpG0PfbPY |
| Programming with a DJ Controller - not vibe coding / Masatoshi SEKI @m_seki | https://www.youtube.com/watch?v=06Kz2RxoNL4 |

## 附录：往届频道里值得再翻的场次

上面附录是本届（2026）没深挖的场次。往届 870 多个视频里，按「常被后续演讲引用」挑出来的还有这些：

| 年份 | 演讲 | 为什么 |
| --- | --- | --- |
| 2010 | [parse.y Fam Tour](https://www.youtube.com/watch?v=n2-HRsHUJ_I) — Ando Yasushi | 老版解析器导览，看 lex_state 之前先看它 |
| 2021 | [Parallel testing with Ractors: putting CPUs to work](https://www.youtube.com/watch?v=bvFj6_dulSo) — Vinicius Stock | Ractor 在测试并行里的第一次落地 |
| — | Variable Width Allocation / Modular GC / MMTk 系列（Peter Zhu、Matt Valentine-House） | 2026 年 MMTk 那场的前传 |
| — | [Whose Memory is it Anyway](https://www.youtube.com/watch?v=A5vgsvJ8tLQ)（2026）、[Thread-Coordinated Ractors](https://www.youtube.com/watch?v=Sr4lZctcVIg)（2026） | 这两场其实出自本届，列在这里是因为它们最容易被漏掉 |

---

**本次转写的 36 场**：26 场本届（§二—§九）+ 10 场往届（§十）；其余 42 场列在附录。全频道清单 941 条（2013–2026），想按年份翻可以直接用 `yt-dlp --flat-playlist` 拉 `@rubykaigi4884/videos`。
