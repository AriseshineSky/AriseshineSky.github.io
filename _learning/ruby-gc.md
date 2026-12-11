---
title: CRuby GC 源码研究
icon: fas fa-recycle
blurb: 十一篇把 CRuby 的 GC 读通：调用链与耗时、RVALUE/页/解引用、四条触发线、标记与写屏障（含 RB_OBJ_WRITE 全链路）、惰性清扫与分代、压缩与 read barrier、C 扩展契约、finalizer/weak、3.3→4.x 的结构变化、Ractor，全部配本机实测。
order: 3
group: ruby
---

这个专栏只回答一个问题：**Ruby 的 GC 到底怎么工作、代价花在哪**。不背"三色标记"的名词，而是把
`gc.c` 的关键路径拆开，每一步都对应一个可以在 `GC.stat` 里观察到的数字。

对照 **CRuby v3.3.8**（`gc.c` 14470 行）。3.4/4.x 之后实现搬到 `gc/default/default.c`，仓库根的 `gc.c`
变成接口层，并多了 Modular GC（`RUBY_GC_LIBRARY`、MMTk）与 `GC.config`；这段结构变化单独写在
第 10 篇（对照 commit `e83592ba14`），其余各篇的行号都钉在 v3.3.8。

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

1. [GC 的坐标系：一次 GC 的完整调用链](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-gc-notes/01-overview.md) —
   五个维度（时机/分代/增量/并发/移动）、从 `GC.start` 到 `gc_start` 的调用树、major/minor 的 mark/sweep 耗时占比实测
2. [一个对象占多少：RVALUE、页与解引用](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-gc-notes/02-objects-and-pages.md) —
   40 字节槽位、五个尺寸池、64 KB 页与 7 组 bitmap、`VALUE → slot` 的位运算、大对象载荷与 615 B 嵌入阈值
3. [分配与触发：GC 到底什么时候跑](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-gc-notes/03-allocation-trigger.md) —
   `newobj_of → heap_prepare → heap_add_pages`、四条触发线各自的调用链、`heap_extend_pages` 的扩堆公式与参数实测
4. [标记与写屏障：RGenGC 的两个核心机制](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-gc-notes/04-mark-writebarrier.md) —
   `RB_OBJ_WRITE` 的三层展开与四道门、分代屏障记父/增量屏障涂子、remembered 按对象记、`RB_OBJ_WRITTEN`、
   按“对象 × GC 周期”计费的实测成本、漏屏障的两种后果与 `WB miss (O->Y)`
5. [清扫与分代：minor 为什么比 major 便宜 9 倍](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-gc-notes/05-sweep-and-generations.md) —
   `gc_sweep` 调用链、eden/tomb 三态与 `munmap` 归还、年龄 3 次晋升、惰性清扫的代价实测
6. [压缩、read barrier 与调优](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-gc-notes/06-compact-observability.md) —
   `T_MOVED` 转发与 `rb_gc_location`、`GC.stat` 全 31 键与三条恒等式、从默认值推到“下一轮阈值”的公式
7. [实验手册：用用户态 API 看 GC 在干什么](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-gc-notes/07-experiments.md) —
   14 个可跑实验：载荷嵌入边界、oldmalloc 触发、`INIT_SLOTS` 把 minor 从 73 降到 2、
   惰性清扫要多少对象才看得出、碎片与压缩的真实收益、逐次 GC 耗时、分配热点
8. [C 扩展与 GC 的契约](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-gc-notes/08-c-extensions.md) —
   TypedData 的四个回调、四个 flag 的真实含义、`rb_gc_mark_movable`/`dcompact`、非 RVALUE 引用、
   漏 mark/漏屏障的汇编级后果与可照抄的骨架
9. [finalizer、WeakMap 与“快死的对象”](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-gc-notes/09-finalizers-weak.md) —
   `T_ZOMBIE` → postponed job → finalizer 的完整时序、为什么不能拿 finalizer 释放资源、
   WeakMap/WeakKeyMap 的删除时机与 `WeakRef`
10. [3.3 → 3.4/4.x：GC 被拆开之后](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-gc-notes/10-version-changes.md) —
    Modular GC API、`gc/default/default.c`、`GC.config`、`gc/wbcheck`、行号漂移的函数名对照
11. [Ractor 与 GC：一个堆、多个分配缓存](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-gc-notes/11-ractor.md) —
    单 objspace + per-ractor `newobj_cache`、GC 是全局停顿、shareable 边界、多 Ractor 下计数器的已知丢更新

实验代码：[`ruby-gc-notes/lab/`](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/ruby-gc-notes/lab) —
`gc_lab.rb <size|trigger|aging|sweep|fragment|profiler|hotspot|stat>`，以及
`wb_demo.rb`（TypedData 带/不带 `RB_OBJ_WRITE` 的三种结局：verify 干净 / `WB miss (O->Y)` / 静默错值）。

## 演讲：内存管理的三个层次

清单在 `_data/memory_talks.yml`（人工维护，不会被 `rails_talks.rb sync` 覆盖）。本栏笔记拆的是**引擎内部**，
所以下面按层次排：`GC 内部` 几场和 `ruby-gc-notes/` 逐章对应；`应用内存` 是 Rails 部署侧（RSS、worker、碎片）；
`后台任务` 是 Sidekiq 这类长驻进程——那边没有专门的「内存管理」演讲，最接近的是线程模型与规模化复盘。

{% assign mem = site.data.memory_talks | sort: "date" | reverse %}
| 年 | 层次 | 场合 | 讲者 | 标题 | 结论 | 链接 |
| --- | --- | --- | --- | --- | --- | --- |
{% for t in mem %}| {{ t.year }} | {{ t.layer }} | {{ t.conference }} | {{ t.speakers | join: ", " }} | {% if t.post %}[{{ t.title }}]({{ t.post | relative_url }}){% else %}{{ t.title }}{% endif %} | {{ t.takeaway }} | {% if t.video %}[视频]({{ t.video }}){% if t.slides %} · {% endif %}{% endif %}{% if t.slides %}[slides]({{ t.slides }}){% endif %} |
{% endfor %}

已经在 [Rails 官方演讲](/learning/rails-talks/) 登记并读过的三场：Peter Zhu 的 *Rails and the Ruby Garbage
Collector*（Rails World 2023）、*Ruby Stability at Scale*（Rails World 2025），以及 Helio Cola 的 GC 参数调优
（RailsConf 2016，未读）。

<details markdown="1">
<summary>English · Talks on memory management, by layer</summary>

Nine off-channel talks, sorted by layer. **GC internals:** the generational-GC intro (RubyConf 2015) and
variable-width allocation (RubyKaigi Takeout 2021), which replaces the fixed 40-byte slot with size classes.
**Application memory:** Nate Berkopec's two talks — twelve RSS reductions (RubyConf 2016) and fragmentation
(RubyKaigi 2017), the reason "restart the process" is still standard practice — plus the RSS-vs-PSS caveat when
counting forked workers (RubyConf India 2024). **Leak hunting:** Peter Zhu's native-gem and ecosystem talks
(RubyKaigi 2022, 2024). **Background jobs:** Sidekiq's thread model explained (RubyConf 2014) and a large-scale
postmortem (Rocky Mountain Ruby 2025). No talk treats Sidekiq memory management as its subject; that guidance
lives in the Sidekiq wiki's Memory page and the maintainer's posts.

</details>
