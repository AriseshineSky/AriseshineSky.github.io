---
title: 计算机网络 · CS144
icon: fas fa-network-wired
blurb: Stanford CS144（Fall 2026，Keith Winstein）的课程地图与 8 个 checkpoint 的实验清单：从内存里的可靠字节流一路做到 TCP 发送方、网卡、路由器和一张能跑的网络。补的是本仓库最缺的一层——socket 之下的状态机。
order: 31
group: courses
---

{% assign d = site.data.networking %}
{% assign labs = d.labs %}
{% assign lectures = d.lectures %}
{% assign lab_done = labs | where: "status", "done" %}
{% assign lec_done = lectures | where: "status", "done" %}

本仓库里出现过很多"网络"，但没有一层真的拆开过：CS:APP 第 11 章讲到 `socket()` 就停了，
Kamal 部署、Sidekiq 的 Redis 连接、Hotwire 的 SSE 都停在"它能用"这一层。CS144 是少数
**实验就是实现 TCP** 的课：8 个 checkpoint 拼起来，你手里会有一份自己能跑的
传输层 + 网络层 + 链路层，并且知道 `TIME_WAIT`、窗口缩放、拥塞窗口这些词各自对应哪行代码。

进度：实验 **{{ lab_done.size }}/{{ labs.size }}** 个 checkpoint，讲义 **{{ lec_done.size }}/{{ lectures.size }}** 讲
（登记在 [`_data/networking.yml`](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/_data/networking.yml)）。

> 为什么选这门课、哪些经典被淘汰：[四门公开课，补上仓库里缺的四层](/posts/four-courses-roadmap/)。

## 课程事实

| 项 | 值 |
| --- | --- |
| 课程 | [{{ d.course.title }}]({{ d.course.site }})，{{ d.course.instructor }}，{{ d.course.term }} |
| 录像 | [{{ d.course.playlist_note }}]({{ d.course.playlist }}) |
| 教材 | {{ d.course.textbook }} |
| 前置 | {{ d.course.prereq }} |
| 考核 | {{ d.course.grading }} |
| 实验 | 8 个 checkpoint，累计约 50–80 小时；checkpoint 之间有依赖，不能跳 |

## 三个模型

1. **可靠字节流是叠出来的，不是链路给的。** 链路只会丢包、乱序、重复；`ByteStream` 这个抽象
   由四个动作长出来：编号、确认、重传、去重。checkpoint 0 先让你在内存里实现它（没有网络），
   这一步不做，后面全是背 API。
2. **分层的本质是接口契约。** 每一层只信任下一层承诺的东西，封装就是把上一层的报文当载荷。
   理解这一点之后，`MTU` 与分片、ARP 与以太网帧、`ICMP` 差错报文都不再是需要背的清单。
3. **拥塞控制是一个没有中心的分布式控制问题。** 没有人分配带宽，每个端点只看得到
   "我发出去的东西有没有被确认"。AIMD 的公平性是这个规则的涌现结果，不是设计目标——
   这也解释了为什么"提高初始窗口"这类局部优化会在大规模下变坏。

## 8 个 checkpoint

| # | 实验 | 学到什么 | 工时 | 状态 |
| --- | --- | --- | --- | --- |
{% for l in labs %}| {{ l.num }} | [{{ l.title }}]({{ l.url }}) | {{ l.focus }} | {{ l.hours }} | {% if l.status == "done" %}[笔记]({{ l.post }}){% elsif l.status == "skip" %}跳过{% else %}待整理{% endif %} |
{% endfor %}

行号 2–3 是这套实验真正的分水岭。checkpoint 2 要处理三种序号（32 位回绕的 `seq`、64 位绝对序号、
64 位流内偏移），少做一次换算就是"接收端把小包当大包"这类只在长时间连接里出现的 bug；
checkpoint 3 的发送方要同时满足"收到多少确认就发多少"和"尽量填满管道"，两句话在窗口边界上互相
拉扯，是本仓库所有实验里最容易写出看起来对、压力测试就挂的代码。

## 讲义顺序

{% for l in lectures %}{{ l.num }}. [{{ l.title }}]({{ l.url }}) — {{ l.focus }}
{% endfor %}

## 三条路线

- **只读讲义（约 12 小时）**：01 → 03 → 04 → 07 → 08 → 09 → 10 → 11 → 12。读完应当能解释
  为什么 Redis 的 pipeline 在高 RTT 链路上收益更大、为什么 `keep-alive` 调小了会踩上游的连接数上限、
  为什么家用网络下"我本地很快"什么也证明不了。
- **只做实验（约 50–80 小时）**：checkpoint 0 → 1 → 2 → 3，四步做完就是一份可测的 TCP 实现；
  5–7 是加分项（网卡、路由器、拼成一张网），想写"从零实现一个网络"的系列文章才需要。
- **全套**：讲义 01–07 与 checkpoint 0–3 交替推进（讲完 TCP I 就开始写接收方），
  然后讲义 08–11 配 checkpoint 4，讲义 12–15 配 5–7。

## 和仓库已有文章的接口

| 已有内容 | 接上 CS144 之后能补什么 |
| --- | --- |
| [CS:APP 第 11 章 · 网络编程](/learning/csapp/) | `socket()` 只是接口；CS144 给出它背后那份状态机与序号换算 |
| [Sidekiq 交付语义](/posts/sidekiq-delivery-semantics/) | 应用层的 at-least-once 与传输层的重传是两套独立机制，混起来就会做重复的幂等 |
| [Sidekiq 并发与 fetch](/posts/sidekiq-concurrency-and-fetch/) | `BRPOP` 阻塞在 TCP 上，长连接与 keepalive 的选择直接影响任务延迟 |
| [Kamal 部署](/posts/kamal-2-12-deploy-internals/) | 部署链路的每一跳都是"封装 + 转发"，讲义 13–14 讲链路层与 TLS 的历史包袱 |
| [Hotwire 离线与 Service Worker](/posts/hotwire-offline-service-workers/) | HTTP 缓存与重传策略在浏览器侧的落点 |
| [互联网基础设施 2026 现状报告](/posts/internet-infrastructure-2026-report/) | 从 IP/TCP 到云、CDN、DNS、CA 层的市场集中度与公开数据口径 |

## 待整理队列

{% assign todo = lectures | where: "status", "todo" %}
讲义还有 **{{ todo.size }}** 讲没写成文章，下面是排在最前面的四讲：

<ul>
{% for s in todo limit: 4 %}<li><a href="{{ s.url }}">第 {{ s.num }} 讲 · {{ s.title }}</a> <span class="text-muted">· {{ s.focus }}</span></li>
{% endfor %}</ul>

实验笔记按 checkpoint 单独写：一个 checkpoint 一篇，包含实现思路、被测试抓到的那几个 bug、
以及它在真实内核里的对应物（`tcp_receive_window`、retransmission timer、`sk_buff`）。

## 结论速记

- 可靠传输不是"不出错"，而是"出错了能查出来并重发"，代价是序号空间与重传定时器
- `TIME_WAIT` 不是 bug，是"让旧连接的迟到报文自然死掉"的唯一办法
- 窗口是接收方给的许可，拥塞窗口是发送方对网络的猜测，两者取小
- 路由表存的是策略（谁能转发到谁），不是最短路径
- 任何"我这边很快"的性能结论，必须说明是在哪个 RTT、哪个丢包率下测的

## 后续可扩展

用 `tc netem` 在本地复现丢包与抖动、对自家服务做一次真实 RTT 测量、QUIC 与 TCP 的拥塞控制对照、
以及 checkpoint 7 的"自选题"能长出什么（一个最小 DNS 中继、一个 HTTP/1.1 代理）。