# 10 · 系统级 I/O：一切皆文件

**一句话：** Unix I/O 把所有设备都建模成字节序列文件，用文件描述符访问；`read`/`write` 的短计数是常态不是错误，描述符表 → 打开文件表 → v-node 表这三层结构决定了共享与重定向的行为。

> 教材：CS:APP3e 第 10 章 System-Level I/O（10.1–10.11）
> 讲义：[`16-io.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/16-io.pdf)（第 16 讲，2015-10-22）。注意讲次故意排在教材顺序之前：第 16 讲布置 Shell Lab（第 8/10 章），它在第 19 讲布置 Malloc Lab（第 9 章）之前到期，所以 I/O 先于虚拟内存讲
> 视频：[15-213 Fall 2015 录像](https://scs.hosted.panopto.com/Panopto/Pages/Sessions/List.aspx#folderID=%22b96d90ae-9871-4fae-91e2-b1627b43e25e%22)
> 专栏：[CS:APP 双语笔记](/learning/csapp/)
> LAB：[Shell Lab](https://csapp.cs.cmu.edu/3e/shlab.pdf) / [Proxy Lab](https://csapp.cs.cmu.edu/3e/proxylab.pdf)

## TL;DR

- Linux 文件是 m 个字节的序列；所有 I/O 设备都是文件（`/dev/sda2`、`/dev/tty2`），连内核数据结构也通过 `/proc` 暴露；fd 0/1/2 是 stdin/stdout/stderr
- `read` 返回 0 表示 EOF；短计数（返回值 < 请求字节数）是常态：EOF、终端按行读、网络 socket 都会出现；磁盘读写除 EOF 外不会短计数；`EINTR` 要重试
- RIO 两套：`rio_readn`/`rio_writen` 无缓冲（readn 只在 EOF 短计数）；`rio_readlineb`/`rio_readnb` 带缓冲，状态放在 `rio_t`（含 8192 B `rio_buf`），同一 fd 上不要与 `rio_readn` 混用
- `stat`/`fstat` 读元数据：`st_mode` 含类型与权限位，`S_ISREG`/`S_ISDIR` 判类型；`readdir` 返回的是名字不是路径
- 三层表：描述符表（每进程）→ 打开文件表（全进程共享，含文件位置与 refcnt）→ v-node 表（共享）；`fork` 共享表项使 refcnt+1，`dup2(oldfd, newfd)` 复制描述符表项
- stdio 在用户态缓冲：`printf` 攒到 `\n`/`fflush`/`exit` 才 `write`；`fork` 复制缓冲导致重复输出；socket 用 RIO，信号处理函数里只用 Unix I/O

<details markdown="1">
<summary>English</summary>

- A Linux file is a sequence of m bytes; every I/O device is a file (`/dev/sda2`, `/dev/tty2`), even kernel data structures are exposed via `/proc`; fds 0/1/2 are stdin/stdout/stderr
- `read` returning 0 means EOF; short counts (return value < requested bytes) are normal: EOF, line-buffered terminal reads, and network sockets all produce them; disk reads/writes never short-count except at EOF; retry on `EINTR`
- RIO comes in two flavors: `rio_readn`/`rio_writen` are unbuffered (readn short-counts only at EOF); `rio_readlineb`/`rio_readnb` are buffered with state in a `rio_t` (including an 8192 B `rio_buf`); never interleave them with `rio_readn` on the same fd
- `stat`/`fstat` read metadata: `st_mode` holds type and permission bits, `S_ISREG`/`S_ISDIR` test the type; `readdir` returns names, not paths
- Three tables: descriptor table (per process) → open file table (shared by all processes, holding file position and refcnt) → v-node table (shared); `fork` shares the entries and bumps refcnt, `dup2(oldfd, newfd)` copies a descriptor table entry
- stdio buffers in user space: `printf` accumulates until `\n`/`fflush`/`exit` triggers a `write`; `fork` duplicates the buffer causing doubled output; use RIO on sockets and only Unix I/O inside signal handlers

</details>

## 1. Unix I/O 与文件类型（10.1–10.2）

内核用 Unix I/O 这一组简单系统调用导出所有 I/O：`open`/`close`、`read`/`write`、`lseek`（改当前文件位置 k，即下次读写的字节下标）。文件类型：普通文件（任意数据）、目录（文件名 → 文件的链接数组，至少含 `.` 与 `..`）、socket（跨机器进程通信）；此外还有命名管道（FIFO）、符号链接、字符/块设备。应用区分文本与二进制，内核不区分：文本文件只是含 ASCII/Unicode 的普通文件，文本行以 `\n`（0x0a，LF）结尾；Windows 与 Internet 协议用 `\r\n`（0x0d 0x0a）。目录层级以 `/` 为根，内核为每个进程维护当前工作目录（cwd），路径分绝对（以 `/` 开头）与相对。

<details markdown="1">
<summary>English</summary>

The kernel exports all I/O through the simple Unix I/O syscalls: `open`/`close`, `read`/`write`, and `lseek` (which changes the current file position k, the byte index of the next read/write). File types: regular files (arbitrary data), directories (arrays of links mapping filenames to files, always containing at least `.` and `..`), and sockets (communication with processes on other machines); plus named pipes (FIFOs), symbolic links, and character/block devices. Applications distinguish text from binary; the kernel does not: a text file is just a regular file containing ASCII/Unicode, and a text line ends with `\n` (0x0a, LF); Windows and Internet protocols use `\r\n` (0x0d 0x0a). The directory hierarchy is rooted at `/`; the kernel keeps a current working directory (cwd) per process, and pathnames are absolute (starting with `/`) or relative.

</details>

## 2. 打开、关闭与读写（10.3–10.4）

`open` 把文件名变成 fd（失败返回 −1）；shell 启动的进程自带 0/1/2 三个打开的 fd。标志：`O_RDONLY`/`O_WRONLY`/`O_RDWR` 选访问方式，`O_CREAT`（不存在则创建，需第三参 mode，如 `S_IRUSR|S_IWUSR`）、`O_TRUNC`（清空）、`O_APPEND`（每次写前移到末尾）。`close` 也要查返回值——多线程里关闭已关闭的 fd 是灾难。`read(fd, buf, n)` 从当前位置拷贝至多 n 字节并推进位置，返回 `ssize_t`：−1 出错，0 是 EOF，**短计数不是错误**。`write` 同理。讲义的逐字节拷贝（`16-io.tar` 的 `cpstdin.c`）：

```c
/* cpstdin.c — gcc -Og -o cpstdin cpstdin.c csapp.c */
#include "csapp.h"

int main(void)
{
    char c;
    while (Read(STDIN_FILENO, &c, 1) != 0)
        Write(STDOUT_FILENO, &c, 1);
    exit(0);
}
```

短计数何时出现：读到 EOF、从终端读文本行、读写网络 socket；何时不出现：读磁盘文件（除 EOF）、写磁盘文件。最佳实践：永远为短计数留后路。被信号打断的慢系统调用返回 −1 且 `errno==EINTR`，应重试（第 8 章）。

<details markdown="1">
<summary>English</summary>

`open` turns a filename into an fd (−1 on error); processes started by a shell begin with fds 0/1/2 already open. Flags: `O_RDONLY`/`O_WRONLY`/`O_RDWR` choose the access mode; `O_CREAT` (create if missing, requiring a third mode argument such as `S_IRUSR|S_IWUSR`), `O_TRUNC` (truncate), `O_APPEND` (seek to end before each write). Check `close`'s return value too — closing an already-closed fd is a disaster in threaded programs. `read(fd, buf, n)` copies up to n bytes from the current position and advances it, returning `ssize_t`: −1 on error, 0 at EOF, and **a short count is not an error**. `write` behaves the same. The lecture's byte-at-a-time copy (`cpstdin.c` from `16-io.tar`):

```c
/* cpstdin.c — gcc -Og -o cpstdin cpstdin.c csapp.c */
#include "csapp.h"

int main(void)
{
    char c;
    while (Read(STDIN_FILENO, &c, 1) != 0)
        Write(STDOUT_FILENO, &c, 1);
    exit(0);
}
```

When short counts occur: hitting EOF, reading text lines from a terminal, reading/writing network sockets. When they never occur: reading disk files (except EOF) and writing disk files. Best practice: always allow for short counts. A slow syscall interrupted by a signal returns −1 with `errno==EINTR` and should be retried (Chapter 8).

</details>

## 3. RIO 包（10.5）

RIO（健壮 I/O）是教材封装（`csapp.c`），专治短计数与 EINTR。无缓冲的 `rio_readn(fd, buf, n)` 循环 `read` 直到凑满 n 字节或 EOF（EINTR 时重试），只在 EOF 返回短计数——所以**只适合已知字节数的二进制传输**；`rio_writen` 永不短计数。它解决不了读文本行：行长未知，readn 要么阻塞等不够的字节，要么一次读过头把下一行也吞掉，而无缓冲接口无法"退回"多读的字节。

带缓冲版本把状态放进结构体——每个 fd 一份私有缓冲，因此线程安全、可在同一 fd 上任意交错 `rio_readlineb`/`rio_readnb`（但别与 `rio_readn` 混用）：

```c
typedef struct {
    int rio_fd;                /* descriptor for this internal buf */
    int rio_cnt;               /* unread bytes in internal buf */
    char *rio_bufptr;          /* next unread byte in internal buf */
    char rio_buf[RIO_BUFSIZE]; /* internal buffer, RIO_BUFSIZE = 8192 */
} rio_t;
```

内部 `rio_read` 在缓冲空时用一次 `read`  refill 整块，再按 `min(n, rio_cnt)` 拷给用户；`rio_readlineb` 逐字节取到 `\n`、EOF 或 maxlen−1 为止并补 NUL。行拷贝示例（`cpfile.c`）：

```c
/* cpfile.c — gcc -Og -o cpfile cpfile.c csapp.c */
#include "csapp.h"

int main(int argc, char **argv)
{
    int n;
    rio_t rio;
    char buf[MAXLINE];
    Rio_readinitb(&rio, STDIN_FILENO);
    while ((n = Rio_readlineb(&rio, buf, MAXLINE)) != 0)
        Rio_writen(STDOUT_FILENO, buf, n);
    exit(0);
}
```

<details markdown="1">
<summary>English</summary>

RIO (robust I/O) is the textbook's wrapper package (`csapp.c`) targeting short counts and EINTR. The unbuffered `rio_readn(fd, buf, n)` loops on `read` until n bytes arrive or EOF (retrying on EINTR), returning a short count only at EOF — so it **fits binary transfers of known length only**; `rio_writen` never short-counts. It cannot read text lines: line lengths are unknown, so readn either blocks waiting for bytes that never come or overshoots into the next line, and an unbuffered interface cannot "unread" the extra bytes.

The buffered version keeps state in a struct — one private buffer per fd, hence thread-safe, with `rio_readlineb`/`rio_readnb` freely interleaved on the same fd (but never mixed with `rio_readn`):

```c
typedef struct {
    int rio_fd;                /* descriptor for this internal buf */
    int rio_cnt;               /* unread bytes in internal buf */
    char *rio_bufptr;          /* next unread byte in internal buf */
    char rio_buf[RIO_BUFSIZE]; /* internal buffer, RIO_BUFSIZE = 8192 */
} rio_t;
```

The internal `rio_read` refills the whole buffer with one `read` when empty, then copies `min(n, rio_cnt)` bytes to the caller; `rio_readlineb` consumes bytes until `\n`, EOF, or maxlen−1, and NUL-terminates. Line-copy example (`cpfile.c`):

```c
/* cpfile.c — gcc -Og -o cpfile cpfile.c csapp.c */
#include "csapp.h"

int main(int argc, char **argv)
{
    int n;
    rio_t rio;
    char buf[MAXLINE];
    Rio_readinitb(&rio, STDIN_FILENO);
    while ((n = Rio_readlineb(&rio, buf, MAXLINE)) != 0)
        Rio_writen(STDOUT_FILENO, buf, n);
    exit(0);
}
```

</details>

## 4. 元数据与目录内容（10.6–10.7）

元数据是内核维护的"关于数据的数据"，`stat(filename, &buf)`/`fstat(fd, &buf)` 取回 `struct stat`：`st_mode`（类型 + 权限）、`st_size`、`st_ino`、`st_nlink`、属主 uid/gid、三个时间戳等。`S_ISREG(st_mode)`/`S_ISDIR(st_mode)` 判类型，`st_mode & S_IRUSR` 查属主读权限。讲义例（`statcheck.c`，实测 `./statcheck statcheck.c` → `type: regular, read: yes`；`./statcheck .` → `type: directory, read: yes`）：

```c
/* statcheck.c — gcc -Og -o statcheck statcheck.c csapp.c */
#include "csapp.h"

int main(int argc, char **argv)
{
    struct stat stat;
    char *type, *readok;
    if (argc != 2) {
        fprintf(stderr, "usage: %s <filename>\n", argv[0]);
        exit(0);
    }
    Stat(argv[1], &stat);
    if (S_ISREG(stat.st_mode))
        type = "regular";
    else if (S_ISDIR(stat.st_mode))
        type = "directory";
    else
        type = "other";
    if ((stat.st_mode & S_IRUSR))
        readok = "yes";
    else
        readok = "no";
    printf("type: %s, read: %s\n", type, readok);
    exit(0);
}
```

目录唯一推荐的操作是读条目：`opendir` → `readdir` 循环 → `closedir`。`struct dirent` 的 `d_name` 是**名字不是路径**，要拼上目录名才能用：

```c
/* myls.c — gcc -Og -o myls myls.c && ./myls <dir> */
#include <stdio.h>
#include <stdlib.h>
#include <dirent.h>

int main(int argc, char **argv) {
    if (argc != 2) { fprintf(stderr, "usage: %s <dir>\n", argv[0]); exit(1); }
    DIR *dp = opendir(argv[1]);
    if (!dp) { perror("opendir"); exit(1); }
    struct dirent *de;
    while ((de = readdir(dp)) != NULL)
        printf("%s\n", de->d_name);
    closedir(dp);
    return 0;
}
```

<details markdown="1">
<summary>English</summary>

Metadata is "data about data" maintained by the kernel; `stat(filename, &buf)`/`fstat(fd, &buf)` fill a `struct stat`: `st_mode` (type + permissions), `st_size`, `st_ino`, `st_nlink`, owner uid/gid, three timestamps, etc. `S_ISREG(st_mode)`/`S_ISDIR(st_mode)` test the type; `st_mode & S_IRUSR` checks owner read permission. The lecture's example (`statcheck.c`; measured: `./statcheck statcheck.c` → `type: regular, read: yes`, `./statcheck .` → `type: directory, read: yes`):

```c
/* statcheck.c — gcc -Og -o statcheck statcheck.c csapp.c */
#include "csapp.h"

int main(int argc, char **argv)
{
    struct stat stat;
    char *type, *readok;
    if (argc != 2) {
        fprintf(stderr, "usage: %s <filename>\n", argv[0]);
        exit(0);
    }
    Stat(argv[1], &stat);
    if (S_ISREG(stat.st_mode))
        type = "regular";
    else if (S_ISDIR(stat.st_mode))
        type = "directory";
    else
        type = "other";
    if ((stat.st_mode & S_IRUSR))
        readok = "yes";
    else
        readok = "no";
    printf("type: %s, read: %s\n", type, readok);
    exit(0);
}
```

The only recommended operation on a directory is reading its entries: `opendir` → `readdir` loop → `closedir`. The `d_name` field of `struct dirent` is a **name, not a path** — prepend the directory name before using it:

```c
/* myls.c — gcc -Og -o myls myls.c && ./myls <dir> */
#include <stdio.h>
#include <stdlib.h>
#include <dirent.h>

int main(int argc, char **argv) {
    if (argc != 2) { fprintf(stderr, "usage: %s <dir>\n", argv[0]); exit(1); }
    DIR *dp = opendir(argv[1]);
    if (!dp) { perror("opendir"); exit(1); }
    struct dirent *de;
    while ((de = readdir(dp)) != NULL)
        printf("%s\n", de->d_name);
    closedir(dp);
    return 0;
}
```

</details>

## 5. 内核的三层表与文件共享（10.8）

内核用三层表表示打开的文件：**描述符表**（每进程一份，fd 是下标）→ **打开文件表**（所有进程共享，表项含当前文件位置、引用计数 refcnt、访问模式）→ **v-node 表**（共享，含 `stat` 的大多数信息）。三种典型情形：

- 同一文件 `open` 两次：两个描述符指向**两个**打开文件表项（各自独立的偏移），但指向同一个 v-node。
- `fork`：子进程复制描述符表，与父进程**共享**打开文件表项，每项 refcnt+1；父子读写推进同一个偏移。`execve` 不改变这个局面（要改用 `fcntl` 设 close-on-exec）。
- `dup`/`dup2`：复制描述符表项，新旧 fd 指向同一表项。

讲义的两个 fd 谜题（`ffiles1.c`/`ffiles2.c`，文件内容 `abcde`，本机实测）：三次 `open` 后 `Dup2(fd2, fd3)`，依次读 fd1/fd2/fd3 各一字节 → `c1 = a, c2 = a, c3 = b`（fd2、fd3 共享偏移，fd1 独立）；`fork` 前读一字节再父子各读一字节 → 子 `c1 = a, c2 = b`、父 `c1 = a, c2 = c`（共享偏移，顺序由调度定）。

<details markdown="1">
<summary>English</summary>

The kernel represents open files with three tables: the **descriptor table** (one per process, fd is the index) → the **open file table** (shared by all processes; entries hold the current file position, reference count refcnt, and access mode) → the **v-node table** (shared, holding most of the `stat` information). Three typical situations:

- Opening the same file twice: two descriptors point to **two** open file table entries (independent offsets) but the same v-node.
- `fork`: the child copies the descriptor table and **shares** the open file table entries with the parent, each refcnt incremented; parent and child advance the same offset. `execve` leaves this unchanged (use `fcntl` to set close-on-exec).
- `dup`/`dup2`: copy a descriptor table entry so both fds point to the same entry.

The lecture's two fd puzzles (`ffiles1.c`/`ffiles2.c`, file contents `abcde`, measured locally): after three `open`s and `Dup2(fd2, fd3)`, reading one byte each from fd1/fd2/fd3 gives `c1 = a, c2 = a, c3 = b` (fd2 and fd3 share an offset, fd1 is independent); reading one byte before `fork` and one in each process gives child `c1 = a, c2 = b`, parent `c1 = a, c2 = c` (shared offset; order depends on scheduling).

</details>

## 6. I/O 重定向（10.9）

`ls > foo.txt` 的实现是 `dup2(oldfd, newfd)`：把描述符表项 oldfd 复制到 newfd（先关掉 newfd 原来的表项）。shell 在 `fork` 之后、`execve` 之前，于子进程里打开目标文件再 `dup2(fd, STDOUT_FILENO)`，此后子进程（及其 exec 出的程序）的 stdout 就指向文件：

```c
/* redirect.c — gcc -Og -o redirect redirect.c && ./redirect && cat out.txt */
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>

int main(void) {
    int fd = open("out.txt", O_CREAT|O_TRUNC|O_WRONLY, S_IRUSR|S_IWUSR);
    if (fd < 0) { perror("open"); exit(1); }
    if (dup2(fd, STDOUT_FILENO) < 0) { perror("dup2"); exit(1); }
    close(fd);
    printf("this goes to out.txt\n");   /* stdout 已指向文件 */
    return 0;
}
/* 实测：out.txt 内容为 this goes to out.txt */
```

注意 `dup2(4,1)` 后表项 1 的旧引用 refcnt 减到 0 被释放，文件表项的 refcnt 变为 2（fd 4 与 fd 1 共享）——这正是第 5 节三层表的直接应用。

<details markdown="1">
<summary>English</summary>

`ls > foo.txt` is implemented with `dup2(oldfd, newfd)`: it copies descriptor table entry oldfd onto newfd (closing newfd's old entry first). After `fork` and before `execve`, the shell's child opens the target file and calls `dup2(fd, STDOUT_FILENO)`; from then on the child's (and the exec'ed program's) stdout points at the file:

```c
/* redirect.c — gcc -Og -o redirect redirect.c && ./redirect && cat out.txt */
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>

int main(void) {
    int fd = open("out.txt", O_CREAT|O_TRUNC|O_WRONLY, S_IRUSR|S_IWUSR);
    if (fd < 0) { perror("open"); exit(1); }
    if (dup2(fd, STDOUT_FILENO) < 0) { perror("dup2"); exit(1); }
    close(fd);
    printf("this goes to out.txt\n");   /* stdout 已指向文件 */
    return 0;
}
/* 实测：out.txt 内容为 this goes to out.txt */
```

Note that after `dup2(4,1)` the old entry 1's refcnt drops to 0 and is released, while the file table entry's refcnt becomes 2 (shared by fds 4 and 1) — a direct application of the three tables from Section 5.

</details>

## 7. 标准 I/O 与选择规则（10.10–10.11）

标准 I/O（libc 的 `FILE*` 流）把打开文件建模为 fd + 用户态缓冲：`fopen`/`fclose`、`fread`/`fwrite`、`fgets`/`fputs`、`fscanf`/`fprintf`。缓冲的动机：逐字符 `read`/`write` 每次都是上万个时钟周期的内核调用，缓冲把它摊薄。`printf("h")`…`printf("\n")` 只是往缓冲里攒字节，遇到换行（终端行缓冲）、`fflush`、`exit` 或从 `main` 返回才真正 `write`。讲义用 `strace` 验证（本机实测一致）：六次 `printf` 只产生一次 `write(1, "hello\n", 6)`。由此两个推论：`printf` 与裸 `write` 混用时输出顺序会错乱（一个在缓冲里、一个直达 fd）；`fork` 会复制未冲刷的缓冲，父子各冲刷一次就重复输出——`fork` 前 `fflush(stdout)`（第 8 章实测过）。

选择规则（教材 10.11 / 讲义 16）：尽量用最高层接口。磁盘/终端文件用 stdio；信号处理函数里只用 Unix I/O（异步信号安全），追求极限性能时也用裸调用；**网络 socket 用 RIO，避免 stdio**——stdio 流有与 socket 冲突的限制（如输入输出切换需要中间的 `fflush`/`fseek`，而 socket 不能 seek）。二进制文件禁用文本函数（`fgets`/`scanf`/`rio_readlineb` 会解释 EOL）与字符串函数（`strlen`/`strcpy` 把 0 字节当结尾），用 `rio_readn`/`rio_readnb`。I/O 多路复用（`select`/`epoll`）第 16 讲未涉及，教材放在 12.2 节，留到第 12 章笔记。本章是 Shell Lab（重定向、fd 共享）与 Proxy Lab（socket 上的 RIO）的直接基础。

<details markdown="1">
<summary>English</summary>

Standard I/O (libc's `FILE*` streams) models an open file as an fd plus a user-space buffer: `fopen`/`fclose`, `fread`/`fwrite`, `fgets`/`fputs`, `fscanf`/`fprintf`. The motivation for buffering: per-character `read`/`write` each cost a kernel call of over ten thousand clock cycles; buffering amortizes them. `printf("h")`…`printf("\n")` merely accumulates bytes in the buffer; the actual `write` happens on a newline (line-buffered terminal), `fflush`, `exit`, or returning from `main`. The lecture verifies with `strace` (matching local measurement): six `printf` calls produce a single `write(1, "hello\n", 6)`. Two consequences: mixing `printf` with raw `write` scrambles output order (one sits in the buffer, the other goes straight to the fd); `fork` duplicates unflushed buffers, so parent and child each flush a copy and the output doubles — `fflush(stdout)` before `fork` (measured in Chapter 8).

Selection rules (textbook 10.11 / lecture 16): use the highest-level interface you can. stdio for disk/terminal files; only Unix I/O inside signal handlers (async-signal-safe), and raw calls when you need absolute maximum performance; **RIO for network sockets, avoid stdio** — stdio streams carry restrictions that conflict with sockets (e.g., switching between input and output requires an intervening `fflush`/`fseek`, and sockets cannot seek). Never use text functions on binary files (`fgets`/`scanf`/`rio_readlineb` interpret EOL) or string functions (`strlen`/`strcpy` treat byte 0 as the end); use `rio_readn`/`rio_readnb`. I/O multiplexing (`select`/`epoll`) is not covered in lecture 16; the textbook places it in Section 12.2, deferred to the Chapter 12 note. This chapter is the direct foundation for Shell Lab (redirection, fd sharing) and Proxy Lab (RIO on sockets).

</details>

## 与 LAB

| LAB | 入口 | 关键约束 | 常见坑 |
| --- | --- | --- | --- |
| Shell Lab | [writeup](https://csapp.cs.cmu.edu/3e/shlab.pdf) / [handout](https://csapp.cs.cmu.edu/3e/shlab-handout.tar) | `tsh` 里用 `fork`+`execve` 跑前台作业，重定向靠 `dup2`；回收用第 8 章的 `SIGCHLD` 处理 | 重定向要在子进程 `execve` 前做；忘记 `fflush` 导致输出重复；父子共享 stdout 偏移 |
| Proxy Lab | [writeup](https://csapp.cs.cmu.edu/3e/proxylab.pdf) / [handout](https://csapp.cs.cmu.edu/3e/proxylab-handout.tar) | socket 是 fd；请求/响应用 RIO 读写，处理短计数 | 用 stdio 读 socket；把 `rio_readn` 与带缓冲 RIO 混在同一 fd；二进制体用 `rio_readlineb` |

<details markdown="1">
<summary>English</summary>

| Lab | Entry | Key constraints | Common pitfalls |
| --- | --- | --- | --- |
| Shell Lab | [writeup](https://csapp.cs.cmu.edu/3e/shlab.pdf) / [handout](https://csapp.cs.cmu.edu/3e/shlab-handout.tar) | `tsh` runs foreground jobs with `fork`+`execve`; redirection via `dup2`; reaping via Chapter 8's `SIGCHLD` handler | Redirect in the child before `execve`; forgetting `fflush` doubles output; parent and child share the stdout offset |
| Proxy Lab | [writeup](https://csapp.cs.cmu.edu/3e/proxylab.pdf) / [handout](https://csapp.cs.cmu.edu/3e/proxylab-handout.tar) | Sockets are fds; read/write requests and responses with RIO, handling short counts | Using stdio on sockets; mixing `rio_readn` with buffered RIO on one fd; using `rio_readlineb` on binary bodies |

</details>

## 参考

- 教材：第 10 章 10.1 Unix I/O、10.2 Files、10.3 Opening and Closing Files、10.4 Reading and Writing Files、10.5 Robust Reading and Writing with the Rio Package、10.6 Reading File Metadata、10.7 Reading Directory Contents、10.8 Sharing Files、10.9 I/O Redirection、10.10 Standard I/O、10.11 Putting It Together: Which I/O Functions Should I Use?
- 讲义：[`16-io.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/16-io.pdf)（第 16 讲，2015-10-22）
- 一手材料：[官方 LAB 页](https://csapp.cs.cmu.edu/3e/labs.html)、代码包 [`16-io.tar`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/code/16-io.tar)（`cpstdin.c`/`cpfile.c`/`statcheck.c`/`hello.c`/`ffiles1–3.c`）、[shlab.pdf](https://csapp.cs.cmu.edu/3e/shlab.pdf)、[proxylab.pdf](https://csapp.cs.cmu.edu/3e/proxylab.pdf)
