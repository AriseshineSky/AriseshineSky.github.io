# 08 · 连接池与超时是一组数字：pool=5、读超时=10s

## 现象

未解决列表里最大的一类「依赖抖动」，全是数据库连接相关的：

| 异常 | issue 数 | 事件数 |
| --- | --- | --- |
| `ActiveRecord::AdapterTimeout`（`Mysql2::Error::TimeoutError`，`waited 10 seconds`） | 44 | 3,882 |
| `ActiveRecord::ConnectionTimeoutError`（等不到连接池） | 22 | — |
| `ConnectionPool::TimeoutError`（`Waited 5 sec, 0/5 available`） | 6 | 713 |
| `ActiveRecord::ConnectionNotEstablished`（`Can't connect to server on <ip>`） | 若干，且 `escalating` | 数百 |
| `ActiveRecord::Deadlocked` / `StatementInvalid`（`Query execution was interrupted`） | 21 | — |

`0/5 available` 这一句把配置直接报出来了：**连接池大小是 5**。
而 `waited 10 seconds` 说明单条查询的读超时是 10 秒。

## 根因：三个数字彼此不知道对方存在

这套系统里同时存在三个并发度：

- Puma 的 `max_threads`（每个 web 进程能同时处理多少请求）；
- Sidekiq 的 `concurrency`（每个 worker 进程同时跑多少 job）；
- ActiveRecord 的 `pool`（每个进程能同时持有多少条 DB 连接）。

**`pool` 必须 ≥ 该进程的最大并发**，否则超出部分会在 checkout 时排队，
排队超过 `checkout_timeout`（默认 5 秒）就抛 `ConnectionTimeoutError`。
`0/5 available` + `5 sec` 正是这条链路的原话。

第二个问题是 10 秒的读超时：一条 PLP 查询慢到 10 秒时，
它不只是「慢」，它还**占着一个连接 10 秒**。池子是 5，于是 5 个慢查询
就能让整个进程完全无法服务。**慢查询在连接池上的成本是乘法，不是加法。**

第三个问题来自栈里反复出现的健康检查代码：
健康检查自己也在查数据库、查 Redis。依赖一抖，健康检查先失败，
负载均衡把实例摘掉，剩下的实例压力更大——**健康检查成了故障扩散器**。

## 改法

**① pool 与并发度对齐，并写进一处。**

```yaml
# config/database.yml
production:
  pool: <%= ENV.fetch("DB_POOL") { [ENV.fetch("RAILS_MAX_THREADS", 5).to_i,
                                     ENV.fetch("SIDEKIQ_CONCURRENCY", 5).to_i].max + 2 } %>
```

`+2` 是给后台线程（健康检查、指标采集）留的余量。`RAILS_MAX_THREADS` 与
`SIDEKIQ_CONCURRENCY` 必须在部署配置里显式写出来，不能靠默认值。

**② 有读超时，还要有语句超时，且都往下压。**

```yaml
production:
  variables:
    statement_timeout: 5000          # MySQL: max_execution_time
    lock_timeout: 3000
  checkout_timeout: 3
```

原则：**超时要比「用户愿意等」短**。一个 10 秒还没返回的 PLP 请求，
用户早就走了，留着它只会继续占连接。5 秒的语句超时会让慢查询变成
`StatementInvalid`（一条可聚合的错误），而不是把池子堵死。

**③ 健康检查分层：liveness 不碰依赖，readiness 轻量地碰。**

```ruby
# 存活探针：只证明进程还能处理请求
get("/live") { head :ok }

# 就绪探针：只 ping 连接池里的一条连接，1 秒超时，失败也只影响「新流量」
get("/ready") do
  ActiveRecord::Base.connection_pool.with_connection do |c|
    c.execute("SELECT 1")
  end
  head :ok
rescue StandardError
  head :service_unavailable
end
```

关键是**不要把 readiness 做成「所有依赖都健康」**：Redis、ES、第三方 API 抖一下
就摘实例，是把自己的可用性绑在最脆弱的链路上。

**④ 慢查询要有出口，不能只在超时里出现。**

这个项目是纯 errors 项目，没有 APM，所以「哪里慢」只能从超时异常反推。
最小补法：给超过 1 秒的查询打一条结构化日志（`sql:`, `duration_ms:`, `controller:`），
按 `duration_ms` 排序就是一份穷人版慢查询报表。

## 检查项

- [ ] `pool` ≥ max(Puma threads, Sidekiq concurrency)，并显式配置（不靠默认 5）
- [ ] `checkout_timeout` 明显小于请求超时（3 秒量级）
- [ ] 语句超时存在且 ≤ 5 秒；超时异常能被聚合成一个 issue
- [ ] liveness 不查依赖；readiness 只做轻量 ping，且有独立短超时
- [ ] 是否有超过阈值的慢查询日志（即使是纯 errors 项目）
- [ ] 报表/导出类接口是否走独立连接池（不要和 C 端请求抢 5 条连接）

## 一句话

**并发度、连接池、超时是三个必须一起看的数字。**
任何一个是默认值，另外两个就会在事故里替你解释为什么池子是空的——
`0/5 available` 这句话，成本是一次完整的不可用。
