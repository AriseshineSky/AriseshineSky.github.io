# Rails World 精读 · 文章模板

本栏目（`categories: [rails-talks, <子主题>]`）只有两种文章：**年度合辑**与**单篇精读**。
两种都用下面这套骨架：中文是正文，英文是每节末尾的折叠块。

素材登记在 `_data/rails_talks.yml`，每个视频一条；专栏首页
[`/learning/rails-talks/`](/learning/rails-talks/) 的表格从该文件渲染。写完一篇要回填两处：

```yaml
# _data/rails_talks.yml 里对应那条 talk
status: post
post: /posts/<slug>/
takeaway: "一句话中文结论"
```

## 一、年度合辑（每年一篇）

文件名：`_posts/YYYY-MM-DD-rails-world-<year>-roundup.md`，标题形如
`Rails World 2026：27 场 talk 的技术地图`。

### Front matter

```yaml
---
title: "Rails World 2026：<N> 场 talk 的技术地图"
date: 2026-12-07 20:00:00 +0800
categories: [rails-talks, rails-core]
tags: [rails-talks, railsworld, <3-6 个技术标签>]
description: >-
  <两到三行：这一届 talk 的主轴是什么、读者能拿走什么、最扎人的那个数字或默认值。>
---
```

`categories` 第一段必须是 `rails-talks`；第二段取这场会议的主轴子主题
（`rails-core` / `hotwire` / `runtime` / `deployment` / `data` / `quality` / `ai` / `ecosystem`）。

### 正文骨架

````markdown
> 本栏目第 <N> 篇 · 素材：[Rails World <year> 播放列表](<playlist url>)，共 <N> 场 talk（<起止日期>，<城市>）。
> 专栏导航：[Rails World 精读](/learning/rails-talks/)。

<两三段：这一届在回答什么问题？把它放进 Rails 的时间线（上一届留下了什么、
这届的默认值变了什么），再说清本文的取舍标准。>

## TL;DR

- <结论 1：带默认值/版本/命令>
- <结论 2>
- <结论 3>

<details markdown="1">
<summary>English</summary>

- <conclusion 1>
- <conclusion 2>

</details>

## 一、<主题一：按问题归并，不按播放列表顺序>

<讲清这一组三四场 talk 在解决同一个问题的哪几面；点名讲者与场次，链接到 YouTube。>

- **<Talk 标题>**（<讲者>，<时长>）—— <两句话：他做了什么、结论是什么>。

<details markdown="1">
<summary>English</summary>

<English version of this section, same structure, same facts.>

</details>

## 二、<主题二>

同上一节。

## 全部 <N> 场，按主题归组

| 主题 | 场次 | 讲者 | 一句话结论 |
| --- | --- | --- | --- |
| <主题> | [<标题>](https://www.youtube.com/watch?v=<id>) | <讲者> | <一句话> |

<details markdown="1">
<summary>English</summary>

| Theme | Talk | Speaker | One-line conclusion |
| --- | --- | --- | --- |

</details>

## 值得单独读的几场

1. [<标题>](<post url>) —— 精读（本栏目单篇）
2. **<标题>**（<讲者>）—— 一句话说明为什么值得 40 分钟。

## 参考

- [Rails World <year> 播放列表](<playlist url>)
- 每条 talk 的字幕归档：仓库 `talks/<year>/<video-id>.md`
````

## 二、单篇精读（技术密度最高的几场）

文件名：`_posts/YYYY-MM-DD-<talk-slug>.md`。精读的要求比合辑高一层：
**必须能落到代码/命令**，讲清 talk 里那个机制在框架里是怎么实现的。

### Front matter

```yaml
---
title: "<机制名>：<这场 talk 的结论>"
date: 2026-12-07 21:00:00 +0800
categories: [rails-talks, <子主题>]
tags: [rails-talks, railsworld, <技术标签>]
description: >-
  <两三行：这场 talk 讲了什么机制、读者能改什么、最具体的一个数字。>
---
```

### 正文骨架

````markdown
> 本栏目第 <N> 篇 · 素材：[<talk 标题>](https://www.youtube.com/watch?v=<id>)，Rails World <year>，<讲者>，<时长>。
> 专栏导航：[Rails World 精读](/learning/rails-talks/)。

<两三段引言：问题是什么、为什么默认做法会出问题、这篇文章要回答什么。>

## TL;DR

- <结论 1：可执行的>
- <结论 2>

<details markdown="1">
<summary>English</summary>

- <conclusion 1>

</details>

## 一、<机制/问题>

<正文。代码要真实可跑，来自 talk 里的示例或对应 gem 的真实 API；不要伪代码。>

```ruby
# 真实片段
```

<details markdown="1">
<summary>English</summary>

<English version.>

</details>

## 二、<机制的第二层>

## 要做什么

| 场景 | 动作 |
| --- | --- |
| <你的环境> | <具体命令或配置> |

<details markdown="1">
<summary>English</summary>

| Case | Action |
| --- | --- |

</details>

## 参考

- [<talk 标题>](https://www.youtube.com/watch?v=<id>)，Rails World <year>
- 字幕归档：`talks/<year>/<video-id>.md`
````

## 写作约定

1. **中文正文、英文折叠**：每节正文之后跟一个 `<details markdown="1">`，别把英文混进中文段落。
2. **点名字幕证据**：talk 里的原话可以在正文里直接引，但要标时间戳（`12:40`），读者能回看核对。
3. **不要把"官方描述"当结论**：`_data/rails_talks.yml` 里的 `abstract` 是 YouTube 描述，
   只用于定位；结论必须来自字幕或代码。
4. **不写没有落点的 talk**：看完没有可执行结论的场次，在合辑的表格里保留一行即可，不展开。
5. 提交前跑 `bash tools/test.sh`，并回填 `_data/rails_talks.yml` 的 `status` / `post` / `takeaway`。