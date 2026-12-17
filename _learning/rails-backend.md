---
title: Rails 后端进阶地图
icon: fas fa-route
blurb: 给 Rails 后端工程师的公开课与工程资料地图：MIT 6.1810、CMU 15-445/15-721、Stanford CS145，加上 Berkeley CS186/CS162/CS169A、CMU 17-313；再整理 GitLab 文档/源码路线、数据库扩容案例、runner / Rake / 迁移规范，以及站内可复用的 Rails 源码与生产专栏。
order: 37
group: engineering
---

给主攻 **Ruby on Rails 后端**、同时对底层原理和硬核实现感兴趣的读者的学习地图。
完整筛选过程与课程分析在正文：
[Rails 后端进阶地图：2025–2026 还在更新的公开课，和 GitLab 这本大型 Rails 单体教科书](/posts/rails-backend-courses-and-gitlab/)。

这个专栏分两层：

1. **公开课**：只保留"官方课程站 2025–2026 仍在更新、讲义/实验/阅读材料公开、能直接对上 Rails 后端的一层"的课；
2. **工程资料**：GitLab 文档与源码路线、数据库扩容案例、runner / Rake / 迁移规范，以及站内已经写好的源码、Sidekiq、可观测性与生产复盘专栏。

## 一、公开课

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

## 二、12 周落地计划

原则：一次只推两门，一门偏写（lab），一门偏读（论文/文档）；每周至少有可验收产出。

| 周 | 写（动手） | 读（输入） | 产出 |
| --- | --- | --- | --- |
| 1–4 | MIT 6.1810：`util` → `syscall` → `pgtbl` → `traps`（可选 `cow`） | GitLab architecture + testing best practices；[cgroup](/posts/cgroup-v2-explained/) | 4 个 xv6 lab + 一篇"内核机制对 Rails"笔记 |
| 5–8 | CMU 15-445 Fall 2026 选定章节/项目 + Stanford CS145 选读 modules | GitLab database / migrations / background migrations / partitioning；[Rails 单体的数据库管理](/learning/rails-database/) | 在本地 Rails 项目用 `EXPLAIN` 分析 3 条慢查询；写一页迁移风险清单 |
| 9–12 | CMU 15-721 选读 2–3 篇论文 | GitLab Sidekiq guidelines/worker attributes/idempotent jobs、GraphQL、feature flags、multi-version compatibility | 给一个 Sidekiq job 写幂等/重试测试；写一条 expand/contract 迁移方案；GitLab 一个纵向切片笔记 |
| 之后按需 | Berkeley CS162（PintOS）或 CS186（数据库项目）、CMU 17-313（测试/工程流程） | 按兴趣选 | 操作系统/数据库/软件工程第二遍深化 |

## 三、GitLab 阅读路线（固定 v19.5.1）

GitLab 是公开资料最全的大型 Rails 单体之一，`doc/development/` 与架构设计文档可以当一本"Rails 单体工程教科书"。

### 3.1 文档阅读顺序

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

### 3.2 源码纵向切片

- [`config/routes.rb`](https://github.com/gitlabhq/gitlabhq/blob/v19.5.1/config/routes.rb) /
  [`lib/api/api.rb`](https://github.com/gitlabhq/gitlabhq/blob/v19.5.1/lib/api/api.rb) /
  [`app/graphql`](https://github.com/gitlabhq/gitlabhq/tree/v19.5.1/app/graphql) →
  [`app/services`](https://github.com/gitlabhq/gitlabhq/tree/v19.5.1/app/services) →
  [`app/models`](https://github.com/gitlabhq/gitlabhq/tree/v19.5.1/app/models) +
  [`lib/gitlab/database.rb`](https://github.com/gitlabhq/gitlabhq/blob/v19.5.1/lib/gitlab/database.rb) →
  [`app/workers`](https://github.com/gitlabhq/gitlabhq/tree/v19.5.1/app/workers) +
  [`worker_attributes.rb`](https://github.com/gitlabhq/gitlabhq/blob/v19.5.1/app/workers/concerns/worker_attributes.rb) →
  [`spec`](https://github.com/gitlabhq/gitlabhq/tree/v19.5.1/spec)

### 3.3 从文档到检查清单

把 GitLab 数据库文档读成可执行规则，见专栏配套文章
[把 GitLab 的数据库文档读成一份检查清单](/posts/gitlab-database-engineering-handbook/)。

## 四、数据库与扩容资料

| 主题 | 入口 | 里面有什么 |
| --- | --- | --- |
| Rails 单体数据库管理总览 | [Rails 单体的数据库管理 · 阅读地图](/learning/rails-database/) | GitLab / Canvas / Discourse / Mastodon 开源实现、Shopify/GitHub/Instacart 扩容案例、talks、按症状选材料 |
| 数据库扩容专题文章 | [Rails 单体的数据库瓶颈](/posts/rails-database-scaling-reading-map/) | 从 byroot 的 scale vs latency 开始，到分片/多库/连接预算的完整阅读顺序 |
| PostgreSQL 适配器与能力位 | [Rails 与 PostgreSQL 研究](/learning/rails-postgres/) | ActiveRecord PostgreSQL adapter、类型/DDL/DML/事务/锁、Solid Queue、LISTEN/NOTIFY |
| Active Record 内部机制 | [Active Record 源码研究](/learning/rails-activerecord/) | 连接池、Relation/Arel、事务/回调、预加载、迁移、查询缓存与锁 |
| 线上数据库画像 | [从 New Relic 读 Rails 数据库画像](/posts/newrelic-rails-db/) | 五层 APM 数据、N+1 查询次数、SQL 指纹、读写分离与趋势 |
| 迁移策略 | [Expand/Contract 迁移](/posts/rails-expand-contract-migrations/) · [GitLab Migration Style Guide](https://docs.gitlab.com/development/migration_style_guide/) | 零停机迁移、`CONCURRENTLY`、后台迁移与回滚 |

## 五、站内可复用的专栏导航

### 5.1 Rails 源码与组件

| 专栏 | 内容 |
| --- | --- |
| [Rails 源码地图](/learning/rails-source-map/) | 12 个 gem、18 条阅读路线、行号契约与自检命令 |
| [Rails 启动与装配](/learning/rails-railties/) | `bin/rails` → `config/application` → initializers → Zeitwerk → executor/reloader |
| [Active Support 工具箱](/learning/rails-activesupport/) | Concern（[含 include/extend/prepend 前置](/posts/ruby-include-extend-prepend-lookup/)）、Callbacks、Notifications、CurrentAttributes、Cache、签名加密、时区 |
| [Active Model 与类型系统](/learning/rails-activemodel/) | 属性契约、变体/验证/错误/脏检查、`ActiveModel::Model`、`SecurePassword` |
| [Active Record 源码研究](/learning/rails-activerecord/) | Base 模块拼装、连接池、Relation/Arel、事务、关联、迁移、缓存与锁 |
| [Action Pack 请求生命周期](/learning/rails-actionpack/) | 中间件栈、路由、dispatch、Strong Parameters、rendering、异常与 CSRF |
| [Action View 模板层](/learning/rails-actionview/) | 模板编译/查找、OutputBuffer 与安全、partial/layout、helpers、fragment cache |
| [Active Job 与后台任务](/learning/rails-activejob/) | `perform_later`、GlobalID 序列化、适配器、重试/丢弃、Continuation |
| [Action Mailer](/learning/rails-actionmailer/)、[Action Mailbox](/learning/rails-actionmailbox/)、[Action Cable](/learning/rails-actioncable/)、[Active Storage](/learning/rails-activestorage/)、[Action Text](/learning/rails-actiontext/) | 邮件、入站邮件、WebSocket、文件上传、富文本逐组件拆解 |

### 5.2 Ruby 运行时、Sidekiq 与系统性能

| 专栏 | 内容 |
| --- | --- |
| [Ruby 源码研究](/learning/ruby/) | 值表示、方法查找、类/iclass、常量表、VM 帧、JIT（[include/extend/prepend 用户层说明](/posts/ruby-include-extend-prepend-lookup/)） |
| [CRuby GC 源码研究](/learning/ruby-gc/) | RVALUE/slot/64 KB 页、四条 GC 触发线、标记/写屏障、惰性清扫、压缩、finalizer、Ractor |
| [Ruby / Rails 线程安全](/learning/ruby-thread-safety/) | GVL、竞态、同步原语、连接池/执行器边界、缓存击穿、Ractor 选型、审查清单 |
| [Sidekiq 从入门到精通](/learning/sidekiq/) | 架构、at-least-once、Redis 数据模型、并发/fetch、定时/中间件、部署/信号、调优、[内存申请/释放全路径](/posts/sidekiq-memory-allocation-free-path/) |
| [生产队列取证手册](/learning/sidekiq-forensics/) | 五层只读检查清单、静默泄漏识别、可运行探针 |
| [jemalloc 研究](/learning/jemalloc/) · [分配器阅读笔记](/learning/malloc/) | size class/arena/slab/extent、malloc/free 路径、`mmap`/缺页/COW、cgroup 与内核页分配 |
| [Coroutine / Fiber](/learning/coroutine/) | 协程实现、C 上下文切换、Ruby Fiber C 层、Scheduler 与 M:N 对照 |
| [Cgroup v2](/posts/cgroup-v2-explained/) · [堆与 RSS](/posts/why-heap-linux-memory/) | 容器 CPU/内存/IO 记账、内存归还与 OOM |

### 5.3 生产可观测性、错误复盘与架构

| 专栏 / 文章 | 内容 |
| --- | --- |
| [生产可观测性](/learning/observability/) | [Sentry 90 天复盘](/posts/sentry-90d-retro/)、[New Relic 数据库画像](/posts/newrelic-rails-db/)、聚合数字口径与埋点缺口 |
| [生产环境错误图谱](/learning/prod-errors/) | 90 天生产错误的十一章分类地图 |
| [生产队列取证](/learning/sidekiq-forensics/)、[Sidekiq Pod 取证](/posts/sidekiq-pod-forensics/) | 队列延迟、进程/Redis/日志/时间序列五层取证 |
| [GitLab 学习笔记](/learning/gitlab/) | DDD、六边形、整洁架构、GitLab 写用例拆解 |
| [模块化单体](/learning/modular-monolith/)、[一线工程博客精读](/learning/engineering-blogs/) | 大型 Rails 单体边界、公司工程博客与架构取舍 |

## 六、文档与资料速查（外部）

### 6.1 Rails 官方

- [The Rails Command Line](https://guides.rubyonrails.org/command_line.html) —
  [`bin/rails runner`](https://guides.rubyonrails.org/command_line.html#bin-rails-runner)（默认包在 Executor 里，`--skip-executor` 例外）与
  [Custom Rake Tasks](https://guides.rubyonrails.org/command_line.html#custom-rake-tasks)（`lib/tasks/*.rake`、参数、命名空间）
- [Threading and Code Execution in Rails](https://guides.rubyonrails.org/threading_and_code_execution.html) — `Rails.application.executor.wrap` 与请求/任务边界
- [Active Record Multiple Databases](https://guides.rubyonrails.org/active_record_multiple_databases.html) · [Active Record Query Interface](https://guides.rubyonrails.org/active_record_querying.html)

### 6.2 GitLab 运行脚本、Rake 与迁移

- [Rails console / Using the Rails Runner](https://docs.gitlab.com/administration/operations/rails_console/) — `gitlab-rails runner` 的生产用法、脚本权限/完整路径、显式输出、cron/脚本场景
- [Rake tasks（administration）](https://docs.gitlab.com/administration/raketasks/) — 管理员 Rake 任务、必须在 Rails node 执行
- [Rake tasks for developers](https://docs.gitlab.com/development/rake_tasks/) — 开发/seed Rake 任务
- [Testing Rake tasks](https://docs.gitlab.com/development/testing_guide/testing_rake_tasks/) — RSpec `type: :task`、`run_rake_task`、`:silence_stdout`
- [Migration Style Guide](https://docs.gitlab.com/development/migration_style_guide/) ·
  [Post-deployment migrations](https://docs.gitlab.com/development/database/post_deployment_migrations/) ·
  [Batched background migrations](https://docs.gitlab.com/development/database/batched_background_migrations/) — 大表变更与数据回填的正确形态

### 6.3 其他开源项目的任务规范

- [Chatwoot Backend Guidelines](https://chatwoot.help/hc/handbook/articles/1743728412-backend-guidelines) — 明确要求："Rake tasks should only serve as an orchestrator. Move core logic to services or jobs."
- Mastodon / Discourse 的 Rake 任务适合看具体写法，但公开文档没有 GitLab 这样成体系的任务规范。

### 6.4 一线公司数据库与单体扩容

- [GitLab: Scaling the GitLab database](https://about.gitlab.com/blog/scaling-the-gitlab-database/)
- [GitHub: Partitioning GitHub's relational databases](https://github.blog/engineering/infrastructure/partitioning-githubs-relational-databases-scale/)
- [Shopify: A Pods Architecture To Allow Shopify To Scale](https://shopify.engineering/a-pods-architecture-to-allow-shopify-to-scale)
- [Instacart: Distributing Data Across Multiple Postgres Databases with Rails](https://tech.instacart.com/scaling-at-instacart-distributing-data-across-multiple-postgres-databases-with-rails-13b1e4eba202)
- [byroot: The Mythical IO-Bound Rails App](https://byroot.github.io/ruby/performance/2025/01/23/the-mythical-io-bound-rails-app.html)

更多案例、talk 与按症状索引见 [Rails 单体的数据库管理 · 阅读地图](/learning/rails-database/)。

## 七、按问题查资料

| 问题 | 先看 |
| --- | --- |
| Rails 启动/中间件/请求怎么走 | [Rails 源码地图](/learning/rails-source-map/) → [Rails 启动](/learning/rails-railties/) → [Action Pack](/learning/rails-actionpack/) |
| 表单对象、验证、属性赋值 | [Active Model](/learning/rails-activemodel/) + [ActiveModel::Model 是什么](/posts/activemodel-model-api/) |
| ActiveRecord 查询/事务/连接池 | [Active Record 源码研究](/learning/rails-activerecord/) + [Rails 与 PostgreSQL](/learning/rails-postgres/) |
| 数据库变慢、N+1、扩容、分片 | [Rails 单体的数据库管理](/learning/rails-database/) + [New Relic 数据库画像](/posts/newrelic-rails-db/) |
| runner / Rake / 后台迁移怎么写 | [Rails 的 runner、Rake task 与 cron job](/posts/rails-runner-rake-cron/) + 本页第六节 6.1–6.3 + [Sidekiq](/learning/sidekiq/) + [Active Job](/learning/rails-activejob/) |
| Sidekiq 失败/内存/延迟 | [Sidekiq 从入门到精通](/learning/sidekiq/) + [生产队列取证](/learning/sidekiq-forensics/) + [Sidekiq 内存路径](/posts/sidekiq-memory-allocation-free-path/) |
| 容器 OOM、RSS 不降、内存归还 | [cgroup v2](/posts/cgroup-v2-explained/) + [jemalloc](/learning/jemalloc/) + [分配器笔记](/learning/malloc/) |
| 线上错误与性能复盘 | [生产可观测性](/learning/observability/) + [生产环境错误图谱](/learning/prod-errors/) |
| 大型 Rails 单体怎么读 | [Rails 后端进阶地图](/posts/rails-backend-courses-and-gitlab/) + [GitLab 学习笔记](/learning/gitlab/) + [模块化单体](/learning/modular-monolith/) |

## 八、GitLab 源码怎么读：固定 `v19.5.1`

不要从第一行读整个仓库。按一条业务请求做**纵向切片**：

1. 从 `config/routes.rb` / `lib/api/api.rb` / `app/graphql` 找到入口；
2. 追到 `app/services` → `app/models` → 数据库写入，画出事务边界与 Sidekiq 入队点；
3. 打开 `spec/` 对应测试，看行为怎么被固定；
4. 写一页"如果我在自己的 Rails 项目里实现一个简化版"笔记。

本地只读代码：

```bash
git clone --depth 1 --branch v19.5.1 https://github.com/gitlabhq/gitlabhq.git
```

## 相关专栏

- [Rails 单体的数据库管理 · 阅读地图](/learning/rails-database/) — 开源样本、扩容案例、talk
- [Rails 与 PostgreSQL 研究](/learning/rails-postgres/)、[Active Record 源码研究](/learning/rails-activerecord/)
- [Sidekiq 从入门到精通](/learning/sidekiq/)、[生产队列取证手册](/learning/sidekiq-forensics/)
- [生产可观测性](/learning/observability/)、[生产环境错误图谱](/learning/prod-errors/)
- [软件工程与架构](/categories/engineering/) — 工程流程与跨语言对比
