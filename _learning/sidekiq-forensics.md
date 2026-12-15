---
title: 生产队列取证手册
icon: fas fa-crosshairs
blurb: 队列延迟、capsule 并发、连接池、日志字段来源——按「workload 意图 → 进程事实 → Redis 事实 → 日志事实 → 时间序列」五层读一个 Sidekiq Pod。附两个可直接跑的只读探针脚本、三条静默泄漏的识别法，以及队列延迟 SLO、扩缩、日志瘦身、死信与内存四组加固方案。
order: 36
group: engineering
---

线上"队列很慢"这类问题，难点不在修，在**读**：Kubernetes 说 Pod 健康、Sidekiq 说心跳正常、
监控说 CPU 只用了 20%，而用户的队列其实排了五个小时。三层信号互不覆盖，缺了第三层，
系统就是"全绿但很慢"。

这份手册是可复用的那部分：**看哪几层、每层的坑、以及怎么把它变成能告警的指标**。
案例复盘在 [队列延迟 5 小时，K8s 一条告警都没响](/posts/sidekiq-pod-forensics/)。
技术形态假设：Sidekiq 7.x 跑在 Kubernetes 上，Redis 是托管实例，队列用 ActiveJob 包装。

> 约定：探针**只读**（`INFO`/`TYPE`/`GET`/`LLEN`/`LINDEX`/`Z CARD`/`SMEMBERS`/`SSCAN`/`HGETALL`），
> 任何写操作都不在手册范围内。脚本在 `sidekiq-notes/forensics/`：
> [`queue_probe.rb`](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/sidekiq-notes/forensics/queue_probe.rb)、
> [`job_stats.py`](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/sidekiq-notes/forensics/job_stats.py)。

## 一、三层信号不能互替

| 层 | 谁在答 | 答的问题 | 什么时候会红 |
| --- | --- | --- | --- |
| K8s | liveness / readiness | 进程还在吗、能接流量吗 | 进程挂死、启动失败 |
| 队列存活探针 | `sidekiq_alive` 的心跳键 | worker 线程还在跳吗 | 心跳线程卡住，键过期 |
| Redis | `queue:*` 里的 `enqueued_at` | **一个 job 已经等了多久** | 只有你自己去问才红 |

第二层常被当成"队列健康"，它其实只证明"心跳线程没卡"。做过一次实验就知道：把并发调到 1、
灌一万个 job，探针全程 200，队列延迟一路涨到小时级。所以**worker 的 SLO 必须是队列延迟**，
CPU、重启次数、探针状态都不承担这个职责。

## 二、五层取证顺序

| 层 | 命令（都是只读） | 产出 |
| --- | --- | --- |
| 1. workload 意图 | `kubectl -n <ns> get deploy <name> -o yaml` | 并发、队列、资源、优雅退出窗口、探针口径 |
| 2. 进程事实 | `kubectl -n <ns> exec <pod> -- ps -eo pid,rss,nlwp,etime,args` | 真实线程数、RSS、以及被 exec 覆盖掉的 proctitle |
| 3. Redis 事实 | `queue_probe.rb` | 队列长度、最老等待、进程表（含 capsule 分解）、死信水位 |
| 4. 日志事实 | `job_stats.py` | 单 job 时长分位、排队延迟分位、吞吐、冗余入队 |
| 5. 时间序列 | `container/cpu/request_utilization`、`memory/used_bytes`、`restart_count` | 日形状、内存趋势、重建次数 |

先看第 1 层，是因为**很多"异常"其实是配置的意图**：并发被谁定的、探针检查的是什么、
`terminationGracePeriodSeconds` 够不够长（比 p99 短就会切在 job 中间，造成重复执行）。
先看第 2 层，是因为**进程比配置文件可靠**：yml 写着 3，进程可能显示 5（见下）。

## 三、读日志：三个字段，两种 logger

```
… jid=… INFO: Performing X (Job ID: …) from Sidekiq(q) enqueued at 2026-12-15T07:59:48.940Z with arguments: […]
… jid=… INFO: Performed  X (Job ID: …) from Sidekiq(q) in 5114.67ms
… jid=… elapsed=5.125 INFO: done
```

| 字段 | 生产者 | 用途 |
| --- | --- | --- |
| `enqueued_at` | ActiveJob `LogSubscriber` | **排队延迟** = `Performed` 时刻 − 它 |
| `in …ms` | ActiveJob `LogSubscriber` | 端到端时长（含中间件与回调） |
| `elapsed=` | Sidekiq `JobLogger` | 同一次执行，秒级，进 `Sidekiq::Context` |

三个坑：

1. **没有 `enqueued_at` 就没有排队延迟**。纯 Sidekiq worker（不继承 `ActiveJob::Base`）只有
   `start`/`elapsed`/`done`，得自己在中间件里读 `job["enqueued_at"]`。
2. **多线程日志是交错的**，必须按 `jid` 配对入队与完成行，不能按行顺序相减。
3. **`with arguments:` 后面那坨通常占日志体积的 9 成**（长描述文本），它既让日志按 10 MiB 快速轮转，
   也把有效信息淹掉。ActiveJob 有个现成开关能关掉它（见第六节 C），关掉不影响别的字段。

## 四、读 Redis：五种 key，一个方向

| key | 类型 | 读法 |
| --- | --- | --- |
| `queue:<name>` | list | 长度 = 积压；右端是最老的 job |
| `schedule` / `retry` / `dead` | zset | score = 到期时间；`dead` 有 10 000 条上限 |
| `processes` + `<identity>` | set + hash | 每个进程的 `info`（capsule 列表、并发）、`beat`、`busy` |
| `stat:processed` / `stat:failed` | string | 全实例累计计数，做吞吐率用它的导数 |
| `queues` | set | 所有出现过的队列名（会包含没人消费的历史名字） |

**方向**：client 用 `LPUSH` 入队，fetcher 用 `BRPOP` 从右侧取，所以**列表右端（`LINDEX -1`）是最老的**，
也正是下一个要被取走的。这就是 `Queue#latency` 只读一个元素就能代表"最坏等待"的原因
（`sidekiq/lib/sidekiq/api.rb:259-272`，入队侧 `sidekiq/lib/sidekiq/client.rb:284`）：

```ruby
# Calculates this queue's latency, the difference in seconds since the oldest
# job in the queue was enqueued.
def latency
  entry = Sidekiq.redis { |conn| conn.lindex(@rname, -1) }
  …
end
```

想回答"新来的 job 要排多久"，单次快照答不了：要么两次采样看 `oldest_age` 的增量，
要么用 `队列长度 ÷ 吞吐` 估。**别把 `latency` 读成"新 job 的预估等待"**。

三个只有 Redis 才看得见的静默泄漏：

| 泄漏 | 识别法 | 为什么静默 |
| --- | --- | --- |
| 队列名前后缀不一致 | `queues` 集合里出现 `google_product_taxonomy` 和 `prod_google_product_taxonomy` 两个名字，前者只涨不跌、最老等待以天计 | 生产者在写、消费者在听，谁都不报错 |
| 僵尸进程记录 | `processes` 里的 identity 有 `info` 为空、`beat` 过期，`busy` 读不到 | Pod 被扩缩容干掉时来不及清理，要等 TTL 或手工 `SREM` |
| 死信溢出 | `ZCARD dead` 顶到 10 000 | 超过上限的失败会被静默丢弃，只有水位能看出来 |

## 五、两个脚本

### `queue_probe.rb`：一次采样回答"现在要不要紧"

```bash
# 在有 REDIS_URL 的机器上
REDIS_URL=redis://… ruby sidekiq-notes/forensics/queue_probe.rb

# 或者借用 worker 进程里的 gem（只读，可以放心在生产跑）
kubectl -n <ns> exec -i <pod> -- bundle exec ruby - < sidekiq-notes/forensics/queue_probe.rb
```

输出形状（真实采样，已脱敏）：

```
== queues ==
  prod_product_importer   len=0
  google_product_taxonomy len=53   oldest_age=132879.6s  class=::Product::AssignGoogleCategoriesJob
== processes ==
  worker-<hash>-<id>:1:…  busy=0  concurrency=5  beat_ago=3.4s  capsules=2
      queues=prod_product_importer,sidekiq-alive-worker-<hash>-<id>
```

两个信号值得盯：`concurrency=5` 而 yml 写 3（多出来的是存活探针自己的 capsule），
以及 `queues=` 里那串带 `sidekiq-alive-` 前缀的名字——它就是"每个进程有两个并发池"的证据。

### `job_stats.py`：把一段日志变成分位表

```bash
kubectl -n <ns> logs <pod> --since=6h | sidekiq-notes/forensics/job_stats.py -
kubectl -n <ns> logs <pod> --since=6h | sidekiq-notes/forensics/job_stats.py - --enqueues
```

```
queue                      class                       n      p50      p90      p99       max  wait_p50  wait_p90
Sidekiq(prod_product_importer) ProductImporter::…      1706    4121ms   6423ms   10197ms    30378ms  19211.7s  19596.4s
下游入队：17778 次，其中冗余 9456 次（53.2%）
```

`--enqueues` 那一行是性价比最高的发现工具：**同一个 job 内对同一 class + 同一参数重复 `perform_later`**，
在页面详情、目录同步、搜索向量这类"顺手再推一次"的代码里很常见，白白放大下游 5 成负载。

## 六、四组加固方案

> 脚本是跑过的，下面四组是**方案草图**：代码片段来自生产里真实存在的中间件改写，但没有在生产验证过，
> 上线前按自己的 job 定义补测试。

### A. 队列延迟 SLO：先让它的导数可见

不改代码的版本：一个 CronJob 每 5 分钟跑一次探针，把 `oldest_age` 与 `len` 投递到指标系统
（Prometheus Pushgateway、或 Cloud Monitoring 的自定义指标 `redis.queue_oldest_age`），
告警直接建在这个 gauge 上。

改代码的版本更省事：在 server 中间件里把 `wait_ms`、`duration_ms` 打进一条 JSON 日志，
再用日志指标（log-based metric）取分位，不用引入新组件：

```ruby
# config/initializers/job_metrics.rb
class JobMetrics
  def call(worker, job, queue)
    t0   = Process.clock_gettime(Process::CLOCK_MONOTONIC)
    wait = job["enqueued_at"] ? (Time.now.to_f - job["enqueued_at"].to_f) * 1000 : nil
    state = "ok"
    begin
      yield
    rescue Exception
      state = "error"
      raise
    ensure
      Rails.logger.info(
        event: "job_metrics", queue: queue,
        class: job["wrapped"] || job["class"], state: state,
        wait_ms: wait&.round, duration_ms: ((Process.clock_gettime(Process::CLOCK_MONOTONIC) - t0) * 1000).round
      )
    end
  end
end

Sidekiq.configure_server { |c| c.server_middleware { |chain| chain.add JobMetrics } } if Sidekiq.server?
```

**验收**：日志里出现 `event=job_metrics`；日志指标在压测灌 1000 个 job 后 p90 `wait_ms` 随时间上升；
告警规则写成 `p90(wait_ms) > 600000 over 10m`，而不是 CPU 阈值。

### B. 扩缩：按队列长度，而不是按 CPU

CPU 是这类 worker 最差的触发器：满载时每 Pod 只有 0.3–0.7 核，而 limit 是 2 核，
"利用率 20%" 永远不会触发扩容，而队列已经在排长队。

```yaml
apiVersion: keda.sh/v1alpha1
kind: ScaledObject
metadata: { name: sidekiq-product-importer }
spec:
  scaleTargetRef: { name: sidekiq-product-importer }
  minReplicaCount: 2
  maxReplicaCount: 8
  pollingInterval: 30
  cooldownPeriod: 300
  triggers:
    - type: redis
      metadata:
        addressFromEnv: REDIS_ADDRESS          # 需要密码时配 TriggerAuthentication
        listName: queue:prod_product_importer
        listLength: "200"                      # ≈ 目标等待 × 每 Pod 吞吐
```

不支持 KEDA 时，退一步用按时间窗的 `CronJob` 改 `replicas`：这条路的坑是**窗口结束时的缩容会切在
正在跑的 job 上**，所以 `terminationGracePeriodSeconds` 必须大于 p99，并在 Pod 上配 `preStop`
发 `TSTP` 再等一段（Sidekiq 的 quiet 只停止取新 job，不会打断在跑的）。

**验收**：灌 3 000 个 job，观察副本数在 2–3 个 `pollingInterval` 内上升、`oldest_age` 开始下降；
缩容时 `SIGTERM` 之后日志里出现 `stopping` 而不是 `fail`。

### C. 日志瘦身：先关参数，再谈采集

ActiveJob 的参数 dump 有个官方开关，默认开着（`rails/activejob/lib/active_job/logging.rb:26`），
输出侧只在开关为真且参数非空时才拼 ` with arguments: …`（`rails/activejob/lib/active_job/log_subscriber.rb:204-211`）：

```ruby
# config/environments/production.rb
config.active_job.log_arguments = false

# 或者只对特定 job（对自己和子类生效）
class ProductImporter::ImportProductJob < ApplicationJob
  self.log_arguments = false
end
```

关掉之后日志里仍然有 `class`、`jid`、`queue`、`enqueued_at`、`in …ms`——**分位表一行都不缺**，
少的只是那几 KB 商品文本。配合第一节的 `job_metrics`，可观测性反而是净提升。

**验收**：单 job 日志行数从 6 行降到 2 行，日志体积下降一个数量级；`job_stats.py` 仍能算出完整分位表。

### D. 死信与内存：把静默变成可见

| 项 | 现状读数 | 动作 |
| --- | --- | --- |
| `dead` 上限 | 顶到 9 999（默认 10 000） | 提高上限或定期导出到对象存储，否则失败被静默丢弃 |
| 进程内存 | jemalloc 下 0.6→1.4 GiB 日间爬升、跨夜回落 | 开单 job 的 RSS/GC 增量日志（多数应用已有现成的 memlog 中间件），只在高增量时打 |
| 指标端口 | `PROM_METRICS_ENABLED=0` | 打开或在 `job_metrics` 里直方图化，至少让 p99 可查 |
| 僵尸进程 | `processes` 里有 `info` 为空的 identity | 上线时 `SREM` 清理，或等 `beat` 的 60 秒 TTL 过期 |

**验收**：`ZCARD dead` 不再贴着上限；压测后能看到"哪个 job 涨了 300 MB"，
而不是只知道"进程变大了"。

## 七、症状速查

| 症状 | 先看 | 常见结论 |
| --- | --- | --- |
| 队列涨、job 不跑 | `queues` 集合 + 各进程的 `queues=` | 队列名前后缀不一致，没有消费者 |
| 队列长度 0 但延迟高 | `processes` 的 `concurrency` 与副本数 | 副本被缩到 2、并发被 capsule 分走 |
| 单 job 慢、CPU 很低 | `job_stats.py` 的 p50/p99 + 下游入队次数 | I/O bound，且下游入队有大量冗余 |
| 内存单调涨但重启为 0 | RSS 曲线 + jemalloc 的页回收行为 | 分配器不还页，不是泄漏；要按"每 job 增量"看 |
| Pod 频繁重建 | events + `replicas` 变更 + 优雅退出窗口 | 定时扩缩把它切在 job 中间 |
| 副本健康但用户报慢 | Redis 的 `oldest_age` 曲线 | 只有队列延迟能看见，其他三层都是绿的 |

## 八、案例与延伸

- [队列延迟 5 小时，K8s 一条告警都没响](/posts/sidekiq-pod-forensics/) — 本次手册的完整案例：
  五层取证、三个反直觉的读法、53% 冗余入队与 5.3 小时排队的具体数字。
- [Sidekiq 从入门到精通](/learning/sidekiq/) — 机制层：三段架构、`BRPOP` 到 ack 的窗口、
  capsule 与 fetch、内存账与升级检查表。

<!-- source-index:begin -->

## 源码索引

对照版本：[`sidekiq/sidekiq@v7.3.10`](https://github.com/sidekiq/sidekiq/tree/v7.3.10) · [`rails/rails@v8.1.4`](https://github.com/rails/rails/tree/v8.1.4)（sidekiq 7.3.10 / rails 8.1.4）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 仓库 | 文件 | 位置 | 源码 |
| --- | --- | --- | --- |
| sidekiq/sidekiq | `lib/sidekiq/api.rb` | L259-L272 | [查看](https://github.com/sidekiq/sidekiq/blob/v7.3.10/lib/sidekiq/api.rb#L259-L272) |
| sidekiq/sidekiq | `lib/sidekiq/client.rb` | L284 | [查看](https://github.com/sidekiq/sidekiq/blob/v7.3.10/lib/sidekiq/client.rb#L284) |
| rails/rails | `activejob/lib/active_job/logging.rb` | L26 | [查看](https://github.com/rails/rails/blob/v8.1.4/activejob/lib/active_job/logging.rb#L26) |
| rails/rails | `activejob/lib/active_job/log_subscriber.rb` | L204-L211 | [查看](https://github.com/rails/rails/blob/v8.1.4/activejob/lib/active_job/log_subscriber.rb#L204-L211) |

<!-- source-index:end -->
