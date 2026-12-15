---
title: "ActionMailer::Base 的继承链：一个没有 Rack 的 controller"
date: 2026-12-14 18:35:00 -0600
categories: [rails, internals]
tags: [rails, actionmailer, base, abstract-controller, actionview, inheritance, helper]
description: >-
  ActionMailer::Base 继承 AbstractController::Base，再 include 一串模块：回调、渲染、布局、helper、缓存。
  它就是"没有 HTTP 的 controller"——同一套渲染与回调机制，输出到 Mail::Message 而不是 Rack 响应。
---

> 素材：`actionmailer` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[出站链路](/posts/actionmailer-delivery-pipeline/)（`deliver_now`）、[mailer_name](/posts/actionmailer-mailer-name-lookup/)（模板查找）。

Action Mailer 常被当成"另一套东西"，但它和 controller 共用同一个基类与同一套渲染栈。
看清 `Base` 的继承与 include 清单，"为什么 mailer 里有 `before_action`""为什么能用 `render`""为什么 helper 可见"就都不需要解释了。

## TL;DR

- `class Base < AbstractController::Base`——与 controller 同一个祖先，所以 `process`/`action_methods`/`AbstractController::Rendering` 全都在。
- 第一组 include 是"邮件特有"的：`Callbacks`、`DeliveryMethods`、`QueuedDelivery`、`Rescuable`、`Parameterized`、`Previews`、`FormBuilder`。
- 第二组是"controller 通用"的：`AbstractController::{Rendering, Logger, Helpers, Translation, AssetPaths, Callbacks, Caching}` + `ActionView::Layouts`。
- `abstract!` 表示它本身不是可实例化的 action 目标（子类才是）。
- `helper ActionMailer::MailHelper` 把邮件专用 helper（如 `attachments` 的视图侧方法）挂进渲染上下文。
- 差别只在输出端：controller 产出 Rack 响应，mailer 产出 `Mail::Message`。

<details markdown="1">
<summary>English</summary>

`ActionMailer::Base` inherits `AbstractController::Base` and mixes in mail-specific concerns (callbacks, delivery methods, queued delivery, rescuable, parameterized, previews, form builder) plus the generic controller stack (rendering, logger, helpers, translation, asset paths, caching, layouts). It is a controller whose output is a `Mail::Message` rather than a Rack response.

</details>

## 一、继承与两组 include

```ruby
# actionmailer/lib/action_mailer/base.rb:477-497
class Base < AbstractController::Base
  include Callbacks
  include DeliveryMethods
  include QueuedDelivery
  include Rescuable
  include Parameterized
  include Previews
  include FormBuilder

  abstract!

  include AbstractController::Rendering
  include AbstractController::Logger
  include AbstractController::Helpers
  include AbstractController::Translation
  include AbstractController::AssetPaths
  include AbstractController::Callbacks
  include AbstractController::Caching

  include ActionView::Layouts
```

| 组 | 模块 | 提供 |
| --- | --- | --- |
| 邮件特有 | `DeliveryMethods` | `delivery_method`、`wrap_delivery_behavior` |
| | `QueuedDelivery` | `deliver_later` 的 job 接线 |
| | `Rescuable` | `rescue_from` |
| | `Parameterized` | `with(...)` |
| | `Previews` | `preview_path` 等 |
| | `FormBuilder` | 邮件里的表单构造器 |
| controller 通用 | `AbstractController::{Rendering, Layouts…}` | 渲染、布局、helper、翻译、缓存 |

关键点：**同一套 `AbstractController`**。所以 `before_action`、`helper_method`、`layout`、`render` 的语义与 controller 完全一致，
这也是 [mailer_name 那篇](/posts/actionmailer-mailer-name-lookup/)里 `controller_path` 能别名的原因。

<details markdown="1">
<summary>English</summary>

Two include groups: mail-specific concerns (delivery, queued delivery, rescuable, parameterized, previews, form builder) and the generic controller stack. Because the base is the same `AbstractController`, callbacks, layouts, helpers and rendering behave exactly as in controllers.

</details>

## 二、abstract! 与 mailer 的实例化

`abstract!`（`actionmailer/lib/action_mailer/base.rb:486`）的作用和 controller 一样：**它自己不是一个可派发的 action 目标**，只是给子类提供基础设施。
子类 `UserMailer < ActionMailer::Base` 才是"controller"，它的 public 实例方法就是 action（[method_missing 那篇](/posts/actionmailer-message-delivery/)的 `action_methods`）。

```ruby
# :501
helper ActionMailer::MailHelper
```

`MailHelper` 提供 `attachments` 相关的视图方法（在模板里用 `attachments["x"]`），
它是通过 `AbstractController::Helpers` 的机制挂上去的（`actionmailer/lib/action_mailer/base.rb:501`）——**不是硬编码在渲染器里**。

<details markdown="1">
<summary>English</summary>

`abstract!` keeps the base non-dispatchable while providing infrastructure; subclasses expose public instance methods as actions. Mail helpers are attached through the ordinary helper mechanism.

</details>

## 三、与 controller 的差异点

| 维度 | Controller | Mailer |
| --- | --- | --- |
| 输出 | Rack 三元组 | `Mail::Message` |
| 入口 | `dispatch(name, req, res)` | `process(method_name, *args)` |
| 中间件 | 有 | 无（不经 Rack） |
| 参数来源 | `params` | 方法参数 |
| URL 生成 | `request` 上的 host | `default_url_options` |
| 默认布局 | `layouts/application` | `layouts/mailer` |

最后两行是最容易踩的：**mailer 没有 request**，所以 `*_url` 需要 `config.action_mailer.default_url_options`（或 job 里传 host）。

<details markdown="1">
<summary>English</summary>

Differences: output type, entry point, no middleware, arguments instead of params, and URL generation requiring `default_url_options` because there is no request.

</details>

## 四、验证

```ruby
# mailer_base_probe.rb —— bin/rails runner
puts UserMailer.superclass                          # ActionMailer::Base
puts ActionMailer::Base.superclass                  # AbstractController::Base
puts ActionMailer::Base.abstract?                    # true

puts UserMailer.ancestors.include?(AbstractController::Rendering)   # true
puts UserMailer.ancestors.include?(ActionView::Layouts)             # true
puts UserMailer.ancestors.include?(ActionMailer::DeliveryMethods)   # true

puts UserMailer.action_methods.include?(:welcome)    # true（public 实例方法）
```

三行结论：**同一个祖先 / 同一套渲染栈 / action 白名单与 controller 同源**。

<details markdown="1">
<summary>English</summary>

The probe shows the shared ancestor, the shared rendering stack, and that `action_methods` behaves as in controllers.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| `*_url` 报缺 host | mailer 没有 request | 配 `default_url_options` |
| `before_action` 不生效 | 误以为 mailer 不支持 | 它来自 `AbstractController::Callbacks`，检查是否为 public action |
| 模板里 helper 找不到 | 没 include 对应 helper | `helper SomeHelper` |
| 布局没生效 | 默认是 `layouts/mailer` | 显式 `layout` 或补文件 |
| 想把 mailer 当 controller 调 | 入口不同 | 用 `process` 或 `deliver_now` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| `*_url` complains about host | No request | Configure `default_url_options` |
| `before_action` ignored | Assuming mailers lack callbacks | It comes from AbstractController; check the action is public |
| Helper missing in templates | Not included | `helper SomeHelper` |
| Layout ignored | Default is `layouts/mailer` | Set `layout` or add the file |
| Calling a mailer like a controller | Different entry point | Use `process` or `deliver_now` |

</details>

## 参考

- `actionmailer` 8.1.3：`lib/action_mailer/base.rb`（继承与 include 清单、`abstract!`、`helper`）、`lib/action_mailer/mail_helper.rb`。
- [出站链路](/posts/actionmailer-delivery-pipeline/) · [mailer_name 与模板查找](/posts/actionmailer-mailer-name-lookup/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actionmailer/lib/action_mailer/base.rb` | L486 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/base.rb#L486) |
| `actionmailer/lib/action_mailer/base.rb` | L501 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/base.rb#L501) |

<!-- source-index:end -->
