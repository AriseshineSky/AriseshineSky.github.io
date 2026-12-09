# 04 · 共享数据结构：Hash/Array 的"条件安全"与 copy-on-write

> 系列导航：[Ruby/Rails 线程安全·高级课堂](./README.md)；上一章：[03 同步原语](./03-sync-primitives.md)。

Ruby 的可变容器既不是"完全不安全"，也不是"随便用都安全"。它们的契约是**条件安全**：
单次操作原子，但**多步操作之间**没有任何保证。

## 1. "条件安全"具体指什么

| 操作 | 线程安全吗 | 说明 |
| --- | --- | --- |
| `h[key] = v`（单次） | 单次原子 | CRuby 内部有 GVL，不会写出半个 entry |
| `h.key?(k)` 后再 `h[k] = v` | **不安全** | 典型的 check-then-act |
| 一边 `h.each` 一边别的线程 `h[k] = v` | **不安全** | 迭代过程可能看到不一致状态（CRuby 会抛 `RuntimeError: can't add a new key into hash during iteration`） |
| `a << x` | 单次原子 | 但"读 size 再按下标写"不安全 |
| `h.delete(k)` 与 `h[k]` 并发 | 不安全 | 读到 nil 不等于"不存在" |

所以正确的说法是：**容器保证"单次操作不被撕裂"，不保证"你的用法正确"。**

## 2. 三种可用的应对

### A. 加锁（最简单）

```ruby
class SafeCache
  def initialize = (@h = {}; @m = Mutex.new)
  def get(k) = @m.synchronize { @h[k] }
  def set(k, v) = @m.synchronize { @h[k] = v }
  def fetch(k) = @m.synchronize { @h.key?(k) ? @h[k] : (@h[k] = yield) }   # 整段在锁内
end
```

代价：读也被串行化；`yield` 在锁内执行（可能很慢），要把"计算"移出锁（见第 6 章的 double-check）。

### B. copy-on-write（读多写少的最优解）

```ruby
class CowCache
  def initialize = @h = {}.freeze
  def get(k) = @h[k]                     # 无锁读
  def set(k, v)
    loop do
      old = @h
      new = old.merge(k => v).freeze
      return new if @h.equal?(old) && (replace(old, new); true)
    end
  end
  private
  def replace(old, new) = @h = new       # 单次引用赋值，原子
end
```

要点：

- **读路径完全无锁**（这是它相对 Mutex 的唯一优势，也是最常用的优势）；
- 每次写都复制整表 → 只适合**表小、写少读多**（配置、路由表、特性开关）；
- `@h = new` 是单次引用赋值，天然原子（GVL 下不会被切在半路）。

### C. 用并发库（当你要的是原子语义）

`concurrent-ruby` 1.3.6（本机已装）提供的不是"锁"，而是**原子操作**：

```ruby
require "concurrent"

map = Concurrent::Map.new
map.put_if_absent(:key, value)                   # 原子：键不存在才写入字面量
map.fetch_or_store(:key2) { expensive_default }  # 原子：键不存在才执行块并存储（块只跑一次）
map.compute_if_absent(:key3) { compute }         # 语义更明确的版本，同样保证块只跑一次

counters = Concurrent::AtomicFixnum.new(0)
counters.increment                                 # 原子自增
counters.update { |v| v + 10 }                     # 原子更新

ref = Concurrent::AtomicReference.new({}.freeze)
ref.update { |h| h.merge(a: 1) }                   # CAS 循环，失败自动重试
```

| 你要的语义 | 用 |
| --- | --- |
| "不存在才创建" | `fetch_or_store`（带块）或 `put_if_absent(key, value)`（字面量） |
| 计数器 | `AtomicFixnum` |
| 整体替换引用（读多写少） | `AtomicReference#update` + 不可变值 |
| 需要多个字段一起变 | **别用这些**：打包成不可变对象，整体 CAS |

## 3. 冻结与共享

```ruby
CONFIG = { timeout: 5, retries: 3 }.freeze
CONFIG[:timeout] = 99        # FrozenError —— 把 bug 变成异常，而不是数据竞争
```

`freeze` 只保护**这一层**：`{ list: [] }.freeze` 里那个数组仍然可变。
深层不可变要自己保证（或直接用 `Data`/`Struct` 构造值对象并逐层冻结）。

`Ractor.shareable?(obj)` 是更强的检查（深冻结 + 无未冻结引用）：

```ruby
Ractor.shareable?({ a: 1 }.freeze)          # => true
Ractor.shareable?({ a: [] }.freeze)         # => false（内层数组没冻结）
```

即使不用 Ractor，这个函数也是**"这块数据是否真的不可变"的现成检查器**。

## 4. 实验

```ruby
# 1) 复现"迭代期间写"的异常
h = { a: 1, b: 2 }
t = Thread.new { 1000.times { |i| h[:"k#{i}"] = i } }
begin
  h.each { |k, v| sleep 0.001 }
rescue => e
  puts "#{e.class}: #{e.message}"     # can't add a new key into hash during iteration
end
t.join

# 2) 对比 COW：读路径无锁，写路径复制
# 3) 用 Concurrent::AtomicFixnum 把第 2 章的丢更新实验改写一遍
```

## 5. 自测

1. `h[key] = v` 是原子的，为什么"先查再写"不是？
2. copy-on-write 的写代价是什么？什么规模下不该用？
3. `Ractor.shareable?` 返回 false 的两种典型原因是什么？
