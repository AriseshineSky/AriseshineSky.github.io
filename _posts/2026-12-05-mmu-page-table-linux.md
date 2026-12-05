---
title: "页表在 RAM 里，MMU 只负责走：Linux 地址翻译的四个角色"
date: 2026-12-05 09:40:00 -0600
categories: [Linux, Memory]
tags: [linux, memory, mmu, pagetable, tlb, x86, backend]
description: >-
  页表不是 MMU 内部的存储，而是 Linux 在物理内存里分配、初始化的数据结构；MMU 只是在每次
  地址翻译时去走它，TLB 缓存走的结果，CR3 指向当前的根。这篇把四个角色（Linux / MMU / TLB /
  CR3）的分工拆开：x86-64 四级页表的位布局、一个页表项里到底存了什么、pgd 的虚拟地址与 CR3
  的物理地址为什么不能混、一次缺页从 TLB miss 到 iret 的完整路径，以及本机实测的 TLB 覆盖
  范围、缺页次数和 VmPTE 账。
---

> 源码对照本机 `/usr/src/linux618`（**6.18.49**）的头部与 `System.map`；实测环境
> i7-10700 / 4 KB 页 / 48 位虚拟地址 / 内核 `6.18.49-1-MANJARO`。文中命令都能自己跑一遍。

先说最容易搞混的一件事：**页表不在 MMU 里**。MMU 是一块固定的组合逻辑，内部只有 TLB
那点 SRAM（几百到几千项）；页表是 RAM 里以 MB 计的数据结构，由 Linux 分配和填写，MMU 只是
在翻译时按 `CR3` 的指引去**读**它。所以四个角色是：

| 角色 | 在哪 | 干什么 |
| --- | --- | --- |
| 页表 | 物理内存（RAM） | 存虚拟页 → 物理页的映射和权限位 |
| `CR3` | CPU 寄存器 | 指向当前地址空间的顶层页表（存的是**物理地址**） |
| MMU | CPU 内部 | 每次翻译时走页表，做权限检查，置 A/D 位 |
| TLB | MMU/Memory 子系统内的缓存 | 缓存最近的翻译结果，命中就不走页表 |
| Linux 内核 | — | 分配页表页、填表项、回收；**从不参与单次翻译** |

先把结论放前面：

1. **页表在 RAM 里，MMU 每次翻译都要走它**；`TLB` 命中才跳过走表。本机 4 级页表，一次
   TLB miss 最多 4 次额外访存。
2. **`CR3` 存物理地址，`mm_struct.pgd` 存虚拟地址**。内核代码里 `pgd` 是普通指针（走 direct
   map），写 `CR3` 时才用 `__pa()` 换成物理地址。
3. **`pgd` 指向的表项里存的也是物理地址**，源码里一句 `set_pmd(pmd, __pmd(__pa(pte) |
   _PAGE_TABLE))` 就把这个关系写死了。
4. **权限是沿路径按位与出来的**：任何一级 `U/S = 0`，整条映射就对用户态关闭；任何一级
   `RW = 0`，整条链路只读。
5. **缺页不是"内存错误"**，而是"PTE 还没填"——匿名页首次触碰、文件页、COW、换入都走同一条
   `#PF` 路径，补完表项再重试指令。
6. **TLB 覆盖范围决定性能**：本机实测同一 256 MB 工作集，4 KB 粒度随机访问 78 ns/次，
   2 MB 粒度 12 ns/次，差 6.5 倍；而"用大页一定能省页表内存"是错的，见第七节的 `VmPTE` 实测。

## 一、四个角色与一张图

```text
                    CPU 执行 load/store
                            |
                            v
                 +---------------------+
                 |         MMU         |
                 |  +---------------+  |
                 |  |     TLB       |  |   <-- 缓存 VA->PA，命中即返回
                 |  +-------+-------+  |
                 |          | miss     |
                 |          v          |
                 |   硬件 page walk    |
                 +----------+----------+
                            | 读 CR3（物理地址）
                            v
   +----------------------------------------------------+
   |                  物理内存 (RAM)                     |
   |                                                    |
   |   PGD  ---> PUD ---> PMD ---> PTE ---> 数据页       |
   |   (4K)      (4K)     (4K)     (4K)                 |
   |   每级 512 项，每项 8 字节，9 位索引               |
   +----------------------------------------------------+
                            ^
                            | 分配页表页 / 填表项 / 改权限 / 回收
   +----------------------------------------------------+
   |                    Linux 内核                       |
   |   struct mm_struct { ... pgd_t *pgd; ... }        |
   +----------------------------------------------------+
```

Linux 那一侧的工作，落到函数就是这几件：

| 工作 | 位置 | 说明 |
| --- | --- | --- |
| 分配页表页 | `pte_alloc_one()` / `pgd_alloc()` | 从 buddy 拿一页（`pgd` 在 KPTI 下是 8 KB，见第八节） |
| 填表项 | `pmd_populate*()` / `set_pte_at()` | 拼上 `__pa(子表)` 与权限位 |
| 建立映射 | `mmap` → VMA；缺页时 `handle_mm_fault()` | 真正填 PTE 发生在**首次访问**时 |
| 改权限 | `mprotect` / `mmap(PROT_*)` | 改 PTE 的 `RW`/`NX`/`U/S` |
| 回收 | `munmap` → `free_pgtables()` | 连表页一起还回 buddy |
| 切页表根 | 进程切换 → `switch_mm()` → `native_write_cr3()` | 把 `__pa(pgd)` 写进 CR3 |

## 二、页表不是"一张表"，是一棵树

x86-64 的 48 位虚拟地址被切成 5 段（4 级页表 + 页内偏移），每级索引 **9 位**，所以每张表
正好 **512 项 × 8 字节 = 4 KB**——和一页一样大，这不是巧合：

```text
 47      39 38      30 29      21 20      12 11          0
+----------+----------+----------+----------+------------+
|  PGD/PML4|   PUD    |   PMD    |   PTE    | 页内偏移   |
|  9 bit   |  9 bit   |  9 bit   |  9 bit   |   12 bit   |
+----------+----------+----------+----------+------------+
```

| 级别 | 一个表项覆盖 | 本机地址范围 | 说明 |
| --- | --- | --- | --- |
| PGD (PML4) | 512 GB | `0x0000_7fff_ffff_ffff` 以内是用户，以上是内核 | 用户半区 256 项，内核半区 256 项 |
| PUD | 1 GB | — | 置 `PS=1` 就是 1 GB 大页 |
| PMD | 2 MB | — | 置 `PS=1` 就是 2 MB 大页（THP 的经典形态） |
| PTE | 4 KB | — | 叶子表项，指向数据页 |

5 级页表（`la57`）多一级 P4D、虚拟地址 57 位；本机 `lscpu` 报 `48 bits virtual`、`la57` 不在
flags 里，所以还是 4 级。32 位是 2 级（10/10/12），32 位 PAE 是 3 级——这也解释了
[32 位那篇](/posts/linux-32bit-1g-kernel-space/)里 3G/1G 的切法为什么是"页目录第 768 项"。

## 三、一个页表项里到底有什么

x86-64 的表项是 64 位，低位是标志位，高位是物理页帧号（`arch/x86/include/asm/pgtable_types.h`）：

| 位 | 名字 | 含义 |
| --- | --- | --- |
| 0 | `P` present | 1 = 有效；0 = 触发 `#PF`（也可以表示"已换出"） |
| 1 | `RW` | 1 = 可写，0 = 只读 |
| 2 | `U/S` | 1 = 用户态可访问，0 = 仅内核 |
| 3/4 | `PWT`/`PCD` | 写穿 / 禁用缓存（MMIO 常用） |
| 5 | `A` accessed | **MMU 走表时自动置 1** |
| 6 | `D` dirty | **MMU 写入时自动置 1**（页回收靠它） |
| 7 | `PS` page size | 1 = 这是大页（PMD 2 MB / PUD 1 GB） |
| 8 | `G` global | 切 CR3 时不清这个 TLB 项（内核映射用它） |
| 12–51 | 物理页帧号 | 4 KB 对齐，所以低 12 位空出来放标志 |
| 63 | `NX` | 1 = 不可执行（W^X 的基础） |

两个容易忽略的点：

**① 权限是"沿路径与"出来的，不是只看叶子。** 中间表项同样带 `RW`/`U/S`，CPU 走表时会把
沿途的权限一起 AND。这也是为什么源码里构造下一级表指针时用的是：

```c
/* arch/x86/include/asm/pgalloc.h */
static inline void pmd_populate_kernel(struct mm_struct *mm, pmd_t *pmd, pte_t *pte) {
	paravirt_alloc_pte(mm, __pa(pte) >> PAGE_SHIFT);
	set_pmd(pmd, __pmd(__pa(pte) | _PAGE_TABLE));   /* 存的是物理地址 + 权限位 */
}

/* arch/x86/include/asm/pgtable_types.h */
#define _PAGE_TABLE  (__PP | __RW | _USR | ___A | 0 | ___D | 0 | 0 | _ENC)
```

`_PAGE_TABLE` 展开就是 present + 可写 + 用户可访问 + accessed + dirty。**这一行同时证明了
两件事**：表项里存的是物理地址（`__pa(pte)`）；用户态能不能碰这条映射，是由每一级的 `U/S`
共同决定的。

**② `A`/`D` 位是硬件置的。** 内核填表时给 0，之后 MMU 走表时自动置位，页回收算法
（LRU、`/proc/pid/clear_refs`）靠它判断冷热。`/proc/self/pagemap` 就是把这套东西部分暴露给你：

```text
$ ./pm            # 映射 3 页，只碰第一页，然后读 pagemap
页 0: present=1 swapped=0 file=0 softdirty=1 pfn=0
页 1: present=0 swapped=0 file=0 softdirty=1 pfn=0
页 2: present=0 swapped=0 file=0 softdirty=1 pfn=0
```

第 0 页 `present=1`（碰过），1、2 页 `present=0`（`mmap` 了但没碰，PTE 里 `P=0`，所以第一次
访问必缺页）；`pfn=0` 是因为读物理页帧号需要 `CAP_SYS_ADMIN`，非 root 一律清零。

## 四、`pgd` 是虚拟地址，`CR3` 是物理地址

这是原稿里最值得留的一句，源码可以坐实：

```c
/* include/linux/mm_types.h:971，struct mm_struct 里 */
pgd_t * pgd;
```

`pgd` 是内核指针，指向"顶层页表页"的**内核虚拟地址**。而页表页是普通物理页，所以它同时存在于
direct map 里：内核写页表就是普通内存写，`pte_offset_map`、`pmd_offset` 这些宏产出的都是指针。

真正把页表交给硬件时，必须换成物理地址：

```c
/* arch/x86/include/asm/processor.h:250 */
static inline void load_cr3(pgd_t *pgdir)
{
	write_cr3(__sme_pa(pgdir));   /* 参数是 pgd_t *，写进 CR3 的是物理地址 */
}
```

进程切换时 `switch_mm()` 最终走到这里，写进 CR3 的是 `__pa(pgd)`（加上 PCID 位），而不是
`pgd` 本身。`__pa()` 在 `arch/x86/include/asm/page_64.h` 里就是一句减法/加 `phys_base`：

```c
x = y + ((x > y) ? phys_base : (__START_KERNEL_map - PAGE_OFFSET));
```

| | `mm->pgd` | `CR3` |
| --- | --- | --- |
| 类型 | 内核虚拟地址（`pgd_t *`） | 物理地址 + 低 12 位标志 |
| 谁写 | Linux（分配、克隆内核半区） | `switch_mm` 写，CPU 读 |
| 干什么用 | 内核代码遍历/修改页表 | MMU 找顶层页表 |
| 额外位 | 无 | bit 3 `PWT`、bit 4 `PCD`、bit 11:0 `PCID`（`CR4.PCIDE=1` 时） |

为什么要绕这么一圈？因为 **MMU 只认物理地址**（它不经过自己的翻译），而 **内核只想用普通指针
干活**（direct map 让"物理地址"也有一个固定虚拟地址）。两张地址空间各有各的强项，`__pa()` 就是
两者之间那道换算。

## 五、一次缺页：从 TLB miss 到 iret

以 `char *p = mmap(...); p[0] = 1;` 为例，第一次写这一页发生的事：

```text
1. CPU 执行 mov [p], 1
2. MMU 查 TLB：miss
3. 硬件 page walk：PGD → PUD → PMD → PTE
   - 如果某级表页本身不存在，也会 #PF（"页表还没建"）
   - 找到 PTE，P=0  →  #PF（page fault，错误码带 W/R/U/S 位）
4. 内核入口 → do_user_addr_fault()
5. 用 mmap_lock + VMA（maple tree）确认这个地址"合法且允许写"
   - 不在任何 VMA 里 → SIGSEGV（越界访问）
   - VMA 存在但权限不对 → SIGSEGV（写只读段）
6. handle_mm_fault() → __handle_mm_fault() → handle_pte_fault()
7. 具体策略：
   - 匿名页首次触碰 → do_anonymous_page()：分配零页/新页，set_pte_at()
   - 写 COW 页       → do_wp_page()：复制一页，改 PTE 指向新页并恢复可写
   - 文件页          → do_fault()/filemap_fault()：读盘（major fault）或命中 page cache（minor）
   - 换出页          → do_swap_page()：换入后改 PTE
8. iret 回到用户态，重新执行那条 mov —— 这次 TLB/PTE 都有了
```

本机 `System.map` 里这几个符号的地址（可以拿 `perf`/`bpftrace` 对着看）：

| 符号 | 地址 | 阶段 |
| --- | --- | --- |
| `init_top_pgt` | `ffffffff83824000` | 内核顶层页表（所有进程共享的内核半区） |
| `do_user_addr_fault` | `ffffffff81207ed8`（`.cold`） | 用户地址缺页的总入口 |
| `handle_mm_fault` | `ffffffff81697610` | 缺页的公共入口 |
| `__handle_mm_fault` | `ffffffff816966f0` | 走表 + 分派 |
| `do_anonymous_page` | `ffffffff81694180` | 匿名页首次触碰 |
| `do_wp_page` | `ffffffff8168ce70` | 写时复制 |
| `pte_alloc_one` | `ffffffff813387f0` | 分配一页页表页 |

**"minor fault" 与 "major fault" 的区别就在第 7 步**：要不要碰磁盘。匿名页首次触碰只分配
内存，是 minor；文件页要从盘上读，是 major。`ru_minflt`/`ru_majflt` 就是这两个计数器，下面
第六节用它数缺页。

## 六、TLB：缓存的是"翻译"，不是数据

TLB（Translation Lookaside Buffer）缓存的是 `虚拟页号 → 物理页号 + 权限`。它和数据 cache
是两套独立结构：一次 load 可能"数据命中 L1、翻译却 TLB miss"，这时 CPU 要停下来走表——这就是
页表布局会影响性能的原因。

```text
        VA
         |
         v
    +----------+   hit    +---------------------+
    |   TLB    |--------->| 物理地址 + 权限      |
    +----+-----+          +---------------------+
         | miss
         v
   硬件 page walk（4 级 = 最多 4 次额外访存）
         |
         v
   +----------+  命中（页表页在 cache 里）
   |  填充 TLB |
   +----------+
```

三个工程细节：

- **PCID / ASID**：TLB 项带地址空间标签，切 CR3 时不必全刷；本机 flags 有 `pcid`、`invpcid`。
- **global 页（`G` 位）**：内核映射标 global，切地址空间时保留，这也是"内核映射常驻每个进程"
  的性能红利。
- **TLB shootdown**：一个 CPU 改了 PTE，其他 CPU 的 TLB 里可能还是旧的，所以要发 IPI
  （`flush_tlb_mm_range`）让它们刷。这是 `mprotect`/`munmap` 在多核上不便宜的原因。

**TLB 覆盖范围是硬指标。** 本机用随机指针追逐测"触碰 N 个不同页"的每次访问延迟（同一条链，
每个页只碰 8 字节，排除掉大块拷贝的干扰）：

| 触碰页数 | 工作集 | ns/次 |
| --- | --- | --- |
| 256 | 1 MB | 12.2 |
| 1024 | 4 MB | 12.6 |
| 2048 | 8 MB | 14.3 |
| 4096 | 16 MB | 25.7 |
| 16384 | 64 MB | 67.6 |
| 65536 | 256 MB | 81.1 |

拐点在 **2K–4K 页**之间（L2 STLB 的典型容量是 1.5K–2K 项），越过之后每次访问平均多花几十纳秒。
**注意这条曲线混了两个效应**：TLB miss 带来的走表，以及工作集变大后的 cache miss。想单独看
TLB，就把"触碰的页数"换掉、把"工作集"固定：

| 同一 256 MB 工作集 | 需要多少 TLB 项 | ns/次 | minor faults |
| --- | --- | --- | --- |
| 4 KB 粒度 | 65536 | 78.4 | 65536 |
| 2 MB 粒度（大页） | 128 | 12.0 | 128 |

工作集一样、数据 cache 压力一样，只把"翻译粒度"从 4 KB 换成 2 MB，就快了 6.5 倍。这就是
TLB 覆盖范围的威力——也是大页真正值钱的地方（不是"省内存"，见下节）。

## 七、页表的账：VmPTE、共享、KPTI

**页表本身要吃内存**，4 KB 页时大约是映射大小的 **0.2%**：

| 映射 | 触碰后 `VmPTE` | 占映射比例 |
| --- | --- | --- |
| 256 MB | 556 kB | 0.21% |
| 1 GiB | 2096 kB | 0.20% |

算法很直接：1 GiB / 2 MB = 512 个 PTE 页 = 2 MiB，再加 PMD/PUD 那几页。所以"多 mmap 不花钱"
只在**不触碰**时成立（参见
[地址空间笔记](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/06-address-space.md)
里 `mmap` 不分配物理页那一节）。

**大页不一定省页表。** 同一台机器上把 1 GiB 全部触碰，`AnonHugePages` 显示整段都是大页，
但 `VmPTE` 几乎没变（2104 kB 对 2096 kB）：

| 1 GiB 映射 | `AnonHugePages` | `VmPTE` |
| --- | --- | --- |
| `MADV_NOHUGEPAGE` | 0 kB | 2096 kB |
| `MADV_HUGEPAGE` | 1044480 kB | 2104 kB |

原因之一是 6.18 默认开了**多尺寸 THP**（`/sys/kernel/mm/transparent_hugepage/hugepages-8kB … 2048kB`）：
一部分"大页"是 PTE 级映射的 folio，页表页照样要分配。所以别拿"我开了 THP"当"页表变小"的
证据，要看 `VmPTE` 和 `smaps` 里的 `MMUPageSize`。

**内核那半是共享的。** `init_top_pgt` 在所有进程里是同一份，`pgd_alloc()` 只克隆内核半区的
指针——一个进程多出来的页表开销，只和它自己的用户态映射有关。这条在
[32 位那篇](/posts/linux-32bit-1g-kernel-space/)里是"1 GB 全进程共享"，在 64 位只是"上半区
共享"，原理相同。

**KPTI 是两套页表。** 开了 PTI 之后 `pgd` 是 **8 KB**（order-1），高低两半各 4 KB，靠
指针的 bit 12 来回切：

```c
/* arch/x86/include/asm/pgalloc.h */
static inline unsigned int pgd_allocation_order(void) {
	if (cpu_feature_enabled(X86_FEATURE_PTI))
		return 1;          /* 两个 4K 半区：user / kernel */
	return 0;
}
```

这也是"改地址空间就得改 CR3"的最贵版本：每次进内核先切到内核半区，出内核再切回来。

## 八、实测程序

三个数字分别对应"TLB 覆盖范围"、"缺页次数"、"页表开销"，代码都很短。

**① 缺页次数：4 KB 页 vs 大页**

```c
/* 每页写一个字节，用 getrusage 数 minor fault */
size_t total = 256u << 20;
char *p = mmap(NULL, total, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0);
madvise(p, total, thp ? MADV_HUGEPAGE : MADV_NOHUGEPAGE);
long before = minflt();
for (size_t off = 0; off < total; off += 4096) p[off] = 1;
printf("minor faults = %ld\n", minflt() - before);
```

```text
4K页  256 MB: minor faults = 65536      # 256MB / 4KB
THP   256 MB: minor faults = 128        # 256MB / 2MB
4K页 1024 MB: minor faults = 262144
THP  1024 MB: minor faults = 512
```

`mmap` 那一刻什么都没分配，缺页全发生在这条循环里——这就是"按下按钮不花钱，碰了才花钱"。

**② 页表开销**：把上面 `memset` 换成 `memset(p, 1, total)`（整段触碰），再读
`/proc/self/status` 的 `VmPTE`，得到第七节那张表。

**③ TLB 曲线**：`chase.c` 在 N 页之间建一条随机环，然后沿环走
`iters = max(N×8, 4M)` 次，测 `ns/次`：

```c
size_t n = total / slot;                 /* slot = 4096 或 2MB */
char *raw = mmap(NULL, total + slot, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0);
char *base = (char *)(((uintptr_t)raw + slot - 1) & ~(uintptr_t)(slot - 1));  /* 2MB 对齐，THP 才可能生效 */
madvise(base, total, slot > 4096 ? MADV_HUGEPAGE : MADV_NOHUGEPAGE);
/* 随机环：第 i 个槽的开头存下一个槽的偏移 */
for (size_t i = 0; i < n; i++) *(size_t *)(base + idx[i]*slot) = idx[(i+1)%n]*slot;
volatile size_t off = 0;
for (size_t i = 0; i < iters; i++) off = *(size_t *)(base + off);   /* 每次都依赖上一次 */
```

指针追逐的每一步都依赖上一步的地址，CPU 没法并行掩盖延迟，所以量到的就是"翻译 + 访问"的
真实串行代价。

另外两个常用观测点：`/proc/<pid>/smaps` 的 `MMUPageSize`（这一段的映射粒度是 4 KB 还是 2 MB）
和 `/proc/<pid>/pagemap`（哪些页 present）。它们把"页表里有什么"部分暴露给了用户态。

## 九、动手实验：把本机的页表翻出来

四层，按“能看到什么”排列。代码在仓库的 [`tools/pagetable-lab/`](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/tools/pagetable-lab)：
一个 `pagelab.c`（四个子命令）、一个 `decode_entry.py`（解码表项）、一个 `run.sh`（无 root 全套）。

| 层 | 需要 root | 能看到什么 | 入口 |
| --- | --- | --- | --- |
| L0 推论层 | 否 | 哪些页 present、soft-dirty、映射粒度、页表占用 | `/proc/pid/pagemap`、`smaps`、`VmPTE` |
| L1 PFN 层 | 是 | 数据页的真实物理页帧号 | `sudo ./pagelab` |
| L2 表项层 | 是 | 内核半区的**真实表项**（1 GB 大页、NX/RW） | `/proc/kcore` + `gdb` |
| L3 全链层 | 是 | 自己进程的 PGD→PUD→PMD→PTE 整条链 | `drgn`（可选） |

### E1 哪些页真的 present（无需 root）

```c
/* 映射 8 页，只碰前 3 页，然后逐页读 pagemap */
char *base = mmap(NULL, 8*4096, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0);
for (int i = 0; i < 3; i++) base[i*4096] = 1;
```

```text
$ ./pagelab present 8 3
页  虚拟地址       present  swapped  file    softdirty pfn
0    0x7f7583917000     1        0        0       1         0
1    0x7f7583918000     1        0        0       1         0
2    0x7f7583919000     1        0        0       1         0
3    0x7f758391a000     0        0        0       1         0
……
present 页数 3 / 8；VmPTE=44 kB，VmRSS=2036 kB
```

**这证明了什么**：`mmap` 只建 VMA，后 5 页的 PTE 里 `P=0`，所以第一次访问必缺页；
`VmPTE` 是页表页的账（本机 1 GiB 映射 ≈ 2 MiB 页表）。**这里的 `pfn` 恒为 0**，是内核从
4.0 起对非特权进程的屏蔽（防 Rowhammer / 信息泄露），不是你的机器有问题。

### E2 换成 root，PFN 就出来了

```text
$ sudo ./pagelab present 8 3
0    0x7f7583917000     1        0        0       1         1a3c2
```

物理地址 = `pfn << 12` + 页内偏移，于是“虚拟地址 0x7f7583917abc” ↔ “物理地址 0x1a3c2abc”
这一对就齐了——这就是 MMU 做的换算，只不过你是从侧面看到的。

### E3 缺页次数与页表开销（无需 root）

```text
$ ./pagelab thp 256
4K页  256 MB: minor faults=65536    VmPTE=  560 kB  AnonHugePages=0 kB
大页  256 MB: minor faults=128      VmPTE=  560 kB  AnonHugePages=262144 kB
```

**两个结论**：缺页次数差 512 倍（4 KB 一页 vs 2 MB 一页）；但 `VmPTE` 一点没省——因为
6.18 默认开着多尺寸 THP，2 MB folio 由 PTE 级映射，页表页照样要分配（第七节）。
“大页省页表”这个直觉在这里被实测推翻了。

### E4 系统级页表账（无需 root）

```bash
sum=0; for f in /proc/[0-9]*/status; do
  v=$(awk '/^VmPTE:/{print $2}' "$f" 2>/dev/null); [ -n "$v" ] && sum=$((sum+v))
done
echo "sum(VmPTE)=$sum kB"; grep ^PageTables /proc/meminfo
```

```text
sum(VmPTE)  =   128792 kB
PageTables  =   133180 kB
差額       =     4388 kB     # 内核线程 / init_mm 的页表，不属于任何进程的 mm
```

两个数应当接近；差额就是“没有用户 `mm` 的那些页表”。这也解释了为何 `free` 看不到它们：
页表算在内核内存里，不在进程的 RSS 里。

### E5 读一个真实的页表项（root）

页表页的物理地址只有 MMU 和内核知道，用户态最省事的入口是 `/proc/kcore`（内核把内核虚拟地址
导出成一个 ELF core，root 能直接读）：

```bash
sudo grep -E " (init_top_pgt|page_offset_base)$" /proc/kallsyms
sudo gdb -q -batch -ex 'x/8gx 0xffffffff83824000' /proc/kcore    # 换成上一步的地址
./decode_entry.py 0x...                                          # 解码读到的值
```

一个表项长这样（下面两个都是**示例值**，用来看格式）：

```text
$ ./decode_entry.py 0x0000000004000063      # 中间级：指向下一张表
raw = 0x0000000004000063
标志: P RW A D
PFN = 0x4000   物理地址 = 0x4000000
PS=0：指向下一级页表页（表页本身的物理地址就是上面的 PFN）

$ ./decode_entry.py 0x8000000004000183      # 叶子：1 GB 大页
raw = 0x8000000004000183
标志: P RW PS G NX
PFN = 0x4000   物理地址 = 0x4000000
PS=1：这是叶子大页（PMD 级 = 2 MB，PUD 级 = 1 GB）
```

**这两个值把第四节那句话钉死了**：表项里存的是物理地址（PFN），不是虚拟地址；`PS` 决定
“继续走”还是“到此为止”；`G`/`NX` 就是内核映射常驻 TLB、`W^X` 的实现位。

注意：KASLR 开着时只有 `/proc/kallsyms`（root）的地址能直接用；`CONFIG_X86_PTDUMP_DEBUGFS`
打开的内核还会提供人类可读的 `/sys/kernel/debug/kernel_page_tables`（整棵内核页表 dump），
但**本机 6.18 只开了 `CONFIG_PTDUMP`，没有这个文件**；lockdown 开启时 `/proc/kcore` 也读不了。

### E6 走完自己进程的四级页表（root + drgn，可选）

MMU 每次 TLB miss 做的事，Python 也能做——用 `drgn` 连上活内核，拿到目标进程的 `mm->pgd`，
然后每级取 9 位索引、按 `PFN << 12` 跳下一张表：

```python
import drgn
from drgn.helpers.linux.sched import for_each_task

prog  = drgn.program_from_kernel()          # 需要 root
base  = prog["page_offset_base"].value_()   # direct map 基址
pgd_va = next(t for t in for_each_task(prog) if t.pid.value_() == PID).mm.pgd.value_()

def rd(pa): return int.from_bytes(prog.read(base + pa, 8), "little")

def walk(va):
    pa = pgd_va - base                      # __pa(pgd)
    for shift in (39, 30, 21, 12):
        e = rd(pa + ((va >> shift) & 0x1ff) * 8)
        if not e & 1:            return f"shift {shift}: P=0"
        if e & 0x80:             return f"shift {shift}: 大页 PFN={e>>12 & 0xffffffffff:#x}"
        pa = e & ((1 << 52) - 1) & ~0xfff
    return f"4 KB 页 PFN={pa >> 12:#x}"
```

跑通这个之后，“页表是一棵树、每级 512 项、表项存下一级的物理地址”就不再是背下来的句子了。

### 实验里容易踩的坑

1. **`pfn` 恒为 0**：确认是 root 且 `capsh --print` 有 `cap_sys_admin`，不是机器坏了。
2. **`MMUPageSize=4 kB` 但 `AnonHugePages` 非零**：这不是矛盾，是 mTHP 的 PTE 级映射。
3. **`VmPTE` 与 `PageTables` 对不上**：前者只统计有 `mm` 的进程。
4. **pagemap 的 bit ≠ PTE 的 bit**：内核导出的观测格式不含 `RW`/`US`/`NX`，想看那些位只能上 L2。

## 十、常见误解清单

1. **"页表在 MMU 里"** —— 不在。MMU 只有 TLB 那点 SRAM；页表在 RAM，进程切换后 MMU 按新
   `CR3` 去读。
2. **"`pgd` 就是 `CR3` 的值"** —— 一个是内核虚拟地址，一个是物理地址 + 标志位，中间差一个
   `__pa()`。
3. **"页表项存的是虚拟地址"** —— 存物理页帧号；虚拟地址只在索引的时候用。
4. **"缺页是出错了"** —— 是正常流程。匿名页首次触碰、COW、文件页、换入都会走 `#PF`。
5. **"`U/S` 位只在叶子表项上看"** —— 沿途各级都要满足，任何一级 `U/S=0` 就整条链关闭。
6. **"`mmap` 完就占了内存"** —— 只建 VMA，PTE 还是空的，碰了才分配（见 `pagemap` 那三个页）。
7. **"开了大页页表一定变小"** —— 6.18 的 mTHP 下不一定，用 `VmPTE` 实测。
8. **"`execve` 会重建整张地址空间"** —— 换的只是用户态那半（新 ELF、新栈）；内核半区在所有
   进程里始终是同一份 `init_top_pgt`，从来没有被重建过。

## 十一、观察清单

```bash
# 1. 位宽、页大小、支持的页表级别
lscpu | grep -Ei "address sizes|model name"
getconf PAGESIZE
grep -o -m1 -E 'la57|pcid|invpcid|pdpe1gb' /proc/cpuinfo

# 2. 当前进程的映射粒度与页表开销
grep -E "VmPTE|VmHWM" /proc/self/status
grep -E "MMUPageSize|AnonHugePages" /proc/self/smaps | sort | uniq -c

# 3. 哪些页真的 present（PFN 需要 root）
head -c 64 /proc/self/pagemap | xxd | head -4

# 4. 大页的形态：2MB THP 与多尺寸 mTHP
cat /sys/kernel/mm/transparent_hugepage/enabled
ls /sys/kernel/mm/transparent_hugepage/ | grep hugepages-

# 5. 缺页计数（进程退出后看，或程序里 getrusage(RUSAGE_SELF)）
/usr/bin/time -v ./your_program 2>&1 | grep -E "Minor|Major"

# 6. KPTI：pgd 是 8 KB（两个 4K 半区）还是 4 KB
cat /sys/devices/system/cpu/vulnerabilities/meltdown
sudo cat /sys/kernel/debug/x86/pti_enabled

# 7. 内核符号（本机 6.18.49）
grep -E " (init_top_pgt|handle_mm_fault|do_anonymous_page|do_wp_page)$" /boot/System.map-$(uname -r)
```

## 十二、结论

- **分工是清楚的**：Linux 写规则（分配页表、填表项、设权限、回收），MMU 执行规则（走表、查
  权限、置 A/D），TLB 缓存规则的结果，`CR3` 只是"当前用哪棵树"的指针。
- **指针和物理地址是两套表示**：`mm->pgd` 是内核虚拟地址，`CR3` 和每个表项里是物理地址，
  `__pa()`/`__va()` 负责换算；页表页本身也是被 direct map 映射的普通内存。
- **一次缺页的成本是可测的**：`ru_minflt` 数次数，`VmPTE` 数页表开销，指针追逐量 TLB 代价。
  这三条曲线比任何"内存管理很复杂"的描述都更能指导调优。
- **优化顺序**：先让访问局部性好（少 TLB miss），再考虑大页（扩大 TLB 覆盖），最后才看页表
  内存本身——后者通常只有 0.2%，除非你在跑几万个进程。
- **页表是可观测的**：`pagemap` 看 present、`smaps` 看粒度、`VmPTE` 看开销、`/proc/kcore`
  看真实表项。从“推论”到“证据”一共四步，见第九节的实验。

相关：[32 位 Linux 的 1 GB 内核空间](/posts/linux-32bit-1g-kernel-space/) ·
[jyy OS 笔记 06：进程的地址空间](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/06-address-space.md)（§4 讲内核为什么常驻高半区）