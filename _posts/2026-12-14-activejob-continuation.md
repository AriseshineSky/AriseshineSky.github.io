---
title: "Active Job Continuation：长任务被打断之后，从哪继续"
date: 2026-12-14 18:55:00 -0600
categories: [rails, internals]
tags: [rails, activejob, continuation, continuable, step, interruption, 8-1]
description: >-
  8.1 新增的 Continuable 把 job 拆成 step：step 之间可跳过、step 内部可用 cursor 续跑。
  被中断时自动重试并带 resumptions 计数——它是"可恢复的长任务"，不是断点续传的全功能实现。
---

> 素材：`activejob` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[perform_later](/posts/activejob-perform-later/)（executions 与重试）、[retry/discard](/posts/activejob-retry-discard/)（中断后靠什么重跑）。

长任务的老问题是"跑到 80% 被重启/部署打断，下次从头再来"。8.1 的答案是 **Continuable**：
把 `perform` 拆成若干个 `step`，已完成的不再跑，进行中的从 cursor 续跑。

## TL;DR

- `include ActiveJob::Continuable` 后，`perform` 里可用 `step :name do ... end`。
- `continue` 通过 **`around_perform :continue`** 包住整个 `perform`（`activejob/lib/active_job/continuable.rb:19`）。
- **不在 step 里的代码每次都会执行**；已完成的 step 被跳过（`skip_step` + `step_skipped` 事件）。
- step 内部用 `step.advance! from: record.id` 记 cursor，恢复时通过 `start: step.cursor` 接上。
- 中断会 `interrupt!(reason: :isolating)`（或外部中断），job 随后被**自动重试**；`resumptions` 计数、`max_resumptions` 限次、`resume_options` 控制等待（默认 5 秒）。
- `isolated: true` 表示该 step 必须独占执行——一旦有进展就必须中断，下轮从头跑这个 step。

<details>
<summary>English</summary>

`Continuable` wraps `perform` with `around_perform :continue` and lets you declare `step` blocks: completed steps are skipped, in-progress steps resume from their cursor, and anything outside a step runs every time. Interruptions trigger an automatic retry governed by `resumptions`, `max_resumptions` and `resume_options`.

</details>

## 一、怎么用

```ruby
# activejob/lib/active_job/continuation.rb 的文档示例
class ProcessImportJob < ApplicationJob
  include ActiveJob::Continuable

  def perform(import_id)
    @import = Import.find(import_id)          # 每次都跑

    step :validate do
      @import.validate!
    end

    step(:process_records) do |step|
      @import.records.find_each(start: step.cursor) do |record|
        record.process
        step.advance! from: record.id          # 记进度
      end
    end

    step :reprocess_records                    # 方法形式
    step :finalize
  end
end
```

三条规则：

1. **step 外每次都跑**（重新 `find`、重设实例变量）；
2. **step 内可断**：`cursor` 让 `find_each(start:)` 跳过已处理部分；
3. **step 可传方法名**：`step :reprocess_records` 会调同名实例方法（签名接受 0 或 1 个参数）。

<details markdown="1">
<summary>English</summary>

Outside a step runs every time; inside, the cursor lets you resume; a step can also name an instance method taking zero or one argument.

</details>

## 二、中断与恢复

```ruby
# activejob/lib/active_job/continuable.rb:13-22
class_attribute :max_resumptions, instance_writer: false
class_attribute :resume_options, instance_writer: false, default: { wait: 5.seconds }
class_attribute :resume_errors_after_advancing, instance_writer: false, default: true

around_perform :continue

def initialize(...)
  super(...)
  self.resumptions = 0
  self.continuation = Continuation.new(self, {})
end
```

源码：`activejob/lib/active_job/continuable.rb:13-22`。

```ruby
# continuation.rb:288-296
def run_step(name, start:, isolated:, &block)
  @isolating ||= isolated

  if isolating? && advanced?
    job.interrupt!(reason: :isolating)
  else
    run_step_inline(name, start: start, &block)
  end
end
```

源码：`activejob/lib/active_job/continuation.rb:288-296`。

四个状态量：

| 量 | 作用 |
| --- | --- |
| `resumptions` | 已恢复次数（每次重试 +1） |
| `max_resumptions` | 上限，超过就不再自动恢复 |
| `resume_options` | 恢复时的入队选项（默认 `wait: 5.seconds`） |
| `resume_errors_after_advancing` | 有进展后再出错是否也算一次（默认 true） |

`isolated: true` 的语义：**只要有进展就必须中断**（`advanced?` 为真时 `interrupt!`），保证该 step 下次从头执行——
适合"必须整体重放"的步骤（例如批量替换某集合）。

<details markdown="1">
<summary>English</summary>

Interruptions look at `resumptions`, `max_resumptions`, `resume_options` and `resume_errors_after_advancing`; `isolated: true` forces an interruption as soon as the step advances, so it replays from the start next time.

</details>

## 三、它不是什么

| 期待 | 现实 |
| --- | --- |
| 精确断点续传（任意一行） | 只能在 step 边界 + cursor 粒度恢复 |
| 跨 job 事务一致 | 每个 step 的执行与外部副作用仍要自己保证幂等 |
| 取代 `retry_on` | 中断走的是"恢复"路径，业务异常仍归 `retry_on` |
| 无限恢复 | 受 `max_resumptions` 限制 |

一个实践建议：**step 之间不要共享可变状态**（例如 `@cursor` 手动维护），否则恢复时容易错位——用 `step.advance!` 而不是自己记。

<details markdown="1">
<summary>English</summary>

It is not arbitrary checkpointing, not transactional, not a replacement for `retry_on`, and not unlimited; prefer `step.advance!` over hand-rolled state.

</details>

## 四、验证

```ruby
# continuation_probe.rb —— bin/rails runner
class ProbeJob < ActiveJob::Base
  include ActiveJob::Continuable

  def perform
    step(:a) { puts "a" }
    step(:b) { |s| puts "b at #{s.cursor}"; s.advance! from: 1 }
    step(:c) { puts "c" }
  end
end

job = ProbeJob.new
puts job.respond_to?(:continuation)      # true
puts job.resumptions                     # 0
puts ProbeJob.resume_options.inspect     # {wait: 5 seconds}

job.perform_now
# 输出 a / b at nil / c
```

第二次执行（模拟恢复）时 `a` 会被跳过——这正是 `skip_step` + `step_skipped` 的作用。

<details markdown="1">
<summary>English</summary>

The probe shows the continuation object, the counters, default resume options, and a normal run; a resumed run skips completed steps.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 恢复后重复处理 | 没用 cursor 或自己维护状态 | 用 `step.cursor` + `advance!` |
| 无限恢复 | `max_resumptions` 未设 | 设上限并配告警 |
| step 外状态丢失 | 只在 step 外初始化一次 | 每次 `perform` 重建 |
| 中断被当成失败 | 中断走恢复而非 `retry_on` | 区分两类异常 |
| 隔离 step 老从头跑 | `isolated: true` 的设计 | 确认是否真的需要隔离 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Reprocessing on resume | Cursor unused or hand-managed | Use `step.cursor` and `advance!` |
| Endless resumptions | `max_resumptions` unset | Set a cap and alert |
| State lost outside steps | Initialised only once | Rebuild each `perform` |
| Interruptions treated as failures | They resume, not retry | Separate the two |
| Isolated step always restarts | By design | Confirm isolation is needed |

</details>

## 参考

- `activejob` 8.1.3：`lib/active_job/continuable.rb`（`step`、`resumptions`、`resume_options`、`around_perform :continue`）、`lib/active_job/continuation.rb`（`run_step`、`interrupt!`、`skip_step`）。
- [perform_later](/posts/activejob-perform-later/) · [retry_on 与 discard_on](/posts/activejob-retry-discard/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activejob/lib/active_job/continuable.rb` | L13-L22 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/continuable.rb#L13-L22) |
| `activejob/lib/active_job/continuable.rb` | L19 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/continuable.rb#L19) |
| `activejob/lib/active_job/continuation.rb` | L288-L296 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/continuation.rb#L288-L296) |

<!-- source-index:end -->
