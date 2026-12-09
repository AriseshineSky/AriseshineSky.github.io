# 02 · 竞态解剖：原子性、可见性、不变式

> 系列导航：[Ruby/Rails 线程安全·高级课堂](./README.md)；上一章：[01 GVL](./01-gvl-mental-model.md)。

竞态不是"运气不好"，它有固定的四种形态。训练的目标是**看到代码就能归类**，而不是等测试偶发失败。

## 1. 四种形态

| 形态 | 长相 | 后果 |
| --- | --- | --- |
| **丢更新**（lost update） | 读-改-写，中间有调度点 | 计数偏小、库存超卖 |
| **检查后行动**（check-then-act） | `if 条件` 与 `执行` 之间状态变了 | 重复创建、重复扣款 |
| **发布未完成对象**（unsafe publication） | 先挂引用，再填内容 | 别人看到半成品 |
| **不变量被撕裂**（torn invariant） | 两个字段必须一起改 | 读到 `A` 有了、`B` 还没有 |

## 2. 丢更新

```ruby
class Inventory
  def initialize(stock) = @stock = stock
  def take(n)
    raise "sold out" if @stock < n
    @stock -= n            # 读 @stock → 减 → 写回，三步
  end
  attr_reader :stock
end
```

10 个线程各 `take(1)`，库存 5：如果 `take` 中间有 DB/日志/让出，就会出现"卖出 7 件"。
**修法**：把"判断 + 扣减"放进同一把锁，或者交给数据库做原子更新
（`UPDATE ... SET stock = stock - 1 WHERE stock >= 1`）。

## 3. 检查后行动

```ruby
def find_or_create_user(email)
  User.find_by(email: email) || User.create!(email: email)   # 两次独立查询
end
```

两个请求同时到达 → 两个都 `find_by` 得到 nil → 两个都 `create!`。
**修法**：唯一索引 + 捕获 `ActiveRecord::RecordNotUnique` 重查；或 `create_or_find_by`（它内部就是这么做的）。

## 4. 发布未完成对象

```ruby
class Registry
  def initialize
    @items = {}
    @index = {}            # 两个结构必须同步维护
  end
  def add(item)
    @items[item.id] = item
    @index[item.name] = item   # 如果这里让出，别人会看到 @items 有、@index 没有
  end
end
```

**修法**：让"两个结构"变成一个结构；或先构造完整的新副本，最后一步原子替换
（copy-on-write，见第 4 章）。

## 5. 不变量被撕裂

```ruby
@total_cents += price
@total_count += 1     # 这两行之间，别人读到的 "平均价" 是错的
```

**修法**：把需要一起读的字段打包成一个不可变对象（`Data`/`Struct` + freeze），整体替换引用：

```ruby
Total = Data.define(:cents, :count)
@total = Total.new(cents: @total.cents + price, count: @total.count + 1)
```

## 6. 最小复现实验（本机可跑）

```ruby
# 用 sleep 0 制造调度点，把"偶发"变成"稳定复现"
counter = 0
threads = 8.times.map do
  Thread.new { 2_000.times { c = counter; sleep 0; counter = c + 1 } }
end
threads.each(&:join)
puts counter        # 远小于 16000
```

训练要求：**每个 bug 都要能写成"两步 + 一个中间点"**。写不出来，说明还没定位到真正的竞态。

## 7. 在 code review 里怎么发现

按这个顺序扫一遍，绝大多数问题会浮出来：

1. 这段代码读了哪些**可变共享状态**？（类变量、类 ivar、全局、缓存、连接、单例）
2. 哪些是**读-改-写**？中间有没有调用（IO、DB、日志、`sleep`、回调、`yield`）？
3. 哪些是**先检查再行动**？检查与行动之间会不会被别人改？
4. 有没有**两个字段必须同时正确**？它们是不是在同一个原子步骤里更新？
5. 谁负责加锁？**锁保护的范围是否覆盖了所有访问路径**（包括"只读快路径"）？

## 8. 自测

1. `User.find_by(...) || User.create!(...)` 属于哪种形态？为什么唯一索引能修，而 `rescue` 不能省？
2. 把两个字段打包成不可变对象，为什么能同时解决"撕裂"和"发布未完成"？
3. 你的代码里最后一条"看起来很安全"的读-改-写是什么？它的原子性来自哪里？
