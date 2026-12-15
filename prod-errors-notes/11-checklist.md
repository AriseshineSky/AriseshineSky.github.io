# 11 · 十二条检查项

把前 [01](./01-volume.md)–[10](./10-frontend.md) 章收敛成一张表。每条都给出**验收方式**——
「做没做」不看文档，看能捞出来的证据。

## 一、可归因

**1. 每个运行时都上报 `release` 与 `environment`。**
验收：翻任意一条 issue，`firstRelease` 不为空；且 production / staging 不出现在同一个列表里。
（[02](./02-release.md)）

**2. `release` 是不可变标识（commit sha / build id），不是 `latest` 或分支名。**
验收：两个相邻版本在 Sentry 的 Releases 页面里是两个条目。

## 二、分级与噪声

**3. `error` 只留给「未知的、需要人介入的」；业务拒绝用 `warning`/`info` 并打 tag。**
验收：按 level 统计，`warning + info` 占比 ≥ 20%。
（本次数据里 478 个 issue 只有 22 个是 warning/info —— 说明分级形同虚设。见 [06](./06-thirdparty.md)）

**4. 外部调用的结果分三类：业务拒绝 / 限流 / 暂时故障，各有不同级别与重试策略。**
验收：能指着代码说出「401 会怎样、429 会怎样、502 会怎样」。

**5. 批处理任务汇总上报，一个任务一条事件（`fingerprint` 聚合）。**
验收：一个 job 在 Sentry 里最多一个 issue，不是「每个 item 一个」。
（[03](./03-retry.md)）

**6. 上报有预算：单 issue 每小时上限 + 高流量页采样。**
验收：人为制造 10 万次同类错误，Sentry 不会把配额吃光。

## 三、数据与队列

**7. 派生数据（embedding / 索引 / 物化缓存）一律 `upsert`，唯一索引冲突当正常路径。**
验收：并发跑两个同参数 job，不产生 `RecordNotUnique`；产生了也不上报 error。
（[04](./04-idempotency.md)）

**8. 队列参数只有标量（id / 数字 / ISO8601 字符串），时间有统一约定。**
验收：全仓 `*_async(` 的参数里没有 `Time`、`Symbol`、AR 对象；测试里有一条入队断言。
（[05](./05-job-contract.md)）

**9. 异常 message 里没有 PII，且 `before_send` 有 scrub。**
验收：全仓 `grep -n 'raise .*#{'`；在 Sentry 搜索框里搜一个真实邮箱，搜不到。
（[07](./07-pii.md)）

## 四、依赖与容量

**10. 并发度、连接池、超时三个数字对齐：`pool ≥ max(threads, sidekiq_concurrency)`，
语句超时 ≤ 5 秒，`checkout_timeout` ≈ 3 秒。**
验收：把这三个数字打印出来贴进 README，且与部署配置一致。
（[08](./08-pool-timeout.md)）

**11. 健康检查分层：liveness 不碰任何依赖；readiness 只做轻量 ping。**
验收：把 Redis 断掉，实例还是活的（只是新流量被摘），不是整个集群重启。

**12. 可降级依赖有 fallback + 指标：Redis 写失败不 500，搜索失败有退路。**
验收：把 `maxmemory-policy` 设成 noeviction 并写满，站点能否下单。
（[09](./09-degrade.md)）

## 如果只做三件事

时间有限时，按这个顺序：

1. **加 release**（一小时的活）—— 它让之后所有排查从「考古」变成「查询」；
2. **修分级**（一天）—— 让 error 重新等于「要起床」，值班才有意义；
3. **给 Redis/ES 加降级**（一周）—— 把「依赖抖动 = 站点 500」变成「功能受限」。

这三条对应的正是本次数据里最大的三类噪声：无法归因的 478 个 issue、
456 个 level=error 的业务拒绝、5,070 次 Redis OOM 与 2,700 次 ES 故障。

## 一句话

**错误监控的成熟度，不看接了多少 SDK，看三件事：**
每条错误能不能归到版本、是不是只有一个级别的响声、依赖挂掉时剩下什么。
