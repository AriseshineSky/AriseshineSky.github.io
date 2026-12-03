# 第 4 章 · 线程缓存 tcache：把 bin 锁从快路径上拿掉

> 对照源码：**jemalloc 5.2.1**（commit `ea6b3e9`）。文中 `src/tcache.c:41` 形式的行号均以该版本为准。
> 系列导航：[jemalloc 源码笔记](./README.md)。上一章：[第 3 章 · arena / bin / slab](./03-arena-bin-slab.md)。

## 本章要回答的问题

1. 第 3 章里每次 malloc/free 都要锁一次 arena bin，这把锁到底贵在哪？
2. tcache 里的 `cache_bin_t` 为什么是一个向低地址生长的栈，而不是队列？
3. 一个 bin 缓存多少个对象？`20`、`200`、`nregs << 1` 这些数字从哪来？
4. 缓存空了怎么填、满了怎么倒？`lg_fill_div` 为什么能自动适应工作集？
5. 增量 GC 一次处理几个 bin、`low_water` 的负值代表什么？线程退出会泄漏吗？

## 读完你会知道

- tcache 快路径与 arena bin 慢路径的成本差，以及每个线程为此付出的内存；
- `tcache_t` / `cache_bin_t` 的字段布局，和 LIFO 栈"向下存、向上取"的原因；
- `ncached_max` 的完整计算规则，以及 64 B bin 的具体数字；
- fill / flush 的整数运算、`lg_fill_div` 的上下界和一次完整的 GC 事件；
- 线程生命周期中 tcache 的建立、迁移、销毁路径，以及显式 tcache 的用法。

## 4.1 先算账：bin 锁是快路径上的固定税

第 3 章的主线是：`malloc(64)` 找到 bin 4，锁住 `bin->lock`，从 `slabcur` 的
bitmap 里找一个空闲 region，解锁；`free(ptr)` 反过来查 rtree、锁 bin、清 bitmap。
分配本身只是"置位 + 返回地址"，但锁是原子读改写，还要考虑 cacheline 在核心之间
弹跳；多线程同尺寸分配时，这把锁就是串行点。

tcache 的思路很直接：**每个线程在自己线程里留一小撮已经分配好的 region**。
分配时从本地栈弹一个，释放时压回去；只有本地栈空了或满了，才去碰 arena bin。
这样绝大多数 malloc/free 不执行任何原子锁操作。

代价是内存。一个线程即使只用一个 64 B 的 bin，也要为所有 bin 预留指针栈：

| 项目 | 默认 64 位 Linux 实测 | 说明 |
|---|---|---|
| `tcache_t` 结构体 | 5704 B | 内嵌在 TSD 里，包含 232 个 `cache_bin_t` |
| 指针槽位 `stack_nelms` | 3096 × 8 = 24768 B | 36 个 small bin + 5 个 large bin 的逻辑槽位 |
| `avail` 数组实际申请 | 28672 B | `sz_sa2u(24768, CACHELINE)` 取整到 28672 的 size class |
| 合计 | 34376 B ≈ 33.6 KiB / 线程 | 还没算 TSD 其他字段和 cacheline 对齐 |

tcache 用每线程约 34 KiB 的常驻内存，换掉快路径上的锁。这个上限可以用
`opt.lg_tcache_max` 和 `TCACHE_NSLOTS_SMALL_MAX` 调小，后文会讲。

## 4.2 数据结构：tcache_t 和向下生长的 cache_bin_t

`tcache_t` 把热字段放在最前面，`bins_large` 放到最后，因为大对象缓存不一定用得上。

```c
/* include/jemalloc/internal/tcache_structs.h:13（节选） */
struct tcache_s {
    uint64_t    prof_accumbytes;   /* Cleared after arena_prof_accum(). */
    ticker_t    gc_ticker;         /* Drives incremental GC. */
    cache_bin_t bins_small[SC_NBINS];
    /* ... link / tsd_link / in_hook / cache_bin_array_descriptor ... */
    arena_t     *arena;            /* The arena this tcache is associated with. */
    szind_t     next_gc_bin;       /* Next bin to GC. */
    uint8_t     lg_fill_div[SC_NBINS];  /* fill = ncached_max >> lg_fill_div */
    cache_bin_t bins_large[SC_NSIZES-SC_NBINS];
};
```

`bins_large` 有 196 个元素，但默认只有前 5 个（16 KiB 到 32 KiB）会被用到；
`tcache_init()` 也只初始化 `nhbins - SC_NBINS` 个。这样结构体大小固定，
不常用的尾部也不容易被碰进内存。

每个 bin 的控制块只有 24 字节（x86_64）：

```c
/* include/jemalloc/internal/cache_bin.h:44（节选） */
struct cache_bin_s {
    cache_bin_sz_t low_water;   /* Min # cached since last GC; 可为 -1 */
    cache_bin_sz_t ncached;     /* # of cached objects */
    cache_bin_stats_t tstats;   /* 和 ncached 放近，少一次 write-back */
    /* avail 指向栈顶之后；槽位是 avail[-ncached..-1] */
    void **avail;
};
```

`avail` 不指向栈顶元素，而是指向"栈顶再往上一个槽"。空栈时 `ncached == 0`，
不需要特殊判断；`avail[-1]` 就是第一个可用槽。

```
低地址                                                          高地址
+----------+----------+----------+----------+----------+----------+
|   ...    | 最新放入 |          |          | 最早放入 | 未使用   |
+----------+----------+----------+----------+----------+----------+
              ^                     ^          ^          ^
          avail-3               avail-2    avail-1      avail
          ncached=3，下一次分配取 avail-3

ncached=N 时：avail[-N] .. avail[-1] 全部有效；每压入一个，ncached+1，写 avail[-ncached]；
每弹出一个，ncached-1，读 avail[-ncached-1]。
```

为什么是 LIFO？刚释放的对象大概率还在 L1/L2，马上再分配它最划算。更细的一层是源码
注释里的 **adjacent cacheline prefetch**：硬件预取器喜欢连续上升的地址访问。栈虽然向
低地址压入，但**消费时 `ncached` 递减，读取地址逐个升高**（`avail-64`、`avail-63`、
……），正好顺着预取方向走。

## 4.3 快路径：一个 unlikely 分支搞定弹出和压入

`cache_bin_alloc_easy()` 把"缓存已空"和"跌破低水位"合并成一个判断
（下面只保留主干）：

```c
/* include/jemalloc/internal/cache_bin.h:88（节选） */
cache_bin_alloc_easy(cache_bin_t *bin, bool *success) {
    bin->ncached--;
    /* 一次分支同时检查 ncached == 0 和 ncached < low_water */
    if (unlikely(bin->ncached <= bin->low_water)) {
        bin->low_water = bin->ncached;
        if (bin->ncached == -1) {
            bin->ncached = 0;      /* 把 -1 修正回 0 */
            *success = false;      /* 交给 hard path 去 fill */
            return NULL;
        }
    }
    *success = true;
    return *(bin->avail - (bin->ncached + 1));
}
```

设 `ncached = 3`、`low_water = 1`：`ncached--` 变成 2，`2 <= 1` 不成立，
返回 `avail[-3]`，即最后压入的那个（LIFO）。再设 `ncached = 1`、`low_water = 1`：
`ncached--` 变成 0，`0 <= 1` 成立，`low_water = 0`；不是 -1，继续，返回 `avail[-1]`。
只有从 0 减到 -1 时才失败：把 `low_water` 记成 -1，把 `ncached` 修正回 0，
调用者看到 `success == false` 就去 fill。

负值不是"还有 -1 个对象"，而是"这个 bin 自上次 GC 以来被掏空过"的标记，
GC 会据此把填充量调大。注意返回的是 `success` 而不是判断 `ret == NULL`：
栈里永远不会存 NULL，但编译器不知道；提前比较 `ret` 会迫使 CPU 等 `avail`
所在 cacheline 到达，造成流水线停顿。

释放路径更短：

```c
/* include/jemalloc/internal/cache_bin.h:120（节选） */
cache_bin_dalloc_easy(cache_bin_t *bin, cache_bin_info_t *bin_info, void *ptr) {
    if (unlikely(bin->ncached == bin_info->ncached_max)) {
        return false;                  /* 满了，交给 flush */
    }
    bin->ncached++;
    *(bin->avail - bin->ncached) = ptr;
    return true;
}
```

`ncached == ncached_max` 时返回 false，调用者先 flush 掉一半，再重试一次：

```c
/* include/jemalloc/internal/tcache_inlines.h:178 */
if (unlikely(!cache_bin_dalloc_easy(bin, bin_info, ptr))) {
    tcache_bin_flush_small(tsd, tcache, bin, binind,
        (bin_info->ncached_max >> 1));   /* 保留一半，倒掉一半 */
    bool ret = cache_bin_dalloc_easy(bin, bin_info, ptr);
    assert(ret);
}
tcache_event(tsd, tcache);
```

分配 miss 时调用 `tcache_alloc_small_hard()`：它先让 `arena_tcache_fill_small()`
批量填一批 region，再重试 `cache_bin_alloc_easy()`（`src/tcache.c:89`）。
`tcache_alloc_small()` 的骨架因此是：

```c
/* include/jemalloc/internal/tcache_inlines.h:51（节选） */
ret = cache_bin_alloc_easy(bin, &tcache_success);
if (unlikely(!tcache_success)) {
    arena = arena_choose(tsd, arena);
    ret = tcache_alloc_small_hard(tsd_tsdn(tsd), arena, tcache,
        bin, binind, &tcache_hard_success);   /* 先 choose arena，再 fill + 重试 */
    if (tcache_hard_success == false) return NULL;
}
/* ... zero / junk / stats ... */
tcache_event(tsd, tcache);
return ret;
```

large bin（16 KiB 以上到 `tcache_maxclass`）共用同一套 `cache_bin_t`，但 fill 策略不同：
miss 时只调用 `large_malloc()` 拿一个对象，不批量预取，因为大对象"造一个不用"太贵
（`include/jemalloc/internal/tcache_inlines.h:114`）。

## 4.4 一个 bin 缓存多少：ncached_max 的三条规则

上限在 `tcache_boot()` 里一次算好，存进全局只读的 `tcache_bin_info[]`：

```c
/* src/tcache.c:757（节选） */
for (i = 0; i < SC_NBINS; i++) {
    if ((bin_infos[i].nregs << 1) <= TCACHE_NSLOTS_SMALL_MIN) {
        tcache_bin_info[i].ncached_max = TCACHE_NSLOTS_SMALL_MIN;
    } else if ((bin_infos[i].nregs << 1) <= TCACHE_NSLOTS_SMALL_MAX) {
        tcache_bin_info[i].ncached_max = (bin_infos[i].nregs << 1);
    } else {
        tcache_bin_info[i].ncached_max = TCACHE_NSLOTS_SMALL_MAX;
    }
    stack_nelms += tcache_bin_info[i].ncached_max;
}
/* i >= SC_NBINS 的 large bin 统一赋 TCACHE_NSLOTS_LARGE (20) */
```

一句话：**small bin 取 `2 * nregs`，再夹在 `[MIN, MAX]` 之间；large bin 固定 20。**
`nregs` 是第 3 章 slab 布局里的"一个 slab 能切出多少 region"。

| 常量 | 5.2.1 实际值 | 位置 |
|---|---|---|
| `TCACHE_NSLOTS_SMALL_MIN` | 20 | `include/jemalloc/internal/tcache_types.h:22` |
| `TCACHE_NSLOTS_SMALL_MAX` | 200 | `include/jemalloc/internal/tcache_types.h:31` |
| `TCACHE_NSLOTS_LARGE` | 20 | `include/jemalloc/internal/tcache_types.h:34` |
| `LG_TCACHE_MAXCLASS_DEFAULT` | 15 | `include/jemalloc/internal/tcache_types.h:37` |
| `tcache_maxclass` | `1<<15` = 32768 | `src/tcache.c:739` |
| `nhbins` | `sz_size2index(32768)+1` = 41 | `src/tcache.c:747` |
| `TCACHE_GC_SWEEP` / `TCACHE_GC_INCR` | 8192 / `8192/36+1` = 228 | `include/jemalloc/internal/tcache_types.h:44`、`include/jemalloc/internal/tcache_types.h:47` |

这里有两个容易记错的点。第一，`TCACHE_NSLOTS_SMALL_MIN` 在本版本是 **20**，不是 10；
第二，默认 `opt_lg_tcache_max` 是 **15**，所以 `tcache_maxclass` 是 32 KiB 而不是 16 KiB。
`nhbins = 41` 看起来像 16 KiB 那一档，但它其实是"36 个 small + 5 个 large"
（16、20、24、28、32 KiB），不是 36 个 small 加 5 个重复的 16 KiB 段。`mallctl("arenas.tcache_max")` 可以直接读出 32768。

bin 0..8 的实测值（用内部头文件读 `bin_infos[].nregs` 和 `tcache_bin_info[]`）：

| bin | 大小 | slab 页数 | `nregs` | `2*nregs` | `ncached_max` | 初始 fill（`>>1`） |
|---|---|---|---|---|---|---|
| 0 | 8 | 1 | 512 | 1024 | 200（撞上限） | 100 |
| 1 | 16 | 1 | 256 | 512 | 200（撞上限） | 100 |
| 2 | 32 | 1 | 128 | 256 | 200（撞上限） | 100 |
| 3 | 48 | 3 | 256 | 512 | 200（撞上限） | 100 |
| 4 | 64 | 1 | 64 | 128 | 128 | 64 |
| 5 | 80 | 5 | 256 | 512 | 200（撞上限） | 100 |
| 6 | 96 | 3 | 128 | 256 | 200（撞上限） | 100 |
| 7 | 112 | 7 | 256 | 512 | 200（撞上限） | 100 |
| 8 | 128 | 1 | 32 | 64 | 64 | 32 |

表中的 `ncached_max` 是用内部头文件实际读出的 `tcache_bin_info[]` 值；`nregs` 来自
`bin_infos[]`，`nhbins=41`、`tcache_maxclass=32768` 也可用 `arenas.tcache_max` 核对。

`nregs` 越大，`2*nregs` 越容易超过 200：8 B 的 slab 有 512 个 region，
按 `2*nregs` 要缓存 1024 个，显然太多，所以统一封顶 200。反过来，512 B 以上的 bin
`nregs` 很小，`2*nregs` 可能低于 20，于是抬到 20；这个 MIN 的作用是
"再小的 bin 也留一点，别每次 malloc 都去锁 arena"。

## 4.5 空了怎么填，满了怎么倒

fill 的公式只有一行，在 `arena_tcache_fill_small()` 里：

```c
/* src/arena.c:1394（节选） */
for (i = 0, nfill = (tcache_bin_info[binind].ncached_max >>
    tcache->lg_fill_div[binind]); i < nfill; i += cnt) {
    /* 从 slabcur 批量摘 region，写进 tbin->avail - nfill + i */
}
tbin->ncached = i;    /* src/arena.c:1441 */
```

`lg_fill_div` 初值是 1（`src/tcache.c:424`），所以**第一次填充是 `ncached_max >> 1`**。
以 64 B 的 bin 4 为例：`128 >> 1 = 64`。这里一次拿了 64 个 region，
而不是"需要 1 个就拿 1 个"。

为什么不一次填满 128？因为应用可能只分配几个对象就把它们全释放了；多拿的 100 多个
region 会一直占着 slab 的 `curregs`，既浪费内存，也让其他线程更难复用这些 slab。
批量填充是在"减少锁次数"和"不过度囤积"之间折中。

`lg_fill_div` 的调整不在 fill 里，而在 GC 里：每次 GC 访问这个 bin，如果发现
`low_water > 0`（说明上次访问以来这个 bin 从没被用空过），就把 `lg_fill_div` 加 1，
下次填充量减半；如果 `low_water < 0`（说明被掏空过），就把 `lg_fill_div` 减 1，
下次填充量翻倍。加的方向有一个上限判断：

```c
/* src/tcache.c:62（节选） */
/* Reduce fill count by 2X.  Limit lg_fill_div such that fill >= 1. */
if ((tbin_info->ncached_max >> (tcache->lg_fill_div[binind] + 1)) >= 1) {
    tcache->lg_fill_div[binind]++;
}
```

没有单独的"最大 lg"常量，上限由这个条件隐含给出：保证
`ncached_max >> lg_fill_div >= 1`。对 128 来说，`lg_fill_div` 最大是 7：

| `lg_fill_div` | 1 | 2 | 3 | 4 | 5 | 6 | 7 |
|---|---|---|---|---|---|---|---|
| 64 B bin 的 fill | 64 | 32 | 16 | 8 | 4 | 2 | 1 |

从 64 一路降到 1 需要 6 次"没被用空"的 GC 访问；反过来，每次掏空只把除数减 1，
所以恢复是渐进的。这就是指数退避（exponential backoff）：让每个 bin 自己找到
接近真实工作集的缓存深度，而不是全局拍一个固定值。

flush 的方向则简单得多。满了就倒掉一半，保留一半：

```c
/* src/tcache.c:143（节选） */
unsigned nflush = tbin->ncached - rem;
/* ... 逐个把对象还给 arena bin ... */
/* src/tcache.c:221 */
memmove(tbin->avail - rem, tbin->avail - tbin->ncached, rem * sizeof(void *));
tbin->ncached = rem;                 /* src/tcache.c:223 */
if (tbin->ncached < tbin->low_water) {
    tbin->low_water = tbin->ncached;
}
```

`rem` 是"保留多少个"，不是"倒掉多少个"。`tcache_dalloc_small()` 传的是
`ncached_max >> 1`，所以 64 B bin 从 128 倒到 64：一次 flush 64 个。
`memmove` 把留下的 `rem` 个（较新的那些）搬到栈顶，`ncached` 改成 `rem`。
之所以保留一半而不是清空，是为了避免"刚倒完又立刻分配"的抖动；
下一次再满要再攒 64 次 free，锁的摊销周期足够长。

一个 64 B bin 的完整数值例子：

1. 空栈分配失败 → fill `128 >> 1 = 64`；连续 free 64 个，`ncached` 到 128；
2. 第 65 次 free 发现满了，flush `128 >> 1 = 64`，保留 64，再压入当前对象 → 65；
3. 再 free 63 个又到 128，重复上一步；
4. 若某次 GC 看到 `low_water = 63`、`ncached = 63`，flush
   `63 - (63 >> 2) = 48` 个，保留 15 个，并把 `lg_fill_div` 从 1 提到 2；
5. 下次空栈 fill 变成 `128 >> 2 = 32`。

## 4.6 增量 GC：low_water、gc_ticker 和一次一个 bin

`low_water` 不是"历史最低"，而是**自上次 GC 访问以来 `ncached` 的最小值**。
`cache_bin_alloc_easy()` 在每次分配时维护它：只要 `ncached <= low_water` 就更新；
GC 处理完一个 bin 后，再把它重置为当前的 `ncached`（`src/tcache.c:80`）。

| 值 | 含义 | GC 的反应 |
|---|---|---|
| `> 0` | 两次 GC 之间最低也有这么多对象闲置，缓存偏大 | flush 一部分；small bin `lg_fill_div++`（fill 减半） |
| `== 0` | 刚好被用空过，尺寸合适 | 不动 |
| `< 0`（只能到 -1） | 被掏空过，缓存偏小 | small bin `lg_fill_div--`（fill 翻倍），下限 1 |

注意触发 flush 的条件是 `low_water > 0`，不是 `<= 0`。`low_water < 0` 走的是
完全相反的分支：把缓存调大。这一点很容易看反。

GC 的节拍器是 `ticker_t`：

```c
/* include/jemalloc/internal/ticker.h:65（节选） */
ticker_ticks(ticker_t *ticker, int32_t nticks) {
    ticker->tick -= nticks;
    if (unlikely(ticker->tick < 0)) return ticker_fixup(ticker);
    return false;
}
```

`tcache_init()` 用 `TCACHE_GC_INCR` 初始化它（`src/tcache.c:416`），本版本是 228。
`tcache_event()` 在每次小/大对象分配、释放的末尾调用一次 `ticker_tick()`
（`include/jemalloc/internal/tcache_inlines.h:31`）。因为 `ticker_ticks` 是"先减 1，
再判断 `< 0`"，从 228 开始要到第 **229** 次才触发；之后每 229 次触发一轮。
228 是 `8192 / 36 + 1` 的整数结果，对应"约 8192 次事件扫完 36 个 small bin"的设计目标。

触发后进入 `tcache_event_hard()`（骨架），一次只处理一个 bin：

```c
/* src/tcache.c:41（节选） */
tcache_event_hard(tsd_t *tsd, tcache_t *tcache) {
    szind_t binind = tcache->next_gc_bin;
    /* ... 按 binind 选 bins_small 或 bins_large ... */
    if (tbin->low_water > 0) {
        unsigned rem = tbin->ncached - tbin->low_water
            + (tbin->low_water >> 2);
        if (binind < SC_NBINS) {
            tcache_bin_flush_small(tsd, tcache, tbin, binind, rem);
            /* ... 按 cap 调 lg_fill_div++ ... */
        } else {
            tcache_bin_flush_large(tsd, tbin, binind, rem, tcache);
        }
    } else if (tbin->low_water < 0) {
        if (binind < SC_NBINS && tcache->lg_fill_div[binind] > 1)
            tcache->lg_fill_div[binind]--;
    }
    tbin->low_water = tbin->ncached;
    if (++tcache->next_gc_bin == nhbins) tcache->next_gc_bin = 0;
}
```

传给 flush 的 `rem` 是 `ncached - low_water + (low_water >> 2)`：
超出低水位的 `ncached - low_water` 全部保留，再加上低水位的 1/4；
因此真正 flush 的是 `low_water - (low_water >> 2)`，约等于低水位的 3/4。

一次事件只处理一个 bin，把可能的多把 arena bin 锁拆散到不同时间点；`next_gc_bin`
从 0 递增到 `nhbins-1` 再回绕，保证 41 个 bin 轮流被访问。一轮完整扫描大约是
`41 * 229 = 9389` 次分配/释放事件，和注释里的 8192 同量级（有取整和 large bin 的影响）。

```
                  alloc/free 各调用一次 tcache_event()
                              |
                     ticker_tick(): tick--
                              |
                    tick < 0 ? --否--> 继续快路径
                              |是
                              v
                    tcache_event_hard()
                    处理 next_gc_bin 一个 bin
                              |
          +-------------------+-------------------+
          |                   |                   |
   low_water > 0       low_water == 0      low_water < 0
          |                   |                   |
   flush 一部分          什么都不做          lg_fill_div--
   lg_fill_div++（small）                    （fill 翻倍）
          |                   |                   |
          +-------------------+-------------------+
                              |
                    low_water = ncached
                    next_gc_bin++（回绕）
```

这张图也解释了为什么慢操作不会集中爆发：flush 可能锁 arena bin，但一次只锁一个 bin；
而且只有在"这个 bin 一直没被用空"时才 flush。

## 4.7 线程生命周期：建立、迁移、销毁

第一次 malloc 会触发 TSD 初始化，`tsd_data_init()` 调用
`tsd_tcache_enabled_data_init()`（`src/tsd.c:236`），后者在 `opt_tcache` 为真时
调用 `tsd_tcache_data_init()`（`src/tcache.c:402`）。

```c
/* src/tcache.c:443（节选） */
bool
tsd_tcache_data_init(tsd_t *tsd) {
    tcache_t *tcache = tsd_tcachep_get_unsafe(tsd);
    size_t size = stack_nelms * sizeof(void *);
    size = sz_sa2u(size, CACHELINE);          /* 避免 false sharing */
    void *avail_array = ipallocztm(tsd_tsdn(tsd), size, CACHELINE, true,
        NULL, true, arena_get(TSDN_NULL, 0, true));
    tcache_init(tsd, tcache, avail_array);    /* 设置 avail 指针和 lg_fill_div */
    /* ... 初始化期间先挂到 arena 0，之后由 arena_choose 重挂 ... */
}
```

`tcache_init()` 把每个 bin 的 `avail` 指向指针栈中对应切片的末尾，并把
`lg_fill_div` 全部设成 1（`src/tcache.c:424`、`src/tcache.c:431`）。`tcache_t` 本身内嵌在 TSD 里，
真正单独分配的是那块逻辑上 24768 字节、按 size class 取整后实际申请 28672 字节的
指针栈；显式 tcache 才连结构体一起分配。

挂接 arena 的动作在 `tcache_arena_associate()`：设置 `tcache->arena`，并在
`config_stats` 打开时把 tcache 挂进 arena 的 `tcache_ql` 和
`cache_bin_array_descriptor_ql`（`src/tcache.c:341`），让 arena 能统计所有线程缓存的
对象数（`stats.arenas.<i>.tcache_bytes`）。反方向 `tcache_arena_dissociate()` 先摘链，
再把 `tstats.nrequests` 合并回 arena bin，最后把 `tcache->arena` 置空
（`src/tcache.c:362`）。线程换 arena 时走 `tcache_arena_reassociate()`：先 dissociate
再 associate（`src/tcache.c:389`，调用点在 `src/ctl.c:1848`）。

线程退出时，`tsd_cleanup()` 调用 `tsd_do_data_cleanup()`，其中包含
`tcache_cleanup(tsd)`（`src/tsd.c:368`）：

```c
/* src/tcache.c:582（节选） */
tcache_cleanup(tsd_t *tsd) {
    if (!tcache_available(tsd)) return;
    tcache_destroy(tsd, tsd_tcachep_get(tsd), true);
}
/* src/tcache.c:546 */
tcache_destroy(tsd_t *tsd, tcache_t *tcache, bool tsd_tcache) {
    tcache_flush_cache(tsd, tcache);          /* 所有 bin 的 rem 都传 0 */
    tcache_arena_dissociate(tsd_tsdn(tsd), tcache);
    /* 释放 avail_array（auto tcache）或整个 tcache（explicit tcache） */
}
```

`tcache_flush_cache()` 对每个 bin 调用 `flush_*` 时 `rem = 0`
（`src/tcache.c:517`、`src/tcache.c:525`），也就是**全部倒回 arena**。所以线程退出不会把
缓存里的指针"带走"：先 flush，再释放指针栈，最后触发一次 decay。`thread.tcache.flush`
mallctl 走的是同一条 `tcache_flush_cache()` 路径（`src/ctl.c:1890`）。

arena reset 是另一个容易误解的点。`arena_reset()` 只遍历 large extent 和 bin slab
（`src/arena.c:1096`、`src/arena.c:1139`），**不会主动遍历挂在这个 arena 上的 tcache**；文档要求
reset 前先 flush 所有相关线程缓存（`doc/jemalloc.xml.in:1711`），否则 `curregs`
和实际对象归属会对不上。

## 4.8 显式 tcache：跨线程的所有权

自动 tcache 跟着线程走。如果对象在 A 线程分配、在 B 线程释放，默认会用 B 的 tcache，
一段时间后对象可能散落在多个线程的缓存里。显式 tcache 把一块缓存做成有编号的独立对象：

- `tcache.create` mallctl（`src/ctl.c:345`）调用 `tcaches_create()`
  （`src/tcache.c:651`），返回一个 `unsigned` 下标；
- `tcache_create_explicit()` 单独分配 `tcache_t` + 指针栈，并挂到一个 arena 上
  （`src/tcache.c:486`）；
- 分配/释放时用 `MALLOCX_TCACHE(tc)` 把下标编码进 flags：`((tc)+2) << 8`
  （`include/jemalloc/jemalloc_macros.h.in:28`），解码时减 2
  （`include/jemalloc/internal/jemalloc_internal_types.h:47`）；
- 下标无效时 `tcaches_get()` 直接 abort（`include/jemalloc/internal/tcache_inlines.h:216`）；
- `tcache.flush` 调用 `tcaches_flush()`：标记 `TCACHES_ELM_NEED_REINIT` 并销毁底层
  tcache（`src/tcache.c:709`），下次再用时由 `tcaches_get()` 重建
  （`include/jemalloc/internal/tcache_inlines.h:221`）。

典型用法是固定的生产者/消费者对：两边传同一个 `MALLOCX_TCACHE(tc)`，让对象始终
回到同一块缓存，减少跨线程的 arena 锁竞争。代价是这块 tcache 不再享受"线程退出
自动清理"，需要显式 `tcache.flush` 或 `tcache.destroy`。

## 4.9 实验：让对象留在 tcache 里，再手动冲掉

下面这个程序分配 1000 个 64 B 对象再全部释放，读 arena 0、bin 4 的统计，
然后调用 `thread.tcache.flush` 再读一次。为了确保落在 arena 0，运行时用
`MALLOC_CONF=narenas:1` 把 arena 数压到 1。

```c
/* /tmp/tcache_exp.c */
#include <jemalloc/jemalloc.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define N 1000
static uint64_t stat_u64(const char *name) {
    uint64_t v = 0; size_t sz = sizeof(v);
    if (mallctl(name, &v, &sz, NULL, 0) != 0) { perror(name); exit(1); }
    return v;
}
static void snapshot(const char *tag) {
    uint64_t one = 1;   /* 刷新 stats，否则读到的是上一次 epoch 的快照 */
    if (mallctl("epoch", NULL, NULL, &one, sizeof(one)) != 0) perror("epoch");
    printf("%-12s nmalloc=%-4llu ndalloc=%-4llu nflushes=%-2llu curregs=%llu\n", tag,
        (unsigned long long)stat_u64("stats.arenas.0.bins.4.nmalloc"),
        (unsigned long long)stat_u64("stats.arenas.0.bins.4.ndalloc"),
        (unsigned long long)stat_u64("stats.arenas.0.bins.4.nflushes"),
        (unsigned long long)stat_u64("stats.arenas.0.bins.4.curregs"));
}
int main(void) {
    void *p[N];
    snapshot("before");
    for (int i = 0; i < N; i++) p[i] = malloc(64);
    snapshot("after alloc");
    for (int i = 0; i < N; i++) free(p[i]);
    snapshot("after free");
    if (mallctl("thread.tcache.flush", NULL, NULL, NULL, 0) != 0) return 1;
    snapshot("after flush");
    return 0;
}
```

```bash
gcc -O0 -g -o /tmp/tcache_exp /tmp/tcache_exp.c \
    -I include -L lib -ljemalloc -Wl,-rpath,/tmp/jemalloc-5.2.1/lib
MALLOC_CONF=narenas:1 /tmp/tcache_exp
```

真实输出（连续跑两次一致）：

```
before       nmalloc=0    ndalloc=0    nflushes=0  curregs=0
after alloc  nmalloc=1024 ndalloc=0    nflushes=0  curregs=1024
after free   nmalloc=1024 ndalloc=896  nflushes=14 curregs=128
after flush  nmalloc=1024 ndalloc=1024 nflushes=15 curregs=0
```

四个数字要这样读：

| 列 | 含义 | 本例 |
|---|---|---|
| `nmalloc` | arena 交给 tcache 的 region 总数，不是用户调用 malloc 的次数 | 1000 次 malloc 触发 16 次 fill，每次 64 个，共 1024 |
| `ndalloc` | 已经还给 arena 的 region 数 | free 时 14 次溢出 flush 共还 896；显式 flush 再还 128 |
| `curregs` | arena 眼里"仍然被占用"的 region 数 | 用户已经 free 完，但 128 个还躺在 tcache 里 |
| `nflushes` | 该 bin 记录到的 flush 操作次数 | 14 次自动 + 1 次手动 |

`after free` 是核心证据：用户已经 free 了全部 1000 个对象，但 `curregs` 仍然是 128，
`ndalloc` 只有 896。这 128 个 region 并没有泄漏，只是停在 tcache 的栈里；
`thread.tcache.flush` 之后 `curregs` 归零、`nflushes` 加一，证明它们被完整还给了 arena。

为什么最后剩下的是 128？64 B bin 的 `ncached_max` 是 128。free 到满 128 后，下一次
free 才 flush 64、保留 64，再压入当前对象变成 65；每再 free 63 个又满一次。1000 次走完，恰好剩
128 个没触发下一次 flush。128 个对象 = 8 KiB，就是"已 free 但还被缓存占着"的内存。

## 小结

1. tcache 用每线程约 34 KiB（28 KiB 指针数组 + 5.7 KiB 结构体）换掉快路径上的 bin 锁。
2. `cache_bin_t` 是低地址压入、高地址弹出的 LIFO 栈；`avail` 指向栈顶之后，空栈无需特判，消费顺序也顺 prefetch。
3. `cache_bin_alloc_easy()` 用一次 `ncached <= low_water` 判断同时处理"空了"和"创新低"；`ncached` 到 -1 表示掏空。
4. `ncached_max` 的规则是 `clamp(2*nregs, 20, 200)`，large bin 固定 20；
   64 B bin 是 128，8 B bin 撞 200 上限。
5. 空栈填充 `ncached_max >> lg_fill_div`，初值 1；满栈 flush `ncached_max >> 1`。
   `lg_fill_div` 只在 GC 里调整，上限由"fill 至少为 1"隐含给出。
6. GC 由 `gc_ticker` 驱动，常量 228，实际每 229 次事件触发一次；一次只处理一个 bin，
   `low_water > 0` 时 flush 并减半 fill（small bin），`low_water < 0` 时翻倍 fill。
7. 线程退出时 `tcache_cleanup()` → `tcache_destroy()` 先 `rem=0` 全量 flush，
   再释放指针栈；缓存对象回到 arena，不会泄漏。显式 tcache 用 `tcache.create` 拿
   下标、用 `MALLOCX_TCACHE(tc)` 传入，`tcache.flush` 会销毁并在下次使用时重建。

## 自测

1. 64 B bin 的 `ncached_max` 是多少？第一次 fill 拿几个？连续 free 到第几个时
   会发生第一次溢出 flush？（见 §4.4、§4.5。）
2. `low_water == -1` 时 GC 会 flush 还是把 fill 调大？为什么 `-1` 能表示"被掏空"？
   （见 §4.6。）
3. 线程 A 用 `mallocx(64, MALLOCX_TCACHE(tc))` 分配，线程 B 用
   `dallocx(ptr, MALLOCX_TCACHE(tc))` 释放，对象最终回到哪块缓存？如果 B 用完
   不 flush，会泄漏吗？（见 §4.7、§4.8。）
4. 实验里 `nmalloc` 为什么是 1024 而不是 1000？如果先把 `MALLOC_CONF` 改成
   `lg_tcache_max:14`，`nhbins` 会怎么变？（见 §4.4、§4.9。）

## 延伸

- 下一章：[第 5 章 · extent 与元数据](./05-extent-metadata.md)：tcache flush 回去的
  region 如何变成 slab 的空闲位，slab 又如何回到 extent 的三态链表。
- 相关源码：`include/jemalloc/internal/cache_bin.h`（栈与快路径）、
  `include/jemalloc/internal/tcache_structs.h`（`tcache_t` 布局）、
  `include/jemalloc/internal/tcache_inlines.h`（alloc/free 入口）、
  `src/tcache.c`（fill/flush/GC/生命周期）、
  `src/arena.c:1381`（`arena_tcache_fill_small`）。
- 想观察不同参数：用 `MALLOC_CONF=lg_tcache_max:12` 把 `tcache_maxclass` 降到 4096，
  再用 `mallctl("arenas.nhbins")` 看 `nhbins` 从 41 变成多少；用
  `thread.tcache.enabled:false` 对比关闭 tcache 后的 `nflushes` / `curregs`。
