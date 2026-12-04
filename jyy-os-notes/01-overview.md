# 01 · 操作系统概述

**一句话：** 先回答“操作系统到底帮我们做了什么”，再用硬件、软件、操作系统三条线索把它放回历史里。

> 视频：[01 - Agentic AI 时代的操作系统课：绪论](https://www.bilibili.com/video/BV1opAfzpEf9/)
> 讲义：[lect1.md](https://jyywiki.cn/OS/2026/lect1.md)
> 专栏：[jyy 操作系统原理 2026](/learning/jyy-os/)

## TL;DR

- 课程把操作系统看作**硬件和软件的中间层**：对单机（多处理器）作出抽象，支撑应用程序生态平稳运行；这个概念可以推广到分布式系统、存储系统等一切 “Systems”。
- 理解操作系统的办法是理解它的历史，线索有三条：**硬件**、**软件**（本课程视角）、**操作系统**（管理硬件和软件的软件）。
- 1940s 没有操作系统；1950s 出现 “库函数 + 管理程序排队运行的调度代码”；1960s 的 MMU、中断让内存与 CPU 的空分/时分复用成为可能；1970s+ UNIX 奠定了今天 API 与对象的形状。
- 课程砍掉了所有内核内容，只讲操作系统**给应用程序提供的接口**：每节课都带着 “实现一点什么” 的目标。
- 成绩构成：期末 50%、随堂期中 10%、实验 40%（MiniLab only）。AIGC 边界是 “单个 API 用法可以问，整题需求不能交给 AI”。

## 1. 为什么在 AI 时代还要学操作系统

讲义用 “AC (Anno ChatGPT) 05 年” 描述当下：模型的幻觉抑制和指令遵循已经很强，Agent 从 “勉强能用” 走到 “非常能用”，context 从 128K 涨到 1M；LLaMA3 8B 能跑到 15,000 token/s，27B Dense / 35B MoE 的能力已经出众。现象级应用是 Claude Code、Clawdbot 这类能动手的工具。

讲义把问题拆成两个时代：

| 时代 | 计算机能解决的问题 | 人的角色 |
| --- | --- | --- |
| 算法时代 | mathematically **well-formed** 的问题：持久化、约束求解、优化、加密 | 软件工程师把现实问题建模求解，再提供 App / GUI 接口 |
| AI 时代 | 连 **ill-formed** 的问题也能解，还能从中抽出 well-formed 的部分调用工具（Agent） | 提供抽象、约束与工具，让生成能力落地 |

结论不是 “软件已死”，而是**复杂系统的实现仍然需要抽象**。抽象是分解和隔离复杂性的途径，也是这门课真正的 takeaway：抽象层的设计与实现。Claude Code 是一个 CLI “用户”，Skills 是编程语言里的抽象与复用机制；操作系统和它上面的应用生态给 AI 提供了手和脚——显示界面、发送网络、隔离虚拟环境，要求安全、可靠、高效、有保障。

课程对 “最后一门编程课” 的定位很具体：知道程序**能做什么**、**为什么能做**。为什么能创建窗口？为什么 Ctrl-C 有时不能退出程序？Code Agent 里面是什么？怎么把服务器的 CPU 和 GPU 都用满？这些问题都要落到 API 和它背后的实现上。

## 2. 操作系统是什么：一个不需要精确定义的定义

讲义先引 OSTEP 的定义：

> Operating System: A body of software, in fact, that is responsible for _making it easy to run programs_ (even allowing you to seemingly run many at the same time), allowing programs to share memory, enabling programs to interact with devices, and other fun stuff like that.

然后立刻质疑： “Programs” 就完了？我看到的窗口管理器、终端、浏览器、虚拟机、Claude Code 不都是 program 吗？“shared memory, interact with devices” 又具体指什么？

讲义的答案是**不需要一个精准的教科书定义**：

- 操作系统是来帮我们的，不是来折磨我们的；
- **操作系统是帮我们更好地开发程序的**；
- 很多事办起来很复杂，所以才需要操作系统，因此知道 “能做什么” 很有必要。

课程讨论的是**狭义的操作系统**：硬件和软件之间的中间层，对单机（多处理器）作出抽象，支撑应用程序生态。这个抽象层可以往上推广成分布式系统，往下推广成存储系统。

理解它的路径是历史：操作系统如何从无到有变成现在这样。三条线索里，**软件是本课程的视角**——从应用程序看到了什么，反过来推操作系统必须提供什么。

## 3. 三条线索的历史：1940s → 1970s+

**1940s：没有操作系统。** ENIAC 于 1946.2.14 诞生，用真空电子管做逻辑门、水银延迟线做存储器、打孔纸带和指示灯做 I/O。它是 “图灵机” 的数字电路实现：有 PC 的概念，但 next PC 用物理线路 hard-wire，重编程要重新接线。软件是打印平方数、素数表、计算弹道，还在和真正的 “bugs”（一只虫子）战斗。程序直接用指令操作硬件，不需要画蛇添足的程序来管理它。讲义顺带类比：这颇像今天 Agents、MCP、Skills 所处的时代。

**1950s–1960s：算力成为服务。** 硬件换成晶体管、磁芯内存，I/O 设备速度严重低于处理器，**中断机制在 1953 年出现**。软件侧 Fortran（1957）诞生，“一行代码一张卡片”，80 列的规范沿用至今。计算机极贵（$50,000–$1,000,000），通常一个学校只有一台，于是操作系统 = **库函数 + 管理程序排队运行的调度代码**，多用户轮流共享计算机，operator 负责切换程序。CTSS 里已经出现设备、文件、任务这些对象，以及一层 subroutine 抽象：`RDFLXA` 读控制台一行、`WRFLX` 写一行、`GETMEM`/`SETMEM` 取设内存配额、`TSSFIL` 访问系统文件、`USRFIL` 切回用户目录。这些功能今天大多变成编程语言和标准库的一部分。

**1960s–1970s：资源虚拟化。** 集成电路和总线出现，处理器更快，内存更大，**虚拟存储出现——可以同时载入多个程序而不用换卡**，中断/异常机制完善。语言爆炸：COBOL (1960)、APL (1962)、BASIC (1965)、PASCAL (1970)、C (1972)。Altair 8800 (1975) 把个人电脑推上舞台。操作系统的关键动作是内存和磁盘的空分复用（MMU → 进程）加上借助中断的 CPU 时分复用，这几乎就是 “今天的计算机”。

**1970s+：UNIX 奠定 pre-AI 时代的基础。** 1973 年的信号 API、管道（对象）、grep（应用程序），1983 年的 BSD socket，1984 年的 procfs——一路都是 “对象 + API”。之后的谱系是 1BSD (1977)、GNU (1983)、MacOS (1984)、AIX (1986)、Minix (1987)、Windows (1985)、Linux 0.01 (1991)、Windows NT (1993)、Debian (1996)、Windows XP (2002)、Ubuntu (2004)、iOS (2007)、Android (2008)、Windows 10 (2015)。到 2030s+，讲义预测操作系统不再只给 “人” 用：model context 也会和 OS 交互，底层也许不变，但会增加更多抽象层。

## 4. 这门课怎么上

课程按 3 学分建设，剩余课时讲 OS 相关的课外内容；不强制到课，重要信息邮件通知；Office Hour 每周四 16:30–17:30。实验是 MiniLab only，全部是编程实验，注意 AIGC Policy。

讲义给的学习方法很直接：上课是为了理解人类文明的高光时刻——基本动机、基本方法、里程碑、走过的弯路；每节课都让 “能力增长”，并且马上能用新能力做点什么。考试不考犄角旮旯的细节，但 first principles 理解之后细节可以自己补。

AIGC Policy 划得很清楚：

- 日常学习鼓励用 AI：解释概念和 API、给调试方法、生成调试/可视化之类的辅助代码。
- MiniLab 只允许**单个 API 使用**级别的生成。✅ “帮助我调用 `pipe()`，并把读口和写口的文件描述符赋值给 `read_fd` 和 `write_fd`”；❌ “帮我完成实验，测试通过以后直接提交”。

### 关键代码 / 命令

讲义用 1957 年的一张 Fortran 卡片说明 “Content as Code”——代码本身就是可以被人和 AI 直接解释的文本：

```fortran
C---- LARGE LANGUAGE MODEL CAN EXPLAIN EVERYTHING.
100   READ(5,10) I1, I2, I3
10    FORMAT(3I5)
      IF (I1.EQ.0 .AND. I2.EQ.0 .AND. I3.EQ.0) GOTO 200
      ISUM = I1 + I2 + I3
      WRITE(6,20) I1, I2, I3, ISUM
20    FORMAT(7HSUM OF, I5, 2H,, I5, 5H AND, I5, 4H IS, I6)
      GOTO 100
200   STOP
      END
```

同一个 “用代码描述系统” 的思路也用在了课程本身：讲义由代码生成，logisim 用 C 程序输出 `A=0; B=1; ...` 这样的数码管状态，再由另一个程序解析并画出来。这就是 UNIX Philosophy 的三条：Make each program do one thing well；Expect the output of every program to become the input to another；Use text interface。

## 自测

1. 讲义为什么说 “操作系统不需要定义”？
   <details><summary>答案</summary>

   因为精准的教科书定义对开发程序没有帮助。课程关心的是 “操作系统是帮我们更好地开发程序的”：它是对单机硬件的抽象层，提供对象和 API，把复杂的事情变简单。定义会漏掉窗口管理器、浏览器这类 “也是 program” 的东西，也会把 “shared memory, interact with devices” 说得含糊。

   </details>

2. 1950s 的操作系统为什么是 “库函数 + 调度代码”，而不是今天这种内核？
   <details><summary>答案</summary>

   当时的矛盾是机器极贵、写程序和跑程序都费事，一台机器要给多个用户轮流用。硬件上还没有 MMU 和完整的虚拟存储，做不到地址空间隔离；能做的就是提供一批可复用的子程序（I/O、内存配额、文件访问，如 CTSS 的 `RDFLXA`、`GETMEM`、`TSSFIL`），再加一段负责排队和切换用户的调度代码。抽象层的形态由硬件能力决定。

   </details>

3. 1960s–1970s 的哪两项硬件能力，让 “同时载入多个程序” 成为可能？
   <details><summary>答案</summary>

   虚拟存储（MMU）带来内存的空分复用，中断带来 CPU 的时分复用。讲义的说法是：内存和磁盘的空分复用非常 “自然”（MMU → 进程），借助中断实现 CPU 时分复用。

   </details>

4. 按讲义的 AIGC Policy，下面哪条请求合规？A. “帮我实现这个 lab 的全部功能并提交” B. “帮我用 `pipe()` 创建管道，把读端写到 `read_fd`” C. “解释 `fork()` 的返回值”
   <details><summary>答案</summary>

   B 和 C 合规，A 不合规。日常学习鼓励用 AI 解释概念/API；MiniLab 只允许单个 API 使用级别的生成，禁止把自然语言需求整体翻译成代码。

   </details>

## 与实验 / 前后讲的关系

- 本讲是整门课的地图：后面每一讲都对应 “对象 + API” 里的一块，02 讲应用视角（程序 = 状态机），03 讲硬件视角（操作系统 = 一个普通二进制程序），05 讲进入虚拟化的第一个对象——进程。
- 与 lab 的关系是间接的：01 只定下 MiniLab 的规则和 “每节课实现一点什么” 的节奏，M1 从 05 讲开始直接相关。
- 讲义推荐阅读 OSTEP 前言、第 1 章 Dialogue、第 2 章 Introduction；延伸可看 Harley Hahn's Guide to Unix and Linux。