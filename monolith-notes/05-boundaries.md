# 05 · 边界怎么切：包、依赖图、公开接口、数据归属

> 主要来源：[Shopify 复盘](https://railsatscale.com/2024-01-26-a-packwerk-retrospective/)（2024-01）、[David Silva](https://davidslv.uk/modular-monolith-rails/)（2026-06 更新）、[oxyconit 实测](https://blog.oxyconit.com/modular-monolith-rails-what-packwerk-will-not-fix/)（2026-08-31）。资料访问日期 **2026-12-08**。

工具决定「违规会不会被挡」，切分决定「模块化有没有意义」。四件事按顺序决定成败。

## 1. 切分单位：按运行时会一起变的东西切

Shopify 的教训是反直觉的，值得完整复述：

> 一个持有「shop 账单设置」的模型（里面有「这个 shop 是不是欺诈」字段）因为名字里带 billing，被放进了 billing 包。错。识别欺诈是处理**任何** shop 请求的必要条件，不只是账单请求。修法：无视名字语义，把它移到依赖图最底部，任何 controller 都能用。

复盘的原话更狠：**开发者倾向于按语义线索分包，而这些线索在很多时候与代码实际如何运行毫无关系。**

所以判据应该是这三个问题，而不是目录名好不好听：

1. **它会和谁一起变？**（变更耦合）
2. **谁在运行时必须有它？**（这是它该在依赖图的哪一层）
3. **如果把它抽走，哪些调用会立刻断？**（真实入边，不是想象中的入边）

Simon Brown 的「package by component」在这里提供了纪律：一个组件把 web + controller + service + persistence 收在一起，对外只暴露门面。它逼你回答「这个组件的边界在哪」，而不是「这个 model 放哪个目录」。

## 2. 依赖图：一定要有「底座」

任何真实系统都有若干「人人都要用」的东西：`ApplicationRecord`、`ApplicationController`、通用 concern、当前租户/身份、审计与日志。

在 Packwerk 里它们是**根包**（`"."`），必须写进每个包的 `dependencies`：

```yaml
enforce_dependencies: true
dependencies:
  - "."
  - components/platform
```

忘了写 `"."` 的后果很具体：第一次 `check` 会在每一个包、每一个模型上报违规，噪音直接把人劝退（[oxyconit](https://blog.oxyconit.com/modular-monolith-rails-what-packwerk-will-not-fix/) 复现了这个现场）。

更常见的分层是三段：

```
components/platform     ← 全公司基础设施：身份、审计、事件总线、货币/时区
components/<domain>     ← 业务域：billing、orders、shipping、inventory
components/<integration>← 外部集成：支付网关、物流商、税务
```

`platform` 只能是**灌木**：它不能引用任何业务包，否则依赖图立刻成环，`bin/packwerk validate` 会拒绝。

## 3. 公开接口：接口设计不是 Packwerk 的活儿

这是 Shopify 复盘里最锋利的一条自省：

> 隐私检查把 Packwerk 变成了一个 **API 设计工具**。开发者开始围绕「我的公开 API 该怎么设计」打转，而不是「我的依赖图对不对」。为了公开 API，`app/public` 下面又长出了 `controllers/`、`jobs/`，绕过了 Rails 的目录约定；结果是一堆没人维护、本来也不该公开的「公开代码」。

他们最终选择删掉核心里的隐私检查，只留依赖检查。这不是说「公开接口不重要」，而是**工具该管图，接口该管设计**。

实践上更耐用的三条：

1. **入口放在包的主命名空间下**：`Billing.charge(...)`、`Billing.settled_balance_for(account)`。调用方永远只认这一层，内部类名随便改。
2. **公开面越小越好**：先什么都不公开，等第二个调用方出现再决定公开什么（和「抽公共方法」的时机判断一样）。
3. **依赖方向与接口设计分开审**：CI 管前者（Packwerk），PR 评审管后者（人类）。指望一条 lint 同时干两件事，最后两件都松。

## 4. 通信升级阶梯：先方法调用，别一上来就事件

模块之间怎么说话，有个成本递增的顺序（David Silva 2026 版把这条讲得最清楚）：

| 层级 | 手段 | 什么时候升到这一层 |
| --- | --- | --- |
| 1 | **直接方法调用**（走公开入口） | 默认。进程内、同步、可调试、能回滚 |
| 2 | **领域事件**（进程内发布/订阅或 ActiveSupport::Notifications） | 出现**第二个真实订阅者**，且发布方不该知道它 |
| 3 | **异步 / outbox**（后台作业 + 事务性出箱表） | 有真实的持久性要求：charge 已提交、进程崩了，后续工作**必须**发生 |

错误是把顺序倒过来：一上来就上事件总线、outbox、最终一致，然后为了调试再补一堆可观测性。Rails 8 的现实是第 3 层的成本已经很低（Solid Queue 就是一张数据库表），但**成本低不等于该先用**。

## 5. 数据归属：一库 + 逻辑所有权

代码边界再漂亮，如果每个模块都能直接查每张表，模块化就是装饰。规则一句话：**每个模块拥有自己的表，别的模块不许直接碰。**

David Silva 给的 2026 年「合理默认」很值得抄：

- **不是**「一个模块一个库」，**也不是**「一个模块一个 PostgreSQL schema」；
- 而是**一个库 + 逻辑所有权**：billing 拥有 `billing_*` 表，外部只能通过 `Billing` 的公开接口拿数据；
- **模块内**的外键鼓励，**跨模块**的外键是坏味道——它在数据库层把两个模块焊死，未来提取服务时会变成最痛的一步；
- 只有出现真实的独立伸缩/隔离需求时，才动 `connects_to` 多库（Rails 官方 [Multiple Databases](https://guides.rubyonrails.org/active_record_multiple_databases.html)）。

```ruby
# 坏：onboarding 直接跨边界查 billing 的表
account.billing_ledger_entries.where(status: :settled)

# 好：onboarding 向 billing 提问
Billing.settled_balance_for(account)
```

注：到「多库」这一步时，你已经走完了提取服务 80% 的路——这也是为什么多数团队应该停在「一库 + 逻辑所有权」。

## 6. 反模式清单

| 反模式 | 症状 | 后果 |
| --- | --- | --- |
| 按名词分包 | 「billing 的东西」全进 billing 包，哪怕运行时人人要用 | 依赖图与真实耦合脱节，收尾变不可能 |
| 平台包引用业务包 | `platform` 里出现 `Billing::…` | 图成环，`validate` 失败；或被迫拆环造假 |
| 只搬文件不加约束 | 目录变成 `packages/`，`package.yml` 没开 `enforce_dependencies` | 零收益，只是更难找文件 |
| 隐私当接口设计 | 争论 `app/public` 里放什么，而不是依赖方向 | 一份没人维护的「公开 API」 + 真正的耦合仍在 |
| 跨模块外键 | `orders.shop_id` 之外还挂 `orders.billing_ledger_id` | 数据库层焊死，提取时必须做数据迁移 |
| 用边界代替人 | 没有 owner、没有 review、没有测试，先上工具 | 假信心；一年后 todo 文件比业务代码还长 |

## 7. 本章缺口

- 「一个包多大合适」没有来源给数字。可用的软判据只有：一个包应该能被 1–2 个人完整理解；跨包改动应该集中在少数几个包之间。
- Shopify 没有公开自己的包数量与依赖图规模（2020 年那篇只说「约三分之一的组件启用了 Packwerk 约束」）。
- 「跨模块事件」在 Rails 里的标准实现没有共识（ActiveSupport::Notifications、Rails Event Store、dry-events 各有取舍），本笔记不给推荐。