# 10 · 案例复盘：Shopify、Gusto、Pennylane、37signals

> 资料访问日期 **2026-12-08**。所有时间点与数字均来自对应文章；没有公开数字的地方标为缺口。

## 1. Shopify：七年，三次修正

| 时间 | 事件 | 关键内容 |
| --- | --- | --- |
| 2015 | 无法再买更大的数据库服务器 | 被迫分库（后续演化成 pods 架构） |
| 2016 | 单体痛感到顶 | 改一处触发无关测试雪崩；新人要理解订单、支付才能改 shipping；CI 慢且脆 |
| 2017 初 | 立项 | 项目名 "Break-Core-Up-Into-Multiple-Pieces"，后叫 **Componentization** |
| 2019-02 | 公开第一版 | [Deconstructing the Monolith](https://shopify.engineering/deconstructing-monolith-designing-software-maximizes-developer-productivity)：从「按技术概念分目录」改为「按业务概念分目录」 |
| 2020-09 | Packwerk 开源 | 边界 = **依赖** + **隐私**；评估并否决了 `private_constant`、gem、测试、Modulation |
| 2020-09 | 阶段总结 | [Under Deconstruction](https://shopify.engineering/shopify-monolith)：2.8M 行 Ruby、50 万 commit、约 **1/3 组件**启用 Packwerk 约束 |
| 2023-03 | Packwerk 3.0 | **移除隐私检查**（迁至 packwerk-extensions） |
| 2024-02 | 公开复盘 | [A Packwerk Retrospective](https://railsatscale.com/2024-01-26-a-packwerk-retrospective/)：包怎么切、工具看不见什么、隐私为什么失败 |
| 2026-11 | Packwerk 3.4.0 | ERB 解析换 Herb；仍在维护 |

**三次修正值得记住：**

1. **第一次修正：组织方式。** 从 `app/{models,views,controllers}` 改成 `components/<domain>/`。收益是「找代码」和「找懂这块的人」变容易。
2. **第二次修正：从「约定」到「强制」。** 组件化之后跨组件调用依旧随便发生 —— 原文的比喻是「开放式客厅摆家具暗示边界，但你需要墙」。于是有了 Packwerk。
3. **第三次修正：撤掉隐私检查。** 他们自己承认 `app/public` 破坏了 Rails 目录约定，并且把工具变成了 API 设计工具，注意力从「依赖图对不对」转移到「接口设计好不好」。

**收益的实证（2020 年原文）：** 异常可以按组件自动分派；每个组件明确属于一个团队，于是 Rails 升级这种全库杂务可以分发着做（Shopify 主站跑在未发布的 Rails 版本上，靠的正是这种归属）。

## 2. Gusto：把「渐进式模块化」做成了工具生态

Gusto 是 `rubyatscale` 生态的主要贡献者（`packs`、`packs-rails`、`packs-specification`、`rubocop-packs`、`code_ownership`、`pack_stats`），也是 Stephan Hagemann 两本书（*Component-based Rails Applications*、*Gradual Modularization for Ruby and Rails*）的实践来源。

三个阶段（据可核对的公开材料）：

1. **渐进式模块化**：先用 packs 把巨应用切成可独立读写的包，接受合理依赖，逐步消除违规（= 第 08 章的 Mode 1）。
2. **工具化**：把「包」的元数据、归属、指标、lint 全部变成 gem，让采纳可以逐步进行（2023-03 的 how-to 指南强调「先在两三个最有信心的包上开 `enforce_dependencies`」）。
3. **转向提取服务**（2024–2025）：Stephan 2025-08 的博客明确写「在公司里我们把重点从*模块化单体*转到了*提取真正的服务*」，由此总结出 Mode 2（空依赖 + 空公开 API + 清零违规 → 替换成 gRPC/REST/消息）。

**缺口：** Gusto 的包数量、迁移耗时、违规燃尽曲线没有公开数字；其工程博客原文对本笔记的抓取返回 403，本节内容来自 packwerk-extensions / packs README 的引用与 Stephan 个人博客，未逐篇核对原文。

## 3. Pennylane：中型团队的典型路径

[Scaling our Ruby on Rails monolith using Packwerk（2023-08）](https://medium.com/pennylane-engineering/scaling-our-ruby-on-rails-monolith-using-packwerk-part-1-b787aaa218ff) 记录的路径几乎是第 08 章六步循环的教科书版本：发现 Packwerk → 配合 Gusto 的 `packs-rails` 把大应用拆成若干「小 Rails 应用式」的包 → 逐步开强制。

它的价值在于说明这套工具**不只适用于 Shopify 规模的库**：一个几百人以内、几十万行的 Rails 应用同样可以从中受益。

## 4. 37signals：反向立场，但结论并不冲突

DHH 2016 年的 *The Majestic Monolith* 与 2023 年的 *How to recover from microservices* 主张：

- 分布式是**最后手段**，不是默认；
- 大部分 Web 应用的组织规模，用不上「服务化带来的并行度」；
- 单体的真正对手不是微服务，而是**大泥球**。

这与模块化单体并不矛盾：**两者都反对「为了耦合问题去付分布式成本」，区别只在于是否愿意为边界付工具成本。** 37signals 的选择是「好工程师 + 少抽象 + 强约定」，Shopify 的选择是「工具强制 + 归属」。选择取决于规模：几百个开发者每天往同一个库里提交时，约定撑不住。

他们在部署侧的实践（Kamal 2、ONCE 单机应用服务器）从另一个方向支持同一个结论：**单部署单元 + 好工程**在商业上是可持续的。

Simon Brown 2018 年在 GOTO 的 *Modular Monoliths* 里其实早就给了统一的说法：**modularity 与 deployment units 是两个维度，可以分开选择**。Shopify 选了「高模块化 + 单部署单元」，37signals 选了「中模块化 + 单部署单元」，微服务是「高模块化 + 多部署单元」。三者都是合理组合，错的是「低模块化 + 多部署单元」= 分布式单体。

## 5. 五条可迁移结论

1. **模块化的第一步是目录重组，第二步必须是工具强制。** 只做第一步的项目，两年后目录会重新长回大泥球。
2. **工具只管一个维度时，别指望它管第二个。** Packwerk 管依赖图，不管接口设计；Sorbet 管类型，不管架构；engine 管结构，不管可见性。
3. **包要按「运行时会一起变」切，不按名字切**（shop billing settings 的反例）。
4. **归属比边界更基础。** 没有 owner 的包，todo 永远不会燃尽。
5. **拆服务是最后一个选项，且要有独立理由**（伸缩曲线、故障域、运行时、合规、发布节奏），不是「代码难改」的解法。

## 6. 本章缺口

- Shopify 2024 年之后的组件数量、Packwerk 覆盖率、模块化对交付速度的量化影响均未公开。
- Gusto 的服务提取成果（提取了几个、收益如何）没有公开复盘。
- Pennylane 的后续（Part 2 之后是否继续推进严格模式）本笔记未核实。
- 37signals 的「少抽象」路线缺少可量化的对照，属于立场而非实验。