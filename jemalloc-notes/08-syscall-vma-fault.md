# 第 8 章 · 系统调用层：mmap、brk、缺页与 COW

> 对照环境：**Linux 6.18.49**（Manjaro，x86_64，16 核，`THP=always`，4 KiB 基页）。
> 内核源码只给函数名与文件，不绑行号——内核行号漂移比 jemalloc 快得多；本章所有数字都是本机实测。
> 系列导航：[jemalloc 内存笔记](./README.md)。上一章：[第 7 章 · 调优与排错](./07-tuning-debug.md)。

## 本章要回答的问题

1. `malloc` 之下到底有几个"向内核要内存"的入口？`brk` 和 `mmap` 该怎么选？
2. 为什么 `mmap` 512 MiB 立刻返回成功，`VmRSS` 却一动不动？
3. 一次 touch 触发了多少次缺页？为什么打开 THP 后从 16384 次变成 34 次？
4. `fork` 之后父子进程的 PSS 为什么各占一半？写一页之后为什么又各占全额？
5. `MADV_FREE` 和 `MADV_DONTNEED` 差在哪？为什么只有后者立刻掉 RSS？
6. 顺序读一个文件，`read()` 和 `mmap` 谁更快？`fault-around` 是什么？
7. `munmap` / `mprotect` 的代价除了改页表，还有什么看不见的？

## 读完你会知道

- 进程地址空间是**一组 VMA**，不是"一个堆"；`/proc/PID/maps` 每一行就是一个 VMA；
- `brk` 只有一条连续区间，只能整体伸缩，glibc 只拿它做主 arena 的"顶"；
- `mmap` 的四个象限（匿名/文件 × 私有/共享）各自的写时行为；
- 内存不是 `mmap` 时分配的，而是**缺页时**分配的：匿名缺页、文件缺页、COW 缺页三条路径；
- THP 把 16384 次缺页压成 34 次，代价是 2 MiB 粒度的浪费（实测 `AnonHugePages` 全额 512 MiB）；
- 文件映射的缺页有 `fault-around`：一次缺页顺手映射 16 页（64 KiB），所以 64 MiB 顺序 touch 只有约 1029 次缺页；
- PSS 是"共享页按使用者数量均摊"的口径，是判断 COW 是否真的发生过的唯一简单办法；
- 页表本身也是内存：64 GiB 稀疏触碰换来 128 MiB 页表；
- `MADV_DONTNEED` 立刻丢页（RSS 立刻掉），`MADV_FREE` 只打标记（RSS 不动）；
- 系统调用层的成本量级：`malloc/free` 约 8 ns，`mmap+munmap` 约 1.4 µs，多出来的部分几乎全是内核簿记与 TLB shootdown。

## 8.1 地址空间是一组 VMA，不是一个堆

第 6 章讲过一次 `malloc` 走到 `extent` 之后怎么向系统要页。再往下就是内核：内核眼里没有"堆"，
只有 **VMA（`struct vm_area_struct`，`include/linux/mm_types.h`）**——一段连续虚拟地址，且
权限、映射文件、文件偏移全部一致。任何一项变了，就得切成两个 VMA。

本机一个小程序的 `/proc/self/maps`（实测）：

```console
$ ./e14
55d34718a000-55d34718b000 r--p 00000000 00:2e 1091715   /tmp/mmexp/e14
55d34718b000-55d34718c000 r-xp 00001000 00:2e 1091715   /tmp/mmexp/e14
55d34718c000-55d34718d000 r--p 00002000 00:2e 1091715   /tmp/mmexp/e14
55d34718d000-55d34718e000 r--p 00002000 00:2e 1091715   /tmp/mmexp/e14
55d34718e000-55d34718f000 rw-p 00003000 00:2e 1091715   /tmp/mmexp/e14
55d35d8b4000-55d35d8d5000 rw-p 00000000 00:00 0        [heap]
7f3885800000-7f3885824000 r--p 00000000 103:03 4728267  /usr/lib/libc.so.6
7f3885824000-7f388599f000 r-xp 00024000 103:03 4728267  /usr/lib/libc.so.6
7f388599f000-7f3885a15000 r--p 0019f000 103:03 4728267  /usr/lib/libc.so.6
7f3885a15000-7f3885a19000 r--p 00214000 103:03 4728267  /usr/lib/libc.so.6
7f3885a19000-7f3885a1b000 rw-p 00218000 103:03 4728267  /usr/lib/libc.so.6
7f3885a1b000-7f3885a23000 rw-p 00000000 00:00 0
... total VMAs = 24
```

格式是 `start-end perms offset dev inode path`。两点值得记住：

- 同一个可执行文件/共享库被拆成 `r--p` / `r-xp` / `r--p` / `rw-p` 四段——**权限不同就不能是同一个 VMA**；
  这是"段"在运行时最真实的形态。
- 没有路径、`inode=0` 的是匿名映射（`[heap]` 也是匿名，只是被 `brk` 管着）。

VMA 合并（`vma_merge()`，`mm/mmap.c`）：

```console
$ ./e14_maps_vma | tail -1
after 1000 mmap(4K): total VMAs = 26
```

连续 `mmap` 1000 次 4 KiB 匿名页，VMA 只多了 2 个——因为相邻、同权限、同类型的匿名 VMA 会被合并成一段。
**VMA 数量的敌人不是 mmap 次数，而是权限切分**：

```console
$ ./e16_vma_explode
1 x 256 MiB mapping        : VMAs=26
32768 x mprotect(PROT_READ)   : VMAs=65561
another mmap(4K)           : ok
```

2 万页的映射，每隔一页改一次权限，VMA 从 1 个炸成 65561 个。本机 `vm.max_map_count = 1048576`
（systemd 默认放开），一般发行版默认是 **65530**——所以老系统上的 Redis、Elasticsearch、JVM
一运行就报 `max_map_count` 太小，原因不是"内存不够"，而是 VMA 太多。JVM 的 GC barrier、
`mprotect` 做写屏障、`MAP_NORESERVE` 保护页都是典型制造者。

## 8.2 brk / sbrk：唯一的"连续的堆"

`brk` 是进程地址空间里唯一被内核记住的"堆顶指针"（`mm->brk`）。

| 接口 | 语义 | 返回 |
|---|---|---|
| `brk(addr)` | 把堆顶设成 `addr`（实际会按 ASLR 规则做页对齐与随机化） | 0 / -1 |
| `sbrk(delta)` | 相对移动，`sbrk(0)` 只是读当前堆顶 | 旧堆顶 |

三条硬限制决定了它的命运：

1. **只有一条区间**。多线程各自要内存时，所有线程抢同一个 `mm->brk`。
2. **只能整体伸缩**。堆中间的空洞永远无法还给内核——这就是"内存碎片"最早的含义。
3. **不能让位**。`mmap` 区在堆上方落了脚（libc、线程栈），堆想长大就得挪，而它不能挪。

所以 glibc 只把 `brk` 当成主 arena 的"顶 chunk 来源"（`sysmalloc` → `MORECORE`）；
jemalloc 完全不用 `brk`，所有内存都通过 `mmap` 的 extent 拿。

实测一次 `malloc(1 KiB)` / `malloc(1 MiB)` / `malloc(32 MiB)` 的系统调用轨迹：

```console
$ strace -e trace=brk,mmap,munmap ./e03_brk_vs_mmap
brk(NULL)                                = 0x5565f913c000
brk(0x5565f915d000)                      = 0x5565f915d000     # 主 arena 长 132 KiB
mmap(NULL, 1052672, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0) = 0x7f7ad2eca000
mmap(NULL, 33558528, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0) = 0x7f7ad0bff000
munmap(0x7f7ad2eca000, 1052672)          = 0                         # free(1 MiB)
munmap(0x7f7ad0bff000, 33558528)         = 0                         # free(32 MiB)
```

- 1 KiB：`brk` 一次，长 132 KiB（`MINSIZE` + 对齐 + `top_pad` 保守增量）。
- 1 MiB：超过 `M_MMAP_THRESHOLD`（默认 128 KiB），直接 `mmap`。注意多出的 4096 字节——一个页的
  保护/对齐开销（1072 → 1052672 = 1 MiB + 4 KiB）。
- 32 MiB：同上，长度 33558528 = 32 MiB + 4 KiB。
- `free` 大块直接 `munmap`；小对象归还到 arena 的空闲链表，**没有**系统调用。

成本量级（本机，`-O0`，100 万次）：

```console
$ ./e15_syscall_cost
malloc(64)+free           :     7.8 ns/op
mmap(4K)+munmap           :  1424.2 ns/op
mmap(4K)+touch+munmap     :  2537.9 ns/op
brk(+4K)                  :   286.6 ns/op
```

（多次运行的噪声在 ±30% 内：`malloc/free` 5.7~7.8 ns，`mmap+munmap` 1.4~1.7 µs。
绝对值不重要，量级差才是结论。）

`malloc/free` 约 6~8 ns，`mmap/munmap` 约 1.4~1.7 µs——**差 200 倍以上**。这就是"分配器存在的全部理由"：
把 1.4 µs 的内核簿记摊到 8 ns 的用户态操作上。而 `touch` 多出来的 1 µs 就是一次缺页 +
4 KiB 清零。

## 8.3 mmap 家族：参数、四象限与内核路径

```c
void *mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off);
int   munmap(void *addr, size_t len);
void *mremap(void *old, size_t oldsz, size_t newsz, int flags, ...);
int   mprotect(void *addr, size_t len, int prot);
int   msync(void *addr, size_t len, int flags);
int   mlock(const void *addr, size_t len);
int   madvise(void *addr, size_t len, int advice);
```

### flags 里真正影响内存行为的几个

| flag | 作用 | 什么时候用 / 坑 |
|---|---|---|
| `MAP_PRIVATE` | 写时复制，改动不进文件 | 默认选择；`fork` 后共享物理页 |
| `MAP_SHARED` | 改动写回文件，跨进程可见 | 共享缓存、DB 的 mmap 文件 |
| `MAP_ANONYMOUS` | 不对应文件（fd 忽略） | 分配器的 extent、大块缓冲 |
| `MAP_NORESERVE` | 不参与 overcommit 记账 | 超大稀疏预留；配合 `vm.overcommit_memory=2` 时必须 |
| `MAP_POPULATE` | 建映射时就把页填好（预缺页） | 延迟敏感场景；会立刻吃掉 RSS |
| `MAP_FIXED` | 强制落在指定地址，**覆盖已有映射** | 危险，只给 `MAP_FIXED_NOREPLACE` 的替代用 |
| `MAP_FIXED_NOREPLACE` | 地址被占则失败，不覆盖 | JIT / 沙箱需要的"我就要这块" |
| `MAP_LOCKED` | 建立映射时 `mlock` | 受 `RLIMIT_MEMLOCK` 限制 |
| `MAP_HUGETLB` | 用 hugetlbfs 大页 | 需要预分配巨页池，不是 THP |
| `MAP_GROWSDOWN` | 向下自动增长（线程栈用） | 有 guard 语义，别自己造栈 |
| `MAP_STACK` | 提示"这是栈" | 主要给内核/审计看 |

### 四象限：决定"写下去之后发生什么"

| | 匿名 | 文件 |
|---|---|---|
| **PRIVATE** | 缺页时给 `ZERO_PAGE`（只读）或新清零页；写触发 COW | 缺页时映射 page cache（只读）；写触发 COW，改动**不进文件** |
| **SHARED** | 建临时 shmem/tmpfs 文件；`fork` 后父子共享 | 缺页时映射 page cache；写直接改缓存页并回写文件 |

一个容易踩的坑在右下角：`MAP_SHARED` 写入不会立刻落盘，`munmap` 也不保证落盘，
要 `msync(MS_SYNC)` 或 `fsync`。反过来 `MAP_PRIVATE` 的写永远不落盘——用它做"原子改文件"
是错的。

### 内核路径

```
do_mmap()                     mm/mmap.c
  ├─ get_unmapped_area()      找空洞：hint 只是提示，失败会自动换地址（除非 MAP_FIXED）
  ├─ may_expand_vm()          RLIMIT_AS / vm.max_map_count 检查
  ├─ mmap_region()
  │    ├─ vma_merge()         能和邻居合并吗？（权限/类型/文件全同）
  │    ├─ kmem_cache_alloc(vm_area_cachep)   一个 VMA 就是一次 slab 分配
  │    ├─ file->f_op->mmap()  文件映射：把 file 的 address_space 挂上
  │    └─ vma_link()          挂进 maple tree（6.1+ 取代 rbtree）
  └─ 返回用户地址
```

三个值得记住的推论：

1. `hint` 不是命令。除了 `MAP_FIXED`，内核只把它当"尽量在这附近"。
2. 每个 VMA 都占一个 `vm_area_cachep` 对象；VMA 爆炸＝slab 增长（第 9 章的 `/proc/slabinfo` 里能看到 `vm_area_struct`）。
3. `mmap` 只做簿记，`mmap_region` 里**一个用户页都不分配**。所以它很便宜（1.7 µs），也很能"骗人"。

## 8.4 缺页：内存真正被分配的时刻

`mmap` 回来的地址第一次被读/写时，CPU 触发 page fault，内核 `handle_mm_fault()`
（`mm/memory.c`）按 VMA 类型分三条路径：

| 路径 | 触发条件 | 关键函数 | 分配什么 |
|---|---|---|---|
| 匿名缺页 | 匿名 VMA 首次访问 | `do_anonymous_page()` | 一个清零页；**只读访问直接映射全局 `ZERO_PAGE`** |
| 文件缺页 | 文件映射首次访问 | `do_read_fault()` / `do_shared_fault()` / `do_cow_fault()` | page cache 页 + 页表 |
| COW 缺页 | 写一个只读的共享页 | `do_wp_page()` | 复制一页，改页表为可写 |

对应到度量：

- 进程级：`/proc/PID/stat` 的 `minflt` / `majflt`（本机 64 MiB 实验见下）。
- 系统级：`/proc/vmstat` 的 `pgfault` / `pgmajfault` / `pgalloc_*`。

### 实测：512 MiB 的 mmap 什么时候变成 RSS

```console
$ ./e01_mmap_rss          # 精简显示：VmSize / VmRSS / AnonHugePages
[start               ] VmSize 3028 kB  VmRSS 1840 kB   AnonHugePages 0 kB
mmap -> 0x7ff72cc00000 (512 MiB)
[after mmap          ] VmSize 527316 kB VmRSS 1904 kB  AnonHugePages 0 kB
[after touch         ] VmSize 527316 kB VmRSS 526192 kB AnonHugePages 524288 kB
[after DONTNEED      ] VmSize 527316 kB VmRSS 1904 kB  AnonHugePages 0 kB
[after munmap        ] VmSize 3028 kB   VmRSS 1904 kB  AnonHugePages 0 kB
```

四句话读完这条时间线：

1. `mmap` 之后 `VmRSS` 只涨了 **64 kB**，页表都还没建，`VmSize` 却涨 512 MiB。
2. `for (i += 4096) p[i] = 1` 每页只写 1 字节，RSS 却涨满 **526192 kB**——
   因为当时 `THP=always` 且系统里还有 order-9 连续块，第一次碰到的那一页连带分配 2 MiB 大页，
   `AnonHugePages` 全额。
3. `MADV_DONTNEED` 让 RSS 立刻回到 1904 kB，但 `VmSize` 不变。
4. `munmap` 才把 `VmSize` 还回去。

### 实测：THP 把缺页次数压掉三个数量级（以及它失效的样子）

```console
$ ./e06_thp_faults        # 64 MiB 匿名映射，memset 全写；这一次系统里还有 order-9 块
THP on       faults=34     AnonHugePages=65536 kB
NOHUGEPAGE   faults=16384  AnonHugePages=0 kB
```

64 MiB / 4 KiB = 16384 次缺页 vs 34 次。缺页成本（含清零）本机实测：

```console
$ ./e17_fault_cost        # 每 4 KiB 触碰一次 1 GiB；这一轮 THP 仍然生效
THP on       1024 MiB:  133.51 ms,  509.3 ns/4K-touch
NOHUGEPAGE   1024 MiB:  247.97 ms,  945.9 ns/4K-touch
```

每页摊到 509 ns vs 946 ns：收益来自"清零的块更大、页表项少 512 倍、TLB 命中"，而不是神秘加速。
代价在 8.6 与第 9 章：碎片、RSS 峰值、`AnonHugePages` 一旦分配就不好退。

**同一个二进制、同一台机器，几小时之后跑出完全不同的数字**（系统被前面的实验吃干净了 order-9）：

```console
$ grep Normal /proc/buddyinfo
Node 0, zone   Normal  16707  2779  4351  3791  1475  580   89   12   0    0    0
$ ./e06_thp_faults
THP on       faults=16388  AnonHugePages=0 kB     # 退回 4 KiB，是 34 次的 480 倍
NOHUGEPAGE   faults=16384  AnonHugePages=0 kB
$ ./e17_fault_cost
THP on       1024 MiB:  250.07 ms,  953.9 ns/4K-touch   # 收益消失
NOHUGEPAGE   1024 MiB:  244.70 ms,  933.5 ns/4K-touch
```

这就是生产里"THP 时好时坏"的真面目：`/proc/vmstat` 的 `thp_fault_fallback` 在涨、
`AnonHugePages` 在跌，而 `THP=always` 这个设置看起来毫发无伤（详见第 9 章 §9.4、§9.10）。

### 实测：文件缺页有 fault-around

```console
$ ./e04_fault_counts blob.bin mmap-priv    # 64 MiB 文件，每 4 KiB touch 一次
mmap-priv, sz=64 MiB, sum=5599
[after mmap+touch        ] faults=+1029
[end                     ] faults=+1029
```

64 MiB 只需要 **1029** 次缺页，因为 `fault_around_bytes` 默认 64 KiB：
一次缺页顺手把周围 16 页都映射上（`do_fault_around()`）。所以文件映射顺序读的缺页次数
比页数少 16 倍。对比 `read()`：同样 64 MiB，THP 生效时 `minflt` 只涨 **37**（32 个大页就够），
THP 失效后涨 **16390**——同一段代码，两种世界。

## 8.5 COW 与 PSS：fork 之后内存去哪了

`fork` 不复制物理页，只复制页表并把两边都设成只读；谁写谁触发 `do_wp_page()` 复制一页。
每页的 `page->_mapcount` 与 `anon_vma`（反向映射）记录了"谁在映射我"。

实测（父进程 64 MiB 私有堆，`fork` 后子进程每页写 1 字节）：

```console
$ ./e02_cow_pss
[parent before fork      ]  Rss: 67508 kB  Pss: 65692 kB  Shared_Dirty: 0 kB  Private_Dirty: 65684 kB
[child after fork        ]  Rss: 66624 kB  Pss: 32863 kB  Shared_Dirty: 65640 kB  Private_Dirty: 40 kB
[child after 1 write/page]  Rss: 66624 kB  Pss: 65631 kB  Shared_Dirty: 104 kB  Private_Dirty: 65576 kB
[parent after child exit ]  Rss: 67508 kB  Pss: 65692 kB  Shared_Dirty: 0 kB  Private_Dirty: 65684 kB
```

读法：

- `fork` 刚完成：64 MiB 全部是 `Shared_Dirty`，`Pss ≈ 32 MiB` = 64 MiB / 2（两个使用者均摊）。
  **RSS 加起来 133 MB，但物理内存只花了 64 MB**——这就是 RSS 会骗人的地方。
- 子进程写满每一页后：`Shared_Dirty` 掉到 104 kB，`Private_Dirty` 回到 65576 kB，`Pss` 回到全额。
  COW 的"复制"就是这次 RSS 与 PSS 的回归。
- 子进程一退出，共享计数回到 1，父进程 `Pss` 恢复。

PSS 的算法（`/proc/PID/smaps` 每行、`smaps_rollup` 汇总）：

```
Pss = Private_* + Shared_* / 共享该页的映射数
```

工程含义：

- **RSS 不能跨进程相加**。多个进程 mmap 同一个 200 MB 文件，RSS 各算 200 MB，物理只有 200 MB。
  容器内存核算要看 cgroup 的 `memory.current`（第 9 章），不是 `ps` 的 RSS 求和。
- **PSS 是 COW 的体温计**。Rails 的 `preload_app!`、Puma cluster、Sidekiq fork、
  Redis `BGSAVE` 全靠 COW 共享；一旦应用在 fork 后写老对象，`Pss` 立刻追上 `Rss`，内存翻倍。
  这是"fork 模型省内存"这句话唯一可验证的指标。
- 相关的 madvise：`MADV_DONTFORK`（子进程看不到这段）、`MADV_WIPEONFORK`（子进程看到清零页）、
  `MADV_KEEPONFORK`（5.14+，COW 后保留其他 madvise 设置）。

## 8.6 页表与 TLB：看不见的那部分内存

x86_64 四级页表：`pgd → p4d → pud → pmd → pte`，页表项 8 字节，一页表覆盖 512 个下级项：

| 层级 | 单项覆盖 | 一张表覆盖 |
|---|---|---|
| `pte` | 4 KiB | 2 MiB |
| `pmd` | 2 MiB | 1 GiB |
| `pud` | 1 GiB | 512 GiB |
| `pgd` | 512 GiB | 256 TiB（48 位用户空间） |

推论：**每触到一个新的 2 MiB 区域，至少要一张 4 KiB 的 PTE 页**（0.2% 的页表税率）。
稀疏访问时这个税率会爆表：

```console
$ ./e05_page_tables   # 64 GiB 地址空间，每 2 MiB 只 touch 一页
touched  : 32768 pages spread over 64 GiB
          VmRSS 2036 -> 133108 kB, VmPTE 40 -> 131368 kB
system   : PageTables=392804 kB
```

用户数据 128 MiB（32768 × 4 KiB），**页表 128 MiB（131368 kB）**——1:1。这类负载
（JVM 大堆预热、稀疏哈希表、Go 的 arena 保留）RSS 里有一半可能是页表。
`munmap` 之后 `VmPTE` 立刻回到 40 kB，但系统 `PageTables` 因为其他进程还挂着没有立刻降。

TLB 层面：

- L1 dTLB 几十~上百项，L2 TLB 一两千项；4 KiB 页下 1 GiB 工作需要 262144 个 PTE，
  只能靠 TLB miss + page walk（4 次访存，可能全 miss）扛。
- 2 MiB 大页把同样工作压到 512 项，**TLB 覆盖范围扩大 512 倍**——这才是 THP 的真实收益，
  也是数据库偏爱 hugetlb 的原因。
- 页表不是私有的：`munmap` / `mprotect` / `free` 掉页之后，其他 CPU 核上的 TLB 里可能还有旧项，
  内核必须发 IPI 做 **TLB shootdown**。核越多、映射越碎，`munmap` 越慢。
  这就是 8.1 里 `mprotect` 炸出 65561 个 VMA 的真实代价：不只是 VMA 数量，
  还有每一段都可能带来一次 shootdown。
- PCID（进程上下文 ID）让上下文切换不必刷全 TLB；这是为什么现代 CPU 上 `fork`/`exec` 没那么贵。

## 8.7 madvise 全景：给内核的建议书

`madvise` 不改映射，只改"这段内存以后怎么对待"。

| advice | 语义 | 立刻影响 RSS？ |
|---|---|---|
| `MADV_NORMAL` / `RANDOM` / `SEQUENTIAL` / `WILLNEED` | 预读策略；`WILLNEED` 触发预读 | `WILLNEED` 会 |
| `MADV_DONTNEED` | 匿名：立刻丢页（内容归零）；文件私有：丢弃私有页回到文件内容；文件共享：丢页表，缓存还在 | **是** |
| `MADV_FREE` | 打"可回收"标记，内存压力时才真正丢 | 否 |
| `MADV_REMOVE` | 打洞（要求 `MAP_SHARED` 且文件系统支持 fallocate） | 是 |
| `MADV_COLD` / `MADV_PAGEOUT` | 标记不活跃 / 主动回收换出 | `PAGEOUT` 会 |
| `MADV_HUGEPAGE` / `NOHUGEPAGE` | 本区间允许 / 禁止 THP | 后续缺页时 |
| `MADV_DONTFORK` / `WIPEONFORK` / `KEEPONFORK` | fork 时的行为 | 否 |
| `MADV_DONTDUMP` / `DUMP` | 是否进 core dump | 否 |
| `MADV_MERGEABLE` / `UNMERGEABLE` | KSM 同页合并 | 间接 |
| `MADV_POPULATE_READ` / `WRITE` | 主动预缺页（5.14+） | 是 |

实测 `MADV_FREE` 与 `MADV_DONTNEED` 的差别（256 MiB 匿名，全部写满）：

```console
$ ./e07_madv_free_dontneed
after memset      : RSS=263852 kB
after MADV_FREE   : RSS=264176 kB     # 不动！只是打了标记
after rewrite     : RSS=264176 kB
after DONTNEED    : RSS=2032 kB       # 立刻掉光
after PAGEOUT     : RSS=2032 kB
```

这条差异是所有"内存归还"实现的分水岭：

- jemalloc 的 `dirty_decay_ms` / `muzzy_decay_ms`（第 5 章）最终调用的就是 `madvise`
  （`MADV_FREE` 或 `MADV_DONTNEED`，由 `opt_thp`/`opt_retain` 决定）；
- JVM 的 `-XX:+AlwaysPreTouch`、ZGC 的 uncommit、Go 的 `debug.FreeOSMemory()` 都在这一层；
- 想让 RSS 立刻降，只能用 `DONTNEED`；想省一点 syscall 和后续重新缺页的成本，用 `FREE`
  让内核在压力下做决定。

## 8.8 文件映射、page cache 与"零拷贝"

`read()` 一个文件的数据流是 `磁盘 → page cache → 用户 buffer`：两次拷贝、一次系统调用。
`mmap` 把 page cache 直接映射进地址空间：**零拷贝，但每次首次访问都要缺页**。

| 手段 | 拷贝次数 | 适用 |
|---|---|---|
| `read` + `write` | 4（cache↔用户 ×2） | 任何场景的基线 |
| `mmap` + `write` | 2~3 | 随机访问大文件、只读索引 |
| `sendfile` | 2（内核内） | 文件 → socket（静态文件服务） |
| `splice` | 2（不经过用户态） | 管道/socket 中转 |
| `copy_file_range` | 0（同文件系统可直接 reflink） | 文件复制 |
| `io_uring` + 固定 buffer | 2 | 高并发低延迟 I/O |
| `MSG_ZEROCOPY` | 2 | 大块 TCP 发送 |

本机实测（512 MiB 文件，page cache 已热，各跑 5 次）：

```console
$ dd if=/dev/urandom of=/tmp/big.bin bs=1M count=512
$ ./e13_zero_copy /tmp/big.bin        # page cache 已热，各跑 5 次
read+write     : 0.836 s for 2560 MiB
sendfile       : 0.905 s for 2560 MiB
copy_file_range: 0.961 s for 2560 MiB
```

**热 cache 下看不出差别**，因为瓶颈是 memcpy 带宽而不是拷贝次数——这本身是个重要结论：
零拷贝优化的是 CPU 占用与内存带宽，不是"减少系统调用"的魔法。真正能拉开差距的是
冷 cache（省掉一次 page cache 填充）、大文件（省掉用户态 buffer）、高并发（省掉内存带宽争用）。

page cache 相关的三个坑：

1. **文件被截断后访问映射页 → `SIGBUS`**。`mmap` 一个文件后别人 `truncate`，运气好收到
   `SIGBUS`，运气不好读到旧数据。用文件映射做持久化结构（LMDB、RocksDB）必须处理这个。
2. **`MAP_SHARED` 的脏页算在 cgroup 的 `file` 里，不算 `anon`**，`memory.max` 到顶时可能被
   直接回收（脏页先回写），表现为"我的程序没涨内存但被 OOM"。
3. **`fault-around` 让随机读变成 64 KiB 粒度**：小文件随机读用 `mmap` 反而浪费预读带宽，
   `MADV_RANDOM` 能关掉它。

## 8.9 系统调用层成本表

| 操作 | 主要成本 | 本机实测 |
|---|---|---|
| `malloc(64)` + `free` | 用户态查表 + 指针操作 | 6~8 ns |
| `brk(+4K)` | 系统调用 + `mm->brk` + 随机化 | ~290 ns |
| `mmap(4K)` + `munmap` | 系统调用 + VMA 分配/合并 + shootdown | ~1.4 µs |
| `mmap(4K)` + touch + `munmap` | 上面 + 一次缺页 + 清零 | ~2.5 µs |
| 匿名缺页（THP 生效） | 清零 2 MiB + 页表 | ~510 ns/4K 摊 |
| 匿名缺页（4 KiB） | 清零 4 KiB + 页表 + TLB miss | ~950 ns/4K 摊 |
| 文件缺页（顺序） | page cache 查找 + 16 页 fault-around | 64 MiB / 1029 次 |

工程上只需要记三件事：

1. **系统调用层的成本是"每次 1~3 µs"量级**，只有高频路径（每次请求都 `mmap`）才需要关心。
2. **缺页的成本是"每次 ~1 µs + 清零带宽"**，所以第一次访问比后续访问贵得多；
   延迟敏感的初始化（连接池、预热）要显式 `MAP_POPULATE` 或先写一遍。
3. **`munmap` / `mprotect` 的成本随核数、VMA 碎片程度上升**，永远比 `mmap` 更贵。
   分配器"留着不还"的默认行为（第 5 章的 decay）就是拿这一点换吞吐。

## 8.10 本章实验清单

全部代码在仓库 [`jemalloc-notes/experiments/`](./experiments/)，`make` 一次编译完：

```bash
cd jemalloc-notes/experiments
make                 # 编译 e01~e17
./e01_mmap_rss       # 或 make run-all 按章节顺序跑一遍
```

| 文件 | 验证什么 | 关键输出 |
|---|---|---|
| `e01_mmap_rss.c` | mmap → touch → DONTNEED → munmap 的 RSS 曲线 | RSS 1904 → 526192 → 1904 kB；`AnonHugePages` 0 → 524288 → 0 |
| `e02_cow_pss.c` | fork 后 COW 与 PSS | Pss 65692 → 32863 → 65631 kB；Shared_Dirty 65640 → 104 kB |
| `e03_brk_vs_mmap.c` | malloc 何时用 `brk`、何时用 `mmap`（配 `strace`） | 132 KiB / 1 MiB+4 KiB / 32 MiB+4 KiB |
| `e04_fault_counts.c` | `read()` 与 `mmap` 的缺页次数、fault-around | 64 MiB 顺序 touch = 1029 次缺页 |
| `e05_page_tables.c` | 稀疏访问的页表税 | 128 MiB 数据 → 131368 kB `VmPTE` |
| `e06_thp_faults.c` | THP 对缺页次数的影响 | 34 vs 16384（碎片化后 16388 vs 16384） |
| `e07_madv_free_dontneed.c` | `MADV_FREE` vs `MADV_DONTNEED` | RSS 264176 不变 vs 2032 kB |
| `e13_zero_copy.c` | `read`/`sendfile`/`copy_file_range` 对比（需一个大文件） | 0.84 / 0.91 / 0.96 s |
| `e14_maps_vma.c` | VMA 合并、maps 行格式 | 1000 次 mmap 只多 2 个 VMA |
| `e15_syscall_cost.c` | malloc / mmap / brk 成本量级 | 7.8 ns / 1.4 µs / 287 ns |
| `e16_vma_explode.c` | `mprotect` 让 VMA 爆炸 | 26 → 65561 个 VMA |
| `e17_fault_cost.c` | THP 与 4 KiB 页的缺页成本 | 509 vs 946 ns/4K（碎片化后几乎相等） |

`e08_buddyinfo.c` 与第 9 章的 buddy 分析共用；`e09_slab_churn.sh` 见第 9 章。

## 8.11 自测

1. 为什么 `mmap` 512 MiB 之后 `VmRSS` 只涨了 64 kB？
2. `VmSize`、`VmRSS`、`Pss` 三者的差异分别由什么造成？
3. 一个 64 MiB 的匿名映射，`THP=always` 下写完要多少次缺页？`THP=madvise` 且没调用
   `MADV_HUGEPAGE` 呢？
4. `fork` 之后立刻写 1 字节，会触发什么缺页？`minflt` 还是 `majflt`？
5. 为什么 1000 次 `mmap(4 KiB)` 只多了 2 个 VMA，而 3 万次 `mprotect` 会多出 6 万个？
6. 想让 RSS 立刻降下来，应该调 `MADV_FREE` 还是 `MADV_DONTNEED`？jemalloc 的 decay 用的是哪个？
7. `MAP_SHARED` 写完 `munmap`，数据一定落盘了吗？
8. 64 GiB 稀疏访问的页表开销为什么恰好是数据量的 1:1？

## 8.12 延伸

- 内核实现：`mm/mmap.c`（VMA、`mmap_region`）、`mm/memory.c`（缺页三条路径）、
  `mm/madvise.c`、`mm/huge_memory.c`（THP）、`mm/rmap.c`（反向映射与 `page->_mapcount`）。
- 值得对照的另一个世界：`io_uring` 的固定 buffer 注册（`io_uring_register_buffers`）本质上是
  把用户页"钉住"并让内核直接引用，绕过了每次 I/O 的页表检查。
- 下一章从用户态进入内核：[第 9 章 · 内核侧分配：buddy、slab 与 page cache](./09-kernel-allocators.md)——
  看这些页从哪来、`slabtop` 里的数字是什么、cgroup 的 `memory.current` 怎么算。