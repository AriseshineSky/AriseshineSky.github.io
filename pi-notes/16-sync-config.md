# 16 · 跨设备同步配置：把 agent 目录变成 dotfiles 仓库

> 对照 `docs/configuration.md`（目录与 trust）、`docs/environment-variables.md`、
> `docs/packages.md`、本机 `~/.pi/agent/.gitignore` 的实际做法。

pi 的所有配置都在一个目录里（默认 `~/.pi/agent`），所以"跨设备同步"本质上是
**把这个目录变成一个 git 仓库，再把不该同步的东西排除掉**。难的不是同步，而是**分清什么属于配置、
什么属于运行数据与密钥**。

## 1. 先分类：三张清单

| 类别 | 内容 | 同步？ |
| --- | --- | --- |
| **配置** | `settings.json`、`keybindings.json`、`models.json`、`mcp.json`、`AGENTS.md`、`SYSTEM.md`、`APPEND_SYSTEM.md`、`agents/`、`skills/`、`prompts/`、`extensions/`（源码）、`themes/` | ✅ 要 |
| **密钥与信任** | `auth.json`、`secrets/`、`trust.json`、`models-store.json` | ❌ 绝不 |
| **运行数据** | `sessions/`、`tmp/`、`*.bak.*`、`node_modules/`、`install/`、`bin/`、`vendor/` | ❌ 不同步 |

看一眼体积就明白为什么：

```text
$ du -sh ~/.pi/agent/{sessions,extensions,memories}
537M    sessions      ← 会话历史，含 prompt、文件内容、命令输出
203M    extensions    ← 其中绝大部分是 node_modules
412K    memories      ← 你自己的记忆文件（看情况同步）
```

`sessions/` 不只是大：**会话里可能出现凭据、被读过的配置、命令输出**。pi 自己在
`/share`、`/export` 之前都提醒你 review——同步它等于把这些推到远端。

## 2. 最小可用的同步仓库

```bash
cd ~/.pi/agent
git init
cat > .gitignore <<'EOF'
# 密钥与信任
auth.json
auth.json.bak.*
secrets/
trust.json
models-store.json
# 运行数据
sessions/
tmp/
*.bak.*
node_modules/
install/
bin/
vendor/
EOF
git add -A && git commit -m "pi config: initial"
git remote add origin git@github.com:<you>/pi-agent-config.git
git push -u origin main
```

新设备上：

```bash
git clone git@github.com:<you>/pi-agent-config.git ~/.pi/agent
# 让 pi 用这个目录（如果不在默认位置）
export PI_CODING_AGENT_DIR="$HOME/.pi/agent"      # 写进 shell profile
```

目录**不在**默认路径时（比如放在 `~/dotfiles/pi`），二选一：

```bash
# A. 符号链接（最简单，pi 看不到差别）
mv ~/.pi/agent ~/.pi/agent.bak && ln -s ~/dotfiles/pi ~/.pi/agent
# B. 环境变量（显式，适合多套配置并存）
export PI_CODING_AGENT_DIR="$HOME/dotfiles/pi"
```

`PI_CODING_AGENT_DIR` 会被 `--agent-dir` 覆盖；`sessionDir` / `PI_CODING_AGENT_SESSION_DIR` 同理，
所以"配置同步、会话不同步"是天然支持的。

## 3. 密钥怎么处理（这一步不能偷懒）

| 方式 | 做法 | 适合 |
| --- | --- | --- |
| 每台设备 `/login` | 不落盘同步，`auth.json` 各自生成 | 默认推荐 |
| 环境变量 | `ANTHROPIC_API_KEY=...` 写进 shell/secret manager | CI、容器 |
| 加密后同步 | `auth.json` 用 `age`/`sops` 加密进仓库，启动前解密 | 设备多、且愿意维护密钥 |

不推荐把 `auth.json` 明文放进私有仓库：OAuth 刷新令牌可能绑设备，泄露代价又极高。

`models.json` 是灰区：它可能含 provider 的 `headers`（工作区 ID、组织 ID）。同步前先扫一遍：

```bash
rg -n '"(headers|apiKey|token|secret)"' ~/.pi/agent/models.json ~/.pi/agent/mcp.json
```

MCP 的凭据用 `${ENV_VAR}` 引用（`mcp.json` 支持），这样文件可以安全同步。

## 4. 机器差异怎么处理

pi 的 settings 没有 `include` / `settings.local.json` 之类的机制——**同名文件就是唯一的真相**。
所以要么接受"所有机器一样"，要么用环境变量和小脚本注入差异：

| 差异 | 推荐做法 |
| --- | --- |
| 代理 | `HTTPS_PROXY` / `httpProxy`（后者只能写在 agent-dir，设备不同就靠环境变量） |
| 离线/本地模型机器 | `PI_OFFLINE=1` 写进该机器的 profile |
| 终端能力（图片/真彩色） | `PI_IMAGE_PROTOCOL`、`PI_TRUE_COLOR` 按机器设 |
| 默认模型不同（订阅不同） | 不写 `defaultProvider/defaultModel`，用 `pi --model` 或每台机器一个 `machine.env` |
| 某台机器不想装某扩展 | 该机器上用 `--no-extensions`，或把扩展放进 `extensions.disabled/`（不在加载路径里） |

一个常见的折中：仓库里放 `settings.json`（公共部分）+ `machine/<hostname>.env`，在 shell
profile 里 source 后者。差异只进环境变量，不进 JSON。

## 5. 包与扩展怎么"还原"

`settings.json` 里的 `packages` 只是**声明**，实际安装发生在启动/`/reload` 时：

```bash
pi list                     # 看声明了哪些
pi update --extensions      # 按 ref 重新对齐（新设备首次启动也会装）
pi install <source>         # 想在新设备临时加一个
```

所以同步完配置后的标准动作是：

```bash
pi list                     # 声明是否都在
pi mcp list                 # MCP server 是否都连上
pi config                   # 资源是否被加载（技能/模板/扩展）
```

`extensions/` 里如果带 `node_modules`，**只提交源码**（`.gitignore` 里排掉），装依赖交给
`npm install` 或 pi 的包管理——否则仓库会从几百 KB 变成几百 MB。

## 6. 三种方案的取舍

| 方案 | 优点 | 缺点 |
| --- | --- | --- |
| agent 目录直接 git | 简单、所见即所得 | 需要处理 secrets/运行数据；JSON 冲突要手工合 |
| dotfiles 仓库 + symlink（stow/chezmoi） | 与其他 dotfiles 统一管理、可按机器模板 | 多一层链接，路径问题要先排查 |
| 云盘同步（iCloud/Dropbox） | 零学习成本 | 冲突文件（`settings 2.json`）会静默失效；密钥也一起上云 |

设备 ≥ 3 台或需要"按机器渲染配置"时，chezmoi 这类模板工具才真正划算；两台机器、配置不复杂，
直接用 git 仓库最省事。

## 7. 验收清单

```bash
# 1) 没有密钥被提交
git ls-files | rg -n "auth.json|secrets/|trust.json" && echo "!! 有密钥进仓库" || echo "ok"

# 2) 配置能被解析（JSON 语法错误会让 pi 回退默认值，很隐蔽）
for f in settings.json keybindings.json models.json mcp.json; do
  [ -f ~/.pi/agent/$f ] && jq empty ~/.pi/agent/$f && echo "$f ok"
done

# 3) 资源真的加载了
pi config | head -40

# 4) 会话目录没有跟着同步
git -C ~/.pi/agent status --short | rg -n "sessions/" && echo "!! sessions 被跟踪" || echo "ok"
```

加一条 `$schema` 到 `settings.json`，编辑器能直接标出字段名写错：

```json
{ "$schema": "https://pi.dev/schemas/settings.schema.json" }
```

## 8. 练习

1. 你有两台机器：一台用 Anthropic 订阅、一台只能用 OpenAI 兼容网关。哪些字段必须留在设备上，
   哪些可以进仓库？给出你的 `machine.env` 内容。
2. 为什么 `sessions/` 不适合同步？列出三个具体风险，并说明"只想看历史"时更安全的做法。
3. 新设备克隆完仓库后，`pi config` 里少了一个技能——按什么顺序排查（trust、路径、symlink、依赖）？
