# 第 5 章 · extent 与元数据：页从哪来，free 之后去哪

> 对照源码：**jemalloc 5.2.1**（commit `ea6b3e9`）。文中 `src/extent.c:781` 形式的行号均以该版本为准。
> 系列导航：[jemalloc 源码笔记](./README.md)。上一章：[第 4 章 · tcache](./04-tcache.md)。

## 本章要回答的问题

1. tcache 和 bin 只认识 8 B 到 14 KiB 的 region；1 MiB 的 `malloc` 走哪条路？
2. `free(ptr)` 只拿到一个地址，它怎么知道这块内存多大、属于哪个 arena、是不是 slab？
3. dirty、muzzy、retained 三种“空闲”有什么区别？`free` 之后内存为什么没有立刻还给内核？
4. `dirty_decay_ms` 默认到底是多少？为什么睡一觉之后 `pdirty` 可能一点都没降？
5. jemalloc 自己的 `extent_t`、rtree 节点又是谁分配的？总不能递归调用 `malloc` 吧？

## 读完你会知道

- extent 的页粒度、`extent_t` 的位域布局，以及每个 extent 的真实元数据开销；
- rtree 如何把任意页地址映射到 size class 和 `extent_t`，为什么不用对象头；
- active / dirty / muzzy / retained 的状态机，以及三条 `extents_t` 链表的组织；
- `extent_recycle` → `extent_split_interior` → `extent_alloc_wrapper` → `pages_map` 的取页路径；
- 合并、decay、`base_alloc` 自举和 large / huge 的分流条件。

## 5.1 从 region 到 extent：账本换了一层单位

一个 slab 被切成 `nregs` 个 region，但 slab 本身是一段连续的页；1 MiB 的大对象
更直接，必须拿到一段连续的页。jemalloc 把“一段连续的页”叫做 **extent（页的连续
区间）**。它有两个硬约束：起始地址按页对齐（`PAGE` = 4 KiB），长度是页的整数倍。

| 请求大小 | 走哪条路 | 内部单位 |
|---|---|---|
| 8 B – 14 KiB | tcache → bin → slab | region（slab 是一个 extent） |
| 16 KiB – 8 MiB（不含 8 MiB） | large 路径（≤32 KiB 可走 tcache） | 一个 extent 放一个对象 |
| ≥ 8 MiB（默认 `oversize_threshold`） | 专用 huge arena + large 路径 | 一个 extent 放一个对象 |

`SC_LARGE_MINCLASS` 是 16384，`SC_SMALL_MAXCLASS` 是 14336。16 KiB 以上全是页的
整数倍，这是 size class 生成规则的结果；`extent_size_quantize_floor/ceil` 只是把
这层量化显式写出来（`src/extent.c:232`、`src/extent.c:258`）。

这个构建开启了 cache-oblivious，`sz_large_pad` 等于一页
（`include/jemalloc/internal/sz.h:42`）。所以 `malloc(1 MiB)` 实际拿到的 extent 是
**257 页 = 1 MiB + 4 KiB**，多出来的一页用于随机化对象在页内的偏移；后文实验里的
`pdirty=257` 就来自这里。

## 5.2 extent_t：128 字节描述一段页

`extent_t` 把十个字段压进一个 64 位字 `e_bits`（外加一个 `is_head` 位），布局直接画在注释里：

```c
/* include/jemalloc/internal/extent_structs.h:21 */
/*
 * Bitfield containing several fields:
 *
 * a: arena_ind
 * b: slab
 * c: committed
 * d: dumpable
 * z: zeroed
 * t: state
 * i: szind
 * f: nfree
 * s: bin_shard
 * n: sn
 *
 * nnnnnnnn ... nnnnnnss ssssffff ffffffii iiiiiitt zdcbaaaa aaaaaaaa
 */
```

从最低位往高位读，宽度由 `extent_structs.h:95` 起的宏逐层相加：

| 字段 | 位区间 | 宽度 | 含义 |
|---|---|---|---|
| `arena_ind` | 0–11 | 12 | 所属 arena |
| `slab` | 12 | 1 | 是否被切成 slab |
| `committed` | 13 | 1 | 物理页是否已提交 |
| `dumpable` | 14 | 1 | 是否允许 core dump |
| `zeroed` | 15 | 1 | 是否确定为零 |
| `state` | 16–17 | 2 | `extent_state_t` |
| `szind` | 18–25 | 8 | usable size 的 size class 下标 |
| `nfree` | 26–35 | 10 | slab 剩余空闲 region 数 |
| `bin_shard` | 36–41 | 6 | 来自哪个 bin shard |
| `is_head` | 42 | 1 | 仅非 coalesce 平台使用 |
| `sn` | 43–63 | 21 | 分配序号（按 2^21 回绕） |

`szind` 要装下 232 个 size class，`LG_CEIL(232)=8`；`nfree` 的宽度是
`LG_SLAB_MAXREGS + 1 = (12 - 3) + 1 = 10`。`sn` 只剩 21 位，拆分时两半还会继承
同一个 `sn`，所以注释说它“可能不唯一”，比较时必须用地址做二次比较
（`extent_snad_comp`，`include/jemalloc/internal/extent_inlines.h:476`）。

`e_bits` 之外还有：`e_addr`（用户地址，可能比页首多一个偏移）、`e_size_esn`
（高位是 extent 大小，低 12 位是 base 的 `esn`）、`ql_link`/`ph_link`（链表和堆
链接），以及 64 B 的 union（slab bitmap 或 large profiling 数据；56–63 有 8 B
对齐填充，所以合计 128 B）（`include/jemalloc/internal/extent_structs.h:92`）。`extent_base_get()` 按页对齐，
`extent_addr_get()` 返回用户地址（`include/jemalloc/internal/extent_inlines.h:126`）。

在源码树里编译一个打印 `sizeof(extent_t)` 的小程序（要 `-D_GNU_SOURCE`），实测：

```text
sizeof(extent_t)      = 128
sizeof(arena_slab_data_t) = 64
sizeof(rtree_ctx_t)   = 384
sizeof(base_block_t)  = 144
```

**`sizeof(extent_t) = 128` 字节**，其中 64 B 就是 `e_slab_data` 的 bitmap（或 large
的 profiling 数据）。再加上 rtree 槽位，每个 extent 的真实开销是：

| 对象 | 元数据 | 占比 |
|---|---|---|
| 4 KiB slab（1 页） | 128 + 8 = 136 B | 3.3% |
| 28 KiB slab（7 页） | 128 + 56 = 184 B | 0.64% |
| 1 MiB large（257 页） | 128 + 16 = 144 B | 0.014% |

slab 每页都登记（region 可能落在任意页），large 只登记首末页；小对象越碎，占比越高。

## 5.3 地址 → 元数据：rtree

`free(ptr)` 要回答：`ptr` 属于哪个 extent？size class 是多少？是不是 slab？
在对象前面放 header 最直观，但 jemalloc 没有这么做：8 B 对象加 8 B header 会
翻倍；slab 内部指针无法从中间反推块首；header 还会破坏 size class 的固定步长。

jemalloc 5 用 **rtree（radix tree，基数树）** 做“页地址 → 元数据”的映射。
它不碰用户内存，只在元数据数组里查：

| 常量 | 值 | 含义 |
|---|---|---|
| `LG_VADDR` / `RTREE_NLIB` | 48 / 12 | 有效地址位 / 页内偏移位 |
| `RTREE_NSB` | 36 | 48 - 12，参与索引的位数 |
| `RTREE_HEIGHT` | 2 | 36 位分成 18 + 18 |
| 每个 leaf 覆盖 | 1 GiB | 2^18 页 × 4 KiB |
| 每个 leaf 数组 | 2 MiB | 2^18 个 8 B 元素 |
| `RTREE_CTX_NCACHE` / `_L2` | 16 / 8 | L1 直接映射 + L2 LRU |
| `sizeof(rtree_ctx_t)` | 384 B | 24 个 `{leafkey, leaf}` 对 |

`rtree_levels` 的两个 18 位定义在 `include/jemalloc/internal/rtree.h:96`，
缓存常量在 `include/jemalloc/internal/rtree_tsd.h:21`。最常用的
`malloc_usable_size` 路径如下（两个函数各摘了关键几行）：

```c
/* include/jemalloc/internal/arena_inlines_b.h:191（节选） */
szind_t szind = rtree_szind_read(tsdn, &extents_rtree, rtree_ctx,
    (uintptr_t)ptr, true);
return sz_index2size(szind);

/* include/jemalloc/internal/rtree.h:426 */
rtree_leaf_elm_t *elm = rtree_read(tsdn, rtree, rtree_ctx, key, dependent);
if (!dependent && elm == NULL) {
    return SC_NSIZES;
}
return rtree_leaf_elm_szind_read(tsdn, rtree, elm, dependent);
```

`dependent=true` 表示“指针来自一次成功分配，rtree 写入一定已对本线程可见”，
所以读可以用 relaxed 语义。查找分两级：先算 `slot = (key >> 30) & 15` 和
`leafkey = key & ~((1<<30)-1)`，比 `rtree_ctx->cache[slot].leafkey`；命中就用
`subkey = (key >> 12) & (2^18-1)` 取叶元素；不命中再线性搜 8 个 L2 项；都不命中
才走 `rtree_leaf_elm_lookup_hard`，读 root 的 18 位，再读 leaf 的 18 位。

leaf 元素只有 8 B，采用 compact 表示：

```text
 63          48 47                                              1 0
+--------------+-------------------------------------------------+---+
|   szind(16)  |            extent_t * (低 48 位)                |slab|
+--------------+-------------------------------------------------+---+
```

一次 8 B 原子读同时拿到 extent 指针、size class 和 slab 标志。因为
`LG_VADDR=48`，指针的高 16 位正好空出来放 `szind`。对 slab，rtree 会把每一页都
登记到同一个 extent：

```c
/* src/extent.c:736（节选） */
for (size_t i = 1; i < (extent_size_get(extent) >> LG_PAGE) - 1; i++) {
    rtree_write(tsdn, &extents_rtree, rtree_ctx,
        (uintptr_t)extent_base_get(extent) + (uintptr_t)(i << LG_PAGE),
        extent, szind, true);
}
```

所以 7 页 slab 要写 7 个槽位（首尾加中间 5 页），代价 56 B。反过来，`iealloc()`
拿到 slab 内部任意一页的地址都能查到 `extent_t`
（`include/jemalloc/internal/jemalloc_internal_inlines_b.h:79`）。large 只登记
首页和末页，中间页查不到；这没关系，`malloc_usable_size` 的契约要求传块首指针。

新 extent 由 `extent_register_impl()` 写入 rtree：锁 extent、查/建 leaf、写 base 和 last 两个槽（`src/extent.c:781`）。

## 5.4 四种状态、三条链表

```c
/* include/jemalloc/internal/extent_structs.h:12 */
typedef enum {
    extent_state_active   = 0,
    extent_state_dirty    = 1,
    extent_state_muzzy    = 2,
    extent_state_retained = 3
} extent_state_t;
```

每个 arena 有 dirty、muzzy、retained 三条 `extents_t`（`include/jemalloc/internal/arena_structs_b.h:164`）：

| 状态 | 含义 | 物理页 | 怎么离开 |
|---|---|---|---|
| active | 正在被 slab 或 large 对象使用 | 已提交、有数据 | free 后进入 dirty |
| dirty | 已 free，页内容还在 | RSS 不降 | 复用，或 decay 到 muzzy/retained |
| muzzy | 已 lazy purge，内容可丢弃 | 可能驻留到内存压力 | 复用，或 decay 到 retained |
| retained | 只保留虚拟地址，页已 purge | RSS 通常已降 | 复用，或 munmap |

```text
                  free / slab 变空
     +--------+  ------------------->  +--------+
     | active |                        | dirty  |
     +--------+  <-------------------  +--------+
         ^          extent_recycle         | lazy purge
         |                                 v
         |          extent_recycle     +--------+
         +---------------------------  | muzzy  |
         |                             +--------+
         |                                 | forced purge
         |                                 v
         |          extent_recycle     +----------+
         +---------------------------  | retained |
                                       +----------+
```

默认 `muzzy_decay_ms=0` 时 dirty 跳过 muzzy 直接进 retained；显式开启 muzzy
衰减才会走中间分支。

`extents_t`（`include/jemalloc/internal/extent_structs.h:189`）的核心字段：

| 字段 | 作用 |
|---|---|
| `heaps[SC_NPSIZES + 1]` | 按页数 size class 分的 pairing heap，共 200 个桶 |
| `bitmap` | 标记哪些桶非空，`bitmap_ffu` 从 `pind` 开始找第一个非空桶 |
| `lru` | 所有 extent 的 FIFO 链表，decay 从旧到新淘汰 |
| `npages` | 这条链表的总页数，decay 的预算 |
| `delay_coalesce` | dirty 为 true，muzzy/retained 为 false |

桶内按 `sn` 排序，`sn` 相同比地址（`extent_snad_comp`）。`sn` 由
`arena_extent_sn_next()` 递增分配（`src/arena.c:1937`），拆分时两半继承同一个
`sn`，所以它只是“大致越老越小”的排序键；严格的“最老”由 `lru` 保证。

`retained` 表示“虚拟地址保留，物理页已 purge”，下次分配可直接复用地址、不必
`mmap`。是否保留由 `opt_retain` 决定：它的初值在 `src/extent_mmap.c:11`，定义了
`JEMALLOC_RETAIN` 就是 `true`。这个构建在 64 位 Linux 上打开了
`JEMALLOC_RETAIN`（`configure.ac:654`），所以运行时 `opt.retain: true`，
`free` 之后最终落到 retained，而不是 `munmap`。
`extent_may_dalloc()` 的注释说得很直接：“retain 打开时，默认 dalloc 总是失败”
（`src/extent.c:1753`）。显式设置 `retain:false` 才会真正 `munmap`。

## 5.5 分配一个 extent：先回收，再切，再向 OS 要

入口是 `extents_alloc()` → `extent_recycle()`（`src/extent.c:1128`）：摘一个够大的、切出需要的一段、边角放回去。

先“找”。`extent_recycle_extract()` 锁住 `extents->mtx`，调用
`extents_fit_locked()`；后者按页数定位到 `pind`，再用 `bitmap_ffu` 找第一个非空桶
（`src/extent.c:458`）：

```c
/* src/extent.c:458（节选） */
for (pszind_t i = (pszind_t)bitmap_ffu(extents->bitmap,
    &extents_bitmap_info, (size_t)pind);
    i < SC_NPSIZES + 1;
    i = (pszind_t)bitmap_ffu(extents->bitmap, &extents_bitmap_info,
    (size_t)i+1)) {
    extent_t *extent = extent_heap_first(&extents->heaps[i]);
    if (extents->delay_coalesce &&
        (sz_pind2sz(i) >> opt_lg_extent_max_active_fit) > size) break;
    if (ret == NULL || extent_snad_comp(extent, ret) < 0) ret = extent;
}
```

这不是严格 best-fit：从“刚好装得下”的桶往上扫，dirty 链表最多扫到请求大小的
64 倍（`opt_lg_extent_max_active_fit` 默认 6，`include/jemalloc/internal/extent_types.h:16`），再选 `sn`/地址最小的候选，避免把
1 GiB 的 retained extent 切给 20 KiB 的请求。

找到后 `extent_activate_locked()` 摘堆并改成 active（`src/extent.c:690`）。然后“切”：

`extent_split_interior()` 先算 `leadsize`/`trailsize`，再分别用
`extent_split_impl()` 切出 lead 和 trail（`src/extent.c:988`）。两段边角由
`extent_recycle_split()` 用 `extent_deactivate()` 放回原链表（`src/extent.c:1082`）；
拆分复制 `sn`（`src/extent.c:2108`）、更新 rtree 边界（`src/extent.c:2156`）。最后补齐
`commit`/`zero`（`src/extent.c:1155`、`:1183`），slab 还要置标志并登记内部页（`:1178`）。

三条链表都没有合适的 extent 时，进入 `extent_alloc_wrapper()`
（`src/extent.c:1530`）。它先试 `extent_alloc_retained()`；后者在 miss 且
`opt_retain && new_addr == NULL` 时先试 `extent_grow_retained()`。若仍失败，
wrapper 再走 `extent_alloc_wrapper_hard()`（`src/extent.c:1539`），只有
`opt_retain && new_addr != NULL` 才直接返回。retained 不够时，
`extent_grow_retained()` 映射一大块再切（`src/extent.c:1480`）——这就是 chunk 增长。
增长从 2 MiB 开始：`arena_new()` 把 `extent_grow_next` 初始化为 `sz_psz2ind(HUGEPAGE)`
（`src/arena.c:2052`），之后每次成功增长前进 `egn_skip + 1` 个页 size class
（`src/extent.c:1423`）。实测前几档：

| 步数 | 页数 | 大小 |
|---|---|---|
| 0 | 512 | 2.00 MiB |
| 1 | 640 | 2.50 MiB |
| 2 | 768 | 3.00 MiB |
| 3 | 896 | 3.50 MiB |

它沿页 size class 序列往上走：2→4 MiB 每档加 0.5 MiB，4→8 MiB 每档加 1 MiB，
8→16 MiB 每档加 2 MiB；不是固定倍数。源码里没有“乘 2”的写法。

retained 也没有、增长也不可用时，才走 `extent_alloc_wrapper_hard()`：先拿一个
`extent_t`，再调用 hook 的 `alloc`；默认实现是 `extent_alloc_core()`，顺序为
primary dss → `mmap` → secondary dss（`src/extent.c:1209`）。`mmap` 最终落到
`pages_map()`：先乐观地按原尺寸映射，地址不对齐就 unmap，再走
`pages_map_slow()` 放大映射、裁掉多余部分（`src/pages.c:226`）。

整条链：

```text
  arena_extent_alloc_large()        arena_slab_alloc()
          |                                |
          v                                v
   extents_alloc(dirty)  <--------  extents_alloc(dirty)
          | miss                           | miss
          v                                v
   extents_alloc(muzzy)             extents_alloc(muzzy)
          | miss                           | miss
          +-------------+------------------+
                        v
              extent_alloc_wrapper()
                |                |
                v                v
   extent_alloc_retained()   extent_alloc_wrapper_hard()
     | hit: retained               |
     | miss + opt_retain           v
     v                      extent_alloc_core()
   extent_grow_retained()     |          |
     (mmap 大块再切)          v          v
                        extent_alloc_dss  extent_alloc_mmap
                                               |
                                               v
                                          pages_map() -> mmap(2)
```

`arena_slab_alloc()` 也会先试 dirty/muzzy，都 miss 才走
`arena_slab_alloc_hard()` → `extent_alloc_wrapper()`（`src/arena.c:1238`）。
所以“slab 一定从 mmap 来”是错的：空 slab 会回到 dirty 链表，下次同尺寸可直接复用。

## 5.6 合并：邻居不是链表里的，是地址算出来的

合并完全依赖地址。先看当前 extent 末尾那一页：
`extent_try_coalesce_impl()` 用 `extent_past_get()`/`extent_before_get()` 算出
邻居页地址，再拿它去 rtree 锁住邻居（`src/extent.c:1618`）。
`extent_past_get()` 是 `base + size`，`extent_before_get()` 是 `base - PAGE`
（`include/jemalloc/internal/extent_inlines.h:155`），直接作为 key 去
rtree 查邻居；查到后必须同 arena、同状态、同 `committed`
（`extent_can_coalesce()`，`src/extent.c:1560`）。满足就 `extent_merge_impl()`：
清掉两个 extent 的 rtree 边界，`a->size += b->size`，`sn` 取较小值，把 `b` 的
`extent_t` 还回 `extent_avail`（`src/extent.c:2239`）。

| 链表 | delay_coalesce | 行为 |
|---|---|---|
| dirty | true | free 时只做“最小合并”，完整合并留到 eviction |
| muzzy | false | free 时立即合并 |
| retained | false | 立即合并 |

dirty 延迟合并的理由在 `arena_new()` 的注释里：dirty extent 很可能马上被复用，
而拆分/合并成本不低（`src/arena.c:2014`）。但“最小合并”不是完全不合并：free 时
前向或后向有一个邻居能并，就并一次然后返回；decay 淘汰它时，
`extents_evict()` 会调用 `extent_try_delayed_coalesce()` 继续并
（`src/extent.c:597`）。另外，dirty 里 **≥ 16 KiB 的 extent 仍然立即完整合并**，
只有小 extent 才延迟（`src/extent.c:1716`）。

## 5.7 decay：把 RSS 的下降摊到 200 个 epoch 里

先把默认值钉死：

```c
/* include/jemalloc/internal/arena_types.h:11（节选） */
#define DIRTY_DECAY_MS_DEFAULT  ZD(10 * 1000)
#define MUZZY_DECAY_MS_DEFAULT  (0)
#define DECAY_NTICKS_PER_UPDATE 1000

/* src/arena.c:32 */
ssize_t opt_dirty_decay_ms = DIRTY_DECAY_MS_DEFAULT;
ssize_t opt_muzzy_decay_ms = MUZZY_DECAY_MS_DEFAULT;
```

所以在没有任何 `MALLOC_CONF` 的 x86_64 Linux 上，**`dirty_decay_ms = 10000`、
`muzzy_decay_ms = 0`**。`MALLOC_CONF=dirty_decay_ms:1000` 会被
`src/jemalloc.c:1244` 的 `CONF_HANDLE_SSIZE_T` 覆盖。`0` 表示每次 decay 检查都
立即全量 purge，`-1` 表示关闭 decay，这两个特殊值在 `arena_maybe_decay()` 开头
处理（`src/arena.c:718`）。

decay 不是定时器，而是**事件驱动**的：每次走到 arena 的分配/释放（tcache 未命中
或 flush）都按次数累加 per-thread ticker，攒够 1000 次才调用一次 `arena_decay()`
（`include/jemalloc/internal/arena_inlines_b.h:113`）。所以“睡 10 秒”本身不会
触发 purge；必须有后续分配/释放把 ticker 推过 1000，或者打开
`background_thread:true` 让后台线程按时间检查。

一次 decay 的窗口切成 200 个 epoch：`arena_decay_reinit()` 把 `interval` 设成
`decay_ms * 1e6 / 200` ns（`src/arena.c:665`）。`SMOOTHSTEP_NSTEPS` 是 200
（`include/jemalloc/internal/smoothstep.h:27`），所以
`dirty_decay_ms=1000` 时每个 epoch 是 5 ms，`10000` 时是 50 ms。deadline 再加一个
`[0, interval)` 的随机抖动，避免所有 arena 同一时刻 purge（`src/arena.c:529`）。

每个 epoch 把“这一轮新增多少页未 purge”存进 `backlog[200]`，最新一轮在
`backlog[199]`；允许保留的上限是：

```c
/* src/arena.c:562 */
for (i = 0; i < SMOOTHSTEP_NSTEPS; i++) {
    sum += decay->backlog[i] * h_steps[i];
}
npages_limit_backlog = (size_t)(sum >> SMOOTHSTEP_BFP);
```

`h_steps` 是 smootherstep 曲线的定点采样，`SMOOTHSTEP_BFP=24`。几个关键权重：

| backlog 位置 | 对应年龄 | `h_steps / 2^24` |
|---|---|---|
| 0 | 最老（200 个 epoch 前） | ≈ 0 |
| 99 | 100 个 epoch 前 | ≈ 0.5 |
| 199 | 最新 | 1.0 |

最新一轮产生的页按 100% 计入上限，越老的页权重越低，200 轮后归零。RSS 不是
“到点一刀切”，而是沿一条 S 曲线慢慢下降。`arena_decay_epoch_advance()` 先算 `current_npages` 和 `limit`，把 `nunpurged`
更新为二者较大值，再在 `current > limit` 时调用 `arena_decay_try_purge()`
（`src/arena.c:646`）。只有 `current_npages > npages_limit` 才真的 purge，一次最多 purge
`current - limit` 页（`src/arena.c:611`）。如果隔了很久才检查一次，`nadvance`
会跨过多个 epoch，`arena_decay_backlog_update()` 把旧记录左移或清零，只把“这一段
新增页数”记到最后一格（`src/arena.c:589`）。这就是“睡很久后第一次 decay 不一定
立刻降”的原因：第一次推进只把新增的 257 页记进最新一格，limit 仍等于 257；要等
下一个 epoch、且这一轮没有新增页，limit 才掉到 0。

真正 purge 的是 `arena_decay_stashed()`：对 dirty extent 先尝试 lazy purge；`muzzy_decay_ms != 0`
且成功就放进 muzzy 链表，否则 fall through 到 `extent_dalloc_wrapper()`
（`src/arena.c:867`）。默认 `muzzy_decay_ms=0`，dirty 直接 fall through 到 muzzy 分支，调用
`extent_dalloc_wrapper()`：decommit → forced purge → `extent_record()` 到
retained。`pages_purge_lazy()` 用 `MADV_FREE`（`src/pages.c:292`），
`pages_purge_forced()` 用 `MADV_DONTNEED`（`src/pages.c:327`）。前者只是告诉内核
“这些页可以回收”，RSS 不一定马上降；后者立即丢物理页，下次访问触发缺页清零。

RSS 与时间的权衡：

- `dirty_decay_ms` 大：命中率高、缺页少，但 RSS 高；小：RSS 降得快，但复用要重新缺页。
- `muzzy_decay_ms > 0` 多一层 lazy purge；默认 0 则 dirty 到点直接 forced purge/retained。

## 5.8 元数据自举：b0、base_block_t、base_alloc

jemalloc 不能写 `extent_t *e = malloc(sizeof(extent_t))`——`malloc` 自己就需要
extent，会递归。所以核心元数据走一条独立的 **base 分配器**：直接 `mmap` 大块虚拟
内存，在块内 bump 分配，不经过 arena。

启动时 `base_boot()` 创建全局 `b0`：`b0 = base_new(tsdn, 0,
(extent_hooks_t *)&extent_hooks_default);`（`src/base.c:512`）。`base_new()` 先
`base_block_alloc()` 映射一个块，再从块里切出 `base_t` 本身（`src/base.c:350`）。
`base_map()` 用 `extent_alloc_mmap()`，因为它还没有 arena 上下文（`src/base.c:32`）。块的最小单位是一整个 hugepage（2 MiB），块头是：

| `base_block_t` 字段 | 大小 | 含义 |
|---|---|---|
| `size` | 8 B | 整块虚拟内存大小 |
| `next` | 8 B | 下一条块 |
| `extent` | 128 B | 记录块内剩余空间 |

`sizeof(base_block_t)=144`。块内分配是“指针往上顶”：

`base_alloc_impl()` 先锁 `base->mtx`，从 `base->avail[]` 找一个够大的剩余 extent；
找不到就 `base_extent_alloc()` 映射新块，最后 `base_extent_bump_alloc()` 往上顶出
`size` 字节（`src/base.c:427`）。`base_alloc()` 返回的内存保证为零（mmap 的 demand-zero），这对 rtree 这种稀疏
数组很重要：2 MiB 的 leaf 数组只有真正写过的槽位才分配物理页。

谁用 base？

| 元数据 | 来源 |
|---|---|
| `extent_t` | `base_alloc_extent()`（`src/base.c:468`） |
| `base_t`、`arena_t` | `base_alloc()`；arena 0 用 `b0`，其他 arena 用 `base_new(ind)` |
| rtree 的 node/leaf | `base_alloc(tsdn, b0get(), ...)`（`src/rtree.c:31`） |

rtree 的 node/leaf 统一从 **b0** 分配，即使服务的是 arena 5；`b0` 是全局元数据池
（`src/rtree.c:46`）。另一部分元数据（如 tcache 指针栈）走 internal arena 分配
（`src/tcache.c:451`），不经过应用可见的 `malloc`；base 只负责不能递归的那一层。`arena_new()` 的分支是：`ind == 0` 时 `base = b0get()`，
否则 `base = base_new(tsdn, ind, extent_hooks)`（`src/arena.c:1947`）。所以 arena 0
复用启动时的 `b0`，其他 arena 各有独立的 base 块和 `extent_t` 来源。

“内部 arena 1、应用 arena 0”这个说法要拆开看：`arena_s` 的 `nthreads[2]` 用 0
表示应用分配、1 表示内部元数据分配（`include/jemalloc/internal/arena_structs_b.h:78`），
但这是每个 arena 内的**角色计数**，不是 arena 下标。arena 0 是 `a0`；第一个线程
通常绑定 0，后续线程从 1 开始挑（`src/jemalloc.c:532`），单 CPU 或 `narenas:1` 时
所有线程都用 0（`src/jemalloc.c:604`）。实测主线程 `thread.arena=0`，新起的三个
线程分别是 1、2、3。

## 5.9 large 与 huge：同一条路，不同的 arena

large 分配走 `arena_extent_alloc_large()`（`src/arena.c:438`）：先
`extents_alloc(dirty)`，再试 `extents_alloc(muzzy)`（如果启用），最后
`extent_alloc_wrapper()`（retained / mmap）。1 MiB 和 16 KiB 对象走同一段代码，
只是 `sz_large_pad` 和页数不同。

“huge”在 5.2.1 里不是另一套分配器，而是另一条 **arena 选择**规则：

- `oversize_threshold` 默认 8 MiB（`include/jemalloc/internal/arena_types.h:49`）；
- 请求 ≥ 8 MiB 且未指定 arena 时，`arena_choose_maybe_huge()` → `arena_choose_huge()` 选专用 huge arena（`include/jemalloc/internal/arena_inlines_b.h:17`、`src/arena.c:2111`）；
- huge arena 创建时把 dirty/muzzy decay 都设成 0，每次 decay 检查都立即 purge
  （`src/arena.c:2131`）。

所以 huge 只是单独占一个 arena，避免超大对象把普通 arena 的 dirty 链表撑大；
分配本身仍是 `arena_extent_alloc_large()`。什么时候绕过 extent 缓存？`new_addr != NULL`（原地扩容）只接受地址正好匹配的
extent；对齐大于页时 `extents_fit_alignment()` 逐个桶找第一个能对齐的 extent，
找不到就 mmap（`src/extent.c:406`）；extent 达到 `oversize_threshold` 时
`extent_record()` 直接 `arena_decay_extent()` 立即 purge（`src/extent.c:1726`）；
`opt_retain=false` 时 dalloc 直接 `munmap`。

## 5.10 实验：看 1 MiB 释放后的 pdirty / resident

目标：`malloc(1 MiB)`、触碰每一页、`free`，观察 `pdirty`、`pmuzzy`、`pactive`
和 `resident`。用 `MALLOC_CONF=dirty_decay_ms:1000` 把默认的 10 秒缩短到 1 秒。

```c
/* /tmp/extent_decay.c */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <jemalloc/jemalloc.h>

static void refresh(void) {
    uint64_t e = 1; size_t s = sizeof(e);
    mallctl("epoch", &e, &s, &e, s);
}

static size_t get(const char *name) {
    size_t v = 0, s = sizeof(v);
    mallctl(name, &v, &s, NULL, 0);
    return v;
}

static size_t ga(unsigned a, const char *field) {
    char name[96];
    snprintf(name, sizeof(name), "stats.arenas.%u.%s", a, field);
    return get(name);
}

static void snapshot(unsigned a, const char *tag) {
    refresh();
    printf("%-18s pactive=%3zu pdirty=%3zu pmuzzy=%3zu retained=%8zu resident=%8zu\n",
        tag, ga(a, "pactive"), ga(a, "pdirty"), ga(a, "pmuzzy"),
        get("stats.retained"), get("stats.resident"));
}

int main(void) {
    unsigned arena = 0;
    size_t sz = sizeof(arena);
    mallctl("thread.arena", &arena, &sz, NULL, 0);
    snapshot(arena, "start");
    size_t size = 1024 * 1024;
    volatile char *p = malloc(size);
    for (size_t off = 0; off < size; off += 4096) p[off] = 0x41;
    snapshot(arena, "after malloc");
    free((void *)p);
    snapshot(arena, "after free");
    sleep(2);
    snapshot(arena, "after sleep 2s");
    char decay[64];
    snprintf(decay, sizeof(decay), "arena.%u.decay", arena);
    for (int i = 1; i <= 2; i++) {
        mallctl(decay, NULL, NULL, NULL, 0);
        usleep(20000);
        char tag[32];
        snprintf(tag, sizeof(tag), "decay call #%d", i);
        snapshot(arena, tag);
    }
    return 0;
}
```

编译运行（在 `/tmp/jemalloc-5.2.1` 下）：

```bash
gcc -O2 -I include -o /tmp/extent_decay /tmp/extent_decay.c \
    -L lib -ljemalloc -Wl,-rpath,$PWD/lib
MALLOC_CONF=dirty_decay_ms:1000 /tmp/extent_decay
```

实测输出：

```text
start              pactive=  9 pdirty=  0 pmuzzy=  0 retained= 2060288 resident= 4526080
after malloc       pactive=276 pdirty=  0 pmuzzy=  0 retained=  966656 resident= 5619712
after free         pactive= 19 pdirty=257 pmuzzy=  0 retained=  966656 resident= 5619712
after sleep 2s     pactive= 19 pdirty=257 pmuzzy=  0 retained=  966656 resident= 5619712
decay call #1      pactive= 19 pdirty=257 pmuzzy=  0 retained=  966656 resident= 5619712
decay call #2      pactive= 19 pdirty=  0 pmuzzy=  0 retained= 2019328 resident= 4567040
```

逐行读：

1. `after malloc` 的 `pactive` 涨到 276，比 `after free` 的 19 多 257 页（1 MiB +
   一页）；`retained` 降到 966,656，说明这次 `malloc` **复用了 retained 链表里的旧
   extent**，没有重新 mmap。
2. `after free` 的 `pdirty=257`，`pactive` 回到 19：extent 从 active 变成 dirty，
   页还在，RSS（`resident=5,619,712`）没有降。
3. 睡 2 秒后 `pdirty` 仍是 257。decay 由事件驱动，没有新的分配/释放，ticker 不会
   走到 1000，`arena_decay()` 根本不会被调用。
4. 第一次 `arena.0.decay` 仍是 257：这一轮跨过几百个 epoch，backlog 只把“本轮新增
   257 页”记到最新一格，`limit = 257 × 1.0 = 257`，不满足 `current > limit`。
   20 ms 后再调一次，这一轮新增 0 页，`limit` 掉到 0，`pdirty` 归零；`retained`
   回到 2,019,328（+1,052,672 = 257 页），`resident` 从 5,619,712 降到 4,567,040。

如果打开后台线程，sleep 本身就够：`MALLOC_CONF=dirty_decay_ms:1000,background_thread:true`
时，同一个程序在 `after sleep 2s` 直接看到 `pdirty=0`、`resident` 回落。两种跑法
对照，正好说明“时间到了”和“事件到了”是两件事。

## 小结

1. extent 是页的连续区间，slab 和 large 对象都由它承载；16 KiB 以上全是页的整数倍，
   cache-oblivious 还会额外加一页 `sz_large_pad`。
2. `extent_t` 把 10 个字段压进 64 位 `e_bits`，实测结构体 128 B；加上 rtree 槽位，
   4 KiB slab 约 136 B（3.3%），1 MiB large 约 144 B（0.014%）。
3. 地址到元数据靠 rtree，不靠对象头；leaf 元素 8 B 同时存放 extent、szind、slab，
   `rtree_ctx` 用 16 个 L1 + 8 个 L2 leaf 缓存把常见查找压到一次比较。
4. 四种状态是 active / dirty / muzzy / retained；每个 arena 有 dirty、muzzy、
   retained 三条 `extents_t`，按页数分 200 个桶，桶内按 `sn`/地址排序，另有 LRU。
5. 分配顺序是 dirty → muzzy → retained → grow/mmap；`extent_split_interior()` 切掉
   lead/trail 并放回原链表，retained 命中时不需要 mmap。
6. 合并靠 rtree 查物理邻居；dirty 小 extent 延迟合并，≥16 KiB 的 dirty extent
   和 muzzy/retained 立即合并。
7. decay 默认 `dirty_decay_ms=10000`、`muzzy_decay_ms=0`；窗口切成 200 个 epoch，
   backlog 乘以 smootherstep 权重得到保留上限，只有 `current > limit` 才 purge。
8. 核心元数据由 base 分配器从 mmap 块里 bump 分配，`b0` 是全局起点；rtree 的
   node/leaf 也来自 `b0`，所以 jemalloc 不需要递归调用 `malloc`。

## 自测

1. `sizeof(extent_t)` 是多少？4 KiB slab 和 1 MiB large 的“extent + rtree”开销约为多少？
   （128 B；约 136 B 和 144 B。见 §5.2。）
2. 为什么 leaf 元素能压到 8 B？`RTREE_CTX_NCACHE` 和 `RTREE_CTX_NCACHE_L2` 是多少？
   （48 位指针 + 1 位 slab + 16 位 szind；16 和 8。见 §5.3。）
3. `free` 后 `pdirty` 涨了但 `resident` 没降，为什么？默认两个 decay 值是多少？
   （页还在 dirty 链表，未 purge；10000 和 0。见 §5.4、§5.7。）
4. 为什么睡过 `dirty_decay_ms` 后第一次 `arena.decay` 可能不 purge？
   （第一次推进只把新增页记入最新 backlog 格，limit 仍等于当前页数；下一个 epoch
   没有新增页时 limit 才下降。见 §5.7、§5.10。）
5. `extent_grow_retained()` 的增长因子是 2 吗？
   （不是。它沿页 size class 序列前进，2 → 2.5 → 3 → 3.5 → 4 MiB……见 §5.5。）

## 延伸

- 下一章：[第 6 章 · 一次 malloc/free 的完整路径](./06-alloc-free-path.md)：
  把 tcache、bin、extent、decay 串成一条调用链。
- 上一章：[第 4 章 · tcache](./04-tcache.md)；slab 的结构见
  [第 3 章 · arena / bin / slab](./03-arena-bin-slab.md)。
- 相关源码：`src/extent.c`（recycle/split/coalesce/wrapper）、
  `src/arena.c`（decay/链表/arena 初始化）、`src/base.c`（元数据自举）、
  `src/rtree.c`（leaf 分配）、`src/pages.c`（mmap/purge）。
- 想自己验证：把 §5.10 的程序改成 `malloc(64 * 1024)`，观察 `pdirty` 是不是
  17 页（16 页 + `sz_large_pad`）；再把 `MALLOC_CONF` 改成 `dirty_decay_ms:0`，
  看 `free` 之后 `pdirty` 是否立刻归零。
