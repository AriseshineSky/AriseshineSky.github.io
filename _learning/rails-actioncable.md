---
title: Action Cable 研究
icon: fas fa-plug
blurb: WebSocket 在 Rails 里怎么落地：从 rack 入口升级连接、Connection/Channel 的状态机、streams 与 broadcasting 的命名、三套订阅适配器，以及 8.x 默认的 Solid Cable。
order: 14
group: rails
---

Action Cable 不是"另一个服务器"，它是挂在同一个 rack app 上的一个 websocket 端点：`ActionCable.server` 在 engine 的 initializer 里被 mount 到 `/cable`，走的就是 Rails 自己的路由表，和普通请求共享同一个进程、同一个 executor。它做的最"非常规"的事只有一件——一个请求进来之后不再返回响应体，而是在 `env["rack.hijack"]` 上把 socket 抢过来自己管读写，从此脱离 rack 的请求/响应循环。所以"Action Cable 服务器"这个词在源码里对应的就是一个 `call(env)` 方法，没有独立的监听端口，也没有独立的进程模型。

因此它的难点不在协议层（WebSocket 握手与帧解析全交给 `websocket-driver`，Action Cable 只喂 JSON），而在**广播怎么跨进程**。进程内的 `stream_from` 只是往一张 `SubscriberMap` 里塞一个回调，成本接近零；但 `broadcast` 的调用方可能是 web 进程、`rails console`、后台 job，甚至另一台机器，而订阅者坐在这个进程的 event loop 上。于是每台服务器之间必须有第二条通道：Redis 的 pubsub、Postgres 的 `LISTEN/NOTIFY`，或者 Solid Cable 那种"把消息写进表、所有进程轮询"的做法。这条通道决定了消息延迟、进程重启后订阅要不要重建、以及 `channel_prefix` 为什么不是可选项。

读的顺序也由此决定：先读**一条连接怎么被建立、怎么被拆掉**（1 到 3 章），再读**一条消息怎么从广播端走到某个 socket**（4 到 5 章），最后才是并发与横向扩展（6、7 章）。有两个概念错一次就会浪费一整天：`stream_from` 的 key 与 `broadcast` 的 key 是同一个字符串，差一个字符就永远收不到，而且不报错；`worker_pool_size` 限的是 channel action 与回调的并发数，不是连接数，也不是消息数。

对照版本：**actioncable 8.1.3**（本机 `/home/sky/.rbenv/versions/3.3.8/lib/ruby/gems/3.3.0/gems/actioncable-8.1.3`，Ruby 3.3.8），文中所有 `path:line` 都按该版本用 `sed -n` 逐条核对过，路径前缀省略版本号：`actioncable/lib/...` 实际对应 `actioncable-8.1.3/lib/...`。8.1 里 actioncable 自身几乎没有行为改动（8.1.3 的 CHANGELOG 是 "No changes"，8.1.0 只多两条：`stream_for` 接受组合 channel、Redis 订阅连接标识可为 nil），真正的变化在 gem 之外：`rails new` 会引入并执行 `solid_cable:install`，把 production 的 `config/cable.yml` 覆盖成 `adapter: solid_cable` 加 `polling_interval`，所以 8.x 新应用默认的生产 pubsub 不是 Redis。这一点会在第 7 章展开，因为它改变了"跨进程"这一层的默认答案。

## 分章

1. **rack 入口：`call` 之后就没有 HTTP 了** —— mount 让 `/cable` 直接指向 `ActionCable.server` 这个 rack app，因此所有握手请求都先经过 `Server::Base#call`：health check 命中就短路，否则起一个 3 秒心跳定时器，再把活交给 `config.connection_class.call.new(self, env).process`。注意它没有构造任何完整响应：判定 origin 与 websocket 可用之后走 `websocket.rack_response`，那是 `start_driver` 加 `[ -1, {}, [] ]`——`-1` 就是 rack 的"我已经接管 socket，别再给我拼响应"约定。接管动作在 `hijack_rack_socket`：优先 `env["rack.hijack"].call` 拿 io，退回 `env["rack.hijack_io"]`，然后把 io 挂进 `StreamEventLoop`，从此写入走 `write_nonblock`、可写性由 event loop 通知。读这一章要顺手记住两件事：health check 是 mount 之外的唯一 HTTP 出口；hijack 不可用时（比如 `async.callback` 缺失的 server）这条路径是静默失败的。（[已发布：连接与广播](/posts/actioncable-connection-channel/)）
   - `actioncable/lib/action_cable/engine.rb:67` — `mount ActionCable.server => config.action_cable.mount_path`，`internal: true` 且 `anchor: true`
   - `actioncable/lib/action_cable/server/base.rb:38` — `call(env)`：health check → `setup_heartbeat_timer` → `connection_class.new(self, env).process`
   - `actioncable/lib/action_cable/connection/client_socket.rb:71` — `rack_response`：`start_driver` 后返回 `[ -1, {}, [] ]`
   - `actioncable/lib/action_cable/connection/stream.rb:98` — `hijack_rack_socket`：`env["rack.hijack"].call`，回退到 `env["rack.hijack_io"]`

2. **连接生命周期：谁在哪个线程上跑 `connect`** —— `process` 是同步的（还在 rack 线程上），但它只做准入检查；真正的工作全部异步化：`on_open` 与 `on_close` 各自只调一次 `send_async`，把 `handle_open` / `handle_close` 丢进 worker pool。所以用户写的 `connect` 与 `disconnect` 跑在 worker 线程上，而不是 rack 线程，这也是 `ActiveRecord` 连接要在这里被专门管理的原因。`handle_open` 的顺序是固定的：记 protocol、调 `connect`、订阅 internal channel、发 welcome、`message_buffer.process!` 放出在握手期间缓冲的消息，最后才 `server.add_connection(self)`——顺序错一位就会丢消息或漏掉 `remote_connections` 的可达性。`handle_close` 基本上是反着的：先摘掉连接、`unsubscribe_from_all`、退订 internal channel，最后才 `disconnect`，所以 `disconnect` 里读不到任何 stream。标识符侧，`identified_by` 只是给每个名字挂一个 `attr_accessor` 并把名字记进 `identifiers`，`current_user` 之所以能用，是因为 `Channel::Base#delegate_connection_identifiers` 把同名方法委托回连接；`connection_identifier` 再把这些值拼成一个 gid 字符串，`action_cable/<gid>` 这个 internal channel 就是它。（[已发布：连接认证](/posts/actioncable-connection-authorization/)）
   - `actioncable/lib/action_cable/connection/base.rb:85` — `process`：`websocket.possible? && allow_request_origin?` 决定成功还是拒绝
   - `actioncable/lib/action_cable/connection/base.rb:199` — `handle_open`：`connect` → internal channel → welcome → `message_buffer.process!` → `add_connection`
   - `actioncable/lib/action_cable/connection/base.rb:164` — `on_close`：只 `send_async :handle_close`，回调在 worker pool 上执行
   - `actioncable/lib/action_cable/connection/identification.rb:21` — `identified_by`：`attr_accessor` 一个个挂上，再累进 `identifiers`

3. **Channel 状态机：三条命令与两个回调** —— 客户端发来的消息只有三种 `command`：`subscribe`、`unsubscribe`、`message`，路由在 `Subscriptions#execute_command`，`subscribe` 会从 identifier 里 `safe_constantize` 出 channel 类并要求它是 `Channel::Base` 的子类。channel 实例的构造是 `(connection, identifier, params)`，状态则由 `Channel::Base` 自己维护：`perform_action` 先从 data 里取 action，用 `action_methods`（公开实例方法减去 `internal_methods`）判定它是不是"用户声明的 action"——所以 `subscribed`、`unsubscribed`、`transmit` 不可能被远程调用，这是唯一的一道白名单；通过之后才 `instrument("perform_action.action_cable")` 并 `dispatch_action`。订阅侧 `subscribe_to_channel` 是 `run_callbacks :subscribe { subscribed }`，之后才处理 `reject_subscription?` 与 `ensure_confirmation_sent`；`unsubscribe_from_channel` 先把 `@unsubscribed` 置真再跑 `:unsubscribe` 回调，所以 `unsubscribed` 里 `stream_from` 会被直接 return。`periodic_timers` 就挂在这两个回调上：`after_subscribe` 起 timer、`after_unsubscribe` 关 timer，而 timer 的回调本身又是在 event loop 上排期、再 `worker_pool.async_exec` 到 worker 线程。（[已发布：Channel 生命周期](/posts/actioncable-channel-lifecycle/)）
   - `actioncable/lib/action_cable/channel/base.rb:184` — `perform_action`：`extract_action` + `processable_action?` + `perform_action.action_cable` 通知
   - `actioncable/lib/action_cable/channel/base.rb:199` — `subscribe_to_channel`：`run_callbacks :subscribe` 之后才 reject 或发确认
   - `actioncable/lib/action_cable/channel/base.rb:211` — `unsubscribe_from_channel`：先置 `@unsubscribed = true`，再 `run_callbacks :unsubscribe`
   - `actioncable/lib/action_cable/channel/periodic_timers.rb:60` — `start_periodic_timers`：每个 timer 交给 `connection.server.event_loop.timer`

4. **streams 与 broadcasting：一个字符串既是队列名也是订阅名** —— 这一层只有一个数据类型：broadcasting 就是一个字符串 key，等价于一个 pubsub 频道。`stream_from` 干的活是：`defer_subscription_confirmation!`、用 `worker_pool_stream_handler` 把用户回调包一层（保证回调在 worker 线程执行而不是卡住 event loop）、记进 `streams[broadcasting]`，最后 `connection.server.event_loop.post { pubsub.subscribe(...) }`——订阅动作必须回到 event loop 上做，因为它和 socket 的生命周期共享同一个线程。广播侧的 `Server::Broadcasting#broadcast` 只是一行 `broadcaster_for(...).broadcast`；`Broadcaster` 负责 coder（默认 JSON encode）与 `broadcast.action_cable` 通知，落点是 `server.pubsub.broadcast`，即"广播方只跟适配器说话，永远不知道有几个订阅者"。key 的设计有一条纪律：channel 侧要用 `stream_for model` 而不是手拼字符串，因为 `broadcasting_for` 是 `[channel_name] + Array(broadcastables)` 逐段 `to_gid_param`（否则 `to_param`）再用 `:` 拼起来的，模型一改名或一换主键，手写的 key 就静默失配。（[已发布：广播的完整路径](/posts/actioncable-broadcasting/)）
   - `actioncable/lib/action_cable/channel/streams.rb:90` — `stream_from`：`defer_subscription_confirmation!` + `streams[broadcasting] = handler`
   - `actioncable/lib/action_cable/server/broadcasting.rb:33` — `broadcast`：`broadcaster_for(broadcasting, coder:).broadcast(message)`
   - `actioncable/lib/action_cable/server/broadcasting.rb:52` — `Broadcaster#broadcast`：编码、instrument、`server.pubsub.broadcast`
   - `actioncable/lib/action_cable/channel/broadcasting.rb:24` — `broadcasting_for`：`[channel_name] + broadcastables` 逐段序列化后 `join(":")`

5. **订阅适配器：四个方法的三种语义** —— `SubscriptionAdapter::Base` 把契约压到四个方法：`broadcast`、`subscribe`、`unsubscribe`、`shutdown`，全是 `NotImplementedError`，差异不在接口而在两个语义点：subscribe 的成功回调何时触发，以及 broadcast 是否离开本进程。`Inline` 是纯内存的 `SubscriberMap`，broadcast 就在当前线程逐个调回调；`Async` 只是继承 Inline 并把 `add_subscriber` / `invoke_callback` 都 `event_loop.post` 出去，仍然是单进程，开发环境的默认值就是它，所以控制台里 `broadcast` 是看不到浏览器反应的（除非从 web 进程里的 console 发）。`Test` 继承 Async，额外把 payload 追加进 `broadcasts(channel)`，测试里断言的就是这个数组。`Redis` 用 `publish` 发、用一条独立连接 `SUBSCRIBE` 收，收消息的线程再把消息交给 `SubscriberMap#broadcast`；`PostgreSQL` 用 `NOTIFY` 发、用专用连接 `LISTEN` 收，靠 `wait_for_notify(1)` 的循环驱动，channel 名超过 63 字节会被 SHA1 化（Postgres 标识符长度限制）。共同点是 redis/postgres 的订阅都是**异步确认**的，这正是 `subscribe` 要多一个 `success_callback` 的原因。（[已发布：订阅适配器](/posts/actioncable-subscription-adapters/)）
   - `actioncable/lib/action_cable/subscription_adapter/base.rb:19` — `subscribe(channel, message_callback, success_callback = nil)`：成功回调的契约定义在这里
   - `actioncable/lib/action_cable/subscription_adapter/async.rb:23` — `invoke_callback`：`@event_loop.post { super }`，仅换线程不换进程
   - `actioncable/lib/action_cable/subscription_adapter/redis.rb:28` — `broadcast`：`redis_connection_for_broadcasts.publish(channel, payload)`
   - `actioncable/lib/action_cable/subscription_adapter/postgresql.rb:19` — `broadcast`：拼 `NOTIFY <channel>, '<payload>'` 并 escape

6. **worker pool：`worker_pool_size` 到底限什么** —— `Server::Worker` 是 `Concurrent::ThreadPoolExecutor` 的薄包装：`min_threads: 1`、`max_threads: max_size`、`max_queue: 0`。三处细节决定它的行为：`max_size` 来自 `config.worker_pool_size`（默认 4）；`max_queue: 0` 在 concurrent-ruby 里不是"不排队"而是"队列可无界增长"（0 表示不限长度），所以 `post` 既不会阻塞调用方也不会被拒，过载的表现不是背压，而是任务在队列里堆积、消息延迟变长；pool 是 per-process 且被 `Server::Base#worker_pool` 记忆化的，所有连接共用一个，不是一条连接一个。所以它限的是"同时执行的 connection 回调、channel action、stream handler"的数量，心跳 `beat` 反而在 event loop 上，不受它约束。`async_invoke` → `@executor.post` → `invoke` → `work`，`work` 用 `thread_mattr_accessor :connection` 标记当前连接，外面套两层 around 回调：`ActiveRecordConnectionManagement`（给 AR 的 logger 打 tag）与 engine 注册的 `app.executor.wrap(source: "application.action_cable")`。理解了这两层，`数据库连接池 ≥ worker_pool_size × 进程数` 这条要求就不是经验值了。（[已发布：worker pool](/posts/actioncable-worker-pool/)）
   - `actioncable/lib/action_cable/server/base.rb:91` — `worker_pool`：`Worker.new(max_size: config.worker_pool_size)`，进程内单例
   - `actioncable/lib/action_cable/server/worker.rb:21` — `initialize(max_size: 5)`：`min_threads: 1` / `max_queue: 0` 的 executor
   - `actioncable/lib/action_cable/server/worker.rb:52` — `async_invoke`：`@executor.post { invoke(...) }`，`invoke` 内套 `work(connection)`
   - `actioncable/lib/action_cable/server/configuration.rb:26` — `@worker_pool_size = 4`：默认值，不是 Worker 的 `max_size: 5` 默认值

7. **横向扩展：三种"第二通道"与 `channel_prefix`** —— 跨进程方案的区别只在"拿什么当 pubsub"。Redis：`publish` 广播、每个进程一条 `SUBSCRIBE` 连接，`listen` 里那个 `conn.subscribe("_action_cable_internal")` 是哨兵订阅——`on.subscribe` 拿到 count 为 1 时把 `@reconnect_attempt` 归零并跑完 `@when_connected` 里的回调，这样断线重连后订阅能自动补回来。Postgres：广播是 `NOTIFY`、订阅是 `LISTEN` 加 `wait_for_notify(1)` 的死循环线程，代价是一条被 Action Cable 独占的连接和一个 1 秒粒度的唤醒，好处是不用再引入一个中间件。Solid Cable：走的是同一条 adapter 装载路径（`config.pubsub_adapter` 直接 `require "action_cable/subscription_adapter/#{adapter}"`），所以 8.x 新应用里 `adapter: solid_cable` 与 `adapter: redis` 在 Action Cable 眼里完全等价；实现上是把消息写进表、每个进程按 `polling_interval` 轮询 id 增量，因此延迟由轮询间隔决定，但基础设施只需要那个已经在用的数据库。`channel_prefix` 则是 `[cable[:channel_prefix], channel].compact.join(":")`，给所有频道名加一层命名空间——同一台 Redis 上的两个应用、或 staging 与 production，不加前缀就会串台，而且串台是"收到别人的消息"这种最难查的故障。（[已发布：远程断开](/posts/actioncable-remote-connections/)）PostgreSQL 适配器的 `LISTEN/NOTIFY` 细节见 [Rails 到底用了 PostgreSQL 的哪些特性](/posts/rails-postgres-features/)。
   - `actioncable/lib/action_cable/subscription_adapter/channel_prefix.rb:25` — `channel_with_prefix`：`[cable[:channel_prefix], channel].compact.join(":")`
   - `actioncable/lib/action_cable/subscription_adapter/redis.rb:89` — `listen`：`conn.subscribe("_action_cable_internal")` 哨兵 + `on.message` 转发到 `broadcast`
   - `actioncable/lib/action_cable/subscription_adapter/postgresql.rb:88` — `listen`：`LISTEN` / `UNLISTEN` 由队列驱动，`wait_for_notify(1)` 收消息
   - `actioncable/lib/action_cable/server/configuration.rb:46` — `pubsub_adapter` 里的 `path_to_adapter = "action_cable/subscription_adapter/#{adapter}"`，Solid Cable 由此挂进来

## 阅读顺序

**1 → 2 → 3 是主干，按序读**：1 给出"这个端点长什么样"，2 给出"回调在哪个线程、按什么顺序触发"，3 给出"客户端发来一条消息之后发生什么"。跳过 1 直接读 3 的代价是看不懂 `defer_subscription_confirmation!` 为什么要存在——确认包要从 hijack 出来的 socket 上写回去，不先知道 socket 是抢来的，这个方法看起来只是绕。

**4 与 5 必须连着读**：4 讲 key 怎么产生（`stream_from` 与 `broadcasting_for`），5 讲 key 怎么被送到另一个进程（publish/notify）。中间那条缝就是最常见的线上问题：`stream_from "comments_for_#{id}"` 与 `broadcast "comments_#{id}"` 各自都"没问题"，合起来永远收不到。读完 5 再回头验证 4 的 `worker_pool_stream_handler`，会看清"订阅回调也在 worker 线程上"这件事是刻意设计的，不是顺手。

**6 可以在 2 之后任意时候插入**：它解释 2 里那些 `send_async` 落到哪里，也解释 3 里 periodic timer 为什么要再从 event loop 跳到 worker pool。**7 最后读**：它是把 5 的单机语义扩展到多机，`channel_prefix`、`_action_cable_internal` 哨兵、Solid Cable 的轮询间隔都只有在"已经理解一个进程内怎么走"之后才有意义。

一条不依赖 Redis 的自检路径：把 `config/cable.yml` 设成 `adapter: async`，用 `ActionCable::Channel::TestCase` 订阅一个 channel、断言 `stream_from` 的 key，再在同一个进程里 `broadcast` 同一个 key，应该能收到；换成另一个进程广播就必然收不到——这一步是 7 章要解决的起点，而不是 bug。要看真正的跨进程行为，把 adapter 换成 `postgresql` 并开两个进程，观察 `LISTEN` 的连接数与 `wait_for_notify` 的唤醒节奏。

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（Rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `actioncable/lib/action_cable/engine.rb` | L67 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/engine.rb#L67) |
| `actioncable/lib/action_cable/server/base.rb` | L38、L91 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/server/base.rb#L38) |
| `actioncable/lib/action_cable/connection/client_socket.rb` | L71 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/connection/client_socket.rb#L71) |
| `actioncable/lib/action_cable/connection/stream.rb` | L98 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/connection/stream.rb#L98) |
| `actioncable/lib/action_cable/connection/base.rb` | L85、L164、L199 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/connection/base.rb#L85) |
| `actioncable/lib/action_cable/connection/identification.rb` | L21 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/connection/identification.rb#L21) |
| `actioncable/lib/action_cable/channel/base.rb` | L184、L199、L211 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/channel/base.rb#L184) |
| `actioncable/lib/action_cable/channel/periodic_timers.rb` | L60 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/channel/periodic_timers.rb#L60) |
| `actioncable/lib/action_cable/channel/streams.rb` | L90 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/channel/streams.rb#L90) |
| `actioncable/lib/action_cable/server/broadcasting.rb` | L33、L52 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/server/broadcasting.rb#L33) |
| `actioncable/lib/action_cable/channel/broadcasting.rb` | L24 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/channel/broadcasting.rb#L24) |
| `actioncable/lib/action_cable/subscription_adapter/base.rb` | L19 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/subscription_adapter/base.rb#L19) |
| `actioncable/lib/action_cable/subscription_adapter/async.rb` | L23 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/subscription_adapter/async.rb#L23) |
| `actioncable/lib/action_cable/subscription_adapter/redis.rb` | L28、L89 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/subscription_adapter/redis.rb#L28) |
| `actioncable/lib/action_cable/subscription_adapter/postgresql.rb` | L19、L88 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/subscription_adapter/postgresql.rb#L19) |
| `actioncable/lib/action_cable/server/worker.rb` | L21、L52 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/server/worker.rb#L21) |
| `actioncable/lib/action_cable/server/configuration.rb` | L26、L46 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/server/configuration.rb#L26) |
| `actioncable/lib/action_cable/subscription_adapter/channel_prefix.rb` | L25 | [查看](https://github.com/rails/rails/blob/v8.1.3/actioncable/lib/action_cable/subscription_adapter/channel_prefix.rb#L25) |

<!-- source-index:end -->
