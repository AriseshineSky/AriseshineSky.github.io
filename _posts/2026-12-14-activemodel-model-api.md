---
title: "ActiveModel::Model 是什么：没有数据库的 ActiveRecord"
date: 2026-12-14 14:20:00 -0600
categories: [rails, internals]
tags: [rails, activemodel, model, api, validations, conversion, naming]
description: >-
  include ActiveModel::Model 得到的是 ActiveModel::API（属性赋值、验证、转换）加 Access。它和 ActiveRecord::Base
  共享大部分接口，差别只在有没有 Persistence 与 Attributes——这也解释了为什么表单对象可以直接丢给 form_with。
---

> 素材：`activemodel` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 相关：[Base 的模块拼装](/posts/activerecord-base-module-assembly/)（AR 那边 include 了 API）、[ActiveModel 的验证](/posts/activemodel-validations/)。

表单对象、搜索参数、导入行——这些"不是表但有验证和属性"的东西，标准答案就是 `include ActiveModel::Model`。
它到底给了什么？答案是 **`ActiveModel::API`**：一套与 `ActiveRecord::Base` 共享的接口，只是没有持久化。

## TL;DR

- `include ActiveModel::Model`（`model.rb:44-45`）= `ActiveModel::API` + `ActiveModel::Access`。
- `ActiveModel::API`（`api.rb:61-67`）include `AttributeAssignment`、`Validations`、`Conversion`，并 `extend Naming`/`Translation`。
- 所以你会得到：`new(attrs)` 批量赋值、`valid?`/`errors`、`to_model`/`to_key`/`persisted?`、`model_name`（用于 `form_with`）。
- **没有**：`save`、`find`、`where`、关联、脏检查（除了 `AttributeAssignment` 提供的赋值）。
- `persisted?` 默认 `false`——这就是"表单对象永远走 create 分支"的原因；要改就自己定义。
- 与 `ActiveRecord::Base` 的关系：AR 的 `Base` 第一个 include 就是 `ActiveModel::API`，所以两者的表单接口一致。

<details markdown="1">
<summary>English</summary>

`include ActiveModel::Model` brings `ActiveModel::API` (attribute assignment, validations, conversion) plus `Access`, and extends `Naming`/`Translation`. That gives batch assignment, `valid?`/`errors`, `to_model`/`to_key`/`persisted?` and `model_name` (what `form_with` needs) — but no `save`, `find`, associations or dirty tracking, and `persisted?` is false by default. ActiveRecord's `Base` includes the same `API` module first, which is why both work with the same form helpers.

</details>

## 一、两行 include

```ruby
# activemodel/lib/active_model/model.rb:44-45
include ActiveModel::API
include ActiveModel::Access
```

源码：`activemodel/lib/active_model/model.rb:44-45`。

`Access` 提供 `slice`/`values_at` 这类按属性名取值的便利方法。真正的核心是 `API`：

```ruby
# activemodel/lib/active_model/api.rb:61-67
include ActiveModel::AttributeAssignment
include ActiveModel::Validations
include ActiveModel::Conversion

included do
  extend ActiveModel::Naming
  extend ActiveModel::Translation
```

源码：`activemodel/lib/active_model/api.rb:61-67`。

四个模块各管一件事：

| 模块 | 提供 |
| --- | --- |
| `AttributeAssignment` | `new(name: "x")`、`assign_attributes` |
| `Validations` | `valid?`、`errors`、`validate`（见[验证篇](/posts/activemodel-validations/)） |
| `Conversion` | `to_model`、`to_key`、`to_param`、`persisted?` |
| `Naming`（extend） | `model_name`——`form_with` 靠它推 URL 与字段名 |
| `Translation`（extend） | `human_attribute_name` 等 i18n 入口 |

<details markdown="1">
<summary>English</summary>

`Access` adds `slice`/`values_at`; `API` is the substance: `AttributeAssignment` for batch assignment, `Validations` for `valid?`/`errors`, `Conversion` for the form-object protocol, and `Naming`/`Translation` extended for `model_name` and i18n.

</details>

## 二、与 ActiveRecord::Base 的差别

| 能力 | `ActiveModel::Model` | `ActiveRecord::Base` |
| --- | --- | --- |
| 批量赋值 | ✅ | ✅（同一个 `AttributeAssignment`） |
| 验证 | ✅ | ✅ |
| `model_name` / `to_key` | ✅ | ✅ |
| `save` / `update` | ❌ | ✅（`Persistence`） |
| `find` / `where` | ❌ | ✅（`Querying`） |
| 关联 | ❌ | ✅（`Associations`） |
| 脏检查 | 部分（赋值层面） | ✅（`AttributeMethods::Dirty`） |

**差的正是 `Persistence`**——这也是 [Base 那篇](/posts/activerecord-base-module-assembly/)里 `include ActiveModel::API` 排在第一位的意义：AR 只是"在 API 之上加了持久化"。

<details markdown="1">
<summary>English</summary>

Everything except persistence is shared; ActiveRecord adds `Persistence`, `Querying`, associations and dirty tracking on top of the same `API`.

</details>

## 三、persisted? 为什么永远是 false

`Conversion#persisted?` 默认返回 `false`（不可写数据库的对象没有"已保存"概念）。这带来两个实际影响：

1. **`form_with model: form_object` 走 `POST`**（新建），不会走 `PATCH`；
2. 提交后 `form_object.errors` 能正常渲染，但**不会自动 reload**（因为没有 id 可查）。

要让一个 ActiveModel 对象支持"编辑"语义，得自己定义 `persisted?`、`to_key`、`id`：

```ruby
class ProfileForm
  include ActiveModel::Model
  attr_accessor :id, :name

  def persisted? = id.present?
  def to_key = persisted? ? [id] : nil
end
```

<details markdown="1">
<summary>English</summary>

`persisted?` is false by default, so `form_with model:` issues a POST and never reloads after submit. Define `persisted?`, `to_key` and `id` to opt into edit semantics.

</details>

## 四、验证

```ruby
# am_model_probe.rb —— bin/rails runner
class SignupForm
  include ActiveModel::Model
  attr_accessor :email, :age
  validates :email, presence: true
end

f = SignupForm.new(email: "", age: "18")
puts f.valid?.inspect            # false
puts f.errors.full_messages.inspect
puts f.model_name.param_key      # "signup_form"
puts f.persisted?.inspect        # false
puts f.to_key.inspect            # nil

puts f.respond_to?(:save)        # false（没有 Persistence）
```

五行输出对应五个结论：**验证可用 / 错误可读 / 命名可用于表单 / 不算已持久化 / 没有 save**。

<details markdown="1">
<summary>English</summary>

The probe shows validations, readable errors, `model_name` for forms, `persisted?` false, `to_key` nil and no `save`.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 表单对象提交走了 POST | `persisted?` 默认 false | 定义 `persisted?`/`to_key`/`id` |
| 想用 `form_with` 但字段名不对 | `model_name` 来自类名 | 覆盖 `self.model_name` 或改名 |
| 需要保存到数据库 | 没有 `Persistence` | 用 `ActiveRecord::Base`，或在 service 里落库 |
| 想要脏检查 | 只有赋值层 | 加 `include ActiveModel::Dirty` + `define_attribute_methods` |
| 需要关联 | 没有 `Associations` | 手动组合，或改用 AR |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Form submits as POST | `persisted?` is false | Define `persisted?`/`to_key`/`id` |
| Wrong field names in `form_with` | `model_name` derives from the class | Override it, or rename the class |
| Needs persistence | No `Persistence` | Use ActiveRecord, or save in a service |
| Wants dirty tracking | Only assignment | Include `ActiveModel::Dirty` and define attributes |
| Needs associations | No `Associations` | Compose manually, or switch to AR |

</details>

## 参考

- `activemodel` 8.1.3：`lib/active_model/model.rb`（`include API/Access`）、`lib/active_model/api.rb`（四个 include 与两个 extend）、`lib/active_model/conversion.rb`、`lib/active_model/naming.rb`。
- [Base 的模块拼装](/posts/activerecord-base-module-assembly/) · [ActiveModel 的验证](/posts/activemodel-validations/)
- [Rails 源码地图](/learning/rails-source-map/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `model.rb` | L44-L45 | [查看](https://github.com/rails/rails/blob/v8.1.3/model.rb#L44-L45) |
| `api.rb` | L61-L67 | [查看](https://github.com/rails/rails/blob/v8.1.3/api.rb#L61-L67) |
| `activemodel/lib/active_model/model.rb` | L44-L45 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/model.rb#L44-L45) |
| `activemodel/lib/active_model/api.rb` | L61-L67 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/api.rb#L61-L67) |

<!-- source-index:end -->
