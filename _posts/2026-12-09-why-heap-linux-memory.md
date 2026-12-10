---
title: "为什么叫堆：栈/堆模型与 Linux 的堆内存管理"
date: 2026-12-09 12:00:00 -0600
categories: [linux, memory]
tags: [linux, memory, heap, malloc, glibc, brk, mmap, virtual-memory, page-fault]
description: >-
  "堆"这个名字来自"一摞盘子 vs 一堆杂物"，跟优先队列那个 heap 没有关系。本文把栈/堆放回进程地址
  空间的真实形状里，再从内核的 VMA、brk/mmap、缺页、buddy 一路讲到 glibc 2.44 的 chunk/bins/tcache，
  最后用本机实测说明 1 KiB 走 brk、1 MiB 走 mmap，以及 free 之后 RSS 为什么不掉。
---

"内存分为 stack 和 heap"这句话，一半是操作系统的现实，一半是语言运行时的约定。真正值得追问的是两件事：**为什么叫 heap**，以及 **Linux 到底怎么"管理"这块内存**——内核只管映射和页，分配器才管块。

本文按"模型 → 名字 → 内核层 → 用户层 → 实测 → 观测"的顺序展开。实测环境：Linux 6.18.49（x86-64，4 KiB 页，THP=always）、glibc 2.44、`ulimit -s` 8 MiB、`vm.overcommit_memory=0`。

## TL;DR

- **"堆"是比喻，不是数据结构**：栈像一摞盘子（LIFO、连续、编译器管），堆像一堆杂物（任意大小、任意顺序、分配器管）；C++ 标准里叫它 **free store**，跟 `std::priority_queue` 的 heap 无关。
- 内核没有"栈/堆"这两类内存，只有 **VMA**、页表和物理页；`[heap]` 只是 procfs 给"覆盖 program break 的那个 VMA"贴的标签。
- 内核侧三条路：`brk` 扩/缩 `[heap]`，`mmap` 新建匿名映射（大块和线程 arena），首次写入触发缺页，由 buddy 分配器给物理页。
- 用户侧是 glibc `malloc`（ptmalloc2）：chunk 头 16 字节、`tcache`/`fastbins`/`smallbins`/`largebins`/`unsorted`、top chunk；默认 `M_MMAP_THRESHOLD` 128 KiB，主 arena 用 `brk`，其它 arena 和大块用 `mmap`。
- **`free()` 不等于还给内核**：小块留在 bin/tcache 里，大块（mmap 出来的）立刻 `munmap`，主 arena 要等 top chunk 超过 trim 阈值或 `malloc_trim(0)`。
- 本机实测：`malloc(1024)` 让 `brk` 一次涨了 `0x21000`（135168 B ≈ 128 KiB top pad + 一页），`malloc(1 MiB)` 直接 `mmap(1052672)`，`free` 之后 `brk` 一点没退。

<details markdown="1">
<summary>English</summary>

- **"Heap" is a metaphor, not a data structure**: a stack of plates (LIFO, contiguous, compiler-managed) vs a pile of junk (arbitrary sizes and order, allocator-managed). The C++ standard calls it the **free store**; it has nothing to do with the heap used by `std::priority_queue`.
- The kernel has no "stack/heap" memory types—only **VMAs**, page tables, and physical pages. `[heap]` is just the label procfs puts on the VMA covering the program break.
- Kernel side has three paths: `brk` grows/shrinks `[heap]`, `mmap` creates anonymous mappings (large blocks, thread arenas), the first write faults pages in from the buddy allocator.
- User side is glibc `malloc` (ptmalloc2): 16-byte chunk headers, `tcache`/`fastbins`/`smallbins`/`largebins`/`unsorted`, top chunk; default `M_MMAP_THRESHOLD` is 128 KiB; the main arena uses `brk`, other arenas and large blocks use `mmap`.
- **`free()` is not "give it back to the kernel"**: small blocks stay in bins/tcache, mmap'd blocks are `munmap`ed immediately, the main arena only shrinks past the trim threshold or via `malloc_trim(0)`.
- Measured here: `malloc(1024)` grew `brk` by `0x21000` (135168 B ≈ 128 KiB top pad + one page); `malloc(1 MiB)` issued `mmap(1052672)`; after `free`, `brk` did not move at all.

</details>

## 一、先把栈/堆放回地址空间

"栈和堆"是语言运行时的分区，不是内核的分区。内核眼里只有一个进程的**虚拟地址空间**，由若干 VMA 组成：

```text
559ad4735000-559ad4756000 rw-p 00000000 00:00 0   [heap]      ← brk 区（本文实测）
7ffd...                    rw-p 00000000 00:00 0   [stack]     ← 主线程栈，向低地址长
7fd1ae4c8000-...           rw-p 00000000 00:00 0               ← 匿名 mmap（大块 malloc、线程栈…）
7ffb...                    r--p 00000000 00:00 0   [vvar]
7ffb...                    r-xp 00000000 00:00 0   [vdso]
```

| | stack | heap |
|---|---|---|
| 谁管 | 编译器发 prologue/epilogue；内核按需长 VMA | libc 分配器（`malloc`/`free`）；内核只给页 |
| 生命周期 | 函数帧，严格 LIFO | 任意顺序 alloc/free |
| 位置 | 靠近栈顶的一块 VMA，向低地址长 | `brk` 区向高地址长，**外加**匿名 `mmap` 区 |
| 单次成本 | 指针加减 + 偶尔缺页 | 找 bin/free list，必要时一次系统调用 |
| 碎片 | 无（LIFO） | 内部 + 外部碎片 |
| 上限 | `RLIMIT_STACK`（默认 8 MiB）、guard page | RAM + swap + overcommit、`RLIMIT_AS`、cgroup `memory.max` |

两个常见误解：线程**不共享**一个栈（每个线程一条匿名 `mmap` 栈）；"堆"也**不是一整块连续内存**——glibc 下它是主 arena 的 `[heap]` 加上许多匿名映射。

<details markdown="1">
<summary>English</summary>

"Stack and heap" is a language-runtime partition, not a kernel partition. The kernel sees one **virtual address space** made of VMAs:

```text
559ad4735000-559ad4756000 rw-p 00000000 00:00 0   [heap]      ← brk region (measured here)
7ffd...                    rw-p 00000000 00:00 0   [stack]     ← main thread stack, grows down
7fd1ae4c8000-...           rw-p 00000000 00:00 0               ← anonymous mmap (large mallocs, thread stacks…)
7ffb...                    r--p 00000000 00:00 0   [vvar]
7ffb...                    r-xp 00000000 00:00 0   [vdso]
```

| | stack | heap |
|---|---|---|
| Managed by | compiler emits prologue/epilogue; kernel grows the VMA on demand | libc allocator (`malloc`/`free`); kernel only provides pages |
| Lifetime | function frames, strict LIFO | arbitrary alloc/free order |
| Location | one VMA near the top, grows down | `brk` region grows up, **plus** anonymous `mmap` areas |
| Cost per allocation | pointer bump + occasional page fault | bin/free-list search, maybe one syscall |
| Fragmentation | none (LIFO) | internal + external |
| Limit | `RLIMIT_STACK` (8 MiB default), guard page | RAM + swap + overcommit, `RLIMIT_AS`, cgroup `memory.max` |

Two common misconceptions: threads do **not** share one stack (each gets an anonymous `mmap` stack), and "the heap" is **not** one contiguous block—under glibc it is the main arena's `[heap]` plus many anonymous mappings.

</details>

## 二、"堆"这个名字：一摞盘子 vs 一堆杂物

名字来自**记账的形状**，不是来自任何数据结构：

- **stack** 像一摞盘子：只能从顶上放、从顶上取（push/pop），顺序由调用关系决定，天然连续。
- **heap** 像一堆杂物：申请和释放的顺序、大小都任意，分配器只能在一片"杂乱"的空闲块里找合适的那块（first-fit、best-fit、bin 分类……），于是碎片成了它的核心问题。

几条容易混的边界：

1. **和优先队列的 heap 无关**。数据结构里的 heap 是"父节点不大于/不小于子节点"的完全二叉树；内存里的 heap 只是"pile"这个日常词。两者在英文里撞名，在中文里都翻成"堆"，纯属巧合。
2. **C++ 标准不用这个词**：标准说 free store（`new`/`delete` 的抽象存储），"heap" 是口语。
3. **`[heap]` 是 procfs 的标签**：`fs/proc/task_mmu.c` 的 `show_map_vma` 把覆盖 program break 的 VMA 标成 `[heap]`，不是一种独立的内存类型。

<details markdown="1">
<summary>English</summary>

The name comes from the **shape of the bookkeeping**, not from any data structure:

- A **stack** is like a stack of plates: push/pop only at the top, order determined by calls, naturally contiguous.
- A **heap** is like a pile of junk: allocation and free order and sizes are arbitrary, so the allocator must find a fitting block inside a "messy" pool (first-fit, best-fit, bin classification…), and fragmentation becomes its central problem.

Three boundaries that are easy to blur:

1. **Unrelated to the priority-queue heap.** The data-structure heap is a complete binary tree with the parent ≤/≥ children; the memory heap is just the everyday word "pile". The collision is a coincidence in English (and both become 堆 in Chinese).
2. **The C++ standard avoids the term**: it says free store (the abstract storage behind `new`/`delete`); "heap" is colloquial.
3. **`[heap]` is a procfs label**: `show_map_vma` in `fs/proc/task_mmu.c` marks the VMA covering the program break as `[heap]`; it is not a distinct memory type.

</details>

## 三、内核层：VMA、brk/mmap、缺页与 buddy

内核不"管理堆"，它管理**映射**和**页**。堆的每一步都落在下面这五层里：

| 步骤 | 发生什么 | 关键代码 |
|---|---|---|
| `brk(2)` / `sbrk(3)` | 扩/缩从 BSS 末尾开始的那块 VMA；`mm->start_brk`/`mm->brk` 记账 | `sys_brk` → `do_brk_flags` → `vm_brk_flags` |
| `mmap(2)` | 新建 VMA；匿名私有映射（`MAP_PRIVATE\|MAP_ANONYMOUS`）是堆的另一半 | `vm_mmap_pgoff` → `do_mmap` → `mmap_region` |
| 首次写入 | 缺页：匿名页读时映射共享零页，写时才真正分配；COW 走 `do_wp_page` | `handle_mm_fault` → `do_anonymous_page` / `do_wp_page` |
| 要物理页 | per-CPU 页表 → buddy 分配器，按 zone 水位触发回收/压缩 | `alloc_pages` → `rmqueue` |
| 巨大页 | 2 MiB THP 由缺页或 `khugepaged` 合成 | `do_huge_pmd_anonymous_page` |

几个容易忽略的点：

- VMA 现在挂在一棵 **maple tree** 上（Linux 6.1 起替代 rbtree），`brk` 只能扩/缩**相邻**的那块，`mmap` 可以放在地址空间任意空洞里。
- **overcommit**：`vm.overcommit_memory=0`（启发式）、`1`（总是答应）、`2`（严格，看 `vm.overcommit_ratio`）；`MAP_NORESERVE` 可以显式跳过记账。所以 `malloc` 成功不代表物理页存在。
- **cgroup v2 的 `memory.max`** 与 `OOM killer`（`oom_badness`）才是容器里真正的天花板；`RLIMIT_AS` 只管虚拟地址总量。
- `RLIMIT_STACK` 管栈，`RLIMIT_DATA`/`RLIMIT_AS` 会间接限制数据段与映射；线程栈是 `mmap` 出来的，不受 `ulimit -s` 的直接约束。

<details markdown="1">
<summary>English</summary>

The kernel does not "manage the heap"; it manages **mappings** and **pages**. Every heap step goes through these five layers:

| Step | What happens | Key code |
|---|---|---|
| `brk(2)` / `sbrk(3)` | grow/shrink the VMA that starts at the end of BSS; `mm->start_brk`/`mm->brk` track it | `sys_brk` → `do_brk_flags` → `vm_brk_flags` |
| `mmap(2)` | create a VMA; anonymous private (`MAP_PRIVATE\|MAP_ANONYMOUS`) is the other half of the heap | `vm_mmap_pgoff` → `do_mmap` → `mmap_region` |
| first write | page fault: anon reads map the shared zero page, writes allocate; COW goes to `do_wp_page` | `handle_mm_fault` → `do_anonymous_page` / `do_wp_page` |
| physical page | per-CPU lists → buddy allocator, reclaim/compaction at zone watermarks | `alloc_pages` → `rmqueue` |
| huge page | 2 MiB THP, from fault or `khugepaged` | `do_huge_pmd_anonymous_page` |

Points that are easy to miss:

- VMAs now live in a **maple tree** (since Linux 6.1, replacing the rbtree). `brk` can only grow/shrink the **adjacent** region; `mmap` can land in any hole.
- **Overcommit**: `vm.overcommit_memory=0` (heuristic), `1` (always), `2` (strict, `vm.overcommit_ratio`); `MAP_NORESERVE` opts out. So a successful `malloc` does not mean physical pages exist.
- **cgroup v2 `memory.max`** and the **OOM killer** (`oom_badness`) are the real ceiling in containers; `RLIMIT_AS` only bounds virtual address space.
- `RLIMIT_STACK` bounds the stack; `RLIMIT_DATA`/`RLIMIT_AS` indirectly bound data and mappings; thread stacks come from `mmap` and are not directly limited by `ulimit -s`.

</details>

## 四、用户层：glibc 的 ptmalloc2

内核给的是页，`malloc` 给的是块。glibc 2.44 的实现要点：

- **chunk**：每块前面 16 字节头。`size` 的低 3 位是标志：`PREV_INUSE=1`、`IS_MMAPPED=2`、`NON_MAIN_ARENA=4`。对齐 16 字节，最小 chunk 32 字节。
- **缓存层级**：每线程 `tcache`（64 个 bin × 7 块）→ `fastbins` → `smallbins` → `largebins` → `unsorted bin`；`free` 先回缓存，不还内核。
- **top chunk**：bin 里都找不到时，从 top chunk 切；不够就 `sysmalloc` 再向内核要。
- **arena**：主 arena 用 `brk`；线程争用时新建 arena（每 arena 64 MiB 虚拟空间），`M_ARENA_MAX` 默认 `8 × 核数`；大块或非主 arena 的请求走 `mmap`。
- **阈值**：`M_MMAP_THRESHOLD` 默认 128 KiB（会动态上调，最高 32 MiB）；`M_TRIM_THRESHOLD`、`M_TOP_PAD` 默认也是 128 KiB。
- **还内存的三种情况**：`mmap` 出来的 chunk 在 `free` 时直接 `munmap`；主 arena 的 top chunk 超过 trim 阈值才 `sbrk` 缩；`malloc_trim(0)` 强制修剪（部分版本对非主 arena 用 `madvise(MADV_DONTNEED)`）。

同类的另一条路线是 jemalloc/tcmalloc/mimalloc：size class + slab/extent + per-thread cache，思路与 ptmalloc 的 arena 类似但更激进地分片与归还。本站两篇旧文可以接着读：[malloc 如何管理内存](/posts/malloc-memory-management-glibc/)、[jemalloc 内存管理全景](/posts/jemalloc-internals-overview/)。

<details markdown="1">
<summary>English</summary>

The kernel hands out pages; `malloc` hands out blocks. Key points of glibc 2.44:

- **chunk**: a 16-byte header per block. The low 3 bits of `size` are flags: `PREV_INUSE=1`, `IS_MMAPPED=2`, `NON_MAIN_ARENA=4`. 16-byte alignment, minimum chunk 32 bytes.
- **cache hierarchy**: per-thread `tcache` (64 bins × 7) → `fastbins` → `smallbins` → `largebins` → `unsorted bin`; `free` returns blocks to caches, not to the kernel.
- **top chunk**: when no bin fits, carve from the top chunk; if that is too small, `sysmalloc` asks the kernel for more.
- **arenas**: the main arena uses `brk`; thread contention creates extra arenas (64 MiB of virtual space each), `M_ARENA_MAX` defaults to `8 × cores`; large requests and non-main arenas use `mmap`.
- **thresholds**: `M_MMAP_THRESHOLD` defaults to 128 KiB (dynamic, up to 32 MiB); `M_TRIM_THRESHOLD` and `M_TOP_PAD` also default to 128 KiB.
- **three ways memory goes back**: an mmap'd chunk is `munmap`ed on `free`; the main arena's top chunk shrinks via `sbrk` only past the trim threshold; `malloc_trim(0)` forces trimming (some versions use `madvise(MADV_DONTNEED)` for non-main arenas).

The alternative family—jemalloc/tcmalloc/mimalloc—uses size classes, slabs/extents and per-thread caches: similar ideas, more aggressive about sharding and returning memory. Two earlier posts go deeper: [how malloc manages memory](/posts/malloc-memory-management-glibc/) and [jemalloc internals](/posts/jemalloc-internals-overview/).

</details>

## 五、chunk：16 字节的头，加一个"尾部边界标签"

glibc 的分配单位不是"一块用户内存"，而是一个 **chunk**（`malloc/malloc.c:1138`）：

```c
struct malloc_chunk {
  INTERNAL_SIZE_T      mchunk_prev_size;  /* 前一个 chunk 的大小（仅当前一个空闲时有效） */
  INTERNAL_SIZE_T      mchunk_size;       /* 本 chunk 的大小（含头） + 3 个标志位 */
  struct malloc_chunk* fd;                /* 双向链表指针（仅空闲时用） */
  struct malloc_chunk* bk;
  struct malloc_chunk* fd_nextsize;       /* 仅 large bin：指向下一个更大尺寸 */
  struct malloc_chunk* bk_nextsize;
};
```

**在用的 chunk 只花 16 字节头**：`prev_size` 此时可以借给前一个 chunk 当数据用，`size` 里低三位是标志：

| 位 | 宏 | 含义 |
| --- | --- | --- |
| 0 | `PREV_INUSE` | 前一个 chunk 正在使用（于是不必回读它的 footer） |
| 1 | `IS_MMAPPED` | 这块是 `mmap` 来的，不属于任何 arena |
| 2 | `NON_MAIN_ARENA` | 来自非主 arena（多线程时） |

`chunksize(p) = p->size & ~0x7`（`malloc.c:1392`），返回给用户的指针是 `chunk + 16`
（`chunk2mem`，`malloc.c:1289`）。

### footer 到底在哪：隔壁的 `prev_size`

glibc 源码注释把这件事写得比任何博客都清楚（`malloc.c:1160`）：

> Sizes of free chunks are stored both in the front of each chunk and at the end.
> This makes consolidating fragmented chunks into bigger chunks very fast.

也就是说：**每个空闲 chunk 的"尾巴"就是下一个 chunk 的 `prev_size` 字段**。于是：

| 方向 | 靠谁 | 复杂度 |
| --- | --- | --- |
| 向后走（找下一个） | 本 chunk 的 `size` | O(1) |
| **向前合并**（找上一个） | 下一个 chunk 的 `prev_size` | **O(1)**，不用从头遍历 |
| 判断能不能合并 | 下一个 chunk 的 `PREV_INUSE` 位 | O(1) |

**没有 footer 会怎样**：想向前合并就得遍历整个 arena 找"谁挨着我"，那是 O(n)；有了边界标签，
`free` 的合并是常数时间。代价是每个空闲块至少 8 字节的额外记账（在用的块不用付，因为
`prev_size` 借给用户了）。

## 六、尺寸分级：请求大小怎么变成 chunk 大小

`request2size`（`malloc.c:1316`）就一句：**请求 + 8 字节（潜在的前一个 size 字段），再按 16 对齐，
最小 32 字节**（`MINSIZE`，`malloc.c:1302`）。本机实测（glibc 2.44）：

| 请求字节 | chunk 大小 | `malloc_usable_size` | `size` 低位 |
| --- | --- | --- | --- |
| 1–22 | 32 | 24 | `0x1`（PREV_INUSE） |
| 29–36 | 48 | 40 | `0x1` |
| 43 | 64 | 56 | `0x1` |
| 66 | 80 | 72 | `0x1` |
| 89 | 112 | 104 | `0x1` |

两个反直觉点：

1. **可用内存不是 `size - 16`，而是 `size - 8`**：下一个 chunk 的 `prev_size` 在对方不空闲时是你的；
2. **请求 23–28 字节也拿 48**：对齐后向上取整，所以"省字节"的意义在于**跨过分级边界**（下面这张表）。

### 分级的四层结构

```text
tcache    每线程 64 档 × 7 块，LIFO，无锁          ← glibc ≥ 2.26，最快
fastbin   10 档（≤ 160 B），单链表 LIFO，不合并     ← 次快，延迟合并
smallbin  64 档，按 16 B 步进（16…1008），双向链表  ← 精确匹配
largebin  ≥ 1024 B，分 32 组（组内再按 64 档细分）  ← 最佳适配
top       剩余的"荒野"（wilderness），不够就 brk/mmap
```

源码常量对得上：`NBINS 128`、`NSMALLBINS 64`、`SMALLBIN_WIDTH = MALLOC_ALIGNMENT = 16`
→ `MIN_LARGE_SIZE = 64 × 16 = 1024`（`malloc.c:1561-1566`）；`MAX_FAST_SIZE = 160`、
默认 `global_max_fast = 128`（`DEFAULT_MXFAST`，`malloc.c:837`）；tcache `TCACHE_MAX_BINS 64`、
`TCACHE_FILL_COUNT 7`（`malloc.c:294/313`）。

## 七、策略：五种"找块"的方式，各管一段

`malloc` 的快路径是**按顺序试**，每一层解决不同场景（`_int_malloc`，`malloc.c:4035` 起）：

| 顺序 | 来源 | 策略 | 适用 |
| --- | --- | --- | --- |
| 1 | **tcache** | LIFO，命中即返回 | 同一尺寸反复申请/释放（最常见） |
| 2 | **fastbin** | LIFO，不改 `prev_size`、不合并 | 小而短命的对象 |
| 3 | **smallbin** | 精确尺寸、双向链表 FIFO | 中小对象 |
| 4 | **unsorted bin** | 先把"刚 free 的大块"复用一次 | 避免频繁切分 |
| 5 | **largebin** | **最佳适配**（按尺寸分组，`fd_nextsize` 链） | 大块、尺寸不一 |
| 6 | **top** | 从荒野切一刀 | 上面都没命中 |
| 7 | `sysmalloc` | `brk` 扩堆，或 `mmap`（≥ 128 KiB） | 堆不够用 |

本机实测两条：

```text
# LIFO 是真的 LIFO：free 10 个 32B 槽，再 malloc 10 个，地址完全逆序返回
free 顺序  : a0 a1 a2 a3 a4 a5 a6 a7 a8 a9
malloc 顺序: a9 a8 a7 a6 a5 a4 a3 a2 a1 a0        # b[0] == a[9] ✅

# 200 KiB 直接走 mmap，不进任何 bin
200 KiB 分配后 chunk size 的 IS_MMAPPED 位 = 1
```

`IS_MMAPPED=1` 的意义：**这块内存 `free` 时立刻 `munmap` 还给内核**，所以"大块分配再释放，
RSS 会掉；小块释放不会掉"。

## 八、合并：什么时候会发生，什么时候被推迟

合并不在 `free` 里无条件发生，它有**两级延迟**：

1. **tcache 先截胡**：`free` 头 7 次（同尺寸）只进 tcache，链表操作、**不合并**；
2. **fastbin 再延迟**：更小或 tcache 满了之后进 fastbin，同样**不合并**（因为 fastbin 块可能被
   应用继续用，改 `prev_size` 会破坏数据）。

真正合并发生在：**tcache 满/被 flush**、**fastbin 达到阈值**、或者一次大尺寸 `malloc` 走慢路径时
的 `malloc_consolidate()`——它把 fastbin 里的块"落地"，顺带与邻居合并。

实测（同一程序、同一台机器，只改一个 tunable）：

```text
# 默认（tcache 开）：free 3 个相邻 4 KiB，它们留在 tcache 里，bins 统计只多 2 项
$ ./info2
三个相邻 4 KiB：free 全部   fordblks=132160  <total type="rest" count="3" .../>

# 关掉 tcache：同样三个块，立刻通过边界标签合并成一块
$ GLIBC_TUNABLES=glibc.malloc.tcache_count=0 ./info2
三个相邻 4 KiB：free 全部   fordblks=134576  <total type="rest" count="2" .../>
```

`count` 从 3 变 2，差额就是"三块被合成为一块"。**这也解释了为什么"不断 malloc/free 小块"的进程
RSS 常常不降**：块停在 tcache/fastbin 里，既没还给内核，也没合并成大块。

## 九、后端工程师要背的几条

| 场景 | malloc 的行为 | 你该做什么 |
| --- | --- | --- |
| 同一尺寸高频分配（请求结构、日志行） | 全部命中 tcache，几纳秒级 | 保持；别混用相近尺寸（跨档会打断复用） |
| 尺寸在 22/40/56… 边界上下抖动 | 落到不同档，缓存失效 | 让对象大小**固定**，或预留到上一档 |
| 小块频繁 free | 停在 tcache/fastbin，**RSS 不降** | 用对象池，别指望 free 还内存 |
| 一次要几百 KB 以上 | 走 `mmap`，free 即 `munmap` | 大缓冲复用（池化），避免反复 mmap/munmap |
| 多线程各自分配 | 每线程 tcache + 多个 arena | 注意 `M_ARENA_MAX`；线程多时内存会"倍增" |
| 需要看账本 | `mallinfo2()` 的 `uordblks`/`fordblks`、`malloc_info()` | 把它接进监控，别只看 RSS |

## 十、红黑树在内存管理里的位置（以及为什么 malloc 不用它）

先纠正一个常见想象：**glibc malloc 的 free list 里没有红黑树**——它的 bins 就是链表/数组
（本机 `malloc.c` 里 `rb_node`/rbtree 出现 **0** 次）。红黑树真正出现在"需要**按区间或按尺寸做有序查询**"
的地方，而且主要在**内核**与**部分分配器**里：

| 位置 | 用什么 | 查询模式 | 为什么是它 |
| --- | --- | --- | --- |
| Linux `vmalloc` 的空闲区 | **红黑树**，`free_vmap_area_root`（`mm/vmalloc.c:878`、`rb_link_node` 1242） | "找一段 ≥ size 且地址连续的空洞" | 按地址有序 + 按长度取最小满足，O(log n) |
| KSM 去重 | **红黑树**，`one_stable_tree` / `one_unstable_tree`（`mm/ksm.c:228-231`） | 按页内容校验和查找重复页 | 大量页、频繁查找/插入删除 |
| `anon_vma` 反向映射 | **增强红黑树（interval tree）**，`INTERVAL_TREE_DEFINE(..., shared.rb, ...)`（`mm/interval_tree.c:23/71`） | "哪些 VMA 覆盖这段地址区间" | 区间重叠查询，`rb_subtree_last` 做增强 |
| 内核 VMA 表（**历史**） | 6.1 起改为 **maple tree**（`mm_mt`，`mm_types.h:961`；`mm/mmap.c` 里 `rb_` 出现 0 次） | 按地址查/插入 VMA，范围查询 | B 树风格更缓存友好、支持 range，取代了红黑树 |
| jemalloc 的空闲 extent | **配对堆（pairing heap）**，`ph_gen(..., extent_avail_, ...)`（`src/extent.c:118`） | 取"最合适的尺寸"（缺页时选最小满足） | 插入 O(1)、取最小摊还 O(log n)，比红黑树轻 |
| glibc malloc | **链表 + 档位数组**（smallbin/largebin/fastbin/tcache） | 精确档位命中为主 | 尺寸已分档，不需要有序树 |

### 为什么"分档 + 链表"能替代红黑树

分配器把尺寸离散化成 128 档之后，**"找一块够大的"就退化成"查这一档的链表"**：smallbin 精确命中、
largebin 组内有序、fastbin/tcache LIFO。所以 glibc 不需要树——**树解决的是"连续区间"问题，
而档位把连续问题变成了离散问题**。

反过来，下面三类问题档位解决不了，才会用红黑树：

1. **按地址找连续空洞**（`vmalloc` 要虚拟地址连续，空洞是区间不是尺寸档）；
2. **区间重叠查询**（"这段地址被哪些 VMA 映射"——区间树必需增强字段 `rb_subtree_last`）；
3. **按内容/校验和查重**（KSM：键不是尺寸也不是地址，而是页内容的哈希）。

### 红黑树在这里的代价与取舍

| 维度 | 红黑树 | 链表/档位 | maple tree |
| --- | --- | --- | --- |
| 最坏查询 | O(log n) | 档位内 O(1) 或 O(n) | O(log n)，常数更小（缓存友好） |
| 插入/删除 | O(log n)，需旋转 | O(1) | 分摊 O(log n) |
| 节点开销 | 树节点内嵌在对象里（无额外分配） | 两个指针 | B 树节点，批量存放 |
| 范围查询 | 需增强（interval tree） | 不支持 | 原生支持 |

**一句话**：内存管理里"用不用红黑树"取决于查询是**离散尺寸**还是**连续区间**。glibc 把它离散化了，
所以用链表；内核的 vmalloc/KSM/反向映射处理的是区间与内容，所以用（增强）红黑树；而 VMA 表在
6.1 换成了 maple tree——说明**即使需要有序结构，红黑树也不是唯一答案**，缓存行为常常更关键。

## 十一、实测：1 KiB 走 brk，1 MiB 走 mmap

下面这段程序不做任何 stdio 分配，只用 `write(2)` 输出，以免观测工具自己扰动堆：

```c
#define _GNU_SOURCE
#include <fcntl.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void out(const char *s) { (void)write(1, s, strlen(s)); }

static void show_heap(void)
{
    int fd = open("/proc/self/maps", O_RDONLY);
    static char buf[1 << 16];
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return;
    buf[n] = 0;
    for (char *line = buf; line && *line; ) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        if (strstr(line, "[heap]")) { out("  "); out(line); out("\n"); break; }
        line = nl ? nl + 1 : NULL;
    }
}

int main(void)
{
    char msg[192];
    snprintf(msg, sizeof msg, "page=%ld brk0=%p\n", sysconf(_SC_PAGESIZE), sbrk(0));
    out(msg);
    out("heap before any malloc:\n"); show_heap();

    void *small = malloc(1024);
    snprintf(msg, sizeof msg, "malloc(1KiB)=%p brk=%p\n", small, sbrk(0));
    out(msg);
    out("heap after 1KiB malloc:\n"); show_heap();

    void *large = malloc(1024 * 1024);
    snprintf(msg, sizeof msg, "malloc(1MiB)=%p brk=%p\n", large, sbrk(0));
    out(msg);
    out("heap after 1MiB malloc:\n"); show_heap();

    struct mallinfo2 mi = mallinfo2();
    snprintf(msg, sizeof msg, "arena=%zu hblkhd=%zu uordblks=%zu\n", mi.arena, mi.hblkhd, mi.uordblks);
    out(msg);

    free(large);
    free(small);
    snprintf(msg, sizeof msg, "brk after free(both)=%p\n", sbrk(0));
    out(msg);
    return 0;
}
```

本机输出（glibc 2.44，Linux 6.18.49）：

```text
page=4096 brk0=0x559ad4735000
heap before any malloc:
malloc(1KiB)=0x559ad4735010 brk=0x559ad4756000
heap after 1KiB malloc:
  559ad4735000-559ad4756000 rw-p 00000000 00:00 0                          [heap]
malloc(1MiB)=0x7fd1ae4c8010 brk=0x559ad4756000
heap after 1MiB malloc:
  559ad4735000-559ad4756000 rw-p 00000000 00:00 0                          [heap]
arena=135168 hblkhd=1052672 uordblks=1040
brk after free(both)=0x559ad4756000
```

`strace` 把两次系统调用钉死：

```text
brk(0x55bf4e03e000)                     = 0x55bf4e03e000
mmap(NULL, 1052672, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0) = 0x7f8b9c4ff000
munmap(0x7f8b9c4ff000, 1052672)         = 0
```

四个数字要会读：

1. `0x21000 = 135168`：第一次 `malloc` 时 `brk` 一次扩了 33 页。这是 glibc 的 `M_TOP_PAD`（128 KiB）+ 一页对齐的结果，**预支**给后面几次分配用。
2. `1052672 = 0x101000`：1 MiB 加上一页 chunk 头/对齐，直接走 `mmap`，所以地址是 `0x7fd1...` 而不是 `0x559a...`。
3. `uordblks=1040`：1024 可用字节 + 16 字节 chunk 头；它只统计 arena 里的块，1 MiB 的那块在 `hblkhd`。
4. `free` 之后 `brk` 一个字节都没退：小块进了 bin/tcache，`munmap` 只发生在刚才那块 1 MiB 上。

<details markdown="1">
<summary>English</summary>

The program below avoids any stdio allocation and prints with `write(2)`, so the observer does not perturb the heap:

```c
#define _GNU_SOURCE
#include <fcntl.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void out(const char *s) { (void)write(1, s, strlen(s)); }

static void show_heap(void)
{
    int fd = open("/proc/self/maps", O_RDONLY);
    static char buf[1 << 16];
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return;
    buf[n] = 0;
    for (char *line = buf; line && *line; ) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        if (strstr(line, "[heap]")) { out("  "); out(line); out("\n"); break; }
        line = nl ? nl + 1 : NULL;
    }
}

int main(void)
{
    char msg[192];
    snprintf(msg, sizeof msg, "page=%ld brk0=%p\n", sysconf(_SC_PAGESIZE), sbrk(0));
    out(msg);
    out("heap before any malloc:\n"); show_heap();

    void *small = malloc(1024);
    snprintf(msg, sizeof msg, "malloc(1KiB)=%p brk=%p\n", small, sbrk(0));
    out(msg);
    out("heap after 1KiB malloc:\n"); show_heap();

    void *large = malloc(1024 * 1024);
    snprintf(msg, sizeof msg, "malloc(1MiB)=%p brk=%p\n", large, sbrk(0));
    out(msg);
    out("heap after 1MiB malloc:\n"); show_heap();

    struct mallinfo2 mi = mallinfo2();
    snprintf(msg, sizeof msg, "arena=%zu hblkhd=%zu uordblks=%zu\n", mi.arena, mi.hblkhd, mi.uordblks);
    out(msg);

    free(large);
    free(small);
    snprintf(msg, sizeof msg, "brk after free(both)=%p\n", sbrk(0));
    out(msg);
    return 0;
}
```

Output on this machine (glibc 2.44, Linux 6.18.49):

```text
page=4096 brk0=0x559ad4735000
heap before any malloc:
malloc(1KiB)=0x559ad4735010 brk=0x559ad4756000
heap after 1KiB malloc:
  559ad4735000-559ad4756000 rw-p 00000000 00:00 0                          [heap]
malloc(1MiB)=0x7fd1ae4c8010 brk=0x559ad4756000
heap after 1MiB malloc:
  559ad4735000-559ad4756000 rw-p 00000000 00:00 0                          [heap]
arena=135168 hblkhd=1052672 uordblks=1040
brk after free(both)=0x559ad4756000
```

`strace` pins down the two syscalls:

```text
brk(0x55bf4e03e000)                     = 0x55bf4e03e000
mmap(NULL, 1052672, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0) = 0x7f8b9c4ff000
munmap(0x7f8b9c4ff000, 1052672)         = 0
```

Four numbers worth reading carefully:

1. `0x21000 = 135168`: the first `malloc` grew `brk` by 33 pages at once—glibc's `M_TOP_PAD` (128 KiB) plus page alignment, prepaid for later allocations.
2. `1052672 = 0x101000`: 1 MiB plus one page for the chunk header/alignment, served directly by `mmap`, which is why the address is `0x7fd1...` rather than `0x559a...`.
3. `uordblks=1040`: 1024 usable bytes + a 16-byte chunk header; it only counts arena blocks, so the 1 MiB block shows up in `hblkhd`.
4. After `free`, `brk` did not retreat a single byte: small blocks went back to bins/tcache, `munmap` happened only for the 1 MiB block.

</details>

## 十二、怎么观测，怎么踩坑

| 想看什么 | 命令 |
|---|---|
| VMA 与 `[heap]` 范围 | `cat /proc/<pid>/maps`、`pmap -x <pid>` |
| RSS / THP / PSS | `cat /proc/<pid>/smaps_rollup` |
| 分配器向内核要了什么 | `strace -f -e brk,mmap,munmap ./prog` |
| 分配器内部账本 | `mallinfo2(3)`、`malloc_stats(3)`、`malloc_info(3)` |
| 强制归还 | `malloc_trim(0)`、`mallopt(M_TRIM_THRESHOLD, ...)` |
| 每次分配的回溯 | `heaptrack ./prog`、`valgrind --tool=massif` |
| 调阈值做实验 | `GLIBC_TUNABLES=glibc.malloc.mmap_threshold=65536 ./prog` |

六个真实会咬人的坑：

1. **`free` 不等于 RSS 下降**：块回了 bin，页还在。要还，得靠 `munmap`、trim 或 `madvise`。
2. **`[heap]` 只是 `brk` 那一块**：多线程程序的内存大量在匿名映射里，只看 `[heap]` 会低估。
3. **mmap 阈值是动态的**：释放一块大内存会下调阈值，之后同样大小的 `malloc` 可能改走 `brk`，RSS 曲线因此不可复现。
4. **THP 按 2 MiB 记账**：`smaps_rollup` 的 `AnonHugePages` 能解释"只多用了 100 KiB，RSS 却涨了 2 MiB"。
5. **`fork` 是 COW**：子进程 VSZ 很大、RSS 很小，直到写入才复制。
6. **overcommit 让 `malloc` 成功**，真正分配时才 OOM；容器里先撞到的是 `memory.max`，不是主机的 `free`。

<details markdown="1">
<summary>English</summary>

| What you want | Command |
|---|---|
| VMAs and `[heap]` range | `cat /proc/<pid>/maps`, `pmap -x <pid>` |
| RSS / THP / PSS | `cat /proc/<pid>/smaps_rollup` |
| What the allocator asked the kernel | `strace -f -e brk,mmap,munmap ./prog` |
| Allocator-internal accounting | `mallinfo2(3)`, `malloc_stats(3)`, `malloc_info(3)` |
| Force memory back | `malloc_trim(0)`, `mallopt(M_TRIM_THRESHOLD, ...)` |
| Backtrace per allocation | `heaptrack ./prog`, `valgrind --tool=massif` |
| Tune thresholds for experiments | `GLIBC_TUNABLES=glibc.malloc.mmap_threshold=65536 ./prog` |

Six traps that actually bite:

1. **`free` does not mean RSS drops**: blocks return to bins while pages stay. Returning them needs `munmap`, trim, or `madvise`.
2. **`[heap]` is only the `brk` part**: a threaded program keeps most of its heap in anonymous mappings; looking only at `[heap]` under-reports.
3. **The mmap threshold is dynamic**: freeing a large block lowers it, so a later `malloc` of the same size may switch to `brk`—RSS curves stop being reproducible.
4. **THP is accounted in 2 MiB units**: `AnonHugePages` in `smaps_rollup` explains "100 KiB more data, 2 MiB more RSS".
5. **`fork` is COW**: the child has a large VSZ and a tiny RSS until it writes.
6. **Overcommit lets `malloc` succeed** and OOMs on first touch; inside a container you hit `memory.max`, not the host's `free`.

</details>

## 十三、结论速记

- 栈和堆是**运行时约定**；内核只有 VMA、页表和物理页。`[heap]` 是 procfs 给 `brk` 区贴的标签。
- "堆"这个名字是"一堆杂物"的比喻；和优先队列的 heap 无关，C++ 标准叫 free store。
- 内核侧：`brk` 扩 `[heap]`，`mmap` 建匿名映射，缺页时 `do_anonymous_page` 给页，物理页来自 buddy；overcommit 让"分配成功"与"有内存"解耦。
- 用户侧：glibc 用 chunk + tcache/bins + top chunk；默认 128 KiB 以上走 `mmap`，以下走 `brk`。
- 观测要看三处：`maps` 的形状、`mallinfo2` 的账本、`strace` 的系统调用；只盯 RSS 会被缓存、THP 和 COW 误导。

<details markdown="1">
<summary>English</summary>

- Stack and heap are **runtime conventions**; the kernel only has VMAs, page tables, and physical pages. `[heap]` is a procfs label for the `brk` region.
- The name "heap" is the "pile of junk" metaphor; unrelated to the priority-queue heap, and the C++ standard calls it the free store.
- Kernel side: `brk` grows `[heap]`, `mmap` creates anonymous mappings, faults allocate through `do_anonymous_page`, physical pages come from the buddy allocator; overcommit decouples "allocation succeeded" from "memory exists".
- User side: glibc uses chunks + tcache/bins + a top chunk; by default, requests ≥ 128 KiB go to `mmap`, smaller ones to `brk`.
- Observe three places: the shape in `maps`, the books in `mallinfo2`, the syscalls in `strace`; watching only RSS gets fooled by caches, THP, and COW.

</details>

## 参考

- [分配器阅读笔记：glibc 的 chunk 与 musl 的 group](/learning/malloc/) —— 本文 §五–§十 的对照版读法

- `man 2 brk`, `man 2 mmap`, `man 3 malloc`, `man 5 proc`
- [glibc manual: Memory Allocation](https://www.gnu.org/software/libc/manual/html_node/Memory-Allocation.html)（`M_MMAP_THRESHOLD`、`M_TRIM_THRESHOLD`、`mallopt`）
- 内核文档：`Documentation/filesystems/proc.rst`（`maps`/`smaps` 字段）、`Documentation/admin-guide/mm/transhuge.rst`（THP）、`Documentation/admin-guide/mm/concepts.rst`（VMA、缺页、回收）
- 本站延伸：[malloc 如何管理内存](/posts/malloc-memory-management-glibc/)、[jemalloc 内存管理全景](/posts/jemalloc-internals-overview/)、[MMU 与页表](/posts/mmu-page-table-linux/)、[jemalloc 专栏](/learning/jemalloc/)