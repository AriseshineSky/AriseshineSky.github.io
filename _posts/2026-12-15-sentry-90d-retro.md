---
title: "90 天 478 个未解决异常：一份 Rails 电商的 Sentry 复盘"
date: 2026-12-15 07:00:00 -0600
categories: [engineering, observability]
tags: [sentry, rails, sidekiq, redis, elasticsearch, error-monitoring, postmortem]
description: >-
  Sentry 里 90 天留下 478 个未解决 issue、34.5 万事件、82 种异常类型，但回答不了「哪条最严重、哪个版本引入、哪些其实不是 bug」。
  这篇按根因重排：三个短事故占 95% 事件量、456 个 error 里一半是业务拒绝、0/478 有 release 标签，
  以及十条能直接抄的改法。
---

打开 Sentry 项目首页，第一眼是 478 个未解决 issue、34.5 万事件、82 种异常类型。
第二眼就会发现真正的问题不是「错误很多」，而是**这些错误回答不了任何决策问题**：

- 哪条最严重？（列表按事件量排，但事件量最大的那条只活了三天）
- 哪个版本引入的？（没有任何一条带 release）
- 哪些其实不是 bug？（一半是第三方告诉你「这个账号没开通这个功能」）

于是花了一天把 90 天的事件按**根因**重排了一遍。技术形态：Rails 单体 + Spree + Sidekiq +
Elasticsearch + Redis。下面只写聚合数字和技术模式，不写公司、项目与任何用户数据。

> 数据来源：Sentry Web API，`statsPeriod=90d`，口径 `is:unresolved`（主线）与 `is:resolved`（对照）。
> 细节与边界在专栏第一章 [采样方法与边界](/learning/prod-errors/)。

## 一、95% 的事件量来自三个短事故

| 事故 | 事件数 | 存活时间 | 根因 |
| --- | --- | --- | --- |
| 模板 partial 少一个变量 | 209,397 | 3 天（10-28 → 10-30） | 共享 PLP 工具栏依赖隐式局部变量，两个新入口没赋值 |
| 并发写没做幂等 | 82,727 | 13 天（10-22 → 11-03） | 「先查再插」在并发下必炸，唯一索引制造了 5.5 万次 `RecordNotUnique` |
| 授权失效 + 重试 | 907,629 | 2 天（09-16 → 09-17） | 401 被当成暂时性错误，两天重试出 90 万条事件 |

三个事故分属两个口径（未解决 34.5 万 + 已解决 98.2 万 = 132.7 万事件），
合计约 **120 万，占九成**；剩下 470 多个 issue 加起来不到一成。
这个形状决定了治理顺序：**先摁住头部，长尾交给采样**——而绝大多数团队的精力正好花反了。

## 二、第一名不是最严重的 bug，而是挂在高流量路径上最蠢的 bug

排第一的那条错误本身平淡得可笑：

```
ActionView::Template::Error: undefined local variable or method 'sort_options'
... Did you mean?  sort_link
```

一个被多个商品列表页入口共享的工具栏 partial，依赖一个隐式局部变量；
出问题的两个入口（店铺页、按国家筛选）在渲染前没有把它塞进视图上下文，
于是每个请求都 500，而 PLP 恰好是爬虫和访客最爱打的页面。

注意这条错误的「三件套」：**共享单元 + 隐式契约 + 高流量路径**。
三者同时成立，一个命名失误就能吃掉一半监控配额。

顺带一个细节：错误消息里的 `Did you mean? sort_link` 说明同一族 helper 里有
`sort_link` 和 `sort_options` 两个相似名字。命名不一致，是隐式契约的温床。

## 三、456 个 `error`，一半是「对方说不行」

按 level 统计：`error` 456 个，`info` 20 个，`warning` 2 个。

但翻内容就会发现，这些 `error` 里有大量是**业务状态**：

| 错误 | 事件数 | 真实含义 |
| --- | --- | --- |
| `merchant_id <…> is not an active GMC account` | 10,770 | 这个账号没开通广告同步 |
| `Twilio 21408`（区域未开通） | 4,017 | 目标地区没开短信权限 |
| `OrderDisallowed ... Email: ... IP: ... Address: ...` | 3,969 | 风控拒绝了这笔订单 |

第一类是**配置问题**，第二类是**区域限制**，第三类是**正常的业务结果**。
它们全部被 `raise` 成 `error` 级异常，于是：

- 值班的人无法区分「现在必须起床」和「明天上班改个配置」；
- 这条异常把一个不该出场的字符串带进了 Sentry：**邮箱、IP、街道地址**（第 3.9 千次）。

最后一点单独说：自定义异常把用户数据拼进 message，是最常见的隐私泄漏路径。
这条消息会同时流向日志、Sentry、告警通知和 APM——一次泄漏，四处留痕，
而 Rails 的 `filter_parameters` 只管请求参数，管不到异常 message。

## 四、0/478 有 release：错误监控缺了坐标系

```
$ curl .../issues/?query=is:unresolved | jq '[.[] | select(.firstRelease == null)] | length'
478
```

没有 release 意味着丢掉三件事：

1. **归因**：只能拿 `firstSeen` 的时间戳回去翻部署记录；
2. **回归检测**：修好的错误在下个版本重新出现，Sentry 不会标 `regressed`，它只会安静地继续累加；
3. **发布闸门**：没法做「本版本新增错误数 > N 就回滚」，因为「本版本新增」这个集合不存在。

而这次的数据恰好证明错误是**跟着部署脉冲出现、跟着修复脉冲消失**的：
头部三个事故的窗口分别是 3 天、13 天、2 天，起止时间都卡在整点前后。
这种形态下，「按版本看错误」几乎是唯一有效的视角，而它恰好缺失。

## 五、长尾全是依赖状态，不是代码 bug

去掉三个头部事故，剩下的几百个 issue 分布得很均匀：

| 类别 | 典型异常 | 数量级 |
| --- | --- | --- |
| 数据库连接 | `AdapterTimeout`（`waited 10 seconds`）、`ConnectionTimeoutError`、`ConnectionPool::TimeoutError`（`0/5 available`） | 3,900+ |
| Redis | `OutOfMemoryError: OOM command not allowed when used memory > 'maxmemory'` | 5,070 |
| Elasticsearch | `BadGateway [502]`、`cluster_block_exception`（磁盘水位只读块） | 2,700 |
| 第三方 HTTP | `Faraday::TimeoutError`、`ConnectionFailed`、`SSLError`、`503` | 3,400+ |
| 队列契约 | `Job arguments ... must be native JSON types, but ... is a Time` | 4,205 |

这些不是「代码写错了」，是**容量与降级问题**：

- 连接池 `0/5 available` 这一句把配置直接报了出来：池子 5，而并发度不止 5；
- 读超时 10 秒意味着一条慢查询能把连接占用 10 秒——**慢查询在连接池上的成本是乘法**；
- Redis 用 `noeviction`，写满之后**写命令直接失败**，而缓存、限流计数、营销去重全挤在同一个实例里；
- ES 磁盘水位触发只读块，索引写入全挂，而商品保存并不需要当场写进索引。

## 六、重试是放大器

90 天里事件量最大的一条是：

```
Integration::ApiError: Unauthorized
907,629 次 · 09-16 → 09-17
```

两天，90 万。一个 token 过期 → 这一批同步任务全部失败 →
每个任务按退避策略反复重试 → 每次重试一条事件 → 占满配额 → **其他错误全都看不见**。

这就是「重试」的两面：它是队列的默认美德，也是错误监控的默认放大器。
分类很简单：401/403/404/422 不重试（再试一万次也不会成功），
429 按 `Retry-After` 退避，5xx/超时有限重试 + 熔断。

## 七、十条改法（能直接抄的部分）

1. **release = commit sha**，web / worker / 前端三处都报；CI 里 `releases new/set-commits/finalize`；
2. **分级**：`error` 只给「未知、需人介入」；业务拒绝用 `warning` 并打 tag，归宿是看板不是 Sentry；
3. **外部调用三分类**：业务拒绝 / 限流 / 暂时故障，配一张错误码映射表，未知码才叫醒人；
4. **重试按可恢复性**，加熔断器（一个账号坏了 → 后续任务快速失败）；
5. **批处理汇总上报**：`fingerprint` 聚成一个 issue，不要让每个 item 各占一条；
6. **派生数据用 `upsert(unique_by:)`**，唯一索引冲突当正常路径；源对象消失要 `return` 不要 `raise`；
7. **队列参数只传标量**（id、数字、ISO8601 字符串）——`Time` 会在入队那一刻炸，重试路径也会；
8. **异常 message 不放 PII**，加 `before_send` scrub；`send_default_pii = false`；
9. **三个数字对齐**：`pool ≥ max(threads, sidekiq_concurrency)`、语句超时 ≤ 5 秒、`checkout_timeout ≈ 3 秒`；
   健康检查分层：liveness 不碰依赖；
10. **可降级依赖包一层**：Redis 写失败不 500，搜索失败退到 DB 或降级页，ES 写入失败走补偿队列。

每条的完整版（含代码与验收方式）在专栏的 [十二条检查项](/learning/prod-errors/) 里。

## 八、一句话结论

**错误监控的成熟度不看接了多少 SDK，看三件事：**
每条错误能不能归到版本、是不是只有一个级别的响声、依赖挂掉时剩下什么。

这次的数据三条全不及格：0/478 有 release，456 个 error 里一半是业务拒绝，
Redis 写满直接变成 500。而这三件事的成本恰好都很低——一个 initializer、一次分级重构、
一层 `rescue`。它们不酷，但它们是「错误列表」能不能变成「决策依据」的分水岭。

---

专栏：[生产环境错误图谱](/learning/prod-errors/)——11 章，按根因排序，每条都带验收方式。
