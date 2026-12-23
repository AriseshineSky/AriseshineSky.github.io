---
title: "Foreman vs Overmind：Rails 开发环境的 Procfile 进程管理器对比"
date: 2026-12-23 10:00:00 -0600
categories: [ruby, tooling]
tags: [rails, ruby, foreman, overmind, procfile, tmux, process-manager, bin-dev]
description: >-
  同样读 Procfile.dev，Foreman 用管道聚合日志、按固定规则分配端口、任一子进程退出就全停；
  Overmind 把每个进程放进 tmux pane，提供真实 TTY、connect/restart/stop/status 与 can-die/auto-restart。
  这篇按 ddollar/foreman v0.90.0 与 DarthSim/overmind v2.5.1 的源码对比两者在 Rails bin/dev 里的接入、
  信号、端口、环境变量与坑，并给出迁移脚本和选型表。
---

> 源码对照：`ddollar/foreman` **v0.90.0**、`DarthSim/overmind` **v2.5.1**（`a990724`）、
> `rails/rails` **v8.1.3**、`rails/jsbundling-rails` **v1.3.1**。正文里的 `file:line` 以 `<目录>/` 前缀区分仓库
> （`foreman/`、`overmind/`、`rails/`、`jsbundling/`），文末有固定版本 permalink 索引。
> 本地实测环境：Foreman 0.90.0、Overmind 2.5.1、tmux 3.8。
> 站内相关：[Foreman 详解：Procfile 进程管理器](/posts/foreman-procfile-process-manager/)、
> [Rails 开发环境与数据库授权](/posts/rails-development-environment-and-database-roles/)。

Rails 项目装上 `jsbundling-rails`、`cssbundling-rails` 或 `tailwindcss-rails` 之后，`bin/dev` 通常会被
改写成一句 `exec foreman start -f Procfile.dev ...`。于是开发者每天面对的是 Foreman：`web` 跑 Puma，
`js` / `css` 跑 watcher，日志带时间戳和进程名前缀，任何一个子进程挂掉整组一起退出。

但 Procfile 的实现不止 Foreman。**Overmind** 是 Evil Martians 生态里另一个 Procfile 进程管理器，
用 Go 写单二进制，底层依赖 tmux。它的卖点很具体：每个进程有自己的 tmux pane（因此有真实 TTY），
可以 `overmind connect web` 附着进去，也可以只重启某个进程、允许某个 watcher 退出、或让崩溃的进程自动重启。
这些能力正好补上 Foreman 在开发体验上的空白，但代价是要引入 tmux，而且行为细节和 Foreman 并不完全一样。

这篇把两者放在 Rails 开发环境的同一张桌子上比较：先看定位，再看 `bin/dev` 怎么接，
然后按输出/TTY、生命周期、端口、环境变量、安装运维逐项对照。结论不是「谁取代谁」，
而是**知道它们分别在哪些边界上更强，以及迁移时哪些行为会悄悄变**。

## TL;DR

- **定位不同。** Foreman 是 Ruby gem 写的 Procfile 本地运行器 + 配置导出器；Overmind 是 Go 二进制 + tmux，
  专注本地多进程的开发体验（connect、单进程 restart/stop、can-die、auto-restart）。
- **输出与 TTY 是最大体验差异。** Foreman 把子进程 stdout/stderr 接到管道，子进程看到 `TTY=false`，
  交互式调试/REPL/密码输入不可用，很多工具还会因为非 TTY 关闭颜色或块缓冲；Overmind 在 tmux pane 里跑进程，
  `TTY=true`、`STDIN_TTY` 也为真，默认不加时间戳，可用 `overmind connect web` 附着到进程窗口。
- **默认失败语义相同，但 Overmind 可配置。** 两者默认都是「任意子进程退出就停掉整组」。Foreman 没有例外；
  Overmind 可以用 `-c/--can-die` 允许某些进程退出、用 `-r/--auto-restart` 自动重启（轮询间隔 100ms，**没有退避**，
  崩溃循环会刷屏），也可以 `overmind restart/stop <process>` 只操作单个进程。
- **信号不同。** Foreman 优雅关闭默认给子进程发 `SIGTERM`，只发给直接子 pid，等 `-t` 秒后 `SIGKILL`；
  Overmind 默认发 `SIGINT`，而且发给**进程组** `-pid`，可用 `-i process=TERM` 按进程改信号。
- **端口与命名不同。** 两者基础端口都是 `-p` > 环境变量 `PORT` > `5000`、进程间步长 `100`。
  Foreman 多实例是 `web.1`、`web.2`，端口依次 `+1`；Overmind 多实例是 `web#1`、`web#2`，端口按 formation 步长 `+10`。
  `PS` 环境变量也分别是 `web.1` 与 `web#1`。
- **命令参数不兼容。** `foreman start -f Procfile.dev web` 只跑 `web`；`overmind start -f Procfile.dev web`
  **会忽略位置参数并启动全部进程**，必须写 `-l web` / `--processes web`。把 `bin/dev` 换成 Overmind 时这是第一个坑。
- **环境变量加载都要小心双重解析。** Foreman 用极简手写 `.env` 解析器，Rails 安装器通常传 `--env /dev/null`；
  Overmind 用 godotenv 依次加载 `~/.overmind.env`、`./.overmind.env`、`./.env`、`$OVERMIND_ENV`，
  可用 `OVERMIND_SKIP_ENV` 跳过 `.env`（**只要变量存在就生效，哪怕值是 0**）。两者都会和 `dotenv-rails` 抢 `.env`。
- **安装与生产边界。** Foreman 官方建议装在全局、不要进 Gemfile，`foreman export` 可生成 systemd/supervisord 配置；
  Overmind 的 Ruby gem 官方建议放进 `Gemfile` 的 `:development` 组并用 binstub 固定版本，支持 daemon/socket/remote 控制，
  但两者都不是生产级监督器（没有健康检查、退避重启、日志轮转）。

<details markdown="1">
<summary>English</summary>

- **Different roles.** Foreman is a Ruby gem: a local Procfile runner plus a config exporter. Overmind is a Go binary backed by tmux, focused on local DX: connect, per-process restart/stop, can-die processes, and auto-restart.
- **Output and TTY are the biggest DX difference.** Foreman pipes child stdout/stderr, so children see `TTY=false`: interactive debuggers/REPLs/password prompts do not work, and many tools disable colors or switch to block buffering. Overmind runs each process in a tmux pane, so stdout/stdin are real TTYs; it does not add timestamps by default, and `overmind connect web` attaches to the actual process window.
- **Default failure semantics match; configurability differs.** Both stop the whole group when any child exits by default. Foreman offers no exception. Overmind supports `-c/--can-die`, `-r/--auto-restart` (100ms polling, **no backoff**, so crash loops spin), and per-process `restart`/`stop`.
- **Signals differ.** Foreman sends `SIGTERM` to direct child pids and `SIGKILL` after `-t` seconds. Overmind sends `SIGINT` by default to the **process group** (`-pid`) and supports per-process `-i process=TERM`.
- **Ports and names differ.** Both use `-p` > env `PORT` > `5000` with a `100` step between process types. Foreman scales instances as `web.1`, `web.2` with ports `+1`; Overmind uses `web#1`, `web#2` with a formation port step of `+10`. `PS` is `web.1` vs `web#1`.
- **CLI arguments are incompatible.** `foreman start -f Procfile.dev web` runs only `web`; `overmind start -f Procfile.dev web` **silently ignores the positional argument and starts everything**. Use `-l web` / `--processes web`. This is the first trap when replacing `bin/dev`.
- **Both can double-load `.env`.** Foreman has a minimal hand-written parser and installers usually pass `--env /dev/null`. Overmind uses godotenv and loads `~/.overmind.env`, `./.overmind.env`, `./.env`, then `$OVERMIND_ENV`; `OVERMIND_SKIP_ENV` skips `.env` (its mere presence works, even `0`). Either tool can conflict with `dotenv-rails`.
- **Install and production boundaries.** Foreman tells Ruby users not to put it in the Gemfile and can `export` to systemd/supervisord. Overmind's Ruby gem recommends the `:development` Gemfile group and a binstub; it offers daemon/socket/remote control. Neither is a production supervisor: no health checks, backoff restart, or log rotation.

</details>

## 一、先看定位：同一份 Procfile，两种实现哲学

Foreman 诞生于 2010 年，作者 David Dollar，实现的是 Heroku **Procfile** 约定：读取
`<process-name>: <command>`，在本机一起启动，或者导出成别的进程管理器配置。它非常稳定，
`v0.90.0` 的核心仍然是「Shell 进程 + 管道 + 信号转发 + 极简 `.env` 解析」。
站内那篇 [Foreman 详解](/posts/foreman-procfile-process-manager/) 已经把 `start/run/check/export`
逐段拆过，这里不重复源码走读，只抽出和 Overmind 对比相关的行为。

Overmind 的作者是 Sergey "DarthSim" Aleksandrovich，README 明确写着「Highly inspired by Foreman」
（`overmind/README.md:447-451`）。它想解决的是 Foreman 这类工具的一个具体副作用：
子进程的 stdout 是管道，于是程序以为自己输出到文件，出现延迟、丢颜色、丢交互；
或者工具随意加时间戳。Overmind 的解法是**把每个 Procfile 进程放进 tmux 会话的一个 window/pane**，
再用 tmux 的 control mode 抓输出（`overmind/README.md:16-20`、`overmind/README.md:40-51`）。
所以它天然带三个能力：每个进程一个 PTY、可以附着进任意 pane、可以通过 tmux 窗口操作单个进程。

两者的版本与平台边界：

| 维度 | Foreman v0.90.0 | Overmind v2.5.1 |
| --- | --- | --- |
| 实现 | Ruby gem（依赖 `thor` 等） | Go 单二进制 + `tmux` |
| Procfile | 解析后直接 `Process.spawn` 子进程 | 每个条目启动一个 tmux window/pane |
| 输出 | 管道 + 自建线程按行聚合 | tmux control mode 捕获 pane 输出 |
| 交互/调试 | 无 TTY，需远程调试或重定向 | 真实 PTY，`overmind connect` 附着 |
| 控制能力 | 整组启停、`export` 生成配置 | 单进程 restart/stop、status、daemon、socket/TCP 控制 |
| 平台 | Ruby 可用的平台 | Linux / *BSD / macOS，Windows 不支持（`overmind/README.md:57`） |
| 与 Rails 的关系 | 多个前端 gem 生成的 `bin/dev` 默认调用它 | 需自己改 `bin/dev`，官方提供 Ruby gem 接入说明 |

需要强调的是，Overmind 不是「更重的 Foreman」那么简单：**它把进程管理的一部分权限从终端前台
转移到了 tmux session 和本地 socket**。这带来了 `overmind restart web` 这种方便，也带来了
「tmux 必须在、`.overmind.sock` 会残留、嵌套 tmux 需要额外操作」这些成本。

<details markdown="1">
<summary>English</summary>

Foreman was created in 2010 by David Dollar around Heroku's Procfile convention: a line is `<process-name>: <command>`, and Foreman runs the processes locally or exports them to another supervisor. Its v0.90.0 core is still stable and simple: spawned child processes, pipes, signal forwarding, and a minimal `.env` parser. The companion post (in Chinese) walks through `start/run/check/export` line by line; here we only extract the behaviors relevant to the comparison.

Overmind by Sergey "DarthSim" Aleksandrovich says it is "Highly inspired by Foreman" (`overmind/README.md:447-451`). It targets a concrete side effect of pipe-based runners: processes think they are logging to a file, causing lag, lost colors, and no interactive input, or tools add unwanted timestamps. Overmind puts each process in a tmux window/pane and captures output through tmux control mode (`overmind/README.md:16-20`, `overmind/README.md:40-51`). That gives it a real PTY per process, attachability, and per-window control.

Key boundaries: Foreman is a Ruby gem; Overmind is a Go binary plus tmux, supports Linux/*BSD/macOS only (`overmind/README.md:57`), and is controlled partly through a tmux session plus a local socket. Foreman is called by the default Rails frontend installers; Overmind requires changing `bin/dev` (its Ruby gem documents one approach). Overmind is not simply "a heavier Foreman": it moves control into tmux and a local socket, which enables `overmind restart web` but adds tmux and socket-management costs.

</details>

## 二、在 Rails 里接入 `bin/dev`

裸 Rails 8.1 的 `bin/dev` 只有一行：

```sh
exec "./bin/rails", "server", *ARGV
```

（`rails/railties/lib/rails/generators/rails/app/templates/bin/dev.tt:1`）。
当前端 gem 的安装任务覆盖它之后，`jsbundling-rails` v1.3.1 生成的脚本大致是
（`jsbundling/lib/install/dev:3-11`）：

```sh
if gem list --no-installed --exact --silent foreman; then
  echo "Installing foreman..."
  gem install foreman
fi

export PORT="${PORT:-3000}"

exec foreman start -f Procfile.dev --env /dev/null "$@"
```

这也是为什么 Rails 开发者对 Foreman 的默认印象是「`bin/dev` 的实现」：
`--env /dev/null` 用来避免 Foreman 再读一次 `.env`（`.env` 交给 `dotenv-rails`），
`"$@"` 让 `bin/dev web`、`bin/dev -p 4000` 能透传给 Foreman。
不同安装器的差异（`tailwindcss-rails` 不带 `--env /dev/null`、`vite_rails` 不覆盖 `bin/dev`）
见站内 [Rails 开发环境与数据库授权](/posts/rails-development-environment-and-database-roles/) 第三节。

### 2.1 用 Overmind 替换 `bin/dev`

Overmind 官方 Ruby gem 的建议是：把 gem 放进 `:development` 组，用 binstub 固定团队版本，
再让 `bin/dev` 调 Overmind（`overmind/packaging/rubygems/README.md:29-55`）：

```ruby
# Gemfile
group :development do
  gem "overmind"
end
```

```sh
bundle install
bundle binstubs overmind
```

一个兼容原有常见用法的 `bin/dev`：

```sh
#!/usr/bin/env sh
set -e

export PORT="${PORT:-3000}"

# Foreman 的位置参数是进程名；Overmind 的位置参数会被忽略。
# 把 `bin/dev web` 翻译成 `bin/overmind start ... -l web`。
if [ "${1:-}" != "" ] && [ "${1#-}" = "$1" ]; then
  set -- -l "$@"
fi

exec bin/overmind start -f Procfile.dev "$@"
```

这里有个容易踩的差异：**`overmind start -f Procfile.dev web` 不会只启动 `web`**。
Overmind 的进程过滤只看 `-l/--processes` / `-x/--ignored-processes` / `-m/--formation`
（`overmind/main.go:46-65`、`overmind/start/command.go:69-101`），位置参数不在其中。
本地实测 `overmind start -f Procfile.dev -p 4000 web` 启动了 `web` 和 `js` 两个进程；
`overmind start -f Procfile.dev -l web` 才只启动 `web`。

另外，如果项目用 `dotenv-rails` 管理 `.env`，建议让 Overmind 跳过自己的 `.env` 加载，
避免两套解析器互相覆盖。可以放在项目根的 `.overmind.env`：

```dotenv
OVERMIND_PROCFILE=Procfile.dev
OVERMIND_SKIP_ENV=1
```

Overmind 在启动命令前会加载 `~/.overmind.env` 和 `./.overmind.env`，
然后才检查 `OVERMIND_SKIP_ENV` 决定是否读 `./.env`（`overmind/main.go:206-223`）。
注意 `OVERMIND_SKIP_ENV` 用的是 `os.LookupEnv`——**只要变量存在就跳过，哪怕值是 `0` 或空字符串**
（`overmind/main.go:212-215`）。如果不希望跳过 `.env`，就不要设置这个变量。

还有两个工程细节：

- `bin/overmind` 是 Ruby wrapper，负责检查平台/tmux 并启动打包的二进制
  （`overmind/packaging/rubygems/lib/overmind/cli.rb:10-31`）；
  它会增加一个 Ruby 启动进程，但退出码会通过 `$?.exitstatus` 传回。
  也可以直接用 Homebrew / release 二进制 / `go install` 安装，这时把 `bin/dev` 里的
  `bin/overmind` 换成 `overmind` 即可（官方 README 的安装方式见 `overmind/README.md:55-99`）。
- `.overmind.sock` 默认创建在项目根目录（可用 `-s` 改路径，`overmind/main.go:17-33`）。
  把它加进 `.gitignore`；Overmind 异常退出后若残留 socket，下一次启动会提示
  “it looks like Overmind is already running. If it's not, remove ./.overmind.sock and try again”
  （`overmind/start/command_center.go:36-42`）。

<details markdown="1">
<summary>English</summary>

Bare Rails 8.1 `bin/dev` is a single line, `exec "./bin/rails", "server", *ARGV` (`rails/railties/lib/rails/generators/rails/app/templates/bin/dev.tt:1`). After a frontend installer overwrites it, `jsbundling-rails` v1.3.1 generates roughly the script shown above (`jsbundling/lib/install/dev:3-11`): install Foreman if missing, default `PORT=3000`, and `exec foreman start -f Procfile.dev --env /dev/null "$@"`. `--env /dev/null` keeps Foreman's `.env` parser out of the way so dotenv-rails owns `.env`, and `"$@"` forwards `bin/dev web` and `bin/dev -p 4000`. Other installers differ (`tailwindcss-rails` omits `--env /dev/null`; `vite_rails` does not replace `bin/dev`); see section 3 of the linked Rails post.

Overmind's Ruby gem README recommends adding `gem "overmind"` to the `:development` group, generating a binstub, and changing `bin/dev` to call Overmind (`overmind/packaging/rubygems/README.md:29-55`). The wrapper in this section maps the legacy positional process argument: Foreman treats `bin/dev web` as "run only web", while **`overmind start -f Procfile.dev web` ignores the positional argument and starts all processes**; filtering uses `-l` / `-x` / `-m` (`overmind/main.go:46-65`, `overmind/start/command.go:69-101`). Local testing confirmed that adding `web` at the end still started both `web` and `js`, while `-l web` ran only `web`.

If `dotenv-rails` owns `.env`, put `OVERMIND_SKIP_ENV=1` in `./.overmind.env` (or export it). Overmind loads `~/.overmind.env` and `./.overmind.env` before checking `OVERMIND_SKIP_ENV` (`overmind/main.go:206-223`). The skip check is `os.LookupEnv`, so **any value, including `0` or an empty string, skips `.env`** (`overmind/main.go:212-215`); unset the variable if you want `.env` loaded. `OVERMIND_PROCFILE=Procfile.dev` lets `bin/overmind start` default to the Rails Procfile.

The `bin/overmind` binstub is a Ruby wrapper that validates the platform/tmux and spawns the bundled binary (`overmind/packaging/rubygems/lib/overmind/cli.rb:10-31`). Homebrew, release binaries, and `go install` are alternatives (`overmind/README.md:55-99`); in that case call `overmind` directly in `bin/dev`. The default socket `./.overmind.sock` (`overmind/main.go:17-33`) should be gitignored; a stale socket produces the "already running / remove ./.overmind.sock" message (`overmind/start/command_center.go:36-42`).

</details>

## 三、输出、TTY 与 `overmind connect`

### 3.1 Foreman：管道 + 行聚合

Foreman 为每个进程实例创建一对管道，把 writer 作为子进程的 stdout/stderr
（`foreman/lib/foreman/engine.rb:362-379`），`Process#run` 最终调用
`Process.spawn env, expanded_command(env), :out => output, :err => output`
（`foreman/lib/foreman/process.rb:48-55`）。后台线程用 `IO.select` 同时监听 self-pipe 和所有子进程管道，
按行读取（`foreman/lib/foreman/engine.rb:406-419`），再由 `Foreman::Engine::CLI#output`
加时间戳和进程名前缀（`foreman/lib/foreman/engine/cli.rb:56-67`）：

```text
11:02:10 web.1  | started with pid 372897
11:02:10 js.1   | started with pid 372898
```

这种模型的直接后果：

- 子进程的 stdout/stdin **不是 TTY**。本地实测 Ruby 子进程打印 `TTY=false`；
  `$stdin.tty?` 为 false，断点调试器、IRB、密码输入、需要终端控制字符的程序无法直接操作。
  Rails 前端安装器因此常在 `Procfile.dev` 里给 `web` 额外加 `RUBY_DEBUG_OPEN=true`，
  让 `debug` gem 启动远程调试端口，再用 `rdbg -A` 附着。
- 很多程序在非 TTY 下会关闭彩色输出或改为块缓冲；Foreman 按行读取，长输出可能延迟或丢颜色，
  但这取决于子进程自己的行为（Ruby 的 `$stdout.sync` 默认不是 true）。
- 好处是实现简单、跨平台、没有额外依赖；`timestamps + 前缀` 对 grep/复制日志也方便。

### 3.2 Overmind：每个进程一个 tmux pane

Overmind 启动 tmux 时使用 control mode（`-C`），为每个进程建立 window/pane，
并把 `remain-on-exit on`、`allow-rename off` 设上，以便进程退出后还能查看状态和退出码
（`overmind/start/tmux.go:69-116`）。tmux 通过 `%output` 把 pane 输出送到 Overmind，
Overmind 在 `listen` 里解析并转交给 `multiOutput`（`overmind/start/tmux.go:125-151`、`overmind/start/tmux.go:182-191`），
后者按进程名加颜色前缀（可选时间戳，`overmind/start/multi_output.go:101-132`）：

```text
web    | web PORT=4000 PS=web TTY=true LANG=en_US.UTF-8
js     | js PORT=4100 PS=js TTY=true
```

本地实测 Overmind 子进程看到 `TTY=true`，且 stdin 也是 TTY。带来的好处：

- 彩色输出、交互式提示、REPL、断点控制台都按原程序预期工作；
- `overmind connect web` 可以直接附着到 `web` 的 tmux window，进入进程的真实终端。
  实现上，`connect` 先通过本地 socket 向 master 请求 `get-connection <name>`
  （`overmind/cmd_connect.go:26-44`、`overmind/start/command_center.go:145-166`），
  拿到 tmux socket 名和 `session:window` 后执行 `tmux -L <socket> attach -t <target>`
  （`overmind/cmd_connect.go:44-55`）。不写进程名时默认第一个进程（`overmind/start/command_center.go:157-159`）。
- 默认**不加时间戳**（`overmind/README.md:255-262`）；需要时加 `-T` / `OVERMIND_SHOW_TIMESTAMPS=1`。
  颜色用 xterm 256 色码，可用 `-b` / `OVERMIND_COLORS` 调整。

需要注意的边界：

- Overmind 不是把日志直接丢到终端，而是经过 tmux control mode → Overmind → `multiOutput` 的格式化和前缀；
  它没有按进程写日志文件的选项（`overmind echo` 只是把 master 的合并输出镜像给另一个客户端）。
- `overmind connect` 是**附着到进程终端**，不是「查看日志」；你在 pane 里的键盘输入会直接送给进程。
  退出附着用 tmux prefix + `d`（默认 `Ctrl-b d`）。如果你本来就在 tmux session 里运行 Overmind，
  `connect` 会进入嵌套 tmux，需要按两次 prefix 再 `d` 才能只退出 Overmind 的 window。
- 因为每个进程都占一个 tmux window，进程多时 tmux 自身的开销和终端窗口状态也要考虑；
  这也是 Overmind README 推荐 tmux 用得不重的场景试试 Hivemind 的原因（`overmind/README.md:51`）。

<details markdown="1">
<summary>English</summary>

**Foreman uses pipes and line aggregation.** For every process instance it creates a pipe and uses the write end as child stdout/stderr (`foreman/lib/foreman/engine.rb:362-379`), spawning with `Process.spawn env, expanded_command(env), out: output, err: output` (`foreman/lib/foreman/process.rb:48-55`). A background thread selects over a self-pipe and all child pipes, reads lines (`foreman/lib/foreman/engine.rb:406-419`), and prints timestamps plus process prefixes (`foreman/lib/foreman/engine/cli.rb:56-67`).

Consequences: child stdout/stdin are **not TTYs** (local test: `TTY=false`, stdin TTY false), so debuggers, IRB, password prompts, and terminal-control tools cannot read keyboard input directly. That is why Rails installers often add `RUBY_DEBUG_OPEN=true` to the `web` command and expect `rdbg -A`. Programs may also disable colors or switch to block buffering when stdout is a pipe. The benefits are simplicity, portability, and grep-friendly timestamped logs.

**Overmind runs each process in a tmux pane.** It starts tmux in control mode (`-C`), one window/pane per process, sets `remain-on-exit on` and `allow-rename off` (`overmind/start/tmux.go:69-116`), parses `%output` control-mode messages (`overmind/start/tmux.go:125-151`, `overmind/start/tmux.go:182-191`), and formats lines with optional timestamps in `multiOutput` (`overmind/start/multi_output.go:101-132`). Local testing showed `TTY=true` and stdin TTY true.

`overmind connect web` asks the master over the local socket for `get-connection <name>` (`overmind/cmd_connect.go:26-44`, `overmind/start/command_center.go:145-166`) and then runs `tmux -L <socket> attach -t <target>` (`overmind/cmd_connect.go:44-55`). With no process name it defaults to the first one (`overmind/start/command_center.go:157-159`). There are no timestamps unless you pass `-T` / `OVERMIND_SHOW_TIMESTAMPS=1` (`overmind/README.md:255-262`); colors and process names are configurable.

Caveats: output is still relayed through tmux control mode and Overmind's `multiOutput`, not written as per-process log files (`overmind echo` mirrors the master's merged stream). `connect` attaches to the process terminal rather than showing a log view: keystrokes go to the process, and you detach with the tmux prefix + `d`. Inside an existing tmux session this is a nested tmux, so use the prefix twice before `d`. Each process also costs a tmux window/pane; Overmind's README points users who do not need tmux to Hivemind (`overmind/README.md:51`).

</details>

## 四、生命周期：失败、重启与信号

### 4.1 默认行为：任一子进程退出，整组关闭

Foreman 的主循环 `wait_for_shutdown_or_child_termination` 里，任意子进程退出就 break，
随后进入 `terminate_gracefully`：给所有子进程发 `SIGTERM`，在 `options[:timeout]`（默认 5 秒）内等待，
超时后 `SIGKILL`（`foreman/lib/foreman/engine.rb:422-492`、`foreman/lib/foreman/cli.rb:20-27`）。
第一个退出进程的退出码会成为 Foreman 自己的退出码（`foreman/lib/foreman/engine.rb:54-63`）。
Foreman 不提供自动重启，也没有「允许某进程先死」的选项——`js watcher` 因语法错误退出，
Rails server 也会被一起停掉。

Overmind 的默认行为类似，但实现完全不同。每个进程由一个 goroutine 观察，
每 100ms 用 `syscall.Kill(pid, 0)` 检查存活（`overmind/start/process.go:12`、`overmind/start/process.go:70-101`、
`overmind/start/process.go:171-196`）。任一进程 `dead` 后，`StartObserving` 返回并通知 `doneTrig`，
`waitForExit` 随后对所有进程调用 `Stop`，等待 `-t` 秒（默认 5 秒），再 `Kill`（SIGKILL）
（`overmind/start/command.go:196-225`、`overmind/start/command.go:237-248`）。

本地实测两者默认都会因一个 `crash` 进程退出而停掉 `web`；差别在退出码：
Foreman 把 `crash` 的 `exit 7` 作为自己的退出码；Overmind 2.5.1 + tmux 3.8 在同样场景下顶层返回了 `0`。
Overmind 源码的意图是取所有 pane 的最大 `pane_dead_status`（`overmind/start/tmux.go:203-220`），
但如果你在脚本里依赖 Overmind 的退出码，**最好用 `overmind status` 或日志确认，而不是只看 `$?`**。

### 4.2 Overmind 的三类控制开关

| 开关 | 行为 | 适合场景 |
| --- | --- | --- |
| `-c/--can-die name,...` | 指定进程可以退出，不触发整组关闭；`--any-can-die` 允许所有进程退出 | 一次性任务、watcher 允许失效 |
| `-r/--auto-restart name,...` | 进程退出后自动 `respawn`；`all` 表示全部 | 偶发崩溃、需要常驻的 worker |
| `overmind restart/stop [name...]` | 通过 socket 操作单个/通配符匹配的进程 | 改完配置只重启 `web`，或临时停 `js` |

这几种能力都在源码里有明确边界：

- **`can-die` 不会自动重启。** `process.observe` 只有 `!p.canDieNow` 时才进入重启/死亡分支；
  `canDie` 进程退出后置 `keepingAlive=true`，状态变成 `dead` 但 master 继续运行
  （`overmind/start/process.go:171-196`）。本地实测 `overmind status` 显示
  `web running / crash dead`。如果你同时给同一个进程配了 `can-die` 和 `auto-restart`，
  `canDieNow` 会让它停在 dead 状态，不会走 `respawn`（v2.5.1 的 `observe` 分支就是这样实现的）。
- **`auto-restart` 没有退避/次数限制。** `observe` 发现进程不在就 `respawn`，
  `respawn` 只是重新 `neww -d -k`（`overmind/start/process.go:198-212`、`overmind/start/tmux.go:197-201`）。
  本地实测一个立即 `exit 7` 的进程在 1.2 秒内重启了 10 次（约每 100ms 一次）。
  不要用它兜底「有语法错误就一直失败的 watcher」，否则会刷屏烧 CPU。
- **`restart` 只重启目标进程。** `p.Restart()` 设置 `restart=true` 并 `Stop(false)`，
  观察循环检测到退出后重新 spawn（`overmind/start/process.go:137-140`、`overmind/start/process.go:187-190`）。
  本地实测 `overmind restart web` 后 `web` 的 PID 变化、`js` 的 PID 保持不变；
  `overmind stop web` 后 `web` 显示 dead、`js` 继续运行（`overmind/start/command_center.go:103-133`、
  `overmind/start/command_center.go:172-199`）。`restart/stop` 支持 `*` 通配符
  （`overmind/utils/utils.go:66-76`）。

### 4.3 信号：TERM vs INT，直接子 pid vs 进程组

这是迁移时最容易被忽略、但会真实影响进程清理的差异：

| 行为 | Foreman | Overmind |
| --- | --- | --- |
| 默认停止信号 | `SIGTERM` | 每个进程默认 `SIGINT`（`overmind/start/procfile.go:50-53`） |
| 发送对象 | `@running` 里的直接子 pid（`foreman/lib/foreman/engine.rb:189-205`） | 负 pid，即整个进程组（`overmind/start/process.go:153-159`） |
| 按进程改信号 | 不支持 | `-i process=TERM` / `OVERMIND_STOP_SIGNALS`（`overmind/start/handler.go:141-165`） |
| 超时强杀 | `-t` 秒后 SIGKILL | `-t` 秒后 SIGKILL |
| 其他信号转发 | `USR1`/`USR2` 转发给所有子进程（`foreman/lib/foreman/engine.rb:99-138`） | 未提供通用转发；`SIGINT`/`SIGTERM`/`SIGHUP` 触发 master 关闭流程（`overmind/start/command.go:211-225`） |

把区别落到 Rails 场景：

- Puma、Sidekiq 等通常同时处理 `INT` 和 `TERM`，所以默认信号不一定会立刻出问题。
  但如果你在 Procfile 里放了只 trap `TERM` 的自定义脚本，Overmind 默认发的 `INT` 可能让它走不到清理逻辑，
  这时要用 `-i script=TERM` 或 `OVERMIND_STOP_SIGNALS=script=TERM`。
- 如果你的命令自己 fork 后台子进程（`sh -c 'worker & wait'`），Foreman 只给直接子进程发信号，
  孙进程可能需要自己清理；Overmind 发给进程组，通常能覆盖同一组的子进程，
  但 `docker run` 这类会 detach 的进程仍然需要按 README 的 trap 方案处理
  （`overmind/README.md:431-437`）。另外 Overmind 的 `createScriptFile` 会把 Procfile 命令写进
  `#!/usr/bin/env sh` 脚本并执行（`overmind/start/command.go:166-181`），
  这和 Foreman 在 spawn 前对命令字符串做 `$KEY` 字面量替换（`foreman/lib/foreman/process.rb:30-37`）也不同：
  Overmind 里 `$PORT` 由 shell 在运行时展开，单引号内的 `$PORT` 不会被提前替换。

<details markdown="1">
<summary>English</summary>

**Default behavior: any child exit stops the group.** Foreman's wait loop breaks when any child exits and runs `terminate_gracefully`: send `SIGTERM`, wait `-t` seconds (default 5), then `SIGKILL` (`foreman/lib/foreman/engine.rb:422-492`, `foreman/lib/foreman/cli.rb:20-27`). The first exited child's status becomes Foreman's exit status (`foreman/lib/foreman/engine.rb:54-63`). There is no auto-restart and no way to let one process die without stopping the others.

Overmind watches each process from a goroutine every 100ms with `syscall.Kill(pid, 0)` (`overmind/start/process.go:12`, `overmind/start/process.go:70-101`, `overmind/start/process.go:171-196`). When any process becomes dead, `StartObserving` returns and signals `doneTrig`; `waitForExit` then stops all processes, waits `-t` seconds (default 5), and kills them with `SIGKILL` (`overmind/start/command.go:196-225`, `overmind/start/command.go:237-248`). Local testing confirmed both stop a healthy `web` when a `crash` process exits. However, Foreman propagated `exit 7` as its own status, while Overmind 2.5.1 + tmux 3.8 returned `0`. Overmind's `ExitCode` intends to take the maximum `pane_dead_status` (`overmind/start/tmux.go:203-220`), but do not rely solely on `$?`; check `overmind status` or logs.

**Overmind's extra controls.** `-c/--can-die` lets named processes die without stopping the group; `--any-can-die` allows all; `-r/--auto-restart` respawns named processes (or `all`); `overmind restart/stop [name...]` controls individual processes over the socket, with `*` wildcards (`overmind/utils/utils.go:66-76`). Source boundaries: `can-die` leaves the process `dead` but keeps the master alive (`overmind/start/process.go:171-196`); because `canDieNow` skips the restart branch, combining `can-die` with `auto-restart` does not respawn it. `auto-restart` has **no backoff or attempt limit** (`overmind/start/process.go:198-212`, `overmind/start/tmux.go:197-201`); a process exiting immediately restarted 10 times in 1.2 seconds in testing. `restart` respawns only the target (`overmind/start/process.go:137-140`), and `stop` leaves it dead while others keep running (`overmind/start/command_center.go:103-133`, `overmind/start/command_center.go:172-199`).

**Signals.** Foreman sends `SIGTERM` by default to direct child pids (`foreman/lib/foreman/engine.rb:189-205`). Overmind defaults to `SIGINT` per process (`overmind/start/procfile.go:50-53`) and signals the process group via `-pid` (`overmind/start/process.go:153-159`); `-i process=TERM` overrides the signal per process (`overmind/start/handler.go:141-165`). Both kill after `-t` seconds. For Rails processes Puma/Sidekiq usually handle both signals, but custom scripts trapping only `TERM` may need `-i script=TERM`. Foreman only signals direct children; Overmind signals the group (though detached tools like `docker run` still need the README's trap workaround, `overmind/README.md:431-437`). Overmind writes each Procfile command into a `#!/usr/bin/env sh` script (`overmind/start/command.go:166-181`), so `$PORT` is expanded by the shell at runtime; Foreman replaces `$KEY` literally before spawning (`foreman/lib/foreman/process.rb:30-37`), so quoting behaves differently.

</details>

## 五、端口、formation 与进程选择

### 5.1 端口公式：基础步长 100，但多实例步长不同

Foreman 的端口是：

```ruby
base_port + (@processes.index(process) * 100) + (instance - 1)
```

其中 `base_port` 优先级为 `-p` > `.env` 里的 `PORT` > `ENV["PORT"]` > `5000`
（`foreman/lib/foreman/engine.rb:271-285`）。所以 `Procfile.dev` 里 `web` 是第 0 个、
`js` 是第 1 个、`css` 是第 2 个时，`-p 4000` 得到 `web=4000`、`js=4100`、`css=4200`；
`-m web=2` 时 `web.1=4000`、`web.2=4001`。

Overmind 的 `parseProcfile` 先按 Procfile 行顺序递增：每个条目处理完后 `port += portStep`（默认 100），
以某进程第一个实例的端口为基准，后续实例再加 `i * formationPortStep`（默认 10）
（`overmind/start/procfile.go:24-81`、`overmind/main.go:50-60`）。因此：

```text
$ overmind start -f Procfile.dev -p 4000 -m web=2,js=0
web#1 PORT=4000 PS=web#1
web#2 PORT=4010 PS=web#2
```

Overmind 也可以用 `-N` / `OVERMIND_NO_PORT` 完全不注入 `PORT`，或者用
`-P/--port-step`、`--formation-port-step` 调整步长（`overmind/main.go:50-60`）。
如果你在脚本里解析日志名或端口，注意 `web.1` 与 `web#1` 的区别；`overmind connect web#1`
在 shell 里还要给 `web#1` 加引号，避免 `#` 被当成注释。

### 5.2 进程选择与 formation

| 操作 | Foreman | Overmind |
| --- | --- | --- |
| 启动全部 | `bin/dev` / `foreman start -f Procfile.dev` | `bin/overmind start -f Procfile.dev` |
| 只启动指定进程 | `foreman start -f Procfile.dev web` | `... -l web`（或 `--processes web`） |
| 排除指定进程 | `-m all=1,web=0` | `... -x web`（或 `--ignored-processes web`） |
| 多个实例 | `-m web=2` → `web.1`、`web.2` | `-m web=2` → `web#1`、`web#2` |
| 端口基线与步长 | `-p 4000`，进程间 100、实例间 1 | `-p 4000`，进程间 100、实例间 10，可调 `-P` / `--formation-port-step` |
| 单独重启 / 停止 | 无，整组退出 | `overmind restart web` / `overmind stop web` |
| 进程状态 | 无 | `overmind status` / `ps` |
| 附着终端 | 无 | `overmind connect web` |

Overmind 的 `-m` 有额外限制：实例数必须满足 `num <= port_step / formation_port_step`
（默认 `100/10 = 10`），否则直接报错（`overmind/start/handler.go:106-139`）；可以用
`OVERMIND_PORT_STEP` 和 `OVERMIND_FORMATION_PORT_STEP` 调整。Foreman 对 `-m` 没有这个检查，
但端口步长和实例步长混在一起时也会冲突（例如实例数超过 100），需要自己保证端口不撞。

<details markdown="1">
<summary>English</summary>

Foreman computes `base_port + process_index * 100 + (instance - 1)`, where `base_port` is `-p` > env-file `PORT` > `ENV["PORT"]` > `5000` (`foreman/lib/foreman/engine.rb:271-285`). In a `web`, `js`, `css` Procfile with `-p 4000`, ports are 4000/4100/4200; `-m web=2` yields `web.1=4000`, `web.2=4001`.

Overmind's `parseProcfile` advances `port += portStep` (default 100) per Procfile entry, and each instance adds `i * formationPortStep` (default 10) (`overmind/start/procfile.go:24-81`, `overmind/main.go:50-60`). Hence `-p 4000 -m web=2` yields `web#1=4000`, `web#2=4010`. `-N` / `OVERMIND_NO_PORT` disables `PORT`; `-P` and `--formation-port-step` tune the steps. Note the naming difference (`web.1` vs `web#1`) and quote `web#1` in shells because `#` starts a comment.

Process selection differs: Foreman accepts a positional process (`foreman start ... web`) and sets formation to `web=1`; Overmind requires `-l web`, uses `-x` to exclude, and ignores positional arguments. Overmind's `-m` enforces `num <= port_step / formation_port_step` (10 by default) (`overmind/start/handler.go:106-139`); Foreman has no such check, so you must avoid port collisions yourself. Overmind also adds `restart`, `stop`, and `status` over its socket; Foreman has no per-process controls.

</details>

## 六、环境变量与配置优先级

### 6.1 Foreman：极简 `.env` + `--env` + `.foreman`

Foreman 默认在当前应用根目录读取 `.env`，也可用 `--env file1,file2` 指定多个文件
（`foreman/lib/foreman/cli.rb:153-161`）。它的解析器只识别行首 `KEY=VALUE`，处理简单的单/双引号，
不支持 `export`、变量展开、行内注释、多行值（`foreman/lib/foreman/env.rb:7-20`）。
加载后的键值会注入所有子进程，并覆盖父进程里的同名变量；Rails 项目如果同时用 `dotenv-rails`，
就会出现两套解析器。`jsbundling-rails` / `cssbundling-rails` 生成的 `bin/dev` 传
`--env /dev/null` 就是为了让 Foreman 读空文件、把 `.env` 留给 dotenv-rails，
同时防止 `.env` 里的 `PORT` 覆盖 `bin/dev` 导出的 `PORT=3000`。

项目根的 `.foreman` YAML 可以放 Foreman 默认选项（`port`、`formation`、`timeout` 等）
（`foreman/lib/foreman/cli.rb:125-139`），但它只影响 Foreman 自身，不改变 Puma/Vite 的配置。

### 6.2 Overmind：godotenv 链 + `OVERMIND_*` 变量

Overmind 在 `main()` 一开始、解析任何命令之前就加载环境文件（`overmind/main.go:175-177`、
`overmind/main.go:206-223`），顺序是：

1. `~/.overmind.env`
2. `./.overmind.env`
3. `./.env`（除非设置了 `OVERMIND_SKIP_ENV`）
4. `$OVERMIND_ENV` 中逗号分隔的额外文件

每一层都用 `godotenv.Overload`（`overmind/main.go:225-232`），也就是说**后面的文件会覆盖先前的值和当前 shell 的已有环境变量**。
本地实测 `.env` 里的 `export`、`${FOO}` 展开、引号和行内注释都能被正确处理，
语法兼容性比 Foreman 的手写解析器好得多；但它仍然会覆盖同名系统变量，所以 `.env` 里写 `PORT=3111` 时，
即使 `bin/dev` 先 `export PORT=3000`，Overmind 也会用 3111：
本地实测 `PORT=3000 overmind start -f Procfile.dev` 在 `.env` 有 `PORT=3111` 时得到
`web=3111`、`js=3211`；加上 `OVERMIND_SKIP_ENV=1` 后才恢复为 `web=3000`、`js=3100`。

因此 Rails 项目的建议是二选一：

- **用 `dotenv-rails` 管理 `.env`**：在 `.overmind.env` 或 `bin/dev` 里设置 `OVERMIND_SKIP_ENV=1`，
  避免 Overmind 在 Rails 启动前先把 `.env` 注入环境（否则 dotenv-rails 再加载一遍、且优先级可能相反）。
- **不用 `dotenv-rails`**：让 Overmind 加载 `.env`，就不要设置 `OVERMIND_SKIP_ENV`，
  同时别在 `bin/dev` 里再手写 export 同名变量（或者明确知道 `.env` 会覆盖它）。

Overmind 的配置全部可以通过命令行参数、`OVERMIND_*` 环境变量或 `.overmind.env` 设置。
常见组合：

```dotenv
# .overmind.env
OVERMIND_PROCFILE=Procfile.dev
OVERMIND_SKIP_ENV=1
# 可选：让崩溃的 js watcher 自动重启（注意没有退避）
# OVERMIND_AUTO_RESTART=js
# 可选：允许一次性任务先退出
# OVERMIND_CAN_DIE=assets
```

注意 Overmind 没有 Foreman 的 `.foreman` YAML；`.overmind.env` 就是它的项目级持久化配置。
另外 `overmind run` 只是用已经加载的 Overmind 环境执行命令，不会套用 Procfile 的 `PORT`/`PS`
（`overmind/cmd_run.go:14-49`）；`foreman run` 则是加载 Foreman 的 `.env` 后执行一次性命令，
但两者都不会自动启动/停止 Procfile 里的进程。

<details markdown="1">
<summary>English</summary>

Foreman loads `.env` from the app root by default and accepts comma-separated files via `--env` (`foreman/lib/foreman/cli.rb:153-161`). Its parser only recognizes line-leading `KEY=VALUE`, simple quotes, and limited escaping; no `export`, interpolation, inline comments, or multiline values (`foreman/lib/foreman/env.rb:7-20`). Values are injected into all children and override the parent environment. That is why Rails installers pass `--env /dev/null`: keep Foreman from reading `.env`, let dotenv-rails own it, and stop `.env`'s `PORT` from overriding `bin/dev`'s `PORT=3000`. `.foreman` YAML can set Foreman defaults (`port`, `formation`, `timeout`, ...) (`foreman/lib/foreman/cli.rb:125-139`), but it does not configure Puma or Vite.

Overmind loads env files before command parsing (`overmind/main.go:175-177`, `overmind/main.go:206-223`), in this order: `~/.overmind.env`, `./.overmind.env`, `./.env` (unless `OVERMIND_SKIP_ENV` is set), then comma-separated `$OVERMIND_ENV`. Each file is loaded with `godotenv.Overload` (`overmind/main.go:225-232`), so later files **override earlier files and the existing shell environment**. Local tests confirmed support for `export`, `${FOO}` interpolation, quotes, and inline comments. Like Foreman, it can conflict with `dotenv-rails`: with `.env` containing `PORT=3111`, `PORT=3000 overmind start -f Procfile.dev` produced `web=3111`, `js=3211`; `OVERMIND_SKIP_ENV=1` restored `web=3000`, `js=3100`. Pick one `.env` loader, and remember `OVERMIND_SKIP_ENV` is checked by existence, not truthiness.

All Overmind options are available via flags, `OVERMIND_*` env vars, or `.overmind.env`; there is no YAML config. `overmind run` executes a command with the loaded env but does not add Procfile `PORT`/`PS` (`overmind/cmd_run.go:14-49`); `foreman run` similarly runs a one-off command with Foreman's env. Neither starts or stops Procfile processes.

</details>

## 七、安装、运维命令与生态位

### 7.1 安装与版本固定

- **Foreman**：官方只建议 `gem install foreman`，并明确提醒 Ruby 项目不要把它写进 `Gemfile`
  （`foreman/README.md:7-11`）；Rails 前端安装器也会在 `bin/dev` 运行时检查/执行 `gem install foreman`
  （`jsbundling/lib/install/dev:3-6`）。好处是不污染应用依赖树；代价是版本不受 `Gemfile.lock` 约束，
  离线环境/精简容器镜像必须预装固定版本。
- **Overmind**：
  - Homebrew（macOS）、下载 release 二进制、`go install github.com/DarthSim/overmind/v2@latest`
    或 `gem install overmind`（`overmind/README.md:71-101`）；
  - Ruby gem 的 README 建议放进 `Gemfile` 的 `:development` 组并 `bundle binstubs overmind`，
    这样团队版本一致（`overmind/packaging/rubygems/README.md:29-55`）；
  - 仍然需要 tmux（gem 包装器可检查并使用预编译的 tmux/overmind 二进制，
    `overmind/packaging/rubygems/lib/overmind/cli.rb:10-31`；BSD 用户需自行安装 tmux，
    `overmind/packaging/rubygems/README.md:12-14`）；
  - 只支持 Linux/*BSD/macOS（`overmind/README.md:57`），Windows 上需要 WSL/容器。

### 7.2 控制面：export vs socket/daemon

Foreman 的额外能力主要在 `export`：把 Procfile 翻译成 systemd、supervisord、upstart、launchd、
runit、bluepill、daemon 等配置模板（`foreman/lib/foreman/export.rb:28-36`）。
它只生成文件，不安装、不 reload、不创建用户；在容器/Kamal/systemd 的时代更适合作为迁移脚手架。

Overmind 的额外能力在运行时控制面：

- `overmind status` 查看各进程 PID 和 `running`/`dead`；
- `overmind restart` / `stop` / `kill` 通过 `.overmind.sock` 操作单进程或通配符；
- `overmind start -D` 守护进程化，`overmind echo` 附着查看合并日志，`overmind quit` 优雅退出
  （`overmind/README.md:363-382`）；
- socket 默认是 Unix domain socket，也可通过 `-S tcp` + `-s host:port` 暴露给远程机器
  （`overmind/README.md:384-414`；远程访问要注意鉴权/网络边界）。
- 没有 `export` 等价物，也没有内置日志轮转/持久化；daemon 模式只是开发便利，不是生产监督器。

### 7.3 常用命令对照

```sh
# Foreman（Rails 默认 bin/dev 常见形态）
foreman check -f Procfile.dev
foreman start -f Procfile.dev
foreman start -f Procfile.dev web
foreman start -f Procfile.dev -p 4000 -m web=2
foreman run -f Procfile.dev bin/rails db:migrate
foreman export systemd out -a myapp -p 5000

# Overmind（配合 bin/overmind 时把 overmind 换成 bin/overmind）
overmind start -f Procfile.dev
overmind start -f Procfile.dev -l web
overmind start -f Procfile.dev -p 4000 -m web=2
overmind restart web
overmind stop js
overmind status
overmind connect web
overmind run bin/rails db:migrate
overmind start -f Procfile.dev -D   # 后台；另开终端 overmind echo / quit
```

<details markdown="1">
<summary>English</summary>

Foreman's README tells Ruby users to `gem install foreman` globally and **not** add it to the Gemfile (`foreman/README.md:7-11`); the Rails frontend `bin/dev` also checks/installs it at runtime (`jsbundling/lib/install/dev:3-6`). That keeps it out of the app dependency tree but leaves its version unpinned by Bundler; offline/container environments must preinstall a fixed version.

Overmind is available via Homebrew, release binary, `go install`, or the Ruby gem (`overmind/README.md:71-101`). The gem README recommends the `:development` Gemfile group and binstubs for team version alignment (`overmind/packaging/rubygems/README.md:29-55`). It still needs tmux (the gem wrapper checks and can use bundled prebuilt binaries, `overmind/packaging/rubygems/lib/overmind/cli.rb:10-31`; BSD users install tmux explicitly, `overmind/packaging/rubygems/README.md:12-14`), and supports Linux/*BSD/macOS only (`overmind/README.md:57`).

Foreman's extra capability is `export`: generate systemd, supervisord, upstart, launchd, runit, bluepill, daemon, and inittab templates (`foreman/lib/foreman/export.rb:28-36`). It only writes files; it does not install, reload, or create users. Overmind's extra capability is runtime control: `status`; `restart`/`stop`/`kill` over `.overmind.sock`; daemon mode `-D` with `echo`/`quit` (`overmind/README.md:363-382`); and optional TCP control via `-S tcp` (`overmind/README.md:384-414`). It has no `export` equivalent and no log rotation/persistence; daemon mode is a dev convenience, not production supervision. Both tools are dev runners, not production-ready init systems.

</details>

## 八、怎么选：一张表说清

| 场景 | 建议 |
| --- | --- |
| 纯 Rails + importmap，没有 watcher | 两者都不需要，`bin/rails server` 足够 |
| Rails + 1~2 个 JS/CSS watcher，想沿用默认 `bin/dev` | **Foreman** 最省事；在开发镜像里预装固定版本，注意 `--env /dev/null` |
| 需要断点调试/REPL/密码输入，或经常 `connect` 到 web 进程 | **Overmind**：真实 TTY + `overmind connect web` |
| 想只重启 `web`/`js`、临时停掉某个进程、看进程状态 | **Overmind**：`restart`/`stop`/`status` |
| 允许 watcher 先退出，或希望 crash 后自动重启 | **Overmind**：`-c`/`-r`，但要接受没有退避的崩溃循环风险 |
| CI / 精简容器 / 不想依赖 tmux | **Foreman**（或 Forego/Hivemind 等更轻的 Procfile 实现）；确保不要运行时联网装 gem |
| 需要生成 systemd/supervisord 初稿 | **Foreman** `export`；生产仍应交给 systemd/Kamal/Compose/Kubernetes |
| 依赖脚本读取进程退出码 | 两者都要谨慎：Foreman 传第一个退出码，Overmind 本地实测可能返回 0，别只看 `$?` |

我的默认建议：

1. **新项目/小项目**：保留 Rails 前端安装器生成的 Foreman 版 `bin/dev`，把 Foreman 版本固定在开发镜像里；
   如果项目使用 `dotenv-rails`，确认 `bin/dev` 带了 `--env /dev/null`（`tailwindcss-rails` 生成的脚本没有，
   需要自己补或把 `.env` 交给 Foreman）。
2. **调试/多进程痛点明显时**再换 Overmind：把 `overmind` 放进 `Gemfile` 的 `:development` 组并生成 binstub，
   `bin/dev` 里映射位置参数为 `-l`，用 `OVERMIND_SKIP_ENV=1` 避免双重加载 `.env`，把 `.overmind.sock` 加进 `.gitignore`。
3. **不要用 Overmind 的 `-D` 或 auto-restart 代替生产监督器**：它没有健康检查、退避、资源限制和日志轮转；
   生产进程管理交给 systemd、容器编排或 Kamal，Foreman 的 `export` 只当迁移辅助。

一句话总结：**Foreman 是 Procfile 约定最经典、最省依赖的本地实现；Overmind 是在 tmux 之上补齐 TTY、交互和单进程控制的开发增强版。
先在 Foreman 上确认自己真的需要这些增强，再迁移到 Overmind，能少踩很多「端口、参数、信号、环境变量」的坑。**

<details markdown="1">
<summary>English</summary>

Choose by workflow, not by "newer tool wins": for simple Rails apps or teams using the default `bin/dev`, Foreman is the least intrusive option (preinstall a fixed version and keep `--env /dev/null` where appropriate). Switch to Overmind when real TTYs, attaching to a process, restarting/stopping one process, or allowing/restarting crashed watchers matters. Pin Overmind in the `:development` Gemfile group with a binstub, map positional `bin/dev web` to `-l web`, skip `.env` with `OVERMIND_SKIP_ENV=1` when dotenv-rails owns it, and ignore `.overmind.sock`. Do not treat either tool—including Overmind daemon mode and auto-restart—as a production supervisor; use systemd, containers/Kamal, or another real orchestrator, and treat Foreman's `export` as migration scaffolding. In short: Foreman is the classic, dependency-light Procfile runner; Overmind adds tmux-backed TTY, interactivity, and per-process control for development. Confirm you need those features before migrating, and watch the port, argument, signal, and env-loading differences.

</details>

## 参考

- [Foreman GitHub](https://github.com/ddollar/foreman)（[v0.90.0](https://github.com/ddollar/foreman/tree/v0.90.0)）· [Foreman README](https://github.com/ddollar/foreman/blob/v0.90.0/README.md)
- [Overmind GitHub](https://github.com/DarthSim/overmind)（[v2.5.1](https://github.com/DarthSim/overmind/tree/v2.5.1)）· [Overmind README](https://github.com/DarthSim/overmind/blob/v2.5.1/README.md) · [Overmind Ruby wrapper](https://github.com/DarthSim/overmind/blob/v2.5.1/packaging/rubygems/README.md)
- [Introducing Overmind and Hivemind — Evil Martians](https://evilmartians.com/chronicles/introducing-overmind-and-hivemind)
- [The Procfile — Heroku Dev Center](https://devcenter.heroku.com/articles/procfile)
- [Rails 开发环境与数据库授权](/posts/rails-development-environment-and-database-roles/)
- [Foreman 详解：Procfile 进程管理器](/posts/foreman-procfile-process-manager/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`DarthSim/overmind@v2.5.1`](https://github.com/DarthSim/overmind/tree/v2.5.1) · [`ddollar/foreman@v0.90.0`](https://github.com/ddollar/foreman/tree/v0.90.0) · [`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3) · [`rails/jsbundling-rails@v1.3.1`](https://github.com/rails/jsbundling-rails/tree/v1.3.1)（Overmind 2.5.1 / Foreman 0.90.0）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 仓库 | 文件 | 引用位置 | 源码 |
| --- | --- | --- | --- |
| DarthSim/overmind | `README.md` | L16-L20、L40-L51、L51、L55-L99、L57、L71-L101、L255-L262、L363-L382、L384-L414、L431-L437、L447-L451 | [查看](https://github.com/DarthSim/overmind/blob/v2.5.1/README.md#L16-L20) |
| rails/rails | `railties/lib/rails/generators/rails/app/templates/bin/dev.tt` | L1 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/generators/rails/app/templates/bin/dev.tt#L1) |
| rails/jsbundling-rails | `lib/install/dev` | L3-L6、L3-L11 | [查看](https://github.com/rails/jsbundling-rails/blob/v1.3.1/lib/install/dev#L3-L6) |
| DarthSim/overmind | `packaging/rubygems/README.md` | L12-L14、L29-L55 | [查看](https://github.com/DarthSim/overmind/blob/v2.5.1/packaging/rubygems/README.md#L12-L14) |
| DarthSim/overmind | `main.go` | L17-L33、L46-L65、L50-L60、L175-L177、L206-L223、L212-L215、L225-L232 | [查看](https://github.com/DarthSim/overmind/blob/v2.5.1/main.go#L17-L33) |
| DarthSim/overmind | `start/command.go` | L69-L101、L166-L181、L196-L225、L211-L225、L237-L248 | [查看](https://github.com/DarthSim/overmind/blob/v2.5.1/start/command.go#L69-L101) |
| DarthSim/overmind | `packaging/rubygems/lib/overmind/cli.rb` | L10-L31 | [查看](https://github.com/DarthSim/overmind/blob/v2.5.1/packaging/rubygems/lib/overmind/cli.rb#L10-L31) |
| DarthSim/overmind | `start/command_center.go` | L36-L42、L103-L133、L145-L166、L157-L159、L172-L199 | [查看](https://github.com/DarthSim/overmind/blob/v2.5.1/start/command_center.go#L36-L42) |
| ddollar/foreman | `lib/foreman/engine.rb` | L54-L63、L99-L138、L189-L205、L271-L285、L362-L379、L406-L419、L422-L492 | [查看](https://github.com/ddollar/foreman/blob/v0.90.0/lib/foreman/engine.rb#L54-L63) |
| ddollar/foreman | `lib/foreman/process.rb` | L30-L37、L48-L55 | [查看](https://github.com/ddollar/foreman/blob/v0.90.0/lib/foreman/process.rb#L30-L37) |
| ddollar/foreman | `lib/foreman/engine/cli.rb` | L56-L67 | [查看](https://github.com/ddollar/foreman/blob/v0.90.0/lib/foreman/engine/cli.rb#L56-L67) |
| DarthSim/overmind | `start/tmux.go` | L69-L116、L125-L151、L182-L191、L197-L201、L203-L220 | [查看](https://github.com/DarthSim/overmind/blob/v2.5.1/start/tmux.go#L69-L116) |
| DarthSim/overmind | `start/multi_output.go` | L101-L132 | [查看](https://github.com/DarthSim/overmind/blob/v2.5.1/start/multi_output.go#L101-L132) |
| DarthSim/overmind | `cmd_connect.go` | L26-L44、L44-L55 | [查看](https://github.com/DarthSim/overmind/blob/v2.5.1/cmd_connect.go#L26-L44) |
| ddollar/foreman | `lib/foreman/cli.rb` | L20-L27、L125-L139、L153-L161 | [查看](https://github.com/ddollar/foreman/blob/v0.90.0/lib/foreman/cli.rb#L20-L27) |
| DarthSim/overmind | `start/process.go` | L12、L70-L101、L137-L140、L153-L159、L171-L196、L187-L190、L198-L212 | [查看](https://github.com/DarthSim/overmind/blob/v2.5.1/start/process.go#L12) |
| DarthSim/overmind | `utils/utils.go` | L66-L76 | [查看](https://github.com/DarthSim/overmind/blob/v2.5.1/utils/utils.go#L66-L76) |
| DarthSim/overmind | `start/procfile.go` | L24-L81、L50-L53 | [查看](https://github.com/DarthSim/overmind/blob/v2.5.1/start/procfile.go#L24-L81) |
| DarthSim/overmind | `start/handler.go` | L106-L139、L141-L165 | [查看](https://github.com/DarthSim/overmind/blob/v2.5.1/start/handler.go#L106-L139) |
| ddollar/foreman | `lib/foreman/env.rb` | L7-L20 | [查看](https://github.com/ddollar/foreman/blob/v0.90.0/lib/foreman/env.rb#L7-L20) |
| DarthSim/overmind | `cmd_run.go` | L14-L49 | [查看](https://github.com/DarthSim/overmind/blob/v2.5.1/cmd_run.go#L14-L49) |
| ddollar/foreman | `README.md` | L7-L11 | [查看](https://github.com/ddollar/foreman/blob/v0.90.0/README.md#L7-L11) |
| ddollar/foreman | `lib/foreman/export.rb` | L28-L36 | [查看](https://github.com/ddollar/foreman/blob/v0.90.0/lib/foreman/export.rb#L28-L36) |

<!-- source-index:end -->
