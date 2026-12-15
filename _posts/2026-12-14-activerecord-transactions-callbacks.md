---
title: "事务与回调：transaction 怎么决定 join、开 savepoint，还是吞掉回滚"
date: 2026-12-14 10:20:00 -0600
categories: [rails, internals]
tags: [rails, activerecord, transactions, callbacks, after-commit, savepoint, rollback]
description: >-
  transaction 只做一个判断：当前事务可 join 就 yield，否则新建一个。requires_new 才会开 savepoint，
  而 ActiveRecord::Rollback 会被静默吞掉。记录在事务里注册，提交时统一跑 _run_commit_callbacks。
  本文拆开这三段，并解释 after_commit 为什么必须在最外层事务提交后才执行。
---

> 素材：`activerecord` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 相关：[Active Record 省掉了什么](/posts/rails-active-record-missing-patterns/)（为什么"业务事务"要自己划）、[连接池](/posts/activerecord-connection-pool/)（事务在连接上）。

Active Record 的事务只有三条规则：**能 join 就 join、`requires_new` 才开 savepoint、`ActiveRecord::Rollback` 被吞掉**。
围绕它们的是记录注册与回调执行——`after_commit` 之所以"必须等最外层提交"，是因为它挂在事务对象的 `records` 上，
而不是挂在 `save` 上。

## TL;DR

- `transaction` 的核心判断是 `if !requires_new && current_transaction.joinable?`：**是** → 直接 `yield`（不新建事务）；**否** → `within_new_transaction`。
- 只有 `requires_new: true` 且已有打开的事务时，才会创建 **savepoint**；它的 `commit` 是 `release_savepoint`，`rollback` 是 `rollback_to_savepoint`。
- `rescue ActiveRecord::Rollback` 在 `transaction` 方法里被**静默吞掉**——`raise ActiveRecord::Rollback` 不报错，也不往外冒。
- 事务里保存过的记录通过 `add_to_transaction` 注册到 `current_transaction.records`。
- 提交时 `commit_records` 逐个调 `committed!` → `_run_commit_callbacks`（`after_commit` 在这里跑）；回滚时走 `rollback_records` → `rolledback!`。
- 嵌套但没有 `requires_new` 时，**内层"提交"什么也不做**——真正提交发生在最外层，回调也只在那时跑。

<details markdown="1">
<summary>English</summary>

Three rules govern Active Record transactions: **join when possible, only `requires_new` opens a savepoint, and `ActiveRecord::Rollback` is swallowed**. Around them sit record registration and callback execution — which is why `after_commit` waits for the outermost commit: it hangs off the transaction object's `records`, not off `save`.

- The core check is `!requires_new && current_transaction.joinable?`: true → `yield` without a new transaction; false → `within_new_transaction`.
- A savepoint is created only with `requires_new: true` while a transaction is open; its `commit` releases the savepoint, its `rollback` rolls back to it.
- `rescue ActiveRecord::Rollback` inside `transaction` swallows the exception silently.
- Records saved inside the transaction register via `add_to_transaction`.
- On commit, `commit_records` calls `committed!` per record → `_run_commit_callbacks`; rollback goes through `rollback_records` → `rolledback!`.
- A nested transaction without `requires_new` does nothing on "commit" — the real commit (and its callbacks) happen at the outermost level.

</details>

## 一、join 还是新建：一个 if

```ruby
# activerecord/lib/active_record/connection_adapters/abstract/database_statements.rb:355-386
def transaction(requires_new: nil, isolation: nil, joinable: true, &block)
  ...
  if !requires_new && current_transaction.joinable?
    if isolation && current_transaction.isolation != isolation
      raise ActiveRecord::TransactionIsolationError, "cannot set isolation when joining a transaction"
    end
    yield current_transaction.user_transaction
  else
    within_new_transaction(isolation: isolation, joinable: joinable, &block)
  end
rescue ActiveRecord::Rollback
  # rollbacks are silently swallowed
end
```

源码：`activerecord/lib/active_record/connection_adapters/abstract/database_statements.rb:355-386`。

三个判据：

| 条件 | 结果 |
| --- | --- |
| 已有可 join 的事务，且没要 `requires_new` | **join**：`yield` 当前事务，不开新的 |
| `requires_new: true`（或当前事务不可 join） | **新建**：`within_new_transaction` |
| `isolation:` 与当前事务不同且要 join | 直接抛 `TransactionIsolationError` |

`isolation` 那条限制很实用：**不能在一个事务进行中改隔离级别**，所以传 `isolation:` 的代码要么是最外层，要么加 `requires_new:`。

`rescue ActiveRecord::Rollback` 决定了 `raise ActiveRecord::Rollback` 的语义：**中止当前事务、但不冒泡**。
它会一直传到最外层 `transaction` 才被吞掉——所以内层 rescue 不到它，也不能靠它做控制流。

<details markdown="1">
<summary>English</summary>

Three judgements: joining when a joinable transaction exists and `requires_new` is absent; creating a new one otherwise (including `requires_new: true`); and raising `TransactionIsolationError` when an isolation level is requested while joining. The isolation rule is the practical one — you cannot change isolation mid-transaction, so such code must be outermost or use `requires_new`.

`rescue ActiveRecord::Rollback` gives `raise ActiveRecord::Rollback` its meaning: abort this transaction, don't propagate. It's swallowed at the outermost `transaction`, which is why inner rescues never see it and it can't be used as internal control flow.

</details>

## 二、savepoint 只由 requires_new 产生

```ruby
# activerecord/lib/active_record/connection_adapters/abstract/transaction.rb:452-462
def rollback
  ...
  connection.rollback_to_savepoint(savepoint_name) if materialized? && connection.active?
  ...
def commit
  connection.release_savepoint(savepoint_name) if materialized?
```

源码：`activerecord/lib/active_record/connection_adapters/abstract/transaction.rb:452-462`。

`SavepointTransaction`（`:415`）的 `commit` 不提交任何东西，只是 **release savepoint**；`rollback` 回滚到 savepoint。
所以 `requires_new: true` 的语义是"这一段可以**单独**撤销，而不影响外层"——代价是多一次 `SAVEPOINT`/`RELEASE` 往返。

一个常见误解：以为嵌套 `transaction` 天然就是子事务。恰恰相反——**没有 `requires_new` 的嵌套是同一个事务**，
内层抛异常会让整个外层回滚（因为异常继续冒泡），内层正常结束则什么也不提交。

<details markdown="1">
<summary>English</summary>

A `SavepointTransaction`'s `commit` releases the savepoint rather than committing anything, and its `rollback` rolls back to it. So `requires_new: true` means "this block can be undone independently", at the cost of an extra `SAVEPOINT`/`RELEASE` round trip.

The common misconception is that nested `transaction` is automatically a sub-transaction: without `requires_new` it is the *same* transaction, an inner exception rolls back everything (the error keeps propagating), and a normal inner exit commits nothing.

</details>

## 三、注册与回调：after_commit 挂在哪

```ruby
# activerecord/lib/active_record/transactions.rb:536-541
def add_to_transaction(ensure_finalize = true)
  self.class.with_connection do |connection|
    connection.add_transaction_record(self, ensure_finalize)
  end
end
```

源码：`activerecord/lib/active_record/transactions.rb:536-541`。

`save` 内部（`with_transaction_returning_status`）会调用它：**记录被塞进当前事务的 `records`**（`activerecord/lib/active_record/connection_adapters/abstract/transaction.rb:230`）。
于是提交时：

```ruby
# transaction.rb:309-...
def commit_records
  ...
# transactions.rb:400-408
def committed!(should_run_callbacks: true) # :nodoc:
  @_start_transaction_state = nil
  if should_run_callbacks
    @_committed_already_called = true
    _run_commit_callbacks
  end
```

源码：`activerecord/lib/active_record/connection_adapters/abstract/transaction.rb:309`。

`_run_commit_callbacks` 不是手写的，而是 `define_callbacks :commit, :rollback`（`activerecord/lib/active_record/transactions.rb:11`）生成的
（`activesupport/lib/active_support/callbacks.rb:910`），`after_commit` 只是往这条链上 `set_callback(:commit, :after, ...)`
（`activerecord/lib/active_record/transactions.rb:285`）。回滚侧对称：`rollback_records`（`activerecord/lib/active_record/connection_adapters/abstract/transaction.rb:265`）→ `rolledback!`（`activerecord/lib/active_record/transactions.rb:412`）。

这段结构解释了三件事：

1. **`after_commit` 只在最外层提交时跑**：因为 `records` 属于最外层事务对象；
2. **`save` 里 `raise` 之后 `after_commit` 不会跑**：记录虽然注册了，但事务回滚时走的是 `rolledback!`；
3. **`after_commit` 里的异常不会被吞**：它发生在提交之后，事务已经结束，异常会冒到 `save` 的调用者。

<details markdown="1">
<summary>English</summary>

`save` registers the record into the current transaction's `records` via `add_to_transaction`. On commit, `commit_records` walks them calling `committed!`, which runs `_run_commit_callbacks` — a method generated by `define_callbacks :commit, :rollback`, with `after_commit` merely adding to that chain. Rollback is symmetric through `rollback_records` → `rolledback!`.

That structure explains three things: `after_commit` fires only at the outermost commit (records belong to that transaction object); a raise inside `save` means `after_commit` never runs (the path is `rolledback!`); and exceptions inside `after_commit` are not swallowed, because the transaction is already over.

</details>

## 四、验证这三条规则

```ruby
# tx_rules.rb —— ruby tx_rules.rb
require "active_record"
ActiveRecord::Base.establish_connection(adapter: "sqlite3", database: ":memory:")
ActiveRecord::Schema.define { create_table(:users) { |t| t.string :name } }
class User < ActiveRecord::Base; end

events = []
User.after_commit    { events << :commit }
User.after_rollback  { events << :rollback }

# 1) 嵌套但无 requires_new：内层"提交"不触发回调
User.transaction { User.transaction { User.create!(name: "a") }; events << :after_inner }
puts events.inspect                       # => [:after_inner, :commit]

# 2) ActiveRecord::Rollback 被吞，且只回滚到当前层级
User.transaction do
  User.transaction(requires_new: true) { raise ActiveRecord::Rollback }
  User.create!(name: "b")
end
puts User.count                            # => 1（b 存在，savepoint 只撤销了内层）

# 3) 普通异常冒泡，整个事务回滚
begin
  User.transaction { User.create!(name: "c"); raise "boom" }
rescue => e
  puts "rescued #{e.class}"
end
puts User.count                            # 仍是 1
```

第 1 段证明"内层提交不跑回调"，第 2 段证明"`Rollback` 只影响 `requires_new` 的那一层"，第 3 段证明"普通异常会冒泡"。

<details markdown="1">
<summary>English</summary>

The script demonstrates the three rules: nested without `requires_new` fires callbacks only at the outer commit; `ActiveRecord::Rollback` inside a savepoint aborts just that level (the outer insert survives) and is swallowed; and an ordinary exception propagates, rolling back everything.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 内层"提交"了但没发消息 | 没有 `requires_new`，回调在最外层才跑 | 把副作用放到最外层 `after_commit`，或外层提交后手动触发 |
| `raise ActiveRecord::Rollback` 没被外层 rescue 到 | 它在 `transaction` 里被吞 | 用别的异常做控制流，或显式返回状态 |
| 想"只撤销这一段" | 嵌套默认是同一个事务 | `transaction(requires_new: true)` |
| `after_commit` 里发消息导致重复 | 多个记录各自 `committed!` | 用 `after_commit ... on: :create` 收敛，或加幂等键 |
| 测试里回调不触发 | 用了事务式测试夹具（整体包在一个事务里） | 确认 `use_transactional_tests` 与回调的交互，必要时改用非事务夹具 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Inner "commit" sends nothing | No `requires_new`; callbacks run at the outermost commit | Move the side effect to the outer `after_commit` |
| Outer rescue doesn't see `ActiveRecord::Rollback` | It's swallowed inside `transaction` | Use another exception, or return a status |
| Needs to undo only this block | Nested transactions share one transaction by default | `transaction(requires_new: true)` |
| `after_commit` publishes twice | Each record runs `committed!` | Narrow with `on: :create`, or add an idempotency key |
| Callbacks don't fire in tests | Transactional fixtures wrap everything in one transaction | Check the interaction, or use non-transactional fixtures |

</details>

## 参考

- `activerecord` 8.1.3：`connection_adapters/abstract/database_statements.rb`（`transaction`）、`connection_adapters/abstract/transaction.rb`（`commit_records`、`rollback_records`、`SavepointTransaction`）、`transactions.rb`（`add_to_transaction`、`committed!`、`rolledback!`、`after_commit`）。
- `activesupport` 8.1.3：`lib/active_support/callbacks.rb`（`_run_<name>_callbacks` 的生成）。
- [Active Record 省掉了什么](/posts/rails-active-record-missing-patterns/)：为什么"业务事务"这一层要自己划。

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activerecord/lib/active_record/connection_adapters/abstract/database_statements.rb` | L355-L386 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract/database_statements.rb#L355-L386) |
| `activerecord/lib/active_record/connection_adapters/abstract/transaction.rb` | L230 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract/transaction.rb#L230) |
| `activerecord/lib/active_record/connection_adapters/abstract/transaction.rb` | L265 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract/transaction.rb#L265) |
| `activerecord/lib/active_record/connection_adapters/abstract/transaction.rb` | L309 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract/transaction.rb#L309) |
| `activerecord/lib/active_record/connection_adapters/abstract/transaction.rb` | L452-L462 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract/transaction.rb#L452-L462) |
| `activerecord/lib/active_record/transactions.rb` | L11 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/transactions.rb#L11) |
| `activerecord/lib/active_record/transactions.rb` | L285 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/transactions.rb#L285) |
| `activerecord/lib/active_record/transactions.rb` | L412 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/transactions.rb#L412) |
| `activerecord/lib/active_record/transactions.rb` | L536-L541 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/transactions.rb#L536-L541) |
| `activesupport/lib/active_support/callbacks.rb` | L910 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/callbacks.rb#L910) |

<!-- source-index:end -->
