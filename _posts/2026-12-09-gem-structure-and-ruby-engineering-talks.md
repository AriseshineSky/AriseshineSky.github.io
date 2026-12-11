---
title: "gem 结构与 Ruby 工程化：一份 2023–2026 的 talk 清单"
date: 2026-12-09 22:00:00 +0800
categories: [rails-talks, gems]
tags: [ruby, rails, gems, bundler, engineering, modular-monolith, talks]
description: >-
  gem 内部结构几乎从不出现在 Rails World——它在 RubyKaigi（Goodbye fat gem、Faster Bundler）
  与 RailsConf（Searls 的 15 分钟）。这份清单把 16 场 talk 按"包与依赖 / gem 结构与发布 /
  应用结构 / 流程与质量"分组，标出哪些已登记进本站两张登记表、哪些已成篇，并给四条按目标选片的读法。
---

> 素材：[Sidekiq 专栏](/learning/sidekiq/) 之外的「按问题找 talk」清单。登记表见
> [`_data/rails_talks.yml`](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/_data/rails_talks.yml)（Rails World 与官方频道）与
> [`_data/rubycentral.yml`](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/_data/rubycentral.yml)（RubyConf 与 RubyGems 公告）；
> 链接于 2026-12-09 全部验过 200。
> 专栏导航：[Rails World 精读](/learning/rails-talks/)。

"有没有讲 gem 结构的 talk"这个问题，答案比想象中稀疏：Rails World 四届 119 场里，直接讲 gem 内部结构的**一场都没有**；真正讲这个的是 RubyKaigi 与 RailsConf。反过来，"应用怎么拆、边界怎么划"几乎只在 Rails World 与地区会议里。这篇把两边合起来，按工程决策分组，并标出哪些已经在登记表里。

## TL;DR

- **gem 结构在 RubyKaigi**：[Goodbye fat gem 2025](https://rubykaigi.org/2025/presentations/ktou.html)（原生扩展/预编译）、[Faster Bundler](https://rubykaigi.org/2026/presentations/Edouard-chin.html)（2026，Bundler 重写中）、[Road to Go gem](https://rubykaigi.org/2025/presentations/sue445.html)（用 Go 写扩展 gem）。
- **最短的入门仍是** [How to Make a Gem of a Gem](https://www.youtube.com/watch?v=tOX_W1dyx7A)（Justin Searls，RubyConf 2021，15 分钟）—— 已登记进 `rubycentral.yml`。
- **库设计与框架的接缝**：Marco Roth 的 ReActionView / Herb 两场（本站已成篇），是"一个 gem 怎么嵌进 Rails"最具体的样本。
- **包生态**：Jenny Shen 两场（2023 生态总览、2026 compact index）+ Aaron Patterson 2026（gem install 重写）。
- **应用结构**：Eileen Uchitelle 2024 先泼冷水，[Doximity 的 Packwerk 演讲](https://2023.rockymtnruby.dev/talks/modularizing-rails-monoliths-one-bite-at-a-time/)（2023）给可执行路径，AngelList / Gusto / Doximity 三场 2025 给真实形态。

<details markdown="1">
<summary>English</summary>

- **Gem structure lives at RubyKaigi**: Goodbye fat gem 2025 (native extensions, precompiled gems), Faster Bundler (RubyKaigi 2026), Road to Go gem (2025).
- **The shortest on-ramp** is still Justin Searls' 15-minute "How to Make a Gem of a Gem" (RubyConf 2021), now registered in `rubycentral.yml`.
- **Library-to-framework seams**: Marco Roth's ReActionView and Herb talks, both already written up on this site.
- **Package ecosystem**: Jenny Shen twice (2023 overview, 2026 compact index) plus Aaron Patterson on rewriting gem install.
- **Application structure**: Eileen Uchitelle's cold shower (2024), Doximity's Packwerk talk (2023) for a migration path, and AngelList / Gusto / Doximity (2025) for three real shapes.

</details>

## 一、为什么 gem 结构不在 Rails World

两个会议的分工很清楚：

| 会议 | 关心什么 | 典型题目 |
| --- | --- | --- |
| Rails World | 应用怎么写、怎么部署、怎么拆 | 单体边界、Solid 三件套、部署、性能 |
| RubyKaigi | 语言与工具链的内部 | Bundler/RubyGems、parser、JIT、类型系统 |
| RubyConf | 生态与社区、实践复盘 | gem 打包、维护者视角、工程文化 |

所以"想读 gem 结构"这件事，先换会议，再看标题——这也是本站两张登记表按来源分开的原因：`rails_talks.yml` 收官方频道与 RailsConf 存档，`rubycentral.yml` 收 RubyConf 与 RubyGems 公告。RubyKaigi 不在这两张表的口径里，本篇直接给链接。

<details markdown="1">
<summary>English</summary>

The division of labour is clear: Rails World is about building, deploying and splitting *applications*; RubyKaigi is about the internals of the language and toolchain (Bundler/RubyGems, parser, JIT, types); RubyConf is about ecosystem and practice. That is why this site keeps two registries — `rails_talks.yml` for the official channel plus the RailsConf archive, `rubycentral.yml` for RubyConf and RubyGems announcements. RubyKaigi falls outside both, so this post links it directly.

</details>

## 二、包与依赖：四场

| 年 | talk | 讲者 | 解决什么问题 |
| --- | --- | --- | --- |
| 2023 | [Demystifying the Ruby package ecosystem](https://youtu.be/kaRhg3QDzFY) | Jenny Shen | `gem`/`bundler`/`rubygems` 三者的边界，依赖解析到底在解什么 |
| 2026 | [The RubyGems Compact Index](https://youtu.be/Z9XUvK8Sr5c) | Jenny Shen | `bundle install` 每次都要下载的那个索引，格式与增量更新（[本站精读](/posts/rubygems-compact-index/)） |
| 2026 | [Ractors, JIT Compilers, and Rewriting How Gems Install](https://youtu.be/pu403pB3Wh0) | Aaron Patterson | 安装机制正在被重写：不再 `gem install` 后落一堆文件？ |
| 2026 | [Faster Bundler, Happier Developers](https://rubykaigi.org/2026/presentations/Edouard-chin.html) | Edouard Chin | RubyKaigi 2026：解析器、lockfile、安装管线哪里慢（[本站精读](/posts/faster-bundler/)） |

Jenny Shen 的两场是"先懂语义、再懂实现"的组合：2023 那场解释 `gemspec` 里的 `dependencies` 为什么会把两个无关的 gem 拖进同一场版本冲突，2026 那场解释为什么 `bundle install` 大部分时间花在索引而不是下载。Aaron 2026 与 RubyKaigi 2026 则是"上游正在动"的部分——**如果你要写 gem，这两场决定了未来两年打包方式可能要改**。

<details markdown="1">
<summary>English</summary>

Jenny Shen's pair is "semantics first, implementation second": 2023 explains why two unrelated gems can collide through `gemspec` dependencies, 2026 explains why `bundle install` spends most of its time on the index rather than downloads. Aaron Patterson (2026) and RubyKaigi 2026 are about upstream moving — if you publish gems, these two decide whether your packaging has to change in the next two years.

</details>

## 三、gem 的结构与发布：五场

| 年 | talk | 讲者 | 一句话 |
| --- | --- | --- | --- |
| 2021 | [How to Make a Gem of a Gem](https://www.youtube.com/watch?v=tOX_W1dyx7A) | Justin Searls | 15 分钟从目录结构讲到 `gem push`，**best 的起点** |
| 2025 | [Goodbye fat gem 2025](https://rubykaigi.org/2025/presentations/ktou.html) | Kenta Murata | 原生扩展 gem 的"胖 gem"：平台矩阵、预编译、`gemspec` 怎么表达 |
| 2025 | [Road to Go gem](https://rubykaigi.org/2025/presentations/sue445.html) | sue445 | 用 Go 写 Ruby 扩展 gem 的全过程：`extconf`、构建、发布 |
| 2025 | [Introducing ReActionView](https://youtu.be/su8CJeVRYps) | Marco Roth | 一个 ERB 引擎 gem 怎么与 ActionView 兼容（本站[已成篇](/posts/reactionview-erb-engine/)） |
| 2026 | [Herb in Rails 8.2](https://youtu.be/REtfdqtW3PY) | Marco Roth | 同一个 gem 变成框架默认件的路径（[已成篇](/posts/herb-rails-8-2-erb-compiler/)） |

为什么把 Marco Roth 两场放在"gem 结构"里而不是"框架"里：它们是少数把**公共 API / 内部实现 / 与宿主框架的契约**三层分开讲的 talk。ReActionView 讲"我如何在不改 ActionView 的前提下换掉渲染后端"，Herb 讲"这个 gem 被框架收编之后，边界怎么重画"。这比任何 `gemspec` 教程更接近"结构"。

`Goodbye fat gem` 是另一半：当 gem 带原生代码，结构问题就变成**分发**问题——每个平台一个二进制、`precompiled` gem 的命名约定、`required_ruby_version` 与 `platform` 的组合爆炸。

<details markdown="1">
<summary>English</summary>

Marco Roth's two talks sit here rather than under "framework" because they are among the few that separate three layers: public API, internal implementation, and the contract with the host framework. ReActionView is "how to swap the rendering backend without changing ActionView"; Herb is "how the boundary is redrawn once the framework absorbs the gem". That is closer to real structure than any `gemspec` tutorial. Goodbye fat gem covers the other half: once a gem ships native code, structure becomes distribution — one binary per platform, precompiled gem naming, and the `required_ruby_version` × `platform` matrix.

</details>

## 四、应用结构：六场

| 年 | talk | 讲者 | 读它的理由 |
| --- | --- | --- | --- |
| 2024 | [The Myth of the Modular Monolith](https://youtu.be/olxoNDBp6Rg) | Eileen Uchitelle | 先破幻想：边界解决不了组织问题 |
| 2023 | [Modularizing Rails Monoliths One Bite at a Time](https://2023.rockymtnruby.dev/talks/modularizing-rails-monoliths-one-bite-at-a-time/) | Doximity | Packwerk 的增量迁移路径（地区会议，最可执行） |
| 2025 | [Scaling a Modular Rails Monolith at AngelList](https://youtu.be/U04Gt6l6mqs) | Alexander Stathis | 模块化之后怎么扩容 |
| 2025 | [Inside Gusto's Rails Biolith](https://youtu.be/5Bh4DVrJx3E) | Miguel Conde, Peter Compernolle | 不拆服务，靠约定与工具分层 |
| 2025 | [Inside Doximity's 15-Year Rails Monolith](https://youtu.be/fM9s_6b4VDU) | Ryan Stawarz, Austin Story | 十五年后哪些决定还在付利息 |
| 2024 | [Steering Rails apps out of technical debt](https://youtu.be/eT7hJz_GXGo) | Robby Russell | 技术债的治理节奏 |

这六场的正确读法是**先看 Eileen**：她会告诉你为什么"画好边界就等于模块化"是幻觉；然后再看 Doximity 的 Packwerk 路径（它是唯一给出"第一步先把什么放进 CI"的），最后用 AngelList / Gusto / Doximity 三种形态校准自己的预期。本站的 [模块化单体专栏](/learning/modular-monolith/)（11 篇）已经把 Packwerk 3.4 与 packs 生态写完，这六场可以作为"人怎么想"的补充。

<details markdown="1">
<summary>English</summary>

Read these in order: Eileen first (why "drawing boundaries equals modularisation" is an illusion), then Doximity's Packwerk path (the only one that says what to put in CI on day one), then AngelList / Gusto / Doximity to calibrate expectations against three real shapes. This site's modular-monolith column already covers Packwerk 3.4 and the packs ecosystem; these talks add how the humans decided.

</details>

## 五、流程与质量：五场

| 年 | talk | 讲者 | 一句话 |
| --- | --- | --- | --- |
| 2024 | [Frontiers of development productivity in Rails](https://youtu.be/G9xwfEOXnb0) | Rafael França | 框架层面对"开发效率"的判断与取舍 |
| 2025 | [Optimizing Rails Tests at Doctolib Scale](https://youtu.be/YMO3wpYoiKY) | Florent Beaurain | 大规模测试的耗时从哪里省 |
| 2026 | [Custom Rails Generators in RubyEvents](https://youtu.be/aornGet-EoI) | Rachael Wright Munn | 用生成器固化团队约定 |
| 2024 | [Inside the default Dockerfile](https://youtu.be/j80I0yyx0w4) | Rails 8 Unpacked | 构建产物与部署的最小公约数 |
| 2026 | Convention Over Hallucination: Harness Engineering | 见 `rubycentral.yml`（todo） | AI 协作下的工程约定 |

类型系统这条线不在上面（它属于 RubyKaigi/RubyConf 的另一组）：
[Introducing Sorbet Into Your Ruby Codebase](https://www.rubyevents.org/talks/introducing-sorbet-into-your-ruby-codebase) 与
[Inline RBS comments with Sorbet](https://www.rubyevents.org/talks/inline-rbs-comments-for-seamless-type-checking-with-sorbet)——两场讲的都是**渐进引入**，不是"全量迁移"。

<details markdown="1">
<summary>English</summary>

The typing line is separate (RubyKaigi/RubyConf territory): "Introducing Sorbet Into Your Ruby Codebase" and "Inline RBS comments with Sorbet" both argue for gradual adoption rather than a big-bang migration. Rafael and the Dockerfile talk are about what the framework itself optimises for; Doctolib is about where test time actually goes; the generators talk is about encoding team conventions in code.

</details>

## 六、按目标选片

| 你的目标 | 看这三场，按顺序 |
| --- | --- |
| 写并发布第一个 gem | Searls 2021 → `guides.rubygems.org/patterns` → Jenny Shen 2023 |
| 写带原生扩展的 gem | Goodbye fat gem 2025 → Road to Go gem 2025 → RubyKaigi 2026（Bundler） |
| 让 gem 进 Rails 默认件 | ReActionView → Herb（两场都是"边界怎么被重画"） |
| 拆一个长歪的单体 | Eileen 2024 → Doximity Packwerk 2023 → AngelList/Gusto/Doximity 2025 |
| 提升团队工程规范 | Rafael 2024 → Robby 2024 → Doctolib 测试 → Sorbet/RBS |

## 要做什么

| 场景 | 动作 |
| --- | --- |
| 想系统读 gem 结构 | 先 Searls（15 分钟）建立骨架，再读 RubyGems 官方 Patterns 与 `gemspec` 字段表 |
| 手上有一个要发布的 gem | 对照 Goodbye fat gem 检查 `platform` / 预编译 / `required_ruby_version` 三件事 |
| 正在拆单体 | 先看 Eileen 校准预期，再照 Doximity 的 CI 步骤做第一步，别先动目录 |
| 想把团队约定固化 | 看 RubyEvents 生成器那场，把"新建一个模块要改哪些文件"写成 generator |
| 想跟上游动向 | Jenny Shen 2026 + RubyKaigi 2026 Bundler + Aaron 2026，这三场决定两年内打包方式 |

<details markdown="1">
<summary>English</summary>

| Case | Action |
| --- | --- |
| Systematically learn gem structure | Start with Searls (15 min) for the skeleton, then RubyGems Patterns and the `gemspec` field list |
| You have a gem to publish | Audit `platform`, precompiled builds and `required_ruby_version` against Goodbye fat gem |
| You are splitting a monolith | Calibrate with Eileen first, then take Doximity's CI-first step — don't start with directories |
| Encode team conventions | Watch the RubyEvents generators talk; turn "files to touch for a new module" into a generator |
| Track upstream | Jenny Shen 2026 + RubyKaigi 2026 Bundler + Aaron 2026 — these decide packaging for the next two years |

</details>

## 登记情况

| 来源 | 已登记 | 本篇新增 |
| --- | --- | --- |
| `_data/rubycentral.yml` | RubyConf 2026 的 15 场 | 新增 [Searls 2021](https://www.youtube.com/watch?v=tOX_W1dyx7A)（`status: todo`） |
| `_data/external_talks.yml` | Bundler CHECKSUMS、私有 gem 凭据等 3 条 + Rake 专隰 3 条（Power Rake、hsbt 的 DSL 拆解与接手 rake） | 新增 [Goodbye fat gem 2025](https://rubykaigi.org/2025/presentations/ktou.html)、[Road to Go gem](https://rubykaigi.org/2025/presentations/sue445.html)（都带 slide 链接） |
| `_data/rails_talks.yml` | Rails World 2023–2026 + On Rails Podcast + RailsConf 存档 | 五场已改标 `topics: [..., gems]`：Jenny Shen 2023（`kaRhg3QDzFY`）、Jenny Shen 2026（`Z9XUvK8Sr5c`）、Aaron 2026（`pu403pB3Wh0`）、ReActionView（`su8CJeVRYps`）、Herb（`REtfdqtW3PY`） |

三张表分工：`rails_talks.yml` 由 `tools/rails_talks.rb sync` 从官方频道与 Confreaks 重建；`rubycentral.yml` 手工维护 RubyConf 与 RubyGems 公告；`external_talks.yml` 收**站外但和 Bundler/RubyGems 直接相关**的演讲（RubyKaigi 的 gem 类 talk 就落在这里），因为它不会被 sync 覆盖。站外条目同时带 `topic`（渲染用的中文短语）与 `topics`（slug 列表，取 `columns.yml` 里已有的主题名），所以站内和站外可以用同一个 `gems` 键聚合。模块化与类型那几场不在这三张表的范围内，本篇就是它们的索引。

<details markdown="1">
<summary>English</summary>

`rubycentral.yml` gains the Searls 2021 talk. `external_talks.yml` — the hand-maintained list that `sync` never rewrites — gains Goodbye fat gem 2025 and Road to Go gem (with their slide decks). Five talks already in `rails_talks.yml` now carry `topics: [..., gems]`: Jenny Shen 2023 and 2026, Aaron Patterson 2026, ReActionView and Herb. Entries in `external_talks.yml` carry both `topic` (Chinese label for rendering) and `topics` (slugs drawn from `columns.yml`), so on-site and off-site talks aggregate on the same `gems` key. The monolith and typing talks fall outside all three registries, so this post is their index.

</details>