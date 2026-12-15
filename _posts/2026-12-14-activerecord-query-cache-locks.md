---
title: "QueryCache 与锁：为什么 FOR UPDATE 永远不命中缓存"
date: 2026-12-14 12:35:00 -0600
categories: [rails, internals]
tags: [rails, activerecord, query-cache, locking, transactions, performance, executor]
description: >-
  QueryCache 的开关挂在 executor 上：请求开始启用、结束清空。命中判断在 select_all，而 locked 的 arel 被直接跳过——
  所以 SELECT ... FOR UPDATE 永远读数据库。理解这两条，就能解释"同一请求里读两次只发一条 SQL"和"锁查询总是新的"。
---

> 素材：`activerecord` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 相关：[连接池](/posts/activerecord-connection-pool/)（缓存挂在连接池上）、[一个请求穿过中间件栈](/posts/rails-request-through-middleware/)（executor 的位置）。

"同一个请求里读两次，只发了一条 SQL" 和 "加了锁的查询每次都真的去数据库"——这两件事看起来矛盾，
其实是同一段代码里的两个判断：**缓存由 executor 开关控制，而 locked 的 arel 直接绕过缓存**。

## TL;DR

- 开关挂在 executor 上：`ExecutorHooks.run` 打开所有 pool 的 query cache，`complete` 关掉并清空。
- 命中判断在 `select_all`：`query_cache_enabled && !(arel.locked)` 才走缓存——**注释原话是"锁查询不该被缓存"**。
- 缓存 key 是 `sql` 或 `[sql, binds]`（有绑定参数时用后者），命中时会再发一条 `sql.active_record` 事件，payload 里 `cached: true`。
- `ActiveRecord::Base.cache { }` 临时启用、`uncached { }` 临时禁用；`uncached(dirties: true)` 默认让写操作污染所有连接的缓存。
- `reload` 会 `connection_pool.clear_query_cache`——所以 `reload` 之后不会读到旧缓存。
- 结论：`lock!` / `with_lock` 内部的 `SELECT ... FOR UPDATE` **必然**打到数据库，这正是你要的语义。

<details markdown="1">
<summary>English</summary>

The cache is toggled by the executor: `run` enables every pool, `complete` disables and clears. The hit test lives in `select_all`, and a locked arel skips the cache entirely — the comment says locking queries should not be cached. Keys are the SQL, or `[sql, binds]` when binds exist; hits re-emit `sql.active_record` with `cached: true`. `cache`/`uncached` toggle it manually, `uncached(dirties: true)` lets writes dirty every connection's cache, and `reload` clears it. So a `SELECT ... FOR UPDATE` from `lock!`/`with_lock` always hits the database — which is exactly the semantics you want.

</details>

## 一、开关：executor 的两个钩子

```ruby
# activerecord/lib/active_record/query_cache.rb:37-54
module ExecutorHooks # :nodoc:
  def self.run
    ActiveRecord::Base.connection_handler.each_connection_pool.reject(&:query_cache_enabled).each do |pool|
      next if pool.db_config&.query_cache == false
      pool.enable_query_cache!
    end
  end

  def self.complete(pools)
    pools.each do |pool|
      pool.disable_query_cache!
      pool.clear_query_cache
    end
  end
end
```

源码：`activerecord/lib/active_record/query_cache.rb:37-54`。

两个细节：

1. **per pool**：缓存挂在连接池上，不是全局；多库应用每个 pool 独立开关；
2. **`complete` 里先 disable 再 clear**：所以请求结束不会留下脏缓存，也不会把缓存带到下一个请求（这就是为什么"跨请求缓存"必须用 `Rails.cache`，不是 QueryCache）。

`db_config.query_cache == false` 的检查是给"明确不想缓存"的库（比如某些只读副本）留的开关。

<details markdown="1">
<summary>English</summary>

The cache is per pool, not global, and `complete` disables before clearing, so nothing leaks into the next request — cross-request caching is `Rails.cache`, never QueryCache. The `db_config.query_cache == false` check exists for databases that should never cache.

</details>

## 二、命中判断：locked 直接跳过

```ruby
# connection_adapters/abstract/query_cache.rb:263-283
def select_all(arel, name = nil, binds = [], preparable: nil, async: false, allow_retry: false) # :nodoc:
  arel = arel_from_relation(arel)

  # If arel is locked this is a SELECT ... FOR UPDATE or somesuch.
  # Such queries should not be cached.
  if query_cache_enabled && !(arel.respond_to?(:locked) && arel.locked)
    sql, binds, preparable, allow_retry = to_sql_and_binds(arel, binds, preparable, allow_retry)
    ...
  else
    super
  end
end
```

源码：`activerecord/lib/active_record/connection_adapters/abstract/query_cache.rb:263-283`。

这条注释值得原样记住：**锁查询不缓存**。原因很直白——锁的目的是"看到别人刚提交的数据并阻止别人改"，
如果命中缓存，`FOR UPDATE` 就退化成一次普通读，锁的语义全没了。

于是 `lock!`（`reload(lock: true)`）与 `with_lock` 里的查询**必然**走数据库，`transaction` 里读到的一定是最新行。

<details markdown="1">
<summary>English</summary>

The comment is worth quoting: locking queries must not be cached. Caching a `FOR UPDATE` would turn it into a plain read and destroy the locking semantics, so `lock!`'s `reload(lock: true)` and `with_lock` always hit the database.

</details>

## 三、key 与命中事件

```ruby
# :287-300
def lookup_sql_cache(sql, name, binds)
  key = binds.empty? ? sql : [sql, binds]
  ...
  if result
    ActiveSupport::Notifications.instrument(
      "sql.active_record",
      cache_notification_info_result(sql, name, binds, result)
    )
  end
```

源码：`activerecord/lib/active_record/connection_adapters/abstract/query_cache.rb:287-300`。

- **有 bind 时 key 是数组**：所以 `User.find(1)` 与 `User.find(2)` 是两条不同缓存；
- **命中也会发 `sql.active_record`**，payload 里 `cached: true`（AR 的 `log` 会据此输出 `CACHE User Load`）；
- 这解释了一个常见困惑：日志里看到同一条 SQL 出现两次，但第二次是 `CACHE` 前缀——**没有真的查库**。

`clear_query_cache`（`:193`/`:259`）把 `@query_cache` 置 nil；`reload` 也调 `connection_pool.clear_query_cache`（`activerecord/lib/active_record/persistence.rb:774`），
所以"reload 之后读到旧值"这种情况不会发生。

<details markdown="1">
<summary>English</summary>

Keys are the SQL, or `[sql, binds]` when binds exist, so two ids are two entries. Hits still emit `sql.active_record` with `cached: true`, which is why the log shows the same statement twice but prefixes the second with CACHE. `clear_query_cache` nulls the hash, and `reload` clears the pool's cache too.

</details>

## 四、验证

```ruby
# qc_probe.rb —— 只依赖 sqlite3
require "active_record"
ActiveRecord::Base.establish_connection(adapter: "sqlite3", database: ":memory:")
ActiveRecord::Schema.define { create_table(:users) { |t| t.string :name } }
class User < ActiveRecord::Base; end
User.create!(name: "a")

log = []
sub = ActiveSupport::Notifications.subscribe("sql.active_record") { |*, p| log << [p[:sql], p[:cached]] }

User.cache do
  User.find(1)          # 真查
  User.find(1)          # 命中缓存
  User.lock.find(1)     # 锁查询：不进缓存
end
ActiveSupport::Notifications.unsubscribe(sub)

# 预期：3 条事件，第三条 cached 为 nil/false 且带 FOR UPDATE
log.each { |sql, cached| puts "#{cached ? 'CACHE' : 'SQL  '} #{sql[0, 40]}" }
```

三段输出正好对应三个机制：**首次查询 / 缓存命中 / 锁查询绕过缓存**。

<details markdown="1">
<summary>English</summary>

The probe logs `sql.active_record` with `cached`, showing three events: a real query, a cache hit, and a locking query that bypasses the cache.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 同一请求里读到旧数据 | 第一次读缓存了，之后别人改了 | 用 `reload`，或 `uncached { }` 包住关键读 |
| 锁查询没锁住 | 以为缓存无所谓 | 其实 locked 一定绕过缓存，检查的是别处（事务边界） |
| 日志里 SQL 出现两次 | 第二次是 `CACHE` | 看前缀，不用改代码 |
| 想在请求之间共享读结果 | QueryCache 只在请求内 | 用 `Rails.cache` |
| 写操作后读到旧值 | 在 `cache` 块里做了写 | 写后 `clear_query_cache` 或别在 cache 块里写 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Stale read within one request | Cached on first read, then changed | `reload`, or wrap the read in `uncached` |
| Locking query "didn't lock" | Not a cache issue | Locked queries bypass the cache; check the transaction boundary |
| SQL appears twice in the log | The second is CACHE | Read the prefix |
| Want cross-request caching | QueryCache is per request | Use `Rails.cache` |
| Stale after a write | Wrote inside a `cache` block | Clear after the write, or don't write there |

</details>

## 参考

- `activerecord` 8.1.3：`lib/active_record/query_cache.rb`（`ExecutorHooks`、`cache`、`uncached`）、`connection_adapters/abstract/query_cache.rb`（`select_all`、`lookup_sql_cache`、`clear_query_cache`）、`lib/active_record/persistence.rb`（`reload` 清缓存）。
- [连接池](/posts/activerecord-connection-pool/) · [一个 HTTP 请求就是一次长事务](/posts/rails-offline-locking/)
- [Rails 源码地图](/learning/rails-source-map/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activerecord/lib/active_record/query_cache.rb` | L37-L54 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/query_cache.rb#L37-L54) |
| `activerecord/lib/active_record/connection_adapters/abstract/query_cache.rb` | L263-L283 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract/query_cache.rb#L263-L283) |
| `activerecord/lib/active_record/connection_adapters/abstract/query_cache.rb` | L287-L300 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract/query_cache.rb#L287-L300) |
| `activerecord/lib/active_record/persistence.rb` | L774 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/persistence.rb#L774) |

<!-- source-index:end -->
