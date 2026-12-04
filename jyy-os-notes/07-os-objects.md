# 07 · 访问操作系统对象：文件描述符

**一句话：** 进程只能碰寄存器和内存，其余一切都要靠一个由内核解读的“指针”——文件描述符。

> 视频：[07 - 访问操作系统对象；文件描述符](https://www.bilibili.com/video/BV1QFQmB7EQD/)
> 讲义：[lect7.md](https://jyywiki.cn/OS/2026/lect7.md)
> 专栏：[jyy 操作系统原理 2026](/learning/jyy-os/)

## TL;DR

- 进程是一个封闭的世界：只有寄存器和内存归自己，其他能力全部要走系统调用；进程管理 API 是 `fork`/`execve`/`exit`，内存管理 API 是 `mmap`/`munmap`/`mprotect`，访问对象 API 是 `open`/`read`/`write`/`lseek`。
- UNIX 的答案是 **Everything is a File**：文件是一个有名字的字节序列，可以对任意位置读写；任何数据流（socket、终端、管道、甚至一把锁）都可以假装自己是文件，用目录管理名字。
- 文件描述符是访问操作系统对象的“指针”：一个非负整数，由内核解释成内部的 `struct FILE`（数据 + offset）。`0/1/2` 是 stdin/stdout/stderr。
- `open()` 总是分配**最小的未使用**描述符：新打开的文件从 3 开始，关闭后编号可复用。
- API 之间会互相影响：`fork()` 之后父子共享同一个 offset；UNIX 默认继承 fd，Windows handle 默认不继承，Linux 为此补了 `O_CLOEXEC`。
- 匿名管道 `pipe(int pipefd[2])` 返回读口和写口两个 fd，单进程看着没用，`fork` 之后就成了进程间通信。

## 1. 操作系统里除了内存还有对象

06 讲结束时进程的“内存”已经讲完，但进程还要读文件、发网络请求、和其他进程通信。程序员脑子里想的是“请操作系统帮我做一件事”：

```text
Path("/proc/1234/maps").read_text()
GetMemoryMap(pid)
ReadProcessMemory(pid, addr, buf, size)
```

操作系统设计者想的是提供一套**简单、稳定**的通用 API，能在此之上二次开发出任何东西。两条路线：

| | Windows | UNIX |
| --- | --- | --- |
| 思路 | 开发者要什么就给什么 | 一个抽象打通所有 |
| 例子 | `CreateFileW`、`WriteFile`、`SetFilePointerEx`、`OpenProcess`、`VirtualQueryEx`、`ReadProcessMemory` | `open`、`read`、`write`、`lseek`、`close`、`dup` |

## 2. Everything is a File

回到“文件”这个小学电脑课就学过的概念：一个有名字的**数据**对象（字节序列），可以对任意位置读取/写入。它之所以普适，是因为任何数据流/数组都能套进去——正在向你发送数据的服务器连接、接到系统的打印机或显卡、一把锁、一个管道。

名字用**目录**来管，所以整个文件系统甚至可以视为内核里的一个 `dict[Path, bytes]`。讲义举的例子是课程网站：提交被保存到 `/var/www/filerecv`，评测完生成一个 `.result` 文件，刷新页面时遍历目录树。用文件系统当模型的好处是语义清楚，换成数据库/serverless 只是把同一模型翻译一遍，还能顺手证明幂等和语义等价。

标准布局由 [FHS](http://refspecs.linuxfoundation.org/FHS_3.0/fhs/index.html) 规定，目的是让人和软件都能预测某个文件装在哪。

UNIX 哲学在讲义里就是三句话：Do one thing and do it well；Work together；Handle text streams as a universal interface。落到实现上，就是一大堆小工具加文本流：

```bash
grep -s VmRSS /proc/*[0-9]/status | awk '{sum += $2} END {print sum " kB"}'
```

这条命令把 `/proc` 里所有进程的 `VmRSS` 加起来。`/proc`、`/dev` 是操作系统“假装”出来的文件：真实设备有 `/dev/sda`、`/dev/tty`，虚假设备有 `/dev/urandom`、`/dev/null`（黑洞）。只要把它们当成可读写的对象，就能用文件 API 访问。

## 3. 文件描述符：指向内核对象的指针

先看 CrazyOS 里会怎么写：

```c
struct FILE {   // Inside CrazyOS
  char *data;
  size_t offset;
};
```

这就是在 CrazyOS 里允许多个 buffer。各个操作一一对应：

- `open`：`f = malloc(sizeof(struct FILE));`
- `close`：`free(f);`
- `read`/`write`：`*(f->data++);`（连带推进 offset）
- `lseek`：`f->offset += offset;`
- `dup`：`f_new = f;`（两个 fd 指向同一个对象）

问题在于应用程序怎么持有这个内核里的 `struct FILE`。答案是**让应用持有一个由操作系统解读的“指针”**——这就是文件描述符（file descriptor）。手册里的说法是 “The open() system call opens the file specified by pathname.”。

文件描述符可以理解成“另一个地址空间”：`0`、`1`、`2` 分别是 stdin、stdout、stderr，之后从 3 开始。分配规则只有一条——**总是最小的未使用描述符**，文件关闭后编号可以重复利用。Windows 把同样的东西叫 Handle（把手、把柄），名字很形象。

### 关键代码 / 命令

```c
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>

int main() {
  int a = open("/tmp/a.txt", O_RDWR | O_CREAT, 0644);  // 3
  int b = open("/tmp/b.txt", O_RDWR | O_CREAT, 0644);  // 4
  close(a);
  int c = open("/tmp/c.txt", O_RDWR | O_CREAT, 0644);  // 又是 3
  printf("%d %d %d\n", a, b, c);
  return 0;
}
```

关闭 `a` 之后，最小的未使用编号变回 3，所以 `c` 拿到 3。要确认一个进程最多能同时打开多少文件，可以 `ulimit -n`，也可以写程序一直 `open` 到失败看 `errno` 是否为 `EMFILE`。

## 4. API 之间会互相影响

讲义特意强调这一点：`fork()` 以后 offset 会发生什么？

答案是父子进程的 fd 指向**同一个打开文件描述**，共享 offset。所以父进程读了一半再 `fork`，子进程会从一半之后继续读，而不是从头开始。这正是 `fork` 看起来优雅、实际复杂的地方——软件系统每一处设计都要考虑和其他部分的交互。

Windows 的处理相反：handle 默认**不继承**，可以在创建时设置 `bInheritHandles`，或者运行时修改，遵循最小权限原则；`lpStartupInfo` 用于配置 stdin/stdout/stderr。Linux 后来引入了 `O_CLOEXEC`，让 fd 在 `execve` 时自动关闭，避免把不该给子程序的 fd 泄漏出去。

### 特殊的文件：匿名管道

```c
int pipe(int pipefd[2]);
```

它创建一个**仅进程内部可见**的管道，返回两个 fd：`pipefd[0]` 读，`pipefd[1]` 写。一个进程同时握着两端看起来没用，但 `fork` 之后就有用了：父进程关掉一端、子进程关掉另一端，就成了单向的数据通道。讲义的建议是“不需要读文档，直接调试示例代码”，甚至让 AI 帮忙把程序状态翻译成人话。

## 5. TestKit：把测试也做成一个进程

讲义顺手介绍了课程用的 C 测试框架 TestKit：直接在代码里写单元测试和系统测试，随时能调用内部函数，而且**全部在子进程中运行**，所以测试崩溃不会带走整个测试程序。它自动注册测试用例并在程序退出后运行，用起来只要包含 `testkit.h` 并链接 `testkit.c`。

TestKit 本身是前述 API 的综合应用：`fork` 出子进程跑用例、`waitpid` 收状态、管道或临时文件传输出。讲义也直说这个框架“用来理解原理很不错”，而写测试用例这件事已经可以交给 LLM——M1 的 testcases 就是 AIGC 的。

## 自测

1. 新打开的文件的 fd 为什么从 3 开始？关闭一个 fd 之后再 open，会拿到什么编号？
   <details><summary>答案</summary>

   因为 0、1、2 分别是 stdin、stdout、stderr，进程启动时已经占用。`open` 的规则是返回最小的未使用描述符，所以第一次新开文件是 3；关闭 3 之后再 open 会重新拿到 3（只要能拿到的最小空闲编号就是它）。

   </details>

2. `fork()` 之后，父子进程读同一个 fd，会发生什么？换成 Windows 的 handle 模型呢？
   <details><summary>答案</summary>

   UNIX 下父子 fd 指向同一个打开文件描述，**共享 offset**：父进程读了 n 字节后，子进程从第 n 字节之后继续读。Windows 的 handle 默认不继承，要显式打开继承才会传给子进程；即使继承，语义也由各 API 自己定义，而非默认共享一个偏移。

   </details>

3. `pipe()` 返回两个 fd，单进程里为什么“看起来没用”？
   <details><summary>答案</summary>

   因为同一个进程同时握着读端和写端，写进去自己读，没有通信意义。它的价值在 `fork` 之后：父子各持一端（并关掉另一端），一个只写一个只读，就构成单向管道；shell 的 `|` 就是这么实现的。

   </details>

4. `O_CLOEXEC` 解决什么问题？
   <details><summary>答案</summary>

   解决 `execve` 之后不该保留的 fd 被新程序继承的问题。UNIX 默认在 `execve` 时保留打开的 fd，这既是重定向能工作的基础，也会把内部 fd 泄漏给无关程序。带 `O_CLOEXEC` 打开的 fd 在 `execve` 时自动关闭，等价于在 exec 前 `fcntl(fd, F_SETFD, FD_CLOEXEC)`。

   </details>

5. 为什么说 `/proc` 和 `/dev` 里的东西是“操作系统假装的文件”？
   <details><summary>答案</summary>

   因为它们背后没有磁盘上的字节序列：读 `/proc/[pid]/status` 是内核现场生成文本，读写 `/dev/null` 是丢弃或立即 EOF，`/dev/urandom` 是现场产生随机数。内核把它们实现成“可读写的对象”并挂进目录树，于是 `open`/`read`/`write` 这些文件 API 不用改就能访问它们。

   </details>

## 与实验 / 前后讲的关系

- 05 讲说了 `execve` 不改变“打开的文件”，06 讲把内存讲完，本讲补上第三类状态：操作系统对象。三类 API（进程、内存、对象）到这一讲齐了。
- 08 讲把终端也当成文件：stdin/stdout 指向 pty，Ctrl-C 的字节被内核解读成信号；shell 的重定向和管道完全是本讲 fd 继承特性的应用。
- 与 lab：M2/M3 直接建立在文件描述符之上——M2 要处理打开、读写、偏移，M3 涉及管道与进程间通信；`fork` 共享 offset、`O_CLOEXEC` 这两点在做实验时是最常见的坑。
- 讲义推荐 OSTEP 第 39 章 Files and Directories。