# 14 · 包与 MCP：把别人的能力装进来

> 对照 `docs/packages.md`、`docs/mcp.md`、`docs/cli.md` 的 package 命令、`docs/settings.md` 的 resources 段。

自定义能力有两条"拿来就用"的路：**pi 包**（把扩展/技能/模板/主题打成一份装进来）和
**MCP server**（把外部进程的工具接进来）。两者的区别是"东西在谁那里跑"。

| | Pi 包 | MCP server |
| --- | --- | --- |
| 内容 | 扩展、技能、prompt 模板、主题 | 工具（可能还有资源） |
| 运行位置 | pi 进程内（扩展是 TS 代码） | 独立进程 / 远程 HTTP |
| 安装 | `pi install` 写进 settings 的 `packages` | `pi mcp add` 写进 `mcp.json` |
| 适合 | 改 pi 自己的行为（钩子、UI、工具） | 接外部系统（数据库、内部平台、SaaS） |
| 风险 | 扩展代码在你进程里跑，权限等同 pi | 外部进程有它自己的权限 |

## 1. 包：安装与试用

```bash
pi install npm:@example/pi-tools@1.0.0     # 版本固定
pi install git:github.com/example/pi-tools@v1
pi install ./local-package                 # 本地开发
pi install --local ./my-pkg                # 写进项目 .pi/settings.json（需要 trust）
pi -e npm:@example/pi-tools                # 只这一次，不写配置（缓存在 tmp/extensions）
pi list                                    # 看已装的
pi remove <source>                         # 卸载
pi update --extensions                     # 按声明的 ref 重新同步
```

语义细节值得记住三条：

1. **版本固定策略**：npm 写精确版本号就不检查更新；git ref 是 commit 就不 fetch；分支/tag 会
   reconcile 到那个 ref。
2. **装失败不阻塞启动**：启动时包安装失败只会 warn 并跳过该包的资源，下次启动或 `/reload` 会重试。
3. **`-e` 的缓存**：`~/.pi/agent/tmp/extensions/`，每次启动都检查（除精确版本），离线时用缓存。

## 2. 包的结构

最省事的做法是"约定目录"，pi 自动发现：

```text
my-pi-package/
├── package.json          # 建议带 "keywords": ["pi-package"]，可被 pi.dev/packages 收录
├── extensions/           # *.ts / *.js
├── skills/               # 每个技能一个目录 + SKILL.md
├── prompts/              # *.md → /name 命令
└── themes/               # *.json
```

资源不在约定目录时用显式清单：

```json
{
  "name": "my-pi-package",
  "keywords": ["pi-package"],
  "pi": {
    "extensions": ["./src/extension.ts"],
    "skills": ["./resources/skills"],
    "prompts": ["./resources/prompts/*.md"],
    "themes": ["./resources/themes/*.json"],
    "changelogPath": "CHANGELOG.md"
  }
}
```

包可以带自己的 `dependencies`；更新后 pi 会在下次启动时按 `CHANGELOG.md` 显示"Extension Updates"
（只对含扩展的包生效）。

## 3. MCP：把外部工具接进来

```bash
# stdio server（本地进程）
pi mcp add filesystem -- npx -y @modelcontextprotocol/server-filesystem .
# 远程 HTTP + token
pi mcp add docs --url https://example.com/mcp --bearer-token-env-var DOCS_TOKEN
# 写进项目配置
pi mcp add -l tools --env API_KEY='${TOOLS_KEY}' -- uvx tools-mcp

pi mcp list
/mcp                      # 会话内：看连接、登录、重连、改 exposure、启停
```

`mcp.json` 的格式与其他 MCP 客户端一致：

```json
{
  "mcpServers": {
    "filesystem": { "command": "npx", "args": ["-y", "@modelcontextprotocol/server-filesystem", "."] },
    "docs": { "url": "https://example.com/mcp",
              "headers": { "Authorization": "Bearer ${DOCS_TOKEN}" },
              "description": "Search and read the product documentation" }
  }
}
```

项目级覆盖有一个精巧的规则：**只写 `enabled`/`exposure`/`toolExposure` 的条目只改状态，
不重定义 server**。所以在某个仓库里临时关掉全局 server：

```json
{ "mcpServers": { "internal-tools": { "enabled": false } } }
```

## 4. 三个决定"值不值得接"的问题

1. **工具数量会不会把上下文吃光？** MCP 工具默认是 `deferred` 暴露——不出现在工具声明里，
   由 `codemode` 的 `searchTools()`/`describeTool()` 按需发现（见第 15 篇）。接很多 server 时
   这是关键。
2. **它需要什么凭据？** 用 `${ENV_VAR}` 引用，不要把 token 写进 `mcp.json`；远程 server 走
   `--bearer-token-env-var`。
3. **它是给"每次都要用"还是"偶尔用"？** 偶尔用的放项目级；常用的才放用户级，
   否则每个仓库都背一份工具面。

## 5. 安全边界（必须知道的两条）

- **包 = 在你进程里跑的代码**：扩展能动文件、跑命令、读凭据。装第三方包前读源码，
  这是 `docs/packages.md` 自己反复强调的。
- **项目 trust = 是否加载仓库里的可执行配置**：`.pi/extensions/`、`.pi/skills/`、项目包都靠
  trust 把关；`defaultProjectTrust: "always"` 等于把"克隆一个仓库"变成"执行它的代码"。

## 6. 本机清单（示例做法）

```bash
pi list                                  # 已声明的包
ls ~/.pi/agent/extensions                # 自己写的扩展（16 个目录/文件）
ls ~/.pi/agent/skills                    # 技能（每个目录一个 SKILL.md）
ls ~/.pi/agent/prompts                   # 4 个模板：debug / investigate / refactor / review
```

一种稳定的组织方式：**自己写的放 `extensions/`、`skills/`、`prompts/`；别人写的用包或 MCP**。
这样升级 pi 或迁移机器时，前者是 git 里的小仓库，后者是两行声明。

## 7. 练习

1. 把"每次 review 都跑一遍 lint"做成包，还是做成技能，还是 MCP？分别说明理由。
2. `/reload` 之后 MCP 工具没出现——按什么顺序排查（连接状态、exposure、工具声明预算）？
3. 项目里要禁用用户级的一个 MCP server，但保留它的凭据配置，`mcp.json` 怎么写？
