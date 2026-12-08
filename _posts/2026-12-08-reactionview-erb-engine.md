---
title: "ReActionView：一个 ActionView 兼容的 ERB 引擎，把模板错误变成结构化诊断"
date: 2026-12-08 18:00:00 +0800
categories: [rails-talks, hotwire]
tags: [rails-talks, railsworld, herb, erb, actionview, reactionview, rails-8-2]
description: >-
  Marco Roth 介绍 ReActionView：建立在 Herb 之上、与 .html.erb 完全兼容的 ERB 引擎，带来 HTML
  校验、更具体的错误、响应式更新与内建工具。这场是 Herb 进入 Rails 8.2 的前传；本文讲清
  "HTML 感知的 ERB 解析"为什么能做到标准 ERB 做不到的事。
---

> 本栏目第 5 篇 · 素材：[Introducing ReActionView: An ActionView-Compatible ERB Engine](https://www.youtube.com/watch?v=su8CJeVRYps)，Rails World 2025，Marco Roth，28:42。
> 专栏导航：[Rails World 精读](/learning/rails-talks/)。

ERB 的问题不是"渲染慢"，而是**它对 HTML 一无所知**：模板只是一段字符串拼接，标签没闭合、
属性写错、`<div>` 与 `</span>` 交叉，ERB 都照渲染不误，直到浏览器把它们"修好"成一个你没写过的 DOM。
Herb 的思路是给 ERB 加一个 HTML 感知的解析器；ReActionView 则是把这个解析器变成**能直接替换
ActionView 的 ERB 引擎**。

> 这场是 2026 年 Herb 进入 Rails 8.2 的前传。源码级实现（对着 Herb v0.11.3）已经写在
> [那篇精读](/posts/herb-rails-8-2-erb-compiler/)里，本文只讲它解决的问题与边界。

## TL;DR

- 标准 ERB 是**文本替换**，不认识 HTML，所以标签不闭合、嵌套错误只会在浏览器里以"被修正后的 DOM"出现。
- **Herb** 是 HTML 感知的 ERB 解析生态：解析、格式化、诊断；Stimulus LSP 等工具已经在用它。
- **ReActionView** 是建立在 Herb 上的 **ActionView 兼容 ERB 引擎**：`.html.erb` 不用改，换来 HTML 校验、更具体的错误（位置/原因）、响应式更新与内建工具。
- 兼容性是它的设计前提：它要能替换现有引擎，而不是要求你换模板语法。
- 这条路线的价值在**工具链**：模板从"运行时才炸的字符串"变成"可以被静态检查的语法树"。

<details markdown="1">
<summary>English</summary>

- Standard ERB is text substitution that knows nothing about HTML, so unclosed tags and crossed nesting only surface as a browser-corrected DOM.
- **Herb** is an HTML-aware ERB ecosystem: parsing, formatting, diagnostics; tools such as Stimulus LSP already consume it.
- **ReActionView** is an ActionView-compatible ERB engine built on Herb: keep `.html.erb`, gain HTML validation, precise errors (location and cause), reactive updates and built-in tooling.
- Compatibility is the design premise: it replaces the engine rather than changing your template language.
- The real value is the toolchain: templates stop being strings that explode at runtime and become a syntax tree you can check statically.

</details>

## 一、标准 ERB 缺的是什么

```erb
<div class="card">
  <%= render "title" %>
</span>          <%# 标签闭合错位：ERB 不报错，浏览器"修好"后结构和你写的不同 %>
```

| ERB 看到的东西 | HTML 语义 |
| --- | --- |
| 一段带 `<% %>` 的字符串 | 一棵有开闭配对的树 |
| `<%= %>` 的结果拼进去 | 结果必须落在合法的位置（属性里？文本里？） |
| 语法错误 → Ruby 异常 | 结构错误 → 浏览器静默修正 |

所以模板 bug 的反馈非常晚：要么上线后 UI 错位，要么等到某个 view spec 恰好断言到那个节点。

<details markdown="1">
<summary>English</summary>

Standard ERB sees a string with embedded Ruby; HTML sees a tree with open/close pairing and positional
rules (output inside an attribute vs inside text). Structural mistakes are silently corrected by the
browser, so feedback arrives late — after deploy or when a view spec happens to assert that node.

</details>

## 二、ReActionView 拿 HTML 感知换来什么

| 能力 | 机制 | 你能得到什么 |
| --- | --- | --- |
| **HTML 校验** | 解析时按 HTML 规则检查标签/属性 | 模板里就能发现未闭合、非法嵌套 |
| **更具体的错误** | 诊断带文件与位置（行列） | 报错指向模板那一行，而不是渲染栈里的某处 |
| **响应式更新** | 引擎与工具链联动 | 编辑器里改模板、错误即时更新（而不是等下一次渲染） |
| **内建工具** | 与 Herb 的 formatter / LSP 生态共用解析器 | 格式化、诊断、Stimulus LSP 可以跑同一套结果 |
| **兼容 ActionView** | 保持 `.html.erb` 与 ERB 语义 | 迁移不需要改模板语法 |

最后一行是重点：**这类基础设施能落地的前提是"零迁移成本"**。任何要求改模板写法的方案，在成熟
代码库里都很难推进。

<details markdown="1">
<summary>English</summary>

Validation, precise diagnostics with file/line/column, reactive updates in the editor, shared tooling with
Herb's formatter and LSP, and ActionView compatibility — the last one is why it can actually be adopted:
no template rewrite.

</details>

## 三、要做什么

| 场景 | 动作 |
| --- | --- |
| 想先体验诊断能力 | 用 Herb 的 formatter/diagnostic 跑现有 `app/views`，看能报出多少真问题 |
| 想引入 ReActionView | 先在测试环境替换 ERB 引擎，跑一遍 view specs 与系统测试 |
| 编辑器里想要即时反馈 | 配 Herb 相关 LSP（Stimulus LSP 已使用 Herb 的解析） |
| 打算等 Rails 8.2 | 先把模板里的 HTML 结构问题清干净——升级后这些会从"警告"变成"错误" |
| 担心性能 | 先量渲染耗时基线；HTML 感知解析的收益在工具链，不在渲染速度 |

## 参考

- 演讲：<https://www.youtube.com/watch?v=su8CJeVRYps>
- 源码级精读：[/posts/herb-rails-8-2-erb-compiler/](/posts/herb-rails-8-2-erb-compiler/)（对照 Herb v0.11.3）
- 本站：[从 Ruby 到 Rails 的五层桥](/posts/ruby-to-rails-gap/)（view 层在整条链路里的位置）
