---
title: jemalloc 与内存管理研究
icon: fas fa-memory
blurb: 以 jemalloc 5.2.1 源码为纲、下探到 Linux 内核的内存主線：一次 malloc / free 经过的六层结构，再到 mmap/缺页/COW、buddy 与 slab/slub、cgroup 账本、碎片与调优。
order: 23
group: systems
---

以 [jemalloc 5.2.1](https://github.com/jemalloc/jemalloc/tree/5.2.1) 源码为纲的中文笔记，分两半：**上半程（01-07）** 看一个用户态分配器内部，**下半程（08-10）** 看它脚下的 Linux 内核。目标是把 **内存管理** 这条主线读通：一次 `malloc` 经过哪几层、`free` 之后内存去了哪、碎片和 RSS 为什么这样表现、线上内存事故怎么查。选 jemalloc 5.2.1 而不是最新版，是因为它的 arena / bin / slab / tcache / extent 结构最经典，没有被 HPA（hugepage arena）、PA/psset 等新子系统打散。

## 导读

- [jemalloc 内存管理全景](/posts/jemalloc-internals-overview/) — 分发器要解决的四个矛盾、三板斧、六层单位与源码地图
- [malloc 如何管理内存：glibc 2.44 的一条完整路径](/posts/malloc-memory-management-glibc/) — 对照组：chunk 头、128 个 bin、动态 mmap 阈值、8×CPU arena，以及 2.44 里 fastbin 的消失与 tcache 深度翻倍

## 分章笔记（仓库内）

源文件在站点仓库 [`jemalloc-notes/`](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/jemalloc-notes)：

1. [全景：jemalloc 到底在管理什么](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/01-overview.md) — 四个矛盾、三代演化、三板斧、region ⊂ slab ⊂ extent、设计账单
2. [size class：把任意请求折成"标准尺寸"](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/02-size-class.md) — 四个旋钮、三段式推导、36 个 bin 表、`sz_size2index` 两条路径
3. [arena / bin / slab：内存真正被切开的地方](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/03-arena-bin-slab.md) — `arena_choose`、bin 分片、slab 布局与 bitmap、三态与锁纪律
4. [线程缓存 tcache](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/04-tcache.md) — 向下生长的 LIFO 栈、`ncached_max`、fill/flush、增量 GC
5. [extent 与元数据](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/05-extent-metadata.md) — `extent_t` 位域、rtree 地址索引、四态、合并、decay、`base_alloc`
6. [一次 malloc / free 的完整旅程](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/06-alloc-free-path.md) — 快慢路径全链路、成本表、gdb 断点计数实测
7. [调优与排错](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/07-tuning-debug.md) — `MALLOC_CONF`、stats 字段注解、profiling、实测对比、七个坑

下半程：从分配器走向内核与工程

8. [系统调用层：mmap、brk、缺页与 COW](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/08-syscall-vma-fault.md) — VMA 与合并、`mmap` 四象限、三条缺页路径与实测、PSS、页表与 TLB、`madvise` 全景、文件映射与零拷贝
9. [内核侧：buddy、slab/slub、page cache 与 cgroup](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/09-kernel-allocators.md) — 页帧/zone/迁移类型、buddy 与 `buddyinfo` 实测、SLUB 快慢路径、`kmalloc` 尺寸表、`vmalloc` 选型、THP、`memory.stat` 逐字段、回收阶梯与 OOM
10. [工程实践：碎片、泄漏、选型与调优](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/10-fragmentation-tuning.md) — 两种世界同构对照、三种碎片实测、“free 了 RSS 不降”的四种真相、泄漏排查五步、分配器选型、参数清单与 playbook

## 推荐阅读顺序

1. 先读导读博文，建立"三层缓存 + 四个状态"的心智模型
2. `01`（全景）→ `02`（量化）——所有后续结构都以 size class 下标为键
3. `03`（slab 里怎么切 region）→ `04`（线程缓存怎么挡在 slab 前面）
4. `06`（把 01-04 串成一次调用）——这一章读完应该能合上笔记自己讲一遍
5. `05`（extent 与 decay）→ `07`（调优与排错）——从"懂原理"到"会诊断"
6. `08` → `09`（系统调用与内核）——补齐 malloc 脚下的两层
7. `10`（工程实践）——把前九章拼成一份可执行的排查手册

## 结论速记

- `malloc(33)` 拿到 48 字节；36 个 small bin 的上界是 `page × ngroup = 16 KiB`
- 默认每 CPU 4 个 arena；每个 bin 由 `slabcur` + nonfull 堆 + full 链表组成
- tcache 命中路径不碰锁；满了只倒一半，空了按 `ncached_max >> lg_fill_div` 补
- 指针前没有头部，地址 → 元数据靠 rtree；`free` 必须自己查 size class
- `free` 不还内核：`active → dirty → muzzy → retained`，默认 dirty 衰减 10 秒
- 测性能一定用 release 构建：`--enable-debug` 会因 junk fill 让快路径全部失效
- `mmap` 只建 VMA（实测 1.7 µs），物理页是**缺页时**才给的；`malloc/free` 5.7 ns
- THP 把 64 MiB 的缺页从 16384 次压到 34 次，代价是 2 MiB 粒度放大
- PSS = 私有页 + 共享页/使用者数，是判断 fork+COW 是否真省内存的唯一简单指标
- `MADV_DONTNEED` 立刻掉 RSS，`MADV_FREE` 只打标记（实测 264 MB 不变 vs 掉到 2 MB）
- 内核只有两种分配器：buddy（2 的幂连续页）+ slab/slub（内核对象）；SLUB 快路径靠每 CPU 对象栈 + `cmpxchg_double`
- `Slab` 涨不叫泄漏，`SUnreclaim` 单调涨才叫泄漏；容器 `memory.current` 含 slab 与页表
- glibc 不 trim 就不还（实测 411 MB 一直挂着），jemalloc 默认 10 秒衰减（`dirty_decay_ms`）

## 本机源码与验证

- 源码：`~/src/jemalloc`（dev），对照版本需 clone `--branch 5.2.1`
- 构建：`./configure --enable-prof --enable-stats --disable-debug && make -j$(nproc)`
- 每章实验都写成了可直接粘贴的 C 程序或 gdb 脚本，均在本机跑通；行号绑定 commit `ea6b3e9`
- 内核侧（08-10）对照 **Linux 6.18.49**（16 核 / 32 GiB / `THP=always` / 4 KiB 页），实验 `e1`~`e17` 全部在正文内，多数观测不需要 root

## 后续可扩展

glibc `ptmalloc` 源码逐行对照、tcmalloc 的 `HugePageFiller` 与 per-CPU cache、mimalloc 的 segment 设计、
`obj_cgroup` 的 slab 记账细节、eBPF `memleak`/`kmem:*` 的生产化用法、jemalloc 5.3+ 的 HPA（hugepage arena）。

相关：[分配器阅读笔记（glibc × musl × jemalloc）](/learning/malloc/) —— 同一组问题在三种设计里的对照读法。
