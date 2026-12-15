---
title: "属性、类型与脏检查：值在哪一层被改了类型"
date: 2026-12-14 10:55:00 -0600
categories: [rails, internals]
tags: [rails, activerecord, activemodel, types, attributes, dirty-tracking, schema-cache, serialization]
description: >-
  attribute_types 不是从数据库现查出来的表：它是 load_schema! 里由 columns_hash 逐个 fetch_cast_type 得到的，
  自定义 attribute 再覆盖同一个 hash。Type 只做三件事（cast/serialize/deserialize），脏检查比较的是
  Attribute 里保存的原值，而不是再去问数据库。
---

> 素材：`activerecord` 8.1.3、`activemodel` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[AttributeSet 与脏检查](/posts/activemodel-attribute-set-dirty/)（本篇补 AR 侧的 type 注册）。

"这个字段怎么变成整数的"——答案不在 model 里，而在 `attribute_types` 这张 hash 里。它由 schema 加载时构建，
`Type` 对象负责三件事，脏检查比较的是 `Attribute` 里存的原值。三层各管一段，混在一起就会得出"Rails 类型不可靠"的错误结论。

## TL;DR

- `load_schema!` 从 `schema_cache.columns_hash(table_name)` 取列信息，按 `only_columns`/`ignored_columns` 裁剪，**冻结**成 `@columns_hash`，然后调用 `_default_attributes` 预计算类型。
- 每个列的类型来自 `column.fetch_cast_type(connection)`；`immutable_strings_by_default` 打开时再套 `to_immutable_string`。
- 自定义 `attribute :foo, MyType` 走 `activerecord/lib/active_record/attributes.rb:249`：**直接往 `attribute_types[name]` 里塞**，所以它覆盖数据库推断出来的类型。
- `Type` 只有三个入口：`cast`（用户输入 → 内存值）、`serialize`（内存值 → 数据库值）、`deserialize`（数据库值 → 内存值）。
- 脏检查不重查数据库：`Attribute` 保存 `original_attribute`，`changed?` 比较的是"当前值 vs 原值"。
- `reset_column_information` 会 `undefine_attribute_methods` + 清 schema cache，所以它之后类型会重建。

<details markdown="1">
<summary>English</summary>

`attribute_types` is not queried from the database on demand: `load_schema!` reads `columns_hash` from the schema cache, slices it by `only_columns`/`ignored_columns`, freezes it, and precomputes types. Each column's type comes from `column.fetch_cast_type(connection)`, optionally wrapped by `to_immutable_string`. A custom `attribute :foo, MyType` simply writes into `attribute_types[name]`, overriding the inferred type. `Type` has three entry points — `cast`, `serialize`, `deserialize` — and dirty tracking never re-queries: `Attribute` keeps `original_attribute`, so `changed?` compares current against original.

</details>

## 一、attribute_types 是怎么建出来的

```ruby
# activerecord/lib/active_record/model_schema.rb:604-619
def load_schema!
  unless table_name
    raise ActiveRecord::TableNotSpecified, "#{self} has no table configured. Set one with #{self}.table_name="
  end

  columns_hash = schema_cache.columns_hash(table_name)
  if only_columns.present?
    columns_hash = columns_hash.slice(*only_columns)
  elsif ignored_columns.present?
    columns_hash = columns_hash.except(*ignored_columns)
  end
  @columns_hash = columns_hash.freeze

  _default_attributes # Precompute to cache DB-dependent attribute types
end
```

源码：`activerecord/lib/active_record/model_schema.rb:604-619`。

三件事值得记：

1. **列信息来自 schema cache**，不是每次查询数据库——所以 `db:schema:cache:dump` 能让启动变快；
2. `only_columns` / `ignored_columns` 在这里生效，`ignored_columns` 就是"读 schema 但让 AR 当它不存在"的实现位置；
3. **`_default_attributes` 是空调用**：它的副作用才是目的（预计算类型），注释里写得很清楚。

```ruby
# :643-651
def type_for_column(connection, column)
  type = column.fetch_cast_type(connection)

  if immutable_strings_by_default && type.respond_to?(:to_immutable_string)
    type = type.to_immutable_string
  end
```

源码：`activerecord/lib/active_record/model_schema.rb:643-651`。

`fetch_cast_type` 是适配器的方法：Postgres 的 `jsonb`、MySQL 的 `bit`、SQLite 的 `datetime` 各给自己的类型对象。
`immutable_strings_by_default` 打开后，字符串列会被包成不可变字符串类型——这是 Rails 7 起"冻结字符串"行为的实现点。

## 二、自定义 attribute 覆盖整个 hash 位置

```ruby
# activerecord/lib/active_record/attributes.rb:249
attribute_types[name] = cast_type
```

源码：`activerecord/lib/active_record/attributes.rb:249`。

`attribute :price, :integer` 或 `attribute :settings, MyCustomType.new` 都走这里：**直接替换 `attribute_types` 中的那一项**。
所以：

- 自定义类型优先于数据库推断——两者不叠加；
- 改完要调 `reset_column_information` 才能看到新类型（因为 `@columns_hash` 已冻结）；
- `attribute` DSL 也支持 `default:`，默认值会进入 `_default_attributes`，在 `AttributeSet::Builder` 里被使用（`activerecord/lib/active_record/model_schema.rb:436-440`）。

<details markdown="1">
<summary>English</summary>

`load_schema!` takes columns from the schema cache (so a dumped cache speeds boot), applies `only_columns`/`ignored_columns`, freezes the hash and calls `_default_attributes` purely for its side effect of precomputing types. `type_for_column` asks the adapter for a cast type and optionally wraps strings as immutable.

A custom `attribute` writes straight into `attribute_types`, replacing — not layering over — the inferred type; you need `reset_column_information` to see it, since `@columns_hash` is frozen. Defaults land in `_default_attributes` and feed `AttributeSet::Builder`.

</details>

## 三、Type 的三个入口

```ruby
# activemodel/lib/active_model/type/value.rb:43-70
def deserialize(value)
...
def cast(value)
...
def serialize(value)
```

源码：`activemodel/lib/active_model/type/value.rb:43-70`。

| 入口 | 方向 | 典型实现 |
| --- | --- | --- |
| `cast` | 用户/查询输入 → 内存值 | `"42"` → `42`；日期字符串 → `Date` |
| `serialize` | 内存值 → 数据库值 | `Time` → 带时区的字符串；`Hash` → JSON |
| `deserialize` | 数据库值 → 内存值 | `"2026-12-14"` → `Date` |

基类 `Value` 的默认实现都是"原样返回"，子类只覆写需要的那个（`cast_value` 在 `:152`）。
这条设计解释了为什么"自定义类型只实现 cast 就行"——serialize 默认原样，适配器再处理。

脏检查在这里只占一格：`Attribute` 同时持有当前值与 `original_attribute`，`changed?` 比较两者。
所以 **Type 变了，脏检查的结论也可能变**（同一个字符串在 `String` 与 `Integer` 下是不同的值）——这是升级类型时的隐性风险。

<details markdown="1">
<summary>English</summary>

`Type` has three entry points — `cast` (input to memory), `serialize` (memory to database), `deserialize` (database to memory) — and the base `Value` passes values through, so subclasses usually override only `cast_value`. Dirty tracking sits on top: an `Attribute` holds both the current value and `original_attribute`, so changing the type can change what "changed" means — a hidden risk when upgrading types.

</details>

## 四、验证：类型与脏检查

```ruby
# types_probe.rb —— 只依赖 sqlite3
require "active_record"
ActiveRecord::Base.establish_connection(adapter: "sqlite3", database: ":memory:")
ActiveRecord::Schema.define do
  create_table(:items) { |t| t.integer :quantity; t.string :name }
end
class Item < ActiveRecord::Base
  attribute :quantity, :string   # 覆盖数据库推断的类型
end

i = Item.new(quantity: 42)
puts i.quantity.class                   # String（被 attribute 覆盖）
puts Item.attribute_types["quantity"].class
puts i.changed?                          # true
puts i.changes_to_save.inspect           # {"quantity"=>[nil, "42"]}

Item.reset_column_information
puts Item.attribute_types["quantity"].class  # 仍是自定义类型（DSL 未撤销）
```

输出说明两件事：**自定义 attribute 覆盖了 integer 列**，且**脏检查记录的是 cast 之后的值**（`"42"` 而不是 `42`）。

<details markdown="1">
<summary>English</summary>

The script overrides an integer column with a string attribute and shows that `attribute_types` reflects the override while dirty tracking records the **cast** value (`"42"`), not the raw input. `reset_column_information` rebuilds schema-derived state but not the DSL override.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 字段类型和列类型不一致 | 有 `attribute` DSL 覆盖 | 查 `Model.attribute_types["col"]` |
| 改了 `ignored_columns` 不生效 | `@columns_hash` 已冻结 | 部署后重启（或 `reset_column_information`，仅限控制台） |
| 升级后脏检查行为变了 | 类型换了，原值/当前值都换了类型 | 升级前用脚本比对 `changes_to_save` |
| 时间总是差几小时 | `serialize` 走的是 `default_timezone` | 查 `ActiveRecord.default_timezone` 与 `time_zone_aware_attributes` |
| 自定义类型不生效 | 只在 `cast` 里写了逻辑 | 记住三个方向：cast / serialize / deserialize |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Column type and model type disagree | An `attribute` override | Inspect `attribute_types["col"]` |
| `ignored_columns` change doesn't apply | The hash is frozen | Restart (or reset in a console only) |
| Dirty tracking changed after an upgrade | Types changed, so values changed | Compare `changes_to_save` in a script before upgrading |
| Times are hours off | `serialize` respects `default_timezone` | Check `ActiveRecord.default_timezone` / `time_zone_aware_attributes` |
| A custom type does nothing | Only `cast` was overridden | Remember all three directions |

</details>

## 参考

- `activerecord` 8.1.3：`lib/active_record/model_schema.rb`（`load_schema!`、`type_for_column`、`attributes_builder`、`reset_column_information`）、`lib/active_record/attributes.rb`（`attribute_types[name] =`）。
- `activemodel` 8.1.3：`lib/active_model/type/value.rb`（`cast`/`serialize`/`deserialize`/`cast_value`）。
- [AttributeSet 与脏检查](/posts/activemodel-attribute-set-dirty/) · [Active Record 源码研究](/learning/rails-activerecord/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activerecord/lib/active_record/attributes.rb` | L249 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/attributes.rb#L249) |
| `activerecord/lib/active_record/model_schema.rb` | L436-L440 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/model_schema.rb#L436-L440) |
| `activerecord/lib/active_record/model_schema.rb` | L604-L619 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/model_schema.rb#L604-L619) |
| `activerecord/lib/active_record/model_schema.rb` | L643-L651 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/model_schema.rb#L643-L651) |
| `activemodel/lib/active_model/type/value.rb` | L43-L70 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/type/value.rb#L43-L70) |

<!-- source-index:end -->
