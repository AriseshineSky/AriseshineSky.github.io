# 02 · 内存归还：jemalloc 的衰减与 glibc 的 trim

> 对照：glibc **2.44**（tag `glibc-2.44`，commit `c3a3a98`）、jemalloc **5.2.1**（tag `5.2.1`，
> commit `ea6b3e9`）、musl **master**（`ifduyue/musl` @ `7813e911`）。行号以这三个版本为准。
> 上一篇：[01-chunk-vs-group.md](./01-chunk-vs-group.md)。

`free(p)` 只回答"这块内存我还给分配器了"，不回答"物理页什么时候回到内核"。
`free` 之后，内存通常要跨过三层才变成 RSS 的下降：

```text
用户对象 free
   │
   ├─ ① 线程缓存 / slab / bin：glibc tcache、jemalloc tcache、musl group
   │      → 绝大多数小块停在这里，不产生任何系统调用
   ├─ ② arena 账本：glibc bins/top、jemalloc extent 状态机、musl active 队列
   │      → 合并、切分、延后决定"留还是还"
   └─ ③ 内核：madvise(MADV_DONTNEED/MADV_FREE) 或 munmap / brk shrink
          → 只有这一步才改变 RSS（或虚拟地址空间）
```

三个分配器在这条链上的差别，不是"谁更省内存"，而是**什么时候、以什么粒度、用哪种系统调用**
做第三步。下面逐个拆。

## 1. 先把"归还"拆成三个问题

| 问题 | 选项 | 代价 |
|---|---|---|
| **何时触发** | `free` 当场 / 时间衰减 / 显式调用 | 当场还省 RSS，但下次分配要重新向内核要页；延后还吞吐好，但 RSS 看着高 |
| **归还粒度** | 对象 / slab / extent / heap / 单个 mmap | 粒度越粗，越容易留下"零散空洞" |
| **归还手段** | `munmap` / `brk` 收缩 / `MADV_DONTNEED` / `MADV_FREE` | `munmap` 恢复要重新 `mmap`+缺页；`DONTNEED` 保留 VMA，缺页换零页；`MADV_FREE` 只打标记，RSS 暂时不动 |

最后一项是分水岭（详见 [jemalloc 笔记第 8 章](../jemalloc-notes/08-syscall-vma-fault.md)）：

- `MADV_DONTNEED`：匿名页立刻丢弃，RSS 立刻下降，下次访问重新缺页（内容归零）；
- `MADV_FREE`：页先挂着，内核在内存紧张时才回收，期间 RSS 不变，复用前要清脏；
- `munmap`：映射本身消失，虚拟地址一起还回去；`brk` 收缩只对主堆顶部的空闲区可行。

## 2. jemalloc 5.2.1：free 只是入账，归还按衰减曲线走

### 2.1 从 free 到 dirty extent

小对象（slab 内）的释放先回到 tcache；tcache 满了才刷回 arena 的 bin。**只有整个 slab 的
region 全空**，才会退役成一个 extent 交给 arena：

```c
/* src/arena.c:1695-1699 */
arena_slab_reg_dalloc(slab, slab_data, ptr);
unsigned nfree = extent_nfree_get(slab);
if (nfree == bin_info->nregs) {
    arena_dissociate_bin_slab(arena, slab, bin);
    arena_dalloc_bin_slab(tsdn, arena, slab, bin);
}
```

`arena_dalloc_bin_slab()` 会先放掉 bin 锁，再调 `arena_slab_dalloc()`（`src/arena.c:1644-1650`、
`src/arena.c:1005-1010`）。大对象则走 `large_dalloc()`（`src/large.c:360-365`）。
两条路最终都到同一个入口：

```c
/* src/arena.c:255-268（节选） */
void
arena_extents_dirty_dalloc(tsdn_t *tsdn, arena_t *arena,
    extent_hooks_t **r_extent_hooks, extent_t *extent) {
    extents_dalloc(tsdn, arena, r_extent_hooks, &arena->extents_dirty, extent);
    if (arena_dirty_decay_ms_get(arena) == 0) {
        arena_decay_dirty(tsdn, arena, false, true);   /* 0：立刻还 */
    } else {
        arena_background_thread_inactivity_check(tsdn, arena, false);
    }
}
```

默认走 `else`：**extent 只是从 `active` 变成 `dirty`**，此刻没有任何系统调用，RSS 不动。
注意 tcache 也会拖慢整 slab 退役——只要 slab 里还有对象躺在 tcache 里，`nfree` 就到不了 `nregs`。

### 2.2 四态、200 个 epoch 与平滑衰减

jemalloc 的 extent 状态机是：

```text
active ──free──▶ dirty ──decay──▶ muzzy ──decay──▶ retained（可再复用）
                   │                │                  │
                   └─ purge_lazy ───┘                  └─ purge_forced / munmap
```

默认参数只有两个数字（`include/jemalloc/internal/arena_types.h:11-12`）：

```c
#define DIRTY_DECAY_MS_DEFAULT  ZD(10 * 1000)   /* 10 秒 */
#define MUZZY_DECAY_MS_DEFAULT  (0)             /* 默认不走 muzzy 这一站 */
```

衰减不是"到 10 秒一次性清空"，而是把窗口切成 **200 个 epoch**（`include/jemalloc/internal/smoothstep.h:27`），
每个 epoch 长度是 `decay_ms / 200`（默认 50 ms，`src/arena.c:663-677`），并用一条
smoothstep 曲线限制每个 epoch 最多 purge 多少页（`src/arena.c:551-568`、`src/arena.c:646-661`）。
好处是 RSS 平滑下降、不会在某个时刻集中触发大量缺页/回收；代价是**新产生的 dirty 页
不会在当个 epoch 被清**，要等后续 epoch 的预算。

还有两个容易忽略的细节：

1. **decay 是事件驱动的，不是定时器**。每次分配/释放给 arena 记一个 tick（`arena_decay_tick()`），
   攒够 `DECAY_NTICKS_PER_UPDATE = 1000` 次才检查一次时钟（`include/jemalloc/internal/arena_inlines_b.h:113-136`）。
   后台线程默认关闭；不分配、不释放的进程即使过了 10 秒，RSS 也可能一直不动。
2. `decay_ms = 0` 表示"创建即全清"，`decay_ms = -1` 表示永不衰减（`src/arena.c:714-727`）。

### 2.3 到期之后用哪种系统调用

真正执行 purge 的是 `arena_decay_stashed()`（`src/arena.c:843-906`）。默认 `muzzy_decay_ms = 0`，
所以 `dirty` 分支不会走 lazy purge，而是直接落到 `extent_dalloc_wrapper()`：

```c
/* src/arena.c:867-881（节选） */
case extent_state_dirty:
    if (!all && muzzy_decay_ms != 0 &&
        !extent_purge_lazy_wrapper(tsdn, arena, r_extent_hooks,
        extent, 0, extent_size_get(extent))) {
        extents_dalloc(tsdn, arena, r_extent_hooks,
            &arena->extents_muzzy, extent);
        break;
    }
    /* Fall through. */
case extent_state_muzzy:
    extent_dalloc_wrapper(tsdn, arena, r_extent_hooks, extent);
    break;
```

`extent_dalloc_wrapper()` 的优先级是（`src/extent.c:1807-1861`）：
先尝试 `dalloc`（即 `munmap`，但 `retain=true` 时默认失败）→ 再尝试 decommit（Linux
overcommit 下失败）→ 再 `purge_forced`（`MADV_DONTNEED`）→ 记入 `extents_retained`。

两个 Linux 上的关键落点：

- `pages_purge_forced()` 用 `MADV_DONTNEED`（`src/pages.c:327-343`），所以 **RSS 会在衰减到期后下降**；
  `pages_purge_lazy()` 优先用 `MADV_FREE`（`src/pages.c:292-324`），它只把页变成 muzzy，RSS 不会立刻掉；
- 64 位 Linux 的 `opt_retain` 默认是 true（`src/extent_mmap.c:11-16`、`doc/jemalloc.xml.in:953-977`）。
  因此默认情况下**地址空间留在 retained 里复用，物理页由 `MADV_DONTNEED` 丢掉**；
  只有 `retain:false` 才会把这些 extent 直接 `munmap`。

想立刻归还，用 mallctl `arena.<i>.purge`，或启动时设 `MALLOC_CONF=dirty_decay_ms:0`；
`malloc_trim(0)` 对 jemalloc 无效——它链接到的是 glibc 的实现，看不到 jemalloc 的 arena。

## 3. glibc 2.44：只有三处会真的还

glibc 的默认策略更简单粗暴：**小块全部攒着，只有 `mmap` 块和堆顶能自动还**。

### 3.1 `mmap` 出来的大块：free 即 `munmap`

请求体量超过 `mp_.mmap_threshold`（默认 128 KiB，`malloc/malloc.c:790-802`）时，
`_int_malloc` 走 `sysmalloc`/`mmap`；释放时 `__libc_free` 认到 `IS_MMAPPED`，直接走
`munmap_chunk()`（`malloc/malloc.c:2626-2650`、`malloc/malloc.c:4062-4097`）。

这里有个动态阈值：释放一个大于当前阈值的 mmap 块时（且不超过
`DEFAULT_MMAP_THRESHOLD_MAX`，64 位上是 32 MiB），glibc 会把 `mmap_threshold` 调到该块大小，
并把 `trim_threshold` 设成它的两倍（`malloc/malloc.c:4084-4092`）。所以同一尺寸的大块
第二次分配可能就不再走 `mmap`，而是从堆里切——这也是为什么"大块 free 后 RSS 马上下跌"
只在第一次出现。

### 3.2 堆内块：先进 tcache/bins，只有 top 能自动收缩

`__libc_free()` 先看尺寸是否落在 tcache 范围（`malloc/malloc.c:3136-3186`）：

- 命中 tcache：`tcache_put()` 直接塞回线程私有链表，**不合并、不碰锁、不产生系统调用**；
  2.44 默认每档 16 个（`malloc/malloc.c:309`）；
- tcache 满了才走 `_int_free_chunk()` → `_int_free_merge_chunk()`，合并后放进 bins 或 top。

回收堆顶要满足两个门槛（`malloc/malloc.c:4225-4253`、`malloc/malloc.c:1534`）：

```c
if (size >= ATTEMPT_TRIMMING_THRESHOLD) {     /* 64 KiB */
    if (av == &main_arena) {
        if (chunksize(av->top) >= mp_.trim_threshold)  /* 默认 128 KiB */
            systrim(mp_.top_pad, av);                  /* brk 收缩 */
    } else {
        heap_trim(heap_for_ptr(top(av)), mp_.top_pad);
    }
}
```

主 arena 靠 `systrim()` 调 `sbrk(-extra)` 缩 `brk`（`malloc/malloc.c:2561-2618`）；非主 arena
的 `heap_trim()` 会尝试把整个空 heap `munmap`，否则用 `shrink_heap()` 对本 arena 的
`MADV_DONTNEED`（`malloc/arena.c:476-501`、`malloc/arena.c:506-578`）。

**堆中间的空洞**既不在 top，也不在 mmap 区：glibc 不会主动扫描它们，只能等显式 trim。

### 3.3 `malloc_trim()`：手动扫 bins，逐页 `MADV_DONTNEED`

`malloc_trim(pad)` 会锁住所有 arena，对每个 arena 调 `mtrim()`（`malloc/malloc.c:4451-4503`）：

- 遍历 bins 中足够大的空闲 chunk（页大小以上；小 bin 和 fastbin 不在此列），
  把 chunk 内完整的页对齐区间用 **`madvise(MADV_DONTNEED)`** 丢掉（`malloc/malloc.c:4489`）；
- 只对主 arena 再调一次 `systrim()` 缩 `brk`；
- 不处理 `tcache` 和 `fastbin` 里的块——所以小对象多的进程，`malloc_trim` 未必能还多少。

注意：`malloc_trim` 是 glibc 专有接口。jemalloc 下它由 glibc 的实现执行，扫不到 jemalloc
的 arena，返回 0；跨分配器不要去依赖它。

## 4. musl mallocng：没有延迟，但粒度是整组

musl 没有 tcache，释放的快速路径是原子的位图更新：

```c
/* src/malloc/mallocng/free.c:129-141（节选） */
for (;;) {
    uint32_t freed = g->freed_mask;
    uint32_t avail = g->avail_mask;
    uint32_t mask = freed | avail;
    assert(!(mask&self));
    if (!freed || mask+self==all) break;
    if (!MT)
        g->freed_mask = freed+self;
    else if (a_cas(&g->freed_mask, freed, freed+self)!=freed)
        continue;
    return;
}
```

只有组全空（并且通过 `okay_to_free()` 的判断）才会进入慢路径 `nontrivial_free()`
（`src/malloc/mallocng/free.c:72-99`）→ `free_group()`（`src/malloc/mallocng/free.c:14-36`）：

- 独立 `mmap` 的组（`g->maplen` 非 0）：带上地址和长度返回，解锁后 `munmap()`；
- 其他组：把自己作为父组的一个槽位还回去，递归触发父组检查；
- `okay_to_free()` 会故意保留"bouncing size class 的最后一个组"（`src/malloc/mallocng/free.c:38-70`），
  避免同一尺寸反复 mmap/munmap 抖动。

块内整页的 `madvise(MADV_FREE)` 代码存在（`src/malloc/mallocng/free.c:117-127`），但
`USE_MADV_FREE` 在 `glue.h` 里硬编码为 0（`src/malloc/mallocng/glue.h:27`），Linux 上实际
只走整组 `munmap`。大块阈值是 `MMAP_THRESHOLD = 131052`（`src/malloc/mallocng/meta.h:12`），
走 `src/malloc/mallocng/malloc.c:308-333` 的独立 mmap 路径。musl 没有 `malloc_trim()` 接口。

## 5. 三种实现对照

| 维度 | glibc 2.44（ptmalloc2） | musl（mallocng） | jemalloc 5.2.1 |
|---|---|---|---|
| 小块 free 后停在哪 | tcache（默认 16 个/档）→ bins | group 位图（无 tcache） | tcache → slab/bin |
| 自动归还触发 | 仅 `mmap` 块、top/heap 收缩 | 组全空且 `okay_to_free()` 时收 | `dirty` 衰减到期 |
| 小块归还粒度 | 堆顶以页为单位；中间空洞要 trim | 整组（`munmap`）或父组槽位 | extent（页的连续区间） |
| 默认延迟 | 无（但大部分块根本不自动还） | 无（组空即可） | `dirty_decay_ms=10000`，200 个 epoch 平滑 |
| 系统调用手段 | `munmap`；`madvise(MADV_DONTNEED)`；`brk` 收缩 | `munmap` | 默认 `MADV_DONTNEED`（保留地址空间）；`muzzy>0` 先 `MADV_FREE`；`retain:false` 才 `munmap` |
| 手动归还接口 | `malloc_trim(0)` | 无 | `mallctl("arena.<i>.purge")` |
| 主要调参 | `M_MMAP_THRESHOLD`、`M_TRIM_THRESHOLD`（mallopt）；tcache 相关 tunable | 编译期常量 | `dirty_decay_ms`、`muzzy_decay_ms`、`retain`、`background_thread` |
| RSS 典型曲线 | free 后平台期；trim 后断崖式下降 | 空组后阶梯下降 | 10 秒内平滑下降（有 allocator 活动时） |

一句话概括：

- **glibc**：能自动还的面很窄（`mmap` + 堆顶），剩下的靠 `malloc_trim` 手动扫；优点是默认行为简单、`malloc_trim` 可控，缺点是多线程 + 小对象下空洞多；
- **musl**：没有缓存层的时间延迟，组空即 `munmap`，代价是整组粒度和无手动调节旋钮；
- **jemalloc**：用一套统一的 extent 状态机覆盖大小对象，把还内存摊成平滑衰减；代价是默认 10 秒窗口 + 事件驱动，RSS 不会"立刻"掉。

## 6. 实测：400 MiB 全部 free 之后

实验代码已在本系列仓库里，这里用同一段程序跑三种方式（Linux 6.18 / glibc 2.44 / jemalloc 5.2.1）：

```bash
gcc -O2 -o /tmp/e11 jemalloc-notes/experiments/e11_trim.c

/tmp/e11                                                        # glibc
LD_PRELOAD=/tmp/jemalloc521/lib/libjemalloc.so /tmp/e11         # jemalloc 默认
LD_PRELOAD=/tmp/jemalloc521/lib/libjemalloc.so \
  MALLOC_CONF=dirty_decay_ms:0 /tmp/e11                         # jemalloc 立刻衰减
```

```console
# glibc 2.44
allocated 400 MiB : RSS=411444 kB
all freed         : RSS=411772 kB       # 一块都不还
malloc_trim(0)    : 1
after trim        : RSS=2076 kB         # 一次 madvise 全还

# jemalloc 5.2.1 默认（dirty_decay_ms=10000）
allocated 400 MiB : RSS=439464 kB
all freed         : RSS=127240 kB       # 衰减已吃掉一部分，剩下的还在 dirty
malloc_trim(0)    : 0                   # 不是 jemalloc 的接口
after trim        : RSS=127240 kB

# jemalloc 5.2.1, dirty_decay_ms=0
allocated 400 MiB : RSS=439264 kB
all freed         : RSS=4692 kB         # free 时当场衰减
```

另做一个小验证：在 jemalloc 默认配置下 `free` 完所有块后 `sleep(12)`，RSS 保持
129836 → 129900 kB 不降——因为**没有新的分配/释放事件去触发 decay tick，而且后台线程默认关闭**。
线上进程持续有流量时这一点不明显；但一个空闲进程 `free` 完内存后 RSS 长期不降，
不一定是泄漏，可能只是衰减还没被事件推着走（可开 `background_thread` 或设短 decay）。

## 7. 排错时怎么用

1. **先分清楚是哪一层没还**：`mmap` 块看 `smaps` 里的 `VmFlags`/大小，堆看 `sbrk` 与 `malloc_info`；jemalloc 看 `stats.allocated` vs `stats.resident` / `stats.retained`。
2. **`free` 后 RSS 不降**：glibc 先看是否在 top 之外（`malloc_info` 的 bins），jemalloc 先看 `dirty_decay_ms` 与是否有 allocator 活动。
3. **`malloc_trim(0)` 无效**：先确认进程真的在用 glibc malloc，而不是 `LD_PRELOAD` 了 jemalloc/tcmalloc。
4. **想立刻看到 RSS 下降**：glibc 用 `malloc_trim(0)`（注意 tcache/fastbin 不参与）；jemalloc 用 `mallctl("arena.<i>.purge")` 或把 `dirty_decay_ms` 设为 0；musl 只能等组空。
5. **不要把 `MADV_FREE` 的"RSS 没掉"当成泄漏**：它的页还在进程账上，只是内核可以更快回收。

## 8. 自测

1. jemalloc 默认下，`malloc(64)` 释放后为什么既不在 tcache 里"立刻还"，也不一定整 slab 退役？
2. `MADV_DONTNEED`、`MADV_FREE` 和 `munmap` 对 RSS、虚拟地址空间、下次访问缺页各有什么影响？
3. 为什么 glibc 释放一个 200 KiB 的 `mmap` 块后，下一次同尺寸分配可能不再走 `mmap`？
4. `malloc_trim(0)` 为什么对一个小对象很多的进程效果有限？它没有扫描哪些结构？
5. 一个空闲进程用 jemalloc 跑完一批任务并全部 `free`，RSS 十分钟不降；怎么区分"衰减没触发"和"泄漏"？

<!-- source-index:begin -->

## 源码索引

对照版本：[`glibc@glibc-2.44`](https://sourceware.org/git/?p=glibc.git;a=shortlog;h=refs/tags/glibc-2.44)（tag `glibc-2.44`，commit `c3a3a98`）、[`jemalloc@5.2.1`](https://github.com/jemalloc/jemalloc/tree/ea6b3e973b477b8061e0076bb257dbd7f3faa756)（tag `5.2.1`，commit `ea6b3e9`）、[`musl@7813e911`](https://github.com/ifduyue/musl/tree/7813e9119eb5fe681b6750b8a033a0490bca0941)（`ifduyue/musl` master）。正文里的 `file:line` 均以这三个版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 仓库 | 文件 | 位置 | 源码 |
| --- | --- | --- | --- |
| glibc | `malloc/malloc.c` | L309 | [查看](https://sourceware.org/git/?p=glibc.git;a=blob;f=malloc/malloc.c;hb=c3a3a9808ad3ab4a3336836833f83288b672ccbf#l309) |
| glibc | `malloc/malloc.c` | L748-L749 | [查看](https://sourceware.org/git/?p=glibc.git;a=blob;f=malloc/malloc.c;hb=c3a3a9808ad3ab4a3336836833f83288b672ccbf#l748) |
| glibc | `malloc/malloc.c` | L790-L802 | [查看](https://sourceware.org/git/?p=glibc.git;a=blob;f=malloc/malloc.c;hb=c3a3a9808ad3ab4a3336836833f83288b672ccbf#l790) |
| glibc | `malloc/malloc.c` | L1534 | [查看](https://sourceware.org/git/?p=glibc.git;a=blob;f=malloc/malloc.c;hb=c3a3a9808ad3ab4a3336836833f83288b672ccbf#l1534) |
| glibc | `malloc/malloc.c` | L2561-L2618 | [查看](https://sourceware.org/git/?p=glibc.git;a=blob;f=malloc/malloc.c;hb=c3a3a9808ad3ab4a3336836833f83288b672ccbf#l2561) |
| glibc | `malloc/malloc.c` | L2626-L2650 | [查看](https://sourceware.org/git/?p=glibc.git;a=blob;f=malloc/malloc.c;hb=c3a3a9808ad3ab4a3336836833f83288b672ccbf#l2626) |
| glibc | `malloc/malloc.c` | L3136-L3186 | [查看](https://sourceware.org/git/?p=glibc.git;a=blob;f=malloc/malloc.c;hb=c3a3a9808ad3ab4a3336836833f83288b672ccbf#l3136) |
| glibc | `malloc/malloc.c` | L4062-L4097 | [查看](https://sourceware.org/git/?p=glibc.git;a=blob;f=malloc/malloc.c;hb=c3a3a9808ad3ab4a3336836833f83288b672ccbf#l4062) |
| glibc | `malloc/malloc.c` | L4084-L4092 | [查看](https://sourceware.org/git/?p=glibc.git;a=blob;f=malloc/malloc.c;hb=c3a3a9808ad3ab4a3336836833f83288b672ccbf#l4084) |
| glibc | `malloc/malloc.c` | L4225-L4253 | [查看](https://sourceware.org/git/?p=glibc.git;a=blob;f=malloc/malloc.c;hb=c3a3a9808ad3ab4a3336836833f83288b672ccbf#l4225) |
| glibc | `malloc/malloc.c` | L4451-L4503 | [查看](https://sourceware.org/git/?p=glibc.git;a=blob;f=malloc/malloc.c;hb=c3a3a9808ad3ab4a3336836833f83288b672ccbf#l4451) |
| glibc | `malloc/malloc.c` | L4489 | [查看](https://sourceware.org/git/?p=glibc.git;a=blob;f=malloc/malloc.c;hb=c3a3a9808ad3ab4a3336836833f83288b672ccbf#l4489) |
| glibc | `malloc/arena.c` | L476-L501 | [查看](https://sourceware.org/git/?p=glibc.git;a=blob;f=malloc/arena.c;hb=c3a3a9808ad3ab4a3336836833f83288b672ccbf#l476) |
| glibc | `malloc/arena.c` | L506-L578 | [查看](https://sourceware.org/git/?p=glibc.git;a=blob;f=malloc/arena.c;hb=c3a3a9808ad3ab4a3336836833f83288b672ccbf#l506) |
| jemalloc | `include/jemalloc/internal/arena_types.h` | L14 | [查看](https://github.com/jemalloc/jemalloc/blob/ea6b3e973b477b8061e0076bb257dbd7f3faa756/include/jemalloc/internal/arena_types.h#L14) |
| jemalloc | `include/jemalloc/internal/arena_types.h` | L11-L12 | [查看](https://github.com/jemalloc/jemalloc/blob/ea6b3e973b477b8061e0076bb257dbd7f3faa756/include/jemalloc/internal/arena_types.h#L11-L12) |
| jemalloc | `include/jemalloc/internal/arena_inlines_b.h` | L113-L136 | [查看](https://github.com/jemalloc/jemalloc/blob/ea6b3e973b477b8061e0076bb257dbd7f3faa756/include/jemalloc/internal/arena_inlines_b.h#L113-L136) |
| jemalloc | `include/jemalloc/internal/smoothstep.h` | L27 | [查看](https://github.com/jemalloc/jemalloc/blob/ea6b3e973b477b8061e0076bb257dbd7f3faa756/include/jemalloc/internal/smoothstep.h#L27) |
| jemalloc | `src/arena.c` | L255-L268 | [查看](https://github.com/jemalloc/jemalloc/blob/ea6b3e973b477b8061e0076bb257dbd7f3faa756/src/arena.c#L255-L268) |
| jemalloc | `src/arena.c` | L551-L568 | [查看](https://github.com/jemalloc/jemalloc/blob/ea6b3e973b477b8061e0076bb257dbd7f3faa756/src/arena.c#L551-L568) |
| jemalloc | `src/arena.c` | L646-L661 | [查看](https://github.com/jemalloc/jemalloc/blob/ea6b3e973b477b8061e0076bb257dbd7f3faa756/src/arena.c#L646-L661) |
| jemalloc | `src/arena.c` | L663-L677 | [查看](https://github.com/jemalloc/jemalloc/blob/ea6b3e973b477b8061e0076bb257dbd7f3faa756/src/arena.c#L663-L677) |
| jemalloc | `src/arena.c` | L714-L727 | [查看](https://github.com/jemalloc/jemalloc/blob/ea6b3e973b477b8061e0076bb257dbd7f3faa756/src/arena.c#L714-L727) |
| jemalloc | `src/arena.c` | L843-L906 | [查看](https://github.com/jemalloc/jemalloc/blob/ea6b3e973b477b8061e0076bb257dbd7f3faa756/src/arena.c#L843-L906) |
| jemalloc | `src/arena.c` | L867-L881 | [查看](https://github.com/jemalloc/jemalloc/blob/ea6b3e973b477b8061e0076bb257dbd7f3faa756/src/arena.c#L867-L881) |
| jemalloc | `src/arena.c` | L1005-L1010 | [查看](https://github.com/jemalloc/jemalloc/blob/ea6b3e973b477b8061e0076bb257dbd7f3faa756/src/arena.c#L1005-L1010) |
| jemalloc | `src/arena.c` | L1644-L1650 | [查看](https://github.com/jemalloc/jemalloc/blob/ea6b3e973b477b8061e0076bb257dbd7f3faa756/src/arena.c#L1644-L1650) |
| jemalloc | `src/arena.c` | L1695-L1699 | [查看](https://github.com/jemalloc/jemalloc/blob/ea6b3e973b477b8061e0076bb257dbd7f3faa756/src/arena.c#L1695-L1699) |
| jemalloc | `src/large.c` | L360-L365 | [查看](https://github.com/jemalloc/jemalloc/blob/ea6b3e973b477b8061e0076bb257dbd7f3faa756/src/large.c#L360-L365) |
| jemalloc | `src/extent.c` | L1807-L1861 | [查看](https://github.com/jemalloc/jemalloc/blob/ea6b3e973b477b8061e0076bb257dbd7f3faa756/src/extent.c#L1807-L1861) |
| jemalloc | `src/extent_mmap.c` | L11-L16 | [查看](https://github.com/jemalloc/jemalloc/blob/ea6b3e973b477b8061e0076bb257dbd7f3faa756/src/extent_mmap.c#L11-L16) |
| jemalloc | `src/pages.c` | L292-L324 | [查看](https://github.com/jemalloc/jemalloc/blob/ea6b3e973b477b8061e0076bb257dbd7f3faa756/src/pages.c#L292-L324) |
| jemalloc | `src/pages.c` | L327-L343 | [查看](https://github.com/jemalloc/jemalloc/blob/ea6b3e973b477b8061e0076bb257dbd7f3faa756/src/pages.c#L327-L343) |
| jemalloc | `doc/jemalloc.xml.in` | L953-L977 | [查看](https://github.com/jemalloc/jemalloc/blob/ea6b3e973b477b8061e0076bb257dbd7f3faa756/doc/jemalloc.xml.in#L953-L977) |
| musl | `src/malloc/mallocng/free.c` | L14-L36 | [查看](https://github.com/ifduyue/musl/blob/7813e9119eb5fe681b6750b8a033a0490bca0941/src/malloc/mallocng/free.c#L14-L36) |
| musl | `src/malloc/mallocng/free.c` | L38-L70 | [查看](https://github.com/ifduyue/musl/blob/7813e9119eb5fe681b6750b8a033a0490bca0941/src/malloc/mallocng/free.c#L38-L70) |
| musl | `src/malloc/mallocng/free.c` | L72-L99 | [查看](https://github.com/ifduyue/musl/blob/7813e9119eb5fe681b6750b8a033a0490bca0941/src/malloc/mallocng/free.c#L72-L99) |
| musl | `src/malloc/mallocng/free.c` | L117-L127 | [查看](https://github.com/ifduyue/musl/blob/7813e9119eb5fe681b6750b8a033a0490bca0941/src/malloc/mallocng/free.c#L117-L127) |
| musl | `src/malloc/mallocng/free.c` | L129-L141 | [查看](https://github.com/ifduyue/musl/blob/7813e9119eb5fe681b6750b8a033a0490bca0941/src/malloc/mallocng/free.c#L129-L141) |
| musl | `src/malloc/mallocng/glue.h` | L27 | [查看](https://github.com/ifduyue/musl/blob/7813e9119eb5fe681b6750b8a033a0490bca0941/src/malloc/mallocng/glue.h#L27) |
| musl | `src/malloc/mallocng/meta.h` | L12 | [查看](https://github.com/ifduyue/musl/blob/7813e9119eb5fe681b6750b8a033a0490bca0941/src/malloc/mallocng/meta.h#L12) |
| musl | `src/malloc/mallocng/malloc.c` | L308-L333 | [查看](https://github.com/ifduyue/musl/blob/7813e9119eb5fe681b6750b8a033a0490bca0941/src/malloc/mallocng/malloc.c#L308-L333) |

<!-- source-index:end -->
