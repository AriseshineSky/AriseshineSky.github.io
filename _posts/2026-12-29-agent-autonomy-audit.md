---
title: "把监督换成验证：116 个 Pi 会话的 AI 工作流审计，与一套自主交付闭环"
date: 2026-12-29 09:30:00 -0600
categories: [agent-engineering, workflow]
tags: [agent-engineering, agents, workflow, verification, skills, automation, pi, session-audit]
description: >-
  把一条 56 分钟的访谈和本机 116 个 Pi 会话放在一起看：agent 不缺执行力（730 条用户消息对 17,039 条工具结果），
  缺的是最后一公里——66 次 commit/push、52 次 pull、30 次 continue、19 个会话以提交请求收尾、17 个以问号收尾。
  本文按自动化收益排出 8 个监督瓶颈，逐个给出自主执行 → 验证 → 修复 → 再验证的闭环，
  并把可复用部分落成两个 Skill 与三个自动检查（其中检查已接进 build/CI）。
---

> 本栏目第 7 篇 · 素材一：[All Code Is Slop (Except Mine)](https://www.youtube.com/watch?v=O_zcc6Xl12g)（Lauren Tan，AI Engineer，2026-11-14，17:31）。
> 素材二（B 站搬运 [BV1vb1fz4EDA](https://www.bilibili.com/video/BV1vb1fz4EDA) 的原视频）：[SpaceX AI engineer Lauren Tan part 2](https://www.youtube.com/watch?v=vFYVF7IC8Zw)（Ai insider，2026-09-11，55:06）；同场 [part 1](https://www.youtube.com/watch?v=I_oMJk6barY)。原视频标题里没有 "best use of AI"，那是开场第一句（`0:00`）。
> 数据：本机 `~/.pi/agent/sessions` 在 **2026-10-03 → 2026-12-30** 的 **116 个会话**、**730 条用户发言**、**17,039 条工具结果**；复算脚本 `~/.pi/agent/scripts/pi-workflow-audit.py`。
> 前置：[把 slop 变成金子](/posts/lauren-tan-slop-into-gold/) · [Guides 与 Sensors](/posts/agent-harness-guides-sensors/) · [信任阶梯](/posts/agent-trust-ladder/) · [自动合并的三道门槛](/posts/agent-merge-gates/)。

Lauren Tan 那场 17 分钟的演讲讲的是"四层环境"：把规范从 `AGENTS.md` 搬进 linter、类型系统、依赖图和验证工件。B 站这条 56 分钟的访谈讲的是同一件事的另一半——**一个工程师怎么从"盯着 agent 每一步"走到"睡醒只看合并结果"**。前者回答环境长什么样，后者回答这条路怎么走、每一步拿什么当证据。

这篇文章做两件事。第一，把它讲过的机制按原视频时间戳拆开，确认 B 站那条到底对应哪条原视频。第二，用本机 12 周的真实会话数据做一次审计：**人到底在哪些环节被叫回来**，按自动化收益排序，每个环节给出完整的自主执行、结果验证、错误修复、重新验证流程；能程序化的写成检查，能复用的沉成 Skill，最后明确哪些决策仍然必须留给人。

## TL;DR

- **B 站那条 56 分钟视频的原视频不是《All Code Is Slop》**，是 Ai insider 2026-09-11 传的 [SpaceX AI engineer Lauren Tan part 2](https://www.youtube.com/watch?v=vFYVF7IC8Zw)（55:06）。B 站帧里的字幕 "the best use of AI is really…" 与它 `0:00` 的英文转写逐词对得上；"the best use of AI" 是开场白，不是标题。
- **视频的主线是"先验证、再自动化"**：第一个该建的 skill 是 verification skill（`6:03`）；没有它你就是人肉 verifier（`8:50`）；每次被 agent 气到都写成 pstack 的一条规则（`13:25`）；skill 的单元测试是 eval（`17:49`）；本地可信后才上云 agent 和外循环（`23:20`、`26:35`）。
- **我的执行量远大于监督量，但监督点高度集中**：116 个会话里 730 条用户消息对 17,039 条工具结果；其中 **66 次** commit/push 请求（31 次原文就是 `commit and push`）、**52 次**拉取最新、**30 次** continue/继续、**17 次**测试/验证。
- **会话尾巴暴露了同一个缺口**：19 个会话以 `commit and push` / 拉取代码收尾，17 个会话最后一条 assistant 消息以问号结尾，24 个会话最后一句在问「要我… / 需要我… / Want me to… / 要不要…」。agent 做完了活，但没有替自己收尾。
- **自动化收益排序**：① 自动提交推送（含 pull/rebase）→ ② 不再中途停下问下一步 → ③ 把验收搬回 agent（自我验证）→ ④ 批处理 QA（em-listing 占全部用户发言的 40%）→ ⑤ 每次纠错落成检查 → ⑥ 跨会话并发与上下文 → ⑦ 远端部署/cron 运维 → ⑧ 重复数据入口归一化。
- **已经落地的机制**：两个 Skill（`autonomous-delivery`、`blog-post-delivery`）、一个可复算的会话审计脚本（`~/.pi/agent/scripts/pi-workflow-audit.py`）、一个增量文章检查器（`tools/check_posts.py`，已接进 `tools/test.sh` 与 Pages workflow）。
- **留给人的只剩四类**：业务政策（定价/上下架）、主观审美、账号与花钱、不可逆生产操作/冲突需求。其余都该由 agent 自己做完、自己检查、自己交付并对证据负责。

<details markdown="1">
<summary>English · TL;DR</summary>

- **The 56-minute Bilibili video is not *All Code Is Slop*.** Its original is [SpaceX AI engineer Lauren Tan part 2](https://www.youtube.com/watch?v=vFYVF7IC8Zw) (Ai insider, 2026-09-11, 55:06); the burned-in subtitle "the best use of AI is really…" matches the English transcript at `0:00`. "the best use of AI" is the opening line, not the title.
- **The talk's spine is verify first, automate second**: the first skill to build is a verification skill (`6:03`); without it you are the verifier (`8:50`); every time an agent annoys you, turn it into a pstack rule (`13:25`); an eval is a unit test for a skill (`17:49`); only after local trust come cloud agents and the outer loop (`23:20`, `26:35`).
- **I execute a lot and supervise at a few concentrated points**: 730 user messages against 17,039 tool results across 116 sessions — but 66 commit/push asks (31 literally `commit and push`), 52 pull-latest asks, 30 continue asks, 17 test/verify asks.
- **Session endings show one gap**: 19 sessions end with a commit/pull ask, 17 end with an assistant message ending in `?`, and 24 end with an offer like "Want me to… / 要我… / 需要我…". The work is done; the agent just doesn't close it.
- **Automation ROI order**: (1) auto commit/push with pull/rebase → (2) never stop mid-task to ask for the next step → (3) move acceptance back to the agent → (4) batch QA (em-listing is 40% of all user turns) → (5) turn every correction into a check → (6) cross-session concurrency/context → (7) remote deploy/cron ops → (8) normalize repetitive data input.
- **Shipped with this post**: two skills (`autonomous-delivery`, `blog-post-delivery`), a reproducible session audit script (`~/.pi/agent/scripts/pi-workflow-audit.py`), and an incremental post checker (`tools/check_posts.py`, wired into `tools/test.sh` and the Pages workflow).
- **Only four human-decision classes remain**: business policy (pricing/listing), subjective taste, accounts/money, and irreversible production actions or conflicting requirements. Everything else should run end-to-end with evidence.

</details>

## 一、先找原视频：B 站那条 56 分钟访谈是谁的哪一场

B 站视频 [BV1vb1fz4EDA](https://www.bilibili.com/video/BV1vb1fz4EDA) 的标题是「看完土豆姐这期近 1 小时的访谈…」，时长 3369 秒（56:09）。只看标题认不出原视频，所以对三条线索做交叉验证：

1. **字幕逐词匹配**：B 站前几秒的画面上烧录字幕是 `that the best use of AI is really` / 「AI 最好的用法其实是」。在 Ai insider 的 [SpaceX AI engineer Lauren Tan part 2](https://www.youtube.com/watch?v=vFYVF7IC8Zw) 的英文转写里，`0:00` 正是 "Um, personally I think that uh the best use of **you of AI is really** as like a like a pair like someone you're pair programming with…"。
2. **画面匹配**：B 站 10:00 的画面是 Cursor 里打开的 `.cursor/skills/client/control-glass/SKILL.md`，18:00 是 tldraw 白板上的 "how do I trust my agents more? / verification / high quality skills… / Dune"；这两段分别对应 part 2 的 `7:23`–`13:17`（control-glass skill）和 `37:50`–`42:10`（Dune 的 CI 禁令）。
3. **时长/来源**：part 2 是 3306 秒（55:06），B 站 3369 秒（含片头/片尾），B 站标题里的「土豆姐」就是 Lauren Tan（@poteto，poteto = 土豆）。

所以原视频的准确坐标是：

| 视频 | 频道 | 日期 | 时长 | 关系 |
| --- | --- | --- | --- | --- |
| [SpaceX AI engineer Lauren Tan part 2](https://www.youtube.com/watch?v=vFYVF7IC8Zw) | Ai insider | 2026-09-11 | 55:06 | **B 站这条视频的原片**；开场就是 "the best use of AI…" |
| [SpaceX AI engineer, Lauren Tan](https://www.youtube.com/watch?v=I_oMJk6barY) | Ai insider | 2026-09-11 | 55:30 | 同场另一段（含 React Compiler 发布开场） |
| [All Code Is Slop (Except Mine)](https://www.youtube.com/watch?v=O_zcc6Xl12g) | AI Engineer | 2026-11-14 | 17:31 | 用户同时给的 YouTube 链接；讲四层环境与 Dune 的 4 条禁令 |
| [The Rise Of AI Coworkers](https://www.youtube.com/watch?v=y1-9yeYLJUo) | Y Combinator | 2026-11-14 | 1:00:06 | 运行时那一侧（身份、机器、skill、cycles），已在[第 2 篇](/posts/grok-bot-runtime/)精读 |

"the best use of AI" 不是 YouTube 标题，而是她回答第一个问题时的原话：**最好的用法是像一个结对编程的伙伴，而不是取代写代码，或者更糟——把你的思考外包出去**（`0:00`）。这句开场白恰好是整场访谈的论点：结对意味着一起对结果负责，而不是把代码丢给你之后自己消失。

<details markdown="1">
<summary>English · Finding the original video</summary>

The Bilibili upload (BV1vb1fz4EDA, 56:09) is a Chinese-subtitled re-cut of Ai insider's [SpaceX AI engineer Lauren Tan part 2](https://www.youtube.com/watch?v=vFYVF7IC8Zw) (2026-09-11, 55:06). Three checks agree: the burned-in subtitle at 0:00 matches the English transcript verbatim ("that the best use of AI is really…"); the frames at 10:00 and 18:00 match the control-glass skill section (`7:23`–`13:17`) and the Dune tldraw whiteboard (`37:50`–`42:10`); and the durations line up after trimming.

"the best use of AI" is not a title — it is her opening line: the best use of AI is a pair-programming partner, not a replacement for writing code or, worse, outsourcing your thinking (`0:00`). That framing is the thesis of the whole talk: pairing means shared responsibility for the result.

</details>

## 二、视频里的自主执行与验证机制

把她 55 分钟里讲机制的部分抽出来，是五条可以照着做的动作，而不是"多信任模型"这种态度。

### 2.1 第一件要建的东西是 verification skill

她的原话是「最重要的、你应该拥有的 skill 是验证」(`5:33`，part 1 / `6:03`，part 2)。这里的验证不是跑一下单测，而是**像用户一样操作真实应用**：启动 dev build、驱动浏览器或 CLI、读 console error、截图、抓 CPU trace / heap snapshot（`6:10`–`6:30`）。原因很直接：代码生成得再快，不实际跑起来看，就不会知道它**真的**能不能用。

她讲了一个第一周的故事（`7:23`–`9:22`）：做一个性能相关的 React 应用时，agent 每次都很自信地指一个"凶手"，但每次都不是；她只能自己打开 DevTools、下 trace、再丢回给 agent。转折点是她意识到——**没有 verification skill 的时候，你就是那个 verifier**（`8:50`）：agent 写完，你去点、你去截屏、你去把 console error 粘回去，于是你永远在循环里，也永远没法并行。

于是她写了第一个 skill：`control-glass`（`9:22`–`10:03`）——告诉 agent 怎么启动 dev build、怎么连 Chrome DevTools Protocol、怎么截屏、怎么拿 console error 和 trace；再后来是 feature map：一张"产品的每个功能从哪个入口进去"的地图，让 agent 收到模糊的 bug 报告时能自己找到页面（`10:11`–`13:17`）。

<details markdown="1">
<summary>English · Build the verification skill first</summary>

Her claim is blunt: the most important skill to build is verification (`5:33` / `6:03`). Not "run the unit tests" — drive the real product like a user: start a dev build, drive the browser or CLI, read console errors, take screenshots, collect CPU traces or heap snapshots (`6:10`–`6:30`).

In her first week story (`7:23`–`9:22`) the agent confidently named the wrong culprit again and again; she had to open DevTools, download traces, and feed them back by hand. The turning point: **if you don't have a verification skill, you are the verifier** (`8:50`). You stay in the loop, so you cannot parallelize.

So she built `control-glass` first (`9:22`–`10:03`): how to launch the dev build, attach CDP, screenshot, collect console errors and traces. Later came a feature map — how the agent can reach every feature from a vague bug report (`10:11`–`13:17`).

</details>

### 2.2 每次纠正都搬进环境，而不是留在对话里

她坦言 pstack 不是设计出来的，是**被 agent 气出来的**：早期她一直在"挑刺"——这个功能坏了、这里又不对——然后发现 agent 会理直气壮地说出和代码相反的事实。她的反应是：把每次失败写成一条规则，写进 skill（`13:25`–`17:06`）。skill 只是 Markdown（`16:01`–`16:19`），但它是高密度上下文：把"哪些错不能再犯"写成可复用的 token。

这跟 [四层环境](/posts/lauren-tan-slop-into-gold/)里的结论是同一件事，只是这里有了操作形态：

- **能用代码/检查表达的，绝不留在散文里**：Grok Bot 的 Dune 框架里，`useEffect` 被从产品代码里禁用，99% 的代码注释被禁用（`37:50`–`39:43`）；Electron 的 `main` 与 `renderer` 靠 CI 的 import 分析禁止互相引用（`40:01`–`42:10`）。
- **硬约束优先于软规则**（`44:25`–`47:13`）：CI 检查、编译器诊断、import 分析是硬的；rules/skills 是软的。她的自检问题很具体：**代码评审里每一条评论，问自己"这能不能变成一条规则、一个 CI failure，或者让这个错误根本写不出来？"**（`46:49`–`47:02`）。
- **代码库是花园，反模式是杂草**：agent 会模仿它看到的模式（社区里"organic architecture"那段，`32:04`–`34:57`）。她把整个 Grok Bot 重构成对 agent 友好的结构，之后才敢说"我已经不需要读代码了"（`34:28`–`34:35`）。

<details markdown="1">
<summary>English · Move every correction into the environment</summary>

pstack was not designed; it was extracted from her nagging the agent. Early on she kept nitpicking—"this feature broke", "that's wrong"—and the agent kept confidently stating the opposite of what the code did. Her response: turn every failure into a rule in a skill (`13:25`–`17:06`). A skill is just Markdown (`16:01`–`16:19`), but it is signal-dense context: reusable tokens about which mistakes must not recur.

Same principle as the [four layers](/posts/lauren-tan-slop-into-gold/), now with an operating form:

- **If code can enforce it, don't keep it in prose.** In Grok Bot's Dune framework `useEffect` is banned from product code and 99% of comments are banned (`37:50`–`39:43`); an import-analysis CI check forbids Electron main/renderer cross-imports (`40:01`–`42:10`).
- **Hard constraints beat soft rules** (`44:25`–`47:13`): CI checks, compiler diagnostics, import analysis are hard; rules and skills are soft. Her test for every review comment: **can this become a rule, a CI failure, or something the model cannot even write?** (`46:49`–`47:02`).
- **The codebase is a garden; anti-patterns are weeds.** Agents copy what they see ("organic architecture", `32:04`–`34:57`). She refactored Grok Bot to be agent-friendly before claiming she no longer had to read the code (`34:28`–`34:35`).

</details>

### 2.3 eval 是 skill 的单元测试，skill 也要爬山

"我怎么知道我的验证循环是好的、skill 没坏？" 她的答案是 **eval**：把 skill 当成被测单元，写一个 rubric，spawn 一批子 agent 去跑，让它们评分，看 skill 改动前后行为是否变化；还能跨模型比较（`17:49`–`19:55`）。在 pstack 里这叫 Eval playbook，然后可以用 `/loop` 反复 hill climb，直到 eval 全绿（`21:13`–`21:59`，part 1 `21:41`）。

她补了一句很反自动化鸡汤的话：**维护 skill 需要大量 taste 和观察**（`20:08`–`20:46`）。skill 不是写完就完事，它随产品变化需要维护；好的 skill 和坏 skill 的区别，来自你有没有像看同事写代码那样观察 agent 的失败模式。

<details markdown="1">
<summary>English · Evals are unit tests for skills</summary>

How do you know your verification loop is good and your skills are not stale? Her answer is **evals**: treat the skill as the unit under test, write a rubric, spawn sub-agents to execute it and grade the result, compare before/after and across models (`17:49`–`19:55`). In pstack it's the Eval playbook, and `/loop` keeps hill-climbing until everything is green (`21:13`–`21:59`, part 1 `21:41`).

She adds an anti-hype line: **maintaining skills takes a lot of taste and observation** (`20:08`–`20:46`). Skills track a changing product and must be maintained; the difference between a good and a bad skill comes from watching agent failure modes the way you'd watch a colleague code.

</details>

### 2.4 本地 → 云 agent → 外循环：信任是一级一级挣的

顺序不能跳。她的主张是：先在本地把 verification 循环跑通，让 agent 对"写对代码"负责（`26:35`–`27:25`）；再把循环搬到云上——她举了 `Benny` 的例子：一个云 agent 收到用户报告后，在**自己的机器**上用同一套 control-glass skill 复现 bug、确认是否其实已被修过，再把结论丢回来（`23:20`–`26:17`）；最后才是让多个 agent 从 bug 报告、CI、issue 这些信号里接活，长出"自动修复 → 附带证据 → 验证后合并"的外循环（`27:25`–`27:43`）。她也警告：**在本地都不信任 agent 时直接开一百个，只是在批量生产垃圾 token**（`26:40`–`27:02`），而且把厨师比喻摆在这里——你是 head chef，负责设计厨房，不是替每个 line cook 切菜（`22:38`–`23:14`）。

成本那一侧她也说得很直：Grok Bot 团队 token 不限量，但验证本来就该花 token——她引用过"70% 的 token 花在验证上"（[第 1 篇](/posts/lauren-tan-slop-into-gold/) `11:53`–`12:22`）；访谈里她说 ROI 来自投资在让整个团队（包括 PM、设计师）都能在同一个 codebase 上贡献（`47:44`–`52:21`）。

<details markdown="1">
<summary>English · Local → cloud agents → outer loop</summary>

The order is not optional. First get the local verification loop right so the agent is responsible for *correct code* (`26:35`–`27:25`). Then move the same loop to cloud agents: her `Benny` example receives a user report, reproduces the bug on **its own machine** using the same control-glass skill, checks whether it was already fixed, and reports back (`23:20`–`26:17`). Only then do multiple agents consume signals (bug reports, CI, issues) and form an outer loop of fix → evidence → merge (`27:25`–`27:43`). Her warning: **if you don't trust the agent locally, spawning a hundred just produces slop token at scale** (`26:40`–`27:02`); the chef analogy belongs here — you are the head chef designing the kitchen, not chopping for every line cook (`22:38`–`23:14`).

On cost: Grok Bot has unlimited tokens, but verification is where tokens should go — she cited a third party's "70% of daily tokens on verification" ([post 1](/posts/lauren-tan-slop-into-gold/) `11:53`–`12:22`), and in this talk frames ROI as investing in the codebase and skills so the whole team (PMs, designers) can contribute (`47:44`–`52:21`).

</details>

### 2.5 把访谈翻译成一张检查表

| 访谈里的机制 | 对应四层/两轴 | 落地形态 | 时间戳 |
| --- | --- | --- | --- |
| 先建 verification skill | L3 sensor（inferential + computational） | 启动/截图/trace/console 的 skill | `6:03`、`8:50` |
| 每次被气到 → 写一条 skill 规则 | L4 前馈，逐步升级到 L1/L2 | pstack / `AGENTS.md` / skill | `13:25`–`17:06` |
| 能用 lint/CI 的不用散文 | L2 computational sensor | Dune 禁令、import 分析、编译诊断 | `37:50`–`47:13` |
| eval 当 skill 的单元测试 | 验证验证本身 | rubric + subagent + 多模型 + `/loop` | `17:49`–`21:59` |
| 本地验证 → 云 agent → 外循环 | 信任阶梯 L1→L4→L5 | control-glass + 云机器 + 自动修复 PR | `23:20`–`27:43` |
| 改造代码库让 agent 友好 | L1 结构前馈 | 目录按 feature 聚合、依赖方向约束 | `32:04`–`34:57`、`40:01`–`42:10` |

<details markdown="1">
<summary>English · The talk as a checklist</summary>

| Mechanism | Layer / axis | Artifact | Timestamp |
| --- | --- | --- | --- |
| Build the verification skill first | L3 sensor (inferential + computational) | launch/screenshot/trace/console skill | `6:03`, `8:50` |
| Every annoyance → a skill rule | L4 feedforward, escalating to L1/L2 | pstack / `AGENTS.md` / skill | `13:25`–`17:06` |
| If lint/CI can enforce it, don't write prose | L2 computational sensor | Dune bans, import analysis, compiler diagnostics | `37:50`–`47:13` |
| Evals as unit tests for skills | verifying the verifier | rubric + subagents + multi-model + `/loop` | `17:49`–`21:59` |
| Local verify → cloud agents → outer loop | trust ladder L1→L4→L5 | control-glass + cloud VM + fix PRs | `23:20`–`27:43` |
| Refactor the codebase to be agent-friendly | L1 structural feedforward | feature-collocated dirs, dependency direction | `32:04`–`34:57`, `40:01`–`42:10` |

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
- 视频类文章必须找到 primary source，记录 URL/日期/时长/时间戳；B 站搬运要能定位原视频；
- 中文正文 + 每节 `<details markdown="1"><summary>English</summary>`；
- 引用源码必须 pin commit/tag，正文用 `` `path:line` ``，用 `tools/source_index.py --threshold 100 --write` 生成/更新源码索引；
- 验证必须依次通过：`python3 tools/check_posts.py` → `bundle exec jekyll b` → `bash tools/test.sh`，再抽查 `_site/`；
- 通过后自动提交推送，push 被拒时 rebase 后重验。

<details markdown="1">
<summary>English · Skill 2: `blog-post-delivery`</summary>

`~/.pi/agent/skills/blog-post-delivery/SKILL.md` captures this repo's rules: read AGENTS.md + column registry + template; for talk posts locate the primary source and record URL/date/duration/timestamps (resolve Bilibili re-uploads to the original); Chinese body with English `<details>` per section; pin source commits/tags, inline `path:line`, generate the source index; verify with `python3 tools/check_posts.py` → `bundle exec jekyll b` → `bash tools/test.sh` and spot-check `_site/`; auto commit/push after green.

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
- [SpaceX AI engineer Lauren Tan part 2](https://www.youtube.com/watch?v=vFYVF7IC8Zw) — Ai insider，2026-09-11，55:06（B 站 [BV1vb1fz4EDA](https://www.bilibili.com/video/BV1vb1fz4EDA) 原片）
- [SpaceX AI engineer, Lauren Tan](https://www.youtube.com/watch?v=I_oMJk6barY) — Ai insider，同场 part 1
- [The Rise Of AI Coworkers](https://www.youtube.com/watch?v=y1-9yeYLJUo) — Y Combinator，2026-11-14，1:00:06
- 本栏目前置：[把 slop 变成金子](/posts/lauren-tan-slop-into-gold/) · [Guides 与 Sensors](/posts/agent-harness-guides-sensors/) · [信任阶梯](/posts/agent-trust-ladder/) · [自动合并的三道门槛](/posts/agent-merge-gates/) · [Grok Bot 的运行时](/posts/grok-bot-runtime/)
- 复算脚本：`~/.pi/agent/scripts/pi-workflow-audit.py`；约定检查：`tools/check_posts.py`；Skill：`~/.pi/agent/skills/autonomous-delivery/SKILL.md`、`~/.pi/agent/skills/blog-post-delivery/SKILL.md`
