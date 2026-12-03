---
title: 学习笔记
icon: fas fa-graduation-cap
order: 4
---

源码阅读与工具学习的专栏索引。每个专栏对应仓库 `_learning/` 下的一个文件，本页自动汇总；**新增专栏只需加一个文件，侧边栏不再增长**。

{% assign series = site.learning | sort: "order" %}
{% for s in series %}

## <i class="fa-fw {{ s.icon }}"></i> [{{ s.title }}]({{ s.url | relative_url }})

{{ s.blurb }}

{% endfor %}
