# 双语文章模板（Ruby Central 精读 / AI 与深度学习）

两个栏目共用同一套骨架：`/learning/rubycentral/` 读公告与会议录像，`/learning/ai/` 读公开课录像。
复制本文件的正文部分到 `_posts/YYYY-MM-DD-<slug>.md`，替换尖括号里的内容。

三条硬约定：

1. **中文是正文，英文是每节末尾的折叠块**。中文读者阅读不断流，英文读者也能直接用。
2. **每个结论都要能回查**：公告类给 URL + 日期，录像类给 `[分:秒]` 时间戳。
3. **素材里没有的不写**。讲座字幕识别错的地方标"字幕此处不清晰"，不要替讲者补细节。

## Front matter

```yaml
---
title: "<中文标题：说清机制或版本，不要标题党>"
date: 2026-12-06 21:00:00 +0800
categories: [<栏目>, <子主题>]   # 栏目：rubycentral | ai；子主题见 _data/columns.yml
tags: [<栏目>, <3-6 个技术标签>]
description: >-
  <两到三行。第一行说“这篇讲什么机制”，第二行说“读者能拿到什么”，
  第三行可以点出最扎人的那个细节（数字、默认值、版本号）。>
---
```

`categories` 的第一段必须是栏目 slug（`rubycentral` 或 `ai-foundations`），否则不会进对应栏目。
栏目首页的分章表就是按 `site.categories.<slug>` 渲染的。

## 正文骨架

````markdown
> 本栏目第 <N> 篇 · 素材：[<原文标题>](<url>)，<日期>。
> 专栏导航：[Ruby Central 精读](/learning/rubycentral/)。

<一两段引言：这份材料的价值在哪，为什么值得精读，读者读完能改什么。>

## TL;DR

- <结论 1：带版本号/默认值/命令>
- <结论 2>
- <结论 3>

<details markdown="1">
<summary>English</summary>

- <conclusion 1, with version and default value>
- <conclusion 2>

</details>

## 一、<机制名>

<中文正文。能上代码就上代码，能上命令就上命令；讲清 before/after。>

```ruby
# 真实可跑的片段，不要伪代码
```

<details markdown="1">
<summary>English</summary>

<English version of this section. Keep code blocks identical.>

</details>

## 二、<机制名>

同上一节。

## 要做什么

| 场景 | 动作 |
| --- | --- |
| <你的环境> | <具体命令或配置> |

<details markdown="1">
<summary>English</summary>

| Case | Action |
| --- | --- |
| <your setup> | <the exact command> |

</details>

## 参考

- [<原文标题>](<url>)，<日期>
- <一手材料：ruby-lang.org 公告 / GitHub Security Advisory / 源码 permalink>
````

## 栏目序号

开篇 blockquote 写 `> 本栏目第 N 篇 · 素材：[<标题>](<url>)，<日期>。`，N 取该栏目
`site.categories.<栏目>` 的篇数 + 1（同一天成批发布时按 `date` 顺序排）。

## 排版约定

- `<details markdown="1">` 是必须的：没有 `markdown="1"`，kramdown 不会解析折叠块里的 Markdown。
- 折叠块内的代码块与表格用**和中文版完全一致**的代码，不要翻译代码里的注释变量名。
- 引用源码时按 `/AGENTS.md` 的约定：正文写 `path:line` 纯文本，文末「源码索引」表钉住 tag/commit。
  只引用公告和录像的，不需要源码索引，但要给 URL + 日期。
- 引用演讲内容时给出时间戳（`[12:34]`），方便读者回看录像。
- 不写"社区怎么看"、"这说明了什么"这类评论段落；只写机制、影响、动作。

## 完成后

1. 对应登记表里把条目改成 `status: done` 并填 `post: /posts/<slug>/`
   （Ruby Central → `_data/rubycentral.yml`，AI → `_data/ai.yml`（`categories: [ai-foundations, …]`））。
2. `bundle exec jekyll b` 通过；`/learning/<栏目>/` 的分章表出现这篇。
3. `bash tools/test.sh` 通过（html-proofer，外链已禁用）。