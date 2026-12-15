---
title: 生产可观测性
icon: fas fa-chart-line
blurb: 同一套 Rails 电商单体，两个视角：Sentry 里 90 天 34.5 万事件回答「哪里在报错」，New Relic 里 30 分钟 19.4 万请求回答「谁在打数据库、打多少、多慢」。共同口径是「只用聚合数字 + 不写内部标识」。
order: 35
group: engineering
---

线上系统的问题只有两类问法：**哪里坏了**，和**哪里慢了**。前者靠错误数据（Sentry），
后者靠 APM 数据（New Relic）。这两套数据看起来是两个工具，实际上要回答的是同一组问题——
**归因到代码**，而不是归因到「有个接口慢」或「有个错」。

这个专栏按这两个视角组织，技术形态统一是 **Rails 单体 + Spree + MySQL + Redis + Sidekiq + Elasticsearch**：
文中只保留聚合数字与技术模式，不写公司、项目、账号、实例地址、商户号与任何用户数据。

## 导读

- [90 天 478 个未解决异常：一份 Rails 电商的 Sentry 复盘](/posts/sentry-90d-retro/) —
  三个短事故占 95% 事件量、456 个 `level=error` 里一半是业务拒绝、`0/478` 有 release 标签，
  以及十条能直接抄的改法
- [从一条 New Relic 链接读出 Rails 的数据库画像](/posts/newrelic-rails-db/) —
  五层数据（Overview → Transactions → Traces → Databases → NRDB）、六个实测发现
  （DB 只占 6.6%、某接口单请求 758 条 SQL、`WHERE variant_id = ?` 三十五分钟一万次、
  读写分离路由、24 小时劣化）、一份 NRQL 手册，以及 `SqlTrace = 0` 这个最贵的埋点缺口

## 两套数据的分工

| 问题 | 数据源 | 关键字段 / 接口 | 典型盲区 |
| --- | --- | --- | --- |
| 哪个错误最严重？ | Sentry | `issue` 的 `count`、`firstSeen → lastSeen`、`level`、`culprit` | 按事件量排序 ≠ 按影响面排序 |
| 哪个版本引入的？ | Sentry | `release` 标签 | 未接 release 时只能靠时间戳对部署记录 |
| DB 是不是瓶颈？ | APM Overview | `duration`、`databaseDuration`、Apdex | 平均值掩盖 N+1 与长尾 |
| 哪个接口在打数据库？ | `Transaction` | `name`、`databaseCallCount`、`databaseDuration` | 只看耗时、不看次数 |
| 具体是哪条 SQL？ | `Span` | `db.statement`、`name`（`Datastore/statement/MySQL/<Model>/<op>`） | Span 采样，绝对值不可信 |
| 为什么慢（执行计划）？ | `SqlTrace` | 语句样本 + EXPLAIN | 默认未开，需要 `explain_threshold` |
| 读写分离有没有生效？ | `Span` | `peer.hostname`、`db.instance` | 配错时不报错，只是全打主库 |
| 引擎内部为什么慢？ | 都不行 | `performance_schema`、`pg_stat_statements`、`SHOW ENGINE INNODB STATUS` | APM 只有「应用眼里的数据库」 |

一句话：**Sentry 回答「异常发生在哪段代码」，APM 回答「时间花在哪一层」**。
两者都用「聚合 + 指纹」的写法，才能把结论落回某一行 Ruby。

## 共同口径（两篇都遵守）

1. **只用聚合口径**：issue 数 / 事件数 / 调用次数 / 分位数 / 总量，不贴原始清单、不导出原始数据。
2. **指纹优先**：异常按 `culprit` 前缀（Web / Sidekiq / 浏览器）归并，SQL 按 `db.statement` 归并，
   而不是逐个实例看。
3. **采样要声明**：Sentry 侧事件有配额截断，APM 侧 Span 采样率实测约 **15%**
   （`sum(databaseCallCount)` 与 `count(*) FROM Span` 的比值）。**比例可信，绝对值不可信**。
4. **脱敏是硬约定**：不写账号、应用名、实例 IP、实体 GUID、商户号与任何用户数据；
   自研接口与任务名一律抽象化（例如「后台批量删除接口」「订阅续购建单任务」）。
5. **口径写进正文**：每篇开头写清时间窗、过滤条件、数据来源接口，便于复现与反驳。

## 两篇的结论对照

| 主题 | 错误视角（Sentry） | 性能视角（APM） |
| --- | --- | --- |
| 头部集中度 | 约 90% 事件量来自 3 个短事故 | 6.6% 的耗时来自数据库，Ruby + 外部 HTTP 占九成 |
| 「第一名」的性质 | 挂在高流量路径上最蠢的 bug（少一个局部变量） | 单请求 758 条 SQL 的后台接口（结构性的 N+1） |
| 长尾的形状 | 几乎全是依赖状态：连接池、ES 只读块、Redis OOM、第三方 4xx | 高频低延迟查询才是 MySQL 时间的主要消费者 |
| 缺什么 | `0/478` 有 release → 无法归因版本 | `SqlTrace = 0` → 无法看执行计划 |
| 最贵的一步 | 加 release 标签（一行代码换全部归因能力） | 开慢 SQL 追踪 + EXPLAIN（一个配置换全部计划直觉） |
| 共同点 | **没有版本/计划这类上下文，数据只能描述现象** | 同上 |

## 后续可扩展

- 把 APM 侧的「次数 + 指纹」做成 CI 断言：`databaseCallCount` p50 超过阈值的接口不允许合入
- 用 `TIMESERIES` 做发布前后的对照窗口，把「变慢了」变成「第几小时开始变慢」
- 两套数据的同一个 `trace_id`／`release` 对齐，做「某个版本既增加了错误、也增加了查询次数」的联合看板
- 深度研究见[生产环境错误图谱](/learning/prod-errors/)（错误侧分章笔记）与
  `/learning/rails-active-record/`、`/learning/sidekiq/`（成因侧）
