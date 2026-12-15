---
title: 生产环境错误图谱
icon: fas fa-bug
blurb: 一个 Rails 电商单体 90 天留下 478 个未解决异常、34.5 万事件。按根因重排成 11 章：事件量≠影响面、release 缺失、重试放大、幂等、队列契约、第三方分级、PII、连接池、降级、前端形状。
order: 34
group: engineering
---

把 Sentry 里 90 天的错误按**根因**重新排过一遍，而不是按异常类型。

起因很朴素：打开项目看到 478 个未解决 issue、34.5 万事件、82 种异常类型，
却回答不了三个最基本的问题——**哪条最严重、它们是哪个版本引入的、哪些其实不是 bug**。
于是把这些事件按「根因 → 改法 → 验收方式」拆成 11 章。

技术形态是 **Rails 单体 + Spree + Sidekiq + Elasticsearch + Redis**；
文中只保留聚合数字与技术模式，不写公司、项目、商户号与任何用户数据。

## 导读

- [90 天 478 个未解决异常：一份 Rails 电商的 Sentry 复盘](/posts/sentry-90d-retro/) —
  三个爆炸点占 95% 事件量、456 个 level=error 里一半是业务拒绝、0/478 有 release 标签
- 性能侧的同源研究：[从一条 New Relic 链接读出 Rails 的数据库画像](/posts/newrelic-rails-db/) —
  同一技术形态下用 APM 数据回答「谁在打数据库、打多少、多慢」，与本专栏共用口径与脱敏约定
  （上级索引：[生产可观测性](/learning/observability/)）

## 分章笔记（仓库内）

源文件在站点仓库 [`prod-errors-notes/`](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/prod-errors-notes)：

1. [采样方法与边界](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/prod-errors-notes/00-method.md) — 90 天口径、组织级 vs 项目级接口（后者只收 24h/14d）、三个统计口径、脱敏约定，以及「事件量能说明什么、不能说明什么」
2. [事件量 ≠ 影响面](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/prod-errors-notes/01-volume.md) — 一条共享 partial 的隐式变量三天吃掉 61% 事件量（20.9 万）；`local_assigns.fetch`、presenter、多入口 200 断言、上报限流
3. [没有 release 的错误不可归因](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/prod-errors-notes/02-release.md) — 478/478 无版本标签；release=commit sha、前端 SDK、`sentry-cli` 三步、发布后新增错误闸门
4. [重试是放大器](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/prod-errors-notes/03-retry.md) — 一次授权失效两天放大成 90 万事件；按可恢复性分级、熔断器、批处理汇总上报、上报预算
5. [唯一索引不是防弹衣](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/prod-errors-notes/04-idempotency.md) — check-then-act 的 54.9k 次冲突 + 27.8k 次非空违约；`upsert(unique_by:)`、冲突当正常路径、对象消失要 return
6. [队列参数只传标量](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/prod-errors-notes/05-job-contract.md) — 一个 `Time` 让任务在入队时失败 4,205 次；参数只留标识、时间约定 epoch/ISO8601、重试路径也会序列化
7. [第三方 4xx 不是异常](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/prod-errors-notes/06-thirdparty.md) — 账号未激活 10.8k、Twilio 区域未开 4k、ES 502/只读块；三分类、错误码映射表、四个超时/重试旋钮
8. [异常消息是最容易泄漏 PII 的地方](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/prod-errors-notes/07-pii.md) — 订单号+邮箱+IP+地址拼进 message（3,969 次）；message 只放定位信息、业务拒绝降级、`before_send` scrub
9. [连接池与超时是一组数字](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/prod-errors-notes/08-pool-timeout.md) — `0/5 available` 与 10 秒读超时；pool 与并发对齐、语句超时、健康检查分层、慢查询出口
10. [没有降级就没有可用性](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/prod-errors-notes/09-degrade.md) — Redis OOM 5,070 次、ES 只读块 1,198 次；可降级依赖包一层、搜索退路、maxmemory 按用途分实例、索引补偿队列
11. [前端错误一半是后端的形状问题](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/prod-errors-notes/10-frontend.md) — HTML 被当 JSON 解析、Safari 缺 `Array#at`、脚本重复加载；JSON 错误契约、content-type 校验、browserslist 对齐
12. [十二条检查项](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/prod-errors-notes/11-checklist.md) — 每条都带验收方式；时间有限时只做三件：加 release、修分级、给 Redis/ES 加降级

## 结论速记

- 90 天里约 **90%** 的事件量来自**三个短事故**（3 天 / 13 天 / 2 天），其余 470 多个 issue 不到 10%
- 头部第一名不是最严重的 bug，而是**挂在高流量路径上最蠢的 bug**（共享 partial 少给一个变量）
- 456 个 issue 是 `error`，其中相当一部分是**业务拒绝**：账号未激活、手机号非法、风控拦截
- **0/478 有 release**，所以「哪个版本引入的」只能靠时间戳对部署记录
- 一次 401 通过重试放大成 90 万事件 —— 重试是队列默认的美德，也是监控默认的放大器
- 长尾几乎全是**依赖状态**：DB 连接、连接池耗尽、ES 只读块、Redis OOM、第三方 4xx
- 唯一索引保护了数据，但它自己就是异常源：并发写没有 upsert 时，`RecordNotUnique` 是正常行为
- 异常 message 会复制到日志、Sentry、告警、APM 四处：`raise "... #{user.email}"` 是一次隐私事故

## 方法与边界

- 数据来自 Sentry Web API：`/api/0/organizations/{org}/issues/` 支持 `statsPeriod=90d`，
  项目级接口只接受 `24h` / `14d`；分页靠响应头 `Link` 里的 `cursor`
- 只用聚合口径：issue 数、事件数、`firstSeen → lastSeen`、level、culprit 前缀（Web / Sidekiq / 浏览器）
- **不用**「影响用户数」：该项目 `userCount` 全为 0（用户上下文未上报）
- 没有 APM/transaction 数据，所以「慢」只能从超时异常反推，不能定量
- 不保留任何原始 issue 清单或导出文件，不写 shortId / PII / 内部 IP / 商户号

## 后续可扩展

release 接入后的「按版本看新增错误」、ES/Redis 的依赖健康看板、把 12 条检查项做成 CI 里的自动断言
（比如「所有 `*_async` 参数必须是标量」可以写成一条静态检查）、以及把错误预算接进发布流程。

性能侧的对应工作是[从一条 New Relic 链接读出 Rails 的数据库画像](/posts/newrelic-rails-db/)：
同一个 monolith 的 `Transaction` / `Span` 数据如何回答「哪个接口在打数据库、打多少、多慢」，
以及为什么「`0/478` 有 release」和「`SqlTrace = 0`」是同一类缺失——
**没有上下文的数据只能描述现象，不能归因**。
