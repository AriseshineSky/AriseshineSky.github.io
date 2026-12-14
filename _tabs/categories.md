---
title: 分类
icon: fas fa-stream
order: 1
---

全部文章按 **栏目 → 子主题** 两级归类（栏目定义在 `_data/columns.yml`，加栏目不用改这里）。
栏目名点进去是该分类的归档页；想按更细的关键词找，去 [标签](/tags/) 页。

{% assign cols = site.data.columns | sort: "order" %}
{% assign total = site.posts | size %}
共 **{{ total }}** 篇，{% for col in cols %}{% assign c = 0 %}{% for p in site.posts %}{% if p.categories contains col.slug %}{% assign c = c | plus: 1 %}{% endif %}{% endfor %}{{ col.title }} {{ c }}{% unless forloop.last %} · {% endunless %}{% endfor %}。

{% for col in cols %}
{% if site.categories[col.slug] %}## <i class="fa-fw {{ col.icon }}"></i> <a href="/categories/{{ col.slug }}/">{{ col.title }}</a>{% else %}## <i class="fa-fw {{ col.icon }}"></i> {{ col.title }} <span class="text-muted">（栏目已建，暂无文章）</span>{% endif %}

{{ col.blurb }}

{% for t in col.topics %}
{% assign n = 0 %}{% for p in site.posts %}{% if p.categories contains col.slug and p.categories contains t.slug %}{% assign n = n | plus: 1 %}{% endif %}{% endfor %}
{% if n > 0 %}
### {{ t.title }} <span class="text-muted">({{ n }})</span>

<ul>
{% for p in site.posts %}{% if p.categories contains col.slug and p.categories contains t.slug %}<li><a href="{{ p.url | relative_url }}">{{ p.title }}</a> <span class="text-muted">· {{ p.date | date: "%Y-%m-%d" }}</span></li>
{% endif %}{% endfor %}</ul>
{% endif %}
{% endfor %}
{% endfor %}

{% assign orphans = 0 %}{% for p in site.posts %}{% assign ok = false %}{% for col in cols %}{% if p.categories contains col.slug %}{% assign ok = true %}{% endif %}{% endfor %}{% unless ok %}{% assign orphans = orphans | plus: 1 %}{% endunless %}{% endfor %}
{% if orphans > 0 %}
## 未归类 <span class="text-muted">({{ orphans }})</span>

这些文章还没挂到任何栏目，补一下 front matter 的 `categories: [栏目, 子主题]` 就会自动出现在上面。

<ul>
{% for p in site.posts %}{% assign ok = false %}{% for col in cols %}{% if p.categories contains col.slug %}{% assign ok = true %}{% endif %}{% endfor %}{% unless ok %}<li><a href="{{ p.url | relative_url }}">{{ p.title }}</a> <span class="text-muted">· {{ p.date | date: "%Y-%m-%d" }}</span></li>
{% endunless %}{% endfor %}</ul>
{% endif %}
