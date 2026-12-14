---
title: "迁移与 schema：change 什么时候能自动反转，schema.rb 又是怎么来的"
date: 2026-12-14 12:20:00 -0600
categories: [rails, internals]
tags: [rails, activerecord, migrations, schema, command-recorder, reversible, ddl]
description: >-
  迁移执行只有一条主干：migrate(direction) → exec_migration → 有 change 就按方向 change 或 revert{change}，
  否则 public_send(direction)。revert 靠 CommandRecorder 记录与反转 DDL，而 schema.rb 是"读数据库再 dump"的产物。
---

> 素材：`activerecord` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 相关：[Expand/Contract 迁移](/posts/rails-expand-contract-migrations/)（怎么安全地改）、[事务与回调](/posts/activerecord-transactions-callbacks/)（DDL 也在事务里）。

迁移只有两种写法：`change`（可自动反转）或 `up`/`down`（自己写两遍）。但"自动反转"不是魔法——
它靠 `CommandRecorder` 记录你调用的每个 DDL 方法，再用 `inverse_of` 换成相反操作。schema.rb 则是另一条链路：**读数据库结构，再 dump 成 Ruby**。

## TL;DR

- `migrate(direction)` 是唯一主干：`respond_to?(direction)` 才继续，`exec_migration` 在 `Benchmark` 与 `with_connection` 里跑，结束后 `write` schema。
- `exec_migration(conn, direction)` 三条分支：有 `change` → **`:down` 用 `revert { change }`**，否则直接 `change`；没有 `change` → `public_send(direction)`。
- `up`/`down` 实例方法（`:956`/`:962`）会 `delegate = self` 然后调类方法——所以 `def self.up` 与 `def up` 两种写法都支持。
- `revert` 借助 `CommandRecorder`：把 DDL 调用记录下来，`inverse_of` 给出反向操作（`create_table` ↔ `drop_table`）。
- **不可逆操作**（`execute`、`change_column`、部分 `remove_*`）必须在 `reversible` 块里显式声明 up/down。
- `schema.rb` 来自 `SchemaDumper#dump`：先 `tables` 再逐表 `table`/`indexes`，**它是产物，不是源**——改 schema.rb 不会改数据库。

<details markdown="1">
<summary>English</summary>

`migrate(direction)` is the only main line: it exits unless the direction exists, runs `exec_migration` inside a benchmark and a pooled connection, then writes the schema. `exec_migration` branches three ways — with `change`, `:down` runs `revert { change }`; without `change`, it `public_send`s the direction. `revert` records DDL calls through `CommandRecorder` and flips them via `inverse_of`. Irreversible statements need an explicit `reversible` block. `schema.rb` is dumped from the live database (`tables`, `table`, `indexes`), so it is output, never a source.

</details>

## 一、migrate：一条主干

```ruby
# activerecord/lib/active_record/migration.rb:969-987
def migrate(direction)
  return unless respond_to?(direction)
  ...
  time_elapsed = nil
  ActiveRecord::Tasks::DatabaseTasks.migration_connection.pool.with_connection do |conn|
    time_elapsed = ActiveSupport::Benchmark.realtime do
      exec_migration(conn, direction)
    end
  end
  ...
```

源码：`activerecord/lib/active_record/migration.rb:969-987`。

三件事值得注意：

1. **`return unless respond_to?(direction)`**：`change` 迁移没有 `up`/`down` 方法，方向由 `change` + `revert` 处理；`up`/`down` 迁移才走 `respond_to?`；
2. **`with_connection` 包住整个迁移**：DDL 与数据操作共用一条连接，所以"迁移里用另一个连接"会破坏事务语义；
3. **`write` 在最后**：schema 文件只在迁移成功后更新——失败的迁移不会留下半套 schema.rb。

<details markdown="1">
<summary>English</summary>

`migrate` exits early when the direction method is missing (a `change` migration has none), wraps the whole run in a pooled connection so DDL and data share transaction semantics, and writes the schema only after success.

</details>

## 二、exec_migration：change 与 public_send

```ruby
# :990-1000
def exec_migration(conn, direction)
  @connection = conn
  if respond_to?(:change)
    if direction == :down
      revert { change }
    else
      change
    end
  else
    public_send(direction)
  end
```

源码：`activerecord/lib/active_record/migration.rb:990-1000`。

两条路径的语义完全不同：

| 迁移写法 | 向上 | 向下 |
| --- | --- | --- |
| `def change` | 直接执行 | **`revert { change }`**：把 DDL 记下来再反着放 |
| `def up` / `def down` | `public_send(:up)` | `public_send(:down)` |
| 同时有 `change` 与 `up` | `up` 优先（`respond_to?(:up)` 在 `up` 实例方法里判断） | 同理 |

`up`/`down` 实例方法的实现很薄，但解释了一个常见写法：

```ruby
# :956-966
def up
  self.class.delegate = self
  return unless self.class.respond_to?(:up)
  self.class.up
end
```

源码：`activerecord/lib/active_record/migration.rb:956-966`。

所以 `def self.up` 与 `def up` 都能用——实例方法只是把调用转给类方法。

<details markdown="1">
<summary>English</summary>

`change` migrations execute forward and `revert { change }` backward; `up`/`down` migrations simply `public_send` the direction. The instance `up`/`down` are thin wrappers that set `self.class.delegate` and delegate, which is why both `def self.up` and `def up` work.

</details>

## 三、revert 与 CommandRecorder

```ruby
# :857-873
def revert(*migration_classes, &block)
  run(*migration_classes.reverse, revert: true) unless migration_classes.empty?
  if block_given?
    if connection.respond_to? :revert
      connection.revert(&block)
    else
      recorder = command_recorder
      @connection = recorder
      suppress_messages do
        connection.revert(&block)
      end
      @connection = recorder.delegate
      recorder.replay(self)
    end
  end
end
```

源码：`activerecord/lib/active_record/migration.rb:857-873`。

机制是：**在"记录模式"下跑一遍 `change`**，把 DDL 调用交给 `CommandRecorder`：

```ruby
# activerecord/lib/active_record/migration/command_recorder.rb:97 / 117
def record(*command, &block)
def inverse_of(command, args, &block)
```

源码：`activerecord/lib/active_record/migration/command_recorder.rb:97`。

- `record` 把 `create_table(...)` 这样的调用存起来；
- `inverse_of` 决定反操作：`create_table` → `drop_table`、`add_column` → `remove_column`、`change_column` **没有**默认反操作；
- 所以 `execute "SQL"`、`change_column`、部分 `remove_*` 必须写 `reversible { |dir| dir.up { ... }; dir.down { ... } }`。

这也解释了"为什么 `change` 里写 `execute` 之后 `db:rollback` 报 `IrreversibleMigration`"——不是 Rails 懒，而是它确实不知道反操作是什么。

<details markdown="1">
<summary>English</summary>

`revert` runs the block in recording mode, so `CommandRecorder#record` captures each DDL call and `inverse_of` supplies the opposite (`create_table` → `drop_table`, `add_column` → `remove_column`; `change_column` has none). That is why `execute` or `change_column` inside `change` raises `IrreversibleMigration` on rollback — Rails genuinely cannot infer the inverse.

</details>

## 四、schema.rb 是产物

```ruby
# activerecord/lib/active_record/schema_dumper.rb:44 / 134 / 158 / 232
def dump(pool = ActiveRecord::Base.connection_pool, stream = $stdout, config = ActiveRecord::Base)
def tables(stream)
def table(table, stream)
def indexes(table, stream)
```

源码：`activerecord/lib/active_record/schema_dumper.rb:44`。

`SchemaDumper` 从**当前数据库**读结构：先枚举 `tables`，再逐表 dump 列、默认值、索引、外键。
所以：

- **改 `schema.rb` 不会改数据库**——下一次 `db:migrate` 会把它覆盖回去；
- `db:schema:load` 是"按文件建库"，与 `db:migrate` 是两条路（前者快，适合 CI/新环境）；
- 想让 schema.rb 反映变化，只能跑迁移（或 `db:schema:dump`）。

<details markdown="1">
<summary>English</summary>

`SchemaDumper` reads the live database: enumerate tables, then dump columns, defaults, indexes and foreign keys per table. Editing `schema.rb` changes nothing — the next migrate overwrites it. `db:schema:load` builds from the file, `db:migrate` replays history; only migrations (or `db:schema:dump`) update it.

</details>

## 五、验证

```ruby
# migration_probe.rb —— bin/rails runner
m = Class.new(ActiveRecord::Migration[8.1]) do
  def change
    create_table(:probe_things) { |t| t.string :name }
  end
end
m.new.migrate(:up)
puts ActiveRecord::Base.connection.table_exists?(:probe_things)   # true

m.new.migrate(:down)                                             # 触发 revert { change }
puts ActiveRecord::Base.connection.table_exists?(:probe_things)   # false

# 不可逆：直接 execute
bad = Class.new(ActiveRecord::Migration[8.1]) do
  def change
    execute "SELECT 1"
  end
end
begin
  bad.new.migrate(:down)
rescue ActiveRecord::IrreversibleMigration => e
  puts "irreversible"
end
```

前两段证明 `change` 的双向能力，最后一段证明"反操作是显式登记的，不是推断出来的"。

<details markdown="1">
<summary>English</summary>

The probe migrates up and down through `change` (proving `revert` works), then shows a raw `execute` raising `IrreversibleMigration` on the way down.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| `db:rollback` 报 `IrreversibleMigration` | `change` 里有 `execute`/`change_column` | 改写成 `up`/`down`，或用 `reversible` 块 |
| 改了 schema.rb 没生效 | schema.rb 是产物 | 写迁移，或 `db:schema:dump` |
| CI 建库慢 | 用了 `db:migrate` 重放全部历史 | 用 `db:schema:load` |
| 迁移里另一个连接看不到 DDL | DDL 与数据共用连接 | 别在迁移里换连接；必要时分开执行 |
| 迁移失败后 schema.rb 变了 | 极少见（写 schema 在成功后） | 检查是否手动 `db:schema:dump` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| `IrreversibleMigration` on rollback | `execute`/`change_column` inside `change` | Use `up`/`down`, or a `reversible` block |
| Editing schema.rb does nothing | It's generated output | Write a migration, or dump |
| CI database setup is slow | Replaying history with `db:migrate` | Use `db:schema:load` |
| Another connection can't see DDL | DDL and data share one connection | Don't switch connections mid-migration |
| schema.rb changed after a failure | Shouldn't happen | Check for a manual dump |

</details>

## 参考

- `activerecord` 8.1.3：`lib/active_record/migration.rb`（`migrate`、`exec_migration`、`up`/`down`、`revert`）、`lib/active_record/migration/command_recorder.rb`（`record`、`inverse_of`）、`lib/active_record/schema_dumper.rb`（`dump`、`tables`、`table`、`indexes`）。
- [Expand/Contract 迁移](/posts/rails-expand-contract-migrations/) · [Active Record 源码研究](/learning/rails-activerecord/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activerecord/lib/active_record/migration.rb` | L857-L873 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/migration.rb#L857-L873) |
| `activerecord/lib/active_record/migration.rb` | L956-L966 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/migration.rb#L956-L966) |
| `activerecord/lib/active_record/migration.rb` | L969-L987 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/migration.rb#L969-L987) |
| `activerecord/lib/active_record/migration.rb` | L990-L1000 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/migration.rb#L990-L1000) |
| `activerecord/lib/active_record/migration/command_recorder.rb` | L97 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/migration/command_recorder.rb#L97) |
| `activerecord/lib/active_record/schema_dumper.rb` | L44 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/schema_dumper.rb#L44) |

<!-- source-index:end -->
