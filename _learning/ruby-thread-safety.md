---
title: Ruby / Rails 线程安全 · 高级课堂
icon: fas fa-lock
blurb: 八讲培训课 + 一页速查表：GVL 到底保证什么、四类竞态的解剖、同步原语与数据结构、Rails 的线程/连接池/执行器边界、缓存击穿、任务与 Ractor 选型，最后落到 20 项审查清单与三道实操题。
order: 4
group: ruby
---

这是一门**培训课**：目标是把"并发"从"知道有锁"训练成"能在陌生代码里定位共享状态、
给出可验证修法"的能力。查表请直接跳到最后那页附录——但它不能替代推导。每讲都有可跑的实验与自测，结论都有本机实测或源码/文档依据。

- 对照版本：**CRuby 3.3.8 / 3.4.11**、**Rails 8.1.3**、**concurrent-ruby 1.3.6**
- 主线：心智模型 → 竞态解剖 → 原语 → 数据结构 → Rails 运行时 → 缓存 → 其它载体 → 考核
- 只讨论 CRuby；JRuby/TruffleRuby 没有 GVL，结论会变（第 1 讲标注差异）

## 课程表（仓库内）

源文件在站点仓库 [`ruby-thread-safety-notes/`](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/ruby-thread-safety-notes)：

1. [心智模型：并发、并行，以及 GVL 到底保证了什么](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-thread-safety-notes/01-gvl-mental-model.md) — 三组实测（GVL 兜住的 `+=`、插入调度点后的丢更新、Mutex 修复）、GVL 保证/不保证表、"线程安全=代码+契约"
2. [竞态解剖：原子性、可见性、不变式](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-thread-safety-notes/02-race-anatomy.md) — 四种形态（丢更新/检查后行动/发布未完成/撕裂不变量）、最小复现方法、code review 五问
3. [同步原语：Mutex、Monitor、条件变量、队列](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-thread-safety-notes/03-sync-primitives.md) — `synchronize` 的返回值与异常语义、有界队列的 `while` 而非 `if`、死锁四条件与 `try_lock`
4. [共享数据结构：Hash 的"条件安全"与 copy-on-write](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-thread-safety-notes/04-shared-data-structures.md) — 单次操作原子 vs 多步不安全、COW 读无锁、`fetch_or_store`/`compute_if_absent`、`Ractor.shareable?` 当不可变检查器
5. [Rails 运行时：Puma 线程、连接池、执行器与隔离级别](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-thread-safety-notes/05-rails-runtime.md) — 线程=连接作用域、`executor.wrap`/`reloader.wrap`、请求/线程/进程三个作用域、`IsolatedExecutionState` 默认 `:thread`
6. [缓存与记忆化：`||=` 的三种命运](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-thread-safety-notes/06-cache-memoization.md) — 类级记忆化的两级后果、缓存击穿与单飞（双重检查）、`race_condition_ttl`、后端 `increment` 原子性
7. [后台任务、Fiber 与 Ractor：什么时候不该用线程](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-thread-safety-notes/07-jobs-fiber-ractor.md) — 四种载体选择表、`Thread.new` 的五个必须、Fiber 只解决 IO 等待、Ractor 的 shareable 约束
8. [考核：审查清单、三道实操题与评分标准](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-thread-safety-notes/08-assessment.md) — 20 项 checklist、修丢更新/有界队列/事故诊断、评分维度与实验报告模板
9. [附录：线程安全速查表](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-thread-safety-notes/09-cheatsheet.md) — 语言层/容器/原语/IO/Rails 五张对照表、"安全 / 条件安全 / 不安全"三分法、六个"看起来安全"的陷阱、八组本机实测数字

## 推荐学习路径

1. **01–02**：先建立"原子性来自哪里"的判断力，这是后面所有内容的基准
2. **03–04**：原语与数据结构，配合实验把"能复现"变成习惯
3. **05**：Rails 的边界（连接池/执行器/隔离级别）——线上事故 80% 落在这里
4. **06–07**：缓存击穿与"该不该开线程"，这两个决定影响架构
5. **08**：用清单去审自己的代码，用三道题验收
6. **09**：需要"这东西到底能不能共享"时来查表，别从第一讲讲起

## 相关专栏

- [CRuby 源码笔记](/learning/cruby/) — GVL、`rb_thread_t`、调度点的实现层
- [从 Ruby 到 Rails 的五层桥](/posts/ruby-to-rails-gap/) — 连接池与执行器在整条链路里的位置
- [Active Record 源码研究](/learning/rails-activerecord/) — 连接池租借的真实代码
