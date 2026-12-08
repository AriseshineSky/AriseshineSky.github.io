# 11 · 清单：决策、切分、门禁、排错、评审

> 全部条目都能回溯到前 10 章的来源；标注「经验」的条目是归纳，不是出处原文。

## A. 该不该做

| ✅ 做 | ❌ 不做 |
| --- | --- |
| 代码库已经大到没人能全装脑子里 | 应用还是「数据库 + 表单」的瘦 CRUD |
| 已经有多个团队每天往同一个库提交 | 只有一个小组，跨边界碰撞还不是日常痛点 |
| 改 A 常常弄坏 B，且看不出为什么 | 说不清域叫什么、团队对模块划分没有共识 |
| 能说出域的候选名字（billing / orders / notifications…） | 真正的问题是没 owner、没评审、没测试 |
| 想要「以后能拆服务」的选择权，但今天不想付分布式成本 | 想通过上工具减轻人的问题 |

## B. 切分（五个问题，按顺序问）

1. 它会和谁**一起变**？（变更耦合，而不是命名相似）
2. **运行时谁必须有它**？（决定它在依赖图的层级：平台 / 业务 / 集成）
3. 如果把它抽走，**哪些调用会立刻断**？（真实入边，用 grep 或 `bin/packs list_top_violations` 数）
4. 它**拥有哪些表**？表名前缀是什么？别的模块有没有直接查？（逻辑所有权）
5. 它对外只暴露**一个入口**吗？（`Billing.charge` 这类，而不是五个内部类）

## C. 机制选择

| 你的处境 | 选 |
| --- | --- |
| 刚起步，想验证域名字是否合理 | 纯命名空间（零工具） |
| 巨大存量应用，短期不能搬目录 | packs + Packwerk（就地标注） |
| 某个缝要长期保住、未来可能提取 | 升级成 Rails Engine |
| 已经有 packs，想补 API 边界 | `packwerk-extensions` 的 privacy / visibility |
| 想让「方法参数里的耦合」可见 | Sorbet sig + Tapioca |
| 某块确有独立伸缩/故障域/合规需求 | 提取服务（Mode 2） |

## D. CI 门禁（最小可用集合）

```bash
# 1. 包系统健康：无环、包定义与目录一致（独立步骤）
bin/packwerk validate

# 2. 边界检查（可只查受影响的包）
bin/packwerk check --packages=components/billing,components/orders

# 3. 风格与包内布局
bundle exec rubocop

# 4. 类型（按包/目录分批推进）
bundle exec srb tc

# 5. 测试（按包跑，而不是随机分片）
bundle exec rspec packs/billing
```

| 检查项 | 通过判据 |
| --- | --- |
| strict 覆盖率 | 新包 100% 为 `enforce_dependencies: strict` |
| todo 趋势 | 本周新增违规数 = 0；总数单调下降 |
| 隐私 | 被广泛依赖的包已开 `enforce_privacy`（需 packwerk-extensions） |
| 归属 | 每个 `package.yml` 有 `metadata.stewards`，CODEOWNERS 覆盖全部包目录 |
| 跨模块外键 | 数据库 schema 中不存在跨模块 FK |

## E. 排错表

| 症状 | 常见原因 | 处理 |
| --- | --- | --- |
| 第一个包就报几百条违规 | 没把根包 `"."` 写进 `dependencies` | 补 `"."`；`ApplicationRecord` / `ApplicationController` 都在根包 |
| `check` 报 0 违规，但耦合明显 | 包没开 `enforce_dependencies`；或只跑了单包 `--packages=` | 跑全库 `check`；确认 `package.yml` 有 enforce |
| 把文件挪进 `packs/` 后类找不到 | 没接 autoload 路径 | 用 `packs-rails`，或 engine，或手写 `autoload_paths`/`eager_load_paths` |
| 违规数没变，但「耦合看起来消失了」 | 改成鸭子类型参数，绕过了静态检查 | 用 Sorbet sig 把类型写成常量；或接受这是有意的解耦 |
| `update-todo` 后 CI 绿了，问题依旧 | todo 机制的正常行为 | 开 strict；把 todo 增长当事故 |
| strict 开了但 CI 仍绿 | 只改了 `enforce_privacy` 而非 `enforce_dependencies`，或跑的是子集 | 核对档位与 CI 命令范围 |
| engine 内部常量能被宿主引用 | engine ≠ 常量私有 | 加 privacy checker；或明确「engine 只管结构」 |
| 迁移找不到 / 顺序不对 | engine 迁移未安装 | `bin/rails railties:install:migrations`，注意时间戳重写 |
| `isolate_namespace` 后表名不对 | 期望无前缀但开了隔离 | 用 `Billing.table_name_prefix` 覆盖，或不要隔离 |
| zeitwerk 报 `NameError` | 文件路径与常量不匹配 | 按路径命名（`billing/ledger.rb` → `Billing::Ledger`）；这是边界在正常工作 |
| CI 越来越慢 | 边界检查全库跑、测试随机分片 | 按包分片；`parallel: true`（默认）；本地开 `cache: true` |

## F. 评审十问（贴进 PR 模板）

1. 这次改动落在哪个包？跨了几个包？
2. 新增的跨包引用是必要的吗？是否应该提升到 `platform`？
3. 依赖方向是否与「谁拥有数据」一致？
4. 有没有直接查别的模块的表？
5. 公开入口是否仍然只有一个？是否新增了 `app/public` 里的东西？
6. 新包是否直接开了 `strict`？
7. `package_todo.yml` 是否被增加？（增加必须在 PR 里解释）
8. 是否引入了跨模块外键？
9. 模块间通信是否超过了需要的层级（方法调用 → 事件 → 异步）？
10. 这个包有 owner 吗？出问题找谁？

## G. 上线后每季度看一次

- strict 包占比；
- todo 违规总数与新增；
- 跨包引用 top 5；
- 单包测试时长与 CI 总时长；
- 新人的 onboarding 时间（模块化的原始目标之一，别只盯代码指标）。

## 本章缺口

- 所有阈值类判断（包多大、几个包、todo 多快清完）在公开来源里都没有数字；本章一律不给假数字。
- 各公司的 strict 覆盖率、CI 时长收益均未公开，因此「通过判据」一栏是工程判断，不是行业基准。