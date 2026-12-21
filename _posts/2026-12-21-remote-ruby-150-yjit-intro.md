---
title: "YJIT 进 Ruby 3.1 那年：四个基准从 1.1x 到 1.6x 说明了什么"
date: 2026-12-21 04:00:00 -0600
categories: [ruby, notes]
tags: [remote-ruby, ruby, yjit, jit, performance, ruby-3-1, ruby-3-2, ruby-3-3]
description: >-
  2021 年这期把 YJIT 的收益按基准逐个报出来：Optcarrot ~1.6x、ActiveRecord ~1.3x、
  railsbench ~1.2x、Jekyll ~1.1x（口播，@00:16:50–@00:17:00）。这篇把这张分布表和
  LBBV 的编译机制对上，并逐条标清哪句是当期说的、哪句是 Ruby 3.2 / 3.3 之后才成立的。
---

> 素材：Remote Ruby #150 — Yuh-Jit，[remoteruby.com/2260490/episodes/13760992](https://www.remoteruby.com/2260490/episodes/13760992)。
> 原文摘录：[Remote Ruby 技术摘录](/posts/remote-ruby-technical-notes/) · 源码对照：`rails/rails` v8.1.3（仅当引用 Rails 源码）。
> 说明：本文是单期精读；节目里的数字均为口播、未复现，正文标「口播」。

YJIT 的宣传语通常是「快 20%」或者「生产环境快 16–18%」。但 2021 年这期节目给的是一张
**分布**：同一套 JIT，换一个基准，收益从 1.1x 到 1.6x。这张分布比任何单点数字都有用，
因为它同时回答两个问题——「为什么官方博客敢说 20%」和「为什么我自己开了以后感觉没那么快」。

本文只取 2021 年那期可归因的内容：基准分布（@00:16:50–@00:17:00）以及 YJIT 的动机。
技术摘录里同一节还混着 2023 年那期的口播（MJIT 的 5%、每 20 分钟部署一次、基本块那几段），那些属于另一期，本文不引用也不改写成 #150 的说法。至于「这个实验特性后来怎么
变成生产默认」，只能靠 Ruby 3.1 / 3.2 / 3.3 的官方发布说明补齐，下文逐条标注来源。

## TL;DR

- 2021 年这期给出的是一张分布而不是一个数：Optcarrot ~1.6x、ActiveRecord ~1.3x、railsbench ~1.2x、Jekyll ~1.1x（口播，@00:16:50–@00:17:00）。排序本身就是结论：离纯计算越近越赚，离 I/O 越近越不赚。
- YJIT 在 Ruby 3.1.0（2021-12-25）里是**实验特性、默认关闭**，要显式加 `--yjit`，且只支持 Unix 上的 x86-64；同一时间点 MJIT 仍是 method-based，靠外部 C 编译器。
- 机制上 YJIT 是进程内编译器，用 Basic Block Versioning / LBBV：先编方法开头，等参数和变量类型确定后再增量编后半段。warmup 短不是调出来的，是这个编译单位决定的。
- 收益和内存是一对：3.1 的 YJIT 内存开销偏大，3.2 降到约三分之一，并补上 code GC、arm64 支持与 release build 的统计指标（Ruby 3.2.0，2022-12-25）。
- 到 3.3 才有 `RubyVM::YJIT.enable`，Rails 7.2 因此能「应用启动完再开 JIT」（Ruby 3.3.0，2023-12-25；`--yjit-call-threshold` 默认也从 30 提到 120）。
- 自测只需要两样东西：yjit-bench 的 harness，和 `RubyVM::YJIT.runtime_stats`。单次请求的秒表不算证据。

<details markdown="1">
<summary>English</summary>

YJIT is usually advertised as "20% faster" or "16–18% faster in production". The 2021 episode gives something more useful: a **distribution**. The same JIT, a different benchmark, and the speedup lands anywhere from 1.1x to 1.6x. That spread answers two questions at once — why the official post dares to claim 20%, and why enabling it locally may not feel faster at all.

This post only uses what is attributable to the 2021 episode: the benchmark distribution (@00:16:50–@00:17:00) and the motivation for YJIT. The dossier folds a 2023 episode into the same section (MJIT's 5%, deploys every 20 minutes, the basic-block discussion); that belongs to the other episode and is not quoted here, and it is never rewritten as a #150 claim. How this experimental feature became a production default can only be filled in from the official Ruby 3.1 / 3.2 / 3.3 release notes, and each fact below is labelled accordingly.

- The 2021 episode reports a distribution, not a single number: Optcarrot ~1.6x, ActiveRecord ~1.3x, railsbench ~1.2x, Jekyll ~1.1x (spoken, @00:16:50–@00:17:00). The ordering is the conclusion: closer to pure computation pays more, closer to I/O pays less.
- In Ruby 3.1.0 (2021-12-25) YJIT is an **experimental feature, disabled by default**: you must pass `--yjit`, and it only supports x86-64 on Unix. At that point MJIT is still method-based and depends on an external C compiler.
- Mechanically, YJIT is an in-process compiler using Basic Block Versioning / LBBV: it compiles the beginning of a method and incrementally compiles the rest once argument and variable types are known. Short warmup is a property of that compilation unit, not a tuning trick.
- Speed and memory are a trade-off: YJIT in 3.1 used too much memory, 3.2 cut that to roughly one third and added code GC, arm64 support and stats in release builds (Ruby 3.2.0, 2022-12-25).
- Only 3.3 ships `RubyVM::YJIT.enable`, which is why Rails 7.2 can turn JIT on after the application has booted (Ruby 3.3.0, 2023-12-25; the default `--yjit-call-threshold` also moved from 30 to 120).
- You need exactly two things to measure: the yjit-bench harness and `RubyVM::YJIT.runtime_stats`. A stopwatch around one request is not evidence.

</details>

## 一、2021 年的 YJIT 是什么状态：实验特性，默认关闭

先把这个时间点的边界划清楚，不然后面所有数字都会被读成「现在也一样」。

[Ruby 3.1.0 发布说明](https://www.ruby-lang.org/en/news/2021/12/25/ruby-3-1-0-released/)（2021-12-25）
把 YJIT 写成「新的实验性进程内 JIT 编译器」，并给了三条硬约束：

| 约束 | 3.1 的实际值 | 直接后果 |
| --- | --- | --- |
| 是否默认启用 | 否，必须 `--yjit` | 升级 Ruby 不会自动变快 |
| 平台 | 仅 Unix 上的 x86-64 | arm64 机器（M1、Graviton）用不上 |
| 稳定性定位 | 实验特性 | 出问题只能重启时去掉 `--yjit` |

同一份说明里对 MJIT 的定位是 method-based，并且**依赖外部 C 编译器**；对 YJIT 的定位是进程内 JIT，
用 Basic Block Versioning。这句话是理解后面所有数字的钥匙：编译发生在进程里，而且编译单位小，
所以「编译得起的代码」比 MJIT 多得多。

```bash
# 3.1 时代：JIT 是纯命令行开关，默认不存在
ruby --yjit -e 'p RubyVM::YJIT.enabled?'
# => true
ruby -e 'p RubyVM::YJIT.enabled?'
# => false（3.1 起这个常量在 release build 里也有）
```

注意最后一行：常量存在不等于 JIT 开着。很多人看到 `defined?(RubyVM::YJIT)` 返回 `"constant"`
就以为开了，实际上要问 `enabled?`。

<details markdown="1">
<summary>English</summary>

Pin down the boundary of this moment first, or every number that follows will be misread as "still true today".

The [Ruby 3.1.0 release notes](https://www.ruby-lang.org/en/news/2021/12/25/ruby-3-1-0-released/) (2021-12-25) describe YJIT as a new experimental in-process JIT compiler and state three hard constraints:

| Constraint | Actual value on 3.1 | Consequence |
| --- | --- | --- |
| Enabled by default | No, `--yjit` is required | Upgrading Ruby does not make you faster for free |
| Platforms | x86-64 on Unix only | arm64 machines (M1, Graviton) cannot use it |
| Stability | experimental | If it misbehaves, the only fallback is restarting without `--yjit` |

The same notes describe MJIT as method-based and **dependent on an external C compiler**, while YJIT is an in-process JIT using Basic Block Versioning. That sentence is the key to every number below: compilation happens inside the process and the unit of compilation is small, so far more code is worth compiling than under MJIT.

```bash
# 3.1 时代：JIT 是纯命令行开关，默认不存在
ruby --yjit -e 'p RubyVM::YJIT.enabled?'
# => true
ruby -e 'p RubyVM::YJIT.enabled?'
# => false（3.1 起这个常量在 release build 里也有）
```

Note the last line: the constant existing does not mean JIT is on. Plenty of people see `defined?(RubyVM::YJIT)` return `"constant"` and assume it is enabled; the question to ask is `enabled?`.

</details>

## 二、口播的四个基准：1.1x 到 1.6x

这是本文唯一依赖当期口播数字的地方（引的是技术摘录里对 @00:16:50–@00:17:00 的记录，不是逐字字幕）：

> 2021 那期的基准分布也值得记：ActiveRecord ~1.3x、Jekyll ~1.1x、Optcarrot ~1.6x、railsbench ~1.2x —— @00:16:50–@00:17:00

把它换算成百分比，再补上每个基准实际在跑什么，这张表就开始有意义了：

| 基准 | 口播倍数 | 换算 | 工作负载特征 |
| --- | --- | --- | --- |
| Optcarrot | ~1.6x | +60% | NES 模拟器，纯 CPU、循环与算术密集 |
| ActiveRecord | ~1.3x | +30% | 对象创建、类型分派多，但每个查询有网络往返 |
| railsbench | ~1.2x | +20% | 完整 Rails 请求：路由、ORM、模板渲染 |
| Jekyll | ~1.1x | +10% | 读文件、拼字符串、写文件 |

表的排序本身就是结论，而且是**单调**的：越往纯计算走，收益越高；越往文件 I/O、网络往返、
字符串拼接走，收益越低。Optcarrot 的 1.6x 说明 JIT 在能反复执行同一批指令时最有效；
Jekyll 的 1.1x 说明当一个进程的时间主要花在 `read` / `write` 上时，JIT 优化的是剩下那一小截。

对照同一时期的官方博客（[Shopify Engineering，2021-10-14](https://shopify.engineering/yjit-just-in-time-compiler-cruby)）：
railsbench +20%、liquid 模板渲染 +39%、ActiveRecord +37%。两组数不是同一套口径，但量级对得上：
railsbench 双边都是 +20%，ActiveRecord 是 +30% 对 +37%。也就是说 2021 年这期的口播并不夸张，
它报的是**当时**的水平，而不是后面宣传里的水平。

<details markdown="1">
<summary>English</summary>

This is the only place where the post depends on the episode's spoken numbers (quoted from the dossier's record of @00:16:50–@00:17:00, not a verbatim transcript):

> The 2021 episode's benchmark distribution is worth writing down: ActiveRecord ~1.3x, Jekyll ~1.1x, Optcarrot ~1.6x, railsbench ~1.2x — @00:16:50–@00:17:00

Convert those to percentages and add what each benchmark actually runs, and the table starts to mean something:

| Benchmark | Spoken multiple | As speedup | Workload |
| --- | --- | --- | --- |
| Optcarrot | ~1.6x | +60% | NES emulator: pure CPU, loops and arithmetic |
| ActiveRecord | ~1.3x | +30% | Lots of object creation and dispatch, but every query is a network round trip |
| railsbench | ~1.2x | +20% | A full Rails request: routing, ORM, template rendering |
| Jekyll | ~1.1x | +10% | Read files, build strings, write files |

The ordering is itself the finding, and it is **monotonic**: the closer to pure computation, the bigger the win; the closer to file I/O, network round trips and string building, the smaller. Optcarrot's 1.6x says a JIT is most effective when the same instructions run over and over; Jekyll's 1.1x says that when a process mostly sits in `read` / `write`, a JIT only optimizes the small remainder.

Compare the official post from the same period ([Shopify Engineering, 2021-10-14](https://shopify.engineering/yjit-just-in-time-compiler-cruby)): railsbench +20%, liquid template rendering +39%, ActiveRecord +37%. These are not the same methodology, but the magnitudes line up: railsbench is +20% on both sides, ActiveRecord is +30% against +37%. So the spoken numbers were not inflated — they describe the level **at that time**, not the level later advertised.

</details>

## 三、机制：为什么这个编译单位能把 warmup 压下去

Ruby 3.1 的发布说明给出的机制描述很短：YJIT 先编译一个方法的开头，等参数和变量的类型
在运行中被确定后，再**增量**编译剩下的部分。这就是 LBBV（Lazy Basic Block Versioning）
和「一次编译整批方法」的区别。

把一个方法拆开看更直观：

```ruby
def render_all(records)
  html = +""
  records.each do |record|
    html << record.title
  end
  html
end
```

第一次调用时 `records` 可能是 `Array`，第二次可能是 `ActiveRecord::Relation`。JIT 不会为
「所有可能的类型」各编一份，而是给**已经出现过的类型状态**编一份基本块版本：进入块时插入
守卫（guard），类型不对就走另一条路（另一个版本，或者回到解释执行）。没走到的分支、
没出现过的类型，永远不编。

这带来两个直接结果：

1. **warmup 短**。编译单位是基本块，第一次执行就能吃到收益，不需要等一整批方法凑齐。
   官方博客对这一点的说法是：跑完一轮基准就接近峰值性能。
2. **代码体积有上限压力**。同一段代码按类型状态复制出多个版本，版本越多占内存越多。
   3.1 的 YJIT 正是卡在内存上——[Ruby 3.2.0 发布说明](https://www.ruby-lang.org/en/news/2022/12/25/ruby-3-2-0-released/)（2022-12-25）里
   写的是「3.2 的 YJIT 比 3.1 快，内存开销约为三分之一」，并且加入了 code GC：
   JIT 代码占用到 `--yjit-exec-mem-size` 时回收整页。

想自己确认 JIT 到底编了多少，别猜，读统计：

```ruby
# 必须在 --yjit 启动的进程里跑；否则 runtime_stats 返回 nil
stats = RubyVM::YJIT.runtime_stats
p stats[:compiled_iseq_count]   # 编译了多少个 ISEQ
p stats[:compiled_block_count]  # 编出了多少个基本块（版本复制会抬高这个数）
p stats[:code_gc_count]         # 触发过几次 code GC（3.2+）
```

最后一行是关键：`code_gc_count` 不为 0 说明 JIT 代码已经撞到上限、在反复回收，
这时候继续调大 `--yjit-exec-mem-size` 才有意义；如果它是 0 而 `compiled_block_count`
很小，那你的瓶颈根本不在 JIT。

<details markdown="1">
<summary>English</summary>

The Ruby 3.1 notes describe the mechanism in one sentence: YJIT compiles the beginning of a method, and once types of arguments and variables are determined at run time it **incrementally** compiles the rest. That is the difference between LBBV (Lazy Basic Block Versioning) and compiling a whole batch of methods at once.

Looking at one method makes it concrete:

```ruby
def render_all(records)
  html = +""
  records.each do |record|
    html << record.title
  end
  html
end
```

On the first call `records` may be an `Array`, on the second an `ActiveRecord::Relation`. The JIT does not compile one copy per conceivable type; it compiles a basic-block version for the **type states it has actually seen**, inserting guards on block entry and taking another path (another version, or back to the interpreter) when the type does not match. Branches that never execute and types that never appear are never compiled.

Two consequences follow directly:

1. **Warmup is short.** The unit of compilation is a basic block, so the first execution already benefits; nothing waits for a whole batch of methods. The official post puts it as reaching near-peak performance after a single iteration of any benchmark.
2. **Code size is under pressure.** The same code is duplicated per type state, and more versions means more memory. YJIT in 3.1 was limited exactly there — the [Ruby 3.2.0 release notes](https://www.ruby-lang.org/en/news/2022/12/25/ruby-3-2-0-released/) (2022-12-25) say the 3.2 YJIT is faster than 3.1 with about one third of the memory overhead, and add code GC: when JIT code reaches `--yjit-exec-mem-size`, whole pages are freed.

To find out how much was actually compiled, read the stats instead of guessing:

```ruby
# 必须在 --yjit 启动的进程里跑；否则 runtime_stats 返回 nil
stats = RubyVM::YJIT.runtime_stats
p stats[:compiled_iseq_count]   # 编译了多少个 ISEQ
p stats[:compiled_block_count]  # 编出了多少个基本块（版本复制会抬高这个数）
p stats[:code_gc_count]         # 触发过几次 code GC（3.2+）
```

The last line matters: a non-zero `code_gc_count` means JIT code already hit the limit and is being reclaimed repeatedly, which is when raising `--yjit-exec-mem-size` is worth doing. If it is 0 and `compiled_block_count` is tiny, JIT is not your bottleneck at all.

</details>

## 四、哪些话是当期说的，哪些是后来才成立的

这一节是本文的防伪标记。同一个话题横跨三年，混着读最容易把 2023 年的结论当成 2021 年的承诺。

| 说法 | 出处 | 时间 |
| --- | --- | --- |
| ActiveRecord ~1.3x、Jekyll ~1.1x、Optcarrot ~1.6x、railsbench ~1.2x | #150 口播 @00:16:50–@00:17:00 | 2021 |
| YJIT 随 3.1 发布，实验特性、默认关闭、`--yjit`、仅 Unix x86-64 | Ruby 3.1.0 发布说明 | 2021-12-25 |
| railsbench +20%、liquid +39%、ActiveRecord +37%（另一套口径） | Shopify Engineering | 2021-10-14 |
| YJIT 不再是实验特性、支持 arm64、code GC、yjit-bench 上 +41% | Ruby 3.2.0 发布说明 | 2022-12-25 |
| 内存开销降到约三分之一、重写为 Rust | Shopify Engineering | 2023-01-17 |
| `RubyVM::YJIT.enable`、Rails 7.2 默认开、`--yjit-call-threshold` 30 → 120 | Ruby 3.3.0 发布说明 | 2023-12-25 |

两条纪律：

- **不要用「基准 50%」去反驳「分布 1.1x–1.6x」**：那是两期不同节目、不同年份、不同基准组合的数字。
- **不要把 `--yjit-stats` 的历史当成现在**：3.1 时代统计只在开发构建里全量可用，3.2 起大部分指标进了 release build。

<details markdown="1">
<summary>English</summary>

This section is the provenance check. The same topic spans three years, and careless reading mixes 2023 conclusions into a 2021 promise.

| Claim | Source | Date |
| --- | --- | --- |
| ActiveRecord ~1.3x, Jekyll ~1.1x, Optcarrot ~1.6x, railsbench ~1.2x | #150, spoken @00:16:50–@00:17:00 | 2021 |
| YJIT ships with 3.1 as experimental, off by default, `--yjit`, Unix x86-64 only | Ruby 3.1.0 release notes | 2021-12-25 |
| railsbench +20%, liquid +39%, ActiveRecord +37% (a different methodology) | Shopify Engineering | 2021-10-14 |
| YJIT is no longer experimental, arm64 support, code GC, +41% on yjit-bench | Ruby 3.2.0 release notes | 2022-12-25 |
| Memory overhead down to about one third, rewritten in Rust | Shopify Engineering | 2023-01-17 |
| `RubyVM::YJIT.enable`, enabled by default in Rails 7.2, `--yjit-call-threshold` 30 → 120 | Ruby 3.3.0 release notes | 2023-12-25 |

Two rules:

- **Do not use "50% on benchmarks" to argue against "1.1x–1.6x across four benchmarks"**: different episodes, different years, different benchmark sets.
- **Do not treat the history of `--yjit-stats` as the present**: in the 3.1 era most counters only existed in development builds; since 3.2 most stats are in release builds.

</details>

## 五、时间线：3.1 到 3.3，这条路线被验证了什么

把三份发布说明按顺序读，能看出 YJIT 每一版补的是「上一版卡住的地方」，而不是换方向：

| 版本 | 补的东西 | 卡在哪 |
| --- | --- | --- |
| 3.1（2021-12-25） | 引入 YJIT，实验特性，`--yjit`，x86-64 Unix | 内存开销大，平台单一，默认关闭 |
| 3.2（2022-12-25） | 不再实验、arm64、code GC、按需分配物理页、object shapes | 只能在启动时开，JIT 优化不了启动代码之外的时机选择 |
| 3.3（2023-12-25） | `RubyVM::YJIT.enable`、code GC 默认关闭、`--yjit-cold-threshold` | 仍在快速迭代，参数默认值会随版本变 |

三条对工程决策有用的推论：

1. **arm64 不是 2021 年能指望的**：想在 Graviton / M 系列上跑 YJIT，最低版本是 3.2，同一份说明还要求构建时 Rust 1.58.0+。
2. **「启动完再开」是 3.3 才有的能力**：`RubyVM::YJIT.enable` 让框架能在 boot 之后再决定把编译预算花给谁，这也是 Rails 7.2 能默认开 YJIT 的前提。
3. **阈值默认值会变**：3.3 在 ISEQ 超过 4 万个时自动把 `--yjit-call-threshold` 从 30 提到 120，跨版本比性能必须固定这个变量。

<details markdown="1">
<summary>English</summary>

Read the three release notes in order and you can see each version fixes what the previous one was stuck on, rather than changing direction:

| Version | What it added | What was still broken |
| --- | --- | --- |
| 3.1 (2021-12-25) | YJIT introduced, experimental, `--yjit`, x86-64 Unix | High memory overhead, one platform, off by default |
| 3.2 (2022-12-25) | No longer experimental, arm64, code GC, lazy physical page allocation, object shapes | Could only be enabled at startup; no way to choose the moment |
| 3.3 (2023-12-25) | `RubyVM::YJIT.enable`, code GC off by default, `--yjit-cold-threshold` | Still moving fast; defaults change between versions |

Three conclusions that matter for engineering decisions:

1. **arm64 was not on the table in 2021**: running YJIT on Graviton or Apple silicon needs at least 3.2, and the same notes require Rust 1.58.0+ to build.
2. **"Enable it after boot" only exists in 3.3**: `RubyVM::YJIT.enable` lets a framework choose after boot whose code gets the compilation budget, which is what makes YJIT-on-by-default possible in Rails 7.2.
3. **Default thresholds move**: on 3.3, apps above 40,000 ISEQs get `--yjit-call-threshold` raised from 30 to 120, so pin it when comparing versions.

</details>

## 六、换算到你的应用：什么时候 YJIT 不给钱

基准分布最大的用处是做**预判**：你的应用更像 Optcarrot 还是更像 Jekyll？三个可以当场回答的问题：

- **请求时间里 CPU 占多少？** 一个 200 ms 的请求如果有 150 ms 在等数据库和外部 API，
  剩下的 50 ms 再快 30% 也只有 15 ms。Jekyll 那一档说的就是这个。
- **每次部署后有多少请求打在 warmup 上？** YJIT 的 warmup 短，但不是零。部署频率越高、
  冷启动流量越大，收益被摊薄得越多。评估时看部署后前几分钟的 p95，而不是稳定期均值。
- **内存还有余量吗？** 3.1 的答案是「常常没有」，3.2 之后才是常规可选项。容器内存限额小的服务，
  先确认 `code_gc_count` 的行为再决定要不要开。

一句话总结这一期的价值：它给的不是「YJIT 很快」，而是「收益可以按工作负载类型预测」——后者才写得进技术决策文档。

<details markdown="1">
<summary>English</summary>

The real use of a benchmark distribution is **prediction**: does your application look more like Optcarrot or more like Jekyll? Three questions you can answer on the spot:

- **How much of the request time is CPU?** If a 200 ms request spends 150 ms waiting on the database and external APIs, making the remaining 50 ms 30% faster buys 15 ms. That is the Jekyll tier.
- **How much traffic lands on warmup after each deploy?** YJIT's warmup is short but not zero. The more often you deploy and the bigger the cold-start share, the more the gain is diluted. Look at p95 in the first minutes after a deploy, not the steady-state average.
- **Do you have memory headroom?** In the 3.1 era the answer was often no; only after 3.2 is this a routine option. On services with tight container limits, check how `code_gc_count` behaves before switching it on.

The takeaway from this episode is not "YJIT is fast" but "YJIT's gain is predictable from workload type". The latter is what belongs in a technical decision document.

</details>

## 要做什么

| 场景 | 动作 |
| --- | --- |
| 想确认 JIT 到底开没开 | `ruby --yjit -e 'p RubyVM::YJIT.enabled?'`；常量存在不代表开着 |
| 要判断自己属于哪一档 | 先量请求里的 CPU 占比：低于五成，先把 I/O 和 N+1 解决掉再谈 JIT |
| 要在本机复现基准 | 用 [yjit-bench](https://github.com/Shopify/yjit-bench) 的 harness，别自己拼微基准 |
| 要看编译行为 | `RubyVM::YJIT.runtime_stats` 里的 `compiled_block_count`、`compile_time_ns`、`code_gc_count` |
| 跑在 arm64 上 | 最低 3.2；3.1 时代这条路不存在 |
| 想在启动后再开 JIT | 3.3+ 的 `RubyVM::YJIT.enable`；自己调用的位置决定编译预算花在谁身上 |
| 跨版本比性能 | 固定 `--yjit-call-threshold`（3.3 在 >4 万 ISEQ 时会自动从 30 提到 120） |
| 内存敏感的服务 | 先看 `code_gc_count` 是否非 0，再决定是否调大 `--yjit-exec-mem-size` |

<details markdown="1">
<summary>English</summary>

| Case | Action |
| --- | --- |
| Check whether JIT is really on | `ruby --yjit -e 'p RubyVM::YJIT.enabled?'`; the constant existing means nothing |
| Figure out which tier you are in | Measure the CPU share of a request first: below 50%, fix I/O and N+1 before talking about JIT |
| Reproduce benchmarks locally | Use the harness in [yjit-bench](https://github.com/Shopify/yjit-bench); do not hand-roll micro-benchmarks |
| Inspect compilation behaviour | `compiled_block_count`, `compile_time_ns`, `code_gc_count` from `RubyVM::YJIT.runtime_stats` |
| Running on arm64 | 3.2 at minimum; that path did not exist in the 3.1 era |
| Want JIT after boot | `RubyVM::YJIT.enable` on 3.3+; where you call it decides whose code gets compiled |
| Comparing versions | Pin `--yjit-call-threshold` (3.3 raises it from 30 to 120 above 40k ISEQs) |
| Memory-constrained service | Check whether `code_gc_count` is non-zero before raising `--yjit-exec-mem-size` |

</details>

## 参考

- [Remote Ruby #150 — Yuh-Jit](https://www.remoteruby.com/2260490/episodes/13760992)
- [Ruby 3.1.0 Released](https://www.ruby-lang.org/en/news/2021/12/25/ruby-3-1-0-released/)（2021-12-25，YJIT 为实验特性、`--yjit`、x86-64 Unix）
- [Ruby 3.2.0 Released](https://www.ruby-lang.org/en/news/2022/12/25/ruby-3-2-0-released/)（2022-12-25，YJIT 不再实验、arm64、code GC、yjit-bench +41%）
- [Ruby 3.3.0 Released](https://www.ruby-lang.org/en/news/2023/12/25/ruby-3-3-0-released/)（2023-12-25，`RubyVM::YJIT.enable`、call threshold 30 → 120）
- [Shopify Engineering: YJIT — a basic block versioning JIT compiler for CRuby](https://shopify.engineering/yjit-just-in-time-compiler-cruby)（2021-10-14）
- [Shopify Engineering: Ruby 3.2's YJIT is Production-Ready](https://shopify.engineering/ruby-yjit-is-production-ready)（2023-01-17）
- [Shopify/yjit-bench](https://github.com/Shopify/yjit-bench)
- 站内：[Remote Ruby 技术摘录](/posts/remote-ruby-technical-notes/)

<details markdown="1">
<summary>English</summary>

- [Remote Ruby #150 — Yuh-Jit](https://www.remoteruby.com/2260490/episodes/13760992)
- [Ruby 3.1.0 Released](https://www.ruby-lang.org/en/news/2021/12/25/ruby-3-1-0-released/) (2021-12-25; YJIT experimental, `--yjit`, x86-64 Unix)
- [Ruby 3.2.0 Released](https://www.ruby-lang.org/en/news/2022/12/25/ruby-3-2-0-released/) (2022-12-25; YJIT no longer experimental, arm64, code GC, +41% on yjit-bench)
- [Ruby 3.3.0 Released](https://www.ruby-lang.org/en/news/2023/12/25/ruby-3-3-0-released/) (2023-12-25; `RubyVM::YJIT.enable`, call threshold 30 → 120)
- [Shopify Engineering: YJIT — a basic block versioning JIT compiler for CRuby](https://shopify.engineering/yjit-just-in-time-compiler-cruby) (2021-10-14)
- [Shopify Engineering: Ruby 3.2's YJIT is Production-Ready](https://shopify.engineering/ruby-yjit-is-production-ready) (2023-01-17)
- [Shopify/yjit-bench](https://github.com/Shopify/yjit-bench)
- On this site: [Remote Ruby technical notes](/posts/remote-ruby-technical-notes/)

</details>
