---
title: "React Compiler 的《Forget About Memo》：编译器怎么替你做记忆化"
date: 2026-12-10 12:00:00 -0600
categories: [agent-engineering, compiler]
tags: [agent-engineering, react, compiler, memoization, static-analysis, yjit]
description: >-
  React Conf 2024 的这场 talk 是 Lauren Tan 在低层方向上最硬的一份材料：编译器如何做依赖分析、
  为什么能比手写 useMemo 更细、违反 Rules of React 时怎么安全放弃，以及"规则写成可执行检查"
  这件事为什么是她后来做 agent 工程的同一个思路。
---

> 本栏目第 3 篇 · 素材：[Forget About Memo](https://www.youtube.com/watch?v=lvhPq5chokM)（Lauren Tan，React Conf，2024-07-25，33:21）。
> 专栏导航：[Agent 工程精读](/learning/agent-engineering/)。

前两篇讲的是 agent 工程。这一篇往前追一步：在去做 Grok Bot 之前，她在 React 团队做的是 **React Compiler**——把"什么时候该 memo"这种判断从人手里拿走，交给编译器。这场 talk 值得一个 Rails / 运行时爱好者花 33 分钟，因为它是同一套思路的另一个投影：**把靠人记性的约定，变成由工具强制执行的规则**。

字幕由语音识别生成，代码片段的变量名可能有误；本文只描述 talk 里说清楚的机制。

## TL;DR

- **编译器的产物是一个缓存数组**：被优化过的组件顶部会出现一个 `$` 前缀的变量，本质是"编译器用来高效存取缓存值的一整个数组"，不是给你直接用的 API（`7:54`–`8:17`）。
- **粒度按属性，不按对象**：手写 `useMemo` 的依赖写成 `theme`，编译器分析出来的是 `theme.palette.default.postControl`；它会把你的手写 memo 删掉，换成更细的依赖条件（`9:53`–`11:45`）。
- **它比人更适合做这件事**：原话是"计算机在细粒度追踪上比我们强得多"（`12:11`–`12:20`）。
- **违反 Rules of React 时它是"安全放弃"而不是报错崩溃**：编译器假设你遵守规则，做不到就给 lint 报错，然后**跳过**这个组件不优化（`17:29`–`17:35`、`18:29`–`18:35`）。
- **规则本身被做成可执行检查**：随编译器一起发布 `eslint-plugin-react-compiler` 和一个 health check 脚本；此前 `eslint-plugin-react-hooks` 只能覆盖 Rules of Hooks 这一子集（`27:49`–`28:12`）。

<details markdown="1">
<summary>English · TL;DR</summary>

- **The output is a cache array.** Optimised components get a `$`-prefixed variable at the top — "a big array of values that the compiler can use to cache and retrieve values efficiently", not a public API (`7:54`–`8:17`).
- **Granularity is per property, not per object.** Where a hand-written `useMemo` depends on `theme`, the compiler derives `theme.palette.default.postControl`, deletes the manual memo and emits a finer condition (`9:53`–`11:45`).
- **It is simply better at this**: "computers are way better at this type of granular tracking" (`12:11`–`12:20`).
- **Rule violations cause safe bail-out, not failure**: the compiler assumes the Rules of React, ships a lint error when you break them, and skips optimising that component (`17:29`–`17:35`, `18:29`–`18:35`).
- **The rules become executable checks**: `eslint-plugin-react-compiler` plus a health-check script ship with the compiler; `eslint-plugin-react-hooks` only covered Rules of Hooks, a subset (`27:49`–`28:12`).

</details>

## 一、装上之后先"看得见"

Talk 的时间点很关键：那天的 keynote 刚宣布 React Compiler 作为 experimental release 开源（`1:46`–`1:51`）。而她的任务不是讲原理，是讲**采用**——所以她选了一个真实开源应用（Bluesky）演示，而且那个应用本来就有相当多手写记忆化（`2:31`–`2:52`）。

步骤只有两步：`npm install babel-plugin-react-compiler`，然后把它加进 Babel 配置（`3:49`–`4:08`）。真正有信息量的是"怎么确认它真的干了活"：

- **React DevTools**：被自动记忆化的组件会带一个蓝色闪亮徽标（`5:40`–`5:50`）。
- **编译产物**：组件顶部一个 `$` 开头的变量——一个供编译器存取的数组（`7:54`–`8:17`）。她还强调编译器**尽量保留你原来的代码形状**，只是多了 `$` 和一堆 if 判断，所以调试时看着眼熟但更难看（`8:19`–`8:42`）。
- **她临时写的一个 IDE 扩展**：标出被自动 memo 的组件、标 `DEP`（依赖）、标 `RTV`（reactive，依赖了那些依赖的值）（`8:55`–`9:50`）。她顺带说，做这个 demo 的过程反过来影响了官方 VS Code 体验的设计（`9:27`–`9:34`）。

<details markdown="1">
<summary>English · Making it visible</summary>

Context matters: the keynote that day announced the compiler as an experimental open-source release (`1:46`–`1:51`). Her job was adoption, so she demoed on a real open-source app (Bluesky) that already had a lot of manual memoisation (`2:31`–`2:52`).

Two steps: `npm install babel-plugin-react-compiler`, then add it to the Babel config (`3:49`–`4:08`). The interesting part is proving it did something — React DevTools shows a sparkle badge on auto-memoised components (`5:40`–`5:50`); the compiled output carries a `$`-prefixed array for the compiler's cache (`7:54`–`8:17`); and she wrote a throwaway IDE extension that labels auto-memoised components, `DEP` for dependency and `RTV` for reactive values (`8:55`–`9:50`), which fed back into the official VS Code experience (`9:27`–`9:34`).

</details>

## 二、粒度：编译器为什么赢了手写

这是全场技术密度最高的地方。Bluesky 的 `PostControls` 组件里有一个值已经被手写 `useMemo` 包过，依赖写的是整个 `theme` 对象。编译器的判断是：**真正的依赖不是 `theme`，而是 `theme.palette.default.postControl`**（`9:53`–`11:06`）。

然后它做了两件人不会做的事：

1. **删掉你的手写 memo**，编译产物里再也看不到 `useMemo`（`11:12`–`11:17`）。
2. **生成更细的条件**：那个 if 判断对应的是"这个值真正依赖的属性变没变"，而不是"整个对象变没变"（`11:20`–`11:45`）。

她的定性是：手写 memo 往往是"整对象粒度"的妥协，而编译器可以按属性粒度来——因为**细粒度追踪正是计算机擅长、人容易放弃的事**（`12:11`–`12:20`）。

对后端读者的翻译：这就是从"缓存整个聚合根"到"缓存聚合根里真正被读到的那个字段"的差别。人在压力下永远选前者。

<details markdown="1">
<summary>English · Granularity</summary>

In Bluesky's `PostControls`, a value already wrapped in `useMemo` declared `theme` as its dependency. The compiler's analysis says the real dependency is `theme.palette.default.postControl` (`9:53`–`11:06`).

Then two things humans don't do: it **removes the manual memo** (`11:12`–`11:17`) and **emits a finer condition** keyed on that property rather than the whole object (`11:20`–`11:45`).

Her framing: hand-written memos settle for object granularity because fine-grained tracking is exactly what people give up on and computers don't (`12:11`–`12:20`). Backend translation: caching the whole aggregate versus caching the one field actually read — under pressure, humans always pick the former.

</details>

## 三、规则是前提：违反就安全放弃

她的 demo 故意把规则踩坏：为了做一个"每次渲染都自增"的讨厌按钮，她在 render 期间读写 `ref`——这是明确违反 Rules of React 的写法（`16:37`–`17:15`）。

接下来发生的事情才是重点，也是整个设计最值得学的部分：

- 编译器提供的 lint 直接报错，例如"`ref` 的 `current` 属性不能在渲染期间访问"（`17:29`–`17:35`）。
- 编译器的立场是"**我假设你遵守 Rules of React**"；一旦发现没有，它能识别出来，并且**安全地跳过**这个组件（`18:29`–`18:35`）。
- 于是产物里那个组件没有闪亮徽标——它没被优化，但也没坏（`22:33`–`22:36`）。
- 修法不是"改提示词让编译器闭嘴"，而是把那段脏逻辑挪进一个名字带 `unsafe` 的 hook 里，让被优化的范围重新变干净（`23:02`–`23:29`）。

这就是"编译器 + 规则"这一对东西的正确关系：**规则不是风格建议，而是优化的合法性前提**。违反规则的代码不是"优化得差一点"，而是"不参与优化"。对编译器来说这是唯一安全的做法——它不可能对任意语义做任意重写。

<details markdown="1">
<summary>English · Rules as a precondition, bail-out as the fallback</summary>

The demo deliberately breaks the rules: a dislike button that increments on every render reads and writes a `ref` during render (`16:37`–`17:15`).

What happens next is the design lesson. The shipped lint errors out ("`ref` values' `current` property may not be accessed during render", `17:29`–`17:35`); the compiler's stance is **"I assume you follow the Rules of React"** — it detects the violation and safely skips that component (`18:29`–`18:35`), so the component loses its sparkle badge but keeps working (`22:33`–`22:36`). The fix isn't to silence the compiler; it's to move the dirty logic into a hook with `unsafe` in the name so the optimised surface gets clean again (`23:02`–`23:29`).

The relationship is: **rules are not style advice, they are the legality precondition for optimisation.** Code that violates them isn't optimised worse — it isn't optimised at all.

</details>

## 四、把规则变成可执行检查

Talk 末尾她补了两件工程化的东西：

- **`eslint-plugin-react-compiler`** 随编译器一起发。它的意义在于覆盖面：`eslint-plugin-react-hooks` 只检查 Rules of Hooks，而那是全部 Rules of React 的一个子集（`27:49`–`28:12`）。
- **health check 脚本**：给你一个"这个代码库离能用编译器还有多远"的体检入口（`28:12`–`28:20`）。

她还给了一个采用判断：如果代码库本来就遵守 Rules of React，接入编译器基本是平滑的（`26:22`–`26:27`）；而且编译器生成的记忆化**对后续代码改动更健壮**，不像手写 memo 那样改两行就过期（`26:15`–`26:22`）。

这三句话合起来就是"规则 → 检查 → 优化"的链条，和上一篇里"把 agent 的每个补丁变成确定性检查"是同一个操作，只是执行者从 agent 换成了编译器。

<details markdown="1">
<summary>English · Rules as executable checks</summary>

Two engineering artifacts close the talk: **`eslint-plugin-react-compiler`**, whose value is coverage — `eslint-plugin-react-hooks` only enforces Rules of Hooks, a subset of the Rules of React (`27:49`–`28:12`) — and a **health-check script** telling you how far a codebase is from being compiler-ready (`28:12`–`28:20`).

Her adoption heuristic: if the codebase already follows the Rules of React, adoption is smooth (`26:22`–`26:27`), and the emitted memoisation is more resilient to later edits than hand-written memos (`26:15`–`26:22`).

Rules → checks → optimisation. Same move as turning every agent fix into a deterministic check; only the enforcer changed.

</details>

## 五、和 Ruby 世界对照着看

这一段是类比，不是同构证明；但三个模式值得并排放在一起：

| 模式 | React Compiler | CRuby / Rails |
| --- | --- | --- |
| 先做分析、再做重写 | 依赖分析决定哪些值可以缓存、条件是什么（`9:53`–`11:45`） | YARV 生成 ISeq、YJIT 在运行时按类型反馈生成机器码，都是"分析 → 转换" |
| 假设 + 安全放弃 | 违反 Rules of React → 跳过该组件（`18:29`–`18:35`） | 遇到未预期的类型或反优化条件就退回解释执行，语义不变 |
| 规则要可执行 | `eslint-plugin-react-compiler` + health check（`27:49`–`28:20`） | RuboCop cop、Zeitwerk 常量解析、`rails zeitwerk:check` |

第三行是最容易落地、也最常被忽略的一行：**任何"团队约定"只要不能跑，就等于不存在**。这条在她的下一份工作里被放大到极致——`AGENTS.md` 写十行，不如一条 lint 规则。

如果你想先补的是 Ruby 那一侧的分析与回退机制，专栏里已有的 [CRuby 源码笔记](/learning/cruby/) 是从 ISeq、内联缓存和 YJIT 那条线读的，正好可以拿来对照"编译器在什么条件下允许自己放弃"。

<details markdown="1">
<summary>English · Reading it against Ruby</summary>

An analogy, not an isomorphism, but three patterns sit well side by side:

| Pattern | React Compiler | CRuby / Rails |
| --- | --- | --- |
| Analyse, then rewrite | Dependency analysis decides what is cacheable and under which condition (`9:53`–`11:45`) | YARV emits ISeq; YJIT compiles from type feedback at runtime |
| Assumptions plus safe bail-out | Rule violation → skip the component (`18:29`–`18:35`) | Unexpected types or deopt conditions fall back to the interpreter, semantics unchanged |
| Rules must be executable | `eslint-plugin-react-compiler` + health check (`27:49`–`28:20`) | RuboCop cops, Zeitwerk resolution, `rails zeitwerk:check` |

The third row is the most actionable and the most ignored: **a team convention you can't run doesn't exist.** In her next job it became the whole pitch — ten lines in `AGENTS.md` lose to one lint rule.

</details>

## 六、可以上手的动作

| 场景 | 动作 |
| --- | --- |
| 想评估自己的 React 代码库 | 先跑 health check 脚本，看 violations 集中在哪几个目录，再决定是否接编译器 |
| 已有大量手写 `useMemo` | 不要先删；接上编译器后看 DevTools 徽标，被优化的组件里手写 memo 会被替换成更细的条件 |
| 团队里有人坚持手写 memo | 拿"依赖是 `theme` 还是 `theme.palette.default.postControl`"这个例子讲，比讲原则有效 |
| 非 React 项目 | 借它的采用路径：先量化"离规则还有多远"，再上自动化 |

<details markdown="1">
<summary>English · Actions</summary>

| Case | Action |
| --- | --- |
| Evaluating your React codebase | Run the health-check script first, see which directories hold the violations, then decide |
| Lots of hand-written `useMemo` | Don't delete them up front; enable the compiler and watch the DevTools badges |
| Someone insists on manual memos | Use the `theme` vs `theme.palette.default.postControl` example, not principles |
| Non-React projects | Borrow the adoption path: measure the distance to the rules, then automate |

</details>