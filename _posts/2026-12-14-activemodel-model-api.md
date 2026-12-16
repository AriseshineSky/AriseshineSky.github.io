---
title: "ActiveModel::Model 是什么：没有数据库的 ActiveRecord"
date: 2026-12-14 14:20:00 -0600
categories: [rails, internals]
tags: [rails, activemodel, model, api, validations, conversion, naming, attributes, form-with]
description: >-
  include ActiveModel::Model 得到的是 ActiveModel::API（属性赋值、验证、转换）加 Access。它和 ActiveRecord::Base
  共享表单/模型契约，差别在于有没有 Persistence 与带类型的 Attributes——这也解释了为什么表单对象可以直接丢给 form_with。
---

> 素材：`activemodel` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 相关：[Base 的模块拼装](/posts/activerecord-base-module-assembly/)（AR 那边 include 了 API）、[ActiveModel 的验证](/posts/activemodel-validations/)。

表单对象、搜索参数、导入行——这些"不是表但有验证和属性"的东西，标准答案就是 `include ActiveModel::Model`。
它到底给了什么？答案是 **`ActiveModel::API`**：一套与 `ActiveRecord::Base` 共享的接口，只是没有持久化。
但"属性赋值"和"带类型的 Attributes"是两码事，"共享接口"也没有字面上那么绝对；这篇把模块树、
每个模块的实际职责、`form_with` 依赖的协议，以及和 ActiveRecord 的真正边界拆开讲。

## TL;DR

- `include ActiveModel::Model`（`activemodel/lib/active_model/model.rb:44-45`）= `ActiveModel::API` + `ActiveModel::Access`。
- `ActiveModel::API`（`activemodel/lib/active_model/api.rb:59-68`）include `AttributeAssignment`、`Validations`、`Conversion`，并 `extend Naming`/`Translation`。
- 所以你会得到：`new(attrs)` 批量赋值、`valid?`/`errors`、`to_model`/`to_key`/`to_param`、`persisted?`（固定 `false`）、`model_name`（`form_with` 用）。
- **`AttributeAssignment` 只是调用 setter**：`attr_accessor :age` 收到的 `"18"` 不会变成 `18`。带类型/默认值的 `attribute :age, :integer` 要另外 `include ActiveModel::Attributes`。
- **没有**：`save`/`find`/`where`/关联/事务/回调/基于 DB schema 的类型与脏检查。
- `ActiveRecord::Base` 第一个 include 就是 `ActiveModel::API`（`activerecord/lib/active_record/base.rb:282-283`），所以两者的表单接口一致；AR 在其上叠了 `Persistence`、`ModelSchema`、自己的 `Attributes`、`Querying`、`Associations` 等。
- `persisted?` 默认 `false`——这就是"表单对象走 `POST`"的原因；要编辑语义就自己定义 `persisted?`/`to_key`/`id`。

<details markdown="1">
<summary>English</summary>

`include ActiveModel::Model` (`activemodel/lib/active_model/model.rb:44-45`) is `ActiveModel::API` plus `ActiveModel::Access`. `API` includes `AttributeAssignment`, `Validations`, `Conversion` and extends `Naming`/`Translation`, giving batch assignment, `valid?`/`errors`, `to_model`/`to_key`/`to_param`, a hardcoded `persisted? => false`, and `model_name` for `form_with`. But `AttributeAssignment` only calls setters — `"18"` stays a String unless you also include the separate `ActiveModel::Attributes` for typed, defaulted attributes. There is no persistence, querying, associations, transactions, callbacks, or schema-driven dirty tracking. `ActiveRecord::Base` includes the same `ActiveModel::API` first (`activerecord/lib/active_record/base.rb:282-283`), then adds `Persistence`, `ModelSchema`, its own AR `Attributes`, `Querying`, `Associations`, etc. Because `persisted?` is false by default, a form object posts as a new record; define `persisted?`/`to_key`/`id` for edit semantics.

</details>

## 一、模块树：两行 include 加一个 API

`ActiveModel::Model` 自身只有两行实质代码：

```ruby
# activemodel/lib/active_model/model.rb:42-45
module Model
  extend ActiveSupport::Concern
  include ActiveModel::API
  include ActiveModel::Access
end
```

`ActiveModel::Access` 很薄，只有两个按方法名取值的方法（`activemodel/lib/active_model/access.rb:8-14`）：

| 方法 | 返回 |
| --- | --- |
| `slice(:id, :name)` | `{ "id" => 1, "name" => "bob" }`（`HashWithIndifferentAccess`） |
| `values_at(:id, :name)` | `[1, "bob"]` |

真正的核心是 `ActiveModel::API`（`activemodel/lib/active_model/api.rb:59-68`）：

```ruby
module API
  extend ActiveSupport::Concern
  include ActiveModel::AttributeAssignment
  include ActiveModel::Validations
  include ActiveModel::Conversion

  included do
    extend ActiveModel::Naming
    extend ActiveModel::Translation
  end
  # ...
end
```

拼成一张类方法/实例方法地图：

```text
ActiveModel::Model
├── ActiveModel::API
│   ├── ActiveModel::AttributeAssignment   → new(hash) / assign_attributes / attributes=
│   ├── ActiveModel::Validations           → valid? / invalid? / errors / validates
│   ├── ActiveModel::Conversion            → to_model / to_key / to_param / to_partial_path
│   ├── extend ActiveModel::Naming         → 类方法 model_name（param_key/route_key/...）
│   ├── extend ActiveModel::Translation    → 类方法 human_attribute_name / i18n_scope
│   ├── initialize(attributes = {})        → assign_attributes(attributes); super()
│   └── persisted?                         → false
└── ActiveModel::Access                    → slice / values_at
```

<details markdown="1">
<summary>English · Module tree</summary>

`ActiveModel::Model` is just `include ActiveModel::API` + `include ActiveModel::Access`. `Access` only adds `slice`/`values_at`. `API` includes `AttributeAssignment`, `Validations`, `Conversion`, extends `Naming`/`Translation`, defines `initialize(attributes = {})` which calls `assign_attributes(attributes)` then `super()`, and defines `persisted?` as `false`.

</details>

## 二、API 的五个成员各自做什么

### 2.1 `AttributeAssignment`：只是"按 setter 批量赋值"

`API#initialize`（`activemodel/lib/active_model/api.rb:80-84`）做的就是：

```ruby
def initialize(attributes = {})
  assign_attributes(attributes) if attributes
  super()
end
```

`assign_attributes`（`activemodel/lib/active_model/attribute_assignment.rb:28-37`）先检查入参必须是可 `each_pair` 的 hash，然后过一遍 `sanitize_for_mass_assignment`（强参数保护），再循环调 setter（`activemodel/lib/active_model/attribute_assignment.rb:61-75`）：

```ruby
# 简化自 _assign_attribute
def _assign_attribute(k, v)
  public_send(:"#{k}=", v)
rescue NoMethodError
  respond_to?(:"#{k}=") ? raise : attribute_writer_missing(k.to_s, v)
end
```

三个推论：

1. **`attr_accessor :email` 就够了**，不需要 `attribute` 宏；赋值就是把原值原样传给 setter。
2. **没有 setter 会抛 `ActiveModel::UnknownAttributeError`**（由 `attribute_writer_missing`，`activemodel/lib/active_model/attribute_assignment.rb:56-58`）；想忽略/收集未知键可以覆盖它。
3. **传未 permit 的 `ActionController::Parameters` 会抛 `ActiveModel::ForbiddenAttributesError`**，因为 `sanitize_for_mass_assignment` 会检查 `permitted?`——和 AR 的批量赋值同款保护。

### 2.2 `Validations`：`valid?` 与 `errors`

`errors` 是懒创建的 `ActiveModel::Errors`（`activemodel/lib/active_model/validations.rb:330-332`）；`valid?` 先清空 errors 再跑验证（`activemodel/lib/active_model/validations.rb:363-372`）：

```ruby
def valid?(context = nil)
  current_context = validation_context
  context_for_validation.context = context
  errors.clear
  run_validations!
ensure
  context_for_validation.context = current_context
end
```

校验器通过 `read_attribute_for_validation(attr)` 读值，默认就是 `send(attr)`；所以只要属性有 reader，`validates :email, presence: true` 就能工作。详细机制见 [ActiveModel 的验证](/posts/activemodel-validations/)。

### 2.3 `Conversion`：`to_model` / `to_key` / `to_param` / `to_partial_path`

（`activemodel/lib/active_model/conversion.rb:49-105`）

| 方法 | 行为 |
| --- | --- |
| `to_model` | 返回 `self` |
| `to_key` | 如果 `respond_to?(:id)` 且 `id` 为真，返回 `Array(id)`；否则 `nil` |
| `to_param` | 只有 `persisted? && to_key && key.all?` 时返回 join 后的字符串，否则 `nil` |
| `to_partial_path` | 由 `model_name.collection`/`model_name.element` 生成，如 `"signup_forms/signup_form"` |

注意：**`persisted?` 不在 `Conversion` 里**，它定义在 `API` 中并固定返回 `false`（`activemodel/lib/active_model/api.rb:95-97`）；`Conversion#to_param` 只是调用它。旧版本文章把它归到 Conversion 不准确，这里顺手改正。

### 2.4 `Naming` 与 `Translation`：表单和 i18n 的命名协议

`model_name` 是类方法，返回按类名推导并缓存的 `ActiveModel::Name`（`activemodel/lib/active_model/naming.rb:269-276`）：

```ruby
class SignupForm
  include ActiveModel::Model
end

SignupForm.model_name.param_key  # => "signup_form"
SignupForm.model_name.route_key  # => "signup_forms"
```

`model_name` 提供 `name`/`singular`/`plural`/`element`/`collection`/`param_key`/`route_key`/`singular_route_key`/`i18n_key`/`human`，`form_with`、URL helper、错误消息和 partial 路径都从这里取名字。`Translation` 提供 `human_attribute_name` 与 `i18n_scope`（默认 `:activemodel`，`activemodel/lib/active_model/translation.rb:28-48`）。

<details markdown="1">
<summary>English · What the five modules do</summary>

`API#initialize` calls `assign_attributes`, which requires an `each_pair`-capable hash, runs strong-parameter sanitization, then calls each setter via `public_send`; a missing setter triggers `attribute_writer_missing` → `UnknownAttributeError`, and unpermitted `ActionController::Parameters` raises `ForbiddenAttributesError`.

`Validations` lazily builds `errors` and `valid?` clears errors then runs validations; validators read values through `read_attribute_for_validation`, which defaults to `send`. `Conversion` provides `to_model` (self), `to_key` (`[id]` when `id` is present else nil), `to_param` (only when `persisted?` and all key values present), and `to_partial_path`; `persisted?` itself is defined in `API` and returns false. `Naming` caches an `ActiveModel::Name` giving `param_key`/`route_key` and friends; `Translation` adds `human_attribute_name` and `i18n_scope`.

</details>

## 三、最容易混的一点：`AttributeAssignment` ≠ `Attributes`

`include ActiveModel::Model` 只拿到**赋值**，拿不到**类型系统**。区别用一个例子最清楚：

```ruby
class RawForm
  include ActiveModel::Model
  attr_accessor :email, :age
  validates :email, presence: true
end

RawForm.new(email: "a@b.com", age: "18").age  # => "18"（还是字符串）
```

要 `attribute :age, :integer, default: 0`，必须自己再 include `ActiveModel::Attributes`（`activemodel/lib/active_model/attributes.rb:30-37` 与 `activemodel/lib/active_model/attributes.rb:59-62`）：

```ruby
class SignupForm
  include ActiveModel::Model
  include ActiveModel::Attributes

  attribute :email, :string
  attribute :age, :integer, default: 0

  validates :email, presence: true
end

form = SignupForm.new(email: "a@b.com", age: "18")
form.age                          # => 18（cast 成 Integer）
SignupForm.attribute_names        # => ["email", "age"]
SignupForm.attribute_types["age"] # => ActiveModel::Type::Integer
```

`Attributes` 带来的是 `attribute` DSL、`attribute_names`、`attribute_types`、`type_for_attribute`、默认值和 cast；它内部 include `AttributeRegistration` 与 `AttributeMethods`，每次 `attribute` 之后定义 getter/setter。它**不包含** `Persistence`，也不包含 `ActiveModel::Dirty`——要 `changed?`/`changes` 得另外处理脏检查。

所以最初的句子"差别只在有没有 Persistence 与 Attributes"更准确的写法是：

- 对**表单对象/模型契约**来说，ActiveModel 缺的是持久化与带类型的 schema 属性；
- 但 `ActiveModel::Model` 本身不含 `Attributes`；`ActiveModel::Attributes` 是可选的第二个 include；
- `ActiveRecord::Base` 用的也不是 `ActiveModel::Attributes`，而是自己那套由数据库 schema 驱动的 `ActiveRecord::Attributes` + `AttributeSet` + `AttributeMethods::Dirty`。

<details markdown="1">
<summary>English · Attribute assignment is not typed Attributes</summary>

`Model`/`API` only give mass assignment: with `attr_accessor :age`, assigning `"18"` leaves the value as the String `"18"`. Typed attributes, defaults, casting, `attribute_names`/`attribute_types` come from a separate `include ActiveModel::Attributes` (`attribute :age, :integer, default: 0`). `Attributes` does not add persistence or `ActiveModel::Dirty`. So "the difference is Persistence and Attributes" is shorthand for the form/model contract: Model itself does not include Attributes; ActiveRecord does not literally include `ActiveModel::Attributes` either — it has its own schema-driven `ActiveRecord::Attributes` plus `AttributeSet` and dirty tracking.

</details>

## 四、`ActiveRecord::Base` 到底比它多什么

`ActiveRecord::Base` 的第一行 include 就是 `ActiveModel::API`（`activerecord/lib/active_record/base.rb:282-283`），随后才叠上自己的模块（`activerecord/lib/active_record/base.rb:299-331`）：

```ruby
class Base
  include ActiveModel::API

  include Core            # Core 里 include 了 ActiveModel::Access
  include Persistence
  include ModelSchema
  ...
  include Validations
  include Attributes      # ActiveRecord::Attributes（不是 ActiveModel::Attributes）
  include AttributeMethods
  include Callbacks
  include Associations
  include Transactions
  ...
end
```

其中 `Core` 又 include 了 `ActiveModel::Access`（`activerecord/lib/active_record/core.rb:9-11`）。

| 能力 | `ActiveModel::Model` | `ActiveRecord::Base` |
| --- | --- | --- |
| `new(hash)` / `assign_attributes` | ✅ `AttributeAssignment` | ✅ 同一个 `ActiveModel::API`（另叠 `ActiveRecord::AttributeAssignment` 处理 multiparameter/nested） |
| `valid?` / `errors` | ✅ | ✅ |
| `model_name` / `to_key` / `to_param` | ✅ | ✅ |
| `slice` / `values_at` | ✅ `ActiveModel::Access` | ✅ `ActiveRecord::Core` include 了 `ActiveModel::Access` |
| 类型转换 / 默认值 | 需另 include `ActiveModel::Attributes` | ✅ 由 DB schema 推导；`ActiveRecord::Attributes` 可覆写 |
| 脏检查 | 需另 include `ActiveModel::Dirty` | ✅ `AttributeMethods::Dirty` |
| `persisted?` | 固定 `false` | 真实持久化状态 |
| `save` / `update` / `destroy` / `reload` | ❌ | ✅ `Persistence` |
| `find` / `where` / SQL / 关联 | ❌ | ✅ `Querying` / `Associations` |
| 回调 / 事务 / 时间戳 / 锁 | ❌ | ✅ `Callbacks` / `Transactions` / `Timestamp` / `Locking` |

一句话：**AR = `ActiveModel::API`（共享基础契约）+ Persistence + schema 驱动的类型/属性/脏检查 + Querying/Associations/Transactions/Callbacks**。表单接口一样，是因为两边都实现了 `ActiveModel::API`。

<details markdown="1">
<summary>English · What ActiveRecord::Base adds</summary>

`ActiveRecord::Base` includes `ActiveModel::API` first, then `Core` (which includes `ActiveModel::Access`), `Persistence`, `ModelSchema`, ActiveRecord's own `Attributes`, `AttributeMethods`, `Callbacks`, `Associations`, `Transactions`, and many more. Both share assignment, validation, naming and conversion; AR adds persistence, schema-derived typed attributes/casting, dirty tracking, querying, associations, callbacks and transactions.

</details>

## 五、为什么表单对象可以直接丢给 `form_with`

`form_with model: @form` 不需要数据库模型，它只按下面这套协议向对象提问：

| `form_with` / FormBuilder 需要 | 由谁提供 | 表单对象里的表现 |
| --- | --- | --- |
| `to_model` | `Conversion` | 返回 `self` |
| `model_name`（`param_key`/`route_key`/`singular_route_key`） | `Naming` | 字段名 `signup_form[email]`、路由 `signup_forms` |
| `persisted?` | `API`（默认 `false`） | `false` → `POST` 集合路径；`true` + key → `PATCH` 成员路径 |
| `to_key` / `to_param` | `Conversion` | 编辑时拼 `/signup_forms/:id` |
| `errors` | `Validations` | 校验失败时渲染字段错误 |

完整例子：

```ruby
# app/forms/signup_form.rb
class SignupForm
  include ActiveModel::Model

  attr_accessor :email, :age
  validates :email, presence: true
end
```

```erb
<%# app/views/signups/new.html.erb %>
<%= form_with model: @form do |f| %>
  <%= f.email_field :email %>
  <%= f.number_field :age %>
<% end %>
```

渲染出的表单：字段名 `signup_form[email]` / `signup_form[age]`，提交到 `POST /signup_forms`；值来自 `@form.email`/`@form.age`，错误来自 `@form.errors`。

```ruby
# controller
def create
  @form = SignupForm.new(params.require(:signup_form).permit(:email, :age))
  if @form.valid?
    SignupService.call(@form)     # 持久化是 service 的事
  else
    render :new, status: :unprocessable_entity
  end
end
```

### 5.1 编辑语义：自己补 `persisted?` / `to_key`

因为 `persisted?` 默认 `false`，表单对象默认永远按"新建"处理（`POST`）。要让它生成 `PATCH /profile_forms/:id`：

```ruby
class ProfileForm
  include ActiveModel::Model

  attr_accessor :id, :name

  def persisted? = id.present?
  def to_key = persisted? ? [id] : nil
end
```

类名决定 `model_name`；如果类名和路由不一致，覆盖 `self.model_name`（或改类名），不要靠改参数键硬凑。

<details markdown="1">
<summary>English · Why form_with accepts a plain ActiveModel object</summary>

`form_with model: @form` only asks for the model protocol: `to_model`, `model_name` (field prefix and route keys), `persisted?` (POST vs PATCH), `to_key`/`to_param` (member URL), and `errors` (field errors). `ActiveModel::API` supplies all of them; no `save`, schema, or database connection is needed. The field names come out as `signup_form[email]`, the form posts to `/signup_forms`, and controller validation plus re-rendering handles errors. Because `persisted?` defaults to false, form objects post as new records; define `persisted?`, `to_key` and `id` (and override `model_name` if needed) to get edit semantics.

</details>

## 六、运行时探针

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
puts f.model_name.route_key      # "signup_forms"
puts f.persisted?.inspect        # false
puts f.to_key.inspect            # nil
puts f.age.inspect               # "18"（没 cast）
puts f.respond_to?(:save)        # false（没有 Persistence）

class TypedSignupForm
  include ActiveModel::Model
  include ActiveModel::Attributes
  attribute :email, :string
  attribute :age, :integer, default: 0
  validates :email, presence: true
end

t = TypedSignupForm.new(email: "a@b.com", age: "18")
puts t.age.inspect                       # 18（cast 成 Integer）
puts TypedSignupForm.attribute_names.inspect
puts t.respond_to?(:save)                # false（Attributes 也不带持久化）
```

两个类的输出对比就是核心区别：`SignupForm` 只有模型契约，`TypedSignupForm` 多了类型系统，但两者都没有 `save`。

<details markdown="1">
<summary>English · Runtime probe</summary>

The probe demonstrates both sides: a plain `include ActiveModel::Model` class validates, exposes `model_name`, is not persisted, and has no `save`, while `age` stays the String `"18"`. Adding `include ActiveModel::Attributes` with `attribute :age, :integer` casts to `18` and adds `attribute_names`, but still has no persistence.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| `age` 传 `"18"` 出来还是字符串 | 只有 `AttributeAssignment`，没有类型系统 | `include ActiveModel::Attributes` 并用 `attribute :age, :integer`，或手动 cast |
| 表单对象提交走了 POST | `persisted?` 默认 `false` | 定义 `persisted?`/`to_key`/`id` |
| 想用 `form_with` 但字段名不对 | `model_name` 来自类名 | 覆盖 `self.model_name` 或改名 |
| `new(attrs)` 抛 `UnknownAttributeError` | 没有对应 setter | 定义 `attr_accessor`/`attribute`，或覆盖 `attribute_writer_missing` |
| 传 params 抛 `ForbiddenAttributesError` | `AttributeAssignment` 的强参数保护 | 控制器 `params.require(...).permit(...)` |
| 覆盖 `initialize` 后赋值失效 | 没调 `super` | 在自定义 `initialize` 里调 `super`（或 `super(attrs)`） |
| 需要保存到数据库 | 没有 `Persistence` | 用 `ActiveRecord::Base`，或在 service 里落库 |
| 想要脏检查 | Model 不带 Dirty | `include ActiveModel::Dirty` 并确保属性方法已定义 |
| 需要关联 | 没有 `Associations` | 手动组合，或改用 AR |

<details markdown="1">
<summary>English · Troubleshooting</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| `age` stays a String | Only `AttributeAssignment`, no type system | Include `ActiveModel::Attributes` and declare `attribute :age, :integer`, or cast manually |
| Form submits as POST | `persisted?` defaults to false | Define `persisted?`/`to_key`/`id` |
| Wrong field names in `form_with` | `model_name` derives from the class | Override `self.model_name`, or rename the class |
| `new(attrs)` raises `UnknownAttributeError` | No setter for that key | Define `attr_accessor`/`attribute`, or override `attribute_writer_missing` |
| Passing params raises `ForbiddenAttributesError` | Strong-parameter protection in `AttributeAssignment` | Permit in the controller |
| Custom `initialize` loses attributes | `super` not called | Call `super` |
| Needs persistence | No `Persistence` | Use ActiveRecord, or save in a service |
| Wants dirty tracking | Model has no Dirty | Include `ActiveModel::Dirty` and define attribute methods |
| Needs associations | No `Associations` | Compose manually, or switch to AR |

</details>

## 参考

- `activemodel` 8.1.3：`lib/active_model/model.rb`（`include API/Access`）、`lib/active_model/api.rb`（四个 include 与两个 extend、`initialize`、`persisted?`）、`lib/active_model/attribute_assignment.rb`（setter/强参数/未知属性）、`lib/active_model/attributes.rb`（typed attributes）、`lib/active_model/conversion.rb`、`lib/active_model/naming.rb`、`lib/active_model/translation.rb`。
- `activerecord` 8.1.3：`lib/active_record/base.rb`（模块清单）、`lib/active_record/core.rb`（include `ActiveModel::Access`）。
- [Base 的模块拼装](/posts/activerecord-base-module-assembly/) · [ActiveModel 的验证](/posts/activemodel-validations/)
- [Rails 源码地图](/learning/rails-source-map/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（Rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activemodel/lib/active_model/model.rb` | L44-L45 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/model.rb#L44-L45) |
| `activemodel/lib/active_model/api.rb` | L59-L68 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/api.rb#L59-L68) |
| `activemodel/lib/active_model/api.rb` | L80-L84 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/api.rb#L80-L84) |
| `activemodel/lib/active_model/api.rb` | L95-L97 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/api.rb#L95-L97) |
| `activerecord/lib/active_record/base.rb` | L282-L283 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/base.rb#L282-L283) |
| `activerecord/lib/active_record/base.rb` | L299-L331 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/base.rb#L299-L331) |
| `activemodel/lib/active_model/access.rb` | L8-L14 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/access.rb#L8-L14) |
| `activemodel/lib/active_model/attribute_assignment.rb` | L28-L37 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/attribute_assignment.rb#L28-L37) |
| `activemodel/lib/active_model/attribute_assignment.rb` | L56-L58 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/attribute_assignment.rb#L56-L58) |
| `activemodel/lib/active_model/attribute_assignment.rb` | L61-L75 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/attribute_assignment.rb#L61-L75) |
| `activemodel/lib/active_model/validations.rb` | L330-L332 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/validations.rb#L330-L332) |
| `activemodel/lib/active_model/validations.rb` | L363-L372 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/validations.rb#L363-L372) |
| `activemodel/lib/active_model/conversion.rb` | L49-L105 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/conversion.rb#L49-L105) |
| `activemodel/lib/active_model/naming.rb` | L269-L276 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/naming.rb#L269-L276) |
| `activemodel/lib/active_model/translation.rb` | L28-L48 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/translation.rb#L28-L48) |
| `activemodel/lib/active_model/attributes.rb` | L30-L37 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/attributes.rb#L30-L37) |
| `activemodel/lib/active_model/attributes.rb` | L59-L62 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/attributes.rb#L59-L62) |
| `activerecord/lib/active_record/core.rb` | L9-L11 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/core.rb#L9-L11) |

<!-- source-index:end -->
