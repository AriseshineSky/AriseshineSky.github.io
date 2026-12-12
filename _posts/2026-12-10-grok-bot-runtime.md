---
title: "Grok Bot 的运行时：身份、自己的 Linux 机器、skill 与 cron"
date: 2026-12-10 11:00:00 -0600
categories: [agent-engineering, runtime]
tags: [agent-engineering, agents, runtime, scheduling, permissions, solid-queue]
description: >-
  把 Grok Bot 当产品看没什么信息量，当运行时看就全是可供对照的实现选择：
  一个 bot = 身份 + 自己的 Linux 虚拟机 + 一组 Markdown skill + cycles（cron 叠 webhook），
  外加"按 Slack channel 继承用户权限"这种没做完的鉴权层。每条都给回看时间戳。
---

> 本栏目第 2 篇 · 素材：[The Rise Of AI Coworkers](https://www.youtube.com/watch?v=y1-9yeYLJUo)（Y Combinator，2026-11-14，1:00:06）、[All Code Is Slop (Except Mine)](https://www.youtube.com/watch?v=O_zcc6Xl12g)（AI Engineer，2026-11-14，17:31）。
> 专栏导航：[Agent 工程精读](/learning/agent-engineering/)。

上一篇文章讲的是"怎么让 agent 写对代码"，这一篇讲**这些 agent 跑在什么东西上**。Grok Bot 的宣传语是"AI 同事"：有名字、有身份、有电话号码、有信用卡（YC 场 `0:04`–`0:08`）。把那句营销话剥掉，剩下的是一组相当具体的运行时选择，而且每一条都能在一个 Rails 应用里找到对应物——或者找到"为什么 Rails 默认没有它"。

下面只写从录像里能确认的机制，不补产品文档。字幕由语音识别生成，产品名常被写成 "Graph Bot / Graff Bot / Rockbot"，统一按 Grok Bot 记。

## TL;DR

- **bot 不是会话，是同事**：它需要自己的机器，而不是借你的终端。"我们日常并不通过 MCP 干活，所以重要的是它能用和我们一样的工具"——这句话解释了为什么每个 bot 要一台机器，而不只是一个 tool schema（`2:18`–`2:26`）。
- **每个 bot 有自己的 context 和 skill 集合**——这是"多 bot"而不是"多窗口"的根因（`8:03`–`8:09`）。
- **cycles = 叠在 skill 文件上的 cron + webhook**：她给出的调度定义只有这一句（`8:05`–`8:15`）。没有 DAG、没有事件溯源，就是定时器加回调。
- **云代理各自一台虚拟机**：Cursor cloud agent 有自己的 VM，因此可以在"自己那台机器"上跑 Grok Bot 程序（`23:43`–`23:49`）。
- **鉴权是没做完的一块**：identification / permission / authentication / authorization 她明确说"还有很多要做"（`16:07`–`16:19`）；目前的实现是**按 Slack channel 的权限继承用户权限**（`17:12`–`17:19`）。
- **外层循环负责规模化**：每次发版，Grok Bot 自动开一个 Cursor project 去 fuzz 构建、按 bug 开 PR、自动合并（`16:06`–`16:52`，AI Engineer 场）。

<details markdown="1">
<summary>English · TL;DR</summary>

- **A bot is a colleague, not a session.** It needs its own machine rather than borrowing your shell: "we don't work with MCPs every day, so it's important that they can use and operate the same tools" (`2:18`–`2:26`).
- **Each bot has its own context and its own set of skills** — the reason to run many bots rather than many tabs (`8:03`–`8:09`).
- **Cycles are crons with webhooks on top of the skill files** (`8:05`–`8:15`). No DAG, no event sourcing: a timer plus a callback.
- **Cloud agents get their own VM**, so the Grok Bot program can run on that machine (`23:43`–`23:49`).
- **Auth is unfinished.** Identification, permission, authentication and authorization are named as open problems (`16:07`–`16:19`); what exists is per-Slack-channel permissions inherited from the user (`17:12`–`17:19`).
- **The outer loop does the scaling:** each release spins up a Cursor project that fuzzes the build, opens a PR per bug and auto-merges (`16:06`–`16:52`, AI Engineer talk).

</details>

## 一、为什么是"自己的机器"，而不是"更多工具"

这是整场最实的一个判断。她说的不是"给 agent 一堆 MCP server"，而是反过来的：**人类的工作方式不是每天调工具协议，所以 agent 也应该能坐在一台机器前，用同样的 shell、同样的浏览器、同样的 CLI**（`2:18`–`2:26`）。

推论有三条，都能直接落到架构上：

1. **工具集合的边界 = 那台机器的边界**。你不需要为每个能力写一个 tool，只需要保证机器上有那个能力。
2. **状态住在机器里**，不在对话里。于是"重启对话"不等于"丢上下文"。
3. **多 bot 的成本是"多台机器"**，而不是"多份 prompt"。这也解释了为什么她的团队把资源问题当成基础设施问题而不是提示词问题。

对照 Rails：这条正好是反过来的一面。Rails 应用的默认假设是"进程无状态、状态进数据库"，而 agent 运行时的默认假设是"agent 有自己的一台有状态机器"。做 agent 功能时如果照搬 Rails 的无状态假设，就会不停地往 prompt 里塞上下文来模拟"它还记得"。

<details markdown="1">
<summary>English · Why a machine, not more tools</summary>

The claim is inverted from the usual agent-tooling story: humans don't spend their day calling tool protocols, so agents should be able to sit at a machine with the same shell, browser and CLI (`2:18`–`2:26`).

Three consequences: **the tool boundary is the machine boundary** (you don't need a tool per capability, just the capability on the box); **state lives in the machine, not the conversation**, so restarting a chat doesn't lose context; and **cost of many bots is many machines**, not many prompts.

Rails assumes stateless processes with state in the database. Agent runtimes assume a stateful machine per agent. Copy the Rails assumption into an agent feature and you'll spend your life stuffing context into prompts to simulate memory.

</details>

## 二、cycles：调度的最小可行实现

她给的定义短到可以当规格说明：

> 每个 bot 有自己的 context 和 skill，"cycles 有点像 cron 加上 webhook，叠在 skill 文件上面"（`8:05`–`8:15`）。

拆开来只有三个部件：

- **skill 文件**：Markdown，描述一个可复用流程（怎么 review、怎么复现 bug）。她也说过 skill 可以放在项目里（YC 场 `47:02`–`47:05`）。
- **cron**：定时触发。
- **webhook**：事件触发。

值得注意的是她**没有**描述的东西：没有工作流 DSL、没有步骤编排引擎、没有重试语义的定义。也就是说，这套东西的复杂度被刻意压在"文件 + 定时 + 回调"三件套里——这跟 Rails 里 `Solid Queue` 的 recurring tasks 是同一个量级的设计。

<details markdown="1">
<summary>English · Cycles: the minimum viable scheduler</summary>

Her definition is short enough to be a spec: each bot has its own context and skills, and "cycles are kind of like crons with webhooks on top of the skill files" (`8:05`–`8:15`).

Three parts only: **skill files** (Markdown describing a reusable procedure — review, reproduce a bug; also stored per project, `47:02`–`47:05`), **cron**, **webhook**.

Notably absent: a workflow DSL, a step-orchestration engine, retry semantics. Complexity is deliberately capped at file + timer + callback — the same order of magnitude as a `Solid Queue` recurring task.

</details>

## 三、内层循环与外层循环

她的模型是一个双层结构，这个词在 AI Engineer 那场里出现过：

- **内层循环**：你和 agent 交互、改代码、验证。质量由上一篇文章的四层环境决定。
- **外层循环**：用 routines / connectors 去调度**大量** cloud agent 和 project（`16:06`–`16:18`）。

外层循环的具体例子（`16:06`–`16:52`）：每次发新版本，Grok Bot 自动开一个 Cursor project，把整个构建当作真实用户去用一遍、找 bug，为每个 bug 开一个 PR 并自动合并。她特意补了一句前提：**之所以敢自动合并，是因为代码库足够干净，PR 默认就是能过的**（`16:44`–`16:52`）。

YC 场给了另一个例子：一个叫 Sandy 的 bot 每天接收数千条用户评价，把其中大量小 bug"复现、修复、合并"掉，凌晨三点自动出现（`53:52`–`54:08`）。她也划了边界：不是所有东西都该这样，"改用户每天看到的主界面像素"就必须慢下来，团队宁可等久一点也不发（`54:31`–`55:04`），并且她把 agent 工厂主要指向**支持与修 bug**，而不是新功能开发（`56:03`–`56:22`）。

<details markdown="1">
<summary>English · Inner and outer loops</summary>

Two layers: the **inner loop** (you and one agent editing and verifying code, governed by the four-tier environment) and the **outer loop** (routines and connectors driving many cloud agents and projects, `16:06`–`16:18`).

Concrete outer-loop example (`16:06`–`16:52`): on every release, Grok Bot starts a Cursor project that exercises the build as a real user, then opens a PR per bug and auto-merges — possible only because the codebase is clean enough that PRs pass by default (`16:44`–`16:52`).

YC adds Sandy, a bot ingesting thousands of daily user reviews, reproducing, fixing and merging the small bugs at 3 AM (`53:52`–`54:08`). With an explicit boundary: nothing that changes "the main pixels" users see every day gets that treatment; the team waits longer than comfortable before shipping (`54:31`–`55:04`), and she aims her factories at support and bug-fixing rather than feature work (`56:03`–`56:22`).

</details>

## 四、权限：唯一明确说"还没做完"的一层

这一段值得单独摘出来，因为它是整套架构里最容易被跳过、也最容易出事的部分。

- 她原话的意思是：identification / permission / authentication / authorization 这几件事"还有很多要做"（`16:07`–`16:19`）。
- 目前的做法**不是**给 bot 一套独立权限，而是**继承**：bot 在某个 Slack channel 里的权限，来自与之交互的那个用户的权限（`17:12`–`17:19`）。她举的例子是自己作为家庭医生时的授权范围。

这就是"agent 身份"这类问题的现实形态：**权限模型不是设计出来的，是从已有身份系统里借来的**。借法的优点是立刻可用、语义可解释；缺点是审计和最小权限都很难做——bot 拿到的其实是"某个人的影子权限"。

<details markdown="1">
<summary>English · Permissions: the explicitly unfinished layer</summary>

Identification, permission, authentication and authorization remain open work (`16:07`–`16:19`). What exists is **inheritance**: a bot's permissions in a Slack channel come from the user it is acting for (`17:12`–`17:19`).

That's the realistic shape of agent identity: the permission model isn't designed, it's borrowed from an existing identity system. Usable immediately and interpretable; but auditing and least-privilege are hard, because a bot effectively holds a person's shadow permissions.

</details>

## 五、数字与口径

同一个人在不同场合给的数字不一样，先记清楚再引用：

| 指标 | 数字 | 出处 |
| --- | --- | --- |
| 她个人 PR 数 | 3000/月（"上个月"） | AI Engineer `0:42` |
| 她个人 PR 数 | 2000+ → 4000+/月（主持人转述、她未否认） | YC `22:48`–`22:50`、`52:25`–`52:27` |
| 团队 PR 数 | 11000/月进生产 | AI Engineer `13:37` |
| 月贡献人数 | 227 人至少提过一个 PR | AI Engineer `14:06`–`14:11` |
| 被取消的 PR | 约 0.5%，且相对下降 | AI Engineer `14:16`–`14:27` |

三处差别不是矛盾，是**时点与口径不同**（个人 vs 团队、宣传场 vs 技术场）。写文章时最好只引一条并标时间，不要把它们混成一个"增长曲线"。

<details markdown="1">
<summary>English · Numbers and their provenance</summary>

| Metric | Value | Source |
| --- | --- | --- |
| Her PRs | 3,000/month | AI Engineer `0:42` |
| Her PRs | 2,000+ → 4,000+/month (interviewer's framing, uncontested) | YC `22:48`–`22:50`, `52:25`–`52:27` |
| Team PRs | 11,000/month to production | AI Engineer `13:37` |
| Monthly contributors | 227 people with at least one PR | AI Engineer `14:06`–`14:11` |
| Cancelled PRs | ~0.5%, trending down relatively | AI Engineer `14:16`–`14:27` |

The differences are dates and scopes, not contradictions. Cite one with its timestamp; don't fuse them into a growth curve.

</details>

## 六、Rails 侧的映射表

| 运行时要素 | Rails 里最近的东西 | 差距 / 要补的 |
| --- | --- | --- |
| cycles（cron + webhook） | `Solid Queue` recurring tasks + 一个 webhook controller | 缺"按 agent 隔离"的队列与配额；concurrency key 要按 bot 分 |
| skill 文件 | `.rubocop.yml`、`AGENTS.md`、`docs/` 里的流程文档 | 缺版本化与生效范围（哪个目录用哪个 skill）；用路径约定比全局文件可靠 |
| 每个 bot 一台机器 | Kamal 的容器 + 每 agent 一个目标 | 沙箱与密钥隔离；别让所有 bot 共用一套 `master.key` |
| 权限继承用户 | `Current.user` + Pundit/CanCan | bot 的写操作要能追溯到"代表谁"；审计表必须记录 actor 与 impersonated user |
| 云代理自己的 VM | 本地 devcontainer / CI runner | 有 VM 才有"安装任意工具"的自由；回到纯 tool-calling 会立刻失去这个能力 |
| 验证工件 | system spec 截图、`log/test.log`、trace | 把工件留在 CI 里并附进 PR，agent 和人看同一份 |

<details markdown="1">
<summary>English · Mapping onto Rails</summary>

| Runtime element | Nearest Rails thing | Gap |
| --- | --- | --- |
| Cycles (cron + webhook) | `Solid Queue` recurring tasks + a webhook controller | No per-agent queues or quotas; key concurrency by bot |
| Skill files | `.rubocop.yml`, `AGENTS.md`, process docs | No scoping by directory; path conventions beat one global file |
| One machine per bot | Kamal containers, one destination per agent | Sandboxing and secret isolation; don't share `master.key` |
| Permissions inherited from a user | `Current.user` + Pundit/CanCan | Bot writes must be attributable; audit actor and impersonated user |
| Cloud agent VM | devcontainer / CI runner | A real VM gives "install anything"; pure tool-calling gives that up |
| Verification artifacts | system-spec screenshots, traces, logs | Keep them in CI and attach to PRs so agent and human see the same thing |

</details>

## 七、别照抄的三点

1. **"自动合并"是结果，不是起点。** 她的前提是 PR 默认能过（`16:44`–`16:52`）。没有那个前提，自动合并只是自动制造噪音。
2. **产品细节不算机制。** 电话号码、信用卡这些设定是给人用的产品包装；对后端工程师有意义的只有"独立身份 + 独立机器 + 独立上下文"。
3. **访谈与演讲的数字口径不同。** 引用时带上场合与时间戳，不要跨场做加减。

<details markdown="1">
<summary>English · Three things not to copy</summary>

1. **Auto-merge is an outcome, not a starting point.** Its precondition is PRs that pass by default (`16:44`–`16:52`).
2. **Product details aren't mechanisms.** Phone numbers and credit cards are packaging; what matters to backend engineers is identity + machine + context, separately owned.
3. **Talks and interviews use different scopes.** Quote with venue and timestamp; don't do arithmetic across them.

</details>