---
title: "ActiveRecord::Base 是怎么拼出来的：34 个 include、12 个 extend，与一个 load hook"
date: 2026-12-14 13:00:00 -0600
categories: [rails, internals]
tags: [rails, activerecord, activemodel, module-assembly, ancestors, load-hooks, api]
description: >-
  ActiveRecord::Base 不是一个 600 行的类，而是 34 个 include + 12 个 extend 拼出来的。第一个 include 是
  ActiveModel::API——它提供属性、验证、转换的底座；之后每个模块各管一件事。include 顺序决定 ancestors 顺序，
  也就决定了 super 链的方向。
---

> 素材：`activerecord` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 相关：[事务与回调](/posts/activerecord-transactions-callbacks/)、[属性与类型](/posts/activerecord-attribute-types/)（本篇是它们的清单）。

打开 `activerecord/lib/active_record/base.rb`，`class Base` 里没有一行业务代码——只有清单。
但这份清单本身就是设计文档：**哪一层负责什么、谁在谁里面**，全在 include 的顺序里。

## TL;DR

- `class Base`（`activerecord/lib/active_record/base.rb:282`）里是 **12 个 `extend`**（类级能力）与 **34 个 `include`**（实例级能力），最后一句是 `self.param_delimiter = "_"`。
- **第一个 include 是 `ActiveModel::API`**：属性、验证、转换、`to_model` 这些"不依赖数据库"的底座由它提供，AR 的模块在其上叠加。
- `extend` 的是类方法：`ConnectionHandling`（连接）、`Querying`（查询入口）、`Enum`、`DelegatedType`、`QueryCache::ClassMethods` 等。
- `include` 的顺序决定 `ancestors` 顺序（**后 include 的在前**），也就决定了 `super` 链的方向。
- 最后是 `ActiveSupport.run_load_hooks(:active_record, Base)`——适配器与其他 gem 通过 `on_load(:active_record)` 挂上来，而不是改这个文件。

<details markdown="1">
<summary>English</summary>

`ActiveRecord::Base` is a list, not a class: 12 `extend`s for class-level capabilities and 34 `include`s for instance-level ones, ending with `self.param_delimiter = "_"`. `ActiveModel::API` is included first, providing attributes, validations and conversions before ActiveRecord layers on top. Include order determines `ancestors` order (last include first) and therefore the `super` chain, and the file closes with `run_load_hooks(:active_record, Base)` so adapters and gems attach via `on_load` instead of editing this file.

</details>

## 一、两张清单

```ruby
# activerecord/lib/active_record/base.rb:282-295
class Base
  include ActiveModel::API

  extend ActiveSupport::Benchmarkable
  extend ActiveSupport::DescendantsTracker

  extend ConnectionHandling
  extend QueryCache::ClassMethods
  extend Querying
  extend Translation
  extend DynamicMatchers
  ...
```

源码：`activerecord/lib/active_record/base.rb:282-295`。

`extend` 的 12 个模块负责**类级 API**：

| 模块 | 提供 |
| --- | --- |
| `ConnectionHandling` | `establish_connection`、`connection_pool` |
| `Querying` | `where`、`find` 等入口（生成 Relation） |
| `QueryCache::ClassMethods` | `cache`、`uncached` |
| `Enum` / `DelegatedType` | `enum`、`delegated_type` 这类 DSL |
| `DescendantsTracker` | 子类追踪（STI、回调广播用） |

之后是 34 个 `include`，覆盖持久化、属性、关联、事务、锁、加密、序列化等（`activerecord/lib/active_record/base.rb:297-333`）。

<details markdown="1">
<summary>English</summary>

The twelve `extend`s are the class-level API: connection handling, the query entry point, query-cache class methods, DSLs like `enum`/`delegated_type`, and descendant tracking. The thirty-four includes cover persistence, attributes, associations, transactions, locking, encryption and serialisation.

</details>

## 二、为什么第一个是 ActiveModel::API

```ruby
# :283
include ActiveModel::API
```

源码：`activerecord/lib/active_record/base.rb:283`。

`ActiveModel::API` 是"不碰数据库的 Active Model"：属性读写、`valid?`、`to_model`、转换（`to_key`/`to_param`）。
把它放在最前面有两个效果：

1. **底座先就位**：后面的 `Persistence`、`Attributes`、`Validations` 都是在这个底座上加东西或覆盖行为；
2. **`ancestors` 里它排在最后**（第一个 include 最靠内），所以它的 `initialize` 会最后执行——AR 的 `Core#initialize` 先设置属性集，再走到它。

这也是为什么"ActiveRecord 模型与 ActiveModel 对象共享大部分接口"：它们本来就是同一套模块，只是一个多了持久化。

<details markdown="1">
<summary>English</summary>

`ActiveModel::API` brings attributes, `valid?`, `to_model` and conversions. Including it first means it sits innermost in `ancestors`, so its `initialize` runs last — ActiveRecord's `Core` sets up the attribute set and then walks into it. That is also why AR models and plain ActiveModel objects share most of their interface.

</details>

## 三、顺序决定 super 链

Ruby 的规则是**后 include 的在 `ancestors` 里更靠前**，所以清单的顺序就是"谁包住谁"：

```text
Base
  → Marshalling::Methods（最后 include，最外层）
  ...
  → Core（较早 include）
  → ActiveModel::API（第一个 include，最内层）
  → Object
```

实际后果：`save` 从最外层的模块开始，逐层 `super`，最后落到 `Persistence` 里真正写库。
这也解释了 `base.rb` 里某些顺序看起来"随意"、但其实是刻意的——**改顺序等于改 super 链**。

想验证自己关心的模块在哪一层：

```ruby
ActiveRecord::Base.ancestors.index(ActiveRecord::Persistence)
ActiveRecord::Base.ancestors.take(20)
```

<details markdown="1">
<summary>English</summary>

Later includes appear earlier in `ancestors`, so the list is literally the nesting: `save` starts at the outermost module and supers inward to `Persistence`. Reordering the file reorders the `super` chain, which is why the order is deliberate even when it looks arbitrary.

</details>

## 四、load hook：不改文件也能挂上

```ruby
# :336
ActiveSupport.run_load_hooks(:active_record, Base)
```

源码：`activerecord/lib/active_record/base.rb:336`。

这是最后一行，也是最重要的一行：**适配器与第三方 gem 通过 `ActiveSupport.on_load(:active_record) { ... }` 拿到 `Base` 并扩展它**，
而不是在 Rails 仓库里加 `include`。sqlite3/postgresql/mysql2 适配器、`activerecord-import`、审计类 gem 都走这条路。

好处是**延迟加载**：hook 里的代码只在 ActiveRecord 真的被加载时执行一次，不会拖慢不使用 ORM 的进程。

<details markdown="1">
<summary>English</summary>

The final line runs `:active_record` load hooks, which is how adapters and gems extend `Base` (`on_load(:active_record)`) without editing this file. Hooks fire once, lazily, only when ActiveRecord is actually loaded.

</details>

## 五、验证

```ruby
# base_probe.rb —— bin/rails runner
puts ActiveRecord::Base.ancestors.size
puts ActiveRecord::Base.ancestors.take(12).inspect
puts ActiveRecord::Base.ancestors.index(ActiveRecord::Persistence)
puts ActiveRecord::Base.include?(ActiveModel::API)          # true
puts ActiveRecord::Base.include?(ActiveRecord::Transactions) # true

# load hook 时机
ActiveSupport.on_load(:active_record) { puts "hook ran on #{self}" }
```

第二行输出能直接看到"最外层是哪个模块"；`on_load` 在 ActiveRecord 已加载时会**立即执行**，否则排队。

<details markdown="1">
<summary>English</summary>

The probe prints the ancestor count, the outermost modules, where `Persistence` sits, and confirms the includes; `on_load` runs immediately when ActiveRecord is already loaded, otherwise it queues.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 某个 AR 方法行为异常 | 被更外层的模块覆盖 | 用 `ancestors` 找到真正的定义处 |
| 想在模型上加通用行为 | 改 `Base` 不现实 | 用 `ActiveSupport.on_load(:active_record)` 或 concern |
| STI 子类拿不到父类行为 | 模块 include 在 `Base` 而非子类 | 子类 `include` 或改 concern 的注入点 |
| 自定义适配器想加方法 | — | 在 `on_load(:active_record)` 里 `include`/`prepend` |
| 加载顺序导致 hook 不执行 | ActiveRecord 未被加载 | 确认 `require "active_record"` 或使用 ORM 的代码路径 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| An AR method behaves oddly | Overridden by an outer module | Use `ancestors` to find the real definition |
| Want shared model behaviour | Editing `Base` isn't viable | `on_load(:active_record)` or a concern |
| STI subclasses miss behaviour | The module was included on `Base` only | Include on the subclass, or adjust the concern |
| Custom adapter needs methods | — | `include`/`prepend` inside `on_load(:active_record)` |
| A hook never runs | ActiveRecord never loaded | Ensure `require "active_record"` |

</details>

## 参考

- `activerecord` 8.1.3：`lib/active_record/base.rb`（`class Base` 的 include/extend 清单、`run_load_hooks`）。
- [事务与回调](/posts/activerecord-transactions-callbacks/) · [属性与类型](/posts/activerecord-attribute-types/)
- [Rails 源码地图](/learning/rails-source-map/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activerecord/lib/active_record/base.rb` | L282 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/base.rb#L282) |
| `activerecord/lib/active_record/base.rb` | L282-L295 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/base.rb#L282-L295) |
| `activerecord/lib/active_record/base.rb` | L283 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/base.rb#L283) |
| `activerecord/lib/active_record/base.rb` | L297-L333 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/base.rb#L297-L333) |
| `activerecord/lib/active_record/base.rb` | L336 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/base.rb#L336) |

<!-- source-index:end -->
