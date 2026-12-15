---
title: "广播的完整路径：broadcasting_for 拼出来的流名"
date: 2026-12-14 17:05:00 -0600
categories: [rails, internals]
tags: [rails, actioncable, broadcasting, stream-for, globalid, pubsub, channel]
description: >-
  broadcast_to 与 stream_for 是同一件事的两端：都要算出流名。流名 = channel_name + 每个对象的 to_gid_param 或 to_param，
  用冒号连接。所以"record 没保存就拿不到流名"是设计后果，不是 bug。
---

> 素材：`actioncable` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[连接与广播](/posts/actioncable-connection-channel/)（adapter 与流）、[Channel 生命周期](/posts/actioncable-channel-lifecycle/)（订阅表）。

上一章说"订阅是 connection 上的一行"，这一章补上它引用的那个字符串——**流名（broadcasting）**。
`stream_for(record)` 与 `ChatChannel.broadcast_to(record, ...)` 能对上，靠的是同一段拼名字的逻辑。

## TL;DR

- `broadcasting_for(broadcastables)` = `serialize_broadcasting([channel_name] + Array(broadcastables))`。
- 序列化规则只有三条：数组用 `:` 连接；能 `to_gid_param` 就用它（GlobalID）；否则用 `to_param`。
- 所以 `ChatChannel.broadcasting_for(chat)` → `"chats:gid://app/Chat/1"`；`broadcasting_for("all")` → `"chats:all"`。
- `stream_for(x)` 就是 `stream_from(broadcasting_for(x))`——订阅与服务端广播用同一函数，不会错位。
- `broadcast_to` 走 `ActionCable.server.broadcast` → `broadcaster_for` → `pubsub.broadcast`。
- **没保存的记录没有 GID**，`to_gid_param` 会抛错——所以"广播前先 save"是框架层面的约束。

<details markdown="1">
<summary>English</summary>

A stream name is `channel_name` plus each broadcastable serialised as `to_gid_param` (or `to_param`), joined with colons. `stream_for` and `broadcast_to` share that function, so they always agree; an unsaved record has no GlobalID, which is why broadcasting requires persistence.

</details>

## 一、流名怎么拼

```ruby
# actioncable/lib/action_cable/channel/broadcasting.rb:24-41
def broadcasting_for(broadcastables)
  serialize_broadcasting([ channel_name ] + Array(broadcastables))
end

private
  def serialize_broadcasting(object) # :nodoc:
    case
    when object.is_a?(Array)
      object.map { |m| serialize_broadcasting(m) }.join(":")
    when object.respond_to?(:to_gid_param)
      object.to_gid_param
    else
      object.to_param
    end
  end
```

源码：`actioncable/lib/action_cable/channel/broadcasting.rb:24-41`。

三条规则，按序判断：

| 输入 | 处理 | 例子 |
| --- | --- | --- |
| 数组 | 逐个序列化后 `":"` 连接 | `["chats", chat]` |
| 有 `to_gid_param` | 用 GlobalID 参数形式 | `gid://app/Chat/1` |
| 其它 | 用 `to_param` | `"all"`、`"42"` |

所以流名形如 `"chats:gid://app/Chat/1"`。**它同时编码了 channel 与记录**，因此不同 channel 对同一记录不会串台。

`channel_name` 在 ActionCable 里是类的 `channel_name`（去掉 `Channel` 后缀并 underscore），所以 `ChatChannel` → `"chats"`。

<details markdown="1">
<summary>English</summary>

Arrays are serialised element-wise and joined with colons; objects with `to_gid_param` use GlobalID, everything else falls back to `to_param`. The channel name prefixes the result, so two channels never collide on the same record.

</details>

## 二、两端用同一个函数

```ruby
# channel/streams.rb:118-120
def stream_for(broadcastables, callback = nil, coder: nil, &block)
  stream_from(broadcasting_for(broadcastables), callback || block, coder: coder)
end
```

源码：`actioncable/lib/action_cable/channel/streams.rb:118-120`。

```ruby
# channel/broadcasting.rb:14-16
def broadcast_to(broadcastables, message)
  ActionCable.server.broadcast(broadcasting_for(broadcastables), message)
end
```

源码：`actioncable/lib/action_cable/channel/broadcasting.rb:14-16`。

两端都调 `broadcasting_for`，所以：

- 只要两边传的对象**序列化后相同**就能对上（同一个记录、或同一个字符串）；
- 传对象与传它的 GID 字符串等价（`broadcast_to("gid://app/Chat/1", ...)` 也行，只要 channel 前缀由同一个类算）；
- 如果一端传 `chat`、另一端传 `chat.id.to_s`，流名不同，**静默收不到**——这是最常见的"广播不生效"。

`broadcast_to` 之后的路：

```ruby
# server/broadcasting.rb:33-40
def broadcast(broadcasting, message, coder: ActiveSupport::JSON)
  broadcaster_for(broadcasting, coder: coder).broadcast(message)
end

def broadcaster_for(broadcasting, coder: ActiveSupport::JSON)
  Broadcaster.new(self, String(broadcasting), coder: coder)
end
```

源码：`actioncable/lib/action_cable/server/broadcasting.rb:33-40`。

`Broadcaster` 负责编码（默认 JSON）与调用 `pubsub.broadcast`。所以"广播编码"与"adapter 传输"是分开的两步。

<details markdown="1">
<summary>English</summary>

Both ends call `broadcasting_for`, so identical serialisations line up and mismatched ones silently never deliver. `broadcast` builds a `Broadcaster` (encoding, default JSON) which then calls `pubsub.broadcast`.

</details>

## 三、GID 与持久化

`to_gid_param` 依赖 `GlobalID`，而 GlobalID 需要**已保存的记录**（有主键）。
所以：

- `ChatChannel.broadcast_to(Chat.new, ...)` → 抛 `ActiveModel::MissingAttributeError` 或 GID 错误；
- 在 `after_create` 里广播没问题（此时已有 id），但在 `after_initialize` 里不行；
- 用 `broadcasting_for("all")` 这种字符串目标不受影响。

一个相关细节：`stop_stream_for(model)` 与 `stream_for(model)` 用同一个函数算名字，所以清理不会漏。

<details markdown="1">
<summary>English</summary>

GlobalID requires a persisted record, so broadcasting an unsaved model raises; string targets are unaffected. `stop_stream_for` uses the same function, so cleanup matches subscription.

</details>

## 四、验证

```ruby
# broadcasting_probe.rb —— bin/rails runner
chat = Chat.create!(name: "x")
puts ChatChannel.broadcasting_for(chat)
# => "chats:gid://app/Chat/1"
puts ChatChannel.broadcasting_for("all")          # "chats:all"
puts ChatChannel.broadcasting_for([chat, "typing"])  # "chats:gid://app/Chat/1:typing"

# 未保存记录
begin
  ChatChannel.broadcasting_for(Chat.new)
rescue => e
  puts e.class
end

# 广播（需要 adapter）
received = []
ActionCable.server.pubsub.subscribe(ChatChannel.broadcasting_for(chat)) { |m| received << m }
ChatChannel.broadcast_to(chat, { hi: true })
sleep 0.1
puts received.size
```

第三行展示数组目标的用法（`chat` + 子话题），最后一段验证发布路径。

<details markdown="1">
<summary>English</summary>

The probe prints stream names for a record, a string and an array target, shows the failure for an unsaved record, and verifies a publish round trip.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 广播收不到 | 两端流名不同（对象 vs id） | 统一用 `broadcasting_for` / `broadcast_to` |
| `broadcast_to` 报 GID 错 | 记录未保存 | 先 `save!` |
| 同一记录在不同 channel 串台 | 手工拼了相同字符串 | 让 channel 前缀参与拼接 |
| 订阅清理不干净 | 用了不同名字停流 | 用 `stop_stream_for` |
| 编码不是 JSON | 自定义 coder | 检查 `coder:` 参数 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Broadcasts never arrive | Names differ (object vs id) | Use `broadcasting_for`/`broadcast_to` |
| GID errors on broadcast | Unsaved record | `save!` first |
| Records collide across channels | Hand-built names | Let the channel prefix in |
| Streams not cleaned up | Different names on stop | Use `stop_stream_for` |
| Encoding isn't JSON | Custom coder | Check `coder:` |

</details>

## 参考

- `actioncable` 8.1.3：`lib/action_cable/channel/broadcasting.rb`（`broadcast_to`、`broadcasting_for`、`serialize_broadcasting`）、`lib/action_cable/server/broadcasting.rb`（`broadcast`、`broadcaster_for`）、`lib/action_cable/channel/streams.rb`（`stream_for`、`stop_stream_for`）。
- [连接与广播](/posts/actioncable-connection-channel/) · [Channel 生命周期](/posts/actioncable-channel-lifecycle/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actioncable/lib/action_cable/channel/broadcasting.rb` | L14-L16 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/channel/broadcasting.rb#L14-L16) |
| `actioncable/lib/action_cable/channel/broadcasting.rb` | L24-L41 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/channel/broadcasting.rb#L24-L41) |
| `actioncable/lib/action_cable/channel/streams.rb` | L118-L120 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/channel/streams.rb#L118-L120) |
| `actioncable/lib/action_cable/server/broadcasting.rb` | L33-L40 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/server/broadcasting.rb#L33-L40) |

<!-- source-index:end -->
