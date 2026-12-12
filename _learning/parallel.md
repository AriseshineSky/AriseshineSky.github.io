---
title: 并行计算 · Stanford CS149
icon: fas fa-microchip
blurb: Stanford CS149（Fall 2025，Kayvon Fatahalian / Kunle Olukotun）的 18 讲课程地图：多核、SIMD、工作窃取、GPU/CUDA、数据并行、缓存一致性、内存序、无锁与事务内存。补的是"并发正确"之外的另一半——并发到底快多少，以及为什么快不起来。
order: 34
group: courses
---

{% assign d = site.data.parallel %}
{% assign lessons = d.lectures %}
{% assign was = d.assignments %}
{% assign done = lessons | where: "status", "done" %}

[Ruby 线程安全](/learning/ruby-thread-safety/) 那一栏解决的是"不崩"，不是"更快"：GVL、锁、可见性
都在保证正确性。CS149 换一个问法——**在这台机器上，这段代码为什么只快了 2.3 倍？** 答案是缓存行、
SIMD 宽度、工作窃取的开销、内存序的代价。这些是能算出来的，不是调出来的。

进度：**{{ done.size }}/{{ lessons.size }}** 讲（登记在
[`_data/parallel.yml`](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/_data/parallel.yml)）。

> 为什么选这门课、哪些经典被淘汰：[四门公开课，补上仓库里缺的四层](/posts/four-courses-roadmap/)。

## 课程事实

| 项 | 值 |
| --- | --- |
| 课程 | [{{ d.course.title }}]({{ d.course.site }})，{{ d.course.instructor }}，{{ d.course.term }} |
| 录像 | [{{ d.course.playlist_note }}]({{ d.course.playlist }}) |
| 作业 | 4 份 written assignment（PDF 公开）；编程作业需登录，用讲义例子自建实验 |
| 教材 | {{ d.course.textbook }} |
| 前置 | {{ d.course.prereq }} |
| 考核 | {{ d.course.grading }} |

## 三个模型

1. **性能 = 搬了多少数据 × 搬一次多贵。** 算力早已过剩，瓶颈在层次结构：寄存器 → L1 → L2 →
   L3 → DRAM → 网络。SIMD 与 GPU 都不是"更多核"，是"让每次搬数据都装满"。
2. **并行的收益被三件事吃掉：负载不均、通信、同步。** 工作窃取解决第一个、局部性解决第二个、
   无锁与事务内存解决第三个。每一讲都在量化其中一项的代价。
3. **正确性的边界由硬件内存模型划定。** 缓存一致性保证"同一地址的写最终被所有人看到"，
   内存序保证"不同地址的读写顺序"。`memory_order_relaxed` 不是"更快的关键字"，
   是"我保证不需要顺序"的承诺——写错就是只在 ARM 上复现的 bug。

## 18 讲

{% for l in lessons %}{{ l.num }}. [{{ l.title }}]({{ l.url }}) — {{ l.focus }}
{% endfor %}

## 4 份 written assignment

| # | 作业 | 覆盖 | 状态 |
| --- | --- | --- | --- |
{% for a in was %}| {{ a.num }} | [{{ a.title }}]({{ a.url }}) | {{ a.focus }} | {% if a.status == "done" %}[笔记]({{ a.post }}){% else %}待整理{% endif %} |
{% endfor %}

书面作业值得真的算一遍：它们把"内存带宽 100 GB/s、一个 float 4 字节、所以每秒最多过 250 亿个
浮点数"这类估算练成条件反射。编程作业在课程站上要登录，用讲义里的 ISPC / Cilk / CUDA 片段
自建实验同样够用——本仓库已有可复用的测量环境（[malloc](/learning/malloc/)、
[coroutine](/learning/coroutine/)）。

## 三条路线

- **服务端性能（约 12 小时）**：1 → 2 → 3 → 5 → 6 → 14 → 15 → 16。读完能解释伪共享、为什么
  `pthread_mutex` 在高争用下退化成排队、以及为什么"每核一个计数器最后合并"是最常见的写法。
- **GPU 与 AI 系统（约 15 小时）**：7 → 8 → 9 → 10 → 12 → 13。和 [AI 栏目](/learning/ai/) 的
  CS336 并行那几讲互补：CS336 讲怎么把模型切开，CS149 讲切开之后硬件怎么执行。
- **完整通读**：1 → 18 顺序，配 4 份 written assignment；14–17 是全课最硬的部分，
  建议先补 CS:APP 第 6 章（存储层次）再进。

## 和仓库已有文章的接口

| 已有内容 | 接上 CS149 之后能补什么 |
| --- | --- |
| [Ruby / Rails 线程安全](/learning/ruby-thread-safety/) | 语言层的可见性规则之下是内存模型；第 15 讲给出它对应的硬件契约 |
| [协程统一模型](/learning/coroutine/) | M:N 调度就是用户态的工作窃取；第 5 讲是它的理论版本 |
| [jyy OS 并发四件套](/learning/jyy-os/) | `cmpxchg`、futex、条件变量在 CS149 里被换成"每次同步多少钱" |
| [分配器阅读笔记](/learning/malloc/) | 分配器的性能瓶颈是缓存局部性与争用，第 14 讲给出量化框架 |
| [CS:APP 第 5、6 章](/learning/csapp/) | CPE、关键路径、缓存分块，是 CS149 前六讲的数学前置 |
| [CS336 · 并行与 kernel](/learning/ai/) | 训练侧的张量并行 vs 执行侧的 SIMD/warp，视角互补 |

## 待整理队列

{% assign todo = lessons | where: "status", "todo" %}
还有 **{{ todo.size }}** 讲没写成文章，排在最前面的四讲：

<ul>
{% for s in todo limit: 4 %}<li><a href="{{ s.url }}">第 {{ s.num }} 讲 · {{ s.title }}</a> <span class="text-muted">· {{ s.focus }}</span></li>
{% endfor %}</ul>

## 结论速记

- 加一个核不会让程序快一倍，除非它同时在算、同时在等、且不抢同一条内存通道
- 伪共享的代价是缓存行来回失效，不是"访问慢"；填充（padding）是最便宜的修法
- 工作窃取的价值在于"不需要事先知道任务多大"，代价是任务队列的原子操作
- SIMD 与 GPU 的共同前提是数据连续；`Array of Structs` 换成 `Struct of Arrays` 往往比换算法有效
- relaxed 原子操作只保证不撕裂，不保证顺序；需要顺序就付 `acquire/release` 的价

## 后续可扩展

在本机做一次伪共享与工作窃取的实测（C + `perf stat`）、把 CS149 的 CUDA 例子跑在
可用的 GPU 上并对照 CS336 的 Triton kernel、以及一篇"Ruby 的 GVL 到底省掉了哪些同步"的分析。