# 02 · 应用视角的操作系统

**一句话：** 把 C 程序一路拆到指令、再把程序拆到系统调用，证明 “任何应用 = 状态机 + 操作系统 API”。

> 视频：[02 - 应用视角的操作系统](https://www.bilibili.com/video/BV1KNPHzPEra/)
> 讲义：[lect2.md](https://jyywiki.cn/OS/2026/lect2.md)
> 专栏：[jyy 操作系统原理 2026](/learning/jyy-os/)

## TL;DR

- 程序是**状态机**：状态 = 栈帧 + 全局变量，初始状态只有一个 `main(argc, argv)` 帧且 `PC=0`，迁移规则是执行当前帧 PC 处的语句。
- 函数调用是完全机械的操作：保存 `next_pc`、压入新栈帧、把 PC 指向函数体；x86/RISC-V 用一条 `call` 指令完成同样的语义。
- 程序自己不能 “停下来”：指令集里没有关机的指令，必须把 `SYS_exit` 放进寄存器再执行 `syscall`，把状态机交给操作系统。
- `syscall`（x86-64）/ `ecall`（RISC-V）/ `svc`（AArch64）是唯一能打破 “程序状态” 边界的指令，跳转目标由操作系统写死。
- 任何应用 = 计算 + 系统调用，形态上和最小的 `minimal.S` 没有区别；`strace` 就是观察状态机执行轨迹的工具。

## 1. 程序：从 C 到状态机

讲义问的是 “什么是程序”，要求精确到每一个 bit 都是 well-defined。路径有两条，对应两种执行方式。

**解释执行。** 任何 C 程序都可以用 C Intermediate Language (CIL) 这类 transpiler 改写成 “每行只做一小件事” 的形式（SimpleC），于是可以像 NEMU 一样单步解释：

```c
while (1) {
  stmt = fetch_statement();
  decode_and_execute(stmt);
}
```

PicoC 就是一个很小的、可嵌入的 C 解释器。讲义给的操作是：不真去实现解释器，而是把程序改写成 SimpleC 形式，在 gdb 里单步，收集程序运行的状态和迁移，反过来 “看” 解释器是怎么执行的。

**编译执行。** 程序最终还是跑在计算机上，而计算机是 “无情的、执行指令的状态机”：

```c
struct CPUState {
  uint32_t regs[32], csrs[CSR_COUNT];
  uint8_t *mem;
  uint32_t mem_offset, mem_size;
};
```

取指令、译码、执行，如此往复。SimpleC 到机器指令几乎可以原样翻译，`mini-rv32ima` 这种 single-header 的 RISC-V32IMA 模拟器因为带 M-Mode，连没有 MMU 的 Linux 都能跑。

**什么是编译器。** 编译器输入一个 SimpleC 程序，输出一个**等价**的程序（SimpleC 或汇编）：相同输入下产生相同的 API 调用序列。推论是：如果程序一定终止，且从未调用过外部 API，那么所有代码都是死代码，可以被 DCE 掉。这解释了编译器为什么能删掉 “用不上” 的计算，也说明 “编译正确” 的定义给了优化多少空间——著名的说法是 “编译器不能把冒泡排序优化成快速排序”。

### 关键代码 / 命令

函数调用是理解状态机的入口。讲义用 Hanoi 和一对互相调用的函数说明 C 的 “函数” 不是数学的函数：

```c
int f(int n) { return (n <= 1) ? 1 : f(n - 1) + g(n - 2); }
int g(int n) { return (n <= 1) ? 1 : f(n + 1) + g(n - 1); }
```

Fibonacci 可以写成 `int x = f(n - 1); int y = f(n - 2);` 再 `return x + y` 或 `return y + x`，Hanoi 不行。原因是 Hanoi 里的 `printf` 带来全局副作用，而 C/C++ 遵循 “顺序执行”：函数的执行有先后，换顺序输出就不同。C 标准甚至不保证 `return f(n - 1) + f(n - 2);` 从左到右求值，只是现代编译器通常按自然顺序调用、不做激进优化。

状态迁移可以写成三步，完全是机械操作：

```text
1. stack[-1].next_pc = PC + 1     // 记住返回地址
2. stack.push(x = x, PC = f)      // 压入新栈帧
3. 执行 frames[-1].PC 处的语句
```

## 2. 最小程序与 syscall

**取得控制权。** 《计算机系统基础》说程序从 `_start` 开始执行，那就写一个只有 `_start` 的程序，验证加载后确实从这里开始：

```c
void _start() {
  // ...
}
```

**退出程序。** 指令集里没有一条关闭计算机的指令，程序自己是停不下来的。要关机只能借助操作系统，把系统调用的参数放进寄存器，执行 `syscall`：

```asm
movq $SYS_exit, %rax   # exit(
movq $1, %rdi          #   status = 1
syscall                # );
```

操作系统接管后可以任意改变程序状态，包括终止它。

**syscall 的语义。** 对应用程序来说，这是一条区别于所有其他指令的特别指令：只有它能打破 “程序状态”（memory/register）的边界，把状态机完全交给操作系统。讲义用 “全身麻醉” 类比：

- 失去一切对自己的控制权；
- 把权限主动交给另一组权限更高的人，对计算机系统而言就是一条向操作系统代码的跳转，跳转目的地是操作系统 “写死” 的，程序无权更改；
- 服务完成后返回，但操作系统可以做任何事——可能醒来没事，可能肾没了，也可能再也醒不过来。

讲义把这页标为 “整个《操作系统》课最重要的一页 slide”。

## 3. 应用世界：计算 + 系统调用

**应用是什么。** 操作系统本身是感知不到的，能感受到的是它上面运行的进程。讲义把应用分成几层：

| 层次 | 例子 |
| --- | --- |
| Applications（开发） | VSCode、Cursor、gcc、clang、nodejs、gdb、tmux、vim、htop |
| Applications（日用） | LibreOffice、GIMP、Chrome、Firefox、OBS、VLC |
| Utilities | GNU Coreutils、busybox、toybox；shell、binutils、apt/dpkg、ip/ssh/curl、ffmpeg |
| Daemons | systemd 全家（network、logind、udevd）、cron、udiskd、httpd、sshd、dbus、auditd、firewalld |
| 图形与媒体 | Wayland compositor、pulseaudio、pipewire、video4linux |

它们和 `minimal.S` 有区别吗？讲义的简短答案是：**没有**。任何程序 = `minimal.S` = 状态机。可执行文件是操作系统中的对象，ELF 文件就是 “状态机初始状态的描述”：执行信息（类型、入口地址）、指令序列（普通指令/系统调用）、数据。用文本编辑器打开当然是乱码。

**生命周期。** 任何程序总是从被操作系统加载开始（通过另一个进程执行 `execve` 设置初始状态），经历状态机执行（计算 + syscalls），最终调用 `_exit`（`exit_group`）退出。系统调用按子系统分：

- 进程管理：`fork`, `execve`, `exit`, …
- 文件/设备管理：`open`, `close`, `read`, `write`, …
- 存储管理：`mmap`, `brk`, …

**用什么工具打开程序。** 正确工具是 trace，具体到系统调用就是 `strace`。讲义给了两个实验：

```bash
strace -f gcc a.c        # gcc 会启动其他进程，必须 -f
strace xedit             # 图形界面程序按 X11 协议和 X server 通信
```

`gcc` 的例子同时展示了 UNIX Philosophy：编译器的输出可以管道给 `vim -`，编辑器里还能 `%!grep`。过去这是《操作系统》课的 “魔法”，今天 AI 学会了。

`xedit` 在虚拟机里把 X11 命令通过 ssh（X11 forwarding）转发到 Host，所以看到的窗口其实在另一台机器上画出来。

**想象一切应用的实现。** 讲义用三个例子把 “应用 = 计算 + API” 落地：

- 窗口管理器：能直接管理屏幕设备（`read`/`write`/`mmap`），能画一个点就能画任何东西，能和其他进程通信（`send`/`recv`）；
- 任务管理器：访问操作系统提供的进程对象（`readdir`）；
- 杀毒软件：文件静态扫描（`read`）、主动防御（`ptrace`）。

操作系统的职责就是提供令应用程序**舒适**的抽象——对象 + API。

## 自测

1. 为什么说 “程序自己是不能停下来的”？`exit()` 到底做了什么？
   <details><summary>答案</summary>

   指令集里没有关闭计算机的指令，也没有 “把自己从调度里摘掉” 的普通指令，程序只能一直取指执行。`exit()` 最终走 `SYS_exit` 系统调用：把状态码放进寄存器，执行 `syscall`，CPU 跳到操作系统写死的入口，操作系统接管并销毁这个状态机（Linux 上是 `exit_group`）。关机/断电也是操作系统的事。

   </details>

2. 讲义说编译器可以删掉 “所有代码”，前提是什么？
   <details><summary>答案</summary>

   前提是程序一定终止，并且从未调用过外部 API。此时编译后的程序与原来的程序在所有输入下有相同的 API 调用序列（都是空），所以全部代码都是死代码，可以被 DCE。这也说明 “编译正确” 的定义是 “API 调用序列等价”，而不是 “指令一模一样”。

   </details>

3. `strace -f gcc a.c` 里为什么要加 `-f`？
   <details><summary>答案</summary>

   因为 gcc 不是一个人在干活：它 fork/exec 出 `cc1`、`as`、`ld` 等子进程。`-f` 让 strace 跟随子进程，否则只能看到 gcc 自己的系统调用，看不到汇编器和链接器。

   </details>

4. 用 `strace` 观察一个 Hello World，前几个系统调用通常是什么？为什么 `execve` 总是第一个？
   <details><summary>答案</summary>

   第一个一定是 `execve`，因为它是唯一能 “执行程序” 的系统调用，加载器和 shell 都靠它把当前进程重置成目标程序。之后是加载动态链接器、`mmap` 映射 libc、`openat` 读配置/locale、`write` 输出、最后 `exit_group`。不同 libc 和环境的顺序会变，但 “execve 开头、exit_group 结尾” 这条骨架不变。

   </details>

5. 一个窗口管理器需要哪些系统调用能力？用讲义的话回答。
   <details><summary>答案</summary>

   能直接管理屏幕设备（`read`/`write`/`mmap`），能画一个点（于是能画任何东西），能和其他进程通信（`send`/`recv`）。它并不需要什么 “特殊权限”，仍然是计算 + 系统调用。

   </details>

## 与实验 / 前后讲的关系

- 01 讲给了地图（对象 + API），本讲给出第一个严格模型：程序 = 状态机。05 讲把这个模型运行起来，成为进程。
- 03 讲换到硬件视角：同一个状态机模型，初始状态从 `main` 变成 CPU Reset，迁移从 “执行语句” 变成 “执行指令/响应中断”。
- `strace` 是后续所有实验的通用工具：M1 要观察进程如何被创建和退出，M2 要观察文件描述符的打开与复制，都从系统调用序列入手。
- 讲义推荐 OSTEP 第 3 章 Dialogue，以及花时间和 AI 对话了解 GNU Coreutils、Binutils，浏览 gdb 文档里的 Reverse Execution、TUI 等章节。