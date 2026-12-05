---
title: "malloc 如何管理内存：glibc 2.44 的一条完整路径"
date: 2026-12-04 09:00:00 -0600
categories: [c, memory]
tags: [c, glibc, malloc, ptmalloc, memory, allocator, source-code]
description: >-
  malloc 只有两个函数，真正的活全在"复用"上。本文拿 glibc 2.44 的
  malloc/malloc.c 逐段对照：16 字节的 chunk 头、64 个 small bin、unsorted 与
  large bin、128 KiB 的 mmap 阈值和它的动态上调、8×CPU 的 arena；再补上两个
  让人查错文档的变化——2.44 里 fastbin 已经没了，tcache 的默认深度也从 7 项变成了
  16 项。每个结论都配一条本机可复现的实测。
---

`malloc` / `free` 只有两个函数，但把它写对很难。难点不在"向内核拿一块内存"——一次
`mmap` 就够——而在于**在成千上万次任意大小的申请与释放之间，让地址空间保持可复用、
多线程不互相等、元数据不失控、RSS 又不要永远降不下来**。

这篇不重复 [jemalloc 全景](/posts/jemalloc-internals-overview/)那套"三层缓存"叙事，
而是走另一条路：跟着 **glibc 2.44** 的 `malloc/malloc.c` 走一遍，看它用**一种数据结构**
（chunk）和**两套账本**（tcache + arena bins）把这件事做完。文中的 glibc 行号以
2.44 为准，数字都是本机（Linux 6.18.49 / glibc 2.44 / gcc 16.2.1 / 16 核）跑出来的。

先把六个结论摆出来：

1. **glibc 的元数据在对象前面**：每块内存前 16 字节是 `size`/`prev_size`，所以用户
   指针 = chunk + 16，`usable = chunk - 8`，尺寸以 16 字节为粒度向上取整。
2. **小尺寸靠"每线程 LIFO 栈"（tcache）挡住**，默认每个尺寸类缓存 **16** 个；2.35 时代
   的经典答案是 7 —— 你记得的那个数字已经过期了。
3. **2.44 里 fastbin 不存在了**。`M_MXFAST` 还在 `mallopt()` 里，但实现是 `return 1;`，
   不起任何作用。小空闲块现在直接进 smallbin。
4. **arena 数量是 8 × CPU**，每个 arena 一把锁；实测 16 个线程建出 15 个 arena。
5. **128 KiB 是 `brk` 与 `mmap` 的分界，而且这个阈值是动态的**：释放过一个 mmap 块之后，
   同尺寸的下一次申请会改走堆。实测 `hblkhd` 从 208896 变回 0。
6. **`free` 不等于还内存**：400 MiB 全部 `free` 之后 RSS 一动不动，`malloc_trim(0)` 才掉到
   2.8 MB，而它归还的方式是 `madvise(MADV_DONTNEED)`，不是 `brk` 收缩。

## 一、唯一的砖头：chunk

glibc 的分配器只有一种数据结构：

```c
/* malloc/malloc.c:984 */
struct malloc_chunk {

  INTERNAL_SIZE_T      mchunk_prev_size;  /* Size of previous chunk (if free).  */
  INTERNAL_SIZE_T      mchunk_size;       /* Size in bytes, including overhead. */

  struct malloc_chunk* fd;         /* double links -- used only if free. */
  struct malloc_chunk* bk;

  /* Only used for large blocks: pointer to next larger size.  */
  struct malloc_chunk* fd_nextsize; /* double links -- used only if free. */
  struct malloc_chunk* bk_nextsize;
};
```

用户拿到的是 `chunk + 16`（`chunk2mem`，`malloc.c:1110`）。所以"头 16 字节"这个概念
永远成立，只是**已分配 chunk 的 `prev_size` 那 8 字节是借给前一个 chunk 当 footer 用的**，
这就是 `usable = chunk - 8` 的原因。`size` 的低三位：

| 位 | 名字 | 含义 |
| --- | --- | --- |
| 0 | `PREV_INUSE` | 前一个 chunk 正在使用（此时 `prev_size` 无意义） |
| 1 | `IS_MMAPPED` | 这块是 `mmap` 来的，不在任何 arena 里 |
| 2 | `NON_MAIN_ARENA` | 属于非主 arena，可用 `heap_for_ptr` 反查 `heap_info` |

请求怎么折成 chunk 大小，只有一个表达式：

```c
/* malloc/malloc.c:1133 */
static __always_inline size_t
checked_request2size (size_t req)
{
  if (__glibc_unlikely (req > PTRDIFF_MAX))
    return SIZE_MAX;

  return (req + SIZE_SZ + MALLOC_ALIGN_MASK < MINSIZE
	  ? MINSIZE
	  : (req + SIZE_SZ + MALLOC_ALIGN_MASK) & ~MALLOC_ALIGN_MASK);
}
```

`SIZE_SZ = 8`、`MALLOC_ALIGN_MASK = 15`、`MINSIZE = 32`。也就是说：**加 8 字节头，再向上
对齐到 16**。这份量化非常"省"——只留头部，不做 size class 表——代价是每个尺寸都要单独
一个 bin，后面会看到 bin 一共 128 个。

实测（`malloc_usable_size` 就是用户真正能用的字节数）：

```
malloc(    0) usable    24  -> chunk    32
malloc(    1) usable    24  -> chunk    32
malloc(   24) usable    24  -> chunk    32
malloc(   25) usable    40  -> chunk    48
malloc(  100) usable   104  -> chunk   112
malloc( 1000) usable  1000  -> chunk  1008
malloc( 2000) usable  2008  -> chunk  2016
malloc( 4096) usable  4104  -> chunk  4112
```

注意 1000 和 2000 两行：1000 一行 `usable` 正好等于请求，2000 一行只多 8 字节。glibc
在这里**不是**按 2 的幂量化，而是按 16 字节步长精确贴合——这一点和 jemalloc 的 232 个
size class 是完全不同的取舍（用 bin 数量换贴合度，详见后面的对照表）。

直接用指针验证头部存在：

```
$ ./hdr
p=0x5629516f0010 usable=104 prev_size=0 size=0x71 (chunk=112, P=1)
after free, first 16 bytes of user data: 0x5629516f0 0x8f59645789fca748
```

`p - 8` 处是 `0x71`：大小 112、`PREV_INUSE = 1`。`free` 之后用户数据区的前 16 字节被
覆盖成 tcache 的 `next`（被 Safe-Linking 异或过的值，所以看起来像 `0x...6f0`）和
`key`（用来抓双重释放）。**"free 之后内容不变"从来不是 glibc 的承诺。**

## 二、两套账本：tcache 与 arena bins

一个 arena 里有 128 个 bin（`malloc.c:1375`，`NBINS 128`）：

| 下标 | 内容 | 说明 |
| --- | --- | --- |
| 1 | unsorted bin | 刚释放的大块先扔这里，下次分配时再归类；小块直接进 smallbin |
| 2–63 | 62 个 small bin | 每个 bin 只装一种 chunk 大小，16 字节一档，覆盖 chunk 32..1008 |
| 64–126 | large bin | 按 2 的幂分组，各组档宽 64 / 512 / 4096 / 32768 / 262144 字节，组内按大小排序 |

small bin 的"一档一个尺寸"是有意的：只要命中就**一定是 exact fit**，不需要搜索。large bin
用 `fd_nextsize`/`bk_nextsize` 做跳表，找 best fit。

而在这之前，还有一层每个线程自己的账本：

```c
/* malloc/malloc.c:2707 */
typedef struct tcache_entry
{
  struct tcache_entry *next;
  /* This field exists to detect double frees.  */
  uintptr_t key;
} tcache_entry;

/* malloc/malloc.c:2720 */
typedef struct tcache_perthread_struct
{
  uint16_t num_slots[TCACHE_MAX_BINS];
  tcache_entry *entries[TCACHE_MAX_BINS];
} tcache_perthread_struct;
```

结构本身就是"76 个计数器 + 76 个栈顶指针"（`TCACHE_MAX_BINS = 64 + 12`），一共
760 字节，按需在第一次 free 时才分配。`malloc`/`free` 的快路径就是在这两个数组上加减。
所以分配到 tcache 命中时：

- 不取任何锁；
- 只查一个下标（`csize2tidx(nb) = (nb - 32) / 16`）；
- 返回栈顶。

### 2.44 里三个会让人查错文档的变化

教材里（以及本仓库 [jemalloc 笔记第 10 章](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/10-fragmentation-tuning.md)的对照表里）
的那张经典流程图是 `tcache → fastbin → smallbin → unsorted → largebin → top`。
这个顺序在 glibc 2.44 上已经不对了：

```c
/* malloc/malloc.c:287（TCACHE 相关常量） */
# define TCACHE_SMALL_BINS		64
# define TCACHE_LARGE_BINS		12 /* Up to 4M chunks */
# define TCACHE_MAX_BINS	(TCACHE_SMALL_BINS + TCACHE_LARGE_BINS)
...
# define TCACHE_FILL_COUNT 16
```

```c
/* malloc/malloc.c:4800 */
static __always_inline int
do_set_mxfast (size_t value)
{
  return 1;
}
```

1. **fastbin 没了。** 全文搜不到 `fastbin_index`/`get_max_fast`，`M_MXFAST` 变成"接受但
   什么都不做"。以前"小块不合并、留在单链表里"的红利，现在由 tcache 承担。
2. **tcache 默认从 7 项变成 16 项。** `TCACHE_FILL_COUNT` 改成了 16，一档缓存翻倍。
3. **新增 12 个"大 tcache bin"**：在 64 个 16 字节粒度的小 bin 之后，还有按 2 的幂分组的
   12 档（最大 4 MiB chunk），**但要开 `glibc.malloc.tcache_max` 才生效**，默认只覆盖
   chunk ≤ 1040（用户 ≤ 1032）。

这三件事都能用实验直接确认。下面这个探针：分配 20 个同尺寸块，按 0..19 的顺序释放，再连续
申请 20 次，看每次拿回来的是哪一块。

```
size=  100 n=20  free: 0 1 2 .. 19   reuse: 15 14 13 12 11 10 9 8 7 6 5 4 3 2 1 0 -1 -1 -1 -1
size= 2000 n=20  free: 0 1 2 .. 19   reuse: -1 -1 -1 -1 ...（全部新地址）
```

- 前 16 次是严整的**倒序**：LIFO 栈，深度就是 16。
- 后面 4 个 `-1`：那 4 块没进 tcache，直接进了 arena——经过合并/切分之后拿回来的地址
  不一定等于原来的块，探针就匹配不上了。
- 换两个旋钮的行为：

```
$ GLIBC_TUNABLES=glibc.malloc.tcache_count=7 ./tcache 1000 20
size= 1000 n=20  reuse: 6 5 4 3 2 1 0 -1 -1 ...

$ GLIBC_TUNABLES=glibc.malloc.tcache_max=1000000 ./tcache 2000 20
size= 2000 n=20  reuse: 15 14 13 12 11 10 9 8 7 6 5 4 3 2 1 0 -1 -1 -1 -1
```

第一条把 16 改回 7，就复现了所有老文章里"7 项 tcache"的世界——这也说明**判断 tcache
行为必须写清 glibc 版本**，它跨版本变过不止一次。

## 三、一次 malloc 的路径：一层缓存 + 四段搜索

```c
/* malloc/malloc.c:3100（节选，行内中文注释为本文所加） */
void *
__libc_malloc (size_t bytes)
{
#if USE_TCACHE
  size_t nb = checked_request2size (bytes);

  if (nb < mp_.tcache_max_bytes)
    {
      size_t tc_idx = csize2tidx (nb);

      if (__glibc_likely (tc_idx < TCACHE_SMALL_BINS))
        {
	  if (tcache->entries[tc_idx] != NULL)
	    return tcache_get (tc_idx);      /* 快路径：一次数组访问 */
	}
      else
        {
	  tc_idx = large_csize2tidx (nb);
	  void *victim = tcache_get_large (tc_idx, nb);
	  if (victim != NULL)
	    return victim;
	}
    }
#endif

  return __libc_malloc2 (bytes);             /* 慢路径：进 arena，可能加锁 */
}
```

慢路径 `_int_malloc`（`malloc.c:3554`）按顺序试：

1. **small bin**：`in_smallbin_range(nb)` 直接取目标 bin 的最后一个 chunk，一定是 exact fit。
   顺手做一件事：把同一 bin 里剩下的块**搬进 tcache**（`malloc.c:3629` 附近的
   `while (tcache->num_slots[tc_idx] != 0 && (tc_victim = last (bin)) != bin)`）——
   tcache 不是"用完再补"，而是每次路过就补满。
2. **unsorted bin**：从 `bk` 端拆，逐个判断——正好够大就直接拿走（exact fit）；
   不够就按大小扔进 small/large bin。小块请求还有一条特例：如果 unsorted 里只有一个
   chunk，且它是上次切剩的"last remainder"，就优先用它（局部性）。
3. **large bin**：best fit，必要时切一刀，余料进 unsorted。
4. **top chunk**：从堆顶切。
5. **`sysmalloc`**（`malloc.c:2131`）：真的要向内核要内存了，`brk` 还是 `mmap` 见下一节。

## 四、一次 free 的两条路：退回 tcache，或者进 arena 合并

```c
/* malloc/malloc.c:3136（节选，行内中文注释为本文所加） */
void
__libc_free (void *mem)
{
  ...
#if USE_TCACHE
  if (__glibc_likely (size < mp_.tcache_max_bytes))
    {
      tcache_entry *e = (tcache_entry *) chunk2mem (p);
      if (__glibc_unlikely (e->key == tcache_key))
        return tcache_double_free_verify (e);       /* 同一个 key 出现两次 = 双重释放 */
      ...
	    return tcache_put (p, tc_idx);            /* 压回线程栈，不碰锁 */
    }
#endif
  ...
  _int_free_chunk (arena_for_chunk (p), p, size);   /* 慢路径 */
}
```

tcache 满了或者尺寸太大，就走 `_int_free_chunk` → `_int_free_merge_chunk`。慢路径的逻辑可以
用一句话概括：**能合并就合并，合完按大小归档，贴着堆顶就直接并进 top**。

```c
/* malloc/malloc.c:4153（节选，行内中文注释为本文所加） */
static INTERNAL_SIZE_T
_int_free_create_chunk (mstate av, mchunkptr p, INTERNAL_SIZE_T size,
			mchunkptr nextchunk, INTERNAL_SIZE_T nextsize)
{
  if (nextchunk != av->top)
    {
      bool nextinuse = inuse_bit_at_offset (nextchunk, nextsize);
      if (!nextinuse) {                      /* 向前合并 */
	unlink_chunk (av, nextchunk);
	size += nextsize;
      } else
	clear_inuse_bit_at_offset (nextchunk, 0);

      if (!in_smallbin_range (size))
        { /* 大的进 unsorted，等下次 malloc 再归类 */
          bck = unsorted_chunks (av); ...
        }
      else
        { /* 小的直接进 smallbin，不污染 unsorted */
          int chunk_index = smallbin_index (size);
          bck = bin_at (av, chunk_index); ...
        }
      ...
    }
  else
    {
      size += nextsize;                      /* 贴着 top：整块并进 top */
      set_head (p, size | PREV_INUSE);
      av->top = p;
    }
  return size;
}
```

向后合并发生在更早的 `_int_free_merge_chunk` 里：`if (!prev_inuse(p))` 就顺着 `prev_size`
往回走，把前一个空闲块 `unlink` 下来一起算。这里就是 `PREV_INUSE` 位的全部价值——一次
读位、一次减法就找到前一个 chunk 的头，不需要任何查找表。

## 五、brk 还是 mmap：128 KiB 和一个会动的阈值

`sysmalloc` 的分支判断只有这么几行（`malloc.c:2163`）：

```c
  if (av == NULL
      || ((unsigned long) (nb) >= (unsigned long) (mp_.mmap_threshold)
	  && (mp_.n_mmaps < mp_.n_mmaps_max)))
    { ... sysmalloc_mmap (nb, pagesize, 0) ... }
```

`mp_.mmap_threshold` 默认 128 KiB，`n_mmaps_max` 默认 65536。**大于阈值就走 `mmap`，
每块一个独立的 VMA，`free` 时直接 `munmap` 还给内核；小于阈值就从 arena 的 top 上切，
走 `brk`。**

这个阈值是**动态**的——释放 mmap 块时会被抬高：

```c
/* malloc/malloc.c:4085（munmap_chunk 之前） */
    if (!mp_.no_dyn_threshold
        && chunksize_nomask (p) > mp_.mmap_threshold
        && chunksize_nomask (p) <= DEFAULT_MMAP_THRESHOLD_MAX)
      {
        mp_.mmap_threshold = chunksize (p);
        mp_.trim_threshold = 2 * mp_.mmap_threshold;
      }
```

`DEFAULT_MMAP_THRESHOLD_MAX = 4 * 1024 * 1024 * sizeof(long)`（`malloc.c:802`），64 位下是
**32 MiB**。这条经验规则的意思是：既然你释放了一个 200 KiB 的 mmap 块，说明这个尺寸是
反复用的，下次就别再建 VMA 了，改从堆里切。用 `mallinfo2().hblkhd`（所有 mmap 块的总字节）
能直接看到它在发生：

```
$ ./mmapthr
malloc(100K)                 hblkhd=       0 arena=  139264   <- 从堆切
malloc(200K) #1              hblkhd=  208896 arena=  139264   <- 超阈值，走 mmap
free(200K)                   hblkhd=       0 arena=  139264
malloc(200K) #2              hblkhd=       0 arena=  344064   <- 阈值被抬到 200K，改走堆
malloc(200K) #3              hblkhd=       0 arena=  344064
malloc(40M)                  hblkhd=41947136 arena=  344064   <- 超 32 MiB 上限，永远 mmap
```

第 2 行和第 4 行的对比就是"动态阈值"的全部证据：同一个请求，第一次是 `mmap`，释放一次
之后变成 `brk`。所以**不要用 `strace -e mmap` 统计"程序申请了多少内存"**，它统计的是
VMA 数量，阈值一抬结果就变了。

## 六、arena：8 × CPU，一把锁管一片

单线程下一个全局堆最省内存；多线程下所有线程抢同一把锁，并行度直接打回串行。glibc 的做法
和 jemalloc 一样——开多个 arena，每个 arena 有自己的 bin 数组、top chunk 和一把互斥锁：

| 项 | glibc 2.44 | jemalloc 5.2 |
| --- | --- | --- |
| 默认 arena 数 | 8 × CPU（`mp_.arena_test = 8`，`malloc.c:1657`） | 4 × CPU |
| 线程与 arena | 按需创建，线程首次分配时挂上去 | 线程首次分配时绑定，之后不变 |
| 上限控制 | `MALLOC_ARENA_MAX` / `mallopt(M_ARENA_MAX)` | `MALLOC_CONF=narenas:` |
| 非主 arena 的内存 | `heap_info` + 64 KiB 对齐的 mmap 段，chunk 的 `A` 位标记 | extent 挂在 arena 上 |

实测：16 个线程各分配 64 块 30 KB 再释放，`malloc_stats()` 打印出 15 个 Arena；把
`MALLOC_ARENA_MAX=2` 后只剩 2 个：

```
$ ./arenas | grep -c '^Arena'
15
$ MALLOC_ARENA_MAX=2 ./arenas | grep -c '^Arena'
2
```

arena 多了的好处是锁冲突少，坏处和 jemalloc 一样——**碎片不能跨 arena 复用**：A arena 空着
一堆页，B arena 照样去 `mmap` 新内存。所以在容器里经常能看到"限制 `MALLOC_ARENA_MAX` 之后
RSS 反而更稳"。

另外注意 `__libc_malloc2` 开头那句 `if (SINGLE_THREAD_P)`（`malloc.c:3071`）：单线程进程
根本不会碰锁，直接操作 `main_arena`。所以"glibc 的分配要加锁"这句话，对单线程程序是错的。

## 七、free 之后，内存到底去哪了

这是最容易被误解的一节。三个实验，三种结果。

**实验 A：400 MiB 的 4 KiB 块，全部 `free`。**

```
100000 × malloc(4096) → RSS=404032 kB  arena=411299840
全部 free            → RSS=404360 kB  arena=411299840
malloc_trim(0)       → RSS=  2804 kB  arena=411209728
```

`free` 阶段 RSS **一个字节都没退**，`malloc_trim(0)` 才把它清到 2.8 MB。这里有两件事：

- `free` 里那条自动收缩路径（`_int_free_maybe_trim` → `systrim`）在这台机器上没有兑现
  （实验 B 单独验证了这一点）；
- 2.44 的 `malloc_trim` 已经不靠收缩 `brk` 了，`mtrim()`（`malloc.c:4452`）会**遍历所有
  bin**，对每个足够大的空闲 chunk 的**整页部分**做 `madvise(MADV_DONTNEED)`，最后才对主
  arena 试一次 `systrim`。`strace` 里能看到那个大动作：

```
madvise(0x55d30456b000, 411193344, MADV_DONTNEED) = 0
```

一次 `madvise` 归还 411 MB——**不是 `munmap`，不是 `brk` 收缩，VMA 还在，只是物理页丢掉了**。

**实验 B：单块 64 MiB，禁用 mmap，让它走 `brk`，然后 `free`。**

```
alloc=67232 kB  freed=67556 kB        (RSS 不减；strace 里也没有 brk 收缩)
```

代码里 `_int_free_maybe_trim`（`malloc.c:4225`）确实还在，条件也满足（合并后 ≥ 64 KiB、
top ≥ `trim_threshold`），但在这台机器上我没观察到 `brk` 回缩。这一条我只写实测、不写结论：
**"free 会自动把堆还回去"这个印象在 glibc 2.44 上不可靠，别依赖它。**

**实验 C：大块（> 128 KiB）走 mmap。**

```
2000 × malloc(204800) + touch  → RSS=410032 kB  hblkhd=417792000
全部 free                      → RSS=  2032 kB  hblkhd=0
```

mmap 的块 `free` 就是 `munmap`，RSS 立刻归零。所以"内存不还" 只发生在 `brk` 那一侧。

**再加一个观测手段：`mallinfo2`。** `arena` 是堆里拿到的总字节，`hblkhd` 是 mmap 块总
字节，`uordblks` 是在用字节，`fordblks` 是空闲字节。**看 `hblkhd` 就能立刻分清"这块内存
在 mmap 侧还是 brk 侧"**，这是排查 RSS 问题时最便宜的一步。

## 八、和 jemalloc 的对照：同一个问题的两张答案

| 维度 | glibc 2.44（ptmalloc） | jemalloc 5.2 |
| --- | --- | --- |
| 元数据位置 | 对象前 16 字节 chunk 头 | 对象外（rtree 反查），**头上没有 header** |
| 尺寸量化 | 16 字节粒度，128 个 bin | 232 个 size class，36 个 small bin |
| 线程缓存 | tcache，默认每档 16 个，LIFO | tcache 指针栈，`ncached_max` 按尺寸算 |
| 小对象容器 | chunk（头部 + 对齐填充） | slab（位图 + region） |
| 多线程 | arena = 8×CPU，每 arena 一把 mutex | arena = 4×CPU，bin 内再分片 |
| 归还策略 | 手动 `malloc_trim`，或 mmap 块 `munmap` | `dirty → muzzy → retained` 衰减，默认 10 秒 |
| 大块来源 | `brk`（<128 KiB）/ `mmap` | `extent` → `mmap` |
| 观测接口 | `mallinfo2` / `malloc_info` / `malloc_stats` | `stats.*` / `prof` |
| 调优入口 | `mallopt` + `MALLOC_*` 环境变量 | `MALLOC_CONF` |

一句话总结：**glibc 把元数据放在对象头上，用"合并 + 128 个 bin"换精确贴合；jemalloc
把元数据搬到外面，用 size class + extent 账本换索引速度和可控的衰减**。前者对短命进程更
省（没有 4.3 MiB 级别的固定元数据开销），后者对"线程多、分配模式杂、长期运行"的进程更稳。

需要更细的对照（碎片怎么量、RSS 不降的四种真相）在
[jemalloc 笔记第 10 章](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/10-fragmentation-tuning.md)里。

## 九、能用上的五件事

1. **`malloc_trim(0)` 是唯一可靠的"还内存"手段。** 放在批处理结束、Rails worker 空闲
   回调里都值；调用开销是一次遍历 + 若干 `madvise`，不要在热路径里调。
2. **看 `hblkhd` 再动手。** `hblkhd` 大 → mmap 侧，`free` 就该还；`arena` 大而 `uordblks`
   小 → 堆侧缓存/碎片，只有 trim 能救。
3. **`MALLOC_ARENA_MAX` 是容器的第一旋钮。** 高并发下 8×CPU 个 arena 会让 RSS 显得
   远大于实际用量。
4. **`GLIBC_TUNABLES` 能调 tcache**：`glibc.malloc.tcache_count`（默认 16）改变每档深度，
   `glibc.malloc.tcache_max`（默认约 1 KiB）打开那 12 个大档。调之前先量，`tcache` 越深
   越容易"free 了但 RSS 不降"。
5. **别信 2.35 时代的文档。** fastbin 已经移除、tcache 深度翻倍、`M_MXFAST` 是空操作。
   你要验证任何一条结论，`malloc_stats()` + `strace` + 一个 20 行的探针程序足够。

## 附：复现

六个探针都在仓库 [`malloc-notes/experiments/`](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/malloc-notes/experiments)，单文件 C，编译即跑：

```bash
gcc -O2 -o sizes   g01_sizes.c          && ./sizes      # usable 尺寸表
gcc -O2 -o tcache  g02_tcache_depth.c   && ./tcache 1000 20
gcc -O2 -o mmapthr g03_mmap_threshold.c && ./mmapthr    # hblkhd 与动态阈值
gcc -O2 -o arenas  g04_arenas.c -lpthread && ./arenas | grep -c '^Arena'
gcc -O2 -o rss     g05_free_vs_trim.c   && ./rss plain  # free 与 malloc_trim
gcc -O0 -o hdr     g06_chunk_header.c   && ./hdr        # chunk 头

# 源码对照（本文行号依据）
curl -sSL -o malloc.c \
  "https://sourceware.org/git/?p=glibc.git;a=blob_plain;f=malloc/malloc.c;hb=glibc-2.44"
```

本文所有数字来自 Linux 6.18.49 / glibc 2.44 / gcc 16.2.1 / 16 核。换版本必须重新核对，
尤其是 tcache 深度、arena 数和 fastbin 的有无——这三件事近五年都变过。

同一条主线的另一侧：[jemalloc 内存管理全景](/posts/jemalloc-internals-overview/)，
以及它的分章笔记 [jemalloc 源码研究](/learning/jemalloc/)。

<!-- source-index:begin -->

## 源码索引

对照版本：[`glibc@glibc-2.44`](https://sourceware.org/git/?p=glibc.git;a=shortlog;h=refs/tags/glibc-2.44)（tag `glibc-2.44`；文中把 `malloc/malloc.c` 简写成 `malloc.c`）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `malloc/malloc.c` | L802 | [查看](https://sourceware.org/git/?p=glibc.git;a=blob;f=malloc/malloc.c;hb=glibc-2.44#l802) |
| `malloc/malloc.c` | L1110 | [查看](https://sourceware.org/git/?p=glibc.git;a=blob;f=malloc/malloc.c;hb=glibc-2.44#l1110) |
| `malloc/malloc.c` | L1375 | [查看](https://sourceware.org/git/?p=glibc.git;a=blob;f=malloc/malloc.c;hb=glibc-2.44#l1375) |
| `malloc/malloc.c` | L1657 | [查看](https://sourceware.org/git/?p=glibc.git;a=blob;f=malloc/malloc.c;hb=glibc-2.44#l1657) |
| `malloc/malloc.c` | L2131 | [查看](https://sourceware.org/git/?p=glibc.git;a=blob;f=malloc/malloc.c;hb=glibc-2.44#l2131) |
| `malloc/malloc.c` | L2163 | [查看](https://sourceware.org/git/?p=glibc.git;a=blob;f=malloc/malloc.c;hb=glibc-2.44#l2163) |
| `malloc/malloc.c` | L3071 | [查看](https://sourceware.org/git/?p=glibc.git;a=blob;f=malloc/malloc.c;hb=glibc-2.44#l3071) |
| `malloc/malloc.c` | L3554 | [查看](https://sourceware.org/git/?p=glibc.git;a=blob;f=malloc/malloc.c;hb=glibc-2.44#l3554) |
| `malloc/malloc.c` | L3629 | [查看](https://sourceware.org/git/?p=glibc.git;a=blob;f=malloc/malloc.c;hb=glibc-2.44#l3629) |
| `malloc/malloc.c` | L4225 | [查看](https://sourceware.org/git/?p=glibc.git;a=blob;f=malloc/malloc.c;hb=glibc-2.44#l4225) |
| `malloc/malloc.c` | L4452 | [查看](https://sourceware.org/git/?p=glibc.git;a=blob;f=malloc/malloc.c;hb=glibc-2.44#l4452) |

<!-- source-index:end -->
