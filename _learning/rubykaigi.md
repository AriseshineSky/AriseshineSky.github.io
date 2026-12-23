---
title: RubyKaigi 精读
icon: fas fa-mountain-sun
blurb: 追踪 RubyKaigi 官方频道 2023–2026 四届共 228 条视频，从技术价值取舍：JIT/GC/Ractor 的四年演进、解析器与类型系统、Web 服务器与 I/O、profiler 与调试工具、gem 与嵌入式 Ruby。每条 talk 登记一句结论，已成篇的给精读链接。
order: 6
group: ruby
---

{% assign data = site.data.rubykaigi %}
{% assign talks = data.talks %}
{% assign posts_col = site.categories["rubykaigi"] %}
{% assign post_count = 0 %}
{% if posts_col %}{% assign post_count = posts_col | size %}{% endif %}
{% assign with_notes = talks | where_exp: "t", "t.takeaway" %}

<div class="text-muted" markdown="1">
素材清单在 `_data/rubykaigi.yml`，由 `ruby tools/rubykaigi.rb sync` 维护播放列表与视频元数据；
`ruby tools/rubykaigi.rb fetch` 按需把字幕归档到本地 `talks/rubykaigi/`（这个目录不进 git，是可再生的
工作副本）。讲者、摘要、slides 与 rubykaigi.org 的 talk 页面一一对应，每条 talk 都保留视频链接与年份。
</div>

## 这个专栏怎么读

RubyKaigi 是 Ruby 实现者的年会：Rails World 讲"应用怎么搭"，RubyKaigi 讲"运行时和语言本身正在
变成什么"。2023–2026 这四年恰好跨过两条主线——YJIT 从生产默认走向 ZJIT 重写，CRuby 的 GC 从
"单体收集器"走向 MMTk / 模块化 GC / Ractor-local GC——所以本栏目按**技术问题**重排 228 场 talk，
而不是按播放列表顺序。

1. **先读年度/跨年技术地图**：把四届 talk 按 JIT、GC、并发、解析器、I/O、工具链归并；每条给出
   讲者、时长、可执行结论与时间戳。技术密度最高的几场另写**单篇精读**。
2. **再按主题查表**：下面每年一张全量表，`takeaway` 是已读后的一句话结论；空着的就是还没整理，
   可以照 `tools/rubykaigi.rb` 的流水线继续补。
3. **读法建议**：运行时的四条线按时间读最清楚——YJIT (2023/2024) → deopt (2025) → ZJIT (2025/2026)；
   GC 按 2023 MMTk → 2025 模块化 GC / Ractor-local GC → 2026 next-gen GC / write-barrier validating GC；
   Ractor 按 2023 reconsidered → 2024 enhancements → 2026 thread-coordinated Ractors / Hash parallel。

<details markdown="1">
<summary>English · How to read this column</summary>

RubyKaigi is the Ruby implementers' conference: Rails World is about how applications are built, RubyKaigi is
about what the runtime and language are becoming. The 2023–2026 editions span two main arcs — YJIT moving from
production default to a from-scratch ZJIT, and CRuby's GC moving from a monolith to MMTk / modular GC /
Ractor-local GC. This column regroups all 228 talks by technical problem rather than playlist order.

1. Start with the cross-year technical map: themes across JIT, GC, concurrency, parsers, I/O and tooling, each
   with speaker, duration, executable takeaway and timestamps. The densest talks get standalone deep dives.
2. Use the yearly tables as an index: a non-empty takeaway is a conclusion from reading the transcript; empty
   means not yet read.
3. Suggested reading order: YJIT (2023/2024) → deopt (2025) → ZJIT (2025/2026); GC from MMTk (2023) → modular
   GC / Ractor-local GC (2025) → next-generation GC / write-barrier validating GC (2026); Ractors from
   reconsidered (2023) → enhancements (2024) → thread-coordinated Ractors and parallel Hash (2026).

</details>

## 覆盖情况

- 已登记 **{{ talks | size }}** 条视频：RubyKaigi {{ data.playlists | where: "year", 2026 | map: "videos" | first }}（2026）+ {{ data.playlists | where: "year", 2025 | map: "videos" | first }}（2025）+ {{ data.playlists | where: "year", 2024 | map: "videos" | first }}（2024）+ {{ data.playlists | where: "year", 2023 | map: "videos" | first }}（2023）。
- 已读并写下一句话结论 **{{ with_notes | size }}** 条，本栏目共 **{{ post_count }}** 篇长文。

<details markdown="1">
<summary>English · Coverage</summary>

**{{ talks | size }}** videos registered across four editions (2026: 68, 2025: 57, 2024: 53, 2023: 50).
**{{ with_notes | size }}** already carry a one-line conclusion; **{{ post_count }}** long-form posts so far.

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

## 全部 talk，按年份

{% assign order = "rubykaigi-2026,rubykaigi-2025,rubykaigi-2024,rubykaigi-2023" | split: "," %}
{% for slug in order %}
{% assign pl = data.playlists | where: "slug", slug | first %}
{% assign list = talks | where: "playlist", slug %}
{% if pl and list.size > 0 %}
### {{ pl.title }} <span class="text-muted">· {{ list.size }} 条</span>

| 标题 | 讲者 | 时长 | 主题 | 结论 / 笔记 |
| --- | --- | --- | --- | --- |
{% for t in list %}| [{{ t.title | escape }}](https://www.youtube.com/watch?v={{ t.id }}) | {% if t.speakers and t.speakers.size > 0 %}{{ t.speakers | join: " / " | escape }}{% else %}<span class="text-muted">—</span>{% endif %} | {{ t.duration }} | {{ t.topics | join: ", " }} | {% if t.post %}[精读]({{ t.post | relative_url }}){% elsif t.takeaway %}{{ t.takeaway | escape }}{% else %}<span class="text-muted">待整理</span>{% endif %} |
{% endfor %}

{% endif %}
{% endfor %}

## 稿件流水线

```bash
ruby tools/rubykaigi.rb sync              # 抓 4 届播放列表 → 更新 _data/rubykaigi.yml（保留人工字段）
ruby tools/rubykaigi.rb fetch --year 2026 # 抓字幕 → talks/rubykaigi/<year>/<id>.md
ruby tools/rubykaigi.rb fetch --id ypRKTCHnrtc --force
ruby tools/rubykaigi.rb distill ypRKTCHnrtc  # 去时间戳纯文本，便于阅读/喂模型
ruby tools/rubykaigi.rb status            # 覆盖度报表
```

`sync` 只更新机械字段（视频、时长、标题），`topics` / `status` / `post` / `takeaway` 等人手字段
原样保留。字幕抓取走 yt-dlp 的 `ios` / `web_embedded` client：`[EN]` 优先 `en-orig`，`[JA]` 优先
`ja`；遇到 429 就跳过，别硬重试（`en` 机器翻译轨单独请求很容易 429）。

<details markdown="1">
<summary>English · Pipeline</summary>

`ruby tools/rubykaigi.rb sync` refreshes playlists and mechanical metadata while preserving manual fields
(`topics`, `status`, `post`, `takeaway`). `fetch` archives captions into `talks/rubykaigi/<year>/<id>.md`
(ignored by git; regenerable). `[EN]` talks prefer `en-orig`, `[JA]` talks prefer `ja`; on HTTP 429 the script
skips instead of retrying aggressively. `status` prints coverage per year.

</details>

## 与其它专栏的关系

- [Ruby 源码研究](/learning/ruby/) —— CRuby 对象模型、ISeq、调用栈、GC、并发与 JIT 的源码主线；
  本栏目是这些机制的"上游会议版本"：谁在改它、改成什么样、为什么。
- [Ruby Central 精读](/learning/rubycentral/) —— RubyGems/Bundler 发布、供应链安全与 RubyConf 演讲。
- [Rails World 精读](/learning/rails-talks/) —— Rails 官方演讲：框架、部署与应用侧的结论。
- [CRuby GC 源码研究](/learning/ruby-gc/) 与 [CRuby 源码笔记](/learning/cruby/) —— 读 GC/Box 类 talk 的底层对照。
- [协程实现研究](/learning/coroutine/) —— Fiber scheduler、Falcon、continuation 类 talk 的前置。
