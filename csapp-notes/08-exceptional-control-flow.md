# 08 · 异常控制流：异常、进程、信号、非本地跳转

**一句话：** 控制流不只 `jmp`/`call`：异常把控制交给内核，上下文切换在进程间交错，信号把内核事件通知给用户态处理函数，`setjmp`/`longjmp` 在进程内跨栈帧跳转——四层机制合称异常控制流（ECF）。

> 教材：CS:APP3e 第 8 章 Exceptional Control Flow（8.1–8.8）
> 讲义：[`14-ecf-procs.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/14-ecf-procs.pdf)（第 14 讲，2015-10-15，8.1–8.4）、[`15-ecf-signals.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/15-ecf-signals.pdf)（第 15 讲，2015-10-20，8.5–8.8）
> 视频：[15-213 Fall 2015 录像](https://scs.hosted.panopto.com/Panopto/Pages/Sessions/List.aspx#folderID=%22b96d90ae-9871-4fae-91e2-b1627b43e25e%22)
> 专栏：[CS:APP 双语笔记](/learning/csapp/)
> LAB：[Shell Lab](https://csapp.cs.cmu.edu/3e/shlab.pdf)

## TL;DR

- 异常四类：中断（异步，返回下一条指令）、陷阱/故障/中止（同步）；`syscall` 是陷阱，缺页故障重执行当前指令，一般保护故障发 `SIGSEGV`
- x86-64 系统调用号放 `%rax`（`read`=0、`write`=1、`fork`=57、`execve`=59、`kill`=62），参数依次 `%rdi,%rsi,%rdx,%r10,%r8,%r9`；返回值在 `[-4095,-1]` 即错误
- `fork` 一次调用两次返回：子进程得 0，父进程得子 PID；地址空间复制但独立，打开文件描述共享；`exit` 一次调用不返回
- `waitpid` 的状态字要用宏解码：`WIFEXITED`/`WEXITSTATUS`、`WIFSIGNALED`/`WTERMSIG`；不回收的子进程是僵尸，孤儿由 `init`（PID 1）收养
- 信号只有 pending/blocked 两个位向量，**不排队**：同种信号合并成一个；回收 handler 必须 `while (waitpid(-1, NULL, 0) > 0)` 循环；`sigsuspend` 原子地"换掩码 + 挂起 + 恢复"
- `execve` 换掉代码/数据/栈但保留 PID、打开 fd 与信号上下文；Shell Lab 的 `tsh` 要把 `SIGINT`/`SIGTSTP` 用 `kill(-pid, …)` 转发给整个前台进程组

<details markdown="1">
<summary>English</summary>

- Four exception classes: interrupts (asynchronous, return to the next instruction) and traps/faults/aborts (synchronous); `syscall` is a trap, a page fault re-executes the current instruction, a general protection fault raises `SIGSEGV`
- x86-64 syscall numbers go in `%rax` (`read`=0, `write`=1, `fork`=57, `execve`=59, `kill`=62), arguments in `%rdi,%rsi,%rdx,%r10,%r8,%r9`; a return value in `[-4095,-1]` means error
- `fork` is called once but returns twice: 0 in the child, the child's PID in the parent; the address space is duplicated but separate, open file descriptions are shared; `exit` is called once and never returns
- Decode `waitpid`'s status word with macros: `WIFEXITED`/`WEXITSTATUS`, `WIFSIGNALED`/`WTERMSIG`; an unreaped child is a zombie, orphans are adopted by `init` (PID 1)
- Signals have only pending/blocked bit vectors and are **not queued**: same-type signals coalesce into one; a reaping handler must loop `while (waitpid(-1, NULL, 0) > 0)`; `sigsuspend` atomically swaps the mask, suspends, and restores
- `execve` replaces code/data/stack but keeps the PID, open fds, and signal context; Shell Lab's `tsh` must forward `SIGINT`/`SIGTSTP` to the entire foreground process group via `kill(-pid, …)`

</details>

## 1. 异常与异常表（8.1）

异常是事件引起的、到内核的控制转移。每种事件有唯一编号 k，k 是异常表（中断向量）的下标，表项指向处理程序 k。四类：

| 类别 | 原因 | 同步/异步 | 返回行为 | Linux/x86-64 例子 |
| --- | --- | --- | --- | --- |
| 中断 interrupt | 外部 I/O 设备 | 异步 | 下一条指令 | 定时器、Ctrl-C、磁盘/网络数据到达 |
| 陷阱 trap | 有意 | 同步 | 下一条指令 | 系统调用（`syscall`）、断点 |
| 故障 fault | 无意、可能可恢复 | 同步 | 重执行当前指令，或终止 | 缺页（恢复后重执行）、一般保护故障（发 `SIGSEGV`） |
| 中止 abort | 无意、不可恢复 | 同步 | 终止程序 | 非法指令、机器检查 |

系统调用是陷阱：`%rax` 放调用号，`syscall` 指令陷入内核，返回值回 `%rax`。讲义例：`open` 是 2 号，glibc 的 `__open` 里 `mov $0x2,%eax` 后 `syscall`，再 `cmp $0xfffffffffffff001,%rax`——内核用 `[-4095,-1]` 的负值表示错误，封装层据此置 `errno` 并返回 −1。故障两副面孔：写 `a[500]` 缺页，内核换入页后**重执行**那条 `movl`；越界写 `a[5000]` 触发一般保护故障，发 `SIGSEGV` 终止。除零发 `SIGFPE`。

<details markdown="1">
<summary>English</summary>

An exception is a transfer of control to the kernel in response to an event. Each event type has a unique number k, an index into the exception table (interrupt vector) whose entry points to handler k. Four classes:

| Class | Cause | Sync/async | Return behavior | Linux/x86-64 examples |
| --- | --- | --- | --- | --- |
| Interrupt | External I/O device | Asynchronous | Next instruction | Timer, Ctrl-C, disk/network data arrival |
| Trap | Intentional | Synchronous | Next instruction | System call (`syscall`), breakpoint |
| Fault | Unintentional, possibly recoverable | Synchronous | Re-execute current instruction, or abort | Page fault (re-execute after recovery), general protection fault (raises `SIGSEGV`) |
| Abort | Unintentional, unrecoverable | Synchronous | Terminates the program | Illegal instruction, machine check |

System calls are traps: the number goes in `%rax`, the `syscall` instruction enters the kernel, the result comes back in `%rax`. The lecture's example: `open` is number 2; glibc's `__open` does `mov $0x2,%eax` then `syscall`, then `cmp $0xfffffffffffff001,%rax` — the kernel signals errors with negative values in `[-4095,-1]`, and the wrapper sets `errno` and returns −1 accordingly. A fault has two faces: writing `a[500]` page-faults, and after swapping the page in the kernel **re-executes** the `movl`; an out-of-bounds write to `a[5000]` raises a general protection fault and `SIGSEGV` terminates the process. Divide-by-zero raises `SIGFPE`.

</details>

## 2. 进程与上下文切换（8.2）

进程是运行中程序的实例，提供两个抽象：**逻辑控制流**（好像独占 CPU，靠上下文切换）与**私有地址空间**（好像独占内存，靠虚拟内存）。流在时间上重叠即并发：单核交错，多核可真并行。内核不是独立进程，而是驻留内存的代码，在某个进程上下文里执行。用户态/内核态由 `%cs` 低 2 位模式位区分（教材 8.2.4）：特权指令（改页表基址、I/O 等）只能在内核态执行。上下文切换三步：保存当前寄存器与页表信息 → 调度下一个进程 → 恢复寄存器并切换地址空间；一切切换都由异常处理程序发起（讲义 15）。

<details markdown="1">
<summary>English</summary>

A process is an instance of a running program, providing two abstractions: a **logical control flow** (as if it owned the CPU, via context switching) and a **private address space** (as if it owned memory, via virtual memory). Flows overlapping in time are concurrent: interleaved on a single core, truly parallel on multicore. The kernel is not a separate process but memory-resident code executing in some process's context. User vs kernel mode is distinguished by the mode bits in the low 2 bits of `%cs` (textbook 8.2.4): privileged instructions (changing the page-table base, I/O, etc.) run only in kernel mode. A context switch has three steps: save current registers and page-table state → schedule the next process → restore registers and switch address spaces; every switch is initiated by an exception handler (lecture 15).

</details>

## 3. 错误处理与 fork/exit（8.3–8.4.2）

Linux 系统级函数出错返回 −1 并置全局 `errno`；铁律：检查每个系统级函数的返回值。讲义用 Stevens 风格封装（`csapp.c`）简化：

```c
void unix_error(char *msg) /* Unix-style error */
{
    fprintf(stderr, "%s: %s\n", msg, strerror(errno));
    exit(0);
}
pid_t Fork(void)
{
    pid_t pid;
    if ((pid = fork()) < 0)
        unix_error("Fork error");
    return pid;
}
```

`getpid`/`getppid` 取自身/父进程 PID。进程三态：运行、停止（被信号挂起）、终止。终止三因：收到默认动作为终止的信号、从 `main` 返回、调 `exit(status)`（约定 0 正常）。`exit` 一次调用不返回，会冲刷 stdio 缓冲；`_exit`（60 号系统调用）直接终止。`fork` 一次调用两次返回：子进程返回 0，父进程返回子 PID；子进程得到父进程地址空间的**独立副本**（此后各自修改互不影响），但打开文件描述是共享的（父子写同一 stdout）。讲义 `fork.c`（`14-ecf-procs.tar`，`gcc -Og -o fork fork.c csapp.c`）：

```c
#include "csapp.h"
int main()
{
    pid_t pid;
    int x = 1;
    pid = Fork();
    if (pid == 0) {  /* Child */
        printf("child : x=%d\n", ++x);
        exit(0);
    }
    /* Parent */
    printf("parent: x=%d\n", --x);
    exit(0);
}
/* 实测输出（父子先后顺序不定）：parent: x=0 与 child : x=2 */
```

用进程图推理偏序：任何拓扑排序都是可行全序，不要假设父先子后。

<details markdown="1">
<summary>English</summary>

Linux system-level functions return −1 on error and set the global `errno`; the hard rule: check every system-level return value. The lecture simplifies with Stevens-style wrappers (`csapp.c`):

```c
void unix_error(char *msg) /* Unix-style error */
{
    fprintf(stderr, "%s: %s\n", msg, strerror(errno));
    exit(0);
}
pid_t Fork(void)
{
    pid_t pid;
    if ((pid = fork()) < 0)
        unix_error("Fork error");
    return pid;
}
```

`getpid`/`getppid` return the process's own/parent PID. Three process states: running, stopped (suspended by a signal), terminated. Three ways to terminate: receiving a signal whose default action terminates, returning from `main`, calling `exit(status)` (0 means normal by convention). `exit` is called once and never returns, flushing stdio buffers; `_exit` (syscall 60) terminates directly. `fork` is called once but returns twice: 0 in the child, the child's PID in the parent; the child gets a **separate copy** of the parent's address space (later modifications are independent), but open file descriptions are shared (parent and child write the same stdout). The lecture's `fork.c` (`14-ecf-procs.tar`, `gcc -Og -o fork fork.c csapp.c`):

```c
#include "csapp.h"
int main()
{
    pid_t pid;
    int x = 1;
    pid = Fork();
    if (pid == 0) {  /* Child */
        printf("child : x=%d\n", ++x);
        exit(0);
    }
    /* Parent */
    printf("parent: x=%d\n", --x);
    exit(0);
}
/* 实测输出（父子先后顺序不定）：parent: x=0 与 child : x=2 */
```

Reason about the partial order with process graphs: any topological sort is a feasible total order — never assume the parent runs first.

</details>

## 4. 回收、等待与 execve（8.4.3–8.4.6）

终止未回收的进程是僵尸，仍占退出状态与内核表项；父进程 `wait`/`waitpid` 回收后内核才删除。父进程先死，孤儿由 `init`（PID 1）收养——故只有 shell/服务器等长命进程必须显式回收。`waitpid(pid, &status, options)`：`pid>0` 等指定子进程，`-1` 等任意一个；状态字不是退出码，要用 `<sys/wait.h>` 的宏解码。可跑示例（配 `csapp.c`，`gcc -Og -o waitdemo waitdemo.c csapp.c`）：

```c
#include "csapp.h"
int main(void) {
    pid_t pid; int status, i;
    for (i = 0; i < 2; i++)
        if ((pid = Fork()) == 0)
            exit(100+i);              /* child i exits with status 100+i */
    if ((pid = Fork()) == 0) {
        kill(getpid(), SIGKILL);      /* third child dies by signal */
        exit(0);
    }
    while ((pid = waitpid(-1, &status, 0)) > 0) {
        if (WIFEXITED(status))
            printf("child %d exited, status=%d\n", pid, WEXITSTATUS(status));
        else if (WIFSIGNALED(status))
            printf("child %d killed by signal %d\n", pid, WTERMSIG(status));
    }
    return 0;
}
/* 实测：两行 exited, status=100/101，一行 killed by signal 9（PID 每次不同） */
```

`sleep(n)` 挂起 n 秒，被信号打断会提前返回；`pause()` 挂起直到捕获一个信号。`execve(filename, argv, envp)` 在当前进程里加载新程序：覆盖代码/数据/栈，但**保留 PID、打开 fd 与信号上下文**；成功则一次调用不返回，失败才返回 −1。`argv` 以 NULL 结尾、约定 `argv[0]==filename`，`envp` 是 `name=value` 串（全局 `environ`）。shell 的模式就是 `fork` + 子进程 `execve` + 父进程 `waitpid`（讲义 `shellex.c` 的 `eval`）。`fork` 前记得 `fflush`：stdio 缓冲在用户态，会被 `fork` 复制。实测：`printf("before fork")`（无换行）后 `fork`，父子各冲刷一次，输出两遍 `before fork`；先 `fflush(stdout)` 即可避免。

<details markdown="1">
<summary>English</summary>

A terminated but unreaped process is a zombie, still holding its exit status and kernel table entries; the kernel deletes it only after the parent reaps it with `wait`/`waitpid`. If the parent dies first, orphans are adopted by `init` (PID 1) — so only long-running processes like shells/servers must reap explicitly. `waitpid(pid, &status, options)`: `pid>0` waits for a specific child, `-1` for any; the status word is not the exit code — decode it with the `<sys/wait.h>` macros. Runnable example (with `csapp.c`, `gcc -Og -o waitdemo waitdemo.c csapp.c`):

```c
#include "csapp.h"
int main(void) {
    pid_t pid; int status, i;
    for (i = 0; i < 2; i++)
        if ((pid = Fork()) == 0)
            exit(100+i);              /* child i exits with status 100+i */
    if ((pid = Fork()) == 0) {
        kill(getpid(), SIGKILL);      /* third child dies by signal */
        exit(0);
    }
    while ((pid = waitpid(-1, &status, 0)) > 0) {
        if (WIFEXITED(status))
            printf("child %d exited, status=%d\n", pid, WEXITSTATUS(status));
        else if (WIFSIGNALED(status))
            printf("child %d killed by signal %d\n", pid, WTERMSIG(status));
    }
    return 0;
}
/* 实测：两行 exited, status=100/101，一行 killed by signal 9（PID 每次不同） */
```

`sleep(n)` suspends for n seconds and returns early if interrupted by a signal; `pause()` suspends until a signal is caught. `execve(filename, argv, envp)` loads a new program into the current process: it overwrites code/data/stack but **keeps the PID, open fds, and signal context**; on success it is called once and never returns, returning −1 only on error. `argv` is NULL-terminated with the convention `argv[0]==filename`; `envp` holds `name=value` strings (the global `environ`). A shell is exactly `fork` + child `execve` + parent `waitpid` (the `eval` in the lecture's `shellex.c`). Remember `fflush` before `fork`: stdio buffers live in user space and get duplicated by `fork`. Measured: `printf("before fork")` (no newline) followed by `fork` prints `before fork` twice, once per process flushing; `fflush(stdout)` first avoids it.

</details>

## 5. 信号：术语、发送与接收（8.5.1–8.5.4）

信号是通知进程事件发生的小消息，内容只有类型 ID 与到达事实。常用信号（讲义表 + 本机头文件核对）：

| ID | 名字 | 默认动作 | 对应事件 |
| --- | --- | --- | --- |
| 2 | `SIGINT` | 终止 | 用户按 Ctrl-C |
| 9 | `SIGKILL` | 终止（不可捕获/忽略） | 强制杀死 |
| 11 | `SIGSEGV` | 终止并转储 | 非法内存引用 |
| 14 | `SIGALRM` | 终止 | 定时器到期 |
| 17 | `SIGCHLD` | 忽略 | 子进程停止或终止 |
| 20 | `SIGTSTP` | 停止 | 用户按 Ctrl-Z |

内核为每个进程维护 pending 与 blocked 两个位向量：发送 = 置 pending 位；接收 = 清 pending 位并做出反应（忽略/终止/捕获）。**信号不排队**：同种信号已 pending 时再来一个会被丢弃（合并），所以不能用信号计数事件。接收发生在内核准备返回用户态时：算 `pnb = pending & ~blocked`，非零则取最小位 k 强制接收，处理完再查，直到 `pnb==0` 才回到被中断的指令。发送途径：内核检测事件（除零、子进程终止）；进程调 `kill(pid, sig)`（`/bin/kill -9 -24817` 发给整个进程组 24817）；`raise` 发给自己；`alarm` 预约 `SIGALRM`；`sigqueue` 可附带一个值。Ctrl-C/Ctrl-Z 由内核发 `SIGINT`/`SIGTSTP` 给**前台进程组**的每个进程（`getpgrp`/`setpgid` 管理进程组）。补充（`man 7 signal`）：标准信号不排队，实时信号（`SIGRTMIN`–`SIGRTMAX`）可以排队。

<details markdown="1">
<summary>English</summary>

A signal is a small message notifying a process that an event occurred; its only content is the type ID and the fact of arrival. Common signals (lecture table, cross-checked against local headers):

| ID | Name | Default action | Event |
| --- | --- | --- | --- |
| 2 | `SIGINT` | Terminate | User typed Ctrl-C |
| 9 | `SIGKILL` | Terminate (cannot be caught/ignored) | Forced kill |
| 11 | `SIGSEGV` | Terminate and dump core | Invalid memory reference |
| 14 | `SIGALRM` | Terminate | Timer expired |
| 17 | `SIGCHLD` | Ignore | Child stopped or terminated |
| 20 | `SIGTSTP` | Stop | User typed Ctrl-Z |

The kernel keeps pending and blocked bit vectors per process: sending sets the pending bit; receiving clears it and reacts (ignore/terminate/catch). **Signals are not queued**: if a signal of type k is already pending, further k signals are discarded (coalesced) — so signals cannot count events. Reception happens when the kernel is about to return to user mode: it computes `pnb = pending & ~blocked`; if nonzero, it forces receipt of the lowest set bit k, repeats until `pnb==0`, then resumes the interrupted instruction. Sending paths: the kernel detects an event (divide error, child termination); a process calls `kill(pid, sig)` (`/bin/kill -9 -24817` targets the whole process group 24817); `raise` sends to itself; `alarm` schedules `SIGALRM`; `sigqueue` can attach a value. Ctrl-C/Ctrl-Z make the kernel send `SIGINT`/`SIGTSTP` to every process in the **foreground process group** (`getpgrp`/`setpgid` manage groups). Aside (`man 7 signal`): standard signals are not queued; real-time signals (`SIGRTMIN`–`SIGRTMAX`) can be.

</details>

## 6. 处理函数与并发 bug（8.5.5–8.5.7）

用 `sigaction` 安装处理函数；`csapp.c` 的 `Signal` 封装设 `sa_flags = SA_RESTART`（尽可能自动重启被打断的系统调用）并阻塞同种信号。处理函数是与主程序并发的逻辑流，共享全局数据，讲义守则 G0–G5：尽量简单（置标志就返回）；只调异步信号安全函数——`write`、`_exit`、`waitpid`、`kill` 安全，`printf`、`malloc`、`exit` **不安全**（`write` 是唯一安全的输出函数，格式化输出用 `csapp.c` 的 SIO）；保存恢复 `errno`；访问共享结构前临时阻塞信号；全局变量声明 `volatile`，标志用 `volatile sig_atomic_t`。

经典 bug 一：用 `SIGCHLD` 计数——信号不排队，两子进程几乎同时退出只收到一个 `SIGCHLD`；修正：handler 里循环回收 `while ((pid = waitpid(-1, NULL, 0)) > 0) { deletejob(pid); }`，直到返回 −1 且 `errno==ECHILD`。bug 二：`addjob`/`deletejob` 竞争——子进程可能在 `addjob` 前退出并被 handler `deletejob`。修正（讲义 `procmask2.c`）：`fork` 前阻塞 `SIGCHLD`，`addjob` 后解除；子进程继承掩码，`execve` 前自行解除。竞争注意：handler 可能抢走 `waitfg` 正等的子进程，使其 `waitpid` 返回 −1（`ECHILD`）；慢系统调用被打断会返回 −1 且 `errno==EINTR`，必须检查。Shell Lab writeup 建议分工：`waitfg` 用围绕 `sleep` 的忙等循环，`sigchld_handler` 每次只调一次 `waitpid`，回收集中在 handler。显式等信号：`while (!pid) pause();` 有竞争（信号可落在检查与 `pause` 之间），`sleep(1)` 轮询太慢；正解 `sigsuspend(&prev)`：原子地换掩码、挂起、恢复原掩码，等价于不可打断的 `sigprocmask(SIG_SETMASK, &mask, &prev); pause(); sigprocmask(SIG_SETMASK, &prev, NULL);`。

<details markdown="1">
<summary>English</summary>

Install handlers with `sigaction`; the `Signal` wrapper in `csapp.c` sets `sa_flags = SA_RESTART` (auto-restart interrupted syscalls where possible) and blocks signals of the type being handled. A handler is a logical flow concurrent with the main program, sharing global data; the lecture's guidelines G0–G5: keep handlers simple (set a flag and return); call only async-signal-safe functions — `write`, `_exit`, `waitpid`, `kill` are safe, `printf`, `malloc`, `exit` are **not** (`write` is the only safe output function; use the SIO package in `csapp.c` for formatted output); save and restore `errno`; temporarily block signals around shared-data accesses; declare globals `volatile` and flags `volatile sig_atomic_t`.

Classic bug one: counting with `SIGCHLD` — signals don't queue, so two children exiting nearly simultaneously deliver one `SIGCHLD`; fix: loop in the handler, `while ((pid = waitpid(-1, NULL, 0)) > 0) { deletejob(pid); }`, until it returns −1 with `errno==ECHILD`. Bug two: the `addjob`/`deletejob` race — the child may exit and be `deletejob`'d before the parent's `addjob`. Fix (lecture `procmask2.c`): block `SIGCHLD` before `fork`, unblock after `addjob`; the child inherits the mask and unblocks before `execve`. Race note: the handler may reap the very child `waitfg` is waiting for, making its `waitpid` return −1 (`ECHILD`); interrupted slow syscalls return −1 with `errno==EINTR`, which must be checked. The Shell Lab writeup's recommended split: `waitfg` uses a busy loop around `sleep`, `sigchld_handler` makes exactly one `waitpid` call per invocation, concentrating reaping in the handler. Explicitly waiting for a signal: `while (!pid) pause();` races (the signal can land between the check and `pause`), and `sleep(1)` polling is too slow; the right tool is `sigsuspend(&prev)`: atomically swap the mask, suspend, restore — equivalent to an uninterruptible `sigprocmask(SIG_SETMASK, &mask, &prev); pause(); sigprocmask(SIG_SETMASK, &prev, NULL);`.

</details>

## 7. 非本地跳转与工具（8.6–8.8）

`setjmp(buf)` 把当前寄存器上下文、栈指针、PC 存进 `jmp_buf`，首次返回 0；`longjmp(buf, i)` 恢复这些状态，让那次 `setjmp` "再次返回"，这次返回 i——一次调用不返回。用途：从深层嵌套直接跳回错误恢复点（讲义 `setjmp.c` 的 `switch(setjmp(buf))`）。限制：只能跳回**已调用未返回**的函数（栈纪律）；恢复寄存器/SP/PC，不恢复内存/堆状态；期间被修改的非 `volatile` 自动变量值不确定。信号处理函数里跳转要用 `sigsetjmp(buf, 1)`/`siglongjmp`：额外保存/恢复信号掩码（讲义 `restart.c`：Ctrl-C 后跳回主循环重启）。

工具（教材 8.7，本机实测输出形状）：

| 工具 | 命令示例 | 看到什么 |
| --- | --- | --- |
| `strace` | `strace -f -e trace=process ./prog` | 逐行系统调用：`execve("./prog", ["./prog"], …) = 0`、`exit_group(3)` |
| `ps` | `ps -o pid,ppid,stat,cmd` | 进程快照；STAT 列 S/T/R，僵尸显示 `<defunct>` |
| `top` | `top -b -n1` | 头部负载/内存 + 每进程 `%CPU %MEM` 表 |
| `pmap` | `pmap -x PID` | 地址空间映射：Address Kbytes RSS Dirty Mode Mapping |
| `/proc` | `cat /proc/PID/status` | 每进程目录：状态、映射、cmdline 等 |
| `pstree` | `pstree -p` | 进程层级树（讲义 15 提到） |

<details markdown="1">
<summary>English</summary>

`setjmp(buf)` saves the current register context, stack pointer, and PC into a `jmp_buf` and returns 0 the first time; `longjmp(buf, i)` restores that state, making the earlier `setjmp` "return again", this time with value i — called once, never returns. Use: jump straight out of deep nesting to an error-recovery point (the `switch(setjmp(buf))` in the lecture's `setjmp.c`). Limits: you can only jump into a function that was called but has not returned (stack discipline); registers/SP/PC are restored, memory/heap state is not, and non-`volatile` automatic variables modified in between have indeterminate values. Jumping out of a signal handler requires `sigsetjmp(buf, 1)`/`siglongjmp`, which additionally save/restore the signal mask (lecture `restart.c`: after Ctrl-C, jump back and restart the main loop).

Tools (textbook 8.7, output shapes measured locally):

| Tool | Example command | What you see |
| --- | --- | --- |
| `strace` | `strace -f -e trace=process ./prog` | One line per syscall: `execve("./prog", ["./prog"], …) = 0`, `exit_group(3)` |
| `ps` | `ps -o pid,ppid,stat,cmd` | Process snapshot; STAT column S/T/R, zombies shown as `<defunct>` |
| `top` | `top -b -n1` | Load/memory header plus a per-process `%CPU %MEM` table |
| `pmap` | `pmap -x PID` | Address-space mappings: Address Kbytes RSS Dirty Mode Mapping |
| `/proc` | `cat /proc/PID/status` | Per-process directory: status, maps, cmdline, etc. |
| `pstree` | `pstree -p` | Process hierarchy tree (mentioned in lecture 15) |

</details>

## 与 LAB

| LAB | 入口 | 关键约束 | 常见坑 |
| --- | --- | --- | --- |
| Shell Lab | [shlab.pdf](https://csapp.cs.cmu.edu/3e/shlab.pdf) / [shlab-handout.tar](https://csapp.cs.cmu.edu/3e/shlab-handout.tar) | 补全 `tsh.c` 的 `eval`/`builtin_cmd`/`do_bgfg`/`waitfg`/`sigchld_handler`/`sigint_handler`/`sigtstp_handler`；内建 `quit`/`fg`/`bg`/`jobs`（`%JID` 或 PID）；Ctrl-C/Ctrl-Z 转发 `SIGINT`/`SIGTSTP` 给整个前台进程组；回收所有僵尸；不支持管道/重定向 | `kill(pid,…)` 只杀一个进程，必须 `kill(-pid,…)`（sdriver 专测）；子进程 `execve` 前要 `setpgid(0,0)`，否则 Ctrl-C 连 shell 一起杀；`fork` 前阻塞 `SIGCHLD`、`addjob` 后解除，子进程 `execve` 前解除（子继承阻塞掩码）；用信号计数子进程（不排队）；handler 里调 `printf`/`malloc`（非异步信号安全）；`waitpid` 不查 −1/`EINTR`/`ECHILD`；在 tsh 里跑 vi/less 会搅乱终端 |

writeup 的推荐分工：`waitfg` 用围绕 `sleep` 的忙等循环，`sigchld_handler` 每次只调一次 `waitpid`；`WUNTRACED`/`WNOHANG` 选项有用。自测：`./sdriver.pl -t trace01.txt -s ./tsh -a "-p"`，逐条 trace 对照 `tshref` 输出。

<details markdown="1">
<summary>English</summary>

| Lab | Entry | Key constraints | Common pitfalls |
| --- | --- | --- | --- |
| Shell Lab | [shlab.pdf](https://csapp.cs.cmu.edu/3e/shlab.pdf) / [shlab-handout.tar](https://csapp.cs.cmu.edu/3e/shlab-handout.tar) | Complete `eval`/`builtin_cmd`/`do_bgfg`/`waitfg`/`sigchld_handler`/`sigint_handler`/`sigtstp_handler` in `tsh.c`; builtins `quit`/`fg`/`bg`/`jobs` (`%JID` or PID); forward `SIGINT`/`SIGTSTP` from Ctrl-C/Ctrl-Z to the whole foreground process group; reap all zombies; no pipes/redirection required | `kill(pid,…)` kills only one process — use `kill(-pid,…)` (sdriver tests this); the child must `setpgid(0,0)` before `execve`, or Ctrl-C kills the shell too; block `SIGCHLD` before `fork`, unblock after `addjob`, and the child unblocks before `execve` (children inherit the blocked mask); counting children via signals (no queueing); calling `printf`/`malloc` in handlers (not async-signal-safe); ignoring −1/`EINTR`/`ECHILD` from `waitpid`; running vi/less inside tsh wrecks terminal settings |

The writeup's recommended split: `waitfg` uses a busy loop around `sleep`, `sigchld_handler` makes exactly one `waitpid` call per invocation; `WUNTRACED`/`WNOHANG` are useful. Self-test: `./sdriver.pl -t trace01.txt -s ./tsh -a "-p"`, comparing against `tshref` output trace by trace.

</details>

## 参考

- 教材：第 8 章 8.1 Exceptions / 8.2 Processes / 8.3 System Call Error Handling / 8.4 Process Control / 8.5 Signals / 8.6 Nonlocal Jumps / 8.7 Tools for Manipulating Processes / 8.8 Summary
- 讲义：[`14-ecf-procs.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/14-ecf-procs.pdf)（第 14 讲，2015-10-15，教材 8.1–8.4）、[`15-ecf-signals.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/15-ecf-signals.pdf)（第 15 讲，2015-10-20，教材 8.5–8.8；`%cs` 模式位属教材 8.2.4，f15 讲义未展开）
- 代码：[`14-ecf-procs.tar`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/code/14-ecf-procs.tar)（`fork.c`/`forks.c`/`csapp.c`）、[`15-ecf-signals.tar`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/code/15-ecf-signals.tar)（`shellex.c`/`sigint.c`/`procmask1.c`/`procmask2.c`/`sigsuspend.c`/`setjmp.c`/`restart.c`）
- 一手材料：[官方 LAB 页](https://csapp.cs.cmu.edu/3e/labs.html)、[Shell Lab writeup](https://csapp.cs.cmu.edu/3e/shlab.pdf)、`man 7 signal`（异步信号安全函数表、实时信号排队）、[教材前言与目录](https://csapp.cs.cmu.edu/3e/pieces/preface3e.pdf)
- 本机环境：x86-64 Linux，gcc (GCC) 16.2.1 20260810；代码与命令均实测

<details markdown="1">
<summary>English</summary>

- Textbook: chapter 8, 8.1 Exceptions / 8.2 Processes / 8.3 System Call Error Handling / 8.4 Process Control / 8.5 Signals / 8.6 Nonlocal Jumps / 8.7 Tools for Manipulating Processes / 8.8 Summary
- Lectures: [`14-ecf-procs.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/14-ecf-procs.pdf) (lecture 14, 2015-10-15, textbook 8.1–8.4), [`15-ecf-signals.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/15-ecf-signals.pdf) (lecture 15, 2015-10-20, textbook 8.5–8.8; the `%cs` mode bits belong to textbook 8.2.4 and are not expanded in the f15 slides)
- Code: [`14-ecf-procs.tar`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/code/14-ecf-procs.tar) (`fork.c`/`forks.c`/`csapp.c`), [`15-ecf-signals.tar`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/code/15-ecf-signals.tar) (`shellex.c`/`sigint.c`/`procmask1.c`/`procmask2.c`/`sigsuspend.c`/`setjmp.c`/`restart.c`)
- Primary sources: [official lab page](https://csapp.cs.cmu.edu/3e/labs.html), [Shell Lab writeup](https://csapp.cs.cmu.edu/3e/shlab.pdf), `man 7 signal` (async-signal-safe function list, real-time signal queueing), [preface and table of contents](https://csapp.cs.cmu.edu/3e/pieces/preface3e.pdf)
- Local environment: x86-64 Linux, gcc (GCC) 16.2.1 20260810; all code and commands measured

</details>
