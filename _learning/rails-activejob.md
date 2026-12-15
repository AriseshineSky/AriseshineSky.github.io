---
title: Active Job 与后台任务研究
icon: fas fa-clock
blurb: 一个 perform_later 到底做了几件事：入队、参数序列化（GlobalID）、适配器分发、执行与回调、重试与丢弃，以及 8.1 新增的 Continuation（可中断可恢复的 step）。
order: 12
group: rails
---

Active Job 常被当成"后台任务"本身来谈，但它在 8.1.3 里只有 `activejob/lib` 下 54 个 `.rb`、约 4800 行，
比 Active Record 小两个数量级。它做的事情可以用一句话说完：**定义"作业"这个接口，但不定义可靠性**。
`perform_later` 会给你一个作业实例和一个成功标志，至于这条消息是进了 Redis、写进了数据库表、还是只留在一个
内存数组里，Active Job 自己不知道也不关心——持久化、ack、超时、并发控制、死信，全在适配器后面。

所以它是一个**适配器之上的安慰层**。这个说法不是贬义：安慰层收编了三件最容易写歪的事。
第一是**跨进程序列化**——作业参数必须能被写成一个 JSON 友好的 hash，Active Job 用 GlobalID 把模型换成
`gid://app/User/1` 这样的字符串，于是"把整个对象塞进队列"这种反模式在序列化那一刻就炸掉；
第二是**语义统一的回调与重试**——`before_perform`、`retry_on`、`discard_on` 不依赖后端，换队列不用重写；
第三是**统一的事件名**——`enqueue.active_job`、`perform.active_job` 这些名字让日志、埋点、APM 只订阅一次。

Adapter 抽象之所以只有两个方法（加上一个 `stopping?`），是因为它把
"什么算一个作业"压缩到两个东西上：一个 `serialize` 出来的 hash，和一个消费这个 hash 的入口
`ActiveJob::Base.execute`。接口越小，能塞进来的后端越多，Active Job 也就越不可能替后端做保证——
这条"接口小 ⇒ 保证少"的因果，是读这个专栏时最好一直挂在心上的那根线。

对照版本：**activejob 8.1.3**（本机 `/home/sky/.rbenv/versions/3.3.8/lib/ruby/gems/3.3.0/gems/activejob-8.1.3`，
Ruby 3.3.8）。文中所有 `path:line` 都按该版本用 `sed -n` 逐行核对过，路径前缀省略版本号：
`activejob/lib/...` 实际对应 `activejob-8.1.3/lib/...`。8.1 相对 7.x 有三处会反复出现的变化：
`Continuable`/`Continuation` 是新增的一套"可中断可恢复"机制、`perform_now` 的 instrumentation 从
`Base.execute` 挪到了实例侧、以及与 Active Record 事务的配合被收敛成 `enqueue_after_transaction_commit`
一个 class attribute（不能再全局配置）。遇到时会在对应章节单独标注。

## 分章

1. **`perform_later` 全链路：一次类方法调用怎么落到适配器上** — `perform_later(...)` 只做两步：`job_or_instantiate`
   拿到实例（传进来的已经是本类实例就原样用，否则 `new(*args)`），再 `job.enqueue`；`enqueue` 里 `set(options)` 把
   `wait`/`queue`/`priority` 摊到实例字段，把 `successfully_enqueued` 置假，然后进 `raw_enqueue` 的 `:enqueue`
   回调环，`_raw_enqueue` 按 `scheduled_at` 二选一调 `queue_adapter.enqueue_at` 或 `queue_adapter.enqueue`，
   适配器正常返回后才把标志置真。`EnqueueError` 在这里被吞成 `enqueue_error` 字段，所以"入队失败"默认只是一个
   `false` 返回值而不是异常——从这一行起，可靠性就已经不在 Active Job 手里了。（[已发布：perform_later 之后](/posts/activejob-perform-later/)）
   - `activejob/lib/active_job/enqueuing.rb:81` — `perform_later(...)`：`job_or_instantiate` + `job.enqueue`，`yield job` 只在给了块时发生
   - `activejob/lib/active_job/enqueuing.rb:112` — `enqueue(options = {})`：先 `set`，再 `raw_enqueue`，最后按 `successfully_enqueued?` 返回 `self` 或 `false`
   - `activejob/lib/active_job/enqueuing.rb:126` — `raw_enqueue`：`run_callbacks :enqueue` 包住 `_raw_enqueue`，回调 halt 就不会进适配器
   - `activejob/lib/active_job/enqueuing.rb:132` — `_raw_enqueue`：`scheduled_at ? enqueue_at : enqueue`，`rescue EnqueueError` 写 `enqueue_error`

2. **参数与序列化：一个 hash 就是队列里的全部** — 入队前唯一被强制执行的契约是 `Arguments.serialize`：
   基本类型原样返回，`Symbol` 变成 `{"_aj_serialized" => "ActiveJob::Serializers::SymbolSerializer"}`
   这样的自定义序列化条目，`GlobalID::Identification` 变成 `{"_aj_globalid" => "gid://..."}`，Hash 逐键递归并把
   "哪些 key 原本是 Symbol"记进 `_aj_symbol_keys`/`_aj_ruby2_keywords`（这决定了出队后 `{tags: [...]}` 还是
   `{"tags" => [...]}`）。反过来，`deserialize` 会给任何异常统一包成 `DeserializationError`，而
   `GlobalID::Locator.locate` 意味着**出队时要重新查一次数据库**：记录被删了，作业就死在反序列化这一步，
   这也是 `discard_on ActiveJob::DeserializationError` 成为标配的原因。（[已发布：perform_later 之后](/posts/activejob-perform-later/)）
   - `activejob/lib/active_job/arguments.rb:34` — `Arguments.serialize`：`arguments` 本身就是数组，参数列表与嵌套数组进的是同一个 `serialize_argument`
   - `activejob/lib/active_job/arguments.rb:38` — `serialize_argument`：`nil/true/false/Integer/Float` 直通，`Symbol` 走序列化器，`GlobalID::Identification` 走 GlobalID
   - `activejob/lib/active_job/arguments.rb:159` — `serialize_hash_key`：保留 key 与非 String/Symbol 的 key 都抛 `SerializationError`（"不能入队"的具体清单在这里）
   - `activejob/lib/active_job/arguments.rb:191` — `convert_to_global_id_hash`：`to_global_id.to_s`，未保存的记录触发 `URI::GID::MissingModelIdError` 后转成 `SerializationError`

3. **执行：`execute(job_data)` 与实例侧的 `perform_now`** — 后端能调用的唯一入口是 `ActiveJob::Base.execute(job_data)`，
   它只做三件事：跑 `:execute` 回调、`deserialize(job_data)`（`safe_constantize` 找不到类就抛 `UnknownJobClassError`，
   参数还原是**惰性**的，出队后只把 `serialized_arguments` 挂在实例上）、然后 `job.perform_now`。8.1 的 `execute`
   里已经**没有** instrumentation 了：`perform.active_job` 由 `Instrumentation#perform_now` 在实例侧发，
   `:execute` 这个回调环现在只剩 railtie 挂的 reloader 包装（以及测试里的断言用）。（[已发布：perform_later 之后](/posts/activejob-perform-later/)）
   - `activejob/lib/active_job/execution.rb:26` — `execute(job_data)`：`Callbacks.run_callbacks(:execute)` 里 `deserialize` + `perform_now`
   - `activejob/lib/active_job/execution.rb:45` — `perform_now`：`executions += 1` → `deserialize_arguments_if_needed` → `_perform_job`，异常先给 `rescue_with_handler`
   - `activejob/lib/active_job/execution.rb:65` — `_perform_job`：`ExecutionContext[:job] = self`，`run_callbacks :perform` 里才真正 `perform(*arguments)`
   - `activejob/lib/active_job/core.rb:69` — `deserialize(job_data)`（类方法）：`safe_constantize` + `UnknownJobClassError`，实例侧 `deserialize` 在 `activejob/lib/active_job/core.rb:160`

4. **回调与异常：halt、retry、discard 三种结局** — 回调环只有两个（外加类级的 `:execute`），`:perform` 与 `:enqueue`
   都带 `skip_after_callbacks_if_terminated: true`，所以 `before_perform` 里被 halt 的作业**不会**抛异常、也不会执行
   `perform`，只会在 `Instrumentation#halted_callback_hook` 里留下 `payload[:aborted] = true` 让日志能解释"为什么什么都没干"。
   异常侧是 `ActiveSupport::Rescuable` 的分层：`retry_on` 在 `executions < attempts` 时用 `determine_delay` 算延迟再
   `retry_job`（`ensure` 里还会把 `scheduled_at`/`queue_name`/`priority` 还原回去，避免重试污染当前实例），
   次数用完且没给块就原样 `raise` 交还后端，`discard_on` 则只 `instrument :discard` 加 `run_after_discard_procs`，不再往外抛。（[已发布：retry_on 与 discard_on](/posts/activejob-retry-discard/)）
   - `activejob/lib/active_job/callbacks.rb:28` — `define_callbacks :perform` / `:enqueue`：都带 `skip_after_callbacks_if_terminated: true`（类级的 `:execute` 在 `activejob/lib/active_job/callbacks.rb:24`）
   - `activejob/lib/active_job/exceptions.rb:64` — `retry_on(*exceptions, wait: 3.seconds, attempts: 5, jitter: JITTER_DEFAULT)`：`executions_for` 计数 + `determine_delay`
   - `activejob/lib/active_job/exceptions.rb:171` — `determine_delay`：`:polynomially_longer` 是 `executions**4 + jitter + 2`；注：文档注释写"默认 15%"，代码里 `retry_jitter` 的默认值是 `0.0`（`activejob/lib/active_job/exceptions.rb:11`）
   - `activejob/lib/active_job/instrumentation.rb:47` — `halted_callback_hook`：置 `@_halted_callback_hook_called`，最终变成 `payload[:aborted]`

5. **适配器：两个方法的接口，四种自带实现** — `AbstractAdapter` 整个文件 25 行，只声明 `enqueue`/`enqueue_at` 和 `stopping?`，
   后者是 8.1 Continuation 能用起来的唯一约定（适配器不主动杀作业，只被轮询）。`AsyncAdapter` 是最容易被误用的一个：
   它把作业包进 `JobWrapper`，**在入队时就 `job.serialize`**（为了和其他后端保持"序列化 bug 早暴露"的一致性），
   再丢给 `Concurrent::ThreadPoolExecutor`，`max_threads` 默认取 `RAILS_MAX_THREADS`、队列无上限、
   `fallback_policy: :caller_runs`，所以长作业会挤死短作业；`shutdown` 只是 `executor.shutdown` 加一次
   `wait_for_termination`，这正是"优雅关闭"在这套代码里的全部含义。`InlineAdapter` 把 `serialize` 之后立刻
   `Base.execute`（连延迟都不支持，`enqueue_at` 直接 `NotImplementedError`），`TestAdapter` 则把 hash 收进
   `enqueued_jobs` 数组，`perform_enqueued_jobs` 为真时才真的执行。（[已发布：Queue adapter](/posts/activejob-queue-adapters/)）
   - `activejob/lib/active_job/queue_adapters/abstract_adapter.rb:9` — `AbstractAdapter`：`enqueue`/`enqueue_at` 抛 `NotImplementedError`，`stopping?` 读 `@stopping`
   - `activejob/lib/active_job/queue_adapters/async_adapter.rb:63` — `JobWrapper`：构造时 `provider_job_id = SecureRandom.uuid` 并 `job.serialize`，`perform` 里 `Base.execute`
   - `activejob/lib/active_job/queue_adapters/inline_adapter.rb:14` — `InlineAdapter#enqueue`：`Base.execute(job.serialize)`，同步执行完才返回，`enqueue_at` 直接 `NotImplementedError`
   - `activejob/lib/active_job/queue_adapters/test_adapter.rb:28` — `TestAdapter#enqueue` → `perform_or_enqueue`：要么记进 `enqueued_jobs`，要么真的跑

6. **事务与入队时机：回滚之后作业去哪了** — `enqueue_after_transaction_commit` 是一个 per-class 的
   `class_attribute`，默认 `false`；为真时 `raw_enqueue` 被覆盖成"先把 `successfully_enqueued` 置真、把真正的入队
   挂到 `ActiveRecord.after_all_transactions_commit` 上、进块后再置回 false 并 `super`"。所以 `perform_later`
   会照常返回作业实例，而**回滚时那个块根本不会执行，作业被静默丢弃**——这是设计意图，不是 bug，也是"事务里发邮件"
   这类事故最常见的形态。三个容易踩的细节：Rails 只在 Active Record 存在时才 include 这个模块；全局配置项被
   故意从 railtie 的批量赋值里摘掉了（它不能被设到 `ActiveJob::Base` 上），只能逐类设；反过来，写在 `after_commit`
   里的 `perform_later` 已经没有开启的事务了，不会被再延迟一层。（[已发布：入队时机](/posts/activejob-enqueue-after-commit/)）
   - `activejob/lib/active_job/enqueuing.rb:53` — `class_attribute :enqueue_after_transaction_commit, default: false`：per-class，无全局开关
   - `activejob/lib/active_job/enqueue_after_transaction_commit.rb:25` — 覆盖的 `raw_enqueue`：`successfully_enqueued = true` → `after_all_transactions_commit` → 置回 false 再 `super`
   - `activejob/lib/active_job/enqueue_after_transaction_commit.rb:15` — `perform_all_later`：按 `enqueue_after_transaction_commit` 分两堆，否则批量入队会绕过 per-job 设置
   - `activejob/lib/active_job/railtie.rb:29` — initializer：只有 `active_record` 的 load hook 触发时才 include `EnqueueAfterTransactionCommit`

7. **Continuation（8.1 新增）：可中断、可恢复的 step** — `include ActiveJob::Continuable` 之后，`perform` 里可以用
   `step(:name) { |step| ... }` 声明阶段，进度只序列化两样东西：已完成 step 的**名字列表**和当前 step 的
   `[name, cursor]`（`to_h`），恢复时 `completed` 里的直接 skip，`current` 用 cursor 重建 `Step` 交回给代码，
   "从哪继续"这件事最终仍由你的 `find_each(start: step.cursor)` 决定。中断是**协作式**的：只在 checkpoint
   （每个 step 开始前、以及 `set!`/`advance!`/`checkpoint!` 时）轮询 `queue_adapter.stopping?`，为真就抛
   `Continuation::Interrupt`——它继承 `Exception` 而非 `StandardError`，所以业务里的 `rescue => e` 抓不住它，
   `around_perform :continue` 会把它转成一次 `retry_job(wait: 5.seconds)`（`max_resumptions` 默认不限）；
   `isolated: true` 的 step 则保证每次执行只跑一个阶段，进度在阶段开始前就已落盘。（[已发布：Continuation](/posts/activejob-continuation/)）
   - `activejob/lib/active_job/continuable.rb:36` — `step(name, start:, isolated:, &block)`：支持块或方法名，进入前 `continuation.advanced?` 就先 `checkpoint!`
   - `activejob/lib/active_job/continuable.rb:52` — `serialize` / `deserialize`：往 job data 里加 `"continuation"` 与 `"resumptions"` 两个 key
   - `activejob/lib/active_job/continuable.rb:62` — `checkpoint!` / `interrupt!`：`queue_adapter.stopping?` 才中断，抛的是 `Continuation::Interrupt`
   - `activejob/lib/active_job/continuation.rb:235` — `to_h`：只序列化 `{"completed" => [...], "current" => [name, cursor]}`

8. **可观测性：`*.active_job` 事件与 LogSubscriber** — 所有事件都由 `Instrumentation#instrument` 统一发，
   payload 恒带 `job` 与 `adapter`，块结束后补 `aborted`；`perform_start` 在 `_perform_job` 的 `super` 前发，
   `perform` 包住整个 `perform_now`，因为 `rescue_with_handler` 在里层，所以**只有真正没被处理的异常**
   才会让 `perform.active_job` 带上 `exception_object`——用这个字段统计失败率时，被 `retry_on` 吃掉的那次不会出现。
   日志侧 `LogSubscriber` 把每个事件映射成一行（`perform` 那行带 `event.duration` 与清理过的 backtrace），
   `Logging` 负责给 tag 里塞进类名与 `job_id`；本 gem 里没有 SQL、没有队列深度，`Solid Queue` 这类后端完全在
   gem 之外——它能核对的边界只有三样：适配器收到的是 `serialize` 的 hash、中断协议是 `stopping?`、
   事件名固定为 `*.active_job`。（[已发布：job 的可观测性](/posts/activejob-observability/)）
   Queue 侧的 PostgreSQL 细节见 [Solid Queue 与 PostgreSQL](/posts/solid-queue-postgres/)。
   - `activejob/lib/active_job/instrumentation.rb:25` — `perform_now`：`instrument(:perform) { super }`，8.1 起 instrumentation 在这一层
   - `activejob/lib/active_job/instrumentation.rb:29` — `instrument`：payload 补 `job`/`adapter`，块后补 `aborted`
   - `activejob/lib/active_job/instrumentation.rb:6` — `instrument_enqueue_all`：`enqueue_all.active_job` 的 payload 是 `adapter`/`jobs`/`enqueued_count`
   - `activejob/lib/active_job/log_subscriber.rb:86` — `perform(event)`：`exception_object` → error 行，`aborted` → "halted" 行，否则 info 行

## 阅读顺序

**1 → 2 → 3** 是主干，顺序不能变：1 给出 `raw_enqueue` 这个唯一的出口，2 说明从出口出去的到底是什么字节，
3 说明这些字节怎么变回对象并跑起来；跳过 2 直接读 3，`deserialize_arguments_if_needed` 会像一个没有来由的懒加载。
**4 与 5 可以并行**：4 全在"一次执行内部"发生（回调环、`rescue_from`、`retry_job`），5 全在"一次执行之外"发生
（线程池、`stopping?`、`enqueued_jobs`），两者唯一的交点是 `Base.execute`——4 讲它里面，5 讲谁调它。
**6 必须读过 1**：它覆盖的正是 `raw_enqueue`，不知道原方法长什么样就没法理解那个"先置真、进块再置回 false"的写法。
**7 必须读过 4 和 5**：它的恢复靠 `retry_job`（4 章）加上 `queue_adapter.stopping?`（5 章），没有这两个前提，
`Continuation::Interrupt` 看起来就像凭空冒出来的一次重试。**8 最后读**，它同时解释 5 的 `adapter` 字段、
4 的 `aborted` 字段和 3 的"异常在哪一层被吃掉"，读完再回头看第 3 章的 `execute`，就明白为什么 8.1 要把
instrumentation 挪到实例侧：只有那一层才既包住 `rescue_with_handler`，又拿得到 `queue_adapter`。

一段自检脚本，读完 1-3 就该跑得动（只依赖 `active_job`，不需要 Rails，也不需要任何队列后端）：

```ruby
require "active_job"
require "logger"
ActiveJob::Base.logger = Logger.new(IO::NULL)
ActiveJob::Base.queue_adapter = :test

class ProbeJob < ActiveJob::Base
  def perform(tag, options)
    warn "perform tag=#{tag.inspect} options=#{options.inspect}"
  end
end

ActiveSupport::Notifications.subscribe("perform.active_job") { |name, *| puts "event=#{name}" }

job = ProbeJob.perform_later("a", tags: [:x])
p job.serialize["arguments"]
ActiveJob::Base.execute(job.serialize)
```

输出应该是 `["a", {"tags"=>[{"_aj_serialized"=>"ActiveJob::Serializers::SymbolSerializer", "value"=>"x"}], "_aj_ruby2_keywords"=>["tags"]}]`，
接着一行 `perform tag="a" options={:tags=>[:x]}`，最后才是 `event=perform.active_job`——符号 key 能原样回来是因为
`_aj_ruby2_keywords`，适配器收到的确实只有这个 hash，`perform` 也确实在事件内部执行。想验证第 7 章，把 `Continuable`
混进同一个作业，然后手工把 job data 的 `"continuation"` 改成 `{"completed" => ["a"]}` 再 `execute` 一次：
第一个 step 会被 skip，只打印第二个——这就是"从哪继续"的全部机制，`resumptions` 只是计数。

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（Rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `activejob/lib/active_job/enqueuing.rb` | L53、L81、L112、L126、L132 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/enqueuing.rb#L53) |
| `activejob/lib/active_job/arguments.rb` | L34、L38、L159、L191 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/arguments.rb#L34) |
| `activejob/lib/active_job/execution.rb` | L26、L45、L65 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/execution.rb#L26) |
| `activejob/lib/active_job/core.rb` | L69、L160 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/core.rb#L69) |
| `activejob/lib/active_job/callbacks.rb` | L24、L28 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/callbacks.rb#L24) |
| `activejob/lib/active_job/exceptions.rb` | L11、L64、L171 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/exceptions.rb#L11) |
| `activejob/lib/active_job/instrumentation.rb` | L6、L25、L29、L47 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/instrumentation.rb#L6) |
| `activejob/lib/active_job/queue_adapters/abstract_adapter.rb` | L9 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/queue_adapters/abstract_adapter.rb#L9) |
| `activejob/lib/active_job/queue_adapters/async_adapter.rb` | L63 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/queue_adapters/async_adapter.rb#L63) |
| `activejob/lib/active_job/queue_adapters/inline_adapter.rb` | L14 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/queue_adapters/inline_adapter.rb#L14) |
| `activejob/lib/active_job/queue_adapters/test_adapter.rb` | L28 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/queue_adapters/test_adapter.rb#L28) |
| `activejob/lib/active_job/enqueue_after_transaction_commit.rb` | L15、L25 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/enqueue_after_transaction_commit.rb#L15) |
| `activejob/lib/active_job/railtie.rb` | L29 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/railtie.rb#L29) |
| `activejob/lib/active_job/continuable.rb` | L36、L52、L62 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/continuable.rb#L36) |
| `activejob/lib/active_job/continuation.rb` | L235 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/continuation.rb#L235) |
| `activejob/lib/active_job/log_subscriber.rb` | L86 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/log_subscriber.rb#L86) |

<!-- source-index:end -->
