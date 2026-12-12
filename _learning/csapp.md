---
title: CS:APP 双语笔记
icon: fas fa-diagram-project
blurb: 'Bryant 与 O''Hallaron《Computer Systems: A Programmer''s Perspective》3e 的 12 章中英双语笔记：从 C 源码到机器码、处理器、存储层次、链接、虚拟内存与并发，每章配 15-213 Fall 2015 官方讲义与对应 LAB 的入口、约束和常见坑。'
order: 36
group: courses
---

Randal E. Bryant 与 David R. O'Hallaron 的 **《Computer Systems: A Programmer's Perspective》**（CS:APP3e）
从程序员视角把 C 语言、汇编、机器码、处理器、存储层次、链接、虚拟内存与并发串成一条线。
这个专栏是 12 章的双语笔记：**中文正文 + 每节末尾折叠英文对照**，术语统一按术语表。

- 官方站点：[csapp.cs.cmu.edu/3e](https://csapp.cs.cmu.edu/3e/home.html)
- 目录与前言：[preface3e.pdf](https://csapp.cs.cmu.edu/3e/pieces/preface3e.pdf)
- 课程：CMU 15-213 *Introduction to Computer Systems*，对齐 **Fall 2015** 讲义（27 讲，公开 PDF）
- 实验：[官方 LAB 页](https://csapp.cs.cmu.edu/3e/labs.html)，8 个 LAB 全部给出公开 writeup

## 12 章

源文件在站点仓库 [`csapp-notes/`](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/csapp-notes)：

| # | 章节 | 一句话模型 | 讲次 | LAB |
| --- | --- | --- | --- | --- |
| 01 | [全景：一个 hello 的旅程](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/csapp-notes/01-tour.md) | 源码 → 可执行 → 进程 → 输出，四层抽象各管一段 | 01 | — |
| 02 | [信息的表示与处理](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/csapp-notes/02-bits-and-integers.md) | 位模式 + 解释 = 值；溢出、截断、舍入都是算术的一部分 | 02–04 | Data Lab |
| 03 | [程序的机器级表示](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/csapp-notes/03-machine-level-programs.md) | C 的控制与数据落在寄存器、条件码、栈帧上 | 05–09 | Bomb / Attack Lab |
| 04 | [处理器体系结构](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/csapp-notes/04-processor-architecture.md) | ISA 是契约，流水线是实现，冒险是代价 | 无 | Architecture Lab |
| 05 | [优化程序性能](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/csapp-notes/05-optimizing-performance.md) | 性能 = 指令数 × CPE，优化就是缩短关键路径 | 10 | — |
| 06 | [存储层次](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/csapp-notes/06-memory-hierarchy.md) | 存储器是金字塔，性能来自局部性 | 11–12 | Cache Lab |
| 07 | [链接](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/csapp-notes/07-linking.md) | 符号解析 + 重定位；共享库把它推迟到加载时 | 13 | — |
| 08 | [异常控制流](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/csapp-notes/08-exceptional-control-flow.md) | 异常、进程、信号都在改 PC | 14–15 | Shell Lab |
| 09 | [虚拟内存](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/csapp-notes/09-virtual-memory.md) | 地址空间是幻觉，页表是映射，`malloc` 在它上面切块 | 17–19 | Malloc Lab |
| 10 | [系统级 I/O](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/csapp-notes/10-system-level-io.md) | 一切皆文件；短计数是常态 | 16 | Shell / Proxy Lab |
| 11 | [网络编程](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/csapp-notes/11-network-programming.md) | 网络是 I/O 设备，socket 是 fd | 21–22 | Proxy Lab |
| 12 | [并发编程](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/csapp-notes/12-concurrent-programming.md) | 共享状态 + 交错执行，同步是把交错变确定 | 23–26 | Proxy Lab |

## 三条阅读路线

1. **C 程序员补课（10 篇）**：`01 → 02 → 03 → 06 → 07 → 08 → 09 → 10 → 11 → 12`，跳过 04、05 不影响写代码。
2. **完整通读（12 篇）**：按章序配 8 个 LAB；第 4 章没有讲次，用 `sim.tar` 的 Y86-64 模拟器自学。
3. **只关心性能**：`01 → 05 → 06 → 09`，CPE、关键路径、缓存分块、TLB 一次讲完。

## 这个专栏怎么来的

素材只有两个来源：**教材 3e** 与 **CMU 15-213 Fall 2015 的官方讲义**（Bryant / O'Hallaron 授课，
讲义已按 3e 更新，PDF 公开）。教材页码不写（版本不同无法核对），讲义每篇逐条给 URL；
章节与讲次不是一一对应，第 4 章在 15-213 里没有讲次，笔记里明确标注，不假装有课堂内容。

写作规范见 [`csapp-notes/STYLE.md`](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/csapp-notes/STYLE.md)，
术语统一见 [`csapp-notes/GLOSSARY.md`](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/csapp-notes/GLOSSARY.md)（130 余条中英对照 + 一句话辨析）。

## 相关专栏

- [分配器阅读笔记](/learning/malloc/) — 第 9 章 9.9 的 `malloc` 在 glibc / musl / jemalloc 里的三种答案
- [jyy 操作系统原理 2026](/learning/jyy-os/) — 第 8、9 章的进程与地址空间在 OS 课里的展开
- [CMU 15-445 数据库系统](/learning/cmu-15-445/) — 第 6、10 章的存储层次与 I/O 是 buffer pool 的前置
- [Ruby / Rails 线程安全](/learning/ruby-thread-safety/) — 第 12 章的同步原语在语言运行时里的落地
- [计算机网络 · CS144](/learning/networking/) — 第 11 章的 socket 只是接口，CS144 补的是它背后的 TCP 状态机与 8 个 checkpoint
- [并行计算 · CS149](/learning/parallel/) — 第 5、6 章（CPE、缓存分块）在这里变成能量化的并行性能模型

第 11 章读完想继续往下走，CS144 是最直接的下一站：`socket()` 之下的序号换算、重传定时器、
拥塞窗口都在实验里真的写一遍；本专栏只讲到「网络是 I/O 设备」，再往下就属于传输层了。
