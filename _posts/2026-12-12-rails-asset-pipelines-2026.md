---
title: "Rails 资源管理全景（2026）：六条管线、四类资源、一张决策表"
date: 2026-12-12 23:30:00 -0600
categories: [ruby, rails]
tags: [rails, assets, propshaft, sprockets, importmap, jsbundling, cssbundling, shakapacker, vite, active-storage, images, cdn]
description: >-
  Rails 8 起默认是 Propshaft + importmap（无 Node），但"资源管理"这件事被拆成了六条管线：
  Sprockets、Propshaft、importmap、jsbundling、Shakepacker/vite、以及图片侧的 Active Storage 与图片 CDN。
  每条给出机制、适合的网站规模、优点与局限，最后是一张按约束选型的决策表。
---

> 版本口径：Rails **8.1.4.1**（2026-11-04）。文中所有 gem 版本与发布日期抓自 rubygems.org API（2026-12-12），累计下载量仅作体量参考——老库天然更高。
> 实战案例：[百万 SKU 的 Spree 店铺前端资源体检](/posts/spree-storefront-asset-audit/)。
> 站内相关：[Turbo 学习笔记](/learning/turbo/)、[Hotwire 源码精读](/learning/hotwire/)、[Kamal 2.12 部署内幕](/posts/kamal-2-12-deploy-internals/)、[Herb 进 Rails 8.2](/posts/herb-rails-8-2-erb-compiler/)。

"Rails 的资产管线"这个问题之所以年年都能吵起来，是因为它把四件不同的事塞进了一个词：**设计资源怎么发、JS/CSS 怎么编、用户上传怎么存、图片怎么裁**。四件事的答案没有任何关系，混在一起讨论就必然得出"要么全用 Node，要么全不用"这种假两难。

这篇按 Rails 8.1 的实际默认值把四条线拆开，逐条给机制与边界。

## TL;DR

- **默认值变了，但只变了一半**：Rails 8 起新应用是 **Propshaft + importmap-rails**（无 Node）。Propshaft 只做四件事——可配置 load path、digest 指纹、开发期直出、把 CSS 里的 `url()` 改写成带指纹的路径；它**不转译、不打包、不压缩**（`rails/propshaft` README、[Rails Guides 资产管线](https://guides.rubyonrails.org/asset_pipeline.html)）。
- **要 npm 依赖时只有三种正经选择**：`jsbundling-rails`（esbuild / rollup / webpack / bun，产物写进 `app/assets/builds`）、`Shakapacker`（webpack 5 或 Rspack，带 HMR 与分包）、`vite_ruby`（Vite 开发服务器）。前者的产物**仍然交给 Propshaft 做指纹与目录管理**。
- **CSS 分两条路**：已经在用 Node 就 `cssbundling-rails`（Tailwind / Bootstrap / Bulma / PostCSS / Sass）；不想装 Node 就用 `tailwindcss-rails`（v4，standalone 二进制）或 `dartsass-rails`（Dart Sass 二进制）。
- **图片是另一条管线**：设计资源走资产管线（`inline_svg` + digest）；用户上传走 Active Storage（redirect 还是 proxy、要不要 `public: true`、变体要不要 `preprocessed`）；规模化才轮到图片 CDN（自建 imgproxy / thumbor，或商业服务）。
- **选型的真正标准只有三条**：能不能接受 Node 进构建镜像、需不需要 TS/JSX 这类必须转译的语法、需不需要 HMR/分包/SSR。三个"不需要"就留在 Propshaft + importmap，一个"需要"就得选打包器。

<details markdown="1">
<summary>English · TL;DR</summary>

- **The default changed, but only half of it.** New Rails 8 apps ship **Propshaft + importmap-rails** (no Node). Propshaft does four things — configurable load path, digest fingerprinting, a development server, and rewriting CSS `url()` references to digested paths. It does **not** transpile, bundle or minify.
- **npm dependencies leave exactly three serious options:** `jsbundling-rails` (esbuild/rollup/webpack/bun, output into `app/assets/builds`), `Shakapacker` (webpack 5 or Rspack, with HMR and code splitting), `vite_ruby` (Vite dev server). The first one's output still goes through Propshaft for fingerprinting.
- **CSS splits in two:** with Node → `cssbundling-rails` (Tailwind/Bootstrap/Bulma/PostCSS/Sass); without Node → `tailwindcss-rails` v4 (standalone binary) or `dartsass-rails`.
- **Images are a separate pipeline:** design assets through the asset pipeline (`inline_svg` + digest); user uploads through Active Storage (redirect vs proxy, `public: true`, `preprocessed` variants); image CDNs only once you have real volume.
- **Three constraints decide everything:** can Node live in the build image, do you need TS/JSX, do you need HMR/splitting/SSR. Three "no"s mean Propshaft + importmap; one "yes" means a bundler.

</details>

## 一、先把"资源"分成四类

| 类别 | 例子 | 谁负责 | 典型故障 |
| --- | --- | --- | --- |
| **设计资源** | app 自己的 CSS/JS 源码、字体、SVG 图标、装饰图 | 资产管线（Propshaft / Sprockets） | 指纹没变导致缓存穿透；`public/assets` 体积失控 |
| **构建产物** | esbuild/webpack/vite 输出的 bundle、sourcemap | 打包器 → 再进管线 | 忘记 `.gitignore app/assets/builds`；CI 里没跑 build 就用旧产物 |
| **用户上传** | 头像、附件、发票 PDF | Active Storage + 存储服务 | 变体在请求里同步生成；`public` 切换后旧对象仍 403 |
| **远端资源** | 第三方字体、CDN 上的图片、嵌入脚本 | 前端策略（preload/SRI/CSP） | 忘记 `crossorigin`/`integrity`；没有 fallback |

分类的意义：**只有"设计资源"和"构建产物"需要管线**。用户上传与远端资源各自有独立机制，用管线去管它们只会给自己加复杂度。

<details markdown="1">
<summary>English · Four kinds of "assets"</summary>

Design sources (your CSS/JS, fonts, icons) → the asset pipeline; build output (bundles, sourcemaps) → bundler, then the pipeline; user uploads → Active Storage plus a storage service; remote assets → front-end policy (preload/SRI/CSP).

Only the first two need a pipeline. Treating uploads or remote assets as pipeline problems is how projects acquire complexity they never use.

</details>

## 二、六条管线

先看版本与体量（截至 2026-12-12）：

| gem | 版本 | 发布日期 | 累计下载 | 一句话定位 |
| --- | --- | --- | --- | --- |
| sprockets | 4.4.1 | 2026-08-25 | 642 M | 老一代管线：处理器链 + `manifest.js` |
| sprockets-rails | 3.5.2 | 2024-07-31 | 581 M | Sprockets 的 Rails 集成 |
| **propshaft** | **1.3.2** | 2026-04-17 | 41 M | Rails 8 默认：只做指纹与目录 |
| **importmap-rails** | **2.2.3** | 2026-01-07 | 71 M | 浏览器原生 ESM + import map |
| jsbundling-rails | 1.3.1 | 2024-07-29 | 27 M | 薄封装：让打包器产物进管线 |
| cssbundling-rails | 1.4.3 | 2025-03-03 | 37 M | 同上，CSS 侧 |
| dartsass-rails | 0.5.1 | 2024-07-30 | 7 M | 无 Node 的 Sass 编译 |
| tailwindcss-rails | 4.7.0 | 2026-10-26 | 23 M | 无 Node 的 Tailwind v4 |
| shakapacker | 10.3.2 | 2026-08-29 | 16 M | webpack 5 / Rspack 的 Rails 桥 |
| vite_ruby | 3.11.1 | 2026-09-29 | 43 M | Vite 的 Rails 桥 |
| turbo-rails | 2.0.23 | 2026-01-29 | 99 M | Turbo（顺带提，它决定你要不要 SPA） |
| stimulus-rails | 1.3.4 | 2024-08-16 | 83 M | Stimulus |

### 2.1 Sprockets 4：处理器链时代

机制：

- `app/assets/**` 里按扩展名**串联处理器**：`foo.css.erb` 先走 ERB 再走 CSS；`.scss`、`.coffee` 分别交给对应处理器（[Sprockets README](https://github.com/rails/sprockets)）。
- 依赖声明是源码里的指令（`//= require ...`）或者 `app/assets/config/manifest.js` 里的 `link`/`link_tree`。
- 4.x 相比 3.x 的三件新东西：**source maps、manifest.js、ES6 支持**；同时删掉了 3.x 的 processor 接口。

适合：**已经在线跑了多年、依赖链写在 Sprockets 指令里**的老应用；或者你确实需要"一个文件里嵌 ERB + Sass + CoffeeScript"这种老派写法。

优点：预处理器一站式；依赖顺序确定；`require` 语法对一个仓库里的多入口很省心。

局限：**与 npm 生态摩擦最大**——它不解析 `node_modules` 的模块图（那是打包器的职责）；`//= require` 与 ES `import` 是两套心智模型，混用时最容易出错；minify 依赖 `terser`/`sassc` 的 Ruby 侧封装，版本长年落后于前端工具。

<details markdown="1">
<summary>English · Sprockets 4</summary>

Processor chains by file extension (`foo.css.erb` → ERB → CSS), dependency directives (`//= require`) or `manifest.js`, plus source maps, manifest.js and ES6 support added in 4.x while the 3.x processor API was removed.

Good for long-lived apps whose dependency graph is already expressed in Sprockets directives. The cost is friction with npm: it doesn't resolve `node_modules` module graphs, and `//= require` versus `import` are two different mental models.

</details>

### 2.2 Propshaft：把"管线"缩到最小

机制（四件 + 三个补丁）：

1. **load path 合并**：`config.assets.paths` 里的所有目录当成一个虚拟目录树，`config.assets.excluded_paths` 可以把"只是给编译器吃的输入文件"排除掉（比如 `app/assets/stylesheets` 只喂给 Dart Sass）。
2. **预编译 = 复制 + 指纹**：`assets:precompile` 把 load path 里**所有**文件复制到 `public/assets` 并加 digest，同时写 `public/assets/.manifest.json` 供 `asset_path` 查表。
3. **开发期直出**：不需要预先编译，helper 直接给逻辑路径。
4. **CSS `url()` 自动改写**：`background: url("/bg/pattern.svg")` 会被改写成 `/assets/bg/pattern-<digest>.svg`。

三个补丁值得单独记，因为它们决定了你能不能用得舒服：

- **JS 里要手动** `RAILS_ASSET_URL("/icons/trash.svg")`，不写就拿到不带指纹的路径（README 明确写了这是刻意的）。
- **已经带 digest 的文件会被跳过**（`script-2169cbef.js`、`x-[digest].digested.js`），这就是打包器产物能安全穿过管线的原因。
- **支持 SRI**：配置 hash 算法后，`javascript_include_tag` 等会输出 `integrity` 属性——CDN 场景下的防篡改。

适合：**Rails 8 起的新应用默认**；配合 importmap（无 Node）或配合 jsbundling/cssbundling（有 Node）都成立。

优点：心智负担最小；启动与预编译都快（没有处理器链）；行为可预测（"复制 + 改名"）；`.manifest.json` 让 CDN 长缓存变安全。

局限：**没有依赖管理**（顺序要自己在 layout 里排或用 ES import）；**不 minify**（体积要靠打包器或 Brotli 兜）；**不转译**（TS/JSX/Sass 必须外部编译）；预编译会复制 load path 下的**一切**，包含你不想公开的源文件——这是从 Sprockets 迁移过来最常见的体积/泄露惊喜。

<details markdown="1">
<summary>English · Propshaft</summary>

Four mechanisms: one merged load path (with `excluded_paths` for compiler inputs); precompile = copy everything plus digest plus `.manifest.json`; a dev server so nothing is precompiled locally; and CSS `url()` rewriting. Three edges matter: JS needs `RAILS_ASSET_URL`, already-digested filenames are skipped (which is how bundler output survives), and SRI is supported.

Best default. Costs: no dependency management, no minification, no transpiling, and precompile copies *everything* on the load path — the usual surprise when migrating off Sprockets.

</details>

### 2.3 importmap-rails：不打包的 ESM

机制：

- 浏览器的 **import map** 把"裸模块名"映射到实际 URL：`import x from "react"` 靠 `<script type="importmap">` 里的一条 `"react": "/assets/react-<digest>.js"` 成立。
- `config/importmap.rb` 是唯一事实来源；`pin "react"`、`pin_all_from "app/javascript/controllers", under: "controllers"` 是仅有的两种写法。
- `./bin/importmap pin react` 会从 JSPM 拉预编译 ESM 版本**下载进 `vendor/javascript/`**（自托管，不走运行时 CDN）。
- 依赖加了 `preload: true` 就会输出 `<link rel="modulepreload">`（README 里 `pin_all_from ..., integrity: true` 也是同一族的精细控制）。

适合：**Stimulus / Turbo 这类"HTML 优先"的应用**；依赖少、每个包都有 ESM 构建；团队不想维护 Node 工具链。

优点：**缓存粒度最细**——改一个文件只失效一个文件（打包器则整个 bundle 失效）；HTTP/2 下多文件不再有传输惩罚；构建步骤为零；调试时源码就是源码。

局限：**没有转译**（TS/JSX/CoffeeScript 一概不行）；**没有 tree-shaking**（拉整包）；依赖必须是 ESM，CommonJS 包得靠 ESM 镜像（JSPM/esm.sh）；至少十几个模块文件时，首次请求的瀑布流要靠 `modulepreload` 手工治；老浏览器需要 [`es-module-shims`](https://github.com/guybedford/es-module-shims)。

<details markdown="1">
<summary>English · importmap-rails</summary>

Import maps map bare specifiers to URLs; `config/importmap.rb` is the source of truth (`pin`, `pin_all_from`), and `./bin/importmap pin` vendors prebuilt ESM from JSPM into `vendor/javascript`. Fine-grained caching is the real win: one changed file invalidates one file. The costs are equally concrete: no transpiling, no tree-shaking, ESM-only dependencies, a manual `modulepreload` story, and a shim for old browsers.

</details>

### 2.4 jsbundling-rails：打包器产物进管线

机制：

- `rails javascript:install:esbuild`（还有 `bun` / `rollup` / `webpack`）生成 `package.json` 的 `build` 脚本，把入口 `app/javascript/application.js` 编到 **`app/assets/builds/application.js`**，该目录默认 `.gitignore`。
- 布局里仍然写 `<%= javascript_include_tag "application", defer: true %>`——Propshaft 把它当普通资产做指纹。
- `bin/dev` 被安装器换成 foreman 前端：`Procfile.dev` 里 `web:` 起 Rails、`js:` 起 `yarn build --watch`（同时用 cssbundling 就再多一行 `css:`）。它不再是 Rails 生成的那两行 Ruby，详见 §2.7。
- 生产：`javascript:build` **挂到 `assets:precompile` 上**；测试：挂到 `test:prepare`。所以 CI 里不需要额外一步，但**不要跳过 `test:prepare` 的测试框架**（README 明确提醒）。

适合：**需要 npm 包但不想引入 webpack 生态**的中型应用；用 esbuild 时构建速度是数量级优势。

优点：极薄（几乎只是 Rake 任务 + 约定目录）；打包器可替换；产物仍然享受管线的指纹与目录管理。

局限：**没有 HMR**（只能 watch 重建 + 刷新）；**没有代码分割**（esbuild 支持部分，但需要自己配）；多入口要手工列；`app/assets/builds` 与 `app/javascript` 两个目录的心智负担要接受。

<details markdown="1">
<summary>English · jsbundling-rails</summary>

Installers wire a `package.json` build script (esbuild/bun/rollup/webpack) that emits into `app/assets/builds`, which Propshaft then fingerprints, and `javascript:build` hooks into both `assets:precompile` and `test:prepare`. The `bin/dev` that runs Rails plus the watcher is not Rails' own: the installer overwrites it with a foreman shim (§2.7).

It is a convention, not a framework: no HMR, no code splitting, manual multi-entry listing. In exchange you keep the pipeline's fingerprinting and can swap bundlers freely.

</details>

### 2.5 CSS：cssbundling-rails 还是独立二进制

三条路，选哪条只取决于"镜像里能不能有 Node"：

| 方案 | 机制 | 版本 | 适合 |
| --- | --- | --- | --- |
| `cssbundling-rails` | `yarn build:css` → `app/assets/builds/application.css`；Tailwind/Bootstrap/Bulma/PostCSS/Sass 五种安装器 | 1.4.3 | 已经在用 Node（或同时用 jsbundling） |
| `tailwindcss-rails` | 打包 **Tailwind standalone 二进制**，不装 Node；v4 起用原生 CSS 配置 | 4.7.0 | Rails 默认栈 + Tailwind |
| `dartsass-rails` | 打包 **Dart Sass 二进制** | 0.5.1 | 只需要 Sass，不想碰 Node |

`cssbundling-rails` 的 README 自己给了判据：**"如果已经依赖 Node 处理 JS，就用这个；如果用 import map，就用 standalone 版本，少一堆活动部件，功能不减。"** 这句话我建议直接抄进团队文档。

一个 Tailwind v4 的细节：v4 用原生 CSS 配置，官方建议**不再把所有 CSS 打成一个文件**，而是 `stylesheet_link_tag "application", "other", "styles", "data-turbo-track": "reload"` 分开引用——缓存粒度又回到了"一文件一指纹"。

<details markdown="1">
<summary>English · CSS</summary>

Three paths, decided by whether Node may exist in the image: `cssbundling-rails` (Node, five installers), `tailwindcss-rails` v4 (standalone Tailwind binary, native CSS config), `dartsass-rails` (standalone Dart Sass). Its own README states the rule: if you already run Node for JS, bundle CSS there; with import maps, use the standalone builds — fewer moving parts, no lost functionality.

Tailwind v4 also nudges you away from one giant stylesheet, which restores per-file cache granularity.

</details>

### 2.6 重前端：Shakapacker 与 vite_ruby

| | Shakapacker 10.3.2 | vite_ruby 3.11.1 |
| --- | --- | --- |
| 底层 | **webpack 5 或 Rspack**（v10 起支持 Rspack） | Vite（开发期不打包，生产用 Rollup） |
| 开发体验 | HMR、分包、按环境覆写配置 | **即时启动 + HMR**；`bin/vite dev` |
| 生产 | manifest 桥接，`javascript_pack_tag` | 生产 bundle 自带 tree-shaking、懒加载、chunk 切分；挂 `assets:precompile` |
| 额外能力 | 与 webpack 生态完全兼容（loader/plugin 全可用） | 内置 TS/JSX/CSS Modules/静态资源处理 |
| 代价 | 配置面最大；Node 版本要求高（v10 要求 Node 20.19+ / 22.12+） | 多一个开发进程；部署要保证 `bin/vite build` 产物随镜像走 |

性能数据我只转述、不当结论：Shakapacker README 引用 Rspack 自己的基准，称生产构建约 **8×**、HMR 约 **17×** 于 webpack；Academia.edu 的案例是热缓存/增量构建快 **2–4×**。这是厂商一方的数据。

适合：**前端是产品核心**（SPA、复杂状态、设计系统）或团队已有前端工程规范；Rails 在这种项目里往往退化成 API + 壳。

<details markdown="1">
<summary>English · Heavy front-end: Shakapacker and vite_ruby</summary>

Shakapacker (webpack 5 / Rspack, manifest bridge, HMR, full webpack ecosystem, highest configuration surface, Node 20.19/22.12+) versus vite_ruby (no bundling in dev, instant start, HMR, production Rollup output with tree-shaking and chunk splitting, one extra dev process).

Speed claims are vendor-reported: Rspack's own benchmark via the Shakapacker README (~8× production builds, ~17× HMR), and a 2–4× incremental improvement reported by Academia.edu. Pick these when the front-end is the product.

</details>

### 2.7 `bin/dev` 归谁管：一条会被安装器覆盖的启动脚本

先说结论：**Rails 8 的 `bin/dev` 只是 `bin/rails server` 的同义词；装了 bundling gem 之后，它被整文件覆盖成一段 POSIX sh，负责 `foreman start -f Procfile.dev`。谁最后装，谁说了算。**

纯 Rails 8.x 生成出来的 `bin/dev` 是两行（模板 `bin/dev.tt`；`#!/usr/bin/env ruby` 由生成器给 `bin/` 下每个文件统一加上，`--ruby` 可改）：

```ruby
#!/usr/bin/env ruby
exec "./bin/rails", "server", *ARGV
```

它没有任何「多进程」含义：`*ARGV` 原样转发，`bin/dev -p 4001` 就是 `bin/rails server -p 4001`。还有一个容易被记错的点——**7.x 里这个文件根本不存在**：v7.2.3.1 的 app 模板 `bin/` 只有 `brakeman.tt`、`rails.tt`、`rake.tt`、`rubocop.tt`、`setup.tt`，`dev.tt` 是 **8.0.0** 才加进去的。所以 7.x 项目里的 `bin/dev` 一律来自下面这些 gem，而不是 Rails。

装上 bundling gem 后，`bin/dev` 被覆盖（`copy_file "lib/install/dev", "bin/dev", force: true` + `chmod 0755`），且**不再是 Ruby 脚本**。jsbundling-rails 1.3.1 的 `lib/install/dev` 原文如下（cssbundling-rails 1.4.3 的同名文件与它逐字节相同）：

```sh
#!/usr/bin/env sh

if gem list --no-installed --exact --silent foreman; then
  echo "Installing foreman..."
  gem install foreman
fi

# Default to port 3000 if not specified
export PORT="${PORT:-3000}"

exec foreman start -f Procfile.dev --env /dev/null "$@"
```

tailwindcss-rails 4.7.1 的 shim 是另一份：检测写法不同（`gem list foreman -i --silent`）、多导出 `RUBY_DEBUG_OPEN` / `RUBY_DEBUG_LAZY`、且**不传** `--env /dev/null`。

vite_rails 3.11.1 是唯一**不写 `bin/dev`** 的：它只往已存在的 `Procfile.dev` 追加 `vite: bin/vite dev` 和 `web: bin/rails s`（去重），而这些 FileUtils 包装都带 `rescue nil`——`Procfile.dev` 不存在时它静默跳过，不会报错也不会新建。

| gem（代码实查 2026-12-22） | `bin/dev` | `Procfile.dev` | 进程行 |
| --- | --- | --- | --- |
| （无，纯 Rails 8.x） | 生成为 `exec ./bin/rails server` | — | 单进程 |
| jsbundling-rails 1.3.1 | 覆盖（shared shim） | 无则建，有则追加 `js:` | `web: env RUBY_DEBUG_OPEN=true bin/rails server`<br>`js: yarn build --watch` |
| cssbundling-rails 1.4.3 | 覆盖（同一份 shim） | 无则建，有则追加 `css:` | 追加 `css: yarn build:css --watch` |
| tailwindcss-rails 4.7.1 | 覆盖（另一份 shim） | 无则建，有则追加 `css:` | `web: bin/rails server`<br>`css: bin/rails tailwindcss:watch` |
| vite_rails 3.11.1 | **不写** | 只追加，不创建 | `web: bin/rails s`、`vite: bin/vite dev` |

（表中 tailwindcss-rails 已是 4.7.1，比 §一 版本表里 4.7.0 的快照再晚一个补丁版；其余四个 gem 版本未变。）

由此产生的坑，按被踩到的概率排序：

- **最后装的那个赢**。js/css 两份 shim 完全相同，tailwind 的不同；`force: true` 意味着你手改过的 `bin/dev` 会被静默丢弃，`Procfile.dev` 则只追加不改写，于是「`bin/dev` 是哪一版」与「`Procfile.dev` 里有几行」会错位。
- **foreman 不在 Gemfile 里**。三个 bundling gem 只在「第一次创建 `Procfile.dev`」时 `gem install foreman`（`unless Procfile.dev.exist?` 分支，所以第二个 gem 进来时不装），之后靠 shim 里的运行时自检补装。后果：`bundle exec bin/dev` 会因 lockfile 里没有 foreman 而失败，`bin/dev` 必须直接执行；CI/Docker 里要么预装 foreman，要么干脆不用 `bin/dev`。
- **`--env /dev/null`** 是显式告诉 foreman「不加载任何 env 文件」（foreman 默认会读 `.env`），把 dotenv 的职责留给 Rails。tailwind 的 shim 没有这个参数——混装时同一台机器上两种行为并存。
- **`rails app:update` 会把 `bin/dev` 改回 Rails 版**（`bin_when_updating` → `bin`，与 `rails new` 走同一套模板 + shebang），一旦覆盖，`Procfile.dev` 就成了没人读的死文件；这是升级 Rails 后「`bin/dev` 忽然不起 JS 了」的常见成因。
- **只有 vite 时 `bin/dev` 仍只起 Rails**：想要一条命令起两个进程，得自己写 `Procfile.dev`（`web: bin/rails s` + `vite: bin/vite dev`）并自己写 `bin/dev`（或预装 foreman 后手写一行 `exec foreman start -f Procfile.dev`）。vite 自己的文档也只教 `bin/vite dev`。
- **想回到单进程**：把 `bin/dev` 改回那两行 Ruby 即可（或直接 `bin/rails server`），`Procfile.dev` 删不删都行。

<details markdown="1">
<summary>English · who owns bin/dev</summary>

Rails 8 generates a two-line `bin/dev` whose only job is `exec "./bin/rails", "server", *ARGV` — it passes argv through and means nothing more. The file did not exist before 8.0 (7.2's `bin/` templates are brakeman/rails/rake/rubocop/setup only), so in 7.x projects any `bin/dev` came from a bundling gem.

jsbundling-rails and cssbundling-rails then overwrite it (`force: true`) with byte-identical POSIX-sh shims that lazily `gem install foreman`, default `PORT=3000`, and exec `foreman start -f Procfile.dev --env /dev/null "$@"`; tailwindcss-rails writes a different shim (extra `RUBY_DEBUG_*` exports, no `--env`). vite_rails never touches `bin/dev` — it appends `vite:` / `web:` lines to an existing `Procfile.dev` and swallows missing-file errors via `rescue nil`.

The consequences: whoever installs last wins; foreman is a global gem, so `bundle exec bin/dev` breaks; `.env` loading differs between shims; `rails app:update` restores the Rails version and strands `Procfile.dev`; and with vite alone `bin/dev` still starts only Rails.

</details>

代码出处（全部钉到 tag；`file:line` 以该版本为准）：

| 仓库 | 文件 | 位置 |
| --- | --- | --- |
| [rails@v8.1.4.1](https://github.com/rails/rails/tree/v8.1.4.1) | [`bin/dev.tt`](https://github.com/rails/rails/blob/v8.1.4.1/railties/lib/rails/generators/rails/app/templates/bin/dev.tt#L1) | L1 |
| rails@v8.1.4.1 | [`app_generator.rb`](https://github.com/rails/rails/blob/v8.1.4.1/railties/lib/rails/generators/rails/app/app_generator.rb#L111-L121) | L111-L121（`bin` / `bin_when_updating`） |
| rails@v8.1.4.1 | [`generators/base.rb`](https://github.com/rails/rails/blob/v8.1.4.1/railties/lib/rails/generators/base.rb#L396-L412) | L396-L412（`shebang`） |
| [jsbundling-rails@v1.3.1](https://github.com/rails/jsbundling-rails/tree/v1.3.1) | [`lib/install/dev`](https://github.com/rails/jsbundling-rails/blob/v1.3.1/lib/install/dev#L1-L11) | L1-L11 |
| jsbundling-rails@v1.3.1 | [`lib/install/install.rb`](https://github.com/rails/jsbundling-rails/blob/v1.3.1/lib/install/install.rb#L34-L36) | L34-L36（覆盖 `bin/dev`） |
| jsbundling-rails@v1.3.1 | [`lib/install/install_procfile.rb`](https://github.com/rails/jsbundling-rails/blob/v1.3.1/lib/install/install_procfile.rb#L1-L9) | L1-L9 |
| [cssbundling-rails@v1.4.3](https://github.com/rails/cssbundling-rails/tree/v1.4.3) | [`lib/install/install.rb`](https://github.com/rails/cssbundling-rails/blob/v1.4.3/lib/install/install.rb#L48-L60) | L48-L60 |
| cssbundling-rails@v1.4.3 | [`lib/install/dev`](https://github.com/rails/cssbundling-rails/blob/v1.4.3/lib/install/dev#L1-L11) | L1-L11 |
| [tailwindcss-rails@v4.7.1](https://github.com/rails/tailwindcss-rails/tree/v4.7.1) | [`lib/install/dev`](https://github.com/rails/tailwindcss-rails/blob/v4.7.1/lib/install/dev#L1-L16) | L1-L16 |
| tailwindcss-rails@v4.7.1 | [`install_tailwindcss.rb`](https://github.com/rails/tailwindcss-rails/blob/v4.7.1/lib/install/install_tailwindcss.rb#L40-L52) | L40-L52 |
| [vite_ruby@3.11.1](https://github.com/ElMassimo/vite_ruby/tree/vite_ruby@3.11.1) | [`vite_ruby/lib/vite_ruby/cli/install.rb`](https://github.com/ElMassimo/vite_ruby/blob/vite_ruby@3.11.1/vite_ruby/lib/vite_ruby/cli/install.rb#L64-L80) | L64-L80 |
| [vite_rails@3.11.1](https://github.com/ElMassimo/vite_ruby/tree/vite_rails@3.11.1) | [`vite_rails/lib/vite_rails/cli.rb`](https://github.com/ElMassimo/vite_ruby/blob/vite_rails@3.11.1/vite_rails/lib/vite_rails/cli.rb#L28-L35) | L28-L35（`web:` 去重追加） |

## 三、决策矩阵

| 场景 | 推荐 | 关键理由 | 不要选 |
| --- | --- | --- | --- |
| 单人 MVP / 内部工具 | Propshaft + importmap + `tailwindcss-rails` | 零 Node，部署镜像最小 | Shakapacker（配置成本 > 产品价值） |
| 内容/营销站 + 少量交互 | Propshaft + importmap（Stimulus） | 首屏 HTML，JS 是点缀 | 任何 SPA 方案 |
| 中型 SaaS（要 TS、几个 npm 包） | Propshaft + `jsbundling-rails`(esbuild) + `cssbundling-rails` | 构建快、产物仍走指纹 | importmap（TS 无法转译） |
| 需要 HMR / 多入口 / 复杂前端 | `vite_ruby` 或 Shakapacker | 开发体验与分包 | jsbundling（无 HMR/分包） |
| React/Vue SPA + SSR | vite_ruby（或 Rails 只做 API，前端独立仓库） | SSR 与前端生态 | Propshaft + importmap |
| 遗留 webpacker | Shakapacker（官方继任）或 jsbundling | 迁移路径最清晰 | 直接跳 vite（改动面大） |
| 遗留 Sprockets 大库 | 先留 Sprockets 4，再分阶段迁 Propshaft | 依赖链是资产 | 一次性切换 |
| 图片重的电商 | 管线 + Active Storage + imgproxy/商业 CDN | 裁剪策略在边缘 | 请求内同步生成变体 |

三条硬约束（按顺序问，问完基本就定了）：

1. **镜像里能有 Node 吗？** 不能 → Propshaft + importmap + standalone 编译器。能 → 继续。
2. **需要 TS/JSX/SCSS 吗？** 不需要 → importmap 仍然最省。需要 → 打包器。
3. **需要 HMR、代码分割、SSR 吗？** 需要 → vite/Shakapacker。不需要 → jsbundling 就够。

<details markdown="1">
<summary>English · Decision matrix</summary>

Solo MVP or internal tool → Propshaft + importmap + standalone Tailwind. Content site → the same, with Stimulus. Mid-size SaaS needing TS and a few packages → Propshaft + jsbundling(esbuild) + cssbundling. Needing HMR, multi-entry or complex UI → vite_ruby or Shakapacker. SPA with SSR → vite_ruby, or split the front-end out. Legacy webpacker → Shakapacker. Legacy Sprockets monolith → stay, then migrate in stages. Image-heavy commerce → pipeline plus Active Storage plus an image CDN.

Three questions in order settle it: may Node live in the image, do you need transpiling, do you need HMR/splitting/SSR.

</details>

## 四、图片：三条路径，别混着用

> 单张图（头像、封面）看到这里就够；**上万张商品图是另一个工程问题**——数据模型、派生矩阵、换图一致性、入库质检都不一样，见 [商品图管理](/posts/product-image-management/)。

### 4.1 设计资源：走管线

- **SVG 图标**：不要当 `<img>` 用，`inline_svg`（1.10.0）读入管线里的文件并内联，才能被 `currentColor` 染色。
- **装饰图/纹理**：放 `app/assets/images`，让 Propshaft 做指纹；CSS 里的 `url()` 会被自动改写。
- **字体**：`font-display: swap` + `preload`，并且注意 **字体是 LCP 的常见元凶**——放 `public/` 直出、走 CDN 通常比放管线更省事（管线只做指纹，不做 negotiated 压缩）。

### 4.2 用户上传：Active Storage 的四个开关

| 开关 | 默认 | 什么时候改 |
| --- | --- | --- |
| **服务方式** | `redirect` 模式：`/rails/active_storage/blobs/redirect/:signed_id/...` 302 到服务商 URL，签名 **5 分钟**过期 | 需要隐藏存储域名或用 cookies/鉴权 → `proxy` 模式（Rails 代理流量，成本转嫁到自己） |
| **访问性** | 私有（签名 URL） | 公开头像/商品图 → `config/storage.yml` 里 `public: true`（S3 还需 `s3:PutObjectAcl`；切换前要把桶里旧对象逐个设为公开） |
| **变体时机** | 首次访问生成 | 列表页头像 → `variant :thumb, ..., preprocessed: true`，attach 后即入队 |
| **变体处理器** | 取决于 `config.load_defaults` | 显式设 `config.active_storage.variant_processor = :vips`：官方数据是 libvips 相对 ImageMagick **最多快 10×、内存低 10×**；JPEG 换 `libjpeg-turbo` 再快 2–7× |

两个安全细节：MiniMagick 作为处理器时要配 **ImageMagick 安全策略**（否则畸形图片是攻击面）；Active Storage 的控制器默认**公开可访问**，要权限就必须自己实现 authenticated controllers。

<details markdown="1">
<summary>English · Active Storage's four switches</summary>

Serving mode (redirect with a 5-minute signed URL vs proxy), visibility (`public: true`, plus `s3:PutObjectAcl` and re-publicising existing objects), variant timing (`preprocessed: true` for list-page thumbs), and processor (explicitly `:vips`; libvips is up to 10× faster and 10× lighter than ImageMagick per the guides, with `libjpeg-turbo` adding 2–7× on JPEG). Two security notes: set an ImageMagick policy if you use MiniMagick, and remember Active Storage controllers are public by default.

</details>

### 4.3 规模化：图片 CDN 放在哪

| 方案 | 许可/语言 | 体量 | 适合 |
| --- | --- | --- | --- |
| [imgproxy](https://github.com/imgproxy/imgproxy) | Apache-2.0 / Go | ~11.2k stars | 自建、有 K8s/边缘；URL 签名 + 按需裁剪，和 Active Storage 可共存 |
| [thumbor](https://github.com/thumbor/thumbor) | MIT / Python | ~10.5k stars | 已有 Python 运维能力；滤镜生态丰富 |
| Cloudinary / Cloudflare Images / Fastly IO | 商业 | — | 不想运维、要 AI 裁剪/自动格式 |

判断标准只有一个：**图片请求量 × 变体组合数**。几百张图、每个 3 种尺寸，Active Storage + `preprocessed` 足够；上万 SKU × 多规格，把裁剪移到 CDN/边缘，Rails 只负责签发 URL。

### 4.4 前端交付清单（比选管线更容易被忽略）

- `image_tag` 支持 `srcset:`/`sizes:`（Rails 8.1 API），`picture_tag` 用来做 AVIF/WebP 的 `<source>` 回退。
- **永远写 `width`/`height` 或 `aspect-ratio`**，否则 CLS 会很难看。
- LCP 图 `fetchpriority="high"`，非首屏 `loading="lazy"`；两者别同时加在首屏图上。
- 变体格式：libvips 能输出 AVIF/WebP，`variant` 里给 `format:`；浏览器不支持时由 `picture_tag` 回退到 JPEG。

<details markdown="1">
<summary>English · Delivery checklist</summary>

`srcset`/`sizes` on `image_tag`, `picture_tag` for AVIF/WebP sources, always reserve space (`width`/`height`/`aspect-ratio`) for CLS, `fetchpriority="high"` on the LCP image and `loading="lazy"` elsewhere but not both on the hero, and explicit output formats in `variant`.

</details>

## 五、迁移与陷阱

**Sprockets → Propshaft**（官方 `UPGRADING.md` 有逐步指引，这里只列影响判断的部分）：

1. `//= require` 全部换成 ES `import` 或 `javascript_include_tag` 的显式顺序——Propshaft **不做依赖解析**。
2. `manifest.js` 消失；`config.assets.paths` / `excluded_paths` 接管"进不进 `public/assets`"。
3. Sass 不再进管线：要么 `cssbundling`（Node），要么 `dartsass-rails`（二进制），输入目录记得进 `excluded_paths`，否则源 `.scss` 会被复制出去。
4. 预编译产物变大是预期的：Propshaft 复制 load path 里所有文件，**先检查有没有内部文档/源 map 被一起发出去**。

**webpacker → 三条路**：Shakapacker（最小改动，官方继任）、jsbundling（放弃 HMR/分包）、vite（改动最大，收益也最大）。判断依据仍是上面三条硬约束。

**跨方案的通用坑**：

- `app/assets/builds` **必须**在 `.gitignore` 里，同时 CI 必须真的跑 `assets:precompile`（它会连带触发 `javascript:build` / `css:build`）。
- 容器部署时把预编译放进构建阶段，运行阶段只读 `public/assets`——否则每次启动都在编译，[Kamal](/posts/kamal-2-12-deploy-internals/) 的滚动部署会变成"每台机器各编一次"。
- `public/assets` 交给 Nginx/CDN 直出，`X-Cache`/`cache-control: public, max-age=31536000, immutable`；HTML 一律 `no-cache`。
- CSS 的 `url()` 会被改写，JS 里不会——忘了 `RAILS_ASSET_URL` 的症状是"开发正常、生产 404"。
- Turbo 项目记得给 `<link rel="stylesheet">` 加 `data-turbo-track="reload"`，否则部署后旧页面不会整页刷新（机制在 [Turbo 源码那篇](/posts/turbo-drive-source/)）。

## 六、验收清单

改完资产方案后，这十条都能用命令或截图自证：

1. `bin/rails assets:precompile` 在**干净容器**里成功，且 `public/assets/.manifest.json` 存在。
2. `git status` 干净：`app/assets/builds/` 与 `public/assets/` 都没被提交。
3. 首页 HTML 里 CSS/JS URL 都带 32 位以上 hex 指纹。
4. 改一行 CSS，重新部署，**只有那一个文件的指纹变化**。
5. 断网/禁 JS 情况下页面仍可读（渐进增强）。
6. Lighthouse 移动端：LCP ≤ 2.5s、CLS ≤ 0.1、INP ≤ 200ms。
7. 图片请求里存在 AVIF 或 WebP，且有 `srcset` 多档。
8. Active Storage 头像走的是 `redirect`（或你明确选了 `proxy`），未经签名的 URL 返回 4xx。
9. 变体首次访问不落在请求线程里（`preprocessed: true` 或后台任务生成）。
10. 部署后旧页面通过 `data-turbo-track` 触发整页刷新，不出现样式错乱。

## 七、该看的 talk

| 讲者 | 标题 | 时长 | 看点 |
| --- | --- | --- | --- |
| Breno Gazzola | [Propshaft and the Modern Asset Pipeline](https://www.youtube.com/watch?v=yFgQco_ccgg)（Rails World 2023） | 23:37 | Propshaft 的动机与 gem 分工，讲者是真写过它的人 |
| Adam Wathan | [Tailwind CSS: It looks awful, and it works](https://www.youtube.com/watch?v=TNXM4bqGqek)（Rails World 2023） | 30:53 | "关注点分离"为什么不适用于 HTML 与 CSS |
| Typecraft | [Simplifying asset management with Propshaft](https://www.youtube.com/watch?v=WbvJ1dIO9Ts)（Rails 8 Unpacked） | 14:03 | 15 分钟把一个真实应用的管线换成 Propshaft |
| Rafael França | [How Sprockets works](https://www.youtube.com/watch?v=CzFFYelG7WY)（RailsConf 2016） | 30:08 | 处理器链与依赖解析的原始设计，读老代码库前值得看 |
| Richard Schneeman | [Saving Sprockets](https://www.youtube.com/watch?v=imE397wVWgY)（RailsConf 2016） | 38:07 | 性能视角：为什么老管线在当年就必须打补丁 |