---
title: "mksh R59c：pdksh 的后代，Android 的 /bin/sh"
date: 2026-12-10 15:00:00 +0800
categories: [suckless, shell]
tags: [suckless, shell, mksh, ksh, posix, android, build]
description: >-
  mksh 是 pdksh 的后代，代码量与 ksh93 不在一个量级，却是 Android 的 /system/bin/sh。
  这篇在本机把 R59c 编译一遍（Build.sh 11 秒，349 640 B），跑完 533 条回归用例，实测它比 POSIX sh
  多出的数组、`${x//a/b}`、`pipefail`，以及 bash/ksh93 语法在它这里失败的具体样子。
---

> 素材：[mksh 官网](https://www.mirbsd.org/mksh.htm)（R59c）· Debian `mksh` 包描述 ·
> [AOSP `external/mksh`](https://android.googlesource.com/platform/external/mksh/)。
> 本机：`x86_64-linux`、`gcc 16.2.1`、tarball `mksh_59c.orig.tar.gz`
> （sha256 `77ae1665a337f1c48c61d6b961db3e52119b38e58884d1c89684af31f87bc506`，442 736 B）。
> 专栏导航：[suckless 与小工具](/learning/suckless/)。

Korn shell 家族有三支常被提起的：AT&T 的 ksh93（David Korn 的原始实现，功能最多、体积也最大）、
OpenBSD 的 ksh（pdksh 的延续，随系统走）、以及 mksh。mksh 的出身最"非主流"：它是 **MirBSD** 的
系统 shell，前身是 Public Domain Korn Shell（pdksh），由 Thorsten Glaser（mirabilos）维护。

Debian 的包描述把定位说得很准：

> mksh is the successor of the Public Domain Korn shell (pdksh), a Bourne/POSIX compatible shell
> which is largely similar to the original AT&T Korn Shell (ksh88/ksh93). It includes bug fixes and
> feature improvements, in order to produce a modern, robust shell good for interactive and
> especially script use.

它在现实里最重的角色，是 **Android 的 `/system/bin/sh`**：AOSP 里有一个 `external/mksh` 仓库，
`adb shell` 进去敲的就是它。也就是说，你每次在手机上 `adb shell echo $KSH_VERSION`，拿到的都是
这一支的实现——只不过版本更老。

<details markdown="1">
<summary>English</summary>

Three Korn shells get mentioned: AT&T's ksh93 (feature-rich, large), OpenBSD's ksh (pdksh's
descendant, shipped with the OS), and mksh. mksh has the oddest pedigree: it is **MirBSD**'s system
shell, descended from the Public Domain Korn Shell, maintained by Thorsten Glaser (mirabilos).

Debian's package description nails the positioning: the successor of pdksh, a Bourne/POSIX
compatible shell largely similar to ksh88/ksh93, with bugs fixed and features improved.

Its heaviest real-world job is being **Android's `/system/bin/sh`**: AOSP vendors it as
`external/mksh`, so `adb shell` runs this family (an older revision) on every device.

</details>

## 一、版本、源码与那句 `$KSH_VERSION`

mksh 的版本号和别的项目不太一样：发行包叫 R59c，直接编译出来问它自己，得到的是

```text
$ ./mksh -c 'echo $KSH_VERSION'
@(#)MIRBSD KSH R59 2020/10/31
```

版本串定义在源码里（`sh.h:198`）：

```c
#define MKSH_VERSION "R59 2020/10/31"
```

也就是说 R59c 这个补丁级没有改 `MKSH_VERSION` 的日期串，而 manpage 里写的是 `mksh R59c`
（`mksh.1` 的版本行）。判断"我手上是哪一版"时，别只看 `$KSH_VERSION`，要么看打包版本号，
要么比对 tarball 的 sha256。

R59c 的源码树很朴素：一个 `Build.sh`（手写的 configure 替代品）、一堆 `.c`、`mksh.1` 和
`lksh.1` 两个 manpage、一份 `check.t`（回归用例定义）。没有 `configure.ac`、没有 `Makefile.in`。

<details markdown="1">
<summary>English</summary>

The release is called R59c, but the shell reports `@(#)MIRBSD KSH R59 2020/10/31` — the patch level
did not change the version string, which comes from `sh.h:198`. The manpage says `mksh R59c`. So to
identify a build, look at the package version or the tarball checksum, not only `$KSH_VERSION`.

The tree is plain: `Build.sh` (hand-written configure replacement), `.c` files, two manpages
(`mksh.1`, `lksh.1`), and `check.t` with the regression cases. No `configure.ac`, no
`Makefile.in`.

</details>

## 二、编译：`sh Build.sh -r`

```text
$ tar xf mksh_59c.orig.tar.gz
$ cd mksh
$ sh Build.sh -r
...
$ ls -l mksh
-rwxr-xr-x 1 sky sky 349640 mksh
```

`Build.sh` 的参数就是它的全部配置项：`-r` 是 release 构建，`-g` 是带调试符号的 valgrind 构建，
`-L` 构建 `lksh`（legacy 变体），`-j` 并行，`-v` 只打印版本。上游自己的 CI 用法写在脚本注释里
（`Build.sh:2856`）：

```text
$ (sh Build.sh -r && ./test.sh -f) 2>&1 | tee log
```

本机实测：`sh Build.sh -r` 用了 **11.1 秒**（单核 `-r`，`gcc 16.2.1`）。`gcc` 之外它只依赖
C 库和 `mktemp`、`sed` 这类基础工具，所以交叉编译也只是设 `CC` 和 `TARGET_OS`。

`lksh` 值得单独说一句：`sh Build.sh -L` 生成 349 656 B 的 `lksh`，`$KSH_VERSION` 是
`@(#)LEGACY KSH R59 2020/10/31`。它的存在是为了**老脚本**：lksh 的算术按 POSIX/C 语义走，
数据就是宿主机的 `long`，有符号溢出是未定义行为，取模的符号、负数移位都不指定；mksh 本体则把这些
收窄成定义良好的行为，还多了 rotate 运算符。同一份源码，构建期用 `-L` 切到 legacy 语义。
lksh 的 manpage 把话说得很直：**不要**拿它当交互 shell 或登录 shell，它只用来跑老脚本。

<details markdown="1">
<summary>English</summary>

`Build.sh` is the whole configuration surface: `-r` release, `-g` debug/valgrind, `-L` build `lksh`
(legacy variant), `-j` parallel, `-v` print versions. Upstream's own CI line is in the script
(`Build.sh:2856`): `(sh Build.sh -r && ./test.sh -f) 2>&1 | tee log`.

Measured here: 11.1 seconds, gcc 16.2.1, no other dependencies beyond libc and basic tools, so
cross-compiling is a matter of setting `CC` and `TARGET_OS`.

`lksh` (349,656 B) reports `@(#)LEGACY KSH R59 2020/10/31`. It exists for old scripts: its
arithmetic is POSIX/C, using the host `long`, with signed overflow undefined and the sign of modulo
unspecified; mksh proper narrows those to defined behaviour and adds rotation operators. One source
tree, `-L` at build time switches semantics. The lksh manpage says explicitly: do not use it as an
interactive or login shell.

</details>

## 三、回归测试：533 通过、35 失败，以及为什么

mksh 没有"单元测试框架"，只有一份 `check.t` 和一个把用例喂给 shell 的 `test.sh`：

```text
$ ./test.sh
...
Total failed: 35 (3 ignored) (32 unexpected)
Total passed: 533
```

在这台没有 tty 的机器上跑，失败集中在两类：

```text
FAIL ./check.t:selftest-tty-present
FAIL ./check.t:env-prompt
FAIL ./check.t:history-basic
...
FAIL ./check.t:history-ed-1 (ignored)
```

一类是**历史/行编辑**用例（`history-*`、`history-ed-*`），它们需要真实终端和 `ed`；
另一类是 `env-prompt`、`selftest-tty-present`，需要 `PS1` 展开的条件。这正好说明了一个常被忽略
的事实：**shell 的测试有一半在测"交互"**，而 CI 里的 shell 永远是哑的。

<details markdown="1">
<summary>English</summary>

There is no unit-test framework, just `check.t` and a driver: 533 passed, 35 failed (3 marked
ignored, 32 unexpected) on this machine. The failures cluster: `history-*` and `history-ed-*` need a
real terminal and `ed`; `env-prompt` and `selftest-tty-present` need `PS1` expansion. Half of a
shell's behaviour is interactive, and CI shells are always dumb.

</details>

## 四、装成登录 shell

```bash
# 二进制 + manpage
install -m 755 mksh /usr/local/bin/mksh
install -m 644 mksh.1 /usr/local/share/man/man1/mksh.1

# 让 chsh 接受它
grep -qx /usr/local/bin/mksh /etc/shells || echo /usr/local/bin/mksh | sudo tee -a /etc/shells
chsh -s /usr/local/bin/mksh
```

登录 shell 的启动文件是 `ENV`（不是 `.bashrc`）：mksh 只读 `$ENV`，默认 `~/.mkshrc`。
源码树里带了一份 `dot.mkshrc`，它把常见别名、`PS1`、历史、补全都配好，并明确标了
"这是示例，删掉不用的部分"。

要临时试而不要改默认 shell：

```bash
mksh -l                 # 像登录 shell 一样启动
mksh -c 'echo $((1<<10))'
mksh -o posix -c '...'  # POSIX 模式，脚本可移植性检查用
```

<details markdown="1">
<summary>English</summary>

Install the binary and manpage, add it to `/etc/shells`, then `chsh -s`. Startup files: mksh reads
`$ENV` (default `~/.mkshrc`), not `.bashrc`; the tree ships `dot.mkshrc` as a starting point that
you are expected to trim.

To try it without changing your login shell: `mksh -l`, `mksh -c '...'`, or `mksh -o posix -c '...'`
for a portability check.

</details>

## 五、实测：它比 POSIX sh 多出什么

以下每一条都是在本机 `./mksh -c` 里跑出来的输出。

| 能力 | 命令 | 输出 |
| --- | --- | --- |
| 数组 | `set -A arr -- one two; print ${arr[0]} ${arr[1]} ${#arr[@]}` | `one two 2` |
| 模式替换 | `x=abcabc; print ${x//b/X}` | `aXcaXc` |
| 单次替换 | `x=abcabc; print ${x/a/Y}` | `Ybcabc` |
| 前后缀裁剪 | `x=a.b.c; print ${x#*.} ${x##*.} ${x%.*}` | `b.c c a.b` |
| 子串 | `x=abcdef; print ${x:1:2}` | `bc` |
| 算术 | `print $((3*4))`、`((n=n+1))` | `12`、`1` 递增 |
| `[[ ]]` | `[[ -n foo && foo == f* ]] && print yes` | `yes` |
| `pipefail` | `set -o pipefail` 后管道前段失败则整条非 0（`echo $?`） | `1`（默认 `off`） |
| `$RANDOM` | `print $RANDOM` | 每次不同 |
| `print -r` | `print -r -- "a\tb"` | `a\tb`（不解释转义） |
| 函数关键字 | `function f { echo f; }; f` | `f` |
| `&>` 重定向 | `echo hi &>/tmp/x` | 写入文件 |

`set -o` 列出它全部选项（`emacs`/`vi` 编辑模式、`utf8-mode`、`braceexpand`、`allexport`…），
这比"POSIX sh + 几个扩展"要丰富一层：它本质上是个**能当 sh 用的 ksh**。

一个反直觉的点：`typeset -i n=5; n+=1` 得到的是 `51`，不是 `6`——`+=` 在 mksh 里是字符串追加，
即使变量带整数属性。要算术就老老实实写 `((n = n + 1))` 或 `n=$((n + 1))`。

<details markdown="1">
<summary>English</summary>

Everything below was produced by `./mksh -c` on this machine: arrays via `set -A` with
`${arr[0]}`, `${#arr[@]}`; `${x//b/X}`, `${x/a/Y}`, `${x#*.}`, `${x##*.}`, `${x%.*}`; substring
`${x:1:2}`; `$((3*4))` and `((n = n + 1))`; `[[ ]]` with `&&`; `set -o pipefail` (off by default);
`$RANDOM`; `print -r`; `function f { ... }`; `&>`.

`set -o` shows the full option list (emacs/vi editing, `utf8-mode`, `braceexpand`, `allexport`…):
this is a ksh that can pass as sh, not a POSIX shell with a few extensions.

Counter-intuitive: `typeset -i n=5; n+=1` yields `51`, because `+=` appends strings even on integer
variables. Use `((n = n + 1))` or `n=$((n + 1))`.

</details>

## 六、实测：它不做什么

把 bash 或 ksh93 的习惯带到 mksh，会撞在下面这些地方（全部实测）：

| 写法 | 结果 | 说明 |
| --- | --- | --- |
| `${.sh.version}` | `bad substitution` | 这是 ksh93 的变量，mksh 没有 |
| `[[ abc =~ b ]]` | `syntax error: unexpected operator/operand '=~'` | 没有正则匹配运算符 |
| `echo <<<hi` | 输出一个空行 | 没有 herestring（`<<<` 被当成别的语法） |
| `typeset -a x=(a b c)` | `syntax error: unexpected '('` | 数组只能 `set -A x -- a b c` 或逐个赋值 |
| `mksh -c 'mksh ...'` | `inaccessible or not found` | 装到 `PATH` 之前别指望嵌套调用 |
| `--version` | `unknown option` | 版本问 `$KSH_VERSION`，没有长选项 |

这不是缺陷，是"语义边界清楚"的代价：mksh 把 ksh93 里那些**需要额外运行时支持**的特性拒掉了，
换来的好处是二进制小、启动快、行为可预测。

<details markdown="1">
<summary>English</summary>

Bringing bash or ksh93 habits breaks here: `${.sh.version}` is a `bad substitution` (ksh93-only);
`[[ ... =~ ... ]]` is a syntax error (no regex operator); `echo <<<hi` prints an empty line (no
herestrings); `typeset -a x=(a b c)` is a syntax error (use `set -A`); `--version` does not exist
(ask `$KSH_VERSION`).

These are not defects but a boundary: mksh rejects features that need extra runtime support, and
buys a small binary, fast startup and predictable behaviour.

</details>

## 七、启动开销：100 次 `-c :` 的实测

```text
$ time (for i in $(seq 100); do ./mksh -c : ; done)
real 0m0.065s
$ time (for i in $(seq 100); do bash -c : ; done)
real 0m0.101s
```

每次约 0.65 ms 对 1.0 ms（口径：总时间除以 100，含 `fork`/`exec` 与 bash 循环自身开销，
不是 shell 的纯解析时间）。绝对值不重要，比例说明的是定位：脚本里大量短命子 shell 时，
mksh 这类"小解释器"的固定成本更低。

<details markdown="1">
<summary>English</summary>

100 runs of `mksh -c :` took 0.065 s; 100 runs of `bash -c :` took 0.101 s — ~0.65 ms vs ~1.0 ms
per exec, including fork/exec and the loop's own overhead. The ratio, not the absolute number, is
the point: short-lived subshells are cheaper in a small interpreter.

</details>

## 八、什么时候用它

| 场景 | 用不用 | 理由 |
| --- | --- | --- |
| 写要跑在任意 Unix 上的脚本 | 用，配 `-o posix` 验证 | POSIX 子集干净，`set -o posix` 能当检查器 |
| Android / adb 环境 | 必须了解 | `/system/bin/sh` 就是它，写法要按 mksh 而不是 bash |
| 交互式日常用 | 看习惯 | emacs/vi 编辑、补全、历史都有，但没有 bash 的生态 |
| 需要 `[[ =~ ]]`、关联数组、`<<<` | 不用 | 换 bash 或 zsh，别硬凑 |
| 嵌入式/initramfs | 首选之一 | 349 KB、无依赖、`Build.sh` 交叉编译简单 |

<details markdown="1">
<summary>English</summary>

- Portable scripts: yes, with `-o posix` as a checker.
- Android/adb: you must know it — `/system/bin/sh` is this family.
- Interactive daily use: a matter of taste; editing and completion exist, the ecosystem does not.
- Regex `=~`, associative arrays, herestrings: no — use bash or zsh.
- Embedded/initramfs: one of the best choices — 349 KB, no dependencies, trivial cross build.

</details>

## 要做什么

| 场景 | 动作 |
| --- | --- |
| 想先试不换默认 shell | `sh Build.sh -r && ./mksh -l` |
| 当登录 shell | `install -m 755 mksh /usr/local/bin/`、写 `/etc/shells`、`chsh` |
| 配置交互环境 | `ENV=$HOME/.mkshrc`，从 `dot.mkshrc` 删起 |
| 检查脚本可移植性 | `mksh -o posix -n script.sh` |
| 写数组 | `set -A arr -- a b c`；读 `${arr[0]}`、长度 `${#arr[@]}` |
| 做算术 | `((n = n + 1))`，不要 `n+=1` |
| 跑回归 | `./test.sh`；失败先看是不是 tty/history 类 |
| 兼容老脚本 | 编 `lksh`（`sh Build.sh -L`）而不是改脚本 |

<details markdown="1">
<summary>English</summary>

| Case | Action |
| --- | --- |
| Try without changing the login shell | `sh Build.sh -r && ./mksh -l` |
| Make it the login shell | install to `/usr/local/bin`, add to `/etc/shells`, `chsh` |
| Configure interactively | `ENV=$HOME/.mkshrc`, start from `dot.mkshrc` |
| Portability check | `mksh -o posix -n script.sh` |
| Arrays | `set -A arr -- a b c`, read `${arr[0]}`, length `${#arr[@]}` |
| Arithmetic | `((n = n + 1))`, never `n+=1` |
| Regression | `./test.sh`; expect tty/history failures on CI |
| Legacy scripts | build `lksh` (`sh Build.sh -L`) rather than rewriting |

</details>

## 参考

- [mksh 官网（mirbsd.org/mksh.htm）](https://www.mirbsd.org/mksh.htm)，R59c
- Debian 包 `mksh` 59c-44 的描述与 [sources.debian.org](https://sources.debian.org/src/mksh/)
- [AOSP `platform/external/mksh`](https://android.googlesource.com/platform/external/mksh/)（Android 的 `/system/bin/sh`）
- tarball：`mksh_59c.orig.tar.gz`，sha256 `77ae1665a337f1c48c61d6b961db3e52119b38e58884d1c89684af31f87bc506`
- 本机环境：`gcc 16.2.1`、`x86_64-linux`，2026-12-10

<!-- source-index:begin -->

## 源码索引

对照版本：[`mirabilos/mksh-cvs2git@mksh-R59c`](https://github.com/mirabilos/mksh-cvs2git/tree/mksh-R59c)（mksh R59c（Debian 59c orig tarball，KSH_VERSION 仍是 R59 2020/10/31））。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `sh.h` | L198 | [查看](https://github.com/mirabilos/mksh-cvs2git/blob/mksh-R59c/sh.h#L198) |

<!-- source-index:end -->