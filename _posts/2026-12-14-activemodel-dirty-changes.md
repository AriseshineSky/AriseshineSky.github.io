---
title: "Dirty/Changes：脏状态不是快照，是每个 Attribute 的原值"
date: 2026-12-14 15:05:00 -0600
categories: [rails, internals]
tags: [rails, activemodel, dirty, changes, mutation-tracker, attribute, partial-updates]
description: >-
  dirty 不保存"上一次的快照"，而是每个 Attribute 记住自己的 original_attribute，再由 MutationTracker 记"被写过"。
  changes_applied 把当前 mutations 归档成 before_last_save——所以 saved_changes 与 changes 是两个时间点。
---

> 素材：`activemodel` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[AttributeSet 与脏检查](/posts/activemodel-attribute-set-dirty/)（属性集）、[save 的 SQL 计数](/posts/activerecord-save-and-sql-count/)（部分更新靠它）。

"这个对象改过哪些字段"这个问题，Rails 的答案是**两层记录**：`Attribute` 里有 `original_attribute`（数据库值），
`MutationTracker` 里有"哪些属性被写过"。两者结合才有 `changes`。这一篇把这两层和三个时间点拆开。

## TL;DR

- `changed?`（`:286`）= `mutations_from_database.any_changes?`；`changes`（`:353`）= tracker 的 changes。
- tracker 只记"被写过"，真正的**旧值**来自 `Attribute#original_attribute`——所以 `changes` 是 `[旧, 新]` 对。
- `changes_applied`（`:272`）把当前 mutations 归档为 `@mutations_before_last_save`，并清空 tracker——于是 `saved_changes` 有值、`changes` 变空。
- `clear_changes_information`（`:325`）连归档也清掉（`reload` 之后就是它）。
- `changed_attributes`（`:343`）返回"属性 → 旧值"的 Hash，`attribute_changed?`（`:300`）支持 `from:`/`to:` 过滤。
- tracker 有两个动作可以在没有真实赋值时造出脏状态：`force_change`（`will_change!`）与 `forget_change`（`restore_attribute!`）。

<details markdown="1">
<summary>English</summary>

Dirty tracking is two layers: the `MutationTracker` records *which attributes were written*, while the old value comes from `Attribute#original_attribute`. `changes_applied` archives current mutations as `mutations_before_last_save` and clears the tracker, which is why `saved_changes` and `changes` describe different moments; `clear_changes_information` drops both. `force_change`/`forget_change` let you mark or unmark without a real assignment.

</details>

## 一、三个读法

```ruby
# activemodel/lib/active_model/dirty.rb:286 / :343 / :353
def changed?
def changed_attributes
def changes
```

源码：`activemodel/lib/active_model/dirty.rb:286`。

| 方法 | 返回 | 语义 |
| --- | --- | --- |
| `changed?` | 布尔 | 有任何未保存变更 |
| `changed_attributes` | `{ attr => 旧值 }` | 只给旧值 |
| `changes` | `{ attr => [旧, 新] }` | 旧新成对 |
| `attribute_changed?(:name, from:, to:)` | 布尔 | 带条件查询（`:300`） |

`changed_attributes` 看着像"快照"，其实是**逐个 Attribute 读 `original_attribute`** 拼出来的——所以它不会额外存一份内存。

<details markdown="1">
<summary>English</summary>

`changed?`, `changed_attributes` (old values only), `changes` (pairs) and `attribute_changed?(from:, to:)` all derive from stored originals rather than a snapshot.

</details>

## 二、两个时间点：changes 与 saved_changes

```ruby
# :272-280
def changes_applied
  unless defined?(@attributes)
    mutations_from_database.finalize_changes
  end
  @mutations_before_last_save = mutations_from_database
  forget_attribute_assignments
  @mutations_from_database = nil
end
```

源码：`activemodel/lib/active_model/dirty.rb:272-280`。

- **`@mutations_before_last_save`** 保存"刚刚被提交的那批变更"；
- **`@mutations_from_database = nil`** 是懒重建：下次写属性时新建 tracker，于是 `changes` 立刻变空。

这解释了三个常见困惑：

1. `save` 之后 `changes` 为空、`saved_changes` 有值——正常，是两个时间点；
2. `reload` 之后 `saved_changes` 也空了——`reload` 走 `clear_changes_information`（`:325`），把归档一起清掉；
3. `update_columns` 之后 `saved_changes` 为空——它不走 `changes_applied`（见 [SQL 计数那篇](/posts/activerecord-save-and-sql-count/)）。

```ruby
# :325-330
def clear_changes_information
```

源码：`activemodel/lib/active_model/dirty.rb:325-330`。

<details markdown="1">
<summary>English</summary>

`changes_applied` moves mutations into `mutations_before_last_save` and nulls the tracker so `changes` empties while `saved_changes` keeps data; `reload` calls `clear_changes_information`, wiping both, and `update_columns` never reaches `changes_applied`.

</details>

## 三、tracker 的两个手工动作

```ruby
# activemodel/lib/active_model/attribute_mutation_tracker.rb:54 / :63
def forget_change(attr_name)
def force_change(attr_name)
```

源码：`activemodel/lib/active_model/attribute_mutation_tracker.rb:54`。

| 动作 | 谁在用 | 效果 |
| --- | --- | --- |
| `force_change` | `will_change!` | 即使值没变也标记为脏（适合原地修改对象内部） |
| `forget_change` | `restore_attribute!` | 撤销脏标记（把值改回去时用） |

它们是**唯一**能在"没有真实赋值"的情况下影响脏状态的入口。所以：

- 如果你把属性写成一个可变对象（Hash/Array）并**原地修改**它，Rails 不会自动知道——需要 `will_change!`；
- 如果你手动把值改回原值，`changed?` 仍然为真（因为 tracker 记的是"被写过"），除非 `restore_attribute!`。

<details markdown="1">
<summary>English</summary>

`force_change` (used by `will_change!`) marks an attribute dirty without a real assignment — needed when you mutate an Array/Hash in place — while `forget_change` (used by `restore_attribute!`) clears it.

</details>

## 四、与 AR 的关系

ActiveRecord 在 ActiveModel 的这套之上加了两样：

- `changes_to_save` / `saved_changes`（`attribute_methods/dirty.rb`）——按"要写库"的口径过滤；
- 部分更新：`attribute_names_for_partial_updates` 用 `changes_to_save` 决定 UPDATE 的列。

所以"只改一列就只写一列"不是 SQL 层的优化，而是**脏状态驱动的**——这也是为什么绕过实例的写（`update_all`）既不做部分更新也不动脏状态。

<details markdown="1">
<summary>English</summary>

ActiveRecord adds `changes_to_save`/`saved_changes` and derives the UPDATE column list from dirty state — which is why instance-bypassing writes neither do partial updates nor touch dirty tracking.

</details>

## 五、验证

```ruby
# dirty_probe.rb —— bin/rails runner
class Item
  include ActiveModel::Dirty
  define_attribute_methods :name
  attr_reader :name
  def name=(v)
    name_will_change! unless v == @name
    @name = v
  end
end

i = Item.new
i.name = "a"
puts i.changed?                 # true
puts i.changes.inspect          # {"name" => [nil, "a"]}
puts i.changed_attributes.inspect

# 归档
i.send(:changes_applied)
puts i.changed?.inspect         # false
puts i.changes.inspect          # {}

# 手工标记
i.name_will_change!
puts i.changed?.inspect         # true（没有真实赋值）
```

五行输出对应五个结论：**赋值即脏 / changes 是旧新对 / 归档后变空 / will_change! 可手工造脏**。

<details markdown="1">
<summary>English</summary>

The probe shows assignment making it dirty, the pair shape, `changes_applied` emptying changes, and `will_change!` marking without an assignment.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 原地改 Hash/Array 后 `changed?` 为 false | tracker 没被触发 | `will_change!` |
| `save` 后 `changes` 为空 | 已归档 | 改读 `saved_changes` |
| `reload` 后 `saved_changes` 也没了 | `clear_changes_information` | 预期行为 |
| 改回原值仍算脏 | tracker 记"写过" | `restore_attribute!` |
| 自定义对象没有 `changed?` | 没 include `ActiveModel::Dirty` + 定义属性方法 | 补 `define_attribute_methods` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| In-place mutation isn't dirty | Tracker not triggered | `will_change!` |
| `changes` empty after save | It was archived | Read `saved_changes` |
| `reload` clears `saved_changes` too | `clear_changes_information` | Expected |
| Reverting still counts as dirty | Tracker records writes | `restore_attribute!` |
| A custom object lacks `changed?` | Missing Dirty or methods | Include it and define attribute methods |

</details>

## 参考

- `activemodel` 8.1.3：`lib/active_model/dirty.rb`（`changed?`、`changes`、`changes_applied`、`clear_changes_information`、`changed_attributes`）、`lib/active_model/attribute_mutation_tracker.rb`（`force_change`、`forget_change`）。
- `activerecord` 8.1.3：`lib/active_record/attribute_methods/dirty.rb`（`changes_to_save`、部分更新）。
- [AttributeSet 与脏检查](/posts/activemodel-attribute-set-dirty/) · [save 的 SQL 计数](/posts/activerecord-save-and-sql-count/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activemodel/lib/active_model/dirty.rb` | L272-L280 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/dirty.rb#L272-L280) |
| `activemodel/lib/active_model/dirty.rb` | L286 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/dirty.rb#L286) |
| `activemodel/lib/active_model/dirty.rb` | L325-L330 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/dirty.rb#L325-L330) |
| `activemodel/lib/active_model/attribute_mutation_tracker.rb` | L54 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/attribute_mutation_tracker.rb#L54) |

<!-- source-index:end -->
