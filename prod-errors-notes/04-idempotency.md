# 04 · 唯一索引不是防弹衣：并发写没有 upsert，8.3 万次撞墙

## 现象

同一个后台任务（给商品生成 embedding，写入一张派生表）在两周多的时间里持续贡献两条错误：

```
ActiveRecord::RecordNotUnique   Duplicate entry '<id>' for key
                                index_<table>_on_product_id
                                54,948 次   10-22 → 11-03

ActiveRecord::NotNullViolation  Column 'product_id' cannot be null
                                27,779 次   10-30 → 11-03
```

两条的栈顶都在同一处 `create`：

```
<embedding service>:55   call
<usage metering>:15      (包了一层计量)
```

## 根因一：check-then-act 在并发下必炸

服务里的意图是「这个商品还没有 embedding 就创建一条」，写法是典型的：

```ruby
unless Spree::ProductEmbedding.exists?(product_id: product.id)   # ← 读
  Spree::ProductEmbedding.create!(product_id: product.id, ...)   # ← 写
end
```

两个 job 同时跑同一个 product 时，两边都读到「不存在」，两边都去 insert，
唯一索引拦下第二个 → `RecordNotUnique`。

**唯一索引保护了数据，但它自己就是异常源**：应用层把「本来就该发生的事」
（并发下的重复插入）当成了程序 bug 来上报。

## 根因二：把「对象消失了」当异常

`product_id` 为 null 的那 2.7 万次，是另一半故事：任务是按 product id 排队的，
执行时商品已经被删了（下架、合并、清理），而代码假设它一定存在。

派生数据（embedding、索引、缓存）的共同特征：**源对象消失是完全正常的**。
如果任务在入口处不检查、写入时又硬要求非空，那它就是在给「正常的业务事件」制造异常。

## 改法

**① 派生表就用 upsert，别用 create。**

```ruby
class Spree
  class ProductEmbedding < ApplicationRecord
    def self.store!(product_id:, vector:, model:)
      upsert(
        { product_id: product_id, vector: vector, model: model, updated_at: Time.current },
        unique_by: :product_id,           # 对应那个唯一索引
        on_duplicate: :update,
        update_only: %i[vector model updated_at]
      )
    end
  end
end
```

一次往返，天然幂等，并发下最后写赢。**派生数据没有「插入」语义，只有「生效」语义。**

**② 如果必须走 ORM，就把冲突当正常路径。**

```ruby
def call
  Spree::ProductEmbedding.create!(product_id: @product_id, vector: v)
rescue ActiveRecord::RecordNotUnique
  Spree::ProductEmbedding.find_by!(product_id: @product_id).update!(vector: v)
end
```

注意这里是 `rescue` 之后**改成更新**，而不是 `retry` 原逻辑——
否则会进入「失败 → 重试 → 再冲突」的循环。

**③ 对象消失要 return，不要 raise。**

```ruby
def perform(product_id)
  product = Spree::Product.find_by(id: product_id)
  return Rails.logger.info("[embedding] product #{product_id} gone, skip") unless product
  ...
end
```

配一条硬约束：`product_id` 上加外键，`on_delete: :cascade`，
让「源对象消失」在数据库层就把派生行带走，应用层根本不用处理。

**④ 任务级互斥（可选，最后一道）。**

同一 product 的 job 本来就该串行。`sidekiq-unique-jobs` 的
`lock: :until_executed`，或一条 `SELECT ... FOR UPDATE` 的 advisory lock 都行。
但注意：**互斥不能替代幂等**——它只是把冲突概率降低，不改变「重复执行是允许的」这个前提。

## 检查项

- [ ] 派生表（embedding / 索引 / 物化缓存）的写路径是 `upsert` 而不是 `create`
- [ ] 有唯一索引的表，应用层是否把 `RecordNotUnique` 当正常路径处理
- [ ] 「源对象可能已删除」的任务是否在入口 `find_by` + return
- [ ] 是否有外键与 `on_delete` 策略，让派生数据跟着源数据走
- [ ] 幂等性是**设计时**要求的，还是事后补的（这两条错误活了 13 天才消失）

## 一句话

**唯一索引会替你守住数据，但不会替你思考并发。**
当一条错误连续两周每天都来报到时，它多半不是 bug，而是**被误报成 bug 的正常行为**。
