---
title: "Rails 单体的数据库瓶颈：开源样本、工程复盘与 talk 阅读地图"
date: 2026-12-16 01:00:00 +0800
categories: [rails, performance]
tags: [rails, ruby, database, postgresql, mysql, scaling, sharding, active-record, talks, reading-map]
description: >-
  单体应用最先撞到的通常是数据库，但「数据库是瓶颈」不等于「查询慢」或「应用是 IO-bound」。
  这篇把可读的材料分成四组：GitLab、Canvas/Switchman、Discourse、Mastodon 的开源实现；
  Shopify、GitHub、Instacart 的公开扩容复盘；RailsConf / Rails World 的相关 talk；
  以及 ActiveRecord 自己提供的连接池、多库与分片接口，最后给一条按症状选材料的阅读顺序。
---

> 专栏入口：[Rails 单体的数据库管理 · 阅读地图](/learning/rails-database/)。
> 查询与核对时间：2026-12-16。文中把「开源应用本身」与「公开复盘/开源组件」分开标注；
> 站内相关：[Rails 与 PostgreSQL 研究](/learning/rails-postgres/)、[Active Record 源码研究](/learning/rails-activerecord/)、
> [Rails 后端进阶地图](/learning/rails-backend/)、[从一条 New Relic 链接读出 Rails 的数据库画像](/posts/newrelic-rails-db/)。

"单体应用，最先来到瓶颈的是 DB"这句话在扩容语境下基本成立，但很容易被误读成
"所以 Rails 应用都是 IO-bound，Ruby 性能不重要"。byroot 在
[The Mythical IO-Bound Rails App](https://byroot.github.io/ruby/performance/2025/01/23/the-mythical-io-bound-rails-app.html)
里把两件事拆开了：

- **scale** 是"流量涨 10 倍时还能不能以接近线性的成本接住"；无状态 Rails 进程加机器就行，
  关系型数据库默认不能水平扩，所以它是最先需要认真处理的部件。
- **latency / performance** 是"一次请求的时间花在哪"；绝大多数正常索引的查询不到几毫秒，
  大部分 Rails 性能问题（N+1、缺索引）其实是 bug，不是系统注定 IO-bound 的证据。

这篇不重复讲 Active Record 的 API，也不把"拆微服务"当默认答案。它整理的是**可以直接打开读的样本**：
开源 Rails 单体怎么管理数据库、一线公司怎么把单库撑到极限、哪些 talk 值得看，以及读完之后回到
Rails 的哪几个文件。

## TL;DR

| 场景 | 先读 | 能拿到什么 |
| --- | --- | --- |
| 校正"DB 是瓶颈"这个概念 | [byroot: The Mythical IO-Bound Rails App](https://byroot.github.io/ruby/performance/2025/01/23/the-mythical-io-bound-rails-app.html) | scale vs latency、CPU 饥饿为何看起来像 IO、何时该加并发/何时该减并发 |
| 想看最完整的开源 Rails 单体数据库文档 | [GitLab Database guidelines](https://docs.gitlab.com/development/database/) | 多库、迁移/后台迁移、分区、查询规范、连接池、`db-lab` |
| 想看 ActiveRecord 多 shard 的真实实现 | [Canvas LMS](https://github.com/instructure/canvas-lms) + [Switchman](https://github.com/instructure/switchman) | 多租户/多 shard 路由、默认 shard、跨 shard 关联 |
| 想看单库到极限后的两条路 | [Shopify pods](https://shopify.engineering/a-pods-architecture-to-allow-shopify-to-scale)、[GitHub 分区](https://github.blog/engineering/infrastructure/partitioning-githubs-relational-databases-scale/)、[Instacart 多 Postgres](https://tech.instacart.com/scaling-at-instacart-distributing-data-across-multiple-postgres-databases-with-rails-13b1e4eba202) | 按租户分片（podding）、按领域垂直分区、按业务拆多个数据库 |
| 想把生产经验接回 Rails 机制 | [Rails 多数据库指南](https://guides.rubyonrails.org/active_record_multiple_databases.html) + `database_selector.rb` / `connection_pool.rb` / `query_cache.rb` | role/replica 路由、连接池租借、query cache、`disable_joins`、`load_async` |
| 想听人讲 | [RailsConf 2022: Andrew Atkinson](https://www.youtube.com/watch?v=CIYbpYKrX8Y)、[RailsConf 2023: Shopify Trilogy](https://www.youtube.com/watch?v=tHiIhZPKClI)、[RailsConf 2018: Eileen Uchitelle](https://speakerdeck.com/eileencodes/railsconf-2018-the-future-of-rails-6-scalable-by-default)、[Rails World 2026: Sharding Is Hard](https://rubyonrails.org/world/2026/sessions/sharding) | PostgreSQL/Rails 扩缩容、数据库客户端迁移、多库设计、分片落地 |

<details markdown="1">
<summary>English</summary>

"The database is the first bottleneck in a monolith" is mostly true at scale, but it is easy to misread as "Rails apps are IO-bound so Ruby performance does not matter." byroot's *The Mythical IO-Bound Rails App* separates two questions: **scale** (can you handle 10× traffic at near-linear cost? stateless Rails servers scale horizontally, relational databases do not) and **latency** (most well-indexed queries take a couple of milliseconds; most Rails "database issues" — N+1s, missing indexes — are bugs, not proof that the system is inherently IO-bound). This post is a reading map: open-source Rails monoliths with real database management (GitLab, Canvas/Switchman, Discourse, Mastodon), detailed public scaling writeups (Shopify, GitHub, Instacart), relevant talks, and the Rails/ActiveRecord files to read after the case studies.

</details>

## 一、为什么是数据库，而不是先拆微服务

把 Rails 单体的数据库问题按"墙"的顺序拆开，会更清楚每份材料在解决哪一层：

```text
应用层：无状态 Puma 进程 → 加机器/加进程基本线性
   ↓
单库：连接数、CPU、IOPS、锁、复制延迟、备份时间 → 先纵向升配 + 读写分离
   ↓
连接层：PgBouncer / connection pool / 连接预算 → 保护数据库不被应用线程打满
   ↓
单表/单库过大：归档、分区、垂直拆库（按领域）
   ↓
单机放不下：分片（按租户/用户/业务键）→ podding、Vitess、Switchman、多库
   ↓
架构：模块化单体 / 服务拆分（解决的是组织和部署边界，不是免费的数据库扩容）
```

大多数 Rails 单体在走到"分片"之前，先要处理的是：N+1 与缺失索引、连接池配置、
读写分离有没有真正生效、后台任务和 Web 请求是否在抢同一个数据库、以及热点表和慢查询。
这也是为什么这份地图把 **可观测性** 和 **Active Record 机制** 放在案例之后而不是之前：
先知道你现在的数据库负载长什么样，再看别人怎么改。

## 二、开源 Rails 单体：文档 + 源码

### 2.1 GitLab：最系统的公开数据库文档

GitLab 是规模最大的公开 Rails 单体之一，数据库文档几乎可以当一本"Rails 单体数据库工程手册"读：

- [Database development guidelines](https://docs.gitlab.com/development/database/) — 迁移、约束、外键、
  查询性能、连接池、N+1、数据库评审规则；
- [Multiple databases](https://docs.gitlab.com/development/database/multiple_databases/) — `main` / `ci` / `sec`
  三库如何拆分、跨库查询怎么处理；
- [Scalability](https://docs.gitlab.com/development/scalability/) — 数据库在整体参考架构中的位置；
- [Database architecture guidelines](https://handbook.gitlab.com/handbook/engineering/architecture/guidelines/database/) —
  什么时候分库/分表、如何演进；
- [后台操作与批量后台迁移](https://docs.gitlab.com/development/database/background_operations/) — 大表变更
  不在一个 migration 里硬做，而是拆成可暂停、可观察的后台任务；
- [Partitioning](https://docs.gitlab.com/development/database/partitioning/) — 大表按时间/范围分区；
- 源码入口：`lib/gitlab/database.rb` 以及 `Gitlab::Database::*` 系列（例如 `db-lab` 工具）。

**核心结论**：GitLab 的做法不是"先拆微服务"，而是把数据库行为写成可评审的规则：

- GitLab.com 实际跑在 `main` / `ci` / `sec` 多个数据库上，单库/多库可以通过配置演进，
  应用层按连接/角色选择，而不是在业务代码里散落跨库查询；
- 大表变更不能靠一个 migration 硬改：先加约束/索引（必要时 `CONCURRENTLY`、`NOT VALID`），
  再用 batched background migration 分批回填/清理，过程可暂停、可观察、可重试；
- 分区是表级治理工具，不是性能银弹：先确认查询模式能裁剪分区，再处理分区维护与外键；
- `db-lab`、查询规范与数据库评审把"慢查询/N+1/锁等待"变成合并前的检查项。

**适合怎么读**：把它的文档当 checklist，对照你当前项目的 migration、外键、索引和连接池配置；
不要一开始就读所有源码。先挑"多库"和"分区"两篇，带着问题去读 `database.rb` 的组织方式。

### 2.2 Canvas LMS + Switchman：多租户多 shard 的 Rails 实现

Canvas LMS 是大型开源 Rails 应用，PostgreSQL 主库加上 `switchman` 做多 shard 支持：

- [`instructure/switchman`](https://github.com/instructure/switchman) — ActiveRecord 扩展，提供多 shard、
  默认 shard、跨 shard 关联与按 shard key 路由；
- [`canvas-lms` 的 `config/database.yml.example`](https://github.com/instructure/canvas-lms/blob/master/config/database.yml.example) —
  多 shard 配置长什么样；
- [`canvas-lms/AGENTS.md`](https://github.com/instructure/canvas-lms/blob/master/AGENTS.md) —
  仓库级架构说明里对 sharding 的入口描述。

**核心结论**：Switchman 把"分片"做成 ActiveRecord 的扩展，而不是另起一套 DAO：

- 数据库服务器定义在 `database.yml`，shard 元数据存在"默认 shard"的一张表里；默认 shard 是
  `database.yml` 中 test/development/production 指向的那个库，跨 shard 的公共表可以留在默认 shard；
- 支持多个 shard 类别（例如按租户、按时间或其他维度）、运行时创建 shard、以及同一台 PostgreSQL
  上通过 schema 承载多个 shard；
- 查询基础设施会自动推断应该去哪个 shard 执行，并做必要的分片键/外键转换；关联支持跨 shard
  引用，甚至多 shard 关联；
- 代价是：跨 shard JOIN/事务仍然受限，业务代码必须知道"当前默认 shard 是哪一个"，并且 shard
  迁移、备份、连接池都要单独治理。

**适合怎么读**：如果你要做"同一个 Rails 应用，多租户/多 shard，但不想一开始拆服务"，先读
Switchman 的 README 和 Canvas 的 shard 配置，再看 Rails 自己后来内置的多数据库/role 路由
（`database_selector.rb`）和它有什么不同。注意 Canvas 的方案偏"按 shard 分库 + 默认共享库"，
和 Shopify 的 pod（每个 pod 一份完整应用+数据库）不是同一种粒度。

### 2.3 Discourse：长期运行的 PostgreSQL Rails 单体

Discourse 是另一个公开的长时间运行 Rails 单体，它的公开材料更偏**运维与性能文化**：

- [Standing on the Shoulders of a Giant Elephant: Upgrading Discourse to PostgreSQL 13](https://blog.discourse.org/2021/04/standing-on-the-shoulders-of-a-giant-elephant/) —
  一次生产 PostgreSQL 大版本升级的完整决策与测量；
- [Driving Continuous Improvement at Scale](https://meta.discourse.org/t/driving-continuous-improvement-at-scale/388880) —
  长期性能改进如何组织；
- [Sam Saffron: Off the Rails（RedDotRuby 2015）](https://www.youtube.com/watch?v=aP5NNkzb4og) —
  较老但经典的 talk：Discourse 在哪里扩展/绕过 Rails 默认路径，MiniProfiler 和查询优化的思路。

**核心结论**：Discourse 的材料更像"长期运行 Rails 单体的维护手册"：

- PostgreSQL 大版本升级要按工作负载和扩展兼容性逐项评估，并用实际查询性能与延迟验证，
  不能只看版本号；
- 性能改进是持续过程：先建立可重复的基准和 profiler（MiniProfiler、慢查询日志），再逐项消除
  N+1、缺索引和热点路径；
- 大量 Rails 工程问题最终落在"哪些查询不该由 ORM 生成、哪些结果应该缓存/预计算"，
  而不是换一个数据库。

**适合怎么读**：把 Discourse 当作"没有超大流量、但长期运行、查询模式复杂"的 Rails 单体的样本；
重点关注它的慢查询定位方式、缓存/预计算、以及 PostgreSQL 版本升级前后的指标。

### 2.4 Mastodon：连接预算与 PgBouncer 的工程文档

Mastodon 的官方文档 [Scaling up your server](https://docs.joinmastodon.org/admin/scaling/) 直接给出
Rails/Puma/Sidekiq 与 PostgreSQL 连接数的关系：`DB_POOL`、流式服务连接、PgBouncer 与只读副本的位置。
第三方长文 [Scaling Mastodon: The Compendium](https://hazelweakly.me/blog/scaling-mastodon/)
把连接池、PgBouncer、PostgreSQL 参数和容量估算串起来，适合在你被"连接数打满"卡住时读。

**核心结论**：

- 连接预算是乘法题：Web 进程数 × Puma 线程数 + Sidekiq 并发 + 流式/其他服务，每一路都要算进
  PostgreSQL 的 `max_connections` 或 PgBouncer 池；`DB_POOL` 不能只按单进程线程数拍脑袋；
- 应用侧连接池与 PgBouncer 的连接模式必须一致：transaction pooling 下要评估 prepared statement
  兼容性，session 固定连接会限制复用；
- 读多写少时先加只读副本并确认路由/一致性窗口，再考虑分片；
- 同步/流式服务（streaming）是独立的连接消耗方，不能和 Web 共用一套无上限的连接预算。

### 2.5 Rails 框架自己：读文档不如读这三个文件

Rails 的数据库抽象不只在指南里，真正影响你线上行为的是几个源码文件：

| 文件 | 读它能回答的问题 |
| --- | --- |
| [`active_record/connection_adapters/abstract/connection_pool.rb`](https://github.com/rails/rails/blob/main/activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb) | 连接怎么借、怎么还、超时/空闲回收、线程与连接池的关系 |
| [`active_record/database_selector.rb`](https://github.com/rails/rails/blob/main/activerecord/lib/active_record/database_selector.rb) | 读请求怎么路由到 replica、写后读一致性窗口怎么处理 |
| [`active_record/query_cache.rb`](https://github.com/rails/rails/blob/main/activerecord/lib/active_record/query_cache.rb) | 查询缓存在请求/作业边界何时启用、何时清空、结果集何时释放 |
| [`active_record/associations.rb`](https://github.com/rails/rails/blob/main/activerecord/lib/active_record/associations.rb) 的 `disable_joins` | 跨库/跨 cluster 关联为什么不能直接 JOIN，Rails 怎么拆查询 |

配合官方指南：[Active Record Multiple Databases](https://guides.rubyonrails.org/active_record_multiple_databases.html)、
[Active Record Query Interface](https://guides.rubyonrails.org/active_record_querying.html)、
[Configuring Rails Applications](https://guides.rubyonrails.org/configuring.html)。
功能面重点关注：`load_async`（并发加载查询）、`strict_loading`（提前暴露 N+1）、`insert_all` / `upsert_all`
（批量写）、`disable_joins`（跨库关联）、role + replica 路由。

**核心结论**：Rails 把"多库"拆成两个正交概念：**role**（writing / reading / custom）决定连哪个库，
**shard**（默认/分片）决定数据在哪个水平分片；`database_selector.rb` 负责按 HTTP method、时间窗口
和写操作把查询切到 replica，`connection_pool.rb` 把连接和线程一一租借并负责回收。很多线上事故
不是"数据库慢"，而是 `pool` 小于实际线程数、或 `connected_to` 块漏包导致查询跑错角色。

## 三、不是开源应用，但复盘写得最细的三家公司

这三家的应用代码不开源，但工程博客/开源组件足够具体；**把它们当设计案例，不要当可直接抄的代码**。

### 3.1 GitHub：虚拟分区 → 物理分区 → 跨 cluster 关联

原始架构和多数 Rails 应用一样：一个主 MySQL cluster `mysql1` 存用户、仓库、issue、PR 等大部分数据，
再靠只读副本和 ProxySQL 分担读流量。随着规模增长，每次扩容都变成"换更大的机器"，
任何影响 `mysql1` 的故障都会影响全站。2019 年他们开始分区改造：

- [Partitioning GitHub’s relational databases to handle scale](https://github.blog/engineering/infrastructure/partitioning-githubs-relational-databases-scale/) —
  第一步不是拆库，而是**虚拟分区**：把经常一起 JOIN/事务的表归成一个 schema domain，记录在
  `db/schema-domains.yml`，再用 SQL linter 检查每个表有 domain、查询/事务不跨 domain；
  边界稳定后再做物理迁移（垂直 sharding 工具移动表组，尽量不停机）。文中给的结果是：
  原先 `mysql1` 所在主机在 2021 年负载下降约 **50%**。
- [Adding support for cross-cluster associations to Rails 7](https://github.blog/developer-skills/application-development/adding-support-cross-cluster-associations-rails-7/) —
  表被拆到不同 cluster 后，ActiveRecord 的跨 cluster 关联需要拆成多次查询；这最终推动了 Rails 的
  `has_many` 的 `disable_joins` 与跨 cluster association 支持。
- [Upgrading GitHub.com to MySQL 8.0](https://blog.github.com/engineering/infrastructure/upgrading-github-com-to-mysql-8-0/) —
  GitHub 用 Vitess 做水平分片的背景；如果你只关注 Rails，读前两篇更直接。

**对单体的启发**：先画清楚"哪些表必须待在同一事务/同一个 JOIN 里"，用 lint/测试固化边界，
再谈物理拆库；否则拆完只会把 JOIN 变成 N+1 或分布式事务。

### 3.2 Shopify：podding（按租户分片）与在线 shard 均衡

- [A Pods Architecture To Allow Shopify To Scale](https://shopify.engineering/a-pods-architecture-to-allow-shopify-to-scale) —
  2015 年纵向升配走到尽头，只能按 shop 分片；但单纯分片又带来新问题：代码里到处是
  `Sharding.with_each_shard`，任一 shard 故障都会拖垮跨 shard 操作。2016 年他们改成 **pod**：
  一个 pod 是一组 shop + 一套完全隔离的数据存储；应用服务器、job worker、负载均衡可以共享，
  但一次请求/工作单元只能落在一个 pod，不允许跨 pod 操作。
- 路由靠负载均衡器里的 **Sorting Hat**：按规则把请求匹配到 pod 并加 header，应用服务器按 header
  连接对应 pod 的数据库；每个 pod 绑定一对数据中心（active + recovery），**Pod Mover** 可在约一分钟内
  把一个 pod 迁到恢复中心且不丢请求/任务。
- [Shard Balancing: Moving Shops Confidently with Zero-Downtime at Terabyte-scale](https://shopify.engineering/mysql-database-shard-balancing-terabyte-scale) —
  分片之后的运维：热点 shard 怎么在线迁移。
- [Under Deconstruction: The State of Shopify’s Monolith](https://shopify.engineering/shopify-monolith) —
  为什么是模块化单体 + pod，而不是先拆微服务。
- [Shopify-Made Patterns in Our Rails Apps](https://shopify.engineering/shopify-made-patterns-in-our-rails-apps) —
  代码层的 modularization 模式。
- 开源组件：**Trilogy**（MySQL 客户端）与 ActiveRecord adapter；对应 talk 是下面的
  [RailsConf 2023: Migrating Shopify’s Core Rails Monolith to Trilogy](https://www.youtube.com/watch?v=tHiIhZPKClI)。

**对单体的启发**：分片不是"数据库层改个路由"，它会把故障域、部署、灾备和代码边界一起改掉；
Shopify 先接受分片，再补隔离（pod）、路由（Sorting Hat）和迁移工具（Pod Mover），顺序值得参考。

### 3.3 Instacart：一个 Rails 单体拆到多个 Postgres

- [Scaling at Instacart: Distributing Data Across Multiple Postgres Databases with Rails](https://tech.instacart.com/scaling-at-instacart-distributing-data-across-multiple-postgres-databases-with-rails-13b1e4eba202) —
  不是"微服务化"，而是在 Rails 单体内部按业务域拆成多个 PostgreSQL 数据库；适合对照
  GitHub 的垂直分区和 GitLab 的 `main`/`ci`/`sec` 多库。核心取舍是：**先保留单体代码库和部署，
  只把数据按领域切开**，用应用内的连接/模型选择路由，减少一次跨库事务和拆分服务的成本；
  代价是跨领域查询要做应用层 join 或接受最终一致。

另外，[GitLab: Scaling the GitLab database](https://about.gitlab.com/blog/scaling-the-gitlab-database/)
虽然写于 2017 年，但把"单主 + 只读副本 + PgBouncer，先不分片"的早期路径讲得很清楚，适合当历史基线。

## 四、公开演讲

| 年份 / 会议 | 演讲 | 链接 | 一句话看点 |
| --- | --- | --- | --- |
| RailsConf 2022 | **Puny to Powerful PostgreSQL Rails Apps** — Andrew Atkinson | [YouTube](https://www.youtube.com/watch?v=CIYbpYKrX8Y) · [讲者页](https://andyatkinson.com/pg-puny-powerful) | Rails + PostgreSQL 扩缩容的五个难点：索引、查询、schema、配置、运维；讲者著有 *High Performance PostgreSQL for Rails* |
| RailsConf 2023 | **Migrating Shopify’s Core Rails Monolith to Trilogy** — Adrianna Chang | [YouTube](https://www.youtube.com/watch?v=tHiIhZPKClI) | 大型 Rails 单体换数据库客户端/adapter：兼容性、灰度与回滚 |
| RailsConf 2018 | **The Future of Rails 6: Scalable by Default** — Eileen Uchitelle | [Speaker Deck](https://speakerdeck.com/eileencodes/railsconf-2018-the-future-of-rails-6-scalable-by-default) | Rails 6 多数据库支持的动机与设计；读 `database_selector.rb` 的前置材料 |
| Rails World 2024 | **The Myth of the Modular Monolith** — Eileen Uchitelle | [Rails World](https://rubyonrails.org/world/2024/day-2/opening-keynote-eileen) | 大型 Rails 单体的架构边界：拆分不是免费的，数据库瓶颈也不是靠拆服务自动消失 |
| Rails World 2026 | **Sharding Is Hard: Let’s Make It Easier!** — Tess Griffin | [Session](https://rubyonrails.org/world/2026/sessions/sharding) · [摘要](https://blog.superails.com/rails-world-2026-sharding-is-hard-let-s-make-it-easier) | 单库超出最大机器后，Rails/Postgres 水平分片的落地步骤：选 key、路由、事务边界 |
| RedDotRuby 2015 | **Off the Rails** — Sam Saffron | [YouTube](https://www.youtube.com/watch?v=aP5NNkzb4og) | 较老但经典：Discourse 在哪些地方扩展/绕过 Rails 默认路径做性能 |
| RailsConf 2020 | **Monoliths Between Microservices** — Vladimir Dementyev | [YouTube](https://www.youtube.com/watch?v=P6IXPM3zFTw) | 反方视角：先把单体模块化，而不是把数据库问题变成分布式问题 |

这些演讲可以按一条主线串起来：**先把查询和迁移做对（Andrew Atkinson）→ 再把数据库客户端和连接层
换稳（Shopify Trilogy）→ 需要多库/读写分离时用 Rails 自己的多库抽象（Eileen Uchitelle）→ 单库真的
到顶后再分片（Tess Griffin）**；Sam Saffron 与 Vladimir Dementyev 的两个 talk 则提醒你：性能优化
常常是先改掉 Rails 默认路径里不合适的部分，而模块化单体是分片/拆服务的前置条件，不是替代品。

## 五、按症状选材料

| 你看到的现象 | 先读什么 | 回到代码/配置看什么 |
| --- | --- | --- |
| 一个请求打几十/几百条 SQL | [New Relic 数据库画像](/posts/newrelic-rails-db/)、Discourse 性能文章、Andrew Atkinson talk | `strict_loading`、`includes`/`preload`、`load_async`、`Bullet`/`memory_profiler` |
| 连接池等待、`ActiveRecord::ConnectionTimeoutError` | [Mastodon scaling](https://docs.joinmastodon.org/admin/scaling/)、[Hazel Weakly compendium](https://hazelweakly.me/blog/scaling-mastodon/)、GitLab database guidelines | `database.yml` 的 `pool`、Puma/Sidekiq 线程数、PgBouncer 连接模式（`prepared_statements`） |
| 读写分离没生效 / 读写不一致 | [Rails 多数据库指南](https://guides.rubyonrails.org/active_record_multiple_databases.html)、Eileen 的 Rails 6 talk | `database_selector.rb`、`connected_to(role: :reading)`、replica 延迟窗口 |
| 单库 CPU/IOPS 到顶 | [GitLab Scalability](https://docs.gitlab.com/development/scalability/)、[GitLab 早期扩容复盘](https://about.gitlab.com/blog/scaling-the-gitlab-database/) | 慢查询、索引、缓存、只读副本、连接池，先别急着分片 |
| 单表/单库太大 | [GitLab Partitioning](https://docs.gitlab.com/development/database/partitioning/)、[GitHub 分区](https://github.blog/engineering/infrastructure/partitioning-githubs-relational-databases-scale/) | 大表归档、按时间/范围分区、垂直拆库（按领域） |
| 需要按租户/业务水平分片 | [Shopify pods](https://shopify.engineering/a-pods-architecture-to-allow-shopify-to-scale)、[Instacart 多库](https://tech.instacart.com/scaling-at-instacart-distributing-data-across-multiple-postgres-databases-with-rails-13b1e4eba202)、[Tess Griffin talk](https://rubyonrails.org/world/2026/sessions/sharding) | shard key、路由层、跨 shard 查询/事务、在线迁移与均衡 |
| 多租户但不想拆服务 | [Switchman](https://github.com/instructure/switchman)、Canvas 配置与 `AGENTS.md` | 默认 shard、跨 shard 关联、租户到 shard 的映射 |

## 六、建议的阅读顺序

1. **先校准概念**：读 byroot 的文章 + Andrew Atkinson 的 talk；确认你要解决的是扩容瓶颈、
   单请求延迟，还是连接池/查询 bug。
2. **读开源实现**：GitLab 的 Database guidelines → Multiple databases → Partitioning；
   同时打开 Rails 的 `connection_pool.rb` 和 `database_selector.rb`，把文档里的概念对到代码。
3. **读扩容案例**：GitHub 垂直分区 → Shopify pods/Shard Balancing → Instacart 多 Postgres；
   重点不是"它们最后用了什么"，而是"每一步之前先试了什么、怎么迁移、怎么回滚"。
4. **补多租户/连接预算**：Canvas + Switchman（如果有多 shard 需求）、Mastodon scaling 文档
   （如果连接数是当前问题）。
5. **落回自己的应用**：用 `EXPLAIN` 看三条最慢查询、统计一次请求的 SQL 条数、核对
   `pool` 与线程数、确认 replica 路由；再判断下一步是索引/查询修复、读写分离、垂直拆库还是分片。

## 七、落回自己的应用：数据库治理清单

把上面的案例收成一张自查表，按顺序做，不要一上来就分片：

1. **量清楚负载**：每个接口的 SQL 条数/耗时、`EXPLAIN` 看最慢的三条查询、连接池等待时间、
   主从延迟；没有这组数字，后面所有"优化"都是猜。
2. **修查询和索引**：先消除 N+1（`strict_loading`、`includes`/`preload`、`load_async`）和缺失索引，
   再谈缓存/预计算；注意 `WHERE` 条件、排序、分页是否符合索引顺序。
3. **核对连接预算**：Puma 线程 + Sidekiq 并发 + 流式服务分别需要多少连接；`database.yml` 的 `pool`
   是否覆盖线程数；是否用 PgBouncer 及它的 pooling 模式；数据库 `max_connections` 还有多少余量。
4. **确认读写分离**：`database_selector.rb`/`connected_to(role: :reading)` 是否真正生效；写后读是否
   需要固定在主库；从库延迟是否会让用户看到旧数据。
5. **治理大表与迁移**：大表加索引用 `CONCURRENTLY` + `disable_ddl_transaction!`；加约束先 `NOT VALID`
   再 `VALIDATE`；批量回填放后台迁移，设置 `lock_timeout`/`statement_timeout`，准备回滚。
6. **再考虑多库/分区/分片**：先按领域垂直拆库或按时间分区；只有当单库/单表确实超出机器上限，
   才按租户/业务键分片，并同时设计路由层、跨分片查询/事务策略、在线迁移与 shard 均衡。
7. **最后才是架构边界**：模块化单体先把领域边界写进代码和测试，服务拆分解决的是组织与部署边界，
   不会自动解决数据库扩容问题。

> 这份列表是持续维护的：新增材料时同时更新
> [Rails 单体的数据库管理 · 阅读地图](/learning/rails-database/) 和本文的对应小节。
