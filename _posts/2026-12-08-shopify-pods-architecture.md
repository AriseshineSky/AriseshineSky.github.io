---
title: "Shopify 的 Pods 架构：把分库的故障域收进一个可搬运的单元"
date: 2026-12-08 10:00:00 +0800
categories: [engineering, scaling]
tags: [shopify, scaling, sharding, multi-tenant, disaster-recovery, load-balancing, architecture]
description: >-
  Shopify 2015 年被迫分库，随后发现"跨 shard 的代码"把故障放大成平台级事故。这篇精读记录了他们的
  答案：pod = 一组 shop + 一套完全隔离的 datastore，请求由 Sorting Hat 打标路由，灾备以 pod 为原子单位
  用 Pod Mover 一分钟搬走。附中英对照与可迁移到自建多租户系统的结论。
---

> 本栏目第 1 篇 · 素材：[A Pods Architecture To Allow Shopify To Scale](https://shopify.engineering/a-pods-architecture-to-allow-shopify-to-scale)，Shopify Engineering（文中时间线 2015–2016）。
> 专栏导航：[一线工程博客精读](/learning/engineering-blogs/)。

这不是一篇"我们用了微服务"式的架构文。它讲的是一个更具体、也更难的问题：**分库之后，怎么让一次故障
只影响一小部分商家**。Shopify 的答案不是"再拆服务"，而是引入一个**可独立搬运的运行时单元**——pod，
然后围绕它重建路由、灾备和发布。

## TL;DR

- 2015 年 Shopify 无法再买更大的数据库服务器，只能分库；分库带来的新问题是**跨 shard 的动作会被单个 shard 拖死**（`Sharding.with_each_shard do ... end`）。
- **pod = 一组 shop + 一套完全隔离的 datastore**；pod 之外有共享的 app server / job worker / 负载均衡器，但**共享资源同一时刻只服务一个 pod**，禁止跨 pod 动作。
- 真正的关键设计是**把每个工作单元（web 请求与 delayed job）绑定到单个 pod**：服务一个请求只需要一个 pod 在线。
- 路由靠负载均衡器里的 **Sorting Hat**：按规则把请求匹配到 pod、加 header、转发到正确数据中心；应用服务器用这个 header 连对应的 datastore。
- 灾备以 **pod 为原子单位**：每个 pod 一对数据中心（active + recovery），**Pod Mover** 一分钟内搬走且不丢请求/任务；撤离整个数据中心 = 逐个搬 pod。

<details markdown="1">
<summary>English</summary>

- In 2015 Shopify could no longer buy a bigger database server, so it sharded; the new failure mode was that **any cross-shard action dies with a single shard** (`Sharding.with_each_shard do ... end`).
- **A pod is a set of shops on a fully isolated set of datastores.** Job workers, app servers and load balancers are shared, but **a shared resource only ever talks to one pod at a time**; no action may cross pods.
- The load-bearing decision: **every unit of work (web request and delayed job) belongs to exactly one pod**, so serving a request requires only that pod to be online.
- **Sorting Hat**, software inside the load balancers, matches each request to a pod by rules, adds a header, and forwards it to the right datacenter; app servers use that header to reach the right datastore.
- Disaster recovery is pod-scoped: each pod gets a pair of datacenters (active + recovery), and **Pod Mover** moves a pod in about a minute without dropping requests or jobs; evacuating a whole datacenter is just evacuating its pods one by one.

</details>

## 一、分库解决了容量，制造了故障域

2015 年的约束很物理：单机数据库买不到更大了。分库让 Shopify 能水平扩展，但代码里随之出现大量
"对每个 shard 都做一次"的操作：

```ruby
Sharding.with_each_shard do
  some_action
end
```

这类代码的故障语义很糟：**任何一个 shard 不可用，这个动作在整个平台上都不可用**，而且 shard 越多，
出事的概率越高。也就是说，分库把"容量"变成了水平可扩展，却把"可用性"变成了随分片数线性下降。

<details markdown="1">
<summary>English</summary>

Sharding bought horizontal capacity but made availability worse: code shaped like
`Sharding.with_each_shard { some_action }` fails platform-wide when any single shard is down,
and the more shards you have, the more often that happens. Capacity scaled horizontally;
availability degraded with shard count.

</details>

## 二、pod：一个可以整体搬运的隔离单元

2016 年他们重做运行时，引入 pod（与 Kubernetes 的 pod 无关）：

```text
            ┌──────────── pod A ────────────┐     ┌──────────── pod B ────────────┐
  Sorting   │  app servers   job workers    │     │  app servers   job workers    │
  Hat  ───▶ │  datastores（完全隔离的一套）  │     │  datastores（完全隔离的一套）  │
  (LB)      └───────────────────────────────┘     └───────────────────────────────┘
                 ▲ 共享的 app server / worker / LB 仍然存在，
                   但同一时刻只能服务一个 pod；跨 pod 动作被禁止
```

三条边界值得逐字读：

| 设计点 | 含义 | 为什么重要 |
| --- | --- | --- |
| pod 内的 datastore 完全隔离 | 一个 pod 的数据库故障不外溢 | 故障域从"平台"缩到"一组商家" |
| 共享资源存在但**不跨 pod** | app server/worker 是共享的，但一次只连一个 pod | 不用为每个 pod 复制整套计算资源 |
| 工作单元绑定单 pod | 一个 web 请求、一个 delayed job 只属于一个 pod | **服务一个请求只需一个 pod 在线** |

最后一条是整个架构的支点：如果一次请求可能碰到多个 pod，那么"pod 隔离"就只是心理安慰。

<details markdown="1">
<summary>English</summary>

A pod is a set of shops on a fully isolated datastore set. App servers, job workers and load
balancers stay shared, but a shared resource only ever talks to one pod at a time, and no action
may cross pods. The binding of **each unit of work — one web request, one delayed job — to exactly
one pod** is what makes a pod failure a partial outage instead of a platform outage.

</details>

## 三、请求怎么找到 pod：Sorting Hat

多数据中心让"这个请求归哪个 pod"更难。Shopify 在负载均衡器里放了一段叫 **Sorting Hat** 的软件：

1. 按一组规则把请求匹配到一个 pod；
2. 给请求加一个 header；
3. 转发到该 pod 所在的位置（可能是另一个数据中心）；
4. 应用服务器读 header，连接对应的 datastore。

效果是：**应用服务器在任何时刻只查询一个 pod，但计算容量仍然是全平台共享的**。这是"隔离数据、
共享计算"的折中，也是它们能只用少量 app server 支撑大量 pod 的原因。

<details markdown="1">
<summary>English</summary>

Sorting Hat runs inside the load balancers: it matches each request to a pod using a list of rules,
attaches a header, and forwards the request to the right location. App servers read that header and
connect to the corresponding datastore, so each request only ever queries a single pod while compute
capacity stays shared across the platform.

</details>

## 四、灾备：pod 成为可搬运的原子单位

- 每个 pod 分配到**一对数据中心**：任一时刻一个是 active，另一个是 recovery；
- **Pod Mover** 能在约一分钟内把 pod 切到 recovery 数据中心，**不丢请求、不丢任务**；
- 于是"撤离整个数据中心"退化成"把那里的 pod 挨个搬走"——灾备、演练、日常维护变成同一个动作；
- 文中明确说他们希望**每天都移动一些 pod**（演练与运维需要），手动搬不可持续，才需要工具化。

这条思路值得记：**把灾备单位做得足够小、搬运做得足够自动，"大故障"就变成了"多次小操作"**。

<details markdown="1">
<summary>English</summary>

Each pod is assigned a pair of datacenters, one active and one recovery. Pod Mover moves a pod to
its recovery datacenter in about a minute without dropping requests or jobs, so evacuating a
datacenter is just evacuating its pods one at a time. The team wants to move pods routinely
(daily), which is why the move had to become a tool rather than a runbook.

</details>

## 五、取舍与可迁移的部分

官方原文没有给 pod 的数量、Sorting Hat 的规则细节、Pod Mover 的实现（留给了后续文章），也没有谈
跨 pod 的平台级查询（例如全局报表）怎么处理。所以下面这些是**读法**，不是原文结论：

| 这套设计买到什么 | 代价 |
| --- | --- |
| 故障域 = 一组商家，不是整个平台 | 跨租户的查询/统计必须提前设计（离线汇总或按 pod 并行） |
| 计算资源仍然共享，不必按 pod 复制整套 | 路由成为关键路径：Sorting Hat 错了，请求就落到错 pod |
| 灾备、发布、扩容都作用于同一个单元 | 单元边界（"哪些 shop 在哪个 pod"）需要长期治理 |
| 新增 pod 不会干扰既有 pod | 应用必须真正做到"一次只连一个 pod"，这是开发纪律问题 |

对自建多租户系统的三条可操作建议：

1. **先定义工作单元，再谈分片**。如果一次请求可以合法地碰 N 个分片，分片并不会改善可用性。
2. **把"路由"当成产品**：规则、header、失败回退、灰度迁移都需要有 owner，否则它是新的单点。
3. **灾备单位 ≤ 故障域单位**。能搬的最小单元越小，越敢频繁演练；不演练的灾备等于没有。

<details markdown="1">
<summary>English</summary>

The article does not disclose pod counts, Sorting Hat's rules, Pod Mover internals (deferred to later
posts), or how platform-wide cross-pod queries are handled. Read those gaps as such. The transferable
lessons: define the unit of work before sharding; treat routing as a product with an owner; and keep
the disaster-recovery unit no larger than the failure domain, small enough to rehearse often.

</details>

## 六、和本站其它架构笔记的关系

- [GitLab 架构剖析](/learning/gitlab/) —— 另一种切法：按**领域**切（DDD / 整洁架构），而不是按**租户与故障域**切。两者可以叠加：先分 pod（运维边界），再在 pod 内分领域（代码边界）。
- [从 Ruby 到 Rails 的五层桥](/posts/ruby-to-rails-gap/) —— 这类改造最终落在应用代码里：连接选择、job 归属、不能跨 pod 的查询，都是 Rails 层的纪律。

## 参考

- 原文：<https://shopify.engineering/a-pods-architecture-to-allow-shopify-to-scale>
