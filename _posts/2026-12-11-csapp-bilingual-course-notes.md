---
title: "CS:APP 双语笔记：12 章，从 C 源码读到并发"
date: 2026-12-11 22:30:00 +0800
categories: [c, basics]
tags: [csapp, x86-64, assembly, cache, virtual-memory, concurrency, cmu, systems]
description: >-
  Bryant 与 O'Hallaron《Computer Systems: A Programmer's Perspective》3e 的课程地图：
  12 章各自只回答一个问题、与 CMU 15-213 的 27 讲怎么对应（第 4 章没有讲次）、
  8 个 LAB 该在第几章之后做，以及这套笔记为什么坚持"中文正文 + 英文折叠"。
---

> 官方站点：[csapp.cs.cmu.edu/3e](https://csapp.cs.cmu.edu/3e/home.html) ·
> 课程：[CMU 15-213 Fall 2015 schedule](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/schedule.html) ·
> 专栏：[CS:APP 双语笔记](/learning/csapp/) ·
> 12 篇源文件：[csapp-notes/](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/csapp-notes)

大多数人是这样认识这本书的：一本 1000 页的砖头，被拆成"数据表示""汇编""缓存""虚拟内存"四块考试重点。这样读不会错，但也拿不到这本书真正给的东西。

CS:APP 的副标题是 *A Programmer's Perspective*。它不是把计算机组成原理、操作系统、编译原理三本书各切一章拼起来，而是反过来问：**一个写 C 的人，为了让程序跑对、跑快，必须知道哪些机器层的事实？** 于是每一章都从一段 C 代码出发，落到寄存器、缓存行、页表或者线程栈上，再回到"所以你在代码里该怎么写"。

这个专栏把 12 章做成了 12 篇双语笔记：**中文是正文，每节末尾折叠英文对照**。下面说明它怎么组织、怎么读、素材从哪来。

## 一、12 章各自只回答一个问题

教材的 12 章不是平铺的知识点，是一条**从源码到并发**的路径。把每章压成一句话，路径就出来了：

| 部分 | 章 | 这一章只回答的问题 |
| --- | --- | --- |
| 全景 | 01 全景 | 一个 `hello` 从 `.c` 到输出的路上，经过了几层抽象？ |
| I. 程序结构与执行 | 02 信息表示 | 同一串位，为什么可以是 `-1`、`4294967295` 或者 `NaN`？ |
| | 03 机器级表示 | C 的 `if`、`for`、函数调用、数组下标，在寄存器上长什么样？ |
| | 04 处理器体系结构 | 一条指令要几个周期？流水线为什么必须有旁路和气泡？ |
| | 05 优化性能 | 同样的算法，为什么写法不同能差 10 倍？ |
| | 06 存储层次 | 为什么行优先遍历快、列优先遍历慢？ |
| II. 在系统上运行程序 | 07 链接 | `undefined reference` 到底是谁在抱怨？ |
| | 08 异常控制流 | `fork` 一次调用为什么两次返回？Ctrl-C 是什么？ |
| | 09 虚拟内存 | 每个进程都以为自己独占内存，这个幻觉怎么维持？ |
| III. 程序间的交互与通信 | 10 系统级 I/O | 为什么 `read` 只读了 100 字节而不是 4096？ |
| | 11 网络编程 | socket 和文件描述符是什么关系？ |
| | 12 并发编程 | 加了锁为什么还是会错？ |

第 1 章是唯一"没有新知识"的一章——它把后面 11 章用到的概念先各演示一遍。**它值得读两遍**：第一遍在开头，第二遍在读完第 9 章之后，那时 `hello` 的每一行输出你都能说清是谁写的。

<details markdown="1">
<summary>English</summary>

Most people meet this book as a 1000-page brick split into four exam topics: data representation, assembly, caches, virtual memory. That reading is not wrong, but it misses what the book actually offers.

CS:APP's subtitle is *A Programmer's Perspective*. It is not three textbooks (computer organization, operating systems, compilers) with one chapter taken from each; it asks the reverse question: **which machine-level facts must a C programmer know in order to make a program correct and fast?** So every chapter starts from a piece of C, lands on registers, cache lines, page tables or thread stacks, and returns to "therefore write your code this way".

This column turns the 12 chapters into 12 bilingual notes: **Chinese is the body, English is folded away at the end of each section**. What follows explains how it is organised, how to read it, and where the material comes from.

## 1. Each of the 12 chapters answers exactly one question

The 12 chapters are not a flat list of topics; they form a path **from source code to concurrency**. Compress each chapter into one sentence and the path appears:

| Part | Chapter | The one question it answers |
| --- | --- | --- |
| Overview | 01 A Tour | How many layers of abstraction does one `hello` cross from `.c` to output? |
| I. Program structure and execution | 02 Information | Why can the same bits be `-1`, `4294967295`, or `NaN`? |
| | 03 Machine level | What do `if`, `for`, calls and subscripts look like in registers? |
| | 04 Processor | How many cycles does an instruction take, and why does a pipeline need forwarding and bubbles? |
| | 05 Optimization | Why can the same algorithm differ by 10× depending on how it is written? |
| | 06 Memory hierarchy | Why is row-major traversal fast and column-major slow? |
| II. Running programs on a system | 07 Linking | Who exactly complains with `undefined reference`? |
| | 08 Exceptional control flow | Why does one `fork` call return twice, and what is Ctrl-C? |
| | 09 Virtual memory | How is the illusion that each process owns memory maintained? |
| III. Interaction and communication | 10 System-level I/O | Why did `read` return 100 bytes instead of 4096? |
| | 11 Network programming | How is a socket related to a file descriptor? |
| | 12 Concurrency | Why does adding a lock still produce bugs? |

Chapter 1 is the one chapter with no new knowledge — it demonstrates every concept the next eleven chapters use. **It deserves two readings**: once at the start, once after chapter 9, when you can account for every line of `hello`'s output.

</details>

## 二、章与讲不是一一对应（第 4 章没有讲次）

CMU 15-213 是这门课的原始形态，Fall 2015 的 27 讲由 Bryant 与 O'Hallaron 亲自讲，讲义已按 3e 更新，PDF 与代码全部公开。但它**不是**按章讲的：

| 教材章 | 15-213 讲次 | 差异的原因 |
| --- | --- | --- |
| 01 | 01 | 一一对应 |
| 02 | 02–04 | 「位与整数」两讲 + 「浮点」一讲 |
| 03 | 05–09 | 五讲：基础、控制、过程、数据、高级 |
| **04** | **无** | **15-213 不安排第 4 章的课**，只留 Architecture Lab |
| 05 | 10 | 一讲，CPE 与关键路径 |
| 06 | 11–12 | 「存储层次」+「缓存存储器」 |
| 07 | 13 | 一一对应 |
| 08 | 14–15 | 「异常与进程」+「信号」 |
| 09 | 17–19 | 概念、系统、分配器三讲（第 20 讲只有 malloc 高级材料） |
| 10 | 16 | **故意提前**：Shell Lab 比 Malloc Lab 先到期 |
| 11 | 21–22 | 两部分 |
| 12 | 23–26 | 并发、同步基础、同步进阶、线程级并行 |

第 4 章是唯一"教材有、课堂没有"的章：它讲 Y86-64 与流水线，是整本书最像"硬件课"的一章，也是唯一能用模拟器把每一步都跑出来的章（`sim.tar` 里的 YAS/YIS/HCL2C）。笔记里明确标了这一点，没有假装有课堂内容——这也是这套笔记的一条硬规则：**素材里没有的不写**。

<details markdown="1">
<summary>English</summary>

CMU 15-213 is the original form of this course. The 27 Fall 2015 lectures were taught by Bryant and O'Hallaron themselves, the slides are fully updated for the 3rd edition, and the PDFs plus code are public. But the lectures **do not follow the chapters**:

| Chapter | 15-213 lectures | Why they differ |
| --- | --- | --- |
| 01 | 01 | one to one |
| 02 | 02–04 | two on bits and integers, one on floating point |
| 03 | 05–09 | five: basics, control, procedures, data, advanced |
| **04** | **none** | **15-213 schedules no lecture for chapter 4**, only the Architecture Lab |
| 05 | 10 | one lecture on CPE and the critical path |
| 06 | 11–12 | memory hierarchy plus cache memories |
| 07 | 13 | one to one |
| 08 | 14–15 | exceptions and processes, then signals |
| 09 | 17–19 | concepts, systems, and the allocator (lecture 20 is malloc-advanced material) |
| 10 | 16 | **deliberately earlier**: Shell Lab is due before Malloc Lab |
| 11 | 21–22 | two parts |
| 12 | 23–26 | concurrency, synchronization basics, advanced, thread-level parallelism |

Chapter 4 is the only chapter the book has and the course does not teach: it covers Y86-64 and pipelining, the most hardware-flavoured chapter, and the only one where a simulator can show every step (`sim.tar` ships YAS, YIS and HCL2C). The notes say so explicitly instead of pretending there is lecture content — one of the column's hard rules: **do not write what the sources do not contain**.

</details>

## 三、8 个 LAB 该在哪一章之后做

LAB 是这本书的一半。它们不是练习题，而是"必须动手才能相信"的验证：Data Lab 让你在禁止循环与条件语句的限制下思考位运算，Malloc Lab 让你自己写一个分配器并量化碎片，Proxy Lab 把 I/O、网络、并发三章压成一个程序。

| LAB | 覆盖章 | 做完它你应该能说清 |
| --- | --- | --- |
| [Data Lab](https://csapp.cs.cmu.edu/3e/datalab.pdf) | 02 | 为什么 `~x + 1 == -x`，以及补码的最小值为什么没有相反数 |
| [Bomb Lab](https://csapp.cs.cmu.edu/3e/bomblab.pdf) | 03 | 六个 phase 分别用了哪种比较、哪种循环、哪种递归 |
| [Attack Lab](https://csapp.cs.cmu.edu/3e/attacklab.pdf) | 03 | 返回地址被覆盖之后，控制流如何被接管；ROP 为什么能绕过 NX |
| [Architecture Lab](https://csapp.cs.cmu.edu/3e/archlab.pdf) | 04 | 加一条指令要改哪几处；`ncopy` 的 CPE 从 14.24 压到 9 以下靠的是什么 |
| [Cache Lab](https://csapp.cs.cmu.edu/3e/cachelab.pdf) | 06 | 一个 32×32 的转置为什么能在 1 KB 缓存上快 27 倍 |
| [Shell Lab](https://csapp.cs.cmu.edu/3e/shlab.pdf) | 08 / 10 | `fork`+`execve`+`waitpid`+信号+重定向怎么组成一个 shell |
| [Malloc Lab](https://csapp.cs.cmu.edu/3e/malloclab.pdf) | 09 | 吞吐率与利用率为什么是一对矛盾 |
| [Proxy Lab](https://csapp.cs.cmu.edu/3e/proxylab.pdf) | 11 / 12 | 一个带缓存的多线程 HTTP 代理要处理哪几类竞争 |

官方评分材料（含答案与 autolab 配置）需要教师账号，公开的是 writeup 与自测 handout。每篇笔记末尾的"与 LAB"表格给的就是这些链接，以及**真正会卡住人的坑**（字节序写反、`ret` 对齐、`ncopy` 超 1000 字节、缓存阈值写死）。

<details markdown="1">
<summary>English</summary>

The labs are half of this book. They are not exercises but proofs you can only accept by building them: Data Lab forces you to think in bit operations with loops and conditionals banned, Malloc Lab makes you write an allocator and measure fragmentation, Proxy Lab compresses the I/O, network and concurrency chapters into one program.

| Lab | Chapters | What you should be able to explain afterwards |
| --- | --- | --- |
| [Data Lab](https://csapp.cs.cmu.edu/3e/datalab.pdf) | 02 | why `~x + 1 == -x`, and why two's-complement minimum has no positive counterpart |
| [Bomb Lab](https://csapp.cs.cmu.edu/3e/bomblab.pdf) | 03 | which comparison, loop and recursion each of the six phases uses |
| [Attack Lab](https://csapp.cs.cmu.edu/3e/attacklab.pdf) | 03 | how control flow is hijacked once the return address is overwritten, and why ROP defeats NX |
| [Architecture Lab](https://csapp.cs.cmu.edu/3e/archlab.pdf) | 04 | which places must change to add an instruction, and what pushes `ncopy` CPE from 14.24 below 9 |
| [Cache Lab](https://csapp.cs.cmu.edu/3e/cachelab.pdf) | 06 | how a 32×32 transpose goes 27× faster on a 1 KB cache |
| [Shell Lab](https://csapp.cs.cmu.edu/3e/shlab.pdf) | 08 / 10 | how `fork`+`execve`+`waitpid`+signals+redirection make a shell |
| [Malloc Lab](https://csapp.cs.cmu.edu/3e/malloclab.pdf) | 09 | why throughput and utilisation are in tension |
| [Proxy Lab](https://csapp.cs.cmu.edu/3e/proxylab.pdf) | 11 / 12 | which races a cached multi-threaded HTTP proxy must handle |

The official grading materials (solutions, autolab configs) need an instructor account; the public artifacts are the writeups and self-study handouts. Each note's "与 LAB" table links exactly those, plus **the pitfalls that actually stop people** (reversed byte order, `ret` alignment, `ncopy` exceeding 1000 bytes, hard-wired cache thresholds).

</details>

## 四、三条阅读路线

**A. C 程序员补课（10 篇）**：`01 → 02 → 03 → 06 → 07 → 08 → 09 → 10 → 11 → 12`。跳过 04、05 不影响写代码。读完应能回答：`int` 溢出为什么是未定义行为、`printf("%d", x)` 里 `x` 其实是 `long` 会发生什么、`fork` 之后缓冲区为什么重复输出、`malloc(0)` 返回什么。

**B. 完整通读（12 篇）**：按章序配 8 个 LAB。第 4 章配合 `sim.tar` 的模拟器自学，Architecture Lab 就是它的考场。这条路要走完约 3 个月，但走完之后你读任何一篇系统论文都不会卡在"这层抽象是什么"。

**C. 只关心性能**：`01 → 05 → 06 → 09`。第 5 章给 CPE 与关键路径，第 6 章给缓存与分块，第 9 章给 TLB 与页表——三章合起来解释了"同样的算法为什么写法不同差 10 倍"，也是读 jemalloc、Sidekiq 内存、数据库 buffer pool 这些专栏的前置。

<details markdown="1">
<summary>English</summary>

**A. Backfill for C programmers (10 notes)**: `01 → 02 → 03 → 06 → 07 → 08 → 09 → 10 → 11 → 12`. Skipping 04 and 05 does not stop you writing code. Afterwards you should be able to answer: why integer overflow is undefined behavior, what happens when `printf("%d", x)` is handed a `long`, why a buffer is printed twice after `fork`, and what `malloc(0)` returns.

**B. Full read (12 notes)**: in chapter order with all eight labs. Chapter 4 is self-study with the `sim.tar` simulator, and the Architecture Lab is its exam. This route takes about three months, and afterwards no systems paper will stop you at "what abstraction is this layer".

**C. Performance only**: `01 → 05 → 06 → 09`. Chapter 5 gives CPE and the critical path, chapter 6 gives caches and blocking, chapter 9 gives the TLB and page tables — together they explain "why the same algorithm differs by 10×", and they are the prerequisite for the allocator, Sidekiq memory and database buffer-pool columns.

</details>

## 五、为什么坚持"中文正文 + 英文折叠"

三个理由，都不是排版偏好：

1. **术语必须在两种语言里对齐**。"storage hierarchy" 是"存储层次"还是"存储器层次结构"、"forwarding" 是"旁路"还是"转发"，每个译法背后都有一层理解。双语并排能逼着人核对原词，避免用一个模糊的中文词盖住一个精确的英文词。
2. **教材原文极精确，翻译一定会丢信息**。`The condition codes CF, ZF, SF, and OF` 这种句子，中文写成"条件码"就丢了四个具体标志。所以术语表逐条给了英文原词与一句话辨析。
3. **代码与数字不能翻**。寄存器名、指令名、`0x3FF0000000000000` 这类位模式，两边必须一字不差；折叠块里只翻文字，不翻代码。

格式上跟随仓库既有约定（见 [`docs/bilingual-post-template.md`](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/docs/bilingual-post-template.md)）：中文是正文，每节末尾一个 `<details markdown="1"><summary>English</summary>` 折叠块。写规范与自查表在 [`csapp-notes/STYLE.md`](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/csapp-notes/STYLE.md)，术语表在 [`csapp-notes/GLOSSARY.md`](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/csapp-notes/GLOSSARY.md)。

## 六、素材边界

这套笔记只引两类东西：

- **教材 3e 的章节结构**（来自官方目录 [`preface3e.pdf`](https://csapp.cs.cmu.edu/3e/pieces/preface3e.pdf)）。引用一律写"第 N 章 N.x 节"，**不写页码**——纸质书重印版的页码与 PDF 版本对不上，写了也无法核对。
- **CMU 15-213 Fall 2015 的公开讲义 PDF**，每篇头部与"参考"逐条给 URL；涉及具体数字的地方标出讲次与讲义文件名。

能跑的地方都跑过：反汇编来自本机 `gcc (GCC) 16.2.1`，栈溢出的退出码、`readelf` 的 `GNU_STACK` 权限、`malloc` 分配器的对齐与合并都是实测；跑不出来的（比如教材里的 `gets` 已被 C11 与 glibc 移除）就写明"用 `strcpy` 复现同一机制"。

不写的东西：教材页码、编造的录像时间戳、没有来源的性能倍数。"据说这段代码快 3 倍"这种句子，在系统课里是最贵的一句话——读者会照它改代码。

## 后续可扩展

12 篇写成"机制 + 可复现实验"之后，还缺三类东西：8 个 LAB 的完整实验记录（现在的"与 LAB"表格只给入口与坑）、与 RISC-V 版的对照（同一段 C 在两种 ISA 上的机器级差异）、以及 `perf`/`valgrind` 在真实项目上的读法。这些会作为单篇补进专栏，而不是塞进章节笔记里。

<details markdown="1">
<summary>English</summary>

## Why "Chinese body plus folded English"

Three reasons, none of them typographic preference:

1. **Terminology has to line up across two languages.** Each rendering of "storage hierarchy" or "forwarding" carries a layer of understanding; seeing both forces you to check the source word instead of letting a vague Chinese phrase cover a precise English one.
2. **The textbook is extremely precise, and translation always loses something.** A sentence like "the condition codes CF, ZF, SF, and OF" loses four specific flags the moment it becomes "条件码". That is why the glossary gives the English term and a one-line distinction for every entry.
3. **Code and numbers do not get translated.** Register names, instruction mnemonics and bit patterns such as `0x3FF0000000000000` must be byte-identical on both sides; the folded block translates prose only.

The format follows the repository convention (see `docs/bilingual-post-template.md`): Chinese is the body and each section ends with a `<details markdown="1"><summary>English</summary>` block. The writing contract lives in `csapp-notes/STYLE.md` and the glossary in `csapp-notes/GLOSSARY.md`.

## Source boundaries

These notes cite two kinds of material:

- **The chapter structure of CS:APP3e**, taken from the official table of contents (`preface3e.pdf`). References read "chapter N, section N.x" and **never give page numbers** — page numbers differ between printings and cannot be verified against a PDF.
- **The public CMU 15-213 Fall 2015 lecture PDFs**, with URLs in each note's header and reference list, and the lecture number named wherever a specific number comes from.

Everything runnable was run: disassemblies come from the local `gcc (GCC) 16.2.1`, the stack-overflow exit codes, the `GNU_STACK` permissions from `readelf`, and the allocator's alignment and coalescing were measured. What cannot be run — such as the textbook's `gets`, removed by C11 and glibc — is flagged as "reproduced with `strcpy`".

What is deliberately absent: page numbers, invented video timestamps, and performance multipliers with no source. "This code is 3× faster, supposedly" is the most expensive sentence in a systems course, because readers will change their code to match it.

## Possible extensions

With the twelve notes written as "mechanism plus reproducible experiment", three things remain: full lab write-ups for the eight labs (the current tables only give entry points and pitfalls), a comparison with the RISC-V edition (the same C, two ISAs, at machine level), and how to read `perf`/`valgrind` on real projects. Those will land as standalone posts rather than being squeezed into the chapter notes.

</details>
