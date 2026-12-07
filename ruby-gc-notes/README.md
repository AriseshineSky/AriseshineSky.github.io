# CRuby GC 源码研究

以 **CRuby v3.3.8** 的 `gc.c`（14470 行）为基准，把 Ruby 的 GC 从头读一遍：对象怎么占内存、GC 什么时候
被触发、标记与写屏障怎么配合、清扫怎么回收、压缩为什么可选。所有结论都配本机实测数字。

- 对照版本：**CRuby v3.3.8**（`ruby -v` → `3.3.8 (2025-04-09 revision b200bad6cd)`）
- 文中 `gc.c:2945` 这类行号**均以该 tag 为准**，3.4 起 GC 拆成 `gc/default.c`，行号会漂移
- 源码：<https://github.com/ruby/ruby/blob/v3_3_8/gc.c>

博客导读：

- [CRuby GC 全景：从 RVALUE 到 major GC](/posts/cruby-gc-internals/)

## 目录

| 文档 | 内容 |
| --- | --- |
| [01-overview.md](./01-overview.md) | GC 的五个设计维度、CRuby 的选择（追踪式 + 分代 + 增量 + 可压缩）、一次 GC 的四段骨架、三本账、3.3/3.4 差异 |
| [02-objects-and-pages.md](./02-objects-and-pages.md) | `RVALUE` 40 字节、5 个 size pool（40/80/160/320/640）、64 KB 页与 7 组 bitmap、freelist、`rb_objspace_t` |
| [03-allocation-trigger.md](./03-allocation-trigger.md) | 分配路径、**四条触发线**、扩堆的目标空闲率、三本账阈值、按池子的 `INIT_SLOTS` |
| [04-mark-writebarrier.md](./04-mark-writebarrier.md) | 三色标记的 bitmap 实现、增量标记四函数、`RB_OBJ_WRITE` 的三层与四道门、分代/增量两条屏障、remembered set 的粒度、`WB miss (O->Y)` 检测、C 扩展契约 |
| [05-sweep-and-generations.md](./05-sweep-and-generations.md) | 惰性清扫、freelist/tomb/eden 三态、minor 与 major 的差别、年龄与晋升、minor 为什么便宜 9 倍 |
| [06-compact-observability.md](./06-compact-observability.md) | `GC.compact` 与 pinned/`T_MOVED`/read barrier、`GC.stat` 怎么读、症状对参数的调优表、四个常见调参错误 |
| [07-experiments.md](./07-experiments.md) | **实验手册**：14 个可跑的实验（分档边界、oldmalloc 触发、INIT_SLOTS 对 GC 次数、惰性清扫、碎片与压缩、Profiler、分配热点），每个都有对照组与实测输出 |
| [lab/gc_lab.rb](./lab/gc_lab.rb) | 上面实验的可执行版：`ruby gc_lab.rb size|trigger|aging|sweep|fragment|profiler|hotspot|stat` |

## 一页速查

| 问题 | 答案 | 位置 |
| --- | --- | --- |
| 一个对象占多少 | 40 B 起，按 40/80/160/320/640 分池 | 02 |
| 页多大 | 64 KB，每页最多 1638 个 40 B slot | 02 |
| GC 什么时候跑 | slot 不足 / malloc / **oldmalloc** / 未保护对象 / 显式 | 03 |
| 为什么 major 会突袭 | oldmalloc 账或未保护对象超限，直接强制 major | 03 |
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
