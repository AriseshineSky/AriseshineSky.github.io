---
title: "Neovim 批量编辑：:g、:normal、宏与 argdo / bufdo / cdo 各管哪一层"
date: 2026-12-18 09:31:00 -0600
categories: [neovim, batch]
tags: [neovim, batch-editing, macros, global-command, argdo, bufdo, quickfix]
description: >-
  批量编辑不是一条命令，而是先选对迭代层：一行、整个 buffer、参数列表里的文件、所有缓冲区，
  还是 quickfix 里的每条匹配。本文用实测例子拆开 :g / :normal / 宏 / argdo / bufdo / windo / cdo / cfdo 的分工，
  并给出脚本里必加的 update、e flag 与 normal! 三个细节。
---

> 版本基线：**Neovim 0.12.0**（2026-12-18，`-u NONE` 实测）。
> 参考：`:help :g`、`:help :normal`、`:help :argdo`、`:help :bufdo`、`:help :cdo`、`:help complex-repeat`、
> [Neovim docs: repeat](https://neovim.io/doc/user/repeat.html)（访问 2026-12-18）。
> 前置：[空缓冲区与保存](/posts/neovim-empty-buffer-and-save/)。
> 专栏导航：[Neovim 高级操作手册](/learning/neovim/)。

"批量改"最常见的翻车方式，不是正则写错，而是**迭代层选错**：想改十个文件却用了 `:g`，结果只改了当前
文件；想删匹配行却用了 `:bufdo`，结果把隐藏 buffer 也动了；以为 `:normal` 和 `:normal!` 一样，结果
被自己的键位映射带偏。

先把四层摆清楚，后面所有命令都是这四层的组合：

| 层 | 迭代对象 | 入口命令 | 常用搭配 |
| --- | --- | --- | --- |
| 行 | 当前 buffer 中匹配/不匹配的行 | `:g` / `:v`、范围 + `:normal` | `:g/pat/d`、`:%normal! A;` |
| 参数列表 | 启动时或 `:args` 指定的文件 | `:argdo` | `:argdo %s/foo/bar/ge \| update` |
| 缓冲区 | 所有列出的 buffer | `:bufdo` | `:bufdo %s/foo/bar/ge \| update` |
| 视口 | 每个窗口 / 每个标签页 | `:windo` / `:tabdo` | `:windo set wrap` |
| quickfix | quickfix 里的每条匹配 / 每个文件 | `:cdo` / `:cfdo` | `:vimgrep` 后批量替换 |

## TL;DR

- **行级**：`:g/pat/cmd` 对每个匹配行执行 `cmd`，`:v/pat/cmd` 对不匹配行执行；不写 `cmd` 默认打印匹配行。
- **逐行执行普通模式**：`:normal!` 不展开键位映射，脚本里优先用它；`:normal` 会走映射，行为和你的配置绑定。
- **跨文件**：`:argdo` 只碰参数列表，`:bufdo` 碰所有列出的 buffer。两边都建议写成
  `%s/foo/bar/ge | update`：`e` 让无匹配文件不中断，`update` 只写真正改过的文件。
- **quickfix**：`:vimgrep /pat/j **/*.rb` 先收集，`:cdo` 按**每条匹配**执行，`:cfdo` 按**每个文件**执行一次。
- **视觉块**：`Ctrl-v` 选块后 `I` 在每行左侧插入、`A` 在右侧追加、`c` 改块、`r` 替换；行长短不齐先
  `:set virtualedit=block`。
- **宏**：`qa` 录制到寄存器 a，`q` 结束，`@a` 执行，`@@` 重复，`3@a` 执行三次；`qA` 追加录制。
- **安全**：批量命令前先 `git status`，跑完用 `:w` + `git diff` 检查；`update` 不是装饰，是防止把
  没改动的文件也重写一遍。

<details markdown="1">
<summary>English</summary>

Batch editing is not one command but choosing the right iteration layer: matching lines in one buffer (`:g`/`:v`, range + `:normal`), the argument list (`:argdo`), listed buffers (`:bufdo`), windows/tabs (`:windo`/`:tabdo`), or quickfix entries/files (`:cdo`/`:cfdo`).

- **Line level**: `:g/pat/cmd` runs `cmd` on every matching line, `:v/pat/cmd` on non-matching lines; omitting `cmd` prints matches.
- **Normal mode per line**: use `:normal!` in scripts (ignores mappings); `:normal` respects mappings and depends on your config.
- **Across files**: `:argdo %s/foo/bar/ge | update` and `:bufdo %s/foo/bar/ge | update` — the `e` flag ignores no-match errors so the loop continues, and `update` writes only buffers that changed.
- **Quickfix**: `:vimgrep /pat/j ...` collects matches; `:cdo` runs once per **entry**, `:cfdo` once per **file**.
- **Visual block**: `Ctrl-v` then `I`/`A`/`c`/`r`; use `:set virtualedit=block` when lines have different lengths.
- **Macros**: `qa` records into register a, `q` stops, `@a` runs, `@@` repeats, `3@a` runs three times, `qA` appends.
- **Safety**: inspect `git diff` after the batch; `update` avoids rewriting files that did not change.

</details>

## 一、行级批量：`:g`、`:v` 与 `:normal!`

`:global` 的语法是 `:[range]g[lobal][!]/{pattern}/{cmd}`：对范围内每个匹配 `{pattern}` 的行，把光标
放到该行并执行 `{cmd}`。`{cmd}` 省略时默认是 `:p`（打印），所以 `:g/foo/` 会列出所有匹配行。

| 目标 | 命令 | 效果 |
| --- | --- | --- |
| 删除匹配行 | `:g/TODO/d` | 删掉所有含 `TODO` 的行 |
| 删除不匹配行 | `:v/TODO/d` | 只保留含 `TODO` 的行（`:v` = `:g!`） |
| 删除空行 | `:g/^$/d` | 清掉空行 |
| 匹配行搬到末尾 | `:g/foo/m$` | 保持相对顺序，移到文件末尾 |
| 匹配行复制到末尾 | `:g/foo/t$` | 原位保留，再复制一份到末尾 |
| 匹配行内替换 | `:g/foo/s/foo/bar/ge` | 只在匹配行执行替换 |
| 匹配行追加字符 | `:g/foo/normal! A;` | 每个匹配行尾加 `;` |
| 全文件每行追加 | `:%normal! A;` | 等价于 `:1,$normal! A;` |
| 给选中的行加注释 | `:'<,'>normal! I# ` | 视觉选择后按 `:` 自动带出范围，`I` 插在首个非空字符前 |

实测（Neovim 0.12.0）：

```text
文件 gm.txt:
a
foo1
b
foo2

:g/foo/m$
结果:
a
b
foo1
foo2

:g/foo/t$
结果:
a
foo1
b
foo2
foo1
foo2
```

几个细节：

- **`:g` 的 `{cmd}` 可以再带命令**，例如 `:g/foo/s/foo/bar/ge`；`e` flag 让没有匹配的行不报 E486，
  避免一个不匹配就把整个循环打断。
- **`:normal` 与 `:normal!` 不同**。`:normal` 会展开你当前的键位映射（如果 `<leader>x` 绑了别的动作，
  脚本行为就变了）；`:normal!` 忽略映射，直接执行原生按键。**脚本 / 批量命令一律用 `:normal!`**。
- **`:normal!` 在范围上逐行执行**，但命令本身不要假设行号固定；例如 `:%normal! A;` 是每行末尾追加，
  而 `:g/foo/normal! A;` 只对匹配行追加。
- **`I` 和 `A` 的语义**：`I` 在行首首个非空白字符前插入，`A` 在行尾追加；`gI` 在绝对第 1 列插入。
  给代码行加注释用 `I# `（末尾保留空格），比 `:%s/^/# /` 直观。

<details markdown="1">
<summary>English</summary>

`:global` runs a command on every line matching a pattern: `:g/TODO/d` deletes matches, `:v/TODO/d` keeps only matches, `:g/^$/d` removes empty lines, `:g/foo/m$` moves matching lines to the end, `:g/foo/t$` copies them there, and `:g/foo/s/foo/bar/ge` substitutes only on matching lines. `:normal!` runs Normal-mode keys on each line in a range and ignores mappings; use it in scripts. `:%normal! A;` appends `;` to every line, and `:'<,'>normal! I# ` comments selected lines.

</details>

## 二、视觉块与宏：不用写正则的批量操作

### 视觉块（blockwise visual）

`Ctrl-v` 进入块选择，移动光标选出一个矩形，然后：

| 按键 | 作用 |
| --- | --- |
| `I` | 在块左侧插入文本，退出插入模式后应用到所有选中行 |
| `A` | 在块右侧追加文本，退出插入模式后应用到所有选中行 |
| `c` | 删除选中块并进入插入模式（更改） |
| `r` | 用同一个字符替换块内每个字符 |
| `>` / `<` | 增加 / 减少缩进 |
| `y` / `d` | 复制 / 删除块 |
| `:normal! ...` | 对块覆盖的行执行普通模式命令 |

行长度不齐时，块选择默认无法越过行尾；先 `:set virtualedit=block` 就能选到同一列之外（只在块选择
模式下允许光标越界）。例如给长短不一的行尾统一加 `;`：

```vim
:set virtualedit=block
" Ctrl-v 选中矩形区域，按 A，输入 ;，Esc
```

注意：`I`/`A` 在退出插入模式时才把所有行一起改掉，中途反悔可以 `Esc` 后 `u` 撤销。

### 宏（macro）

宏把一段普通模式按键录进寄存器，适合"规则固定、但正则不好表达"的逐行改写：

```vim
qa                      " 开始录制到寄存器 a
0i"<Esc>                " 行首插入双引号
A"<Esc>                 " 行尾追加双引号
j                       " 下移一行
q                       " 停止录制
@a                      " 执行一次
@@                      " 重复上一次宏
3@a                     " 连做三次
:5,20normal! @a         " 对第 5–20 行逐行执行宏
:g/pat/normal! @a       " 对匹配行执行宏
```

要点：

- `qa` 用小写寄存器名会覆盖；`qA` 是**追加**录制，用来给已有宏补一段。
- `@a` 执行后寄存器内容不变；修改宏可以 `:let @a = "..."`，或把宏粘贴到 buffer 编辑后再 yank 回 `a`
  （注意 yank 整行会带换行，通常用 `0"ay$` 只取行内容）。
- 宏里的移动会改变后续执行位置。`j` 下移适合"逐行处理"；`g/pat/normal! @a` 则适合"只对匹配行处理"，
  此时宏里**不要**再自己移动光标到其他行。
- `:normal!` 执行宏不会展开映射；如果宏里用了 `@`，注意递归和错误中断（`@a` 中出错会让宏提前结束）。

<details markdown="1">
<summary>English</summary>

Visual block mode (`Ctrl-v`) supports `I` to insert at the left edge of every selected line, `A` to append at the right edge, `c` to change the block, `r` to replace each character, and `>`/`<` to indent. Set `:set virtualedit=block` for ragged lines. Macros are recorded with `qa` ... `q` into register a, run with `@a`, repeated with `@@` or `3@a`, and appended with `qA`. Combine them with `:g/pat/normal! @a` to run a macro only on matching lines; remember `:normal!` ignores mappings.

</details>

## 三、跨文件批量：`:argdo`、`:bufdo`、`:windo`、`:tabdo`

### `:argdo`：只处理参数列表

参数列表是你明确交给 Neovim 的文件集合：

```vim
:args                       " 查看当前参数列表
nvim a.rb b.rb              " 启动时指定，直接成为参数列表
:argadd c.rb                " 追加一个
:args **/*.rb               " 用通配符重设参数列表
:argdo %s/TODO/DONE/ge | update
```

实测两个文件 `f1.txt`、`f2.txt`：

```text
:argadd f1.txt f2.txt
:argdo %s/foo/BAR/ge | update
→ f1.txt 两处 foo → BAR 并写盘；f2.txt 一处 foo → BAR 并写盘
```

`%` 在 `:argdo` 里指"当前正在处理的那个文件对应的整个 buffer"，所以 `%s` 是整文件替换。`| update`
让每个文件改完立刻写盘且只写有改动的；`e` flag 让某个文件没有 `foo` 时不会抛 `E486` 中断后续文件。

### `:bufdo`：所有列出的 buffer

```vim
:ls                         " 先看清楚会动到哪些 buffer
:bufdo %s/TODO/DONE/ge | update
:bufdo setlocal expandtab  " buffer 局部选项；窗口选项（wrap 等）用 :windo
```

`:bufdo` 的范围比 `:argdo` 大：所有 listed buffer 都会轮到（配合默认开启的 `hidden`，后台没显示的
也会被处理）。因此批量替换前先 `:ls` 确认，不要把终端 buffer、help buffer 或临时 buffer 一起改坏。
需要跳过特殊 buffer 时，用 `:argdo` 明确指定文件通常更安全。

### `:windo` / `:tabdo`：按视口 / 标签页

```vim
:windo set wrap             " 当前标签页的每个窗口执行一次
:tabdo set wrap             " 每个标签页执行一次（在该标签页的当前窗口）
```

同一个 buffer 如果被分成两个窗口显示，`:windo` 会对它执行两次，这是按窗口迭代的自然结果；
`:bufdo` 才是每个 buffer 一次。

<details markdown="1">
<summary>English</summary>

`:argdo` iterates the argument list (`:args` shows it; `:argadd` appends; `:args **/*.rb` resets it), and `:argdo %s/foo/bar/ge | update` substitutes in each file, continuing past no-match files thanks to `e`, and writes only changed buffers with `update`. `:bufdo` covers every listed buffer, including hidden ones, so check `:ls` first and prefer `:argdo` when you have an explicit file list. `:windo` runs a command once per window in the current tab (a buffer shown in two windows runs twice), and `:tabdo` runs once per tab page.

</details>

## 四、quickfix 批量：`:cdo` 与 `:cfdo`

先收集匹配，再决定按条目还是按文件执行：

```vim
:vimgrep /TODO/j **/*.rb    " j = 不立刻跳转到第一条，只填 quickfix
:copen                      " 查看结果列表
:cdo s/TODO/DONE/ge | update " 每条匹配执行一次（光标跳到该行）
:cfdo %s/TODO/DONE/ge | update " 每个文件执行一次（整文件替换）
```

实测三处匹配落在两个文件（`q1.txt` 两行、`q2.txt` 一行）：

```text
:vimgrep /foo/j q*.txt
:cdo  s/foo/Q/g | update       → q1.txt 写两次，q2.txt 写一次，共 3 次
:cfdo %s/foo/R/g | update      → q1.txt 一次，q2.txt 一次，共 2 次
```

怎么选：

- **`:cdo`**：命令在 quickfix 的每条记录上执行，光标位于匹配行。适合逐条/逐行操作，比如
  `:cdo normal! A;`、`:cdo s/foo/bar/`。
- **`:cfdo`**：先按文件去重，每个文件执行一次，光标在文件第一条匹配处。适合整文件替换或整文件
  命令，比如 `:cfdo %s/foo/bar/ge | update`、`:cfdo normal! gg=G`（重排整个文件）。
- 两者都依赖 quickfix 列表内容；先 `:copen` 看一眼，确认列表不是上一次遗留的。
- `:vimgrep` 读取的是**磁盘文件**，未保存的 buffer 不在结果里；批量之前先 `:wa` 或确认已保存。
- 其它常用 quickfix 命令：`:cnext` / `:cprev` / `:cfirst` / `:clast` 跳转，`:clist` 列条目，
  `:colder` / `:cnewer` 翻历史列表，`:lopen` 打开 location list（`:lgrep` / `:lmake` 专用）。

<details markdown="1">
<summary>English</summary>

Use `:vimgrep /pat/j ...` to populate quickfix without jumping. `:cdo cmd` executes `cmd` once per quickfix entry with the cursor on the match line; `:cfdo cmd` deduplicates by file and runs once per file with the cursor at its first match. Use `:cdo` for line-level operations and `:cfdo %s/.../.../ge | update` for whole-file replacements. `:vimgrep` reads disk files, so save modified buffers first. Navigate results with `:cnext`/`:cprev`/`:cfirst`/`:clast`, inspect with `:clist`, and use `:lopen` for location lists.

</details>

## 五、安全清单：批量命令跑之前和跑之后

| 阶段 | 动作 |
| --- | --- |
| 跑之前 | `git status` / `git diff --stat`，确认工作区干净或知道哪些改动是自己的 |
| 跑之前 | 用 `:args`、`:ls`、`:copen` 确认迭代范围正好是你想动的文件 |
| 跑之前 | 正则可以先用 `:s/pat/rep/n`（只报数量不改）或 `:g/pat/` 空跑 |
| 跑的时候 | `:s/pat/rep/ge` 带 `e`；`| update` 只写改过的；脚本里用 `:normal!` |
| 跑之后 | 用 `:w` / `:update` 明确落盘，再 `git diff --stat` 和抽查关键文件 |
| 回滚 | 每个 buffer 仍有自己的 undo：`u`、`:undolist`、`:earlier`；跨文件批量前最好先 commit |

一个容易被忽略的点：`:bufdo` / `:argdo` 不会替你合并撤销历史，每个文件独立 undo；如果你在十个
文件里各改了一处，发现问题后要逐个文件 `u`，或者回到 git 层用 `git restore`。所以**批量操作前
的 commit 比任何 undo 都可靠**。

<details markdown="1">
<summary>English</summary>

Before a batch: check `git status`/`git diff --stat`, verify the iteration scope with `:args`/`:ls`/`:copen`, and dry-run with `:s/pat/rep/n` or an empty `:g/pat/`. During: keep the `e` flag, use `| update`, and prefer `:normal!`. After: write explicitly, inspect `git diff --stat`, and remember that each buffer has its own undo history — a commit before a multi-file batch is safer than trying to undo file by file.

</details>

## 要做什么

| 场景 | 命令 |
| --- | --- |
| 删除所有含 `TODO` 的行 | `:g/TODO/d` |
| 只在匹配行尾加 `;` | `:g/pat/normal! A;` |
| 每行前加注释（视觉选区） | `:'<,'>normal! I# ` |
| 所有参数文件里替换并保存 | `:argdo %s/foo/bar/ge \| update` |
| 所有 buffer 里替换 | 先 `:ls`，再 `:bufdo %s/foo/bar/ge \| update` |
| quickfix 每条匹配执行 | `:cdo s/foo/bar/ge \| update` |
| quickfix 每个文件执行 | `:cfdo %s/foo/bar/ge \| update` |
| 录制一次逐行改写 | `qa` … `q`，然后 `@a` / `:g/pat/normal! @a` |
| 块选择按行插入/追加 | `Ctrl-v` 选块，`I` / `A`，输入后 `Esc` |

<details markdown="1">
<summary>English</summary>

| Case | Command |
| --- | --- |
| Delete every line containing `TODO` | `:g/TODO/d` |
| Append `;` on matching lines | `:g/pat/normal! A;` |
| Comment selected lines | `:'<,'>normal! I# ` |
| Replace across argument-list files | `:argdo %s/foo/bar/ge \| update` |
| Replace across all buffers | Check `:ls`, then `:bufdo %s/foo/bar/ge \| update` |
| Run per quickfix entry | `:cdo s/foo/bar/ge \| update` |
| Run per quickfix file | `:cfdo %s/foo/bar/ge \| update` |
| Record a line-by-line macro | `qa` … `q`, then `@a` / `:g/pat/normal! @a` |
| Block insert/append | `Ctrl-v` select, `I` / `A`, type, `Esc` |

</details>

## 参考

- `:help :g`、`:help :v`、`:help :normal`、`:help complex-repeat`
- `:help :argdo`、`:help :bufdo`、`:help :windo`、`:help :tabdo`
- `:help :cdo`、`:help :cfdo`、`:help quickfix`
- [Neovim docs: repeat](https://neovim.io/doc/user/repeat.html)（访问 2026-12-18）
- [Neovim docs: editing](https://neovim.io/doc/user/editing.html)（访问 2026-12-18）
