---
title: "把 Rails 当规格：Roundhouse 的编译期常量、Ractor 安全与基础设施账单"
date: 2026-12-21 09:00:00 -0600
categories: [ruby, notes]
tags: [remote-ruby, ruby, rails, ractor, compilation, performance, rubygems, infrastructure]
description: >-
  一集把「Rails 到底慢在哪」拆到编译层的对谈：Ractor 安全为什么不等于线程安全、Roundhouse 怎么把
  Rails 隐式契约变成显式规格并在 transpile 期一次性决定、口播基准 326 到 24,000 rps 该怎么读。
  另外两条硬账：Turbopuffer 的 S3+NVMe 让全量基础设施落在 $3–5k/月，而给一个功能加 Elasticsearch 的报价是 ~$30k/月。
---

> 素材：Remote Ruby #369 — Rails at Scale / Roundhouse，[remoteruby.com/2260490/episodes/19876448](https://www.remoteruby.com/2260490/episodes/19876448)。
> 原文摘录：[Remote Ruby 技术摘录](/posts/remote-ruby-technical-notes/)。
> 说明：本文是单期精读；节目里的数字（含 rps 与账单）均为口播、未复现，正文标「口播」。

这期的两个话题看起来不搭：Ractor 和「把 Rails 编译成别的语言」。但它们问的是同一个问题——**Rails 应用里哪些东西必须在运行时决定？** 前者的答案是「几乎所有可变状态」，后者试图把答案缩到「只有每请求的残留」。

顺着这条线走，节目里给出的三个坐标系特别好用：安全模型（thread-safe vs Ractor-safe）、时间模型（transpile time vs runtime）、成本模型（$3–5k vs ~$30k）。

## TL;DR

- 线程安全和 Ractor 安全是**方向相反的约束**：前者用锁保护共享可变状态，后者不允许共享可变状态存在。所以「我们库已经 thread-safe」完全推不出「可以跑进 Ractor」（@00:20:09）。
- Shopify 的 Ractor 化指南真正的阻塞点不是 Rails 本身，而是**依赖树**：`concurrent-ruby` 只有线程安全保证，Ractor-safe 的替代品仍然缺席（@00:18:05）。
- Roundhouse 的定位是一句话：「把 Rails 当规格，把部署目标当编译开关，而不是运行时选项」（@00:20:57）。同一个应用可以出 Rust/Swift 二进制、TypeScript bundle、Crystal/Go 服务、Elixir OTP 应用（@00:21:12）。
- 它的核心取舍是**把「每请求都不变」的决定提到编译期**，运行时只留「每请求残留」（@00:26:31）。这才是 rps 差异的来源，不是「Rust 比 Ruby 快」。
- 口播基准（同一台 Linux x86、blog fixture 渲 HTML index）：Rails+CRuby+YJIT 326、Rails on JRuby ~1,000、Roundhouse→CRuby+YJIT ~3,300、Roundhouse→JRuby 24,000（@00:25:16、@00:25:24、@00:25:40）。**没有公开 harness，别当基准引用。**
- RubyGems 一次性 yank 500+ 恶意包，起因是 AI agent 滥用共享发布基础设施（@00:09:05）；应对是 trusted publishing：固定 publisher 类型 + 仓库 owner + 仓库名 + workflow 文件名，凭证根本不存在（@00:10:59、@00:11:21）。

<details markdown="1">
<summary>English</summary>

Two topics that look unrelated — Ractors and "compile Rails into something else" — ask the same question: **which decisions in a Rails app must happen at runtime?** The first answers "nearly all mutable state"; the second tries to shrink that to "only the per-request residue".

Three coordinate systems from the episode make this usable: the safety model (thread-safe vs Ractor-safe), the time model (transpile time vs runtime), and the cost model ($3–5k vs ~$30k).

- Thread safety and Ractor safety are **opposite constraints**: one uses locks to protect shared mutable state, the other forbids shared mutable state outright. "Our library is thread-safe" does not imply "it can run inside a Ractor" (@00:20:09).
- The real blocker in Shopify's Ractor migration is not Rails but the **dependency tree**: `concurrent-ruby` only guarantees thread safety, and a Ractor-safe replacement is still missing (@00:18:05).
- Roundhouse states its position in one line: "treats Rails as a specification and the deployment target as a build flag rather than a runtime choice" (@00:20:57). One app can emit Rust/Swift binaries, a TypeScript bundle, Crystal/Go services, or an Elixir OTP app (@00:21:12).
- Its core trade is **hoisting every per-request-invariant decision to transpile time**, leaving only per-request residue at runtime (@00:26:31). That is where the rps difference comes from, not from "Rust is faster than Ruby".
- Spoken benchmark (same Linux x86 box, blog fixture rendering an HTML index): Rails + CRuby + YJIT 326, Rails on JRuby ~1,000, Roundhouse → CRuby + YJIT ~3,300, Roundhouse → JRuby 24,000 (@00:25:16, @00:25:24, @00:25:40). **No public harness — do not cite as a benchmark.**
- RubyGems yanked 500+ malicious gems at once, triggered by AI agents abusing shared publishing infrastructure (@00:09:05). The answer is trusted publishing: fix publisher type + repo owner + repo name + workflow filename, so no credential exists at all (@00:10:59, @00:11:21).

</details>

## 一、Ractor 安全不是「线程安全的加强版」

两种安全的约束方向相反，这点值得单独写一段：

| 模型 | 前提 | 保护手段 | 典型失败 |
| --- | --- | --- | --- |
| thread-safe | 允许共享可变状态 | 锁、原子操作、`Concurrent::Map` | 死锁、漏锁、复合操作不原子 |
| Ractor-safe | **禁止**共享可变状态 | 冻结、`make_shareable`、拷贝 | `Ractor::IsolationError`、常量重定义 |

所以「我们的 gem 已经是 thread-safe 的」是一个关于锁的陈述，而 Ractor 要的是「不存在需要锁的东西」。节目里嘉宾把缺口说得很准：

> "A Ractor-safe replacement for concurrent-ruby is still missing, since it only guarantees thread safety, not Ractor safety" —— @00:20:09

代码上两种模型的形状完全不同：thread-safe 是 `MUTEX.synchronize { @counter += 1 }`——变量身份不变，靠锁串行化；Ractor-safe 是 `Ractor.make_shareable({ "timeout" => 5 }.freeze)`——状态要么不可变、要么根本不跨边界，`Ractor.shareable?` 会直接告诉你它能不能进 Ractor。

落到工程上，Shopify 的指南（@00:18:05）真正的意思是：**这是一个依赖树的普查任务，不是一次框架升级**。你 `bundle list` 出来的每一个 gem 都要回答「它有没有类级可变状态、有没有 memoize 到类变量、有没有注册全局回调」——只要有一个「有」，那条路径就不能进 Ractor。

<details markdown="1">
<summary>English</summary>

The two safety models pull in opposite directions:

| Model | Premise | Protection | Typical failure |
| --- | --- | --- | --- |
| thread-safe | Shared mutable state is allowed | Locks, atomics, `Concurrent::Map` | Deadlocks, missed locks, non-atomic compound ops |
| Ractor-safe | Shared mutable state is **forbidden** | Freezing, `make_shareable`, copying | `Ractor::IsolationError`, constant redefinition |

So "our gem is already thread-safe" is a statement about locks, while Ractors want "nothing that needs a lock". The guest puts the gap precisely:

> "A Ractor-safe replacement for concurrent-ruby is still missing, since it only guarantees thread safety, not Ractor safety" —— @00:20:09

In code the shapes differ completely: thread-safe is `MUTEX.synchronize { @counter += 1 }` — stable identity, serialized by a lock; Ractor-safe is `Ractor.make_shareable({ "timeout" => 5 }.freeze)` — state is either immutable or never crosses the boundary, and `Ractor.shareable?` tells you outright whether it can enter a Ractor.

In engineering terms, what Shopify's guide (@00:18:05) really says is: **this is a census of the dependency tree, not a framework upgrade**. Every gem from `bundle list` must answer "does it keep class-level mutable state, memoize into class variables, register global callbacks?" — one "yes" and that code path cannot enter a Ractor.

</details>

## 二、Roundhouse：Rails 是规格，目标是编译开关

> "Roundhouse treats Rails as a specification and the deployment target as a build flag rather than a runtime choice" —— @00:20:57

这句话里「specification」是关键：Rails 应用的语义（路由、关联、校验、模板）不再只是**运行时解释的约定**，而是被当成一份可以离线消费的规格说明。同一份规格，可以出不同的产物（@00:21:12）：Rust/Swift 二进制、TypeScript bundle、Crystal/Go 服务、Elixir OTP 应用、Kotlin/C#、Python 项目，或者 Spindle 编译后的 Ruby。

对照着看，传统 Rails 的每个请求都要重新「解释」这些约定：`belongs_to :author` 写进 `_reflections` 的 AssociationReflection、`has_many :comments` 生成回调链、`validates :title` 生成一组 `ActiveModel::Validations` 闭包。每个请求都会经过它们——反射查表、回调分发、正则匹配。

Roundhouse 的处理是把这些「每个请求结果都一样」的东西搬到编译期：关联的读取变成静态字段访问，校验变成内联判断，模板变成预编译的字符串拼接。这不是「更快的解释器」，而是**把解释这一步从时间轴上删掉**。

口径上要克制：`roundhouse-rb/roundhouse` 仓库存在、语言是 Rust、描述就是这句原话，但它是**实验**。它指出的方向（把 Rails 的隐式契约变成显式规格）比它现在的完成度重要得多。

<details markdown="1">
<summary>English</summary>

> "Roundhouse treats Rails as a specification and the deployment target as a build flag rather than a runtime choice" —— @00:20:57

"Specification" is the load-bearing word: the semantics of a Rails app (routes, associations, validations, templates) stop being **conventions interpreted at runtime** and become a document that can be consumed offline. From one specification you can emit different artifacts (@00:21:12): Rust/Swift binaries, a TypeScript bundle, Crystal/Go services, an Elixir OTP app, Kotlin/C#, a Python project, or Ruby compiled by Spindle.

A conventional Rails request re-interprets those conventions every time: `belongs_to :author` lands in `_reflections` as an AssociationReflection, `has_many :comments` builds a callback chain, `validates :title` generates a set of `ActiveModel::Validations` closures. Every request walks them — reflection lookup, callback dispatch, regex matching.

Roundhouse moves the parts whose result is identical on every request to compile time: association reads become static field access, validations become inlined checks, templates become precompiled string concatenation. This is not "a faster interpreter" but **deleting the interpret step from the timeline**.

Be restrained in how you cite it: `roundhouse-rb/roundhouse` exists, is written in Rust, and its description is that exact sentence — but it is an **experiment**. The direction it points at (turning Rails' implicit contracts into an explicit spec) matters far more than its current completeness.

</details>

## 三、编译期常量与每请求残留

> "Roundhouse makes once at transpile time. Only the per request residue survives at runtime" —— @00:26:31

这句话提供了一个可操作的判据。对任何一段初始化逻辑问一句：**它在两个请求之间会变吗？**

| 东西 | 每请求会变？ | 该在哪决定 |
| --- | --- | --- |
| 路由表、关联定义、校验规则 | 否 | transpile time |
| 模板的静态骨架 | 否 | transpile time |
| `I18n` 的默认 locale 表 | 否（直到你 reload） | transpile time + 显式失效 |
| 当前用户、`request.params` | 是 | runtime |
| 数据库查询结果 | 是 | runtime |
| 特性开关、动态配置 | 是 | runtime（显式边界） |

最后一行是这类系统的真实风险面：**任何「运行时可变」的东西都会变成逃逸口**。Rails 里这类逃逸口特别多——`ActiveSupport::CurrentAttributes`、`Rails.application.config` 的运行时改写、`class_attribute`、reloader。把它们列成清单，是评估任何 AOT/编译方案的第一步，因为它们决定「到底有多少东西真的能静态化」。

一个具体的例子：`config/initializers` 里读 YAML 填充 `Feature.flags` 的那段（`Rails.application.config.after_initialize { Feature.flags = YAML.load_file(...) }`），在「每请求不变」这个判据下是可静态化的，但**只能在你接受「改 flag 要重新发布」**的前提下。一旦你要求热更新，它就是 runtime 边界，必须显式承认，而不是假装它在编译期。

<details markdown="1">
<summary>English</summary>

> "Roundhouse makes once at transpile time. Only the per request residue survives at runtime" —— @00:26:31

That yields an operational test. Ask of any initialization logic: **does it change between two requests?**

| Thing | Changes per request? | Where it should be decided |
| --- | --- | --- |
| Route table, associations, validations | No | transpile time |
| The static skeleton of templates | No | transpile time |
| `I18n` default locale tables | No (until reload) | transpile time + explicit invalidation |
| Current user, `request.params` | Yes | runtime |
| Database query results | Yes | runtime |
| Feature flags, dynamic config | Yes | runtime (explicit boundary) |

The last row is the real risk surface: **anything mutable at runtime becomes an escape hatch**. Rails has many — `ActiveSupport::CurrentAttributes`, runtime rewrites of `Rails.application.config`, `class_attribute`, the reloader. Listing them is step one for evaluating any AOT or compilation approach, because they decide how much is genuinely static.

A concrete case: the `config/initializers` snippet that loads YAML into `Feature.flags` (`Rails.application.config.after_initialize { Feature.flags = YAML.load_file(...) }`). By the "invariant per request" test it is statically hoistable — but **only if you accept that changing a flag requires a deploy**. Once hot reload is required, it is a runtime boundary that must be admitted explicitly rather than pretended to be compile-time.

</details>

## 四、口播基准：326 到 24,000 该怎么读

同一台 Linux x86 机器，blog fixture 渲染 HTML index：

| 形态 | rps |
| --- | --- |
| Rails on CRuby + YJIT | 326 |
| Rails on JRuby | ~1,000 |
| Roundhouse → CRuby + YJIT | ~3,300 |
| Roundhouse → JRuby | **24,000** |

（@00:25:16、@00:25:24、@00:25:40，全部口播，没有公开 harness。）

读这张表要注意三件事，否则会被数字带偏：

1. **fixture 选的是 blog 渲染**，也就是「模板 + 关联读取」最重、动态特性最少的场景——恰好是静态化收益最大的形状。换成表单校验密、动态 `send` 多的应用，倍数会明显缩。
2. **JRuby 的两个数字差 7 倍**（~1,000 → 24,000），说明起作用的不是「JRuby 快」，而是「JIT 拿到的是一份更适合优化的代码」。同样的 JIT，输入不同，结果差一个数量级。
3. **326 → ~3,300 是 10 倍**，这个量级和「换语言重写」的常见收益同阶。所以真正的结论不是「Roundhouse 值得用」，而是「Rails 的解释开销在这一类负载上大约是 10 倍」。

<details markdown="1">
<summary>English</summary>

Same Linux x86 box, blog fixture rendering an HTML index:

| Form | rps |
| --- | --- |
| Rails on CRuby + YJIT | 326 |
| Rails on JRuby | ~1,000 |
| Roundhouse → CRuby + YJIT | ~3,300 |
| Roundhouse → JRuby | **24,000** |

(@00:25:16, @00:25:24, @00:25:40 — all spoken, no public harness.)

Read it with three caveats, or the numbers will mislead you:

1. **The fixture is blog rendering** — the shape where templates and association reads dominate and dynamic features are rare, exactly where staticization pays most. For an app dense with form validation and dynamic `send`, the multiple shrinks noticeably.
2. **The two JRuby numbers differ by 7x** (~1,000 → 24,000), which shows the win is not "JRuby is fast" but "the JIT receives code that is easier to optimize". Same JIT, different input, an order of magnitude apart.
3. **326 → ~3,300 is 10x**, the same order as the usual payoff of a language rewrite. So the conclusion is not "adopt Roundhouse" but "on this class of workload, Rails' interpretation overhead is roughly 10x".

</details>

## 五、Spindle：全程序类型推断 → C → 单二进制

同类方向的另一条路是 Spindle：

> "Spindle compiles Ruby source code into standalone native executables, performs whole program type inference and generates optimized C code" —— @00:40:21

三个动词对应三个可验证的性质：**whole program**（整个程序一起看，才有推断的前提）、**type inference**（不要求你写类型标注）、**generated C**（先把动态语言压到 C，再交给现成的 C 编译器做优化）。产物是**自包含**的单二进制，部署形态接近 Go。

它和 YJIT 是两种时间观：

| 方案 | 类型信息何时可得 | 优化何时发生 | 代价 |
| --- | --- | --- | --- |
| YJIT / ZJIT | 运行时 profile | 热路径上，将来 | 预热期、profile 偏斜 |
| Spindle 类 AOT | 编译期（全程序） | 构建时，一次 | 失去 `eval`/`method_missing` 的自由 |

注意归属：摘录的局限里写得很清楚——转写时而写成 `Spinel`，嘉宾也一度说成「matz 的项目」，按上下文回查更可能是 Sam Ruby 的 Spindle。**名字和归属都有残余不确定性**，本文只按机制讲：`matz/spinel` 是另一条相关的 AOT 编译器路线，可以对照阅读，但别把两者的作者混为一谈。

值得抄的是判断方式：AOT 编译 Ruby 的天花板不在代码生成，而在**你能不能界定一个「Ruby 子集」**——一旦应用里出现 `eval`、`define_method` 动态定义、`method_missing` 代理，全程序推断就得退化成保守假设，收益当场消失。

<details markdown="1">
<summary>English</summary>

The other route in the same direction is Spindle:

> "Spindle compiles Ruby source code into standalone native executables, performs whole program type inference and generates optimized C code" —— @00:40:21

Three verbs, three checkable properties: **whole program** (you must see everything to infer anything), **type inference** (no annotations required from you), **generated C** (squash the dynamic language to C, then let an existing C compiler optimize). The artifact is a **self-contained** single binary, close to Go's deployment shape.

It and YJIT hold different views of time:

| Approach | When type info exists | When optimization happens | Cost |
| --- | --- | --- | --- |
| YJIT / ZJIT | Runtime profile | On hot paths, later | Warm-up, profile skew |
| Spindle-style AOT | Compile time (whole program) | At build time, once | Loses the freedom of `eval`/`method_missing` |

On attribution, the excerpt is explicit: the transcript sometimes writes `Spinel`, and the guest once called it "matz's project", while cross-checking suggests Sam Ruby's Spindle. **Both the name and the attribution carry residual uncertainty**, so this post sticks to the mechanism; `matz/spinel` is a related AOT compiler line worth reading alongside, but do not conflate the authors.

The transferable judgment: the ceiling of AOT-compiling Ruby is not code generation but **whether you can define a "Ruby subset"**. The moment `eval`, dynamically defined `define_method`, or `method_missing` proxies appear, whole-program inference degrades to conservative assumptions and the payoff vanishes.

</details>

## 六、基础设施经济学：$3–5k/月与 ~$30k/月

两个口播数字，形状比数值重要。

**存储分层**：Turbopuffer 把向量存 S3（极便宜），用 NVMe 做缓存，并且专门挑 SSD 快的 EC2 机型（@00:42:18）。这是「热数据放本地、全量放对象存储」的标准做法，但它能被讨论，是因为对象存储把「保存一切」的成本压到了可以忽略的量级。

**别为单个功能养一个集群**：Readwise 的全量基础设施是 **$3–5k/月**，而「给一个功能加 Elasticsearch」的报价是 **~$30k/月**（@00:43:06）。关键不在差价 6–10 倍，而在**结构**：

| 口径 | 全量基础设施 | 一个搜索集群 |
| --- | --- | --- |
| 成本形状 | 随流量线性 | 随「有没有这个功能」阶跃 |
| 运维面 | 一套 | 再多一套（分片、副本、JVM 堆、重建索引） |
| 扩容单位 | 实例 | 节点 + 分片 |
| 失败模式 | 变慢 | 集群变红、索引落后、主分片未分配 |

这个对照的用法很具体：当有人提「上 Elasticsearch 吧」，先把报价按上表拆开——多数时候你真正需要的是 `ILIKE`/`pg_trgm` 加一个缓存层，而不是一个新集群。

<details markdown="1">
<summary>English</summary>

Two spoken numbers; the shape matters more than the values.

**Storage tiering**: Turbopuffer keeps vectors in S3 (extremely cheap) with NVMe as cache, deliberately picking EC2 instance types with fast SSDs (@00:42:18). That is the standard "hot data local, everything in object storage" pattern — and it is only discussable because object storage pushed "keep everything" to a negligible cost.

**Do not run a cluster for one feature**: Readwise's entire infrastructure is **$3–5k/month**, while the quote for "add Elasticsearch to one feature" was **~$30k/month** (@00:43:06). The point is not the 6–10x gap but the **structure**:

| Dimension | Whole infrastructure | One search cluster |
| --- | --- | --- |
| Cost shape | Linear with traffic | Step function on "do we have this feature" |
| Ops surface | One system | One more (shards, replicas, JVM heap, reindexing) |
| Scaling unit | Instances | Nodes + shards |
| Failure mode | Slower | Red cluster, stale index, unassigned primaries |

The use is concrete: when someone says "let's add Elasticsearch", take the quote apart with that table — most of the time what you need is `ILIKE`/`pg_trgm` plus a cache layer, not a new cluster.

</details>

## 七、RubyGems trusted publishing：把 API key 换成「待发布者」

供应链这节的起因很直接：RubyGems **一次性 yank 500+ 恶意包**，触发点是 AI agent 滥用共享的发布基础设施（@00:09:05）。共享意味着一旦有人拿到凭证，他能以任何人的名义发版。

trusted publishing 的机制是**取消长期凭证**：发布条目里固定四件事——publisher 类型（GitHub Actions）、仓库 owner、仓库名、workflow 文件名（@00:10:59），于是「凭证根本不存在」（@00:11:21）。

```yaml
# .github/workflows/push_gem.yml
on: { push: { tags: ["v*"] } }
permissions:
  contents: read
  id-token: write   # 换 OIDC token 用，不给任何长期密钥
jobs:
  push:
    runs-on: ubuntu-latest
    steps:
      - uses: actions/checkout@v4
      - uses: rubygems/release-gem@v1   # 构建好的 gem 交给 OIDC 发布
```

信任链变成：RubyGems 只认「这个 OIDC token 来自 owner/repo 的这个 workflow 文件」，而 OIDC token 由 GitHub 签发、只在这次 job 里有效。四件事里任何一项不匹配就发不出去——**这正好把「共享凭证」的攻击面清零**。

代价要认：发布路径绑定在单一 CI 上（本地 `gem push` 需另开 fallback），workflow 文件名变更要同步条目，私有仓库和自建 runner 的组合要多验一遍。对开源 gem 这是明显的净收益。

<details markdown="1">
<summary>English</summary>

The supply-chain section starts from an incident: RubyGems **yanked 500+ malicious gems at once**, triggered by AI agents abusing shared publishing infrastructure (@00:09:05). Shared means one compromised credential can publish in anyone's name.

Trusted publishing removes the long-lived credential: the publishing entry pins four things — publisher type (GitHub Actions), repo owner, repo name, workflow filename (@00:10:59) — so "the credential simply does not exist" (@00:11:21).

```yaml
# .github/workflows/push_gem.yml
on: { push: { tags: ["v*"] } }
permissions:
  contents: read
  id-token: write   # for OIDC exchange; no long-lived secret at all
jobs:
  push:
    runs-on: ubuntu-latest
    steps:
      - uses: actions/checkout@v4
      - uses: rubygems/release-gem@v1   # hands the built gem to OIDC publishing
```

The trust chain becomes: RubyGems only accepts "an OIDC token issued for this workflow file in owner/repo", and GitHub issues that token for this one job. Any of the four fields failing to match means no publish — **which zeroes out the shared-credential attack surface**.

Accept the costs: publishing is bound to one CI (keep a fallback for local `gem push`), renaming the workflow file means updating the entry, and private repos with self-hosted runners need extra validation. For open-source gems this is a clear net win.

</details>

## 要做什么

| 场景 | 动作 |
| --- | --- |
| 评估「能不能上 Ractor」 | 对 `bundle list` 逐个查类级可变状态 / 全局回调，而不是只看框架 |
| 想用 Ractor 提速 | 先把跨边界的对象 `Ractor.make_shareable`，并确认没有 `concurrent-ruby` 之类只保证 thread-safe 的依赖 |
| 评估 AOT / 编译方案 | 先按「每请求是否会变」给初始化逻辑分类，列出所有 runtime 逃逸口 |
| 看到 rps 对比图 | 先问 fixture 是什么负载；模板渲染类负载的静态化收益最大 |
| 要做性能宣称 | 自己写 harness 复现，不要把口播数字当基准 |
| 有人说「上 Elasticsearch」 | 按成本形状/运维面/扩容单位拆报价，先试 `pg_trgm` + 缓存 |
| 存储又大又热 | 全量放对象存储、热数据放本地 NVMe，并挑 SSD 快的机型 |
| 发布 gem | 改用 trusted publishing，配 `id-token: write` + `rubygems/release-gem`，删掉长期 API key |

<details markdown="1">
<summary>English</summary>

| Case | Action |
| --- | --- |
| Evaluating "can we use Ractors" | Check every `bundle list` entry for class-level mutable state and global callbacks, not just the framework |
| Wanting Ractors for speed | `Ractor.make_shareable` everything crossing the boundary and confirm no thread-only dependency such as `concurrent-ruby` |
| Evaluating AOT or compilation | Sort initialization logic by "does it change per request" and list every runtime escape hatch |
| Looking at an rps comparison | Ask what the fixture is; template-rendering workloads gain the most from staticization |
| Making a performance claim | Build your own harness; do not cite spoken numbers as a benchmark |
| Someone says "add Elasticsearch" | Decompose the quote by cost shape, ops surface, scaling unit; try `pg_trgm` plus caching first |
| Storage that is both large and hot | Everything in object storage, hot data on local NVMe, on instance types with fast SSDs |
| Publishing a gem | Switch to trusted publishing with `id-token: write` and `rubygems/release-gem`; delete the long-lived API key |

</details>

## 参考

- [Remote Ruby #369 — Rails at Scale / Roundhouse](https://www.remoteruby.com/2260490/episodes/19876448)
- [roundhouse-rb/roundhouse](https://github.com/roundhouse-rb/roundhouse)（实验项目，Rust）
- [Ruby 文档：Ractor](https://docs.ruby-lang.org/en/master/Ractor.html)
- [RubyGems Guides: Trusted Publishing](https://guides.rubygems.org/trusted-publishing/)、[RubyGems Blog: Trusted Publishing（2023-12-14）](https://blog.rubygems.org/2023/12/14/trusted-publishing.html)
- [matz/spinel](https://github.com/matz/spinel)——口播里提到的相关 AOT 编译器；Spindle 的名字与归属见上文说明，未完全核实
- [intertwingly.net](https://intertwingly.net/blog/)——摘录用来回查 Spindle 归属的博客
- 单期摘录与全量索引：[Remote Ruby 技术摘录](/posts/remote-ruby-technical-notes/)

<details markdown="1">
<summary>English</summary>

- [Remote Ruby #369 — Rails at Scale / Roundhouse](https://www.remoteruby.com/2260490/episodes/19876448)
- [roundhouse-rb/roundhouse](https://github.com/roundhouse-rb/roundhouse) (experimental, Rust)
- [Ruby docs: Ractor](https://docs.ruby-lang.org/en/master/Ractor.html)
- [RubyGems Guides: Trusted Publishing](https://guides.rubygems.org/trusted-publishing/), [RubyGems Blog: Trusted Publishing (2023-12-14)](https://blog.rubygems.org/2023/12/14/trusted-publishing.html)
- [matz/spinel](https://github.com/matz/spinel) — a related AOT compiler mentioned on the show; name and attribution for Spindle are discussed above and not fully verified
- [intertwingly.net](https://intertwingly.net/blog/) — the blog used to cross-check Spindle's attribution
- Episode excerpt and full index: [Remote Ruby technical excerpts](/posts/remote-ruby-technical-notes/)

</details>
