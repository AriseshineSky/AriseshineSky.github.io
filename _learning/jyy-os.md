---
title: jyy 操作系统原理 2026
icon: fas fa-microchip
blurb: 南京大学 2026「操作系统原理」（蒋炎岩）30 讲的逐讲笔记：应用视角的进程/地址空间/文件描述符、并发控制四件套、持久化与隔离，以及每讲与 M1–M9 实验的对应关系。
order: 27
group: courses
---

2026 年南京大学「操作系统原理」（蒋炎岩，jyy）的逐讲中文笔记。与常见的 OS 课不同，这一版**砍掉了所有内核实现**，主线是"应用视角的操作系统"：操作系统给应用提供了什么、这些抽象的语义是什么、实现它们要付什么代价。30 讲视频在 B 站，官方讲义在 jyywiki。

- 课程主页：[jyywiki.cn/OS/2026](https://jyywiki.cn/OS/2026/)
- 视频：[B 站合集（30 讲）](https://space.bilibili.com/202224425/channel/collectiondetail?sid=7587348)
- 讲义：每讲一份 `lectN.md`，离线副本在 `~/src/jyy-os-2026/lectures/`
- 实验：M1–M9 全部是调用 Linux/UNIX API 的 Mini Lab，指导书在 `~/src/jyy-os-2026/labs/`

## 导读

- [jyy 操作系统原理 2026：30 讲课程地图](/posts/jyy-os-2026-course-notes/) — 四段结构、为什么砍内核、怎么配实验读
- [附录 A1：用 C 实现互斥锁和信号量](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/31-locks-in-c.md) — 想动手写锁的，从 14/16 讲直接跳到这里

## 分章笔记（仓库内）

源文件在站点仓库 [`jyy-os-notes/`](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/jyy-os-notes)：

**一、操作系统是什么（01–04）**

1. [操作系统概述](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/01-overview.md) — 三条历史线索、为什么砍内核、成绩构成、AIGC 边界
2. [应用视角的操作系统](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/02-app-view.md) — C 程序 → 指令 → 系统调用，"任何应用 = 状态机 + 操作系统 API"
3. [硬件视角的操作系统](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/03-hardware-view.md) — CPU Reset、固件与 bootloader，操作系统只是接管中断的普通程序
4. [(Aside) Scaling Law、Agent 与最小 OS](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/04-scaling-law.md) — 大模型能力来源，以及把 Agent 接到状态机上

**二、虚拟化：进程、地址空间、对象（05–12）**

5. [程序和进程：fork / execve / exit](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/05-process.md) — 三个动作的语义与 `waitpid` 的 `status` 解码
6. [进程的地址空间](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/06-address-space.md) — 地址空间是一张表，`mmap`/`munmap`/`mprotect`
7. [访问操作系统对象：文件描述符](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/07-os-objects.md) — 最小未用 fd、`fork` 共享 offset、`pipe`
8. [(Aside) 终端和 UNIX Shell](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/08-shell.md) — VT100/PTY、Ctrl-C 与信号、`dup2` 重定向
9. [C 标准库和实现](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/09-libc.md) — libc 封装了什么，`setjmp`/`qsort`/`vprintf` 的代价
10. [调试 C 标准库](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/10-debug-libc.md) — 自己编 musl、DWARF、malloc 的 fast/slow path
11. [链接和加载](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/11-linker-loader.md) — 可执行文件是初始状态的描述，重定位与动态链接
12. [(Hacking Day) 构建应用生态](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/12-app-world.md) — 用 initramfs 从 CPU Reset 推到 systemd

**三、并发（13–21）**

13. [多处理器编程：从入门到放弃](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/13-multiprocessor.md) — 失去确定性、编译器和处理器两层乱序
14. [并发控制：互斥](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/14-mutex.md) — Peterson 的错误假设、`cmpxchg`、自旋锁与 futex
15. [并发控制：条件变量](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/15-condvar.md) — `while` 不能换 `if`，signal 与 broadcast
16. [并发控制：信号量](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/16-semaphore.md) — P/V、哲学家就餐、用信号量实现条件变量的 lost wakeup
17. [并发 Bugs 和应对](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/17-concurrency-bugs.md) — 死锁/数据竞争/原子性违反/顺序违反，TSAN 与 lockdep
18. [并行算法与数据结构](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/18-parallel-ds.md) — sloppy counter、`thread_local`、减少同步
19. [异步编程模型](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/19-coroutine-async.md) — 协程、`epoll`、Goroutine 与 Promise
20. [CPU、GPU 和 SIMT](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/20-cpu-gpu.md) — 功耗墙、SIMD、warp 与合并访问
21. [一个 Token 的旅程](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/21-token-journey.md) — 一次 LLM 请求穿过全课的每一层抽象

**四、持久化、安全与隔离（22–30）**

22. [输入输出设备和驱动](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/22-io-devices.md) — 设备是寄存器组，DMA、PCIe、`file_operations`
23. [存储设备的抽象](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/23-storage.md) — 磁盘到 Flash，FTL，块数组
24. [文件系统 API (1)](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/24-fs-api-1.md) — 目录树、路径、`open`/`read`/`write`/`stat`、硬链接与符号链接
25. [文件系统 API (2)](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/25-fs-api-2.md) — 监控、快照、OverlayFS、FUSE
26. [文件系统实现和崩溃一致性](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/26-fs-impl.md) — 日志/WAL、`fsync`、`rename` 的原子性
27. [数据库系统](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/27-database.md) — 关系模型、ACID、2PL 与 MVCC
28. [计算机系统安全](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/28-security.md) — 访问控制矩阵、栈溢出与 ROP、侧信道、prompt injection
29. [虚拟机和容器](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/29-vm-container.md) — 直接执行 + 拦特权指令，namespace 与 cgroup
30. [课程总结](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/30-summary.md) — 30 讲收成一句话，demo 复习索引与 M1–M9 对应表

**附录（不属于课程 30 讲）**

A1. [用 C 实现互斥锁和信号量](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/31-locks-in-c.md) — 把 14/16 讲停在"用 futex"和"建在 mutex 上"的那一层自己写出来：三态 futex 锁、计数信号量、有界缓冲区，外加 10 核机器上的实测（无竞争 1.5 ns，争用 292 ns，交接 1.8 µs）

## 这些笔记的来源与边界

B 站的 AI 字幕需要登录才能取到，因此笔记**以官方讲义为唯一文本来源**，不是视频语音转写：讲义里的代码、系统调用、数字和结论原样保留；讲义没写而结论需要成立的地方，用标准 C/POSIX/Linux 事实补足，并避免编造课程内部信息。每章都标注了视频链接、讲义链接和对应实验。

## 结论速记

- 程序是状态机的静态描述，进程是它跑起来的实例；UNIX 用 `fork` 复制、`execve` 复位、`_exit` 销毁
- 除了寄存器和内存，进程访问外部世界**只能**经由文件描述符，而 fd 就是内核对象表里的下标
- 并发的一切困难来自"状态机不再独占执行"：先失去确定性，再失去顺序，最后连 `1+1=2` 都不成立
- 崩溃一致性不是 `write` 的问题，是"一次逻辑更新要改多个位置"的问题，答案是把多写变成一次原子提交
- 虚拟机和容器是同一件事的两个切法：一个卖整台机器，一个卖操作系统的视图和配额

## 后继：MIT 6.1810 的 xv6 实验

这门课故意不写内核：它要你在**应用视角**把语义弄准。但「页表、陷阱、写时复制」这些词只靠讲义
总会隔一层，补这一层最省时的办法是做 [MIT 6.1810](https://pdos.csail.mit.edu/6.1810/2026/overview.html)
（Fall 2026，rtm / fk / nz）的实验：在 xv6 上逐周加功能。

| 6.1810 实验 | 对应本专栏 | 补的是什么 |
| --- | --- | --- |
| Lab util | 08 终端和 Shell | 用户态程序与 shell 的真实形态 |
| Lab syscall | 05 进程、07 文件描述符 | 一次系统调用从 `ecall` 到内核函数的路程 |
| Lab pgtbl | 06 地址空间 | 页表遍历、内核页表的直接映射 |
| Lab traps | 03 硬件视角 | 陷阱向量与返回路径 |
| Lab cow | 06 地址空间、11 链接加载 | 写时复制 + 引用计数的真实难点 |
| Lab lock | 13–18 并发 | 锁的粒度与争用（本专栏只讲语义） |
| Lab net | 22 IO 设备 | 网卡驱动与 DMA 描述符环 |
| Lab fs | 24–26 文件系统 | 日志、崩溃一致性与目录层实现 |
| Lab mmap | 06、24 | 把缺页变成文件映射 |

顺序建议：先做完 jyy 的 M1–M9（它们练 API 与语义），再从 `util` 到 `pgtbl`、`traps` 三个开始，
这三做完就够读懂本专栏 06 与 11 讲背后的机制了。实验页面：
[6.1810/2026](https://pdos.csail.mit.edu/6.1810/2026/overview.html)，代码与讲义都是公开的。

## 后续可扩展

M1–M9 的实验记录（每讲笔记只做"应读哪一讲"，真正的实验过程值得单独写）、
上面 xv6 实验的逐步笔记、`ptrace` 与 `epoll` 的实测数据。

配套长文：[Linux 的阻塞/非阻塞 IO、CPU 等待与调度](/posts/linux-blocking-nonblocking-io-cpu-scheduling/) ——
把 wait queue、epoll/io_uring、futex 自旋/睡眠锁、EEVDF 调度、P-state/C-state 与 cgroup 限流串起来，
附观测命令速查与后端掌握程度清单。