---
title: "Guides 与 Sensors：把“更好的提示词”换成一个控制系统"
date: 2026-12-14 07:15:00 -0600
categories: [agent-engineering, verification]
tags: [agents, harness-engineering, lint, static-analysis, feedback-loops, codex, stripe, thoughtworks]
description: >-
  “给 agent 一个环境”听起来像玄学，Birgitta Böckeler 把它拆成两轴：前馈的 guides 与反馈的 sensors，
  各分确定性 computational 与语义 inferential。本文按这两轴搭出四象限，补上她给的三类调节对象、
  harnessability 的先天差异，再用 OpenAI 与 Stripe 的一手实践对照——最后落到一次可执行的盘点。
---

> 素材：[Harness engineering for coding agent users](https://martinfowler.com/articles/harness-engineering.html)，Birgitta Böckeler（Thoughtworks），martinfowler.com，2026-04-02；
> [Maintainability sensors for coding agents](https://martinfowler.com/articles/sensors-for-coding-agents.html)，同作者，2026-05-27。
> 对照实践：[OpenAI · Harness engineering](https://openai.com/index/harness-engineering/)，2026-02-12；[Stripe · Minions](https://stripe.dev/blog/minions-stripes-one-shot-end-to-end-coding-agents)，2026-02-09。

[上一篇文章](/posts/lauren-tan-slop-into-gold/)那套“四层环境”回答的是**时间花在哪**：代码 → 静态检查 → 验证 → 散文。
这一篇回答**每一层在系统里是什么角色**。两者的差别不是措辞，而是能不能被设计：一个顺序表只能照着做，
一个控制系统可以被告知“缺什么、补哪里、怎么验证补对了”。

Böckeler 的切法很干脆。她先把 harness 收窄——“harness 泛指 agent 里除模型之外的一切”，那句话太宽，
所以她只在**使用 coding agent** 这个有界上下文里定义它：模型是内核，往里一圈是 agent 自带的能力
（system prompt、代码检索、编排），最外一圈是用户自己搭的 **outer harness**，也就是你能改的那部分
（图 1 的三个同心圆）。

<details markdown="1">
<summary>English</summary>

The [previous post](/posts/lauren-tan-slop-into-gold/) answered **where the time goes**: code → static checks → verification → prose. This one answers **what role each layer plays in a system**. The difference is not wording, it's whether the thing can be designed: an ordered list can only be followed, a control system can be told what is missing, where to add it, and how to check the addition worked.

Böckeler narrows the term first. "Harness" as shorthand for everything in an agent except the model is too wide, so she defines it only within the bounded context of *using* a coding agent: the model at the core, the agent builder's own harness in the next ring (system prompt, code retrieval, orchestration), and the **outer harness** — the part you control — on the outside (Figure 1's three concentric circles).

</details>

## TL;DR

- 一个好的 outer harness 有两个目标：**提高一次做对的概率**（前馈），以及**在到达人眼之前自我纠正**（反馈）。顺带省下的才是 token `[harness]`。
- 两轴四象限：**guides（前馈）/ sensors（反馈）** × **computational（确定性，毫秒到秒）/ inferential（语义判断，慢、贵、不确定）**。
- 最锋利的一句：sensor 的信号要**为 LLM 消费而优化**——自定义 linter 的 message 里带上纠正指令，这是一种**正向的 prompt injection** `[harness]`。这正是“四层”里 L2 的正式说法。
- 只做反馈 → agent 反复犯同一个错；只做前馈 → 规则编码了，但永远不知道有没有生效 `[harness]`。
- 按生命周期放：便宜且关键的往左（提交前、CI 前置），贵的往后（集成后跑 mutation testing）——**keep quality left** `[harness]`。
- 三类调节对象难度递增：**可维护性**（工具成熟，最容易）→ **架构适配度**（fitness function）→ **行为正确性**（仍没有好答案，别过度相信 AI 写的测试）`[harness]`。
- 结论不是“把人去掉”：好的 harness 是把人的输入**导到最要紧的地方** `[harness]`。

<details markdown="1">
<summary>English</summary>

- A good outer harness has two goals: **raise the probability the agent gets it right the first time** (feedforward) and **self-correct before anything reaches human eyes** (feedback). Saved tokens are a side effect `[harness]`.
- Two axes, four quadrants: **guides (feedforward) / sensors (feedback)** × **computational (deterministic, ms–s) / inferential (semantic judgment, slow, expensive, non-deterministic)**.
- The sharpest line: sensor signals should be **optimised for LLM consumption** — custom linter messages that carry the correction instruction, which she calls **a positive kind of prompt injection** `[harness]`. This is the formal name for L2 in the four-layer model.
- Feedback only → the agent repeats the same mistake; feedforward only → rules get encoded but you never learn whether they worked `[harness]`.
- Place them along the lifecycle: cheap and critical to the left (pre-commit, early CI), expensive later (mutation testing post-integration) — **keep quality left** `[harness]`.
- Three regulation targets, increasing in difficulty: **maintainability** (mature tooling, easiest) → **architecture fitness** (fitness functions) → **behaviour** (still unsolved; don't over-trust AI-written tests) `[harness]`.
- The conclusion is not "remove the human": a good harness **directs human input to where it matters most** `[harness]`.

</details>

## 一、两个方向：前馈与反馈

她的两个词值得直接搬到仓库里用：**guides** 是前馈控制，在 agent 动手**之前**就引导它；**sensors** 是反馈控制，
在 agent 动手**之后**观察，并让它自己纠正。前馈提高“一次做对”的概率，反馈负责“错了能自己发现”。

她点出的两个单边失效很实用：只有反馈，agent 会**反复犯同一个错**（每次都被抓，但每次都犯）；
只有前馈，你把规则编码进去了，却**永远不知道它有没有生效**。

这也解释了为什么“往 `AGENTS.md` 里加一行”在实践中经常无效：那是前馈，而且是最弱的一种——不可执行、无法观测。
四层模型里把它放在最后，和这里的判断完全一致。

<details markdown="1">
<summary>English</summary>

Two words worth borrowing directly: **guides** are feedforward controls that steer the agent *before* it acts; **sensors** are feedback controls that observe *after* it acts and drive self-correction. Feedforward raises the chance of getting it right first time; feedback catches what didn't.

Her two one-sided failure modes are practical: feedback-only agents **repeat the same mistake** (caught every time, made every time); feedforward-only means rules are encoded but you **never find out whether they worked**.

This also explains why "add a line to `AGENTS.md`" often does nothing: it's feedforward, and the weakest kind — unenforceable and unobservable. Putting it last in the four-layer model is the same judgment.

</details>

## 二、两种执行：computational 与 inferential

第二个轴是**谁在执行这条控制**：

| | computational | inferential |
| --- | --- | --- |
| 执行者 | CPU，确定性 | 模型（GPU/NPU），语义判断 |
| 例子 | 测试、linter、类型检查、结构分析、codemod | AI code review、“LLM as judge”、语义分析 |
| 延迟 | 毫秒到秒 | 秒到分钟，且要花 token |
| 结果 | 可复现 | 概率性，同一输入可能不同结论 |
| 适合频率 | 每次改动 | 关键节点、抽样、定期 |

第二轴决定的不只是成本，而是**你能信任它到什么程度**。确定性检查失败就是失败，不需要人再判断一次；
语义检查失败只是“可能有问题”，必须有人或另一层控制来定夺——所以 inferential 的 sensor 天生只能减少监督，
不能取消监督。

<details markdown="1">
<summary>English</summary>

The second axis is **who executes the control**:

| | computational | inferential |
| --- | --- | --- |
| Runs on | CPU, deterministic | a model (GPU/NPU), semantic judgment |
| Examples | tests, linters, type checkers, structural analysis, codemods | AI code review, "LLM as judge", semantic analysis |
| Latency | milliseconds to seconds | seconds to minutes, and it costs tokens |
| Result | reproducible | probabilistic; same input, different verdict |
| Suitable frequency | every change | key gates, sampling, scheduled |

The axis decides more than cost — it decides **how far you can trust the control**. A deterministic check that fails is a failure; nobody needs to adjudicate. A semantic check that fails is "possibly a problem", which needs a human or another layer to settle — so inferential sensors can reduce supervision, never remove it.

</details>

## 三、四象限，以及每个格子里该放什么

把两轴交叉，她给的例子可以直接当起点：

| | computational | inferential |
| --- | --- | --- |
| **guide（前馈）** | codemod（OpenRewrite 之类）；脚手架脚本；结构定义 | 编码约定（`AGENTS.md`、skills）；架构说明；任务描述 |
| **sensor（反馈）** | 结构测试（ArchUnit 查模块边界）、linter、类型检查、测试套件 | AI code review；review skill；语义重复检测 |

四格都填上，才是一个闭环。她的操作性判据是**steering loop**：同一类问题**发生过多次**，就必须同时改进前馈和反馈
——让它更不容易发生，或者根本不可能发生。这条判据和上一篇文章的“每次纠正编译成检查”是同一件事，
只是这里多了“往哪个方向编译”的选项：能前馈就前馈（不让它写出来），不能就反馈（写出来也立刻被抓）。

还有一个顺带的加速器：**用 agent 来搭 harness**。她指出 agent 现在让“更多自定义控制、更多自定义静态分析”变便宜了
——可以让它写结构测试、从观察到的模式起草规则、脚手架一个自定义 linter、或者从代码考古里生成 how-to。
这件事在我们这里已经有现成例子：给 agent 一个“审计 agent-facing 文本、把能替换的换成可执行检查”的 prompt，
就是它自己在做前馈层的清理。

<details markdown="1">
<summary>English</summary>

Cross the axes and her examples double as a starting set:

| | computational | inferential |
| --- | --- | --- |
| **guide (feedforward)** | codemods (OpenRewrite and friends); bootstrap scripts; structural definitions | coding conventions (`AGENTS.md`, skills); architecture notes; the task description |
| **sensor (feedback)** | structural tests (ArchUnit checking module boundaries), linters, type checkers, test suites | AI code review; review skills; semantic duplicate detection |

All four cells filled is a closed loop. Her operational rule is the **steering loop**: when the same issue happens **multiple times**, improve *both* feedforward and feedback — make it less likely, ideally impossible. That's the same rule as "compile every correction", with an extra decision: prefer feedforward (it never gets written), fall back to feedback (it gets caught immediately).

There is also an accelerator: **use agents to build the harness**. She notes agents have made more custom controls and custom static analysis cheap — they can write structural tests, draft rules from observed patterns, scaffold a custom linter, or generate how-tos from codebase archaeology.

</details>

## 四、放在生命周期的哪一段

她借用持续集成的老逻辑：检查按**成本、速度、关键性**铺开，而且尽量往左放——越早发现越便宜。
落到具体位置：

| 位置 | 放什么 | 判据 |
| --- | --- | --- |
| 编码会话中（提交前） | linter、快速测试、基础 review agent、LSP | 毫秒到秒级，每次都跑 |
| CI 流水线（集成后） | 重跑上面全部 + 贵的那批：mutation testing、看全局的 review | 分钟级，能接受排队 |
| 持续（代码漂移） | 死代码、覆盖率质量、依赖扫描 | 不针对单次改动，看趋势 |
| 生产运行时 | SLO 退化、日志异常、抽样质量评估 | 反馈给下一次改动，而不是回滚这一次 |

她在第二篇里补了一个很好用的腐化信号：**一个小改动要动的文件数在变多**，或者“改动开始弄坏原本能用的东西”。
这两个现象都是可测量的，而且比“感觉代码变乱了”早得多——它们本身就是最便宜的 sensor。

<details markdown="1">
<summary>English</summary>

She borrows the continuous-integration logic: spread checks by **cost, speed, criticality**, and push them left — earlier is cheaper.

| Where | What | Criterion |
| --- | --- | --- |
| Coding session (pre-commit) | linters, fast tests, a basic review agent, LSP | milliseconds to seconds, run every time |
| CI pipeline (post-integration) | rerun all of the above plus the expensive ones: mutation testing, big-picture review | minutes, queueing acceptable |
| Continuous (drift) | dead code, coverage quality, dependency scanning | not per change; watch the trend |
| Production runtime | SLO degradation, log anomalies, sampled quality evaluation | feeds the next change, not this rollback |

Her second article adds a great decay signal: **the number of files a small change touches is going up**, or changes start breaking what used to work. Both are measurable and show up far earlier than "the code feels messy" — they are the cheapest sensors you have.

</details>

## 五、三类调节对象：难度是递增的

同一个 harness 框架，套在不同目标上难度差很多：

| 对象 | 前馈 | 反馈 | 现状 |
| --- | --- | --- | --- |
| 可维护性 | 约定、结构定义 | 结构测试、复杂度、覆盖率、死代码 | **最容易**，工具现成，deterministic 能可靠抓结构问题 |
| 架构适配度 | 性能/可观测性要求写成 skill | fitness function、性能测试 | 中等，需要你先把“够快/够安全”定义成可测的东西 |
| 行为正确性 | 功能 spec（从一句话到多文件） | AI 写的测试套件 + 覆盖率 + 手工测试 | **最难**，本质上是“把太多信任押在 AI 写的测试上” |

她的判断很克制：compute 类 sensor 可靠地抓结构性毛病（重复代码、圈复杂度、覆盖率缺口、架构漂移、风格）；
inferential 能部分处理语义问题（语义重复、冗余测试、暴力解、过度设计），但贵且是概率性的，**不适合每次提交都跑**；
而两者都抓不住的，恰好是影响最大的那类——**误诊问题、过度设计/多余功能、误解指令**。最后这一点尤其值得记住：
如果人一开始就没把“要什么”说清，正确性根本不在任何 sensor 的职责范围内。

第二篇里她给了一个可行的补丁：**approved fixtures**——把“可接受的输出”固化成 fixture，而不是让 AI 写断言再自己判绿。
但她也说明这只是某些场景的选择性方案，不是行为验证的通解。

<details markdown="1">
<summary>English</summary>

Same framework, very different difficulty per target:

| Target | Feedforward | Feedback | State |
| --- | --- | --- | --- |
| Maintainability | conventions, structural definitions | structural tests, complexity, coverage, dead code | **easiest**; tooling exists, deterministic checks catch structural problems reliably |
| Architecture fitness | performance/observability requirements as skills | fitness functions, performance tests | medium; you must first define "fast enough / safe enough" as something measurable |
| Behavioural correctness | a functional spec (one sentence to many files) | AI-written test suites plus coverage, plus manual testing | **hardest**; "a lot of faith in AI-generated tests" |

Her assessment is restrained: computational sensors reliably catch structural problems (duplicate code, cyclomatic complexity, coverage gaps, architectural drift, style); inferential ones partially handle semantic problems (semantic duplication, redundant tests, brute-force fixes, over-engineering) but expensively and probabilistically, **not on every commit**. What neither catches reliably is exactly the highest-impact class — **misdiagnosis, over-engineering and unnecessary features, misunderstood instructions**. And if the human never specified what they wanted, correctness is outside any sensor's remit.

Her second article offers one workable patch: **approved fixtures** — pin "acceptable output" as fixtures instead of letting AI write assertions and then grading its own homework. She's explicit that it's selective, not a general answer to behavioural verification.

</details>

## 六、harnessability：不是每个仓库都同样可被约束

这一段是最容易被忽略、但对老项目最重要的：**可 harness 程度是代码库的属性，不是工具的属性**。

- 强类型语言天然自带一个 sensor（类型检查）；
- 边界清晰的模块才能写“禁止跨边界”的规则；
- 用 Spring 这类框架，把大量细节抽象掉，agent 连犯错的机会都少一些。

于是新旧项目是不对称的：greenfield 从第一天就可以把“可治理性”当成技术选型的一部分；
而 legacy 项目，**harness 最需要的地方恰好是最难建的地方**。这个不对称解释了为什么“抄一套规则”在老仓库里经常失败：
规则能写，但缺了它依赖的结构前提。

她还提了一个很有意思的未来形态：**harness template**——大多数公司 80% 的服务就那么几种拓扑（数据面板、CRUD 业务服务、
事件处理器），把每种拓扑对应的 guides + sensors 打包成模板，团队选栈时连“这套东西有没有现成 harness”一起考虑。
她同时提醒，这会重演服务模板的老问题：实例化之后就开始和上游脱节，而 inferential 的 guide/sensor 更难测、更难同步。

<details markdown="1">
<summary>English</summary>

The most overlooked point, and the most important for legacy code: **harnessability is a property of the codebase, not of the tooling**.

- A strongly typed language ships a sensor for free (the type checker);
- only clearly bounded modules admit "no cross-boundary imports" rules;
- frameworks like Spring abstract away details, so the agent has fewer chances to get it wrong.

Hence the asymmetry: greenfield teams can bake governability into their technology choices from day one, while legacy teams face **the harness being most needed exactly where it is hardest to build**. That explains why copy-pasting someone else's rules into an old repository often fails: the rules can be written, but their structural prerequisites are missing.

She also sketches a future shape: **harness templates** — most enterprises have a handful of service topologies (data dashboard, CRUD business service, event processor) covering 80% of needs; bundle the guides and sensors per topology, and let teams include "is there an existing harness for this stack" in the tech-choice conversation. She also flags the trap: templates drift from upstream once instantiated, and inferential controls are harder to test and sync than deterministic ones.

</details>

## 七、现实里的两个样本

**OpenAI**（[2026-02-12](https://openai.com/index/harness-engineering/)）的做法是把这件事推到极端：五个月、约一百万行、
**0 行手写代码**，约 1500 个 PR，最初 3 个工程师（约每人每天 3.5 个 PR），后来 7 个人吞吐反而更高。
他们的口径是 “humans steer, agents execute”，工程师的主要工作是**设计环境、写清意图、搭反馈回路**。
两处细节值得抄：一是 repository 里那份 `AGENTS.md` 本身也是 Codex 写的；二是当吞吐上来后，瓶颈变成人的 QA 能力，
于是他们把 UI、日志、指标本身做成 **agent 可读**（legibility），让 agent 自己看现象。他们的结论句几乎是这篇的总结：
“我们最难的挑战现在集中在设计环境、反馈回路和控制系统。”

**Stripe**（[2026-02-09](https://stripe.dev/blog/minions-stripes-one-shot-end-to-end-coding-agents)）的 minion 是另一个方向的样本：
每周有超过 1000 个 PR 完全由 minion 产出（有人 review，但没有人类写的代码）。他们的栈对 LLM 很不友好——
几亿行、Ruby（不是 Rails）+ Sorbet、大量自研库——所以他们把 harness 建在**本来就给人用的工具**上：
按启发式只跑相关 linter 的 pre-push hook、blueprint、以及“把反馈左移”。一句原话很值得贴在墙上：
**如果它对人类有用，那它对 LLM 也有用。**

<details markdown="1">
<summary>English</summary>

**OpenAI** ([2026-02-12](https://openai.com/index/harness-engineering/)) pushes this to the extreme: five months, about a million lines, **zero lines of manually written code**, roughly 1,500 PRs, three engineers at first (~3.5 PRs per engineer per day), with throughput *increasing* as the team grew to seven. Their framing is "humans steer, agents execute": the engineer's job became designing environments, specifying intent, and building feedback loops. Two details worth stealing: the repository's `AGENTS.md` was itself written by Codex, and once throughput rose the bottleneck became human QA capacity, so they made the UI, logs and metrics directly **legible** to the agent. Their conclusion is almost a summary of this post: "our most difficult challenges now center on designing environments, feedback loops, and control systems."

**Stripe** ([2026-02-09](https://stripe.dev/blog/minions-stripes-one-shot-end-to-end-coding-agents)) is the other sample: over a thousand PRs merged each week are entirely minion-produced (human-reviewed, but containing no human-written code). Their stack is hostile to LLMs — hundreds of millions of lines, Ruby (not Rails) with Sorbet, many homegrown libraries — so they built the harness on **tools humans already use**: pre-push hooks that run the relevant linters by heuristic, blueprints, and a hard commitment to shifting feedback left. One line deserves to be on the wall: **if it's good for humans, it's good for LLMs too.**

</details>

## 八、她留下的开放问题（也是你该问的）

- harness 长大之后怎么**保持一致**？guides 和 sensors 互相矛盾时谁说了算？
- **sensor 从不触发**，是质量高，还是检测失效？这是最危险的一种“绿”。
- 需要一种类似 code coverage / mutation testing 的**harness 覆盖度评估**；
- 现在这些控制散落在交付流程各处，缺一个把它们当作系统来配置、同步、推理的工具。

她的落点是：搭 outer harness 是**一项持续的工程实践，而不是一次性配置**。这句话应该直接改掉大多数团队的做法——
把它当成装完就完的脚手架。

<details markdown="1">
<summary>English</summary>

- How do you keep a harness **coherent** as it grows? Who wins when guides and sensors contradict each other?
- **If a sensor never fires**, is that high quality or inadequate detection? That is the most dangerous kind of green.
- We need a way to evaluate **harness coverage and quality**, analogous to code coverage and mutation testing.
- These controls are scattered across delivery steps; there is no tooling to configure, sync and reason about them as a system.

Her landing point: building the outer harness is **an ongoing engineering practice, not a one-time configuration**. That sentence alone should change how most teams treat scaffolding.

</details>

## 要做什么

一次盘点就够了，别先写新规则——先看现有四象限缺哪格。

| 场景 | 动作 |
| --- | --- |
| 想开始 | 把最近一个月 review 里出现 ≥2 次的意见列出来，每条标注“能前馈还是只能反馈”“确定性还是语义” |
| 有条规则但总被绕过 | 它大概率是 inferential + feedforward（散文）。改成 computational：linter/结构测试，message 写修复指令 |
| sensor 太慢没人跑 | 按成本分层：秒级进 pre-push，分钟级进 CI，小时级进定期任务 |
| 老仓库抄不动别人的规则 | 先补结构前提（模块边界、类型、目录），再写规则；先问“这个仓库可 harness 吗” |
| 担心 sensor 形同虚设 | 故意制造一次违规，确认它真的会红；记录“上次触发时间” |
| 想评估投入是否值得 | 只比准确率没用，比同一个任务的 turns / tokens / dollars（见[下一篇](/posts/agent-merge-gates/)） |

<details markdown="1">
<summary>English</summary>

One audit is enough — don't write new rules first, find which quadrant is empty.

| Situation | Action |
| --- | --- |
| Getting started | List review comments that appeared ≥2 times last month; tag each "feedforward or feedback only" and "deterministic or semantic" |
| A rule exists but keeps getting bypassed | It's probably inferential feedforward (prose). Make it computational: linter or structural test, message written as a repair instruction |
| Sensors are too slow to run | Layer by cost: seconds in pre-push, minutes in CI, hours in scheduled jobs |
| Legacy repo can't copy someone's rules | Restore the structural prerequisites first (module boundaries, types, layout), then write rules; ask "is this repo harnessable" first |
| Suspect a sensor is cosmetic | Deliberately violate it once and confirm it goes red; record when it last fired |
| Deciding whether the investment pays | Accuracy tables won't tell you; compare turns / tokens / dollars on the same task (see the [next post](/posts/agent-merge-gates/)) |

</details>

## 参考

- [Harness engineering for coding agent users](https://martinfowler.com/articles/harness-engineering.html)，Birgitta Böckeler，2026-04-02。
- [Maintainability sensors for coding agents](https://martinfowler.com/articles/sensors-for-coding-agents.html)，同作者，2026-05-27。
- [Harness engineering: leveraging Codex in an agent-first world](https://openai.com/index/harness-engineering/)，OpenAI，2026-02-12。
- [Minions: Stripe's one-shot, end-to-end coding agents](https://stripe.dev/blog/minions-stripes-one-shot-end-to-end-coding-agents)（[Part 2](https://stripe.dev/blog/minions-stripes-one-shot-end-to-end-coding-agents-part-2)），Stripe，2026-02-09 / 2026-02-19。
- [Approved fixtures](https://lexler.github.io/augmented-coding-patterns/patterns/approved-fixtures/)，augmented-coding-patterns。
