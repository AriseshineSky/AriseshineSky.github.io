# 04 · Scaling Law 和 Agentic AI (Hacking Day)

**一句话：** 用 “大、语言、模型” 三个词解释 LLM 的能力来源，再把 Agent 拆成记忆、计划、工具调用，最后把这些结论用在写一个最小操作系统上。

> 视频：[04 (Aside) - LLM, Agents 和 Scaling Law](https://www.bilibili.com/video/BV1gEcmzzE4P/)
> 讲义：[lect4.md](https://jyywiki.cn/OS/2026/lect4.md)
> 专栏：[jyy 操作系统原理 2026](/learning/jyy-os/)

## TL;DR

- 这一讲是 Hacking Day：课程向 3 学时调整后，约 1/4 内容是补充选讲，讲授扩展知识，**不作为考试内容**。
- “大” 是应对宏观复杂性的必要条件，“语言” 是人类之间对齐的物理世界模型，“模型” 是我们唯一需要的东西；三者合起来解释了为什么 next-token prediction 能做事。
- LLM 的进化是三件外设：眼睛（ViT）、草稿纸（chain-of-thought）、计算器（ReAct / Toolformer），后者就是 “AI 的手和脚”。
- Agentic Loop = 记忆（完整工作区 + Git）+ 计划（分解任务）+ 逐个执行并检查（复用 tools / sub-agents / skills）。
- The Bitter Lesson 的结论是只内置 meta-methods，让通用方法自己去捕获任意复杂性；“量变引起质变” 的前提是找到**能走量**的途径，而不是在低水平里重复。
- Hacking Day 的实验是：不依赖任何外部库，在 Coding Agent 协助下写一个最小操作系统，用 `CLAUDE.md` 描述架构和流程。

## 1. 大、语言、模型

讲义先回到 2023.2.16——ChatGPT 发布两个月 17 天。当时问它 “编译器会对这段代码做出怎样的优化”，GPT-3.5 给出了完美回答，而大家还在微调 BERT：

```c
int return_1() {
  int x;
  for (int i = 0; i < 100; i++) {
    // Compiler will assign [%0] an assembly operand
    asm("movl $1, %0" : "=g"(x));
    // "x = 1;"
  }
  return x;
}
```

这段代码的意义是：循环里每次都把 `x` 设成 1，所以循环整个是死代码，`return 1` 就够了。编译器能这样做，靠的是 “等价” 的定义（相同输入下相同的可观察行为）。

讲义把 “大语言模型” 拆成三个字：

- **大**：薛定谔在《生命是什么》里的灵魂拷问是 “原子为什么这么小，我们为什么这么大”。原子本身带不了太多信息，**“大” 是应对宏观复杂性的必要条件**。
- **语言**：人类沉淀千年的世界模型，一个在人类之间对齐的 “物理世界模型”——你无法和外星人对齐，但可以和人用语言对齐。
- **模型**：有了前两个，就只需要一个模型。

**能力是怎么长出来的。** 讲义列了三步，每一步都是给模型加一个外设：

| 能力 | 技术 | 作用 |
| --- | --- | --- |
| 眼睛 | ViT | 一切 “感官” 都可以对齐到语言系统上 |
| 草稿纸 | Chain-of-thought | GPT-4 时代的宝藏 prompt “think step by step”，有时还要人帮它想一个 plan |
| 计算器 | ReAct、Toolformer | 知道 `123 * 456` 算不对，就输出 “结果是 `<| python3 -c "123 * 456" |>`” |

第三步就是 “AI 的手和脚”。有了眼睛、草稿纸、计算器，讲义的说法是：LLM 根本就是一个活生生的人——能犯错、能尝试，但最终能把事情做对。ChatGPT 之前大家用 `thefuck` 修正上一条命令，现在这类事可以直接交给模型。

## 2. Agentic Loop

Agent 不是一次问答，而是一个循环。讲义把它拆成四个动作：

1. **记忆**：完整的工作区，Context + Git repository。讲义有个比喻——有时候觉得 LLM 像是在《Deathloop》的死亡循环里。
2. **计划**：想出一个计划，分解任务。
3. **执行**：逐个执行，调用工具，检查结果。
4. **复用**：tools、sub-agents、skills。

这解释了一个常被忽略的点：Agent 的上下文不是 “聊天记录”，而是文件系统和版本库。它能对**整个项目**开刀，按需调取其中一部分，还能修改；限制 Agent 能力的是想象力，不是模型大小。

讲义还给了提示词的方法论。大模型是 Transformer，“Attention is all you need”，所以 prompt engineering 实际上是 **attention engineering**；没有合适的提示词，LLM 会倾向于 “车轱辘话”（一部分原因是 instruct fine-tuning / RLHF）。有效的手段是帮它分解问题：曾经的 “Think step by step”，以及 o1 / deepseek-r1 这类把推理做进模型的做法。Agent 的价值在于实现了分解和复用，而不是把所有推理塞进一个 context。

**复杂性分解在软件工程里的对应物**是抽象：

- 软件生态 — 系统调用 — 操作系统实现；
- 操作系统/软件生态 — 指令集 — 硬件实现；
- 一个软件内部也可以有函数调用（封装）：自由组合、无限复用，如 `register_user(name=..., gender=...)`；
- 但接口一旦改变，就涉及软件的多处修改。LLM 可以维护，但容易造成失控；
- 更稳的做法是实现 sub-systems 和 protocols（类似 syscall / ISA），例如 Vibe-learning 和基于文件系统的 protocols。

## 3. 量变和质变：The Bitter Lesson 与 Scaling Law

讲义引了 Richard Sutton（2024 图灵奖得主）的 The Bitter Lesson：

> The actual contents of minds are tremendously, irredeemably complex; we should stop trying to find simple ways to think about the contents of minds, such as simple ways to think about space, objects, multiple agents, or symmetries. All these are part of the arbitrary, intrinsically-complex, outside world. They are not what should be built in, as their complexity is endless; instead we should build in only the meta-methods that can find and capture this arbitrary complexity.

翻成课程语言：不要试图把世界的复杂性手工编码进系统，只内置**能发现并捕获复杂性的元方法**，剩下交给算力和数据。

讲义给了三个 “量变引起质变” 的故事：

- 1980s，网页增长速度慢于存储系统增长速度，于是有朝一日可以存下整个互联网——所以有了 Google；
- 龙芯 GS132 的 “烂代码”，它竟然能跑，后来越来越快，关键是从零开始做；
- 2016 年 AlphaGo 的 “Scaling Law”，讲义是在美国熬夜看直播。

**为什么 OpenAI 敢训练更大的模型？** 因为这是实验科学：Kaplan 的 Scaling Law 论文和 Chinchilla 论文给出了可外推的经验规律，尽管我们甚至不知道 optimal 在哪里，人类就造出智能机器了。讲义说这和生物进化很像——人类也是 highly suboptimal 的。

讲义改写 Jim Gray 2006 年的话：

> Heuristics is dead, Policy is Heuristics, LLM is Policy, Mechanism is King.
>
> 原文：“Tape is Dead, Disk is Tape, Flash is Disk, RAM Locality is King.”

对 “量变引起质变” 的正确理解是：不要沉溺在低水平陷阱里、认为 “做什么都是有意义的”，而要找到**能走量**的途径（Agentic AI、OpenClaw、Agent Skills）。在 Code is cheap 的时代，以往不具备 scalability 的高级智能现在 scale 了，可以血洗一切——讲义举的例子是让模型审一篇学位论文：先判断逻辑错误是否致命，再尝试复现实验结果，严重不吻合就指出可能存在造假。

## 4. Hacking Day：Vibe Code 一个 OS Kernel

这一讲的动手部分是把整个 kernel 交给 AI：

- 全部交给 AI，测试模型能力；
- 已经准备好 `os-minimal` 框架；
- GPT-5.4 生成了一个 `CLAUDE.md`；
- 讲义明确说 “我没有事先准备，随时可能翻车”。

实验目标：不依赖任何外部库函数和代码，在 Coding Agent 协助下实现一个最小的操作系统。做法是在 `CLAUDE.md`（或 `AGENTS.md`）里描述设计思路、架构、流程——对实际项目来说这些文档需要分解——并设计有用的 skills / sub-agents，体验 “一个人就是产品经理”。

### 关键代码 / 命令

Hacking Day 的起点不是代码而是文档。一个能用的 `CLAUDE.md` 至少要写清四件事：

```text
os-minimal

目标: 在 RISC-V (rv32ima) 上启动，加载用户程序，处理 syscall。
架构:
  - boot: 设置栈、清零 bss、跳到 kmain
  - trap: 保存 32 个通用寄存器，按 scause 分派
  - syscall: 目前实现 SYS_write / SYS_exit
约束:
  - 不链接 libc，只允许 freestanding 头文件
  - 所有输出走 SBI console putchar
验证: make run 后应打印 "Hello from kernel"，然后 halt。
```

讲义对 “编译器会怎么优化 `return_1`” 的答案是这段代码的另一个用法：让 Agent 解释优化行为，是检验它是否真懂语义的快速测试。

## 自测

1. 讲义为什么说 prompt engineering 实际上是 attention engineering？
   <details><summary>答案</summary>

   因为大模型是 Transformer，输出由 attention 决定：提示词改变的是模型把注意力分配到哪些 token 上。所谓 “有效提示” 是让关键信息获得足够的注意力权重，而不是靠礼貌用语。这也是早期 GPT 需要很长提示词的原因。

   </details>

2. The Bitter Lesson 主张 “只内置 meta-methods”，这对应操作系统课里的哪个概念？
   <details><summary>答案</summary>

   对应抽象层：系统只提供少量通用机制（进程、地址空间、文件描述符、系统调用），不把具体应用的逻辑写进内核。上层应用生态的复杂性由这些机制组合出来。讲义把它和 “软件生态—系统调用—操作系统实现”“操作系统—指令集—硬件实现” 这两级抽象并列。

   </details>

3. Agent 的 “记忆” 为什么是工作区 + Git，而不是聊天记录？
   <details><summary>答案</summary>

   因为 Agent 要处理的是整个项目的状态：文件内容、目录结构、历史修改。Context 会满、会被截断，Git 提供了可回滚的持久状态，也让 “检查结果” 有依据。聊天记录只是控制流，工作区才是数据。

   </details>

4. 讲义说 “要找到能走量的途径”，反面的做法是什么？
   <details><summary>答案</summary>

   沉溺在低水平陷阱里，认为 “做什么都是有意义的”——例如手工堆砌大量不能复用的规则、把复杂性硬编码进系统。正面做法是使用可 scale 的方法：Agentic AI、Agent Skills、让通用方法自己去捕获复杂性。

   </details>

5. Hacking Day 的 kernel 实验为什么先写 `CLAUDE.md` 再写代码？
   <details><summary>答案</summary>

   因为 Agent 需要一份可执行的架构说明：目标、模块划分、约束（不链接 libc）、验证方式。这份文档就是人和 Agent 之间的接口；文档写不清，Agent 会在细节上自由发挥，最后无法验证。讲义同时提醒，真实项目里的这类文档需要进一步分解。

   </details>

## 与实验 / 前后讲的关系

- 这一讲是 (Aside) / Hacking Day，按讲义说明属于补充选讲，不作为考试内容；它不替代 02、03 讲的状态机模型，而是给出 “怎么用 Agent 实现系统” 的方法。
- 与 05 讲直接衔接：05 开始进入虚拟化正片，第一个对象是进程；本讲末尾的 `os-minimal` 正是 “用 Agent 造一个能跑进程的管理者” 的练习。
- 与 lab 的关系是方法论层面：后续 M1–M9 都鼓励用 Agent 读代码、写调试工具，但 MiniLab 的 AIGC 边界仍按 01 讲的规定执行。
- 讲义提到 os-minimal 的 `CLAUDE.md` 由 GPT-5.4 生成，可作为 “文档即接口” 的样例。