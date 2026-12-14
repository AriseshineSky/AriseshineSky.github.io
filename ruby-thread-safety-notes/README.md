# Ruby / Rails 线程安全 · 高级课堂

面向已经能写 Rails、但没系统训练过并发的工程师：**八讲 + 一页速查表 + 实验 + 考核**，每讲都能落到可运行的代码，
每一条结论都有本机实测或源码/文档依据。

- 对照版本：**CRuby 3.3.8 / 3.4.11**、**Rails 8.1.3**、**concurrent-ruby 1.3.6**
- 讲解顺序是"心智模型 → 竞态解剖 → 原语 → 数据结构 → Rails 运行时 → 缓存 → 其它载体 → 考核"
- 每一讲末尾有「实验」与「自测」；第 8 讲是可直接用于 code review 的 20 项清单

## 课程表

| 讲 | 主题 | 一句话 |
| --- | --- | --- |
| [01](./01-gvl-mental-model.md) | 心智模型与 GVL | 并发≠并行；GVL 缩小窗口但不消除竞态（三组实测） |
| [02](./02-race-anatomy.md) | 竞态解剖 | 丢更新 / 检查后行动 / 发布未完成 / 撕裂不变量 |
| [03](./03-sync-primitives.md) | 同步原语 | Mutex/Monitor/条件变量/队列；死锁四条件与避免 |
| [04](./04-shared-data-structures.md) | 共享数据结构 | Hash 的"条件安全"、copy-on-write、`Concurrent::Map`/`AtomicFixnum` |
| [05](./05-rails-runtime.md) | Rails 运行时 | Puma 线程、连接池 per-thread、executor、`IsolatedExecutionState` |
| [06](./06-cache-memoization.md) | 缓存与记忆化 | `||=` 的三种命运、缓存击穿、后端原子性差异 |
| [07](./07-jobs-fiber-ractor.md) | 任务 / Fiber / Ractor | 四种载体选择表、`Thread.new` 的五个必须 |
| [08](./08-assessment.md) | 考核 | 20 项审查清单、三道实操题、评分标准、报告模板 |
| [09](./09-cheatsheet.md) | 附录 · 速查表 | 语言层/容器/原语/IO/Rails 五张表，六个"看起来安全"的陷阱，一页查完 |

## 学习要求

1. 每讲先跑「实验」，再看「自测」——**没有复现过的结论不算掌握**；
2. 第 2、5 讲的实验必须自己改参数复现一次失败（把"偶发"变成"稳定"）；
3. 结业标准：能对自己项目里的一个真实共享状态，写出"根因 + 修法 + 代价 + 确定性验证"。

## 约定

- Ruby 只讨论 CRuby（JRuby/TruffleRuby 无 GVL，结论会变，第 1 讲会标注）；
- 所有代码片段可直接复制运行，不依赖 Rails 的片段只依赖标准库或 `concurrent-ruby`；
- 版本差异会明确写出（例如 `IsolatedExecutionState` 的默认隔离级别）。
