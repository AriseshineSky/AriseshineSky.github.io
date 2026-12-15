---
title: "mailer_name 就是模板目录名：邮件怎么找到自己的视图"
date: 2026-12-14 17:15:00 -0600
categories: [rails, internals]
tags: [rails, actionmailer, mailer-name, view-lookup, controller-path, collector, templates]
description: >-
  Action Mailer 的「controller_path」叫 mailer_name：类名 underscore 化就是模板目录。查找走同一个 lookup_context，
  所以邮件的模板优先级与视图完全一致；匿名 mailer 会退化成 anonymous。
---

> 素材：`actionmailer` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[邮件模板与附件](/posts/actionmailer-templates-attachments/)（`mail` 里的渲染）、[模板查找](/posts/actionview-template-lookup/)（同一套机制）。

`UserMailer.welcome` 为什么能找到 `app/views/user_mailer/welcome.html.erb`？答案藏在 `mailer_name` 这一行：
它既是**类名**，也是**查找路径**，还被 alias 成 `controller_path`——三者是同一个字符串。

## TL;DR

- `mailer_name`（`actionmailer/lib/action_mailer/base.rb:571`）= `anonymous? ? "anonymous" : name.underscore`，所以 `UserMailer` → `"user_mailer"`。
- 它被 `alias :controller_path :mailer_name`——邮件与视图共用"控制器路径"这个概念，因此共用同一个 `lookup_context`。
- 匿名 mailer（`Class.new(ActionMailer::Base)`）退化成 `"anonymous"`，模板要放在 `app/views/anonymous/` 下。
- 可以 `self.mailer_name = "custom"` 覆盖（有 `attr_writer`），改的是查找路径而不是类名。
- `Collector#any`（`actionmailer/lib/action_mailer/collector.rb:18`）按 format 逐个收集；`custom(mime)`（`:25`）只渲染指定 MIME。
- 所以"邮件模板放哪"没有独立规则：**就是按 mailer_name 的目录 + action 名**。

<details markdown="1">
<summary>English</summary>

`mailer_name` is the underscored class name (or "anonymous" for anonymous classes) and is aliased as `controller_path`, so mailers share the view lookup machinery. It can be overridden with a writer, and `Collector#any`/`custom` decide which formats are rendered.

</details>

## 一、一行名字，三种身份

```ruby
# actionmailer/lib/action_mailer/base.rb:569-577
def mailer_name
  @mailer_name ||= anonymous? ? "anonymous" : name.underscore
end
# Allows to set the name of current mailer.
attr_writer :mailer_name
alias :controller_path :mailer_name
```

源码：`actionmailer/lib/action_mailer/base.rb:569-577`。

三种身份：

| 身份 | 用处 |
| --- | --- |
| 类名（underscore） | 模板目录 `app/views/user_mailer/` |
| `controller_path` | 让 ActionView 的 `lookup_context` 当成"控制器路径"处理 |
| 可写属性 | `self.mailer_name = "notifications"` 可以改查找目录 |

`memoize` 在实例变量里（`@mailer_name ||=`），所以同一个 mailer 实例内多次用到不会重复 underscore。

<details markdown="1">
<summary>English</summary>

One string with three roles: the underscore of the class name, the `controller_path` used by view lookup, and a writable attribute for overriding the lookup directory.

</details>

## 二、查找：与视图完全一致

`mail()` 里的 `collect_responses` 会用 `lookup_context` 查模板，而 `lookup_context.prefixes` 就包含 `mailer_name`。
所以邮件模板遵循和视图同样的规则：

```text
app/views/user_mailer/welcome.html.erb
app/views/user_mailer/welcome.text.erb
app/views/layouts/mailer.html.erb        # 布局
app/views/layouts/mailer.text.erb
```

| 现象 | 原因 |
| --- | --- |
| 改了模板不生效（开发） | 视图缓存（[模板查找](/posts/actionview-template-lookup/)里的 `clear_cache`） |
| 找不到模板 | `mailer_name` 与实际目录不一致（改了类名或覆盖了 writer） |
| HTML 邮件没有布局 | 缺 `layouts/mailer.html.erb`，或 `layout false` |
| 只有纯文本 | 只有 `.text.erb`，没有 `.html.erb` |

`alias :controller_path` 是这条等价关系的核心——ActionView 不知道"邮件"这个概念，它只认 controller_path。

<details markdown="1">
<summary>English</summary>

Lookup prefixes include `mailer_name`, so mailer templates follow the same rules as views (directory, formats, layouts). The `controller_path` alias is what lets ActionView treat mailers as ordinary controllers.

</details>

## 三、Collector：按 format 收集

```ruby
# actionmailer/lib/action_mailer/collector.rb:18-30
def any(*args, &block)
  options = args.extract_options!
  raise ArgumentError, "You have to supply at least one format" if args.empty?
  args.each { |type| send(type, options.dup, &block) }
end
alias :all :any

def custom(mime, options = {})
  options.reverse_merge!(content_type: mime.to_s)
  @context.formats = [mime.to_sym]
  options[:body] = block_given? ? yield : @default_render.call
  @responses << options
end
```

源码：`actionmailer/lib/action_mailer/collector.rb:18-30`。

`any(:text, :html)` 会分别渲染两个 format，产出 multipart；`custom(:ics)` 则强制某个 MIME（日历邀请常用）。
这也是 `mail do |format| format.text { ... }; format.html { ... } end` 能工作的原因——block 形式与模板形式在 `collect_responses` 里汇合。

<details markdown="1">
<summary>English</summary>

`any` renders each named format (producing multipart), while `custom(mime)` pins one MIME type. Block form and template form converge in `collect_responses`.

</details>

## 四、验证

```ruby
# mailer_name_probe.rb —— bin/rails runner
puts UserMailer.mailer_name                  # "user_mailer"
puts UserMailer.new.mailer_name              # 同上（实例方法）
puts UserMailer.controller_path              # 同一个值

# 匿名 mailer
anon = Class.new(ActionMailer::Base)
puts anon.mailer_name                        # "anonymous"

# 覆盖
class RenamedMailer < ActionMailer::Base
  self.mailer_name = "notifications"
  def welcome = mail(to: "a@b.com")
end
puts RenamedMailer.mailer_name               # "notifications"
```

第二段与第三段说明：**名字决定模板目录**，所以覆盖它等价于把模板搬到另一个目录。

<details markdown="1">
<summary>English</summary>

The probe shows the derived name, the anonymous fallback and an override — which effectively relocates the template directory.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 模板找不到 | 目录名 ≠ `mailer_name` | 改名或覆盖 `self.mailer_name` |
| 匿名 mailer 报找不到模板 | 退化成 `anonymous` | 建 `app/views/anonymous/`，或别用匿名类 |
| 改了类名模板失效 | 目录没跟着改 | 同步重命名目录 |
| 布局没生效 | 布局名不匹配 | 用 `layouts/mailer`，或显式 `layout` |
| 只渲染了一种 format | `custom` 或单模板 | 用 `any` 或补模板 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Template not found | Directory ≠ `mailer_name` | Rename, or override it |
| Anonymous mailer fails | Falls back to "anonymous" | Add that directory, or avoid anonymous classes |
| Renaming breaks templates | Directory left behind | Rename both |
| Layout ignored | Name mismatch | Use `layouts/mailer` |
| Only one format rendered | `custom`, or missing template | Use `any`, or add templates |

</details>

## 参考

- `actionmailer` 8.1.3：`lib/action_mailer/base.rb`（`mailer_name`、`controller_path`、`collect_responses`）、`lib/action_mailer/collector.rb`（`any`、`custom`）。
- [邮件模板与附件](/posts/actionmailer-templates-attachments/) · [模板查找](/posts/actionview-template-lookup/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actionmailer/lib/action_mailer/base.rb` | L569-L577 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/base.rb#L569-L577) |
| `actionmailer/lib/action_mailer/base.rb` | L571 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/base.rb#L571) |
| `actionmailer/lib/action_mailer/collector.rb` | L18 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/collector.rb#L18) |
| `actionmailer/lib/action_mailer/collector.rb` | L18-L30 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/collector.rb#L18-L30) |

<!-- source-index:end -->
