# 第 6 章 · 一次 malloc / free 的完整旅程

> 对照源码：**jemalloc 5.2.1**（commit `ea6b3e9`）。文中 `src/xxx.c:123` 形式的行号均以该版本为准。
> 系列导航：[jemalloc 源码笔记](./README.md)。上一章：[第 5 章 · extent 与元数据](./05-extent-metadata.md)。

## 本章要回答的问题

1. `malloc(64)` 从进入 libjemalloc 到拿到指针，中间到底经过哪几个函数？
2. 同样一次调用，什么时候是"几条指令"，什么时候要拿锁、切 slab、甚至 `mmap`？
3. `free(ptr)` 为什么几乎不需要知道 `ptr` 有多大？它怎么知道自己该回哪张表？
4. 一个 region 从 slab 到 tcache 再到 dirty extent、最后还给内核，中间经过哪些站？
5. 为什么用 `--enable-debug` 构建的 jemalloc 会把整条快路径关掉？

## 读完你会知道

- 两条快路径（malloc 命中 tcache、free 命中 tcache）的精确条件；
- 慢路径上 12 个函数的分工，以及每一步付出什么代价；
- 一个 64 字节对象从分配、释放、到 slab 退役的完整生命周期；
- 怎么用 gdb 断点计数把"教科书调用链"变成自己机器上的实测数字。

---

## 6.1 先把地图挂到墙上

jemalloc 的调用图乍看很吓人，但真正的分叉只有两处：**入口要不要绕过全部内部逻辑**，
和**尺寸落在 small / large / 超大 哪个区间**。

```
        je_malloc(size)                          je_free(ptr)
              |                                       |
   size<=4096 且 tcache 命中?                  tcache 命中?
        /            \                            /         \
      是              否                        是           否
       |               v                        |             v
  弹出 avail[-1]   malloc_default()         压回 avail    free_default()
   (≈10 条指令)         |                                  (≈10 条指令)
                        v                                       v
                   imalloc_body                            ifree()
                        |                                       |
                        v                                       v
                  arena_malloc  ---- small / large ---->   arena_dalloc
                        |                                       |
              ┌─────────┴─────────┐                    ┌────────┴────────┐
              v                   v                    v                 v
      tcache_alloc_small   tcache_alloc_large   tcache_dalloc_small  large_dalloc
      (miss 才继续)         (miss 才继续)        (满了才 flush)       (extent 层)
```

两条快路径就是本章的全部戏剧冲突：**命中时一切都在线程私有的数组里完成，不碰锁、不碰
rtree、不碰任何共享结构**；没命中时才一层层往下走。$6.13 的实验会证明这一点：64 次
`malloc(64)` 里，只有 1 次真正进入了 slow path。

---

## 6.2 malloc 入口：`je_malloc` 的内联快路径

导出的 `malloc` 符号其实就是 `je_malloc`（`src/jemalloc.c:2323`），它被 `JEMALLOC_ATTR`
标注为 `malloc` 类函数，编译器可以据此做别名分析。

```c
/* src/jemalloc.c:2322（节选） */
JEMALLOC_ATTR(malloc) JEMALLOC_ALLOC_SIZE(1)
je_malloc(size_t size) {
	LOG("core.malloc.entry", "size: %zu", size);

	if (tsd_get_allocates() && unlikely(!malloc_initialized())) {
		return malloc_default(size);
	}

	tsd_t *tsd = tsd_get(false);
	if (unlikely(!tsd || !tsd_fast(tsd) || (size > SC_LOOKUP_MAXCLASS))) {
		return malloc_default(size);
	}

	tcache_t *tcache = tsd_tcachep_get(tsd);
	if (unlikely(ticker_trytick(&tcache->gc_ticker))) {
		return malloc_default(size);
	}
	/* ... 见下 */
}
```

四个放弃快路径的条件，每一个都有明确含义：

| 条件 | 什么时候成立 | 为什么快路径做不了 |
|---|---|---|
| `malloc_initialized()` 为假 | 极早期（构造函数之前） | arena/base 还没建好 |
| `tsd == NULL` | TSD 尚未初始化失败 | 没有线程私有状态 |
| `!tsd_fast(tsd)` | 线程处于 `nominal_slow` 状态 | 该线程被全局/局部标记为"必须走慢路径" |
| `size > SC_LOOKUP_MAXCLASS` | 请求超过 4096 | 快路径只覆盖查表范围内的 small class |
| `ticker_trytick()` 返回真 | 每 `TCACHE_GC_INCR`=228 次分配一次 | 该做 tcache 增量 GC 了 |

满足条件后继续（同一函数，`:2341` 起）：

```c
/* src/jemalloc.c:2341（节选） */
	szind_t ind = sz_size2index_lookup(size);
	size_t usize;
	if (config_stats || config_prof) {
		usize = sz_index2size(ind);
	}
	/* Fast path relies on size being a bin. I.e. SC_LOOKUP_MAXCLASS < SC_SMALL_MAXCLASS */
	assert(ind < SC_NBINS);
	assert(size <= SC_SMALL_MAXCLASS);
	/* ... profiling 采样检查（编译期 config_prof 才存在） ... */

	cache_bin_t *bin = tcache_small_bin_get(tcache, ind);
	bool tcache_success;
	void* ret = cache_bin_alloc_easy(bin, &tcache_success);

	if (tcache_success) {
		if (config_stats) {
			*tsd_thread_allocatedp_get(tsd) += usize;
			bin->tstats.nrequests++;
		}
		/* ... */
		return ret;          /* 快路径成功 */
	}
	return malloc_default(size);   /* 空栈：走慢路径 */
```

`cache_bin_alloc_easy()` 就是第 4 章里那个"一次比较 + 一次减法"的实现
（`include/jemalloc/internal/cache_bin.h:88`）。注意 `assert(ind < SC_NBINS)` 这行注释：
**快路径只服务 slab 类**，因为 `SC_LOOKUP_MAXCLASS(4096) < SC_SMALL_MAXCLASS(14336)`，
能查表的一定是 small。

失败时是 `return malloc_default(size)` 而不是 `goto`：编译器把这次调用编译成尾调用
（tail call），不额外压栈，也不用保存调用者寄存器——源码注释在 `src/jemalloc.c:2314` 起
解释了原因。这是 jemalloc 让"快慢路径共享同一条慢路径入口"的手法：快路径只写一遍
判定，慢路径只有一份实现。

> 小实验：把 `malloc(64)` 的返回值存进 `volatile` 指针，否则 GCC 会把整对
> `malloc/free` 优化掉，gdb 里一个断点都不会命中——第一次做这个实验时笔者就被坑了。

---

## 6.3 慢路径入口：`malloc_default → imalloc_body`

```c
/* src/jemalloc.c:2271（节选） */
malloc_default(size_t size) {
	void *ret;
	static_opts_t sopts;
	dynamic_opts_t dopts;

	static_opts_init(&sopts);
	dynamic_opts_init(&dopts);
	sopts.null_out_result_on_error = true;
	sopts.set_errno_on_error = true;
	sopts.oom_string = "<jemalloc>: Error in malloc(): out of memory\n";
	dopts.result = &ret;
	dopts.num_items = 1;
	dopts.item_size = size;

	imalloc(&sopts, &dopts);
	/* ... hook ... */
	return ret;
}
```

这里出现了 jemalloc 5 的一个工程技巧：`static_opts_t` 装**编译期就能确定**的策略
（失败是否置 `errno`、是否允许溢出、要不要 `usize`），`dynamic_opts_t` 装**运行期**值
（大小、对齐、指定 arena / tcache）。`malloc` / `calloc` / `memalign` / `realloc` 全部
复用同一个 `imalloc()`，差别只在这两个结构体的字段。

`imalloc()`（`src/jemalloc.c:2246`）负责 TSD 初始化与重入保护，然后交给
`imalloc_body()`（`:2028`）。后者是整个分配器的"总调度室"，做四件事：

```c
/* src/jemalloc.c:2061（节选） */
	if (dopts->alignment == 0) {
		ind = sz_size2index(size);
		if (unlikely(ind >= SC_NSIZES)) {
			goto label_oom;
		}
		if (config_stats || (config_prof && opt_prof) || sopts->usize) {
			usize = sz_index2size(ind);
			dopts->usize = usize;
		}
	} else {
		/* ... 对齐路径：sz_sa2u(size, alignment) ... */
	}
```

| 阶段 | 代码 | 作用 |
|---|---|---|
| 尺寸计算 | `compute_size_with_overflow()`（`:2049`） | `calloc(nmemb,size)` 溢出检查 |
| 对齐校验 | `:2054` 一带的 `dopts->alignment` 检查 | 非 2 的幂或小于最小对齐直接失败 |
| 量化 | `sz_size2index()` / `sz_sa2u()` | 得到 `ind`（以及按需的 `usize`） |
| 重入降级 | `:2101` 一带 | 重入期间强制 `arena 0`、禁用 tcache |
| 采样 | `config_prof` 分支 | 决定普通分配还是采样分配 |
| 交给下层 | `imalloc_no_sample()`（`:2149`） | 填 tcache/arena 指针后调 `iallocztm()` |

`imalloc_no_sample()`（`src/jemalloc.c:1912`）是最容易被忽略但很重要的一步：

```c
/* src/jemalloc.c:1932 */
	/* Fill in the arena. */
	if (dopts->arena_ind == ARENA_IND_AUTOMATIC) {
		/*
		 * In case of automatic arena management, we defer arena
		 * computation until as late as we can, hoping to fill the
		 * allocation out of the tcache.
		 */
		arena = NULL;
	} else {
		arena = arena_get(tsd_tsdn(tsd), dopts->arena_ind, true);
	}
```

"把 arena 计算推迟到最后一刻"——因为 tcache 命中时根本用不到 arena。把
`arena == NULL` 一路传下去，`arena_choose()` 只会在真正需要时才被调用（`arena_malloc_hard`
里）。这是 jemalloc 省掉一次 `tsd` 读取和一次 arena 选择的手法。

然后 `iallocztm()`（`include/jemalloc/internal/jemalloc_internal_inlines_c.h:42`）转调
`arena_malloc()`。

---

## 6.4 三岔口：`arena_malloc`

```c
/* include/jemalloc/internal/arena_inlines_b.h:159（节选） */
arena_malloc(tsdn_t *tsdn, arena_t *arena, size_t size, szind_t ind, bool zero,
    tcache_t *tcache, bool slow_path) {
	if (likely(tcache != NULL)) {
		if (likely(size <= SC_SMALL_MAXCLASS)) {
			return tcache_alloc_small(tsdn_tsd(tsdn), arena,
			    tcache, size, ind, zero, slow_path);
		}
		if (likely(size <= tcache_maxclass)) {
			return tcache_alloc_large(tsdn_tsd(tsdn), arena,
			    tcache, size, ind, zero, slow_path);
		}
		/* (size > tcache_maxclass) case falls through. */
	}
	return arena_malloc_hard(tsdn, arena, size, ind, zero);
}
```

三个区间，三套玩法：

| 区间 | 边界（x86_64 默认） | 每次分配的单位 | 缓存者 |
|---|---|---|---|
| small | ≤ 14336（`SC_SMALL_MAXCLASS`） | slab 里的 region | tcache `bins_small[]` |
| large | ≤ 32768（`tcache_maxclass`） | 一个 extent | tcache `bins_large[]`，每类最多 20 个 |
| 更大 | ≤ `SC_LARGE_MAXCLASS` | 一个 extent | 不进 tcache，直接走 arena |
| huge | > `SC_LARGE_MAXCLASS` | 直接 `mmap` | 不缓存 |

于是"一次 malloc 走了几个函数"取决于两件事：**size 落在哪一段**，**tcache 有没有货**。

---

## 6.5 small 且 tcache 空：一路走到 `mmap`

`tcache_alloc_small()`（`include/jemalloc/internal/tcache_inlines.h:42`）先在 cache bin 里
弹一次；弹不到才调用 `tcache_alloc_small_hard()`（`src/tcache.c:89`）：

```c
/* src/tcache.c:89（节选） */
tcache_alloc_small_hard(tsdn_t *tsdn, arena_t *arena, tcache_t *tbin_cache,
    cache_bin_t *tbin, szind_t binind, bool *tcache_success) {
	void *ret;

	assert(tcache->arena != NULL);
	arena_tcache_fill_small(tsdn, arena, tcache, tbin, binind,
	    config_prof ? tcache->prof_accumbytes : 0);
	if (config_prof) {
		tcache->prof_accumbytes = 0;
	}
	ret = cache_bin_alloc_easy(tbin, tcache_success);
	return ret;
}
```

`arena_tcache_fill_small()`（`src/arena.c:1381`）负责"一次抓一把"填进 cache bin；如果
bin 里的 slab 也没空位，就会进入真正的 slab 分配：

```c
/* src/arena.c:1312（节选） */
arena_bin_malloc_hard(tsdn_t *tsdn, arena_t *arena, bin_t *bin, szind_t binind,
    unsigned binshard) {
	bin_info = &bin_infos[binind];
	if (!arena_is_auto(arena) && bin->slabcur != NULL) {
		arena_bin_slabs_full_insert(arena, bin, bin->slabcur);
		bin->slabcur = NULL;
	}
	slab = arena_bin_nonfull_slab_get(tsdn, arena, bin, binind, binshard);
	if (bin->slabcur != NULL) {
		/* 另一个线程在放锁期间换过 slabcur */
		if (extent_nfree_get(bin->slabcur) > 0) {
			void *ret = arena_slab_reg_alloc(bin->slabcur, bin_info);
			if (slab != NULL) {
				/* 刚拿到的 slab 要么还回去，要么降级 */
			}
			return ret;
		}
		arena_bin_slabs_full_insert(arena, bin, bin->slabcur);
		bin->slabcur = NULL;
	}
	if (slab == NULL) {
		return NULL;
	}
	bin->slabcur = slab;
	return arena_slab_reg_alloc(slab, bin_info);
}
```

四个要点：

1. 手动创建的 arena（`!arena_is_auto`）不复用 `slabcur`，每次先把它塞进 full 表；
2. `arena_bin_nonfull_slab_get()` 内部会**放掉 bin 锁**去要新 slab，回来必须重新检查
   `slabcur` 是否被别人改过；
3. 如果别人已经准备好可用的 `slabcur`，就直接从它切一个 region，并把刚拿到的 `slab`
   按"刚被释放过"的方式处理（全空就直接退役，否则 `arena_bin_lower_slab`）；
4. 一切顺利时才是最常见的那条：`bin->slabcur = slab; arena_slab_reg_alloc()`。

而 `arena_bin_nonfull_slab_get()`（`src/arena.c:1266`）→ `arena_slab_alloc()`
（`:1229`）→ 先问 arena 的 dirty / muzzy 链表（`extents_alloc()`，`src/extent.c:537`），
都拿不到才 `arena_slab_alloc_hard()`（`:1206`）→ `extent_alloc_wrapper()`
（`src/extent.c:1531`）→ `extent_alloc_core()` → `pages_map()`（`src/pages.c:179`）→ `mmap`。

整条链画出来是：

```
tcache_alloc_small            tcache_inlines.h:42   弹 cache bin（命中就结束）
  └─ tcache_alloc_small_hard  tcache.c:89           抓一把
       └─ arena_tcache_fill_small  arena.c:1381      需要 region
            └─ arena_bin_malloc_hard arena.c:1309    需要 slab
                 └─ arena_bin_nonfull_slab_get arena.c:1266
                      └─ arena_slab_alloc          arena.c:1229
                           ├─ extents_alloc(dirty)  extent.c:537   回收旧 slab
                           └─ arena_slab_alloc_hard arena.c:1206   新内存
                                └─ extent_alloc_wrapper extent.c:1531
                                     └─ extent_alloc_core
                                          └─ pages_map   pages.c:179 → mmap
```

这条链有多贵？第 3 章说过：`bin->lock` 只在 `arena_bin_malloc_hard` 这一段持有，而且
分配新 slab 时会把锁**放掉**再 `mmap`（`src/arena.c:1272` 的 `malloc_mutex_unlock` 与
`/******/` 之间的注释），避免在持锁期间做系统调用。

---

## 6.6 large：一个 extent 就是一次分配

超过 `SC_SMALL_MAXCLASS` 后不再有 region 概念，一个 extent 直接对应一个用户对象：

```c
/* src/arena.c:1514（节选） */
arena_malloc_hard(tsdn_t *tsdn, arena_t *arena, size_t size, szind_t ind,
    bool zero) {
	assert(!tsdn_null(tsdn) || arena != NULL);

	if (likely(!tsdn_null(tsdn))) {
		arena = arena_choose_maybe_huge(tsdn_tsd(tsdn), arena, size);
	}
	if (unlikely(arena == NULL)) {
		return NULL;
	}

	if (likely(size <= SC_SMALL_MAXCLASS)) {
		return arena_malloc_small(tsdn, arena, ind, zero);
	}
	return large_malloc(tsdn, arena, sz_index2size(ind), zero);
}
```

`large_malloc()`（`src/large.c:14`）→ `large_palloc()`（`:21`）→
`arena_extent_alloc_large()`（`src/arena.c:428`）→ `extent_alloc_wrapper()`。
与 small 的区别只有一处：**没有 slab，也没有 bin 锁**，只有一张
`arena->extent_avail` 和 dirty/muzzy 链表在竞争。

`arena_choose_maybe_huge()`（`include/jemalloc/internal/arena_inlines_b.h:17`）在自动选
arena 且 `size >= oversize_threshold` 时会把请求交给专门的 huge arena
（`arena_choose_huge()`），避免巨型分配把某个普通 arena 的地址空间与脏页搞乱。

---

## 6.7 free 快路径：十行代码里没有任何共享状态

```c
/* src/jemalloc.c:2805（节选） */
bool
free_fastpath(void *ptr, size_t size, bool size_hint) {
	tsd_t *tsd = tsd_get(false);
	if (unlikely(!tsd || !tsd_fast(tsd))) {
		return false;
	}

	tcache_t *tcache = tsd_tcachep_get(tsd);
	alloc_ctx_t alloc_ctx;
	if (!size_hint || config_cache_oblivious) {
		rtree_ctx_t *rtree_ctx = tsd_rtree_ctx(tsd);
		bool res = rtree_szind_slab_read_fast(tsd_tsdn(tsd), &extents_rtree,
		    rtree_ctx, (uintptr_t)ptr, &alloc_ctx.szind, &alloc_ctx.slab);
		if (!res || !alloc_ctx.slab) {
			return false;      /* rtree 未命中或不是 slab：交给慢路径 */
		}
	} else {
		/* sdallocx 给了 size：省掉 rtree，直接用 size 反推 szind */
		if (size > SC_LOOKUP_MAXCLASS || (((uintptr_t)ptr & PAGE_MASK) == 0)) {
			return false;
		}
		alloc_ctx.szind = sz_size2index_lookup(size);
	}

	if (unlikely(ticker_trytick(&tcache->gc_ticker))) {
		return false;
	}

	cache_bin_t *bin = tcache_small_bin_get(tcache, alloc_ctx.szind);
	cache_bin_info_t *bin_info = &tcache_bin_info[alloc_ctx.szind];
	if (!cache_bin_dalloc_easy(bin, bin_info, ptr)) {
		return false;
	}
	/* ... stats ... */
	return true;
}
```

这里有三个值得记住的细节：

1. **`free()` 必须自己查 size class**。指针不带头部（第 5 章），只能靠 rtree 反查
   `szind`；`rtree_szind_slab_read_fast` 命中 TSD 里的 `rtree_ctx` 缓存时只需两次内存
   访问（见 5.3）。
2. **`sdallocx(ptr, size)` 可以跳过 rtree**。这是为什么 `size_hint` 参数存在：调用方
   已经知道大小，jemalloc 就不必再查。
3. **页对齐的指针直接走慢路径**。因为采样对象（prof 采样）总是页对齐的，且大对象也是
   页对齐的，所以 `(ptr & PAGE_MASK) == 0` 是一个便宜的"可能不是 small"判据。

`je_free()`（`src/jemalloc.c:2863`）只做一件事：`free_fastpath()` 失败就调
`free_default()`。`free_default()`（`:2771`）拿到 tcache 后交给 `ifree()`（`:2556`），
而 `ifree()` 的第一件事仍然是**查 rtree**：

```c
/* src/jemalloc.c:2568 */
	alloc_ctx_t alloc_ctx;
	rtree_ctx_t *rtree_ctx = tsd_rtree_ctx(tsd);
	rtree_szind_slab_read(tsd_tsdn(tsd), &extents_rtree, rtree_ctx,
	    (uintptr_t)ptr, true, &alloc_ctx.szind, &alloc_ctx.slab);
	assert(alloc_ctx.szind != SC_NSIZES);
```

拿到 `szind` 和 `slab` 标志后，`idalloctm()`（`jemalloc_internal_inlines_c.h:104`）→
`arena_dalloc()`（`arena_inlines_b.h:286`）就按 `slab` 分成两条路。

---

## 6.8 small 释放：先塞回 tcache，满了才回 arena

```c
/* include/jemalloc/internal/arena_inlines_b.h:261（节选） */
	if (likely(slab)) {
		/* Small allocation. */
		tcache_dalloc_small(tsdn_tsd(tsdn), tcache, ptr, szind, slow_path);
	} else {
		arena_dalloc_large(tsdn, ptr, tcache, szind, slow_path);
	}
```

`tcache_dalloc_small()`（`tcache_inlines.h:164`）几乎是 `cache_bin_dalloc_easy()` 的
薄封装，唯一的分支是"栈满了"：

```c
/* include/jemalloc/internal/tcache_inlines.h:204（节选） */
	if (unlikely(bin->ncached == bin_info->ncached_max)) {
		tcache_bin_flush_small(tsd, tcache, bin, binind,
		    (bin_info->ncached_max >> 1));
	}
```

**满了不是清空，而是倒一半**（`ncached_max >> 1`）。第 4 章讲过理由：留一半让热对象
继续留在本地，倒一半让别的线程有机会复用。

`tcache_bin_flush_small()`（`src/tcache.c:134`）里最脏的一段是"对象可能属于另一个
arena/bin 分片"——它按 `extent_arena_ind_get()` + `extent_binshard_get()` 分组，能一次
刷完的就刷，不能的留在栈里下一轮再刷（`ndeferred`）。刷到 arena 的部分会调用
`arena_dalloc_bin_junked_locked()`（`src/arena.c:1714`），最终落到
`arena_dalloc_bin_locked_impl()`（`:1686`）：

```c
/* src/arena.c:1695（节选） */
	arena_slab_reg_dalloc(slab, slab_data, ptr);
	unsigned nfree = extent_nfree_get(slab);
	if (nfree == bin_info->nregs) {
		arena_dissociate_bin_slab(arena, slab, bin);
		arena_dalloc_bin_slab(tsdn, arena, slab, bin);
	} else if (nfree == 1 && slab != bin->slabcur) {
		arena_bin_slabs_full_remove(arena, bin, slab);
		arena_bin_lower_slab(tsdn, arena, slab, bin);
	}
```

这三行就是第 3 章那个三态图的全部代码：

| 释放后 `nfree` | 含义 | 动作 |
|---|---|---|
| `0 < nfree < nregs` | slab 还有人用 | 什么都不做（若在 full 表里且刚空出 1 个，则移回 nonfull） |
| `nfree == 1` 且不是 `slabcur` | 曾经满、现在刚有一个空位 | `arena_bin_lower_slab()`：可能成为新的 `slabcur` |
| `nfree == nregs` | slab 全空 | `arena_dissociate_bin_slab()` + `arena_dalloc_bin_slab()`：整块退役 |

`arena_dalloc_bin_slab()`（`src/arena.c:1644`）**先把 bin 锁放掉**再调
`arena_slab_dalloc()`（`:1005`），后者把整块 extent 挂到 `arena->extents_dirty`：

```c
/* src/arena.c:255（节选） */
void
arena_extents_dirty_dalloc(tsdn_t *tsdn, arena_t *arena,
    extent_hooks_t **r_extent_hooks, extent_t *extent) {
	extents_dalloc(tsdn, arena, r_extent_hooks, &arena->extents_dirty, extent);
	if (arena_dirty_decay_ms_get(arena) == 0) {
		arena_decay_dirty(tsdn, arena, false, true);
	} else {
		arena_background_thread_inactivity_check(tsdn, arena, false);
	}
}
```

此刻内存并没有还给内核，只是从 `active` 变成 `dirty`。真正归还发生在第 5 章的 decay
线程/计时器里：`dirty → muzzy → retained → munmap`（`opt_retain` 为真时保留）。

---

## 6.9 大块释放：走 extent 层

`arena_dalloc_large()`（`arena_inlines_b.h:270`）先看 size class 是否还在
`tcache` 覆盖范围内（`szind < nhbins`）：在就进 `tcache_dalloc_large()`，不在就直接
`large_dalloc()`（`src/large.c:360`）→ `extent_dalloc_wrapper()`（`src/extent.c:1807`）
→ 要么进 dirty 链表，要么直接 `extent_dalloc_default`（`munmap`）。

大块不进 tcache 的原因很简单：一个 extent 就是整个对象，缓存它的收益（省一次
mmap/purge）远小于风险（32 KiB 以上对象把 tcache 撑爆）。但 ≤ `tcache_maxclass`
（默认 32768）的对象仍会享受 20 个名额的缓存。

---

## 6.10 realloc 与 malloc_usable_size

- `je_realloc()`（`src/jemalloc.c:2653`）→ `iralloc()` → 先试 `arena_ralloc()`
  （`src/arena.c:1800`）：small 对象只要新旧 size class 相同就原地返回；large 对象尝试
  在原 extent 上 `shrink/expand`（`large_ralloc_no_move`，`src/large.c:219`），失败才
  "malloc + memcpy + free"。
- `je_malloc_usable_size()`（`src/jemalloc.c:3722`）→ `arena_salloc()`
  （`arena_inlines_b.h:185`）→ `rtree_szind_read()` → `sz_index2size()`。这是一次 rtree
  查询，不是常量时间，但**永远是正确值**——因为元数据不在对象头部。

---

## 6.11 每一跳的成本

把上面所有路径按"要不要碰共享状态"重排成一张表，就能看出 jemalloc 的成本模型：

| 路径 | 分支 | 内存访问 | 锁/原子 | 典型场景 |
|---|---|---|---|---|
| malloc 快路径 | 4 次判断 + 1 次栈非空 | 1 次 cache bin 读 + 1 次指针读 | 无 | 热循环里反复 malloc 同类尺寸 |
| malloc → tcache fill | + 1 次调用 | cache bin 批量写 | 无 | 每 64 次左右一次 |
| malloc → arena bin | + bin 锁 | slab 位图扫描 | `bin->lock` | tcache 刚被 flush 过 |
| malloc → 新 slab | + extent 链表遍历 | rtree 写、位图初始化 | `bin->lock`（中途释放） | 负载爬坡 |
| malloc → mmap | + 系统调用 | 页表操作 | 内核锁 | 首次触达新内存 |
| free 快路径 | 3 次判断 | rtree（TSD 缓存命中） | 无 | 与 malloc 快路径对称 |
| free → tcache flush | + 1 次调用 | 批量写回 arena | `bin->lock` | 每 64 次左右一次 |
| free → slab 退役 | + 链表操作 | extent 状态变更 | `bin->lock` | slab 全空 |

记住一句话：**jemalloc 快路径的代价是"几次分支 + 两次数组访问"，慢路径的代价是
"一次 rtree 查询 + 一把细粒度锁"。** 这也解释了为什么它把 tcache 结构放在线程私有
内存里、把 cache bin 的 `avail` 指针做成向下生长——都是为了让快路径少碰一次缓存行。

---

## 6.12 实验：用 gdb 断点数出每一步

源码里的调用链是"读"来的，真正的证据要自己数。原理：在关键函数上打断点并让 gdb 自动
累加计数，在程序里的 `phase()` 标记处打印并清零，就能得到"每个阶段各函数被调了几次"。

```c
/* /tmp/path6.c（节选，完整可复现） */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static volatile void *sink;

__attribute__((noinline)) static void phase(const char *name) {
    __asm__ volatile("" ::: "memory");
    (void)name;
}

int main(void) {
    enum { N = 64, M = 300 };
    void *small[N], *bulk[M];

    for (int i = 0; i < N; i++) {          /* 1. 预热：灌满 64 B 的 cache bin */
        void *q = malloc(64); sink = q; free(q);
    }
    phase("after_warmup");

    for (int i = 0; i < N; i++) small[i] = malloc(64);   /* 2. 纯快路径 */
    phase("alloc64");

    for (int i = 0; i < N; i++) free(small[i]);
    phase("free64");

    for (int i = 0; i < M; i++) bulk[i] = malloc(64);    /* 3. 撑爆 tcache */
    phase("alloc300");

    for (int i = 0; i < M; i++) free(bulk[i]);
    phase("free300");

    void *big = malloc(1 << 20); memset(big, 0, 1 << 20); sink = big; free(big);
    phase("big1MiB");

    return 0;
}
```

编译并准备断点脚本（注意：**必须用 release 构建**，原因见下一节）：

```bash
# release 构建（没有 --enable-debug）
cd /tmp/jemalloc-rel && ./configure --enable-prof --enable-stats --disable-debug \
    && make -j"$(nproc)"

gcc -O0 -g -o /tmp/path6 /tmp/path6.c \
    -L /tmp/jemalloc-rel/lib -ljemalloc -Wl,-rpath,/tmp/jemalloc-rel/lib
```

```gdb
# /tmp/path6.gdb
set pagination off
set confirm off
set environment MALLOC_CONF=narenas:1
set $mslow = 0
set $fslow = 0
set $fill = 0
set $binhard = 0
set $slabhard = 0
set $extent = 0
set $pagemap = 0
set $flush = 0
set $bindalloc = 0
set $largedalloc = 0
break je_malloc_default
commands
silent
set $mslow = $mslow + 1
continue
end
break je_free_default
commands
silent
set $fslow = $fslow + 1
continue
end
break je_tcache_alloc_small_hard
commands
silent
set $fill = $fill + 1
continue
end
break arena_bin_malloc_hard
commands
silent
set $binhard = $binhard + 1
continue
end
break arena_slab_alloc_hard
commands
silent
set $slabhard = $slabhard + 1
continue
end
break je_extent_alloc_wrapper
commands
silent
set $extent = $extent + 1
continue
end
break je_pages_map
commands
silent
set $pagemap = $pagemap + 1
continue
end
break je_tcache_bin_flush_small
commands
silent
set $flush = $flush + 1
continue
end
break arena_dalloc_bin_locked_impl
commands
silent
set $bindalloc = $bindalloc + 1
continue
end
break je_large_dalloc
commands
silent
set $largedalloc = $largedalloc + 1
continue
end
break phase
commands
silent
printf "%-14s slowM=%-3i slowF=%-3i fill=%-2i binhard=%-2i slabhard=%-2i extent=%-2i pagemap=%-2i flush=%-2i bindalloc=%-3i largedalloc=%i\n", name, $mslow, $fslow, $fill, $binhard, $slabhard, $extent, $pagemap, $flush, $bindalloc, $largedalloc
set $mslow = 0
set $fslow = 0
set $fill = 0
set $binhard = 0
set $slabhard = 0
set $extent = 0
set $pagemap = 0
set $flush = 0
set $bindalloc = 0
set $largedalloc = 0
continue
end
run
```

```bash
gdb -batch -x /tmp/path6.gdb /tmp/path6
```

真实输出（jemalloc 5.2.1 release 构建，单线程，`MALLOC_CONF=narenas:1`）：

```
after_warmup   slowM=1   slowF=0   fill=1  binhard=2  slabhard=2  extent=3  pagemap=3  flush=0  bindalloc=0   largedalloc=0
alloc64        slowM=0   slowF=0   fill=0  binhard=0  slabhard=0  extent=0  pagemap=0  flush=0  bindalloc=0   largedalloc=0
free64         slowM=0   slowF=1   fill=0  binhard=0  slabhard=0  extent=0  pagemap=0  flush=0  bindalloc=0   largedalloc=0
alloc300       slowM=5   slowF=0   fill=4  binhard=4  slabhard=4  extent=4  pagemap=0  flush=0  bindalloc=0   largedalloc=0
free300        slowM=0   slowF=4   fill=0  binhard=0  slabhard=0  extent=0  pagemap=0  flush=3  bindalloc=192 largedalloc=0
big1MiB        slowM=1   slowF=1   fill=0  binhard=0  slabhard=0  extent=1  pagemap=0  flush=0  bindalloc=0   largedalloc=1
```

怎么读这张表（每一行是"该阶段内"的增量）：

1. **`after_warmup`**：64 次 `malloc(64)` 只有 **1 次**进慢路径（`slowM=1`），那一次
   完成了 TSD/tcache 初始化、抓了 1 把（`fill=1`）、因此要了 2 个 slab
   （`binhard=2`，其中一个是 `stdio` 的 4096 字节 bin）、3 次 extent 分配、3 次
   `mmap`。这就是"启动税"。
2. **`alloc64`**：64 次 malloc 全部命中 tcache，**全零**——一次函数调用都没进
   arena。这是快路径最强的证据。
3. **`free64`**：64 次 free 里只有 1 次进了慢路径（第一次 free 需要把 TSD 从 minimal
   补全），其余全部压回 cache bin。
4. **`alloc300`**：要 300 个对象，tcache 只有 64 个，于是补 4 次（`fill=4`），每次补
   一个 slab（`binhard=4`、`extent=4`），但 `pagemap=0`——说明这 4 块 extent 全部来自
   dirty/retained 链表，没有再向内核要内存。
5. **`free300`**：300 次 free 撑爆了 cache bin（上限 128），触发 3 次 flush，把
   `bindalloc=192` 个 region 还给 arena；tcache 留 108 个。
6. **`big1MiB`**：`extent=1`、`large_dalloc=1`，`pagemap=0`——1 MiB 的 extent 直接从
   retained 列表里捡回来，用完再还回去。

> **坑：debug 构建会把整条快路径关掉。**
> 同一个实验，如果链接的是 `--enable-debug` 构建，输出会变成每阶段 `slowM` 等于调用
> 次数（64/300），`fill`/`flush` 也全面上涨。原因不在调用链，而在 TSD 状态：
> `--enable-debug` 默认让 `opt_junk` 系列选项为真（`src/jemalloc.c:49` 起的条件编译），
> 而 `malloc_slow_flag_init()`（`src/jemalloc.c:920`）会把 `opt_junk_alloc` 等选项折进
> 全局 `malloc_slow`，于是 `tsd_state_compute()`（`src/tsd.c:158`）给每个线程算出
> `tsd_state_nominal_slow`，`tsd_fast()` 从此返回假。所以：**测性能、数代码路径，
> 一定用 release 构建**（第 7 章会再提一次）。

---

## 小结

1. `je_malloc` 有四个放弃快路径的条件：未初始化、无 TSD、`!tsd_fast`、`size > 4096`
   （外加 GC ticker 到期）。命中时它自己就是全部实现，慢路径只是尾调用。
2. 慢路径由 `malloc_default → imalloc → imalloc_body → imalloc_no_sample →
   iallocztm → arena_malloc` 组成，`arena` 指针被刻意推迟到最后一刻才解析。
3. `arena_malloc` 按 `size <= SC_SMALL_MAXCLASS` / `<= tcache_maxclass` / 更大 分成
   small、large、直通三条路。
4. small 未命中时：`tcache_alloc_small_hard → arena_tcache_fill_small →
   arena_bin_malloc_hard → arena_slab_alloc → extent_alloc_wrapper → pages_map`。
5. `free` 快路径自己查 rtree 得到 `szind`/`slab`，然后弹进 cache bin；只有栈满才
   `tcache_bin_flush_small`，按 `ncached_max >> 1` 倒一半。
6. `arena_dalloc_bin_locked_impl` 用 `nfree` 一个变量区分三种命运：留着、降级为
   `slabcur`、整块退役成 dirty extent。
7. 内存真正还给内核发生在 decay，而不是 `free` 里面；`opt_retain` 为真时连 `munmap`
   都省掉，留给下次复用。
8. 用 gdb 断点计数可以实测"每一步被调了多少次"，这比读代码更能确认自己对路径的理解。

## 自测

1. `malloc(5000)` 会走 `je_malloc` 的快路径吗？为什么？
   （提示：`SC_LOOKUP_MAXCLASS`，见 §6.2。）
2. 一个 64 字节对象从 `malloc` 到 `free` 再到"内存还给内核"，中间经过哪三种状态？
   （见 §6.8 与第 5 章。）
3. 为什么 `free()` 需要查 rtree，而 `sdallocx(ptr, size)` 不需要？
   （见 §6.7。）
4. `nfree == 1 && slab != bin->slabcur` 这个分支为什么值得单独存在？
   （见 §6.8 与第 3 章 `arena_bin_lower_slab`。）
5. 为什么 debug 构建下快路径会整段失效？三个关键符号是哪个？
   （见 §6.12 的"坑"。）

## 延伸

- 下一章：[第 7 章 · 调优与排错](./07-tuning-debug.md)：把本章的路径知识换成
  `MALLOC_CONF`、stats 字段和排错顺序。
- 回看：[第 4 章 · tcache](./04-tcache.md) 解释 `fill/flush` 的算术，
  [第 5 章 · extent](./05-extent-metadata.md) 解释 `dirty → muzzy → retained`。
- 相关源码：`src/jemalloc.c`（入口与 `imalloc_body`）、
  `include/jemalloc/internal/arena_inlines_b.h`（`arena_malloc` / `arena_dalloc`）、
  `src/arena.c`（slab 与 bin 的锁内逻辑）、`src/tcache.c`（fill/flush）。
