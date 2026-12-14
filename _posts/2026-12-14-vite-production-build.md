---
title: "Vite 生产构建：target、chunk 与库模式"
date: 2026-12-14 09:10:00 -0600
categories: [vite, build]
tags: [vite, build, rolldown, baseline, code-splitting, library-mode, preload-error, deployment]
description: >-
  dev 阶段 Vite 不打包，所以生产构建是第一次真正打包：默认 target 是 Baseline Widely Available（Chrome/Edge 111、
  Firefox 114、Safari 16.4），配置入口是 build.rolldownOptions，切 chunk 靠 output.codeSplitting，
  出库靠 build.lib + external。本文把这几件事的判据和常见坑写清楚。
---

> 素材：[Building for Production](https://vite.dev/guide/build)（访问 2026-12-14）、[Announcing Vite 8](https://vite.dev/blog/announcing-vite8)（2026-03-12）、[Rolldown 文档](https://rolldown.rs/reference/)。
> 前置：[为什么 Vite 快](/posts/vite-why-fast/)（为什么 dev 不打包）、[插件系统](/posts/vite-plugin-system/)（哪些 hooks 只在 build 跑）。

`vite build` 是第一次真正打包。从这里开始，前面所有"按需"的假设都不成立：浏览器拿到的是**一组已经切好的 chunk**，
所以 target、chunk 边界、公共路径、以及"发版后旧 chunk 失效"这些生产问题都要在这里解决。

## TL;DR

- 默认 target 是 **Baseline Widely Available**（按每个 major 固定一个日期）：当前是 Chrome/Edge ≥111、Firefox ≥114、Safari ≥16.4。
- `build.target` 最低可以到 `es2015`，但**仍然要求** Chrome ≥64 / Firefox ≥67 / Safari ≥11.1 / Edge ≥79——因为 Vite 依赖原生动态 `import()` 与 `import.meta`。
- **默认不做 polyfill**，只做语法转换；要兼容老浏览器用 `@vitejs/plugin-legacy`，它会生成 legacy chunk 并只在没有原生 ESM 的浏览器里加载。
- 底层打包器选项在 **`build.rolldownOptions`**（Vite 8 起打包器是 Rolldown）；切 chunk 用它下面的 `output.codeSplitting`。
- 公共路径用 `base`；不知道部署路径时用相对 base（`"./"` 或 `""`），运行时拼 URL 要读 `import.meta.env.BASE_URL`，且它**在构建时静态替换**。
- 出库用 `build.lib`（`entry` / `name` / `fileName`），并把不该打包的依赖放进 `external`，同时给 UMD 场景配 `output.globals`。
- 发版后旧页面加载新 chunk 会 404：监听 `vite:preloadError` 决定刷新还是重试。

<details markdown="1">
<summary>English</summary>

`vite build` is the first real bundle. Every "on demand" assumption from dev stops holding: the browser receives **a set of chunks**, so target, chunk boundaries, public base path, and the "old chunk 404s after a deploy" problem all surface here.

- The default target is **Baseline Widely Available**, pinned to a date per major: currently Chrome/Edge ≥111, Firefox ≥114, Safari ≥16.4.
- `build.target` can go down to `es2015`, but Vite still requires Chrome ≥64 / Firefox ≥67 / Safari ≥11.1 / Edge ≥79 because it relies on native dynamic `import()` and `import.meta`.
- **No polyfills by default**, syntax transforms only; `@vitejs/plugin-legacy` emits legacy chunks loaded only by browsers without native ESM.
- Bundler options live in **`build.rolldownOptions`** (Rolldown since Vite 8); chunking is `output.codeSplitting` under it.
- Public path is `base`; use a relative base (`"./"`/`""`) when unknown, and read `import.meta.env.BASE_URL` at build time — it is **statically replaced**.
- Libraries use `build.lib` (`entry`/`name`/`fileName`) with `external` for unbundled deps and `output.globals` for UMD.
- After a deploy, an open page may 404 on new chunks: handle `vite:preloadError` to decide between reload and retry.

</details>

## 一、target：默认值换成了 Baseline

Vite 8 的默认产物目标不再是"某个 ES 版本"，而是 **Baseline Widely Available**（按每个 major 固定一个日期）。当前这一档是：

| 浏览器 | 最低版本 |
| --- | --- |
| Chrome | 111 |
| Edge | 111 |
| Firefox | 114 |
| Safari | 16.4 |

两个容易误读的地方：

1. **`build.target: 'es2015'` 不等于支持老浏览器**。Vite 仍然要求上面的**最低下限**（Chrome 64 / Firefox 67 / Safari 11.1 / Edge 79），因为它假设原生动态 `import()` 与 `import.meta` 存在。
2. **它不生成 polyfill**。target 只控制语法降级；`Array.prototype.at`、`structuredClone` 这类 API 缺失它不管。要补就自己接 polyfill 服务，或者上 `@vitejs/plugin-legacy`。

选 target 的实用判据：**先看你的真实用户分布，再看是否需要 `plugin-legacy`**。给一个内部后台配 legacy chunk，通常是白付一份构建时间和产物体积。

<details markdown="1">
<summary>English</summary>

Vite 8's default output target is no longer an ES version but **Baseline Widely Available**, pinned per major — currently Chrome/Edge 111, Firefox 114, Safari 16.4. Two common misreadings: `build.target: 'es2015'` does **not** mean old-browser support, because Vite still requires the floor above (Chrome 64 / Firefox 67 / Safari 11.1 / Edge 79) for native dynamic `import()` and `import.meta`; and target only downgrades **syntax** — missing APIs need polyfills from you or `@vitejs/plugin-legacy`.

Practical rule: look at your real user distribution first, then decide whether legacy chunks are worth the build time and bytes. For an internal dashboard they usually aren't.

</details>

## 二、配置面：`build.rolldownOptions`

Vite 8 起打包器是 Rolldown，底层选项通过 `build.rolldownOptions` 传给它的（等价于过去 `build.rollupOptions` 的位置）：

```js
// vite.config.js
import { defineConfig } from 'vite'

export default defineConfig({
  build: {
    target: 'baseline-widely-available',   // 默认值，写出来是为了明确
    rolldownOptions: {
      output: {
        codeSplitting: {
          // 切 chunk 的规则（Rolldown 的 output.codeSplitting）
        },
      },
    },
  },
})
```

迁移期的现实是：旧的 `rollupOptions` 配置大多还能用——Vite 8 的发布说明专门提到保留了兼容层，让既有配置继续工作。
但**新项目直接写 `rolldownOptions`**，别再依赖兼容层。

<details markdown="1">
<summary>English</summary>

Since Vite 8 the bundler is Rolldown, so low-level options go through `build.rolldownOptions` — the slot `build.rollupOptions` used to occupy. Migration reality: most existing `rollupOptions` configs still work, because the 8.0 announcement explicitly mentions a compatibility layer preserving them. New projects should write `rolldownOptions` directly rather than lean on that layer.

</details>

## 三、chunk：什么时候需要手动切

默认切分是按入口和动态 `import()` 自动进行的，多数应用不需要碰。需要手动切的情形有三种，判据各不相同：

| 目标 | 判据 | 做法 |
| --- | --- | --- |
| 改善缓存命中 | 某个依赖很少变，但被打进了常变的业务 chunk | 把稳定依赖单独成 chunk |
| 减小首屏 | 首屏只用到一小部分第三方库 | 按路由/功能拆，配合动态 `import()` |
| 避免重复 | 多个入口共用同一个大依赖 | 交给 `output.codeSplitting` 的共享规则 |

**别为了"看起来整齐"而切**：每次切分都增加一次请求与一次依赖解析，HTTP/2 下收益变小，切错反而更慢。
判断方法很简单——看产物体积报告里"最大 chunk 里有多少是很少变的第三方代码"，有就切，没有就不切。

<details markdown="1">
<summary>English</summary>

Default splitting follows entries and dynamic `import()`, which is enough for most apps. Manual chunking pays off in three cases with different criteria: cache hits (a rarely-changing dependency is stuck inside a frequently-changing business chunk), first paint (only a fraction of a vendor is needed initially), and duplication (several entries share one large dependency). Do not split for tidiness — every split adds a request and a resolution step, and HTTP/2 reduces the payoff. The test: look at the size report and ask how much of the largest chunk is rarely-changing vendor code.

</details>

## 四、base 与相对路径

部署在子路径时设 `base`，JS 里 import 的资源、CSS 的 `url()`、`.html` 里的引用都会被重写。两个注意点：

- 不知道最终路径时用相对 base：`"base": "./"` 或 `""`，产物里的 URL 相对当前文件生成；
- 运行时拼 URL 要读 `import.meta.env.BASE_URL`，但它在构建时**静态替换**，必须原样写——`import.meta.env['BASE_URL']` 不会被替换。

<details markdown="1">
<summary>English</summary>

Set `base` for sub-path deployments: imported assets, CSS `url()` references and `.html` references are all rewritten. If the final path is unknown, use a relative base (`"./"` or `""`) so URLs resolve relative to each file. For runtime URL construction read `import.meta.env.BASE_URL` — but it is **statically replaced** at build time, so it must appear verbatim; `import.meta.env['BASE_URL']` will not be substituted.

</details>

## 五、库模式：`build.lib` + external

给 npm 发包时用库模式，配置项就三个：入口、名字、文件名；再把不该打进去的依赖声明为 `external`：

```js
import { resolve } from 'node:path'
import { defineConfig } from 'vite'

export default defineConfig({
  build: {
    lib: {
      entry: resolve(import.meta.dirname, 'lib/main.js'),
      name: 'MyLib',
      fileName: 'my-lib',            // 扩展名由 Vite 按格式补
    },
    rolldownOptions: {
      external: ['vue'],             // 不打进产物
      output: {
        globals: { vue: 'Vue' },     // UMD 场景下对应全局变量
      },
    },
  },
})
```

一个常被忽略的点：库模式的目标读者是**打包器**，不是浏览器，所以 `target` 的默认值在这里意义有限，
真正决定兼容性的是你声明的 `exports` 与产物格式（ESM / CJS / UMD）。

<details markdown="1">
<summary>English</summary>

Library mode needs three things — entry, name, file name — plus `external` for dependencies you don't want bundled (`output.globals` maps them for UMD). One commonly missed point: a library's consumer is a **bundler**, not a browser, so the default `target` matters less here; what determines compatibility is your `exports` map and the emitted formats (ESM / CJS / UMD).

</details>

## 六、发版后的旧 chunk：`vite:preloadError`

单页应用最典型的生产事故：用户页面还停在旧版本，你发了新版，旧 chunk 的文件名变了，于是动态 `import()` 404。
Vite 会发出 `vite:preloadError` 事件，`event.payload` 是原始错误；调用 `preventDefault()` 可以阻止它继续抛出：

```js
window.addEventListener('vite:preloadError', (event) => {
  // 简单策略：整页刷新，拿到新版本
  window.location.reload()
})
```

支持**可重试模块加载**的浏览器允许重试原来的 `import()`；老浏览器会把失败缓存在模块表里，只能刷新。
这条和"chunk 文件名带 hash"是配套的——正是因为 hash 变了，旧页面才会找不到文件。

<details markdown="1">
<summary>English</summary>

The classic SPA production incident: a user's page is still on the old build, you deploy, the hashed chunk names change, and a dynamic `import()` 404s. Vite emits `vite:preloadError` with the original error in `event.payload`, and `preventDefault()` stops it from being thrown. Browsers supporting retriable module loading can retry the import; older ones cache the failure in the module map and need a reload. This is the flip side of hashed chunk names: the hash changing is exactly why the old page can't find the file.

</details>

## 七、怎么读产物

构建完先看三样，再谈优化：

1. **manifest**（`build.manifest`）——服务端/后端渲染时用来映射源文件到产物；
2. **体积报告**——社区常用 `rollup-plugin-visualizer` 一类工具出 treemap，定位"最大的那块是什么"；
3. **chunk 数量与首屏请求数**——切得太碎时这里会很明显。

在 Rails 项目里，这三样分别对应：后端拿 manifest 拼 `<script>`、前端看 treemap 决定切分、以及线上监控首屏请求数。
具体到 `vite_ruby` 的集成方式，留到第 7 章。

<details markdown="1">
<summary>English</summary>

After a build, look at three things before optimising: the **manifest** (`build.manifest`), which maps source files to emitted assets for server-side rendering; a **size report** (community tools like `rollup-plugin-visualizer` produce a treemap); and **chunk count versus first-paint requests**, where over-splitting shows up immediately. In a Rails project these map to the backend assembling `<script>` tags from the manifest, the frontend deciding splits from the treemap, and production monitoring of first-paint requests. The `vite_ruby` specifics belong to chapter 7.

</details>

## 要做什么

| 场景 | 动作 |
| --- | --- |
| 面向公众站点，用户分布长尾 | 保留默认 baseline；确有老浏览器需求再上 `@vitejs/plugin-legacy` |
| 内部后台，用户都是新浏览器 | 显式写 `target: 'baseline-widely-available'`，别为兼容付成本 |
| 首屏太大 | 先看 treemap，再按路由动态 `import()`；确认不是把整个 UI 库打进了首屏 |
| 缓存命中差 | 把稳定依赖拆成独立 chunk，业务代码保持小 chunk |
| 部署在子路径 | 设 `base`；不确定就用相对 base，并只用 `import.meta.env.BASE_URL` 拼运行时 URL |
| 发包给 npm | `build.lib` + `external`；想清楚 `exports` 与产物格式 |
| 发版后用户白屏 | 监听 `vite:preloadError`，决定 reload 还是重试 |

<details markdown="1">
<summary>English</summary>

| Situation | Action |
| --- | --- |
| Public site with long-tail browsers | Keep the default baseline; add `@vitejs/plugin-legacy` only with real evidence |
| Internal dashboard on modern browsers | Write `target: 'baseline-widely-available'` explicitly; don't pay for compatibility you don't need |
| First paint too large | Read the treemap, then split by route with dynamic `import()`; confirm the whole UI library isn't in the entry |
| Poor cache hit rate | Separate stable vendor code into its own chunk, keep business chunks small |
| Deployed under a sub-path | Set `base`; if unsure use a relative base and only build runtime URLs from `import.meta.env.BASE_URL` |
| Publishing to npm | `build.lib` plus `external`; decide `exports` and output formats deliberately |
| Users get a blank page after deploy | Listen for `vite:preloadError` and choose reload or retry |

</details>

## 参考

- [Building for Production](https://vite.dev/guide/build)，vite.dev（访问 2026-12-14）：默认 target、`base`、`build.rolldownOptions`、chunking、库模式、`vite:preloadError`。
- [Rolldown 文档](https://rolldown.rs/reference/)：`output.codeSplitting` 等输出选项。
- [Announcing Vite 8](https://vite.dev/blog/announcing-vite8)，2026-03-12：Rolldown 成为唯一打包器、配置兼容层。
- 专栏下一篇（待整理）：依赖预构建的细节、SSR 与环境 API、库模式与 Vitest、Rails 集成、Webpack 迁移。
