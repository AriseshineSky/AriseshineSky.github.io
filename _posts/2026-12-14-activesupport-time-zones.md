---
title: "时间与时区：Time.zone 是执行上下文，travel_to 是打桩"
date: 2026-12-14 12:50:00 -0600
categories: [rails, internals]
tags: [rails, activesupport, timezone, time-zone, travel-to, testing, isolated-execution-state]
description: >-
  Time.zone 不是全局设置，而是 IsolatedExecutionState 上的一层：读的时候回落到 zone_default，写的时候只影响当前执行上下文。
  travel_to 也不改系统时钟，它给 Time.now / Time.new / Date.today / DateTime.now 打上桩，并在块结束时恢复。
---

> 素材：`activesupport` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 相关：[CurrentAttributes](/posts/activesupport-current-attributes/)（同一个 `IsolatedExecutionState`）、[Active Job](/posts/activejob-perform-later/)（locale/timezone 随 job 传递）。

Rails 里"时间不对"有两类完全不同的原因：**时区上下文错了**（读 `Time.zone`）和**被打了桩**（测试里 `travel_to` 没恢复）。
这两个机制都只有十几行代码，但误解它们的代价通常是"线上差了 6 小时"或"测试之间互相污染"。

## TL;DR

- `Time.zone` 的实现是 `IsolatedExecutionState[:time_zone] || zone_default`——**当前执行上下文优先，否则用全局默认**。
- `Time.zone = x` 只写当前上下文（`IsolatedExecutionState[:time_zone] = find_zone!(x)`），不影响别的线程。
- `Time.use_zone(x) { }` 在块内切换、块结束恢复，是"临时换时区"的正确写法。
- `Time.current` 尊重 `Time.zone`；`Time.now` **永远**是系统时区——这是最常见的混用错误。
- `travel_to` 打四类桩：`Time.now`、`Time.new`、`Date.today`、`DateTime.now`，并在块结束（或 `travel_back`）时恢复。
- `travel_to` 嵌套**块形式**会直接抛错——源码里明确建议改用 `travel`。

<details markdown="1">
<summary>English</summary>

`Time.zone` reads `IsolatedExecutionState[:time_zone] || zone_default`, so the current execution context wins and the global default is only a fallback; assigning affects the current context only, which is why `use_zone` is the right way to switch temporarily. `Time.current` honours `Time.zone` while `Time.now` is always system time — the classic mix-up. `travel_to` stubs `Time.now`, `Time.new`, `Date.today` and `DateTime.now`, restores them afterwards, and raises when nested as a block.

</details>

## 一、Time.zone 的两层结构

```ruby
# activesupport/lib/active_support/core_ext/time/zones.rb:14-16
def zone
  ::ActiveSupport::IsolatedExecutionState[:time_zone] || zone_default
end
```

源码：`activesupport/lib/active_support/core_ext/time/zones.rb:14-16`。

```ruby
# :41-43 / :61
def zone=(time_zone)
  ::ActiveSupport::IsolatedExecutionState[:time_zone] = find_zone!(time_zone)
```

源码：`activesupport/lib/active_support/core_ext/time/zones.rb:41-43`。

两层：**执行上下文里的值**（优先级高）与 **`zone_default`**（进程级默认，通常来自 `config.time_zone`）。

后果：

- 在 `Time.use_zone("Asia/Shanghai") { }` 里读 `Time.zone` 得到的是上海，块结束自动回到默认；
- 在 **新线程** 里 `Time.zone` 会回落到 `zone_default`——`IsolatedExecutionState` 不跨线程（和 `CurrentAttributes` 同一个限制）；
- `Time.zone = nil` 会把上下文置空并回落默认（`find_zone!(nil)` 返回 nil），这是"恢复默认"的写法。

`Time.current`（不是 `Time.now`）会用它：

```ruby
Time.zone = "Asia/Shanghai"
Time.current        # 上海时间
Time.now            # 系统时间（服务器所在时区）
```

**`Time.now` 永远不看 `Time.zone`**——这是 Rails 时间问题的第一大类来源。

<details markdown="1">
<summary>English</summary>

Two layers: the execution-context value wins, `zone_default` (usually from `config.time_zone`) is the fallback. New threads fall back to the default because `IsolatedExecutionState` is per execution context, and `Time.zone = nil` restores the default. `Time.current` honours it; `Time.now` never does — the first big source of time bugs.

</details>

## 二、use_zone：临时切换的模板

```ruby
# :61-...
def use_zone(time_zone)
```

它的语义就是"存旧值 → 设新值 → `ensure` 恢复"，和 [CurrentAttributes](/posts/activesupport-current-attributes/) 的 `set/reset` 同一套思路。
所以：

- 不要在控制器里全局 `Time.zone = ...`（会污染同一上下文里后续代码）；
- 需要"这个接口用某个时区"时，`use_zone` 包住整个处理最安全；
- 后台任务要在入队时捕获时区（Active Job 的 `timezone` 字段就是干这个的）。

<details markdown="1">
<summary>English</summary>

`use_zone` is "save, set, restore in `ensure`", the same shape as `CurrentAttributes#set/reset`. Prefer it over assigning globally in a controller, and remember Active Job captures the timezone at enqueue time.

</details>

## 三、travel_to：四类桩

```ruby
# activesupport/lib/active_support/testing/time_helpers.rb:133-...
def travel_to(date_or_time, with_usec: false)
  if block_given? && in_block
    ... raise travel_to_nested_block_call
  end
  ...
  now = now.change(usec: 0) unless with_usec
  now = now.getlocal
  ...
  stubs.stub_object(Time, :now) { at(now) }
  stubs.stub_object(Time, :new) do |*args, **options|
    ...
  end
  stubs.stub_object(Date, :today) { jd(now.to_date.jd) }
  stubs.stub_object(DateTime, :now) { jd(now.to_date.jd, now.hour, now.min, now.sec, ...) }
```

源码：`activesupport/lib/active_support/testing/time_helpers.rb:133`。

五个细节：

1. **不改系统时钟**，只替换这四个类方法——所以"进程里其他地方"看到的时间也被改（同一个测试进程）；
2. **`Date.today` 与 `DateTime.now` 也打桩**，否则日期与时区会不一致；
3. **`getlocal`**：桩值必须转成系统本地时区，因为 `Time.at(now)` 与 `now.to_date` 会沿用 `now` 的时区；
4. **嵌套块形式直接抛错**：源码给了一段长消息，建议用 `travel 2.days { }` 这种相对写法；
5. `freeze_time`（`:261`）就是 `travel_to Time.now`，`travel_back` 清掉所有桩（`simple_stubs.unstub_all!`）。

`travel`（`:97`）只是 `travel_to Time.now + duration`。

<details markdown="1">
<summary>English</summary>

`travel_to` does not touch the system clock; it stubs four class methods, so everything in the process sees the change. `Date.today` and `DateTime.now` are stubbed too, the stub is converted to system-local time (`getlocal`) so `Time.at`/`to_date` agree, and nested block usage raises with a message recommending `travel`. `freeze_time` is `travel_to Time.now`, `travel_back` unstubs everything.

</details>

## 四、验证

```ruby
# time_probe.rb —— bin/rails runner
puts Time.zone.name                       # 默认时区
Time.use_zone("Asia/Shanghai") do
  puts Time.zone.name                     # Asia/Shanghai
  puts Time.current.utc_offset            # 28800
end
puts Time.zone.name                       # 恢复默认

# travel_to 的效果
include ActiveSupport::Testing::TimeHelpers
travel_to Time.utc(2026, 1, 1, 12) do
  puts Time.now.utc                       # 2026-01-01 12:00
  puts Date.today                         # 2026-01-01
end
puts Time.now.year                        # 真实年份（块结束已恢复）
```

三行结论：**use_zone 恢复、travel_to 同时改 Time 与 Date、块结束自动还原**。

<details markdown="1">
<summary>English</summary>

The probe shows `use_zone` restoring on block exit and `travel_to` moving both `Time` and `Date` while restoring afterwards.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 线上时间差几小时 | 用了 `Time.now` 而不是 `Time.current` | 全文替换 `Time.now` → `Time.current` |
| 后台任务时间不对 | 入队与执行时区不同 | 依赖 job 捕获的 `timezone`，或在 `perform` 里 `use_zone` |
| 新线程里时区变回默认 | `IsolatedExecutionState` 不跨线程 | 线程内重新 `use_zone` 或显式传时区 |
| 测试之间时间互相影响 | `travel_to` 没在块里用 | 用块形式，或 `ensure travel_back` |
| 日期比时间早一天 | `Date.today` 与 `Time.current` 混用 | 统一用 `Date.current` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Hours off in production | `Time.now` instead of `Time.current` | Replace all of them |
| Job time is wrong | Enqueue and run timezones differ | Use the captured timezone, or `use_zone` in `perform` |
| Threads revert to the default | Context isn't shared | Re-enter `use_zone` or pass the zone explicitly |
| Tests leak time | `travel_to` without a block | Use the block form, or `travel_back` in `ensure` |
| Dates off by a day | Mixing `Date.today` with `Time.current` | Use `Date.current` |

</details>

## 参考

- `activesupport` 8.1.3：`lib/active_support/core_ext/time/zones.rb`（`zone`、`zone=`、`use_zone`）、`lib/active_support/testing/time_helpers.rb`（`travel_to`、`travel`、`freeze_time`、`simple_stubs`）。
- [CurrentAttributes](/posts/activesupport-current-attributes/)（同一个执行上下文）· [Active Job](/posts/activejob-perform-later/)
- [Rails 源码地图](/learning/rails-source-map/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activesupport/lib/active_support/core_ext/time/zones.rb` | L14-L16 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/core_ext/time/zones.rb#L14-L16) |
| `activesupport/lib/active_support/core_ext/time/zones.rb` | L41-L43 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/core_ext/time/zones.rb#L41-L43) |
| `activesupport/lib/active_support/testing/time_helpers.rb` | L133 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/testing/time_helpers.rb#L133) |

<!-- source-index:end -->
