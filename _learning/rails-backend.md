---
title: Rails 后端进阶地图
icon: fas fa-route
blurb: 给 Rails 后端工程师的 2025–2026 公开课与 GitLab 源码路线：MIT 6.1810、CMU 15-445/15-721、Stanford CS145，加上 Berkeley CS186/CS162/CS169A、CMU 17-313，以及 GitLab v19.5.1 的文档与源码纵向切片和 12 周落地计划。
order: 37
group: engineering
---

给主攻 **Ruby on Rails 后端**、同时对底层原理和硬核实现感兴趣的读者的学习地图。
完整筛选过程与课程分析在正文：
[Rails 后端进阶地图：2025–2026 还在更新的公开课，和 GitLab 这本大型 Rails 单体教科书](/posts/rails-backend-courses-and-gitlab/)。

筛选只保留三条都满足的课：官方课程站 2025–2026 仍在更新；讲义/实验/阅读材料公开；能直接对上
Rails 后端的一层（OS、数据库、分布式、软件工程）。

## 课程清单

### 优先补的四门

| 课程 | 最新公开版本 | 公开材料 | 对 Rails 后端的接口 |
| --- | --- | --- | --- |
| [MIT 6.1810 Operating System Engineering](https://pdos.csail.mit.edu/6.1810/2026/) | Fall 2026 | schedule、xv6 书、9 个 lab | Puma 进程/线程、GVL、内存分配、cgroup 与 OOM |
| [CMU 15-445/645 Intro to Database Systems](https://15445.courses.cs.cmu.edu/) | Fall 2026 | schedule、slides、视频、BusTub 项目 | ActiveRecord、PostgreSQL 存储/索引/事务/恢复 |
| [Stanford CS145 Modern Data Systems](https://cs145.stanford.edu/) | Fall 2026 | 公开 cases、notes、PSET、免费学习路径 | SQL → 执行 → 分布式查询 → `EXPLAIN` |
| [CMU 15-721 Advanced Database Systems](https://15721.courses.cs.cmu.edu/) | Fall 2025 | 论文列表、lecture notes | 查询优化、并发控制、恢复、云上数据系统 |

### 按需选的四门

| 课程 | 最新公开版本 | 公开材料 | 什么时候选 |
| --- | --- | --- | --- |
| [Berkeley CS186 Introduction to Database Systems](https://cs186berkeley.net/) | Fall 2026 | notes、slides、projects 公开；录像在 bCourses | 与 15-445 互补，查漏补缺 |
| [Berkeley CS162 Operating Systems](https://cs162.org/) | Fall 2026 | schedule、slides、homework、PintOS 项目 | 6.1810 之后想再写一个 OS 项目 |
| [Berkeley CS169A Software Engineering](https://cs169.org/fa26/) | Fall 2026 | 模块、免费教材 PDF；录像限 Berkeley 访问 | 唯一直接以 Rails/SaaS 为载体的软件工程课；读模块/教材即可 |
| [CMU 17-313 Foundations of Software Engineering](https://cmu-313.github.io/) | Fall 2026 | slides、assignments、handouts 公开 | 补测试、CI/CD、需求与设计文档、开源贡献流程（项目以 TypeScript/AI 为主） |

### 已有基础（不重复推荐）

- [CS144 计算机网络](/learning/networking/) — TCP/IP 状态机与 lab
- [MIT 6.5840 分布式系统](/learning/distributed/) — Raft + 分片 KV
- [Cornell CS6120 编译器](/learning/compilers/) — IR 与优化
- [Stanford CS149 并行计算](/learning/parallel/) — 性能估算与并行
- [CS:APP 双语笔记](/learning/csapp/)、[CMU 15-445 笔记](/learning/cmu-15-445/)、
  [jyy OS 2026](/learning/jyy-os/)、[Berkeley CS169](/learning/cs169/)

## 12 周落地计划

原则：一次只推两门，一门偏写（lab），一门偏读（论文/文档）；每周至少有可验收产出。

| 周 | 写（动手） | 读（输入） | 产出 |
| --- | --- | --- | --- |
| 1–4 | MIT 6.1810：`util` → `syscall` → `pgtbl` → `traps`（可选 `cow`） | GitLab architecture + testing best practices；[cgroup](/posts/cgroup-v2-explained/) | 4 个 xv6 lab + 一篇"内核机制对 Rails"笔记 |
| 5–8 | CMU 15-445 Fall 2026 选定章节/项目 + Stanford CS145 选读 modules | GitLab database / migrations / background migrations / partitioning | 在本地 Rails 项目用 `EXPLAIN` 分析 3 条慢查询；写一页迁移风险清单 |
| 9–12 | CMU 15-721 选读 2–3 篇论文 | GitLab Sidekiq guidelines/worker attributes/idempotent jobs、GraphQL、feature flags、multi-version compatibility | 给一个 Sidekiq job 写幂等/重试测试；写一条 expand/contract 迁移方案；GitLab 一个纵向切片笔记 |
| 之后按需 | Berkeley CS162（PintOS）或 CS186（数据库项目）、CMU 17-313（测试/工程流程） | 按兴趣选 | 操作系统/数据库/软件工程第二遍深化 |

## GitLab 阅读路线（固定 v19.5.1）

- 主文档：[Architecture overview](https://docs.gitlab.com/19.5/development/architecture/) →
  [Database](https://docs.gitlab.com/19.5/development/database/) →
  [Background operations](https://docs.gitlab.com/19.5/development/database/background_operations/) →
  [Batched background migrations](https://docs.gitlab.com/19.5/development/database/batched_background_migrations/) →
  [Partitioning](https://docs.gitlab.com/19.5/development/database/partitioning/) →
  [Migration style guide](https://docs.gitlab.com/19.5/development/migration_style_guide/) →
  [Sidekiq](https://docs.gitlab.com/19.5/development/sidekiq/) →
  [Worker attributes](https://docs.gitlab.com/19.5/development/sidekiq/worker_attributes/) →
  [Idempotent jobs](https://docs.gitlab.com/19.5/development/sidekiq/idempotent_jobs/) →
  [Testing best practices](https://docs.gitlab.com/19.5/development/testing_guide/best_practices/) →
  [GraphQL](https://docs.gitlab.com/19.5/development/graphql_guide/) /
  [API style](https://docs.gitlab.com/19.5/development/api_styleguide/) →
  [Performance](https://docs.gitlab.com/19.5/development/performance/) /
  [Feature flags](https://docs.gitlab.com/19.5/development/feature_flags/) /
  [Multi-version compatibility](https://docs.gitlab.com/19.5/development/multi_version_compatibility/)
- Handbook：[Modular monolith](https://handbook.gitlab.com/handbook/engineering/architecture/design-documents/modular_monolith/)、
  [Hexagonal Rails monolith](https://handbook.gitlab.com/handbook/engineering/architecture/design-documents/modular_monolith/hexagonal_monolith/)、
  [Database guidelines](https://handbook.gitlab.com/handbook/engineering/architecture/guidelines/database/)
- 源码纵向切片：
  [`config/routes.rb`](https://github.com/gitlabhq/gitlabhq/blob/v19.5.1/config/routes.rb) /
  [`lib/api/api.rb`](https://github.com/gitlabhq/gitlabhq/blob/v19.5.1/lib/api/api.rb) /
  [`app/graphql`](https://github.com/gitlabhq/gitlabhq/tree/v19.5.1/app/graphql) →
  [`app/services`](https://github.com/gitlabhq/gitlabhq/tree/v19.5.1/app/services) →
  [`app/models`](https://github.com/gitlabhq/gitlabhq/tree/v19.5.1/app/models) +
  [`lib/gitlab/database.rb`](https://github.com/gitlabhq/gitlabhq/blob/v19.5.1/lib/gitlab/database.rb) →
  [`app/workers`](https://github.com/gitlabhq/gitlabhq/tree/v19.5.1/app/workers) +
  [`worker_attributes.rb`](https://github.com/gitlabhq/gitlabhq/blob/v19.5.1/app/workers/concerns/worker_attributes.rb) →
  [`spec`](https://github.com/gitlabhq/gitlabhq/tree/v19.5.1/spec)

## 相关专栏

- [GitLab 学习笔记](/learning/gitlab/) — DDD、六边形、整洁架构与 GitLab 写用例拆解
- [Rails 单体的数据库管理 · 阅读地图](/learning/rails-database/) — GitLab / Canvas / Discourse / Mastodon 与扩容案例、talk
- [Sidekiq 从入门到精通](/learning/sidekiq/)、[生产队列取证手册](/learning/sidekiq-forensics/)
- [软件工程与架构](/categories/engineering/) — 工程流程与跨语言对比
