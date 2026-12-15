# 09 · 没有降级就没有可用性：Redis OOM 与 ES 只读块

## 现象

两条「依赖挂了」的错误，各自把一个本可以降级的功能变成了 500：

```
RedisClient::OutOfMemoryError: OOM command not allowed when used memory > 'maxmemory'.
  27 个 issue / 5,070 次
  出现在：一个营销转化回调接口、商品删除任务、健康检查

Elasticsearch::Transport::Transport::Errors::BadGateway: [502]
  1,516 次（Searchkick::ProcessBatchJob）

Searchkick::ImportError: {"type" => "cluster_block_exception", ...}
  1,198 次（同一批 job）
```

四条线索指向同一个结构问题：

1. **Redis 用的是 `noeviction`**：内存到 `maxmemory` 后，**写命令直接失败**（读还能用）；
2. **ES 进入了只读块**：事件原文是 `disk usage exceeded flood-stage watermark, index has
   read-only-allow-delete block` —— 磁盘水位触发的只读，写入被集群自己拒了；
3. 这两件事发生时，**页面直接 500**，而不是「搜索暂不可用」「推荐位暂时空着」；
4. `health_check.rb` 也在读 Redis，于是依赖抖动会连带把实例摘掉（见 [第 08 章](./08-pool-timeout.md)）。

## 根因：把「可有可无的依赖」写成了「必需依赖」

Redis 和 ES 在这套系统里承担的是**派生功能**：

| 依赖 | 用途 | 挂了以后业务上应该怎样 |
| --- | --- | --- |
| Redis | 缓存、限流计数、营销转化去重 | 变慢、限流放宽，**但能下单** |
| Elasticsearch | 商品搜索/筛选 | 退回数据库查询或提示「搜索暂不可用」，**但能浏览和购买** |

但代码把两者都当成「必须成功」：

```ruby
def track
  REDIS.incr("conv:#{params[:id]}")     # OOM 时抛异常 → 整个回调接口 500
end
```

一次 Redis OOM，营销转化接口 500、商品删除任务 500、健康检查 500。
**依赖的重要性，是代码里的 `raise` 决定的，不是架构图决定的。**

## 改法

**① 给每个依赖标注「可降级 / 不可降级」，可降级的必须包一层。**

```ruby
module Cache
  def self.fetch(key, ttl: 300, fallback: nil)
    REDIS.get(key)
  rescue RedisClient::OutOfMemoryError, RedisClient::CannotConnectError => e
    Metrics.increment("cache.unavailable", tags: { class: e.class.name })
    nil                                   # 缓存失效 = 回源，不是 500
  ensure
    ...
  end
end
```

对**只写**的计数器更简单：失败就丢。

```ruby
def track_conversion(id)
  REDIS.incr("conv:#{id}")
rescue RedisClient::BaseError => e
  Metrics.increment("conversion.track_failed")   # 丢了这一条，不影响用户
end
```

营销计数丢一条的代价，远小于结账页 500。

**② 搜索要有 fallback 分支，并且在功能上说得出口。**

```ruby
def search(q)
  Product.search(q).load
rescue Searchkick::Error, Faraday::Error, ES::Transport::Error => e
  Metrics.increment("search.degraded", tags: { cause: e.class.name })
  Product.where("name LIKE ?", "%#{q}%").limit(50)   # 慢一点，但能用
end
```

如果连 fallback 都不可接受（比如筛选组合太复杂），那就返回一个**明确的降级页**：
「搜索暂时不可用，这里是热销榜」。用户感受到的是「功能受限」，而不是「站点坏了」。

**③ Redis 的 maxmemory 策略要按用途分开。**

- 纯缓存（可丢失）→ `allkeys-lru`，宁可淘汰也不要写失败；
- 计数器/去重（丢一条可以接受，但写得能成功）→ 单独实例 + `noeviction` 会失败得很惨，
  建议 `volatile-lru` 并给 key 设 TTL；
- 队列（Sidekiq）→ **绝不与缓存共用实例**，队列被淘汰等于丢任务。

一个实例装三种语义、配一个 `noeviction`，等于把「缓存失效」升级成「写入全挂」。

**④ ES 的只读块是运维事件，不该由每个请求去发现。**

`cluster_block_exception` 出现时，正确动作是：清理旧索引 / 扩容磁盘 / 解除只读块，
然后把失败的那批 job 重放。应用侧要做的只有两件事：

- 写入失败**不阻塞主流程**（商品保存成功但索引延迟 = 可接受）；
- 有一个「待重建索引」的补偿队列，而不是指望 Sentry 里的 1,198 条事件被人工消化。

## 检查项

- [ ] 每个外部依赖是否标注了「可降级 / 不可降级」，可降级的调用点是否有 rescue + 指标
- [ ] 搜索/推荐失败时是否有肉眼可见的降级 UI，而不是 500
- [ ] Redis 是否按用途分实例，`maxmemory-policy` 是否与语义匹配
- [ ] Sidekiq 的 Redis 是否与缓存隔离（被淘汰 = 丢任务）
- [ ] ES 只读块/502 是否有补偿重建机制（而不是靠人肉消化 Sentry）
- [ ] 依赖健康是否有独立看板，而不是「每条错误一个 issue」

## 一句话

**可用性不是「依赖都不挂」，而是「依赖挂了以后还剩什么」。**
Redis 写不进去的时候，你的电商能不能下单——这个问题的答案，
写在每一处 `rescue` 里，而不是写在架构评审的 PPT 上。
