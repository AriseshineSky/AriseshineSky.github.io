---
title: "从四层到五层：agent 的信任是一级一级挣回来的"
date: 2026-12-14 07:20:00 -0600
categories: [agent-engineering, workflow]
tags: [agents, trust-ladder, verification, cloud-agents, high-output-management, codex, workflows]
description: >-
  四层环境回答“环境怎么建”，信任阶梯回答“按什么顺序建”。Lauren Tan 的五级台阶从 1 个 agent 到每月数千 PR：
  先给手和眼、再对齐意图、把纠正搬进环境、并行加“过夜合同”、最后才是外循环。
  本文拆每一级的交付物与失败信号，并用 Andy Grove 的三分钟煮蛋工厂解释为什么验证要花掉 70% 的 token。
---

> 素材：[Loops You Can Trust](https://x.com/poteto/article/2069824386283319343)，Lauren Tan（poteto），X 长文，2026-06-24（[录像版](https://www.youtube.com/watch?v=N2VKc8b88HI)，2026-10-07）；
> [Agent Engineering & Prompt Field Manual](https://poteto.fyi/en/)，poteto.fyi，快照 2026-12-06；公开数字与口径见该页汇编。
> 前置：[把 slop 变成金子：四层倒金字塔](/posts/lauren-tan-slop-into-gold/)。

[四层环境](/posts/lauren-tan-slop-into-gold/)说的是**层次**：代码、静态检查、验证、散文。这一篇说的是**顺序**，
而顺序错了会让同样的投入白费——因为阶梯的每一级都建立在前一级已经产生**证据**的基础上。

她的原话很直接：不要一上来下载一堆插件和 skills，也**不要从 `AGENTS.md` 开始**——`start with nothing`。
先让一个 agent 可靠，再谈并行；跳过验证去并行，只是**更快地生产 slop**。

<details markdown="1">
<summary>English</summary>

The [four layers](/posts/lauren-tan-slop-into-gold/) describe **levels**: code, static checks, verification, prose. This post is about **order**, and getting it wrong wastes the same investment — because each rung assumes the previous one produced *evidence*.

Her words are blunt: don't start by downloading a pile of plugins and skills, and don't start with `AGENTS.md` either — *start with nothing*. Make one agent reliable before parallelizing; skipping verification to parallelise just **produces slop faster**.

</details>

## TL;DR

- 五级台阶：**1 个 agent** → **1–3 个** → **持续迭代** → **几十到上百（并行沙箱 + 过夜合同）** → **每月数千 PR 的外循环**。
- 第一级不是写规则，是**给 agent 手和眼**：能跑代码、能看结果、能自己迭代到“手上有证据”。
- 第二级是**意图**：让模型先用它自己的话复述你的目标和问题，再动代码。说得清目标比写得快更稀缺。
- 第三级就是四层模型那句总原则的循环形态：**每条纠正都搬到环境里**，聊天窗口里打的批评下一个 session 就忘了。
- 第四级开始并行，但要先签**“过夜合同”**：可测试的验收条件、决策日志、卡住时的退出条件。
- 第五级是外循环：bot 住在 Slack / X / 会议里，复现 → 修 → 附视频证据 → 严格验证后才允许自己合；人转向抽样和定方向。
- Andy Grove 的三分钟煮蛋工厂解释了两件事：**按限制步骤安排**、**在最低价值阶段做检查**——这就是为什么 70% 的 token 该花在验证上。

<details markdown="1">
<summary>English</summary>

- Five rungs: **one agent** → **1–3** → **continuous iteration** → **dozens to hundreds (parallel sandboxes plus an overnight contract)** → **an outer loop shipping thousands of PRs a month**.
- Rung one is not rules, it's **giving the agent hands and eyes**: it can run code, watch what happens, and iterate until it holds real evidence.
- Rung two is **intent**: have the model restate your goal and problem in its own words before it touches code. Stating the goal clearly is scarcer than typing fast.
- Rung three is the four-layer principle as a loop: **move every correction into the environment**; a critique typed into a chat window is forgotten by the next session.
- Rung four parallelizes, but only after signing an **overnight contract**: testable acceptance conditions, a decision log, an exit condition for being stuck.
- Rung five is the outer loop: bots live in Slack, X and meetings, reproduce → fix → attach video evidence → merge only after strict verification; humans move to sampling and setting direction.
- Andy Grove's three-minute egg factory explains two things: **schedule around the limiting step**, and **inspect at the lowest-value stage** — which is why 70% of tokens belong to verification.

</details>

## 一、为什么是阶梯，不是清单

阶梯和清单的区别在于**依赖关系**。清单可以任选一条开始；阶梯不行——每一级的产出是下一级的输入。

- 没有验证循环，并行只会把同一个错误复制 N 份，而且你需要 N 倍的 review 才能发现它；
- 没有意图对齐，验证只能验证“实现了你说的字面”，验证不了“你要的是这个”；
- 没有把纠正搬进环境，下一次 session 会重犯，于是每一次并行都在重犯；
- 没有可测试的验收条件，就不存在“过夜”这回事——你只是把 agent 放出去自由发挥。

她的信任阶梯页面有一句总结：**信任是一级一级挣回来的**。这句话的操作含义是“每一级都要留下能验证的证据”，
而不是“每一级都要等人放心”。

<details markdown="1">
<summary>English</summary>

A ladder differs from a checklist by **dependencies**. A checklist can be entered anywhere; a ladder can't — each rung's output is the next rung's input.

- Without a verification loop, parallelising copies the same mistake N times and needs N times the review to find it;
- without intent alignment, verification can only confirm "you built what you literally said", not "this is what you meant";
- without moving corrections into the environment, the next session repeats them — so every parallel run repeats them;
- without testable acceptance conditions there is no such thing as "overnight" — you just let the agent improvise.

Her framing: **trust is earned rung by rung**. Operationally that means *every rung leaves verifiable evidence*, not *every rung waits for a human to feel comfortable*.

</details>

## 二、五级台阶

| 级 | 规模 | 该建什么 | 交付物 | 失败信号 |
| --- | --- | --- | --- | --- |
| L1 | 1 个 agent | 验证循环（手和眼） | 能自己跑、自己看、给出视频/截图 | 你还在当“人肉代理”：复制报错、贴日志 |
| L2 | 1–3 个 | 意图对齐 | 目标与问题被复述成结构化的一段话 | 实现正确但不是你要的 |
| L3 | 持续迭代 | 把纠正搬进环境 | 新的 lint 规则 / 类型 / 测试 / 架构改动 | 同一类错误第二次出现 |
| L4 | 几十到上百 | 并行沙箱 + 过夜合同 | 验收条件、决策日志、退出条件 | 早上回来发现一堆“做完了但没验证” |
| L5 | 每月数千 PR | 外循环 | bot 在 Slack/issue 里复现 → 修 → 带证据 → 自合 | revert 率上升，或人变成 24 小时门卫 |

这张表最值得看的是最后一列：**每一级的失败信号，都是上一级的欠账**。

<details markdown="1">
<summary>English</summary>

| Rung | Scale | Build | Deliverable | Failure signal |
| --- | --- | --- | --- | --- |
| L1 | one agent | a verification loop (hands and eyes) | it runs, watches, and produces video/screenshots itself | you are still the human proxy: copying errors, pasting logs |
| L2 | 1–3 | intent alignment | goal and problem restated as one structured paragraph | correct implementation, wrong thing |
| L3 | continuous | move corrections into the environment | a new lint rule / type / test / architectural change | the same class of mistake appears twice |
| L4 | dozens–hundreds | parallel sandboxes + overnight contract | acceptance conditions, decision log, exit condition | you come back to a pile of "done but unverified" |
| L5 | thousands of PRs/month | the outer loop | bots reproduce in Slack/issues → fix → evidence → self-merge | revert rate climbs, or humans become a 24-hour gate |

The column worth staring at is the last one: **each rung's failure signal is the previous rung's unpaid debt**.

</details>

## 三、L1：先给它手和眼，别先给它规则

这一级的名字叫“**别再当人肉代理**”。具体做法是写一个**验证 skill**：让 agent 能启动应用、驱动它（浏览器、CLI、
DevTools），并把结果作为证据带回来——视频、截图、trace。判据很简单：**它能不能在没有你转述的情况下证明自己对了**。

这解释了为什么 `start with nothing` 不是苦行：在没有验证手段时，任何规则都只是增加了 agent 需要遵守的文本，
而你仍然要亲自检查每一条结果。验证能力是**唯一能让你从检查里脱身的东西**，所以它排在规则前面。

<details markdown="1">
<summary>English</summary>

This rung is called "stop being a human proxy". The concrete move is a **verification skill**: the agent can start the app, drive it (browser, CLI, DevTools), and bring back evidence — video, screenshots, traces. The test is simple: **can it prove it's right without you relaying anything?**

That's why `start with nothing` isn't asceticism: without verification, every rule is just more text for the agent to comply with while you still inspect every result by hand. Verification is **the only thing that gets you out of the checking loop**, which is why it precedes rules.

</details>

## 四、L2：先把意图说清，再让它动手

模型越来越快之后，瓶颈从“写”移到“说清要什么”。她给的动作非常朴素：把上下文（哪怕是语音转的一段话）丢进去，
先让模型**用它自己的话复述**你的目标和你要解决的问题。这一句话的成本是十秒，收益是**误读在十秒内暴露**，
而不是在一小时后的一堆 diff 里。

这也是她那句被转发最多的 prompt 的用途（大意：先复述你认为我的目标是什么、我想解决的问题是什么）。
措辞不够精确时，她还有两个补充动作：先用术语把问题**重构**（`/reframe`），再把模糊的要求**磨尖**（`/sharpen`）——
本质上是把“意图”从模糊的对话里提炼成可验证的陈述，而可验证的陈述正是 L1 能检查的东西。

<details markdown="1">
<summary>English</summary>

Once models get fast, the bottleneck moves from typing to *stating*. Her move is plain: dump the context in (even a voice transcript), then have the model **restate your goal and the problem you're solving in its own words**. It costs ten seconds and buys a misread surfacing in ten seconds instead of an hour later inside a pile of diffs.

That's the use of her most-shared prompt (roughly: restate what you think my goals are and what problem I'm trying to solve). When the wording is imprecise she adds two moves: **reframe** with expert vocabulary, then **sharpen** a vague ask — both are ways of turning intent from fuzzy conversation into a verifiable statement, which is exactly what L1 can check.

</details>

## 五、L3：把纠正搬进环境

这一级就是[四层模型](/posts/lauren-tan-slop-into-gold/)那条总原则的循环形态：**在聊天窗口里打的批评，下一个 session 就忘了**。
所以她把它做成命令：`/correct`——把这次的纠正落到架构约束、类型、lint 规则或测试上；`/no-comments`——把注释禁令做成 skill；
再加一个“园丁”类的 bot 定期除草。这和 Böckeler 的 **steering loop** 是同一个东西：同一个问题发生过多次，
就必须同时改进前馈与反馈。

判据也只有一条：**同一类错误第二次出现**，说明这一级还没建好。

<details markdown="1">
<summary>English</summary>

This rung is the [four-layer principle](/posts/lauren-tan-slop-into-gold/) turned into a loop: **a critique typed into a chat window is forgotten by the next session**. So she makes it a command: `/correct` — land the correction as an architectural constraint, a type, a lint rule or a test; `/no-comments` — ship the comment ban as a skill; plus a gardener-style bot that weeds periodically. It's the same thing as Böckeler's **steering loop**: when an issue has happened more than once, both feedforward and feedback must improve.

There is one test: **the same class of mistake appearing twice** means this rung isn't built yet.

</details>

## 六、L4：并行，但要先签“过夜合同”

到这一级才谈并行。两个前提条件她讲得很清楚：

1. **独立沙箱**：cloud agent 各自一台 VM，而不是在本地 worktree 里抢同一份状态。并行度受限于“能不能真隔离”，
   不是“能不能同时开”。
2. **过夜合同**：睡前把这件事写清楚——**可测试的验收条件**、**决策日志**、**卡住时的退出条件**。
   没有第三条，agent 会在一个死循环里烧一夜 token，早上你只拿到一份“尝试过”的报告。

这里的洞察是：并行不是吞吐工具，而是**把监督成本前置**的工具。合同写得越具体，早上要读的东西越少。

<details markdown="1">
<summary>English</summary>

Parallelism starts here, with two preconditions she states plainly:

1. **Independent sandboxes**: cloud agents each get their own VM rather than fighting over one local worktree. The limit on parallelism is real isolation, not the ability to press start repeatedly.
2. **An overnight contract**: before bed, write down **testable acceptance conditions**, a **decision log**, and an **exit condition for being stuck**. Without the third, the agent burns tokens in a loop all night and you wake up to a report saying it tried.

The insight: parallelism isn't a throughput tool, it's a way to **pay supervision cost up front**. The more specific the contract, the less there is to read in the morning.

</details>

## 七、L5：外循环

最高一级不再是你指挥 agent，而是**bot 住在你工作的地方**：Slack 里被 @、看 X 上的反馈、进团队会议、读 issue，
然后把任务派给 cloud coding agent：**复现 → 修 → 附视频证据 → 严格验证通过 → 自己合并**。人的工作变成**抽样和定方向**。

这一级在[四层那篇](/posts/lauren-tan-slop-into-gold/)里对应的是“发版后自动 fuzz 全应用、为每个 bug 开修复 PR 并自动合并”。
注意它的前提：**代码库已经好到 PR 默认就是对的**。没有前面四级，这一级只是把事故自动化。

<details markdown="1">
<summary>English</summary>

At the top rung you're no longer directing agents — **the bot lives where you work**: it gets @-mentioned in Slack, watches feedback on X, joins team meetings, reads issues, and dispatches cloud coding agents to **reproduce → fix → attach video evidence → merge itself once strict verification passes**. Human work becomes **sampling and setting direction**.

In the [four-layer post](/posts/lauren-tan-slop-into-gold/) this rung is "on every release, fuzz the whole app, open a fix PR per bug, auto-merge". Note the precondition: **the codebase is already good enough that PRs tend to be right by default**. Without the first four rungs, this rung just automates incidents.

</details>

## 八、Grove 的三分钟煮蛋工厂

她在《Loops You Can Trust》里用 Andy Grove《High Output Management》的三分钟煮蛋早餐工厂来解释可靠循环，
并把这套管理学映射到 agent 工程上（映射表见 poteto.fyi 的汇编）：

| Grove 的概念 | 含义 | 在 agent 工程里 |
| --- | --- | --- |
| limiting step（限制步骤） | 煮蛋要 3 分钟，其余步骤都要围着它排 | 验证是限制步骤：它决定你能并行多少，而不是相反 |
| inspect at the lowest-value stage | 在**价值最低**的阶段检查：查生蛋，不是查做好的早餐 | 在 lint/测试/产物层面查，不要等到 PR 上人工 review |
| managerial leverage | 管理者的产出 = 团队的产出 | 你的产出 = 环境改进带来的产出；写规则比写代码杠杆大 |
| variable sampling | 抽样检验成品，而不是全检 | 人只抽样看 PR，其余靠 sensor |
| task-relevant maturity | 按对方成熟度调整管理方式 | 按 agent 在**这类任务**上的可信度调整自主度 |
| systematic training | 训练要成体系，不是随手指点 | 纠正要落成规则/测试，而不是聊天里说一句 |

这个类比最实用的地方是“**在最低价值阶段检查**”：验证之所以该吃掉大头的 token，不是因为它重要，
而是因为**在便宜的阶段发现问题的成本最低**——生蛋比早餐便宜，lint 比线上事故便宜。这也解释了为什么
“把验证做厚”不是质量部门的爱好，而是算得过来的账。

<details markdown="1">
<summary>English</summary>

In *Loops You Can Trust* she explains reliable agent loops through Andy Grove's three-minute egg breakfast factory from *High Output Management*, then maps that management operating system onto agent engineering (the mapping is tabulated on poteto.fyi):

| Grove's concept | Meaning | In agent engineering |
| --- | --- | --- |
| limiting step | the egg boiler takes 3 minutes; everything else is scheduled around it | verification is the limiting step: it caps how much you can parallelize, not the reverse |
| inspect at the lowest-value stage | inspect the raw egg, not the finished breakfast | check at the lint/test/artifact level, not in human review of a PR |
| managerial leverage | a manager's output is the team's output | your output is what environment improvements produce; rules out-leverage code |
| variable sampling | sample finished goods instead of inspecting everything | humans sample PRs; sensors do the rest |
| task-relevant maturity | match management style to maturity | match autonomy to the agent's track record *on this class of task* |
| systematic training | training is systematic, not ad hoc | corrections land as rules and tests, not as one-off chat messages |

The most useful piece is **inspect at the lowest-value stage**: verification deserves the bulk of the tokens not because it is noble, but because **finding a problem at a cheap stage is cheapest** — a raw egg is cheaper than breakfast, a lint error is cheaper than an incident. That turns "thicken verification" from a quality-department hobby into arithmetic.

</details>

## 九、数字，以及它们的口径

| 说法 | 数字 | 出处与口径 |
| --- | --- | --- |
| 她个人每月合进生产的 PR | 2,500（2026-09）→ 3,000（2026-11） | 两次公开演讲，口径是个人 |
| 同事 Roman Ugarte | “每月 4,000 个 PR” | YC Lightcone 访谈 |
| 团队每月 | 约 11,000 个 PR | Grok Bot 团队；**其中新功能不到 20%**，其余是打磨、修 bug、可靠性与性能 |
| revert 率 | 约 0.5% | 相对量在下降，不是绝对值下降 |
| 验证占比 | 70% | 她引用 Cindy 的观察并表示自己也是这样（她在别的节目里没给具体百分比） |

最后一行值得单独看：**11000 个 PR 里不到 20% 是新功能**。如果你的目标是“用 agent 快速堆功能”，
那这套方法的收益其实集中在另一半——修 bug、打磨、可靠性、性能。这些活的共同点是**可验证**，
而新功能恰恰是最不可验证的那类。

<details markdown="1">
<summary>English</summary>

| Claim | Number | Scope |
| --- | --- | --- |
| Her own PRs to production per month | 2,500 (2026-09) → 3,000 (2026-11) | personal, per two public talks |
| Colleague Roman Ugarte | "4,000 PRs a month" | YC Lightcone interview |
| Team per month | ~11,000 PRs | Grok Bot team; **under 20% new features**, the rest polish, bug fixes, reliability, performance |
| Revert rate | ~0.5% | falling *relatively*, not in absolute terms |
| Verification share | 70% | she quotes Cindy's figure and says it matches her own (no percentage given on other shows) |

That last row deserves its own paragraph: **under 20% of 11,000 PRs are new features**. If your goal is "ship features fast with agents", most of the payoff here sits in the other half — bug fixes, polish, reliability, performance. What those have in common is that they are *verifiable*; new features are precisely the part that isn't.

</details>

## 要做什么

| 你现在的规模 | 下一步 |
| --- | --- |
| 1 个 agent，靠你转述结果 | 写一个验证 skill：让它自己启动、驱动、产出视频/截图；目标是没有你也能证明 |
| 经常“实现对了但不是我要的” | 加一步复述：先让它用自己的话讲目标和问题，再动代码 |
| 同一类错误第二次出现 | `/correct` 式的动作：把它变成 lint 规则、类型、测试或架构约束 |
| 想开 3 个以上并行 | 先确认沙箱隔离；再写“过夜合同”：验收条件 + 决策日志 + 退出条件 |
| 已经在自动合并 | 数一下 revert 率与“新功能占比”；如果 revert 上升，问题几乎总在 L1–L3 |
| 不知道投资是否值得 | 把“最低价值阶段检查”算成账：同类问题在 lint 阶段和被 revert 阶段各要多少 token |

<details markdown="1">
<summary>English</summary>

| Your current scale | Next step |
| --- | --- |
| one agent, relaying results yourself | Write a verification skill: it starts the app, drives it, produces video/screenshots; goal is proving correctness without you |
| "correct implementation, wrong thing" happens often | Add a restatement step: goal and problem in its own words before any code |
| The same mistake appears twice | A `/correct`-style action: turn it into a lint rule, type, test or architectural constraint |
| You want 3+ in parallel | Confirm sandbox isolation first, then write the overnight contract: acceptance conditions + decision log + exit condition |
| Already auto-merging | Count revert rate and new-feature share; if reverts climb, the debt is almost always in L1–L3 |
| Unsure the investment pays | Do the lowest-value-stage arithmetic: tokens to catch this class at lint time vs after a revert |

</details>

## 参考

- [Loops You Can Trust](https://x.com/poteto/article/2069824386283319343)，Lauren Tan，2026-06-24（[录像](https://www.youtube.com/watch?v=N2VKc8b88HI)，2026-10-07）。
- [Agent Engineering & Prompt Field Manual](https://poteto.fyi/en/)，快照 2026-12-06：信任阶梯、39 条 prompt、数字口径。
- [All Code Is Slop (Except Mine)](https://www.youtube.com/watch?v=O_zcc6Xl12g)，Lauren Tan，AI Engineer CODE 2026，2026-11-11。
- Andy Grove，*High Output Management*（1983）：限制步骤、最低价值阶段检查、管理杠杆、变量抽样、TRM。
- [Harness engineering for coding agent users](https://martinfowler.com/articles/harness-engineering.html)，Birgitta Böckeler，2026-04-02：steering loop。
