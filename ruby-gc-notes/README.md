# CRuby GC 源码研究

以 **CRuby v3.3.8** 的 `gc.c`（14470 行）为基准，把 Ruby 的 GC 从头读一遍：对象怎么占内存、GC 什么时候
被触发、标记与写屏障怎么配合、清扫怎么回收、压缩为什么可选。所有结论都配本机实测数字。

- 对照版本：**CRuby v3.3.8**（`ruby -v` → `3.3.8 (2025-04-09 revision b200bad6cd)`）
- 文中 `gc.c:2945` 这类行号**均以该 tag 为准**；3.4/4.x 起实现搬到 `gc/default/default.c`（根 `gc.c` 变接口层），行号会漂移，对照见第 10 篇
- 源码：<https://github.com/ruby/ruby/blob/v3_3_8/gc.c>

博客导读：

- [CRuby GC 全景：从 RVALUE 到 major GC](/posts/cruby-gc-internals/)

## 目录

| 文档 | 内容 |
| --- | --- |
| [01-overview.md](./01-overview.md) | GC 的五个设计维度、CRuby 的选择（追踪式 + 分代 + 增量 + 可压缩）、**从 `GC.start` 到 `gc_start` 的完整调用链**、mark/sweep 耗时占比实测、三本账、3.3/3.4 差异 |
| [02-objects-and-pages.md](./02-objects-and-pages.md) | `RVALUE` 40 字节、5 个 size pool（40/80/160/320/640）、64 KB 页与 7 组 bitmap、freelist、**`VALUE → slot` 的位运算解引用**、大对象载荷与 615 B 嵌入阈值 |
| [03-allocation-trigger.md](./03-allocation-trigger.md) | 分配路径、**四条触发线各自的调用链**（到 `gc_start(reason)`）、`gc_profile_record_flag` 原因位、`heap_extend_pages` 扩堆公式、三个比例参数实测 |
| [04-mark-writebarrier.md](./04-mark-writebarrier.md) | 三色标记的 bitmap 实现、增量标记四函数、`RB_OBJ_WRITE` 的三层与四道门、分代/增量两条屏障、remembered set 的粒度、`WB miss (O->Y)` 检测、C 扩展契约 |
| [05-sweep-and-generations.md](./05-sweep-and-generations.md) | **`gc_sweep` 调用链与清扫预算**、freelist/tomb/eden 三态、`munmap` 归还、minor 与 major 的差别、年龄与晋升、minor 为什么便宜 9 倍、tomb 页实测 |
| [06-compact-observability.md](./06-compact-observability.md) | `GC.compact` 与 `T_MOVED`/`rb_gc_location` **read barrier**、**`GC.stat` 全 31 键与三条恒等式**、调优公式、症状对参数、四个常见调参错误 |
| [07-experiments.md](./07-experiments.md) | **实验手册**：14 个可跑的实验（分档边界、oldmalloc 触发、INIT_SLOTS 对 GC 次数、惰性清扫、碎片与压缩、Profiler、分配热点），每个都有对照组与实测输出 |
| [08-c-extensions.md](./08-c-extensions.md) | TypedData 的四个回调（dmark/dfree/dsize/dcompact）与四个 flag、`rb_gc_mark_movable`/`rb_gc_location`、非 RVALUE 引用、漏 mark/漏屏障的实测后果、可照抄的骨架 |
| [09-finalizers-weak.md](./09-finalizers-weak.md) | `T_ZOMBIE` → postponed job → finalizer 的时序、复活与 fork bomb、为什么不能拿 finalizer 释放资源、WeakMap/WeakKeyMap/WeakRef 的删除时机 |
| [10-version-changes.md](./10-version-changes.md) | 3.3 → 4.x：Modular GC API（`RUBY_GC_LIBRARY`）、`gc/default/default.c`、`GC.config`、`gc/wbcheck`、行号漂移的函数名对照 |
| [11-ractor.md](./11-ractor.md) | 单 objspace + per-ractor `newobj_cache`、GC 是全局停顿、shareable 边界、多 Ractor 下分配计数器的丢更新实测 |
| [lab/gc_lab.rb](./lab/gc_lab.rb) | 上面实验的可执行版：`ruby gc_lab.rb size|trigger|aging|sweep|fragment|profiler|hotspot|stat` |
| [lab/wb_demo.rb](./lab/wb_demo.rb) | 写屏障三种结局：`ok`（verify 干净）/ `verify`（`WB miss (O->Y)`）/ `stale`（静默读到别人的对象） |

## 一页速查

| 问题 | 答案 | 位置 |
| --- | --- | --- |
| 一个对象占多少 | 40 B 起，按 40/80/160/320/640 分池 | 02 |
| 页多大 | 64 KB，每页最多 1638 个 40 B slot | 02 |
| GC 什么时候跑 | slot 不足 / malloc / **oldmalloc** / 未保护对象 / 显式 | 03 |
| 为什么 major 会突袭 | oldmalloc 账或未保护对象超限，让**下一次** GC 升级为 major（判定记在 minor 收尾） | 03 |
| 标记怎么表示 | 每页 2 组 bitmap（灰 `marking_bits`、黑 `mark_bits`） | 04 |
| 分代靠什么正确 | 写屏障 + remembered set，否则老对象指向新对象会漏标 | 04 |
| 为什么清扫不降 RSS | 惰性清扫 + 页碎片，`GC.compact` 才能解开 | 05 |
| 怎么调 | 先减分配，再动 `HEAP_FREE_SLOTS_GOAL_RATIO` / `OLDMALLOC_LIMIT` | 06 |

## 实测基线（本机）

| 指标 | 数值 | 命令 |
| --- | --- | --- |
| 10 万个短命 `Object.new` | minor +12，major +0 | `GC.stat` |
| 50 MB 存活字符串 | minor +2，**major +2**（oldmalloc 触发） | `GC.stat` |
| 218k 存活对象上 20 次 minor | 14 ms（0.70 ms/次） | `GC.start(full_mark: false)` |
| 同一堆 20 次 major | 124 ms（6.20 ms/次） | `GC.start(full_mark: true)` |
| 小堆上 100 次 major | 63 ms | `GC.stat(:time)` 相减 |
| 一次 `GC.compact` | 移动 2257 个对象 | `GC.stat` |
