# 20 · Worker 编排：我这份配置是怎么搭起来的

> 这一篇讲**本机实际在跑的那套 worker 编排**：`skills/worker-orchestration/SKILL.md`（策略）+
> `extensions/worker/`（实现，2400 行 TS）+ `worker-settings.json`（参数）+ `agents/worker.md`
> （Worker 的 system prompt）。行号/字段名以本机安装为准（pi 1.8.0）。

先给一张"谁负责什么"的图——这决定了你改哪一层：

```text
主 Agent（贵模型）
  │  判断：要不要委派、分几个任务、每档走哪个 preset
  │  ← 依据：SKILL.md（策略约定，模型读的）
  ▼
worker 工具（extension，进程内的"调度器"）
  │  校验参数 → 选模型/思考档 → 冲突判定 → 并发排队
  ▼
pi 子进程（每个任务一个，独立上下文）
  │  --model <preset.model> --thinking <preset.thinking>
  │  --append-system-prompt agents/worker.md
  │  env: PI_WORKER_DEPTH=1 + PI_WORKER_MODE/CWD/ALLOWED_PATHS
  ▼
写保护 guard（子进程内，tool_call 钩子）
  │  edit/write 的路径必须落在 allowedPaths 内
  ▼
主 Agent 验收（diff / 测试 / 证据）
```

**策略（skill）与机制（extension）刻意分开**：技能文件是给主模型看的行为约定，可以被你随意改写；
扩展是硬约束（路径、并发、模型），改它需要动 TypeScript。

## 1. 工具契约：一次调用能说什么

`worker` 工具的参数（`index.ts` 的 `TaskSchema`/`InputSchema`）：

| 字段 | 类型 | 作用 |
| --- | --- | --- |
| `mode` | `scout` / `implement` / `test` / `review` / `fix` | 前两个**只读**，后三个可写 |
| `objective` | 必填 | 只写"把这个功能做好"不合格 |
| `preset` | `auto` / `fast` / `normal` / `deep` | 缺省按配置解析 |
| `model` / `thinking` | 可选 | 仅用于"用户显式要求某个非默认模型"的覆盖 |
| `context` | 可选 | Worker 看不到主会话，必须自包含 |
| `relevantFiles` | 可选 | 只是**读提示**，可以是绝对路径、cwd 外路径、glob；**不授予写权限** |
| `allowedPaths` | 写模式必填 | cwd 下的相对路径或 glob |
| `forbiddenPaths` | 可选 | 优先于 allowedPaths 命中 |
| `acceptanceCriteria` | 可选 | 必须能被 diff/编译/测试/代码证据判定 |
| `verificationCommands` | 可选 | Worker 要真的执行并回报退出码 |
| `outputRequirements` | 可选 | 约束回传格式（例如只回结论与证据） |
| `cwd` | 可选 | cwd 下的相对子目录；绝对路径/越界直接拒绝 |
| `tasks[]` | 1–12 个 | 批量并行；与单任务 `task` 二选一 |
| `manual` | 可选 | `automaticDelegationEnabled=false` 时的显式放行 |

## 2. 路由：为什么只有 Fast / Normal / Deep

先澄清一个常见误解：**`max` 不是任务档位，而是 thinking 档位**。

```ts
// config.ts
export const PRESETS = ["auto", "fast", "normal", "deep"] as const;
export const RESOLVED_PRESETS = ["fast", "normal", "deep"] as const;   // auto 不在其中
export const THINKING_LEVELS = ["low", "medium", "high", "xhigh", "max"] as const;
```

所以工具描述里那句"Deep is the highest automatic task-complexity level (there is no Max tier)"
就是这个意思：**任务复杂度只有三档**，`max` 只是思考预算的一档（而且大多数模型并不支持）。

三档的判定标准写在 SKILL.md 里，摘成表：

| 档 | 判定 | 典型任务 |
| --- | --- | --- |
| **Fast** | 目标明确、范围小、失败易检测、成本低 | 找符号、短调用链、CSS/文案、明确类型错误、机械修改、既有测试、**自动追加的常规 review** |
| **Normal** | 日常默认；拿不准就选它 | 普通功能、常规 Bug、多文件、API、单元/集成测试、普通重构 |
| **Deep** | 跨模块/服务/语言、根因不明、并发与缓存一致性、生命周期、大范围回归、Normal 已失败 | 疑难 Bug、架构级改动、重要 review |

**"文件多"不等于 Deep**——这条很容易被误用，文件多但边界清晰仍然走 Normal。

本机 `worker-settings.json`：

```json
{
  "fast":   { "model": "qwen-token-plan/deepseek-v4.1-flash-1017", "thinking": "low" },
  "normal": { "model": "qwen-token-plan/deepseek-v4.1-flash-1017", "thinking": "high" },
  "deep":   { "model": "qwen-token-plan/qwen4-max",               "thinking": "xhigh" },
  "maxConcurrentWorkers": 3,
  "automaticDelegationEnabled": true,
  "defaultTimeoutMs": 1800000,
  "maxOutputBytes": 131072
}
```

加载时的硬性规整（`validateConfig`）：并发夹到 1–16、超时 1 s–1 h、输出 8 KiB–1 MiB；`version: 2`；
旧的 `maxAutomaticRetries` 字段**被删除**（这个扩展没有自动重试）。代码默认值是
`900_000 / 65_536`，本机把超时调到 30 min、输出调到 128 KiB。

**thinking 会按模型自动降级**（`clampThinking`）：取"≤ 请求档位里最高的受支持档"，都不支持就取最低，
并在结果的 `routeReason` 里注明。SKILL.md 里还记了各模型的真实档位（例如 `deepseek-v4.1-flash`
只有 low/high/max，`medium` 会降到 low；`qwen4-max` 没有 medium）——**这份表才是"为什么路由结果
和我写的不一样"的答案**。

**`model` 覆盖是受控的**：只有用户明确点名了某个非默认模型（如 Claude/GPT/Grok）才允许写
`task.model`；否则一律走 preset，避免主模型"随手升级"把成本打爆。

## 3. 执行：每个任务一个极简 pi 子进程

`process.ts` 里的真实命令（关键部分）：

```text
pi --mode json --print --no-session --no-skills --no-context-files \
   --model <preset.model> --thinking <clamped.thinking> \
   --append-system-prompt <agents/worker.md 的路径> \
   "<拼好的任务 prompt>"
```

这几个 flag 就是"隔离"的全部秘密：

| flag | 作用 |
| --- | --- |
| `--no-session` | 不落会话历史，子任务不污染 `sessions/` |
| `--no-skills` / `--no-context-files` | 不加载技能与 `AGENTS.md`，避免子 agent 被主项目的长上下文带偏 |
| `--append-system-prompt` | 用 `agents/worker.md` 约束行为（模式纪律、禁止部署/提交/迁库等） |
| `env.PI_WORKER_DEPTH=1` | **嵌套熔断**：worker 进程里不再注册 `worker` 工具 → 不可能"worker 再生 worker" |

并发由 `acquireSlot(limit, signal, timeout)` 控制：最多 `maxConcurrentWorkers` 个同时跑，其余排队；
排队超时、任务超时、输出超限都会走 `terminate()`——先 `SIGTERM` 整个进程组，再 `SIGKILL` 兜底。
父会话中断（Ctrl+C）会顺着 signal 杀掉子进程，不留孤儿。

## 4. 写保护：三个关卡，缺一不可

1. **契约关卡**：写模式（`implement`/`test`/`fix`）如果 `allowedPaths` 为空，直接抛错
   （`loadWorkerWritePolicy` 里 `if (WRITE_MODES.has(mode) && allowedPaths.length === 0) throw`）。
2. **路径关卡**（`guard.ts`）：子进程里的 `tool_call` 钩子拦截 `edit`/`write`：
   - `path.resolve(cwd, p)` 必须仍在 cwd 内；
   - 取**最长存在祖先**做 `realpath`，再判一次——防"符号链接逃逸"；
   - 命中 `forbiddenPaths` 直接拒；
   - 不在 `allowedPaths` 内直接拒；
   - 只读模式（`scout`/`review`）**任何** `edit`/`write` 都拒。
3. **验收关卡**：主 Agent 看 `changed_files` 与真实 diff（下一节）。

注意 `relevantFiles` 和 `allowedPaths` 是**两套语义**：前者可以指向 cwd 外（只读提示），后者只能是
cwd 下的相对路径/glob（写权限）。把它们混用是这套配置最常见的误用。

## 5. 并行：冲突判定是"证不出来独立就当冲突"

批量调用的调度在 `security.ts`：`workerTasksConflict()` + `mapWithConflicts()`。规则可以背下来：

| 组合 | 结论 | 理由 |
| --- | --- | --- |
| 只读 + 只读 | **可并行** | 都不写 |
| 只读 + 写 | **冲突，串行** | 只读任务没有完整声明"读集"，无法证明不打架 |
| 写 + 写 | 看声明范围 | `declaredWriteBoundary` 求各自范围，重叠则串行 |
| 任何一个用**根级/不支持的 glob** | **冲突** | "unknown 与一切写冲突"的保守规则 |
| 祖先 / 后代路径 | **冲突** | 改父目录节点可能影响子路径 |
| 显式目录子树重叠 | **冲突** | 例如两个任务都写 `app/models/**` |
| 不同 `task.cwd` 但规范化后重叠 | **冲突** | 先 `realpath` 再比 |
| 悬空符号链接 / 解析失败 | **冲突** | 证不出独立 |

两个语义细节：

- **不带 glob 的路径即使当前是目录，也只表示那一个精确路径**；要声明"整个子树"必须写 `dir/**`——
  这与写保护 guard 的匹配语义一致；
- 冲突真的发生时，`changed_files` 会被裁剪到该任务声明的规范范围（防止把兄弟任务的改动算到自己头上），
  但 `observed_changed_files` 永远保留 Git 快照看到的完整列表，`risks` 里会写明"共享 worktree 下
  范围外变化的来源无法确定"。**主 Agent 仍必须检查整批的真实 diff。**

想真正并行写同一棵树，正确做法是**主 Agent 自己给每个任务建独立 git worktree**，而不是指望调度器
猜出独立性。

## 6. 审阅与验收：三档流程 + 六项检查

SKILL.md 规定的流程：

```text
小任务 / 普通任务：  Worker → 主 Agent 验收
困难任务：          实现 Worker → 独立 Deep Review Worker → Fix Worker → 主 Agent 验收
功能完成后的常规 review（非用户明确要求）：preset: fast（不升级、也没有 Max 档）
```

Review 的 finding 必须带全字段：`severity / file / location / problem / evidence / impact /
recommendation / confidence`。**只修主 Agent 已确认的问题**——否则 fix worker 会顺手重构。

主 Agent 验收清单（照抄 SKILL.md，逐条都要有证据）：

1. 实际 Git diff 与修改范围；
2. 用户原有未提交修改是否被保留；
3. 测试与验证命令是否**真的执行**；
4. 每条验收条件是否有证据；
5. 是否有 blocker、越界写入、模型降级、未解析输出；
6. 是否需要定向返工或独立 review。

判死的规则：任何 `blocked`、`failed`、模型降级、越界文件、实际模型与声明不符，都**不能**验收为成功。
失败任务直接回主 Agent 处理，**不自动重试**（`maxAutomaticRetries` 已被删掉就是为此）。

## 7. 一次真实调用长什么样

```json
{
  "tasks": [
    {
      "mode": "scout",
      "preset": "deep",
      "objective": "找出 User 模型的回调链，给出涉及文件与行号、接口约定、修改顺序、风险与验收命令",
      "context": "用户要求把 before_save 改到 after_commit；Rails 8.1.3；测试在 spec/models/user_spec.rb",
      "relevantFiles": ["app/models/user.rb", "spec/models/user_spec.rb"],
      "outputRequirements": ["只回结论与证据，不回完整文件", "≤60 行"]
    },
    {
      "mode": "implement",
      "preset": "normal",
      "objective": "按上一步计划逐条实施：①把 before_save 改为 after_commit ②补 3 条 spec ③跑指定测试",
      "allowedPaths": ["app/models/user.rb", "spec/models/user_spec.rb"],
      "forbiddenPaths": ["db/migrate/**", "config/**"],
      "acceptanceCriteria": ["user_spec 全绿", "无 db/migrate 改动", "diff 只涉及两个允许文件"],
      "verificationCommands": ["bin/rspec spec/models/user_spec.rb"]
    }
  ],
  "manual": false
}
```

时序：`scout`（Deep，只读，贵但只跑一次）→ 主 Agent 核对计划 → `implement`（Normal，便宜，可写）
→ 主 Agent 看 diff/测试 → 需要时 `review`（fast 常规 / deep 重要）→ `fix`。

批量里"读 + 写"混着发会怎样？**读任务和写任务被判冲突，自动串行**——这不是 bug，是刻意保守。

## 8. 调参与最常见的六个错误

| 参数 | 代码默认 | 本机 | 建议 |
| --- | --- | --- | --- |
| `maxConcurrentWorkers` | 3 | 3 | 4–6 只适合纯只读批；写任务多了收益递减 |
| `defaultTimeoutMs` | 900000（15 min） | 1800000（30 min） | 便宜模型容易绕圈，别关超时 |
| `maxOutputBytes` | 65536 | 131072 | 越大越容易灌爆主上下文，靠 `outputRequirements` 约束更有效 |
| `automaticDelegationEnabled` | true | true | 想"每步都自己确认"就设 false，主 Agent 必须传 `manual: true` |

常见错误：

1. **只写 `objective`**：没有验收条件 → 无法判成功，最后变成"模型说完成了"。
2. **`allowedPaths` 写绝对路径或 `..`**：guard 直接拒；它只接受 cwd 下相对路径/glob。
3. **把 `max` 当任务档位**：`preset` 只有 fast/normal/deep。
4. **读任务和写任务一起批**：必然串行，白等。
5. **glob 写成 `*` 或根级**：被判 unknown，与所有写任务冲突。
6. **指望 worker 再派 worker**：`PI_WORKER_DEPTH=1` 之后 `worker` 工具根本不存在。

## 9. 练习

1. 三个任务要改 `app/a.rb`、`app/b.rb`、`app/models/**`，并发上限 3。写出实际会被并行执行的数量，并说明原因。
2. 为什么"只读任务 + 写任务"被判冲突，而"两个只读任务"可以并行？这和 `relevantFiles` 的语义有什么关系？
3. 把 `fast` 的 thinking 从 `low` 改成 `max`，实际会发生什么？`routeReason` 会怎么写？
