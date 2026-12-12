---
title: "四门公开课，补上仓库里缺的四层"
date: 2026-12-11 10:30:00 +0800
categories: [engineering, process]
tags: [learning, courses, curriculum, cs144, mit-65840, cs6120, cs149, csapp, cmu-15-445]
description: >-
  盘了一遍仓库已有的课程笔记（CS:APP、15-445、CS169、jyy OS、DSA、三门 Stanford AI 课），
  找出真正没有覆盖的四层：网络、分布式、编译器、并行性能。给出判定"一门公开课还值不值得跟"的
  三条标准、四门课的取舍与顺序、以及哪些经典已经过时到可以放弃。
---

> 对应专栏：[计算机网络 · CS144](/learning/networking/) ·
> [分布式系统 · 6.5840](/learning/distributed/) ·
> [编译器 · CS6120](/learning/compilers/) ·
> [并行计算 · CS149](/learning/parallel/)

仓库里已经有七门课的笔记：CS:APP（CMU 15-213）、CMU 15-445、Berkeley CS169、jyy OS、
CPL、C 语言 DSA，以及三门 Stanford AI 课（ENGR108 / CS336 / CS312）。看上去覆盖得不错，
但按**一条请求真正穿过的层**排一遍，缺口很明显：

```
浏览器 → TLS → TCP/IP → 网卡             ← 没有（CS:APP 到 socket 就停）
       → 你的 Rails 进程 → 线程/GVL      ← 有（线程安全专栏）
       → 任务队列 → 另一个进程 → 另一台机器 ← 只有应用层经验，没有理论（缺分布式）
       → 数据库 → 磁盘页 → fsync          ← 有（15-445 + jyy OS）
       → Ruby 解释器 → 字节码 → JIT       ← 有源码级笔记，没有优化理论（缺编译器）
       → CPU：缓存行 / SIMD / 内存序      ← 有 CS:APP 第 5-6 章，没有实测框架（缺并行性能）
```

这篇记录这次挑选的判断过程，以及最后落地的四门课。专栏页各自维护讲次、实验与进度
（`_data/<slug>.yml`），这里只留结论。

## 一、怎么判定"一门公开课还值不值得跟"

这三条会淘汰掉大部分经典课：

1. **实验是否公开、可跑、有测试。** 没有自动判分的实验，自学就等于看视频。CS144 的 8 个
   checkpoint、6.5840 的 5 个 lab、CS6120 的 Bril 任务都属于"能跑起来并对错能自证"。
2. **讲次内容是否覆盖这十年的硬件变化。** 从单核到多核、从磁盘到 NVMe、从 CPU 到 GPU、
   从单机到云，2010 年前的讲义几乎必然缺这些。这也是 CS149 只能看 2023 版、而 CS6120 的
   JIT/GC 章节必须是新版的原因。
3. **录像与讲义是否还在官方站点上。** 不是"B 站有人搬运"，而是课程自己还在维护——
   CS144 的 Fall 2026 页面仍在更新 checkpoint；6.5840 的 2026 schedule 仍在加新论文。

按这三条，下面这些被淘汰：

| 课 | 为什么不跟 |
| --- | --- |
| Stanford CS143（编译原理） | 2007 年前后的讲义，前端为主；中端与 JIT 基本没有，CS6120 全面覆盖且更新 |
| CMU 15-418（并行体系结构） | 2015 版录像，已被同两位讲者的 CS149（2023 版录像 + 2025 版讲义）取代 |
| MIT 6.006 / 6.046（算法） | 本仓库的 [C 实现 DSA](/learning/dsa/) 已覆盖；用 Python/Java 再走一遍不增加能力 |
| Berkeley CS61C | 与 CS:APP 大量重叠，且 CS:APP 的笔记已经做完 |
| MIT 6.033 / 6.1800（系统设计） | 阅读材料老化严重，收益不如直接读 6.5840 的论文 |
| CS169 的代码随练 | 方法论（敏捷、BDD、遗留重构）仍然成立，但 Rails 4 时代的代码不要跟；笔记保留，实验不复跑 |

两个"降级使用"的：**MIT 6.172**（OCW 只有 Fall 2018，ISPC 工具链已老）当参考书而不是课；
**MIT 6.858**（安全）机制层面很好，但优先级排在四门课之后——本仓库的安全文章目前是政策与供应链层，
这一层用 CVE 原文与 RubyGems 公告能补。

## 二、四门课，四个缺口

| 缺口 | 课程 | 版本 | 学费（小时） | 产出 |
| --- | --- | --- | --- | --- |
| 网络：socket 之下的状态机 | [CS144](/learning/networking/) | Fall 2026 | 50–80（8 个 checkpoint） | 一份自己实现的 TCP + 路由器 |
| 分布式：多数派与线性一致性 | [6.5840](/learning/distributed/) | Spring 2026 | 80–120（5 个 lab） | 一个 Raft + 分片 KV |
| 编译器：优化与 JIT 的词汇 | [CS6120](/learning/compilers/) | Fall 2025 自学版 | 15–40（取决于是否写优化器） | Bril 上的 4–6 个 pass |
| 并行：并发到底快多少 | [CS149](/learning/parallel/) | Fall 2025（2023 录像） | 12–25（4 份书面作业） | 一套能算的性能估算方法 |

四门课都直接对接已有文章，不是"再学一遍基础"：

- **CS144** 接 [CS:APP 第 11 章](/learning/csapp/) 与 [Sidekiq 并发与 fetch](/posts/sidekiq-concurrency-and-fetch/)：
  `BRPOP` 阻塞在 TCP 长连接上，keepalive 与窗口的关系现在能算出来。
- **6.5840** 接 [Sidekiq 交付语义](/posts/sidekiq-delivery-semantics/) 与
  [GitLab 事件驱动](/posts/gitlab-onion-and-event-driven/)：at-least-once + 去重表就是 Lab 2 的全部内容。
- **CS6120** 接 [Herb ERB 编译器](/posts/herb-rails-8-2-erb-compiler/) 与 [CRuby iseq](/learning/cruby/)：
  把"模板编译成方法"重述成 lowering，把 iseq 读成缺分析的 IR。
- **CS149** 接 [线程安全](/learning/ruby-thread-safety/) 与 [协程统一模型](/learning/coroutine/)：
  前者讲不崩，后者讲 M:N 调度，CS149 补的是"为什么只快了 2.3 倍"。

## 三、顺序与并行度

一次只推两门，且必须"一门偏读、一门偏写"：

1. **第一阶段（8 周）**：CS144（写，做 checkpoint 0–3）+ CS149（读，1–6 与 14–16 讲）。
   理由：两门都在讲"数据怎么动"，一个在协议层一个在芯片层，互相解释。
2. **第二阶段（12 周）**：6.5840（写，Lab 1–3）+ CS6120（读，2–4 与 6 讲）。
   理由：Raft 是纯逻辑，写累了正好读编译器的数据流方程。
3. **第三阶段（按需）**：6.5840 的 Lab 4–5、CS6120 的 11–12（GC 与 JIT，接 [ruby-gc](/learning/ruby-gc/)）。
   之后才是 CMU [15-721](/learning/cmu-15-445/)（论文课，15-445 的后继）与
   MIT [6.1810 xv6 实验](/learning/jyy-os/)（jyy OS 讲应用视角，xv6 补内核实现）。

验收标准不看"看完没有"，看能不能回答：

- CS144：为什么 `TIME_WAIT` 必须存在，为什么窗口缩放是必需的
- 6.5840：Raft 为什么只给"日志至少和自己一样新"的人投票，快照破坏了哪条不变量
- CS6120：为什么 SSA 让到达定值分析从"迭代"变成"查边"，JIT 为什么必须有去优化
- CS149：`memory_order_relaxed` 保证什么、不保证什么，伪共享的代价落在哪一级缓存

## 四、落地方式

每个专栏只碰两个文件，和 AI 栏目、Ruby Central 栏目同一套机制：

1. `_data/<slug>.yml` —— 讲次、实验、认知主线与状态（`todo` / `done` / `skip`）
2. `_learning/<slug>.md` —— 课程事实、三个模型、路线、与已有文章的接口，进度与待整理队列从数据文件渲染

写单篇时照 [`docs/bilingual-post-template.md`](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/docs/bilingual-post-template.md)，
写完把 data 里那条改成 `status: done` + `post:`。引用上游代码一律按
[`tools/source_index.py`](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/tools/source_index.py)
的规则钉版本，不出现 master 链接。

## 参考

- CS144：[cs144.github.io](https://cs144.github.io/)（Fall 2026 页面，8 份 checkpoint PDF，2026-12-11 读取）
- 6.5840：[pdos.csail.mit.edu/6.824](https://pdos.csail.mit.edu/6.824/schedule.html)（Spring 2026 schedule 与 `notes/*.txt`）
- CS6120：[self-guided 版](https://www.cs.cornell.edu/courses/cs6120/2025fa/self-guided/)、
  [Bril](https://capra.cs.cornell.edu/bril/)
- CS149：[Fall 2025 讲义页](https://gfxcourses.stanford.edu/cs149/fall25/lecture/)、
  [2023 版录像](https://www.youtube.com/playlist?list=PLoROMvodv4rMp7MTFr4hQsDEcX7Bx6Odp)