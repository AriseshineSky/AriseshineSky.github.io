---
title: "视图上下文是怎么拼出来的：一个 controller 一个视图类"
date: 2026-12-14 11:00:00 -0600
categories: [rails, internals]
tags: [rails, actionview, view-context, helpers, details-key, rendering, class-cache]
description: >-
  view_context 不是"新建一个 ActionView::Base"，而是按 controller 的 routes 与 helpers 组合出一个匿名子类，
  再用 DetailsKey 的类级缓存复用空模板缓存那一层。理解这两级缓存，才能解释"为什么 helper 改了对视图类不生效"。
---

> 素材：`actionview` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[模板查找](/posts/actionview-template-lookup/)（`DetailsKey` 的另一个用途）、[模板编译](/posts/actionview-template-compilation/)（编译进哪个模块）。

`render` 时那个"self"是谁？不是 controller，是一个**按 controller 定制的 `ActionView::Base` 子类实例**。
这个类由两处协作产生：`DetailsKey` 提供一份"空模板缓存"的基类，`ActionView::Rendering` 再把 routes 与 helpers include 进去。
搞清这两级，才能解释为什么有时候改 helper 立刻生效、有时候要重启。

## TL;DR

- `DetailsKey.view_context_class` 用一把互斥锁缓存 `ActionView::Base.with_empty_template_cache`——这是**所有视图类共享的基类**。
- `ActionView::Rendering#view_context_class` 记忆化"当前 controller 的视图类"：`@view_context_class ||= build_view_context_class(...)`。
- `build_view_context_class` 做三件事：`Class.new(klass)`、`include routes.url_helpers` / `mounted_helpers`、`include helpers`。
- 如果子类的 routes 与 helpers 与父类**完全相同**（`inherit_view_context_class?`），直接复用父类的视图类，不再新建。
- 基类变化时（`klass.changed?(...)`）会重建——这就是"改了 helper 之后视图类更新"的机制。
- 视图类里没有模板方法：模板是编译到 `compiled_method_container` 的另一个模块里，视图类只是 `include` 它。

<details markdown="1">
<summary>English</summary>

`view_context` is not "a new `ActionView::Base`": it is an anonymous subclass built per controller from its routes and helpers, layered on a shared base class cached by `DetailsKey`. `DetailsKey.view_context_class` memoises `ActionView::Base.with_empty_template_cache` under a mutex; `Rendering#view_context_class` memoises the per-controller class by calling `build_view_context_class`, which subclasses the base, includes `routes.url_helpers`, `mounted_helpers` and the controller's helpers. Identical routes/helpers reuse the parent's class, and a changed base forces a rebuild — which is why helper edits sometimes take effect without a restart. Template methods live in the compiled container, not in the view class.

</details>

## 一、共享基类：DetailsKey 里的那把锁

```ruby
# actionview/lib/action_view/lookup_context.rb:84-95
def self.view_context_class
  @view_context_mutex.synchronize do
    @view_context_class ||= ActionView::Base.with_empty_template_cache
  end
end

def self.clear
  ActionView::PathRegistry.all_resolvers.each { |resolver| resolver.clear_cache }
  @view_context_class = nil
  @details_keys.clear
  @digest_cache.clear
end
```

源码：`actionview/lib/action_view/lookup_context.rb:84-95`。

两个细节：

1. **`||=` 在互斥锁里**：多线程首次渲染只会创建一个基类；
2. **`with_empty_template_cache`**：这个子类的模板缓存是空的，所以它不会把某个请求的模板方法固化进去——它只是"骨架"。

`clear` 会把 `@view_context_class` 置 nil 并清空 resolver 缓存，开发环境的重载走的就是这条路。

<details markdown="1">
<summary>English</summary>

The base class is memoised under a mutex, and `with_empty_template_cache` gives it an empty compiled-method container so no request's templates get baked in. `clear` drops the class and clears resolver caches — that is the reload path.

</details>

## 二、每个 controller 一个视图类

```ruby
# actionview/lib/action_view/rendering.rb:82-93
def view_context_class
  klass = ActionView::LookupContext::DetailsKey.view_context_class

  @view_context_class ||= build_view_context_class(klass, supports_path?, _routes, _helpers)

  if klass.changed?(@view_context_class)
    @view_context_class = build_view_context_class(klass, supports_path?, _routes, _helpers)
  end

  @view_context_class
end
```

源码：`actionview/lib/action_view/rendering.rb:82-93`。

顺序是：**先拿共享基类，再记忆化自己的子类，最后检查"基类有没有变"**。
`klass.changed?(...)` 就是"这个视图类是否还需要重建"的判断——`ActionView::Base.changed?` 会比对模板缓存与依赖。

`build_view_context_class` 只有十行，但决定了视图里能调什么：

```ruby
# :59-73
def build_view_context_class(klass, supports_path, routes, helpers)
  if inherit_view_context_class?
    return superclass.view_context_class
  end

  Class.new(klass) do
    if routes
      include routes.url_helpers(supports_path)
      include routes.mounted_helpers
    end

    if helpers
      include helpers
    end
  end
end
```

源码：`actionview/lib/action_view/rendering.rb:59-73`。

三个 include 对应三种能力：

| include | 提供 |
| --- | --- |
| `routes.url_helpers(supports_path)` | `users_path` 这类命名路由方法 |
| `routes.mounted_helpers` | engine 挂载点生成的 helper |
| `helpers` | controller 的 `helper` 声明与 `helper_method` 暴露的方法 |

`supports_path` 决定生成的 helper 是否带 `_path`/`_url` 两套——api_only 或没有路径信息时会退化。

<details markdown="1">
<summary>English</summary>

`view_context_class` fetches the shared base, memoises the per-controller subclass, and rebuilds when the base `changed?`. `build_view_context_class` returns the superclass's class when routes and helpers are identical, otherwise subclasses and includes three things: route helpers (with `supports_path` deciding `_path`/`_url`), mounted engine helpers, and the controller's helpers.

</details>

## 三、模板方法不在这里

一个常见误解：以为视图类里就有 `users/index` 的方法。实际不是——

```ruby
# 编译时：模块来自 view.compiled_method_container
# actionview/lib/action_view/template.rb:424-431
def compile!(view)
  ...
  mod = view.compiled_method_container
```

源码：`actionview/lib/action_view/template.rb:424-431`。

视图类 `include` 了那个容器模块（`ActionView::Base` 的 `CompiledTemplates` 机制），所以方法是在**容器模块**里定义的。
这解释了为什么：

- 同一个 controller 的多个模板共享一个容器（编译一次，多次调用）；
- `ActionView::Base.with_empty_template_cache` 是"空容器"的视图类，适合当骨架；
- 开发环境改模板会往容器里**新增**方法，而不是替换（[编译那篇](/posts/actionview-template-compilation/)里的 hash + `__id__`）。

<details markdown="1">
<summary>English</summary>

Template methods are not defined on the view class: `compile!` evaluates into `view.compiled_method_container`, and the view class includes that module. That is why a controller's templates share one container, why the "empty template cache" class works as a skeleton, and why editing a template adds a method rather than replacing one.

</details>

## 四、验证：视图类的身份与内容

```ruby
# view_context_probe.rb —— bin/rails runner
c1 = UsersController.new
c2 = UsersController.new
puts c1.view_context.class.equal?(c2.view_context.class)     # true，按 controller 缓存
puts c1.view_context.class.ancestors.take(5).inspect

puts UsersController.view_context_class.superclass
puts UsersController.view_context_class.include?(UsersHelper)  # 取决于 controller 是否声明了 helper

# 基类变化后是否重建
ActionView::LookupContext::DetailsKey.clear
puts c2.view_context.class.equal?(c1.view_context.class)      # false，基类被清掉后重建
```

三行结论：**视图类按 controller 缓存、helper 以模块形式 include、`DetailsKey.clear` 会让它重建**。

<details markdown="1">
<summary>English</summary>

The probe shows the class is cached per controller, helpers are included as modules, and clearing `DetailsKey` forces a rebuild.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 改了 helper 视图里不生效 | 视图类已缓存 | 重启或 `DetailsKey.clear`（仅开发调试） |
| 视图里 `users_path` 报 undefined | controller 没有 routes，或 api_only | 检查 `_routes` 与 `supports_path?` |
| 两个 controller 的视图类互相干扰 | 共用 `helpers` 模块 | 检查 `helper`/`helper_method` 的声明范围 |
| 想在视图外拿 `view_context` | 它来自 controller 实例 | `ApplicationController.new.view_context` 或 `ApplicationController.helpers` |
| 模板方法找不到 | 方法在容器模块里，不在视图类 | 看 `view.compiled_method_container`，别在视图类上找 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Helper edits don't show | The view class is cached | Restart, or clear in development |
| `users_path` is undefined in views | No routes, or api_only | Check `_routes` and `supports_path?` |
| Two controllers interfere | Shared helper module | Review `helper` / `helper_method` scope |
| Need `view_context` outside a controller | It belongs to a controller instance | `ApplicationController.new.view_context` |
| Template method missing | Methods live in the container module | Inspect `compiled_method_container` |

</details>

## 参考

- `actionview` 8.1.3：`lib/action_view/lookup_context.rb`（`DetailsKey.view_context_class`、`clear`）、`lib/action_view/rendering.rb`（`view_context_class`、`build_view_context_class`、`inherit_view_context_class?`）、`lib/action_view/base.rb`（`with_empty_template_cache`）。
- [模板查找](/posts/actionview-template-lookup/) · [模板编译](/posts/actionview-template-compilation/) · [Action View 源码研究](/learning/rails-actionview/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actionview/lib/action_view/lookup_context.rb` | L84-L95 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/lookup_context.rb#L84-L95) |
| `actionview/lib/action_view/rendering.rb` | L59-L73 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/rendering.rb#L59-L73) |
| `actionview/lib/action_view/rendering.rb` | L82-L93 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/rendering.rb#L82-L93) |
| `actionview/lib/action_view/template.rb` | L424-L431 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/template.rb#L424-L431) |

<!-- source-index:end -->
