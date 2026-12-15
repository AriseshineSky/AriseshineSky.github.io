---
title: "worker pool：worker_pool_size 到底限什么"
date: 2026-12-14 19:40:00 -0600
categories: [rails, internals]
tags: [rails, actioncable, worker-pool, concurrency, thread-pool, blocking, performance]
description: >-
  Server::Worker 是 Concurrent::ThreadPoolExecutor 的薄包装：min 1、max = worker_pool_size（默认 4）、
  max_queue 0。它限的是"同时处理连接消息的线程数"，而所有 channel 回调都在这些线程里跑。
---

> 素材：`actioncable` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[Channel 生命周期](/posts/actioncable-channel-lifecycle/)（回调在这些线程里跑）、[stream_from](/posts/actioncable-stream-from/)（handler 也在 worker pool 里）。

`worker_pool_size` 是最容易被随手调大的配置，也是"某个 channel 卡住拖垮所有用户"的根源。
这一篇看清它到底限什么：**一个共享线程池**，所有连接的 `perform_action` 与流回调都排队进它。

## TL;DR

- `Server::Worker`（`actioncable/lib/action_cable/server/worker.rb:14`）include `ActiveSupport::Callbacks` 与 `ActiveRecordConnectionManagement`，持有 `@executor`。
- 池参数：`min_threads: 1`、`max_threads: worker_pool_size`（默认 **4**，`actioncable/lib/action_cable/server/configuration.rb:26`）、`max_queue: 0`（**无界队列**，不会拒绝，只会排队）。
- `work(connection, &block)` 把任务投进池；`halt` 关闭（未开始的任务被丢弃）；`stopping?` 判断关闭中。
- `thread_mattr_accessor :connection` 让 worker 线程内能拿到当前连接。
- 结论：**池是全局的**，一个 channel 里的慢回调会占用池，其他连接的消息只能等。
- 所以：不要在 channel 回调里做 HTTP/数据库长查询；要做就转交 job。

<details>
<summary>English</summary>

`Server::Worker` wraps a shared `Concurrent::ThreadPoolExecutor` (min 1, max `worker_pool_size` defaulting to 4, unbounded queue). Every connection message and stream callback runs in this pool, so one slow callback blocks others — move long work to a job.

</details>

## 一、池的参数

```ruby
# actioncable/lib/action_cable/server/worker.rb:22-30
def initialize(max_size: 5)
  @executor = Concurrent::ThreadPoolExecutor.new(
    name: "ActionCable-server",
    min_threads: 1,
    max_threads: max_size,
    max_queue: 0,
  )
end
```

源码：`actioncable/lib/action_cable/server/worker.rb:22-30`。

| 参数 | 值 | 含义 |
| --- | --- | --- |
| `name` | `"ActionCable-server"` | 线程名（排查时有用） |
| `min_threads` | 1 | 空闲时保留一个线程 |
| `max_threads` | `worker_pool_size`（默认 4） | 并发上限 |
| `max_queue` | 0 | 无界队列：不拒绝任务，只排队 |

`max_queue: 0` 是 `Concurrent::ThreadPoolExecutor` 的"无界"约定——所以**不会抛拒绝异常**，只会让延迟无上限增长。
"连接很多但响应变慢"通常就是这个症状，而不是报错。

<details markdown="1">
<summary>English</summary>

Bounded threads, unbounded queue: tasks are never rejected, latency just grows. That is why saturation shows up as slowness rather than errors.

</details>

## 二、任务怎么进池

```ruby
# :34-40
def halt
  @executor.shutdown
end

def stopping?
  @executor.shuttingdown?
end

def work(connection, &block)
```

源码：`actioncable/lib/action_cable/server/worker.rb:34-40`。

`work` 是投递入口：`Server` 在收到连接消息时把 `(connection, block)` 交进来（见 [Server 的 call](/posts/actioncable-connection-channel/)）。
三个衍生事实：

1. **`perform_action` 在池线程里跑**——所以 channel 动作天然并发；
2. **`stream_from` 的 handler 也在池线程里跑**（[stream_from 那篇](/posts/actioncable-stream-from/)的 `worker_pool_stream_handler`）；
3. **`halt` 丢弃未开始任务**——重启时正在排队的消息会丢（客户端重连后靠历史请求补齐）。

```ruby
# :16-20
thread_mattr_accessor :connection
define_callbacks :work
include ActiveRecordConnectionManagement
```

源码：`actioncable/lib/action_cable/server/worker.rb:16-20`。

`thread_mattr_accessor :connection` 让回调里能拿到"当前连接"；`ActiveRecordConnectionManagement` 确保每个任务结束时归还 AR 连接
（否则池线程会持有连接直到线程死亡）——这与 [连接池那篇](/posts/activerecord-connection-pool/)的 `with_connection` 是同一类问题。

<details markdown="1">
<summary>English</summary>

Channel actions and stream handlers both run in the pool; `halt` drops queued work; the thread-local connection and ActiveRecord connection management keep context and connections tidy per task.

</details>

## 三、调参的判据

| 症状 | 判断 | 动作 |
| --- | --- | --- |
| 消息延迟随连接数上升 | 池饱和（队列无界，不报错） | 先看回调是否阻塞；再考虑调大 |
| 单个 channel 卡住全体 | 全局共享池 | 把重活转交 job |
| 重启丢消息 | `halt` 丢弃队列 | 客户端重连补齐，或接受 |
| AR 连接耗尽 | 池线程持有连接 | 确认 `ActiveRecordConnectionManagement` 生效 |

**先查阻塞，再调大小**：把 `worker_pool_size` 从 4 调到 40 只是把问题从"排队"变成"40 个线程同时等数据库"。
判据是"回调里有没有 I/O"，而不是"连接数多不多"。

<details markdown="1">
<summary>English</summary>

Diagnose blocking before resizing: raising the pool from 4 to 40 just converts queueing into 40 threads waiting on the database.

</details>

## 四、验证

```ruby
# worker_probe.rb —— bin/rails runner
worker = ActionCable.server.worker
puts worker.class                                   # ActionCable::Server::Worker
puts worker.executor.max_length                     # worker_pool_size
puts worker.executor.min_length                     # 1
puts ActionCable.server.config.worker_pool_size     # 4（默认）

# 投递一个任务
worker.work(nil) { puts "ran in #{Thread.current.name}" }
sleep 0.1
```

第二行输出就是"并发上限"；`Thread.current.name` 会是 `ActionCable-server`，便于在日志里区分。

<details markdown="1">
<summary>English</summary>

The probe prints the pool bounds and default config, then runs a task showing the pool's thread name.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 想提升吞吐 | 池太小 | 先确认回调无阻塞，再调 `worker_pool_size` |
| 某动作很慢影响全体 | 全局池 | 转交 Active Job |
| 重启丢消息 | `halt` | 客户端重连 + 幂等 |
| 连接泄漏到 AR | 未归还 | 检查 `ActiveRecordConnectionManagement` |
| 排查困难 | 线程无名字 | 用 `ActionCable-server` 线程名过滤日志 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Want more throughput | Pool too small | Verify callbacks don't block, then raise it |
| One slow action hurts everyone | Shared pool | Move it to Active Job |
| Messages lost on restart | `halt` | Client resubscribe plus idempotency |
| ActiveRecord connections leak | Not returned | Check connection management |
| Hard to debug | Unnamed threads | Filter on the pool's thread name |

</details>

## 参考

- `actioncable` 8.1.3：`lib/action_cable/server/worker.rb`（池参数、`work`、`halt`、`thread_mattr_accessor`）、`lib/action_cable/server/configuration.rb`（`worker_pool_size` 默认值）。
- [连接与广播](/posts/actioncable-connection-channel/) · [stream_from](/posts/actioncable-stream-from/) · [连接池](/posts/activerecord-connection-pool/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actioncable/lib/action_cable/server/worker.rb` | L14 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/server/worker.rb#L14) |
| `actioncable/lib/action_cable/server/worker.rb` | L16-L20 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/server/worker.rb#L16-L20) |
| `actioncable/lib/action_cable/server/worker.rb` | L22-L30 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/server/worker.rb#L22-L30) |
| `actioncable/lib/action_cable/server/worker.rb` | L34-L40 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/server/worker.rb#L34-L40) |
| `actioncable/lib/action_cable/server/configuration.rb` | L26 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/server/configuration.rb#L26) |

<!-- source-index:end -->
