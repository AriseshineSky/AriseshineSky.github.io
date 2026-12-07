# 19 · 日常运维与排错清单

> 综合 `docs/settings.md`、`docs/compaction.md`、`docs/slash-commands.md` 与本机实际状态。
> 这一篇是"每周/每月翻一次"的清单，不是教程。

## 1. 三条纪律

1. **配置进 git，运行数据不进。**（第 16 篇）改 `settings.json` 前先 commit，改坏 `git checkout`。
2. **一次只改一个变量。** 改模型、改工具、改压缩参数、改扩展——同时改就分不清是谁的锅。
3. **先看事实再调参。** `GC.latest_gc_info` 之于 Ruby，等于 `/session`、`pi config`、`/mcp`
   之于 pi：**它们给出的是运行时事实，不是猜测。**

## 2. 十类常见故障与第一反应

| 症状 | 先看什么 | 常见原因 |
| --- | --- | --- |
| 改了配置没生效 | 是否 `/reload`；`pi config` | 手动改的文件不会被自动监听 |
| 项目里的技能/模板不出现 | 项目 trust | `.pi/` 只在 trust 后加载；`defaultProjectTrust: never` 会永远跳过 |
| 某个工具"消失了" | `defaultTools` | 平铺名是**替换**，不是追加；写成 `["read","bash"]` 就把 edit/write 关了 |
| 模型报 4xx/404 | `curl` 直连 baseUrl | baseUrl 少 `/v1`、`api` 类型写错、`model` id 不匹配 |
| 思考级别不生效 | 模型是否 `reasoning`，`thinkingLevelMap` | 端点只支持部分档位，未映射的被丢弃 |
| MCP 工具看不到 | `pi mcp list`、`/mcp` | 连接失败、被 `enabled:false`、deferred 需 `searchTools()` 发现 |
| 扩展导致启动失败 | `pi --no-extensions` 二分 | 单个扩展的 TS 运行时错误会拖垮启动 |
| 上下文总被压缩 | `compaction.reserveTokens`、`/session` | 预留过大/模型窗口小；或工具输出太大 |
| 费用异常 | `notices.cacheMisses`、`/session` 的按模型统计 | 缓存未命中、切模型、长会话重复前缀 |
| 磁盘暴涨 | `du -sh ~/.pi/agent/*` | `sessions/`（本机 537M）、`*.bak.*`、`node_modules` |

## 3. 会话体积治理

会话是 JSONL 一棵树，只增不减（分支不会删）。三个动作：

```bash
# 看谁最占地方
du -sh ~/.pi/agent/sessions/* | sort -h | tail -5

# 想留档：先导出成 HTML/JSONL 再清理
#   会话内：/export ~/notes/2026-12-06-session.html
# 或者改存储位置（大仓库单独放盘）
#   setting: "sessionDir": "/data/pi-sessions"
```

清理前提醒：**会话里可能有凭据、内部路径、命令输出**，别把 `sessions/` 直接打包外发。

## 4. 每周 5 分钟

```bash
pi --version                 # 版本与更新
pi config | head -30         # 资源是否都在
pi list && pi mcp list       # 包与 MCP 状态
git -C ~/.pi/agent status --short   # 配置漂移
du -sh ~/.pi/agent/sessions && ls ~/.pi/agent/*.bak.* 2>/dev/null | wc -l
```

## 5. 每月 15 分钟

- **清点技能/模板**：三个月没被用到的，移到 `~/.pi/agent/attic/`（不在加载路径里）；
- **清点工具**：`defaultTools` 里没在用的一律去掉——工具声明本身就是每个请求的固定成本；
- **压缩参数复盘**：长任务多的机器调大 `keepRecentTokens`，短会话多则调小；
- **扩展升级**：`pi update --extensions`，再看 `CHANGELOG`（包更新会在启动时提示）；
- **密钥轮换**：至少检查一次 `auth.json` 里哪些 provider 还在用，删掉过期的 `/logout`。

## 6. 出问题时的二分法

```text
pi 起不来/行为异常
 ├─ 配置问题？  PI_CODING_AGENT_DIR=/tmp/empty pi      （空配置能否启动）
 ├─ 扩展问题？  pi --no-extensions
 ├─ 资源问题？  pi --no-tools -e builtin:codemode       （最小工具集）
 ├─ 项目问题？  换到 /tmp 空目录再跑                     （排除 trust/.pi）
 └─ 网络/模型？ 见第 13 篇的 curl 直连
```

这个顺序的价值在于：**每一步都能把"可能原因"砍掉一半**，而不是靠回忆最近改了什么。

## 7. 练习

1. 你的 pi 启动变慢，用上面的二分法在 5 分钟内定位到原因，写出每一步的命令与结论。
2. `sessions/` 已经 500 MB，但你想保留"最近 20 个会话"——怎么做最省事又最安全？
3. 为什么"改 `defaultTools`"比"让模型别用某个工具"更可靠？
