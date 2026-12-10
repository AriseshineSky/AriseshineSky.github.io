---
title: suckless 与小工具
icon: fas fa-feather
blurb: suckless 的"少写代码"落到具体取舍上，就是 sbase/ubase 这类基础命令、mksh 当 /bin/sh、musl 当 libc、one true awk 当 awk。三篇分别把 mksh R59c、musl 1.2.6、one true awk 20261106 在本机编译、跑起来、量出数字。
order: 35
group: systems
---

suckless 不是一个软件，是一套取舍。官网的哲学页把话说得很直：**simplicity, clarity and
frugality**，目标读者是"有经验的用户"，方法是把功能砍到能维护为止。这套取舍的产物不止 dwm / st /
dmenu，还有一整个 userspace：`core.suckless.org` 里的 sbase、ubase、sinit。

但 core 自己并不提供 shell、libc 和 awk——它在页面上列了三个"外部件"：

> Useful external components
> mksh
> musl libc
> one true awk

这三件就是本专栏的主题。它们不属于 suckless.org 的代码仓库，却和它共享同一组判断：**单文件能读懂、
构建不用 autoconf、行为按 POSIX 而不是按"我们家的扩展"**。三篇各自编译、跑测试、量体积，所有数字都能
在本机复现（`/tmp/suckless/`）。

<details markdown="1">
<summary>English</summary>

suckless is not one piece of software, it is a set of trade-offs. The philosophy page states them
plainly: *simplicity, clarity and frugality*, aimed at experienced users, achieved by cutting until
what remains is maintainable. The output is more than dwm, st and dmenu: `core.suckless.org` also
ships a userspace — sbase, ubase, sinit.

The core does not provide a shell, a libc or an awk; it lists three "useful external components":
mksh, musl libc, and one true awk. Those three are this column. They live outside suckless.org's
repositories but share its judgements: readable in one sitting, no autoconf, behaviour defined by
POSIX rather than by vendor extensions. Each post builds, tests and measures the real thing, and
every number is reproducible from `/tmp/suckless/`.

</details>

## core 里有什么

suckless core 是"一个能替换掉 busybox 的 userspace 底座"，按功能分几块：

| 项目 | 作用 | 特征 |
| --- | --- | --- |
| [sbase](https://core.suckless.org/sbase/) | 基础 Unix 命令（`ls`、`cat`、`grep`、`sort`…） | 每个命令一个 `.c`，共享少量辅助代码 |
| [ubase](https://core.suckless.org/ubase/) | sbase 之外的小工具（`chroot`、`mount`、`su`…） | 同上，缺什么补什么 |
| [sinit](https://core.suckless.org/sinit/) | PID 1 | 单文件实现，没有 runlevel |
| [sdhcp](https://core.suckless.org/sdhcp/) | DHCP 客户端 | 单文件 |
| [smdev](https://core.suckless.org/smdev/) | 设备节点管理（mdev 的小替代） | 单文件 |
| [svc](https://core.suckless.org/svc/)、[nldev](https://core.suckless.org/nldev/) | 服务控制、netlink 设备 | 单文件 |

它们共享同一套构建模型：`config.h` 写配置（宏，不是命令行参数）+ 一个手写 `Makefile` + 用 patch
当插件系统。suckless 的 FAQ 直接回答了"为什么不用 autoconf"——引了三篇批评 autotools 的文章。这套模型
的代价是**你要会读 C 和 Makefile**，收益是 `make` 之后没有任何魔法。

<details markdown="1">
<summary>English</summary>

suckless core is a userspace foundation that can replace busybox, split by job: sbase (basic Unix
commands, one `.c` per tool over a shared `libutil`), ubase (the rest: `chroot`, `mount`, `su`…),
sinit (PID 1 in one file, no runlevels), sdhcp (single-file DHCP client), smdev (device nodes),
svc and nldev.

They share one build model: configuration in `config.h` as macros (not flags), a hand-written
`Makefile`, and patches as the extension mechanism. The FAQ answers "why not autoconf" by linking
three critiques of autotools. The cost is that you must read C and Makefiles; the benefit is that
nothing happens behind `make`.

</details>

## 三件套与本机数字

| | mksh | musl libc | one true awk |
| --- | --- | --- | --- |
| 角色 | `/bin/sh`（POSIX + ksh 子集） | C 标准库 | `awk` |
| 对照版本 | R59c（tarball `mksh_59c`） | 1.2.6 | 20261106 |
| 上游 | MirBSD / `mirabilos/mksh-cvs2git` | musl.libc.org | `onetrueawk/awk` |
| 本机编译 | `sh Build.sh -r`，11 s | `./configure && make -j`，4.5 s | `make`，数秒 |
| 产物 | `mksh` 349 640 B | `libc.so` 826 768 B | `a.out` 468 936 B |
| 回归测试 | `./test.sh`：533 通过 / 35 失败 | `make` 无独立测试套件 | `make test`：通过 |
| 许可 | MirOS（类 MIT） | MIT | MIT 类（Lucent） |

（数字都在 2026-12-10 的 `x86_64-linux`、`gcc 16.2.1` 上量的，命令见各篇。）

<details markdown="1">
<summary>English</summary>

| | mksh | musl libc | one true awk |
| --- | --- | --- | --- |
| Role | `/bin/sh` (POSIX + ksh subset) | C standard library | `awk` |
| Version here | R59c (tarball `mksh_59c`) | 1.2.6 | 20261106 |
| Upstream | MirBSD / `mirabilos/mksh-cvs2git` | musl.libc.org | `onetrueawk/awk` |
| Build here | `sh Build.sh -r`, 11 s | `./configure && make -j`, 4.5 s | `make`, seconds |
| Artefact | `mksh`, 349,640 B | `libc.so`, 826,768 B | `a.out`, 468,936 B |
| Regression | `./test.sh`: 533 pass / 35 fail | no separate suite | `make test`: passes |
| Licence | MirOS (MIT-like) | MIT | Lucent (MIT-like) |

Measured on 2026-12-10, x86_64-linux, gcc 16.2.1; commands in each post.

</details>

## 分章

| 篇 | 一句话 | 你会拿到的 |
| --- | --- | --- |
| [mksh R59c：pdksh 的后代，Android 的 /bin/sh](/posts/mksh-r59c-pdksh-successor/) | ksh 家族里最轻的那支，`Build.sh` 一条命令编完 | 数组、`${x//a/b}`、`[[ ]]`、`pipefail` 的实测；bash/ksh93 语法在它这里会怎么坏 |
| [musl libc 1.2.6：826 KB 的 libc](/posts/musl-1-2-6-static-first-libc/) | 静态优先、MIT，Alpine 的默认；`make install --prefix` 有个真坑 | `musl-gcc` 编动态/静态程序的数字；非 `/lib` prefix 下 loader 找不到的三种解法 |
| [one true awk 20261106：UTF-8 与 CSV 之后](/posts/one-true-awk-20261106/) | BWK 的 awk，2024 年后按 code point 计长度、加了 `--csv` | 与 gawk 的边界表；CSV/UTF-8 实测；`make` 只产出 `a.out` |

## 怎么读这个专栏

1. **先看哲学页再动手**。suckless 的取舍不是"省资源"那么简单，它把"读代码的人"当成第一用户；
   不理解这一点，`config.h` 和 patch 会显得只是复古。
2. **每篇都先编译**。三件套的文档很少，`README` 加 manpage 就没了；能编译就有一半答案。
3. **数字要自己量**。体积、启动时间、测试通过数都跟你机器相关；本篇给的是方法和一次基准，
   不是标准答案。

<details markdown="1">
<summary>English</summary>

1. **Read the philosophy first.** The trade-off is not merely "save resources"; it treats the reader
   of the code as the first user. Without that, `config.h` and patches look like nostalgia.
2. **Build before you read further.** Documentation for these three is thin — a README and a
   manpage; being able to compile is half the answer.
3. **Measure your own numbers.** Size, startup time and test counts are machine-specific. These
   posts give a method and one baseline, not a standard answer.

</details>

## 参考

- [suckless.org](https://suckless.org/) · [philosophy](https://suckless.org/philosophy/) · [FAQ](https://suckless.org/faq/)
- [core.suckless.org](https://core.suckless.org/)（外部件列表就在这一页）
- 三篇各自的素材与源码版本见文内声明