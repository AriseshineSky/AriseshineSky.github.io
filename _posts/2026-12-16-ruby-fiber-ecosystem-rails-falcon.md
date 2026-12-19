---
title: "Ruby Fiber 生态实战：Scheduler、Async、Falcon 与 Rails 全链路"
date: 2026-12-16 16:00:00 -0600
categories: [ruby, internals]
tags: [ruby, fiber, fiber-scheduler, async, falcon, rails, io, performance, activerecord, production]
description: >-
  Fiber 只负责“能切”，真正让阻塞 IO 变成并发的是 Fiber::Scheduler 和 Async/Falcon 生态。这篇从
  Fiber.set_scheduler 的 io_wait 钩子讲到 Falcon 的 worker/supervisor、Rails 的 :fiber 隔离级别、
  ActiveRecord/PostgreSQL/MySQL/Redis/HTTP/日志各段可能堵在哪，再整理 Shopify BFCM 2025 迁移
  Falcon 的真实收益与踩坑，以及 Samuel Williams 等人的公开 talk/blog。
---

> 专栏：[协程实现研究](/learning/coroutine/)（第 7 篇）。
> C 层怎么桥接（`thread->scheduler`、五个必选钩子、`io.c`/`thread_sync.c` 的调用点）：[Ruby Scheduler 的 C 层](/posts/ruby-fiber-scheduler-c-internals/)。
> 前置：[Ruby Fiber 的 C 层解剖](/posts/ruby-fiber-c-internals/)（第 6 篇，`cont.c` 与栈切换）。
> 对照：Ruby 3.3.8 / 本机 `pg`、`async`、`falcon` 生态；官方文档、talk 与博客访问日期 **2026-12-16**。
> 相关：[Ruby / Rails 线程安全](/learning/ruby-thread-safety/)、[Redis 深度研究](/learning/redis/)。

Fiber 本身只是“能主动让出/恢复的用户态栈”，它不自动把 `Net::HTTP`、数据库查询、`sleep` 变成并发。
让现有 Ruby 代码在 IO 等待时自动切换的，是 Ruby 3.0 的 **Fiber Scheduler** 接口、实现它的
**async** 库、以及建立在 async 上的 **Falcon** Web Server。再往上，Rails 需要把线程局部状态、
连接池、查询缓存、Rack 3 streaming 一起改成 fiber-aware，整条链路才成立。

这篇回答四个问题：

1. Fiber 生态有哪些工具，分别负责哪一层，怎么用；
2. 从客户端到数据库的整条请求链路，哪些地方可能仍然阻塞整个 worker；
3. Rails + Falcon 怎么配，Rails 哪些地方默认不是 fiber-safe；
4. 公开 talk/blog 里有哪些**真实提升**和真实事故，别只看 demo 数字。

## TL;DR

- **分层**：Ruby `Fiber::Scheduler`（钩子接口）→ `Async::Scheduler` + `io-event`
  （epoll/kqueue/io_uring 事件循环）→ `async` / `async-http` / `async-http-faraday` /
  `async-container` → `Falcon`（HTTP/1、HTTP/2、TLS、WebSocket 的 Rack server）→ `falcon-rails` / Rails。
- **能自动切换的是 Ruby IO**：`sleep`、Socket、`IO#read/write`、`IO#wait_readable`、DNS
  `address_resolve` 等通过 scheduler 钩子让出；**C 扩展里直接阻塞系统调用的**（如 mysql2 的
  libmysqlclient、gRPC、librdkafka、部分图像处理/压缩库）不经过 Ruby IO 层，会卡住整个 OS 线程——
  该 worker 上所有 fiber 一起停。
- **Falcon**：多进程 `async-container`（每 worker 一个 reactorevent loop）+ 每请求一个 Fiber；
  HTTP/1.1、HTTP/2、TLS、WebSocket（`async-websocket`）、Rack 3 streaming；开发用
  `falcon serve`，生产用 `falcon host`/`falcon.rb` + preload；当前文档推荐 `falcon-rails`。
- **Rails**：Rails 7.1/7.2 引入 Rack 3 streaming 支持；设置
  `config.active_support.isolation_level = :fiber`（Falcon 的 Railtie 自动设）；ActiveRecord
  连接池在 Rails 7.1 起按 fiber 隔离租借；`pg` gem 自 1.3.0 完全走 `Fiber.scheduler`；
  MySQL 侧 `Trilogy` 支持 fiber scheduler，`mysql2` 常因 libmysqlclient 阻塞而卡整个 worker（需实测版本）。
- **真实收益**：不是"CPU 快 3 倍"，而是 **IO wait 时同一 worker 能接别的请求**。Shopify 的
  Storefront Renderer 从 Unicorn 迁到 Falcon（BFCM 2025 / RubyKaigi 2026 演讲）：先用
  "Unicorn mode"（每 worker 一个请求）安全上线，再对 IO-bound 的 Long Task 按需放开并发；
  同流量 scale test 中 Falcon 利用率约 10% 平稳，Unicorn 尖峰 26–32%。但也踩了 C 扩展阻塞、
  1GB 缓冲、信号被 Async 延迟导致 SIGTERM 无法退出等坑。
- **什么时候收益大**：大量上游 HTTP/LLM 流、长轮询/WebSocket/streaming、数据库快但外部 IO 多、
  高并发空闲连接。CPU 密集渲染、复杂数据库查询、依赖不 fiber-safe 的 C 扩展，收益小甚至有风险。

<details markdown="1">
<summary>English</summary>

Fiber alone only switches stacks; the ecosystem that turns blocking IO into concurrency is Ruby's `Fiber::Scheduler` interface, `async`/`io-event`, `async-http`/`async-container`, and Falcon. Ruby core IO/sleep/socket/DNS operations yield through scheduler hooks; C extensions that block inside native calls (mysql2/libmysqlclient, gRPC, librdkafka, image/codec libraries) freeze the whole OS worker thread and every fiber on it. Falcon is a multi-process, one-fiber-per-request Rack server with HTTP/1.1, HTTP/2, TLS, WebSockets and Rack 3 streaming; dev uses `falcon serve`, production `falcon.rb`/`falcon host` + preload, and `falcon-rails`. Rails needs `config.active_support.isolation_level = :fiber` (Falcon's Railtie sets it), fiber-aware connection pools (Rails 7.1+), and fiber-safe DB/HTTP clients (`pg` ≥ 1.3 routes through `Fiber.scheduler`; `Trilogy` is fiber-aware; `mysql2` often blocks). Real gains are not faster CPU but overlapping IO waits per worker: Shopify's BFCM 2025 Falcon migration used an initial "Unicorn mode" safely, then opt-in Long Tasks; one scale test showed Falcon utilization flat around 10% vs Unicorn spiking 26–32%, while real incidents came from blocking C extensions, a 1 GB buffer, and deferred signal handling. Benefits are largest for IO-wait-heavy, streaming/long-connection workloads; CPU-bound work and unsafe C extensions limit or negate them.

</details>

## 一、Fiber 生态的分层：谁负责什么

```text
你的代码（Rails / Rack app / HTTP client / DB queries / sleep）
   │  普通同步写法：read、write、sleep、socket、DNS……
   ▼
Ruby Fiber::Scheduler 钩子（io_wait / kernel_sleep / block / unblock / address_resolve ...）
   │
   ▼
Async::Scheduler + io-event（epoll / kqueue / io_uring）   ← 每个 OS 线程一个事件循环
   │
   ├─ async：Async{} / Sync{} / Task / Barrier / Condition
   ├─ async-http：HTTP/1.1、HTTP/2 客户端与服务端
   ├─ async-io / io-event：可调度 socket、文件、超时
   ├─ async-container：多进程 worker + supervisor（内存/进程/利用率监控）
   ├─ async-http-faraday：Faraday 的异步适配器
   └─ async-websocket：WebSocket
   │
   ▼
Falcon（Rack server：多进程 + 每请求一个 fiber + TLS/HTTP2 + Rack 3 streaming）
   │
   ▼
falcon-rails（Rails 集成，自动设 isolation_level = :fiber）→ Rails 应用
```

几个关键 gem/职责：

| 组件 | 作用 | 文档/入口 |
| --- | --- | --- |
| Ruby `Fiber::Scheduler` | 由 VM 调用的钩子接口：`io_wait`、`kernel_sleep`、`block`/`unblock`、`address_resolve`、`timeout_after` 等 | [Fiber::Scheduler docs](https://docs.ruby-lang.org/en/master/Fiber/Scheduler.html) |
| `async` | 实现 scheduler + task/event loop；提供 `Async{}`/`Sync{}`、Task、Barrier、Condition 等 | [socketry/async](https://github.com/socketry/async) |
| `io-event` | async 底层的事件选择器：Linux epoll/io_uring、macOS kqueue | [socketry/io-event](https://github.com/socketry/io-event) |
| `async-http` | 异步 HTTP/1.1、HTTP/2 客户端/服务端 | [socketry/async-http](https://github.com/socketry/async-http) |
| `async-http-faraday` | 让 Faraday 走 async-http | [socketry/async-http-faraday](https://github.com/socketry/async-http-faraday) |
| `async-container` | 多进程容器与 supervisor（监控内存、进程、利用率） | [socketry/async-container](https://github.com/socketry/async-container) |
| `falcon` | Rack HTTP server：多进程、多 fiber、HTTP/1+2、TLS、WebSocket | [socketry/falcon](https://github.com/socketry/falcon) |
| `falcon-rails` | Rails 集成（配置、Railtie、isolation level） | [Falcon Rails Integration](https://socketry.github.io/falcon/guides/rails-integration/index.html) |

### 1.1 `Fiber.set_scheduler` 与 `io_wait`

Ruby 3.0 起，如果当前线程设置了 scheduler 且当前 fiber 是 non-blocking，Ruby 遇到阻塞 IO
会调用 scheduler 的 `io_wait(io, events, timeout)`：

```ruby
# 简化自 Async::Scheduler 的形态（见 Samuel 的 talk/async 源码）
def io_wait(io, events, timeout)
  monitor = @selector.io_wait(Fiber.current, io, events)
  Fiber.yield # 让出给事件循环；I/O 就绪后由 selector 恢复
  events
end
```

事件循环本身运行在主 fiber 上：

```ruby
while @selector.ready?
  @selector.select(interval) { |fiber| fiber.transfer }
end
```

所以“同步代码变并发”的关键是：**Ruby core 的 IO/sleep/socket 等操作会调用 `io_wait`，
而 scheduler 把当前 fiber 挂起、切到下一个就绪 fiber**。不是每个 Ruby 方法都会自动异步。

<details markdown="1">
<summary>English · Layering and scheduler hook</summary>

Ruby's `Fiber::Scheduler` is the hook interface (`io_wait`, `kernel_sleep`, `block`/`unblock`, `address_resolve`, …); `async` implements it with `io-event` (epoll/kqueue/io_uring); `async-http` provides HTTP/1.1+HTTP/2, `async-http-faraday` plugs Faraday in, `async-container` supervises worker processes, and Falcon is the Rack server (multi-process, one fiber per request, TLS, HTTP/2, WebSocket). When Ruby executes a blocking IO operation on a non-blocking fiber, it calls `io_wait`; the scheduler registers the fiber with the selector, yields, and resumes it when ready — that is how unchanged synchronous-looking code becomes concurrent, but only for operations that go through Ruby's scheduler hooks.

</details>

## 二、怎么用：从单脚本到 Rails + Falcon

### 2.1 在普通 Ruby 脚本里用 Async

```ruby
require "async"
require "async/http/internet"

Sync do
  internet = Async::HTTP::Internet.new
  tasks = 10.times.map do |i|
    Async do
      response = internet.get("https://example.com/api/#{i}")
      puts "#{i}: #{response.status}"
    ensure
      response&.close
    end
  end
  tasks.each(&:wait)
ensure
  internet&.close
end
```

- `Async {}` 创建一个 task，挂在当前 reactor/scheduler 上；
- `Sync {}` 在当前线程没有 scheduler 时启动一个（async 2.x 的入口；旧代码里的 `Async {}` 也会建 reactor）；
- `Async do ... end` 里可以再 `Async do ... end` 形成任务树；`wait` 等任务完成；
- 在 `Async` 块内写普通 `sleep`/`IO`/`Net::HTTP`，若它们走 Ruby IO 钩子，会自动让出；
- 阻塞的 C 扩展调用不会自动让出（见下文），需要放线程池/进程/外部队列。

### 2.2 在 Rails 里用 Falcon

当前 Falcon 官方 Rails 集成指南推荐用 `falcon-rails`：

```ruby
# Gemfile
gem "falcon"
gem "falcon-rails"
```

```bash
bundle add falcon-rails

# 开发：默认 HTTPS（localhost 自签证书需要安装）或显式 HTTP
bundle exec falcon serve -b http://localhost:3000

# 生产：falcon.rb + falcon host / 可执行文件方式
```

生产配置（官方指南的 `falcon.rb` 形态）：

```ruby
#!/usr/bin/env -S falcon-host
# frozen_string_literal: true

require "falcon/environment/rack"

hostname = File.basename(__dir__)

service hostname do
  include Falcon::Environment::Rack

  # 在主进程 fork 前预加载 Rails
  preload "preload.rb"

  port { ENV.fetch("PORT", 3000).to_i }

  endpoint do
    Async::HTTP::Endpoint
      .parse("http://0.0.0.0:#{port}")
      .with(protocol: Async::HTTP::Protocol::HTTP11)
  end
end
```

```ruby
# preload.rb
require_relative "config/environment"
```

注意：

- `falcon serve` 只用于本地开发，生产用 `falcon host` / `falcon.rb`；
- **preload** 在 fork 前加载 Rails，减少每个 worker 启动时间/内存；但 fork 后 COW 仍会被写时复制打碎
  （与 Puma preload 相同的账本）；
- Falcon 多进程 + 每进程一个事件循环（每请求一个 fiber）；多核靠多 worker，不是单进程 fibers 并行；
- supervisor 有内存/进程/利用率监控；`async-container` 会在 worker 异常时重启。

### 2.3 Rails 侧必须改的配置：isolation level

Rails 默认按线程保存大量内部状态；Fiber 服务器里必须改为 fiber 隔离：

```ruby
# config/application.rb
config.active_support.isolation_level = :fiber
```

Rails 配置指南明确写着：**使用 fiber-based server/job processor（例如 Falcon）时应设为 `:fiber`，
否则保持 `:thread` locality**。当前 `falcon-rails`/Falcon 的 Railtie 会自动设置，但显式写出更清晰，
也适用于其它 fiber server（如基于 Async 的 Rack server）或 fiber 化 job worker。

影响面：

- `ActiveSupport::CurrentAttributes`、`ActiveSupport::Executor` 相关状态、`ActiveSupport::Cache` 等
  通过 `IsolatedExecutionState` 存储的状态按 fiber 隔离；
- `ActiveRecord::Base.connection_pool` 自 Rails 7.1（PR #44219）起按当前 fiber/thread 租借连接；
- 连接池大小要按**并发 fiber 数**估算：N 个并发请求/任务各需连接时要至少 N（或限制并发/释放连接）；
- 不要在持有数据库连接时做很长的外部 HTTP/LLM 调用，否则连接池会被空闲 fiber 占满；
  可在数据库访问块外用 `connection_pool.with_connection`/`release_connection` 或缩小临界区。

<details markdown="1">
<summary>English · Usage</summary>

In plain Ruby, `Sync do ... Async do ... end ... end` (async 2.x) starts a reactor/scheduler; sync-looking `sleep`/IO/Net::HTTP calls yield if they go through Ruby's scheduler hooks. For Rails with Falcon, add `falcon` and `falcon-rails`; use `falcon serve` in development and `falcon.rb` + `falcon host` in production with `preload.rb` requiring `config/environment`; Falcon runs multiple worker processes, each with one event loop and one fiber per request. Set `config.active_support.isolation_level = :fiber` (Falcon's Railtie sets it automatically); ensure ActiveRecord connection pool size covers concurrent fibers and avoid holding DB leases across long external IO.

</details>

## 三、整条链路：可能在哪里被 IO 阻塞

用一张"请求从浏览器到数据库/外部服务"的链表看：

| 链路环节 | 典型 IO | Falcon/Fiber 下是否自动让出 | 阻塞/注意点 |
| --- | --- | --- | --- |
| 客户端 → 负载均衡 | 网络、TLS | — | LB 超时/keepalive；与 worker 无关 |
| Falcon socket 读写/TLS/HTTP2 | 网络 IO | ✅ async-http/io-event | 慢客户端、响应流式写、背压；大响应会占内存 |
| Rack middleware | 自定义 IO、缓存、日志、APM | 取决于实现 | 若调用 C 扩展/线程池阻塞，会卡整个 worker |
| Rails Executor/Reloader/CurrentAttributes | 内存状态 | ✅ 需 `:fiber` isolation | 默认 `:thread` 会导致 fiber 间状态串/泄漏；确认 gem 是否使用 `Thread.current[]`（fiber-local） |
| Controller/View 渲染 | 计算、模板 | ❌ CPU 不会因 fiber 自动加速 | 长 CPU 任务占住 reactor，阻碍同 worker 其他 fiber；应少做或拆任务/用进程 |
| ActiveRecord 查询缓存/连接池 | 锁/条件变量/连接租借 | ✅ Rails 7.1+ 按 fiber；Mutex/ConditionVariable 需 scheduler block/unblock | 连接池耗尽等待；池大小；不要在长 IO 前持有连接 |
| PostgreSQL (`pg` gem) | libpq 网络 | ✅ pg >= 1.3 全走 `Fiber.scheduler`（内部用 libpq 异步接口） | 例外：large object、GSSAPI/LDAP 认证、service 文件无 host/port 等（见 pg README） |
| MySQL (`mysql2`) | libmysqlclient 阻塞调用 | ❌ 常绕过 Ruby IO 层（版本/场景需实测） | 会卡住整个 OS worker；可评估 `Trilogy`（支持 Fiber scheduler）或独立线程/进程 |
| SQLite | 本地文件 | 取决于驱动/实现 | 写锁/磁盘 IO；适合测试/小负载 |
| Redis (`redis-client`/`redis`) | socket 读写、阻塞命令 | 走 Ruby socket 时通常可让出；需实测 | `BRPOP`/阻塞命令占住调用 fiber；连接池按 fiber 隔离；Sidekiq 这类线程模型独立进程运行 |
| 外部 HTTP (`Net::HTTP`/Faraday) | 网络 IO | Net::HTTP 走 Ruby IO；Faraday 适配器需确认（`async-http-faraday` 可接入） | 超时/重试；TLS 握手；DNS；连接池 |
| DNS 解析 | libc/解析器 | `address_resolve` 钩子/async-dns 可异步；直接 C 解析可能阻塞 | 容器 DNS 延迟；使用 async-dns/测试 |
| 文件/对象存储 | 本地磁盘、S3 SDK | Ruby File/IO 可让出；S3 SDK 走 Net::HTTP 通常可让出；本地大文件拷贝可能阻塞 | 大文件读写/上传流式；不要在主 worker 做 CPU 压缩 |
| 日志/APM/监控 | 文件/socket/网络 | Ruby IO 可让出；C agent/同步写可能阻塞 | stdout pipe 无人读导致写阻塞；采样与异步 flush |
| 图像/视频/压缩/加密等 C 库 | CPU 或阻塞 C 调用 | ❌ 不经过 Ruby IO 钩子 | 放 `Thread`/线程池/独立进程/后台 Job；注意 `rb_thread_call_without_gvl` 释放 GVL 但仍占 OS 线程，会卡事件循环 |
| gRPC / Kafka (`grpc`、`rdkafka`) | C 库网络 | ❌ 典型阻塞 C 扩展（Shopify 演讲明确点名） | 用 async 替代库、线程池、或隔离到单独进程/服务 |
| Sidekiq / ActiveJob | 线程池、Redis BRPOP | Sidekiq 是线程模型，不是 fiber 事件循环 | 不要假设 Sidekiq 会自动适配 Falcon；单独部署 worker；background job 可选 Solid Queue fiber workers 等 |

**核心判断法**：问这个操作最终有没有走到 Ruby 的 `IO#wait_readable` / `Fiber::Scheduler#io_wait` / `kernel_sleep` 等钩子。
走了 → 当前 fiber 挂起，事件循环继续；没走（C 扩展自己阻塞、CPU 循环、`Thread` 同步等待）→
整个 OS worker 被占住，所有 fiber 一起停。

Shopify 的 BFCM 演讲把这一点讲得很直白：**"A C extension that blocks the thread blocks every fiber
on that worker."** 他们遇到的真实问题包括 `rdkafka`、gRPC（Spanner 查询）等 C 扩展阻塞，
以及 Async 事件循环延迟信号处理导致 SIGTERM 后进程不退出，最终给 `async-container` 加上
SIGKILL 兜底。

<details markdown="1">
<summary>English · Where IO can still block</summary>

Ruby IO operations that route through `Fiber.scheduler` (`sleep`, sockets, `IO#read/write`,
`IO#wait_readable`, DNS via `address_resolve`) yield and let other fibers run. C extensions that block
inside native code do not: `mysql2`/libmysqlclient, gRPC, librdkafka, image/video/codec libraries,
and any `rb_thread_call_without_gvl` call still occupies the OS thread and freezes the whole worker's
event loop. CPU-heavy rendering or crypto also stalls the reactor. Rails needs
`isolation_level = :fiber`; ActiveRecord connection pools are fiber-aware on Rails 7.1+, `pg` ≥ 1.3
is fully scheduler-compatible, `Trilogy` supports Fiber scheduler, but `mysql2` often blocks. Audit
middleware, HTTP/Faraday adapters, DNS, logging/APM agents, Sidekiq (thread-based, separate process),
and background/blocking libraries. Rule: did it reach Ruby's scheduler hook? If not, offload to a
thread/process/job or replace the library.

</details>

## 四、Rails + Falcon 真实案例：提升与踩过的坑

### 4.1 Shopify：BFCM 2025，Storefront Renderer 从 Unicorn 到 Falcon

公开材料：

- **RubyKaigi 2026 talk**：Samuel Williams（Falcon 作者）、Marc、Josh 的
  [Surviving Black Friday: 329 billion requests with Falcon!](https://speakerdeck.com/ioquatix/surviving-black-friday-329-billion-requests-with-falcon)
  （Speaker Deck，170 页）；
- **Deccan Queen on Rails 2026 opening keynote**（2026-10-08）：Samuel Williams、Katie Lawhorn、
  Tavian Barnes（Shopify）：
  [When Rails Met Fibers: Migrating Sidekick from Puma to Falcon](https://www.rubyevents.org/talks/opening-keynote-when-rails-met-fibers-migrating-sidekick-from-puma-to-falcon)。

演讲里的关键事实（来自 slides 自述，不是独立 benchmark）：

- 应用是 **Shopify Storefront Renderer**（Rack app，渲染每个店铺页面），原来跑 **Unicorn**：
  一进程一请求，遇到外部服务 IO 就整 worker 空等；流量一年一度 BFCM 翻倍；
- Falcon 用 **每请求一个 fiber**，一个 worker 并发处理多个请求；`Async::Scheduler` 基于
  `io-event`（epoll/kqueue/io_uring）；`async-container` 管理 worker + supervisor（内存/进程/利用率监控）；
- **不是"一键切换"**：先用 **Unicorn mode**（worker 内信号量限制同时只跑一个请求）上线，行为/性能基线
  与 Unicorn 相同；再引入 **Long Tasks**：只有显式包在 Long Task 里的 IO-bound 代码才会释放
  semaphore、允许下一个请求进入；CPU-bound 请求始终保持 permit，避免互相抢 CPU 拉高延迟；
- **分两个独立发布**：先 GraphQL API（IO wait 多），稳定后再 Liquid 模板渲染（CPU 重、流量更大）；
  灰度从 canary 1% → 10% → 25% → 50% → 75% → 100%，按 cohort/phase 推进，出问题可一键回 Unicorn；
- **一次 scale test 的 slide 数据**：同流量同集群，Falcon utilization 大约平稳在 **10%**，
  Unicorn 在负载窗口尖峰到 **26%–32%**；演讲者的结论是同样工作下 Falcon 更高效，而不是简单说"快几倍"；
- **真实事故**：
  - Falcon pods 在高负载下 lock up：C 扩展不是 fiber-safe（`rdkafka`、gRPC/Spanner 的阻塞 C 调用）
    会让整个 worker 卡死，健康检查超时；
  - 1 GB 默认缓冲在负载下吃内存，导致 OOM；
  - Async 事件循环要等安全点才处理 Ruby 信号，卡在 C 调用时 SIGINT/SIGTERM 不生效，
    supervisor 必须补 SIGKILL 兜底；
  - heap dump 在这种场景几乎无用（fiber/C 栈不是传统线程堆）；
  - 因此他们强调：**先 Unicorn mode + 灰度 + 可回滚，再逐步打开 IO 并发**。

### 4.2 Samuel Williams 的其他 talk/blog

- [Leveraging Falcon and Rails for Real-Time Interactivity](https://www.codeotaku.com/journal/2024-09/interactive-rails/index)
  （2024-09-25）：从 Async 1（2017）→ Ruby 3.1 Fiber Scheduler + Async 2（2021）→ Rack 3（2022）
  → Rails 7.1/7.2 的 streaming 支持；讲 Fiber scheduler 如何让现有同步代码无侵入并发，以及
  Falcon+streaming 对实时交互/长连接的玩法。
- [Building and Deploying Interactive Rails Applications with Falcon](https://www.rubyevents.org/talks/keynote-building-and-deploying-interactive-rails-applications-with-falcon)
  （Kaigi on Rails 2025 keynote）：讲 Falcon 的构建/部署/监控与交互式 Rails 示例。
- RubyConf AU 2023（Fiber Scheduler + request-per-fiber with Falcon 入门）及 Falcon GitHub 仓库/指南。

### 4.3 Rails 生态的其他进展

- **Rails Fiber-safe connection pool**：[Saeloun 文章](https://blog.saeloun.com/2022/02/23/rails-fiber-safe-connection-pools)
  记录 Rails PR #44219：设置 `config.active_support.isolation_level = :fiber` 后，
  `ActiveRecord::Base.connection_pool` 的 current thread 变成当前 Fiber；Rails 7.1+ 已包含。
- **Solid Queue fiber workers**：Paolino 的
  [Making Solid Queue, the Rails Default Job Queue, Fiber-Based](https://paolino.me/solid-queue-doesnt-need-a-thread-per-job/)
  （2026-07-31）记录 Solid Queue 1.6.0 支持 fiber worker 执行，配合
  `config.active_support.isolation_level = :fiber`；说明 Job 队列也在从 thread-per-job 向 fiber 演进。
- **pg gem**：README 明确 `pg >= 1.3.0` 完全兼容 Fiber.scheduler，所有可能阻塞的 IO 都走 scheduler
  （libpq 异步接口 + Ruby DNS），并列出例外（large object、GSSAPI/LDAP 等）。
- **Trilogy**：GitHub 开源的 MySQL 客户端，ActiveRecord adapter 支持 Fiber scheduler；
  MySQL 栈想跑 fiber 时优先评估（对比 `mysql2`）。
- **第三方性能文**： [Ruby Application Servers guide](https://www.deployhq.com/blog/ruby-application-servers-in-2025-a-complete-performance-and-architecture-guide)
  等社区文章给出"500+ 并发外部 API 时 Falcon 比 Puma 快 3–4 倍"等说法；这类数字依赖 workload 和
  压测设置，建议只作为方向参考，不做容量承诺；Falcon 官方有自己的
  [falcon-benchmark](https://github.com/socketry/falcon-benchmark)。

<details markdown="1">
<summary>English · Real-world results and talks</summary>

Shopify's Storefront Renderer migrated from Unicorn to Falcon for BFCM 2025 (RubyKaigi 2026 talk
"Surviving Black Friday: 329 billion requests with Falcon!"). It is a Rack app; Unicorn blocked a
worker on every external IO wait, while Falcon runs one fiber per request per worker. They rolled
out in "Unicorn mode" (semaphore = one request per worker), then opt-in Long Tasks that release the
semaphore around IO-bound work while CPU-bound requests keep the permit; GraphQL API moved first,
then Liquid template rendering; canary 1→10→25→50→75→100% with rollback to Unicorn. One scale test
reported Falcon utilization flat around 10% vs Unicorn spikes of 26–32%. Incidents included
blocking C extensions (rdkafka, gRPC/Spanner), a 1 GB buffer causing OOM, Async deferring signals so
SIGTERM didn't stop stuck workers (they added SIGKILL), and useless heap dumps. Other public talks/
blogs: Samuel Williams' Falcon/Rails interactive-Rails article (2024) and Kaigi on Rails 2025
keynote, Rails 7.1 fiber-safe connection pools (PR #44219 / Saeloun), Solid Queue 1.6 fiber workers
(Paolino), pg ≥ 1.3 Fiber.scheduler support, and Trilogy's fiber-aware MySQL client. Community
benchmarks claiming 3–4× Puma throughput should be treated as workload-dependent; prefer measured
results on your own app and Falcon's benchmark suite.

</details>

## 五、怎么判断自己的 Rails 应用适不适合迁移

### 5.1 适合的场景

- 大量请求花在**外部 IO**：第三方 API、LLM/SSE streaming、对象存储、搜索、webhook、长轮询；
- WebSocket/HTTP2 长连接、Rack 3 streaming（`ActionController::Live` 等）——Falcon 的强项；
- 高并发但数据库查询很快/轻 CPU；想减少进程/线程内存与上下文切换；
- 愿意做灰度、能承受调试 C 扩展的成本。

### 5.2 不适合/需谨慎

- 主瓶颈是 **CPU**（模板渲染、图像/视频处理、复杂计算、加密）：Fiber 不加 CPU，单 worker 的
  event loop 反而会被 CPU 任务堵住；应多进程/Ractor/后台任务；
- 依赖大量 **非 fiber-safe C 扩展**：mysql2、gRPC、librdkafka、某些图像/压缩/APM agent；
  迁移前逐项确认（读文档、看源码、用 `Fiber.scheduler` 探测、压测）；
- 大量 **线程本地状态** 的 gem：`Thread.current[]` 在 Ruby 里是 fiber-local，反而可能更安全；
  `Thread.current.thread_variable_get`/C 扩展 TLS 才是线程级；`isolation_level = :fiber` 是必须；
- 需要**强顺序/阻塞式**工作流：Fiber 是协作式，长阻塞 C 调用会拖垮整个 worker；
- 团队没有 observability/灰度/回滚能力：先做 Unicorn/Puma 基线、指标、canary，再考虑迁移。

### 5.3 迁移前检查清单

1. **列 IO 清单**：外部 HTTP、DB 驱动、Redis、DNS、对象存储、图像/压缩、日志/APM；
2. **确认驱动/扩展 fiber-safe**：`pg` ≥1.3 可以；MySQL 看是否能用 Trilogy 或先测 mysql2；
   把明显阻塞的 C 库移到后台任务/独立服务/线程池；
3. **Rails 配置**：`config.active_support.isolation_level = :fiber`；检查 `CurrentAttributes`、
   `ActiveRecord` 连接池、cache、session、自定义 middleware；
4. **连接池/并发**：按并发 fiber 数估 DB/Redis pool；避免长 IO 持连接；设置超时；
5. **先用单请求模式/小流量**：类似 Shopify 的 Unicorn mode 思路，或先灰度只跑 IO 型端点；
6. **压测与可观测**：p50/p99、worker 利用率、事件循环延迟、连接池等待、C 扩展耗时；
   准备回滚到 Puma/Unicorn 的开关；
7. **关注信号/关闭**：Falcon/Async 对 SIGTERM 的处理、K8s grace period、worker 超时；
8. **不要只信 benchmark**：按自己的真实 workload 测；Falcon 文档和 Shopify talk 都强调先基线再灰度。

<details markdown="1">
<summary>English · Is your Rails app a good fit?</summary>

Good fit: IO-wait-heavy workloads (third-party APIs, LLM/SSE streaming, object storage, search,
webhooks, long polling), WebSockets/HTTP2/streaming, high concurrency with fast DB queries and light
CPU, willingness to canary and debug C extensions. Poor fit: CPU-bound rendering/processing,
heavy dependence on non-fiber-safe C extensions (mysql2, gRPC, rdkafka, image/APM agents), strict
blocking/order workflows, or no observability/rollback capability. Pre-migration checklist: inventory
IO and verify drivers (`pg` ≥1.3 yes; Trilogy yes; mysql2 usually blocks), set
`isolation_level = :fiber`, size connection pools for concurrent fibers, release DB connections around
long external IO, start with single-request mode/small canary, benchmark p50/p99/utilization/pool wait,
prepare rollback, and verify signal/shutdown behavior.

</details>

## 六、公开资料与继续阅读

### 公开 talk / 视频

- Samuel Williams et al., **Surviving Black Friday: 329 billion requests with Falcon!**, RubyKaigi 2026 —
  [Speaker Deck](https://speakerdeck.com/ioquatix/surviving-black-friday-329-billion-requests-with-falcon)
- Samuel Williams, Katie Lawhorn, Tavian Barnes（Shopify）, **Opening Keynote: When Rails Met Fibers:
  Migrating Sidekick from Puma to Falcon**, Deccan Queen on Rails 2026（2026-10-08）—
  [RubyEvents](https://www.rubyevents.org/talks/opening-keynote-when-rails-met-fibers-migrating-sidekick-from-puma-to-falcon)
- Samuel Williams, **Building and Deploying Interactive Rails Applications with Falcon**, Kaigi on Rails 2025 —
  [RubyEvents](https://www.rubyevents.org/talks/keynote-building-and-deploying-interactive-rails-applications-with-falcon)
- Samuel Williams, **Asynchronous Rails**（Rails 7.1 + Falcon + Rack 3 streaming）—
  [RubyEvents](https://www.rubyevents.org/talks/asynchronous-rails)
- RubyConf AU 2023、RubyWorld Conference 2020 等关于 Fiber Scheduler / Falcon 的演讲（见 RubyEvents 的 Samuel Williams 页面）

### 博客与官方文档

- Samuel Williams: [Leveraging Falcon and Rails for Real-Time Interactivity](https://www.codeotaku.com/journal/2024-09/interactive-rails/index)
- Falcon 文档：[Getting Started](https://socketry.github.io/falcon/guides/getting-started/index.html)、
  [Rails Integration](https://socketry.github.io/falcon/guides/rails-integration/index.html)、
  [Performance Tuning](https://socketry.github.io/falcon/guides/performance-tuning/index.html)
- Async：[socketry/async](https://github.com/socketry/async)、
  [Async guides](https://socketry.github.io/async/guides/getting-started/index)
- Ruby：[Fiber](https://docs.ruby-lang.org/en/master/Fiber.html)、
  [Fiber::Scheduler](https://docs.ruby-lang.org/en/master/Fiber/Scheduler.html)
- Rails：[Configuring Rails — isolation_level](https://guides.rubyonrails.org/configuring.html)、
  Saeloun: [Rails Fiber-Safe Connection Pools](https://blog.saeloun.com/2022/02/23/rails-fiber-safe-connection-pools)
- `pg` gem：[Fiber IO scheduler support](https://github.com/ged/ruby-pg)
- Paolino: [Making Solid Queue, the Rails Default Job Queue, Fiber-Based](https://paolino.me/solid-queue-doesnt-need-a-thread-per-job/)
- 第三方案例/指南：[Falcon Web Server: Async Ruby in Production](https://jetthoughts.com/blog/falcon-web-server-async-ruby-in-production/)、
  [What Puma, Falcon, and Pitchfork teach you about Ruby concurrency](https://blog.codeminer42.com/what-puma-falcon-and-pitchfork-teach-you-about-ruby-concurrency/)

## 相关专栏

- [协程实现研究](/learning/coroutine/) — Fiber 的 C 层、切换成本与调度模型
- [Ruby / Rails 线程安全](/learning/ruby-thread-safety/) — GVL、连接池与执行器边界
- [Sidekiq 从入门到精通](/learning/sidekiq/) — 线程模型/后台任务与 Redis
- [Rails 后端进阶地图](/learning/rails-backend/) — Rails 源码与数据库/可观测性资料
