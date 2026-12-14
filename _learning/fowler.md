---
title: Fowler 概念索引
icon: fas fa-book-open
blurb: 把 martinfowler.com 上那些真正会改变决策的条目挑出来：PoEAA 的模式、bliki 的判断、文章的论证，按"读完能不能动手"分三档。
order: 31
group: engineering
---

martinfowler.com 混着四种完全不同的东西：**目录页**（PoEAA 的四十来个模式，每条一百多字）、
**bliki**（四百多条短判断，通常一句话说"什么时候不要这么做"）、**长文章**（一个决策的完整论证）、
以及书。把它们当一本书读会浪费时间，因为它们的用法不一样：

- **目录页**用来**给已经在做的事命名，然后看见代价**。它不告诉你该怎么做，它告诉你这件事你已经付了什么。
- **bliki** 用来**拿判据**。三百到八百字，一个判断，读完就能用。
- **长文章**用来**做决策前读一遍**，尤其是要说服别人的时候。

这张表按"读完能不能动手"分三档：**core**（改变取舍，先读）、**read**（做那个决策时读一遍）、
**skip**（只有词汇和考古价值）。

<details markdown="1">
<summary>English</summary>

martinfowler.com mixes four different things: the **catalog** (about forty PoEAA patterns, each a hundred words), the **bliki** (hundreds of short judgments, usually "when *not* to"), long **articles** (a complete argument for one decision), and books. Reading them as one corpus wastes time, because their uses differ: a catalog page helps you **name what you're already doing and see its cost**; a bliki entry gives you a **criterion** you can apply immediately; an article is worth one read **before you make that decision**, especially when you need to persuade someone.

This index grades by actionability: **core** (changes a trade-off you're making), **read** (worth one read when that decision comes up), **skip** (vocabulary and archaeology).

</details>

## 为什么单开一栏

因为它和 [一线工程博客精读](/learning/engineering-blogs/) 的读法相反：那边读的是公司对自己系统的复盘，
有数字、有时间线；这边读的是**一个已经沉淀了二十年的概念系统**，很多条目的价值不在于"新"，而在于
它把一件事的代价说清楚了，以至于你今天撞上时能立刻认出来。

最典型的是 PoEAA：它不是设计方法，而是一张**组合表**。同一批模式，Rails 挑了 Active Record，
SQLAlchemy 挑了 Data Mapper + Unit of Work + Identity Map——每一种挑法都换走了别的东西。
所以读它的正确姿势是：**先看你的框架挑了哪几个、省掉了哪几个**，而不是照着目录实现一遍。

已经写过三篇，正好是三种"省掉之后要自己补"的场景：

- [Rails 的 Active Record 省掉了什么](/posts/rails-active-record-missing-patterns/) —— Unit of Work 与 Identity Map 的缺席
- [一个 HTTP 请求就是一次长事务](/posts/rails-offline-locking/) —— 乐观锁与悲观锁的实际形状
- [Expand/Contract：把 Parallel Change 用在 Rails 迁移上](/posts/rails-expand-contract-migrations/) —— 零停机改 schema

## core：先读这几条

{% assign fw = site.data.fowler %}
{% assign core = fw.entries | where: "verdict", "core" %}

| 概念 | 一句话 | 本站 |
| --- | --- | --- |
{% for e in core %}| [{{ e.title }}]({{ e.url }}) | {{ e.note }} | {% if e.post %}[精读]({{ e.post | relative_url }}){% else %}—{% endif %} |
{% endfor %}

## read：做那个决策时再读

{% assign read = fw.entries | where: "verdict", "read" %}

| 概念 | 一句话 | 本站 |
| --- | --- | --- |
{% for e in read %}| [{{ e.title }}]({{ e.url }}) | {{ e.note }} | {% if e.post %}[精读]({{ e.post | relative_url }}){% else %}—{% endif %} |
{% endfor %}

## skip：只需要知道它存在

{% assign skip = fw.entries | where: "verdict", "skip" %}

| 概念 | 为什么可以先不读 |
| --- | --- |
{% for e in skip %}| [{{ e.title }}]({{ e.url }}) | {{ e.note }} |
{% endfor %}

## 三条阅读路线

| 路线 | 顺序 | 时间 |
| --- | --- | --- |
| 后端工程师补地基 | Active Record → Data Mapper → Unit of Work → Identity Map → Lazy Load → 两个 Offline Lock → Anemic Domain Model → Technical Debt Quadrant | 4 小时 |
| 架构决策（拆不拆服务） | Microservices → Microservice Trade-Offs → Microservice Premium → Monolith First → Strangler Fig → Branch by Abstraction → Patterns of Legacy Displacement | 2 小时 |
| 改 schema / 改接口 | Evolutionary Database Design → Parallel Change → Branch by Abstraction → （对照 `strong_migrations` 的报错） | 1 小时 |

## 怎么加一条

只碰一个文件：`_data/fowler.yml`。加一条 `id / kind / title / url / published / verdict / note`，
写了文章就补 `post: /posts/<slug>/`，本页三张表自动更新。

判据只有一句：**这条能不能落到"某个决策"或"某个文件"上**。落不到就放 `skip`，别为了凑数把 bliki 全搬进来。

## 相关专栏

- [一线工程博客精读](/learning/engineering-blogs/) —— 公司自己写的复盘，机制 + 数字 + 代价
- [GitLab 架构剖析](/learning/gitlab/) —— 用真实代码对照 DDD、整洁架构、六边形
- [软件工程与架构](/categories/engineering/) —— 本站的工程类文章归档
