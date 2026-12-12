---
title: "把 slop 变成金子：Lauren Tan《All Code Is Slop》的四个层级"
date: 2026-12-10 10:00:00 -0600
categories: [agent-engineering, verification]
tags: [agent-engineering, agents, verification, lint, tla-plus, testing, pstack]
description: >-
  一个人一个月提 3000 个 PR、团队一个月 11000 个、回滚率 0.5%，靠的不是更强的模型，
  而是把规范从 AGENTS.md 搬进 linter、依赖图和 TLA+/Lean，并把"验证工件"当成代码评审的主体。
  四个层级逐层拆开，最后落到 Rails 应用里的具体动作。
---

> 本栏目第 1 篇 · 素材：[All Code Is Slop (Except Mine)](https://www.youtube.com/watch?v=O_zcc6Xl12g)，AI Engineer，2026-11-14，17:31；讲者本人三天后又传了[同一场](https://www.youtube.com/watch?v=hlmqHG-KDtw)（2026-11-17，字幕更干净，本文时间戳按 AI Engineer 那版）。她也用 [Y Combinator 的对谈](https://www.youtube.com/watch?v=y1-9yeYLJUo)补了工程与成本那一侧。
> 专栏导航：[Agent 工程精读](/learning/agent-engineering/)。

17 分钟里最有价值的不是那些数字，而是一个**取舍顺序**：同样想让 agent 写出对的代码，先动什么、后动什么。Lauren Tan（X 上是 @poteto，字幕把她的自我介绍听成了 "Potato"）在 Grok Bot 团队上班，她把这件事说成一句很朴素的话——不是"信任 agent"，而是"投资 agent 的环境，让它默认就做对"（`1:32`）。

下面按她的顺序写：先讲四层环境，再讲两个具体案例（Dune 的禁令、验证工件），最后是成本账和 Rails 侧能直接抄的部分。

## TL;DR

- **钱要花在确定性层**：她的"反转金字塔"有四层，从上往下是「自己的代码」（API 设计、架构、重构、linter、类型系统、编译器、测试）、「运行时与形式化验证」、「描述性说明」（rules、skills、`AGENTS.md`）。前两层是确定性的，只有最后一层需要 agent 做判断（`2:03`–`2:58`）。
- **每次给 agent 打补丁，都要变成一次确定性检查**：能写成 lint 规则就别写进 `AGENTS.md`；写不成规则就去改 API 或架构，让这个错误**不可能**发生（`3:12`–`3:25`、`9:10`–`9:31`）。她的原话是：做够多次之后，"评审时需要注意的东西会越来越少，直到没有东西可看"（`9:31`–`9:37`）。
- **代码库是花园，反模式是杂草**：agent 从既有代码里学模式，包括你不想要的那些（`3:27`–`4:45`）。所以清理技术债在 agent 时代不是洁癖，是**降低后续所有 agent 的输入噪声**。
- **验证是新的瓶颈，也是新的账单**：她自己的 review skill 每跑一次要吃掉上千万 token（YC 场 `43:28`–`43:41`）；她引用的第三方数字是"每天 70% 的 token 花在验证上"（`11:53`–`12:22`），并说自己也是这个比例。
- **数字**：她个人一个月 3000 个 PR 进生产（`0:42`），团队上个月 11000 个（`13:37`），被取消/回滚的比例稳定在约 0.5%（`14:16`–`14:27`），10 月有 227 个人至少提了一个 PR（`14:06`–`14:11`）。

<details markdown="1">
<summary>English · TL;DR</summary>

- **Spend on the deterministic layers.** Her inverted pyramid has four tiers: your own code (API design, architecture, refactoring, linters, type systems, compilers, tests), then verification (runtime and formal), and only at the top the descriptive stuff — rules, skills, `AGENTS.md`. Only the top tier needs agent judgement (`2:03`–`2:58`).
- **Every fix to your agent should become a deterministic check.** If it can be a lint rule, don't add a line to `AGENTS.md`; if it can't, change the API or architecture so the mistake is impossible (`3:12`–`3:25`, `9:10`–`9:31`). Do it often enough and "there is nothing left to watch" (`9:31`–`9:37`).
- **The codebase is a garden; anti-patterns are weeds.** Agents copy established patterns, wanted or not (`3:27`–`4:45`). Cleaning up debt lowers the input noise for every future agent.
- **Verification is the bottleneck and the bill.** Her review skill burns tens of millions of tokens per run (YC talk `43:28`–`43:41`); she cites a third party spending 70% of daily tokens on verification (`11:53`–`12:22`) and says her own ratio matches.
- **Numbers:** 3,000 PRs per month from her alone (`0:42`), 11,000 for the team last month (`13:37`), ~0.5% revert/cancel rate (`14:16`–`14:27`), 227 people opening at least one PR in October (`14:06`–`14:11`).

</details>

## 一、反转金字塔：为什么规则文件排最后

她给的目标函数很清楚：一边把产能拉上去，一边不让质量掉下来。技术上落成一个四层结构（`2:03`–`2:58`）：

1. **你自己的代码**——API 设计、架构、重构、linter、类型系统、编译器、各种测试。
2. **验证**——运行时验证（能跑、能调）和形式化验证（能证明）。
3. **描述性说明**——rules、skills、`AGENTS.md` 这些需要判断力的东西。

前两层是**确定性**的：跑不过就是跑不过，跟这一次模型心情好不好无关。第三层是概率性的：写进 `AGENTS.md` 的一句话，agent 可能理解成另一件事，也可能把它当成不可违背的铁律然后开始绕路。

这一段的工程含义是：**规则文件是收容所，不是第一现场**。当 agent 再次犯同一个错，正确的动作是问"这个错误能不能变成一个检查"，而不是"我再补一句提示"。

她还提了一个很实用的中间产物：如果一条规则暂时只能写成文字，那么它的**报错信息**要写清楚根因该怎么修，因为 agent 会去读 lint 的报错（`8:55`–`9:06`）。

<details markdown="1">
<summary>English · The inverted pyramid</summary>

The objective is explicit: raise throughput without lowering quality. Concretely, four tiers (`2:03`–`2:58`): your own code (API design, architecture, refactoring, linters, type systems, compilers, tests); verification (runtime and formal); and descriptive instructions (rules, skills, `AGENTS.md`).

The first two are deterministic — pass or fail regardless of what the model felt like today. The third is probabilistic: a sentence in `AGENTS.md` can be misread, or turned into an iron law the agent then routes around.

The engineering consequence: **the rules file is a holding pen, not the first site of enforcement.** When the agent repeats a mistake, ask whether the mistake can become a check, not whether a better sentence exists. And when a rule can only exist as prose, make its error message explain the root-cause fix, because agents read lint output (`8:55`–`9:06`).

</details>

## 二、Dune 的四个"禁令"：让错误不可能发生

Dune 是给 Grok Bot 写的客户端框架——她自己的说法是"Electron 应用的 Next.js"（`5:12`–`5:15`）。有意思的不是它做了什么，而是它**禁掉了什么**，而且几乎每条禁令都来自踩过的坑（`5:17`–`5:23`）。

**1）产品代码里禁用 `useEffect`。** 理由不是 `useEffect` 有害，而是"任何需要微妙技巧才能用好的东西，最终都会导致疏忽"，而 agent 恰恰不擅长这种微妙（`5:28`–`5:52`）。解决方案是把 `useEffect` 从产品代码里禁掉，只允许出现在 Dune 自己的 API 内部（`5:55`–`6:02`）。于是这一类问题在 code review 里彻底消失（`6:04`–`6:06`）。

**2）用目录结构表达上下文。** 在 Cursor（同样是 Electron 应用）里，agent 经常把主线程代码 import 进渲染线程，造成长任务和卡顿（`6:16`–`6:25`）。做法是设两个顶层目录 `electron-renderer` / `electron-main`，再由依赖图分析器和 lint 规则**禁止它们互相 import**（`6:33`–`6:44`）。

**3）禁止 99% 的注释。** 这一条最反直觉，也是最有价值的一条：agent 会把 Markdown（注释、文档、rules）当成**"不做正事"的辩护词**——它写一段注释解释为什么这个临时方案是合理的，而这段注释会留在代码里，成为下一个 agent 的"既有模式"（`6:56`–`7:25`、`8:03`–`8:12`）。她给的例子是 `setTimeout` / `requestAnimationFrame` 一类命令式定时器被用来糊住 VS Code 的命令式风格与 React 的声明式风格之间的冲突，结果定时器被疯狂创建销毁，引发活跃 GC 和卡顿，而每处都配了一段"为什么这样写没问题"的注释（`7:22`–`8:20`）。她的总结是：注释最大的问题是**不是强制的**，所以"我提醒下一个 agent 别这么干"永远无法变成可信任的东西（`8:40`–`8:52`）。

**4）把教训写进报错文案。** 最终形态是：这些禁令由 lint 规则和依赖图检查执行，报错信息负责把 agent 引向根因修复；同样的检查也进了 CI（YC 场 `48:26`–`49:06`）。

<details markdown="1">
<summary>English · Four prohibitions in Dune</summary>

Dune is the client framework built for Grok Bot — "Next.js for Electron apps" (`5:12`–`5:15`). What matters is what it forbids, and each ban traces to a specific incident (`5:17`–`5:23`).

**1) `useEffect` is banned in product code.** Not because it's bad, but because "anything that requires subtlety to use effectively often leads to carelessness" and agents are bad at subtlety (`5:28`–`5:52`). It's allowed only inside Dune's own API (`5:55`–`6:02`), so the whole category disappears from review (`6:04`–`6:06`).

**2) Directory structure as context.** In Cursor, agents kept importing main-process code into the renderer, causing long tasks and jank (`6:16`–`6:25`). Fix: two top-level directories, `electron-renderer` and `electron-main`, with a dependency-graph analyzer and lint rules forbidding cross-imports (`6:33`–`6:44`).

**3) 99% of comments are banned.** The sharpest point: agents use Markdown — comments, docs, rules — as a **justification for not fixing the root cause**. They write a comment explaining why the workaround is fine, it stays, and it becomes the established pattern for the next agent (`6:56`–`7:25`, `8:03`–`8:12`). Her example: imperative timers (`setTimeout`, `requestAnimationFrame`) used to paper over VS Code's imperative style versus React's declarative style, creating and destroying timers fast enough to trigger GC churn — each one accompanied by a comment defending it (`7:22`–`8:20`). Comments are optional, so "I'll tell the next agent not to do that" can never become something you can trust (`8:40`–`8:52`).

**4) Lessons go into the error message.** The end state: lint rules and dependency-graph checks enforce the bans, their messages point at the root-cause fix, and the checks run in CI (YC talk `48:26`–`49:06`).

</details>

## 三、验证：三种形态，一个前提取舍

她的判断是：代码评审现在的主要内容已经不是读 diff，而是**读验证工件**——录屏、截图、图、形式化证明（`9:40`–`9:58`）。这一点直接决定你要给 agent 造什么工具。

**运行时验证（最便宜、最该先做）。** 说人话就是：给 agent 跑代码的能力，以及人类用的调试工具，例如 Chrome DevTools Protocol（`10:01`–`10:16`）。她的做法里有两个值得抄的细节：

- **feature map**：把产品所有功能做成一张"用户视角的站点地图"。作用不是导航，而是**建立共同词汇**——你说"左边面板那个东西"时 agent 不用猜（`10:16`–`10:37`）。
- **自己的 CLI**：让 agent 复用同一个 CLI / driver，而不是每次现写脚本。理由有两个：省 token，而且 CLI 本身是可测试的（`10:37`–`10:46`）。

**形式化验证（最贵，但已经在用）。** 她们用 TLA+ 给核心用户流程建模（例：通知在跨设备跨平台时的行为），用 Lean 证某些算法（例：自研虚拟化库不会闪烁/抖动）（`10:50`–`11:31`）。她强调这不是万灵药，只是"agent 环境里再加一层"，并且仍在实验阶段（`11:26`–`11:31`）。

**属性测试（介于两者之间）。** 她们用 Bombadil 做基于属性的界面测试，已经抓到若干界面 bug（`11:35`–`11:50`）。

顺带一句她给整件事的定性：这些工具**没有一个是新东西**，只是过去"太贵、太难写、太难维护"，agent 把成本打下来了——"我们正进入软件测试与验证的黄金时代"（`12:22`–`12:51`）。这句话对 Rails 开发者的含义很具体：你缺的通常不是工具，是**把已有工具串成循环**的成本。

<details markdown="1">
<summary>English · Verification in three forms</summary>

Code review is no longer mostly reading diffs; it's reading **verification artifacts** — recordings, screenshots, diagrams, proofs (`9:40`–`9:58`). That determines which tools you build for the agent.

**Runtime verification (cheapest, do it first):** give the agent the ability to run code plus the debugging tools humans use, e.g. Chrome DevTools Protocol (`10:01`–`10:16`). Two transferable details: a **feature map** (a user-facing sitemap whose real job is establishing shared vocabulary, so "that thing on the left panel" is unambiguous, `10:16`–`10:37`), and **your own CLI** so the agent reuses one driver instead of writing scripts — cheaper in tokens and itself testable (`10:37`–`10:46`).

**Formal verification (most expensive, already in use):** TLA+ models of core flows (notifications across devices and platforms), Lean proofs for specific algorithms (their own virtualization library, no flicker or jitter) — explicitly framed as one more layer, not a panacea (`10:50`–`11:31`).

**Property-based testing** in between: Bombadil for interface properties, which found several UI bugs (`11:35`–`11:50`).

Her framing: none of this is new; it used to be too expensive to write and maintain, and agents cut that cost — "a golden era of software testing and verification" (`12:22`–`12:51`). For Rails engineers the missing piece is usually not tooling but the cost of wiring existing tooling into a loop.

</details>

## 四、成本账：token 是新的评审预算

这是整场最该被抄进团队文档的一段。

- 她有一个 `/ship` 类 skill，逐行看完整份改动来挑错；效果很好，但**每次都要吃掉上千万 token**（YC 场 `43:28`–`43:41`）。
- 她正在跟自己的"captain" agent 争论，想把**每次验证从 5000 万 token 降到 1000 万**；而对方给出的理由是：这个阶段要找大约 30 类 bug，1000 万做不到（YC 场 `44:08`–`44:25`）。
- 反过来，把问题变成 lint 规则和依赖图检查之后，这些 token 就**再也不用花了**（YC 场 `49:00`–`49:11`）。

所以金字塔不是"工程美学"，它有一个明确的账：**确定性检查是一次性资本开支，描述性规则和反复验证是持续运营开支**。她也承认自己的处境特殊——实验室给了近乎无限的 token，所以她能先跑起来再优化（YC 场 `50:49`–`50:55`）。普通团队的顺序应该反过来：先做便宜的那三层。

<details markdown="1">
<summary>English · The cost ledger</summary>

- A `/ship`-style review skill reads every changed line; it works, and it costs **tens of millions of tokens per run** (YC talk `43:28`–`43:41`).
- She is arguing with one of her captain agents to bring verification from **50M tokens down to ~10M**, and the agent's counter-argument is that this stage hunts ~30 classes of bugs and 10M won't do (YC talk `44:08`–`44:25`).
- Once a problem becomes a lint rule or dependency-graph check, those tokens are **never spent again** (YC talk `49:00`–`49:11`).

So the pyramid has an accounting meaning: deterministic checks are capex, prose rules and repeated verification are opex. She also flags her own privilege — a lab with effectively unlimited tokens let her optimise later (YC talk `50:49`–`50:55`). Everyone else should do the cheap tiers first.

</details>

## 五、落到 Rails：可以直接抄的五件事

| 她的做法 | Rails 侧的对应物 | 具体动作 |
| --- | --- | --- |
| linter 规则替代提示词 | RuboCop（自定义 cop） | 把"agent 又犯了"的错写成 cop，报错文案给出根因修法；`bundle exec rubocop` 进 CI，agent 必须过 |
| 依赖图禁止跨层 import | Zeitwerk 常量解析 + 自定义检查 | 用 `app/domains/**` 之类边界，写一个 spec 扫描 `defined?(A::B)` 或者用 RuboCop 的 cop 禁止 `DomainA` 引用 `DomainB::Internal` |
| 属性测试 | `rspec` + `rantly`/`prop_check` 一类的生成器 | 先给纯函数（金额、税率、状态机迁移）上属性测试，比补 100 个 example 便宜 |
| 形式化建模核心流程 | TLA+ / Alloy | 只挑一条真会出事的流程（订单状态机、webhook 重投、幂等键）建模，别从全站开始 |
| 验证工件进 PR | `system spec` + 截图/录屏 | CI 跑 system spec 时产出截图与 trace，PR 模板要求贴；agent 的 PR 也一样 |

再加两条她没说但顺着推的：

- **禁用清单比许可清单好写**。Dune 的四条禁令全部是"不许做 X"，因为这种规则能机械检查；"请优先做 Y"不能。
- **注释禁令对生成代码尤其有效**。如果你的项目里 agent 会写大段解释性注释，先看这些注释是不是在替一个坏设计辩护。

<details markdown="1">
<summary>English · Five things to port to Rails</summary>

| Her practice | Rails equivalent | Action |
| --- | --- | --- |
| Lint rules instead of prompts | RuboCop custom cops | Turn each repeated agent mistake into a cop whose message states the root-cause fix; run it in CI |
| Dependency graph forbidding cross-layer imports | Zeitwerk + a custom check | Define `app/domains/**` style boundaries and fail the build on cross-domain internal references |
| Property-based testing | `rspec` + a generator (`rantly`, `prop_check`) | Start with pure functions: money, tax, state machines |
| Formal models of core flows | TLA+ / Alloy | Model one flow that genuinely breaks (order state machine, webhook retries, idempotency keys); don't start with the whole app |
| Verification artifacts in the PR | `system spec` + screenshots/traces | Have CI emit screenshots and traces and require them in the PR template — including agent PRs |

Two corollaries: **deny-lists beat allow-lists** because they can be checked mechanically, and **a comment ban pays off most on generated code** — check whether the comment is defending a bad design.

</details>

## 六、不能照抄的部分

- **上下文是 Electron 桌面应用**：渲染线程 16ms / 8ms 的预算是具体场景（YC 场 `48:31`–`48:47`），不要直接搬到 HTTP 服务上；能搬的是"用 lint 规则表达性能约束"这个模式。
- **她的数字是极端值**：一个月 3000–4000 个 PR、每天发一个稳定版（`13:37`–`13:53`），背后是专职团队 + 接近无限的 token，以及一个从第一行代码到上线只用了 7 周的产品（YC 场 `1:35`）。
- **她自己也说花了半年**才到这个信任水位，并且明确劝人先修代码库、再谈自动化："如果你的内循环产出垃圾，把它自动化只会产出更多垃圾"（`15:11`–`15:50`）。这句是整场最该先执行的一句。

<details markdown="1">
<summary>English · What not to copy</summary>

- **The context is an Electron desktop app.** The 16ms/8ms renderer budget (YC talk `48:31`–`48:47`) is specific; the pattern worth copying is expressing performance constraints as lint rules.
- **Her numbers are extreme:** 3,000–4,000 PRs a month and a daily stable release (`13:37`–`13:53`) rest on a dedicated team, effectively unlimited tokens, and a product that shipped in seven weeks.
- **It took her six months**, and she is explicit that you fix the codebase before automating: "if your inner loop produces garbage, automating that loop will only produce more garbage" (`15:11`–`15:50`). That's the first line to execute.

</details>