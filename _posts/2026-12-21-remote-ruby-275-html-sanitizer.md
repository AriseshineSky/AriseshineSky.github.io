---
title: "HTML 清洗的边界：扁平白名单、SVG 解析模式与版本错配"
date: 2026-12-21 06:00:00 -0600
categories: [ruby, notes]
tags: [remote-ruby, ruby, rails, html, sanitizer, nokogiri, sqlite]
description: >-
  Rails 的 HTML 清洗史能解释一件反直觉的事：白名单不是「多写几条规则」就能补上的，因为属性含义依赖标签，
  而解析器的模式和版本决定了「你以为的树」。这篇把这期访谈的四个机制分层讲清，
  并用 v8.1.3 源码核对 sanitizer_vendor 与 dom_testing 的 HTML 版本默认值。
---

> 素材：Remote Ruby #275 — Mike Dalessio on HTML parsing，[remoteruby.com/2260490/episodes/15617996](https://www.remoteruby.com/2260490/episodes/15617996)。
> 原文摘录：[Remote Ruby 技术摘录](/posts/remote-ruby-technical-notes/) · 源码对照：`rails/rails` v8.1.3（仅当引用 Rails 源码）。
> 说明：本文是单期精读；节目里的数字均为口播、未复现，正文标「口播」。

HTML 清洗是一个「看起来已经解决了」的问题：Rails 有 `sanitize` helper，有 `rails-html-sanitizer`，有 Loofah，有 Nokogiri。但 Mike Dalessio（Nokogiri / Loofah 作者）这期讲的全是这些组件**接不上的地方**，而每一处都对应一类真实可用的绕过。

四层问题，从浅到深：

1. **白名单粒度**：全局 tag 名单 + 全局属性名单，表达不了「这个属性只在这个标签上合法」；
2. **实现来源**：Rails 内嵌了一份 Loofah 的复刻，上游修漏洞、下游要重新追一遍；
3. **解析模式**：遇到 `<svg>` 解析器会切模式，白名单也得跟着切；
4. **解析版本**：服务端按 HTML4 解析清洗，浏览器按 HTML5 渲染，两边对同一段字节的树形理解不同。

后半部分是 sqlite3 gem 的两个具体数字，它们和 HTML 无关，但讲的是同一件事：**「正确」要靠维护成本兑现**。

## TL;DR

- 扁平白名单的根本问题是「属性 × 标签」是二维的，而 `allowed_attributes` 只有一维：`href` 在 `<a>` 和 `<link>` 上是完全不同的东西（@00:07:19）。
- Rails 最初的 sanitizer 用正则、出自 2000 年代中期的 wiki（@00:08:20）；正则引擎的 CVE 逼出重写（@00:09:16），最终以 Loofah 作为解析后端（@00:09:33）。
- 但 Rails 内那份实现开始 drift，上游的修正在下游要几个月后才出现（@00:11:27）——「下游 vendor 上游」的通用代价。
- 遇到 `<svg>` 会切换整个解析模式（@00:18:16），所以 SVG 需要单独的白名单（@00:17:41）。
- 最结构性的一条：解析版本 ≠ 渲染版本——服务端当 HTML4 解析，浏览器当 HTML5 渲染，本身就能引入漏洞（@00:31:06）。
- sqlite3 gem 的两个口播数字：旧调用约定的 deprecation 警告挂了 14 年才删（@00:31:58）；单文件 amalgamation 编译要 20–30 秒（@00:32:50），于是有了预编译 gem。

<details markdown="1">
<summary>English</summary>

HTML sanitization looks like a solved problem: Rails ships a `sanitize` helper, `rails-html-sanitizer`, Loofah and Nokogiri. What Mike Dalessio (author of Nokogiri and Loofah) talks about in this episode is exactly where these pieces **do not connect**, and each gap maps to a real bypass.

Four layers, shallow to deep:

1. **Allowlist granularity**: a global tag list plus a global attribute list cannot express "this attribute is only legal on this tag";
2. **Provenance**: Rails carries its own reimplementation of Loofah, so every upstream fix must be chased downstream;
3. **Parsing mode**: hitting an `<svg>` tag switches the parser into another mode, and the allowlist must switch with it;
4. **Parsing version**: the server parses and sanitizes as HTML4 while the browser renders as HTML5, so the two disagree about the tree.

The last part covers two concrete numbers about the sqlite3 gem. They are unrelated to HTML but make the same point: **correctness is paid for in maintenance cost**.

- The root problem with a flat allowlist is that "attribute × tag" is two-dimensional while `allowed_attributes` is one-dimensional: `href` on `<a>` and on `<link>` mean entirely different things (@00:07:19).
- Rails' first sanitizer used regular expressions, inherited from a mid-2000s wiki (@00:08:20); a regex-engine CVE forced a rewrite (@00:09:16), which ended with Loofah as the parsing backend (@00:09:33).
- Rails' in-tree implementation then drifted, so upstream fixes reached the downstream months late (@00:11:27) — the general price of vendoring upstream.
- Encountering `<svg>` switches the whole parsing mode (@00:18:16), so SVG needs a separate allowlist (@00:17:41).
- The most structural one: parse version is not render version — the server parses as HTML4, the browser renders as HTML5, and that alone can introduce vulnerabilities (@00:31:06).
- Two spoken numbers from the sqlite3 gem: a deprecation warning for old call conventions stayed for 14 years before removal (@00:31:58); compiling the single-file amalgamation takes 20–30 seconds (@00:32:50), which is why precompiled gems exist.

</details>

## 一、扁平白名单：`href` 在 `<a>` 和 `<link>` 上不是一回事

Rails 的清洗 API 长这样：

```ruby
# Action View's sanitize helper
sanitize(@post.body, tags: %w[a link], attributes: %w[href rel])
```

`tags:` 是一个数组，`attributes:` 也是一个数组。也就是说，你声明的是**两个全局集合**，而不是「哪些属性允许出现在哪些标签上」。核对 rails-html-sanitizer 1.7.0 可以看到这个结构就是类级别的两个扁平访问器：

```ruby
# rails-html-sanitizer 1.7.0: lib/rails/html/sanitizer.rb:148-153
attr_accessor :allowed_tags
attr_accessor :allowed_attributes

klass.allowed_tags = DEFAULT_ALLOWED_TAGS.dup
klass.allowed_attributes = DEFAULT_ALLOWED_ATTRIBUTES.dup
```

运行时取值同样是「options 覆盖，否则用类级扁平列表」：

```ruby
# rails-html-sanitizer 1.7.0: lib/rails/html/sanitizer.rb:182-184
def allowed_attributes(options)
  options[:attributes] || self.class.allowed_attributes
end
```

于是必然出现这个问题：

> "I guess I'm adding this attribute and it's allowed anywhere" —— @00:07:19

加一个属性 = 这个属性在所有已允许的标签上都合法。而同一个属性名在不同标签下语义完全不同：

| 属性 | 在 `<a>` 上 | 在 `<link>` 上 |
| --- | --- | --- |
| `href` | 用户可点的导航目标（`javascript:` 需过滤） | 外部资源引用（样式表、预加载、图标） |
| `rel` | 链接关系（`nofollow`、`noopener`） | 资源关系（`stylesheet`、`preload`、`icon`） |

所以「允许 `href`」这句话在两个标签上是两个安全决策。一次放宽覆盖了两种风险，而你只想放宽其中一种。

这也是 `sanitize` gem 存在的位置：它提供 **per-tag 规则**（`a` 上允许 `href`，`link` 上不允许），比 Rails 内置的粒度细一档。代价是你要自己维护那份配置，而 Rails 的默认白名单是「被 curation 过的」。

```ruby
# Expressing two-dimensional rules with the sanitize gem (shape only: attributes per tag)
Sanitize::Config.merge(Sanitize::Config::RELAXED,
  elements: %w[a link],
  attributes: {
    "a"    => %w[href rel],
    "link" => %w[rel]
  }
)
```

<details markdown="1">
<summary>English</summary>

Rails' sanitizing API looks like this:

```ruby
# Action View's sanitize helper
sanitize(@post.body, tags: %w[a link], attributes: %w[href rel])
```

`tags:` is an array and `attributes:` is an array. You declare **two global sets**, not "which attributes are allowed on which tags". In rails-html-sanitizer 1.7.0 that shape is literally two flat class-level accessors:

```ruby
# rails-html-sanitizer 1.7.0: lib/rails/html/sanitizer.rb:148-153
attr_accessor :allowed_tags
attr_accessor :allowed_attributes

klass.allowed_tags = DEFAULT_ALLOWED_TAGS.dup
klass.allowed_attributes = DEFAULT_ALLOWED_ATTRIBUTES.dup
```

Lookup follows the same logic — options override, otherwise the flat class list:

```ruby
# rails-html-sanitizer 1.7.0: lib/rails/html/sanitizer.rb:182-184
def allowed_attributes(options)
  options[:attributes] || self.class.allowed_attributes
end
```

So this problem is unavoidable:

> "I guess I'm adding this attribute and it's allowed anywhere" —— @00:07:19

Adding an attribute makes it legal on every allowed tag. But the same attribute name means different things on different tags:

| Attribute | On `<a>` | On `<link>` |
| --- | --- | --- |
| `href` | A navigation target the user clicks (must filter `javascript:`) | An external resource reference (stylesheet, preload, icon) |
| `rel` | Link relationship (`nofollow`, `noopener`) | Resource relationship (`stylesheet`, `preload`, `icon`) |

"Allow `href`" is therefore two separate security decisions on those two tags. One loosening covers both risks when you only wanted to loosen one.

That is the gap the `sanitize` gem fills: it offers **per-tag rules** (`href` allowed on `a`, not on `link`), one level finer than Rails' built-in. The price is that you own that configuration, while Rails' defaults are curated.

```ruby
# Expressing two-dimensional rules with the sanitize gem (shape only: attributes per tag)
Sanitize::Config.merge(Sanitize::Config::RELAXED,
  elements: %w[a link],
  attributes: {
    "a"    => %w[href rel],
    "link" => %w[rel]
  }
)
```

</details>

## 二、从正则到树：CVE、Loofah 与 drift

Rails 最初的 sanitizer 不是解析器，是一堆正则。来源也不神秘：2000 年代中期的 wiki 实现（@00:08:20）。在那个年代这是合理选择——没有可靠的 HTML 解析库，正则至少能跑。

问题是正则做不了树。而浏览器做的是树。只要两边对「这段字节是什么结构」理解不同，白名单就一定漏。

转折点是正则引擎本身的 CVE（@00:09:16）：一个用于清洗用户输入的组件，自己成了攻击面。这逼着 Rails 换成真解析器，最后以 **Loofah** 作为解析后端（@00:09:33）。

但接下来是更值得记的一段：

> "Rails' reimplementation of Loofah drifted, so upstream fixes appeared in Rails months late" —— @00:11:27

Rails 没有直接依赖 Loofah 的行为，而是在 `rails-html-sanitizer` 里复刻了一套等价实现。复刻一旦开始，就进入「上游修一个绕过、下游追一遍」的循环。时间差就是暴露窗口：Loofah 发布了修复，没用 Loofah 的应用仍然在用行为不同的那份实现。

| 阶段 | 实现方式 | 失效原因 |
| --- | --- | --- |
| 2000 年代中期 | 正则替换（来自 wiki 实现） | 不是树，与浏览器结构理解不一致 |
| CVE 之后 | 换成真解析器 | 引入依赖与性能成本 |
| Loofah 成为后端 | 上游持续修绕过 | 下游复刻导致修复延迟（drift） |

这条教训不只适用于 HTML：任何「在应用框架里重新实现一遍安全库」的做法都会 drift。要么直接用上游，要么承担追版本的团队成本。

<details markdown="1">
<summary>English</summary>

Rails' first sanitizer was not a parser, it was a pile of regular expressions inherited from a mid-2000s wiki implementation (@00:08:20). Reasonable at the time — no reliable HTML parsing library existed, and regex at least ran.

The problem is that regex cannot see a tree, while the browser does. As soon as the two sides disagree about "what structure is this byte sequence", the allowlist leaks.

The turning point was a CVE in the regex engine itself (@00:09:16): a component meant to clean user input had become attack surface. That forced Rails onto a real parser, ending with **Loofah** as the parsing backend (@00:09:33).

Then comes the part worth remembering:

> "Rails' reimplementation of Loofah drifted, so upstream fixes appeared in Rails months late" —— @00:11:27

Rails did not depend on Loofah's behavior directly; `rails-html-sanitizer` carries an equivalent reimplementation. Once a fork exists, you enter the loop of "upstream patches a bypass, downstream chases it". The lag is the exposure window: Loofah ships a fix, and apps that use the divergent copy still behave differently.

| Phase | Implementation | Why it failed |
| --- | --- | --- |
| Mid-2000s | Regex substitution (from a wiki implementation) | Not a tree; disagrees with browser structure |
| After the CVE | A real parser | Adds a dependency and performance cost |
| Loofah as backend | Upstream keeps patching bypasses | Downstream reimplementation delays fixes (drift) |

The lesson is not specific to HTML: any "we reimplemented the security library inside the framework" approach drifts. Either use upstream directly, or budget a team to chase versions.

</details>

## 三、SVG 会切换解析模式

这是最容易被低估的一条：

> "Encountering an `<svg>` tag switches HTML parsers into a different parsing mode entirely" —— @00:18:16

HTML 解析器里有「foreign content」的概念：一旦进入 `<svg>`（或 `<math>`），标签的大小写敏感性、属性名规则、自闭合语义都变了。这意味着两件事：

1. 你在 HTML 部分用的白名单假设，在 SVG 子树里可能不成立；
2. 清洗器如果在切模式时处理错了，就会在「HTML 视图」和「SVG 视图」之间制造差异——而浏览器只按自己的规则渲染。

所以 SVG 需要**单独的白名单**（@00:17:41）。而且这个白名单一旦放宽，动画面向的攻击面就直接打开：SVG 可以包含 `<animate>`、外部引用、滤镜，历史上也出过通过 SVG 触发脚本的路径。

```ruby
# Conservative: do not allow svg in user content unless you truly need it
sanitize(@post.body, tags: %w[p a em strong], attributes: %w[href])
```

```ruby
# When you do need graphics, give the svg subtree its own narrower rules
sanitize(@post.body,
  tags: %w[p a em strong svg path g circle],
  attributes: %w[href d fill viewBox])
```

这里要注意：第二段里 `d`、`fill`、`viewBox` 一旦被全局允许，在 HTML 标签上也就合法了——回到了第一节的问题。粒度不够时，唯一的办法是**分成两次清洗**：HTML 部分和 SVG 部分各自过自己的规则。

<details markdown="1">
<summary>English</summary>

This is the most underestimated one:

> "Encountering an `<svg>` tag switches HTML parsers into a different parsing mode entirely" —— @00:18:16

HTML parsers have a "foreign content" concept: once inside `<svg>` (or `<math>`), tag case sensitivity, attribute-name rules and self-closing semantics all change. Two consequences:

1. Allowlist assumptions that hold for HTML may not hold inside the SVG subtree;
2. If the sanitizer handles the mode switch incorrectly, it creates a difference between the "HTML view" and the "SVG view" — and the browser only renders by its own rules.

So SVG needs a **separate allowlist** (@00:17:41). And once that list loosens, the attack surface around animation opens up: SVG can carry `<animate>`, external references and filters, and history has paths where SVG triggers script.

```ruby
# Conservative: do not allow svg in user content unless you truly need it
sanitize(@post.body, tags: %w[p a em strong], attributes: %w[href])
```

```ruby
# When you do need graphics, give the svg subtree its own narrower rules
sanitize(@post.body,
  tags: %w[p a em strong svg path g circle],
  attributes: %w[href d fill viewBox])
```

Note the trap: in the second call, allowing `d`, `fill` and `viewBox` globally also makes them legal on HTML tags — back to section one. When granularity is insufficient, the only real fix is **two passes**: sanitize the HTML part and the SVG part with separate rule sets.

</details>

## 四、解析版本 ≠ 渲染版本

这条是整期里最结构性的一条：

> "and then rendered in a browser that thinks it's HTML five, you can actually introduce vulnerabilities that way" —— @00:31:06

完整场景是：服务端把内容当作 **HTML4** 解析并清洗，浏览器把它当作 **HTML5** 解析并渲染。两个规范对错误输入的恢复规则不同，于是同一段字节在两边生成**不同的树**。你清洗的是你看到的那棵树，浏览器执行的是它看到的那棵树，中间那块差异就是注入点。

这不是「某条正则写漏了」，所以补规则补不上；方向只有一个：**让服务端和浏览器用同一套解析规则**。

Rails 侧这件事是靠 `sanitizer_vendor` 表达的。核对 v8.1.3：

```ruby
# railties/lib/rails/application/configuration.rb:315 (inside the load_defaults "7.1" block)
if respond_to?(:action_view)
  require "action_view/helpers"
  action_view.sanitizer_vendor = Rails::HTML::Sanitizer.best_supported_vendor
end
```

而 `ActionView::Helpers::SanitizeHelper` 的原始默认值是 HTML4：

```ruby
# actionview-8.1.3: lib/action_view/helpers/sanitize_helper.rb:12
mattr_accessor :sanitizer_vendor, default: Rails::HTML4::Sanitizer
```

同一份文件里的注释写清了历史与切换方式（`actionview/lib/action_view/helpers/sanitize_helper.rb:102-116`）：从 Rails 7.1 起默认用 HTML5 解析器（如果可用），想退回旧行为就显式设 `Rails::HTML4::Sanitizer`，想主动选 HTML5 就设 `Rails::HTML5::Sanitizer`；另外 `Rails::HTML5::Sanitizer` 不支持 JRuby，所以 JRuby 上会回落到 HTML4。

这意味着两件可操作的事：

1. **检查你的应用实际用的是哪个 vendor**。如果是从老版本升上来、`config/application.rb` 里手工钉过 `sanitizer_vendor`，那你可能一直在用 HTML4 解析而自己不知道。
2. **测试侧还有一个独立的开关**。v8.1.3 里 `@dom_testing_default_html_version` 的原始默认值是 `:html4`（`railties/lib/rails/application/configuration.rb:86`），但 `load_defaults "7.1"` 会把它改成「有 `Nokogiri::HTML5` 就用 `:html5`」：

```ruby
# railties/lib/rails/application/configuration.rb:274 (inside the load_defaults "7.1" block)
self.dom_testing_default_html_version = defined?(Nokogiri::HTML5) ? :html5 : :html4
```

所以「清洗用的解析器版本」和「测试断言用的解析器版本」是两个旋钮。做安全回归测试时，两个都必须和浏览器一致，否则你的断言本身就在验证错误的树。

<details markdown="1">
<summary>English</summary>

This is the most structural point of the episode:

> "and then rendered in a browser that thinks it's HTML five, you can actually introduce vulnerabilities that way" —— @00:31:06

The full scenario: the server parses and sanitizes content as **HTML4**, the browser parses and renders it as **HTML5**. The two specs have different error-recovery rules, so the same bytes produce **different trees** on each side. You sanitize the tree you see; the browser executes the tree it sees; the gap is the injection point.

This is not "some regex was incomplete", so patching rules cannot fix it. There is one direction: **make the server and the browser use the same parsing rules**.

In Rails that is expressed by `sanitizer_vendor`. Checking v8.1.3:

```ruby
# railties/lib/rails/application/configuration.rb:315 (inside the load_defaults "7.1" block)
if respond_to?(:action_view)
  require "action_view/helpers"
  action_view.sanitizer_vendor = Rails::HTML::Sanitizer.best_supported_vendor
end
```

While the raw default on `ActionView::Helpers::SanitizeHelper` is HTML4:

```ruby
# actionview-8.1.3: lib/action_view/helpers/sanitize_helper.rb:12
mattr_accessor :sanitizer_vendor, default: Rails::HTML4::Sanitizer
```

Comments in the same file spell out the history and the switch (`actionview/lib/action_view/helpers/sanitize_helper.rb:102-116`): since Rails 7.1 the default is the HTML5 parser when available; set `Rails::HTML4::Sanitizer` to revert to the old behavior, or `Rails::HTML5::Sanitizer` to opt in explicitly. `Rails::HTML5::Sanitizer` is unsupported on JRuby, which falls back to HTML4.

Two actionable consequences:

1. **Check which vendor your app actually uses.** If the app was upgraded and someone pinned `sanitizer_vendor` in `config/application.rb`, it may still be parsing as HTML4 without anyone noticing.
2. **Tests have a separate switch.** In v8.1.3 the raw default of `@dom_testing_default_html_version` is `:html4` (`railties/lib/rails/application/configuration.rb:86`), but `load_defaults "7.1"` changes it to "use `:html5` when `Nokogiri::HTML5` exists":

```ruby
# railties/lib/rails/application/configuration.rb:274 (inside the load_defaults "7.1" block)
self.dom_testing_default_html_version = defined?(Nokogiri::HTML5) ? :html5 : :html4
```

So "the parser version used for sanitizing" and "the parser version used for test assertions" are two knobs. For security regression tests, both must match the browser, otherwise your assertions are validating the wrong tree.

</details>

## 五、sqlite3 gem：14 年 deprecation 与 20–30 秒编译

后半段转到 Nokogiri 之外的维护问题，但讲的是同一个主题：**一个 gem 的正确性要靠多少维护劳动**。

第一个数字是 deprecation 的寿命：

- 旧调用约定的 deprecation 警告挂了 **14 年**，直到 `sqlite3` 2.0 才删（@00:31:58，口播）。

这个数字对维护者的含义是：一旦你让用户依赖某个警告而不报错，这条路径就变成了事实上的 API。删它要跨越十年级别的兼容成本。

第二个数字是编译时间：

- 单文件 amalgamation 的编译要 **20–30 秒**，发生在 `gem install` 时（@00:32:50，口播）。

20–30 秒听起来不致命，但它是**每次**安装：CI 每次清缓存重建、每个新同事的第一次 `bundle install`、每个 Docker 构建层。所以有了预编译 gem：

```bash
# Check whether you installed the source or precompiled build
gem list sqlite3
gem contents sqlite3 | head

# Pin the platform so CI does not fall back to source compilation
bundle lock --add-platform x86_64-linux
```

第三个细节是并发策略：

- `sqlite3`、`amalgalite`、`extralite` 三个 gem 对「长事务里怎么释放 GVL」各有策略（@00:34:59）。

这其实是一个特别好的对照样本。C 扩展在 Ruby 里的并发代价集中在一个决定上：**能不能在阻塞的 C 调用期间释放 GVL**。释放了，其它线程能做 Ruby 层面的工作；没释放，整个 VM 等着。而三种 gem 选择了不同的粒度，说明这件事没有唯一答案——取决于你是「一次查询」还是「一个事务」，以及是否需要给 Ruby 回调留出执行窗口。

| 维度 | 具体数字 / 事实 | 影响面 |
| --- | --- | --- |
| deprecation 寿命 | 14 年（口播 @00:31:58） | 维护者要跨十年做兼容 |
| amalgamation 编译 | 20–30 秒（口播 @00:32:50） | 每次 `gem install` / CI 冷构建 |
| GVL 释放策略 | 三个 gem 三种做法（@00:34:59） | 多线程吞吐，尤其在长事务下 |

<details markdown="1">
<summary>English</summary>

The second half leaves Nokogiri for maintenance questions, but the theme is the same: **how much maintenance labor a gem's correctness costs**.

First number, the lifespan of a deprecation:

- The deprecation warning for the old call convention stayed for **14 years**, removed only in `sqlite3` 2.0 (@00:31:58, spoken).

What that means for maintainers: once users depend on a warning that does not fail, that path becomes a de facto API, and removing it costs a decade of compatibility work.

Second number, build time:

- Compiling the single-file amalgamation takes **20–30 seconds**, during `gem install` (@00:32:50, spoken).

20–30 seconds sounds survivable, but it is paid **every time**: every CI run with a cold cache, every new colleague's first `bundle install`, every Docker build layer. Hence precompiled gems:

```bash
# Check whether you installed the source or precompiled build
gem list sqlite3
gem contents sqlite3 | head

# Pin the platform so CI does not fall back to source compilation
bundle lock --add-platform x86_64-linux
```

Third detail, concurrency strategy:

- `sqlite3`, `amalgalite` and `extralite` each have their own approach to releasing the GVL around long transactions (@00:34:59).

This is an excellent comparison sample. The concurrency cost of a C extension in Ruby comes down to one decision: **can the GVL be released during a blocking C call?** If yes, other threads can run Ruby code; if no, the whole VM waits. Three gems choosing different granularity shows there is no single answer — it depends on whether the unit is a query or a transaction, and whether Ruby callbacks need a window to run.

| Dimension | Concrete number / fact | Where it hurts |
| --- | --- | --- |
| Deprecation lifespan | 14 years (spoken @00:31:58) | Maintainers do a decade of compatibility work |
| Amalgamation compile | 20–30 seconds (spoken @00:32:50) | Every `gem install` / cold CI build |
| GVL release strategy | Three different approaches in three gems (@00:34:59) | Multithreaded throughput, especially in long transactions |

</details>

## 要做什么

| 场景 | 动作 |
| --- | --- |
| 用户内容里允许 `a` + `href` | 不要同时允许 `link`；需要 `<link>` 时用两次清洗或改用 `sanitize` gem 的 per-tag 规则 |
| 完全不需要 SVG | 白名单里不要出现 `svg`，这是最便宜的一档防线 |
| 需要 SVG | 单独一轮清洗 + 独立白名单；不要在 HTML 那一轮全局放行 `d` / `fill` / `viewBox` |
| 从 Rails 6/7.0 升上来的应用 | 检查 `config/application.rb` 有没有钉 `sanitizer_vendor`，确认实际用的是 HTML5 vendor |
| 写 XSS 回归测试 | 同时核对 `sanitizer_vendor` 与 `dom_testing_default_html_version`，让断言和浏览器同一套规则 |
| CI 里 `bundle install` 变慢 | `bundle lock --add-platform x86_64-linux`，用 sqlite3 预编译 gem，别在冷构建里编译 amalgamation |
| 计划删掉某个 deprecation | 假设它是 API：先给迁移路径和时长（参考那 14 年的反例） |

<details markdown="1">
<summary>English</summary>

| Case | Action |
| --- | --- |
| User content allows `a` + `href` | Do not also allow `link`; if you need `<link>`, use two passes or the `sanitize` gem's per-tag rules |
| You do not need SVG at all | Keep `svg` out of the allowlist — the cheapest defense there is |
| You do need SVG | Run a separate pass with its own allowlist; never globally allow `d` / `fill` / `viewBox` in the HTML pass |
| An app upgraded from Rails 6 / 7.0 | Check `config/application.rb` for a pinned `sanitizer_vendor` and confirm which vendor is live |
| Writing XSS regression tests | Verify both `sanitizer_vendor` and `dom_testing_default_html_version` so assertions use the browser's rules |
| `bundle install` got slow in CI | `bundle lock --add-platform x86_64-linux` and use sqlite3 precompiled gems instead of compiling the amalgamation |
| Planning to remove a deprecation | Assume it is an API: ship a migration path and a duration (see the 14-year counterexample) |

</details>

## 参考

- [Remote Ruby #275 — Mike Dalessio on HTML parsing](https://www.remoteruby.com/2260490/episodes/15617996)
- [Rails Security Guide](https://guides.rubyonrails.org/security.html)（XSS 与 sanitize 的官方说明）
- [rails/rails-html-sanitizer](https://github.com/rails/rails-html-sanitizer)；本文核对的是 [v1.7.0 的 `lib/rails/html/sanitizer.rb`](https://github.com/rails/rails-html-sanitizer/blob/v1.7.0/lib/rails/html/sanitizer.rb#L148-L184)
- [flavorjones/loofah](https://github.com/flavorjones/loofah)
- [sparklemotion/nokogiri](https://github.com/sparklemotion/nokogiri)
- [sparklemotion/sqlite3-ruby](https://github.com/sparklemotion/sqlite3-ruby)
- 站内：[Remote Ruby 技术摘录](/posts/remote-ruby-technical-notes/)

<details markdown="1">
<summary>English</summary>

- [Remote Ruby #275 — Mike Dalessio on HTML parsing](https://www.remoteruby.com/2260490/episodes/15617996)
- [Rails Security Guide](https://guides.rubyonrails.org/security.html) (official notes on XSS and sanitize)
- [rails/rails-html-sanitizer](https://github.com/rails/rails-html-sanitizer); this post checked [v1.7.0 `lib/rails/html/sanitizer.rb`](https://github.com/rails/rails-html-sanitizer/blob/v1.7.0/lib/rails/html/sanitizer.rb#L148-L184)
- [flavorjones/loofah](https://github.com/flavorjones/loofah)
- [sparklemotion/nokogiri](https://github.com/sparklemotion/nokogiri)
- [sparklemotion/sqlite3-ruby](https://github.com/sparklemotion/sqlite3-ruby)
- On this site: [Remote Ruby technical notes](/posts/remote-ruby-technical-notes/)

</details>

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（Rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actionview/lib/action_view/helpers/sanitize_helper.rb` | L102-L116 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/helpers/sanitize_helper.rb#L102-L116) |
| `railties/lib/rails/application/configuration.rb` | L86 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application/configuration.rb#L86) |

<!-- source-index:end -->
