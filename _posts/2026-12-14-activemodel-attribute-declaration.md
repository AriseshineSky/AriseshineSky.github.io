---
title: "attribute 只是先记账：PendingType 与属性方法的延迟定义"
date: 2026-12-14 14:35:00 -0600
categories: [rails, internals]
tags: [rails, activemodel, attributes, attribute-registration, pending, metaprogramming]
description: >-
  ActiveModel 的 attribute 声明不立即生效：它把 PendingType / PendingDefault / PendingDecorator 塞进一张待办表，
  等 define_attribute_methods 时才 apply。子类会重放父类的待办，所以"父类声明、子类生效"是设计而非巧合。
---

> 素材：`activemodel` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 相关：[AttributeSet 与脏检查](/posts/activemodel-attribute-set-dirty/)（apply 之后才有属性集）、[类型系统](/posts/activemodel-type-system/)（PendingType 里装的是什么）。

`attribute :name, :string` 看起来是"立刻定义了一个属性"，其实只是**记账**。
真正建立 `attribute_types` 与方法定义的时刻在 `define_attribute_methods`。这个延迟设计解释了三个现象：
为什么可以在类体里随意声明、为什么子类能看到父类的声明、为什么"声明之后才定义的常量"也能用。

## TL;DR

- `attribute(name, type, default:, **options)`（`activemodel/lib/active_model/attribute_registration.rb:12`）把三件事塞进 `pending_attribute_modifications`：
  `PendingType`（类型）、`PendingDefault`（默认值）、`PendingDecorator`（装饰器）。
- 它还会**立即**定义该属性的读写方法（`decorate_attribute_type` 侧），但**不建立 attribute set**。
- `apply_pending_attribute_modifications`（`:81`）在 `define_attribute_methods` 时才执行，生成 `attribute_types`（`:37`）。
- 子类会先调用父类的 apply（`:82`），所以**父类声明的属性在子类是继承的**。
- 待办表是 `@pending_attribute_modifications ||= []`（`:77-78`），同一属性重复声明会**追加**而不是替换。
- 结论：`attribute` 是"声明式 + 延迟求值"，与 `attr_accessor` 的立即生效不同。

<details markdown="1">
<summary>English</summary>

`attribute` records rather than applies: it appends `PendingType`/`PendingDefault`/`PendingDecorator` entries to `pending_attribute_modifications`, and only `define_attribute_methods` (via `apply_pending_attribute_modifications`) builds `attribute_types`. Subclasses replay the parent's pending list, which is why declarations are inherited, and repeated declarations append rather than replace.

</details>

## 一、attribute 做三件事

```ruby
# activemodel/lib/active_model/attribute_registration.rb:12-26
def attribute(name, type = nil, default: (no_default = true), **options)
  ...
  pending_attribute_modifications << PendingType.new(name, type) if type || no_default
  pending_attribute_modifications << PendingDefault.new(name, default) unless no_default
  ...
  pending_attribute_modifications << PendingDecorator.new(names, decorator)
```

源码：`activemodel/lib/active_model/attribute_registration.rb:12-26`。

三类待办各有用途：

| 待办 | 内容 | 什么时候用 |
| --- | --- | --- |
| `PendingType` | 类型（符号或类型对象） | 建 `attribute_types` |
| `PendingDefault` | 默认值（调用时求值或 dup） | 建 `_default_attributes` |
| `PendingDecorator` | 对类型做包装（如 `:array` 的包装） | 建类型时套一层 |

`attribute :price, :integer, default: 0` 因此产生两条待办；不带 `default:` 就只有类型一条。

<details markdown="1">
<summary>English</summary>

Three kinds of pending entries: the type, the default (evaluated or dup'd later) and decorators that wrap the type. `attribute :price, :integer, default: 0` produces two entries.

</details>

## 二、什么时候真正生效

```ruby
# :81-90
def apply_pending_attribute_modifications(attribute_set)
  if superclass.respond_to?(:apply_pending_attribute_modifications, true)
    superclass.send(:apply_pending_attribute_modifications, attribute_set)
  end
```

源码：`activemodel/lib/active_model/attribute_registration.rb:81-90`。

顺序是 **先 apply 父类，再 apply 自己**。这解释了两件事：

- **继承**：父类声明的属性自动出现在子类的 `attribute_types` 里，不需要 `inherited` 钩子；
- **覆盖**：子类同名声明的待办会**排在父类之后**被应用，所以后者覆盖前者（`attribute_types[name] = ...`）。

`attribute_types`（`:37`）就是 apply 之后的产物——一张 `name → 类型实例` 的表，也是 [AR 属性那篇](/posts/activerecord-attribute-types/)里 `load_schema!` 会去改的那张表的 AM 版本。

<details markdown="1">
<summary>English</summary>

Parent applications run first, so declarations are inherited; a subclass's same-name declaration is applied later and therefore wins. `attribute_types` is the result — the ActiveModel counterpart of the map ActiveRecord's `load_schema!` writes into.

</details>

## 三、为什么要有待办表

三个设计动机：

1. **类体执行顺序**：`attribute :x, MyType` 里 `MyType` 可能还没定义（Zeitwerk 在类体之后才加载别的东西），延迟到 `define_attribute_methods` 就都就绪了；
2. **性能**：声明阶段不建类型对象、不建方法，加载类本身更便宜；真正需要时才付钱；
3. **可组合**：concern 里的 `included do attribute :x` 只是往待办表里追加，最终统一应用——这就是 [Concern](/posts/activesupport-concern/) 与属性系统能配合的原因。

代价是**调试时不直观**：`Model.pending_attribute_modifications` 里躺着的东西，在 `attribute_types` 里可能还看不到。

<details markdown="1">
<summary>English</summary>

Three motivations: class-body order (the type constant may not exist yet), laziness (declaring is cheap), and composability (concerns just append to the pending list). The cost is debuggability: pending entries may not appear in `attribute_types` yet.

</details>

## 四、验证

```ruby
# attribute_pending.rb —— bin/rails runner
class Plain
  include ActiveModel::Attributes
  attribute :name, :string
end

puts Plain.send(:pending_attribute_modifications).size   # 至少 1（类型；这是私有类方法）
puts Plain.attribute_types.key?("name")             # true（define_attribute_methods 已触发）

# 继承与覆盖
class Child < Plain
  attribute :name, :string
end
puts Child.attribute_types["name"].class            # String（父类 + 子类应用后）

# 只有声明、还没用属性集时不建类型
class Lazy
  include ActiveModel::Attributes
  attribute :x, :integer
end
puts Lazy.send(:pending_attribute_modifications).size
```

第一行与第三行是在看"待办表"，第二行是"已应用"的状态。

<details markdown="1">
<summary>English</summary>

The probe inspects the pending list versus `attribute_types`, plus inheritance/override behaviour in a subclass.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 声明了属性但 `attribute_types` 没有 | 还没触发 `define_attribute_methods` | 访问一次属性或显式调用 |
| 子类覆盖没生效 | 顺序问题（父类后应用） | 检查是否在子类重新声明 |
| `attribute` 里的类型常量报未定义 | 类体执行时确实还没定义 | 用符号或字符串延迟解析 |
| 类型装饰器叠加过多 | 多次 `decorate_attribute_type` | 合并成一次声明 |
| 调试时看不到属性 | 待办未应用 | 看 `pending_attribute_modifications` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Declared but absent from `attribute_types` | Methods not defined yet | Touch an attribute, or call `define_attribute_methods` |
| Subclass override ignored | Application order | Re-declare in the subclass |
| A type constant is undefined in the class body | Genuinely not loaded yet | Use the symbol form |
| Decorators pile up | Repeated `decorate_attribute_type` | Merge into one declaration |
| Attributes invisible while debugging | Pending entries | Inspect the pending list |

</details>

## 参考

- `activemodel` 8.1.3：`lib/active_model/attribute_registration.rb`（`attribute`、`pending_attribute_modifications`、`apply_pending_attribute_modifications`、`attribute_types`）。
- [AttributeSet 与脏检查](/posts/activemodel-attribute-set-dirty/) · [类型系统](/posts/activemodel-type-system/)
- [Rails 源码地图](/learning/rails-source-map/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activemodel/lib/active_model/attribute_registration.rb` | L12 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/attribute_registration.rb#L12) |
| `activemodel/lib/active_model/attribute_registration.rb` | L12-L26 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/attribute_registration.rb#L12-L26) |
| `activemodel/lib/active_model/attribute_registration.rb` | L81-L90 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/attribute_registration.rb#L81-L90) |

<!-- source-index:end -->
