---
title: Rails 源码地图
icon: fas fa-map
blurb: 十二个 gem、十八条阅读路线、一套行号契约：把 railties 到 actionmailbox 的源码剖析汇成一张地图，按"启动链 → HTTP → 异步与存储"三条线读，每条线都能跑命令自检。
order: 5
group: rails
---

{% assign rs = site.data.rails_source %}
{% assign comps = rs.components | sort: "order" %}
{% assign total_chapters = 0 %}{% assign total_done = 0 %}{% assign total_loc = 0 %}
{% for c in comps %}
{% assign total_chapters = total_chapters | plus: c.chapters %}
{% assign total_done = total_done | plus: c.done %}
{% assign total_loc = total_loc | plus: c.loc %}
{% endfor %}

这个专栏本来有十二个组件页，每页都写了章节要点和对应的源码行号——但**分散在十二个页面里，没有入口**：
不知道从哪开始、不知道哪一章已经写成文章、也不知道"读完能做什么"。这个页面就是那张地图。

三件事在这里说清：

1. **版本契约**：所有行号以 **rails 8.1.3**（`v8.1.3`）为准，gem 装在 `{{ site.data.rails_source.gem_root }}` 下。
   行号会漂，所以每篇文章文末都有 `源码索引`，钉住 tag；升级 Rails 必须重跑 `tools/source_index.py` 并核对。
2. **进度**：十二个组件共 **{{ total_chapters }}** 章，已写成 **{{ total_done }}** 篇。数字由 `_data/rails_source.yml` 计算，
   不在页面里手写，避免两处不一致。
3. **路线**：不是按 gem 顺序读，而是按三条依赖单向的链路读（见下）。

<details markdown="1">
<summary>English · What this page is</summary>

There are twelve component pages, each with chapter outlines and source line numbers — but **scattered across twelve pages with no entry point**: no answer to "where do I start", "which chapters are actually written", or "what can I do after reading". This page is the map.

It states three things: the **version contract** (all line numbers are rails 8.1.3 / `v8.1.3`, with a pinned source index at the end of every post, regenerated when Rails is upgraded); the **progress** (chapter and post counts computed from `_data/rails_source.yml`, never hand-written twice); and the **routes** — read by three dependency-ordered chains rather than by gem order.

</details>


## 十二条路线

| gem | 代码量（lib/*.rb） | 这一层要回答的问题 | 章节 | 页面 |
| --- | --- | --- | --- | --- |
{% for c in comps %}| `{{ c.gem }}` | {{ c.files }} 文件 / {{ c.loc }} 行 | {{ c.question }} | {{ c.done }}/{{ c.chapters }} | [{{ c.slug }}](/learning/{{ c.slug }}/) |
{% endfor %}

合计 **{{ total_loc }}** 行 Ruby（`lib/**/*.rb`，8.1.3），**{{ total_chapters }}** 章，已写成 **{{ total_done }}** 篇。

## 三条阅读路线

依赖是单向的，所以顺序不是偏好问题：

### A. 启动链（先读这条）

`railties → activesupport → activemodel → activerecord`

任何"这段代码假设应用已经初始化好了"的注释，答案都在 railties 的 initializer 名字、分组和 `before:` / `after:` 里。
不读它，连接池、`to_prepare`、第三方 gem 的 `initializer :xxx, after: :load_config_initializers` 全是黑盒。

自检命令（读完 railties 的 initializer 那一章就该跑得动）：

```bash
bin/rails runner 'puts Rails.application.initializers.map(&:name)'
```

### B. HTTP 链

`actionpack → actionview → actionmailer → actioncable`

从 `Rack` 到控制器到模板：路由怎么匹配、中间件顺序怎么定、参数怎么解析、模板怎么编译成方法。
这条线可以独立于 A 读，但 `ActionDispatch::Executor` 的位置（在 A 里定的）会决定"请求内的连接与回调时序"。

### C. 异步与存储

`activejob → activestorage → actiontext → actionmailbox`

都是"把外部世界的东西搬进 Rails"：作业的序列化与重试、附件的直传与变体、富文本的 blob 挂载、入站邮件的路由。
这条线对基础设施最敏感——Solid Queue / Redis / S3 的行为会直接改变源码里的分支。

## 已写成

{% for c in comps %}{% if c.posts.size > 0 %}
### `{{ c.gem }}`

<ul>
{% for slug in c.posts %}{% assign post = site.posts | where: "slug", slug | first %}<li>{% if post %}<a href="{{ post.url | relative_url }}">{{ post.title }}</a>{% else %}<code>{{ slug }}</code>（已登记，文章待补）{% endif %}</li>{% endfor %}
</ul>
{% endif %}{% endfor %}

## 怎么加一章

三步，只有第一步是写作：

1. **写文章** —— 照 [`docs/bilingual-post-template.md`](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/docs/bilingual-post-template.md)，
   `categories: [rails, internals]`，正文引源码写成 `lib/...:123` 纯文本；
2. **钉版本** ——

   ```bash
   python3 tools/source_index.py --repo rails/rails --ref v8.1.3 --note "rails 8.1.3" --write _posts/xxx.md
   ```

3. **回填两处** —— 组件页的分章里把 `(待写)` 换成文章链接；`_data/rails_source.yml` 里把该组件的 `done` 加一、`posts` 加 slug。

本页的进度会自动更新，不需要改这个文件。

## 和其它专栏的关系

- [Rails World 精读](/learning/rails-talks/) —— 演讲视角的"为什么这样设计"，和这里的"代码怎么写"互补。
- [模块化单体](/learning/modular-monolith/) —— 读 Active Record 之前先有边界概念，读完之后再回来看引擎划分。
- [Spree 升级观察](/learning/spree/) —— 一个真实 Rails 引擎的模型层演进，正好是这套源码知识的应用题。
- [软件工程与架构](/categories/engineering/) —— 版本迁移、expand/contract 一类文章。
