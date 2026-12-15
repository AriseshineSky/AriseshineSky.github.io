---
title: "ActiveModel 的验证：valid? 只做四步，errors 是两层结构"
date: 2026-12-14 12:00:00 -0600
categories: [rails, internals]
tags: [rails, activemodel, validations, errors, callbacks, validation-context]
description: >-
  valid? 只做四步：切上下文、清 errors、跑 validate 回调链、看 errors 是否为空。真正的复杂度在 errors 的两层结构
  （details 给机器、full_messages 给人）与 :if/:unless/:on 这些回调选项上——它们都不属于 validator 本身。
---

> 素材：`activemodel` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 相关：[AttributeSet 与脏检查](/posts/activemodel-attribute-set-dirty/)（同一层的属性对象）、[事务与回调](/posts/activerecord-transactions-callbacks/)（另一套回调）。

验证是 ActiveModel 里最常被"用对但没读懂"的部分：写法简单，语义细节多。
这一篇只回答四个问题：`valid?` 到底做了什么、`errors` 的两层结构、`validate` 与 `validates` 的区别、`:if/:unless/:on` 属于谁。

## TL;DR

- `valid?(context)` 四步：保存当前 `validation_context`、设为传入的 context、`errors.clear`、`run_validations!`，最后恢复上下文。
- `run_validations!` 只有两行：`_run_validate_callbacks` 然后 `errors.empty?`——**没有任何"验证器逻辑"在方法本身**。
- `errors` 是懒建的 `ActiveModel::Errors`：`details` 是机器可读的 `{attribute => [{error: :blank}]}`，`full_messages` 是给人看的字符串。
- 类方法 `validate` 注册回调；**实例方法 `validate` 是 `valid?` 的别名**（`alias_method :validate, :valid?`）。
- `validates` 是语法糖，最终 `validates_with` 一个 `EachValidator` 实例；`:if` / `:unless` / `:on` 是**回调选项**，由 `validates_with` 统一处理。
- `errors.clear` 在每次 `valid?` 开头——所以**手动 `errors.add` 的结果会被下一次 `valid?` 抹掉**。

<details markdown="1">
<summary>English</summary>

`valid?` is four steps: stash the current context, set the requested one, clear errors, run the validate callback chain, then return whether errors are empty (restoring context in `ensure`). `errors` is a lazily built `ActiveModel::Errors` with two layers — `details` for machines, `full_messages` for humans. The class-level `validate` registers callbacks, while the instance-level `validate` is an alias of `valid?`. `validates` is sugar that builds a validator, and `:if`/`:unless`/`:on` are callback options, not validator logic. Because `valid?` clears errors first, hand-added errors do not survive a `valid?`.

</details>

## 一、valid? 的四步

```ruby
# activemodel/lib/active_model/validations.rb:363-372
def valid?(context = nil)
  current_context = validation_context
  context_for_validation.context = context
  errors.clear
  run_validations!
ensure
  context_for_validation.context = current_context
end

alias_method :validate, :valid?
```

源码：`activemodel/lib/active_model/validations.rb:363-372`。

四步之外还有一个 `ensure`：**上下文一定会被恢复**，所以嵌套调用 `valid?(:create)` / `valid?(:update)` 不会互相污染。

`run_validations!` 短得让人意外：

```ruby
# :461-464
def run_validations!
  _run_validate_callbacks
  errors.empty?
end
```

源码：`activemodel/lib/active_model/validations.rb:461-464`。

也就是说，验证的全部内容都在**回调链**里。这解释了为什么 `validate` 的选项（`:if`、`:on`）能在多个 validator 之间共享——
它们不是 validator 的参数，是 `set_callback` 的参数。

<details markdown="1">
<summary>English</summary>

The `ensure` restores the validation context, so nested `valid?(:create)`/`valid?(:update)` calls don't leak into each other. `run_validations!` is simply `_run_validate_callbacks` plus `errors.empty?` — all behaviour lives in the callback chain, which is why `:if`/`:unless`/`:on` are shared across validators.

</details>

## 二、errors 是两层

```ruby
# :330-...
def errors
...
# errors.rb:273 / 339 / 412
def details
def add(attribute, type = :invalid, **options)
def full_messages
```

源码：`activemodel/lib/active_model/validations.rb:330-340`。

| 层 | 形状 | 用途 |
| --- | --- | --- |
| `details` | `{ email: [{ error: :blank }] }` | 前端/API 返回结构化错误、i18n key |
| `errors[:email]` | `["can't be blank"]` | 老代码常用 |
| `full_messages` | `["Email can't be blank"]` | 人读、日志、邮件 |

`add` 的 `type` 是**符号**（`:blank`、`:taken`），而 message 是它经过 i18n 之后的结果。
所以"改错误文案"应该改 locale 文件，而不是在 `add` 里写死字符串。

`errors.clear` 在 `valid?` 开头（`:367`）——这条最容易被忽略：

```ruby
record.errors.add(:base, "手工加的")
record.valid?          # 清空后重跑，手工那条没了
```

要把"跨次残留"的错误保留，应该用 `errors.add` 之后不要立刻 `valid?`，或者直接在渲染层合并。

<details markdown="1">
<summary>English</summary>

`details` holds symbols (`:blank`, `:taken`) and powers structured API errors and i18n; `errors[:email]` gives messages; `full_messages` gives human text. `add` takes a symbol type, so wording changes belong in locale files, not in `add`. And because `valid?` clears errors first, manually added errors vanish on the next `valid?`.

</details>

## 三、validate、validates、validates_with

```ruby
# validations.rb:162-175
def validate(*args, &block)
  options = args.extract_options!

  if args.all?(Symbol)
    options.each_key do |k|
      unless VALID_OPTIONS_FOR_VALIDATE.include?(k)
        raise ArgumentError.new("Unknown key: ... Perhaps you meant to call `validates` instead of `validate`?")
      end
    end
  end
```

源码：`activemodel/lib/active_model/validations.rb:162-175`。

三层 API 的分工：

| API | 做什么 | 什么时候用 |
| --- | --- | --- |
| `validate` | 注册一个方法名或 block 到 `:validate` 回调 | 自定义方法、复用已有谓词 |
| `validates` | 生成 `EachValidator` 并调 `validates_with` | 内置校验（presence/format/…） |
| `validates_with` | 传入 Validator 类/实例，注册回调 | 复用多个模型的自定义校验 |

`:on` 会被翻译成 `:if`：源码里 `options.merge(if: [predicate_for_validation_context(options[:on]), *options[:if]])`——
所以"只在 create 时校验"并不是 validator 的能力，而是回调条件。

一个常见错误是把 `:if` 写在 validator 的初始化参数里（`validates :x, presence: true, if: ...` 是对的回调选项），
但误用 `validate` 加 `validates:` 选项会被上面那段 `VALID_OPTIONS_FOR_VALIDATE` 检查直接拦下来，并提示"是不是想用 `validates`"。

<details markdown="1">
<summary>English</summary>

Three layers: `validate` registers a method or block on the `:validate` chain; `validates` builds an `EachValidator` and calls `validates_with`; `validates_with` takes a validator class or instance. `:on` is translated into `:if` with a context predicate, so "only on create" is a callback condition, not validator logic. Passing a `validates`-style option to `validate` raises with a "did you mean `validates`" hint.

</details>

## 四、验证

```ruby
# validations_probe.rb —— bin/rails runner
class Signup
  include ActiveModel::Validations

  attr_accessor :email, :age
  validates :email, presence: true
  validates :age, numericality: { greater_than: 0 }, on: :create

  validate :email_must_not_be_admin

  private
  def email_must_not_be_admin
    errors.add(:email, :invalid) if email == "admin@example.com"
  end
end

s = Signup.new(email: "", age: 0)
puts s.valid?.inspect                  # false
puts s.errors.details.inspect          # {email: [{error: :blank}], age: [{error: :greater_than, count: 0}]}
puts s.errors.full_messages.first

puts s.valid?(:create).inspect         # 仍跑全部（:on 只影响 age）
s.errors.add(:base, "manual")
s.valid?
puts s.errors[:base].inspect           # []（被 clear 了）
```

最后一行是本文的重点：**手工错误不会跨 `valid?` 存活**。

<details markdown="1">
<summary>English</summary>

The probe shows `details` versus `full_messages`, that `on: :create` is a context condition, and the last line shows a hand-added error disappearing after the next `valid?`.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 手工 `errors.add` 后不见了 | `valid?` 会 `errors.clear` | 先判断再 add，或渲染层合并 |
| `on: :create` 不生效 | 调用的是不带 context 的 `valid?` | 用 `valid?(:create)` 或 `save(context: :create)` |
| 错误文案改不了 | 写死在 `add` 的字符串里 | 用符号 type + locale 文件 |
| `validate` 报未知选项 | 把 `validates` 的选项传给了 `validate` | 改用 `validates`，或只传 `:if/:unless/:on/:allow_nil…` 白名单 |
| 自定义校验不执行 | 方法名拼错或未注册 | 用 `validate :method` 显式注册 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Hand-added error disappears | `valid?` clears errors | Check before adding, or merge at render |
| `on: :create` ignored | Called `valid?` without a context | `valid?(:create)` or `save(context: :create)` |
| Can't change wording | Hard-coded string in `add` | Use a symbol type plus locale |
| `validate` rejects an option | `validates` options passed to `validate` | Use `validates`, or stick to the whitelist |
| Custom validation never runs | Method not registered / misspelled | `validate :method` |

</details>

## 参考

- `activemodel` 8.1.3：`lib/active_model/validations.rb`（`valid?`、`run_validations!`、`validate`、`validates_with`）、`lib/active_model/errors.rb`（`add`、`details`、`full_messages`）、`lib/active_model/validator.rb`。
- [AttributeSet 与脏检查](/posts/activemodel-attribute-set-dirty/) · [ActiveModel 源码研究](/learning/rails-activemodel/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activemodel/lib/active_model/validations.rb` | L162-L175 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/validations.rb#L162-L175) |
| `activemodel/lib/active_model/validations.rb` | L330-L340 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/validations.rb#L330-L340) |
| `activemodel/lib/active_model/validations.rb` | L363-L372 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/validations.rb#L363-L372) |
| `activemodel/lib/active_model/validations.rb` | L461-L464 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/validations.rb#L461-L464) |

<!-- source-index:end -->
