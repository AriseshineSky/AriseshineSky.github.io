---
title: "Heroku 还在为 Rails 开源社区做贡献吗？2024–2026 的证据、边界与来源评估"
date: 2026-12-22 14:00:00 -0600
categories: [ruby, ecosystem]
tags: [heroku, rails, ruby, open-source, puma, ruby-central, community, sponsorship, salesforce]
description: >-
  把 Puma keep-alive issue/PR、Heroku Ruby buildpack 更新记录、Heroku 官方博客、Rails World 赞助名单
  与 Ruby Central 公告放在一起，核对 2024–2026 年 Heroku 对 Rails/Ruby 开源生态的实际贡献：
  它仍在维护 Rails 部署基础设施、参与 Puma 修复、参与 Ruby 治理并赞助大会，但已不是 Rails 核心开发主力，
  且 2026 年转入 sustaining engineering。文末逐类评估这些材料是否值得引用、各自有什么偏见。
---

> 调研时间：2026-12-22。材料以公开 GitHub 记录、官方公告与少量媒体报道为准；
> 文中区分「代码/维护贡献」「资金/会议赞助」「治理参与」三类，避免把它们混为一谈。
> 站内相关：[Foreman 详解：Procfile 进程管理器](/posts/foreman-procfile-process-manager/)、
> [Rails 开发环境与数据库授权](/posts/rails-development-environment-and-database-roles/)。

「Heroku 还在为 Rails 开源社区做贡献吗？」这个问题很容易被两种情绪带走：一种记得 2010 年代 Heroku
是 Rails 部署的代名词、赞助社区、雇佣 Ruby 维护者；另一种只记得 2022 年取消免费套餐、2026 年
Salesforce 把 Heroku 转入 sustaining engineering。把这两种印象放到 2024–2026 的具体记录里核对，
结论更接近：**还在贡献，但形态从「Rails 核心生态推动者」变成了「基础设施维护者 + 个体参与 + 有限赞助」。**

## TL;DR

- **最大的直接技术贡献在 Puma，而不是 rails/rails。** Heroku 工程师 Richard Schneeman（Salesforce principal engineer，维护 Heroku Ruby buildpack）在 2024-09 报告了 Puma keep-alive 长尾延迟问题（[puma#3487](https://github.com/puma/puma/issues/3487)）；Heroku Router 2.0 的排查确认根因在 Puma，随后上游在 2025 年完成修复（[puma#3678](https://github.com/puma/puma/pull/3678)、[puma#3794](https://github.com/puma/puma/pull/3794)）。Puma 是 Rails 默认 Web 服务器，这是实打实的 upstream 贡献。
- **Heroku Ruby buildpack 仍在活跃维护。** 仓库是 MIT 开源，CHANGELOG 到 **v370（2026-12-15）**；2024-11 加入 Rails 8 检测，2026 年跟进 Ruby 4.0、默认 Ruby 3.4.13 等。它是 Heroku 平台工具，不是 Rails 上游，但直接服务 Rails 部署。
- **其他开源项目属于「平台周边」**：`barnes`（Ruby/Puma 运行时指标）、`platform-api`、`heroku-applink-ruby`、`heroku-cli` 等都有 2026 年提交，但规模和外部影响远小于 Puma/buildpack。
- **治理与社区参与是真实的，但要看清利益相关**：Schneeman 于 2025-10-22 加入 Ruby Central 开源委员会；2026 年执笔 RubyGems fracture 事件报告（由 Ruby Central 董事会批准，并非独立调查，社区对相关处理仍有争议）。
- **赞助是阶段性、非核心成员级别**：Salesforce Heroku 是 **Rails World 2025 银牌赞助商**；但不在 Rails Foundation 的核心成员名单里，2026 年 Rails World 官方赞助名单中也没有出现 Heroku。
- **商业大背景是收缩**：2026-02-06 Heroku 宣布转向 sustaining engineering（[官方说明](https://www.heroku.com/blog/an-update-on-heroku/)，后于 2026-12-04 更新澄清不是关停）；新 Enterprise 合同仅限有限情况，重点变成稳定性、安全与维护。未来 OSS 投入大概率是「维护型」，不宜期待回到 2010 年代的投入强度。
- **来源评估：值得参考，但必须分层使用。** GitHub issue/PR/CHANGELOG 是最硬的一手证据；Heroku 官方博客有信息价值但属于公司叙事；赞助页能证明赞助行为但不能证明代码贡献；Ruby Central 报告要标注作者身份与董事会批准背景。

## 一、先给结论：贡献还在，但重心变了

把「贡献」拆成几类，画面会清楚很多：

| 贡献类型 | 2024–2026 具体证据 | 外部影响 | 属于 Rails 核心开发吗？ |
| --- | --- | --- | --- |
| Web 服务器修复（Puma） | issue #3487、PR #3678/#3794，以及作者持续提交 | 高：Puma 是 Rails 默认服务器 | 否，但直接关系 Rails 运行时 |
| 部署基础设施（Ruby buildpack） | MIT 仓库活跃至 v370（2026-12），Rails 8/Ruby 4.0 支持 | 中：Heroku 上的 Rails 部署 | 否，平台专属 |
| 平台周边 OSS | `barnes`、`platform-api`、`heroku-applink-ruby`、CLI | 低到中 | 否 |
| 社区治理 | Ruby Central 开源委员会、RubyGems 事件报告 | 中：治理层面 | 否 |
| 会议赞助 | Rails World 2025 银牌赞助商 | 中：社区活动 | 否 |
| `rails/rails` 框架开发 | 公开记录里不是近年的主要贡献形式 | — | 否 |

所以更准确的说法是：

- **有贡献，而且 Puma 那一项技术含量和实际影响都不低；**
- **但贡献高度集中在少数个人（尤其 Richard Schneeman）和 Heroku 平台自身需要的组件上；**
- **Heroku 已经不是 Rails 核心团队/核心赞助生态里的中心公司**（Shopify、GitHub、37signals、Basecamp、AppSignal 等更显眼）。

<details markdown="1">
<summary>English</summary>

The honest answer is neither "Heroku left Rails" nor "Heroku is still a major Rails force". Split contributions by type:

- **Puma**: Heroku/Salesforce engineer Richard Schneeman opened the keep-alive long-tail issue (#3487) in Sep 2024; Heroku traced the root cause during Router 2.0 work; upstream fixes landed in 2025 (#3678, #3794), with Schneeman remaining an active Puma contributor.
- **Ruby buildpack**: MIT-licensed and actively maintained through v370 (Dec 2026), with Rails 8 detection and Ruby 4.0 support. Platform-specific, but directly affects Rails deployments.
- **Other OSS**: `barnes`, `platform-api`, `heroku-applink-ruby`, `heroku-cli` have recent commits, but smaller external impact.
- **Governance/community**: Schneeman joined Ruby Central's Open Source Committee in Oct 2025 and authored the 2026 RubyGems fracture report (approved by the board, not independent; contested).
- **Sponsorship**: Salesforce Heroku was a Silver Sponsor of Rails World 2025, but is not a Rails Foundation Core member and is absent from the Rails World 2026 sponsor list.
- **Business context**: Heroku announced a shift to sustaining engineering in Feb 2026 and clarified in Dec 2026 that it is not shutting down. Future OSS work is likely maintenance-oriented.

Direct Rails framework development is not where Heroku's recent footprint is. The contribution is real, but narrower and more individual/platform-infrastructure-centric than in the early 2010s.

</details>

## 二、证据链一：Puma keep-alive 长尾延迟

这是目前最扎实、也最能说明「Heroku 还在做 upstream 贡献」的一条链。

### 2.1 时间线

1. **2024-09-13**：Richard Schneeman 在 Puma 仓库开 issue
   [Perf issue: High longtail response times with KeepAlive=true...](https://github.com/puma/puma/issues/3487)。
   issue 里用 `ab -k`、`hey` 等工具复现了「keep-alive 开启后，长尾响应时间高出数量级」的现象。
2. **Router 2.0 beta / GA 期间**：Heroku 工程团队在排查 Router 2.0 的延迟问题时，发现这不是 Router 的 bug，
   根因在 Puma。Heroku 博客
   [Pumas, Routers & Keepalives—Oh my!](https://www.heroku.com/blog/pumas-routers-keepalives-ohmy/)
   记录了完整调查：Judoscale 先报告高负载下 P95/P99 延迟异常，团队注入 200ms 应用延迟后稳定复现，
   最后用对比实验证明问题只出现在 Puma；他们还给社区的临时规避方式是 `enable_keep_alives false`。
3. **2025-07-31**：Puma 上游合并了 MSP-Greg 的修复 PR
   [Fix long tail response problem - revised (#3678)](https://github.com/puma/puma/pull/3678)。
   Heroku 博客也说明该方案来自 MSP-Greg 推荐的架构调整，不是 Heroku 单方面完成。
4. **2025-10-16**：Schneeman 的后续 PR
   [Reintroduce keepalive "fast inline" behavior (#3794)](https://github.com/puma/puma/pull/3794)
   合并，在保证公平性的前提下恢复了 fast-inline 优化，解决 JRuby 等场景的性能回退。
5. **2025–2026 持续参与**：GitHub 搜索显示，Schneeman 在 `puma/puma` 有大量已合并 PR 和 issue，
   包括 2025-12 提出、2026-03 合并的
   [Use IPv6 (`::`) default for production (#3847)](https://github.com/puma/puma/pull/3847)、
   [Refactor request.rb (#3803)](https://github.com/puma/puma/pull/3803)、
   [Fix TruffleRuby backtrace format test expectation (#3858)](https://github.com/puma/puma/pull/3858) 等。
   Heroku 官方博客
   [Upgrade to Puma 7 and Unlock the Power of Fair Scheduled Keep-alive](https://www.heroku.com/blog/upgrade-to-puma-7-and-unlock-the-power-of-fair-scheduled-keep-alive/)
   也用整篇长文解释了这个 bug 的机制和 Puma 7 的修复。

### 2.2 为什么这算「真贡献」

- **修在 upstream，不是 Heroku fork**：问题在 Puma 主线修复，所有使用 Puma 的 Rails 应用都受益，
  而不是只给 Heroku 客户打补丁。
- **不只是发博客**：有可验证的 issue、PR、合并记录和后续提交；issue 由 Heroku 工程师提出，
  复现与根因分析由 Heroku Router 团队参与，修复由 Puma 维护者与 Heroku 工程师协作完成。
- **切中 Rails 默认栈**：Rails 默认用 Puma；keep-alive 长尾延迟直接影响 Puma + Rails 的线上性能。

也要避免夸大：

- 主修复 PR #3678 的作者是 MSP-Greg，不是 Heroku 员工；Heroku 的贡献主要是**发现/复现/定位/推动**，
  加上 Schneeman 的 issue、后续 PR 和性能回归验证。把它说成「Heroku 单独修了 Puma」不准确。
- 这是**个人深度参与 + 公司平台需求驱动**的组合，不等于 Heroku 全公司有系统性的 Rails 上游投入计划。

<details markdown="1">
<summary>English</summary>

The Puma keep-alive saga is the strongest evidence of real upstream contribution:

1. On 2024-09-13, Richard Schneeman (Salesforce principal engineer, Heroku Ruby buildpack maintainer) opened [puma#3487](https://github.com/puma/puma/issues/3487) with reproducible long-tail latency numbers under keep-alive.
2. During Router 2.0 work, Heroku traced a latency regression to Puma; the [Heroku engineering deep dive](https://www.heroku.com/blog/pumas-routers-keepalives-ohmy/) shows the reproduction (injecting 200 ms app latency), the TCP/keep-alive analysis, and confirms the issue was Puma-specific. The temporary workaround was `enable_keep_alives false`.
3. Upstream merged MSP-Greg's revised fix [puma#3678](https://github.com/puma/puma/pull/3678) on 2025-07-31; Schneeman followed with [puma#3794](https://github.com/puma/puma/pull/3794) (merged 2025-10-16) to restore fast-inline behavior safely.
4. Schneeman remained very active in Puma through 2026, e.g. [IPv6 default (#3847)](https://github.com/puma/puma/pull/3847), [request refactor (#3803)](https://github.com/puma/puma/pull/3803), [TruffleRuby backtrace test fix (#3858)](https://github.com/puma/puma/pull/3858). Heroku also published a detailed [Puma 7 keep-alive post](https://www.heroku.com/blog/upgrade-to-puma-7-and-unlock-the-power-of-fair-scheduled-keep-alive/).

Why it counts: the fix is upstream (not a Heroku fork), directly benefits Rails apps since Puma is the default server, and is backed by verifiable issues/PRs/merge dates. But do not overstate it: the main architectural fix #3678 came from MSP-Greg; Heroku's role was discovery, reproduction, diagnosis, follow-up PRs and benchmarking. And it is largely one individual's deep involvement coupled with Heroku's platform incentives, not evidence of a broad company-wide Rails upstream program.

</details>

## 三、证据链二：Heroku Ruby buildpack 与平台周边 OSS

### 3.1 Ruby buildpack：活跃、开源，但 platform-specific

[heroku/heroku-buildpack-ruby](https://github.com/heroku/heroku-buildpack-ruby) 是 MIT 许可的经典 buildpack，
负责在 Heroku 上安装 Ruby、Bundler、Node/Yarn，并处理 Rails 资产编译/数据库等约定。

可核对的事实：

- [CHANGELOG](https://github.com/heroku/heroku-buildpack-ruby/blob/main/CHANGELOG.md) 最新到
  **v370（2026-12-15）**，此前 v369（2026-12-08）、v368（2026-11-19）、v367（2026-11-12）连续发布。
- **Rails 8 检测**：v281（2024-11-07）加入 `Add detection support for Rails 8`（PR #1498）。
- **Ruby 4.0 / 新 Ruby 版本跟进**：2026 年多个版本加入 Ruby 4.0.x 支持；v368（2026-11-19）
  把默认 Ruby 版本更新到 3.4.13。
- 最近 100 个提交里，主要维护者是 `schneems`（Richard Schneeman）和 `heroku-linguist[bot]`，
  以及 `edmorley`、`colincasey` 等贡献者；说明它不是无人维护的归档仓库。

它的价值与边界：

- **价值**：是 Rails 在 Heroku 部署路径上的关键基础设施；开源可审计，也常被其他 PaaS/buildpack 生态参考。
- **边界**：它是 Heroku 平台自己的构建器，不是 Rails 上游项目；它的更新主要是兼容性、安全性和平台集成，
  不等于给 Rails 框架本身加功能或修 ActiveRecord bug。

### 3.2 其他 Ruby/平台周边项目

| 仓库 | 作用 | 近期状态（2026-12） |
| --- | --- | --- |
| [heroku/barnes](https://github.com/heroku/barnes) | Ruby gem，向 Heroku 上报 GC/ObjectSpace/Puma 指标 | MIT，2026-11 仍有提交 |
| [heroku/platform-api](https://github.com/heroku/platform-api) | Ruby HTTP client，访问 Heroku API | MIT，2026-06 更新 |
| [heroku/heroku-applink-ruby](https://github.com/heroku/heroku-applink-ruby) | Heroku AppLink Ruby SDK | BSD-3，2026-12 更新 |
| [heroku/heroku-cli](https://github.com/heroku/heroku-cli) | Heroku CLI（2026 年发布 v11，迁移 ESM/oclif v4） | ISC，2026-12 更新 |

这些项目对使用 Heroku 的 Ruby 团队有用，但影响范围主要是 Heroku 用户，不能和「对 Rails 社区整体基础设施的贡献」画等号。

<details markdown="1">
<summary>English</summary>

The [Heroku Ruby buildpack](https://github.com/heroku/heroku-buildpack-ruby) is MIT-licensed and clearly not abandoned: its [CHANGELOG](https://github.com/heroku/heroku-buildpack-ruby/blob/main/CHANGELOG.md) reached v370 on 2026-12-15; v281 (2024-11-07) added Rails 8 detection; 2026 releases added Ruby 4.0.x support and moved the default Ruby to 3.4.13 (v368). The last 100 commits are mainly from `schneems`, `heroku-linguist[bot]`, and a few other contributors.

Its value is real for Rails deployments on Heroku, and it is public/open-source. But it is Heroku platform infrastructure, not upstream Rails: updates are compatibility/security/platform integration, not Rails framework features.

Other Heroku Ruby-adjacent repos—[barnes](https://github.com/heroku/barnes) (GC/Puma metrics), [platform-api](https://github.com/heroku/platform-api), [heroku-applink-ruby](https://github.com/heroku/heroku-applink-ruby), [heroku-cli](https://github.com/heroku/heroku-cli) (v11 in 2026)—are active but mostly benefit Heroku users.

</details>

## 四、证据链三：Ruby 治理、RubyGems 报告与 Rails World 赞助

### 4.1 Ruby Central 开源委员会与 RubyGems 事件报告

- Ruby Central 2025-11-07 的更新宣布新增两位 Open Source Committee 成员：Bruno Miranda 和
  **Richard Schneeman**（[公告](https://rubycentral.org/news/ruby-central-update-friday-11-7-25/)）；
  Schneeman 本人说明他是 **2025-10-22** 加入的。
- 2026 年 Ruby Central 发布 **RubyGems Fracture Incident Report**，由 Schneeman 执笔
  （[Ruby Central 版本](https://rubycentral.org/news/rubygems-fracture-incident-report/)、
  [Schneeman 个人站点版本](https://www.schneems.com/2026/03/31/rubygems-fracture-incident-report/)）。
  事件背景是 2025-09 Ruby Central 接管 RubyGems GitHub 仓库、移除原维护者权限，引发社区分裂；
  报告试图给出经过与反思。
- **必须标注的利益相关**：The Register 报道指出 Schneeman 是 Salesforce principal engineer、
  维护 Heroku Ruby buildpack，并在 RubyGems 事件后加入 Ruby Central 开源委员会（The Register 称其进入董事会）；
  报告经董事会批准，并非独立调查（[The Register, 2026-04-01](https://www.theregister.com/2026/04/01/ruby_central_report/)）。
  原 RubyGems 维护者一方仍有强烈异议，并另建 fork（Gem Cooperative）。

因此这条应这样表述：**Heroku/Salesforce 背景的工程师确实进入了 Ruby 生态治理核心圈，并承担了重要文档/协调工作；
但这是高度争议事件中的一方视角，不是中立第三方结论。**

### 4.2 Rails World 赞助与 Rails Foundation 成员

- **Rails World 2025（阿姆斯特丹）**：官方赞助商公告把 **Salesforce Heroku** 列为 Silver Sponsor，
  并说明其展位会有 demo、技巧分享和赠品（
  [Meet the Rails World 2025 Sponsors](https://rubyonrails.org/2025/8/25/meet-the-rails-world-2025-sponsors)）。
- **Rails World 2026（奥斯汀）**：官方赞助名单中未见 Heroku（
  [2026 赞助公告](https://rubyonrails.org/2026/9/18/rails-world-2026-livestream-and-sponsors)）。
- **Rails Foundation**：Heroku/Salesforce 不在其核心成员名单中（
  [The Rails Foundation](https://rubyonrails.org/foundation)、
  [2026 Wrap Up](https://rubyonrails.org/2026/12/21/2026-wrap-up-rails-foundation)）。

赞助是真实的贡献，但它是**阶段性的资金/会议支持**，不能推导出持续的代码投入；2025 有、2026 没有，
也提示这种支持会随商业周期波动。

<details markdown="1">
<summary>English</summary>

**Ruby Central governance.** Ruby Central's 2025-11-07 update added Bruno Miranda and Richard Schneeman to its Open Source Committee ([announcement](https://rubycentral.org/news/ruby-central-update-friday-11-7-25/)); Schneeman says he joined on 2025-10-22. In 2026 Ruby Central published the RubyGems Fracture Incident Report authored by Schneeman ([Ruby Central](https://rubycentral.org/news/rubygems-fracture-incident-report/), [author copy](https://www.schneems.com/2026/03/31/rubygems-fracture-incident-report/)). The report concerns Ruby Central's Sep 2025 takeover of the RubyGems GitHub repo and removal of maintainers, which split the community. Caveat: The Register notes Schneeman is a Salesforce principal engineer maintaining the Heroku Ruby buildpack and joined Ruby Central after the incident; the report was approved by the board and is not independent ([The Register](https://www.theregister.com/2026/04/01/ruby_central_report/)). Former maintainers dispute parts of it and forked RubyGems. This is real governance involvement, but it is a contested participant's account.

**Rails World / Rails Foundation.** Salesforce Heroku was a **Silver Sponsor of Rails World 2025** ([official sponsor post](https://rubyonrails.org/2025/8/25/meet-the-rails-world-2025-sponsors)). Heroku does not appear in the Rails World 2026 sponsor announcement ([2026 sponsors](https://rubyonrails.org/2026/9/18/rails-world-2026-livestream-and-sponsors)), and is not a Rails Foundation Core member ([Foundation](https://rubyonrails.org/foundation), [2026 wrap-up](https://rubyonrails.org/2026/12/21/2026-wrap-up-rails-foundation)). Sponsorship is real support, but episodic and financial—not evidence of continuous engineering investment.

</details>

## 五、时间线背景：从「Rails 默认 PaaS」到 sustaining engineering

理解 2026 年的信号，需要把 Heroku 的商业变化放在旁边：

- **2026-02-06**：Heroku 负责人 Nitin T. Bhat 发布
  [An Update on Heroku](https://www.heroku.com/blog/an-update-on-heroku/)。
  SiliconANGLE 等媒体报道其要点：不再向新客户提供 Enterprise Account 订阅（后来措辞调整为「仅限有限情况」），
  缩减新功能开发，继续安全/可靠性更新（
  [SiliconANGLE, 2026-02-06](https://siliconangle.com/2026/02/06/salesforce-stop-selling-enterprise-heroku-subscriptions-scale-back-upgrades/)）。
- **2026-03-19**：Heroku 发布 [March 2026 Update](https://www.heroku.com/blog/march-2026-update/)，
  明确表示已转向 **Sustaining Engineering**，同时仍在发布 1GB slug、延长构建超时、CLI v11 等更新。
- **2026-12-04**：Heroku 更新 An Update on Heroku，澄清不是关停：现有合同与信用卡客户不受影响，
  并列举 2026 年发布的 Heroku Postgres Advanced、Modern Cloud Native Buildpacks、静态站点支持、
  Fine-Grained Access Control 等更新。

这对开源贡献的含义：

- **维护会继续**：buildpack、安全更新、Ruby 新版本支持仍需要人做；2026 年 12 月 buildpack 仍在发版就是证据。
- **新功能与生态营销投入会收紧**：Rails World 赞助、试点性社区项目、全职 OSS 推动的预算空间变小。
- **个人角色更关键**：Schneeman 这类既在 Salesforce/Heroku 内部又深度参与 Puma/Ruby Central 的工程师，
  其个人投入会显著影响「Heroku 是否还在贡献」的观感。

<details markdown="1">
<summary>English</summary>

Business context matters:

- On 2026-02-06, Heroku's Nitin T. Bhat published [An Update on Heroku](https://www.heroku.com/blog/an-update-on-heroku/). Press coverage (e.g. [SiliconANGLE](https://siliconangle.com/2026/02/06/salesforce-stop-selling-enterprise-heroku-subscriptions-scale-back-upgrades/)) reported that new Enterprise subscriptions would be curtailed, new feature development scaled back, and security/reliability updates continued—with later wording limiting rather than eliminating new Enterprise accounts.
- Heroku's [March 2026 Update](https://www.heroku.com/blog/march-2026-update/) confirmed the shift to a **Sustaining Engineering** model while still shipping 1GB slugs, longer build timeouts and Heroku CLI v11.
- A 2026-12-04 update to the February post clarified that Heroku is not shutting down: existing customers are unaffected, and 2026 shipped Heroku Postgres Advanced, modern Cloud Native Buildpacks, static app support, and access-control improvements.

Implication for open source: maintenance continues (the Ruby buildpack shipped in Dec 2026), but feature/evangelism budgets likely tighten; individual contributors such as Schneeman matter disproportionately to how much "Heroku still contributes" is visible.

</details>

## 六、这些材料值得参考吗？逐类评估

结论：**值得参考，但要分层、交叉验证。** 这份清单按证据强度排序：

| 材料 | 参考价值 | 局限/偏见 | 建议用法 |
| --- | --- | --- | --- |
| Puma GitHub issue/PR、合并记录（#3487、#3678、#3794 等） | ★★★★★ 一手、可验证、带时间戳 | 需区分 issue 作者、PR 作者、维护者；搜到的数量会随查询与时间变化 | 作为核心论据，引用具体编号与日期 |
| Heroku Ruby buildpack 仓库 + CHANGELOG + commit 记录 | ★★★★★ 一手、开源许可、机器可查 | 平台专属，不能等同于 rails/rails 贡献 | 证明「仍在维护」，不要拔高成「框架贡献」 |
| Heroku 官方工程博客（Puma 调查、Puma 7 等） | ★★★★ 细节丰富，能理解动机与工程过程 | 公司叙事，存在自利偏差；页面 «Last Updated» 与原始发布日期常不一致 | 用来补故事和方法，技术结论要回到 PR/issue 核对 |
| Rails 官方赞助公告/Rails Foundation 页面 | ★★★★ 官方一手，赞助事实明确 | 赞助 ≠ 代码贡献；年度名单不代表长期承诺 | 只用于证明该年度赞助/成员身份 |
| Ruby Central 公告 + RubyGems 事件报告 | ★★★ 治理参与事实明确 | 报告由利益相关者执笔、董事会批准；非独立调查，社区争议大 | 必须注明作者身份与争议背景，必要时并列 The Register/反对者声音 |
| 科技媒体（The Register、SiliconANGLE 等） | ★★★ 用于商业时间线和外部视角 | 二手报道，可能简化细节 | 必须与 Heroku 官方公告对照 |
| 社交平台/搜索结果摘要/公司宣传语 | ★ 只适合发现线索 | 时间错乱、断章取义、营销偏差 | 不作为事实依据 |

一句话总结：

> **Heroku 还在为 Rails/Ruby 生态做贡献，但今天的贡献主要是 Puma 等运行时上游修复、Heroku 平台开源基础设施的维护、少量 Ruby 治理参与和阶段性会议赞助；它不是 Rails 核心开发的主力，未来也更可能是「维护型贡献者」而非「生态推动者」。**

## 参考

- Puma：[issue #3487](https://github.com/puma/puma/issues/3487) · [PR #3678](https://github.com/puma/puma/pull/3678) · [PR #3794](https://github.com/puma/puma/pull/3794) · [PR #3847](https://github.com/puma/puma/pull/3847) · [PR #3803](https://github.com/puma/puma/pull/3803) · [PR #3858](https://github.com/puma/puma/pull/3858)
- Heroku 博客：[Pumas, Routers & Keepalives—Oh my!](https://www.heroku.com/blog/pumas-routers-keepalives-ohmy/) · [Router 2.0 and HTTP/2 GA](https://www.heroku.com/blog/router-2dot0-http2-now-generally-available/) · [Puma 7 keep-alive](https://www.heroku.com/blog/upgrade-to-puma-7-and-unlock-the-power-of-fair-scheduled-keep-alive/) · [An Update on Heroku](https://www.heroku.com/blog/an-update-on-heroku/) · [March 2026 Update](https://www.heroku.com/blog/march-2026-update/)
- Heroku OSS：[heroku-buildpack-ruby](https://github.com/heroku/heroku-buildpack-ruby) · [CHANGELOG](https://github.com/heroku/heroku-buildpack-ruby/blob/main/CHANGELOG.md) · [barnes](https://github.com/heroku/barnes) · [platform-api](https://github.com/heroku/platform-api) · [heroku-applink-ruby](https://github.com/heroku/heroku-applink-ruby) · [heroku-cli](https://github.com/heroku/heroku-cli)
- Rails 社区：[Rails World 2025 Sponsors](https://rubyonrails.org/2025/8/25/meet-the-rails-world-2025-sponsors) · [Rails World 2026 Sponsors](https://rubyonrails.org/2026/9/18/rails-world-2026-livestream-and-sponsors) · [The Rails Foundation](https://rubyonrails.org/foundation)
- Ruby Central：[Open Source Committee 更新（2025-11-07）](https://rubycentral.org/news/ruby-central-update-friday-11-7-25/) · [RubyGems Fracture Incident Report](https://rubycentral.org/news/rubygems-fracture-incident-report/) · [Schneeman 个人版报告](https://www.schneems.com/2026/03/31/rubygems-fracture-incident-report/)
- 媒体：[The Register: RubyGems fracture report](https://www.theregister.com/2026/04/01/ruby_central_report/) · [SiliconANGLE: Heroku enterprise subscriptions](https://siliconangle.com/2026/02/06/salesforce-stop-selling-enterprise-heroku-subscriptions-scale-back-upgrades/)
