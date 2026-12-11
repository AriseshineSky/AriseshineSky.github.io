# 01 · 全景：一个 hello 走完整台机器

**一句话：** 计算机系统 = 硬件 + 操作系统 + 编译器 + 网络，四层之间只传"位加上下文"，所谓系统就是同一串位被不同层重新解释一次。

> 教材：CS:APP3e 第 1 章 A Tour of Computer Systems（1.1–1.10）
> 讲义：[`01-overview.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/01-overview.pdf)（第 1 讲，2015-09-01）
> 视频：[15-213 Fall 2015 录像](https://scs.hosted.panopto.com/Panopto/Pages/Sessions/List.aspx#folderID=%22b96d90ae-9871-4fae-91e2-b1627b43e25e%22)
> 专栏：[CS:APP 双语笔记](/learning/csapp/)
> LAB：无 —— 第 1 章不带 LAB，第一个 LAB 是第 2 章的 Data Lab

## TL;DR

- 同一串字节 `68 65 6c 6c 6f` 在源文件里是字符、在 `.o` 里可能是指令、在寄存器里可能是整数；"位 + 上下文"才构成值（1.1）
- `gcc -Og hello.c -o hello` 内部串起四个程序 `cc1` / `as` / `collect2`（`ld`），`gcc -v` 能把它们逐行打出来
- 存储层次从寄存器到磁盘跨约 6 个数量级，缓存靠局部性生效，而不是靠"记住常用数据"
- `./hello` 的输出只有一次 `write(1, "hello, world\n", 13)`，`strace` 里看不到第二次写
- 阿姆达尔定律给出天花板 `1/(1−α)`：α = 0.6 时无论并行度多大都只能快 2.5 倍
- 操作系统只给三个抽象：进程、虚拟内存、文件；网络是"另一个 I/O 设备"

<details markdown="1">
<summary>English</summary>

- The same bytes `68 65 6c 6c 6f` are text in a source file, possibly an instruction in a `.o`, possibly an integer in a register; bits plus context are what make a value (1.1)
- `gcc -Og hello.c -o hello` runs four programs in sequence — `cc1`, `as`, `collect2` (`ld`) — and `gcc -v` prints each of them
- The storage hierarchy spans about six orders of magnitude from registers to disk, and caches work through locality, not through "remembering popular data"
- `./hello` produces exactly one `write(1, "hello, world\n", 13)`; `strace` shows no second write
- Amdahl's law sets the ceiling at `1/(1−α)`: with α = 0.6 no amount of parallelism gets you past 2.5×
- The operating system offers three abstractions — process, virtual memory, file — and the network is just one more I/O device

</details>

## 1. 位与上下文：信息是字节加上解释

`hello.c` 里 `printf("hello, world\n");` 的字符串在文件里是 13 个字节：

```
68 65 6c 6c 6f 2c 20 77 6f 72 6c 64 0a
```

`0x0a` 在这里是换行。同一个 `0x0a` 落进浮点数尾数位是一位有效数字，落进指令流是一个立即数的一部分，落进计数器就是 10。所以教材 1.1 的模型不是"内存里存着数据"，而是"内存里存着位，读它的程序负责解释"。ASCII 是 7 位编码，`'0'` 是 `0x30`，数字 `i` 是 `0x30+i`，这就是"上下文"最便宜的例子。

不用编译器就能验证字符串就是字节：

```bash
printf 'hello, world\n' | xxd
# 00000000: 6865 6c6c 6f2c 2077 6f72 6c64 0a         hello, world.
```

26 个 hex digit = 13 字节，`0a` 就是行尾的换行。

<details markdown="1">
<summary>English</summary>

The string inside `printf("hello, world\n");` in `hello.c` is 13 bytes on disk:

```
68 65 6c 6c 6f 2c 20 77 6f 72 6c 64 0a
```

`0x0a` is a newline here. The same `0x0a` is one bit of a significand when read as floating point, part of an immediate when read as an instruction, and the number 10 when read as a counter. So the model in section 1.1 is not "memory holds data" but "memory holds bits, and whoever reads them supplies the interpretation". ASCII is a 7-bit encoding; `'0'` is `0x30` and digit `i` is `0x30+i`, which is the cheapest illustration of context.

You can confirm that the string is bytes without invoking a compiler:

```bash
printf 'hello, world\n' | xxd
# 00000000: 6865 6c6c 6f2c 2077 6f72 6c64 0a         hello, world.
```

That is 26 hex digits, i.e. 13 bytes, and `0a` is the trailing newline.

</details>

## 2. 四步翻译：gcc 只是个调度器

教材 1.2 的四步，拆成四条命令，产物一层层加上信息：

```c
#include <stdio.h>

int main(void) {
    printf("hello, world\n");
    return 0;
}
```

```bash
gcc -Og -E hello.c -o hello.i    # 预处理：把 stdio.h 展开进源文件
gcc -Og -S hello.c               # 编译：生成 hello.s，x86-64 AT&T 汇编
gcc -Og -c hello.c               # 汇编：生成 hello.o，可重定位目标文件
gcc -Og hello.c -o hello         # 链接：与 libc 合成可执行文件
```

`gcc` 自己不翻译任何东西，它按顺序调后端程序。本机（gcc 16.2.1、GNU as 2.47）的 `gcc -v` 输出正是这三行：

```
gcc -v -Og hello.c -o hello 2>&1 | grep -E 'cc1 | as |collect2'
 /usr/lib/gcc/x86_64-pc-linux-gnu/16/cc1 -quiet -v hello.c ... -o /tmp/ccX.s
 as -v --64 -o /tmp/ccY.o /tmp/ccX.s
 /usr/lib/gcc/x86_64-pc-linux-gnu/16/collect2 ... -o hello ... -lc ...
```

同一台机器上产物的大小说明每一步在干什么：`hello.c` 82 字节，`hello.i` 22 740 字节（`stdio.h` 展开后），`hello.s` 423 字节，`hello.o` 1 496 字节，`hello` 15 968 字节。

| 阶段 | 程序 | 产物 | 这一步新加了什么 |
| --- | --- | --- | --- |
| 预处理 | `cc1` | `hello.i` | 头文件内容、宏展开 |
| 编译 | `cc1` | `hello.s` | C 的语义落到具体指令与寄存器 |
| 汇编 | `as` | `hello.o` | 机器码；`printf` 的地址还是空位 |
| 链接 | `collect2`/`ld` | `hello` | 把 libc 里的 `printf` 合进来，填上重定位 |

1.3 的理由不在写编译器：`undefined reference to 'foo'` 是链接期报错，`-O2` 生成的代码在 `gdb` 里与 `-Og` 完全不同，调优时必须知道编译器做了什么。

<details markdown="1">
<summary>English</summary>

The four steps from section 1.2 become four commands, each adding information to the previous artifact:

```c
#include <stdio.h>

int main(void) {
    printf("hello, world\n");
    return 0;
}
```

```bash
gcc -Og -E hello.c -o hello.i    # 预处理：把 stdio.h 展开进源文件
gcc -Og -S hello.c               # 编译：生成 hello.s，x86-64 AT&T 汇编
gcc -Og -c hello.c               # 汇编：生成 hello.o，可重定位目标文件
gcc -Og hello.c -o hello         # 链接：与 libc 合成可执行文件
```

`gcc` itself translates nothing; it calls the backend programs in order. On this machine (gcc 16.2.1, GNU as 2.47) those three lines are exactly what `gcc -v` prints:

```
gcc -v -Og hello.c -o hello 2>&1 | grep -E 'cc1 | as |collect2'
 /usr/lib/gcc/x86_64-pc-linux-gnu/16/cc1 -quiet -v hello.c ... -o /tmp/ccX.s
 as -v --64 -o /tmp/ccY.o /tmp/ccX.s
 /usr/lib/gcc/x86_64-pc-linux-gnu/16/collect2 ... -o hello ... -lc ...
```

Artifact sizes on the same machine show what each step does: `hello.c` is 82 bytes, `hello.i` is 22 740 bytes (after `stdio.h` expansion), `hello.s` is 423 bytes, `hello.o` is 1 496 bytes, and `hello` is 15 968 bytes (startup code plus dynamic linking information).

| Stage | Program | Artifact | What this step adds |
| --- | --- | --- | --- |
| Preprocessing | `cc1` | `hello.i` | Header contents, macro expansion |
| Compilation | `cc1` | `hello.s` | C semantics lowered to concrete instructions and registers |
| Assembly | `as` | `hello.o` | Machine code; `printf`'s address is still a hole |
| Linking | `collect2`/`ld` | `hello` | Pulls in `printf` from libc and fills the relocation |

The argument in 1.3 for understanding compilation systems is not that you will write a compiler: `undefined reference to 'foo'` is a link-time error, `-O2` code looks nothing like `-Og` code in `gdb`, and when tuning you need to know what the compiler did.

</details>

## 3. 硬件组织：五个部件

教材 1.4.1 把机器画成几个部件加两条总线。

| 部件 | 作用 | 程序员看到的形式 |
| --- | --- | --- |
| 总线（bus） | 在部件之间搬定长字节块，即字（word） | 一次搬运的单位 |
| CPU / PC | 存下一条指令的地址 | `gdb` 里 `p $pc` |
| 寄存器堆 | 16 个 64 位通用寄存器，共 128 字节 | `%rax` … `%r15` |
| ALU | 算算术与逻辑，包括地址计算 | 一条指令一次 |
| 主存 | DRAM 加缓存，字节编址的大数组 | `x/gx 0x…` |
| I/O 桥 | 把总线接到设备控制器上 | `write` 最终落到这里 |
| I/O 设备 | 键盘、显示器、磁盘、网卡 | 文件描述符 |

指令周期是"取指—译码—执行"，PC 指向下一条指令的字节地址。CPU 只认字节：它不知道哪一段是字符串，只知道某个地址处有几个字节要按 `%edi` 写出去。这就是第 3 章要把 C 落到指令的原因。

<details markdown="1">
<summary>English</summary>

Section 1.4.1 draws the machine as a handful of components wired by two buses.

| Component | Role | How a programmer sees it |
| --- | --- | --- |
| Bus | Moves fixed-size byte blocks, called words, between components | The unit of one transfer |
| CPU / PC | Holds the address of the next instruction | `p $pc` in `gdb` |
| Register file | 16 general-purpose 64-bit registers, 128 bytes total | `%rax` … `%r15` |
| ALU | Computes arithmetic and logic, including addresses | One instruction at a time |
| Main memory | DRAM plus caches, a byte-addressed array | `x/gx 0x…` |
| I/O bridge | Connects the bus to device controllers | Where `write` eventually lands |
| I/O devices | Keyboard, display, disk, network card | File descriptors |

The instruction cycle is fetch, decode, execute, with the PC pointing at the next instruction's byte address. The CPU knows only bytes: it has no idea which part was a string, only that the bytes at some address must be written to the address held in `%edi`. That is why chapter 3 lowers C onto instructions.

</details>

## 4. `./hello` 到底发生了什么

教材 1.4.2 的六步，加上本机可验证的那条系统调用：

1. shell 读到 `./hello`，`fork` 一个子进程（第 8 章）
2. 子进程 `execve("./hello", argv, envp)`；内核的加载器把 `.text`、`.data`、`.rodata` 映射进新地址空间，再映射 `ld-linux-x86-64.so.2`（第 7 章）
3. 动态链接器解析 `printf` 的地址，控制权交给 libc 的 `_start`，初始化后调 `main`
4. `main` 里的 `printf` 只把 13 字节放进用户态缓冲区（远小于 `BUFSIZ`），此刻没有系统调用
5. `main` 返回，`exit` 刷缓冲区，发出唯一一次 `write(1, "hello, world\n", 13)`
6. 内核把这个进程标成已退出，把 CPU 还给 shell —— 一次上下文切换

第 5 步可以直接看到：

```bash
gcc -Og -o hello hello.c && strace -e trace=execve,write ./hello
execve("./hello", ["./hello"], 0x7ffd… /* 99 vars */) = 0
write(1, "hello, world\n", 13)                        = 13
+++ exited with 0 +++
```

整个过程只有这一次写调用，这是"`printf` 是用户态缓冲、`write` 才是系统调用"最直接的证据。`1` 是文件描述符，重定向后仍是 1，只是内核对象换了。

<details markdown="1">
<summary>English</summary>

The six steps from section 1.4.2, plus the one system call you can verify locally:

1. The shell reads `./hello` and calls `fork` for a child process (chapter 8)
2. The child calls `execve("./hello", argv, envp)`; the kernel's loader maps `.text`, `.data` and `.rodata` into a fresh address space, then maps in `ld-linux-x86-64.so.2` (chapter 7)
3. The dynamic linker resolves the address of `printf` and transfers control to libc's `_start`, which sets up the runtime and calls `main`
4. `printf` inside `main` only copies 13 bytes into the user-space buffer (far below `BUFSIZ`); no system call happens yet
5. `main` returns, `exit` flushes the buffer and issues the single `write(1, "hello, world\n", 13)`
6. The kernel marks the process as exited and gives the CPU back to the shell — one context switch

Step 5 is visible directly:

```bash
gcc -Og -o hello hello.c && strace -e trace=execve,write ./hello
execve("./hello", ["./hello"], 0x7ffd… /* 99 vars */) = 0
write(1, "hello, world\n", 13)                        = 13
+++ exited with 0 +++
```

There is exactly one write for the whole run, the plainest evidence that `printf` buffers in user space and `write` is the system call. The `1` is a file descriptor; redirect and it is still 1, only the object behind it changes.

</details>

## 5. 缓存与存储层次

层次结构的关键不是"哪一层更快"，而是相邻两层差一个数量级。下表取本机 `lscpu` 读数（Intel Core i7-10700，16 个 CPU）：

| 层次 | 本机容量 | 谁管理 | 相对延迟（数量级） |
| --- | --- | --- | --- |
| 寄存器 | 16 × 8 B = 128 B | 编译器 | 10^0 |
| L1 d-cache | 32 KiB / 核 | 硬件 | 10^1 |
| L2 | 256 KiB / 核 | 硬件 | 10^2 |
| L3 | 16 MiB 共享 | 硬件 | 10^2–10^3 |
| 主存 DRAM | GB 级 | 操作系统 | 10^3 |
| SSD | TB 级 | 操作系统 | 10^5 |
| 磁盘 | TB 级 | 操作系统 | 10^6 |

相对延迟只写 10 的幂：这是层次结构的量级关系，不是本机基准，换 CPU 倍数就变。高速缓存与主存以 64 字节的块为单位搬运，64 = 2^6，所以地址低 6 位是块内偏移，这就是"顺序访问比跨步访问快"的硬件原因。

讲义第 1 讲的 2048×2048 `copyij` / `copyji` 对比最能说明问题：2.0 GHz Intel Core i7 Haswell 上 4.3 ms 对 81.8 ms，访存次数相同，差别只在"按行扫"还是"按列扫"。按行扫时读一个 `int` 顺带把后面 15 个装进缓存行，这是空间局部性；按列扫每一步都跳到下一个块，行里剩下的字节全浪费。

<details markdown="1">
<summary>English</summary>

The point of a hierarchy is not that some level is faster, but that adjacent levels differ by an order of magnitude. Capacities below are this machine's `lscpu` readings (Intel Core i7-10700, 16 CPUs):

| Level | Capacity here | Managed by | Relative latency (order of magnitude) |
| --- | --- | --- | --- |
| Registers | 16 × 8 B = 128 B | Compiler | 10^0 |
| L1 d-cache | 32 KiB / core | Hardware | 10^1 |
| L2 | 256 KiB / core | Hardware | 10^2 |
| L3 | 16 MiB shared | Hardware | 10^2–10^3 |
| DRAM | Gigabytes | Operating system | 10^3 |
| SSD | Terabytes | Operating system | 10^5 |
| Disk | Terabytes | Operating system | 10^6 |

Latencies are given only as powers of ten: that expresses the order-of-magnitude relation of the hierarchy, not a benchmark of this machine. Swap the CPU and the multipliers change, so no absolute nanosecond figures appear here. Caches and main memory exchange data in 64-byte blocks; 64 = 2^6, so the low 6 address bits are the block offset. That is the hardware reason sequential access beats strided access.

The 2048×2048 `copyij` versus `copyji` comparison from lecture 1 makes the point: 4.3 ms against 81.8 ms on a 2.0 GHz Intel Core i7 Haswell, with identical numbers of memory references. The only difference is row-wise versus column-wise traversal. Row-wise, one `int` load pulls the following 15 values into the line — spatial locality. Column-wise, every step lands in the next block and the rest of the line is wasted.

</details>

## 6. 操作系统的三个抽象

教材 1.7 的分法：操作系统在硬件之上造两个假象，再给一个统一的 I/O 接口。

- **进程**：一个正在运行的程序及其全部状态（PC、寄存器、内存）。"上下文"就是这套状态，切换是内核保存一套、恢复另一套。**线程**是同一地址空间内的多条执行流（1.7.2）。
- **虚拟内存**：每个进程看到一张私有、连续的地址空间。`strace` 里那个 `0x7ffd…` 栈地址在别的进程里不指向同一块物理页；页表在第 9 章。
- **文件**：字节序列。I/O 设备都被映射成文件，于是 `write(1, …)` 与写磁盘共用同一个接口（第 10 章）。

三个抽象的共同效果是：程序与编译器都不需要知道硬件细节。它们也是后面 11 章反复拆穿的东西——抽象在调试时会漏。

<details markdown="1">
<summary>English</summary>

Section 1.7 splits it this way: the operating system builds two illusions on top of the hardware and then provides one uniform I/O interface.

- **Process**: a running program plus all of its state (PC, registers, memory). That state is the "context", and a context switch saves one and restores another. **Threads** are multiple execution streams inside one address space (1.7.2).
- **Virtual memory**: every process sees a private, contiguous address space. The `0x7ffd…` stack address from the `strace` output above does not point at the same physical page in another process; page tables arrive in chapter 9.
- **File**: a sequence of bytes. Every I/O device is mapped to a file, so `write(1, …)` uses the same interface as writing to a disk (chapter 10).

Together the three abstractions mean neither the program nor the compiler needs to know hardware details. They are also what the remaining eleven chapters keep poking holes in — abstractions leak exactly when you are debugging.

</details>

## 7. 网络是另一个 I/O 设备

教材 1.8 用远程登录讲这件事：`hello` 的字节经网卡、交换机、路由器落到服务器上的 shell，回程再走一遍。对写代码的人没有新语义：一端 `write` 到 socket，另一端 `read`，只是延迟高几个数量级，还可能丢包。

这里真正依赖第 1 章的是 **ISA**：同一套指令集上编译的代码，换 CPU 还能跑；换成 x86-64 → ARM 就必须重新编译。所以"从别的机器拷可执行文件过来"只在小范围内成立。

<details markdown="1">
<summary>English</summary>

Section 1.8 makes the point with a remote login: the bytes of `hello` cross the network adapter, switches and routers, land in a shell on a server, and come back the same way. Nothing is semantically new — `write` to a socket on one end, `read` on the other — except that latency is orders of magnitude larger and packets can be lost.

What really depends on chapter 1 here is the **ISA**: code compiled for an instruction set runs on any CPU implementing that set, but moving to a different set (x86-64 → ARM) requires recompilation. That is why copying an executable from another machine only works within a narrow range, and chapter 7 shows what an executable actually contains.

</details>

## 8. 阿姆达尔定律、并发与并行、抽象

教材 1.9 把全章收成三个主题。第一个是阿姆达尔定律：设原时间 100 s，其中 60 s 可以加速（α = 0.6），把这段加快 k = 3 倍：

```
T' = (100 − 60) + 60/3 = 40 + 20 = 60 s
S  = 100 / 60 ≈ 1.67
```

令 k → ∞，`60/3` 那一项趋于 0，`S → 1/(1−α) = 100/40 = 2.5`。把并行度从 3 提到 300，收益也只在 1.67 到 2.5 之间；下一步该砍那 40 s。这就是"先找瓶颈"的算术依据。

第二个是**并发**与**并行**：并发是逻辑上同时推进，单核交错也算；并行是物理上同时执行。教材 1.9.2 分三层：线程级（多核，第 12 章）、指令级（流水线与超标量，第 4、5 章）、单指令多数据（SIMD，第 5 章）。

第三个是抽象。**ISA**（指令集体系结构）是"处理器看起来的行为"这份契约，**微体系结构**是它的实现：同一份机器码在不同流水线上周期数不同。每层只依赖下一层的契约，但讲义第 1 讲的主题恰恰是反面的一句——抽象有边界，出 bug 时你迟早要往下看一层。

<details markdown="1">
<summary>English</summary>

Section 1.9 closes the chapter with three themes. The first is Amdahl's law: take a 100 s program with 60 s that can be accelerated (α = 0.6) and speed that part up by k = 3:

```
T' = (100 − 60) + 60/3 = 40 + 20 = 60 s
S  = 100 / 60 ≈ 1.67
```

Let k → ∞ and the `60/3` term vanishes, so `S → 1/(1−α) = 100/40 = 2.5`. Raising parallelism in that part from 3 to 300 therefore moves you only between 1.67 and 2.5; the next step is attacking the remaining 40 s. That is the arithmetic behind "find the bottleneck first".

The second theme is **concurrency** versus **parallelism**: concurrency means logically progressing at the same time, which a single core achieves by interleaving, while parallelism means physically executing at the same time. Section 1.9.2 names three levels: thread-level (multicore, chapter 12), instruction-level (pipelining and superscalar, chapters 4 and 5), and single-instruction multiple-data (SIMD, chapter 5).

The third is abstraction. The **ISA** (instruction set architecture) is the contract describing how a processor behaves; the **microarchitecture** is one implementation of it, so identical machine code takes different cycle counts on different pipelines. Abstractions let each layer depend only on the contract of the layer below — but the theme of lecture 1 is the reverse: abstractions have edges, and when something breaks you eventually look one layer down.

</details>

## 与 LAB

| LAB | 入口 | 关键约束 | 常见坑 |
| --- | --- | --- | --- |
| （第 1 章没有 LAB） | [官方 LAB 页](https://csapp.cs.cmu.edu/3e/labs.html) | 无 | 以为第 1 章有热身 LAB；其实第一个 LAB 是第 2 章的 Data Lab |
| 下一步：Data Lab | [datalab.pdf](https://csapp.cs.cmu.edu/3e/datalab.pdf) / [datalab-handout.tar](https://csapp.cs.cmu.edu/3e/datalab-handout.tar) | 只用 `! ~ & ^ \| + << >>`，每题有算子数上限 | 见下一章的"与 LAB" |

<details markdown="1">
<summary>English</summary>

| Lab | Entry | Key constraints | Common pitfalls |
| --- | --- | --- | --- |
| (Chapter 1 has no lab) | [Official lab page](https://csapp.cs.cmu.edu/3e/labs.html) | None | Assuming chapter 1 has a warm-up lab; the first one is the Data Lab in chapter 2 |
| Next: Data Lab | [datalab.pdf](https://csapp.cs.cmu.edu/3e/datalab.pdf) / [datalab-handout.tar](https://csapp.cs.cmu.edu/3e/datalab-handout.tar) | Only `! ~ & ^ \| + << >>`, with a per-function operator cap | See the lab table in the next chapter |

</details>

## 参考

- 教材：第 1 章 1.1 Information Is Bits + Context / 1.2 Programs Are Translated by Other Programs into Different Forms / 1.3 It Pays to Understand How Compilation Systems Work / 1.4 Processors Read and Interpret Instructions Stored in Memory / 1.5 Caches Matter / 1.6 Storage Devices Form a Hierarchy / 1.7 The Operating System Manages the Hardware / 1.8 Systems Communicate with Other Systems Using Networks / 1.9 Important Themes / 1.10 Summary
- 讲义：[`01-overview.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/01-overview.pdf)（第 1 讲，2015-09-01；五个"现实"：int 不是整数、要懂汇编、内存重要、性能不止渐进复杂度、机器还要搬数据）
- 一手材料：[官方 LAB 页](https://csapp.cs.cmu.edu/3e/labs.html)、[15-213 Fall 2015 schedule](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/schedule.html)、[教材前言与目录](https://csapp.cs.cmu.edu/3e/pieces/preface3e.pdf)

<details markdown="1">
<summary>English</summary>

- Textbook: chapter 1, 1.1 Information Is Bits + Context / 1.2 Programs Are Translated by Other Programs into Different Forms / 1.3 It Pays to Understand How Compilation Systems Work / 1.4 Processors Read and Interpret Instructions Stored in Memory / 1.5 Caches Matter / 1.6 Storage Devices Form a Hierarchy / 1.7 The Operating System Manages the Hardware / 1.8 Systems Communicate with Other Systems Using Networks / 1.9 Important Themes / 1.10 Summary
- Lecture: [`01-overview.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/01-overview.pdf) (lecture 1, 2015-09-01; the five realities: ints are not integers, know assembly, memory matters, performance is not only asymptotic complexity, machines also move data)
- Primary sources: [official lab page](https://csapp.cs.cmu.edu/3e/labs.html), [15-213 Fall 2015 schedule](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/schedule.html), [preface and table of contents](https://csapp.cs.cmu.edu/3e/pieces/preface3e.pdf)

</details>
