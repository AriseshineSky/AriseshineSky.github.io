---
title: "Spree 6.0 的模型层重写：一个 Adjustment 拆成三个，Order 分成两半"
date: 2026-12-14 08:10:00 -0600
categories: [spree, models]
tags: [spree, rails, active-record, domain-model, migration, refactoring, ecommerce]
description: >-
  Spree 6.0 是 core 重写：顶层模型文件从 207 个涨到 419 个，Order 拆成 Cart + Order，Adjustment 拆成
  Discount / Fee / TaxLine，Shipment 改名 Fulfillment，售后的三段式链条压成一个 Return 加一个 Claim。
  本文按"拆分 / 改名 / 降级 / 新增"四类给出对照表，并说明兼容别名保留到哪一版。
---

> 素材：`spree/spree`，tag `v4.10.1` 与 `v6.1.0` 的源码树；6.0 发布说明（`CHANGELOG.md`，2026-10-27）。
> 口径：只数 `*/models/spree/*.rb` 这一层（顶层模型文件），不含子目录里的值对象与 `*_spec.rb`。
> 前一篇是[版本时间线](/posts/spree-upgrade-timeline/)，API 变化见[第三篇](/posts/spree-api-v2-to-v3/)。

先给一个尺度：**4.10.1 有 207 个顶层模型文件，6.1.0 有 419 个**。翻倍不只是加功能——更重要的变化是**同一个概念被切开**：
以前一个 `Spree::Adjustment` 承担折扣、附加费、税三种角色，现在变成三个模型；以前 `Spree::Order` 从购物车到完成都在同一张表，
现在购物车叫 `Cart`、完成的叫 `Order`。下面按四类逐个看，每一类都给出源码里能核对的落点。

## TL;DR

- **拆**：`Order` → `Cart` + `Order`；`Adjustment` → `Discount` / `Fee` / `TaxLine`；`Property` → `CustomField` / `Metafield`；`User` → `Customer` + `AdminUser` + `UserIdentity`；售后的 `ReturnAuthorization → CustomerReturn → Reimbursement` 压成单个 `Return`，另加新的 `Claim`。
- **改名**：`Shipment` → `Fulfillment`、`StockItem` → `StockLevel`、`Asset`/`Image` → `Media`、`Taxon` → `Category`、`StateChange` → `Activity`。
- **降级为数据**：`Taxonomy` 在 6.0 起运行时不再被读写，只服务于 5.6→6.0 的回填任务，表在 6.3 删除。
- **兼容策略**：改名都留了常量别名 + 弃用警告，**统一在 6.3 移除**；字段级则用 `ignored_columns`（例如 `channel` 字符串列让位给 `channel_id`）。
- **状态转移从 model 移出去**：`Return` 的注释明确说"每个转移都是 workflow"，`Returns::Receive.call(...)` 而不是 `return.receive!`。

<details markdown="1">
<summary>English</summary>

Start with the scale: **4.10.1 has 207 top-level model files, 6.1.0 has 419.** The doubling is not just new features — the bigger change is that **one concept got cut into several**: `Spree::Adjustment` used to carry discounts, surcharges and tax at once, and is now three models; `Spree::Order` used to be both the shopping cart and the completed purchase on one table, and is now `Cart` plus `Order`.

- **Split**: `Order` → `Cart` + `Order`; `Adjustment` → `Discount` / `Fee` / `TaxLine`; `Property` → `CustomField` / `Metafield`; `User` → `Customer` + `AdminUser` + `UserIdentity`; the `ReturnAuthorization → CustomerReturn → Reimbursement` chain collapses into one `Return`, plus a new `Claim`.
- **Renamed**: `Shipment` → `Fulfillment`, `StockItem` → `StockLevel`, `Asset`/`Image` → `Media`, `Taxon` → `Category`, `StateChange` → `Activity`.
- **Demoted to data**: `Taxonomy` is no longer read or written at runtime; it exists only for the 5.6→6.0 backfill and its table drops in 6.3.
- **Compatibility**: renames ship as constant aliases with deprecation warnings, all **removed in 6.3**; at the column level the tool is `ignored_columns` (the `channel` string gives way to `channel_id`).
- **Transitions left the model**: `Return`'s comment is explicit — every transition is a workflow, `Returns::Receive.call(...)` rather than `return.receive!`.

</details>

## 一、Order 分成两半：Cart 与 Order

4.x 里 `Spree::Order` 从加入购物车到结账完成都是同一条记录，只靠 `state` 推进。6.0 把它拆成"过程"和"结果"：

```ruby
# spree/core/app/models/spree/cart.rb:2-5
# The pre-completion (shopping + checkout) phase of a purchase. Completing
# checkout copies a cart into an immutable {Spree::Order}; the cart is
# retained with +completed_at+ set. Carts have no status column —
# +completed_at+ is the only lifecycle marker.
```

源码：`spree/core/app/models/spree/cart.rb:2-5`。

两个后果值得记住：

1. **购物车不再有状态机**。"已结账"就是 `completed_at` 有值；想查放弃的购物车，不用再拼 `state = 'cart'` 之类的条件。
2. **Order 是不可变的**。一旦完成，改单走的是"订单编辑"能力（6.1 才有），而不是继续在 Order 上 `save`。

配套的字段级演进也在这条线上：Order 上的 `channel` 字符串被 `channel_id` 外键替换，字符串列留着给 5.4→5.5 的回填脚本读：

```ruby
# spree/core/app/models/spree/order.rb:7-10
# Legacy free-text `channel` column was replaced by the `channel_id` FK
# (see 6.0-order-routing.md). The string column stays in the DB so the
# 5.4-to-5.5 backfill rake can read it; AR ignores it everywhere else.
self.ignored_columns += ['channel']
```

源码：`spree/core/app/models/spree/order.rb:7-10`。

这是**读旧列、认新列**的标准写法：迁移阶段不删列，只在 model 层告诉 Active Record "别管它"。

<details markdown="1">
<summary>English</summary>

In 4.x `Spree::Order` was the same record from add-to-cart to checkout, driven by a `state` column. 6.0 splits process from result: `Cart` is the pre-completion phase; completing checkout **copies a cart into an immutable `Order`**, and the cart is kept with `completed_at` set (`spree/core/app/models/spree/cart.rb:2-5`). Two consequences: the cart no longer has a state machine (`completed_at` is the only lifecycle marker, so abandoned-cart queries stop stitching `state = 'cart'` conditions), and the `Order` is immutable — changing a placed order goes through order editing (a 6.1 feature), not another `save`.

The column-level story is the same style: the free-text `channel` on orders is replaced by a `channel_id` FK, and the old string column stays in the database for the backfill rake while Active Record ignores it (`spree/core/app/models/spree/order.rb:7-10`). That is the canonical **read-the-old-column / honour-the-new-one** move: don't drop the column yet, just tell AR to leave it alone.

</details>

## 二、Adjustment 拆成三个：折价、附加费、税

4.x 的 `Spree::Adjustment` 用 `source` 多态挂"这笔钱是谁加的"，金额正负都靠约定。6.0 按语义拆开，每个都有自己的约束：

```ruby
# spree/core/app/models/spree/discount.rb:2-8
# A promotion or manual discount on a line item or fulfillment. Amount is
# enforced non-positive (validation + DB CHECK). Provenance snapshots
# (+code+, +value+, +value_type+) keep rows meaningful after the promotion
# is deleted — the promotion FKs are nullified, never cascaded.
# Order-level discounts are distributed proportionally across line items at
# application time (largest-remainder) — there are no order-attached rows.
```

源码：`spree/core/app/models/spree/discount.rb:2-8`。

```ruby
# spree/core/app/models/spree/fee.rb:2-6
# An extensible charge (surcharge, handling, gift wrap, COD, payment fee).
# May target a line item or fulfillment, or be order-level (both adjustable
# FKs nil). Fees are taxable — the tax provider writes TaxLine rows against
# them. Ad-hoc credits are manual Discounts, never negative fees (amount is
# enforced non-negative by validation + DB CHECK).
```

源码：`spree/core/app/models/spree/fee.rb:2-6`。

`TaxLine` 更彻底——它不是"被谁加的"，而是**只由税服务写**，并且用快照列保证税率/标签在 `TaxRate` 被删后仍然可读：

```ruby
# spree/core/app/models/spree/tax_line.rb:2-11
# A single tax charge on a line item, fulfillment or fee. Written exclusively
# by the tax provider ... Snapshot columns (+rate+, +label+, +provider_id+) keep rows
# self-describing after a TaxRate is deleted ...
```

源码：`spree/core/app/models/spree/tax_line.rb:2-11`。

这套拆法的收益很具体：**"折扣不能为正、附加费不能为负、税只能由服务写"变成了数据库约束和模型校验，而不是散落在代码里的约定**。
代价是所有从 `adjustment` 读金额的地方都要改成问对应的那个模型，而 order 级折扣不再有单独一行（它被摊到行项目上了）。

<details markdown="1">
<summary>English</summary>

4.x used one polymorphic `Spree::Adjustment` whose `source` said who added the money, with sign conventions carried by discipline. 6.0 splits by meaning and gives each its own constraint: `Discount` is enforced non-positive and keeps provenance snapshots (`code`, `value`, `value_type`) so rows stay meaningful after the promotion is deleted, with order-level discounts distributed across line items by largest remainder (`spree/core/app/models/spree/discount.rb:2-8`); `Fee` is enforced non-negative, may be taxable, and is where surcharges, handling, COD and payment fees go (`spree/core/app/models/spree/fee.rb:2-6`); `TaxLine` is written exclusively by the tax provider and snapshots rate, label and provider so it stays self-describing after a `TaxRate` is gone (`spree/core/app/models/spree/tax_line.rb:2-11`).

The payoff is concrete — "discounts can't be positive, fees can't be negative, tax comes only from the provider" becomes a database CHECK plus a validation instead of a convention. The cost is that every reader of `adjustment` must now ask the right model, and order-level discounts no longer have their own row at all.

</details>

## 三、改名与降级：别名保留到 6.3

改名这件事，Spree 处理得很规矩：旧常量保留成别名，加载时发弃用警告，**统一在 6.3 删除**。

```ruby
# spree/core/app/models/spree/shipment.rb:1-8
# Constant alias for the legacy Spree::Shipment, renamed to
# Spree::Fulfillment in 6.0. The warning fires when this
# file loads. Removed in 6.3.
Shipment = Fulfillment
```

源码：`spree/core/app/models/spree/shipment.rb:1-8`。

`StockItem`→`StockLevel` 同样处理；`Asset`→`Media`、`Taxon`→`Category` 也在注释里写明"保留为弃用别名，6.3 移除"：

```ruby
# spree/core/app/models/spree/media.rb:2-4
# Merchandising media for commerce entities — product photography, variant
# shots, product video. Renamed from Spree::Asset in 6.0; Spree::Asset stays
# readable as a deprecated alias until 6.3.
```

源码：`spree/core/app/models/spree/media.rb:2-4`。

`Taxonomy` 则不是改名，是**退出运行时**：

```ruby
# spree/core/app/models/spree/taxonomy.rb:2-7
# @deprecated Data-only in 6.0. Categories are store-owned via +store_id+ and
#   nothing creates or reads a taxonomy at runtime any more. The model and the
#   spree_taxonomies table are retained solely so the 5.6 -> 6.0 upgrade task
#   (spree:migrate_categories_and_collections) can read existing rows to
#   backfill category store_id ... Both drop in 6.3.
```

源码：`spree/core/app/models/spree/taxonomy.rb:2-7`。

这里有个设计取向值得抄：**分类（Category）变成 store-owned**——带 `store_id`，没有父节点就是顶层节点；"规则驱动的自动归类"搬去了 `Collection`。
多店场景下这一步是必须的（同一个分类名在两个店是两条记录），但单店项目会因此多一次 `store_id` 回填。

<details markdown="1">
<summary>English</summary>

Renames are handled properly: the old constant stays as an alias, a deprecation warning fires on load, and everything is removed in 6.3 — `Shipment = Fulfillment` (`spree/core/app/models/spree/shipment.rb:1-8`), the same for `StockItem`→`StockLevel`, and comments on `Media` and `Category` state the alias lifetime explicitly (`spree/core/app/models/spree/media.rb:2-4`).

`Taxonomy` is different: it leaves the runtime entirely. `spree/core/app/models/spree/taxonomy.rb:2-7` says it is data-only, nothing creates or reads one any more, and the model plus table survive solely so `spree:migrate_categories_and_collections` can read rows to backfill `store_id` on categories before both drop in 6.3.

The design choice worth copying: **categories became store-owned** (with `store_id`; a parentless category is genuinely top-level), and rule-based automatic membership moved to `Collection`. That is mandatory for multi-store setups — the same category name is two records per store — but single-store projects inherit one more backfill.

</details>

## 四、售后：三段式链条压成一个 Return

这是最值得读的一处重构。4.x 的退货要跨 `ReturnAuthorization` → `CustomerReturn` → `Reimbursement` 三个模型：授权、收货、退款各一张表，
中间的 `ReturnItem` / `ReimbursementType` / `ReturnsCalculator` 负责把金额算出来。

6.0 把它们合成一条记录，并且把"怎么转"从模型上拿走：

```ruby
# spree/core/app/models/spree/return.rb:2-12
# One record owns the whole operation — permission, physical receipt and
# money back (docs/plans/6.0-returns-exchanges-claims.md), replacing the
# ReturnAuthorization → CustomerReturn → Reimbursement chain removed in 6.0.
# The model holds associations, validations and pure reads only. Every
# transition is a workflow — `Spree::Returns::Receive.call(...)`, never
# `return.receive!` — so receiving can take the quantities the warehouse
# actually counted, and refunding can call a payment gateway outside the
# transaction that writes the status.
```

源码：`spree/core/app/models/spree/return.rb:2-12`。

外加一个 4.x 表达不了的概念——`Claim`：

```ruby
# spree/core/app/models/spree/claim.rb:2-8
# A customer reports a problem with a delivery and the merchant makes it
# right without necessarily asking for the goods back. What went wrong is
# recorded on {Spree::ClaimReason}, the merchant-owned vocabulary.
# New in 6.0 — there was previously no way to model "send a replacement
# without asking for the original back".
```

源码：`spree/core/app/models/spree/claim.rb:2-8`。

`workflow` 取代 `bang` 方法的理由写在注释里了，两条都很实战：**收货要按仓库实际点到的数量**（而不是申请数量），**退款要在写状态的事务之外调支付网关**。
这说明它不只是改名字，而是把"跨外部系统 + 需要人工确认"的流程从 ActiveRecord 回调里挪了出来。

<details markdown="1">
<summary>English</summary>

The most instructive refactor is post-sale. In 4.x a return crossed `ReturnAuthorization` → `CustomerReturn` → `Reimbursement`, with `ReturnItem`, `ReimbursementType` and `ReturnsCalculator` computing the money. 6.0 collapses it into one record and takes transitions off the model (`spree/core/app/models/spree/return.rb:2-12`): one record owns permission, physical receipt and refund; the model holds associations, validations and pure reads; **every transition is a workflow**, `Returns::Receive.call(...)` rather than `return.receive!`, for two practical reasons — receiving must accept the quantities the warehouse actually counted, and refunding must call a payment gateway outside the transaction that writes the status.

It also adds something 4.x could not express: `Claim` (`spree/core/app/models/spree/claim.rb:2-8`), a delivery problem the merchant makes right without necessarily taking the goods back, with the failure recorded on a merchant-owned `ClaimReason`.

</details>

## 五、还拆了哪些：用户、属性、资产

| 4.10 | 6.1 | 拆分后的边界 |
| --- | --- | --- |
| `Spree::User` | `Spree::Customer` / `Spree::AdminUser` / `Spree::UserIdentity` | 前台顾客（`spree_customers`，自带 `has_secure_password`）、后台账号、身份绑定各归各 |
| `Spree::Property` + `ProductProperty` | `Spree::CustomField`（+ Definition）/ `Spree::Metafield` | 类型化、可校验、可翻译的自定义字段；商品类型决定"该问哪些字段" |
| `Spree::Asset` / `Image` / `TaxonImage` / `StoreLogo` | `Spree::Media` | 媒体库；`VariantMedia`、`ExternalVideo` 各自成为模型 |
| `Spree::StateChange` | `Spree::Activity` | 订单 timeline：记录付款、退款、发货、编辑、退货…以及"谁做的" |

`Customer` 的注释还说明了一个取舍：密码校验**不在模型层强制**，注册流程负责要求密码，后台创建的顾客靠重置密码认领账号
（`spree/core/app/models/spree/customer.rb:1-12`）。这解释了 5.0 弃用 `spree_auth_devise` 之后认证为什么"看起来变松了"——它是把策略交回应用。

<details markdown="1">
<summary>English</summary>

The same cut appears in users, product attributes and assets: `Spree::User` becomes `Customer` (`spree_customers`, ships with `has_secure_password`), `AdminUser` and `UserIdentity`; `Property`/`ProductProperty` become typed, translatable `CustomField` plus `Metafield`; `Asset`/`Image`/`TaxonImage`/`StoreLogo` become `Media` (with `VariantMedia` and `ExternalVideo` as their own models); `StateChange` becomes `Activity`, backing the order timeline and recording who acted.

`Customer`'s comment also states a trade-off: password presence is **not** enforced at the model level — storefront registration owns that requirement, and admin-created customers claim their account through password reset (`spree/core/app/models/spree/customer.rb:1-12`). That explains why authentication looks looser after `spree_auth_devise` was dropped in 5.0: policy moved back to the application.

</details>

## 六、升级时的检查表

| 你代码里出现的东西 | 6.x 的替代 | 备注 |
| --- | --- | --- |
| `Adjustment` / `adjustments` 关联 | `Discount` / `Fee` / `TaxLine` | order 级折扣没有独立行，已被摊到 line item |
| `order.state == 'cart'` / `completed?` | 用 `Cart` 查未完成；`completed_at` 判完成 | Cart 没有 `status` 列 |
| `Shipment` / `ShippingMethod` | `Fulfillment` / `DeliveryMethod` | 别名到 6.3，配置表也换了（DeliveryProfile/Zone） |
| `StockItem` / 直接改 `count_on_hand` | `StockLevel` + `StockReservation` / `StockReceipt` | 库存有账本，不再只改数字 |
| `Taxon` / `Taxonomy` | `Category`（带 `store_id`）/ 规则归 `Collection` | 需要跑分类回填任务 |
| `Property` / `product_properties` | `CustomField` / `Metafield` | 字段有类型与校验 |
| `ReturnAuthorization` / `Reimbursement` | `Return` + workflow | 不要直接改状态字段，走 `Returns::*` |
| `Spree::User` | `Customer` / `AdminUser` | 迁移数据要分开落表 |
| 监听 `state_change` | 监听 `Activity` / `Event` | 事件名也换了（6.0 起有 `Event`/webhook） |

<details markdown="1">
<summary>English</summary>

| What's in your code | 6.x replacement | Note |
| --- | --- | --- |
| `Adjustment` / `adjustments` | `Discount` / `Fee` / `TaxLine` | order-level discounts have no row; they are distributed onto line items |
| `order.state == 'cart'` / `completed?` | query `Cart`; use `completed_at` | carts have no `status` column |
| `Shipment` / `ShippingMethod` | `Fulfillment` / `DeliveryMethod` | aliases until 6.3; the config tables change too |
| `StockItem` / direct `count_on_hand` | `StockLevel` + reservations/receipts | stock keeps a ledger now |
| `Taxon` / `Taxonomy` | `Category` (with `store_id`); rules on `Collection` | run the category backfill |
| `Property` / `product_properties` | `CustomField` / `Metafield` | typed and validated |
| `ReturnAuthorization` / `Reimbursement` | `Return` + workflows | don't write status fields; go through `Returns::*` |
| `Spree::User` | `Customer` / `AdminUser` | split rows during migration |
| Listening to `state_change` | `Activity` / `Event` | event names changed in 6.0 |

</details>

## 参考

- `spree/spree` 源码树：`v4.10.1` 与 `v6.1.0`（模型数量、别名、弃用注释均取自这两个 tag）。
- 6.0 发布说明：`CHANGELOG.md`，`## 6.0.0 (2026-10-27)`（marketplace / B2B / 库存 / 售后 / 报表 / 数据隐私的能力清单）。
- 配套长文：[版本时间线](/posts/spree-upgrade-timeline/)、[API 从 v2 到 v3](/posts/spree-api-v2-to-v3/)。

<!-- source-index:begin -->

## 源码索引

对照版本：[`spree/spree@v6.1.0`](https://github.com/spree/spree/tree/v6.1.0)（spree 6.1.0）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `spree/core/app/models/spree/cart.rb` | L2-L5 | [查看](https://github.com/spree/spree/blob/v6.1.0/spree/core/app/models/spree/cart.rb#L2-L5) |
| `spree/core/app/models/spree/order.rb` | L7-L10 | [查看](https://github.com/spree/spree/blob/v6.1.0/spree/core/app/models/spree/order.rb#L7-L10) |
| `spree/core/app/models/spree/discount.rb` | L2-L8 | [查看](https://github.com/spree/spree/blob/v6.1.0/spree/core/app/models/spree/discount.rb#L2-L8) |
| `spree/core/app/models/spree/fee.rb` | L2-L6 | [查看](https://github.com/spree/spree/blob/v6.1.0/spree/core/app/models/spree/fee.rb#L2-L6) |
| `spree/core/app/models/spree/tax_line.rb` | L2-L11 | [查看](https://github.com/spree/spree/blob/v6.1.0/spree/core/app/models/spree/tax_line.rb#L2-L11) |
| `spree/core/app/models/spree/shipment.rb` | L1-L8 | [查看](https://github.com/spree/spree/blob/v6.1.0/spree/core/app/models/spree/shipment.rb#L1-L8) |
| `spree/core/app/models/spree/media.rb` | L2-L4 | [查看](https://github.com/spree/spree/blob/v6.1.0/spree/core/app/models/spree/media.rb#L2-L4) |
| `spree/core/app/models/spree/taxonomy.rb` | L2-L7 | [查看](https://github.com/spree/spree/blob/v6.1.0/spree/core/app/models/spree/taxonomy.rb#L2-L7) |
| `spree/core/app/models/spree/return.rb` | L2-L12 | [查看](https://github.com/spree/spree/blob/v6.1.0/spree/core/app/models/spree/return.rb#L2-L12) |
| `spree/core/app/models/spree/claim.rb` | L2-L8 | [查看](https://github.com/spree/spree/blob/v6.1.0/spree/core/app/models/spree/claim.rb#L2-L8) |
| `spree/core/app/models/spree/customer.rb` | L1-L12 | [查看](https://github.com/spree/spree/blob/v6.1.0/spree/core/app/models/spree/customer.rb#L1-L12) |

<!-- source-index:end -->
