---
title: Active Record 源码研究
icon: fas fa-database
blurb: 八章把 Active Record 拆到零件级：模块拼装、连接池租借、Relation 与 Arel、事务与回调、关联与预加载、类型与脏检查、迁移、缓存与锁。每章都对着 8.1.3 的行号讲，并配可复现脚本。
order: 9
group: rails
---

Active Record 在 8.1.3 里是 `activerecord/lib` 下 397 个 `.rb`、约 6.8 万行，而且它的边界一直有争议：
有人把 `Base` 那 600 行模块清单当作"Active Record"，有人只认 `Relation` 与 Arel。两种看法都不完整——
真正让它跑起来的是一条**从类到连接、从关系到 SQL、从行到属性**的单向链，链上每一段都能单独拎出来读。

读它的正确顺序是**先属性、再持久化，最后才是关联与事务**。属性层（`AttributeSet` / `Type` / 脏检查）
决定了"一个模型对象里到底存着什么"；持久化层（`save` → `create_or_update` → `_update_record`）只做一件事：
把属性按列名翻译成 SQL。等这两层清楚了，`has_many :through` 的 scope 拼装、`after_commit` 的触发时机、
`includes` 到底发一条还是两条 SQL，才不是背下来的结论，而是能推导出来的结果。反过来先读关联，
很容易陷进 `JoinDependency` 的别名表里出不来。

每一章都对着 `activerecord-8.1.3` 的具体行号讲，并配一个**只依赖 sqlite3 的可复现脚本**：
脚本用 `ActiveSupport::Notifications.subscribe("sql.active_record")` 抓真实 SQL 与 payload，
用 `ActiveRecord::Base.connection_pool.stat` 看连接池、用 `to_sql` 看未执行的 AST。
行号会漂，脚本的输出不会——所以每篇的写法都是"先给脚本输出，再指到行"。

对照版本：**activerecord 8.1.3**（本机 `/home/sky/.rbenv/versions/3.3.8/lib/ruby/gems/3.3.0/gems/activerecord-8.1.3`，
Ruby 3.3.8）。文中所有 `path:line` 都按该版本用 `sed -n` 逐行核对过，路径前缀省略版本号：
`activerecord/lib/...` 实际对应 `activerecord-8.1.3/lib/...`。8.1 相对 7.x 有几处硬改动会反复出现——
`lease_connection` 取代 `connection`、`with_connection` 的 `prevent_permanent_checkout:`、`permanent_lease?` 告警，
遇到时会在对应章节单独标注。

## 先读这篇（前置）

- [从 Ruby 到 Rails 中间的五层桥](/posts/ruby-to-rails-gap/) —— Rack 协议、Zeitwerk 自动加载、
  ActiveSupport 扩展、ActiveRecord 抽象，以及它们在启动链路里的位置。**读源码之前先有这层地图**，
  否则 `Relation`/Arel 里"常量从哪来、`self` 是谁"会一直糊着。

## 分章

1. [Active Record 一条 SQL 的完整往返：从 where 到 @attributes](/posts/activerecord-sql-round-trip/) —— 六步时序、`sql.active_record` payload、QueryCache、LazyAttributeSet（本篇已发布）
   - `activerecord/lib/active_record/relation/query_methods.rb:1033` — `where(*args)`，hash 在这里被交给 `PredicateBuilder`
   - `activerecord/lib/active_record/relation/query_methods.rb:1750` — `build_arel(aliases)`，`where_clause.ast` 交给 `Arel::SelectManager`
   - `activerecord/lib/active_record/connection_adapters/abstract_adapter.rb:1206` — `log` 里 `instrument("sql.active_record", ...)` 的 payload 字段表
   - `activerecord/lib/active_record/connection_adapters/abstract/query_cache.rb:263` — `select_all` 先看缓存，命中就不进数据库

2. 连接池：借一条连接的四种结局 —— `lease_connection` 是"拿到就粘住"（`lease.connection ||= checkout` 之后 `sticky = true`），
   `with_connection` 是"用完就还"（已有 lease 就复用且不归还，没有才 checkout 并在 `ensure` 里按 `sticky` 决定是否 release）；
   `checkout` 在没有 `@pinned_connection` 时只是一层 `checkout_and_verify(acquire_connection)`，真正排队发生在 `acquire_connection`：
   先 `@available.poll`，再试着后台新建，失败就 `reap` 一遍死线程的连接后重试，最后还是拿不到才 `poll(checkout_timeout)`
   抛 `ConnectionTimeoutError`。`Reaper` 每个 pool 一个实例，但线程与 pool 列表是类级共享的：按 `reaping_frequency` 一个线程、
   弱引用持有所有 pool，负责回收死线程的租约、按 `idle_timeout`/`max_age`/`keepalive` 维护空闲连接。8.x 的坑在 `ActiveRecord::Base.connection`：
   `permanent_lease?`（`sticky` 为 nil，即从未被 `lease_connection`/`with_connection` 碰过）为真时按
   `ActiveRecord.permanent_connection_checkout` 打 warning 或直接抛 `ActiveRecordError`。（[已发布：连接池](/posts/activerecord-connection-pool/)）
   - `activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb:355` — `lease_connection`：取 Lease、`||= checkout`、置 `sticky`
   - `activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb:450` — `with_connection`：两条分支与 `release_connection(lease) unless lease.sticky`
   - `activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb:1156` — `acquire_connection`：poll → 后台建连 → reap 重试 → poll(timeout)
   - `activerecord/lib/active_record/connection_adapters/abstract/connection_pool/reaper.rb:33` — `Reaper`：`register_pool` / 每频率一个线程 / `maintainable?`

3. Relation 与 Arel：一棵 AST 怎么被拼出来 —— `where` 本身只做分派：空参返回 `WhereChain`，其余交给 `where!` →
   `build_where_clause`，按 `String` / `Hash` 分头处理：hash 交给 `PredicateBuilder` 逐键展开成
   `Arel::Nodes::Equality`，字符串走 `Arel.sql` 或 `build_bound_sql_literal`，最后都塞进**不可变**的
   `WhereClause`（合并靠 `+` 与 `|`，覆盖靠 `merge`）；
   `build_arel` 是一次纯粹的函数式拼装：`SelectManager.new(table)` 之后依次 `build_joins`、`where`、`having`、
   `take`/`skip`、`group`、`order`、`with`、`select`，每一步都读一个 `*_values` 数组，不读数据库。
   `merge` 的语义是"右边覆盖左边"（同名属性先被 `except_predicates` 摘掉），`or` 先做结构兼容检查再把两边差集
   包成 `Arel::Nodes::Or` + `Grouping`，`none` 更简单：`where!("1=0")` 加一个 `@none` 标记，`spawn` 出去仍然是空关系。（[已发布：Relation 与 Arel](/posts/activerecord-relation-arel/)）
   - `activerecord/lib/active_record/relation/query_methods.rb:1033` — `where`：空参给 `WhereChain`、blank 直接返回 `self`、其余 `spawn.where!`
   - `activerecord/lib/active_record/relation/predicate_builder.rb:57` — `build(attribute, value, operator)`，handler 表按 value 类型选
   - `activerecord/lib/active_record/relation/where_clause.rb:36` — `WhereClause#or`：差集 + `Arel::Nodes::Grouping`
   - `activerecord/lib/active_record/relation/spawn_methods.rb:33` — `merge`：`spawn.merge!(other)`，真正干活的是 `Relation::Merger`

4. 持久化与事务：`save` 到底写了几条 SQL —— 实例 `save` 是一条 `super` 链（模块定义顺序决定谁包住谁）：
   `Transactions#save` 先把整次保存包进 `with_transaction_returning_status`，`Validations#save` 再跑
   `perform_validations`，最后才落到 `Persistence#save` 的 `create_or_update`；后者只按 `new_record?` 二选一。`_update_record` 的入参不是 `attribute_names`，
   而是 `attributes_for_update` 的结果——开了 partial updates 时只有 `changed_attribute_names_to_save`，
   所以"改一个字段发一条 UPDATE"不是优化，是默认行为。事务侧，`within_new_transaction` 是唯一入口：
   `begin_transaction` → yield → `commit_transaction`，异常则 `rollback_transaction` + `after_failure_actions`；
   嵌套事务是 `SavepointTransaction`，而且**懒**——直到 `materialize!` 才真的 `create_savepoint`。
   `after_commit` 不在 `save` 里跑，它挂在事务对象的 `commit_records` 上，由 `committed!` 调 `_run_commit_callbacks`。（[已发布：save 到底发了几条 SQL](/posts/activerecord-save-and-sql-count/)、[事务与回调](/posts/activerecord-transactions-callbacks/)）
   - `activerecord/lib/active_record/persistence.rb:390` — `Persistence#save`：只剩 `create_or_update` + `rescue RecordInvalid`（真正的分层在 `transactions.rb` / `validations.rb` 的 `save`）
   - `activerecord/lib/active_record/persistence.rb:922` — `create_or_update`：`new_record? ? _create_record : _update_record`
   - `activerecord/lib/active_record/connection_adapters/abstract/transaction.rb:643` — `within_new_transaction`：begin / yield / commit / rollback
   - `activerecord/lib/active_record/transactions.rb:400` — `committed!`：`_run_commit_callbacks`，8.x 还多一个 `_committed_already_called` 防重入

5. 关联与预加载：一条 SQL 还是 N+1 —— 关联的一切都从 `Reflection` 开始：`has_many :comments` 只是往
   `model.reflections` 里放一个 `HasManyReflection`，它记下 `name`/`scope`/`options`/`active_record`，不查库也不建方法
   （方法生成在 `GeneratedAssociationMethods` 里）。`CollectionAssociation#load_target` 是"第一次访问才查"的那道门。
   预加载有两条互斥的路：`preload_associations` 把 `preload_values` 加上（非 eager 时的）`includes_values`，
   交给 `Preloader` 每个关联发一条 `IN (...)` 再在内存里 `associate_records_to_owner`；一旦 `eager_loading?` 为真
   （显式 `eager_load`，或 `includes` 与 `references`/`joins` 撞上），改走 `apply_join_dependency`，
   一条带 JOIN 的 SQL 查完，靠列别名区分同名列。（[已发布：关联与预加载](/posts/activerecord-associations-preloading/)）
   - `activerecord/lib/active_record/reflection.rb:388` — `AssociationReflection#initialize`：元数据在这里落地
   - `activerecord/lib/active_record/associations/collection_association.rb:272` — `load_target`：`loaded?` 与 `find_target` 的分界
   - `activerecord/lib/active_record/relation.rb:1341` — `preload_associations`：`preload_values + includes_values unless eager_loading?`
   - `activerecord/lib/active_record/associations/preloader/association.rb:135` — `Preloader::Association#run`：分组、查、回填 owner

6. 属性、类型与脏检查：值在哪一层被改了类型 —— `attribute_types` 不是一个从数据库读出来的表，它是
   `define_attribute` 一行行写进去的（`attribute_types[name] = cast_type`），schema 只在 `_default_attributes`
   第一次被调用时把 `columns_hash` 翻成 `ActiveModel::Attribute`。adapter 的"覆盖"发生在建类型表那一步：
   `initialize_type_map` 用正则注册 `%r(int)i => Type::Integer` 这类默认项，sqlite3/mysql 适配器再补自己的；
   所以同名类型在不同数据库上可以是不同的 `Type` 实例。`serialize`/`enum` 都不改列，只是在类型外面再包一层。
   脏检查的真相在 `mutations_from_database`：它记的是"当前值 vs 数据库值"的 `AttributeMutationTracker`，
   `changed?` 是两个值的比较，保存后由 `_update_record` 里的 `changes_applied` 把原值改写掉。（[已发布：属性、类型与脏检查](/posts/activerecord-attribute-types/)）
   - `activerecord/lib/active_record/attributes.rb:249` — `define_attribute` 里 `attribute_types[name] = cast_type`
   - `activerecord/lib/active_record/connection_adapters/abstract_adapter.rb:957` — `initialize_type_map`：默认类型表（sqlite3 在 `activerecord/lib/active_record/connection_adapters/sqlite3_adapter.rb:527` 追加）
   - `activerecord/lib/active_record/attribute_methods/serialization.rb:193` — `serialize`：只包 coder 与 type，不改 schema
   - `activerecord/lib/active_record/attribute_methods/dirty.rb:139` — `will_save_change_to_attribute?` → `mutations_from_database.changed?`

7. 迁移与 schema：版本号怎么变成一张表 —— `Migration` 子类只提供一个 `change`/`up`/`down`；`exec_migration` 按方向选
   `change` 还是 `revert { change }` 并计时，真正的**事务**是上层 `Migrator#execute_migration_in_transaction`
   用 `ddl_transaction` 包的（`disable_ddl_transaction!` 关掉的就是这一层）。`Migrator` 负责读 `schema_migrations`、
   算出 `runnable` 集合、按方向逐个 `migrate`，跑之前先抢一把 advisory lock。schema 落盘有两个出口：`SchemaDumper` 把内存里的
   `TableDefinition` 重新打印成 `create_table` 语句（`header`/`tables`/`trailer` 都是纯字符串拼接），
   或者 adapter 的 `structure_dump` 直接调 `pg_dump`/`sqlite3 .schema`。选哪个写进 database.yml 的 `schema_format`：
   `:ruby` 得到 `schema.rb`（可比对、可 review、丢失部分数据库特性），`:sql` 得到 `structure.sql`
   （完整但 diff 噪声大），`schema_dump_path` 就是把 `format` 翻成文件名的那个函数。（[已发布：迁移与 schema](/posts/activerecord-migrations-schema/)）
   - `activerecord/lib/active_record/migration.rb:570` — `class Migration`：`method_missing` 委托给 connection，所以 `create_table` 能直接调
   - `activerecord/lib/active_record/migration.rb:1453` — `Migrator#run`：advisory lock 包住 `run_without_lock`
   - `activerecord/lib/active_record/schema_dumper.rb:60` — `dump(stream)`：header → schemas → extensions → types → tables → trailer
   - `activerecord/lib/active_record/tasks/database_tasks.rb:471` — `schema_dump_path`：`schema_format` → `schema.rb` / `structure.sql`（`activerecord/lib/active_record/database_configurations/hash_config.rb:199`）

8. 缓存与锁：省掉的查询和加上的 WHERE —— `QueryCache` 包在 `select_all` 外面，key 是 `sql` 或 `[sql, binds]`，
   命中时**照样打 `sql.active_record` 事件**（payload 里带 `cached: true`），所以"看日志数 SQL"必须过滤这个字段；
   `StatementCache` 缓存的是"被 dup 的 Relation"，省的是 `build_arel` 而不是网络往返；`CounterCache` 把
   `comments_count` 的维护压成一条 `UPDATE ... COALESCE(count, 0) + 1`，绕开回调与乐观锁；
   乐观锁在 UPDATE 的 WHERE 里加 `lock_version = ?` 并在 0 行受影响时抛 `StaleObjectError`，悲观锁则是
   `lock!` 重新 `SELECT ... FOR UPDATE`；`Encryption` 又回到类型层——`EncryptedAttributeType#serialize`
   在把值交给列类型之前先过一遍 `Encryptor`，所以密文在 SQL 参数里就已经是密文。（[已发布：QueryCache 与锁](/posts/activerecord-query-cache-locks/)）
   - `activerecord/lib/active_record/connection_adapters/abstract/query_cache.rb:263` — `select_all`：`query_cache_enabled && !arel.locked` 才走缓存
   - `activerecord/lib/active_record/statement_cache.rb:30` — `class StatementCache`：`create` 存 Relation、`execute` 时 dup
   - `activerecord/lib/active_record/locking/optimistic.rb:59` — `locking_enabled?`（`lock_version` 条件的开关）
   - `activerecord/lib/active_record/locking/pessimistic.rb:69` — `lock!(lock = true)`：未保存的改动直接拒绝

## 阅读顺序

**1 是唯一的入口**，它把"一行查询"的六步和所有后续章节的钩子都摆出来了；不读它，后面每一篇都会缺一个上下文。
**2 紧接着读**：连接是 3-8 章所有实验的前提，`lease_connection` 与 `with_connection` 的区别不搞清楚，
后面写脚本时会出现"事务没生效""连接没还"这类假 bug。**3 是 4 与 5 的共同底座**：
`where`/`merge`/`or` 的 AST 语义既是 UPDATE 的条件来源，也是关联 scope 的拼装方式。

**4 与 5 可以互换顺序，但不要跳读**：4 讲的是"一条记录怎么落库"，5 讲的是"一批记录怎么被查出来"，
两者在 `_update_record` 与 `preload_associations` 处交汇。**6 建议放在 4 之后**：
`_update_record` 只写 `changed_attribute_names_to_save`，不先懂 `mutations_from_database` 会以为这是 bug。
**7 相对独立**，急着改 schema 可以先读，但它依赖 2 的连接池（`with_connection` 包着 dumper）。
**8 最后读**：缓存与锁都是"在已经理解的前四层上贴的一层纸"，`QueryCache` 要在 `select_all` 之后看，
乐观锁要在 `_update_record` 之后看，顺序反了只会记住两个名词。

一条自检脚本，读完 2 之后就该跑得动，输出应该和你在 1 里看到的六步对得上
（`QueryCache` 默认只在请求内由中间件打开，裸脚本必须自己 `enable_query_cache!`，否则永远看不到 `CACHE`）：

```ruby
require "active_record"
ActiveRecord::Base.establish_connection(adapter: "sqlite3", database: ":memory:")
ActiveRecord::Schema.verbose = false
ActiveRecord::Schema.define { create_table(:users) { |t| t.string :name } }
class User < ActiveRecord::Base; end

ActiveSupport::Notifications.subscribe("sql.active_record") do |*, payload|
  next if %w[SCHEMA TRANSACTION].include?(payload[:name])
  puts "#{payload[:cached] ? "CACHE" : "SQL  "} #{payload[:sql]}  binds=#{payload[:binds].map(&:value).inspect}"
end

ActiveRecord::Base.connection_pool.enable_query_cache!
User.where(name: "sky").first
User.where(name: "sky").first          # 第二次应打出 CACHE
p ActiveRecord::Base.connection_pool.stat
p User.where(name: "sky").arel.class   # Arel::SelectManager，还没执行
```

排不出来，或者补了 `enable_query_cache!` 之后第二次查询仍没有 `CACHE`，说明 1-2 还没读透；
能跑出来但对不上 `binds` 里的 `LIMIT`，就回去看第 3 章的 `build_arel`。

## 关键参考

- [`rails/rails` v8.1.3 的 `activerecord/`](https://github.com/rails/rails/tree/v8.1.3/activerecord)：全部真相，`lib/active_record/` 下 397 个文件
- [Active Record 基础](https://guides.rubyonrails.org/active_record_basics.html) 与
  [查询接口](https://guides.rubyonrails.org/active_record_querying.html)：先知道官方承诺了什么，再读源码看实际怎么做
- [Arel](https://github.com/rails/arel)：已并入 rails/rails，但历史仓库仍是理解 AST 设计的好材料
- 本站的[引用约定](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/AGENTS.md)：为什么每篇都钉版本 + 给 permalink

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（Rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `activerecord/lib/active_record/relation/query_methods.rb` | L1033、L1750 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/relation/query_methods.rb#L1033) |
| `activerecord/lib/active_record/connection_adapters/abstract_adapter.rb` | L957、L1206 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract_adapter.rb#L957) |
| `activerecord/lib/active_record/connection_adapters/abstract/query_cache.rb` | L263 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract/query_cache.rb#L263) |
| `activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb` | L355、L450、L1156 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb#L355) |
| `activerecord/lib/active_record/connection_adapters/abstract/connection_pool/reaper.rb` | L33 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract/connection_pool/reaper.rb#L33) |
| `activerecord/lib/active_record/relation/predicate_builder.rb` | L57 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/relation/predicate_builder.rb#L57) |
| `activerecord/lib/active_record/relation/where_clause.rb` | L36 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/relation/where_clause.rb#L36) |
| `activerecord/lib/active_record/relation/spawn_methods.rb` | L33 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/relation/spawn_methods.rb#L33) |
| `activerecord/lib/active_record/persistence.rb` | L390、L922 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/persistence.rb#L390) |
| `activerecord/lib/active_record/connection_adapters/abstract/transaction.rb` | L643 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract/transaction.rb#L643) |
| `activerecord/lib/active_record/transactions.rb` | L400 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/transactions.rb#L400) |
| `activerecord/lib/active_record/reflection.rb` | L388 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/reflection.rb#L388) |
| `activerecord/lib/active_record/associations/collection_association.rb` | L272 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/associations/collection_association.rb#L272) |
| `activerecord/lib/active_record/relation.rb` | L1341 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/relation.rb#L1341) |
| `activerecord/lib/active_record/associations/preloader/association.rb` | L135 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/associations/preloader/association.rb#L135) |
| `activerecord/lib/active_record/attributes.rb` | L249 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/attributes.rb#L249) |
| `activerecord/lib/active_record/connection_adapters/sqlite3_adapter.rb` | L527 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/sqlite3_adapter.rb#L527) |
| `activerecord/lib/active_record/attribute_methods/serialization.rb` | L193 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/attribute_methods/serialization.rb#L193) |
| `activerecord/lib/active_record/attribute_methods/dirty.rb` | L139 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/attribute_methods/dirty.rb#L139) |
| `activerecord/lib/active_record/migration.rb` | L570、L1453 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/migration.rb#L570) |
| `activerecord/lib/active_record/schema_dumper.rb` | L60 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/schema_dumper.rb#L60) |
| `activerecord/lib/active_record/tasks/database_tasks.rb` | L471 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/tasks/database_tasks.rb#L471) |
| `activerecord/lib/active_record/database_configurations/hash_config.rb` | L199 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/database_configurations/hash_config.rb#L199) |
| `activerecord/lib/active_record/statement_cache.rb` | L30 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/statement_cache.rb#L30) |
| `activerecord/lib/active_record/locking/optimistic.rb` | L59 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/locking/optimistic.rb#L59) |
| `activerecord/lib/active_record/locking/pessimistic.rb` | L69 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/locking/pessimistic.rb#L69) |

<!-- source-index:end -->
