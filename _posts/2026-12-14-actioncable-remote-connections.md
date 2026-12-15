---
title: "远程断开：一条内部广播，跨所有服务器"
date: 2026-12-14 19:20:00 -0600
categories: [rails, internals]
tags: [rails, actioncable, remote-connections, internal-channel, disconnect, reconnect, pubsub]
description: >-
  remote_connections.where(current_user: u).disconnect 不是"找到连接对象"，而是往内部频道广播一条
  disconnect 消息——所有服务器都订阅它，各自关闭本机的匹配连接。这就是它能跨进程的原因。
---

> 素材：`actioncable` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[连接认证](/posts/actioncable-connection-authorization/)（`identified_by` 是前提）、[广播路径](/posts/actioncable-broadcasting/)（pubsub 机制）。

"踢掉某个用户的连接"看起来应该遍历连接表，实际不是：Rails 用**内部频道**广播一条命令，
让每台服务器各自关闭自己本地匹配的连接。明白这一点，就不会问"为什么多机部署也能断开"。

## TL;DR

- `ActionCable.server.remote_connections` 返回 `RemoteConnections`（`actioncable/lib/action_cable/remote_connections.rb:34`）。
- `where(identifier)`（`:38`）返回一个 `RemoteConnection`，它 include 了 `Connection::Identification` 与 `InternalChannel`。
- `disconnect(reconnect: true)`（`:58`）**只做一件事**：`server.broadcast internal_channel, { type: "disconnect", reconnect: }`。
- 每台服务器的 `Connection` 都订阅自己的内部频道；收到消息就按 `identifier` 匹配并关闭本机连接。
- **`where` 的 key 必须是 `identified_by` 声明过的字段**，否则 `InvalidIdentifiersError`。
- `reconnect:` 控制客户端是否自动重连——`disconnect(reconnect: false)` 才是"永久踢掉"。

<details>
<summary>English</summary>

Remote disconnection is not a lookup: `where(...).disconnect` broadcasts a command on an internal channel that every server subscribes to, and each closes its own matching connections. The keys must be declared with `identified_by`, and `reconnect: false` is what makes the disconnect stick.

</details>

## 一、where 与 disconnect

```ruby
# actioncable/lib/action_cable/remote_connections.rb:34-40 / :53-60
def initialize(server)
  @server = server
end

def where(identifier)
  RemoteConnection.new(server, identifier)
end

def disconnect(reconnect: true)
  server.broadcast internal_channel, { type: "disconnect", reconnect: reconnect }
end
```

源码：`actioncable/lib/action_cable/remote_connections.rb:34-40`。

| 方法 | 作用 |
| --- | --- |
| `where(current_user: user)` | 构造 `RemoteConnection`，并把 `@current_user` 设成对象 |
| `disconnect` | 广播内部频道消息 |
| `reconnect:` | 传给客户端，决定是否自动重连 |

`RemoteConnection#identifiers` 被 `redefine_method` 重定义为 `server.connection_identifiers`（`Connection::Identification` 提供），
所以**广播出去的消息里带的是"身份名 + 值"**，而不是连接 id。

<details markdown="1">
<summary>English</summary>

`where` builds a `RemoteConnection` holding the identifier values and `disconnect` broadcasts `{type: "disconnect", reconnect:}`; identifiers are the declared names, not connection ids.

</details>

## 二、为什么能跨服务器

```ruby
# remote_connections.rb:55-58（class RemoteConnection）
def disconnect(reconnect: true)
  server.broadcast internal_channel, { type: "disconnect", reconnect: reconnect }
end
```

源码：`actioncable/lib/action_cable/remote_connections.rb:55-58`。

内部频道由 `InternalChannel` concern 提供，名字里带**服务器标识**（每个 server 一个），但广播走的是同一个 pubsub：

```text
[Server A] --broadcast--> [pubsub] --> [Server A, Server B, Server C] 各自的 internal channel
```

每个 server 的 `Connection` 在建立时订阅自己的内部频道；收到 `disconnect` 后，用收到的 identifier 与本机连接的 identifier 比较，
命中就关 socket。所以：

- **不要求连接在本机**——这正是多 worker / 多机部署能工作的原因；
- **依赖 adapter 跨进程**（[async 只能单进程](/posts/actioncable-connection-channel/)）——这是它的隐性前提；
- 广播是**幂等**的：重复调用只是再发一次。

<details>
<summary>English</summary>

The internal channel is per server but rides the shared pubsub, so every server receives the command and closes the matching local connections. It therefore needs a cross-process adapter and is idempotent.

</details>

## 三、identifier 的约束

```ruby
# remote_connections.rb:64-70
def set_identifier_instance_vars(ids)
  raise InvalidIdentifiersError unless valid_identifiers?(ids)
  ids.each { |k, v| instance_variable_set("@#{k}", v) }
```

源码：`actioncable/lib/action_cable/remote_connections.rb:64-70`。

三个约束：

1. **key 必须是 `identified_by` 声明过的**（`valid_identifiers?` 校验）；
2. **值是"可比较的"**：对象在广播前会被序列化（通常 GID），所以传 ActiveRecord 对象即可，但自定义类要能 `to_param`/GID；
3. **部分匹配**：只给 `current_user` 就断开该用户所有连接；想精确到某个 tab 需要自己再加一个 identifier。

<details markdown="1">
<summary>English</summary>

Keys must be declared identifiers, values must serialize comparably, and partial matching means "all connections for this user" unless you add a finer identifier.

</details>

## 四、验证

```ruby
# remote_probe.rb —— bin/rails runner
user = User.first
remote = ActionCable.server.remote_connections

rc = remote.where(current_user: user)
puts rc.class                                  # ActionCable::RemoteConnections::RemoteConnection
puts rc.identifiers.inspect                    # [:current_user]

# 非法 identifier
begin
  remote.where(nope: 1)
rescue ActionCable::RemoteConnections::RemoteConnection::InvalidIdentifiersError
  puts "invalid identifier rejected"
end

# 真正断开（需要连接存在）
rc.disconnect(reconnect: false)
```

第三段是"永久断开"的写法；`reconnect: true`（默认）会让客户端重连，效果通常看不到。

<details>
<summary>English</summary>

The probe shows the remote connection object, identifier validation, and a permanent disconnect with `reconnect: false`.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 断开后客户端又连上 | 默认 `reconnect: true` | 传 `reconnect: false` |
| `InvalidIdentifiersError` | 用了未声明的 key | 在 Connection 里 `identified_by` |
| 多机环境断不掉 | adapter 是 `async` | 换 redis/postgresql |
| 想只断某个标签页 | identifier 太粗 | 加一个 per-connection 的 identifier |
| 断开没有日志 | 默认不打日志 | 在 Connection 的 `disconnect` 里记录 |

<details>
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Client reconnects after disconnect | Default `reconnect: true` | Pass `reconnect: false` |
| `InvalidIdentifiersError` | Undeclared key | `identified_by` it |
| Multi-host disconnect fails | `async` adapter | Use redis/postgresql |
| Want to kill one tab only | Identifier too coarse | Add a per-connection identifier |
| No log on disconnect | Nothing logs by default | Log in `disconnect` |

</details>

## 参考

- `actioncable` 8.1.3：`lib/action_cable/remote_connections.rb`（`where`、`RemoteConnection#disconnect`、`set_identifier_instance_vars`）、`lib/action_cable/connection/internal_channel.rb`、`lib/action_cable/connection/identification.rb`。
- [连接认证](/posts/actioncable-connection-authorization/) · [连接与广播](/posts/actioncable-connection-channel/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actioncable/lib/action_cable/remote_connections.rb` | L34 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/remote_connections.rb#L34) |
| `actioncable/lib/action_cable/remote_connections.rb` | L34-L40 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/remote_connections.rb#L34-L40) |
| `actioncable/lib/action_cable/remote_connections.rb` | L55-L58 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/remote_connections.rb#L55-L58) |
| `actioncable/lib/action_cable/remote_connections.rb` | L64-L70 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/remote_connections.rb#L64-L70) |

<!-- source-index:end -->
