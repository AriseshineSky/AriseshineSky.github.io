# 模块化单体（Modular Monolith）笔记

以 Rails 为主线，把「单体应用怎么模块化」写成可执行的工程笔记：**概念边界 → 三种强制机制 → Packwerk 工具链 → 包怎么切 → 数据归谁 → 组织怎么维持 → 增量迁移 → 部署与扩展 → 案例复盘**。

对照版本与资料访问日期见每章开头；所有结论都标注来源，原文没写的写成「缺口」，不替作者补。

站点导航页：[/learning/modular-monolith/](https://kakeyaconjecture.top/learning/modular-monolith/)。

## 目录

| 章节 | 主题 | 一句话 |
|------|------|--------|
| [01-concepts.md](01-concepts.md) | 概念谱系 | 单体 / 模块化单体 / 微服务 / 分布式单体是四个不同问题，别混着谈 |
| [02-mechanisms.md](02-mechanisms.md) | Rails 的三种机制 | 命名空间、Packwerk packs、Rails Engines：强制度依次升高，能挡住的东西各不相同 |
| [03-packwerk.md](03-packwerk.md) | Packwerk 3.4 | 核心只查「静态常量引用」；隐私检查已迁出到扩展；todo 是破产声明不是解决方案 |
| [04-ecosystem.md](04-ecosystem.md) | packs 生态 | packs / packs-rails / packwerk-extensions / Sorbet / CI 与测试分片 |
| [05-boundaries.md](05-boundaries.md) | 边界怎么切 | 按运行语义而非命名；依赖图要有平台底座；数据做到「一库 + 逻辑所有权」 |
| [06-engines.md](06-engines.md) | Rails Engines 实战 | `isolate_namespace` 真正隔离了什么、目录与迁移怎么摆、什么时候该升级成 engine |
| [07-governance.md](07-governance.md) | 组织与治理 | strict 模式才是规则；todo 燃尽、归属、CI 门禁、四种典型失败模式 |
| [08-migration.md](08-migration.md) | 增量迁移 | 六步循环、第一个 seam 怎么选、双向依赖怎么办、什么时候从「模块化」转向「提取服务」 |
| [09-deploy-scaling.md](09-deploy-scaling.md) | 部署与扩展 | 单部署单元怎么扩展：进程、读副本、分片；Rails 8 solid trio 与 Kamal 2 抬高了拆服务门槛 |
| [10-case-studies.md](10-case-studies.md) | 案例复盘 | Shopify 时间线、Gusto 的两种 Packwerk 用法、Pennylane、37signals 的反向观点 |
| [11-checklist.md](11-checklist.md) | 清单 | 决策、切分、门禁、排错、评审五张表 |

## 怎么读

- **只想判断要不要做**：01 → 05 的「数据归属」→ 11 的决策表。
- **准备动手**：02 → 03 → 08 → 11。
- **已经在做，卡住了**：07（治理与失败模式）→ 03 的盲区 → 05 的反模式。
- **被要求拆微服务**：09 的「真需要拆服务的信号」+ 08 的 mode 1 → mode 2。

## 素材与日期

访问日期统一为 **2026-12-08**。工具版本以当天 `rubygems.org` / GitHub Release 为准。

| 类别 | 来源 |
| --- | --- |
| 概念 | [Simon Brown: Modular monolith](https://simonbrown.je/modular-monolith/) · [The Majestic Monolith](https://signalvnoise.com/svn3/the-majestic-monolith/)（2016-02-29） · [How to recover from microservices](https://world.hey.com/dhh/how-to-recover-from-microservices-ce3803cc)（2023-05-05） |
| Shopify | [Deconstructing the Monolith](https://shopify.engineering/deconstructing-monolith-designing-software-maximizes-developer-productivity)（2019-02-21） · [Enforcing Modularity in Rails Apps with Packwerk](https://shopify.engineering/enforcing-modularity-rails-apps-packwerk)（2020-09） · [Under Deconstruction](https://shopify.engineering/shopify-monolith)（2020-09-16） · [A Packwerk Retrospective](https://shopify.engineering/a-packwerk-retrospective)（2024-02，原文 [railsatscale.com](https://railsatscale.com/2024-01-26-a-packwerk-retrospective/)） |
| 工具文档 | [packwerk USAGE @ v3.4.0](https://github.com/Shopify/packwerk/blob/v3.4.0/USAGE.md) · [packwerk-extensions](https://github.com/rubyatscale/packwerk-extensions) · [packs](https://github.com/rubyatscale/packs) · [packs-rails](https://github.com/rubyatscale/packs-rails) |
| Rails | [Getting Started with Engines](https://guides.rubyonrails.org/engines.html) · [Multiple Databases with Active Record](https://guides.rubyonrails.org/active_record_multiple_databases.html) · [solid_queue](https://github.com/rails/solid_queue) · [solid_cache](https://github.com/rails/solid_cache) |
| 实践 | [The Modular Monolith in Rails（David Silva，2026-06 更新）](https://davidslv.uk/modular-monolith-rails/) · [Modular monolith in Rails: what Packwerk will not fix（2026-08-31）](https://blog.oxyconit.com/modular-monolith-rails-what-packwerk-will-not-fix/) · [Two incompatible (?) ways of using packwerk（2025-08-23）](https://stephanhagemann.com/posts/2025-08-23-07-15-10-packwerk-two-modes/) |
| 单向参考 | Gusto 工程博客原文按 Medium 返回 403，本笔记只引用可核对的转载摘要与 Stephan Hagemann 个人博客，涉及处已标注 |

## 已知缺口

- Shopify 2024 年之后没有公开组件数量、Packwerk 覆盖率的新数字；本笔记只用到 2020 年明确给出的 2.8M 行 Ruby / 50 万 commit / 约 1/3 组件启用 Packwerk。
- Gusto 的迁移耗时、包数量、违规燃尽曲线没有公开可核对的数字。
- 「包切多大」「几个包合适」没有任何来源给出阈值，业界给的都是启发式判据，本笔记照实标注为主观经验。