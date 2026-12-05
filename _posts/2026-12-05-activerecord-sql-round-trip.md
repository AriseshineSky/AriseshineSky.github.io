---
title: "Active Record 一条 SQL 的完整往返：从 where 到 @attributes"
date: 2026-12-05 22:10:00 +0800
categories: [ruby, rails]
tags: [rails, activerecord, arel, query-cache, ruby, source-reading]
description: >-
  把 `User.where(name: "sky").first` 拆成六步：模块拼装、连接租借、WhereClause、Arel、适配器
  执行、LazyAttributeSet 实例化。全部结论对着 Rails 8.1.3 的行号核对，并用一个 30 行的
  sqlite3 脚本把 `sql.active_record` 的真实 payload、query cache 命中、`@attributes` 的类都打出来。
---

> 这是《Active Record 源码研究》专栏第 1 篇，专栏导航：[Active Record 源码研究](/learning/rails-activerecord/)。
>
> 对照版本：**Rails 8.1.3**（`activerecord-8.1.3` 等 12 个 gem 的源码都在本机
> `~/.rbenv/versions/3.3.8/lib/ruby/gems/3.3.0/gems/`，文中行号以该版本为准，
> 文末的 permalink 钉在 `v8.1.3` 标签上）。
>
> 本篇只做一件事：把"一行查询"拆到能逐段对照源码的程度。后面 7 篇再分别钻进连接池、
> Relation/Arel、事务、关联、类型系统、迁移、缓存与锁。

## 一、先看全景

```ruby
User.where(name: "sky").first
```

这行代码在 8.1.3 里会依次穿过六个部位：

| # | 步骤 | 入口 | 产物 |
| --- | --- | --- | --- |
| 1 | 模型类拼装 | `activerecord/lib/active_record/base.rb:282` | 一个进了 `Core/Persistence/ModelSchema/AttributeMethods` 的类 |
| 2 | 借一条连接 | `activerecord/lib/active_record/connection_handling.rb:272` | 当前线程 lease 到的一个 adapter |
| 3 | 构造 Relation | `activerecord/lib/active_record/relation/query_methods.rb:1033` | `where_clause` 里多了一个 Arel 节点 |
| 4 | 编译 SQL | `activerecord/lib/active_record/relation/query_methods.rb:1750` | Arel AST → SQL 字符串 + binds |
| 5 | 执行 | `activerecord/lib/active_record/connection_adapters/abstract/database_statements.rb:72` | `ActiveRecord::Result` |
| 6 | 变成对象 | `activerecord/lib/active_record/persistence.rb:100` | `User` 实例，属性躺在 `LazyAttributeSet` 里 |

关键在于：**1 和 2 是启动期/类级别的，3~6 才是每次查询都要走的**。读源码时先认清这条分界线，
就不会一上来陷在 `Base` 那 600 行模块清单里。

## 二、`ActiveRecord::Base` 不是一个类，是三十个模块的拼装体

`activerecord/lib/active_record/base.rb:282` 打开 `class Base`，往下十几行几乎没有方法，全是 `extend` / `include`：

```ruby
class Base
  include ActiveModel::API

  extend ConnectionHandling      # establish_connection / lease_connection
  extend QueryCache::ClassMethods
  extend Querying               # find / find_by / _query_by_sql
  extend Enum
  extend Delegation::DelegateCache
  ...
  include Core                  # ==、find、all 这些类方法入口
  include Persistence           # save / update / destroy / instantiate
  include ModelSchema
  include AttributeMethods
  include Callbacks             # 模型回调 = ActiveSupport::Callbacks 的一个实例
  include Associations
  include Transactions
  include CounterCache
```

（完整清单见 `activerecord/lib/active_record/base.rb:283-330`。）

这份清单其实就是"Active Record 的目录"：

- **`extend` 的**是类方法：怎么连库（`ConnectionHandling`）、如何生成 finder（`Querying`）、
  `enum` 怎么定义（`Enum`）、`belongs_to` 怎么建反射（`Associations` 里再 `extend`）。
- **`include` 的**是实例方法：`save`（`Persistence`）、属性读写（`AttributeMethods`）、
  脏检查（`Attributes`）、事务（`Transactions`）、回调（`Callbacks`）。

第一个 `include ActiveModel::API` 值得单独说：它把 `valid?`、`errors`、`persisted?`、
`to_model`、`to_key` 这些"模型契约"从 Active Model 里搬了进来。所以 **Active Record 的模型
首先是一个 Active Model 对象，其次才是一个会写数据库的对象**——`app/models/` 里那些只有
验证、不落库的表单对象，和 `ApplicationRecord` 用的是同一套属性机制。

这也决定了阅读顺序：先看 `AttributeMethods` 与 `ModelSchema`（属性从哪来），再看
`Persistence`（属性怎么写回去），最后才是 `Associations`/`Transactions`（它们都建立在前面两者之上）。

## 三、连接不是 `Base` 的属性，是线程的租约

Rails 8.0 起，"拿连接"这件事从 `connection` 改名为 `lease_connection`：

```ruby
# connection_handling.rb:272
def lease_connection
  connection_pool.lease_connection
end
```

链路是三步：

1. `establish_connection`（`activerecord/lib/active_record/connection_handling.rb:50`）把 `database.yml` 里的一段配置交给
   `ConnectionHandler`，由它按 `(role, shard)` 造出一个 `ConnectionPool`；
2. `lease_connection` → `connection_pool`（`activerecord/lib/active_record/connection_handling.rb:345`）→
   `ConnectionPool#lease_connection`（`activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb:355`）；
3. 池子第一次被要连接时走 `checkout`（`activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb:630`）→ `acquire_connection`
   （`activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb:1156`），真正建立 socket 的是 adapter 的 `connect`。

那 `Base.connection` 呢？它还在，只是变成了"永久租借"语义，而且会告警：

```ruby
# connection_handling.rb:277
def connection
  pool = connection_pool
  if pool.permanent_lease?
    case ActiveRecord.permanent_connection_checkout
    when :deprecated
      ActiveRecord.deprecator.warn "Called deprecated `ActiveRecord::Base.connection` method."
```

这是 8.x 最容易被忽略的一处行为变化：**`Base.connection` 会让连接永久绑在当前执行上下文上**
（默认是线程；若 `config.active_support.isolation_level = :fiber`，则由 `IsolatedExecutionState` 按 Fiber 隔离），
以后无论请求结束与否都不还回池子。要么用 `lease_connection`，要么用
`with_connection`（`activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb:450`）在块结束时自动归还。

`ConnectionHandler#retrieve_connection`（`activerecord/lib/active_record/connection_adapters/abstract/connection_handler.rb:191`）负责的是"哪个池"：
role（writing/reading）与 shard 由 `connected_to` 动态切换，`retrieve_connection_pool`
（`activerecord/lib/active_record/connection_adapters/abstract/connection_handler.rb:212`）里 `strict: false` 的那套回退逻辑，就是多库配置下"找不到池子时
回落到 primary"的实现。

## 四、`where` 什么都不做

`where` 的整个函数体只有五行（`activerecord/lib/active_record/relation/query_methods.rb:1033`）：

```ruby
def where(*args)
  if args.empty?
    WhereChain.new(spawn)      # User.where.not(...) / where.missing(...)
  elsif args.length == 1 && args.first.blank?
    self                       # where(nil) / where("") 直接返回自己
  else
    spawn.where!(*args)        # 复制一份 Relation，再往 where_clause 里加条件
  end
end
```

`spawn`（`activerecord/lib/active_record/relation/spawn_methods.rb:9`）就是 `clone`（已经在某个 scope 里时用 `model.all`），
`where!`（`activerecord/lib/active_record/relation/query_methods.rb:1043`）只有一句：

```ruby
self.where_clause += build_where_clause(opts, rest)
```

`build_where_clause` 把 `{name: "sky"}` 交给 `PredicateBuilder`，产出一个 Arel 的 `Equality`
节点，塞进 `WhereClause`。**到这里为止没有连接、没有 SQL、没有数据库**。

`to_sql` 也不会执行，它只是把 AST 交给 visitor：

```ruby
# relation.rb:1230
def to_sql
  @to_sql ||= if eager_loading?
    ...
  else
    conn = klass.connection_pool.pin_connection!(...)
    conn.unprepared_statement { conn.to_sql(arel) }
  end
end
```

实测有个反直觉的小细节：`loaded?` 在加载前返回的是 **`nil` 而不是 `false`**（`@loaded` 从没被赋值），
所以 `relation.loaded? == false` 是 `false`，判断"是否已加载"只能写 `unless relation.loaded?`。

## 五、`first` 才踩油门

`first` 在 `activerecord/lib/active_record/relation/finder_methods.rb:173`，最终落到 `find_nth_with_limit`（同文件 `:604`）：

```ruby
def find_nth_with_limit(index, limit)
  if loaded?
    records[index, limit] || []
  else
    relation = ordered_relation          # 没排序就补 primary_key ASC
    ...
    relation.limit(limit).to_a           # to_a → load
  end
end
```

`to_a` → `load`（`activerecord/lib/active_record/relation.rb:1199`）：

```ruby
def load(&block)
  if !loaded? || scheduled?
    @records = exec_queries(&block)
    @loaded = true
  end
  self
end
```

`exec_queries`（`activerecord/lib/active_record/relation.rb:1423`）做四件事，顺序很重要：

1. `lock_value && model.current_preventing_writes` 时直接抛 `ReadOnlyError`；
2. `skip_query_cache_if_necessary`（`activerecord/lib/active_record/relation.rb:1490`）里取 rows：有异步 future 就 `future.result`，
   否则 `exec_main_query`；
3. `instantiate_records(rows)` 把行变成对象；
4. `preload_associations` / `readonly!` / `strict_loading!` 依次打标。

`exec_main_query`（`activerecord/lib/active_record/relation.rb:1447`）里有两条分岔：

- `where_clause.contradiction?`（`activerecord/lib/active_record/relation/where_clause.rb:99`）为真时**直接返回 `[]`**，
  一条 SQL 都不发——`User.where(id: [])` 就是靠这里免掉一次往返；
- `eager_loading?`（有 `includes`/`joins`）走 `apply_join_dependency` + `select_all`，
  否则走 `model._query_by_sql(c, arel)`（`activerecord/lib/active_record/querying.rb:67`）。

## 六、Arel：不是 ORM，是 SQL 的 AST

`build_arel`（`activerecord/lib/active_record/relation/query_methods.rb:1750`）的签名就是全部秘密：

```ruby
def build_arel(aliases)
  arel = Arel::SelectManager.new(table)     # 从一张表开始
  build_joins(arel.join_sources, aliases)
  arel.where(where_clause.ast)              # WhereClause 只是一堆 Arel 节点
  arel.order(*order_values.flat_map(&:to_sql)) ...
  arel.take(limit_value)
  arel.skip(offset_value)
```

所以 `where`/`order`/`limit` 各自只往 AST 上挂节点，真正的字符串化发生在 adapter 的 visitor
（`to_sql`）。这也解释了几件常见怪事：

- `where` 里写 `id: []` 能"优化成不查询"，因为 `contradiction?` 能看懂 AST；
- `order` 传字符串会被 `sanitize_sql` 处理，而传 Arel 节点则原样拼进 AST；
- `Relation#to_sql` 与 `Relation#explain` 走的是同一条编译路径，只是后者把 SQL 前面加上 `EXPLAIN`。

## 七、SQL 出口：`select_all` → adapter → instrumentation

`select_all`（`activerecord/lib/active_record/connection_adapters/abstract/database_statements.rb:72`）是 Arel 与字符串的分界线：

```ruby
def select_all(arel, name = nil, binds = [], preparable: nil, async: false, allow_retry: false)
  arel = arel_from_relation(arel)
  sql, binds, preparable, allow_retry = to_sql_and_binds(arel, binds, preparable, allow_retry)
  select(sql, name, binds, prepare: prepared_statements && preparable, ...)
end
```

往下是 `execute`（`:139`）/ `exec_query`（`:150`）/ `internal_exec_query`（`:554`）。
`internal_exec_query` 是**适配器覆盖的钩子**：抽象层把 SQL、binds、prepared statement 的
选择都准备好，sqlite3/mysql2/pg 各自实现"怎么把参数塞进驱动"。

每条 SQL 都会在 `activerecord/lib/active_record/connection_adapters/abstract_adapter.rb:1206` 打一个 `sql.active_record` 事件：

```ruby
instrumenter.instrument("sql.active_record", payload) do ... end
```

8.1.3 的 payload 实测包含这些键（用 30 行脚本订阅出来的）：

```text
[:affected_rows, :allow_retry, :async, :binds, :connection,
 :name, :row_count, :sql, :transaction, :type_casted_binds]
```

其中 `:connection` / `:row_count` / `:affected_rows` 是 8.x 相对 7.x 新增的——所以
"按 payload 字段写监控"的代码，跨大版本要重新对一遍。

## 八、QueryCache：第二次同样的 SELECT 不发

QueryCache 是包在 `select_all` 外面的一层（`activerecord/lib/active_record/connection_adapters/abstract/query_cache.rb:263`）：

```ruby
def select_all(arel, name = nil, binds = [], ...)
  if @query_cache&.enabled?
    sql, binds = to_sql_and_binds(...)
    if @query_cache[sql].key?(binds)
      ActiveSupport::Notifications.instrument("sql.active_record",
        sql: sql, binds: binds, cached: true, ...)
      @query_cache[sql][binds]
    else
      @query_cache[sql][binds] = super
    end
  else
    super
  end
end
```

三个入口：`cache`（`:233`）开一个块级缓存、`uncached`（`:245`）临时旁路、`enable_query_cache!`
（`:237`）给 request 级别用。它在 executor 里按请求开关，所以**同一个请求内的重复查询会被吃掉，
跨请求不会**——这也是"`rails runner` 里写循环看不到缓存效果"的原因。

实测（把两次一样的查询包在 `ActiveRecord::Base.cache do ... end` 里）：

```text
in cache block: cached flags = ["nil", "true"]
```

第一次 `cached` 是 `nil`（payload 里没这个键），第二次才是 `true`。

补充两个生产中常踩的细节：
- **失效时机**：同一连接上的任何写操作（`INSERT`/`UPDATE`/`DELETE` 或事务回滚）都会清空整个 `@query_cache`；但如果绕过 `exec_update` 直接调用底层 `execute("UPDATE ...")`，或者其他进程写入了数据库，缓存不会自动失效。
- **缓存的是 `Result` 而非对象**：命中 QueryCache 后仍会执行 `instantiate_records`，因此 `after_find` / `after_initialize` 回调依然会触发。

## 九、行 → 对象：`Result` 和 `LazyAttributeSet`

`exec_main_query` 返回的是 `ActiveRecord::Result`：`activerecord/lib/active_record/result.rb:107` 的 `initialize(columns, rows,
column_types)` 只是把 driver 的二维数组收进来，`to_ary`（`:149`）才做 `cast_values`（`:190`）——
即"按列类型把字符串转成 Integer/Time"。

`instantiate_records`（`activerecord/lib/active_record/relation.rb:1479`）逐行调用 `model.instantiate`（`activerecord/lib/active_record/persistence.rb:100`）：

```ruby
def instantiate(attributes, column_types = {}, &block)
  klass = discriminate_class_for_record(attributes)   # STI：读 type 列决定用哪个类
  instantiate_instance_of(klass, attributes, column_types, &block)
end
```

`instantiate_instance_of` 建实例后调 `init_with_attributes`，属性集合由
`LazyAttributeSet`（`activemodel/lib/active_model/attribute_set/builder.rb:21`）持有：

```ruby
class LazyAttributeSet < AttributeSet
  def initialize(values, types, additional_types, default_attributes, attributes = {})
```

"Lazy" 是 8.x 的一个性能设计：**查出来的行不会立刻给每一列都建 `Attribute` 对象**，
只有在 `materialize`（同文件 `:151`）被触发（读属性、`attributes`、`inspect`）时才逐列构造。
所以 `SELECT *` 拿回 40 列、代码只读 2 列时，另外 38 列的类型转换是省掉的。

读属性走 `_read_attribute`（`activerecord/lib/active_record/attribute_methods/read.rb:38`），类型转换在
`ActiveModel::Type::Value#cast`（`activemodel/lib/active_model/type/value.rb:57`）；
而 `attribute_types["age"]` 返回的不是通用的 `ActiveModel::Type::Integer`，而是适配器自己的
`ActiveRecord::ConnectionAdapters::SQLite3Adapter::SQLite3Integer`——**类型系统是按 adapter 分层的**，
这一层差异在下一篇"属性与类型"里展开。

至于列从哪来：`ModelSchema#load_schema!`（`activerecord/lib/active_record/model_schema.rb:604`）在第一次需要列信息时
读 `columns_hash`，生成 attribute methods，然后缓存进 `schema_cache`。这就是"第一个请求慢一点"的原因——生产环境通常配合 `rails db:schema:cache:dump` 生成 `db/schema_cache.yml`，在启动期直接加载，避免首个请求查询数据库元数据。

## 十、可复现实验

```ruby
# ruby ar_roundtrip.rb （需要 activerecord 8.1.3 + sqlite3）
gem "activerecord", "8.1.3"
require "active_record"
ActiveRecord::Base.establish_connection(adapter: "sqlite3", database: ":memory:")
ActiveRecord::Schema.verbose = false
ActiveRecord::Schema.define { create_table(:users) { |t| t.string :name; t.integer :age } }
class User < ActiveRecord::Base; end
User.create!(name: "sky", age: 30)

rel = User.where(name: "sky")
p [rel.class, rel.loaded?, rel.to_sql, rel.loaded?]

sub = ActiveSupport::Notifications.subscribe("sql.active_record") do |*a|
  e = ActiveSupport::Notifications::Event.new(*a)
  p e.payload.slice(:name, :sql, :binds, :type_casted_binds, :cached)
end
User.where(name: "sky").first
```

实测输出（摘录）：

```text
[User::ActiveRecord_Relation,
 nil,
 "SELECT \"users\".* FROM \"users\" WHERE \"users\".\"name\" = 'sky'",
 nil]
{:name=>"User Load",
 :sql=>"SELECT \"users\".* FROM \"users\" WHERE \"users\".\"name\" = ? ORDER BY \"users\".\"id\" ASC LIMIT ?",
 :type_casted_binds=>["sky", 1]}
```

三点可以直接对上源码：

1. `to_sql` 里没有 `ORDER BY` / `LIMIT`，带 `?` 的那条才有——后者是 `first` 补上的；
2. `loaded?` 前后都是 `nil`；
3. `binds` 里第二个参数是 `LIMIT 1`，它的名字就叫 `LIMIT`（不是列名）。

## 十一、这条链上留给后面章节的钩子

| 钩子 | 位置 | 后面哪篇讲 |
| --- | --- | --- |
| `ConnectionPool#checkout` / `Reaper` | `activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb:630` | 第 2 篇 连接池 |
| `PredicateBuilder` / `WhereClause` | `relation/predicate_builder.rb` | 第 3 篇 Relation 与 Arel |
| `after_commit` / `savepoint` | `activerecord/lib/active_record/transactions.rb:231` | 第 4 篇 事务 |
| `preload_associations` | `activerecord/lib/active_record/relation.rb:1423` 之后 | 第 5 篇 关联与预加载 |
| `Type#cast` / `serialize` | `activemodel/lib/active_model/type/value.rb:57` | 第 6 篇 属性与类型 |
| `schema_statements` | `connection_adapters/abstract/schema_statements.rb` | 第 7 篇 迁移 |
| `QueryCache` / `StatementCache` | `activerecord/lib/active_record/connection_adapters/abstract/query_cache.rb:263` | 第 8 篇 缓存与锁 |

下一篇从 `ConnectionPool` 开始：`checkout` 超时到底在等谁、`Reaper` 怎么回收僵死连接、
`with_connection` 与 `lease_connection` 在 Fiber 调度下为什么会互相踩。

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（Rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activerecord/lib/active_record/base.rb` | L282 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/base.rb#L282) |
| `activerecord/lib/active_record/base.rb` | L283-L330 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/base.rb#L283-L330) |
| `activerecord/lib/active_record/connection_handling.rb` | L50 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_handling.rb#L50) |
| `activerecord/lib/active_record/connection_handling.rb` | L272 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_handling.rb#L272) |
| `activerecord/lib/active_record/connection_handling.rb` | L345 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_handling.rb#L345) |
| `activerecord/lib/active_record/relation/query_methods.rb` | L1033 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/relation/query_methods.rb#L1033) |
| `activerecord/lib/active_record/relation/query_methods.rb` | L1043 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/relation/query_methods.rb#L1043) |
| `activerecord/lib/active_record/relation/query_methods.rb` | L1750 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/relation/query_methods.rb#L1750) |
| `activerecord/lib/active_record/connection_adapters/abstract/database_statements.rb` | L72 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract/database_statements.rb#L72) |
| `activerecord/lib/active_record/persistence.rb` | L100 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/persistence.rb#L100) |
| `activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb` | L355 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb#L355) |
| `activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb` | L450 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb#L450) |
| `activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb` | L630 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb#L630) |
| `activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb` | L1156 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb#L1156) |
| `activerecord/lib/active_record/connection_adapters/abstract/connection_handler.rb` | L191 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract/connection_handler.rb#L191) |
| `activerecord/lib/active_record/connection_adapters/abstract/connection_handler.rb` | L212 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract/connection_handler.rb#L212) |
| `activerecord/lib/active_record/relation/spawn_methods.rb` | L9 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/relation/spawn_methods.rb#L9) |
| `activerecord/lib/active_record/relation/finder_methods.rb` | L173 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/relation/finder_methods.rb#L173) |
| `activerecord/lib/active_record/relation.rb` | L1199 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/relation.rb#L1199) |
| `activerecord/lib/active_record/relation.rb` | L1423 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/relation.rb#L1423) |
| `activerecord/lib/active_record/relation.rb` | L1447 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/relation.rb#L1447) |
| `activerecord/lib/active_record/relation.rb` | L1479 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/relation.rb#L1479) |
| `activerecord/lib/active_record/relation.rb` | L1490 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/relation.rb#L1490) |
| `activerecord/lib/active_record/relation/where_clause.rb` | L99 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/relation/where_clause.rb#L99) |
| `activerecord/lib/active_record/querying.rb` | L67 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/querying.rb#L67) |
| `activerecord/lib/active_record/connection_adapters/abstract_adapter.rb` | L1206 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract_adapter.rb#L1206) |
| `activerecord/lib/active_record/connection_adapters/abstract/query_cache.rb` | L263 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract/query_cache.rb#L263) |
| `activerecord/lib/active_record/result.rb` | L107 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/result.rb#L107) |
| `activemodel/lib/active_model/attribute_set/builder.rb` | L21 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/attribute_set/builder.rb#L21) |
| `activerecord/lib/active_record/attribute_methods/read.rb` | L38 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/attribute_methods/read.rb#L38) |
| `activemodel/lib/active_model/type/value.rb` | L57 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/type/value.rb#L57) |
| `activerecord/lib/active_record/model_schema.rb` | L604 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/model_schema.rb#L604) |
| `activerecord/lib/active_record/transactions.rb` | L231 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/transactions.rb#L231) |

<!-- source-index:end -->
