---
title: "Rails 到底用了 PostgreSQL 的哪些特性"
date: 2026-12-14 14:00:00 +0800
categories: [ruby, rails]
tags: [rails, postgresql, activerecord, arel, schema, types, source-reading]
description: >-
  从 9.5 的版本门槛到 18 的 virtual column：Active Record 的 PostgreSQL 适配器把
  SKIP LOCKED、ON CONFLICT、RETURNING、数组/范围/JSONB/HSTORE/枚举、CONCURRENTLY、
  NOT VALID、DEFERRABLE、advisory lock、LISTEN/NOTIFY 分别接在哪一层；哪些是 Rails
  真在用，哪些只是暴露了 API。全部对着 Rails 8.1.3 的行号核对。
---

> 这是《Rails 与 PostgreSQL 研究》专栏第 2 篇，专栏导航：[Rails 与 PostgreSQL 研究](/learning/rails-postgres/)。
>
> 对照版本：**Rails 8.1.3**（`activerecord-8.1.3` 的 `postgresql_adapter.rb` 1212 行，
> `connection_adapters/postgresql/` 下 38 个文件、3885 行）。文中所有 `path:line` 都按该版本核对，
> 文末的 permalink 钉在 `v8.1.3`。

Rails 对 PostgreSQL 的支持经常被低估成“换一个 adapter”。实际上 `PostgreSQLAdapter` 做的是一层
**能力协商**：连接时读服务器版本，打开一组 `supports_*` 开关；上层（`insert_all`、schema dumper、
migration）只问这些开关，不直接问版本。于是同一份 Rails 代码在 9.5 上会退化，在 15 上会多出
`NULLS NOT DISTINCT`，在 18 上会多出 virtual generated column。

这篇按“连接 → 类型 → DDL → DML → 事务 → 组件”的顺序，把 Rails 真正用到的 PostgreSQL 特性过一遍。
重点不是列 API，而是回答两个问题：**这个特性接在 Rails 的哪一层？如果不支持，Rails 会怎么退化？**

## TL;DR

- **最低 9.5**：`check_version` 直接拒绝更老的服务器；`ON CONFLICT`、`SKIP LOCKED` 都从 9.5 开始
  （`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:684-689`、`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:268-274`）。
- **能力位而不是版本号**：identity 10、native partitioning 10、partitioned index/include 11、
  virtual column 12、`ROLLBACK AND CHAIN` 12、`NULLS NOT DISTINCT` 15、`CLOSE PREPARED` 17
  （`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:188-300`）。
- **类型表是声明的**：`NATIVE_DATABASE_TYPES` 从 `uuid`、`jsonb`、`hstore`、`tsvector`、`ltree`、`citext`
  一直列到几何类型；数组与范围是 `add_modifier`，枚举/域/复合类型在连接后从 `pg_type`/`pg_range` 动态注册
  （`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:134-181`、`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:691-759`、`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:888-910`、`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:1189-1207`）。
- **DDL 几乎全接上了**：`CREATE EXTENSION`、`CREATE TYPE ... AS ENUM`、`CONCURRENTLY`、
  partial/expression/include index、`NULLS NOT DISTINCT`、`NOT VALID` + `VALIDATE CONSTRAINT`、
  `DEFERRABLE`、`EXCLUDE USING gist`、`USING` 类型转换、generated column。
- **DML 的两个核心是 `RETURNING` 和 `ON CONFLICT`**：`insert_all`/`upsert_all` 先找匹配的唯一索引，
  再生成 `ON CONFLICT ... DO NOTHING/UPDATE ... RETURNING`；没有唯一索引会直接报错
  （`activerecord/lib/active_record/insert_all.rb:149-188`、`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:665-682`）。
- **事务层暴露了三件事**：隔离级别、savepoint、DDL 事务；迁移用 `pg_try_advisory_lock` 做互斥，
  锁 id 是 `crc32(current_database) * MIGRATOR_SALT`（`activerecord/lib/active_record/migration.rb:1606-1629`）。
- **核心组件里真正用 `LISTEN/NOTIFY` 的只有 Action Cable**；Solid Queue 不用，它靠 `SKIP LOCKED`
  和轮询（`actioncable/lib/action_cable/subscription_adapter/postgresql.rb:19-23`、`actioncable/lib/action_cable/subscription_adapter/postgresql.rb:88-112`）。

## 一、适配器边界：三层，不是一层

Rails 的 PG 栈可以拆成四层，出问题时先定位在哪一层：

| 层 | 位置 | 负责 |
| --- | --- | --- |
| 驱动 | `pg` gem（libpq） | 连接、协议、编解码、`wait_for_notify` |
| 适配器 | `PostgreSQLAdapter` | 能力位、会话参数、DDL/DML、事务、类型映射 |
| SQL 生成 | `Arel::Visitors::PostgreSQL` | `UPDATE ... FROM`、带 `LIMIT` 的更新/删除子查询 |
| 类型 | `PostgreSQL::OID::*` | 数组、范围、JSONB、HSTORE、枚举、UUID、INTERVAL、几何 |

`PostgreSQLAdapter` 继承 `AbstractAdapter`，`ADAPTER_NAME = "PostgreSQL"`（`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:54`）。
它没有把 PostgreSQL 藏起来：session 参数、扩展、枚举、advisory lock、`SET CONSTRAINTS` 都是公开方法。
这也意味着“Rails 不支持某个 PG 特性”通常不是不能做，而是**没有类型/迁移 DSL，需要 `execute` 或 Arel.sql**。

最低版本门槛是 9.5：

```ruby
# activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:684-689
def check_version
  if database_version < 9_05_00
    raise "Your version of PostgreSQL (#{database_version}) is too old. ..."
  end
end
```

9.5 是分水岭：`ON CONFLICT`（upsert）和 `FOR UPDATE SKIP LOCKED` 都从这一版开始。
Rails 8.1.3 的 `insert_all`、`upsert_all`、Solid Queue 的 claim 都直接建立在这两个能力上；
没有它们，Rails 会退回“逐条插入 + 捕获唯一冲突”或“普通 `FOR UPDATE` 等锁”。

## 二、连接建立：Rails 替你 SET 了什么

`configure_connection` 是每次建连都会跑的初始化（`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:977-1020`）：

| 配置 | 实际 SQL / 行为 |
| --- | --- |
| `encoding` | `set_client_encoding`，默认 `unicode` |
| `min_messages` | `SET client_min_messages TO ...`，默认 `warning` |
| `schema_search_path` / `schema_order` | `SET search_path TO ...` |
| `standard_conforming_strings` | 设为 on，省掉 `E'...'` 转义 |
| `intervalstyle` | 固定 `SET intervalstyle = iso_8601`，让 `ActiveSupport::Duration.parse` 能解析 |
| `variables` | 逐条 `SET SESSION <k> TO <v>`，`v = :default` 时 `TO DEFAULT` |
| `default_timezone: :utc` | `SET SESSION timezone TO 'UTC'` |

`variables` 是 Rails 暴露给运维最重要的口子。下面这些都可以直接写进 `database.yml`：

```yaml
production:
  adapter: postgresql
  variables:
    statement_timeout: 5s
    lock_timeout: 2s
    idle_in_transaction_session_timeout: 30s
    application_name: myapp-web
```

Rails 会把它们变成 `SET SESSION statement_timeout TO '5s'` 之类的语句（`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:998-1012`）。
这比在每个请求里包 `ActiveRecord::Base.connection.execute("SET ...")` 可靠得多：连接池复用时，
每条新连接都会带上同样的设置。

`min_messages` 不是“日志级别”，它设的是 PostgreSQL 的 `client_min_messages`；`schema_search_path`
会影响未加 schema 前缀的表名解析，也会影响 prepared statement 的缓存 key：

```ruby
# postgresql_adapter.rb:935-937
def sql_key(sql)
  "#{schema_search_path}-#{sql}"
end
```

同一句 SQL 在 `search_path` 变化后会被当成不同的 prepared statement，这是多 schema 应用里
“为什么 prepared statement 数量翻倍”的常见原因。

`create_database` 还能把库级参数一次写完：`encoding`、`owner`、`template`、`locale_provider`、
`locale`、`collation`、`ctype`、`tablespace`、`connection_limit`
（`activerecord/lib/active_record/connection_adapters/postgresql/schema_statements.rb:23-56`）。
这些是 `CREATE DATABASE` 的参数，不是连接参数；Rails 把它们从 `database.yml` 透传过去。

## 三、类型系统：一张声明表，加一层运行时发现

### 3.1 声明表

`NATIVE_DATABASE_TYPES` 是 Rails 对“PostgreSQL 有哪些列类型”的静态声明
（`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:134-181`）。挑几个不常见的：

```ruby
uuid:        { name: "uuid" },
json:        { name: "json" },
jsonb:       { name: "jsonb" },
hstore:      { name: "hstore" },
tsvector:    { name: "tsvector" },
ltree:       { name: "ltree" },
citext:      { name: "citext" },
inet:        { name: "inet" },
cidr:        { name: "cidr" },
macaddr:     { name: "macaddr" },
daterange:   { name: "daterange" },
tsrange:     { name: "tsrange" },
tstzrange:   { name: "tstzrange" },
int4range:   { name: "int4range" },
int8range:   { name: "int8range" },
interval:    { name: "interval" },
money:       { name: "money" },
point:       { name: "point" },
line:        { name: "line" },
lseg:        { name: "lseg" },
box:         { name: "box" },
path:        { name: "path" },
polygon:     { name: "polygon" },
circle:      { name: "circle" },
bit:         { name: "bit" },
bit_varying: { name: "bit varying" },
xml:         { name: "xml" },
oid:         { name: "oid" },
enum:        {} # 特殊类型，需要 enum_type
```

这张表决定了 migration 里 `t.uuid`、`t.jsonb`、`t.daterange`、`t.citext` 生成什么 SQL。
`datetime` 是动态的：`datetime_type` 决定它落到 `timestamp` 还是 `timestamptz`。

`type_to_sql` 在最后补数组后缀：

```ruby
# postgresql/schema_statements.rb:867-903
sql = "#{sql}[]" if array && type != :primary_key
```

所以 `t.string :tags, array: true` 生成 `character varying[]`；`t.enum :status, enum_type: "status"` 生成
`status`（枚举类型名），没有 `enum_type` 会直接抛 `ArgumentError`。

### 3.2 运行时发现

连接建立后，`load_additional_types` 会查 `pg_type` / `pg_range`，把数据库里已有的类型注册进 type map
（`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:888-910`）。`TypeMapInitializer` 按 `typtype` 分流
（`activerecord/lib/active_record/connection_adapters/postgresql/oid/type_map_initializer.rb:19-33`）：

- `r` → range，注册 `OID::Range`；
- `e` → enum，注册 `OID::Enum`；
- `d` → domain，映射到 base type；
- `typinput = array_in` → array，注册 `OID::Array`；
- `typelem != 0` → composite，注册成 `OID::Vector`。

这解释了两个常见现象：

1. **自定义 enum 不需要在 Rails 里声明**：只要数据库里有 `CREATE TYPE status AS ENUM (...)`，
   `t.enum :status, enum_type: "status"` 就能用；schema dumper 也会把它 dump 成 `create_enum`
   （`activerecord/lib/active_record/connection_adapters/postgresql/schema_dumper.rb:36-48`）。
2. **domain 会退化成 base type**：`register_domain_type` 用 `typbasetype` 找到基础类型，domain 的名字和约束
   不会出现在模型属性里；schema dump 也不会重建 domain（`activerecord/lib/active_record/connection_adapters/postgresql/oid/type_map_initializer.rb:81-87`）。
   composite 更弱：`OID::Vector` 的 `cast` 直接返回原字符串（`activerecord/lib/active_record/connection_adapters/postgresql/oid/vector.rb:21-23`），
   没有字段级映射。要用 composite，基本得自己写类型或 `execute`。

### 3.3 几个类型的真实语义

| 类型 | Rails 的行为 | 注意 |
| --- | --- | --- |
| `json` / `jsonb` | `Type::Json` / `OID::Jsonb`，Ruby 侧 Hash/Array | 两者在 Ruby 侧几乎一样；索引、去重、`?`/`@>` 只有 `jsonb` 有 |
| `hstore` | `OID::Hstore` 自己解析 `"k"=>"v"` 文本（`activerecord/lib/active_record/connection_adapters/postgresql/oid/hstore.rb:18-60`） | 需要 `CREATE EXTENSION hstore`；Rails 不会自动建 |
| `text[]` / `integer[]` | `OID::Array` 用 `PG::TextEncoder/Decoder::Array`（`activerecord/lib/active_record/connection_adapters/postgresql/oid/array.rb:16-50`） | 嵌套数组、引号、NULL 由 pg gem 处理；不要手拼 `{}` |
| `tsrange` / `tstzrange` | `OID::Range` 转成 Ruby `Range` | `infinity` 会变 `Float::INFINITY`；`exclude_end?` 与 PG 的开闭区间要核对 |
| `tsvector` | `OID::SpecializedString`，只保证字符串 | 全文检索的 `to_tsvector`、`ts_rank`、GIN 索引要自己写 SQL |
| `citext` / `ltree` | `SpecializedString` | 需要 extension；大小写不敏感/树路径比较在数据库侧 |
| `uuid` | `OID::Uuid`；`create_table id: :uuid` 默认 `gen_random_uuid()` | PG 13+ 内置 `gen_random_uuid()`，更老的库要 `pgcrypto` |
| `inet` / `cidr` / `macaddr` | `OID::Inet` / `Cidr` / `Macaddr` | 有专门的 Ruby 类型，不是普通 String |
| 几何类型 | 除 `point` 外多是 `SpecializedString` | `point` 有 `OID::Point`；`line`/`box`/`polygon` 只是字符串 |
| `vector` | `OID::Vector`，`cast` 返回字符串 | 这是 pgvector 的类型位；Rails 不做距离计算，`neighbor` 之类的 gem 才做 |

最后一行值得单独说：Rails 8.1 注册了 `:vector`（`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:1207`），但 `OID::Vector#cast`
只是原样返回（`activerecord/lib/active_record/connection_adapters/postgresql/oid/vector.rb:21-23`）。它解决的是“未知 OID 警告”，不是“向量检索”。
`nearest_neighbors`、`<=>`、HNSW/IVFFlat 索引都不在 Rails 里。

## 四、DDL：扩展、枚举、索引、约束

### 4.1 扩展与 schema

`enable_extension` 是 `CREATE EXTENSION IF NOT EXISTS`，并 `reload_type_map`
（`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:488-499`）；`disable_extension(force: :cascade)` 对应 `DROP EXTENSION ... CASCADE`
（`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:501-506`）。`extension_available?` / `extension_enabled?` 查 `pg_available_extensions`，
`extensions` 查 `pg_extension`（`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:508-531`）。schema dumper 会把已安装扩展写成 `enable_extension`
（`activerecord/lib/active_record/connection_adapters/postgresql/schema_dumper.rb:25-34`），所以 `structure.sql`/`schema.rb` 能带上 `pgcrypto`、`hstore`、
`pg_trgm` 这些依赖。

schema 本身也有完整 API：`create_schema`、`drop_schema`、`rename_schema`、`schema_search_path=`、
`current_schemas`；dumper 会把非 `public` 的 schema 写成 `create_schema`
（`activerecord/lib/active_record/connection_adapters/postgresql/schema_statements.rb:273-321`、`activerecord/lib/active_record/connection_adapters/postgresql/schema_dumper.rb:50-59`）。
多租户按 schema 隔离时，这些方法比手写 `execute` 安全。

### 4.2 枚举

Rails 把 PostgreSQL enum 当成一等类型：

```ruby
create_enum :status, %w[draft published archived]
add_enum_value :status, "deleted", after: "archived"
rename_enum_value :status, from: "draft", to: "new"
```

对应 `create_enum`、`add_enum_value`、`rename_enum_value`、`drop_enum`
（`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:556-634`）。`enum_types` 查 `pg_enum` 并按 `enumsortorder` 排序
（`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:533-554`），所以 dumper 能还原顺序。

两个运维细节：
- `ALTER TYPE ... ADD VALUE` 在 PostgreSQL 12 之前不能在事务块里执行；12+ 可以，但**同一事务里不能使用新值**。
  Rails 的 migration 默认包 DDL 事务，所以“加完枚举值马上插一条用它的记录”要拆成两个 migration，
  或者 `disable_ddl_transaction!`。
- 删除枚举值 PostgreSQL 不支持；只能重建类型。Rails 只提供 `drop_enum`/`rename_enum`，没有“删一个 value”。

### 4.3 索引

`add_index` 的选项基本都能落到 PG：

| 选项 | 生成 |
| --- | --- |
| `algorithm: :concurrently` | `CREATE INDEX CONCURRENTLY`（`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:301-303`、`activerecord/lib/active_record/connection_adapters/abstract/schema_statements.rb:1537-1541`） |
| `where:` | 部分索引 `WHERE ...`（`activerecord/lib/active_record/connection_adapters/abstract/schema_creation.rb:120`） |
| `include:` | `INCLUDE (...)`，PG 11+（`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:204-206`） |
| `using:` | `USING gin/gist/brin/hash` 等（`activerecord/lib/active_record/connection_adapters/abstract/schema_creation.rb:116`） |
| `opclass:` | 每个列的操作符类 |
| `nulls_not_distinct: true` | `NULLS NOT DISTINCT`，PG 15+（`activerecord/lib/active_record/connection_adapters/abstract/schema_creation.rb:119`） |
| 表达式索引 | 传字符串/Arel，Rails 原样拼进 `(...)` |

`CONCURRENTLY` 不能跑在事务里，所以 migration 必须 `disable_ddl_transaction!`
（`activerecord/lib/active_record/migration.rb:735-737`）。这也是 Rails 迁移最常见的生产事故之一：
忘了这一行，`CREATE INDEX CONCURRENTLY` 直接报 `CREATE INDEX CONCURRENTLY cannot run inside a transaction block`。

`nulls_not_distinct` 是 15+ 才有；更老的库只能用唯一表达式索引
`CREATE UNIQUE INDEX ... ON t (COALESCE(col, ''))` 之类的写法。Rails 的
`supports_nulls_not_distinct?` 会让 schema dumper 在旧库上不输出这个选项
（`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:283-285`）。

### 4.4 约束

外键支持 `validate: false` 和 `deferrable`：

```ruby
add_foreign_key :orders, :customers, validate: false
validate_foreign_key :orders, :customers

add_foreign_key :orders, :customers, deferrable: :deferred
```

- `validate: false` 生成 `NOT VALID`，之后 `validate_foreign_key` 生成 `VALIDATE CONSTRAINT`
  （`activerecord/lib/active_record/connection_adapters/postgresql/schema_creation.rb:18-35`）。这是大表加约束不锁表的唯一正路：先加 `NOT VALID`（只拿
  `SHARE ROW EXCLUSIVE` 很短时间），再验证（`SHARE UPDATE EXCLUSIVE`，不挡读写）。
- `deferrable: :deferred` 生成 `DEFERRABLE INITIALLY DEFERRED`（`activerecord/lib/active_record/connection_adapters/postgresql/schema_creation.rb:24-28`）；
  事务内可以用适配器的 `set_constraints(:deferred)` 发 `SET CONSTRAINTS ... DEFERRED`
  （`activerecord/lib/active_record/connection_adapters/postgresql/database_statements.rb:110-124`）。Rails 不在业务代码里自动用它，
  这是留给“循环外键/批量搬迁”这类场景的 API。

check constraint 同理：`add_check_constraint(..., validate: false)` + `validate_check_constraint`
（`activerecord/lib/active_record/connection_adapters/postgresql/schema_creation.rb:30-36`、`activerecord/lib/active_record/connection_adapters/postgresql/schema_statements.rb:930-975`）。
唯一约束支持 `using_index:`（把已有唯一索引挂成约束，避免二次建索引）和 `nulls_not_distinct:`
（`activerecord/lib/active_record/connection_adapters/postgresql/schema_creation.rb:50-69`）。

排他约束是 PostgreSQL 独有的：

```ruby
add_exclusion_constraint :bookings,
  "room_id WITH =, period WITH &&",
  using: :gist,
  name: "bookings_no_overlap"
```

生成 `EXCLUDE USING gist (room_id WITH =, period WITH &&)`（`activerecord/lib/active_record/connection_adapters/postgresql/schema_statements.rb:782-790`、
`activerecord/lib/active_record/connection_adapters/postgresql/schema_creation.rb:38-48`）。它解决的是“同一房间时间段不重叠”这类约束，
唯一索引做不到；代价是必须装 `btree_gist`（如果混用等值列）并接受 GiST 索引的写放大。

### 4.5 改列、生成列、分区

`change_column` 在 PG 上通常需要 `USING`，Rails 提供两个入口：

```ruby
change_column :users, :age, :integer, using: "age::integer"
change_column :users, :price, :decimal, cast_as: :decimal
```

前者原样拼 `USING age::integer`，后者生成 `USING CAST(price AS decimal)`
（`activerecord/lib/active_record/connection_adapters/postgresql/schema_creation.rb:79-99`）。没有 `USING` 时 PG 只能做隐式转换，失败就报错；
Rails 不会替你猜。

生成列（12+ STORED，18+ VIRTUAL）：

```ruby
t.virtual :full_name, type: :string, as: "first_name || ' ' || last_name", stored: true
```

`add_column_options!` 生成 `GENERATED ALWAYS AS (...) STORED`；PG 18 之前 `stored: false` 会直接抛错
（`activerecord/lib/active_record/connection_adapters/postgresql/schema_creation.rb:124-143`、`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:275-277`）。
`t.virtual` 在 migration 里能建，但 Rails 不会替你维护依赖列的重写成本。

分区表 Rails 只做“反射”，不做“管理”：`table_options` 会读 `pg_get_partkeydef`，把
`PARTITION BY ...` 放进 `schema.rb` 的 `options:`；`INHERITS` 也会被读出来
（`activerecord/lib/active_record/connection_adapters/postgresql/schema_statements.rb:163-180`）。但 `create_table` 没有 `partition_by:` DSL，
分区子表、`ATTACH PARTITION`、按时间滚动都得自己写 SQL。Rails 8.1 支持 `supports_native_partitioning?`
（10+），但那只影响 dump/反射，不影响 migration 生成。

## 五、DML：`RETURNING` 与 `ON CONFLICT` 是两条主干

### 5.1 `INSERT ... RETURNING`

PostgreSQL 适配器声明 `supports_insert_returning?` 为真（`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:264-267`），
`exec_insert` 在 `use_insert_returning?` 为真时直接把 `RETURNING` 交给底层
（`activerecord/lib/active_record/connection_adapters/postgresql/database_statements.rb:45-62`）。这是 `create` 能拿到自增主键、`insert_all` 能返回
生成列的基础。没有 `RETURNING` 的数据库（老 MySQL）才需要 `last_insert_id` 的补救路径。

### 5.2 `insert_all` / `upsert_all`

`insert_all` 默认 `on_duplicate: :skip`，`upsert_all` 默认 `:update`
（`activerecord/lib/active_record/relation.rb:743-745`、`activerecord/lib/active_record/relation.rb:932-934`）。两者都先解析 `unique_by`：

```ruby
# activerecord/lib/active_record/insert_all.rb:149-166
name_or_columns = unique_by || model.primary_key
match = Array(name_or_columns).map(&:to_s)
if index = unique_indexes.find { |i| match.include?(i.name) || Array(i.columns).sort == sorted_match }
  index
elsif match == primary_keys
  ...
else
  raise ArgumentError, "No unique index found for #{name_or_columns}"
end
```

这段是理解 `ON CONFLICT` 的关键：**Rails 不是把 `unique_by` 直接拼进 SQL，而是先在 schema cache 里
找匹配的唯一索引**。找不到就报错，不会生成一个 PostgreSQL 会拒绝的 `ON CONFLICT (col)`。
找到后 `build_insert_sql` 生成：

```sql
INSERT INTO ... VALUES ...
ON CONFLICT (col) DO NOTHING
RETURNING id;
```

或 `DO UPDATE SET col = excluded.col`（`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:665-682`）。
`supports_insert_conflict_target?` 是 9.5+ 的能力位；更老的库 `unique_by` 直接 `ArgumentError`
（`activerecord/lib/active_record/insert_all.rb:178-188`）。

几个容易踩的点：
- `unique_by` 可以传索引名，也可以传列数组；列数组必须和某个唯一索引的列**排序后**一致。
- `returning:` 默认返回主键；`returning: false` 可以省掉 `RETURNING`，大批量插入时能省一点。
- `on_duplicate: Arel.sql("...")` 可以写自定义 `DO UPDATE`，但 `update_only` 不能和它同时用。
- `insert_all` 不触发回调/验证；`created_at`/`updated_at` 默认也不填，除非 `record_timestamps: true`。

### 5.3 `delete_all` 的 `LIMIT`

PostgreSQL 不支持 `DELETE ... LIMIT`，但 ActiveRecord 的 `delete_all` 带 `limit` 时会编译成子查询：

```sql
DELETE FROM t WHERE id IN (SELECT id FROM t LIMIT 500);
```

这靠的是 `Arel::Visitors::ToSql#prepare_delete_statement`（`activerecord/lib/arel/visitors/to_sql.rb:930-944`）。
所以 `clear_finished_in_batches` 这类批删在 PG 上是合法的；但要注意子查询没有 `ORDER BY` 时，
“删哪 500 行”由计划决定，不是按时间顺序。

### 5.4 `EXPLAIN` 与 prepared statement

`supports_explain?` 为真，`explain` 走 `EXPLAIN` / `EXPLAIN (ANALYZE, BUFFERS)`
（`activerecord/lib/active_record/connection_adapters/postgresql/database_statements.rb:7-12`、`activerecord/lib/active_record/connection_adapters/postgresql/database_statements.rb:96-108`），`ExplainPrettyPrinter` 把结果排成 psql 的样子
（`activerecord/lib/active_record/connection_adapters/postgresql/explain_pretty_printer.rb:20-39`）。`ActiveRecord::Relation#explain` 在生产里比
`to_sql` 更有用：它能看到实际走的是哪个索引。

prepared statement 的实现是 `conn.prepare` + statement pool，缓存 key 是
`"#{schema_search_path}-#{sql}"`（`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:935-955`）。PG 17 + pg 1.6 之后
`supports_close_prepared?` 为真，可以主动 `CLOSE`（`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:291-299`）。
用 PgBouncer 的 transaction pooling 时，通常要 `prepared_statements: false`，否则连接被复用后
statement 名会串；这不是 Rails 的 bug，是会话级 prepared statement 与连接池语义的冲突。

## 六、事务与锁：Rails 用到的四种边界

### 6.1 隔离级别

PostgreSQL 适配器支持 `READ UNCOMMITTED` / `READ COMMITTED` / `REPEATABLE READ` / `SERIALIZABLE`
（`activerecord/lib/active_record/connection_adapters/abstract/database_statements.rb:440-448`），
`begin_isolated_db_transaction` 生成 `BEGIN ISOLATION LEVEL ...`
（`activerecord/lib/active_record/connection_adapters/postgresql/database_statements.rb:68-71`）。Rails 默认不设隔离级别，用 PostgreSQL 的
`READ COMMITTED`；需要 `SERIALIZABLE` 时得显式 `transaction(isolation: :serializable)`，
并准备处理 `40001` 序列化失败的重试。

### 6.2 savepoint 与 `ROLLBACK AND CHAIN`

`supports_savepoints?` 为真（`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:256-258`），嵌套 `transaction(requires_new: true)`
会建 savepoint。`supports_restart_db_transaction?` 是 12+，对应 `ROLLBACK AND CHAIN`
（`activerecord/lib/active_record/connection_adapters/postgresql/database_statements.rb:83-89`、`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:260-262`）。
`ROLLBACK AND CHAIN` 在处理“事务内恢复后继续”时比重新 `BEGIN` 便宜，但 Rails 只在你显式调用
restart 时用，不会自动把失败事务“重启”。

### 6.3 DDL 事务与迁移锁

PostgreSQL 支持事务性 DDL（`supports_ddl_transactions?`，`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:431-433`），
所以 Rails migration 默认把整个 migration 包在事务里；`disable_ddl_transaction!` 是给
`CONCURRENTLY` 这类不能在事务里跑的语句开的例外（`activerecord/lib/active_record/migration.rb:735-737`、`activerecord/lib/active_record/migration.rb:1602-1604`）。

迁移互斥用的是会话级 advisory lock：

```ruby
# activerecord/lib/active_record/migration.rb:1606-1629（节选）
lock_id = generate_migrator_advisory_lock_id
got_lock = connection.get_advisory_lock(lock_id)
raise ConcurrentMigrationError unless got_lock
...
MIGRATOR_SALT = 2053462845
def generate_migrator_advisory_lock_id
  db_name_hash = Zlib.crc32(connection.current_database)
  MIGRATOR_SALT * db_name_hash
end
```

`get_advisory_lock` 调 `pg_try_advisory_lock`，`release_advisory_lock` 调 `pg_advisory_unlock`
（`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:474-486`）。锁 id 是 64 位有符号整数；Rails 用数据库名 CRC32 乘 salt，
保证同一个库的 migrator 互斥，不同库不互相干扰。`advisory_locks: false` 可以关掉
（`activerecord/lib/active_record/connection_adapters/abstract_adapter.rb:174-176`、`activerecord/lib/active_record/connection_adapters/abstract_adapter.rb:652-654`），但多机部署下不建议。

### 6.4 超时也是“锁”的一部分

`statement_timeout`、`lock_timeout`、`idle_in_transaction_session_timeout` 不是 Rails 的默认值，
而是通过 `variables` 设置的会话参数（见第二节）。这比在应用层做 `Timeout.timeout` 正确：
PG 会在服务端取消语句/事务，连接不会带着半开的事务回到池里。
迁移时尤其要设 `lock_timeout`：`ALTER TABLE` 拿不到锁就快速失败，而不是把整张表的读写拖住。

## 七、Action Cable：核心组件里唯一真用 `LISTEN/NOTIFY` 的地方

Action Cable 的 PostgreSQL 订阅适配器是 Rails 里最直接的 `LISTEN/NOTIFY` 用法：

```ruby
# actioncable/lib/action_cable/subscription_adapter/postgresql.rb:19-23
def broadcast(channel, payload)
  with_broadcast_connection do |pg_conn|
    pg_conn.exec("NOTIFY #{pg_conn.escape_identifier(channel_identifier(channel))}, '#{pg_conn.escape_string(payload)}'")
  end
end
```

订阅端用一个**专用的原生 PG 连接**（不是从 ActiveRecord 池里借的），在一个线程里跑
`LISTEN` / `UNLISTEN` 队列，并用 `wait_for_notify(1)` 阻塞收消息
（`actioncable/lib/action_cable/subscription_adapter/postgresql.rb:37-57`、`actioncable/lib/action_cable/subscription_adapter/postgresql.rb:88-112`）。几个关键细节：

- channel 名超过 63 个字符会被 SHA1（PostgreSQL 标识符上限是 63 字节），所以订阅和广播必须用同一个
  `channel_identifier`（`actioncable/lib/action_cable/subscription_adapter/postgresql.rb:60-62`）。
- `NOTIFY` 默认在事务提交时投递；没有监听者时消息直接丢弃，不持久化。
- 每个进程一条 listener 连接，所有 channel 复用；连接断开后要重新 `LISTEN` 所有 channel。
- payload 有 8000 字节上限；大对象不要走 Action Cable。

这也是 Solid Queue 与 Action Cable 的分界：**Solid Queue 1.2.1 不用 LISTEN/NOTIFY**，
新作业靠 0.1s 轮询可见；Solid Cable 也不用通知，它把消息写表后按 `polling_interval` 轮询。
只有 Action Cable 的 `postgresql` adapter 是“数据库即 pub/sub”。

## 八、Solid Queue：把同一套能力用在队列上

Solid Queue 是这些 PG 特性的另一个组合，细节见本专栏第 1 篇
[Solid Queue 与 PostgreSQL](/posts/solid-queue-postgres/)。这里只做能力对照：

| 问题 | 用到的 PG 特性 | 代码位置 |
| --- | --- | --- |
| 多 worker 认领不重复 | `FOR UPDATE SKIP LOCKED` | `ready_execution.rb`（第 1 篇有完整行号） |
| 认领与完成原子化 | 事务 + 行锁 | `claimed_execution.rb`（第 1 篇） |
| 并发名额 | 唯一索引 + `ON CONFLICT DO NOTHING` + 原子 `UPDATE` | `semaphore.rb`（第 1 篇） |
| 周期任务去重 | `UNIQUE (task_key, run_at)` + `ON CONFLICT` | `recurring_execution.rb`（第 1 篇） |
| 进程存活 | `last_heartbeat_at` + 行锁 | `process.rb`（第 1 篇） |
| 清理 | `DELETE ... WHERE id IN (SELECT ... LIMIT)` + FK cascade | `job/clearable.rb`（第 1 篇） |

它没有用 advisory lock、LISTEN/NOTIFY、分区或触发器。这不是“不会用”，而是设计上选择了
**轮询 + 行锁 + 唯一索引**这套最容易跨数据库移植的组合（SQLite/MySQL 也能跑，只是 MySQL 8+ 才有
`SKIP LOCKED`，SQLite 写串行）。

## 九、Rails 没用的那些 PostgreSQL 特性

把“适配器暴露了 API”和“Rails 核心在用”分开，能避免很多误解：

| 特性 | Rails 核心是否使用 | 说明 |
| --- | --- | --- |
| `COPY` 批量导入 | 否 | `insert_all` 是多行 `INSERT`，不是 `COPY`；大批量导入要自己用 `pg` 的 `copy_data` |
| 触发器 | 否 | 没有 `CREATE TRIGGER` DSL；审计/派生列要自己写 SQL |
| Row Level Security | 否 | 没有策略 DSL；多租户要么 schema 隔离，要么手写 `SET`/策略 |
| 逻辑复制 / publication | 否 | 没有 DSL；CDC 要外部工具 |
| 分区管理 | 只反射 | 读 `pg_get_partkeydef`，不生成 `ATTACH PARTITION` |
| 存储过程 | 否 | 可以 `execute` 调用，但没有类型/迁移支持 |
| `LISTEN/NOTIFY` | 仅 Action Cable | ActiveRecord 核心不发 `LISTEN` |
| `SERIALIZABLE` 默认 | 否 | 默认 `READ COMMITTED`，需要显式开启 |
| pgvector 距离查询 | 否 | 只有 `vector` 类型位，`<=>`/HNSW 要 gem 或 SQL |
| domain / composite 往返 | 部分 | domain 退化 base type；composite 变字符串 |

这张表也解释了为什么“Rails 8 自带 Solid Queue/Cache/Cable”不等于“Rails 变成了数据库全能选手”：
它只把**队列、缓存、广播**这三类基础设施的默认实现从 Redis 移到了数据库，
并没有把 PostgreSQL 的触发器、RLS、分区、COPY 都包进 ActiveRecord。

## 十、一份生产 checklist

把上面的结论压成可执行的检查项：

1. **连接参数**：`statement_timeout`、`lock_timeout`、`idle_in_transaction_session_timeout` 写进
   `database.yml` 的 `variables`；不要在应用层用 `Timeout.timeout` 包 SQL。
2. **迁移**：大表加索引一律 `algorithm: :concurrently` + `disable_ddl_transaction!`；加 FK/CHECK 先
   `validate: false`，再 `validate_*`；`NOT NULL` 先加 `CHECK ... NOT VALID` 再 `SET NOT NULL`。
3. **枚举**：`ALTER TYPE ... ADD VALUE` 与“使用新值”拆成两个 migration；删值只能重建类型。
4. **唯一约束**：PG 15+ 用 `nulls_not_distinct: true` 表达“NULL 也算重复”；更老的库用唯一表达式索引。
5. **upsert**：`unique_by` 必须命中真实唯一索引；没有索引时 Rails 直接报错，不会静默全表冲突。
6. **prepared statement**：PgBouncer transaction pooling 下设 `prepared_statements: false`；
   多 schema 应用注意 `search_path` 会进 statement cache key。
7. **advisory lock**：多机迁移不要关 `advisory_locks`；迁移失败先看是不是 `ConcurrentMigrationError`。
8. **膨胀**：高 churn 表（队列的 ready/claimed、Solid Cache 的 entries）看 autovacuum、dead tuple、
   索引 bloat；长事务会挡住 vacuum，先设 `idle_in_transaction_session_timeout`。
9. **LISTEN/NOTIFY**：只在 Action Cable 这种“允许丢消息”的广播里用；要可靠投递就用表 + 轮询或 broker。
10. **pgvector**：Rails 只给类型位，不提供距离查询；用 `neighbor` 或原生 SQL，别指望
    `t.vector` 自动变成 `nearest_neighbors`。

PostgreSQL 对 Rails 的意义，最终可以压成一句话：**它既是存储，也是协调层**。
Active Record 把类型、DDL、DML、锁、通知分别接在不同的层；Solid Queue 把行锁当消费者协议；
Action Cable 把 `NOTIFY` 当广播总线。读 Rails 的 PG 适配器，实际上是在读“Rails 如何把数据库
当成一台可编程的协调机器”——这比记住多少个 `supports_*` 方法更有用。

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（Rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb` | L54、L134-L181、L188-L300、L204-L206、L256-L258、L260-L262、L264-L267、L268-L274、L275-L277、L283-L285、L291-L299、L301-L303、L431-L433、L474-L486、L488-L499、L501-L506、L508-L531、L533-L554、L556-L634、L665-L682、L684-L689、L691-L759、L888-L910、L935-L955、L977-L1020、L998-L1012、L1189-L1207、L1207 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb#L54) |
| `activerecord/lib/active_record/insert_all.rb` | L149-L188、L178-L188 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/insert_all.rb#L149-L188) |
| `activerecord/lib/active_record/migration.rb` | L735-L737、L1602-L1604、L1606-L1629 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/migration.rb#L735-L737) |
| `actioncable/lib/action_cable/subscription_adapter/postgresql.rb` | L19-L23、L37-L57、L60-L62、L88-L112 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/subscription_adapter/postgresql.rb#L19-L23) |
| `activerecord/lib/active_record/connection_adapters/postgresql/schema_statements.rb` | L23-L56、L163-L180、L273-L321、L782-L790、L930-L975 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/postgresql/schema_statements.rb#L23-L56) |
| `activerecord/lib/active_record/connection_adapters/postgresql/oid/type_map_initializer.rb` | L19-L33、L81-L87 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/postgresql/oid/type_map_initializer.rb#L19-L33) |
| `activerecord/lib/active_record/connection_adapters/postgresql/schema_dumper.rb` | L25-L34、L36-L48、L50-L59 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/postgresql/schema_dumper.rb#L25-L34) |
| `activerecord/lib/active_record/connection_adapters/postgresql/oid/vector.rb` | L21-L23 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/postgresql/oid/vector.rb#L21-L23) |
| `activerecord/lib/active_record/connection_adapters/postgresql/oid/hstore.rb` | L18-L60 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/postgresql/oid/hstore.rb#L18-L60) |
| `activerecord/lib/active_record/connection_adapters/postgresql/oid/array.rb` | L16-L50 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/postgresql/oid/array.rb#L16-L50) |
| `activerecord/lib/active_record/connection_adapters/abstract/schema_statements.rb` | L1537-L1541 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract/schema_statements.rb#L1537-L1541) |
| `activerecord/lib/active_record/connection_adapters/abstract/schema_creation.rb` | L116、L119、L120 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract/schema_creation.rb#L116) |
| `activerecord/lib/active_record/connection_adapters/postgresql/schema_creation.rb` | L18-L35、L24-L28、L30-L36、L38-L48、L50-L69、L79-L99、L124-L143 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/postgresql/schema_creation.rb#L18-L35) |
| `activerecord/lib/active_record/connection_adapters/postgresql/database_statements.rb` | L7-L12、L45-L62、L68-L71、L83-L89、L96-L108、L110-L124 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/postgresql/database_statements.rb#L7-L12) |
| `activerecord/lib/active_record/relation.rb` | L743-L745、L932-L934 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/relation.rb#L743-L745) |
| `activerecord/lib/arel/visitors/to_sql.rb` | L930-L944 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/arel/visitors/to_sql.rb#L930-L944) |
| `activerecord/lib/active_record/connection_adapters/postgresql/explain_pretty_printer.rb` | L20-L39 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/postgresql/explain_pretty_printer.rb#L20-L39) |
| `activerecord/lib/active_record/connection_adapters/abstract/database_statements.rb` | L440-L448 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract/database_statements.rb#L440-L448) |
| `activerecord/lib/active_record/connection_adapters/abstract_adapter.rb` | L174-L176、L652-L654 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract_adapter.rb#L174-L176) |

<!-- source-index:end -->
