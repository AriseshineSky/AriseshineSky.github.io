---
title: "写并发布第一个 gem：从 bundle gem 到 Trusted Publishing 的完整路径"
date: 2026-12-10 13:00:00 +0800
categories: [rails-talks, gems]
tags: [ruby, gems, rubygems, bundler, trusted-publishing, release, guides]
description: >-
  Searls 2021 给出 15 分钟的骨架，RubyGems 官方 Patterns 给出命名与加载规则，Jenny Shen 2023 解释
  发布之后你的 gemspec 进了谁的依赖图。这篇把三者串成一条可执行路径，并用本机 ruby 3.3.8 /
  RubyGems 3.5.22 / Bundler 4.0.6 实测：骨架里 6 个 TODO 不填，`gem build` 直接失败而不只是警告；
  `rake release` 的 tag 在 `gem push` 之前就推走了，且没有 dry-run。
---

> 素材：Justin Searls [How to Make a Gem of a Gem](https://www.youtube.com/watch?v=tOX_W1dyx7A)（RubyConf 2021）·
> [guides.rubygems.org/patterns](https://guides.rubygems.org/patterns/)（2026-12-10 访问）·
> Jenny Shen [Demystifying the Ruby package ecosystem](https://youtu.be/kaRhg3QDzFY)（Rails World 2023）。
> 动手部分在本机跑：`ruby 3.3.8` / `RubyGems 3.5.22` / `Bundler 4.0.6`，命令与输出都是 2026-12-10 的真实结果。
> 相关：[gem 结构与 Ruby 工程化 talk 清单](/posts/gem-structure-and-ruby-engineering-talks/) ·
> [RubyGems 的四年加固](/posts/rubygems-supply-chain-hardening/) ·
> [compact index 精读](/posts/rubygems-compact-index/)。

「写一个 gem」这件事的门槛比想象中低，比想象中脏。低是因为 `bundle gem` 一条命令给你一个能跑的骨架；
脏是因为骨架里塞了 6 个 `TODO`，而 RubyGems 从 3.2（2021 年初）起就对其中几个 metadata 做硬校验——
带着 `TODO` 打 `.gem` 不是警告，是直接失败。Searls 2021 那场 15 分钟的 talk 是这条路上最短的引子（他还在台上现场发布了
`bored` 这个 gem），但它录在 2021 年：那时发布只有一条路——`~/.gem/credentials` 加 MFA code，
而 Jenny Shen 2023 在 Rails World 台上说的 OIDC 发布"还在 alpha"。三年后它已经是官方 guides 里的一章。

所以这篇的顺序是：**骨架先从 Searls 拿，规则从官方 Patterns 拿，发布之后的事从 Jenny Shen 拿**，
中间夹一段在本机真实跑完的验证——包括那些只有动手才会撞到的坑。

## TL;DR

- `bundle gem` 生成的 6 个 `TODO` 里，`homepage_uri` / `source_code_uri` / `changelog_uri` 不改成
  合法 URL，`gem build` 会抛 `Gem::InvalidSpecificationException`（这条校验从 RubyGems 3.2 起就有，
  Searls 的演示里填了真 URL 所以没撞上）；`allowed_push_host` 那个 `TODO` 会让 `rake release`
  真的往 `https://example.com` 推。
- 生成的第二个测试是 `assert false`——**默认任务一开始就是红的**，Searls 当年的做法是"删掉测试让构建变绿"，然后立刻写真的。
- `rake release` 是四步的依赖链：`build` → `release:guard_clean` → `release:source_control_push`
  → `release:rubygem_push`。**tag 在 `gem push` 之前就推到远端了**，且没有 dry-run；
  只想打 tag 用 `gem_push=no rake release`。
- 打进 `.gem` 的文件由 gemspec 的 `git ls-files` 加一个 reject 列表决定；实测 `test/`、`bin/`、
  `Gemfile` 不进包，`Rakefile`、`sig/`、`CHANGELOG.md` 进包。**白名单之外的东西不该出现**，
  因为推送出去的密钥无法靠 yank 收回。
- 版本号在 RubyGems 上**永不复用**：yank 一个版本不会释放它的号，修 bug 只能发新版本。
- 发布通道从 2021 的"长期 token 落在 `~/.gem/credentials`"变成 2026 的
  **Trusted Publishing**：`id-token: write` + `rubygems/release-gem@v1`，推一个 git tag 就发布，
  仓库里没有任何长期凭据。
- gemspec 里的依赖用**乐观约束**（`>= 2.2`）；`~> 2.2` 会把你用户整张依赖图锁住——官方 versioning
  guide 明确建议前者。
- 发布之后你就在别人的依赖图里：`gem install` 会解包、跑扩展、把代码加载进对方进程。
  MFA、files 白名单、Trusted Publishing 这三件事不是"公司规范"，是你作为作者能做的全部。
- Searls 的四 C（clarity / color / carat / cut）可以直接翻译成四条检查项：能不能在没有 Rails 的
  环境里跑、有没有 fork 上游、配置开关有几个 2^N、单测覆盖率够不够。

<details markdown="1">
<summary>English</summary>

- Six `TODO`s ship in the generated gemspec. Leave the three metadata URLs unresolved and
  `gem build` raises `Gem::InvalidSpecificationException` (true since RubyGems 3.2.0, 2021); leave
  `allowed_push_host` at its `TODO` and `rake release` pushes to `https://example.com`.
- The generated second test is `assert false`, so the default task is red from minute one. Delete it,
  get green, write the real one — Searls' order on stage, still the fastest.
- `rake release` is `build` → `release:guard_clean` → `release:source_control_push` →
  `release:rubygem_push`. The tag is pushed *before* `gem push`, and there is no dry run.
  `gem_push=no rake release` tags only.
- The payload is `git ls-files` minus a reject list: `test/`, `bin/`, `Gemfile` excluded;
  `Rakefile`, `sig/`, `CHANGELOG.md` included. Anything outside that allowlist is a leak yanking
  cannot recall.
- A version number on RubyGems.org is never reused; yanking does not free it.
- Publishing moved from long-lived tokens in `~/.gem/credentials` (2021) to **Trusted Publishing**
  with OIDC: `id-token: write` plus `rubygems/release-gem@v1`, release by pushing a tag.
- Use optimistic constraints (`>= 2.2`) in a gemspec; `~> 2.2` locks your users' whole graph.
- Once published you live in someone else's dependency graph: `gem install` unpacks, compiles
  extensions and loads your code in their process.
- Searls' four Cs become four checks: runs without Rails, did you fork upstream, how many `2^N`
  switches, is the unit suite real.

</details>

## 一、三条素材各管一段

| 素材 | 时间 | 解决的问题 | 不管什么 |
| --- | --- | --- | --- |
| Searls《How to Make a Gem of a Gem》 | RubyConf 2021 | 骨架、`rake release`、现场发布、四 C 的取舍 | 2021 年的凭据与发布通道 |
| guides.rubygems.org/patterns | 持续更新 | 命名、`$LOAD_PATH` 与 `require` 的规则 | 版本与依赖（已拆到 `/versioning`、`/gemfile-and-gemspec`） |
| Jenny Shen《Demystifying the Ruby package ecosystem》 | Rails World 2023 | 安装与解析的实现在干什么 | gemspec 字段怎么填 |

一个容易踩的坑：**Patterns 页面这两年瘦身了**。现在打开它，只有 "Consistent naming" 与
"Loading code" 两节，开头明说版本号、预发布、依赖约束的指导"已经搬到
[Versioning and compatibility](https://guides.rubygems.org/versioning/) 与
[Gemfile and gemspec](https://guides.rubygems.org/gemfile-and-gemspec/)"。所以照 2021–2023 年的
二手教程去找"semver 段落"会找不到——不是删了，是分家了。

<details markdown="1">
<summary>English</summary>

Searls gives the skeleton and the release ritual (plus the four Cs), Patterns owns naming and
`$LOAD_PATH` hygiene, Jenny Shen explains what happens when someone installs your gem.

A trap: Patterns has been slimmed down. It now holds only "Consistent naming" and "Loading code",
and says up front that versioning, prereleases and dependency constraints moved to *Versioning and
compatibility* and *Gemfile and gemspec*. Tutorials from 2021–2023 point at a page that no longer
contains what they cite.

</details>

## 二、先查名字，再建目录

命名是这个 gem 唯一无法回滚的决定：`rails` 已被占，`rils` 也在 2023 年被人注册了（Jenny Shen 在台上
演示过装错它的后果——Rickroll）。Patterns 的建议是**先在 RubyGems.org 与 GitHub 上搜一遍**，我把它
变成两条命令：

```text
$ gem search -r '^demo_bored$'
$ gem search -r '^rails$'
rails (8.1.4.1)
```

第一条没有任何输出——名字可用；第二条说明已存在时会打印版本。等价的 HTTP 检查是直接看
`https://rubygems.org/gems/<name>` 返回 200 还是 404（`rails` → 200，`demo_bored` → 404）。

命名规则在 [Name your gem](https://guides.rubygems.org/name-your-gem/) 里，核心是一张对应表：

| gem 名 | require | 主模块 | 什么时候用 |
| --- | --- | --- | --- |
| `ruby_parser` | `require "ruby_parser"` | `RubyParser` | 多个单词的独立 gem：下划线 |
| `rdoc-data` | `require "rdoc/data"` | `RDoc::Data` | 给**另一个** gem 加功能：短横线 ≈ `/` ≈ `::` |
| `net-http-persistent` | `require "net/http/persistent"` | `Net::HTTP::Persistent` | 两者兼有：先短横线，再下划线 |

作者 Eric Hodel 补的那条同样重要：**不要用大写字母**，因为 macOS 与 Windows 默认大小写不敏感，
`require "Foo"` 在别人的 Linux 上就是另一个文件。规则的作用不是审美，而是让 Bundler
**不需要额外配置就能 require 到你的 gem**——这也是为什么 `bundle gem` 建出来的 `lib/demo_bored.rb`
必须存在且名字与 gem 同名。

目录结构上，Patterns 给的示例（`bundle gem hola --exe`，去掉支持文件后）是：

```text
hola
├── exe/hola          ← 可执行文件与 gem 同名
├── hola.gemspec
├── lib
│   ├── hola.rb       ← 入口文件与 gem 同名
│   └── hola/version.rb
└── test/
```

Bundler 4.0.6 生成的骨架在这之上多了几件 2021 年没有的东西，这是我在本机的实测：

```text
$ bundle gem demo_bored --test=minitest --mit --changelog --exe --no-coc --linter=standard
Creating gem 'demo_bored'...
MIT License enabled in config
Changelog enabled in config
Standard enabled in config
Initializing git repo in /tmp/gemdemo/demo_bored
      create  demo_bored/Gemfile
      create  demo_bored/lib/demo_bored.rb
      create  demo_bored/lib/demo_bored/version.rb
      create  demo_bored/sig/demo_bored.rbs        ← RBS 骨架
      create  demo_bored/demo_bored.gemspec
      create  demo_bored/Rakefile
      create  demo_bored/README.md
      create  demo_bored/bin/console               ← 交互式控制台
      create  demo_bored/bin/setup
      create  demo_bored/.gitignore
      create  demo_bored/test/test_helper.rb
      create  demo_bored/test/test_demo_bored.rb
      create  demo_bored/LICENSE.txt
      create  demo_bored/CHANGELOG.md
      create  demo_bored/.standard.yml
      create  demo_bored/exe/demo_bored
```

两个差别值得记下来：

- **CI 不再默认生成**。Searls 2021 那条交互问答里有"要不要 CI"，现在要显式 `--ci=github`
  （或 `gitlab`/`circle`），否则 `.github/workflows/` 根本不存在。
- **`.gem` 里不会有的东西也在目录里**：`bin/`、`test/`、`Gemfile`、`.standard.yml` 都生成，
  但按 gemspec 的规则不进包（第四节有实测的打包清单）。

<details markdown="1">
<summary>English</summary>

The name is the only irreversible decision, so check it first: `gem search -r '^demo_bored$'` prints
nothing (free), `gem search -r '^rails$'` prints `rails (8.1.4.1)`. The HTTP equivalent is
`https://rubygems.org/gems/<name>` returning 404 vs 200.

Naming rules (*Name your gem*): underscores for multi-word gems, dashes when adding functionality to
another gem (dash ≈ `/` in the require path ≈ `::` in the constant), both when both apply, and never
uppercase — macOS and Windows are case-insensitive by default. The goal is that Bundler can require
your gem with no extra configuration.

The guide's `bundle gem hola --exe` layout is `exe/hola`, `hola.gemspec`, `lib/hola.rb`,
`lib/hola/version.rb`, `test/`. Bundler 4.0.6 adds `sig/*.rbs`, `bin/console`, `bin/setup` and a
linter config. Two differences from 2021: CI is no longer generated (pass `--ci=github`), and several
generated files (`bin/`, `test/`, `Gemfile`, `.standard.yml`) never enter the built gem.

</details>

## 三、骨架生成后的第一件事：把 gemspec 的 TODO 填掉

下面是 `bundler 4.0.6` 原样生成的 gemspec（省掉注释）：

```ruby
Gem::Specification.new do |spec|
  spec.name = "demo_bored"
  spec.version = DemoBored::VERSION
  spec.authors = ["<你的名字>"]
  spec.email = ["<you@example.com>"]

  spec.summary = "TODO: Write a short summary, because RubyGems requires one."
  spec.description = "TODO: Write a longer description or delete this line."
  spec.homepage = "TODO: Put your gem's website or public repo URL here."
  spec.license = "MIT"
  spec.required_ruby_version = ">= 3.2.0"
  spec.metadata["allowed_push_host"] = "TODO: Set to your gem server 'https://example.com'"
  spec.metadata["homepage_uri"] = spec.homepage
  spec.metadata["source_code_uri"] = "TODO: Put your gem's public repo URL here."
  spec.metadata["changelog_uri"] = "TODO: Put your gem's CHANGELOG.md URL here."

  gemspec = File.basename(__FILE__)
  spec.files = IO.popen(%w[git ls-files -z], chdir: __dir__, err: IO::NULL) do |ls|
    ls.readlines("\x0", chomp: true).reject do |f|
      (f == gemspec) ||
        f.start_with?(*%w[bin/ Gemfile .gitignore test/ .standard.yml])
    end
  end
  spec.bindir = "exe"
  spec.executables = spec.files.grep(%r{\Aexe/}) { |f| File.basename(f) }
  spec.require_paths = ["lib"]
end
```

带着这些 `TODO` 直接构建会失败——**这是我这篇文章最想先说的一条**，因为 `bundle gem` 的输出看起来
"已经能跑了"，而它其实连 `.gem` 都打不出来：

```text
$ bundle exec rake build
rake aborted!
Running `gem build -V /tmp/gemdemo/demo_bored/demo_bored.gemspec` failed with the following output:

WARNING:  See https://guides.rubygems.org/specification-reference/ for help
ERROR:  While executing gem ... (Gem::InvalidSpecificationException)
    metadata['homepage_uri'] has invalid link: "TODO: Put your gem's website or public repo URL here."
```

报错来自 metadata 校验：`lib/rubygems/specification_policy.rb:160-165` 会对
`homepage_uri` / `source_code_uri` / `changelog_uri` 的值做 URL 合法性检查，不合法就
`raise Gem::InvalidSpecificationException`。这条校验不是新东西——RubyGems 3.2.0（2021 年 2 月）
里就有；Searls 的现场演示把三个 URL 都填了真值，所以观众没看到过这个报错。

`allowed_push_host` 的 `TODO` 更阴，它不阻断构建，但它决定 `gem push` 往哪推。
`rake -T` 里与发布相关的几行（节选）：

```text
$ bundle exec rake -T
rake build                  # Build demo_bored-0.1.0.gem into the pkg directory
rake build:checksum         # Generate SHA512 checksum of demo_bored-0.1.0.gem into the checksums directory
rake install                # Build and install demo_bored-0.1.0.gem into system gems
rake install:local          # Build and install demo_bored-0.1.0.gem into system gems without network access
rake release[remote]        # Create tag v0.1.0 and build and push demo_bored-0.1.0.gem to TODO: Set to your gem server 'https://example.com'
```

`release` 那行的目标地址就是照抄 gemspec 的 `allowed_push_host`。也就是说：**这个 TODO 留着，
你的第一次 `rake release` 会试图推到一个不存在的私有服务器**。要发布到公开 RubyGems 就把它删掉
（或注释掉），源码里 `bundler/lib/bundler/gem_helper.rb:149-158` 的逻辑是
`allowed_push_host || ENV["RUBYGEMS_HOST"] || "rubygems.org"`——删掉才落到默认值。

把三个 URL 换成真值之后，我又显式补了两样东西：一个能点的 CHANGELOG 链接，和一条
`rubygems_mfa_required`（给用户和自己各上的一道锁）：

```ruby
spec.metadata["source_code_uri"] = spec.homepage
spec.metadata["changelog_uri"] = "#{spec.homepage}/blob/main/CHANGELOG.md"
spec.metadata["rubygems_mfa_required"] = "true"
```

`rubygems_mfa_required` 是官方 guides 里写明的元数据：从设这个值的那一个版本起，所有新版本都要求
发布者有 MFA，gem 页面会显示 `NEW VERSIONS REQUIRE MFA`，同版本显示 `VERSION PUBLISHED WITH MFA`。
它防的是账号接管——2023 年 Jenny Shen 举的例子就是"如果有人拿到 Rails 维护者的账号，在 7.1 上推
一个恶意版本"。

`files` 这一段是安全边界，值得逐字读一遍：`git ls-files` 给出**已被 git 跟踪**的文件，再砍掉
`gemspec` 本身、`bin/`、`Gemfile`、`.gitignore`、`test/`、`.standard.yml`。两件事因此自动成立：

1. **没 `git add` 的文件不会进包**。这既是 Searls"生成即提交"习惯的回报，也让本地临时文件天然安全。
2. **进包的都是你主动加进仓库的东西**。官方 Security 指南的原话是：不要把凭据放进 gem 里，
   "a pushed gem is public and widely mirrored, so a leaked API key or password cannot be recalled
   by yanking the version"。

<details markdown="1">
<summary>English</summary>

Building with the six `TODO`s in place is a hard failure — and has been since RubyGems 3.2.0
(February 2021). Searls' demo filled all three URLs, which is why the audience never saw it:

```text
ERROR:  While executing gem ... (Gem::InvalidSpecificationException)
    metadata['homepage_uri'] has invalid link: "TODO: Put your gem's website or public repo URL here."
```

The check is `lib/rubygems/specification_policy.rb:160-165`; it validates the `*_uri` values and
raises `Gem::InvalidSpecificationException`.

`allowed_push_host` is subtler: it does not block the build, it decides where `gem push` goes.
`rake -T` prints the target — literally the `TODO: Set to your gem server …` string — so leaving it in
means your first `rake release` tries to push to a server that does not exist. Delete it to fall back
to `rubygems.org` (`bundler/lib/bundler/gem_helper.rb:149-158`).

Worth adding while you are there: real `source_code_uri`/`changelog_uri` URLs, and
`spec.metadata["rubygems_mfa_required"] = "true"`, which makes every later version require MFA from
its publisher.

The `files` block is the security boundary: `git ls-files` (tracked only) minus the gemspec, `bin/`,
`Gemfile`, `.gitignore`, `test/`, `.standard.yml`. Untracked local files can never ship, and
everything that ships is something you committed. The Security guide is blunt: a pushed gem is public
and widely mirrored, so a leaked key cannot be recalled by yanking.

</details>

## 四、`lib` 的三条加载规则

Patterns 的 "Loading code" 是这篇里最"像规范"的部分，因为它管的是 `$LOAD_PATH`——RubyGems 存在的
全部理由就是帮你管这个变量。三条规则，每条都对应一个真实会出事的方式：

**规则一：顶级 `lib/` 只放与 gem 同名的入口。** 每个已安装 gem 的 `lib/` 都会被追加到
`$LOAD_PATH`，所以 `lib/` 顶层的任何文件都可能被 `require` 到。Patterns 的反例很直白：
如果 `foo` gem 里有 `lib/erb.rb` 和 `lib/set.rb`，任何 `require "foo"` 的人就再也 require 不到
标准库的 `ERB` 与 `Set`。躲开的方法是把它们放进 `lib/foo/`。

**规则二：不要用 `__FILE__` 拼路径 require 自己的文件。** 这类代码在 gem 里出奇地常见：

```ruby
require File.join(File.dirname(__FILE__), "foo", "bar")
```

改成 `require "foo/bar"`（走 load path）或 `require_relative "foo/bar"` 就够了。
我实测的骨架里两者都有：`lib/demo_bored.rb` 用 `require_relative`（同一棵树内部），
测试文件用 `require "test_helper"`（`test_helper.rb` 自己把 `lib` 塞进 `$LOAD_PATH`）。

**规则三：不要改 `$LOAD_PATH`。** RubyGems 已经做了，自己 `unshift` 反而会和别的 gem 打架。

Searls 2021 的演示里有一处看起来违反第三条：他的 `exe/bored` 里手动
`$LOAD_PATH.unshift` 了 `lib`。他在台上解释了原因——**"我们人在 gem 里面"**，那个脚本是拿
`bundle exec` 或 `rake install` 直接在仓库里跑的。Bundler 4 的模板已经不这么写了，`exe/demo_bored`
只剩一个 `require` 加一次调用：

```ruby
#!/usr/bin/env ruby
# frozen_string_literal: true

require "demo_bored"

DemoBored::CLI.new(ARGV).run
```

代价是**直接 `ruby exe/demo_bored` 跑不起来**，这一点我实测过：

```text
$ ruby exe/demo_bored
<internal:.../rubygems/core_ext/kernel_require.rb>:136:in `require': cannot load such file -- demo_bored (LoadError)
$ bundle exec exe/demo_bored
Find a DIY to do
type: diy · participants: 1 · price: 0.4
```

原因正是第三节的机制：装成 gem 之后，`exe/demo_bored` 会被 RubyGems 生成的 bin stub 包一层，
stub 负责把 gem 激活、把 `lib` 放进 load path；在仓库里跑就得靠 `bundle exec`（`Gemfile` 里的
`gemspec` 那一行提供了同样的路径）。这不是缺陷，是"gem 的执行环境由 RubyGems 提供"的直接后果。

顺手记一个 2026 年的小差别：Searls 当年写 `Struct.new(..., keyword_init: true)`，
在 Ruby 3.3 的 Standard 里这已经算冗余了，`rake` 会直接指出：

```text
standard: Use Ruby Standard Style (https://github.com/standardrb/standard)
  lib/demo_bored.rb:12:82: Style/RedundantStructKeywordInit: Remove the redundant `keyword_init: true`.
```

<details markdown="1">
<summary>English</summary>

Every installed gem's `lib/` is appended to `$LOAD_PATH`, and that variable is the reason RubyGems
exists. Three rules:

1. **Only the entry file at the top of `lib/`.** A `foo` gem with `lib/erb.rb` and `lib/set.rb` makes
   `ERB` and `Set` unreachable for anyone who requires `foo`. Put them under `lib/foo/`.
2. **No `__FILE__`-joined requires.** Use `require "foo/bar"` or `require_relative "foo/bar"`.
3. **Do not touch `$LOAD_PATH`.** RubyGems did it already.

Searls' 2021 `exe/bored` did `$LOAD_PATH.unshift` because the script ran inside the checkout. Bundler
4's `exe/demo_bored` is `require "demo_bored"` plus a CLI call, so `ruby exe/demo_bored` fails with
`LoadError` and only `bundle exec exe/demo_bored` (or an installed bin stub) works — the same
mechanism seen from the other side: RubyGems provides the execution environment.

One 2026 detail: Standard on Ruby 3.3 flags `Struct.new(..., keyword_init: true)` as redundant and
`rake` fails on it.

</details>

## 五、测试：生成的第一个测试是红的

骨架里第二个测试是 `assert false`：

```ruby
class TestDemoBored < Minitest::Test
  def test_that_it_has_a_version_number
    refute_nil ::DemoBored::VERSION
  end

  def test_it_does_something_useful
    assert false
  end
end
```

所以 `bundle exec rake` 开局就是失败的：

```text
  1) Failure:
TestDemoBored#test_it_does_something_useful [test/test_demo_bored.rb:11]:
Expected false to be truthy.

2 runs, 2 assertions, 1 failures, 0 errors, 0 skips
```

Searls 的处理方式是"删掉它，先让构建变绿"，然后马上写真的（他在台上说得很清楚：**"让构建通过的最好办法就是删测试"**，
全场笑）。真实的那一条才是关键：

```ruby
def test_now_returns_an_activity
  activity = DemoBored.now

  refute_empty activity.activity
  assert_includes %w[education recreational social diy charity cooking relaxation music busywork], activity.type
  assert_operator activity.participants, :>=, 1
end
```

`Rakefile` 一行就能看出任务结构：`Minitest::TestTask.create` 生成 `test`、`test:isolated`、`test:slow`
等任务，`task default: %i[test standard]` 把"测试 + 风格"设成默认目标。所以 `rake` 一条命令
= 跑测试 + 跑 Standard，这也是为什么第四节那个 `keyword_init` 会让整个 `rake` 失败。

CI 需要显式要：`bundle gem ... --ci=github` 生成的 workflow 是这样的（`bundler 4.0.6` 原始内容）：

```yaml
name: Ruby

on:
  push:
    branches:
      - main

  pull_request:

permissions:
  contents: read

jobs:
  build:
    runs-on: ubuntu-latest
    name: Ruby ${{ matrix.ruby }}
    strategy:
      matrix:
        ruby:
          - '3.3.8'

    steps:
      - uses: actions/checkout@v6
        with:
          persist-credentials: false
      - name: Set up Ruby
        uses: ruby/setup-ruby@v1
        with:
          ruby-version: ${{ matrix.ruby }}
          bundler-cache: true
      - name: Run the default task
        run: bundle exec rake
```

两点要改：matrix 里写的是**你本机的 ruby 版本**（这里是 `3.3.8`），发布 gem 的话应该是
`['3.2', '3.3', '3.4', 'ruby-head']` 这类组合；`branches: [main]` 要跟你仓库的实际默认分支对上。

测试里有个现实问题：`DemoBored.now` 打的是真网络。本地跑没问题，放进 CI 就是 flaky。
要么在测试里 stub 掉 HTTP（`Net::HTTP.stub(:get, canned_json)`），要么把网络调用抽成可注入的
参数——后者顺便解决"用户想用别的 endpoint"的需求，一举两得。

<details markdown="1">
<summary>English</summary>

The generated second test is `assert false`, so `bundle exec rake` is red immediately. Searls'
on-stage move was to delete it — "a great way to make your build pass is to delete the tests" — and
write the real one straight away; the real test above is the point of the exercise.

The `Rakefile` is intent in two lines: `Minitest::TestTask.create` gives `test`, `test:isolated`,
`test:slow`; `task default: %i[test standard]` makes `rake` mean tests plus lint.

CI is opt-in: `--ci=github` writes the workflow above. Two edits: the matrix holds your local Ruby
version (`'3.3.8'`), and `branches: [main]` must match your default branch.

A test that hits the network is flaky in CI: stub the HTTP call (`Net::HTTP.stub(:get, json)`) or make
the transport injectable — the latter also lets users point at another endpoint.

</details>

## 六、版本号、CHANGELOG 与"一次只发一个东西"

骨架给 `0.1.0`。Searls 的做法是往下压到 `0.0.1`（"我习惯降低预期"），官方 versioning guide 的说法是
"新 gem 惯用 `0.1.0`，`1.0.0` 被广泛理解为 API 已经稳定"。两者不冲突：`0.x` 就是在说"还在动"，
`0.0.1` 说得更响一点。我选了 `0.0.1`。

必须记住的硬规则只有一条：**RubyGems 上的版本号永不复用**，yank 不释放号。所以
"发错了怎么办"的正确答案是"发一个新版本"，不是"删掉重发"。这条也解释了为什么第一次发布值得
慢一点——你改不了历史。

CHANGELOG 用 Keep a Changelog 的形状就够（Searls 在台上念的就是 `keepachangelog.com`）：

```markdown
## [Unreleased]

## [0.0.1] - 2026-12-10

- Initial release: `DemoBored.now` and the `demo_bored` executable.
```

发布时把"改版本号 + 写 CHANGELOG + `bundle`"放进**同一个 commit**，这是我照 Searls 的习惯抄的：
版本号一改，`Gemfile.lock` 里对自身 gem 的引用也跟着变，分开提交会让历史里出现一堆无意义的抖动；
而合成一个 commit 之后，"这就是 0.0.1"在 `git log` 里一眼可见，下一条命令 `rake release` 也正好
在一个干净的状态上。

预发布版本（`0.1.0.rc1` 这类含字母的版本）的行为也值得知道：它**不会**被普通安装看到，
`gem install hola` 装的是最新稳定版，只有 `gem install hola --pre` 或显式写了
`>= 0.1.0.rc1` 的约束才会拿到它。想先让几个人试用时，这是最省事的通道。

<details markdown="1">
<summary>English</summary>

The skeleton starts at `0.1.0`; Searls drops to `0.0.1` ("lowering expectations"), and the versioning
guide notes `0.1.0` is the convention for a new gem while `1.0.0` reads as "the API has settled".

The one hard rule: a version on RubyGems.org is never reused, and yanking does not free it. "I
published something broken" is answered by a new version, never a re-push.

Use a Keep a Changelog shape, and put version bump + changelog + lockfile refresh in a single commit:
`rake release` then starts from a clean state with an obvious "this is 0.0.1" commit in the log.

Prereleases (any version containing a letter) are invisible to normal installs; `--pre` or an
explicit requirement picks them up — the cheapest way to let a few people try a release candidate.

</details>

## 七、`rake release` 到底做了什么

这是全文最值得读源码的一段，因为 `rake release` **没有 dry-run**，而它的顺序决定了失败时
你会留下什么。`bundler/lib/bundler/gem_helper.rb:67-69`：

```ruby
task "release", [:remote] => ["build", "release:guard_clean",
                              "release:source_control_push", "release:rubygem_push"] do
end
```

四步，顺序即依赖：

| 步骤 | 做什么 | 失败会留下什么 |
| --- | --- | --- |
| `build` | `gem build -V <gemspec>`，产物移到 `pkg/`（`bundler/lib/bundler/gem_helper.rb:86-95`） | 无副作用，`.gem` 在 `pkg/` |
| `release:guard_clean` | `git diff --exit-code` + `git diff-index --quiet --cached HEAD` | 直接报 "There are files that need to be committed first." |
| `release:source_control_push` | `git tag -m "Version X" vX`，然后 `git push <remote> <branch>` 与 `git push <remote> refs/tags/vX` | **tag 已经推到远端**，本地改动没进包 |
| `release:rubygem_push` | `gem push pkg/x-y.gem [--key K] [--host H]`（`bundler/lib/bundler/gem_helper.rb:118-124`） | gem 没发出去，但 tag 和 commit 已经公开 |

两个直接推论：

1. **`gem push` 失败时，tag 已经在远端了。** 常见原因是凭据过期或 MFA 没配好。此时本地要
   `git tag -d v0.0.1`、远端要 `git push origin :refs/tags/v0.0.1`，才能重来同一版本号。
   `tag_version` 里有 rescue（`bundler/lib/bundler/gem_helper.rb:178-186`）会 `git tag -d` 本地删掉刚打的 tag，
   但它管不到"push 之后才发现推 gem 失败"这一段。
2. **只想打 tag、不想发 gem**：`gem_push=no rake release`。任务描述里就写着这句。

另外 `release[remote]` 可以指定远端（默认取当前分支的上游，取不到就是 `origin`）。
注意 `guard_clean` 只检查"干净 + 已提交"，不检查"测试过了"——把 `rake` 挂到默认任务里
（骨架已经这么做了）并配个 CI，是唯一能拦住"red 也能发"的办法。

发布前想先验证"装上去是什么样"，用隔离的 `GEM_HOME`，别污染自己的环境：

```text
$ bundle exec rake build
demo_bored 0.0.1 built to pkg/demo_bored-0.0.1.gem.

$ tar -xOf pkg/demo_bored-0.0.1.gem data.tar.gz | tar -tzf -
CHANGELOG.md
LICENSE.txt
README.md
Rakefile
exe/demo_bored
lib/demo_bored.rb
lib/demo_bored/cli.rb
lib/demo_bored/version.rb
sig/demo_bored.rbs

$ GEM_HOME=/tmp/gemdemo/gemhome GEM_PATH=/tmp/gemdemo/gemhome gem install pkg/demo_bored-0.0.1.gem
Successfully installed demo_bored-0.0.1

$ GEM_HOME=/tmp/gemdemo/gemhome GEM_PATH=/tmp/gemdemo/gemhome /tmp/gemdemo/gemhome/bin/demo_bored
Draw something interesting
type: recreational · participants: 1 · price: 0.0
```

三件事在这段输出里同时被验证了：

- **打包内容**：`test/`、`bin/`、`Gemfile`、`.standard.yml` 都不在包里；`Rakefile` 和 `sig/` 在
  （按现在的 reject 列表，`Rakefile` 不是被排除的对象，这没问题——它只是 200 字节的构建脚本）。
- **元数据**：`tar -xOf ... metadata.gz | gunzip` 里能看到 `platform: ruby`、`dependencies: []`、
  `executables: [demo_bored]`。**`dependencies` 为空**是件值得刻意保持的事，第九节会讲为什么。
- **用户视角的运行**：如果不带 `GEM_HOME` 直接跑 `/tmp/gemdemo/gemhome/bin/demo_bored`，
  会得到 `Gem::GemNotFoundException: can't find gem demo_bored (>= 0.a)`——因为 bin stub 要走
  RubyGems 的激活流程，而那个 `GEM_HOME` 不在默认搜索路径里。这恰好展示了 stub 的机制（同第四节）。

RubyGems / Bundler 4.1（beta 通道）里 `gem push` 默认附 provenance（站内[另一篇](/posts/rubygems-bundler-4-1/)
有细节），所以发布前把产物钉一遍有用：

```text
$ bundle exec rake build:checksum
demo_bored 0.0.1 built to pkg/demo_bored-0.0.1.gem.
demo_bored 0.0.1 checksum written to checksums/demo_bored-0.0.1.gem.sha512.
```

<details markdown="1">
<summary>English</summary>

The release task is a dependency chain, and reading it is the only way to know what a failure leaves
behind (`bundler/lib/bundler/gem_helper.rb:67-69`):

| Step | What it does | Failure leaves |
| --- | --- | --- |
| `build` | `gem build -V`, artifact moved to `pkg/` (`:86-95`) | nothing outside `pkg/` |
| `release:guard_clean` | `git diff --exit-code`, `git diff-index --quiet --cached HEAD` | "There are files that need to be committed first." |
| `release:source_control_push` | `git tag -m "Version X" vX`, push branch and tag | **the tag is already on the remote** |
| `release:rubygem_push` | `gem push pkg/x-y.gem [--key K] [--host H]` (`:118-124`) | no gem, but the tag is public |

So if `gem push` fails (expired credentials, missing MFA) the tag is already pushed and must be
deleted locally *and* on the remote before that version can be retried; `gem_push=no rake release`
gives you the tag without the push; `release[remote]` picks the remote. `guard_clean` checks clean and
committed, not tested — hooking `rake` into the default task plus CI is what stops a red build from
shipping.

Verify as a user with a throwaway `GEM_HOME` (outputs above): the payload excludes `test/`, `bin/`,
`Gemfile`, `.standard.yml`; the metadata shows `platform: ruby`, `executables: [demo_bored]`,
`dependencies: []`; running the installed binary without `GEM_HOME` raises
`Gem::GemNotFoundException`, because the bin stub goes through RubyGems activation.
`rake build:checksum` writes the SHA512 next to the artifact.

</details>

## 八、第二条通道：从 `~/.gem/credentials` 到 OIDC

Searls 2021 的现场演示里，`rake release` 弹出来的是 **MFA 验证码**：凭据早就躺在
`~/.gem/credentials` 里了。那是当时唯一的路径，也是为什么当年"发布"这件事对 CI 不友好——
要在流水线里放一个长期 token，而 token 一旦泄露，攻击面是整个 gem 而不只是一个版本。

Jenny Shen 2023 在台上讲到这一段的原话是：RubyGems 正在做"通过 CI 安全发布"的流程，
用 OIDC，"currently in Alpha"。三年后，这条路已经是官方 guides 的一整章
[Trusted Publishing](https://guides.rubygems.org/trusted-publishing/)：

> With Trusted Publishing, releasing a new version of your gem is as simple as pushing a git tag to
> GitHub. There are no API tokens to create, rotate, or store as secrets……

配置是四件事，全在 RubyGems.org 页面上点：gem 页面右侧的 "Trusted publishers" → "Create" →
填 **owner / repository / workflow 文件名** → 建议加一个 GitHub environment（文档建议叫 `release`，
这样"谁能发布"由 GitHub 的 environment 保护规则决定，而不是由"谁能 push 到仓库"决定）。

然后仓库里放这样一个 workflow（guides 原文）：

```yaml
name: Push gem

on:
  push:
    tags:
      - "v*"

jobs:
  push:
    runs-on: ubuntu-latest

    permissions:
      contents: write
      id-token: write

    # If you configured a GitHub environment on RubyGems, you must use it here.
    environment: release

    steps:
      - uses: actions/checkout@v5
        with:
          persist-credentials: false
      - name: Set up Ruby
        uses: ruby/setup-ruby@v1
        with:
          bundler-cache: true
          ruby-version: ruby

      - uses: rubygems/release-gem@v1
```

三个细节都是"为什么这样就安全"的直接答案：

- `id-token: write` 必须给（job 级，避免写在 workflow 级被所有 job 继承）：没有它，action 拿不到
  OIDC 身份，也就换不到 RubyGems 的短时 token。
- `environment: release` 与你在 RubyGems 上配置的 environment 必须一致，否则身份对不上。
- `persist-credentials: false` 让 checkout 不把 token 写进 git config——发布流程里没有任何一步
  需要它，减少一个可被偷的东西。

首次发布也能走这条路（"Trusted publishers are not just for existing gems"）：先在 RubyGems.org
上把 gem 名占住并配好 publisher，再推 tag，同一套流程从 0.0.1 一直用到以后。

如果暂时还得用 token（比如发布到私有 gem server，或者团队里的老流程），官方 Security 指南给了
两条最低要求：**用 scoped key**（只给 push 权限、带过期时间，不要一把万能 key），
以及**把 `gem push` 的 `--key` 显式写在工作流里**，别依赖"某个人的 `~/.gem/credentials` 恰好在这台机器上"。

发布到别处也别忘了第三节那个 `allowed_push_host`：guides 的 "Serving Your Own Gems" 明确建议
私有 gem 都设它，防止哪天手滑推到 rubygems.org。

<details markdown="1">
<summary>English</summary>

Searls' 2021 demo prompts for an MFA code because the credentials were already in
`~/.gem/credentials`. That was the only path, and it is why publishing used to be hostile to CI: a
long-lived token in the pipeline, a leak of which exposes every version of the gem.

Jenny Shen in 2023 described publishing through CI with OIDC as "currently in Alpha". Three years
later it is an official chapter, *Trusted Publishing*: release by pushing a tag, no tokens to create,
rotate or store.

Setup is four clicks on RubyGems.org (gem page → "Trusted publishers" → "Create" → owner, repo,
workflow filename → optionally a GitHub environment, suggested name `release`), then the workflow
above. Three details carry the security: `id-token: write` at job level, `environment: release`
matching what you configured, and `persist-credentials: false` so checkout leaves no token behind.

It works for a new gem too: reserve the name, configure the publisher, push a tag. If you still need
a token (private server, older pipeline), use a scoped, expiring key and an explicit `--key` rather
than someone's `~/.gem/credentials`. And set `allowed_push_host` for private gems so a slip cannot
push to rubygems.org.

</details>

## 九、Jenny Shen 2023：发布之后，你的 gemspec 进了谁的图

Searls 讲"怎么写"，Jenny Shen 讲"写完之后它在谁的机器上发生了什么事"。她那条链子值得完整走一遍，
因为它决定了你 gemspec 里每一行的后果：

| 阶段 | `gem install` | `bundle install` |
| --- | --- | --- |
| 入口 | `Gem::Commands::InstallCommand` → `install_gem` | `Bundler::Definition` |
| 读声明 | 解析 `name` + 版本约束成 `Gem::Requirement` | eval `Gemfile` 这个 Ruby DSL，`gem "x", "~> 1.2"` 变成依赖对象 |
| 解析 | `DependencyInstaller#resolve_dependencies` → `RequestSet` → **Molinillo** | **PubGrub**（terms / incompatibilities，从 Dart 的 pub 移植） |
| 取元数据 | fetcher 读 RubyGems 的 index，逐行解析版本、platform、依赖 | compact index 的 `/versions` 与 `/info`，按 ETag 增量更新 |
| 下载 | 并发拉 `.gem`（S3），未缓存才下 | 同样并发，产出 `Gemfile.lock` |
| 落地 | 解 `data.tar.gz`、校验 `checksums`、`metadata.gz` → gems 目录 + `specifications/` + bin stub | 同上，版本由 lockfile 钉住 |

四件对 gem 作者有直接影响的事实：

**1. `add_dependency` 是给别人用的，`add_development_dependency` 是给自己用的。** 前者会进入
用户的解析图，后者只在你仓库里生效。gemspec 里多写一个运行时依赖，等于给所有用户加一条约束。

**2. gemspec 里的约束要乐观。** 官方 versioning guide 说得很直接：gemspec 里优先 `>= 2.2`
这类只有下界的写法，`~> 2.2` 会把整张图锁死——"If your gem pins `~> 2.2`, no application using
your gem can move to the dependency's 3.x, even when everything would have worked"。反过来，
乐观约束造成的破坏可以在应用侧 pin 住修掉。`~>` 只留给"上游已经宣布不兼容、你知道会炸"的场景。

**3. 装 gem 就是执行代码。** 扩展 gem 在安装时编译（跑 `extconf.rb`），普通 gem 在 `require` 时
把代码加载进你的进程。Jenny Shen 那一段的标题可以概括成"安装别人的代码有多容易，就有多危险"：
typosquatting（`rils`）、用 Levenshtein 距离挡近似名、恶意 gem 的静态/动态分析、以及更阴的一类——
**公司内部 gem 没在 rubygems.org 占名，扫描器会去找这些名字然后抢注**（她提到当天 keynote 里就有
两个这样的内部 gem，RubyGems 安全团队的 Mach 抢在别人前面替它们占住了）。你是作者时，这一条对应
的是"先去占名"。

**4. 可调试性是一项交付物。** 她给的调试路径是 `bundle show <gem>` 看路径、`bundle open <gem>`
直接打开、`gem pristine` 复原、以及用 `Gemfile` 的 `path:` 指向本地 clone。这套东西能用的前提是
你的 gem 目录结构可读——也就是回到第二节 Patterns 的那句"文件名要一致"：`lib/foo/cgi.rb` 而不是
`lib/cgi.rb`，别人 `bundle open` 进来才不会先骂一句。

<details markdown="1">
<summary>English</summary>

| Phase | `gem install` | `bundle install` |
| --- | --- | --- |
| Entry | `InstallCommand` → `install_gem` | `Bundler::Definition` |
| Declarations | name + requirement → `Gem::Requirement` | Gemfile evaluated as a Ruby DSL |
| Resolution | `DependencyInstaller#resolve_dependencies` → `RequestSet` → **Molinillo** | **PubGrub** (terms, incompatibilities; ported from Dart's pub) |
| Metadata | fetcher reads the RubyGems index line by line | compact index `/versions` and `/info`, incremental via ETag |
| Download | concurrent S3 fetches, cached | same, ending in `Gemfile.lock` |
| Install | unpack `data.tar.gz`, verify checksums, keep `metadata.gz`, write `specifications/` and bin stubs | same, versions pinned |

Four consequences: `add_dependency` enters every user's graph, `add_development_dependency` does not;
keep gemspec constraints optimistic because `~> 2.2` locks the whole graph; installing runs code
(extensions compile at install, everything else loads at require), which is why typosquatting,
Levenshtein checks, malware analysis and squatted internal names matter — as an author it starts with
reserving your name; and debuggability is a deliverable (`bundle show`, `bundle open`, `gem
pristine`, `path:`), which only works if the layout is predictable.

</details>

## 十、Searls 的四 C，落到可检查项

Searls 用钻石评价的四个 C 讲"怎么让 gem 变好"，每一条背后都有一个他做砸过的项目。这里把它们
压成四个能直接检查的问题：

| C | 他的故事 | 你现在该检查什么 |
| --- | --- | --- |
| Clarity | KameSame 里塞字典导入，12 分钟、疯狂换页；抽成 `eiwa` gem 后 9 秒 | 这个 gem 能不能在没有 Rails 的目录里 `bundle exec rake` 通过？抽出来是不是反而更清楚？ |
| Color | 一怒之下 fork RuboCop 做 `RubbyCop`，上游 106 个版本直接劝退；最后用 `Standard` 包一层 | 你是不是在 fork 上游？能不能改成"依赖它 + 自己的薄 CLI"？ |
| Carat | `jasmine-rails` 收了 67 个贡献者的 PR，7 个开关 = 2^7 = 128 种组合，第 8 个就是 256；十年后停维护 | 你的配置开关有几个？`2^N` 的组合你有没有测？能不能删掉一个？ |
| Cut | `Gimme` 只有集成测试（Cucumber），Jim Weirich 一条推文点破，十年后才有 `Mocktail` | 你的单测是真的在约束实现，还是只有一层集成测试撑着？新人 clone 下来 `bundle && rake` 能跑吗？ |

Carat 那条最值得单独记住：他说的不是"别加功能"，而是**"每多一个布尔开关，测试矩阵翻倍"**。
按这个算术，一个带 5 个开关的 gem 需要 32 种组合的验证，而大部分 gem 的 CI 只跑 1 种。

<details markdown="1">
<summary>English</summary>

- **Clarity** — a dictionary import stuffed into a monolith took 12 minutes; extracting `eiwa` made
  it 9 seconds. Does this gem build and test outside Rails, and is it clearer extracted?
- **Color** — he forked RuboCop into `RubbyCop`, 106 upstream releases made it hopeless, and the
  answer was `Standard`, a thin unconfigurable CLI on top. Are you forking upstream?
- **Carat** — `jasmine-rails` took PRs from 67 contributors, reached seven switches (2^7 = 128
  configurations) and was unmaintained a decade later. How many switches, and which combinations do
  you test?
- **Cut** — `Gimme` shipped with integration tests only; Jim Weirich called it out and `Mocktail`
  came ten years later. Does your unit suite constrain the implementation, and does `bundle && rake`
  work for a newcomer?

The carat arithmetic is the one to keep: every boolean switch doubles the matrix, and most gems test
exactly one cell of it.

</details>

## 要做什么

| 场景 | 动作 |
| --- | --- |
| 起一个新 gem | `bundle gem <name> --test=minitest --mit --changelog --ci=github --linter=standard`，然后**立刻** `git commit` |
| 名字是否可用 | `gem search -r '^<name>$'`；再确认 `https://rubygems.org/gems/<name>` 是 404 |
| 填 gemspec | 6 个 `TODO` 全部处理；`allowed_push_host` 不发布到私有源就删掉；加 `rubygems_mfa_required` |
| 构建失败在 metadata | `metadata['homepage_uri'] has invalid link` → 把三个 `*_uri` 换成真 URL |
| 第一次发布前 | `bundle exec rake`（测试 + 风格）→ `rake build` → `gem unpack pkg/*.gem` + `find <gem>-<version> -type f` 看清单 |
| 验证用户视角 | `GEM_HOME=/tmp/gh GEM_PATH=/tmp/gh gem install pkg/*.gem`，再用同一个 `GEM_HOME` 跑 `bin/<name>` |
| 发布 | Trusted Publishing：配 publisher → 推 `v*` tag；本地手动发布则 `rake release`（记住 tag 先走） |
| 只想打 tag | `gem_push=no rake release` |
| 发错了 | 发新版本；需要撤回就 `gem yank <gem> -v <version>`，并**立刻轮换**可能泄露的密钥 |
| CI 收尾 | matrix 里换成目标 Ruby 版本；把网络调用 stub 掉；`bundle exec rake` 作为唯一入口 |

<details markdown="1">
<summary>English</summary>

| Case | Action |
| --- | --- |
| Starting a gem | `bundle gem <name> --test=minitest --mit --changelog --ci=github --linter=standard`, commit immediately |
| Name availability | `gem search -r '^<name>$'` plus a 404 on `https://rubygems.org/gems/<name>` |
| Filling the gemspec | resolve all six TODOs; drop `allowed_push_host` unless pushing privately; add `rubygems_mfa_required` |
| Build fails on metadata | `metadata['homepage_uri'] has invalid link` → real URLs |
| Before the first release | `bundle exec rake`, `rake build`, then `gem unpack pkg/*.gem` and `find <gem>-<version> -type f` |
| Verify as a user | install into a throwaway `GEM_HOME`, run `bin/<name>` with the same `GEM_HOME` |
| Publishing | Trusted Publishing: configure the publisher, push a `v*` tag; manually, `rake release` (tag first) |
| Tag only | `gem_push=no rake release` |
| Broken release | ship a new version; to withdraw, `gem yank <gem> -v <version>` and rotate exposed secrets |
| CI hygiene | target Ruby versions in the matrix, stub network calls, `bundle exec rake` as the single entry point |

</details>

## 常见坑

| 现象 | 原因 | 处理 |
| --- | --- | --- |
| `gem build` 报 `metadata['homepage_uri'] has invalid link` | metadata URL 还是 TODO | 换成真 URL；校验在 `lib/rubygems/specification_policy.rb:160-165` |
| `rake release` 想推到 `https://example.com` | `allowed_push_host` 的 TODO 被当成真值 | 删掉那行，或改成你的私有源 |
| `rake release` 报 "There are files that need to be committed first." | `guard_clean` 要求 clean + committed | 把版本号/CHANGELOG/lockfile 合成一个 commit |
| `gem push` 失败，但远端已经有 tag | tag 在 `gem push` 之前就推了 | `git tag -d vX` + `git push origin :refs/tags/vX`，再重试 |
| `ruby exe/<name>` 报 `LoadError` | 没走 RubyGems 的 bin stub | 用 `bundle exec exe/<name>`，或装成 gem 再跑 |
| 装了 gem 却 `Gem::GemNotFoundException` | 自定义 `GEM_HOME` 不在搜索路径 | 同一条命令带上 `GEM_HOME`/`GEM_PATH` |
| 别人 `require` 你的 gem 后标准库坏了 | 顶级 `lib/` 放了 `erb.rb` / `set.rb` 这类同名文件 | 移进 `lib/<gem>/` |
| 用户抱怨依赖被锁死 | gemspec 里写了 `~>` | 改 `>= 下界`，把上限留给应用侧决定 |
| 第一次发布就有 2^N 个开关要测 | 配置蔓延 | 删开关；每个 boolean 都让组合翻倍 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Fix |
| --- | --- | --- |
| `metadata['homepage_uri'] has invalid link` | metadata URL still a TODO | real URL; check is `lib/rubygems/specification_policy.rb:160-165` |
| Release pushes to `https://example.com` | `allowed_push_host` TODO taken literally | delete the line or set your host |
| "There are files that need to be committed first." | `guard_clean` | one commit for bump, changelog, lockfile |
| `gem push` fails, tag already remote | tag goes first | `git tag -d vX`, `git push origin :refs/tags/vX`, retry |
| `ruby exe/<name>` raises `LoadError` | no bin stub | `bundle exec exe/<name>` or install the gem |
| `Gem::GemNotFoundException` | custom `GEM_HOME` not on the search path | pass `GEM_HOME`/`GEM_PATH` |
| Requiring your gem breaks stdlib | `lib/erb.rb`, `lib/set.rb` on top | move under `lib/<gem>/` |
| Users' graphs are locked | `~>` in the gemspec | `>= bound`; let applications set ceilings |

</details>

## 参考

- Justin Searls, [How to Make a Gem of a Gem](https://www.youtube.com/watch?v=tOX_W1dyx7A)，RubyConf 2021（15 分钟，现场从 `bundle gem` 发到 `rake release`）
- RubyGems Guides, [Patterns](https://guides.rubygems.org/patterns/)、[Name your gem](https://guides.rubygems.org/name-your-gem/)、
  [Publishing your gem](https://guides.rubygems.org/publishing/)、[Trusted Publishing](https://guides.rubygems.org/trusted-publishing/)、
  [Versioning and compatibility](https://guides.rubygems.org/versioning/)、[Security](https://guides.rubygems.org/security/)、
  [Removing a Published gem](https://guides.rubygems.org/removing-a-published-gem/)（2026-12-10 访问）
- Jenny Shen, [Demystifying the Ruby package ecosystem](https://youtu.be/kaRhg3QDzFY)，Rails World 2023
- 本机环境：`ruby 3.3.8`（revision `b200bad6cd`）、`RubyGems 3.5.22`、`Bundler 4.0.6`；示例 gem 在 `/tmp/gemdemo/`，未推送到 rubygems.org
- 站内：[gem 结构与 Ruby 工程化](/posts/gem-structure-and-ruby-engineering-talks/) ·
  [RubyGems.org 的四年加固](/posts/rubygems-supply-chain-hardening/) ·
  [RubyGems / Bundler 4.1](/posts/rubygems-bundler-4-1/) ·
  [compact index](/posts/rubygems-compact-index/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rubygems/rubygems@v4.0.6`](https://github.com/rubygems/rubygems/tree/v4.0.6)（RubyGems / Bundler 4.0.6；本地 ruby 3.3.8 自带 RubyGems 3.5.22，行号区间相同）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `lib/rubygems/specification_policy.rb` | L160-L165 | [查看](https://github.com/rubygems/rubygems/blob/v4.0.6/lib/rubygems/specification_policy.rb#L160-L165) |
| `bundler/lib/bundler/gem_helper.rb` | L67-L69 | [查看](https://github.com/rubygems/rubygems/blob/v4.0.6/bundler/lib/bundler/gem_helper.rb#L67-L69) |
| `bundler/lib/bundler/gem_helper.rb` | L86-L95 | [查看](https://github.com/rubygems/rubygems/blob/v4.0.6/bundler/lib/bundler/gem_helper.rb#L86-L95) |
| `bundler/lib/bundler/gem_helper.rb` | L118-L124 | [查看](https://github.com/rubygems/rubygems/blob/v4.0.6/bundler/lib/bundler/gem_helper.rb#L118-L124) |
| `bundler/lib/bundler/gem_helper.rb` | L149-L158 | [查看](https://github.com/rubygems/rubygems/blob/v4.0.6/bundler/lib/bundler/gem_helper.rb#L149-L158) |
| `bundler/lib/bundler/gem_helper.rb` | L178-L186 | [查看](https://github.com/rubygems/rubygems/blob/v4.0.6/bundler/lib/bundler/gem_helper.rb#L178-L186) |

<!-- source-index:end -->