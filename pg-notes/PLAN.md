# PostgreSQL 实验室 · PLAN

> 目标：用 Ruby 驱动，把 PostgreSQL 18 的特性逐个用一遍——每个实验实现一个软件工程里
> 常见的机制（约束、锁、队列、限流、检索、多租户、迁移、备份），并在做完的同时直接
> 写成一篇 `_posts` 博文。所有结论以本机 `PostgreSQL 18.7` 实测为准；引用 PG 源码时
> 钉 `REL_18_7`，文末带 source-index。

## 环境

本机已经装了完整的 PostgreSQL 18.7（`/usr/bin/initdb`、`pg_ctl`、`postgres`、`psql`，
来自 Arch 的 `postgresql 18.7-1`；contrib 扩展 `pageinspect`、`pg_trgm`、`pgcrypto`、
`ltree`、`hstore`、`postgres_fdw`、`pg_stat_statements`、`auto_explain` 都在）。
**不需要 Docker，也不动系统的 `/var/lib/postgres` 集群**——实验集群完全由仓库里的脚本管：

- 数据目录：`pg-notes/.pgdata/`（gitignore）
- 端口 `55432`，**只监听 unix socket** `/tmp/pg-lab-$USER`，不开放 TCP，服务器日志写到 `.pgdata/server.log`
- 默认库 `pg_lab`，超级用户就是当前 `$USER`
- 所有连接一律先 `SET statement_timeout`（默认 `10s`，需要长实验的章节自己调）
- Ruby 侧用 `pg` gem 1.6.3（全局已装，不在站点 `Gemfile` 里 → 用裸 `ruby`/`rake` 跑，
  **不要** `bundle exec`，否则找不到 `pg`）

## 目录

```
pg-notes/
  PLAN.md                # 本文件：模块、实验、博文清单、进度
  Rakefile               # rake lab:setup | lab:all | lab:1 | lab:status | lab:psql
  bin/pg-lab             # initdb / start / stop / status / psql / reset / env
  lib/lab.rb             # 连接、按实验隔离 schema、SQLSTATE 断言、第二个会话
  00-harness/check.rb    # M0 冒烟实验
  01-modeling/check.rb   # 每章一个目录，check.rb 可独立、可重复运行
  ...
```

用 psql 连进去：`cd pg-notes && rake lab:psql`（或用 `eval "$(bin/pg-lab env)"` 之后直接 `psql`）。

**每个实验的契约**：`check.rb` 自己 reset 自己的 schema，断言失败抛异常、退出码非 0，
`rake lab:all` 从零重建后全部通过。SQL 直接写原生 SQL，不用 ORM——ORM 会把这个实验要
观察的东西遮住。

## 章节总表

每行的「博文 slug」是 `_posts/YYYY-MM-DD-<slug>.md` 的 slug，`categories: [postgres, <子主题 slug>]`
（子主题见 `_data/columns.yml` 的 `postgres` 栏目）。

### M0 观测台

| 实验 | PG 特性 | 工程方法 / Ruby 交付 | 状态 |
| --- | --- | --- | --- |
| 0.1 harness | initdb + socket-only 集群、`statement_timeout`、SQLSTATE | `bin/pg-lab` 起停、`Lab` 断言、schema 隔离、第二会话 | [x] |
| 0.2 世界观 | 进程模型、MVCC、事务边界（`xmin`/`xmax` 在 `pageinspect` 里看一眼） | 作为后面所有章节的公共前提，写进专栏首页 | [ ] |

### M1 数据建模：约束即规格（topic: `modeling`）

| 实验 | PG 特性 | 工程方法 / Ruby 交付 | 博文 slug | 状态 |
| --- | --- | --- | --- | --- |
| 1.1 约束家族 | NOT NULL / CHECK / UNIQUE / PK / FK / EXCLUDE、`DEFERRABLE`、`NOT VALID` + `VALIDATE` | Design by contract：写一组“故意违反每条约束”的对抗测试，断言 SQLSTATE 与约束名 | `pg-constraints-as-spec` | [ ] |
| 1.2 类型即值对象 | ENUM / DOMAIN / composite / array / range / multirange / jsonb / uuid / inet / numeric | DDD 值对象：Ruby 侧解码层（range→Range、composite→Data、numeric→BigDecimal） | `pg-types-as-value-objects` | [ ] |
| 1.3 规范化 vs JSONB | 关系表 vs 单张 JSONB 表、GIN `jsonb_path_ops`、`@>` / `?` 操作符 | schema 演进与扩展属性的取舍：同一批查询两种建模对比执行计划 | `pg-relational-vs-jsonb` | [ ] |
| 1.4 时态与审计 | `tstzrange` + EXCLUDE 禁止重叠、双时态表、软删除三种做法 | 预约/排班模型：“任意时刻只有一个负责人”；审计历史不可改写 | `pg-temporal-tables-audit` | [ ] |

### M2 事务与并发（topic: `concurrency`）

| 实验 | PG 特性 | 工程方法 / Ruby 交付 | 博文 slug | 状态 |
| --- | --- | --- | --- | --- |
| 2.1 隔离级别 | RC / RR / Serializable、写偏斜、SSI 的 `40001` | 两个 Ruby 线程模拟两个会话；写一个带指数退避的重试器 | `pg-isolation-levels-write-skew` | [ ] |
| 2.2 显式锁与死锁 | `FOR UPDATE / NO KEY UPDATE / SHARE / KEY SHARE`、锁顺序、`40P01` | 实测 4×4 冲突矩阵并打表；复现死锁、给出消除死锁的加锁顺序 | `pg-explicit-locks-deadlock` | [ ] |
| 2.3 等待策略 | `NOWAIT`、`SKIP LOCKED`、`lock_timeout`、`statement_timeout` | backpressure 的四种策略与各自适用场景 | `pg-lock-waiting-skip-locked` | [ ] |
| 2.4 Advisory lock | 会话级 / 事务级 advisory lock、64 位双键 | 分布式锁、leader 选举、迁移互斥；与 Redis 锁对比租约与 fencing | `pg-advisory-lock` | [ ] |
| 2.5 幂等 | 唯一索引 + `ON CONFLICT DO NOTHING/UPDATE` + `RETURNING`、幂等键表 | at-least-once 投递 + 幂等消费 = 效果恰好一次 | `pg-idempotency-on-conflict` | [ ] |

### M3 用 PG 造中间件（topic: `middleware`）

| 实验 | PG 特性 | 工程方法 / Ruby 交付 | 博文 slug | 状态 |
| --- | --- | --- | --- | --- |
| 3.1 Job Queue | 状态表（ready/scheduled/claimed/failed）+ `SKIP LOCKED` 抢占 + 租约心跳 + 退避 + 死信 + 优先级 + 并发名额 | Ruby 进程池 worker；`kill -9` 后恢复；对照 Solid Queue 1.2.1 | `pg-job-queue` | [ ] |
| 3.2 Outbox | 业务表与 outbox 同事务写入、`FOR UPDATE SKIP LOCKED` 投递、删除 | 崩溃不丢不重；dispatcher 幂等 | `pg-outbox-pattern` | [ ] |
| 3.3 LISTEN/NOTIFY | 触发器 `NOTIFY`、8000 字节 payload、不可靠语义、`pg_notify` | 通知 + 轮询兜底；Ruby 监听线程与连接生命周期 | `pg-listen-notify` | [ ] |
| 3.4 限流与配额 | 令牌桶 / 滑动窗口的原子 SQL（`ON CONFLICT`、`WHERE value > 0` 递减） | 多进程下进程内限流为什么失效；Ruby 压测 | `pg-rate-limiter` | [ ] |
| 3.5 物化视图与缓存 | `REFRESH ... CONCURRENTLY`（要求唯一索引）、触发器失效、聚合投影表 | 列表页读模型；缓存失效策略与陈旧度 | `pg-matview-cache-invalidation` | [ ] |

### M4 查询与性能工程（topic: `query`）

| 实验 | PG 特性 | 工程方法 / Ruby 交付 | 博文 slug | 状态 |
| --- | --- | --- | --- | --- |
| 4.1 索引解剖 | btree / hash / gin / gist / brin / spgist，`pageinspect` 看页 | 每种索引对应一种数据结构，写出它的查询模式 | `pg-index-anatomy` | [ ] |
| 4.2 EXPLAIN 精读 | `EXPLAIN (ANALYZE, BUFFERS, SETTINGS)`、代价常量、行数估计、`pg_statistic`、`pg_stat_statements` | 读计划的方法论；统计信息与 `ANALYZE` | `pg-explain-reading` | [ ] |
| 4.3 查询技巧 | 窗口函数、递归 CTE、`LATERAL`、`GROUPING SETS` | 评论树 / 组织架构 / 依赖拓扑排序，Ruby 侧封装成查询方法 | `pg-window-recursive-cte` | [ ] |
| 4.4 全文检索 | `tsvector` / `tsquery`、权重与 ranking、GIN vs GiST、`pg_trgm` 相似度 | 中文分词能做什么、不能做什么；检索排序 | `pg-full-text-search` | [ ] |
| 4.5 分区表 | range / list / hash 分区、分区裁剪、`DETACH ... CONCURRENTLY`、分区索引 | 按月审计表 + 冷热归档脚本 | `pg-partitioning` | [ ] |

### M5 把逻辑下沉到数据库（topic: `in-database`）

| 实验 | PG 特性 | 工程方法 / Ruby 交付 | 博文 slug | 状态 |
| --- | --- | --- | --- | --- |
| 5.1 函数与 PL/pgSQL | 函数、异常处理、`SECURITY DEFINER`、`search_path` 劫持、`format(%I/%L)` | SQL 注入与加固；写一个安全的事务性函数 | `pg-plpgsql-security-definer` | [ ] |
| 5.2 权限与 RLS | role / grant、默认权限、`FORCE ROW LEVEL SECURITY`、多租户策略 | `SET LOCAL app.tenant_id` 与 Ruby 连接池污染；漏设策略的兜底 | `pg-rls-multi-tenant` | [ ] |
| 5.3 触发器 | 审计、`updated_at`、复杂校验；触发器的隐式代价 | 哪些逻辑该写 SQL、哪些该留应用层；逻辑复制下的行为 | `pg-triggers-cost` | [ ] |
| 5.4 扩展能力 | `gen_random_uuid()`、ltree 层级、pg_trgm、hstore、postgres_fdw、自造 DOMAIN/OPERATOR | 用扩展解决一棵树、一次模糊匹配、一次跨库查询 | `pg-extensions-ltree-trgm` | [ ] |

### M6 演进与运维（topic: `lifecycle`）

| 实验 | PG 特性 | 工程方法 / Ruby 交付 | 博文 slug | 状态 |
| --- | --- | --- | --- | --- |
| 6.1 迁移 runner | `schema_migrations` + advisory lock + 事务性 DDL + 失败回滚 | Ruby 写 ~60 行迁移器，再对照 ActiveRecord::Migrator 源码 | `pg-migration-runner` | [ ] |
| 6.2 零停机 DDL | 加列带默认（PG 11+ 不重写表）、`CREATE INDEX CONCURRENTLY`、`NOT VALID` → `VALIDATE`、影子列改类型 | 每一步的锁级别与耗时实测，写成可复用的剧本 | `pg-zero-downtime-ddl` | [ ] |
| 6.3 备份与复制 | `pg_dump` / `pg_restore`、`pg_basebackup` + WAL 归档 + PITR、逻辑复制 | 恢复演练：恢复到某个 LSN/时间点；复制冲突处理 | `pg-backup-pitr-replication` | [ ] |
| 6.4 可观测与容量 | `pg_stat_activity`、`pg_locks` + `pg_blocking_pids()`、autovacuum/bloat、xmin horizon、`pgbench` | Ruby 写一个锁等待/慢查询排查脚本；压测报告 | `pg-observability-vacuum` | [ ] |

### M7 Capstone（topic: `capstone`）

工单/预约系统，核心能力全部由 PG 承载：约束建模 + RLS 多租户 + 队列 worker +
outbox 通知 + 全文检索 + 月分区审计 + 零停机迁移 + 监控面板；Ruby 只做薄 API 层。
产出博文 `pg-capstone-mini-rails-on-pg` 与一张“能力放哪一层、为什么”的对照表。

## 写作约定（每章做完立刻写）

- 文件：`_posts/YYYY-MM-DD-<slug>.md`，`categories: [postgres, <子主题>]`，`tags` 按内容给；
  必须有 `title` / `date` / `categories` / `tags` / `description`（`tools/check_posts.py` 会查）。
- 结构：`## TL;DR` → 问题 → 实验设置（版本 `PostgreSQL 18.7`）→ 实测（SQL、Ruby、EXPLAIN、
  错误码）→ 边界与代价 → 什么时候不该这么做。
- 引用 PG 源码：版本写 `PostgreSQL 18.7`（tag `REL_18_7`），正文用裸 `` `path:line` ``，
  文末 `<!-- source-index:begin -->` 表用 `python3 tools/source_index.py --repo postgres/postgres
  --ref REL_18_7 --write _posts/xxx.md` 生成；不许出现 `blob/master` 链接。
- 验收：`python3 tools/check_posts.py`、`bundle exec jekyll b`、`bash tools/test.sh` 通过；
  并把该章加进 `_learning/pg.md` 的章节列表。

## 节奏

每个实验 1 个晚上（实验 + 博文）：M0–M3 约 2–3 周，M4–M6 约 2–3 周，M7 收尾 2–3 晚。
顺序可以按需跳，但 2.1–2.3 是 3.1 的前置，4.1–4.2 是 6.2 的前置。
