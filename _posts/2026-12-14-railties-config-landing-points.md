---
title: "config.foo 到底落在哪：三种落点与一个没有 schema 的 Custom"
date: 2026-12-14 12:15:00 -0600
categories: [rails, internals]
tags: [rails, railties, configuration, load-defaults, config-x, railtie, boot]
description: >-
  config.foo 不是统一机制：它可能落在 Application::Configuration 的 attr_accessor、落在 Railtie::Configuration 的
  类级 @@options（method_missing 兜底），也可能落在 config.x 的 Custom 里。三种落点的校验强度完全不同。
---

> 素材：`railties` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 相关：[Rails 怎么启动](/posts/rails-boot-initializers/)（配置在 initializer 里被读）、[bin/rails](/posts/railties-bin-rails-command/)（boot 之前的一切）。

`config.whatever = value` 看起来是一个对象上的普通赋值，实际上 Rails 里有**三套不同的实现**在接这个调用。
分不清这三者，就会出现"拼错了没报错""load_defaults 之后行为变了""gem 里的配置和我写的冲突"这类问题。

## TL;DR

- `Rails.application.config` 是 `Application::Configuration` 实例；`initialize` 里逐条硬写默认值（`attr_accessor`）。
- `load_defaults(target_version)` 同在一个类里，按版本覆盖一批默认值——**它是"默认值快照"，不是"新特性开关"**。
- `Rails::Railtie::Configuration` 用**类变量 `@@options`**（所有 railtie 共享）存"没有显式访问器"的配置，靠 `method_missing` 兜底。
- `config.x.foo` 走 `Application::Configuration::Custom`：`method_missing` 存进一个 Hash，读时懒建 `OrderedOptions`——**没有 schema，拼错不报错**。
- 判断落点的方法：`config.respond_to?(:foo)` 为 true 才是真访问器；否则要么走 `@@options`，要么你自己在用 `config.x`。
- 实践建议：**关键配置不要放 `config.x`**，它接受任何拼写，且只在你读的时候才会暴露为空。

<details markdown="1">
<summary>English</summary>

`config.foo = value` has three different implementations behind it: a real `attr_accessor` on `Application::Configuration`, the class-level `@@options` bag on `Railtie::Configuration` (shared by every railtie, filled by `method_missing`), and `config.x`, which is an `Application::Configuration::Custom` that stores anything and lazily builds `OrderedOptions`. Only the first validates names; `load_defaults` rewrites defaults per target version. Rule of thumb: `config.respond_to?(:foo)` is the quickest way to know which bucket you're in, and `config.x` is the wrong place for anything critical.

</details>

## 一、两个真实现：Configuration 与 load_defaults

```ruby
# railties/lib/rails/application.rb:453
def config # :nodoc:
```

源码：`railties/lib/rails/application.rb:453`。

```ruby
# railties/lib/rails/application/configuration.rb:31 / :94
def initialize(*)
...
def load_defaults(target_version)
```

源码：`railties/lib/rails/application/configuration.rb:31`。

`Application::Configuration` 是一个普通类：**默认值写在 `initialize` 里**（一长串 `@foo = ...`），
`config.foo` 就是在读这些实例变量。`load_defaults 8.1` 则是一组按版本分支的覆盖——它改的是同一批默认值。

两个常见误解：

- 以为 `load_defaults` 是"打开新特性"：它其实是**把默认值切到那个版本的快照**，新特性一直都在，只是默认关/开不同；
- 以为没写 `load_defaults` 就是"最新行为"：不写就是**旧的默认值**，这解释了升级 gem 后行为不一致。

## 二、Railtie 的 @@options：method_missing 兜底

```ruby
# railties/lib/rails/railtie/configuration.rb:7-9
class Configuration
  def initialize
    @@options ||= {}
  end
```

源码：`railties/lib/rails/railtie/configuration.rb:7-9`。

```ruby
# :99-110
def method_missing(name, *args, &blk)
  if name.end_with?("=")
    key = name[0..-2].to_sym
    if actual_method?(key)
      raise NoMethodError.new("Cannot assign to `#{key}`, it is a configuration method")
    end
    @@options[key] = args.first
  elsif @@options.key?(name)
    @@options[name]
  else
    super
  end
end
```

源码：`railties/lib/rails/railtie/configuration.rb:99-110`。

三个细节值得记：

1. **`@@options` 是类变量**：所有继承 `Rails::Railtie::Configuration` 的配置对象共享同一张表，所以"某个 railtie 的 config 和另一个的 config 互相看得见"；
2. **`actual_method?` 保护**：如果这个名字是真实定义的方法，赋值会抛 `NoMethodError`——防止你无意中覆盖 `config.eager_load` 这种；
3. 读一个**从未写过**的键会 `super` → `NoMethodError`。所以 `config.foo`（不带 `=`）拼错时会立刻报错，而 `config.foo = 1` 拼错则静默存进去。

这就是"写错了不报错、读的时候才炸"的机制来源。

<details markdown="1">
<summary>English</summary>

`@@options` is a class variable shared across every railtie configuration, so one railtie's ad-hoc config is visible to another. `actual_method?` guards real methods: assigning to one raises instead of clobbering `config.eager_load`. Reading a never-written key falls through to `super`, so a typo on read raises immediately while a typo on write is stored silently — exactly the asymmetry that bites people.

</details>

## 三、config.x：没有任何校验

```ruby
# railties/lib/rails/application/configuration.rb:620-640
class Custom # :nodoc:
  def initialize
    @configurations = Hash.new
  end

  def method_missing(method, *args)
    if method.end_with?("=")
      @configurations[:"#{method[0..-2]}"] = args.first
    elsif args.empty?
      @configurations.fetch(method) {
        @configurations[method] = ActiveSupport::OrderedOptions.new
      }
    else
      raise ArgumentError, "wrong number of arguments ..."
    end
  end

  def respond_to_missing?(symbol, _)
    true
  end
```

源码：`railties/lib/rails/application/configuration.rb:620-640`。

`config.x.something` 落到这个类：**任何名词都合法**（`respond_to_missing?` 恒真），读不存在的键会懒建一个空 `OrderedOptions`。
所以：

- `config.x.payment_gatewy` 不会报错，只会拿到一个空对象，后续 `nil` 才炸；
- 它适合**临时开关、实验参数**，不适合必须存在的配置；
- 想要"必须有值"就用 `Rails.application.config_for(:payment)`（读 `config/payment.yml`）或自己加校验 initializer。

<details markdown="1">
<summary>English</summary>

`config.x` accepts any name (`respond_to_missing?` always true) and lazily creates an empty `OrderedOptions` on read, so a typo yields an empty object and fails later. It is fine for experiments; for required settings use `config_for(:name)` (a YAML file) or add a validating initializer.

</details>

## 四、验证：三种落点各试一次

```ruby
# config_probe.rb —— bin/rails runner
cfg = Rails.application.config

puts cfg.respond_to?(:eager_load)        # true（真访问器）
puts cfg.respond_to?(:not_a_setting)     # false（会走 method_missing 或 Custom）

cfg.not_a_setting = 1                    # 存进 railtie 的 @@options
puts cfg.not_a_setting                   # 1

cfg.x.anything_you_like = "x"
puts cfg.x.anything_you_like             # "x"
puts cfg.x.typo_is_silent.class          # ActiveSupport::OrderedOptions

# 读一个从未写过的非 x 配置
begin
  cfg.definitely_missing
rescue NoMethodError => e
  puts "raises: #{e.class}"
end
```

四行结论：**真访问器 / method_missing 存储 / config.x 任性 / 读未知键报错**。

<details markdown="1">
<summary>English</summary>

The probe walks all three buckets: a real accessor, a `method_missing`-stored key, `config.x` accepting anything, and a read of a never-written key raising `NoMethodError`.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| gem 里读不到我设的配置 | 写进了 `@@options` 但 gem 读的是自己的命名空间 | 用 `config.gem_name.foo` 这种嵌套命名 |
| 拼错的配置没报错 | `config.x` 或 `method_missing` 的写路径 | 关键配置改用 `config_for` + 显式校验 |
| 升级后默认值变了 | `load_defaults` 目标版本没动 | 显式写 `config.load_defaults 8.1` 并跑测试 |
| `config.x` 读出来是空对象 | 从未赋值 | 加启动校验：`raise if config.x.foo.blank?` |
| 想覆盖某个 railtie 的内置配置 | 它可能是真方法 | 看 `respond_to?`；真方法要改由其 own 的配置项 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| A gem can't see my setting | Stored in `@@options` under another namespace | Nest it: `config.gem_name.foo` |
| A typo didn't raise | `config.x` or the write path of `method_missing` | Use `config_for` plus explicit validation |
| Defaults changed after an upgrade | `load_defaults` target not bumped | Set it explicitly and run the suite |
| `config.x` reads as an empty object | Never assigned | Validate at boot |
| Can't override a railtie setting | It's a real method | Check `respond_to?`; override the right key |

</details>

## 参考

- `railties` 8.1.3：`lib/rails/application.rb`（`config`）、`lib/rails/application/configuration.rb`（`initialize`、`load_defaults`、`Custom`）、`lib/rails/railtie/configuration.rb`（`@@options`、`method_missing`）。
- [Rails 怎么启动](/posts/rails-boot-initializers/) · [Rails 源码地图](/learning/rails-source-map/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `railties/lib/rails/application.rb` | L453 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application.rb#L453) |
| `railties/lib/rails/application/configuration.rb` | L31 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application/configuration.rb#L31) |
| `railties/lib/rails/application/configuration.rb` | L620-L640 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application/configuration.rb#L620-L640) |
| `railties/lib/rails/railtie/configuration.rb` | L7-L9 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/railtie/configuration.rb#L7-L9) |
| `railties/lib/rails/railtie/configuration.rb` | L99-L110 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/railtie/configuration.rb#L99-L110) |

<!-- source-index:end -->
