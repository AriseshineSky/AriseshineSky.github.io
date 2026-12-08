# 04 · packs 生态：Packwerk 之外的九块拼图

> 对照版本（`rubygems.org`，2026-12-08 查询）：`packs` 0.3.0、`packs-rails` 0.1.1、`packs-specification` 0.0.11、`packwerk` 3.4.0、`packwerk-extensions` 0.4.0、`constant_resolver` 0.3.0。

Packwerk 只做一件事（依赖检查）。真正让模块化能长期运转的，是围绕它的**约定 + 扩展 + 归属 + 指标**。这些大多来自 Gusto 发起的 [`rubyatscale`](https://github.com/rubyatscale) 组织。

## 1. packs：一个「标准」，不是工具

`packs` 定义的是一套**目录与文件的约定**：包是带 `package.yml` 的目录，默认位置 `packs/*/package.yml`（可嵌套 `packs/*/*/package.yml`）。位置可以随便改：

```yaml
# packs.yml
pack_paths:
  - "{packs,utilities,deprecated}/*"
  - "{packs,utilities,deprecated}/*/*"
  - gems/*          # gem 也可以是 pack
```

它提供 `bin/packs` CLI，把日常操作变成一条命令：

| 命令 | 干什么 |
| --- | --- |
| `bin/packs create packs/foo` | 建包（含 `package.yml`、README 模板） |
| `bin/packs add_dependency packs/a packs/b` | 往 `a/package.yml` 的 dependencies 里加 `b`（自动排序去重） |
| `bin/packs move packs/dest path/…` | 把文件/目录搬进目标包 |
| `bin/packs make_public <path>` | 把文件/目录移成公开 API |
| `bin/packs list_top_violations [type] [pack]` | 列出某类违规最多的来源——燃尽 todo 的排序依据 |
| `bin/packs get_info [pack]` | 看包的大小与违规统计 |
| `bin/packs check / update / validate` | 薄封装 `bin/packwerk` 对应命令 |

`list_top_violations` 是这套工具里最容易被低估的一个：它把「我要从 3000 条违规开始」变成「我先修掉依赖我最多的那 5 个包」。

**pack 与 gem 的区别**（`packs` README 原话的大意）：gem 是社区级的打包与分发机制，适合做新项目的起点、或者已有代码提取出来的**终点**；pack 是「已经有概念边界、但还没准备好变成 gem」的过渡形态。

## 2. packs-rails：让 Rails 认识包

`packs-rails` 做四件事：

1. **autoload**：把每个 pack 的 `app/*` 加进 Rails 的 autoload / eager load 路径，包创建即可用；
2. **RSpec**：`rspec packs/foo` 跑这个包（及其子包）的 spec，`rspec packs/foo/spec` 只跑该包自己的；
3. **FactoryBot**：把每个包的 `spec/factories` 注入 `config.factory_bot.definition_file_paths`；
4. **路由切分**：包内 `packs/foo/config/routes/foo.rb`，根 `config/routes.rb` 里 `draw(:foo)`（Rails 6.1+）。

推荐的包内布局（README 示例）：

```
packs/my_domain/
  package.yml
  package_todo.yml
  app/
    public/            # 推荐放公开 API
    my_domain.rb       # 主命名空间
    my_domain/
      services/        # 私有实现
      models/
    controllers/
    views/
  config/
    initializers/
    routes/
  lib/tasks/
  spec/                # spec 与包同目录
```

与 rubocop-rails 的冲突要点：`Rails/EnumHash`、`Rails/InverseOf` 等 cop 的 `Include` 默认只匹配 `app/models/**`，包里的模型需要显式加上 `**/app/models/**/*.rb`。`parallel_tests` 与 Knapsack 各有自己的 spec 发现机制，需要显式传路径（`RAILS_ENV=test bundle exec parallel_test spec packs/**/spec -t rspec`）。

## 3. packwerk-extensions：四个 checker

| checker | 作用 | 关键配置 |
| --- | --- | --- |
| **privacy** | 包外引用包的私有常量即违规 | `enforce_privacy: true / strict`；公开常量放 `app/public`（或 `public_path` 自定义） |
| **visibility** | 包可整体设为「只对指定包可见」 | — |
| **folder_privacy** | 文件夹式 pack 对兄弟包/父包私有 | 用于有嵌套 packs 的应用 |
| **layer**（原 architecture） | 声明包属于哪一层，禁止引用更高层 | — |

几个实操细节：

- `enforce_privacy: strict` 会**连同别人 todo 里的历史违规**一起拒绝，所以必须先把违规清干净才能开 strict。
- 单个文件公开可用 magic comment：文件前 5 行内写 `# pack_public: true`。注意 RuboCop 的 `Layout/EmptyLineAfterMagicComment` 会打架，官方建议把它放在 magic comment 列表**第一个**。
- 只想对部分常量强制隐私时，用 `private_constants` 列表（要求 `enforce_privacy` 已开启）。
- `app/public` 这个目录设计在 Shopify 复盘里被点名批评（破坏 Rails 目录语义、催生「没人维护的公开 API」）。用不用取决于你是否愿意接受这个批评——它是目前唯一成熟的公开 API 载体。

## 4. Sorbet / Tapioca：让「方法调用」重新可见

Packwerk 最大的盲区是只认常量。Sorbet 的 sig 恰好是**普通 Ruby、且里面写着常量名**：

```ruby
sig { params(product: Products::Product).returns(T::Boolean) }
def billable_for?(product)
```

于是 `Products::Product` 重新成为可被 Packwerk 看到的常量引用，鸭子类型的「隐形耦合」重新暴露。这不是巧合，Packwerk 自己的文档就把 Sorbet 当作「想让它看见参数类型」的答案。

配套：

- **Tapioca** 生成 RBI（gem、DSL、todo），保证类型检查在 Rails DSL 上能跑；
- 包级 `# typed:` 分档（`typed: false / true / strict`）可以按包推进，与包边界天然对齐；
- Sorbet 报的错是**类型**问题，Packwerk 报的是**架构**问题，两者不互相替代。

## 5. 归属：`code_ownership`

`code_ownership` 让应用在运行时回答「这段代码/pack 属于谁」，数据源通常是 `code_ownership.yml` + CODEOWNERS。它的价值不在「显示 owner」，而在于能把归属接进别的东西：告警派单、失败测试的负责人、包级违规的催办。

最轻的替代方案：`package.yml` 的 `metadata.stewards`（Packwerk 不校验，纯约定）+ 仓库根 CODEOWNERS。

## 6. 指标：`pack_stats`

`pack_stats` 把包采纳度与违规数推给指标系统（官方内置 DataDog 支持）。常见指标：包的 todo 违规总数、跨包引用数、启用 strict 的包占比、包的平均体积。

没有指标的模块化项目，第二年通常只剩一句「我们在做模块化」。

## 7. CI 与测试分片

| 步骤 | 命令 | 说明 |
| --- | --- | --- |
| 包系统健康 | `bin/packwerk validate`（或 `bin/packs validate`） | 独立步骤；查无环、查包定义与目录一致性 |
| 边界检查 | `bin/packwerk check` | 可以按包分片：`--packages=a,b` |
| 代码风格 | `rubocop-packs` 的 cop | 强制包内布局与 `package_todo.yml` 格式 |
| 类型检查 | `srb tc` | 按目录/包分批推进 |
| 测试 | `rspec packs/foo` | 按包跑；CI 分片按包切，而不是随机切文件 |

关于「按包跑测试」有个必须知道的边界：**Packwerk 没有 test selection 概念**。`bin/packwerk check --packages=a,b` 只是收窄**边界检查**的范围，不会推断「改了这个包该跑哪些测试」（[oxyconit](https://blog.oxyconit.com/modular-monolith-rails-what-packwerk-will-not-fix/)，2026-08-31）。测试选择需要自己按目录映射，或者用 Knapsack 这类工具。

## 8. 本章缺口

- `packs` 0.3.0 是 Rust 重写版 packwerk 的同名项目（`rubyatscale/packs` 的 README 里提到 Rust port），两者关系本笔记未核实到可靠说明，因此只按 Ruby 版 CLI 描述。
- `code_ownership` 与各公司的 HR/组织数据如何同步，没有公开实现细节。
- 包数量与被采纳度的行业分布没有公开数据。