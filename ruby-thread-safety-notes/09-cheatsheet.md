# 09 · 附录：线程安全速查表

> 系列导航：[Ruby/Rails 线程安全·高级课堂](./README.md)；上一章：[08 考核](./08-assessment.md)。
> 本页只查表，不推导——每一条都能在前八讲找到出处。口径：**CRuby 3.3.8（有 GVL）**，`concurrent-ruby` 1.3.6。

## 0. 三问，顺序不能换

1. **这段状态跨线程共享吗？** 不共享就没有下文（局部变量、请求内对象、栈上的东西）。
2. **共享的是一个操作，还是一串操作？** GVL 只保"单次 C 调用不被撕裂"，不保"你的多步逻辑"。
3. **保证由谁给？** 语言（GVL）／类型契约（`Queue`、`Mutex`）／你的锁。表里"依据"列就是指这一条。

三种结论，别混用：

| 说法 | 含义 | 典型 |
| --- | --- | --- |
| **安全** | 契约保证，任意交错都正确 | `Queue`、`Mutex`、冻结对象 |
| **条件安全** | 单次操作原子，组合要自己加锁 | `Hash`、`Array`、`String` |
| **不安全** | 必须外部同步，或改成不可变 | `||=`、`h[k] += 1`、运行期定义方法 |

## 1. 语言层

| 对象 / 操作 | 单次 | 组合 | 依据与备注 |
| --- | --- | --- | --- |
| 局部变量、`ensure` 里的临时量 | 安全 | — | 每线程独立栈，不共享 |
| 实例变量 / 类变量 / 全局变量 | 条件安全 | **不安全** | `@x ||=` 是"读-判-写"三步；`x += 1` 同理 |
| 常量读取 | 条件安全 | — | 首次解析可能要 autoload，见下两行 |
| `require` | 安全 | — | Ruby 内部维护加载表并加锁，重复 require 只执行一次 |
| `autoload` / 运行期首次常量解析 | **不安全** | — | 自动加载要在起线程之前完成（Zeitwerk 的 `setup` 必须前置） |
| `define_method` / `const_set` / 重开类 | **不安全** | — | 写的是全局方法表与常量表 |
| `Object#freeze` | 安全 | — | 冻结后任意线程只读；`Ractor.shareable?` 可当"真不可变"检查器 |
| `Thread.current[:k]` | 安全（**fiber-local**） | — | 同一线程换 Fiber 就看不见了（本页实测） |
| `thread_variable_get/set` | 安全（thread-local） | — | 线程之间不共享 |
| `at_exit` | 不适用 | — | 不是同步工具；别拿它做收尾握手 |

## 2. 核心容器

| 操作 | 单次 | 组合 / 陷阱 |
| --- | --- | --- |
| `a << x`、`a.pop`、`a[i] = v` | 单次原子 | "读 `size` 再按下标写"不安全 |
| 一边 `a.each` 一边 `a << x` | 不抛错，语义不定 | 与 Hash 不同：MRI 不会抛异常，但看到哪些元素不确定 |
| `a.map!` / `sort!` / `select!` | **不安全** | 会调 Ruby 块或 `<=>`，中间可以切线程 |
| `h[k] = v`、`h[k]`、`h.delete(k)` | 单次原子 | 键的 `#hash`/`#eql?` 是 Ruby 方法，自定义键等于插入调度点 |
| `h[k] += 1`、`h.key?(k)` 再写 | **不安全** | 典型丢更新 / check-then-act |
| 一边 `h.each` 一边写入 | **不安全** | **写入方**抛 `RuntimeError: can't add a new key into hash during iteration` |
| `String#<<`、`String#replace` | 单次原子 | 共享可变 String 不要用；`gsub!` 带 block 不安全 |
| `Set#add` | 单次原子 | 底层就是 Hash；`add?` 是"查+写"两步 |
| `Struct`（可变） | 条件安全 | 字段赋值单次原子，复合逻辑仍需锁 |
| `Data`（3.2+） | 安全 | 不可变值对象，可跨线程共享 |
| `Enumerator` / `Lazy` | **不安全** | 迭代状态存在对象里，多个消费者会互相踩 |
| `Range`、`Symbol`、`Integer`、`Float`、`nil`、`true/false` | 安全 | 不可变或立即值 |

## 3. 标准库原语：契约本身就是"安全"

| 原语 | 结论 | 备注 |
| --- | --- | --- |
| `Mutex` | 安全 | **不可重入**：同线程二次 `lock` 直接死锁；`synchronize` 返回块的值、异常时自动解锁 |
| `Monitor` | 安全 | 可重入，适合"方法里再调同对象方法"的旧代码 |
| `ConditionVariable` | 安全 | 必须配 `Mutex`；等待要用 `while` 而不是 `if`（虚假唤醒） |
| `Queue` / `Thread::Queue` | 安全 | 生产-消费者首选；`pop` 阻塞、`close` 后可被唤醒 |
| `SizedQueue` | 安全 | 背压工具；`push` 会阻塞 |
| `Logger` | 安全（单条） | `LogDevice` 内部 `MonitorMixin`，一行日志不会交错；**跨行顺序**不保证 |
| `Timeout.timeout` | **不安全** | 从看门线程 `raise`，会打断 `ensure`，也会在被锁保护处抛异常 |
| `Thread#kill` / `Thread#raise` | 不推荐 | 与 `Timeout` 同类：破坏不变式，锁可能停在持锁状态 |

## 4. IO 与系统调用

| 操作 | 结论 | 备注 |
| --- | --- | --- |
| 阻塞 `IO#read`/`write` | 释放 GVL | 别的线程能跑；但**单次 write 不保证原子**（超过 `PIPE_BUF`＝4096 就可能交错） |
| 共享同一个 fd / socket / `Net::HTTP` 连接 | **不安全** | 每线程一个连接；连接池要配 `pool_size` |
| `Time.now`、`Process.clock_gettime` | 安全 | 返回新对象，无共享状态 |
| `Kernel#rand` | 单次原子 | 全局 PRNG：序列不可复现，不要拿它做唯一性来源 |
| `SecureRandom` | 安全 | 走系统熵，跨线程/跨进程都安全 |
| `Digest`/`JSON`/`Zlib` 的**一次性类方法** | 安全 | 共享**实例**（如 `Zlib::Deflate.new`）不安全 |
| 同一路径并发 `File.write` | **不安全** | 各自 open/write/close，内容会互相覆盖 |

## 5. Rails 运行时（推导见 05、06 讲）

| 对象 | 结论 | 备注 |
| --- | --- | --- |
| `ActiveRecord::Base.connection` | 安全（per-thread） | 连接**不能**跨线程传递；线程 = 连接作用域 |
| 连接池 checkout/checkin | 安全 | 池大小按线程数配；`with_connection` 要及时还 |
| model 实例、`Relation` | 不共享 | `Relation` 延迟求值，跨线程共享没有收益 |
| `CurrentAttributes` | per-thread | 默认 `IsolatedExecutionState` = `:thread`；新线程不继承 |
| `Rails.cache` | 接口安全 | `read` 后 `write` 不原子；`increment` 原子性取决于后端（Memory/Redis 不同） |
| `ActiveSupport::Notifications` | 部分安全 | `instrument` 安全；运行期增删订阅不安全 |
| 类级记忆化（`@@x ||=`、`self.class.instance_variable_get`） | **不安全** | 进程生命周期内的共享状态，是 06 讲的三种命运 |

## 6. 六个"看起来安全"的陷阱

1. **GVL ≠ 原子性**。它只在没有调度点时让三步"看起来"连续；`Thread.pass`、IO、`Mutex#lock`、`sleep`、方法调用都可能插入。
2. **单次原子 ≠ 组合安全**。表里所有"单次原子"都只说"这一个 C 调用不撕裂"。
3. **`Thread.current[:k]` 是 fiber-local**，不是 thread-local。同一线程里的两个 Fiber 互相看不见，跨线程传值要显式传。
4. **fork 之后只剩当前线程**。父进程里"别的线程正持锁"这件事会被复制过来，子进程第一次 `synchronize` 就可能永久阻塞；`preload_app!` 之后必须重建连接、线程、锁。
5. **`Timeout` / `Thread#kill` 在持锁处抛异常**，`ensure` 里的清理可能看到半截状态。
6. **C 扩展释放 GVL**（IO、部分 `zlib`/`digest`/`json` 路径）会产生**真并行**；此时"容器单次操作原子"这条经验直接失效。

## 7. 本页实测（ruby 3.3.8，4 线程）

| 实验 | 结果 | 说明 |
| --- | --- | --- |
| `x += 1`，循环内无调度点 | `200000 / 200000` | GVL 把读-加-写兜住了，**并不等于安全** |
| `tmp = x; Thread.pass; x = tmp + 1` | `50000 / 200000` | 插入一个调度点就丢 75% |
| `h[k] = v` 单次写，40 万次 | `400000 / 400000` | 单次原子，没有丢 |
| `a << i`，40 万次 | `400000 / 400000` | 同上 |
| 迭代 200 个键的 Hash 时并发写入 | 写入方 2000/2000 次抛 `RuntimeError` | 异常抛在**写**的一侧 |
| 12 个线程同时首次调用 `||=` | 初始化 **12** 次（期望 1） | 经典双初始化 |
| `Queue` 4 生产者 × 5 万 | `200000 / 200000` | 契约保证，无丢 |
| `$stdout.puts` 经 pipe 写 200B/8KB 行 | 本机没复现交错 | 所以这一条**按契约讲、不按现象讲**：`> PIPE_BUF` 不保证原子 |

结论只有一句：**"我跑了几百万次没出问题"不是证据，契约才是。**

## 8. 选型：要共享什么 → 用什么

| 需求 | 用法 |
| --- | --- |
| 只读快照 | `freeze` / copy-on-write / `Data` |
| 计数器 | `Concurrent::AtomicFixnum`，或 `Mutex` + 普通整数 |
| 并发哈希 | `Concurrent::Map`（别用 `Hash` + 自己写的锁） |
| 生产-消费者 | `Queue` / `SizedQueue` |
| 一次性初始化 | 双检查 + `Mutex`，或 `Concurrent::Once` |
| 每线程状态 | `Thread.current.thread_variable_*`、Rails 的 `IsolatedExecutionState` |
| 每请求状态 | `CurrentAttributes`（注意不跨线程传播） |
| 跨进程共享 | Redis / 数据库；线程原语在这里一个都不适用 |

## 9. 自测

1. 为什么同一个 `x += 1` 实验，有时丢 75%，有时一次不丢？
2. `h[k] = v` 是原子的，为什么 `h[k] ||= v` 不是？
3. `Thread.current[:x]` 与 `thread_variable_get(:x)` 的差别，在 Fiber 场景下会造成什么 bug？
4. `Queue` 本身安全，为什么 `q.empty?` 之后再 `q.pop` 仍然不安全？
5. 什么情况下"加锁"是错误解法？（提示：fork、`Timeout`、不可变替代方案）
