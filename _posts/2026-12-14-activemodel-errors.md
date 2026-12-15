---
title: "Errors 对象：add 一条路，details 与 full_messages 两层读法"
date: 2026-12-14 15:00:00 -0600
categories: [rails, internals]
tags: [rails, activemodel, errors, validations, i18n, api-errors]
description: >-
  8.x 的 Errors 只有 add 一个写入口（errors[]= 已经不在）。类型是符号、options 进 details，
  full_messages 才是给人看的字符串。于是"给 API 返回错误"与"给人看错误"分成两层取用。
---

> 素材：`activemodel` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[ActiveModel 的验证](/posts/activemodel-validations/)（谁往 errors 里写）、[attribute 只是先记账](/posts/activemodel-attribute-declaration/)（属性名从哪来）。

错误对象看起来只是一个 Hash，其实最近几年一直在收紧：**写入只剩 `add`**，而读取分成"机器读"与"人读"两层。
理解这一点，就不会再写 `errors[:name] << "..."` 这种早在 8.x 之前就消失的代码。

## TL;DR

- 写入口只有一个：`add(attribute, type = :invalid, **options)`（`:339`）——`errors[]=` 在 8.x 里已经不存在。
- `add` 把 `(attribute, type, options)` 包成 `ActiveModel::Error`，追加进 `@errors`；`options[:strict]` 会抛异常。
- `details`（`:273`）是**机器可读**的：`{ name: [{ error: :blank }] }`，`type` 变成 `:error` 键。
- `full_messages`（`:412`）是**人可读**的：走 i18n 格式化，`["Name can't be blank"]`。
- `errors[:name]`（`[]`，`:226`）返回 message 字符串数组；`messages`（`:265`）返回整张 `attribute => [message]`。
- `of_kind?`（`:392`）按"属性 + 类型"查，`added?` 兼容"符号或字符串"两种写法。

<details markdown="1">
<summary>English</summary>

`add` is the only write path (`errors[]=` is gone), wrapping `(attribute, type, options)` into an `ActiveModel::Error`; `options[:strict]` raises. `details` gives the machine-readable shape (`{ error: :blank }`), `full_messages` gives i18n-formatted strings, `[]` returns messages for one attribute, `messages` the whole map, and `of_kind?` queries by attribute plus type.

</details>

## 一、写入：只剩 add

```ruby
# activemodel/lib/active_model/errors.rb:339-350
def add(attribute, type = :invalid, **options)
  attribute, type, options = normalize_arguments(attribute, type, **options)
  error = Error.new(@base, attribute, type, **options)

  if exception = options[:strict]
    exception = ActiveModel::StrictValidationFailed if exception == true
    raise exception, error.full_message
  end

  @errors.append(error)

  error
end
```

源码：`activemodel/lib/active_model/errors.rb:339-350`。

四个要点：

1. **`normalize_arguments`**：允许 `add(:name, "can't be blank")` 这种"字符串当 message"的老写法，内部转成 `type: :invalid, message: "..."`；
2. **`Error` 对象**：每个错误是一个值对象，带 `attribute`/`type`/`options`；
3. **`strict:`**：`raise` 而不是记录，`strict: true` 时用 `StrictValidationFailed`；
4. **`@errors` 是数组**：顺序即添加顺序，`full_messages` 依赖这个顺序。

想批量加，就用 `errors.add` 循环——没有 `add_all` 之类的方法。

<details markdown="1">
<summary>English</summary>

`add` normalises legacy string messages into `type: :invalid, message: ...`, builds an `Error` value object, honours `strict:` by raising, and appends to an array whose order drives `full_messages`.

</details>

## 二、读取：两层形状

```ruby
# :273 / :412
def details
def full_messages
```

源码：`activemodel/lib/active_model/errors.rb:273`。

| 读法 | 形状 | 用途 |
| --- | --- | --- |
| `details` | `{ name: [{ error: :blank }] }` | API 返回、前端映射、i18n key |
| `errors[:name]` | `["can't be blank"]` | 老代码、简单展示 |
| `messages` | `{ name: ["can't be blank"] }` | 序列化 |
| `full_messages` | `["Name can't be blank"]` | 人读、日志、邮件 |

`details` 里 **`type` 被重命名为 `:error`**，`options` 平铺进同一个 hash（例如 `{ error: :greater_than, count: 0 }`）。
这就是 [验证那篇](/posts/activemodel-validations/)里脚本输出 `{error: :greater_than, count: 0}` 的原因。

`full_messages` 的格式化依赖 i18n：`errors.format`（默认 `"%{attribute} %{message}"`）与 `activemodel.errors.models.<model>.attributes.<attr>.<type>`。
所以**改文案改 locale**，不要在 `add` 里写字符串——否则 `details` 里的 key 会变成一个不可翻译的 message。

<details markdown="1">
<summary>English</summary>

`details` renames `type` to `:error` and flattens options; `full_messages` formats through i18n, so wording belongs in locale files — hard-coded strings turn into untranslatable message keys.

</details>

## 三、查询与序列化

```ruby
# :392 / :286 / :244 / :226
def of_kind?(attribute, type = :invalid)
def group_by_attribute
def as_json(options = nil)
def [](attribute)
```

源码：`activemodel/lib/active_model/errors.rb:392`。

四个辅助：

- `of_kind?(:name, :blank)` —— 按"属性 + 类型"精确查；
- `group_by_attribute` —— `{ name: [msg, msg] }`，适合表单按字段渲染；
- `as_json` —— 直接给 JSON API 用（默认取 `messages`）；
- `[]` —— 单属性 messages，`size`/`empty?` 也在这层。

`errors.empty?` 与 `errors.any?` 是 `valid?` 的返回值来源（[验证那篇](/posts/activemodel-validations/)的 `run_validations!` 就是 `errors.empty?`）。

<details markdown="1">
<summary>English</summary>

`of_kind?` queries precisely, `group_by_attribute` supports per-field rendering, `as_json` serialises messages, and `[]`/`size`/`empty?` back `valid?`.

</details>

## 四、验证

```ruby
# errors_probe.rb —— bin/rails runner
class Form
  include ActiveModel::Model
  attr_accessor :name, :age
  validates :name, presence: true
  validates :age, numericality: { greater_than: 0 }
end

f = Form.new(name: "", age: 0)
f.valid?
puts f.errors.details.inspect
# => {name: [{error: :blank}], age: [{error: :greater_than, count: 0}]}
puts f.errors[:name].inspect            # ["can't be blank"]
puts f.errors.full_messages.inspect     # ["Name can't be blank", ...]

f.errors.add(:base, :invalid)
puts f.errors.where(:base).map(&:type).inspect

begin
  f.errors.add(:name, :blank, strict: true)
rescue ActiveModel::StrictValidationFailed
  puts "strict raises"
end
```

三行结论：**details 带符号与参数 / full_messages 走 i18n / strict 直接抛**。

<details markdown="1">
<summary>English</summary>

The probe shows the details shape, message and full message forms, `where` filtering, and strict raising.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| `errors[]=` 报错 | 8.x 已移除 | 用 `errors.add(attr, type)` |
| API 里文案改不了 | `add` 里写了字符串 | 用符号 type + locale |
| `details` 里没有自定义字段 | options 没平铺 | `add(:x, :taken, value: v)` 会自动进 details |
| 想按错误类型统计 | 只有 message | 读 `details` 或 `where(...).map(&:type)` |
| 严格模式没抛 | `strict:` 没传 | `add(..., strict: true)` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| `errors[]=` raises | Removed in 8.x | Use `errors.add` |
| Wording can't be changed | A string was passed | Use a symbol type plus locale |
| Custom fields missing from `details` | Options not passed | `add(:x, :taken, value: v)` |
| Can't group by error type | Only messages exist | Use `details` or `where(...).map(&:type)` |
| Strict mode doesn't raise | `strict:` omitted | `add(..., strict: true)` |

</details>

## 参考

- `activemodel` 8.1.3：`lib/active_model/errors.rb`（`add`、`details`、`full_messages`、`of_kind?`、`group_by_attribute`、`as_json`）、`lib/active_model/error.rb`。
- [ActiveModel 的验证](/posts/activemodel-validations/) · [Rails 源码地图](/learning/rails-source-map/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activemodel/lib/active_model/errors.rb` | L273 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/errors.rb#L273) |
| `activemodel/lib/active_model/errors.rb` | L339-L350 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/errors.rb#L339-L350) |
| `activemodel/lib/active_model/errors.rb` | L392 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/errors.rb#L392) |

<!-- source-index:end -->
