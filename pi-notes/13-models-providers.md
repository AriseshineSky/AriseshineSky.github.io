# 13 · 模型与 Provider：一份 models.json 管住所有端点

> 对照 `docs/models.md`、`docs/models-configuration.md`、`docs/providers.md`、`docs/virtual-models.md`、`docs/llama-cpp.md`。

pi 的模型层比大多数工具简单：**模型 ID 永远是 `provider/model`**，provider 可以是官方 API、
任何 OpenAI 兼容端点、本地 llama.cpp，或者一个"虚拟模型"（每次请求再选真实模型）。

## 1. 三个动作覆盖日常

```text
/model                      → 打开模型选择（只列 enabledModels 与已配置的模型）
/model anthropic/claude-opus-4-5
/thinking high              → off | minimal | low | medium | high | xhigh | max
/scoped-models              → 配置"交互式循环"里出现哪些模型
```

`enabledModels`（settings）决定 `/model` 里的候选；它支持与 `--models` 相同的模式语法。
`modelThinkingLevels` 可以按 `provider/modelId` 给每个模型单独设启动思考级别，`thinkingBudgets`
调整 minimal/low/medium/high 各自的 token 预算。

**模型决定两件常被忽略的事**：`contextWindow`（决定压缩何时触发）和 `cost`（决定 `/session`
里的花费，也决定 `cacheWarming` 要不要预热——它只在"预估能省 ≥ $0.05"时才动手）。

## 2. models.json：加一个 OpenAI 兼容端点

`<agent-dir>/models.json` 的顶层是 `providers`，每个 provider 下可以写 `models` 数组。
一个能用的最小模型定义：

```json
{
  "$schema": "https://pi.dev/schemas/models.schema.json",
  "providers": {
    "my-gateway": {
      "models": [
        {
          "id": "gpt-x-1",
          "name": "GPT X1 (gateway)",
          "api": "openai-completions",
          "baseUrl": "https://gateway.example.com/v1",
          "reasoning": true,
          "input": ["text", "image"],
          "cost": { "input": 0.5, "output": 2, "cacheRead": 0.1, "cacheWrite": 0.5 },
          "contextWindow": 200000,
          "maxTokens": 32000
        }
      ]
    }
  }
}
```

几个真正影响行为的字段：

| 字段 | 作用 | 写错会怎样 |
| --- | --- | --- |
| `api` | 用哪种协议（`openai-completions` / Anthropic / …） | 请求直接 4xx |
| `contextWindow` | 压缩触发线、上下文百分比 | 设太大会触发 provider 的 overflow 错误 |
| `maxTokens` | 单次输出上限 | 设超过真实上限会被截断或报错 |
| `cost` | 花费统计、缓存预热决策 | 统计失真（不影响功能） |
| `reasoning` + `thinkingLevelMap` | 思考级别映射到 provider 的参数 | 级别写错 = 思考不生效或报错 |
| `compat` | 兼容开关（`supportsStrictMode`、`thinkingFormat`、`supportsDeveloperRole`、`supportsStore`、`supportsReasoningEffort`…） | 某些网关必须关掉某几项才能跑 |
| `inputLimits.images.resize` | 图片发送前的缩放上限 | 大图触发 provider 413 |

`thinkingLevelMap` 是关键：把 pi 的七个级别映射到该端点真正支持的值，不支持的写 `null`。
例如只支持 low/medium/xhigh 的端点：

```json
"thinkingLevelMap": { "off": null, "minimal": null, "low": "low",
                      "medium": "medium", "high": null, "xhigh": "xhigh", "max": null }
```

provider 级的 `headers` 可以放固定头（工作区 ID 之类），不要在这里写 key——key 放
`auth.json`（`/login`）或环境变量。

## 3. API key 的三种放法

| 方式 | 适用 | 注意 |
| --- | --- | --- |
| `/login <provider>` | 交互式、OAuth | 写进 `auth.json`（0600），别提交、别进备份 |
| 环境变量 | CI、临时会话 | 如 `ANTHROPIC_API_KEY`、`OPENAI_API_KEY`、`DEEPSEEK_API_KEY`…（完整表见 `docs/providers.md`） |
| 订阅登录 | Anthropic/OpenAI 订阅额度 | `docs/subscriptions.md`；可能触发"额外付费"提醒，可关 `warnings.anthropicExtraUsage` |

环境变量方式的优先级与安全性都更好：**pi 不落盘**，容器/CI 里直接用。

## 4. 本地模型

- **llama.cpp**：pi 自带 `builtin:llama.cpp` 扩展，文档 `docs/llama-cpp.md`（路由器、模型下载、
  `docs/nvidia-rtx-llama-cpp.md` 是 NVIDIA 显卡的具体步骤）；交互里用 `/llama`。
- **离线**：`PI_OFFLINE=1` 关掉启动时对 `pi.dev` 的版本检查与模型目录刷新——用本地模型时基本必开。
- 本地模型同样可以写在 `models.json` 里当普通 provider，好处是 `cost` 全 0、上下文由你定。

## 5. 虚拟模型：选择层与调度层分开

虚拟模型（`docs/virtual-models.md`）用一个可选择的"模型"代表一组真实模型，每次请求再决定用谁：

```text
选中（虚拟模型, 虚拟级别）  →  调度（真实模型, 真实级别）
router/auto:low             →  anthropic/claude-sonnet-4-5:high
```

要点：

- 由**扩展**注册（`pi.registerVirtualModel({ provider, id, name, ... })`），注册后出现在 `/model`；
- 会话里记录的是"选择"（`model_change`），每条 assistant 消息记录的是"实际调度"——所以跨真实
  模型回放对话不会错；
- 页脚会显示 `auto • high → gpt-5.6-luna • medium`，`/session` 按真实模型计费；
- 上下文用量跟随"上一次真正回答的模型"的限制；压缩时按即将路由到的模型判断。

这是"按任务分流（简单问题走小模型、难题走大模型）"的唯一干净做法——不用手动切模型。

## 6. 成本控制的四个旋钮（不用改代码）

| 旋钮 | 位置 | 效果 |
| --- | --- | --- |
| 模型分层 | `/model`、`modelThinkingLevels` | 便宜模型做检索/改格式，贵模型只做决策 |
| 思考级别 | `/thinking` | 少用 `max`；`thinkingBudgets` 可压低各档预算 |
| 压缩阈值 | `compaction.reserveTokens` / `keepRecentTokens` | 预留越大越早压，保留越多越贵但越连贯 |
| 缓存 | `cacheWarming`、`PI_CACHE_RETENTION=long` | 长会话重复前缀省钱的唯一办法 |

再加两个"看得见"的开关：`notices.cacheMisses`、`notices.compactionCosts`——把隐性花费变成显性提醒。

## 7. 排错顺序

模型相关的问题 90% 出在四处，按这个顺序查：

```bash
# 1) 当前到底跑的什么（shell 工具里的真相）
echo "$PI_PROVIDER/$PI_MODEL  reasoning=$PI_REASONING_LEVEL"

# 2) 端点直连是否通（baseUrl 少了 /v1 是最常见的错）
curl -sS "$BASE_URL/chat/completions" -H "Authorization: Bearer $KEY" \
  -H 'content-type: application/json' \
  -d '{"model":"gpt-x-1","messages":[{"role":"user","content":"hi"}],"max_tokens":8}'

# 3) 配置是否被加载
pi config            # 列出资源与内置扩展；看 provider/模型有没有出现

# 4) 改完 models.json 后
/reload              # 会话内；或重启
```

## 8. 练习

1. 给一个只有 `/v1/chat/completions` 的自建网关加个模型，要求：思考级别只支持 low/high、
   图片自动缩到 2000px、上下文 128k。写出 `models.json` 片段。
2. 为什么"把 `contextWindow` 写大一点"不是好主意？它会影响哪两个行为？
3. 想做到"日常问答走本地模型、难问题走云端"，虚拟模型和 `modelThinkingLevels` 各能解决到什么程度？
