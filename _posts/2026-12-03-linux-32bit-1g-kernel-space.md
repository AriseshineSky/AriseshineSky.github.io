---
title: "32 位 Linux 的 1 GB 内核空间：共享的是什么，限制的是什么"
date: 2026-12-03 16:30:00 -0600
categories: [Linux, Memory]
tags: [linux, memory, kernel, x86, pagetable, highmem, vmalloc, backend]
description: >-
  以 32 位 x86、4 GB 物理内存为例拆开 3G/1G 分割：每个进程的页目录里，内核那 1 GB 是
  从 swapper_pg_dir 克隆来的同一份映射，所以它全进程共享、不是每进程一份。然后从后端
  视角看这份共享带来的三个硬限制——3 GB 用户地址空间、约 896 MB 低端内存、不足
  128 MB 的 vmalloc——以及它们在 Redis/JVM/socket 缓冲、mmap 报 ENOMEM、OOM 里的样子。
---

> 源码对照 [torvalds/linux](https://github.com/torvalds/linux) **v6.6**（`arch/x86/mm/pgtable.c`、
> `arch/x86/include/asm/pgtable_32_areas.h` 等），本机 `/usr/src/linux618` 的布局与之一致。
> 文中数字都是可推导的，命令都能自己跑一遍。

一台 4 GB 内存的 32 位服务器，`free -m` 显示 3.2 GB，Java 起 `-Xmx2g` 却报
`Cannot allocate memory`；同一台机器上 Redis 的 `maxmemory` 设 2.5 GB 之后一切正常，
设 3 GB 就随机被 OOM killer 端掉。这类现象的根源不是"内存不够"，而是**地址空间被切成了
两半，而且大的一半归用户、小的一半归内核、内核那一半全进程共用**。

先把结论放前面：

1. 4 GB 虚拟地址空间按 **3 GB 用户 / 1 GB 内核**切；切在哪由 `CONFIG_PAGE_OFFSET` 决定，
   默认 `0xC0000000`。
2. 那 1 GB 在**每个进程的页目录里都存在，但指向同一份物理内存**——`pgd_ctor()` 把内核那一半
   从主内核页表 `swapper_pg_dir` 整段克隆进新进程。所以它是"一份映射，全进程共享"，
   不是"每个进程各占 1 GB"（否则 100 个进程就 100 GB 虚拟内存了）。
3. 于是三个限制同时成立：用户态单进程最多 3 GB 虚拟地址；内核只有约 **896 MB** 能直接寻址
   （剩下的是 highmem，要 `kmap`）；`vmalloc` 区只剩 **128 MB** 量级。
   这三个数决定了 32 位机器上能跑什么、不能跑什么。

## 一、第一刀：4 GB 是怎么被劈开的

32 位 x86 默认两级页表，页大小 4 KB：

```c
/* arch/x86/include/asm/pgtable-2level_types.h */
#define PGDIR_SHIFT	22
#define PTRS_PER_PGD	1024
#define PTRS_PER_PMD	1		/* 两级页表，PMD 层被折叠掉 */
#define PTRS_PER_PTE	1024
```

一个页目录项（PGD entry）覆盖 `1 << 22` = 4 MB，1024 项刚好铺满 4 GB。
CR3 指向页目录，切换进程就是把 CR3 换成该进程的页目录物理地址——这一句话后面
会反复用到。

内核从哪一项开始？一行算术：

```c
/* arch/x86/include/asm/pgtable.h */
#define KERNEL_PGD_BOUNDARY	pgd_index(PAGE_OFFSET)		/* 0xC0000000 >> 22 == 768 */
#define KERNEL_PGD_PTRS		(PTRS_PER_PGD - KERNEL_PGD_BOUNDARY)	/* 1024 - 768 == 256 */
```

256 项 × 4 MB = **1 GB**。另一头，`arch/x86/include/asm/page_32_types.h` 直接把
"用户态能用到哪"和 `PAGE_OFFSET` 绑在一起：

```c
#define __PAGE_OFFSET_BASE	_AC(CONFIG_PAGE_OFFSET, UL)
#define TASK_SIZE		__PAGE_OFFSET
```

切法可选（`arch/x86/Kconfig` 的 `Memory split`，只有 `EXPERT` 才展开）：

| 选项 | `CONFIG_PAGE_OFFSET` | 用户 / 内核 | 低端内存上限 | 备注 |
| --- | --- | --- | --- | --- |
| `VMSPLIT_3G`（默认） | `0xC0000000` | 3 G / 1 G | ~896 MB | 通用发行版配置 |
| `VMSPLIT_3G_OPT` | `0xB0000000` | 2.75 G / 1.25 G | 1 G | 非 PAE，为了拿满 1 G 低端内存 |
| `VMSPLIT_2G` | `0x80000000` | 2 G / 2 G | ~1.9 G | 用户态吃紧 |
| `VMSPLIT_2G_OPT` | `0x78000000` | 1.875 G / 2.125 G | 2 G | 同上 |
| `VMSPLIT_1G` | `0x40000000` | 1 G / 3 G | ~2.9 G | 桌面/虚拟化场景 |

注意表里"低端内存上限"永远比内核侧小 128 MB 左右——那是 `__VMALLOC_RESERVE`，
下文的第四节会解释它为什么必须存在。

内核那 1 GB 内部也不是随便放的，从下往上（`arch/x86/include/asm/pgtable_32_areas.h`）：

```
0xC0000000  ┌──────────────────────────┐
            │ 直接映射（lowmem）        │  phys = virt - PAGE_OFFSET
high_memory ├──────────────────────────┤  ← 最多 ~896 MB，其余物理内存变 highmem
    +8 MB   │ 8 MB 保护洞               │  VMALLOC_OFFSET
            ├──────────────────────────┤
            │ vmalloc / ioremap / 模块  │  VMALLOC_START .. VMALLOC_END
            ├──────────────────────────┤
            │ PKMAP（kmap 槽位）         │  仅 CONFIG_HIGHMEM：(LAST_PKMAP+1) 页
            │ LDT、cpu_entry_area        │
            │ fixmap（kmap_atomic 槽等） │
0xFFFFE000  │ vsyscall（gettimeofday）  │  一个页
0xFFFFFFFF  └──────────────────────────┘
```

同一份头文件里还有两个常量值得记：`LAST_PKMAP` 是 512（PAE）或 1024（非 PAE），
即**同时能被 kmap 的 highmem 页最多 512/1024 个**——2~4 MB。这个数字在多进程并发
拷贝大文件时会变成瓶颈，后面再说。

## 二、那 1 GB 是共享的：证据只有一句 `clone_pgd_range`

新进程创建 `mm` 时，`pgd_alloc()` 分配一页当页目录（2 级页表下 PGD 正好 4 KB），
然后 `pgd_ctor()` 把内核段拷进去：

```c
/* arch/x86/mm/pgtable.c:123 */
static void pgd_ctor(struct mm_struct *mm, pgd_t *pgd)
{
	/* If the pgd points to a shared pagetable level (either the
	   ptes in non-PAE, or shared PMD in PAE), then just copy the
	   references from swapper_pg_dir. */
	if (CONFIG_PGTABLE_LEVELS == 2 ||
	    (CONFIG_PGTABLE_LEVELS == 3 && SHARED_KERNEL_PMD) ||
	    CONFIG_PGTABLE_LEVELS >= 4) {
		clone_pgd_range(pgd + KERNEL_PGD_BOUNDARY,
				swapper_pg_dir + KERNEL_PGD_BOUNDARY,
				KERNEL_PGD_PTRS);
	}
```

这不是"复制一份内核内存"，是**复制 256 个指针**。每个指针指向的页表页本身也是
全局唯一的一份（`swapper_pg_dir` 那棵树里的页表页），所以所有进程的
`0xC0000000` 之后是同一套 PTE、同一批物理页。

由此可以直接推出三件事，它们是 32 位内核性能设计的全部秘密：

**1. 进内核不换页表。** `int 0x80` / `sysenter` 只改 CS/SS 与栈，不动 CR3。
一次系统调用没有页表切换、没有 TLB 失效。x86-64 上这套设计一直用到 KPTI 出现为止。

**2. 内核可以裸解引用用户指针。** 因为它们在同一套页表里同时可见，
`copy_from_user()` 不需要任何"临时映射"，只需要 `access_ok()` 检查范围。

**3. 上下文切换只换下半部。** `switch_mm()` 写 CR3 之后，上半 1 GB 的 TLB 项
（带 global 位）依然有效——这也是为什么内核页表项要打 `_PAGE_GLOBAL`。

### 那"共享"到什么程度？

| 项 | 共享？ | 说明 |
| --- | --- | --- |
| 内核代码段、数据段、BSS | 共享 | 全系统一份，与进程数无关 |
| 直接映射区（lowmem 的 PTE） | 共享 | 同一虚拟地址在任何进程里都是同一物理页 |
| page cache、slab、`kmalloc` 区 | 共享 | 所以 `RSS` 里看不到它们 |
| 每个进程的内核栈（8 KB） | **不共享** | 在直接映射区，但各进程地址不同 |
| `task_struct`、页表页本身 | **不共享** | 都是 slab 里单独分配的页 |
| per-CPU 变量 | **同地址不同物理页** | 靠 `%gs` 基址偏移切换 |

所以正确说法是：**共享的是 `0xC0000000` 以上这个地址窗口和它的绝大部分内容；
每个进程私有的那点东西（栈、task_struct、页表）只是恰好也放在这个窗口里，
地址各不相同。** 不存在"每个进程预留 1 GB"的内存开销。

一个新手常见的误读是"`/proc/PID/maps` 里没看到内核段，是不是没映射"。
`maps` 只输出用户态 VMA，内核那半是靠 `pgd_ctor()` 悄悄拷进去的，
永远不在 `maps` 里，也永远不计入 `VmSize`/`RSS`。

PAE（3 级页表）下这个共享更彻底。`arch/x86/include/asm/pgtable-3level_types.h`：

```c
#define SHARED_KERNEL_PMD	(!static_cpu_has(X86_FEATURE_PTI))
```

非 PTI 时，连内核侧的 PMD 页表页都是**字面意义上共享的一个对象**，内核改一处映射，
所有进程立即看到，不需要 `pgd_list` 同步；开了 PTI 才退化成"每进程一份副本 + 链表同步"。

## 三、后端坑一：3 GB 是地址空间上限，不是内存上限

`TASK_SIZE = 0xC0000000`，所以一个 32 位进程的**虚拟**地址总量是 3 GB，
和机器装了多少内存无关。这 3 GB 里还要先扣掉：

- 栈：主线程默认 8 MB，**每个线程再 8 MB**（`ulimit -s` 决定；`pthread_create`
  可以显式指定更小）；
- 共享库：`ld.so`、`libc`、`libssl`、`jemalloc`……几十到上百 MB；
- 堆：`brk` 区 + 各 arena 的 `mmap` 区；
- `mmap` 的文件、共享内存、hugepage 预留。

一个 200 线程的服务，光线程栈就 **1.6 GB 虚拟地址**——哪怕它们一页都没实际用过。
这就是 32 位服务经常在 `pthread_create` 返回 `EAGAIN`/`ENOMEM`、
而 `free` 显示还有一半内存空闲的原因。

glibc 在 32 位下还额外有两个收紧的常量，值得抄下来：

```c
/* malloc/malloc.c:893 */
/* For 32-bit platforms we cannot increase the maximum mmap threshold much
   because it is also the minimum value for the maximum heap size ... */
# if __WORDSIZE == 32
#  define DEFAULT_MMAP_THRESHOLD_MAX (512 * 1024)
```

```c
/* malloc/arena.c:1827 */
#define NARENAS_FROM_NCORES(n) ((n) * (sizeof (long) == 4 ? 2 : 8))
```

翻译一下：32 位上每个线程的 arena 数量是 64 位的 1/4（每核 2 个而不是 8 个），
单次 `mmap` 阈值与 arena heap 上限也只有 512 KB / 1 MB 量级——glibc 在**主动省地址空间**。
64 位机器上 `MALLOC_ARENA_MAX` 调优的直觉，到 32 位上要反过来用。

### 典型症状与判定

| 现象 | 真实原因 | 怎么确认 |
| --- | --- | --- |
| `malloc`/`mmap` 返回 `ENOMEM`，但 `free` 有余量 | 虚拟地址空间碎片或耗尽 | `grep VmSize /proc/PID/status`、`pmap -x PID` 看最后一行 total |
| `pthread_create` 失败 | 线程栈吃地址空间 | `ulimit -s`、线程数 × 8 MB |
| Java `-Xmx` 起不来 | 堆 + metaspace + code cache + 线程栈 > 3 GB | `-Xmx` 留 25% 余量 |
| Redis 随机被 OOM 杀 | `fork()` + COW 让 RSS 短期翻倍 | `maxmemory` ≤ 3 GB 的 60% 左右 |
| 进程越跑 `VmSize` 越大 | arena/`mmap` 碎片，不是泄漏 | `/proc/PID/smaps` 看碎片分布 |

Redis 在 32 位上是双重受限：`maxmemory` 受 3 GB 虚拟地址限制，
而 RDB 落盘/`AOF rewrite` 的 `fork()` 还要一份 COW 页表 + 可能翻倍的物理页。
所以"内存 4 GB 就配 3.5 GB"在 32 位机器上是必死配置。

顺便说清一个常见混淆：`vm.overcommit_memory`、`RLIMIT_AS`（`ulimit -v`）、
cgroup 的 `memory.max` 管的是**不同的账**。32 位机器上最硬的墙是虚拟地址，
它不是任何一项可调参数。

## 四、后端坑二：内核自己只有约 896 MB 能直接寻址

`arch/x86/include/asm/pgtable_32_areas.h` 里定义得很直白：

```c
#define MAXMEM	(VMALLOC_END - PAGE_OFFSET - __VMALLOC_RESERVE)
```

`__VMALLOC_RESERVE` 默认 128 MB（`vmalloc=` 启动参数可改，代价是等量减少 lowmem）。
4 GB 机器上直接映射只有 **约 896 MB**，装 4 GB 内存的 32 位机器，剩下 3 GB 多
全在 `ZONE_HIGHMEM` 里。

关键差别在于：**内核能不能不建映射就直接访问某页。**

- `kmalloc`/`slab`/`task_struct`/页表/内核栈 → 必须来自 lowmem，因为内核要直接读写；
- 用户页、page cache 页 → 可以来自 highmem，但要访问就得先 `kmap()`，
  并且 `kmap_atomic()` 的槽位数是**全局、每 CPU 有限**的（`LAST_PKMAP` 512/1024，
  `KM_TYPE_NR * NR_CPUS`）。

于是几件后端很在意的事就变了味道：

1. **socket 缓冲吃的是稀缺的低端内存。** `sk_buff` 的数据区走 `kmalloc`，
   在 lowmem 里。`net.core.rmem_max` 拉到几十 MB 在 64 位上是常规操作，
   在 32 位上是在跟 slab 抢那 896 MB。
2. **大文件传输要额外过一遍 `kmap`。** `sendfile`/`splice` 读进来的页在 highmem，
   拷进 socket 时每页 map/unmap 一次；再叠加某些设备需要 **bounce buffer**
   （`mm/bounce.c`，DMA 只能访问 32 位地址时，把 highmem 页复制到 lowmem 暂存页），
   同带宽下 32 位的 CPU 开销明显更高。
3. **"内存没用满却 OOM"** 的真正含义是 lowmem 耗尽，而不是 total 内存耗尽。
   `MemFree` 把 highmem 算进去了，所以看起来"还有 2 GB"。

```bash
# 32 位机器上必须分开看这两个数
grep -E 'LowTotal|LowFree|HighTotal|HighFree' /proc/meminfo
grep -E 'zone|managed|protection' /proc/zoneinfo | head -20
grep -E 'MemFree|MemAvailable|Slab|SReclaim' /proc/meminfo
```

`LowFree` 见底、`HighFree` 还很多，是 32 位内核典型的失衡状态；
`dmesg` 里出现的 `page allocation failure: order:N` 与 `vmalloc: allocation failure`
分别对应这两类枯竭。

## 五、后端坑三：128 MB 的 vmalloc，和几个不起眼的账

`VMALLOC_START = high_memory + 8 MB`，`VMALLOC_END` 到 PKMAP/LDT 为止，
中间那块要同时容纳：`vmalloc()`、`vmap()`（含 `CONFIG_HIGHMEM` 的 kmap 长期映射）、
`ioremap()`、内核模块（6.x 里 module 走 vmalloc 区）、per-CPU 第一块、
以及大量驱动的私有缓冲。默认预留 128 MB，在 4 GB 机器上很容易打满：

```bash
grep -E 'VmallocTotal|VmallocUsed|VmallocChunk' /proc/meminfo
dmesg | grep -i vmalloc
```

`vmalloc=` 加大预留是从 lowmem 里割肉，这是 32 位内核里最常见的自相矛盾调优。

另外两笔小账也顺便记下，它们解释了 32 位机器"进程一多就慢"：

- **页表内存**：两级页表下，一个铺满 3 GB 地址空间的进程最多 768 个页表页
  （约 3 MB）+ 1 页 PGD；PAE 下 PTE 变 8 字节，页表翻倍到 6 MB 量级。
  `fork()` 时这些页要逐页复制，所以 32 位上 fork 大进程比 64 位贵。
- **内核栈只有 8 KB**（`arch/x86/include/asm/page_32_types.h` 的
  `THREAD_SIZE_ORDER 1`），而 x86-64 是 16 KB。叠加文件系统（XFS/NFS/overlayfs）、
  netfilter、ioctl 深调用链时，8 KB 是真实的溢出风险，
  表现为莫名其妙的栈破坏而不是干净的 Oops。顺带纠正一个过时印象：
  6.x 的 `thread_info` 已经挪进 `task_struct`（`select THREAD_INFO_IN_TASK`），
  不再占栈底那一页。

## 六、这 1 GB 的今天：KPTI、64 位，以及被复现的 32 位

**KPTI 把这套设计废掉了，但只废了一半。** `arch/x86/Kconfig` 里：

```
config MITIGATION_PAGE_TABLE_ISOLATION
	bool "Remove the kernel mapping in user mode"
	depends on (X86_64 || X86_PAE)
```

- 非 PAE 的 32 位内核**无法**开启页表隔离，那 1 GB 永远共享——Meltdown 时代这是个
  结构性劣势，只能靠"别跑不可信代码"；
- PAE 32 位可以开，代价是每次进出内核都写 CR3：`SHARED_KERNEL_PMD` 变成 0，
  每个 `mm` 一份只含 `cpu_entry_area`、entry text、espfix、vsyscall 的内核投影
  （`arch/x86/mm/pti.c` 的 `pti_clone_user_shared()` / `pti_clone_entry_text()`），
  系统调用从"零成本"变成"换页表"。而 PCID 在 32 位下不可用，
  **每次 CR3 写都是全量 TLB 失效**——32 位 + KPTI 的组合性能塌方不是玄学。

**64 位换掉了什么。** 用户/内核各 128 TB（4 级页表），于是：highmem 整个概念消失
（没有 `kmap`，`kmap()` 退化成恒等函数）、lowmem 不再有 896 MB 天花板、
`vmalloc` 有几十 TB、内核栈变 16 KB、`DirectMap4k/2M/1G` 可以用大页
（`grep DirectMap /proc/meminfo` 在本机 34 GB 机器上的输出：

```
DirectMap4k:      325720 kB
DirectMap2M:    11999232 kB
DirectMap1G:    22020096 kB
```

即绝大部分物理内存由 1 GB 大页直接映射，TLB 压力比 32 位的 4 MB 页低一个量级）。
**32 位的思路还在两个地方复现**：JVM 的压缩指针（`UseCompressedOops` 用 32 位偏移
表示 32 GB 堆，本质是“用窄指针换地址空间”），以及 WASM 的 4 GB 线性内存模型——
同一个约束，同一种省法。

> 64 位上 KPTI 的具体形态（`pgd` 变成 8 KB 的两个半区、靠 bit 12 切换、PCID 干什么），
> 以及 MMU/页表/TLB 的分工与实测，见 [页表在 RAM 里，MMU 只负责走](/posts/mmu-page-table-linux/)。

## 七、观察清单

在 64 位机器上也能验证这些概念（只是数值不同）：

```bash
# 1. 位宽与页表形态
uname -m; getconf LONG_BIT
getconf PAGE_SIZE
grep -E 'CONFIG_(PAGE_OFFSET|VMSPLIT|HIGHMEM|X86_PAE|X86_5LEVEL)' /boot/config-$(uname -r)

# 2. 用户态能看到的边界（最后一段是栈，注意离 0xc0000000 很近）
cat /proc/self/maps | tail -3

# 3. 内核共享的那半在用户态看不到，但会计入内核地址空间的账
cat /proc/PID/maps | head -3          # 2^31/2^47 之上没有条目
awk '/VmPeak|VmSize|VmRSS/' /proc/self/status

# 4. 内存分层与直接映射
grep -E 'MemTotal|LowTotal|HighTotal|DirectMap|Vmalloc' /proc/meminfo
cat /proc/zoneinfo | grep -E 'Node|zone ' | head

# 5. 这台机器有没有 KPTI（以及它的代价）
grep . /sys/devices/system/cpu/vulnerabilities/meltdown
dmesg | grep -iE 'page tables isolation|pti'
grep -o -m1 -E 'pti|nopti' /proc/cpuinfo
```

如果你手上没有 32 位机器，最省事的复现是起一个 32 位发行版 qemu 镜像，
在 guest 里跑第 2 步和第 4 步：`HighTotal` 非零、`cat /proc/self/maps` 顶到 `0xbff…`，
两处都会立刻证实上面的推导。

## 八、结论

- **"1 GB 内核空间全进程共享"是对的**，而且共享得非常彻底：只是 256 个页目录项的指针
  被 `pgd_ctor()` 拷进每个进程，指向的页表页与物理页都是全局唯一的一份。
  它的成本是"一份内核"，不是"每进程 1 GB"。
- 这份共享是性能设计而非内存设计：省掉系统调用的页表切换，让内核能直接碰用户指针。
  KPTI 之后它在 64 位（和 PAE 32 位）上被拆掉，代价是每次进内核一次 CR3 写。
- 后端真正会撞上的三条墙是 **3 GB 虚拟地址 / ~896 MB lowmem / ~128 MB vmalloc**，
  并且三条墙彼此独立：`free` 看着空、`VmSize` 没满、`vmalloc` 已经失败，
  三种事故能在同一台 32 位机器上同时出现。
- 所以 32 位只适合"小、少线程、少 mmap、不算大文件"的场景。要跑 JVM / 多线程
  Ruby / 大 page cache / 高带宽转发，换 64 位是唯一正确解，所有 `sysctl` 调优都是绕路。