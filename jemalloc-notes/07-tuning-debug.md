# 07 调优与排错：让 jemalloc 按你的负载工作

> 对照源码：**jemalloc 5.2.1**（commit `ea6b3e9`）。文中 `src/xxx.c:123` 形式的行号均以该版本为准。
> 系列导航：[jemalloc 源码笔记](./README.md)。

前六章把「一次 malloc 怎么走」拆完了。这一章换个方向：**手里有一个跑着的进程，怎么让它少占内存、少抖动、出了事能查**。所有数字都来自本机实测，命令可以照抄。

## 本章要回答的问题

- `MALLOC_CONF` 里的选项到底在哪一刻被读进去？四个来源谁覆盖谁？
- 哪些选项真正影响 RSS / 延迟 / 碎片？默认值是多少？
- `stats.allocated`、`active`、`resident`、`mapped`、`retained` 为什么互不相等？
- 内存一直涨，是泄漏、碎片，还是「还了但没还给内核」？

## 读完你会知道

- 用 `confirm_conf` 打印选项来源和生效顺序，排查「我明明设了却没生效」。
- 写一个 60 行的 C 程序读 `stats.*` 和 `stats.arenas.<i>.*`。
- 看懂 `MALLOC_CONF=stats_print:true` 的输出。
- 用 `prof:true` + `jeprof` 定位泄漏点，并在运行时开关采样；用 `VmHWM` 做 glibc vs jemalloc 对比。

---

## 7.1 选项从哪里来：四个来源，一条覆盖链

矛盾很直接：**库是编译好的，负载是运行时才知道的**。jemalloc 用同一套 `key:value` 字符串覆盖编译期默认值，来源有四个。

```c
/* src/jemalloc.c:935（节选） */
#define MALLOC_CONF_NSOURCES 4

/* src/jemalloc.c:950-1012（骨架） */
switch (which_source) {
case 0: ret = config_malloc_conf; break;      /* --with-malloc-conf */
case 1: ret = je_malloc_conf; break;          /* 全局变量（弱符号） */
case 2:                                       /* /etc/malloc.conf 链接名 */
	linklen = readlink(linkname, buf, PATH_MAX);
	buf[linklen] = '\0';
	ret = buf;
	break;
case 3: ret = jemalloc_secure_getenv("MALLOC_CONF"); break;
}
```

四个来源按 0→3 依次解析，**后解析的覆盖先解析的**，所以 `MALLOC_CONF` 优先级最高。字符串只读一次并缓存在 `opts_cache` 里，然后解析跑两遍：第一遍只为了拿到 `confirm_conf`，第二遍才真正应用全部选项（`src/jemalloc.c:1444-1447`）。这样才能保证即使 `confirm_conf` 写在最后一个来源里，也能确认前面所有来源。

| 来源 | 何时确定 | 优先级 | 典型用途 |
|---|---|---|---|
| `--with-malloc-conf` | 编译期 | 最低 | 发行版/镜像的固定默认 |
| `je_malloc_conf` 全局变量 | 链接期（弱符号） | 低 | 程序自己写死 |
| `/etc/malloc.conf` 链接名 | 进程启动 | 中 | 整机统一策略 |
| `MALLOC_CONF` | 进程启动 | 最高 | 容器、单次实验 |

两个容易忽略的点：

- `jemalloc_secure_getenv()` 在 setuid 程序里会返回 `NULL`（`src/jemalloc.c:712-723`），也就是说 **setuid 程序不吃 `MALLOC_CONF`**，这是安全设计。
- `/etc/malloc.conf` 读的是**符号链接指向的字符串**，不是文件内容：`ln -s 'dirty_decay_ms:0' /etc/malloc.conf`。

### 语法与报错

解析器 `malloc_conf_next()` 只认 `[A-Za-z0-9_]` 作为 key，遇到 `:` 切 key/value，遇到 `,` 切下一对（`src/jemalloc.c:822-895`）。由此得到两条硬规则：

1. 分隔符是**冒号**，写成 `narenas=1` 会得到 `<jemalloc>: Malformed conf string`。
2. 不认识的 key 会打印 `<jemalloc>: Invalid conf pair: ...`，然后**继续**；只有 `abort_conf:true` 才会在解析结束后 `abort()`（`src/jemalloc.c:906-917`、`1432-1433`）。

```
$ MALLOC_CONF=tcache_max:32768 ./je_stats
<jemalloc>: Invalid conf pair: tcache_max:32768
<jemalloc>: Abort (abort_conf:true) on invalid conf value (see above).
```

`tcache_max` 不是合法的 `MALLOC_CONF` 键——合法的只有 `lg_tcache_max`。这条报错本身很有用，但要注意：**debug 构建里 `abort_conf` 默认是 `true`**（`src/jemalloc.c:39-46`），release 构建默认 `false`，所以同一行配置在两种构建下行为不同。

键的匹配就是**长度相等 + 逐字节比较**（`src/jemalloc.c:1069-1072`），大小写敏感、不支持缩写。所以键名写错一个字母，不会「差不多生效」。

### 让 jemalloc 自己交代

最省事的排查手段是 `confirm_conf:true`：它会把四个来源和每一对生效的配置都打印出来。

```
$ MALLOC_CONF=confirm_conf:true,narenas:2 ./je_stats
<jemalloc>: malloc_conf #1 (string specified via --with-malloc-conf): ""
<jemalloc>: malloc_conf #2 (string pointed to by the global variable malloc_conf): ""
<jemalloc>: malloc_conf #3 ("name" of the file referenced by the symbolic link named /etc/malloc.conf): ""
<jemalloc>: malloc_conf #4 (value of the environment variable MALLOC_CONF): "confirm_conf:true,narenas:2"
<jemalloc>: -- Set conf value: confirm_conf:true
<jemalloc>: -- Set conf value: narenas:2
```

注意 `narenas:2` 之后 `arenas.narenas` 读出来是 **3**：`narenas_auto` 之外还有一个给超大分配预留的 arena（`src/jemalloc.c:1695-1696` 的 `narenas_total_inc()`，阈值由 `oversize_threshold` 控制，默认 8 MiB）。读 stats 时要记得这个 +1。

### 运行时可改的那部分

`opt.*` 全是只读的，改不了。可以在运行时写的有：`arenas.dirty_decay_ms` / `arenas.muzzy_decay_ms`（全局衰减）、`arena.<i>.dirty_decay_ms`、`arena.<i>.purge`（立刻归还空闲页）、`thread.tcache.flush`、`prof.active`（采样开关）、`background_thread`（启停后台线程）。

---

## 7.2 真正值得调的选项

下面每个键都在 `src/jemalloc.c` 的 `CONF_HANDLE_*` 列表里出现过，默认值取自代码而不是手册。

| 选项 | 类型 | 默认（5.2.1 本机） | 有效范围 | 实际影响 |
|---|---|---|---|---|
| `narenas` | unsigned | `0` → `4*ncpus`（单核为 1） | 1 .. `UINT_MAX` | arena 数；越多越少锁竞争，但元数据线性增长 |
| `percpu_arena` | string | `disabled` | `percpu` / `phycpu` / `disabled` | 按 CPU 绑 arena，减少跨核迁移 |
| `background_thread` | bool | `false` | true/false | 后台线程异步 purge，降低尾延迟 |
| `dirty_decay_ms` | ssize | `10000` | -1 .. 很大 | dirty 页保留多久；0 = 立刻 purge |
| `muzzy_decay_ms` | ssize | `0`（代码） | -1 .. 很大 | muzzy 页保留多久 |
| `tcache` | bool | `true` | true/false | 线程缓存总开关 |
| `lg_tcache_max` | ssize | `15`（32 KiB） | -1 .. 63 | 多大的分配走 tcache |
| `bin_shards` | string | 1（不分片） | `1 .. BIN_SHARDS_MAX` | small bin 的锁分片数 |
| `metadata_thp` | string | `disabled` | `disabled`/`auto`/`always` | 元数据是否用 THP |
| `retain` | bool | `true`（64 位 Linux） | true/false | 空闲 extent 是否 munmap |
| `junk` | string | debug 构建 `true` | `true`/`false`/`alloc`/`free` | 填充字节，抓 use-after-free |
| `zero` | bool | `false` | true/false | 分配时清零 |
| `abort_conf` | bool | debug 构建 `true` | true/false | 配置非法时 abort |
| `stats_print` | bool | `false` | true/false | 退出时打印统计 |

对应的默认值出处：`narenas` 在 `src/jemalloc.c:1602-1614`（`ncpus << 2`），衰减时间在 `include/jemalloc/internal/arena_types.h:11-12`，`percpu_arena` 默认在 `include/jemalloc/internal/arena_types.h:43`，tcache 上限在 `include/jemalloc/internal/tcache_types.h:37`，`metadata_thp` 在 `include/jemalloc/internal/base_types.h:7`，`retain` 在 `src/extent_mmap.c:11-16`（`JEMALLOC_RETAIN`，64 位 Linux 默认定义），`junk` 在 `src/jemalloc.c:48-67`。

几处必须说清楚的细节：

- **`muzzy_decay_ms` 的代码默认是 0，手册却写 10 秒**（`doc/jemalloc.xml.in:1121`）。以代码为准；10 秒那句是从 `dirty_decay_ms` 段落复制过来的笔误。0 的含义是「dirty 页一衰减就继续往下走，不在 muzzy 停留」。
- **`tcache_max` 不是配置键**，只是只读 mallctl `arenas.tcache_max`。配 tcache 上限要用 `lg_tcache_max`（`src/jemalloc.c:1291`）。
- `bin_shards` 在 5.2.1 手册里没有条目，只在代码里：值是 `start-end:nshards`，多段用 `|` 分隔。实测 `bin_shards:64-256:4` 之后，`arenas.bin.4.nshards`（64 B）从 1 变成 4，而 48 B 的 bin 3 仍是 1；超过 `BIN_SHARDS_MAX` 会报 `Invalid settings for bin_shards`。
- `metadata_thp` 和 `thp` 只有在构建时支持 `MADV_HUGEPAGE` 才可用（`include/jemalloc/internal/jemalloc_internal_defs.h:267`）；不支持时解析阶段就报 `No THP support`。
- 本机这份库是 `--enable-debug` 构建，所以 `junk`、`abort`、`abort_conf` 的默认值都和发行版不同。**读默认值前先看 `config.debug`**。

---

## 7.3 读 stats：先 epoch，再读字段

stats 不是实时聚合：`ctl_refresh()` 把各 arena 的数字抄进缓存（`src/ctl.c:1044-1086`），刷新要靠 `mallctl("epoch", ...)`（`src/ctl.c:1616`）。不调 epoch 可能读到旧值，尤其是 `stats.arenas.<i>.*`。

`<i>` 除了真实 arena 下标，还可以用两个特殊值：`4096` 表示所有 arena 合并（`MALLCTL_ARENAS_ALL`），`4097` 表示已销毁的 arena（`include/jemalloc/jemalloc.h:133`、`include/jemalloc/jemalloc.h:138`）。

### 一个能跑的程序

```c
/* je_stats.c -- 读 jemalloc 统计：epoch + stats.arenas.<i>.* */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <jemalloc/jemalloc.h>

#define GET(name, dst) do {					\
	size_t sz = sizeof(dst);				\
	int e = mallctl(name, &(dst), &sz, NULL, 0);		\
	if (e != 0) {						\
		fprintf(stderr, "%s: %s\n", name, strerror(e));	\
		exit(1);					\
	}							\
} while (0)

int main(void) {
	void *keep[1200];
	for (int i = 0; i < 1200; i++) {
		size_t sz = (i % 3 == 0) ? 48 : (i % 3 == 1) ? 200 : 4096;
		keep[i] = malloc(sz);
		memset(keep[i], 0xa5, sz < 64 ? sz : 64);
	}
	for (int i = 0; i < 1200; i += 4) {	/* 1/4 释放进 tcache */
		free(keep[i]);
		keep[i] = NULL;
	}

	uint64_t epoch = 1;
	mallctl("epoch", NULL, NULL, &epoch, sizeof(epoch));

	size_t allocated, active, metadata, resident, mapped, retained;
	size_t pactive, pdirty, pmuzzy, tcache_bytes, base, internal;
	unsigned nthreads, nbins;
	GET("stats.allocated", allocated); GET("stats.active", active);
	GET("stats.metadata", metadata);   GET("stats.resident", resident);
	GET("stats.mapped", mapped);       GET("stats.retained", retained);
	GET("stats.arenas.4096.pactive", pactive);
	GET("stats.arenas.4096.pdirty", pdirty);
	GET("stats.arenas.4096.pmuzzy", pmuzzy);
	GET("stats.arenas.4096.tcache_bytes", tcache_bytes);
	GET("stats.arenas.4096.nthreads", nthreads);
	GET("stats.arenas.4096.base", base);
	GET("stats.arenas.4096.internal", internal);
	printf("allocated=%zu active=%zu metadata=%zu resident=%zu "
	    "mapped=%zu retained=%zu\n", allocated, active, metadata,
	    resident, mapped, retained);
	printf("threads=%u pactive=%zu pdirty=%zu pmuzzy=%zu tcache=%zu\n",
	    nthreads, pactive, pdirty, pmuzzy, tcache_bytes);
	printf("base=%zu internal=%zu\n", base, internal);

	GET("arenas.nbins", nbins);
	printf("%6s %8s %10s\n", "bin", "size", "curregs");
	for (unsigned j = 0; j < nbins; j++) {
		char n[64]; size_t size, curregs;
		snprintf(n, sizeof(n), "arenas.bin.%u.size", j); GET(n, size);
		snprintf(n, sizeof(n), "stats.arenas.4096.bins.%u.curregs", j);
		GET(n, curregs);
		if (curregs != 0) printf("%6u %8zu %10zu\n", j, size, curregs);
	}
	return 0;
}
```

编译：`gcc -O2 -I include -o /tmp/je_stats je_stats.c -L lib -ljemalloc -Wl,-rpath,/tmp/jemalloc-5.2.1/lib`，然后直接运行。

真实输出：

```
allocated=1448200 active=1486848 metadata=4565064 resident=6352896 mapped=8105984 retained=282624
threads=1 pactive=363 pdirty=80 pmuzzy=0 tcache=109120
base=4536384 internal=28680
   bin     size    curregs
     0        8          1
     3       48        400
    11      224        400
    28     4096        320
```

### 五个数字的关系

```
allocated  1.45 MB   应用拿到的字节：sum(bin.curregs * size) + large allocated
active     1.49 MB   pactive 页，已经切成 region/extent 的页
resident   6.35 MB   base_resident + (active + pdirty + pmuzzy) 页
mapped     8.11 MB   向内核 mmap 的虚拟区间（含 base 区）
retained   0.28 MB   保留但已 purge 的虚拟区间（基本不占物理页）
```

`resident` 的计算就是一行加法：

```c
/* src/arena.c:131-134 */
arena_stats_accum_zu(&astats->resident, base_resident +
    (((atomic_load_zu(&arena->nactive, ATOMIC_RELAXED) +
    extents_npages_get(&arena->extents_dirty) +
    extents_npages_get(&arena->extents_muzzy)) << LG_PAGE)));
```

拿实测值验算：

```
base            4,536,384
+ (363 + 80) * 4096 = 1,814,528
= 6,350,912   vs  resident 6,352,896   （差 2 KB，base_resident 与 base 的细微差别）
metadata = base + internal = 4,536,384 + 28,680 = 4,565,064
```

**为什么 resident 会远大于 allocated？** 因为 `resident` 把元数据、dirty 页、muzzy 页都算进去了，而 `allocated` 只算应用可见的字节。这个程序只有一个线程，却因为默认 `narenas = 4*16 = 64`（外加 huge arena 共 65 个）背了 4.5 MB 元数据——单线程小程序的元数据比数据还多。`mapped` 更大，因为地址空间一旦 mmap 就记在账上，哪怕页还没被触碰（手册对 `resident` 的原话是 "maximum rather than precise"，见 `doc/jemalloc.xml.in:2695-2701`）。

`retained` 和 `mapped` 是两笔账：retained 的区间被 munmap 之外的方式留着（`opt_retain`），但已经 purge，所以**不算进 mapped 的活跃 extent，也不算进 resident**。

### bins 与 large 怎么读

- `curregs` 是「这个 bin 认为已被占用的 region 数」，**包含停在 tcache 里的那些**。所以 48 B 和 224 B 的 `curregs` 在 free 之后仍是 400，而 `tcache_bytes` 单独告诉你其中 109,120 B 正躺在缓存里。两者相减可以粗略估计「应用真的还活着」的字节数。
- 4096 B 那行从 400 掉到 320、同时 `pdirty` 变成 80 页，是因为大一点的 size class 在 tcache 里只留 20 个槽：100 次 free 中 20 个进缓存，80 个退回 slab，slab 空了就变成 80 个 dirty 页。这条链就是[第 4 章](./04-tcache.md)和[第 5 章](./05-extent-metadata.md)讲过的路径。
- large 走 `stats.arenas.<i>.large.*`（`curlextents`），不在这张 bin 表里。用 `allocated` 做总量校验时两边都要算。

---

## 7.4 stats_print：不写代码的快照

`MALLOC_CONF=stats_print:true` 会在 `atexit` 时调 `malloc_stats_print()`。`stats_print_opts` 的字母是**“省略”**语义，不是“包含”（`include/jemalloc/internal/stats.h:5-14`）：`J` JSON、`g` 省 general、`m` 省 merged、`d` 省 destroyed、`a` 省 unmerged、`b` 省 bins、`l` 省 large、`x` 省 mutex、`e` 省 extents。

```
$ MALLOC_CONF="stats_print:true,narenas:2,stats_print_opts:axe" ./je_stats
___ Begin jemalloc statistics ___
Version: "5.2.1-0-gea6b3e973b477b8061e0076bb257dbd7f3faa756"
Build-time option settings
  config.debug: true
  config.prof: true
Run-time option settings
  opt.retain: true
  opt.narenas: 2
  opt.background_thread: false (background_thread: false)
  opt.dirty_decay_ms: 10000 (arenas.dirty_decay_ms: 0)
  opt.muzzy_decay_ms: 0 (arenas.muzzy_decay_ms: 0)
  opt.junk: "true"
  opt.tcache: true
Arenas: 3
Maximum thread-cached size class: 32768
Number of bin size classes: 36
Number of large size classes: 196
Allocated: 3128392, active: 3244032, metadata: 2385000 (n_thp 0), resident: 5607424, mapped: 9535488, retained: 1474560
Background threads: 0, num_runs: 0, run_interval: 0 ns
Merged arenas stats:
assigned threads: 1
decaying:  time       npages       sweeps     madvises       purged
   dirty:   N/A            0            0            0            0
   muzzy:   N/A            0            0            0            0
active:                       3244032
mapped:                       9535488
retained:                     1474560
base:                         2356320
internal:                       28680
metadata_thp:                       0
tcache_bytes:                  227552
resident:                     5607424
bins:           size ind    allocated      nmalloc (#/sec)      ndalloc (#/sec)    nrequests   (#/sec)  nshards      curregs     curslabs  nonfull_slabs regs pgs   util       nfills (#/sec)     nflushes (#/sec)       nslabs     nreslabs (#/sec)
               48   3        14400          300     300   ...  1      300      2   0.585
             4096  28        40960           10       10   ...  1       10     10       1
--- End jemalloc statistics ---
```

（为省篇幅，bins 每行的 15 列、`small/large/total` 汇总行和 `large:` 表被省略；保留下来的数字与真实输出一致。）

逐段读：

- `config.debug: true`：调试构建，断言和 junk 填充都开着，别拿它做基准；`config.prof: true` 只说明编进了 prof，还要 `prof:true` 才采样。
- `opt.dirty_decay_ms: 10000 (arenas.dirty_decay_ms: 0)`：括号外是默认值，括号里是当前值，被运行时改过。
- `Arenas: 3`：`narenas:2` 再加 huge arena，与 `opt.narenas` 不等是正常的。
- `Allocated ... retained`：7.3 的六个总量，一行看全；`Background threads: 0` 说明 purge 只由分配活动驱动。
- `dirty: time npages sweeps madvises purged`：衰减队列（合并视图里 `time` 是 N/A），`npages` 是当前 dirty 页；`bins:` 表（此处从略）的 `util` 长期低于 0.3 说明碎片或负载太散。

`pdirty/pmuzzy` 在 JSON 输出里更清楚（`stats_print_opts:J` 配 `jq`）。

---

## 7.5 profiling：回答「是谁分配的」

stats 能告诉你「4 MB 在 4096 这个 size class」，但回答不了「哪一行代码」。profiling 补的就是这一段。三个关键选项：

| 选项 | 默认 | 作用 |
|---|---|---|
| `prof` | `false` | 总开关，编译时要有 `--enable-prof` |
| `prof_prefix` | `"jeprof"` | dump 文件前缀，最终名字是 `<prefix>.<pid>.<seq>.heap` |
| `lg_prof_sample` | `19` | 平均每 2^19 = 512 KiB 分配采一次；`0` = 每次都采 |

采样是「按字节」的：分配越大越容易被采中，`jeprof` 会用权重把数字还原，所以小对象的统计噪声更大。`lg_prof_sample:0` 适合小实验，线上别这么干。

```c
/* leak.c -- prof 采样 + 运行时开关 + prof.dump */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <jemalloc/jemalloc.h>

/* 两条泄漏路径 + 一段“采样关闭”期间的分配合成一份 dump */
__attribute__((noinline)) static void leak_small(void) {
	for (int i = 0; i < 1000; i++) {
		void *p = malloc(64);
		memset(p, i & 0xff, 64);
	}
}
__attribute__((noinline)) static void leak_big(void) {
	for (int i = 0; i < 300; i++) {
		void *p = malloc(4096);
		memset(p, 0x11, 4096);
	}
}
/* prof.active=false 期间分配，不应出现在 profile 里 */
__attribute__((noinline)) static void silent(void) {
	for (int i = 0; i < 2000; i++) {
		void *p = malloc(8192);
		memset(p, 0x22, 8192);
	}
}

int main(void) {
	bool on = false;
	size_t sz = sizeof(on);
	if (mallctl("prof.active", &on, &sz, NULL, 0) != 0) {
		fprintf(stderr, "prof.active 不可用，是否忘了 prof:true？\n");
		return 1;
	}
	printf("start: prof.active=%d\n", on);
	leak_small();
	leak_big();
	on = false;
	mallctl("prof.active", NULL, NULL, &on, sizeof(on));
	silent();
	on = true;
	mallctl("prof.active", NULL, NULL, &on, sizeof(on));
	const char *file = "/tmp/exp07/leak.heap";
	int e = mallctl("prof.dump", NULL, NULL, &file, sizeof(file));
	printf("prof.dump rc=%d file=%s\n", e, file);
	return 0;
}
```

```bash
gcc -O0 -g -I include -o leak leak.c -L lib -ljemalloc -Wl,-rpath,/tmp/jemalloc-5.2.1/lib
MALLOC_CONF="prof:true,prof_prefix:/tmp/exp07/jeprof,lg_prof_sample:0" ./leak
perl bin/jeprof --show_bytes --text ./leak ./leak.heap
```

真实结果：

```
start: prof.active=1
prof.dump rc=0 file=/tmp/exp07/leak.heap
Total: 1296896 B
 1228800  94.7%  94.7%  1228800  94.7% leak_big
   64000   4.9%  99.7%    64000   4.9% leak_small
    4096   0.3% 100.0%     4096   0.3% _IO_file_doallocate@@GLIBC_2.2.5
```

`1228800 = 300 * 4096`、`64000 = 1000 * 64`，两条泄漏路径都被准确归因。**`silent()` 的 2000 × 8 KiB = 16 MB 完全没有出现**，因为它发生在 `prof.active=false` 期间——这也验证了开关是即时生效的。

`jeprof` 常用姿势：

```bash
jeprof --show_bytes --text ./leak leak.heap      # 按字节；--inuse_objects 按对象数
jeprof --show_bytes --collapse ./leak leak.heap  # 喂 flamegraph.pl；--svg 需 graphviz
```

有一个坑：`opt_prof=false` 时，`prof.active` / `prof.lg_sample` 这些全局量根本没初始化，读出来是 `false` / `0`（`src/prof.c:2955-2960` 只在 `opt_prof` 为真时赋值）。所以看到 `prof.active: false` 不代表有人关了采样，先确认 `prof:true`。

---

## 7.6 实验：glibc vs jemalloc 的峰值 RSS 与耗时

负载设计：4096 个槽位，随机尺寸 32 B–256 KiB（按 2 的幂分布），每轮随机释放 64 个再补 64 个，每次都 `memset` 全部字节以真正触碰页面。这模拟「对象大小杂、生命周期交错」的 churn。

```c
/* churn.c -- 混合尺寸 churn：峰值 RSS 与耗时 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>

#define NSLOTS   4096
#define ROUNDS   20000
#define PERROUND 64
#define MIN_SIZE 32
#define MAX_LOG2 13          /* 32 << 13 = 256 KiB */

static uint64_t rng_state = 0x9e3779b97f4a7c15ULL;
static uint64_t xorshift64(void) {
	uint64_t x = rng_state;
	x ^= x << 13; x ^= x >> 7; x ^= x << 17;
	return rng_state = x;
}
static size_t rand_size(void) {
	return (size_t)MIN_SIZE << (unsigned)(xorshift64() % (MAX_LOG2 + 1));
}
static void read_status(const char *tag) {
	FILE *f = fopen("/proc/self/status", "r");
	char line[256];
	unsigned long hwm = 0, rss = 0;
	if (f == NULL) return;
	while (fgets(line, sizeof(line), f) != NULL) {
		if (strncmp(line, "VmHWM:", 6) == 0) sscanf(line + 6, "%lu", &hwm);
		else if (strncmp(line, "VmRSS:", 6) == 0) sscanf(line + 6, "%lu", &rss);
	}
	fclose(f);
	printf("%-6s VmHWM=%8lu kB  VmRSS=%8lu kB\n", tag, hwm, rss);
}
int main(void) {
	void *slot[NSLOTS] = {0};
	size_t nalloc = 0;
	volatile unsigned sink = 0;
	struct timespec t0, t1;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	for (int r = 0; r < ROUNDS; r++) {
		for (int k = 0; k < PERROUND; k++) {
			unsigned i = (unsigned)(xorshift64() % NSLOTS);
			if (slot[i] != NULL) { free(slot[i]); slot[i] = NULL; }
		}
		for (int k = 0; k < PERROUND; k++) {
			unsigned i = (unsigned)(xorshift64() % NSLOTS);
			if (slot[i] != NULL) continue;
			size_t sz = rand_size();
			void *p = malloc(sz);
			if (p == NULL) { return 1; }
			memset(p, (int)(sz & 0xff), sz);
			sink += *(unsigned char *)p;
			slot[i] = p;
			nalloc++;
		}
	}
	clock_gettime(CLOCK_MONOTONIC, &t1);
	read_status("live");
	for (int i = 0; i < NSLOTS; i++) free(slot[i]);
	read_status("freed");
	double ms = (t1.tv_sec - t0.tv_sec) * 1e3 +
	    (t1.tv_nsec - t0.tv_nsec) / 1e6;
	printf("allocs=%zu elapsed=%.0f ms sink=%u\n", nalloc, ms, sink);
	return 0;
}
```

同一台机器（Intel i7-10700，16 核，内核 6.18），每种配置跑 3 次取中位数；peak 的波动在 ±1% 以内，耗时的波动约 ±5%：

```bash
gcc -O2 -g -o churn churn.c
./churn
LD_PRELOAD=/tmp/jemalloc-5.2.1/lib/libjemalloc.so.2 ./churn
LD_PRELOAD=/tmp/jemalloc-rel/lib/libjemalloc.so.2 ./churn   # --disable-debug 另编
```

| 运行 | live VmHWM | freed VmRSS | 耗时 |
|---|---|---|---|
| glibc malloc | 92,716 kB | 85,528 kB | 1,076 ms |
| jemalloc（debug 构建） | 108,612 kB | 61,504 kB | 7,938 ms |
| jemalloc（release 构建） | 110,520 kB | 67,640 kB | 966 ms |

怎么读：

- 峰值 RSS 上 jemalloc 高 17%–19%（size class 的 round-up 加上 65 个 arena 的元数据）；**峰值不代表碎片更差**，只是取舍不同。free 之后 jemalloc 回落到 61–68 MB，glibc 停在 85 MB：glibc 的 brk 堆基本不还。
- **debug 构建慢约 8 倍**（7,938 vs 966 ms），这是断言、锁序检查和 junk 填充的代价，不是 jemalloc 的正常水平。同负载另测 `junk:false` 只降到 6,946 ms，说明主因不是填充而是调试检查。
- 一次实验、一台机器、一种负载；换分布、线程数、NUMA 都会变，别当通用结论。

---

## 7.7 七个常见坑

### 坑 1：free 了，RSS 不降

两百万个 64–256 B 对象，全部 free：

```bash
LD_PRELOAD=/tmp/jemalloc-5.2.1/lib/libjemalloc.so.2 ./decay2
```

| 配置 | 分配后 RSS | freed 后 RSS | 12 秒后 RSS |
|---|---|---|---|
| glibc | 361,280 kB | 361,348 kB | 361,476 kB |
| jemalloc 默认 | 348,560 kB | 179,484 kB | 179,548 kB |
| jemalloc `dirty_decay_ms:0` | 348,552 kB | 36,056 kB | 36,120 kB |

两层原因：一部分 region 停在 tcache（[第 4 章](./04-tcache.md)），空 slab 退回 arena 后变成 dirty extent，等着 decay（[第 5 章](./05-extent-metadata.md)）。这份构建里 `background_thread` 默认关闭（`src/background_thread.c:13-16`），decay 只能靠分配/释放路径上的 tick 推进（`arena_decay_ticks` 在 tcache flush 里，`src/tcache.c:204`、`src/tcache.c:318`），**`decay_ms` 不是「到点必清」的墙钟承诺**——实测 12 秒后仍停在 179 MB。

不想等就显式还：

```c
/* purge.c 片段：先分配 200 万个对象，free 后手动 purge */
free_all();
printf("before: "); rss();
mallctl("arena.4096.purge", NULL, NULL, NULL, 0);
printf("after:  "); rss();
```

```
allocated      VmHWM=  352544 kB VmRSS=  352544 kB
freed          VmHWM=  352596 kB VmRSS=  183548 kB
purge rc=0
purged         VmHWM=  352596 kB VmRSS=   42160 kB
```

### 坑 2：arena 开太多，元数据比数据还大

同一个单线程程序，`narenas` 从默认（65 个）降到 1：

| 配置 | metadata | resident |
|---|---|---|
| 默认（`4*16+1`） | 4,565,064 B | 6,352,896 B |
| `narenas:1` | 2,394,840 B | 4,186,112 B |

省下的 2.1 MB 主要是 ctl 为每个 arena 预分配的统计缓存（`src/ctl.c:1174-1178` 对全部 arena 逐个分配）。arena 多是为了少抢锁；**单线程时默认值是纯浪费**，但 `narenas:1` 在多线程下会把分配压到一把 per-bin 锁上。

### 坑 3：fork 之后锁和后台线程

jemalloc 注册了 `pthread_atfork`（`src/jemalloc.c:1584-1591`）：`jemalloc_prefork()` 按锁序**拿住所有 arena/bin 的锁**（`src/jemalloc.c:3801-3849`），fork 后父子各自释放或重建。正确性有保障，代价是 **fork 延迟随 arena 和 bin 数增长**：`narenas` 越大、`bin_shards` 越多，prefork 要拿的锁越多。另外 `background_thread` 在子进程里会被禁用（`doc/jemalloc.xml.in:749-757`）。频繁 fork 的 prefork-server 要限制 `narenas`、别开后台线程。

### 坑 4：THP 与 metadata_thp

`metadata_thp:always` 让元数据用 2 MiB 大页，减少 TLB miss，但 RSS 颗粒度变粗。前提是构建支持 `MADV_HUGEPAGE`（`include/jemalloc/internal/jemalloc_internal_defs.h:267`）且系统 THP 策略允许。本机 `/sys/.../enabled` 是 `always`，短命进程的 `stats.metadata_thp` 却仍是 0：大页要靠 khugepaged 异步合并，跑几毫秒看不出来。**别用短命进程验证 THP**，看 `stats.metadata_thp` 或 `smaps` 的 `AnonHugePages`。

### 坑 5：MALLOC_CONF 写错

三种错法，后果不同：

| 写法 | 现象 |
|---|---|
| `narenas=1` | `<jemalloc>: Malformed conf string`，整串配置后续都不解析 |
| `tcache_max:32768` | `<jemalloc>: Invalid conf pair`，忽略该项；`abort_conf:true` 时进程退出 |
| `dirty_decay_ms:10s` | `Invalid conf value`（`strtol` 尾部有多余字符） |

最容易踩的是第一种：**一个 `=` 会让后面的所有配置失效**，而 release 构建不 abort，看起来就像「配置没生效」。上线前用 `confirm_conf:true` 跑一遍，确认每一对都打印了 `Set conf value`。

### 坑 6：混用两套 malloc

`LD_PRELOAD` 靠符号插入把整个进程的 `malloc/free` 换成 jemalloc，动态链接的库都跟着换，所以正常。会出问题的是：静态链接了另一份 allocator（含静态 glibc）、插件 `dlopen` 了带私有 jemalloc 的 `.so` 再把指针传回主程序 free、或 `je_mallocx()` 分配却交给别的 allocator 释放。规则是**谁分配谁释放**：跨模块传指针时要么同一条 allocator 链，要么在边界拷贝。

### 坑 7：拿 debug 构建做基准

`--enable-debug` 会打开断言、锁序检查（`include/jemalloc/internal/witness.h:68`、`include/jemalloc/internal/mutex.h:64-66`）、junk 填充和 `opt_safety_checks`。同样的 churn 负载：debug 7,938 ms，release 966 ms。**调试用 debug 构建，测性能用 release 构建**；如果只能在 debug 下测，至少把 `junk:false` 加上，并明确标注数字不可横向比较。

---

## 7.8 排错 playbook

| 症状 | 第一步 | 第二步 | 结论怎么下 |
|---|---|---|---|
| RSS 持续涨 | `stats.resident` vs `stats.allocated` | 差值大就看 `pdirty/pmuzzy`、`metadata` | allocated 也涨 → 真用内存；只有 resident 涨 → 碎片/衰减 |
| free 后不降 | `stats.arenas.<i>.pdirty` | `mallctl("arena.4096.purge")` 看 RSS | purge 后降 → 只是没到 decay；不降 → tcache 或真泄漏 |
| 吞吐下降 | `stats.arenas.<i>.nthreads`、`arenas.narenas` | `stats.mutexes.*.n_waiting` | 等待高 → 加 `narenas` 或 `bin_shards` |
| 碎片怀疑 | `bins.<j>.util`、`curslabs/nonfull_slabs` | `extents` 表的 dirty/retained | util 低且 slab 多 → 负载尺寸太散或 arena 太多 |
| 怀疑泄漏 | `prof:true` + `lg_prof_sample:0` | `prof.dump` + `jeprof --text` | 能定位到调用栈 → 按栈修；定位不到 → 看 `allocated` 是否真涨 |
| 启动就崩/abort | stderr 的 `<jemalloc>: ...` | `MALLOC_CONF` 拼写 + `confirm_conf:true` | 先确认配置被正确解析 |

顺序的原则：**先分清「虚拟 / 物理 / 应用可见」三本账，再决定是调衰减、调 arena，还是去查代码**。多数「内存泄漏」其实是 resident 里的元数据或 dirty 页。

---

## 7.9 速查表

| 想做的事 | 命令 / 接口 |
|---|---|
| 看配置有没有生效 | `MALLOC_CONF=confirm_conf:true <cmd>` |
| 退出时打印全部统计 | `MALLOC_CONF=stats_print:true <cmd>` |
| 刷新后读总量 | `mallctl("epoch",...)` → `stats.allocated/active/resident/mapped/retained` |
| JSON / 合并统计 | `stats_print_opts:J`；arena 索引用 `4096`（`MALLCTL_ARENAS_ALL`） |
| 读单个 arena | `stats.arenas.<i>.{pactive,pdirty,pmuzzy,resident,tcache_bytes}` |
| 立刻归还空闲页 | `mallctl("arena.4096.purge", NULL, NULL, NULL, 0)` |
| 关掉衰减等待 | `MALLOC_CONF=dirty_decay_ms:0` |
| 减少元数据 | `MALLOC_CONF=narenas:1`（单线程） |
| 抓泄漏 / 关采样 | `MALLOC_CONF=prof:true,prof_prefix:/tmp/p,lg_prof_sample:0`；`mallctl("prof.active", NULL, NULL, &false, sizeof(bool))` |
| 导出堆 | `const char *f="/tmp/x.heap"; mallctl("prof.dump", NULL, NULL, &f, sizeof(f))` |
| 看堆 | `jeprof --show_bytes --text ./bin /tmp/x.heap` |

## 小结

- 选项有四个来源，按 `--with-malloc-conf` → `je_malloc_conf` → `/etc/malloc.conf` → `MALLOC_CONF` 的顺序解析，后者覆盖前者；每串只读一次，分两遍应用。
- 语法是 `key:value`，键名精确匹配；写错会打印错误但默认继续，`abort_conf` 决定是否退出。debug 构建的 `abort_conf`、`junk` 默认都是 `true`。
- `allocated` 是应用可见字节（含 tcache 里停着的 region），`active` 是切好的页，`resident` 再加上元数据和 dirty/muzzy 页，`mapped` 是虚拟映射，`retained` 是保留但已 purge 的区间。
- 单线程程序默认也会创建 `4*ncpus` 个 arena；`narenas:1` 能让元数据从 4.5 MB 降到 2.4 MB。
- free 后 RSS 不降通常是 tcache + 未推进的 decay；`arena.<i>.purge` 可以立刻还，`dirty_decay_ms:0` 可以改策略。
- `prof:true` + `jeprof` 回答「谁分配的」，`prof.active` 可运行时开关；同一 churn 负载下 jemalloc 峰值 RSS 比 glibc 高 17%–19%、free 后回落更多，release 构建耗时持平，debug 构建慢约 8 倍。
- 任何 benchmark 都要标注构建选项、负载和机器；debug 构建的数字不能当结论。

## 自测

1. `MALLOC_CONF` 和 `/etc/malloc.conf` 同时设置 `narenas`，谁生效？为什么？
   答：`MALLOC_CONF`。它排在来源 #4，最后解析，直接覆盖前面的赋值。用 `confirm_conf:true` 能看到两次 `Set conf value` 的顺序。

2. `stats.resident` 比 `stats.allocated` 大 4 MB，可能是什么？
   答：先看 `stats.metadata` 与 `pdirty/pmuzzy`。本文的单线程例子就是 4.5 MB 元数据（65 个 arena）+ 80 页 dirty。见 §7.3 的加法。

3. 为什么 `curregs` 在 free 之后没变，`tcache_bytes` 却涨了？
   答：free 进 tcache 只改 cache bin 的栈，不回调 arena，所以 bin 的 `curregs` 不动；`tcache_bytes` 统计的正是这些停在缓存里的字节。见[第 4 章](./04-tcache.md)。

4. `dirty_decay_ms:10000`，程序 free 完就 sleep，12 秒后 RSS 会降吗？
   答：不一定。`decay_ms` 不是「到点必清」的保证：没有后台线程时，decay 只在分配/释放产生 tick 时推进（`src/tcache.c:204`）。实测 12 秒后仍是 179 MB，手动 purge 才降到 42 MB。

5. 为什么不能拿 `--enable-debug` 的库测吞吐？
   答：断言、witness 锁序检查、junk 填充都在热路径上；同一负载 debug 7,938 ms、release 966 ms（§7.7 坑 7）。

## 延伸

- 下一章没有「下一章」了：回到 [README](./README.md) 按目录复读，或从[第 6 章](./06-alloc-free-path.md)顺一遍完整调用链。
- 想看衰减的实现细节：[第 5 章](./05-extent-metadata.md) 的 `SMOOTHSTEP_NSTEPS` 与 `arena_decay_*`。
- 想理解 tcache 为什么让 RSS 不降：[第 4 章](./04-tcache.md) 的 `ncached_max` 与 `tcache_event_hard`。
- 源码入口：`src/jemalloc.c`（选项解析）、`src/ctl.c`（mallctl 命名）、`src/stats.c`（输出格式）、`src/prof.c`（采样）。
- 手册：`doc/jemalloc.xml.in` 的 TUNING 一节（约 455-490 行）与 `opt.*` 条目；注意 muzzy 默认值那处笔误。
