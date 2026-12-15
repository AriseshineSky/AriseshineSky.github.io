---
title: "启动时序总表：从 binstub 到第一个请求"
date: 2026-12-14 14:55:00 -0600
categories: [rails, internals]
tags: [rails, railties, boot, timeline, initializers, server, runner]
description: >-
  把前面七章压成一条时间轴：binstub 找应用 → boot.rb 装 bundler → application.rb 定义子类 → initialize! 跑三段
  initializer → server/runner 各自决定何时 boot。最后一个格子的差异，决定了"rails s 慢还是 rails runner 慢"。
---

> 素材：`railties` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 这是 railties 栏的收尾篇，把前面七章合成一张表；细节分别在 [bin/rails](/posts/railties-bin-rails-command/)、[initializer](/posts/rails-boot-initializers/)、[Zeitwerk](/posts/railties-zeitwerk-autoloaders/)、[executor](/posts/railties-executor-reloader/)、[Engine](/posts/railties-engine/)。

单看某一章容易记住局部，忘了整体。这一篇只做一件事：**把 boot 画成一条线**，并在每个格子上标出对应的 `file:line`。
读完之后，任何一个"这段代码假设应用初始化好了"的疑问，都能定位到某个格子。

## TL;DR

- **第 1 格** `bin/rails` → `AppLoader.exec_app`：向上找 binstub，必要时 `exec` 自己（所以 cwd 变成应用根）。
- **第 2 格** `config/boot.rb`：`Bundler.setup` 定好 gem 版本。
- **第 3 格** `config/application.rb`：定义 `class Application < Rails::Application`，`inherited` 里设 `Rails.app_class`、把 `lib` 加进 `$LOAD_PATH`、跑 `before_configuration`。
- **第 4 格** `initialize!`：`run_initializers` 用 tsort 跑 **Bootstrap → 各 railtie → Finisher** 三段。
- **第 5 格** `rails server`：只 `require APP_PATH`，真正 boot 交给 `config.ru` 里的 `require_relative "config/environment"`。
- **第 5' 格** `rails runner`：自己 `boot_application!`，再用 `Rails.application.executor.wrap` 包住代码。
- 所以"为什么 `rails s` 起来得快、`rails runner` 慢"不是错觉：**前者把 boot 推给了 Rack 服务器加载 config.ru 的那一刻**。

<details markdown="1">
<summary>English</summary>

A single timeline: the binstub locates the app (exec-ing itself if needed), `boot.rb` sets up Bundler, `application.rb` defines the Application subclass, `initialize!` runs the three initializer segments via tsort, and then the command decides when to boot — `server` only requires `APP_PATH` and lets `config.ru` boot, while `runner` calls `boot_application!` and wraps the code in the executor.

</details>

## 一、前四格：与命令无关的部分

| 格子 | 发生什么 | 关键源码 |
| --- | --- | --- |
| 1. binstub | 向上找 `bin/rails`，`exec` 自己；Bundler binstub 则手动设 `APP_PATH` | `railties/lib/rails/app_loader.rb:45-75` |
| 2. boot.rb | `Bundler.setup`（版本锁定） | 生成模板 |
| 3. application.rb | `class Application < Rails::Application`，`inherited` 钩子设 `Rails.app_class` | `application.rb` 的 `inherited` |
| 4. `initialize!` | `run_initializers(group, self)` | `railties/lib/rails/application.rb:440-445` |
| 4a. 排序 | `tsort_each` + `@ran` 守卫 | `railties/lib/rails/initializable.rb:100-104` |
| 4b. 三段 | `Bootstrap` + `railties_initializers` + `Finisher` | `railties/lib/rails/application.rb:447-451` |

这一段对所有命令都一样：无论是 `rails s`、`rails g` 还是 `rails runner`，**第 1–3 格必然发生**，第 4 格取决于命令。

<details markdown="1">
<summary>English</summary>

Steps 1–3 happen for every command; step 4 (`initialize!`) depends on the command. Ordering lives in `tsort_each` with the `@ran` guard, and the three segments come from `Bootstrap`, the railties, and `Finisher`.

</details>

## 二、第 4 格的内部：三段里的关键节点

```ruby
# railties/lib/rails/application/bootstrap.rb:95
initializer :setup_once_autoloader, after: :set_eager_load_paths, before: :bootstrap_hook do
```

源码：`railties/lib/rails/application/bootstrap.rb:95`。

```ruby
# railties/lib/rails/application/finisher.rb:17 / :56 / :72
initializer :setup_main_autoloader do
initializer :build_middleware_stack do
initializer :run_prepare_callbacks do
```

源码：`railties/lib/rails/application/finisher.rb:17`。

三段的"骨架节点"：

| 段 | 关键节点 | 你什么时候会感觉得到 |
| --- | --- | --- |
| Bootstrap | `setup_once_autoloader`（95）、`bootstrap_hook` | initializer 里能用 autoload-once 常量 |
| railtie | 各 engine 的 `set_load_path`/`set_autoload_paths`/`add_routing_paths` | engine 的路由与路径生效 |
| Finisher | `setup_main_autoloader`（17）、`build_middleware_stack`（56）、`run_prepare_callbacks`（72）、`eager_load!`（76） | 中间件栈成形、`to_prepare` 首跑、类被 eager load |

`configure_executor_for_concurrency`（`:120`）也在这个段——所以**并发钩子是在应用初始化末尾才注册的**。

<details markdown="1">
<summary>English</summary>

Bootstrap brings once-autoloaded constants, railties add paths and routes, and the finisher sets up the main loader, builds the middleware stack, runs `to_prepare` the first time, eager loads, and registers the concurrency hooks.

</details>

## 三、第五格：server 与 runner 的分岔

```ruby
# railties/lib/rails/commands/server/server_command.rb:132-147
def perform
  set_application_directory!
  prepare_restart

  Rails::Server.new(server_options).tap do |server|
    # Require application after server sets environment to propagate
    # the --environment option.
    require APP_PATH
    Dir.chdir(Rails.application.root)
    ...
```

源码：`railties/lib/rails/commands/server/server_command.rb:132-147`。

**`require APP_PATH` 只是加载 `config/application.rb`，不是 boot**。真正的 boot 发生在 Rack 服务器加载 `config.ru` 时：

```ruby
# config.ru（生成模板）
require_relative "config/environment"
run Rails.application
```

`config/environment.rb` 里才是 `Rails.application.initialize!`。所以 `rails s` 的耗时被拆成两段：命令阶段（轻）+ Rack 启动阶段（重）。

runner 走另一条路：

```ruby
# railties/lib/rails/commands/runner/runner_command.rb:24-48
def perform(code_or_file = nil, *command_argv)
  ...
  boot_application!
  ...
  conditional_executor(wrap_with_executor, source: "application.runner.railties") do
```

源码：`railties/lib/rails/commands/runner/runner_command.rb:24-48`。

`boot_application!`（`railties/lib/rails/command/actions.rb:18`）会 `require_application!` + `require_environment!`，然后 `executor.wrap`（`:70`）——
所以 **runner 里的 `Current`、连接租约、`to_prepare` 时序与请求内一致**，而 `rails s` 的命令阶段根本没有这些。

<details markdown="1">
<summary>English</summary>

`server` only requires `APP_PATH`; the boot happens when the Rack server loads `config.ru` → `config/environment.rb` → `initialize!`. `runner` instead calls `boot_application!` and wraps the code in `executor.wrap`, which is why runner has request-like context and the server command doesn't.

</details>

## 四、验证：把时间轴打出来

```bash
# 1) initializer 的执行顺序（应用 boot 之后）
bin/rails runner 'Rails.application.initializers.tsort_each { |i| puts i.name }'

# 2) server 与 runner 的差异：server 命令阶段不 boot
time bin/rails -v            # 不 boot
time bin/rails routes        # 会 boot（因为它 require 环境）

# 3) 观察 boot 的边界
bin/rails runner 'puts Rails.application.initialized?'
```

三条命令分别验证：**顺序（tsort）**、**哪些命令 boot**、**boot 完成的标志（`initialized?`）**。

<details>
<summary>English</summary>

Three checks: the tsort order of initializers, which commands boot, and `initialized?` as the boundary flag.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 某个命令特别慢 | 它 boot 了整个应用 | 改用不 boot 的命令，或接受 |
| initializer 里常量缺失 | 在 once 之外的路径 | 移到 autoload-once，或延后到 `to_prepare` |
| `rails s` 起不来但 `runner` 正常 | server 依赖 `config.ru` 与环境变量 | 检查 `config.ru` 与 `--environment` |
| 后台脚本没有 `Current` | 没 boot 也没 wrap | 用 `runner`，或手动 `executor.wrap` |
| 生产与开发 boot 行为不同 | eager load 与路由加载时机 | 对照 finisher 段的条件分支 |

<details>
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| A command is slow | It boots the app | Use a non-booting command, or accept it |
| Constants missing in an initializer | Path isn't autoload-once | Move it, or defer to `to_prepare` |
| Server fails but runner works | `config.ru` or environment flags | Check both |
| No `Current` in a script | Neither booted nor wrapped | Use `runner`, or wrap manually |
| Dev and production boot differently | Eager load and route timing | Read the finisher conditionals |

</details>

## 参考

- `railties` 8.1.3：`lib/rails/app_loader.rb`、`lib/rails/application.rb`（`initialize!`、`initializers`）、`lib/rails/initializable.rb`、`lib/rails/application/bootstrap.rb`、`lib/rails/application/finisher.rb`、`lib/rails/commands/server/server_command.rb`、`lib/rails/commands/runner/runner_command.rb`、`lib/rails/command/actions.rb`。
- [Rails 源码地图](/learning/rails-source-map/) · [Rails 启动与装配研究](/learning/rails-railties/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `railties/lib/rails/app_loader.rb` | L45-L75 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/app_loader.rb#L45-L75) |
| `railties/lib/rails/application.rb` | L440-L445 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application.rb#L440-L445) |
| `railties/lib/rails/application.rb` | L447-L451 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application.rb#L447-L451) |
| `railties/lib/rails/initializable.rb` | L100-L104 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/initializable.rb#L100-L104) |
| `railties/lib/rails/application/bootstrap.rb` | L95 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application/bootstrap.rb#L95) |
| `railties/lib/rails/application/finisher.rb` | L17 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application/finisher.rb#L17) |
| `railties/lib/rails/commands/server/server_command.rb` | L132-L147 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/commands/server/server_command.rb#L132-L147) |
| `railties/lib/rails/commands/runner/runner_command.rb` | L24-L48 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/commands/runner/runner_command.rb#L24-L48) |
| `railties/lib/rails/command/actions.rb` | L18 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/command/actions.rb#L18) |

<!-- source-index:end -->
