# 06 · 第三方 4xx 不是异常：把「业务状态」当「系统故障」上报的代价

## 现象

未解决列表里有一半是「第三方告诉你不该这么请求」，而不是「系统坏了」：

| 异常 | 事件数 | 窗口 | 真实含义 |
| --- | --- | --- | --- |
| `Integration::ApiError: merchant_id <…> is not an active GMC account` | 10,770 | 12-05 → 12-15 | 这个账号没开通广告同步，属于**配置问题** |
| `Twilio::REST::RestError [HTTP 400] 21408` | 4,017 | 12-04 → 12-15 | 目标地区没开通短信权限，属于**区域限制** |
| `Elasticsearch … BadGateway [502]` | 1,516 | — | 依赖不可用 |
| `Searchkick::ImportError: cluster_block_exception` | 1,198 | — | ES 磁盘水位触发了只读块 |
| `Faraday::TimeoutError` | 2,226 | — | 依赖慢 |
| `Faraday::ConnectionFailed` / `SSLError` | ~1,000 | — | 连不上 / 证书问题 |
| `Faraday::ServerError 503` | 1,163 | — | 依赖挂着 |

再加上已解决的 90 万 `Unauthorized`、3.8 万 `HTTP 404`、3.1 万 `429`：
**这套系统的错误大头，是「依赖和配置的状态」，不是「代码的 bug」。**

## 根因：只有一个错误通道

代码里对外部调用几乎只有一种写法：

```ruby
response = client.post("/v1/catalogs", body)
raise Api::Error, response.body unless response.success?
```

于是：

- 401（token 失效）、404（账号不存在）、422（参数不对）、429（限流）、503（对端挂了）、
  超时——**六种性质完全不同的结果，全部变成同一种 `error` 级的异常**；
- 每一种都被重试、被上报、被塞进同一个 issue 列表；
- 值班的人无法区分「现在必须起床」和「明天上班改个配置」。

这就是错误分级失灵的标准形态：**不是没监控，而是监控里所有东西一样响。**

## 改法

**① 先把外部调用结果分成三类，再决定上报级别。**

| 类别 | 例子 | 上报 | 重试 |
| --- | --- | --- | --- |
| 业务拒绝（4xx + 明确错误码） | 账号未激活、区域未开通、号码非法 | `warning` + tag `integration:gmc error_code:21408` | 不重试 |
| 限流（429） | 超过配额 | `warning`，按 `Retry-After` 退避 | 有限重试 |
| 暂时故障（5xx / 超时 / 连接失败） | 对端 502、读超时 | `error`，带堆栈 | 有限重试 + 熔断 |

**② 用一张错误码映射表，把「字符串」变成「状态」。**

```ruby
module Integration
  class Classified < StandardError
    attr_reader :kind, :code
    def initialize(kind:, code:, message:)
      @kind, @code = kind, code
      super(message)
    end
  end

  GMC_CODES = {
    "account_inactive" => :config,      # 需要人改配置
    "quota_exceeded"   => :throttle,
    "not_found"        => :config,
  }.freeze

  TWILIO_CODES = {
    "21408" => :config,    # 区域未开通
    "21211" => :config,    # 号码非法
    "20429" => :throttle,  # 限流
  }.freeze
end
```

调用方只看 `kind`：`:config` 就停掉这个账号的任务并开一条运维待办；
`:throttle` 就退避；`nil`（未识别的码）才按 `error` 上报——**未知的才值得叫醒人**。

**③ 每个集成要有四个旋钮，缺一不可。**

```ruby
Faraday.new(url: base) do |f|
  f.options.open_timeout = 3     # 连接超时：最常被忘，最常导致线程堆积
  f.options.timeout      = 10    # 读超时
  f.request :retry, max: 2, retry_statuses: [429, 502, 503], interval: 0.5
  f.response :raise_error
end
```

`ConnectionFailed` 与 `TimeoutError` 同时出现，通常说明只设了读超时、没设连接超时：
DNS 慢或端口不通时，请求会卡在 connect 阶段，把整个线程池占满。

**④ 业务失败要可见，但不要用 Sentry 的 error 级别。**

配置类失败的正确归宿是**指标 + 看板**：`integration_sync_failed_total{integration="gmc",reason="inactive"}`
涨了就看看板。它需要一个「谁负责」的列表，而不是一条会被 200 个 issue 淹掉的异常。

## 检查项

- [ ] 每个外部集成是否都有「业务拒绝 / 限流 / 暂时故障」三分类
- [ ] 是否有错误码映射表（至少覆盖最常出现的 5 个码）
- [ ] connect timeout 与 read timeout 是否都显式设置
- [ ] 重试是否只发生在幂等请求上（POST 建单不要盲重试）
- [ ] 配置类失败是否有独立看板/待办，而不是躺在 Sentry 里
- [ ] 未知错误码是否有「默认按 error 上报」的兜底

## 一句话

**外部依赖的错误，绝大多数不是异常，是状态。**
把它们塞进 `raise`，等于把「配置没做」「区域没开」「对端限流」翻译成
「代码有 bug 请立刻起床」——这条翻译链，就是 error 列表失去意义的开始。
