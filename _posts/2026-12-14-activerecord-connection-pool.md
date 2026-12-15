---
title: "Active Record 连接池：借一条连接的四种结局"
date: 2026-12-14 09:25:00 -0600
categories: [rails, internals]
tags: [rails, activerecord, connection-pool, concurrency, threads, leases, reaper]
description: >-
  8.1 把"取连接"拆成两种语义：lease_connection 拿到就粘住，with_connection 用完就还。搞混这两者，
  就会出现"请求结束后连接不还池"和"后台线程慢慢占满池"。本文对着 activerecord 8.1.3 拆开租约、排队、回收三段，
  并给出 stat 与 sql.active_record 两条可复现证据。
---

> 素材：`activerecord` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准，文末源码索引钉住 tag。
> 组件总览见 [Rails 源码地图](/learning/rails-source-map/)；连接之上的读写语义见 [一条 SQL 的完整往返](/posts/activerecord-sql-round-trip/)。

连接池只有三件事：**借、还、回收**。但 8.1 在"借"这一侧引入了区分度很高的两种语义——`lease_connection` 与 `with_connection`——
把"谁来还"这件事从隐式约定变成了显式 API。搞混它们，症状会以完全不同的方式出现：
一种是连接慢慢泄漏，另一种是池被后台线程占满、请求排队超时。

## TL;DR

- `lease_connection`：**拿到就粘住**（`lease.sticky = true`），由调用方负责释放；等价于"我要长期占用"。
- `with_connection`：**用完就还**（`ensure` 里 `release_connection(lease) unless lease.sticky`）；已经在租约里的连接**不归还**。
- `permanent_lease?` 的定义是 `connection_lease.sticky.nil?`——即"从未被这两种 API 碰过"。
- 8.1 对 `ActiveRecord::Base.connection` 加了软弃用：`permanent_connection_checkout` 为 `true` 时不管，`:deprecated` 打警告，`:disallowed` 直接抛 `ActiveRecordError`。
- 真正排队发生在 `acquire_connection`：先 `@available.poll`，再尝试后台建连，失败就 `reap` 一遍死线程的连接后重试，最后才 `poll(timeout)` 抛 `ConnectionTimeoutError`。
- `stat` 给的是快照指标；`sql.active_record` 通知给的是"这条 SQL 用了哪个连接"的证据。两个一起用才诊断得动。

<details markdown="1">
<summary>English</summary>

A pool does three things — borrow, return, reclaim — but 8.1 gives borrowing two very different semantics. `lease_connection` **sticks** the connection to the current lease (`sticky = true`) and leaves releasing to the caller; `with_connection` **returns it** in an `ensure` (`release_connection(lease) unless lease.sticky`) and does not return a connection that was already leased. `permanent_lease?` is literally `connection_lease.sticky.nil?` — "never touched by either API".

On top of that, 8.1 soft-deprecates `ActiveRecord::Base.connection`: with `permanent_connection_checkout` set to `true` it is silent, `:deprecated` warns, and `:disallowed` raises `ActiveRecordError`. Real queueing happens in `acquire_connection`: poll the available queue, try to open a new connection in the background, `reap` dead threads' connections and retry, then finally `poll(timeout)` and raise `ConnectionTimeoutError`.

</details>

## 一、两种借法：粘住 vs 用完就还

```ruby
# activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb:355-360
def lease_connection
  lease = connection_lease
  lease.connection ||= checkout
  lease.sticky = true
  lease.connection
end
```

源码：`activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb:355-360`。

三行里有两个信息：**幂等**（`||=`，同一线程多次调用只 checkout 一次）与 **粘住**（`sticky = true`，之后没人替你归还）。

```ruby
# :450-...
def with_connection(prevent_permanent_checkout: false)
  lease = connection_lease
  sticky_was = lease.sticky
  lease.sticky = false if prevent_permanent_checkout
  ...
  ensure
    lease.sticky = sticky_was if prevent_permanent_checkout && !sticky_was
    release_connection(lease) unless lease.sticky
```

源码：`activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb:450-468`。

`with_connection` 的关键在最后一行：**只有非 sticky 的连接才会被归还**。所以"我在 `with_connection` 里调了 `lease_connection`"不会泄漏，
但也意味着外层如果不还，内层也还不了。而 `prevent_permanent_checkout:` 是给"临时借用"准备的开关——把 sticky 临时置 false，`ensure` 里再恢复。

`permanent_lease?` 把两者的边界说得很清楚：

```ruby
# :362-364
def permanent_lease? # :nodoc:
  connection_lease.sticky.nil?
end
```

源码：`activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb:362-364`。

`sticky` 是 `nil` 表示"从来没被 lease/with_connection 碰过"。这正是 8.1 想抓的那类代码：直接 `ActiveRecord::Base.connection` 然后一直用。

<details markdown="1">
<summary>English</summary>

`lease_connection` is idempotent (`||=`) and sticks (`sticky = true`), so the caller owns the return. `with_connection`'s critical line is its `ensure`: **only a non-sticky connection is returned**, which means calling `lease_connection` inside it doesn't leak, but an outer frame that never returns still pins it. `prevent_permanent_checkout:` temporarily flips sticky to false and restores it afterwards.

`permanent_lease?` states the boundary exactly: `sticky.nil?` means "never touched by lease/with_connection" — precisely the code 8.1 wants to catch.

</details>

## 二、软弃用：`ActiveRecord::Base.connection` 现在会告警

```ruby
# activerecord/lib/active_record/connection_handling.rb:277-292
def connection
  pool = connection_pool
  if pool.permanent_lease?
    case ActiveRecord.permanent_connection_checkout
    when :deprecated
      ActiveRecord.deprecator.warn <<~MESSAGE
        Called deprecated `ActiveRecord::Base.connection` method.
        Either use `with_connection` or `lease_connection`.
    when :disallowed
      raise ActiveRecordError, <<~MESSAGE
```

源码：`activerecord/lib/active_record/connection_handling.rb:277-292`。

开关在 `active_record.rb` 里，默认 `true`（即保持旧行为不吭声）：

```ruby
# activerecord/lib/active_record.rb:316-324
@permanent_connection_checkout = true
...
raise ArgumentError, "permanent_connection_checkout must be one of: `true`, `:deprecated` or `:disallowed`"
```

源码：`activerecord/lib/active_record.rb:316-324`。

迁移建议很实际：**先设 `:deprecated` 跑一段时间**，把告警当清单，逐个改成 `with_connection` 或 `lease_connection`，最后才上 `:disallowed`。
直接上 `:disallowed` 会在一堆 gem 的兼容代码里炸掉，而且报错位置在 gem 内部，不好定位。

<details markdown="1">
<summary>English</summary>

`ActiveRecord::Base.connection` now checks `permanent_lease?` and consults `permanent_connection_checkout` — `true` (the default) stays silent, `:deprecated` warns, `:disallowed` raises `ActiveRecordError`, and the setter validates exactly those three values.

The migration path that works: set `:deprecated` first and treat the warnings as a to-do list, convert call sites to `with_connection` or `lease_connection`, and only then move to `:disallowed`. Jumping straight there blows up inside third-party gems, where the backtrace is useless.

</details>

## 三、排队：acquire_connection 的四种结局

```ruby
# :1156-...
def acquire_connection(checkout_timeout)
  # NOTE: we rely on @available.poll and try_to_checkout_new_connection ...
```

源码：`activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb:1156`。

注释说明了实现取舍：租约动作发生在 `@available.poll` 与 `try_to_checkout_new_connection` 的同步块里，避免再加一层 `synchronize`。落地到行为，是四种结局：

| 结局 | 条件 | 表现 |
| --- | --- | --- |
| 复用空闲连接 | `@available` 里有可用连接 | 最快，无系统调用 |
| 新建连接 | 池未满且能建连 | 慢一点，但成功 |
| 回收后重试 | 建连失败（例如数据库上限）| 先 `reap` 死线程占的连接，再试一次 |
| 排队超时 | 上面都不行 | `poll(checkout_timeout)` 后抛 `ConnectionTimeoutError` |

诊断上最关键的是最后一行：**超时说明"池满 + 建连失败 + 回收也没救回来"**，不是"数据库慢"。
这时先看 `stat`，再看是不是有线程借了不还。

<details markdown="1">
<summary>English</summary>

The comment explains the trade-off: leasing happens inside the synchronized blocks of `@available.poll` and `try_to_checkout_new_connection` to avoid an extra `synchronize`. Behaviour reduces to four outcomes: reuse an idle connection (fastest, no syscall), open a new one (slower but fine), reap dead threads' connections and retry when opening failed (e.g. the database is at its connection limit), or queue and raise `ConnectionTimeoutError` after `checkout_timeout`.

Diagnostically the last one means "pool full, opening failed, reaping didn't save it" — not "the database is slow". Look at `stat` and at whether something borrowed without returning.

</details>

## 四、回收：Reaper 与 stat

```ruby
# :864
def stat
```

源码：`activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb:864`。

`stat` 给出的是一组快照：连接总数、忙/空闲、正在等待的线程、checkout 超时次数。**它不能告诉你"谁"占着连接**，只有数量。

```ruby
# reaper.rb:33-38
class Reaper
  attr_reader :pool, :frequency

  def initialize(pool, frequency)
    @pool      = pool
    @frequency = frequency
  end
```

源码：`activerecord/lib/active_record/connection_adapters/abstract/connection_pool/reaper.rb:33-38`。

`Reaper` 每个 pool 一个实例，但线程与 pool 列表是**类级共享**的：按 `reaping_frequency` 起一个线程，弱引用持有所有 pool，
负责回收死线程的租约，并按 `idle_timeout` / `max_age` / `keepalive` 维护空闲连接。

<details markdown="1">
<summary>English</summary>

`stat` is a snapshot — total connections, busy/idle, threads waiting, checkout timeouts — and it cannot tell you *who* holds a connection, only how many.

`Reaper` is instantiated per pool, but threads and the pool list are class-level: one thread per `reaping_frequency`, weak references to every pool, reclaiming leases from dead threads and maintaining idle connections against `idle_timeout` / `max_age` / `keepalive`.

</details>

## 五、两条可复现证据

只依赖 `sqlite3`，不需要额外 gem：

```ruby
# pool_stat.rb —— ruby pool_stat.rb
require "active_record"

ActiveRecord::Base.establish_connection(adapter: "sqlite3", database: ":memory:")
ActiveRecord::Schema.define { create_table(:users) { |t| t.string :name } }

pool = ActiveRecord::Base.connection_pool
show = ->(label) { s = pool.stat; puts "#{label}: #{s.slice(:size, :connections, :busy, :idle, :waiting, :checkout_timeout)}" }

show.("start")

# 1) with_connection：借了会还
ActiveRecord::Base.with_connection { |c| c.execute("select 1") }
show.("after with_connection")

# 2) lease_connection：借了粘住，必须自己 release
ActiveRecord::Base.lease_connection
show.("after lease_connection (not released)")
ActiveRecord::Base.release_connection
show.("after release")
```

第二个证据是 `sql.active_record` 通知——它证明"这条 SQL 是在哪个连接上执行的"，比 `stat` 更能定位泄漏源：

```ruby
ActiveSupport::Notifications.subscribe("sql.active_record") do |*, payload|
  next if payload[:name] == "SCHEMA"
  puts "#{payload[:name] || 'SQL'} -> #{payload[:connection_id]} (#{payload[:sql][0, 60]})"
end
```

<details markdown="1">
<summary>English</summary>

Two reproducible pieces of evidence with only `sqlite3`: a script that prints `pool.stat` before, after `with_connection`, after a `lease_connection` without release, and after releasing — showing the count rise and fall; and a `sql.active_record` subscription that prints `connection_id`, which identifies *which* connection ran a statement and therefore where a leak originates.

</details>

## 要做什么

| 症状 / 场景 | 判据 | 动作 |
| --- | --- | --- |
| `ConnectionTimeoutError` | 池满 + 建连失败 + 回收无效 | 看 `stat`；确认没有线程借了不还；再考虑调 `pool` |
| 请求结束后连接数不降 | `lease_connection` 没配对 release | 改用 `with_connection`，或在 `ensure` 里 `release_connection` |
| 后台线程慢慢占满池 | 长生命周期线程各占一条 | 线程内用 `with_connection` 包住工作单元 |
| 升级 8.1 后出现弃用告警 | `permanent_connection_checkout` 默认 `true` 时不告警；收到告警说明被设成了 `:deprecated` | 按告警逐处改成 `with_connection` / `lease_connection` |
| 想确认是哪段代码占着连接 | `stat` 只有数量 | 用 `sql.active_record` 的 `connection_id` 定位 |

<details markdown="1">
<summary>English</summary>

| Symptom | Test | Action |
| --- | --- | --- |
| `ConnectionTimeoutError` | Pool full + open failed + reap ineffective | Read `stat`; check for borrowed-but-unreturned; only then tune `pool` |
| Connection count never drops after a request | `lease_connection` without a matching release | Prefer `with_connection`, or `release_connection` in `ensure` |
| Background threads slowly exhaust the pool | Long-lived threads each pin one | Wrap each unit of work in `with_connection` |
| Deprecation warnings after 8.1 | Default is `true` (silent); a warning means it was set to `:deprecated` | Convert each warning to `with_connection`/`lease_connection` |
| Need to know who holds a connection | `stat` only counts | Use `connection_id` from `sql.active_record` |

</details>

## 参考

- `activerecord` 8.1.3：`lib/active_record/connection_adapters/abstract/connection_pool.rb`（`lease_connection`、`with_connection`、`permanent_lease?`、`acquire_connection`、`stat`）、`connection_pool/reaper.rb`、`lib/active_record/connection_handling.rb`、`lib/active_record.rb`。
- [Rails 源码地图](/learning/rails-source-map/)：组件进度与三条阅读路线。
- [Active Record 一条 SQL 的完整往返](/posts/activerecord-sql-round-trip/)：连接之上的 Relation / Arel / 属性层。

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb` | L355-L360 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb#L355-L360) |
| `activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb` | L362-L364 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb#L362-L364) |
| `activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb` | L450-L468 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb#L450-L468) |
| `activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb` | L864 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb#L864) |
| `activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb` | L1156 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb#L1156) |
| `activerecord/lib/active_record/connection_handling.rb` | L277-L292 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_handling.rb#L277-L292) |
| `activerecord/lib/active_record.rb` | L316-L324 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record.rb#L316-L324) |
| `activerecord/lib/active_record/connection_adapters/abstract/connection_pool/reaper.rb` | L33-L38 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract/connection_pool/reaper.rb#L33-L38) |

<!-- source-index:end -->
