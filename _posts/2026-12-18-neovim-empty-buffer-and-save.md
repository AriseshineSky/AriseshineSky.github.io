---
title: "Neovim 空缓冲区与保存：为什么 :w 会报 E32"
date: 2026-12-18 09:30:00 -0600
categories: [neovim, buffers]
tags: [neovim, buffers, save, file-management, ex-commands]
description: >-
  在终端敲下 nvim 后写了一段字，:w 却报 E32: No file name。原因不是权限，而是 buffer 没有名字。
  本文把 buffer / window / tabpage 三者的分工讲清，再给出 :w path、:saveas、:update、:wa 的差别，
  以及 E13、E45、E212、E21、E325 这些保存错误各自怎么修。
---

> 版本基线：**Neovim 0.12.0**（2026-12-18，`-u NONE` 实测）。
> 参考：`:help windows`、`:help :w`、`:help :saveas`、[Neovim docs: editing](https://neovim.io/doc/user/editing.html)（访问 2026-12-18）。
> 专栏导航：[Neovim 高级操作手册](/learning/neovim/)。

`nvim` 不带参数启动后，屏幕上是一块可以打字的空间，看起来和"新文件"没区别。但它在 Neovim 里的
真实身份是一个**没有名字的 buffer**。`:w` 的语义是"把当前 buffer 写回它对应的文件"，没有名字就没有
目标路径，于是直接报 `E32: No file name`。

理解这一点，后面一串问题都能顺下来：为什么 `nvim notes.md` 不用先创建文件、为什么 `:w path`
能顺手给 buffer 命名、为什么 `:bd`/`:bw`/`:bunload` 不是一回事、为什么改了只读文件要分 `:w!` 和
`:set noreadonly` 两种修法。

## TL;DR

- `nvim` 无参数启动 = 名为 `[No Name]` 的无名 buffer；`:w` 没有目标，报 **E32**。
- 给 buffer 名字的三种方式：启动时 `nvim path`、在无名 buffer 里 `:w path`、`:saveas path`。
- **buffer 是内存里的文本，window 是视口，tabpage 是窗口集合**；关窗口、关标签不会自动删 buffer。
- `:w` 写当前 buffer；`:update` 只在有修改时写；`:wa` 写所有已修改 buffer；`:x` = 有修改才写然后退出。
- 保存类错误先分层：`E13` 目标已存在（加 `!`）、`E45` readonly 选项、`E212` 文件系统权限/路径、
  `E21` `'modifiable'` 关闭、`E325` swap 文件冲突。**`:w!` 只能越过 readonly 选项，越不过文件权限。**
- 查看 buffer 用 `:ls` / `:buffers`；切换用 `:bn` / `:bp` / `:b N` / `:b#`；关闭用 `:bd`，彻底抹掉用 `:bw`。

<details markdown="1">
<summary>English</summary>

- `nvim` without arguments creates an unnamed buffer displayed as `[No Name]`; `:w` has no target and fails with **E32**.
- Three ways to give a buffer a name: start with `nvim path`, use `:w path` from an unnamed buffer, or `:saveas path`.
- **A buffer is text in memory, a window is a viewport, a tabpage is a collection of windows.** Closing windows or tabs does not automatically delete buffers.
- `:w` writes the current buffer; `:update` writes only when modified; `:wa` writes all modified buffers; `:x` writes-if-modified then quits.
- Classify save errors before fixing: `E13` target exists (add `!`), `E45` readonly option, `E212` filesystem permission/path, `E21` `'modifiable'` off, `E325` swap-file conflict. **`:w!` overrides the readonly option, not filesystem permissions.**
- Inspect buffers with `:ls` / `:buffers`; switch with `:bn` / `:bp` / `:b N` / `:b#`; close with `:bd`, wipe with `:bw`.

</details>

## 一、buffer、window、tabpage：先分清谁在存文本

| 概念 | 是什么 | 生命周期 | 常用命令 |
| --- | --- | --- | --- |
| buffer | 一份文本（可能对应磁盘文件，也可能没有名字） | 从打开/创建到 `:bd`/`:bw`/退出 | `:ls`、`:b N`、`:bn`、`:bd` |
| window | 看某个 buffer 的视口 | `:q`/`:close`/`:only` | `:sp`、`:vsp`、`Ctrl-w` 系列 |
| tabpage | 一组 window 的布局 | `:tabclose`/`:tabonly` | `:tabnew`、`gt`、`gT` |

同一份 buffer 可以同时显示在三个窗口里：你在任一窗口改字，三处同时变，因为**文本只有一份**。
反过来，关掉一个窗口只是删掉视口，buffer 还在 `:ls` 里；`:bd`（bdelete）才会把它从 buffer 列表里
移除，`:bw`（bwipeout）连 buffer 的局部状态一起抹掉，`:bunload` 只是卸载内容但保留列表项。

一个最容易验证的例子：

```vim
:vsplit            " 同一个 buffer 出现在两个窗口
:ls                " 仍然只有一条 buffer 记录
:q                 " 关一个窗口，buffer 还在
```

<details markdown="1">
<summary>English</summary>

A buffer is the text itself; a window is just a viewport onto a buffer; a tabpage groups windows. The same buffer can appear in several windows at once, and edits are shared because there is only one copy of the text. Closing a window does not remove the buffer. `:bd` removes it from the buffer list, `:bw` wipes it and its local state, and `:bunload` unloads the contents while keeping the list entry.

</details>

## 二、空 nvim 为什么不能 `:w`，以及三种补名字的方法

在空 buffer 里执行 `:w`：

```text
$ nvim
:w
E32: No file name
:ls
  1 %a   "[No Name]"                    line 0
```

`%a` 表示当前（current）且 active 的 buffer，`[No Name]` 表示它没有文件名。给它一个名字即可：

| 做法 | 命令 | 结果 |
| --- | --- | --- |
| 启动时就带路径（文件可以不存在） | `nvim notes.md` | buffer 一开始就叫 `notes.md`，状态 `[New]`，`:w` 直接创建文件 |
| 无名 buffer 写到指定路径 | `:w notes.md` | 写入文件，**同时把 buffer 名设为 `notes.md`** |
| 另存并改名 | `:saveas ~/notes/notes.md` | 写到新路径并把 buffer 名改成新路径；目标已存在时用 `:saveas!` |
| 带名字直接退出 | `:wq notes.md` / `:x notes.md` | 写文件后退出 |

关键区别是"`w path` 是否会改 buffer 名"：对**无名 buffer**，`:w path` 会把它命名；对已经有名字的
buffer，`:w other.txt` 只是往另一个文件写一份拷贝，buffer 仍指向原文件。记住这个语义，就不会在
"我只是想备份一份，怎么后面 `:w` 都写到备份文件了"这种场景里踩坑。

<details markdown="1">
<summary>English</summary>

`:w` fails with E32 on an unnamed buffer. Give it a name with `nvim path` at startup, `:w path` from an unnamed buffer (which also names the buffer), or `:saveas path` (which writes and renames; use `:saveas!` to overwrite). For a buffer that already has a name, `:w other.txt` writes a copy without changing the buffer name.

</details>

## 三、保存命令对照表

| 命令 | 何时写盘 | 说明 |
| --- | --- | --- |
| `:w` | 总是写 | 必须有文件名，否则 E32 |
| `:w!` | 总是写 | 强制覆盖：越过 `'readonly'` 选项、`E13` 目标已存在；**不能**越过文件权限 |
| `:w path` | 总是写 | 写指定路径；无名 buffer 会被命名为该路径 |
| `:w! path` | 总是写 | 目标已存在时需要 `!` |
| `:saveas path` | 总是写 | 写并改 buffer 名；覆盖用 `:saveas!` |
| `:update` | 仅当 buffer 已修改 | 批量脚本里的首选，没改就不产生写入 |
| `:wa` / `:wall` | 所有已修改 buffer | 写全部，不退出 |
| `:wq` | 总是写 | 写当前 buffer 并退出当前窗口 |
| `:x` / `:xit` | 仅当有修改 | 有修改才写，然后退出 |
| `:wqa` / `:xa` | 所有已修改 buffer | 全部写完退出 |
| `:1,10w out.txt` | 指定范围 | 只写第 1–10 行到另一个文件 |
| `:w >> out.txt` | 追加 | 不覆盖目标文件，追加写入 |
| `:w !cmd` | 管道 | 把 buffer 内容喂给 shell 命令的标准输入 |

几个实际组合：

```vim
" 把整个 buffer 追加到日志
:w >> /tmp/notes.log

" 把第 10 到 20 行单独存成片段
:10,20w /tmp/snippet.rb

" 只统计当前 buffer 行数，不落盘
:w !wc -l

" 文件是 root 的，但当前 nvim 不是 root：用 sudo 写，再重新载入
:w !sudo tee % > /dev/null
:e!
```

最后一条里 `%` 会被展开成当前 buffer 的文件路径，`tee` 把 stdin 写到该路径；写完后 Neovim 不知道
磁盘上的文件已经变了，所以用 `:e!` 重新载入并清掉"已修改"标记。更省事的做法是一开始就用
`sudo -e file` 或 `sudo nvim file`，避免权限错位。

<details markdown="1">
<summary>English</summary>

`:w` always writes and needs a name; `:w!` forces past the readonly option and E13 but not filesystem permissions. `:update` writes only when modified, which makes it the right choice in batch scripts. `:wa`/`:wall` write all modified buffers, `:wq` writes and quits, `:x` writes only if modified then quits, and `:wqa`/`:xa` write all and quit. Ranges can be written separately (`:1,10w out.txt`), `:w >> file` appends, and `:w !cmd` pipes the buffer into a shell command. To save a root-owned file, `:w !sudo tee % > /dev/null` followed by `:e!` works; `sudo -e` avoids the problem entirely.

</details>

## 四、保存失败排查表：先看错误码，再选修法

| 现象 | 通常原因 | 修法 |
| --- | --- | --- |
| `E32: No file name` | 无名 buffer 执行 `:w` | `:w path` / `:saveas path` / 启动时带文件名 |
| `E13: File exists (add ! to override)` | 无名 buffer `:w existing` 或另存到已有路径 | `:w! path` / `:saveas! path`，确认确实要覆盖 |
| `E45: 'readonly' option is set` | buffer 的 `'readonly'` 开着（如 `view`、只读打开） | `:set noreadonly` 后 `:w`，或 `:w!` |
| `E212: Can't open file for writing` | 目录不存在、权限不够、路径是目录 | 检查路径与权限；必要时 `:w !sudo tee % > /dev/null` |
| `E21: Cannot make changes, 'modifiable' is off` | `'modifiable'` 被关掉（help、quickfix、插件设置的只读 buffer） | 确认需要改再 `:set modifiable`；help buffer 应复制/另存 |
| `E325: ATTENTION ... swap file` | 另一个 nvim 正在编辑，或上次崩溃留下 `.swp` | 确认没有别的进程后删除 swap；或用 `nvim -r file` / `:recover` |
| `E37: No write since last change` | 试图在未保存时切走/退出 | `:w` 保存，`:e!` 丢弃修改，`:q!` 强制退出 |
| 文件在外部被改动 | 编辑器里的内容已落后于磁盘 | `:checktime` 或 `:e` 重新载入；`:e!` 放弃本地修改 |
| 换行符/编码不对 | `fileformat=dos`、`fileencoding` 与文件不符 | `:set ff?` / `:set ff=unix`、`:set fenc?` / `:set fenc=utf-8`，再 `:w` |

几个容易混淆的点：

- **`E45` 和 `E212` 是两回事**：前者是 Neovim 的 `'readonly'` 选项，`:w!` 就能越过；后者是操作系统
  拒绝写入，`:w!` 没用，得改权限或换路径。
- **`:set readonly?` 和文件权限是两层**。普通用户打开 `root` 拥有的文件，Neovim 往往同时把
  `'readonly'` 打开；此时先 `:w!` 会得到 `E212`，再意识到要 sudo。
- **swap 文件不是锁**，它只是崩溃恢复用的副本。确认没有其他 nvim 进程后，可以删除提示里给出的
  `.swp` 路径；不确定就先用 `nvim -r file` 恢复，别直接删。
- **`'modifiable'` 关闭是很多"只读"现象的根源**，`:set readonly?` 看不出来，要查 `:set ma?`。
- **编码/换行符在写盘前改**：`:set ff=unix` 只影响下一次写入；`:set fenc=utf-8` 后 `:w` 才按新编码写。

<details markdown="1">
<summary>English</summary>

Read the error code before choosing a fix. E32 is an unnamed buffer; E13 needs `!` to overwrite; E45 is the editor's `'readonly'` option (fix with `:set noreadonly` or `:w!`); E212 is a filesystem problem where `:w!` will not help; E21 means `'modifiable'` is off; E325 is a swap-file conflict (recover with `nvim -r` or remove a stale swap only after confirming no other process is editing). E37 means unsaved changes; a file changed externally needs `:checktime` or `:e`/`:e!`. Check line endings and encoding (`:set ff?`, `:set fenc?`) before writing.

</details>

## 五、`E212` 之外：目录、编码与"文件根本写不出去"

几个经常被当成权限问题的场景：

```vim
" 看当前 buffer 到底指向哪个路径
:pwd
:echo expand('%:p')

" 父目录不存在时 :w 不会自动 mkdir
:!mkdir -p %:h
:w

" 换行符 / 文件编码 / BOM
:set ff?                  " fileformat=dos / unix
:set ff=unix
:set fenc?                " fileencoding=utf-8 / ...
:set fenc=utf-8
:set bomb?                " UTF-8 BOM
:write
```

路径修饰符（`:help filename-modifiers`）在 Ex 命令里很好用：

| 表达式 | 含义 | 例子（当前文件 `/tmp/app/foo.rb`） |
| --- | --- | --- |
| `%` | 当前 buffer 的文件名 | `/tmp/app/foo.rb` |
| `%:h` | 所在目录 | `/tmp/app` |
| `%:t` | 文件名 | `foo.rb` |
| `%:r` | 去掉扩展名 | `/tmp/app/foo` |
| `%:e` | 扩展名 | `rb` |
| `%:p` | 绝对路径 | `/tmp/app/foo.rb` |
| `#` | 上一个 buffer / 交替文件 | 配合 `Ctrl-^`、`:e #` |

例如把当前文件备份成同目录下的 `.bak`：

```vim
:w %:r.bak
```

工作目录也会影响相对路径的解析。`:pwd` 看当前目录，`:cd` 改全局当前目录，`:lcd` 只改当前窗口，
`:tcd` 只改当前标签页；不确定 `:w path` 会落到哪里时，先用 `:echo expand('%:p')` 和 `:pwd` 确认。

<details markdown="1">
<summary>English</summary>

Parent directories are not created by `:w`; run `:!mkdir -p %:h` first. Check and change line endings/encoding before writing with `:set ff?`, `:set ff=unix`, `:set fenc?`, `:set fenc=utf-8`, and `:set bomb?`. Filename modifiers such as `%:p`, `%:h`, `%:t`, `%:r`, `%:e`, and `#` expand paths in Ex commands; for example `:w %:r.bak` writes a backup next to the current file. `:pwd`/`:cd`/`:lcd`/`:tcd` control how relative paths resolve.

</details>

## 六、缓冲区列表：切换、关闭、彻底抹掉

```vim
:ls             " 列出 buffer；%a 当前，# 交替，h 隐藏，+ 已修改
:ls!            " 连 unlisted buffer（help、terminal 等）一起看
:b 3            " 切到 3 号 buffer
:bn / :bp       " 下一个 / 上一个
:b#             " 切到交替 buffer
:bfirst / :blast
:bunload        " 卸载内容，但保留在 buffer 列表里
:bd             " bdelete：从列表移除并卸载
:bw             " bwipeout：连 buffer 的局部状态一起抹掉
```

Neovim 默认 `'hidden'` 开启（`-u NONE` 下 `:set hidden?` 也是 `hidden`，实测于 0.12.0），所以
编辑新文件时，之前有未保存修改的 buffer 会留在后台，而不会强迫你先写盘。这是好事，但也意味着
`:q` 退出当前窗口不等于"退出所有未保存内容"；真正退出用 `:qa` / `:q!` / `:wqa` 时看清楚。

`:bd` 与 `:bw` 的差别值得记：

- `:bd` 后 buffer 编号可能保留/复用，buffer 仍然"存在过"；如果该 buffer 有未保存修改，默认会报错，
  用 `:bd!` 强制丢弃。
- `:bw` 会把这个 buffer 的 marks、局部选项、undo 历史等清干净，适合临时 buffer、终端 buffer、
  或者确实想"当作没打开过"的场景。
- `:bunload` 只是把文本内容卸载，列表项还在，`:b N` 可以重新加载。

<details markdown="1">
<summary>English</summary>

`:ls` lists buffers (`%a` current, `#` alternate, `h` hidden, `+` modified). Switch with `:b N`, `:bn`/`:bp`, `:b#`, `:bfirst`/`:blast`. `:bunload` frees the text but keeps the list entry; `:bd` removes the buffer from the list; `:bw` wipes the buffer and its local state. Neovim has `'hidden'` on by default, so modified buffers stay in the background when you edit another file.

</details>

## 要做什么

| 场景 | 动作 |
| --- | --- |
| 空 `nvim` 写完字要保存 | `:w notes.md`，或 `:saveas ~/notes.md` |
| 打开一个还没创建的文件 | `nvim new.md`，写完后直接 `:w` |
| 只想在已修改时写盘（脚本里） | 用 `:update`，别用 `:w` |
| 覆盖已有目标 | 确认后 `:w! path` / `:saveas! path` |
| 文件是 root 的 | 先 `:w !sudo tee % > /dev/null` 再 `:e!`；长期用 `sudo -e` |
| 出现 swap 警告 | 先确认没有另一个 nvim 在编辑；需要恢复用 `nvim -r file` |
| `:w` 报 E45 | `:set noreadonly` 或 `:w!`；若随后报 E212，是文件系统权限 |
| 想彻底丢弃当前 buffer 的改动 | `:e!`（重载）或 `:bd!`（丢弃并移除） |

<details markdown="1">
<summary>English</summary>

| Case | Action |
| --- | --- |
| Save text typed in an empty `nvim` | `:w notes.md` or `:saveas ~/notes.md` |
| Open a file that does not exist yet | `nvim new.md`, then `:w` |
| Write only when modified (scripts) | `:update` instead of `:w` |
| Overwrite an existing target | After confirming: `:w! path` / `:saveas! path` |
| File owned by root | `:w !sudo tee % > /dev/null` then `:e!`; prefer `sudo -e` |
| Swap-file warning | Confirm no other nvim is editing; recover with `nvim -r file` |
| E45 on save | `:set noreadonly` or `:w!`; if E212 follows, it is permissions |
| Discard changes in the current buffer | `:e!` (reload) or `:bd!` (discard and remove) |

</details>

## 参考

- `:help windows`、`:help buffers`、`:help :w`、`:help :saveas`、`:help filename-modifiers`
- [Neovim docs: editing](https://neovim.io/doc/user/editing.html)（访问 2026-12-18）
- [Neovim docs: options](https://neovim.io/doc/user/options.html)（`hidden`、`swapfile`、`modifiable`、`readonly`，访问 2026-12-18）
