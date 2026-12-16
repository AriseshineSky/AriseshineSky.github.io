---
title: Rails 与 PostgreSQL 研究
icon: fas fa-server
blurb: 九章把 Active Record 的 PostgreSQL 适配器拆到能力位：连接参数、类型系统、DDL、DML、事务与锁、Solid Queue 的 SKIP LOCKED、Action Cable 的 LISTEN/NOTIFY，以及哪些特性 Rails 根本没包。每章对着 Rails 8.1.3 与 Solid Queue 1.2.1 的行号。
order: 9.5
group: rails
---

Rails 的 PostgreSQL 支持不是“换个 adapter”。`PostgreSQLAdapter` 在连接时读服务器版本，打开一组
`supports_*` 能力位；`insert_all`、schema dumper、migration 只问这些位，不直接问版本。于是同一份
Rails 代码在 9.5 上会退化，在 15 上会多出 `NULLS NOT DISTINCT`，在 18 上会多出 virtual generated column。
读这一层，等于同时读三件事：**Rails 把哪些 SQL 交给了数据库、哪些只暴露了 API、哪些根本没包。**

对照版本：**Rails 8.1.3**（`postgresql_adapter.rb` 1212 行，`connection_adapters/postgresql/` 下 38 个文件、
3885 行）与 **Solid Queue 1.2.1**。文中所有 `path:line` 都按这两个版本核对；文末的 permalink 分别钉在
`v8.1.3`；Solid Queue 的行号在第 1 篇的源码索引里。

## 分章

1. **适配器边界：能力位，不是版本号** —— `PostgreSQLAdapter` 继承 `AbstractAdapter`，最低支持 9.5，
   之后所有差异都收敛到 `supports_*`：identity 10、native partitioning 10、partitioned index/include 11、
   virtual column 12、`ROLLBACK AND CHAIN` 12、`NULLS NOT DISTINCT` 15、`CLOSE PREPARED` 17。
   `check_version` 直接拒绝 9.5 以下的服务器；`ON CONFLICT` 和 `SKIP LOCKED` 的能力位也从 9.5 开始。
   (`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:188-300`、
   `activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:684-689`、`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:268-274`)

2. **连接建立：Rails 替你 SET 的六件事** —— 每次建连都跑 `configure_connection`：client encoding、
   `client_min_messages`、`schema_search_path`、`standard_conforming_strings`、固定的
   `intervalstyle = iso_8601`、`variables` 里的逐条 `SET SESSION`，以及 `default_timezone: :utc` 时的
   `SET timezone TO 'UTC'`。`variables` 是 `statement_timeout`、`lock_timeout`、
   `idle_in_transaction_session_timeout`、`application_name` 的正式入口；`create_database` 还把
   encoding、locale、collation、tablespace、connection_limit 透传给 `CREATE DATABASE`。
   (`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:977-1036`、
   `activerecord/lib/active_record/connection_adapters/postgresql/schema_statements.rb:23-56`)

3. **类型系统：声明表 + `pg_type` 运行时发现** —— `NATIVE_DATABASE_TYPES` 声明了 `uuid`、`jsonb`、
   `hstore`、`tsvector`、`ltree`、`citext`、`inet/cidr/macaddr`、六种 range、几何、`interval`、`money`、
   `bit`、`oid`；数组和 range 是 `add_modifier`，enum/domain/composite 在连接后从 `pg_type`/`pg_range`
   动态注册。于是自定义 enum 不用在 Rails 里声明；domain 会退化成 base type；composite 被当成字符串；
   `vector` 只解决“未知 OID 警告”，不做距离查询。
   (`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:134-181`、`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:691-759`、
   `activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:888-910`、`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:1189-1207`、`activerecord/lib/active_record/connection_adapters/postgresql/oid/type_map_initializer.rb:19-33`)

4. **DDL：扩展、枚举、索引、约束、生成列** —— `enable_extension`/`disable_extension` 查
   `pg_available_extensions` 并 reload type map；`create_enum`/`add_enum_value`/`rename_enum_value`
   覆盖枚举生命周期；`add_index` 支持 `CONCURRENTLY`、partial、expression、`INCLUDE`、opclass、
   `NULLS NOT DISTINCT`（15+）；FK/CHECK 有 `NOT VALID` + `VALIDATE CONSTRAINT`，FK/唯一约束有
   `DEFERRABLE`，排他约束有 `EXCLUDE USING gist`。`change_column` 的 `using:`/`cast_as:` 生成
   `USING` 转换；生成列在 PG 12+ 只有 STORED，18+ 才有 VIRTUAL。分区只做反射，不生成
   `ATTACH PARTITION`。
   (`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:488-634`、
   `activerecord/lib/active_record/connection_adapters/postgresql/schema_creation.rb:18-99`、
   `activerecord/lib/active_record/connection_adapters/postgresql/schema_creation.rb:124-143`、`activerecord/lib/active_record/connection_adapters/postgresql/schema_statements.rb:163-180`)

5. **DML：`RETURNING` 与 `ON CONFLICT`** —— `exec_insert` 在 `use_insert_returning?` 为真时直接用
   `RETURNING`；`insert_all`/`upsert_all` 先在 schema cache 里找匹配的唯一索引，再生成
   `ON CONFLICT ... DO NOTHING/UPDATE ... RETURNING`。没有唯一索引时 Rails 直接 `ArgumentError`，
   不会让 PG 报一个更晚、更难懂的错。`delete_all` 带 `limit` 会编译成
   `WHERE id IN (SELECT id ... LIMIT n)`；`EXPLAIN` 和 prepared statement 各有独立实现。
   (`activerecord/lib/active_record/relation.rb:743-745`、`activerecord/lib/active_record/relation.rb:932-934`、
   `activerecord/lib/active_record/insert_all.rb:149-188`、
   `activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:665-682`、
   `activerecord/lib/arel/visitors/to_sql.rb:930-944`)

6. **事务与锁：隔离级别、savepoint、DDL 事务、迁移 advisory lock** —— PG 适配器支持四种隔离级别；
   嵌套 `requires_new: true` 建 savepoint；12+ 支持 `ROLLBACK AND CHAIN`；DDL 在事务里，
   `CONCURRENTLY` 必须 `disable_ddl_transaction!`。迁移互斥用会话级
   `pg_try_advisory_lock(crc32(current_database) * MIGRATOR_SALT)`，失败抛
   `ConcurrentMigrationError`；`advisory_locks: false` 可关，但多机部署不建议。
   (`activerecord/lib/active_record/connection_adapters/abstract/database_statements.rb:440-448`、
   `activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:256-262`、`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:431-433`、
   `activerecord/lib/active_record/migration.rb:735-737`、`activerecord/lib/active_record/migration.rb:1606-1629`)

7. **Solid Queue：把行锁当消费者协议** —— 取活是
   `ORDER BY priority, job_id LIMIT n FOR UPDATE SKIP LOCKED`，在一个事务里插 claimed、删 ready；
   并发限制是 semaphore 表的唯一索引 + 原子 `UPDATE`；周期任务用 `(task_key, run_at)` 唯一索引做幂等；
   进程存活是 `last_heartbeat_at` 租约。它不用 LISTEN/NOTIFY，也不用 advisory lock。
   完整链路见 [Solid Queue 与 PostgreSQL](/posts/solid-queue-postgres/)。

8. **Action Cable：核心组件里唯一真用 `LISTEN/NOTIFY` 的地方** —— `broadcast` 发 `NOTIFY`，
   listener 用一条专用原生 PG 连接跑 `LISTEN`/`UNLISTEN` 队列，`wait_for_notify(1)` 阻塞收消息；
   channel 名超过 63 个字符会 SHA1；`NOTIFY` 在事务提交时投递，没有监听者就丢弃。
   详见 [Rails 到底用了 PostgreSQL 的哪些特性](/posts/rails-postgres-features/) 第七节。
   (`actioncable/lib/action_cable/subscription_adapter/postgresql.rb:19-23`、`actioncable/lib/action_cable/subscription_adapter/postgresql.rb:88-112`)

9. **运维：timeout、并发建索引、膨胀、prepared statement** —— 生产 checklist 是：
   `variables` 里设三类 timeout；大表索引 `CONCURRENTLY` + `disable_ddl_transaction!`；
   加 FK/CHECK 先 `NOT VALID` 再 `VALIDATE`；枚举加值与使用拆两个 migration；
   PgBouncer transaction pooling 下设 `prepared_statements: false`；高 churn 表盯 autovacuum、dead tuple、
   索引 bloat。还有一张“Rails 没用的特性”清单：COPY、触发器、RLS、逻辑复制、分区管理、存储过程、
   pgvector 距离查询都不在 ActiveRecord 里。
   (`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:998-1012`、`activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb:283-299`)

## 阅读顺序

先读第 1、2 章：能力位和连接参数是所有后续行为的地基，尤其是 `variables` 与 `schema_search_path`
对生产的影响。第 3、4 章按“类型 → DDL”读，遇到 migration 里的 `t.jsonb`、`add_index ... algorithm:`
再回来查。第 5、6 章是 DML 与事务，和日常写业务代码最接近；第 7、8 章分别落到 Solid Queue 与
Action Cable 两个组件，前者是行锁，后者是通知。第 9 章当清单用，不要一次读完。

一个最小自检：在 `rails console` 里执行

```ruby
ActiveRecord::Base.connection.select_value("SELECT version()")
ActiveRecord::Base.connection.supports_insert_on_conflict?
ActiveRecord::Base.connection.supports_nulls_not_distinct?
```

三个返回值就能确定你面对的是哪个版本、哪些迁移 DSL 可用、哪些要退化成 SQL。

数据库瓶颈、分库分片与一线公司案例见 [Rails 单体的数据库管理 · 阅读地图](/learning/rails-database/)。

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（Rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb` | L134-L181、L188-L300、L256-L262、L268-L274、L283-L299、L431-L433、L488-L634、L665-L682、L684-L689、L691-L759、L888-L910、L977-L1036、L998-L1012、L1189-L1207 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/postgresql_adapter.rb#L134-L181) |
| `activerecord/lib/active_record/connection_adapters/postgresql/schema_statements.rb` | L23-L56、L163-L180 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/postgresql/schema_statements.rb#L23-L56) |
| `activerecord/lib/active_record/connection_adapters/postgresql/oid/type_map_initializer.rb` | L19-L33 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/postgresql/oid/type_map_initializer.rb#L19-L33) |
| `activerecord/lib/active_record/connection_adapters/postgresql/schema_creation.rb` | L18-L99、L124-L143 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/postgresql/schema_creation.rb#L18-L99) |
| `activerecord/lib/active_record/relation.rb` | L743-L745、L932-L934 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/relation.rb#L743-L745) |
| `activerecord/lib/active_record/insert_all.rb` | L149-L188 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/insert_all.rb#L149-L188) |
| `activerecord/lib/arel/visitors/to_sql.rb` | L930-L944 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/arel/visitors/to_sql.rb#L930-L944) |
| `activerecord/lib/active_record/connection_adapters/abstract/database_statements.rb` | L440-L448 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract/database_statements.rb#L440-L448) |
| `activerecord/lib/active_record/migration.rb` | L735-L737、L1606-L1629 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/migration.rb#L735-L737) |
| `actioncable/lib/action_cable/subscription_adapter/postgresql.rb` | L19-L23、L88-L112 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/subscription_adapter/postgresql.rb#L19-L23) |

<!-- source-index:end -->
