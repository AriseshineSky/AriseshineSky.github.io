---
title: "百万 SKU 的 Spree 店铺怎么做整页缓存：匿名 HTML 上边缘，个性化部分单独请求"
date: 2026-12-18 13:00:00 -0600
categories: [ruby, rails]
tags: [rails, spree, cache, cdn, turbo, solid-cache, new-relic, performance]
description: >-
  接着前一篇前端资源体检：百万级商品的电商站怎么做页面缓存，成本还要可控。
  成熟做法是"匿名 HTML 在 CDN 边缘缓存，购物车、登录态、CSRF token 在页面加载后单独请求"。
  这篇按 Rails + Spree 3.x + Turbo 的栈拆成三步：先让页面可缓存，再分 CDN 和片段缓存两层，最后用 RUM 验证。
---

> 口径：与[前一篇资源体检](/posts/spree-storefront-asset-audit/)是同一个店铺（Rails 8.1、自维护的 Spree 3.x 分支、
> 商品量百万级，静态资源已经由对象存储 + CDN 提供）。不写公司、域名与账号；文中的价格和流量是量级估算，不是账单。
> 站内相关：[Turbo 学习笔记](/learning/turbo/)、[New Relic 与 Rails 数据库](/posts/newrelic-rails-db/)。

前一篇解决的是"每一页下载了多少字节"，这一篇解决的是"每一页要不要每次都由 Rails 渲染"。

## TL;DR

- **有成熟方案**：匿名用户的 HTML 在 CDN 边缘缓存，跟人有关的那一小块（购物车、登录态、CSRF token）在页面加载后单独请求。
  Magento 的 Full Page Cache 配 Varnish/Fastly，加上用 AJAX 补进页面的 "private content sections"，是这套做法最典型的例子。
- **最难的一步不花钱**：把 `Set-Cookie`、CSRF token、购物车数量等 per-user 输出从可缓存页面里拿掉。CDN 本身配置几行就够了。
- **两层缓存**：L1 是 CDN 整页缓存，用短 TTL 加 `stale-while-revalidate`；L2 是 Rails 片段缓存，存到 Solid Cache，兜住长尾商品。
- **成本**：每天 100 万次 HTML 请求的量级，CDN 每月大约一两百美元，换来的是 Rails 实例和数据库压力的明显下降。
- **顺带收益**：前一篇发现的伪装爬虫集中打搜索列表页，缓存键规范化以后，这批请求大多不用再回源。

## 一、先把页面变成"可缓存的"

CDN 不缓存的原因几乎都在应用这一侧。Rails 默认给每个响应带上的东西，会让每个访客的 HTML 都不同：

| 障碍 | 后果 | 改法 |
| --- | --- | --- |
| `Set-Cookie`（session、guest token、flash） | CDN 一律不缓存 | 可缓存的 action 里加 `request.session_options[:skip] = true` |
| `csrf_meta_tags` / 表单里的 `authenticity_token` | 每个会话的 HTML 都不同 | 缓存的页面不输出 token；加入购物车前先用 JS 请求一个 `/csrf` 小接口拿 token |
| 头部的购物车数量、用户名、最近浏览 | HTML 因人而异 | 改成 `<turbo-frame src="/cart_link" loading="lazy">` 或一个 JSON 接口。Spree 3.x 前台本来就有异步请求 `cart_link` 的设计，自维护分支要确认它还在用 |
| 币种、语言放在 cookie 里 | 缓存会串 | 放进 URL，或者让缓存键带上这一个 cookie（只带它） |
| Turbo Frame 请求 | `turbo-rails` 对带 `Turbo-Frame` 头的请求只渲染精简布局，和整页是同一个 URL | 带这个头的请求直接绕过缓存，不然会把半截页面缓存成整页 |

controller 里大致这样写：

```ruby
before_action :cacheable_for_guests, only: %i[show index]   # PDP / PLP / 首页

def cacheable_for_guests
  return if spree_current_user || request.headers["Turbo-Frame"]
  request.session_options[:skip] = true
  expires_in 5.minutes, public: true, stale_while_revalidate: 1.day, stale_if_error: 1.day
end
```

CDN 那边再加两条规则：

1. 请求带登录 cookie，或者路径是 `/cart`、`/checkout`、`/account` 的，一律绕过缓存；
2. 缓存键里去掉 `utm_*`、`gclid`、`fbclid` 这类追踪参数，不然同一页会被拆成上百份缓存。

上线前用 `curl -I` 逐类页面检查：可缓存的页面不应出现 `Set-Cookie`，`Cache-Control` 应是 `public`；
再用两个不同会话各拉一次同一个 PDP，HTML 去掉 nonce 之后应当逐字节相同。

## 二、两层缓存，各管一段

### L1：CDN 整页缓存

- 用"以源站响应头为准"的缓存模式，TTL 由 Rails 发出的 `Cache-Control` 决定，规则只写在一处。
- 百万 SKU 有很长的长尾，PDP 的命中率不会特别高；首页、分类页、热门商品才是命中的大头。
- **前一篇 5.0 节那批每天约 42 万次的伪装爬虫打的是搜索列表页**，把它们的缓存键规范化以后，这部分流量就不用再回源了。
  这可能是最直接的收益。
- 失效策略：多数云 CDN 按路径失效要几分钟，还有频率限制，不适合"改价马上生效"。所以用**短 TTL 加 `stale-while-revalidate`**：
  5 分钟后内容算过期，但边缘继续先给用户旧页面，同时在后台回源更新。价格和库存最多晚几分钟，结账时会重新计算，业务上一般能接受。
- 如果业务要求改价后秒级生效，就要换支持按标签清除的 CDN（Fastly 的 Surrogate-Key、Cloudflare 的 Cache-Tag），
  按商品打标签、精确清除。代价是多接一家 CDN 服务商，所以先用短 TTL 跑起来，看实际需要再决定。

### L2：Rails 片段缓存

- 回源打到 Rails 的长尾请求，用俄罗斯套娃式片段缓存（`cache [product, variant_ids_digest]`）兜住。
- 控制成本的关键是存储：百万个商品的片段放 Redis 要不少内存；**Rails 8 的 Solid Cache 存在数据库的 SSD 上**，
  容量大、单价低，最适合这种"量大、单条访问不频繁"的数据。

## 三、成本量级

按前一篇的数字估：首页 HTML 压缩后约 56 KB，假设每天 100 万次 HTML 请求，一个月大约 1.7 TB 流量加 3000 万次缓存查询。
按主流云 CDN 的公开价格（以官网当前价格为准），**每月大约一两百美元**。省下来的是 Rails 实例和数据库压力，正常情况下比 CDN 账单多得多。

工程量主要花在第一步：梳理有哪些 per-user 的输出，再把加购和 CSRF 改成 JS 获取。

## 四、怎么验证

沿用前一篇的 New Relic 闭环：

- **APM**：PDP、PLP、首页这几个 transaction 的吞吐量应该明显下降，回源请求和数据库调用也跟着下降；
- **Browser**：`PageViewTiming` 里的 TTFB 和 LCP 的 p75、p90 应该左移，用前一篇 5.0 节过滤过爬虫的口径来看；
- **CDN 日志**：按页面类型统计缓存命中比例，再单独看爬虫网段的回源量。

## 五、验收清单

- [ ] 匿名访问 PDP、PLP、首页时响应里没有 `Set-Cookie`，`Cache-Control` 为 `public`；
- [ ] 两个不同会话拉到的同一页 HTML 相同（不含购物车数量、用户名、CSRF token）；
- [ ] 带 `Turbo-Frame` 头的请求、登录用户、`/cart`、`/checkout`、`/account` 全部绕过缓存；
- [ ] 加入购物车在缓存页面上可用（先拿 token 再提交）；
- [ ] 缓存键不含追踪参数；
- [ ] 上线前后各 7 天对比 APM 吞吐量、RUM 的 TTFB/LCP p75 和 CDN 命中率。
