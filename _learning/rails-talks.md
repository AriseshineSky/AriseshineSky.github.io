---
title: Rails World 与 Rails 官方演讲
icon: fas fa-microphone-lines
blurb: 把 youtube.com/@railsofficial 上的全部演讲、播客与教程逐条追踪：四届 Rails World（2023–2026）、Rails in Focus、On Rails Podcast 与 Typecraft 教程。频道里每条视频都登记了元数据，已读的写上结论，已写的给精读链接；中文归纳 + 英文折叠对照，按"对 Rails 开发者意味着什么"取舍。
order: 21
group: rails
---

{% assign data = site.data.rails_talks %}
{% assign talks = data.talks %}
{% assign posts_col = site.categories["rails-talks"] %}
{% assign post_count = 0 %}
{% if posts_col %}{% assign post_count = posts_col | size %}{% endif %}
{% assign with_notes = talks | where_exp: "t", "t.post" %}

<div class="text-muted" markdown="1">
素材清单由 `ruby tools/rails_talks.rb sync` 维护，视频元数据（发布日期、时长、讲者、官方摘要）
抓自 YouTube；字幕归档在本地 `talks/`（不进站点、也不进 git，用 `fetch` 按需生成）。本页所有表格都是数据驱动的，
新增一场 talk 只需要重跑一次 sync。
</div>

## 这个专栏怎么读

Rails 官方频道的 {{ talks | size }} 条视频不是同一种材料，读法也不一样：

1. **Rails World 的正式 talk**（119 场，2023–2026）——技术正文。每年一篇**年度合辑**按主题归并全部talk，讲清这一届在解决什么问题、哪些结论能直接落到代码里；技术密度高的几场另写**单篇精读**。
2. **Rails in Focus**（4 集）——官方短视频，一集讲一个框架机制（Concerns、Error Reporter、Ruby LSP、Delegated Types），当作"官方视角的最小知识单元"。
3. **On Rails Podcast**（23 集）——工程一线访谈：Shopify、GitHub、Doximity、Gusto、Doctolib 的规模化经验。适合对照年度合辑看"同一个问题在大规模下怎么变形"。
4. **Typecraft 教程**（19 集）——入门路径，本栏目只登记不精读，除非某集演示的默认值变了。

<details markdown="1">
<summary>English · How to read this column</summary>

The {{ talks | size }} videos on the official Rails channel are not one kind of material:

1. **Rails World talks** (119 sessions, 2023–2026) — the technical core. One **yearly roundup** per conference folds every talk into themes, explaining what the year was solving and which conclusions land in your code; the densest talks get **standalone deep dives**.
2. **Rails in Focus** (4 episodes) — short official explainers, one framework mechanism each.
3. **On Rails Podcast** (23 episodes) — interviews from teams running Rails at scale (Shopify, GitHub, Doximity, Gusto, Doctolib). Read against the roundups to see how the same problem deforms at scale.
4. **Typecraft tutorials** (19 episodes) — onboarding path; registered here, not summarised unless a default changed.

</details>

## 覆盖情况

- 已登记 **{{ talks | size }}** 条视频：`conference` 四届 {{ talks | where: "playlist", "rails-world-2023" | size }} + {{ talks | where: "playlist", "rails-world-2024" | size }} + {{ talks | where: "playlist", "rails-world-2025" | size }} + {{ talks | where: "playlist", "rails-world-2026" | size }} 场，播客 {{ talks | where: "playlist", "on-rails-podcast" | size }} 集，Rails in Focus {{ talks | where: "playlist", "rails-in-focus" | size }} 集，教程 {{ talks | where: "playlist", "rails-new" | size }} + {{ talks | where: "playlist", "rails-8-unpacked" | size }} 集。
- 已成篇 **{{ with_notes | size }}** 条，本栏目共 **{{ post_count }}** 篇长文。

<details markdown="1">
<summary>English · Coverage</summary>

**{{ talks | size }}** videos registered: 119 conference talks across four Rails World editions, {{ talks | where: "playlist", "on-rails-podcast" | size }} podcast episodes, {{ talks | where: "playlist", "rails-in-focus" | size }} Rails in Focus episodes and {{ talks | where: "playlist", "rails-new" | size }} + {{ talks | where: "playlist", "rails-8-unpacked" | size }} tutorial episodes. **{{ with_notes | size }}** already carry a written note; **{{ post_count }}** long-form posts so far.

</details>

## 分章

{% if posts_col %}
{% assign featured = posts_col | sort: "date" %}
{% for p in featured %}
- **{{ p.date | date: "%Y-%m-%d" }}** · [{{ p.title }}]({{ p.url | relative_url }})
{% endfor %}
{% else %}
*第一批文章正在写；下面已经列出全部已登记的视频。*
{% endif %}

{% assign order = "rails-world-2026,rails-world-2025,rails-world-2024,rails-world-2023,rails-in-focus,on-rails-podcast,rails-new,rails-8-unpacked" | split: "," %}
{% for slug in order %}
{% assign pl = data.playlists | where: "slug", slug | first %}
{% assign list = talks | where: "playlist", slug %}
{% if pl and list.size > 0 %}
### {{ pl.title }} <span class="text-muted">· {{ list.size }} 条</span>

| 标题 | 讲者 | 时长 | 结论 / 笔记 |
| --- | --- | --- | --- |
{% for t in list %}| [{{ t.title | escape }}](https://www.youtube.com/watch?v={{ t.id }}) | {% if t.speakers and t.speakers.size > 0 %}{{ t.speakers | join: " / " | escape }}{% else %}<span class="text-muted">—</span>{% endif %} | {{ t.duration }} | {% if t.post %}[精读]({{ t.post | relative_url }}){% elsif t.takeaway %}{{ t.takeaway | escape }}{% elsif t.kind == "clip" %}<span class="text-muted">片段</span>{% else %}<span class="text-muted">待整理</span>{% endif %} |
{% endfor %}

{% endif %}
{% endfor %}

## 稿件流水线

这个专栏靠一套脚本维持"全量追踪"，人工只写判断：

```bash
ruby tools/rails_talks.rb sync              # 抓频道 → 更新 _data/rails_talks.yml（保留人工字段）
ruby tools/rails_talks.rb describe          # 抓官方元数据（发布日期 / 讲者 / 摘要）到 .cache
ruby tools/rails_talks.rb fetch --year 2026 # 抓字幕 → talks/<year>/<id>.md
ruby tools/rails_talks.rb distill <video-id># 去掉时间戳的纯文本，用于阅读或喂给模型
ruby tools/rails_talks.rb status            # 覆盖度报表
```

抓字幕这一步对 YouTube 的限流很敏感：脚本走 yt-dlp 的 `ios` / `web_embedded`
player client（网页与小客户端会被 "Sign in to confirm you're not a bot" 拦，
timedtext 会 429），并对 429 做退避重试。中断了直接重跑同一条命令，已归档的会跳过。
字幕默认不进 git（`talks/` 在 `.gitignore` 里）：它是可再生的工作副本，不是站点内容。

<details markdown="1">
<summary>English · Pipeline</summary>

The column stays exhaustive because the mechanical parts are scripted; humans only write judgement:

- `sync` crawls the channel (playlists → videos, with continuation paging) into `_data/rails_talks.yml`, preserving hand-edited fields (`topics`, `status`, `post`, `takeaway`, `speakers_locked`).
- `describe` caches exact publish dates, official descriptions and speakers per video in `.cache/` via the Innertube player endpoint — the watch page itself is bot-gated.
- `fetch` archives captions to `talks/<year>/<id>.md` through yt-dlp's `ios` / `web_embedded` clients, with exponential backoff on HTTP 429. Re-running is idempotent.

</details>

## 与其它专栏的关系

- [Ruby 语言与 Rails](/learning/ruby/) —— 语言与框架本身的机制；本栏目只做"官方演讲的提炼"。
- [Active Record 源码研究](/learning/rails-activerecord/) —— talk 里提到的 SQL、聚合、多库问题，细节在那一边。
- [Turbo 学习笔记](/learning/turbo/) —— Hotwire 演讲的源码级对照。
- [CRuby 实现](/learning/cruby/) 与 [Ruby GC](/learning/ruby-gc/) —— Ractor、GC、JIT 类演讲的底层。
- [Ruby Central 精读](/learning/rubycentral/) —— 同一生态的另一侧：RubyGems/Bundler 发布与供应链安全。

## 站外相关 talk（人工维护）

Rails 官方频道之外、但和 Bundler / RubyGems 直接相关的演讲。这部分**不在 sync 的抓取范围**里，
所以单独放在 `_data/external_talks.yml`（不会被 `rails_talks.rb sync` 覆盖）。

{% assign ext = site.data.external_talks | sort: "year" | reverse %}
| 年 | 场合 | 讲者 | 标题 | 主题 | 结论 | 链接 |
| --- | --- | --- | --- | --- | --- | --- |
{% for t in ext %}| {{ t.year }} | {{ t.conference }} | {{ t.speakers | join: ", " }} | {% if t.post %}[{{ t.title }}]({{ t.post | relative_url }}){% else %}{{ t.title }}{% endif %} | {{ t.topic }} | {{ t.takeaway }} | {% if t.video %}[视频]({{ t.video }}) · {% endif %}[slides]({{ t.slides }}) |
{% endfor %}

<details markdown="1">
<summary>English · talks outside the official channel</summary>

Talks about Bundler/RubyGems that are not on the official Rails channel. They live in
`_data/external_talks.yml` because `rails_talks.rb sync` rebuilds `_data/rails_talks.yml` from the
channel and would drop hand-maintained rows; this list survives sync.

</details>
