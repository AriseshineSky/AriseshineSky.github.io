---
title: Pi 学习笔记
icon: fas fa-terminal
blurb: 以 pi 官方文档为纲、结合本机配置整理的 pi 高效使用学习路线：从基本 coding 到把工作流沉淀为技能与模板。
order: 33
group: tools
---

以 [pi 官方文档](https://github.com/earendil-works/pi)（README + `docs/` + `examples/`）为纲，结合本机实际配置整理的 pi 高效使用学习路线。目标：从「能完成基本 coding」进阶到「按官方推荐的方式高效使用」，并把自己的工作流沉淀为技能与模板。

## 导读

- [Pi 高效使用学习规划](/posts/pi-learning-guide/) — 设计哲学、速查表、四周路线与现状盘点

## 分章笔记（仓库内）

源文件在站点仓库 [`pi-notes/`](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/pi-notes)：

1. [设计哲学与心智模型](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/pi-notes/01-overview.md)
2. [交互界面](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/pi-notes/02-interactive.md)
3. [会话与上下文管理](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/pi-notes/03-sessions.md)
4. [上下文文件与项目配置](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/pi-notes/04-context-files.md)
5. [模型与成本策略](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/pi-notes/05-models.md)
6. [Skills 技能](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/pi-notes/06-skills.md)
7. [Prompt Templates 模板](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/pi-notes/07-prompt-templates.md)
8. [非交互模式与自动化](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/pi-notes/08-cli.md)
9. [扩展与 Sub-agent 工作流](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/pi-notes/09-extensions.md)
10. [安全与维护](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/pi-notes/10-security.md)
11. [现状盘点与 30 天路线](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/pi-notes/11-audit-roadmap.md)

**配置与工作流（12–19，2026-12 增补）**

12. [配置全景：目录、settings.json 与环境变量](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/pi-notes/12-configuration.md) — 三层加载与 trust、`defaultTools` 的 `+/-` 语义、资源通配、三类环境变量
13. [模型与 Provider：一份 models.json 管住所有端点](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/pi-notes/13-models-providers.md) — OpenAI 兼容端点、`thinkingLevelMap`、API key 三种放法、虚拟模型、成本四旋钮
14. [包与 MCP：把别人的能力装进来](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/pi-notes/14-packages-mcp.md) — `pi install`/`-e`、包结构、`mcp.json` 与 `/mcp`、trust 安全边界
15. [Sub-agent 设计：强模型规划、便宜模型执行](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/pi-notes/15-subagents.md) — 四层自动化、子进程 vs 进程内、预设式 worker 配置、验收护栏与失败模式
16. [跨设备同步配置](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/pi-notes/16-sync-config.md) — 配置/密钥/运行数据三张清单、git 仓库做法、机器差异、验收命令
17. [快捷键、主题与终端体验](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/pi-notes/17-keybindings-terminal.md) — 动作 ID 与值得绑的键、`system` 主题、图片/真彩/Alt 键的覆盖变量
18. [codemode / RPC / SDK：把流程脚本化](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/pi-notes/18-codemode-rpc-sdk.md) — QuickJS 沙箱与并行过滤、JSON-RPC、`createAgentSession`
19. [日常运维与排错清单](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/pi-notes/19-ops-troubleshooting.md) — 十类故障表、会话体积治理、周/月清单、二分法
20. [Worker 编排：我这份配置是怎么搭起来的](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/pi-notes/20-worker-orchestration.md) — 工具契约、`fast/normal/deep` 路由（`max` 只是思考档）、子进程隔离与 `PI_WORKER_DEPTH`、写保护三关、并行冲突判定、审阅与验收清单

## 推荐阅读顺序

1. 先读导读博文建立心智模型
2. 01（哲学）→ 02（界面）→ 03（会话）—— 日常效率核心
3. 04（AGENTS.md）→ 05（模型策略）—— 项目级落地
4. 06（技能）→ 07（模板）—— 沉淀复用
5. 08（CLI）→ 09（扩展）→ 10（安全）—— 进阶与维护
6. 用 11（盘点路线）做季度评审
7. **12（配置）→ 13（模型）→ 14（包与 MCP）** —— 解决"只会基础用法"的根源
8. **15（sub-agent）** —— 强弱模型分工，最直接的降本手段
9. **16（同步）→ 17（快捷键/终端）** —— 换机器不重学、手速问题
10. **18（脚本化）→ 19（运维）** —— 把 pi 当系统来跑
11. **20（worker 编排）** —— 把"强模型规划、便宜模型执行"落成可运行的配置（配 15 一起读）

## 现成的教程在哪

pi 还很年轻，**没有成体系的第三方教程**。按"权威性 × 信息密度"排序，值得读的只有三类：

| 来源 | 内容 | 怎么用 |
| --- | --- | --- |
| 官方 `docs/`（40+ 篇） | 每个子系统的参考手册：configuration / settings / models / packages / mcp / codemode / extensions / sdk / keybindings / themes / terminal-setup | 遇到字段名、默认值、优先级问题，**只信这里** |
| 官方 `examples/` | `examples/extensions/`（40+ 个可运行扩展，含 subagent）与 `examples/sdk/`（01–14 逐项示例） | 抄改比重读文档快，尤其是 subagent 与 codemode |
| 第三方文章 | 例如 hoangyell.com 的 *Pi Agent in Practice*：安装、本地模型、扩展入门与几条实践建议 | 适合建立全局印象；细节仍以 docs 为准（版本会漂移） |

所以这个专栏的定位是：**把 docs 的"参考手册"翻译成"按场景组织的操作手册"**，并补上官方文档
不写的那部分——本机的真实配置、踩过的坑、以及"什么情况下不值得这么做"。

## 本机相关资源

- 官方文档树：`~/.pi/agent/install/releases/1.8.0/node_modules/@earendil-works/pi-coding-agent/docs/`（随版本变化，`PI_DIR` 下找）
- 官方示例：同目录 `examples/`（extensions / sdk）
- 配置目录：`~/.pi/agent/`（settings / keybindings / models / mcp / prompts / agents / skills / extensions / sessions），
  本机已把该目录做成 git 仓库（第 16 篇）