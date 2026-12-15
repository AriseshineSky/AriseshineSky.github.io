---
title: "队列延迟 5 小时，K8s 一条告警都没响：一次 Sidekiq Pod 取证"
date: 2026-12-15 08:10:00 -0600
categories: [engineering, sidekiq]
tags: [sidekiq, rails, activejob, gke, kubernetes, redis, performance, observability]
description: >-
  Sidekiq Web UI 只告诉你「现在有几个进程」，不告诉你「一个 job 在队列里等了多久」。这篇把一次生产取证拆成五层：
  workload 意图、进程事实、Redis 事实、日志事实、时间序列，并解释三个反直觉的读法——
  `[0 of 5 busy]` 里的 5 不是你的 concurrency、连接池大小和线程数无关、
  那行 `Performing … enqueued at` 其实是 ActiveJob 打的。
---

一个导入 worker 的 Deployment，2 个 Pod，探针全绿，K8s 指标一片平静：CPU 0.01 核，内存 0.7 GiB，
`restart_count` 七天为 0。而同一时刻，队列里的 job 平均等了 **5 小时 20 分**才被执行。

这不是"没监控"，是**监控口径错位**：Kubernetes 只保证"进程活着并且能说话"，
Sidekiq 的探针只保证"心跳键没过期"，两者都不包含"队列在排多长的队"。
排队时间是一个只有 Redis 知道、只有你主动去问才会说的数字。

下面按取证顺序分五层记录，附上三个读错就会被误导的细节，以及一份可以照抄的只读命令清单。
技术形态：Rails 8.1 单体 + ActiveJob + Sidekiq，跑在 GKE Autopilot 上，Redis 与 Cloud SQL 都是托管服务。
正文引用的实现以 `sidekiq 7.3.10`、`sidekiq_alive 2.5.0`、`rails 8.1.4`（activejob）为准。

> 只写聚合数字和机制，不写公司、项目、主机与任何业务数据。

## TL;DR

| 结论 | 证据 |
| --- | --- |
| 队列延迟 5.3 小时，所有告警沉默 | 尾部 job 的 `enqueued_at` 是 07:50–08:09 UTC，实际执行 13:10–13:30 |
| `[0 of 5 busy]` 里的 5 ≠ 配置的 concurrency | yml 写 3，实际 5 = 默认 capsule 3 + `sidekiq_alive` 自建 capsule 2 |
| 连接池大小与线程数无关 | 5 个 worker 线程，Rails cache store 却开了 20 个连接；Redis 侧 466 个 client、136 个阻塞中 |
| 那行 `Performing … enqueued at` 不是 Sidekiq 打的 | 来自 `ActiveJob::LogSubscriber`，Sidekiq 只打 `start` / `elapsed=` / `done` |
| 单个 job p50 4.0 s，其中 12% 是对象存储上传 | 每个 job 约 2 次上传，每次 220–330 ms |
| 53% 的下游入队是重复的 | 同一个 job 内对同一 class + 同一参数重复 `perform_later` |
| CPU limit 2 核是装饰品 | 满载时每 Pod 仅 0.36 核 —— 这是 I/O bound 而不是 CPU bound |

## 一、为什么要下到 Pod 里，而不是看 Sidekiq Web UI

Web UI 给的是**进程视角的瞬时快照**：进程数、忙碌数、队列长度。它答不了这几个问题：

- 每个 worker 进程真正的并发是多少？（Sidekiq 7 有 capsule，一个进程可以被拆成多个并发池）
- 队列延迟的时间序列是什么形状？（UI 只有"此刻"）
- 一个 Pod 挂掉后，它在 Redis 里的进程记录什么时候被清掉？
- 连接池 / 数据库池 / 线程数之间是否对得上？
- job 慢在数据库、对象存储，还是下游入队？

这些都得从容器内部和 Redis 里读。而且有个更现实的原因：**日志是唯一能还原"排队时间"的数据源**，
而 Sidekiq 的 Web UI 不保存历史。

## 二、五层取证顺序

| 层 | 看什么 | 回答什么问题 |
| --- | --- | --- |
| 1. workload 意图 | Deployment spec、`command`、env、镜像 tag → commit | 它被设计成跑多少并发？谁定的？ |
| 2. 进程事实 | `ps`、`/proc/<pid>/status`、cgroup `memory.max` | 实际起了几个线程、占多少内存、限额多少 |
| 3. Redis 事实 | 队列 `LLEN` + 最后一条的 `enqueued_at`、`processes` 集合、`retry`/`schedule`/`dead` | 队列延迟、有多少 worker、失败去哪了 |
| 4. 日志事实 | `Performing`/`Performed` 行、`elapsed=` | 单个 job 的时长分布与排队时间分布 |
| 5. 时间序列 | `container/cpu/request_utilization`、`memory/used_bytes`、`restart_count` | 七天里的形状：什么时候忙、有没有重启、内存是否单调涨 |

### 第 1 层：先确认"意图"，别急着看现象

Deployment 里有三处信息决定了后面所有解释：

```yaml
command: ["bundle", "exec", "sidekiq", "-C", "config/sidekiq-worker.yml"]
env:
  - name: SIDEKIQ_WORKER_CONCURRENCY   # 队列自己的并发
    value: '3'
  - name: DB_POOL                        # ActiveRecord 连接池
    value: '5'
envFrom:
  - configMapRef: { name: app-config }   # 里面还有 RAILS_MAX_THREADS=5
resources:
  requests: { cpu: '1', memory: 2Gi, ephemeral-storage: 5Gi }
  limits:   { cpu: '2', memory: 4Gi, ephemeral-storage: 5Gi }
terminationGracePeriodSeconds: 60
```

注意两点。第一，`env` 里的 `DB_POOL` **覆盖**了 configMap 里的同名键（显式 `env` 优先于 `envFrom`），
这种"两个来源同一个键"的地方最容易在下一次改动里悄悄变掉。
第二，探针打的是 `:7433/`，那是 `sidekiq_alive` 的 HTTP 端点，它检查的是"心跳键有没有过期"——
**一个 job 跑了 5 小时也永远不会让它变红**，只要心跳线程还在跳。

### 第 2 层：进程事实 —— 一个数字解开一个谜

```
$ ps -eo pid,rss,nlwp,etime,args --sort=-rss
  PID    RSS NLWP   ELAPSED COMMAND
    1 925892   14  2-20:20:34 sidekiq 7.3.10 app [0 of 5 busy]
   37 563052    4  2-20:20:18 /usr/local/bundle/bin/sidekiq -C config/sidekiq-worker.yml
$ cat /sys/fs/cgroup/memory.max     # 4294967296，与 limit 一致
```

14 个 OS 线程、RSS 约 0.9 GiB、限制 4 GiB。**两个进程**是同一份代码：`bundle exec` 的包装进程 +
被 exec 之后重设了 proctitle 的 Sidekiq 主进程，RSS 有大量共享页，加起来并不等于工作集。

真正的信息在方括号里：配置写的是 3，为什么显示 5？

## 三、坑一：`[0 of 5 busy]` 里的 5 是"全进程总并发"

Sidekiq 7 引入了 capsule：一个进程可以拆成多个"并发池 + 队列集合"，每个池有自己的并发和 Redis 连接池。

proctitle 里那个数字取的是 **总并发**，不是默认 capsule 的并发：

```ruby
proc { |me, data| "[#{Processor::WORK_STATE.size} of #{me.config.total_concurrency} busy]" }
```

出处 `sidekiq/lib/sidekiq/launcher.rb:19`。`total_concurrency` 是各 capsule 之和（`sidekiq/lib/sidekiq/config.rb:84-86`）：

```ruby
def total_concurrency
  capsules.each_value.sum(&:concurrency)
end
```

而第三个 capsule 是健康检查 gem 自己加的 —— 它插进一个独立池，专门消费自己的队列：

```ruby
if Helpers.sidekiq_7
  sq_config.capsule(CAPSULE_NAME) do |cap|
    cap.concurrency = config.concurrency
    cap.queues = [current_queue]
  end
```

出处 `sidekiq_alive/lib/sidekiq_alive.rb:22-24`。这个池的并发默认值是 **2**（`sidekiq_alive/lib/sidekiq_alive/config.rb:37`）：

```ruby
@concurrency = Integer(ENV.fetch("SIDEKIQ_ALIVE_CONCURRENCY", 2), exception: false) || 2
```

所以 3（业务队列）+ 2（健康检查队列）= 5，`weights` 里正好两个 capsule。
**结论：你以为的隔离是 3 个线程，实际每 Pod 有 5 个线程在跑；7 个 Pod 时是 35 个，不是 21 个。**
隔离 intent 没有失效，但"一个小固定并发"这个假设不成立——如果目标是压住数据库 CPU，
真实数字应该是 `配置值 + sidekiq_alive 的 2`。

顺带两个容易踩的默认值：

- `Sidekiq::Config::DEFAULTS` 里 `concurrency: 5`（`sidekiq/lib/sidekiq/config.rb:13-17`），所以"什么都不配"看起来也像配了 5。
- 没给 `-c` 也没在 yml 里配 concurrency 时，CLI 会拿 `RAILS_MAX_THREADS` 顶上（`sidekiq/lib/sidekiq/cli.rb:274-285`）：

```ruby
opts[:concurrency] = Integer(ENV["RAILS_MAX_THREADS"]) if opts[:concurrency].nil? && ENV["RAILS_MAX_THREADS"]
...
@config.default_capsule.tap do |cap|
  cap.queues = opts[:queues]
  cap.concurrency = opts[:concurrency] || @config[:concurrency]
end
```

也就是说 `RAILS_MAX_THREADS` 这个看起来只管 Puma 的变量，在 Sidekiq 进程里会变成 worker 并发。
线上排查时**先读进程，再读 yml**——两者的差异就是这类默认值造成的。

## 四、坑二：连接池大小 ≠ 线程数

Redis 侧看到的全景：`connected_clients 466`、`blocked_clients 136`（Sidekiq 7 的 BRPOP fetcher 在阻塞等待），
而业务线程总共只有几十个。多出来的连接来自几处各自独立的池：

| 池 | 大小 | 来源 |
| --- | --- | --- |
| 每个 capsule 的 Redis 连接池 | = 该 capsule 的并发 | `sidekiq/lib/sidekiq/capsule.rb:96-99` |
| ActiveRecord 池 | `DB_POOL`（5） | 显式 env |
| Rails cache store 连接池 | `SIDEKIQ_CONCURRENCY × 2` = 20 | 应用里的 `cache_pool_size` |

第三条是最反直觉的：应用用"进程线程数"算缓存池大小，而在 Sidekiq 进程里它把
`SIDEKIQ_CONCURRENCY`（那个给 web 侧用的 10）当成了线程数，于是 5 个真实 worker 线程配了 20 个缓存连接。
7 个 Pod 就是 140 个潜在连接——这是 `blocked_clients` 与内存占用的隐形来源。
**这类池大小永远要按"进程里真实有几个线程"来核，而不是按环境变量的字面意思。**

## 五、坑三：那行日志不是 Sidekiq 打的

日志里两种行长得像一家人，其实来自两套 logger：

```
... pid=1 tid=1c7gpd class=X jid=... INFO: Performing X (Job ID: ...) from Sidekiq(q) enqueued at 2026-12-15T07:59:48.940633054Z with arguments: {...}
... pid=1 tid=1c7gpd class=X jid=... INFO: Performed X (Job ID: ...) from Sidekiq(q) in 5114.67ms
... pid=1 tid=1c7gpd class=X jid=... elapsed=5.125 INFO: done
```

- `start` / `elapsed=` / `done`：Sidekiq 的 `JobLogger`（`sidekiq/lib/sidekiq/job_logger.rb:11-23`），`elapsed` 塞进
  `Sidekiq::Context` 后由日志格式化器输出。
- `Performing … enqueued at …` / `Performed … in … ms`：**ActiveJob 的 `LogSubscriber`**
  （`rails/activejob/lib/active_job/log_subscriber.rb:78-81`、`rails/activejob/lib/active_job/log_subscriber.rb:98-101`），
  只有走 `ActiveJob::Base` 的 job 才有，`enqueued_at` 是它从 job payload 里读出来的。

这行 `enqueued_at` 是整次取证里最有价值的字段：`执行时间 - enqueued_at = 排队延迟`。
Sidekiq 自己的 `Queue#latency` 算的也是同一件事（`sidekiq/lib/sidekiq/api.rb:259-272`）——只取列表**右端**那一条的
`enqueued_at`：

```ruby
def latency
  entry = Sidekiq.redis { |conn|
    conn.lindex(@rname, -1)
  }
  return 0 unless entry
  job = Sidekiq.load_json(entry)
  now = Time.now.to_f
  thence = job["enqueued_at"] || now
  now - thence
end
```

方向别弄反：client 用 `LPUSH` 入队（`sidekiq/lib/sidekiq/client.rb:284`），fetcher 用 `BRPOP` 从右侧取，
所以**右端（`-1`）是最老的，也正是下一个要被处理的那条**。`latency` 因此等于"最坏等待"，
天然就是 SLO 指标；而 `lindex(0)` 指向刚入队的那条，年龄永远是 0，没有意义。
想知道"新来的 job 要等多久"，得自己用 `队列长度 ÷ 吞吐` 估，或者两次采样看 `oldest_age` 的增量。

## 六、真实数字

单 job 时长（两个 Pod、约 45 分钟窗口、1706 个样本）：

| 指标 | Pod A (n=792) | Pod B (n=914) |
| --- | --- | --- |
| p50 | 4 014 ms | 4 217 ms |
| p90 | 6 432 ms | 6 388 ms |
| p99 | 13 308 ms | 9 860 ms |
| max | 30 378 ms | 14 552 ms |
| 吞吐 | 56–115 job/min | 56–115 job/min |
| 排队中位数 | 19 244 s | 19 179 s |

七个维度上都不算健康：

| 现象 | 数字 | 含义 |
| --- | --- | --- |
| 队列延迟 | 5.3 h | 批量导入的 job 当天下午才被处理 |
| 下游 fan-out | 每个 job 10–13 次入队 | 一次导入触发目录同步、搜索向量、两家广告平台上传等 |
| 重复入队 | **53.2%** 冗余 | 同一 job 内对同一 class + 同一参数重复 `perform_later` |
| 对象存储 | 每 job ~2 次上传，占时长 12% | 图片转存是最贵的同步步骤 |
| 失败 | 26 次/20 分钟 | 全是第三方图片 URL 404，被 rescue 吞掉 |
| 进程记录 | 1 条僵尸 | Pod 被扩缩容杀掉后 `processes` 集合里的残留 |
| 死信 | `dead` 已满 9 999 | 超过上限的失败 job 会被静默丢弃 |

还有一处只有 Redis 才能看见的脏数据：三个**没有前缀、也没有消费者**的队列里躺着 88 个 job
（`default` 6、`order_processing` 29、`google_product_taxonomy` 53），最老的那条已经等了 **36.9 小时**，
而且 `google_product_taxonomy` 在 20 分钟内从 51 涨到 53——**还有生产者在往没人消费的名字里写**。
队列改名、加前缀或拆 Deployment 时，旧队列不会自己消失，也不会有人报错，它们只会一直排队。

## 七、结论一：K8s 的绿，和队列的黄，是两套事实

七天的时间序列非常干净：空闲 0.01 核 / 0.7 GiB，每天有一个固定窗口升到 0.5–0.7 核（每 Pod），
`restart_count` 全程 0，内存随当天流量从 0.62 GiB 爬到 1.4 GiB（jemalloc 不急着还页），第二天又回落。
**没有任何一条曲线会让人怀疑"队列在排 5 小时的队"**，因为 CPU 用了不到限额的 20%。

于是能得出一个很实用的判断：**worker 的 SLO 不是 Pod 的 Ready，而是队列延迟**。
它需要三个探针之外的补充：

1. **排队延迟告警**：`p(90) of (now - head.enqueued_at)`，超过窗口就报，跟 CPU 无关。
2. **每队列吞吐**：`stat:processed` 的导数比 Pod 数量更能说明"扩缩容有没有起作用"。
3. **死信水位**：`dead` 满了意味着"失败被静默丢弃"，这不是容量问题而是数据问题。

## 八、结论二：I/O bound 的 worker，CPU limit 是装饰品

满载时每 Pod 只有 0.36 核，而 limit 是 2 核、request 是 1 核。也就是说：

- 这个 worker 永远撞不到 CPU 上限，**限流从来不是瓶颈**；
- 2 核 request 的真实作用只是"在 Autopilot 上买到这个规格的节点"；
- 真正决定吞吐的是**并发数 × 单 job 的 I/O 等待**，而单 job 里 4 秒的时间大头在数据库写入、
  对象存储上传和下游入队——全是可以并发化的等待。

所以"加 Pod"是有效但昂贵的手段（本次就是从 2 扩到 7 再缩回 2），更便宜的三个方向是：
去掉 53% 的重复入队、把图片转存挪到独立队列、给幂等 key 让重复导入直接短路。

## 九、这次取证暴露的数据缺口

| 缺口 | 后果 | 改法 |
| --- | --- | --- |
| 这批 worker 的 stdout/stderr 没有进 Cloud Logging（同 namespace 的其他 Pod 有） | 只有节点本地的 10 MiB 轮转文件，高峰期约 45 分钟就翻篇 | 结构化日志 + 确认采集链路；或至少给 job 时长/排队时间打点 |
| 内存中间件默认关闭 | 看不到单 job 的 RSS/GC 增量 | 打开它，或用 prometheus exporter 暴露直方图 |
| 没有 HPA | 2 → 7 → 2 是手工搬的 | 按队列长度做 KEDA/HPA，或按固定时间窗调度 |
| 日志里整段 job 参数（含商品长描述） | 单行 5–10 KB，既费采集费也淹没有效信息 | 只打参数摘要，正文落对象存储 |

## 十、可照抄的只读清单

这一节的命令与下面两个脚本已经收进 [生产队列取证手册](/learning/sidekiq-forensics/)
（含输出样例、症状速查表，以及把它变成告警的四组方案）。

```bash
# 1. 意图：谁把它配成这样的
kubectl -n <ns> get deploy <name> -o yaml
kubectl -n <ns> exec <pod> -- cat config/sidekiq-worker.yml
kubectl -n <ns> exec <pod> -- sh -c 'tr "\0" "\n" < /proc/1/environ | grep -E "SIDEKIQ|DB_POOL|RAILS_MAX_THREADS|REDIS"'

# 2. 进程事实：线程数、RSS、cgroup 限额
kubectl -n <ns> exec <pod> -- sh -c 'ps -eo pid,rss,nlwp,etime,args --sort=-rss | head'
kubectl -n <ns> exec <pod> -- sh -c 'grep Threads /proc/1/status; cat /sys/fs/cgroup/memory.max'

# 3. Redis 事实（只读：INFO / LLEN / LINDEX / SSCAN / HGETALL）
#    队列延迟 = now - queue:<name> 最后一条的 enqueued_at
#    进程表   = SMEMBERS processes + HGETALL <identity> 里的 concurrency/queues/beat

# 4. 日志事实：两套 logger 一起算
kubectl -n <ns> logs <pod> --tail=2000 \
  | grep -E "Performing|Performed|elapsed=" \
  | sed -E 's/.*Performing (\S+).*enqueued at (\S+) .*/\1 \2/'
```

解析时记住三个字段的来源，算错就会把"排队"记成"执行"：

| 字段 | 来源 | 用途 |
| --- | --- | --- |
| `enqueued_at` | ActiveJob `LogSubscriber` | 排队延迟 = 执行时刻 − 它 |
| `in …ms` | ActiveJob `LogSubscriber` | 端到端 job 时长（含中间件） |
| `elapsed=` | Sidekiq `JobLogger` | 同一次执行，但精度到毫秒且进 JSON 上下文 |

## 写在最后

这次排查最有用的一句话是：**Kubernetes 的探针回答"进程还在不在"，Sidekiq 的探针回答"心跳还在不在"，
只有 Redis 里的 `enqueued_at` 回答"用户还在等多久"。** 三者不是替代关系，缺了第三个，
系统就会呈现出"全绿但很慢"的样子——而那种样子最难让人下决心去修。

<!-- source-index:begin -->

## 源码索引

对照版本：[`sidekiq/sidekiq@v7.3.10`](https://github.com/sidekiq/sidekiq/tree/v7.3.10) · [`arturictus/sidekiq_alive@v2.5.0`](https://github.com/arturictus/sidekiq_alive/tree/v2.5.0) · [`rails/rails@v8.1.4`](https://github.com/rails/rails/tree/v8.1.4)（sidekiq 7.3.10 / sidekiq_alive 2.5.0 / rails 8.1.4）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 仓库 | 文件 | 位置 | 源码 |
| --- | --- | --- | --- |
| sidekiq/sidekiq | `lib/sidekiq/launcher.rb` | L19 | [查看](https://github.com/sidekiq/sidekiq/blob/v7.3.10/lib/sidekiq/launcher.rb#L19) |
| sidekiq/sidekiq | `lib/sidekiq/config.rb` | L13-L17 | [查看](https://github.com/sidekiq/sidekiq/blob/v7.3.10/lib/sidekiq/config.rb#L13-L17) |
| sidekiq/sidekiq | `lib/sidekiq/config.rb` | L84-L86 | [查看](https://github.com/sidekiq/sidekiq/blob/v7.3.10/lib/sidekiq/config.rb#L84-L86) |
| arturictus/sidekiq_alive | `lib/sidekiq_alive.rb` | L22-L24 | [查看](https://github.com/arturictus/sidekiq_alive/blob/v2.5.0/lib/sidekiq_alive.rb#L22-L24) |
| arturictus/sidekiq_alive | `lib/sidekiq_alive/config.rb` | L37 | [查看](https://github.com/arturictus/sidekiq_alive/blob/v2.5.0/lib/sidekiq_alive/config.rb#L37) |
| sidekiq/sidekiq | `lib/sidekiq/cli.rb` | L274-L285 | [查看](https://github.com/sidekiq/sidekiq/blob/v7.3.10/lib/sidekiq/cli.rb#L274-L285) |
| sidekiq/sidekiq | `lib/sidekiq/capsule.rb` | L96-L99 | [查看](https://github.com/sidekiq/sidekiq/blob/v7.3.10/lib/sidekiq/capsule.rb#L96-L99) |
| sidekiq/sidekiq | `lib/sidekiq/job_logger.rb` | L11-L23 | [查看](https://github.com/sidekiq/sidekiq/blob/v7.3.10/lib/sidekiq/job_logger.rb#L11-L23) |
| rails/rails | `activejob/lib/active_job/log_subscriber.rb` | L78-L81 | [查看](https://github.com/rails/rails/blob/v8.1.4/activejob/lib/active_job/log_subscriber.rb#L78-L81) |
| rails/rails | `activejob/lib/active_job/log_subscriber.rb` | L98-L101 | [查看](https://github.com/rails/rails/blob/v8.1.4/activejob/lib/active_job/log_subscriber.rb#L98-L101) |
| sidekiq/sidekiq | `lib/sidekiq/api.rb` | L259-L272 | [查看](https://github.com/sidekiq/sidekiq/blob/v7.3.10/lib/sidekiq/api.rb#L259-L272) |
| sidekiq/sidekiq | `lib/sidekiq/client.rb` | L284 | [查看](https://github.com/sidekiq/sidekiq/blob/v7.3.10/lib/sidekiq/client.rb#L284) |

<!-- source-index:end -->
