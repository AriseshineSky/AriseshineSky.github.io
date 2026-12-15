---
title: "测试 job：perform_enqueued_jobs 与四个断言"
date: 2026-12-14 17:00:00 -0600
categories: [rails, internals]
tags: [rails, activejob, testing, test-helper, assertions, perform-enqueued-jobs]
description: >-
  Active Job 的测试只有两条路：断言"入队了"（不动 job），或把队列真的跑一遍（perform_enqueued_jobs）。
  四个断言方法共用一套过滤器，而 flush 时机决定了断言能在哪一步做。
---

> 素材：`activejob` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[perform_later](/posts/activejob-perform-later/)（入队与序列化）、[Queue adapter](/posts/activejob-queue-adapters/)（test adapter 的 `enqueued_jobs`）、[retry/discard](/posts/activejob-retry-discard/)（断言重试行为）。

测 job 有两种意图，很多人混在一起：**验证调用方有没有把任务排进去**，和**验证任务本身跑起来对不对**。
前者用断言（不动队列），后者用 `perform_enqueued_jobs`（真的执行）。搞混就会出现"我怎么断言都过"或"测试把生产 job 跑了"。

## TL;DR

- `assert_enqueued_with`（`test_helper.rb:406`）与 `assert_performed_with`（`:510`）是**断言**，不改队列。
- `perform_enqueued_jobs`（`:620`）在 block 内执行符合条件的 job，并在结束时清空；不传 block 时影响后续所有 job。
- 两者共用过滤器：`only:` / `except:` / `queue:` / `at:`。
- `flush_enqueued_jobs`（`:724`）是底层执行器；断言失败时的清理也靠它。
- `ActiveJob::TestHelper` 依赖 **test adapter**——如果测试里把 adapter 设成别的，断言会失效。
- 断言失败信息会打印 payload 差异，比 `assert_equal` 好用。

<details markdown="1">
<summary>English</summary>

Two intents: assert that something was enqueued, or actually run the jobs. The four helpers share filters (`only`, `except`, `queue`, `at`); `perform_enqueued_jobs` executes matching jobs (and with a block, only within it) then clears, while the assertions leave the queue alone. All of it depends on the test adapter.

</details>

## 一、断言：不动队列

```ruby
# activejob/lib/active_job/test_helper.rb:406-...
def assert_enqueued_with(job: nil, args: nil, at: nil, queue: nil, priority: nil, &block)
```

源码：`activejob/lib/active_job/test_helper.rb:406`。

```ruby
# :510
def assert_performed_with(job: nil, args: nil, at: nil, queue: nil, priority: nil, &block)
```

源码：`activejob/lib/active_job/test_helper.rb:510`。

| 方法 | 断言什么 | 需要 `perform_enqueued_jobs` 吗 |
| --- | --- | --- |
| `assert_enqueued_with` | 队列里有匹配的 job | 不需要 |
| `assert_no_enqueued_jobs` | 队列里没有 | 不需要 |
| `assert_performed_with` | 执行过匹配的 job | **需要**（否则什么都没执行） |
| `assert_no_performed_jobs` | 没执行过 | 不需要 |

`assert_performed_with` 之所以需要执行，是因为 test adapter 的 `performed_jobs` 只有在 job 真的跑过之后才有内容。

```ruby
# 典型写法
def test_welcome_email
  assert_enqueued_with(job: WelcomeMailJob, args: [users(:alice)]) do
    users(:alice).welcome!
  end
end
```

参数比对用的是**序列化后的参数**（GlobalID），不是对象本身——所以传 `users(:alice)` 能匹配 `gid://...`。

<details markdown="1">
<summary>English</summary>

The assertions do not run anything; `assert_performed_with` requires execution because the test adapter only records performed jobs. Arguments are compared after serialisation (GlobalIDs), not by object identity.

</details>

## 二、执行：perform_enqueued_jobs

```ruby
# :620
def perform_enqueued_jobs(only: nil, except: nil, queue: nil, at: nil, &block)
```

源码：`activejob/lib/active_job/test_helper.rb:620`。

三种用法：

```ruby
# 1) 只在这个 block 内执行（推荐）
perform_enqueued_jobs do
  SomeJob.perform_later(1)
end

# 2) 只执行某个 job 类
perform_enqueued_jobs(only: SomeJob) { ... }

# 3) 不加 block：后续所有入队都立即执行（影响整段测试）
perform_enqueued_jobs
```

第 3 种是"全局开关"语义，`teardown` 时会还原并 flush。混用会很难排查，**优先用 block 形式**。

`only:`/`except:` 接受类、类数组或字符串（`"SomeJob"`），`queue:` 接受队列名，`at:` 接受时间点（配合 `enqueue_at`）。

<details markdown="1">
<summary>English</summary>

Block form is preferred; the bare form flips a switch for the rest of the test. Filters accept classes, arrays or strings, plus queue names and time points.

</details>

## 三、flush：谁真正执行

```ruby
# :724
def flush_enqueued_jobs(only: nil, except: nil, queue: nil, at: nil)
```

源码：`activejob/lib/active_job/test_helper.rb:724`。

`perform_enqueued_jobs` 的 block 结束时做的就是这个：**按过滤器取出 `enqueued_jobs`，逐个 `perform_now`，然后清空**。
所以：

- 执行期间 `enqueued_jobs` 是"已取出但还没跑完"的状态；
- 执行中再入队的 job 会被**这一轮**继续取出（直到队列空）；
- 断言要放在执行**之后**——`assert_performed_with` 看的是 `performed_jobs`。

一个常见坑：job 里 `retry_on` 触发重投时，`perform_enqueued_jobs` 会**把重投也执行掉**（因为队列里又有新 job），
所以在"重试"测试里要显式控制 `attempts`，否则会连跑到上限。

<details markdown="1">
<summary>English</summary>

`flush_enqueued_jobs` takes matching entries, performs them in order and clears; jobs enqueued during the loop are picked up too. Assertions on performed jobs must come after execution, and retry tests must bound `attempts` or the loop will run to exhaustion.

</details>

## 四、验证

```ruby
# job_test_probe.rb —— bin/rails runner（用 TestHelper 需要 test 环境）
require "active_job/test_helper"
include ActiveJob::TestHelper

ActiveJob::Base.queue_adapter = :test

class ProbeJob < ActiveJob::Base
  def perform(x) = $performed = x
end

assert_enqueued_with(job: ProbeJob, args: [1]) { ProbeJob.perform_later(1) }
puts "enqueued ok"

perform_enqueued_jobs { ProbeJob.perform_later(2) }
puts $performed                                  # 2
assert_performed_with(job: ProbeJob, args: [2])
puts "performed ok"

assert_no_enqueued_jobs { }                      # 队列已清空
puts "queue empty"
```

三段对应三种断言；注意最后一段能通过，是因为 `perform_enqueued_jobs` 结束时已经清空队列。

<details markdown="1">
<summary>English</summary>

The probe asserts an enqueue, runs the queue once, asserts the performed job, and shows the queue is empty afterwards.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| `assert_performed_with` 永远失败 | 没执行 | 包在 `perform_enqueued_jobs` 里 |
| 断言不到入队 | adapter 不是 `:test` | 测试基类里设回来 |
| 参数匹配不上 | 传了对象，序列化后是 GID | 断言用同样的对象，或直接写 GID |
| 测试慢 | 不带 block 的 `perform_enqueued_jobs` 影响全局 | 用 block 形式 |
| 重试测试跑太多次 | 重投被继续执行 | 限制 `attempts`，或断言 `enqueued_jobs` 计数 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| `assert_performed_with` always fails | Nothing ran | Wrap in `perform_enqueued_jobs` |
| Enqueue assertions fail | Adapter isn't `:test` | Set it in the test base class |
| Args don't match | Objects become GIDs | Assert with the same objects, or the GID |
| Slow tests | Bare `perform_enqueued_jobs` leaks | Use the block form |
| Retry tests run to the limit | Re-enqueues are executed | Bound `attempts`, or assert counts |

</details>

## 参考

- `activejob` 8.1.3：`lib/active_job/test_helper.rb`（`assert_enqueued_with`、`assert_performed_with`、`perform_enqueued_jobs`、`flush_enqueued_jobs`）、`lib/active_job/queue_adapters/test_adapter.rb`。
- [perform_later](/posts/activejob-perform-later/) · [Queue adapter](/posts/activejob-queue-adapters/) · [retry/discard](/posts/activejob-retry-discard/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `test_helper.rb` | L406 | [查看](https://github.com/rails/rails/blob/v8.1.3/test_helper.rb#L406) |
| `activejob/lib/active_job/test_helper.rb` | L406 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/test_helper.rb#L406) |
| `activejob/lib/active_job/test_helper.rb` | L510 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/test_helper.rb#L510) |
| `activejob/lib/active_job/test_helper.rb` | L620 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/test_helper.rb#L620) |
| `activejob/lib/active_job/test_helper.rb` | L724 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/test_helper.rb#L724) |

<!-- source-index:end -->
