---
title: "Rails 的 Active Record 省掉了什么：Unit of Work 与 Identity Map 的缺席"
date: 2026-12-14 07:30:00 -0600
categories: [rails, internals]
tags: [rails, active-record, poeaa, unit-of-work, identity-map, data-mapper, sqlalchemy, django]
description: >-
  Martin Fowler 的 PoEAA 把持久化拆成四个可组合的模式，Rails 只实现了两个。少了 Identity Map，
  同一行会变成两个互不相干的对象；少了 Unit of Work，每个 save 自带一个事务而不是一个业务事务。
  本文对着 activerecord 8.1.3 的源码看这两处缺席分别买到了什么、要在哪里自己补。
---

> 素材：Martin Fowler，*Patterns of Enterprise Application Architecture* 目录页（[eaaCatalog](https://martinfowler.com/eaaCatalog/)，2003）：
> [Active Record](https://martinfowler.com/eaaCatalog/activeRecord.html)、[Data Mapper](https://martinfowler.com/eaaCatalog/dataMapper.html)、
> [Unit of Work](https://martinfowler.com/eaaCatalog/unitOfWork.html)、[Identity Map](https://martinfowler.com/eaaCatalog/identityMap.html)。
> 源码对照：`rails/rails` **v8.1.3**（本机 activerecord 8.1.3）。

PoEAA 有个容易被忽略的性质：它不是一套设计方法，而是**一张组合表**。同一批模式，不同框架挑不同的子集，
每一种挑法都换走了别的东西。Rails 挑了 Active Record（行对象自带持久化），代价是省掉了两个本该配套的模式——
**Unit of Work** 和 **Identity Map**。这两个词在 Rails 社区几乎不说，但它们恰好解释了两个最常见的困惑：
"为什么我查了两次，改了一个另一个没变"和"为什么两个模型要一起改时事务没生效"。

先把四个模式的定义摆在一起，不翻译走样：

| 模式 | PoEAA 的定义（意译） | Rails | Django ORM | SQLAlchemy |
| --- | --- | --- | --- | --- |
| **Active Record** | 包住表里一行的对象，封装数据库访问，并在这份数据上挂领域逻辑 | ✅ 默认 | ✅ 默认 | ✗（声明式，但不是 AR 语义） |
| **Data Mapper** | 一层映射器在对象与数据库之间搬运数据，同时让两者互不知道对方 | ✗ | ✗ | ✅ |
| **Unit of Work** | 维护"本次业务事务影响到的对象"清单，统一安排写库与并发冲突的处理 | ⚠️ 降级为"每个 save 一个事务" | ⚠️ 同（或 `ATOMIC_REQUESTS` 整体包一层） | ✅ `Session` |
| **Identity Map** | 保证同一行只被加载成一个对象，之后都从这张表里取 | ✗ | ✗ | ✅ |

<details markdown="1">
<summary>English</summary>

PoEAA has an underrated property: it is not a design method, it is a **combination table**. The same set of patterns, with each framework picking a different subset — and every choice takes something away. Rails picked Active Record (a row object that knows how to persist itself), and the price is that it dropped the two patterns that normally come with it: **Unit of Work** and **Identity Map**. Neither word is common in Rails circles, yet together they explain the two most frequent confusions: "I loaded it twice, changed one, and the other didn't change", and "I changed two models together but the transaction didn't cover it".

| Pattern | PoEAA's definition (paraphrased) | Rails | Django ORM | SQLAlchemy |
| --- | --- | --- | --- | --- |
| **Active Record** | An object wrapping a table row, encapsulating DB access, with domain logic on that data | ✅ default | ✅ default | ✗ (declarative, but not AR semantics) |
| **Data Mapper** | A mapper layer moving data between objects and the DB, keeping both ignorant of each other | ✗ | ✗ | ✅ |
| **Unit of Work** | Keeps the list of objects a business transaction touched and coordinates writes and concurrency | ⚠️ degraded to "one transaction per save" | ⚠️ same (or `ATOMIC_REQUESTS` wrapping a request) | ✅ `Session` |
| **Identity Map** | Each row is loaded once into one object; later references come from that map | ✗ | ✗ | ✅ |

</details>

## TL;DR

- Active Record 的隐含契约是：**对象就是那一行**。所以 Rails 不需要 Identity Map——它压根不承诺"同一行一个对象"。
- `instantiate` 每调用一次就 `klass.allocate` 一个新对象：`activerecord/lib/active_record/persistence.rb:100-103`、`activerecord/lib/active_record/persistence.rb:311-315`。两个 `User.find(1)` 是**两个对象**。
- 但 `==` / `eql?` / `hash` 按"类 + 主键"比较（`activerecord/lib/active_record/core.rb:632-645`），所以它们是"相等但不同"——`Set`、`uniq`、`include?` 都对，内存状态各自独立。
- `save` 自带一个事务，已经开着就 join：`activerecord/lib/active_record/transactions.rb:428-444`。**跨模型的不变量必须自己写 `Model.transaction`**，因为 AR 没有"业务事务"这个概念。
- `after_commit`（`activerecord/lib/active_record/transactions.rb:285`）是唯一的提交后钩子；它存在本身就说明"提交时刻"是框架额外维护的东西，而不是你自然拥有的东西。
- 脏跟踪只是**单行版的 Unit of Work**：`changes` / `changed?` / `changes_applied`（`activemodel/lib/active_model/dirty.rb:353`、`activemodel/lib/active_model/dirty.rb:286`、`activemodel/lib/active_model/dirty.rb:272`），管得住一行，管不了"这一组对象一起提交"。

<details markdown="1">
<summary>English</summary>

- The implicit contract of Active Record is **the object is the row**. That is why Rails needs no Identity Map — it never promises one object per row.
- Every `instantiate` call allocates: `activerecord/lib/active_record/persistence.rb:100-103`, `activerecord/lib/active_record/persistence.rb:311-315`. Two `User.find(1)` calls give **two objects**.
- But `==` / `eql?` / `hash` compare class plus primary key (`activerecord/lib/active_record/core.rb:632-645`), so they are *equal but distinct* — `Set`, `uniq`, `include?` behave, in-memory state does not.
- `save` opens a transaction, joining an existing one (`activerecord/lib/active_record/transactions.rb:428-444`). **Multi-model invariants need an explicit `Model.transaction`**, because AR has no notion of a business transaction.
- `after_commit` (`activerecord/lib/active_record/transactions.rb:285`) is the only post-commit hook, and its existence is the tell: the commit boundary is something the framework tracks for you, not something you naturally have.
- Dirty tracking is a **single-row Unit of Work**: `changes` / `changed?` / `changes_applied` (`activemodel/lib/active_model/dirty.rb:353`、`activemodel/lib/active_model/dirty.rb:286`、`activemodel/lib/active_model/dirty.rb:272`). It manages one row, not a set of objects committed together.

</details>

## 一、Identity Map 缺席：相等，但不是同一个

Identity Map 的承诺只有一句：同一行只加载一次，之后所有引用都拿到同一个对象。Rails 不做这件事，源码里也很直白：

```ruby
# activerecord/lib/active_record/persistence.rb:100-103
def instantiate(attributes, column_types = {}, &block)
  klass = discriminate_class_for_record(attributes)
  instantiate_instance_of(klass, attributes, column_types, &block)
end

# :311-315
def instantiate_instance_of(klass, attributes, column_types = {}, &block)
  attributes = klass.attributes_builder.build_from_database(attributes, column_types)
  klass.allocate.init_with_attributes(attributes, &block)
end
```

没有缓存、没有查表，`allocate` 一次就是一个新对象。这带来三个后果，每个都能在生产里撞到：

**1. 两份内存状态。** `a = User.find(1); b = User.find(1); a.name = "x"` —— `b.name` 还是旧值。如果 `b` 也 `save`，数据库里最终是谁，取决于谁后写（这正好是下一篇文章要讲的丢失更新）。

**2. 集合操作反而是对的。** 因为 `==` 按主键比较：

```ruby
# activerecord/lib/active_record/core.rb:632-638
def ==(comparison_object)
  super ||
    comparison_object.instance_of?(self.class) &&
    primary_key_values_present? &&
    comparison_object.id == id
end
alias :eql? :==
```

所以 `[User.find(1), User.find(2)] & [User.find(1)]` 能正常工作（注释里就是这么写的），`hash` 也按 id 走（`activerecord/lib/active_record/core.rb:642-645`）。**"按值相等"被保留了，"按身份同一"被放弃了**——这是个刻意的取舍：AR 把 identity 让给了数据库主键，而不是内存地址。

**3. 想恢复 Identity Map 的语义，得自己划范围。** 一个请求内缓存一份 `Hash[id, record]` 是可以的，但你必须回答一个问题：失效点在哪（同一个请求里 `update_all` 之后呢？）。Rails 3.1 曾经有过实验性的 `ActiveRecord::IdentityMap`，3.2 就删掉了——不是因为写不出来，而是因为**在"对象即行"的模型里，它带来的收益小于它带来的陈旧读**。

对照一下另一边的代价：SQLAlchemy 的 `Session` 就是 Unit of Work + Identity Map，`session.get(User, 1)` 两次拿到同一对象；于是它必须额外提供 `expire_on_commit`（提交后让对象过期，下次访问重查）来避免读到陈旧数据。**同一个问题的两种解法，各有各的意外。**

<details markdown="1">
<summary>English</summary>

Identity Map promises one thing: each row loads once, and every later reference gets that same object. Rails doesn't do it, and the source is blunt about it — `instantiate` delegates to `instantiate_instance_of`, which does `klass.allocate.init_with_attributes(...)` (`activerecord/lib/active_record/persistence.rb:100-103`, `activerecord/lib/active_record/persistence.rb:311-315`). No cache, no lookup; every call is a new object. Three consequences, all reachable in production:

**1. Two in-memory states.** `a = User.find(1); b = User.find(1); a.name = "x"` leaves `b.name` stale; if `b` also saves, the last writer wins.

**2. Set operations still work.** Because `==` compares class plus primary key (`activerecord/lib/active_record/core.rb:632-638`, `eql?` aliased, `hash` at `activerecord/lib/active_record/core.rb:642-645`). Value equality is kept; identity is given up — deliberately: AR hands identity to the database key rather than to the memory address.

**3. You can reintroduce the semantics, but you must scope them.** A per-request `Hash[id, record]` is fine, provided you can answer where it invalidates (`update_all` mid-request?). Rails 3.1 shipped an experimental `ActiveRecord::IdentityMap`; 3.2 removed it — not because it couldn't be written, but because in an "object is the row" model the stale reads outweighed the gains.

For contrast, SQLAlchemy's `Session` is Unit of Work plus Identity Map, so `session.get(User, 1)` twice returns one object — and it must add `expire_on_commit` so you don't read stale state. Same problem, two solutions, two sets of surprises.

</details>

## 二、Unit of Work 缺席：每个 save 一个事务

Unit of Work 的承诺是：一个**业务事务**里改了一组对象，最后统一写库，冲突也统一处理。Rails 没有这一层，它把粒度降到了单个记录：

```ruby
# activerecord/lib/active_record/transactions.rb:428-444
def with_transaction_returning_status
  self.class.with_connection do |connection|
    connection.pool.with_pool_transaction_isolation_level(...) do
      status = nil
      ensure_finalize = !connection.transaction_open?

      connection.transaction do
        add_to_transaction(ensure_finalize || has_transactional_callbacks?)
        remember_transaction_record_state
        status = yield
        raise ActiveRecord::Rollback unless status
      end
      ...
```

`save` 走这里：**每次保存自己开一个事务；如果外面已经开着事务，就 join 进去**，而不是新建一个。这条规则派生出一个几乎所有 Rails 项目都会踩的坑：

- 你在 controller 里写了 `a.save; b.save`，两个模型之间**没有原子性**。要么显式 `Model.transaction do ... end`，要么接受中间态。
- 你以为嵌套 `transaction` 是"子事务"，其实默认是 join；要真正的子事务（能单独回滚）必须 `requires_new: true`，它会开 savepoint（`activerecord/lib/active_record/connection_adapters/abstract/database_statements.rb:284-295`）。
- 提交时刻是框架的：所以才有 `after_commit`（`activerecord/lib/active_record/transactions.rb:285`）。在 `after_commit` 之前发的消息、推的队列任务，都可能对应一个最终回滚的事务——这不是回调设计得不好，而是"业务事务"这一层不存在。

脏跟踪是同一件事的缩影。`changes` 记的是**这一行**从上次 `save` 到现在的差异（`activemodel/lib/active_model/dirty.rb:353`），`changes_applied` 在保存后把差异归档（`activemodel/lib/active_model/dirty.rb:272`），`changed?` 是"有未提交变更吗"（`activemodel/lib/active_model/dirty.rb:286`）——一个完美的、单行的 Unit of Work。它不会告诉你"这一整组对象要不要一起提交"。

<details markdown="1">
<summary>English</summary>

Unit of Work promises: within one **business transaction**, a set of changed objects is written together and conflicts are resolved together. Rails has no such layer; its granularity is one record — `save` goes through `with_transaction_returning_status` (`activerecord/lib/active_record/transactions.rb:428-444`), which opens a transaction **or joins an already-open one**, and never starts a second one. Consequences every Rails codebase meets:

- `a.save; b.save` in a controller has **no atomicity** between the two models. Write `Model.transaction do ... end`, or accept the intermediate state.
- A nested `transaction` joins by default; a real sub-transaction (independently rollbackable) needs `requires_new: true`, which opens a savepoint (`activerecord/lib/active_record/connection_adapters/abstract/database_statements.rb:284-295`).
- The commit moment belongs to the framework — hence `after_commit` (`activerecord/lib/active_record/transactions.rb:285`). Anything enqueued or published before it may belong to a transaction that later rolls back. That is not a badly designed callback, it is the absence of a business-transaction layer.

Dirty tracking is the same story in miniature: `changes` records this row's diff since the last save (`activemodel/lib/active_model/dirty.rb:353`), `changes_applied` archives it (`activemodel/lib/active_model/dirty.rb:272`), `changed?` asks whether anything is pending (`activemodel/lib/active_model/dirty.rb:286`). A perfect Unit of Work — of one row. It cannot tell you whether a *set* of objects should commit together.

</details>

## 三、什么时候该把这层补回来

不是所有项目都需要。判据是**代价出现的位置**，不是"架构纯洁度"：

| 症状 | 说明缺的是什么 | 最小补法 |
| --- | --- | --- |
| 两个 `find` 的对象状态打架 | Identity Map | 请求内显式缓存 + 明确失效点；或改成"只在一处加载" |
| controller 里多个 `save` 中间失败留下半个状态 | Unit of Work | `Model.transaction { }`；把用例收进一个 service |
| 领域逻辑被 schema 绑死、测试只能连库 | Data Mapper | 先把计算部分抽成不碰 AR 的 PORO；重到一定程度再上 ROM / Sequel |
| 换个数据源（另一套库/外部 API）很痛 | Repository | query object + 只读对象；只给真正会被替换的聚合做 |

代价也要说清：**Data Mapper 换来的是自由度，付出的是映射层**——双份模型、加载策略（N+1 换了个地方出现）、丢掉 `where` 链的表达力。Rails 的 Active Record 之所以赢，是因为 80% 的 CRUD 场景里，映射层的成本高于收益。

<details markdown="1">
<summary>English</summary>

Not every project needs this layer back. The criterion is **where the cost shows up**, not architectural purity:

| Symptom | What's missing | Minimal fix |
| --- | --- | --- |
| Two loaded objects disagree | Identity Map | Explicit per-request cache with a stated invalidation point, or load in one place only |
| Partial state when the second `save` fails | Unit of Work | `Model.transaction { }`, and move the use case into one service |
| Domain logic welded to the schema; tests need a DB | Data Mapper | Extract the calculation into a PORO first; only go to ROM/Sequel when it really hurts |
| Swapping the data source is painful | Repository | Query object plus read-only structs, only for aggregates that will actually be swapped |

State the price too: **Data Mapper buys freedom and costs you a mapping layer** — two models, loading strategy (N+1 simply moves), and less expressive querying. Active Record wins because in CRUD-shaped code the mapper costs more than it returns.

</details>

## 要做什么

| 场景 | 动作 |
| --- | --- |
| 一个用例改多个模型 | 用 `Model.transaction` 显式划界，别指望两次 `save` 原子 |
| 需要"子事务能单独回滚" | `transaction(requires_new: true)`，并知道它会开 savepoint |
| 在 `after_commit` 里发消息/投任务 | 才安全；在 `after_save` 里做外部副作用迟早出事故 |
| 同一行在一个请求里被读两次 | 要么只读一次，要么明确"这两个对象是两份状态" |
| 想引入 Repository/Data Mapper | 先只抽**计算**，不抽持久化；等真的需要换源再抽 |
| 用 `update_all` / `update_counters` | 记得它绕过模型实例与回调，也绕过乐观锁（见[下一篇](/posts/rails-offline-locking/)） |

<details markdown="1">
<summary>English</summary>

| Situation | Action |
| --- | --- |
| One use case touches several models | Scope it with `Model.transaction`; two `save`s are not atomic |
| A sub-transaction must roll back independently | `transaction(requires_new: true)` and know it opens a savepoint |
| Publishing or enqueuing after a write | Only in `after_commit`; external side effects in `after_save` eventually bite |
| The same row loaded twice in a request | Load once, or accept that the two objects are two states |
| Considering Repository/Data Mapper | Extract **computation** first, persistence later; only swap when a source really changes |
| Using `update_all` / `update_counters` | Remember they bypass instances, callbacks and optimistic locking (see [the next post](/posts/rails-offline-locking/)) |

</details>

## 参考

- Martin Fowler, *Patterns of Enterprise Application Architecture* — [catalog](https://martinfowler.com/eaaCatalog/)： [Active Record](https://martinfowler.com/eaaCatalog/activeRecord.html)、[Data Mapper](https://martinfowler.com/eaaCatalog/dataMapper.html)、[Unit of Work](https://martinfowler.com/eaaCatalog/unitOfWork.html)、[Identity Map](https://martinfowler.com/eaaCatalog/identityMap.html)、[Lazy Load](https://martinfowler.com/eaaCatalog/lazyLoad.html)。
- [Anemic Domain Model](https://martinfowler.com/bliki/AnemicDomainModel.html)，2003-11-25：判"fat model"还是"贫血"的那一篇。
- 本机源码：`activerecord` 8.1.3、`activemodel` 8.1.3。

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activerecord/lib/active_record/persistence.rb` | L100-L103 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/persistence.rb#L100-L103) |
| `activerecord/lib/active_record/persistence.rb` | L311-L315 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/persistence.rb#L311-L315) |
| `activerecord/lib/active_record/core.rb` | L632-L638 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/core.rb#L632-L638) |
| `activerecord/lib/active_record/core.rb` | L632-L645 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/core.rb#L632-L645) |
| `activerecord/lib/active_record/core.rb` | L642-L645 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/core.rb#L642-L645) |
| `activerecord/lib/active_record/transactions.rb` | L285 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/transactions.rb#L285) |
| `activerecord/lib/active_record/transactions.rb` | L428-L444 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/transactions.rb#L428-L444) |
| `activemodel/lib/active_model/dirty.rb` | L272 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/dirty.rb#L272) |
| `activemodel/lib/active_model/dirty.rb` | L286 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/dirty.rb#L286) |
| `activemodel/lib/active_model/dirty.rb` | L353 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/dirty.rb#L353) |
| `activerecord/lib/active_record/connection_adapters/abstract/database_statements.rb` | L284-L295 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/connection_adapters/abstract/database_statements.rb#L284-L295) |

<!-- source-index:end -->
