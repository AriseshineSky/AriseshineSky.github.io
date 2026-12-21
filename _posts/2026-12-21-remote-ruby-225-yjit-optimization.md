---
title: "YJIT 的取舍：从 MJIT 的 5% 到生产环境的 16–18%"
date: 2026-12-21 05:30:00 -0600
categories: [ruby, notes]
tags: [remote-ruby, ruby, yjit, jit, performance, ruby-3-3, rails]
description: >-
  MJIT 把热点方法攒成一个 C 文件再交给系统 C 编译器，在 railsbench 上只拿到 ~5%，编译一次要几分钟；
  YJIT 改成自己发射机器码，用基本块、stub 回调和惰性版本化换到布局控制权，生产上是 10% → 16–18%。
  这篇把访谈里的机制与数字，和 Rails v8.1.3 里 config.yjit 的真实默认值放在一起讲清。
---

> 素材：Remote Ruby #225 — Optimizing Ruby JIT Compilers，[remoteruby.com/2260490/episodes/13760916](https://www.remoteruby.com/2260490/episodes/13760916)。
> 原文摘录：[Remote Ruby 技术摘录](/posts/remote-ruby-technical-notes/) · 源码对照：`rails/rails` v8.1.3（仅当引用 Rails 源码）。
> 说明：本文是单期精读；节目里的数字均为口播、未复现，正文标「口播」。

JIT 这件事最容易被误解的一点是：它不是「编译得越多就越快」。真正决定收益的是**代码被放在哪里、什么时候被编译、以及编译出来的东西还算不算数**。这三件事在 MRI 上分别对应布局控制、warmup 成本和失效（invalidation）。

一条素材说明：技术摘录里这一簇把两期 JIT 访谈合在一起写（2023 年的 #225 与 2021 年的 YJIT 介绍），所以下面涉及 MJIT 死因和基准分布的口播来自更早那期；本文按素材如实标注，不把 2021 年的数字算成 #225 的说法。

这篇按「MJIT 为什么死 → YJIT 靠什么活 → 数字为什么差三倍 → 寄存器分配器的分期 → Rails 什么时候真的打开它」的顺序走。最后一部分我把 Rails v8.1.3 的源码逐行核对过，因为「Rails 7.2 默认开 JIT」这句话在社区里流传得很模糊，而实际行为与 `Rails.env.local?` 强相关。

## TL;DR

- MJIT 的失败不是「优化不够」，而是把方法批量编译进**一个 C 文件**再交给外部编译器：railsbench 只涨 ~5%（口播），而编译一次要几分钟（口播）。
- YJIT 直接发射机器码，不经 C 编译器，于是拿回了代码布局控制权；Ruby 3.2 的 code GC 与 ARM64 支持都建立在这个选择上（@00:20:45、@00:21:35）。
- 基本块（basic block）= 无分支的指令段，任何 `if` 都会把代码切块；还没编译的路径先放一个 stub 回调，走到才编译（@00:23:04、@00:23:23）。
- 惰性版本化：没走到的分支永远不编译（@00:24:07）。所以 warmup 是真金白银——Shopify 的应用大约每 20 分钟部署一次（@00:24:27）。
- 数字要分开看：基准里 railsbench 有 ~50% 提升，生产主站渲染应用在 3.2 时约 10%，现在 16–18%（均为口播，@00:24:57、@00:25:20）。
- Rails v8.1.3：`@yjit = false`（`railties/lib/rails/application/configuration.rb:87`）→ `load_defaults "7.2"` 里设为 `true`（`railties/lib/rails/application/configuration.rb:325`）→ `load_defaults "8.1"` 改成 `!Rails.env.local?`（`railties/lib/rails/application/configuration.rb:349`），真正开启在 `railties/lib/rails/application/finisher.rb:230-235` 的 `initializer :enable_yjit`。

<details markdown="1">
<summary>English</summary>

The most common misreading of JIT is that "compiling more code means going faster". What actually decides the payoff is **where code lands, when it gets compiled, and whether the compiled version is still valid** — layout control, warmup cost and invalidation on MRI.

This post follows one line: why MJIT failed, how YJIT survived, why the benchmark and production numbers differ by 3x, how the register allocator was staged across 3.2 and 3.3, and when Rails actually turns YJIT on. The last part is checked line by line against Rails v8.1.3, because "Rails 7.2 enables YJIT by default" is vague in the wild and real behavior hinges on `Rails.env.local?`.

One sourcing note: the dossier folds two JIT interviews into one cluster (this 2023 episode and a 2021 YJIT introduction), so the spoken material about MJIT's failure and the benchmark spread comes from the earlier episode. This post labels it that way and never counts 2021 numbers as claims made in #225.

- MJIT failed not for lack of optimization but because it batched methods into **one C file** handed to an external compiler: about 5% on railsbench (spoken), with minutes to compile (spoken).
- YJIT emits machine code directly, no C compiler involved, which buys back control over code layout; Ruby 3.2's code GC and ARM64 support both rest on that choice (@00:20:45, @00:21:35).
- A basic block is a branch-free instruction span; every `if` splits the code. Paths that are not compiled yet get a stub callback and are compiled only when reached (@00:23:04, @00:23:23).
- Lazy versioning: branches that never execute are never compiled (@00:24:07). That makes warmup a real cost — Shopify deploys roughly every 20 minutes (@00:24:27).
- Read the numbers separately: railsbench shows about 50% in benchmarks, the main storefront rendering application was about 10% on 3.2, and is now 16–18% (all spoken, @00:24:57, @00:25:20).
- Rails v8.1.3 sets `@yjit = false` (`railties/lib/rails/application/configuration.rb:87`), flips it to `true` in `load_defaults "7.2"` (`railties/lib/rails/application/configuration.rb:325`), and to `!Rails.env.local?` in `load_defaults "8.1"` (`railties/lib/rails/application/configuration.rb:349`); the actual call happens in `initializer :enable_yjit` at `railties/lib/rails/application/finisher.rb:230-235`.

</details>

## 一、MJIT 为什么输：把方法攒成一个 C 文件

MJIT 的流水线是这样的：运行时统计方法调用热度，把足够热的方法的字节码翻译成 C 源码，**攒成一个巨大的 `.c` 文件**，再调用系统的 C 编译器编成共享库，最后 `dlopen` 回来执行。

```text
Ruby VM ──count hot methods──▶ single .c file ──system C compiler (slow)──▶ .so ──dlopen──▶ execute
                                    ▲
                          all methods packed together, layout decided by the compiler
```

结果是：收益很小，成本很显眼。

> "By doing so, MJIT also successfully optimized Rails bench by something like 5%" —— @00:17:40

> "It actually takes minutes to compile the whole set of methods" —— @00:18:06

注意这里的顺序问题：编译是**批量**的，所以你必须等一整批方法凑齐、编译完、加载完，才能开始吃到收益。对于一个请求/响应为主的应用，这段时间就是纯粹的空转。

更关键的是内存布局：

> "MJIT's single-C-compiler design is why it regressed on Rails workloads" —— @00:12:58

把大量方法体集中编译到一起，本身就改变了热路径在指令缓存里的排布。你以为是「顺手优化了非热点代码」，实际是把热点代码从原来的位置挪走了。收益和 warmup 成本互相抵消，最后只剩 5%。

| MJIT 的设计选择 | 直接后果 |
| --- | --- |
| 翻译成 C，交给外部编译器 | 编译延迟以分钟计；部署后要重新等 |
| 一整批方法进一个字面文件 | 代码布局由 C 编译器决定，无法按热度重排 |
| 编译产物是共享库 | 释放/回收一段编译代码的成本很高 |

<details markdown="1">
<summary>English</summary>

MJIT worked like this: the runtime counted method hotness, translated hot bytecode into C source, accumulated it into **one huge `.c` file**, invoked the system C compiler to build a shared library, then `dlopen`ed it back.

```text
Ruby VM ──count hot methods──▶ single .c file ──system C compiler (slow)──▶ .so ──dlopen──▶ execute
                                    ▲
                          all methods packed together, layout decided by the compiler
```

The payoff was small and the cost was visible:

> "By doing so, MJIT also successfully optimized Rails bench by something like 5%" —— @00:17:40

> "It actually takes minutes to compile the whole set of methods" —— @00:18:06

Note the ordering problem: compilation is batched, so you must wait for a whole batch to accumulate, compile and load before any benefit arrives. For a request/response application, that window is pure idle time.

The deeper issue is memory layout:

> "MJIT's single-C-compiler design is why it regressed on Rails workloads" —— @00:12:58

Clustering many method bodies into one compiled region changes where the hot path sits in the instruction cache. You think you optimized a few cold methods for free; in practice you moved the hot code somewhere else.

| MJIT design choice | Immediate consequence |
| --- | --- |
| Translate to C, hand off to an external compiler | Compilation latency in minutes; every deploy re-pays it |
| A whole batch of methods in one literal file | Layout decided by the C compiler, no hotness-based reordering |
| Artifact is a shared library | Freeing/reclaiming a region of compiled code is expensive |

</details>

## 二、YJIT 的三个机制：机器码、基本块 + stub、惰性版本化

### 2.1 自己发射机器码

YJIT 不走 C 编译器，直接在内存里拼机器码（@00:20:45）。这一条看起来只是「省了一步」，实际是把控制权拿了回来：既然每一段代码都是自己写的，就知道它在哪里、多大、还被谁引用。

> YJIT 自己发射机器码（@00:20:45）——于是能控制代码布局，这才有 Ruby 3.2 的 code GC 和 ARM64（@00:21:35）。

code GC 的意义是：JIT 代码占的内存可以回收，长时间运行的服务不会因为「编译过的方法越来越多」而单调膨胀。ARM64 的意义是：发射机器码要自己处理指令编码，一旦这条路走通，加一个新架构就是工程问题，而不是重写设计。

### 2.2 基本块与 stub 回调

YJIT 的编译单位是**基本块**：一段没有分支的指令序列。任何 `if`、`case`、块调用都会把代码切成块（@00:23:04）。这带来两个性质：

1. 每个块可以独立编译、独立失效；
2. 控制流的边界天然就是「可以插桩的地方」。

还没编译的代码不会被直接跳过，而是先放一个 **stub 回调编译器**（@00:23:23）：执行到 stub 时，回调决定要不要现在编译这段代码、编译成什么形状。所以 YJIT 的编译是**由执行路径驱动**的，而不是由静态调用图驱动的。

```ruby
# Ask the runtime for the real JIT state (verified locally on ruby 3.3.8)
p RubyVM::YJIT.enabled?             # => true (after ruby --yjit or Rails enabling it)
p RubyVM::YJIT.runtime_stats.keys   # => [:inline_code_size, :outlined_code_size, :freed_page_count, :freed_code_size, ...]
```

### 2.3 惰性版本化

> "惰性版本化：没走到的分支永远不编译"（@00:24:07）

这条是整个设计的「省钱」核心：一个方法里可能有十条分支，你的流量只走其中两条，那就只为这两条付编译成本。代价是把「编译」摊进了请求路径——第一次走到某个分支时，那次请求要额外承担编译开销，而不是在启动时一次性付清。

于是 warmup 变成一个有明确经济含义的词：Shopify 的应用大约**每 20 分钟部署一次**（@00:24:27）。部署越频繁，每次重启后「还没 compiled 的代码」越多，等于持续在交税。

| 机制 | 换来什么 | 付什么代价 |
| --- | --- | --- |
| 自己发射机器码 | 布局可控；code GC、新架构可行 | 指令编码、寄存器分配全得自己写 |
| 基本块 + stub 回调 | 按执行路径编译；块级失效 | 每次进 stub 都有一次判断 |
| 惰性版本化 | 只为真实走到的分支付费 | 编译成本摊到请求里，warmup 期变慢 |

<details markdown="1">
<summary>English</summary>

### 2.1 Emitting machine code directly

YJIT does not use a C compiler; it assembles machine code in memory (@00:20:45). That sounds like skipping a step, but it hands control back: if you wrote every instruction, you know where the code lives, how big it is, and who still references it.

> YJIT emits machine code itself (@00:20:45), which gives it control over code layout, and that is what makes Ruby 3.2's code GC and ARM64 support possible (@00:21:35).

Code GC means JIT memory can be reclaimed, so a long-running service does not grow monotonically as more methods get compiled. ARM64 means instruction encoding is your own problem, but once that path exists, adding an architecture is engineering work rather than a redesign.

### 2.2 Basic blocks and stub callbacks

The compilation unit is a **basic block**: an instruction sequence with no branch inside. Any `if`, `case` or block call splits the code into blocks (@00:23:04). Two properties follow:

1. Each block compiles and invalidates independently;
2. Control-flow boundaries are exactly the places where you can instrument.

Code that has not been compiled is not skipped. A **stub callback into the compiler** is planted first (@00:23:23): hitting the stub lets the callback decide whether to compile this code now, and into what shape. Compilation is therefore driven by **executed paths**, not by a static call graph.

```ruby
# Ask the runtime for the real JIT state (verified locally on ruby 3.3.8)
p RubyVM::YJIT.enabled?             # => true (after ruby --yjit or Rails enabling it)
p RubyVM::YJIT.runtime_stats.keys   # => [:inline_code_size, :outlined_code_size, :freed_page_count, :freed_code_size, ...]
```

### 2.3 Lazy versioning

> "Lazy versioning: branches that are never reached are never compiled" (@00:24:07)

This is the cost-saving core: a method may have ten branches, traffic only takes two, so you only pay to compile those two. The price is that compilation is spread into the request path — the first request that reaches a branch carries the compile cost instead of paying it once at boot.

That makes warmup an economic term: Shopify deploys roughly **every 20 minutes** (@00:24:27). The more often you deploy, the more uncompiled code each restart carries, and the more tax you pay.

| Mechanism | What you gain | What you pay |
| --- | --- | --- |
| Emitting machine code | Layout control; code GC and new architectures | Instruction encoding and register allocation are yours to write |
| Basic blocks + stub callbacks | Compile along executed paths; block-level invalidation | A check every time a stub is entered |
| Lazy versioning | Pay only for branches actually taken | Compile cost inside requests; slower warmup |

</details>

## 三、50% 与 16%：基准和生产为什么差三倍

先看两句必须成对出现的口播数字：

> "In benchmarks, we were seeing something like 50% speed up in Rails Bench, but in production, it's not that easy" —— @00:24:57

> "as of 3.2, that was something like 10% faster in the main storefront rendering application. And today, I think it's going up to something like 16% or 18%" —— @00:25:20

同一套编译器，为什么从 50% 掉到 10%？因为 railsbench 是**合成负载**：请求高度相似、分支收敛、数据量小、几乎没有外部依赖。生产的主站渲染应用正相反：

- 分支多且分散，惰性版本化意味着大量分支永远等不到编译；
- 请求的输入分布是长尾的，前 5% 的请求类型占掉了大部分「第一次走的路径」；
- 每次部署都把编译状态清零，而应用每 20 分钟部署一次（@00:24:27），稳态永远处在 warmup 中段；
- 真实请求里有大量时间花在数据库、缓存、模板渲染和 I/O 上，这些部分 JIT 帮不上忙。

2021 年那期（YJIT 介绍）的基准分布正好把这条曲线画出来（@00:16:50–@00:17:00，口播）：

| 基准 | 提升（口播） | 负载特征 |
| --- | --- | --- |
| Optcarrot | ~1.6x | 纯计算，几乎无 I/O |
| ActiveRecord | ~1.3x | 数据库驱动 + 对象分配 |
| railsbench | ~1.2x | 完整栈，含模板与路由 |
| Jekyll | ~1.1x | 大量字符串与小对象，I/O 密集 |

规律很清楚：**越接近纯计算越赚，越接近 I/O + 模板越不赚**。50% 与 16% 不是矛盾，是同一个斜率上的两个采样点。

<details markdown="1">
<summary>English</summary>

Start with two spoken numbers that must appear together:

> "In benchmarks, we were seeing something like 50% speed up in Rails Bench, but in production, it's not that easy" —— @00:24:57

> "as of 3.2, that was something like 10% faster in the main storefront rendering application. And today, I think it's going up to something like 16% or 18%" —— @00:25:20

Same compiler, so why 50% down to 10%? Because railsbench is a **synthetic** load: near-identical requests, converged branches, small data, almost no external dependencies. The production storefront is the opposite:

- Many dispersed branches, and lazy versioning means many of them never get compiled;
- Request inputs have a long tail, so a few request types consume most "first time on this path" events;
- Every deploy zeroes the compilation state, and the app deploys every 20 minutes (@00:24:27), so steady state is permanent early warmup;
- Real requests spend much of their time in the database, caches, template rendering and I/O — none of which JIT helps.

The 2021 episode (the YJIT introduction) has a benchmark spread that draws the same curve (@00:16:50–@00:17:00, spoken):

| Benchmark | Speedup (spoken) | Load characteristics |
| --- | --- | --- |
| Optcarrot | ~1.6x | Pure computation, almost no I/O |
| ActiveRecord | ~1.3x | Database driver + object allocation |
| railsbench | ~1.2x | Full stack, templates and routing |
| Jekyll | ~1.1x | Many strings and small objects, I/O heavy |

The rule is plain: **the closer to pure computation, the more you gain; the closer to I/O plus templates, the less**. 50% and 16% are not contradictions, they are two samples on one slope.

</details>

## 四、寄存器分配器：3.2 管临时值，3.3 才管局部变量

JIT 的速度很大程度上取决于「一个值在寄存器里还是在内存里」。Ruby 3.2 补了一半：

> "3.2 加的是跨指令临时值留在寄存器"（@00:40:45）

也就是说，一段表达式求值过程中的中间结果可以不出寄存器。但 Ruby 的**局部变量**还是老老实实待在内存（栈帧槽位）里：

> "Ruby local variable is still on memory for Ruby 3.2, but for 3.3, we want to use registers for Ruby local variables" —— @00:41:28

这条对写 Ruby 的人有直接含义。下面这个方法有四个局部变量：

```ruby
def build_row(user, account, session)
  name   = user.name
  email  = user.email
  plan   = account.plan
  locale = session[:locale]
  "#{name} <#{email}> #{plan} #{locale}"
end
```

在 3.2 上，`name` / `email` / `plan` / `locale` 每一次读写都是一次内存访问，即使方法已经被 JIT 编译。方法越热、局部变量越多，这种「编译了但没完全编译」的落差就越明显。3.3 之后这些局部变量才可能被分配进寄存器。

所以「升级 Ruby 版本」在这里不是维护动作，而是**性能动作**：

| 版本 | 临时值 | Ruby 局部变量 |
| --- | --- | --- |
| 3.2 | 寄存器 | 内存（栈帧槽位） |
| 3.3 | 寄存器 | 寄存器（目标） |

顺带一个判断规则：如果你的热点是「一个大方法里十几个局部变量 + 密集算术」，那么在 3.2 上升级 YJIT 之外的收益有限，真正该做的是升到 3.3。如果热点是「大量方法调用、每个方法都很短」，那调用路径本身的开销（stub、块边界）才是主要成本。

<details markdown="1">
<summary>English</summary>

JIT speed largely depends on whether a value lives in a register or in memory. Ruby 3.2 covered half of it:

> "3.2 keeps cross-instruction temporaries in registers" (@00:40:45)

So intermediate results during expression evaluation can stay in registers. But Ruby **local variables** still live in memory:

> "Ruby local variable is still on memory for Ruby 3.2, but for 3.3, we want to use registers for Ruby local variables" —— @00:41:28

That has direct consequences for how you write Ruby. This method has four locals:

```ruby
def build_row(user, account, session)
  name   = user.name
  email  = user.email
  plan   = account.plan
  locale = session[:locale]
  "#{name} <#{email}> #{plan} #{locale}"
end
```

On 3.2, every read and write of `name`, `email`, `plan` and `locale` is a memory access, even after the method is JIT compiled. The hotter the method and the more locals it has, the wider that "compiled but not fully compiled" gap. Only after 3.3 can those locals be allocated to registers.

So "upgrade Ruby" is not a maintenance chore here, it is a **performance move**:

| Version | Temporaries | Ruby local variables |
| --- | --- | --- |
| 3.2 | Registers | Memory (stack frame slots) |
| 3.3 | Registers | Registers (the goal) |

A rule of thumb: if your hot path is "one big method with a dozen locals and dense arithmetic", upgrading YJIT alone on 3.2 buys little — move to 3.3. If your hot path is "many calls, each method tiny", the call path itself (stubs, block boundaries) is the main cost.

</details>

## 五、Rails 侧：config.yjit 到底什么时候开（v8.1.3 核对）

节目里 Mike Dalessio 说了一句很关键的话：

> "Rails will enable YJIT if it can now in Rails 7.2. But what's cool about it is where it turns on YJIT. It's not immediately on Ruby boot" —— @00:44:10

「不是 Ruby 一启动就开」这句是重点。核对 `rails/rails` v8.1.3，路径是这样三步：

```ruby
# railties/lib/rails/application/configuration.rb:87
@yjit                                    = false
```

```ruby
# railties/lib/rails/application/configuration.rb:325 (load_defaults "7.2")
self.yjit = true
```

```ruby
# railties/lib/rails/application/configuration.rb:349 (load_defaults "8.1")
# Development and test environments tend to reload code and
# redefine methods (e.g. mocking), hence YJIT isn't generally
# faster in these environments.
self.yjit = !Rails.env.local?
```

真正落地在 finisher 的 initializer 里：

```ruby
# railties/lib/rails/application/finisher.rb:230-235
initializer :enable_yjit do
  if config.yjit && defined?(RubyVM::YJIT.enable)
    options = config.yjit.is_a?(Hash) ? config.yjit : {}
    RubyVM::YJIT.enable(**options)
  end
end
```

三个可以直接抄的点：

1. **`config.yjit` 不是布尔开关**。`options = config.yjit.is_a?(Hash) ? config.yjit : {}` 说明你写 Hash 时它会被原样透传给 `RubyVM::YJIT.enable(**options)`：

   ```ruby
   # config/environments/production.rb
   config.yjit = { stats: true }   # print YJIT stats at exit
   ```

   本地 ruby 3.3.8 上 `RubyVM::YJIT.enable(stats: true)` 可用，且 `method(:enable).parameters` 只暴露 `[[:key, :stats]]`——其余可选项以你实际使用的 Ruby 版本文档为准，别照抄别人的键名。

2. **开发/测试默认不开**。8.1 起是 `!Rails.env.local?`，注释写得很直白：本地环境反复重载代码、重定义方法（比如 mock），YJIT 通常不更快。所以「我在 development 里怎么感觉不出来」不是配置错误。

3. **等 initializer 之后才开**，是为了让编译目标落在应用代码上，而不是框架启动那堆只跑一次的东西。想让 YJIT 更早生效，只能自己在 boot 早期调用 `RubyVM::YJIT.enable`，但要接受「编译预算花在启动代码上」这个交换。

关于 ZJIT：我在 v8.1.3 的 `finisher.rb` 里只找到 `:enable_yjit` 这一个 initializer，`grep -rn "zjit" railties-8.1.3/lib` 没有任何匹配。所以 8.1.3 这个版本上不存在「ZJIT 与 YJIT 谁优先」的问题；那个讨论属于更晚的 main 分支，本文不下结论。

<details markdown="1">
<summary>English</summary>

Mike Dalessio said one key sentence on the show:

> "Rails will enable YJIT if it can now in Rails 7.2. But what's cool about it is where it turns on YJIT. It's not immediately on Ruby boot" —— @00:44:10

"Not immediately on Ruby boot" is the point. Checking Rails v8.1.3, the path has three steps:

```ruby
# railties/lib/rails/application/configuration.rb:87
@yjit                                    = false
```

```ruby
# railties/lib/rails/application/configuration.rb:325 (load_defaults "7.2")
self.yjit = true
```

```ruby
# railties/lib/rails/application/configuration.rb:349 (load_defaults "8.1")
# Development and test environments tend to reload code and
# redefine methods (e.g. mocking), hence YJIT isn't generally
# faster in these environments.
self.yjit = !Rails.env.local?
```

The actual work happens in a finisher initializer:

```ruby
# railties/lib/rails/application/finisher.rb:230-235
initializer :enable_yjit do
  if config.yjit && defined?(RubyVM::YJIT.enable)
    options = config.yjit.is_a?(Hash) ? config.yjit : {}
    RubyVM::YJIT.enable(**options)
  end
end
```

Three things worth copying:

1. **`config.yjit` is not a boolean switch.** `options = config.yjit.is_a?(Hash) ? config.yjit : {}` means a Hash is passed straight into `RubyVM::YJIT.enable(**options)`:

   ```ruby
   # config/environments/production.rb
   config.yjit = { stats: true }   # print YJIT stats at exit
   ```

   On local ruby 3.3.8, `RubyVM::YJIT.enable(stats: true)` works, and `method(:enable).parameters` only exposes `[[:key, :stats]]` — other options depend on the Ruby version you actually run, so do not copy key names from someone else's post.

2. **Development and test do not enable it by default.** Since 8.1 it is `!Rails.env.local?`, and the comment is blunt: local environments reload code and redefine methods (mocking), so YJIT is usually not faster. "I can't feel it in development" is not a misconfiguration.

3. **It turns on after initializers** so the compilation budget lands on application code instead of framework boot code that runs once. To enable it earlier you must call `RubyVM::YJIT.enable` yourself during boot, accepting that the budget goes to startup code.

About ZJIT: in v8.1.3 the only relevant initializer is `:enable_yjit`, and `grep -rn "zjit" railties-8.1.3/lib` returns nothing. So on 8.1.3 there is no "ZJIT versus YJIT" precedence question at all; that discussion belongs to a later main branch and this post draws no conclusion about it.

</details>

## 要做什么

| 场景 | 动作 |
| --- | --- |
| 想知道当前 Ruby 有没有开 JIT | `ruby --yjit -e 'p RubyVM::YJIT.enabled?'`，输出 `true` 才算开了 |
| 新起的 Rails 8.1 应用 | 生产环境已经默认开（`!Rails.env.local?`），不要在 `development.rb` 里手开 |
| 要做压测对比 | 用 [yjit-bench](https://github.com/Shopify/yjit-bench) 同一套 harness，别拿生产日志猜 |
| 部署频率高（十几分钟一次） | 把 warmup 当成本项：先看请求延迟的前 N 分钟曲线，再决定要不要拆「预热请求」 |
| 想调 JIT 参数 | `config.yjit = { stats: true }` 之类的 Hash，键名以本机 Ruby 的 `RubyVM::YJIT.enable` 为准 |
| 热点是大方法 + 多局部变量 | 直接升 Ruby 3.3；3.2 上局部变量仍在内存（@00:41:28） |
| 看到「基准 50%」的宣传 | 换算成自己应用的口播区间（10% → 16–18%），再决定值不值得为它加复杂度 |

<details markdown="1">
<summary>English</summary>

| Case | Action |
| --- | --- |
| Check whether the current Ruby has JIT on | `ruby --yjit -e 'p RubyVM::YJIT.enabled?'` — only `true` means enabled |
| A fresh Rails 8.1 app | Production already enables it (`!Rails.env.local?`); do not force it in `development.rb` |
| Benchmarking before/after | Use the same harness from [yjit-bench](https://github.com/Shopify/yjit-bench); do not guess from production logs |
| Frequent deploys (every 10–20 minutes) | Treat warmup as a cost: look at the first N minutes of request latency before inventing "warmup requests" |
| Tuning JIT options | Pass a Hash such as `config.yjit = { stats: true }`; key names follow `RubyVM::YJIT.enable` on your Ruby |
| Hot path is big methods with many locals | Move to Ruby 3.3; on 3.2 locals still live in memory (@00:41:28) |
| You see a "50% on benchmarks" claim | Translate it into your own spoken range (10% → 16–18%) before paying for the complexity |

</details>

## 参考

- [Remote Ruby #225 — Optimizing Ruby JIT Compilers](https://www.remoteruby.com/2260490/episodes/13760916)
- [Ruby 3.2.0 Released](https://www.ruby-lang.org/en/news/2022/12/25/ruby-3-2-0-released/)（2022-12-25，YJIT 生产可用、code GC）
- [Ruby 3.3.0 Released](https://www.ruby-lang.org/en/news/2023/12/25/ruby-3-3-0-released/)（2023-12-25，YJIT 性能与 Prism 默认解析器）
- [Shopify Engineering: Ruby YJIT is production ready](https://shopify.engineering/ruby-yjit-is-production-ready)
- [Shopify Engineering: YJIT — a just-in-time compiler for CRuby](https://shopify.engineering/yjit-just-in-time-compiler-cruby)
- [Shopify/yjit-bench](https://github.com/Shopify/yjit-bench)
- [YJIT 性能追踪](https://speed.yjit.org/)
- 站内：[Remote Ruby 技术摘录](/posts/remote-ruby-technical-notes/)

<details markdown="1">
<summary>English</summary>

- [Remote Ruby #225 — Optimizing Ruby JIT Compilers](https://www.remoteruby.com/2260490/episodes/13760916)
- [Ruby 3.2.0 Released](https://www.ruby-lang.org/en/news/2022/12/25/ruby-3-2-0-released/) (2022-12-25; YJIT production-ready, code GC)
- [Ruby 3.3.0 Released](https://www.ruby-lang.org/en/news/2023/12/25/ruby-3-3-0-released/) (2023-12-25; YJIT performance, Prism as default parser)
- [Shopify Engineering: Ruby YJIT is production ready](https://shopify.engineering/ruby-yjit-is-production-ready)
- [Shopify Engineering: YJIT — a just-in-time compiler for CRuby](https://shopify.engineering/yjit-just-in-time-compiler-cruby)
- [Shopify/yjit-bench](https://github.com/Shopify/yjit-bench)
- [YJIT performance tracking](https://speed.yjit.org/)
- On this site: [Remote Ruby technical notes](/posts/remote-ruby-technical-notes/)

</details>

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（Rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `railties/lib/rails/application/configuration.rb` | L87 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application/configuration.rb#L87) |
| `railties/lib/rails/application/configuration.rb` | L325 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application/configuration.rb#L325) |
| `railties/lib/rails/application/configuration.rb` | L349 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application/configuration.rb#L349) |
| `railties/lib/rails/application/finisher.rb` | L230-L235 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application/finisher.rb#L230-L235) |

<!-- source-index:end -->
