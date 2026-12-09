# 03 · 同步原语：Mutex、Monitor、条件变量、队列

> 系列导航：[Ruby/Rails 线程安全·高级课堂](./README.md)；上一章：[02 竞态解剖](./02-race-anatomy.md)。

原语只有五个，训练重点是**选择**而不是记忆：能用队列就不用条件变量，能用条件变量就不用轮询。

## 1. 五个原语与适用场景

| 原语 | 语义 | 什么时候用 |
| --- | --- | --- |
| `Mutex` | 互斥，不可重入 | 保护一段"读-改-写"或一组不变量 |
| `Monitor` | 可重入互斥 + 条件变量 | 同一线程会重复进入同一临界区（递归调用） |
| `ConditionVariable` | 等待/通知（必须配 mutex） | 等待某个条件成立（队列非空、状态变化） |
| `Queue` / `SizedQueue` | 线程安全队列（内部带锁与条件变量） | 生产者-消费者：**首选** |
| `Concurrent::*` | 更高级的并发结构 | 并发 Map/计数器/原子引用（见第 4 章） |

一条经验法则：**如果你在写 `while !condition; cond.wait(m); end`，先问自己"能不能用 `Queue` 直接表达"**。

## 2. Mutex：锁的是"不变量"，不是"那一行"

```ruby
class Account
  def initialize(cents) = (@cents = cents; @m = Mutex.new)
  def transfer_to(other, amount)
    @m.synchronize do
      raise "insufficient" if @cents < amount
      @cents -= amount                      # 检查与扣减在同一临界区
    end
    other.deposit(amount)                   # 跨对象：设计上要避免嵌套锁
  end
  def deposit(amount) = @m.synchronize { @cents += amount }
  def cents = @m.synchronize { @cents }
end
```

三个细节：

- **`synchronize` 返回块的值**，所以 `def cents = @m.synchronize { @cents }` 可以直接用；
- **异常也会释放锁**（`synchronize` 内部 `ensure`），不需要手写 `unlock`；
- **读也要加锁**——否则读到的可能是"扣了钱但还没记账"的中间态。

## 3. ConditionVariable：有界队列的标准写法

```ruby
class BoundedQueue
  def initialize(capacity)
    @cap = capacity
    @items = []
    @m = Mutex.new
    @not_empty = ConditionVariable.new
    @not_full  = ConditionVariable.new
  end

  def push(item)
    @m.synchronize do
      @not_full.wait(@m) while @items.size >= @cap   # 必须 while，不能 if
      @items << item
      @not_empty.signal
    end
  end

  def pop
    @m.synchronize do
      @not_empty.wait(@m) while @items.empty?
      item = @items.shift
      @not_full.signal
      item
    end
  end
end
```

两个坑：

1. **`while` 而不是 `if`**：被唤醒不代表条件成立（虚假唤醒、多个消费者竞争）；
2. **`wait` 会释放 mutex**，醒来前重新获取——所以条件判断必须在锁内。

## 4. 死锁：四个必要条件与 Ruby 的应对

死锁需要四件事同时成立：互斥、持有并等待、不可剥夺、循环等待。实践中 99% 来自**锁顺序不一致**：

```ruby
# 线程 1：A → B      线程 2：B → A      必然死锁
```

工程上的解法（按优先级）：

1. **不嵌套锁**：一次只持一把锁；跨对象操作改成"消息/队列"；
2. **约定全局锁顺序**（按对象 id 排序后再加锁）；
3. **加超时**：`Mutex#try_lock` / `lock(deadline)` 不存在，但可以用 `Timeout` 包住并记录；
4. **用 `Queue` 代替双向等待**：把"等你放手"变成"排队"。

```ruby
# try_lock：拿不到就退让，避免永久阻塞（适合"刷新缓存"这类可跳过的工作）
if @m.try_lock
  begin
    refresh_cache
  ensure
    @m.unlock
  end
else
  # 别人正在刷，直接返回旧值
end
```

## 5. 队列优先：把并发"结构化"

```ruby
work = Queue.new
results = Queue.new

producers = 4.times.map { Thread.new { 100.times { |i| work << i } } }
consumers = 8.times.map do
  Thread.new do
    while (job = (work.pop(true) rescue nil))   # 非阻塞；空则退出
      results << job * 2
    end
  end
end
producers.each(&:join)
sleep 0.01 until work.empty?
consumers.each(&:join)
```

比手写锁好的地方：**没有共享可变状态**，只有消息。第 7 章会把这条思路推广到"后台任务"。

## 6. 实验

```bash
# 1) 用 ConditionVariable 实现有界队列，跑 4 生产 8 消费，验证不丢不重
ruby -e 'load "bounded_queue.rb"; q = BoundedQueue.new(3); ...'
# 2) 制造一次锁顺序死锁（两个线程、两把锁、相反顺序），用 Ctrl-\ 打印线程栈观察
# 3) 把 (2) 改成"按对象 id 排序加锁"，验证不再死锁
```

## 7. 自测

1. `synchronize` 里抛异常，锁会自动释放吗？为什么？
2. `while @items.empty?` 换成 `if` 会出现什么？构造一个能复现的场景。
3. 为什么"读操作"也需要持锁？举一个不持锁会读到中间态的例子。
