---
title: "ActionView::Base 是什么：三个构造参数，和一个空的模板容器"
date: 2026-12-14 14:30:00 -0600
categories: [rails, internals]
tags: [rails, actionview, base, view-context, assigns, helpers, rendering]
description: >-
  ActionView::Base 的构造函数只有三个参数（lookup_context、assigns、controller），一行 include 装进全部 helper。
  每个 controller 一个匿名子类，模板方法编译到另一个容器模块里——所以 Base 自身几乎没有状态。
---

> 素材：`actionview` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 相关：[视图上下文](/posts/actionview-view-context/)（这个类怎么被造出来）、[helpers 从哪来](/posts/actionview-helpers/)、[模板编译](/posts/actionview-template-compilation/)。

`ActionView::Base` 是 `render` 时那个 `self`。它的类定义比想象中空：**构造参数只有三个，方法几乎全靠 include**。
理解它的结构，才能解释"视图里的 `@post` 从哪来""为什么每个 controller 的视图类不同""模板方法为什么不在这里"。

## TL;DR

- 构造函数只有三个参数：`lookup_context`（查哪里）、`assigns`（controller 的实例变量）、`controller`（回指）。
- 一行 `include Helpers, ::ERB::Util, Context` 就把全部 helper 装进来（`base.rb:159`）。
- `assigns` **最后才赋值**，源码注释写明是"minimize the number of shapes"（让对象形状尽早固定）。
- `with_empty_template_cache`（`:204`）造一个**空模板容器**的子类——`DetailsKey.view_context_class` 用它当骨架。
- `compiled_method_container`（`:287`）才是模板方法的家：编译进模块，视图类 include 它。
- 所以 `ActionView::Base` 的实例几乎只有三样状态：`@lookup_context`、`@view_renderer`、`@output_buffer`。

<details markdown="1">
<summary>English</summary>

`ActionView::Base` takes three constructor arguments (lookup context, assigns, controller), pulls in every helper with one `include`, and assigns `assigns` last to keep object shapes stable. `with_empty_template_cache` builds a subclass with an empty compiled-method container, and `compiled_method_container` is where template methods actually live. An instance therefore holds almost nothing: lookup context, renderer, output buffer.

</details>

## 一、构造：三个参数 + 一个顺序

```ruby
# actionview/lib/action_view/base.rb:249-262
def initialize(lookup_context, assigns, controller) # :nodoc:
  @lookup_context = lookup_context

  @view_renderer = ActionView::Renderer.new @lookup_context
  @current_template = nil

  assign_controller(controller)
  _prepare_context

  super()

  # Assigns must be called last to minimize the number of shapes
  assign(assigns)
end
```

源码：`actionview/lib/action_view/base.rb:249-262`。

四个要点：

1. **`lookup_context` 是外给的**（来自 controller），所以视图不负责找模板；
2. **`view_renderer` 也是现建的**，它才是真正驱动渲染的对象；
3. **`assign_controller`** 存下 controller 并复制 `config`，`params`/`session`/`cookies` 通过 `delegate` 转发；
4. **`assign(assigns)` 最后**：先把其他实例变量都设好，再一次性注入 controller 的 assigns，避免对象形状反复变化（Ruby 的对象形状影响性能）。

这也是"controller 的 `@post` 怎么跑到视图里"的答案：`assigns` 里是一份 Hash，`assign` 逐个 `instance_variable_set`。

<details markdown="1">
<summary>English</summary>

The lookup context and renderer are injected, the controller is remembered (with `params`/`session`/`cookies` delegated), and `assigns` is applied last so shapes stabilise early — that's how controller instance variables become view instance variables.

</details>

## 二、一行 include 装下所有 helper

```ruby
# :159
include Helpers, ::ERB::Util, Context
```

源码：`actionview/lib/action_view/base.rb:159`。

三样东西：

| 被 include 的 | 提供 |
| --- | --- |
| `Helpers` | 全部内置 helper（`ActionView::Helpers` 那个大集合） |
| `::ERB::Util` | `h` / `html_escape` |
| `Context` | `output_buffer`、`with_output_buffer`、`@output_buffer` 生命周期 |

`Base` 自己的方法极少（`render` 的入口、`_run`、`compiled_method_container` 等），业务相关能力全在这三个模块里。

<details markdown="1">
<summary>English</summary>

`Helpers` brings every built-in helper, `ERB::Util` brings `h`, and `Context` owns the output buffer lifecycle. The class itself has very few methods.

</details>

## 三、空模板容器：`with_empty_template_cache`

```ruby
# :204-...
def with_empty_template_cache # :nodoc:
```

源码：`actionview/lib/action_view/base.rb:204`。

它返回一个**子类**，并且把 `compiled_method_container` 换成一个新的空模块。用途：

- `DetailsKey.view_context_class` 缓存它当"骨架"（见[视图上下文](/posts/actionview-view-context/)）；
- 每个 controller 的视图类从它派生，于是**容器互不污染**——A controller 的模板方法不会出现在 B 的容器里。

```ruby
# :287-...
def compiled_method_container
```

源码：`actionview/lib/action_view/base.rb:287`。

模板编译时 `mod = view.compiled_method_container`，然后 `module_eval(compiled_source, ...)`（[编译那篇](/posts/actionview-template-compilation/)）。
所以"视图类里有模板方法"严格来说是错的：**方法在容器模块里，视图类 include 它**。

<details markdown="1">
<summary>English</summary>

`with_empty_template_cache` returns a subclass with a fresh, empty container, which `DetailsKey` caches as the skeleton so each controller's view class has its own container. Template methods live there, not on the view class.

</details>

## 四、验证

```ruby
# avbase_probe.rb —— bin/rails runner
c = ApplicationController.new
v = c.view_context

puts v.class                                  # 匿名子类
puts v.class.superclass                       # ApplicationController 的视图类（或 Base 子类）
puts v.class.ancestors.include?(ActionView::Helpers)
puts v.class.ancestors.include?(ActionView::Helpers::CaptureHelper)

puts v.instance_variables.sort.first(5).inspect   # 很少的几个
puts v.compiled_method_container.class            # Module（容器）
puts ActionView::Base.instance_method(:initialize).arity   # 3
```

最后一行是本文的核心：**构造函数只有三个参数**，其余都靠 include 与容器。

<details markdown="1">
<summary>English</summary>

The probe shows the anonymous subclass, that helpers are included, how few instance variables exist, the container module, and the arity of three.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 视图里 `@post` 是 nil | controller 没设该实例变量 | 在 action 里赋值，或改传 locals |
| 两个 controller 的模板互相影响 | 手动共享了 view class | 别覆盖 `view_context_class` |
| helper 方法找不到 | 没 include 对应模块 | `helper SomeHelper` |
| 想要"无 controller 的视图" | 缺少 `@_controller` | `ApplicationController.new.view_context` |
| 模板编译报错指向框架 | 手动 `eval` 了模板源码 | 走 `Template#compile` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| `@post` is nil in a view | Controller never assigned it | Set it in the action, or pass locals |
| Two controllers share templates | A shared view class | Don't override `view_context_class` |
| A helper method is missing | Its module isn't included | `helper SomeHelper` |
| Need a view without a controller | `@_controller` absent | `ApplicationController.new.view_context` |
| Compile errors point into the framework | Manual `eval` of template source | Use `Template#compile` |

</details>

## 参考

- `actionview` 8.1.3：`lib/action_view/base.rb`（`initialize`、`include Helpers/ERB::Util/Context`、`with_empty_template_cache`、`compiled_method_container`）。
- [视图上下文](/posts/actionview-view-context/) · [helpers 从哪来](/posts/actionview-helpers/) · [模板怎么变成一个方法](/posts/actionview-template-compilation/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `base.rb` | L159 | [查看](https://github.com/rails/rails/blob/v8.1.3/base.rb#L159) |
| `actionview/lib/action_view/base.rb` | L159 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/base.rb#L159) |
| `actionview/lib/action_view/base.rb` | L204 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/base.rb#L204) |
| `actionview/lib/action_view/base.rb` | L249-L262 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/base.rb#L249-L262) |
| `actionview/lib/action_view/base.rb` | L287 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/base.rb#L287) |

<!-- source-index:end -->
