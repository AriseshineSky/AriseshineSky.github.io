# jemalloc 源码研究

读 [jemalloc](https://github.com/jemalloc/jemalloc) 源码的中文笔记。目标不是复述 API，而是把**内存管理的主线**读通：一次 `malloc` 到底经过哪几层、`free` 之后内存去哪了、为什么碎片和 RSS 会这样表现。

- 对照版本：**jemalloc 5.2.1**（tag `5.2.1`，commit `ea6b3e9`）
- 选它的原因：业界部署最广、结构最经典（arena / bin / slab / tcache / extent），没有 HPA、PA/psset 等新子系统，适合第一次读 allocator
- 文中 `src/arena.c:1309` 这类行号**均以该 commit 为准**，换版本会漂移
- 官方文档：[doc/jemalloc.xml.in](https://github.com/jemalloc/jemalloc/blob/5.2.1/doc/jemalloc.xml.in)、[TUNING.md](https://github.com/jemalloc/jemalloc/blob/5.2.1/TUNING.md)

博客导读：[jemalloc 内存管理全景](/posts/jemalloc-internals-overview/)

## 目录

| 文档 | 内容 |
|------|------|
| [01-overview.md](./01-overview.md) | 分配器要解决的四个矛盾、三代演化、三板斧（量化/分片/分层缓存）、六层单位（region ⊂ slab ⊂ extent）、设计账单、源码地图、术语表 |
| [02-size-class.md](./02-size-class.md) | `LG_QUANTUM`/`LG_PAGE`/`SC_LG_NGROUP`/`SC_LG_TINY_MIN` 四个旋钮、tiny/pseudo/regular 三段推导、36 个 bin 实测表、`sz_size2index` 两条路径、large 页对齐量化、`sz_sa2u` |
| [03-arena-bin-slab.md](./03-arena-bin-slab.md) | 为什么要多个 arena、`arena_choose`、bin 分片、`bin_info_t` 建表、slab 布局与 bitmap 位置、`arena_slab_reg_alloc` 位图扫描、`slabcur`/nonfull/full 三态、锁纪律 |
| [04-tcache.md](./04-tcache.md) | `tcache_t`/`cache_bin_t` 向下生长的 LIFO 栈、`ncached_max` 三条规则、fill/flush 与 `lg_fill_div`、`low_water` + `gc_ticker` 增量 GC、线程生命周期、显式 tcache |
| [05-extent-metadata.md](./05-extent-metadata.md) | `extent_t` 位域（128 B）、rtree 地址索引、active/dirty/muzzy/retained 四态、切分与合并、`extent_grow_retained`、decay 平滑衰减、`base_alloc` 元数据自举 |
| [06-alloc-free-path.md](./06-alloc-free-path.md) | 完整调用链：malloc/free 的两条快路径与全部慢路径、每一步的成本表、slab 退役与内存归还、用 gdb 断点计数实测每层被调次数 |
| [07-tuning-debug.md](./07-tuning-debug.md) | `MALLOC_CONF` 选项表、`mallctl` 读 stats、`stats_print` 逐字段注解、profiling 工作流、glibc vs jemalloc 实测、七个常见坑、排错 playbook、速查表 |

## 读源码前先立五句话

1. **量化先行**：所有请求先折成 232 个 size class 之一（36 个 small），之后所有结构都用 `szind` 当键。
2. **三层缓存**：线程私有的 tcache → arena 的 bin/slab → extent 链表 → 内核页。绝大多数请求停在第一层。
3. **元数据不在对象里**：指针前面没有头部，地址 → `szind`/`extent` 靠 rtree 反查，所以 `malloc_usable_size` 对任何指针都能给出正确值。
4. **账本的单位是 extent**：`region ⊂ slab ⊂ extent`，释放不会立刻还给内核，而是 `active → dirty → muzzy → retained` 逐级衰减。
5. **锁只守最小范围**：快路径无锁；慢路径只有 `bin->lock`（或 extent 链表锁），而且 `mmap` 之前一定放锁。

## 三条阅读路线

| 路线 | 顺序 | 适合 |
|------|------|------|
| 速通（1 天） | 01 → 02 → 06 | 先建立"一次 malloc 的旅程"，细节以后补 |
| 系统（1 周） | 01 → 02 → 03 → 04 → 05 → 06 → 07 | 每章配一次实验，读完能画全图 |
| 调优（半天） | 01 §1.6 → 07 → 04 §4.4-4.6 → 05 §5.7 | 只关心 RSS、尾延迟、碎片 |

## 怎么验证（而不是只读）

```bash
git clone --depth 1 --branch 5.2.1 https://github.com/jemalloc/jemalloc.git jemalloc-5.2.1
cd jemalloc-5.2.1
./autogen.sh && ./configure --enable-prof --enable-stats --disable-debug
make -j"$(nproc)"
```

- **一定要用 `--disable-debug`**：debug 构建默认打开 junk fill，会把全局 `malloc_slow` 置真，整条快路径失效（第 6 章 §6.12 有实测对比）。
- 想复现第 2 章的尺寸表：`/tmp/scdump.c` 那 30 行程序（章节内有完整源码）。
- 想复现第 6 章的调用次数：用一个 `phase()` 标记函数 + gdb 断点计数脚本（章节内有完整脚本）。
- 常用开关：`MALLOC_CONF=narenas:1`（去掉 arena 干扰）、`tcache:false`（强制走 bin）、`stats_print:true`（退出时打快照）。

## 本系列的十个核心结论

1. `malloc(33)` 拿到 48 字节，不是 33——量化是理解一切的前提。
2. 36 个 small bin 的边界由 `page × ngroup = 16 KiB` 决定，所以最后一个 small class 是 14336。
3. 每个 arena 的每个 bin 有 `slabcur`、nonfull 地址堆、full 链表；slab 退役靠 `nfree == nregs` 一个判断。
4. tcache 是"向下生长"的指针栈，`avail[-ncached]` 是最早放入的对象；命中只需一次比较加一次减法。
5. tcache 满了只倒一半（`ncached_max >> 1`），空了先填 `ncached_max >> lg_fill_div`，用指数退避避免抖动。
6. 每 228 次分配事件做一次增量 GC，一次只扫一个 bin，用 `low_water` 判断是否需要冲刷。
7. `free` 必须查 rtree（除非调用方给了 size），这是"元数据不在对象头部"的直接代价。
8. 一个 extent 的元数据是 128 B；4 KiB slab 的位图是 64 B——小对象下这些开销不可忽略。
9. 默认 `dirty_decay_ms=10000`、`muzzy_decay_ms=0`，所以"free 了但 RSS 不降"是设计行为，不是泄漏。
10. 默认 4×CPU 个 arena 意味着 64 核机器上有 256 个 arena，小进程的元数据可能比用户数据还多。

## 与其他专栏的关系

| 专栏 | 关注点 |
|------|--------|
| [Ruby 源码研究](/learning/ruby/) | 语言运行时的对象模型与 GC |
| [Turbo 学习笔记](/learning/turbo/) | 前端框架的分层与事件 |
| **jemalloc 源码研究** | 进程级内存分配器的分层账本 |

后续可扩展：`glibc malloc`（ptmalloc）对照、`tcmalloc` 的 central free list、Linux THP 与 `madvise` 行为、`MADV_DONTNEED` 对 RSS 的实际影响、以及 jemalloc 5.3+ 的 HPA（hugepage arena）。

## 维护

- 行号绑定 commit `ea6b3e9`；升级版本后每章开头的"对照版本"和正文 `file:line` 需要一起重核。
- 每章末尾有「自测」与「延伸」，新增章节时保持这个结构，方便串联。
- 实验代码都直接写在章节里，能复制粘贴跑；修改章节时请一并重跑实验。
