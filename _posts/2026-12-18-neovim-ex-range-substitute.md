---
title: "Neovim Ex 范围与替换进阶：从 :s 到 \\zs、submatch 与外部过滤器"
date: 2026-12-18 09:32:00 -0600
categories: [neovim, ex]
tags: [neovim, ex-commands, regex, substitute, vim-regex, filters]
description: >-
  替换命令的威力一半在 :s，另一半在范围与匹配边界。本文按范围语法、:s flags、\\v / \\zs / \\ze / 环视、
  \\=submatch 表达式替换、外部 shell 过滤器的顺序，给出每个语法能做什么和最容易写错的地方，
  所有例子在 Neovim 0.12.0 上验证。
---

> 版本基线：**Neovim 0.12.0**（2026-12-18，`-u NONE` 实测）。
> 参考：`:help cmdline-ranges`、`:help :s`、`:help pattern`、`:help sub-replace-expression`、`:help filter`、
> [Neovim docs: editing](https://neovim.io/doc/user/editing.html)（访问 2026-12-18）。
> 前置：[批量编辑](/posts/neovim-batch-editing/)。
> 专栏导航：[Neovim 高级操作手册](/learning/neovim/)。

Neovim 的正则不是 PCRE，是 **Vim regex**：默认模式下 `(`、`)`、`+`、`?` 都要转义，`\v`（very magic）
可以把它们变回"像 PCRE 一样"的写法。很多人觉得 Neovim 替换"难用"，其实是三件事混在一起：
**范围没写对、pattern 边界没收窄、replacement 还在用字面量**。把这三层分开看，语法就清楚了。

## TL;DR

- 范围：`%` = `1,$`；`.` 当前行，`$` 末行，`'<,'>` 上次视觉选区，`'a,'b` 两个 mark，`/pat/,/pat/` 模式范围。
- `:s` flags：`g` 一行内全部替换、`c` 逐个确认、`e` 无匹配不报错、`i`/`I` 忽略/强制大小写、`n` 只报匹配数。
- `&` 在 replacement 里代表整个匹配；`\1`…`\9` 引用捕获组；`\=submatch(1)` 用表达式动态生成替换文本。
- `\zs` / `\ze` 收窄"到底替换哪一段"：`foo\zsbar` 只匹配 `bar`，不会把前面的 `foo` 吃掉。
- `\v` 打开 very magic；`\V` 打开 very nomagic（几乎全按字面量），替换含 `.` `/` 的文本时省很多转义。
- 整段文本交给外部工具：`:%!sort -u`、`:'<,'>!column -t`、`:.!jq .`；插入命令输出用 `:r !cmd`，
  插入表达式结果用 `:put =expr`。
- 先预览：`:set inccommand=split` 实时看替换结果；或用 `n` flag 数匹配、`c` flag 逐个确认。

<details markdown="1">
<summary>English</summary>

Neovim uses Vim regex, not PCRE. In the default mode, `(`/`)`/`+`/`?` need backslashes; `\v` switches to "very magic" where they behave like PCRE, and `\V` switches to very nomagic (almost everything literal).

- Ranges: `%` = `1,$`; `.` current line, `$` last line, `'<,'>` last visual selection, `'a,'b` marks, `/pat/,/pat/` pattern range.
- `:s` flags: `g` all matches per line, `c` confirm, `e` ignore no-match errors, `i`/`I` ignore/force case, `n` count only.
- In the replacement: `&` is the whole match, `\1`–`\9` are capture groups, `\=submatch(1)` computes the replacement with an expression.
- `\zs` / `\ze` narrow what gets replaced: in `foo\zsbar` only `bar` is matched, so `foo` stays untouched.
- Use `\v` for very magic and `\V` for literal text.
- Filter whole regions through shell tools: `:%!sort -u`, `:'<,'>!column -t`, `:.!jq .`; insert command output with `:r !cmd` and expression results with `:put =expr`.
- Preview first: `:set inccommand=split`, or dry-run with the `n` flag and confirm with `c`.

</details>

## 一、范围：命令作用的行集合

Ex 命令前面可以带一个范围。省略时，多数命令默认作用于当前行（`:s`、`:d`、`:normal`），`:w` 默认整个
buffer，`:g` 默认整个 buffer。常用写法：

| 范围 | 含义 | 例子 |
| --- | --- | --- |
| `:` 不写 | 当前行（取决于命令） | `:s/foo/bar/` |
| `.` | 当前行 | `:.d` |
| `$` | 最后一行 | `:$d` |
| `%` | 所有行，等于 `1,$` | `:%s/foo/bar/g` |
| `1,10` | 第 1 到第 10 行 | `:1,10w out.txt` |
| `2,$` | 第 2 行到末尾 | `:2,$d` |
| `'<,'>` | 上一次视觉选择的起止行 | 视觉模式下按 `:` 自动填入 |
| `'a,'b` | mark a 到 mark b | `:'a,'bnormal! A;` |
| `/start/,/end/` | 从匹配 `start` 的行到匹配 `end` 的行 | `:/def foo/,/^end/d` |
| `.,+3` | 当前行往下 3 行 | `:.,+3s/foo/bar/g` |
| `$-2,$` | 倒数第 3 行到末行 | `:$-2,$d` |

几个补充：

- 单独的数字地址 `:5` 表示把光标移到第 5 行；`:0` 是特殊地址，常配合 `:0r file`（插到第一行前）、
  `:0put ='...'` 使用。
- 模式范围 `:/start/,/end/` 的结束行从**下一行**开始找；如果文件里只有一个 `start` 没有 `end`，
  会一直作用到文件末尾，执行前先用 `/end` 搜一下确认。
- `|` 可以把同一行的多个 Ex 命令串起来，例如 `:%s/foo/bar/ge | update`。注意在 `:g` 里 `|` 属于
  `:g` 反复执行的命令体，例如 `:g/foo/s/foo/bar/ | update` 会对**每个匹配行**执行一次 `update`；
  要"改完整个文件只更新一次"，用 `:%s/.../.../ge | update` 或 `:argdo`/`:cfdo` 的写法。

<details markdown="1">
<summary>English</summary>

Ranges select the lines a command applies to: `%` is `1,$`, `.` is the current line, `$` the last line, `'<,'>` the last visual selection, `'a,'b` a mark range, and `/start/,/end/` a pattern range (the end pattern is searched starting on the next line, so a missing end pattern runs to EOF). `:0` is a special address used by `:0r file` and `:0put`. Pipe commands with `|`, but remember that inside `:g/pat/cmd | cmd2`, both commands run for every matching line; put `| update` after a whole-file `:s` instead.

</details>

## 二、`:s` 命令与 flags

基本形状：

```vim
:[range]s[ubstitute]/{pattern}/{replacement}/{flags}
```

分隔符不必是 `/`。替换路径或含 `/` 的文本时换一个分隔符更省事：

```vim
:s#/usr/local/bin#/opt/bin#g
:s|foo|bar|g
```

常用 flags：

| flag | 作用 |
| --- | --- |
| `g` | 一行内的所有匹配都替换；不加只替换每行第一个 |
| `c` | 每个匹配都确认：`y` 是、`n` 否、`a` 全部、`q` 退出、`l` 只改这一个然后退出 |
| `e` | 没匹配时不报 `E486`，批量脚本里必加 |
| `i` | 忽略大小写（仅本次） |
| `I` | 强制区分大小写（仅本次） |
| `n` | 只报告匹配数量，不修改文本 |
| `&` | 沿用上一次替换的 flags（例：`:s/foo/bar/&`） |
| `#` | 在替换结果行上显示行号（不修改文本） |

重复上一次替换：

| 命令 | 作用 |
| --- | --- |
| `:&` | 在当前行重复上一次 `:s` |
| `:&&` | 在当前行重复上一次 `:s`，并带上原来的 flags |
| `g&` | 在整个文件重复上一次 `:s`（常用：先 `:s/foo/bar/` 试一行，再 `g&` 全文件） |
| `@:` | 重复上一次 Ex 命令（不只是替换） |
| `.` | 重复上一次普通模式修改（配合 `:` 等） |

例子：

```vim
" 先在第一行试一次（不加 g）
:s/foo/bar/
" 满意后对全文件做同样的替换
:g&
" 只数一数有多少行匹配，不修改
:%s/\vfoo/n
" 确认式替换
:%s/foo/bar/gc
```

`\=` 表达式替换和捕获组放在下一节；这里先记住一个容易忽略的点：**`:s` 不写范围只作用当前行**，
`:%s` 才是整个文件；空 pattern（`:s//bar/`）会复用上一次搜索/替换的 pattern，不是"空字符串"。

<details markdown="1">
<summary>English</summary>

`:s` flags: `g` replaces every match on a line, `c` confirms each match (`y`/`n`/`a`/`q`/`l`), `e` suppresses E486 for no matches (essential in batch scripts), `i`/`I` override case sensitivity for this command, `n` reports the match count without editing, and `&` reuses the previous flags. `:&` repeats the last substitute on the current line, `:&&` keeps its flags, and `g&` repeats it across the whole file. `@:` repeats the last Ex command. Remember that `:s` without a range applies only to the current line; an empty pattern reuses the last search pattern.

</details>

## 三、匹配边界：`\v`、`\zs`、`\ze`、环视与 `\V`

### `\v` 与 `\V`

```vim
" 默认（magic）：分组和加号要转义
:%s/\(foo\|bar\)\+/X/g

" very magic：接近日常正则的写法
:%s/\v(foo|bar)+/X/g

" very nomagic：除了 \ 之外几乎都按字面量
:%s/\Va.b/literal/g      " 只匹配字面量 a.b，不匹配 aXb
```

### `\zs` / `\ze`：只替换匹配的一部分

`\zs` 标记"真正匹配从这里开始"，`\ze` 标记"真正匹配到这里结束"。搜索时它们收窄高亮/跳转位置，
替换时它们收窄**被替换的片段**：

```text
原文: one foobar
:s/foo\zsbar/BAZ/g   → one fooBAZ
:s/foo\zebar/BAZ/g   → one BAZbar
```

- `foo\zsbar` 的匹配是 `bar`，所以只把 `bar` 换成 `BAZ`，前面的 `foo` 留下。
- `foo\zebar` 的匹配是 `foo`，所以只把 `foo` 换成 `BAZ`，后面的 `bar` 留下。
- 典型用途：给某个前缀后面的值做替换，比如 `key=\zs[^,]*` 只改值不改键。

### 环视（lookaround）

Vim regex 也支持零宽断言，配合 `\v` 写起来更清楚：

| 语法 | 含义 | 例子 |
| --- | --- | --- |
| `foo\@=` | 后面是 `foo`（正向先行） | `/foo\@=/` |
| `foo\@!` | 后面不是 `foo`（负向先行） | `/foo\@!/` |
| `foo\@<=` | 前面是 `foo`（正向后行） | `/\v(foo)@<=bar/` 匹配 `foobar` 里的 `bar` |
| `foo\@<!` | 前面不是 `foo`（负向后行） | `/\v(foo)@<!bar/` |

同一个例子用环视写：

```vim
:%s/\v(foo)@<=bar/BAZ/g
```

结果和 `foo\zsbar` 一样是 `fooBAZ`。怎么选：**简单固定前缀用 `\zs`，条件依赖前后文时用环视**；
能用 `\zs` 就别用环视，读起来更直白。

<details markdown="1">
<summary>English</summary>

`\v` enables very magic (groups, `+`, `?` work without backslashes); `\V` enables very nomagic so nearly everything is literal, which is handy for text containing dots. `\zs` and `\ze` move the start/end of the actual match: `foo\zsbar` matches only `bar`, so `:s/foo\zsbar/BAZ/g` turns `foobar` into `fooBAZ`; `foo\zebar` matches only `foo`, producing `BAZbar`. Vim regex also has zero-width assertions (`\@=`, `\@!`, `\@<=`, `\@<!`), written compactly with `\v` such as `\v(foo)@<=bar`. Prefer `\zs` for simple fixed prefixes and lookaround only when context on both sides matters.

</details>

## 四、捕获组、`&` 与 `\=submatch()` 表达式替换

replacement 里可用的特殊记号：

| 记号 | 含义 |
| --- | --- |
| `&` | 整个匹配（等价于 `\0`）；`\&` 是字面量 `&` |
| `\1` … `\9` | 第 1–9 个捕获组 |
| `\u` / `\U` | 下一个字符 / 后续字符转大写（直到 `\E`） |
| `\l` / `\L` | 下一个字符 / 后续字符转小写（直到 `\E`） |
| `\E` | 结束 `\U` / `\L` 的大小写转换 |
| `\=expr` | 把后面当成 Vim 表达式求值，用结果作为替换文本 |

```vim
" 给每个单词首字母大写
:%s/\v(\w+)/\u\1/g
" 交换前两个单词
:%s/\v(\w+)\s+(\w+)/\2 \1/g
" 删除行尾空格
:%s/\s\+$//e
" 用表达式把每个单词转大写（submatch(0) 是整个匹配）
:%s/\v(\w+)/\=toupper(submatch(1))/g
```

实测（Neovim 0.12.0）：

```text
hello world foo   -- :%s/\v(\w+)/\u\1/g -->   Hello World Foo
foo bar baz       -- :%s/\v(\w+)\s+(\w+)/\2 \1/g --> bar foo baz
a.b aXb           -- :%s/\Va.b/lit/g --> lit aXb
```

什么时候用 `\=submatch()` 而不是 `\1`：

- 需要对捕获值做计算、查表、条件判断：`\=submatch(1) + 1`、`\=toupper(submatch(1))`。
- 普通的大小写转换、交换位置用 `\1` + `\u` 更短。
- 表达式是 Vimscript，不是 Lua；在 Neovim 里也可以用 `vim.fn` 或 `luaeval`，但通常直接写 Vim 表达式即可。
- 字符串里的换行用 `\r`（replacement 中 `\r` 会插入换行），`\n` 在 replacement 里表示空字符（NUL），
  别搞反；要插入换行用 `\r`。

<details markdown="1">
<summary>English</summary>

In the replacement string, `&` is the whole match (`\&` is a literal ampersand), `\1`–`\9` are capture groups, `\u`/`\U` and `\l`/`\L` change case until `\E`, and `\=expr` evaluates a Vim expression to produce the replacement. Examples: `:%s/\v(\w+)/\u\1/g` capitalizes each word, `:%s/\v(\w+)\s+(\w+)/\2 \1/g` swaps the first two words, and `:%s/\v(\w+)/\=toupper(submatch(1))/g` does the same through an expression. Use `\r` to insert a newline in the replacement; `\n` inserts NUL rather than a newline.

</details>

## 五、把 shell 当过滤器：`:%!cmd`、`:r !cmd`、`:put =`

Ex 命令可以整个 buffer / 选中行喂给外部命令，再把标准输出拿回来替换原文：

| 命令 | 作用 |
| --- | --- |
| `:%!sort -u` | 整个 buffer 排序并去重，输出替换原文本 |
| `:'<,'>!column -t` | 只处理视觉选区 |
| `:.!jq .` | 只处理当前行，格式化 JSON |
| `!{motion}cmd` | 普通模式下按动作选范围后过滤（如 `!ip` 处理当前段落） |
| `:r !date` | 在光标下一行插入命令输出 |
| `:0r !cmd` | 插到第一行前 |
| `:w !wc -l` | 把整个 buffer 作为 stdin 喂给命令（不修改 buffer） |
| `:put =range(1,5)` | 插入表达式结果（每个元素一行） |
| `:put =execute('ls')` | 插入 Ex 命令的文本输出 |

实测：

```text
原文: c / a / b / a
:%!sort -u  → a / b / c
```

注意：

- `:{range}!cmd` 会**用命令输出替换指定行**，输出末尾没有换行时 Neovim 会提示 "filtered" 行数；
  如果命令失败或输出为空，原文本会被清空——先 `u` 可撤销，跑之前最好已保存/提交。
- `:r !cmd` 是读入（insert），不动原文本；`:w !cmd` 是写出（pipe），两者都不需要范围。
- `:put =expr` 会按行插入表达式值；字符串可以用 `join()` 拼成多行，或者 `:put =readfile('file')` 直接插文件内容。
- `:!cmd` 在 Neovim 里会短暂切到终端执行命令，适合一次性 shell 操作；更完整的交互用 `:terminal`
  （见下一篇）。

<details markdown="1">
<summary>English</summary>

Pipe a region through a shell command and replace it with the output: `:%!sort -u` sorts and deduplicates the whole buffer, `:'<,'>!column -t` filters only the visual selection, and `:.!jq .` filters the current line. `:r !cmd` inserts command output below the cursor, `:0r !cmd` at the top, and `:w !cmd` pipes the buffer to a command without modifying it. `:put =range(1,5)` inserts expression results one per line. Remember that a filter replaces the selected lines with stdout; an empty or failed command can wipe them, so undo (`u`) and save/commit first.

</details>

## 六、先预览再落盘：`inccommand` 与试运行

替换最怕"看着对，跑完发现错了"。Neovim 有两个内置的预览/试运行手段：

```vim
:set inccommand=split        " 输入 :s 时实时分屏预览；0.12 默认是 nosplit（当前窗口预览）
:%s/foo/bar/gn               " 只数匹配，不改
:%s/foo/bar/gc               " 逐个确认
:g/foo/                      " 先列出所有匹配行
:keeppatterns %s/foo/bar/g   " 替换但不覆盖上一次搜索寄存器 @/
```

推荐流程：

1. `:set inccommand=split`，在命令行里敲 `:%s/.../.../g`，看预览是否符合预期。
2. 不确定匹配数量或边界时，加 `n` flag 或先 `:g/pat/` 空跑。
3. 需要逐个确认用 `c` flag；脚本/批量里用 `e` 防止无匹配中断（见上一篇）。
4. 跑完用 `git diff` 或 `:w` 后检查，必要时 `u` / `:earlier` 回滚。

> 小坑：`:s` 会更新上一次搜索寄存器 `@/`，从而影响后续的 `n`、`&` 和 `//`。想保持原来的搜索模式，
> 在命令前加 `:keeppatterns`。

<details markdown="1">
<summary>English</summary>

Set `:set inccommand=split` to preview substitutions live in a split while typing the command. Dry-run with the `n` flag (`:%s/foo/bar/gn`), list matches first with `:g/foo/`, or confirm each replacement with `c`. Use `e` in batch contexts so a non-matching file does not abort the loop. After the replacement, check `git diff` and keep `u` / `:earlier` ready. Remember `:s` updates the last search register `@/`; prefix with `:keeppatterns` to avoid changing it.

</details>

## 要做什么

| 场景 | 命令 |
| --- | --- |
| 整个文件替换 | `:%s/foo/bar/ge` |
| 只替换当前行 | `:s/foo/bar/g` |
| 只替换某个前缀之后的部分 | `:%s/key=\zs[^,]*/value/g` |
| 大写每个单词首字母 | `:%s/\v(\w+)/\u\1/g` |
| 用表达式生成替换文本 | `:%s/\v(\w+)/\=toupper(submatch(1))/g` |
| 整个文件排序去重 | `:%!sort -u` |
| 只过滤选中的行 | `:'<,'>!column -t` |
| 插入命令/表达式输出 | `:r !date`、`:put =range(1,5)` |
| 先看匹配数量 | `:%s/foo/bar/gn` |

<details markdown="1">
<summary>English</summary>

| Case | Command |
| --- | --- |
| Replace in the whole file | `:%s/foo/bar/ge` |
| Replace on the current line only | `:s/foo/bar/g` |
| Replace only the part after a prefix | `:%s/key=\zs[^,]*/value/g` |
| Capitalize each word | `:%s/\v(\w+)/\u\1/g` |
| Compute replacement with an expression | `:%s/\v(\w+)/\=toupper(submatch(1))/g` |
| Sort and deduplicate the file | `:%!sort -u` |
| Filter selected lines | `:'<,'>!column -t` |
| Insert command/expression output | `:r !date`, `:put =range(1,5)` |
| Count matches first | `:%s/foo/bar/gn` |

</details>

## 参考

- `:help cmdline-ranges`、`:help :s`、`:help :s_flags`、`:help pattern`、`:help sub-replace-expression`
- `:help :global`、`:help :normal`、`:help filter`、`:help :put`
- [Neovim docs: editing](https://neovim.io/doc/user/editing.html)（访问 2026-12-18）
- [Neovim docs: change](https://neovim.io/doc/user/change.html)（访问 2026-12-18）
