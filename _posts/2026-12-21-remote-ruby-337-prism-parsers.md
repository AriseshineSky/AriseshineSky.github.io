---
title: "Prism 为什么重写 Ruby 解析器：错误恢复、Pike VM 与「注释不能丢」"
date: 2026-12-21 07:00:00 -0600
categories: [ruby, notes]
tags: [remote-ruby, ruby, prism, parsing, formatter, yaml, regexp]
description: >-
  这一期讲清 formatter 为什么逼出 Prism、Ruby 为什么没有错误恢复的同步点、
  以及 Pike VM 如何把正则从指数回溯换成线性扫描；读者能拿到「永远返回树 +
  错误列表」的 API 契约与本地 3.3.8 的真实报错形状（活跃解析器 11→3，口播）。
---

> 素材：Remote Ruby #337 — Kevin Newton on Prism，[remoteruby.com/2260490/episodes/18619103](https://www.remoteruby.com/2260490/episodes/18619103)。
> 原文摘录：[Remote Ruby 技术摘录](/posts/remote-ruby-technical-notes/)。
> 说明：本文是单期精读；节目里的数字均为口播、未复现，正文标「口播」。

解析器属于「一辈子不需要碰，碰一次要两年半」的基础设施。这期嘉宾 Kevin Newton 同时在做
Prism（Ruby 解析器）、Exreg（正则引擎）和 Psych::Pure（YAML），三条线共享同一个判断：
**工具链要可靠，靠的是把「失败」变成数据结构，而不是变成异常**。

## TL;DR

- 重写解析器的起点不是「Ruby 缺解析器」，而是**要写 formatter，必须先有可靠的 AST**（@00:18:18）；当时 Shopify 手上约 **5 个解析器**（口播），全卡在 pattern matching 支持上（@00:19:41），立项到交付约 **2.5 年**（口播，@00:20:16）。
- 官方表述要精确：Ruby 3.3 的发布说明写的是「default gem」+ `ruby --parser=prism`（**仅调试用**），口播的「成为默认解析器」是趋势概括。
- 错误恢复在 Ruby 里没有 C/JS 的分号当同步点，只能靠**上下文栈回退**、**多分支取错误最少的一支**、**宁可少报错**（@00:25:05、@00:25:40、@00:26:03）。
- API 契约是「**永远给你一棵树 + 一份错误列表**，从不抛语法异常」（@00:26:36）；本地核对 `Prism.parse("\xff\xfe".b)` 也返回 `ParseResult`。
- Exreg 用 **Pike VM** 同时推进状态集合，代价与输入长度线性相关、没有回溯（@00:33:47）；Ruby 给 `Regexp` 加超时是止血，换引擎才是换血。
- YAML 的真问题不是「看不懂注释」，而是 **libyaml 解析时就把注释丢了**，所以 `Psych` 无法 round-trip；`Psych::Pure` 树与注释**分两趟解析再按位置挂载**（@00:44:11、@00:45:40）。

<details markdown="1">
<summary>English</summary>

Parsers are the infrastructure you touch once and then spend two and a half years on. Kevin Newton works on Prism (a Ruby parser), Exreg (a regex engine) and Psych::Pure (YAML), and all three share one judgement: **tooling becomes reliable when failure becomes a data structure, not an exception**.

- The rewrite did not start from "Ruby needs a parser" but from **writing a formatter, which needs a reliable AST** (@00:18:18). Shopify had about **5 parsers** (spoken), all blocked on pattern matching (@00:19:41), and delivery took about **2.5 years** (spoken, @00:20:16).
- Be precise about the official wording: Ruby 3.3's notes say "default gem" plus `ruby --parser=prism` (**debugging only**). The spoken "default parser" summarises the direction.
- Ruby has no semicolon sync point like C/JS, so recovery relies on **popping a context stack**, **keeping the branch with fewest errors**, and **reporting fewer errors on purpose** (@00:25:05, @00:25:40, @00:26:03).
- The contract: **a tree plus a list of errors, always**, never a syntax exception (@00:26:36); locally `Prism.parse("\xff\xfe".b)` returns a `ParseResult`.
- Exreg's **Pike VM** advances a state set, so cost is linear in input length with no backtracking (@00:33:47). Ruby's `Regexp` timeout stops the bleeding; a new engine replaces the blood.
- The YAML problem is that **libyaml drops comments while parsing**, so `Psych` cannot round-trip; `Psych::Pure` parses **tree and comments in two passes** and attaches them by position (@00:44:11, @00:45:40).

</details>

## 一、起点不是「Ruby 缺解析器」，而是「formatter 缺 AST」

> 要写 formatter，先得有可靠 AST —— 摘录 §9.1，@00:18:18

要写一个把源码重排、语义不变的 formatter，你必须拿到完整的树：节点位置、token 边界、错误位置。旧的 `parse.y` 是为「编译」优化的——遇到错误立刻终止，也不保留完整注释与位置。于是「写 formatter」这个需求，反过来要求一个**面向工具**的解析器。

第二个动机是维护成本：Shopify 内部实际在维护 TruffleRuby、CRuby（`parse.y`）、Sorbet、RuboCop 等**约 5 份解析器实现**（口播，@00:19:41），而且都卡在 pattern matching 上。这句话值得展开——**一份语法要写五遍**。`case/in` 这类 pattern matching 语法落地之后，五份实现各自补一遍：`in` 与 `=>` 的组合、find pattern、括号省略，都不是加几条 production 能解决的。这就是「一份语法、五份实现、五种 bug」的结构性成本。

时间成本也直白：立项到交付约 **2.5 年**（口播，@00:20:16）。结果按官方说法（我核对了 3.3.0 发布说明）：

| 说法 | 出处 | 表述 |
| --- | --- | --- |
| 「3.3 起 Prism 成为默认解析器」 | 口播 @00:21:02 | 节目概括 |
| 「Introduced the Prism parser as a default gem」 | [Ruby 3.3.0 发布说明](https://www.ruby-lang.org/en/news/2023/12/25/ruby-3-3-0-released/)（2023-12-25） | 官方原文 |
| 「`ruby --parser=prism` 可试用，该开关**仅用于调试**」 | 同上 | 官方原文 |

即：3.3 的官方定位是 **default gem**（随 Ruby 安装、`require "prism"` 直接可用），`--parser=prism` 是调试开关；「默认解析器」是后来的方向，口播提前说成了既成事实。写文档时按官方措辞更安全。采用方包括 JRuby、TruffleRuby、Natalie、PicoRuby，**活跃解析器从约 11 个收敛到约 3 个**（口播，@00:21:29）——收益不是快多少，而是新语法只实现一次。

<details markdown="1">
<summary>English</summary>

The dossier's one-liner for this: to write a formatter, you first need a reliable AST (dossier §9.1, @00:18:18).

A formatter that reflows source without changing semantics needs the whole tree: node positions, token boundaries, error locations. The old `parse.y` was optimised for compiling — it aborts on the first error and keeps neither complete comments nor positions. So "write a formatter" turned into "we need a parser built for tooling".

The second motive is maintenance: Shopify was effectively maintaining TruffleRuby's, CRuby's (`parse.y`), Sorbet's and RuboCop's parsers — **about 5 implementations** (spoken, @00:19:41) — all blocked on pattern matching. Unpack that: **one grammar written five times**. Once `case/in`-style pattern matching landed, five implementations each needed it, and `in` versus `=>`, find patterns and optional parentheses are not a few extra productions. One grammar, five implementations, five kinds of bugs.

The time cost: about **2.5 years** (spoken, @00:20:16). The outcome, per the official notes I checked:

| Claim | Source | Wording |
| --- | --- | --- |
| "Prism is the default parser from 3.3" | spoken @00:21:02 | the show's summary |
| "Introduced the Prism parser as a default gem" | [Ruby 3.3.0 notes](https://www.ruby-lang.org/en/news/2023/12/25/ruby-3-3-0-released/) (2023-12-25) | official |
| "`ruby --parser=prism`, the flag is for **debugging** only" | same | official |

So 3.3's official framing is **default gem** (`require "prism"` just works), with `--parser=prism` a debugging flag; "default parser" is where it headed. Adopters include JRuby, TruffleRuby, Natalie and PicoRuby, with **active parsers going from roughly 11 to roughly 3** (spoken, @00:21:29) — the payoff is implementing new syntax once, not raw speed.

</details>

## 二、错误恢复在 Ruby 里为什么特别难

错误恢复的通用套路是「同步点」：出错后向后跳过 token，直到遇到**确定无害**的边界（C/JS 的分号），再重新开始。Ruby 没有这个边界：

> "Unfortunately, in Ruby, that completely does not exist. There's like absolutely no place you can do that because white space is very semantically significant" —— @00:24:41

换行和空格在 Ruby 里带语义：行尾 `+` / `.` 表示表达式继续；行首 `.` 是 leading-dot 续行；`do` / `{` 与 block 参数绑定优先级相关；修饰符 `if` / `unless` 的边界取决于位置。所以「跳到下一个换行」本身就是错的——你可能把一条合法续行切断。Prism 用三招补缺口：

1. **上下文栈回退**：遇到位置异常的 `end`，向上回退，假设它在关外层结构（@00:25:05）。
2. **多分支试解析，选语法错误更少的一支**（最少错误恢复）；典型歧义是 `class` / `def` 共用 `end`（@00:25:40）。
3. **宁可少报错**，也不给出会把人带偏的错误（@00:26:03）。

三招在真实输出里看得见。本地 Ruby 3.3.8 跑一段残缺代码，第二条错误就是「上下文栈回退」的产物：

```ruby
require "prism"

result = Prism.parse("def foo(x)\n  1 +\nend\n")
result.success?  # => false
result.errors.map { |e| [e.location.start_line, e.message] }
# => [[3, "unexpected 'end'; expected an expression after the operator"],
#     [3, "unexpected 'end', assuming it is closing the parent method definition"]]
result.value.class  # => Prism::ProgramNode，树照样给你

Prism.parse("class A\n  def b\n    1\n  end\nend\nend\n")
      .errors.map { |e| "#{e.location.start_line}:#{e.location.start_column} #{e.message}" }
# => ["6:0 unexpected 'end', ignoring it"]
```

`assuming it is closing the parent method definition` 不是客套话，是恢复策略的告白：解析器假设这个 `end` 关的是外层 `def`。而多出来的 `end` 走另一支——直接忽略。第三招的工程含义是**错误数量被主动控制**：把每个失败分支都报出来，用户会看到十条互相矛盾的错误。编辑器里「波浪线到处跳」，多半是恢复策略没做取舍。

<details markdown="1">
<summary>English</summary>

The general trick is a sync point: skip tokens until a **known-safe** boundary (a semicolon in C/JS) and restart. Ruby has none:

> "Unfortunately, in Ruby, that completely does not exist. There's like absolutely no place you can do that because white space is very semantically significant" — @00:24:41

Newlines and spaces carry meaning: a trailing `+` / `.` continues the expression, a leading `.` is leading-dot continuation, `do` / `{` interact with block-argument binding, and modifier `if` / `unless` depends on position. So "skip to the next newline" is itself wrong — you may cut a legal continuation in half. Prism uses three tricks:

1. **A context stack that pops back**: on a misplaced `end`, back off and assume it closes an outer construct (@00:25:05).
2. **Parse several branches, keep the one with fewest errors** (minimal-error recovery); the classic case is `class` / `def` sharing `end` (@00:25:40).
3. **Report fewer errors on purpose** rather than errors that mislead (@00:26:03).

All three show up in real output. On local Ruby 3.3.8, the second error is the context stack admitting itself:

```ruby
require "prism"

result = Prism.parse("def foo(x)\n  1 +\nend\n")
result.success?  # => false
result.errors.map { |e| [e.location.start_line, e.message] }
# => [[3, "unexpected 'end'; expected an expression after the operator"],
#     [3, "unexpected 'end', assuming it is closing the parent method definition"]]
result.value.class  # => Prism::ProgramNode，树照样给你

Prism.parse("class A\n  def b\n    1\n  end\nend\nend\n")
      .errors.map { |e| "#{e.location.start_line}:#{e.location.start_column} #{e.message}" }
# => ["6:0 unexpected 'end', ignoring it"]
```

`assuming it is closing the parent method definition` is not politeness but the strategy revealing itself: this `end` is assumed to close the outer `def`. An extra `end` takes the other branch — ignore it. The third trick means **the error count is managed**: report every failed branch and users get ten contradictory errors. "Squiggles jumping everywhere" in an editor usually means the recovery strategy refused to choose.

</details>

## 三、API 契约：永远返回一棵树

> "We will always give you back a tree, just always with a list of error messages" —— @00:26:36

四条可执行的约定：`Prism.parse(source)` 不抛语法异常，永远返回 `Prism::ParseResult`；`result.errors` 可为空；`result.success?` 只是 `errors.empty?` 的语法糖，不代表「可解析」；`result.value` 永远是可遍历的树，缺失的部分在对应字段上是 `nil`。

这条契约的消费者不是编译器，而是**用户还在打字的编辑器**：文件存到一半、光标停在 `def` 后面，源码在语法上必然不完整。若失败用异常表达，调用方只能写 `begin/rescue` 包住每次重解析，而且拿不到位置信息画标注。本地核对边界：

```ruby
Prism.parse("\xff\xfe".b).class  # => Prism::ParseResult，不抛异常
Prism.parse_success?("1 +")      # => false
Prism.parse_comments("# hi\n1")  # => [#<Prism::InlineComment>]
```

`parse_comments` 是另一个方向的证明：**注释是一等产物**，不必在树里找。三个入口对应三类调用方：

| API | 返回 | 谁用 |
| --- | --- | --- |
| `Prism.parse` | `ParseResult`（树 + errors） | formatter、linter、编辑器 |
| `Prism.parse_comments` | 注释节点数组 | 文档工具、注释保留型重写 |
| `Prism.parse_success?` | `true` / `false` | 只要「能不能过」的守卫 |

对自建工具链的要求：**不要在 API 边界把「有错误」变成异常**。把解析/校验结果设计成 `{ value:, errors: [...] }`，调用方才能在一个渲染周期里既画部分结果、又标问题。异常只适合表达「我完全没法继续」。

<details markdown="1">
<summary>English</summary>

> "We will always give you back a tree, just always with a list of error messages" — @00:26:36

Four executable rules: `Prism.parse(source)` never raises and always returns a `Prism::ParseResult`; `result.errors` may be empty; `result.success?` is sugar for `errors.empty?`, not "is parseable"; `result.value` is always a walkable tree, with `nil` in the fields where code is missing.

The consumer is not the compiler but **the editor while the user types**: half-saved files, a cursor after `def`, source that is necessarily incomplete. If failure were an exception, every reparse would need `begin/rescue` and would still yield no positions for annotations. Checked locally:

```ruby
Prism.parse("\xff\xfe".b).class  # => Prism::ParseResult，不抛异常
Prism.parse_success?("1 +")      # => false
Prism.parse_comments("# hi\n1")  # => [#<Prism::InlineComment>]
```

`parse_comments` proves the other direction: **comments are first-class**, no tree archaeology. The three entry points map onto three callers:

| API | Returns | Used by |
| --- | --- | --- |
| `Prism.parse` | `ParseResult` (tree + errors) | formatters, linters, editors |
| `Prism.parse_comments` | comment nodes | doc tools, comment-preserving rewrites |
| `Prism.parse_success?` | `true` / `false` | guards that only need yes/no |

The requirement for your own tooling: **never turn "has errors" into an exception at the boundary**. Shape results as `{ value:, errors: [...] }` so one render pass can show partial output and mark problems. Exceptions are for "I cannot continue at all".

</details>

## 四、Exreg：用 Pike VM 把回溯换掉

Ruby 的 `Regexp` 走回溯引擎（Onigmo）：尝试—失败—退回—换一条路，深度优先，最坏指数级。这就是 ReDoS 的成因——一个构造好的输入能让一次 `match?` 卡住整台机器。Exreg 的思路是换算法：

> "there's no backtracking because it's linear with respect to the input string" —— @00:33:47

Pike VM **同时推进一个状态集合**（NFA 模拟）：每读一个字符，整个集合前进一步，多个线程可能停在不同位置，总步数只与「输入长度 × 状态数」有关。代价是放弃部分特性，Exreg 的 README 明确列出：

| 不支持 | 原因 |
| --- | --- |
| look-ahead / look-behind（`(?=…)`、`(?<=…)`） | 需要回看已消费的输入 |
| backreference（`\1`、`\k<n>`） | 需要记住捕获组内容再比较 |
| full case folding、`\X`、`\K`、`\G`、条件表达式 | 实现范围取舍 |

这就是关键取舍：**线性时间与反向引用不可兼得**。要「不会 ReDoS」，就得接受表达式语言的一个子集。Ruby 侧的对照物是超时（口播 @00:32:31）——本地 3.3.8 核对，开关确实存在：

```ruby
Regexp.timeout = 0.05            # 全局，可读回
Regexp.timeout                   # => 0.05
Regexp::TimeoutError             # 常量存在
Regexp.new(/\A(a+)+\z/.source, timeout: 1.0)  # 也可以单条设置
```

但它止血不换血：超时只告诉你「这次匹配太久」，不告诉你「哪条输入会爆」；我按几条经典回溯样例在 3.3.8 上试跑，全部微秒级返回——Onigmo 的字面量预筛会掩盖大部分用例，**本地测不出问题不等于生产安全**。真正的防线是不在用户输入上跑可能回溯的正则：`Regexp.union` 白名单、字符串方法、或换线性引擎。

<details markdown="1">
<summary>English</summary>

Ruby's `Regexp` is a backtracking engine (Onigmo): try, fail, back up, try the other branch, depth first, exponential in the worst case. That is what ReDoS is — one crafted input pins a machine inside a single `match?`. Exreg changes the algorithm:

> "there's no backtracking because it's linear with respect to the input string" — @00:33:47

A Pike VM **advances a set of states** (an NFA simulation): each character moves the set forward, several threads may sit at different positions, and total work depends on input length times state count. The price is dropped features, which Exreg's README lists plainly:

| Not supported | Why |
| --- | --- |
| look-ahead / look-behind (`(?=…)`, `(?<=…)`) | needs to look back at consumed input |
| backreferences (`\1`, `\k<n>`) | needs captured contents to compare |
| full case folding, `\X`, `\K`, `\G`, conditionals | scope trade-off |

That is the trade-off: **linear time and backreferences cannot both be had**. To be ReDoS-proof you accept a subset. Ruby's answer is a timeout (spoken @00:32:31) — checked on 3.3.8, the switch exists:

```ruby
Regexp.timeout = 0.05            # 全局，可读回
Regexp.timeout                   # => 0.05
Regexp::TimeoutError             # 常量存在
Regexp.new(/\A(a+)+\z/.source, timeout: 1.0)  # 也可以单条设置
```

But it stops bleeding without replacing blood: a timeout says "this match took too long", never "which input explodes". I ran several classic backtracking samples on 3.3.8 and all returned in microseconds — Onigmo's literal prefiltering hides most cases, **so a clean local test is not a safety proof**. The real defence: no potentially backtracking pattern on user input — a `Regexp.union` whitelist, string methods, or a linear engine.

</details>

## 五、Psych：注释不是解析结果的一部分

反直觉的地方在于：`Psych` 其实**认识**注释，只是解析时丢掉了。

> 能识别注释但解析时丢弃，AST 里没有注释，所以无法 round-trip —— 摘录 §9.4，@00:44:11

对配置文件来说这是致命的：任何「读进来、改一个键、写回去」的工具都会抹掉注释、空行、引号风格、块折叠样式。所以 `Psych` 天然做不了 YAML 的 formatter。`Psych::Pure` 的策略是**分两趟**：

> 树和注释分两趟解析，再按位置启发式挂载 —— 摘录 §9.4，@00:45:40

接口在 README 里写得很清楚：`parse` / `load` 多一个 `comments:` 关键字，节点自己维护 leading / trailing 注释，算法复用 syntax_tree formatter 那套位置启发式。

```ruby
require "psych/pure"

Psych::Pure.parse("# 部署配置\nservices:\n  web:\n    command: bin/rails server\n", comments: true)
```

为什么不是「一趟带注释」：注释在 YAML 里不属于语法结构，只占位置。要么在词法阶段当 token 留下来（然后要回答「这个 token 属于哪个节点」），要么解析完结构再按行/列把注释贴回去。后者更容易做对。规范层面还有个坏消息：

> libyaml 没通过完整 YAML 一致性测试（面向 YAML 1.1），唯一完全合规的是 libfyaml，但不支持 Windows —— 摘录 §9.4，@00:47:57

与 `Psych::Pure` 的 README 对照，它站在规范另一侧：

| 维度 | libyaml（Psych 默认） | Psych::Pure |
| --- | --- | --- |
| 目标规范 | YAML 1.1 倾向 | **YAML 1.2 only** |
| 编码 | 多编码 | **UTF-8 only** |
| 注释 | 解析时丢弃 | `comments:` 保留并挂载 |
| 性能 | 快（C） | README 自称显著更慢 |
| 依赖 | 原生库 | 纯 Ruby，无原生依赖 |

对 Rails 项目最实用的一条：**先确认你依赖 1.1 还是 1.2 的语义**（`yes`/`no` 是否布尔、八进制写法、`on`/`off`），再选库——库的选择会改变配置文件的含义。

<details markdown="1">
<summary>English</summary>

The counter-intuitive part: `Psych` **does** see comments; it discards them while parsing.

> Comments are recognised but discarded during parsing, so the AST has none and round-tripping is impossible — dossier §9.4, @00:44:11

Fatal for config files: any "read, change one key, write back" tool erases comments, blank lines, quote style and block folding. So `Psych` cannot be a YAML formatter. `Psych::Pure` uses **two passes**:

> The tree and the comments are parsed in two passes and attached by position heuristics — dossier §9.4, @00:45:40

The README is explicit: `parse` / `load` take a `comments:` keyword, nodes keep their own leading / trailing comments, and the algorithm reuses syntax_tree's formatter heuristics.

```ruby
require "psych/pure"

Psych::Pure.parse("# 部署配置\nservices:\n  web:\n    command: bin/rails server\n", comments: true)
```

Why not one pass: in YAML a comment is not grammar, only position. Either keep it as a lexer token (and answer "which node owns this") or attach it afterwards by line/column. The latter is easier to get right. The spec news is bad:

> libyaml fails the full YAML conformance suite (it targets YAML 1.1); only libfyaml is fully compliant, and that does not support Windows — dossier §9.4, @00:47:57

Against `Psych::Pure`'s README, it sits on the other side:

| Dimension | libyaml (Psych default) | Psych::Pure |
| --- | --- | --- |
| Target spec | leans YAML 1.1 | **YAML 1.2 only** |
| Encoding | many | **UTF-8 only** |
| Comments | discarded | kept via `comments:` |
| Performance | fast (C) | README: significantly slower |
| Dependency | native library | pure Ruby, none |

The practical takeaway for a Rails app: **decide whether you depend on 1.1 or 1.2 semantics** (is `yes` boolean, octal forms, `on`/`off`) before choosing a parser — the library changes what your config means.

</details>

## 要做什么

| 场景 | 动作 |
| --- | --- |
| 自己写解析/校验 API | 返回 `{ value:, errors: [...] }`，有错误也不抛异常；错误带行列号 |
| 需要跨工具兼容 | 直接 `require "prism"` 用 `Prism.parse`，别再自己包 `Ripper` |
| 编辑器/表单实时校验 | 用 `result.errors` 画标注，用 `result.value` 渲染残缺结果 |
| 跑用户输入的正则 | 先除回溯：`Regexp.union` 白名单或字符串匹配；必要时 `Regexp.timeout = 0.5` 兜底 |
| 读写 YAML 且要保注释 | `Psych::Pure.parse(yaml, comments: true)`；先确认 1.1/1.2 语义差异 |
| 写 formatter / codemod | 选 AST 先确认「注释与位置是否完整」，否则 round-trip 必丢东西 |
| 升级到 Ruby 3.3+ | `--parser=prism` 只当调试开关；生产行为以官方发布说明为准 |

<details markdown="1">
<summary>English</summary>

| Case | Action |
| --- | --- |
| Writing a parse/validate API | Return `{ value:, errors: [...] }`; do not raise; include line and column |
| Needing cross-tool compatibility | `require "prism"` and use `Prism.parse` instead of wrapping `Ripper` |
| Live validation in an editor or form | Annotate from `result.errors`, render partial output from `result.value` |
| Running user-supplied regex | Kill backtracking first: `Regexp.union` whitelist or string matching; `Regexp.timeout = 0.5` as a backstop |
| Reading/writing YAML with comments | `Psych::Pure.parse(yaml, comments: true)`; confirm 1.1 vs 1.2 semantics |
| Writing a formatter or codemod | Verify the AST preserves comments and positions, or round-tripping loses data |
| Upgrading to Ruby 3.3+ | Treat `--parser=prism` as a debugging flag; follow the official notes |

</details>

## 参考

- [Remote Ruby #337 — Kevin Newton on Prism](https://www.remoteruby.com/2260490/episodes/18619103)（口播时间戳以此为准）
- [Ruby 3.3.0 发布说明](https://www.ruby-lang.org/en/news/2023/12/25/ruby-3-3-0-released/)（2023-12-25）：Prism 作为 default gem、API 列表、`--parser=prism`
- [ruby/prism](https://github.com/ruby/prism)：`portable, error tolerant, and maintainable`，C99 无依赖
- [Prism 文档](https://ruby.github.io/prism/)：`Prism.parse` / `parse_comments` / `parse_success?`
- [kddnewton/exreg](https://github.com/kddnewton/exreg)：非回溯 Unicode 正则，README 列明不支持 look-around 与 backreference
- [kddnewton/psych-pure](https://github.com/kddnewton/psych-pure)：YAML 1.2 only、UTF-8 only、`comments:`
- 站内：[Remote Ruby 技术摘录](/posts/remote-ruby-technical-notes/)（多期对照，含本期 §9.1–9.4）
