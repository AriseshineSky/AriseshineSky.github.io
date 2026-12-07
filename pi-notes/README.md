# Pi 高效使用学习笔记

以 [pi 官方文档](https://github.com/earendil-works/pi)（README + `docs/`）为纲，面向「已能完成基本 coding、想系统掌握官方推荐用法」的用户整理的学习路线。配套导读博文与导航页见站点「[Pi 学习笔记](/learning/pi/)」。

## 目录

| 章节 | 主题 | 一句话 |
|------|------|--------|
| [01-overview.md](01-overview.md) | 设计哲学与心智模型 | pi 核心最小、一切可扩展；官方希望你「直接对话 + 按需扩展」 |
| [02-interactive.md](02-interactive.md) | 交互界面 | `@` 引用、`!command`、斜杠命令、快捷键、消息队列 |
| [03-sessions.md](03-sessions.md) | 会话与上下文管理 | 会话是树：`/tree`、`/fork`、compaction、成本监控 |
| [04-context-files.md](04-context-files.md) | 上下文文件与项目配置 | `AGENTS.md`、`.pi/settings.json`、project trust |
| [05-models.md](05-models.md) | 模型与成本策略 | 模型切换、thinking levels、compaction 参数调优 |
| [06-skills.md](06-skills.md) | Skills 技能 | 渐进式披露、现有技能盘点、让 pi 帮你造技能 |
| [07-prompt-templates.md](07-prompt-templates.md) | 提示模板 | `/name` 展开、参数化、现有模板改进 |
| [08-cli.md](08-cli.md) | 非交互模式与自动化 | `pi -p`、管道、`--tools`、shell alias、tmux |
| [09-extensions.md](09-extensions.md) | 扩展与 Sub-agent 工作流 | extensions 盘点、agents + worker-orchestration、packages |
| [10-security.md](10-security.md) | 安全与维护 | project trust、包审查、更新习惯 |
| [11-audit-roadmap.md](11-audit-roadmap.md) | 现状盘点 + 30 天路线 | 配置审计、改进建议清单、四周学习计划 |
| [12-configuration.md](12-configuration.md) | 配置全景 | 目录职责、`settings.json` 分组、`defaultTools` 语法、环境变量三类 |
| [13-models-providers.md](13-models-providers.md) | 模型与 Provider | `models.json` 字段、思考级别映射、API key 三种放法、虚拟模型 |
| [14-packages-mcp.md](14-packages-mcp.md) | 包与 MCP | `pi install`、包结构、`mcp.json`、trust 安全边界 |
| [15-subagents.md](15-subagents.md) | Sub-agent 设计 | 四层自动化、子进程 vs 进程内、强模型 plan + 便宜模型执行、验收护栏 |
| [16-sync-config.md](16-sync-config.md) | 跨设备同步配置 | 三张清单（配置/密钥/运行数据）、git 仓库做法、机器差异、验收 |
| [17-keybindings-terminal.md](17-keybindings-terminal.md) | 快捷键与终端 | 动作 ID、值得绑的键、主题 `system`、终端能力覆盖 |
| [18-codemode-rpc-sdk.md](18-codemode-rpc-sdk.md) | codemode / RPC / SDK | 沙箱脚本并行与过滤、JSON-RPC 嵌入、`createAgentSession` |
| [19-ops-troubleshooting.md](19-ops-troubleshooting.md) | 运维与排错 | 十类故障表、会话体积治理、周/月清单、二分法 |
| [20-worker-orchestration.md](20-worker-orchestration.md) | Worker 编排实现 | 工具契约、Fast/Normal/Deep 路由（无 Max）、子进程隔离、写保护三关、并行冲突判定、验收清单 |

## 学习顺序建议

1. **先读 01** 建立心智模型 —— 这决定了后面所有内容怎么用
2. **02 → 03** 是日常效率核心：界面熟练度 + 会话管理，值得反复练
3. **04 → 05** 是「项目级 + 成本级」配置，在你开始把 pi 用于正式项目时最有用
4. **06 → 07** 是复用层：把你的重复操作沉淀成技能和模板（官方最推荐的进阶方向）
5. **08 → 10** 是进阶与维护：自动化、sub-agent 工作流、安全习惯
6. **11** 是评估与路线图：按「改进建议清单」逐项落地
7. **12 → 14** 是「配置层」：settings / 模型 / 包与 MCP，解决"只会基础用法"的根源
8. **15** 是「分工层」：sub-agent 与强弱模型编排（最直接的降本手段）
9. **16 → 17** 是「环境层」：多设备同步、快捷键与终端
10. **18 → 19** 是「系统层」：脚本化（codemode/RPC/SDK）与日常运维

## 配套资源

- 官方文档树：`~/.npm-global/lib/node_modules/@earendil-works/pi-coding-agent/docs/`
- 官方示例：同目录 `examples/`（extensions / sdk）
- 导读博文：[Pi 高效使用学习规划](/posts/pi-learning-guide/)（本系列入口）

## 约定

- 命令、快捷键以 **pi 1.8.0** 为准；版本更新后以 `pi --help` 与 `/hotkeys` 为准
- 行号/字段名对照 `~/.pi/agent/install/releases/1.8.0/node_modules/@earendil-works/pi-coding-agent/docs/`
- 本机配置目录为 `~/.pi/agent/`（可用 `PI_CODING_AGENT_DIR` 改；会话在 `~/.pi/agent/sessions/`）
- 笔记中的「练习」均为可独立完成的小任务，完成即意味着该知识点已上手