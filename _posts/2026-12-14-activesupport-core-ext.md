---
title: "core_ext 精选：delegate 生成的代码、try 的边界、deep_merge 的归属"
date: 2026-12-14 12:55:00 -0600
categories: [rails, internals]
tags: [rails, activesupport, core-ext, delegate, try, deep-merge, metaprogramming]
description: >-
  core_ext 不是散装 monkey patch：每个文件都在激活时定义一小块能力。delegate 现在把生成逻辑抽到
  ActiveSupport::Delegation；try 只在 nil 与"方法存在"之间做一次判断；deep_merge 已经搬进
  ActiveSupport::DeepMergeable，由 Hash include。
---

> 素材：`activesupport` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 相关：[Concern](/posts/activesupport-concern/)、[Callbacks](/posts/activesupport-callbacks/)（另外两块元编程地基）。

`core_ext` 目录下有一百多个文件，但真正天天用的就那几个。这一篇只挑三个——`delegate`、`try`、`deep_merge`——
因为它们在 8.x 里都动过位置，而且每一个都代表一种"扩展标准库"的手法。

## TL;DR

- `delegate` 的实现只有一句：`ActiveSupport::Delegation.generate(...)`——**生成代码的逻辑被抽到独立模块**（8.x 的整理），不再是 `module_eval` 内联。
- `generate` 会为每个方法定义真实方法体，所以 `delegate` 是**编译期生成**，不是 `method_missing`。
- `try` 的边界很清楚：`nil` 返回 `nil`，非 nil 但方法不存在也返回 `nil`；`try!` 在方法不存在时抛 `NoMethodError`。
- `deep_merge` / `deep_merge!` 已经搬进 `ActiveSupport::DeepMergeable`，`Hash` 只是 `include` 了它。
- `blank?` / `present?` 在 `Object`、`NilClass`、`String` 等处各有一份实现——**同一个名字，多种语义**。
- 这些文件都是**按需 require**（`core_ext` 里每个文件单独 require 某个标准类），所以 `--skip-active-support` 或自定义加载顺序会影响行为。

<details markdown="1">
<summary>English</summary>

Core extensions are not a bag of monkey patches: each file defines one slice of behaviour when required. `delegate` now delegates code generation to `ActiveSupport::Delegation` (generated methods, not `method_missing`); `try` returns nil both for nil receivers and missing methods, while `try!` raises; `deep_merge` lives in `ActiveSupport::DeepMergeable` which `Hash` includes; and `blank?`/`present?` have per-class implementations with different semantics.

</details>

## 一、delegate：一句转交，生成真实方法

```ruby
# activesupport/lib/active_support/core_ext/module/delegation.rb:160-170
def delegate(*methods, to: nil, prefix: nil, allow_nil: nil, private: nil)
  ::ActiveSupport::Delegation.generate(
    self,
    methods,
    location: caller_locations(1, 1).first,
    to: to,
    prefix: prefix,
    allow_nil: allow_nil,
    private: private,
  )
end
```

源码：`activesupport/lib/active_support/core_ext/module/delegation.rb:160-170`。

```ruby
# activesupport/lib/active_support/delegation.rb:21
def generate(owner, methods, location: nil, to: nil, prefix: nil, allow_nil: nil, nilable: true, private: nil, as: nil, signature: nil)
```

源码：`activesupport/lib/active_support/delegation.rb:21`。

两个要点：

1. **`location:` 传的是 `caller_locations(1, 1).first`**——所以生成的方法在堆栈里指向你写 `delegate` 的那一行，而不是 Rails 内部。这是"可调试性"的设计；
2. 生成的是**真正的方法**（`define_method`/`class_eval`），所以 `respond_to?` 正确、IDE 能跳转，且没有 `method_missing` 的开销。

`allow_nil: true` 会生成 `target&.method` 形式；`private: true` 生成私有方法。这些选项都在 `generate` 里展开，不在 `delegate` 里。

<details markdown="1">
<summary>English</summary>

`delegate` forwards to `Delegation.generate`, passing `caller_locations(1, 1).first` so generated methods point at your call site in backtraces. Real methods are defined (not `method_missing`), which keeps `respond_to?` honest and avoids dispatch overhead; `allow_nil`/`private` are expanded inside `generate`.

</details>

## 二、try 与 try!：两种"方法不存在"

```ruby
# activesupport/lib/active_support/core_ext/object/try.rb:7 / :20
def try(*args, &block)
def try!
```

源码：`activesupport/lib/active_support/core_ext/object/try.rb:7`。

| 调用 | 接收者 nil | 方法不存在 |
| --- | --- | --- |
| `obj.try(:foo)` | `nil` | `nil` |
| `obj.try!(:foo)` | `nil` | **`NoMethodError`** |
| `nil.try(:foo)` | `nil`（`NilClass#try`，`:148`） | — |

`try` 的实现分两步：先在 `Object` 上判断 `respond_to?`，再 `public_send`；`NilClass` 覆写为恒 `nil`。
所以 `try` 的"安全"是有代价的：**它把拼写错误变成 nil**，这也是很多团队禁用 `try` 的原因。

`try!` 保留了 `respond_to?` 的检查但改成抛错——适合"我知道这个方法必须存在"的场景。

<details markdown="1">
<summary>English</summary>

`try` checks `respond_to?` and then `public_send`s, with `NilClass#try` always returning nil; `try!` raises when the method is missing. So `try` turns typos into nil, which is why some teams ban it.

</details>

## 三、deep_merge：已经搬进 DeepMergeable

```ruby
# activesupport/lib/active_support/core_ext/hash/deep_merge.rb:4-6
class Hash
  include ActiveSupport::DeepMergeable
```

源码：`activesupport/lib/active_support/core_ext/hash/deep_merge.rb:4-6`。

```ruby
# activesupport/lib/active_support/deep_mergeable.rb:29 / 34
def deep_merge(other, &block)
def deep_merge!(other, &block)
```

源码：`activesupport/lib/active_support/deep_mergeable.rb:29`。

8.x 把实现搬到 `ActiveSupport::DeepMergeable`，`Hash` 只是 include。这个整理有两个好处：

- 别的"像 Hash 的东西"可以 include 同一模块（例如自定义配置对象）；
- `deep_merge?`（`:49`）作为钩子，让实现能判断"这个 other 该不该递归合并"。

语义仍然要注意：**递归合并 Hash，数组是整体替换**（不是按索引合并）。想合并数组要自己传 block。

<details markdown="1">
<summary>English</summary>

The implementation moved to `ActiveSupport::DeepMergeable`, and `Hash` just includes it — so config-like objects can reuse it, and `deep_merge?` acts as a hook. The semantics are unchanged: hashes merge recursively, arrays are replaced wholesale unless you pass a block.

</details>

## 四、验证

```ruby
# core_ext_probe.rb —— bin/rails runner
class Invoice
  attr_reader :customer
  def initialize(c) = @customer = c
  delegate :name, to: :customer, allow_nil: true, prefix: true
end

c = Struct.new(:name).new("ACME")
i = Invoice.new(c)
puts i.customer_name                      # "ACME"
puts Invoice.instance_method(:customer_name).source_location.inspect
# 指向你写 delegate 的那一行（caller_locations）

puts Invoice.new(nil).customer_name       # nil（allow_nil）

obj = Object.new
puts obj.try(:nope).inspect               # nil
begin
  obj.try!(:nope)
rescue NoMethodError
  puts "try! raises"
end

h1 = { a: 1, b: { c: [1, 2] } }
h2 = { b: { d: 3 }, a: 9 }
p h1.deep_merge(h2)                       # 数组整体替换，Hash 递归
```

四个输出对应四个结论：**生成的方法指向调用点 / allow_nil / try 与 try! 的差别 / 数组不递归**。

<details markdown="1">
<summary>English</summary>

The probe shows `source_location` pointing at the `delegate` call, `allow_nil` behaviour, the `try` versus `try!` difference, and that `deep_merge` replaces arrays wholesale.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| `delegate` 的方法在堆栈里查不到定义处 | 老版本行为 | 8.x 已用 `caller_locations`，确认 gem 版本 |
| `try` 拼错方法名却没报错 | `try` 的语义就是吞 | 关键路径用 `try!` 或普通调用 |
| `deep_merge` 之后数组被覆盖 | 数组整体替换 | 传 block 自己合并 |
| 自定义配置对象想复用 deep_merge | 只有 Hash 有 | `include ActiveSupport::DeepMergeable` |
| 加载顺序导致方法缺失 | core_ext 是按需 require | 显式 `require "active_support/core_ext/..."` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Can't find where a delegated method is defined | Old behaviour | 8.x uses `caller_locations`; check the version |
| A typo in `try` returns nil silently | That's the semantics | Use `try!` or a direct call |
| `deep_merge` replaced an array | Arrays are replaced wholesale | Pass a block |
| A config object wants `deep_merge` | Only `Hash` has it | Include `ActiveSupport::DeepMergeable` |
| Methods missing due to load order | core_ext is required per file | Require the specific file |

</details>

## 参考

- `activesupport` 8.1.3：`lib/active_support/core_ext/module/delegation.rb`（`delegate`）、`lib/active_support/delegation.rb`（`generate`）、`lib/active_support/core_ext/object/try.rb`（`try`、`try!`）、`lib/active_support/core_ext/hash/deep_merge.rb` 与 `lib/active_support/deep_mergeable.rb`、`lib/active_support/core_ext/object/blank.rb`。
- [Concern](/posts/activesupport-concern/) · [ActiveSupport 源码研究](/learning/rails-activesupport/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activesupport/lib/active_support/core_ext/module/delegation.rb` | L160-L170 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/core_ext/module/delegation.rb#L160-L170) |
| `activesupport/lib/active_support/delegation.rb` | L21 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/delegation.rb#L21) |
| `activesupport/lib/active_support/core_ext/object/try.rb` | L7 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/core_ext/object/try.rb#L7) |
| `activesupport/lib/active_support/core_ext/hash/deep_merge.rb` | L4-L6 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/core_ext/hash/deep_merge.rb#L4-L6) |
| `activesupport/lib/active_support/deep_mergeable.rb` | L29 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/deep_mergeable.rb#L29) |

<!-- source-index:end -->
