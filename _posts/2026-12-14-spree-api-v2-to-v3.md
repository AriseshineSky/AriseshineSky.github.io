---
title: "Spree 的 API 从 v2 到 v3：两条线变成四条线，旧版本直接回 410"
date: 2026-12-14 08:15:00 -0600
categories: [spree, api]
tags: [spree, rails, api, json-api, alba, openapi, jwt, webhooks, idempotency]
description: >-
  前端从 core 里搬走之后，Spree 的 API 反而收得更干净了：v2 的 platform + storefront 两条线，在 v3 里按"谁在用"
  切成 store / admin / seller / platform，序列化从 JSON:API 换成 Alba + 前缀 ID，认证变成 pk_ / sk_ / JWT / 游客令牌
  四件套，v1/v2 统一返回 410 并指路。本文拆这套契约，并给出迁移对照。
---

> 素材：`spree/spree` tag `v6.1.0`（`spree/api` 下的路由、控制器与序列化器）；
> [Store API 认证](https://spreecommerce.org/docs/api-reference/store-api/authentication)、[Platform API](https://spreecommerce.org/docs/api-reference/platform-api)（2026）。
> 前两篇：[版本时间线](/posts/spree-upgrade-timeline/) · [模型层重写](/posts/spree-6-model-rewrite/)。

"前端完全变了"这件事，落到后端其实有两层：**5.0 把前端应用搬出 core**（ERB 的 storefront/admin 换成一个独立 React Dashboard），
**5.4 把 API 换成 v3**（Next.js Storefront 就是 v3 的第一个消费者）。所以在 6.0 重写模型时，API 这边已经没有历史包袱了——
v3 是唯一版本，v1/v2 的请求被一个专门的控制器接住，回 `410 Gone`。

## TL;DR

- v2 是两条线：`/api/v2/platform`（后台写）与 `/api/v2/storefront`（前端读），序列化用 **JSON:API**（`JSONAPI::Serializer`）。
- v3 按**调用方**切四块：`/api/v3/store`、`/api/v3/admin`、`/api/v3/seller`、`/api/v3/platform`，另有 `oauth`、`webhooks`、`discovery`。
- 序列化换成 **Alba + Typelizer**，ID 变成**前缀式**（Stripe 风格：`prod_…`、`or_…`、`cart_…`），不再是纯数字。
- 认证分三档：Store 用 `X-Spree-Api-Key`（`pk_`）+ 可选 JWT + 游客 `x-spree-token`；Admin 用 `sk_` 或 Admin JWT + `X-Spree-Store-Id`；Platform 用 Admin JWT、不带 store 头。
- **旧版本不是 404 而是 410**：`/api/v1`、`/api/v2` 由一个继承 v3 基类的控制器返回"版本已移除"，并说明替代者。
- API 自描述：`GET /api/v3` 列出各 API，`GET /api/v3/store` 说明用途与认证，`/api/v3/store/openapi.yaml` 给 OpenAPI 文档，响应里带 `Link` 头。

<details markdown="1">
<summary>English</summary>

"the frontend changed completely" has two backend layers: **5.0 moved the frontend apps out of core** (ERB storefront and admin replaced by a separate React dashboard), and **5.4 moved the API to v3** (the Next.js storefront is v3's first consumer). By the time 6.0 rewrote the model, the API had no legacy left to carry: v3 is the only version, and v1/v2 requests are caught by a controller that answers `410 Gone`.

- v2 had two lines — `/api/v2/platform` (admin writes) and `/api/v2/storefront` (client reads) — serialised with **JSON:API**.
- v3 splits by **caller**: `/api/v3/store`, `/api/v3/admin`, `/api/v3/seller`, `/api/v3/platform`, plus `oauth`, `webhooks` and `discovery`.
- Serialisation is **Alba + Typelizer**, and IDs became **prefixed** (Stripe style: `prod_…`, `or_…`, `cart_…`) rather than integers.
- Three auth tiers: Store with `X-Spree-Api-Key` (`pk_`) plus optional JWT plus a guest `x-spree-token`; Admin with `sk_` or an admin JWT and `X-Spree-Store-Id`; Platform with an admin JWT and no store header.
- **Removed versions answer 410, not 404**, from a controller that inherits the v3 base class and names the replacement.
- The API is self-describing: `GET /api/v3` lists the APIs, `GET /api/v3/store` explains purpose and auth, `/api/v3/store/openapi.yaml` serves the OpenAPI document, and responses carry `Link` headers.

</details>

## 一、v2 的形状，以及它为什么会变成四条线

v2 的两条线是按"读写方向"切的：`platform` 给后台（管理员带 token 写数据），`storefront` 给前端（顾客侧读数据、下单）。
这在 4.x 是合理的，因为前端就在同一个仓库里，权限边界跟着"页面"走。

问题出现在前端独立之后：**一个 Next.js 店面、一个 React 后台、一个卖家面板、一个 SaaS 平台的控制台**，四个调用方，权限模型完全不同。
继续用 `platform/storefront` 二分，就得在同一个控制器里按角色分叉。v3 的切法直接按调用方来：

| v3 路径 | 谁在用 | 认证 | 是否需要 store 头 |
| --- | --- | --- | --- |
| `/api/v3/store` | 店面、POS、App | `X-Spree-Api-Key`（`pk_`）+ 可选 JWT + 游客 `x-spree-token` | 不需要（key 绑定 store） |
| `/api/v3/admin` | 后台、集成 | `sk_` 密钥或 Admin JWT | 需要 `X-Spree-Store-Id` |
| `/api/v3/seller` | 卖家面板 | 卖家账号的 JWT（**据文档**，见参考） | 不需要 |
| `/api/v3/platform` | 多租户 SaaS 的注册/开店流程 | Admin JWT | 不需要，且不能带 |

这张表解释了"后端 API 有没有变"的直觉差异：**端点名字变了，但真正变的是"每个客户端拿到的是自己那套权限语义"**。

<details markdown="1">
<summary>English</summary>

v2 split by direction — `platform` for admin writes, `storefront` for client reads — which made sense when the frontend lived in the same repository and the permission boundary followed pages. Once the frontend left, there were four callers with four permission models: a Next.js storefront, a React admin, a seller panel, a SaaS console. Splitting `platform/storefront` would force role branches inside one controller, so v3 splits by caller.

That table explains the intuition gap in "did the backend API change": the endpoint names changed, but what really changed is that **each client gets its own permission semantics**.

</details>

## 二、410 而不是 404：一个很值得抄的小设计

旧路径不是消失，是被接住：

```ruby
# spree/api/app/controllers/spree/api/removed_versions_controller.rb:3-19
# Answers requests to an API version Spree no longer serves.
# Spree 6 serves API v3 only, and clients, tutorials and coding agents
# written for Spree 4 and 5 still call /api/v1 and /api/v2. A bare 404
# reads as a wrong path or a missing record. This says the version is gone
# and names what replaced it.
```

源码：`spree/api/app/controllers/spree/api/removed_versions_controller.rb:3-19`。

路由是个兜底匹配，只拦 `v1`/`v2`：

```ruby
# spree/api/lib/spree/api/engine.rb:79-86
initializer 'spree.api.removed_versions' do |app|
  ...
  match 'api/:removed_version(/*path)', to: 'spree/api/removed_versions#show',
        via: :all, format: false, defaults: { format: 'json' },
        constraints: { removed_version: /v[12]/ }
```

源码：`spree/api/lib/spree/api/engine.rb:79-86`。

三个细节都值得抄：**用 410 而不是 404**（语义是"曾经存在、已废弃"，客户端和 agent 都能读懂）；**不要求凭证**（旧客户端本来就没有 v3 能接受的密钥，要求认证只会让它误判成权限问题）；
**在错误信息里点名替代者**（注释里"coding agents"这个词很有意思——这条兜底明显是给 LLM 写的教程和脚本准备的）。

<details markdown="1">
<summary>English</summary>

Old paths are caught rather than dropped: `RemovedVersionsController` answers requests to a version Spree no longer serves, and its comment states the reasoning — clients, tutorials and coding agents written for Spree 4 and 5 still call `/api/v1` and `/api/v2`, and "a bare 404 reads as a wrong path or a missing record", so it says the version is gone and names the replacement. The route is a catch-all constrained to `v[12]`.

Three details worth copying: **410 rather than 404** (semantics: existed, deprecated — readable by clients and agents), **no credentials required** (an old client has none v3 would accept; demanding auth would look like a permission error), and **naming the replacement in the message**. The phrase "coding agents" in that comment is the interesting part — the fallback is written for LLM-generated tutorials as much as for humans.

</details>

## 三、序列化换代：JSON:API → Alba + 前缀 ID

v2 用的是 JSON:API（`data` / `attributes` / `relationships`），v3 换了库也换了风格：

```ruby
# spree/api/app/serializers/spree/api/v3/base_serializer.rb:1-13
module Spree
  module Api
    module V3
      class BaseSerializer
        include Alba::Resource
        include Typelizer::DSL
        # ...
        # Use prefixed IDs (Stripe-style) for all API v3 serializers
        # e.g., prod_86Rf07xd4z, variant_k5nR8xLq, or_m3Rp9wXz
```

源码：`spree/api/app/serializers/spree/api/v3/base_serializer.rb:1-13`。

两个变化对客户端影响很大：

1. **ID 变成字符串**。`product.id` 是 `prod_86Rf07xd4z` 这种形状，客户端不能假设它是整数，也不能自己拼 URL 参数之外的东西。
   好处是模型层能加 `has_prefix_id`、日志和埋点里一眼看出类型；代价是所有把 ID 当数字的旧代码都要改。
2. **Typelizer 生成类型**。序列化器里 `typelize id: :string` 这种写法会产出 TypeScript 类型——**前后端契约从文档变成了生成物**，
   这也是 Next.js Storefront 能跟后端同版本发布的原因之一。

<details markdown="1">
<summary>English</summary>

v2 was JSON:API (`JSONAPI::Serializer`, `data`/`attributes`/`relationships`). v3 switches both library and style: `Alba::Resource` plus `Typelizer::DSL`, and **prefixed string IDs** (`prod_…`, `or_…`). Two consequences for clients: IDs are strings, so nothing may assume integers (the payoff is `has_prefix_id` on the model and type-readable logs, the cost is every ID-as-number assumption), and `typelize id: :string` emits TypeScript types — **the contract became a build artifact instead of a document**, which is part of why the Next.js storefront can ship in lockstep with the backend.

</details>

## 四、路由本身就是文档：discovery 与 OpenAPI

```ruby
# spree/api/config/routes.rb:2-11
namespace :v3, except: [:new, :edit] do
  # What each API is, how to authenticate, and its OpenAPI document.
  # Unauthenticated: a client that has not found the docs has no key yet.
  get '/', to: 'discovery#index', as: :index
  Spree::Api::ReferenceDocument::APIS.each do |api|
    get api, to: 'discovery#show', defaults: { api: api }, as: "#{api}_index"
    get "#{api}/openapi.yaml", to: 'discovery#openapi', defaults: { api: api }, format: false, as: "#{api}_openapi"
  end
```

源码：`spree/api/config/routes.rb:2-11`。

注意那个注释："还没找到文档的客户端当然也没有 key"——所以 discovery 端点**不需要认证**。这是给机器读的入口：
`/api/v3` 列出所有 API，`/api/v3/store` 说明用途与认证方式，`/api/v3/store/openapi.yaml` 给这个版本的真实 OpenAPI。
文档里还说明每个响应带 `Link` 头指向这两处——**文档跟着二进制走**，而不是跟着网站走。

对写客户端的人来说，这条比任何 changelog 都有用：你不需要知道当前是 6.0 还是 6.1，问服务器要 openapi.yaml 就行。

<details markdown="1">
<summary>English</summary>

Note the comment: a client that hasn't found the docs has no key yet, so discovery is unauthenticated. `/api/v3` lists the APIs, `/api/v3/store` explains purpose and auth, `/api/v3/store/openapi.yaml` serves the OpenAPI document for the running version, and the docs note that every response carries `Link` headers pointing at both — **documentation travels with the binary, not the website**. For client authors that beats any changelog: you don't need to know whether the server is 6.0 or 6.1, you ask it.

</details>

## 五、资源名也跟着模型改了

这是最容易被忽略的迁移成本：**模型改名会直接反映到 URL**。

```ruby
# spree/api/config/routes.rb:51-59
resources :carts, only: [:index, :show, :create, :update, :destroy] do
  member do
    patch :associate
    post :complete
  end
  resources :addresses, only: [:index], controller: 'carts/addresses'
  resources :items, only: [:create, :update, :destroy], controller: 'carts/items'
  resources :discount_codes, only: [:create, :destroy], controller: 'carts/discount_codes'
  resources :gift_cards, only: [:create, :destroy], controller: 'carts/gift_cards'
end
```

源码：`spree/api/config/routes.rb:51-59`。

对照 v2 时代的 `/api/v2/storefront/checkout`（在 order 上加地址、加支付、最后 `complete`），v3 的形状是"**cart 是资源，checkout 是它上面的动作**"：
`POST /api/v3/store/carts` 建车，`PATCH .../carts/:id` 改车，`POST .../carts/:id/complete` 结账。用模型层的语言说，这就是 `Cart` 与 `Order` 拆开的直接结果。

| v2 时代的写法 | v3 的写法 | 原因 |
| --- | --- | --- |
| `/api/v2/storefront/checkout` | `POST /api/v3/store/carts` + `PATCH .../carts/:id` | 结账不再是 order 的状态机步骤，而是 cart 上的操作 |
| `/api/v2/storefront/orders/:number` | `GET /api/v3/store/orders/:id`（前缀 ID） | ID 变字符串，编号仍是另一列 |
| `/api/v2/storefront/products/:slug` | `GET /api/v3/store/products/:id` | 同上 |
| 税/折扣混在 order 的 `adjustments` 里 | order 上的 `discounts` / `fees` / `tax_lines` | `Adjustment` 拆成三个模型 |
| 无 webhook 端点 | `/api/v3/webhooks` | 5.3 之后 webhook 是一等公民 |

<details markdown="1">
<summary>English</summary>

The most underrated migration cost: **model renames show up in URLs**. Where v2 had `/api/v2/storefront/checkout` (add address, add payment, then `complete` on an order), v3 treats **the cart as the resource and checkout as an action on it** — `POST /api/v3/store/carts`, `PATCH .../carts/:id`, `POST .../carts/:id/complete` — which is `Cart`/`Order` separation surfacing at the HTTP layer. Likewise orders and products move to prefixed IDs, money lines move from `adjustments` to `discounts`/`fees`/`tax_lines`, and webhooks get their own namespace.

</details>

## 六、迁移动作表

| 你要做的事 | 动作 |
| --- | --- |
| 找当前 API 的形状 | `GET /api/v3`，再 `GET /api/v3/<api>/openapi.yaml`；别信博客里的旧路径 |
| 换 storefront 客户端 | 认证三件套：`X-Spree-Api-Key` + 顾客 JWT（1 小时过期，有 refresh）+ 游客 `x-spree-token` |
| 后台/集成调用 | 用 `sk_` 密钥或 Admin JWT，并带 `X-Spree-Store-Id`；开店流程走 platform（不带 store 头） |
| 旧客户端报错 | 收到 410 说明路径是老版本，按错误信息里的提示迁到 v3，不要当成 404 重试 |
| 建店/下单这类写操作 | 用 `Idempotency-Key`（platform 的建店在 24 小时内同 key 同 body 返回首次结果） |
| ID 处理 | 一律当字符串处理；不要拆数字、不要自己拼前缀 |

<details markdown="1">
<summary>English</summary>

| Task | Action |
| --- | --- |
| Discover the current API | `GET /api/v3`, then `GET /api/v3/<api>/openapi.yaml`; don't trust old paths from blog posts |
| Replace a storefront client | The three-part auth: `X-Spree-Api-Key` + customer JWT (1 hour, refreshable) + guest `x-spree-token` |
| Admin or integration calls | `sk_` key or admin JWT plus `X-Spree-Store-Id`; store creation goes through platform with no store header |
| Old client failing | A 410 means the path is a removed version — follow the message to v3, don't retry as a 404 |
| Writes like store creation or checkout | Send `Idempotency-Key` (platform store creation replays the first response for 24 hours) |
| IDs | Treat as opaque strings; never parse digits or construct prefixes |

</details>

## 参考

- [Store API 认证](https://spreecommerce.org/docs/api-reference/store-api/authentication)：`X-Spree-Api-Key`（`pk_`）、JWT 1 小时 + refresh、游客 `x-spree-token`。
- [Platform API](https://spreecommerce.org/docs/api-reference/platform-api)：`/api/v3/platform`、Admin JWT、`X-Spree-Store-Id` 的适用范围、`Idempotency-Key` 24 小时语义。
- [Store API](https://spreecommerce.org/docs/api-reference/store-api)：`/api/v3/store` 前缀、discovery 端点与 `Link` 头。
- `spree/spree` `v6.1.0`：`spree/api/config/routes.rb`（v3 路由与 discovery）、`spree/api/app/controllers/spree/api/removed_versions_controller.rb`、`spree/api/lib/spree/api/engine.rb`、`spree/api/app/serializers/spree/api/v3/base_serializer.rb`。

<!-- source-index:begin -->

## 源码索引

对照版本：[`spree/spree@v6.1.0`](https://github.com/spree/spree/tree/v6.1.0)（spree 6.1.0）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `spree/api/app/controllers/spree/api/removed_versions_controller.rb` | L3-L19 | [查看](https://github.com/spree/spree/blob/v6.1.0/spree/api/app/controllers/spree/api/removed_versions_controller.rb#L3-L19) |
| `spree/api/lib/spree/api/engine.rb` | L79-L86 | [查看](https://github.com/spree/spree/blob/v6.1.0/spree/api/lib/spree/api/engine.rb#L79-L86) |
| `spree/api/app/serializers/spree/api/v3/base_serializer.rb` | L1-L13 | [查看](https://github.com/spree/spree/blob/v6.1.0/spree/api/app/serializers/spree/api/v3/base_serializer.rb#L1-L13) |
| `spree/api/config/routes.rb` | L2-L11 | [查看](https://github.com/spree/spree/blob/v6.1.0/spree/api/config/routes.rb#L2-L11) |
| `spree/api/config/routes.rb` | L51-L59 | [查看](https://github.com/spree/spree/blob/v6.1.0/spree/api/config/routes.rb#L51-L59) |

<!-- source-index:end -->
