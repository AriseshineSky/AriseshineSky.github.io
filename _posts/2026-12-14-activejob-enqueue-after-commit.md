---
title: "入队时机：enqueue_after_transaction_commit 与那条 commit 钩子"
date: 2026-12-14 19:05:00 -0600
categories: [rails, internals]
tags: [rails, activejob, transactions, enqueue-after-commit, active-record, consistency]
description: >-
  job 在事务里入队，worker 可能在事务提交前就取走它——于是 job 读不到那条记录。8.x 的答案是
  enqueue_after_transaction_commit：用 ActiveRecord.after_all_transactions_commit 把入队推到提交之后。
---

> 素材：`activejob` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[perform_later](/posts/activejob-perform-later/)（入队路径）、[事务与回调](/posts/activerecord-transactions-callbacks/)（`after_commit` 的语义）。

"job 里查不到刚才那条记录"是 Active Job 最经典的一致性问题：**入队发生在事务内，执行发生在事务外**。
如果 worker 抢在提交前取到 job，它查到的是"还没有这条记录"的世界。这一篇讲 8.x 的内建解法与它的边界。

## TL;DR

- 问题本质：`perform_later` 立即把 job 推进后端，而数据库事务可能还没提交。
- 老方案是手动放进 `after_commit`——正确但容易忘。
- 8.x 提供 `enqueue_after_transaction_commit`（`enqueuing.rb:53` 的 `class_attribute`，**默认 false**）。
- 打开后 `raw_enqueue` 会包在 **`ActiveRecord.after_all_transactions_commit`** 里（`enqueue_after_transaction_commit.rb:24-32`）。
- `perform_all_later` 也按每个 job 类的设置**分区**：立即入队的先走，延迟的等提交（`:17-22`）。
- 这个模块只在 **Active Job 与 Active Record 都加载**时被 include（railtie 的 `on_load` 嵌套），没有 AR 时行为不变。
- 代价：**提交失败的 job 永远不会入队**（这正是想要的），而"入队成功"的返回值在延迟模式下要等提交后才最终成立。

<details>
<summary>English</summary>

The job is pushed before the transaction commits, so a worker can read the pre-commit world. 8.x offers `enqueue_after_transaction_commit`, which wraps `raw_enqueue` in `ActiveRecord.after_all_transactions_commit` and partitions `perform_all_later` accordingly; the module is only included when both frameworks are loaded.

</details>

## 一、问题与开关

```ruby
# activejob/lib/active_job/enqueuing.rb:53
class_attribute :enqueue_after_transaction_commit, instance_accessor: false, instance_predicate: false, default: false
```

源码：`activejob/lib/active_job/enqueuing.rb:53`。

默认是 **false**（保持旧行为），所以升级不会自动改变语义。打开方式有两种：

```ruby
# 全局
config.active_job.enqueue_after_transaction_commit = :always   # 或 true

# 单个类
class WelcomeJob < ApplicationJob
  self.enqueue_after_transaction_commit = true
end
```

railtie 里专门把它从"统一应用"的选项列表中排除（`railtie.rb:60-64`），因为**它不能全局平铺到 `ActiveJob::Base`**——
每个 job 类可以有自己的选择。

<details markdown="1">
<summary>English</summary>

It defaults to false, can be set globally in config or per class, and is explicitly excluded from the blanket config application because it is a per-class decision.

</details>

## 二、实现：一个 commit 钩子

```ruby
# activejob/lib/active_job/enqueue_after_transaction_commit.rb:24-32
def raw_enqueue
  if self.class.enqueue_after_transaction_commit
    self.successfully_enqueued = true
    ActiveRecord.after_all_transactions_commit do
      self.successfully_enqueued = false
      super
    end
    self
  else
    super
  end
end
```

源码：`activejob/lib/active_job/enqueue_after_transaction_commit.rb:24-32`。

三个细节：

1. **`successfully_enqueued = true` 先行**，进入 commit 钩子时先置 false 再 `super`——于是"真正的入队"发生在提交后，标记也随之更新；
2. **`after_all_transactions_commit`**（注意是 all）：嵌套事务里也会等最外层提交，与 `after_commit` 语义一致；
3. **没有事务时立即执行**：`after_all_transactions_commit` 在没有打开事务时直接 yield，所以非事务场景零开销。

`perform_all_later` 的重写（`:17-22`）则按类分区，两类都为空时不做事。

<details markdown="1">
<summary>English</summary>

The flag flips the success marker before deferring, the actual enqueue runs inside `after_all_transactions_commit`, and outside a transaction it executes immediately; `perform_all_later` partitions jobs by their class setting.

</details>

## 三、边界与陷阱

| 场景 | 行为 |
| --- | --- |
| 事务回滚 | **不会入队**（这正是要的） |
| 事务外调用 | 立即入队，无额外开销 |
| 嵌套事务 | 等最外层提交（all transactions） |
| 手动 `after_commit` | 两者叠加会变成"提交后再延迟一次"，注意别重复 |
| 测试里用事务夹具 | 外层事务永不提交 → **job 永不入队**（测试里要显式关掉或改用 `perform_enqueued_jobs` 的非事务模式） |

最后一条是最常见的坑：**测试用 transactional fixtures 时，`after_all_transactions_commit` 永远不触发**。
所以测试里断言入队会失败——这不是 bug，而是"事务夹具模拟的是同一个永远不提交的事务"。

<details markdown="1">
<summary>English</summary>

Rollbacks never enqueue, calls outside a transaction are immediate, nested transactions wait for the outermost commit, and transactional test fixtures never commit — so assertions on enqueueing fail unless you account for it.

</details>

## 四、验证

```ruby
# enqueue_timing_probe.rb —— bin/rails runner
ActiveJob::Base.queue_adapter = :test

class DeferredJob < ActiveJob::Base
  self.enqueue_after_transaction_commit = true
  def perform = nil
end

adapter = ActiveJob::Base.queue_adapter
adapter.enqueued_jobs.clear

# 1) 事务外：立即入队
DeferredJob.perform_later
puts adapter.enqueued_jobs.size          # 1

# 2) 事务内：提交前不入队
adapter.enqueued_jobs.clear
ActiveRecord::Base.transaction do
  DeferredJob.perform_later
  puts adapter.enqueued_jobs.size        # 0（等提交）
end
puts adapter.enqueued_jobs.size          # 1（提交后）
```

两段对比就是这条机制的全部效果：**只在事务内被推迟**，事务外没有额外成本。

<details markdown="1">
<summary>English</summary>

Outside a transaction it enqueues immediately; inside one the queue stays empty until commit. That contrast is the whole mechanism.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| job 读不到刚创建的记录 | 入队早于提交 | 打开 `enqueue_after_transaction_commit` |
| 测试断言入队失败 | 事务夹具不提交 | 改配置或改用非事务夹具 |
| 回滚后仍有 job | 旧行为 | 同上；或手动 `after_commit` |
| 入队返回值不准 | 延迟模式下提交后才成立 | 别用返回值做即时判断 |
| 想只对某些 job 延迟 | 全局设置太粗 | 用 per-class `self.enqueue_after_transaction_commit = true` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Job can't see a fresh record | Enqueued before commit | Enable `enqueue_after_transaction_commit` |
| Enqueue assertions fail in tests | Fixtures never commit | Change config or fixtures |
| Jobs survive a rollback | Old behaviour | Same fix, or `after_commit` |
| Return value looks wrong | Deferred mode settles at commit | Don't branch on it |
| Only some jobs should defer | Global is too coarse | Set it per class |

</details>

## 参考

- `activejob` 8.1.3：`lib/active_job/enqueuing.rb`（`enqueue_after_transaction_commit`）、`lib/active_job/enqueue_after_transaction_commit.rb`（`raw_enqueue`、`perform_all_later`）、`lib/active_job/railtie.rb`（on_load 嵌套与配置排除）。
- [perform_later](/posts/activejob-perform-later/) · [事务与回调](/posts/activerecord-transactions-callbacks/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `enqueuing.rb` | L53 | [查看](https://github.com/rails/rails/blob/v8.1.3/enqueuing.rb#L53) |
| `enqueue_after_transaction_commit.rb` | L24-L32 | [查看](https://github.com/rails/rails/blob/v8.1.3/enqueue_after_transaction_commit.rb#L24-L32) |
| `activejob/lib/active_job/enqueuing.rb` | L53 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/enqueuing.rb#L53) |
| `railtie.rb` | L60-L64 | [查看](https://github.com/rails/rails/blob/v8.1.3/railtie.rb#L60-L64) |
| `activejob/lib/active_job/enqueue_after_transaction_commit.rb` | L24-L32 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/enqueue_after_transaction_commit.rb#L24-L32) |

<!-- source-index:end -->
