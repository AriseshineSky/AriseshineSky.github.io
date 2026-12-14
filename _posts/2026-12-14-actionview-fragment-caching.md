---
title: "片段缓存：key 是 [digest_path, name]，改模板自动失效"
date: 2026-12-14 13:20:00 -0600
categories: [rails, internals]
tags: [rails, actionview, caching, fragment-cache, digestor, russian-doll, performance]
description: >-
  <%= cache post do %> 的 key 不是 post 本身，而是 [模板 digest 路径, post]。digest 由模板内容与它依赖的模板算出，
  所以改模板会自动失效；perform_caching 关掉时整段直接 yield，连 fragment 逻辑都不进。
---

> 素材：`actionview` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 相关：[Cache 的 fetch](/posts/activesupport-cache-fetch/)（底层 store）、[模板查找](/posts/actionview-template-lookup/)（`lookup_context` 与 digest 共用）。

片段缓存是 Rails 里"配置对了就再也不用管"的少数功能之一。它的可靠性来自一个设计：**key 里带模板 digest**——
模板改一个字，key 就变，旧缓存自然作废。理解这一点，才不会写出"改了页面还看到旧内容"的代码。

## TL;DR

- `cache(name, options, &block)` 先看 `perform_caching`：**关掉时直接 `yield`**，不读不写。
- key 由 `cache_fragment_name` → `fragment_name_with_digest` 算出：**`[digest_path, name]`** 或单独的 `name`（模板不在上下文里时）。
- `digest_path` 来自 `Digestor.digest(name:, format:, finder:, dependencies:)`——模板内容 + 依赖模板的树，层层算 hash。
- `fragment_for` 负责读/写：命中读缓存，未命中 `capture(&block)` 后写回，并记录 `cache_hits`（供 `cache_hit?` 与日志用）。
- `skip_digest: true` 会跳过模板 digest（只在你确定不会改模板时用）。
- 嵌套缓存（russian doll）能工作的原因：**内层 key 变化会改变外层片段的内容，但外层 key 里也带自己的 digest**——所以内层过期不会让外层一直脏。

<details markdown="1">
<summary>English</summary>

`cache` gates on `perform_caching` and otherwise just yields. The key comes from `cache_fragment_name` → `fragment_name_with_digest`, producing `[digest_path, name]` (or just `name` when no template is in context). The digest comes from `Digestor.digest`, hashing the template plus its dependency tree, so editing a template invalidates automatically. `fragment_for` reads or captures-and-writes and records cache hits. `skip_digest: true` opts out. Nested fragments work because each level keys on its own digest.

</details>

## 一、cache：一个开关 + 一次 capture

```ruby
# actionview/lib/action_view/helpers/cache_helper.rb:176-186
def cache(name = {}, options = {}, &block)
  if controller.respond_to?(:perform_caching) && controller.perform_caching
    CachingRegistry.track_caching do
      name_options = options.slice(:skip_digest)
      safe_concat(fragment_for(cache_fragment_name(name, **name_options), options, &block))
    end
  else
    yield
  end

  nil
end
```

源码：`actionview/lib/action_view/helpers/cache_helper.rb:176-186`。

三件事：

1. **`perform_caching` 是硬开关**：关闭时连 key 都不算（测试环境默认关闭，所以"缓存没生效"往往不是 bug）；
2. `CachingRegistry.track_caching` 让 `caching?` 在块内可查（防止把私有数据缓存）；
3. 返回值是 `nil`——所以 `cache` 只适合直接写在模板里，不要 `x = cache(...)`。

`options` 里真正参与 key 的只有 `skip_digest`；其余（如 `expires_in`）透传给 `fragment_for`。

<details markdown="1">
<summary>English</summary>

`perform_caching` is a hard gate — when off, not even the key is computed, which is why "caching doesn't work" in tests is usually configuration. `CachingRegistry` makes `caching?` queryable inside the block, and the helper returns nil.

</details>

## 二、key 的组成

```ruby
# :248 / :267-276
def cache_fragment_name(name = {}, skip_digest: nil, digest_path: nil)
def fragment_name_with_digest(name, digest_path)
  name = controller.url_for(name).split("://").last if name.is_a?(Hash)

  if @current_template&.virtual_path || digest_path
    digest_path ||= digest_path_from_template(@current_template)
    [ digest_path, name ]
  else
    name
  end
```

源码：`actionview/lib/action_view/helpers/cache_helper.rb:248`。

两个分支：

- **有当前模板**（正常渲染）：key = `[digest_path, name]`；
- **没有模板上下文**（例如在 controller 里手动读片段）：只剩 `name`——**这意味着"没有模板依赖"**，改模板不会失效。

`name` 是 Hash 时会被 `url_for` 化成路径字符串（`cache post` 实际调用 `url_for(post)`），所以 model 的 `to_param` 会进 key。

```ruby
# :255-265
def digest_path_from_template(template)
  digest = Digestor.digest(name: template.virtual_path, format: template.format, finder: lookup_context, dependencies: view_cache_dependencies)
  if digest.present?
    "#{template.virtual_path}:#{digest}"
  else
    template.virtual_path
  end
end
```

源码：`actionview/lib/action_view/helpers/cache_helper.rb:255-265`。

`view_cache_dependencies` 是 controller 里的 `cache_dependency` 之类声明——它让 digest 把"间接依赖"也算进去。

<details markdown="1">
<summary>English</summary>

With a template in context the key is `[digest_path, name]`; without one it is just `name`, which means no template dependency and no automatic invalidation. Hash names go through `url_for`, so `to_param` ends up in the key. `digest_path_from_template` combines the virtual path with `Digestor.digest`, and `view_cache_dependencies` lets extra dependencies in.

</details>

## 三、Digestor：模板树的 hash

```ruby
# actionview/lib/action_view/digestor.rb:16-30
def digest(name:, format: nil, finder:, dependencies: nil)
  if dependencies.nil? || dependencies.empty?
    cache_key = "#{name}.#{format}"
  else
    dependencies_suffix = dependencies.flatten.tap(&:compact!).join(".")
    cache_key = "#{name}.#{format}.#{dependencies_suffix}"
  end

  finder.digest_cache[cache_key] || @@digest_mutex.synchronize do
    finder.digest_cache.fetch(cache_key) do # re-check under lock
```

源码：`actionview/lib/action_view/digestor.rb:16-30`。

三件事：

1. **`finder.digest_cache` 是每个 `lookup_context` 一张**，所以 digest 按请求/环境缓存（开发重载时清空）；
2. **双检锁**写在注释里（"correctly done double-checked locking idiom"），和模板编译那套一致；
3. digest 的输入是**模板源码 + 它的 render 依赖树**，所以 partial 改了、调用方也失效。

这就是"改一个 partial，引用它的所有页面缓存全部失效"的机制——粒度是模板树，不是单个文件。

<details markdown="1">
<summary>English</summary>

The digest cache lives on the `lookup_context` (cleared on reload), uses the same double-checked locking as template compilation, and hashes the template source plus its render dependency tree — so editing a partial invalidates every page that renders it.

</details>

## 四、验证

```ruby
# fragment_probe.rb —— bin/rails runner
# 在 controller 里：读片段、写片段
c = ApplicationController.new

ActionController::Base.perform_caching = true
c.write_fragment("probe/key", "hello")
puts c.read_fragment("probe/key")            # "hello"

# 模板 digest（需要真实模板）
d1 = ActionView::Digestor.digest(name: "users/show", format: :html, finder: c.lookup_context)
puts d1.inspect

# 关掉缓存后 cache 只是 yield
ActionController::Base.perform_caching = false
```

生产环境里更直接的观察方式是日志里的 `Read fragment` / `Write fragment` 行，以及 `cache_hits` 统计（`fragment_for` 会写进 `@view_renderer.cache_hits`）。

<details markdown="1">
<summary>English</summary>

The probe writes and reads a fragment directly, prints a template digest, and flips `perform_caching` to show the helper degenerating into a plain yield. In production, watch the Read/Write fragment log lines and the `cache_hits` map.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 改了模板还看到旧内容 | 用了 `skip_digest`，或在无模板上下文处读片段 | 去掉 `skip_digest`；确认 key 含 digest |
| 测试里"缓存不生效" | 测试环境 `perform_caching` 关闭 | 显式打开或接受 |
| 缓存了不该缓存的内容 | 块里读了当前用户等动态数据 | 把用户相关部分放到缓存外，或用 `cache_if` |
| 内层缓存改了外层不更新 | 外层 key 没带内层依赖 | 依赖树会自动包含；检查是否跨了 `skip_digest` |
| 缓存体积暴涨 | key 里带了大对象（整个 record 的 `to_param` 太长） | 用 `[record, record.updated_at]` 这类显式组合 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Stale content after editing a template | `skip_digest`, or a fragment read outside a template context | Remove `skip_digest`; ensure the key carries a digest |
| "Caching doesn't work" in tests | `perform_caching` is off | Enable it, or accept it |
| User-specific data cached | The block reads per-user state | Move it outside, or use `cache_if` |
| Inner changes don't propagate | Key lacks the dependency | Check the dependency tree and `skip_digest` |
| Cache keys are huge | `to_param` of a big record | Use an explicit `[record, record.updated_at]` |

</details>

## 参考

- `actionview` 8.1.3：`lib/action_view/helpers/cache_helper.rb`（`cache`、`cache_fragment_name`、`fragment_name_with_digest`、`fragment_for`）、`lib/action_view/digestor.rb`（`digest`）。
- [Cache 的 fetch](/posts/activesupport-cache-fetch/)（底层 store 语义）
- [Rails 源码地图](/learning/rails-source-map/) · [Action View 源码研究](/learning/rails-actionview/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actionview/lib/action_view/helpers/cache_helper.rb` | L176-L186 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/helpers/cache_helper.rb#L176-L186) |
| `actionview/lib/action_view/helpers/cache_helper.rb` | L248 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/helpers/cache_helper.rb#L248) |
| `actionview/lib/action_view/helpers/cache_helper.rb` | L255-L265 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/helpers/cache_helper.rb#L255-L265) |
| `actionview/lib/action_view/digestor.rb` | L16-L30 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/digestor.rb#L16-L30) |

<!-- source-index:end -->
