---
title: Rails 单体的数据库管理 · 阅读地图
icon: fas fa-database
blurb: 围绕 Rails 单体的数据库管理，整理开源项目、一线工程博客与公开演讲：GitLab、Canvas/Switchman、Discourse、Mastodon 的源码与文档，Shopify/GitHub/Instacart 的分片与多库案例，以及 RailsConf / Rails World 的相关 talk。
order: 9.6
group: rails
---

Rails 单体应用横向扩容很便宜，**数据库通常是最先遇到的瓶颈**：应用服务器可以无状态地加机器，
关系型数据库却只能先纵向升配，之后才轮到读写分离、分区或多库/分片。这个地图不重复讲
Active Record 的 API，而是收集三类可以对照读的一手材料：

1. **开源 Rails 单体的真实实现**：文档 + 源码，能直接打开看连接池、多库、分片、迁移与查询模式；
2. **一线公司的工程复盘**：Shopify、GitHub、Instacart、Discourse、Mastodon 如何处理数据库规模；
3. **公开演讲与 Rails 官方文档**：把案例落回 ActiveRecord / PostgreSQL 的机制。

查询日期：2026-12-16。所有链接均按当时可访问状态核对；GitHub、Shopify 等不是开源应用本身，
但它们的工程博客或开源组件足够细，单独标出。配套总结文章：
[Rails 单体的数据库瓶颈：开源样本、工程复盘与 talk 阅读地图](/posts/rails-database-scaling-reading-map/)。

## 先读这四篇

| 顺序 | 材料 | 解决的问题 |
| --- | --- | --- |
| 1 | [The Mythical IO-Bound Rails App](https://byroot.github.io/ruby/performance/2025/01/23/the-mythical-io-bound-rails-app.html) | 校正前提：DB 是扩容瓶颈 ≠ 查询慢；区分 scale / latency、CPU 饥饿与 IO 等待 |
| 2 | [GitLab Database development guidelines](https://docs.gitlab.com/development/database/) | 看一个超大型 Rails 单体如何把数据库规则写成文档：迁移、外键、查询、多库、分区 |
| 3 | [Shopify: A Pods Architecture To Allow Shopify To Scale](https://shopify.engineering/a-pods-architecture-to-allow-shopify-to-scale) | 纵向升配走到尽头后的选择：按租户分片（podding）而不是先拆微服务 |
| 4 | [GitHub: Partitioning GitHub’s relational databases to handle scale](https://github.blog/engineering/infrastructure/partitioning-githubs-relational-databases-scale/) | 垂直分区（按领域拆表组）+ 渐进迁移，以及反哺 Rails 的 `disable_joins` |

## 一、开源 Rails 单体：读文档和源码

| 项目 | 入口 | 重点看什么 |
| --- | --- | --- |
| **GitLab**（Rails 单体，PostgreSQL） | [Database guidelines](https://docs.gitlab.com/development/database/) · [Multiple databases](https://docs.gitlab.com/development/database/multiple_databases/) · [Scalability](https://docs.gitlab.com/development/scalability/) · [Database architecture guidelines](https://handbook.gitlab.com/handbook/engineering/architecture/guidelines/database/) · [`lib/gitlab/database.rb`](https://github.com/gitlabhq/gitlabhq/blob/v19.5.1/lib/gitlab/database.rb) | 多库（`main`/`ci`/`sec`）、迁移与 batched background migration、分区、外键与约束规范、查询性能、连接池、`db-lab` |
| **Canvas LMS**（Rails + PostgreSQL 多租户） | [`instructure/switchman`](https://github.com/instructure/switchman) · [`config/database.yml.example`](https://github.com/instructure/canvas-lms/blob/master/config/database.yml.example) · [`AGENTS.md`](https://github.com/instructure/canvas-lms/blob/master/AGENTS.md) | `switchman` 如何做多 shard 路由、默认 shard、跨 shard 关联；适合对照“MySQL 单库之后怎么按 shard 拆 ActiveRecord” |
| **Discourse**（Rails 单体，PostgreSQL） | [Upgrading Discourse to PostgreSQL 13](https://blog.discourse.org/2021/04/standing-on-the-shoulders-of-a-giant-elephant/) · [Driving Continuous Improvement at Scale](https://meta.discourse.org/t/driving-continuous-improvement-at-scale/388880) | 长期运行 Rails 单体的 PostgreSQL 升级、查询优化、MiniProfiler 与性能文化 |
| **Mastodon**（Rails 单体，PostgreSQL） | [Scaling up your server](https://docs.joinmastodon.org/admin/scaling/) · [Scaling Mastodon: The Compendium](https://hazelweakly.me/blog/scaling-mastodon/) | `DB_POOL` 与 Puma/Sidekiq 线程数、PgBouncer、只读副本、流式服务连接预算 |
| **Rails 框架本身** | [Active Record Multiple Databases](https://guides.rubyonrails.org/active_record_multiple_databases.html) · [Active Record Query Interface](https://guides.rubyonrails.org/active_record_querying.html) · [`active_record/connection_adapters/abstract/connection_pool.rb`](https://github.com/rails/rails/blob/main/activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb) · [`query_cache.rb`](https://github.com/rails/rails/blob/main/activerecord/lib/active_record/query_cache.rb) · [`database_selector.rb`](https://github.com/rails/rails/blob/main/activerecord/lib/active_record/database_selector.rb) | 连接池租借/回收、role 与 replica 路由、query cache、`load_async`、`disable_joins`、`insert_all`/`upsert_all`、`strict_loading` |

## 二、工程博客与案例

### 数据库扩容与分片

- [GitLab: Scaling the GitLab database](https://about.gitlab.com/blog/scaling-the-gitlab-database/) — 早期经典：单主 + 只读副本 + PgBouncer；先不急着分片。
- [Shopify: A Pods Architecture To Allow Shopify To Scale](https://shopify.engineering/a-pods-architecture-to-allow-shopify-to-scale) — 数据库分片与 pod 架构。
- [Shopify: Shard Balancing](https://shopify.engineering/mysql-database-shard-balancing-terabyte-scale) — 在线迁移 shop、热点 shard 均衡。
- [Shopify: Under Deconstruction](https://shopify.engineering/shopify-monolith) — 模块化单体与 podding 的背景。
- [Shopify: Shopify-Made Patterns in Our Rails Apps](https://shopify.engineering/shopify-made-patterns-in-our-rails-apps) — Rails 代码组织与水平扩容模式。
- [GitHub: Partitioning GitHub’s relational databases](https://github.blog/engineering/infrastructure/partitioning-githubs-relational-databases-scale/) — 垂直分区、虚拟分区到物理分区、`disable_joins` 的由来。
- [GitHub: Adding cross-cluster associations to Rails 7](https://github.blog/developer-skills/application-development/adding-support-cross-cluster-associations-rails-7/) — 跨 cluster 关联的 Rails 实现。
- [GitHub: Upgrading GitHub.com to MySQL 8.0](https://blog.github.com/engineering/infrastructure/upgrading-github-com-to-mysql-8-0/) — Vitess 水平分片背景。
- [Instacart: Distributing Data Across Multiple Postgres Databases with Rails](https://tech.instacart.com/scaling-at-instacart-distributing-data-across-multiple-postgres-databases-with-rails-13b1e4eba202) — 一个 Rails 单体拆到多个 Postgres 数据库。

### 单体性能与 PostgreSQL

- [byroot: The Mythical IO-Bound Rails App](https://byroot.github.io/ruby/performance/2025/01/23/the-mythical-io-bound-rails-app.html) — 必读的总纲。
- [Discourse: Upgrading to PostgreSQL 13](https://blog.discourse.org/2021/04/standing-on-the-shoulders-of-a-giant-elephant/) — 生产升级与查询性能。
- [Mastodon: Scaling Mastodon compendium](https://hazelweakly.me/blog/scaling-mastodon/) — 社区整理的容量、连接与 PgBouncer 经验。
- [Andrew Atkinson: Puny to Powerful PostgreSQL Rails Apps](https://andyatkinson.com/pg-puny-powerful) — 讲者主页/笔记；配合他的书 *High Performance PostgreSQL for Rails*。

## 三、公开演讲

| 年份 / 会议 | 演讲 | 链接 | 看点 |
| --- | --- | --- | --- |
| RailsConf 2022 | **Puny to Powerful PostgreSQL Rails Apps** — Andrew Atkinson | [YouTube](https://www.youtube.com/watch?v=CIYbpYKrX8Y) · [笔记](https://andyatkinson.com/pg-puny-powerful) | Rails + PostgreSQL 扩缩容的五个难点：索引、查询、schema、配置、运维 |
| RailsConf 2023 | **Migrating Shopify’s Core Rails Monolith to Trilogy** — Adrianna Chang | [YouTube](https://www.youtube.com/watch?v=tHiIhZPKClI) | 大型 Rails 单体的数据库客户端/adapter 迁移；Trilogy 已开源 |
| RailsConf 2018 | **The Future of Rails 6: Scalable by Default** — Eileen Uchitelle | [Speaker Deck](https://speakerdeck.com/eileencodes/railsconf-2018-the-future-of-rails-6-scalable-by-default) | Rails 6 多数据库支持的动机与设计；读 `database_selector.rb` 前先看 |
| Rails World 2024 | **The Myth of the Modular Monolith** — Eileen Uchitelle | [Rails World](https://rubyonrails.org/world/2024/day-2/opening-keynote-eileen) | 大型 Rails 单体的架构现实；和“DB 瓶颈先于微服务拆分”一起听 |
| Rails World 2026 | **Sharding Is Hard: Let’s Make It Easier!** — Tess Griffin | [Session](https://rubyonrails.org/world/2026/sessions/sharding) · [摘要](https://blog.superails.com/rails-world-2026-sharding-is-hard-let-s-make-it-easier) | 单库超出最大机器后，Rails/Postgres 怎么开始水平分片 |
| RedDotRuby 2015 | **Off the Rails** — Sam Saffron | [YouTube](https://www.youtube.com/watch?v=aP5NNkzb4og) | 较老但经典的 Discourse 性能复盘：哪些地方要动 Rails 默认路径 |
| RailsConf 2020 | **Monoliths Between Microservices** — Vladimir Dementyev | [YouTube](https://www.youtube.com/watch?v=P6IXPM3zFTw) | 反方视角：先把单体组织好，而不是把数据库问题变成分布式问题 |

## 四、把材料落回 Rails 的四个问题

1. **连接池和线程数对不上吗？** 看 Mastodon scaling 文档、Rails 的 [Configuring](https://guides.rubyonrails.org/configuring.html) 与 `connection_pool.rb`；Puma 线程 + Sidekiq 线程必须分别有连接预算，PgBouncer 还会改变连接语义。
2. **读请求真的去 replica 了吗？** 看 Rails 6 多数据库演讲、`database_selector.rb`，以及站内 [从 New Relic 读 Rails 数据库画像](/posts/newrelic-rails-db/) 的读写分离追踪。
3. **慢查询是 N+1、索引，还是锁/连接池等待？** 看 Discourse 的 PostgreSQL 文章、Andrew Atkinson 的 talk，以及站内 [Rails 与 PostgreSQL 研究](/learning/rails-postgres/) 与 [Active Record 源码研究](/learning/rails-activerecord/)。
4. **什么时候需要分片/多库？** 按顺序读 GitLab 多库与分区文档、Shopify pods、GitHub 分区、Instacart 多库；先垂直升配与读写分离，再考虑按领域/租户拆库。

## 相关专栏

- [Rails 与 PostgreSQL 研究](/learning/rails-postgres/) — adapters、类型、DDL/DML、事务与锁、Solid Queue、LISTEN/NOTIFY
- [Active Record 源码研究](/learning/rails-activerecord/) — 连接池、Relation/Arel、事务、关联、迁移、缓存与锁
- [Rails 后端进阶地图](/learning/rails-backend/) — 课程 + GitLab 文档/源码纵向切片
- [Rails World 与 Rails 官方演讲](/learning/rails-talks/) — 持续追踪 Rails World / RailsConf 的数据库与扩容 talk
- [生产可观测性](/learning/observability/) — New Relic/Sentry 里如何看到数据库画像
