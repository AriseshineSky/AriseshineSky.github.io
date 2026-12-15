---
title: "入站邮件的安全：跳过 CSRF，只留两种认证"
date: 2026-12-14 16:20:00 -0600
categories: [rails, internals]
tags: [rails, actionmailbox, security, authentication, csrf, credentials, http-basic]
description: >-
  ActionMailbox 的 controller 继承 ActionController::Base，却显式 skip_forgery_protection——因为调用方不是浏览器。
  剩下的防线只有两样：HTTP Basic 共享密码，或 Mailgun 的签名校验；再加一道 ensure_configured 防误开。
---

> 素材：`actionmailbox` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[入库](/posts/actionmailbox-ingress-persistence/)（认证通过后发生什么）、[异常与 CSRF](/posts/actionpack-exceptions-csrf/)（CSRF 的一般机制）。

入站端点是"公网可达、无浏览器、无 session"的一类路由。它的安全模型和普通 controller 完全不同：
**CSRF 没有意义，认证靠共享密钥或签名**，剩下的靠薄薄一层配置检查。这一篇把这三层说清。

## TL;DR

- `ActionMailbox::BaseController < ActionController::Base`，但显式 **`skip_forgery_protection`**（`actionmailbox/app/controllers/action_mailbox/base_controller.rb:6`）——调用方是 SendGrid/Mailgun，不是浏览器。
- `before_action :ensure_configured`（`:8`）比较 `ActionMailbox.ingress` 与当前 controller 推导出的 ingress 名，不同就 `head :not_found`。
- 共享密码认证：`authenticate_by_password`（`:22`）用 **HTTP Basic**，密码来自 `credentials.dig(:action_mailbox, :ingress_password)` 或 `RAILS_INBOUND_EMAIL_PASSWORD`。
- Mailgun 走**签名**而不是密码：`Mailgun::Authenticator` 校验 `timestamp`/`token`/`signature`（`actionmailbox/app/controllers/action_mailbox/ingresses/mailgun/inbound_emails_controller.rb:60-75`）。
- `relay` 额外要求 `require_valid_rfc822_message`——它是"通用入口"，必须防脏数据。
- 没有 JWT、没有 CSRF token、没有 session：**认证强度完全取决于这条共享密码或签名密钥**。

<details markdown="1">
<summary>English</summary>

The base controller inherits from `ActionController::Base` but skips forgery protection, because callers are providers, not browsers. Security reduces to `ensure_configured` (the configured ingress must match), HTTP Basic with a shared password from credentials or env, or Mailgun's timestamp/token/signature check; the relay ingress additionally validates the RFC822 message. There is no session, no CSRF token, no JWT.

</details>

## 一、为什么跳过 CSRF

```ruby
# actionmailbox/app/controllers/action_mailbox/base_controller.rb:5-10
class BaseController < ActionController::Base
  skip_forgery_protection

  before_action :ensure_configured

  private
    def ensure_configured
```

源码：`actionmailbox/app/controllers/action_mailbox/base_controller.rb:5-10`。

CSRF 的前提是"浏览器会自动带上 cookie"。入站邮件的请求来自服务器端：
**没有 cookie、没有 session、没有同源页面**——CSRF token 既发不出也验不了。

跳过它之后，安全责任完全转移到认证上。这也意味着：**如果你把这个端点暴露给浏览器表单，就等于没有保护**。

<details markdown="1">
<summary>English</summary>

CSRF assumes a browser sending cookies automatically. Provider callbacks have no cookies, session or same-origin page, so the token mechanism cannot work; skipping it moves all responsibility onto authentication.

</details>

## 二、ensure_configured：防误开

```ruby
# :12-18
def ensure_configured
  unless ActionMailbox.ingress == ingress_name
    head :not_found
  end
end

def ingress_name
  self.class.name.remove(/\AActionMailbox::Ingresses::/, /::InboundEmailsController\z/).underscore.to_sym
end
```

源码：`actionmailbox/app/controllers/action_mailbox/base_controller.rb:12-18`。

`ActionMailbox.ingress` 是全局配置（`actionmailbox/lib/action_mailbox.rb:20` 的 `mattr_accessor`），默认 `nil`。
所以**不配置就一律 404**：即使路由存在，端点也不响应。这一层的意义是"防止你把五个 ingress 全部暴露"——
同一时间只启用一个，攻击面从 5 降到 1。

<details markdown="1">
<summary>English</summary>

`ActionMailbox.ingress` is a global setting defaulting to nil; unless it matches the current controller's derived name, the endpoint returns 404. That keeps only one ingress reachable at a time.

</details>

## 三、两种认证

```ruby
# :22-32
def authenticate_by_password
  if password.present?
    http_basic_authenticate_or_request_with name: "actionmailbox", password: password, realm: "Action Mailbox"
  else
    raise ArgumentError, "Missing required ingress credentials"
  end
end

def password
  Rails.application.credentials.dig(:action_mailbox, :ingress_password) || ENV["RAILS_INBOUND_EMAIL_PASSWORD"]
end
```

源码：`actionmailbox/app/controllers/action_mailbox/base_controller.rb:22-32`。

| ingress | 认证方式 | 实现 |
| --- | --- | --- |
| SendGrid / Postmark / relay | HTTP Basic 共享密码 | `authenticate_by_password` |
| Mailgun | 签名（timestamp + token + signature） | `Mailgun::Authenticator` |

```ruby
# actionmailbox/app/controllers/action_mailbox/ingresses/mailgun/inbound_emails_controller.rb:60-75
def authenticate
  head :unauthorized unless authenticated?
end

def authenticated?
  if key.present?
    Authenticator.new(key: key, timestamp: params.require(:timestamp), token: params.require(:token), signature: params.require(:signature)).authenticated?
  else
    raise ArgumentError, <<~MESSAGE.squish
      Missing required Mailgun Signing key. ...
```

两处对比很有意思：

- **密码方案**：一个共享字符串，简单但无法防重放（Basic 头可以被抓包重放，靠 TLS 兜）；
- **签名方案**：校验时间戳与 HMAC，**能防重放**——所以 Mailgun 用它。

`relay` 是自建入口（"我自己转发进来"），所以它既用密码，又额外 `require_valid_rfc822_message` 校验内容。

<details markdown="1">
<summary>English</summary>

Basic password for providers without signing (and for the self-hosted relay), Mailgun's HMAC over timestamp/token/signature for replay resistance, plus RFC822 validation on the relay because it accepts arbitrary sources.

</details>

## 四、验证

```ruby
# ingress_security_probe.rb —— bin/rails runner
puts ActionMailbox.ingress.inspect                 # 默认 nil → 所有端点 404

# 模拟配置
ActionMailbox.ingress = :relay
puts ActionMailbox::Ingresses::Relay::InboundEmailsController.name

# 密码来源
puts Rails.application.credentials.dig(:action_mailbox, :ingress_password).present?
puts ENV["RAILS_INBOUND_EMAIL_PASSWORD"].present?
```

第一行是最重要的检查：**默认配置下端点不可用**，部署后才显式启用一个。
生产环境应确认 `ActionMailbox.ingress` 与真实使用的服务一致，否则要么 404 要么暴露多余入口。

<details markdown="1">
<summary>English</summary>

The probe shows the default nil ingress (everything 404), what enabling one looks like, and where the password comes from. Verifying that production enables exactly the provider in use is the main operational check.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 端点一直 404 | `ActionMailbox.ingress` 没配或配错 | 设为 `:relay`/`:sendgrid` 等 |
| 401 循环 | 密码不匹配 | 检查 credentials 与 provider 侧配置 |
| 收到伪造邮件 | 用了 relay 且密码泄露 | 轮换密码、限制来源 IP、优先用签名型 ingress |
| 五个入口都能访问 | `ensure_configured` 被绕过 | 别自定义 controller 跳过 before_action |
| CSRF 告警 | 有人给端点加了 `protect_from_forgery` | 保持 skip，改用认证 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Endpoint always 404 | Ingress not configured | Set it to the provider in use |
| 401 loops | Password mismatch | Check credentials on both sides |
| Forged inbound mail | Relay password leaked | Rotate, restrict IPs, prefer signing ingresses |
| All five endpoints reachable | `ensure_configured` bypassed | Don't override the before_action |
| CSRF warnings | Someone re-enabled protection | Keep it skipped; rely on auth |

</details>

## 参考

- `actionmailbox` 8.1.3：`app/controllers/action_mailbox/base_controller.rb`（`skip_forgery_protection`、`ensure_configured`、`authenticate_by_password`）、`app/controllers/action_mailbox/ingresses/{sendgrid,postmark,relay,mailgun}/inbound_emails_controller.rb`、`lib/action_mailbox.rb`（`ingress`）。
- [异常与 CSRF](/posts/actionpack-exceptions-csrf/) · [入库](/posts/actionmailbox-ingress-persistence/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actionmailbox/app/controllers/action_mailbox/base_controller.rb` | L5-L10 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/app/controllers/action_mailbox/base_controller.rb#L5-L10) |
| `actionmailbox/app/controllers/action_mailbox/base_controller.rb` | L6 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/app/controllers/action_mailbox/base_controller.rb#L6) |
| `actionmailbox/app/controllers/action_mailbox/base_controller.rb` | L12-L18 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/app/controllers/action_mailbox/base_controller.rb#L12-L18) |
| `actionmailbox/app/controllers/action_mailbox/base_controller.rb` | L22-L32 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/app/controllers/action_mailbox/base_controller.rb#L22-L32) |
| `actionmailbox/app/controllers/action_mailbox/ingresses/mailgun/inbound_emails_controller.rb` | L60-L75 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/app/controllers/action_mailbox/ingresses/mailgun/inbound_emails_controller.rb#L60-L75) |
| `actionmailbox/lib/action_mailbox.rb` | L20 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/lib/action_mailbox.rb#L20) |

<!-- source-index:end -->
