---
title: "jemalloc 内存管理全景：从 malloc(33) 到 RSS"
date: 2026-12-03 15:00:00 -0600
categories: [c, memory]
tags: [c, jemalloc, memory, allocator, malloc, source-code]
description: >-
  以 jemalloc 5.2.1 源码为线索，把一个分配器拆成四层：线程缓存、arena 的 bin/slab、
  extent 账本、内核页。解释 size class 怎么量化、tcache 为什么能无锁、free 之后内存
  为何不还给内核，并给出每个结论的可复现实验。
---

> 源码：[jemalloc/jemalloc](https://github.com/jemalloc/jemalloc)，对照 **5.2.1**（commit `ea6b3e9`）。文中行号以该版本为准。
> 完整分章见仓库 [`jemalloc-notes/`](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/jemalloc-notes)，导航页：[jemalloc 源码研究](/learning/jemalloc/)。

`malloc` 只有两个函数，但把它写对很难。难点不在"拿一块内存"——一次 `mmap` 就够——而在于
**让成千上万次任意大小的申请与释放之间，地址空间保持可复用、多线程不互相等、元数据不失控**。
jemalloc 的答案可以压缩成一句话：

> 把请求量化成有限个标准尺寸，把线程隔离开，把缓存做成三层，把"还给内核"改成慢慢衰减。

下面按这四件事展开，每一条都给出源码位置和自己能跑的验证方法。

## 一、先量化：`malloc(33)` 拿到 48 字节

jemalloc 内部只承认有限个尺寸（x86_64 默认 232 个，其中 36 个是能从 slab 切小块的
small class）。请求会先"向上取整"到其中一个：

```c
/* src/jemalloc.c:2061（imalloc_body 里） */
	if (dopts->alignment == 0) {
		ind = sz_size2index(size);
		...
		usize = sz_index2size(ind);
```

`sz_size2index()`（`include/jemalloc/internal/sz.h:163`）在 `size <= 4096` 时查一张 513
字节的压缩表，否则用 `lg_floor` 加掩码现算：

```c
/* include/jemalloc/internal/sz.h:163 */
sz_size2index(size_t size) {
	if (likely(size <= SC_LOOKUP_MAXCLASS)) {
		return sz_size2index_lookup(size);
	}
	return sz_size2index_compute(size);
}
```

实测（用户看到的 `malloc_usable_size` 就是这个量化结果）：

```
malloc(    1) -> usable     8
malloc(    9) -> usable    16
malloc(   33) -> usable    48
malloc(  100) -> usable   112
malloc( 1000) -> usable  1024
malloc( 5000) -> usable  5120
malloc(20000) -> usable 20480
```

为什么是 8、16、32、48、64、80……而不是等差的？因为 jemalloc 把尺寸轴按 2 的幂切成
区间 `(base, 2*base]`，每个区间再等分成 4 份（`SC_LG_NGROUP = 2`），于是组内步长是
`base/4`：小尺寸步长固定（16），大尺寸步长按比例增长。这样每个尺寸类的"最坏浪费"都被
限制在 20% 左右（`sc.h` 顶部有 130 行注释推导这件事）。

代价是内部碎片：要 33 字节给 48 字节。收益是**后面所有结构都能用小整数下标索引**——
`arena->bins[36]`、`cache_bin_t bins_small[36]`、`extent_t` 里 8 个 bit 的 `szind`。

## 二、再分片：为什么默认 64 个 arena

单线程下一个全局堆最省内存；多线程下所有线程抢同一把锁，并行度直接打回串行。jemalloc
的做法是开多个 arena：

```c
/* src/jemalloc.c:1602 */
malloc_narenas_default(void) {
	if (ncpus > 1) {
		return ncpus << 2;      /* 4 × CPU 数 */
	} else {
		return 1;
	}
}
```

每个 arena 拥有自己的 bin、extent 链表和 decay 计时器。线程第一次分配时会绑定到一个
arena（`arena_choose`），之后尽量待在那里。于是并发分配落到不同的锁上。

代价是碎片不能跨 arena 复用：A arena 空着一堆 4 KiB 页，B arena 仍可能去 `mmap` 新内存。
这就是调优题而不是数学题——`MALLOC_CONF=narenas:1` 能省内存，但在高并发下会变慢。

## 三、分层缓存：让绝大多数请求停在最便宜的一层

```
线程私有            每 arena                   每 arena               内核
tcache          →   bin（slabcur/nonfull/full） →  extent 链表      →   pages
无锁 LIFO 栈        一把 bin->lock                dirty/muzzy/retained    mmap
```

**第一层：tcache。** 每个线程有一组 cache bin，每个 size class 一个"向下生长的指针栈"：

```c
/* include/jemalloc/internal/cache_bin.h:44（节选） */
struct cache_bin_s {
	cache_bin_sz_t low_water;   /* 上次 GC 以来的最小值 */
	cache_bin_sz_t ncached;     /* 当前缓存了多少个 */
	cache_bin_stats_t tstats;
	void **avail;               /* avail[-ncached, ... -1] 是可用对象 */
};
```

分配就是"`ncached` 减 1，返回 `avail[-ncached]`"，释放就是"压回去"。快路径在
`je_malloc` 里内联完成（`src/jemalloc.c:2323` 起），命中时只做几次分支加两次数组访问，
**不碰任何锁和共享结构**。

**第二层：arena 的 bin/slab。** tcache 空了会一次抓一把（`tcache_alloc_small_hard`，
`src/tcache.c:89`），抓不到就让 bin 找一块 slab：

```c
/* src/arena.c:1309 */
arena_bin_malloc_hard(...) {
	slab = arena_bin_nonfull_slab_get(tsdn, arena, bin, binind, binshard);
	...
	bin->slabcur = slab;
	return arena_slab_reg_alloc(slab, bin_info);
}
```

slab 就是"专门切给某个 size class 的连续页"，内部用位图记录哪些 region 已被占用
（`arena_slab_data_t`，64 B）。`slabcur` 是当前在切的 slab，切满就进 full 链表；释放出空位
的 slab 进 nonfull 堆，按地址排序，优先用地址最低的（局部性更好）。

**第三层：extent 账本。** slab 退役后不会立刻还给内核，而是变成 `dirty` extent 挂在
arena 上：

```c
/* src/arena.c:256 */
arena_extents_dirty_dalloc(...) {
	extents_dalloc(tsdn, arena, r_extent_hooks, &arena->extents_dirty, extent);
	if (arena_dirty_decay_ms_get(arena) == 0) {
		arena_decay_dirty(tsdn, arena, false, true);
	} else {
		arena_background_thread_inactivity_check(tsdn, arena, false);
	}
}
```

**第四层：内核。** 只有真的没有可复用的 extent 时才 `pages_map()`（`src/pages.c:179`），
即 `mmap`。归还也一样：默认 `dirty_decay_ms=10000`，脏页在 10 秒内被平滑地
`madvise(MADV_DONTNEED)` 掉，而不是在 `free` 返回前做系统调用。

## 四、`free` 之后内存去哪了

`free` 的路径是 `malloc` 的镜像，但有一个反直觉的地方：**它必须先知道这个指针有多大**。
jemalloc 的元数据不在对象头部（没有 header），所以只能靠 rtree 从地址反查 size class：

```c
/* src/jemalloc.c:2806（free_fastpath 节选） */
	if (!size_hint || config_cache_oblivious) {
		bool res = rtree_szind_slab_read_fast(tsd_tsdn(tsd), &extents_rtree,
		    rtree_ctx, (uintptr_t)ptr, &alloc_ctx.szind, &alloc_ctx.slab);
		if (!res || !alloc_ctx.slab) {
			return false;
		}
	}
	...
	if (!cache_bin_dalloc_easy(bin, bin_info, ptr)) {
		return false;
	}
```

然后：压回 tcache → 栈满则 `flush` 一半回 bin → bin 里 `nfree == nregs` 时整块 slab
退役成 dirty extent → decay 到期才归还内核。

这条链我写了个 gdb 断点计数的实验（第 6 章有完整脚本），单线程、`narenas:1`，实测：

```
alloc64        slowM=0   fill=0  binhard=0  slabhard=0  extent=0  pagemap=0  flush=0  bindalloc=0
free64         slowM=0   fill=0  binhard=0  slabhard=0  extent=0  pagemap=0  flush=0  bindalloc=0
alloc300       slowM=5   fill=4  binhard=4  slabhard=4  extent=4  pagemap=0  flush=0  bindalloc=0
free300        slowM=0   fill=0  binhard=0  slabhard=0  extent=0  pagemap=0  flush=3  bindalloc=192
```

读法：64 次 `malloc(64)` **一次都没进 arena**（全是 tcache 命中）；300 次才补 4 次货，
而且没再 `mmap`（复用 dirty/retained extent）；300 次 free 触发 3 次 flush，把 192 个
region 还给 bin。这就是"分层"两个字的全部意义。

## 五、代价与调优：jemalloc 不是免费的

小程序的 stats 会暴露固定开销（真实输出）：

```
"stats": {
    "allocated": 169960,     // 用户真正在用
    "active": 221184,
    "metadata": 4512840,     // 元数据 4.3 MiB
    "resident": 4710400,
    "mapped": 6512640,
    "retained": 1875968
}
```

关键数字都在代码里：

| 开销 | 大小 | 位置 |
|---|---|---|
| 每个 extent 的元数据 | 128 B | `sizeof(extent_t)` |
| 每个 slab 的位图 | 64 B | `arena_slab_data_t` |
| 每个线程的 tcache | 5704 B + 指针栈 | `sizeof(tcache_t)` |
| 每个 arena | 约 29.5 KiB | `sizeof(arena_t)` |
| 默认 arena 数 | 4 × CPU | `malloc_narenas_default` |

所以"短命的小进程"用 jemalloc 不一定划算，而"线程多、分配模式复杂、长期运行"的进程
收益最大。具体怎么调、怎么看 stats、怎么用 profiling 找泄漏，见第 7 章。

## 六、一个必须知道的坑

**别用 `--enable-debug` 的构建测性能。** debug 构建默认打开 junk fill，会把全局
`malloc_slow` 置真，于是每个线程的 TSD 状态变成 `tsd_state_nominal_slow`，`tsd_fast()`
返回假——整条快路径失效。同一个 gdb 计数实验，release 构建是 `slowM=1/64`，debug 构建
是 `slowM=64/64`，差了整整一个数量级。

## 七、往下再走一层：它脚下的内核

到这里，`malloc` 的四层结构已经走完。但"内存管理"还有两段没讲：**它向谁要页**，以及**出了问题怎么查**。
补上的三个章节里，最值得先知道的几个实测结论：

- `mmap` 512 MiB 只花 64 kB（建 VMA，实测 1.7 µs），`VmRSS` 一动不动；要等第一次访问触发缺页
  才真正分配。`malloc(64)+free` 5.7 ns vs `mmap+munmap` 1.7 µs——这就是分配器存在的全部理由。
- `THP=always` 下抹 64 MiB 只有 **34 次**缺页（关掉是 16384 次），但一个 4 KiB 的写会占满 2 MiB：
  实测算到一个 512 MiB 的映射 `AnonHugePages` 全额 524288 kB。
- 页表本身是内存：64 GiB 地址空间每 2 MiB 只碰一页，用户数据 128 MiB，`VmPTE` 也是 128 MiB。
  "堆很大但用得稀疏"的进程，RSS 里一半可能是页表。
- `fork` 之后 `Pss` 才是真相：父子各 32 MiB（共享 64 MiB），子进程写满每页后 `Pss` 回到全额。
  Rails/Redis 的 fork 模型能不能省内存，只能看这个指标。
- `MADV_DONTNEED` 立刻掉 RSS（264 MB → 2 MB），`MADV_FREE` 只打标记（RSS 不动）：
  所有"归还内存"策略的分水岭。
- 内核只有两种分配器：buddy（按 2 的幂分裂/合并的连续页）与 slab/slub（内核对象）。
  抹 4 GiB 内存会把 `Normal` 区的 order-9 块从 154 块吃到 0，`munmap` 后碎页回来了但高阶块拼不回去。
- 容器的 `memory.current` 包含 slab 与页表；"RSS 涨了但堆没涨"的三种常见答案是 page cache、
  页表、THP。`Slab` 涨不叫泄漏，`SUnreclaim` 单调涨才叫泄漏。
- 同样的"400 MiB 分配完再全 free"：glibc 不 trim 就一直挂着 411 MB，`malloc_trim(0)` 后 2 MB；
  jemalloc 默认 `dirty_decay_ms:10000` 保留 127 MB，设成 0 后 4.9 MB。

详细推导与可复现实验见仓库内的后三章：
[系统调用层](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/08-syscall-vma-fault.md)、
[内核侧分配](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/09-kernel-allocators.md)、
[工程实践](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/10-fragmentation-tuning.md)。

## 系列目录

1. [全景：jemalloc 到底在管理什么](/learning/jemalloc/) — 本文
2. [size class：把任意请求折成"标准尺寸"](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/02-size-class.md)
3. [arena / bin / slab：内存真正被切开的地方](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/03-arena-bin-slab.md)
4. [线程缓存 tcache](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/04-tcache.md)
5. [extent 与元数据](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/05-extent-metadata.md)
6. [一次 malloc / free 的完整旅程](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/06-alloc-free-path.md)
7. [调优与排错](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/07-tuning-debug.md)
8. [系统调用层：mmap、brk、缺页与 COW](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/08-syscall-vma-fault.md)
9. [内核侧：buddy、slab/slub、page cache 与 cgroup](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/09-kernel-allocators.md)
10. [工程实践：碎片、泄漏、选型与调优](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/10-fragmentation-tuning.md)

## 复现环境

```bash
git clone --depth 1 --branch 5.2.1 https://github.com/jemalloc/jemalloc.git
cd jemalloc
./autogen.sh && ./configure --enable-prof --enable-stats --disable-debug
make -j"$(nproc)"
```

本文所有数字（尺寸表、stats、gdb 计数）都来自这台机器上的这次构建；换平台或换版本需要
重新核对。读 allocator 源码最大的收获不是记住函数名，而是**知道每一步代价是多少、
以及怎么自己量出来**。

<!-- source-index:begin -->

## 源码索引

对照版本：[`jemalloc/jemalloc@ea6b3e9`](https://github.com/jemalloc/jemalloc/tree/ea6b3e9)（jemalloc 5.2.1）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `include/jemalloc/internal/sz.h` | L163 | [查看](https://github.com/jemalloc/jemalloc/blob/ea6b3e9/include/jemalloc/internal/sz.h#L163) |
| `src/jemalloc.c` | L2323 | [查看](https://github.com/jemalloc/jemalloc/blob/ea6b3e9/src/jemalloc.c#L2323) |
| `src/tcache.c` | L89 | [查看](https://github.com/jemalloc/jemalloc/blob/ea6b3e9/src/tcache.c#L89) |
| `src/pages.c` | L179 | [查看](https://github.com/jemalloc/jemalloc/blob/ea6b3e9/src/pages.c#L179) |

<!-- source-index:end -->
