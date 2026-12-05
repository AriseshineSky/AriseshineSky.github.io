---
title: Active Record 源码研究
icon: fas fa-database
order: 13
blurb: 跟着一条真实 SQL 走完 Rails 的持久层：Relation 拼装、Arel 生成、连接池租借、适配器执行、Query Cache、LazyAttributeSet 实例化。全部结论对着 Rails 8.1.3 的行号核对，并用 sqlite3 脚本打出真实 payload。
---

Rails 的 Active Record 是"看起来简单、读起来复杂"的典型：`User.where(name: "sky").first` 一行代码，
背后穿过 Relation、Arel、连接池、适配器、Query Cache 五层。这个专栏的做法是**顺着一行代码往下走**，
每层都给出：真实调用栈、源码位置（permalink 钉在版本上）、以及一个能自己跑出来的实验。

## 分章

1. [一条 SQL 的完整往返：从 `where` 到 `@attributes`](/posts/activerecord-sql-round-trip/) —
   模块拼装、连接租借、WhereClause、Arel、适配器执行、LazyAttributeSet 实例化；附 `sql.active_record`
   的真实 payload、query cache 命中过程、`@attributes` 的类型

后续计划（顺序可能调整）：

- 属性与类型 —— `AttributeSet`、类型转换、`LazyAttributeSet` 与 `@attributes` 的差异
- 连接池 —— `ConnectionPool#checkout`、`Reaper`、线程与连接的生命周期
- Relation 与 Arel —— 惰性求值边界、`WhereClause` 与 `PredicateBuilder`、`to_sql` 的来源
- 事务 —— savepoint、`after_commit` 回调队列、嵌套事务的真实语义

## 对照版本

**Rails 8.1.3**（`v8.1.3` 标签）。文中所有 `file:line` 都以该版本为准，文末的 permalink 也钉在
这个 tag 上，所以上游改动不会让链接指错位置 —— 这也是站点[引用约定](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/AGENTS.md)的要求。

## 关键参考

- [`rails/rails`](https://github.com/rails/rails/tree/v8.1.3)：`activerecord/lib/active_record/` 是全部真相
- [Active Record 基础](https://guides.rubyonrails.org/active_record_basics.html) 与
  [查询接口](https://guides.rubyonrails.org/active_record_querying.html)：先知道"官方承诺了什么"，
  再读源码看"实际怎么做的"
- [Arel](https://github.com/rails/arel)：虽然已并入 rails/rails，`arel` 的历史仓库仍是理解 AST 设计的好材料