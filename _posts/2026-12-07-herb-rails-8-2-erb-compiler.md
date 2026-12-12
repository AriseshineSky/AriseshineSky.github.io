---
title: "Herb 0.11.3：ERB 模板终于有了 HTML 结构，以及它换来的东西"
date: 2026-12-07 12:00:00 +0800
categories: [rails-talks, rails-core]
tags: [rails-talks, railsworld, herb, erb, action-view, parsing]
description: >-
  Herb 的解析器同时理解 HTML 结构与 ERB 代码，于是 linter、formatter、language server 才成立；
  它的编译器按 HTML 上下文选转义函数（属性用 attr、script 用 js、style 用 css），接口与 Erubi 兼容。
  对着 v0.11.3 的源码拆解析、AST、编译三层，以及 Ruby 与 @herb-tools/* 的分工。
---

> 本栏目第 4 篇 · 素材：[Herb in Rails 8.2: Your ERB views, now HTML-aware](https://www.youtube.com/watch?v=REtfdqtW3PY)，Rails World 2026，Marco Roth，30:24。
> 专栏导航：[Rails World 精读](/learning/rails-talks/)。
> 源码：`marcoroth/herb` 标签 `v0.11.3`，commit `534180083b`。

ERB 是 Ruby 生态里最奇怪的一层：它既不是模板语言，也不是字符串拼接——它是"把 Ruby 代码塞进 HTML 文本里"的约定，实现上就是一次 `gsub` 加 `eval`。这带来一个后果：**视图层没有结构信息**。你的编辑器不知道 `<div>` 有没有闭合、不知道 `<% %>` 里的代码和它外面的属性是什么关系、也没法在 `render` 写错 partial 名字时提前报错。

Herb 要做的事就是把这份结构补回来：解析时同时理解 HTML 与 ERB，然后在这份 AST 上建 linter、formatter、language server，以及一个能替换 Erubi 的编译器。Marco Roth 在 Rails World 2026 宣布它在 Rails 8.2 里进入 Action View。这篇对着 `v0.11.3` 的源码看它到底怎么做到的——以及那份"HTML 感知"具体买到了什么。

## TL;DR

- **解析是一等公民**：`Herb.parse(source, **options)` 返回带位置信息的 AST，选项里有 `track_locations`、`analyze`、`strict`、`action_view_helpers`、`prism_nodes`（`lib/herb.rb:71`、`lib/herb.rb:116`）。
- **编译器按 HTML 上下文选转义函数**：`<div data-x="<%= v %>">` 用 `attr`、`<script>` 里的用 `js`、`<style>` 里的用 `css`、正文用 `h`（`lib/herb/engine.rb:250-275`、`:162-197`）。Erubi 只有一个 `h`，这是"懂 HTML"最实在的兑现。
- **接口与 Erubi 兼容**：`Herb::Engine.new(input, bufvar:, escape:, escapefunc:, preamble:, postamble:)`（`lib/herb/engine.rb:74-110`），所以能作为视图引擎替换现有实现。
- **分工要看清**：解析/编译在 Ruby + C 里，`lint` / `format` / `lsp` / `highlight` / `print` 都委派给 `@herb-tools/*` 的 Node 包（`lib/herb/cli.rb:117-125`）。想只在 CI 里跑 linter，得装 node 那一套。

<details markdown="1">
<summary>English · TL;DR</summary>

- **Parsing is first-class**: `Herb.parse(source, **options)` yields an AST with positions; options include `track_locations`, `analyze`, `strict`, `action_view_helpers`, `prism_nodes` (`lib/herb.rb:71`, `:116`).
- **The compiler picks an escape function per HTML context**: `attr` inside attribute values, `js` in `<script>`, `css` in `<style>`, `h` in content (`lib/herb/engine.rb:250-275`, `:162-197`). Erubi has one `h`; this is what "HTML-aware" actually buys.
- **The interface is Erubi-compatible**: `Herb::Engine.new(input, bufvar:, escape:, escapefunc:, preamble:, postamble:)` (`:74-110`), so it can drop in as a view engine.
- **Know the split**: parsing/compiling is Ruby + C; `lint`, `format`, `lsp`, `highlight`, `print` delegate to `@herb-tools/*` Node packages (`lib/herb/cli.rb:117-125`). A linter-only CI needs the Node toolchain.

</details>

## 一、解析：一个 `parse`，一棵带位置的树

入口只有一个方法：

```ruby
# lib/herb.rb:71
def self.parse(...)
```

它后面是 ParserOptions 的一堆开关，`parse_file` 的签名把选项全列了出来（`lib/herb.rb:116`）：位置追踪、空白追踪、`analyze`（语义分析）、`strict`、`action_view_helpers`（把 `link_to` 这类 helper 纳入解析）、`prism_nodes`（把 ERB 里的 Ruby 代码也解析成 Prism 节点）。这些开关说明一件事：AST 不只是 HTML 元素，还包含 ERB 标签的**分类**和标签内部 Ruby 代码的结构。

Ruby 侧的节点类型是可见的：`ERBContentNode`（`<%= %>` 这类输出）、`ERBRenderNode`（`render` 调用）、`HerbDirectiveNode`（Herb 自己的指令），HTML 元素节点由 C 扩展提供（`lib/herb/ast/erb_content_node.rb:6`、`lib/herb/ast/erb_render_node.rb:9`、`lib/herb/ast/herb_directive_node.rb:6`）。所有节点走同一个 `Visitor` 协议，这也是后面 linter、formatter、编译器能复用的原因。

<details markdown="1">
<summary>English · Section 1</summary>

`Herb.parse` is the single entry point (`lib/herb.rb:71`), and `parse_file`'s signature reveals the option surface (`:116`): location/whitespace tracking, `analyze`, `strict`, `action_view_helpers` (helper calls like `link_to` participate in parsing) and `prism_nodes` (ERB's Ruby is parsed into Prism nodes). So the AST carries more than HTML elements: ERB tags are classified, and the Ruby inside them has structure. Ruby-side node classes are `ERBContentNode`, `ERBRenderNode`, `HerbDirectiveNode`; HTML nodes come from the C extension. Everything speaks one `Visitor` protocol, which is why the linter, formatter and compiler can share it.

</details>

## 二、编译：上下文决定用哪个转义函数

这是全篇最值得记住的一段。Erubi 生成代码时，`<%= %>` 一律走同一个 escape 函数；Herb 的编译器在生成代码时知道**这段输出落在 HTML 的哪个位置**：

```ruby
# lib/herb/engine.rb:250-275（节选）
def add_context_aware_expression(indicator, code, context)
  escapefunc = context_escape_function(context)

  if escapefunc.nil?
    add_expression(indicator, code)
  else
    with_buffer { @src << " << #{escapefunc}((" << code << trailing_newline(code) << "))" }
  end
end

def context_escape_function(context)
  case context
  when :attribute_value then @attrfunc
  when :script_content then @jsfunc
  when :style_content then @cssfunc
  end
end
```

四个转义函数各管一件事（`lib/herb/engine.rb:162-197`）：

| 上下文 | 函数 | 转义字符 |
| --- | --- | --- |
| HTML 正文 | `Herb::Engine.h` | `& < > " '` |
| 属性值 | `Herb::Engine.attr` | `& < > " '` 加换行、制表、回车 |
| `<script>` | `Herb::Engine.js` | 引号、反引号、`$`、`<`、`>`、控制字符转 `\xNN` |
| `<style>` | `Herb::Engine.css` | 非 `\w-` 字符转 `\XXXXXX` |

这不是"更安全的转义"这种模糊说法：`<script>` 里塞 `</script>` 会中断脚本，属性值里的换行会破坏属性，CSS 里未转义的字符能被解析成新的声明——三者需要三套规则。能做到这一步的前提就是解析器知道"我现在在 `<script>` 里"，而这正是文本替换式 ERB 拿不到的信息。

上下文从哪来？编译器自己维护一个元素栈和上下文栈（初始 `[:html_content]`），并把 `script`、`style` 当作原始文本元素处理（`lib/herb/engine/compiler.rb:6-40`）。

<details markdown="1">
<summary>English · Section 2</summary>

Erubi emits one escape call for every `<%= %>`; Herb's compiler knows where in the HTML the output lands (`lib/herb/engine.rb:250-275`). Four functions, four jobs: `h` for content (`& < > " '`), `attr` for attribute values (also newline, tab, CR), `js` for `<script>` (quotes, backtick, `$`, `<`, `>`, control chars as `\xNN`), `css` for `<style>` (non `\w-` as `\XXXXXX`) — `:162-197`. A `</script>` inside a script block terminates it, a newline breaks an attribute, and unescaped CSS can be parsed as new declarations: three contexts, three rule sets. That is only possible because the parser knows which element it is inside, which text-substitution ERB never knows. The compiler tracks an element stack and a context stack seeded with `[:html_content]`, treating `script`/`style` as raw-text elements (`lib/herb/engine/compiler.rb:6-40`).

</details>

## 三、Engine：能替换 Erubi 的那一层

`Herb::Engine.new(input, properties)` 的参数是照着 Erubi 的习惯设计的（`lib/herb/engine.rb:74-110`）：

```ruby
# lib/herb/engine.rb:82-90（节选）
@bufvar       = properties[:bufvar] || properties[:outvar] || "_buf"
@escape       = properties.fetch(:escape) { properties.fetch(:escape_html, false) }
@escapefunc   = properties.fetch(:escapefunc, @escape ? "__herb.h" : "::Herb::Engine.h")
@attrfunc     = properties.fetch(:attrfunc,   @escape ? "__herb.attr" : "::Herb::Engine.attr")
@jsfunc       = properties.fetch(:jsfunc,     @escape ? "__herb.js" : "::Herb::Engine.js")
@cssfunc      = properties.fetch(:cssfunc,    @escape ? "__herb.css" : "::Herb::Engine.css")
@src          = properties[:src] || +""
```

`bufvar`、`escape`、`preamble`、`postamble`、`freeze` 这些名字对写过 Erubi 处理器的人都是熟的，所以它可以作为视图引擎替换现有实现，而不需要改 Action View 的调用方式。编译过程是先解析、再让访问者走一遍 AST：

```ruby
# lib/herb/engine.rb:113-127（节选）
parse_result = ::Herb.parse(input, **parse_options, track_whitespace: true)
parser_errors = parse_result.errors

if parser_errors.any?
  handle_parser_errors(parser_errors, input, parse_result.value)
else
  @visitors.each do |visitor|
    visitor.inherit_context(@context) if visitor.is_a?(Visitor::ContextAware)
    visitor.bufvar = @bufvar if visitor.respond_to?(:bufvar=)

    parse_result.value.accept(visitor)
  end
end
```

注意 `escape` 的默认值是 `false`（`properties.fetch(:escape) { properties.fetch(:escape_html, false) }`）：引擎本身不替你决定转义策略，`__herb.h` 之类的函数注入由调用方（也就是 Action View 那一侧）负责。换句话说，**"Herb 在 Rails 里怎么转义"这件事不在这份源码里**，得看 Rails 的集成代码。

<details markdown="1">
<summary>English · Section 3</summary>

`Herb::Engine` mirrors Erubi's option names — `bufvar`, `escape`, `escapefunc`, `preamble`, `postamble`, `freeze` (`:74-110`) — so it can replace an existing Erubi-based engine without changing how Action View calls it. Compilation is parse-then-visit (`:113-127`). Note `escape` defaults to `false`: the engine does not decide the escaping policy; injecting `__herb.h` and friends is the caller's job — i.e. the Rails-side integration, which is not in this repository.

</details>

## 四、工具分工：解析在 C，工具体验在 Node

CLI 的子命令列表能说明整套设计的切分（`lib/herb/cli.rb:105-125`）：

```
bundle exec herb parse [file]               Parse and inspect the AST
bundle exec herb compile [file]             Compile template to Ruby
bundle exec herb ruby [file]                Extract Ruby from a file.
bundle exec herb html [file]                Extract HTML from a file.
bundle exec herb diff [old] [new]           Diff two files and show the minimal set of AST differences.
bundle exec herb dev                        Start the dev server and watch for file changes.
bundle exec herb actionview check [path]    Check if render calls resolve to valid partial files.
bundle exec herb actionview graph [path]    Show render dependency graph for a project or file.
bundle exec herb actionview render [file]   Render ERB template using ActionView helpers.
bundle exec herb lint [patterns]            Lint templates (delegates to @herb-tools/linter)
bundle exec herb format [patterns]          Format templates (delegates to @herb-tools/formatter)
bundle exec herb lsp                        Start the language server (delegates to @herb-tools/language-server)
```

三个观察：

1. **Ruby 侧负责"理解"，JS 侧负责"人机交互"**。linter、formatter、language server、语法高亮、AST 打印全部委派给 `@herb-tools/*`（`lib/herb/cli.rb:117-125`），所以 Ruby 项目用这些功能要装 node。这是这届 talk 里最少被提到、但对你 CI 影响最直接的一点。
2. **`herb actionview graph` 是给大型应用准备的工具**：它输出 `render` 的依赖图，还能 `check` partial 是否存在、`context` 显示某个 partial 被渲染在什么上下文里（`lib/herb/cli.rb:110-113`）。这是"视图层的 N+1"第一次能被静态查出来。
3. **`herb dev` 是开发服务器**（`lib/herb/cli.rb:109`），配合 HTML 感知做免刷新更新——这是 talk 里演示的那部分，但它的实现不在 Ruby 侧。

`herb.gemspec` 里没有运行时依赖，只要求 Ruby ≥ 3.2（`herb.gemspec:20`），这也印证了"解析器自带、工具外挂"的结构。

<details markdown="1">
<summary>English · Section 4</summary>

The CLI shows the split: `parse`, `compile`, `ruby`, `html`, `diff`, `dev` and the `actionview` family (check / graph / render / context) live in this gem, while `lint`, `format`, `highlight`, `print` and `lsp` delegate to `@herb-tools/*` (`lib/herb/cli.rb:105-125`). So Ruby-side understanding is in C+Ruby, but human-facing tooling needs Node. `herb actionview graph` is the interesting one for large apps: a static render dependency graph, plus partial-existence checks and render-context inspection (`:110-113`). The gemspec declares no runtime dependencies and requires Ruby ≥ 3.2 (`herb.gemspec:20`), confirming the "built-in parser, external tooling" shape.

</details>

## 五、要做什么

| 场景 | 动作 |
| --- | --- |
| 准备升 Rails 8.2 | 先在分支上跑一遍所有视图的 `herb compile`，把编译错误而不是渲染错误暴露出来 |
| 视图里有自定义转义 / `raw` | 检查 `Herb::Engine.raw` 的 `html_safe` 语义（`lib/herb/engine.rb:166-171`）与你的 helper 是否一致 |
| `<script>` 里拼 JSON | 这正是上下文转义收益最大处：`<%= raw %>` 换成默认输出，让编译器选 `js` |
| CI 想加视图 lint | 需要 node 与 `@herb-tools/linter`；只有 Ruby 环境时退一步，用 `herb actionview check` 查 partial |
| 找视图层的 N+1 | `herb actionview graph` 生成依赖图，先看扇出最大的 partial |
| 想用 dev server | `herb dev` 在 Ruby 侧只是入口，实现依赖上游 Node 包，先把版本对齐 |

<details markdown="1">
<summary>English · What to do</summary>

| Situation | Action |
| --- | --- |
| Upgrading to Rails 8.2 | Run `herb compile` over all views on a branch first — surface compile errors, not render errors |
| Custom escaping or `raw` in views | Check that `Herb::Engine.raw`'s `html_safe` semantics (`lib/herb/engine.rb:166-171`) match your helpers |
| JSON inside `<script>` | The biggest win from context-aware escaping: drop `raw` and let the compiler pick `js` |
| View linting in CI | Needs Node and `@herb-tools/linter`; Ruby-only CI can still use `herb actionview check` |
| Finding view-layer N+1s | `herb actionview graph`, then look at the highest-fan-out partials |
| Dev server | `herb dev` is only an entry point in Ruby; the implementation is upstream Node tooling |

</details>

## 六、这份源码验证不了的部分

- **"Rails 8.2 内置 Herb"** 是 Rails 侧的事实，不在 `marcoroth/herb` 仓库里。本文只确认了这个 gem 提供了可替换 Erubi 的引擎，以及 Action View 相关的分析工具。
- **talk 里演示的免刷新 dev server 效果**、**linter 的具体规则集**，都在 `@herb-tools/*` 里，不在这份 Ruby 源码内。要引用规则名，得去看那个仓库。
- 本文没有给出性能数字：解析器的吞吐与 Erubi 的对比，talk 里有、源码里没有。

<details markdown="1">
<summary>English · What this source cannot confirm</summary>

- "Rails 8.2 ships Herb" is a Rails-side fact, not present in `marcoroth/herb`. This post only confirms the gem ships an Erubi-compatible engine plus Action View analysis tooling.
- The no-refresh dev server behaviour and the linter's rule set live in `@herb-tools/*`, outside this Ruby source.
- No performance numbers: the talk has them, the source does not.

</details>

> 理论侧：Herb 做的是「把模板降低（lowering）成 Ruby 方法」，但它没有中端优化。想用编译器的语言
> 重述这件事（IR、基本块、常量折叠、内联），见 [编译器 · Cornell CS6120](/learning/compilers/)；
> 选课理由见 [四门公开课，补上仓库里缺的四层](/posts/four-courses-roadmap/)。

## 参考

- [Herb in Rails 8.2: Your ERB views, now HTML-aware](https://www.youtube.com/watch?v=REtfdqtW3PY)，Rails World 2026，Marco Roth
- 源码：`marcoroth/herb` `v0.11.3`，commit `534180083b`
- 元数据登记：`_data/rails_talks.yml`；字幕归档路径 `talks/2026/REtfdqtW3PY.md`（`ruby tools/rails_talks.rb fetch --id REtfdqtW3PY` 生成）

<!-- source-index:begin -->

## 源码索引

对照版本：[`marcoroth/herb@534180083bcce491c2f59684478d64c6737a7db2`](https://github.com/marcoroth/herb/tree/534180083bcce491c2f59684478d64c6737a7db2)（herb v0.11.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `lib/herb.rb` | L71 | [查看](https://github.com/marcoroth/herb/blob/534180083bcce491c2f59684478d64c6737a7db2/lib/herb.rb#L71) |
| `lib/herb.rb` | L116 | [查看](https://github.com/marcoroth/herb/blob/534180083bcce491c2f59684478d64c6737a7db2/lib/herb.rb#L116) |
| `lib/herb/engine.rb` | L74-L110 | [查看](https://github.com/marcoroth/herb/blob/534180083bcce491c2f59684478d64c6737a7db2/lib/herb/engine.rb#L74-L110) |
| `lib/herb/engine.rb` | L162-L197 | [查看](https://github.com/marcoroth/herb/blob/534180083bcce491c2f59684478d64c6737a7db2/lib/herb/engine.rb#L162-L197) |
| `lib/herb/engine.rb` | L166-L171 | [查看](https://github.com/marcoroth/herb/blob/534180083bcce491c2f59684478d64c6737a7db2/lib/herb/engine.rb#L166-L171) |
| `lib/herb/engine.rb` | L250-L275 | [查看](https://github.com/marcoroth/herb/blob/534180083bcce491c2f59684478d64c6737a7db2/lib/herb/engine.rb#L250-L275) |
| `lib/herb/cli.rb` | L105-L125 | [查看](https://github.com/marcoroth/herb/blob/534180083bcce491c2f59684478d64c6737a7db2/lib/herb/cli.rb#L105-L125) |
| `lib/herb/cli.rb` | L109 | [查看](https://github.com/marcoroth/herb/blob/534180083bcce491c2f59684478d64c6737a7db2/lib/herb/cli.rb#L109) |
| `lib/herb/cli.rb` | L110-L113 | [查看](https://github.com/marcoroth/herb/blob/534180083bcce491c2f59684478d64c6737a7db2/lib/herb/cli.rb#L110-L113) |
| `lib/herb/cli.rb` | L117-L125 | [查看](https://github.com/marcoroth/herb/blob/534180083bcce491c2f59684478d64c6737a7db2/lib/herb/cli.rb#L117-L125) |
| `lib/herb/ast/erb_content_node.rb` | L6 | [查看](https://github.com/marcoroth/herb/blob/534180083bcce491c2f59684478d64c6737a7db2/lib/herb/ast/erb_content_node.rb#L6) |
| `lib/herb/ast/erb_render_node.rb` | L9 | [查看](https://github.com/marcoroth/herb/blob/534180083bcce491c2f59684478d64c6737a7db2/lib/herb/ast/erb_render_node.rb#L9) |
| `lib/herb/ast/herb_directive_node.rb` | L6 | [查看](https://github.com/marcoroth/herb/blob/534180083bcce491c2f59684478d64c6737a7db2/lib/herb/ast/herb_directive_node.rb#L6) |
| `lib/herb/engine/compiler.rb` | L6-L40 | [查看](https://github.com/marcoroth/herb/blob/534180083bcce491c2f59684478d64c6737a7db2/lib/herb/engine/compiler.rb#L6-L40) |
| `herb.gemspec` | L20 | [查看](https://github.com/marcoroth/herb/blob/534180083bcce491c2f59684478d64c6737a7db2/herb.gemspec#L20) |

<!-- source-index:end -->
