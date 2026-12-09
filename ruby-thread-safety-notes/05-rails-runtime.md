# 05 · Rails 运行时：Puma 线程、连接池、执行器与隔离级别

> 对照 **Rails 8.1.3**（本机 `ActiveSupport::VERSION::STRING` = 8.1.3，
> `ActiveSupport::IsolatedExecutionState.isolation_level` = `:thread`）。
> 系列导航：[Ruby/Rails 线程安全·高级课堂](./README.md)；上一章：[04 共享数据结构](./04-shared-data-structures.md)。

Rails 不是"多线程安全的框架"，而是**把并发模型收敛到少数几个对象上**的框架：
一个进程若干线程、每线程一个请求、每线程一个数据库连接、每请求一个执行器作用域。
训练重点是**知道哪些状态属于哪个作用域**。

## 1. 线程模型：Puma 的 N 个工作线程

```ruby
# config/puma.rb（默认生成的版本）
threads_count = ENV.fetch("RAILS_MAX_THREADS", 5).to_i
threads threads_count, threads_count
workers ENV.fetch("WEB_CONCURRENCY", 2).to_i     # 进程级并行
```

| 层 | 单位 | 并行吗 | 共享什么 |
| --- | --- | --- | --- |
| Puma worker（进程） | 进程 | **是**（多核） | 不共享内存（各自一份堆） |
| Puma thread | 线程 | 受 GVL 限制，IO 可重叠 | 整个 Ruby 堆、类变量、全局缓存 |
| 一个请求 | 一个 Puma 线程 | — | 线程内所有对象 |

所以"Rails 的线程安全"= **同一进程内多个请求线程共享进程级状态时**的安全问题。

补充一个不体现在"共享状态"上的风险：**队头阻塞**。一个长时间持有 GVL 的 C 调用（大 `sort!`、
慢的正则、压缩/加解密）会让**同进程所有请求线程停摆**——本机实测 `Array#sort!` 跑 1.20s 期间，
另一个纯 Ruby 线程推进次数为 **0**（详见[第 1 章 §2](./01-gvl-mental-model.md)）。这类问题在
监控上表现为"P99 突然掉到同一个值"，而不是报错。

## 2. 连接池：连接属于线程，不属于请求对象

```ruby
# 线程 A 借出、线程 B 使用 —— 典型事故
conn = ActiveRecord::Base.connection          # 绑定到当前线程的池
Thread.new { conn.execute("SELECT 1") }        # ❌ 跨线程使用
```

正确姿势是"每次在线程内借还"：

```ruby
Thread.new do
  ActiveRecord::Base.connection_pool.with_connection do |conn|   # 用完自动归还
    conn.select_value("SELECT 1")
  end
end
```

| 症状 | 原因 |
| --- | --- |
| `ActiveRecord::ConnectionTimeoutError` | 线程数 > `pool`，或借出未归还（`Thread.new` 里没 `with_connection`） |
| 偶发 `PG::ConnectionBad` / 数据错乱 | 跨线程共用了一个 connection |
| 进程退出卡住 | 后台线程没 join、连接没关 |

**规则：线程 = 连接作用域。** 任何 `Thread.new` 都必须自己借连接，不要从外层捕获。

## 3. 执行器（executor）：请求边界的"清理协议"

Rails 每个请求都包在 `Rails.application.executor.wrap` 里，负责：

- 自动加载/卸载的**互锁**（reloader）；
- 重置 `CurrentAttributes`、Query Cache、I18n locale 等线程局部状态；
- 报告异常、测量耗时。

自己做线程/后台任务时，要复用同一套边界：

```ruby
Rails.application.executor.wrap do
  # 这里的 CurrentAttributes、连接、日志上下文都是"一个新的干净作用域"
  do_background_work
end
```

不加这层就 `Thread.new`，常见后果：**上一请求的用户（`Current.user`）泄漏到后台线程**。

## 4. 请求作用域 vs 进程作用域：三个高频错误

| 错误 | 属于 | 正确做法 |
| --- | --- | --- |
| 控制器里 `@cache ||= ...` | 每请求新实例，**安全** | 保持 |
| `def self.cache; @cache ||= {}; end` | 进程级，**所有线程共享** | 用 `Concurrent::Map`/COW（第 4 章）或线程安全缓存 |
| `Thread.current[:user]` 当请求上下文 | 线程作用域，线程复用会串 | 用 `CurrentAttributes`（每请求 reset） |

`CurrentAttributes` 的隔离级别由 `ActiveSupport::IsolatedExecutionState.isolation_level` 决定
（本机默认 `:thread`）。如果你用 Fiber（`async`、`falcon`），要改成 `:fiber`，否则同一线程内
多个 Fiber 会共享同一份 `Current`。

```ruby
# config/initializers/isolation.rb（仅当使用 fiber 调度器时）
ActiveSupport::IsolatedExecutionState.isolation_level = :fiber
```

## 5. 自动加载与重载的并发限制

- **生产**：`config.eager_load = true`，启动后不再加载/卸载，Zeitwerk 多线程只读 → 安全；
- **开发**：reloader 会在请求之间卸载常量；Rails 用**互锁**保证"重载时不跑请求"。
  如果你自己起线程跑 Rails 代码（不经过 executor），就可能踩到"常量正在被卸载"，表现为
  `NameError` / `uninitialized constant`，而且只在开发环境偶发。

**规则：任何脱离请求生命周期执行 Rails 代码的线程，都要 `Rails.application.reloader.wrap`。**

## 6. 实验

```ruby
# 1) 观察线程数 = 连接池占用
#    起 10 个线程、pool=5，每个线程 with_connection 后 sleep 1 → 应在 ~2 秒完成、无异常
ActiveRecord::Base.connection_pool.with_connection { |c| c.select_value("SELECT 1") }

# 2) 去掉 with_connection，直接把外层 connection 传进线程 → 观察 ConnectionTimeoutError

# 3) 打印 isolation_level，确认 :thread 还是 :fiber
p ActiveSupport::IsolatedExecutionState.isolation_level
```

## 7. 自测

1. 为什么"控制器实例变量"是安全的、"类实例变量"不是？
2. `Rails.application.executor.wrap` 会清理哪些状态？举三个。
3. 使用 `async` gem 时为什么要改 `isolated_execution_level`？不改会出现什么现象？
