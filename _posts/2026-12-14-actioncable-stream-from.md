---
title: "stream_from：一个 handler、一个 coder，和延迟发送的确认"
date: 2026-12-14 17:25:00 -0600
categories: [rails, internals]
tags: [rails, actioncable, streams, coder, pubsub, subscription-confirmation, worker-pool]
description: >-
  stream_from 不做"立即订阅"：它先构一个 handler（包住你的 callback 或默认转发）、登记进 streams、
  再 post 到 event loop 去 pubsub.subscribe。确认消息因此要等订阅真的成功才发。
---

> 素材：`actioncable` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[Channel 生命周期](/posts/actioncable-channel-lifecycle/)（订阅表与确认）、[广播路径](/posts/actioncable-broadcasting/)（流名怎么算）。

`stream_from` 看起来是"订阅一个频道"，实际是**先登记、再异步订阅、最后才确认**。
这个顺序解释了三个现象：为什么 `subscribed` 里可以放心 `stream_from`、为什么确认消息会晚一拍、以及 `coder` 到底影响什么。

## TL;DR

- `stream_from`（`actioncable/lib/action_cable/channel/streams.rb:90`）开头先 `return if unsubscribed?`——**已拆除的订阅不能再开流**。
- 流名被 `String()` 规范化；`defer_subscription_confirmation!` 把"确认发送"推迟到订阅回调。
- handler 由 `worker_pool_stream_handler(broadcasting, callback || block, coder:)` 构造：**你的 callback 包在解码器里**。
- `coder: nil`（默认）传原始字符串；`coder: ActiveSupport::JSON` 会先解码再交给 callback。
- 登记进 `streams[broadcasting]` 之后，才 `connection.server.event_loop.post { pubsub.subscribe(...) }`。
- `stop_stream_from`（`:122`）从 `streams` 删除并 `pubsub.unsubscribe`——两步都要做，否则 adapter 侧残留。

<details markdown="1">
<summary>English</summary>

`stream_from` refuses when already unsubscribed, normalises the name, defers confirmation, builds a handler that wraps your callback with a decoder, records it in `streams`, and only then posts the actual `pubsub.subscribe` to the event loop. The coder decides whether callbacks see raw strings or decoded JSON, and stopping requires both removing the entry and unsubscribing.

</details>

## 一、五步

```ruby
# actioncable/lib/action_cable/channel/streams.rb:90-110
def stream_from(broadcasting, callback = nil, coder: nil, &block)
  return if unsubscribed?

  broadcasting = String(broadcasting)

  # Don't send the confirmation until pubsub#subscribe is successful
  defer_subscription_confirmation!

  handler = worker_pool_stream_handler(broadcasting, callback || block, coder: coder)
  streams[broadcasting] = handler

  connection.server.event_loop.post do
    pubsub.subscribe(broadcasting, handler, lambda do
      ensure_confirmation_sent
      logger.info "#{self.class.name} is streaming from #{broadcasting}"
    end)
  end
end
```

源码：`actioncable/lib/action_cable/channel/streams.rb:90-110`。

| 步骤 | 作用 |
| --- | --- |
| `return if unsubscribed?` | 防止拆除后又被回调里重新开流 |
| `String(broadcasting)` | 符号/对象统一成字符串（`broadcasting_for` 已给字符串） |
| `defer_subscription_confirmation!` | 把"已订阅"的确认压后 |
| `worker_pool_stream_handler` | 包一层解码 + 丢进 worker pool 执行 |
| `event_loop.post { pubsub.subscribe }` | 真正的订阅发生在事件循环里 |

**确认晚一拍**是刻意设计：只有 `pubsub.subscribe` 成功回调后才 `ensure_confirmation_sent`，
所以客户端收到"订阅成功"就意味着流已经通了。

<details markdown="1">
<summary>English</summary>

Confirmation is deferred until the pubsub subscribe callback fires, so a client's "subscribed" message means the stream is actually live. Everything before that is bookkeeping.

</details>

## 二、coder：callback 看到什么

| 配置 | callback 收到 | 适用 |
| --- | --- | --- |
| `coder: nil`（默认） | 原始字符串（payload 原样） | 自己 decode、二进制 |
| `coder: ActiveSupport::JSON` | 已解码的 Hash | 绝大多数业务广播 |

```ruby
# 默认：自己解析
def subscribed
  stream_from "chat:1" do |message|
    data = ActiveSupport::JSON.decode(message)
    transmit(data)
  end
end

# 等价、更简洁
def subscribed
  stream_for chat, coder: ActiveSupport::JSON do |data|
    transmit(data)
  end
end
```

`stream_for` 只是把 `broadcasting_for` 的结果交给 `stream_from`，所以 `coder:` 一路透传。

一个细节：**handler 在 worker pool 里执行**（`worker_pool_stream_handler`），所以你的 callback 不会阻塞事件循环——
但也意味着 callback 里不要做长任务，否则会占满 worker。

<details markdown="1">
<summary>English</summary>

The coder decides whether your callback sees a raw string or a decoded hash; handlers run in the worker pool, so they never block the event loop but shouldn't do long work either.

</details>

## 三、停止：两步

```ruby
# :122-130
def stop_stream_from(broadcasting)
  callback = streams.delete(broadcasting)
  if callback
    pubsub.unsubscribe(broadcasting, callback)
    logger.info "#{self.class.name} stopped streaming from #{broadcasting}"
  end
end
```

源码：`actioncable/lib/action_cable/channel/streams.rb:122-130`。

两步缺一不可：

1. **`streams.delete`**：本地表清掉，避免重复 stop 或内存泄漏；
2. **`pubsub.unsubscribe`**：adapter 侧真正退订（Redis 里 `UNSUBSCRIBE`）。

只做第一步 → adapter 继续推送（浪费）；只做第二步 → 本地表残留（`unsubscribed` 时 `stop_all_streams` 会重复退订）。

`stop_all_streams`（`:137`）就是遍历 `streams` 逐个退订再 `clear`——所以它依赖第一步的登记准确。

<details markdown="1">
<summary>English</summary>

Stopping requires deleting from `streams` and unsubscribing from the adapter; doing only one leaves either wasted deliveries or stale entries that `stop_all_streams` will double-unsubscribe.

</details>

## 四、验证

```ruby
# stream_probe.rb —— bin/rails runner
# 需要真实连接上下文，这里展示调用形态与 coder 的影响
puts ChatChannel.instance_method(:stream_from).parameters.map(&:last).inspect
# [:broadcasting, :callback, :coder, :block]

# 模拟 handler 包装（不需要连接）
json = ActiveSupport::JSON.encode({ a: 1 })
puts ActiveSupport::JSON.decode(json).inspect     # {"a" => 1}
```

真实测试建议用 Action Cable 的 `ActionCable::Channel::TestCase`：它提供 `subscribe`、`assert_broadcasts` 等，
可以直接断言"订阅后收到了哪些消息"，比手工构造连接可靠。

<details markdown="1">
<summary>English</summary>

The probe shows the signature and coder behaviour; real assertions belong in `ActionCable::Channel::TestCase`, which provides `subscribe` and `assert_broadcasts`.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 客户端"订阅成功"但收不到消息 | 确认早于订阅？或流名不一致 | 检查 `broadcasting_for` 与 adapter |
| callback 收到字符串 | 没传 `coder:` | 传 `coder: ActiveSupport::JSON` |
| 断开后仍持续收到推送 | 没 `stop_stream_from` | 在 `unsubscribed` 里停流 |
| callback 阻塞 | 在 handler 里做长任务 | 转交 job 或轻量化 |
| 重复订阅同一流 | 多次 `stream_from` 同名 | 只订阅一次，或先 stop |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| "Subscribed" but no messages | Name mismatch, or adapter issue | Check `broadcasting_for` |
| Callback gets a string | No `coder:` | Pass `coder: ActiveSupport::JSON` |
| Still receiving after disconnect | Missing `stop_stream_from` | Stop in `unsubscribed` |
| Callback blocks | Long work in the handler | Move to a job |
| Duplicate subscriptions | Same name twice | Subscribe once, or stop first |

</details>

## 参考

- `actioncable` 8.1.3：`lib/action_cable/channel/streams.rb`（`stream_from`、`stream_for`、`stop_stream_from`、`stop_all_streams`）。
- [Channel 生命周期](/posts/actioncable-channel-lifecycle/) · [广播路径](/posts/actioncable-broadcasting/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actioncable/lib/action_cable/channel/streams.rb` | L90 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/channel/streams.rb#L90) |
| `actioncable/lib/action_cable/channel/streams.rb` | L90-L110 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/channel/streams.rb#L90-L110) |
| `actioncable/lib/action_cable/channel/streams.rb` | L122-L130 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/channel/streams.rb#L122-L130) |

<!-- source-index:end -->
