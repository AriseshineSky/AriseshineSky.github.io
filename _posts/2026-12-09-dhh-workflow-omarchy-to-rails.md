---
title: "DHH 的工作流：从 Omarchy 到 Rails 8，以及哪些值得你抄"
date: 2026-12-09 23:30:00 +0800
categories: [rails-talks, deployment]
tags: [dhh, omarchy, rails, kamal, thruster, solid-queue, sqlite, tmux, neovim, agents]
description: >-
  把 DHH 2024–2026 的公开材料（Omarchy 手册、Rails 8 发布文、Rails World 逐字稿）串成一条链：
  发行版 → 终端/编辑器 → Rails 栈 → Kamal 部署 → AI agent。逐个讲清 shell 工具、Starship、
  Thruster、Solid 三件套、SQLite 默认值的来由与 agent evals，最后给出针对本机的改造清单。
---

> 素材：[Omarchy 手册](https://omarchy.org/manual/)与 [Doctrine](https://omarchy.org/doctrine/)（访问 2026-12-09）、DHH 的 HEY World 文章（2024-05、2025-03、2025-07）、[Rails 8.0: No PaaS Required](https://rubyonrails.org/2024/11/7/rails-8-no-paas-required)（2024-11-07）、Rails World 2026 开场 keynote 逐字稿（本仓库 `talks/2026/vDjW_dRyKXY.md`）。本机实测：`solid_queue 1.2.1` / `solid_cache 1.0.7` / `solid_cable 3.0.11` / `thruster 0.1.15` / `kamal 2.11.0`。
> 专栏导航：[Rails World 精读](/learning/rails-talks/)。

DHH 的工作流不是"一套配置"，而是一个**自己拥有每一层**的闭环：自研发行版（Omarchy）→ 终端与编辑器（Foot + tmux + Neovim/Plain）→ 框架全家桶（Rails 8 + SQLite + Solid）→ 从笔记本部署（Kamal 2 + Thruster）→ 2026 年再叠一层 agent。这篇先讲清每一层"为什么这样选"，再逐项对照本机给出该改、该抄、不该抄的地方。

## TL;DR

- 链条是五层：**Omarchy（Arch + Hyprland）→ Foot + tmux → Neovim/Plain → Rails 8（SQLite + Solid 三件套）→ Kamal 2 + Thruster**，2026 年再加 agents。
- Omarchy 的硬指标：冷启动约 **1.3 GB 内存**（2025-08 实测），安装时间从 2025 年 demo 的 **3 分 33 秒**降到 2026 年的 **35 秒**。
- `rails new` 默认 SQLite **不是 Rails 8 的新决定**（生成器一直如此），Rails 8 做的是把它**变成可上生产**：WAL + IMMEDIATE + Solid 三件套。
- Solid 三件套 = 用数据库替掉 Redis：Queue（`FOR UPDATE SKIP LOCKED` + 进程心跳 + 信号量）、Cache（按 `max_age`/`max_size` 裁剪的磁盘缓存）、Cable（默认 0.1 s 轮询、消息保留 1 天）。
- Thruster 只做四件事：HTTP/2、Let's Encrypt TLS、公共资源缓存、`X-Sendfile` + 压缩；它顺手把 Puma 包起来，所以容器里只要一个 `CMD`。
- agent evals = 拿真实 feature card 在参考应用上跑 agent，量"完成率"；v1 被刷到 95% 后就加难度。

<details markdown="1">
<summary>English</summary>

- Five layers: Omarchy (Arch + Hyprland) → Foot + tmux → Neovim/Plain → Rails 8 (SQLite + Solid) → Kamal 2 + Thruster, with agents on top in 2026.
- Omarchy numbers: ~1.3 GB RAM after boot (measured 2025-08); install time dropped from 3:33 in the 2025 demo to 35 s in 2026.
- SQLite being the `rails new` default is not new — it was always the generated app's database. What Rails 8 did was make it production-viable (WAL, IMMEDIATE, Solid adapters).
- The Solid trio replaces Redis with the database: Queue (`FOR UPDATE SKIP LOCKED`, heartbeat, semaphores), Cache (disk cache trimmed by `max_age`/`max_size`), Cable (0.1 s polling, 1 day retention).
- Thruster does four things: HTTP/2, Let's Encrypt TLS, public asset caching, `X-Sendfile` + compression — and wraps Puma so a container needs one `CMD`.
- Agent evals: run agents against real feature cards on reference apps, measure completion; v1 saturated at 95% so they made it harder.

</details>

## 一、时间线：为什么会有 Omarchy

| 时间 | 事件 |
| --- | --- |
| 2024-05-24 | 37signals 把 Linux 设为开发/运维默认（Mac 只留给 iOS），采购 Framework |
| 2025-03-29 | 《The Year on Linux》：Linux + Neovim + Framework 满一年 |
| 2025-06-26 | Omarchy 对外发布（Arch + Hyprland，预配置） |
| 2025-09 | Rails World 2025：Rails 8.1 beta，并现场用一台新 Framework 装 Omarchy 再跑起 Rails 应用，全程 6 分钟 |
| 2026-10 | Rails World 2026：37signals "pencils down"，手写代码成为异常状态 |
| 2026-11-04 / 12-02 | Omarchy 4.5 "Quattro RS"（740+ PR）→ 4.6（本地模型、agents 面板） |

这条线不是"折腾桌面"，而是把 **PaaS → 自建、Redis → 数据库、macOS → 自维护发行版、手写代码 → agents** 四个"依赖回收"动作做完。

<details markdown="1">
<summary>English</summary>

The timeline reads as four dependency reclamations: PaaS → self-hosted, Redis → database, macOS → a distro he owns, handwritten code → agents. Omarchy is not desktop fiddling; it is the same "own the layer" move applied to the operating system.

</details>

## 二、Omarchy 的默认栈（以及他的取舍）

| 层 | 默认 | 取舍 |
| --- | --- | --- |
| 系统 | Arch + Hyprland（Wayland），配置用 Lua（`~/.config/hypr/*.lua`） | 滚动更新 + 键盘驱动；代价是升级偶发要修 |
| 终端 | **Foot**（无 tab/split） | 轻、快；把 tab/split 交给 tmux |
| 多路复用 | **tmux**（`Super+Alt+Return` 进 `Work` session，前缀 `Ctrl+Space`） | 会话在 SSH 断开后还活着 |
| Shell | **bash** | 换 zsh/fish 要自己动手 |
| 提示符 | **Starship**，配置极简 | "不需要知道用户是谁，因为总是我" |
| 编辑器 | **Plain**（4.6 起新装默认）/ **Neovim**（`omarchy-nvim`，基于 LazyVim） | Plain 只改配置文件：原子保存、保持 BOM/换行、跟符号链接 |
| AI | **agents 面板**（`Super+Ctrl+X`） | Claude Code / Codex / OpenCode 等一键装，4.6 起可跑本地模型 |
| 布局函数 | `tdl` = tmux dev layout（编辑器 + agent + 终端） | 把"工作流"写成命令 |

`tdl` 那个函数是整套东西里最值得抄的一处：它把"打开三个 pane、各跑什么"固化成一个命令（`tdl c` 用 opencode，`tdl cx` 用 Claude Code）。

<details markdown="1">
<summary>English</summary>

The interesting part is not the package list but the encoding of habits: `tdl` turns "open editor + agent + terminal in a known layout" into a shell function. Everything else in Omarchy follows the same idea — pick a default, make it beautiful, let the user override.

</details>

## 三、shell 工具逐个讲

Omarchy 换掉的是"默认工具"，不是"再加一堆插件"：

| 工具 | 替掉 | 常用 | 迁移成本 |
| --- | --- | --- | --- |
| **fzf** | `Ctrl+R` 历史、`find` | `ff`（fuzzy find 文件）· `Ctrl+R`（历史）· `**<Tab>` 补全 | 极低；接进 zsh 后立刻有感 |
| **zoxide** | `cd` | `z proj`（跳到常去的目录）· `zi`（交互选） | 极低；`eval "$(zoxide init zsh)"` |
| **ripgrep** | `grep -r` | `rg TODO` · `rg -t ruby 'def '` · `rg -l` | 低；注意会跳过 `.gitignore` 里的文件 |
| **eza** | `ls` | `ls -l --icons --git` · `ll` · `tree` 替代 | 低；但脚本里别用别名 |
| **fd** | `find` | `fd -e rb` · `fd -x rm {}` | 低；语法比 find 短很多 |
| **bat** | `cat` | `bat file.rb`（带行号与语法） · `bat -pp`（纯文本） | 低；别把 `cat` 全局别名给 bat，会破坏管道 |
| **tldr** | `man` | `tldr tar`（看例子） | 零成本 |

**接进 zsh（zimfw）的最小改动**：

```zsh
# ~/.zshrc 末尾
eval "$(zoxide init zsh)"
source <(fzf --zsh)          # fzf 0.48+ 自带 shell 集成（Ctrl+R / Ctrl+T / M-C）
alias ls='eza --icons --group-directories-first'
alias ll='eza -l --icons --git'
alias tree='eza --tree --level=2'
```

两个坑：`fzf --zsh` 会接管 `Ctrl+R`，如果你还装了 `history-substring-search`（zimfw 默认有），两者会抢键 —— 二选一，或者把 fzf 绑到 `Ctrl+X Ctrl+R`。`bat` 千万别 `alias cat=bat`，管道里会多出颜色控制字符。

<details markdown="1">
<summary>English</summary>

These replace defaults rather than adding layers: fzf for history and file finding, zoxide for `cd`, ripgrep for grep, eza for ls, fd for find, bat for cat (never aliased globally — it breaks pipes), tldr for man. The zsh snippet is four lines; the two traps are fzf stealing `Ctrl+R` from history-substring-search, and aliasing `cat` to bat.

</details>

## 四、Starship：他的极简，和你的"够用"

DHH 的配置观点很直接：**提示符只需要告诉你"在哪、干不干净"**。他不需要用户名（只有自己）、不需要时间（顶栏有）。

```toml
# ~/.config/starship.toml —— 贴近 Omarchy 的极简版
format = "$directory$git_branch$git_status$ruby$character"
[directory]
truncation_length = 3
[git_status]
disabled = false
[cmd_duration]
min_time = 2000          # 只有超过 2s 才显示，否则每次回车都闪一下
```

三条建议：① `git_status` 在大仓里会拖慢提示符（每次要扫 index），大仓可以把 `git_status.disabled = true`；② `cmd_duration.min_time` 调到 2000 ms，否则短命令的提示符会"抖"；③ 不要装一屏模块（k8s/docker/aws 全开），提示符是仪表盘不是广告牌。

<details markdown="1">
<summary>English</summary>

The prompt should answer "where am I and is it dirty", nothing more. Keep `format` short, raise `cmd_duration.min_time` to 2 s so quick commands don't flicker, and disable `git_status` in big repositories — each prompt otherwise re-scans the index.

</details>

## 五、tmux 与 Neovim：哪些值得抄

DHH/Omarchy 的 tmux 配置只有 **104 行、零插件**（`config/tmux/tmux.conf`）；本机那份是 374 行，带 fzf pane 选择、MRU、未读标记、缓存渲染的状态栏和一套 Colemak copy-mode 绑定。所以这里不是"换配置"，而是**挑几个模式**：

| Omarchy 的做法 | 本机现状 | 建议 |
| --- | --- | --- |
| `set -g set-clipboard on` | **缺** | 补上：copy-mode 里 `y` 才能经 OSC 52 进系统剪贴板（SSH 场景必需） |
| `bind C-Space send-prefix` + `prefix2 C-b` | `unbind C-b`、无 `send-prefix` | 保留 `C-b` 作第二前缀，加 `bind C-s send-prefix` 以便嵌套 tmux |
| `bind -n M-Enter` / `M-S-Enter` 分屏 | 只有 `prefix + u/e/n/i` | 加两个无前缀分屏（`M-Enter` 上下、`M-S-Enter` 左右），日常最省事 |
| `setw -g aggressive-resize on` | **缺** | 多客户端（笔记本 + 外接屏）时按最小客户端开窗，避免 pane 被挤扁 |
| `automatic-rename-format '#{b:pane_current_path}'` | 只有 `automatic-rename on` | 指定格式，窗口名是目录名而不是命令名 |
| 状态栏条件位 `?pane_in_mode` / `?client_prefix` / `?window_zoomed_flag` | 缓存式状态栏，无这三项 | 把三个标记挂进右侧缓存变量即可，零成本 |
| `tdl` / `tdlm` / `tsl` 三个 shell 函数 | 无 | **最值得抄的一条**，见下 |

`tdl` 是"把布局固化成命令"：编辑器在左、agent 在右（30%）、终端在下（15%），一次 `tdl pi` 就位（`pi` 可以换成 `codex`、`opencode`）。移植到本机（放进 `~/.config/zsh/functions/` 或 `~/.zshrc`）：

```zsh
# tdl <agent> [second_agent] —— 编辑器 + agent + 终端
tdl() {
  [[ -z $1 ]] && { echo "Usage: tdl <pi|codex|opencode> [second]"; return 1; }
  [[ -z $TMUX ]] && { echo "start tmux first"; return 1; }
  local dir="$PWD" editor_pane="$TMUX_PANE" ai_pane ai2_pane
  tmux rename-window -t "$editor_pane" "$(basename "$dir")"
  tmux split-window -v -p 15 -t "$editor_pane" -c "$dir"          # 底部 15%：终端
  ai_pane=$(tmux split-window -h -p 30 -t "$editor_pane" -c "$dir" -P -F '#{pane_id}')
  if [[ -n $2 ]]; then
    ai2_pane=$(tmux split-window -v -t "$ai_pane" -c "$dir" -P -F '#{pane_id}')
    tmux send-keys -t "$ai2_pane" "$2" C-m
  fi
  tmux send-keys -t "$ai_pane" "$1" C-m
  tmux send-keys -t "$editor_pane" "${EDITOR:-nvim} ." C-m
  tmux select-pane -t "$editor_pane"
}

# tdlm <agent> [second] —— 当前目录下每个子目录一个 tdl 窗口
tdlm() {
  [[ -z $1 ]] && { echo "Usage: tdlm <agent> [second]"; return 1; }
  local base="$PWD" first=true
  tmux rename-session "$(basename "$base" | tr '.:' '--')"
  for d in "$base"/*/; do
    [[ -d $d ]] || continue
    local dir="${d%/}"
    if $first; then
      tmux send-keys -t "$TMUX_PANE" "cd '$dir' && tdl $1 $2" C-m
      first=false
    else
      local pane
      pane=$(tmux new-window -c "$dir" -P -F '#{pane_id}')
      tmux send-keys -t "$pane" "tdl $1 $2" C-m
    fi
  done
}

# tsl <n> <cmd> —— n 个 pane 跑同一条命令（并行 agent / 对比模型）
tsl() {
  [[ -z $1 || -z $2 ]] && { echo "Usage: tsl <n> <cmd>"; return 1; }
  local dir="$PWD" panes=("$TMUX_PANE")
  tmux rename-window -t "$TMUX_PANE" "$(basename "$dir")"
  while (( ${#panes[@]} < $1 )); do
    panes+=("$(tmux split-window -h -t "${panes[-1]}" -c "$dir" -P -F '#{pane_id}')")
    tmux select-layout -t "${panes[0]}" tiled
  done
  for p in "${panes[@]}"; do tmux send-keys -t "$p" "$2" C-m; done
  tmux select-pane -t "${panes[0]}"
}
```

三个细节值得注意：用 `$TMUX_PANE` 而不是"当前活跃 pane"（否则在 hook 或后台操作时会分错）；`-p 15` / `-p 30` 是百分比而不是行数（换屏幕不变形）；`send-keys ... C-m` 而不是 `Enter`（前者在脚本里稳定）。

**Neovim 这边**：不换 LazyVim，只抄两条——一个前缀统一"找文件/找符号/grep"（你现在 blink/noice/aerial/lazygit 各有一套），以及把 `nvim --startuptime /tmp/st.log +q` 当习惯。用 Plain 改配置、Neovim 写代码这个分工也可以照抄：小改动不必进主编辑器。

<details markdown="1">
<summary>English</summary>

Omarchy's tmux config is 104 lines with no plugins; this machine's is 374 with fzf pane picking, MRU, unread badges, a cached status bar and a Colemak copy-mode layer. So borrow patterns, not the file: `set-clipboard on` (missing here), a second prefix plus `send-prefix` for nested tmux, `M-Enter`/`M-S-Enter` prefix-free splits, `aggressive-resize`, `automatic-rename-format '#{b:pane_current_path}'`, and the three conditional status flags.

The real prize is `tdl` / `tdlm` / `tsl`: encode "editor left 70%, agent right 30%, terminal bottom 15%" as a shell function (the snippet above is the port, with pi as the default agent). Use `$TMUX_PANE` rather than the active pane, percentages rather than fixed sizes, and `C-m` rather than `Enter` when scripting.

Don't switch prefixes (C-s matches the zellij config), don't drop the Colemak copy-mode bindings, and don't copy Omarchy's contradictory `escape-time` (it sets 0 then 10 — last wins). On the editor side, keep your 63 plugins; copy the keymap discipline and the `--startuptime` habit.

</details>

## 五·五、tmux 配置的补齐清单（可直接粘）

```tmux
# ── 从 Omarchy 抄的四行（本机缺） ─────────────────────────────
set -g set-clipboard on            # copy-mode 的 y 走 OSC 52，SSH 下也能进系统剪贴板
set -g aggressive-resize on        # 多客户端时按最小客户端开窗，pane 不被挤扁
setw -g automatic-rename-format '#{b:pane_current_path}'
bind C-s send-prefix               # 嵌套 tmux（ssh 进远端）时用 C-s 再按 C-s

# ── 两个无前缀分屏（和 prefix + u/e/n/i 并存） ────────────────
bind -n M-Enter   split-window -v -c "#{pane_current_path}"
bind -n M-S-Enter split-window -h -c "#{pane_current_path}"

# ── 第二前缀：保留 C-b（你原来 unbind 了） ──────────────────
set -g prefix2 C-b

# ── 状态栏三个条件位（挂进你现有的缓存变量） ─────────────────
# 在生成 @right_status 的脚本里拼上：
#   #{?pane_in_mode,COPY ,}#{?client_prefix,PREFIX ,}#{?window_zoomed_flag,ZOOM ,}
```

有两点要小心：`bind C-s send-prefix` 与"前缀键 C-s"同时存在时，按一次 C-s 再按 C-s 就会把 C-s 发给内层程序（这正是嵌套 tmux 想要的）；而 `M-Enter` / `M-S-Enter` 在你现有 `M-*` 键位表里是空的，不会冲突。

<details markdown="1">
<summary>English</summary>

The paste-ready block adds the four missing settings (`set-clipboard`, `aggressive-resize`, `automatic-rename-format`, `send-prefix`), two prefix-free splits, `prefix2 C-b`, and the three status conditionals for the existing cached right-hand variable. `C-s` twice now passes the prefix to a nested tmux; `M-Enter` and `M-S-Enter` are free in the current `M-*` keymap.

</details>

## 六、`rails new` 为什么默认 SQLite（而不是 PG）

先纠正一个常见误解：**SQLite 一直是 `rails new` 生成应用的默认数据库**（本地开发库），不是 Rails 8 才改的。Rails 8 做的是让它能上生产：

1. **适配器默认值**：WAL 日志模式 + `IMMEDIATE` 事务 + 合理的 `busy_timeout`，把"单写多读"的模型调顺；
2. **Solid 三件套**：Queue/Cache/Cable 都进同一个（或同一台机器上的）SQLite，于是"起一个 Rails 就需要 Redis + Sidekiq + Memcached"这件事消失了；
3. **一个文件即数据库**：备份 = 复制/`.backup`，迁移 = 拷文件，本地和线上同一套。

什么时候**必须**换 PostgreSQL：多容器同时写同一库（SQLite 只有一个写者）、需要 `LISTEN/NOTIFY`/扩展（pgvector 等）、复杂 SQL/窗口函数重度使用、单表上亿行、需要在线 DDL 与细粒度锁。判据很简单：**写并发 > 1 台机器，或者数据量让 VACUUM/备份窗口不可接受，就上 PG**。

<details markdown="1">
<summary>English</summary>

SQLite was always the generator's default database; Rails 8 made it production-worthy: WAL + `IMMEDIATE` transactions + `busy_timeout`, and the Solid trio so no external Redis/Sidekiq is needed. Move to PostgreSQL when more than one host must write, when you need extensions (`LISTEN/NOTIFY`, pgvector), heavy analytical SQL, very large tables, or online DDL.

</details>

## 七、Solid 三件套怎么工作

三件套的共同前提：**NVMe 够快，磁盘可以当 RAM 用**。它们各自是一张（或几张）表 + 一套轮询/裁剪逻辑。

### 7.1 Solid Queue

表：`solid_queue_jobs`（job 本体）、`ready_executions`、`claimed_executions`、`scheduled_executions`、`failed_executions`、`blocked_executions`、`recurring_executions`、`semaphores`、`processes`、`pauses`。

执行链路：

```text
enqueue → jobs + ready_executions
dispatcher（默认每 1 s 一批 500 条）→ 把 ready 变成 claimed
worker（默认 3 线程，polling 0.1 s）→ 取 claimed 执行 → 完成删 claimed
失败 → failed_executions；重试过期 → 回 ready
并发控制 → semaphores（concurrency_key）
多进程协调 → processes 表 + 心跳（last_heartbeat_at）
```

两个关键细节：`FOR UPDATE SKIP LOCKED` 只在支持它的数据库上启用（`SolidQueue.use_skip_locked`，PG/MySQL；SQLite 没有这个语法，本来也就单写者）；进程挂了之后，靠 `processes.last_heartbeat_at` 超时把它的 claimed 任务放回。

运行形态：`bin/jobs` 起独立 supervisor，或者在 Puma 里 `plugin :solid_queue`（配合 `SOLID_QUEUE_IN_PUMA=true`）。

### 7.2 Solid Cache

表：`solid_cache_entries`（key / value / byte_size / created_at）。写入是 upsert，读是主键查；裁剪由 `max_age`（默认 **2 周**）和 `max_size`/`max_entries`（**默认无上限**）决定。

**默认没有上限这件事必须自己补**：生产里至少设 `max_size`（比如 2–10 GB），否则缓存会把磁盘吃满。

### 7.3 Solid Cable

表：`solid_cable_messages`（channel / payload / created_at）。发布 = insert，订阅端按 `polling_interval`（默认 **0.1 s**）轮询新行，`message_retention` 默认 **1 天**，过期由后台任务清。

代价很清楚：广播延迟约一个轮询周期、每次轮询一次查询。对聊天/通知级别的实时性够用；高频行情类场景还是 Redis pub/sub 或专门的 WebSocket 服务。

<details markdown="1">
<summary>English</summary>

Solid Queue uses ten tables; the dispatcher batches ready executions (500 per 1 s by default), workers poll every 0.1 s with three threads, concurrency is enforced with semaphores, and liveness via `processes.last_heartbeat_at`. `FOR UPDATE SKIP LOCKED` is only used where supported (PostgreSQL/MySQL). Solid Cache is an upsert table trimmed by `max_age` (2 weeks) and `max_size`/`max_entries` — unset by default, so set them. Solid Cable inserts messages and subscribers poll every 0.1 s, retaining one day.

</details>

## 八、Thruster 详解

Thruster 是 37signals 为 ONCE 写的 Go 代理，作为 gem 分发（预编译二进制）。它只做四件事：

1. **HTTP/2**（Puma 本身不支持，前面需要一个支持 h2 的代理）；
2. **自动 TLS**：设 `TLS_DOMAIN` 就向 Let's Encrypt 申请并续期，否则纯 HTTP；
3. **公共资源缓存**：对带指纹的静态资源加 `Cache-Control`，命中直接返回；
4. **`X-Sendfile` + 压缩**：大文件交给内核发（不占 Ruby 线程），对文本响应压缩。

最有价值的其实是第五件事：**它把 Puma 包起来**。所以容器里 `CMD ["bin/thrust", "bin/rails", "server"]` 一个进程就够，不需要 nginx + puma + 进程管理器三件套。

什么时候**不需要**它：前面已经有 ALB/Nginx/Caddy 在做 TLS 与 h2；或者静态资源走 CDN、应用只提供 API（那 Thruster 只剩压缩与 X-Sendfile 两个小好处）。

<details markdown="1">
<summary>English</summary>

Thruster is a Go proxy shipped as a gem: HTTP/2, Let's Encrypt TLS behind `TLS_DOMAIN`, cache headers for fingerprinted assets, and `X-Sendfile` + compression. Its fifth feature is process wrapping: `bin/thrust bin/rails server` is a complete container command. Skip it if a load balancer or CDN already terminates TLS and serves assets.

</details>

## 九、agent evals 是什么

Rails World 2026 上 DHH 提到：Rails Foundation 委托 Evil Martians 做了一套 **agent evals**——把真实的 "feature card"（产品需求卡）放进参考应用里，让 agent 去实现，量**完成率**。第一版很快被刷到 **95%**，于是他们把难度调高、换了更难的任务集[34:23–35:08]。

这件事的可迁移版本（对你自己）：

1. 从你自己的仓库里挑 10–20 个"已经做完、有测试"的改动（加字段 + 迁移 + 校验 + 测试；改一个查询；修一个 N+1）；
2. 每个任务写成 `task.md`（背景 + 验收命令），保留初始 commit；
3. 用 pi agent 在干净 checkout 上跑，记录：是否通过验收命令、改了几个文件、token 数、耗时；
4. 每月重跑一次，模型换代时对比 —— 这就是你的"基准"，也是判断"这个 agent 值不值得换"的唯一硬指标。

<details markdown="1">
<summary>English</summary>

Agent evals are benchmark tasks derived from real feature cards, executed against reference applications, scored by completion rate. Rails Foundation (via Evil Martians) found v1 saturated at 95% and made it harder. You can build a small one: take 10–20 finished changes with tests, keep the initial commit plus a `task.md` with acceptance commands, run your agent on a clean checkout, record pass/fail, files touched, tokens and wall time, and re-run monthly.

</details>

## 十、"从代码扩展到整台电脑"

把四件事放在一起看，逻辑是同一条：

| 层 | 原来依赖谁 | 换成什么 | 换来的东西 |
| --- | --- | --- | --- |
| 部署 | Heroku / K8s | Kamal 2 + Thruster | 一台 VPS、两分钟上线、无平台费 |
| 中间件 | Redis / Memcached | Solid 三件套 | 少三个服务、事务内入队 |
| 桌面 | macOS | Omarchy | 可改、可修、1.3 GB 内存 |
| 写代码 | 手写 | agents + evals | 从"打字"变成"审阅与定向" |

他自己在 keynote 里的说法是 "we can fix everything"[48:20]：当你能 vibe code 一个应用，就应该能 vibe code 你的操作系统。2026 年的 "pencils down" 是这条线的终点——代码不再是手工制品，而是"工厂"的产出。

代价也要说清：发行版是**一个人**的审美与决策（Doctrine 里写得很直白："Omarchy is not a democracy"），升级要跟、安全面自己扛；agents 的产出质量取决于你的 evals 与审阅强度，不是取决于模型。

<details markdown="1">
<summary>English</summary>

All four moves are the same move: replace a rented layer with an owned one — Heroku/K8s → Kamal, Redis/Memcached → Solid, macOS → Omarchy, handwritten code → agents plus evals. The costs are equally real: a distro shaped by one person's taste, upgrades and security on you, and agent output bounded by your evals and review, not by the model.

</details>

## 十一、给本机的改造清单

按"现在做 / 有需要再做 / 不要做"分。

**现在做（半小时内）**

1. `eval "$(zoxide init zsh)"` + `source <(fzf --zsh)`，并把 `Ctrl+R` 的归属定下来（fzf 或 history-substring-search 二选一）。
2. 装 `eza`，加 `ls/ll/tree` 别名；`bat -pp` 用在需要纯文本时。
3. `~/.config/starship.toml` 按第四节收窄，`cmd_duration.min_time = 2000`。
4. 把 `tdl` 的思路落成 `~/.config/zellij/layouts/dev.kdl`（左 nvim、右 pi agent、下 shell）。
5. 你的 `fizzy` 已经有 Kamal + Solid + Thruster + SQLite —— 把 `SOLID_QUEUE_IN_PUMA=true`、`db/{cache,queue,cable}_schema.rb` 与备份脚本写进 runbook（`sqlite3 db/production.sqlite3 ".backup"`）。

**有需要再做**

6. 把 Solid Cache 的 `max_size` 设成具体值（默认无上限）。
7. 如果队列延迟开始难看：先看 `solid_queue_processes.last_heartbeat_at` 与 dispatcher 批量，再考虑换 PG 或 Sidekiq（你已有 Sidekiq 专栏，对比见下）。
8. 想试 agent 基准：按第九节做 10 个任务，先量一次基线。
9. st 之外你本机已有 ghostty，可以做一次对照（GPU、连字、emoji）；但 zellij 已经包了 split，切换收益主要是渲染质量。

**不要做**

10. **别换前缀、别重写 tmux 配置**：主力就是 tmux，把 `tdl` 那套函数 + 四行缺失配置补上就够；zellij 留作备用环境，两边 `C-s` 前缀一致反而省心。
11. **别抄 LazyVim 的插件清单**：你现在 63 个插件是资产；抄"键位一致性 + 启动时间"就够。
12. **别把 Sidekiq 全换 Solid Queue**：两者是取舍，不是升级。

**Sidekiq vs Solid Queue（针对你的项目）**

| 判据 | Solid Queue | Sidekiq |
| --- | --- | --- |
| 已有 PG/SQLite，不想再运维 Redis | ✅ | ❌ 需要 Redis |
| 入队要与业务事务原子 | ✅（同库，事务内） | 需 `transactional_push`（8.x） |
| 吞吐极高（> 每天千万级）/ 需要限流、批量、唯一任务 | 一般 | ✅ Pro/Ent |
| 多语言/多应用共享队列 | 一般 | ✅ |

<details markdown="1">
<summary>English</summary>

Do now: zoxide + fzf shell integration (and decide who owns `Ctrl+R`), install eza and add ls/ll/tree aliases, trim the Starship config, port `tdl` into a zellij layout, and write the `fizzy` runbook (Solid in Puma, separate db files, `.backup`).

Later: set Solid Cache `max_size`; when queue latency bites, inspect `solid_queue_processes.last_heartbeat_at` before switching databases; build a 10-task agent eval baseline; A/B the preinstalled ghostty against st.

Don't: rewrite the tmux config or change its prefix (tmux is the daily driver; add the `tdl` functions and four missing settings instead), copy LazyVim's plugin list (your 63 plugins are an asset — copy only the keymap discipline), or replace Sidekiq wholesale with Solid Queue — that's a trade-off, not an upgrade.

</details>

## 参考

- [Omarchy 手册](https://omarchy.org/manual/)（Terminal / Prompt / Shell Tools / Neovim / Development Tools / AI Agents / Dotfiles）与 [Doctrine](https://omarchy.org/doctrine/)，访问 2026-12-09。
- DHH：[Linux as the new developer default at 37signals](https://world.hey.com/dhh/linux-as-the-new-developer-default-at-37signals-ef0823b7)（2024-05-24）· [The Year on Linux](https://world.hey.com/dhh/the-year-on-linux-7f30279e)（2025-03-29）· [Get in losers, we're moving to Linux!](https://world.hey.com/dhh/get-in-losers-we-re-moving-to-linux-5e1b93cd)（2025-07-03）。
- [Rails 8.0: No PaaS Required](https://rubyonrails.org/2024/11/7/rails-8-no-paas-required)（2024-11-07）。
- Rails World 2026 开场 keynote 逐字稿：`talks/2026/vDjW_dRyKXY.md`（pencils down[21:02]、convention→token[34:02]、agent evals[34:23]、Omarchy[48:15]）。
- 本机源码：`solid_queue 1.2.1`（`lib/solid_queue/configuration.rb`、`app/models/solid_queue/record.rb`）、`solid_cache 1.0.7`（`store/expiry.rb`）、`solid_cable 3.0.11`（`lib/solid_cable.rb`）、`thruster 0.1.15`（README）。
- 相关：[Sidekiq 从入门到精通](/learning/sidekiq/)（Solid Queue 的对照面）、[Sidekiq 进程的内存账](/posts/sidekiq-process-memory/)。