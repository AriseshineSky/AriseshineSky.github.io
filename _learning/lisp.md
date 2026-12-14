---
title: Lisp 与 Scheme
icon: fas fa-code-branch
order: 35
group: courses
blurb: 读 Lisp 家族的两门课：SICP 的五章（过程抽象、数据抽象、状态、元循环求值器、寄存器机器）与 Berkeley CS 61A 的 Scheme 部分（含"用 Python 写一个 Scheme 解释器"项目）。重点是环境模型、求值器与尾调用，不是括号。
---

{% assign d = site.data.lisp %}
{% assign courses = d.courses %}
{% assign lessons = d.lessons %}
{% assign sicp = lessons | where: "course", "sicp" %}
{% assign cs61a = lessons | where: "course", "cs61a" %}
{% assign done = lessons | where: "status", "done" %}
{% assign todo = lessons | where: "status", "todo" %}

这个仓库里已经有一批"解释器"文章：CRuby 的 Prism → ISeq → YARV、`vm_exec_core` 的计算 goto
分发、`cont.c` 里的 continuation 与 Fiber、以及 CS 6120 那套 IR/SSA 词汇。它们回答的是"真实
实现怎么做"，缺的是另一头——**语言的定义本身可以短到什么程度**。

SICP 第 4 章给的就是那个下限：一个 Scheme 写的 Scheme 求值器，`read` / `eval` / `apply` 三个
过程，两百行左右，跑起来就是一门语言。CS 61A 把它变成作业：用 Python 写一个 Scheme 解释器。
把这两门课和 CRuby 的实现对照着读，"求值器"这个词就从抽象名词变成两套具体取舍。

进度：**{{ done.size }}/{{ lessons.size }}** 个单元已写成文章（登记在
[`_data/lisp.yml`](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/_data/lisp.yml)）。

## 课程事实

{% for c in courses %}
### {{ c.title_zh }}

| 项 | 值 |
| --- | --- |
| 原名 | {{ c.title }} |
| 作者 / 课程组 | {{ c.instructor }} |
| 年份 | {{ c.year }} |
| 正文 | [{{ c.site_label | default: c.site }}]({{ c.site }}) |
| 录像 / 存档 | [{{ c.video_label | default: c.video }}]({{ c.video }}) |
| 形式 | {{ c.logistics }} |
| 前置 | {{ c.prereq }} |

{% endfor %}

两门课的分工要说清：**SICP 是教材，61A 是作业**。SICP 的五章里有三章（1、2、4）是纯粹的
程序设计思想，机制细节集中在第 5 章；61A 的 Scheme 部分只有几周，但它是唯一一门要求你**真的
写出一个解释器**的公开课，而且要求用 Python 写——这反而好，因为你不会把"Scheme 的语法"和
"求值器的结构"混在一起。

## 三个模型

读 SICP 最容易读成"用 Lisp 实现一堆数学例子"，实际上它只在立三个模型：

**（1）替代模型不够用，环境模型才是真的。** 第 1 章先用"把参数代进函数体"讲清楚递归与高阶
函数，第 3 章一开始就把它推翻：一旦有赋值，同名变量的值依赖**时间**，替代模型失效，必须换成
"过程 = 代码 + 指向环境的指针"。这就是闭包。CRuby 里对应的是 `rb_env_t` 与 block 捕获的
`lep`（局部变量指针）；Ruby 的 `Binding` 只是把这块环境暴露出了一个对象壳。

**（2）元循环求值器是语言的"自画像"。** 第 4 章的求值器不解释字节码，它直接在自己的数据结构
上做三件事：读（S 表达式 → 数据）、求值（数据 + 环境 → 值）、应用（过程 + 参数 → 值）。特殊
形式不靠语法分析器，靠**对列表的 car 做分派**——`if`、`lambda`、`define` 各是一个分支。对照
YARV：`iseq` 把同样的分派在编译期做完了，运行时只剩 `vm_exec_core` 的 goto 表。两条路线的
分界点就是"分派发生在读的时候还是跑的时候"。

**（3）控制流不是语法糖。** 第 5 章把求值器改写成寄存器机器，显式维护"下一步执行哪条指令"的
栈——这是把递归的 C 实现改成一台有 `push`/`goto` 的机器，也就是 CRuby 的 `vm_stack` +
`cfp` 做的事。尾调用之所以重要，正是因为这种显式控制下"调用"可以不增长控制栈；而 `call/cc`
把"当前控制栈"整个变成一等对象——它和 Fiber 的区别是**一次性 vs 可重入**（见
[Ruby Fiber 的 C 层解剖](/posts/ruby-fiber-c-internals/)第七节对 `cont_capture` 的分析）。

## 五章主线

| 章 | 标题 | 主线 | 动手 | 工时 | 状态 |
| --- | --- | --- | --- | --- | --- |
{% for l in sicp %}| {{ l.num }} | [{{ l.title }}]({{ l.url }})（{{ l.zh }}） | {{ l.focus }} | {{ l.task }} | {{ l.hours }} | {% if l.status == "done" %}[笔记]({{ l.post }}){% elsif l.status == "skip" %}跳过{% else %}待整理{% endif %} |
{% endfor %}

## 61A 的 Scheme 部分

61A 的主线是 Python，Scheme 只占后半段；它值钱的地方是最后那个项目——**用 Python 写一个
Scheme 解释器**。规格要过 CalNet 登录才能看，所以这里只登记到课程站与存档目录，不深链作业页。

| # | 单元 | 主线 | 动手 | 工时 | 状态 |
| --- | --- | --- | --- | --- | --- |
{% for l in cs61a %}| {{ l.num }} | [{{ l.title }}]({{ l.url }})（{{ l.zh }}） | {{ l.focus }} | {{ l.task }} | {{ l.hours }} | {% if l.status == "done" %}[笔记]({{ l.post }}){% elsif l.status == "skip" %}跳过{% else %}待整理{% endif %} |
{% endfor %}

## 怎么读

- **只想要"求值器是怎么写出来的"（约 20 小时）**：SICP 第 1 章 → 第 4 章的 4.1（元循环求值器）
  → 61A 的第 3、4 单元。这条线读完，自己写一个玩具解释器没有问题。
- **想把 CRuby 读得更透（约 35 小时）**：上面那条 + SICP 第 3 章（状态与并发）+ 第 5 章
  （寄存器机器），每章配一篇本仓库的文章做对照（见下一节）。
- **想补语言理论（约 30 小时）**：SICP 第 2 章（数据抽象与通用型操作）打底，再上 PLAI/EOPL。
  这条路不是 SICP 的主线，但它是把"数据导向编程"接到类型系统上的最短路径。

方言上有个坑：SICP 的代码用了 MIT Scheme 的扩展（`set-car!`、`the-environment` 之类），
在 R7RS 实现上要小改。想少折腾，可以装 Racket 并用它的 `#lang sicp` 语言包，或者直接用
[SICP JS](https://sourceacademy.org/sicpjs/)——书有官方 JS 改编版，浏览器里就能跑。

## 和仓库已有文章的接口

| 已有内容 | 接上 SICP / 61A 之后能补什么 |
| --- | --- |
| [CRuby 是怎么跑起来的](/posts/cruby-runtime-pipeline/) | 第 4 章的 `read/eval/apply` 对上 Prism → ISeq → YARV：同一件事的"解释执行"与"编译成指令"两端 |
| [Ruby Fiber 的 C 层解剖](/posts/ruby-fiber-c-internals/) | 第 5 章的显式控制求值器、`call/cc` 与 `Continuation` 的拷贝栈语义，对上 `cont.c` 的换栈实现 |
| [协程的统一模型](/posts/coroutine-unified-model/) | 把 `call/cc`（可重入）放进"有栈 / 无栈、对称 / 非对称"那张表里定位 |
| [编译器 · Cornell CS 6120](/learning/compilers/) | 61A 的解释器项目之后，接 IR、SSA、优化：从"能跑"到"跑得快" |
| [CRuby 源码笔记](/learning/cruby/) | 环境模型对 `rb_env_t` / `lep`；寄存器机器对 `vm_stack` + `cfp` |
| [数据结构与算法 · C 实现](/learning/dsa/) | `cons` 与链表是同一件事；SICP 第 2 章的抽象屏障对应"接口与实现分离" |

## 待整理队列

还有 **{{ todo.size }}** 个单元没写成文章，按建议顺序排在最前面的四个：

<ul>
{% for s in todo limit: 4 %}<li>{% if s.course == "sicp" %}SICP 第 {{ s.num }} 章{% else %}61A 单元 {{ s.num }}{% endif %} · {{ s.title }} <span class="text-muted">· {{ s.focus }}</span></li>
{% endfor %}</ul>

## 结论速记

- **Lisp 的实质是环境模型 + 同像性（homoiconicity），不是括号。** 括号只是把语法树直接写成
  数据；宏之所以可能，是因为"代码就是数据"这件事在运行时也成立。
- **求值器不是高级话题，它是语言的定义方式。** 两百行的元循环求值器已经能解释一门完整的
  子集语言；剩下的工作是把"慢的解释器"换成"快的指令"。
- **尾调用是控制流问题，不是语法糖。** 它要求求值器在应用过程时**复用**当前控制帧；有 VM 栈
  的实现（CRuby）在 `throw`/`catch` 那一层做，寄存器机器版本在 `goto` 那一层做。
- **`call/cc` 与 Fiber 不是同一件事。** 前者把控制栈变成一等对象、可反复重入；后者是一次性的
  协程，切换时只带走自己的栈（CRuby 的 `Continuation` 走的是拷贝栈那条老路）。
- **Lisp 的实现史就是现代 VM 的史前史。** 交互式 REPL、GC、动态类型、JIT 的很多词汇都在
  这里先出现，读它等于读一遍"语言运行时为什么长成今天这样"。

## 候选材料（还没登记进 `lisp.yml`）

- **PLAI / EOPL**：解释器 + 类型系统，接 SICP 第 4、5 章之后最自然的下一步。
- **The Little Schemer / The Seasoned Schemer**：练习册式，适合当 SICP 第 1–3 章的配套题。
- **Common Lisp / Emacs Lisp**：工程向（CLOS、宏系统、advice 机制），与 SICP 的 Scheme 方言
  差别很大，代码不能混着抄。
- **SICP JS**：官方改编版，想看"同一本书在 JavaScript 里长什么样"时用。

## 事实核对

课程事实于 **2026-12-14** 逐条 HTTP 200 验证：MIT 官方全文（按章分文件）、OCW 6.001 Spring
2005、`cs61a.org`、`inst.eecs.berkeley.edu/~cs61a/fa25/`。61A 的作业与项目页在存档站上需要
CalNet 登录（302 重定向），本文不深链到那些页面；章标题以 MIT 官方全文的目录为准。
