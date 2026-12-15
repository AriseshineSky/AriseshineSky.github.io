---
title: "测试 Action Cable：subscribe、perform 与三个断言"
date: 2026-12-14 19:25:00 -0600
categories: [rails, internals]
tags: [rails, actioncable, testing, channel-test-case, connection-test-case, assertions]
description: >-
  Channel::TestCase 用一个 stub connection 建订阅：subscribe 造出 channel 实例并跑 subscribe_to_channel，
  perform 派发动作，assert_broadcasts / assert_has_stream 检查副作用。连接侧另有 Connection::TestCase。
---

> 素材：`actioncable` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[Channel 生命周期](/posts/actioncable-channel-lifecycle/)（`subscribe_to_channel`）、[广播路径](/posts/actioncable-broadcasting/)（流名）、[连接认证](/posts/actioncable-connection-authorization/)。

Action Cable 的测试分两侧：**channel 侧**（订阅后做了什么）与 **connection 侧**（谁能连上）。
Rails 各给了一个 TestCase，核心区别是前者用 stub connection，后者真的跑 `connect` 回调。

## TL;DR

- `Channel::TestCase#subscribe(params)`（`actioncable/lib/action_cable/channel/test_case.rb:249`）：建 `stub_connection`、实例化 channel、**include `ChannelStub`**、调 `subscribe_to_channel`。
- `perform(action, data)`（`:266`）：必须先 `subscribe`，它把 `action` 合进 data 再 `perform_action`。
- `transmissions`（`:270`）：只取 `transmit` 直接发出的消息（不含广播）。
- 断言三件：`assert_broadcasts`（`:278`，参数可传对象，内部走 `broadcasting_for`）、`assert_has_stream`（`:304`）、`assert_no_streams`（`:293`）。
- `assert_has_stream_for(object)`（`:315`）是 `assert_has_stream(broadcasting_for(object))` 的简写。
- `Connection::TestCase` 提供 `connect(path, **params)`（`:192`）与 `cookies`（`:212`），用于测认证与拒绝。

<details>
<summary>English</summary>

Channel tests build a stub connection, instantiate the channel and run `subscribe_to_channel`; `perform` dispatches actions; assertions cover broadcasts, streams and transmissions. Connection tests run the real `connect` callbacks with `cookies` and `connect`.

</details>

## 一、subscribe 做了什么

```ruby
# actioncable/lib/action_cable/channel/test_case.rb:249-257
def subscribe(params = {})
  @connection ||= stub_connection
  @subscription = self.class.channel_class.new(connection, CHANNEL_IDENTIFIER, params.with_indifferent_access)
  @subscription.singleton_class.include(ChannelStub)
  @subscription.subscribe_to_channel
  @subscription
end
```

源码：`actioncable/lib/action_cable/channel/test_case.rb:249-257`。

四步：

1. **`stub_connection`**：一个不连网络的假连接（记录 `transmissions`）；
2. **`params.with_indifferent_access`**：符号/字符串键都能读；
3. **`singleton_class.include(ChannelStub)`**：让 channel 的 `transmit` 落到 stub 上，而不是真的写 socket；
4. **`subscribe_to_channel`**：走真实生命周期（回调 → `subscribed` → 拒绝检查 → 确认）。

所以测试里 `stream_from`/`reject_subscription` 的行为与生产一致，**只有传输层被替换**。

<details markdown="1">
<summary>English</summary>

The stub connection records transmissions, params are indifferent-access, `ChannelStub` redirects `transmit`, and the real lifecycle still runs — only the transport is replaced.

</details>

## 二、perform 与 transmissions

```ruby
# :266-275
def perform(action, data = {})
  check_subscribed!
  subscription.perform_action(data.stringify_keys.merge("action" => action.to_s))
end

def transmissions
  connection.transmissions.filter_map { |data| data["message"] }
end
```

源码：`actioncable/lib/action_cable/channel/test_case.rb:266-275`。

两个要点：

- **必须先 subscribe**（`check_subscribed!` 失败会直接报错）——它模拟"客户端先订阅再发动作"；
- **`transmissions` 只含 `transmit` 的内容**，广播（`broadcast_to`）不在里面——那要用 `assert_broadcasts`。

```ruby
class ChatChannelTest < ActionCable::Channel::TestCase
  test "speaks on perform" do
    subscribe room: 1
    perform :speak, message: "hi"
    assert_equal ["hi"], transmissions
  end
end
```

<details markdown="1">
<summary>English</summary>

`perform` requires a prior subscribe and dispatches through `perform_action`; `transmissions` only contains `transmit` payloads, while broadcasts are asserted separately.

</details>

## 三、三个断言

```ruby
# :278 / :293 / :304 / :315
def assert_broadcasts(stream_or_object, *args)
def assert_no_streams
def assert_has_stream(stream)
def assert_has_stream_for(object)
```

源码：`actioncable/lib/action_cable/channel/test_case.rb:278`。

| 断言 | 检查什么 | 典型用法 |
| --- | --- | --- |
| `assert_broadcasts` | 某流上广播了几条 | `assert_broadcasts(chat, 1)` |
| `assert_no_streams` | 没开任何流 | 验证 `reject_subscription` 生效 |
| `assert_has_stream` | 订阅了某个流 | `assert_has_stream "chat:1"` |
| `assert_has_stream_for` | 订阅了某对象的流 | `assert_has_stream_for chat` |

`assert_broadcasts` 的参数可以是**对象**，因为 TestCase 覆写了它（`:278`）并用 `broadcasting_for` 换算——
这也是 [广播路径](/posts/actioncable-broadcasting/)里强调"两端共用同一个函数"的测试侧收益。

<details markdown="1">
<summary>English</summary>

Broadcast assertions accept objects because the test case converts them with `broadcasting_for`; stream assertions cover the subscription side, and `assert_no_streams` is the rejection check.

</details>

## 四、connection 侧测试

```ruby
# action_cable/connection/test_case.rb:192 / :212
def connect(path = ActionCable.server.config.mount_path, **request_params)
def cookies
```

源码：`actioncable/lib/action_cable/connection/test_case.rb:192`。

它比 channel 测试更"真"：`connect` 会跑认证回调，`cookies` 让你预置 cookie。
于是"拒绝"可以断言：

```ruby
class ConnectionTest < ActionCable::Connection::TestCase
  test "rejects without user" do
    assert_reject_connection { connect }
  end

  test "identifies with user" do
    cookies.signed[:user_id] = users(:alice).id
    connect
    assert_equal users(:alice), connection.current_user
  end
end
```

`assert_reject_connection` 期望的是 `reject_unauthorized_connection` 抛出的 `UnauthorizedError`——所以 [连接认证](/posts/actioncable-connection-authorization/)里"必须 raise"的结论在测试里也能被验证。

<details>
<summary>English</summary>

`Connection::TestCase` runs the real `connect` callbacks with preset `cookies`, so rejection and identification can both be asserted, including `assert_reject_connection`.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| `perform` 报未订阅 | 忘了先 `subscribe` | 先订阅再动作 |
| 断言广播为 0 | 广播走的是 `broadcast_to` | 用 `assert_broadcasts` 而不是 `transmissions` |
| 对象流名对不上 | 直接传字符串 | 传对象，让 test case 换算 |
| 连接测试拿不到 cookie | 没预置 | `cookies.signed[...] = ...` |
| 拒绝测试不过 | 用了 `return` 而非 raise | 改 `reject_unauthorized_connection` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| `perform` complains about not subscribing | Forgot `subscribe` | Subscribe first |
| Broadcast assertion is zero | Broadcasts aren't transmissions | Use `assert_broadcasts` |
| Stream name mismatch | Passed a string | Pass the object |
| No cookie in connection tests | Not preset | Set `cookies.signed[...]` |
| Rejection test fails | Used `return` | Raise via the helper |

</details>

## 参考

- `actioncable` 8.1.3：`lib/action_cable/channel/test_case.rb`（`subscribe`、`perform`、`transmissions`、`assert_*`）、`lib/action_cable/connection/test_case.rb`（`connect`、`cookies`）、`lib/action_cable/test_helper.rb`。
- [Channel 生命周期](/posts/actioncable-channel-lifecycle/) · [广播路径](/posts/actioncable-broadcasting/) · [连接认证](/posts/actioncable-connection-authorization/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actioncable/lib/action_cable/channel/test_case.rb` | L249 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/channel/test_case.rb#L249) |
| `actioncable/lib/action_cable/channel/test_case.rb` | L249-L257 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/channel/test_case.rb#L249-L257) |
| `actioncable/lib/action_cable/channel/test_case.rb` | L266-L275 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/channel/test_case.rb#L266-L275) |
| `actioncable/lib/action_cable/channel/test_case.rb` | L278 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/channel/test_case.rb#L278) |
| `actioncable/lib/action_cable/connection/test_case.rb` | L192 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/connection/test_case.rb#L192) |

<!-- source-index:end -->
