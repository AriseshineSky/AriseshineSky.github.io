---
title: "投递方式与拦截器：四种内置、一行 add_delivery_method、一个全局钩子"
date: 2026-12-14 18:40:00 -0600
categories: [rails, internals]
tags: [rails, actionmailer, delivery-methods, smtp, sendmail, test-mailer, interceptor, configuration]
description: >-
  delivery_method 只是一个符号，真正的绑定发生在 wrap_delivery_behavior：按符号查表、构造 Mail 的投递器、
  把 delivery_handler 指向自己。扩展方式是一行 add_delivery_method；拦截器则挂在 Mail 全局。
---

> 素材：`actionmailer` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[出站链路](/posts/actionmailer-delivery-pipeline/)（`deliver_now` 四层）、[Base 的继承链](/posts/actionmailer-base-inheritance/)（`DeliveryMethods` 从哪来）。

"怎么发出去"在 Rails 里被拆成三层：`delivery_method`（选谁发）、`wrap_delivery_behavior`（把 Mail 接上）、
以及 Mail gem 自己的投递器。加上拦截器，就构成邮件投递的完整可配置面。

## TL;DR

- 两个类属性：`delivery_methods`（符号 → 类）与 `delivery_method`（默认 `:smtp`），都是 `class_attribute`。
- 四种内置通过 `add_delivery_method` 注册：`:smtp`、`:file`、`:sendmail`、`:test`。
- `add_delivery_method`（`actionmailer/lib/action_mailer/delivery_methods.rb:51`）做三件事：定义 `#{symbol}_settings` 类属性、写入默认选项、把类合并进**冻结的** `delivery_methods` 哈希。
- `wrap_delivery_behavior`（`:57`）是绑定点：`mail.delivery_handler = self`，按符号或类调 `mail.delivery_method(...)`，并把 `perform_deliveries`/`raise_delivery_errors` 抄过去。
- `:test` 用 `Mail::TestMailer`，投递记录在 `ActionMailer::Base.deliveries`（`delegate` 到 `Mail::TestMailer`）。
- 拦截器 `register_interceptor` → `Mail.register_interceptor`，**全局**，在投递前改 message。

<details markdown="1">
<summary>English</summary>

`delivery_method` is a symbol resolved at send time by `wrap_delivery_behavior`, which sets the delivery handler and configures Mail with the mapped class plus its settings; four methods are built in (smtp, file, sendmail, test), the map is frozen and extended via `add_delivery_method`, and interceptors are a global Mail hook.

</details>

## 一、注册：一行宏 + 一个冻结的哈希

```ruby
# actionmailer/lib/action_mailer/delivery_methods.rb:18-37
class_attribute :delivery_methods, default: {}.freeze
class_attribute :delivery_method, default: :smtp

add_delivery_method :smtp, Mail::SMTP, ...
add_delivery_method :file, Mail::FileDelivery, ...
add_delivery_method :sendmail, Mail::Sendmail, ...
add_delivery_method :test, Mail::TestMailer
```

源码：`actionmailer/lib/action_mailer/delivery_methods.rb:18-37`。

```ruby
# :51-56
def add_delivery_method(symbol, klass, default_options = {})
  class_attribute(:"#{symbol}_settings") unless respond_to?(:"#{symbol}_settings")
  public_send(:"#{symbol}_settings=", default_options)
  self.delivery_methods = delivery_methods.merge(symbol.to_sym => klass).freeze
end
```

源码：`actionmailer/lib/action_mailer/delivery_methods.rb:51-56`。

三个动作的结果：

| 产物 | 用途 |
| --- | --- |
| `#{symbol}_settings` 类属性 | 该投递方式的默认选项（例如 `smtp_settings`） |
| `delivery_methods` 里的一项 | 符号 → Mail 类 |
| 冻结新哈希 | 修改是"替换整个 hash"，不会出现半更新 |

自定义投递方式就是一行：

```ruby
ActionMailer::Base.add_delivery_method :postmark, Mail::Postmark, api_key: ENV["POSTMARK_KEY"]
ActionMailer::Base.delivery_method = :postmark
```

<details markdown="1">
<summary>English</summary>

`add_delivery_method` defines the settings attribute, stores defaults, and replaces the frozen map with a merged copy, so registration is atomic.

</details>

## 二、绑定：wrap_delivery_behavior

```ruby
# :57-77
def wrap_delivery_behavior(mail, method = nil, options = nil) # :nodoc:
  method ||= delivery_method
  mail.delivery_handler = self

  case method
  when NilClass
    raise "Delivery method cannot be nil"
  when Symbol
    if klass = delivery_methods[method]
      mail.delivery_method(klass, (send(:"#{method}_settings") || {}).merge(options || {}))
    else
      raise "Invalid delivery method #{method.inspect}"
    end
  else
    mail.delivery_method(method)
  end

  mail.perform_deliveries    = perform_deliveries
  mail.raise_delivery_errors = raise_delivery_errors
end
```

源码：`actionmailer/lib/action_mailer/delivery_methods.rb:57-77`。

四个要点：

1. **`delivery_handler = self`**：Mail 投递时会回调 mailer（`deliver_mail`），`deliver.action_mailer` 事件就在这里发；
2. **符号查表、类直接传**：所以既能 `:smtp`，也能传自定义类实例/类；
3. **选项合并**：类级默认（`smtp_settings`）+ 调用时 `delivery_method_options`；
4. **两个开关拷到 message 上**：`perform_deliveries`（是否真发）与 `raise_delivery_errors`（失败是否抛）。

第 4 条解释了 `deliver_now!` 为什么能"绕过检查"——它用 `message.deliver!`，而 `deliver!` 不看这两个字段（[出站那篇](/posts/actionmailer-delivery-pipeline/)）。

<details markdown="1">
<summary>English</summary>

The binding sets the handler (so Mail calls back into the mailer), resolves symbols through the frozen map, merges class defaults with per-call options, and copies the two delivery switches onto the message — which is why `deliver!` bypasses them.

</details>

## 三、test 与 deliveries

```ruby
# :42-43
delegate :deliveries, :deliveries=, to: Mail::TestMailer
```

源码：`actionmailer/lib/action_mailer/delivery_methods.rb:42-43`。

`:test` 用 `Mail::TestMailer`，不发信，只把 message 追加进 `Mail::TestMailer.deliveries`；
`ActionMailer::Base.deliveries` 就是它的 delegate。所以测试里断言 `deliveries.size` 是可靠的。

注意：**`deliveries` 是全局的**（Mail gem 的类级状态），多个测试之间需要清理（Rails 的测试夹具会做）。

<details markdown="1">
<summary>English</summary>

The test delivery method appends to `Mail::TestMailer.deliveries`, which `ActionMailer::Base` delegates to; it is global state, so tests must reset it.

</details>

## 四、验证

```ruby
# delivery_method_probe.rb —— bin/rails runner
puts ActionMailer::Base.delivery_method            # :smtp（默认）
puts ActionMailer::Base.delivery_methods.keys.inspect  # [:smtp, :file, :sendmail, :test]

# 自定义注册
ActionMailer::Base.add_delivery_method :probe, Mail::TestMailer
puts ActionMailer::Base.delivery_methods.key?(:probe)  # true
puts ActionMailer::Base.respond_to?(:probe_settings)   # true

# 切换并用 test 收信
ActionMailer::Base.delivery_method = :test
ActionMailer::Base.deliveries.clear
UserMailer.welcome(User.first).deliver_now
puts ActionMailer::Base.deliveries.size            # 1
```

第三段是"投递方式可切换"的直接证据；`deliveries.clear` 是测试里的必备清理。

<details markdown="1">
<summary>English</summary>

The probe lists built-ins, registers a custom method, and shows a delivery landing in `deliveries` after switching to `:test`.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| `Invalid delivery method` | 符号没注册 | 先 `add_delivery_method` |
| 测试真的发信了 | `delivery_method` 不是 `:test` | 在 `test_helper` 里设 |
| 改了设置不生效 | 缓存/初始化时机 | 在 initializer 里设 `*_settings` |
| 拦截器没执行 | 绕过了 Mail | 走 `message.deliver` |
| 想按环境切换投递 | — | `config.action_mailer.delivery_method` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| `Invalid delivery method` | Symbol not registered | `add_delivery_method` first |
| Tests actually send | Not `:test` | Set it in the test helper |
| Settings changes ignored | Initialisation timing | Configure in an initializer |
| Interceptors don't run | Mail bypassed | Deliver through `message.deliver` |
| Want per-environment delivery | — | `config.action_mailer.delivery_method` |

</details>

## 参考

- `actionmailer` 8.1.3：`lib/action_mailer/delivery_methods.rb`（`delivery_methods`、`delivery_method`、`add_delivery_method`、`wrap_delivery_behavior`）、`lib/action_mailer/base.rb`（`register_interceptor`）。
- [出站链路](/posts/actionmailer-delivery-pipeline/) · [Base 的继承链](/posts/actionmailer-base-inheritance/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actionmailer/lib/action_mailer/delivery_methods.rb` | L18-L37 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/delivery_methods.rb#L18-L37) |
| `actionmailer/lib/action_mailer/delivery_methods.rb` | L42-L43 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/delivery_methods.rb#L42-L43) |
| `actionmailer/lib/action_mailer/delivery_methods.rb` | L51 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/delivery_methods.rb#L51) |
| `actionmailer/lib/action_mailer/delivery_methods.rb` | L51-L56 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/delivery_methods.rb#L51-L56) |
| `actionmailer/lib/action_mailer/delivery_methods.rb` | L57-L77 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/delivery_methods.rb#L57-L77) |

<!-- source-index:end -->
