---
title: "Vite 插件系统：一套插件同时跑 dev 和 build 的代价与规矩"
date: 2026-12-14 09:05:00 -0600
categories: [vite, plugins]
tags: [vite, plugins, rolldown, rollup, hmr, virtual-modules, build-tools]
description: >-
  Vite 的插件接口是 Rolldown 的接口加一层 Vite 专有 hooks，所以"写一次、dev/build 都跑"是真的。
  但两边调用次数完全不同：moduleParsed 在 dev 里不会调用，输出阶段的 hook 也不跑。本文给出 dev 的调用时机表、
  Vite 专有 hooks、enforce 的七段顺序，以及一个虚拟模块插件的完整写法。
---

> 素材：[Plugin API](https://vite.dev/guide/api-plugin)（访问 2026-12-14）、[Announcing Vite 8](https://vite.dev/blog/announcing-vite8)（2026-03-12）。
> 前置：[为什么 Vite 快](/posts/vite-why-fast/)——dev 是请求驱动的，这一章的调用次数全部由这一点决定。

官方文档第一句就说清了定位：**Vite 插件在 Rolldown 的插件接口上加了几个 Vite 专有选项，因此一份插件可以同时用在 dev 和 build**。
听起来是"写完就不用管"，实际上最容易踩的坑恰好在这里——**同一套 hooks，在 dev 和 build 里的调用次数和时机完全不同**。

## TL;DR

- dev 阶段 Vite 会创建**插件容器**，按 Rolldown 的方式调用构建 hooks：`options` / `buildStart` 只在启动时一次，`resolveId` / `load` / `transform` **每个模块请求各一次**。
- dev 里**不会**调用 `moduleParsed`（Vite 避免整棵 AST 解析）；输出阶段的 hooks（除 `closeBundle`）也不调用。
- Vite 专有 hooks 有七个：`config`、`configResolved`、`configureServer`、`configurePreviewServer`、`closeServer`、`closePreviewServer`、`transformIndexHtml`、`handleHotUpdate`（其中 `handleHotUpdate` 处理 HMR）。
- 顺序由 `enforce` 决定，七段：别名 → 用户 `pre` → Vite 核心 → 用户默认 → Vite 构建插件 → 用户 `post` → Vite 构建后（压缩、manifest、报告）。hook 级的先后另由 Rolldown 的 `order` 决定。
- `apply: 'build' | 'serve' | 函数` 控制插件在哪种模式下生效；只在构建期有意义的插件建议直接放 `build.rolldownOptions.plugins`。
- 调试别靠猜：装 `vite-plugin-inspect`，打开 `localhost:5173/__inspect/` 看每个模块的转换链。

<details markdown="1">
<summary>English</summary>

The docs state the positioning in the first sentence: **Vite plugins extend Rolldown's plugin interface with a few extra Vite-specific options, so one plugin works in both dev and build.** That sounds like "write once, forget", and that is exactly where the trap is: **the same hooks are called a different number of times, at different moments, in dev and build.**

- In dev Vite creates a **plugin container** and drives Rolldown's build hooks: `options`/`buildStart` once at startup, `resolveId`/`load`/`transform` **once per module request**.
- `moduleParsed` is **not** called in dev (Vite avoids full AST parses), and neither are the output-generation hooks except `closeBundle`.
- Seven Vite-specific hooks: `config`, `configResolved`, `configureServer`, `configurePreviewServer`, `closeServer`, `closePreviewServer`, `transformIndexHtml`, and `handleHotUpdate` for HMR.
- `enforce` sets plugin order in seven segments; hook-level ordering is a separate `order` attribute managed by Rolldown.
- `apply: 'build' | 'serve' | function` scopes a plugin to one mode; build-only plugins belong in `build.rolldownOptions.plugins`.
- Debug with `vite-plugin-inspect` at `localhost:5173/__inspect/` instead of guessing.

</details>

## 一、dev 的插件容器：什么时候调用几次

官方给的时序可以直接当检查表用：

| 时机 | 被调用的 hooks |
| --- | --- |
| 服务器启动，**一次** | `options`、`buildStart` |
| **每个模块请求** | `resolveId`、`load`、`transform` |
| 服务器关闭 | `buildEnd`、`closeBundle` |
| dev 里**不调用** | `moduleParsed`（避免全量 AST 解析）、输出生成阶段 hooks（除 `closeBundle`） |

这张表能解释很多"为什么在 dev 里没问题、构建时炸"的现象：

- 你在 `moduleParsed` 里做副作用（比如收集导出名）→ dev 完全没跑，build 跑了；
- 你在输出阶段 hook（`renderChunk`、`generateBundle`）里改产物 → dev 没有产物，自然不执行；
- 你在 `transform` 里假设"这个模块只会被转换一次" → dev 里它可能随请求次数变化。

还有一个细节值得记：因为 dev 是**不打包**的，`resolveId` 收到的 `importer` 有时是根 `index.html` 的绝对路径——Vite 没法总是推导出真实引用者。

<details markdown="1">
<summary>English</summary>

The docs' timing table is itself a checklist: `options` and `buildStart` once at startup; `resolveId`, `load` and `transform` on **every module request**; `buildEnd` and `closeBundle` on shutdown; and in dev, `moduleParsed` plus output-generation hooks (except `closeBundle`) are not called at all.

That explains the classic "fine in dev, broken in build" bugs: side effects in `moduleParsed` never run in dev but do at build time; edits in `renderChunk`/`generateBundle` have no dev counterpart because dev has no output; and assuming "this module is transformed once" is unsafe when the count follows requests.

One more detail: because dev is unbundled, `resolveId` sometimes receives the root `index.html`'s absolute path as `importer` — Vite cannot always derive the real importer.

</details>

## 二、Vite 专有 hooks：七个入口

这些 hooks 是 Rollup 没有的，dev 相关的几乎都在这里：

| hook | 用途 | 备注 |
| --- | --- | --- |
| `config` | 在配置被解析前修改它 | `async` + `sequential`，可返回部分配置做深合并 |
| `configResolved` | 拿到**最终**配置，存起来备用 | 只读；适合读 `command`、`isSsrBuild` 等 |
| `configureServer` | 给 dev server 加中间件 | 在内部中间件之前/之后插入是两种效果 |
| `configurePreviewServer` | 给 `vite preview` 加中间件 | 预览的是**构建产物** |
| `closeServer` / `closePreviewServer` | 关闭时清理 | 常用来收尾 watcher、子进程 |
| `transformIndexHtml` | 改写 `index.html` | 注入标签、插入 meta；order 决定注入位置 |
| `handleHotUpdate` | 自定义 HMR 行为 | 想改"哪个模块被热更"时的入口 |

`config` 和 `configResolved` 的分工值得单独说：前者拿的是**原始用户配置**（CLI 选项 + 配置文件合并），可以返回局部配置让它深合并；
后者拿的是**解析后的最终配置**，只读，用来把 `root`、`command`、`mode` 这类东西存进闭包给后面的 hooks 用。**两个都写、别在 `config` 里读最终值**，这是最常见的错误。

<details markdown="1">
<summary>English</summary>

The seven Vite-only hooks cover almost everything dev-related. `config` runs before resolution, is `async` and `sequential`, and may return a partial config for deep merging; `configResolved` receives the **final** read-only config to stash in a closure (`command`, `root`, `isSsrBuild`); `configureServer` and `configurePreviewServer` add middleware to the dev server and to `vite preview` (which serves the **build output**); `closeServer`/`closePreviewServer` clean up; `transformIndexHtml` rewrites `index.html` with order-sensitive injection; and `handleHotUpdate` lets you change which module is hot-updated.

The `config` versus `configResolved` split is the most common source of confusion: the first sees the raw user config and may return a partial one, the second sees the resolved result and must not be written to during `config`.

</details>

## 三、顺序：enforce 的七段

插件数组的顺序不等于执行顺序。`enforce` 把顺序切成七段：

```text
Alias
  → 用户插件 enforce: 'pre'
  → Vite 核心插件
  → 用户插件（无 enforce）
  → Vite 构建插件
  → 用户插件 enforce: 'post'
  → Vite 构建后插件（压缩、manifest、报告）
```

注意两点：这是**插件级**顺序，某个 hook 内部谁先谁后仍由 Rolldown 的 `order`（`pre` / `normal` / `post`）决定；
另外 `apply` 是另一条正交的开关，`apply: 'build'` 的插件在 dev 里根本不进入容器。

一个实用判断：**如果你要"看见原始源码"（比如处理 `?raw`、自定义后缀），就用 `enforce: 'pre'`**；
如果你想"在别人都处理完之后再加工"，才用 `'post'`。默认位置最容易被前一个插件改过的内容误导。

<details markdown="1">
<summary>English</summary>

Array order is not execution order. `enforce` slices it into seven segments: alias → user `pre` → Vite core → user default → Vite build plugins → user `post` → Vite post-build (minify, manifest, reporting). Two notes: this is **plugin-level** ordering, while ordering *within* a hook is the Rolldown `order` attribute (`pre`/`normal`/`post`); and `apply` is an orthogonal switch — an `apply: 'build'` plugin never enters the dev container.

Rule of thumb: use `enforce: 'pre'` when you need to see **original** source (custom extensions, `?raw`-style handling), and `'post'` only when you must run after everyone else. The default slot is the easiest place to be misled by an earlier plugin's output.

</details>

## 四、写一个插件：transform + 虚拟模块

两个最常见的需求，一个是改写已存在的模块，一个是凭空造一个模块。

```js
// vite.config.js
import { defineConfig } from 'vite'

function markdownAsHtml() {
  return {
    name: 'md-as-html',
    enforce: 'pre',                       // 先于其他人看到 .md 原文
    transform(code, id) {
      if (!id.endsWith('.md')) return null
      return {
        code: `export default ${JSON.stringify(code)}`,
        map: null,
      }
    },
  }
}

function buildInfo() {
  const virtualId = 'virtual:build-info'
  const resolvedId = '\0' + virtualId      // \0 前缀：表示这是虚拟模块
  return {
    name: 'build-info',
    resolveId(id) {
      if (id === virtualId) return resolvedId
    },
    load(id) {
      if (id === resolvedId) {
        return `export default ${JSON.stringify({ at: Date.now() })}`
      }
    },
  }
}

export default defineConfig({
  plugins: [markdownAsHtml(), buildInfo()],
})
```

两个要点：`transform` 返回 `null` 表示"不管这个模块"，别返回空字符串（会被当成空模块）；
虚拟模块用 `\0` 前缀是社区约定，能避免被别的插件当成真实文件去 `fs` 读。

<details markdown="1">
<summary>English</summary>

Two everyday cases: rewriting an existing module, and inventing one. In `transform`, return `null` (not an empty string) to mean "not mine". For virtual modules, the `\0` prefix is the convention that stops other plugins from treating the id as a real file; `resolveId` maps the public id to the prefixed one and `load` returns the source.

The `enforce: 'pre'` matters here: a markdown plugin wants the raw file before anything else rewrites it.

</details>

## 五、兼容性：什么时候 Rollup 插件能直接用

官方给了三条判据，满足就能当 Vite 插件用：

1. 不使用 `moduleParsed`；
2. 不依赖 Rolldown 特有选项（例如 `transform.inject`）；
3. bundle 阶段与 output 阶段的 hooks 之间没有强耦合。

反过来，**只对构建有意义的插件**不必伪装成 Vite 插件，放进 `build.rolldownOptions.plugins` 就行——
它的效果等价于 `enforce: 'post'` + `apply: 'build'`。这条对迁移特别有用：老的 Rollup 插件可以先放这里跑起来，再逐步改。

<details markdown="1">
<summary>English</summary>

Three criteria make a Rolldown/Rollup plugin usable as a Vite plugin: it doesn't use `moduleParsed`, doesn't rely on Rolldown-specific options (like `transform.inject`), and doesn't strongly couple bundle-phase hooks to output-phase hooks.

Conversely, build-only plugins don't need to pretend: put them in `build.rolldownOptions.plugins`, which behaves like `enforce: 'post'` plus `apply: 'build'`. That is the pragmatic path when migrating — old Rollup plugins can run there first and be adapted later.

</details>

## 六、调试：看清转换链

插件写错时最省时间的工具是 `vite-plugin-inspect`：装上之后访问 `localhost:5173/__inspect/`，
能看到每个模块经过哪些插件、每一步的中间代码。比在 `transform` 里 `console.log` 强得多——尤其中间态被多个插件连续改写时。

<details markdown="1">
<summary>English</summary>

The highest-leverage debugging tool is `vite-plugin-inspect`: visit `localhost:5173/__inspect/` to see which plugins each module passed through and the intermediate code at each step. Far better than `console.log` inside `transform`, especially when several plugins rewrite the same module in sequence.

</details>

## 要做什么

| 场景 | 动作 |
| --- | --- |
| 插件在 dev 生效、build 不生效（或反之） | 检查是否用了 `moduleParsed` / 输出阶段 hooks；用 `apply` 明确限定 |
| 需要读原始文件内容 | `enforce: 'pre'`，并在 `transform` 里按 `id` 后缀过滤 |
| 要给 dev server 加接口 | `configureServer` 加中间件，注意插入位置在内部中间件之前还是之后 |
| 要改 `index.html`（注入统计脚本等） | `transformIndexHtml`，用 `order` 控制注入位置 |
| 老 Rollup 插件跑不起来 | 先放 `build.rolldownOptions.plugins`；再按三条兼容性判据改造 |
| 不知道谁改了代码 | `vite-plugin-inspect`，看 `__inspect/` 的转换链 |

<details markdown="1">
<summary>English</summary>

| Situation | Action |
| --- | --- |
| Works in dev but not build (or the reverse) | Check for `moduleParsed` or output-phase hooks; use `apply` to scope it explicitly |
| You need the original file contents | `enforce: 'pre'` and filter by `id` suffix inside `transform` |
| You need an endpoint on the dev server | `configureServer` middleware, and decide whether it runs before or after internal middleware |
| You need to change `index.html` | `transformIndexHtml`, with `order` controlling injection position |
| An old Rollup plugin won't load | Start with `build.rolldownOptions.plugins`, then work through the three compatibility criteria |
| Something rewrote your code | `vite-plugin-inspect`, and read the transformation chain at `__inspect/` |

</details>

## 参考

- [Plugin API](https://vite.dev/guide/api-plugin)，vite.dev（访问 2026-12-14）：Rolldown hooks 在 dev 的调用时机、Vite 专有 hooks、`enforce` 七段顺序、兼容性判据。
- [Announcing Vite 8](https://vite.dev/blog/announcing-vite8)，2026-03-12：插件 API 基于 Rolldown，绝大部分既有插件可直接用。
- [vite-plugin-inspect](https://github.com/antfu/vite-plugin-inspect)：转换链可视化。
- 下一篇：[生产构建：target、chunk 与库模式](/posts/vite-production-build/)。
