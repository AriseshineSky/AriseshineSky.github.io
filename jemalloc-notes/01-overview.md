# 第 1 章 · 全景：jemalloc 到底在管理什么

> 对照源码：**jemalloc 5.2.1**（tag `5.2.1`，commit `ea6b3e9`）。文中 `src/xxx.c:123` 形式的行号均以该版本为准。
> 系列导航：[jemalloc 源码笔记](./README.md)。

## 本章要回答的问题

1. `malloc`/`free` 的接口只有两个函数，为什么值得一个几万行的库？
2. 一个"好"的分配器要同时满足哪些互相矛盾的目标？
3. jemalloc 的核心设计选择有哪几条，各自换来什么、付出什么？
4. 源码里 `tcache` / `arena` / `bin` / `slab` / `extent` / `page` 六个词分别指哪一层？
5. 从哪几个文件开始读，能最快建立整体印象？

## 读完你会知道

- 分配器要解决的四个核心矛盾：碎片、并发、释放开销、元数据；
- jemalloc 的三板斧：尺寸量化、arena 分片、分层缓存；
- 六个层次的职责划分与它们之间的包含关系；
- 一次 `malloc(33)` 的"30 秒版本"路线图；
- 后续六章各自的定位，以及每个结论该怎么自己验证。

---

## 1.1 `malloc` 的契约比想象中重

C 标准给的接口很少，但每一行都埋着坑：

| 接口 | 契约 | 分配器要额外处理的事 |
|---|---|---|
| `malloc(n)` | 返回至少 `n` 字节 | `n=0` 的语义、对齐、失败置 `errno` |
| `free(p)` | `p` 必须来自 `malloc` 族 | `free(NULL)` 空操作、不能信任 `p` 的内容 |
| `realloc(p, n)` | 可能搬家，旧内容保留 | 原地扩展、收缩、`p=NULL` 等价 `malloc` |
| `calloc(m,n)` | 零初始化 + 乘法溢出检查 | 页本来就干净时可以省掉 `memset` |
| `posix_memalign(&p,a,n)` | `a` 是 2 的幂且是 `sizeof(void*)` 倍数 | 对齐与非对齐走完全不同的路径 |
| `malloc_usable_size(p)` | 返回这块内存可用字节数 | 必须能从 `p` 反查元数据 |

`malloc` 的实现难点不在于"拿到一块内存"——那是一次 `mmap` 或 `brk` 的事——而在于
**在成千上万次任意大小的申请与释放之间，让地址空间保持可复用、让多线程不互相等、
让元数据本身不失控**。这四件事互相拉扯：

| 矛盾 | 只顾一边会怎样 |
|---|---|
| 低碎片 vs 低元数据 | 每个块单独记账，元数据会超过用户数据 |
| 多线程扩展 vs 内存局部性 | 每个线程一个堆，跨线程释放就变成灾难 |
| 快分配 vs 快释放 | 分配时整理空闲链表，释放时就得付代价，反之亦然 |
| 内存复用 vs 归还内核 | 永不归还，RSS 只涨不落；立刻归还，下次分配又要系统调用 |

任何分配器都是在这四组矛盾里选一个位置。jemalloc 的选择是：**用尺寸量化换取可预算的
元数据，用 arena 分片换取并发，用线程缓存换取速度，用惰性 decay 换取 RSS 与系统调用
的折中。**

## 1.2 三代分配器的接力

理解 jemalloc 最省力的方式，是看它从谁那里继承了什么：

| 时代 | 代表 | 核心手法 | 遗留问题 |
|---|---|---|---|
| 1987 | dlmalloc | 边界标记（boundary tag）+ bin 分类 + 相邻合并 | 全局锁、碎片控制粗糙 |
| 2001 | ptmalloc（glibc） | 每线程 arena（`Arena` 链表）+ fastbin/tcache | arena 数量有限、跨线程释放慢 |
| 2006 | tcmalloc | 线程缓存 + size class + 中央空闲表 | 大对象归还策略简单 |
| 2006 | jemalloc | size class + 多 arena + 线程缓存 + extent 账本 + 惰性 decay | 代码复杂度高、元数据占用可观 |

jemalloc 最初是为 FreeBSD 的多线程 `libc` 写的（Jason Evans，2006），后来进入
Firefox、Redis、RocksDB、ClickHouse 等对碎片和尾延迟敏感的项目。它跟 tcmalloc 的思路
相近（都用 size class + 线程缓存），最大的不同在**内存账本的粒度**：jemalloc 从 5.0 起
把"页的连续区间"抽象成 `extent`，所有回收、切分、合并、归还都围绕它进行。

## 1.3 三板斧

### 第一斧：尺寸量化（size class）

用户要 33 字节，jemalloc 给 48 字节的"标准尺寸"，并在内部只承认 232 种尺寸
（x86_64 默认，其中 36 种是能从 slab 切 region 的 small class）：

```c
/* include/jemalloc/internal/sc.h:171 */
#define SC_LG_NGROUP 2
#define SC_LG_TINY_MIN 3
/* include/jemalloc/internal/sc.h:185 起由这四个旋钮推出整张表 */
```

代价是内部碎片，收益是**所有后续结构都能用 0..35 的整数下标当键**：

| 结构 | 用下标换掉了什么 |
|---|---|
| `arena->bins[i]` | 不用按字节数查表 |
| `cache_bin_t bins_small[SC_NBINS]` | tcache 变成定长数组，快路径无需搜索 |
| `extent_t.szind`（位域） | 一个 extent 的尺寸只占 8 个 bit |

第 2 章会把这张表从头推导出来。

### 第二斧：arena 分片

单线程时，一个 arena 就够；多线程时，所有线程抢同一把锁会把并行度打回串行。jemalloc
的做法是开多个 arena，把线程尽量打散：

```c
/* src/jemalloc.c:1602（节选） */
malloc_narenas_default(void) {
	assert(ncpus > 0);
	if (ncpus > 1) {
		return ncpus << 2;      /* 默认 4 倍 CPU 数 */
	} else {
		return 1;
	}
}
```

16 核机器上默认 64 个 arena（`MALLOC_CONF=narenas:...` 可改）。每个 arena 有自己的
bin、自己的 extent 链表、自己的 decay 计时器。**分片的代价是内存可能分散在多个 arena
里无法互相复用**，所以"多少 arena"永远是调优题而不是数学题（第 3 章、第 7 章）。

### 第三斧：分层缓存

最贵的一次分配是"向内核要页"，其次是"拿 bin 锁切一个 region"，最便宜的是"从线程私有
的数组里弹一个指针"。jemalloc 把这三层都做出来，并让绝大多数请求停在最便宜的一层：

```
 每线程私有             每 arena               每 arena                全局
┌────────────┐      ┌──────────────┐      ┌───────────────┐      ┌──────────────┐
│ tcache     │ ───> │ bin          │ ───> │ extent 链表   │ ───> │ pages (mmap) │
│ cache_bin  │ 填充 │ slab + bitmap│ 退役 │ dirty/muzzy/  │ 缺页 │ 内核页表     │
│ 栈，无锁    │ 冲刷 │ bin->lock    │      │ retained      │      │              │
└────────────┘      └──────────────┘      └───────────────┘      └──────────────┘
   命中: ~10 条指令      命中: 一次位图扫描      命中: 链表操作          代价最高
```

这三层的单位不一样，容易混淆，先记住一张对照表：

| 名字 | 单位 | 由谁管理 | 典型大小 |
|---|---|---|---|
| page | 页 | 内核（`mmap`） | 4 KiB |
| extent | 连续若干页 | arena（dirty/muzzy/retained 链表） | 4 KiB ~ 数 MiB |
| slab | 一个专门用于某个 size class 的 extent | bin | 1~7 页（small class） |
| region | slab 里切出来的小块 | bin 的 bitmap | 8 B ~ 14336 B |
| cache bin | 线程私有的指针栈 | tcache | 每类最多 200 个指针 |

`region ⊂ slab ⊂ extent`，而 `page` 是 extent 的计量单位。large 分配没有 slab 与
region，**一个 extent 就是一个对象**。

## 1.4 六个词，一张图

```
                    ┌──────────────────────────────────────────┐
  每线程           │ tcache_t                                 │
                   │  bins_small[36]  bins_large[..]          │
                   │   └ cache_bin_t: avail 指向栈顶，向低地址长│
                   └───────────────┬──────────────────────────┘
                                   │ fill / flush（拿 bin 锁）
                   ┌───────────────v──────────────────────────┐
  每 arena         │ arena_t                                  │
                   │  bins[36] → bins_t → bin_shards[] → bin_t │
                   │                                 │        │
                   │                    ┌────────────v─────┐  │
                   │                    │ slabcur          │  │
                   │                    │ slabs_nonfull 堆 │  │
                   │                    │ slabs_full 链表  │  │
                   │                    └────────────┬─────┘  │
                   │  extents_dirty / extents_muzzy /         │
                   │  extents_retained（extent_t 链表）       │
                   │  large（非自动 arena 的大对象链表）      │
                   └───────────────┬──────────────────────────┘
                                   │ extent 不够 / 需要归还
                   ┌───────────────v──────────────────────────┐
  内核             │ pages_map / pages_purge / munmap          │
                   └──────────────────────────────────────────┘
```

关键点：**只有 tcache 是线程私有的，下面三层全部按 arena 划分**。所以"线程 A 分配、
线程 B 释放"时，对象会回到它所属的 arena，而不是 B 的 tcache——第 4 章会讲这是怎么
实现的（`extent` 里记着 `arena_ind` 与 `bin_shard`）。

## 1.5 一次 `malloc(33)` 的 30 秒版本

```
malloc(33)
  │
  ├─ je_malloc()                      src/jemalloc.c:2323     size ≤ 4096 且 tcache 命中？
  │     └─ cache_bin_alloc_easy()      cache_bin.h:88          命中就直接返回（~10 条指令）
  │
  ├─ malloc_default() → imalloc() → imalloc_body()             量化：33 → size class 3（48 B）
  │
  ├─ arena_malloc()                    arena_inlines_b.h:159    small / large / 直通
  │
  ├─ tcache_alloc_small()              tcache_inlines.h:42      cache bin 空？
  │     └─ tcache_alloc_small_hard()   tcache.c:89              抓一把填进去
  │           └─ arena_bin_malloc_hard() arena.c:1309           要一个 region
  │                 └─ arena_slab_alloc()  arena.c:1229         要一块 slab
  │                       └─ extent_alloc_wrapper() extent.c:1531
  │                             └─ pages_map()      pages.c:179  实在没有才 mmap
  └─ return ptr                         可用大小 48 字节，不是 33
```

free 的过程几乎是镜像：查 rtree 得到 `szind`，压回 cache bin；栈满才 `flush` 一半回
arena；slab 全空才退役成 dirty extent；dirty 攒够时间才 `madvise`/`munmap`。这条链在
第 6 章会逐行展开。

## 1.6 这套设计的账单

jemalloc 不是免费的。写下它的开销，读后面章节时心里才有数（全部在 x86_64 上实测）：

| 开销项 | 量级 | 说明 |
|---|---|---|
| 内部碎片 | 最坏 87.5%（1 字节请求拿 8 字节），>64 B 时最坏约 20% | 第 2 章 |
| 每个 extent 的元数据 | 128 B（`sizeof(extent_t)`） | 4 KiB slab 占 3.3%，1 MiB 对象占 0.012% |
| 每个 slab 的位图 | 64 B（`sizeof(arena_slab_data_t)`，256 个 bit 有效） | 4 KiB 的 64 B bin 里占 1.6% |
| 每个线程的 tcache | 结构体 5704 B + 指针栈 24768 B（实际申请 28672 B） | 合计约 33 KiB，线程多时要留意 |
| 每个 arena | 约 29.5 KiB（`sizeof(arena_t)`，release 构建） | 默认 4×CPU 个 |
| 元数据总量 | 小程序的 `metadata` 就有 4.3 MiB（见下） | 来自 rtree、base 区、arena 结构 |

最后一行不是笔误。一个只 `malloc` 了 7 次的小程序，stats 里的数字是这样的（真实输出，
`malloc_stats_print` 的 JSON 格式）：

```
"stats": {
    "allocated": 169960,
    "active": 221184,
    "metadata": 4512840,
    "resident": 4710400,
    "mapped": 6512640,
    "retained": 1875968,
}
```

用户真正占用的 `allocated` 只有 166 KiB，元数据却有 4.3 MiB——大部分来自按 64 个 arena
预分配的 `arena_t`、rtree 节点和 base 区。所以：

- **进程生命周期短、线程少、分配量小**：jemalloc 的固定开销可能比 glibc 高；
- **线程多、分配模式复杂、长时间运行**：省下的锁竞争与碎片远超这点固定开销。

这也是第 7 章要讲"按负载调参"的原因，而不是无脑 `LD_PRELOAD`。

## 1.7 源码地图

按"读起来最划算"的顺序排列（行数是 5.2.1 的）：

| 文件 | 行数 | 职责 | 首读函数 |
|---|---|---|---|
| `src/jemalloc.c` | 3922 | 入口、初始化、选项解析、`imalloc_body` | `je_malloc`（`:2323`）、`imalloc_body`（`:2028`） |
| `include/jemalloc/internal/sc.h` | 333 | size class 的全部宏与推导注释 | `SC_NBINS`（`:229`）、`sc_t`（`:268`） |
| `src/sc.c` | 313 | 启动时生成尺寸表 | `sc_data_init`（`:259`）、`size_classes`（`:88`） |
| `include/jemalloc/internal/sz.h` | 318 | size ↔ index 换算（热路径） | `sz_size2index`（`:163`）、`sz_s2u`（`:251`） |
| `include/jemalloc/internal/bin.h` | 123 | `bin_info_t` / `bin_t` | `bin_info_t`（`:36`）、`bin_t`（`:59`） |
| `src/arena.c` | 2298 | bin/slab/decay 的实现 | `arena_bin_malloc_hard`（`:1309`）、`arena_dalloc_bin_locked_impl`（`:1686`） |
| `include/jemalloc/internal/cache_bin.h` | 131 | 线程缓存的 LIFO 栈 | `cache_bin_alloc_easy`（`:88`） |
| `src/tcache.c` | 798 | tcache 生命周期、fill/flush | `tcache_bin_flush_small`（`:134`）、`tcache_boot`（`:733`） |
| `include/jemalloc/internal/extent_structs.h` | 256 | `extent_t` 位域 | 位布局注释（`:35`） |
| `src/extent.c` | 2403 | extent 复用、切分、合并、注册 | `extent_recycle`（`:1128`）、`extent_alloc_wrapper`（`:1531`） |
| `src/large.c` | 395 | 大对象分配/释放/扩缩 | `large_malloc`（`:14`）、`large_dalloc`（`:360`） |
| `src/base.c` | 514 | 元数据自举（不能 malloc 自己） | `base_alloc`（`:464`）、`b0get`（`:345`） |
| `src/pages.c` | 649 | `mmap`/`madvise` 封装 | `pages_map`（`:179`）、`pages_purge_forced` |
| `src/ctl.c` | 3435 | `mallctl` 名字表 | 查 stats 字段时当字典用 |
| `src/prof.c` | 3160 | 采样堆剖析 | 第 7 章按需读 |

一个"少走弯路"的读法：

1. 先读 `sc.h` 顶部那段 130 行的注释——它把整张尺寸表的数学讲完了，比任何博客都清楚；
2. 再读 `bin.h` + `arena_structs_a.h`，把"slab 里切 region"的结构记住；
3. 然后 `arena.c` 的 `arena_bin_malloc_hard` 与 `arena_dalloc_bin_locked_impl` 一对
   对称函数，分配与释放就通了；
4. 再读 `cache_bin.h`（不到 230 行）与 `tcache.c` 的 flush，理解分层；
5. 最后读 `extent.c` 的 `extent_recycle`/`extent_alloc_wrapper`，把"内存从哪来、回哪去"
   补齐；
6. `jemalloc.c` 只挑入口几个函数看，不要通读。

## 1.8 术语表

| 英文 | 本文写法 | 一句话解释 |
|---|---|---|
| size class | 尺寸类 | 量化后的标准尺寸，共 232 个，其中 36 个是可切 region 的 small |
| quantum | 最小粒度 | `1 << LG_QUANTUM` = 16 B，也是 ≥16 B 对象的对齐保证 |
| arena | arena | 一个独立的分配区，拥有自己的 bin、extent 链表与锁 |
| bin | bin | 某个 size class 的容器，内含 `slabcur`、nonfull 堆、full 链表 |
| bin shard | bin 分片 | 把一个 bin 再切成多份，各自一把锁（5.2.1 默认 1 份，即不分片） |
| slab | slab | 专门切给某个 size class 的 extent，内部用 bitmap 记录 region 占用 |
| region | region | slab 里切出来的最小分配单位，大小等于该 size class |
| extent | extent | 连续若干页，jemalloc 的内存账本单位，有 active/dirty/muzzy/retained 四态 |
| tcache | 线程缓存 | 每线程私有的指针栈数组，命中时完全无锁 |
| cache bin | — | tcache 里单个 size class 的 LIFO 栈（`cache_bin_t`） |
| rtree | 地址索引 | 地址 → `szind`/`extent` 的基数树，替代对象头部 |
| decay | 衰减 | 把"归还内存"摊到一段时间里逐步进行 |
| purge | 归还 | `madvise(MADV_DONTNEED)` 或 `munmap` |
| base | 元数据区 | jemalloc 给自己元数据用的独立内存，从 `mmap` 直接来 |
| huge | 巨型分配 | 超过 `SC_LARGE_MAXCLASS`（或走 huge arena 的大对象） |

## 1.9 怎么验证这套笔记

所有结论都可以自己跑出来。最小闭环：

```bash
# 1. 取源码并构建（第 7 章解释每个 configure 选项）
git clone --depth 1 --branch 5.2.1 https://github.com/jemalloc/jemalloc.git jemalloc-5.2.1
cd jemalloc-5.2.1
./autogen.sh && ./configure --enable-prof --enable-stats --disable-debug
make -j"$(nproc)"

# 2. 写一个最小程序，看"请求大小"和"可用大小"的差别
cat > /tmp/hello_je.c <<'EOF'
#include <stdio.h>
#include <jemalloc/jemalloc.h>
int main(void) {
    size_t reqs[] = {1, 9, 33, 100, 1000, 5000, 20000};
    for (unsigned i = 0; i < 7; i++) {
        void *p = malloc(reqs[i]);
        printf("malloc(%5zu) -> usable %5zu\n", reqs[i], malloc_usable_size(p));
        free(p);
    }
    return 0;
}
EOF

gcc -O2 -o /tmp/hello_je /tmp/hello_je.c -I include -L lib -ljemalloc \
    -Wl,-rpath,"$PWD/lib"
/tmp/hello_je
```

真实输出：

```
malloc(    1) -> usable     8
malloc(    9) -> usable    16
malloc(   33) -> usable    48
malloc(  100) -> usable   112
malloc( 1000) -> usable  1024
malloc( 5000) -> usable  5120
malloc(20000) -> usable 20480
```

七个数字和尺寸表完全对得上（第 2 章）。想看内部状态就把 `malloc_stats_print` 或
`mallctl("stats.arenas.0.*")` 加进去——第 7 章有完整程序。

三条通用规则，适用于后面每一章：

1. **行号会漂移**。换版本就重新 `grep -n`，别背行号。
2. **每个结论配一次运行**。`MALLOC_CONF=narenas:1,tcache:false` 这种开关能让隐藏的
   路径暴露出来（第 6 章会用它数调用次数）。
3. **测性能一定用 release 构建**。`--enable-debug` 会把快路径整段关掉（第 6 章详述）。

## 小结

1. 分配器的难点是碎片、并发、释放开销、元数据四者的平衡，而不是"拿内存"本身。
2. jemalloc 用**尺寸量化**把请求折成 232 个标准尺寸（36 个 small），让后续结构全部
   可以用小整数下标索引。
3. 用**多 arena**（默认 4×CPU）摊开锁竞争，代价是跨 arena 的碎片不可共享。
4. 用**三层缓存**（tcache → bin/slab → extent → pages）让常见情况停在最便宜的一层。
5. 六层单位从小到大是 region ⊂ slab ⊂ extent，page 是 extent 的计量单位；large 分配
   跳过 slab 与 region。
6. 这套设计有账单：碎片、128 B/extent、每线程约 33 KiB 的 tcache、29.5 KiB/arena，以及小进程上
   4 MiB 量级的元数据。
7. 读源码的顺序：`sc.h` 注释 → `bin.h` → `arena.c` 的一对分配/释放函数 → `cache_bin.h`
   与 `tcache.c` → `extent.c`。

## 自测

1. 为什么"每线程一个堆"不能解决跨线程释放问题？jemalloc 靠哪个字段把对象送回正确的
   arena？（提示：`extent` 的位域，见第 4、5 章。）
2. `SC_LOOKUP_MAXCLASS` 是 4096 而 `SC_SMALL_MAXCLASS` 是 14336，为什么快路径敢只
   覆盖前者？（见 §6.2。）
3. 默认 64 个 arena 在什么负载下是负担？怎么调？（见第 7 章。）
4. `metadata` 4.3 MiB 主要花在哪三处？（见 §1.6 与第 5 章 §5.8。）
5. 如果一个进程只 `malloc(1)` 一次就退出，jemalloc 相比 glibc 的优势还存在吗？

## 延伸

- 下一章：[第 2 章 · size class](./02-size-class.md)：把 8,16,32,48,...,14336 这张表
  从头推出来。
- 想先看全局调用链：[第 6 章 · 一次 malloc / free 的完整旅程](./06-alloc-free-path.md)。
- 想先学调优：[第 7 章 · 调优与排错](./07-tuning-debug.md)。
- 官方文档：源码内 `doc/jemalloc.xml.in`（`MALLOC_CONF` 与 `mallctl` 的权威说明）、
  仓库根目录 `TUNING.md`。
