# 10 · C 标准库和实现 (2)：调试与修改 libc

**一句话：** 有了自己的 musl 和 DWARF，就能把“最小程序”拆到每一条指令，看清 libc 里那些必须机器级 hacking 的角落。

> 视频：[10 - 调试 C 标准库](https://www.bilibili.com/video/BV1yu9cBCEAb/)
> 讲义：[lect10.md](https://jyywiki.cn/OS/2026/lect10.md)
> 专栏：[jyy 操作系统原理 2026](/learning/jyy-os/)

## TL;DR

- 在 freestanding 环境里除了“我的代码”什么都没有：**控制了 `_start` 就控制了一切**，FFI 与 inline assembly 能执行任意系统调用，于是没什么不能实现。
- 实践是编译自己的 musl（`musl-gcc`，`-Og -ggdb`）；讲义的教训是“直接让 AI 搞定”会得到幻觉式的“搞定了”，必须自己改配置并检查。
- 调试信息（DWARF）是二进制里除指令和数据之外的额外信息，把 PC/寄存器/内存这些低级状态映射回栈帧、变量、代码行，本身是一门 bytecode；C++ 异常栈展开（stack unwinding）也靠它。
- `crt1.o` 可以被“反向推出” Initial Process Stack；`printf` 调试能看到 `struct FILE` 内部和最终的系统调用；`setjmp`/`longjmp` 用“前后各写一遍所有寄存器”的技巧能看出哪些是 callee-saved。
- `gettimeofday` 一路调试会进入 vDSO——不一定有真正的系统调用。
- `malloc` 不从操作系统拿小内存：大块用 `mmap` 拿，自己切；工程上的答案是 segregated free lists（slab）加 fast/slow path，因为小对象的分配/回收 scalability 才是瓶颈。

## 1. 编译一份自己的 libc

原理很短：freestanding 环境里除了你的代码什么都没有，所以你控制了 `_start`，就控制了程序启动的全部；FFI 与 inline assembly 可以执行任意系统调用和指令序列；于是“实现一个 libc”只是工程工作量问题。

实例就是 musl-libc：编译一份自己的 `musl-gcc`，用 `-Og -ggdb` 保留调试信息。讲义的翻车记录值得记：上一轮直接让 AI 生成构建步骤，它“幻觉搞定了”，这次是直接修改配置并检查结果。

### 关键代码 / 命令

```bash
./configure --disable-shared --prefix=/usr/local/musl
make -j$(nproc)
make install

# 用自己编的编译器编一个最小程序
/usr/local/musl/bin/musl-gcc -Og -ggdb -o hello hello.c
```

`--disable-shared` 得到静态链接的可执行文件，gdb 里不会在动态链接器里绕圈，读起来干净很多。

## 2. Debug Info：二进制里的第二套语言

二进制文件除了指令和数据，还有额外的信息，作用是把**低级程序状态**（PC、寄存器、内存）翻译成**高级程序状态**（栈帧、变量、代码行）。

演进路线：

- 最初用 `.symtab` 就能做近似的 `addr2line`；
- `gcc -gstabs` 生成 `.stab` 符号表，`addr2line` 更好用；
- 今天是 [DWARF](https://dwarfstd.org/)：它包含一个 bytecode 指令集，能任意访问进程内存，描述“在某个 PC 范围内，变量的值在哪里、怎么算出来”。所以**优化后**的二进制里仍能得到部分信息。

同一套能力支撑了：

| 用途 | 说明 |
| --- | --- |
| Stack unwinding | backtrace、异常传播 |
| Trace / profiler | Perfetto、flame graph |
| Crash dump | core 文件里还原调用栈 |
| AddressSanitizer | 诊断报告里的行号和变量 |

讲义还拿 JavaScript 的 source map 作对照：`node_modules` 里到处是 `.map`（JSON，`sources`、`names`、`mappings`、`sourcesContent`），一旦泄漏就等于泄漏源码。原理和 DWARF 一样——把生成物的位置映射回源程序。

## 3. 单步调试 musl：从 `_start` 开始

回到学习 C 语言时“最简单”的例子，但这次有操作系统知识，可以把每个细节都拆开。

**crt1.o 与程序初始化。** 可以用代码“反向推出” Initial Process Stack：在 `_start` 处停下，读栈上的 `argc`、`argv`、`envp`、`auxv`。这时 `strace` 的输出十分精简——程序还没开始做任何事。

**printf 和 va_args。** 单步进 `printf` 能看到 `struct FILE` 的内部（包括 `stdout` 变量），一直跟到它调用 `write`，和 `strace` 的输出对得上。变参的经典 hack 是拿参数地址当数组：

```c
void foo(int n, ...) {
  intptr_t *vargs = (intptr_t *)&n;
  // vargs[0] 是 n, vargs[1], vargs[2], ...
}
```

这个写法依赖 cdecl 把参数连续压栈，在 x86-64、aarch64、riscv 上都**不能正常工作**——这几个 ABI 都用寄存器传参，所以要靠 `stdarg.h` 里编译器内建的那套机制。

**setjmp / longjmp。** 讲义的做法很巧：在 `setjmp` 前后各写一遍所有寄存器，`longjmp` 前后也各写一遍，然后对比。哪些寄存器被恢复，哪些没有，就分别是 callee-saved 和 caller-saved（call-clobbered）。顺手还能逆向出部分 aarch64 的 calling convention。

**gettimeofday。** 要回答“到底有没有系统调用”：一路跟下去会看到进入 vDSO 的过程，甚至能看到 musl 里**取 `gettimeofday` 实际入口地址**的那段代码。vDSO 是内核映射到用户地址空间的一小段代码，读时钟不需要真正陷入内核。

## 4. malloc 和 free：机制与策略

API 简单到不能再简单：

```c
void *p = malloc(n);
free(p);
```

问题在“内存从哪里来”。操作系统**不支持**分配一小段内存——它只提供 `mmap` 这样的大段映射（`MAP_ANONYMOUS`，超过物理内存上限都行）。所以应用程序每次向操作系统多要一点，自己在上面实现数据结构。

讲义把 `malloc`/`free` 称作“犯下的错误”，引用 Tony Hoare 的 “billion-dollar mistake”（空引用，1965）。原因是最小完备性与机制/策略分离：`open`/`write` 这种 API 不引入额外复杂性（对应到 `pathlib` 很自然），而 `malloc` 要求在**任何可能路径**上都恰好有一次配对的 `free`，且之后不再使用。为了证明这件事，人类走了很多弯路——managed runtime、RAII、ownership/borrowing，还有无穷无尽的 CVE：use after free、concurrent use after free、memory leak。

### 作业：实现 malloc

- `n` 足够大：直接用 `mmap` 分配；
- `n` 不够大：每个 mmap region 维护一个数据结构，管理不相交的小区间集合，需要区间的 find-first 和删除。

顺这条路想下去会想到 balanced BST——讲义说这是“年轻的你们对现实的恐怖一无所知”。1995 年的[综述](http://jyywiki.cn/OS/manuals/malloc-survey.pdf)就说明：segregated free lists 在 1964 年就提出了。所以不要做无意义的“科研实践”。

真正的出发点是观察 workload：

- **大对象分配后，读写数量应当远大于它的大小**。申请 16 MiB 扫一遍就释放，这是 performance bug，不是 feature；
- 推论：**越小的对象创建/分配越频繁**。

于是需要管理的对象分三类：

| 类别 | 例子 | 生命周期 |
| --- | --- | --- |
| 小对象 | 字符串、临时对象 | 可长可短，但分配最频繁 |
| 中对象 | 容器、复杂对象 | 更长 |
| 大对象 | 巨大容器、分配器自身 | 很长 |

结论是“几乎只要管好小对象就好了”（至少对 oslabs 而言）。而所有分配都发生在所有处理器上，所以小对象分配/回收的 **scalability** 才是主要瓶颈，用链表或区间树做 first fit 并不是好想法。

### Fast path / slow path

借《思考，快与慢》的分法：

- **Fast path（System I）**：性能极好、覆盖大部分情况，但小概率会失败；
- **Slow path（System II）**：不在乎快，但把困难的事情做好。

缓存就是这么工作的。具体到分配器，用**空间换简洁**：segregated lists（slab）。

- 每个 slab 里的每个对象都**一样大**；
- 每个线程拥有每个对象大小对应的 slab；
- fast path：立即在线程本地分配完成；
- slow path：`mmap()`。

回收是 O(1)——把对象挂回对应大小的空闲链表即可。这套设计不需要在全局结构上做 find-first，自然就 scalable。

讲义最后给了一句改写 Jim Gray 的话：“Heuristics is dead, Policy is Heuristics, LLM is Policy, Mechanism is King.” 意思是 scaling law 和 bitter lesson 之下，人该做的是搭好舞台、定义 design space（甚至允许 AI 扩充它），而不是手调启发式。让 PhD 学生写 malloc 综述的价值也在这里：学会提取 design space。

## 自测

1. 为什么“控制了 `_start` 就控制了一切”？
   <details><summary>答案</summary>

   `_start` 是内核交给程序的第一条指令，此时还没有任何 libc 状态。谁实现 `_start` 谁就决定如何解析初始栈（`argc`/`argv`/`envp`）、初始化运行时、调用 `main`、以及退出时做什么。加上 inline assembly 可以直接发系统调用，所以不依赖任何现成库也能构造出完整程序。

   </details>

2. DWARF 解决什么问题？为什么优化后的代码仍能得到部分调试信息？
   <details><summary>答案</summary>

   它把 PC/寄存器/内存这些低级状态映射回源程序的高级状态（哪个函数、哪一行、变量存在哪个寄存器或栈槽）。DWARF 本身是一门 bytecode，用表达式描述“在某个 PC 范围内变量值怎么算出来”，所以即使编译器重排、变量只在某段范围有效，也能给出正确（或部分正确）的信息。

   </details>

3. 为什么用 `intptr_t *vargs = (intptr_t *)&n` 取变参在 x86-64 上不成立？
   <details><summary>答案</summary>

   那个写法依赖 cdecl 把实参依次压在栈上、`&n` 之后连续排列。x86-64 SysV ABI 用寄存器传递前若干个整型参数，还区分 SSE 寄存器，栈上的布局和“参数连续”完全不同。所以必须用 `stdarg.h` 的 `va_start`/`va_arg`，它们由编译器内建支持，知道每个参数的类别和位置。

   </details>

4. 为什么 `gettimeofday` 可能不产生系统调用？
   <details><summary>答案</summary>

   因为内核把一段只读代码和数据映射进了用户地址空间（vDSO），其中实现了读时钟的函数。libc 在初始化时解析出实际入口地址，之后调用直接跑在用户态，不陷入内核，所以 `strace` 里看不到对应的系统调用。只有在 vDSO 不可用或需要更精确语义时才退回真正的系统调用。

   </details>

5. 为什么 slab（segregated free lists）比“一个全局区间树 + first fit”更适合做小对象分配？
   <details><summary>答案</summary>

   因为小对象分配极其频繁，且发生在所有 CPU 上，全局结构会成为竞争瓶颈，find-first 还要在不相交区间集合上查找。slab 按对象大小分档，每档每线程一份空闲链表，分配和回收都是 O(1) 且基本无锁（fast path 只碰线程本地结构），只有缺内存时才走 slow path 向 `mmap` 要大块。

   </details>

## 与实验 / 前后讲的关系

- 09 讲说“去调试 musl”，本讲把它做成流程：编译、看 DWARF、单步 `crt1.o`、`printf`、`setjmp`、`gettimeofday`，最后落到 `malloc`。
- 06 讲的 `mmap`/`mprotect` 在这里是分配器的底层机制；07 讲的文件描述符在 `FILE *` 里被封装；08 讲的 shell 是“不用 libc 也能写应用”的对照。
- 11 讲接着讲可执行文件（链接和加载），`crt1.o` 与 `_start` 正是两讲的接缝。
- 与 lab：M4 是 libc/runtime 相关的那一个；本讲的 musl 构建、Debug Info 阅读、`malloc` 的 fast/slow path 设计都是 M4 的直接工具。
- 讲义阅读材料：在 AI 的帮助下调试 musl libc 中你感兴趣的函数。