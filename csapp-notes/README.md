# CS:APP 双语笔记（Computer Systems: A Programmer's Perspective, 3e）

Randal E. Bryant 与 David R. O'Hallaron 的 *Computer Systems: A Programmer's Perspective*（CS:APP3e）
12 章的中英双语笔记。**中文是正文，每节末尾 `<details markdown="1">` 折叠英文对照**——
中文读起来不断流，英文侧可以用来核对术语与原文表述。

- 教材：Bryant & O'Hallaron, *CS:APP3e*, Pearson 2015（ISBN 978-0-13-409266-9）
- 官方站点：<https://csapp.cs.cmu.edu/3e/home.html>
- 官方目录与前言：<https://csapp.cs.cmu.edu/3e/pieces/preface3e.pdf>
- 课程：CMU 15-213 *Introduction to Computer Systems*，本节笔记对齐 **Fall 2015**（Bryant / O'Hallaron 亲自授课，
  讲义已按 3e 全面更新，PDF/PPTX 公开）

这份笔记**不是教材的替代品，也不是教材的翻译**。教材讲"为什么这样设计"，这里补三件教材里分散的东西：

1. **一条从 C 到芯片的路径**：一段 C 源码 → `gcc -Og -S` 的汇编 → 汇编的机器码 → 处理器怎么执行 → 数据怎么穿过存储层次。
2. **每章的模型一句话**：12 章各自只回答一个问题，笔记先给答案再给推导。
3. **章节 ↔ 讲次 ↔ LAB 的对应关系**：官方 27 讲与 12 章不是一一对应（第 6 章对应第 11–12 讲，第 9 章对应第 17–19 讲），
   第 4 章在 15-213 里**没有讲次**，只有 Architecture Lab。笔记里逐条标出来，避免对不上号。

## 素材与边界

| 来源 | 位置 | 用法 |
| --- | --- | --- |
| 教材 3e | 第 N 章 N.x 节 | 章节结构、术语、结论；**不写页码**（纸质书版本不同无法核对） |
| CMU 15-213 Fall 2015 讲义 | `.../15213-f15/www/lectures/NN-*.pdf` | 每篇头部与"参考"里逐条给 URL；内容以讲义为准 |
| 课堂录像 | [Panopto 文件夹](https://scs.hosted.panopto.com/Panopto/Pages/Sessions/List.aspx#folderID=%22b96d90ae-9871-4fae-91e2-b1627b43e25e%22) | 需 CMU 账号，笔记不依赖录像时间戳 |
| 官方 LAB | <https://csapp.cs.cmu.edu/3e/labs.html> | 每篇末尾"与 LAB"表给入口、约束、常见坑 |
| Web Asides | <https://csapp.cs.cmu.edu/3e/waside.html> | `data:tmin`、`data:tneg`、`asm:easm`、`arch:vlog`、`arch:hcl`、`opt:simd`、`mem:blocking` |

讲义与教材的版权归作者与 CMU 所有；本目录只保留**自己写的笔记**与链接，不转载 PDF、不复制原文段落。

## 12 章

| # | 章节 | 一句话模型 | 15-213 讲次 | LAB |
| --- | --- | --- | --- | --- |
| 01 | [A Tour of Computer Systems](01-tour.md) | 一个 `hello` 从源码到输出，穿过四层抽象 | 01 | — |
| 02 | [Representing and Manipulating Information](02-bits-and-integers.md) | 位模式 + 解释 = 值；溢出与舍入是算术的一部分 | 02–04 | Data Lab |
| 03 | [Machine-Level Representation of Programs](03-machine-level-programs.md) | C 的控制与数据都落到寄存器、条件码、栈帧上 | 05–09 | Bomb Lab / Attack Lab |
| 04 | [Processor Architecture](04-processor-architecture.md) | ISA 是契约，流水线是实现，冒险是代价 | **无讲次** | Architecture Lab |
| 05 | [Optimizing Program Performance](05-optimizing-performance.md) | 性能 = 指令数 × CPE，优化就是缩短关键路径 | 10 | — |
| 06 | [The Memory Hierarchy](06-memory-hierarchy.md) | 存储器是金字塔，性能来自局部性 | 11–12 | Cache Lab |
| 07 | [Linking](07-linking.md) | 链接是符号解析 + 重定位，共享库把它推迟到加载时 | 13 | — |
| 08 | [Exceptional Control Flow](08-exceptional-control-flow.md) | 控制流不只跳转：异常、进程、信号都在改 PC | 14–15 | Shell Lab |
| 09 | [Virtual Memory](09-virtual-memory.md) | 地址空间是幻觉，页表是映射，`malloc` 在它上面切块 | 17–19 | Malloc Lab |
| 10 | [System-Level I/O](10-system-level-io.md) | 一切皆文件，`read` 的短计数是常态不是异常 | 16 | Shell Lab / Proxy Lab |
| 11 | [Network Programming](11-network-programming.md) | 网络是 I/O 设备，socket 是 fd，协议是字节流上的约定 | 21–22 | Proxy Lab |
| 12 | [Concurrent Programming](12-concurrent-programming.md) | 并发是"共享状态 + 交错执行"，同步是把交错变回确定的唯一手段 | 23–26 | Proxy Lab |

讲次对照来自 15-213 Fall 2015 的官方 schedule：
<https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/schedule.html>

## 三条阅读路线

**A. 从 C 程序员到系统程序员（10 篇）**：`01 → 02 → 03 → 06 → 07 → 08 → 09 → 10 → 11 → 12`。
跳过第 4、5 章不影响写代码，但要读懂"为什么这个循环快"就必须回到 05、06。
读完应能回答：`int` 溢出为什么是 UB、`printf("%d", x)` 里 `x` 是 `long` 会怎样、
`fork` 之后缓冲区为什么重复输出、`malloc(0)` 返回什么、多线程下 `errno` 为什么不是全局的。

**B. 完整通读（12 篇）**：按章序，配 8 个 LAB。第 4 章没有讲次，用 `sim.tar` 的 Y86-64 模拟器 +
`simguide.pdf` 自学，Architecture Lab 就是它的考场。

**C. 只想知道"性能从哪来"**：`01 → 05 → 06 → 09`。第 5 章给 CPE 与关键路径，第 6 章给缓存与分块，
第 9 章给 TLB 与页表——这三章合起来解释了为什么"同样的算法，写法不同差 10 倍"。

## 12 篇与 8 个 LAB

| LAB | 覆盖章节 | 官方 writeup | 自测材料 |
| --- | --- | --- | --- |
| Data Lab | 02 | [datalab.pdf](https://csapp.cs.cmu.edu/3e/datalab.pdf) | [datalab-handout.tar](https://csapp.cs.cmu.edu/3e/datalab-handout.tar) |
| Bomb Lab | 03 | [bomblab.pdf](https://csapp.cs.cmu.edu/3e/bomblab.pdf) | [bomb.tar](https://csapp.cs.cmu.edu/3e/bomb.tar) |
| Attack Lab | 03 | [attacklab.pdf](https://csapp.cs.cmu.edu/3e/attacklab.pdf) | [target1.tar](https://csapp.cs.cmu.edu/3e/target1.tar) |
| Architecture Lab | 04 | [archlab.pdf](https://csapp.cs.cmu.edu/3e/archlab.pdf) | [archlab-handout.tar](https://csapp.cs.cmu.edu/3e/archlab-handout.tar) |
| Cache Lab | 06 | [cachelab.pdf](https://csapp.cs.cmu.edu/3e/cachelab.pdf) | [cachelab-handout.tar](https://csapp.cs.cmu.edu/3e/cachelab-handout.tar) |
| Shell Lab | 08 / 10 | [shlab.pdf](https://csapp.cs.cmu.edu/3e/shlab.pdf) | [shlab-handout.tar](https://csapp.cs.cmu.edu/3e/shlab-handout.tar) |
| Malloc Lab | 09 | [malloclab.pdf](https://csapp.cs.cmu.edu/3e/malloclab.pdf) | [malloclab-handout.tar](https://csapp.cs.cmu.edu/3e/malloclab-handout.tar) |
| Proxy Lab | 11 / 12 | [proxylab.pdf](https://csapp.cs.cmu.edu/3e/proxylab.pdf) | [proxylab-handout.tar](https://csapp.cs.cmu.edu/3e/proxylab-handout.tar) |

CMU 的正式评分材料（`/im/labs/*.tar`，含答案与 autolab 配置）需要教师账号，返回 401；笔记只引用公开的
writeup 与自测 handout。

## 目录结构

```
csapp-notes/
├── README.md                 ← 你在读的这份
├── STYLE.md                  ← 12 篇的写作规范（双语结构、事实规则、自查表）
├── GLOSSARY.md               ← 全课程术语表（中英对照 + 一句话辨析）
├── 01-tour.md … 12-concurrent-programming.md
```

约定（与仓库其它专栏一致）：

- 本目录**不进 Jekyll 构建**（`_config.yml` 的 `exclude`），源文件在 GitHub 上直接读；
  站点上的入口是 [`/learning/csapp/`](https://kakeyaconjecture.top/learning/csapp/)。
- 引用教材写 `第 N 章 N.x 节`；引用讲义写讲次与 PDF 文件名；不写页码、不编造时间戳。
- 术语统一按 `GLOSSARY.md`，同名英文词全篇同一译法。

## 相关专栏

- [分配器阅读笔记（glibc × musl × jemalloc）](/learning/malloc/)：第 9 章 9.9 的 `malloc` 在真实实现里怎么变形
- [jyy 操作系统原理 2026](/learning/jyy-os/)：第 8、9 章讲的进程与地址空间，在 OS 课里是主线
- [CMU 15-445 数据库系统](/learning/cmu-15-445/)：第 9 章的存储层次与第 10 章的 I/O，是数据库 buffer pool 的前置
- [Ruby / Rails 线程安全](/learning/ruby-thread-safety/)：第 12 章的同步原语在语言运行时里的样子
