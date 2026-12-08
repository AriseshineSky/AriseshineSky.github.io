---
title: "用真实产品教 Rails：Procore 那门 900 人上过的课，设计方法可以照搬"
date: 2026-12-08 15:00:00 +0800
categories: [rails-talks, onboarding]
tags: [rails-talks, railsworld, onboarding, teaching, learning-science, monolith, procore]
description: >-
  Katarina Rossi 在 Rails World 2025 讲她为 Procore 巨型单体设计的 onboarding 课：先用 backwards design
  把"课程结束时人应该能做什么"钉死，再用四级技能框架划边界（只做 beginning → approaching），用 Bloom
  分类学把目标变成可演示的动词，最后用翻转课堂把"应用"逼进教室。课程本体（MicroProcore、讲义、作业）
  不公开，但方法全在演讲里；本文按"问题 → 设计 → 结构 → 代价 → 可照搬的清单"重排。
---

> 本栏目第 6 篇 · 素材：[Teaching Rails with the Real Thing: Onboarding Engineers into a (Massive) Monolith](https://www.youtube.com/watch?v=xIc99XOlxE4)（Katarina Rossi，28:54，Rails World 2025 Day 1，Track 2）。
> 专栏导航：[Rails World 精读](/learning/rails-talks/)。
>
> 本机归档的自动字幕时间戳全部落在 `0:00`，没法标回看位置，所以本文不标时间；人名与术语按上下文校正，
> 含混处标"字幕此处不清晰"。Procore 的规模数字字幕作 "over 800,000 comments"，按上下文应是用户/客户
> 数量，具体口径不校。

## 零、一句话结论

**这门课的方法不是"用真实项目当教材"这么一句口号，而是四步可复制的工程流程：定成果 → 划技能等级 → 用分类学把目标翻译成可演示的动作 → 用课堂结构保证"应用"真的发生。**

值得抄的不是 Procore 的领域知识（你也抄不了），而是**它怎么决定"讲什么、砍什么、课上做什么"**。这条链路在演讲里给得足够完整，可以直接挪到自己团队的单体上。

顺带一个诚实的结论：**公开资料只有录像和摘要**。课程本体——MicroProcore 这个玩具应用、课前材料、作业、后来搬进去的内部 handbook——都不对外；演讲里也没留 slides 的下载地址，没有 Procore 工程博客的配套文章。所以能拿的是方法，不是教材。

<details markdown="1">
<summary>English · TL;DR</summary>

The method is not the slogan "use the real project as teaching material". It is a four-step loop: define outcomes, split skills into proficiency levels, translate objectives into demonstrable verbs via Bloom's taxonomy, then structure class time so application actually happens.

What is worth stealing is not Procore's domain knowledge — you cannot copy that — but **how they decided what to teach, what to cut, and what happens in the room**. The talk gives that chain completely enough to reuse on your own monolith.

The honest caveat: **only the video and the abstract are public** (the course itself — MicroProcore, pre-work, assignments, the later internal handbook — is not; there is no slide deck link and no Procore engineering blog post to go with it). You get the method, not the materials.

</details>

## 一、"你去学 Rails" 为什么没用

先看症状。Procore 单体 20 多年，是世界上最老的 Rails 应用之一，而且被**几乎所有团队**依赖的核心模型（`users`、`companies` 这类，Katarina 所在的 Directory 团队就管这些）恰好也最让人困惑。她在 Procore 待了几年，同一个问题被反复问。

新人多半来自**更啰嗦、更显式**的框架，习惯"打开代码就能看到一切"。Rails 反过来是**设计上最小化**：标准的活儿几行代码就能干很多事，于是"照旧去读代码"的人面前什么都没有。她听到的抱怨是：

> "Rails 是魔法，我看不懂，我讨厌 Rails。"

她的判断是：这不是对框架的真实评价，是**挫败与困惑**。而且解法**不是**去写更多显式、反 Rails 的代码——那恰好把框架的意义抹掉了；解法是让人真的学会 Rails。

那为什么"学 Rails"这件事明明说过了却没发生？三个原因：

1. **通用教程不激励人。** 想尽快产出代码的人不愿花几个小时搭玩具应用，那是"忙活"，跟入职时感受到的期待脱节。更糟的是：真做完了教程，回头看真实应用**依然迷路**——这比不做更打击人。
2. **默认学习方法低效，但感觉高效。** 人本能选被动学习（读教程、看视频），而不是主动练习（retrieval：回忆并真的用出来）。读到 "这个我认识" 的**熟悉感**被当成理解，这就是 **fluency 错觉**；而且它是双向的——学得费劲不代表没学到。
3. **没有时间，也没有组织支持。** 学框架 × 学产品工具 × 学团队实践 × 还要快速交付，四件事同时要，只能砍一件，而"框架教程"看起来价值最低，就先砍它。

目标也重新定义了：**不是把人教到 proficient，而是给他一张单体的地图。** 课程结束时哪怕不熟练，也要知道"困惑时该去哪找、该问什么问题"。

<details markdown="1">
<summary>English · Why "go learn Rails" failed</summary>

Procore's monolith is 20+ years old and the core models almost every team depends on (`users`, `companies` — Katarina's Directory team owns them) are also the most confusing, so the same question came back repeatedly.

Newcomers arrive from more verbose, explicit frameworks and expect to open the code and see everything. Rails is minimal by design: standard work takes very little code, so someone using the "just read the code" strategy finds nothing there. The complaint she hears is "Rails is magic, I don't understand it, I hate Rails" — frustration and confusion, not a real judgement of the framework. And the fix is **not** to write more explicit, un-Rails-like code, which defeats the point; the fix is to actually learn Rails.

Three reasons the existing advice did not work:

1. **Generic tutorials don't motivate.** Building a toy app feels like busy work, disconnected from onboarding expectations. Worse: finish the tutorial and still be lost in the real app — that is demoralising.
2. **People default to passive learning that *feels* effective** (reading, watching) over active retrieval practice. The fluency illusion turns recognition into false confidence, and it cuts both ways: hard does not mean you are not learning.
3. **No protected time or org support.** Learn a framework plus product tools plus team practices while shipping fast — something gives, and the framework tutorial looks lowest-value, so it gets cut.

The goal was therefore redefined: not proficiency, but **a mental map of the monolith** — knowing where to look when confused, and what to ask.

</details>

## 二、设计方法：从成果倒推

她的原话是，动手设计时问的第一个问题不是 "我该讲哪些真实主题"（"this was a huge shift in mindset for me"），而是：

> 课程结束时，我们希望工程师**能做什么**？

这套方法叫 **backwards design**，来自 Procore 的 Rebecca Scales 和她的 Instructor Academy。配套还有两个东西：

**① 技能框架（四级）。** 把目标技能拆成 `beginning / approaching / proficient / advanced`，每一级写清"这个级别的人能做什么"，并记下**技能之间的依赖**（谁必须先会谁）。这张 scaffolding 的真正用途是**取舍**：它告诉你哪块是本次课程的边界、哪块直接砍掉。她只做 **beginning → approaching**，proficient 以上交给在岗成长。

**② Bloom 分类学。** 人的认知技能是分层堆叠的：不记得就不理解，不理解就应用不了。所以定位每个技能所处层级，再用**该层级的动作动词**把目标写成可演示的句子（官网上有公开的动词表，理解层是 translating / summarizing / demonstrating / discussing 这类）。

把这两件事接起来，就是她反复用的流程：

| 步骤 | 问的问题 | 产出 |
| --- | --- | --- |
| 技能 | 这门课要覆盖哪些技能，各自依赖谁？ | 技能框架（四级 + 依赖） |
| 目标 | 用哪一级的动词，才能**看见**他做到了？ | learning objective |
| 内容 | 做这件事需要什么知识？人会卡在哪？哪些领域怪癖会绊住他？ | 课前材料 |
| 活动 | 他怎么练这个技能？ | 课堂活动 |
| 验收 | 我们怎么知道他真的学会了？ | 作业 |

演讲里给了一个完整例子。目标是 *"learners will explain the purpose and use of core entities **such as in their team's domain**"*（`explain` = 理解层，光背下来不够，能答住追问才算）。于是：

- **课前**给初始知识（这些实体是什么）；
- **课上**分组**画**实体关系图 → 先向同伴讲，再向她讲（苏格拉底式追问，她说"我不严格照那个形式，但就是这个意思"）；
- **作业**里要求学生判断这些实体**在自己团队领域里**出现在哪 —— 这一句正好覆盖目标里 "such as in their team's domain" 那半句。

三个支撑概念：

- **Situated learning（情境学习）**：在"将要使用它的真实上下文"里学，动机和效果同时变好。这也是整门课的前提——把 Procore 单体本身当作那个"玩具应用"。
- **Desirable difficulty（合意困难）**：有点难，但不至于压垮。落地手段是 **"just enough tutorial"**：给够脚手架，不给人一张白纸。
- **Backwards design 的副产品**：每个概念、每个练习、每段讨论都直接挂到"他们之后要做的工作"上，于是课程既不会跑题也不会膨胀。

<details markdown="1">
<summary>English · The design method</summary>

The first question was not "which real topics should I cover" (a huge mindset shift, she says) but **"what do we want engineers to be able to *do* at the end?"** That is **backwards design**, from Rebecca Scales' Instructor Academy at Procore.

Two supporting tools:

**A four-level skills framework** — `beginning / approaching / proficient / advanced`, with what someone can do at each level and the prerequisite dependencies between skills. Its real job is **scoping**: it tells you what to teach and what to cut. She targeted only beginning → approaching.

**Bloom's taxonomy** — cognitive skills stack, so locate each skill's level and use that level's **action verbs** to write an objective you can actually observe.

The loop: skill → demonstrable objective → content ("what knowledge does this task need, where will people get stuck, which domain quirks trip them up") → activity ("how will they practise it") → assignment ("how will we know they learned it").

Worked example: *"learners will explain the purpose and use of core entities such as in their team's domain"*. `explain` is comprehension, so pre-work supplies the knowledge; in class, groups diagram the entities, explain to each other, then to her; the assignment has them locate those entities inside their own team's domain — which is exactly the second half of the objective.

Three supporting ideas: **situated learning** (learn inside the context where the skill will be applied — that is why the monolith itself becomes the toy app), **desirable difficulty** (challenging but not overwhelming, implemented as "just enough tutorial"), and the consequence of backwards design — every concept and exercise ties directly to the work they will actually do, which keeps relevance and keeps scope from bloating.

</details>

## 三、课程结构：先产品，再从数据库往上爬

课程顺序只有一个原则：**先把产品讲清楚，再逐层下潜，最后回到前端把一切接回产品行为。** 讲法是"先最高层的产品行为 → 数据库层 → 一层层往上 → 重新连上前端"，学员在结束时同时拿到架构地图和领域地图。

关键在于第一天的定位：**先讲产品，是为了之后能把单体当成"你的玩具应用"。** 实体一律用**后端语言**命名（模型名、表名），不用 UI 词汇——因为后面几天讲的就是这些模型和表。如果产品简单，这一块不需要一整天；Procore 太复杂，所以值得花足时间打地基。

| 课 | 主题 | 课前 | 课上（主动练习） | 作业 |
| --- | --- | --- | --- | --- |
| 1 | Intro to the product | 产品在做什么、核心实体 | 分组画核心实体关系图，互相讲解，再对她讲 | 找出这些实体在**自己团队领域**里的位置 |
| 2 | Rails ①，DB 层 | Rails 哲学与结构；本节课的实体在生产代码里对应的**真实模型** | 回答"你领域的模型有哪些 / 映射到哪些表 / 有哪些关联和 scope" | **MicroProcore**：照着生产代码写迁移、模型、关联，连怪癖一起抄 |
| 3 | Rails ②，routes / controller / JSON | REST API 所需剩余基础 | 叠上 Procore 特有的复杂点（权限框架就在 controller 层） | 在 MicroProcore 上加一个 endpoint，格式与生产完全一致；**最后告诉她：这个在生产里真的存在**，两边并排比 |
| 4 | Bringing it all together | 前端 | **Code Finders**：打开真实应用，故意点进陌生页面，用地图反查对应代码；再补测试、API 文档 | 收尾性任务 |
| 5 | Buffer（仅线下 intensive） | — | 无固定内容：补进度、回头讲不确定的地方、按学员点题 | — |

两个细节值得单独说。

**MicroProcore。** 这是第 2 天的作业，也是一门迷你 Rails 教程——但它**不是通用教程**，而是"逐字镜像今天在用的代码"：迁移、模型、关联，全是为前两天反复讨论的那几个核心实体写的，**连历史上那些怪癖一起写**。收益有三层：真懂 Rails、练出对**这份代码库**的直觉、以及顺带对 20 多年前写下这些代码的人产生一点同理心。

**Code Finders。** 第 4 天的活动。她打开 Procore，让全班"随便点，把我带丢"——一路点到谁也不认识的页面，然后用四天学到的地图反查"这个界面对应的代码在哪"。它直接打在真实痛点上：在 Procore，**找到某段行为对应的代码**是最难的事之一，而第 3 天的作业已经让他们先写过一遍同构代码，再并排对照生产代码，"玩具应用"和"真东西"之间的沟就这么被架起来了。

**翻转课堂是承重墙，不是装饰。** 所有"讲授型"内容都提前发给学员，课堂时间全给练习、分组和讨论。这是**混合水平班级能成立**的唯一原因：已经会 Rails 的人跳过基础，直接进应用特异性部分；零基础的人拿到该有的地基。而"课上随时会被点名讲自己的思路"这件事本身，就保证了他们真的做了主动练习。

<details markdown="1">
<summary>English · Course structure</summary>

One ordering rule: **teach the product first, then descend the stack, then come back up to the front end and reconnect to product behaviour** — so learners leave with a map of both architecture and domain.

Spending real time on the product is what lets the monolith become "your example toy app" for the rest of the course. Entities are named in **backend** vocabulary (model and table names), not UI vocabulary, because those are the models and tables taught later.

1. **Intro to the product** — core entities; in class, groups diagram them, explain to each other, then to her; assignment locates them in their own team's domain.
2. **Rails ①: DB layer** — Rails philosophy and structure, then migrations, models, ActiveRecord against the *real* models of those entities; in class, "what are your domain's models, tables, associations, scopes"; assignment is **MicroProcore**.
3. **Rails ②: routes, controllers, JSON** — the rest of what a REST API needs, plus Procore-specific complexity (a permissions framework lives at the controller layer); assignment adds an endpoint in the exact production shape, and only at the end is it revealed that this code already exists in production, so they can compare side by side.
4. **Bringing it all together** — front end, tying code back to day one's product behaviour, plus testing and API docs; the signature activity is **Code Finders**.
5. **Buffer day (intensive only)** — overflow, revisiting uncertainty, student-requested topics.

**MicroProcore** is a Rails tutorial that mirrors the exact production code for those entities, including the historical quirks: real understanding, instinct for this specific codebase, and some empathy for the developers who wrote it twenty years ago. **Code Finders** has the room drive the real app into an unfamiliar screen and then use the mental map to find the matching code — the direct answer to the biggest pain point, finding the code behind a behaviour.

**The flipped classroom is load-bearing.** All lecture-ish material is pre-class; class time is practice, group work and discussion. That is what makes a mixed-skill cohort work, and knowing they will be asked to show their thinking is what makes people do the active practice.

</details>

## 四、两种形式，一个共同点

- **4 周远程**：每周一次 2 小时 Zoom 课 + 1 小时**可选**答疑。
- **5 天线下 intensive**：开过三场——开罗两场、班加罗尔一场（在排灯节期间）。
- 后来又加了 **async** 版（录播 + 引导式模块）。

共同点是**课堂只做主动的事**，而且用"社会压力"替代"自觉"：分组、讨论、互讲、对全班讲。

## 五、结果与代价

**效果。** 摘要里的口径是 900+ 名工程师，演讲时的口径是**累计 1,200+ 人次**报名（多批次、多种形式）。几条不那么显然的信号：

- 对**已经会 Rails 的人**同样有用——他们来拿的是应用特异性那一层；
- 有**重复学员**，上完线下再来一遍，因为基础清楚了之后想挖细节；
- **重复提问变少**：最有意思的一条是，当年的学员现在在回答她以前反复回答的那些问题，还在写文档、自己办分享（她点名了 "talk-driven development"）；
- 现场出现过一次"突然懂了 Rails 魔法"：学员看着迁移或协商代码说 *"Wait, that's all I have to write?"* —— 而她确认：这就是当年被抱怨的那份代码。

**什么真的有效。**

1. **线下是压倒性赢家。** 学员能看见彼此，能看见"在这里犯错是被允许的，我们是在玩，不是在交付"。提问更多、协作更多，是 Zoom 上完全不会发生的那种放开。它顺带造出了**心理安全感**——那是进入学习状态的**前置条件**，不是副产品。
2. **时间被明确圈出来。** intensive 一整周都写着"在上课"，想干别的得偷偷干。
3. **作业挪到中午。** 第一届 intensive 把作业放在下班后，结果 17:00 人就不见了，恰好跳过了最深的那层——应用。挪到中午之后，人还在、能协作、能问，然后真的把刚学的东西用掉。
4. **照真痛点讲。** 最活跃的场次都是"大家觉得烦、觉得怪、觉得无法理解"的那几块，还长出了后续的分享。
5. **材料必须课后还能拿到。** 只放在课里的材料等于废掉：学员不能当参考，没上过课的人根本发现不了，也没法在有人问"这个数据模型我看不懂"时把链接甩过去。搬进内部 handbook、和别的东西放一起之后，它才变成可发现、可转发的资产。

**代价与没解决的事。**

- **不被打断的时间最难保证。** 即便整周写进日程，很多人也没意识到"整周就是要整周在上课"，注意力被切走就学不进去。她的建议是：为这件事**硬争**保护时间。
- **线上互动时好时坏。** Zoom 分组 + FigJam 有效；**答疑时段死寂**，很多人退回被动学习，作业也不交。
- **async 版太容易跳过"难而主动"的部分**，也就是学习真正发生的地方。她想做一版互动性更强的。
- **规模化没解决。** 课很深，需要强领域知识、应变能力、备课时间和授课时间，而这些都要和本职抢时间。她的建议很具体：**一开始就找多个讲师**，并给他们**专门的时间**去备和讲。

<details markdown="1">
<summary>English · Outcomes, what worked, what did not</summary>

**Formats:** four-week remote (2h weekly on Zoom plus 1h optional office hours); five-day in-person intensive (Cairo twice, Bangalore once, during Diwali); later an async version.

**Outcomes:** 900+ engineers in the abstract, 1,200+ enrollments by the talk. Non-obvious signals: it is useful to *experienced* Rails developers who only want the app-specific layer; some students retake it in person to go deeper; **repeat questions dropped**, and past students now answer the questions she used to answer, write documentation and run their own sessions. One student visibly "got Rails magic" — *"Wait, that's all I have to write?"* — about the very code that used to draw complaints.

**What worked:** in-person was the standout (people can see each other, see that mistakes are allowed here, ask more, collaborate more, and it creates the psychological safety that is a *precondition* for learning mode); protected, visibly blocked time; **moving assignments to mid-day** (end-of-day homework meant people vanished at 5pm and skipped the application layer); teaching the real pain points (most interactive sessions, plus spin-off talks); and keeping materials **outside** the course in the internal handbook so they are referenceable, discoverable and linkable.

**What did not:** guaranteeing uninterrupted time (hardest problem; advocate hard for it); remote interactivity was hit or miss (breakouts and FigJam worked, office hours were silent and assignments went unsubmitted); the async version makes it too easy to skip the hard, active parts; and scaling the teaching is unsolved — the course is deep and needs domain knowledge, adaptability, prep time and teaching time. Her advice: get multiple instructors from day one and give them dedicated time.

</details>

## 六、可以照搬的清单

她的原话版清单五条：

1. **从成果开始。** 定义"结束时能做什么"，定义各级熟练度的样子，然后一路 backwards design：技能 → Bloom 层级 → 动作动词 → 内容 / 活动。
2. **先教"你的应用做什么"，再教"它怎么做到"。** 先产品概念与关键对象的关系，再从底层往上教 Rails，用你的应用当那个例子。扎在真实应用里同时提升信心、动机和效果。
3. **让学员做主动学习者。** 主动练习是整门课的骨架；照着 learning objective 挨个映射层级、设计活动与作业。
4. **依赖领域专家。** 只有他们知道日常工作的真实形状、哪些概念最重要、什么最让人困惑；内容塞不下时也只有他们能判断该砍什么；而且只有深懂怪癖、历史和架构的讲师，才撑得住混合水平的班和那些刁钻到没人听过的问题。
5. **给时间、给安全感。** 不是塞在会议之间。要能问、能错、能乱试。做到这一步，这门课教的不只是单体，还有长期的信心、协作和社区。

如果只做一个**一天以内**的迷你版，我会这样裁：

| 时间 | 做什么 | 对应她的哪一环 |
| --- | --- | --- |
| 上午 1h | 讲产品 + 点名 3–5 个"人人都依赖、人人都困惑"的核心实体，用模型名和表名讲 | Class 1 |
| 上午 1.5h | 分组画实体关系图，互相讲，讲师挨组追问 | 课上主动练习 |
| 下午 1h | 现场读真实迁移/模型，指出怪癖与历史包袱 | Class 2 课前 → 课上 |
| 下午 1.5h | 写一个"镜像玩具"：那 3 个实体的迁移 + 关联，能跑起来 | MicroProcore 的单点版 |
| 收尾 1h | **Code Finders**：故意点进陌生页面，反查代码 | Class 4 |

一天做不出 4 周的深度，但"定义成果 → 划边界 → 逼出应用"这条链是完整的，而且**下午那两段才是学习真正发生的地方**，别把它们放到下班后。

材料放哪也值得提前想：**不要只放课程里**。写进团队 handbook，和别的文档放一起，让它能被搜到、被转发——这是"一次投入、长期复利"的那一步。

<details markdown="1">
<summary>English · The reusable checklist</summary>

Her five closing points: start with outcomes (define what engineers should be able to do, define the proficiency levels, then run backwards design); teach what your app does and then how it does it (product concepts and object relationships first, then Rails bottom-up with your app as the example — grounding in the real app raises confidence, motivation and effectiveness at once); make learners active (active practice is the backbone; map every objective to a Bloom level and design activities and assignments from it); lean on domain experts (only they know what day-to-day work looks like, what matters most, what confuses people, and — when you cannot fit everything — what to cut; only instructors who know the quirks, history and architecture can support a mixed-level room and answer the weird questions); and give people time and safety, not time crammed between meetings. Do that and the course builds more than knowledge of the monolith: lasting confidence, collaboration and community.

A one-day cut that keeps the chain intact: 1h product plus 3–5 core entities named in model/table terms; 1.5h group diagramming with the instructor interrogating each group; 1h reading real migrations and models with their quirks; 1.5h writing a mirrored toy (migrations and associations for those entities, running); 1h of Code Finders. You will not get four weeks of depth, but you keep define → scope → force application, and the afternoon is where the learning happens — do not push it after hours.

</details>

## 七、公开资料到哪一步

| 内容 | 状态 |
| --- | --- |
| 演讲录像（28:54） | 公开，[YouTube](https://www.youtube.com/watch?v=xIc99XOlxE4)，官方频道上传于 2025-09-15 |
| 官方摘要 / 讲者页 | 公开，[议程页](https://rubyonrails.org/world/2025/day-1/katarina-rossi) · [讲者页](https://rubyonrails.org/world/2025/speakers/katarina-rossi) |
| 大会元数据 | 公开，[RubyEvents](https://www.rubyevents.org/talks/teaching-rails-with-the-real-thing-onboarding-engineers-into-a-massive-monolith)（含内嵌录像） |
| Slides | **没有公开上传**（Speaker Deck / noti.st / GitHub 都没找到） |
| 课程本体 | **不公开**：课前材料、MicroProcore、作业、内部 handbook |
| 配套博文 | **没有**，Procore 工程博客上没有对应文章 |

另一个方向的替代材料：这套方法的上游是 **Rebecca Scales**（Procore 学习与发展负责人，运营 Instructor Academy，此前在 Expedia、Noom 做 code academy）。她在 PlusPlus 有公开的分享，讲的是同一套 skills-based framework，包括 [播客](https://plusplus.co/podcast/building-code-and-ai-academies) 与 [专题分享](https://plusplus.co/events/skills-based-framework-for-impactful-developer-education)。想把 backwards design 那一段吃透，这边比演讲更详细。

<details markdown="1">
<summary>English · What is public</summary>

Only the video, the official abstract and speaker pages, and the RubyEvents entry are public. There is **no slide deck** published anywhere I could find, no Procore engineering blog post, and the course artifacts (pre-work, MicroProcore, assignments, the internal handbook) stay internal.

Upstream of the method: **Rebecca Scales**, who leads learning at Procore and runs the Instructor Academy (previously code academies at Expedia and Noom), has public material on the same skills-based framework, including a PlusPlus [podcast episode](https://plusplus.co/podcast/building-code-and-ai-academies) and [session](https://plusplus.co/events/skills-based-framework-for-impactful-developer-education). If you want the backwards-design part in more depth, that is the better source.

</details>

## 参考

- [Teaching Rails with the Real Thing（录像）](https://www.youtube.com/watch?v=xIc99XOlxE4)
- [Rails World 2025 议程页](https://rubyonrails.org/world/2025/day-1/katarina-rossi) · [RubyEvents 条目](https://www.rubyevents.org/talks/teaching-rails-with-the-real-thing-onboarding-engineers-into-a-massive-monolith)
- 元数据登记：`_data/rails_talks.yml`（`xIc99XOlxE4`）
- 相关精读：[Rails World 2025：32 条视频里的 8.1、多租户与 ZJIT](/posts/rails-world-2025-32-talks-map/)（本篇是其中"规模化"一节的第一条展开）