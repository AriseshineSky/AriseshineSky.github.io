# 12 · 配置全景：目录、settings.json 与环境变量

> 对照 pi **1.8.0** 的 `docs/configuration.md`、`docs/settings.md`、`docs/environment-variables.md`。
> 本篇只讲"文件放哪、字段叫什么、什么时候生效"——这是后面所有进阶用法的地基。

pi 的配置只有三层，但每层的**加载时机**不同，搞错就会遇到"改了没生效"：

| 层 | 位置 | 何时加载 | 谁能覆盖 |
| --- | --- | --- | --- |
| 用户级 | `<agent-dir>/`（默认 `~/.pi/agent`） | 总是 | 项目级覆盖标量，资源列表**合并** |
| 项目级 | `<cwd>/.pi/` | **项目 trust 通过之后** | 覆盖用户级标量 |
| 上下文文件 | `AGENTS.md` / `CLAUDE.md`（agent-dir、cwd、父目录链） | **不需要 trust** | `AGENTS.override.md` 同目录替换 |

例外只有一个：`sessionDir` 在解析 trust 之前就读，否则找不到会话。

## 1. 目录职责表

```text
~/.pi/agent/                 ← <agent-dir>，可用 PI_CODING_AGENT_DIR 或 --agent-dir 改
├── settings.json            偏好、默认模型、资源路径、包声明
├── keybindings.json         按键
├── mcp.json                 全局 MCP server
├── models.json              自定义 provider / 模型 / 模型覆盖
├── auth.json                保存的 API key 与 OAuth（0600，别提交）
├── AGENTS.md                <agent-dir> 级指令（AGENTS.override.md / CLAUDE.md 同义）
├── SYSTEM.md                替换内置 system prompt
├── APPEND_SYSTEM.md         追加到内置 system prompt
├── extensions/              扩展（TypeScript）
├── skills/                  技能（SKILL.md + 资源）
├── prompts/                 prompt 模板（`/name` 命令）
├── themes/                  主题 JSON
├── sessions/                会话 JSONL
└── agents/                  子 agent 定义（本机有）
```

项目侧同名，换成 `<cwd>/.pi/`（`settings.json` / `mcp.json` / `SYSTEM.md` / `APPEND_SYSTEM.md` /
`extensions/` / `skills/` / `prompts/` / `themes/`）。`SYSTEM.md` 与 `APPEND_SYSTEM.md`
**不是合并**：trusted 项目文件优先，同名只取一份。

## 2. settings.json：按用途分组记

完整字段见 `docs/settings.md`，日常只需要记住这几组（都是在某个命名空间下的对象）：

| 组 | 关键字段 | 用途 |
| --- | --- | --- |
| 模型与思考 | `defaultProvider` / `defaultModel` / `defaultThinkingLevel` / `modelThinkingLevels` / `thinkingBudgets` / `enabledModels` | 启动默认值；`enabledModels` 决定 `/model` 循环里出现哪些 |
| 交互 | `steeringMode` / `followUpMode` / `doubleEscapeAction` / `treeFilterMode` / `externalEditor` | 队列消息的投递方式、`/tree` 初始过滤 |
| 工具 | `defaultTools` / `codemode.mode` / `codemode.inlineBudget` | 启动时启用哪些工具 |
| 会话 | `sessionDir` / `sessionShareDestination` | 会话存哪、`/share` 走 gist 还是 Radius |
| 压缩 | `compaction.enabled` / `reserveTokens` / `keepRecentTokens` / `compaction.modelOverrides` | 上下文压缩的触发与保留量 |
| 终端 | `theme` / `tuiMode` / `quietStartup` / `terminal.*` / `markdown.mermaid` | 显示相关 |
| 网络 | `transport` / `httpProxy` / `retry.*` | 代理、重试、超时 |
| Shell | `shellPath` / `shellCommandPrefix` / `npmCommand` / `selfUpdateCommand` | 子进程行为 |
| 资源 | `packages` / `extensions` / `skills` / `prompts` / `themes` / `enableSkillCommands` | 加载哪些资源 |
| 提示 | `notices.cacheMisses` / `notices.compactionCosts` / `cacheWarming` | 成本相关提醒 |

两个"只能写在用户级"的字段：`defaultProjectTrust`、`httpProxy`、`selfUpdateCommand`——写在项目
`.pi/settings.json` 里会被忽略（这是安全设计，避免仓库替你决定信任策略）。

## 3. `defaultTools` 的三种写法

这是最容易写错、但收益最直接的一个字段：

```json
{ "defaultTools": ["read", "bash", "edit", "write"] }        // 平铺名：整体替换默认值
{ "defaultTools": ["+codemode"] }                            // 只加：在继承选择上加一个
{ "defaultTools": ["-bash", "+powershell", "+grep"] }        // 只减/加：改继承选择
```

语义要点：

- 一份列表里**同时**有平铺名和 `+/-` 时，平铺名先定基线，再按顺序应用 `+/-`；
- 项目设置叠加在用户设置之上：项目里只写 `+/-` 就是"改用户的"，写平铺名就是"整体替换"；
- `/reload` 只会**启用**新加进 `defaultTools` 的工具，不会禁用被移除的、也不会重新启用你手动关掉的；
- `--tools`（平铺名）、`--no-tools`、`--no-builtin-tools` 会覆盖这个设置；
- 空数组 `[]` 关掉全部**内置**工具（扩展/SDK 工具不受影响）。

## 4. 资源数组的通配语法

`packages` / `extensions` / `skills` / `prompts` / `themes` 都支持路径与通配：

```json
{
  "skills": ["~/.pi/agent/skills/*", "!~/.pi/agent/skills/archived-*", "+./one-exact-dir", "-./skip-me"]
}
```

`!pattern` 排除、`+path` 精确包含、`-path` 精确排除；用户级与项目级的列表**累加**，不是覆盖。
内置扩展有名字：`builtin:mcp`、`builtin:llama.cpp`、`builtin:codemode`、`builtin:tool-search`，
可以用 `-builtin:mcp` 关掉一个。

## 5. 环境变量：三类，别混

| 类别 | 例子 | 说明 |
| --- | --- | --- |
| pi 自身配置 | `PI_CODING_AGENT_DIR`、`PI_CODING_AGENT_SESSION_DIR`、`PI_OFFLINE`、`PI_SKIP_VERSION_CHECK`、`PI_CODEMODE_MAX_WORKERS`、`PI_CACHE_RETENTION` | 进程级行为 |
| 进程标记 | `AI_AGENT=pi`、`PI_CODING_AGENT=true` | 让子进程知道"我在 pi 里"；SDK 嵌入时不自动设 |
| shell 工具会话变量 | `PI_SESSION_ID`、`PI_SESSION_FILE`、`PI_PROVIDER`、`PI_MODEL`、`PI_REASONING_LEVEL` | 只注入 `bash`/`powershell` 工具，**不注入**你手敲的 `!` 命令 |

第三类特别实用——让脚本知道自己跑在哪个模型/会话里：

```bash
printf '%s/%s\n' "$PI_PROVIDER" "$PI_MODEL"        # 别从 system prompt 里猜
printf 'reasoning=%s session=%s\n' "$PI_REASONING_LEVEL" "$PI_SESSION_ID"
[ -n "$PI_SESSION_FILE" ] && tail -n 1 "$PI_SESSION_FILE"
```

## 6. 本机实例（脱敏）

```json
{
  "defaultProvider": "qwen-token-plan",
  "defaultModel": "deepseek-v4.1-flash-1017",
  "defaultThinkingLevel": "high",
  "compaction": { "enabled": true, "reserveTokens": 16384, "keepRecentTokens": 20000 },
  "retry": { "enabled": true, "maxRetries": 3, "baseDelayMs": 2000 },
  "defaultTools": ["+codemode"],
  "defaultProjectTrust": "ask",
  "enableSkillCommands": true,
  "packages": ["git:github.com/otahontas/pi-coding-agent-catppuccin"],
  "tuiMode": "regular",
  "theme": "catppuccin-mocha"
}
```

读法：`+codemode` 表示"内置四件套之外再加一个 codemode"；`theme` 来自装的主题包；
`defaultProjectTrust: "ask"` 表示进新仓库会问一次是否信任（trust 之后才会读 `.pi/`）。

## 7. 四个"改了没生效"的坑

1. **手动改完文件忘了 `/reload`。** settings / keybindings / resources / 指令文件都需要它。
2. **把项目级当用户级写。** `defaultProjectTrust`、`httpProxy`、`selfUpdateCommand` 只在 agent-dir 生效。
3. **资源列表以为是覆盖。** 用户级 + 项目级是**累加**；想让项目"只用自己那套"，用 `-` 排除用户级的项。
4. **trust 没通过就找不到 `.pi/`。** `defaultProjectTrust` 设 `never` 时项目配置永远不加载，
   `.pi/` 里的 skills/prompts 自然"不存在"。

## 8. 练习

1. 让 pi 在任何仓库启动时都带 `codemode`，但**不**带 `write`——写出 `defaultTools`，
   并说明为什么不能只写 `["+codemode"]`。
2. 只用环境变量启动一个"离线、不改配置"的实例：需要哪几个变量？怎么验证它真的没联网？
3. 在某个仓库里只想启用项目自己的 2 个技能，不要用户级的 17 个——`skills` 数组怎么写？
