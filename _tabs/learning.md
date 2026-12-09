---
title: 学习笔记
icon: fas fa-graduation-cap
order: 4
---

{% assign groups = site.data.learning_groups | sort: "order" %}
{% assign total = site.learning | size %}
源码阅读与工具学习的专栏索引：**{{ total }} 个专栏，归成 {{ groups | size }} 组**。每个专栏对应仓库里的一个
笔记目录（`ruby-notes/`、`rails-*` 等），组内按"从基础到深入"排序；分组定义在 `_data/learning_groups.yml`，
专栏自己的 `group:` 字段决定它落在哪一组——**新增专栏只改一个文件，本页自动汇总**。

## 从这四篇开始

| 入口 | 为什么先读它 |
| --- | --- |
| [Ruby/Rails 线程安全 · 高级课堂](/learning/ruby-thread-safety/) | 八讲培训课，先把"并发到底错在哪"练成直觉 |
| [Rails 启动与装配研究](/learning/rails-railties/) | 读任何一个 Rails 组件之前，先知道它在启动链路的哪一步 |
| [一线工程博客精读](/learning/engineering-blogs/) | 看真实公司在规模化时怎么取舍，中英对照 |
| [Pi 学习笔记](/learning/pi/) | 把工具用成系统：配置、sub-agent、跨设备同步 |

{% for g in groups %}
{% assign items = site.learning | where: "group", g.key | sort: "order" %}
{% if items.size > 0 %}
## <i class="fa-fw {{ g.icon }}"></i> {{ g.title }} <span class="text-muted">· {{ items.size }}</span>

{{ g.blurb }}

| 专栏 | 一句话 |
| --- | --- |
{% for it in items %}| [{{ it.title }}]({{ it.url | relative_url }}) | {{ it.blurb | split: "。" | first | append: "。" }} |
{% endfor %}

{% endif %}
{% endfor %}

{% assign orphans = site.learning | where_exp: "d", "d.group == nil" %}
{% if orphans.size > 0 %}
## 未分组

{% for it in orphans %}- [{{ it.title }}]({{ it.url | relative_url }}) — {{ it.blurb | split: "。" | first }}。
{% endfor %}
{% endif %}
