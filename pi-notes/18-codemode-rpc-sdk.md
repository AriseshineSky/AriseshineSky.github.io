# 18 · codemode / RPC / SDK：把流程脚本化

> 对照 `docs/codemode.md`、`docs/rpc.md`、`docs/sdk.md`、`examples/sdk/`、`examples/rpc-client.ts`。

三种"让 pi 不只是聊天"的方式，层层递进：

| 方式 | 谁在控制 | 适合 |
| --- | --- | --- |
| `codemode` 工具 | 模型写脚本，**在一次对话内**调用工具与非 LLM 模型 | 并行、过滤大输出、批量操作 |
| RPC | 外部程序通过 JSON-RPC 驱动一个 pi 会话 | 编辑器/IDE、服务端集成 |
| SDK | 你自己的 TypeScript 进程内嵌 pi | 高频短任务、需要精细控制 |

## 1. codemode：让模型写"编排脚本"而不是逐个调工具

打开方式：`defaultTools` 里加 `+codemode`（或 `-builtin:codemode` 关掉它），
`codemode.mode` 决定其他工具怎么呈现：

| 模式 | 行为 |
| --- | --- |
| `on`（默认） | 声明的工具仍直接可见，`codemode` 只列未声明的 |
| `only` | 所有工具收进 `codemode`，模型只能通过脚本调用 |

脚本环境是一个 **QuickJS 沙箱**：没有 Node、文件系统、网络、定时器；只有这些全局：

| 全局 | 用途 |
| --- | --- |
| `tools.<name>(args)` | 调用任何可用工具（`bash` 返回 `{output, exit_code, truncated, full_output_path…}`） |
| `text()` / `image()` / `return` | 产出结果（只有这些会进模型上下文） |
| `searchTools(query)` / `describeTool(name)` / `ALL_TOOLS` | 发现没列出来的工具（MCP 工具默认是 deferred） |
| `models` | 调非 LLM 模型（分类器、图像生成） |
| `store/load` | 跨脚本保存小 JSON |
| `console.log` | 输出到 `<console_output>` 块 |

第一行可以写选项（**必须在第一行**）：

```js
// @options: {"max_output_tokens": 2000, "timeout_ms": 60000}
const files = ["a.rb", "b.rb", "c.rb"];
const res = await Promise.allSettled(files.map(f => tools.read({ path: f })));
text(res.map((r, i) => `${files[i]}: ${r.status}`).join("\n"));
```

它真正解决的两个问题：

1. **并行**：`Promise.allSettled` 一次读 20 个文件，父上下文只看到摘要；
2. **过滤**：`bash` 的输出在脚本里是完整 1 MiB（不是模型看到的 2000 行/50 KB），
   可以自己 grep/统计后只回传结论。

要点与坑：

- 默认 `max_output_tokens` 10000；超了保留首尾、全文写临时文件并把路径回传；
- 工具调用是**真调用**，脚本失败前做过的修改不回滚；脚本结束时仍在跑的调用会被取消；
- `codemode.inlineBudget`（默认 3000 tokens）限制工具声明占用的描述预算，装很多 MCP server 时
  它决定"能不能一次列全"；
- 每进程同时存活的 worker 默认 2（`PI_CODEMODE_MAX_WORKERS`），每个脚本最多 256 MB。

## 2. RPC：把会话交给外部程序驱动

`docs/rpc.md` 定义的是 stdio 上的 JSON-RPC：外部进程（编辑器插件、聊天网关、自动化脚本）可以
创建会话、发 prompt、收流式事件、执行命令。`examples/rpc-client.ts` 是最小客户端，
`docs/rpc-commands.md` 是完整命令表，`docs/rpc-extension-ui.md` 讲扩展如何在 RPC 下提供 UI。

适合"替 pi 写一个前端"，或者"把 pi 接到已有的对话平台"（本机的 telegram 扩展就是这类思路的
进程内版本）。

## 3. SDK：进程内嵌，最细的控制

```typescript
import { createAgentSession } from "@earendil-works/pi-coding-agent";

const { session } = await createAgentSession();       // 用 cwd、已发现资源、已存设置
try {
  await session.prompt("这个仓库有哪些测试？");
  console.log(session.getLastAssistantText());
} finally {
  session.dispose();                                   // 必须调用：中止在跑的工作、断监听
}
```

关键点：

- `createAgentSession({ cwd, model, ... })` —— `cwd` 决定项目资源发现与内置工具的根路径，
  **不会**自动等于 `process.cwd()` 时请显式传；
- `SessionManager.inMemory()` 可以不落盘；`session.dispose()` 必须调用；
- `AgentSessionRuntime` 提供 `newSession()/switchSession()/fork()/importFromJsonl()`，适合做
  "会话管理界面"；替换会话后旧订阅需要重新绑定；
- SDK 嵌入时**不会**自动设置 `AI_AGENT=pi` / `PI_CODING_AGENT=true`（进程标记只在 CLI/RPC 入口设）；
- `examples/sdk/01…14` 是逐项示例（自定义模型、技能、工具、扩展、上下文文件、模板、认证、
  设置、会话、全控制、session runtime、codemode+MCP），照抄改比重读文档快。

## 4. 怎么选

| 需求 | 选择 |
| --- | --- |
| "把 20 个文件的检查并行跑掉，只回结论" | codemode |
| "每次 review 都自动跑一遍固定脚本" | codemode + prompt 模板 |
| "VS Code / Neovim 里点一下问 pi" | RPC（或 CLI integration 的子进程方式） |
| "我自己的服务里按需调一段 agent" | SDK |
| "定时任务/CI" | `pi -p`（打印模式）+ `--tools` 白名单，最省心 |

一句话：**codemode 解决"一次对话内的编排"，RPC/SDK 解决"pi 之外的程序怎么用它"。**

## 5. 练习

1. 用 codemode 写一个脚本：读 10 个文件、按大小排序、只回传前 3 个的文件名与行数。
   为什么这比让模型直接调 10 次 `read` 省上下文？
2. `codemode.mode: "only"` 会改变哪一方的行为——模型的工具列表，还是脚本的调用能力？
3. 用 SDK 起一个会话，要求"不写会话文件、只用只读工具"，写出关键参数。
