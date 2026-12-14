---
title: "自动合并的三道门槛：证据、恢复、暴露面"
date: 2026-12-14 07:25:00 -0600
categories: [agent-engineering, verification]
tags: [agents, auto-merge, verification, rollback, prompt-injection, security, harness-engineering]
description: >-
  让 agent 自己合并 PR，缺的从来不是“模型够不够强”，而是三个可检查的条件：改动有没有可复算的证据、
  回滚本身有没有被验证、以及这次改动有没有打开注入面。本文用 AI Engineer CODE 2026 的四个 talk 加注入三要素，
  把“能不能自动合并”写成一张能照着判的表。
---

> 素材：AI Engineer CODE 2026（2026-11-11）的四个 talk——[I deleted 90% of my harness](https://ai.engineer/code/2026/talks/philipp-schmid)（Philipp Schmid，Google DeepMind）、[Building a Safe Software Factory](https://ai.engineer/code/2026/talks/andrew-finch)（Andrew Finch，Sonar）、[An Agent's Change Is Not Safe Until Its Recovery Has Been Tested](https://ai.engineer/code/2026/talks/online-undo-button)（Tanmay Sah）、[Specs have bugs too](https://ai.engineer/code/2026/talks/online-aws-specification-analyzer)（Rajath Kotyal，AWS）；
> 以及 [The lethal trifecta](https://simonwillison.net/2025/Jun/16/the-lethal-trifecta/)，Simon Willison，2025-06-16。
> 前置：[四层环境](/posts/lauren-tan-slop-into-gold/) · [Guides 与 Sensors](/posts/agent-harness-guides-sensors/) · [信任阶梯](/posts/agent-trust-ladder/)。

前三篇讲的是怎么把“人看 diff”换成“人看证据”。这一篇讲**证据够了之后还差什么**——因为“PR 能生成”和“这个 PR 该合并”
是两件不同的事，而大部分团队在这两件事之间没有留下任何显式的判据。

Sonar 的 Andrew Finch 把这个空白说得很清楚：一个 coding agent 让产出 PR 变容易，但这**并不回答**三件事——
这次改动该不该合、部署之后行为对不对、下周发现的漏洞会不会改变这个答案。自动合并的门槛就是要把这三问变成可检查项。

<details markdown="1">
<summary>English</summary>

The previous three posts were about replacing "a human reads the diff" with "a human reads the evidence". This one is about **what is still missing once the evidence exists** — because "a PR can be produced" and "this PR should merge" are different claims, and most teams leave no explicit criterion between them.

Sonar's Andrew Finch states the gap plainly: an agent makes producing a PR easy, but that **doesn't answer** whether the change should merge, whether behaviour is right after deployment, or whether a vulnerability found next week changes the answer. Auto-merge gates are how those three questions become checkable.

</details>

## TL;DR

- **门槛一：证据**。可复算的产物（测试、trace、视频、截图、证明），而且要**算成本**——同一个任务的 turns / tokens / dollars，准确率表看不出来。
- **门槛二：恢复**。回滚路径本身要被验证过。agent 改的从来不只是仓库：配置、缓存、下游集成、已发出的 release。
- **门槛三：暴露面**。私密数据 + 不可信内容 + 对外通信三者同现，就是把仓库交给注入；这门不过，前面两门都白搭。
- **前置条件：规格**。spec 自身会互相矛盾（“缺货要进 backorder” vs “任何订单都不该进 backorder”），
  所以先检 spec，再检实现。
- harness 不是越多越好：删掉 90% 之后更好的那个实验，衡量的是**成本**，不是分数。
- 最后一个陷阱：**sensor 从不触发**不等于质量高，可能只是坏了。

<details markdown="1">
<summary>English</summary>

- **Gate one: evidence.** Recomputable artifacts (tests, traces, video, screenshots, proofs) — and **count the cost**: turns / tokens / dollars for the same task, which an accuracy table hides.
- **Gate two: recovery.** The rollback path must itself have been tested. An agent never changes only the repository: config, caches, downstream integrations, an already-shipped release.
- **Gate three: exposure.** Private data + untrusted content + external communication together means handing the repo to injection; fail this and the other two gates are moot.
- **Precondition: the spec.** Specs contradict themselves ("backorder when out of stock" vs "no order should ever be a backorder"), so check the spec before checking the implementation.
- More harness isn't better: the experiment where deleting 90% improved things is measured in **cost**, not score.
- The last trap: **a sensor that never fires** isn't proof of quality, it may just be broken.

</details>

## 门槛一：证据，以及“证据的价格”

自动合并的前提是“有人（或某个东西）能复算这个结论”。上一批材料里已经给出了证据的形态：测试与类型检查、
结构测试、runtime 视频与截图、trace、形式化证明。判据是**换一个人重跑能得到同一个结论**，而不是“agent 说它测过了”。

Philipp Schmid 的 talk 补上了这扇门最容易被忽略的一半：**证据有价格，而且价格差异在分数里看不出来**。
他的观察是两个系统可以在准确率表上完全等价，但完成同一个任务所消耗的 turns、tokens、dollars 差得很远——
agent 可能绕一条极其昂贵的路抵达同一个正确答案。他的实验是把自己 harness 的 90% 删掉，结果反而更好。

这对“自动合并”的含义是：你不能只看“过没过”，还要看**过得多贵**。否则你只是把 review 成本换成了推理成本，
而后者会随着并行度线性放大。

<details markdown="1">
<summary>English</summary>

Auto-merge assumes something can **recompute** the conclusion. The earlier posts already gave the shapes evidence takes: tests and type checks, structural tests, runtime video and screenshots, traces, formal proofs. The test is that **someone else rerunning it reaches the same conclusion**, not "the agent said it tested".

Philipp Schmid's talk adds the half of this gate that gets ignored: **evidence has a price, and the price doesn't show up in the score**. His observation is that two systems can be identical in an accuracy table while consuming wildly different turns, tokens and dollars for the same task — an agent can reach the right answer by an absurdly expensive route. His experiment deleted 90% of his harness and got better.

For auto-merge this means you cannot only ask "did it pass", but **how expensively it passed**. Otherwise you've just converted review cost into inference cost, and the latter scales linearly with parallelism.

</details>

## 门槛二：恢复，而不只是回滚

Tanmay Sah 的题目本身就是判据：**在恢复路径被验证之前，agent 的改动都不算安全**。他描述的场景很典型——
agent 按你说的做了：打了补丁、测试通过、产出了 release。然后一个下游集成挂了。`git revert` 看起来是显然的答案，
但**仓库只是 agent 改动过的系统的一部分**：还有配置、数据、缓存、已发布产物、下游契约。

这扇门和“四层环境”里的 L3 是同一条线，但补上了一个盲点：我们验证了“改动是对的”，
没有验证“**改动坏了之后能不能真的退回去**”。可操作的形式是：

- 回滚脚本/hook 要像测试一样被跑过（哪怕只在 staging 或 dry-run 里）；
- 迁移类改动必须可逆，或者明确标注“不可逆 + 需要什么补偿动作”；
- 对“上一版 release”保留可重放的验证用例，否则你无法证明退回之后真的回到了已知状态。

<details markdown="1">
<summary>English</summary>

Tanmay Sah's title *is* the criterion: **an agent's change is not safe until its recovery has been tested**. His scenario is typical — the agent does what you asked: patches the repo, passes tests, produces a release. Then a downstream integration fails. `git revert` looks like the obvious answer, but **the repository is only one part of the system the agent changed**: config, data, caches, published artifacts, downstream contracts.

This gate is on the same axis as L3 in the four-layer model, but it fills a blind spot: we verified *the change is right*, never that **we can actually get back** after it breaks. Concretely:

- Rollback scripts and hooks must be executed like tests (even if only in staging or dry-run);
- Migrations must be reversible, or explicitly marked irreversible with the compensating action spelled out;
- Keep a replayable verification case against "the previous release", otherwise you cannot prove the revert returned to a known state.

</details>

## 门槛三：暴露面

Simon Willison 的 **lethal trifecta**（2025-06-16）给的是一个非常容易照做的检查：一个系统同时具备

1. 能访问**私密数据**；
2. 会处理**不可信内容**（issue、网页、邮件、PR 描述、日志）；
3. 能**对外通信**（提交、推送、发消息、调用外部 API）；

——那它就在注入的射程内。这个判据之所以好用，是因为它不要求你判断“这个模型可不可信”，只要求你看**能力组合**。

自动合并恰好把三者凑齐：agent 读 issue（不可信）→ 读仓库与密钥（私密）→ 推送代码并触发部署（对外通信）。
所以这一道门不是“可选的安全审查”，而是自动合并的**定义性条件**。可操作的做法：

- 把三者拆开：外部内容进入的那台机器不要持密钥，持密钥的流程不要读外部内容；
- 对外通信走可审计的出口（谁能推、推到哪、要不要人工确认）；
- 自动合并的权限按**路径**收窄，而不是按“agent 可信度”发放。

<details markdown="1">
<summary>English</summary>

Simon Willison's **lethal trifecta** (2025-06-16) gives a check anyone can run: if a system simultaneously

1. has access to **private data**;
2. processes **untrusted content** (issues, web pages, email, PR descriptions, logs);
3. can **communicate externally** (commit, push, message, call external APIs);

— then it is in injection range. The criterion is useful because it never asks whether the model is trustworthy, only whether the *combination of capabilities* is present.

Auto-merge lines up all three: the agent reads issues (untrusted) → reads the repo and secrets (private) → pushes code and triggers deploys (external communication). So this is not an optional security review, it's a **defining condition** of auto-merge. Practically:

- Separate the three: the machine that ingests untrusted content holds no secrets, and the secret-holding flow ingests nothing external;
- External communication goes through an auditable exit (who can push, where, with or without confirmation);
- Narrow auto-merge permissions by **path**, not by "how much we trust the agent".

</details>

## 前置：规格自己会出错

AWS 的 Rajath Kotyal 给了一个非常干净的例子：一份电商 spec 在 A 处说“库存不可得时订单应转为 backorder”，
在 B 处说“任何订单都不应变成 backorder”。两份都对、都来自需求，实现怎么可能对？

这正是[四层模型](/posts/lauren-tan-slop-into-gold/)里 L4（散文）的极端形态：散文不仅不可执行，**还可能自相矛盾**。
所以在“证据、恢复、暴露面”之前还有一道前置检查：**这份 spec 内部一致吗**。可操作的做法是把 spec 当成代码来测：

- 找出互相矛盾的不变量（“永远不”与“应该会”同时出现）；
- 把关键不变量写成可执行的断言或模型检查（TLA+ 那类），让矛盾在实现之前就红；
- 记录“这条是 spec 的哪一句”，让改动时能回查——否则 agent 会实现一个自洽但与另一段冲突的版本。

<details markdown="1">
<summary>English</summary>

AWS's Rajath Kotyal gives a very clean example: an e-commerce spec says in one place that an order should become a backorder when inventory is unavailable, and elsewhere that no order should ever become a backorder. Both are correct and both come from requirements — how could an implementation be right?

This is the extreme form of L4 (prose) in the [four-layer model](/posts/lauren-tan-slop-into-gold/): prose is not only unenforceable, **it can contradict itself**. So before evidence, recovery and exposure there is a precondition: **is this spec internally consistent**? Concretely, treat the spec like code:

- Hunt for contradictory invariants ("never" plus "should" describing the same state);
- Turn key invariants into executable assertions or model checks (TLA+-style) so contradictions go red before implementation;
- Cite which sentence of the spec each behaviour comes from, or the agent will implement a self-consistent version that conflicts with another section.

</details>

## 复杂度要花在能验证的那一半

把三份材料放在一起，会出现一个反直觉但一致的结论：**agent 带来的收益集中在可验证的工作上**。

[信任阶梯那篇](/posts/agent-trust-ladder/)里的数字已经提示过：11000 个 PR 里不到 20% 是新功能，其余是修 bug、打磨、
可靠性与性能。现在再加上 Sonar 的那三问、Sah 的恢复、AWS 的矛盾 spec——它们全都在说同一件事：
**“生成得快”只在能被验证的范围内才是收益**。对不可验证的部分（新功能对不对、产品意图是不是这个），
agent 只是把成本从写挪到了判断，而判断没有变便宜。

所以自动合并的正确形态不是“全自动”，而是**把权限按可验证性切片**：修 bug、依赖升级、性能回归、可靠的规格化改动
可以自合；新功能、跨边界重构、涉及权限与计费的改动留在人工那侧。

<details markdown="1">
<summary>English</summary>

Put the three sources together and a counter-intuitive but consistent conclusion emerges: **agent gains concentrate in verifiable work**.

The numbers in the [trust-ladder post](/posts/agent-trust-ladder/) already hinted at it — under 20% of 11,000 PRs are new features, the rest are bug fixes, polish, reliability, performance. Add Sonar's three questions, Sah's recovery, AWS's contradictory spec, and they all say the same thing: **"generates fast" only pays inside the verifiable envelope**. For the unverifiable part (is this feature right, is this the product intent), the agent just moves cost from writing to judging, and judging hasn't got cheaper.

So the right shape of auto-merge isn't "fully automatic" but **permissions sliced by verifiability**: bug fixes, dependency upgrades, performance regressions and well-specified changes can self-merge; new features, cross-boundary refactors, and anything touching permissions or billing stay human.

</details>

## 要做什么

| 检查项 | 动作 | 不过就怎么办 |
| --- | --- | --- |
| 证据可复算 | 产物化：测试、trace、视频、截图；同一条命令在 CI 能重放出同一结论 | 补验证 skill；别用“agent 说测过了” |
| 证据的价格 | 记录任务的 turns / tokens / dollars；同一任务对比 harness 改版前后 | 删减 harness，先砍最贵又最少触发的部分 |
| 回滚被验证 | 在 staging/dry-run 跑一次真实回滚；迁移标注可逆性 | 不可逆的改动一律人工 |
| 暴露面 | 对照注入三要素画一遍数据流；权限按路径收窄 | 拆环境：脏输入机器不持密钥 |
| spec 一致性 | “永远不”与“应该会”的集合求交；关键不变量写成断言 | 先修 spec，再让 agent 动手 |
| sensor 健康度 | 故意违规一次，确认它会红；记录上次触发时间 | 从“从不触发”的 sensor 开始查 |

<details markdown="1">
<summary>English</summary>

| Check | Action | If it fails |
| --- | --- | --- |
| Evidence is recomputable | Artifact everything: tests, traces, video, screenshots; the same command reproduces the same conclusion in CI | Build the verification skill; never accept "the agent said it tested" |
| Evidence has a price | Record turns / tokens / dollars per task; compare harness revisions on the same task | Trim the harness, starting with the most expensive and least frequently fired parts |
| Rollback is tested | Run a real rollback in staging or dry-run; mark migration reversibility | Irreversible changes stay human |
| Exposure | Draw the data flow against the lethal trifecta; narrow permissions by path | Split environments: the untrusted-input machine holds no secrets |
| Spec consistency | Intersect the "never" and "should" sets; encode key invariants as assertions | Fix the spec before the agent touches code |
| Sensor health | Violate each one deliberately and confirm it goes red; record last-fired time | Start with the sensors that never fire |

</details>

## 参考

- [I deleted 90% of my harness (And It Got Better)](https://ai.engineer/code/2026/talks/philipp-schmid)，Philipp Schmid，Google DeepMind，AI Engineer CODE 2026，2026-11-11。
- [Building a Safe Software Factory](https://ai.engineer/code/2026/talks/andrew-finch)，Andrew Finch，Sonar，同上。
- [An Agent's Change Is Not Safe Until Its Recovery Has Been Tested](https://ai.engineer/code/2026/talks/online-undo-button)，Tanmay Sah，同上。
- [Specs have bugs too](https://ai.engineer/code/2026/talks/online-aws-specification-analyzer)，Rajath Kotyal，AWS，同上。
- [The harness has to finish the job](https://ai.engineer/code/2026/talks/online-harvey-agent-platform)，Joey Wang，Harvey，同上（规模参考）。
- [The lethal trifecta for AI agents](https://simonwillison.net/2025/Jun/16/the-lethal-trifecta/)，Simon Willison，2025-06-16。
- [Harness engineering for coding agent users](https://martinfowler.com/articles/harness-engineering.html)，Birgitta Böckeler，2026-04-02（“sensor 从不触发”这一问的出处）。
