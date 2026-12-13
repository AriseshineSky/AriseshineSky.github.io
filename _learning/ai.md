---
title: AI 与深度学习
icon: fas fa-brain
blurb: 用三门 Stanford 公开课把 AI 从“调包”读成“机制”——ENGR108 给线性代数底座，CS336 从零实现语言模型（tokenizer、GPU、kernel、并行、scaling、推理），CS312 把调参变成能事前预测的实验。中文正文 + 英文折叠对照，每节带录像时间戳。
order: 30
group: courses
---

<details markdown="1">
<summary>English · What this column is</summary>

Three Stanford courses, read in the order that actually builds understanding:

1. **ENGR108 (Applied Linear Algebra, 2020)** — vectors, matrices, norms, least squares.
   Everything a transformer does is these operations at scale.
2. **CS336 (Language Modeling from Scratch, 2025)** — tokenization, PyTorch resource
   accounting, architectures, GPUs, Triton kernels, parallelism, scaling laws, inference,
   evaluation, data, alignment. You end with a model you built.
3. **CS312 (Deep Learning Alchemy, 2026)** — how to *predict* what an experiment will do
   before spending the compute, instead of tuning by vibes.

Every chapter is written for a backend engineer with a systems background: mechanisms, default
values, measured numbers, and the exact minute of the lecture where the claim comes from. Chinese
is the primary text; each section carries a collapsible English version. Sources and progress live
in `_data/ai.yml`.

</details>

## 为什么是这三门课，为什么是这个顺序

对后端工程师来说，"学 AI"最容易失败的路径是从框架 API 开始：会了 `model.fit()`，但不知道
一次前向传播到底碰了多少内存、为什么 batch size 和 learning rate 必须一起调、为什么
scaling law 能让你在一张卡上预测千卡训练的结果。三门课刚好补三层：

- **数学层**：矩阵乘、范数、最小二乘。它们是 attention、embedding、梯度下降的第二形态。
- **工程层**：CS336 把语言模型拆成 tokenizer / 架构 / loss / 训练 / 并行 / 推理六个可测量的部件，
  并且真的让你在小算力上训一遍。
- **方法层**：CS312 的主张是"能预测就不算浪费"——先有一个能外推的模型，再决定跑什么实验。

顺序不能反：没有第一层，第二层的公式只是符号；没有第二层，第三层没有可预测的对象。

## 学习路径

{% assign courses = site.data.ai.courses | sort: "order" %}
{% assign src = site.data.ai.sources %}
{% for c in courses %}
{% assign all = src | where: "course", c.slug %}{% assign done = all | where: "status", "done" %}

### {{ c.order }}. {{ c.title_zh }} · {{ c.title }}

**{{ c.role }}** —— {{ c.instructor }}，{{ c.year }}。进度 **{{ done.size }}/{{ all.size }}** 讲，
[播放列表]({{ c.playlist }})。

{% endfor %}

## 分章

{% assign col = site.data.columns | where: "slug", "ai-foundations" | first %}
{% assign chapters = site.categories["ai-foundations"] | sort: "date" %}
目前 **{{ chapters | size }}** 篇。

{% for topic in col.topics %}
{% assign n = 0 %}{% for p in chapters %}{% if p.categories contains topic.slug %}{% assign n = n | plus: 1 %}{% endif %}{% endfor %}
{% if n > 0 %}
### {{ topic.title }} <span class="text-muted">({{ n }})</span>

<ul>
{% for p in chapters %}{% if p.categories contains topic.slug %}<li><a href="{{ p.url | relative_url }}">{{ p.title }}</a> <span class="text-muted">· {{ p.date | date: "%Y-%m-%d" }}</span></li>
{% endif %}{% endfor %}</ul>
{% endif %}
{% endfor %}

## 待整理队列

下面每门课列出接下来最该看的几讲。全部登记在 `_data/ai.yml`，写完一篇就改一条
`status: done` + `post:`，这里会自动往前推。

{% for c in courses %}
{% assign all = src | where: "course", c.slug %}{% assign todo = all | where: "status", "todo" %}

### {{ c.title_zh }} <span class="text-muted">(待整理 {{ todo.size }})</span>

{% if todo.size > 0 %}
<ul>
{% for s in todo limit: 4 %}<li><a href="{{ s.url }}">{{ s.title }}</a> <span class="text-muted">· {{ s.topics | join: ", " }}</span></li>
{% endfor %}</ul>
{% if todo.size > 4 %}<p class="text-muted">还有 {{ todo.size | minus: 4 }} 讲未列出，见 <code>_data/ai.yml</code>。</p>{% endif %}
{% else %}
全部整理完。
{% endif %}
{% endfor %}

## 怎么加下一篇（可扩展的部分）

和 Ruby Central 栏目同一套机制，只碰两个文件：

1. **登记** —— `_data/ai.yml` 里找到那一讲，`status` 改成 `done`，加 `post: /posts/<slug>/`。
2. **写文章** —— 照 [`docs/bilingual-post-template.md`](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/docs/bilingual-post-template.md)
   写 `_posts/YYYY-MM-DD-<slug>.md`，`categories: [ai-foundations, <topics 里的第一个>]`。
3. **验证** —— `bundle exec jekyll b`，本页的分章与队列会自动更新。

不需要动的：侧边栏、`_data/columns.yml`（栏目已定义）、`/categories/`（自动渲染）。

### 抓字幕的实际做法（2026-12 实测）

`youtube-transcript` 那个库直接打 timedtext 接口，连续抓几十条后会开始 429；稳定的是
yt-dlp 走浏览器 cookies 并解掉 JS challenge：

```bash
yt-dlp --cookies-from-browser chrome --js-runtimes node --remote-components ejs:github \
       --skip-download --write-auto-subs --sub-langs en --sub-format vtt \
       -o "%(id)s.%(ext)s" "https://www.youtube.com/watch?v=<id>"
```

然后把 vtt 的滚动字幕去重成 `[m:ss] text`，引用时间戳才有意义。细节写在 `_data/ai.yml` 顶部的注释里。

## 和其它专栏的关系

- [Python 与后端任务](/categories/python/) —— 跑实验脚本、GPU 机器上的环境问题。
- [C 与内存](/categories/c/) 与 [Linux 与操作系统](/categories/linux/) —— 读 CS336 的 GPU/kernel/并行
  那几讲时，内存布局与缓存层级的知识是前置。
- [Pi 学习指南](/learning/pi/) —— 本地跑起训练循环之前，先把环境和命令行工具体理顺。
- [Agent 工程精读](/learning/agent-engineering/) —— 训练之外的另一侧：agent 跑在什么上（身份、机器、skill、cron）、怎么被验证、验证一次多贵。