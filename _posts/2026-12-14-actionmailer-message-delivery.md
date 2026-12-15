---
title: "MessageDelivery 的三行方法，三种结局"
date: 2026-12-14 17:20:00 -0600
categories: [rails, internals]
tags: [rails, actionmailer, message-delivery, method-missing, lazy, processed]
description: >-
  UserMailer.welcome(user) 只是 method_missing 返回一个 MessageDelivery；message 才触发 process；
  processed? 检查是否已经触发过——三行代码，对应"未处理/已处理/已投递"三种状态。
---

> 素材：`actionmailer` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[出站链路](/posts/actionmailer-delivery-pipeline/)（`deliver_now` 四层）、[邮件模板](/posts/actionmailer-templates-attachments/)（`mail` 七步）。

Action Mailer 最"魔法"的一处是 `UserMailer.welcome(user)` 返回的对象：它既不是字符串也不是 `Mail::Message`，
而是一个**代理**——只有你真正要"内容"或"投递"时才去执行 mailer 方法。这个延迟设计有三行代码支撑。

## TL;DR

- 类级 `method_missing`（`actionmailer/lib/action_mailer/base.rb:624`）在方法属于 `action_methods` 时返回 `MessageDelivery.new(self, 方法名, ...)`——**此时 mailer 方法没跑**。
- `respond_to?` 由 `respond_to_missing?`（`:632`）兜住，所以 `UserMailer.respond_to?(:welcome)` 为真。
- `message`（`actionmailer/lib/action_mailer/message_delivery.rb:75`）返回 `__getobj__`（SimpleDelegator），**第一次调用时才真正 process**。
- `processed?`（`:80`）= `@processed_mailer || @mail_message`，用它判断"是否已经触发过渲染"。
- `deliver_later` 前会检查 `processed?`：**已处理就抛错**（因为本地改动无法传给 job）。
- 所以三种结局是：**只拿到代理（未处理）/ 读了 message（已处理，未投递）/ deliver_now（已投递）**。

<details markdown="1">
<summary>English</summary>

`UserMailer.welcome(user)` hits `method_missing` and returns a `MessageDelivery` without running the mailer method; `respond_to_missing?` keeps reflection honest. `message` delegates and triggers processing on first access, `processed?` reports whether that happened, and `deliver_later` refuses once processed because local changes can't travel with the job. Hence three states: proxy only, processed-but-unsent, and delivered.

</details>

## 一、method_missing：只记录，不执行

```ruby
# actionmailer/lib/action_mailer/base.rb:624-634
def method_missing(method_name, ...)
  if action_methods.include?(method_name.name)
    MessageDelivery.new(self, method_name, ...)
  else
    super
  end
end

def respond_to_missing?(method, include_all = false)
  action_methods.include?(method.name) || super
end
```

源码：`actionmailer/lib/action_mailer/base.rb:624-634`。

两个要点：

1. **`action_methods` 白名单**：只有 public 实例方法能成为 mailer action（和 controller 的 `action_methods` 同源思路）；
2. **`respond_to_missing?` 必须配套**：否则 `respond_to?(:welcome)` 为假，`try`/测试断言会误判。

`MessageDelivery.new` 做的事只有"记下 class/action/args"（[出站那篇](/posts/actionmailer-delivery-pipeline/)的 `processed_mailer` 是懒建的）。
所以 `UserMailer.welcome(user)` 立刻返回、几乎零成本。

<details markdown="1">
<summary>English</summary>

Only public instance methods are mailer actions; the proxy records class, action and arguments, so the call returns immediately.

</details>

## 二、message：触发点

```ruby
# actionmailer/lib/action_mailer/message_delivery.rb:75-81
def message
  __getobj__
end

def processed?
  @processed_mailer || @mail_message
end
```

源码：`actionmailer/lib/action_mailer/message_delivery.rb:75-81`。

`MessageDelivery < SimpleDelegator`，`__getobj__` 是被代理的对象（`Mail::Message`）。
它的构造里并不立刻建 message，而是在第一次 `__getobj__` 时通过 `processed_mailer`（懒建 + `process`）生成。

于是三种状态很清楚：

| 你做了什么 | 状态 | `processed?` |
| --- | --- | --- |
| `m = UserMailer.welcome(u)` | 只有代理 | `nil`/false |
| `m.message` 或 `m.subject` | 已渲染 | 真值 |
| `m.deliver_now` | 已渲染并投递 | 真值 |

`processed?` 返回的不是布尔而是对象（`@processed_mailer` 或 `@mail_message`），所以判断真值即可。

<details markdown="1">
<summary>English</summary>

`message` delegates to `__getobj__`, which triggers the lazy processing; `processed?` returns the mailer or message object, so truthiness is the check.

</details>

## 三、为什么 deliver_later 要检查

```ruby
# :136-138（出站那篇看过）
def deliver_later(options = {})
  enqueue_delivery :deliver_now, options
end
```

`enqueue_delivery` 里有一段显式检查（源码注释很长）：**如果 `processed?` 为真就抛错**。
原因是 job 只传 `(mailer_class, action, args)`——你在本地改过的 subject/附件不会被序列化进去。
这个检查把"静默丢失修改"变成"立刻失败"，是 Rails 少见的"宁可炸也不猜"的设计。

对应的正确写法：**要么全在 mailer 方法里改，要么不用 `deliver_later`**。

<details markdown="1">
<summary>English</summary>

`enqueue_delivery` raises when already processed, because only class/action/args travel with the job. Fail fast rather than silently dropping local edits.

</details>

## 四、验证

```ruby
# delivery_probe.rb —— bin/rails runner
m = UserMailer.welcome(User.first)
puts m.class                     # ActionMailer::MessageDelivery
puts m.processed?.inspect        # nil（还没处理）
puts m.respond_to?(:deliver_now) # true（SimpleDelegator 转发）

subject = m.subject              # 读取即触发 process
puts m.processed?.inspect        # 有值

begin
  m.deliver_later
rescue => e
  puts e.class                   # 因为已 processed，入队被拒
end
```

第三行与第五行是核心：**读一下就从不处理变成已处理**，而这会影响后续 `deliver_later`。

<details markdown="1">
<summary>English</summary>

Reading `subject` flips `processed?` and consequently makes `deliver_later` raise — the whole point of the lazy proxy.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| `deliver_later` 抛 "accessed the message" | 之前读过 message | 别提前读；改 mailer 方法 |
| `respond_to?` 为假 | 方法是 private | 改成 public |
| 想调试内容 | 直接看 `m.message` | 注意这会锁定状态 |
| 想在入队前改主题 | 代理上改不了 message | 用 `mail(subject:)` 或 `with(...)` |
| mailer 方法不存在却调用成功 | 命中了 `method_missing` 的 `super`？ | 检查 `action_methods` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| `deliver_later` raises about accessing the message | Read the message earlier | Don't read it; change the mailer |
| `respond_to?` false | Method is private | Make it public |
| Need to inspect content | `m.message` | It locks the state |
| Want to tweak the subject before enqueue | The proxy can't be edited | Use `mail(subject:)` |
| Calling a missing action succeeds | `method_missing` fallthrough | Check `action_methods` |

</details>

## 参考

- `actionmailer` 8.1.3：`lib/action_mailer/base.rb`（`method_missing`、`respond_to_missing?`）、`lib/action_mailer/message_delivery.rb`（`message`、`processed?`、`enqueue_delivery`）。
- [出站链路](/posts/actionmailer-delivery-pipeline/) · [邮件模板与附件](/posts/actionmailer-templates-attachments/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actionmailer/lib/action_mailer/base.rb` | L624 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/base.rb#L624) |
| `actionmailer/lib/action_mailer/base.rb` | L624-L634 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/base.rb#L624-L634) |
| `actionmailer/lib/action_mailer/message_delivery.rb` | L75 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/message_delivery.rb#L75) |
| `actionmailer/lib/action_mailer/message_delivery.rb` | L75-L81 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/message_delivery.rb#L75-L81) |

<!-- source-index:end -->
