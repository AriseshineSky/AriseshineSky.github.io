---
title: "Rails 后端进阶地图：2025–2026 还在更新的公开课，和 GitLab 这本大型 Rails 单体教科书"
date: 2026-12-15 16:25:00 -0600
categories: [engineering, process]
tags: [learning, courses, rails, ruby, gitlab, postgresql, sidekiq, systems, backend]
description: >-
  按「官方站点还在更新、讲义/实验公开、能直接对上 Rails 后端」三条标准，筛了一遍 Stanford / MIT /
  CMU / Berkeley 2025–2026 的课程：6.1810、15-445、CS145、15-721 优先，另附数据库、操作系统与
  软件工程的可选课；再给出一条 GitLab v19.5.1 的文档与源码阅读路线，把大型 Rails 单体拆成可以逐个验证的纵向切片。
---

> 专栏入口：[Rails 后端进阶地图](/learning/rails-backend/)。
> 查询时间：2026-12-15。只统计**官方课程站仍在维护**、且至少讲义/实验/阅读材料公开的课程；
> 需要校内账号的材料会单独标注。已有的四门课（CS144、MIT 6.5840、Cornell CS6120、Stanford CS149）
> 与仓库里的课程笔记见 [四门公开课，补上仓库里缺的四层](/posts/four-courses-roadmap/)，本文不重复讲。

目标很具体：**主攻 Ruby on Rails 后端，同时对底层原理和硬核实现有兴趣**。所以这份清单不是
"名校公开课大全"，而是三条筛选条件：

1. **最近两年还在开、页面还在更新**：2025 或 2026 学期的 schedule / labs / notes 可访问；
2. **有能自己跑的产出**：实验、编程作业、PSET 或论文阅读列表，不靠"看视频"自证；
3. **能直接对上 Rails 后端的一层**：操作系统/线程/内存、数据库与事务、分布式与队列、
   软件工程与测试，而不是泛泛的 AI 导论。

## TL;DR

| 优先级 | 课程 | 最近公开版本 | 公开材料 | 对 Rails 后端的直接接口 |
| --- | --- | --- | --- | --- |
| 必补 | [MIT 6.1810 OS Engineering](https://pdos.csail.mit.edu/6.1810/2026/) | Fall 2026 | schedule、xv6 书、9 个 lab | Puma 进程/线程、GVL、内存分配、cgroup 与 OOM |
| 必补 | [CMU 15-445/645 Database Systems](https://15445.courses.cs.cmu.edu/) | Fall 2026 | schedule、slides、视频、BusTub 项目 | ActiveRecord、PostgreSQL 存储/索引/事务/恢复 |
| 必补（全新） | [Stanford CS145 Modern Data Systems](https://cs145.stanford.edu/) | Fall 2026 | 公开 cases、notes、PSET、两条免费学习路径 | SQL → 执行 → 分布式查询 → `EXPLAIN` |
| 第二轮 | [CMU 15-721 Advanced Database Systems](https://15721.courses.cs.cmu.edu/) | Fall 2025 | 论文列表、lecture notes | 查询优化、并发控制、恢复、云上数据系统 |
| 已有 | [CS144](/learning/networking/)、[6.5840](/learning/distributed/)、[CS6120](/learning/compilers/)、[CS149](/learning/parallel/) | Fall 2026 / Spring 2026 / Fall 2025 / Fall 2025 | 见各专栏 | 网络、分布式、编译器、并行性能 |

GitLab 这边只记一句结论：**`gitlab-org/gitlab` 的 `doc/development/` + 架构设计文档，是现成的
"大型 Rails 单体工程教科书"**。本文给出一条从架构到数据库、Sidekiq、GraphQL、测试的阅读顺序，
并固定到 `v19.5.1`，避免上游移动后链接失效。

## 一、先别重复：仓库里已经覆盖的四门 + 已有笔记

按一条请求从网络到磁盘的路径，仓库已有的课程已经补了四层：

| 层 | 仓库入口 | 最新版本（2026-12-15 查） |
| --- | --- | --- |
| 网络：TCP/IP 状态机 | [计算机网络 · CS144](/learning/networking/) | Fall 2026 页面仍在更新 checkpoint |
| 分布式：Raft + 分片 KV | [分布式系统 · 6.5840](/learning/distributed/) | Spring 2026 schedule |
| 编译器：IR 与优化 | [编译器 · CS6120](/learning/compilers/) | Fall 2025 self-guided |
| 并行：缓存行 / SIMD / 性能估算 | [并行计算 · CS149](/learning/parallel/) | Fall 2025 讲义 + 2023 录像 |
| 系统基础 | [CS:APP 双语笔记](/learning/csapp/) | 15-213 教材体系 |
| 数据库基础 | [CMU 15-445](/learning/cmu-15-445/) | 笔记基于已有学期；课程页已到 Fall 2026 |
| 操作系统应用视角 | [jyy OS 2026](/learning/jyy-os/) | 30 讲课程地图 |
| Rails 软件工程 | [Berkeley CS169](/learning/cs169/) | 方法论与笔记 |

所以这次不重复推荐"再看一遍 CS:APP/15-445 旧录像"，而是按**缺口**补：OS 实现、数据库内部、
现代数据系统，以及 GitLab 的真实大型 Rails 代码。

## 二、优先补的四门（2025–2026 仍在更新）

### 2.1 MIT 6.1810 Operating System Engineering（Fall 2026）

- 课程站：<https://pdos.csail.mit.edu/6.1810/2026/>（2026 Fall 页面，讲义/实验/xv6 书公开）
- 实验：`util`、`syscall`、`pgtbl`、`traps`、`cow`、`lock`、`net`（网卡驱动）、`fs`、`mmap`
- 为什么对 Rails 有用：
  - Puma 的 worker 进程与线程、CRuby 的 GVL、`fork`/`exec` 与 COW，最终都落在 `fork`、页表、
    锁和调度这些机制上；
  - Sidekiq 的内存膨胀、jemalloc 与 cgroup OOM，和 `pgtbl`/`cow`/`mmap`/page cache 是同一条线；
  - `traps`、`syscall` 让你读懂 Ruby 异常、信号与系统调用边界，不再把 `strace` 当黑盒。
- 和已有笔记的接口：先读 [jyy OS 2026](/learning/jyy-os/) 建立应用视角，再做 6.1810 的内核实现；
  [cgroup 是什么](/posts/cgroup-v2-explained/) 里的内存/CPU/IO 限制，能在这里找到内核侧的落点。
- 读法建议：2026 Fall 的实验和课程节奏公开，选做 `util → syscall → pgtbl → traps → cow → lock`
  六个，不必九个全做；每个 lab 写一页"它对应 Rails 里的哪个东西"。

### 2.2 CMU 15-445/645 Intro to Database Systems（Fall 2026）

- 课程站：<https://15445.courses.cs.cmu.edu/>（Fall 2026 页面已更新，含 schedule、slides、
  lecture video 链接与 projects；历史归档从 Fall 2017 到 Spring 2026 都在）
- 内容：数据模型、存储模型、索引（B+ 树 / 哈希 / 向量过滤）、事务与并发控制、日志与恢复、
  查询执行/优化、并行与分布式架构。
- 为什么仍然值得跟：仓库里的笔记是旧学期内容，Fall 2026 的 schedule 与项目要求有更新
  （包括项目里的 Debug & Reasoning Checks、AI 使用边界等）。对 Rails 来说，15-445 是解释
  **PostgreSQL 在 ActiveRecord 背后做什么** 的最短路径：Buffer Pool、B+ 树、MVCC、WAL、
  `EXPLAIN` 看到的 join/order/aggregate，全都在课里出现。
- 用法：不要重头刷视频。按 Rails 中真实痛点选章节：
  - N+1 / 慢查询 → 索引、查询执行、join 与排序；
  - 事务隔离 / 死锁 → 并发控制、MVCC；
  - `db:rollback` 与崩溃 → WAL、checkpoint、恢复；
  - 连接池与超时 → 结合项目里的 BusTub 并发结构理解资源争用。
- 衔接：读完后直接读 GitLab 的 [database 文档](https://docs.gitlab.com/19.5/development/database/)
  与 `lib/gitlab/database.rb`，把课程概念对到真实 Rails 单体。

### 2.3 Stanford CS145 Modern Data Systems（Fall 2026）

- 课程站：<https://cs145.stanford.edu/>（2026 Fall，改名/重构后的 Modern Data Systems）
- 公开内容：20 个 "case study" 页面（每篇五分钟）、按 SQL / 面试 / 系统方向组织的免费
  `paths`、PSET、`nano quizzes`、slides 与 notes；不在 Stanford 也可以读，站点会要求用
  Google 或邮箱登录来保存进度。
- 主题从 SQL、内存分析、向量索引、查询优化、PostgreSQL `EXPLAIN`、事务、分布式查询与 shuffle
  一直覆盖到现代数据系统的成本。
- 为什么推荐：它比 15-445 更偏**使用与系统直觉**，适合 Rails 后端：你不必先写一个存储引擎，
  也能把"ActiveRecord 生成的 SQL 为什么慢、分布式的 shuffle 成本是什么、向量索引什么时候值"
  读明白。它是 15-445 的轻量前置/并行读物，不是替代品。

### 2.4 CMU 15-721 Advanced Database Systems（Fall 2025）

- 课程页：<https://15721.courses.cs.cmu.edu/>（最新公开页面为 Fall 2025）
- 内容：以论文为主的进阶数据库系统课：查询处理与优化、先进并发控制与恢复、访问方法、
  并行/分布式数据系统、现代云上的数据平台；每周 2–3 篇论文，学生提交 paper review，课程项目
  是研究型项目。
- 定位：**不要在 15-445 之前读**。它适合你已经能解释 PostgreSQL 的 MVCC/索引/WAL 之后，
  想进一步理解 "为什么数据库这么设计" 时读。对 Rails 后端的收益是：
  - 看懂 GitLab 为什么需要 batched background migrations、分区表、数据库拆库；
  - 看懂 PostgreSQL 的查询计划选择、MVCC 膨胀、autovacuum 与索引设计；
  - 形成读数据库论文的能力，而不是只背 "加索引"。

## 三、按需选的四门（数据库、操作系统、Rails 软件工程）

| 课程 | 最近版本 | 公开程度 | 什么时候选 |
| --- | --- | --- | --- |
| [Berkeley CS186 Introduction to Database Systems](https://cs186berkeley.net/) | Fall 2026 | notes、slides、projects 公开；课堂录像在 bCourses（校内） | 想从另一个体系看数据库：与 15-445 内容重叠，但 project 风格不同；查漏补缺用 |
| [Berkeley CS162 Operating Systems](https://cs162.org/) | Fall 2026 | schedule、slides、homework、projects（PintOS）公开 | 6.1810 做完还想再写一个 OS 项目；或更喜欢 PintOS 的线程/文件系统/网络项目 |
| [Berkeley CS169A Software Engineering](https://cs169.org/fa26/) | Fall 2026 | 模块、免费教材 PDF、公开材料；讲座录像为 Fall 2023 YouTube（仅 Berkeley 访问） | 唯一直接以 Rails/SaaS 为载体的软件工程课；仓库已有笔记，建议读模块/教材而不是追录像 |
| [CMU 17-313 Foundations of Software Engineering](https://cmu-313.github.io/) | Fall 2026 | slides、assignments、handouts 公开 | 想补测试（属性测试）、CI/CD、需求与设计文档、开源贡献流程；注意现在项目以 TypeScript/AI 工具链为主，不是 Rails |

几个明确**不放在主推荐**里的：

- **MIT 6.172 Performance Engineering of Software Systems**：OCW 只有 Fall 2018，工具链（ISPC 等）
  偏老；作为"缓存、分支预测、性能工程"的参考书/实验集，不是 2025–2026 还在更新的课。
- **Stanford CS244b Distributed Systems**：公开页面最新到 2024 春，不是每年稳定更新；想读分布式首选
  6.5840。
- **CMU 17-313 的"Rails 味"**：它现在用 TypeScript/Next.js/Vercel 示例，方法（测试、度量、CI、
  开源贡献）可迁移，但别把它当 Rails 代码课。
- **Stanford CS110 / CS143 / CMU 15-418 / Berkeley CS61C**：公开版本较旧或与 CS:APP/CS149 重叠，
  按已有四门课路线里"淘汰表"处理即可。

## 四、把课程接回 Rails：每条知识落在哪

| 课程里的概念 | Rails / GitLab 里的对应物 | 能验收的问题 |
| --- | --- | --- |
| 进程、线程、上下文切换、锁 | Puma worker/thread、GVL、ActiveRecord 连接池、Sidekiq 线程池 | 为什么 Puma 线程数和 DB pool 要对齐？GVL 下什么在并行？ |
| 虚拟内存、COW、page cache、mmap | 进程 RSS、jemalloc、Sidekiq 内存膨胀、cgroup `memory.current` | 为什么 `free()` 后 RSS 不降？为什么容器内存顶到 limit 却先回收 page cache？ |
| 页表、TLB、大页 | 内存访问延迟、jemalloc 大页、Rust/Go/Ruby 进程差异 | 大页一定省内存吗？什么时候只降低 TLB miss？ |
| 存储引擎、B+ 树、过滤器 | PostgreSQL 索引、`EXPLAIN`、ActiveRecord `where`/join/order | 为什么 N+1 和索引缺失是两类问题？ |
| MVCC、锁、WAL、恢复 | PostgreSQL 事务、隔离级别、死锁、迁移/回滚 | 为什么长事务会让表膨胀？迁移为什么不能长时间锁表？ |
| 查询执行、join、排序、优化器 | ActiveRecord 生成 SQL、查询计划、`includes`/`preload` | 为什么 `includes` 有时一条 SQL、有时两条？ |
| 分布式共识、一致性、幂等 | Sidekiq at-least-once、重试/dead set、Redis、多版本兼容 | 为什么 Sidekiq job 必须幂等？滚动发布时新旧 worker 如何共存？ |
| 网络/IO/缓冲 | Workhorse ↔ Puma、Gitaly、Redis/PostgreSQL 连接、慢客户端 | 请求卡在哪一段？Unix socket 与 TCP 的取舍？ |
| 软件工程与测试 | RSpec、factory、feature flag、CI、代码评审 | 如何测试一个带事务和后台任务的 Rails 功能？ |

## 五、GitLab：一本免费的大型 Rails 单体教科书

GitLab 的文档和代码是公开的（CE 开源 + EE 开源的 open-core 模式，现在两套代码在同一个仓库里，
EE 仓库已归档）。对 Rails 后端来说，它的价值不只是"看看别人怎么写"，而是它把**大型 Rails 应用
遇到的工程问题**都写成了规范：数据库迁移怎么不锁表、后台迁移怎么分批、Sidekiq 怎么幂等、
GraphQL/REST API 怎么统一、功能开关怎么配合滚动发布、测试怎么写。

### 5.1 架构：请求从 NGINX 到数据库

GitLab 官方架构页给出的主链路：

```text
用户 → NGINX → GitLab Workhorse → Puma (Rails) ──→ PostgreSQL
                                ├─ Sidekiq (Rails) ─→ Redis
                                ├─ Gitaly (Git 仓库)
                                ├─ GitLab Shell (SSH)
                                └─ GitLab Pages / Registry / KAS ...
```

- **Workhorse**（Go）：放在 Puma 前面做分流、大文件上传、静态文件和 WebSocket 等，减少 Rails
  进程的压力；
- **Puma (Rails)**：Web 请求；**Sidekiq (Rails)**：后台任务；两者共享同一个 Rails 代码库；
- **PostgreSQL**：业务持久化；**Redis**：队列、缓存、会话等；
- **Gitaly / GitLab Shell**：Git 仓库读写与 SSH 接入，和 Rails 通过 API/gRPC 通信。

对 Rails 学习者的意义：这不是"一个 Rails 应用"，而是**Rails 单体 + 若干外部服务**的真实形态。
你可以从请求链路里挑一段深挖，而不是被整个代码库吓退。

### 5.2 文档阅读顺序（固定到 19.5）

以下链接都按 `docs.gitlab.com/19.5/...` 固定版本，避免 "latest" 漂移：

| 顺序 | 文档 | 读什么 |
| --- | --- | --- |
| 1 | [Architecture overview](https://docs.gitlab.com/19.5/development/architecture/) | 组件、请求流、单代码库与部署差异 |
| 2 | [Database](https://docs.gitlab.com/19.5/development/database/) | 数据库开发总览、迁移与查询规范 |
| 3 | [Background operations](https://docs.gitlab.com/19.5/development/database/background_operations/) | 后台操作（如后台迁移）为什么要幂等、可恢复 |
| 4 | [Batched background migrations](https://docs.gitlab.com/19.5/development/database/batched_background_migrations/) | 大表数据迁移如何分批、限流、暂停/恢复 |
| 5 | [Database table partitioning](https://docs.gitlab.com/19.5/development/database/partitioning/) | 分区表与迁移辅助方法 |
| 6 | [Migration style guide](https://docs.gitlab.com/19.5/development/migration_style_guide/) | 迁移怎么写才不锁表、不破坏滚动升级 |
| 7 | [Sidekiq guidelines](https://docs.gitlab.com/19.5/development/sidekiq/) | worker 规范、队列、容量与幂等要求 |
| 8 | [Worker attributes](https://docs.gitlab.com/19.5/development/sidekiq/worker_attributes/) | 队列、延迟、数据库一致性与 worker 属性 |
| 9 | [Idempotent jobs](https://docs.gitlab.com/19.5/development/sidekiq/idempotent_jobs/) | 幂等 job 的判定与实现 |
| 10 | [Testing best practices](https://docs.gitlab.com/19.5/development/testing_guide/best_practices/) | RSpec、factory、测试分层 |
| 11 | [GraphQL guide](https://docs.gitlab.com/19.5/development/graphql_guide/) / [API style guide](https://docs.gitlab.com/19.5/development/api_styleguide/) | Rails 里 GraphQL 与 REST（Grape）的组织方式 |
| 12 | [Performance](https://docs.gitlab.com/19.5/development/performance/) / [Feature flags](https://docs.gitlab.com/19.5/development/feature_flags/) / [Multi-version compatibility](https://docs.gitlab.com/19.5/development/multi_version_compatibility/) | 性能、灰度发布、滚动升级兼容 |

Handbook 里的架构设计文档同样值得读，尤其是 Rails 单体怎么演进：

- [Modular monolith](https://handbook.gitlab.com/handbook/engineering/architecture/design-documents/modular_monolith/)：
  大型 Rails 单体拆模块的背景与边界；
- [Hexagonal Rails monolith](https://handbook.gitlab.com/handbook/engineering/architecture/design-documents/modular_monolith/hexagonal_monolith/)：
  把 Rails 单体改成 ports & adapters 的设计文档；
- [Database guidelines](https://handbook.gitlab.com/handbook/engineering/architecture/guidelines/database/)：
  数据库架构约束与决策。

仓库里已有的 [GitLab 架构剖析](/learning/gitlab/) 专栏（DDD、整洁架构、六边形、事件驱动）
可以和这些文档对照读。

### 5.3 源码怎么读：固定到 `v19.5.1` 的纵向切片

不要从第一行读整个仓库。按一条业务请求做**纵向切片**，每次只追一条线。以下链接固定在
GitLab `v19.5.1`（查询时 GitHub 镜像的稳定 tag；GitLab.com 对应 `v19.5.1-ee`）：

| 层 | 入口（固定版本） | 看什么 |
| --- | --- | --- |
| 路由/API | [`config/routes.rb`](https://github.com/gitlabhq/gitlabhq/blob/v19.5.1/config/routes.rb)、[`lib/api/api.rb`](https://github.com/gitlabhq/gitlabhq/blob/v19.5.1/lib/api/api.rb)、[`app/graphql`](https://github.com/gitlabhq/gitlabhq/tree/v19.5.1/app/graphql) | Rails 路由、Grape API、GraphQL 三个入口怎么分流 |
| 业务服务 | [`app/services`](https://github.com/gitlabhq/gitlabhq/tree/v19.5.1/app/services)（例如 [`merge_requests/create_service.rb`](https://github.com/gitlabhq/gitlabhq/blob/v19.5.1/app/services/merge_requests/create_service.rb)）、`app/finders`、`app/policies` | 为什么业务写在 service，而不是 controller/model |
| 数据模型 | [`app/models`](https://github.com/gitlabhq/gitlabhq/tree/v19.5.1/app/models)、[`lib/gitlab/database.rb`](https://github.com/gitlabhq/gitlabhq/blob/v19.5.1/lib/gitlab/database.rb) | ActiveRecord 使用边界、数据库辅助层、分库/只读路由 |
| 后台任务 | [`app/workers`](https://github.com/gitlabhq/gitlabhq/tree/v19.5.1/app/workers)、[`worker_attributes.rb`](https://github.com/gitlabhq/gitlabhq/blob/v19.5.1/app/workers/concerns/worker_attributes.rb) | 队列拆分、幂等、延迟/去重、容量控制 |
| 数据库迁移 | `db/`、`lib/gitlab/background_migration/`、`db/docs/` | 迁移、post-migration、batched background migration、分区表 |
| 测试 | [`spec`](https://github.com/gitlabhq/gitlabhq/tree/v19.5.1/spec)、`spec/factories`、`spec/support` | RSpec 组织、factory、请求/服务/worker 测试 |

一个可执行的读法（每轮 2–4 小时）：

1. 选一个小功能（例如"创建 merge request"或"创建 issue"）；
2. 从 `config/routes.rb` / `lib/api/api.rb` / `app/graphql` 找到入口；
3. 追到 service → model → 数据库写入；画出事务边界与 Sidekiq 入队点；
4. 打开 `spec/` 里对应的测试，看测试如何固定行为；
5. 最后写一页"如果我要在 Rails 里实现一个简化版"的笔记，或给文档补一个缺失的说明。

想本地运行的话再看 GitLab Development Kit（GDK），不必一上来就跑整套；只读代码用：
`git clone --depth 1 --branch v19.5.1 https://github.com/gitlabhq/gitlabhq.git`，然后用
`git grep` 按类名追调用链即可。

## 六、放到一起的 12 周计划

原则：一次只推两门，一门偏写（lab），一门偏读（论文/文档）；每周至少有可验收产出。

| 周 | 写（动手） | 读（输入） | 产出 |
| --- | --- | --- | --- |
| 1–4 | MIT 6.1810：`util` → `syscall` → `pgtbl` → `traps`（可选 `cow`） | GitLab architecture + testing best practices；[cgroup](/posts/cgroup-v2-explained/) | 4 个 xv6 lab + 一篇"内核机制对 Rails"笔记 |
| 5–8 | CMU 15-445 Fall 2026 选定章节/项目 + Stanford CS145 选读 modules | GitLab database / migrations / background migrations / partitioning | 在本地 Rails 项目用 `EXPLAIN` 分析 3 条慢查询；写一页迁移风险清单 |
| 9–12 | CMU 15-721 选读 2–3 篇论文 | GitLab Sidekiq guidelines/worker attributes/idempotent jobs、GraphQL、feature flags、multi-version compatibility | 给一个 Sidekiq job 写幂等/重试测试；写一条 expand/contract 迁移方案；GitLab 一个纵向切片笔记 |
| 之后按需 | Berkeley CS162（PintOS）或 CS186（数据库项目）、CMU 17-313（测试/工程流程） | 按兴趣选 | 操作系统/数据库/软件工程第二遍深化 |

验收不看"看完没有"，看能不能回答：

- 6.1810：为什么 Puma worker 用进程、线程池怎么和 GVL 互动？为什么容器 OOM 与 cgroup `memory.max` 有关？
- 15-445 / CS145：为什么这 5 条相同的查询慢了 100 倍？`EXPLAIN` 里 `rows`、`Buffers`、锁等待分别说明什么？
- 15-721：PostgreSQL 的 MVCC 为什么会产生表膨胀？`vacuum` 在回收什么？
- GitLab：一个大型 Rails 单体为什么把业务放 service？后台迁移为什么要分批、限流、幂等？

## 七、查询口径与链接

查询日期 **2026-12-15**；以下页面当天可访问（需要校内账号的会标注）：

- MIT 6.1810 Fall 2026：<https://pdos.csail.mit.edu/6.1810/2026/>（schedule/labs/xv6 公开）
- MIT 6.5840 Spring 2026：<https://pdos.csail.mit.edu/6.824/schedule.html>（notes/papers/labs 公开）
- MIT 6.172 OCW：<https://ocw.mit.edu/courses/6-172-performance-engineering-of-software-systems-fall-2018/>
  （Fall 2018，仅作参考书）
- CMU 15-445 Fall 2026：<https://15445.courses.cs.cmu.edu/>（schedule、slides、视频、projects 公开）
- CMU 15-721 Fall 2025：<https://15721.courses.cs.cmu.edu/>（论文/notes 公开）
- CMU 17-313 Fall 2026：<https://cmu-313.github.io/>（slides/handouts 公开）
- Stanford CS145 Fall 2026：<https://cs145.stanford.edu/>（免费路径/case studies/PSET；保存进度需登录）
- Berkeley CS186 Fall 2026：<https://cs186berkeley.net/>（notes/slides/projects 公开；lecture videos 在 bCourses）
- Berkeley CS162 Fall 2026：<https://cs162.org/>（schedule/slides/homework/projects 公开）
- Berkeley CS169A Fall 2026：<https://cs169.org/fa26/>（modules、免费教材公开；录像限 Berkeley 访问）
- GitLab 架构文档：<https://docs.gitlab.com/19.5/development/architecture/>
- GitLab Handbook 架构设计：<https://handbook.gitlab.com/handbook/engineering/architecture/>
- GitLab 源码（固定 tag）：<https://github.com/gitlabhq/gitlabhq/tree/v19.5.1>
  （GitLab.com 同版本路径为 `v19.5.1-ee`；许可证按仓库 LICENSE 区分 CE 开源与 EE open-core）
