---
title: 编译器 · Cornell CS 6120
icon: fas fa-code
blurb: Cornell CS 6120（Adrian Sampson）自学版的 14 讲：IR、局部与全局优化、数据流、SSA、LLVM pass、循环、别名、GC、JIT。每讲配一个 Bril 上的实现任务——用来补上"ERB 编译器""ISeq""YJIT"这些文章缺的那套优化词汇。
order: 33
group: courses
---

{% assign d = site.data.compilers %}
{% assign lessons = d.lessons %}
{% assign done = lessons | where: "status", "done" %}

本仓库有一批"编译过但没学过编译器"的文章：Herb 把 ERB 编成 Ruby、ReactionView 换引擎、
CRuby 的 lex → parse → iseq、以及散落在 Ruby 4.0 与 YJIT 里的 JIT 讨论。它们都在做编译器的事，
但描述停留在"它把模板拼成了方法"。CS 6120 给的是另一套语言：基本块、支配边界、不动点、
数据流方程、SSA、别名、去优化。有了这套语言，同样这些代码能写成"它把哪条优化做在了哪一层"。

进度：**{{ done.size }}/{{ lessons.size }}** 讲（登记在
[`_data/compilers.yml`](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/_data/compilers.yml)）。

> 为什么选这门课、哪些经典被淘汰：[四门公开课，补上仓库里缺的四层](/posts/four-courses-roadmap/)。

## 课程事实

| 项 | 值 |
| --- | --- |
| 课程 | [{{ d.course.title }}]({{ d.course.site }})，{{ d.course.instructor }}，{{ d.course.term }} |
| 形式 | 每讲一组视频 + 讲义正文 + 一个自选实现任务；[Bril]({{ d.course.ir }}) 是为这门课造的教学 IR |
| 前置 | {{ d.course.prereq }} |
| 考核 | {{ d.course.grading }} |
| 和传统编译课的区别 | 不写完整前端（词法/语法留给别的课），全部时间花在中端与后端：优化、SSA、JIT |

## 三个模型

1. **编译器的一切工作都在"不改变语义"这个约束下做。** 局部值编号、常量折叠、LICM 都是重写，
   能不能重写的判定来自数据流方程。CS 6120 让你先在 Bril 上手动写一条优化，再去看 SSA 为什么
   让同样的分析变便宜——顺序反过来就会变成背名词。
2. **SSA 不是表示法偏好，是数据结构的重排。** 把"每个变量只赋值一次 + phi 节点"之后，
   到达定值分析退化成查边，优化器的复杂度掉一个量级。这是 CRuby 的 iseq 与 YJIT 的 CFG 之间
   最值得对照的一层。
3. **JIT 的本质是投机 + 去优化。** 类型特化、内联缓存、追踪编译都在赌"这次运行的形状跟上次一样"；
   赌错的代价是回退到解释执行。Ruby 的 method cache 就是最便宜的版本（一次哈希查找换一次方法分派）。

## 14 讲

| # | 讲次 | 主线 | 实现任务 | 工时 | 状态 |
| --- | --- | --- | --- | --- | --- |
{% for l in lessons %}| {{ l.num }} | [{{ l.title }}]({{ l.url }}) | {{ l.focus }} | {{ l.task }} | {{ l.hours }} | {% if l.status == "done" %}[笔记]({{ l.post }}){% elsif l.status == "skip" %}跳过{% else %}待整理{% endif %} |
{% endfor %}

## 三条路线

- **只补词汇表（约 15 小时）**：2 → 3 → 4 → 6。四讲之后你应该能读懂任何一篇讲"某某优化"的文章，
  并且知道它的正确性论证该长什么样。
- **真的写一个优化器（约 40 小时）**：2 → 3 → 4 → 5 → 6 → 8，全部在 Bril 上做，
  用 `brili` 的解释器结果做差分测试（同一程序，优化前后输出必须一致）。
- **接到 Ruby 上（约 25 小时）**：11 → 12 → 14，配本仓库的 [CRuby GC](/learning/ruby-gc/) 与
  [CRuby 源码](/learning/cruby/) 一起读：GC 的统一理论对上 `gc.c` 的分代实现，
  动态编译对上 YJIT 的 basic block 版本。

## 和仓库已有文章的接口

| 已有内容 | 接上 CS 6120 之后能补什么 |
| --- | --- |
| [Herb 0.11.3：ERB 有了 HTML 结构](/posts/herb-rails-8-2-erb-compiler/) | 那篇讲的是"按 HTML 上下文选转义函数"；这里能给出"它其实是一个一次性 lowering，没有任何优化"的判断 |
| [ReactionView：换掉 ERB 引擎](/posts/reactionview-erb-engine/) | 模板编译器的接口契约与 codegen 策略，用 IR 的语言重述 |
| [CRuby：lex → parse → iseq](/learning/cruby/) | iseq 是 CRuby 的"IR"；对照 Bril 看它缺哪些分析、为什么 YJIT 要在它之上再建 CFG |
| [CRuby GC 源码研究](/learning/ruby-gc/) | 第 11 讲的追踪 vs 引用计数统一理论，对上 CRuby 的 marking + 写屏障 |
| [Ruby 4.0 与 JIT 讨论](/posts/rubyconf-2026-ruby-runtime/) | 第 12 讲的类型特化与去优化，是理解 YJIT 取舍的坐标系 |
| [CS:APP 第 7 章 · 链接](/learning/csapp/) | 编译的最后一公里：重定位与符号解析 |

## 待整理队列

{% assign todo = lessons | where: "status", "todo" %}
还有 **{{ todo.size }}** 讲没写成文章，排在最前面的四讲：

<ul>
{% for s in todo limit: 4 %}<li><a href="{{ s.url }}">第 {{ s.num }} 讲 · {{ s.title }}</a> <span class="text-muted">· {{ s.task }}</span></li>
{% endfor %}</ul>

## 结论速记

- 优化的正确性永远先于收益：先证明等价，再测量快了多少
- 数据流分析 = 一个格（lattice）+ 一个合并函数 + 一个不动点迭代，三件套套在任何分析上都成立
- SSA 让"跨基本块的定义"变便宜，代价是 phi 节点与去构造（destruction）时的复制插入
- 别名分析的精度直接决定能开多少优化；保守是安全，也是性能上限
- JIT 的收益来自"绝大多数执行是重复的"，所以它必须先有 profile，再有投机

## 后续可扩展

把 Bril 上的 pass 移植成 LLVM pass（第 7 讲）、给一份真实 ERB 模板写一个最小优化
（常量折叠 + 转义函数内联）、以及 YJIT 的 basic block 版本与 Sea of Nodes 的对照笔记。