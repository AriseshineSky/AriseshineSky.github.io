---
title: "helpers 从哪来：一个纯 include 集合 + 三条注入路径"
date: 2026-12-14 14:15:00 -0600
categories: [rails, internals]
tags: [rails, actionview, helpers, helper-method, abstract-controller, metaprogramming]
description: >-
  ActionView::Helpers 是一个大 include 集合，本身没有逻辑。视图能调用的方法来自三条路：内置 helper 模块、
  controller 里 helper 声明的模块、以及 helper_method 暴露的 controller 方法——三者最后都汇进同一个 _helpers 模块。
---

> 素材：`actionview` 8.1.3、`actionpack` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[视图上下文](/posts/actionview-view-context/)（`_helpers` 被 include 进视图类）、[模板编译](/posts/actionview-template-compilation/)（`@virtual_path` 让 helper 找到上下文）。

"helper 方法从我哪来的"是个常见困惑：有些是 Rails 内置、有些是你自己写的模块、有些是 controller 里 `helper_method` 暴露的。
它们最终汇进同一个模块，被视图类 include——这一篇说清这三条路径与它们的边界。

## TL;DR

- `ActionView::Helpers`（`actionview/lib/action_view/helpers.rb:30`）是一个**纯 include 集合**：`extend ActiveSupport::Concern` 加一长串 `include`（Tags、FormHelper、DateHelper…），自身几乎没有方法。
- `AbstractController::Helpers#helper`（`:198`）把模块加入 `_helpers`；`helper_method`（`:128`）把 controller 的方法**定义**到 `_helpers` 上。
- `modules_for_helpers`（`:33`）负责把 `:all` 或字符串前缀解析成模块列表（`helper :all` 或 `helper "admin"`）。
- 视图类在 `build_view_context_class` 里 `include _helpers`——所以"改 helper 要不要重启"取决于视图类缓存（见[视图上下文](/posts/actionview-view-context/)）。
- helper 里不要读实例变量（`@post`）：那是 controller 的实现细节；用 `local_assigns` 或显式参数。

<details markdown="1">
<summary>English</summary>

`ActionView::Helpers` is a pure include collection with almost no methods of its own. Helpers reach the view through three paths: the built-in modules, modules added with `helper`, and controller methods exposed by `helper_method` (which defines them onto `_helpers`). `modules_for_helpers` resolves prefixes like `:all` or `"admin"`, and the view class includes `_helpers` when built — which is why helper edits depend on the view-class cache.

</details>

## 一、内置 helper：一个大 include 集合

```ruby
# actionview/lib/action_view/helpers.rb:30-60
module Helpers # :nodoc:
  extend ActiveSupport::Autoload

  autoload :Tags

  def self.eager_load!
    super
    Tags.eager_load!
  end

  extend ActiveSupport::Concern

  include ActiveSupport::Benchmarkable
  include ActiveModelHelper
  include AssetTagHelper
  include AssetUrlHelper
  include AtomFeedHelper
  include CacheHelper
  include CaptureHelper
  include ContentExfiltrationPreventionHelper
  include ControllerHelper
  include CspHelper
  include CsrfHelper
  include DateHelper
  ...
```

源码：`actionview/lib/action_view/helpers.rb:30-60`。

这个文件的形状说明了一件事：**Rails 的 helper 是"按主题拆成模块，再全量 include"**。
`ActionView::Helpers` 自己几乎没有方法（除了 `eager_load!`），它只是清单。

好处是每个 helper 模块可以单独测试、单独 `include`；坏处是**方法名冲突时后 include 的赢**，且没有任何命名空间隔离。

<details markdown="1">
<summary>English</summary>

The file is a manifest: Rails splits helpers by topic and includes them all. `ActionView::Helpers` itself has almost nothing. That makes each module testable in isolation, but collisions resolve by include order and there is no namespacing.

</details>

## 二、helper 与 helper_method：两条注入路径

```ruby
# actionpack/lib/abstract_controller/helpers.rb:198 / :128
def helper(*args, &block)
def helper_method(*methods)
```

源码：`actionpack/lib/abstract_controller/helpers.rb:198`。

| API | 做什么 | 结果 |
| --- | --- | --- |
| `helper SomeModule` | 把模块加入 `_helpers` | 视图里能调 `SomeModule` 的方法 |
| `helper_method :current_user` | 在 `_helpers` 上**定义**一个转发到 controller 的方法 | 视图里能调 `current_user` |
| `helper :all` | `modules_for_helpers` 展开成全部 helper 模块 | 相当于"用所有 helper" |

`helper_method` 的实现要点：它不是"把方法复制过来"，而是**在 `_helpers` 模块里定义一个新方法**，方法体 `controller.send(...)`——
所以它**总是看当前 controller 的返回值**，不会拿到旧值。

```ruby
# :33
def modules_for_helpers(modules_or_helper_prefixes)
```

源码：`actionpack/lib/abstract_controller/helpers.rb:33`。

这个方法负责把 `:all`、`"admin"` 这类前缀解析成模块数组（走 `ActionView::Helpers` 的常量命名约定），
所以 `helper "admin"` 实际找的是 `AdminHelper`。

<details markdown="1">
<summary>English</summary>

`helper` appends modules to `_helpers`; `helper_method` **defines** a forwarding method on `_helpers` that calls the controller, so it always sees current state. `modules_for_helpers` resolves `:all` and prefixes like `"admin"` into module lists.

</details>

## 三、汇入视图类

三条路径的终点是同一个模块：`_helpers`（`AbstractController::Helpers#_helpers`，`:28`）。
`ActionView::Rendering#build_view_context_class` 会 `include helpers`（即 `_helpers`），所以：

- 视图类本身**不定义**任何 helper；
- 改 helper 模块的方法内容（同名方法）在开发环境可能需要重建视图类（`DetailsKey.clear`）；
- 新增一个 helper 模块并 `helper` 它，同样依赖视图类重建。

`helper_method` 的"动态"特性带来一个实用结论：**它适合暴露请求态数据**（当前用户、当前租户），**不适合暴露昂贵计算**——
因为每次调用都会回到 controller。

<details markdown="1">
<summary>English</summary>

All three paths land in `_helpers`, which the view class includes. So the view class defines no helpers itself, and helper changes depend on rebuilding that class. `helper_method` is best for request-scoped state, not expensive computation, since every call goes back to the controller.

</details>

## 四、验证

```ruby
# helpers_probe.rb —— bin/rails runner
c = ApplicationController.new
puts c._helpers.class                       # Module
puts c._helpers.instance_methods(false).grep(/user|current/).sort.first(5).inspect

# helper_method 是转发，不是复制
c.define_singleton_method(:current_user) { "u1" }
puts c.helpers.current_user                 # "u1"（若已 helper_method :current_user）

# 视图类是否 include 了 _helpers
vc = c.view_context.class
puts vc.ancestors.include?(c._helpers)
```

第二行与第三行一起证明：**`helper_method` 生成的是转发方法**，所以 controller 值变了、视图立刻看到新值。

<details markdown="1">
<summary>English</summary>

The probe inspects `_helpers`, shows that a `helper_method` forwards (so changed controller state is visible immediately), and confirms the view class includes the module.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 视图里方法名冲突 | include 顺序 | 用更具体的模块，或改方法名 |
| `helper "admin"` 不生效 | 没有 `AdminHelper` | 按命名约定命名模块 |
| 改 helper 不生效 | 视图类缓存 | 重启或 `DetailsKey.clear`（开发） |
| helper 里 `@post` 为 nil | 实例变量属于 controller | 用 `local_assigns` 或显式传参 |
| `helper_method` 拖慢渲染 | 每次调用回 controller | 改成传参或 memoize |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Helper name collisions | Include order | Use a narrower module, or rename |
| `helper "admin"` does nothing | No `AdminHelper` | Follow the naming convention |
| Helper edits don't apply | View-class cache | Restart, or clear in development |
| `@post` is nil in a helper | Instance variables belong to the controller | Use `local_assigns` or explicit arguments |
| Rendering slows with a `helper_method` | Every call hits the controller | Pass data in, or memoize |

</details>

## 参考

- `actionview` 8.1.3：`lib/action_view/helpers.rb`（include 清单）。
- `actionpack` 8.1.3：`lib/abstract_controller/helpers.rb`（`helper`、`helper_method`、`modules_for_helpers`、`_helpers`）。
- [视图上下文](/posts/actionview-view-context/) · [Action View 源码研究](/learning/rails-actionview/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actionview/lib/action_view/helpers.rb` | L30 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/helpers.rb#L30) |
| `actionview/lib/action_view/helpers.rb` | L30-L60 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/helpers.rb#L30-L60) |
| `actionpack/lib/abstract_controller/helpers.rb` | L33 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/abstract_controller/helpers.rb#L33) |
| `actionpack/lib/abstract_controller/helpers.rb` | L198 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/abstract_controller/helpers.rb#L198) |

<!-- source-index:end -->
