---
title: "retry_on 与 discard_on：重试计数存在 job_data 里"
date: 2026-12-14 15:25:00 -0600
categories: [rails, internals]
tags: [rails, activejob, retry, discard, exceptions, jitter, executions]
description: >-
  perform_now 先把 executions 加一再执行；retry_on 的 handler 读这个计数决定"再排一次"还是"放弃"。
  所以重试次数跨进程保存在序列化的 job_data 里，attempts 是总执行次数而不是额外重试次数。
---

> 素材：`activejob` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[perform_later 之后](/posts/activejob-perform-later/)（`executions` 怎么被序列化）、[Queue adapter](/posts/activejob-queue-adapters/)（谁真正重投）。

`retry_on` 的写法很自然：声明异常、给个等待时间就行。但它的实现有一个关键事实：**重试次数不在内存里，而在后端存的那份 job_data 里**。
理解这一点，就不会问"为什么我改了 attempts 但线上没生效"或"为什么清空队列之后重试次数又从头开始"。

## TL;DR

- `perform_now`（`activejob/lib/active_job/execution.rb:45-49`）第一件事是 `self.executions = (executions || 0) + 1`——**每次执行先加一**。
- `retry_on`（`activejob/lib/active_job/exceptions.rb:64`）用 `rescue_from` 注册 handler：读 `executions_for(exceptions)`，未达 `attempts` 就 `retry_job`，达到就放弃。
- 计数来自 `job_data["executions"]`（[序列化](/posts/activejob-perform-later/)里那个字段），所以**跨进程、跨重投**都连续。
- `attempts` 是**总执行次数**：`attempts: 5` 意味着最多跑 5 次（含第一次），不是"额外重试 5 次"。
- 等待时间支持 `wait:` 的数字/时长/算法，并默认带 **jitter**（`JITTER_DEFAULT`），避免同时重投。
- `discard_on`（`:109`）不重试，直接丢弃并跑 `run_after_discard_procs`；handler 查找是**从下往上、沿类层级**。

<details markdown="1">
<summary>English</summary>

`perform_now` increments `executions` before doing anything. `retry_on` registers a `rescue_from` handler that reads `executions_for`, retries with `retry_job` while under `attempts`, and gives up otherwise. The counter lives in the serialised `job_data`, so it survives processes and re-enqueues; `attempts` counts total executions, and waits are jittered by default. `discard_on` skips retries, and handlers resolve bottom-up through the class hierarchy.

</details>

## 一、计数从哪来

```ruby
# activejob/lib/active_job/execution.rb:45-59
def perform_now
  # Guard against jobs that were persisted before we started counting executions by zeroing out nil counters
  self.executions = (executions || 0) + 1

  deserialize_arguments_if_needed

  _perform_job
rescue Exception => exception
  handled = rescue_with_handler(exception)
  return handled if handled

  run_after_discard_procs(exception)
  raise
end
```

源码：`activejob/lib/active_job/execution.rb:45-59`。

三个要点：

1. **先加一**再执行：所以第一次执行时 `executions == 1`；
2. **`rescue_with_handler`**：`retry_on`/`discard_on` 都是通过它生效的——没匹配到 handler 就继续抛；
3. **`run_after_discard_procs`**：即使没有 handler，也会跑"丢弃前"的钩子，然后 re-raise 交给适配器（多数后端会记失败）。

`executions` 是 `attr_accessor` 且被 `serialize` 写进 hash（[见序列化那篇](/posts/activejob-perform-later/)），
所以重投时新进程读到的计数是**上一次保存的值**。

<details markdown="1">
<summary>English</summary>

`perform_now` increments first, dispatches through `rescue_with_handler`, runs discard procs, then re-raises. `executions` is serialised with the job, so a re-enqueue in another process resumes the count.

</details>

## 二、retry_on 的三条分支

```ruby
# activejob/lib/active_job/exceptions.rb:64-82
def retry_on(*exceptions, wait: 3.seconds, attempts: 5, queue: nil, priority: nil, jitter: JITTER_DEFAULT, report: false)
  rescue_from(*exceptions) do |error|
    executions = executions_for(exceptions)
    if attempts == :unlimited || executions < attempts
      ActiveSupport.error_reporter.report(error, source: "application.active_job") if report
      retry_job wait: determine_delay(seconds_or_duration_or_algorithm: wait, executions: executions, jitter: jitter), queue: queue, priority: priority, error: error
    else
      if block_given?
        instrument :retry_stopped, error: error do
          yield self, error
        end
        run_after_discard_procs(error)
      else
        instrument :retry_stopped, error: error
        run_after_discard_procs(error)
        raise error
      end
    end
  end
end
```

源码：`activejob/lib/active_job/exceptions.rb:64-82`。

三条分支：

| 条件 | 行为 |
| --- | --- |
| `attempts == :unlimited` 或 `executions < attempts` | `retry_job wait: ...`（重新入队） |
| 达上限 + 给了 block | 跑 block、发 `retry_stopped`、丢弃 |
| 达上限 + 没 block | 发 `retry_stopped`、丢弃、**re-raise** |

所以"最后一次失败会不会冒泡"取决于你有没有传 block：**传了 block 就吞掉，没传就抛给适配器**。
这也解释了监控上的差异：没有 block 时后端能记到失败；有 block 时你得自己在 block 里上报。

`determine_delay` 支持 `wait: 5.seconds`、`wait: ->(executions) { ... }` 等形态，并对结果应用 jitter。

<details markdown="1">
<summary>English</summary>

Three branches: retry while under the limit (or unlimited), and on the final failure either yield the block (swallowing) or instrument plus re-raise. That difference decides whether the backend sees a failure — with a block you must report yourself.

</details>

## 三、discard_on 与 handler 查找顺序

```ruby
# :109-...
def discard_on(*exceptions, report: false)
```

源码：`activejob/lib/active_job/exceptions.rb:109`。

`discard_on` 不重试：匹配到就直接丢弃（可选 `report: true` 上报），并跑 `run_after_discard_procs`。
它最常见的用途是 `ActiveJob::DeserializationError`——记录被删了，重试也没意义。

查找顺序在注释里写得很明确：

> `retry_on` and `discard_on` handlers are searched from bottom to top, and up the class hierarchy.

也就是**后声明的优先**，然后沿父类往上找。所以：

- 子类的 `retry_on` 会覆盖父类的同类声明；
- 基类里写 `retry_on StandardError` 会兜住所有子类没声明的异常——方便但也容易掩盖问题。

<details markdown="1">
<summary>English</summary>

`discard_on` drops without retrying (optionally reporting) and is the usual answer for `DeserializationError`. Handlers resolve bottom-up and then up the class hierarchy, so subclass declarations win and a base-class `retry_on StandardError` catches everything else.

</details>

## 四、验证

```ruby
# retry_probe.rb —— bin/rails runner
ActiveJob::Base.queue_adapter = :test

class FlakyJob < ActiveJob::Base
  retry_on RuntimeError, wait: 0, attempts: 3
  def perform = raise("boom")
end

adapter = ActiveJob::Base.queue_adapter
job = FlakyJob.perform_later
puts adapter.enqueued_jobs.size            # 1（perform_later 自己）

begin
  job.perform_now                          # executions 变成 1，未达上限 → retry_job 再入队
rescue RuntimeError
  puts "unexpected"
end
puts job.executions                        # 1
puts adapter.enqueued_jobs.size            # 2（多了一次重投）

# 手动把计数推到上限，观察"最后一次"的行为
job.executions = 3
begin
  job.perform_now                          # 没有 block → retry_stopped + re-raise
rescue RuntimeError
  puts "final raise"
end
```

两段行为不同：**未达上限时 handler 只是重投并正常返回；达上限且没传 block 才 re-raise**。

<details markdown="1">
<summary>English</summary>

The probe shows that under the limit the handler simply re-enqueues and `perform_now` returns normally, while at the limit without a block it instruments `retry_stopped` and re-raises.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 重试次数比预期多/少 | `attempts` 是总次数 | 按总次数配置 |
| 最后一次失败没被监控到 | 传了 block，异常被吞 | 在 block 里上报，或不传 block |
| 改了 attempts 没生效 | 旧 job_data 已带计数 | 新任务才按新配置；必要时清队重投 |
| 重试风暴 | 没有 jitter，或 wait 太小 | 用算法 wait，保留默认 jitter |
| 记录删除后一直重试 | 没处理 `DeserializationError` | `discard_on ActiveJob::DeserializationError` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Retry count looks off | `attempts` counts total runs | Configure accordingly |
| Final failure invisible | A block swallowed it | Report inside the block, or omit it |
| Changed `attempts` had no effect | Existing job_data carries the count | Applies to new jobs only |
| Retry storm | No jitter, or tiny waits | Use algorithm waits, keep jitter |
| Endless retries on deleted records | `DeserializationError` unhandled | `discard_on ActiveJob::DeserializationError` |

</details>

## 参考

- `activejob` 8.1.3：`lib/active_job/execution.rb`（`perform_now`）、`lib/active_job/exceptions.rb`（`retry_on`、`discard_on`、`determine_delay`）、`lib/active_job/core.rb`（`executions` 的序列化）。
- [perform_later 之后](/posts/activejob-perform-later/) · [Queue adapter](/posts/activejob-queue-adapters/)
- [Rails 源码地图](/learning/rails-source-map/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activejob/lib/active_job/execution.rb` | L45-L49 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/execution.rb#L45-L49) |
| `activejob/lib/active_job/execution.rb` | L45-L59 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/execution.rb#L45-L59) |
| `activejob/lib/active_job/exceptions.rb` | L64 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/exceptions.rb#L64) |
| `activejob/lib/active_job/exceptions.rb` | L64-L82 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/exceptions.rb#L64-L82) |
| `activejob/lib/active_job/exceptions.rb` | L109 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/exceptions.rb#L109) |

<!-- source-index:end -->
