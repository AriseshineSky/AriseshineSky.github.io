---
title: "ActiveSupport::Cache：fetch 的判题顺序，和 race_condition_ttl 到底做了什么"
date: 2026-12-14 10:45:00 -0600
categories: [rails, internals]
tags: [rails, activesupport, cache, fetch, race-condition, redis, concurrency]
description: >-
  fetch 不是"读不到就写"：它先算 key、读 entry、判过期、判版本、处理反序列化失败，最后才调 block。
  race_condition_ttl 也不是加锁，而是把过期条目续命一小段时间，让一个进程重算、其余进程继续读旧的。
---

> 素材：`activesupport` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 相关：[CurrentAttributes](/posts/activesupport-current-attributes/)（同一层的上下文）、[Notifications](/posts/activesupport-notifications/)（`cache_read.active_support` 事件）。

缓存的问题通常不是"没命中"，而是**在冷缓存的那一刻发生了什么**。`fetch` 的判题顺序决定了缓存穿透的形态，
`race_condition_ttl` 决定了并发第一次未命中时有几个进程去算。这两段代码都不长，但细节多。

## TL;DR

- `fetch` 的顺序是：合并选项 → 归一化 key →（无 `force` 时）`read_entry` → `handle_expired_entry` → 版本不匹配则丢弃 → 反序列化失败则丢弃 → 命中返回，未命中调 block 并写回。
- **过期条目先交给 `handle_expired_entry`**：`race_condition_ttl > 0` 且未超出窗口时，把旧条目**续命**（`expires_in: race_ttl * 2`）再当作未命中。
- 于是"一个进程重算、其余进程继续读旧值"——`race_condition_ttl` 是**降低惊群**的手段，不是一致性保证。
- 版本不匹配（`entry.mismatched?`）与反序列化失败都按**未命中**处理，所以升级 `cache_version` 等价于"整体失效"。
- `write` 的 `unless_exist: true` 是另一个原子原语：只有不存在时才写，用于互斥标记（例如 `cache.add` 语义）。
- 所有读写都被 instrument 成 `cache_read.active_support` / `cache_write.active_support`，payload 里有 `hit`。

<details markdown="1">
<summary>English</summary>

`fetch` is not "read, else write": it merges options, normalises the key, reads an entry (unless `force`), hands expired entries to `handle_expired_entry`, discards version-mismatched or undeserialisable entries, and only then calls the block. With `race_condition_ttl > 0` a stale entry is **extended** (`expires_in: race_ttl * 2`) and treated as a miss, so one process recomputes while others keep reading the old value — an anti-thundering-herd tool, not a consistency guarantee. `write(unless_exist: true)` is the companion atomic primitive, and every operation is instrumented with a `hit` flag.

</details>

## 一、fetch 的判题顺序

```ruby
# activesupport/lib/active_support/cache.rb:452-487
def fetch(name, options = nil, &block)
  if block_given?
    options = merged_options(options)
    key = normalize_key(name, options)

    entry = nil
    unless options[:force]
      instrument(:read, key, options) do |payload|
        cached_entry = read_entry(key, **options, event: payload)
        entry = handle_expired_entry(cached_entry, key, options)
        if entry
          if entry.mismatched?(normalize_version(name, options))
            entry = nil
          else
            begin
              entry.value
            rescue DeserializationError
              entry = nil
            end
          end
        end
        payload[:super_operation] = :fetch if payload
        payload[:hit] = !!entry if payload
      end
    end

    if entry
      get_entry_value(entry, name, options)
    else
      save_block_result_to_cache(name, key, options, &block)
    end
```

源码：`activesupport/lib/active_support/cache.rb:452-487`。

把这段拆成判题表，比读代码快：

| 顺序 | 检查 | 不通过时 |
| --- | --- | --- |
| 1 | `options[:force]` | 跳过读，直接进 block |
| 2 | `read_entry` 返回 nil | 未命中 |
| 3 | `entry.expired?` | 交给 `handle_expired_entry` |
| 4 | `entry.mismatched?(version)` | 当未命中 |
| 5 | `entry.value` 反序列化 | `DeserializationError` → 当未命中 |
| 6 | 有值 | `get_entry_value`（含 `compress` 解压等收尾） |
| 7 | 无值 | `save_block_result_to_cache`（`:1116`） |

两个易忽略点：**`force: true` 要求必须给 block**，否则抛 `ArgumentError`；**`payload[:hit]` 是在这些检查之后才写的**，
所以"read 事件 hit=false"可能意味着"读到了但版本不匹配"，不一定是"没读到"。

<details markdown="1">
<summary>English</summary>

The judgement order is a table: `force` skips the read; a nil entry is a miss; an expired entry goes to `handle_expired_entry`; a version mismatch or a `DeserializationError` is treated as a miss; otherwise `get_entry_value`, else `save_block_result_to_cache`. Two subtleties: `force: true` without a block raises, and `payload[:hit]` is only written after these checks — so `hit: false` can mean "read but rejected", not necessarily "absent".

</details>

## 二、race_condition_ttl：续命而不是加锁

```ruby
# :1095-1106
def handle_expired_entry(entry, key, options)
  if entry && entry.expired?
    race_ttl = options[:race_condition_ttl].to_i
    if (race_ttl > 0) && (Time.now.to_f - entry.expires_at <= race_ttl)
      entry.expires_at = Time.now.to_f + race_ttl
      write_entry(key, entry, **options, expires_in: race_ttl * 2)
    else
      delete_entry(key, **options)
    end
    entry = nil
  end
  entry
end
```

源码：`activesupport/lib/active_support/cache.rb:1095-1106`。

读这段要注意三件事：

1. **判定窗口是"过期后 `race_ttl` 秒内"**，超出就直接删；
2. **续命时长是 `race_ttl * 2`**（不是 `race_ttl`）——给重算留出比窗口更长的余量；
3. **续命之后仍然 `entry = nil`**：当前进程照常去算，其它进程在这段时间里读到的是**旧值**。

所以 `race_condition_ttl` 的正确期待是：**冷启动时只有一个进程在算，其余进程读到略旧的数据**。
它不保证"大家拿到同一个新值"——那是版本号或分布式锁的职责。

<details markdown="1">
<summary>English</summary>

Three details in `handle_expired_entry`: the window is "within `race_ttl` seconds after expiry", the extension is `race_ttl * 2` (longer than the window), and `entry` is still set to nil — the current process recomputes while others read the **old** value for that period. So the correct expectation is "one process recomputes, the rest serve slightly stale data"; it is not a guarantee that everyone sees the same new value.

</details>

## 三、配套原语：unless_exist 与 fetch_multi

```ruby
# :669-672
# * +:unless_exist+ - Prevents overwriting an existing cache entry.
def write(name, value, options = nil)
```

源码：`activesupport/lib/active_support/cache.rb:669-672`。

`unless_exist: true` 让底层 `write` 变成"只有不存在才写"，这是分布式互斥标记的最小实现：

```ruby
# 只在没人写过时拿到"我负责重算"的资格
if Rails.cache.write("recalc:leader", true, unless_exist: true, expires_in: 30.seconds)
  begin
    # 重算并写结果
  ensure
    Rails.cache.delete("recalc:leader")
  end
end
```

它依赖 store 的原子性：MemoryStore 靠锁，Redis 靠 `SET NX`，FileStore 靠文件排他创建。**换 store 就是换语义**，
这也是"本地没问题、线上偶发"的经典来源。

`fetch_multi`（`:603`）则是另一条路：用 `read_multi` 一次性取，再对未命中的 key 逐个调 block——所以它的 block 可能被调用 0 次到 N 次。

<details markdown="1">
<summary>English</summary>

`unless_exist: true` turns `write` into "only if absent", the minimal distributed mutex — but its atomicity comes from the store (MemoryStore locks, Redis `SET NX`, FileStore exclusive create), so changing stores changes semantics. `fetch_multi` reads in one `read_multi` and calls the block per miss, which can be 0 to N times.

</details>

## 四、验证：命中、过期与版本

```ruby
# cache_probe.rb —— bin/rails runner cache_probe.rb
cache = ActiveSupport::Cache::MemoryStore.new

events = []
sub = ActiveSupport::Notifications.subscribe(/cache_/) { |name, *_, p| events << [name, p[:hit]] }

cache.fetch("k") { "v1" }                 # miss + write
cache.fetch("k") { "v2" }                 # hit，block 不执行
cache.delete("k")
cache.fetch("k") { "v3" }                 # miss again

puts events.map(&:inspect)
ActiveSupport::Notifications.unsubscribe(sub)

# 版本不匹配 => 当未命中
cache.write("k2", "x", version: 1)
puts cache.fetch("k2", version: 2) { "y" }   # => "y"
```

第一段看事件里的 `hit`，第二段证明"版本不匹配 = 未命中"——这是升级 `cache_version` 时整体失效的机制。

<details markdown="1">
<summary>English</summary>

The script logs `cache_*` events with their `hit` flag and then shows that a version mismatch behaves as a miss, which is the mechanism behind "bump `cache_version` to invalidate everything".

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 冷启动时数据库被打满 | 大量进程同时未命中 | 加 `race_condition_ttl`，并让重算路径本身可合并 |
| 升级后缓存整体失效 | `cache_version` 变了（`mismatched?` 当未命中） | 预期行为；分批发布可减少抖动 |
| `fetch` 报 `ArgumentError` | 用了 `force: true` 但没给 block | 加 block，或改用 `read` |
| 分布式锁时好时坏 | store 的 `unless_exist` 不原子 | 换支持 `SET NX` 的 store，或上专用锁服务 |
| 想知道命中率 | — | 订阅 `cache_read.active_support`，按 `hit` 统计 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Cold start hammers the DB | Many processes miss at once | Add `race_condition_ttl` and make the recompute path mergeable |
| Everything invalidates after a deploy | `cache_version` changed | Expected; stagger the rollout |
| `fetch` raises `ArgumentError` | `force: true` without a block | Provide a block, or use `read` |
| The "lock" is flaky | The store's `unless_exist` isn't atomic | Use a store with `SET NX`, or a real lock service |
| Need a hit rate | — | Subscribe to `cache_read.active_support` and count `hit` |

</details>

## 参考

- `activesupport` 8.1.3：`lib/active_support/cache.rb`（`fetch`、`handle_expired_entry`、`write`、`fetch_multi`、`save_block_result_to_cache`）。
- [ActiveSupport::Notifications](/posts/activesupport-notifications/)：`cache_read.active_support` 事件与 payload。
- [ActiveSupport 源码研究](/learning/rails-activesupport/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activesupport/lib/active_support/cache.rb` | L452-L487 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/cache.rb#L452-L487) |
| `activesupport/lib/active_support/cache.rb` | L669-L672 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/cache.rb#L669-L672) |
| `activesupport/lib/active_support/cache.rb` | L1095-L1106 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/cache.rb#L1095-L1106) |

<!-- source-index:end -->
