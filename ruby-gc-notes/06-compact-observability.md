# 06 · 压缩、可观测性与调优

> 对照 CRuby **v3.3.8**：`gc.c:11119`（`gc_compact`）、`gc.c:1044` 起（`pinned_bits`）、
> `353–399`（默认参数）、`12042–12046`（按池子的 INIT_SLOTS 环境变量）。

前三篇讲机制，这一篇讲"怎么用"：碎片怎么收拾、指标怎么读、参数怎么调、哪里最容易调错。

## 1. 压缩：把碎片挪走

CRuby 默认**不移动对象**（这点和 JVM 的 copying/compacting 收集器相反）。所以碎片会一直累积：
`heap_free_slots` 不少，但没有一页是空的，RSS 就下不来。`GC.compact` 就是补丁：

```ruby
GC.compact                      # 立刻压缩一次
GC.auto_compact = true          # 让 major GC 顺手压缩
GC.verify_compaction_references(expand_heap: true, toward: :empty)  # 测试用
```

机制上有三个新东西（都在 `struct heap_page` 与 gc.c 里）：

| 机制 | 作用 |
| --- | --- |
| `pinned_bits` | 标记不能移动的 slot（被 C 代码持有、或对象正在使用中） |
| `T_MOVED` | 移动后原位置留的"转发指针"，读到它就跟着跳过去 |
| read barrier | 读取 forwarded 对象时的额外检查，代价记在 `read_barrier_faults` |

**代价可以量。** 本机一个小堆上压一次：

```text
$ ruby -e 'p GC.stat.slice(:compact_count, :total_moved_objects, :read_barrier_faults)'
{:compact_count=>1, :total_moved_objects=>2257, :read_barrier_faults=>0}

$ ruby -e 't=GC.stat(:time); 100.times { GC.start }; p GC.stat(:time)-t'
63          # 100 次手动 major ≈ 63 ms
```

压缩的成本和"搬了多少对象"成正比（`total_moved_objects`），所以它适合
**启动完成后不再频繁分配的长驻进程**（如 Puma worker preload 之后），不适合高分配率的循环。

## 2. `GC.stat`：先看这 12 个键

3.3.8 的 `GC.stat` 有 31 个键，日常只需要这几组：

| 类别 | 键 | 读法 |
| --- | --- | --- |
| 次数 | `count` / `minor_gc_count` / `major_gc_count` | major 占比高 = 老年代压力大 |
| 存活 | `heap_live_slots` / `old_objects` | 两者之比 ≈ 晋升比例 |
| 容量 | `heap_eden_pages` / `heap_tomb_pages` / `heap_available_slots` | eden 只增不减 + tomb=0 → 碎片 |
| 空闲 | `heap_free_slots` | 低 = 快 GC 了 |
| malloc 账 | `malloc_increase_bytes` / `oldmalloc_increase_bytes`（含 `_limit`） | 逼近 limit = 下一次 major |
| 暂停 | `time` / `marking_time` / `sweeping_time`（ms） | marking 占大头 → 堆太大或 WB 失效 |
| 工作量 | `total_allocated_objects` / `total_freed_objects` | 画分配率曲线用 |
| 压缩 | `compact_count` / `total_moved_objects` / `read_barrier_faults` | 压缩是否有收益 |
| WB | `remembered_wb_unprotected_objects`（含 `_limit`） | 逼近 limit = C 扩展没有 WB 保护 |

`GC.stat_heap` 按 size pool 给同样的容量信息；`GC.latest_gc_info` 给"上一轮为什么跑"：

```text
$ ruby -e 'GC.start; p GC.latest_gc_info'
{:major_by=>:force, :need_major_by=>nil, :gc_by=>:method, :have_finalizer=>false,
 :immediate_sweep=>true, :state=>:none, :weak_references_count=>0, :retained_weak_references_count=>0}
```

线上排查第一步应该是 `latest_gc_info[:major_by]`——它直接告诉你这次 major 是 `:oldmalloc`、
`:malloc`、`:newobj`、`:force` 还是 `:nofree`。

## 3. 调优：症状对参数

| 症状 | 先看 | 可动的旋钮（环境变量，`RUBY_GC_` 前缀） |
| --- | --- | --- |
| 启动慢、早期 GC 太多 | `heap_allocated_pages` 与 `GC.count` | `HEAP_<i>_INIT_SLOTS`（按池子！） |
| GC 太频繁（minor 次数高） | `heap_free_slots` 曲线 | `HEAP_FREE_SLOTS_GOAL_RATIO`（0.4 → 0.5） |
| 单次 major 太长 | `marking_time`、`heap_live_slots` | 减少长驻对象；`HEAP_OLDOBJECT_LIMIT_FACTOR` |
| RSS 只涨不降 | `heap_eden_pages`、`heap_tomb_pages` | `GC.compact`；`HEAP_FREE_SLOTS_MAX_RATIO` |
| major 被 oldmalloc 顶爆 | `oldmalloc_increase_bytes` vs `_limit` | `OLDMALLOC_LIMIT`（默认 128 MB 上限） |
| major 来自未保护对象 | `remembered_wb_unprotected_objects` | 给 C 扩展加 `RUBY_TYPED_WB_PROTECTED` |
| 分配率极高、暂停敏感 | `total_allocated_objects`/秒 | 先减分配（对象复用、`freeze`），再谈调参 |

最后一行是最重要的：**GC 参数只能改变"分摊方式"，改不了"分配量"**。减少对象分配几乎总是比
调参更有效——这也是 `String#freeze`、`# frozen_string_literal: true`、对象池在生产里常见的
原因。

## 4. 四个常见的调参错误

1. **设 `RUBY_GC_HEAP_INIT_SLOTS` 却没效果**：3.x 读的是按池子的
   `RUBY_GC_HEAP_<i>_INIT_SLOTS`（`gc.c:12042–12046`）；不带索引的变量只是编译期默认值。
2. **以为 `GC.stat[:time]` 是墙钟**：它是累计的 GC 时间（ms），多次读要相减；而且不含
   finalizer 的延迟执行。
3. **以为 `GC.stat[:count]` 包含所有 GC**：`count = minor_gc_count + major_gc_count`，
   但 `GC.start(full_mark: false)` 之类的显式调用会让 minor 计数快速上涨，看起来像"GC 变频繁"。
4. **在 3.3 上用 `GC.config`**：`GC.config`（如 `rgengc_allow_full_mark: false`）是 **3.4** 才有的；
   3.3 下写了会直接 `NoMethodError`。

## 5. 自测

1. `heap_free_slots` 不低、`heap_eden_pages` 也不降，最先该怀疑什么？怎么验证？
   <details><summary>答案</summary>

   碎片。验证方法：`GC.compact` 之后再看 `heap_eden_pages`/`heap_tomb_pages` 与 RSS；
   若 RSS 明显下降、eden 减少，说明之前是"空闲 slot 分散在活着的页里"，而不是泄漏。
   也可以用 `GC.verify_compaction_references(toward: :empty)` 在测试环境确认没有 pinned 阻塞。

   </details>

2. 为什么用 jemalloc 替换系统 malloc，通常不会改变 `GC.stat` 里的 slot 账？
   <details><summary>答案</summary>

   slot 账统计的是 40 B 起步的 RVALUE 页（64 KB 页、bitmap 管理），这套内存由 GC 自己用
   `mmap`/页管理，不经过 malloc；jemalloc 只影响"malloc 账"里那部分载荷（大字符串、数组缓冲）。

   </details>
