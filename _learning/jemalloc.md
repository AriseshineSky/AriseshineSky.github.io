---
title: jemalloc 源码研究
icon: fas fa-memory
order: 4
blurb: 以 jemalloc 5.2.1 源码为纲的内存管理主线：一次 malloc / free 经过的六层结构、碎片与 RSS 表现、调优与排错。
---

以 [jemalloc 5.2.1](https://github.com/jemalloc/jemalloc/tree/5.2.1) 源码为纲的中文笔记。目标是把 **内存管理** 这条主线读通：一次 `malloc` 经过哪几层、`free` 之后内存去了哪、碎片和 RSS 为什么这样表现。选 5.2.1 而不是最新版，是因为它的 arena / bin / slab / tcache / extent 结构最经典，没有被 HPA（hugepage arena）、PA/psset 等新子系统打散。

## 导读

- [jemalloc 内存管理全景](/posts/jemalloc-internals-overview/) — 分发器要解决的四个矛盾、三板斧、六层单位与源码地图

## 分章笔记（仓库内）

源文件在站点仓库 [`jemalloc-notes/`](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/jemalloc-notes)：

1. [全景：jemalloc 到底在管理什么](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/01-overview.md) — 四个矛盾、三代演化、三板斧、region ⊂ slab ⊂ extent、设计账单
2. [size class：把任意请求折成"标准尺寸"](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/02-size-class.md) — 四个旋钮、三段式推导、36 个 bin 表、`sz_size2index` 两条路径
3. [arena / bin / slab：内存真正被切开的地方](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/03-arena-bin-slab.md) — `arena_choose`、bin 分片、slab 布局与 bitmap、三态与锁纪律
4. [线程缓存 tcache](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/04-tcache.md) — 向下生长的 LIFO 栈、`ncached_max`、fill/flush、增量 GC
5. [extent 与元数据](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/05-extent-metadata.md) — `extent_t` 位域、rtree 地址索引、四态、合并、decay、`base_alloc`
6. [一次 malloc / free 的完整旅程](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/06-alloc-free-path.md) — 快慢路径全链路、成本表、gdb 断点计数实测
7. [调优与排错](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/07-tuning-debug.md) — `MALLOC_CONF`、stats 字段注解、profiling、实测对比、七个坑

## 推荐阅读顺序

1. 先读导读博文，建立"三层缓存 + 四个状态"的心智模型
2. `01`（全景）→ `02`（量化）——所有后续结构都以 size class 下标为键
3. `03`（slab 里怎么切 region）→ `04`（线程缓存怎么挡在 slab 前面）
4. `06`（把 01-04 串成一次调用）——这一章读完应该能合上笔记自己讲一遍
5. `05`（extent 与 decay）→ `07`（调优与排错）——从"懂原理"到"会诊断"

## 结论速记

- `malloc(33)` 拿到 48 字节；36 个 small bin 的上界是 `page × ngroup = 16 KiB`
- 默认每 CPU 4 个 arena；每个 bin 由 `slabcur` + nonfull 堆 + full 链表组成
- tcache 命中路径不碰锁；满了只倒一半，空了按 `ncached_max >> lg_fill_div` 补
- 指针前没有头部，地址 → 元数据靠 rtree；`free` 必须自己查 size class
- `free` 不还内核：`active → dirty → muzzy → retained`，默认 dirty 衰减 10 秒
- 测性能一定用 release 构建：`--enable-debug` 会因 junk fill 让快路径全部失效

## 本机源码与验证

- 源码：`~/src/jemalloc`（dev），对照版本需 clone `--branch 5.2.1`
- 构建：`./configure --enable-prof --enable-stats --disable-debug && make -j$(nproc)`
- 每章实验都写成了可直接粘贴的 C 程序或 gdb 脚本，均在本机跑通；行号绑定 commit `ea6b3e9`

## 后续可扩展

ptmalloc（glibc）对照、tcmalloc 的 central free list、Linux THP 与 `madvise` 实测、
jemalloc 5.3+ 的 HPA（hugepage arena）与 PA（page allocator）。
