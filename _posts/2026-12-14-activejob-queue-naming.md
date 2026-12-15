---
title: "队列名与前缀：queue_as 的三种写法，和 Proc 才求值的细节"
date: 2026-12-14 16:55:00 -0600
categories: [rails, internals]
tags: [rails, activejob, queue-name, queue-as, prefix, priority, configuration]
description: >-
  queue_as 只做一件事：设 queue_name。但 queue_name 可以是字符串、符号，也可以是一个 Proc——Proc 要到实例
  第一次取队列名时才 instance_exec 求值。前缀与分隔符则是在生成队列名时拼进去的。
---

> 素材：`activejob` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[perform_later](/posts/activejob-perform-later/)（队列名怎么被序列化）、[Queue adapter](/posts/activejob-queue-adapters/)（谁消费队列）。

队列名看起来是最无聊的配置，但它有两个容易踩的点：**Proc 的求值时机**，以及**前缀是拼在名字前面还是被吞掉**。
这一篇把 `queue_as`、`queue_name_from_part`、`queue_name_prefix` 三者的关系理清。

## TL;DR

- `queue_as :reports` 走 `queue_name_from_part`：`[prefix.presence, "reports"].compact.join(delimiter)`。
- `queue_as { "reports_#{x}" }` 把 **Proc 本身**存进 `queue_name`，**实例第一次取队列名时才 `instance_exec`** 求值。
- 默认分隔符是 `"_"`（`queue_name_delimiter`），所以 `prefix: "app"` + `reports` → `"app_reports"`。
- `queue_as` 的 `default_queue_name` 是 `"default"`（未指定时）。
- `queue_with_priority`（`:39`）与 `priority`（`:53`）是同一套模式：可传值或 block。
- 队列名最终进 `job_data["queue_name"]`（[序列化那篇](/posts/activejob-perform-later/)），所以**改前缀不会迁移旧任务**。

<details markdown="1">
<summary>English</summary>

`queue_as` only sets `queue_name`; a block is stored as a Proc and evaluated with `instance_exec` the first time an instance asks for its queue name. Prefix and delimiter are applied by `queue_name_from_part`, defaulting to `"_"`, and the resulting name is serialised into the job payload — so changing a prefix does not migrate existing jobs.

</details>

## 一、三种写法

```ruby
# activejob/lib/active_job/queue_name.rb:39-51
def queue_as(part_name = nil, &block)
  if block_given?
    self.queue_name = block
  else
    self.queue_name = queue_name_from_part(part_name)
  end
end

def queue_name_from_part(part_name) # :nodoc:
  queue_name = part_name || default_queue_name
  name_parts = [queue_name_prefix.presence, queue_name]
  -name_parts.compact.join(queue_name_delimiter)
end
```

源码：`activejob/lib/active_job/queue_name.rb:39-51`。

| 写法 | 存进 `queue_name` | 什么时候求值 |
| --- | --- | --- |
| `queue_as :reports` | `"reports"`（已拼好前缀） | 类加载时 |
| `queue_as "reports"` | 同上 | 类加载时 |
| `queue_as { ... }` | **Proc** | 实例第一次 `queue_name` 时 |

第三条是关键：

```ruby
# :61-67
def queue_name
  if @queue_name.is_a?(Proc)
    @queue_name = self.class.queue_name_from_part(instance_exec(&@queue_name))
  end
  @queue_name
end
```

源码：`activejob/lib/active_job/queue_name.rb:61-67`。

注意它**改写实例变量**（缓存），所以 Proc 只对每个实例求值一次。这也意味着 `queue_as` 的 block 可以读实例状态（比如按 tenant 分队列），
但不能读"入队之后才变"的东西。

<details markdown="1">
<summary>English</summary>

Blocks are stored as Procs and evaluated once per instance (the result is memoised into the ivar), so a block can read instance state but not anything that changes after enqueue.

</details>

## 二、前缀与分隔符

```ruby
# :54-57
included do
  class_attribute :queue_name, instance_accessor: false, default: -> { self.class.default_queue_name }
  class_attribute :queue_name_delimiter, instance_accessor: false, default: "_"
  class_attribute :queue_name_prefix
end
```

源码：`activejob/lib/active_job/queue_name.rb:54-57`。

三个细节：

1. **`queue_name` 默认是 Proc**（返回 `default_queue_name`），所以默认值本身也走"首次求值"路径；
2. **`queue_name_prefix` 默认 nil**，`.presence` 后 `compact` 掉，所以没配前缀时不会出现前导分隔符；
3. **分隔符默认 `"_"`**，改成 `":"` 可以得到 `"app:reports"` 这种 Sidekiq 风格的命名。

常见配置：

```ruby
# config/application.rb
config.active_job.queue_name_prefix = Rails.env          # production_reports
config.active_job.queue_name_delimiter = "_"
```

`Rails.env` 做前缀是很常见的做法，但要注意**它会让开发环境的队列名与生产不同**——如果适配器是多环境共用的（比如共享 Redis），
调试时会找不到队列。

<details markdown="1">
<summary>English</summary>

The default value is itself a Proc, the prefix is nil by default (so no leading delimiter), and the delimiter defaults to `"_"`. A common configuration uses `Rails.env` as prefix, which changes queue names per environment and can confuse shared-broker debugging.

</details>

## 三、优先级

```ruby
# active_job/queue_priority.rb:39 / :53
def queue_with_priority(priority = nil, &block)
def priority
```

源码：`activejob/lib/active_job/queue_priority.rb:39`。

与 `queue_as` 同构：可传值或 block，block 延迟求值。优先级最终进 `job_data["priority"]`，
由适配器决定语义（Sidekiq 用数字越小越高，Solid Queue 类似）。

一个细节：`queue_with_priority` 的 block 求值时也能读实例状态，所以能做到"按 payload 决定优先级"——
但同样只在入队那一刻生效，改配置不会影响已入队的任务。

<details markdown="1">
<summary>English</summary>

Priority mirrors queue naming (value or block, lazily evaluated) and lands in `job_data["priority"]`, whose meaning is adapter-specific; like queue names it is fixed at enqueue time.

</details>

## 四、验证

```ruby
# queue_name_probe.rb —— bin/rails runner
class ReportsJob < ActiveJob::Base
  queue_as :reports
end

puts ReportsJob.new.queue_name               # "reports"（未设前缀）

ActiveJob::Base.queue_name_prefix = "prod"
class PrefixedJob < ActiveJob::Base
  queue_as :reports
end
puts PrefixedJob.new.queue_name              # "prod_reports"

class DynamicJob < ActiveJob::Base
  attr_accessor :tenant
  queue_as { "reports_#{tenant}" }
end
j = DynamicJob.new
j.tenant = "acme"
puts j.queue_name                            # "reports_acme"
j.tenant = "other"
puts j.queue_name                            # 仍是 "reports_acme"（已缓存）
```

最后两行是 Proc 缓存的直接证据：**同一个实例只求值一次**。

<details markdown="1">
<summary>English</summary>

The probe shows the plain name, prefix concatenation, dynamic naming, and that a memoised Proc result does not change when instance state changes.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 队列名带多余下划线 | 前缀为空字符串而非 nil | 用 `nil`，或依赖 `.presence` |
| 改了前缀旧任务还在旧队列 | 队列名已序列化 | 迁移期同时消费新旧队列 |
| 动态队列名不更新 | Proc 结果被缓存 | 一个任务一个实例，别复用 |
| 优先级不生效 | 适配器不支持 | 查适配器文档 |
| 开发/生产队列混淆 | 用 `Rails.env` 做前缀且共用 broker | 换独立 broker 或去掉前缀 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Extra underscore in the name | Empty-string prefix | Use nil, or rely on `.presence` |
| Old jobs on the old queue | Names are serialised | Consume both during migration |
| Dynamic names never change | Proc result memoised | One instance per job |
| Priority ignored | Adapter doesn't support it | Check the adapter docs |
| Dev/prod queue confusion | Env prefix on a shared broker | Separate brokers, or drop the prefix |

</details>

## 参考

- `activejob` 8.1.3：`lib/active_job/queue_name.rb`（`queue_as`、`queue_name_from_part`、`queue_name`、`queue_name_prefix`、`queue_name_delimiter`）、`lib/active_job/queue_priority.rb`（`queue_with_priority`、`priority`）。
- [perform_later](/posts/activejob-perform-later/) · [Queue adapter](/posts/activejob-queue-adapters/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activejob/lib/active_job/queue_name.rb` | L39-L51 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/queue_name.rb#L39-L51) |
| `activejob/lib/active_job/queue_name.rb` | L54-L57 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/queue_name.rb#L54-L57) |
| `activejob/lib/active_job/queue_name.rb` | L61-L67 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/queue_name.rb#L61-L67) |
| `activejob/lib/active_job/queue_priority.rb` | L39 | [查看](https://github.com/rails/rails/blob/v8.1.3/activejob/lib/active_job/queue_priority.rb#L39) |

<!-- source-index:end -->
