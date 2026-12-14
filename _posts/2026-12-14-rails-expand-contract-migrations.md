---
title: "Expand/Contract：把 Parallel Change 用在 Rails 迁移上"
date: 2026-12-14 07:40:00 -0600
categories: [engineering, process]
tags: [rails, migrations, zero-downtime, parallel-change, expand-contract, strong-migrations, postgresql, schema]
description: >-
  改 schema 的难点不是写 ALTER TABLE，而是"部署过程中，新旧代码与新旧数据同时存在"。Fowler 的 Parallel Change
  把它拆成 expand → migrate → contract 三步；本文把这三步落到 Rails 的具体动作上：可空加列、
  concurrently 建索引、in_batches 回填、change_column_null 收口，以及删除顺序为什么不能反。
---

> 素材：Martin Fowler — [Parallel Change](https://martinfowler.com/bliki/ParallelChange.html)（2014-05-13）、
> [Evolutionary Database Design](https://martinfowler.com/articles/evodb.html)（2003）、
> [Branch by Abstraction](https://martinfowler.com/bliki/BranchByAbstraction.html)（2014-01-07）。
> 源码对照：`rails/rails` **v8.1.3**。

先把问题说准：`ALTER TABLE` 很少是难点，**同时存在两代代码和两代数据的那几分钟**才是难点。滚动发布时，
旧进程还在跑旧查询、新进程跑新查询，数据库只有一份。所以任何"一次性改完"的迁移，都等于要求所有进程
在同一瞬间切换——而这正是滚动发布要避免的事。

Parallel Change 的思路是把这个瞬间拆成一段时间：

```
expand  →  migrate  →  contract
加新东西   双写/回填/校验   删旧东西
```

三步各自有"必须仍然能工作"的对象：expand 之后旧代码仍然正确；migrate 期间两代代码都能跑；contract 之后
才允许旧代码消失。**顺序反了，就会出现"代码已上线、数据还没回填"或"列已删、旧容器还在发版"的窗口。**

<details markdown="1">
<summary>English</summary>

The problem isn't `ALTER TABLE`; it is **the minutes when two generations of code and two generations of data coexist**. During a rolling deploy the old processes still run old queries while the new ones run new queries, against one database. So any all-at-once migration demands that every process switch in the same instant — precisely what rolling deploys avoid.

Parallel Change turns that instant into an interval: **expand → migrate → contract**. Each step has something that must keep working: after expand, old code is still correct; during migrate, both generations run; only after contract may old code disappear. Reverse the order and you get windows like "code shipped, data not backfilled" or "column dropped, old container still deploying".

</details>

## TL;DR

- 三种改法里，只有一种能滚动发布：**加列**（安全）→ **改语义**（要 expand/contract）→ **删列 / 改类型 / rename**（先让旧代码消失）。
- 加列永远**可空**、不设默认（大表上的 `DEFAULT` 在 PG 11+ 是元数据操作，但旧版本会重写表）；NOT NULL 留到最后用 `change_column_null` 收口。
- 索引必须 `algorithm: :concurrently`，而它不能在事务里跑：迁移里加 `disable_ddl_transaction!`（`activerecord/lib/active_record/migration.rb:735`）。
- 回填不是迁移：用 `in_batches`（`activerecord/lib/active_record/relation/batches.rb:259`）分批、可重入、可中断，跑在后台任务里；迁移只负责 DDL。
- 收尾顺序：**先切读 → 再停双写 → 最后删列**。删列时还要确认没有旧版本容器在跑。
- `rename_column` 是最容易上钩的陷阱：它在数据库里是一次原子操作，在发布过程中却是一次断裂。

<details markdown="1">
<summary>English</summary>

- Of the three kinds of change, only one is rolling-deploy-safe: **add a column** (safe) → **change semantics** (needs expand/contract) → **drop / retype / rename** (only after old code is gone).
- A new column is always **nullable, no default** (on PG 11+ a constant `DEFAULT` is metadata-only, but older versions rewrite the table); `NOT NULL` comes last via `change_column_null`.
- Indexes need `algorithm: :concurrently`, which cannot run inside a transaction: add `disable_ddl_transaction!` (`activerecord/lib/active_record/migration.rb:735`).
- Backfill is not a migration: use `in_batches` (`activerecord/lib/active_record/relation/batches.rb:259`), batched, idempotent, resumable, in a background job. Migrations do DDL only.
- Teardown order: **switch reads → stop dual writes → drop the column**, and only when no old container is deploying.
- `rename_column` is the easiest trap: atomic in the database, a rupture during a deploy.

</details>

## 一、expand：加，但只加"能共存"的东西

| 动作 | 做法 | 为什么 |
| --- | --- | --- |
| 加列 | `add_column :orders, :state, :string`（可空、无默认） | 旧代码 `INSERT` 不带它也不会失败 |
| 加索引 | 单独一个迁移：`disable_ddl_transaction!` + `add_index ..., algorithm: :concurrently` | 普通 `CREATE INDEX` 会持写锁，`CONCURRENTLY` 不能进事务 |
| 加表 | 直接建，不受影响 | 新表没有旧写入者 |
| 加 NOT NULL 约束 | **不做**，留到 contract | 新代码还没写满，约束会立刻拦下旧代码的 `INSERT` |
| 改类型 / rename / 删 | **不做** | 见 contract |

```ruby
# db/migrate/20261214000001_add_state_to_orders.rb
class AddStateToOrders < ActiveRecord::Migration[8.1]
  def change
    add_column :orders, :state, :string
  end
end

# db/migrate/20261214000002_add_index_orders_state.rb
class AddIndexOrdersState < ActiveRecord::Migration[8.1]
  disable_ddl_transaction!          # CONCURRENTLY 不能包在事务里

  def change
    add_index :orders, :state, algorithm: :concurrently
  end
end
```

一个容易忽略的前提：**`change` 里的 `disable_ddl_transaction!` 让迁移不可回滚**。这类迁移要自己写 `up` / `down`，否则回滚时你只剩一个空动作。

<details markdown="1">
<summary>English</summary>

Expand only adds things that can coexist: a nullable column with no default (old code's `INSERT` omits it and still succeeds), an index built concurrently in its own migration with `disable_ddl_transaction!` (a plain `CREATE INDEX` takes a write lock, and `CONCURRENTLY` cannot run in a transaction), a new table (no old writers). No `NOT NULL` yet — new code hasn't backfilled, so the constraint would immediately reject old `INSERT`s. No retype, rename or drop; those belong to contract.

Note the price: `disable_ddl_transaction!` makes a `change` migration non-reversible, so write explicit `up`/`down` — otherwise your rollback is a no-op.

</details>

## 二、migrate：双写、回填、校验

这一段是新旧并存的主动作，三个动作可以并行推进，但**每一步都必须能停在下一次部署之前**。

**1. 双写。** 新代码同时写新旧两边，读仍然读旧的。写在哪里取决于你有多少入口：

```ruby
# 最小侵入：模型的写入口统一走一个地方
class Order < ApplicationRecord
  before_save :sync_state

  private
  def sync_state
    self.state_legacy = state  # 旧列；读侧仍然是 state_legacy
  end
end
```

回调的代价是隐式、容易漏（`update_all`、`upsert_all` 都绕过回调），所以更好的位置是**服务层**：所有写订单的路径都经过同一个方法。

**2. 回填。** 分批、幂等、可中断：

```ruby
class BackfillOrderStateJob < ApplicationJob
  def perform(cursor = nil)
    scope = Order.where(state: nil).order(:id)
    scope = scope.where("id > ?", cursor) if cursor

    scope.in_batches(of: 1_000) do |batch|
      batch.update_all("state = state_legacy")     # 纯 SQL，快；绕过回调，这正是想要的
      cursor = batch.maximum(:id)
      Rails.cache.write("backfill:cursor", cursor) # 记进度，断了能续
      sleep 0.05                                   # 给主库留呼吸时间
    end
  end
end
```

`in_batches` 默认 1000 条一批（`activerecord/lib/active_record/relation/batches.rb:259`）。两个细节：`update_all` 里**不要写会变的列**（`updated_at` 是否要动取决于语义，回填不是业务事件）；**幂等**是硬要求，重跑不能产生副作用。

**3. 校验。** 回填完成的判据不是"跑完了"，而是"没有反例"：

```ruby
# 一致性抽样：两列应当处处相等
mismatch = Order.where("state IS DISTINCT FROM state_legacy").count
raise "backfill incomplete: #{mismatch}" if mismatch.positive?
```

<details markdown="1">
<summary>English</summary>

Three actions, any of which must be able to stop before the next deploy. **Dual write**: new code writes both sides, reads still come from the old column. Put it in the service layer rather than a callback — callbacks are implicit and `update_all`/`upsert_all` silently skip them. **Backfill**: batched (`in_batches`, default 1,000 at `activerecord/lib/active_record/relation/batches.rb:259`), idempotent, resumable, in a background job, with a progress cursor and a small sleep to leave the primary room; `update_all` per batch is right here (it skips callbacks, which is what you want). **Verify**: the backfill is done when there are no counterexamples — `state IS DISTINCT FROM state_legacy` must be zero, not "the job finished".

</details>

## 三、contract：顺序不能反

| 顺序 | 动作 | 检查 |
| --- | --- | --- |
| 1 | 切读：读新列 | 新旧值一致；读路径无 fallback |
| 2 | 收口约束：`change_column_null :orders, :state, false` | 回填校验为 0 |
| 3 | 停双写，删旧列 | 没有代码引用 `state_legacy`；没有旧容器在跑 |
| 4 | 删旧代码 | 上一步已部署并观察过 |

第 2 步有两种写法。直接设 `NOT NULL` 会全表校验并持锁；大表上先加 `CHECK ... NOT VALID` 再 `VALIDATE CONSTRAINT`（PG）更稳。Rails 的 `change_column_null`（`activerecord/lib/active_record/connection_adapters/abstract/schema_statements.rb:777`）会跑一次 `UPDATE` 再改约束，所以**必须**在回填之后、并且在低峰执行。

第 3 步最容易翻车：你删了列，但还有一台机器跑着上一版镜像，它的查询里带着 `state_legacy`。判据不是"代码里 grep 不到了"，而是**部署完成且回滚窗口已过**。同理，删代码和删列不能同一个发布。

<details markdown="1">
<summary>English</summary>

Switch reads, then tighten the constraint (`change_column_null` at `activerecord/lib/active_record/connection_adapters/abstract/schema_statements.rb:777` runs an `UPDATE` before altering, so it must come after the backfill and off-peak; on large tables prefer `CHECK ... NOT VALID` then `VALIDATE CONSTRAINT`), then stop dual writes and drop the old column, then delete the old code — each in its own deploy. The drop is where this breaks: the column is gone but one host still runs the previous image whose query mentions it. The criterion is not "grep finds no references", it is **the deploy finished and the rollback window has passed**.

</details>

## 四、同一套三步，用在代码与 API 上

Parallel Change 不只属于数据库。它本质上是"任何被多方引用的接口"，所以同一套做法可以平移：

| 场景 | expand | migrate | contract |
| --- | --- | --- | --- |
| 方法改名 | 新增 `new_name`，`old_name` 里 `alias` 或转调 | 调用点逐个切换 | 删 `old_name` |
| API 字段改名 | 响应同时输出两个字段 | 客户端切换；统计旧字段的读取量 | 停旧字段 |
| 参数改名 | 同时接受两个参数名 | 记录旧参数的使用量 | 拒绝旧参数 |
| 抽象替换 | 引入 seam（[Branch by Abstraction](https://martinfowler.com/bliki/BranchByAbstraction.html)） | 两个实现并存，按开关切换 | 删旧实现 |

这里的关键不是技术，而是**观测**：没有"旧接口还有多少调用"的度量，contract 就只能靠猜。字段和参数要统计使用量，抽象要有开关，删代码之前先确认计数归零。

<details markdown="1">
<summary>English</summary>

Parallel Change belongs to any interface with multiple callers, not just the database: add `new_name` with `old_name` aliased, migrate call sites, then delete; emit both API fields, migrate clients while counting reads of the old one, then stop; accept both parameter spellings, measure, then reject the old one; introduce a seam (`Branch by Abstraction`), run both implementations behind a switch, then remove one. The hard part is **observability**: without a count of remaining old callers, contract is guesswork.

</details>

## 五、反面清单

| 反模式 | 为什么坏 | 改成 |
| --- | --- | --- |
| 迁移里跑业务逻辑 / 调模型 | 迁移执行时的模型类是"今天的代码"，历史迁移会随重构失效 | 迁移只做 DDL；数据用 SQL 或独立任务 |
| 在事务里跑大回填 | 长事务、锁、WAL 膨胀、阻塞 vacuum | `in_batches` + 后台任务 |
| `change_column` 改类型（PG 上常见） | 往往重写整表并持写锁 | 加新列 → 双写 → 回填 → 切读 → 删旧列 |
| `rename_column` | 数据库里原子，发布中断裂 | 加列 + 双写，或先代码双读再改 |
| 把 `NOT NULL` 和加列写在同一个迁移 | 旧代码立刻插入失败 | 加列可空，回填后再收口 |
| 用 `strong_migrations` 却一路 `safety_assured` | 把护栏拆了 | 一段一段改，让它在 CI 里挡你 |

`strong_migrations` 值得单独提一句：它把上面这些判断变成了 CI 里的报错（`change_column_null` 之前的 `[[:col, nil]]` 写法、非并发索引、危险的 `remove_column` 等）。正确用法不是绕过它，而是**让它逼你把一次改完拆成几步**——它其实就是在自动化 Parallel Change 的检查。

<details markdown="1">
<summary>English</summary>

Business logic inside migrations rots, because the model class it calls is *today's* code; migrations do DDL only. Large backfills inside a transaction mean long locks and WAL bloat — batch them in a job. `change_column` on a type change often rewrites the table under a write lock — add a column instead. `rename_column` is atomic in the database and a rupture in a deploy. `NOT NULL` in the same migration as the new column rejects old `INSERT`s. And `strong_migrations` exists to force the split: use it to make CI demand Parallel Change, not to `safety_assured` your way past it.

</details>

## 要做什么

| 场景 | 动作 |
| --- | --- |
| 要给大表加列 | 可空、无默认；NOT NULL 留到最后 |
| 要加索引 | 独立迁移 + `disable_ddl_transaction!` + `algorithm: :concurrently`，并手写 `up`/`down` |
| 要改名或改类型 | 加新 → 双写 → 回填 → 切读 → 删旧；不要 `rename_column` |
| 回填 | 独立 job、`in_batches` 1000、记 cursor、幂等、限速 |
| 判断"能不能删旧列" | 部署完成 + 回滚窗口过了 + 旧引用计数为 0 |
| 已有 `strong_migrations` 报错 | 把它当成"该拆成几步"的提示，而不是要压制的噪音 |

<details markdown="1">
<summary>English</summary>

| Situation | Action |
| --- | --- |
| Adding a column to a large table | Nullable, no default; `NOT NULL` last |
| Adding an index | Separate migration + `disable_ddl_transaction!` + `algorithm: :concurrently`, with explicit `up`/`down` |
| Renaming or retyping | Add new → dual write → backfill → switch reads → drop old; never `rename_column` |
| Backfilling | Dedicated job, `in_batches` at 1,000, cursor, idempotent, rate-limited |
| Deciding the old column can go | Deploy finished + rollback window passed + zero references |
| `strong_migrations` complains | Read it as "split this into steps", not as noise to suppress |

</details>

## 参考

- Martin Fowler — [Parallel Change](https://martinfowler.com/bliki/ParallelChange.html)（2014-05-13）、[Evolutionary Database Design](https://martinfowler.com/articles/evodb.html)（2003）、[Branch by Abstraction](https://martinfowler.com/bliki/BranchByAbstraction.html)（2014-01-07）、[Patterns of Legacy Displacement](https://martinfowler.com/articles/patterns-legacy-displacement/)（2024-03-05 更新）。
- Rails Guides，*Active Record Migrations*（`disable_ddl_transaction!`、`change_column_null`）。
- `strong_migrations`（ankane）——把上述判据变成 CI 检查。
- 本机源码：`activerecord` 8.1.3。

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activerecord/lib/active_record/migration.rb` | L735 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/migration.rb#L735) |
| `activerecord/lib/active_record/relation/batches.rb` | L259 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/relation/batches.rb#L259) |
| `activerecord/lib/active_record/connection_adapters/abstract/schema_statements.rb` | L777 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract/schema_statements.rb#L777) |

<!-- source-index:end -->
