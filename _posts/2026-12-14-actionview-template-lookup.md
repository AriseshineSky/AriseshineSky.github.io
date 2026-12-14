---
title: "模板查找：三层缓存，和一个已经不存在的 Cache 类"
date: 2026-12-14 10:40:00 -0600
categories: [rails, internals]
tags: [rails, actionview, lookup-context, path-set, resolver, template-cache, rendering]
description: >-
  render 之前要先找到模板：LookupContext 归一化名字、算出 details 与 details_key，PathSet 按前缀组合逐个 resolver 试，
  第一个命中的赢。缓存不是 ActionView::Resolver::Cache（8.1 里没有这个类），而是每个 resolver 的
  @unbound_templates 这张 Concurrent::Map。
---

> 素材：`actionview` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[模板怎么变成一个方法](/posts/actionview-template-compilation/)（找到之后的事）。

`render` 的性能问题分两半：**查找**与**编译**。编译那半有双检锁与缓存，查找这半更隐蔽——它有三层缓存，
而且其中一层在 8.1 里换了实现（`ActionView::Resolver::Cache` 这个类已经不存在了）。找错优化点，就会改到不该改的地方。

## TL;DR

- `LookupContext#find` 只做三件事：`normalize_name`（拆 name/prefixes）、`detail_args_for`（算出 `details` 与 `details_key`）、转交 `@view_paths.find`。
- `PathSet#find` 按 `search_combinations(prefixes)` 逐个 resolver 试，**第一个返回非空的赢**；`find_all` 则收集所有命中的。
- `details` 是 `{locale, formats, variants, handlers}` 四元组；`details_key` 是它的记忆化对象，专门用来当缓存 key。
- 8.1 的 `FileSystemResolver` 用 `@unbound_templates`（`Concurrent::Map`）做缓存：**有 key 才用缓存**，没 key 就临时建一张用完即弃的表。
- 缓存里存的是 `UnboundTemplate`，取出来还要 `bind_locals` 才变成 `Template`——所以"缓存命中"不等于"零成本"。
- 开发环境改模板时走的是 `clear_cache`（`@unbound_templates.clear`），不是靠 key 变化。

<details markdown="1">
<summary>English</summary>

Rendering splits into lookup and compilation. Lookup has three cache layers and one of them changed shape: `ActionView::Resolver::Cache` no longer exists in 8.1 — the cache is each resolver's `@unbound_templates` (`Concurrent::Map`). `LookupContext#find` normalises the name, computes `details`/`details_key`, and delegates to `PathSet`, which tries resolver combinations in order and takes the first non-empty result. Entries are `UnboundTemplate`s, so a hit still requires `bind_locals`; development clears the map rather than relying on key changes.

</details>

## 一、LookupContext：三步交接

```ruby
# actionview/lib/action_view/lookup_context.rb:128-133
def find(name, prefixes = [], partial = false, keys = [], options = {})
  name, prefixes = normalize_name(name, prefixes)
  details, details_key = detail_args_for(options)
  @view_paths.find(name, prefixes, partial, details, details_key, keys)
end
alias :find_template :find
```

源码：`actionview/lib/action_view/lookup_context.rb:128-133`。

三步各有产物：

| 步骤 | 产物 | 作用 |
| --- | --- | --- |
| `normalize_name` | `(name, prefixes)` | `"posts/show"` 拆成 name + prefixes；`"posts/_form"` 这类下划线前缀单独处理 |
| `detail_args_for` | `(details, details_key)` | `details` 是 locale/formats/variants/handlers 四元组，`details_key` 是它的缓存键 |
| `@view_paths.find` | 一个 `Template` | 真正的查文件 |

`find_all`（`:135`）只是把 `find` 换成收集全部命中——用于 `render` 找不到时的候选报错列表。

<details markdown="1">
<summary>English</summary>

Three steps with distinct products: `normalize_name` splits name and prefixes (including the underscore prefix trick), `detail_args_for` produces the `details` quad (locale, formats, variants, handlers) and its memoised `details_key`, and `@view_paths.find` does the filesystem work. `find_all` is the same pipeline collecting every match, used for error candidates.

</details>

## 二、PathSet：按组合试，第一个命中就停

```ruby
# actionview/lib/action_view/path_set.rb:40-46
def find(path, prefixes, partial, details, details_key, locals)
  find_all(path, prefixes, partial, details, details_key, locals).first ||
    raise(MissingTemplate.new(self, path, prefixes, partial, details, locals))
end

def find_all(path, prefixes, partial, details, details_key, locals)
```

源码：`actionview/lib/action_view/path_set.rb:40-46`。

`find` 的实现就是 **`find_all(...).first`**：找到全部候选再取第一个——听起来浪费，但 `find_all` 内部会在第一个 resolver 返回非空时短路，
真正的搜索顺序由 `search_combinations(prefixes)`（`:58`）决定。

`search_combinations` 生成的是"前缀去掉尾部、逐层扩大"的组合序列：

```text
render "sidebar"  (在 posts/show 里)
=> ["posts/sidebar", "sidebar"]
```

所以模板的"就近优先"不是靠字符串匹配，而是靠**组合顺序**。

<details markdown="1">
<summary>English</summary>

`find` is literally `find_all(...).first`; the search order lives in `search_combinations`, which produces progressively shorter prefix combinations (e.g. `posts/sidebar` then `sidebar`). Locality is an ordering effect, not a matching effect.

</details>

## 三、缓存：一张 Concurrent::Map，没有 Cache 类

```ruby
# actionview/lib/action_view/template/resolver.rb:50-56
cattr_accessor :caching, default: true
...
def find_all(name, prefix = nil, partial = false, details = {}, key = nil, locals = [])
...
# :131-135
def _find_all(name, prefix, partial, details, key, locals)
  cache = key ? @unbound_templates : Concurrent::Map.new
```

源码：`actionview/lib/action_view/template/resolver.rb:50-56`。

三层逻辑：

1. `ActionView::Resolver.caching` 是**类级开关**（默认 true）；
2. `@unbound_templates`（`:95`）是每个 resolver 一张 `Concurrent::Map`；
3. **有 `details_key` 才用缓存**，没有就现建一张临时表（`Concurrent::Map.new`）——所以"匿名 details"的查找永远不缓存。

缓存里存的是 `UnboundTemplate`（`build_unbound_template`，`:150`），取出来还要 `bind_locals` 成 `Template`。
这就是为什么"缓存命中"仍然有成本：**string → 模板对象 → 绑定 locals → 编译好的方法**是四步，不是一步。

开发环境的重载走：

```ruby
# :101-103
def clear_cache
  @unbound_templates.clear
```

注意是**整张表清空**，不是按 key 失效。这也解释了为什么开发环境第一次渲染总是慢一点。

<details markdown="1">
<summary>English</summary>

Three layers: a class-level `caching` switch, a per-resolver `Concurrent::Map`, and a rule that **only entries with a `details_key` are cached** (no key ⇒ a throwaway map). The map holds `UnboundTemplate`s, which still need `bind_locals` to become a `Template`, so a hit is not free. Reloading clears the whole map, which is why the first render after a change is slower.

</details>

## 四、验证：看候选顺序，而不是看对象

```ruby
# lookup_check.rb —— bin/rails runner lookup_check.rb
lc = ApplicationController.new.lookup_context

# 1) 命中的是哪个文件
puts lc.find("users/show").identifier

# 2) 全部候选（按 search_combinations 的顺序）
puts lc.find_all("users/show").map(&:identifier)

# 3) 关掉类级缓存做对比
ActionView::Resolver.caching = false
```

第 2 条输出就是"就近优先"的证据：顺序靠前的就是会赢的那个。

想确认缓存是否真的命中，不要看 `Template#object_id`——缓存的是 `UnboundTemplate`，每次 `bind_locals` 都可能产生新对象。
实验里可以直接读 resolver 的 `@unbound_templates`（`instance_variable_get`），但那只是调试手段，别写进应用代码。

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 开发环境每次渲染都慢 | `clear_cache` 清空整张表 | 正常；确认不是每次请求都清 |
| 生产环境模板查找慢 | `details_key` 为空导致不缓存 | 检查 locale/formats/handlers 是否齐全 |
| `render` 找不到模板，报错列出很多候选 | `find_all` 收集了全部命中 | 看报错里的组合顺序，优先改前缀而不是加路径 |
| 改了 `view_paths` 却没生效 | 缓存还在 | 调 `clear_cache` 或重启 |
| 想整体关缓存做对比测试 | — | `ActionView::Resolver.caching = false` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Slow renders in development | `clear_cache` empties the map | Expected; make sure it isn't cleared per request |
| Slow lookup in production | Missing `details_key` disables caching | Check locale/formats/handlers |
| Missing template lists many candidates | `find_all` gathered them | Read the combination order, fix prefixes rather than adding paths |
| `view_paths` changes do nothing | Stale cache | `clear_cache` or restart |
| Want a no-cache comparison | — | `ActionView::Resolver.caching = false` |

</details>

## 参考

- `actionview` 8.1.3：`lib/action_view/lookup_context.rb`（`find`、`detail_args_for`、`normalize_name`）、`lib/action_view/path_set.rb`（`find`、`find_all`、`search_combinations`）、`lib/action_view/template/resolver.rb`（`caching`、`_find_all`、`@unbound_templates`、`clear_cache`）。
- [模板怎么变成一个方法](/posts/actionview-template-compilation/)：找到之后的编译与缓存。
- [Action View 源码研究](/learning/rails-actionview/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actionview/lib/action_view/lookup_context.rb` | L128-L133 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/lookup_context.rb#L128-L133) |
| `actionview/lib/action_view/path_set.rb` | L40-L46 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/path_set.rb#L40-L46) |
| `actionview/lib/action_view/template/resolver.rb` | L50-L56 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/template/resolver.rb#L50-L56) |

<!-- source-index:end -->
