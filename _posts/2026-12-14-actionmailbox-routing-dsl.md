---
title: "路由 DSL：一张表、五种地址，和一次 constantize"
date: 2026-12-14 18:15:00 -0600
categories: [rails, internals]
tags: [rails, actionmailbox, routing, router, route-matching, mailbox]
description: >-
  ApplicationMailbox 的 routing 就是一个有序数组：每项是「地址 → mailbox 名」。地址可以是 :all、字符串、
  正则、Proc，或任何响应 match? 的对象；匹配到之后用「驼峰化 + Mailbox + constantize」找类。
---

> 素材：`actionmailbox` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[一封入站邮件怎么走到 process](/posts/actionmailbox-inbound-email/)（Router 的 detect）、[入库](/posts/actionmailbox-ingress-persistence/)（route 之前）。

Action Mailbox 的路由 DSL 只有 `route ... => :mailbox_name` 一种写法，但它接受**五种地址**，且匹配逻辑各有语义。
这一篇把 `Route#match?` 的 case 分支与 `mailbox_class` 的命名规则拆开——顺带解释"为什么路由顺序有意义"和"为什么类名拼错会 500"。

## TL;DR

- `routing all: :forwards` / `route /support@/ => :support` 最终都变成 `Router#add_route(address, to:)`，追加进**有序数组**。
- `Route#match?`（`actionmailbox/lib/action_mailbox/router/route.rb:17-31`）按类型分派：
  - `:all` → 永远 true；
  - `String` → 与收件人 `casecmp?`（**大小写不敏感的全等**，不是子串）；
  - `Regexp` → `match?` 收件人；
  - `Proc` → `call(inbound_email)`；
  - 其它 → 调它的 `match?`（自定义可匹配对象）。
- 匹配到之后 `mailbox_class` = `"#{name.to_s.camelize}Mailbox".constantize`——所以 `:support` → `SupportMailbox`。
- `ensure_valid_address` 在构造时就校验类型，非法地址**加载即报错**（不是运行时）。
- 因为 Router 用 `detect`（首个命中），**`routing` 里的顺序就是优先级**。

<details>
<summary>English</summary>

Routing builds an ordered array of `Route` objects. `match?` dispatches on address type (all, case-insensitive string equality, regex, proc, or any `match?`-able object), and `mailbox_class` camelises the name and appends "Mailbox" before constantising. Invalid addresses raise at construction, and first match wins.

</details>

## 一、五种地址

```ruby
# actionmailbox/lib/action_mailbox/router/route.rb:17-31
def match?(inbound_email)
  case address
  when :all
    true
  when String
    inbound_email.mail.recipients.any? { |recipient| address.casecmp?(recipient) }
  when Regexp
    inbound_email.mail.recipients.any? { |recipient| address.match?(recipient) }
  when Proc
    address.call(inbound_email)
  else
    address.match?(inbound_email)
  end
end
```

源码：`actionmailbox/lib/action_mailbox/router/route.rb:17-31`。

| 地址写法 | 语义 | 常见误用 |
| --- | --- | --- |
| `all: :forwards` | 兜底，命中一切 | 放太前会吞掉后面的规则 |
| `"support@example.com"` | **全等**（忽略大小写） | 以为能匹配子串 |
| `/support@/` | 正则部分匹配 | 正则太宽导致误吞 |
| `->(mail) { mail.mail.subject.include?("urgent") }` | 任意逻辑 | 在 Proc 里查数据库（每次邮件都跑） |
| 自定义对象 | 只需 `match?` | 未实现时加载报错 |

`String` 那条最容易错：`address.casecmp?(recipient)` 是**全等**，所以 `route "support@" => :support` 永远不命中。
想要域匹配就写 `/@example\.com$/` 或用 Proc。

<details markdown="1">
<summary>English</summary>

Strings are compared for full case-insensitive equality — not substrings — so partial addresses silently never match; use a regex or a proc instead.

</details>

## 二、命名：constantize 的约定

```ruby
# :33-35
def mailbox_class
  "#{mailbox_name.to_s.camelize}Mailbox".constantize
end
```

源码：`actionmailbox/lib/action_mailbox/router/route.rb:33-35`。

三个后果：

1. **`to:` 只接受"名字"**（`:support`、`"support"`），不是类本身；
2. **`camelize`** 支持下划线（`:billing_support` → `BillingSupportMailbox`）；
3. **类不存在 → `NameError`**（`constantize` 抛），在**路由命中时**才炸——所以"没收到邮件也没报错，一有邮件就 500"。

构造期只校验地址类型，不校验类名，这是刻意的：`routing` 常在 `ApplicationMailbox` 里声明，而具体 mailbox 可能后加载。

<details>
<summary>English</summary>

The target is a name, camelised and suffixed with "Mailbox", so a missing class raises only when a route matches.

</details>

## 三、注册与顺序

```ruby
# actionmailbox/lib/action_mailbox/router.rb:15-22
def add_routes(routes)
  routes.each do |(address, mailbox_name)|
    add_route address, to: mailbox_name
  end
end

def add_route(address, to:)
  routes.append Route.new(address, to: to)
end
```

源码：`actionmailbox/lib/action_mailbox/router.rb:15-22`。

`routing` 里传的哈希按插入顺序遍历（Ruby Hash 有序），所以：

```ruby
class ApplicationMailbox < ActionMailbox::Base
  routing /urgent@/ => :urgent          # 先匹配紧急
  routing /support@/ => :support
  routing :all => :forwards             # 兜底放最后
end
```

`Router#route` 用 `routes.detect`（[一封入站那篇](/posts/actionmailbox-inbound-email/)），所以**后面的规则只有在前面都没命中时才有机会**。

<details markdown="1">
<summary>English</summary>

Routes are appended in declaration order and matched with `detect`, so order is priority; put the catch-all last.

</details>

## 四、验证

```ruby
# routing_probe.rb —— bin/rails runner
r = ActionMailbox::Router.new

# 合法地址
r.add_route(:all, to: :forwards)
r.add_route("support@example.com", to: :support)
r.add_route(/billing@/, to: :billing)

# 非法地址
begin
  r.add_route(123, to: :x)
rescue ArgumentError => e
  puts "invalid address rejected at construction"
end

# 命名约定
route = ActionMailbox::Router::Route.new("a@b.com", to: :billing_support)
puts route.mailbox_class rescue puts "class missing => NameError at match time"
```

第二段证明"加载即校验"，第三段证明"类名在命中时才 constantize"。

<details>
<summary>English</summary>

The probe shows construction-time validation and that the class is only resolved when a route matches.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 某地址从不命中 | 字符串是全等，不是子串 | 用正则或 Proc |
| 所有邮件都进同一个 mailbox | `all` 放在最前 | 把兜底放最后 |
| 收到邮件才 500 | mailbox 类名拼错 | 对齐 `XxxMailbox` 命名 |
| `routing` 加载就报错 | 地址类型非法 | 只用 Symbol/String/Regexp/Proc/matchable |
| 想按主题/头部分流 | 地址匹配不够 | 用 Proc 读 `inbound_email.mail` |

<details>
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| An address never matches | Strings are full equality | Use a regex or proc |
| Everything goes to one mailbox | `all` declared first | Put it last |
| 500 only when mail arrives | Misspelled mailbox class | Match the naming convention |
| Loading routing raises | Invalid address type | Restrict to the supported types |
| Need subject/header routing | Address matching is too narrow | Use a proc |

</details>

## 参考

- `actionmailbox` 8.1.3：`lib/action_mailbox/router.rb`（`add_routes`、`add_route`、`route`）、`lib/action_mailbox/router/route.rb`（`match?`、`mailbox_class`、`ensure_valid_address`）、`lib/action_mailbox/routing.rb`。
- [一封入站邮件怎么走到 process](/posts/actionmailbox-inbound-email/) · [入库](/posts/actionmailbox-ingress-persistence/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actionmailbox/lib/action_mailbox/router/route.rb` | L17-L31 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/lib/action_mailbox/router/route.rb#L17-L31) |
| `actionmailbox/lib/action_mailbox/router/route.rb` | L33-L35 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/lib/action_mailbox/router/route.rb#L33-L35) |
| `actionmailbox/lib/action_mailbox/router.rb` | L15-L22 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/lib/action_mailbox/router.rb#L15-L22) |

<!-- source-index:end -->
