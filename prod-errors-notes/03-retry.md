# 03 · 重试是放大器：一次授权失效，两天放大成 90 万事件

## 现象

90 天里事件量最大的一条，不在「未解决」列表里，而在「已解决」里：

```
Integration::ApiError: Unauthorized
count = 907,629        firstSeen = 09-16        lastSeen = 09-17
```

两天，90 万次。同一个后台任务（`CatalogSyncJob` 一族）同一个错误。
紧随其后还有两条同族：

```
Integration::ApiError: HTTP 404            38,638   09-17
Faraday::TooManyRequestsError (429)         31,076   10-29
```

## 根因：一个永久性错误，被当成了暂时性错误

授权失败（401）、路径不存在（404）、账号未激活（403 一类）——这三类错误的共同点是
**再试一万次也不会成功**。但队列的重试策略只看「任务抛异常了」，于是：

```
一个 token 过期
  → 这一批 N 个同步任务全部抛 Unauthorized
  → 每个任务按退避策略重试 20+ 次
  → 每次重试都是一条 Sentry 事件
  → 两天 90 万条，占满配额
```

最后那一步最要命：**当一条错误吃掉整个配额，其他所有错误就都看不见了**。
监控系统的可用性被一个业务 bug 拖垮，这在事故复盘里经常被忽略。

## 改法

**① 按「可恢复性」分类，而不是按「是不是异常」分类重试。**

| 错误类型 | 重试 | 处理 |
| --- | --- | --- |
| 401 / 403（凭证、权限） | **不重试** | 熔断该集成 + 告警：「token 失效了，去换」 |
| 404 / 422（资源、参数） | **不重试** | 记一条 warn，进 dead 队列排查 |
| 429（限流） | 有限重试 | 尊重 `Retry-After`，加大退避 |
| 5xx / 超时 / 连接失败 | 有限重试 | 指数退避 + 抖动 + 上限，超过进 dead |

```ruby
class CatalogSyncJob
  include Sidekiq::Job

  # 凭证类错误不是暂时性问题：不重试，交给熔断器
  sidekiq_options retry: 8
  sidekiq_retry_in { |count, _ex| (count**4) + 15 + rand(10) }

  def perform(account_id)
    Integration::Client.for(account_id).each_catalog do |item|
      sync(item)
    rescue Integration::Unauthorized, Integration::NotFound => e
      Integration::Circuit.trip!(account_id, e)   # 熔断，后续任务直接返回
      return
    end
  end
end
```

**② 熔断器：一个账号失败，全部任务快速失败。**

```ruby
module Integration
  class Circuit
    def self.trip!(account_id, error)
      Redis.current.setex("circuit:#{account_id}", 300, error.class.name)
      Rails.logger.warn("[integration] circuit open for #{account_id}: #{error.class}")
    end
  end
end
```

关键不是 Redis，而是**「失败要传播成状态」**：让后续任务在入口处读到 circuit 就直接返回，
而不是每个任务都去撞一次 401 再各自重试 25 次。

**③ 批处理任务：一次失败 ≠ 一条错误。**

```ruby
failed = []
items.find_each do |item|
  sync(item)
rescue => e
  failed << [item.id, e.class.name]
end
return if failed.empty?

Sentry.capture_message("catalog sync partial failure",
  level: :warning,
  fingerprint: ["catalog-sync", failed.size > 0],
  extra: { failed_count: failed.size, total: total, sample: failed.first(5) })
```

一个任务一条汇总事件，而不是 N 条。Sentry 的 `fingerprint` 让它们聚成一个 issue，
不会因为 `item.id` 不同而裂成上千个 issue。

**④ 给上报层加预算。** 一个 issue 每小时最多报 M 条（`before_send` 里做令牌桶），
超了就丢并打点。这不是「掩盖错误」，是保护「其他错误的可见性」。

## 检查项

- [ ] 是否区分了永久性错误（4xx）与暂时性错误（5xx/超时）
- [ ] 是否有熔断器，让「一个账号坏了」不会变成「整个队列都在撞墙」
- [ ] 批处理任务是否汇总上报，而不是每条失败一条事件
- [ ] `sidekiq_options retry:` 是否显式设置（默认值不适合所有 job）
- [ ] 是否有上报预算/限流，防止单 issue 吃满配额

## 一句话

**重试是队列的默认美德，也是错误监控的默认放大器。**
在写 `retry: 25` 之前先问一句：这个异常明天会自己好吗？如果答案是「不会」，
那重试只是在制造 90 万条证据，证明它确实不会。
