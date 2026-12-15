# 05 · 队列参数只传标量：一个 `Time` 让任务在入队时失败 4,205 次

## 现象

```
ArgumentError: Job arguments to CatalogSyncJob must be native JSON types,
               but 2026-11-23 06:09:59.835452336 -0600 is a Time.
```

栈顶不在业务代码里，而在队列客户端的中间件：

```
at config/initializers/sidekiq.rb:29  call
```

一天之内 4,205 次。而且这条 issue 里串了两个异常：先是同步任务抛了
`Unauthorized`，紧接着在**入队/重试的路径上**因为 `Time` 参数炸掉。也就是说，
真正让任务彻底失去重试机会的不是授权问题，而是参数类型。

## 根因

Sidekiq 7 起对参数做严格校验：**只接受 JSON 原生类型**——
`nil` / `true` / `false` / `Integer` / `Float` / `String` / `Array` / 字符串键的 `Hash`。
`Time`、`Date`、`Symbol`、`BigDecimal`、任何 ActiveRecord 对象都会在**入队**时抛
`ArgumentError`。

三个容易忽略的地方：

1. **入队 ≠ 执行**：错误发生在 `perform_async` 调用处，看起来像「任务没跑」而不是「任务失败」；
2. **重试路径也会序列化参数**：第一次侥幸入队成功，不代表重试时安全——
   如果代码在 `rescue` 里把参数（含 `Time`）重新入队，就会在那一刻炸；
3. **默认值/时间戳最容易漏**：`perform_at: Time.current`、`updated_since: 1.hour.ago`、
   `expires_at: Date.today` 这类「顺手传个时间」是最高频的违规。

## 改法

**① 参数只留标识，不留状态。**

```ruby
# ✗ 把领域对象/时间塞进队列
CatalogSyncJob.perform_async(account, since: 1.hour.ago)

# ✓ 只传 id 与可序列化的时间表示
CatalogSyncJob.perform_async(account.id, since_iso8601: 1.hour.ago.utc.iso8601)
```

job 内部再把它们还原成领域对象：

```ruby
def perform(account_id, since_iso8601:)
  since = Time.iso8601(since_iso8601)
  account = Account.find_by(id: account_id) or return
  ...
end
```

这不只是「API 限制」，它买到两件事：

- **不会读到陈旧状态**：传对象等于把「入队那一刻的 DB 行」冻结进 Redis，
  重试时你拿到的是一个过期的快照；传 id 则永远读当前值；
- **参数可审计**：Redis 里的 payload 只有数字和短字符串，出问题时肉眼可读。

**② 时间统一用「epoch 整数」或「ISO8601 字符串」，项目里选一种写进规范。**

```ruby
# 项目约定：队列时间参数一律 epoch 秒
CatalogSyncJob.perform_async(account.id, 1.hour.ago.to_i)
```

**③ 在入队处就拦：写个中间件/校验，早失败。**

```ruby
# config/initializers/sidekiq.rb
Sidekiq.configure_client do |config|
  config.client_middleware do |chain|
    chain.add StrictArgsGuard   # 非原生类型直接 raise，测试环境即爆
  end
end
```

Sidekiq 自己已经会检查，但**在测试里跑一条 `perform_async` 就能发现**，
比等到线上 4,205 次要好。顺带在同一条中间件里检查参数大小（> 64KB 的 payload 会拖慢 Redis）。

**④ 参数里别放敏感信息。** 队列参数会进 Redis、进日志、进死信队列。
传 `user_id` 而不是 `user.email`，这条和第 [07 章](./07-pii.md) 是同一个原则。

## 检查项

- [ ] 所有 `*_async` 调用点的参数是否只有 id 与标量
- [ ] 时间参数是否有统一约定（epoch 或 ISO8601），并在 job 内部显式转换
- [ ] `rescue` 里重新入队时，参数是否重新序列化过（最隐蔽的一处）
- [ ] 测试里是否有一条「入队不报错」的轻量断言（不需要真跑任务）
- [ ] 是否有 payload 大小上限，避免把整个对象图塞进 Redis

## 一句话

**队列是跨进程的消息总线，参数就是消息协议。**
传一个 `Time` 进去，看起来只是「省了一次格式化」，
实际是把「协议兼容性」押在了序列化器的实现细节上——而那个细节在入队那一刻就会翻脸。
