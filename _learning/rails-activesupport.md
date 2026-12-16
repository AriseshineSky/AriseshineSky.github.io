---
title: Active Support 工具箱研究
icon: fas fa-toolbox
blurb: Callbacks、Concern、Notifications、CurrentAttributes、Cache、MessageVerifier 这些“Rails 的地基”逐条拆开：它们不依赖 Rails，却决定了 Rails 每个组件的写法。
order: 7
group: rails
---

Active Support 是 Rails 的地基，但在依赖图里它是最下面的一层：`railties`、`activerecord`、`actionpack`、
`actionview`、`activejob`、`actionmailer`、`actioncable` 的 gemspec 都依赖 `activesupport`，而
`activesupport.gemspec` 的 runtime 依赖只有 `i18n`、`tzinfo`、`concurrent-ruby`、`minitest`、`json`、`logger`
这类通用库，没有任何一个 Rails 组件。它不知道 Rails 是什么，所以这些能力可以被任何 Ruby 程序单独拿走用。

这也是为什么读 Rails 组件时总会撞到它：`ActiveRecord::Base` 的回调、`ActionController` 里的 `Current`、
`ActiveJob` 的 `instrument`、`ActionMailer` 的签名，最后都落到这个 gem。把工具箱读一遍，等于拿到 Rails
各组件共用的一套词汇：Concern 定义"怎么混入"，Callbacks 定义"怎么围绕一段代码插逻辑"，
Notifications 定义"怎么观测"，CurrentAttributes 定义"请求内全局变量放在哪"。

这个专栏分两条线。一条是 `core_ext`：对 Ruby 核心类的补丁（`blank?`、`delegate`、`Time.zone` 等），
它们决定了 Rails 里那些"看起来像语法"的写法；另一条是"工具箱"本身：Concern、Callbacks、
Notifications、CurrentAttributes、Cache、MessageVerifier、TimeZone 这些独立模块，它们才是各组件真正的公共骨架。
每条结论都尽量落到一个具体方法和一行代码上，而不是停在 API 说明。

对照版本：**Rails 8.1.3**（本机路径 `/home/sky/.rbenv/versions/3.3.8/lib/ruby/gems/3.3.0/gems/activesupport-8.1.3`）。
文中所有 `path:line` 都在该版本下用 `sed -n 'LINEp'` 逐条核对过；行号只对 8.1.3 有效，换版本会漂。

## 分章

1. **`ActiveSupport::Concern`** —— 三段式在 `append_features` 里：base 若也是 Concern，就把它塞进
   `@_dependencies` 并返回 `false`（延迟到最终 include 才展开）；否则按依赖顺序 include、`super`、
   extend `ClassMethods`、再 `class_eval` 收集好的 `included` 块。`included`/`class_methods` 分别登记
   block 与生成 `ClassMethods` 模块，`concerning` 只是 `const_set` + `extend Concern` + `include` 的语法糖；
   入口 `activesupport/lib/active_support/concern.rb:129`、`activesupport/lib/active_support/concern.rb:158`、
   `activesupport/lib/active_support/concern.rb:209`、`activesupport/lib/active_support/core_ext/module/concerning.rb:114` （[已发布：Concern 的三段式](/posts/activesupport-concern/)；前置：[include/extend/prepend 与方法查找链](/posts/ruby-include-extend-prepend-lookup/)）
2. **`Callbacks`** —— `define_callbacks` 用 `module_eval` 现场生成 `_run_<name>_callbacks` 与
   `_run_<name>_callbacks!`，链非空时把前者 alias 成后者，所以"没注册回调"的路径只是一次空方法调用；
   8.1.3 里已经没有老版本的 `__run_callbacks__`，执行入口是 `run_callbacks`。`compile` 从链尾往头注入，
   before/after 收进同一层的数组（before 用 `unshift` 保序，after 用 `push`），只有 around 才新建一层
   `CallbackSequence`——源码注释明说这是为了避免把所有回调套成嵌套 lambda；`set_callback` 先对 self 与
   descendants 各 dup 一份链再 append，`skip_callback` 靠 `duplicates?` 匹配后删除。
   入口 `activesupport/lib/active_support/callbacks.rb:903`、`activesupport/lib/active_support/callbacks.rb:97`、
   `activesupport/lib/active_support/callbacks.rb:615`、`activesupport/lib/active_support/callbacks.rb:739` （[已发布：Callbacks 的五方法](/posts/activesupport-callbacks/)）
3. **`Notifications` 与 `Rails.event`** —— `Notifications.instrument` 先查 `notifier.listening?`，没人订阅就
   直接 yield，连 instrumenter 都不创建；`subscribe` 把 String 与 Regexp 分表存放，字符串走精确查表，
   其余靠 `matches?`，`Fanout` 对多个订阅者逐条 rescue 后聚合成 `InstrumentationSubscriberError`。
   Instrumenter 把 handle 的 start/finish 做成一对，异常时把 `exception` 与 `exception_object` 塞回 payload
   再 finish。8.1 提供的结构化事件接口 `EventReporter`（`Rails.event` 的底座）不再传 start/finish，
   而是一次 `notify` 组装 `{name, payload, tags, context, timestamp, source_location}` 交给 `emit`，
   订阅时可以带 filter 只收子集。
   入口 `activesupport/lib/active_support/notifications.rb:208`、`activesupport/lib/active_support/notifications.rb:244`、
   `activesupport/lib/active_support/notifications/instrumenter.rb:54`、`activesupport/lib/active_support/event_reporter.rb:363` （[已发布：Notifications：没人订阅时几乎不花钱](/posts/activesupport-notifications/)）
4. **`CurrentAttributes` 与 `IsolatedExecutionState`** —— 属性实例不直接挂 `Thread.current`，而是按类名放进
   `ExecutionContext` 的 `current_attributes_instances` Hash（`current_instances`），这个 record 又存在
   `IsolatedExecutionState[:active_support_execution_context]`。后者默认 `:thread` 隔离，存储是
   `Thread.attr_accessor :active_support_execution_state`；把 `config.active_support.isolation_level` 设成
   `:fiber` 后 scope 换成 `Fiber`，这就是"线程/Fiber 隔离"的全部机关。`before_reset` 只是
   `set_callback :reset, :before`，`reset` 用 `run_callbacks :reset` 恢复默认值；真正的触发点是 executor：
   `to_run` 里 push，`to_complete` 里 `clear_all` 加 pop。
   入口 `activesupport/lib/active_support/current_attributes.rb:145`、`activesupport/lib/active_support/current_attributes.rb:169`、
   `activesupport/lib/active_support/isolated_execution_state.rb:31`、`activesupport/lib/active_support/railtie.rb:61` （[已发布：CurrentAttributes](/posts/activesupport-current-attributes/)）
5. **`Cache`** —— `Store#fetch` 不持锁：先 `read_entry`，命中就返回（版本不匹配或反序列化失败按 miss 处理），
   未命中才执行 block 再写回，所以并发下同一 key 的多个进程会同时算。`race_condition_ttl` 不是锁：它把刚过期
   entry 的 `expires_at` 往后推 `race_ttl` 秒，并以 `expires_in: race_ttl * 2` 重新写回，让其他读者先拿旧值
   （`handle_expired_entry`）。MemoryStore 的同步只到单次 `@data` 读写（`read_entry`/`write_entry` 各包一次
   Monitor），值用 `DupCoder` 处理：字符串直接 dup、其余 `Marshal.dump`（Numeric 与 `true` 原样留在 Entry 里），
   读回时靠 `"\x04\x08"` 魔数判断是不是 Marshal 流。
   入口 `activesupport/lib/active_support/cache.rb:452`、`activesupport/lib/active_support/cache.rb:1095`、
   `activesupport/lib/active_support/cache/memory_store.rb:34`、`activesupport/lib/active_support/cache/memory_store.rb:216` （[已发布：Cache 的 fetch 与 race_condition_ttl](/posts/activesupport-cache-fetch/)）
6. **签名与加密** —— `KeyGenerator#generate_key` 就是 PBKDF2-HMAC 的派生函数（默认 `2**16` 轮、64 字节）；
   8.1.3 里没有名为 `derive_key` 的方法，key 派生统一走这个入口。`MessageVerifier#generate`
   走 `create_message`：先 `serialize_with_metadata`（有 purpose/expires 时套 metadata envelope，否则原样序列化）
   再签名；`verify` 把格式、序列化、内容三类失败都抛成 `InvalidSignature`，`verified` 则用 `catch_and_ignore`
   把格式与内容错误吞成 `nil`。`MessageEncryptor#encrypt_and_sign` 在非 AEAD 模式下还会用 `MessageVerifier`
   对密文再签一次以防 padding oracle，purpose 的比对发生在解包阶段。
   入口 `activesupport/lib/active_support/key_generator.rb:41`、`activesupport/lib/active_support/message_verifier.rb:310`、
   `activesupport/lib/active_support/messages/metadata.rb:30`、`activesupport/lib/active_support/message_encryptor.rb:220` （[已发布：MessageVerifier](/posts/activesupport-message-verifier/)）
7. **时间** —— `Time.zone` 根本不是 Ruby 的时区：getter 只是 `IsolatedExecutionState[:time_zone] || zone_default`，
   setter 把字符串或偏移经 `find_zone!` 解析成 `ActiveSupport::TimeZone` 存进同一个 execution state。
   `TimeZone` 只是 name、可选 utc_offset 加 tzinfo 句柄（`initialize` 里 `find_tzinfo`），换算交给 tzinfo 的
   `utc_to_local`/`local_to_utc`；`TimeWithZone` 同时握着 `@utc` 与 `@time`（本地 naive Time），缺哪个就用
   `incorporate_utc_offset` 现算，`zone`/`utc_offset` 查 `period`，所以它像"带时区的 Time"，实际是两个 Time
   加一个 period。`TravelHelpers#travel_to` 用 SimpleStubs 给 `Time.now`、`Time.new`、`Date.today`、
   `DateTime.now` 打补丁，并先把目标时间 `getlocal` 到系统时区再 stub。
   入口 `activesupport/lib/active_support/core_ext/time/zones.rb:14`、`activesupport/lib/active_support/values/time_zone.rb:310`、
   `activesupport/lib/active_support/time_with_zone.rb:51`、`activesupport/lib/active_support/testing/time_helpers.rb:133` （[已发布：时间与时区](/posts/activesupport-time-zones/)）
8. **core_ext 里最值得读的几个** —— `Module#delegate` 只是薄壳，真正生成代码的是
   `ActiveSupport::Delegation.generate`（`def delegate` 把 `caller_locations(1, 1).first` 传进去用于报错定位）；
   `Object#blank?` 就是 `respond_to?(:empty?) ? !!empty? : false`，再由 String/Numeric/NilClass/FalseClass
   各自覆盖；`Inflector#pluralize` 是规则表加正则替换；`BroadcastLogger#broadcast_to` 只是往数组里 concat，
   `<<`、`add`、`debug` 这些 `LOGGER_METHODS` 由 `class_eval` 生成后走 `dispatch` 逐个转发，其余靠
   `method_missing`；`dispatch` 让 block 只在第一个 logger 上执行一次，后续 logger 复用返回值。
   入口 `activesupport/lib/active_support/core_ext/module/delegation.rb:160`、`activesupport/lib/active_support/core_ext/object/blank.rb:18`、
   `activesupport/lib/active_support/inflector/methods.rb:33`、`activesupport/lib/active_support/broadcast_logger.rb:92` （[已发布：core_ext 精选](/posts/activesupport-core-ext/)）

标 (待写) 的章节是已规划、正文尚未发布的篇目，这里只给入口，不给文章链接。

## 阅读顺序

1. 先读第 1、2 章。Concern 与 Callbacks 是 Rails 内部最常见的两套元编程手法，读完再回头看
   `ActiveRecord::Base` 里的 `define_callbacks :save` 会轻松很多。
2. 再读第 3、4 章。Notifications 与 CurrentAttributes 都属于"执行上下文"：一个负责观测，一个负责存值，
   二者都挂在 executor 的 push/pop 上，对照读能看清一次请求的边界。
3. 第 5、6 章偏工程。cache 的并发语义与签名/加密的 metadata 设计，是出事故时最需要细节的两块。
4. 第 7、8 章按需查。时区是 Rails 里最容易写错的一节；core_ext 那章更像字典，遇到具体写法再回来翻。
5. 验证方式：任选一个入口用 `sed -n 'LINEp'` 对一遍，再在 `bin/rails runner` 里用
   `ActiveSupport::Notifications.subscribe` 或 `Time.use_zone` 跑一个小实验。只有能复现的结论才算读完。

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（Rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `activesupport/lib/active_support/concern.rb` | L129、L158、L209 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/concern.rb#L129) |
| `activesupport/lib/active_support/core_ext/module/concerning.rb` | L114 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/core_ext/module/concerning.rb#L114) |
| `activesupport/lib/active_support/callbacks.rb` | L97、L615、L739、L903 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/callbacks.rb#L97) |
| `activesupport/lib/active_support/notifications.rb` | L208、L244 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/notifications.rb#L208) |
| `activesupport/lib/active_support/notifications/instrumenter.rb` | L54 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/notifications/instrumenter.rb#L54) |
| `activesupport/lib/active_support/event_reporter.rb` | L363 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/event_reporter.rb#L363) |
| `activesupport/lib/active_support/current_attributes.rb` | L145、L169 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/current_attributes.rb#L145) |
| `activesupport/lib/active_support/isolated_execution_state.rb` | L31 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/isolated_execution_state.rb#L31) |
| `activesupport/lib/active_support/railtie.rb` | L61 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/railtie.rb#L61) |
| `activesupport/lib/active_support/cache.rb` | L452、L1095 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/cache.rb#L452) |
| `activesupport/lib/active_support/cache/memory_store.rb` | L34、L216 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/cache/memory_store.rb#L34) |
| `activesupport/lib/active_support/key_generator.rb` | L41 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/key_generator.rb#L41) |
| `activesupport/lib/active_support/message_verifier.rb` | L310 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/message_verifier.rb#L310) |
| `activesupport/lib/active_support/messages/metadata.rb` | L30 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/messages/metadata.rb#L30) |
| `activesupport/lib/active_support/message_encryptor.rb` | L220 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/message_encryptor.rb#L220) |
| `activesupport/lib/active_support/core_ext/time/zones.rb` | L14 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/core_ext/time/zones.rb#L14) |
| `activesupport/lib/active_support/values/time_zone.rb` | L310 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/values/time_zone.rb#L310) |
| `activesupport/lib/active_support/time_with_zone.rb` | L51 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/time_with_zone.rb#L51) |
| `activesupport/lib/active_support/testing/time_helpers.rb` | L133 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/testing/time_helpers.rb#L133) |
| `activesupport/lib/active_support/core_ext/module/delegation.rb` | L160 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/core_ext/module/delegation.rb#L160) |
| `activesupport/lib/active_support/core_ext/object/blank.rb` | L18 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/core_ext/object/blank.rb#L18) |
| `activesupport/lib/active_support/inflector/methods.rb` | L33 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/inflector/methods.rb#L33) |
| `activesupport/lib/active_support/broadcast_logger.rb` | L92 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/broadcast_logger.rb#L92) |

<!-- source-index:end -->
