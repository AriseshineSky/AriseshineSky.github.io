# 05 · 程序和进程：fork / execve / exit

**一句话：** 操作系统把程序这份静态状态机描述复制、复位、销毁成进程，三个动作分别对应 fork、execve、exit；回收时拿到的 `status` 不是退出码，而是一段需要解码的位域。

> 视频：[05 - 程序和进程；fork, execve, exit](https://www.bilibili.com/video/BV1N8w9zJENu/)
> 讲义：[lect5.md](https://jyywiki.cn/OS/2026/lect5.md)
> 专栏：[jyy 操作系统原理 2026](/learning/jyy-os/)

## TL;DR

- 程序是语义（状态机）的静态描述，进程是它运行起来的实例；操作系统额外保存应用不可见的状态（父进程、文件、信号、缓冲区等）。
- UNIX 用 “复制状态机” 创建进程：`fork()` 语义上是完整拷贝（内存 + 寄存器现场），实现上是写时复制；子进程返回 0，父进程返回子进程 pid，失败返回 −1 并设置 `errno`。
- 复制有边界：fd 表被复制但表项指向**同一个** open file description（共享偏移），`atexit` 回调和信号 handler 被继承，而 pending 信号、`fcntl` 记录锁、定时器**不继承**。
- `fork()` 的安全用法只有一种：先判 `-1`，再判 `0`（子进程）和 `>0`（父进程）；fork 前 `fflush`，多线程进程里 fork 之后只能调 async-signal-safe 函数。
- `execve()` 是**唯一能执行程序**的系统调用，把当前进程重置成 ELF 描述的初始状态；pid、目录、打开的文件（除 `FD_CLOEXEC`）不变，信号 handler 重置、线程全部消失，**成功时不返回**。
- `_exit(status)` 立即销毁状态机；父进程用 `waitpid()` 取回退出状态。`status` 不是退出码，而是一个 16 位编码：低 7 位信号、bit 7 core dump、高 8 位退出码，必须用 `WIFEXITED` / `WEXITSTATUS` 解码。
- `Spawn = fork + execve`；进程的创建关系构成进程树，父进程退出后子进程被 “往上提”，而 `SIGCHLD` 让简单的往上提会通知错人。

## 1. 从程序到进程

讲义先回到 Hanoi 的非递归版本：既然能在程序里模拟另一个程序的执行，选一个程序、执行一条语句，不就实现了操作系统吗？

```c
while (1) {
  p = pickup_one();
  p->single_step();
}
```

这就是 **CrazyOS**，也正是操作系统主循环的形状——只不过真实的操作系统跑的是 `p->run_sometime_on_cpu()`。课程用 `mini-rv32ima.h` 做了一个能加载 argv 指定 binary 的版本。

**程序与进程的区别**用一段代码就能说清：

```c
#include <unistd.h>
int main() {
  while (1) {
    write(1, "Hello, World!\n", 13);
  }
}
```

程序是语义的**静态描述**：初始状态 + 迁移规则。程序跑起来就成了**进程**，即进行中的状态机实例；同一个程序可以同时运行多份。进程除了程序状态，还有操作系统保存的、应用不直接可见的额外状态（CrazyOS 里的 `buf` 就是一种）。

**进程到底有哪些状态？** 讲义的答案是去探索，而不是背概念。Linux 上最方便的工具是 `procfs`：`/proc/[pid]/` 下的文件通过 `readdir`、`open`、`read` 就能读，是一座宝库。还有一批 syscall 直接查询：`getpid()`、`getppid()`、`getpgrp()`、`getsid()`、`getuid()`、`geteuid()`、`getgid()`、`getegid()`，用到时再介绍。

## 2. fork：复制状态机

进程管理就是状态机管理。最直观的设计是 `spawn(path, argv)` 创建、`_exit()` 销毁——Windows 就是这么做的（`CreateProcess` / `TerminateProcess`）。UNIX 给了另一个答案：

- 复制状态机：`fork()`
- 复位状态机：`execve()`

```c
pid_t fork(void);
```

**语义**：立即做一份状态机的完整复制，包括所有状态——寄存器、每一个字节的内存。有两个必须记住的细节：

- 进程在操作系统里也有状态：`ppid`、打开的文件、信号处理……**这些状态的复制行为要小心**；
- 复制失败返回 `-1`，`errno` 给出原因（见 `man fork`）。

**如何区分两个状态机？** 靠返回值：

| 返回值 | 含义 |
| --- | --- |
| `0` | 新创建的子进程 |
| `> 0` | 执行 `fork()` 的父进程，值是子进程 pid |
| `-1` | 失败，没有子进程被创建，`errno` 说明原因 |

所以 “父子关系” 不是靠猜的，是 `fork` 的返回值直接告诉你的。注意 `0` 不是子进程的 pid（子进程有自己真实的 pid，用 `getpid()` 取），它只是一个 “你是子进程” 的哨兵值；真实 pid 不可能是 0 或 −1，所以三个分支互斥。

**fork 到底复制了什么？** “复制状态机” 这句话要落到具体条目上，否则处处是坑：

| 状态 | fork 之后 |
| --- | --- |
| 内存镜像 | 语义上是完整拷贝；实现是写时复制（COW），父子共享只读页，谁写谁触发缺页复制 |
| 寄存器现场 | 复制；唯一的差别是保存返回值的寄存器（子进程 0，父进程 pid） |
| 用户态 stdio 缓冲区 | 随内存一起复制 —— 没刷掉的输出会在两个进程里各写一次（见下面的 Hello 习题） |
| fd 表 | 表本身复制，表项指向**同一个** open file description：共享文件偏移和 `O_APPEND` 等状态标志 |
| `FD_CLOEXEC` 标志 | 随表项复制，到 `execve` 时才生效（07 讲） |
| 信号处理函数 / 屏蔽字 | 继承（子进程里 handler 地址仍然有效） |
| **pending 信号** | **不继承**：子进程的待处理信号集合为空 |
| `atexit` 回调 | 继承（libc 状态也是被复制的内存），子进程正常 `exit` 会再跑一遍 |
| 进程组 / 会话 / uid / gid / cwd / umask / rlimit | 继承 |
| `fcntl` 记录锁、`mlock`、`timer_create` 定时器 | **不继承** |
| `MAP_SHARED` 映射 | 映射仍在，别人看到的是同一份物理页 |

一句记法：**进程自己的东西复制，和别的进程共享的东西（打开文件、共享映射）继续共享，内核里排队的东西（pending 信号、定时器）不带过去。**

失败原因也写清楚：`EAGAIN`（触到 `RLIMIT_NPROC` 或 cgroup 的 `pids.max`）、`ENOMEM`（内核数据结构或页表内存不够）。

### 关键代码 / 命令

安全使用 `fork` 的骨架（讲义原文，补上三个易漏点）：

```c
fflush(NULL);            // 先把自己 stdio 缓冲区刷掉，否则会被子进程复制（见下面的 Hello 习题）
pid_t pid = fork();
if (pid == -1) {
  perror("fork");        // EAGAIN / ENOMEM
  goto fail;
} else if (pid == 0) {
  // 子进程：这里只有 “我自己的” 状态，父进程的局部变量只是副本
  execve(path, argv, envp);
  perror("execve");      // 能走到这里 = execve 失败了
  _exit(EXIT_FAILURE);   // 用 _exit：exit 会再跑 atexit、再刷缓冲区，可能重复输出
} else {
  // 父进程：pid 是子进程的 pid
  int status;
  if (waitpid(pid, &status, 0) == -1) perror("waitpid");
  else if (WIFEXITED(status)) printf("child exit %d\n", WEXITSTATUS(status));
}
```

三个顺序要点：

1. **先判 `-1`。** 如果把 `if (pid == 0)` 写在前面，失败时 `-1` 会被当成父进程分支，父子两个状态机都去执行 “父进程” 的代码。
2. **fork 前 `fflush`。** 没刷掉的缓冲区会成为子进程的副本，两个进程各写一次，日志就重复了。
3. **子进程 execve 失败后必须 `_exit`。** 否则子进程继续往下跑，把父进程的循环再执行一遍 —— 典型后果是少一层 `exec` 保护，进程数指数增长（fork bomb 的手写版）。

**进程树**：创建关系形成一棵树，A → B → C。如果 B 终止了，C 的 `ppid` 是什么？看似简单——往上提一层就行；实际复杂：子进程结束会通知父进程，通过 `SIGCHLD`，父进程可以捕获这个信号，于是 “往上提” 可能发错人。讲义给的验证方法是写一个程序创建 5 层进程树，随机让一些进程退出，观察退出前后父子关系的变化（Linux 上孤儿进程会被 reparent 到 init 或最近的 subreaper）。

**fork 的副作用：fork bomb。** `1` 变 `2`、`2` 变 `4`，指数增长，“核裂变” 迅速耗尽资源。曾经会使系统彻底卡死；现在有 `RLIMIT_NPROC`（`ulimit -u`）和 cgroup v2 的 `pids.max` 兜底 —— 超限时 `fork` 直接返回 `-1` / `EAGAIN`，而不是拖垮整机。两个防御手段对应两种资源：进程数（`pids.max`）和内存（OOM killer）。

**多线程进程里的 fork 是个陷阱。** 子进程只保留**调用 fork 的那个线程**，其他线程凭空消失；但它们可能正持有 `malloc` / stdio 内部的锁，于是子进程一调 `malloc` 就永久死锁。所以 POSIX 规定 `fork` 之后、`execve` 之前只能调用 async-signal-safe 的函数（`write`、`_exit`，不能 `printf`、`malloc`）。本机实测（父进程起 2 个 worker 线程，各数一次 `/proc/self/task`）：

```text
parent: threads=3
child : threads=1
```

现代代码的替代品：`posix_spawn()`（内部用 `clone(CLONE_VM | CLONE_VFORK)` 拼出 fork+exec）、`_Fork()`（POSIX 2024，不跑 `pthread_atfork` handler）、或 `vfork()` —— 后者让父子在 `execve` 前共享地址空间、父进程被挂起，只适合 “马上 exec” 的场景。

**fork 的用处**来自 “全量内存快照” 这个能力：

- 共享信息预处理：先算好 `prime_table`，再 fork 出进程分段处理；更酷的是 Android 的 Zygote 进程，用 fork 完成 “冷启动”；
- 并行搜索：深度优先搜索里为每个分支创建一个进程，当前搜索状态就是快照；
- 沙箱隔离：定期做 checkpoint，程序 crash 了就从 checkpoint 恢复。

还有一个必须动手算的习题：
```c
for (int i = 0; i < 2; i++) {
  fork();
  printf("Hello\n");
}
```

`./a.out` 和 `./a.out | cat` 打印的行数不同。讲义的原则是 “机器永远是对的”，所以要去求证：提出假设（libc 缓冲区），对比 `strace` 的系统调用序列，最后理解原因。终端是行缓冲，每行立刻 `write`，进程数为 1 → 2 → 4，共 6 行；接管道时 stdout 变成全缓冲，`Hello\n` 留在用户态缓冲区里被 `fork` 一起复制，每个进程退出时各刷一次，于是行数变多。缓冲区行为可以用 `setbuf(3)` 和 `stdbuf(1)` 控制。

## 3. execve：复位状态机

```c
int execve(const char *filename, char *const argv[], char *const envp[]);
```

**语义**：把当前进程**重置**成一个可执行文件描述的状态机的初始状态。操作系统维护的状态不变：进程号、当前目录、打开的文件……（程序员总犯错，所以打开文件有了 `O_CLOEXEC`）。

`execve` 是**唯一能够 “执行程序” 的系统调用**，因此也是一切进程 `strace` 的第一个系统调用。

它设置的初始状态包括：

- `argc` / `argv`：命令行参数。困扰多年的疑问得到解答——`main` 的参数是 `execve` 给的；
- `envp`：环境变量。用 `env` 查看 `PATH`、`PWD`、`HOME`、`DISPLAY`、`PS1` 等；`export` 是告诉 shell 在创建子进程时设置环境变量；
- 程序被正确加载到内存：代码、数据、PC 位于程序入口。

**成功时不返回。** 它把调用者的地址空间和寄存器现场整个换掉，原来的栈、原来的返回地址都不存在了，所以没有 “返回” 这回事。只有失败才返回 `-1` 并设置 `errno`，因此 `execve` 后面紧跟的 `perror` 只会在失败时执行。

“复位” 具体换掉了什么、又保留了什么是必须背下来的表：

| 项目 | `execve` 之后 |
| --- | --- |
| 地址空间 / 栈 / PC / 堆 | 全部换成新 ELF 的，旧的一律丢弃 |
| 线程 | 只剩调用 `execve` 的线程，其他线程被销毁 |
| 信号处理函数 | 重置为默认；被设成 `SIG_IGN` 的**仍保持忽略** |
| pending 信号 / 备用信号栈 | 清空 |
| `atexit` 回调 | 清空（新程序有一套新的 libc 状态） |
| fd 表 | **不变**；标了 `FD_CLOEXEC` 的在这个时刻关闭（M2 的考点） |
| pid / ppid / 进程组 / 会话 / cwd / umask / rlimit | **不变** |
| `MAP_SHARED` 映射 | 从本进程消失，页仍然留在别的进程里 |

这就是 “复位” 而不是 “创建” 的含义：pid 不变，所以 `strace`、`ps`、`/proc/[pid]` 看到的还是同一个进程，只是它换了一份状态机。`execveat()` / `fexecve()` 是把 “打开并执行” 合成一步的变体（先 `open` 带 `O_PATH`，再 `execveat(fd, ...)`），实现 `#!` 解释器也是内核在 `execve` 里做的。

常见失败原因：

| `errno` | 场景 |
| --- | --- |
| `ENOENT` | 文件不存在。`execvp` 把整个 `PATH` 搜完都没找到时也是它（就是前面 `as: No such file or directory` 的来源） |
| `EACCES` | 文件存在但没有执行权限，或路径上某级目录不可搜索 |
| `ENOEXEC` | 有执行权限但不是可执行格式，连 `#!` 都没有 |
| `E2BIG` | argv + envp 超过 `ARG_MAX`（`getconf ARG_MAX`） |
| `ENOTDIR` | 路径中间某段不是目录 |

**PATH 的例子。** `strace -f gcc a.c` 里能看到 gcc 依次尝试：

```text
execve("/usr/local/sbin/as", ["as", "--64", ...]
execve("/usr/local/bin/as",  ["as", "--64", ...]
execve("/usr/sbin/as",       ["as", "--64", ...]
execve("/usr/bin/as",        ["as", "--64", ...]
```

搜索顺序恰好是 `PATH` 里指定的顺序。所以：

```bash
PATH="" /usr/bin/gcc a.c
PATH="/usr/bin/" gcc a.c
```

第一条命令的报错是 `gcc: error trying to exec 'as': execvp: No such file or directory`。

`execve` 是底层系统调用，POSIX 另外提供了 `execl`、`execvp` 等库函数，`execvp` 会按 `PATH` 搜索。结论：**计算机系统里没有魔法，机器永远是对的。**

## 4. exit 与 wait：销毁状态机并取回状态

```c
void _exit(int status);
```

这个 API 没有争议：立即摧毁状态机，允许有一个返回值，返回值可以被父进程获取。实际的退出要复杂一些——有了线程之后有两种退出方式（`exit` 与 `exit_group`），libc 的 `exit()` 还会先跑 `atexit` 回调、刷 stdio 缓冲区，而 `_exit()` 直接进内核。所以多线程程序里**任何一个线程**调 `exit()` 都会按 `exit_group` 结束整个进程；只想结束当前线程，就用 `pthread_exit()` 或从线程函数 `return`。

**父进程怎么拿到 status。** 靠 `wait` / `waitpid`：

```c
int status;
pid_t ret = waitpid(pid, &status, 0);
if (ret == -1) {
  perror("waitpid");
} else if (WIFEXITED(status)) {
  printf("child exited with %d\n", WEXITSTATUS(status));
} else if (WIFSIGNALED(status)) {
  printf("child killed by signal %d\n", WTERMSIG(status));
}
```

要点：

- `waitpid` 返回被回收的子进程 pid；失败返回 −1（例如 `ECHILD`：没有这个子进程）。
- `status` **不是退出码**，而是一个 16 位编码。直接把它当返回值比，是本节最常见的错误。

### status 的位布局

Linux 上 `status` 就是这样一个整数：

```text
 bit  15 ... 8 | 7  | 6 ... 0
      退出码    |core| 终止信号
      (0..255) |dump| (0..127)
```

- `WIFEXITED(st)` 为真时：`WEXITSTATUS(st) = (st & 0xff00) >> 8`，即 `exit(status)` 的参数低 8 位。
- `WIFSIGNALED(st)` 为真时：`WTERMSIG(st) = st & 0x7f`，是杀死它的信号；bit 7 是 `WCOREDUMP`。
- 子进程被 `SIGSTOP` 停下时：低字节是 `0x7f`，高字节是 stop 信号，用 `WIFSTOPPED` / `WSTOPSIG` 解码（需要 `waitpid` 带 `WUNTRACED`）。

本机实测（gcc 16.2.1 / Linux，直接 `printf("%04x", status)`）：

| 子进程怎么结束 | 原始 `status` | 解码结果 | shell 的 `$?` |
| --- | --- | --- | --- |
| `_exit(3)` | `0x0300` | `WIFEXITED`，`WEXITSTATUS=3` | `3` |
| `exit(256)` | `0x0000` | `WEXITSTATUS=0`（高 8 位截断） | `0` |
| `exit(-1)` | `0xff00` | `WEXITSTATUS=255` | `255` |
| `abort()` | `0x0086` | `WIFSIGNALED`，`WTERMSIG=6` + core | `134` = 128+6 |
| `kill(getpid(), SIGSEGV)` | `0x008b` | `WTERMSIG=11` + core | `139` = 128+11 |
| 被 `SIGSTOP` 停下 | `0x137f` | `WIFSTOPPED`，`WSTOPSIG=19` | — |

三个必须避开的坑：

1. **把 `status` 当返回值用**：应该 `WEXITSTATUS(status)`；glibc 里它就是 `(status & 0xff00) >> 8`，但对 `WIFSIGNALED` 的进程这个值没有意义。
2. **把 shell 里的 `139` 当成程序 `exit(139)`**：那是 `128 + 11`，程序是被 `SIGSEGV` 杀死的，`WIFEXITED` 为假，根本没有退出码。
3. **对 `status` 直接打印十进制**：你会看到 768、33280、134 这些 “编码后的数”。调试时先按十六进制打出来（`0x008b` 一眼就能拆成 sig 11 + core）。

### waitpid 的几种形态

| 调用 | 含义 |
| --- | --- |
| `waitpid(pid, &st, 0)` | 只等这个子进程，阻塞 |
| `waitpid(-1, &st, 0)` | 等任意一个子进程（`wait(&st)` 的等价物，shell 回收后台作业就用它） |
| `waitpid(pid, &st, WNOHANG)` | 不阻塞：有可回收的状态返回 pid，没有返回 `0`，出错返回 −1 |
| `waitpid(pid, &st, WUNTRACED)` | 连被信号停下的子进程也报告（`WIFSTOPPED`） |
| 已回收后再 `waitpid(pid, ...)` | `-1` + `ECHILD`（10，`No child processes`） |

`WNOHANG` 的语义值得实测一次：子进程 `usleep(200ms)` 后 `_exit(7)`，父进程在循环里轮询，返回 `0` 表示 “还没结束”，最后拿到 `pid` 与 `status=0x0700`；再 `waitpid` 一次就是 `-1` / `ECHILD`。

**zombie 与 SIGCHLD。** 子进程 `_exit` 之后内核还留着它的 `task_struct`（pid、status、资源统计），等父进程 `wait` 才释放 —— 这就是 zombie。`SIGCHLD` 的默认处置是**忽略**，但这个 “忽略” 不等于你显式设成 `SIG_IGN`：进程仍会变 zombie，只是没人处理，pid 持续占用。三个出口：父进程 `waitpid` 循环回收；装一个 `SIGCHLD` handler（里面只能 `waitpid(-1, ..., WNOHANG)` 循环，handler 里不能 `printf`）；或 `sigaction(SIGCHLD, SA_NOCLDWAIT)` / `signal(SIGCHLD, SIG_IGN)` 让内核自动回收。父进程先死则子进程成为孤儿，被 reparent 给 init（pid 1）或最近的 subreaper。

### exit 与 _exit 的差别能直接看出来

```c
atexit(bye);                 // 注册一个退出回调，打印 [atexit]
printf("hello\n");           // 接管道时还留在 stdio 缓冲区里
if (fork() == 0) _exit(0);   // 把这里换成 exit(0)，输出就多一份
wait(NULL);
```

```text
$ gcc buf.c -o buf && ./buf | cat        # 子进程 _exit
hello
[atexit] pid=25767                       # 只有父进程跑了回调
$ ./buf x | cat                          # 子进程 exit
hello
[atexit] pid=25772                       # 子进程：先跑 atexit，再刷缓冲区
hello
[atexit] pid=25770                       # 父进程
```

原因：`fork` 复制了用户态缓冲区，也复制了 `atexit` 链表；`_exit` 直接进内核，两份副本都被丢弃；`exit` 先跑回调再刷缓冲区，于是父子各写一遍。这也是 exec 失败后应该 `_exit` 而不是 `exit` 的理由。

**完整生命周期**：`Spawn = fork + execve`。父进程 fork 出子进程，子进程 execve 换成目标程序，目标程序 `_exit`，父进程 `waitpid` 回收。讲义说这些系统调用的灵活应用会在之后介绍，`testkit.c` 里也有 waitpid 的封装。

`exit` 和 `exit_group` 都能在 `syscalls(2)` 手册里看到，`strace` 能看程序究竟怎么退出。

## 自测

1. 写出 `fork()` 的三种返回值，并说明为什么必须先判 `-1`。
   <details><summary>答案</summary>

   `0` 表示当前是子进程；`> 0` 表示当前是父进程，值是子进程 pid；`-1` 表示失败，`errno` 给出原因（`EAGAIN` / `ENOMEM`）。先判 `-1` 是因为失败时没有子进程，若先判 `0`，`-1` 会落入父进程分支，父子两套逻辑都会以为自己是父进程。

   </details>

2. `execve` 成功后为什么不会返回？失败时又返回什么？
   <details><summary>答案</summary>

   因为它把当前进程的地址空间、寄存器和栈整体替换成新程序的初始状态，调用者的返回地址已经不存在，所以没有 “返回” 这个动作，成功即转入新程序入口。失败时返回 −1 并设置 `errno`（如 `ENOENT`、`EACCES`），原进程继续执行，所以常见写法是 `execve(...); perror("execve"); _exit(EXIT_FAILURE);`。

   </details>

3. 父进程 `fork` 后 `execve` 之前，子进程和父进程共享哪些东西？哪些是独立的？
   <details><summary>答案</summary>

   内存内容是复制出来的独立副本（写时复制实现，语义上是完整拷贝），寄存器现场也是独立的；但 fd 表虽然被复制，表项指向同一个打开文件描述（共享文件偏移），`atexit` 回调与信号处理函数被继承，而 pending 信号、`fcntl` 记录锁不继承。所以子进程 `write` 到同一个 fd 会接着父进程的偏移写（实测写入顺序是 `AAAABBBBCCCC`）。

   </details>

4. `waitpid(pid, &status, 0)` 返回后，`status` 能直接和 `exit` 的参数比较吗？
   <details><summary>答案</summary>

   不能。`status` 是编码过的等待状态：高 8 位是退出码，低 7 位是终止信号，bit 7 是 core dump 标志。必须先用 `WIFEXITED(status)` 判断是否正常退出，再用 `WEXITSTATUS(status)` 取出退出码。若子进程被信号杀死，则用 `WIFSIGNALED` / `WTERMSIG`。

   </details>

5. 一个子进程让父进程拿到 `status = 0x008b`，它是怎么结束的？shell 里 `echo $?` 会打什么？
   <details><summary>答案</summary>

   低 7 位 `0x0b = 11` 是 `SIGSEGV`，bit 7 置位表示 core dumped，所以 `WIFEXITED` 为假、`WIFSIGNALED` 为真：子进程被段错误杀死。shell 按 `128 + 信号号` 报，打出 `139`。这个 139 不是程序 `exit(139)` 的结果。

   </details>

6. 多线程程序里 `fork` 之后、`execve` 之前，为什么只能调 async-signal-safe 的函数？
   <details><summary>答案</summary>

   子进程只复制了调用 `fork` 的那个线程，其他线程消失，但它们可能正持有 `malloc` / stdio 内部的锁，而这些锁也作为内存被复制了过来、永远没人解锁，子进程一调 `malloc` 或 `printf` 就死锁。所以这个窗口里只能 `write`、`_exit` 这类不依赖锁的函数，或者改 `posix_spawn` / `_Fork`。

   </details>

7. `exit(256)` 和 `exit(0)` 对父进程有区别吗？
   <details><summary>答案</summary>

   没有。只有低 8 位能进 `status`，`256 & 0xff = 0`，所以两者都得到 `status = 0x0000`，`WEXITSTATUS` 都是 0，`$?` 也都是 0。反过来 `exit(-1)` 得到 255。

   </details>

8. 为什么 `./a.out` 和 `./a.out | cat` 打印的 `Hello` 行数不同？
   <details><summary>答案</summary>

   因为 stdout 的缓冲策略不同：接终端时是行缓冲，每行立刻 `write`，所以缓冲区在 `fork` 时是空的；接管道时是全缓冲，`Hello\n` 还留在用户态缓冲区里，`fork` 把缓冲区内容一起复制，每个进程退出时各刷一次，行数就变多。用 `stdbuf -o0 ./a.out | cat` 可以看到行缓冲时的结果。

   </details>

## 与实验 / 前后讲的关系

- 05 是虚拟化正片的第一讲。02 讲把程序看成状态机，03 讲把机器看成状态机，本讲第一次让操作系统**管理**状态机：复制（fork）、复位（execve）、销毁（exit）。
- 06 讲接着展开 `fork` 复制出来的那份内存——进程的地址空间，讲 `mmap`、`munmap`、`mprotect`，并解释了为什么内核半区必须映射在每个进程里（第 4 节）。
- 07 讲处理 `fork`/`execve` 时 “打开的文件” 这类操作系统状态，正式引入文件描述符。
- 与 lab：M1 直接建立在 fork/execve/exit 之上（创建、加载、回收进程），M2 涉及文件描述符的继承与 `O_CLOEXEC`，理解 “execve 不改变打开的文件” 是前提。讲义提到的 `testkit.c` 就是实验里 waitpid 封装所在；测试子进程是否正常退出时，`WIFEXITED(status) && WEXITSTATUS(status) == 0` 才算通过，三处不能省略任何一处。
- 讲义推荐 OSTEP 第 3 章 Dialogue、第 4 章 Processes、第 5 章 Process API。