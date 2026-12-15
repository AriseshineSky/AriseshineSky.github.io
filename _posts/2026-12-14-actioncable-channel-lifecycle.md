---
title: "Channel 的生命周期：订阅表、三个钩子与一次确认"
date: 2026-12-14 16:05:00 -0600
categories: [rails, internals]
tags: [rails, actioncable, channel, subscription, callbacks, identifier, websocket]
description: >-
  订阅就是 connection 上的一张哈希表：identifier 里带 channel 名，safe_constantize 出类，subscribe_to_channel 跑
  :subscribe 回调与 subscribed 钩子，最后 ensure_confirmation_sent 回执。断开时走 :unsubscribe + unsubscribed。
---

> 素材：`actioncable` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[连接与广播](/posts/actioncable-connection-channel/)（Connection 与 adapter）、[Callbacks](/posts/activesupport-callbacks/)（`run_callbacks` 的机器）。

上一章说了"连接是谁"，这一章说"订阅是什么"。结论很朴素：**订阅是 connection 上的一行记录**，
它的建立与销毁由三个钩子决定，而钩子的调用顺序决定了"什么时候能开始收流"。

## TL;DR

- 客户端发来的 `identifier` 是一段 JSON：`{"channel":"ChatChannel","room":"1"}`，服务端 `safe_constantize` 成类。
- `Subscriptions#add`（`actioncable/lib/action_cable/connection/subscriptions.rb:33`）先检查重复，再验证 `ActionCable::Channel::Base > klass`，最后 `new(connection, id_key, id_options)` + `subscribe_to_channel`。
- `subscribe_to_channel`（`actioncable/lib/action_cable/channel/base.rb:199`）的顺序是：`run_callbacks :subscribe { subscribed }` → `reject_subscription if subscription_rejected?` → `ensure_confirmation_sent`。
- `unsubscribe_from_channel`（`:211`）置 `@unsubscribed = true`，再 `run_callbacks :unsubscribe { unsubscribed }`。
- `perform_action`（`actioncable/lib/action_cable/connection/subscriptions.rb:60`）把 JSON 解出来交给 channel 的 `perform_action`（[动作白名单](/posts/actioncable-connection-channel/)）。
- 断开连接时 `stop_all_streams`（`actioncable/lib/action_cable/channel/streams.rb:137`）负责取消所有流订阅——否则 adapter 上会留下僵尸订阅。

<details markdown="1">
<summary>English</summary>

A subscription is a row in the connection's hash keyed by the client's identifier JSON. `add` guards duplicates, verifies the class descends from `Channel::Base`, instantiates and calls `subscribe_to_channel`, whose order is callbacks → `subscribed` → rejection check → confirmation. Teardown sets `@unsubscribed` and runs the unsubscribe callbacks, and `stop_all_streams` prevents zombie adapter subscriptions.

</details>

## 一、add：从 identifier 到实例

```ruby
# actioncable/lib/action_cable/connection/subscriptions.rb:33-49
def add(data)
  id_key = data["identifier"]
  id_options = ActiveSupport::JSON.decode(id_key).with_indifferent_access

  return if subscriptions.key?(id_key)

  subscription_klass = id_options[:channel].safe_constantize

  if subscription_klass && ActionCable::Channel::Base > subscription_klass
    subscription = subscription_klass.new(connection, id_key, id_options)
    subscriptions[id_key] = subscription
    subscription.subscribe_to_channel
  else
    logger.error "Subscription class not found: #{id_options[:channel].inspect}"
  end
end
```

源码：`actioncable/lib/action_cable/connection/subscriptions.rb:33-49`。

四个检查：

1. **`return if subscriptions.key?(id_key)`**：重复订阅被静默忽略（客户端重连时常见）；
2. **`safe_constantize`**：找不到类不会抛，而是落到 else 分支；
3. **`ActionCable::Channel::Base > klass`**：确保只有 channel 能被实例化——这是个安全边界（防止任意常量被构造）；
4. **`id_key` 作为表键**：同一 channel 不同参数（如不同 room）是两条记录。

<details markdown="1">
<summary>English</summary>

Duplicate identifiers are ignored, the class is resolved with `safe_constantize`, only `Channel::Base` descendants are accepted (a safety boundary), and the raw identifier string is the key so different parameters are different subscriptions.

</details>

## 二、订阅钩子的顺序

```ruby
# actioncable/lib/action_cable/channel/base.rb:199-207
def subscribe_to_channel
  run_callbacks :subscribe do
    subscribed
  end

  reject_subscription if subscription_rejected?
  ensure_confirmation_sent
end
```

源码：`actioncable/lib/action_cable/channel/base.rb:199-207`。

三步：**回调 → 钩子 → 拒绝检查 → 回执**。顺序有三层含义：

| 顺序 | 为什么 |
| --- | --- |
| `run_callbacks :subscribe` 包住 `subscribed` | 自定义回调与 `subscribed` 一起在"订阅成功"的上下文里跑 |
| `reject_subscription` 在 `subscribed` 之后 | 允许在 `subscribed` 里改状态再决定是否拒绝 |
| `ensure_confirmation_sent` 最后 | 确认消息一定发出（客户端靠它认为订阅成功） |

`subscribed` 与 `unsubscribed`（`:226`/`:232`）都是**空实现**，等子类覆写——它们不是回调，而是"模板方法"。

<details markdown="1">
<summary>English</summary>

Callbacks wrap `subscribed`, rejection is evaluated after it (so `subscribed` can change state first), and confirmation is sent last, which is what the client treats as success.

</details>

## 三、退订与收尾

```ruby
# :211-217
def unsubscribe_from_channel # :nodoc:
  @unsubscribed = true
  run_callbacks :unsubscribe do
    unsubscribed
  end
end
```

源码：`actioncable/lib/action_cable/channel/base.rb:211-217`。

注意 `@unsubscribed = true` 在回调**之前**：所以 `unsubscribed` 里可以查 `unsubscribed?`（`:218`）确认自己正在被拆除。

```ruby
# actioncable/lib/action_cable/channel/streams.rb:137
def stop_all_streams
```

源码：`actioncable/lib/action_cable/channel/streams.rb:137`。

`unsubscribed` 里通常写 `stop_all_streams`（或 `stop_stream_from`），否则 adapter 的订阅列表里会留下不存在的 channel，
长时间运行的服务会因此缓慢泄漏。

一个容易忽略的点：**连接断开时也会走 `unsubscribe_from_channel`**——不是只有客户端发 `unsubscribe` 才执行。
所以清理逻辑写在 `unsubscribed` 里是可靠的。

<details markdown="1">
<summary>English</summary>

`@unsubscribed` is set before the callbacks so `unsubscribed?` works inside them; teardown usually calls `stop_all_streams` to avoid leaking adapter subscriptions, and connection close also triggers this path.

</details>

## 四、验证

```ruby
# channel_probe.rb —— bin/rails runner
puts ChatChannel.ancestors.include?(ActionCable::Channel::Base)
puts ChatChannel.new(nil, "{\"channel\":\"ChatChannel\"}", {}).class rescue puts "needs connection"

# identifier 的形状
require "json"
id = { channel: "ChatChannel", room: 1 }.to_json
puts id
puts ActiveSupport::JSON.decode(id)["channel"].safe_constantize

# 重复订阅会被忽略（模拟）
# conn.subscriptions.add(identifier: id)
# conn.subscriptions.add(identifier: id)   # 第二次 no-op
puts ActionCable::Channel::Base.instance_method(:subscribe_to_channel).source_location.inspect
```

最后一行给出钩子的真实位置，方便对照 `run_callbacks` 的调用点。

<details markdown="1">
<summary>English</summary>

The probe shows the identifier shape, that it constantizes to the channel class, and where `subscribe_to_channel` lives, which is the anchor for the callback order.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 订阅没触发 `subscribed` | 类名与 identifier 不匹配 | 检查客户端 `channel:` 字符串 |
| 客户端一直"连接中" | 没收到确认 | 检查 `subscribed` 是否抛错（`ensure_confirmation_sent` 之前） |
| 断线后仍收到广播 | 没 `stop_all_streams` | 在 `unsubscribed` 里清理 |
| 同一 room 重复订阅 | identifier 相同 | 客户端复用订阅，或服务端用不同参数 |
| 任意类被实例化 | 绕过了 `Base > klass` 检查 | 不要自己 `constantize` 客户端输入 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| `subscribed` never runs | Identifier/class mismatch | Check the client's `channel:` string |
| Client stuck connecting | No confirmation | Check for raises before `ensure_confirmation_sent` |
| Broadcasts after disconnect | Missing `stop_all_streams` | Clean up in `unsubscribed` |
| Duplicate subscriptions per room | Same identifier | Reuse the subscription, or vary parameters |
| Arbitrary classes instantiated | Bypassing the `Base > klass` check | Never `constantize` client input yourself |

</details>

## 参考

- `actioncable` 8.1.3：`lib/action_cable/connection/subscriptions.rb`（`add`、`remove`、`perform_action`）、`lib/action_cable/channel/base.rb`（`subscribe_to_channel`、`unsubscribe_from_channel`、`subscribed`/`unsubscribed`）、`lib/action_cable/channel/streams.rb`（`stop_all_streams`）。
- [连接与广播](/posts/actioncable-connection-channel/) · [Callbacks](/posts/activesupport-callbacks/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actioncable/lib/action_cable/connection/subscriptions.rb` | L33 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/connection/subscriptions.rb#L33) |
| `actioncable/lib/action_cable/connection/subscriptions.rb` | L33-L49 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/connection/subscriptions.rb#L33-L49) |
| `actioncable/lib/action_cable/connection/subscriptions.rb` | L60 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/connection/subscriptions.rb#L60) |
| `actioncable/lib/action_cable/channel/base.rb` | L199 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/channel/base.rb#L199) |
| `actioncable/lib/action_cable/channel/base.rb` | L199-L207 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/channel/base.rb#L199-L207) |
| `actioncable/lib/action_cable/channel/base.rb` | L211-L217 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/channel/base.rb#L211-L217) |
| `actioncable/lib/action_cable/channel/streams.rb` | L137 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/channel/streams.rb#L137) |

<!-- source-index:end -->
