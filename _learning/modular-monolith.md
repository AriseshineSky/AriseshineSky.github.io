---
title: 模块化单体（Modular Monolith）
icon: fas fa-cubes
blurb: 十一篇把「单体怎么模块化」讲成工程：概念谱系、Rails 的三种强制机制、Packwerk 3.4 与 packs 生态、边界与数据归属、组织治理、增量迁移、部署扩展，以及 Shopify / Gusto / 37signals 的复盘对照。每条结论可回查原文，没有出处的地方标为缺口。
order: 20
group: rails
---

「单体要不要拆微服务」是个问错了的问题。真正的选择有两个维度：**要不要模块化**、**要不要多个部署单元**。
Simon Brown 从 2013 年起就在讲这件事（GOTO 2018 的 *Modular Monoliths*、*Clean Architecture* 的 "The missing chapter"），
Shopify 用七年时间把它做成了工具链（Componentization → Packwerk → 2024 年的自我复盘），
Gusto 把「渐进式模块化」做成了 gem 生态，37signals 则从另一边提醒：分布式应该是最后手段。

这个专栏按「一个工程师从判断该不该做，到真的把边界立起来」的顺序重排这些材料。

对照版本：**Packwerk 3.4.0**（2026-11-30）、**packs 0.3.0 / packs-rails 0.1.1 / packwerk-extensions 0.4.0**、
**Rails 8.x**（Zeitwerk 语境）。所有网络资料访问日期 **2026-12-08**；工具版本以当天 `rubygems.org` 与 GitHub Release 为准。
Gusto 工程博客原文抓取返回 403，涉及处只引用可核对的转载摘要与其作者个人博客，已在正文标注。

三条硬约定：

1. **只有中文正文**（笔记目录不发布到站点，索引在本页）。
2. **每个数字都有出处**：要么给链接与日期，要么明确写「原文未给出」。
3. **素材里没有的不写**：不替作者补结论，也不把 2026 年的工具行为栽给 2020 年的文章。

## 分章笔记（仓库内）

源文件在站点仓库 [`monolith-notes/`](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/monolith-notes)：

1. [概念谱系：单体、模块化单体、微服务、分布式单体](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/monolith-notes/01-concepts.md) —
   四个词对应四个问题；Simon Brown 的 package by layer / feature / component；可操作的四条定义；什么时候不要做
2. [Rails 的三种机制：命名空间、Packwerk、Engines](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/monolith-notes/02-mechanisms.md) —
   每种机制到底能强制什么、不能强制什么；对比矩阵；`private_constant` 与 gem 为什么都不够
3. [Packwerk 3.4：它到底查什么，不查什么](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/monolith-notes/03-packwerk.md) —
   `package.yml` 全配置、`validate` 与 `check` 的门禁位置、todo 是破产声明、六个盲区、3.0→3.4 版本史
4. [packs 生态：Packwerk 之外的九块拼图](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/monolith-notes/04-ecosystem.md) —
   packs / packs-rails 的目录与 RSpec 集成、packwerk-extensions 四个 checker、Sorbet 让参数耦合可见、测试分片
5. [边界怎么切：包、依赖图、公开接口、数据归属](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/monolith-notes/05-boundaries.md) —
   按运行语义切包的反例、平台底座、公开接口不是工具的事、通信升级阶梯、一库 + 逻辑所有权
6. [Rails Engines 实战：它隔离了什么，没隔离什么](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/monolith-notes/06-engines.md) —
   `isolate_namespace` 的四件事、迁移安装、dummy app 与宿主测试、从 pack 升级成 engine 的判据
7. [组织与治理：让边界活过第一年](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/monolith-notes/07-governance.md) —
   Fogg 模型与一次失败的说服、strict 覆盖率、归属与全库杂务分发、四种失败模式、四个指标
8. [增量迁移：六步循环，以及「已经是模块化单体」之后](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/monolith-notes/08-migration.md) —
   每步都能安全停下、第一个缝怎么选、双向依赖、Packwerk 的 Mode 1 / Mode 2
9. [部署与扩展：单部署单元不等于单台机器](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/monolith-notes/09-deploy-scaling.md) —
   七层扩展顺序、Rails 8 solid trio 如何改变算术、Kamal 2、读副本与多库、CI 分片、真需要拆服务的信号
10. [案例复盘：Shopify、Gusto、Pennylane、37signals](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/monolith-notes/10-case-studies.md) —
    七年三次修正、两种 Packwerk 用法、中型团队路径、反向立场其实不冲突
11. [清单：决策、切分、门禁、排错、评审](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/monolith-notes/11-checklist.md) —
    五张可直接抄的表，以及上线后每季度该看的五个数

## 怎么读

- **在判断要不要做**：第 1 章 + 第 5 章「数据归属」+ 第 11 章 A 表。
- **准备动手**：第 2 章选机制 → 第 3 章配门禁 → 第 8 章按六步走。
- **已经在做但卡住**：第 7 章（治理与失败模式）→ 第 3 章盲区 → 第 5 章反模式。
- **被要求拆微服务**：第 9 章第 7 节 + 第 8 章第 5 节（Mode 1 → Mode 2）。

## 素材

| 类别 | 来源（访问日期 2026-12-08） |
| --- | --- |
| 概念 | [Simon Brown: Modular monolith](https://simonbrown.je/modular-monolith/) · [The Majestic Monolith](https://signalvnoise.com/svn3/the-majestic-monolith/) · [How to recover from microservices](https://world.hey.com/dhh/how-to-recover-from-microservices-ce3803cc) |
| Shopify | [Deconstructing the Monolith](https://shopify.engineering/deconstructing-monolith-designing-software-maximizes-developer-productivity) · [Enforcing Modularity in Rails Apps with Packwerk](https://shopify.engineering/enforcing-modularity-rails-apps-packwerk) · [Under Deconstruction](https://shopify.engineering/shopify-monolith) · [A Packwerk Retrospective](https://railsatscale.com/2024-01-26-a-packwerk-retrospective/) |
| 工具 | [packwerk USAGE @ v3.4.0](https://github.com/Shopify/packwerk/blob/v3.4.0/USAGE.md) · [packwerk-extensions](https://github.com/rubyatscale/packwerk-extensions) · [packs](https://github.com/rubyatscale/packs) · [packs-rails](https://github.com/rubyatscale/packs-rails) |
| Rails | [Engines](https://guides.rubyonrails.org/engines.html) · [Multiple Databases](https://guides.rubyonrails.org/active_record_multiple_databases.html) · [solid_queue](https://github.com/rails/solid_queue) |
| 实践 | [David Silva: The Modular Monolith in Rails](https://davidslv.uk/modular-monolith-rails/) · [what Packwerk will not fix](https://blog.oxyconit.com/modular-monolith-rails-what-packwerk-will-not-fix/) · [Two incompatible (?) ways of using packwerk](https://stephanhagemann.com/posts/2025-08-23-07-15-10-packwerk-two-modes/) · [Kamal 2.0](https://dev.37signals.com/kamal-2/) |
| 37signals（分不分的反方立场） | [Vanilla Rails is plenty](https://dev.37signals.com/vanilla-rails-is-plenty/) · [A vanilla Rails stack is plenty](https://dev.37signals.com/a-vanilla-rails-stack-is-plenty/) · [Code I like 系列](https://dev.37signals.com/series/code-i-like/) —— 代码组织的主张写在博客里，没有对应演讲 |
| GitLab | [Rails Monolith Decomposition（handbook 设计文档）](https://handbook.gitlab.com/handbook/engineering/architecture/design-documents/modular_monolith/) · [拆分成组件的历史 epic #11624](https://gitlab.com/groups/gitlab-org/-/work_items/11624) |

## 演讲（站外，人工维护）

清单在 `_data/architecture_talks.yml`，不会被 `rails_talks.rb sync` 覆盖。这里只收「结构怎么定、边界怎么活过第一年」的演讲；
Rails World 里同主题的两场已经在 [Rails 官方演讲](/learning/rails-talks/) 读过：
Eileen Uchitelle 的 *The Myth of the Modular Monolith*（2024）、Brian Scanlan 的 *Monolith-ifying perfectly good microservices*（2023）。

{% assign arch = site.data.architecture_talks | sort: "date" | reverse %}
| 年 | 场合 | 代码库 | 讲者 | 标题 | 手法 | 可借鉴的点 | 链接 |
| --- | --- | --- | --- | --- | --- | --- | --- |
{% for t in arch %}| {{ t.year }} | {{ t.conference }} | {{ t.project }} | {{ t.speakers | join: ", " }} | {% if t.post %}[{{ t.title }}]({{ t.post | relative_url }}){% else %}{{ t.title }}{% endif %} | {{ t.practice }} | {{ t.takeaway }} | {% if t.video %}[视频]({{ t.video }}){% if t.slides %} · {% endif %}{% endif %}{% if t.slides %}[slides]({{ t.slides }}){% endif %} |
{% endfor %}

<details markdown="1">
<summary>English · Talks on boundaries and long-lived Rails monoliths</summary>

Eight off-channel talks on how structure is chosen and how boundaries are actually drawn and enforced: DHH on
Basecamp's document-first architecture (RailsConf 2013), GitHub's permanent Ruby architecture team (EuRuKo
2019), Sorbet type signatures as cross-module contracts (Stripe, RubyConf 2019), microservice patterns applied
inside a monolith (RailsConf 2023), a resource registry for a codebase with hundreds of contributors
(Barcelona.rb 2024), decoupling business logic from the framework at 4M lines / 600 engineers (Cisco Meraki,
RailsConf 2025), Hanami's slices as framework-level boundaries (Rocky Mountain Ruby 2025), and where Packwerk
stops being useful (Gusto, SF Ruby Conf 2025). The registry is `_data/architecture_talks.yml`; the two Rails
World talks on the same theme already live in `rails_talks.yml`. Note that DHH's group has **no talk on code
organisation or "clean code"** — their position ("vanilla Rails is plenty", no service objects) lives in the
37signals dev blog, which the material table above links.

</details>

## 相关专栏

- [一线工程博客精读](/learning/engineering-blogs/) —— 本站 Shopify Pods 架构精读（分库之后怎么让故障只影响一小部分商家）
- [GitLab 架构与 DDD 笔记](/learning/gitlab/) —— 另一条路线：六边形、洋葱、事件驱动在真实产品里的落地
- [Rails 源码笔记](/learning/rails-railties/) —— engine 与 railtie 在框架里到底是什么关系

## 已知缺口

- Shopify 2024 年后没有公开组件数量、Packwerk 覆盖率、模块化对交付速度的量化影响。
- Gusto 的包数量、迁移耗时、服务提取成果没有公开数字，且其博客原文抓取返回 403。
- GitLab 的模块化没有对应的会议演讲：公开材料只有 handbook 的设计文档与拆分 epic，所以上面「演讲」表里没有 GitLab 条目；
  它贡献的是另一种参照（六边形、EventStore、组件清单），细节在 [GitLab 架构笔记](/learning/gitlab/)。
- 「包切多大」「几个包合适」没有任何来源给出阈值；本专栏给的是判据，不是数字。