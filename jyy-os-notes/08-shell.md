# 08 · (Aside) 终端和 UNIX Shell

**一句话：** 从打字机继承来的终端只负责传字节，把 Ctrl-C 变成信号、把管道变成进程，全靠内核和 shell 编程语言。

> 视频：[08 (Aside) - 终端和 UNIX Shell](https://www.bilibili.com/video/BV1nQXsBuEUz/)
> 讲义：[lect8.md](https://jyywiki.cn/OS/2026/lect8.md)
> 专栏：[jyy 操作系统原理 2026](/learning/jyy-os/)

## TL;DR

- 这一讲是 **Aside（旁听）讲**，不在主线虚拟化叙事里，作用是解释“你天天用的东西是怎么被设计出来的”。讲义标题里写的是“终端和 UNIX Shell”。
- 终端的很多东西是打字机遗产：QWERTY 是 1860s 为降低打字速度设计的；`\r`（CR，回车）把打印头移回行首，`\n`（LF，换行）把纸往上移一行；`\t`（Tab）跳到下一个 tabstop；Backspace 是往回退一格再打一个“-”杠掉。
- VT100（DEC，1978）是里程碑：继承 `putchar`，首个完整实现 ANSI Escape Sequence，定下 80 × 24 的字符布局，成为事实标准。
- 伪终端（pseudo terminal）是一对管道：主设备接终端模拟器，从设备接 shell；`/dev/ptmx` 用来创建，大家看到的 `/dev/pts/0` 就是这么来的。
- `read(STDIN_FILENO, ...)` 不会立刻返回按键，还能做行编辑——这**完全是操作系统的行为**，终端驱动在内核里模拟出了一个编辑器。
- Ctrl-C 是字节 0x03（ETX），Ctrl-D 是 0x04（EOT）；内核收到后向前台进程组的所有进程发信号，这就引出 session、进程组和 job control。
- UNIX Shell 是一门基于文本替换的极简编程语言，只支持字符串；它把命令翻译成 `open`、`dup`、`pipe`、`fork`、`execve`、`waitpid`。

## 1. 从键盘到终端

讲义开头讲历史，落点却是每个字节的来历。“键盘”最早能追到公元前 3 世纪的水压管风琴，1500s 出现击奏弦鸣乐器的前身，然后是打字机：按键储能、松开时擒纵机构带着字车走一个字符的距离。QWERTY（1860s）是为了**降低**打字速度设计的。

打字机留给计算机的遗产比想象中多：

| 遗产 | 来历 |
| --- | --- |
| Shift / Caps Lock | 使字锤或字模上移一段，切换字符集 |
| `\r` CR | Carriage Return，把打印头移回行首 |
| `\n` LF | Line Feed，把纸向上移动一行 |
| Space / Backspace | 移动 ∓1 个位置，退格再打一个“-”杠掉 |
| `\t` Tab | 移动到下一个 tabstop，实现垂直对齐，所以叫“制表符” |

`print('Hel\rlo')` 就只剩 `llo`——`\r` 回去了，后面的字符盖住前面。UNIX 的 `\n` 在终端上同时产生 CR 和 LF 的效果。

电气化之后是电传打字机（teletypewriter），为发电报设计，收发两端同时打印；Telex（teleprinter exchange）在 1920s 就出现了，早于计算机，用 5 位的 Baudot Code。它很自然地也能接到计算机上。

真正的里程碑是 **VT100**（DEC，1978）：从打字机继承而来的核心功能就是 `putchar`——程序只管往外写字符，怎么显示由终端负责。它是首个完整实现 ANSI Escape Sequence 的终端，80 × 24 的布局成为标准。有了 Unicode 之后，`▁▂▃▄▅▆▇█` 这类字符还能拼出 Powerline 状态栏。

终端作为输入设备时很像打字机：按 Shift 本身没有任何数据送入计算机，只有 Shift + 字母才真正触发。原始字节流程序可以读到（终端可以关回显 echo off）。所有按键都编码在 ASCII 表里，不在表里的用 Escape Code。

### 关键代码 / 命令

```bash
$ python3 -m textual   # 一个 Text (Terminal) User Interface 演示

$ stty -a              # 看按键绑定：intr = ^C, eof = ^D, susp = ^Z
$ cat                   # 终端驱动在 read 返回前就完成了行编辑
```

`stty -a` 输出里的 `intr = ^C`、`eof = ^D`、`susp = ^Z` 就是内核终端驱动认识的按键，改它们不需要改任何程序。

## 2. 伪终端和终端模拟器

真实的终端设备只有那么多，但你可以开任意多个终端窗口。机制是伪终端：

- 一对“管道”提供双向通信通道；
- **主设备（PTY master）**连接到终端模拟器；
- **从设备（PTY slave）**连接到 shell 或其他程序。

创建新的 pseudo terminal 用 `/dev/ptmx`，从中拿到的从设备就是 `/dev/pts/0`、`/dev/pts/1`。所以“终端窗口”不过是：模拟器持有 master，shell 的 stdin/stdout/stderr 全指向 slave。

一个有趣的应用：`ttyrec`/`ttyplay` 只需记录所有流出 pty 的字符和时间戳，就能把 minitty 改成录屏器——终端的全部语义就是“字节流 + 时间”。VT200 时代的 Sixel（six pixel）用一个字符编码 6 × 1 的 Yes/No 点阵，颜色靠调色板控制，今天的 Kitty、Windows Terminal 等大多支持。

## 3. 终端与操作系统：Ctrl-C 到底发生了什么

用户登录的起点有两类：系统启动时内核 → init → getty；远程登录时 sshd → fork → openpty。两条路都会让 stdin/stdout/stderr 指向分配的终端，并创建一个 session，关联到控制终端（controlling tty）。`login` 程序用来建立新 session，但 session 其实不是 login 创建的，login 只是继承。

真正值得追问的是 TUI（Text/Terminal User Interface）——它是多进程的，`python3 -m textual` 起来之后，和 Windows 的窗口管理器没有本质区别。那么 **Ctrl-C 是如何关闭程序的？**

终端的回答是“我就是个 typewriter，我不管”：它只管传字符。Ctrl-C 是 End of Text（ETX，0x03），Ctrl-D 是 End of Transmission（EOT，0x04）。但**操作系统**收到了这个字符，就可以对“当前”的进程采取行动。

于是需要一个“当前进程”的概念：

**信号机制**。`signal` 注册处理程序，`kill` 中断程序执行强行跳到处理程序——所以可以写出 Ctrl-C 退不出的程序。今天用 `sigaction`。即便是终止信号，也能执行清理代码再退出。

**信号发给谁**。这是麻烦的地方：进程构成一棵树，有的在前台有的在后台，一个进程可以同时打开多个终端。答案分两层编号：

| 层级 | ID | 规则 |
| --- | --- | --- |
| 大分组 | Session ID | 子进程继承父进程的 Session ID；一个 Session 关联一个控制终端；Leader 退出时全体收到 SIGHUP |
| 小分组 | Process Group ID | 一个 Session 里只能有一个前台进程组；内核收到 Ctrl-C，向前台进程组的**所有进程**发送 |

API 有 `setsid`/`getsid`（`setsid` 会脱离 controlling terminal）、`setpgid`/`getpgid`、`tcsetpgrp`/`tcgetpgrp`，讲义的评价是“太不优雅”“迷惑 API”。再加上 uid、effective uid、saved uid 三套身份，[Setuid Demystified](https://www.usenix.org/conference/11th-usenix-security-symposium/setuid-demystified) 的结论是任何软件都很难逃脱千疮百孔的设计。

### Job Control

有了“一个前台进程组”，就能做出类似窗口管理器的效果：

- “最小化” = `Ctrl-Z`（SIGTSTP），默认行为是暂停进程，收到 SIGCONT 后恢复；
- “切换” = `fg`/`bg`，底层是 `tcsetpgrp`。

为了这几个“窗口栏按钮”大费周章，还不如用 Sway/tmux 管理多个 pty、选择性绘制在终端上：发明 session/进程组的时候还没有 pty。但它是 POSIX 的一部分，只能背着。

回头看不难发现，我们其实不需要“把进程绑定到设备”：管理程序（tmux、GNOME）自己模拟就行，Window Manager 只需要“进程组”这一个概念——关窗口就全杀掉。Android 走得更远：每个 app 是不同的用户，强行终止就是杀掉属于这个用户的所有进程；Snap 用 AppArmor + seccomp + namespaces 把程序关进沙箱。

## 4. UNIX Shell：一门基于文本替换的编程语言

UNIX 哲学那三句话背后是有语言支撑的：**Shell 是一门只有字符串类型的极简编程语言**。算术运算？不支持，但可以 `expr 1 + 2`。

它的全部工作是“把**命令**翻译成**系统调用**”：

| 语法 | 翻译成 |
| --- | --- |
| `cmd > file < file 2> /dev/null` | `open` + `dup2` |
| `cmd1 \| cmd2` | `pipe` + `fork` |
| `cmd1; cmd2`、`cmd1 && cmd2`、`cmd1 \|\| cmd2` | 顺序 `waitpid` + 按 status 决定是否继续 |
| `$()`、`<()` | 命令替换 / 进程替换，还是 fork + pipe |

重定向的实现完全利用“子进程继承 fd”这个特性：父进程先把文件打开好，子进程里再腾挪到 0 和 1。

```c
int fd_in  = open(..., O_RDONLY | O_CLOEXEC);
int fd_out = open(..., O_WRONLY | O_CLOEXEC);
int pid = fork();
if (pid == 0) {
  dup2(fd_in, 0);
  dup2(fd_out, 1);
  execve(...);
} else {
  close(fd_in);
  close(fd_out);
  waitpid(pid, &status, 0);
}
```

`dup2(old, new)` 让 `new` 也指向 `old` 那个打开文件描述，于是 `execve` 之后的新程序看到的就是重定向好的 0 和 1。`man sh` 里 dash 的自述：shell 从文件或终端读行、解释并执行其他命令，用户登录时跑的就是它。

代价实在：

- 设计被 1970s 的算力、算法和工程能力束缚，后人只好将错就错（PowerShell 好用但没人用）；
- 优先级含糊：`ls > a.txt | cat` 到底谁先，bash 和 zsh 行为不同，所以脚本要写 `#!/bin/bash` 甚至 `#!/bin/sh` 保兼容；
- 文本数据“责任自负”，空格就是灾难。

还有那个经典例子：

```bash
$ echo hello > /etc/a.txt
bash: /etc/a.txt: Permission denied
$ sudo echo hello > /etc/a.txt
bash: /etc/a.txt: Permission denied
```

因为重定向是 **shell** 做的，`sudo` 只提升了 `echo` 的权限，shell 自己仍然是普通用户。

最后是 xv6 风格的 **zero-dependency UNIX Shell**：`-ffreestanding` 编译、`ld` 链接，零库函数依赖，完全基于系统调用。支持重定向和管道（`ls > a.txt`、`ls | wc -l`）、后台执行（`ls &`）、命令组合（`(echo a ; echo b) | wc -l`），真正体现了“shell 是 kernel 之外的壳”。配套机制是 Shebang：`#!` 开头的文件会让内核调用第一行指定的命令，并把脚本路径作为参数传入。

## 自测

1. Ctrl-C 是谁处理的？为什么有些程序 Ctrl-C 杀不掉？
   <details><summary>答案</summary>

   终端只负责把 0x03（ETX）送进内核，动作由内核完成：内核向前台进程组的所有进程发送 SIGINT。程序可以用 `signal`/`sigaction` 注册 SIGINT 的处理函数，处理函数返回后继续执行，所以能“杀不掉”；只有默认行为（终止进程）才会退出。

   </details>

2. 为什么内核需要一个“进程组”的概念，光有 session 不够吗？
   <details><summary>答案</summary>

   session 是“一次登录”的大分组，一个 session 只能有一个控制终端，但里面可能同时有前台任务和多个后台任务。Ctrl-C 只能影响前台那一组，所以需要更小的分组：进程组，并且规定一个 session 里只有一个前台进程组。`tcsetpgrp` 用来切换谁在前台。

   </details>

3. 伪终端的 master 和 slave 分别接谁？`/dev/pts/0` 来自哪里？
   <details><summary>答案</summary>

   master 接终端模拟器，slave 接 shell 或其他程序；两者是一对双向管道。打开 `/dev/ptmx` 创建一对 pty，内核分配出的从设备节点就是 `/dev/pts/0`、`/dev/pts/1`。

   </details>

4. `cmd > file | cat` 里重定向是哪一步做的？为什么 `sudo echo hello > /etc/a.txt` 会失败？
   <details><summary>答案</summary>

   重定向由 shell 在 `fork` 出的子进程里用 `dup2` 完成，早于 `execve`。`sudo echo ...` 里 shell 先以当前用户身份 `open` 目标文件，此时就被拒绝，`sudo` 还没来得及执行；要成功必须 `sudo sh -c 'echo hello > /etc/a.txt'`，让 root 的 shell 去做重定向。

   </details>

5. Shell 是怎么实现管道的？涉及哪些系统调用？
   <details><summary>答案</summary>

   `pipe()` 创建一对 fd，然后 fork 两次（或用同一个 fork 加 `dup2`）：把写端 `dup2` 到前一个命令的 stdout，把读端 `dup2` 到后一个命令的 stdin，各自 `execve`，父进程关掉多余 fd 并 `waitpid` 收两个子进程。涉及 `pipe`、`fork`、`dup2`、`close`、`execve`、`waitpid`。

   </details>

## 与实验 / 前后讲的关系

- 这一讲是 **Aside 旁听讲**（讲义标题就是“(Aside)”），主线仍是虚拟化；但它把 07 讲的文件描述符用到了极致：终端是文件、pty 是文件、重定向就是 `dup2`。
- 07 讲的 `fork` 共享 offset、`O_CLOEXEC`，在这里变成了 shell 实现重定向和管道的具体手法；`execve` 不改变打开的文件正是重定向能成立的前提。
- 09/10 讲转向 C 标准库——shell 是“直接在系统调用上写应用”的极端例子，正好对照 libc 这层抽象。
- 与 lab：本讲不直接对应某个 M，但 M2/M3 里的管道、`dup2`、进程组与信号会反复用到这里的机制。