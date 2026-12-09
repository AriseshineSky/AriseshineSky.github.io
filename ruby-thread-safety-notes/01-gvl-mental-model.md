# 01 · 心智模型：并发、并行，以及 GVL 到底保证了什么

> 对照 **CRuby 3.3.8 / 3.4.11**、**Rails 8.1.3**；实验在本机跑过。
> 系列导航：[Ruby/Rails 线程安全·高级课堂](./README.md)。

培训的第一天不讲锁，先把三个词分开，否则后面每一次讨论都会跑偏：

| 概念 | 含义 | 在 Ruby 里的对应物 |
| --- | --- | --- |
| **并发（concurrency）** | 多个任务在**时间上重叠**地推进（不一定同时执行） | `Thread`、`Fiber`、异步 IO |
| **并行（parallelism）** | 多个任务在**同一时刻**真正同时执行 | 多进程（Puma workers）、Ractor、C 扩展里的线程 |
| **线程安全（thread safety）** | 多线程并发调用同一段代码/同一份状态，**不需要调用方额外同步**，结果仍正确 | 本文要训练的东西 |

一句话：**并发是"怎么排班"，并行是"几个人同时干"，线程安全是"同时干也不会出错"。**

## 1. CRuby 的线程模型：一个 GVL，多个线程

CRuby 有真正的 OS 线程（`Thread.new` 每个都是 pthread），但同一时刻**只有一个**能执行 Ruby 字节码：
它必须持有 **GVL（Global VM Lock，旧称 GIL）**。所以 CPU 密集的纯 Ruby 代码**不会并行**：

```ruby
t0 = Process.clock_gettime(Process::CLOCK_MONOTONIC)
4.times.map { Thread.new { 200_000_000.times { |i| i * 2 } } }.each(&:join)
puts(Process.clock_gettime(Process::CLOCK_MONOTONIC) - t0)   # ≈ 与串行相同
```

但**阻塞操作会释放 GVL**：`IO`、`sleep`、数据库驱动、`Queue#pop` 等——这时别的线程可以跑。
这就是"Ruby 用线程做 IO 并发"能成立的原因，也是 Rails 里 Puma 多线程模型的根基。

## 2. GVL 保证与不保证

| 它保证 | 它**不**保证 |
| --- | --- |
| 同一时刻只有一个线程在执行 Ruby 字节码 | 你的**多步逻辑**是原子的（读-改-写会被打断） |
| 单个对象的单次操作不会"撕裂"（例如 `Array#<<` 内部的指针更新） | 跨实现的语义（JRuby/TruffleRuby 没有 GVL） |
| C 扩展不改全局状态时，Ruby 层基本安全 | C 扩展**释放 GVL** 后访问共享结构的安全性 |
| — | 可见性/顺序（内存模型层面的 happens-before） |

**关键细节**：GVL 的线程切换发生在**中断检查点**（方法调用、回边、阻塞操作）。
所以 `@count += 1` 这种"一条直线上没有调用"的读-改-写，通常不会被切开；一旦中间出现
`sleep`/IO/DB 调用，它就会裂。下面这组实验就是全部证据（本机 `ruby 3.3.8`）：

```ruby
# A. 没有调度点：GVL 兜住了
@a = 0
10.times.map { Thread.new { 100_000.times { @a += 1 } } }.each(&:join)
@a    # => 1_000_000  ✅

# B. 在 RMW 中间插入让出：立刻丢更新
@b = 0
10.times.map { Thread.new { 1_000.times { tmp = @b; sleep 0.00001; @b = tmp + 1 } } }.each(&:join)
@b    # => 1000（期望 10_000）  ❌

# C. 同一段代码加 Mutex：恢复正确
@c = 0; m = Mutex.new
10.times.map { Thread.new { 1_000.times { m.synchronize { @c += 1 } } } }.each(&:join)
@c    # => 10_000  ✅
```

**结论（培训要点）**：GVL 缩小了竞态窗口，但**没有消除竞态**。任何"看起来没事"的代码，
都要能回答"它的原子性来自哪里"——是单条指令、是锁、还是数据结构本身。

## 3. 线程安全是"代码 + 契约"

同一个类可以既是线程安全的、又不是：

```ruby
class Counter
  def initialize = @n = 0
  def incr = @n += 1        # GVL 下通常安全，但契约是"不要依赖实现"
  attr_reader :n
end
```

判断"它安全吗"必须连**使用方式**一起问：

- 只有 `incr` 会修改 `@n`，而它没有调度点 → 在 CRuby 上**实际上**安全；
- 但如果 `incr` 里加了 `Rails.logger.info`（IO）→ 立刻不安全。

所以文档里要写清契约：**"线程安全" / "读多写少时安全，但迭代期间不可写" / "调用方必须持锁"**。
后面每一章都会回到这句话。

## 4. 本章实验（自己跑一遍）

```bash
# 1) 验证 CPU 密集不并行（把 N 调大，观察墙钟时间不随线程数下降）
ruby -e 't=Process.clock_gettime(Process::CLOCK_MONOTONIC);
  4.times.map{Thread.new{150_000_000.times{|i| i*2}}}.each(&:join);
  p Process.clock_gettime(Process::CLOCK_MONOTONIC)-t'

# 2) 验证阻塞操作释放 GVL（sleep 版本的总时间远小于串行）
ruby -e 't=Process.clock_gettime(Process::CLOCK_MONOTONIC);
  4.times.map{Thread.new{sleep 1}}.each(&:join);
  p Process.clock_gettime(Process::CLOCK_MONOTONIC)-t'   # ≈1s，而不是 4s
```

## 5. 自测

1. 为什么 `sleep` 版本 4 个线程 1 秒就结束，而 CPU 密集版本不是？这分别对应"并发"还是"并行"？
2. 实验 A 里的 `@a += 1` 为什么没丢更新？换到 JRuby 会怎样？
3. 如果要给 `Counter` 写一句线程安全契约，你会怎么写？（提示：区分"实现细节"与"承诺"）
