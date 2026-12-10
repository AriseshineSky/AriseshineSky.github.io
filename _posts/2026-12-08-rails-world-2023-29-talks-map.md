---
title: "Rails World 2023：第一届就把 Rails 8 的内核讲完了"
date: 2026-12-08 11:00:00 +0800
categories: [rails-talks, runtime]
tags: [rails-talks, railsworld, solid-cache, zeitwerk, gc, hotwire]
description: >-
  阿姆斯特丹第一届的主题是"七件套"：Propshaft、Turbo 8、Strada、Solid Cache、Solid Queue、Mission Control、Kamal——
  后来 Rails 8 的骨架在这一届就露出来了。另外值得回看的四场：Zeitwerk 内部、Rails::HTML5 的三年迁移、
  GC 与 Autotuner（Storefront Renderer 快 13%）、以及把微服务搬回单体的反向案例。
---

> 本栏目第 7 篇 · 素材：[Rails World 2023 播放列表](https://www.youtube.com/playlist?list=PLHFP2OPUpCeY9IX3Ht727dwu5ZJ2BBbZP)，29 条（含 1 条宣传片、1 条颁奖片段），2023-10-05/06 于阿姆斯特丹。
> 专栏导航：[Rails World 精读](/learning/rails-talks/)。

把三届 talk 按时间倒着读完再回看 2023，会有一种奇怪的滞后感：**Rails 8 的骨架在第一届就讲完了**。DHH 的开场一次报了七个工具——Propshaft、Turbo 8、Strada、Solid Cache、Solid Queue、Mission Control、Kamal——当时 Solid 系列还只是"37signals 在生产上试"的项目，两年后它们成了默认。

所以这届的价值不在"历史"，而在**能看到每个默认值还没变成默认时的样子**：Solid Cache 那场讲的是"磁盘缓存够不够快"，而 2026 年 Solid Cable 讲的是"批量写入怎么追平 Redis"；同一批人在同一条线上推进了三年。

## TL;DR

- **七个工具的清单**：Propshaft、Turbo 8、Strada、Solid Cache、Solid Queue、Mission Control、Kamal（`iqXjGiQ_D-A`）。Rails 8 的默认值基本是这份清单的兑现。
- **Solid Cache 的收益是具体的**：hey.com 上缓存从"几天"变成"几个月"，邮件展示快 40%，成本更低（`wYeVne3aRow`）。
- **一次值得学习的迁移**：Rails::HTML5 的消毒器替换，从 2015 年一个安全漏洞出发，改动横跨 Action View、Loofah、Nokogiri，最后接管了 libgumbo 的维护（`USPLEASZ0Dc`）。
- **运行时第一次给了数字**：Peter Zhu 讲 GC 与 Autotuner，Shopify 流量最高的 Storefront Renderer 快了 13%（`IcN7yFTS8jY`）。

<details markdown="1">
<summary>English · TL;DR</summary>

- **The seven-tool list:** Propshaft, Turbo 8, Strada, Solid Cache, Solid Queue, Mission Control, Kamal — Rails 8's defaults are essentially this list cashing out.
- **Solid Cache's numbers were concrete:** on hey.com, caching went from days to months, email display got 40% faster and cheaper.
- **A migration worth studying:** the Rails::HTML5 sanitizer switch started from a 2015 vulnerability and spanned Action View, Loofah, Nokogiri, ending with the team taking over libgumbo maintenance.
- **The runtime talk had a number:** Peter Zhu on GC and Autotuner — Shopify's highest-traffic Storefront Renderer got 13% faster.

</details>

## 一、七件套：Rails 8 的伏笔

- **[Opening Keynote](https://www.youtube.com/watch?v=iqXjGiQ_D-A)**（DHH，1:02:20）——七个工具一口气报完。事后看，这份清单的准确度高得惊人：Propshaft 成了默认资产管线，Solid 三件套里 Cache/Queue 进了 Rails 8、Cable 随后跟进，Kamal 成了默认部署方式，Turbo 8 带来 morphing。
- **[Solid Cache: A disk backed Rails cache](https://www.youtube.com/watch?v=wYeVne3aRow)**（Donal McBreen，31:08）——核心问题很朴素：磁盘缓存能存更多，但够快吗？37signals 在 hey.com 上验证：缓存保留期从几天变成几个月，邮件展示快 40%，成本更低。
- **[Propshaft and the Modern Asset Pipeline](https://www.youtube.com/watch?v=yFgQco_ccgg)**（Breno Gazzola，23:37）——Rails 7 起的默认"无 Node"资产管线；讲清了 Propshaft、esbuild、jsbundling/cssbundling 这些看似重叠的 gem 各自的位置。
- **[Making a difference with Turbo](https://www.youtube.com/watch?v=m97UsXa6HFg)**（Jorge Manrubia，37:38）——37signals 给 Turbo 加的那一小块：morphing。它后来成了"页面局部替换"这件事的默认做法，直接影响 Hotwire 的写法。

<details markdown="1">
<summary>English · Section 1</summary>

DHH's opening listed seven tools at once, and the list turned out to be accurate: Propshaft became the default asset pipeline, Solid Cache/Queue landed in Rails 8 with Cable following, Kamal became the default deploy path, and Turbo 8 brought morphing. Donal McBreen's Solid Cache talk asked a plain question — disk is bigger, but is it fast enough? — and answered it on hey.com: retention went from days to months, email display 40% faster, cheaper to run. Breno Gazzola placed Propshaft among the apparently overlapping asset gems, and Jorge Manrubia introduced Turbo morphing.

</details>

## 二、框架内部：从 autoloader 到 GC

这一组是整届技术密度最高的部分，也是回看价值最大的部分——因为讲的都是**不会随版本过时的机制**。

- **[Zeitwerk Internals](https://www.youtube.com/watch?v=YTMS1N7jI78)**（Xavier Noria，34:19）——现代 Rails 的自动加载由 Zeitwerk 负责；他从概念讲到实现与接口设计。理解 `app/` 下的常量怎么被找到，是排查"`NameError` 只在生产出现"这类问题的前提。
- **[The Magic of Rails](https://www.youtube.com/watch?v=nvuPisDQ1hI)**（Eileen Uchitelle，42:46）——Rails Core 成员带你在代码库里找"框架用了哪些模式"，把"魔法"还原成可复用的设计选择。
- **[Rails and the Ruby Garbage Collector](https://www.youtube.com/watch?v=IcN7yFTS8jY)**（Peter Zhu，32:37）——GC 高度可配置但对多数人是黑箱。他讲 GC 怎么工作、怎么采指标、Shopify 如何把 Storefront Renderer 提快 13%，并介绍了 Autotuner。
- **[Rails::HTML5: the strange and remarkable three-year journey](https://www.youtube.com/watch?v=USPLEASZ0Dc)**（Mike Dalessio，29:21）——从 2015 年的安全漏洞到 Rails 7.1 默认使用 HTML5 消毒器，中间要协调 Action View、Loofah、Nokogiri 的上游改动，还接管了 libgumbo 的维护。这是"跨项目迁移"最好的案例之一。
- **[Rails Core AMA](https://www.youtube.com/watch?v=9GzYoUFIkwE)**（10 位 Rails Core 成员，主持 Robby Russell，50:59）——怎么决定加什么功能、Rails 该怎么演进、进 Core 需要什么。

<details markdown="1">
<summary>English · Section 2</summary>

The highest-density group, and the one that ages best, because it is about mechanisms: Xavier Noria's Zeitwerk internals (how constants are found, and why `NameError` shows up only in production), Eileen Uchitelle reading the framework's patterns back into design choices, Peter Zhu on GC with Storefront Renderer 13% faster plus Autotuner, and Mike Dalessio's three-year Rails::HTML5 migration that required coordinated upstream changes to Action View, Loofah and Nokogiri and ended with taking over libgumbo. The Rails Core AMA has ten of twelve core members answering how features are decided.

</details>

## 三、数据库：复合主键、多库、Trilogy

- **[Implementing Native Composite Primary Key Support in Rails 7.1](https://www.youtube.com/watch?v=aOD0bZfQvoY)**（Nikita Vasilevsky，24:09）——Rails 里 "ID" 这个概念有多根深蒂固，以及 "query constraints" 这个配套机制为什么是复合主键能用的前提。
- **[Using Multiple Databases with Active Record](https://www.youtube.com/watch?v=XjCqiyYVypI)**（Julia López，30:27）——Rails 6.0 起支持多库，配置与扩展方式比多数人以为的简单；她给了"什么情况下多库才合理"的判断。
- **[Migrating Shopify's Core Rails Monolith to Trilogy](https://www.youtube.com/watch?v=AUV3Xgy-zuE)**（Adrianna Chang，28:42）——从 `mysql2` 迁到 GitHub 开源的 Trilogy 客户端：为什么做、迁移怎么推进、收益在哪。这类"换客户端"的迁移在 2026 年的分片 talk 里还能看到回声。

<details markdown="1">
<summary>English · Section 3</summary>

Nikita Vasilevsky explains how deep the "ID" concept runs in Rails and why the accompanying "query constraints" mechanism is a prerequisite for composite primary keys. Julia López covers multiple databases since Rails 6.0 and when they actually make sense at Harvest. Adrianna Chang walks Shopify's migration from `mysql2` to GitHub's Trilogy client — why it was built, how the migration ran, what it bought — an echo of which survives in the 2026 sharding talk.

</details>

## 四、Hotwire 的几条战线

- **[Strada: Bridging the web and native worlds](https://www.youtube.com/watch?v=LKBMXqc43Q8)**（Jay Ohms，32:25）——Turbo Native 的应用只是个 WebView 容器，不知道页面内容；Strada 让 Web 应用驱动原生交互，补齐 Hotwire 家族的最后一块。
- **[Just enough Turbo Native to be dangerous](https://www.youtube.com/watch?v=hAq05KSra2g)**（Joe Masilotti，27:49）——从零做一个 Turbo Native iOS 应用，讲清收益与痛点、怎么让它"更像原生"、怎么接原生 Swift SDK。他在 2025 年把这套东西升级成了 keynote。
- **[Building an offline experience with a Rails-powered PWA](https://www.youtube.com/watch?v=Gj8ov0cOuA0)**（Alicia Rojas，23:49）——用 Rails 7 自带的前端工具做 PWA：离线兜底、可安装、以及用 IndexedDB + Hotwire 做离线 CRUD。她在 2026 年把这套经验用在"设计师直接推生产 PR"上。
- **[The Future of Rails as a Full-Stack Framework powered by Hotwire](https://www.youtube.com/watch?v=iRjei4nj41o)**（Marco Roth，30:12）——Stimulus / StimulusReflex / CableReady 维护者看 Hotwire 的走向与用法。
- **[Hotwire Cookbook](https://www.youtube.com/watch?v=F75k4Oc6g9Q)**（Yaroslav Shmarov，31:10）——分页、搜索过滤、模态、动态表单、拖拽、懒加载这些常见问题怎么用 Hotwire 解，以及它的边界和坏味道。
- **[Tailwind CSS: It looks awful, and it works](https://www.youtube.com/watch?v=TNXM4bqGqek)**（Adam Wathan，30:53）——"关注点分离"为什么不是 HTML 与 CSS 关系的正确框架；表现型类名为什么更好维护。

<details markdown="1">
<summary>English · Section 4</summary>

Jay Ohms introduces Strada: Turbo Native's WebView has no idea what the page contains, and Strada lets the web app drive native interactions. Joe Masilotti builds a Turbo Native iOS app from scratch (he upgraded this into a keynote by 2025). Alicia Rojas builds an offline PWA with Rails 7's default front-end tools, IndexedDB and Hotwire — experience she reuses in her 2026 talk about a designer shipping production PRs. Marco Roth surveys Hotwire's direction, Yaroslav Shmarov collects the common patterns and anti-patterns, and Adam Wathan argues that "separation of concerns" is the wrong frame for HTML and CSS.

</details>

## 五、组织与边界

- **[Monolith-ifying perfectly good microservices](https://www.youtube.com/watch?v=wV1Yva-Dp4Y)**（Brian Scanlan，29:40）——Intercom 做了反向操作：把多个服务搬回单体，换来生产力与可靠性的提升。他讲了这些服务当初为什么存在、为什么搬回、哪些 Rails 特性帮了忙、哪些拖了后腿。**和 2024 年 Eileen 的模块化单体复盘、2026 年的分片 talk 连起来，是完整的三年边界史。**
- **[Guardrails: Keeping customer data separate in a multi tenant system](https://www.youtube.com/watch?v=5MLT-QP4S74)**（Miles McGuire，21:01）——用 Active Record 与 `MemCacheStore` 做多租户数据隔离的护栏，附带可观测性收益。这条线在 2025 年变成 Mike Dalessio 的"每租户一个数据库"。
- **[Applying Shape Up in the Real World](https://www.youtube.com/watch?v=mYbxQwQAkes)**（Ryan Singer，31:26）——为什么照书搬 Shape Up 大多失败，以及可以怎么改。
- **[Wildest Dreams of Making Profit on Open Source](https://www.youtube.com/watch?v=gHUSoXJtatc)**（Irina Nazarova，31:39）——开源商业化怎么在不破坏开源的前提下拿到应有的价值。
- **[Don't Call It a Comeback](https://www.youtube.com/watch?v=Dj8VGizRT6E)**（Jason Charnes，26:01）——"别说回归，Rails 从来没走"。
- **[Powerful Rails Features You Might Not Know](https://www.youtube.com/watch?v=iPCqwZ9Ouc4)**（Chris Oliver，42:19）——一份很实用的清单：`excluding`、`strict_loading`、虚拟列、`with_options`、`attr_readonly`、命名变体、Action Text 嵌入任意记录、自定义 Turbo Stream Action、7.1 的认证与 `normalizes`。
- **[Demystifying the Ruby package ecosystem](https://www.youtube.com/watch?v=kaRhg3QDzFY)**（Jenny Shen，30:36）——从 Gemfile 到安装的完整流程、调试 gem 的方法、以及怎么选 gem 才不引入安全风险。她在 2026 年讲的是 compact index 本身。
- **[Untangling cables and demystifying twisted transistors](https://www.youtube.com/watch?v=GrHpop5HtxM)**（Vladimir Dementyev，36:46）——Action Cable 的内部机制；做实时功能到一定复杂度后，这些知识会从"可选"变成"必须"。他在 2026 年讲的是 Active Job 的 durable orchestration。

<details markdown="1">
<summary>English · Section 5</summary>

Brian Scanlan's Intercom talk runs the reverse of the usual direction: several services moved back into the monolith for productivity and reliability wins — read with Eileen's 2024 retrospective and the 2026 sharding talk, it completes a three-year history of boundaries. Miles McGuire's multi-tenant guardrails (Active Record plus MemCacheStore) point toward Mike Dalessio's per-tenant database in 2025. Ryan Singer on why Shape Up fails when copied literally, Irina Nazarova on commercial open source, Jason Charnes on "Rails never left", Chris Oliver's list of underused Rails features, Jenny Shen on the gem ecosystem (she covers the compact index itself in 2026), and Vladimir Dementyev on Action Cable internals (his 2026 talk is durable orchestration).

</details>

## 全部 29 条

| 主题 | 场次 | 讲者 | 一句话结论 |
| --- | --- | --- | --- |
| 七件套 | [Opening Keynote](https://www.youtube.com/watch?v=iqXjGiQ_D-A) | DHH | Propshaft、Turbo 8、Strada、Solid Cache、Solid Queue、Mission Control、Kamal |
| 七件套 | [Solid Cache](https://www.youtube.com/watch?v=wYeVne3aRow) | Donal McBreen | 磁盘缓存够快：缓存期从几天到几个月，邮件展示快 40% |
| 七件套 | [Propshaft](https://www.youtube.com/watch?v=yFgQco_ccgg) | Breno Gazzola | Rails 7 的无 Node 资产管线，以及几个 gem 的分工 |
| 七件套 | [Making a difference with Turbo](https://www.youtube.com/watch?v=m97UsXa6HFg) | Jorge Manrubia | Turbo 的 morphing：局部替换的默认写法 |
| 内部 | [Zeitwerk Internals](https://www.youtube.com/watch?v=YTMS1N7jI78) | Xavier Noria | 常量怎么被找到，`NameError` 为什么只在生产出现 |
| 内部 | [The Magic of Rails](https://www.youtube.com/watch?v=nvuPisDQ1hI) | Eileen Uchitelle | 把框架的"魔法"还原成可复用的设计模式 |
| 内部 | [Rails and the GC](https://www.youtube.com/watch?v=IcN7yFTS8jY) | Peter Zhu | GC 指标与 Autotuner；Storefront Renderer 快 13% |
| 内部 | [Rails::HTML5](https://www.youtube.com/watch?v=USPLEASZ0Dc) | Mike Dalessio | 三年跨项目迁移：从 2015 漏洞到默认 HTML5 消毒器 |
| 内部 | [Rails Core AMA](https://www.youtube.com/watch?v=9GzYoUFIkwE) | 10 位 Core 成员 | 功能怎么决定、Rails 往哪走、怎么进 Core |
| 数据库 | [Composite Primary Keys](https://www.youtube.com/watch?v=aOD0bZfQvoY) | Nikita Vasilevsky | 复合主键能用的前提是 query constraints |
| 数据库 | [Multiple Databases](https://www.youtube.com/watch?v=XjCqiyYVypI) | Julia López | 多库比想象的简单，但要判断什么时候值得 |
| 数据库 | [Trilogy migration](https://www.youtube.com/watch?v=AUV3Xgy-zuE) | Adrianna Chang | Shopify 从 mysql2 换到 Trilogy 的原因与过程 |
| Hotwire | [Strada](https://www.youtube.com/watch?v=LKBMXqc43Q8) | Jay Ohms | 让 Web 应用驱动原生交互，补齐 Hotwire 家族 |
| Hotwire | [Turbo Native](https://www.youtube.com/watch?v=hAq05KSra2g) | Joe Masilotti | 从零做一个 Turbo Native iOS 应用 |
| Hotwire | [Offline PWA](https://www.youtube.com/watch?v=Gj8ov0cOuA0) | Alicia Rojas | IndexedDB + Hotwire 做离线 CRUD |
| Hotwire | [Future of Rails as Full-Stack](https://www.youtube.com/watch?v=iRjei4nj41o) | Marco Roth | Stimulus/Turbo 的走向与组合方式 |
| Hotwire | [Hotwire Cookbook](https://www.youtube.com/watch?v=F75k4Oc6g9Q) | Yaroslav Shmarov | 常见前端问题的 Hotwire 解法、边界与坏味道 |
| Hotwire | [Tailwind CSS](https://www.youtube.com/watch?v=TNXM4bqGqek) | Adam Wathan | "关注点分离"不适合 HTML 与 CSS |
| 边界 | [Monolith-ifying microservices](https://www.youtube.com/watch?v=wV1Yva-Dp4Y) | Brian Scanlan | 把服务搬回单体，换来生产力与可靠性 |
| 边界 | [Guardrails](https://www.youtube.com/watch?v=5MLT-QP4S74) | Miles McGuire | 多租户数据隔离的护栏，附带可观测性 |
| 工程 | [Shape Up in the Real World](https://www.youtube.com/watch?v=mYbxQwQAkes) | Ryan Singer | 照书搬 Shape Up 为什么大多失败 |
| 工程 | [Profit on Open Source](https://www.youtube.com/watch?v=gHUSoXJtatc) | Irina Nazarova | 开源商业化怎么不破坏开源 |
| 工程 | [Don't Call It a Comeback](https://www.youtube.com/watch?v=Dj8VGizRT6E) | Jason Charnes | Rails 从来没走 |
| 工程 | [Powerful Rails Features](https://www.youtube.com/watch?v=iPCqwZ9Ouc4) | Chris Oliver | 一份被低估的 Rails 特性清单 |
| 工程 | [Ruby package ecosystem](https://www.youtube.com/watch?v=kaRhg3QDzFY) | Jenny Shen | Gemfile 到安装的流程、调试 gem、安全选型 |
| 工程 | [Untangling cables](https://www.youtube.com/watch?v=GrHpop5HtxM) | Vladimir Dementyev | Action Cable 内部机制：实时功能复杂后的必需品 |
| 片段 | [Amsterdam promo](https://www.youtube.com/watch?v=9RZVdXyzwCw) | — | 会前宣传片 |
| 片段 | [Rails Luminary 2023](https://www.youtube.com/watch?v=RA_OCkcaOMU) | Chris Oliver / Tobias Lütke | 首届 Luminary：Chris Oliver 与 Tobi 获奖 |

<details markdown="1">
<summary>English · All 29 at a glance</summary>

26 sessions (2 keynotes, 1 AMA, 23 talks) plus a promo clip and the first Rails Luminary award. The registry keeps all 29 so the column stays exhaustive; the two clips are catalogued without summaries.

</details>

## 三年连起来看

| 2023 | 2025 | 2026 |
| --- | --- | --- |
| Solid Cache：磁盘缓存够不够快 | Solid Queue 内部复盘；多租户 SQLite | Solid Cable 4.1 批量写入（[精读](/posts/solid-cable-4-1-internals/)） |
| Kamal 首次亮相（七件套之一） | — | Kamal 2.12 逐行拆 `kamal deploy`（[精读](/posts/kamal-2-12-deploy-internals/)） |
| GC 与 Autotuner（13%） | Ruby Stability at Scale | as-if 规则、分配优化 70%、ZJIT |
| Trilogy 迁移 | Intercom 迁移护栏 | Sharding Is Hard |
| Turbo morphing | Hotwire 离线与移动端 | Practical Hotwire 的 12 个坑 |

<details markdown="1">
<summary>English · 2023 → 2025 → 2026</summary>

Solid Cache's "is disk fast enough" becomes Solid Queue internals and multi-tenant SQLite, then Solid Cable 4.1's batched writes. Kamal debuts as one of seven tools and ends up as a line-by-line deploy walkthrough. GC tuning with Autotuner becomes Ruby stability at scale, then the as-if rule and allocation work in Ruby 4.0. Trilogy's client migration becomes Intercom's migration guardrails and then sharding. Turbo morphing becomes offline support and Hotwire's practical pitfalls.

</details>

## 参考

- [Rails World 2023 播放列表](https://www.youtube.com/playlist?list=PLHFP2OPUpCeY9IX3Ht727dwu5ZJ2BBbZP)
- 元数据登记：`_data/rails_talks.yml`（29 条）
- 相关：[Rails World 2024](/posts/rails-world-2024-31-talks-map/)、[Rails World 2025](/posts/rails-world-2025-32-talks-map/)、[Rails World 2026](/posts/rails-world-2026-27-talks-map/)