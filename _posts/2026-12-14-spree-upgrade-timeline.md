---
title: "Spree 的十年三段：4.x 维护、5.x 交出前端、6.0 重写 core"
date: 2026-12-14 08:05:00 -0600
categories: [spree, upgrades]
tags: [spree, rails, ecommerce, upgrade, changelog, api, roadmap]
description: >-
  一个还在维护的 Rails 电商引擎，五年里做了三种完全不同的变化：4.x 只是跟着 Rails 升级；5.0 把 storefront 和 admin
  移出 core，前端变成独立包；6.0 干脆重写 core。本文按版本给出时间线、每段变化的性质，以及"什么时候该升到哪一版"的判断。
---

> 素材：Spree 官方 Changelog 与 release 说明（`spree/spree`，tag `v4.0.0`–`v6.1.0`）、[升级到 5.0 的官方指南](https://spreecommerce.org/docs/v5/developer/upgrades/4.10-to-5.0)、[升级总览](https://spreecommerce.org/docs/developer/upgrades)。
> 版本日期取自 git tag 的提交时间；模型层细节见[第二篇](/posts/spree-6-model-rewrite/)，API 见[第三篇](/posts/spree-api-v2-to-v3/)。

先把结论给出：**5.0 动的是前端，6.0 动的是模型和 API**。中间那几个 5.x 版本看起来功能很多（礼品卡、Metafields、价目表、Webhook），
但对已有项目的代码结构冲击远小于这两个断点——因为它们都是加东西，不是重新切分领域。

## TL;DR

- 三段：**4.0–4.10**（2019-10 → 2024-09）维护期；**5.0–5.6**（2025-04 → 2026-07）拆前端 + 补能力；**6.0–6.1**（2026-10 → 2026-12）重写 core。
- 5.0 的硬门槛：**Rails ≥ 7.2、Ruby ≥ 3.2**，旧 `spree_frontend` / `spree_backend` gem 移除，**旧 Admin 定制全部作废**，`spree_auth_devise` 弃用（改为自己接 Devise）。
- 5.4 起 API 换成 **v3**，前端从 core 里的 ERB 变成独立仓库的 **Next.js Storefront**；这也是"前端完了、后端还稳"的那一版。
- 5.6 开始降运维成本：**去掉 Redis 与独立 worker 的硬依赖**（默认用同一个数据库跑后台任务），镜像比 5.5 小 40%。
- 6.0 是一次 core 重写：marketplace（seller/佣金/结算）、B2B（company/catalog/采购单）、库存与采购、配送与发货、退货换货索赔、报表、数据隐私、Agent Skills + Admin MCP。
- 6.1 转向"单店经营闭环"：发票/收据/贷项通知、**已下订单可编辑 + 订单 timeline**、礼品卡能当商品卖、Custom Fields 开放给顾客填写。

<details markdown="1">
<summary>English</summary>

Bottom line up front: **5.0 changed the frontend; 6.0 changed the model layer and the API.** The 5.x minors in between look feature-heavy (gift cards, metafields, price lists, webhooks) but they *add* concepts rather than re-cut the domain, so their impact on existing code is far smaller than those two breakpoints.

- Three phases: **4.0–4.10** (2019-10 → 2024-09) maintenance; **5.0–5.6** (2025-04 → 2026-07) frontend extraction plus capability; **6.0–6.1** (2026-10 → 2026-12) core rewrite.
- 5.0's hard floor: **Rails ≥ 7.2, Ruby ≥ 3.2**, the old `spree_frontend`/`spree_backend` gems removed, **all old admin customisations void**, `spree_auth_devise` dropped (you wire Devise yourself).
- From 5.4 the API is **v3**, and the storefront is a separate **Next.js** repo instead of ERB inside core — that is the release where "the frontend is done, the backend is still stable".
- 5.6 starts cutting operational cost: **no hard Redis or dedicated-worker dependency** (background jobs use the same database by default), Docker image 40% smaller than 5.5.
- 6.0 rewrites core: marketplace (seller/commission/payout), B2B (company/catalog/purchase orders), inventory and purchasing, delivery and fulfilment, returns/exchanges/claims, reporting, data privacy, Agent Skills plus an Admin MCP server.
- 6.1 turns toward running one store end to end: invoices/receipts/credit notes, **editable placed orders with an order timeline**, gift cards sold as products, custom fields open to shoppers.

</details>

## 一、时间线

| 版本 | 日期 | 主题 |
| --- | --- | --- |
| 4.0 – 4.10 | 2019-10-06 → 2024-09-06 | 维护期，跟着 Rails 5.2 → 7.1 走 |
| 5.0 | 2025-04-03 | 拆前端：新 Admin、Rails 7.2、弃 `spree_auth_devise` |
| 5.1 | 2025-07-03 | 原生礼品卡、后台员工管理与邀请 |
| 5.2 | 2025-11-27 | Metafields、CSV 导入、店铺政策、Newsletter |
| 5.3 | 2026-01-26 | Pricing Engine（价目表）、Events & Subscribers、Webhooks、Customer Groups |
| 5.4 | 2026-04-08 | API v3、Next.js Storefront |
| 5.5 | 2026-06-18 | 5.x 中段的稳定性与后台能力 |
| 5.6 | 2026-07-23 | B2B gated storefront、Admin 多语言/RTL、预购、去 Redis 硬依赖 |
| 6.0 | 2026-10-27 | core 重写 |
| 6.1 | 2026-12-12 | 发票/贷项、订单可编辑 + timeline、礼品卡商品化、顾客可填字段 |

节奏本身值得注意：4.x 的 11 个 minor 摊在约五年里（平均五个月一个），5.x 的 7 个摊在十六个月里（平均两三个月一个），
6.x 又回到半年一个。**发布节奏变快的那一段，恰好是前端刚从 core 里拆出去的阶段**——不是巧合：前端拆走后，后端可以独立发版。

<details markdown="1">
<summary>English</summary>

The cadence is informative: 11 minors spread over roughly five years in 4.x (one every five months or so), seven minors in sixteen months in 5.x (one every two to three months), then back to roughly one every six months in 6.x. The speed-up lines up exactly with the frontend moving out of core — not a coincidence: once the frontend ships separately, the backend can release on its own.

</details>

## 二、5.0：把前端交出去

官方升级指南把 5.0 的破坏性变化列成四条，每条都指向同一个动作——**Spree 不再拥有你的界面**：

1. **不再支持 Rails < 7.2**（Ruby 至少 3.2）；
2. **弃用 `spree_auth_devise`**：认证改成你自己接 Devise，通过 generator 把 `Spree::User` 连起来，登录/注册的控制器由 storefront generator 生成；
3. **全新 Admin Dashboard**：官方原话是旧定制"unfortunately won't work"——不是改几个 partial，而是换了一个应用；
4. **原生 Stripe 扩展**。

升级步骤也说明这件事的重量：第一步是"移除旧的 frontend/backend gem"，然后是更新主 gem、跑缺失的迁移、装新 gem 并跑 generator。
换句话说，**升级 5.0 的工量主要花在前端，不在模型**。

<details markdown="1">
<summary>English</summary>

The official upgrade guide lists four breaking changes, and all four point at one move — **Spree no longer owns your UI**: Rails < 7.2 unsupported (Ruby ≥ 3.2); `spree_auth_devise` dropped (you wire Devise yourself, connecting `Spree::User` via a generator, with login/registration controllers generated for the storefront); a completely new Admin Dashboard whose old customisations, in their words, "unfortunately won't work"; and a native Stripe extension.

The upgrade steps say the same thing: step one is removing the old frontend/backend gems, then updating the main gem, running missing migrations, and adding new gems plus generators. In other words, **most of the 5.0 work is frontend work**.

</details>

## 三、5.1–5.4：往后台补能力

这一段是加东西，但加起来之后后端的"表面积"变了：

| 版本 | 加的东西 | 对模型的影响 |
| --- | --- | --- |
| 5.1 | 原生礼品卡、后台员工管理与邀请 | 新增 `GiftCard` / `GiftCardBatch`；后台账号从"用户加角色"变成独立概念 |
| 5.2 | Metafields、CSV 导入、店铺政策、Newsletter | 商品/变体等实体获得可定义的元字段；导入有 `Import` 系列模型 |
| 5.3 | Pricing Engine、Events & Subscribers、Webhooks、Customer Groups | `PriceList` / `PriceRule` 让价格从"变体上一列"变成可叠加的规则；`Event` / `WebhookEndpoint` 成为基础设施 |
| 5.4 | **API v3**、Next.js Storefront | 序列化与路由整体换代，前端彻底独立 |

其中 5.3 的价目表是最容易被低估的一条：B2B/批发/阶梯价这类需求以前要靠扩展改 `Spree::Price` 的取数逻辑，
5.3 之后是**引擎自己的一等概念**——这也是 6.0 能直接上 B2B catalog 的前提。

<details markdown="1">
<summary>English</summary>

This stretch adds rather than re-cuts, but the surface area changes: 5.1 brings native gift cards plus admin staff management and invitations (`GiftCard`/`GiftCardBatch`, and admin accounts stop being "a user with a role"); 5.2 brings metafields, CSV import, store policies and newsletter subscribers; **5.3** brings the pricing engine (`PriceList`/`PriceRule`), events and subscribers, webhooks and customer groups; **5.4** brings API v3 and the Next.js storefront.

The price lists are the underrated one: B2B, wholesale and volume pricing used to require patching how `Spree::Price` resolves, and after 5.3 they are a first-class concept — which is exactly what makes 6.0's B2B catalogs possible.

</details>

## 四、5.5–5.6：开始降运维成本

5.6 的发布说明里，和 Rails 运维最相关的不是功能，是这一句：**去掉 Redis 与独立 worker 的硬依赖**，后台任务默认用同一个数据库，镜像比 5.5 小 40%。

这背后是 Rails 8 的 Solid Queue 路线，落到你的项目上是两个具体变化：

- 新项目的最小部署从"web + worker + Redis"变成"一个 Rails 容器 + 数据库"；
- 高流量场景仍然建议独立 worker——**官方没有说不需要 worker，说的是不再是默认要求**。

同一版还有 B2B gated storefront（渠道要求登录/注册才能看价）、变体级预购、Admin 界面 50+ 语言与 RTL。

<details markdown="1">
<summary>English</summary>

The most operationally relevant line in the 5.6 notes isn't a feature: **no hard dependency on Redis or a dedicated worker**, with background jobs using the same database by default and a Docker image 40% smaller than 5.5. That follows the Rails 8 Solid Queue direction, and it changes two concrete things: a minimal deployment goes from "web + worker + Redis" to "one Rails container plus a database", while high-volume stores are still advised to run a worker — the claim is "no longer a default requirement", not "unnecessary".

The same release adds B2B gated storefronts (a channel can require sign-up or login before showing prices), variant-level pre-orders, and an admin UI localised into 50+ languages with RTL support.

</details>

## 五、6.0：不是"又一个版本"，是重写

6.0 的发布说明第一句就是 "a complete redesign and rewrite of Spree Core"。看它列出的能力清单，会发现每一块都对应一组新模型：

| 能力 | 关键模型 |
| --- | --- |
| Marketplace / 多卖家 | `Seller`、`CommissionRate`、`CommissionLine`、`SellerPayout`、`SellerBalance` |
| B2B / 批发 | `Company`、`CompanyMembership`、`Catalog*`、`PurchaseOrder`、数量规则 |
| 库存与采购 | `StockLevel`、`StockReservation`、`StockReceipt`、`StockMovement`、`Supplier` |
| 配送与发货 | `DeliveryMethod`、`DeliveryProfile`、`DeliveryZone`、`Fulfillment`、`ShippingLabel`、`PackageType` |
| 售后 | `Return`、`ReturnLineItem`、`Claim`、`ExchangeLineItem`、`ReturnReason`、`ClaimReason` |
| 商品信息 | `ProductType`、`Collection`（规则驱动）、`CustomField`、`Metafield`、`Media`、`DigitalAsset` |
| 价格与促销 | `PriceList`、`PriceRule`、`Discount`、`Fee`、`TaxLine` |
| 平台与集成 | `WebhookEndpoint`、`Event`、`ApiKey`、`Oauth*`、`Integration` |

配套的还有 Agent Skills 与 **Admin MCP server**（让 Claude / ChatGPT / Cursor 直接管店）——这条对读代码的人意义不大，
但它解释了为什么 6.0 把 API 收成一套（见[第三篇](/posts/spree-api-v2-to-v3/)）：**能被 agent 调用的前提是接口统一**。

<details markdown="1">
<summary>English</summary>

6.0's first sentence is "a complete redesign and rewrite of Spree Core", and every capability in its list maps to a set of new models: marketplace (`Seller`, `CommissionRate`, `CommissionLine`, `SellerPayout`, `SellerBalance`), B2B (`Company`, `CompanyMembership`, `Catalog*`, `PurchaseOrder`, quantity rules), inventory and purchasing (`StockLevel`, `StockReservation`, `StockReceipt`, `StockMovement`, `Supplier`), delivery and fulfilment (`DeliveryMethod`, `DeliveryProfile`, `DeliveryZone`, `Fulfillment`, `ShippingLabel`, `PackageType`), post-sale (`Return`, `Claim`, `ExchangeLineItem`, reasons), product information (`ProductType`, rule-driven `Collection`, `CustomField`, `Metafield`, `Media`, `DigitalAsset`), pricing (`PriceList`, `PriceRule`, `Discount`, `Fee`, `TaxLine`), and platform integration (`WebhookEndpoint`, `Event`, `ApiKey`, `Oauth*`, `Integration`).

It also ships Agent Skills and an **Admin MCP server**, which matters less for reading the code than for explaining why 6.0 collapsed the API into one version: **an interface agents can drive has to be a single interface**.

</details>

## 六、6.1：把"经营一家店"补齐

6.1 没有新的领域，但补了三个日常经营缺口：

- **发票 / 收据 / 贷项通知**：PDF、按公司主体编号（每个市场可以以不同公司主体销售），付款后自动开票、退款后自动出贷项通知；
- **已下订单可编辑 + timeline**：加减商品、改数量、加折扣，保存前预览总额变化；timeline 记录付款、退款、发货、编辑、退货、换货、索赔，以及**是谁做的（员工或某个 API key）**；
- **礼品卡当商品卖**：价格即面额，付款后发卡，取消订单时未使用的卡作废。

另外两个与模型有关的改动：Custom Fields 支持日期/选项类型与校验、并且**顾客可以自己填**（走 Store API）；
集合（Collection）可以按渠道发布。

<details markdown="1">
<summary>English</summary>

6.1 adds no new domain but closes three day-to-day gaps: **invoices, receipts and credit notes** as numbered PDFs per legal entity (a market can sell as a different company), issued automatically on payment and credited on refund; **editable placed orders with a timeline** that records payments, refunds, shipments, edits, returns, exchanges and claims, and *who* did it (a staff member or an API key); and **gift cards sold as products**, where the price is the face value.

Two model-level changes ride along: custom fields gain date/choice types and validation and can now be filled in by shoppers through the Store API; collections can be published per channel.

</details>

## 七、什么时候升到哪一版

| 你的处境 | 建议 |
| --- | --- |
| 4.x 项目，前端定制很多 | 先做 5.0 的前端决策（自己写 Next.js 还是用官方 storefront），再谈后端升级；模型改动很小 |
| 5.x 项目，只用 DTC | 升到 6.1 的主要成本是模型改名与迁移，不是功能缺失；先在 staging 跑 `spree upgrade` |
| 5.x 项目，有大量模型扩展 | 逐条对照[第二篇的模型表](/posts/spree-6-model-rewrite/)：用到 `Adjustment`、`Shipment`、`Taxon`、`ReturnAuthorization` 的地方几乎都要改 |
| 有对外 API 客户端 | 6.0 起 v1/v2 直接返回 410，必须迁到 v3（[第三篇](/posts/spree-api-v2-to-v3/)） |
| 想做 marketplace / B2B | 6.x 才有原生支持，5.x 只能靠扩展 |

<details markdown="1">
<summary>English</summary>

| Your situation | Recommendation |
| --- | --- |
| 4.x with heavy frontend customisation | Settle the frontend question first (write your own Next.js app or adopt the official storefront), then the backend; model changes are small |
| 5.x, direct-to-consumer only | Upgrading to 6.1 costs model renames and migrations, not missing features; run `spree upgrade` on staging first |
| 5.x with many model extensions | Walk the [model table](/posts/spree-6-model-rewrite/): anything touching `Adjustment`, `Shipment`, `Taxon` or `ReturnAuthorization` probably needs work |
| You serve external API clients | v1/v2 return 410 from 6.0; you must move to v3 ([next post](/posts/spree-api-v2-to-v3/)) |
| You want marketplace or B2B | Only 6.x is native; on 5.x it is extensions all the way |

</details>

## 参考

- [Spree 5.0 升级指南](https://spreecommerce.org/docs/v5/developer/upgrades/4.10-to-5.0)（破坏性变化四条、步骤与 generator）。
- [Spree 升级总览](https://spreecommerce.org/docs/developer/upgrades)（`spree upgrade` 做什么：更新 `@spree/*` 包、跑迁移与数据回填、把定时任务写进 `config/recurring.yml`）。
- `spree/spree` Changelog：`## 5.6.0 (2026-07-23)`、`## 6.0.0 (2026-10-27)`、`## 6.1.0 (2026-12-11)`。
- 版本日期：`git log -1 --format=%ad --date=short <tag>`。
