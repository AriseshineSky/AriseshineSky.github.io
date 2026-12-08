# 09 · 部署与扩展：单部署单元不等于单台机器

> 来源：[solid_queue README](https://github.com/rails/solid_queue)、[Multiple Databases with Active Record](https://guides.rubyonrails.org/active_record_multiple_databases.html)（访问 2026-12-08）、[Kamal 2.0 released](https://dev.37signals.com/kamal-2/)（2024-09-26）、[Shopify Pods 架构](https://shopify.engineering/a-pods-architecture-to-allow-shopify-to-scale)。另见本站 [_一线工程博客精读_ 的 Shopify Pods 一篇](/posts/shopify-pods-architecture/)。

模块化单体的部署单元是一个，但**扩展手段有六层**，而且顺序不能乱。

## 1. 扩展手段的顺序（成本从低到高）

| 顺序 | 手段 | 成本 | 什么时候用 |
| --- | --- | --- | --- |
| 1 | Puma 进程/线程调参、N+1 与索引 | 最低 | 永远先做 |
| 2 | 多实例横向扩 + 无状态化（session/cache 外置） | 低 | 单机顶不住 |
| 3 | 读副本与查询分流 | 中 | 读多写少 |
| 4 | 缓存（Solid Cache / Redis）与页面/片段缓存 | 中 | 热点集中 |
| 5 | 队列与后台作业独立进程（Solid Queue worker） | 中 | 请求路径上有重活 |
| 6 | 分片 / 多库 | 高 | 单库写容量到顶 |
| 7 | 拆服务 | 最高 | 见第 6 节 |

「单体没法扩展」是伪命题：1–5 层全部与部署单元数量无关。**只有到第 6 层开始才真正触及架构选择**。

## 2. Rails 8 改变了算术

三个默认组件把「为了运维而拆服务」的理由抽掉了：

| 组件 | 事实（README/官方） | 影响 |
| --- | --- | --- |
| **Solid Queue** | Rails 8 新应用默认配置；数据库型 Active Job 后端，支持延迟/周期任务、并发控制、优先级、批量入队；用 `FOR UPDATE SKIP LOCKED` 避免轮询锁等待；安装即生成 `config/queue.yml`、`config/recurring.yml`、`db/queue_schema.rb` 与 `bin/jobs`；最低 Rails 7.1 / Ruby 3.2 | 队列不再需要 Redis + Sidekiq 这套外部依赖 |
| **Solid Cache** | 数据库型 `ActiveSupport::Cache::Store`，Rails 8 新应用默认配置 | 缓存不再需要独立 Redis |
| **Solid Cable** | 数据库型 Action Cable 后端 | WebSocket 的 pub/sub 不再需要 Redis |

这条影响在 David Silva 2026 版里被直接写进「为什么不该急着拆服务」：当年拆服务的运维理由（队列、缓存、实时各要一套基础设施）**大部分消失了**。

代价也要照实说：数据库型方案把压力压回主库，写入放大与表膨胀需要你自己管（Solid Queue 默认用独立 `queue` 数据库 schema，正是为此；它也支持单库配置）。**不是免费的**，但比多一套 Redis 集群便宜。

## 3. 部署：容器自托管重新变得合理

Kamal 2（37signals，2024-09-26）的定位很清楚：把容器部署到自己的机器上，不需要 Kubernetes ——「无论你把应用部署到 50 台服务器，还是把 5 个应用部署到 1 台服务器」。内置 `kamal-proxy` 负责 TLS 与零停机切换。

对模块化单体的意义：

- **一个镜像**可以同时跑 web、worker、cable 三类角色（同一镜像不同入口），不需要为角色拆分仓库；
- 单机多应用（pods/多租户变体）与小集群是同一套工具；
- 37signals 后来又把「单机」推到极致（ONCE 应用服务器，2026-04-17），说明**单部署单元 + 好工程**在商业上依然成立。

## 4. 数据库：先读副本，后多库

- **读副本**：Rails 的 `connects_to database: { writing: :primary, reading: :primary_replica }`，配合 `ActiveRecord::Base.connected_to(role: :reading)` 或自动路由。适合读多写少的后台/报表请求。
- **多库**：Rails 官方 [Multiple Databases with Active Record](https://guides.rubyonrails.org/active_record_multiple_databases.html) 提供 `connects_to` / `connects_to shards:`，支持按模块拆库。但第 05 章的原则仍然成立：**默认不拆库**，一个库 + 逻辑所有权是 2026 年的合理默认。
- 真正拆库的触发条件：某个模块的写入量/表大小/备份窗口已经与主库不可调和，或者有合规隔离要求。

拆库之后你会发现：**你已经为提取服务付了大部分成本**（跨库事务、双写、数据同步）。所以要拆就直接考虑「是否干脆拆成服务」，别停在「多库单体」这个最难受的中间态。

## 5. 分片：Shopify 的答案是「可搬运的单元」

Shopify 2015 年被迫分库后得到的新故障模式是：**跨 shard 的动作会被单个 shard 拖死**。他们的答案不是继续拆服务，而是 pod —— 一组 shop + 一套完全隔离的 datastore，请求由负载均衡器里的 Sorting Hat 按规则打标路由，灾备以 pod 为原子单位搬运。

这条经验对模块化单体的启示：**分片是「按租户/数据边界」切，不是「按业务模块」切**。把 billing 拆成一个服务并不会改善数据库的写容量；把 10% 的租户搬到另一个 pod 才会。细节见本站那篇精读。

## 6. CI 与测试：模块化真正的红利在这里

| 手段 | 命令/配置 | 收益 |
| --- | --- | --- |
| 按包查边界 | `bin/packwerk check --packages=a,b` | 只查改动涉及的表 |
| 按包跑测试 | `rspec packs/foo`（packs-rails） | 反馈闭环从全库缩到单包 |
| 分片 | `parallel_test spec packs/**/spec -t rspec`；Knapsack Pro 需配 `TEST_FILE_PATTERN` | 机器数换时间 |
| 包系统健康 | `bin/packwerk validate` 独立步骤 | 依赖图成环当天就发现 |

注意第 04 章那条边界：**Packwerk 不做测试选择**。「改了 A 就该跑哪些测试」需要你自己按目录映射（或 Knapsack 的动态分片）。这是模块化项目里最常被承诺却没兑现的红利。

## 7. 真需要拆服务的信号

综合第 05、08 章：**伸缩曲线不同 / 故障域必须不同 / 运行时或语言不同 / 合规隔离 / 发布节奏完全不同**。

不属于以上任何一条时，拆服务换来的是：网络失败、最终一致、跨服务事务、多套流水线、分布式追踪 —— 而你要解决的问题（代码难改、耦合高）**一个都没被解决**。这就是「分布式单体」。

## 8. 本章缺口

- Solid Queue 在「单库 vs 独立 queue 库」下的性能差异没有官方基准数字。
- Kamal 2 在多大集群规模上开始不如 Kubernetes，没有来源给出阈值。
- Shopify 的 pod 数量、单个 pod 的租户规模属于内部信息，未公开。