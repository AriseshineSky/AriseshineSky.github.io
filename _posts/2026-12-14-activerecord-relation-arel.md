---
title: "Relation 与 Arel：一条 where 怎么长成一棵 SQL 树"
date: 2026-12-14 10:05:00 -0600
categories: [rails, internals]
tags: [rails, activerecord, arel, relation, where-clause, query-building]
description: >-
  where 只做分派：空参返回 WhereChain，其余交给 where! → build_where_clause。字符串、括号数组、Hash 各走一条
  分支，最后都塞进不可变的 WhereClause；build_arel 再把 where_clause.ast 交给 Arel。本文拆开这三步，
  并解释 merge 与 + 在对同一列的两次 where 上给出不同结果的原因。
---

> 素材：`activerecord` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[一条 SQL 的完整往返](/posts/activerecord-sql-round-trip/)（本篇是它的第一层展开）、[AttributeSet 与脏检查](/posts/activemodel-attribute-set-dirty/)（结果那一侧）。

把 Active Record 的查询分三层看最清楚：**Relation** 是"还没执行的查询对象"，**WhereClause** 是"条件的不可变集合"，
**Arel** 是"SQL 的 AST 构造器"。三者之间只有一个交接点：`where_clause.ast` 被塞进 `Arel::SelectManager`。
理解这一点，就不会再问"`to_sql` 为什么和执行不一致"——它们走的是同一条 `build_arel`。

## TL;DR

- `where` 只做分派：空参 → `WhereChain`（给 `not`/`associated` 用）；单参且 blank → 原样返回；其余 → `spawn.where!(*args)`。
- `where!` 只做一件事：`self.where_clause += build_where_clause(opts, rest)`——**累加**，不是替换。
- `build_where_clause` 按类型分三支：String（`?` / `:named` / 方括号数组）、Hash（交给 `PredicateBuilder`）、其余（Arel 节点）。
- `WhereClause` 是不可变的：`+` 与 `|` 返回新对象，`merge` 先按列名 `except` 再合并（这就是"同列覆盖"的机制）。
- `build_arel(aliases)` 把每一部分（where/having/limit/order/select/lock…）逐个塞进 `SelectManager`，最后返回 AST。
- `to_sql`、`explain`、真正执行用的都是 `build_arel` 的结果——所以它们不可能不一致。

<details markdown="1">
<summary>English</summary>

Read Active Record queries as three layers: **Relation** is an unexecuted query object, **WhereClause** is an immutable set of predicates, and **Arel** is the SQL AST builder. The only hand-off between them is `where_clause.ast` going into `Arel::SelectManager` — which is why `to_sql` and execution can never disagree: both call `build_arel`.

- `where` only dispatches: no args → `WhereChain`; a single blank arg → self; otherwise `spawn.where!(*args)`.
- `where!` accumulates: `self.where_clause += build_where_clause(opts, rest)`.
- `build_where_clause` branches on type: String (`?`, `:named`, bracket arrays), Hash (via `PredicateBuilder`), or Arel nodes.
- `WhereClause` is immutable; `+` and `|` build new objects, and `merge` does `except` by column first — that's the "same column wins" behaviour.
- `build_arel` feeds each part into a `SelectManager` and returns the AST.

</details>

## 一、where 只是分派

```ruby
# activerecord/lib/active_record/relation/query_methods.rb:1033-1041
def where(*args)
  if args.empty?
    WhereChain.new(spawn)
  elsif args.length == 1 && args.first.blank?
    self
  else
    spawn.where!(*args)
  end
end
```

源码：`activerecord/lib/active_record/relation/query_methods.rb:1033-1041`。

三个分支各有理由：

- `where()` 无参：返回 `WhereChain`，这样 `where.not(...)`、`where.associated(...)` 才有地方落；
- `where(nil)` / `where("")`：返回 self（**不 spawn**），所以链式调用里塞了空值不会让查询对象翻倍；
- 其余：`spawn` 出一个新 Relation（不可变风格），再 `where!` 修改它。

`spawn` 是"复制关系、保留条件"的关键：`Post.where(a: 1)` 与 `Post.where(a: 1).where(b: 2)` 是两个对象，前者不会被改。

<details markdown="1">
<summary>English</summary>

The three branches each have a reason: no args returns a `WhereChain` (so `.not` and `.associated` have a home); a single blank arg returns self **without** spawning; otherwise it spawns a new Relation and mutates that. `spawn` is what makes relations immutable in practice.

</details>

## 二、build_where_clause：三支输入

```ruby
# :1614-1632
def build_where_clause(opts, rest = []) # :nodoc:
  opts = sanitize_forbidden_attributes(opts)

  if opts.is_a?(Array)
    opts, *rest = opts
  end

  case opts
  when String
    if rest.empty?
      parts = [Arel.sql(opts)]
    elsif rest.first.is_a?(Hash) && /:\w+/.match?(opts)
      parts = [build_named_bound_sql_literal(opts, rest.first)]
```

三支的取舍很讲究：

| 输入 | 走哪条 | 安全性 |
| --- | --- | --- |
| `where("name = ?", x)` | `build_bound_sql_literal` → 绑定参数 | 安全 |
| `where("name = :name", name: x)` | `build_named_bound_sql_literal` | 安全 |
| `where("name = #{x}")`（无占位符） | `Arel.sql(...)` 直接进 SQL | **不安全，你自己拼的** |
| `where(name: x)` | `PredicateBuilder` 逐键展开成 `Arel::Nodes::Equality` | 安全 |
| `where(Post.arel_table[:id].gt(3))` | 直接用 Arel 节点 | 安全 |

源码：`activerecord/lib/active_record/relation/query_methods.rb:1614-1632`。

注意第三行：**没有占位符的字符串会被当成可信 SQL**。这不是漏洞，是设计——但它是 SQL 注入的唯一入口。

<details markdown="1">
<summary>English</summary>

The three branches matter for safety: `?` placeholders and `:named` placeholders build bound literals; a Hash goes through `PredicateBuilder` into `Arel::Nodes::Equality`; an Arel node passes through. A string with **no placeholder** is handed to `Arel.sql` as trusted SQL — that's the single injection entry point, by design.

</details>

## 三、WhereClause：不可变的集合运算

```ruby
# activerecord/lib/active_record/relation/where_clause.rb:14-30
def +(other)
  ...
def |(other)
  WhereClause.new(predicates | other.predicates)
end

def merge(other)
  predicates = except_predicates(other.extract_attributes)
  WhereClause.new(predicates | other.predicates)
end
```

源码：`activerecord/lib/active_record/relation/where_clause.rb:14-30`。

三个运算符语义不同，这是最容易混的地方：

| 写法 | 效果 | 典型结果 |
| --- | --- | --- |
| `a + b` | 保留双方的谓词数组 | `where(a: 1).where(a: 2)` → **两个条件都保留**（AND 起来永远假） |
| `a | b` | 集合并（去重） | 去重后合并，通常用于合并不同列 |
| `a.merge(b)` | 先按 b 涉及到的列 `except` 掉 a 的同列条件，再并 | `where(a: 1).merge(where(a: 2))` → **只剩 a = 2** |

`where!` 用的是 `+`，所以你链两次同一个列，会得到"两个条件 AND"——空结果不是 bug，是语义。
想覆盖就显式用 `rewhere`（内部走 `merge`）。

<details markdown="1">
<summary>English</summary>

Three operators with different meaning: `+` keeps both predicate lists (so `where(a: 1).where(a: 2)` is an always-false AND — not a bug); `|` unions with de-duplication; `merge` first drops the left side's predicates on the columns the right side touches, then unions — hence "same column wins". `where!` uses `+`; use `rewhere` (which goes through `merge`) when you mean override.

</details>

## 四、build_arel：把每一部分装进 SelectManager

```ruby
# :1750-1772
def build_arel(aliases)
  arel = Arel::SelectManager.new(table)

  build_joins(arel.join_sources, aliases)

  arel.where(where_clause.ast) unless where_clause.empty?
  arel.having(having_clause.ast) unless having_clause.empty?
  arel.take(build_cast_value("LIMIT", limit_value)) if limit_value
  arel.skip(build_cast_value("OFFSET", offset_value.to_i)) if offset_value
  arel.group(*arel_columns(group_values)) unless group_values.empty?
  ...
  arel
end
```

这段是整个查询构造的**唯一出口**：joins、where、having、limit/offset、group、order、with、select、注释、distinct、from、lock，
按固定顺序装进同一个 `SelectManager`，最后返回 AST。

Arel 的职责边界因此很清楚：**它只构造 AST，不连数据库、不管连接池、不认识模型**。
`to_sql` 只是把 AST 交给 visitor 还原成字符串；真正执行时，AST 再交给连接适配器（`to_sql_and_binds`）。
所以"先 `to_sql` 看看"永远能看到真实语句——除了绑定参数的占位符形式（源码：`activerecord/lib/active_record/relation/query_methods.rb:1750-1772`）。

<details markdown="1">
<summary>English</summary>

This method is the single exit for query construction: joins, where, having, limit/offset, group, order, with, select, comments, distinct, from and lock are all loaded into one `SelectManager` in a fixed order, and the AST is returned. Arel's boundary is therefore clear: it builds ASTs only — no connection, no pool, no models. `to_sql` renders the AST through a visitor; execution hands the same AST (with binds) to the adapter.

</details>

## 五、自检：三步看见树

```ruby
# relation_tree.rb —— ruby relation_tree.rb
require "active_record"
ActiveRecord::Base.establish_connection(adapter: "sqlite3", database: ":memory:")
ActiveRecord::Schema.define { create_table(:posts) { |t| t.string :title; t.integer :views } }
class Post < ActiveRecord::Base; end

rel = Post.where(views: 1..10).where("title LIKE ?", "%x%")

puts rel.to_sql                                  # 最终 SQL
puts rel.where_clause.ast.inspect[0, 200]        # Arel 节点
puts rel.where_clause.predicates.size            # 谓词个数
puts Post.where(views: 1).where(views: 2).to_sql # 两个条件都保留
puts Post.where(views: 1).rewhere(views: 2).to_sql # 只剩第二个
```

最后两行的对比就是 `+` 与 `merge` 的差别，比任何解释都直接。

<details markdown="1">
<summary>English</summary>

The script prints the final SQL, the Arel node, the predicate count, and then compares `where(...).where(...)` with `where(...).rewhere(...)` — the last two lines demonstrate `+` versus `merge` more directly than prose can.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 两次 `where` 同一列查出空集 | `where!` 用 `+`，两个条件 AND | 用 `rewhere` 或一次写全 |
| `to_sql` 与实际执行的 SQL 不同 | 只差绑定参数形式 | 正常；看绑定值用 `to_sql_and_binds` |
| 拼接字符串导致注入 | 无占位符的字符串直接进 `Arel.sql` | 一律用 `?` / `:named` / Hash |
| 想复用一段条件 | `merge` 会覆盖同列 | 要保留就用 `+` 或 `or` |
| 查询对象被意外修改 | 忘了 `spawn`（自己写扩展时） | 用 `all`/`spawn` 起新关系 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Two `where`s on one column return nothing | `where!` uses `+`, so both are ANDed | Use `rewhere`, or write it once |
| `to_sql` differs from executed SQL | Only bind placeholders differ | Expected; use `to_sql_and_binds` for values |
| Injection from string interpolation | No placeholder means trusted `Arel.sql` | Always use `?`, `:named` or a Hash |
| Reusing a condition set | `merge` overrides same columns | Use `+` or `or` when you need to keep both |
| A relation mutated unexpectedly | Missing `spawn` in your own extension | Start from `all`/`spawn` |

</details>

## 参考

- `activerecord` 8.1.3：`lib/active_record/relation/query_methods.rb`（`where`、`build_where_clause`、`build_arel`）、`lib/active_record/relation/where_clause.rb`（`+`、`|`、`merge`、`except`）。
- [一条 SQL 的完整往返](/posts/activerecord-sql-round-trip/)：本篇的下游（执行与结果集）。
- [Active Record 源码研究](/learning/rails-activerecord/)：组件页的八章与阅读顺序。

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activerecord/lib/active_record/relation/query_methods.rb` | L1033-L1041 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/relation/query_methods.rb#L1033-L1041) |
| `activerecord/lib/active_record/relation/query_methods.rb` | L1614-L1632 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/relation/query_methods.rb#L1614-L1632) |
| `activerecord/lib/active_record/relation/query_methods.rb` | L1750-L1772 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/relation/query_methods.rb#L1750-L1772) |
| `activerecord/lib/active_record/relation/where_clause.rb` | L14-L30 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/relation/where_clause.rb#L14-L30) |

<!-- source-index:end -->
