# 03 · Packwerk 3.4：它到底查什么，不查什么

> 对照 **packwerk 3.4.0**（2026-11-30 发布，`rubygems.org` 当天最新）。配置项与命令引用 [USAGE.md @ v3.4.0](https://github.com/Shopify/packwerk/blob/v3.4.0/USAGE.md)；设计取舍引用 [A Packwerk Retrospective](https://railsatscale.com/2024-01-26-a-packwerk-retrospective/)（2024-01-26）。资料访问日期 **2026-12-08**。

## 1. 一句话定位

Packwerk 是**静态分析工具**，和 RuboCop、Sorbet 同类：它解析 Ruby 源码里的常量引用，判断「这个引用是否违反了我在 `package.yml` 里声明的依赖图」。

它不是加载器、不是运行时沙箱、不是 linter 的替代品。USAGE 原文：**「Packwerk ships with dependency boundary checking only.」**（其他检查靠扩展 gem。）

## 2. 包（package）是什么

一个包 = **一个包含 autoload 代码的目录**，目录里有 `package.yml`。包名就是该目录相对项目根的路径。

选包的两条设计原则（USAGE 原文）：

- 有高功能内聚的代码放在一起；
- 包之间应相对松耦合。

`package.yml` 的元数据不校验，官方建议至少写清归属：

```yaml
# components/sales/package.yml
metadata:
  stewards:
    - "@Shopify/sales"
  slack_channels:
    - "#sales"
```

## 3. 配置项全表（`packwerk.yml`）

| key | 默认值 | 作用 |
| --- | --- | --- |
| `include` | `**/*.{rb,rake,erb}` | 参与解析的文件模式 |
| `exclude` | `{bin,node_modules,script,tmp,vendor}/**/*` | 排除的路径 |
| `associations_exclude` | 无 | 不参与 Active Record 关联检查的路径 |
| `package_paths` | `**/` | 去哪里找 `package.yml` |
| `custom_associations` | 无 | 自定义关联（给非标准 `has_many` 之类用） |
| `parallel` | `true` | 是否 fork 子进程并行解析 |
| `cache` | `false` | 是否缓存解析结果 |
| `cache_directory` | `tmp/cache/packwerk` | 缓存目录 |

两个容易被忽略的开关：**`parallel: true` 是默认开的**（CI 里大库靠它）；**`cache` 默认关**，本地反复跑才值得打开。

## 4. 三条命令与门禁位置

```bash
bin/packwerk init        # 生成 packwerk.yml + 根 package.yml
bin/packwerk validate    # 校验包系统本身：autoload 缓存、包定义、目录结构、依赖图无环
bin/packwerk check       # 查违规：新的 + 已经过期的
bin/packwerk update-todo # 把现有违规记进 package_todo.yml
```

官方建议：`validate` 放在**独立的 CI 步骤**里，和 `check` 分开。理由很实在——`check` 会因为 todo 文件的存在而「通过」，但包系统本身坏了（比如依赖图成环、某个 `package.yml` 指向不存在的目录）是另一类故障，不该被 todo 掩盖。

`check` 的两种收窄方式，语义**不同**，别用混：

- `bin/packwerk check components/foo` —— 按**目录**：所有子目录都算进来，跨过嵌套包边界；
- `bin/packwerk check --packages=components/foo` —— 按**包**：嵌套在它下面的包不会被检查。

这个差别在 CI 分片时很关键：按包分片才是「只检查这个包自己的引用」，按目录会把子包一起拖进来。

## 5. todo 机制：破产声明，不是解决方案

第一次在没有边界的库上跑 `check`，会得到成千上万条违规。Packwerk 的答案是 `update-todo`：把现有违规写进**引用方**的 `package_todo.yml`。

```yaml
# components/projects/package_todo.yml
components/products:
  "::Products::Product":
    violations:
      - dependency
    files:
      - components/projects/app/models/projects/project.rb
```

之后 `check` 对这段**没改过的代码**报「No offenses detected」。这是刻意设计：USAGE 明确写「新的依赖违规**永远不会**被硬阻断」。

真正把报告变成规则的是 **strict**：

```yaml
enforce_dependencies: strict   # 原来是 true
```

strict 之后，`update-todo` 不再为新违规追加条目，而是报错退出：

```
⚠️ `package_todo.yml` has been updated, but unlisted strict mode violations were not added.
```

**判断一个团队是在做模块化还是在做仪式，看它启用了几个 strict 包就够了。** 在 strict 之前，边界是「一条命令就能在赶工时绕过的约定 + 附带工具」。

## 6. 盲区：工具看不见的东西

这一节是 2024 年 Shopify 官方复盘的核心，也是所有「上了 Packwerk 却没变好」项目的病根。

| 盲区 | 具体表现 | 来源 |
| --- | --- | --- |
| 只看**常量引用** | 方法调用、对象传递完全不管。把 `Products::Product` 改成「接收一个鸭子类型的 product 参数」，耦合一模一样，违规消失 | README / 复盘 |
| 包的定义靠人拍 | 开发者按名字/语义分包，和运行时的真实耦合对不上 | 复盘 |
| 看不到动态常量 | `const_get`、字符串拼出来的常量名，静态分析无从得知 | 复盘 |
| 依赖 Zeitwerk 的 autoload 目录 | 不符合 Zeitwerk 约定的代码（非常规路径、显式 `require`）可能被漏掉 | 复盘 |
| 不检查 gem 内部 | 只要抽成 gem，违规自动「消失」——这既是逃生口，也是合法手段 | Stephan Hagemann，2025-08 |
| 不替你想怎么修 | 它只告诉你「这里违反了」，不给解法 | 复盘 |

复盘里那个最有价值的例子值得记住：一个叫「shop billing settings」的模型（含「这个 shop 是否欺诈」字段）因为名字里有 billing，被放进了 `billing` 包。但识别欺诈是**任何** shop 请求都要用的，不只是账单相关的请求。Shopify 的修法是不管名字语义，把它移到依赖图的最底层，让所有 controller 都能用。

**结论：pack 的边界要按「运行时会一起变化的东西」切，不要按名词切。**

## 7. 隐私检查已不在核心

- 2023-03-01 发布的 **v3.0.0 移除了 privacy 检查**。
- 移除原因（复盘原话）：`app/public` 目录破坏了 Rails 的目录约定（`app` 下面按「隐私级别」而不是「架构概念」分层），导致 `app/public` 里又长出 `controllers/`、`jobs/` 子目录；更根本的是，隐私检查把 Packwerk 变成了一个**API 设计工具** —— 开发者开始纠结「我的公开 API 该怎么设计」，而不是「我的依赖图对不对」。
- 现在这些检查住在 [`packwerk-extensions`](https://github.com/rubyatscale/packwerk-extensions)（0.4.0，2026-09-25）：privacy / visibility / folder_privacy / layer 四个 checker。

同时别忘了：**依赖关系和隐私是两回事**。A 依赖 B，那 A 用 B 的**公开** API 也不违规；A 不依赖 B，那 A 用 B 的公开 API 照样是违规。这条在复盘里被反复强调。

## 8. 版本史（用于判断资料新旧）

| 版本 | 日期 | 与本主题相关的变化 |
| --- | --- | --- |
| 3.0.0 | 2023-03-01 | 移除 privacy 检查（迁到 packwerk-extensions） |
| 3.1.0 | 2023-08-08 | — |
| 3.2.0 | 2024-02-16 | 与复盘同期 |
| 3.2.2 | 2024-11-11 | 新增 `associations_exclude`；修「前缀相同的包被误关联」 |
| 3.2.3 | 2025-05-29 | 依赖校验性能改进；支持排除常量路径 |
| 3.3.0 | 2026-05-06 | 丢 Ruby 3.1/3.2 支持；处理 Prism 弃用 |
| 3.3.1 | 2026-08-26 | 修 Prism 弃用告警污染 stderr |
| 3.4.0 | 2026-11-30 | ERB 解析从 `better_html` 换成 **Herb** |

写文章引用 Packwerk 行为时，2020–2022 年的博客（包括 Shopify 自己的两篇）都在描述 **2.x 时代**：有 `app/public`、有 `enforce_privacy`。照抄会写出过时结论。

## 9. 本章缺口

- Packwerk 在 Shopify 之外的规模上限（多少包、多少文件、CI 多久）没有公开基准。
- `bin/packwerk check` 在 3.4.0 的具体耗时没有官方数字；只有「`parallel: true` 默认开」「`cache: true` 可加速」这类定性说明。
- ERB 解析换成 Herb 后对 `<%graphql>` 这类自定义标签的行为是否变化，release note 未说明，需实测。