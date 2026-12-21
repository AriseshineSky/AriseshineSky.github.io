---
title: "Herb 把 ERB 解析成树：从字符串拼接走向结构化模板"
date: 2026-12-21 06:30:00 -0600
categories: [ruby, notes]
tags: [remote-ruby, ruby, erb, herb, prism, rails, html]
description: >-
  标准 ERB 只把模板编译成「字符串拼接的 Ruby 代码」，没有任何 HTML 结构信息，所以静态分析只能做字符串匹配；
  Herb 把 ERB 标签里的 Ruby 交给 Prism 解析，让 `<% if %>` 与 `<% end %>` 配成一个节点、内容成为子节点，
  并提供 extract 模式把模板降级成 Ruby 复用 standardrb，在编译期拒绝非法 HTML。
---

> 素材：Remote Ruby #315 — Herb with Marco Roth，[remoteruby.com/2260490/episodes/17631203](https://www.remoteruby.com/2260490/episodes/17631203)。
> 原文摘录：[Remote Ruby 技术摘录](/posts/remote-ruby-technical-notes/)。
> 说明：本文是单期精读；节目里的数字均为口播、未复现，正文标「口播」。

模板工具一直有个尴尬的位置：编辑器把它当纯文本，Ruby 解析器把它当嵌入式文档，HTML 校验器看不到 `<% %>` 里面在干什么。三方都只看到自己那一半，于是「这段 ERB 到底生成了什么结构」这个问题从来没有确定答案。

Marco Roth 在 #315 讲 Herb 时，落点很明确：**不是做一个更快的 ERB，而是让 ERB 拥有结构**。这篇按「ERB 编译产物的形状 → Herb 的解析策略 → extract 模式 → 编译期校验 → Prism 为什么现在才有」整理。

## TL;DR

- 标准 ERB 的编译产物是**一段 Ruby 字符串拼接代码**，没有任何 HTML 结构信息——这是「模板静态分析做不深」的根本原因（口播 @00:03:27）。
- Herb 用 **Prism** 解析 ERB 标签里的 Ruby，所以知道 `<% if %>` 是一个未闭合的语法结构（口播 @00:13:22）。
- 因此 `<% if %>` 和 `<% end %>` 能被配成**一个节点**，中间内容成为这个节点的子节点（@00:12:31）——这是 ERB 第一次拥有真正的树。
- `extract` 模式只输出 Ruby 字符串，可以直接喂给 standardrb 等既有工具（@00:14:04）。
- 编译期拒绝非法 HTML：缺闭合标签就不给编译（@00:19:39），理由是浏览器对错误 HTML 的处理属于未定义行为，所以在编译期把解释空间消掉（@00:19:47）。
- 这一切的前提是 Prism：Ruby 3.3 起成为默认解析器（口播 @00:21:02），活跃解析器从 ~11 个收敛到 ~3 个（口播 @00:21:29）。

<details markdown="1">
<summary>English</summary>

Template tooling has always sat in an awkward spot: editors treat templates as plain text, Ruby parsers treat them as embedded documents, HTML validators cannot see what happens inside `<% %>`. Each side only sees half, so "what structure does this ERB actually produce" has never had a definite answer.

In episode #315 Marco Roth is precise about what Herb is: **not a faster ERB, but an ERB that has structure**. This post follows the chain: what ERB compiles to, how Herb parses it, the extract mode, compile-time validation, and why Prism made this possible now.

- Standard ERB compiles to **Ruby code that concatenates strings**, with no HTML structure information at all — the root reason template static analysis stays shallow (spoken @00:03:27).
- Herb parses the Ruby inside ERB tags with **Prism**, so it knows `<% if %>` is an unclosed syntactic construct (spoken @00:13:22).
- Therefore `<% if %>` and `<% end %>` pair into **one node**, with the content between them as its children (@00:12:31) — the first time ERB has a real tree.
- `extract` mode emits only Ruby source, which can be fed straight into existing tools such as standardrb (@00:14:04).
- Invalid HTML is rejected at compile time: a missing closing tag fails the build (@00:19:39), because browser handling of broken HTML is undefined behavior, so the interpretation space is removed at compile time (@00:19:47).
- All of this rests on Prism: the default parser since Ruby 3.3 (spoken @00:21:02), shrinking active parsers from about 11 to about 3 (spoken @00:21:29).

</details>

## 一、ERB 编译出来的是字符串，不是树

要理解 Herb 在解决什么，先看 ERB 实际编译成什么。模板：

```erb
<% if user.admin? %>
  <p>admin</p>
<% end %>
```

编译产物（本地 ruby 3.3.8 实测，`ERB#src`）：

```ruby
#coding:UTF-8
_erbout = +'';  if user.admin? ; _erbout.<< "\n  <p>admin</p>\n".freeze

;  end ; _erbout.<< "\n".freeze
; _erbout
```

自己跑一遍：

```bash
ruby -rerb -e 'puts ERB.new(File.read("app/views/users/show.html.erb")).src'
```

注意这份产物的形状：

- `<p>` 只是**字符串字面量的一部分**，不是一个节点；
- `if` 是 Ruby 的 `if`，但它只在生成器代码里存在，模板视图里看不到「这里有一个条件块」；
- 拼接顺序（`_erbout.<<`）就是全部语义，没有任何嵌套结构。

所以旁观者能做的事很少：

> "标准 ERB 只看到字符串与 Ruby 片段，对周围 HTML 结构完全无感知" —— @00:03:27（口播，摘录里为译文）

后果是具体的。想回答「这个 `<div>` 有没有闭合」，你只能数文本里的 `<div>` 和 `</div>`——而 ERB 标签可能整段决定要不要输出开标签：

```erb
<% if expanded? %>
  <div class="panel">
<% end %>
  <p>content</p>
<% if expanded? %>
  </div>
<% end %>
```

这段代码的字符串匹配计数是平衡的，运行时结构也是对的；但没有任何静态工具能只靠文本判断这一点，因为「开标签」和「闭标签」分属两个不同分支。

<details markdown="1">
<summary>English</summary>

To see what Herb solves, look at what ERB actually compiles to. Template:

```erb
<% if user.admin? %>
  <p>admin</p>
<% end %>
```

Compiled output (measured locally on ruby 3.3.8, `ERB#src`):

```ruby
#coding:UTF-8
_erbout = +'';  if user.admin? ; _erbout.<< "\n  <p>admin</p>\n".freeze

;  end ; _erbout.<< "\n".freeze
; _erbout
```

Run it yourself:

```bash
ruby -rerb -e 'puts ERB.new(File.read("app/views/users/show.html.erb")).src'
```

Look at the shape of that output:

- `<p>` is only **part of a string literal**, not a node;
- `if` is Ruby's `if`, but it exists only in the generator code; the template view has no "conditional block here";
- Concatenation order (`_erbout.<<`) is the entire semantics — there is no nesting.

So an outside observer can do very little:

> "Standard ERB sees only strings and Ruby fragments, with no awareness of the surrounding HTML structure" —— @00:03:27 (spoken; translated in the dossier)

The consequences are concrete. To answer "is this `<div>` closed", you can only count `<div>` and `</div>` in the text — while ERB tags may decide whether to emit the opening tag at all:

```erb
<% if expanded? %>
  <div class="panel">
<% end %>
  <p>content</p>
<% if expanded? %>
  </div>
<% end %>
```

Text counting is balanced here and the runtime structure is correct, but no static tool can decide that from text alone, because the opening and closing tags live in two different branches.

</details>

## 二、Herb 的解法：标签里的 Ruby 交给 Prism

Herb 的关键设计只有一句话：**把 ERB 标签里的 Ruby 交给 Prism 判断完整性**。

> "But since Herb is using Prism underhood to actually parse the Ruby in these ERB tags, we can understand what's going on" —— @00:13:22

为什么这一步是决定性的？因为 ERB 标签里的 Ruby 是**碎片**：`<% if x %>` 单独拿出来是语法错误（缺 `end`）。传统做法只能记住「我见过一个 `if`」，靠计数和正则配对；而如果那是一个真正的解析器，它就能知道：

- `<% if %>` 打开了一个结构性语法节点，且还没闭合；
- 后续文本、表达式、嵌套标签都属于这个节点内部；
- `<% end %>` 关闭它，于是**两者成为一个节点**，中间内容成为子节点（@00:12:31）。

这是与「字符串拼接」的根本区别。用树表示大致是这样：

```text
Document
└── Element <div class="panel">      ← wrapped by the ERB condition
    ├── RubyIf (user.admin?)
    │   ├── Text "\n  "
    │   ├── Element <p>
    │   │   └── Text "admin"
    │   └── Text "\n"
    └── ...
```

有了树，很多以前做不到的事变成机械操作：

| 问题 | 字符串匹配 | 有树的解析器 |
| --- | --- | --- |
| 这个 `<div>` 闭合了吗 | 数标签，遇到分支就失真 | 沿祖先链判断 |
| 这个属性在哪个标签上 | 正则可能跨标签误匹配 | 属性挂在具体元素节点上 |
| `if` 和 `end` 配对了吗 | 数出现次数 | 按语法节点的开闭判断 |
| 这段内容在什么上下文里 | 无法回答 | 记为父子关系 |

注意最后一行：**上下文**才是静态分析的核心。`href="javascript:..."` 在 `<a>` 上和在 `<link>` 上是两种风险；没有树，你连「这个 `href` 属于哪个标签」都得靠猜。

<details markdown="1">
<summary>English</summary>

Herb's key design is one sentence: **hand the Ruby inside ERB tags to Prism to judge completeness**.

> "But since Herb is using Prism underhood to actually parse the Ruby in these ERB tags, we can understand what's going on" —— @00:13:22

Why is that decisive? Because the Ruby inside ERB tags is **fragmented**: `<% if x %>` on its own is a syntax error (missing `end`). Traditional tooling can only remember "I saw an `if`" and pair it by counting or regex. A real parser instead knows:

- `<% if %>` opens a structural syntax node that is not closed yet;
- The following text, expressions and nested tags all belong inside that node;
- `<% end %>` closes it, so **the two become one node** with the content between them as children (@00:12:31).

That is the fundamental difference from string concatenation. As a tree:

```text
Document
└── Element <div class="panel">      ← wrapped by the ERB condition
    ├── RubyIf (user.admin?)
    │   ├── Text "\n  "
    │   ├── Element <p>
    │   │   └── Text "admin"
    │   └── Text "\n"
    └── ...
```

With a tree, many previously impossible checks become mechanical:

| Question | String matching | A parser with a tree |
| --- | --- | --- |
| Is this `<div>` closed? | Count tags; wrong once branches appear | Walk the ancestor chain |
| Which tag owns this attribute? | Regex may match across tags | Attributes hang off concrete element nodes |
| Are `if` and `end` paired? | Count occurrences | Decide by syntax node open/close |
| What context is this content in? | Cannot answer | Recorded as parent/child |

Note the last row: **context** is what static analysis is really about. `href="javascript:..."` is a different risk on `<a>` than on `<link>`; without a tree you cannot even tell which tag a `href` belongs to.

</details>

## 三、extract 模式：把模板降级成 Ruby，复用现有 lint

Herb 有两个「输出模式」，用途不同：

1. **解析成模板树**：给 Herb 自己的分析器、编辑器插件用；
2. **`extract` 模式**：只输出模板里的 Ruby 字符串（@00:14:04）。

`extract` 的价值不在于「新功能」，而在于**复用生态**。你不需要为 ERB 重写一套 lint 规则，只要把模板里的 Ruby 片段按行号对齐地抽出来，standardrb / RuboCop 就能照常工作。

为什么必须「按原位置」抽？因为 lint 报告要能定位回模板行：

```erb
<div class="row">
  <% user.posts.each do |post| %>        <!-- line 2 -->
    <%= post.title.upcase() %>           <!-- line 3 -->
  <% end %>
</div>
```

抽出来的 Ruby 大致是：

```ruby
# Ruby extracted from the ERB template (shape only; line numbers must match the template)
user.posts.each do |post|
  post.title.upcase()
end
```

然后对这段跑 standardrb，`upcase()` 的空括号会被报出来；如果 extract 保留了行号偏移，告警就能直接指到模板第 3 行。

这条设计思路值得抄：**新工具不要重造 lint，先把输入转换成已有工具能吃的形状**。Herb 花在 Prism 集成上的力气，直接换来了整条 Ruby 生态的规则集。

顺带一个判断：如果一个模板工具宣称「支持 lint」，先问它输出的是**行号**还是**字节偏移**。给不出可回指的位置，报告就没有办法被修复。

<details markdown="1">
<summary>English</summary>

Herb has two output modes with different jobs:

1. **Parse into a template tree**: for Herb's own analyzer and editor plugins;
2. **`extract` mode**: emit only the Ruby source from the template (@00:14:04).

The value of `extract` is not novelty but **ecosystem reuse**. You do not rewrite lint rules for ERB; you pull the Ruby fragments out with line numbers preserved, and standardrb / RuboCop work unchanged.

Why must it be position-preserving? Because lint reports must map back to template lines:

```erb
<div class="row">
  <% user.posts.each do |post| %>        <!-- line 2 -->
    <%= post.title.upcase() %>           <!-- line 3 -->
  <% end %>
</div>
```

The extracted Ruby is roughly:

```ruby
# Ruby extracted from the ERB template (shape only; line numbers must match the template)
user.posts.each do |post|
  post.title.upcase()
end
```

Running standardrb on that reports the empty parens in `upcase()`; if extract preserves the line offset, the warning points at template line 3.

The design principle is worth copying: **a new tool should not rebuild lint; first reshape its input into something existing tools accept**. The effort Herb spent on Prism integration buys the entire Ruby rule set.

One check to apply elsewhere: if a template tool claims "lint support", ask whether it reports **line numbers** or byte offsets. Without a location you can jump back to, a report cannot be fixed.

</details>

## 四、编译期拒绝非法 HTML

Herb 的第二个硬决定是：**非法 HTML 不给编译**。

- 缺闭合标签就不给编译（@00:19:39）；
- 理由：浏览器对错误 HTML 的处理属于未定义行为，所以在编译期把解释空间消掉（@00:19:47，摘录里为译文）。

这条在 Rails 生态里是反常规的。浏览器对坏 HTML 极其宽容：`<p>` 会自动闭合、`<table>` 会重排、嵌套错误会被「修复」成某个树。宽容的代价是**同一段坏字节在不同引擎里可能得到不同结果**。

所以这里其实有两个不同的策略：

| 策略 | 代表 | 好处 | 代价 |
| --- | --- | --- | --- |
| 运行时宽容（浏览器的做法） | 浏览器 | 老页面不会全挂 | 结果依赖实现，无法推理 |
| 编译期严格（Herb 的做法） | Herb | 错误在构建时暴露，输出结构可推理 | 存量模板要修 |

对团队的影响很直接：如果模板在编译期就拒绝非法 HTML，那么「上线后某个页面的 `<div>` 少了一个闭合」这类问题会提前到 CI。代价是你得先把存量模板修干净，而这通常是这个方案真正的成本。

```erb
<!-- Fails at compile time: <div> is never closed -->
<div class="card">
  <p>title</p>
```

对比 Rails 的默认行为：模板在请求时才编译（开发环境按需、生产环境预编译），HTML 的合法性根本不参与编译——`ActionView::Template::Error` 只在 Ruby 层语法出错时出现，不会因为漏了 `</div>` 而报错。这就是 Herb 想补的那一格。

<details markdown="1">
<summary>English</summary>

Herb's second hard decision: **invalid HTML does not compile**.

- A missing closing tag fails the build (@00:19:39);
- Rationale: browser handling of broken HTML is undefined behavior, so the interpretation space is removed at compile time (@00:19:47, translated in the dossier).

That is unconventional in the Rails ecosystem. Browsers are extremely forgiving with broken HTML: `<p>` closes itself, `<table>` gets rearranged, bad nesting is "repaired" into some tree. The price of that tolerance is that **the same broken bytes can yield different results in different engines**.

So there are really two strategies:

| Strategy | Example | Benefit | Cost |
| --- | --- | --- | --- |
| Tolerant at runtime (browsers) | Browsers | Old pages never fully break | Results depend on the implementation; not reason-able |
| Strict at compile time (Herb) | Herb | Errors surface at build time; output is predictable | Existing templates must be fixed |

The team impact is direct: if invalid HTML fails at compile time, "a page shipped with one missing `</div>`" moves into CI. The price is cleaning up existing templates first, which is usually the real cost of adopting it.

```erb
<!-- Fails at compile time: <div> is never closed -->
<div class="card">
  <p>title</p>
```

Compare Rails' default: templates compile at request time (lazily in development, precompiled in production), and HTML validity plays no part — `ActionView::Template::Error` appears for Ruby-level syntax problems, never for a missing `</div>`. That is the gap Herb fills.

</details>

## 五、Prism 的背景：为什么现在才有可用解析器

Herb 能成立，前提是「有一个能被当作库调用的、准确的 Ruby 解析器」。这个前提是最近几年才有的。

Prism 的起点不是「Ruby 需要新解析器」，而是要写 formatter，先得有可靠 AST（@00:18:18）。当时的处境很具体：

- Shopify 实际在维护大约 **5 个解析器**（TruffleRuby、CRuby、Sorbet、RuboCop…）（@00:19:41，口播）；
- 它们都卡在 pattern matching 支持上；
- 从立项到交付约 **2.5 年**（@00:20:16，口播）。

结果：

- Ruby 3.3 起 Prism 成为默认解析器（@00:21:02，口播）；
- 采用方包括 JRuby、TruffleRuby、Natalie、PicoRuby 等；
- 活跃解析器从 ~11 个收敛到 ~3 个（@00:21:29，口播）。

对模板工具的直接影响是：**解析器从「每个工具自己写一个」变成「一个共享的库」**。Herb 不需要自己实现 Ruby 语法，只要调用 Prism，并且能和 Ruby 解释器对同一段代码给出一致的判断。这也是为什么「`<% if %>` 是否未闭合」这种问题现在才有确定答案——它本质上要求模板工具和 Ruby 解析器对语法的理解完全一致。

顺带一个工程结论：Prism 的错误恢复设计（永远返回一棵树 + 错误列表，不抛异常）正好是模板工具需要的形状，因为模板在编辑过程中**永远处于语法不完整状态**。

版本口径提醒：上面「Ruby 3.3 起成为默认解析器」是节目里的说法（@00:21:02，口播），本文只记录节目口径，没有独立核实；Prism 与你所用 Ruby 版本的绑定关系，请按该版本的发行说明核对。

<details markdown="1">
<summary>English</summary>

Herb only works if "an accurate Ruby parser callable as a library" exists, and that premise is recent.

Prism did not start from "Ruby needs a new parser"; it started from needing a reliable AST to write a formatter (@00:18:18). The situation was concrete:

- Shopify was effectively maintaining about **5 parsers** (TruffleRuby, CRuby, Sorbet, RuboCop…) (@00:19:41, spoken);
- All of them were stuck on pattern matching support;
- It took roughly **2.5 years** from project start to delivery (@00:20:16, spoken).

The outcome:

- Prism has been the default parser since Ruby 3.3 (@00:21:02, spoken);
- Adopters include JRuby, TruffleRuby, Natalie, PicoRuby;
- Active parsers collapsed from about 11 to about 3 (@00:21:29, spoken).

The direct consequence for template tools: parsing went from "every tool writes its own" to "one shared library". Herb does not implement Ruby syntax; it calls Prism and can match the interpreter's judgment on the same code. That is precisely why questions like "is this `<% if %>` unclosed" only have a definite answer now — it requires the template tool and the Ruby parser to agree completely on syntax.

One engineering note: Prism's error recovery (always return a tree plus an error list, never raise) is exactly the shape template tools need, because a template is **permanently syntactically incomplete** while being edited.

Version caveat: "the default parser since Ruby 3.3" is the show's wording (@00:21:02, spoken). This post only records what the episode says; it was not independently verified. Check the release notes of the Ruby version you actually run for how Prism is bound to it.

</details>

## 要做什么

| 场景 | 动作 |
| --- | --- |
| 模板里 HTML 结构经常漏闭合 | 先跑一次 Herb 的编译校验，把存量问题列清再决定是否接入 CI |
| 想给 `.erb` 加 lint | 优先走 extract 模式喂 standardrb，不要为模板重写规则集 |
| 已有大量 `if`/`end` 跨标签的模板 | 这类模板是结构化解析的主要收益点，也是编译校验最可能报错的地方 |
| 想评估引入成本 | 统计模板行数 + 现有 `</div>` 不平衡的数量，成本约等于后者的修复量 |
| 关注 Prism 相关升级 | Ruby 3.3 起 Prism 是默认解析器，工具链兼容性按此版本对齐（口播 @00:21:02） |
| 需要精确的错误位置 | 要求工具输出「模板行号」而不是「生成代码行号」 |

<details markdown="1">
<summary>English</summary>

| Case | Action |
| --- | --- |
| Templates often miss closing HTML tags | Run Herb's compile check once, list existing problems, then decide whether to wire it into CI |
| You want lint on `.erb` | Prefer extract mode into standardrb instead of rewriting the rule set for templates |
| Many templates with `if`/`end` spanning tags | Those are where structured parsing pays off most, and where compile validation will complain first |
| Estimating adoption cost | Count template lines and unbalanced `</div>` occurrences; the cost is roughly the latter |
| Tracking Prism-related upgrades | Prism is the default parser since Ruby 3.3; align tooling compatibility to that (spoken @00:21:02) |
| You need precise error locations | Require template line numbers, not generated-code line numbers |

</details>

## 参考

- [Remote Ruby #315 — Herb with Marco Roth](https://www.remoteruby.com/2260490/episodes/17631203)
- [marcoroth/herb](https://github.com/marcoroth/herb)
- [Herb 官方文档](https://herb-tools.dev/)
- [ruby/prism](https://github.com/ruby/prism)
- [Prism 文档](https://ruby.github.io/prism/)
- 站内：[Remote Ruby 技术摘录](/posts/remote-ruby-technical-notes/)

<details markdown="1">
<summary>English</summary>

- [Remote Ruby #315 — Herb with Marco Roth](https://www.remoteruby.com/2260490/episodes/17631203)
- [marcoroth/herb](https://github.com/marcoroth/herb)
- [Herb documentation](https://herb-tools.dev/)
- [ruby/prism](https://github.com/ruby/prism)
- [Prism documentation](https://ruby.github.io/prism/)
- On this site: [Remote Ruby technical notes](/posts/remote-ruby-technical-notes/)

</details>
