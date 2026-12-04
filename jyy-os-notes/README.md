# jyy《操作系统原理》2026 课程笔记

南京大学 2026 年秋季「操作系统原理」（蒋炎岩，jyy）的中文学习笔记。目标不是把 30 讲视频再看一遍，而是**把每讲的主线、机制和该记住的细节压成一页**：这一讲解决了什么问题、用什么机制解决的、代价是什么、和哪个实验对应。

- 课程主页：<https://jyywiki.cn/OS/2026/>
- 视频：B 站合集（UP：绿导师原谅你了）<https://space.bilibili.com/202224425/channel/collectiondetail?sid=7587348>，30 讲
- 讲义：[jyywiki.cn/OS/2026/lectN.md](https://jyywiki.cn/OS/2026/lect1.md)，每讲一份
- 本仓库已抓取离线副本：`~/src/jyy-os-2026/`（`lectures/` 30 讲讲义、`labs/` M1–M9 指导书）

## 这些笔记的来源

B 站的 AI 字幕需要登录才可取，本机也没有可用的转写环境，所以**笔记正文以官方讲义为唯一文本来源**，不是视频语音转写：

- 讲义里的代码、系统调用、数字、结论原样保留，slide 导出的转义反斜杠和图片引用做了清洗；
- 讲义没写但结论需要成立的地方（如 `waitpid` 的 `status` 编码、`dup2` 语义），用标准 C/POSIX/Linux 事实补足；
- 不包含任何课程内部信息（成绩细则、OJ 规则、教师原话）之外的推测。

课程本身的定位（讲义原文）：3 学分主线 + 课外内容，**砍掉了所有内核实现**，走"应用视角的操作系统"；成绩构成为期末 50% + 随堂期中 10% + 实验 40%，实验全部是调用 Linux/UNIX API 的 Mini Lab（M1–M9）。

## 目录

前 12 讲：操作系统是什么、进程与地址空间、libc 与加载。

| 文档 | 内容 |
|------|------|
| [01-overview.md](./01-overview.md) | 操作系统到底帮我们做了什么；硬件/软件/操作系统三条历史线索；为什么这门课砍掉内核；AIGC 使用边界 |
| [02-app-view.md](./02-app-view.md) | 从 C 程序到指令到系统调用；"任何应用 = 状态机 + 操作系统 API"；`strace` 视角下的程序 |
| [03-hardware-view.md](./03-hardware-view.md) | CPU Reset 之后的第一条指令；固件与 bootloader；操作系统只是接管中断与 I/O 的普通二进制 |
| [04-scaling-law.md](./04-scaling-law.md) | (Aside) Scaling Law、Agent 的记忆/计划/工具调用，以及这些结论怎么落到"写一个最小 OS" |
| [05-process.md](./05-process.md) | 程序 vs 进程；`fork` 的三态返回值；`execve` 成功不返回；`_exit` 与 `waitpid` 的 `status` 解码 |
| [06-address-space.md](./06-address-space.md) | 进程的地址空间就是一张表；`mmap`/`munmap`/`mprotect`；`volatile` 与内存映射 I/O；金手指的现代版 |
| [07-os-objects.md](./07-os-objects.md) | 除了寄存器和内存，一切访问都要经由文件描述符；最小未用 fd；`fork` 共享 offset；`pipe` |
| [08-shell.md](./08-shell.md) | (Aside) 终端从打字机继承了什么；VT100/PTY；Ctrl-C 变成信号；`dup2` 与重定向；shell 是一门编程语言 |
| [09-libc.md](./09-libc.md) | libc 封装了什么；`setjmp`/`longjmp`、`qsort` 的回调、`vprintf` 的可变参数；musl 与 freestanding |
| [10-debug-libc.md](./10-debug-libc.md) | 编译一份自己的 musl；DWARF 与单步调试；malloc/free 的 fast path 与 slow path |
| [11-linker-loader.md](./11-linker-loader.md) | 可执行文件是"进程初始状态的描述"；符号解析与重定位；`execve`、shebang、动态链接 |
| [12-app-world.md](./12-app-world.md) | (Hacking Day) 用 initramfs 把内核从 CPU Reset 推到 `systemd`；应用生态怎么长出来 |

第 13–21 讲：并发。

| 文档 | 内容 |
|------|------|
| [13-multiprocessor.md](./13-multiprocessor.md) | `spawn()` 之后失去了确定性、顺序执行和"1+1=2"；编译器与处理器两层乱序；宽松内存模型 |
| [14-mutex.md](./14-mutex.md) | 关中断为什么不行；Peterson 的两条错误假设；`cmpxchg` / LL-SC；自旋锁的代价与 futex 的 fast/slow path |
| [15-condvar.md](./15-condvar.md) | `cond_wait` 的原子性；`while` 不能换成 `if`；signal vs broadcast；用同一模板实现任意同步关系 |
| [16-semaphore.md](./16-semaphore.md) | P/V 与计数器语义；哲学家就餐的两种 workaround；用信号量实现条件变量的 lost wakeup 问题 |
| [17-concurrency-bugs.md](./17-concurrency-bugs.md) | 四类并发 bug（死锁、数据竞争、原子性违反、顺序违反）；TSAN 与 lockdep；Therac-25 |
| [18-parallel-ds.md](./18-parallel-ds.md) | 从正确到快：sloppy counter、`thread_local`、减少同步与利用局部性 |
| [19-coroutine-async.md](./19-coroutine-async.md) | 协程把线程做轻；`O_NONBLOCK` + `epoll`；Goroutine 与 Promise/async-await 是同一个计算图的两种描述 |
| [20-cpu-gpu.md](./20-cpu-gpu.md) | 功耗墙逼出 SIMD；SIMT 用一个取指译码单元驱动成千上万线程；warp 与合并访问 |
| [21-token-journey.md](./21-token-journey.md) | 一次 LLM 请求穿过 DNS、TCP、TLS、CAP、FaaS、attention、KV Cache，把全课的抽象串起来 |

第 22–30 讲：持久化、安全、隔离与总结。

| 文档 | 内容 |
|------|------|
| [22-io-devices.md](./22-io-devices.md) | 设备是总线上一组约定功能的寄存器；canonical device model；DMA 与 PCIe；`file_operations` |
| [23-storage.md](./23-storage.md) | 从磁带、磁鼓、磁盘到 Flash；磨损与 FTL；操作系统只看到"按块访问的数组" |
| [24-fs-api-1.md](./24-fs-api-1.md) | 在块设备上盖一棵目录树；路径代替 id；`open`/`read`/`write`/`lseek`/`stat` 与链接 |
| [25-fs-api-2.md](./25-fs-api-2.md) | 把文件系统当数据结构：监控、快照、覆盖（OverlayFS）、FUSE |
| [26-fs-impl.md](./26-fs-impl.md) | 一次 `write` 要改好几个位置；日志/WAL 把多写变成原子；`fsync` 与 `rename` 的崩溃安全 |
| [27-database.md](./27-database.md) | 关系模型与 ACID；2PL 与 MVCC；SQLite 为什么够用；NoSQL 与向量数据库做的是减法 |
| [28-security.md](./28-security.md) | 安全是"谁能怎么访问什么"矩阵上的裁剪；栈溢出与 ROP；ASLR/canary/NX/CET；侧信道与 prompt injection |
| [29-vm-container.md](./29-vm-container.md) | 虚拟机"直接执行 + 拦特权指令"；容器用 namespace 和 cgroup 把操作系统切成 n 份 |
| [30-summary.md](./30-summary.md) | 30 讲收成一句话；四组 demo 的复习索引；M1–M9 与讲次对应表 |

## 实验对应（M1–M9）

| 实验 | 内容 | 对应讲次 |
|------|------|----------|
| M1 `labyrinth` | 命令行迷宫游戏：`argv`、文件 I/O、`getopt_long` | 05, 06 |
| M2 `pstree` | 打印进程树：`/proc`、`opendir`/`readdir` | 07 |
| M3 `sperf` | 系统调用 profiler：`ptrace`、`PTRACE_SYSCALL` | 07, 19 |
| M4 `crepl` | C 的 REPL：`gcc` 动态编译、`dlopen`/`dlsym` | 09, 10, 11 |
| M5 `mymalloc` | 并行内存分配器：`mmap`、自旋锁、freestanding | 13, 14, 18 |
| M6 `gpt` | GPT-2 并行推理：pthreads/OpenMP、算子融合 | 13, 19, 20 |
| M7 `httpd` | HTTP 守护进程：socket、`epoll`、进程/线程池 | 19, 22 |
| M8 `fsrecov` | FAT32 格式化恢复：`pread`、镜像解析 | 23, 24, 26 |
| M9 `libkvdb` | 崩溃一致的 KV 数据库：`write`/`fsync`、WAL | 25, 26, 27 |

## 推荐阅读顺序

1. 01 → 02 → 03：先把"操作系统是什么"从三个视角建立起来，后面所有机制都是这三条的展开
2. 05 → 06 → 07：进程、地址空间、文件描述符，这是应用视角的操作系统全部原语
3. 09 → 10 → 11：库、调试、加载，做完 M4 再回头看这两讲收获最大
4. 13 → 14 → 15 → 16 → 17：并发从"为什么 1+1≠2"一路推到四类 bug，配 M5
5. 22 → 23 → 24 → 25 → 26 → 27：持久化的主线，配 M8/M9
6. 30：考试前用它的复习路径和 demo 索引过一遍

## 相关

- 专栏导航页：[jyy 操作系统原理 2026](/learning/jyy-os/)
- 博客导读：[jyy 操作系统原理 2026：30 讲课程地图](/posts/jyy-os-2026-course-notes/)
- 离线讲义与本机实验环境：`~/src/jyy-os-2026/`（含 `Dockerfile`、`scrape.sh`）