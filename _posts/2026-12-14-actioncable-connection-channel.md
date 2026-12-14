---
title: "Action Cable：连接认领身份，channel 订阅广播"
date: 2026-12-14 11:50:00 -0600
categories: [rails, internals]
tags: [rails, actioncable, websocket, pubsub, redis, broadcasting, connection]
description: >-
  Action Cable 的两层很清晰：Connection 负责"这是谁"，Channel 负责"订阅哪个流、收到什么"。
  广播走 pubsub adapter，而 adapter 决定这套东西能不能跨进程——async 只能单进程，redis/postgres 才能多 worker。
---

> 素材：`actioncable` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 相关：[中间件栈](/posts/rails-request-through-middleware/)（WebSocket 请求也走 Rack）、[MessageVerifier](/posts/activesupport-message-verifier/)（cookie 里的会话）。

Action Cable 最常见的事故不是"连不上"，而是"**本地能收到、线上收不到**"——因为广播能不能跨进程，取决于 adapter，而不是代码。
这一篇按"连接 → 订阅 → 广播"三段拆，最后给出判定表。

## TL;DR

- `Server#call(env)` 只做三件事：健康检查路径短路、启动心跳、`connection_class.call.new(self, env).process`。
- 身份来自 `Connection::Identification#identified_by`：声明式地列出"靠什么认出这个连接"（user、account…），而不是在 `connect` 里手写实例变量。
- Channel 的每个动作都经过 `perform_action`：`extract_action` → `processable_action?` → `instrument("perform_action.action_cable")` → `dispatch_action`。
- `stream_from("chat:1")` 订阅字符串流；`stream_for(record)` 用 `broadcasting_for` 生成 `model:gid` 形式的流名。
- 广播的实际边界是 `SubscriptionAdapter`：只有 `broadcast` / `subscribe` / `unsubscribe` 三个方法。
- **async adapter 只在单进程内有效**；多 worker、多机、滚动发布必须用 `redis` 或 `postgresql` adapter。

<details markdown="1">
<summary>English</summary>

Two layers: Connection answers "who is this", Channel answers "which stream does it subscribe to, and what does it receive". Broadcasting goes through the pubsub adapter, and the adapter decides whether it works across processes — that is why "works locally, silent in production" happens. `Server#call` short-circuits the health path, starts the heartbeat timer, then builds `connection_class.call.new(self, env).process`. Identity comes from `identified_by`, channel actions funnel through `perform_action`, streams are either a string or a `model:gid` from `broadcasting_for`, and the adapter only needs `broadcast`/`subscribe`/`unsubscribe`.

</details>

## 一、连接：Server#call 之后

```ruby
# actioncable/lib/action_cable/server/base.rb:38-42
def call(env)
  return config.health_check_application.call(env) if env["PATH_INFO"] == config.health_check_path
  setup_heartbeat_timer
  config.connection_class.call.new(self, env).process
end
```

源码：`actioncable/lib/action_cable/server/base.rb:38-42`。

三行三个要点：**健康检查走独立 Rack app**（不占连接）、**心跳定时器是 server 级**、**连接对象是 `ApplicationCable::Connection` 的实例**。

身份声明在 concern 里：

```ruby
# actioncable/lib/action_cable/connection/identification.rb:21
def identified_by(*identifiers)
```

源码：`actioncable/lib/action_cable/connection/identification.rb:21`。

`identified_by :current_user` 会生成 `current_user` 的读写方法，并把它登记进 `identifiers`——后续 `disconnect(identifiers)` 就是按这个名字找到连接。
它替代了"在 `connect` 里 `@current_user = ...`"的写法，好处是**同一个名字既能读写、又能被远程断开**。

<details markdown="1">
<summary>English</summary>

`Server#call` short-circuits the health-check path with its own Rack app, starts a server-level heartbeat timer, then builds and processes a connection instance. `identified_by` generates readers/writers and registers the identifier, which is how `disconnect(identifiers)` can later target specific connections by name instead of poking at instance variables.

</details>

## 二、Channel：动作怎么被派发

```ruby
# actioncable/lib/action_cable/channel/base.rb:184-195
def perform_action(data)
  action = extract_action(data)

  if processable_action?(action)
    payload = { channel_class: self.class.name, action: action, data: data }
    ActiveSupport::Notifications.instrument("perform_action.action_cable", payload) do
      dispatch_action(action, data)
    end
  else
    logger.error "Unable to process #{action_signature(action, data)}"
  end
end
```

源码：`actioncable/lib/action_cable/channel/base.rb:184-195`。

关键点是 `processable_action?`：**只允许公开的、非内部的方法**被远程调用（和 controller 的 `action_methods` 同一个思路）。
所以 channel 里的私有方法不会被客户端 `perform` 打到——这是安全边界，不是性能优化。

`perform_action.action_cable` 事件让"某个 channel 动作慢"可以被观测到，payload 里有 `channel_class`/`action`。

<details markdown="1">
<summary>English</summary>

`processable_action?` restricts remote invocation to public, non-internal methods — the same idea as controller `action_methods`, and a security boundary rather than an optimisation. The `perform_action.action_cable` event makes slow actions observable.

</details>

## 三、流：字符串还是记录

```ruby
# actioncable/lib/action_cable/channel/streams.rb:90 / 118
def stream_from(broadcasting, callback = nil, coder: nil, &block)
def stream_for(broadcastables, callback = nil, coder: nil, &block)
```

源码：`actioncable/lib/action_cable/channel/streams.rb:90`。

| 写法 | 流名 | 广播侧 |
| --- | --- | --- |
| `stream_from "chat:1"` | `"chat:1"` | `ActionCable.server.broadcast("chat:1", ...)` |
| `stream_for chat` | `broadcasting_for(chat)` → `"chats:gid://app/Chat/1"` | `ChatChannel.broadcast_to(chat, ...)` |

`stream_for` 的好处是**流名带 GlobalID**，所以记录被删除/重建后不会串台；代价是**必须持久化**（`broadcast_to` 对一个未保存记录会失败）。

`broadcast_to` 只是 `stream_for` 的反向封装：算同一个流名，然后 `server.pubsub.broadcast`。

<details markdown="1">
<summary>English</summary>

`stream_from` takes a literal stream name; `stream_for` derives one from `broadcasting_for`, embedding a GlobalID so recreated records don't collide — at the cost of requiring persistence. `broadcast_to` is the mirror: same name computation, then `server.pubsub.broadcast`.

</details>

## 四、广播的真正边界：adapter

```ruby
# actioncable/lib/action_cable/subscription_adapter/base.rb:15-25
def broadcast(channel, payload)
def subscribe(channel, message_callback, success_callback = nil)
def unsubscribe(channel, message_callback)
```

源码：`actioncable/lib/action_cable/subscription_adapter/base.rb:15-25`。

三个方法就是全部契约：

| Adapter | 跨进程？ | 适用 |
| --- | --- | --- |
| `async` | ❌ 只在同一进程内 | 开发、单进程 server |
| `redis` | ✅ | 多 worker / 多机（绝大多数生产） |
| `postgresql` | ✅（用 LISTEN/NOTIFY） | 不想额外维护 Redis 时 |
| `test` | — | 测试断言广播 |

`ActionCable.server.pubsub`（`actioncable/lib/action_cable/server/base.rb:96`）就是当前 adapter 的实例。所以"线上收不到"先查这一行：

```ruby
# config/cable.yml 的 production 段
production:
  adapter: redis
  url: redis://localhost:6379/1
```

配置成 `async` 而线上跑了多个 Puma worker/Sidekiq 进程时，广播只在本进程内可见——这就是那个经典 bug。

<details markdown="1">
<summary>English</summary>

The adapter contract is three methods. `async` is single-process only; `redis` and `postgresql` cross processes. `ActionCable.server.pubsub` is the live adapter, so "silent in production" usually means `config/cable.yml` still says `async` while multiple workers are running.

</details>

## 五、验证

```ruby
# cable_probe.rb —— bin/rails runner
puts ActionCable.server.pubsub.class
puts ChatChannel.broadcasting_for(Chat.first)     # "chats:gid://app/Chat/1"

# 订阅一个流并广播，能在本进程内收到
received = []
ActionCable.server.pubsub.subscribe("probe:1") { |msg| received << msg }
ActionCable.server.broadcast("probe:1", { ok: true })
sleep 0.1
puts received.inspect
```

第一行输出 adapter 类名（`async` 还是 `redis`）——这就是"能不能跨进程"的答案。
测试里更常用 `assert_broadcasts`，它走的是 `test` adapter。

<details markdown="1">
<summary>English</summary>

The probe prints the adapter class (the cross-process answer) and the stream name from `broadcasting_for`, then subscribes and broadcasts locally to show the round trip.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 线上页面收不到广播 | 用了 `async` adapter 且多进程 | 换 `redis`/`postgresql` adapter 并确认所有进程连同一实例 |
| `broadcast_to` 报错 | 记录未保存（GlobalID 不存在） | 先 `save!` 再广播 |
| channel 动作调不到 | 方法是私有的 | 改成 public，或放到另一个 channel |
| 连接被莫名断开 | 心跳超时或 `disconnect` 被调用 | 检查 `keepalive`/`idle_timeout` 与远程断开逻辑 |
| 滚动发布时连接全断 | 连接不跨进程 | 用 `disconnect` 优雅关闭，或让前端自动重连 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| No broadcasts in production | `async` adapter with multiple processes | Switch to redis/postgresql |
| `broadcast_to` raises | Record unsaved, so no GlobalID | `save!` first |
| Channel action unreachable | Method is private | Make it public, or move it |
| Connections drop unexpectedly | Heartbeat timeout or `disconnect` | Check keepalive/idle timings |
| Connections die on deploy | Connections aren't shared | Disconnect gracefully; let the client reconnect |

</details>

## 参考

- `actioncable` 8.1.3：`lib/action_cable/server/base.rb`（`call`、`pubsub`）、`connection/identification.rb`（`identified_by`）、`channel/base.rb`（`perform_action`）、`channel/streams.rb`（`stream_from`、`stream_for`）、`subscription_adapter/base.rb`（三方法契约）。
- [Rails 源码地图](/learning/rails-source-map/) · [MessageVerifier](/posts/activesupport-message-verifier/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actioncable/lib/action_cable/server/base.rb` | L38-L42 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/server/base.rb#L38-L42) |
| `actioncable/lib/action_cable/server/base.rb` | L96 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/server/base.rb#L96) |
| `actioncable/lib/action_cable/connection/identification.rb` | L21 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/connection/identification.rb#L21) |
| `actioncable/lib/action_cable/channel/base.rb` | L184-L195 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/channel/base.rb#L184-L195) |
| `actioncable/lib/action_cable/channel/streams.rb` | L90 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/channel/streams.rb#L90) |
| `actioncable/lib/action_cable/subscription_adapter/base.rb` | L15-L25 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/subscription_adapter/base.rb#L15-L25) |

<!-- source-index:end -->
