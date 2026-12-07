---
title: "RubyConf 2026 四讲：ERB 引擎、作业公平性、聚合查询与 I18n MessageFormat"
date: 2026-12-06 21:40:00 +0800
categories: [rubycentral, rubyconf]
tags: [rubycentral, rubyconf, rails, erb, activejob, postgres, i18n]
description: >-
  四场 RubyConf 2026 演讲各取一个能落地的结论：ERB 是编译成 Ruby 方法的代码生成器，
  作业公平性要在调度层解决，聚合查询要把计算移到 SQL 与聚合表，I18n 的日期/复数/性别
  变化应写进 MessageFormat 消息而不是应用代码。
---

> 本栏目第 6 篇 · 素材：[The Anatomy of an ERB Rendering Engine](https://www.youtube.com/watch?v=HrYfr_k2iAU)（Marco Roth）、[Fair by design: orchestrating background jobs in Ruby](https://www.youtube.com/watch?v=zAn6ISHFVIU)（Alexander Baygeldin）、[Powerful Data: Making Rails Apps Faster with Aggregation](https://www.youtube.com/watch?v=qvbQze4VqAM)（Neha Abraham）、[Stop Fighting Ruby I18n: Message Format Is All You Need](https://www.youtube.com/watch?v=fLkRbEkcFDw)（Chris Fung）。
>
> 专栏导航：[Ruby Central 精读](/learning/rubycentral/)。
>
> `[分:秒]` 是录像回看位置，不是逐字引用；字幕由语音识别生成，术语和姓名可能有误，含混处标“字幕此处不清晰”。

四讲分别落在 Rails 应用里四个可替换的部件：模板引擎、后台作业调度、SQL 聚合、I18n 后端。共同点是“Ruby 侧做了太多本可交给编译期、调度器或数据库的事”；下面只写机制、影响和动作。

<details markdown="1">
<summary>English</summary>

These are notes from four RubyConf 2026 talks, based on auto-generated captions. Timestamps mark where to rewind, not verbatim quotes; speech recognition can garble names and terms.

Each talk lands on a replaceable part of a Rails application: the template engine, the background job scheduler, SQL aggregation, and the I18n backend. Each asks a different layer to take over work the Ruby process is doing.

</details>

## 一、ERB 渲染引擎解剖（Marco Roth）

ERB 在 1999 年发布，到演讲时已经 27 年。Marco 的判断很直接：ERB 不是模板语言，而是 Ruby 代码生成器——模板进去，Ruby 源码出来，再 `eval` 这段源码，输出才是渲染结果。[2:08] 所以请求时没有模板解释器；编译只发生一次，之后每次 render 都在跑同一个普通 Ruby 方法。[7:00] 27 年里六个引擎换了 buffer 名、转义默认值和扩展机制，但 `scan → split → append → eval` 没变。[7:54]

第一阶段是**扫描**，只有一趟正则：匹配 `<%`、可选的 `=`/`-`/`#`/`%` 指示符、惰性捕获到 `%>`，再吃掉 trim 需要的尾随空白。匹配到的是动态片段，其余全是静态文本；ERB 不 tokenize，也不理解 HTML 嵌套，模板对它只是“不透明字符串”和“Ruby 片段”交替的序列。[4:27]

第二阶段是**生成**，产物大致如下（按演讲描述重写，不是逐字源码）：静态文本变成 frozen string literal 的 append，避免每次 render 重新分配；插值变成 `_erbout << expr.to_s`，先求值、再 `to_s`、再追加；最后 postamble 把 buffer 转成 String 返回。[5:54] [6:23] [6:42]

第三阶段是 **eval**：生成的 Ruby 源码交给 Ruby 自己执行。演讲没有展开 binding 和局部变量查找，只反复说“模板进、Ruby 源码出、eval、字符串出”；不要补不存在的细节。可确认的是编译产物按模板缓存：每个模板在每个进程第一次渲染时编译一次，之后复用。[16:09]

性能账：同一个 30 行 partial，ERB 编译约 21 微秒，Herb 约 424 微秒，后者贵约 20 倍，因为它做完整 parse、对每个 Ruby 片段跑 Prism、验证、visitor、代码生成。[16:58] [17:08] 一千个 view 合计约 21 毫秒，分摊到每个进程第一次渲染，不在 boot 时集中支付。[17:54] 运行时 render 20 万次，ERB 每次约 1.14 微秒，Herb 约 1.13 微秒，差异在误差内，因为生成的 Ruby 逐指令相同。[18:54]

Herb 是 Marco 自己从 parser 做起、为开发工具而写，引擎是副产物（字幕把 Herb 多处识别成 Verb/her，字幕此处不清晰）。[12:26]它的增量收益来自“敢假设”：ERB 不做假设，只能在运行时决定一切；Herb 先假设 HTML，得到语法树和诊断；再假设 Rails，看到 render graph，内联 partial、解析嵌套 partial；再假设 Action View，内置约 250 个 tag helper 的注册表，把参数全静态的 helper 调用折成字符串字面量。[20:36] [21:06] 对 helper 密集的模板，演讲给出的上限是 100 倍输出提速，代价是不能再 monkey patch `tag.input`。[22:24]

对 Rails 开发者的意义：ERB 的结构性短板不是“慢”，而是“看不见”。它无法验证 HTML，浏览器会静默修掉错误嵌套；也无法在编译期发现缺失的 `end`，这类错误要等第一次 render 才炸。[9:46] 诊断、格式化、linter、语言服务器都缺少结构可依，增量渲染最多只有 byte offset。[10:22] [11:30] 手写 ERB 时，性能陷阱通常不在 append，而在把编译期能决定的东西留到每次 render：helper 参数全静态，ERB 仍每次做方法分派、建 hash、转义属性；partial 嵌套再深也不会内联。[21:36]

Herb 目前还不是 Rails 默认引擎：演讲说它在 Ruby Kaigi 发布了 0.10，并“按现在的样子”有望在未来 Rails 版本成为 HTML ERB 的默认引擎。[27:54] [28:15] 现在能做的不是替换引擎，而是先用 `herb dev` 观察模板树和 diff，再决定哪些模板值得编译期优化。[25:25]

<details markdown="1">
<summary>English</summary>

ERB shipped in 1999 and was 27 years old at the talk. Marco's thesis: ERB is not a template language but a Ruby code generator. A template goes in, Ruby source comes out, that source is evaluated, and the result is the rendered string.[2:08] There is no template interpreter at request time; compilation happens once, and every later render runs the same ordinary Ruby method.[7:00]

**Scan** is one regex pass: match `<%`, an optional `=`/`-`/`#`/`%`, lazily capture to `%>`, and eat trailing whitespace for trim modes. Matches are dynamic; the rest is static. ERB does not tokenize or understand HTML nesting; a template is an alternating sequence of opaque strings and Ruby snippets.[4:27]

**Generate** allocates `_erbout`, appends static text as frozen string literals, turns interpolation into `_erbout << expr.to_s`, and returns the buffer via a postamble.[5:54] [6:23] [6:42]

**Eval** runs that source in Ruby. The talk does not describe the exact binding or local-variable lookup, only "template in, Ruby source out, eval, string out"; do not invent details. Compiled output is cached per template and compiled once per process on first render.[16:09]

Compile cost for the same 30-line partial: about 21 microseconds for ERB and 424 for Herb, roughly 20x, because Herb parses fully, runs Prism on every Ruby snippet, validates, visits, and generates code.[16:58] [17:08] A thousand views cost about 21 milliseconds total, spread across first renders, not paid at boot.[17:54] At runtime, 200,000 renders cost about 1.14 microseconds each with ERB and 1.13 with Herb, within noise because the generated Ruby is instruction-for-instruction identical.[18:54]

Herb, which Marco built starting from a parser for developer tooling, with the engine as a side effect, gets its upside from assumptions (the captions render Herb as Verb/her in several places; captions unclear here). ERB assumes nothing, so everything is decided at runtime. Herb assumes HTML first, buying a syntax tree and diagnostics; then Rails, exposing the render graph, partial inlining, and nested-partial resolution; then Action View, with a registry of about 250 tag helpers that folds fully static helper calls into a string literal.[20:36] [21:06] For helper-heavy templates the cited ceiling is 100x faster output, at the cost of no longer being able to monkey-patch helpers such as `tag.input`.[22:24]

For Rails developers, ERB's limitation is not speed but blindness. It cannot validate HTML, so browsers silently repair bad nesting; it cannot catch a missing `end` until the first render.[9:46] Diagnostics, formatters, linters, and language servers lack structure, and incremental rendering gets only a byte offset.[10:22] The performance trap is leaving compile-time decisions until every render: a helper with static arguments still does dispatch, hash construction, and escaping each time, and deep partials are never inlined.[21:36]

Herb is not the Rails default yet: 0.10 shipped at Ruby Kaigi, and as things look now it is on track to become the default engine for HTML ERB in a future Rails version.[27:54] [28:15] Today you can observe template trees and diffs with tools such as `herb dev`, then decide what is worth optimizing.[25:25]

</details>

## 二、后台作业的公平性（Alexander Baygeldin）

演讲用披萨店开场：所有订单进一个队列，厨师按 FIFO 取。某个大客户一次下几百个订单，后面只买一片的顾客就要等几个小时。总处理时间没变，变的是小客户的延迟。[2:37] [3:08] 只要同时满足 FIFO、偶发高延迟、存在更“贪心”的用户，就可能出现这种饥饿。[5:32] 直觉解法是每客户一条队列、随机拉取，但队列数量会随租户数动态增长，通用处理器不是为此设计的。

具体到 Ruby 生态：Sidekiq 开源版每次取 job 只发一个 Redis 请求，从“第一个非空队列”取，全空就阻塞；租户上万时把队列全塞进一个请求不现实。[7:43] Sidekiq Pro 为可靠取 job 引入 in-progress 队列，改成每租户一个请求，全空时反复轮询所有队列，等于拿 Redis 打靶，也不允许动态改队列。[8:30] SolidQueue 支持动态队列：带 prefix，每次取 job 先查数据库拿活跃队列列表，再逐个请求；但不支持加权队列，返回顺序决定优先级。[9:41] GoodJob 用 advisory lock 避免锁竞争，但既无加权队列也无动态队列。[10:36] 通用处理器优先性能和简单，多租户开销不划算；演讲选择“不重写处理器，在现有基础设施上加一层”。[11:00]

四种设计：**shuffle sharding** 把租户分到多个 shard，worker 不只订自己的 shard，有余力时帮别的；大租户最多堵同 shard 的人，演讲用三个 shard 举例说概率约为 1/3，shuffle 通过重叠订阅改善利用率，但没有消除碰撞（字幕此处不清晰：一处说仍是 1/3，一处说按 shard 数降低）。[12:58] [14:50]

**interruptible iteration** 把一批订单看成一个可中断的大 job，用 cursor 记录进度，处理一片就放回队尾；适合天然成批的负载，但一个租户能同时塞很多批时仍会变差。[15:32]

**throttling** 每租户一个 leaky bucket，桶满说明滥用，溢出订单进慢队列，快/慢按 80/20 加权；能让每个人先做一点再惩罚，但突发负载会过度惩罚，且依赖加权队列。[17:19]

**中心调度器**把订单记到“经理的账本”，经理大部分时间睡觉，发现主队列快空就推一批进去；worker 仍只见一条主队列，公平性由单点 arbiter 负责，代价是它可能成为瓶颈。[20:29] [22:24] 建议先上最后一种，规模不够再按负载形状选专用方案。[25:02]

ActiveJob/Sidekiq 侧的最小落地是“可观测的 shard 路由”，先不要写调度器：

```ruby
# app/jobs/tenant_report_job.rb
class TenantReportJob < ApplicationJob
  queue_as do
    tenant_id = arguments.first
    "shard_#{tenant_id % 8}"
  end

  def perform(tenant_id)
    Tenant.find(tenant_id).build_report!
  end
end
```

`queue_as` 的块在 job 实例上执行，`arguments` 在入队和反序列化后都可用，同一租户会稳定落到同一个 shard。Sidekiq 侧用多个进程，每个进程用 `-q` 只订一部分 shard，不要把八个 shard 都塞给同一个进程。

这只是 shuffle sharding 的队列形状，没有动态权重和中心 arbiter；大租户仍堵整个 shard 时，再按演讲顺序加中心调度器或 leaky bucket。不要把所有 shard 塞回同一个进程，否则又退回单队列。[14:50]

<details markdown="1">
<summary>English</summary>

A pizza shop puts every order into one FIFO queue. One large customer submits hundreds of orders, and the customer buying one slice waits hours. Total processing time is unchanged; the small customer's latency is not.[2:37] [3:08] Starvation needs FIFO, occasional high latency, and greedier users.[5:32] The intuitive fix, one queue per customer with random pulls, does not fit general-purpose processors because the number of queues grows with tenants.

Sidekiq OSS fetches from the first non-empty queue with one Redis request, blocking if all are empty; tens of thousands of tenants do not fit in one request.[7:43] Sidekiq Pro adds in-progress queues and one request per tenant, polling every queue when empty, hammering Redis; it also forbids dynamic queues.[8:30] SolidQueue supports dynamic queues via a prefix, querying the database for active queues and then requesting each, but has no weighted queues; returned order decides priority.[9:41] GoodJob uses advisory locks but supports neither weighted nor dynamic queues.[10:36] General-purpose processors optimize for performance and simplicity, so the talk adds a layer instead of rewriting one.[11:00]

Four designs: **shuffle sharding** assigns tenants to shards and lets workers help other shards when idle; a large tenant blocks only its shard. The talk uses three shards and cites roughly 1/3, and overlapping subscriptions improve utilization without eliminating collisions (the captions conflict here: one passage says 1/3, another says it drops by the shard count).[12:58] [14:50]

**Interruptible iteration** treats a batch as one interruptible job with a cursor, processing a slice and requeueing; it fits natural batches but degrades when one tenant enqueues many batches.[15:32]

**Throttling** uses a per-tenant leaky bucket, sending overflow to a slow queue with 80/20 weights; everyone gets some work before punishment, but bursts are over-punished and weighted queues are required.[17:19]

A **central scheduler** keeps orders in a manager's ledger, wakes when the main queue runs dry, and pushes more jobs; workers still see one queue, fairness lives in one arbiter, and that arbiter can become the bottleneck.[20:29] [22:24] Start with the last design, then specialize by workload shape.[25:02]

The minimal ActiveJob/Sidekiq landing is observable shard routing, not a scheduler:

```ruby
# app/jobs/tenant_report_job.rb
class TenantReportJob < ApplicationJob
  queue_as do
    tenant_id = arguments.first
    "shard_#{tenant_id % 8}"
  end

  def perform(tenant_id)
    Tenant.find(tenant_id).build_report!
  end
end
```

The `queue_as` block runs on the job instance, and `arguments` is available at enqueue time and after deserialization, so a tenant lands on one shard. On the Sidekiq side, run multiple processes, each using `-q` to subscribe to a subset of shards; do not give all eight shards to one process.

This is only the queue shape of shuffle sharding, with no dynamic weights or central arbiter. If a large tenant still blocks a shard, add the central scheduler or leaky bucket. Do not put every shard back into one process, or you are back to one queue.[14:50]

</details>

## 三、用聚合查询提速（Neha Abraham）

场景是做了 13 年数据、超过 40 亿美元营收的家装公司仪表盘。小数据集筛选很快，一旦看大趋势就慢到不可用；数据越多越慢。[1:34] 开销来自多表 join 产生的大量中间结果集，以及每次页面加载都重算。[2:17]

这里要区分两种“在 Ruby 里算”：N+1 是拿到一批记录后逐条再查关联，演讲没有展开；更常见的是 `Enumerable#group_by`——SQL 只执行 `SELECT` 把行拉回来，分组和求和都在 Ruby 里做，会实例化大量 Active Record 对象、占内存、触发 GC。[7:00] 把 `group_by` 换成 `group`，SQL 才真正出现 `GROUP BY` 和 `SUM`，数据库返回 hash，Ruby 不再持有整批对象。[7:42]

```ruby
# slow: group_by in Ruby
Lead.where(result: "sold")
    .group_by(&:territory_id)
    .transform_values { |leads| leads.sum(&:price) }

# fast: GROUP BY in SQL
Lead.where(result: "sold")
    .group(:territory_id)
    .sum(:price)
```

同样的写法可换成 `average(:price)`、`count` 等；`having` 把聚合后的过滤留在 SQL，例如 `.group(:territory_id).having("SUM(price) > ?", 5_000_000).average(:price)`。代价是返回 hash，不再是 model，也不能继续链式查询；聚合后还要 model 方法，说明这一步不该用 `group`。[9:25]

更大的杠杆是聚合表：把源表按业务问题预先汇总成一张宽表，按年/季/月，必要时周/日各留一列，仪表盘只读这一张表，不再 join。[3:01] 演讲的数字是同一条查询从 15 秒降到 100 毫秒以内，约 150 倍；开发、spec、QA、CI 都跟着变快。[4:27] 代价是占空间、灵活性下降、数据会旧，需要按天/小时刷新，或在回调里触发重聚合再 pub/sub 推给在线仪表盘。[4:56] [5:29]

查询含子查询、CTE、自定义 join 时，讲者会直接写 SQL：同样逻辑用 Rails `group` 仍要 1 分半，改 SQL 后 4 秒；退回 `group_by` 则超过 7 分钟。相对最初的 Rails 版本快 2143%，相对 `group_by` 约 1 万倍。[11:11] [12:14] 但裸 SQL 会跳过 validation、callback、hook，写错格式应用会崩；她只建议对“只服务仪表盘读取”的聚合表这么写，schema 要确定，SQL 版本要跟数据库版本一起维护，并且先写足 spec。[12:29] [16:49]

索引要建在 `GROUP BY` 的列上；组合索引对唯一组合最有用，列顺序决定能否命中：`(territory, product, day)` 能服务 `territory + product`，但服务不了只查 `product + day`。[13:51] 用 `EXPLAIN` 看计划，但要在和生产同量级的数据上跑；小数据集上数据库可能直接不选索引，结论会骗人。[14:55] 演讲的实例：删掉一个没在用的索引、加两个组合索引，一个原本 4 小时多的夜间 job 降到 1 小时以内，没有改一行代码；反过来索引太多会拖慢写入。[15:44] [16:14]

演讲没有覆盖窗口函数；物化视图在问答里被问到，讲者的回答是“I don't know what that is”，所以这里不把它们写成演讲结论。[23:00]

<details markdown="1">
<summary>English</summary>

The setting is a home-remodeling dashboard with 13 years of data and over $4 billion in revenue. Small filters are fast; broad trends become unusable as data grows.[1:34] The cost comes from large intermediate join results and re-running the same calculations on every page load.[2:17]

Distinguish two kinds of Ruby-side calculation. N+1 fetches a batch and queries the association per row; the talk does not cover it. More common here is `Enumerable#group_by`: SQL runs only `SELECT`, then grouping and summing happen in Ruby, instantiating many Active Record objects and triggering GC.[7:00] Replacing `group_by` with `group` makes SQL emit `GROUP BY` and `SUM`, returning a hash instead of holding the batch.[7:42]

```ruby
# slow: group_by in Ruby
Lead.where(result: "sold")
    .group_by(&:territory_id)
    .transform_values { |leads| leads.sum(&:price) }

# fast: GROUP BY in SQL
Lead.where(result: "sold")
    .group(:territory_id)
    .sum(:price)
```

The same shape works with `average(:price)`, `count`, and similar aggregates; `having` keeps the post-aggregation filter in SQL, for example `.group(:territory_id).having("SUM(price) > ?", 5_000_000).average(:price)`. The cost is a hash instead of models and no further chaining; if you need model methods, `group` is the wrong step.[9:25]

The bigger lever is an aggregate table: pre-summarize source tables into one wide table shaped by the business question, with year/quarter/month/week/day columns, and read only that table.[3:01] The cited result is 15 seconds to under 100 milliseconds, about 150x, with development, specs, QA, and CI also faster.[4:27] The costs are space, less flexibility, and stale data; refresh daily/hourly, or re-aggregate from callbacks and push to a live dashboard via pub/sub.[4:56] [5:29]

For subqueries, CTEs, and custom joins, the speaker writes SQL: the same logic takes 1.5 minutes with Rails `group`, 4 seconds in SQL, and over 7 minutes with `group_by`; that is 2,143% faster than the original Rails version and about 10,000x faster than `group_by`.[11:11] [12:14] Raw SQL skips validations, callbacks, and hooks; a wrong format can crash the app. Use it only for aggregate tables whose single purpose is dashboard reads, with a sure schema, versioned SQL, and specs first.[12:29] [16:49]

Index the columns you group by; composite indexes are most useful for unique combinations, and column order determines use: `(territory, product, day)` serves `territory + product` but not `product + day` alone.[13:51] Use `EXPLAIN` on production-scale data; a small dataset may skip the index and mislead you.[14:55] One cited case drops one unused index and adds two composites, taking a nightly job from over 4 hours to under 1 hour with no code change; too many indexes slow writes.[15:44] [16:14]

The talk does not cover window functions. Materialized views came up in Q&A and the speaker said, "I don't know what that is", so they are not presented as conclusions.[23:00]

</details>

## 四、I18n 与 MessageFormat（Chris Fung）

Rails 自带的 i18n 只做“能工作的最简单的事”。常见写法是 `published: "Published %{date}"`，调用 `I18n.t("published", date: post.created_at)`；插值会对值调用 `to_s`，`Time#to_s` 输出机器时间，不是用户可读日期。[7:14] [8:20] 修法是把日期先用 `I18n.l` 本地化：`I18n.t("published", date: I18n.l(post.created_at, format: :medium))`。一个 `l` 决定页面是“April 12, 2026”还是冷冰冰的时间戳，讲者说一个字符就能改变整个 UX。[8:36]

更深的问题是日期格式、复数类别、性别变体这些语言差异必须由代码选择：默认后端把 `medium` 这类格式名硬编码在调用点，日语里 `medium` 和 `short` 可能没有区别，翻译者却仍被迫为每个 locale 提供 `medium`；爱尔兰语和英语的复数类别数量也不同，YAML 结构会随 locale 变化；消息之间的引用/嵌套演讲没有展开。[11:24] [13:19]

ICU MessageFormat 的插值最多三段：变量名、formatter、style。日期写成 `{date, date, medium}`，本地化由消息里的 formatter 完成，调用点不再需要 `l`；翻译者可以把 `medium` 改成 `short`。[10:42] 性别/称谓用 `select`，把分支放进消息，调用点不再有 `case`，例如 `{pronouns, select, he {He} she {She} other {They}}`；`other` 是兜底；没有性别代词的语言可以把所有分支折成 `other`，不需要改 Ruby。[17:06] [18:12]

复数用 `plural` formatter，`#` 是数字占位符；CLDR 决定每种语言需要哪些类别：

```yaml
en:
  cart:
    items: "{count, plural, one {# item} other {# items}}"
```

```ruby
I18n.t("cart.items", count: 3)
```

英语两类（one/other），法语两类但 0 归 one，日语只有 other，爱尔兰语五类（one/two/few/many/other）。默认后端要求把这些类别写成 YAML 子键，于是爱尔兰语和英语的结构不同，linter 和机器翻译工具都必须理解每种 locale 的复数规则；MessageFormat 把所有类别放进同一个字符串，所有 locale 的 YAML 结构一致，工具只遍历叶子节点即可。[20:10] [22:05] [24:45]

迁移：讲者的 gem 替换 i18n 的 simple backend，让 Rails 解析 ICU MessageFormat；同时提供 chain backend，继续读现有 YAML，所以 ActiveRecord、ActiveSupport、Kaminari 等自带翻译不用重写，日期/数字格式和 `rails-i18n` 的 locale 数据也能继续用。[3:00] 可以先装 gem、换 backend、保留 chain 读旧 YAML，新写或正在改的消息再用 formatter。代价在作者侧：消息从短字符串变成带 formatter 的表达式，翻译者和审校工具要懂 ICU 语法；演讲没有给出迁移工时或性能数字，字幕对 gem 名的发音也不清晰（“IN message format”/“ITN message format”，字幕此处不清晰），这里不猜具体拼写。[3:00]

<details markdown="1">
<summary>English</summary>

Rails' built-in i18n does "the simplest thing that could possibly work". A common pattern is `published: "Published %{date}"` with `I18n.t("published", date: post.created_at)`; interpolation calls `to_s`, so `Time#to_s` produces a machine timestamp, not a readable date.[7:14] [8:20] The fix is `I18n.t("published", date: I18n.l(post.created_at, format: :medium))`. One `l` decides whether the page says "April 12, 2026" or a cold timestamp; one character changes the whole UX.[8:36]

The deeper problem is that date formats, plural categories, and gender variants are selected by code. The default backend hard-codes names such as `medium` at the call site; in Japanese `medium` and `short` may be identical, yet every locale is forced to provide `medium`; Irish and English have different numbers of plural categories, so YAML structure changes per locale; message references and nesting are not covered.[11:24] [13:19]

ICU MessageFormat interpolations have up to three parts: variable, formatter, and style. A date is `{date, date, medium}`; localization happens inside the message, so the call site no longer needs `l`, and a translator can change `medium` to `short`.[10:42] Gender or pronouns use `select`, moving branches into the message and removing `case` from the call site, for example `{pronouns, select, he {He} she {She} other {They}}`; `other` is the fallback; a language without gendered pronouns can collapse every branch into `other` without changing Ruby.[17:06] [18:12]

Plurals use the `plural` formatter, with `#` as the number placeholder; CLDR decides which categories each language needs:

```yaml
en:
  cart:
    items: "{count, plural, one {# item} other {# items}}"
```

```ruby
I18n.t("cart.items", count: 3)
```

English has two categories (one/other), French has two but assigns zero to one, Japanese has only other, and Irish has five (one/two/few/many/other). The default backend requires these categories as YAML subkeys, so Irish and English structures differ and linters and machine-translation tools must understand each locale's rules; MessageFormat keeps all categories in one string, so every locale has the same YAML structure and tools can walk leaf nodes.[20:10] [22:05] [24:45]

Migration: the speaker's gem replaces i18n's simple backend so Rails parses ICU MessageFormat, and a chain backend keeps reading existing YAML, so translations from Active Record, ActiveSupport, Kaminari, and similar gems do not need rewriting; date/number formats and `rails-i18n` locale data keep working.[3:00] Install the gem, switch the backend, keep the chain backend for old YAML, and use formatters in new or edited messages. The cost is authoring: messages become formatter expressions, and translators and review tools need ICU syntax. The talk gives no migration effort or performance numbers, and the captions render the gem name inconsistently ("IN message format"/"ITN message format"), so no exact spelling is asserted.[3:00]

</details>

## 五、四讲的共同点

四场演讲都在做同一件事：把逻辑挪到掌握信息的层。ERB 把“这是什么结构”留给正则，所以只能在运行时 append；Herb 把结构解析提前到编译期。作业公平性把“谁先被服务”留给 FIFO，所以大租户可以堵住所有人；中心调度器把决定权收到一个 arbiter。聚合把“怎么算”留给 Ruby，所以要拉回中间结果；`GROUP BY` 和聚合表把计算放到数据库。I18n 把“日期怎么显示、复数用哪种”留给调用点，所以每个 locale 都要改代码；MessageFormat 把变化放回消息。约束不是“加机器”，而是换层。

<details markdown="1">
<summary>English</summary>

All four talks move logic to the layer that holds the information. ERB leaves "what structure is this?" to a regex, so it can only append at runtime; Herb parses structure at compile time. Job fairness leaves "who gets served first?" to FIFO, so a large tenant blocks everyone; a central scheduler moves that decision into one arbiter. Aggregation leaves "how to compute?" to Ruby, so intermediate rows come back; `GROUP BY` and aggregate tables move it into the database. I18n leaves "how to show a date, which plural form?" to the call site, so every locale needs code changes; MessageFormat puts that variation back into the message. The constraint is not more machines; it is a different layer.

</details>

## 六、要做什么

| 场景 | 动作 | 观察指标 |
| --- | --- | --- |
| ERB 首渲染慢、helper 密集的 partial | 用 Herb 编译一次并检查生成的 Ruby；把静态 helper 调用留给编译期 | 每模板编译微秒数、每 render 微秒数、首渲染延迟 |
| 多租户作业被一个大租户堵住 | 先上中心 scheduler/ledger；再按负载选 shuffle sharding、interruptible iteration 或 leaky bucket | 各租户 p95 排队时延、队列深度、Redis 请求数、worker 利用率 |
| 仪表盘 join 多、Ruby 里 `group_by` 慢 | 建聚合表/模型；把 `group_by` 换成 `group`；按查询建组合索引 | 查询 p95、`EXPLAIN` 是否走索引、刷新延迟、表大小 |
| 翻译里 `%{}` 插值、复数/性别分支散在代码 | 换 MessageFormat 后端；把 date/select/plural 放进消息；保留 chain backend | 缺失 key 数、各 locale YAML 结构一致性、切换 locale 的回归 |

<details markdown="1">
<summary>English</summary>

| Case | Action | Watch |
| --- | --- | --- |
| Slow first render, helper-heavy partials | Compile once with Herb and inspect the generated Ruby; leave static helper calls to compile time | Microseconds per template compile, per render, first-render latency |
| One large tenant blocks multi-tenant jobs | Add a central scheduler/ledger first; then pick shuffle sharding, interruptible iteration, or a leaky bucket for the observed load | Per-tenant p95 queue delay, queue depth, Redis calls, worker utilisation |
| Dashboards with many joins, slow Ruby-side `group_by` | Build an aggregate table/model; move `group_by` into `group`; add composite indexes per query | Query p95, whether `EXPLAIN` uses the index, refresh lag, table size |
| `%{}` interpolation and plural/gender branches scattered in code | Switch to a MessageFormat backend; move date/select/plural into the message; keep the chain backend | Missing keys, YAML structure consistency per locale, locale-switch regressions |

</details>

## 参考

- [The Anatomy of an ERB Rendering Engine](https://www.youtube.com/watch?v=HrYfr_k2iAU)，Marco Roth，RubyConf 2026
- [Fair by design: orchestrating background jobs in Ruby](https://www.youtube.com/watch?v=zAn6ISHFVIU)，Alexander Baygeldin，RubyConf 2026
- [Powerful Data: Making Rails Apps Faster with Aggregation](https://www.youtube.com/watch?v=qvbQze4VqAM)，Neha Abraham，RubyConf 2026
- [Stop Fighting Ruby I18n: Message Format Is All You Need](https://www.youtube.com/watch?v=fLkRbEkcFDw)，Chris Fung，RubyConf 2026
- RubyConf 2026

四条录像的字幕均为自动语音识别，术语、姓名、gem 名和数字可能有识别错误；时间戳指向录像回看位置，不能当作逐字引用。

<details markdown="1">
<summary>English</summary>

- [The Anatomy of an ERB Rendering Engine](https://www.youtube.com/watch?v=HrYfr_k2iAU), Marco Roth, RubyConf 2026
- [Fair by design: orchestrating background jobs in Ruby](https://www.youtube.com/watch?v=zAn6ISHFVIU), Alexander Baygeldin, RubyConf 2026
- [Powerful Data: Making Rails Apps Faster with Aggregation](https://www.youtube.com/watch?v=qvbQze4VqAM), Neha Abraham, RubyConf 2026
- [Stop Fighting Ruby I18n: Message Format Is All You Need](https://www.youtube.com/watch?v=fLkRbEkcFDw), Chris Fung, RubyConf 2026
- RubyConf 2026

All four transcripts are auto-generated speech recognition; terms, names, gem names, and numbers may be wrong. Timestamps point to positions in the recordings and are not verbatim quotes.

</details>
