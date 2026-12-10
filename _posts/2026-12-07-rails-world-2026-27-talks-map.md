---
title: "Rails World 2026：27 场 talk 的技术地图"
date: 2026-12-07 09:00:00 +0800
categories: [rails-talks, ai]
tags: [rails-talks, railsworld, agentic-coding, ractor, rubygems, hotwire]
description: >-
  奥斯汀这届 talk 的主轴是"agent 已经会写 Ruby，问题变成你能不能验证它"：Harness 工程、84%/29% 的信任差、
  41% 的并发 agent 冲突率，和 Ractor、Herb、Active Search、Solid Cable 4.1 这些真正改变了框架形状的东西。
  27 场按五个主题归并，每条都给了可回看的时间戳。
---

> 本栏目第 1 篇 · 素材：[Rails World 2026 播放列表](https://www.youtube.com/playlist?list=PLdMRFKO1zSBE)，27 条（含 3 条片段），2026-09-23 至 10-01 上传，会议在奥斯汀。
> 专栏导航：[Rails World 精读](/learning/rails-talks/)。

官方频道把 2026 这一届的视频拆成 27 条放出来，其中 24 场是正式 talk，3 条是现场片段。把它们按播放列表顺序看完会很累，因为这不是一份统一议程：一半的 talk 在谈 agent 怎么写代码、怎么审代码，另一半在谈 Ruby 运行时、视图层和数据库——两边几乎不引用对方。但放在一起看，这届会议其实回答了一个很具体的问题：**当"生成代码"变得比"确认代码对不对"便宜得多，Rails 这套约定优先的框架要往哪里长。**

本文按五个主题归并这 27 条，每条给出讲者、时长和一句可执行的结论。技术密度最高的三场另写了单篇精读（见文末）。

## TL;DR

- **agent 的问题不在生成能力**：Kinsey Durham Grace 引用的数据是 84% 的开发者用 AI 写代码、只有 29% 信任它（`1:48`、`1:54`），33,000+ 个 agent 提交的 PR 里，两个 agent 同时干活时冲突率超过 41%（`2:32`）。所以这届 talk 的重点从"提示词"转到了"护栏"：把判断写进 RuboCop cop、generator、hook 和脚本（Joël Quenneville），而不是写进 `AGENTS.md`。
- **验证成本才是新的瓶颈**：Ryan Sherlock 的团队在 500 万行、15 年的单体上每天合并后约 5 分钟就能吃到生产流量，靠的是测试选择、有边界的自动 PR 批准和恢复机制——agent 让这套循环更值钱而不是更没用。
- **运行时这届是真的有数字**：Aaron Patterson 说 Ruby 4.0 去掉栈帧让分配快了 70%，ZJIT 用抽象解释直接消掉分配；Andrew Novoselac 把 Ractor-safety 当成一个可以用 agent 循环去测绘的工程问题。
- **框架层落了四件实事**：Active Search（全文检索的新框架）、Herb 进 Rails 8.2（HTML 感知的 ERB 工具链）、Solid Cable 4.1（批量写入把数据库适配器拉到 Redis 附近）、ONCE（一条命令装一个 Rails 应用）。

<details markdown="1">
<summary>English · TL;DR</summary>

- **The agent problem isn't generation.** 84% of developers use AI to write code; 29% trust it. Across 33,000+ agent-authored PRs, conflict rates exceed 41% when two agents work at once (Kinsey Durham Grace). The 2026 answer moved from prompting to guardrails: push judgement into RuboCop cops, generators, hooks and scripts (Joël Quenneville) instead of `AGENTS.md`.
- **Verification is the new bottleneck.** Ryan Sherlock's team ships to production from a 5M-line, 15-year monolith about five minutes after merge, on test selection, bounded automated approval and recovery — a loop agents make more valuable, not less.
- **The runtime talks finally carry numbers.** Aaron Patterson: Ruby 4.0 removes stack frames, making allocations 70% faster; ZJIT removes allocations outright via abstract interpretation. Andrew Novoselac treats Ractor-safety as an engineering problem an agent loop can map.
- **Four concrete framework deliveries:** Active Search, Herb shipping in Rails 8.2, Solid Cable 4.1 (batched writes bring the DB adapter near Redis), and ONCE (one-command install).

</details>

## 一、Agent 时代的工程学：把判断从提示词搬进工具

这一组是这届的主轴。开场 keynote 定调，后面四场给方法。

- **[Rails World 2026 Opening Keynote](https://www.youtube.com/watch?v=vDjW_dRyKXY)**（DHH，1:03:07）——把 agent 时代当成 Rails 的机会：约定优先意味着"少做决定"，而这正是生成式开发最需要的东西。全场最具体的一句出现在 `20:54`–`21:02`：*"it clearly means we're done writing code by hand … we are going, and have gone, pencils down"*——37signals 对手写代码吹哨收工。官方章节里还有一段 "from the 10x programmer to the 1,000x programmer"（`16:02`），讲的不是产能而是杠杆：一个人能同时驱动多少执行单元。

- **[Harness Engineering on Rails](https://www.youtube.com/watch?v=L6-3a_rwLIg)**（Joël Quenneville，32:02）——开场那句话是这届最实用的一句诊断："AI 一小时写完的代码，你花两天清理，换更好的提示词也解决不了。"他的做法是把判断移出 `AGENTS.md`，搬进确定性工具：定制 RuboCop cop、generator、hook、聚焦的 review skill 和领域脚本。agent 是一个循环，你要做的是**抬高这个循环的下限**。
- **[Agent-Proof Your Rails App: Your Codebase Is the Prompt](https://www.youtube.com/watch?v=QMkZ2J24XGI)**（Kinsey Durham Grace，31:19）——来自 GitHub Copilot coding agent 平台团队的一线观察：agent 失败的多数原因不是编程能力。她给了三组数字：84% 使用（`1:48`）、29% 信任（`1:54`）、33,000+ PR 里 41% 的并发冲突率（`2:32`）并直接否掉了"审得更仔细"这条路：生成变便宜而验证没有，所以要做的是改代码和架构，让 agent 表现更好。
- **[Rails devs share their best advice for beginners](https://www.youtube.com/watch?v=D4nwKNn24zg)**（1:37，片段）与 **["Deleting code is the sixth love language."](https://www.youtube.com/watch?v=g8USEzzCblI)**（2:48，片段）——两段现场快问快答，没有技术内容，但记录了这届的默认假设：新手直接从 AI 开始写 Rails。
- **[I Didn't Get MCP, So I Built My Way Through It](https://www.youtube.com/watch?v=km2hEx-HEME)**（Enrique Mogollan，23:24）——MCP 协议最实在的一份讲解：他在 Ruby 里写了一个 MCP inspector，把 client 与 server 之间的原始消息打出来。落点是 Coatepec，一个保持 warm Rails 进程的 MCP server，agent 跑测试、列路由、查模型从"等 Rails 启动"变成毫秒级。他还有一条反直觉经验：**返回更少的上下文，agent 反而更专注**。
- **[From Prompt to Rails: An Online Rails App Generator](https://www.youtube.com/watch?v=0_ZLKWlc7FY)**（Paweł Strzałkowski，28:43）——把生成从"一次性输出"改成"分阶段实施"：先追问，再写分阶段计划，每一阶段用 Roast + Claude Code 在一次性 Docker 容器里执行，Kamal Proxy 做实时预览，最后导出到你自己的 GitHub。对做内部生成器的人，这套流水线比结果更有参考价值。

<details markdown="1">
<summary>English · Section 1</summary>

Five talks, one conclusion: don't constrain agents with prompts, constrain them with structure.

- **Harness Engineering** (Joël Quenneville) — "AI writes it in an hour, cleanup takes two days; better prompting won't fix that." Move judgement out of `AGENTS.md` into deterministic tools: custom RuboCop cops, generators, hooks, focused review skills, domain scripts. An agent is a loop; raise its floor.
- **Agent-Proof Your Rails App** (Kinsey Durham Grace) — from GitHub's Copilot coding agent team: agents mostly fail for reasons other than programming ability. 84% of developers use AI to write code, 29% trust it; across 33,000+ agent-authored PRs, simultaneous agents conflict more than 41% of the time. Reviewing harder isn't the fix — generation is cheap, verification is not.
- **MCP, built by hand** (Enrique Mogollan) — an MCP inspector in Ruby showing raw client/server messages, plus Coatepec: a warm-Rails MCP server so agents can run tests, list routes and inspect models in milliseconds. Counter-intuitive finding: returning less context keeps agents focused.
- **From Prompt to Rails** (Paweł Strzałkowski) — generation as phased implementation: follow-up questions, a staged plan, each phase executed by Roast + Claude Code in throwaway Docker containers, Kamal Proxy previews, export to your own GitHub.

</details>

## 二、运行时：Ractor、分配与 as-if 规则

- **[Rails World 2026 Closing Keynote](https://www.youtube.com/watch?v=t0knYnEYBRo)**（Aaron Patterson，1:01:23）——整场围绕一条编译器的老规矩：**as-if 规则**，只要没人能观察到差别，优化就可以改变程序的任何部分。他讲了三件事：Ractor 如何改变记忆化（memoization）这类熟悉的模式；Ruby 4.0 悄悄去掉栈帧，让分配快了 70%；ZJIT 用抽象解释把分配整个消掉。最后一段是这届最好的安全课：AI agent 把 RubyGems.org 的一个缓存 bug 和 rubydoc.info 串成了一条 Rube Goldberg 式攻击链。他的结论值得抄下来：**编译器向你承诺了 as-if 规则，你的 AI 没有，所以继续读代码。**
- **[Ractors, Rails, and Robots: Automating the Path to Ractor-safety](https://www.youtube.com/watch?v=MVKUx-B_wHs)**（Andrew Novoselac，30:59）——Shopify 的 Rails 基础设施团队在推"Rails 能不能跑在 Ractor 服务器上"。他的定位很清楚：Ractor 有进程的并行度，又有线程的共享内存。难点不在起一个 Ractor 服务器，而在把一个 Rails 体量的框架改成 Ractor-safe；他们用 agent 循环来测绘这张地图，现在正在往 Rails 上游推。
- **[Ruby, Rails, and the future of programming](https://www.youtube.com/watch?v=IEOqgPfGLQ8)**（Matz、DHH、Jeremy Daer，1:03:52）——炉边谈话，最有信息量的是 Matz 的 **Spinel 编译器**：把 Ruby 编成原生二进制，只占很小一部分内存。其余部分在谈身份转变（从 software writer 到 software maker）、taste 为什么还重要，以及一个被反复提到的事实：Ruby 是 token 效率最高的语言之一，所以在 agent 时代反而不吃亏。

<details markdown="1">
<summary>English · Section 2</summary>

- **Closing Keynote** (Aaron Patterson) — the as-if rule: an optimization may change anything about your program as long as nobody can observe it. Ractors change familiar patterns like memoization; Ruby 4.0 removes stack frames for 70% faster allocations; ZJIT eliminates allocations via abstract interpretation. Closing story: AI agents chained a RubyGems.org caching bug and rubydoc.info into a Rube Goldberg attack. "Your compiler promised you the as-if rule; your AI hasn't, so keep reading your code."
- **Ractors, Rails, and Robots** (Andrew Novoselac) — Ractors give process-level parallelism with thread-level shared memory; the hard part isn't the server but making a Rails-sized framework Ractor-safe, which Shopify's infrastructure team mapped with an agent loop and is upstreaming.
- **Fireside chat** (Matz, DHH, Jeremy Daer) — Matz's Spinel compiles Ruby to native binaries using a fraction of the memory; plus the writer→maker identity shift, taste, and Ruby's token efficiency as an advantage in the agent era.

</details>

## 三、基础设施：把 Redis 和手工部署挪走

这组是本届最"可落地"的一组，四件事都能写进 `Gemfile` 或 `config/deploy.yml`：

- **[A deep dive into Solid Cable](https://www.youtube.com/watch?v=9WEABvHEKws)**（Nick Pezza，26:39）——作者本人拆数据库版 Action Cable：在 SQLite、Postgres、MySQL 上分别跟 Redis 对比，4.1 的批量写入加上 Action Cable 自身的一处修复把它拉到 Redis 附近，有时超过。还预告了实验性的 ChronoCable（有序、可恢复投递）。细节见[单篇精读](/posts/solid-cable-4-1-internals/)。
- **[Kamal Deep Dive](https://www.youtube.com/watch?v=CsWQD81i5-c)**（Josef Strzibny，28:07）——逐行走完 `kamal deploy`：构建、推送、代理启动、滚动替换、健康检查、清理。对天天用 Kamal 却说不清冻结窗口在哪的人，这场是必需品。细节见[单篇精读](/posts/kamal-2-12-deploy-internals/)。
- **[Distributing Rails applications with ONCE](https://www.youtube.com/watch?v=eE4aVg15tbs)**（Kevin McConnell，28:09）——SaaS 不是唯一形态。ONCE 用一条命令在别人的机器上装好一个 Rails 应用，自动迁移、备份钩子、配置项全替你处理；论点是"`rails new` 出来的应用本来就已经适合这样分发"。
- **[Active Search](https://www.youtube.com/watch?v=OlzIyVzmMgI)**（Donal McBreen，28:51）——新框架，跟 Active Record / Active Job 同一个形状：一套 API、可插拔适配器，既支持有全文索引的数据库（SQLite、Postgres、MySQL），也支持 Elasticsearch 这类专用引擎。生产证据：Basecamp 跑在 Elasticsearch 上，Fizzy 用它在一个应用里切换 MySQL 与 SQLite。
- **[The RubyGems Compact Index](https://www.youtube.com/watch?v=Z9XUvK8Sr5c)**（Jenny Shen，25:08）——每次 `bundle install` 背后那个 compact index 是怎么工作的，以及要来的两个变化：依赖冷却（cooldowns）与内容寻址（content-addressable）的 gem。compact index 的机制另有一篇[带实验的拆解](/posts/rubygems-compact-index/)。
- **[Sharding Is Hard: Let's Make It Easier!](https://www.youtube.com/watch?v=yLoqg7UkryU)**（Tess Griffin，23:11）——用一个多诊所医疗应用讲分片：怎么选 shard key，用 Rails 内建分片还是 PgDog 这样的代理，跨分片 join 和事务怎么办。结论一句话：好的分片来自好的边界。

<details markdown="1">
<summary>English · Section 3</summary>

- **Solid Cable deep dive** (Nick Pezza) — the author walks the database-backed Action Cable adapter, benchmarks it against Redis on SQLite/Postgres/MySQL; 4.1's batched writes plus a fix inside Action Cable bring it close to Redis and sometimes past it. Previews ChronoCable (ordered, recoverable delivery). Deep dive: [link](/posts/solid-cable-4-1-internals/).
- **Kamal Deep Dive** (Josef Strzibny) — a full trace of `kamal deploy`. Deep dive: [link](/posts/kamal-2-12-deploy-internals/).
- **ONCE** (Kevin McConnell) — one command installs a Rails app on someone else's machine, with migrations, backup hooks and settings handled; a fresh `rails new` app is already distributable.
- **Active Search** (Donal McBreen) — one API, pluggable adapters (SQLite/Postgres/MySQL full-text, or Elasticsearch). Basecamp on Elasticsearch; Fizzy switching MySQL and SQLite.
- **The RubyGems Compact Index** (Jenny Shen) — how every `bundle install` resolves, and two changes coming: dependency cooldowns and content-addressable gems.
- **Sharding Is Hard** (Tess Griffin) — shard keys, Rails' built-in sharding vs a proxy like PgDog, cross-shard joins and transactions. Good sharding comes down to good boundaries.

</details>

## 四、视图层：ERB 终于懂 HTML 了

- **[Herb in Rails 8.2: Your ERB views, now HTML-aware](https://www.youtube.com/watch?v=REtfdqtW3PY)**（Marco Roth，30:24）——Herb 对 ERB 模板有完整的结构与语义理解，于是 linter、formatter、language server、浏览器开发工具、免刷新的 dev server 都能建起来；它的引擎进入 Action View 负责渲染和编译 ERB。这是 Rails 视图层十年里最大的一次变化，[单篇精读](/posts/herb-rails-8-2-erb-compiler/)里对着 0.11.3 的源码拆过。
- **[Lexxy: a new text editor for Action Text](https://www.youtube.com/watch?v=UIXwabQ9jIU)**（Jorge Manrubia Díez，29:24）——37signals 开源的新富文本编辑器，替换 Action Text 的编辑器层，讲的是为什么自研。
- **[Practical Hotwire: Stimulus & Turbo on the Ground](https://www.youtube.com/watch?v=ejOofhbYB3Q)**（Jeremy Smith，32:28）——12 种被 Hotwire 烫伤的方式，Stimulus、Turbo Drive、Frames、Streams 各三种：可组合的 controller、prefetch 与 cache snapshot、`content missing` 错误、frame 的 N+1 加载，以及应用长大后如何给 Turbo Stream 广播做作用域与个性化。

<details markdown="1">
<summary>English · Section 4</summary>

- **Herb in Rails 8.2** (Marco Roth) — full structural and semantic understanding of ERB, which makes a linter, formatter, language server, browser dev tools and a no-refresh dev server possible; its engine renders and compiles ERB inside Action View. Deep dive: [link](/posts/herb-rails-8-2-erb-compiler/).
- **Lexxy** (Jorge Manrubia Díez) — 37signals' open-source rich text editor for Action Text, and why they built it.
- **Practical Hotwire** (Jeremy Smith) — the 12 most common ways to get burned: Stimulus, Turbo Drive, Frames, Streams, three each — composable controllers, prefetch and cache snapshots, `content missing`, N+1 frame loads, and scoping broadcast streams as the app grows.

</details>

## 五、生产节奏：200 次/天与"修补者"

- **[Shipping is your heartbeat: Rails in the agentic era](https://www.youtube.com/watch?v=EBJF55TyCVY)**（Ryan Sherlock，40:35）——15 年、500 万行的单体，每天部署 200 多次，合并后约 5 分钟吃到第一笔生产流量。支撑它的是测试选择、有边界的自动 PR 批准、构建与部署流水线，以及恢复机制。他的论点是：agent 写的代码越多，这条循环越重要。
- **[The Most Valuable Engineer Isn't Shipping Features](https://www.youtube.com/watch?v=XXjTdyhml0c)**（Robby Russell，49:12）——从 00:00 开始的 "同一个集成的四种写法" 到最后，讲的是 makers 与 menders 的分工：多数专业软件工作其实是修补。每个成熟的 Rails 应用都在框架之上长出一间"本地工坊"——模式、捷径、变通和口口相传的规矩，而 agent 每次上下文重置都要重新发现它。
- **[How a Designer started shipping production Rails](https://www.youtube.com/watch?v=D1Y3tzhiAkw)**（Alicia Rojas、Arely Rivera，21:42）——一个设计师把一个 7,000 行的 PR 推到生产的故事。她们用设计 token、共享 partial 和一份简短的自然语言契约搭出"harness"，让设计师直接在 Rails 代码库里工作；还讲了 33 个 agent 跑同一个模糊提示的结果，以及"让结果翻转的那一句错误的措辞"。
- **[Agents on Rails: Building AI Pipelines in plain Ruby](https://www.youtube.com/watch?v=OX5coKfra4c)**（Daniela Velasquez，17:21）——不加框架，纯 Rails：从一个 job 开始，加上提示、一个 LLM provider、一组 agent 可以自己决定调用的工具（应用内的工作记录与睡眠日志，外部的天气与网页搜索），做出一个"在用户开口之前就给出建议"的 AI 跑步教练。

<details markdown="1">
<summary>English · Section 5</summary>

- **Shipping is your heartbeat** (Ryan Sherlock) — a 15-year, 5M-line monolith shipping 200+ times a day, first production traffic ~5 minutes after merge, on test selection, bounded automated approval, build/deploy pipelines and recovery. More agent-written code makes this loop more important.
- **The Most Valuable Engineer Isn't Shipping Features** (Robby Russell) — makers vs menders, and the "local workshop" every mature Rails app builds: patterns, shortcuts, workarounds and oral tradition that agents must rediscover on every context reset.
- **How a Designer started shipping production Rails** (Alicia Rojas, Arely Rivera) — a designer's 7,000-line PR reaching production, enabled by a harness of design tokens, shared partials and a short natural-language contract; plus 33 agents on one vague prompt and the single wrong sentence that flipped the outcome.
- **Agents on Rails** (Daniela Velasquez) — plain Rails, no extra framework: a job, a prompt, an LLM provider and a set of tools the agent chooses from, producing a running coach that advises before it is asked.

</details>

## 全部 27 条，按主题归组

| 主题 | 场次 | 讲者 | 一句话结论 |
| --- | --- | --- | --- |
| agent 工程 | [Opening Keynote](https://www.youtube.com/watch?v=vDjW_dRyKXY) | DHH | 37signals 对"手写代码"吹哨收工，把 Convention over Configuration 当成 agent 时代的优势 |
| agent 工程 | [Harness Engineering on Rails](https://www.youtube.com/watch?v=L6-3a_rwLIg) | Joël Quenneville | 判断搬进 RuboCop cop、generator、hook，别指望提示词 |
| agent 工程 | [Agent-Proof Your Rails App](https://www.youtube.com/watch?v=QMkZ2J24XGI) | Kinsey Durham Grace | 84% 使用 / 29% 信任 / 41% 并发冲突：改代码，不是改 prompt |
| agent 工程 | [From Prompt to Rails](https://www.youtube.com/watch?v=0_ZLKWlc7FY) | Paweł Strzałkowski | 生成改成分阶段实施 + 一次性容器 + 可预览 |
| agent 工程 | [I Didn't Get MCP](https://www.youtube.com/watch?v=km2hEx-HEME) | Enrique Mogollan | 保持 warm Rails 进程的 MCP server；上下文越少越专注 |
| agent 工程 | [How a Designer started shipping](https://www.youtube.com/watch?v=D1Y3tzhiAkw) | Alicia Rojas / Arely Rivera | 设计系统写成 agent 能读的契约，33 个 agent 同一提示见真章 |
| 运行时 | [Closing Keynote](https://www.youtube.com/watch?v=t0knYnEYBRo) | Aaron Patterson | as-if 规则；Ruby 4.0 分配快 70%；ZJIT 消掉分配；AI 攻击链 |
| 运行时 | [Ractors, Rails, and Robots](https://www.youtube.com/watch?v=MVKUx-B_wHs) | Andrew Novoselac | Ractor-safety 是可以被 agent 循环测绘的工程问题 |
| 运行时 | [Ruby, Rails, and the future](https://www.youtube.com/watch?v=IEOqgPfGLQ8) | Matz / DHH / Jeremy Daer | Spinel 把 Ruby 编成原生二进制，内存只占一小部分 |
| 基础设施 | [Solid Cable deep dive](https://www.youtube.com/watch?v=9WEABvHEKws) | Nick Pezza | 批量写入 + 一处 AC 修复，数据库适配器追平 Redis |
| 基础设施 | [Kamal Deep Dive](https://www.youtube.com/watch?v=CsWQD81i5-c) | Josef Strzibny | `kamal deploy` 的每一步都可解释，冻结窗口在 app:boot |
| 基础设施 | [ONCE](https://www.youtube.com/watch?v=eE4aVg15tbs) | Kevin McConnell | 一条命令在别人的机器上装 Rails 应用 |
| 基础设施 | [Active Search](https://www.youtube.com/watch?v=OlzIyVzmMgI) | Donal McBreen | 一套 API 多家适配器，Fizzy 在 MySQL 与 SQLite 间切 |
| 基础设施 | [RubyGems Compact Index](https://www.youtube.com/watch?v=Z9XUvK8Sr5c) | Jenny Shen | cooldown 与内容寻址 gem 要来；先搞懂 compact index |
| 基础设施 | [Sharding Is Hard](https://www.youtube.com/watch?v=yLoqg7UkryU) | Tess Griffin | 分片成败在边界，Rails 内建分片与 PgDog 各有所长 |
| 视图层 | [Herb in Rails 8.2](https://www.youtube.com/watch?v=REtfdqtW3PY) | Marco Roth | ERB 有了 HTML 语义，linter/formatter/LSP/dev server 都成立 |
| 视图层 | [Lexxy](https://www.youtube.com/watch?v=UIXwabQ9jIU) | Jorge Manrubia Díez | Action Text 的编辑器层换新，自研的理由比功能更有意思 |
| 视图层 | [Practical Hotwire](https://www.youtube.com/watch?v=ejOofhbYB3Q) | Jeremy Smith | 12 种烫伤方式，第三种之后都很贵 |
| 生产节奏 | [Shipping is your heartbeat](https://www.youtube.com/watch?v=EBJF55TyCVY) | Ryan Sherlock | 200 次/天不是文化，是测试选择与恢复机制 |
| 生产节奏 | [The Most Valuable Engineer](https://www.youtube.com/watch?v=XXjTdyhml0c) | Robby Russell | 多数工作是修补，而 agent 每次都要重新发现"本地工坊" |
| 生产节奏 | [Agents on Rails](https://www.youtube.com/watch?v=OX5coKfra4c) | Daniela Velasquez | 从 job + 提示 + 工具开始，主动 agent 不需要新框架 |
| 安全 | [Hot Cell: Securing Active Storage](https://www.youtube.com/watch?v=swXl8M84YmM) | Mike Dalessio | Active Storage + libvips 漏洞复盘；公告故意写得含糊 |
| 治理 | [Custom Rails Generators in RubyEvents](https://www.youtube.com/watch?v=aornGet-EoI) | Rachael Wright Munn | generator 同时教 agent 和 180+ 贡献者；小模型配好工具能追平前沿模型 |
| 现场 | [Rails devs share their best advice](https://www.youtube.com/watch?v=D4nwKNn24zg) | — | 片段：新手直接从 AI 开始写 Rails |
| 现场 | [Deleting code is the sixth love language](https://www.youtube.com/watch?v=g8USEzzCblI) | — | 片段：三个开发者回答同样三个问题 |
| 现场 | [Rails World 26 Recap](https://www.youtube.com/watch?v=y7tz_QwetdQ) | — | 58 个国家、1000+ 人到场 |

<details markdown="1">
<summary>English · All 27 talks at a glance</summary>

The table above groups every 2026 upload by theme with speaker and a one-line conclusion. Edge cases worth noting: the three `clip` entries (two man-on-the-street segments and the recap) carry no technical content; the keynotes are classified as `keynote` and the fireside chat as `talk` because the channel lists it outside the keynote slots.

</details>

## 值得单独读的几场

1. [Solid Cable 4.1：数据库适配器的批量写入与游标](https://www.youtube.com/watch?v=9WEABvHEKws) —— 已写精读：轮询游标、`channel_hash` 索引、按写入量比例的裁剪、以及"写入失败静默丢广播"这个坑。
2. [Kamal 2.12：`kamal deploy` 到底做了什么](https://www.youtube.com/watch?v=CsWQD81i5-c) —— 已写精读：步骤顺序、锁的范围、健康检查的三个默认值、回滚的真实边界。
3. [Herb 0.11.3 与 Rails 8.2：ERB 的 HTML 语义](https://www.youtube.com/watch?v=REtfdqtW3PY) —— 已写精读：解析器、AST、编译器与 `@herb-tools/*` 的分工。
4. [Rails World 2026 Closing Keynote](https://www.youtube.com/watch?v=t0knYnEYBRo) —— 如果你想只花一小时理解"Ruby 4.0 + ZJIT + Ractor 对 Rails 意味着什么"，看 Aaron 这场；本文没有替它展开。

## 参考

- [Rails World 2026 播放列表](https://www.youtube.com/playlist?list=PLdMRFKO1zSBE)
- 元数据登记：`_data/rails_talks.yml`（`ruby tools/rails_talks.rb sync` 生成）
- 字幕归档：`talks/2026/<video-id>.md`，本地生成、不进 git（`ruby tools/rails_talks.rb fetch --year 2026`）。本文写作时 YouTube 的 timedtext 一直在限流，27 条里只归档到 5 条，其余是照着官方章节与描述写的；抓取可以随时重跑，已归档的会跳过