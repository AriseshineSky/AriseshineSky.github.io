# 01 · 两种元数据哲学：glibc 的 chunk 与 musl 的 group

> 对照：glibc **2.44**（`malloc/malloc.c` 6 106 行）、musl **mallocng**（`src/malloc/mallocng/`：`malloc.c` 387 +
> `meta.h` 289 + `glue.h` 97 ≈ **773 行**）。行号以这两个版本为准。

一个分配器只要回答四个问题：**元数据放哪、空闲怎么组织、尺寸怎么分档、什么时候合并**。
glibc 与 musl 在这四题上给出了几乎相反的回答——这正是"对照读"的价值。

## 1. musl 的一天：没有 chunk 头

### 结构：group + meta

```c
/* src/malloc/mallocng/meta.h:17 */
struct group {
    struct meta *meta;                  /* 指回自己的元数据 */
    unsigned char active_idx:5;         /* 当前活动槽位（≤31） */
    char pad[UNIT - sizeof(struct meta *) - 1];   /* UNIT = 16 */
};

/* meta.h:24 */
struct meta {
    struct meta *prev, *next;           /* 挂在 active[] 队列上 */
    struct group *mem;                  /* 这块 group 的起始地址 */
    volatile int avail_mask, freed_mask; /* 32 个槽位的位图：可用 / 已释放待回收 */
    uintptr_t last_idx:5;               /* 本组有多少槽（≤32） */
    uintptr_t freeable:1, sizeclass:6, maplen:...;
    ...
};
```

要点：**用户指针前面没有 16 字节的头**。musl 只在返回给用户的指针**前 4 字节**存一个槽位 index
（`p[-4]`，`malloc.c:271` 处能看到 `p[UNIT+i*size-4] = 0` 的初始化），`free` 时用
`get_meta(p)`（`malloc.c:384`）读出 index，再反推出 group 与 meta：

```text
             ┌── group 头 16B ──┐
group:  [ meta* | active_idx | pad ] [ slot0 ][ slot1 ][ slot2 ] … [ slotN ]
                                        ↑        ↑
                                  用户指针p    p = slot 起点 + 4B（前 4B 存 index）
meta:   独立存放在 meta_area 里（不在 group 内部），avail_mask/freed_mask 位图记状态
```

### 尺寸分档：几何级数

```c
/* malloc.c:12，单位是 UNIT=16 字节 */
const uint16_t size_classes[] = { 1, 2, 3, 4, 5, 6, 7, 8,
                                  9, 10, 12, 15,
                                  18, 20, 25, 31,
                                  36, 42, 50, 63,
                                  72, 84, 102, 127,
                                  146, 170, 204, 255, ... };
```

这是 **≈1.25 倍的几何级数**：小对象几乎逐个尺寸，大一点开始跳跃。对比 glibc 用 **16 字节线性步进**
到 1008（64 个 smallbin），再按对数分组进 largebin——**两级完全不同的分档哲学**。

### 大块与阈值

```c
/* meta.h:12 */
#define MMAP_THRESHOLD 131052      /* 注意：不是 131072，留了 20 字节给头部 */
```

超过阈值直接 `mmap`（`malloc.c:308`），`free` 时 `munmap`——和 glibc 的 128 KiB 阈值思路一致，
但**数值不同**，这类细节只有读源码才知道。

### 一天怎么读

1. `malloc(n)`：找 size class → 在 `ctx.active[]`（48 个队列）里找有空位的 group →
   `avail_mask` 取一位 → 计算指针；
2. `free(p)`：读 `p[-4]` 的 index → `get_meta` → 置 `freed_mask`；组全空则归还/合并；
3. 看 `meta_area` 怎么批量分配 meta（元数据自己也需要内存，避免递归）。

## 2. glibc 的三天：16 字节头 + 边界标签 + 四级 bin

glibc 的选择是"**每个 chunk 自带头，空闲块自带尾**"：

```c
/* malloc/malloc.c:1138 */
struct malloc_chunk {
  INTERNAL_SIZE_T mchunk_prev_size;   /* 前一个 chunk 空闲时才有意义 = 它的 footer */
  INTERNAL_SIZE_T mchunk_size;        /* 本块大小 + 3 个标志位 */
  struct malloc_chunk *fd, *bk;       /* 空闲时：双向链表 */
  struct malloc_chunk *fd_nextsize, *bk_nextsize;  /* largebin 的尺寸链 */
};
```

- **头 16 B**：`prev_size` 在用时可借给前一个块当数据，所以 `malloc_usable_size` = `size - 8`；
- **footer 就是下一个块的 `prev_size`**：源码注释原文"*sizes of free chunks are stored both in the
  front of each chunk and at the end. This makes consolidating ... very fast.*"——**向前合并 O(1)**；
- **四级 bin**：tcache（每线程 64 档 × 7）→ fastbin（≤160 B，LIFO，不合并）→ smallbin（16 B 步进，精确）
  → largebin（≥1024，最佳适配）→ unsorted → top；
- **合并有两级延迟**：tcache/fastbin 先接住，`malloc_consolidate` 才真正合并；
- **sysmalloc**：不够就 `brk` 扩堆或 `mmap`（默认 128 KiB）。

三天路线（每天一条主路径）：

| 天 | 读什么 | 验证 |
| --- | --- | --- |
| 1 | `malloc` → `_int_malloc` 的 bin 阶梯 | 上一篇的 `chunkdemo`：请求大小 → chunk 大小表 |
| 2 | `free` → `_int_free` → `malloc_consolidate` | `GLIBC_TUNABLES=glibc.malloc.tcache_count=0` 复现"合并"差异 |
| 3 | `sysmalloc` / top chunk / `mallinfo2` | 200 KiB → `IS_MMAPPED=1`；`malloc_info` 看 bins |

## 3. 四题对照

| 问题 | glibc ptmalloc2 | musl mallocng |
| --- | --- | --- |
| **元数据放哪** | 每块前面 16 B（+ 邻居的 prev_size 作 footer） | 不在块内：指针前 4 B 放 index，元数据在 group 外的 meta_area |
| **空闲怎么组织** | 128 bins + fastbin + 每线程 tcache | 每 size class 的 active 队列（48 个）+ group 内位图 |
| **尺寸怎么分档** | 16 B 线性到 1008，之后对数分组 | ≈1.25 倍几何级数（单位 16 B） |
| **什么时候合并** | tcache/fastbin 延迟，`malloc_consolidate` 触发 | 组全空即回收（没有跨组碎片问题） |
| **代码量** | 6 106 行 | 773 行 |
| **阈值** | 128 KiB（动态可调） | 131052 B（编译期常量） |
| **线程扩展** | tcache + 多 arena，扩展好、内存易"倍增" | 无 per-thread 缓存，靠 group 锁，高并发争用明显 |
| **可观测性** | `mallinfo2`/`malloc_info`/`malloc_stats`/`mtrace` | 基本只有 `malloc_usable_size` |
| **替换成本** | 默认 | 换 libc 或编译 musl 版二进制（不能 `LD_PRELOAD`） |

## 4. "历史包袱"其实是三个需求的化石

回看 glibc 那些"多余"的设计，每一个都能对上一个真实约束：

| 设计 | 解决什么 | 代价 |
| --- | --- | --- |
| **tcache**（2.26 加） | 每线程免锁分配，压住多线程下的 arena 锁竞争 | 每档 7 块的"滞留内存"，RSS 不降 |
| **fastbin 不合并** | 避免 `free` 时改邻居 `prev_size`（应用可能还在用） | 碎片延迟到 `malloc_consolidate` |
| **边界标签（footer）** | 向前合并 O(1)，而不是遍历 arena | 每个空闲块至少 8 B |
| **多 arena** | 多线程并行分配 | 线程数多时内存"倍增"；`M_ARENA_MAX` 要调 |
| **`mallinfo2`/`malloc_info`** | 线上可观测（ABI 兼容几十年） | 接口本身成了维护负担 |

musl 之所以能 773 行，是因为它**主动放弃了其中两项**：不做 per-thread 缓存（接受锁竞争）、
不做跨组合并（group 内自洽）。这不是"更先进"，而是**换了一个优化目标**：小、可审计、无碎片跨组。

## 5. 一个零成本的对照实验（不用装 musl）

在 glibc 上"模拟" musl 的取舍——把 per-thread 缓存关掉，看代价：

```bash
# 用上一篇的 info2（分配 3 个相邻 4 KiB 再释放）
GLIBC_TUNABLES=glibc.malloc.tcache_count=0 ./info2
```

你会看到：**关掉 tcache 后，free 立刻与邻居合并**（`rest count` 变小），
但多线程基准会变慢——这正是 musl "没有 tcache" 的两面：内存更紧凑、并发更依赖锁。

想真跑 musl，最省事的方式不是换系统 libc，而是：

```bash
# Alpine 容器里编译一个最小测试（musl 自带 mallocng）
docker run --rm -v "$PWD":/w -w /w alpine:3.20 sh -c 'apk add gcc musl-dev && gcc -O2 demo.c -o demo && ./demo'
```

## 6. 自测

1. musl 不用 chunk 头，`free(p)` 怎么知道该还回哪个 group、哪个槽位？这个设计的两个限制是什么？
2. glibc 的 `malloc_usable_size` 为什么是 `size - 8` 而不是 `size - 16`？
3. 为什么 musl 的分档是几何级数，而 glibc 的 smallbin 是 16 字节线性？各自省的是什么？
4. 把 glibc 的 tcache 关掉，哪些指标会变好、哪些会变差？
5. 如果让你给一个"高并发 + 中小对象为主"的服务选分配器，你会怎么用上面这张对照表做决定？
