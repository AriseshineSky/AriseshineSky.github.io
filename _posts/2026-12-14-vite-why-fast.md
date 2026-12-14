---
title: "为什么 Vite 快：依赖预构建 + 按需 ESM"
date: 2026-12-14 09:00:00 -0600
categories: [vite, basics]
tags: [vite, esm, esbuild, rolldown, hmr, pre-bundling, build-tools]
description: >-
  Vite 的快不是"编译更快"，而是把 dev 的工作拆成两半：依赖用原生工具一次性预构建，源码按请求逐个转换。
  本文按官方 Why Vite / Dep Pre-Bundling 两页拆开这套设计，给出三处延迟（冷启动、首次请求、HMR）各自的成因，
  以及 8.0 把 esbuild + Rollup 双管线合并成 Rolldown 单管线之后的差别。
---

> 素材：[Why Vite](https://vite.dev/guide/why)、[Dependency Pre-Bundling](https://vite.dev/guide/dep-pre-bundling)、[Announcing Vite 8](https://vite.dev/blog/announcing-vite8)（访问日期 2026-12-14）。

先破一个常见的误解：Vite 的 dev server 并不比 Webpack "编译得更快"，它**根本不编译整个应用**。官方文档把这套设计写成两半：

- **依赖**（很少变的库）用原生工具**一次性预构建**，之后直接给；
- **源码**（你天天改的部分）**按需**用原生 ESM 提供给浏览器，Vite 只在文件被请求时转换它。

于是"启动时间"这件事几乎消失了——浏览器要哪个模块，就请求哪个模块，服务器现转现给。

## TL;DR

- 打包式 dev server：**整个应用先打完才能服务**，应用越大等得越久；Vite 的 ESM dev server 是**请求驱动**的。
- 预构建解决两件事：**CJS/UMD 转 ESM**（含对 React 这类动态导出做命名导入分析），以及**把内部模块很多的库合成一条请求**。文档给的例子：`lodash-es` 有 600+ 内部模块，预构建前一次 `import { debounce }` 会触发 600+ 个 HTTP 请求。
- 预构建**只发生在 dev**；生产仍然要打包——因为嵌套 import 的额外往返在真实网络上不划算。
- 缓存不存在时，Vite 会**爬源码里的 bare import** 作为入口；服务启动后再遇到新依赖，会**重新预构建并刷新页面**。所以第一次点进某个页面时看到一次 reload 是正常的。
- monorepo 里**被 link 的包按源码处理**（不预构建），要求它导出 ESM；否则要显式写进 `optimizeDeps.include`。
- 8.0 把 dev 的 esbuild 和 build 的 Rollup 合并成 **Rolldown + Oxc**，官方口径是构建快 10–30×；插件 API 保持兼容。

<details markdown="1">
<summary>English</summary>

Vite's dev server is not a *faster compiler* — it **does not compile the app at all**. The docs split the work in two: dependencies (rarely changing) are **pre-bundled once** with native tooling, and source code is served **on demand** over native ESM, transformed one file at a time as the browser asks for it. Startup time nearly disappears because there is nothing to finish before serving.

- Bundle-based dev servers bundle the whole app before serving; Vite's ESM server is request-driven.
- Pre-bundling does two jobs: **CJS/UMD → ESM** (including named-import analysis for libraries like React), and **collapsing libraries with many internal modules into one request** — the docs' example: `lodash-es` has 600+ modules, so one `import { debounce }` would fire 600+ HTTP requests.
- Pre-bundling is **dev only**; production still bundles, because nested imports cost extra round trips on real networks.
- With no cache, Vite **crawls your source for bare imports** as entry points; if a new dependency shows up after startup it **re-runs pre-bundling and reloads**. One reload on first visit is normal.
- In monorepos, **linked packages are treated as source** (not bundled) and must be ESM; otherwise add them to `optimizeDeps.include`.
- 8.0 merges esbuild (dev) and Rollup (build) into **Rolldown + Oxc**, claimed 10–30× faster builds, with a compatible plugin API.

</details>

## 一、三处延迟，三套成因

调优之前先分清你在抱怨哪一处，因为它们由不同机制决定：

| 症状 | 实际发生的事 | 相关机制 |
| --- | --- | --- |
| 冷启动几秒到几十秒 | 首次跑依赖预构建（`node_modules/.vite` 缓存没有或失效） | 预构建入口爬取 + 原生打包器速度 |
| 启动很快，但第一次进某个路由卡一下 | 该路由的源码模块被逐个请求并转换 | 按需转换；单文件大小与插件数量 |
| 改一行，整个页面刷新而不是局部更新 | HMR 边界断了（组件没接 HMR，或状态无法保留） | HMR over ESM 的边界传播 |
| 第一次 import 某个库时页面整体 reload | 发现新依赖，重新预构建 | 自动依赖发现 + reload |
| monorepo 里改了被 link 的包，dev 里不生效 | linked dep 被当源码，缓存的是旧解析结果 | 预构建不处理 linked dep，需 `optimizeDeps.include` |

这张表的价值在于：**"Vite 慢"几乎从来不是 Vite 的问题，而是某一格被填满了**。比如冷启动慢，八成是某个库内部模块上千个（预构建要多花时间）；
首次路由慢，八成是插件链在 `transform` 里做了重活。

<details markdown="1">
<summary>English</summary>

Before tuning, identify which latency you mean — they have different causes: cold start (first pre-bundling, `node_modules/.vite` cache missing or invalid); first navigation (source modules requested and transformed one by one); full reload instead of HMR (a broken HMR boundary); a page reload the first time you import a library (new dependency discovered, pre-bundling re-runs); and a linked monorepo package that doesn't update in dev (it is treated as source, so cached resolution wins unless you add it to `optimizeDeps.include`).

The point of the table: "Vite is slow" is almost never Vite — it's one of these cells being filled in.

</details>

## 二、预构建到底解决什么

文档把目的写成两条，都值得记住，因为它们解释了后面所有的坑。

**1. CommonJS / UMD 兼容。** dev 阶段浏览器只认 ESM，所以 CJS 依赖必须转。转换时 Vite 会做**智能导入分析**，让 `import React, { useState } from 'react'` 这种命名导入在 CJS 模块里也能工作——即使导出是动态赋值的。

**2. 请求数。** 有些包把 ESM 拆成很多小文件，彼此互相 import。`lodash-es` 有 600+ 个内部模块，浏览器会同时发 600+ 个请求：服务器扛得住，但浏览器侧的连接数会拥堵，页面反而更慢。预构建把它们合成一个模块，一次请求搞定。

这两条合起来就是"**dev 只做一次、之后免费**"的模型：预构建结果缓存在 `node_modules/.vite`，命中缓存时启动几乎无成本；`package.json`、lockfile 或 `optimizeDeps` 配置变化会让缓存失效。

<details markdown="1">
<summary>English</summary>

Two purposes, both worth remembering because they explain every later gotcha. **CJS/UMD compatibility**: the dev browser only speaks ESM, so CJS dependencies must be converted, with smart import analysis so named imports work even when exports are assigned dynamically. **Request count**: some packages ship ESM as many small interlinked files — `lodash-es` has 600+ modules, so the browser fires 600+ requests at once; the server copes, the browser congests. Pre-bundling collapses them into one module and one request.

Together that is the "**pay once in dev, then free**" model: results are cached in `node_modules/.vite`, and `package.json`, the lockfile or `optimizeDeps` changes invalidate it.

</details>

## 三、什么时候打包仍然必须

dev 里不打包不等于不需要打包。官方说得直白：**嵌套 import 在网络上的额外往返让 unbundled 在生产不可行**——一个页面可能要几百个请求，HTTP/1.1 下更是灾难。
所以生产仍然是"打包 + tree-shake + 压缩"，只是打包器换了：

- 2.0–7.x：dev 用 **esbuild** 做预构建与 TS/JSX 转换，build 用 **Rollup** 做打包与优化；
- 8.0 起：**Rolldown**（Rust）负责打包，**Oxc** 负责解析/转换/压缩，两条管线并成一条。

双管线的代价官方也写了：两套转换行为、两套插件系统、越来越厚的胶水代码，以及"修好一边、另一边又不一致"的边界情况。合并之后不只是快，**行为也一致了**——同一份插件在 dev 与 build 走同一条路径。

<details markdown="1">
<summary>English</summary>

Not bundling in dev doesn't mean bundling is unnecessary: the docs are explicit that **extra round trips from nested imports make unbundled output impractical in production** — a page can need hundreds of requests. Production still bundles, tree-shakes and minifies; only the bundler changed. 2.0–7.x used **esbuild** for dev transforms and **Rollup** for builds; from 8.0, **Rolldown** (Rust) bundles while **Oxc** parses, transforms and minifies, and the two pipelines become one.

The docs also name the cost of the dual setup: two transform behaviours, two plugin systems, thickening glue code, and edge cases where fixing one side broke the other. Merging is not only faster — **behaviour is now consistent**, and the same plugin takes the same path in dev and build.

</details>

## 四、版本脉络：两条管线怎么合成一条

| 版本 | 日期 | 里程碑 |
| --- | --- | --- |
| 2.0.0 | 2021-02-16 | 确立 dev/build 双管线（esbuild + Rollup） |
| 3.0.0 | 2022-07-13 | SSR 与构建能力稳定，框架生态开始围绕 Vite 建设 |
| 4.0.0 | 2022-12-09 | dev/build 继续加速，插件生态爆发 |
| 5.0.0 | 2023-11-16 | 现代浏览器基线，性能继续提升 |
| 6.0.0 | 2024-11-26 | 实验性 **Environment API**，面向框架作者 |
| 7.0.0 | 2025-06-24 | `rolldown-vite` 作为增量试用包；Vite DevTools 立项 |
| 8.0.0 | 2026-03-12 | Rolldown 成为唯一打包器，构建快 10–30×，插件兼容 |

版本日期取自 npm registry 的 `time` 字段；8.x 的最新版本是 8.4.3（2026-12-14）。

<details markdown="1">
<summary>English</summary>

Version dates come from the npm registry `time` field; the latest 8.x is 8.4.3 (2026-12-14). The arc is simple: 2.0 established the dual pipeline, 3.x–5.x stabilised SSR and the ecosystem, 6.0 introduced the experimental Environment API for framework authors, 7.0 shipped `rolldown-vite` as an opt-in package, and 8.0 made Rolldown the only bundler.

</details>

## 五、一套心智模型

把 dev 和 build 当成两个不同的编译器，而不是同一个工具的两个模式：

| | dev | build |
| --- | --- | --- |
| 输入 | 浏览器请求的单个模块 | 入口 HTML/JS 出发的整张图 |
| 依赖处理 | 预构建（一次，缓存） | 正常打包 + tree-shake |
| 转换时机 | 请求到来时（懒） | 全量（可能并行） |
| 输出 | 每个模块一个响应 + HMR 补丁 | chunk 文件 + asset + manifest |
| 失败表现 | 页面里某个 import 报错 | 构建期报错，产物不生成 |

记住这张表，第 2 章（插件在两边各被调用几次）和第 3 章（target 与 chunk）就有了落点。

<details markdown="1">
<summary>English</summary>

Treat dev and build as two different compilers rather than two modes of one tool: dev input is one module per request with pre-bundled dependencies and lazy transforms; build input is the whole graph from the entry, bundled and tree-shaken, producing chunks, assets and a manifest. Failures differ too — dev surfaces an import error in the page, build fails before emitting output. Keeping this table in mind is what makes chapter 2 (how often hooks run) and chapter 3 (target and chunking) land.

</details>

## 要做什么

| 场景 | 动作 |
| --- | --- |
| 冷启动慢 | 看 `node_modules/.vite` 是否频繁失效；把体积大、内部模块多的库显式写进 `optimizeDeps.include` |
| 首次进某路由卡 | 数一下该路由的模块数与 `transform` 插件数；确认没有插件在 transform 里做全量 AST 分析 |
| 新依赖导致整页 reload | 正常现象（自动发现）；想避免就提前 `optimizeDeps.include` |
| monorepo linked dep 不热更 | 确认该包导出 ESM；必要时加入 `optimizeDeps.include`，或改用 `optimizeDeps.exclude` 的语义 |
| 升级到 8 之后插件报错 | 先看插件是否用了 `moduleParsed` 或依赖 Rollup 特有的输出阶段耦合（见第 2 章） |

<details markdown="1">
<summary>English</summary>

| Situation | Action |
| --- | --- |
| Slow cold start | Check whether `node_modules/.vite` invalidates constantly; add large, many-module libraries to `optimizeDeps.include` |
| First navigation stalls | Count modules on that route and `transform` plugins; make sure none does a full AST analysis |
| A new dependency triggers a full reload | Expected (auto discovery); pre-declare it in `optimizeDeps.include` to avoid it |
| Linked monorepo package doesn't hot-update | Confirm it exports ESM; add it to `optimizeDeps.include` if needed |
| A plugin breaks after upgrading to 8 | Check for `moduleParsed` or Rollup-specific bundle/output coupling (see chapter 2) |

</details>

## 参考

- [Why Vite](https://vite.dev/guide/why)，vite.dev（访问 2026-12-14）：双段式设计、ESM dev server、双管线合并动机。
- [Dependency Pre-Bundling](https://vite.dev/guide/dep-pre-bundling)，vite.dev（访问 2026-12-14）：两个目的、自动发现、monorepo linked deps。
- [Announcing Vite 8](https://vite.dev/blog/announcing-vite8)，2026-03-12：Rolldown 唯一打包器、10–30× 构建、插件兼容。
- [Announcing Vite 7](https://vite.dev/blog/announcing-vite7)，2025-06-24；[Announcing Vite 6](https://vite.dev/blog/announcing-vite6)，2024-11-26。
- 版本日期：npm registry `vite` 包的 `time` 字段。
