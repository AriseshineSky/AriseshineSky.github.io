---
title: "Hotwire Native：把已有的 Rails 页面装进 App Store，而不是重写一遍"
date: 2026-12-08 15:00:00 +0800
categories: [rails-talks, hotwire]
tags: [rails-talks, railsworld, hotwire-native, ios, android, turbo, bridge-components]
description: >-
  Joe Masilotti 的 Day 1 keynote：Hotwire Native 用原生外壳 + WebView 承载你的 Rails 页面，
  业务逻辑留在服务端，改 Rails 代码可以绕开 App Store 审核。本文拆开三个机制：原生外壳与
  WebView 的分工、path configuration 的远程路由规则、bridge components 如何把原生能力接进页面。
---

> 本栏目第 2 篇 · 素材：[Hotwire Native — A Rails Dev's Secret Tool for Building Mobile Apps](https://www.youtube.com/watch?v=VbMt_4STWIo)，Rails World 2025，Joe Masilotti，45:52。
> 专栏导航：[Rails World 精读](/learning/rails-talks/)。

这场 keynote 的立场很直接：**Rails 开发者不需要变成移动开发者**。Hotwire Native 给你一个原生外壳
（iOS / Android），里面装一个 WebView 渲染你现有的 Rails 页面；业务逻辑、渲染、路由都还在服务端。
它要解决的不是"WebView 能不能用"，而是"什么时候必须离开 WebView"——所以真正值钱的是边界：
哪些页面留在 WebView、哪些做成原生屏、哪些用 bridge 修补。

演讲里有一句判断标准值得先记住：**原生能力用于"最高保真与最高性能的屏"**（地图、3D、游戏、
系统 SDK），其余尽量留在 WebView；而**只要改动只发生在 Rails 侧，就可以绕过 App Store 审核**。

## TL;DR

- Hotwire Native = **原生外壳 + WebView**：页面仍是 Rails 渲染的 HTML，导航由原生接管（返回手势、tab bar、模态）。
- **path configuration** 是一份由服务端下发的 JSON：用 URL pattern → properties 决定某个路径在 App 里怎么表现（push / modal / replace、能否下拉刷新）。
- 需要在 WebView 之上加原生 UI（导航栏按钮、表单提交按钮、菜单）时用 **bridge components**：Stimulus controller + 原生组件（Swift / Kotlin）通过消息通信，而不是把整页重写成原生。
- 一旦原生化，就要为 **App Store 审核**付一次成本；之后只改 Rails 就能持续发版。
- 反面清单同样重要：PWA 在 iOS 上会遇到 cookie 被清、推送不可靠、几乎没有发现渠道——这是选原生外壳的真实理由。

<details markdown="1">
<summary>English</summary>

- Hotwire Native is a **native shell plus a WebView**: pages are still HTML rendered by Rails, while navigation (back gestures, tab bar, modals) is native.
- **Path configuration** is server-provided JSON: URL patterns map to properties that decide how a path behaves in the app (push / modal / replace, pull-to-refresh).
- For native UI *around* the web content (nav bar buttons, form submit buttons, menus) use **bridge components**: a Stimulus controller and a native component (Swift / Kotlin) exchange messages instead of rewriting the whole screen.
- Going native costs one App Store review cycle; afterwards Rails-only changes ship without review.
- The negative list matters too: PWAs on iOS lose cookies, get unreliable push, and have no discovery — the real reason for a thin native shell.

</details>

## 一、分工：原生外壳负责什么，WebView 负责什么

```text
┌─────────────── 原生外壳（Swift / Kotlin）───────────────┐
│  导航栈、返回手势、tab bar、模态呈现、系统集成（推送/NFC）│
│  ┌──────────────── WebView ────────────────┐            │
│  │  Rails 渲染的 HTML（Turbo Drive 接管导航）│            │
│  └─────────────────────────────────────────┘            │
└─────────────────────────────────────────────────────────┘
```

演讲里的取舍是分层的：

| 需求 | 做法 |
| --- | --- |
| 普通页面、列表、详情、表单 | 留在 WebView（Rails 渲染，改代码即上线） |
| 需要原生导航体验（滑回、tab bar、模态） | 原生外壳接管导航，页面仍是 HTML |
| 需要一点原生 UI（导航栏按钮、提交按钮、菜单） | bridge component 按需补 |
| 最高保真 / 最高性能（地图、3D、游戏、系统 SDK） | 整屏原生（演讲里 Hey 的主屏与全屏地图就是例子） |

**判据**：如果这一屏的价值来自"原生 API 或渲染性能"，才值得整屏原生；否则 WebView + 导航外壳
能拿到 90% 的体验，而成本是零重写。

<details markdown="1">
<summary>English</summary>

Layer the decision: ordinary pages stay in the WebView; navigation chrome (back swipe, tab bar, modals) is
native; a little native UI is added with bridge components; only screens whose value is native APIs or
rendering performance (maps, 3D, games, system SDKs) become fully native screens.

</details>

## 二、path configuration：服务端下发的路由规则

App 里"某个 URL 该 push 还是以模态打开"不该硬编码在客户端。Hotwire Native 的做法是让
**服务端下发一份 JSON**，App 启动时拉取、运行时按规则匹配：

```json
{
  "settings": {},
  "rules": [
    { "patterns": ["/new$", "/edit$"],
      "properties": { "context": "modal", "pull_to_refresh_enabled": false } },
    { "patterns": ["/photos/\\d+$"],
      "properties": { "context": "default", "pull_to_refresh_enabled": true } }
  ]
}
```

三个要点：

1. **pattern 匹配的是路径**（带正则语义），properties 决定呈现方式与交互能力；
2. 这份 JSON 由 Rails 侧提供（一个普通 controller 就行），所以**改 App 行为可以不发版**；
3. 它同时是"深链"的落点：外部 `deep link URI` 进来，也按同一套规则决定落在哪个页面、怎么呈现。

演讲里提到这是"远程配置 App 行为"的机制——把"哪个页面怎么打开"从客户端挪到服务端，和 Hotwire
把渲染挪到服务端是同一个思路。

<details markdown="1">
<summary>English</summary>

Path configuration is a JSON document served by your Rails app: `rules` match URL patterns and assign
properties such as `context` (default/modal) and `pull_to_refresh_enabled`. Because the server owns it,
app behaviour changes without a release, and deep links resolve through the same rules.

</details>

## 三、bridge components：在 WebView 之上加原生 UI

"整屏原生"太贵、"纯 WebView"又缺一点原生感时，用 bridge component。它由三块拼成：

```text
Stimulus controller（Web 侧）  ←→  bridge（消息通道）  ←→  Swift / Kotlin 组件（原生侧）
        connect() 时注册                                      渲染导航栏按钮 / 菜单 / 提交按钮
```

- Web 侧就是一个普通 Stimulus controller，`connect()` 时向原生侧登记自己；
- 原生侧用 Swift / Kotlin 实现对应的 UI（导航栏右侧按钮、下拉菜单、表单的提交按钮）；
- 两侧通过消息通信，Web 侧发"我现在需要什么"，原生侧回"用户点了"。

演讲者说这是他最兴奋的部分，理由很实在：**它把"加一点原生"的粒度从"整屏"降到"一个控件"**，
而且不需要放弃服务端渲染。

<details markdown="1">
<summary>English</summary>

A bridge component is a Stimulus controller plus a native component (Swift/Kotlin) talking over the
bridge. It registers on `connect()` and lets you add one native control — nav bar button, menu, submit
button — without turning the whole screen native.

</details>

## 四、要做什么

| 场景 | 动作 |
| --- | --- |
| 已有 Rails 应用想上架双端 | 先用官方模板跑通一个 WebView 页面，再决定要不要 tab bar / 模态 |
| 某个路径在 App 里应是模态 | 在服务端 path configuration 里给该 pattern 设 `"context": "modal"` |
| 需要原生"提交"按钮 | 写一个 bridge component，iOS 用 Swift、Android 用 Kotlin，各一份 |
| 想要纯 PWA（不上架） | 先接受代价：iOS 上 cookie 可能被清、推送不可靠、无商店发现渠道 |
| 只有 Rails 代码改动 | 直接发布，不需要走审核（前提：没碰原生代码） |

## 参考

- 演讲：<https://www.youtube.com/watch?v=VbMt_4STWIo>
- 官方文档与 bridge components 示例：<https://hotwired.dev/native> · <https://bridgecomponents.dev>
- 本站：[Hotwired Turbo 学习总结](/posts/hotwired-turbo-learning/)（Drive / Frames / Streams 是这套外壳里的 Web 半场）
