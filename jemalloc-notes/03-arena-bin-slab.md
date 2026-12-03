# 第 3 章 · arena / bin / slab：内存真正被切开的地方

> 对照源码：**jemalloc 5.2.1**（commit `ea6b3e9`）。文中 `src/xxx.c:123` 形式的行号均以该版本为准。
> 系列导航：[jemalloc 源码笔记](./README.md)。上一章：[第 2 章 · size class](./02-size-class.md)。

## 本章要回答的问题

1. 一个进程只需要一个堆，jemalloc 为什么要开"核数×4"个 arena？
2. 线程第一次 `malloc` 时，是怎么被指派到某个 arena 的？以后每次都要重新挑吗？
3. 既然有 36 个 bin、几十个 arena，为什么还要给单个 bin 再分片（shard）？
4. slab 的 4096 字节里，哪些是用户的、哪些是元数据？位图（bitmap）到底存在哪里？
5. `free(p)` 时手里只有一个指针，jemalloc 怎么算出它在哪个 slab 的第几个 region？

## 读完你会知道

- arena 默认数量的确切来源，以及"多 arena"换来的扩展性和付出的碎片代价；
- `arena_choose` 的快路径（一次 TSD 读取）与慢路径（挑线程数最少的 arena）；
- bin shard 的机制，以及它在 5.2.1 里**默认是关闭的**；
- `bin_info_t` 的三个字段是在哪个函数、用哪三行算出来的；
- slab 的页里没有 header：`extent_t` 和 bitmap 都住在 base 元数据区，64 B bin 的成本是 192 B；
- `arena_slab_reg_alloc` 的 first-fit 位图扫描、`arena_slab_regind` 的指针反推；
- `slabcur` / `slabs_nonfull` / `slabs_full` 三态怎么切换；
- 5.2.1 里**不存在** `arena->lock`，锁粒度是"每个 bin 分片一把"。

## 3.1 为什么不是一个堆，而是几十个

第 2 章把尺寸折成了 36 个档位，这一层回答"档位挂在谁名下"。答案是 arena。

jemalloc 文档把理由写得很直白（`doc/jemalloc.xml.in:504`）："uses multiple arenas in order to
reduce lock contention for threaded programs on multi-processor systems"，代价是"a small fixed
per-arena overhead"，而且"arenas manage memory completely independently of each other"。

- **收益**：线程分散到不同 arena，抢同一把锁的概率下降。
- **代价**：每个 arena 一份固定元数据；arena 之间不能互相顶替空闲内存，碎片率略升。

固定开销有多大？`arena_new()` 一次性从 base 区要一块连续内存，长度是
`sizeof(arena_t) + sizeof(bin_t) * nbins_total`（`src/arena.c:1960`）。`--enable-debug` 构建实测：

| 对象 | 大小 | 说明 |
|---|---|---|
| `sizeof(arena_t)` | 30000 B | debug 构建，`malloc_mutex_t` 里多了 witness 字段 |
| `sizeof(bin_t)` | 336 B | 同上 |
| 36 个 bin | 12096 B | `n_shards = 1` 时 |
| 每 arena 合计 | 约 41 KiB | 64 个 arena 约 2.6 MiB |

### 数量从哪来

`malloc_narenas_default()` 只有一句实质代码：`return ncpus << 2;`（`src/jemalloc.c:1609`），
也就是 `ncpus * 4`。本机 16 核实测：`opt.narenas = 64`、`arenas.narenas = 65`、
`thread.arena = 0`（`opt.narenas` 是 `unsigned`，读它必须传 `sizeof(unsigned)`）。

65 而不是 64，多出来的是"巨型分配专用 arena"：`arena_init_huge()` 预留一个下标
（`src/arena.c:2154`），成立时 `narenas_total_inc()`（`src/jemalloc.c:1695`）。它只服务
`size >= oversize_threshold`（默认 8 MiB，`include/jemalloc/internal/arena_types.h:49`）。`opt_narenas` 可被
`MALLOC_CONF=narenas:N` 覆盖，并被 `MALLOCX_ARENA_LIMIT`（4095，
`include/jemalloc/internal/jemalloc_internal_types.h:34`）截断（`src/jemalloc.c:1689`）。

## 3.2 线程怎么选中一个 arena

先看调用方有没有显式指定（`mallocx(..., MALLOCX_ARENA(i))`），再看线程自己的 TSD 缓存。
`arena_choose_impl()` 里真正做判断的只有三行：

```c
/* include/jemalloc/internal/jemalloc_internal_inlines_b.h:20 */
	ret = internal ? tsd_iarena_get(tsd) : tsd_arena_get(tsd);
	if (unlikely(ret == NULL)) {
		ret = arena_choose_hard(tsd, internal);
```

| 情况 | 走哪条路 | 成本 |
|---|---|---|
| 调用方传了 arena | 直接返回 | 0 |
| 重入中（分配器内部再分配） | 固定 arena 0 | 一次数组下标 |
| TSD 里已绑好 | `tsd_arena_get` | 一次线程局部读 |
| 首次分配 | `arena_choose_hard` | 拿 `arenas_lock` 并遍历 |

`internal` 这一维值得留意：每个线程有**两个**归属，一个给应用分配，一个给元数据分配
（`arena_t.nthreads[2]`，`include/jemalloc/internal/arena_structs_b.h:91`）。分开是因为
`arena.<i>.reset` 会无差别丢弃某个 arena 的所有分配，元数据不能放在可能被 reset 的 arena 里。

慢路径的核心是"挑当前线程数最少的 arena"，注释就写在循环上方（`src/jemalloc.c:535`）：
`Choose the first arena that has the lowest number of threads assigned to it.`
若所有已存在的 arena 都至少有 1 个线程，就现场 `arena_init_locked` 造一个新的
（`src/jemalloc.c:578`），上限 `narenas_auto`。选定后 `arena_bind` 把关系写进 TSD，顺手给
**每个** bin 算好分片号（`src/jemalloc.c:385`）：

```c
/* src/jemalloc.c:385 */
		unsigned shard = atomic_fetch_add_u(&arena->binshard_next, 1,
		    ATOMIC_RELAXED);
		tsd_binshards_t *bins = tsd_binshardsp_get(tsd);
		for (unsigned i = 0; i < SC_NBINS; i++) {
			assert(bin_infos[i].n_shards > 0 &&
			    bin_infos[i].n_shards <= BIN_SHARDS_MAX);
			bins->binshard[i] = shard % bin_infos[i].n_shards;
		}
```

这就是 §3.3 的伏笔：绑定 arena 时就把分片号定死了，此后分配直接查表。另一条路径
`percpu_arena`（按 CPU id 选 arena）默认关闭：`PERCPU_ARENA_DEFAULT` 就是
`percpu_arena_disabled`（`include/jemalloc/internal/arena_types.h:43`）。

## 3.3 bin 分片：比再加一个 arena 更细的一把锁

`arena_t` 里不是 `bin_t bins[36]`，而是 `bins_t bins[36]`
（`include/jemalloc/internal/arena_structs_b.h:209`）。`bins_t` 只有一个成员
`bin_t *bin_shards`（`include/jemalloc/internal/bin.h:89`），分片数则在 `bin_info_t` 里：
`uint32_t n_shards`（同文件 `:47`）。于是层次是：

```text
arena_t  (narenas = 4 * ncpu by default)
 |
 |  bins_t bins[SC_NBINS]        one per size class
 |
 +-- bins[4]   64 B               n_shards shards per size class
 |     |                          (default 1, see below)
 |     +-- bin_shards[0..n_shards-1] --> bin_t
 |             |
 |             +-- lock
 |             +-- slabcur       --> extent_t     slab being carved
 |             +-- slabs_nonfull --> pairing heap  has free regions
 |             +-- slabs_full    --> list          all regions used
 |
 +-- bins[35]  14336 B
```

`bins_t` 只是指针，所以 `arena_new()` 把所有分片的 `bin_t` 一次性摊在 `arena_t` 后面：
`arena->bins[i].bin_shards = (bin_t *)bin_addr; bin_addr += nshards * sizeof(bin_t);`
（`src/arena.c:2070`）。关键事实是**默认只有 1 个分片**：

```c
/* include/jemalloc/internal/bin_types.h:6 */
#define BIN_SHARDS_MAX (1 << EXTENT_BITS_BINSHARD_WIDTH)
#define N_BIN_SHARDS_DEFAULT 1
```

`EXTENT_BITS_BINSHARD_WIDTH` 是 6（`include/jemalloc/internal/extent_structs.h:127`），所以
`BIN_SHARDS_MAX = 64`；默认值由 `bin_shard_sizes_boot()` 填满（`src/bin.c:57`）。也就是说，
除非用 `MALLOC_CONF=bin_shards:...` 显式改，5.2.1 的"bin 分片"是空转的：`n_shards = 1`，
`binshard_next` 加来加去永远是 0。改分片的入口 `bin_update_shard_size()`（`src/bin.c:30`）
会拒绝超过上限的值（`src/bin.c:32`）：

```text
$ MALLOC_CONF=bin_shards:64-4096:65 ./bin64
<jemalloc>: Invalid settings for bin_shards: bin_shards:64-4096:65
<jemalloc>: Abort (abort_conf:true) on invalid conf value (see above).
```

为什么不干脆多开 arena？因为代价差一个量级。加 arena 要复制全部 36 个 size class 的
slab 链、extent 池、decay 状态（每 arena 约 41 KiB 元数据 + 36 种尺寸各自的碎片）；给一个
bin 加 shard 只多 336 B。arena 是粗粒度隔离，shard 是"只给热点尺寸补一把锁"——真实负载里
8/16/32 字节的 bin 最热，按尺寸拆锁比整体复制 arena 便宜得多。

分片带来一个细节：释放时线程只有指针，不知道当初是哪个分片分配的。于是分片号被塞进 extent
的位域（`e_bits` 的 `bin_shard`，`include/jemalloc/internal/extent_structs.h:80`），分配时由
`extent_nfree_binshard_set()`（`include/jemalloc/internal/extent_inlines.h:273`）写入，释放时用
`extent_binshard_get()`（同文件 `:75`）读出（`src/arena.c:1720`）。

## 3.4 bin_info_t：启动时算一次，之后只读

这组信息全局只有一份，不放进每个 arena，是为了省内存，更是为了避免多个 arena 共享同一
cacheline 造成伪共享（`include/jemalloc/internal/bin.h:16`）。字段不多：

| 字段 | 类型 | 含义 |
|---|---|---|
| `reg_size` | `size_t` | 该 size class 的 region 大小 |
| `slab_size` | `size_t` | 该 bin 的 slab 总大小（`pgs * 4 KiB`） |
| `nregs` | `uint32_t` | 一个 slab 里的 region 数 |
| `n_shards` | `uint32_t` | 每个 arena 给这个尺寸开几个分片 |
| `bitmap_info` | `bitmap_info_t` | 位图形状（多少位、几层） |

填表函数叫 `bin_infos_init()`。这里要纠正一个误记：**5.2.1 里没有
`arena_bin_run_size_calc()` 或 `bin_info_run_size_calc()`**（`grep -rn run_size_calc` 全树无
结果），它只存在于更老的版本。5.2.1 的算法拆成两处，都在启动期一次算完：

```c
/* src/bin.c:14 */
	for (unsigned i = 0; i < SC_NBINS; i++) {
		bin_info_t *bin_info = &bin_infos[i];
		sc_t *sc = &sc_data->sc[i];
		bin_info->reg_size = ((size_t)1U << sc->lg_base)
		    + ((size_t)sc->ndelta << sc->lg_delta);
		bin_info->slab_size = (sc->pgs << LG_PAGE);
		bin_info->nregs =
		    (uint32_t)(bin_info->slab_size / bin_info->reg_size);
		bin_info->n_shards = bin_shard_sizes[i];
		bitmap_info_t bitmap_info = BITMAP_INFO_INITIALIZER(
		    bin_info->nregs);
		bin_info->bitmap_info = bitmap_info;
	}
```

三行就是全部秘密：`reg_size` 复用第 2 章的 `base + ndelta*delta`，`slab_size = pgs * 4 KiB`，
`nregs = slab_size / reg_size`。`pgs` 是 `sc_t` 的字段，早在 `sc_data_init()` 建表时就算好了
（`src/sc.c:75` 调用 `slab_size()`，即 `src/sc.c:24` 那个"求页大小与 size class 最小公倍数"
的循环）。表在 `bin_boot()` 只填一次（`src/bin.c:62`），之后只读，读它不需要任何锁。

实测前 8 个 bin（从 `sc_data_global` 取出 `pgs` / `lg_base` / `ndelta`，按上面公式重算）：

| bin | reg_size | slab_size | pgs | nregs = slab_size/reg_size |
|---|---|---|---|---|
| 0 | 8 | 4096 | 1 | 512 |
| 1 | 16 | 4096 | 1 | 256 |
| 2 | 32 | 4096 | 1 | 128 |
| 3 | 48 | 12288 | 3 | 256 |
| 4 | 64 | 4096 | 1 | 64 |
| 5 | 80 | 20480 | 5 | 256 |
| 6 | 96 | 12288 | 3 | 128 |
| 7 | 112 | 28672 | 7 | 256 |

`slab_size()` 只接受满足 `perfect_slab_size == nregs * reg_size` 的页数（`src/sc.c:48`），
所以 slab 里不会剩边角。`pgs` 也不是越大越好：8 B 的 bin 一页就有 512 个 region，正好撞上
bitmap 上限（§3.5），只能是 1 页。

## 3.5 一个 slab 长什么样，bitmap 住在哪

本章最容易记错的地方：**slab 的页里没有 header，4096 字节全是 region。**

```text
 extent_t (128 B, lives in the base metadata area, NOT in the slab)
 +---------------------------------------------------+
 | e_bits: arena | slab | szind | nfree | binshard    |
 | e_addr  ---------------------------------+        |
 | e_size_esn = 4096                         |        |
 | ph_link / ql_link                         |        |
 | e_slab_data.bitmap[8] = 8 x 8 B = 64 B    |        |
 |   (512 bits of bitmap storage, fixed)     |        |
 +-------------------------------------------|--------+
                                             |
                                             v
 slab body = 1 page = 4096 B   (bin 4, reg_size 64)
 +------+------+------+-----+------+------+
 | r0   | r1   | r2   | ... | r62  | r63  |
 +------+------+------+-----+------+------+
 0      64     128     ...  3968   4032   4096
 bit0   bit1   bit2          bit62  bit63
```

**(1) `extent_t` 是独立对象。** 它来自 `arena->extent_avail` 那个空闲 `extent_t` 池
（`include/jemalloc/internal/arena_structs_b.h:200`），定长 128 B。不把 header 塞进 slab
前面，是因为 slab 起始地址页对齐，用 rtree 就能从任意指针反查 extent（第 5 章展开）。

**(2) bitmap 是 `extent_t` 的成员**，与 large 对象的 profiling 字段 union 复用空间：
`arena_slab_data_t e_slab_data;`（`include/jemalloc/internal/extent_structs.h:173`）。唯一入口
是 `extent_slab_data_get()`，实现就是 `return &extent->e_slab_data;`
（`include/jemalloc/internal/extent_inlines.h:174`）。而 `arena_slab_data_t` 只有一个成员：

```c
/* include/jemalloc/internal/arena_structs_a.h:6 */
struct arena_slab_data_s {
	/* Per region allocated/deallocated bitmap. */
	bitmap_t	bitmap[BITMAP_GROUPS_MAX];
};
```

**(3) 数组长度是编译期常量，对所有 bin 一样。** 推导链：
`LG_SLAB_MAXREGS = LG_PAGE - SC_LG_TINY_MIN = 9`（`include/jemalloc/internal/arena_types.h:7`），
大于 `LG_CEIL(SC_NSIZES) = 8`，所以 `BITMAP_MAXBITS = 512`（`include/jemalloc/internal/bitmap.h:12`）；每组 64 位
（`include/jemalloc/internal/bitmap.h:22`），于是 `BITMAP_GROUPS_MAX = 8`（`include/jemalloc/internal/bitmap.h:136`），`8 × 8 B = 64 B`。实测
`BITMAP_USE_TREE=no`、`sizeof(arena_slab_data_t)=64`、`sizeof(extent_t)=128`。

64 字节 bin 的账：

| 项目 | 字节 | 说明 |
|---|---|---|
| slab 页 | 4096 | 1 页，全部切成 64 个 region |
| `extent_t` | 128 | base 区，每个 extent 一份 |
| `arena_slab_data_t` | 64 | 只有 `bitmap[0]` 的 64 bit 真被用到，56 B 闲置 |
| 元数据合计 | 192 | 192 / 4096 = 4.7% |

反直觉的点：**8 字节的 bin 用满 512 bit，64 字节的 bin 只用 64 bit，但两者的
`arena_slab_data_t` 都是 64 B。** 位图数组按"最大可能的 region 数"定长、不按 `nregs`
裁剪，因为 `extent_t` 是定长对象，走的是固定尺寸的空闲池。

## 3.6 在 slab 里切一个 region，再从指针反推回去

`arena_malloc_small()` 的快路径只判断两件事：`slabcur` 存在且还有空位
（`src/arena.c:1471`），命中的话直接调 `arena_slab_reg_alloc()`，否则走
`arena_bin_malloc_hard()`（§3.7）。
真正的"切"在 `arena_slab_reg_alloc()`，整个函数只有 15 行：

```c
/* src/arena.c:270 */
static void *
arena_slab_reg_alloc(extent_t *slab, const bin_info_t *bin_info) {
	void *ret;
	arena_slab_data_t *slab_data = extent_slab_data_get(slab);
	size_t regind;

	assert(extent_nfree_get(slab) > 0);
	assert(!bitmap_full(slab_data->bitmap, &bin_info->bitmap_info));

	regind = bitmap_sfu(slab_data->bitmap, &bin_info->bitmap_info);
	ret = (void *)((uintptr_t)extent_addr_get(slab) +
	    (uintptr_t)(bin_info->reg_size * regind));
	extent_nfree_dec(slab);
	return ret;
}
```

`bitmap_sfu` 是 "set first unset"：找最低位的空闲 region，标成占用，返回下标。非 TREE
构建下就是逐字扫描 `bitmap[0..ngroups-1]`，用 `ffs_lu` 定位第一个非零字（`include/jemalloc/internal/bitmap.h:318`）。

`ffs_lu` 找的是"第一个为 1 的位"，所以位语义必须讲清楚，否则读代码会绕晕：

| 原始位 | 语义 | `bitmap_get()` 返回 |
|---|---|---|
| 1 | region 空闲 | `false` |
| 0 | region 已占用 | `true` |

`bitmap_get()` 的实现是 `return !(g & (1 << bit));`（`include/jemalloc/internal/bitmap.h:202`），
**取反了**。所以 `bitmap_sfu` 用 `ffs`（找 1）找空闲位，再调 `bitmap_set()` 把它翻成 0
（同文件 `:217` 的 `g ^= ...`）。新 slab 用 `bitmap_init(..., false)` 做 `memset(0xff)`，
即"全部空闲"（`src/bitmap.c:108`）。以 64 B 的 bin 为例（`nregs = 64`，正好一个 64 位字），
`bitmap[0]` 从 `ffffffffffffffff` 依次变成 `...fffc`、`...fff8` 时，`ffs_lu` 分别返回
1、1、4，对应 `regind` 0、2、3——没有 next-fit，**永远是 first-fit**：低位 region 先用。

释放方向是逆运算。`free(p)` 时只有 `p`，先用 rtree 找到 `extent_t`（第 5 章），再取
`diff = ptr - extent_addr_get(slab)`，然后 `regind = div_compute(&arena_binind_div_info[binind],
diff)`（`src/arena.c:351`）。

就是 `(p - slab_base) / reg_size`，但除数不是编译期常量，硬件 `div` 又慢，所以用"魔数乘
高位"代替（`include/jemalloc/internal/div.h:26` 的
`i = ((uint64_t)n * magic) >> 32`）。`magic = ceil(2^32 / d)`，每个 bin 一份，在
`arena_boot()` 里算好（`src/arena.c:2176`）。手算 64 B 的 bin：`d = 64`，`magic = 2^26`；
`p = 0x7f2a400000c0`、slab 基址 `0x7f2a40000000` → `diff = 192` → `192 × 2^26 >> 32 = 3`，
即第 4 个 region。反向验证：`0x7f2a40000000 + 64 * 3 = 0x7f2a400000c0`。

## 3.7 三态：slabcur 满了以后发生什么

`bin_t` 只有四个字段（`include/jemalloc/internal/bin.h:59`）：`lock`、`slabcur`、
`slabs_nonfull`、`slabs_full`（外加 `stats`）。注释里那句 "slabcur is independent of
slabs_{nonfull,full}"（`include/jemalloc/internal/bin.h:65`）是重点：`slabcur` **同时**
挂在 `slabs_nonfull` 里这种事不会发生。

| 状态 | 位置 | 计数 | 何时进入 |
|---|---|---|---|
| 正在切 | `bin->slabcur` | 不在堆/链表里 | 被选为分配源 |
| 有空位 | `bin->slabs_nonfull`（配对堆） | `stats.nonfull_slabs` | 不再当 `slabcur`，但 `nfree > 0` |
| 已切完 | `bin->slabs_full`（链表） | 无单独计数 | `nfree == 0` |

`slabs_full` 有个意外之处：对"自动 arena"它根本不记链，因为记链只为 `arena_reset` 服务，
而自动 arena 不允许 reset（`src/arena.c:1050` 处直接 return）。所以默认配置下 `slabs_full`
一直是空的。

`slabcur` 的 `nfree` 归零后走 `arena_bin_malloc_hard()`（`src/arena.c:1315`）：先把旧
`slabcur` 卸下，再 `arena_bin_nonfull_slab_get()` 取新的。

```c
/* src/arena.c:1315 */
	if (!arena_is_auto(arena) && bin->slabcur != NULL) {
		arena_bin_slabs_full_insert(arena, bin, bin->slabcur);
		bin->slabcur = NULL;
	}
	slab = arena_bin_nonfull_slab_get(tsdn, arena, bin, binind, binshard);
```

紧接着还有一个 `if (bin->slabcur != NULL)`（同文件 `:1320`）在处理竞态：取 slab 中途会放锁，
`slabcur` 可能已被别的线程改写。取 slab 的顺序是**先翻堆，再要新内存**（`src/arena.c:1272`）：
`tryget` 成功直接用，否则放锁调 `arena_slab_alloc()`（可能触发 `mmap`）再加锁
（`src/arena.c:1281`）；放锁期间别人可能已补上空闲 slab，故失败后再 `tryget` 一次
（`src/arena.c:1299`）。`arena_slab_alloc()` 也是三段式：dirty → muzzy → 向系统要
（`src/arena.c:1238`），拿到页后初始化三行（`src/arena.c:1256`）：`nfree = nregs`、
`binshard` 写进位域、`bitmap_init(..., false)`。

### 为什么 `slabs_nonfull` 按"sn 再地址"排序

它是 pairing heap（`include/jemalloc/internal/bin.h:76`），比较函数在 `src/extent.c:283`
注册为 `extent_snad_comp`，本体是两级排序（`include/jemalloc/internal/extent_inlines.h:475`）：

```c
/* include/jemalloc/internal/extent_inlines.h:475 */
static inline int
extent_snad_comp(const extent_t *a, const extent_t *b) {
	int ret;

	ret = extent_sn_comp(a, b);
	if (ret != 0) {
		return ret;
	}

	ret = extent_ad_comp(a, b);
	return ret;
}
```

`sn` 由 `arena_extent_sn_next()` 单调递增发放（`src/arena.c:1937`），所以"sn 小"等于"分配
得早"，堆顶就是最老的非满 slab。收益是**先填满老 slab，再碰新 slab**，避免一堆 slab 都
半满——和第 2 章的量化是同一目标的两个层次。

### 归还：三个分支

`free(p)` 走 `arena_dalloc_small()`（`src/arena.c:1731`），进 bin 锁后按 `nfree` 分三种命运：

```c
/* src/arena.c:1697 */
	if (nfree == bin_info->nregs) {
		arena_dissociate_bin_slab(arena, slab, bin);
		arena_dalloc_bin_slab(tsdn, arena, slab, bin);
	} else if (nfree == 1 && slab != bin->slabcur) {
		arena_bin_slabs_full_remove(arena, bin, slab);
		arena_bin_lower_slab(tsdn, arena, slab, bin);
	}
```

| `nfree` | 含义 | 动作 |
|---|---|---|
| `== nregs` | 整块空了 | 从 bin 摘掉，`arena_slab_dalloc()` 把页还给 extent 层 |
| `== 1` 且不是 `slabcur` | 从全满变成有一个空位 | 从 `slabs_full` 摘下，交给 `arena_bin_lower_slab()` |
| 其它 | 本来就有空位 | 什么都不用改 |

`arena_bin_lower_slab()` 维持"`slabcur` 指向最老的非满 slab"（`src/arena.c:1669`）：若刚空出来
的 slab 比 `slabcur` 更老就换槽，把旧的塞回堆或链表，否则直接丢进 `slabs_nonfull`。

## 3.8 锁的纪律

先说一个容易记错的点：**5.2.1 的 `arena_t` 里没有 `arena->lock` 这个字段**
（`grep -rn "arena->lock" include/ src/` 无结果）。4.x 有，5.x 拆成了多把细粒度锁：

| 锁 | 保护什么 | witness rank |
|---|---|---|
| `bin->lock` | 一个 bin 分片的 `slabcur` / `slabs_nonfull` / `slabs_full` / `stats` | `WITNESS_RANK_BIN` |
| `arena->large_mtx` | `arena->large` 链表 | `WITNESS_RANK_ARENA_LARGE`（20） |
| `arena->extents_dirty.mtx` 等 | 三个 extent 池的堆与 LRU | `WITNESS_RANK_EXTENTS`（15） |
| `arena->extent_avail_mtx` | 空闲 `extent_t` 对象池 | `WITNESS_RANK_EXTENT_AVAIL`（16） |
| `arena->tcache_ql_mtx` | 本 arena 的 tcache 链表 | `WITNESS_RANK_TCACHE_QL`（13） |

关键在 `bin->lock` 的等级（`include/jemalloc/internal/witness.h:54`）：

```c
/* include/jemalloc/internal/witness.h:54 */
#define WITNESS_RANK_LEAF		0xffffffffU
#define WITNESS_RANK_BIN		WITNESS_RANK_LEAF
```

叶子 = 最高等级，规则是"拿了叶子锁之后不能再拿任何锁"。`bin_init()` 又用
`malloc_mutex_rank_exclusive` 注册它（`src/bin.c:69`），意味着同一时刻一个线程只能持有一个
`bin->lock`——正好避免跨 bin 死锁。拿锁的入口 `arena_bin_choose_lock()` 把"选分片 + 加锁"
合成一步：从 TSD 取 `binshard`，定位 `arena->bins[binind].bin_shards[binshard]`，再
`malloc_mutex_lock()`（`src/arena.c:1365`）。

`arena_slab_alloc_hard()` 开头的断言值得记住（`src/arena.c:1212`）：

```c
/* src/arena.c:1212 */
	witness_assert_depth_to_rank(tsdn_witness_tsdp_get(tsdn),
	    WITNESS_RANK_CORE, 0);
```

它断言"当前持有的 rank ≥ `WITNESS_RANK_CORE`（12）的锁数量为 0"。bin 的叶子等级远高于
12，所以这句等价于"任何 bin 锁都不能拿着"——§3.7 那些 `unlock ... lock` 窗口是锁层级强制的。

## 3.9 实验：盯着 64 字节的 bin 看 slab 边界

三个问题一起答：`nregs` 真的是 64 吗？第 65 次 `malloc` 会不会开新 slab？空出一块后
`slabs_nonfull` 会不会动？为了看清 bin 本身，先关掉 tcache、只留一个 arena：

```c
/* /tmp/exp/bin64.c */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <jemalloc/jemalloc.h>

#define BIN "stats.arenas.0.bins.4."

static uint64_t
stat(const char *n) {
	uint64_t v = 0;
	size_t len = sizeof(v);
	if (mallctl(n, &v, &len, NULL, 0) != 0) {	/* 长度必须与类型匹配 */
		perror(n);
		exit(1);
	}
	return v;
}

static void
snap(const char *tag, unsigned n) {
	uint64_t e = 1;
	if (mallctl("epoch", NULL, NULL, &e, sizeof(e)) != 0) {	/* 关键一步 */
		perror("epoch");
		exit(1);
	}
	printf("%-9s n=%-3u curregs=%-4llu nmalloc=%-4llu nslabs=%-2llu "
	    "curslabs=%-2llu nonfull=%-2llu nreslabs=%llu\n", tag, n,
	    (unsigned long long)stat(BIN "curregs"),
	    (unsigned long long)stat(BIN "nmalloc"),
	    (unsigned long long)stat(BIN "nslabs"),
	    (unsigned long long)stat(BIN "curslabs"),
	    (unsigned long long)stat(BIN "nonfull_slabs"),
	    (unsigned long long)stat(BIN "nreslabs"));
}

int
main(void) {
	void *p[130];
	snap("start", 0);
	for (unsigned i = 0; i < 130; i++) {
		p[i] = malloc(64);
		if (i == 0 || i == 63 || i == 64 || i == 127 || i == 128)
			snap("alloc", i + 1);
	}
	snap("alloc 130", 130);
	free(p[0]);		/* 只还最早那块 slab 里的一个 region */
	snap("free p[0]", 130);
	p[0] = malloc(64);
	snap("alloc again", 130);
	for (unsigned i = 0; i < 130; i++)
		free(p[i]);
	snap("free all", 130);
	return 0;
}
```

```bash
gcc -O2 -I /tmp/jemalloc-5.2.1/include -o /tmp/exp/bin64 /tmp/exp/bin64.c \
    -L /tmp/jemalloc-5.2.1/lib -ljemalloc -Wl,-rpath,/tmp/jemalloc-5.2.1/lib
MALLOC_CONF=narenas:1,tcache:false /tmp/exp/bin64
```

真实输出：

```text
start     n=0   curregs=0    nmalloc=0    nslabs=0  curslabs=0  nonfull=0  nreslabs=0
alloc     n=1   curregs=1    nmalloc=1    nslabs=1  curslabs=1  nonfull=0  nreslabs=0
alloc     n=64  curregs=64   nmalloc=64   nslabs=1  curslabs=1  nonfull=0  nreslabs=0
alloc     n=65  curregs=65   nmalloc=65   nslabs=2  curslabs=2  nonfull=0  nreslabs=0
alloc     n=128 curregs=128  nmalloc=128  nslabs=2  curslabs=2  nonfull=0  nreslabs=0
alloc     n=129 curregs=129  nmalloc=129  nslabs=3  curslabs=3  nonfull=0  nreslabs=0
alloc 130 n=130 curregs=130  nmalloc=130  nslabs=3  curslabs=3  nonfull=0  nreslabs=0
free p[0] n=130 curregs=129  nmalloc=130  nslabs=3  curslabs=3  nonfull=1  nreslabs=1
alloc again n=130 curregs=130  nmalloc=131  nslabs=3  curslabs=3  nonfull=1  nreslabs=1
free all  n=130 curregs=0    nmalloc=131  nslabs=3  curslabs=0  nonfull=0  nreslabs=1
```

逐行读：

1. **`n=1 → 64`**：`nslabs` 一直是 1，`curregs` 长到 64——一个 slab 有 64 个 region 的实测
   证据，与 §3.4 的 `4096/64` 对上。
2. **`n=65`**：`nslabs` 1→2，撞上了 `slabcur->nfree == 0`（§3.7 的 `arena_bin_malloc_hard`）。
   `nreslabs` 仍是 0：`slabs_nonfull` 是空的，没有旧 slab 可重用。`n=129` 再开一块。
3. **`free p[0]`**：`curregs` 129，但 `nonfull` 0→1、`nreslabs` 0→1。`p[0]` 属于最早那块
   slab（`sn` 最小），`arena_bin_lower_slab` 判定它比当前 `slabcur` 更老，于是换槽：
   第三块塞进 `slabs_nonfull`，第一块成为新 `slabcur`。
4. **`alloc again`**：`nmalloc` 131 但 `nslabs` 还是 3——命中 `slabcur`，没再向 extent 层要页。
5. **`free all`**：`curslabs` 掉到 0，三块都空了、被 `arena_slab_dalloc()` 从 bin 摘掉；
   `nslabs` 仍是 3（累计建过 3 块），页也没还给 OS（躺在 `arena->extents_dirty` 里等复用）。

两个坑。第一，**不写 `epoch` 读到的全是 0**：`stats.arenas.*` 是 ctl 层的缓存，只有往
`epoch` 写一次才触发 `ctl_refresh()`（`src/ctl.c:1624`）。第二，**`len` 必须与字段类型一致**：
`nmalloc`/`nslabs`/`nreslabs` 是 `uint64_t`（`src/ctl.c:3007`），`curregs`/`curslabs`/
`nonfull_slabs` 是 `size_t`（同文件 `:3013`），`arenas.narenas`/`nthreads` 是 `unsigned`
（`src/ctl.c:2496` 检查 `*oldlenp != sizeof(unsigned)`），传错长度得到 `EINVAL`。
去掉 `tcache:false` 后同样的序列变成 `nmalloc=192`、`free all` 后 `curregs=128`——bin 只看到
tcache 的 fill/flush，这正是 [第 4 章](./04-tcache.md) 的话题。

## 小结

1. arena 默认数量是 `ncpus * 4`（`src/jemalloc.c:1609`），本机 16 核 → 64 个，加 1 个 huge
   arena 共 65。目的只有一个：把同一把锁的竞争者分开。
2. 每个 arena 的固定开销约 41 KiB（`sizeof(arena_t) + 36 * sizeof(bin_t)`，debug 构建实测），
   代价是 arena 之间不能互相顶替空闲内存。
3. 首次分配走 `arena_choose_hard` 挑线程数最少的 arena，之后每次只读一次 TSD；重入期间
   固定用 arena 0。绑定 arena 时顺手把每个 bin 的分片号写进 TSD。
4. `bins_t` 只是指针，真正的 `bin_t` 按 `n_shards` 摊在 `arena_t` 后面一次性分配。
   **5.2.1 默认 `n_shards = 1`**，上限 64：分片功能存在但默认不启用。
5. `bin_info_t` 的三个数字来自 `bin_infos_init()`（`src/bin.c:14`）：`reg_size`、
   `slab_size = pgs << LG_PAGE`、`nregs = slab_size / reg_size`；5.2.1 里**没有**
   `arena_bin_run_size_calc`。
6. slab 的页里没有 header。`extent_t`（128 B）和它内部的 bitmap（`arena_slab_data_t`，
   固定 64 B）都住在 base 元数据区；64 B 的 bin 每个 slab 的成本是 192 B，占 4.7%。位图
   语义是**反的**（原始位 1 = 空闲、0 = 占用），`bitmap_sfu()` 找最低空闲位 = first-fit。
7. `slabcur` 独立于 `slabs_nonfull`（配对堆，按 `sn` 再地址排序，堆顶最老）和 `slabs_full`
   （链表，auto arena 下根本不记）；三态切换只在 `arena_bin_malloc_hard` 与
   `arena_bin_lower_slab` 里发生。
8. 5.2.1 没有 `arena->lock`。锁是"每个 bin 分片一把"，等级 `WITNESS_RANK_BIN` = 叶子，
   拿住它之后不许再拿任何锁，所以申请新 slab 前必须先放锁。

## 自测

1. 本机 8 核、`MALLOC_CONF` 什么都不设，`arenas.narenas` 读到多少？为什么不是 32？（见 §3.1）
2. 64 B 的 bin 一个 slab 有几个 region？既然 `nregs` 是 64，为什么 `arena_slab_data_t` 还要
   64 字节而不是 8 字节？（见 §3.5）
3. `bitmap[0] = 0xfffffffffffffffc` 时，下一次 `arena_slab_reg_alloc` 返回第几个 region？
   为什么不是第 0 个？（见 §3.6）
4. 一个 slab 的 `nfree` 从 0 变成 1 且它不是 `slabcur`，会走哪两行代码？如果它比 `slabcur`
   更老，`bin->slabcur` 会怎么变？（见 §3.7）
5. 实验里为什么必须往 `epoch` 写一次？不写会读到什么？（见 §3.9）

## 延伸

- 下一章：[第 4 章 · tcache](./04-tcache.md)：为什么 `bin->stats.curregs` 会大于用户实际
  持有的对象数，LIFO 栈和增量 GC 怎么把 bin 挡住。
- 相关源码：`include/jemalloc/internal/bin.h`（三个结构体）、`src/bin.c`（启动期建表）、
  `src/arena.c:270` 起（region 分配/反查）、`src/arena.c:1004` 起（三态与释放）、
  `include/jemalloc/internal/bitmap.h`（位图与 `bitmap_sfu`）、
  `include/jemalloc/internal/extent_structs.h:92`（`e_bits` 位域）；
  `src/ctl.c:461` 起是 `stats.arenas.<i>.bins.<j>.*` 的字段清单。
