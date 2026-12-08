# 02 · Rails 里的三种机制：命名空间、Packwerk、Engines

> 对照：Rails 8.x（Zeitwerk 为默认加载器）、Packwerk **3.4.0**（2026-11-30 发布）、packs-rails 0.1.1。资料访问日期 **2026-12-08**。

Rails 只给了「按层」的骨架（`app/models`、`app/controllers`），没有任何内建的竖切机制。可用的强制手段只有三种，强度依次升高。

## 1. 机制 A：纯命名空间（零工具）

```ruby
# app/billing/billing.rb —— 唯一入口
module Billing
  def self.charge(account:, amount_pence:)
    Internal::ChargeService.new(account, amount_pence).call
  end
end
```

- **能强制**：什么都不能。靠约定、评审、自觉。
- **代价**：最低，只改目录与命名。
- **失效方式**：某天有人赶时间直接 `Billing::Internal::ChargeService`，没人发现，半年后边界已经不存在。
- **适用**：早期，或想先验证「域的名字起得对不对」再上工具。

## 2. 机制 B：packs + Packwerk（CI 静态检查）

一个包 = 一个带 `package.yml` 的目录；`package.yml` 里声明它能引用谁。CI 跑 `bin/packwerk check`，出现未声明的跨包常量引用就失败。

```yaml
# components/billing/package.yml
enforce_dependencies: true
dependencies:
  - "."                        # 根包：ApplicationRecord / ApplicationController / concerns
  - components/platform
```

- **能强制**：**声明式依赖图**（谁可以引用谁）、**无环**（`bin/packwerk validate`）、以及（配合扩展）包级隐私。
- **不能强制**：真正的运行时隔离。常量仍是全局的，改不动加载器；能挡住的是构建，不是执行。
- **代价**：低到中。可以在不移动任何文件的情况下就地标注（这是它相对 engines 的最大优势）。
- **适用**：已有的巨型应用，短期内不可能大规模搬家。

## 3. 机制 C：Rails Engines（结构与加载器）

engine 是「迷你 Rails 应用」，Rails 自己就是这么搭起来的（`Rails::Application` 本身是 `Engine` 的子类）。

```ruby
# components/billing/lib/billing/engine.rb
module Billing
  class Engine < ::Rails::Engine
    isolate_namespace Billing
  end
end
```

- **能强制**：结构性边界。`isolate_namespace` 让这个 engine 的模型/控制器/路由/helper 落到 `Billing::` 命名空间下，`Billing.table_name_prefix` 变成 `"billing_"`，路由与路由 helper 也是它自己的。
- **不能强制**：常量级私有。实测结论：宿主应用照样能取到 engine 内部的「私有」常量，engine 代码也照样能直接解析宿主的 `ApplicationRecord`，因为 Ruby 常量全局、Zeitwerk 加载全部路径（[oxyconit，2026-08-31](https://blog.oxyconit.com/modular-monolith-rails-what-packwerk-will-not-fix/)）。
- **代价**：中到高。要真的搬文件、配挂载点、处理迁移与测试宿主。
- **适用**：想长期保住某个 seam，或已经确定这块以后要提取成服务/gem。

## 4. 对比矩阵

下表整理自 [David Silva 的对比表](https://davidslv.uk/modular-monolith-rails/)（2026-06 更新，Rails 8 / Zeitwerk 语境），并补上「实测能挡住什么」一列：

| 维度 | Rails Engines | Packwerk packs | 纯命名空间 | 微服务 |
| --- | --- | --- | --- | --- |
| 边界由谁强制 | 应用结构与加载器 | CI 静态分析 | 约定 / 评审 | 网络 |
| 采用成本 | 中（真要搬目录、配挂载） | 低（就地加 yml） | 最低 | 最高 |
| 运行时隔离 | 部分（路由 / helper / 表前缀） | 无 | 无 | 完全 |
| 迁移与 schema | 每 engine 自己的迁移 | 共享 schema | 共享 schema | 每服务一个库 |
| 命名空间 | `isolate_namespace` 自动 | 自己声明 | 自己写 | 不适用 |
| 重构成本 | 较高 | 低 | 低 | 很高 |
| 最适合 | 想要结构边界 + 干净的后续提取路径 | 巨大存量应用，短期不能搬 | 小应用早期 | 某模块确有独立伸缩/故障域/运行时 |

**推荐组合**（多篇来源趋同）：用 packs 找到缝 → 把最关键的缝升级成 engine → 只有真有独立需求时才拆服务。两者不互斥，Shopify 自身是「components + Packwerk」，Gusto 是「packs 生态 + 逐步提取」。

## 5. 三个容易踩的事实

1. **Zeitwerk 只按路径加载**。把文件挪进 `packages/x/app/models` 之后，必须把这些路径加进 `config.autoload_paths` / `eager_load_paths`，或者用 `packs-rails`，或者用 engine。手写 `Dir.glob` 也能跑，但那是自己维护一份加载约定。
2. **Ruby 没有模块级私有**。`private_constant` 是最接近的内建手段，但 Shopify 明确说它不可靠：「如果一个常量在定义之后才被设为私有，第一次引用不会被检查」，而且它只管隐私、不管依赖方向（[Enforcing Modularity in Rails Apps with Packwerk](https://shopify.engineering/enforcing-modularity-rails-apps-packwerk)，2020-09）。
3. **gem 也不是边界**。gem 有 gemspec 依赖列表，但没有可见性语义：传递依赖和直接依赖一样全局可用，宿主可以直接用内部 gem 的任意依赖。

## 6. 本章缺口

- 「engine vs pack 哪个更快」没有公开的基准数字；只有定性说法（engine 启动/加载更复杂，pack 需要自己拼 autoload）。
- `isolate_namespace` 具体改了哪些东西，官方 guide 只描述行为，不给完整清单；本笔记的清单来自实测输出与 guide 的描述。