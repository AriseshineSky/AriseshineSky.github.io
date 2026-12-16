---
title: "把 GitLab 的数据库文档读成一份检查清单：多库、迁移、后台回填与分区"
date: 2026-12-16 08:00:00 -0600
categories: [rails, performance]
tags: [rails, gitlab, postgresql, database, migrations, partitioning, multiple-databases, connection-pool, code-review]
description: >-
  GitLab 的数据库文档有几十页，真正值得带走的是它怎么把规则变成会报错的检查。这篇按
  "拆库、改表、搬数据、分区、评审"五件事提炼可以照搬的数字和做法，
  顺带订正几处容易读错的地方，最后给一张能对照自己项目的清单。
---

> 对照版本：GitLab **v19.7.0-ee**，commit `e550935b1397`。文档和源码都读的是这个版本；
> Handbook 页面没有版本号，以 2026-12-16 的内容为准。
> 这篇是 [Rails 单体的数据库瓶颈：阅读地图](/posts/rails-database-scaling-reading-map/) 里 GitLab 一节的展开。

GitLab 是公开资料最全的大型 Rails 单体之一。它的[数据库开发文档](https://docs.gitlab.com/development/database/)
常被推荐当手册读，但从头读到尾很容易迷路：里面混着通用的 PostgreSQL 经验、GitLab 自己的框架，
还有只有内部员工能用的工具。

我读完的感受是，最值得学的不是某一条规则，而是**规则的形态**：能写成数字的写成数字，
能让 CI 报错的就不靠人记。下面按五件事来读。

## TL;DR

| 要做的事 | GitLab 的做法 | 可以直接带走的 |
| --- | --- | --- |
| 拆库 | 先给每张表标归属，再禁止跨库 JOIN 和跨库事务，最后才物理拆分 | 归属清单 + 测试里的拦截器 |
| 改表 | 部署前迁移 ≤ 3 分钟，部署后迁移 ≤ 10 分钟，迁移里的单条查询 ≤ 100 ms | 给迁移定时间预算 |
| 搬数据 | 超出预算就交给分批后台迁移，自动调批次，数据库不健康时暂停 | 回填和 DDL 分开，回填必须能停 |
| 分区 | 先确认几乎所有查询都带分区键，再跨多个版本迁移 | 没有裁剪就不要分区 |
| 评审 | 改查询必须附原始 SQL 和执行计划 | PR 模板里加两栏 |

<details markdown="1">
<summary>English</summary>

GitLab's database docs run to dozens of pages. What transfers best is not any single rule but the form the rules take: numbers where a number is possible, and a failing CI check where a check is possible.

- **Splitting databases:** label every table with an owner first, then forbid cross-database joins and transactions, and only then split physically.
- **Changing tables:** regular migrations within 3 minutes, post-deployment migrations within 10, single queries in a migration within 100 ms.
- **Moving data:** anything over budget goes to a batched background migration that tunes its own batch size and pauses when the database is unhealthy.
- **Partitioning:** only when almost every query filters on the partition key; converting an existing table spans several releases.
- **Review:** query changes must come with raw SQL and a query plan.

Four things are easy to misread: "background operations" and "batched background migrations" are different frameworks; Database Lab is an external clone service, not part of `Gitlab::Database`; the Scalability page still describes a single database; and the handbook's current default for *new features* is a modular service with its own database.

</details>

## 一、拆库：先画边界，再搬数据

GitLab.com 跑着 `main`、`ci`、`sec` 三个主要数据库，而同一套代码在自建实例上可以只用一个。
[Multiple databases](https://docs.gitlab.com/development/database/multiple_databases/) 这篇讲的就是怎么做到的。

### 1.1 每张表都有归属

每张表都要在数据库字典里标一个 `gitlab_schema`，例如 `gitlab_ci`、`gitlab_sec`。
这**不是** PostgreSQL 的 schema，而是应用层的分类；文档说明放弃原生 schema 是因为迁移过程太复杂。

归属决定模型继承谁：CI 的表继承 `Ci::ApplicationRecord`，安全相关的表继承 `SecApplicationRecord`。
运行时，一个分析器解析 SQL，取出涉及的表，与当前连接允许的归属对比，不符就抛
`CrossSchemaAccessError`（`lib/gitlab/database/query_analyzers/gitlab_schemas_validate_connection.rb:21-44`）。

### 1.2 跨库 JOIN：测试先失败

RSpec 默认检查所有 SQL 是否跨库 JOIN。存量问题可以登记豁免，但要附上 issue 链接。有个细节很能说明定位：
`allow_cross_joins_across_databases` 在应用代码里只是一个 `yield`
（`lib/gitlab/database.rb:287-291`），真正的逻辑在测试支持代码里。它是写给 CI 看的标记，不改变线上行为。

文档给的消除手段，大致可以按代价从低到高排：

1. 删掉没人用的 scope；
2. 用 `preload` 代替 `includes`，避免 Rails 自作主张改成 JOIN；
3. 去掉多余的 JOIN，例如已有外键列时直接按外键过滤；
4. 冗余一个几乎不变的列，例如 `project_id`；
5. `has_many :through` 加 `disable_joins: true`。

第 5 条要小心：它把一条 JOIN 拆成多条查询。如果中间那条没有上限，就会把大量 ID 读进内存再塞回 `IN (...)`。

### 1.3 跨库事务：看起来原子，其实不是

```ruby
ApplicationRecord.transaction do
  ci_build.update!(updated_at: Time.current)         # CI 库
  ci_build.project.update!(updated_at: Time.current) # Main 库
end
```

这个事务只包住 Main 库。第二条失败时，第一条不会回滚。GitLab 用分析器记录每个事务改过哪些表，
发现跨库就上报，在开发和测试环境直接抛错；检查本身由一个运维开关控制
（`lib/gitlab/database/query_analyzers/prevent_cross_database_modification.rb:113-134`）。

修法没有魔法：要么去掉事务，接受可能不一致；要么加一个后台任务来补齐。文档明确说，目前没有工具能还原单库时的一致性。

### 1.4 跨库外键：改成异步清理

两台服务器之间没有外键。GitLab 的替代品叫
[loose foreign keys](https://docs.gitlab.com/development/database/loose_foreign_keys/)：
父表上的 `DELETE` 触发器把删除记到一张表，后台任务每一两分钟检查一次，分批清理子记录。
它替代的是**级联删除**，不是引用完整性，中间会有一段时间存在孤儿记录，代码要能容忍。

**可以带走的顺序**：标归属 → 测试拦截新增违规 → 逐个清理存量 → 物理拆库 → 给旧表加写锁防止脑裂。
前三步在单库时就能做，而且不拆库也有收益。

## 二、改表：给迁移定时间预算

[迁移规范](https://docs.gitlab.com/development/migration_style_guide/)和
[查询性能指南](https://docs.gitlab.com/development/database/query_performance/)里的数字，以 GitLab.com 的数据量为准：

| 类型 | 上限 |
| --- | --- |
| 部署前迁移 | 3 分钟 |
| 部署后迁移 | 10 分钟 |
| 部署后迁移里的并发操作（如并发建索引） | 20 分钟，超过就改为异步建索引 |
| 普通查询、迁移里的单条查询 | 100 ms |
| 后台迁移里的单条查询 | 1 秒 |
| 单个接口或 Sidekiq worker 的 SQL 条数 | 100 条，测试环境超过就报错 |

对大表还有硬限制：操作后超过 50 GB 的表不能加索引，也不能加带外键的列；超过 100 GB 不能加新列。
例外要单独申请（[Large tables limitations](https://docs.gitlab.com/development/database/large_tables_limitations/)）。

你的项目不必照抄这些数字，但应该有自己的数字。"这个迁移有点慢"没法评审，"超过 3 分钟"可以。

### 拿锁要短，拿不到就让开

`ALTER TABLE` 本身可能很快，危险在于排队等锁时，后面的查询也跟着排队。GitLab 的 `with_lock_retries`
从 100 ms 的 `lock_timeout` 开始试，拿不到就放弃、睡一会儿再来
（`lib/gitlab/database/with_lock_retries.rb:20-62`）。

这里文档和代码已经对不上：文档写最多重试 50 次，这个版本的默认配置是 41 组时间重复 15 遍，共 615 次。
两边都说最坏约 40 分钟。默认情况下，重试用尽后它会**不带 `lock_timeout` 再执行一次**
（`lib/gitlab/database/with_lock_retries.rb:78-83`）。如果你要抄这个模式，先想清楚最后这一步是不是你要的。

## 三、搬数据：回填要能自己停下来

超出时间预算的数据迁移，交给
[batched background migrations](https://docs.gitlab.com/development/database/batched_background_migrations/)（BBM）。
普通迁移只插入一条任务记录，由 Sidekiq 分批执行。它比"写个循环 `sleep`"多做了四件事：

- **自动调批次**：根据最近 20 个 job 的表现放大或缩小批次。
- **看数据库脸色**：WAL 积压、目标表正在 autovacuum、Patroni Apdex 下降或 WAL 速率过高时，暂停 10 分钟
  （`lib/gitlab/database/background_migration/batched_migration.rb:308-317`）。
- **失败会拆小**：因查询超时而反复失败的 job，会拆成两个更小的。
- **失败太多就停**：至少有 50 个 job 后，失败率超过一半，整个迁移标记为失败
  （`lib/gitlab/database/background_migration/batched_migration.rb:11-12`）。

还有两条容易忽略的约束：

- **迁移里不要用业务模型。** 它可能跑很久，期间代码已经发了新版本。
- **"下个版本"不等于"数据迁完了"。** 依赖完整数据之前，要显式确认迁移已经结束。

没有这套框架也能借用思路：任务幂等、记录进度、每批之间检查复制延迟或负载，并留一个不用发版就能按下的暂停开关。
迁移步骤本身怎么排，可以看站内的 [Expand/Contract](/posts/rails-expand-contract-migrations/)。

## 四、分区：先看查询，再看表大小

[分区文档](https://docs.gitlab.com/development/database/partitioning/)的第一道门槛不是表有多大，
而是**几乎所有查询的 `WHERE` 里是否都带分区键**。不带的话，PostgreSQL 要逐个分区去查，可能比不分区还慢。

适合的例子是审计日志：用户总是按时间段看，旧数据按月整块删掉。
文档列出的策略有四种：日期范围、整数范围、哈希和列表。

### 4.1 已有的表要分好几步

PostgreSQL 只能在建表时声明分区，所以改造一张在用的大表，其实是换一张表：

1. 建分区副本，用触发器同步新写入；
2. 用 BBM 回填历史数据；
3. 经过一个必经升级版本后，收尾并补齐遗漏；
4. 交换两张表。

交换前要手工处理副本上的二级索引、外键和唯一约束，它们不会自动重建。
回填期间也不要设置真实的保留期限，否则旧分区可能被提前摘掉，回填随之失败。

### 4.2 Rails 这边的坑

分区表的主键必须包含分区键，于是数据库主键变成 `(id, created_at)` 这样的组合。
Rails 会照单全收：`record.id` 返回数组，`Model.find(42)` 找不到记录。如果 `id` 仍是业务上的唯一标识，要显式声明：

```ruby
class MyModel < ApplicationRecord
  self.primary_key = :id
end
```

这只修正 Rails 的行为，**不保证分区裁剪**，查询里该带的分区键还得带。

### 4.3 分区需要有人维护

新分区要提前建，旧分区要按期摘。GitLab 的 `PartitionManager` 在独占租约下先建缺的、再摘多余的
（`lib/gitlab/database/partitioning/partition_manager.rb:47-57`）。摘下来的分区默认保留一周再删，留出反悔的时间。
按时间分区的模型必须声明 `retain_for`，想永久保留也得明确写 `:ever`。

## 五、连接池与评审：两个马上能抄的做法

**连接池大小算出来，不手填。** `database.yml` 里的 `pool` 很容易和线程数脱节，
GitLab 直接用"最大线程数 + 10"（`lib/gitlab/database.rb:172-177`）。
连接是用到才建的，所以上限略大没关系。但这只是单进程的上限，还要乘以进程数，再和数据库的 `max_connections` 或 PgBouncer 对账。

**评审要看证据。** [数据库评审规范](https://docs.gitlab.com/development/database_review/)要求，
涉及查询的改动附上原始 SQL 和执行计划，涉及迁移的改动说明怎么回滚。内部员工用 Database Lab 在生产数据的副本上跑
`EXPLAIN`，因为本地库的表小、缓存热，耗时只能算最好情况。没有这个条件，至少用一份数据量接近的预发库。

## 六、四个容易读错的地方

1. **Background operations 不是 BBM 的另一个名字。**
   [Background operations](https://docs.gitlab.com/development/database/background_operations/)
   是较新的框架，用于周期性清理和按需触发的大批量操作，文档标明仍处于初期推广阶段。
   随版本发布的一次性回填，应该看 BBM。
2. **Database Lab 不在 `Gitlab::Database` 里。** 它是 Postgres.ai 的数据库克隆服务，
   [对应文档](https://docs.gitlab.com/development/database/database_lab/)讲的是内部员工怎么用。读源码找不到它。
3. **Scalability 页面有过时内容。**
   [这一页](https://docs.gitlab.com/development/scalability/)仍写着"所有数据都在一个数据库里"，
   和多库文档矛盾。把它当背景读，现状以多库文档为准。
4. **"GitLab 坚持单体"只说对一半。** 已有功能确实留在单体里，靠拆库扩展。但
   [Handbook 的数据库架构指南](https://handbook.gitlab.com/handbook/engineering/architecture/guidelines/database/)
   现在写明：**新功能**默认做成模块化服务，并拥有自己的数据库。

## 七、对照自己的项目

**现在就能做：**

- [ ] 每个进程的 `pool` 不小于它的线程数；所有进程加起来不超过数据库或 PgBouncer 的上限
- [ ] PR 模板要求附 SQL 和执行计划
- [ ] 给迁移写下时间预算，并给 DDL 设置 `lock_timeout`
- [ ] 测试里限制单个请求的 SQL 条数

**表变大以后：**

- [ ] 回填从迁移里拿出来，做到幂等、可暂停、看得到进度
- [ ] 列出最大的 10 张表，逐一写明保留期限
- [ ] 分区前，抽查这张表的主要查询是否都带分区键

**考虑拆库之前：**

- [ ] 每张表都标了归属
- [ ] 测试能发现跨归属的 JOIN 和事务，且存量在减少
- [ ] 想清楚哪些级联删除可以变成异步

## 怎么读源码

不建议从头读 `Gitlab::Database`。带着问题走这条线就够了：

1. `lib/gitlab/database.rb:82-163`：数据库、归属和模型基类怎么对应起来；
2. `lib/gitlab/database.rb:204-215`：怎么判断当前是单库还是多库；
3. 上文两个 query analyzer：规则怎么变成报错；
4. `with_lock_retries.rb` 和 `partition_manager.rb`：都不长，适合整篇读完。

<!-- source-index:begin -->

## 源码索引

对照版本：[`gitlab-org/gitlab@e550935b1397d0dc9aac49ed0f18e585e5732e27`](https://gitlab.com/gitlab-org/gitlab/-/tree/e550935b1397d0dc9aac49ed0f18e585e5732e27)（v19.7.0-ee）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `lib/gitlab/database/query_analyzers/gitlab_schemas_validate_connection.rb` | L21-L44 | [查看](https://gitlab.com/gitlab-org/gitlab/-/blob/e550935b1397d0dc9aac49ed0f18e585e5732e27/lib/gitlab/database/query_analyzers/gitlab_schemas_validate_connection.rb#L21-44) |
| `lib/gitlab/database.rb` | L82-L163 | [查看](https://gitlab.com/gitlab-org/gitlab/-/blob/e550935b1397d0dc9aac49ed0f18e585e5732e27/lib/gitlab/database.rb#L82-163) |
| `lib/gitlab/database.rb` | L172-L177 | [查看](https://gitlab.com/gitlab-org/gitlab/-/blob/e550935b1397d0dc9aac49ed0f18e585e5732e27/lib/gitlab/database.rb#L172-177) |
| `lib/gitlab/database.rb` | L204-L215 | [查看](https://gitlab.com/gitlab-org/gitlab/-/blob/e550935b1397d0dc9aac49ed0f18e585e5732e27/lib/gitlab/database.rb#L204-215) |
| `lib/gitlab/database.rb` | L287-L291 | [查看](https://gitlab.com/gitlab-org/gitlab/-/blob/e550935b1397d0dc9aac49ed0f18e585e5732e27/lib/gitlab/database.rb#L287-291) |
| `lib/gitlab/database/query_analyzers/prevent_cross_database_modification.rb` | L113-L134 | [查看](https://gitlab.com/gitlab-org/gitlab/-/blob/e550935b1397d0dc9aac49ed0f18e585e5732e27/lib/gitlab/database/query_analyzers/prevent_cross_database_modification.rb#L113-134) |
| `lib/gitlab/database/with_lock_retries.rb` | L20-L62 | [查看](https://gitlab.com/gitlab-org/gitlab/-/blob/e550935b1397d0dc9aac49ed0f18e585e5732e27/lib/gitlab/database/with_lock_retries.rb#L20-62) |
| `lib/gitlab/database/with_lock_retries.rb` | L78-L83 | [查看](https://gitlab.com/gitlab-org/gitlab/-/blob/e550935b1397d0dc9aac49ed0f18e585e5732e27/lib/gitlab/database/with_lock_retries.rb#L78-83) |
| `lib/gitlab/database/background_migration/batched_migration.rb` | L11-L12 | [查看](https://gitlab.com/gitlab-org/gitlab/-/blob/e550935b1397d0dc9aac49ed0f18e585e5732e27/lib/gitlab/database/background_migration/batched_migration.rb#L11-12) |
| `lib/gitlab/database/background_migration/batched_migration.rb` | L308-L317 | [查看](https://gitlab.com/gitlab-org/gitlab/-/blob/e550935b1397d0dc9aac49ed0f18e585e5732e27/lib/gitlab/database/background_migration/batched_migration.rb#L308-317) |
| `lib/gitlab/database/partitioning/partition_manager.rb` | L47-L57 | [查看](https://gitlab.com/gitlab-org/gitlab/-/blob/e550935b1397d0dc9aac49ed0f18e585e5732e27/lib/gitlab/database/partitioning/partition_manager.rb#L47-57) |

<!-- source-index:end -->
