---
title: "两个 Zeitwerk loader：once 在 initializer 就能用，main 要等到 finisher"
date: 2026-12-14 13:30:00 -0600
categories: [rails, internals]
tags: [rails, railties, zeitwerk, autoloading, eager-load, to-prepare, reloading]
description: >-
  Rails 有两个 loader：main 与 once。once 在 bootstrap 段就 setup，所以 initializer 里能用 autoload_once 路径下的常量；
  main 要等 finisher 段把 autoload_paths 逐个 push_dir 之后才 setup。搞混这两者，就会遇到"initializer 里常量找不到"。
---

> 素材：`railties` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[Rails 怎么启动](/posts/rails-boot-initializers/)（三个 initializer 段）、[Engine](/posts/railties-engine/)（engine 往 autoload_paths 里塞路径）。

"为什么这个常量在 initializer 里找不到"——答案几乎总是"它在 main 里，而 main 还没 setup"。
Rails 从 6.0 起用 Zeitwerk，但保留了**两个 loader** 的分工，这个分工决定了初始化期间能看到什么。

## TL;DR

- `Rails.autoloaders` 里有两个 `Zeitwerk::Loader`：`main`（tag `rails.main`）与 `once`（tag `rails.once`）。
- **`once` 的 setup 在 bootstrap 段**（`initializer :setup_once_autoloader`，`before: :bootstrap_hook`），所以 initializer 里能用它。
- **`main` 的 setup 在 finisher 段**（`initializer :setup_main_autoloader`）：先 `push_dir` 每一个存在的 autoload_path，再 `setup`。
- `main` 只在 `reloading_enabled?` 时 `enable_reloading`，并注册 `on_load` 回调追踪可卸载的类。
- `eager_load!` 是 finisher 里单独一个 initializer，受 `config.eager_load` 控制。
- `set_clear_dependencies_hook` 把 `to_prepare` 与 `Clear` 挂到 reloader 上——**reload 只清 main，不清 once**。

<details markdown="1">
<summary>English</summary>

`Rails.autoloaders` holds two Zeitwerk loaders: `main` and `once`. `once` is set up during bootstrap (before the bootstrap hook), which is why initializers can use constants under autoload-once paths; `main` is set up in the finisher, after every existing autoload path is pushed. `main` enables reloading only when reloading is enabled and tracks unloadable classes via `on_load`. `eager_load!` is its own finisher initializer, and the clear-dependencies hook ties `to_prepare` and `Clear` to the reloader — reloading clears `main` only.

</details>

## 一、两个 loader 的构造

```ruby
# railties/lib/rails/autoloaders.rb:2-42
class Autoloaders # :nodoc:
  attr_reader :main, :once

  def initialize
    require "zeitwerk"

    @main = Zeitwerk::Loader.new
    @main.tag = "rails.main"
    @main.inflector = Inflector

    @once = Zeitwerk::Loader.new
    @once.tag = "rails.once"
    @once.inflector = Inflector
  end

  def zeitwerk_enabled?
    true
  end
```

源码：`railties/lib/rails/autoloaders.rb:2-42`。

两个细节：

1. **`require "zeitwerk"` 故意延迟到 `initialize`**（注释解释了原因：Rails 7.0 早期把 Zeitwerk 作为副作用加载，和 Bundler/Bootsnap 对 `Kernel#require` 的装饰顺序冲突）；
2. **`zeitwerk_enabled?` 恒为 true**——8.x 已经没有 classic autoloader 这个分支，旧配置只会被忽略。

`tag` 只影响日志与调试输出（`Rails.autoloaders.log!` 时能看到 `rails.main` 前缀）。

<details markdown="1">
<summary>English</summary>

Zeitwerk is required lazily inside `initialize` (the comment recalls a 7.0 ordering conflict with Bundler/Bootsnap), and `zeitwerk_enabled?` is hard-coded to true since the classic autoloader is gone. Tags only affect logging.

</details>

## 二、once：bootstrap 段就就绪

```ruby
# railties/lib/rails/application/bootstrap.rb:95
initializer :setup_once_autoloader, after: :set_eager_load_paths, before: :bootstrap_hook do
```

源码：`railties/lib/rails/application/bootstrap.rb:95`。

位置决定用途：**在 `bootstrap_hook` 之前 setup**，所以：

- `config/initializers/*.rb` 与各 gem 的 initializer 里可以用 `autoload_once_paths` 下的常量；
- 这些常量**不会被 reload 清掉**，适合放"进程级不变"的东西（例如某些中间件配置类）；
- 反过来，**不要**把业务模型放进 once 路径——开发环境改了不生效。

<details markdown="1">
<summary>English</summary>

`once` is set up before the bootstrap hook, so initializers (and gems') can use constants under autoload-once paths. Those constants survive reloading, which suits process-level configuration and is exactly wrong for application models.

</details>

## 三、main：finisher 段才 setup

```ruby
# railties/lib/rails/application/finisher.rb:17-47
initializer :setup_main_autoloader do
  autoloader = Rails.autoloaders.main
  already_configured_dirs = Set.new(autoloader.dirs)

  ActiveSupport::Dependencies.autoload_paths.freeze
  ActiveSupport::Dependencies.autoload_paths.uniq.each do |path|
    next unless File.directory?(path)
    next if already_configured_dirs.member?(path.to_s)

    autoloader.push_dir(path)
    autoloader.do_not_eager_load(path) unless ActiveSupport::Dependencies.eager_load?(path)
  end

  if config.reloading_enabled?
    autoloader.enable_reloading
    ActiveSupport::Dependencies.autoloader = autoloader
    autoloader.on_load do |_cpath, value, _abspath|
      ...
  end

  autoloader.setup
end
```

源码：`railties/lib/rails/application/finisher.rb:17-47`。

四个要点：

1. **`autoload_paths.freeze`**：此后不能再往里加（所以 engine 必须在更早的 initializer 里挂路径）；
2. **只 push 存在的目录**：Zeitwerk 对不存在的目录会抛错，这里先过滤；
3. **`do_not_eager_load`**：不在 eager_load_paths 里的路径明确排除，避免 eager load 时去加载不该加载的东西；
4. **`enable_reloading` + `on_load`**：只在开发/测试开；`on_load` 把可卸载的类登记进 `DescendantsTracker`，reload 时才有东西可清。

`eager_load!`（`:76`）是独立 initializer，所以"是否 eager load"与"是否 setup main"是两件事。

<details markdown="1">
<summary>English</summary>

The main initializer freezes `autoload_paths` (so engines must add paths earlier), pushes only existing directories, marks non-eager paths via `do_not_eager_load`, and enables reloading plus `on_load` tracking only when reloading is on. `eager_load!` is a separate initializer, so "setup main" and "eager load" are independent.

</details>

## 四、reload 清谁

```ruby
# :184
initializer :set_clear_dependencies_hook, group: :all do
```

源码：`railties/lib/rails/application/finisher.rb:184`。

它把两件事挂到 reloader 上：**`to_prepare` 回调**（每次 reload 后跑一次）与 **`Clear`**（清 main 的 autoloaded 常量）。
所以：

- `to_prepare` 里的代码必须**幂等**（开发环境每次请求前都可能跑）；
- **once 的常量不会被清**——这就是"为什么 gem 里的常量还在，而我的模型类重新加载了"。

`run_prepare_callbacks`（`:72`）负责第一次执行（boot 完成时），`set_clear_dependencies_hook` 负责后续。

<details markdown="1">
<summary>English</summary>

The hook wires `to_prepare` (runs after each reload, so it must be idempotent) and `Clear` (removes main's autoloaded constants). Once-only constants survive, which is why gem constants persist while your models reload.

</details>

## 五、验证

```ruby
# zeitwerk_probe.rb —— bin/rails runner
puts Rails.autoloaders.main.tag      # rails.main
puts Rails.autoloaders.once.tag      # rails.once
puts Rails.autoloaders.zeitwerk_enabled?  # true

# main 的目录就是 autoload_paths（去掉不存在的）
main_dirs = Rails.autoloaders.main.dirs
puts main_dirs.include?(Rails.root.join("app/models").to_s)

# 手动跑一次 prepare 回调（相当于一次 reload 后动作）
ActiveSupport::Reloader.prepare!
```

最后一行会执行 `to_prepare` 注册的回调；开发环境的真实 reload 还包含清 main 常量（`class_unload!`）这一步。

<details markdown="1">
<summary>English</summary>

The probe prints both tags, confirms Zeitwerk, checks that `app/models` is among main's dirs, and triggers a reload in development to observe `to_prepare` and constant clearing.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| initializer 里常量找不到 | 它在 main 里 | 移到 once 路径，或延后到 `to_prepare` |
| 改了模型不生效（开发） | 常量在 once 路径 | 移出 once，放回 `app/` |
| `autoload_paths <<` 无效 | `setup_main_autoloader` 已 freeze | 在更早的 initializer（`before: :bootstrap_hook`）里加 |
| eager load 报错找不到常量 | 路径不在 eager_load_paths | 加入 `config.eager_load_paths` |
| `to_prepare` 里的操作重复执行 | 每次都跑 | 写成幂等，或用 `once` 守卫 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Constants missing in an initializer | They live in main | Move to an autoload-once path, or defer to `to_prepare` |
| Model changes don't apply in dev | The constant is under once | Move it back under `app/` |
| `autoload_paths <<` has no effect | Main froze them | Add earlier (before the bootstrap hook) |
| Eager load can't find constants | Path isn't in eager_load_paths | Add it to `config.eager_load_paths` |
| `to_prepare` runs its work repeatedly | It runs per reload | Make it idempotent |

</details>

## 参考

- `railties` 8.1.3：`lib/rails/autoloaders.rb`、`lib/rails/application/bootstrap.rb`（`setup_once_autoloader`）、`lib/rails/application/finisher.rb`（`setup_main_autoloader`、`eager_load!`、`run_prepare_callbacks`、`set_clear_dependencies_hook`）。
- [Rails 怎么启动](/posts/rails-boot-initializers/) · [Engine](/posts/railties-engine/)
- [Rails 源码地图](/learning/rails-source-map/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `railties/lib/rails/autoloaders.rb` | L2-L42 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/autoloaders.rb#L2-L42) |
| `railties/lib/rails/application/bootstrap.rb` | L95 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application/bootstrap.rb#L95) |
| `railties/lib/rails/application/finisher.rb` | L17-L47 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application/finisher.rb#L17-L47) |
| `railties/lib/rails/application/finisher.rb` | L184 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application/finisher.rb#L184) |

<!-- source-index:end -->
