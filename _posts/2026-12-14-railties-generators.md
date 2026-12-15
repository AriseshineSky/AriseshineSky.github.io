---
title: "Generators：Thor::Group 与命令行查找的两层结构"
date: 2026-12-14 14:40:00 -0600
categories: [rails, internals]
tags: [rails, railties, generators, thor, command, boot, scaffolding]
description: >-
  rails g 是两层结构：GenerateCommand 负责 boot 应用并 load_generators，真正干活的是 Thor::Group 子类——
  它按声明顺序执行所有步骤，而 Command 用的是 Thor（派发单个子命令）。命名空间查找靠 *_generator.rb 约定。
---

> 素材：`railties` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 相关：[bin/rails 做了什么](/posts/railties-bin-rails-command/)（命令层入口）、[Engine](/posts/railties-engine/)（gem 怎么注册自己的 generator）。

`rails generate model Post title:string` 背后有两层完全不同的东西：**命令（Command）**负责找到并启动，
**生成器（Generator）**负责按步骤产出文件。混在一起看会觉得 Thor 到处都在，分层看就清楚了。

## TL;DR

- `GenerateCommand#perform`（`railties/lib/rails/commands/generate/generate_command.rb:17`）做四件事：取 generator 名 → `boot_application!` → `load_generators` → `Rails::Generators.invoke`。
- `Rails::Generators.invoke`（`railties/lib/rails/generators.rb:263`）把 `"model"` 或 `"model:migration"` 拆成命名空间，查类，然后 `klass.start(args, config)`。
- 查找靠 `find_by_namespace`（`:236`）+ `lookup_paths`（`:312`）按 `*_generator.rb` 约定 `require`。
- **生成器是 `Thor::Group` 的子类**（`railties/lib/rails/generators/base.rb:17`）：按声明顺序执行**全部**步骤，而不是派发一个子命令。
- 这就是为什么 generator 里写 `say`/`create_file` 不需要 `no_commands`——它本来就没有"子命令"概念。
- `fallbacks`（`:108`）让 `:model` 能落到 `:active_record:model`，是"命名空间回退"的机制。

<details markdown="1">
<summary>English</summary>

Two layers: `GenerateCommand` boots the app, loads generators and delegates to `Rails::Generators.invoke`, which resolves the namespace by the `*_generator.rb` convention and calls `klass.start`. Generators are `Thor::Group` subclasses, so they run every declared step in order rather than dispatching a subcommand — which is why `say`/`create_file` work without `no_commands`. `fallbacks` maps `:model` onto `:active_record:model`.

</details>

## 一、命令层：先 boot，再转手

```ruby
# railties/lib/rails/commands/generate/generate_command.rb:17-27
def perform(*)
  generator = args.shift
  return help unless generator

  boot_application!
  load_generators

  ARGV.replace(args) # set up ARGV for third-party libraries

  Rails::Generators.invoke generator, args, behavior: :invoke, destination_root: Rails::Command.root
end
```

源码：`railties/lib/rails/commands/generate/generate_command.rb:17-27`。

四个动作各有原因：

1. **`boot_application!`**：generator 要读模型/列信息，必须真的把应用初始化（跑 initializer 链）；
2. **`load_generators`**：把 gem 里登记的 generator 路径加进查找路径；
3. **`ARGV.replace(args)`**：很多第三方 generator 直接读 `ARGV`；
4. **`destination_root: Rails::Command.root`**：决定文件写到哪个目录（`rails g` 在 engine 目录里跑时不同）。

所以"`rails g` 比 `rails -v` 慢"是必然的——它 boot 了整个应用。

<details markdown="1">
<summary>English</summary>

It boots the app (generators read schema), loads generator paths, replaces `ARGV` for third-party generators, and sets the destination root. That's why `rails g` is slower than `rails -v`.

</details>

## 二、查找层：命名空间 + 回退

```ruby
# railties/lib/rails/generators.rb:263-272
def invoke(namespace, args = ARGV, config = {})
  names = namespace.to_s.split(":")
  if klass = find_by_namespace(names.pop, names.any? && names.join(":"))
    args << "--help" if args.empty? && klass.arguments.any?(&:required?)
    klass.start(args, config)
    run_after_generate_callback if config[:behavior] == :invoke
    ...
```

源码：`railties/lib/rails/generators.rb:263-272`。

`invoke` 的关键在拆分：

| 输入 | 拆成 | 查什么 |
| --- | --- | --- |
| `"model"` | name=`model`，base=nil | `Rails::Generators::ModelGenerator` |
| `"active_record:model"` | name=`model`，base=`active_record` | `ActiveRecord::Generators::ModelGenerator` |

`find_by_namespace`（`:236`）配合 `lookup_paths`（`:312`）按 `*_generator.rb` 约定加载；
`fallbacks`（`:108`）与 `invoke_fallbacks_for`（`:293`）负责"`model` 找不到时试 `active_record:model`"这类回退——
所以 Rails 能在你把 generator 挪进命名空间之后仍然兼容旧命令。

`klass.start` 是 Thor 的入口：**实例化并执行**，而不是派发子命令。

<details markdown="1">
<summary>English</summary>

`invoke` splits `base:name`, looks the class up by convention, and calls `start`. `fallbacks` handles `model` → `active_record:model` compatibility.

</details>

## 三、生成器层：Thor::Group

```ruby
# railties/lib/rails/generators/base.rb:17 / :34
class Base < Thor::Group
...
def self.source_root(path = nil)
```

源码：`railties/lib/rails/generators/base.rb:17`。

`Thor::Group` 与 `Thor` 的差别只有一句：**Group 把类里定义的所有方法当作"步骤"，按定义顺序跑一遍**；
`Thor` 则是"命令行第一个参数选一个方法执行"。

这解释了几件事：

- generator 里不需要 `no_commands`：没有子命令可派发；
- 步骤顺序 = 方法定义顺序，所以 `create_file` 一般写在 `say` 之后；
- `source_root` 指向模板目录，`copy_file "x.tt"` 就从那里取文件；
- `argument`/`option` 仍来自 Thor，所以 `rails g model Post title:string` 的参数解析是 Thor 做的。

对比一下：**命令（`Rails::Command::Base`）继承 Thor，生成器（`Rails::Generators::Base`）继承 Thor::Group**——这是两层结构最干净的一句话总结。

<details markdown="1">
<summary>English</summary>

`Thor::Group` runs every method in declaration order instead of dispatching one, so generators need no `no_commands`, step order equals definition order, `source_root` locates templates, and arguments/options still come from Thor. Commands inherit Thor; generators inherit Thor::Group.

</details>

## 四、验证

```ruby
# generators_probe.rb —— bin/rails runner
puts Rails::Generators::Base.superclass                      # Thor::Group
puts Rails::Command::Base.superclass                          # Thor
puts Rails::Generators.lookup_paths.first(3).inspect
puts Rails::Generators.find_by_namespace("model").name        # Rails::Generators::ModelGenerator

# 列出所有可用的 generator 组
puts Rails::Generators.sorted_groups.map(&:first).first(5).inspect
```

第二行与第一行的对比就是本文的核心结论；第四行证明按约定能找到类。

<details markdown="1">
<summary>English</summary>

The probe contrasts the two base classes, shows lookup paths, and resolves `model` to its generator class.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 自定义 generator 找不到 | 文件名/命名不符合约定 | 放 `lib/generators/<name>/<name>_generator.rb` |
| `rails g model` 走错命名空间 | 回退链 | 用全名 `active_record:model` |
| generator 步骤没执行 | 方法名以 `_` 开头或私有 | 改成 public 实例方法 |
| 模板文件找不到 | `source_root` 没设 | 在类里设 `source_root` |
| 生成的文件写到了错误目录 | `destination_root` | 传 `--destination-root` 或检查 `Rails::Command.root` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Custom generator not found | Naming/location | `lib/generators/<name>/<name>_generator.rb` |
| Wrong namespace for `model` | Fallback chain | Use the full name |
| Steps don't run | Method private or underscored | Make it a public instance method |
| Templates missing | No `source_root` | Set it on the class |
| Files land elsewhere | `destination_root` | Pass it, or check `Rails::Command.root` |

</details>

## 参考

- `railties` 8.1.3：`lib/rails/generators.rb`（`invoke`、`find_by_namespace`、`fallbacks`、`lookup_paths`）、`lib/rails/generators/base.rb`（`Thor::Group`、`source_root`）、`lib/rails/commands/generate/generate_command.rb`。
- [bin/rails 做了什么](/posts/railties-bin-rails-command/) · [Engine](/posts/railties-engine/)
- [Rails 源码地图](/learning/rails-source-map/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `railties/lib/rails/commands/generate/generate_command.rb` | L17 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/commands/generate/generate_command.rb#L17) |
| `railties/lib/rails/commands/generate/generate_command.rb` | L17-L27 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/commands/generate/generate_command.rb#L17-L27) |
| `railties/lib/rails/generators.rb` | L263 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/generators.rb#L263) |
| `railties/lib/rails/generators.rb` | L263-L272 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/generators.rb#L263-L272) |
| `railties/lib/rails/generators/base.rb` | L17 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/generators/base.rb#L17) |

<!-- source-index:end -->
