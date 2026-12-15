---
title: "save 到底发了几条 SQL：一条 INSERT，或一条只改变化列的 UPDATE"
date: 2026-12-14 13:55:00 -0600
categories: [rails, internals]
tags: [rails, activerecord, persistence, save, callbacks, partial-updates, sql-count]
description: >-
  save 的链路是：save → create_or_update → 回调 → _create_record 或 _update_record。新记录一条 INSERT；
  已存在记录一条只含变化列的 UPDATE（部分更新）；带 autosave 关联时才会变成 1+N。update_columns 一条但跳过一切。
---

> 素材：`activerecord` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[事务与回调](/posts/activerecord-transactions-callbacks/)（save 自带事务）、[AttributeSet 与脏检查](/posts/activemodel-attribute-set-dirty/)（部分更新的来源）。

这是 Active Record 那个老问题："`save` 到底发几条 SQL？"答案取决于三件事：**记录是不是新的**、**改了几个字段**、**有没有 autosave 关联**。
本篇把这条链路和四种计数场景一次说清。

## TL;DR

- `save`（`activerecord/lib/active_record/persistence.rb:390`）只有一行：`create_or_update`，并把 `RecordInvalid` 转成 `false`。
- `create_or_update` 被 `callbacks.rb` 覆写为 `_run_save_callbacks { super }`——**回调包住整个持久化动作**。
- 分叉在 `_create_record`（新记录）与 `_update_record`（已存在）：
  - 新记录：一条 `INSERT`；
  - 已存在：**一条只含变化列的 `UPDATE`**（`attribute_names_for_partial_updates`）；
  - 乐观锁开启时额外带 `lock_version` 条件。
- 带 `autosave` 的关联时变成 `1 + N`：父记录一条，每个脏关联一条。
- `update_columns`（`:619`）只有一条 `UPDATE`，但**跳过校验、回调、锁与脏检查**。
- `destroy`（`:460`）一条 `DELETE`，然后把实例置为冻结。

<details markdown="1">
<summary>English</summary>

`save` delegates to `create_or_update` (turning `RecordInvalid` into false), callbacks wrap that call via `_run_save_callbacks`, and the split happens in `_create_record` versus `_update_record`. New records issue one INSERT; persisted records issue one UPDATE containing only the changed columns (plus the lock column when optimistic locking is on). Autosaved associations make it 1 + N. `update_columns` is one UPDATE that skips validations, callbacks, locking and dirty tracking, and `destroy` is one DELETE that freezes the instance.

</details>

## 一、save 的链路

```ruby
# activerecord/lib/active_record/persistence.rb:390-394
def save(**options, &block)
  create_or_update(**options, &block)
rescue ActiveRecord::RecordInvalid
  false
end
```

源码：`activerecord/lib/active_record/persistence.rb:390-394`。

```ruby
# activerecord/lib/active_record/callbacks.rb:440-452
def create_or_update(**)
  _run_save_callbacks { super }
end

def _create_record
  _run_create_callbacks { super }
end

def _update_record
  _run_update_callbacks { record_update_timestamps { super } }
end
```

源码：`activerecord/lib/active_record/callbacks.rb:440-452`。

三层包裹很清楚：

| 层 | 做的事 |
| --- | --- |
| `save` | 吞 `RecordInvalid` 返回 false |
| `callbacks#create_or_update` | 跑 `:save` 回调 |
| `callbacks#_create_record` / `_update_record` | 跑 `:create` / `:update` 回调，并在 update 时写 `updated_at` |

所以"回调在写库之前还是之后"的答案是：**`before_save` 在 SQL 之前、`after_save` 在之后、`after_commit` 在事务提交之后**（见[事务那篇](/posts/activerecord-transactions-callbacks/)）。

<details markdown="1">
<summary>English</summary>

Three wrappers: `save` swallows `RecordInvalid`, `create_or_update` runs the `:save` callbacks, and `_create_record`/`_update_record` run create/update callbacks plus timestamping. So before_save precedes the SQL, after_save follows it, and after_commit waits for the transaction.

</details>

## 二、计数：四种场景

| 场景 | SQL 条数 | 说明 |
| --- | --- | --- |
| 新记录 `save` | **1 INSERT** | 含所有非空字段与默认值 |
| 已存在、改 1 个字段 | **1 UPDATE** | 只含该字段（+ `updated_at`，+ `lock_version`） |
| 未改动 `save` | **0**（若 `partial_updates` 且无回调触发写）或 1 | 实际取决于是否有 partial update 内容 |
| 带脏的 `has_many` autosave | **1 + N** | 每个脏子记录一条 |
| `update_columns` | **1 UPDATE** | 不做任何检查 |
| `destroy` | **1 DELETE** | 然后冻结实例 |

第三条要注意：`save` 在"没有任何变化"时仍可能发一条 UPDATE（因为 `updated_at` 被 `record_update_timestamps` 改了）。
想严格"无变化不写库"，得自己判断 `changed?`。

<details markdown="1">
<summary>English</summary>

One INSERT for a new record; one UPDATE with the changed columns (plus `updated_at` and the lock column) for a persisted one; 1 + N when autosaved associations are dirty; one unchecked UPDATE for `update_columns`; one DELETE for `destroy`. Note that a "no changes" save can still write because timestamps touch `updated_at`.

</details>

## 三、验证：数 SQL

```ruby
# save_sql.rb —— 只依赖 sqlite3
require "active_record"
ActiveRecord::Base.establish_connection(adapter: "sqlite3", database: ":memory:")
ActiveRecord::Schema.define do
  create_table(:users) { |t| t.string :name; t.string :email }
end
class User < ActiveRecord::Base; end

def count_sql
  sqls = []
  sub = ActiveSupport::Notifications.subscribe("sql.active_record") { |*, p| sqls << p[:sql] unless p[:name] == "SCHEMA" }
  yield
  ActiveSupport::Notifications.unsubscribe(sub)
  sqls
end

puts count_sql { User.create!(name: "a", email: "a@x.com") }.size        # 1

u = User.first
puts count_sql { u.update!(name: "b") }.inspect                          # 一条 UPDATE，只含 name
puts count_sql { u.update_columns(name: "c") }.inspect                    # 一条 UPDATE，无回调
puts count_sql { u.save! }.inspect                                        # 可能 0 或 1（updated_at）

u.destroy
```

第二行输出里能看到 `SET name = ?, updated_at = ?` 而**没有 email**——这就是部分更新。

<details markdown="1">
<summary>English</summary>

The script counts `sql.active_record` events per operation; the second line's statement shows only `name` and `updated_at`, proving partial updates.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 只改一列却更新了所有列 | `partial_updates` 被关，或用了 `update_all` | 检查配置；批量写自己控制列 |
| 保存后 SQL 比预期多 | autosave 关联脏了 | 用 `autosave: false` 或先处理子记录 |
| 空保存也发 UPDATE | `updated_at` 被改 | 判断 `changed?` 再保存，或用 `touch: false` |
| 想跳过校验与回调 | — | `update_columns` / `insert_all`（注意副作用） |
| 锁没生效 | 用了 `update_all` | 走实例保存，保留 `lock_version` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Every column updated | Partial updates off, or `update_all` | Check config; control columns for bulk writes |
| More SQL than expected | Dirty autosaved associations | `autosave: false`, or handle children first |
| Empty saves still write | `updated_at` touched | Guard on `changed?` |
| Want to skip checks | — | `update_columns`/`insert_all`, aware of side effects |
| Locking doesn't apply | `update_all` used | Save through the instance |

</details>

## 参考

- `activerecord` 8.1.3：`lib/active_record/persistence.rb`（`save`、`create_or_update`、`update_columns`、`destroy`）、`lib/active_record/callbacks.rb`（`_run_save_callbacks` 等）、`attribute_methods/dirty.rb`（部分更新）。
- [事务与回调](/posts/activerecord-transactions-callbacks/) · [AttributeSet 与脏检查](/posts/activemodel-attribute-set-dirty/)
- [Rails 源码地图](/learning/rails-source-map/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activerecord/lib/active_record/persistence.rb` | L390 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/persistence.rb#L390) |
| `activerecord/lib/active_record/persistence.rb` | L390-L394 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/persistence.rb#L390-L394) |
| `activerecord/lib/active_record/callbacks.rb` | L440-L452 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/callbacks.rb#L440-L452) |

<!-- source-index:end -->
