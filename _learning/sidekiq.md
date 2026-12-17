---
title: Sidekiq 从入门到精通
icon: fas fa-layer-group
blurb: 十一篇读通 Sidekiq 8.1：client / Redis / server 三段架构、at-least-once 语义、五种 Redis 数据结构、并发与 fetch、定时与中间件、信号与部署、内存与队列调优、一条 job 从 BRPOP 到 munmap 的内存申请/释放全路径，以及「Sidekiq 会丢任务吗」的七条丢失路径与可控边界。中文正文 + 英文折叠对照，每一条默认值都能回查到官方 wiki 或本机 8.1.8 源码。
order: 19
group: rails
---

Sidekiq 的文档不差，但它散在 60 多个 wiki 页面里：入门三页、内部机制藏在 Advanced Options 与 Scaling、
"为什么我的队列卡住"在 Problems and Troubleshooting、Pro/Enterprise 又是另一组页面。这个专栏把它们
按"一个工程师从第一次 `perform_async` 到线上排障"的顺序重排了一遍。

对照版本：**Sidekiq 8.1.8**（`gem list sidekiq` → `8.1.8`，源码用 `gem unpack` 解到本机逐行核对）。
官方资料的引用一律带 wiki 页面链接与访问日期（**2026-12-08**，wiki 仓库 commit `28cef14`）——
wiki 没有版本号，所以日期就是它的版本。会话中提到的 8.0 变化（`*_at` 改成整数毫秒、
`Sidekiq::Job` 取代 `Sidekiq::Worker`、Capsules）会在对应章节单独标注。

三条硬约定（与[双语模板](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/docs/bilingual-post-template.md)一致）：

1. **中文是正文，英文是每节末尾的折叠块**（`<details><summary>English</summary>`），代码块两边一字不差。
2. **每个默认值/命令/数据结构都要能回查**：wiki 给页面链接 + 访问日期，源码给 `lib/sidekiq/*.rb:行号`。
3. **素材里没有的不写**。wiki 没说的行为，写成"wiki 未说明"，不替作者补。

## 分章

1. [入门：从 `perform_async` 到上线前的 checklist](/posts/sidekiq-getting-started/) —
   三段结构、`include Sidekiq::Job`、参数只能是 JSON 类型、`bundle exec sidekiq` 的配置、
   上线前五件事，以及五个常见误解（含 wiki 已过时的 `Sidekiq::Worker.drain_all`）
2. [架构：client / Redis / server 三段落到了哪些类上](/posts/sidekiq-architecture/) —
   `Client#push` 五步与一次 pipeline、CLI→Launcher→Manager→Processor 的启动顺序、
   `BasicFetch` 的一条 `BRPOP`、Processor 的 ack 时机、Capsule（7.0）与 Embedding
3. [可靠性：at-least-once、retry 与 dead set](/posts/sidekiq-delivery-semantics/) —
   `BRPOP` 到 ack 之间的窗口、TERM 的三种结局、25 次四次方退避（wiki 与源码的抖动差异）、
   dead set 的 10,000 条 / 180 天、幂等四条工程手段；Pro 的 reliable fetch 能缩小窗口但不能消除
4. [Redis 数据模型：五种 key 决定了你能查什么](/posts/sidekiq-redis-data-model/) —
   `queue:*` 是 list、`schedule`/`retry`/`dead` 是 sorted set、`processes` 与 `stat:*`，
   以及 8.0 只把 payload 的 `*_at` 改成整数毫秒（score 与 `at` 仍是 float 秒）
5. [并发与吞吐：线程池、fetch 与背压到底在限什么](/posts/sidekiq-concurrency-and-fetch/) —
   `concurrency: 5` 限的是同时在跑的作业、Redis 连接池该开多大、两个 poll interval 的区别、
   队列延迟怎么读、Capsule 按队列分组并发
6. [定时、中间件与 ActiveJob：`perform_in` 之后发生了什么](/posts/sidekiq-scheduled-and-middleware/) —
   `at` 字段与 `zadd`、约 5 秒的调度轮询、client/server 两条中间件链、ActiveJob 包装后的 payload
   与 30% 开销、`push_bulk` 与 `IterableJob`；Ent 的 periodic 与 unique 的边界
7. [运维：信号、部署窗口与可观测性](/posts/sidekiq-operations-and-signals/) —
   TTIN/TSTP/TERM/USR2 一张表、TSTP→TERM 的部署窗口、`lifecycle_events`、
   `Sidekiq::Stats`/ProcessSet/StatsD 三条观测线、TTIN 与 8.0 的 Profiling；Ent 的 rolling restart
8. [调优与排错：内存膨胀、队列延迟与升级到 8](/posts/sidekiq-tuning-and-pitfalls/) —
   三种病（队列延迟 / 单作业慢 / 进程本身）的分诊表、RSS 只涨不降的分配器解释、
   升级到 8 的检查清单、调试工具箱，以及 Batches / Rate Limiting / Unique / Expiring 的买与不买

9. [进程的内存账：一次 boot、四份副本，和三种省法](/posts/sidekiq-process-memory/) —
   用 `smaps_rollup` 量「独立 exec 338 MB vs fork 共享 71 MB」、第一次 GC 把 ΣPss 从 67 MB 抬到 234 MB、
   50 个线程的 947 MB 虚拟内存；再给少副本 / 少加载（含 `-r FILE` 轻启动）/ 不另起进程（Embedded）
   三条路，附横向对照（JVM / Go / BEAM / Node / Python / PHP）与可跑的测量脚本
10. [一次内存的申请与释放：从 BRPOP 到 munmap 的六段路](/posts/sidekiq-memory-allocation-free-path/) —
    `BRPOP` 回复 → `JSON.parse` → RVALUE slot 与 64 KB 页 → `xmalloc`→`malloc`→`mmap`→缺页；
    释放侧的 `Processor` 清引用、GC 惰性清扫与整页 `munmap`、glibc/jemalloc 的 tcache/arena/decay；
    配最小 job 实测「RSS 15→55→16 MB，但 GC 堆页 26→34 不降」与 80 万短命对象的整页归还
11. [Sidekiq 会丢任务吗：七条丢失路径与可控边界](/posts/sidekiq-lose-jobs/) —
    BasicFetch 的 BRPOP 无 ack、TERM/强杀/OOM、Redis 重启与异步复制、retry/schedule 的 ZREM→push 窗口、
    dead 10,000/180 天截断、`retry: false`/中间件吞异常、入队超时与 outbox 兜底

## 怎么读

- **只想知道怎么用**：第 1 + 6 章，其余当字典。
- **准备上线**：第 3 + 7 章，重点是把 TERM 超时与幂等写成 checklist。
- **线上已经出问题**：第 8 章的排错表 → 第 5 章看并发 → 第 4 章用 `Sidekiq::API` 自己查 Redis。
- **想追一个 job 的内存去了哪**：第 9 + 10 章；第 10 章按申请三段、释放三段拆到 `GC.stat` 与分配器参数。
- **担心任务丢失/重复**：第 3 + 11 章；第 11 章把七条丢失路径对到源码，并给效率 Job 与不能丢 Job 的边界。
- **要对着一个真实生产实例取证**：[生产队列取证手册](/learning/sidekiq-forensics/) ——
  五层只读清单（意图 / 进程 / Redis / 日志 / 时间序列）、三个静默泄漏的识别法，以及两个可以直接跑的探针脚本。

## 素材

| 类别 | 来源 |
| --- | --- |
| 入门与用法 | [Getting Started](https://github.com/sidekiq/sidekiq/wiki/Getting-Started) · [The Basics](https://github.com/sidekiq/sidekiq/wiki/The-Basics) · [Best Practices](https://github.com/sidekiq/sidekiq/wiki/Best-Practices) |
| 机制 | [Job Lifecycle](https://github.com/sidekiq/sidekiq/wiki/Job-Lifecycle) · [Advanced Options](https://github.com/sidekiq/sidekiq/wiki/Advanced-Options) · [Scaling](https://github.com/sidekiq/sidekiq/wiki/Scaling) |
| 语义 | [Error Handling](https://github.com/sidekiq/sidekiq/wiki/Error-Handling) · [Job Format](https://github.com/sidekiq/sidekiq/wiki/Job-Format) · [Reliability](https://github.com/sidekiq/sidekiq/wiki/Reliability) |
| 运维 | [Signals](https://github.com/sidekiq/sidekiq/wiki/Signals) · [Deployment](https://github.com/sidekiq/sidekiq/wiki/Deployment) · [Monitoring](https://github.com/sidekiq/sidekiq/wiki/Monitoring) · [Metrics](https://github.com/sidekiq/sidekiq/wiki/Metrics) · [Problems and Troubleshooting](https://github.com/sidekiq/sidekiq/wiki/Problems-and-Troubleshooting) |
| 源码 | 本机 `gem unpack sidekiq-8.1.8`（`lib/sidekiq/*.rb`），行号以 8.1.8 为准 |
| 实测 | [`sidekiq-notes/lab/boot_lab/`](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/sidekiq-notes/lab/boot_lab)：一个最小 Rails 应用 + `measure.rb` / `cow_lab.rb` / `exec_vs_fork.rb`；[`sidekiq-notes/lab/memory_path/`](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/sidekiq-notes/lab/memory_path)：最小 job 的申请/释放账脚本 |
| 内存分层 | [CRuby GC 源码研究](/learning/ruby-gc/) · [jemalloc 与内存管理研究](/learning/jemalloc/) · [分配器阅读笔记](/learning/malloc/) |