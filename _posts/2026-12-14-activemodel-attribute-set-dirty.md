---
title: "AttributeSet 与脏检查：一次赋值怎么变成一条只改一列的 UPDATE"
date: 2026-12-14 09:45:00 -0600
categories: [rails, internals]
tags: [rails, activemodel, activerecord, attributes, dirty-tracking, partial-writes, lazy-loading]
description: >-
  8.1 里没有 ActiveRecord::AttributeSet——属性存储是 ActiveModel 的实现，Active Record 只是用它。
  一次赋值经过 write_from_user，脏检查由 MutationTracker 记录，保存时 _update_record 只写变化的列。
  本文拆开这三个环节，并给出用 sql.active_record 验证"确实只写了一列"的脚本。
---

> 素材：`activemodel` 与 `activerecord` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[一条 SQL 的完整往返](/posts/activerecord-sql-round-trip/) 里那句"属性躺在 AttributeSet 里"，这篇把它展开。

先纠正一个常见说法：**`ActiveRecord::AttributeSet` 在 8.1 里已经不存在了**。属性存储是 `ActiveModel::AttributeSet`
（`active_model/attribute_set.rb`），Active Record 用它的两个子类/包装来存属性；`active_record.rb` 里甚至保留了 YAML 的兼容别名映射
（旧序列化数据里的 `!ruby/object:ActiveRecord::AttributeSet` 现在指向 `ActiveModel::AttributeSet`）。

三层结构因此是：**Attribute（一个列的值 + 类型 + 原始值）→ AttributeSet（一行的属性集合）→ MutationTracker（改了什么）**。

## TL;DR

- 属性集合有两种：`AttributeSet`（全部实体化）与 `LazyAttributeSet`（数据库行不预先转成对象，第一次读才实例化）。
- 构建入口在 `ActiveModel::AttributeSet::Builder#build_from_database`，它直接返回 `LazyAttributeSet`（`activemodel/lib/active_model/attribute_set/builder.rb:16`）。
- 一次赋值：`_write_attribute` → `@attributes.write_from_user(name, value)` → `self[name].with_value_from_user(value)`；三个入口分别是 from database / from user / cast。
- 脏检查不是比较新旧值，而是**记在 MutationTracker 里**：`changes` / `changed?` / `force_change` / `forget_change`。
- `changes_applied` 把当前 mutations 归档成 `mutations_before_last_save`，所以 `saved_changes` 与 `changes` 是两个时间点。
- 保存时 `_update_record(attribute_names = attribute_names_for_partial_updates)`：**只更新变化的列**，然后 `changes_applied`。

<details markdown="1">
<summary>English</summary>

`ActiveRecord::AttributeSet` no longer exists in 8.1 — attribute storage lives in `ActiveModel::AttributeSet`, and Active Record keeps only a YAML compatibility alias (`!ruby/object:ActiveRecord::AttributeSet` now maps to the ActiveModel class). The three layers: **Attribute** (a column's value, type and original) → **AttributeSet** (one row's attributes) → **MutationTracker** (what changed).

- Two sets: `AttributeSet` (fully materialised) and `LazyAttributeSet` (a database row is not converted until first read).
- `Builder#build_from_database` returns a `LazyAttributeSet` directly.
- Writing goes `_write_attribute` → `write_from_user` → `with_value_from_user`; the three entry points are from database, from user, and cast.
- Dirty tracking is not a diff: it's recorded in the MutationTracker (`changes`, `changed?`, `force_change`, `forget_change`).
- `changes_applied` archives current mutations into `mutations_before_last_save`, which is why `saved_changes` and `changes` are different moments.
- Saving calls `_update_record(attribute_names_for_partial_updates)`, so **only changed columns are written**, then `changes_applied`.

</details>

## 一、AttributeSet 存什么

```ruby
# activemodel/lib/active_model/attribute_set.rb:58-62
def write_from_user(name, value)
  raise FrozenError, "can't modify frozen attributes" if frozen?
  @attributes[name] = self[name].with_value_from_user(value)
  value
end
```

源码：`activemodel/lib/active_model/attribute_set.rb:58-62`。

`AttributeSet` 初始化时只做一件事：把传入的 Hash 存成 `@attributes`（`activemodel/lib/active_model/attribute_set.rb:12-14`）。本质是一个 `name → Attribute` 的 Hash。`Attribute` 自己带三样东西：**类型**（做 cast）、**当前值**、**原始值**（`original_attribute`，脏检查的比较基准）。
`write_from_user` 不改原对象，而是**换一个新 Attribute 进去**——这也是为什么并发下"同一个对象被两个线程写"不会互相踩坏，只是最后一次生效。

<details markdown="1">
<summary>English</summary>

`AttributeSet` is a `name → Attribute` hash. Each `Attribute` carries a type (for casting), the current value, and the original value that dirty tracking compares against. `write_from_user` does not mutate in place; it swaps in a new `Attribute`, which is why concurrent writes to one object don't corrupt each other — last writer wins.

</details>

## 二、LazyAttributeSet：数据库行不急着变成对象

```ruby
# activemodel/lib/active_model/attribute_set/builder.rb:16-30
def build_from_database(values = {}, additional_types = {})
  LazyAttributeSet.new(values, types, additional_types, default_attributes)
end
...
class LazyAttributeSet < AttributeSet # :nodoc:
  def initialize(values, types, additional_types, default_attributes, attributes = {})
```

源码：`activemodel/lib/active_model/attribute_set/builder.rb:16-30`。

`build_from_database` 拿到的是**列名 → 原始值**的 Hash（驱动返回什么就是什么），`LazyAttributeSet` 把它原样存着，
只有 `fetch_value`/`[]` 真的被调用时才 cast 成对象并缓存进 `@attributes`。这就是"查 1000 行、只读 3 个字段"时不需要
cast 1000 × N 次的原因。

一个实际后果：**`attributes` 的 key 集合不等于数据库行的列集合**。`LazyAttributeSet` 的 `keys` 是 `values.keys | types.keys | @attributes.keys` 的并集，
所以 `user.attributes` 会触发一次全量实体化——在循环里对每条记录调 `attributes` 是常见的性能陷阱。

<details markdown="1">
<summary>English</summary>

`build_from_database` receives a raw `column → value` hash and stores it as-is; casting happens only when `fetch_value`/`[]` is actually called, then cached in `@attributes`. That is why loading 1000 rows and reading three fields doesn't cast 1000 × N values. A practical consequence: `keys` is the union of raw values, declared types and already-materialised attributes, so calling `attributes` in a loop forces full materialisation — a classic performance trap.

</details>

## 三、一条写入路径

```ruby
# activerecord/lib/active_record/attribute_methods/write.rb:41-43
def _write_attribute(attr_name, value) # :nodoc:
  @attributes.write_from_user(attr_name, value)
end
```

源码：`activerecord/lib/active_record/attribute_methods/write.rb:41-43`。

`user.name = "x"` 最终走这里。三个入口的分工：

| 入口 | 什么时候用 | 会不会记脏 |
| --- | --- | --- |
| `write_from_database` | 从查询结果构造对象 | **不会**（这是"原始值"） |
| `write_from_user` | 用户赋值（`user.name = ...`） | 会 |
| `write_cast_value` | 类型转换后的中间写入 | 视实现 |

区分"从数据库来"和"从用户来"是脏检查的基础：**只有 user 写入才会被记成 change**，而 `original_attribute` 始终保留数据库里的那份值。

<details markdown="1">
<summary>English</summary>

`user.name = "x"` lands in `_write_attribute`, which delegates to `write_from_user`. The three entry points differ in whether they mark dirtiness: writes from the database set the original value (no change recorded), user writes do record a change, and cast writes sit in between. Keeping the database value as `original_attribute` is what makes dirty tracking possible.

</details>

## 四、脏检查：MutationTracker，而不是比较

```ruby
# activemodel/lib/active_model/dirty.rb:353-355
def changes
  mutations_from_database.changes
end
```

源码：`activemodel/lib/active_model/dirty.rb:353-355`。

`changes` 只是转调 `MutationTracker#changes`（`activemodel/lib/active_model/attribute_mutation_tracker.rb:26`）。这个 tracker 在做三件事：

1. `changed?(name)`（`:44`）——是否改过；
2. `force_change(name, value)`（`:63`）——手工标记为"改过"（`will_change!` 用）;
3. `forget_change(name)`（`:54`）——撤销标记（`restore_attribute!` 用）。

保存后归档：

```ruby
# activemodel/lib/active_model/dirty.rb:272-280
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

这一步把"待保存的变更"搬成"上次保存的变更"，于是 `saved_changes` / `saved_change_to_name?` 有了数据源，
而 `changes` 重新变空。`@mutations_from_database = nil` 是懒重建：下次写属性时再建一个新的 tracker。

<details markdown="1">
<summary>English</summary>

`changes` simply delegates to `MutationTracker#changes`. The tracker answers "has this attribute changed", supports `force_change` (what `will_change!` uses) and `forget_change` (`restore_attribute!`). After a save, `changes_applied` moves current mutations into `mutations_before_last_save` and sets `@mutations_from_database = nil`, so `saved_changes` has a source and `changes` becomes empty again; the tracker is rebuilt lazily on the next write.

</details>

## 五、部分更新：只写变化的列

```ruby
# activerecord/lib/active_record/attribute_methods/dirty.rb:233-247
def _update_record(attribute_names = attribute_names_for_partial_updates)
  affected_rows = super
  changes_applied
  affected_rows
end
...
def attribute_names_for_partial_updates
  partial_updates? ? changed_attribute_names_to_save : attribute_names
end
```

源码：`activerecord/lib/active_record/attribute_methods/dirty.rb:233-247`。

这就是"改一个字段只发一条只含该字段的 UPDATE"的机制：`changes_to_save` 决定列清单，`_update_record` 用它拼 SQL，
然后立刻 `changes_applied` 归档。两个直接后果：

- **乐观锁的版本列必须进这份清单**——这就是 `locking/optimistic.rb` 里 `attribute_names << locking_column` 的原因；
- **`update_all` 不走这里**，所以它既不做部分更新、也不做脏检查、也不递增版本列（[上一篇锁的文章](/posts/rails-offline-locking/)里讲过）。

<details markdown="1">
<summary>English</summary>

This is the mechanism behind "changing one field sends an UPDATE with only that field": `changes_to_save` decides the column list, `_update_record` builds the SQL from it, then immediately calls `changes_applied`. Two consequences: the optimistic-locking column must be added to that list (hence `attribute_names << locking_column` in `locking/optimistic.rb`), and `update_all` bypasses all of it — no partial update, no dirty tracking, no version bump.

</details>

## 六、验证"只写了一列"

```ruby
# partial_write.rb —— ruby partial_write.rb
require "active_record"

ActiveRecord::Base.establish_connection(adapter: "sqlite3", database: ":memory:")
ActiveRecord::Schema.define do
  create_table(:users) { |t| t.string :name; t.string :email }
end
class User < ActiveRecord::Base; end

u = User.create!(name: "a", email: "a@example.com")

ActiveSupport::Notifications.subscribe("sql.active_record") do |*, payload|
  puts payload[:sql] if payload[:sql].start_with?("UPDATE")
end

u.name = "b"
puts "changed?          #{u.changed?}"
puts "changes_to_save   #{u.changes_to_save.inspect}"
u.save!     # 只应看到 UPDATE ... SET name = ?（没有 email）
puts "saved_changes     #{u.saved_changes.inspect}"
puts "changed? after    #{u.changed?}"
```

预期输出：`changes_to_save` 只有 `name`，UPDATE 语句里也只有 `name` 与版本列（如果启用了乐观锁），
保存后 `saved_changes` 有值而 `changed?` 变回 `false`。

<details markdown="1">
<summary>English</summary>

The script subscribes to `sql.active_record`, mutates one attribute, and prints `changes_to_save` before saving and `saved_changes` after. Expected: only `name` appears in both the change set and the UPDATE statement (plus the locking column when optimistic locking is enabled), and `changed?` returns to false.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 改一个字段却更新了所有列 | `partial_updates` 被关掉，或用了 `update_all` / `upsert_all` | 检查配置；批量写要自己控制列清单 |
| 乐观锁没生效 | 版本列没进 `attribute_names` | 确认 `lock_version` 列存在；别用绕过实例的写 |
| 循环里变慢、内存涨 | 对每条记录调 `attributes` 触发全量实体化 | 只读需要的字段；避免 `attributes` |
| `saved_changes` 为空 | 保存前没走模型实例（`update_all`），或刚 `reload` | 用实例方法保存；`reload` 会清空变更 |
| 手工改值后想让它算变更 | 直接改了底层结构 | 用 `will_change!`（内部即 `force_change`） |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Changing one field updates every column | Partial updates disabled, or `update_all` / `upsert_all` used | Check config; control the column list yourself for bulk writes |
| Optimistic locking has no effect | The version column isn't in `attribute_names` | Ensure `lock_version` exists; avoid instance-bypassing writes |
| Loops get slow and memory grows | Calling `attributes` per record forces materialisation | Read only needed fields; avoid `attributes` |
| `saved_changes` is empty | Saved via `update_all`, or just reloaded | Save through the instance; `reload` clears changes |
| A manual mutation isn't tracked | You changed the underlying structure | Use `will_change!` (it calls `force_change`) |

</details>

## 参考

- `activemodel` 8.1.3：`lib/active_model/attribute_set.rb`、`attribute_set/builder.rb`（`LazyAttributeSet`）、`dirty.rb`（`changes_applied` / `changes`）、`attribute_mutation_tracker.rb`。
- `activerecord` 8.1.3：`lib/active_record/attribute_methods/write.rb`、`attribute_methods/dirty.rb`（`_update_record` 与部分更新）。
- [一条 SQL 的完整往返](/posts/activerecord-sql-round-trip/)：从 `where` 到属性集的六步。

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activemodel/lib/active_model/attribute_set/builder.rb` | L16 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/attribute_set/builder.rb#L16) |
| `activemodel/lib/active_model/attribute_set/builder.rb` | L16-L30 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/attribute_set/builder.rb#L16-L30) |
| `activemodel/lib/active_model/attribute_set.rb` | L12-L14 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/attribute_set.rb#L12-L14) |
| `activemodel/lib/active_model/attribute_set.rb` | L58-L62 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/attribute_set.rb#L58-L62) |
| `activerecord/lib/active_record/attribute_methods/write.rb` | L41-L43 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/attribute_methods/write.rb#L41-L43) |
| `activemodel/lib/active_model/dirty.rb` | L272-L280 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/dirty.rb#L272-L280) |
| `activemodel/lib/active_model/dirty.rb` | L353-L355 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/dirty.rb#L353-L355) |
| `activemodel/lib/active_model/attribute_mutation_tracker.rb` | L26 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/attribute_mutation_tracker.rb#L26) |
| `activerecord/lib/active_record/attribute_methods/dirty.rb` | L233-L247 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/attribute_methods/dirty.rb#L233-L247) |

<!-- source-index:end -->
