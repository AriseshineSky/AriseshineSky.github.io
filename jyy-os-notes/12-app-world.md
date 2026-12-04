# 12 · 构建应用生态 (Hacking Day)：从零开始构建 Linux 应用世界

**一句话：** 用一个 initramfs 把内核从“CPU 复位”一路推到 systemd，看清操作系统如何长成应用生态。

> 视频：[12 - 从零开始构建 Linux 应用世界](https://www.bilibili.com/video/BV17JDWBsEMi/)
> 讲义：[lect12.md](https://jyywiki.cn/OS/2026/lect12.md)
> 专栏：[jyy 操作系统原理 2026](/learning/jyy-os/)

## TL;DR

- 上一讲的“链接和加载”本质就是 `execve` 的完整行为：继承 fd 和 signal handler，加载 ELF 与 INTERP 的所有 `PT_LOAD`、`PT_GNU_STACK`、`PT_TLS`，设好栈上的 `argc`/`argv`/`envp`/auxv 和寄存器，再加上 musl 与 `ld-linux.so` 的行为，你就有理解了操作系统一切的基础。
- 操作系统到达的初始状态是确定的：`initramfs` + `/dev/console` + `execve(init)`。所以第一个进程完全可以被我们控制。
- 内核按硬编码的顺序尝试 `/sbin/init`、`/etc/init` 等路径；只要 initramfs 里放一个自己的 init，就能点亮自己的 Linux 世界。
- Busybox 一个二进制提供几百个 utilities（`sh`、`mount`、`mdev`、`init`……），是把“最小世界”变成“可用世界”的关键；真正进入今天的 Linux 世界靠 `pivot_root` 把根挂载点换掉，再交给 systemd。
- 应用生态的载体是包管理器：`.deb` 只是一个压缩包（`control.tar.xz` + `data.tar.xz`），`dpkg` 本身是普通应用程序，装包流程 Preinstall → Unpack → Configure → Triggers → Postinstall 也正是投毒面（postinstall hook）。

## 1. 见证历史：三个操作系统的演化

要理解 `execve` 为什么长这样，得看它怎么来的。Ritchie 在 *Evolution of the UNIX Time Sharing System* 里记录了最早的版本，那时连 `fork()` 都没有：

- Shell 关闭所有打开的文件，然后为 fd 0、1 打开终端文件；
- 从终端读命令行；
- 打开目标文件，把加载器代码复制到内存并执行（相当于今天的 exec）；
- `exit` 会重新加载 shell。

它的 takeaway 不是“早期设计很土”，而是“不要害怕不好，大胆做并持续改进”。

Minix 是另一条线：Minix1（1987）兼容 UNIXv7，也是 Linus 写 Linux 的起点；Minix2（1997）兼容 POSIX 并随书送代码；Minix3（2006）兼容 POSIX/NetBSD、全功能，一度是世界上应用最广的操作系统（因为它跑在 Intel ME 里）。

Linux 诞生于 1991 年 8 月 25 日，Linus 在 `comp.os.minix` 发的那封帖子说得很清楚：

> Hello, everybody out there using minix – I'm doing a (free) operating system (just a hobby, won't be big and professional like gnu) for 386(486) AT clones.

它依赖 Minix 的工具链，运行 GNU gcc、bash。之后的讨论里 Tanenbaum 给出了“官方回应”，觉得它太落后，Linus 不服气，Ken Thompson 也还在回帖。技术侧的里程碑是：Linux 2.0 引入多处理器（但有 Big Kernel Lock，内核不能并行），2.4 才真正并行；2002 年引入 RCU 无锁同步；2003 年 2.6 发布，随云计算起飞。

## 2. 创造世界：initramfs 与第一个进程

先复习“初始状态”的两层含义。

进程的初始状态：`execve(path, argv, envp)` 之后，SP 指向 `[argc, argv, 0, envp, 0, auxv]`，`path` 和 `interp` 被加载到内存，PC 是 interp 的 ELF entry。

计算机系统的初始状态：CPU Reset（手册指定的行为）→ 运行 firmware → firmware 加载操作系统 → 操作系统终究会执行一个 `execve` 启动第一个进程，从此变成“服务提供者”。

于是问题变成：这个“长出”整个操作系统世界的进程在哪里、做了什么？我们能控制它吗？计算机系统的公理是“合理的事情就一定能做到”，而控制 Linux 第一个进程的方法就是 initramfs：

- 它里面可以只有一个 `init` 文件；
- Linux 会按硬编码的路径逐个尝试 `/sbin/init`、`/etc/init` 等；
- 系统启动后 Linux 还会增加 `/dev` 和 `/dev/console`；
- 需要给 stdin/stdout/stderr 一个“地方”，否则 init 一 `printf` 就出问题。

反过来也成立：当前系统的 initramfs 是可以解开的，看看里面有什么，就知道发行版是怎么启动的。

initramfs 并不是我们“看到”的 Linux 世界，它只是启动的第一阶段：加载剩余必要的驱动（磁盘、网卡）、挂载必要文件系统（启动选项类似环境变量，见 `/proc/cmdline` 和 `man 7 bootparam`，根文件系统信息来自 `/etc/fstab`），然后把根文件系统和控制权移交给另一个程序，比如 systemd。

把这个“最小世界”变成能用的世界，靠 BusyBox：

```text
[ [[ acpid adjtimex ar arch arp arping ash awk basename bc blkdiscard
blockdev brctl bunzip2 busybox bzcat bzip2 cal cat chgrp chmod chown
chroot chvt clear cmp cp cpio crond crontab cut date dc dd ...
init insmod ip kill ... mdev mkdir mknod mke2fs mount mv ...
pivot_root poweroff ps pwd reboot rm sed sh sleep ...
switch_root sync tar top touch umount uname vi wget ...
```

记住容器里的 `sh`（ash）、`mdev`（热插拔）、`init`、`mount` 都在这一个二进制里。第二阶段由 `switch_root`/`pivot_root` 触发：

```c
int pivot_root(const char *new_root, const char *put_old);
```

它改变调用进程所在 mount namespace 的根挂载点。真实的 Linux 上，驱动加载、NetworkManager、tty 字体变化……都是 `pivot_root` 之后由 systemd 拉起的；之后可以用 `umount` 把 `put_old` 释放掉。

故事讲完，应用视角的操作系统就清晰了：操作系统 = 对象 + API。所有其他对象（procfs、devfs……）都是系统调用创建和管理的——进程管理 `fork`/`execve`/`exit`/`waitpid`/`getpid`，对象访问 `open`/`close`/`read`/`write`/`pipe`/`mount`/`mkfifo`/`mknod`/`stat`/`socket`，地址空间 `mmap`/`munmap`/`mprotect`/`msync`，加上 `pivot_root`、`chmod`、`chown` 这些机制。Unix → Minix → Linux 走到成熟稳定，精彩的故事就在这层 API 抽象之上继续；在 Linux API 上，没有什么东西是不能做的。

## 3. 应用生态：从软盘到包管理器

是应用生态成就了操作系统的繁荣，厂商和个人开发者每天都在发布新应用，操作系统需要一套核心工具集支撑它们：基本运行库、coreutils、安装工具、系统管理工具。

前互联网时代是 DOS/Windows 3.X/95 的软盘光盘发行，双击安装程序、输入 CD-Key（“破解”简直太容易）。进入互联网时代变成 AppStore、`apt`、`rpm`、PyPI、npm、HuggingFace、ollama。

Debian 是讲义选的样本，它的使命写得很明确：创造自由的操作系统，这里的 free 指软件自由而不是价格。1998 年的 `apt-get install firefox` 是跨时代的 Advanced Packaging Tool，它把“软件供应链”变成了可计算的东西。

一个 `.deb` 就是一个压缩包：

| 成员 | 内容 |
| --- | --- |
| `control.tar.xz` | `control` 文件：Package、Source、Version、Architecture、Maintainer、Depends、Suggests、Section、Priority、Description |
| `data.tar.xz` | 实际文件，按绝对路径展开 |

`dpkg` 可以安装它，而 `dpkg` 自己也只是操作系统上的一个普通应用程序——用系统调用完成“安装”这件事。安装流程是 Preinstall & Unpack → Configure → Triggers → Postinstall。这个流程同时是攻击面：讲义提到 axios（每周下载量超 3 亿次）被投毒，postinstall hook 能偷走你的一切。

AI 时代应用生态还在变：生态的关键是开发者，但“合格”的开发者太少，错误的设计会变成无法维护的泥潭，课程的使命是让人“见识”各种设计。至于 OpenClaw 时代“应用程序”会不会退化成“工具”和“服务”、GUI 会不会消失，讲义留成了开放问题（A2UI、豆包手机、Qwen 应用都是正在发生的实验）。

## 自测

1. 为什么说“编译一个 init 放进 initramfs”就能控制 Linux 的第一个进程？
   <details><summary>答案</summary>

   因为内核启动到某个点必须 `execve` 一个用户态程序，而它没有硬编码某个二进制，只按固定顺序尝试 `/sbin/init`、`/etc/init` 等路径。initramfs 是内核启动时解压到内存里的根文件系统，我们在里面放一个 `init`，内核找到的第一个候选就是它。于是“第一个进程”完全由我们决定。

   </details>

2. initramfs 里的 init 为什么需要 `/dev/console`？没有会怎样？
   <details><summary>答案</summary>

   init 至少要有 stdin/stdout/stderr，否则 `printf`、`read` 都没有落点。内核启动后会创建 `/dev` 和 `/dev/console`，把控制台设备作为 init 的三个标准 fd。如果 init 自己关掉或不使用它们，就看不到任何输出，也无法交互——进程还在跑，但“世界”是黑屏的。

   </details>

3. `pivot_root` 和 `chroot` 的区别是什么？
   <details><summary>答案</summary>

   `chroot` 只改变进程看到的根目录（路径解析的起点），进程仍留在原来的 mount namespace 里，也仍能通过已打开的 fd 或 `..` 之类的手段逃出去。`pivot_root(new_root, put_old)` 改变的是 mount namespace 的根挂载点：把 `new_root` 变成 `/`，旧根移到 `put_old` 下面，之后可以 `umount` 掉。它才是 initramfs 交接给真实根文件系统的标准做法。

   </details>

4. `.deb` 的 control 文件里 `Depends` 有什么用？`dpkg` 自己为什么也算“应用生态”的一部分？
   <details><summary>答案</summary>

   `Depends` 声明安装/运行这个包所必需的其它包，包管理器据此做依赖求解和安装顺序安排（以及 `apt` 的版本约束求解）。`dpkg` 只是普通应用程序：它读压缩包、按 `data.tar` 里的绝对路径写文件、执行 maintainer scripts，全部通过普通系统调用完成，没有任何内核特权。

   </details>

5. 为什么 postinstall 脚本是供应链攻击的重点？
   <details><summary>答案</summary>

   因为它在安装时以安装者的权限执行任意代码，而包管理器默认信任仓库里的包。攻击者只要污染一个上游包（或它的依赖），就能在 postinstall 里读取凭据、写入后门、外联。讲义用 axios 被投毒举例正是这个模式：`npm install` 的 postinstall 同样以当前用户权限运行。

   </details>

## 与实验 / 前后讲的关系

- 11 讲解释了 `execve` 如何加载 ELF、如何处理 `#!`；本讲把 `execve` 放到系统启动链条里，问“第一个被 execve 的是谁”。
- 05 讲的 fork/execve/exit 是 init 进程的基本工具；07 讲的文件描述符解释了为什么 init 必须先有 `/dev/console`；08 讲的 shell 就是 Busybox 里的 `ash`。
- 06 讲的 `mmap` 在 `ld.so` 加载动态库时反复出现。
- 本讲与 lab 没有直接对应项，它是一节 Hacking Day：把前面所有系统调用串成“从 CPU Reset 到 systemd”的完整因果链。
- 后续的 29 讲（虚拟机和容器）会把 `pivot_root`、mount namespace 这些机制再拿出来，讲容器是怎么用同样的原语造出来的。