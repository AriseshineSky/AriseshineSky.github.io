---
title: "从一条 New Relic 链接读出 Rails 的数据库画像：五层数据、六个发现、一份 NRQL 手册"
date: 2026-12-15 08:10:00 -0600
categories: [engineering, observability]
tags: [new-relic, observability, rails, activerecord, mysql, performance, nrql, n-plus-one]
description: >-
  APM 首页只告诉你「DB 占 6.6%」。往下翻五层数据，能拿到 N+1 的查询次数分布、具体 SQL 指纹、
  读写分离的路由比例、以及一条藏在 24 小时趋势里的劣化。这是一次 30 分钟窗口的实测：
  19.4 万请求、192 万次 datastore 调用、29.2 万条 span，外加三个必须自己补上的埋点缺口。
---

监控工具最容易被误用的地方，是把首页那几个数字当成结论。一条 APM 链接打开，看到
「响应时间 375ms、Apdex 0.98、数据库占 6.6%」，多数人会得出「还行，收工」。
但同一个窗口里还躺着这些东西：某个后台接口**一次请求打 758 条 SQL**、
`WHERE variant_id = ?` 在 30 分钟里被执行了 **10,343 次**、
MySQL 流量被分到三台实例、以及 **6 小时前开始的一轮劣化**（P95 从 0.45s 涨到 1.44s）。

它们不是首页漏掉的细节，而是首页**本来就不该承载**的信息。
APM 的数据是有层次的，每一层回答一类问题；用错层，就会得出「DB 不是瓶颈」这种正确但无用的结论。

## TL;DR

- **APM 首页只回答一个问题**：DB 是不是瓶颈。答「不是」就够了吗？不够——它同时藏掉了 N+1、慢 SQL、读写分离路由和趋势。
- **五层数据各司其职**：Overview（占比）→ Transactions（归属）→ Traces（调用栈）→ Databases（语句级）→ NRDB/NRQL（任意切片）。
- **段名就是 Rails 的调用栈**：`Middleware/Rack/...` → `Controller/...` → `Datastore/statement/MySQL/<Model>/<AR 方法>`，读 trace 等于读框架的分层。
- **N+1 有两个可测的量**：`databaseCallCount`（次数）与 `db.statement`（指纹）。前者定位接口，后者定位代码。
- **Span 是采样的**：29.2 万条 datastore span 对 192 万次真实调用 ≈ 15%。比例可信，绝对值不可信。
- **`SqlTrace` 为 0 是最贵的缺口**：没有慢 SQL 追踪，就没有 EXPLAIN，这一层恰恰最接近「数据库知识」。

> 数据口径：某个生产 Rails 单体（Rails + Spree + MySQL + Redis + Sidekiq）的 **30 分钟**窗口，
> 取数方式为 New Relic NerdGraph 的只读 NRQL 查询。文中只保留聚合数字与技术模式，
> 不写公司、项目、账号、实例地址与任何用户数据；自研接口与任务名做抽象化处理。

## 一、先搞清楚那条 URL 在看什么

New Relic 的实体 GUID 是 base64 编码的复合 id，解开后形如：

```text
<accountId>|APM|APPLICATION|<appId>
```

一条 APM 首页链接通常带四个参数：`account`（账号）、`duration`（时间窗，毫秒，`1800000` = 30 分钟）、
`state`（前端筛选状态的哈希，与数据无关）、以及路径里的 GUID。
所以「打开一个链接」≈「在一个应用上定了一个 30 分钟的切片」。

这个默认值本身是个陷阱：**30 分钟窗口看不见周内规律，也看不见劣化的起点**。
本文后面那次「6 小时前的劣化」，就是把同一套查询换成 `SINCE 24 hours ago TIMESERIES` 才浮出来的。

## 二、五层数据，各自回答什么问题

| 层 | 主要事件 / 入口 | 回答的问题 | 常见误用 |
| --- | --- | --- | --- |
| **Overview** | 首页汇总指标 | DB 是不是瓶颈？整体健康度？ | 把「DB 占 6.6%」当成「DB 没问题」 |
| **Transactions** | `Transaction` 事件 | 哪些 controller / job 在付钱？ | 只看平均耗时，不看 `databaseCallCount` |
| **Traces** | `TransactionTrace` | 这一个请求的调用栈长什么样？ | 只看最慢节点，忽略段结构 |
| **Databases** | `Datastore/*` 指标、慢 SQL | 哪类语句、哪张表、哪个操作？ | 没有 EXPLAIN 就当成「SQL 慢」 |
| **NRDB / NRQL** | `Span`、`SqlTrace`、`TransactionError` | 任意维度的切片与趋势 | 忘了 span 采样，拿绝对值下结论 |

这条**聚合 → 事务 → 链路 → 语句 → 原始事件**的阶梯，本质上和排查一个 Rails 请求的
「总耗时 → 哪个 action → 哪一段代码 → 哪条 SQL → 执行计划」是同一件事。

## 三、段名就是 Rails 的调用栈

trace 里的段（segment）命名不是随意的，它把 Rack 中间件栈和 ActiveRecord 的操作都摆出来了。
一次真实请求的段名大概长这样：

```text
Middleware/Rack/ActionDispatch::Static/call
Middleware/Rack/Rack::Deflater/call
Middleware/Rack/Rack::Cors/call
Nested/Controller/Rack/MyApp::Application/call
  Controller/spree/products/show
    Ruby/ActiveRecord/Model/Spree::Variant/find
      Datastore/statement/MySQL/Spree::Variant/select
    View/spree/products/show
```

几个能直接学到的结论：

1. **中间件是有成本的**：`Rack::Deflater`、`Rack::Cors` 这些看起来「免费」的中间件各自占一段，
   越靠前的段覆盖越多的子段（父段时长 ≈ 子段之和 + 自身开销）。
2. **AR 层与数据库往返是两个段**：`Ruby/ActiveRecord/...` 与 `Datastore/statement/...` 分开计，
   所以「Ruby 侧 AR 开销」和「网络 + MySQL」可以分别看。
3. **`Datastore/statement/MySQL/<Model>/<op>` 里的 `<op>` 是 AR 方法**：`find`、`pluck`、`update`、
   查不出具体方法时退化成 `other`。这等于给了你一份「这个应用实际用到哪些 AR 方法」的普查表。
4. **Redis 缓存也是 datastore**：`Datastore/operation/Redis/get`、`/mget` 与 MySQL 同级出现，
   这提醒你 `databaseCallCount` 统计的是**所有 datastore 调用**，不是纯 SQL。

## 四、六个实测发现

### 4.1 先说结论：DB 真不是瓶颈，但比例背后有信息

30 分钟窗口的实测：

| 指标 | 值 |
| --- | --- |
| 请求量 | 194,565（约 108 rps） |
| 平均 / P95 耗时 | 375 ms / 367 ms |
| Apdex（t = 0.5s） | 0.98 |
| 平均 DB 时间 / 请求 | **24.6 ms（占 6.6%）** |
| 平均 datastore 调用 / 请求 | 10.9 |
| 错误 | 2 条（`NameError`） |

按 span 时长归类的占比（同一窗口，只看**比例**）：

| 层 | 时长总和 | 相对量级 |
| --- | --- | --- |
| Ruby（应用代码 + AR + 缓存封装） | 36.0 s | 1 |
| External（外部 HTTP） | 16.8 s | 0.47 |
| View（模板渲染） | 1.20 s | 0.03 |
| **MySQL** | **0.56 s** | **0.016** |
| Redis | 0.14 s | 0.004 |

于是第一句该说出口的话不是「DB 没问题」，而是：**这个应用的时间主要花在 Ruby 和外部 HTTP 上，
MySQL 连 2% 都不到**。顺序定了：先看外部依赖超时与 N+1 造成的 Ruby 侧放大，
再谈索引——顺序反了，改了也看不出来。

顺带一个反直觉的数字：一个商家中心类的**外部 API** 在 30 分钟里被调用了 **58,675 次**，
是 MySQL 语句数（17.2 万）的三分之一量级，却拿走了 16.8 秒的 span 时长。
外部依赖的调用频率和耗时，和数据库是同一个数量级的对手。

### 4.2 N+1 是可以量化的：看 `databaseCallCount`

不用看 trace，`Transaction` 事件里就有 `databaseCallCount`。按它排序，污染的接口立刻现形：

| 接口 / 任务 | 次数 | p50 | p90 | max |
| --- | --- | --- | --- | --- |
| 后台批量删除接口 | 43 | **758** | 840 | **875** |
| 结算确认接口（自研） | 36 | 220 | 269 | 290 |
| `api/v2/storefront/cart/add_item` | 187 | 102 | 116 | **247** |
| `Searchkick::ProcessBatchJob` | 49 | 111 | 111 | 112 |
| 订阅续购建单任务（自研） | 1 | 497 | — | 497 |
| `spree/taxons/show`（均值） | 5,047 | 29.5 | — | — |

读数方式很重要：

- **p50 高**（758、102）说明请求**结构上**就在打这么多条 SQL，不是偶发；
- **p50 低而 max 高**（例如某接口 p50 2 条、max 247 条）说明是**数据规模相关**的爆炸，典型是循环里查关联；
- **同一接口次数分布窄**（758 / 840 / 875）几乎可以断定是「一个固定长度的循环」，改法是把循环里的查询批量前置。

对比一下「健康」的接口长什么样：`spree/products/show` 平均 11.2 次调用、23 ms DB，
占它 104 ms 总耗时的 22%——**DB 占比高不一定是问题，次数多才是**。

### 4.3 N+1 也有指纹：`db.statement` 直接指出代码

`Span` 事件带 `db.statement`（obfuscated 模式下字面量变成 `?`）。按指纹聚合，30 分钟窗口里：

```sql
SELECT spree_stock_items.* FROM spree_stock_items WHERE variant_id = ? ?   10,343 次
SELECT spree_prices.*      FROM spree_prices      WHERE variant_id = ? ?    9,788 次
SELECT spree_variants.*    FROM spree_variants    WHERE id = ? ?            6,916 次
SELECT spree_products.*    FROM spree_products    WHERE id = ? ?            8,140 次
```

四条语句、三万五千次往返，指向同一个模式：**在 variant 上循环，逐个取 price / stock_item**。
对应的 Rails 改法就是一次 `includes(:prices, :stock_items)`（或 `preload` + 手动分批），
而不是「加索引」——单条 2~3 ms 的查询不慢，**一万次就不一样了**。

这是 New Relic 相对日志最值钱的一点：它把 N+1 从「rescue 的时候才发现的体感」
变成了一句**可复制的 SQL 指纹**，拿去 grep 代码几乎必然命中。

### 4.4 谁在吃 MySQL 时间：按「总时长」而不是「平均」

`average(duration)` 会奖励那些跑得慢但很少发生的语句。改看 `sum(duration)`：

| 语句 | 次数 | 平均 | 总耗时 |
| --- | --- | --- | --- |
| `Spree::Variant/find` | 19,227 | 2.91 ms | 55.9 s |
| `Spree::Product/find` | 12,478 | 4.42 ms | 55.1 s |
| `Spree::Price/find` | 21,524 | 2.49 ms | 53.6 s |
| `Spree::StockItem/find` | 14,676 | 2.49 ms | 36.6 s |
| `Spree::Product/pluck` | 9,475 | 2.71 ms | 25.7 s |
| `Spree::Order/find` | 6,559 | 2.86 ms | 18.7 s |

一个很好的记忆点：**Variant / Price / StockItem 是「变体三件套」**，
它们总是同时出现在商品列表和详情里，一次 `includes` 能同时消掉三个。
而 `Product/pluck` 出现 9,475 次，是「只取 id 列表」的最优写法——
说明团队里已经有人在做查询瘦身，这个模式值得推广，而不是被 `SELECT *` 淹没。

### 4.5 后台任务是第二套数据库负载

Web 与 Sidekiq 在 NR 里是不同的 `transactionType`，所以可以分开归因：

| 任务 | 次数 | 平均耗时 | DB 时间 | 调用数 |
| --- | --- | --- | --- | --- |
| `Spree::ProductCacheWarmJob` | 6,089 | 22 ms | 8.6 ms | 4.7 |
| `ActiveStorage::PurgeJob` | 2,261 | 312 ms | **29.7 ms** | 6.0 |
| `Searchkick::ReindexV2Job` | 1,933 | 262 ms | **126 ms** | 10.2 |
| `ActionMailer::MailDeliveryJob` | 161 | 711 ms | 64 ms | **27.6** |

两个反直觉点：

1. **写路径的副本清理任务在打数据库**：`PurgeJob` 平均 6 条 SQL、29.7 ms DB，2,261 次/30 分钟。
   「删除附件」这种看起来纯 IO 的任务，在 ActiveRecord 里是一次 `find` + 若干 `delete`。
2. **发信任务的 DB 调用最多**（27.6 次/次执行）。邮件模板、收件人、模板变量、附件，
   每一项都是一次查询；这类任务的优化收益不在 MTA，而在 AR。

「数据库变慢了」这句话如果出自 DBA，很可能指的是**任务侧**，而不是用户请求侧。

### 4.6 读写分离看得见，趋势藏在 `TIMESERIES` 里

`Span` 上的 `peer.hostname` 把 MySQL 流量按实例拆开（本文用比例代替地址）：

| 实例角色 | 30 分钟 SQL span 数 | 占比 |
| --- | --- | --- |
| 主库 | 145,671 | 85 % |
| 只读实例 A | 15,092 | 9 % |
| 只读实例 B | 10,379 | 6 % |

如果应用配置了 `connected_to(role: :reading)`，这里就是它的**审计视图**：
只读占比突然掉到 0，说明副本连接池挂了或者 `role` 没生效——这类故障在日志里几乎不可见，
因为 SQL 照样成功，只是全部打到了主库。

再看 24 小时、2 小时一个桶（同一批查询，只换时间窗）：

| 时间桶 | 请求数 | 平均 DB 时间 | P95 响应 |
| --- | --- | --- | --- |
| T-24h | 1,955,418 | 28.1 ms | 0.49 s |
| T-20h | 1,815,853 | 26.7 ms | 0.49 s |
| T-12h | 943,821 | 34.5 ms | 0.58 s |
| T-8h | 1,099,139 | 40.9 ms | 0.92 s |
| T-6h | 1,246,448 | 42.6 ms | 1.44 s |
| T-4h | 1,186,878 | 46.5 ms | 1.44 s |

请求量在下降，DB 时间和 P95 在上升——**典型的「负载少了但变慢了」**，
要么是批量任务挤进同一个窗口，要么是某个查询的执行计划随数据增长变了。
这正是 30 分钟窗口看不见、必须靠 `TIMESERIES` 才能发现的那类问题。

## 五、NRQL 手册（可直接抄）

下面每条都在真实账号上跑通过，把 `appName` 换掉即可。

```sql
-- 1. 每个接口的 DB 占比：先判断「值不值得优化」
SELECT average(databaseDuration) * 1000 AS db_ms,
       average(duration) * 1000          AS dur_ms,
       average(databaseCallCount)        AS calls
FROM Transaction
WHERE appName = 'your-app' AND transactionType = 'Web'
FACET name SINCE 30 minutes ago LIMIT 20
```

```sql
-- 2. N+1 排行榜：按最大调用次数排序
SELECT percentile(databaseCallCount, 50, 90, 99) AS p,
       max(databaseCallCount) AS mx, count(*) AS n
FROM Transaction
WHERE appName = 'your-app'
FACET name SINCE 1 hour ago ORDER BY mx DESC LIMIT 15
```

```sql
-- 3. SQL 指纹：N+1 的物证（obfuscated 模式字面量为 ?）
SELECT count(*) AS calls,
       average(duration) * 1000 AS avg_ms,
       sum(duration) * 1000     AS total_ms
FROM Span
WHERE appName = 'your-app' AND name LIKE 'Datastore/statement/MySQL/%'
FACET db.statement SINCE 30 minutes ago LIMIT 20
```

```sql
-- 4. AR 方法普查：这个应用实际在用哪些 ActiveRecord 操作
SELECT count(*) FROM Span
WHERE appName = 'your-app' AND name LIKE 'Datastore/statement/MySQL/%'
FACET name SINCE 1 day ago LIMIT 50
```

```sql
-- 5. 读写分离审计：只读路由是否生效
SELECT count(*) FROM Span
WHERE appName = 'your-app' AND name LIKE 'Datastore/statement/MySQL/%'
FACET peer.hostname, db.instance SINCE 1 hour ago
```

```sql
-- 6. Web 与后台任务分开归因
SELECT average(databaseDuration) * 1000 AS db_ms,
       average(databaseCallCount) AS calls, count(*)
FROM Transaction
WHERE name LIKE 'OtherTransaction/ActiveJob::Sidekiq/%'
FACET name SINCE 1 hour ago LIMIT 30
```

```sql
-- 7. 趋势：把「现在慢」变成「什么时候开始慢」
SELECT average(databaseDuration) * 1000 AS db_ms,
       percentile(duration, 95) AS p95, count(*)
FROM Transaction
WHERE appName = 'your-app'
TIMESERIES 2 hours SINCE 24 hours ago
```

几个踩过的坑：

- **`histogram(databaseCallCount, …)` 基本没用**。次数是长尾分布，直方图会被少数极值拉平，
  `percentile` + `max` 的信息量高得多。
- **`CASES(WHERE …)` 可以替代多次查询**，一次拿到 MySQL / Redis / External / View 的分层占比。
- **`FACET` 的 `db.statement` 要截断**（`substr(db.statement, 0, 120)`），否则光栅栏就能刷屏。

## 六、这套埋点现在缺什么

实测里最刺眼的一个数字：**`SqlTrace` 事件 0 条**。也就是说慢 SQL 追踪没开，
而它恰好是最接近「数据库知识」的那一层——慢 SQL 追踪会带上语句样本和 **EXPLAIN 执行计划**，
让你不碰生产库就能看到 `type: ALL`、`rows: 900k`、`Using filesort`。

`newrelic.yml` 里对应的开关（按环境分别配）：

```yaml
transaction_tracer:
  enabled: true
  transaction_threshold: apdex_f   # 或者一个固定秒数
  record_sql: obfuscated           # 能接受字面量入平台时再换 raw
  stack_trace_threshold: 0.3
  explain_threshold: 0.2           # 超过 0.2s 触发 EXPLAIN

slow_sql:
  enabled: true
  max_samples: 10
  explain_threshold: 0.2

datastore_tracer:
  instance_reporting:     { enabled: true }
  database_name_reporting: { enabled: true }
```

另外两条容易忽略：

- **`span_events` 要开**（本文有 182 万条 span / 30 分钟，说明已经开了），否则第 3、5 条 NRQL 直接空表。
- **采样比要自己算**：`SELECT sum(databaseCallCount) FROM Transaction` 是**真实调用次数**
  （192 万），`SELECT count(*) FROM Span WHERE name LIKE 'Datastore/%'` 是**采样条数**（29.2 万），
  比值 ≈ 15%。**比例可信、绝对值不可信**，写进结论前必须换算。

## 七、边界：New Relic 不能替你回答的问题

| 想知道的 | NR 能给吗 | 该去哪儿看 |
| --- | --- | --- |
| 哪个查询慢、在哪个接口 | ✅ | APM trace + SQL 指纹 |
| 这条 SQL 是不是全表扫描 | ⚠️ 仅当 `SqlTrace` + EXPLAIN 开启 | `EXPLAIN ANALYZE`、慢日志 |
| 索引命中率、buffer pool 命中率 | ❌ | `performance_schema`、`pt-query-digest` |
| 行锁等待、`idle in transaction` | ⚠️ 间接（段时长 + 超时错误） | `SHOW ENGINE INNODB STATUS`、`information_schema.innodb_trx` |
| 罕见但致命的查询 | ❌ 采样会漏 | 慢日志（阈值调到 200ms） |
| 租户级差异（哪个商户触发了坏计划） | ❌ obfuscated 后字面量没了 | 慢日志的 `raw` 语句 |

一句话：**New Relic 给的是「应用眼里的数据库」，不是「数据库眼里的数据库」**。
它擅长回答「谁在打、打多少、多慢」，不擅长回答「引擎内部为什么慢」。两边的数据对着看，
才能把「某接口变慢」推到「某索引失效」。

## 八、把读数变成 Rails 知识：一个闭环

监控数字最好用的时候，是它逼你去读框架源码的那一刻。这里是一张可复用的对照表：

| NR 里的症状 | Rails / MySQL 侧的成因 | 改法与验收 |
| --- | --- | --- |
| `databaseCallCount` p50 高达 700+ | 循环里逐条查关联（N+1） | `includes` / `preload`；验收看 p50 掉到个位数 |
| p50 低、max 极高 | 数据规模相关的循环（分页/导出/定时任务） | `find_each` + 批量预取；验收看 max 收敛 |
| 单条 SQL 平均 > 50 ms | 索引缺失或统计信息过期 | `EXPLAIN` 看 `type`、`rows`；验收看 P95 而非均值 |
| 读写分离比例突然倾斜到主库 | `connected_to` 未生效 / 副本连接池耗尽 | 检查 `role` 与 pool 配置；验收看 `peer.hostname` 分布 |
| `databaseDuration` 上升但 QPS 下降 | 执行计划随数据量劣化、批量任务撞车 | 阈值化慢日志 + 调度错峰；验收看 `TIMESERIES` 拐点消失 |
| `ConnectionTimeoutError` | pool 大小与 Puma/Sidekiq 并发不匹配 | 对齐 pool 与线程数；验收看错误归零 |

使用顺序是固定的：

1. 按 `max(databaseCallCount)` 取一个接口；
2. 打开一条 trace，把段树抄下来；
3. 把每个 `Datastore/statement/MySQL/<Model>/<op>` 映射回代码（拿 SQL 指纹去 grep）；
4. 归类：N+1（次数）／计划问题（单条耗时）／池与锁（超时错误）；
5. 用 AR 的语言写出改法（`includes`、`find_each`、`insert_all`、加索引、收窄 `select`）；
6. 改完再跑一遍第 2 条 NRQL，**用 p50 的前后对比当回归测试**；
7. 对 Sidekiq 任务重复一遍——任务侧的数据库思维和请求侧不一样。

这套流程跑完五六轮，脑子里的映射就固化了：看到段名知道是哪一层，看到次数知道是哪类写法。
比起读十篇「ActiveRecord 性能优化」，不如认真读三条自己系统的 trace。

## 九、结论速记

- **首页只回答「DB 是不是瓶颈」**，答案是 6.6%——然后真正的工作才开始。
- **五层数据是同一请求的五个缩放级别**：占比 → 归属 → 调用栈 → 语句 → 原始事件。
- **N+1 有两个可测的量**：`databaseCallCount` 定位接口，`db.statement` 定位代码，缺一不可。
- **按总时长排序，不要按平均**：高频的低延迟查询才是 MySQL 时间的主要消费者。
- **`peer.hostname` 是读写分离的审计视图**，这类故障通常不会出现在错误日志里。
- **30 分钟窗口会骗人**，同一套查询换成 `TIMESERIES 24h` 才能看到「负载降了但变慢了」。
- **`SqlTrace` 为 0 是最大的缺口**：没有慢 SQL 追踪就没有 EXPLAIN，也就没有执行计划的直觉。
- **Span 是采样的（本例 ≈ 15%）**：比例可用，绝对值必须先换算。
- **NR 给的是应用眼里的数据库**，索引命中率、锁等待仍然要去 `performance_schema` 那边拿。

相关阅读：

- [90 天 478 个未解决异常：一份 Rails 电商的 Sentry 复盘](/posts/sentry-90d-retro/) — 同一套技术形态下，
  用错误数据做同样的「按根因重排」
- [生产环境错误图谱](/learning/prod-errors/) — 该专栏的方法论与脱敏约定
- [生产可观测性](/learning/observability/) — 本文所属的上级索引：错误视角与性能视角的分工、共同口径与采样声明
