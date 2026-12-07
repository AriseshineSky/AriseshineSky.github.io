---
title: CRuby GC 源码研究
icon: fas fa-recycle
order: 12
blurb: 以 CRuby v3.3.8 的 gc.c 为基准，把 Ruby 的 GC 读通：RVALUE 与 size pool、四条触发线、标记与写屏障、惰性清扫与分代、压缩与调优，全部配本机实测。
---

这个专栏只回答一个问题：**Ruby 的 GC 到底怎么工作、代价花在哪**。不背"三色标记"的名词，而是把
`gc.c` 的关键路径拆开，每一步都对应一个可以在 `GC.stat` 里观察到的数字。

对照 **CRuby v3.3.8**（`gc.c` 14470 行）。3.4 起 GC 被拆成 `gc/default.c` + `gc/gc.c`
（MMTk 可插拔）并新增 `GC.config`，概念不变、行号会漂移。

## 导读

- [CRuby GC 全景：从 RVALUE 到 major GC](/posts/cruby-gc-internals/) — 五个维度、四条触发线、
  minor 与 major 的 9 倍差距、`GC.stat` 速查
- [论文解读：Reworking Memory Management in CRuby（ISMM '25）](/posts/ismm2025-reworking-cruby-gc/) —
  可插拔 GC 是怎么落地的：11 个挑战、12 条教训，以及 4.0.3 里能验证的接口（`GC.config`、
  `gc/gc_impl.h`）与 616 字节嵌入边界

> 论文与源码笔记的关系：笔记讲"现在的 GC 怎么工作"，这篇讲"为什么它能被换成别的 GC"、
> 以及哪些假设是改不动的（pinning、WB-unprotected、finalization）。

## 分章笔记（仓库内）

源文件在站点仓库 [`ruby-gc-notes/`](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/ruby-gc-notes)：

1. [GC 的坐标系：CRuby 选了哪几条路](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-gc-notes/01-overview.md) —
   五个维度（时机/分代/增量/并发/移动）、一次 GC 的四段骨架、三本账、3.3 与 3.4 的差异
2. [一个对象占多少：RVALUE、slot、页与 size pool](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-gc-notes/02-objects-and-pages.md) —
   40 字节槽位、五个尺寸池、64 KB 页与 7 组 bitmap、freelist 就地复用、`rb_objspace_t` 的读法
3. [分配与触发：GC 到底什么时候跑](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-gc-notes/03-allocation-trigger.md) —
   `newobj_of → heap_prepare → heap_add_pages`、四条触发线、扩堆公式、按池子的 `INIT_SLOTS`
4. [标记与写屏障：RGenGC 的两个核心机制](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-gc-notes/04-mark-writebarrier.md) —
   三色的 bitmap 实现、增量标记四函数；重点是 `RB_OBJ_WRITE` 的三层展开与四道门、分代屏障记父/增量屏障涂子、
   remembered 按对象而不是按页记、`RB_OBJ_WRITTEN` 与 `RB_OBJ_WB_UNPROTECT`、C 扩展漏屏障的实测后果（`WB miss (O->Y)` 与静默错值）
5. [清扫与分代：minor 为什么比 major 便宜 9 倍](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-gc-notes/05-sweep-and-generations.md) —
   惰性清扫与 `before_sweep`、eden/tomb 三态、年龄 3 次晋升、finalizer 与 weakref
6. [压缩、可观测性与调优](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-gc-notes/06-compact-observability.md) —
   `pinned`/`T_MOVED`/read barrier、`GC.stat` 的 12 个键、症状对参数的调优表、四个常见调参错误
7. [实验手册：用用户态 API 看 GC 在干什么](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-gc-notes/07-experiments.md) —
   14 个可跑实验：载荷嵌入边界 ~610 B、`:oldmalloc` 直接强制 major、`INIT_SLOTS` 把 minor 从 73 降到 2、
   惰性清扫要 2M 对象才看得出、碎片与压缩的真实收益、逐次 GC 耗时表、分配热点

实验代码：[`ruby-gc-notes/lab/gc_lab.rb`](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-gc-notes/lab/gc_lab.rb) —
`ruby gc_lab.rb <size|trigger|aging|sweep|fragment|profiler|hotspot|stat>`。
