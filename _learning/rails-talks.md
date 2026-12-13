---
title: Rails World 与 Rails 官方演讲
icon: fas fa-microphone-lines
blurb: 把 youtube.com/@railsofficial 上的全部演讲、播客与教程逐条追踪：四届 Rails World（2023–2026）、Rails in Focus、On Rails Podcast 与 Typecraft 教程；再加上 Confreaks 存档里的 RailsConf 历年录像（2012–2025）。每条视频都登记了元数据，已读的写上结论，已写的给精读链接；中文归纳 + 英文折叠对照，按"对 Rails 开发者意味着什么"取舍。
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
新增一场 talk 只需要重跑一次 sync。两个来源：官方频道（`--source official`）与 Confreaks 的 RailsConf 存档
（`--source confreaks`；那个频道有 349 个播放列表，只留 RailsConf 系列，再剔掉混进来的别的会议）。
</div>

## 这个专栏怎么读

本栏目登记的 {{ talks | size }} 条视频不是同一种材料，读法也不一样：

1. **Rails World 的正式 talk**（119 场，2023–2026）——技术正文。每年一篇**年度合辑**按主题归并全部talk，讲清这一届在解决什么问题、哪些结论能直接落到代码里；技术密度高的几场另写**单篇精读**。
2. **RailsConf 历年录像**（Confreaks 存档）——Rails World 之前的那十年，同一批人讲的同一批问题：Rails 怎么启动、Sprockets 怎么做、GC 参数怎么调。读老会议的价值在于对照：哪些结论已经进了框架，哪些已经作废。
3. **Rails in Focus**（4 集）——官方短视频，一集讲一个框架机制（Concerns、Error Reporter、Ruby LSP、Delegated Types），当作"官方视角的最小知识单元"。
4. **On Rails Podcast**（23 集）——工程一线访谈：Shopify、GitHub、Doximity、Gusto、Doctolib 的规模化经验。适合对照年度合辑看"同一个问题在大规模下怎么变形"。
5. **Typecraft 教程**（19 集）——入门路径，本栏目只登记不精读，除非某集演示的默认值变了。

<details markdown="1">
<summary>English · How to read this column</summary>

The {{ talks | size }} videos registered here are not one kind of material:

1. **Rails World talks** (119 sessions, 2023–2026) — the technical core. One **yearly roundup** per conference folds every talk into themes, explaining what the year was solving and which conclusions land in your code; the densest talks get **standalone deep dives**.
2. **RailsConf archive** (Confreaks) — the decade before Rails World: the same people on the same problems (boot process, Sprockets, GC flags). Old conferences are worth reading for contrast: which conclusions shipped into the framework, and which are now obsolete.
3. **Rails in Focus** (4 episodes) — short official explainers, one framework mechanism each.
4. **On Rails Podcast** (23 episodes) — interviews from teams running Rails at scale (Shopify, GitHub, Doximity, Gusto, Doctolib). Read against the roundups to see how the same problem deforms at scale.
5. **Typecraft tutorials** (19 episodes) — onboarding path; registered here, not summarised unless a default changed.

</details>

## 覆盖情况

- 已登记 **{{ talks | size }}** 条视频：`conference` 四届 Rails World {{ talks | where: "playlist", "rails-world-2023" | size }} + {{ talks | where: "playlist", "rails-world-2024" | size }} + {{ talks | where: "playlist", "rails-world-2025" | size }} + {{ talks | where: "playlist", "rails-world-2026" | size }} 场，Confreaks 的 RailsConf 存档 {{ talks | where_exp: "t", "t.playlist contains 'railsconf'" | size }} 场（{{ data.playlists | where: "source", "confreaks" | size }} 届），播客 {{ talks | where: "playlist", "on-rails-podcast" | size }} 集，Rails in Focus {{ talks | where: "playlist", "rails-in-focus" | size }} 集，教程 {{ talks | where: "playlist", "rails-new" | size }} + {{ talks | where: "playlist", "rails-8-unpacked" | size }} 集。
- 已成篇 **{{ with_notes | size }}** 条，本栏目共 **{{ post_count }}** 篇长文。

<details markdown="1">
<summary>English · Coverage</summary>

**{{ talks | size }}** videos registered: 119 conference talks across four Rails World editions, {{ talks | where_exp: "t", "t.playlist contains 'railsconf'" | size }} RailsConf sessions from the Confreaks archive ({{ data.playlists | where: "source", "confreaks" | size }} editions), {{ talks | where: "playlist", "on-rails-podcast" | size }} podcast episodes, {{ talks | where: "playlist", "rails-in-focus" | size }} Rails in Focus episodes and {{ talks | where: "playlist", "rails-new" | size }} + {{ talks | where: "playlist", "rails-8-unpacked" | size }} tutorial episodes. **{{ with_notes | size }}** already carry a written note; **{{ post_count }}** long-form posts so far.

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
{% assign archive = data.playlists | where: "source", "confreaks" | sort: "year" | reverse | map: "slug" %}
{% assign order = order | concat: archive %}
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
ruby tools/rails_talks.rb sync              # 抓官方频道 → 更新 _data/rails_talks.yml（保留人工字段）
ruby tools/rails_talks.rb sync --source confreaks --year 2016   # 同步 Confreaks 存档里的 RailsConf 2016
ruby tools/rails_talks.rb sync --playlist railsconf-2016        # 只同步一个播放列表
ruby tools/rails_talks.rb describe          # 抓官方元数据（发布日期 / 讲者 / 摘要）到 .cache
ruby tools/rails_talks.rb fetch --year 2026 # 抓字幕 → talks/<year>/<id>.md
ruby tools/rails_talks.rb distill <video-id># 去掉时间戳的纯文本，用于阅读或喂给模型
ruby tools/rails_talks.rb status            # 覆盖度报表
```

Confreaks 这边有两个坑，脚本已经处理掉：它的频道里有 349 个播放列表（DjangoCon、PowerShell Summit 都在），
所以先按 `RailsConf` 筛播放列表；而单个播放列表里又混着同年的别的会议（`RailsConf 2016` 下挂着 6 条 `!!Con 2016`），
所以视频再按“会议名”剔一遍：标题自带另一个会议名的才丢，没带前缀的（`Rails Conf 2012` 那届几乎全是这样）照样保留。
局部同步（`--source` / `--playlist`）只重建被爬到的播放列表，其余条目原样保留，不会误标成“上游已删”。

抓字幕这一步对 YouTube 的限流很敏感：脚本走 yt-dlp 的 `ios` / `web_embedded`
player client（网页与小客户端会被 "Sign in to confirm you're not a bot" 拦，timedtext 会 429）。
只拉 `en-orig`（英文原声的自动字幕）——`en` 是机器翻译轨，单独请求它一条就会 429，
这也是早期版本“整届全跳过”的真正原因；en-orig 不存在时才退到 `en`。
单条遇到 429 短退避，整批连续 429 则冷却 10 分钟（`--cooldown`）再试，仍不行就停下并提示重跑。
中断了直接重跑同一条命令，已归档的会跳过。
字幕默认不进 git（`talks/` 在 `.gitignore` 里）：它是可再生的工作副本，不是站点内容。

<details markdown="1">
<summary>English · Pipeline</summary>

The column stays exhaustive because the mechanical parts are scripted; humans only write judgement:

- `sync` crawls a channel (playlists → videos, with continuation paging) into `_data/rails_talks.yml`, preserving hand-edited fields (`topics`, `status`, `post`, `takeaway`, `speakers_locked`). `--source official` (default) covers @railsofficial; `--source confreaks` adds the RailsConf archive, filtered by playlist title and then by each video's `RailsConf <year>` prefix (that playlist mixes in other conferences). Partial syncs only rebuild the playlists they crawled.
- `describe` caches exact publish dates, official descriptions and speakers per video in `.cache/` via the Innertube player endpoint — the watch page itself is bot-gated.
- `fetch` archives captions to `talks/<year>/<id>.md` through yt-dlp's `ios` / `web_embedded` clients, with exponential backoff on HTTP 429. Re-running is idempotent.

</details>

## 与其它专栏的关系

- [Ruby 语言与 Rails](/learning/ruby/) —— 语言与框架本身的机制；本栏目只做"官方演讲的提炼"。
- [Active Record 源码研究](/learning/rails-activerecord/) —— talk 里提到的 SQL、聚合、多库问题，细节在那一边。
- [Turbo 学习笔记](/learning/turbo/) —— Hotwire 演讲的源码级对照。
- [CRuby 实现](/learning/cruby/) 与 [Ruby GC](/learning/ruby-gc/) —— Ractor、GC、JIT 类演讲的底层。
- [Ruby Central 精读](/learning/rubycentral/) —— 同一生态的另一侧：RubyGems/Bundler 发布与供应链安全。
- [Agent 工程精读](/learning/agent-engineering/) —— 本栏目里 agent 写码/审码那几场（Harness 工程、Agent-Proof）的机制与账本在那边：确定性检查优先于提示词、验证工件取代读 diff、验证一次的 token 成本。

## 站外相关 talk（人工维护）

Rails 官方频道之外、但和 Bundler / RubyGems / Rake 这条工具链直接相关的演讲。这部分**不在 sync 的抓取范围**里，
所以单独放在 `_data/external_talks.yml`（不会被 `rails_talks.rb sync` 覆盖）。

{% assign ext = site.data.external_talks | sort: "year" | reverse %}
| 年 | 场合 | 讲者 | 标题 | 主题 | 结论 | 链接 |
| --- | --- | --- | --- | --- | --- | --- |
{% for t in ext %}| {{ t.year }} | {{ t.conference }} | {{ t.speakers | join: ", " }} | {% if t.post %}[{{ t.title }}]({{ t.post | relative_url }}){% else %}{{ t.title }}{% endif %} | {{ t.topic }} | {{ t.takeaway }} | {% if t.video %}[视频]({{ t.video }}){% if t.slides %} · {% endif %}{% endif %}{% if t.slides %}[slides]({{ t.slides }}){% endif %} |
{% endfor %}

<details markdown="1">
<summary>English · talks outside the official channel</summary>

Talks about the Bundler/RubyGems/Rake toolchain that are not on the official Rails channel. They live in
`_data/external_talks.yml` because `rails_talks.rb sync` rebuilds `_data/rails_talks.yml` from the
channel and would drop hand-maintained rows; this list survives sync.

</details>

## 站外：性能与容量排查（人工维护）

「链路这么长，QPS 瓶颈到底在哪一环」这一类问题。清单在 `_data/performance_talks.yml`，按 `focus` 分层：
`队列与容量`（判断瓶颈是排队还是计算）、`DB 侧`（统计视图与默认行为）、`应用侧`（flamegraph 与采样 profiler）、
`实战复盘`（生产里几类问题同时出现时怎么排序）。已登记在 `rails_talks.yml` 的同主题几场不重复收录，
见上面「覆盖情况」。

{% assign perf = site.data.performance_talks | sort: "date" | reverse %}
| 年 | 层次 | 场合 | 讲者 | 标题 | 结论 | 链接 |
| --- | --- | --- | --- | --- | --- | --- |
{% for t in perf %}| {{ t.year }} | {{ t.focus }} | {{ t.conference }} | {{ t.speakers | join: ", " }} | {% if t.post %}[{{ t.title }}]({{ t.post | relative_url }}){% else %}{{ t.title }}{% endif %} | {{ t.takeaway }} | {% if t.video %}[视频]({{ t.video }}){% if t.slides %} · {% endif %}{% endif %}{% if t.slides %}[slides]({{ t.slides }}){% endif %} |
{% endfor %}

<details markdown="1">
<summary>English · talks on finding the bottleneck</summary>

Nine off-channel talks on locating a throughput bottleneck in a long request path. **Queueing and capacity:**
applied queuing theory for Rails (RailsConf 2022) and Little's Law as the link between latency and available
capacity (RubyConf AU 2016) — the two that explain why "first resource to saturate" beats "slowest piece of
code" as a mental model. **Database side:** using Postgres's own statistics to find slow statements and unused
indexes (RailsConf 2023), and why Postgres turns into a silent bottleneck from default behaviour rather than
bad SQL at scale (XO Ruby 2025). **Application side:** reading flamegraphs (Brighton Ruby 2026), continuous
profiling in production (RubyConf 2022) and how Stackprof sampling actually works, including what it cannot
see (EuRuKo 2025). Plus two production retros. The registry is `_data/performance_talks.yml`; the Rails World
and RailsConf entries on the same theme stay in `rails_talks.yml`.

</details>
