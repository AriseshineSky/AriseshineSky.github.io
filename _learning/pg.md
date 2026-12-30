---
title: PostgreSQL 实验室
icon: fas fa-database
blurb: 用 Ruby 驱动，把 PostgreSQL 18 的特性逐个用一遍：约束、范围类型与存证、隔离级别与显式锁、advisory lock、队列与 outbox、限流、索引与 EXPLAIN、全文检索、分区、RLS 多租户、触发器、迁移与零停机 DDL、备份恢复与复制。每章一个可重复运行的实验，加一篇实测博文。
order: 28
group: systems
---

这个专栏不从“SQL 语法”入手，而是从**工程问题**入手：一件事在应用里要怎么写、在数据库里
又能怎么写，写完之后锁、事务、计划、代价各是什么。每个实验都是
`pg-notes/<模块>/check.rb`：重置 schema、执行 SQL、断言 SQLSTATE/结果，`rake lab:all`
从零重建后全部通过。

对照版本：**PostgreSQL 18.7**（Arch `postgresql 18.7-1`，本机 `initdb` 起的临时集群），
源码引用钉在 [`postgres/postgres@REL_18_7`](https://github.com/postgres/postgres/tree/REL_18_7)。

## 设计原则

- 每条方法三重对照：**PG 特性 → 软件工程概念 → Ruby 可运行代码**。
- 实验集群只监听 unix socket（`/tmp/pg-lab-$USER:55432`），不碰系统集群；每次连接先设
  `statement_timeout`。
- Ruby 侧只用 `pg` gem 写原生 SQL，不用 ORM；后面章节再把逻辑逐块下沉到数据库，记录收益与代价。

## 章节

模块与进度见仓库里 `pg-notes/PLAN.md`；每章做完后在这里补链接。

| 模块 | 主题 | 状态 |
| --- | --- | --- |
| M0 | 观测台：临时集群、harness、MVCC 世界观 | 进行中 |
| M1 | 数据建模：约束即规格、类型即值对象、规范化 vs JSONB、时态与审计 | 待写 |
| M2 | 事务与并发：隔离级别、显式锁与死锁、等待策略、advisory lock、幂等 | 待写 |
| M3 | 用 PG 造中间件：队列、outbox、LISTEN/NOTIFY、限流、物化视图 | 待写 |
| M4 | 查询与性能：索引解剖、EXPLAIN、窗口与递归 CTE、全文检索、分区 | 待写 |
| M5 | 逻辑下沉：PL/pgSQL 与安全、RLS 多租户、触发器、扩展 | 待写 |
| M6 | 演进与运维：迁移 runner、零停机 DDL、备份复制、可观测与容量 | 待写 |
| M7 | Capstone：mini Rails-on-PG | 待写 |

## 相关专栏

- [Rails 与 PostgreSQL 研究](/learning/rails-postgres/) — 同一个数据库，换一个视角：看 Rails
  8.1.3 的适配器把哪些 PG 特性包了、哪些没包。
- [CMU 15-445 数据库系统](/learning/cmu-15-445/) — 存储引擎、索引、事务的理论侧。
- [Redis 深度研究](/learning/redis/) — 2.4 的 advisory lock 和 3.1 的队列都会拿它做对照。
