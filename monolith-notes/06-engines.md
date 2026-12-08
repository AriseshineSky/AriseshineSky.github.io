# 06 · Rails Engines 实战：它隔离了什么，没隔离什么

> 依据 [Getting Started with Engines](https://guides.rubyonrails.org/engines.html)（guides.rubyonrails.org，访问 **2026-12-08**）与 [oxyconit 的实测](https://blog.oxyconit.com/modular-monolith-rails-what-packwerk-will-not-fix/)（2026-08-31，Rails 8.1.3 / Ruby 4.0.2）。

## 1. engine 是什么

官方定义：**engine 是「迷你应用」**；一个 Rails 应用本身就是一个「加强版 engine」——`Rails::Application` 的大量行为继承自 `Rails::Engine`。所以 engine 不是外挂机制，而是 Rails 自己的组织方式。

生成方式（官方 guide）：

```bash
bin/rails plugin new components/billing --mountable
```

- `--mountable` = `--full` + **命名空间隔离** + 自动挂到 `test/dummy` 的路由里。
- `--full` 提供完整的 engine 骨架（`app/`、`config/routes.rb`、`lib/`、`test/`）。

## 2. `isolate_namespace` 到底做了什么

```ruby
module Billing
  class Engine < ::Rails::Engine
    isolate_namespace Billing
  end
end
```

官方 guide 的说明可以归纳成四件事：

1. **常量命名空间**：engine 里的模型/控制器落到 `Billing::` 下（`app/models/billing/ledger.rb` → `Billing::Ledger`），生成器产出的类也自动带命名空间。
2. **表名前缀**：`Billing.table_name_prefix == "billing_"`，迁移名也变成 `create_billing_ledgers`。
3. **路由隔离**：engine 的路由画在 `Billing::Engine` 上而不是 `Rails.application`，因此可以和宿主有同名路由而不冲突；从宿主链接 engine 要用路由代理：`billing.ledger_path`。
4. **helper 不泄漏**：没有 `isolate_namespace` 时，engine 的 helper 会被塞进应用的 controller；有了它就不会。

guide 的态度很强硬：**「It is highly recommended that the `isolate_namespace` line be left within the `Engine` class definition.」**

## 3. 没隔离什么（这是最容易误判的部分）

实测结论（Rails 8.1.3）：

- `Billing::Engine.isolated?` 返回 `true`、`Billing.table_name_prefix` 返回 `"billing_"` —— 这些都对；
- **但宿主应用照样能取到 engine 内部「不打算公开」的常量**，用 `bin/rails runner` 一行就拿到；
- 反过来，engine 里的代码也能直接解析宿主的 `ApplicationRecord`，不需要声明任何依赖。

原因很朴素：Ruby 常量是全局的，Zeitwerk 把所有 autoload 路径都加载进同一个进程；engine 全部被宿主 eager load。**engine 给的是结构边界，不是常量级隐私。**

所以 engine 与 Packwerk 是互补而非替代：engine 提供「目录、路由、表前缀」的结构，Packwerk 提供「谁能引用谁」的检查。想要隐私，只能上 `packwerk-extensions` 的 privacy checker。

## 4. 目录与装配

```
components/billing/
  lib/billing/engine.rb        # isolate_namespace
  app/
    controllers/billing/
    models/billing/
    views/billing/
  config/routes.rb             # Billing::Engine.routes.draw
  db/migrate/
  test/dummy/                  # 生成器给的宿主，用于 engine 自己的测试
```

仓库内使用（不发布到 rubygems），走 path gem：

```ruby
# Gemfile
gem "billing", path: "components/billing"
```

```ruby
# config/routes.rb
mount Billing::Engine, at: "/billing"
```

**迁移**是引擎化最麻烦的一步。guide 的做法：engine 的迁移需要「安装」进宿主

```bash
bin/rails billing:install:migrations          # 单个 engine
bin/rails railties:install:migrations         # 所有 engine 一起
```

安装时会重写时间戳（第一个是当前时间，第二个是当前+1 秒），保证 engine 的迁移排在既有迁移之后。同仓库的 path engine 也可以选择「让 engine 的 `db/migrate` 直接参与应用迁移」这类自建约定，但那已经不是 guide 的做法，需要自己维护一致性——**这也是很多人最终退回 packs 的原因**。

## 5. 测试：dummy app 还是宿主 app

- **纯 engine（独立 gem）**：测试跑在 `test/dummy` 上。guide 明确提醒：功能测试跑的是 dummy 应用，不是 engine 本身；controller 测试要带 engine 的路由代理（`billing.articles_path`）。
- **仓库内 engine**：多数团队改成在**宿主应用**里写 request/system spec，因为真正要验证的是「装进真实应用后还对不对」。代价是 engine 不再能独立测试。

选择判据：**这个 engine 会不会被第二个应用复用？** 会 → dummy app 值得维护；不会 → 走宿主测试，省一半基础设施。

## 6. 什么时候该从 pack 升级成 engine

不是「越强越好」，而是需要 engine 独有的东西时：

| 需求 | pack 够用 | 需要 engine |
| --- | --- | --- |
| 目录内聚 | ✅ | ✅ |
| 依赖图可校验 | ✅（Packwerk） | ❌（engine 不查依赖） |
| 独立路由与路由 helper | 需自建 `draw(:foo)` | ✅ 原生 |
| 表名前缀 | 手工约定 | ✅ `table_name_prefix` |
| 自动命名空间 | 手工 | ✅ `isolate_namespace` |
| 独立测试宿主 | ✅ `rspec packs/foo` | ✅ dummy app |
| 未来提取成 gem/服务 | 中等 | ✅ 最干净 |

David Silva 的判断值得直接采用：**用 Packwerk 找缝，把最关键的缝升级成 engine**。两者不冲突，Shopify 是 components + Packwerk，很多团队是 packs 里少数几个 pack 变成 engine。

## 7. 已知代价

- **启动与加载更复杂**：每个 engine 都要被 eager load，`config/application.rb` 与路由表变长。
- **迁移是持续摩擦**：新增迁移要「安装」，回滚要按 `SCOPE` 精确操作。
- **调试栈更深**：engine 的 view 查找路径、helper 代理、路由代理都会让栈追踪多几层，新人第一次碰到基本都要查 guide。
- **可能存在「假隔离」**：因为没有常量级隐私，团队会误以为「已经是 engine 了所以安全」，实际上跨 engine 引用只要没人 review 就永远存在。

## 8. 本章缺口

- 没有来源给出 engine 数量的经验上限；只有「engine 越多装配越复杂」的定性说法。
- `--mountable` 生成器在 Rails 8.1 的具体产出与 guide 描述是否完全一致，本笔记未逐文件核对。
- 仓库内 path engine 的迁移方案（安装 vs 直接参与）没有权威推荐，属于团队自定。