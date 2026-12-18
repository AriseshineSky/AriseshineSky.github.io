---
title: "Neovim 导航与工作流：marks、寄存器、quickfix、LSP、terminal 与 session"
date: 2026-12-18 09:33:00 -0600
categories: [neovim, workflow]
tags: [neovim, marks, registers, quickfix, lsp, terminal, session, workflow]
description: >-
  高级操作不只是批量替换，还包括在文件、位置、命令输出之间快速往返。本文把 marks / jump list /
  change list、寄存器的分类与 "= / "_、quickfix 与 :make、Neovim 内置 LSP 的默认映射、:terminal、
  undo tree、session 和启动排查串成一套不离开编辑器的流程。
---

> 版本基线：**Neovim 0.12.0**（2026-12-18，`-u NONE` 实测）。
> 参考：`:help marks`、`:help registers`、`:help quickfix`、`:help lsp`、`:help terminal`、`:help undo`、`:help session`、
> [Neovim docs: user manual](https://neovim.io/doc/user/)（访问 2026-12-18）。
> 前置：[空缓冲区与保存](/posts/neovim-empty-buffer-and-save/)、[批量编辑](/posts/neovim-batch-editing/)。
> 专栏导航：[Neovim 高级操作手册](/learning/neovim/)。

会写 `:s` 和 `:g` 之后，下一个瓶颈通常不是"不会改"，而是"改完找不到回去的路"：跳去定义再回来、
在十几个 buffer 里切、看 quickfix 里某条错误、把一段命令输出贴进文件、误删后找回三分钟前的版本。
这些都不需要插件，Neovim 内置了一套位置记忆与工作流命令。

## TL;DR

- **位置记忆**：`ma` 设 mark，`'a` 跳到行、`` `a `` 跳到精确位置；`Ctrl-o` / `Ctrl-i` 在跳转历史里后退/前进；
  `g;` / `g,` 在修改历史里后退/前进。
- **寄存器**：`"0` 最近 yank、`"1`–`"9` 删除历史、`"-` 小删除、`"+` 系统剪贴板、`"_` 黑洞、`"%` 当前文件路径、
  `"/` 上次搜索、`":` 上次 Ex 命令、`"=` 表达式；`Ctrl-r {reg}` 在插入/命令行里粘贴寄存器。
- **quickfix**：`:vimgrep` / `:grep` / `:make` 把结果放进 quickfix；`:copen` 查看，`:cnext` / `:cprev` 跳转，
  `:cdo` / `:cfdo` 批量处理；`:lgrep` / `:lopen` 是 per-window 的 location list。
- **内置 LSP**：0.12 启动即建立一组全局映射——`grn` 重命名、`gra` code action、`grr` 引用、`gO` 文档符号、
  `gri` 实现、`grt` 类型定义、`Ctrl-s` 签名帮助；`K` 在未自定义 `keywordprg` 时是 hover。
- **终端**：`:terminal` 开终端 buffer，`Ctrl-\ Ctrl-n` 回到普通模式；`:r !cmd` 插入命令输出，
  `:%!cmd` 过滤整个 buffer。
- **undo / session**：`u` / `Ctrl-r` / `g-` / `g+` / `:undolist` / `:earlier 5m`；`undofile` 默认关闭，
  想跨会话撤销要自己打开；`:mksession!` 存布局，`nvim -S` 恢复。
- **排查**：`nvim --startuptime`、`nvim --clean`、`:checkhealth`、`:profile`、`:verbose set` / `:verbose map`。

<details markdown="1">
<summary>English</summary>

- **Location memory**: `ma` sets a mark, `'a` jumps to its line, `` `a `` to the exact position. `Ctrl-o`/`Ctrl-i` move back/forward in the jump list; `g;`/`g,` move in the change list.
- **Registers**: `"0` last yank, `"1`–`"9` delete history, `"-` small delete, `"+` system clipboard, `"_` black hole, `"%` current file path, `"/` last search, `":` last Ex command, `"=` expression; `Ctrl-r {reg}` inserts a register in Insert/command-line mode.
- **Quickfix**: `:vimgrep`/`:grep`/`:make` fill it; inspect with `:copen`, navigate with `:cnext`/`:cprev`, batch-edit with `:cdo`/`:cfdo`. `:lgrep`/`:lopen` are the per-window location list.
- **Built-in LSP**: Neovim 0.12 creates global mappings at startup — `grn` rename, `gra` code action, `grr` references, `gO` document symbols, `gri` implementation, `grt` type definition, `Ctrl-s` signature help; `K` is hover unless `keywordprg` is customized.
- **Terminal**: `:terminal` opens a terminal buffer; `Ctrl-\ Ctrl-n` returns to Normal mode. `:r !cmd` inserts command output and `:%!cmd` filters the whole buffer.
- **Undo/session**: `u`, `Ctrl-r`, `g-`, `g+`, `:undolist`, `:earlier 5m`; `undofile` is off by default. `:mksession!` stores the layout and `nvim -S` restores it.
- **Diagnostics**: `nvim --startuptime`, `nvim --clean`, `:checkhealth`, `:profile`, `:verbose set` / `:verbose map`.

</details>

## 一、marks 与跳转历史：回到刚才那个位置

Neovim 自动维护几张"位置表"：

| 机制 | 命令 | 记录什么 |
| --- | --- | --- |
| 本地 mark | `ma`、`'a`、`` `a `` | 当前 buffer 内的位置（a–z） |
| 全局 mark | `mA`、`'A`、`` `A `` | 跨文件的 mark（A–Z） |
| 跳转表 | `Ctrl-o`、`Ctrl-i`、`:jumps` | 搜索、`gf`、`:tag`、`G` 等大跳转 |
| 修改表 | `g;`、`g,`、`:changes` | 最近的修改位置 |
| 特殊 mark | `''`、`'.`、`'<`/`'>`、`'"` | 上次跳转、上次修改、选区边界、离开 buffer 时的位置 |

常用动作：

```vim
ma                " 在当前 buffer 设 mark a
'a                " 跳到 mark a 所在行的行首
`a                " 跳到 mark a 的精确行列
mA                " 设全局 mark A（可跨文件跳）
:marks            " 列出所有 mark
:delmarks a b     " 删除 mark a、b
:delmarks!        " 删除所有小写 mark

Ctrl-o / Ctrl-i   " 沿跳转表后退 / 前进
g; / g,           " 沿修改表后退 / 前进
'.                " 回到最近一次修改的位置
''                " 回到上一次跳转的行（`` 回到精确位置）
:jumps            " 查看跳转表
:changes          " 查看修改表
```

典型用法：

- `gf` 打开光标下的文件，看完后 `Ctrl-o` 回来；再 `Ctrl-i` 又回到那个文件。
- 改完一处后去别处翻了一圈，发现要回来接着改：`'.` 直接跳到上次修改的位置。
- 用 visual 选了一块准备重复引用：`: '<,'>` 或 mark 都能重新选中同一范围；选区边界保存在 `'<`、`'>`。
- mark 是"位置"不是"内容"：删行/插入会调整行号，但 mark 尽量跟着文本走；不要用它保存跨文件内容。

<details markdown="1">
<summary>English</summary>

Use `ma`/`'a`/`` `a `` for local marks and uppercase `A`–`Z` for global marks; `:marks` lists them and `:delmarks` removes them. `Ctrl-o`/`Ctrl-i` walk the jump list (`:jumps`), `g;`/`g,` walk the change list (`:changes`), and special marks `''`, `'.`, `'<`/`'>`, and `'"` return to the last jump, last change, last visual selection boundaries, and last buffer position. `gf` followed by `Ctrl-o` is the standard "peek at a file and come back" workflow.

</details>

## 二、寄存器：复制粘贴之外，还有命令与路径

`:registers` / `:reg` 查看所有寄存器。常用分类：

| 寄存器 | 内容 | 用法 |
| --- | --- | --- |
| `""` | 无名寄存器（最近一次 yank/delete） | `""p`，默认 `p` 就是它 |
| `"0` | 最近一次 yank 的内容 | yank 不会被删除覆盖 |
| `"1`–`"9` | 删除历史，`"1` 最新 | 连续 `dd` 后找回上一条 |
| `"-` | 小删除（小于一行的删除） | 与 `"1`–`"9` 分开 |
| `"+` / `"*` | 系统剪贴板 / 选区 | 需要 clipboard provider，`:checkhealth` |
| `"_` | 黑洞：写进去就丢 | `"_dd` 删除但不污染寄存器 |
| `"%` | 当前 buffer 的文件名 | `:r %` 或 `"%p` |
| `"#` | 交替文件名 | 快速引用上一个 buffer 路径 |
| `"/` | 上一次搜索 pattern | 在 `:s` 或 `:g` 里复用 |
| `":` | 上一次 Ex 命令 | 命令行里 `Ctrl-r :` 粘贴 |
| `"=` | 表达式寄存器 | `Ctrl-r =` 输入表达式后粘贴结果 |
| `".` | 上次插入的文本 | `i` 后 `Ctrl-r .` 重放 |

操作方式：

```vim
"ayy            " 把当前行 yank 到寄存器 a
"ap             " 粘贴寄存器 a 的内容
"Ayy            " 追加到寄存器 a（大写寄存器名 = append）
:let @a = "..." " 直接设置寄存器 a
:registers      " 查看所有寄存器
```

在插入模式和命令行里，`Ctrl-r {寄存器名}` 可以直接插入寄存器内容：

- 插入模式 `Ctrl-r a`：插入寄存器 a；`Ctrl-r =` 后输入表达式再回车，插入计算结果。
- 命令行 `Ctrl-r /`：把上次搜索 pattern 贴进命令行，适合写 `:s/` 后接搜索。
- 命令行 `Ctrl-r Ctrl-w`? 在命令行里 `Ctrl-r Ctrl-w` 插入光标下的 word（见 `:help c_CTRL-R_CTRL-W`）。
- `q:` 打开命令行历史窗口，`q/` 打开搜索历史窗口，`Ctrl-f` 在命令行里进入历史编辑；`:history` 查看历史记录。

<details markdown="1">
<summary>English</summary>

Register classes: `""` is the unnamed register, `"0` the last yank, `"1`–`"9` the delete history, `"-` small deletes, `"+`/`"*` the system clipboard (requires a provider), `"_` the black hole, `"%` the current filename, `"#` the alternate filename, `"/` the last search pattern, `":` the last Ex command, `"=` the expression register, and `".` the last inserted text. Prefix normal commands with `"a` to use register a; `"A` appends. `Ctrl-r {reg}` inserts a register in Insert and command-line mode, and `q:`/`q/` open command/search history windows.

</details>

## 三、quickfix、location list 与 `:make`

quickfix 是一条"结果列表"，`vimgrep`、`grep`、`make`、`helpgrep` 都会往里写：

```vim
:vimgrep /TODO/j **/*.rb   " 收集匹配；j = 不跳转到第一条
:grep TODO src/            " 用 'grepprg' 调外部 grep
:make                      " 调 'makeprg'，按 'errorformat' 解析错误
:helpgrep quickfix         " 搜索 help 文档

:copen                     " 打开 quickfix 窗口
:cnext / :cprev            " 下一条 / 上一条
:cfirst / :clast           " 第一条 / 最后一条
:cc                        " 跳到当前条目
:clist                     " 列出所有条目
:colder / :cnewer          " 翻 quickfix 历史列表
:cclose                    " 关闭 quickfix 窗口
```

location list 与 quickfix 用法相同，但每个窗口各有一份，命令前缀是 `l`：`:lgrep`、`:lmake`、`:lopen`、
`:lnext`、`:lprev`。适合把"全局构建错误"放 quickfix，把"当前文件检查结果"放 location list。

`:make` 的关键是 `'makeprg'` 与 `'errorformat'`：前者决定执行什么命令，后者决定怎么把输出解析成
`file:line:col: message`。例如：

```vim
:set makeprg=bundle\ exec\ rspec\ %
:set errorformat=%f:%l:\ %m
:make
```

（`errorformat` 要按实际工具输出调整；`:help errorformat` 有各字段含义。）批量处理 quickfix 见
[上一篇](/posts/neovim-batch-editing/) 的 `:cdo` / `:cfdo`。

<details markdown="1">
<summary>English</summary>

Quickfix is the result list written by `:vimgrep`, `:grep`, `:make`, and `:helpgrep`. Open it with `:copen`, navigate with `:cnext`/`:cprev`/`:cfirst`/`:clast`/`:cc`, list entries with `:clist`, and walk history with `:colder`/`:cnewer`. Location lists use the same interface with an `l` prefix (`:lgrep`, `:lmake`, `:lopen`, `:lnext`) and are per-window. `:make` depends on `'makeprg'` and `'errorformat'`.

</details>

## 四、内置 LSP：不装插件也能做的六个动作

Neovim 0.12 启动时会无条件创建一组全局 LSP 映射（`:help lsp` 的 GLOBAL DEFAULTS 段）：

| 映射 / 命令 | 动作 |
| --- | --- |
| `grn` | 重命名符号（`vim.lsp.buf.rename()`） |
| `gra` | code action，普通模式和视觉模式都可用 |
| `grr` | 查看引用（`vim.lsp.buf.references()`） |
| `gri` | 查看实现 |
| `grt` | 查看类型定义 |
| `grx` | 运行 codelens |
| `gO` | 文档符号列表 |
| `Ctrl-s`（插入模式） | 签名帮助 |
| `K` | hover（`keywordprg` 未自定义时） |
| `[d` / `]d` | 上一条 / 下一条诊断 |
| `gx` | 打开光标下的链接（含 LSP documentLink） |

用 `:lua` 直接调用同一批函数，便于映射到自己的键位：

```vim
:lua vim.lsp.buf.definition()
:lua vim.lsp.buf.references()
:lua vim.lsp.buf.rename()
:lua vim.lsp.buf.code_action()
:lua vim.lsp.buf.hover()
:lua vim.lsp.buf.format()
:lua vim.diagnostic.open_float()
:lua vim.diagnostic.setloclist()
```

排错与配置：

- `:checkhealth vim.lsp` 看客户端是否 attach、server 是否启动、日志在哪。
- `:lua vim.lsp.get_clients()` 列出当前 buffer 的 client（Neovim 0.12 用 `get_clients` 替代旧的
  `get_active_clients`）。
- 默认映射只在 attach 后生效；如果 `grn` 没反应，先确认文件类型有 LSP client。
- 想改键位用 `vim.keymap.set('n', '...', vim.lsp.buf.rename, { desc = 'LSP rename' })`。

<details markdown="1">
<summary>English</summary>

Neovim 0.12 creates global LSP mappings at startup: `grn` rename, `gra` code action, `grr` references, `gri` implementation, `grt` type definition, `grx` codelens, `gO` document symbols, `Ctrl-s` signature help in Insert mode, `K` hover when `keywordprg` is not customized, `[d`/`]d` previous/next diagnostic, and `gx` to open links. The same operations can be called directly with `:lua vim.lsp.buf.*()`. Diagnose with `:checkhealth vim.lsp` and inspect attached clients with `vim.lsp.get_clients()`.

</details>

## 五、`:terminal`、`!` 与 shell 往返

```vim
:terminal                  " 在当前窗口打开终端 buffer
:vsplit | terminal         " 右侧分屏开终端
:split | terminal          " 上下分屏开终端
:!rspec                    " 执行一次 shell 命令
:r !date                   " 把命令输出插到光标下一行
:0r !git log -1 --oneline  " 插到文件第一行前
:%!jq .                    " 用 jq 重新格式化整个 JSON buffer
:w !wc -l                  " 把 buffer 喂给 wc（不改 buffer）
```

终端模式按键：

- 在终端里按 `Ctrl-\ Ctrl-n` 退出终端模式，回到普通模式；之后可以像操作普通 buffer 一样移动光标、
  复制输出、`:q` 关闭。
- 回到插入模式继续输入终端：`i` / `a`（在 terminal buffer 里进入终端模式）。
- `Ctrl-w` 窗口命令在终端模式与普通模式下都可使用（切窗口时焦点会跟着走）。
- 终端 buffer 关闭后，作业仍在运行时可能提示确认；用 `:bd!` 或等待进程结束。

`:terminal` 与 `:r !cmd`、`:%!cmd` 的分工：**要交互用 `:terminal`，要一次性输出用 `:r !`，要把当前文本
丢给工具再拿回来用 `:{range}!`。**

<details markdown="1">
<summary>English</summary>

`:terminal` opens a terminal buffer in the current window; `:vsplit | terminal` opens one in a vertical split. Press `Ctrl-\ Ctrl-n` to leave terminal mode and return to Normal mode; `i`/`a` re-enters it. Use `:!cmd` for one-off shell execution, `:r !cmd` to insert command output as text, `:{range}!cmd` to filter existing lines, and `:w !cmd` to pipe the buffer without modifying it.

</details>

## 六、undo、session 与启动排查

### undo tree 与持久化

```vim
u                 " 撤销
Ctrl-r            " 重做
g- / g+           " 按时间顺序撤销 / 重做（包含分支）
:undolist         " 查看撤销树的分支
:earlier 5m       " 回到 5 分钟前
:later 5m         " 再回到 5 分钟后
:set undofile     " 打开跨会话 undo（0.12 默认关闭）
:set undodir?     " 查看 undo 文件目录（默认在 XDG state 下）
```

`g-` / `g+` 与 `u` / `Ctrl-r` 的区别：后者在撤销树上走线性历史，前者按**修改时间**走，能跨过不同分支。
`:earlier` / `:later` 接受时间（`5m`、`1h`）或修改次数（`10`），适合"我记得十分钟前还是好的"。

### session：保存窗口与 buffer 布局

```vim
:mksession! ~/.local/state/nvim/sessions/work.vim
" 下次启动：
nvim -S ~/.local/state/nvim/sessions/work.vim
" 或在已有 nvim 里载入：
:source ~/.local/state/nvim/sessions/work.vim
```

`sessionoptions` 决定保存哪些内容（0.12 默认包含
`blank,buffers,curdir,folds,help,tabpages,winsize,terminal`，`-u NONE` 实测）。session 保存的是窗口布局、
buffer 列表、当前目录等；**未保存的文本修改先 `:wa`**，别把恢复布局当作保存文件。

### 启动与配置排查

| 症状 | 命令 |
| --- | --- |
| 启动慢，不知道慢在哪 | `nvim --startuptime /tmp/nvim-start.log`，看日志最后几行耗时 |
| 怀疑配置/插件导致问题 | `nvim --clean` 用干净配置启动对照 |
| LSP / 剪贴板 / provider 不工作 | `:checkhealth`，LSP 用 `:checkhealth vim.lsp` |
| 某个函数/脚本耗时 | `:profile start /tmp/profile.log` → `:profile func *` → 执行 → `:profile stop` |
| 不知道某个选项在哪被设置 | `:verbose set number?` |
| 不知道某个键位在哪被映射 | `:verbose map <leader>f`（普通模式用 `:verbose nmap`） |
| 想看加载了哪些运行时文件 | `:scriptnames` |
| 看之前报错 | `:messages` |

`--startuptime` 的日志按耗时排序（最后是总计），先找最慢的几项；`:profile` 适合定位 Lua/Vimscript
函数，不要长期开着（有开销）。`:verbose set` 和 `:verbose map` 是解决"我明明没配这个"的最快方式。

<details markdown="1">
<summary>English</summary>

`u`/`Ctrl-r` walk the linear undo history; `g-`/`g+` walk it by modification time and can cross branches; `:undolist` shows the tree, and `:earlier 5m`/`:later 5m` jump by time or change count. `:set undofile` enables persistent undo across sessions (off by default in 0.12); inspect `undodir` with `:set undodir?`. `:mksession!` saves the layout and `nvim -S file` restores it — save modified buffers first, because sessions restore layout and buffer lists, not unsaved changes. For diagnostics: `nvim --startuptime`, `nvim --clean`, `:checkhealth`, `:profile`, `:verbose set option?`, `:verbose map lhs`, `:scriptnames`, and `:messages`.

</details>

## 要做什么

| 场景 | 动作 |
| --- | --- |
| 跳到刚才的位置 | `''`（行）/ ``` `` ```（精确）/ `Ctrl-o` |
| 回到上次修改处 | `'.` |
| 删除但不覆盖寄存器 | `"_dd` |
| 把上次搜索贴进命令行 | 命令行 `Ctrl-r /` |
| 看所有错误/匹配 | `:copen` 后 `:cnext` / `:cprev` |
| 重命名符号 | `grn` 或 `:lua vim.lsp.buf.rename()` |
| 看引用 / 定义 | `grr` / `gd` 或 `:lua vim.lsp.buf.references()` / `.definition()` |
| 开终端并返回普通模式 | `:terminal`，`Ctrl-\ Ctrl-n` |
| 回到 5 分钟前 | `:earlier 5m` / `g-` |
| 保存/恢复工作布局 | `:mksession! file`，`nvim -S file` |
| 查选项/映射来源 | `:verbose set opt?` / `:verbose map lhs` |

<details markdown="1">
<summary>English</summary>

| Case | Action |
| --- | --- |
| Jump back to the last position | `''` (line) / ``` `` ``` (exact) / `Ctrl-o` |
| Return to the last change | `'.` |
| Delete without touching registers | `"_dd` |
| Paste the last search into the command line | `Ctrl-r /` |
| Inspect errors/matches | `:copen`, then `:cnext`/`:cprev` |
| Rename a symbol | `grn` or `:lua vim.lsp.buf.rename()` |
| References / definition | `grr` / `gd` or `:lua vim.lsp.buf.references()` / `.definition()` |
| Open a terminal and return to Normal mode | `:terminal`, `Ctrl-\ Ctrl-n` |
| Go back five minutes | `:earlier 5m` / `g-` |
| Save/restore a layout | `:mksession! file`, `nvim -S file` |
| Find where an option/mapping comes from | `:verbose set opt?` / `:verbose map lhs` |

</details>

## 参考

- `:help marks`、`:help jump-motions`、`:help change-list`、`:help registers`
- `:help quickfix`、`:help location-list`、`:help :make`、`:help errorformat`
- `:help lsp`、`:help vim.diagnostic`
- `:help terminal`、`:help :terminal`
- `:help undo`、`:help undofile`、`:help mksession`、`:help sessionoptions`
- [Neovim docs: user manual](https://neovim.io/doc/user/)（访问 2026-12-18）
