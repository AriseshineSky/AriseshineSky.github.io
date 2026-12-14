---
title: "ActiveModel 的类型系统：一个可注册的五方法对象"
date: 2026-12-14 13:50:00 -0600
categories: [rails, internals]
tags: [rails, activemodel, types, casting, serialization, registry, attributes]
description: >-
  类型不是类上的魔法，而是一张可注册的表：ActiveModel::Type.register(:string, ...)，AR 按列名查出对应实例。
  每个类型只需要实现 cast / serialize / deserialize 里它关心的方向，基类 Value 负责原样透传。
---

> 素材：`activemodel` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[属性与脏检查](/posts/activemodel-attribute-set-dirty/)（类型挂在 Attribute 上）、[属性、类型与脏检查](/posts/activerecord-attribute-types/)（AR 侧怎么建表）。

"Rails 的类型系统"听起来很抽象，实际上就是一个**注册表 + 五个方法**。
理解它，就能回答"为什么 `attribute :x, :integer` 会把 `'abc'` 变成 0"以及"自定义类型该实现哪几个方法"。

## TL;DR

- `ActiveModel::Type` 里有一张注册表（`@registry = Registry.new`），`register` 加、`lookup` 取。
- 每个类型是一个对象，核心方法只有：`cast`（输入→内存值）、`serialize`（内存值→数据库值）、`deserialize`（数据库值→内存值）。
- 基类 `Value` 的三个方法**默认原样返回**，子类只覆写需要的方向，通常只覆写 `cast_value`。
- `Integer#cast_value` 就是"能转就转，不能转就 nil/0"的具体实现——所以 `'abc'` 变 0 不是 bug，是类型的选择。
- `changed?`（`value.rb:84`）也是类型的方法：判断新旧值是否"类型意义上的不同"。
- 注册一个新类型：`ActiveModel::Type.register(:money, MyMoneyType)`，之后 `attribute :price, :money` 就能用。

<details markdown="1">
<summary>English</summary>

The type system is a registry plus five methods: `register`/`lookup` on `ActiveModel::Type`, and per-type objects exposing `cast`, `serialize`, `deserialize` (plus `cast_value` and a type-aware `changed?`). The base `Value` passes everything through, so subclasses override only the direction they care about — `Integer#cast_value` is where `'abc'` becomes 0. Registering a type makes `attribute :price, :money` work.

</details>

## 一、注册表

```ruby
# activemodel/lib/active_model/type.rb:23-38
@registry = Registry.new
...
def register(type_name, klass = nil, &block)
...
def lookup(...) # :nodoc:
...
def default_value # :nodoc:
```

源码：`activemodel/lib/active_model/type.rb:23-38`。

三个方法对应三件事：**登记**、**按符号取实例**、**取"该类型的默认默认值"**（例如 string 是 `""`，integer 是 `0`）。

`lookup` 支持额外参数（`adapter:` 等），所以同一个 `:datetime` 在不同数据库适配器下可以解析成不同实现——这就是 AR 的 `fetch_cast_type` 能按适配器给出不同类型的原因。

<details markdown="1">
<summary>English</summary>

The registry maps symbols to type objects, and `lookup` takes extra options so `:datetime` can resolve differently per adapter — which is how ActiveRecord's `fetch_cast_type` yields adapter-specific types.

</details>

## 二、五个方法

```ruby
# activemodel/lib/active_model/type/value.rb:43 / 57 / 65
def deserialize(value)
def cast(value)
def serialize(value)
```

源码：`activemodel/lib/active_model/type/value.rb:43`。

```ruby
# :84 / :152
def changed?(old_value, new_value, _new_value_before_type_cast)
def cast_value(value) # :doc:
```

源码：`activemodel/lib/active_model/type/value.rb:84`。

| 方法 | 方向 | 默认行为 |
| --- | --- | --- |
| `cast` | 用户输入/查询参数 → 内存值 | 调 `cast_value` |
| `serialize` | 内存值 → 数据库值 | 原样返回 |
| `deserialize` | 数据库值 → 内存值 | 调 `cast_value` |
| `cast_value` | 具体转换 | 原样返回 |
| `changed?` | 类型层面的"是否变化" | 比较序列化结果 |

`serialize` 默认原样返回，是因为"怎么给数据库"通常由适配器负责（例如时间格式化）。自定义类型如果要在数据库里存成另一种形状（比如 Hash → JSON），就覆写 `serialize`。

<details markdown="1">
<summary>English</summary>

`cast` delegates to `cast_value`, `deserialize` usually does too, `serialize` passes through by default because the adapter owns wire formatting, and `changed?` compares serialised values. A custom type that stores JSON overrides `serialize`.

</details>

## 三、Integer 的 cast_value：为什么 'abc' 变 0

```ruby
# activemodel/lib/active_model/type/integer.rb:112
def cast_value(value)
```

源码：`activemodel/lib/active_model/type/integer.rb:112`。

`Integer` 的做法是"尽力转"：`"123"` → `123`，`"abc"` → `0`（或按 `default:` 配置）。
这不是 Rails 在猜，而是**这个类型对象的选择**——你完全可以用一个更严格的类型替换它。

这也解释了表单里的经典现象：留空提交数字字段得到 `0` 而不是 `nil`，因为 `""` 被转成 0。要区分"没填"和"填了 0"，就得用可空类型或 `before_type_cast`。

<details markdown="1">
<summary>English</summary>

`Integer#cast_value` tries hard: `"123"` → 123, `"abc"` → 0. That's the type's choice, not Rails guessing, and it is why an empty form field becomes 0 rather than nil — distinguish "blank" from "zero" with a nullable type or `before_type_cast`.

</details>

## 四、验证

```ruby
# type_probe.rb —— bin/rails runner
int = ActiveModel::Type.lookup(:integer)
puts int.cast("123").inspect        # 123
puts int.cast("abc").inspect        # 0
puts int.serialize(5).inspect       # 5
puts int.deserialize("7").inspect   # 7

str = ActiveModel::Type.lookup(:string)
puts str.cast(nil).inspect          # nil
puts str.changed?(1, "1", "1")      # false（序列化后相同）

# 注册一个自定义类型
class UpcaseType < ActiveModel::Type::String
  def cast(value) = super&.upcase
end
ActiveModel::Type.register(:upcase, UpcaseType)
puts ActiveModel::Type.lookup(:upcase).cast("abc")   # "ABC"
```

四行结论：**cast 会转换 / serialize 原样 / changed? 看序列化结果 / 自定义类型只需覆写一个方向**。

<details markdown="1">
<summary>English</summary>

The probe shows casting, pass-through serialisation, type-aware `changed?`, and a custom type registered with one override.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 空表单变成 0 | integer 的 `cast_value` | 用可空类型，或读 `before_type_cast` |
| 自定义类型不生效 | 没 `register`，或名字拼错 | `ActiveModel::Type.register` + `attribute :x, :name` |
| 数据库里存了对象 | 没覆写 `serialize` | 实现 `serialize`/`deserialize` 成对 |
| 时间差时区 | 类型与 `default_timezone` 交互 | 用 `:datetime` 的类型配置，别手写 `Time.parse` |
| 想按适配器区分 | 没传 `adapter:` | `Type.lookup(:datetime, adapter: ...)` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Blank forms become 0 | Integer's `cast_value` | Use a nullable type, or read `before_type_cast` |
| A custom type does nothing | Not registered, or wrong symbol | `register` then `attribute :x, :name` |
| An object ends up in the database | No `serialize` | Implement `serialize`/`deserialize` together |
| Timezone drift | Type vs `default_timezone` | Configure the datetime type; avoid manual parsing |
| Needs adapter-specific behaviour | `adapter:` not passed | `Type.lookup(:datetime, adapter: ...)` |

</details>

## 参考

- `activemodel` 8.1.3：`lib/active_model/type.rb`（`register`、`lookup`、`default_value`）、`lib/active_model/type/value.rb`（`cast`、`serialize`、`deserialize`、`changed?`）、`lib/active_model/type/integer.rb`。
- [属性与脏检查](/posts/activemodel-attribute-set-dirty/) · [属性、类型与脏检查（AR 侧）](/posts/activerecord-attribute-types/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `value.rb` | L84 | [查看](https://github.com/rails/rails/blob/v8.1.3/value.rb#L84) |
| `activemodel/lib/active_model/type.rb` | L23-L38 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/type.rb#L23-L38) |
| `activemodel/lib/active_model/type/value.rb` | L43 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/type/value.rb#L43) |
| `activemodel/lib/active_model/type/value.rb` | L84 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/type/value.rb#L84) |
| `activemodel/lib/active_model/type/integer.rb` | L112 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/type/integer.rb#L112) |

<!-- source-index:end -->
