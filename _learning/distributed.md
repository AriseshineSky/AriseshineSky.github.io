---
title: 分布式系统 · MIT 6.5840
icon: fas fa-diagram-successor
blurb: MIT 6.5840（原 6.824，Spring 2026）的 21 讲与 5 个实验：MapReduce、KV、Raft（3A–3D）、分片 KV。补的是"多数派、线性一致性、幂等去重"这套语言——本仓库大量关于重试与交付语义的文章，缺的正是它。
order: 32
group: courses
---

{% assign d = site.data.distributed %}
{% assign labs = d.labs %}
{% assign lectures = d.lectures %}
{% assign lab_done = labs | where: "status", "done" %}
{% assign lec_done = lectures | where: "status", "done" %}

本仓库写过 Sidekiq 的重试与死信、Celery 的 at-least-once、Solid Queue 的调度、Redis 的数据模型，
每一篇都在处理同一个问题：**消息会重复、进程会崩、副本会落后**。这些文章缺的不是经验，是词汇表——
"多数派""线性一致性""任期""幂等去重表"能把经验压成可验证的论断。6.5840 就是给这套词汇表的课。

进度：实验 **{{ lab_done.size }}/{{ labs.size }}**，讲义 **{{ lec_done.size }}/{{ lectures.size }}** 讲
（登记在 [`_data/distributed.yml`](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/_data/distributed.yml)）。

> 为什么选这门课、哪些经典被淘汰：[四门公开课，补上仓库里缺的四层](/posts/four-courses-roadmap/)。

## 课程事实

| 项 | 值 |
| --- | --- |
| 课程 | [{{ d.course.title }}]({{ d.course.site }})，{{ d.course.instructor }}，{{ d.course.term }} |
| 日程 | [schedule.html]({{ d.course.schedule }})（21 讲 + 5 个 lab + 期末项目） |
| 录像 | [{{ d.course.playlist_note }}]({{ d.course.playlist }}) |
| 教材 | {{ d.course.textbook }} |
| 前置 | {{ d.course.prereq }} |
| 考核 | {{ d.course.grading }} |

## 三个模型

1. **多数派是唯一的"真相"来源。** Raft 的选举与提交都只需要过半数，因为只有过半数才能保证
   任意两个多数派相交。面试里聊"为什么是 3 副本不是 2"，答案就在这个相交性上。
2. **线性一致性是最强的实用一致性，也是最贵的。** 每个操作看起来都在调用与返回之间的某一瞬间
   原子生效。放弃它的地方（ZooKeeper 的顺序保证、Memcached 的 lease、SUNDR 的分叉）都换到了
   吞吐或可用性，能说清"换到了什么"才算读懂这几讲。
3. **重试必须配去重，去重必须配状态。** 应用层的 at-least-once 只有配上"客户端 ID + 序号 +
   服务端缓存上次结果"才等价于 exactly-once（Lab 2 与 Lab 4 都在做这件事）。这不是框架特性，
   是协议设计。

## 5 个实验

| # | 实验 | 学到什么 | 工时 | 状态 |
| --- | --- | --- | --- | --- |
{% for l in labs %}| {{ l.num }} | [{{ l.title }}]({{ l.url }}) | {{ l.focus }} | {{ l.hours }} | {% if l.status == "done" %}[笔记]({{ l.post }}){% elsif l.status == "skip" %}跳过{% else %}待整理{% endif %} |
{% endfor %}

Lab 3（Raft）占全部工作量的一半以上，而且它是唯一"看起来写完了但会随机挂"的实验：
选举超时、心跳间隔、`AppendEntries` 的冲突回退、快照与 `InstallSnapshot` 的交互，每一处都能
让测试在 200 次迭代里失败一次。写它的正确姿势是**先抄论文里的不变量清单，再写代码**。

## 21 讲

{% for l in lectures %}{{ l.num }}. [{{ l.title }}]({{ l.url }}) — {{ l.focus }}
{% endfor %}

2026 与 2020 的差别值得单独说：新增的 Paxos、Go patterns、Chain Replication、FaRM、
AWS Lambda、Ray、SUNDR、BFT 这几讲，把"共识"从 Raft 一条线扩成了"共识 / 复制 / 事务 /
无服务器 / 验证"五条线。公开的 2020 录像里没有这些，靠 `notes/*.txt` 与论文补齐。

## 三条路线

- **只读懂（约 20 小时）**：L01 → L06 → L07 → L08 → L09 → L11 → L12。读完能讲清 Raft 的选举限制、
  线性一致性怎么判定、2PC 为什么怕协调者崩、Spanner 用硬件换到了什么。
- **做实验（约 80–120 小时）**：Lab 1 → Lab 2 → Lab 3（分 3A/3B/3C/3D 四步提交）→ Lab 4 → Lab 5。
  语言是 Go，第 2 讲配了 Go 并发与 RPC 的最小教程。
- **论文路线**：按 schedule 的 reading 顺序读原文（MapReduce → GFS → Paxos → Raft → Linearizability
  → ZooKeeper → Spanner → FaRM → Ray → Bitcoin → PBFT），每篇写三条"它做了什么取舍"。

## 和仓库已有文章的接口

| 已有内容 | 接上 6.5840 之后能补什么 |
| --- | --- |
| [Sidekiq 交付语义](/posts/sidekiq-delivery-semantics/) | 应用的 at-least-once 与 Raft 的日志复制是两层保证；Lab 2 给出"去重表"的最小实现 |
| [Sidekiq 进程内存](/posts/sidekiq-process-memory/) | 崩溃恢复在队列里靠 Redis 持久化，在复制组里靠日志与快照——对比着读很值 |
| [Celery 从入门到专家](/posts/celery-from-beginner-to-expert/) | broker 的可见性超时就是"没有租约的分布式任务"；L16 的 lease 是它的理论版本 |
| [GitLab 分层与事件驱动](/posts/gitlab-onion-and-event-driven/) | 事件驱动架构在跨进程后立刻退化成分布式一致性问题，L11 的 2PC 是底线方案 |
| [CRuby 线程与 GVL](/learning/ruby-thread-safety/) | 单机并发与分布式并发的边界：GVL 保证的原子性跨进程就没了 |

## 待整理队列

{% assign todo = lectures | where: "status", "todo" %}
讲义还有 **{{ todo.size }}** 讲没写成文章，排在最前面的四讲：

<ul>
{% for s in todo limit: 4 %}<li><a href="{{ s.url }}">第 {{ s.num }} 讲 · {{ s.title }}</a> <span class="text-muted">· {{ s.focus }}</span></li>
{% endfor %}</ul>

实验笔记同样一篇一个 lab，重点写"测试怎么挂"和"论文哪一段对应哪行代码"。

## 结论速记

- 复制不等于共识：链式复制能提高读吞吐，但换不到自动选主
- 任期（term）是 Raft 里最容易被忽略又最关键的字段：它把"旧领导者"的所有消息一次性作废
- 快照不是优化，是让日志不无限增长的必需品，代价是 `InstallSnapshot` 这条额外路径
- 幂等不是"重试两次结果一样"，是"服务端存了足够的状态判定这是第几次"
- 拜占庭容错的成本是 3f+1 与 O(n²) 消息；只要机器可信，就不该付这个价

## 后续可扩展

把 Lab 3 的 Raft 和真实系统的日志对照（etcd 的 `raft` 包、TiKV 的 raft-rs）、
用本仓库的 Redis 环境复现"主从切换丢消息"、以及 Spanner / CockroachDB 的时间戳方案对照。