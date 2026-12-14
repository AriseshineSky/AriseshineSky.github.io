---
title: Spree 升级观察
icon: fas fa-cart-shopping
blurb: 跟着 Spree Commerce 的发布读一个 Rails 电商引擎：4.x 维护、5.x 拆前后端、6.0 重写 core，API 从 v2 双线走到 v3 单线，模型层在这一步整体换了名字。
order: 23
group: rails
---

选 Spree 的理由和选 Rails 源码一样：它是**还在维护的、体量足够大的 Rails 单体电商**，而且最近五年经历了三种完全不同的变化——
维护期、把前后端拆开、直接重写 core。这三段正好回答了三个问题：一个 Rails 引擎怎么老去、怎么把前端交出去、以及**当下决心重写时，
数据模型会怎么重新切分**。

本栏只看三样东西：**版本与升级路径**（哪一版改了什么、Rails/Ruby 基线）、**模型层**（哪些模型改名/拆分/新增/移除）、
**API**（v2 到 v3 的契约变化）。不看营销稿，也不复述功能列表——功能列表官方 Changelog 里都有，这里只留会影响你代码结构的部分。

<details markdown="1">
<summary>English · What this column is</summary>

Spree is worth reading for the same reason as Rails source: it is a **maintained, large-enough Rails monolith for commerce**, and it went through three genuinely different phases in five years — maintenance, handing the frontend out of core, and a full rewrite of core. Those phases answer three questions: how a Rails engine ages, how a team gives up owning the frontend, and **how the data model gets re-cut when someone decides to rewrite**.

This column covers exactly three things: versions and upgrade paths (which release changed what, on which Rails/Ruby baseline), the model layer (renamed, split, new, dropped), and the API (v2 to v3 contractual changes). No marketing, no feature-list paraphrase — the official changelog has those; here we keep only what changes the shape of your code.

</details>

## 三条主线

| 阶段 | 版本 | 变化的性质 | 你该关心什么 |
| --- | --- | --- | --- |
| 维护期 | 4.0 – 4.10（2019-10 → 2024-09） | 跟着 Rails 升级，前端还长在 core 里 | 老项目要动的地方最少，但 Admin/Storefront 的定制绑在 ERB 上 |
| 拆前端 | 5.0 – 5.6（2025-04 → 2026-07） | 旧 storefront/backend gem 移除，新 Admin 与 Next.js Storefront 变成独立包；Rails 7.2 / Ruby 3.2 | 升级是**前端整体重做**，后端反而相对稳 |
| 重写 core | 6.0 – 6.1（2026-10 → 2026-12） | core 重写：marketplace、B2B、库存、配送、售后、报表、数据隐私 | 模型层整体换名字，API 只剩 v3 |

一句话总结这三段：**5.0 动的是前端，6.0 动的是模型和 API**。如果你只想知道"后端 API 变没变"，答案是——
5.x 期间 API 从 v2 走到 v3（换契约，不换领域），6.0 才是领域模型整体重构，v3 成为唯一版本、旧路径统一返回 410。

## 版本时间线

日期取自 git tag 的提交时间，不是文章发布日期。

{% assign sp = site.data.spree %}
{% assign eras = "4.x,5.x,6.x" | split: "," %}
{% for era in eras %}
### {{ era }}

| 版本 | 日期 | 一句话 |
| --- | --- | --- |
{% assign vs = sp.versions | where: "era", era %}
{% for v in vs %}| `{{ v.tag }}` | {{ v.date }} | {{ v.headline }} |
{% endfor %}

{% endfor %}

## 模型层对照（4.10 → 6.x）

`kind` 四类：**rename**（改名，留别名）、**split**（拆成多个概念）、**new**（新领域）、**dropped**（移除或降级为数据）。

| 4.10 的模型 | 6.x 的落点 | 性质 | 说明 |
| --- | --- | --- | --- |
{% for m in sp.model_map %}| `{{ m.old }}` | `{{ m.new }}` | {{ m.kind }} | {{ m.note | replace: "\n", " " }} |
{% endfor %}

## API 形状

| 版本 | 路径 | 存在期 | 认证 | 现状 |
| --- | --- | --- | --- | --- |
{% for a in sp.api %}| {{ a.version }} | `{{ a.paths }}` | {{ a.era }} | {{ a.auth | replace: "\n", " " }} | {{ a.status }} |
{% endfor %}

## 分章

{% assign col = site.data.columns | where: "slug", "spree" | first %}
{% assign chapters = site.categories["spree"] | sort: "date" %}
目前 **{{ chapters | size }}** 篇。

{% for topic in col.topics %}
{% assign n = 0 %}{% for p in chapters %}{% if p.categories contains topic.slug %}{% assign n = n | plus: 1 %}{% endif %}{% endfor %}
{% if n > 0 %}
### {{ topic.title }} <span class="text-muted">({{ n }})</span>

<ul>
{% for p in chapters %}{% if p.categories contains topic.slug %}<li><a href="{{ p.url | relative_url }}">{{ p.title }}</a> <span class="text-muted">· {{ p.date | date: "%Y-%m-%d" }}</span></li>
{% endif %}{% endfor %}</ul>
{% endif %}
{% endfor %}

## 怎么加一篇

只碰两个文件：

1. **写文章** —— `_posts/YYYY-MM-DD-<slug>.md`，`categories: [spree, <topic>]`（topic 见 `_data/columns.yml` 的 `spree` 段：`upgrades` / `models` / `api`），照 [`docs/bilingual-post-template.md`](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/docs/bilingual-post-template.md)。
2. **登记** —— `_data/spree.yml` 里补版本行、模型对照行或 API 行；本页三张表与分章都是它渲染的。

引用 Spree 源码时按仓库约定：正文写 `spree/core/app/models/spree/cart.rb:2-5` 这种纯文本，文末源码索引钉住 tag：

```bash
python3 tools/source_index.py --repo spree/spree --ref v6.1.0 --note "spree 6.1.0" --write _posts/xxx.md
```

## 相关专栏

- [Rails 框架源码研究](/learning/rails-activerecord/) —— Spree 的模型层全部建在 Active Record 之上，读它之前先读 AR。
- [模块化单体](/learning/modular-monolith/) —— 6.0 的 core 重写就是在回答"边界该切在哪"。
- [软件工程与架构](/categories/engineering/) —— 版本迁移、expand/contract 那一类文章。
