# 15 · Sub-agent 设计：强模型规划、便宜模型执行

> 对照官方 `examples/extensions/subagent/`（README + `index.ts`）与本机的 `worker` 扩展、
> `agents/*.md`、`worker-settings.json`。

"让强模型做 plan、便宜模型干活"——**可以自动化**，但先要分清自动化的层级。混用层级是这类
设计最常见的失败原因：有人把"请求级路由"当成"子 agent"，结果上下文没隔离、成本也没降下来。

## 1. 四个层级（先选层，再写配置）

| 层级 | 机制 | 隔离 | 配置成本 | 适用 |
| --- | --- | --- | --- | --- |
| L1 手动 | `/fork` 或 `/clone` + `/model` 切模型 | 会话级 | 0 | 偶尔一次、探索性任务 |
| L2 半自动 | prompt 模板 + `/命令`，模板里写清"谁规划、谁执行" | 依赖执行方式 | 1 个 md 文件 | 固定套路、团队共享 |
| L3 全自动 | 扩展注册 `worker`/`subagent` 工具，主模型自主委派 | **完全隔离**（独立会话/进程） | 一个扩展 + 配置 | 日常主力，本文重点 |
| L4 请求级路由 | 虚拟模型（`pi.registerVirtualModel`） | 无 | 一个扩展 | 单会话内按代价/难度分流 |

L4 很诱人但**不是子 agent**：它只是把"这一次请求"交给另一个真实模型，上下文、工具、会话都
共享。想做"规划与执行分离"，必须走 L3。

## 2. L3 的两种实现形态

| | 子进程 `pi`（官方 subagent 示例） | 进程内（SDK `createAgentSession`） |
| --- | --- | --- |
| 隔离性 | 完整：独立进程、cwd、工具集、模型 | 中：共享进程资源，需自己管生命周期 |
| 启动开销 | 每任务一次进程启动（毫秒~百毫秒级） | 无 |
| 中止 | Ctrl+C 传播到子进程 | 需自己 abort |
| 适合 | 日常委派、并发多任务 | 嵌进服务/编辑器、高频短任务 |

官方示例（`examples/extensions/subagent/`）的关键事实：

- 每个子 agent 是**独立 `pi` 进程**，用 `--model` 指定模型（`agent.model ?? dispatchDefaults.model`）；
- 上下文窗口隔离，父会话只收到"最终结果 + 用量"（turns/tokens/cost/上下文占用）；
- 支持并行流式：多个子任务同时跑，各自实时输出；
- 中断会杀掉子进程，不留后台孤儿；
- 子 agent 定义在 `agents/*.md`（front matter：`name`、`description`、`tools`，可选 `model`）；
- **默认只加载用户级 `~/.pi/agent/agents`**；项目级 `.pi/agents` 要显式 `agentScope: "both"`
  且需要 trust/确认——因为仓库里的 agent 定义就是"能指挥模型跑 bash 的提示词"。

## 3. 参考配置：强模型 plan、便宜模型干活

三份 agent 定义，外加两条工作流模板，就是最小可用方案。

```markdown
<!-- ~/.pi/agent/agents/planner.md -->
---
name: planner
description: Creates implementation plans without writing code
tools: read, grep, find, ls
model: anthropic/claude-opus-4-5        # 强模型，只读工具
---
You are a planner. Produce a concrete plan: files to touch, exact changes,
edge cases, rollback. Do NOT edit files. Output: ## Goal / ## Files / ## Steps / ## Risks
```

```markdown
<!-- ~/.pi/agent/agents/worker.md -->
---
name: worker
description: Implements a given plan, runs tests, reports diffs
tools: read, bash, edit, write
model: qwen-token-plan/deepseek-v4.1-flash-1017   # 便宜模型
---
Implement the plan you are given. Run the listed verification commands.
Report: changed files, test output, anything you could not do.
Never expand scope beyond the plan; if the plan is wrong, say so and stop.
```

```markdown
<!-- ~/.pi/agent/agents/reviewer.md -->
---
name: reviewer
description: Reviews a diff for correctness, security, maintainability
tools: read, grep, find, ls, bash
model: anthropic/claude-sonnet-4-5     # 中间档：review 比写代码更需要判断力
---
Review the diff. Find correctness and security problems first, style last.
Cite file:line. Do not fix anything.
```

两条工作流模板（放 `~/.pi/agent/prompts/`，用 `/` 调用）：

```markdown
<!-- /implement-and-review：scout → plan → implement → review → fix -->
1. 用 scout agent 收集相关文件与现有约定，输出不超过 40 行
2. 用 planner 产出计划（不许写文件）
3. 用 worker 按计划实现，跑文档里给出的验证命令
4. 用 reviewer 审 diff；只接受"有证据"的反驳
5. 把 review 的 blocker 交回 worker 修，最多两轮
```

```markdown
<!-- /scout-and-plan：只侦察与规划，不动代码 -->
用 scout 找出相关代码与约束，再用 planner 给出计划。不要修改任何文件。
```

**成本结构**：plan 与 review 各一次（强模型），执行是 N 次（便宜模型）。任务越长、执行轮数越多，
这个结构越省钱；反过来，一个 5 分钟的小改动用这套编排可能比直接做还贵。

## 4. 本机 `worker` 扩展：预设式配置

比"每个 agent 一个 model"更工程化的做法是**预设**：`worker-settings.json`

```json
{
  "fast":   { "model": "qwen-token-plan/deepseek-v4.1-flash-1017", "thinking": "low" },
  "normal": { "model": "qwen-token-plan/deepseek-v4.1-flash-1017", "thinking": "high" },
  "deep":   { "model": "qwen-token-plan/qwen4-max",              "thinking": "xhigh" },
  "maxConcurrentWorkers": 3,
  "automaticDelegationEnabled": true,
  "defaultTimeoutMs": 1800000,
  "maxOutputBytes": 131072
}
```

几个设计点值得抄：

| 字段 | 作用 | 为什么重要 |
| --- | --- | --- |
| `preset.model` + `thinking` | 按任务难度选模型与思考档 | 便宜模型 + `low` 做明确的小任务；`deep` 才上大模型 |
| `automaticDelegationEnabled` | 主模型可以**自主**委派，不必等用户批准 | 这就是"自动"的开关 |
| `maxConcurrentWorkers` | 并发上限 | 防止一次任务把 20 个 worker 拉起来 |
| `defaultTimeoutMs` | 单个 worker 超时 | 便宜模型更容易"绕圈"，超时必须兜底 |
| `maxOutputBytes` | 回传给主模型的结果上限 | 子 agent 的完整日志不该灌回父上下文 |

它还做了两件"护栏"：

1. **thinking 自动降级**：请求的档位模型不支持时，按 `thinkingLevelMap` 取最接近的并给出提示
   （不会因为多写了 `xhigh` 就整个任务失败）；
2. **worker 不得再派 worker**，失败任务回主 agent 处理、不自动重试——避免"委派链"把成本和
   延迟放大到不可控。

## 5. 什么时候真的值得委派

委派不是免费的：每次多一份 system prompt、一份工具声明、一次独立 exploration。判断标准：

| 值得 | 不值得 |
| --- | --- |
| 任务可外部验证（跑测试、比 diff、查日志） | 验收靠"感觉对" |
| 文件边界清晰（改 2–5 个文件） | 要跨半个仓库改接口 |
| 需要现场探索（搜代码、读文档） | 上下文已在父会话里，回传反而丢信息 |
| 可并行（互不重叠的模块） | 强顺序依赖、频繁来回 |
| 父上下文已经很长 | 任务本身 3 分钟能做完 |

一句话：**委派适合"边界清晰 + 可验证"的任务，不适合"需要全局判断"的任务。**

## 6. 失败模式与护栏

| 失败 | 表现 | 护栏 |
| --- | --- | --- |
| plan 漂移 | worker 顺手重构了计划外的东西 | worker 提示里写死"不得扩大范围"；review 只看 diff |
| 便宜模型能力不足 | 反复改同一处、测试不过 | 设 `maxRetries`/超时；连续两次失败升级到 `deep` 或回主 agent |
| 并发写冲突 | 两个 worker 改同一文件 | 按文件边界切分；`maxConcurrentWorkers` 限流；串行化共享文件 |
| 结果灌爆父上下文 | 子 agent 输出几千行日志 | `maxOutputBytes` + 要求"只回结论与证据" |
| 静默失败 | 子 agent 说"已完成"，其实没跑测试 | 强制回传命令与退出码；父会话必须自己复核 |

**验收必须是外部的**：测试命令、lint、`git diff --stat`、复杂度/性能数字。模型自评不作数——
这也是"强模型规划、便宜模型执行"能成立的前提：**质量靠验收，而不是靠执行者的模型档位。**

## 7. 一条可直接跑的落地流程

```bash
# 1) 装官方的 subagent 示例（或用自己的 worker 扩展）
mkdir -p ~/.pi/agent/extensions/subagent
ln -sf "$PI_DIR/examples/extensions/subagent/index.ts" ~/.pi/agent/extensions/subagent/index.ts
ln -sf "$PI_DIR/examples/extensions/subagent/agents.ts" ~/.pi/agent/extensions/subagent/agents.ts
cp -r "$PI_DIR/examples/extensions/subagent/agents/"*.md ~/.pi/agent/agents/
cp -r "$PI_DIR/examples/extensions/subagent/prompts/"*.md ~/.pi/agent/prompts/

# 2) 改 agents/*.md 里的 model：planner/reviewer 用强模型，worker 用便宜模型
# 3) 重启或 /reload，然后：
/scout-and-plan 把 User 模型的回调改成异步，给出计划
/implement-and-review 按上面的计划实施
```

L1 版本（不装任何东西）也能做同样的事：

```text
/model anthropic/claude-opus-4-5
请给出实现计划，不要改文件                        ← 得到 plan
/fork                                              ← 从当前点分叉
/model qwen-token-plan/deepseek-v4.1-flash-1017
按上面的计划实施，跑测试，报告 diff                ← 便宜模型执行
/fork 之外的另一个分支：
/model anthropic/claude-sonnet-4-5
审一下这个 diff                                    ← 强模型 review
```

## 8. 练习

1. 你的任务是"给 12 个 controller 统一加一个 before_action"。哪些部分适合并行 worker，
   哪些必须串行？用文件边界画出切分。
2. 为什么"便宜模型执行"需要配合"强模型 review"？如果只保留前者会发生什么？
3. `automaticDelegationEnabled: false` 时，`worker` 工具还能用吗？这和"自动"差在哪一步？
