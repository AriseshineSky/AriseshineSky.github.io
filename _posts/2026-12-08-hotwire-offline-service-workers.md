---
title: "Hotwire 离线：service worker 能做什么，以及在 Hotwire Native 里踩了什么坑"
date: 2026-12-08 16:00:00 +0800
categories: [rails-talks, hotwire]
tags: [rails-talks, railsworld, hotwire, service-worker, pwa, offline, 37signals]
description: >-
  Rosa Gutiérrez（37signals）讲 Hotwire 最被要求的功能：离线。从"只缓存一个离线页"的最小
  service worker 开始，到 Hotwire Native 里自定义请求头、缓存版本与部署的坑，以及她给出的
  "先小步、再加一层"的推进方式。
---

> 本栏目第 3 篇 · 素材：[Offline Mode to Hotwire with Service Workers](https://www.youtube.com/watch?v=aeIb3sa3D3M)，Rails World 2025，Rosa Gutiérrez，29:35。
> 专栏导航：[Rails World 精读](/learning/rails-talks/)。

离线是 Hotwire 社区喊得最久的需求，但这场 talk 没有画大饼：它先讲清 **service worker 的模型**，
再诚实地说"哪些做法在 Hotwire Native 里不成立"，最后给出他们认为可行的推进顺序。对正在考虑
"要不要做离线"的团队，这场的价值在于**它把成本摆在了前面**。

## TL;DR

- service worker 是**跑在后台线程的脚本**，没有 DOM、没有同步 API；能力来自事件：`install` / `fetch` / 同步与推送。
- 它的生命周期（安装 → 激活 → 接管）保证了"不会同时跑两个版本"，这也是部署时必须处理的点。
- **最小可用版本**：只拦截 GET，网络失败时返回缓存的离线页——先上线、再迭代。
- Hotwire Native 里，WebView 发出的请求**不是普通浏览器请求**：自定义 header、缓存语义、版本更新都要单独处理，这是主要的坑。
- 她的推进方式是"先小步拿到真实反馈，再往上加一层"，而不是一次性做完整离线。

<details markdown="1">
<summary>English</summary>

- A service worker is a background script with no DOM and no synchronous APIs; its power comes from events (`install`, `fetch`, sync, push).
- Its lifecycle (install → activate → claim) guarantees you never run two versions at once — which is exactly what makes deployment tricky.
- The minimal viable version intercepts GETs and serves a cached offline page on network failure: ship that first, iterate later.
- Inside Hotwire Native, WebView requests are not ordinary browser requests: custom headers, cache semantics and version updates each need handling — that is where the gotchas live.
- Her approach: start small, get real feedback, then add a layer.

</details>

## 一、先搞清 service worker 的模型

```js
// 最小可用的离线页：install 时缓存一页，fetch 失败时回退
self.addEventListener("install", (event) => {
  event.waitUntil(caches.open("v1").then((c) => c.add("/offline.html")));
});
self.addEventListener("fetch", (event) => {
  event.respondWith(fetch(event.request).catch(() => caches.match("/offline.html")));
});
```

三个限制决定了它的用法：

| 限制 | 后果 |
| --- | --- |
| 跑在后台线程，**没有 DOM** | 不能直接改页面，只能改响应 |
| 只对**注册它的作用域**生效 | 路径与 scope 要一次设计对 |
| 生命周期保证"同一时刻只有一个版本在接管" | 发布新版本要处理 `skipWaiting` / `clients.claim` 与刷新的时机 |

演讲里强调的一点是：这套模型让"offline first"成为可能，但**也意味着你必须在部署时考虑
'用户现在跑的是哪个版本'**——这不是缓存策略问题，是发布流程问题。

<details markdown="1">
<summary>English</summary>

The model dictates the usage: no DOM (you rewrite responses), scope-limited registration, and a lifecycle
that guarantees a single active version — which turns "which version is the user running" into a release
process question, not just a caching question.

</details>

## 二、在 Hotwire Native 里，坑在哪

| 坑 | 表现 | 处理 |
| --- | --- | --- |
| WebView 请求带自定义 header | service worker 里的判断/缓存键与浏览器不同 | 服务端也要配合识别（她提到需要 server-side 改动） |
| 缓存与版本 | 用户在 App 里长期拿到旧页面 | 版本号进缓存名 + 部署时失效策略 |
| 请求不走"普通浏览器路径" | 某些拦截行为不生效或行为不一致 | 逐个场景验证，而不是假设与 PWA 相同 |
| 调试困难 | 没有浏览器 DevTools 的便利 | 先在最简单的 PWA 场景跑通，再进 Native |

演讲的态度很明确：service worker 在 PWA 里是成熟工具，**在 Hotwire Native 里"到处是坑"**。
她把"什么有效、什么无效"分开讲，而不是给一个"可以这样做"的结论。

<details markdown="1">
<summary>English</summary>

Inside Hotwire Native the differences bite: WebView requests carry custom headers (so cache keys and
matching differ, and the server has to cooperate), versions can go stale for a long time, request paths
are not the ordinary browser path, and debugging is harder without DevTools. Verify per scenario instead
of assuming PWA behaviour transfers.

</details>

## 三、要做什么

| 场景 | 动作 |
| --- | --- |
| 只想"断网时有礼貌的页面" | 上面那段 20 行 service worker，先上线 |
| 想缓存部分页面 | 按 scope 划分 + 版本化缓存名；先测"部署后用户多久看到新版本" |
| 跑在 Hotwire Native 里 | 先确认 WebView 请求的 header/缓存行为，再决定拦哪些 |
| 需要后台同步 | 用 `sync` 事件，但先想清冲突解决（服务端仍是唯一真相） |
| 追求完整离线写操作 | 这是最大的一步：队列、冲突、幂等都要设计，别从这一步开始 |

## 参考

- 演讲：<https://www.youtube.com/watch?v=aeIb3sa3D3M>
- 本站：[Hotwired Turbo 学习总结](/posts/hotwired-turbo-learning/) · [Hotwire Native 精读](/posts/hotwire-native-ship-to-app-stores/)
