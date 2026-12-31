---
title: "把监督换成验证：116 个 Pi 会话的 AI 工作流审计，与一套自主交付闭环"
date: 2026-12-29 09:30:00 -0600
categories: [agent-engineering, workflow]
tags: [agent-engineering, agents, workflow, verification, skills, evals, automation, pi, session-audit]
description: >-
  把一场 55 分钟的访谈和本机 116 个 Pi 会话放在一起看：访谈里 Lauren Tan 讲信任曲线、verification skill、
  feature map、pstack、evals、本地→云外循环、重构与 Dune 的硬约束（逐条按原视频字幕标时间戳）；
  本机数据里 agent 不缺执行力（730 条用户消息对 17,039 条工具结果），缺的是最后一公里——66 次 commit/push、
  52 次 pull、30 次 continue、19 个会话以提交请求收尾、17 个以问号收尾。
  本文按自动化收益排出 8 个监督瓶颈，逐个给出自主执行 → 验证 → 修复 → 再验证的闭环，
  并把可复用部分落成两个 Skill 与三个自动检查（其中检查已接进 build/CI）。
---

> 本栏目第 7 篇 · 素材一：[All Code Is Slop (Except Mine)](https://www.youtube.com/watch?v=O_zcc6Xl12g)（Lauren Tan，AI Engineer，2026-11-14，17:31）。
> 素材二（本文的访谈主线）：[SpaceX AI engineer Lauren Tan part 2](https://www.youtube.com/watch?v=vFYVF7IC8Zw)（Ai insider，2026-09-11，55:04）。
> 访谈部分只依据该视频的原文字幕（YouTube 英文自动字幕，yt-dlp 抓取：541 条 cue，覆盖 0:00–54:56；
> 引号里是字幕原文摘录，转写不准的专名统一按正文写法：pstack、control-glass、Grok Bot、Bugbot、Dune、Benny、feature map）。
> 数据：本机 `~/.pi/agent/sessions` 在 **2026-10-03 → 2026-12-30** 的 **116 个会话**、**730 条用户发言**、**17,039 条工具结果**；复算脚本 `~/.pi/agent/scripts/pi-workflow-audit.py`。
> 前置：[把 slop 变成金子](/posts/lauren-tan-slop-into-gold/) · [Guides 与 Sensors](/posts/agent-harness-guides-sensors/) · [信任阶梯](/posts/agent-trust-ladder/) · [自动合并的三道门槛](/posts/agent-merge-gates/)。

Lauren Tan 那场 17 分钟的演讲讲的是"四层环境"：把规范从 `AGENTS.md` 搬进 linter、类型系统、依赖图和验证工件。这场 55 分钟的访谈讲的是同一件事的另一半——**一个工程师怎么从"盯着 agent 每一步"走到"睡醒只看合并结果"**。前者回答环境长什么样，后者回答这条路怎么走、每一步拿什么当证据。

访谈的结构很清楚，她自己按官方章节分了十二段：AI as a pair programmer（`0:00`）、信任与管理曲线（`1:34`）、规模化与速度（`3:40`）、验证技术（`6:12`）、feature map（`10:10`）、pstack 与 skill（`13:41`）、用 eval 维护 skill（`17:35`）、本地到云（`23:23`）、重构策略（`27:01`）、Dune 架构（`29:36`）、强制硬约束（`37:55`）、ROI 与组织影响（`48:03`）。下面先按字幕把它拆开，再把它接到本机数据与落地产物上：**访谈讲机制，审计讲我卡在哪，最后一张表给闭环**。

## TL;DR

- **开场的论点**：AI 最好的用法是"一个和你结对编程的伙伴"，不是替代写代码，更糟的是"把你的思考外包出去"（`0:00`–`0:21`）。她同时承认：省下了写代码的时间，却花更多时间在审查和纠正 agent 上（`0:52`–`1:05`）。
- **主线是信任曲线，不是工具清单**：不信任时的管理方式是 micro-management（`1:34`–`2:35`）——只能盯一个或几个 agent 的每个输出，没法并行；过去五个月她爬到"agent 自动合并 PR"，今天醒来有 20 个 PR 已落在 main 上，上月发了 1,000 个 PR、本月到 12 号已有近 800 个（`3:37`–`5:26`）。
- **第一个该建的 skill 是 verification**（`6:03`–`6:41`）：让 agent 自己运行代码、抓 CPU trace / heap snapshot、开 iOS simulator；缺了它，你就是那个 verifier 和瓶颈（`8:50`）。`control-glass` 教 agent 用 CDP / 模拟器工具；`feature map` 教 agent 从一句"左边栏卡了"或一张问号截图自己走到功能入口（`9:22`–`13:25`）。
- **pstack 是被 agent 气出来的**（`13:41`–`17:06`）：早期她不停挑刺，发现 agent 很自信地说"一定是这个"，但看 tool calls 才发现它压根没读那段代码；于是每见一个失败模式就写成一条 skill 规则："stop hallucinating, actually go and search up look up the code, use a lot of sub agents, stop guessing"。skill 只是 Markdown，价值在于把高质量 token 放进上下文，把 agent 拉到更能干的那个 latent space（`16:01`–`16:32`）。
- **eval 是 skill 的单元测试**（`17:49`–`22:30`）：coordinator 出 rubric，spawn 一批 sub-agent，目录名要伪装成"没在被考"（agent 知道就会改行为），还要跨模型跑矩阵、用另一个模型的 judge 交叉防偏、用 `/loop` 一直爬到 10/10；维护 skill 靠的是 taste 和观察——打开所有 tool calls 和 thinking blocks 看它在哪失败（`20:08`–`21:10`）。
- **路径是本地 → 云 → 外循环**（`23:26`–`29:20`）：先在本地观察 agent 怎么与应用交互；再把 same control skills 交给云 agent（Benny：收到 bug 报告，在自己云桌面跑 Cursor、用同一套 skill 复现，发现"已复现但 main 已修"→ 只需发版，省掉人工排查的一小时）；**不信任一个 agent 就别去开一百个**，那只会烧掉大量 token（`26:40`–`27:02`）。
- **重构与 Dune**：vibe-coded 的绿地应用没有护栏，会在"对捷径最优"里螺旋（`32:43`–`33:40`）；Grok Bot 用 600 个 PR 重构成严格架构，之后她"真的不读代码了"，PM / 设计师 / GTM 也能直接加功能（`34:00`–`35:19`）。PR 没有硬性大小上限但鼓励拆小，因为 git history 是丰富上下文、便于撤回（`36:33`–`37:38`）。约束分硬软两层：CI 检查、lint、编译器诊断把 CI 变红；rules、Bugbot、skills、`AGENTS.md` 是软的、可被忘记（`44:18`–`45:24`）。最该警惕的是 "code review land"：每次想说"这里不该这样写"，就该问怎么变成 hard rule / lint / CI failure / 从根本上消除（`46:27`–`47:02`）。
- **ROI 不是"省 token"**：她所在的 AI lab 不限 token，但她建议用 ROI 算账——前期花 token 重构和加约束，换来更精简的团队和"连最不聪明 agent 都能写好代码"的 codebase（`47:44`–`50:47`）；收益还包括 PM / 设计师能直接 ship feature（`52:26`–`54:56`）。
- **我的执行量远大于监督量，但监督点高度集中**：116 个会话里 730 条用户消息对 17,039 条工具结果；其中 **66 次** commit/push 请求（31 次原文就是 `commit and push`）、**52 次**拉取最新、**30 次** continue/继续、**17 次**测试/验证。
- **会话尾巴暴露了同一个缺口**：19 个会话以 `commit and push` / 拉取代码收尾，17 个会话最后一条 assistant 消息以问号结尾，24 个会话最后一句在问「要我… / 需要我… / Want me to… / 要不要…」。agent 做完了活，但没有替自己收尾。
- **自动化收益排序**：① 自动提交推送（含 pull/rebase）→ ② 不再中途停下问下一步 → ③ 把验收搬回 agent（自我验证）→ ④ 批处理 QA（em-listing 占全部用户发言的 40%）→ ⑤ 每次纠错落成检查 → ⑥ 跨会话并发与上下文 → ⑦ 远端部署/cron 运维 → ⑧ 重复数据入口归一化。
- **已经落地的机制**：两个 Skill（`autonomous-delivery`、`blog-post-delivery`）、一个可复算的会话审计脚本（`~/.pi/agent/scripts/pi-workflow-audit.py`）、一个增量文章检查器（`tools/check_posts.py`，已接进 `tools/test.sh` 与 Pages workflow）。
- **留给人的只剩四类**：业务政策（定价/上下架）、主观审美、账号与花钱、不可逆生产操作/冲突需求。其余都该由 agent 自己做完、自己检查、自己交付并对证据负责。

<details markdown="1">
<summary>English · TL;DR</summary>

- **The opening thesis**: the best use of AI is a pair-programming partner, not a replacement for writing code or, worse, "outsourcing your thinking" (`0:00`–`0:21`). She also admits it: writing code gets faster, but reviewing and correcting the agent takes more time (`0:52`–`1:05`).
- **The spine is a trust curve, not a tool list**: without trust you micro-manage (`1:34`–`2:35`) — stay in the loop with one or a handful of agents and cannot parallelize. Over five months she reached "agents auto-merging PRs", woke up to 20 PRs landed on main, shipped 1,000 PRs last month and nearly 800 by the 12th of this month (`3:37`–`5:26`).
- **Build a verification skill first** (`6:03`–`6:41`): let the agent run the code, take CPU traces or heap snapshots, open an iOS simulator. Without it, you are the verifier and the bottleneck (`8:50`). `control-glass` teaches CDP/simulator tools; a `feature map` teaches the agent to get from "the left sidebar is laggy" or a screenshot of question marks to the right screen (`9:22`–`13:25`).
- **pstack was extracted from annoyance** (`13:41`–`17:06`): while nitpicking she found the agent confidently naming a culprit without ever reading the relevant code. Every failure mode became a skill rule: "stop hallucinating, actually go and search up look up the code, use a lot of sub agents, stop guessing." A skill is just Markdown whose value is high-quality tokens that pull the agent to a smarter latent space (`16:01`–`16:32`).
- **Evals are unit tests for skills** (`17:49`–`22:30`): a coordinator writes a rubric, spawns sub-agents in directories named so they don't know they are being evaluated (agents behave differently when they know), runs across a model matrix, cross-checks with a judge of a different model, and uses `/loop` to hill-climb to 10/10. Maintaining skills takes taste and observation — open all tool calls and thinking blocks to see where they fail (`20:08`–`21:10`).
- **Local → cloud → outer loop** (`23:26`–`29:20`): start locally to observe how the agent drives the app; then give cloud agents the same control skills (Benny receives a bug report, runs Cursor on its own cloud desktop, reproduces the bug, finds it already fixed on main → just release a build, saving an hour). **Don't spawn a hundred agents if you don't trust one** — that just burns tokens (`26:40`–`27:02`).
- **Rewrites and Dune**: greenfield vibe-coded apps have no guardrails and spiral into shortcut-optimised code (`32:43`–`33:40`). Grok Bot was refactored over 600 PRs into a strict architecture; afterwards she "really doesn't look at the code", and PMs, designers and GTM can add features directly (`34:00`–`35:19`). PR size has no hard cap but agents are encouraged to split work, because git history is rich context and easy revert (`36:33`–`37:38`). Constraints are layered: CI checks, lints and compiler diagnostics turn CI red; rules, Bugbot, skills and `AGENTS.md` are soft and can be forgotten (`44:18`–`45:24`). The worst place is "code review land": every review comment should become a hard rule, a lint, a CI failure, or something eliminated categorically (`46:27`–`47:02`).
- **ROI is not "save tokens"**: her lab has unlimited tokens, yet she frames it as ROI — spend tokens upfront on refactoring and constraints to get a lean team and a codebase where even the dumbest agents do well (`47:44`–`50:47`), including PMs and designers shipping features (`52:26`–`54:56`).
- **I execute a lot and supervise at a few concentrated points**: 730 user messages against 17,039 tool results across 116 sessions — but 66 commit/push asks (31 literally `commit and push`), 52 pull-latest asks, 30 continue asks, 17 test/verify asks.
- **Session endings show one gap**: 19 sessions end with a commit/pull ask, 17 end with an assistant message ending in `?`, and 24 end with an offer like "Want me to… / 要我… / 需要我…". The work is done; the agent just doesn't close it.
- **Automation ROI order**: (1) auto commit/push with pull/rebase → (2) never stop mid-task to ask for the next step → (3) move acceptance back to the agent → (4) batch QA (em-listing is 40% of all user turns) → (5) turn every correction into a check → (6) cross-session concurrency/context → (7) remote deploy/cron ops → (8) normalize repetitive data input.
- **Shipped with this post**: two skills (`autonomous-delivery`, `blog-post-delivery`), a reproducible session audit script (`~/.pi/agent/scripts/pi-workflow-audit.py`), and an incremental post checker (`tools/check_posts.py`, wired into `tools/test.sh` and the Pages workflow).
- **Only four human-decision classes remain**: business policy (pricing/listing), subjective taste, accounts/money, and irreversible production actions or conflicting requirements. Everything else should run end-to-end with evidence.

</details>

## 一、访谈的骨架：从"微观管理"到信任曲线

### 1.1 开场：最好的用法是结对，不是把思考外包

访谈第一句就是论点。主持人问她怎么看 AI 的用法，她说（`0:00`–`0:21`）：

> "The best use of AI is really … someone you're pair programming with, and not … a tool to just replace the act of writing code, or worse, outsourcing your thinking."

她紧接着描述了另一侧的推力（`0:21`–`0:52`）：因为 AI 太热，你会想把 AI 塞进每个地方、想被看成"很跟得上"的人，于是给自己上压力——"我这周要 ship 100 个 PR"，其实都不太懂自己在干嘛，"vibe code my way to a million ARR"。然后她给出一个很诚实的观察（`0:52`–`1:05`）：**用 AI 确实省了写代码的时间，但她发现自己花了更多时间在 review 和纠正 AI 上**。她还提到一种常见做法：先让 AI 写 spec、你 review spec，再进入实现（`1:05`–`1:20`）——这条线后面变成了"每个 PR 原子化、可回退"的讨论。

真正贯穿全场的问题是信任（`1:25`–`2:01`）：写了很多年代码的工程师有一堆关于好工程的意见，而 agent 在瞎蒙、幻觉、并且第一百次自信地宣布"找到 smoking gun 了"——结果不是真正的问题。

### 1.2 管理类比：不信任就会微观管理

她把工程师对 agent 的关系直接类比成工程经理对团队（`2:06`–`2:35`）：你不信任团队时，模式就是 micro-management——花大量时间盯着每个 report 的肩膀，检查他们有没有在好好干活、有没有把 bug 发到生产。对 agent 也一样：不信任的时候，你会**在循环里盯住每一个输出**，坐在那里手动 prompt（`2:51`–`3:26`），而且没法并行。

她画了一张不科学但很有用的"信任曲线"（`2:35`–`2:43`）：从一年前的"全程盯着一个或几个 agent"，走到现在的"agent 自动合并 PR"。中间有一条她点名的物理约束（`3:26`–`3:37`）：

> "You can't go to a hundred agents … when you don't even trust the output of one agent."

### 1.3 速度：20 个、1,000 个、800 个 PR

过去五个月她爬完了这条曲线（`3:37`–`4:12`）：现在 agent 会替她自动合并 PR；今天醒来有 **20 个 PR 已经落在 main 上**，她只是在 main 上 review 了一遍，而且质量不错。

她给出的数据很具体：五个月前刚加入团队，第一个月几乎没产出，因为还在熟悉 codebase；之后随着对 agent 的信任上升，产出开始爬坡（`4:54`–`5:12`）。**上个月 ship 了 1,000 个 PR；这个月才到 12 号就已经接近 800 个**（`5:12`–`5:26`）。她自己先接了那句一定会被问的话——"这些代码到底有多少是好的？"——她说这问题很公平，但如果把 agent 环境设置好，别人也能到类似的水平（`5:26`–`5:48`）。

### 1.4 官方章节与本文对应

视频描述里的章节时间轴（`0:00`–`55:04`）：

| 官方章节 | 时间 | 讲的内容 | 本文小节 |
| --- | --- | --- | --- |
| AI as a pair programmer | `0:00` | 结对而非外包思考；速度压力；review 时间变多 | §1.1 |
| The trust and management curve | `1:34` | 管理类比、微观管理、信任曲线、不能从 1 个跳到 100 个 | §1.2 |
| Scaling and velocity | `3:40` | 20 个 PR 自动合并、1,000 / 800 PR、五个月爬坡 | §1.3、§2.4 |
| Verification techniques | `6:12` | verification 的定义、第一周的 DevTools 故事、control-glass | §2.1 |
| The feature map | `10:10` | feature map 的作用、模糊报告、pstack 的 create/maintain skill | §2.1 |
| Pstack and skills | `13:41` | pstack 的由来、挑刺发现 agent 没读代码、skill 是 markdown | §2.2 |
| Maintaining skills with evals | `17:35` | eval 是 skill 的单测、sub-agent 目录伪装、跨模型、`/loop` | §2.3 |
| Local to cloud scaling | `23:23` | 先在本地观察；云 agent 与 Benny；何时该并行 | §2.5 |
| Refactoring strategies | `27:01` | 绿地风险、人类 slop、600 个 PR 重构、不读代码 | §2.6 |
| Dune architecture | `29:36` | PR 大小与 git history、Dune、useEffect/注释禁令、Electron 隔离 | §2.6–§2.8 |
| Enforcing hard constraints | `37:55` | CI 红灯 vs 软规则、Rust 编译器、退出 code review land | §2.8 |
| ROI and organizational impact | `48:03` | token 账、ROI、PM / 设计师也能 ship feature | §2.9 |

<details markdown="1">
<summary>English · Section 1</summary>

**Opening thesis (`0:00`–`0:21`):** the best use of AI is "someone you're pair programming with … not a tool to just replace the act of writing code, or worse, outsourcing your thinking." She then describes the pressure to put AI everywhere, "ship 100 PRs this week", "barely understand what I'm doing", "vibe code my way to a million ARR" (`0:21`–`0:52`), and her honest observation: time saved writing code is more than offset by time spent reviewing and correcting the agent (`0:52`–`1:05`); she mentions the spec-first workflow some people recommend (`1:05`–`1:20`).

**The real theme is trust (`1:25`–`2:01`):** experienced engineers have opinions about good engineering, while agents wing it, hallucinate, and confidently announce they found the smoking gun for the hundredth time when it is not the real problem.

**Management analogy and trust curve (`2:06`–`3:37`):** not trusting your team leads to micro-management — looking over shoulders, checking nobody ships bugs. Not trusting agents keeps you in the loop watching every output and prompting by hand, so you cannot parallelize. A non-scientific trust curve: a year ago, watching one or a handful of agents; now, agents auto-merging PRs. "You can't go to a hundred agents when you don't even trust the output of one agent."

**Velocity (`3:37`–`5:48`):** over the past five months she ascended the curve; she woke up to 20 PRs landed on main and reviewed them — they were good. First month after joining was unproductive while learning the codebase; last month she shipped 1,000 PRs; by the 12th of this month, nearly 800. She acknowledges the fair question "how much of this code is good?" and says good agent setup can get others to a similar level.

The official chapter list (from the video description) maps eleven segments from `0:00` to `48:03`; the table maps each to the relevant section of this article.

</details>

## 二、字幕里的机制：逐条拆开

这一节只依据字幕，把访谈里可操作的部分按时间顺序拆成九段，每段给原话、机制和能落地的形态。

### 2.1 验证优先：verification、control-glass 与 feature map（`6:03`–`13:25`）

**定义（`6:03`–`6:41`）。** 她先问：和 agent 协作时，工具箱里最重要的 skill 是什么？她自己的回答是 **verification**，并且给了一个很具体的能力清单：

> "the ability for an agent to actually run the code, or take CPU traces, or heap snapshots, or open an iOS simulator … however your application is exposed to your users. It can do the same thing and run it for real and actually test and verify it works, because that's the thing that really closes the loop."

她还给了一个克制的边界（`6:41`–`6:53`）：verification **不保证 agent 写出好代码**，但至少允许它写出**正确的代码**，这对建立信任是巨大的一步。

**第一周的故事（`7:23`–`9:22`）。** 她刚加入团队时被拉去帮 agent window（一个 React 应用），离发布只有一周，没有任何现成 skill。她只能自己打开 Chrome DevTools、抓 trace、看 flame graph——而那是她的第一周，对 codebase 完全陌生。她很快发现 agent 也一样没头绪：她截 flame graph 的图、下载 trace 发给它，agent 会说"看起来像这个东西"，然后很自信地指一个原因，她按那个去修——并不是真正的问题（`8:25`–`8:39`）。这个过程非常慢。

这里她说出了整场访谈里最重要的一句判断（`8:46`–`8:57`）：

> "If you don't have a verification skill, you are the verifier. You're the bottleneck."

具体循环是：你让 agent 做事 → 它写完 → 你打开本地 dev build → 发现不对 → 你复制粘贴截图或 console error 给它 → 它慢慢理解再改（`9:01`–`9:21`）。于是你永远在循环里，**没有并行化的可能**。

**control-glass（`9:22`–`10:03`）。** 这是她为 Cursor 建的第一批 skill 之一："glass" 是 agent window 的内部代号，其实就是 Cursor 的窗口。这个 skill 本身代码不复杂——她说"the code itself is not super interesting, your agent can very easily make one for you"——教 agent 怎么用 Chrome DevTools Protocol，或者 Apple 的工具去跑 simulator、抓 trace、做程序化控制（`9:43`–`10:03`）。

**feature map（`10:11`–`13:17`）。** skill 让 agent 能跑窗口、能抓 trace 之后，新问题出现了：agent 根本不知道窗口里有什么。有人说"左边栏卡了"或"右边的 PR tab 不工作"，agent 就开始乱翻代码：这个功能在哪？UI 上怎么点进去？她本地跑 skill，dev build 起来了，但 agent"turns around, I just try to click here"，不会走到那些页面——体验很糟（`10:43`–`11:17`）。

于是有了 skill 里一个特殊的文件：**feature map**，教 agent 怎么到达每一个功能（`11:26`–`11:32`）。在 pstack 的 "create verification skill" 里，它会自动探索代码、生成初始 feature map（`11:32`–`12:02`）。它的威力在报告质量很差的时候才显出来：团队有个 Slack 频道收 agent window 和 Grok Bot 的反馈，经常只有一张截图加三个问号（`12:16`–`12:35`）。没有 feature map，agent 毫无线索；有了它，agent 知道怎么导航到对应功能。地图的颗粒度包括：从用户视角看的 sidebar 及其子功能、所有键盘快捷键、甚至用来通过 CDP 选中元素的 DOM 属性（`12:47`–`13:17`）。pstack 里同时有 **create verification skill** 和 **maintain verification skill**，后者负责让地图保持最新（`13:17`–`13:25`）。

<details markdown="1">
<summary>English · Section 2.1</summary>

**Definition (`6:03`–`6:41`).** Asked what skill matters most with agents, she says **verification**: "the ability for an agent to actually run the code, or take CPU traces, or heap snapshots, or open an iOS simulator … however your application is exposed to your users … run it for real and actually test and verify it works, because that's the thing that really closes the loop." With a careful boundary (`6:41`–`6:53`): verification does not guarantee *good* code; it lets the agent write *correct* code, a huge step toward trust.

**Week-one story (`7:23`–`9:22`).** Pulled onto agent window (a React app) a week before launch with no skills, she opened DevTools, took a trace, stared at a flame graph in her first week on the codebase. The agent had no idea either: she screenshotted the tree and downloaded traces; it confidently blamed a cause that was not the real one (`8:25`–`8:39`). The key line (`8:46`–`8:57`): "If you don't have a verification skill, you are the verifier. You're the bottleneck." The loop is manual — ask, wait, open the dev build, copy-paste screenshots or console errors back (`9:01`–`9:21`) — so parallelization is impossible.

**control-glass (`9:22`–`10:03`).** "Glass" is the internal codename for the agents window (Cursor). The skill's code is not interesting — "your agent can very easily make one for you" — it teaches the agent to use Chrome DevTools Protocol or Apple's simulator utilities, take traces, and drive programmatic control.

**Feature map (`10:11`–`13:17`).** Running the window was not enough: the agent had no idea what was in it. A report like "the left sidebar is laggy" or "the PR tab is not working" made it flail, look up code, and fail to reach the UI; it would spawn the dev build and "just try to click here" (`10:43`–`11:17`). So the skill gained a **feature map** (`11:26`–`11:32`); pstack's *create verification skill* explores the code and builds an initial one (`11:32`–`12:02`). It matters most for low-quality reports — an internal Slack feedback channel often gets a screenshot and "???" (`12:16`–`12:35`). The map covers sidebar sub-features from the user's point of view, keyboard shortcuts, and DOM attributes used for CDP selection (`12:47`–`13:17`). pstack also ships a *maintain verification skill* (`13:17`–`13:25`).

</details>

### 2.2 pstack：从挑刺到 skill（`13:41`–`17:06`）

**pstack 的由来（`13:41`–`14:25`）。** 名字是 potato stack（她的 handle 是 poteto），拿 YC 的 Garry Tan 的 GStack 开玩笑（"we share the last name, no relations"），内容则完全按她自己的工程实践裁剪。她说自己**从来没打算做 pstack**（`14:25`–`14:30`）：一开始只是一堆 skill——先是 control-glass，然后是另一个从观察 agent 里长出来的 skill（字幕里名字听不真切）。

**发现幻觉的那天（`14:42`–`15:20`）。** 早期爬信任阶梯时，她几乎全程在循环里，对 agent 挑刺到极致：这个功能坏了、这里有 bug、为什么不行？agent 很常见地自信回答"一定是这个"。她于是去看了实际的 tool calls，发现它**根本没有读那段受影响代码**。她当时的反应是（`15:16`–`15:20`）："I can't trust this agent anymore"——它完全在幻觉。

**怎么把它教出来（`15:33`–`16:32`）。** 她的管理类比又回来了：想像你团队里有个很能写代码但没有业务上下文的工程师，刚入职五秒——你怎么让他变有效？通过 skill。skill 本身"just markdown"（`16:01`），但编码了大量信息和指令。有个说法她很认同（`16:08`–`16:32`）：skill 是把 agent "pull to a different latent space"——LLM 预测下一个 token，你给它高质量的 token，它就能在更聪明的空间里做模式匹配。

**增量构建（`16:40`–`17:06`）。** pstack 是极增量地长出来的：先观察 agent 的各类失败模式；每次看到一个就"make that a skill"——"stop hallucinating, actually go and search up look up the code, use a lot of sub agents, and yeah stop guessing." 这句几乎就是她的规则模板。

<details markdown="1">
<summary>English · Section 2.2</summary>

**Origin (`13:41`–`14:25`).** The name is potato stack, a joke on Garry Tan's GStack ("we share the last name, no relations"), tailored to her own practices. She never set out to build pstack (`14:25`–`14:30`): it began with a bunch of skills — control-glass first, then another that came from watching agents (name garbled in captions).

**Catching the hallucination (`14:42`–`15:20`).** Early on she nitpicked agents to an extreme: this feature broke, here is a bug report, why isn't it working? The agent would confidently state "it has to be this thing." Looking at the actual tool calls, she noticed it was not reading the code she expected: "I can't trust this agent anymore."

**Teaching it (`15:33`–`16:32`).** The management analogy returns: a great coder with no business context who onboarded five seconds ago — you teach them through a skill. A skill is "just markdown" (`16:01`) that encodes a lot of instructions; the Twitter phrasing she likes is that it pulls the agent to a different latent space — LLMs predict the next token, and high-quality tokens let them pattern-match in a smarter space.

**Built incrementally (`16:40`–`17:06`).** Observe failure modes; every time one shows up, "make that a skill": "stop hallucinating, actually go and search up look up the code, use a lot of sub agents, and yeah stop guessing."

</details>

### 2.3 evals：skill 的单元测试、判官与爬山（`17:49`–`22:30`）

观众问了两个连在一起的问题（`17:06`–`17:32`）：产品一直在变，怎么维护 skill？怎么知道你的 verification 足够好、可以信任它的输出？她先回答第一个。

**定义（`17:49`–`18:08`）。** 她对 eval 的心智模型是"a unit test for an agent"。不需要专门框架，按你想做到多科学、多严格自己搭就行。

**Eval playbook（`18:36`–`19:32`）。** pstack 在 "potato mode" 下提供 eval playbook，相当严格。机制是：spawn 很多 sub-agent；一个 coordinator agent 先为"这个 skill 应该做到什么"写一份 rubric；然后 spawn 一批 sub-agent 去跑。关键细节是**目录伪装**：

> "It creates individual directories for them, which are cleverly named to not let the sub-agent know that it's being evaluated, because agents can actually tell, and when they do, they change their behavior."

结果就是验证"这个 skill 改动之后是否真的做到了我以为它做的事"（`19:32`）。

**跨模型矩阵（`19:38`–`20:08`）。** Cursor 支持很多模型，所以同一个 skill 可以在多模型上跑 eval，看矩阵上的表现，特别是你实际用的那几个。她每次改 skill 都会跑一次 eval playbook。

**维护需要 taste（`20:08`–`21:10`）。** 她说维护 skill 其实很难，需要很多 taste 和观察，要做一个很好的 "backseat driver"：像结对编程时看同事写代码一样，别当被动旁观者，在早期建 skill 阶段就要坐在驾驶位——**打开所有 tool calls、读代码、读 agent 的思考块**，看它在哪里失败，然后为那个失败建 skill（`20:41`–`21:10`）。

**爬山与 judge（`21:16`–`22:30`）。** eval 可以产生分数，coordinator 打分之外，还可以用一个**不同模型的 judge agent** 交叉检查，避免打分模型有偏（`21:36`–`21:48`）。然后可以用 Cursor 的 `/loop`："keep looping on this eval until everything is 10 out of 10"（`21:53`–`21:59`）。她验证 control skill 用的也是同一套，过程相当 hands-off，随着时间变得很好；但一开始并不顺，需要大量迭代（`22:06`–`22:23`）。

<details markdown="1">
<summary>English · Section 2.3</summary>

Two linked audience questions (`17:06`–`17:32`): how do you maintain skills as the product changes, and how do you know verification is good enough to trust?

**Definition (`17:49`–`18:08`).** An eval is "a unit test for an agent." You don't need a special framework; rigor is up to you.

**Eval playbook (`18:36`–`19:32`).** pstack ships a fairly rigorous eval playbook under "potato mode": spawn many sub-agents, have a coordinator agent write a rubric for what the skill should do, then spawn sub-agents to execute it. The key detail is disguise: "individual directories for them, cleverly named to not let the sub-agent know that it's being evaluated, because agents can actually tell, and when they do, they change their behavior." The point is to test whether the skill does what she thinks it does.

**Model matrix (`19:38`–`20:08`).** Cursor supports many models, so evaluate a skill across models, especially the ones you use; she runs the playbook every time she changes a skill.

**Maintenance needs taste (`20:08`–`21:10`).** Maintaining skills is hard and requires taste and observation; be a good backseat driver. As in pair programming, don't be a passive observer — sit in the driver seat early, open all tool calls, read the code and the agent's thinking blocks to see where it fails, then build a skill for that.

**Hill-climbing and judges (`21:16`–`22:30`).** Evals produce a score from the coordinator, and a judge agent of a different model cross-checks for bias (`21:36`–`21:48`). Cursor's `/loop` keeps iterating: "keep looping on this eval until everything is 10 out of 10" (`21:53`–`21:59`). She verified the control skill the same way — fairly hands-off over time, but not smooth at the start and requiring a lot of iteration.

</details>

### 2.4 主厨类比：工程师的工作是设计厨房（`22:38`–`23:14`）

她喜欢的另一个类比是餐厅：你现在更像 head chef，不再自己煮所有菜；你有 line cooks、sous chef、各个 station。**你的工作是设计环境**：搭厨房、给不同的人派任务（`22:51`–`23:06`）。这段话后来在 Dune 那一节变成具体形态：你不是替每个 line cook 切菜，而是让最不聪明的 agent 也能做出好菜。

<details markdown="1">
<summary>English · Section 2.4</summary>

Her other analogy is a restaurant: you are now the head chef, no longer cooking all the food yourself. You have line cooks, a sous chef, stations. **Your job is to design the environment** — set up the kitchen and hand tasks to different people (`22:51`–`23:06`). This becomes concrete in the Dune section: not chopping for every line cook, but making the kitchen work even for the dumbest agent.

</details>

### 2.5 本地 → 云 → 外循环：先观察，再并行（`23:26`–`29:20`）

观众追问：建 verification 系统应该从哪开始？是在隔离的 worktree 里配 sub-agent 和 reviewer，还是放在云端（`23:26`–`23:52`）？

**先在本地（`23:58`–`24:35`）。** 她的回答是 start local，因为你能观察：让 agent 把应用跑起来——不管它是 CLI、桌面应用还是别的——看 agent 怎么与应用交互、调用哪些 API 来和它交互。

**云的杠杆（`24:35`–`25:09`）。** 但她个人几乎 all in on cloud agents，因为非常强：只要花一点时间把环境（control skills / verification skills）搭好，回报巨大；收益不只是让单个工程师变好，而是把整个团队、整个公司抬上去，因为你才可以开始想 automations。

**Benny 的例子（`25:17`–`26:29`）。** 她讲了很多的一个云 agent 叫 Benny：它接住所有 bug 报告，自动跑到云上，打开自己的云桌面，**在自己电脑里跑 Cursor**，用同一套 control skills 去与应用交互、尝试复现 bug 或用户报告。她展示的例子是：Benny 复现了 bug，但发现它**已经被 main 修掉了**——于是确认问题已修，只需要再发一个 Cursor build（`25:49`–`26:12`）。不用她自己花一小时去弄"这到底修没修"，团队和公司都受益。

**不要跳级（`26:40`–`27:02`）。** 她明确警告：如果你还在"不信任"的区域，不要跳到"我现在要 spawn 几百几千个云 agent"，那只会浪费大量 token，而且非常贵。

**总结那条路（`27:02`–`29:20`）。** 提问者复述：先 verification，确认 agent 至少产出正确的代码（好不好是另一个问题，看 stack trace、看应用里的真实行为）；本地信任之后，再扩展到云上，让更多 agent 自己接信号——bug 报告、CI、issue——解决问题、给出 PR；最后一步也许才是 auto-merge（"那可能不是每个人现在的位置"），然后在 main 上 review。她说 exactly，并说这就是她画那条曲线的原因：从几乎用不了一两个 agent、每件事都盯着，到现在的状态；**没有捷径**，因为这是你对 agent 的个人信任度，靠 taste 和判断建立。 plugs 像 pstack 能帮你加快，但不要盲信她；可以 fork pstack、改成自己的、改进 skill。每个人对工程的标准不同，把标准编码进 skill 并验证 agent 真的做到，才能爬上曲线、开始自动化（`28:57`–`29:20`）。

<details markdown="1">
<summary>English · Section 2.5</summary>

An audience question (`23:26`–`23:52`): where do you start building a verification system — isolated worktrees with sub-agents and a reviewer, or the cloud?

**Start local (`23:58`–`24:35`).** Because you can observe. Have the agent bring up the app — CLI, desktop, whatever — and watch how it interacts and which APIs it calls.

**The cloud lever (`24:35`–`25:09`).** She is mostly all-in on cloud agents: a little setup time for control/verification skills pays huge dividends, and levels up the whole team and company, not just one engineer; only then can you think about automations.

**Benny (`25:17`–`26:29`).** A cloud agent that takes every bug report, goes off to the cloud, opens its desktop, runs Cursor on its own machine, and uses the same control skills to reproduce the bug or user report. In her example it reproduced the bug and found it already fixed on main — so just release another build (`25:49`–`26:12`), saving an hour of investigating. Everyone on the team and company benefits.

**Don't skip levels (`26:40`–`27:02`).** If you're still in the low-trust zone, don't jump to spawning hundreds or thousands of cloud agents: you'll waste a lot of tokens and it will be extremely expensive.

**The path (`27:02`–`29:20`).** Verification first, so the agent at least writes correct code; once you trust it locally, scale to the cloud, let agents consume signals (bug reports, CI, issues), solve them and give you PRs; maybe the last step is auto-merging and reviewing on main. There is no shortcut — it is your personal level of trust, built with taste and judgment. Tools like pstack help you get up to speed, but she warns against blind trust: fork pstack and make it your own. Encode your standards into skills, verify the agent actually follows them, and you can ascend the curve and automate.

</details>

### 2.6 重构：绿地风险、人类 slop 与 600 个 PR（`29:30`–`35:19`）

**改写是不是好主意（`29:30`–`30:29`）。** 她说这是行业里最有争议的话题之一：工程师（尤其新人）看到 codebase 很容易想"谁写的这堆垃圾，我要重写"。以前大家会劝你别重写，但她要论证值得考虑——**看情况**：brownfield 应用其实处境不错，特别是已经搭得好的。

**"大厂问题现在成了所有人的问题"（`30:29`–`31:06`）。** 她在 Meta 的经历：巨型 monorepo、成千上万工程师、很多很强的工程师，但你会惊讶于代码质量其实并不好。她的玩笑是："Before AI slop, we had human slop."

**大厂基础设施是为"最不聪明的工程师"设计的（`31:06`–`31:59`）。** 她说（自己都觉得这话说出来不好听）大厂 infra 本质上是为团队里能力最弱的工程师兜底：框架、约定、护栏、限制凭据，免得实习生把生产数据库删了。**如果你已经有这种级别的基础设施，agent 其实已经能做得不错**，因为护栏本来就在，你还可以继续加。

**绿地是最大风险（`31:59`–`32:37`）。** 但也可能是最大机会：vibe-code 一个 prototype（像 Grok Bot 那样，"spun up very quickly"）时，人根本不读代码。她最近发过一条关于 "organic architecture" 的推（`32:43`–`33:01`）——**完全 vibe-code 的应用没有任何护栏**：你给 agent 一个任务，它会用最方便的方法解决；久而久之 codebase 螺旋失控，你不理解它，agent "理解" 的也是他们为捷径优化的东西，你会一直为这个应用吃苦头（`33:01`–`33:40`）。

**强约束与 600 个 PR（`33:40`–`35:19`）。** 所以一开始就要强约束。当 codebase 可信、护栏真的在帮 agent 写好代码时，你才能进入曲线的这一段：她今天醒来有 20 个 PR 被 agent 合并，因为昨天她算了一下，重构整个 Grok Bot 到新架构**投入了 600 多个 PR**（`34:00`–`34:23`）。她说"我已经真的不再看代码了"——不是卖 token，而是到这步花了大量工作与 token（`34:23`–`34:40`）。好处也不只属于她：设计师、产品经理、甚至 GTM 都能给 Grok Bot 加功能（`34:45`–`35:03`）；她不用半夜担心有人合了一个性能回归，因为有一堆 constraints 和 CI——"it's actually very annoying to write code in Grok Bot, but agents absorb all of that annoyance"（`35:03`–`35:19`）。

<details markdown="1">
<summary>English · Section 2.6</summary>

**Rewriting (`29:30`–`30:29`).** One of the most controversial topics: engineers, especially new joiners, look at a codebase and want to rewrite it. People used to discourage it; she makes a case that it depends — brownfield apps are often in good shape, especially if already well set up.

**Human slop (`30:29`–`31:06`).** At Meta: giant monorepo, tens of thousands of engineers, many great engineers, yet code quality surprisingly not that good. Her joke: "Before AI slop, we had human slop."

**Big-tech infra is built for the least capable engineer (`31:06`–`31:59`).** Frameworks, conventions, guardrails, restricted credentials so an intern cannot wipe the production database. If you already have that level of infrastructure, agents can already do a solid job; you can add more guardrails.

**Greenfield is the biggest risk (`31:59`–`32:37`).** And the biggest opportunity: prototypes get vibe-coded quickly — Grok Bot was spun up fast and humans were not reading the code. Her "organic architecture" tweet (`32:43`–`33:01`): a fully vibe-coded app has no guardrails, so agents solve tasks in whatever way is most convenient; over time the codebase spirals, you don't understand it, and it is optimised for shortcuts (`33:01`–`33:40`).

**Strong constraints and 600 PRs (`33:40`–`35:19`).** Start with strong constraints. That morning she woke up to 20 PRs merged by agents; she calculated the day before that refactoring all of Grok Bot to the new architecture took **over 600 PRs** (`34:00`–`34:23`). "I really don't look at the code anymore" — not a sales pitch, it took a lot of work and tokens to get there (`34:23`–`34:40`). It also empowers designers, PMs and even GTM people to add features (`34:45`–`35:03`), and she no longer worries at night about someone merging a performance regression: there are tons of constraints and CI — "it's actually very annoying to write code in Grok Bot, but agents absorb all of that annoyance" (`35:03`–`35:19`).

</details>

### 2.7 PR 大小与 git 历史（`35:27`–`37:38`）

观众问 PR 平均多大、CI 有多严。她说不知道平均值，也没有硬性上限：PR 可以从 50 行到上千行（`36:33`–`36:52`）。但她**鼓励 agent 把工作拆成多个 PR**（`36:55`–`36:59`），理由不是审核，而是上下文与可回退性：

- git history 是非常丰富的上下文来源（`37:08`–`37:13`）；
- 每个 PR 原子地描述一件小事，出了问题容易 revert、容易知道是哪一个（`37:19`–`37:30`）；
- 而不是"一个 40,000 行的 PR，谁知道里面进了什么"（`37:30`–`37:38`）。

<details markdown="1">
<summary>English · Section 2.7</summary>

Asked about average PR size and CI strictness: she doesn't know an average and there is no hard cap — PRs range from 50 to a thousand lines (`36:33`–`36:52`). But she encourages agents to split work into multiple PRs (`36:55`–`36:59`), for context and revertability rather than review: git history is a rich source of context (`37:08`–`37:13`); each PR atomically describes a small piece, making it easy to revert and locate a bug (`37:19`–`37:30`); not "a 40,000-line PR where who knows what landed" (`37:30`–`37:38`).

</details>

### 2.8 Dune 与分层约束：能写进 CI 的，别留在评审里（`37:46`–`47:02`）

**"CI 看起来挺烦的，因为什么都有检查"（`37:58`–`38:13`）。** Grok Bot 用的架构代号 Dune，她的描述是"Next.js for Electron apps, designed for agents to write"（`38:26`–`38:45`）。

**禁令一：`useEffect`（`38:18`–`38:51`）。** React 里最大的 foot gun 之一，Dune / Grok Bot 直接禁用，CI 会失败并"yell at you"。

**禁令二：代码注释（`38:56`–`39:43`）。** 她注意 99% 的情况下 agent 写的注释是在讲某段历史、对代码完全无关——比如把"Lauren said you should never do this"写进注释里（她当时的原意只是"这个 PR 这处写得烂，改掉"，不是持久全局规则）。结论很粗但有效：**"We just ban everything, everything you can imagine like the agents are bad at, we ban."**

**Electron 进程隔离的故事（`39:43`–`41:23`）。** agent window 的性能问题一直修不完：PR 太多，任何一个都可能回归性能 / 稳定性 / 可靠性；agent window 还没用上新架构（她打算把经验带回去重构）。根源是进程隔离做得差：Electron 有渲染 UI 的 renderer thread，也有可以跑非阻塞代码的 main thread；经常有代码被意外拉进 renderer thread，于是和渲染抢资源。想要 60fps，每帧只有 16 毫秒预算；一旦带进计算重或 IO 多的东西，就掉帧、long tasks 超过 16ms、界面卡顿（`40:47`–`41:23`）。

这些在 Electron 里学到的模式被编码进框架，变成**硬失败**（`41:28`–`41:54`）：目录有 `electron-main` 和 `electron-renderer`，CI 有一个 import 检查，读依赖图确保不会跨目录 import；此外还有 Bugbot（跑在 CI 上的 code review 工具）和到处都是的 `AGENTS.md`。

**分层：最强的是代码库本身（`42:10`–`44:53`）。**

1. **架构严格 + 约定化**是最强的执行层，因为"agents just love to copy existing patterns"（`42:16`–`42:33`）。Grok Bot 用 `feature`、`entry point`、`transcript card` 这些"名词"，创建方式很固定；一个 feature 全部收在一个目录里（`42:39`–`42:50`），80% 的工作只在这个目录即可完成（`43:02`–`43:17`），"designed for the dumbest agent"；她的原则是 **"the shortest path is the best path"**——agent 爱走捷径，那就把捷径变成最佳路径（`43:29`–`43:47`）。
2. **静态分析 / 依赖方向 / 禁止 import 的检查**（`44:18`–`44:25`）。
3. **硬的**：CI checks、lints（针对观察到的坏模式）、compiler diagnostics——`these two actually make CI red`（`44:31`–`44:39`）。
4. **软的**：rules、Bugbot（字幕里也作 bug bot）、skills、`AGENTS.md`——agent 仍然会忘、不会稳定执行（`44:39`–`45:02`）。

她的结论很重（`45:08`–`45:24`）：如果只有 rules、Bugbot、skills、style guide，**"it's only a matter of time before your codebase looks like complete trash"**。她推荐投资能强制的东西（`45:30`），并由此解释技术栈选择的重要性：Rust 又火起来，因为编译器严格、有 borrow checker；只要 agent 不写 unsafe block，代码编译通过就基本能信任，人（人类工程师）不再需要自己逐行检查（`45:37`–`46:18`）。

**退出 code review land（`46:27`–`47:02`）。** 最差的位置是靠人读代码来执行所有不变量：每次你不得不说"这里不应该这样写"，就该把它当成 code smell / 反模式——**"Instead of me commenting on the PR, how do I turn this into a hard rule? How do I turn this into a lint rule? How do I turn this into a CI failure? Or how do I even categorically eliminate this problem entirely?"**

<details markdown="1">
<summary>English · Section 2.8</summary>

**"The CI looks pretty annoying because there's checks for everything" (`37:58`–`38:13`).** Dune is the codename for Grok Bot's architecture — "Next.js for Electron apps, designed for agents to write" (`38:26`–`38:45`).

**Ban one: `useEffect` (`38:18`–`38:51`).** One of React's biggest foot guns; banned in Dune and Grok Bot; CI fails and yells.

**Ban two: code comments (`38:56`–`39:43`).** 99% of comments agents write describe some irrelevant history — e.g. "Lauren said you should never do this", when she only meant this PR's change was bad, not a durable global rule. Her blunt conclusion: "We just ban everything, everything you can imagine like the agents are bad at, we ban."

**Electron process isolation (`39:43`–`41:23`).** The agents window keeps regressing because so many PRs merge and any one can regress performance, stability or reliability; it does not yet use the new architecture (she plans to bring the learnings back and refactor). Poor isolation between Electron's renderer thread (renders UI) and main thread means code gets pulled onto the renderer thread. At 60fps each frame has 16ms; heavy compute or IO causes jank, dropped frames, long tasks over 16ms (`40:47`–`41:23`).

Those patterns are encoded into the framework as **hard failures** (`41:28`–`41:54`): `electron-main` and `electron-renderer` directories plus a CI import check over the dependency graph; Bugbot runs as a code-review tool on CI; `AGENTS.md` is everywhere.

**Layers (`42:10`–`44:53`).** The strongest enforcement is a strict codebase architecture with conventional feature construction ("agents just love to copy existing patterns", `42:16`–`42:33`): nouns like feature, entry point, transcript card; a feature lives in a single directory (`42:39`–`42:50`), covering 80% of work (`43:02`–`43:17`), "designed for the dumbest agent"; her principle: "the shortest path is the best path" — agents take shortcuts, so make the shortcut the best path (`43:29`–`43:47`). Then: static analysis / blocked import dependencies (`44:18`–`44:25`); hard constraints — CI checks, lints for observed bad patterns, compiler diagnostics, which turn CI red (`44:31`–`44:39`); soft constraints — rules, Bugbot, skills, `AGENTS.md`, which agents can forget or apply inconsistently (`44:39`–`45:02`). Her verdict: with only soft layers, "it's only a matter of time before your codebase looks like complete trash" (`45:08`–`45:24`). Hence language choice matters: Rust is popular again because the compiler is strict and the borrow checker enforces so much; if agents don't write unsafe blocks, compiling code is probably good, and humans no longer check it themselves (`45:37`–`46:18`).

**Leaving code review land (`46:27`–`47:02`).** The worst place is enforcing invariants by a human reading code: every time you have to say "you should not do this", treat it as a smell — "Instead of me commenting on the PR, how do I turn this into a hard rule? How do I turn this into a lint rule? How do I turn this into a CI failure? Or how do I even categorically eliminate this problem entirely?"

</details>

### 2.9 ROI、token 与非工程角色（`47:44`–`54:56`）

**token 的问题（`47:44`–`48:14`）。** 有人问：这对没有无限 token 的普通团队现实吗？她先说明自己在 AI lab、确实有无限 token，所以不能说自己这套是每个人都该照搬的；但她认为不必破产也能走到这一步。

**ROI（`48:19`–`50:47`）。** 对工程负责人或创业公司来说，这是一笔 ROI 账：前期重构 codebase、加这些约束确实要花很多 token；但如果世界朝"agent 写所有代码"走，你想保持精简，不想变成 Meta 那种万人工程组织（规划、协调开销大）。她说 agent 真正的价值是**allow you to do things that you couldn't do before**——对她来说，那件事就是 solo 执行这种级别的约束：一个人做框架、重构、测试、验证，在 pre-agent 时代要花好几年，而她工资很高（`49:18`–`50:01`）。所以工程负责人要权衡：是雇一个人来做，还是花 token 搭出一个**连最不聪明的 agent 都能做好的 codebase**（`50:01`–`50:20`）；到那个点，连不那么"fable-size"的模型也能写出很好的代码；收益还包括让不熟悉 Grok Bot 的 PM、设计师、工程师都能可持续地贡献（`50:26`–`50:47`）。

**非工程角色（`52:26`–`54:56`）。** 最后有人问产品团队怎么跟上这么快的交付。她说这正是 Grok Bot 特别有用的地方：以前 Cursor 只有 agents window、CLI、IDE，都是 power-user 工具、为开发者设计，做知识工作体验不愉快（`52:52`–`53:23`）。Grok Bot 对非技术人像 iMessage；可以给 agent 起名字，像"每个 agent 是一个人"那样编排，比如每个账号一个 agent，或者 PM 让一个 agent 总结 Lauren 昨晚做了什么（`53:37`–`54:07`）。她说 PM 也在 ship code：常常是"这是我修的 bug，你看一下"，她看完觉得完美就 stamp 了（`54:12`–`54:22`）。她认为这证明 **Dune 架构撑住了**：严格约束让非工程专家也能高水平贡献，设计师和 PM 能直接 ship feature（`54:28`–`54:48`）。

<details markdown="1">
<summary>English · Section 2.9</summary>

**Token usage (`47:44`–`48:14`).** Asked whether this is realistic without unlimited tokens, she first notes she works at an AI lab with unlimited tokens, so she cannot say everyone should copy her setup; but she thinks it's possible to get there without breaking the bank.

**ROI (`48:19`–`50:47`).** For an engineering leader or startup, it's an ROI question: refactoring a codebase and adding constraints costs a lot of tokens upfront, but if agents end up writing all the code and you want to stay lean rather than become a 10,000-person org with planning overhead, it pays back. The real value of agents, she says, is "allow you to do things that you couldn't do before" — for her, solo-enforcing this level of constraints would have taken years and her salary is high (`49:18`–`50:01`). The trade-off is hiring someone versus spending tokens so that even the most naive agents do a good job (`50:01`–`50:20`); at that point even non-"fable-size" models write excellent code, and PMs, designers and engineers unfamiliar with Grok Bot can contribute sustainably (`50:26`–`50:47`).

**Non-engineering roles (`52:26`–`54:56`).** Asked how product teams keep up: before Grok Bot, Cursor/agents window/CLI/IDE were power-user, developer-centric tools; knowledge work was possible but not delightful (`52:52`–`53:23`). Grok Bot is accessible like iMessage: name your agents, orchestrate them naturally as people, one agent per account, a PM's agent summarising what Lauren did last night (`53:37`–`54:07`). PMs ship code too: "here's a bug I fixed, can you look at it" → she reviews and stamps it (`54:12`–`54:22`). That, she says, shows the Dune architecture is holding up: strict constraints let non-experts contribute at a high level, and designers and PMs ship features directly (`54:28`–`54:48`).

</details>

### 2.10 访谈机制一览

| 字幕时间 | 机制 | 对应四层 / 两轴 | 落地形态 |
| --- | --- | --- | --- |
| `0:00`–`1:20` | 结对而非外包思考；review/纠正反而更花时间；spec-first | 定位与成本 | 先问"这一步的验证是什么" |
| `1:34`–`4:12` | 管理类比、微观管理、信任曲线、20 个自动合并 PR | 信任阶梯 | 先建信任，再谈并行 |
| `6:03`–`6:41` | verification 定义：run / trace / snapshot / simulator | L3 sensor | 每个项目一条"跑真实应用"的命令 |
| `7:23`–`9:21` | 第一周 DevTools 故事；你是 verifier 和瓶颈 | L3 inferential | 把人工验收动作写成 skill |
| `9:22`–`13:25` | control-glass；feature map；create/maintain skill | L3 + L1 导航 | 入口地图 + CDP/模拟器操作说明 |
| `13:41`–`17:06` | pstack 由来；看 tool calls 抓幻觉；skill=markdown；增量补规则 | L4 → L2/L1 | 每条纠错立刻变成 skill 规则 |
| `17:49`–`22:30` | eval=单测；rubric；sub-agent 目录伪装；跨模型；judge；`/loop` 爬山；taste/观察 | 验证验证本身 | 给 skill 写 eval playbook |
| `22:38`–`23:14` | head chef：设计厨房而非切菜 | 角色转变 | 工程师的产出是环境 |
| `23:26`–`29:20` | 本地观察 → 云 agent（Benny）→ 外循环；不要从 1 跳到 100 | L1→L4→L5 | 先本地跑通，再上云、再 auto-merge |
| `29:30`–`35:19` | 绿地风险；人类 slop；600 PR 重构；不读代码；PM 也能改 | L1 结构前馈 | 一开始就上强约束 |
| `35:27`–`37:38` | PR 大小无硬上限但鼓励拆小；git history 是上下文 | 可回退性 | 一个 PR 一件事 |
| `37:46`–`47:02` | Dune：禁 `useEffect`、禁注释、Electron import 检查、16ms；硬 vs 软约束；Rust 编译器；退出 code review land | L1/L2 前馈 + 硬 sensor | 每条 review 评论 → CI/lint/不可能写出 |
| `47:44`–`54:56` | 前期 token 换精简团队；Dune 让 PM/设计师直接 ship | ROI 与非工程贡献 | 算一次性投入与团队杠杆 |

<details markdown="1">
<summary>English · The mechanisms at a glance</summary>

| Timestamp | Mechanism | Layer / axis | Artifact |
| --- | --- | --- | --- |
| `0:00`–`1:20` | Pair, don't outsource thinking; review costs more; spec-first | Positioning and cost | Ask "what is the verification for this step?" |
| `1:34`–`4:12` | Management analogy, micro-management, trust curve, 20 auto-merged PRs | Trust ladder | Trust first, parallelize later |
| `6:03`–`6:41` | Verification defined: run / trace / snapshot / simulator | L3 sensor | One "run the real app" command per project |
| `7:23`–`9:21` | Week-one DevTools story; you are the verifier and bottleneck | L3 inferential | Turn manual acceptance into a skill |
| `9:22`–`13:25` | control-glass; feature map; create/maintain skill | L3 + L1 navigation | Entry-point map plus CDP/simulator instructions |
| `13:41`–`17:06` | pstack origin; catching hallucination via tool calls; skill as markdown; incremental rules | L4 → L2/L1 | Turn every correction into a skill rule immediately |
| `17:49`–`22:30` | Eval as unit test; rubric; disguised sub-agent dirs; model matrix; judge; `/loop` hill-climb; taste/observation | Verifying the verifier | Write an eval playbook for every skill |
| `22:38`–`23:14` | Head chef: design the kitchen, don't chop | Role shift | An engineer's output is the environment |
| `23:26`–`29:20` | Local observation → cloud agents (Benny) → outer loop; don't jump from 1 to 100 | L1→L4→L5 | Local first, then cloud, then auto-merge |
| `29:30`–`35:19` | Greenfield risk; human slop; 600-PR refactor; not reading code; PMs can edit | L1 structural feedforward | Strong constraints from day one |
| `35:27`–`37:38` | No hard PR size cap but split work; git history as context | Revertability | One PR, one atomic change |
| `37:46`–`47:02` | Dune: ban `useEffect` and comments; Electron import check; 16ms; hard vs soft constraints; Rust compiler; leave code review land | L1/L2 feedforward + hard sensor | Every review comment → CI/lint/impossible to write |
| `47:44`–`54:56` | Upfront tokens buy a lean team; Dune lets PMs/designers ship | ROI and non-engineer contribution | Price the upfront investment and the team leverage |

</details>

## 三、我的 116 个会话：数据里的真实工作流

把 `~/.pi/agent/sessions` 里 2026-10-03 到 2026-12-30 的 Pi 会话跑一遍（脚本 `~/.pi/agent/scripts/pi-workflow-audit.py`），得到的是下面这张表：

| 指标 | 数值 |
| --- | --- |
| 会话数 | 116（10 月 48、11 月 32、12 月 36） |
| 用户发言 / assistant 文字回复 | 730 / 2,414 |
| 工具结果（toolResult） | 17,039；其中 `isError` 483（**2.83%**） |
| 单轮会话 | 26 / 116 |
| 每会话用户发言中位数 | 3 |
| 会话时长中位数 | 2.49 小时 |

按项目分（前 8，按用户发言数排序）：

| 项目 | 会话 | 用户发言 | 工具调用 |
| --- | --- | --- | --- |
| `src/em-listing` | 38 | **292** | 6,192 |
| `Github`（本博客） | 15 | 105 | 3,009 |
| `src/spiders-monorepo` | 12 | 58 | 1,624 |
| `~`（主目录） | 7 | 57 | 1,914 |
| `.config-nvim` | 3 | 46 | 1,328 |
| `src/em-ops` | 4 | 39 | 474 |
| `src/hebrew` | 5 | 28 | 259 |
| `src/chapel` | 6 | 26 | 61 |

### 3.1 人被叫回来的六种方式

在 730 条用户发言里做关键词统计（一条发言可能命中多个类别，所以是"信号次数"不是严格分类）：

| 人工介入信号 | 次数 | 说明 |
| --- | --- | --- |
| commit / push 请求 | **66**（其中原文 `commit and push` 31 次） | 任务做完，但不自动交付 |
| 拉取最新代码（`git pull` / 拉取最新） | **52** | 多会话/多机并发后的手工同步 |
| `continue` / `继续` | **30** | agent 中途停住，等下一句口令 |
| 纠错类（不对/错了/重新/失败/bug…） | **30** | 返工与重复纠错 |
| 明确要求测试/验证 | **17** | 验收动作主要发生在用户侧 |

会话的最后一句话更能说明问题：

- **19 个会话**以 `commit and push` / `commit` / 拉取最新收尾——活干完了，但还欠一次提交；
- **17 个会话**最后一条 assistant 文字消息以问号结尾；
- 在最后一条 assistant 回复里，出现「要我…」16 次、「需要我…」10 次、「Want me to…」8 次、「要不要…」2 次（关键词有重叠）——**24 个会话以"要不要我做下一步"结束**，其中 15 个同时是问号结尾；
- 只有 3 个会话以 `continue` / `继续` 作为最后一句。

<details markdown="1">
<summary>English · The 116-session dataset</summary>

Auditing `~/.pi/agent/sessions` from 2026-10-03 to 2026-12-30 (script: `~/.pi/agent/scripts/pi-workflow-audit.py`):

| Metric | Value |
| --- | --- |
| sessions | 116 (Oct 48, Nov 32, Dec 36) |
| user turns / assistant text replies | 730 / 2,414 |
| tool results | 17,039; 483 `isError` (**2.83%**) |
| single-turn sessions | 26 / 116 |
| median user turns per session | 3 |
| median session span | 2.49 hours |

Top projects by user turns: `src/em-listing` (38 sessions, 292 turns, 6,192 tool calls), this blog (15, 105, 3,009), `spiders-monorepo` (12, 58, 1,624), `~` (7, 57, 1,914), `.config-nvim` (3, 46, 1,328), `em-ops` (4, 39, 474), `hebrew` (5, 28, 259), `chapel` (6, 26, 61).

Human-intervention signals in user turns (keyword hits, not mutually exclusive): **66** commit/push asks (31 literally `commit and push`), **52** pull-latest asks, **30** continue/继续, **30** correction-ish turns, **17** explicit test/verify asks.

Session endings: **19** end with a commit/pull ask; **17** end with the assistant asking a question; **24** end with an offer ("Want me to… / 要我… / 需要我… / 要不要…"); only 3 end with `continue`.

</details>

### 3.2 三个错配

这些数字并不是"agent 不干活"——17,039 条工具结果说明它干得非常勤。问题出在三处错配：

1. **执行力很强，交付权为零**。agent 能把活干完、跑测试、写完文件，但默认不会 commit/push，也不会在 push 被拒后自己 rebase。于是用户成了"人肉 CI/CD 按钮"，把 66 次 commit/push、52 次 pull 当成了日常口令。
2. **验证被外包回人类**。整个 12 周里只有 17 条用户消息在说"测试/验证"，可验收和返工大量发生在人这边：特别在 `em-listing`（292 条用户发言，占 40%），用户反复纠正图片（19 次命中）、价格（13）、变体（7）、删除/下架（33）、额度等待（22）。这些不是"agent 不行"，而是**验收标准没有写成 agent 能自己跑的检查**。
3. **纠正留在会话里，而不是环境里**。45 条长期 memory 里只有 3 条 type 是 `mistake`，其他很多其实是伪装成 `convention` 的纠错结果（例如 memory `0039` 的 ibspot 定价与 QA 口径、memory `0045` 的图片风格与质检、memory `0026` 的 Git 并发提交约定）。但大多数单次纠错仍然只存在于当时那段对话里，下一个 session 又从零开始——这正是 Lauren Tan 说的"没有 build 出那个在 20:00 醒来的东西"（`0:42`–`1:20`）。

<details markdown="1">
<summary>English · Three mismatches</summary>

The agent is not idle — 17,039 tool results prove it works hard. Three mismatches explain the human time:

1. **High execution, zero delivery authority.** The agent finishes work, runs tests, writes files, but does not commit/push by default and does not rebase when push is rejected. The user becomes a human CI/CD button: 66 commit/push asks and 52 pull asks.
2. **Verification is outsourced back to the human.** Only 17 user messages mention test/verify in 12 weeks, while acceptance and rework happen on the user's side — especially in `em-listing` (292 user turns, 40% of all turns), where keyword hits cluster around images (19), pricing (13), variants (7), delete/delist (33), quota/waiting (22). This is not "the agent can't do it": the acceptance criteria were never converted into checks the agent can run.
3. **Corrections stay in the session, not in the environment.** Only 3 of 45 memory entries are typed `mistake`; many others are correction outcomes disguised as `convention` (`0039`, `0045`, `0026`). Most single corrections exist only in that conversation; the next session starts from zero — exactly "the thing that wakes up at 20:00" that the talk says to build (`0:42`–`1:20`).

</details>

## 四、瓶颈清单：按自动化收益排序，逐个给闭环

排序依据是三件事的乘积：**发生频率 × 每次消耗的时间 × 写成检查的难度倒数**。越靠前的环节，用户重复次数越多、越容易自动化。

### 4.1 ① 交付尾巴：commit / push / pull（收益最高）

**证据**：66 次 commit/push 请求（31 次是完整 `commit and push`）、52 次拉取最新、19 个会话以提交/拉取请求收尾。

**闭环**：

- **自主执行**：任务完成且有文件改动时，不看用户脸色，直接 `git status --short` → 只 add 本次任务的显式路径 → `git commit -m "type(scope): ..."` → `git push`。
- **结果验证**：提交前看一遍 diff（`git diff --cached --stat` + 关键 hunk）；推送后 `git status --short` 必须干净、`git log --oneline -1` 是新 commit、push 返回 0。
- **错误修复**：push 被拒（远端已前进）→ 若仓库有多会话并发，按 memory 0026 的做法在临时 worktree 里 rebase/merge 到最新 → 重新跑检查 → 再 push；绝不 force-push。
- **重新验证**：merge/rebase 后重新跑项目的验收命令（本博客是 `python3 tools/check_posts.py` + `bash tools/test.sh`）；确认提交范围没有夹带别的会话文件（`git show --stat`）。

**交给谁**：除"用户明确说先别提交"和破坏性 git 操作（force push、reset --hard）外，全部自主。

<details markdown="1">
<summary>English · ① Delivery tail: commit / push / pull</summary>

**Evidence:** 66 commit/push asks (31 literally `commit and push`), 52 pull asks, 19 sessions ending with a commit/pull request.

**Loop:** *execute* — when files changed, inspect `git status`, stage only explicit paths for this task, commit with Conventional Commit wording, push. *verify* — review the staged diff; after push confirm clean tree, new HEAD, exit 0. *repair* — on non-fast-forward, fetch and rebase/merge in a temporary worktree when sessions are concurrent (memory 0026), never force-push. *re-verify* — re-run the project's acceptance command after rebase/merge (here: `python3 tools/check_posts.py` + `bash tools/test.sh`) and confirm the commit contains only this task's files.

**Autonomy:** fully autonomous except when the user explicitly says not to commit, or for destructive git operations.

</details>

### 4.2 ② 不停下来问下一步：continue / "要我…吗"

**证据**：30 次 continue/继续；17 个会话最后一条 assistant 消息以问号结尾；24 个会话最后一句在提供下一步选项（要我/需要我/Want me to/要不要），其中 15 个与问号重叠。

**闭环**：

- **自主执行**：任务开始时先写下 3 件事——目标、可观测的验收标准、验证命令；然后一直做到验收通过或撞上真正的人类决策。中间不征求"要不要继续"。
- **结果验证**：验收标准必须是外部可检查的（文件存在、命令 exit 0、生成页面内容、截图、数据行数），而不是"我觉得做完了"。
- **错误修复**：失败就地重试（读报错 → 改 → 重跑）；同一问题连续失败 2–3 次或缺少权限/凭据时才停下来。
- **重新验证**：修完重跑完整验收集；如果接近上下文/轮次上限，写一份可续跑的 handoff（已改文件、已验证项、下一条精确命令、未完成标准），而不是问一句"要不要我继续"。

**交给谁**：任务内的实现顺序、验证方式、重试全部自主；只有范围/优先级/政策变化才需要人。

<details markdown="1">
<summary>English · ② Stop asking for the next step</summary>

**Evidence:** 30 continue asks; 17 sessions end with an assistant question; 24 end with an offer of next steps (15 overlap).

**Loop:** *execute* — state goal, observable acceptance criteria, and verification commands up front, then run to completion without asking permission mid-task. *verify* — acceptance must be externally checkable (files, exit code, rendered output, screenshots, row counts). *repair* — fix and retry locally; escalate only after 2–3 genuine failures or a real missing credential/access. *re-verify* — rerun the full acceptance set; near a turn/context limit, write a handoff (changed files, evidence, exact next command, remaining criteria) instead of asking "want me to continue?".

**Autonomy:** fully autonomous inside the task; human only for scope/priority/policy changes.

</details>

### 4.3 ③ 把验收搬回 agent：验证技能（hands & eyes）

**证据**：仅 17 条用户消息提到测试/验证；但验收与返工主要发生在用户侧，工具错误率却只有 2.83%——很多错误不是工具报的，是用户用眼睛看出来的。

**闭环**：

- **自主执行**：每个任务先写验证命令与证据形态（见 `autonomous-delivery` 的表格：代码→测试/lint/build；博客→`check_posts.py`+`test.sh`+读 `_site` 页面；UI→启动+截图+亲眼读图；数据→查询/抽样/不变量；运维→dry-run+健康检查+回滚）。
- **结果验证**：agent 自己跑命令、自己读输出/读图片，不把日志复制回来给用户看；每条结论都附上"命令 + 观察到的输出"。
- **错误修复**：验证失败就把它当 bug 修复，修到同一组验收全绿；不允许换一个更弱的标准宣称通过。
- **重新验证**：修完重跑全部验收项；如果无法验证（没有工具/权限），明确写出"未验证/阻塞"而不是模糊地说完成。

**交给谁**：验证执行与修复 100% 自主；只有主观审美与最终发布取舍留给人（见 §六）。

<details markdown="1">
<summary>English · ③ Move acceptance back to the agent</summary>

**Evidence:** only 17 user messages mention test/verify, yet acceptance and rework mostly happen on the user's side; tool error rate is just 2.83% — many defects are found by human eyes, not tool errors.

**Loop:** *execute* — define verification commands and evidence shape per task type (code → tests/lint/build; blog → `check_posts.py` + `test.sh` + inspect `_site`; UI → launch + screenshot + read the image; data → queries/spot checks/invariants; ops → dry-run + health check + rollback). *verify* — the agent runs the commands and reads the output/images itself, attaching command + observed result. *repair* — fix the failure until the same acceptance set is green; never substitute a weaker check. *re-verify* — rerun all acceptance items and state unverified/blocked items explicitly.

**Autonomy:** verification execution and repair are fully autonomous; only subjective taste and final publication tradeoffs stay human.

</details>

### 4.4 ④ 批处理 QA：em-listing（占全部用户发言的 40%）

**证据**：`src/em-listing` 38 个会话、292 条用户发言、6,192 次工具调用。用户发言里高频出现图片（19）、价格（13）、变体（7）、删除/下架（33）、额度/等待（22）等关键词；两条现成的 memory（`0039` 定价与 QA 口径、`0045` 图片风格与质检）本质上就是"人工 QA 检查表"。

**闭环**（以 ibspot 上架为例）：

- **自主执行**：把 URL/SKU 列表交给正常化脚本（去重、去非法链接、标注异常项）→ 逐产品跑阶段流程 → 写 `BATCH-STATUS.md`（每个 SKU 当前阶段/错误/下一步）。
- **结果验证**：对输出做**确定性检查**而不是靠人盯：定价公式（`(成本+17)/0.75` 向上取 `x.99`，成本 <$2.5 的例外）、划线价 1.3×、库存 50、每产品 8 张主图 + 每变体 1 张图、尺寸 1254×1254、图片哈希去重（防止错位/重复）、图内标签与变体规格一致、`suspicious=0`、后台字段/前台价格/面包屑复验。把能自动判的写脚本，判不了的生成拼版 `sheet.png` 让 agent 自己读图。
- **错误修复**：检查失败的条目自动进入重试队列（每项最多 2 次，换策略/重生成）；额度不足或 captcha 等外部阻塞写入状态文件并暂停该批次，而不是反复空跑。
- **重新验证**：重试后重新跑整套检查；只有通过全部检查的条目才进入下一阶段/上架；批次结束输出通过/失败/待人工的清单。

**交给谁**：流程、检查、重试、批次记录全部自主；只有品牌审美（"高级感"）、定价政策变更、要不要下架/删除某产品、额度与账号问题需要人决策。

<details markdown="1">
<summary>English · ④ Batch QA in em-listing (40% of user turns)</summary>

**Evidence:** 38 sessions, 292 user turns, 6,192 tool calls. Keyword hits: images 19, pricing 13, variants 7, delete/delist 33, quota/wait 22. Two memory entries (`0039`, `0045`) are effectively human QA checklists.

**Loop:** *execute* — normalize the URL/SKU list (dedupe, flag bad links), run per-product stages, maintain `BATCH-STATUS.md`. *verify* — deterministic checks: pricing formula (`(cost+17)/0.75` rounded up to `x.99`, the <$2.5 exception), strike price 1.3×, stock 50, 8 hero images + 1 image per variant, 1254×1254, hash dedupe against misplaced/repeated outputs, label-vs-variant match, `suspicious=0`, backend fields/front-end price/breadcrumb; build a contact sheet for the agent to inspect images itself. *repair* — failing items enter a retry queue (max 2 attempts); external blockers (quota, captcha) pause the batch with recorded state instead of burning attempts. *re-verify* — rerun the full check set after retries; only passing items advance; emit passed/failed/needs-human lists.

**Autonomy:** process, checks, retries, batch log autonomous; brand taste ("高级感"), pricing policy changes, delisting/deleting products, quota/account issues go to the human.

</details>

### 4.5 ⑤ 每次纠错都落成检查：从 memory 里的 `mistake` 说起

**证据**：45 条长期 memory 中只有 3 条 `mistake`，但大量旧错以 `convention` 存在（`0039` 定价/QA、`0045` 图片质检、`0026` 并发 git、`0034` expired 字段误清零）。凡是没有变成检查的纠错，下一个会话都可能再犯一次；`0034` 这种"缺一个 expired 字段导致万级 listing 误清零"的错，靠人记住是不可接受的。

**闭环**：

- **自主执行**：每次用户纠错或自己修掉一个 bug，立即问："这是一个什么类别的错？在哪一层能拦住它？"
- **结果验证**：优先写**确定性检查**：加单测/回归测试、lint/RuboCop 规则、schema 校验、preflight 脚本；写不出来时再落到 `AGENTS.md`/skill，并且给出能被 agent 读懂的报错文案。
- **错误修复**：把检查接进项目标准验证命令（例如 `tools/test.sh`、CI step、pre-commit），并用一个"曾经出错"的反例验证这个检查真的会红（mutation check）。
- **重新验证**：再跑一次正常用例确认不误报；任务结束用 `memory_summarize` 记下根因、修复和可复用规则。

**交给谁**：检查实现与接入全部自主；只有它涉及业务政策（比如哪类产品能卖）时才需人拍板。

<details markdown="1">
<summary>English · ⑤ Turn corrections into checks</summary>

**Evidence:** only 3 of 45 memory entries are `mistake`, while many past failures live as `convention` (`0039`, `0045`, `0026`, `0034`). Any correction that doesn't become a check can repeat in the next session; something like `0034` (ignoring the `expired` field causing mass zeroing of listings) cannot rely on human memory.

**Loop:** *execute* — on every correction or bug you just fixed, ask what class of error it is and which layer can catch it. *verify* — prefer deterministic checks: regression test, linter rule, schema validation, preflight script; if impossible, encode it in `AGENTS.md`/a skill with an error message the agent understands. *repair* — wire the check into the standard verification command/CI/pre-commit and prove it fails on the old bad case (mutation check). *re-verify* — confirm no false positives on a good case; record root cause, fix and reusable rule with `memory_summarize`.

**Autonomy:** implementation and wiring autonomous; only business-policy rules need a human decision.

</details>

### 4.6 ⑥ 跨会话并发与上下文：pull 与 worktree

**证据**：52 次拉取最新代码；116 个会话分布在 20 个项目目录；memory `0026` 已经记录过 `git commit --only`、临时 worktree rebase、`git ls-files -i -c --exclude-standard` 校验 ignore 规则等经验——说明这是反复出现的问题，而不是一次性事故。

**闭环**：

- **自主执行**：任务开始先看 `git status` 和 upstream 状态；若同仓库可能有其他会话并发写，明确声明本次会话的写范围，并在需要时创建临时 worktree 隔离；提交时用显式路径 + `git commit --only`。
- **结果验证**：提交后检查 `git show --stat` 只包含本会话文件；提交前对放宽 `.gitignore` 的仓库跑 `git ls-files -i -c --exclude-standard` 确认没有 tracked 文件被吞。
- **错误修复**：push 被拒 → 在临时 worktree 里 rebase 到最新 → 解决冲突（冲突语义不清时问人）→ 重跑验证 → 再 push。
- **重新验证**：合并后检查被影响的测试/构建与最终 diff；把新的仓库约定写入 memory/AGENTS。

**交给谁**：隔离、rebase、校验自主；当冲突需要业务判断（两边都改了同一语义）时请人决定。

<details markdown="1">
<summary>English · ⑥ Cross-session concurrency and context</summary>

**Evidence:** 52 pull-latest asks across 116 sessions in 20 project directories; memory `0026` already documents `git commit --only`, temporary-worktree rebases and ignore-rule verification.

**Loop:** *execute* — check git status/upstream first; declare this session's write scope; isolate with a temp worktree when another session may write concurrently; commit with explicit paths and `--only`. *verify* — confirm `git show --stat` contains only this session's files; after widening `.gitignore`, run `git ls-files -i -c --exclude-standard` to prove no tracked file was swallowed. *repair* — on rejected push rebase in a temp worktree, resolve conflicts (ask a human if semantics are unclear), rerun verification, push again. *re-verify* — run affected tests/build and inspect the final diff; write new repo conventions into memory/AGENTS.

**Autonomy:** isolation, rebase, and validation autonomous; conflicts requiring business judgment go to the human.

</details>

### 4.7 ⑦ 远端运维 / cron / 部署

**证据**：memory 里多个条目是"在 mongo VPS 上拉代码并测试能否上传"、"cron 验证"、"部署路径变更"这类任务（`0020`、`0031`、`0032`、`0035`）；用户发言里也有"帮我查看…以及测试我本地的配置是否可以 limit 10 个产品"、"给我命令，我需要手动测试"——说明目前运维闭环里还有人肉步骤。

**闭环**：

- **自主执行**：把 runbook 写成幂等脚本（环境检查 → dry-run → apply → healthcheck），SSH 执行前先检查代码版本/进程/磁盘/配置。
- **结果验证**：健康检查 + 数据抽样（行数、字段、最新时间戳）+ 关键路径回归（例如实际触发一次 `--limit 10`）。
- **错误修复**：失败时自动收集日志/退出码，回滚到上一个已知状态（脚本/快照/旧版本），再重试一次；不可逆操作（批量删除、prod 写入）必须停在人工确认。
- **重新验证**：修复/回滚后再次跑 healthcheck 与抽样，确认数据一致并记录变更。

**交给谁**：只读检查、dry-run、测试环境、可逆脚本自主；生产不可逆操作、凭据/权限、花钱需人确认。

<details markdown="1">
<summary>English · ⑦ Remote ops, cron, deploys</summary>

**Evidence:** multiple memory entries are about "pull code on the mongo VPS and test upload", cron verification, deploy path changes (`0020`, `0031`, `0032`, `0035`); user turns still include "give me the command, I'll test it manually".

**Loop:** *execute* — turn runbooks into idempotent scripts (env check → dry-run → apply → healthcheck) and check code version/process/disk/config before SSH work. *verify* — healthcheck + data sampling (rows, fields, timestamps) + a key-path regression (e.g. a real `--limit 10` run). *repair* — collect logs/exit codes, roll back to the last known state (script/snapshot/previous version), retry once; irreversible operations (bulk deletes, prod writes) stop for human confirmation. *re-verify* — rerun healthcheck + sampling after repair/rollback and record the change.

**Autonomy:** read-only checks, dry runs, staging and reversible scripts autonomous; irreversible prod actions, credentials, and spending need human confirmation.

</details>

### 4.8 ⑧ 数据入口归一化：URL / SKU 列表与批次状态

**证据**：大量用户消息本身就是任务数据：一条消息里十几个 AliExpress URL、CNDF SKU 列表、产品名清单；批次中途还会出现额度恢复/产品下架/补图之类的状态变化（`em-listing` 的 292 条发言里"删除/下架"33 次、"额度/等待"22 次）。目前这些靠人反复贴，agent 每次从头解析。

**闭环**：

- **自主执行**：把输入统一成结构化文件（`batch/inputs.jsonl`：source、URL/SKU、状态、备注），脚本负责去重、校验格式、记录异常；批次状态写 `BATCH-STATUS.md` 或 JSON，可断点续跑。
- **结果验证**：检查输入覆盖率（总数/有效/重复/异常）、每项状态是否合法、最终输出与输入集合一一对应。
- **错误修复**：格式错误的链接/查不到的 SKU 单独列出，不阻塞整批；额度/等待类暂停可自动检测并恢复（或到点重试）。
- **重新验证**：续跑前后对比数量与状态，确保没有漏项/重复；最终产物按输入项逐条报告。

**交给谁**：解析、校验、断点续跑自主；异常商品是否继续/跳过、链接对应的商品是否要卖，交给人。

<details markdown="1">
<summary>English · ⑧ Normalize repetitive data input</summary>

**Evidence:** many user messages are the payload: a dozen AliExpress URLs, CNDF SKU lists, product-name lists; batch state changes (quota restored, product delisted, missing photos) arrive as chat turns — 33 delete/delist and 22 quota/wait hits in em-listing's 292 turns.

**Loop:** *execute* — ingest into structured `batch/inputs.jsonl` (source, URL/SKU, status, notes), dedupe and validate with a script, keep resumable `BATCH-STATUS`. *verify* — coverage checks (total/valid/duplicates/invalid) and one-to-one input→output mapping. *repair* — isolate bad links/unknown SKUs instead of blocking the batch; auto-retry paused batches when a blocker clears. *re-verify* — compare counts/status before and after resume; report per input item.

**Autonomy:** parsing, validation, resume autonomous; whether an anomalous product should be listed or skipped goes to the human.

</details>

## 五、已经落地的机制：两个 Skill + 三个检查

上面每一条闭环，能通用的部分已经写成了本机 pi 的真实文件，不是文章里的伪代码。

### 5.1 新 Skill 1：`autonomous-delivery`

位置：`~/.pi/agent/skills/autonomous-delivery/SKILL.md`。它是通用交付闭环，规定：

1. 动手前写清 **Goal / Acceptance criteria / Verification commands / 是否属于人类决策**；
2. 中途**不许**用「Want me to…?」「要我…吗？」停下来，除非撞上人类决策清单或连续失败 2–3 次；接近上限写 handoff；
3. 验证按任务类型查表（代码、博客、UI、数据、运维、写作），结论必须带可复算证据；
4. 通过后**自动 commit + push**（显式路径；push 被拒则临时 worktree rebase → 重验 → 再 push；不 force-push）；
5. 每次纠错 → 确定性检查/CI/skill → 反例验证 → `memory_summarize`；
6. 人类决策清单（业务政策、主观审美、账号/花钱、不可逆生产操作、冲突需求、外部发布）；
7. 固定最终报告格式：做了什么、证据、改了哪些文件、commit/branch、未验证/阻塞。

<details markdown="1">
<summary>English · Skill 1: `autonomous-delivery`</summary>

`~/.pi/agent/skills/autonomous-delivery/SKILL.md` encodes the general loop: write goal/acceptance/verification commands/human-decision check before editing; never stop mid-task with "Want me to…?"; verify per task-type table with reproducible evidence; auto commit and push on green (explicit paths, temp-worktree rebase on non-fast-forward, never force-push); convert every correction into a deterministic check/skill/CI rule and prove it fails on the old case; escalate only the human-decision list; finish with a fixed evidence report (outcome, evidence, files, commit/branch, unverified/blocked).

</details>

### 5.2 新 Skill 2：`blog-post-delivery`

位置：`~/.pi/agent/skills/blog-post-delivery/SKILL.md`。把本博客的写作与交付约定一次性固化：

- 先读根 `AGENTS.md`、栏目注册表和 `docs/bilingual-post-template.md`；
- 视频类文章必须找到 primary source，记录 URL/日期/时长/字幕时间戳；访谈/演讲分析以原视频字幕为准，逐条标时间戳；
- 中文正文 + 每节 `<details markdown="1"><summary>English</summary>`；
- 引用源码必须 pin commit/tag，正文用 `` `path:line` ``，用 `tools/source_index.py --threshold 100 --write` 生成/更新源码索引；
- 验证必须依次通过：`python3 tools/check_posts.py` → `bundle exec jekyll b` → `bash tools/test.sh`，再抽查 `_site/`；
- 通过后自动提交推送，push 被拒时 rebase 后重验。

<details markdown="1">
<summary>English · Skill 2: `blog-post-delivery`</summary>

`~/.pi/agent/skills/blog-post-delivery/SKILL.md` captures this repo's rules: read AGENTS.md + column registry + template; for talk posts locate the primary source and record URL/date/duration/transcript timestamps, analyse from the original video's subtitles with a timestamp per claim; Chinese body with English `<details>` per section; pin source commits/tags, inline `path:line`, generate the source index; verify with `python3 tools/check_posts.py` → `bundle exec jekyll b` → `bash tools/test.sh` and spot-check `_site/`; auto commit/push after green.

</details>

### 5.3 自动检查 1：`tools/check_posts.py`（增量文章约定检查）

这个仓库原来只有构建 + html-proofer，它们能抓断链，抓不到"文章约定"——比如新文章忘了英文折叠、引用源码却没生成源码索引、或者把 permalink 钉在 `master`。`tools/check_posts.py` 补上这一层，并且采用 **ratchet（棘轮）模式**：默认只检查本次工作区改动的 `_posts/*.md`，历史文章不背债（`--all` 可以审计全仓，目前 237/287 通过，其余是历史遗留的未 pin 链接/旧 front matter）。

它检查四件事：

1. front matter 存在且包含 `title` / `date` / `categories` / `tags` / `description`（非空）；
2. 文件名日期与 front matter 的 `date` 一致；
3. 正文出现 `` `path:line` `` 引用时，必须有成对的 `<!-- source-index:begin/end -->`，且源码索引表覆盖每一条路径与行号；仓库里不得出现 `blob/master` / `blob/main` 的未钉版本链接；
4. 触及 `agent-engineering` 栏目的文章必须保留 `## TL;DR` 和英文 `<details markdown="1">` 折叠块。

接入方式：

- `tools/test.sh` 在 build 前运行 `python3 tools/check_posts.py`（本地改动即时拦截）；
- `.github/workflows/pages-deploy.yml` 在 build 前运行 `python3 tools/check_posts.py --changed-in HEAD`（push 时检查该 commit 触及的文章）。

<details markdown="1">
<summary>English · Automated check 1: `tools/check_posts.py`</summary>

Build + html-proofer catch broken links, not post conventions (missing English folds, citations without a source index, permalinks pinned to `master`). `tools/check_posts.py` adds them in ratchet mode: by default it checks only changed `_posts/*.md` in the working tree; `--all` audits the whole corpus (currently 237/287 pass; the rest are legacy unpinned links/old front matter).

It enforces: required non-empty front matter fields; filename date equals front matter date; any `` `path:line` `` citation needs paired source-index markers with every path/range covered and no `blob/master|main` links; touched `agent-engineering` posts keep `## TL;DR` and an English `<details markdown="1">` fold.

Wired into `tools/test.sh` (working tree changes) and `.github/workflows/pages-deploy.yml` (`--changed-in HEAD`).

</details>

### 5.4 自动检查 2：`~/.pi/agent/scripts/pi-workflow-audit.py`

把这次会话审计变成可复算的脚本：读 `~/.pi/agent/sessions/**/*.jsonl`（只读），输出会话数、用户/助手消息数、工具结果与错误率、单轮会话数、会话时长中位数、月度/项目分布、commit/push/pull/continue/纠错/验证信号，以及"会话最后一句话"统计。支持 `--since YYYY-MM-DD` 与 `--json`，用于每月复跑看指标有没有真的下降。

<details markdown="1">
<summary>English · Automated check 2: `pi-workflow-audit.py`</summary>

`~/.pi/agent/scripts/pi-workflow-audit.py` makes the audit reproducible: read-only parse of `~/.pi/agent/sessions/**/*.jsonl`, reporting sessions, user/assistant turns, tool results and error rate, single-turn sessions, median span, monthly/project distribution, commit/push/pull/continue/correction/verify signals, and last-message statistics. Supports `--since` and `--json` for a monthly check of whether the numbers actually move.

</details>

### 5.5 自动检查 3：写进流程的验收命令

除了上面两个新脚本，最重要的自动检查其实是各项目已有的验收入口——只是以前要靠人记得跑：本博客的 `bash tools/test.sh`（内部是 `bundle exec jekyll b` + html-proofer，现在再加上 `check_posts.py`）、em-listing/spiders 的测试与 `--limit 10` 冒烟、运维脚本的 dry-run/healthcheck。`autonomous-delivery` 把它们写成契约里的必跑项：**没跑等于没做完**。

<details markdown="1">
<summary>English · Automated check 3: existing verification commands as contract</summary>

The most important sensors are the project's own gates — `bash tools/test.sh` (Jekyll build + html-proofer) here, unit tests and `--limit 10` smoke runs in em-listing/spiders, dry-run/healthcheck for ops scripts. They failed to run consistently because they relied on human memory; `autonomous-delivery` makes them mandatory contract items: **not run = not done**.

</details>

## 六、自主与人类决策的边界

Lauren Tan 的信任阶梯不是"把人删掉"，而是"把人的输入导到最要紧的地方"（`[Guides 与 Sensors](/posts/agent-harness-guides-sensors/)` 的结论）。落到我的工作流，边界是这三档：

| 档位 | 任务 | 处理方式 |
| --- | --- | --- |
| **完全自主** | 读代码/搜索、实现功能、重构、写/跑测试、构建、修构建、生成/更新源码索引、写/改文章草稿、格式化、生成图、批处理预检、重启/健康检查、dry-run、**commit + push**、写 memory、生成批次状态 | 直接做完并带证据交付，不问 |
| **确认后执行** | 生产环境写入/删除、批量下架/改价、写 cron 变更、跨仓库批量改动、重写大量既有内容、改站点全局配置 | 先给 dry-run/影响面，再用 `ask_question` 确认 |
| **必须人决策** | 定价与业务政策、选品/上下架决策、品牌审美与最终文案口径、账号登录/额度/花钱、权限与安全边界、矛盾需求或范围优先级、对外发布/PR | 用 `ask_question` 给 2–6 个选项，人拍板 |

判断原则可以压缩成一句：**本地、可逆、便宜的 → 直接做；外部、不可逆、花钱或承担品牌/政策后果的 → 问人**。至于"这次实现得好不好"——如果它能写成测试、lint、构建、检查，就不该再占用人；这正好对应视频里"每一条评审意见都要变成规则、CI failure，或者让错误不可能发生"（`46:49`–`47:02`）。

<details markdown="1">
<summary>English · Autonomy vs human decisions</summary>

The trust ladder is not "remove the human"; it is "route human input to where it matters most". Three tiers:

| Tier | Tasks | Handling |
| --- | --- | --- |
| **Fully autonomous** | reading/searching code, implementing, refactoring, writing/running tests, builds and fixes, source index, drafting/editing posts, formatting, generating images, batch preflight, restarts/health checks, dry runs, **commit + push**, memory, batch status files | do it, deliver with evidence, don't ask |
| **Confirm then execute** | prod writes/deletes, bulk delist/price changes, cron changes, cross-repo bulk edits, rewriting large existing content, site-wide config | show dry-run/impact, then confirm via `ask_question` |
| **Human decision** | pricing/business policy, product selection/delisting, brand taste and final copy tone, account login/quota/spending, permissions/security boundaries, conflicting requirements/priority, external publishing/PR | ask with 2–6 options |

Rule of thumb: **local, reversible, cheap → act; external, irreversible, costs money, or carries brand/policy consequences → ask.** And if "is it good" can be encoded as a test, lint, build, or check, it should no longer require a human at all — matching the talk's "every review comment becomes a rule, a CI failure, or something impossible to write" (`46:49`–`47:02`).

</details>

## 七、怎么知道有效：指标与 30 天落地

如果这套闭环真的生效，以上数字应该这样变化：

| 指标 | 基线（2026-10-03 → 12-30） | 目标 |
| --- | --- | --- |
| 用户消息里的 commit/push 请求 | 66（31 次字面 `commit and push`） | 趋近 0（由 agent 自动提交） |
| 用户拉取最新代码请求 | 52 | 趋近 0（worktree/自动 rebase） |
| `continue` / `继续` | 30 | 趋近 0 |
| 会话以问号/「要我…」收尾 | 17 个问号 / 24 个 offer | 降到真正的阻塞项 |
| 每个改动任务带可复算验证证据 | 17 条用户消息提验证 | 100% 任务有证据 |
| 每次纠错 → 一条检查/规则 | 3 条 `mistake` memory | 每次重复类纠错都有检查 |
| 工具错误恢复率 | 483 次错误（2.83%） | 重试后恢复/明确阻塞，不静默失败 |
| 单会话用户发言中位数 | 3 | 降到 1–2（首轮任务 + 异常处理） |

30 天可以按这个顺序推进：

1. **第 1 周**：启用两个新 Skill（本机已写好），让所有改动任务默认走「契约 → 验证 → 自动 commit/push」；观察 `commit and push`/`continue` 是否消失。
2. **第 2 周**：把 `tools/check_posts.py` 接进日常（本仓库已接入 test.sh + CI）；给最常用的 2–3 个仓库各写一个"一条命令跑完"的验收入口，并写进对应 `AGENTS.md`。
3. **第 3 周**：给 `em-listing`/ibspot 批次加预检与图片/价格自动检查脚本（§4.4），把人工看的拼版图变成 agent 自己 Read 的证据。
4. **第 4 周**：给 `autonomous-delivery`/`blog-post-delivery` 写最小 eval（几条固定任务 + rubric），改 skill 后跑一次对比；然后每月跑一次 `pi-workflow-audit.py`，看上面的指标有没有真的下降。

<details markdown="1">
<summary>English · Metrics and a 30-day rollout</summary>

| Metric | Baseline (2026-10-03 → 12-30) | Target |
| --- | --- | --- |
| commit/push asks in user turns | 66 (31 literally `commit and push`) | → 0 (auto commit) |
| pull-latest asks | 52 | → 0 (worktree/auto rebase) |
| `continue` / 继续 | 30 | → 0 |
| sessions ending with `?` / an offer | 17 / 24 | only real blockers |
| changed tasks with reproducible evidence | 17 verify-related user turns | 100% |
| corrections converted to checks | 3 `mistake` memories | every recurring class has a check |
| tool error recovery | 483 errors (2.83%) | recovered or explicitly blocked |
| median user turns per session | 3 | 1–2 (task + exceptions) |

30-day rollout: week 1 — enable both skills and make contract → verify → auto commit/push the default; watch the asks disappear. Week 2 — rely on `tools/check_posts.py` (already wired) and add one-command gates to the top 2–3 repos, written into their `AGENTS.md`. Week 3 — add the em-listing/ibspot preflight and image/price checkers (§4.4) so the agent reads contact sheets itself. Week 4 — write minimal evals for the two skills, rerun after skill edits, and run `pi-workflow-audit.py` monthly to see whether the numbers move.

</details>

## 参考

- [All Code Is Slop (Except Mine)](https://www.youtube.com/watch?v=O_zcc6Xl12g) — Lauren Tan，AI Engineer，2026-11-14，17:31
- [SpaceX AI engineer Lauren Tan part 2](https://www.youtube.com/watch?v=vFYVF7IC8Zw) — Ai insider，2026-09-11，55:04；本文访谈分析只依据该视频的英文自动字幕（yt-dlp 抓取，541 条 cue，覆盖 0:00–54:56）
- [The Rise Of AI Coworkers](https://www.youtube.com/watch?v=y1-9yeYLJUo) — Y Combinator，2026-11-14，1:00:06
- 本栏目前置：[把 slop 变成金子](/posts/lauren-tan-slop-into-gold/) · [Guides 与 Sensors](/posts/agent-harness-guides-sensors/) · [信任阶梯](/posts/agent-trust-ladder/) · [自动合并的三道门槛](/posts/agent-merge-gates/) · [Grok Bot 的运行时](/posts/grok-bot-runtime/)
- 复算脚本：`~/.pi/agent/scripts/pi-workflow-audit.py`；约定检查：`tools/check_posts.py`；Skill：`~/.pi/agent/skills/autonomous-delivery/SKILL.md`、`~/.pi/agent/skills/blog-post-delivery/SKILL.md`
