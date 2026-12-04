# glibc malloc 探针

博文 [malloc 如何管理内存：glibc 2.44 的一条完整路径](../../_posts/2026-12-04-malloc-memory-management-glibc.md)
里所有数字都由这六个小探针产生。都是单文件 C，直接用系统 gcc 编译，不需要下载 glibc 源码。

对照源码（行号依据）：

```bash
curl -sSL -o malloc.c \
  "https://sourceware.org/git/?p=glibc.git;a=blob_plain;f=malloc/malloc.c;hb=glibc-2.44"
```

## 1. 尺寸量化：`g01_sizes.c`

```bash
gcc -O2 -o sizes g01_sizes.c && ./sizes
```

```
glibc 2.44
malloc(    0) usable    24  -> chunk    32
malloc(    1) usable    24  -> chunk    32
malloc(   25) usable    40  -> chunk    48
malloc(   41) usable    56  -> chunk    64
malloc(   64) usable    72  -> chunk    80
malloc(  100) usable   104  -> chunk   112
malloc( 1000) usable  1000  -> chunk  1008
malloc( 2000) usable  2008  -> chunk  2016
malloc( 5000) usable  5000  -> chunk  5008
malloc(20000) usable 20008  -> chunk 20016
```

`usable = chunk - 8`，chunk 以 16 字节为粒度：**加 8 字节头再向上对齐到 16**。

## 2. tcache 深度与 LIFO：`g02_tcache_depth.c`

分配 n 个同尺寸块，按 0..n-1 顺序 `free`，再连续 `malloc` n 次，打印每次拿回的是原来的第几块
（`-1` 表示地址不是原来任何一块）。

```bash
gcc -O2 -o tcache g02_tcache_depth.c

./tcache 1000 20
# size= 1000 n=20  free: 0 1 2 .. 19   reuse: 15 14 13 12 11 10 9 8 7 6 5 4 3 2 1 0 -1 -1 -1 -1

GLIBC_TUNABLES=glibc.malloc.tcache_count=7 ./tcache 1000 20
# size= 1000 n=20  free: 0 1 2 .. 19   reuse: 6 5 4 3 2 1 0 -1 -1 ...

./tcache 2000 20
# size= 2000 n=20  reuse: -1 -1 ... （默认 tcache 只覆盖 chunk <= 1040）

GLIBC_TUNABLES=glibc.malloc.tcache_max=1000000 ./tcache 2000 20
# size= 2000 n=20  reuse: 15 14 13 12 11 10 9 8 7 6 5 4 3 2 1 0 -1 -1 -1 -1
```

结论：**glibc 2.44 的 tcache 每档 16 项（不是老文章里的 7），LIFO**；
`glibc.malloc.tcache_max` 打开 12 个大档之后，2 KB、30 KB 的块也能进 tcache。

## 3. mmap 阈值与它的动态上调：`g03_mmap_threshold.c`

```bash
gcc -O2 -o mmapthr g03_mmap_threshold.c && ./mmapthr
```

```
malloc(100K)      hblkhd=      0   <- 从堆（brk）切
malloc(200K) #1   hblkhd= 208896   <- 超 128 KiB 阈值，走 mmap
free(200K)        hblkhd=      0
malloc(200K) #2   hblkhd=      0   <- 阈值已被抬到 200K，改走堆
malloc(40M)       hblkhd=41947136  <- 超 32 MiB 上限，永远 mmap
```

`mallinfo2().hblkhd` 是所有 mmap 块的总字节，用它就能分清"这块内存在 mmap 侧还是 brk 侧"。

## 4. arena 数量：`g04_arenas.c`

```bash
gcc -O2 -o arenas g04_arenas.c -lpthread
./arenas | grep -c '^Arena'            # 16 个线程，15 个 arena
MALLOC_ARENA_MAX=2 ./arenas | grep -c '^Arena'   # 2
```

arena 上限是 8 × CPU（64 位），可用 `MALLOC_ARENA_MAX` 压住。

## 5. free 与 malloc_trim：`g05_free_vs_trim.c`

```bash
gcc -O2 -o rss g05_free_vs_trim.c
./rss plain   # 100000 × 4 KiB（走 brk 侧）
# plain  allocated  RSS=404040 kB arena=411299840
# plain  freed      RSS=404368 kB arena=411299840
# plain  trim(0)    RSS=  2812 kB arena=411209728

./rss guard   # 末尾多留一个存活块，结论相同
```

```bash
strace -e trace=brk,madvise ./rss plain 2>&1 | tail -3
# madvise(0x..., 411193344, MADV_DONTNEED) = 0
```

`free` 不还内存；`malloc_trim(0)` 归还的方式是 `madvise(MADV_DONTNEED)`，不是 `munmap`，
也不是 `brk` 收缩。

## 6. chunk 头：`g06_chunk_header.c`

```bash
gcc -O0 -o hdr g06_chunk_header.c && ./hdr
```

```
p=0x5629516f0010 usable=104 prev_size=0 size=0x71 (chunk=112, P=1)
after free, first 16 bytes of user data: 0x5629516f0 0x8f59645789fca748
```

`p - 8` 是 size 字段（`0x71`：大小 112、`PREV_INUSE=1`）；`free` 之后用户数据区前 16 字节
被 tcache 的 `next`（Safe-Linking 异或过）和 `key` 覆盖。

## 环境

Linux 6.18.49-1-MANJARO / glibc 2.44 / gcc 16.2.1 / 16 核。

tcache 深度、arena 数量、fastbin 的有无这三件事近五年都变过：换 glibc 版本重跑一遍，
不要直接套用文中的数字。