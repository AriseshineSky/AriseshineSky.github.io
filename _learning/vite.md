---
title: Vite 从入门到精通
icon: fas fa-bolt
blurb: 按"会用 → 知道为什么快 → 能写插件 → 能调生产构建"四级推进：dev 的按需 ESM 与依赖预构建、插件系统、生产构建与 chunk、SSR 与环境 API，最后落到 Rails 集成。
order: 36
group: tools
---

Vite 的资料不缺，缺的是**顺序**：官方文档是按功能组织的（Guide / Config / Plugin API），照着读很容易停在"会配 `vite.config.js`"，
而不知道冷启动为什么快、插件在 dev 和 build 里各被调用几次、生产产物的体积是谁决定的。这个专栏按四个阶段重排：

1. **会用**（第 1 章）：dev server 的两段式设计——依赖预构建 + 按需 ESM——以及它和打包式 dev server 的差别。
2. **知道为什么**（第 4 章）：`optimizeDeps` 的边界、缓存失效、monorepo 里的 linked dep 为什么会被当源码。
3. **能扩展**（第 2 章）：插件系统。Rolldown 兼容 hooks 与 Vite 专有 hooks 各管什么，`enforce` 的七段顺序，虚拟模块怎么写。
4. **能上线**（第 3、5–8 章）：target 与 baseline、chunk 策略、库模式、SSR/环境 API、Rails 集成、Webpack 迁移。

判断标准始终是同一条：**读完能改一个配置或写一个插件，并且能解释它为什么有效**。

<details markdown="1">
<summary>English · What this column is</summary>

Vite documentation is abundant; what's missing is an order. The official docs are organised by feature (Guide / Config / Plugin API), which makes it easy to stop at "I can write a `vite.config.js`" without knowing why startup is fast, how many times a plugin hook runs in dev versus build, or what determines the size of the production bundle.

This column re-orders it into four stages: **using it** (ch. 1: the two-part dev design — pre-bundled dependencies plus on-demand ESM), **understanding it** (ch. 4: `optimizeDeps`, cache invalidation, monorepo linked deps), **extending it** (ch. 2: Rolldown-compatible hooks versus Vite-specific hooks, the seven-segment `enforce` order, virtual modules), and **shipping it** (ch. 3, 5–8: target/baseline, chunking, library mode, SSR and the Environment API, Rails integration, migrating from Webpack).

One criterion throughout: after reading, you can change a config or write a plugin **and explain why it works**.

</details>

## 版本脉络

Vite 的历史可以一句话概括：**把两条管线合并成一条**。2.x 到 7.x 都是"dev 用 esbuild、build 用 Rollup"，8.0 把两者换成一个 Rust 写的打包器（Rolldown，配 Oxc 做解析/转换/压缩）。

| 版本 | 日期 | 主题 |
| --- | --- | --- |
{% assign vt = site.data.vite %}
{% for v in vt.versions %}| `{{ v.tag }}` | {{ v.date }} | {{ v.headline }} |
{% endfor %}

当前 latest：**{{ vt.latest }}**。

## 学习路径

八章分四段。**每章都给一个"能做什么"的验收目标**，做不到就说明还没读懂。

{% assign chapters = vt.chapters | sort: "order" %}

| 章 | 标题 | 读完能做到 | 状态 |
| --- | --- | --- | --- |
{% for c in chapters %}| {{ c.order }} | {% if c.post %}[{{ c.title }}]({{ c.post | relative_url }}){% else %}{{ c.title }}{% endif %} | {{ c.goal }} | {% if c.status == "done" %}已写成{% else %}待整理{% endif %} |
{% endfor %}

## 已写成

{% assign done = chapters | where: "status", "done" %}
{% for c in done %}
### {{ c.order }}. [{{ c.title }}]({{ c.post | relative_url }})

{{ c.goal }}
{% endfor %}

## 待整理

{% assign todo = chapters | where: "status", "todo" %}
{% for c in todo %}
- **{{ c.order }}. {{ c.title }}**（`{{ c.topic }}`）—— {{ c.goal }}
{% endfor %}

## 怎么加一篇

只碰两个文件，和 [Spree 升级观察](/learning/spree/) 是同一套机制：

1. **登记** —— `_data/vite.yml` 的 `chapters` 里把对应章节 `status` 改 `done`、填 `post: /posts/<slug>/`。
2. **写文章** —— 照 [`docs/bilingual-post-template.md`](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/docs/bilingual-post-template.md)
   写 `_posts/YYYY-MM-DD-<slug>.md`，`categories: [vite, <topic>]`（topic 见 `_data/columns.yml` 的 `vite` 段：`basics` / `plugins` / `build` / `ssr` / `integration`）。

引官方文档时给 **URL + 访问日期**，不写行号——文档随版本改，行号必然漂。只有引 Vite 源码本身时，才用
`tools/source_index.py` 钉住 tag（`--repo vitejs/vite --ref v8.4.3`）。

## 相关专栏

- [Rails 框架源码研究](/learning/rails-activerecord/) —— 第 7 章要对照 `vite_ruby` 与 Rails 的 asset 管线。
- [Spree 升级观察](/learning/spree/) —— 同一个"版本 + 迁移"的读法，只是换成一个 Rails 引擎。
- [工具链与环境](/categories/tooling/) —— 构建、容器与本地环境那一类文章。
