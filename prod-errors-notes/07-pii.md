# 07 · 异常消息是最容易泄漏 PII 的地方

## 现象

结账流程里有一条业务拒绝异常，标题长这样（值已替换）：

```
[OrderDisallowed] Order <order-no>, Email: <email>, IP: <ip>, Address: <street>, ...
```

3,969 次，横跨 09-16 → 12-03。它带来两个独立的问题：

1. **隐私**：任何能打开这个 Sentry 项目的人，都可以在搜索框里按邮箱或地址全文检索用户；
   这既是数据最小化问题，也是合规问题（留存期限、访问审计都无从谈起）；
2. **分级**：这是「风控拒绝了这笔订单」——一次**正常业务结果**，却被记为 `error` 级，
   混在真正的事故里。

顺带看一眼整体分级：456 个 issue 是 `error`，只有 20 个 `info`、2 个 `warning`。
**当所有东西都是 error 时，error 就只是一个标签。**

## 根因

自定义异常把上下文「拼」进了 message：

```ruby
raise OrderDisallowed, "[OrderDisallowed] Order #{order.number}, Email: #{order.email}, " \
                      "IP: #{request.remote_ip}, Address: #{order.ship_address}"
```

这是最自然、也最危险的写法。原因有三：

1. 异常 message 是**最快**的调试信息通道，人人都往里塞；
2. 它会同时流向 **日志、Sentry、告警通知（邮件/Slack）、APM**——一次泄漏，五处留痕；
3. 它**不会**被 Rails 的 `filter_parameters` 覆盖（那只过滤请求参数），
   Sentry 的默认脱敏也主要针对 `password`/`token` 一类字段名。

## 改法

**① message 只放非敏感的定位信息。**

```ruby
class OrderDisallowed < StandardError
  attr_reader :order_number, :reason

  def initialize(order_number:, reason:)
    @order_number = order_number
    @reason = reason
    super("[OrderDisallowed] order=#{order_number} reason=#{reason}")
  end
end
```

用户标识如果需要，用**内部主键**放进 Sentry 的 `user.id`（并确保它是不可反查的），
而不是把邮箱、电话、地址写进任何字符串。

**② 业务拒绝用 warning/info，并打 tag。**

```ruby
Sentry.with_scope do |scope|
  scope.set_tags(reason: :order_disallowed, channel: :checkout)
  Sentry.capture_message("order disallowed", level: :warning)
end
```

tag 可以聚合、可以按 `reason` 分组看趋势；message 里只有一句结构化摘要。
这样「风控拒绝率上升」是一个看板指标，而不是一条 3,969 事件的 issue。

**③ 上报层加一道 scrub，挡住未来的手滑。**

```ruby
# config/initializers/sentry.rb
Sentry.init do |config|
  config.send_default_pii = false
  config.before_send = lambda do |event, _hint|
    event.message = Redactor.scrub(event.message)                 # 邮箱/电话/地址/卡号
    event.exception&.values&.each { |v| v.value = Redactor.scrub(v.value) }
    event
  end
end

module Redactor
  PATTERNS = [
    /[\w.+-]+@[\w-]+\.[\w.]+/,                    # email
    /\b\d{1,3}(\.\d{1,3}){3}\b/,                  # IPv4
    /\b\d{4}[ -]?\d{4}[ -]?\d{4}[ -]?\d{4}\b/,    # 卡号形态
  ].freeze

  def self.scrub(str)
    return str if str.nil?
    PATTERNS.reduce(str) { |acc, re| acc.gsub(re, "[redacted]") }
  end
end
```

**④ 顺手统一日志脱敏。**

```ruby
config.filter_parameters += %i[email phone address ip card_number cvv]
```

`filter_parameters` 管请求参数，`before_send` 管事件内容，两者管的不是同一层，都要有。

## 检查项

- [ ] 全仓搜索 `raise .*#\{` —— 有没有把领域对象字段拼进异常 message 的地方
- [ ] `send_default_pii` 是否为 false
- [ ] 是否有 `before_send` 级别的 PII scrub（正则至少覆盖邮箱、电话、IP、地址）
- [ ] Sentry 的 `user` 上下文是否只放内部 id
- [ ] 业务拒绝是否用 warning/info，并有按 reason 的聚合看板
- [ ] 留存期限是否设置（Sentry 的 `eventRetention` / 自托管的数据清理）

## 一句话

**异常消息不是私人笔记，它是会复制的公开数据。**
判断标准很简单：这句话如果出现在客服工单、Slack 告警、Sentry 搜索框里，
你能不能接受？如果不能，它就不该被拼进 `raise`。
