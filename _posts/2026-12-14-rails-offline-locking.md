---
title: "一个 HTTP 请求就是一次长事务：Rails 里的乐观锁与悲观锁"
date: 2026-12-14 07:35:00 -0600
categories: [rails, internals]
tags: [rails, active-record, locking, optimistic-locking, pessimistic-locking, concurrency, lost-update, postgresql]
description: >-
  PoEAA 把"业务事务跨了多次数据库事务"叫 offline concurrency，Web 应用天生就是这个形状：用户看表单的那几分钟
  就是一段没有锁的长事务。Rails 只给了两件工具——lock_version 与 with_lock，而 update_all、counter_cache
  这类批量写会绕过前者。本文对着 activerecord 8.1.3 的源码看两把锁的真实 SQL 形态、失效条件与选型判据。
---

> 素材：Martin Fowler，PoEAA 目录页（[eaaCatalog](https://martinfowler.com/eaaCatalog/)）：
> [Optimistic Offline Lock](https://martinfowler.com/eaaCatalog/optimisticOfflineLock.html)、
> [Pessimistic Offline Lock](https://martinfowler.com/eaaCatalog/pessimisticOfflineLock.html)、
> [Implicit Lock](https://martinfowler.com/eaaCatalog/implicitLock.html)。
> 源码对照：`rails/rails` **v8.1.3**。

"offline"这个词容易被误读成"离线"。它的意思是**业务事务超出了单次数据库事务的范围**：用户打开表单、思考两分钟、
点保存，业务上这是一件事，数据库上是先后两条语句，中间没有任何锁保护。PoEAA 把这类问题的解法分成三个模式，
判据是**冲突的代价**：

| 模式 | 做法 | 代价 |
| --- | --- | --- |
| **Optimistic Offline Lock** | 不锁；写的时候检查"我读到的版本还是最新吗"，不是就失败 | 冲突时用户要重做（或重试） |
| **Pessimistic Offline Lock** | 访问前就锁住，别人等着 | 锁的持有时间长、可能死锁、实现要状态管理 |
| **Implicit Lock** | 由框架/父类自动加锁，业务代码不用记得 | 框架得知道业务事务的边界 |

Rails 只提供前两个的一半：`lock_version` 列（乐观）和 `with_lock`（悲观，本质是 `SELECT ... FOR UPDATE`）。
第三个没有——因为 Rails 不知道你的业务事务从哪开始到哪结束（上一篇文章里"Unit of Work 缺席"是同一件事）。

<details markdown="1">
<summary>English</summary>

"Offline" doesn't mean disconnected. It means the **business transaction outlives a single database transaction**: the user opens a form, thinks for two minutes, hits save. Business-wise that's one thing; database-wise it's two statements with no lock in between. PoEAA splits the remedies by **the cost of a conflict**: optimistic (don't lock, detect at write time and fail), pessimistic (lock before reading, others wait), and implicit (the framework locks so business code can't forget).

Rails ships half of the first two: a `lock_version` column and `with_lock` (really `SELECT ... FOR UPDATE`). It ships no implicit lock, because it has no idea where your business transaction begins or ends — the same absence as "Unit of Work" in the previous post.

</details>

## TL;DR

- 乐观锁**不是加锁**，是给每条 `UPDATE` 多带一个 `WHERE lock_version = ?`，并在 `affected_rows != 1` 时抛 `ActiveRecord::StaleObjectError`：`activerecord/lib/active_record/locking/optimistic.rb:92-125`。
- 前提是那一列存在且非空：`lock_version` 为 `nil` 时 Rails 直接抛错（`activerecord/lib/active_record/locking/optimistic.rb:104-109`）。
- **只在 update / destroy 生效**。`create` 会把锁列写进去（`activerecord/lib/active_record/locking/optimistic.rb:89-95`），`touch` 也会带上（`activerecord/lib/active_record/locking/optimistic.rb:87-90`），`increment!` 会同步内存值（`activerecord/lib/active_record/locking/optimistic.rb:63-70`）。
- **绕过模型的写不会被检查**：`update_all`、`update_counters`、`upsert_all`、`delete_all` 都是纯 SQL，静默丢失更新。`counter_cache` 走的正是 `update_counters`（`activerecord/lib/active_record/counter_cache.rb:140`）。
- 悲观锁就是 `with_lock`：包一层事务 + `lock!`（`activerecord/lib/active_record/locking/pessimistic.rb:97-105`），`lock!` 会先 `reload(lock: true)`，并且**拒绝在存在未保存变更时加锁**（`activerecord/lib/active_record/locking/pessimistic.rb:69-90`）。
- 锁只在事务内有效；SQLite 根本不做行锁（`FOR UPDATE` 被忽略，等价于一次 `reload`）。

<details markdown="1">
<summary>English</summary>

- Optimistic locking **is not a lock**: every `UPDATE` carries an extra `WHERE lock_version = ?`, and `affected_rows != 1` raises `ActiveRecord::StaleObjectError` (`activerecord/lib/active_record/locking/optimistic.rb:92-125`).
- It requires the column to exist and be non-null: a `nil` `lock_version` raises immediately (`activerecord/lib/active_record/locking/optimistic.rb:104-109`).
- It applies **only to update and destroy**. `create` always persists the column (`activerecord/lib/active_record/locking/optimistic.rb:89-95`), `touch` includes it (`activerecord/lib/active_record/locking/optimistic.rb:87-90`), `increment!` keeps the in-memory value in step (`activerecord/lib/active_record/locking/optimistic.rb:63-70`).
- **Writes that bypass the model are never checked**: `update_all`, `update_counters`, `upsert_all`, `delete_all` are plain SQL and lose updates silently. `counter_cache` goes through `update_counters` (`activerecord/lib/active_record/counter_cache.rb:140`).
- Pessimistic locking is `with_lock`: a transaction plus `lock!` (`activerecord/lib/active_record/locking/pessimistic.rb:97-105`), where `lock!` does `reload(lock: true)` and **refuses to lock when there are unsaved changes** (`activerecord/lib/active_record/locking/pessimistic.rb:69-90`).
- Locks only mean something inside a transaction; SQLite does no row locking at all (`FOR UPDATE` is ignored, so `lock!` is just a `reload`).

</details>

## 一、乐观锁的真身：一条改了 where 的 UPDATE

加一列整数 `lock_version`（默认 0、非空），Rails 就把这件事接管了。更新时它做三步（`activerecord/lib/active_record/locking/optimistic.rb:95-125`）：把锁列塞进要写的字段、内存里 +1、用包含旧版本的约束去更新；影响行数不是 1 就抛错。

```sql
-- 等价于 Rails 发出的语句
UPDATE users
   SET name = 'x', lock_version = 7
 WHERE id = 42 AND lock_version = 6;
-- affected_rows = 0  →  ActiveRecord::StaleObjectError
```

三个容易漏的细节：

1. **`create` 也写锁列**（`activerecord/lib/active_record/locking/optimistic.rb:89-95`），注释里说得明白：数据库可能没有默认值，所以不管有没有变化都要带上。
2. **`touch` 会推进版本**（`activerecord/lib/active_record/locking/optimistic.rb:87-90` 把锁列加进 touch 的属性里）。所以"只更新 `updated_at`"也会让别人的旧对象失效——这是故意的，它确实是一次写。
3. **`increment!` 有专门覆写**（`activerecord/lib/active_record/locking/optimistic.rb:63-70`），因为它绕过了常规的保存路径。

而 `destroy` 走的是另一条检查（`activerecord/lib/active_record/locking/optimistic.rb:131-136`），抛出的错误 action 字段是 `"destroy"`：删除一个已经被别人改过的行，同样算冲突。

<details markdown="1">
<summary>English</summary>

Add an integer `lock_version` (default 0, not null) and Rails takes over. An update does three things (`activerecord/lib/active_record/locking/optimistic.rb:95-125`): put the locking column into the write set, increment it in memory, then update using a constraint that includes the old value — raising when the affected row count isn't 1.

```sql
UPDATE users
   SET name = 'x', lock_version = 7
 WHERE id = 42 AND lock_version = 6;
-- affected_rows = 0  →  ActiveRecord::StaleObjectError
```

Three details that get missed: `create` always persists the column (`activerecord/lib/active_record/locking/optimistic.rb:89-95`, because the database may have no default); `touch` advances the version (`activerecord/lib/active_record/locking/optimistic.rb:87-90` adds it to the touched attributes — deliberate, it *is* a write); and `increment!` has its own override (`activerecord/lib/active_record/locking/optimistic.rb:63-70`) because it skips the normal save path. `destroy` has a separate check (`activerecord/lib/active_record/locking/optimistic.rb:131-136`) that raises with `attempted_action == "destroy"` — deleting a row someone else changed is a conflict too.

</details>

## 二、三个静默失效点

这一节比"怎么用"更重要，因为**乐观锁失效时不报错，只是没保护**。

**1. 批量写。** `update_all`（`activerecord/lib/active_record/relation.rb:598`）直接拼 SQL，不实例化对象，不递增锁列，也不检查版本：

```ruby
# 危险：并发下的丢失更新，且不会抛 StaleObjectError
User.where(id: 42).update_all(name: "x")
```

`update_counters` / `increment_counter` 同理（`activerecord/lib/active_record/counter_cache.rb:140`、`activerecord/lib/active_record/counter_cache.rb:173`），而 `counter_cache: true` 的关联计数走的就是它们——**计数器是并发下最典型的静默丢失更新**，正确做法是用原子 SQL（`UPDATE ... SET n = n + 1`），Rails 的 `update_counters` 恰好就是原子的，问题只在于它不吃锁。

**2. 读出-改-写跨越两次请求。** 乐观锁保护的是"保存时这一行没被别人改过"，不保护"你的决策基于最新数据"。用户 A 在 10:00 打开编辑页，10:05 保存；用户 B 10:02 改了另一字段——A 保存时如果没带 `lock_version`，B 的改动被静默覆盖。表单必须把 `lock_version` 作为隐藏字段带上，Rails 自己的注释也是这么建议的（`activerecord/lib/active_record/locking/optimistic.rb:43`）。

**3. 没有那一列。** 忘了加 `lock_version`，`locking_enabled?` 就是 false，上面所有机制都不生效——而且没有任何警告。

<details markdown="1">
<summary>English</summary>

This section matters more than usage, because **optimistic locking fails silently — it just stops protecting you**.

1. **Batch writes.** `update_all` (`activerecord/lib/active_record/relation.rb:598`) builds SQL directly: no instantiation, no version bump, no check. `update_counters` / `increment_counter` (`activerecord/lib/active_record/counter_cache.rb:140`, `activerecord/lib/active_record/counter_cache.rb:173`) are the same, and `counter_cache: true` associations go through them — counters are the archetypal silent lost update. (The statement itself is atomic; it just doesn't participate in locking.)
2. **Read-modify-write across requests.** Optimistic locking guarantees "nobody changed this row since I loaded it", not "my decision used fresh data". A form must carry `lock_version` as a hidden field — Rails' own comment says so (`activerecord/lib/active_record/locking/optimistic.rb:43`).
3. **No column, no protection.** Without `lock_version`, `locking_enabled?` is false and everything above is inert, with no warning.

</details>

## 三、悲观锁：`with_lock` 与它的三条限制

需要"读的时候就不让别人写"时，用 `with_lock`：

```ruby
Account.transaction do
  account = Account.lock.find(42)   # SELECT ... FOR UPDATE
  account.balance -= 100
  account.save!
end

# 或者用实例方法，它在内部包了事务
account.with_lock do
  account.balance -= 100
  account.save!
end
```

源码很短：`with_lock` 就是 `transaction { lock!; yield }`，`lock!` 会先 `reload(lock: true)` 再返回自己（`activerecord/lib/active_record/locking/pessimistic.rb:97-105`、`activerecord/lib/active_record/locking/pessimistic.rb:69-90`）。三条限制是硬性的：

- **必须在一个事务里**。单条 `SELECT ... FOR UPDATE` 在自动提交下执行完就释放，等于没锁；`with_lock` 帮你包了，手写 `lock` 时别忘了。
- **有未保存变更时 `lock!` 直接抛错**（`activerecord/lib/active_record/locking/pessimistic.rb:71-82`）。它要求你先 `save` 或 `reload`——因为 `reload` 会丢掉缓冲的修改，Rails 不替你决定。
- **数据库差异是真实的**：Postgres / MySQL 有行锁；SQLite 不支持，`lock!` 退化成一次 `reload`，本地测试通过不代表线上并发安全。

还有两个工程约束：**锁要按固定顺序获取**（否则两个事务各持一把互等，就是死锁），以及**临界区别做慢 I/O**（HTTP 调用、发消息）。锁的持有时间等于事务的剩余长度，把外部调用塞进去，等于把整个下游的延迟变成你的锁等待。

<details markdown="1">
<summary>English</summary>

When you need "nobody writes while I read", use `with_lock` / `lock`. The source is tiny: `with_lock` is `transaction { lock!; yield }`, and `lock!` does `reload(lock: true)` then returns self (`activerecord/lib/active_record/locking/pessimistic.rb:97-105`, `activerecord/lib/active_record/locking/pessimistic.rb:69-90`). Three hard limits: it **must run inside a transaction** (a lone `SELECT ... FOR UPDATE` in autocommit releases immediately); `lock!` **raises when there are unsaved changes** (`activerecord/lib/active_record/locking/pessimistic.rb:71-82`), because `reload` would discard them and Rails won't decide for you; and **database support differs** — Postgres and MySQL lock rows, SQLite ignores the clause so `lock!` is only a `reload`, meaning green local tests prove nothing about production concurrency.

Two engineering constraints: acquire locks **in a fixed order** (otherwise two transactions hold one each and deadlock), and **keep slow I/O out of the critical section** — lock hold time equals the rest of the transaction, so an HTTP call inside turns downstream latency into your lock wait.

</details>

## 四、跨行不变量：两把锁都不够用的时候

真正麻烦的不是"一行被改两次"，而是"两条记录之间的关系必须成立"：账户 A 与 B 的总额、父子行的状态机、库存与订单。这时锁一行没意义，因为你锁的那行不是你要保护的不变量。

三个可行做法，按侵入性排序：

| 做法 | 适用 | 说明 |
| --- | --- | --- |
| 锁**父行**（聚合根） | 不变量在聚合内 | `parent.with_lock { ... }`，子行改动都经过它 |
| Postgres advisory lock | 跨表、无自然父行 | `SELECT pg_advisory_xact_lock(key)`，事务结束自动释放 |
| 唯一索引/条件更新做约束 | 能写成"不满足就插不进去" | 把不变量变成 schema，比锁更省心 |

这正好是 PoEAA 里 **Implicit Lock** 想解决的问题：锁不该由每个调用点记得加，而该由聚合边界或者约束来表达。Rails 不管这件事，所以要么你把边界写进代码（只有 service 能动这组数据），要么写进 schema。

<details markdown="1">
<summary>English</summary>

The hard case isn't "one row changed twice", it's "a relationship between rows must hold": total of accounts A and B, a parent/child state machine, stock versus orders. Locking one row is meaningless when that row isn't the invariant. Three options by intrusiveness: lock the **parent row** (aggregate root) when the invariant lives inside the aggregate; Postgres **advisory locks** (`pg_advisory_xact_lock`, released at commit) when there's no natural parent; or express the invariant as a **constraint** (unique index, conditional update) so the schema enforces it.

This is precisely what **Implicit Lock** was for: the lock shouldn't depend on every call site remembering it, it should come from an aggregate boundary or a constraint. Rails does neither, so put the boundary in code (only one service may touch the group) or in the schema.

</details>

## 五、选型与重试模板

| 判据 | 选乐观 | 选悲观 |
| --- | --- | --- |
| 冲突频率 | 低（同一行很少被同时改） | 高（热点行） |
| 临界区长度 | 跨请求、跨分钟 | 短、全在一条事务内 |
| 冲突后能否自动重试 | 能（重算后重试） | 不能（锁本身就意味着排队） |
| 用户体验 | 需要"别人改过了"的提示 | 表现为等待，不是报错 |

重试的关键是**重放意图，不是重放动作**：重新读取最新状态，再基于它重新计算。把旧属性直接再 `save` 一次，等于把别人的修改覆盖掉——那正是你要避免的事。

```ruby
def transfer_with_retry(from_id, to_id, amount, attempts: 3)
  attempts.times do |i|
    begin
      return Account.transaction do
        from = Account.lock.find(from_id)   # 悲观：热点行直接排队
        to   = Account.lock.find(to_id)
        raise InsufficientFunds if from.balance < amount
        from.balance -= amount
        to.balance   += amount
        from.save!
        to.save!
        [from, to]
      end
    rescue ActiveRecord::StaleObjectError, ActiveRecord::Deadlocked
      raise if i == attempts - 1
      sleep(0.05 * (2**i))                  # 指数退避，避免同步重撞
    end
  end
end
```

顺带一提：`sleep` 放在事务外（上面的写法在 `rescue` 里，此时事务已回滚），否则等于在持锁期间睡觉。

<details markdown="1">
<summary>English</summary>

Choose optimistic when conflicts are rare, the critical section spans requests, and you can recompute-and-retry; choose pessimistic when the row is hot and the critical section fits inside one short transaction (the cost shows up as waiting rather than an error).

The key to retrying is **replay the intent, not the action**: reload the current state and recompute from it. Re-saving the stale attributes overwrites the other writer — exactly what you were preventing. In the sample above, `sleep` sits in the `rescue` (transaction already rolled back); sleeping inside the critical section means sleeping while holding the lock.

</details>

## 要做什么

| 场景 | 动作 |
| --- | --- |
| 有编辑表单的表 | 加 `lock_version` 整型列（默认 0、非空），并放进 hidden field |
| 收到 `StaleObjectError` | 返回 409 + 重新加载后的表单，或按意图重算重试；别静默重试覆盖 |
| 用 `update_all` / `counter_cache` 改同一批数据 | 知道它们不吃锁；需要保护时改成"锁行 + 实例保存"或加约束 |
| 热点行（余额、库存） | `with_lock`，临界区只放数据库操作 |
| 一次要改多行且它们之间有约束 | 锁父行 / advisory lock / 唯一索引三选一 |
| 本地用 SQLite 测并发 | 别信——把并发测试跑在 Postgres 上 |

<details markdown="1">
<summary>English</summary>

| Situation | Action |
| --- | --- |
| A table with an edit form | Add `lock_version` (integer, default 0, not null) and post it in a hidden field |
| Receiving `StaleObjectError` | Return 409 with a reloaded form, or recompute and retry by intent — never silently overwrite |
| `update_all` / `counter_cache` on the same data | Know they ignore locking; use "lock the row, save the instance" or a constraint |
| Hot rows (balance, stock) | `with_lock`, with only database work inside |
| Several rows with an invariant between them | Lock the parent, use an advisory lock, or add a unique index |
| Testing concurrency on SQLite locally | Don't — run those tests on Postgres |

</details>

## 参考

- Martin Fowler, PoEAA — [Optimistic Offline Lock](https://martinfowler.com/eaaCatalog/optimisticOfflineLock.html)、[Pessimistic Offline Lock](https://martinfowler.com/eaaCatalog/pessimisticOfflineLock.html)、[Implicit Lock](https://martinfowler.com/eaaCatalog/implicitLock.html)、[Coarse-Grained Lock](https://martinfowler.com/eaaCatalog/coarseGrainedLock.html)。
- Rails Guides，*Active Record Query Interface · Locking Records for Update*（`with_lock` 与 `lock` 的官方说明）。
- 本机源码：`activerecord` 8.1.3。

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activerecord/lib/active_record/locking/optimistic.rb` | L43 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/locking/optimistic.rb#L43) |
| `activerecord/lib/active_record/locking/optimistic.rb` | L63-L70 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/locking/optimistic.rb#L63-L70) |
| `activerecord/lib/active_record/locking/optimistic.rb` | L87-L90 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/locking/optimistic.rb#L87-L90) |
| `activerecord/lib/active_record/locking/optimistic.rb` | L89-L95 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/locking/optimistic.rb#L89-L95) |
| `activerecord/lib/active_record/locking/optimistic.rb` | L92-L125 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/locking/optimistic.rb#L92-L125) |
| `activerecord/lib/active_record/locking/optimistic.rb` | L95-L125 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/locking/optimistic.rb#L95-L125) |
| `activerecord/lib/active_record/locking/optimistic.rb` | L104-L109 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/locking/optimistic.rb#L104-L109) |
| `activerecord/lib/active_record/locking/optimistic.rb` | L131-L136 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/locking/optimistic.rb#L131-L136) |
| `activerecord/lib/active_record/counter_cache.rb` | L140 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/counter_cache.rb#L140) |
| `activerecord/lib/active_record/counter_cache.rb` | L173 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/counter_cache.rb#L173) |
| `activerecord/lib/active_record/locking/pessimistic.rb` | L69-L90 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/locking/pessimistic.rb#L69-L90) |
| `activerecord/lib/active_record/locking/pessimistic.rb` | L71-L82 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/locking/pessimistic.rb#L71-L82) |
| `activerecord/lib/active_record/locking/pessimistic.rb` | L97-L105 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/locking/pessimistic.rb#L97-L105) |
| `activerecord/lib/active_record/relation.rb` | L598 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/relation.rb#L598) |

<!-- source-index:end -->
