---
title: "常量是槽位而不是类型：Zeitwerk 为什么能替掉经典 autoloader"
date: 2026-12-21 05:00:00 -0600
categories: [ruby, notes]
tags: [remote-ruby, ruby, rails, zeitwerk, autoloading, eager-loading, rails-7]
description: >-
  Xavier Noria 这期的核心一句是：`class` / `module` 关键字只是创建类对象并存进常量，
  常量只是存储槽（@00:41:51）。经典 autoloader 的根本限制就在这条之上——`const_missing`
  拿不到复现常量查找所需的信息（@00:44:11、@00:44:23）。这篇按「槽位 → 钩子失效 →
  Zeitwerk 契约 → 三个日常坑 → cache_classes 这个坏名字」走一遍，源码对到 Rails v8.1.3。
---

> 素材：Remote Ruby #188 — Joined by Xavier Noria，[remoteruby.com/2260490/episodes/13760953](https://www.remoteruby.com/2260490/episodes/13760953)。
> 原文摘录：[Remote Ruby 技术摘录](/posts/remote-ruby-technical-notes/) · 源码对照：`rails/rails` v8.1.3（仅当引用 Rails 源码）。
> 说明：本文是单期精读；节目里的数字均为口播、未复现，正文标「口播」。

自动加载这件事，几乎每个人都是「出错了才学一点」：`NameError: uninitialized constant`、生产环境
`Zeitwerk::NameError`、开发能跑生产 500。Xavier Noria 这期的价值在于，他把这些症状归到一个
很底层的事实上——**常量不是类型，只是一个存放类对象的槽位**。理解这一条，后面所有规则都不是规矩，
而是推论。

这篇按反面走到正面：先看这个语言事实，再看经典 autoloader 为什么注定失败，然后是 Zeitwerk 的契约、
三个日常会踩的坑，最后核对 `cache_classes` 这个名字为什么该被 `enable_reloading` 取代。

## TL;DR

- `class` / `module` 关键字做的事情是「创建类对象并存进常量」；常量与类对象完全解耦，常量可以删除、可以被重新指向（@00:41:43、@00:41:51）。
- 经典 autoloader 不是实现有 bug：「The problem is that the technique, the classic autoloader used was fundamentally limited」（@00:44:11），因为 `const_missing` 的执行上下文不足以复现 Ruby 的常量查找全过程（@00:44:23）。
- 这个想法想清楚在 2010/2011，但 Ruby 到 2018 年才有了让它落地所需的能力（@00:46:25）；迁移路径是 Rails 6.0/6.1 双加载器并存 → Rails 7 不再随框架发布经典加载器（@00:54:43）。
- 日常三个坑：带连字符的 gem 不被 `Zeitwerk.for_gem` 处理（@00:50:11）；`lib/rails/generators` 这类容器目录会被当成命名空间，于是有警告（@00:52:44）；只 push `autoload_paths` 忘了 `eager_load_paths`，开发正常、生产不加载（@00:57:17）。
- `cache_classes` 是个取反的名字（@00:55:41）。Rails v8.1.3 里 `config.enable_reloading` 与 `reloading_enabled?` 已经就位：`railties/lib/rails/application/configuration.rb:375-385`。

<details markdown="1">
<summary>English</summary>

Autoloading is one of those topics everyone learns only when it breaks: `NameError: uninitialized constant`, `Zeitwerk::NameError` in production, "works in dev, 500 in prod". Xavier Noria's value in this episode is that he traces all of those symptoms back to one low-level fact — **a constant is not a type, it is a slot holding a class object**. Once you accept that, the rest of the rules stop being rules and become corollaries.

This post walks from the negative case to the positive one: the language fact, why the classic autoloader was doomed, Zeitwerk's contract, three everyday traps, and finally why `cache_classes` deserves to be replaced by `enable_reloading`.

- The `class` / `module` keywords create a class object and store it in a constant; constants and class objects are fully decoupled, so a constant can be removed or re-pointed (@00:41:43, @00:41:51).
- The classic autoloader was not buggy: "The problem is that the technique, the classic autoloader used was fundamentally limited" (@00:44:11), because `const_missing`'s execution context cannot reproduce Ruby's constant lookup (@00:44:23).
- The idea was clear by 2010/2011, but Ruby only had the needed capability in 2018 (@00:46:25); migration went Rails 6.0/6.1 dual loaders → Rails 7 no longer ships the classic loader (@00:54:43).
- Three everyday traps: hyphenated gems are not handled by `Zeitwerk.for_gem` (@00:50:11); container directories like `lib/rails/generators` get treated as namespaces, hence the warning (@00:52:44); pushing only `autoload_paths` and forgetting `eager_load_paths` works in dev and breaks production (@00:57:17).
- `cache_classes` is a negated name (@00:55:41). Rails v8.1.3 already has `config.enable_reloading` and `reloading_enabled?`: `railties/lib/rails/application/configuration.rb:375-385`.

</details>

## 一、语言事实：常量是槽位，类对象才是值

Xavier 这期最反直觉的一句：

> "Ruby 的 `class` / `module` 关键字只是创建类对象并存进常量" —— @00:41:43

> "常量与类对象完全解耦：常量只是存储槽，不是类型/命名空间实体" —— @00:41:51

代码比解释更直白：

```ruby
Billing = Class.new            # 创建一个匿名类，存进常量 Billing
Ledger  = Billing              # 两个常量，一个类对象

Billing.equal?(Ledger)         # => true
Billing.name                   # => "Billing"（名字来自第一次被赋值的常量）

Object.send(:remove_const, :Billing)
Billing                        # NameError: uninitialized constant Billing
Ledger.class                   # => Class，类对象还在，只是少了一个入口
```

三个推论，每一个都直接对应一条自动加载规则：

1. **常量可以被删除、重新赋值**，所以「常量存在」不等于「这个类已经定义过」。
2. **同一个类对象可以有多个常量指向它**，所以「常量名」不能反推「类身份」。
3. **`name` 是类对象第一次被赋给常量时确定的**，所以重命名常量不会重命名类——这也是为什么
   Zeitwerk 的期望常量名一旦和文件名不符，报错信息里会出现「期望 A，却定义了 B」。

<details markdown="1">
<summary>English</summary>

The most counterintuitive line in the episode:

> "Ruby's `class` / `module` keywords merely create a class object and store it in a constant" — @00:41:43

> "Constants and class objects are completely decoupled: a constant is only a storage slot, not a type or namespace entity" — @00:41:51

Code is clearer than commentary:

```ruby
Billing = Class.new            # 创建一个匿名类，存进常量 Billing
Ledger  = Billing              # 两个常量，一个类对象

Billing.equal?(Ledger)         # => true
Billing.name                   # => "Billing"（名字来自第一次被赋值的常量）

Object.send(:remove_const, :Billing)
Billing                        # NameError: uninitialized constant Billing
Ledger.class                   # => Class，类对象还在，只是少了一个入口
```

Three corollaries, each mapping to an autoloading rule:

1. **Constants can be removed and reassigned**, so "the constant exists" does not mean "this class was already defined".
2. **One class object can have several constants pointing at it**, so a constant name cannot be used to infer class identity.
3. **`name` is fixed when the object is first assigned to a constant**, so renaming the constant does not rename the class — which is why Zeitwerk's "expected A, defined B" error message exists.

</details>

## 二、经典 autoloader 的根本限制：钩子信息不够

> "The problem is that the technique, the classic autoloader used was fundamentally limited" —— @00:44:11

> "执行上下文不足以复现 Ruby 的常量查找全过程" —— @00:44:23

拆开看就懂了。经典加载器的全部依据是 `Kernel#const_missing` 这一个回调：它拿到的参数只有一个
缺失的 Symbol，而不是「从哪个 cref 出发的一次查找」。

Ruby 的常量查找是「词法作用域链 + 祖先链」的合并，`const_missing` 只拿到**缺失的那个名字**。
它不知道调用方在哪个 `module` 里，也不知道这条查找路径上之前有没有别的同名常量被跳过，所以
「按名字猜文件名」这条路必然在某些结构下猜错——尤其是有同名常量的深层命名空间。

这不是实现质量问题，是钩子选错了位置。这也解释了时间线为什么这么长：

| 时间 | 发生了什么 |
| --- | --- |
| 2010 / 2011（口播背景） | 想清楚经典加载器的限制（@00:46:25 之前） |
| 2018（口播，@00:46:25） | Ruby 有了让新方案能落地的能力 |
| Rails 6.0 / 6.1 | 双加载器并存：经典 + Zeitwerk |
| Rails 7（口播，@00:54:43） | 不再随框架发布经典加载器 |

<details markdown="1">
<summary>English</summary>

> "The problem is that the technique, the classic autoloader used was fundamentally limited" — @00:44:11

> "The execution context is not enough to reproduce Ruby's whole constant lookup" — @00:44:23

Spelling it out makes it obvious. The classic loader rests entirely on one callback, `Kernel#const_missing`, which receives a single missing Symbol — not "a lookup starting from some cref".

Ruby's constant lookup merges the lexical scope chain with the ancestor chain, and `const_missing` only receives **the missing name**. It does not know which `module` the caller sits in, nor whether another constant with the same name was skipped earlier along the path, so "guess the filename from the name" must fail for some structures — especially deep namespaces that contain same-named constants.

That is not an implementation-quality problem; the hook is in the wrong place. It also explains the long timeline:

| Time | What happened |
| --- | --- |
| 2010 / 2011 (spoken context) | The classic loader's limitation became clear (before @00:46:25) |
| 2018 (spoken, @00:46:25) | Ruby gained the capability that made the new approach feasible |
| Rails 6.0 / 6.1 | Two loaders coexist: classic + Zeitwerk |
| Rails 7 (spoken, @00:54:43) | The classic loader is no longer shipped |

</details>

## 三、Zeitwerk 的契约：文件路径就是常量路径

Zeitwerk 把问题反过来解：不再在「查找失败」时猜，而是**在加载时就把每个文件注册成 autoload**。
于是 Ruby 自己的常量查找就是唯一真相，不存在第二次猜测。

```text
app/models/user.rb               -> User
app/models/admin/role.rb         -> Admin::Role
app/services/billing/invoice.rb  -> Billing::Invoice
```

三条硬规则：

- 目录名必须 camelize 成命名空间：`admin/` → `Admin`；
- 文件名必须 camelize 成常量：`invoice.rb` → `Invoice`；
- 命名空间目录本身可以不写 `admin.rb`（implicit namespace），也可以写（explicit），但不能再写别的常量。

给 gem 用的入口是一行，但顺序很讲究：

```ruby
# lib/my_gem.rb（Zeitwerk README 的 for_gem 用法）
require "zeitwerk"
loader = Zeitwerk::Loader.for_gem
loader.setup

module MyGem
  # setup 之后才定义主模块，此时引用项目内常量已经能正常解析
  include MyLogger
end
```

`setup` 必须在主模块定义**之前**：主模块里的 `include MyLogger` 会立刻触发常量查找，如果自动加载
还没装上，这一行就是 `NameError`。

名字不合惯例时用 inflector 兜住，不要改文件名去迁就缩写：

```ruby
# config/initializers/zeitwerk.rb
Rails.autoloaders.main.inflector.inflect(
  "html_parser" => "HTMLParser",
  "oauth_client" => "OAuthClient"
)
```

<details markdown="1">
<summary>English</summary>

Zeitwerk flips the problem: instead of guessing when a lookup fails, it **registers every file as an autoload when loading**. Ruby's own constant lookup then becomes the single source of truth, with no second guess.

```text
app/models/user.rb               -> User
app/models/admin/role.rb         -> Admin::Role
app/services/billing/invoice.rb  -> Billing::Invoice
```

Three hard rules:

- Directory names must camelize into namespaces: `admin/` → `Admin`.
- File names must camelize into constants: `invoice.rb` → `Invoice`.
- A namespace directory may omit its own `admin.rb` (implicit namespace) or include it (explicit), but must not define other constants in it.

The gem entry point is one line, but order matters:

```ruby
# lib/my_gem.rb（Zeitwerk README 的 for_gem 用法）
require "zeitwerk"
loader = Zeitwerk::Loader.for_gem
loader.setup

module MyGem
  # setup 之后才定义主模块，此时引用项目内常量已经能正常解析
  include MyLogger
end
```

`setup` must come **before** the main module: `include MyLogger` triggers a constant lookup immediately, and with autoloading not yet installed that line is a `NameError`.

When names do not fit the convention, fix it in the inflector instead of renaming files to accommodate an acronym:

```ruby
# config/initializers/zeitwerk.rb
Rails.autoloaders.main.inflector.inflect(
  "html_parser" => "HTMLParser",
  "oauth_client" => "OAuthClient"
)
```

</details>

## 四、三个日常坑：连字符、容器目录、eager load

**坑一：带连字符的 gem。** `Zeitwerk.for_gem` 一行接入，但它不处理带连字符的名字（@00:50:11），
按惯例要自己处理。原因在 inflector 的实现上——它只按 `_` 切分：

```ruby
require "zeitwerk"
Zeitwerk::Inflector.new.camelize("folks_bar", nil)  # => "FolksBar"
Zeitwerk::Inflector.new.camelize("folks-bar", nil)  # => "Folks-bar"
```

`"Folks-bar"` 不是合法的常量路径，所以 `folks-bar` 这种 gem 名不能靠默认 inflector 直接映射成
`FolksBar`。要么在 gemspec 层的目录结构上避开连字符，要么显式指定常量名。

**坑二：`lib/rails/generators` 会被当成命名空间。** 这类目录只是「放模板和生成器的容器」，
不构成命名空间，所以 Zeitwerk 会警告（@00:52:44）。README 给的两种处理方式：

```ruby
# lib/my_gem.rb
loader.ignore("#{__dir__}/generators")          # 这个目录不归加载器管
Zeitwerk::Loader.for_gem(warn_on_extra_files: false)  # 或者：确认无妨，关掉警告
```

**坑三：只 push `autoload_paths`，忘了 `eager_load_paths`。** 开发环境用自动加载，一切正常；
生产 `eager_load = true` 时这些目录根本不会被加载（@00:57:17）。当时给出的计划是「push
`autoload_paths` 时自动 eager load，特例走 loader API」（@00:57:39）。

v8.1.3 里这件事的现状可以直接查：

```ruby
# railties/lib/rails/application/configuration.rb:490-500（config.autoload_lib）
def autoload_lib(ignore:)
  lib = root.join("lib")
  autoload_paths << lib.to_s
  eager_load_paths << lib.to_s      # 两个都 push，这才是对的写法
  Rails.autoloaders.main.ignore(Array.wrap(ignore).map { lib.join(_1) })
end
```

而 `_all_autoload_paths` 是从 eager load 路径合并出来的，方向是「eager → autoload」，不是反过来
（`railties/lib/rails/engine.rb:721-728`）。所以手动 `config.autoload_paths << ...` 仍然只影响自动加载，
不影响预加载——这个坑到 8.1 也没有自动消失。

<details markdown="1">
<summary>English</summary>

**Trap one: hyphenated gems.** `Zeitwerk.for_gem` is a one-line integration, but it does not handle hyphenated names (@00:50:11); by convention you handle it yourself. The reason sits in the inflector, which only splits on `_`:

```ruby
require "zeitwerk"
Zeitwerk::Inflector.new.camelize("folks_bar", nil)  # => "FolksBar"
Zeitwerk::Inflector.new.camelize("folks-bar", nil)  # => "Folks-bar"
```

`"Folks-bar"` is not a legal constant path, so a gem named `folks-bar` cannot map to `FolksBar` through the default inflector. Either avoid hyphens in the gemspec-level layout or state the constant name explicitly.

**Trap two: `lib/rails/generators` is treated as a namespace.** Such directories are just containers for templates and generators, not namespaces, so Zeitwerk warns (@00:52:44). The README offers two fixes:

```ruby
# lib/my_gem.rb
loader.ignore("#{__dir__}/generators")          # 这个目录不归加载器管
Zeitwerk::Loader.for_gem(warn_on_extra_files: false)  # 或者：确认无妨，关掉警告
```

**Trap three: pushing only `autoload_paths` and forgetting `eager_load_paths`.** Development uses autoloading and everything looks fine; in production with `eager_load = true` those directories are never loaded (@00:57:17). The plan at the time was to eager load automatically whenever `autoload_paths` is pushed, with exceptions going through the loader API (@00:57:39).

In v8.1.3 you can check where this stands:

```ruby
# railties/lib/rails/application/configuration.rb:490-500（config.autoload_lib）
def autoload_lib(ignore:)
  lib = root.join("lib")
  autoload_paths << lib.to_s
  eager_load_paths << lib.to_s      # 两个都 push，这才是对的写法
  Rails.autoloaders.main.ignore(Array.wrap(ignore).map { lib.join(_1) })
end
```

And `_all_autoload_paths` is derived by merging eager load paths — the direction is "eager → autoload", not the reverse (`railties/lib/rails/engine.rb:721-728`). A manual `config.autoload_paths << ...` therefore still affects autoloading only, never eager loading; this trap did not disappear by 8.1.

</details>

## 五、`cache_classes` 这个坏名字，和它的替代品

> "Config cache classes is a Boolean in the flag that tells you if you want to reload or not" —— @00:55:41

名字和语义取反了：你设的是「缓存类」，但真正决定的是「要不要重载」。读代码时每个人都要在心里
再取一次反，这就是 bug 的温床——尤其在 `if !config.cache_classes` 这种双重否定里。

v8.1.3 已经有语义正确的接口：

```ruby
# railties/lib/rails/application/configuration.rb:375-385
def reloading_enabled?
  enable_reloading
end

def enable_reloading
  !cache_classes
end

def enable_reloading=(value)
  self.cache_classes = !value
end
```

三点值得注意：

1. **`reloading_enabled?` 和 `enable_reloading` 是同一个值**，前者是给调用方读的谓词，后者是配置项；
   旧代码用 `config.cache_classes` 依然能跑，语义仍然是取反的。
2. **默认值来自环境**：官方指南写明 `config.enable_reloading` 在开发默认 `true`、生产默认 `false`，
   并且 `config.cache_classes` 等价于 `!config.enable_reloading`（[Autoloading and Reloading Constants](https://guides.rubyonrails.org/autoloading_and_reloading_constants.html)）。
3. **控制台不重载**：即使 `enable_reloading` 为真，console 里也没有文件监听，要手动 `reload!`。
   这解释了「改了代码，rails console 里还是旧的」——不是缓存，是设计。

<details markdown="1">
<summary>English</summary>

> "Config cache classes is a Boolean in the flag that tells you if you want to reload or not" — @00:55:41

The name is the inverse of the meaning: you set "cache classes", but what it actually decides is "reload or not". Every reader has to negate it mentally, which is exactly where bugs breed — especially in double negations like `if !config.cache_classes`.

v8.1.3 already exposes correctly named APIs:

```ruby
# railties/lib/rails/application/configuration.rb:375-385
def reloading_enabled?
  enable_reloading
end

def enable_reloading
  !cache_classes
end

def enable_reloading=(value)
  self.cache_classes = !value
end
```

Three things to note:

1. **`reloading_enabled?` and `enable_reloading` are the same value**: the first is the predicate callers read, the second is the setting. Old code using `config.cache_classes` still works and is still negated.
2. **Defaults come from the environment**: the guide states `config.enable_reloading` is `true` by default in development and `false` in production, and `config.cache_classes` is equivalent to `!config.enable_reloading` ([Autoloading and Reloading Constants](https://guides.rubyonrails.org/autoloading_and_reloading_constants.html)).
3. **The console does not reload**: even with `enable_reloading` true there is no file watcher in a console, so you call `reload!` yourself. That explains "I changed the code but the console still shows the old version" — it is design, not caching.

</details>

## 要做什么

| 场景 | 动作 |
| --- | --- |
| 新增目录到自动加载路径 | 用 `config.autoload_lib(ignore: %w[assets tasks])`，它同时 push `autoload_paths` 与 `eager_load_paths` |
| 手动 push 了一个路径 | 同时 push 到 `eager_load_paths`，否则生产 eager load 时不加载 |
| gem 名带连字符（`folks-bar`） | 不要指望默认 inflector；用显式常量名或调整 `lib/` 结构 |
| 常量名与文件名不符（缩写、历史命名） | `Rails.autoloaders.main.inflector.inflect("html_parser" => "HTMLParser")` |
| `lib/` 下有不参与加载的目录 | `loader.ignore(...)`；确认无妨时用 `warn_on_extra_files: false` |
| 升级到 Rails 7+ | 经典加载器已不再发布，`require_dependency` 该清理了 |
| 读别人的配置代码 | 优先看 `config.enable_reloading`；看到 `cache_classes` 记得取反 |
| 控制台里改了代码不生效 | 这就是设计：console 无文件监听，手动 `reload!` |

<details markdown="1">
<summary>English</summary>

| Case | Action |
| --- | --- |
| Adding a directory to the autoload paths | Use `config.autoload_lib(ignore: %w[assets tasks])`, which pushes both `autoload_paths` and `eager_load_paths` |
| Pushing a path by hand | Push it into `eager_load_paths` as well, or production eager loading skips it |
| A hyphenated gem name (`folks-bar`) | Do not rely on the default inflector; state the constant name or restructure `lib/` |
| Constant name does not match the file (acronyms, legacy names) | `Rails.autoloaders.main.inflector.inflect("html_parser" => "HTMLParser")` |
| Directories under `lib/` that must not be loaded | `loader.ignore(...)`; when it is truly fine, `warn_on_extra_files: false` |
| Upgrading to Rails 7+ | The classic loader is gone; clean up `require_dependency` |
| Reading someone else's config | Prefer `config.enable_reloading`; negate `cache_classes` when you see it |
| Code changes do not show up in the console | By design: no file watcher in a console; call `reload!` |

</details>

## 参考

- [Remote Ruby #188 — Joined by Xavier Noria](https://www.remoteruby.com/2260490/episodes/13760953)
- [fxn/zeitwerk（README：for_gem、inflector、extra files 警告）](https://github.com/fxn/zeitwerk)
- [Autoloading and Reloading Constants（Rails Guides）](https://guides.rubyonrails.org/autoloading_and_reloading_constants.html)：`config.autoload_lib`、`config.enable_reloading` 与 `cache_classes` 的等价关系、控制台不重载
- 站内：[Remote Ruby 技术摘录](/posts/remote-ruby-technical-notes/)

<details markdown="1">
<summary>English</summary>

- [Remote Ruby #188 — Joined by Xavier Noria](https://www.remoteruby.com/2260490/episodes/13760953)
- [fxn/zeitwerk (README: for_gem, inflector, extra-files warning)](https://github.com/fxn/zeitwerk)
- [Autoloading and Reloading Constants (Rails Guides)](https://guides.rubyonrails.org/autoloading_and_reloading_constants.html): `config.autoload_lib`, the equivalence between `config.enable_reloading` and `cache_classes`, no reloading in the console
- On this site: [Remote Ruby technical notes](/posts/remote-ruby-technical-notes/)

</details>

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（Rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `railties/lib/rails/application/configuration.rb` | L375-L385 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application/configuration.rb#L375-L385) |
| `railties/lib/rails/engine.rb` | L721-L728 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/engine.rb#L721-L728) |

<!-- source-index:end -->
