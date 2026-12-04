# 05 · 程序和进程：fork / execve / exit

**一句话：** 操作系统把程序这份静态状态机描述复制、复位、销毁成进程，三个动作分别对应 fork、execve、exit。

> 视频：[05 - 程序和进程；fork, execve, exit](https://www.bilibili.com/video/BV1N8w9zJENu/)
> 讲义：[lect5.md](https://jyywiki.cn/OS/2026/lect5.md)
> 专栏：[jyy 操作系统原理 2026](/learning/jyy-os/)

## TL;DR

- 程序是语义（状态机）的静态描述，进程是它运行起来的实例；操作系统额外保存应用不可见的状态（父进程、文件、信号、缓冲区等）。
- UNIX 用 “复制状态机” 创建进程：`fork()` 完整复制内存与寄存器现场；子进程返回 0，父进程返回子进程 pid，失败返回 −1 并设置 `errno`。
- `fork()` 的安全用法只有一种：先判 `-1`，再判 `0`（子进程）和 `>0`（父进程）。
- `execve()` 是**唯一能执行程序**的系统调用，把当前进程重置成 ELF 描述的初始状态；进程号、目录、打开的文件都不变，**成功时不返回**。
- `_exit(status)` 立即销毁状态机；父进程用 `waitpid()` 取回退出状态，`status` 需要 `WIFEXITED` / `WEXITSTATUS` 解码，不能直接当返回值用。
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

所以 “父子关系” 不是靠猜的，是 `fork` 的返回值直接告诉你的。

### 关键代码 / 命令

安全使用 `fork` 的骨架，讲义原文：

```c
int pid = fork();
if (pid == -1) {
  perror("fork");
  goto fail;
} else if (pid == 0) {
  // 子进程
  execve(...);
  perror("execve");
  exit(EXIT_FAILURE);
} else {
  // 父进程
  int status;
  waitpid(pid, &status, 0);
}
```

顺序很重要：先判 `-1`。如果把 `if (pid == 0)` 写在前面，失败时 `-1` 会被当成父进程分支，父子两个状态机都去执行 “父进程” 的代码。

**进程树**：创建关系形成一棵树，A → B → C。如果 B 终止了，C 的 `ppid` 是什么？看似简单——往上提一层就行；实际复杂：子进程结束会通知父进程，通过 `SIGCHLD`，父进程可以捕获这个信号，于是 “往上提” 可能发错人。讲义给的验证方法是写一个程序创建 5 层进程树，随机让一些进程退出，观察退出前后父子关系的变化（Linux 上孤儿进程会被 reparent 到 init 或最近的 subreaper）。

**fork 的副作用：fork bomb。** `1` 变 `2`、`2` 变 `4`，指数增长，“核裂变” 迅速耗尽资源。曾经会使系统彻底卡死，现在 Linux 有 OOM 保护。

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

这个 API 没有争议：立即摧毁状态机，允许有一个返回值，返回值可以被父进程获取。实际的退出要复杂一些——有了线程之后有两种退出方式（`exit` 与 `exit_group`），libc 的 `exit()` 还会先跑 `atexit` 回调、刷 stdio 缓冲区，而 `_exit()` 直接进内核。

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
- `status` 不是退出码本身，而是一个编码：低 7 位放终止信号，高 8 位放 `exit` 的 status。所以必须用 `WIFEXITED` / `WEXITSTATUS`（或 `WIFSIGNALED` / `WTERMSIG`）解码。
- `exit(status)` 的 status 只有低 8 位有效，shell 的 `$?` 看到的也是这个值：`exit(256)` 等价于 `exit(0)`。
- 子进程退出后不会立刻消失，会变成 zombie 等父进程 `wait`；父进程先退出则子进程成为孤儿，被 reparent。
- `waitpid` 的第三个参数可以带 `WNOHANG` 做非阻塞轮询，也可以是 0 表示一直等。

**完整生命周期**：`Spawn = fork + execve`。父进程 fork 出子进程，子进程 execve 换成目标程序，目标程序 `_exit`，父进程 `waitpid` 回收。讲义说这些系统调用的灵活应用会在之后介绍，`testkit.c` 里也有 waitpid 的封装。

`exit` 和 `exit_group` 都能在 `syscalls(2)` 手册里看到，`strace` 能看程序究竟怎么退出。

## 自测

1. 写出 `fork()` 的三种返回值，并说明为什么必须先判 `-1`。
   <details><summary>答案</summary>

   `0` 表示当前是子进程；`> 0` 表示当前是父进程，值是子进程 pid；`-1` 表示失败，`errno` 给出原因。先判 `-1` 是因为失败时没有子进程，若先判 `0`，`-1` 会落入父进程分支，父子两套逻辑都会以为自己是父进程。

   </details>

2. `execve` 成功后为什么不会返回？失败时又返回什么？
   <details><summary>答案</summary>

   因为它把当前进程的地址空间、寄存器和栈整体替换成新程序的初始状态，调用者的返回地址已经不存在，所以没有 “返回” 这个动作，成功即转入新程序入口。失败时返回 −1 并设置 `errno`（如 `ENOENT`、`EACCES`），原进程继续执行，所以常见写法是 `execve(...); perror("execve"); exit(EXIT_FAILURE);`。

   </details>

3. 父进程 `fork` 后 `execve` 之前，子进程和父进程共享哪些东西？哪些是独立的？
   <details><summary>答案</summary>

   内存内容是复制出来的独立副本（写时复制实现，语义上是完整拷贝），寄存器现场也是独立的；但打开的文件描述符指向同一个打开文件描述（共享文件偏移），`ppid`、进程组、信号处理等操作系统状态按各自规则继承或复制。所以子进程 `write` 到同一个 fd 会接着父进程的偏移写。

   </details>

4. `waitpid(pid, &status, 0)` 返回后，`status` 能直接和 `exit` 的参数比较吗？
   <details><summary>答案</summary>

   不能。`status` 是编码过的等待状态：低 7 位是终止信号，高 8 位是退出码。必须先用 `WIFEXITED(status)` 判断是否正常退出，再用 `WEXITSTATUS(status)` 取出退出码。若子进程被信号杀死，则用 `WIFSIGNALED` / `WTERMSIG`。

   </details>

5. 为什么 `./a.out` 和 `./a.out | cat` 打印的 `Hello` 行数不同？
   <details><summary>答案</summary>

   因为 stdout 的缓冲策略不同：接终端时是行缓冲，每行立刻 `write`，所以缓冲区在 `fork` 时是空的；接管道时是全缓冲，`Hello\n` 还留在用户态缓冲区里，`fork` 把缓冲区内容一起复制，每个进程退出时各刷一次，行数就变多。用 `stdbuf -o0 ./a.out | cat` 可以看到行缓冲时的结果。

   </details>

## 与实验 / 前后讲的关系

- 05 是虚拟化正片的第一讲。02 讲把程序看成状态机，03 讲把机器看成状态机，本讲第一次让操作系统**管理**状态机：复制（fork）、复位（execve）、销毁（exit）。
- 06 讲接着展开 `fork` 复制出来的那份内存——进程的地址空间，讲 `mmap`、`munmap`、`mprotect`。
- 07 讲处理 `fork`/`execve` 时 “打开的文件” 这类操作系统状态，正式引入文件描述符。
- 与 lab：M1 直接建立在 fork/execve/exit 之上（创建、加载、回收进程），M2 涉及文件描述符的继承与 `O_CLOEXEC`，理解 “execve 不改变打开的文件” 是前提。讲义提到的 `testkit.c` 就是实验里 waitpid 封装所在。
- 讲义推荐 OSTEP 第 3 章 Dialogue、第 4 章 Processes、第 5 章 Process API。