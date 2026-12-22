---
title: "Foreman 详解：Procfile 进程管理器、信号生命周期与 Rails bin/dev 的关系"
date: 2026-12-22 10:00:00 -0600
categories: [ruby, tooling]
tags: [foreman, procfile, ruby, rails, process-manager, unix, signals, bin-dev, overmind]
description: >-
  Foreman 不只是「Rails bin/dev 里启动几个进程的小工具」：它是 Procfile 生态的本地进程管理器，
  负责解析 Procfile、加载 .env/.foreman、计算 PORT/PS、聚合带前缀的日志、转发信号并在任一子进程退出时收尾，
  还能把 Procfile 导出成 systemd/supervisord 等配置。这篇按 ddollar/foreman v0.90.0 的源码逐段拆解
  start/run/check/export，讲清它和 Heroku Procfile、Rails bin/dev、Overmind/容器之间的边界。
---

> 源码对照：`ddollar/foreman` **v0.90.0**（2025-07）、`rails/rails` **v8.1.3**（`90588c2`）、
> `rails/jsbundling-rails` **v1.3.1**。正文里的 `file:line` 以 `<目录>/` 前缀区分仓库
> （`foreman/`、`rails/`、`jsbundling/`），文末有固定版本 permalink 索引。
> 站内相关：[Rails 开发环境与数据库授权](/posts/rails-development-environment-and-database-roles/)
> （`bin/dev` 与各前端安装器的对比在那篇第三节）。

Rails 开发者第一次认真看 `foreman`，通常是在 `bin/dev` 里：

```sh
exec foreman start -f Procfile.dev --env /dev/null "$@"
```

但 Foreman 本身和 Rails 没有依赖关系。它是一个 2010 年由 David Dollar 写的小型 Ruby 命令行工具，
实现的是 Heroku **Procfile** 约定：用一个文本文件描述「有哪些进程、各自用什么命令启动」，
然后在本机把它们一起跑起来，或者把这份描述导出成别的进程管理器配置。理解它能解释 Rails
开发环境里的很多「为什么」：为什么 `bin/dev web` 只跑 web、为什么 `js` 崩了 Rails 也停了、
为什么端口是 3000/3100/3200、为什么 tailwind 的 `bin/dev` 和 jsbundling 不一样。

## TL;DR

- **Foreman 是 Procfile 的本地运行器与转换器，不是库，也不是生产级进程管理器。** 核心命令：`foreman start`（运行）、`foreman run`（用同一环境跑一次性命令）、`foreman export`（导出 systemd/supervisord/upstart/launchd/runit/bluepill/inittab/daemon 配置）、`foreman check`（校验 Procfile）。
- **Procfile 解析非常简单**：只接受 `^([A-Za-z0-9_-]+):\s*(.+)$` 的行，其他行静默忽略；默认每个进程起 1 个实例，formation 可写成 `-m web=2,worker=1`；`$PORT` 和 `$PS` 由 Foreman 注入，并在 spawn 前对命令字符串做替换（`foreman/lib/foreman/process.rb:30-37`）。
- **端口按 Procfile 顺序分配**：基础端口优先级 `-p` > env 文件里的 `PORT` > `ENV["PORT"]` > 5000；第 i 个进程的基础端口是 `base + i*100`，同进程多实例再 `+ (instance-1)`（`foreman/lib/foreman/engine.rb:271-285`）。所以 Rails 的 `bin/dev` 导出 `PORT=3000` 后，`web` 是 3000、`js` 是 3100、`css` 是 3200。
- **最容易忽略的行为：任意一个子进程退出，Foreman 会停掉整组进程。** 它给所有子进程发 `SIGTERM`，默认等 5 秒（`-t` 可调），再发 `SIGKILL`；退出的进程号/退出码会作为 Foreman 自己的退出码（`foreman/lib/foreman/engine.rb:422-492`）。它不会自动重启，也不是守护进程。
- **`.env` 解析是手写的极简版本**：只认行首 `KEY=VALUE`，不支持 `export`、变量展开、行内注释（`foreman/lib/foreman/env.rb:7-20`）。Rails 的 `bin/dev` 传 `--env /dev/null` 就是为了跳过它，把 `.env` 留给 `dotenv-rails`，并避免 `.env` 里的 `PORT` 覆盖 `bin/dev` 的默认值。
- **安装方式很关键**：README 明确建议 Ruby 项目**不要**把 `foreman` 放进 `Gemfile`（`foreman/README.md:7-11`）。它是全局可执行工具；离线环境/容器镜像要预装，否则 Rails `bin/dev` 里的 `gem install foreman` 会失败。
- **需要 TTY、附着调试、单独重启某个进程**，换 Overmind；需要生产级监督，用 systemd / 容器编排 / Kamal，`foreman export` 只当作迁移脚手架。

## 一、Foreman 是什么、不是什么

Foreman 的 README 用一句话概括自己：**Manage Procfile-based applications**（`foreman/README.md:5`）。
更准确地拆开说：

1. **它定义并读取一种格式**：`Procfile` 每行是 `<process-name>: <command>`。这不是 Foreman 发明的，
   而是 Heroku 平台的 Procfile 约定（Heroku 文档里每个 app 用 Procfile 声明 web/worker 等进程类型）。
2. **它负责本地运行**：`foreman start` 按 Procfile 启动全部/部分进程，分配端口、加载环境变量、
   把多路输出合并到终端、处理 Ctrl-C 和 `SIGTERM`。
3. **它负责格式转换**：`foreman export` 把同一份 Procfile 翻译成 systemd unit、supervisord 配置、
   upstart/inittab/launchd/runit/bluepill/daemon 脚本。
4. **它不负责生产部署**：Foreman 自己说「要么直接运行，要么导出到别的进程管理格式」。
   `foreman start` 没有健康检查、没有崩溃重启、没有滚动发布、没有资源限制；它适合开发机、
   短生命周期任务和作为 Procfile 的参考实现。

几个容易混淆的东西：

| 名字 | 是什么 | 和 Foreman 的关系 |
| --- | --- | --- |
| Procfile | 进程声明格式（`name: command`） | Foreman 读写的对象；Heroku 平台也读同一格式 |
| `ddollar/foreman`（本文） | Ruby gem，本地运行 + export | `gem install foreman`；Rails `bin/dev` 调用的就是它 |
| `heroku local` | Heroku CLI 自带的本地 Procfile 运行器 | 功能定位相似但是独立实现；不是本文的 Ruby gem |
| systemd / supervisord / 容器 | 生产进程监督 | `foreman export` 的输出目标，或直接手写配置 |
| Overmind / hivemind / forego / honcho | 其他 Procfile 本地运行器 | README 列了一串跨语言移植版（`foreman/README.md:27-38`） |

版本与维护状态：本文对照的 `ddollar/foreman` `v0.90.0` 发布于 2025 年 7 月，man page 标注
“July 2025 / Foreman 0.90.0”；代码库非常稳定，核心引擎多年没有大的架构变化。这也解释了后面
会看到的一些时代痕迹（upstart/inittab 导出、极简 `.env` 解析器等）。

<details markdown="1">
<summary>English</summary>

Foreman describes itself in one line: **Manage Procfile-based applications** (`foreman/README.md:5`).
More precisely:

1. **It reads a format**: a `Procfile` line is `<process-name>: <command>`. The format comes from Heroku's Procfile convention, not from Foreman.
2. **It runs processes locally**: `foreman start` starts all (or some) process types, assigns ports, loads environment files, merges output into the terminal, and handles Ctrl-C / `SIGTERM`.
3. **It converts formats**: `foreman export` translates the same Procfile into systemd units, supervisord config, upstart/inittab/launchd/runit/bluepill/daemon scripts.
4. **It is not a production deployer**: `foreman start` has no health checks, no crash restart, no rolling deploys, no resource limits. It is a development runner and a reference implementation of Procfile semantics.

There are several similarly named things: Procfile is the format (shared with Heroku); `ddollar/foreman` is the Ruby gem this article reads; `heroku local` is a separate local runner in the Heroku CLI; systemd/supervisord/containers are production supervisors that `foreman export` can target; Overmind/hivemind/forego/honcho are independent Procfile runners listed in the README (`foreman/README.md:27-38`).

The version studied here is `ddollar/foreman` `v0.90.0` (July 2025). The codebase is very stable, which also explains some dated edges (upstart/inittab exporters, a minimal `.env` parser).

</details>

## 二、安装：为什么不要放进 Gemfile

官方安装方式只有一条（`foreman/README.md:7-11`）：

```sh
gem install foreman
```

紧接着 README 加了一句很重的提醒：Ruby 用户**不要**把 `foreman` 写进项目的 `Gemfile`。
仓库 wiki 的 “Don't Bundle Foreman” 解释了原因：

- Foreman 不是应用依赖的库，而是开发/运维工具。放进 Gemfile 会让它进入应用的依赖树，
  给运行时增加不必要的攻击面。
- 它依赖 `thor` 等 gem。应用为了升级 Foreman 去动 `thor` 版本，可能破坏同一台机器上其他老项目；
  Foreman 本身只在需要新特性或修漏洞时才升依赖。
- Rails 前端 gem 生成的 `bin/dev` 也体现了这一点：它在运行时检查并调用 `gem install foreman`
  （`jsbundling/lib/install/dev:3-6`），而不是让你 `bundle add foreman`。

代价是：**Foreman 不受 Bundler 锁定，版本会随机器漂移**。`bin/dev` 里的 `gem list ... foreman` /
`gem install foreman` 在离线环境、精简 Docker 镜像或 CI 里会失败或触发网络访问。团队做法应该是：

- 在开发镜像 / devcontainer / CI 的 setup 步骤里显式 `gem install foreman -v 0.90.0`（或固定镜像 tag）；
- 或者干脆不用 Foreman，改用 Overmind/容器自带进程管理；
- 至少不要既把它放进 Gemfile、又让 `bin/dev` 再全局装一遍。

<details markdown="1">
<summary>English</summary>

The official installation is `gem install foreman` (`foreman/README.md:7-11`), followed immediately by a warning: Ruby users should **not** put `foreman` in the project `Gemfile`. The repository wiki ("Don't Bundle Foreman") explains why:

- Foreman is a tool, not a library. Putting it in the Gemfile adds it to the application's dependency tree and increases the runtime attack surface for no benefit.
- Foreman depends on `thor` and friends. Bumping the app's `thor` to satisfy Foreman can break older apps on the same machine; Foreman intentionally only updates dependencies for a needed feature or vulnerability.
- Rails frontend installers reflect this too: their `bin/dev` checks for Foreman and runs `gem install foreman` at runtime (`jsbundling/lib/install/dev:3-6`), rather than telling you to `bundle add foreman`.

The trade-off is that **Foreman is not locked by Bundler**. The runtime `gem install foreman` in `bin/dev` fails or accesses the network in offline builds, slim Docker images and CI. A team should either install an explicit version in the dev image/devcontainer/CI setup (`gem install foreman -v 0.90.0`), or drop Foreman for Overmind/containers. At minimum, do not both bundle it and install it globally.

</details>

## 三、Procfile：格式、解析规则与 `$PORT` / `$PS`

一个典型的多进程 Procfile 长这样：

```procfile
web: bundle exec puma -C config/puma.rb -p $PORT
worker: bundle exec sidekiq -q default
assets: yarn build --watch
```

Rails 的 `Procfile.dev` 只是文件名不同，语法完全一样；`bin/dev` 用 `-f Procfile.dev`
显式指定它（`jsbundling/lib/install/dev:11`）。

### 3.1 解析只有一条正则

`Foreman::Procfile#parse` 的实现是（`foreman/lib/foreman/procfile.rb:92-98`）：

```ruby
File.read(filename).gsub("\r\n","\n").split("\n").map do |line|
  if line =~ /^([A-Za-z0-9_-]+):\s*(.+)$/
    [$1, $2]
  end
end.compact
```

由此得到几条实际规则：

- 进程名允许字母、数字、下划线和连字符；命令部分不能为空。
- 空行、`#` 注释、缩进后的续行都会被忽略（不匹配就丢弃），因此**不支持多行命令**；
  需要复杂命令就写 `sh -c '...'` 或把逻辑放进脚本。
- 文件里没有任何有效行会抛 `EmptyFileError`，CLI 显示 `no processes defined`（`foreman/lib/foreman/procfile.rb:64-69`、`foreman/lib/foreman/cli.rb:47-49`）。
- 同名条目不会被解析器去掉；`[]=` 写入时会删旧值，但读入不查重。多个 `web:` 会变成多个同名进程，日志里出现重复的 `web.1`，实践中应避免。
- 默认读当前目录的 `Procfile`；`-f/--procfile` 指定文件，`-d/--root` 指定应用根目录；如果只给 `-f path/to/Procfile.dev`，根目录默认取该文件的 `dirname`（`foreman/lib/foreman/cli.rb:164-170`、`foreman/lib/foreman/engine.rb:167-170`）。

可以用 `foreman check` 或 `foreman check -f Procfile.dev` 校验（`foreman/lib/foreman/cli.rb:73-81`）：

```sh
$ foreman check
valid procfile detected (web, worker, assets)
```

### 3.2 `$PORT` 与 `$PS`，以及一个容易忽略的“预展开”

Foreman 为每个进程注入两个特殊环境变量（`foreman/lib/foreman/engine.rb:362-370`）：

- `PORT`：该进程实例分配到的端口；
- `PS`：进程名加实例号，如 `web.1`、`worker.2`。

但更特别的是 `Foreman::Process#expanded_command` 的行为（`foreman/lib/foreman/process.rb:30-37`）：

```ruby
def expanded_command(custom_env={})
  env = @options[:env].merge(custom_env)
  expanded_command = command.dup
  env.each do |key, val|
    expanded_command.gsub!("$#{key}", val)
  end
  expanded_command
end
```

它会在交给 shell 之前，对命令字符串里所有 `$KEY` 做文本替换——不只是 `$PORT`/`$PS`，
也包括 `.env` 里的变量。结果是：

- `$PORT` 即使在单引号里也会被展开，因为替换发生在 shell 解析之前：

  ```procfile
  web: sh -c 'echo "PORT=$PORT PS=$PS"'
  ```

  本地实测输出 `PORT=3000 PS=web.1`，而不是字面量 `$PORT`。
- 反过来说，想在命令里保留一个字面量 `$FOO` 交给 shell 运行时展开，如果环境里正好有
  `FOO`，就会被 Foreman 提前替换掉。复杂 shell 逻辑建议放脚本文件里。

<details markdown="1">
<summary>English</summary>

A typical Procfile looks like `web: bundle exec puma ...`, `worker: bundle exec sidekiq ...`. Rails's `Procfile.dev` uses the same syntax; `bin/dev` passes `-f Procfile.dev` (`jsbundling/lib/install/dev:11`).

The parser is one regex (`foreman/lib/foreman/procfile.rb:92-98`): process names allow letters, digits, underscores and hyphens; commands cannot be empty; blank lines, comments and continuations are silently discarded; multi-line commands are not supported. A file with no valid entries raises `EmptyFileError` (`foreman/lib/foreman/procfile.rb:64-69`). Duplicate names are not deduplicated on load. By default Foreman reads `Procfile` in the current directory; `-f` selects another file, `-d` sets the app root, and when only `-f path` is given the root defaults to the file's directory (`foreman/lib/foreman/cli.rb:164-170`, `foreman/lib/foreman/engine.rb:167-170`). `foreman check` validates the file (`foreman/lib/foreman/cli.rb:73-81`).

Foreman injects `PORT` and `PS` (`web.1`, `worker.2`, ...) into each child (`foreman/lib/foreman/engine.rb:362-370`). More subtly, `Foreman::Process#expanded_command` performs a literal `$KEY` string replacement for every entry in the environment hash before spawning the command (`foreman/lib/foreman/process.rb:30-37`). That applies to all variables, not just `PORT`/`PS`, and happens before the shell parses the command — so `$PORT` expands even inside single quotes, while a literal `$FOO` may be replaced unexpectedly when `FOO` is in the environment. Keep complex shell logic in scripts.

</details>

## 四、配置层：`.env`、`--env` 与 `.foreman`

### 4.1 `.env` 解析器不是 dotenv

`foreman start` 在没有 `--env` 时，会在应用根目录找 `.env` 并加载（`foreman/lib/foreman/cli.rb:153-161`）。
`--env` 支持逗号分隔多个文件（`--env file1,file2`）；`--env /dev/null` 在 Unix 上会读取一个空文件，
效果是“不加载任何 env 文件”。

解析器 `Foreman::Env` 只有十几行（`foreman/lib/foreman/env.rb:7-20`）：

```ruby
if line =~ /\A([A-Za-z_0-9]+)=(.*)\z/
  key = $1
  case val = $2
  when /\A'(.*)'\z/ then ax[key] = $1
  when /\A"(.*)"\z/ then ax[key] = $1.gsub('\n', "\n").gsub(/\\(.)/, '\1')
  else ax[key] = val
  end
end
```

和 dotenv 相比，它明确**不支持**：

- `export FOO=bar`（整行不匹配，被忽略）；
- 变量展开（`PATH=$HOME/bin:$PATH` 会原样当字符串）；
- 行内注释（`FOO=bar # comment` 的值就是 `bar # comment`）；
- 多行值、命令替换、插值等 dotenv 语法。

加载后的键值会通过 spawn 环境传给子进程，因此会覆盖父进程里同名变量。
Rails 项目的常见冲突是 `dotenv-rails` 和 Foreman 各解析一遍 `.env`：前者支持完整语法、
在 Rails 进程启动时加载；后者只支持上述子集，却会注入给包括 `js`/`css` watcher 在内的所有子进程。
这正是 Rails 的 `jsbundling`/`cssbundling` 版 `bin/dev` 要传 `--env /dev/null` 的原因：
让 Foreman 明确不读 `.env`，统一交给 `dotenv-rails`。另外还有一个端口优先级问题：

`base_port` 的顺序是 `-p` > env 文件里的 `PORT` > `ENV["PORT"]` > `5000`（`foreman/lib/foreman/engine.rb:283-285`）。
`tailwindcss-rails` 生成的 `bin/dev` 没有 `--env /dev/null`，所以若 `.env` 里写了 `PORT`，它会被
Foreman 当成基础端口，覆盖掉 `bin/dev` 导出的 `PORT=3000`。

### 4.2 `.foreman` 默认选项

如果当前目录有 `.foreman` YAML 文件，Foreman 会把其中的键当作默认选项，再与命令行参数合并
（`foreman/lib/foreman/cli.rb:125-139`）。例如：

```yaml
formation: all=1,worker=0
port: 15000
timeout: 10
```

这适合放团队共享的开发默认值，但要注意它只作用于 Foreman 自身，不会影响 Rails 的
`config/puma.rb` 或前端工具的端口配置。

<details markdown="1">
<summary>English</summary>

Without `--env`, `foreman start` looks for `.env` in the app root and loads it (`foreman/lib/foreman/cli.rb:153-161`); `--env` accepts comma-separated files, and `--env /dev/null` loads an empty file, effectively disabling env-file loading.

`Foreman::Env` is a tiny hand-written parser (`foreman/lib/foreman/env.rb:7-20`). It only recognizes `KEY=VALUE` starting at the beginning of a line, handles simple single/double quotes and `\n`-style escapes in double quotes, and ignores everything else. It does **not** support `export`, variable expansion, inline comments (`FOO=bar # comment` yields `bar # comment`), multiline values, command substitution or interpolation.

Loaded values are injected into child environments and override same-named parent variables. In Rails projects this can collide with `dotenv-rails`: dotenv supports the full syntax inside the Rails process, while Foreman's subset is injected into every child including `js`/`css` watchers. That is why the `jsbundling`/`cssbundling` `bin/dev` passes `--env /dev/null`, leaving `.env` to dotenv-rails. There is also a port-precedence trap: `base_port` checks `-p`, then the env-file `PORT`, then `ENV["PORT"]`, then `5000` (`foreman/lib/foreman/engine.rb:283-285`). The `tailwindcss-rails` `bin/dev` omits `--env /dev/null`, so a `PORT` in `.env` can override the `PORT=3000` exported by `bin/dev`.

If `.foreman` (YAML) exists in the current directory, its keys become default options merged with CLI options (`foreman/lib/foreman/cli.rb:125-139`). Example: `formation: all=1,worker=0`, `port: 15000`, `timeout: 10`.

</details>

## 五、`foreman start` 源码走读：从 spawn 到信号回收

`foreman start` 在 CLI 层只有几步（`foreman/lib/foreman/cli.rb:41-49`）：

```ruby
def start(process=nil)
  check_procfile!
  load_environment!
  engine.load_procfile(procfile)
  engine.options[:formation] = "#{process}=1" if process
  engine.start
end
```

然后进入 `Foreman::Engine#start`（`foreman/lib/foreman/engine.rb:54-63`）：
注册信号处理 → `startup` → `spawn_processes` → 起一个线程 `watch_for_output` →
`wait_for_shutdown_or_child_termination` → `shutdown` → 子进程退出码存在时 `exit(@exitstatus)`。

### 5.1 formation：每个进程起几个实例

`formation` 默认 `"all=1"`（`foreman/lib/foreman/engine.rb:27-31`）。`-m` 的值由
`parse_formation` 解析成哈希（`foreman/lib/foreman/engine.rb:323-331`）：

```ruby
pairs.inject(Hash.new(0)) do |ax, pair|
  process, amount = pair.split("=")
  process == "all" ? ax.default = amount.to_i : ax[process] = amount.to_i
  ax
end
```

于是：

- `foreman start`：所有进程各 1 个；
- `foreman start web`：CLI 把 `formation` 直接覆盖成 `web=1`，**不是**「在默认基础上只开 web」（`foreman/lib/foreman/cli.rb:45`）；
- `foreman start -m all=1,worker=0`：除 worker 外各 1 个（man page 里的示例）；
- `foreman start -m web=2,worker=1`：起 2 个 web、1 个 worker，日志分别为 `web.1`、`web.2`、`worker.1`。

### 5.2 端口计算

```ruby
def port_for(process, instance, base=nil)
  base_port + (@processes.index(process) * 100) + (instance - 1)
end

def base_port
  (options[:port] || env["PORT"] || ENV["PORT"] || 5000).to_i
end
```

（`foreman/lib/foreman/engine.rb:271-285`）注意这里的 `index` 是进程在 Procfile 中的顺序，
不是实例号。本地实测：

```text
$ foreman start -m web=2,worker=1 -p 4000
13:20:27 web.1    | web PORT=4000 PS=web.1
13:20:27 web.2    | web PORT=4001 PS=web.2
13:20:27 worker.1 | worker PORT=4100 PS=worker.1
```

因此一个常见误解是「worker 会拿 3001」——不会，下一个进程类型直接加 100；只有同一进程的
多个实例是连续加 1。也不要把 `-p` 文档里的“should be a multiple of 1000”当强制约束，
代码只做 `to_i`，但为了不和其他进程的 100 步长冲突，按文档取 1000 的倍数最稳。

### 5.3 spawn、环境与工作目录

`spawn_processes` 遍历每个进程的每个实例，创建一对管道，把 writer 作为子进程的 stdout/stderr
（`foreman/lib/foreman/engine.rb:362-379`）：

```ruby
reader, writer = create_pipe
pid = process.run(:output => writer, :env => {
  "PORT" => port_for(process, n).to_s,
  "PS" => name_for_index(process, n)
})
```

`Process#run` 最终是 `Process.spawn env, expanded_command(env), :out => output, :err => output`
（`foreman/lib/foreman/process.rb:48-55`）。每个进程的工作目录是 Procfile 所在目录
（`engine.load_procfile` 设置了 `options[:root]`，`foreman/lib/foreman/engine.rb:167-170`），
环境 = 父进程环境 + `.env`（如果有）+ `PORT`/`PS`。

输出由后台线程 `watch_for_output` 用 `IO.select` 监听 self-pipe 和所有子进程管道，
按行读取（`foreman/lib/foreman/engine.rb:406-419`），再交给 `Foreman::Engine::CLI#output`
加时间戳、颜色和进程名前缀（`foreman/lib/foreman/engine/cli.rb:56-67`）：

```text
13:20:27 web.1    | started with pid 1678026
13:20:27 web.1    | web PORT=4000 PS=web.1
```

这里没有按进程独立的日志文件（除非用 `export` 让 systemd/supervisord 管理），
也没有结构化日志；长行会被按换行拆开重排，stdout 和 stderr 混在同一个流里。

### 5.4 信号、退出与自管道（self-pipe）

Foreman 处理 `TERM`、`INT`、`HUP`、`USR1`、`USR2`（`foreman/lib/foreman/engine.rb:13`）。
实现上没有在 trap handler 里做 Ruby 操作，而是把信号放进 `Thread.main[:signal_queue]`
并向 self-pipe 写一个字节唤醒主线程（`foreman/lib/foreman/engine.rb:67-92`、`406-419`）——
这是 Unix 上处理信号竞态的经典做法。

信号语义（`foreman/lib/foreman/engine.rb:99-138`）：

- `TERM` / `INT` / `HUP`：设置 `@shutdown = true`，进入优雅关闭；
- `USR1` / `USR2`：直接转发给所有子进程（`kill_children`）；
- `Ctrl-C`（`SIGINT`）由 Foreman 捕获，不会直接打到前台进程组，而是统一走关闭流程。

关闭流程在 `terminate_gracefully`（`foreman/lib/foreman/engine.rb:464-492`）：

1. 给所有子进程 `SIGTERM`；
2. 在 `options[:timeout]`（默认 5 秒，`-t` 可调，`foreman/lib/foreman/cli.rb:20-27`）内轮询回收；
3. 超时后给所有子进程 `SIGKILL`。

另一个关键行为在主循环 `wait_for_shutdown_or_child_termination`（`foreman/lib/foreman/engine.rb:422-462`）：

```ruby
loop do
  break if @shutdown
  break if check_for_termination   # 任意一个子进程退出就 break
  sleep(1)
end
terminate_gracefully
```

也就是说，**任意子进程死亡都会触发整组关闭**，并且第一个退出进程的退出码会存进 `@exitstatus`，
最终由 Foreman 以该退出码结束（`foreman/lib/foreman/engine.rb:54-63`、`442-462`）。本地实测：

```text
crash.1 | crash exiting
crash.1 | exited with code 7
system  | sending SIGTERM to all processes
web.1   | web term
system  | sending SIGKILL to all processes
$ echo $?
7
```

这对开发体验有直接影响：`js` watcher 因语法错误退出、`css` 构建失败、worker 崩溃，都会把
Rails server 一起停掉。好处是错误不会被埋在一个后台进程里；坏处是少了一个服务就全组下线。
Foreman 也不做自动重启，所以它不适合作为生产监督器。

<details markdown="1">
<summary>English</summary>

`foreman start` does very little in the CLI (`foreman/lib/foreman/cli.rb:41-49`): check the Procfile, load env, load processes, optionally override formation with the `process` argument, then `engine.start`. `Engine#start` registers signal handlers, spawns processes, starts the output-watching thread, waits for shutdown or child termination, and exits with the first child's status when present (`foreman/lib/foreman/engine.rb:54-63`).

**Formation**: default `all=1`; `-m` entries are parsed into a hash whose default is `all` (`foreman/lib/foreman/engine.rb:27-31`, `323-331`). `foreman start web` replaces the whole formation with `web=1` (`foreman/lib/foreman/cli.rb:45`); `-m all=1,worker=0` runs all except worker; `-m web=2,worker=1` starts two web and one worker.

**Port math**: `port_for` is `base_port + process_index * 100 + (instance - 1)`; `base_port` is `-p` > env-file `PORT` > `ENV["PORT"]` > `5000` (`foreman/lib/foreman/engine.rb:271-285`). Process index follows Procfile order, not instance count: with `-m web=2,worker=1 -p 4000`, local testing produced `web.1=4000`, `web.2=4001`, `worker.1=4100`.

**Spawn**: for each process and instance, Foreman creates a pipe and passes it as stdout/stderr, sets `PORT` and `PS`, then calls `Process.spawn env, expanded_command(env), out: output, err: output` (`foreman/lib/foreman/engine.rb:362-379`, `foreman/lib/foreman/process.rb:48-55`). The working directory is the Procfile root (`foreman/lib/foreman/engine.rb:167-170`). A thread uses `IO.select` over a self-pipe and all child pipes, reads line by line (`foreman/lib/foreman/engine.rb:406-419`), and prints timestamp/color/process prefixes (`foreman/lib/foreman/engine/cli.rb:56-67`). There are no per-process log files or structured logs during `start`.

**Signals**: Foreman handles `TERM`, `INT`, `HUP`, `USR1`, `USR2` (`foreman/lib/foreman/engine.rb:13`). Rather than doing work inside a trap handler, it queues the signal on the main thread and writes to a self-pipe (`foreman/lib/foreman/engine.rb:67-92`, `406-419`). `TERM`/`INT`/`HUP` trigger shutdown; `USR1`/`USR2` are forwarded to children (`foreman/lib/foreman/engine.rb:99-138`). Shutdown sends `SIGTERM`, waits up to `-t` seconds (default 5; `foreman/lib/foreman/cli.rb:20-27`), then sends `SIGKILL` (`foreman/lib/foreman/engine.rb:464-492`).

**Any child exit stops everything**: the wait loop breaks as soon as `check_for_termination` sees any child exit (`foreman/lib/foreman/engine.rb:422-462`), records the first child's exit status, shuts down the rest, and exits with that status (`foreman/lib/foreman/engine.rb:54-63`). My local test with a crashing process exited with code 7 after terminating the healthy `web` process. So a JS watcher syntax error also stops Rails, and Foreman never restarts a crashed process.

</details>

## 六、`foreman export`：把 Procfile 变成 systemd / supervisord 配置

`foreman export` 是 Foreman 的另一半价值：同一份 Procfile，开发时 `start`，上线前生成
目标进程管理器的配置（`foreman/lib/foreman/cli.rb:51-71`）。内置 formatter 在
`foreman/lib/foreman/export.rb:28-36` 注册：

- `systemd`、`supervisord`、`upstart`、`launchd`
- `runit`、`bluepill`、`daemon`、`inittab`

例如把 `web`/`worker` 导出为 systemd（`foreman export systemd out -a demo -p 5000`）：

```ini
# out/demo-web.1.service
[Unit]
PartOf=demo.target
StopWhenUnneeded=yes

[Service]
User=demo
WorkingDirectory=/path/to/app
Environment=PORT=5000
Environment=PS=web.1
ExecStart=/bin/bash -lc 'exec -a "demo-web.1" bundle exec puma ...'
Restart=always
RestartSec=14s
TimeoutStopSec=5
```

导出实现会按 formation 为每个实例生成一个 unit，再生成一个 `demo.target` 聚合所有 unit
（`foreman/lib/foreman/export/systemd.rb:20-32`）。supervisord 则生成一个 `demo.conf`，
包含 `[program:demo-web-1]` 和 `[group:demo]`（`foreman/lib/foreman/export/supervisord.rb:6-14`）。

使用时要注意：

- `export` 只是**生成文件**，不会安装到 `/etc/systemd/system`、不会 `systemctl daemon-reload`/
  `enable`，也不会替你创建 `User=demo` 或设置日志权限。默认 `app` 是 `app`、`user` 默认等于 app 名，
  实际使用几乎都需要 `-a`/`-u`/`-l`/`-p` 显式指定（`foreman/lib/foreman/export/base.rb:29-43`）。
- 模板有时代痕迹：upstart、inittab、bluepill 在现代发行版已基本淘汰；systemd 模板用
  `/bin/bash -lc` 包一层，命令里有复杂引号时要检查生成的 `ExecStart` 是否被正确转义。
- 生产上更常见的做法是直接用容器编排（Kamal/Compose/Kubernetes）或手写 systemd unit；
  `export` 更适合作为迁移起点，或者让 Procfile 继续作为「进程清单」的单一事实来源。

<details markdown="1">
<summary>English</summary>

`foreman export` is the other half of Foreman's value (`foreman/lib/foreman/cli.rb:51-71`): it turns the same Procfile into configuration for another process manager. Built-in formatters are registered in `foreman/lib/foreman/export.rb:28-36`: `systemd`, `supervisord`, `upstart`, `launchd`, `runit`, `bluepill`, `daemon`, `inittab`.

`foreman export systemd out -a demo -p 5000`, for example, generates one unit per process instance plus a `demo.target` that pulls them together (`foreman/lib/foreman/export/systemd.rb:20-32`). Generated units include `WorkingDirectory`, `Environment=PORT/PS`, `Restart=always`, `TimeoutStopSec` from `-t`, etc. supervisord export generates one `demo.conf` with `[program:...]` entries and a `[group:demo]` (`foreman/lib/foreman/export/supervisord.rb:6-14`).

Caveats: `export` only writes files — it does not install units, create users, reload systemd, enable services or fix log permissions. Defaults (`app`, `user`, log/run dirs) usually need `-a`/`-u`/`-l`/`-p` overrides (`foreman/lib/foreman/export/base.rb:29-43`). Some templates are dated (upstart, inittab, bluepill); the systemd template wraps commands in `/bin/bash -lc`, so check escaping when your command contains complex quotes. In modern production, containers/Kamal/Kubernetes or hand-written systemd units are more common; `export` is best treated as a migration aid or a way to keep the Procfile as the single process manifest.

</details>

## 七、在 Rails 里：`bin/dev` 为什么是 `foreman start -f Procfile.dev`

裸 Rails 8.1 的 `bin/dev` 只有一行 `exec "./bin/rails", "server", *ARGV`
（`rails/railties/lib/rails/generators/rails/app/templates/bin/dev.tt:1`），和 Foreman 无关。
`bin/setup` 最后 `exec "bin/dev"`（`rails/railties/lib/rails/generators/rails/app/templates/bin/setup.tt:43`），
所以它只是「准备完环境后启动开发服务器」的入口。

当项目启用 `jsbundling-rails`、`cssbundling-rails` 或 `tailwindcss-rails` 时，它们的安装任务会覆盖
`bin/dev`。以 `jsbundling-rails` v1.3.1 为例（`jsbundling/lib/install/dev:3-11`）：

```sh
if gem list --no-installed --exact --silent foreman; then
  echo "Installing foreman..."
  gem install foreman
fi

export PORT="${PORT:-3000}"

exec foreman start -f Procfile.dev --env /dev/null "$@"
```

把它和 Foreman 源码对上，就能解释前面所有现象：

| `bin/dev` 里的东西 | 对应 Foreman 行为 |
| --- | --- |
| `-f Procfile.dev` | 读 `Procfile.dev` 并以其目录为 root（`foreman/lib/foreman/cli.rb:164-170`、`foreman/lib/foreman/engine.rb:167-170`） |
| `PORT="${PORT:-3000}"` + `exec ... "$@"` | `base_port` 先读 `ENV["PORT"]`；用户传的 `web`/`-p 4000` 会依次传给 `foreman start` |
| `--env /dev/null` | 跳过默认 `.env` 加载，避免 Foreman 的极简解析器与 `dotenv-rails` 双重解析，并防止 `.env` 里的 `PORT` 覆盖 3000 |
| `exec` | 替换 shell 进程，Ctrl-C / `TERM` 直接到 Foreman，由 Foreman 再转发给子进程 |
| `gem install foreman` | Foreman 不放进 Gemfile，作为全局工具按需安装；离线镜像要预装 |

不同前端 gem 生成的 `bin/dev` 并不完全一样：`tailwindcss-rails` 的版本会导出
`RUBY_DEBUG_OPEN`/`RUBY_DEBUG_LAZY` 且不传 `--env /dev/null`；`vite_rails` 甚至不覆盖
`bin/dev`，只写 `Procfile.dev`（详见站内那篇 Rails 开发环境文章的第三节）。

常用命令组合：

```sh
bin/dev                          # 启动全部进程（通常是 web + js/css watcher）
bin/dev web                      # 只启动 web：foreman start ... web → formation web=1
bin/dev -p 4000                  # 基础端口改 4000：web=4000, js=4100, css=4200
foreman check -f Procfile.dev    # 校验 Procfile
foreman run -f Procfile.dev bin/rails db:migrate   # 用 .env 环境跑一次性命令
```

注意 Thor 的 class option 要放在子命令**后面**：`foreman check -f Procfile.dev`、
`foreman run -f Procfile.dev ...` 可用；写成 `foreman -f Procfile.dev check` 在当前 Thor 下会报 usage 错误。

<details markdown="1">
<summary>English</summary>

Bare Rails 8.1 `bin/dev` is one line, `exec "./bin/rails", "server", *ARGV` (`rails/railties/lib/rails/generators/rails/app/templates/bin/dev.tt:1`), unrelated to Foreman; `bin/setup` ends with `exec "bin/dev"` (`rails/railties/lib/rails/generators/rails/app/templates/bin/setup.tt:43`).

When `jsbundling-rails`, `cssbundling-rails` or `tailwindcss-rails` is installed, its installer overwrites `bin/dev`. The `jsbundling-rails` v1.3.1 version (`jsbundling/lib/install/dev:3-11`) checks/installs the `foreman` gem, defaults `PORT=3000`, and runs `exec foreman start -f Procfile.dev --env /dev/null "$@"`. Mapping that to Foreman source explains everything: `-f Procfile.dev` selects the file and root; `PORT=3000` becomes the base port; extra arguments (`web`, `-p 4000`) go to `foreman start`; `--env /dev/null` skips Foreman's minimal `.env` parser so dotenv-rails owns `.env` and a `.env` `PORT` cannot beat 3000; `exec` forwards Ctrl-C/TERM straight to Foreman.

Other installers differ: `tailwindcss-rails` exports `RUBY_DEBUG_OPEN`/`RUBY_DEBUG_LAZY` and omits `--env /dev/null`; `vite_rails` does not overwrite `bin/dev` at all and only writes `Procfile.dev`. See section 3 of the linked Rails post for the full comparison.

Useful commands: `bin/dev` (all processes), `bin/dev web` (only web; Foreman sets formation to `web=1`), `bin/dev -p 4000` (base port 4000 → web 4000, js 4100, css 4200), `foreman check -f Procfile.dev` (validation), and `foreman run -f Procfile.dev bin/rails db:migrate` (one-off command with the app's env). Note that Thor class options go **after** the subcommand: `foreman -f Procfile.dev check` errors with a usage message in the current Thor version.

</details>

## 八、限制、常见坑与替代品

### 8.1 Foreman 不解决的问题

- **不做重启/健康检查/退避**：子进程退出就关闭整组，适合开发时的「快速失败」，不适合无人值守服务。
- **不做日志轮转/持久化**：`start` 只有终端聚合输出；生产要靠 systemd journal、supervisord 日志或容器日志。
- **没有每进程 TTY**：子进程共享管道，调试器/IRB/密码输入等需要 TTY 的交互会受影响。Rails 前端 gem 通过
  `RUBY_DEBUG_OPEN=true`（配合 `rdbg -A`）绕过，而不是给每个进程开伪终端。
- **只给直接子进程发信号**：`kill_children` 对 `@running` 里的直接 pid 调 `Process.kill`
  （`foreman/lib/foreman/engine.rb:189-205`），不创建进程组；Procfile 命令如果自己 fork 后台进程，
  需要自己保证退出时清理干净。
- **`.env` 不是 dotenv**：复杂语法会被静默忽略或当成字面量；Rails 项目建议统一只让一个加载器解析。
- **端口是隐式约定**：按 Procfile 顺序 ×100 分配，重排 Procfile 或改 `-p` 会改变所有端口；
  硬编码端口的服务（例如 Vite 配置里的 3036）不受 Foreman `PORT` 控制。
- **全局 gem 漂移**：不锁版本、不随 Bundler 安装；`bin/dev` 里的运行时 `gem install` 在离线环境不可用。

### 8.2 什么时候用 Foreman，什么时候换

| 场景 | 推荐 |
| --- | --- |
| 纯 Rails/importmap 项目 | 不需要 Foreman，`bin/rails server` 即可 |
| Rails + 1~2 个 JS/CSS watcher | `bin/dev`（Foreman）足够，注意预装 foreman、别把 `.env` 双解析 |
| 需要 `overmind connect web` 附着断点、单独重启/停止某个进程、每个进程独立 TTY | Overmind（tmux 后端） |
| 想要单二进制、无 Ruby 依赖 | forego、hivemind、honcho 等 Procfile 实现；Rails 项目需自己写 `bin/dev` |
| 已使用 Heroku 工具链 | `heroku local`（独立实现，别和 Ruby foreman 混淆） |
| 生产多进程 | systemd / supervisord / 容器编排（Kamal、Compose、Kubernetes）；可用 `foreman export` 生成初稿 |

结论：Foreman 是 Procfile 约定在本地最经典的实现，适合开发期把 web、watcher、worker 聚到一个
入口，并让日志和信号有一个统一的收口。只要记住它的三个边界——**不做重启、单进程失败即全停、
`.env` 只是极简解析**——就能避免大部分坑；需要更强的开发体验换 Overmind，需要生产可靠性
交给真正的 init system 或编排平台。

<details markdown="1">
<summary>English</summary>

Foreman does not solve: crash restart, health checks, backoff, log rotation/persistence, per-process TTY (pipes only, hence `RUBY_DEBUG_OPEN` + `rdbg -A`), process-group cleanup (it signals only direct child pids, `foreman/lib/foreman/engine.rb:189-205`), dotenv-compatible `.env` parsing, dynamic port discovery beyond its ordered ×100 convention, or global gem version pinning.

Use Foreman for a small Rails + watcher dev setup (`bin/dev`), remembering to preinstall the gem and avoid double `.env` parsing. Use Overmind when you need `overmind connect web`, per-process TTYs, or restarting one process. Use forego/hivemind/honcho if you want a single-binary Procfile runner without Ruby. Use systemd/supervisord/Kamal/containers for production; `foreman export` can seed the migration.

In short: Foreman is the classic local implementation of Procfile semantics — a single entry point for web, watchers and workers with unified logging and signal handling. Remember its three boundaries: no restart, any child failure stops the group, and `.env` is a minimal parser. Switch to Overmind for a stronger dev experience, and to a real init system/orchestrator for production reliability.

</details>

## 参考

- [Foreman GitHub](https://github.com/ddollar/foreman) · [README](https://github.com/ddollar/foreman/blob/v0.90.0/README.md) · [Changelog](https://github.com/ddollar/foreman/blob/main/Changelog.md) · [man page](https://ddollar.github.io/foreman/)
- [Don't Bundle Foreman (wiki)](https://github.com/ddollar/foreman/wiki/Don't-Bundle-Foreman)
- [Introducing Foreman — David Dollar (2011-05-06)](https://web.archive.org/web/20261211112942/http://blog.daviddollar.org/2011/05/06/introducing-foreman.html)（Wayback 存档）
- [The Procfile — Heroku Dev Center](https://devcenter.heroku.com/articles/procfile)
- [Overmind](https://github.com/DarthSim/overmind) · [forego](https://github.com/ddollar/forego) · [honcho](https://github.com/nickstenning/honcho)
- 站内：[Rails 开发环境与数据库授权](/posts/rails-development-environment-and-database-roles/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`ddollar/foreman@v0.90.0`](https://github.com/ddollar/foreman/tree/v0.90.0) · [`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3) · [`rails/jsbundling-rails@v1.3.1`](https://github.com/rails/jsbundling-rails/tree/v1.3.1)。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 仓库 | 文件 | 引用位置 | 源码 |
| --- | --- | --- | --- |
| ddollar/foreman | `lib/foreman/process.rb` | L30-L37、L48-L55 | [查看](https://github.com/ddollar/foreman/blob/v0.90.0/lib/foreman/process.rb#L30-L37) |
| ddollar/foreman | `lib/foreman/engine.rb` | L13、L27-L31、L54-L63、L67-L92、L99-L138、L167-L170、L189-L205、L271-L285、L283-L285、L323-L331、L362-L370、L362-L379、L406-L419、L422-L462、L422-L492、L464-L492 | [查看](https://github.com/ddollar/foreman/blob/v0.90.0/lib/foreman/engine.rb#L13) |
| ddollar/foreman | `lib/foreman/env.rb` | L7-L20 | [查看](https://github.com/ddollar/foreman/blob/v0.90.0/lib/foreman/env.rb#L7-L20) |
| ddollar/foreman | `README.md` | L5、L7-L11、L27-L38 | [查看](https://github.com/ddollar/foreman/blob/v0.90.0/README.md#L5) |
| rails/jsbundling-rails | `lib/install/dev` | L3-L6、L3-L11、L11 | [查看](https://github.com/rails/jsbundling-rails/blob/v1.3.1/lib/install/dev#L3-L6) |
| ddollar/foreman | `lib/foreman/procfile.rb` | L64-L69、L92-L98 | [查看](https://github.com/ddollar/foreman/blob/v0.90.0/lib/foreman/procfile.rb#L64-L69) |
| ddollar/foreman | `lib/foreman/cli.rb` | L20-L27、L41-L49、L45、L47-L49、L51-L71、L73-L81、L125-L139、L153-L161、L164-L170 | [查看](https://github.com/ddollar/foreman/blob/v0.90.0/lib/foreman/cli.rb#L20-L27) |
| ddollar/foreman | `lib/foreman/engine/cli.rb` | L56-L67 | [查看](https://github.com/ddollar/foreman/blob/v0.90.0/lib/foreman/engine/cli.rb#L56-L67) |
| ddollar/foreman | `lib/foreman/export.rb` | L28-L36 | [查看](https://github.com/ddollar/foreman/blob/v0.90.0/lib/foreman/export.rb#L28-L36) |
| ddollar/foreman | `lib/foreman/export/systemd.rb` | L20-L32 | [查看](https://github.com/ddollar/foreman/blob/v0.90.0/lib/foreman/export/systemd.rb#L20-L32) |
| ddollar/foreman | `lib/foreman/export/supervisord.rb` | L6-L14 | [查看](https://github.com/ddollar/foreman/blob/v0.90.0/lib/foreman/export/supervisord.rb#L6-L14) |
| ddollar/foreman | `lib/foreman/export/base.rb` | L29-L43 | [查看](https://github.com/ddollar/foreman/blob/v0.90.0/lib/foreman/export/base.rb#L29-L43) |
| rails/rails | `railties/lib/rails/generators/rails/app/templates/bin/dev.tt` | L1 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/generators/rails/app/templates/bin/dev.tt#L1) |
| rails/rails | `railties/lib/rails/generators/rails/app/templates/bin/setup.tt` | L43 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/generators/rails/app/templates/bin/setup.tt#L43) |

<!-- source-index:end -->
