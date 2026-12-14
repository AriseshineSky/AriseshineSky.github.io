---
title: "关联与预加载：includes 什么时候发一条 SQL，什么时候发两条"
date: 2026-12-14 10:35:00 -0600
categories: [rails, internals]
tags: [rails, activerecord, associations, preloading, includes, eager-load, n-plus-one, reflection]
description: >-
  includes 不是"总是预加载"：它先问 eager_loading?——命中就变成 JOIN，否则变成"每个关联一条批量查询"。
  8.1 的 Preloader 已经重构成 Batch/Branch 结构，没有 HasMany/BelongsTo 那些子类。本文拆开这两条路径，
  并解释 1 + N 里的 N 到底是什么。
---

> 素材：`activerecord` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[Relation 与 Arel](/posts/activerecord-relation-arel/)（查询怎么拼出来）、[一条 SQL 的完整往返](/posts/activerecord-sql-round-trip/)（执行与结果集）。

`includes` 是最容易被当成"万能优化"的方法。实际它有两条完全不同的实现路径，选哪条由 `eager_loading?` 决定——
而 `eager_loading?` 又取决于你有没有 `references`、有没有对同一关联 `joins`。搞清这条判断链，N+1 就不再靠猜。

## TL;DR

- `preload_associations(records)` 只做两件事：`preload_values + includes_values`（**仅当没走 eager load**），再逐条调 `Preloader.new(...).call`。
- `eager_loading?` 的条件是：有 `eager_load_values`，**或者** 有 `includes_values` 且（同一关联也 `joins` 了，或用了 `references`）。
- 走 eager load → **一条带有 JOIN 的 SQL**；走 preload → **每个关联一条批量查询**（`WHERE owner_id IN (...)`），所以是 `1 + 关联数` 条。
- 8.1 的 `Preloader` 已重构成 `Batch` + `Branch` + `Association` 三个文件，**没有** `preloader/has_many.rb`、`belongs_to.rb` 这些子类。
- 关联的 SQL 条件来自 `Reflection#join_scope`/`join_scopes`；`has_many :through` 走 `through_association.rb`，多一次跳表。
- 预加载的 N 是"被预加载的关联个数"，不是"记录行数"——行数已经被 `IN` 批量掉了。

<details markdown="1">
<summary>English</summary>

`includes` is not "always preload". Two paths exist, chosen by `eager_loading?`: eager load (one JOIN query) when `eager_load_values` is present, or when `includes_values` is combined with a matching `joins` or `references`; otherwise preload (one batched query **per association**, `WHERE owner_id IN (...)`), i.e. `1 + associations` queries. The 8.1 preloader is restructured into `Batch`, `Branch` and `Association` — the old `has_many`/`belongs_to` preloader subclasses are gone. The `N` in "N+1" counts associations, not rows.

</details>

## 一、判断链：eager_loading?

```ruby
# activerecord/lib/active_record/relation.rb:1258-1262
def eager_loading?
  @should_eager_load ||=
    eager_load_values.any? ||
    includes_values.any? && (joined_includes_values.any? || references_eager_loaded_tables?)
end
```

源码：`activerecord/lib/active_record/relation.rb:1258-1262`。

拆成三种情况：

| 写法 | eager_loading? | 实际发出的查询 |
| --- | --- | --- |
| `includes(:comments)` | false | 1（父）+ 1（comments，`IN` 批量） |
| `eager_load(:comments)` | true | 1（JOIN，列会被展开） |
| `includes(:comments).references(:comments)` | true | 1（JOIN） |
| `includes(:comments).joins(:comments)` | true（`joined_includes_values` 命中） | 1（JOIN） |

`joined_includes_values` 就是 `includes_values & joins_values`（`:1269-1271`）——**同一个关联既 `includes` 又 `joins`，就合并成 JOIN**。
这条设计是为了避免"join 了却又发第二条查询"。

<details markdown="1">
<summary>English</summary>

Four cases: `includes` alone preloads (two queries); `eager_load`, `references`, or `includes` + matching `joins` all set `eager_loading?` true and produce one JOIN query. `joined_includes_values` is literally `includes_values & joins_values`, designed to avoid joining *and* issuing a second query.

</details>

## 二、preload 路径：每个关联一条批量查询

```ruby
# :1341-1348
def preload_associations(records) # :nodoc:
  preload = preload_values
  preload += includes_values unless eager_loading?
  scope = strict_loading_value ? StrictLoadingScope : nil
  preload.each do |associations|
    ActiveRecord::Associations::Preloader.new(records: records, associations: associations, scope: scope).call
  end
end
```

注意 `unless eager_loading?`：**已经要走 JOIN 的 includes 不会重复预加载**。

`Preloader#call` 现在只是一个薄壳：

```ruby
# activerecord/lib/active_record/associations/preloader.rb:120-124
def call
  Batch.new([self], available_records: @available_records).call

  loaders
end
```

源码：`activerecord/lib/active_record/associations/preloader.rb:120-124`。

真正的加载发生在 `Preloader::Association#load_records`（`activerecord/lib/active_record/associations/preloader/association.rb:197`），
而批量逻辑在 `load_records_in_batch`（`:32`）与 `load_records_for_keys`（`:41`）：按 owner 的主键分组，一次 `WHERE foreign_key IN (...)` 取回，
再按 owner 分发。这就是"行数被批量掉、关联数没被批量掉"的原因——**每个关联都要单独一条 SQL**。

<details markdown="1">
<summary>English</summary>

`preload_associations` adds `includes_values` only when not eager loading, then calls a `Preloader` per association. `Preloader#call` is now a thin wrapper over `Batch`; the work happens in `Association#load_records`, with batching in `load_records_in_batch` and `load_records_for_keys` — group owners by key, fetch once with `WHERE fk IN (...)`, then distribute. Rows are batched; associations are not.

</details>

## 三、关联的 SQL 从哪来

```ruby
# activerecord/lib/active_record/reflection.rb:200
def join_scope(table, foreign_table, foreign_klass)
```

源码：`activerecord/lib/active_record/reflection.rb:200`。

`Reflection` 负责把"关联声明"翻译成"SQL 条件"：`has_many` 是 `foreign_key = primary_key`，`has_many :through` 多一跳，
`has_one`/`belongs_to` 对称。`HasManyReflection`（`:896`）只是覆写少数几处，核心逻辑在 `AssociationReflection`（`:489`）与 `MacroReflection`。

所以 N+1 的"1"和"N"都可以从代码里读出来：**父查询 1 条，每个 `Preloader` 1 条**。
`includes(:comments, :tags, author: :avatar)` 是 1 + 3（author 与 avatar 各一条，`has_many` 各一条）。

<details markdown="1">
<summary>English</summary>

`Reflection#join_scope` translates the declaration into SQL conditions (`has_many` = `foreign_key = primary_key`, `through` adds a hop). Hence the "1" is the parent query and the "N" is one per `Preloader` — `includes(:comments, :tags, author: :avatar)` is 1 + 3.

</details>

## 四、验证：数 SQL

```ruby
# preload_sql.rb —— 只依赖 sqlite3
require "active_record"
ActiveRecord::Base.establish_connection(adapter: "sqlite3", database: ":memory:")
ActiveRecord::Schema.define do
  create_table(:posts) { |t| t.string :title }
  create_table(:comments) { |t| t.integer :post_id; t.string :body }
end
class Post < ActiveRecord::Base; has_many :comments; end
class Comment < ActiveRecord::Base; belongs_to :post; end
3.times { |i| Post.create!(title: "p#{i}").comments.create!(body: "c") }

def count_sql
  n = 0
  sub = ActiveSupport::Notifications.subscribe("sql.active_record") { |*, p| n += 1 unless p[:name] == "SCHEMA" }
  yield
  ActiveSupport::Notifications.unsubscribe(sub)
  n
end

puts "includes:            #{count_sql { Post.includes(:comments).to_a }} 条"   # => 2
puts "includes+references: #{count_sql { Post.includes(:comments).references(:comments).to_a }} 条" # => 1
puts "eager_load:          #{count_sql { Post.eager_load(:comments).to_a }} 条"   # => 1
puts "N+1:                 #{count_sql { Post.all.each { |p| p.comments.to_a } }} 条" # => 4
```

四行输出正好把三条路径分开：**preload 两条、JOIN 一条、裸循环 1 + N 条**。

<details markdown="1">
<summary>English</summary>

The script counts `sql.active_record` events: `includes` → 2, `includes + references` → 1, `eager_load` → 1, naive loop → 4. That separates all three paths without guessing.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 明明写了 `includes` 还是 N+1 | 关联是条件的一部分，但没 `references`，或关联来自 `joins` 的另一张表 | 要么加 `references`，要么显式 `preload` |
| `includes` 后查询变慢、行数爆掉 | 走了 JOIN + 一对多，父行被复制 | 去掉 `references`，让它走 preload；或对结果 `distinct` |
| `includes` 里嵌套 hash 只生效一半 | 嵌套关联的 key 与 `joins` 不匹配 | 用 `preload` 明确预加载，避免与 join 混用 |
| `has_many :through` 预加载特别慢 | 多一跳，且可能触发额外排序 | 检查中间表索引；必要时改 `has_many` + scope |
| 想确认到底几条 SQL | 猜不出来 | 用上面的 `count_sql` 或 `sql.active_record` 日志 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Still N+1 after `includes` | The association is part of a condition without `references`, or comes from another joined table | Add `references`, or `preload` explicitly |
| `includes` gets slow and duplicates rows | JOIN on a one-to-many | Drop `references` to preload, or `distinct` |
| Nested hashes only half-preload | Nested keys don't match the `joins` | Use `preload` instead of mixing |
| `through` preloading is slow | Extra hop, maybe extra ordering | Check the join table index; consider a scope |
| Want to know the query count | You can't guess it | Use `count_sql` or the `sql.active_record` log |

</details>

## 参考

- `activerecord` 8.1.3：`lib/active_record/relation.rb`（`eager_loading?`、`preload_associations`）、`lib/active_record/associations/preloader.rb`、`preloader/{association,batch,branch,through_association}.rb`、`lib/active_record/reflection.rb`（`join_scope`、`HasManyReflection`）。
- [Rails 源码地图](/learning/rails-source-map/) · [Active Record 源码研究](/learning/rails-activerecord/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activerecord/lib/active_record/relation.rb` | L1258-L1262 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/relation.rb#L1258-L1262) |
| `activerecord/lib/active_record/associations/preloader.rb` | L120-L124 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/associations/preloader.rb#L120-L124) |
| `activerecord/lib/active_record/associations/preloader/association.rb` | L197 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/associations/preloader/association.rb#L197) |
| `activerecord/lib/active_record/reflection.rb` | L200 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/reflection.rb#L200) |

<!-- source-index:end -->
