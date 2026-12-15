---
title: "连接认证：connect 里能拿到什么，以及拒绝的唯一正确方式"
date: 2026-12-14 19:15:00 -0600
categories: [rails, internals]
tags: [rails, actioncable, authentication, connection, cookies, warden, unauthorized]
description: >-
  ActionCable 的认证发生在 connect：那时 request 与 cookies 已可用（从握手 env 构造的 ActionDispatch::Request）。
  拒绝不能 return，而要 raise —— reject_unauthorized_connection 抛 UnauthorizedError 关掉 socket。
---

> 素材：`actioncable` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[连接与广播](/posts/actioncable-connection-channel/)（Connection 对象）、[Channel 生命周期](/posts/actioncable-channel-lifecycle/)（订阅阶段的拒绝）。

WebSocket 没有"重定向到登录页"这回事：握手一旦升级，就是一条长连接。所以认证必须在 `connect` 里做完，
而且拒绝的方式只有一种——**抛异常**。这一篇讲清 `connect` 里能拿到什么、以及为什么 `return` 不管用。

## TL;DR

- `connect` 是 `Connection::Base` 的生命周期钩子，在 `Server#call` 里被调用（[连接那篇](/posts/actioncable-connection-channel/)）。
- 那时 **`request` 与 `cookies` 已经可用**：`request` 由握手 `env` 构造成 `ActionDispatch::Request`（`actioncable/lib/action_cable/connection/base.rb:178`），`cookies` 是它的 `cookie_jar`（`:187`）。
- 认证通常从 `cookies`（或 `request.env["warden"]`）取当前用户，然后 `identified_by :current_user` 声明身份。
- **拒绝必须 `reject_unauthorized_connection`**（`actioncable/lib/action_cable/connection/authorization.rb:10`）：它 `raise UnauthorizedError`，由框架关闭 socket。
- `return` / `return false` 不会阻止连接建立——`connect` 的返回值被忽略。
- 一旦身份确定，`RemoteConnections.where(current_user: ...)` 才能找到它（[远程断开](/posts/actioncable-remote-connections/)）。

<details>
<summary>English</summary>

`connect` runs inside `Server#call`; by then `request` and `cookies` exist (built from the handshake env), so authentication reads the session there and declares identity with `identified_by`. Rejection must raise via `reject_unauthorized_connection` — returning does nothing because the return value is ignored.

</details>

## 一、connect 里能用的东西

```ruby
# actioncable/lib/action_cable/connection/base.rb:176-189
def request # :doc:
  @request ||= begin
    environment = Rails.application.env_config.merge(env) if defined?(Rails.application) && Rails.application
    ActionDispatch::Request.new(environment || env)
  end
end

def cookies # :doc:
  request.cookie_jar
end
```

源码：`actioncable/lib/action_cable/connection/base.rb:176-189`。

两个要点：

1. **`request` 是懒建的 `ActionDispatch::Request`**，由握手 `env`（加上宿主应用的 `env_config`）构造；
2. **`cookies` 就是它的 `cookie_jar`**——所以 `cookies.signed[:session_id]`、`cookies.encrypted[...]` 都能用。

这也意味着：**任何依赖 Rack 中间件的认证信息**（Devise 的 `env["warden"]`、自定义的 `current_user`）在这里都能读到，
因为握手请求走的就是完整的中间件栈。

<details markdown="1">
<summary>English</summary>

`request` is lazily built from the handshake env merged with the app's `env_config`, and `cookies` is its cookie jar, so signed/encrypted cookies and middleware-provided auth (warden) are all available.

</details>

## 二、典型写法

```ruby
# app/channels/application_cable/connection.rb
module ApplicationCable
  class Connection < ActionCable::Connection::Base
    identified_by :current_user

    def connect
      self.current_user = find_verified_user
    end

    private

    def find_verified_user
      if (user = User.find_by(id: cookies.encrypted[:user_id]))
        user
      elsif (env = request.env["warden"]&.user)
        env
      else
        reject_unauthorized_connection
      end
    end
  end
end
```

三个结构点：

| 位置 | 作用 |
| --- | --- |
| `identified_by :current_user` | 声明身份字段（也是远程断开的检索键） |
| `connect` | 唯一的认证时机 |
| `reject_unauthorized_connection` | 拒绝并关闭 |

`identified_by` 生成 `current_user` 读写方法，并把名字登记进 `identifiers`——**这是 `RemoteConnections.where` 能工作的前提**。

<details markdown="1">
<summary>English</summary>

`identified_by` declares the identity (and the lookup key for remote disconnects), `connect` is the only authentication point, and rejection raises.

</details>

## 三、拒绝为什么必须 raise

```ruby
# actioncable/lib/action_cable/connection/authorization.rb:8-12
def reject_unauthorized_connection
  logger.error "An unauthorized connection attempt was rejected"
  raise UnauthorizedError
end
```

源码：`actioncable/lib/action_cable/connection/authorization.rb:8-12`。

`Server#call` 里 `connection_class.call.new(self, env).process`（[连接那篇](/posts/actioncable-connection-channel/)）：
`process` 会跑 `connect` 回调，异常由框架捕获并**关闭 socket**（发送 close frame）。

所以：

- `return` / `return false` → **连接照常建立**（返回值没人看）；
- `throw :abort` → 不行，这不是 `before_action` 的回调链；
- 只有 raise（或用 `reject_unauthorized_connection`）才真正断开。

一个实践细节：`reject_unauthorized_connection` 只记一条 error 日志就抛，**不含原因**。要区分"未登录"与"token 过期"，
得自己先 `logger.info` 再调它。

<details>
<summary>English</summary>

`process` runs the `connect` callbacks and the framework closes the socket when they raise; returning is ignored, so only an exception rejects. The helper logs one generic line, so log your own reason first if you need to distinguish causes.

</details>

## 四、验证

```ruby
# connection_auth_probe.rb —— bin/rails runner
conn = ApplicationCable::Connection.new(ActionCable.server, Rack::MockRequest.env_for("/cable"))
puts conn.respond_to?(:request, true)     # true（private）
puts conn.respond_to?(:cookies, true)     # true

# 拒绝的实现
puts ActionCable::Connection::Authorization.instance_method(:reject_unauthorized_connection).source_location.inspect
```

真实测试用 `ActionCable::Connection::TestCase`：

```ruby
class ConnectionTest < ActionCable::Connection::TestCase
  test "rejects without user" do
    assert_reject_connection { connect }
  end

  test "accepts with cookie" do
    cookies.encrypted[:user_id] = users(:alice).id
    connect
    assert_equal users(:alice), connection.current_user
  end
end
```

`cookies` 与 `connect` 都由 test case 提供（`actioncable/lib/action_cable/connection/test_case.rb:192`/`:212`）。

<details>
<summary>English</summary>

The probe shows the private `request`/`cookies` and the rejection implementation; real tests use `Connection::TestCase` with `cookies`, `connect` and `assert_reject_connection`.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 未登录也能连上 | `connect` 里 `return` 了 | 改 `reject_unauthorized_connection` |
| `cookies` 为空 | 浏览器未带 cookie（跨域/SameSite） | 检查握手域名与 SameSite |
| 拿不到 warden 用户 | 中间件未在握手路径生效 | 确认 `/cable` 走完整栈 |
| 远程断开找不到连接 | 没用 `identified_by` | 声明身份字段 |
| 拒绝原因不可见 | helper 只记通用日志 | 自己先记录原因 |

<details>
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Connected without auth | `return` used in `connect` | Use `reject_unauthorized_connection` |
| Cookies are empty | Browser didn't send them (cross-origin/SameSite) | Check handshake domain and SameSite |
| No warden user | Middleware not applied to `/cable` | Verify the full stack runs |
| Remote disconnect finds nothing | No `identified_by` | Declare the identity |
| Rejection reason invisible | The helper logs one generic line | Log your own reason first |

</details>

## 参考

- `actioncable` 8.1.3：`lib/action_cable/connection/base.rb`（`request`、`cookies`）、`lib/action_cable/connection/authorization.rb`（`reject_unauthorized_connection`）、`lib/action_cable/connection/identification.rb`。
- [连接与广播](/posts/actioncable-connection-channel/) · [Channel 生命周期](/posts/actioncable-channel-lifecycle/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actioncable/lib/action_cable/connection/base.rb` | L176-L189 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/connection/base.rb#L176-L189) |
| `actioncable/lib/action_cable/connection/base.rb` | L178 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/connection/base.rb#L178) |
| `actioncable/lib/action_cable/connection/authorization.rb` | L8-L12 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/connection/authorization.rb#L8-L12) |
| `actioncable/lib/action_cable/connection/authorization.rb` | L10 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/connection/authorization.rb#L10) |
| `actioncable/lib/action_cable/connection/test_case.rb` | L192 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/connection/test_case.rb#L192) |

<!-- source-index:end -->
