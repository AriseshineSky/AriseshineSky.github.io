---
title: "订阅适配器：四个方法的契约，四种语义"
date: 2026-12-14 19:35:00 -0600
categories: [rails, internals]
tags: [rails, actioncable, subscription-adapter, redis, postgresql, async, inline, channel-prefix]
description: >-
  SubscriptionAdapter 只有四个方法：broadcast、subscribe、unsubscribe、shutdown。四种实现的差别不在接口，
  而在"谁收到消息"：inline 只在自己进程、async 走事件循环、redis/postgres 跨进程。
---

> 素材：`actioncable` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[连接与广播](/posts/actioncable-connection-channel/)（adapter 的定位）、[广播路径](/posts/actioncable-broadcasting/)（谁调用 broadcast）。

前面几篇反复说"跨进程要看 adapter"。这一篇把 adapter 的契约与四种实现摊开：**是同一组方法，不同的传播范围**。
选错不会报错，只会"本地能收到、线上收不到"。

## TL;DR

- 契约四个方法（`actioncable/lib/action_cable/subscription_adapter/base.rb:12-25`）：`broadcast(channel, payload)`、`subscribe(channel, callback, success_callback = nil)`、`unsubscribe(channel, callback)`、`shutdown`。
- 基类全部 `raise NotImplementedError`——所以自定义 adapter 至少要实现这四个。
- `identifier`（`:27-31`）给 adapter 一个名字（默认 `ActionCable-PID-<pid>`），用于日志与内部频道区分。
- `Inline`：进程内 `SubscriberMap`，**只在本进程**；
- `Async`：继承 `Inline`，但把订阅/回调**投递到 event loop**（异步派发，仍单进程）；
- `Redis`：真正的 pub/sub，跨进程；
- `PostgreSQL`：LISTEN/NOTIFY，跨进程，不额外依赖 Redis；
- `Test`：测试用，记录广播供断言。
- `channel_prefix`（`channel_prefix.rb`）给所有流名加统一前缀——多个应用共用一个 Redis 时必须设置。

<details>
<summary>English</summary>

The adapter contract is four methods (broadcast, subscribe, unsubscribe, shutdown) plus an `identifier`. Implementations differ only in who receives messages: inline is process-local, async posts to the event loop but stays local, redis and postgresql are cross-process, test records for assertions; `channel_prefix` namespaces stream names when a broker is shared.

</details>

## 一、四个方法

```ruby
# actioncable/lib/action_cable/subscription_adapter/base.rb:12-25
def broadcast(channel, payload)
  raise NotImplementedError
end

def subscribe(channel, message_callback, success_callback = nil)
  raise NotImplementedError
end

def unsubscribe(channel, message_callback)
  raise NotImplementedError
end

def shutdown
  raise NotImplementedError
end
```

源码：`actioncable/lib/action_cable/subscription_adapter/base.rb:12-25`。

三个设计点：

1. **`message_callback` 是闭包**，不是 channel 对象——所以 adapter 不需要知道 channel 是什么；
2. **`success_callback` 可选**：subscribe 真正生效后回调（[stream_from 那篇](/posts/actioncable-stream-from/)的"确认晚一拍"就靠它）；
3. **`shutdown` 必须有**：进程退出时要释放连接（Redis 连接、PG 的 LISTEN）。

```ruby
# :27-31
def identifier
  @server.config.cable[:id] = "ActionCable-PID-#{$$}" unless @server.config.cable.key?(:id)
  @server.config.cable[:id]
end
```

源码：`actioncable/lib/action_cable/subscription_adapter/base.rb:27-31`。

`identifier` 默认按 PID 生成——这也是**多 worker 时每进程一个内部频道**的来源。

<details markdown="1">
<summary>English</summary>

Callbacks are closures rather than channel objects, `success_callback` makes the deferred confirmation possible, and `shutdown` releases broker connections. The identifier defaults to a PID-based name, giving each process its own internal channel.

</details>

## 二、四种语义

| Adapter | 传播范围 | 机制 | 适用 |
| --- | --- | --- | --- |
| `inline` | 单进程 | 直接调用 `SubscriberMap` | 测试、单进程脚本 |
| `async` | 单进程（异步派发） | `Inline` + `event_loop.post` | 开发环境、单 worker |
| `redis` | 跨进程/跨机 | Redis pub/sub | 生产默认 |
| `postgresql` | 跨进程/跨机 | LISTEN/NOTIFY | 不想额外维护 Redis |
| `test` | — | 记录广播 | 测试断言 |

```ruby
# subscription_adapter/async.rb:8-24
class Async < Inline # :nodoc:
  private
    def new_subscriber_map
      AsyncSubscriberMap.new(server.event_loop)
    end

    class AsyncSubscriberMap < SubscriberMap
      def add_subscriber(*)
        @event_loop.post { super }
      end
```

源码：`actioncable/lib/action_cable/subscription_adapter/async.rb:8-24`。

`Async` 只覆写了"订阅动作怎么执行"（投递到事件循环），**没有跨进程能力**——这就是它与 `Redis` 的分界。
选型只需问一句：**这条消息要送到别的进程吗？**

<details markdown="1">
<summary>English</summary>

`Async` only changes how subscription work is scheduled (posted to the event loop); it adds no cross-process reach. The selection question is simply whether a message must reach another process.

</details>

## 三、channel_prefix 与共享 broker

```ruby
# subscription_adapter/channel_prefix.rb
```

多个应用共用同一个 Redis 时，流名会撞车（`chat:1`）。`channel_prefix` 给所有流名加统一前缀，
等价于"命名空间"：

```yaml
# config/cable.yml
production:
  adapter: redis
  url: redis://localhost:6379/1
  channel_prefix: myapp_production
```

两个注意点：

- 前缀变了，**已连接的客户端会收不到旧流**（流名变了），发布时要接受一次全量重连；
- 同一 Redis 上不同环境（staging/production）**必须用不同前缀或不同 db**，否则互相串消息。

<details markdown="1">
<summary>English</summary>

`channel_prefix` namespaces stream names when one broker is shared; changing it forces every client to resubscribe, and different environments must use different prefixes or databases.

</details>

## 四、验证

```ruby
# adapter_probe.rb —— bin/rails runner
puts ActionCable.server.pubsub.class        # Async / Redis / ...
puts ActionCable.server.pubsub.respond_to?(:broadcast)
puts ActionCable.server.config.cable.inspect  # 当前 cable 配置

# 自定义 adapter 的最小形态
class NoopAdapter < ActionCable::SubscriptionAdapter::Base
  def broadcast(*) = nil
  def subscribe(*) = nil
  def unsubscribe(*) = nil
  def shutdown = nil
end
puts NoopAdapter.new(ActionCable.server).respond_to?(:broadcast)
```

第一行就是"能不能跨进程"的答案；最后一段是自定义 adapter 的全部要求（四个方法）。

<details markdown="1">
<summary>English</summary>

The probe prints the live adapter (the cross-process answer) and shows the minimal custom adapter.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 线上收不到广播 | adapter 是 async/inline | 换 redis/postgresql |
| 两个环境互相串消息 | 共用 Redis 且无前缀 | 设 `channel_prefix` 或不同 db |
| 进程退出后 Redis 连接泄漏 | `shutdown` 未实现 | 自定义 adapter 要实现它 |
| 换前缀后客户端断流 | 流名变化 | 接受重连，或保留旧前缀过渡 |
| PG adapter 收不到 | 未开 LISTEN 权限/连接数不足 | 检查权限与连接池 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| No broadcasts in production | async/inline adapter | Switch to redis/postgresql |
| Environments cross-talk | Shared Redis, no prefix | Set `channel_prefix` or a different db |
| Redis connections leak on exit | `shutdown` unimplemented | Implement it |
| Clients drop after changing the prefix | Stream names changed | Accept resubscribes, or transition |
| PG adapter silent | LISTEN permissions or pool size | Check both |

</details>

## 参考

- `actioncable` 8.1.3：`lib/action_cable/subscription_adapter/base.rb`（四个方法、`identifier`）、`subscription_adapter/{inline,async,redis,postgresql,test}.rb`、`subscription_adapter/channel_prefix.rb`。
- [连接与广播](/posts/actioncable-connection-channel/) · [stream_from](/posts/actioncable-stream-from/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actioncable/lib/action_cable/subscription_adapter/base.rb` | L12-L25 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/subscription_adapter/base.rb#L12-L25) |
| `actioncable/lib/action_cable/subscription_adapter/base.rb` | L27-L31 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/subscription_adapter/base.rb#L27-L31) |
| `actioncable/lib/action_cable/subscription_adapter/async.rb` | L8-L24 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/subscription_adapter/async.rb#L8-L24) |

<!-- source-index:end -->
