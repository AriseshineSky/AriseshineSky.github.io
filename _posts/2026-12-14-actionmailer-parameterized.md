---
title: "参数化 mailer：with(...) 返回的是另一个代理"
date: 2026-12-14 18:45:00 -0600
categories: [rails, internals]
tags: [rails, actionmailer, parameterized, with, message-delivery, job-serialization]
description: >-
  UserMailer.with(user: u) 返回的不是 mailer 而是 Parameterized::Mailer；它的 method_missing 再产出一个
  Parameterized::MessageDelivery 子类，参数因此进入序列化 payload。两层代理，各自只做一件事。
---

> 素材：`actionmailer` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[MessageDelivery 的三种结局](/posts/actionmailer-message-delivery/)（第一层代理）、[perform_later](/posts/activejob-perform-later/)（job 参数序列化）。

参数化 mailer（`with(...)`）解决的是"同一封邮件、不同上下文"（多租户、多语言、多品牌）。
它的实现方式很"Rails"：**再加一层代理**，把 params 从方法参数里挪到实例状态，从而能跨 job 传递。

## TL;DR

- `UserMailer.with(user: u)`（`actionmailer/lib/action_mailer/parameterized.rb:106`）返回 `Parameterized::Mailer`——**不是 mailer 实例**。
- 它的 `method_missing`（`:117`）在方法属于 `action_methods` 时返回 `Parameterized::MessageDelivery.new(mailer, method, params, ...)`。
- `Parameterized::MessageDelivery < ActionMailer::MessageDelivery`（`:130`），所以 `deliver_now`/`deliver_later`/`processed?` 全部沿用。
- `params` 在 `included do` 里定义为 `@params ||= {}`（`:92-98`），mailer 实例方法里可直接读 `params`。
- `with` 的参数**会进入 job 的序列化 payload**（因为它在 job 参数里），所以必须是可序列化的。
- 链式：`with(...).welcome` 拿到的是第二个代理；再 `deliver_later` 才入队。

<details markdown="1">
<summary>English</summary>

`with(params)` returns a `Parameterized::Mailer` whose `method_missing` yields a `Parameterized::MessageDelivery` (a subclass), so params live on the instance and travel through the job payload. Everything else — delivery, `processed?`, enqueueing — is inherited unchanged.

</details>

## 一、两层代理

```ruby
# actionmailer/lib/action_mailer/parameterized.rb:89-110
module Parameterized
  extend ActiveSupport::Concern

  included do
    attr_writer :params

    def params
      @params ||= {}
    end
  end

  module ClassMethods
    def with(params)
      ActionMailer::Parameterized::Mailer.new(self, params)
    end
  end
```

源码：`actionmailer/lib/action_mailer/parameterized.rb:89-110`。

```ruby
# :111-125
class Mailer # :nodoc:
  def initialize(mailer, params)
    @mailer, @params = mailer, params
  end

  private
    def method_missing(method_name, ...)
      if @mailer.action_methods.include?(method_name.name)
        ActionMailer::Parameterized::MessageDelivery.new(@mailer, method_name, @params, ...)
      else
        super
      end
    end
```

源码：`actionmailer/lib/action_mailer/parameterized.rb:111-125`。

| 层 | 对象 | 职责 |
| --- | --- | --- |
| 1 | `Parameterized::Mailer` | 持有 `(mailer 类, params)`，等 action 名 |
| 2 | `Parameterized::MessageDelivery` | 继承第一层代理，多带 `params` |

所以 `UserMailer.with(...).welcome` 得到的是**第二个代理**，它和普通 `UserMailer.welcome` 返回的类型不同（子类），但接口相同。

<details markdown="1">
<summary>English</summary>

Layer one holds the mailer class and params and waits for an action; layer two is a subclass of the normal delivery proxy carrying those params, so the interface is identical.

</details>

## 二、params 怎么进 job

`Parameterized::MessageDelivery` 的构造会把 `params` 存到实例，`deliver_later` 入队时把它作为 job 参数之一（`params:` 字段），
所以：

```ruby
UserMailer.with(tenant: "acme").welcome(user).deliver_later
# MailDeliveryJob 的参数里包含 params: {tenant: "acme"}
```

三个后果：

1. **params 必须可序列化**（GlobalID、基本类型；不要传 Proc/IO）；
2. **params 会随 job 存进后端**，敏感信息要谨慎（密钥、token 不应放进去）；
3. **params 在 job 执行时才恢复**，所以"入队后修改 params"不会影响已入队的邮件。

这与 [普通 MessageDelivery 的限制](/posts/actionmailer-message-delivery/)一致：**只有参数会旅行**，message 本身不会。

<details markdown="1">
<summary>English</summary>

Params become part of the job payload, so they must be serialisable, they are stored in the backend (mind secrets), and later mutations don't affect queued jobs.

</details>

## 三、与 preview 的关系

`ActionMailer::Preview#call` 支持 `new(params)`（[预览那篇](/posts/actionmailer-preview-interceptors/)），
而 preview 类通常是 `UserMailerPreview < ActionMailer::Preview`，它的实例方法可以直接写：

```ruby
class UserMailerPreview < ActionMailer::Preview
  def welcome
    UserMailer.with(tenant: "demo").welcome(User.first)
  end
end
```

也就是说 **preview 不走 `with` 的代理**——它在 preview 方法里自己调 mailer，返回 `MessageDelivery`（第二层），`call` 再取 `message`。
这条路径能工作，是因为 `Parameterized::MessageDelivery` 仍然是 `ActionMailer::MessageDelivery` 的子类。

<details markdown="1">
<summary>English</summary>

Previews can call `with(...)` themselves; because the parameterized delivery is a `MessageDelivery` subclass, `Preview#call`'s `message` works unchanged.

</details>

## 四、验证

```ruby
# parameterized_probe.rb —— bin/rails runner
p1 = UserMailer.with(tenant: "acme")
puts p1.class                              # ActionMailer::Parameterized::Mailer

m = p1.welcome
puts m.class                               # ActionMailer::Parameterized::MessageDelivery
puts m.is_a?(ActionMailer::MessageDelivery) # true（子类）
puts m.processed?.inspect                  # nil（还没渲染）

# mailer 实例里能读 params
class TenantMailer < ActionMailer::Base
  def welcome
    mail(to: "a@b.com", subject: "for #{params[:tenant]}")
  end
end
puts TenantMailer.with(tenant: "acme").welcome.subject   # "for acme"
```

第三行是"接口兼容"的关键：**子类可以直接当父类用**，所以 `deliver_now`/`deliver_later` 不需要特判。

<details markdown="1">
<summary>English</summary>

The probe shows both proxy layers, that the second is a `MessageDelivery` subclass, and that `params` is readable inside the mailer method.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| `params` 为 nil | 没用 `with`，或同名方法冲突 | 检查调用链 |
| 入队报序列化错 | params 里有 Proc/IO | 只传基本类型与 GlobalID |
| 改了 params 旧 job 没变 | 参数已序列化 | 重新入队 |
| preview 里 params 不生效 | 直接在 preview 里 `new` 了 mailer | 用 `with(...)` |
| 想给整类设默认上下文 | 每次都要 `with` | 在 `default` 或用 concern 包一层 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| `params` is nil | Called without `with`, or a method collision | Check the chain |
| Serialisation error on enqueue | Proc/IO in params | Pass primitives and GlobalIDs |
| Old jobs ignore new params | Already serialised | Enqueue again |
| Preview ignores params | Instantiated the mailer directly | Use `with(...)` |
| Want a class-wide default context | Repeating `with` | Use `default` or a wrapper concern |

</details>

## 参考

- `actionmailer` 8.1.3：`lib/action_mailer/parameterized.rb`（`params`、`with`、`Parameterized::Mailer`、`Parameterized::MessageDelivery`）、`lib/action_mailer/mail_delivery_job.rb`（`params:` 参数）。
- [MessageDelivery 的三种结局](/posts/actionmailer-message-delivery/) · [perform_later](/posts/activejob-perform-later/) · [预览与拦截器](/posts/actionmailer-preview-interceptors/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actionmailer/lib/action_mailer/parameterized.rb` | L89-L110 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/parameterized.rb#L89-L110) |
| `actionmailer/lib/action_mailer/parameterized.rb` | L106 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/parameterized.rb#L106) |
| `actionmailer/lib/action_mailer/parameterized.rb` | L111-L125 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/parameterized.rb#L111-L125) |

<!-- source-index:end -->
