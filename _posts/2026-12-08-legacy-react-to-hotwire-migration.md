---
title: "把 React 前端迁到 Hotwire：HalalBooking 的增量切法与它推翻的偏见"
date: 2026-12-08 17:00:00 +0800
categories: [rails-talks, hotwire]
tags: [rails-talks, railsworld, hotwire, turbo-frames, migration, react, halalbooking]
description: >-
  Radan Skoric 讲 HalalBooking 如何从以 React 为中心的栈迁到 Hotwire：不搞大爆炸重写，用 Turbo
  Frames 一块块替换，渲染逻辑搬回服务端，开发体验与性能同时变好。这篇把"增量切法"的判据、
  Turbo Frames 的用法与迁移顺序整理成可复用的清单。
---

> 本栏目第 4 篇 · 素材：[Lessons from Migrating a Legacy Frontend to Hotwire](https://www.youtube.com/watch?v=kWFYc6qrXIo)，Rails World 2025，Radan Skoric，22:58。
> 专栏导航：[Rails World 精读](/learning/rails-talks/)。

"Hotwire 只适合新项目"是社区里流传最广的偏见之一。这场 talk 是它的直接反例：一个以 React 为中心
的成熟前端，被**一块一块**换成了 Hotwire，而且迁移后开发体验和性能都变好了。关键不在"Hotwire 好"，
而在**迁移的单位选对了**——不是"换框架"，而是"把某个区域的渲染权从客户端交回服务端"。

## TL;DR

- 迁移单位是**页面里的一个区域**（property 的可用性、搜索结果里的某一项），不是整个应用。
- **Turbo Frames 是主武器**：它把"一块 HTML"嵌进页面，按需向服务端要新的那一块；这正好对应 React 里"组件各自取数"的结构。
- 渲染、排序、呈现的逻辑都留在服务端；前端只负责把 HTML 放到位——这是迁移后 DX 变好的原因。
- 已经存在"React 组件消费服务端 HTML"的用法，说明这条路在业务上早已被验证，迁移只是**扩大比例**。
- 结果是双升（DX + 性能），但也保留了真实世界的复杂度：同一个页面在移动 App 的 WebView 里可能有额外要求（例如插入评分横幅）。

<details markdown="1">
<summary>English</summary>

- The unit of migration is a **region of a page** (a property's availability, one search result), not the whole app.
- **Turbo Frames are the main tool**: a frame embeds a piece of HTML and fetches a fresh copy on demand — which maps directly onto "components fetch their own data" in React.
- Rendering, ordering and presentation logic move back to the server; the front end just places HTML. That is why DX improved.
- The app already had React components consuming server-rendered HTML, which validated the approach; the migration just raised the proportion.
- Both DX and performance improved, while real-world complexity remained (the same page inside a mobile WebView can need extra chrome, e.g. a rating banner).

</details>

## 一、迁移的单位：一块区域，而不是一个应用

React 前端的典型形状是"每个组件自己取 JSON、自己渲染"。Hotwire 的对应物是 **Turbo Frame**：

```erb
<%# 搜索结果里的一个 property：先把外壳渲染出来，可用性稍后再取 %>
<%= turbo_frame_tag dom_id(property, :availability),
      src: property_availability_path(property),
      loading: :lazy do %>
  <p class="text-muted">正在查询房态…</p>
<% end %>
```

```erb
<%# property_availability 这个 action 只渲染"那一块" %>
<%= turbo_frame_tag dom_id(@property, :availability) do %>
  <% if @property.available? %>
    <%= render "properties/price", property: @property %>
  <% else %>
    <p>暂不可订</p>
  <% end %>
<% end %>
```

演讲里描述的迁移方式就是这样做：**一个 property 的可用性**、**结果列表里的某一项**，先包成 frame，
让服务端渲染这一块；页面其余部分不动。等这一块稳定了，再迁下一块。

| React 里的东西 | Hotwire 里的对应物 |
| --- | --- |
| 组件自己 `fetch` JSON | Turbo Frame 的 `src` 向服务端要 HTML |
| 组件的 loading / error 状态 | frame 里的占位内容 + 服务端返回的分支 |
| 条件渲染 | ERB 里的 `if/else`（逻辑在服务端） |
| 局部状态（展开/收起） | Stimulus controller（只做交互，不做取数） |
| 全局 store | 尽量消灭：状态回到 URL 与服务端 |

<details markdown="1">
<summary>English</summary>

Wrap one region in a `turbo_frame_tag` with `src` and `loading: :lazy`, and have that action render only
the inner HTML. The rest of the page does not move. Map each React concept to its Hotwire counterpart:
component fetch → frame `src`, loading/error state → placeholder plus server branches, conditional
rendering → ERB conditionals, local UI state → a Stimulus controller, global store → URL and server state.

</details>

## 二、为什么 DX 与性能会同时变好

| 变化 | 机制 |
| --- | --- |
| 少一层数据契约 | 不再维护"JSON schema + 客户端渲染"两套逻辑 |
| 少一次往返 | 服务端直接给 HTML，不必先拿 JSON 再渲染 |
| 状态更少 | 排序、分页、筛选放进 URL，刷新/回退都能复现 |
| 缓存更容易 | HTML 片段可以按 URL 缓存，JSON 接口通常不行 |
| 调试更直接 | 出问题看服务端日志与模板，而不是浏览器里的 store |

这也解释了为什么"性能变好"不是魔法：**把 N 次 JSON 请求 + 客户端渲染，换成一次 HTML 片段请求**，
首屏与服务端渲染的路径都变短了。

<details markdown="1">
<summary>English</summary>

DX and performance improved for structural reasons: one data contract instead of two, one round trip
instead of fetch-then-render, less client state (URL as state), cacheable HTML fragments, and debugging in
server logs instead of a browser store.

</details>

## 三、要做什么

| 场景 | 动作 |
| --- | --- |
| 想在现有 React 应用里试 Hotwire | 选一个"取数 + 渲染"的小区域，包成 lazy frame，服务端只渲染那一块 |
| 需要交互（展开、切换 tab） | 用 Stimulus，不要让它取数据；数据仍由 frame/请求带来 |
| 想按 URL 复现页面状态 | 把筛选/排序/分页放进 query string，服务端渲染对应 HTML |
| 迁移停滞 | 按"区域"列清单，一次只迁一块，每块都能独立回滚 |
| 页面还要在移动 App 的 WebView 里用 | 把额外 chrome（横幅、返回行为）当需求写进模板，别假设只有浏览器 |

## 参考

- 演讲：<https://www.youtube.com/watch?v=kWFYc6qrXIo>
- 本站：[Hotwired Turbo 学习总结](/posts/hotwired-turbo-learning/) · [从 Ruby 到 Rails 的五层桥](/posts/ruby-to-rails-gap/)
