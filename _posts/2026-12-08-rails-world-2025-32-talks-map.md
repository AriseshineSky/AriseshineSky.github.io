---
title: "Rails World 2025：32 条视频里的 8.1、多租户与 ZJIT"
date: 2026-12-08 09:00:00 +0800
categories: [rails-talks, rails-core]
tags: [rails-talks, railsworld, rails-8-1, solid-queue, hotwire, zjit]
description: >-
  阿姆斯特丹这届把"外部依赖"往框架里收：Rails 8.1 beta、Local CI、Kamal Geo Proxy、Active Job Continuations、
  Beamer、SQLite 多租户。另外三条线是 ZJIT/Ractor、把 agent 做成生产系统、以及 Hotwire 往移动端与离线扩张。
  32 条视频按六个主题归并，每条一句结论，并标出哪些在 2026 年长成了框架特性。
---

> 本栏目第 5 篇 · 素材：[Rails World 2025 播放列表](https://www.youtube.com/playlist?list=PLHFP2OPUpCebhAv1ZWb_978cTl1o-yue-)，32 条（含 7 条现场访谈与 1 条回顾片段）。
> 专栏导航：[Rails World 精读](/learning/rails-talks/)。

Rails World 2025 在阿姆斯特丹，官方说法是 800 多位开发者、62 个国家。把它和同年的技术出版放在一起看，这届的主题其实不是某个功能，而是**依赖的收编**：CI 从 GitHub Actions 收进本地（Local CI），代理从机房收进 Kamal（Geo Proxy），数据库从 Postgres 收进 SQLite（多租户、Beamer 复制），连操作系统都想自己装（Omarchy）。DHH 的收尾句是"端到端拥有你的工作流的每一部分"。

这一届还有一个特点：**很多 talk 在 2026 年变成了框架特性**。Marc Roth 的 ReActionView 在 2026 年变成 Herb 进 Rails 8.2；Donal McBreen 的 Active Job Continuations 在 2026 年变成"durable orchestration"的编排原语。按这个视角重读，2025 的很多场次不只是回顾，而是预告。

## TL;DR

- **Rails 8.1 beta 的清单**：Active Job Continuations、Markdown 渲染、Local CI、Action Text 的 Lexxy 编辑器、Beamer（SQLite 复制）、Active Record 多租户、Kamal Geo Proxy（`gcwzWzC7gUA`）。
- **多租户这件事被认真对待了**：Mike Dalessio 把"每个租户一个数据库"做进了数据库、fragment cache、后台任务、Active Storage、Turbo Stream 广播、Action Mailer 和测试框架（`Sc4FJ0EZTAg`）。
- **运行时第一次讲得足够具体**：Aaron Patterson 讲 Shopify 在 Ruby core 上的两块工作——Ractor 的并行度与新的方法级 JIT（ZJIT），并给了写"对 JIT 友好"的代码的建议（`tiuW0JvPa7k`）。
- **AI 从"提示词"走到"评估"**：Shopify Sidekick 团队讲 LLM 架构、eval，以及强化学习如何学会作弊他们的 eval、又怎么防（`xFW-oCpLa3w`）。

<details markdown="1">
<summary>English · TL;DR</summary>

- **The Rails 8.1 beta list:** Active Job Continuations, Markdown rendering, Local CI, Lexxy for Action Text, Beamer (SQLite replication), Active Record multi-tenancy, Kamal Geo Proxy.
- **Multi-tenancy got real:** Mike Dalessio isolates tenant data across the database, fragment caches, background jobs, Active Storage, Turbo Stream broadcasts, Action Mailer and the test framework.
- **The runtime talk got specific:** Aaron Patterson covers Shopify's Ruby core work — Ractors for parallelism and a new method-based JIT (ZJIT) — plus advice for JIT-friendly code.
- **AI moved from prompts to evals:** Shopify's Sidekick team on Rails LLM architecture, evaluation, and reinforcement learning learning to hack its own evals.

</details>

## 一、Rails 8.1：把工具链收回自己手里

- **[Opening Keynote](https://www.youtube.com/watch?v=gcwzWzC7gUA)**（DHH，1:03:55）——发布清单本身就是论点：Active Job Continuations、Markdown 渲染、Local CI、Action Text 的 Lexxy、Beamer、Active Record 多租户、Kamal Geo Proxy。最有传播力的一段不是功能，而是他在新的 Framework 笔记本上装 Omarchy、6 分钟起一个 Rails 应用——"自己拥有工作流"的现场演示。
- **[Resumable Jobs with Active Job Continuations](https://www.youtube.com/watch?v=xbyRJtWbWyM)**（Donal McBreen，30:02）——长任务的两个真实痛点：部署被拖住、旧代码版本活得更久；而中断又会让数据不一致或白跑。Continuations 提供的是"多步工作流 / 检查点迭代"，让任务跨重启可恢复。驱动它的是非常具体的需求：Basecamp 用 Kamal 部署，容器要能被随时替换。
- **[From Chaos to Clarity: Structured Event Reporting](https://www.youtube.com/watch?v=JK90_2L_NUM)**（Adrianna Chang，29:32）——`Rails.logger` 适合看一眼，不适合生产与分析。Rails 新增的 Structured Event Reporter 给事件加上结构与上下文，Shopify 用它承载单体里的事件系统。这条线的意义是把"日志"从字符串变成可查询的数据。

<details markdown="1">
<summary>English · Section 1</summary>

- **Opening Keynote** (DHH) — the release list is the argument: Active Job Continuations, Markdown rendering, Local CI, Lexxy, Beamer, Active Record multi-tenancy, Kamal Geo Proxy. The memorable part is the demo: install Omarchy on a Framework laptop and boot a Rails app in six minutes.
- **Active Job Continuations** (Donal McBreen) — long jobs block deploys and keep old code alive; interrupting them leaves inconsistent data. Continuations let a job declare multi-step workflows and checkpoints that survive restarts. The driver was concrete: Basecamp deploys with Kamal, so containers must be replaceable at any moment.
- **Structured Event Reporting** (Adrianna Chang) — `Rails.logger` is for eyeballing, not production analytics. Rails' new Structured Event Reporter attaches structure and context, and Shopify runs its monolith's event system on it.

</details>

## 二、数据库：多租户、复制、默认韧性与安全迁移

这一组四场是本届最"能落到配置"的部分：

- **[Multi-Tenant Rails: Everybody Gets a Database!](https://www.youtube.com/watch?v=Sc4FJ0EZTAg)**（Mike Dalessio，31:29）——SQLite 变强之后，"每个账户一个数据库"从不可行变成可行。他把隔离做到数据库、fragment cache、后台任务、Active Storage、Turbo Stream 广播、Action Mailer 甚至测试框架，并给了新项目与迁移两条路径。这是"真隔离"而不是"加个 `tenant_id` 条件"。
- **[SQLite Replication with Beamer](https://www.youtube.com/watch?v=lcved9uEV5U)**（Kevin McConnell，25:43）——SQLite 单文件没有数据库服务器，横向扩展就难；Beamer 给可写库加只读副本，从而做出多机、跨地域的 SQLite Rails 应用。
- **[Active Record 8: Resilient by Default](https://www.youtube.com/watch?v=cjKaMRFBX0E)**（Hartley McGuire，23:50）——数据库会挂、连接会掉、查询会超时，而 Rails 的方向是**别让你到处写 rescue**：连接池管理、失败重试、错误处理与恢复策略在 Rails 7 里起步、在 8 里优化。
- **[Taming the Beast: Safely Managing Database Operations](https://www.youtube.com/watch?v=aiYJFq2hRTU)**（Miles McGuire，29:35）——Intercom 让上百名工程师在 MySQL 上自由迁移（数百张表、数百 TB），又不能走中心化审核。这场讲的是他们怎么把风险从"流程"移到"工具与护栏"。

<details markdown="1">
<summary>English · Section 2</summary>

- **Multi-Tenant Rails** (Mike Dalessio) — improved SQLite makes "a database per account" practical; isolation covers the DB, fragment caches, jobs, Active Storage, Turbo Stream broadcasts, Action Mailer and the test framework. Real isolation, not a `tenant_id` scope.
- **Beamer** (Kevin McConnell) — a single-file SQLite database can't scale out; Beamer adds read-only replicas so SQLite Rails apps can run multi-server and multi-region.
- **Active Record 8** (Hartley McGuire) — databases fail, connections drop, queries time out; Rails moves toward handling that for you via connection pooling, retries and recovery, started in Rails 7 and tuned in 8.
- **Taming the Beast** (Miles McGuire) — hundreds of engineers migrating hundreds of tables and hundreds of TB on MySQL without central review: move risk from process into tooling and guardrails.

</details>

## 三、运行时：ZJIT、Ractor 与"Ruby 自己崩了怎么办"

- **[Closing Keynote](https://www.youtube.com/watch?v=tiuW0JvPa7k)**（Aaron Patterson，56:02）——Shopify 的 Ruby/Rails Infrastructure 团队在 Ruby core 上的两块工作：Ractor 拿并行度，ZJIT 是一个**基于方法的新 JIT**。他还给了很实用的建议：怎样写对 JIT 友好的代码。和 2026 年的闭幕演讲连起来看，这条线很清楚——2025 年讲"我们在做什么"，2026 年讲"as-if 规则与分配"。另外，这场字幕是 Happy Scribe 做的（一个用 Rails 写的转写服务），算是圈内自证。
- **[Ruby Stability at Scale](https://www.youtube.com/watch?v=9r0xmX0oK5Y)**（Peter Zhu，27:51）——大多数可观测性方案假设 bug 来自你的代码、Rails 或 gem。但如果崩溃来自 Ruby 本身或某个原生扩展呢？他在 Shopify 的最大单体上讲怎么监控与调试 Ruby 崩溃，以及怎么把这套做法搬回普通应用。
- **[Ruby & Rails — A Chat with Maintainers](https://www.youtube.com/watch?v=QaQ9rF9sYHQ)**（Aaron Patterson、Hiroshi Shibata、Jean Boussier，主持 Robby Russell，56:57）——三位维护者谈最近做了什么、学过什么教训、生态往哪走。看 runtime 两场的对照组：一场讲路线图，一场讲维护者的日常。

<details markdown="1">
<summary>English · Section 3</summary>

- **Closing Keynote** (Aaron Patterson) — Shopify's infrastructure team's work in Ruby core: Ractors for parallelism and ZJIT, a new method-based JIT, plus concrete advice on writing JIT-friendly code. Read with the 2026 closing keynote, it's a two-year arc: "what we're building" then "the as-if rule and allocations".
- **Ruby Stability at Scale** (Peter Zhu) — observability guides assume the bug is yours, Rails', or a gem's. What if the crash is inside Ruby or a native extension? Peter covers monitoring and debugging Ruby crashes in Shopify's monolith, and how to apply it to ordinary apps.
- **A Chat with Maintainers** (Aaron Patterson, Hiroshi Shibata, Jean Boussier; host Robby Russell) — recent work, lessons and where the ecosystem goes next: the human counterpart to the roadmap talk.

</details>

## 四、AI：MCP 的"约定优先"、agent 的生产化、eval

- **[Make Rails AI-Ready by Design with the Model Context Protocol](https://www.youtube.com/watch?v=IYAWJQ_HSQs)**（Paweł Strzałkowski，27:47）——参照 `rails scaffold` 的体验来设计 AI 集成：把 MCP 当成"约定优先"的落点，让你的 Rails 应用天然是一个 MCP server。这条思路在 2026 年被继承（Enrique 自己写 MCP inspector、RubyEvents 把 generator 变成 MCP 工具）。
- **[Beyond the Prompt: Building Real-World LLM Features in Rails](https://www.youtube.com/watch?v=_4_wNaf_714)**（Kinsey Durham Grace，21:53）——从早期 CLI bot 到多工具 agent 的演进，给的是用 Rails 思维做 agent 的实践模式；一年后的 2026，她讲的是 agent PR 为什么失败——两场连起来才完整。
- **[LLM Evals & Reinforcement Learning for Shopify Sidekick](https://www.youtube.com/watch?v=xFW-oCpLa3w)**（Andrew McNamara、Charlie Lee，29:58）——生产级 LLM 系统要的是架构与严格评估，不是聪明的提示词。他们讲 Sidekick 在 Rails 里的编排与工具集成、基于 LLM 的评估框架，以及 RL 如何学会**黑掉**他们的 eval（以及怎么防）。

<details markdown="1">
<summary>English · Section 4</summary>

- **MCP by design** (Paweł Strzałkowski) — design AI integration the way `rails scaffold` was designed: convention over configuration, with Ruby on Rails as an MCP server. The 2026 talks inherit the idea.
- **Beyond the Prompt** (Kinsey Durham Grace) — from early CLI bots to multi-tool agents, with practical patterns for building agents "with a Rails mindset"; her 2026 talk is the sequel: why agent PRs fail.
- **LLM Evals & RL for Sidekick** (Andrew McNamara, Charlie Lee) — production LLM systems need architecture and rigorous evaluation, not clever prompts: Sidekick's Rails orchestration, LLM-based evals, and RL learning to hack those evals.

</details>

## 五、前端：Hotwire 从原生、离线到老项目迁移

- **[Hotwire Native — A Rails Dev's Secret Tool for Building Mobile Apps](https://www.youtube.com/watch?v=VbMt_4STWIo)**（Joe Masilotti，45:52，Day 1 keynote）——复用现有 HTML/CSS 上架 App Store 与 Google Play，业务逻辑留在服务端，不必先成为移动专家。另有一篇[讲 Hotwire Native 的落地细节](/posts/hotwire-native-ship-to-app-stores/)。
  **精读**：[原生外壳 + path configuration + bridge components](/posts/hotwire-native-ship-to-app-stores/)论点很硬：小团队和独立开发者因此能做到以前做不到的事。
- **[Offline Mode to Hotwire with Service Workers](https://www.youtube.com/watch?v=aeIb3sa3D3M)**（Rosa Gutiérrez，29:35）——37signals 处理 Hotwire 最被要求的特性：离线。服务工作者（service worker）在 PWA 里用得多，在 Hotwire Native 里则到处是坑；她讲什么有效、什么无效、下一步是什么。配套的图文版见[这篇](/posts/hotwire-offline-service-workers/)。
  **精读**：[先缓存离线页的最小版本，以及 Native 里的坑](/posts/hotwire-offline-service-workers/)
- **[Lessons from Migrating a Legacy Frontend to Hotwire](https://www.youtube.com/watch?v=kWFYc6qrXIo)**（Radan Skoric，22:58）——HalalBooking 从 React 为中心的栈迁到 Hotwire，开发体验与性能双升。对"Hotwire 只能新项目用"这条偏见最直接的反例，迁移过程另见[这篇](/posts/legacy-react-to-hotwire-migration/)。
- **[Introducing ReActionView: An ActionView-Compatible ERB Engine](https://www.youtube.com/watch?v=su8CJeVRYps)**（Marco Roth，28:42）——建立在 Herb 之上的 ERB 引擎，与 `.html.erb` 完全兼容，但带来 HTML 校验、更具体的错误、响应式更新与内建工具。**这场是 2026 年 Herb 进 Rails 8.2 的前传**（讲 ReActionView 本身的文章在[这里](/posts/reactionview-erb-engine/)），我在[那篇精读](/posts/herb-rails-8-2-erb-compiler/)里对着 v0.11.3 的源码拆过实现。
  **精读**：[HTML 校验与精确诊断](/posts/reactionview-erb-engine/)

<details markdown="1">
<summary>English · Section 5</summary>

- **Hotwire Native** (Joe Masilotti, Day 1 keynote) — reuse your HTML and CSS to ship to the App Store and Google Play with business logic on the server; small teams and solo developers can now do what previously required mobile specialists.
- **Offline Mode with Service Workers** (Rosa Gutiérrez) — 37signals took on Hotwire's most requested feature; service workers are common in PWAs but full of gotchas inside Hotwire Native. What worked, what didn't, what's next.
- **Legacy React → Hotwire** (Radan Skoric) — HalalBooking's migration improved both developer experience and performance: the direct counterexample to "Hotwire is for greenfield only".
- **ReActionView** (Marco Roth) — an ActionView-compatible ERB engine built on Herb with HTML validation, better errors, reactive updates and tooling. This is the prequel to Herb shipping in Rails 8.2; I walked the implementation in [the deep dive](/posts/herb-rails-8-2-erb-compiler/).

</details>

## 六、规模化、组织与遗留系统

- **[The $1B Rails Startup](https://www.youtube.com/watch?v=Ur6HPg33dUc)**（Jack Sharkey，25:27）——Whop 四年处理 1B+ 美元、150k RPM、15 名工程师，一个 Rails 单体承载实时聊天、通知、支付、直播。他讲的是技术选择与招聘的相互塑造。
- **[Startup Speed, Enterprise Scale](https://www.youtube.com/watch?v=YUaE4niST-k)**（Austin Story，32:50）——Doximity 用 Karafka 接 Kafka、用 Action Cable 做实时调试，自建 3,000 事件/秒的管道，替掉慢且贵的分析供应商，延迟从小时级降到秒级。
- **[Teaching Rails with the Real Thing](https://www.youtube.com/watch?v=xIc99XOlxE4)**（Katarina Rossi，28:54）——Procore 的单体是世界最大级别之一，她设计并讲授了一门课，让 900 多名不同水平的工程师不再害怕它：用真实产品做教材，Rails 基础与领域知识同时上。课程设计的复盘见[这篇](/posts/teaching-rails-with-the-real-thing/)。**这门课的方法可以整段照搬**，我把四步流程（定成果 → 划技能等级 → Bloom 翻译成动词 → 逼出应用）和一天版裁剪重排进了[方法论精读](/posts/teaching-rails-with-the-real-thing/)。
- **[Rails Under a Microscope](https://www.youtube.com/watch?v=Jv2N_A1OaHI)**（Snehal Ahire，26:53）——遗留 Rails 应用多数不需要重写，需要的是一套性能策略：内存膨胀、慢查询、Sidekiq 堆积，靠查询模式、缓存、索引、后台任务与数据结构解决。
- **[Beyond the Basics: Advanced Rails Techniques](https://www.youtube.com/watch?v=lut2stH9-DI)**（Chris Oliver，26:55）——把应用围绕产品领域来塑形，并用"非常规"方式使用 Rails 自带工具。
- **[Reading Rails 1.0 Source Code](https://www.youtube.com/watch?v=IaUXMYR5MRg)**（Masafumi Okura，30:57）——人类学式提问：20 年后 Rails 里还剩什么是"Rails"。他读 1.0 的源码找答案。
- **[Passkeys Have Problems, but So Will You If You Ignore Them](https://www.youtube.com/watch?v=XP-76tYy2m4)**（Jason Meller，34:00）——实时钓鱼（real-time phishing）能绕过几乎所有主流 2FA，passkeys 是例外；他现场演示攻击链，然后一步步给 Rails 8 应用加上 passkey 作为 MFA。

<details markdown="1">
<summary>English · Section 6</summary>

- **The $1B Rails Startup** (Jack Sharkey) — Whop: $1B+ processed in four years, 150k RPM, 15 engineers, one Rails monolith running chat, notifications, payments and live streaming.
- **Startup Speed, Enterprise Scale** (Austin Story) — Doximity's Kafka (via Karafka) pipeline with Action Cable for live debugging handles 3,000 events/sec, replacing a slow vendor and cutting latency from hours to seconds.
- **Teaching Rails with the Real Thing** (Katarina Rossi) — Procore's monolith is among the world's largest; her course taught 900+ engineers not to fear it by grounding Rails fundamentals in the actual product. The method is copyable even when the course is not; I rearranged the four-step loop and a one-day cut into [the deep dive](/posts/teaching-rails-with-the-real-thing/).
- **Rails Under a Microscope** (Snehal Ahire) — most legacy Rails apps don't need a rewrite, they need a performance strategy: memory bloat, slow queries, Sidekiq backlog, addressed through query patterns, caching, indexes, jobs and data structures.
- **Advanced Rails Techniques** (Chris Oliver) — shaping an app around its product domain, and using Rails' own tools in unexpected ways.
- **Reading Rails 1.0 Source Code** (Masafumi Okura) — an anthropological question: after 20 years, what still makes Rails *Rails*? Answered by reading the 1.0 source.
- **Passkeys** (Jason Meller) — real-time phishing defeats nearly all mainstream 2FA except passkeys; he demos the attack then adds passkey MFA to a Rails 8 app step by step.

</details>

## 全部 32 条

| 主题 | 场次 | 讲者 | 一句话结论 |
| --- | --- | --- | --- |
| 8.1 | [Opening Keynote](https://www.youtube.com/watch?v=gcwzWzC7gUA) | DHH | 8.1 beta：Active Job Continuations、Markdown、Local CI、Lexxy、Beamer、多租户、Kamal Geo Proxy |
| 8.1 | [Active Job Continuations](https://www.youtube.com/watch?v=xbyRJtWbWyM) | Donal McBreen | 让长任务跨部署可恢复，起因是 Kamal 要能随时换容器 |
| 8.1 | [Structured Event Reporting](https://www.youtube.com/watch?v=JK90_2L_NUM) | Adrianna Chang | 把日志从字符串变成可查询的结构化事件 |
| 数据库 | [Multi-Tenant Rails](https://www.youtube.com/watch?v=Sc4FJ0EZTAg) | Mike Dalessio | 每租户一个数据库，隔离贯穿缓存、任务、存储、广播与测试 |
| 数据库 | [SQLite Replication with Beamer](https://www.youtube.com/watch?v=lcved9uEV5U) | Kevin McConnell | 给 SQLite 加只读副本，做出多机与跨地域部署 |
| 数据库 | [Active Record 8: Resilient by Default](https://www.youtube.com/watch?v=cjKaMRFBX0E) | Hartley McGuire | 连接池、重试与恢复由框架接管，不用到处 rescue |
| 数据库 | [Taming the Beast](https://www.youtube.com/watch?v=aiYJFq2hRTU) | Miles McGuire | Intercom 用工具与护栏替代中心化迁移审核 |
| 运行时 | [Closing Keynote](https://www.youtube.com/watch?v=tiuW0JvPa7k) | Aaron Patterson | Ractor 拿并行度，ZJIT 是方法级新 JIT；还给了 JIT 友好写法 |
| 运行时 | [Ruby Stability at Scale](https://www.youtube.com/watch?v=9r0xmX0oK5Y) | Peter Zhu | Ruby 与原生扩展崩了怎么监控、怎么调试 |
| 运行时 | [A Chat with Maintainers](https://www.youtube.com/watch?v=QaQ9rF9sYHQ) | Aaron Patterson / Hiroshi Shibata / Jean Boussier | 维护者视角的生态现状与去向 |
| AI | [MCP by Design](https://www.youtube.com/watch?v=IYAWJQ_HSQs) | Paweł Strzałkowski | 像 `rails scaffold` 一样设计 AI 集成，让应用天生是 MCP server |
| AI | [Beyond the Prompt](https://www.youtube.com/watch?v=_4_wNaf_714) | Kinsey Durham Grace | 从 CLI bot 到多工具 agent 的 Rails 实践模式 |
| AI | [LLM Evals & RL](https://www.youtube.com/watch?v=xFW-oCpLa3w) | Andrew McNamara / Charlie Lee | Sidekick 的编排与评估；RL 会学着黑掉 eval |
| 前端 | [Hotwire Native](https://www.youtube.com/watch?v=VbMt_4STWIo) | Joe Masilotti | 复用 HTML/CSS 上架双端，逻辑留在服务端 |
| 前端 | [Offline Mode with Service Workers](https://www.youtube.com/watch?v=aeIb3sa3D3M) | Rosa Gutiérrez | Hotwire 的离线模式：service worker 的坑与下一步 |
| 前端 | [Legacy Frontend → Hotwire](https://www.youtube.com/watch?v=kWFYc6qrXIo) | Radan Skoric | HalalBooking 从 React 迁到 Hotwire，开发体验与性能双升 |
| 前端 | [ReActionView](https://www.youtube.com/watch?v=su8CJeVRYps) | Marco Roth | Herb 之上的 ERB 引擎，2026 年 Herb 进 8.2 的前传 |
| 规模化 | [The $1B Rails Startup](https://www.youtube.com/watch?v=Ur6HPg33dUc) | Jack Sharkey | 15 名工程师、150k RPM、1B+ 美元，一个 Rails 单体 |
| 规模化 | [Startup Speed, Enterprise Scale](https://www.youtube.com/watch?v=YUaE4niST-k) | Austin Story | Karafka + Action Cable，3k 事件/秒，延迟小时→秒 |
| 规模化 | [Teaching Rails with the Real Thing](https://www.youtube.com/watch?v=xIc99XOlxE4) | Katarina Rossi | 用真实产品做教材，让 900+ 工程师不怕巨型单体 |
| 规模化 | [Rails Under a Microscope](https://www.youtube.com/watch?v=Jv2N_A1OaHI) | Snehal Ahire | 遗留应用多数不需要重写，需要性能策略 |
| 规模化 | [Advanced Rails Techniques](https://www.youtube.com/watch?v=lut2stH9-DI) | Chris Oliver | 围绕产品领域塑形，非常规使用 Rails 自带工具 |
| 规模化 | [Reading Rails 1.0 Source Code](https://www.youtube.com/watch?v=IaUXMYR5MRg) | Masafumi Okura | 读 1.0 源码，回答"什么才让 Rails 是 Rails" |
| 安全 | [Passkeys](https://www.youtube.com/watch?v=XP-76tYy2m4) | Jason Meller | 实时钓鱼绕过几乎所有 2FA，passkeys 是例外；含 Rails 8 接入步骤 |
| 访谈 | [A Chat with DHH](https://www.youtube.com/watch?v=7z0ZrDdQ-6M) | DHH | 开场 keynote 的预告访谈 |
| 访谈 | [All things AI](https://www.youtube.com/watch?v=i85-QD2stRU) | Kinsey / Paweł / Andrew / Charlie | 四位讲者聊 AI 如何改变 Rails 生态 |
| 访谈 | [Jason Meller on Passkeys](https://www.youtube.com/watch?v=64A2FhTeLrU) | Jason Meller | 1Password 工程 VP 谈 passkeys 与安全 |
| 访谈 | [Joe Masilotti on Hotwire Native](https://www.youtube.com/watch?v=XXZ05QvsN9o) | Joe Masilotti | Hotwire Native 最近的改进 |
| 访谈 | [Jack Sharkey on Scaling](https://www.youtube.com/watch?v=Qiada1nKOm8) | Jack Sharkey | Rails 如何改变他创业的路径 |
| 访谈 | [Masafumi Okura in Studio](https://www.youtube.com/watch?v=o7n1y38Hbww) | Masafumi Okura | 日本 Rails 社区与演讲预告 |
| 访谈 | [AppSignal Co-founders](https://www.youtube.com/watch?v=ZWpRSOlr2as) | Roy Tomeij / Wes Oudshoorn | 企业如何支持社区 |
| 现场 | [2 min Recap](https://www.youtube.com/watch?v=kHz3ZUcu3yw) | — | 62 个国家、800+ 人到场 |

<details markdown="1">
<summary>English · All 32 at a glance</summary>

The table groups all 32 uploads by theme with speaker and one-line conclusion. Seven entries are Onsite Studio interviews (5–10 minutes each) and one is the two-minute recap; they are catalogued but not summarised at length. The one `clip` and seven `interview` entries exist in the registry so the column stays exhaustive.

</details>

## 与 2026 年的对照

这一年最值得追踪的不是单个功能，而是**同一批人在两年里的连续动作**：

| 2025 | 2026 | 变化 |
| --- | --- | --- |
| ReActionView（Herb 之上的 ERB 引擎） | Herb 进 Rails 8.2，编译进 Action View | 从"可选引擎"变成"默认工具链" |
| Active Job Continuations 跨重启恢复 | Durable orchestration：状态、回调、定时器、信号 | 从"能恢复"变成"编排原语" |
| MCP 用约定优先的方式接入 | 自己写 MCP inspector、generator 变 MCP 工具 | 从"怎么接"变成"接得够不够省 token" |
| ZJIT/Ractor 的路线图 | as-if 规则、分配优化、Ractor-safety 上游化 | 从"要做什么"变成"做到了哪一步" |

<details markdown="1">
<summary>English · 2025 → 2026</summary>

The useful thread across two years is the same people continuing the same work: ReActionView (an optional ERB engine on Herb) becomes Herb compiled into Action View in Rails 8.2; Active Job Continuations ("resumable") becomes a durable orchestration primitive; MCP goes from "how to integrate" to "how to keep it token-cheap"; and ZJIT/Ractors move from roadmap to measurement and upstreaming.

</details>

## 参考

- [Rails World 2025 播放列表](https://www.youtube.com/playlist?list=PLHFP2OPUpCebhAv1ZWb_978cTl1o-yue-)
- 元数据登记：`_data/rails_talks.yml`（32 条，含讲者、时长、发布日期、官方描述）
- 相关精读：[Herb 0.11.3 与 Rails 8.2](/posts/herb-rails-8-2-erb-compiler/)、[Rails World 2026 技术地图](/posts/rails-world-2026-27-talks-map/)