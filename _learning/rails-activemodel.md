---
title: Active Model 与类型系统研究
icon: fas fa-cube
blurb: 属性从哪来、什么时候 cast、验证器怎么被触发、脏检查记的是什么——Active Model 是 Active Record 的地基，六章读完再回去看模型就通了。
order: 8
group: rails
---

Active Model 不是"没有数据库的 Active Record"。它更准确的定位是一份**属性契约**：
一个类只要按这套契约声明属性、读写属性、跑验证、记脏状态，就能被 Action View 的表单、
`form_with`、`render` 以及 Active Record 的持久化流程平等对待。Active Record 没有另写一套，
它是把这份契约里的 `AttributeSet` 换成从 schema 生成的懒加载版本，再在两头加上数据库 IO。

所以这一层值得逐行读：属性是**什么时候**被声明成类型对象的、setter 写进来时**经过哪几条路径**、
`cast` 到底发生在读还是在写、验证器是**谁**被 new 出来又对**谁**调用、脏检查记的是值还是引用。
这些问题的答案都在 activemodel 的几百行里，而 Active Record 那些"看起来很奇怪"的行为，
绝大多数只是在这里做了一个选择。

最小可用组合是 `ActiveModel::API`：它把 `AttributeAssignment`（hash 批量赋值）、`Validations`、
`Conversion` 三个模块 include 进来，并在类上 `extend` 出 `Naming` 与 `Translation`；
构造函数就是把入参交给 `assign_attributes`。但要拿到带类型的 `attribute :age, :integer`，
还得再 include `ActiveModel::Attributes`——类型系统、默认值、`attribute_types` 都在那一侧。
换句话说，`API` 给的是"能被框架当作模型用"的接口，`Attributes` 给的是"属性有类型"的保证，
两者可以分开用，这也是表单对象、查询对象、API 客户端 DTO 各自只取一部分的原因。

对照版本：**activemodel 8.1.3**（本机 `/home/sky/.rbenv/versions/3.3.8/lib/ruby/gems/3.3.0/gems/activemodel-8.1.3`）。
文中所有 `path:line` 都按该版本逐行核对，路径前缀省略版本号：`activemodel/lib/...` 实际对应
`activemodel-8.1.3/lib/...`，`activerecord/lib/...` 对应 `activerecord-8.1.3/lib/...`。

## 分章

1. `Attributes` 与 `attribute`：声明 —— `attribute` 只往 `pending_attribute_modifications` 里塞一个
   `PendingType`/`PendingDefault`，真正的类型对象要到 `_default_attributes` 或 `attribute_types`
   第一次被调用时才生成；`ActiveModel::Attributes` 在此之上补一句 `define_attribute_method`，
   getter/setter 才被生成进 `generated_attribute_methods`。（[已发布：attribute 只是先记账](/posts/activemodel-attribute-declaration/)）
   - `activemodel/lib/active_model/attribute_registration.rb:12` — `attribute(name, type, default:, **options)` 的入参形态
   - `activemodel/lib/active_model/attribute_registration.rb:37` — `attribute_types` 就是 `_default_attributes.cast_types`，default 兜底为 `Type.default_value`
   - `activemodel/lib/active_model/attributes.rb:59` — `Attributes` 的 `attribute` 覆写：`super` 之后 `define_attribute_method`
   - `activemodel/lib/active_model/attribute_methods.rb:272` — `define_attribute_methods` 用 `CodeGenerator.batch` 批量生成

2. `AttributeSet` / `LazyAttributeSet`：一条写入路径，三个入口 —— `write_from_database`、
   `write_from_user`、`write_cast_value` 各自调 `Attribute` 的 `with_value_from_*`，区别只在
   `original_attribute` 记成谁；`LazyAttributeSet` 不预先实体化，`fetch_value` 命中 `values` 就直接
   `type.deserialize`，只有遍历 `keys`/`each` 时才 `materialize` 成完整 hash（并顺手把 `@materialized` 置位）。（[已发布：AttributeSet 与脏检查](/posts/activemodel-attribute-set-dirty/)）
   - `activemodel/lib/active_model/attribute_set.rb:58` — `write_from_user`，唯一会 `raise FrozenError` 的入口
   - `activemodel/lib/active_model/attribute_set.rb:54` — `write_from_database`，脏检查的"原值"由它重置
   - `activemodel/lib/active_model/attribute_set/builder.rb:22` — `LazyAttributeSet#initialize` 持有 values / types / default_attributes
   - `activemodel/lib/active_model/attribute_set/builder.rb:151` — `materialize`，遍历两个 key 集合触发 `assign_default_value`

3. `Type` 系统：`cast` 只做一件事 —— 非 `nil` 时调 `cast_value`，其余交给子类；`serialize` 默认原样返回，
   所以"写入字符串、读出来整数、落库又是字符串"是三层不同的方法。类型注册表按 symbol 存一个 block，
   adapter 想覆盖同名类型就在注册时多带一个 `adapter:`，由 `AdapterSpecificRegistry` 在 `lookup` 时按优先级匹配。（[已发布：ActiveModel 的类型系统](/posts/activemodel-type-system/)）
   - `activemodel/lib/active_model/type/value.rb:57` — `cast`：`cast_value(value) unless value.nil?`
   - `activemodel/lib/active_model/type/value.rb:65` — `serialize` 的默认实现直接返回入参
   - `activemodel/lib/active_model/type/registry.rb:23` — `lookup` 取出 block 并 `call(symbol, ...)`，未注册则 `ArgumentError`
   - `activerecord/lib/active_record/type/adapter_specific_registry.rb:91` — `matches_adapter?` 决定哪个注册项胜出

4. Validations：`validates_with` 只是"每个参数 `new` 一个 validator，然后 `validate(self)`"；
   真正遍历属性的活在 `EachValidator#validate` 里——逐个 `read_attribute_for_validation`，先过
   `allow_nil`/`allow_blank` 两个短路，再进子类的 `validate_each`。`Validator#initialize` 只留
   `options`（把 `:class` 摘掉），所以所有验证器都是无状态、可复用的。（[已发布：ActiveModel 的验证](/posts/activemodel-validations/)）
   - `activemodel/lib/active_model/validations/with.rb:144` — 实例级 `validates_with` 的 `new` + `validate`
   - `activemodel/lib/active_model/validator.rb:150` — `EachValidator#validate` 的属性循环与两个 skip 条件
   - `activemodel/lib/active_model/validations.rb:363` — `valid?`：先 `errors.clear` 再 `run_validations!`，`validate` 是它的别名
   - `activemodel/lib/active_model/validator.rb:108` — `Validator#initialize`：`options.except(:class).freeze`

5. Errors 对象：8.x 里加错误只剩 `add` 一条路（`errors[]=` 已经不在了），`:base` 与普通属性走同一套
   结构；`added?` 用 `strict_match?` 连 `options` 一起比，`of_kind?` 只看 kind 不看 options。
   消息文本不是存在 error 里的，而是查表时现算：`generate_message` 按
   `errors.models.<model>.attributes.<attr>.<type>` → `errors.models.<model>.<type>` →
   `errors.messages.<type>` → 全局 `errors.attributes/messages` 逐级回退。（[已发布：Errors 对象](/posts/activemodel-errors/)）
   - `activemodel/lib/active_model/errors.rb:339` — `add(attribute, type = :invalid, **options)`，`:base` 无特殊分支
   - `activemodel/lib/active_model/errors.rb:369` — `added?`：symbol 走 `strict_match?`，字符串走 `messages_for`
   - `activemodel/lib/active_model/errors.rb:392` — `of_kind?`：symbol 走 `where(attribute, type)`
   - `activemodel/lib/active_model/error.rb:63` — `generate_message` 组出的 i18n `defaults` 链

6. Dirty/Changes：脏检查不存快照，而是每个 `Attribute` 记住自己的 `original_attribute`，比较就是
   "现在的值 vs 原值"；`changes_applied` 把当前 tracker 整个挪到 `mutations_before_last_save`，
   再 `forget_attribute_assignments` 把原值改写为"数据库值"（`forgetting_assignment`），
   于是 `changed?` 立刻变假而 `previous_changes` 有内容。`attribute_was` 读的就是这条链的末端。（[已发布：Dirty/Changes](/posts/activemodel-dirty-changes/)）
   - `activemodel/lib/active_model/dirty.rb:382` — `mutations_from_database`：有 `@attributes` 用 `AttributeMutationTracker`，否则 `ForcedMutationTracker`
   - `activemodel/lib/active_model/dirty.rb:272` — `changes_applied` 的三步：finalize / 迁移 / 置 nil
   - `activemodel/lib/active_model/dirty.rb:305` — `attribute_was` 转发到 `original_value`
   - `activemodel/lib/active_model/attribute_mutation_tracker.rb:44` — `changed?(attr_name, from:, to:)` 的 from/to 类型转换比较

7. `SecurePassword` 与 `has_secure_password`：setter 只在非空时才 `BCrypt::Password.create`，
   成本取 `BCrypt::Engine.cost`（bcrypt 的 `DEFAULT_COST` 是 12，测试里用 `min_cost` 压到 `MIN_COST`）；
   `authenticate_<attribute>` 的设计是**返回 `self` 或 `false`**，不是抛异常也不是返回布尔——
   这样 `user.authenticate(pw)&.profile` 能直接串起来，同时保留 `if user.authenticate(pw)` 的写法。（[已发布：has_secure_password](/posts/activemodel-secure-password/)）
   - `activemodel/lib/active_model/secure_password.rb:125` — `has_secure_password(attribute, validations:, reset_token:)` 的开关
   - `activemodel/lib/active_model/secure_password.rb:206` — 成本选择：`min_cost ? MIN_COST : BCrypt::Engine.cost`
   - `activemodel/lib/active_model/secure_password.rb:223` — `authenticate_<attribute>` 的 `digest.present? && ... && self`
   - `activemodel/lib/active_model/secure_password.rb:234` — `alias_method :authenticate`（仅 `attribute == :password` 时）

七章目前都还没发布，因此上面只给章节名与源码入口，不给文章链接；写完一篇再回来补。

## 阅读顺序

先 1-2 章：把"声明留下什么"和"写入走哪条路"钉死，`attribute_types` 与 `write_from_user` 这两点通了，
后面所有章节都只是消费者。第 3 章讲类型，是理解 `value_before_type_cast` 与 `changed_in_place?`
的前提，不要跳。

第 4-5 章连着读：验证器负责"把值读出来判断"，Errors 负责"判断结果怎么表达"，
单看 `validates_*` 的宏很容易漏掉 `EachValidator` 这一层间接。
第 6 章是这三章的下游——脏检查读的正是 `Attribute` 里那份 `original_attribute`，
所以放在类型之后、密码之前最省力。第 7 章独立性强，急着做登录可以先读，
但它的 `authenticate` 返回值设计要回到第 5 章的"错误不抛异常"才能解释清楚。

读完这一层再回 Active Record 看 `attribute :foo, :virtual`、`_was`、`changes_to_save`，
会发现 AR 只是换掉了 `AttributeSet` 的实现并在两处插了数据库：读时 `deserialize`、写时 `serialize`。

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（Rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `activemodel/lib/active_model/attribute_registration.rb` | L12、L37 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/attribute_registration.rb#L12) |
| `activemodel/lib/active_model/attributes.rb` | L59 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/attributes.rb#L59) |
| `activemodel/lib/active_model/attribute_methods.rb` | L272 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/attribute_methods.rb#L272) |
| `activemodel/lib/active_model/attribute_set.rb` | L54、L58 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/attribute_set.rb#L54) |
| `activemodel/lib/active_model/attribute_set/builder.rb` | L22、L151 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/attribute_set/builder.rb#L22) |
| `activemodel/lib/active_model/type/value.rb` | L57、L65 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/type/value.rb#L57) |
| `activemodel/lib/active_model/type/registry.rb` | L23 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/type/registry.rb#L23) |
| `activerecord/lib/active_record/type/adapter_specific_registry.rb` | L91 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/type/adapter_specific_registry.rb#L91) |
| `activemodel/lib/active_model/validations/with.rb` | L144 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/validations/with.rb#L144) |
| `activemodel/lib/active_model/validator.rb` | L108、L150 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/validator.rb#L108) |
| `activemodel/lib/active_model/validations.rb` | L363 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/validations.rb#L363) |
| `activemodel/lib/active_model/errors.rb` | L339、L369、L392 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/errors.rb#L339) |
| `activemodel/lib/active_model/error.rb` | L63 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/error.rb#L63) |
| `activemodel/lib/active_model/dirty.rb` | L272、L305、L382 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/dirty.rb#L272) |
| `activemodel/lib/active_model/attribute_mutation_tracker.rb` | L44 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/attribute_mutation_tracker.rb#L44) |
| `activemodel/lib/active_model/secure_password.rb` | L125、L206、L223、L234 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/secure_password.rb#L125) |

<!-- source-index:end -->
