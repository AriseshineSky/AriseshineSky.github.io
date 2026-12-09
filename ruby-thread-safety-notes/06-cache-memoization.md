# 06 · 缓存与记忆化：`||=` 的三种命运

> 系列导航：[Ruby/Rails 线程安全·高级课堂](./README.md)；上一章：[05 Rails 运行时](./05-rails-runtime.md)。

`@x ||= expensive` 这一行在 Rails 里有三种完全不同的并发语义，取决于它写在哪。这一章把三种
分开，并给出"跨线程也算得对"的写法。

## 1. 三种命运

| 写在哪 | 作用域 | 并发安全吗 | 说明 |
| --- | --- | --- | --- |
| 控制器实例变量 | 每个请求一个新实例 | **安全** | 只有当前线程访问 |
| 类实例变量 / 类变量 | 整个进程 | **不安全** | 所有线程共享；`||=` 是读-判断-写 |
| `Rails.cache.fetch` | 缓存后端 | **取决于语义** | 可能多个线程同时"未命中→计算" |

## 2. 类级记忆化：重复计算是小事，改到共享结构是大事

```ruby
class Pricing
  def self.table
    @table ||= load_table        # 两个线程可能同时 load，并各自赋值
  end
end
```

后果分两级：

- **只是慢**：两个线程各算一次，最后一份胜出——多数场景可接受；
- **会坏**：如果 `load_table` 返回的是**可变对象**，而调用方又去改它，就会出现"两个线程各改一份，
  互相看不见对方的修改"。

可接受的写法（读多写少 + 值不可变）：

```ruby
class Pricing
  TABLE = Mutex.new
  def self.table
    @table || TABLE.synchronize { @table ||= load_table.freeze }
  end
end
```

更干净的是第 4 章的 copy-on-write / `Concurrent::Map#compute_if_absent`。

## 3. 缓存击穿（thundering herd）

```ruby
def price_for(sku)
  Rails.cache.fetch("price/#{sku}", expires_in: 60) { Expensive.price(sku) }
end
```

缓存过期的一瞬间，N 个线程同时未命中 → N 次 `Expensive.price`。两种常见解法：

```ruby
# A. 加一点"过期抖动"：race_condition_ttl 允许旧值在过期后短暂继续服务
Rails.cache.fetch("price/#{sku}", expires_in: 60, race_condition_ttl: 5) { ... }

# B. 单飞（single-flight）：只让一个线程去算，其余等结果
LOCKS = Concurrent::Map.new
def price_for(sku)
  key = "price/#{sku}"
  Rails.cache.fetch(key) do
    LOCKS.compute_if_absent(key) { Mutex.new }.synchronize do
      Rails.cache.fetch(key) { Expensive.price(sku) }   # 双重检查
    end
  end
end
```

注意双重检查里的**第二次 `fetch`**：拿到锁后必须再查一次缓存，否则排队的线程会依次重算。

## 4. 原子性取决于后端

| 操作 | Redis / Memcached | FileStore / MemoryStore |
| --- | --- | --- |
| `read` / `write` | 原子 | 原子 |
| `increment` / `decrement` | 原子 | **不一定**（读-改-写） |
| `fetch`（未命中计算） | 非原子（多线程可同时计算） | 同 |
| 分布式锁 | 可用 `SET NX EX` | 不可用 |

所以"用缓存做计数器"在生产上要用 `Rails.cache.increment` 且后端支持原子自增；
用 FileStore 时它退化成读-改-写。

## 5. 一个能复现的实验

```ruby
# 复现"多线程同时未命中"
require "concurrent"
hits = Concurrent::AtomicFixnum.new(0)
threads = 20.times.map do
  Thread.new do
    Rails.cache.fetch("k", expires_in: 1) { hits.increment; sleep 0.05; :v }
  end
end
threads.each(&:join)
puts hits.value          # 常见结果 > 1：说明多个线程都算了
```

把这个实验再加 `race_condition_ttl` 或上面的单飞锁，观察 `hits` 变成 1。

## 6. 自测

1. 为什么"类级 `||=` 只是慢"这个说法有时不成立？给出一个会坏的例子。
2. `race_condition_ttl` 与单飞锁分别解决什么问题？能同时用吗？
3. 你的项目缓存后端是什么？`increment` 在那里是原子的吗？怎么验证？
