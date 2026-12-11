# 09 · 虚拟内存：地址空间、页表与 malloc

**一句话：** 地址空间是幻觉——CPU 发出虚拟地址，MMU 查页表翻译成物理地址；虚拟内存同时是磁盘的缓存、内存管理的工具和隔离保护的手段，`malloc` 则在这套机制之上的堆里切块。

> 教材：CS:APP3e 第 9 章 Virtual Memory（9.1–9.12）
> 讲义：[`17-vm-concepts.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/17-vm-concepts.pdf)（第 17 讲，2015-10-27，9.1–9.6）、[`18-vm-systems.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/18-vm-systems.pdf)（第 18 讲，2015-10-29，9.7–9.8 与端到端算例）、[`19-malloc-basic.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/19-malloc-basic.pdf)（第 19 讲，2015-11-03，9.9 基础与隐式空闲链表）、[`20-malloc-advanced.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/20-malloc-advanced.pdf)（第 20 讲，2015-11-05，9.9–9.11）
> 视频：[15-213 Fall 2015 录像](https://scs.hosted.panopto.com/Panopto/Pages/Sessions/List.aspx#folderID=%22b96d90ae-9871-4fae-91e2-b1627b43e25e%22)
> 专栏：[CS:APP 双语笔记](/learning/csapp/)
> LAB：[Malloc Lab](https://csapp.cs.cmu.edu/3e/malloclab.pdf)

## TL;DR

- VM 是磁盘的 DRAM 缓存：页通常 4 KB、全相联、写回，替换靠内核软件；缺页是 `fault`，处理完**重执行**引发指令（按需调页）
- PTE 带 SUP/READ/WRITE/EXEC 权限位，MMU 每次访问都检查；内核不能直接解引用用户指针（教材 9.5）
- TLB 是 PTE 的缓存，VPN 切成 TLBT+TLBI；48 位地址单级页表要 512 GB（2^39 B），多级只为已映射区间建表
- Core i7/Linux：4 级页表，48 位 VA = 9×4 位 VPN + 12 位 VPO，CR3 指向 PGD；Linux 用 `vm_area_struct`（`vm_start`/`vm_end`/`vm_prot`/`vm_flags`）管理区域
- `fork` 靠私有写时复制（COW）映射：两边页表标只读，写故障时才复制页；`execve` 重建映射；`mmap` 做用户级映射
- 分配器：8 字节块头保 payload 对齐，边界标签使四种合并 O(1)；Malloc Lab 按吞吐 + 利用率加权打分（`P = 0.6U + 0.4·min(1, T/Tlibc)`）

<details markdown="1">
<summary>English</summary>

- VM is a DRAM cache for disk: pages are typically 4 KB, fully associative, write-back, with replacement in kernel software; a page fault is a `fault` — after handling, the faulting instruction is **re-executed** (demand paging)
- PTEs carry SUP/READ/WRITE/EXEC permission bits checked by the MMU on every access; the kernel must not dereference user pointers directly (textbook 9.5)
- The TLB caches PTEs; the VPN splits into TLBT+TLBI; a single-level page table for 48-bit addresses would need 512 GB (2^39 B), so multi-level builds only the mapped ranges
- Core i7/Linux: 4-level page tables, 48-bit VA = 9×4 VPN bits + 12 VPO bits, CR3 points at the PGD; Linux manages areas with `vm_area_struct` (`vm_start`/`vm_end`/`vm_prot`/`vm_flags`)
- `fork` relies on private copy-on-write (COW) mappings: both page tables are marked read-only and a page is copied only on a write fault; `execve` rebuilds the mappings; `mmap` does user-level mapping
- Allocators: an 8-byte header keeps the payload aligned, and boundary tags make all four coalescing cases O(1); Malloc Lab scores a weighted mix of throughput and utilization (`P = 0.6U + 0.4·min(1, T/Tlibc)`)

</details>

## 1. 物理/虚拟寻址与地址空间（9.1–9.2）

物理寻址把 CPU 地址直送主存，只用于嵌入式微控制器等简单系统。现代系统用虚拟寻址：CPU 发出虚拟地址（VA），MMU 查页表翻译成物理地址（PA）。地址空间是连续非负整数集合：虚拟 N = 2^n 个、物理 M = 2^m 个。每进程一份页表，同一 VA 在不同进程指向不同物理页——私有地址空间由此而来。

<details markdown="1">
<summary>English</summary>

Physical addressing sends the CPU's address straight to main memory; only simple systems like embedded microcontrollers use it. Modern systems use virtual addressing: the CPU emits a virtual address (VA) and the MMU translates it to a physical address (PA) via the page table. An address space is a set of contiguous nonnegative integers: N = 2^n virtual, M = 2^m physical. Each process has its own page table, so the same VA maps to different physical pages in different processes — hence the private address space.

</details>

## 2. VM 作为缓存工具（9.3）

概念上 VM 是磁盘上 N 字节的数组，DRAM 是其缓存，块叫**页**（P = 2^p，通常 4 KB）。失效代价巨大（讲义：磁盘约比 DRAM 慢 10,000 倍），组织与 L1 相反：页大、**全相联**、替换用软件（内核）实现、写回。页表是每进程的内核数据结构，PTE 把 VP 映射到 PP 或磁盘地址，有效位标记是否在内存。缺页触发异常：处理程序选牺牲页（脏则先写回）、换入新页、更新 PTE，再**重执行**那条指令——这就是按需调页；新页首触才分配物理页。

VM 高效全靠局部性：程序任一时刻只访问活跃页集合（**工作集**）。工作集装得下内存，冷失效后性能就好；所有进程工作集之和超过内存就**抖动**（thrashing）。教材 9.3.6 的量级论证：每 1000 页缺 1 页，4 KB 页装 1024 个 4 字节字，每次字引用的缺页率仅 1/1,024,000；10 ms 缺页代价摊薄 ≈ 9.8 ns/次，吞吐损失约 4%，而非直觉的 10,000 倍。

<details markdown="1">
<summary>English</summary>

Conceptually VM is an array of N bytes on disk and DRAM is its cache; the blocks are **pages** (P = 2^p, usually 4 KB). The miss penalty is enormous (lecture: disk is about 10,000× slower than DRAM), so the organization is the opposite of an L1: large pages, **fully associative**, replacement done in kernel software, write-back. The page table is a per-process kernel data structure; PTEs map each VP to a PP or a disk address, with a valid bit for presence. A page fault raises an exception: the handler picks a victim (writing it back first if dirty), pages in the new page, updates the PTE, and **re-executes** the faulting instruction — that is demand paging; new pages get frames only on first touch.

VM works only because of locality: a program references its active page set, the **working set**. If it fits in memory, performance is good after the cold misses; if the sum of all working sets exceeds memory, the system **thrashes**. The textbook's magnitude argument (9.3.6): missing 1 page in 1000, with 1024 4-byte words per 4 KB page, means a fault rate of only 1/1,024,000 per word reference; a 10 ms fault amortizes to ≈ 9.8 ns per reference, costing about 4% of throughput — not the 10,000× one might fear.

</details>

## 3. 内存管理与保护（9.4–9.5）

管理上，VM 给每个进程同样的线性地址空间：代码/数据/堆从固定地址开始，简化链接与加载（`execve` 建无效 PTE，按需换入）；任何 VP 可映射任何 PP，简化分配；不同进程的 VP 映射同一 PP 即共享（如库代码）。保护上，PTE 加 SUP/READ/WRITE/EXEC 位，MMU 每次访问都查：用户态碰 SUP 页、写只读页、执行不可执行页都触发一般保护故障（`SIGSEGV`）。教材 9.5 强调：内核不能直接解引用用户指针——恶意指针可指向内核内存，直接读写等于替用户改内核数据；必须用专门拷贝例程先验证。

<details markdown="1">
<summary>English</summary>

For management, VM gives every process the same uniform linear address space: code/data/heap start at fixed addresses, simplifying linking and loading (`execve` creates invalid PTEs, paged in on demand); any VP can map to any PP, simplifying allocation; mapping different processes' VPs to the same PP implements sharing (e.g., library code). For protection, PTEs add SUP/READ/WRITE/EXEC bits checked on every access: user-mode access to a SUP page, writing a read-only page, or executing a non-executable page raises a general protection fault (`SIGSEGV`). Textbook 9.5 stresses: the kernel must never dereference a user pointer directly — a malicious pointer can aim at kernel memory, and a direct read/write would modify kernel data on the user's behalf; dedicated copy routines must validate it first.

</details>

## 4. 地址翻译：TLB、多级页表与端到端算例（9.6）

VA = VPN | VPO，PA = PPN | PPO，PPO = VPO。页表基址寄存器 PTBR 指向当前页表，VPN 作下标取 PTE：有效位 1 则 PPN 拼 VPO 得 PA，为 0 则缺页。PTE 还带读/写/执行/用户/脏/访问位（脏/访问位 MMU 置位、软件清零）。

**TLB（快表）**是 MMU 里缓存 PTE 的小型组相联缓存：VPN 切成 TLBT（标记）+ TLBI（索引），命中省掉取 PTE 的访存，未命中才走页表。

**多级页表**：4 KB 页、48 位地址、8 字节 PTE 的单级表要 2^48 × 2^-12 × 2^3 = 2^39 B = **512 GB**。多级只为已映射区间建表：32 位地址、4 KB 页、4 字节 PTE，单级要 4 MB；两级一级表 4 KB，若只映射代码/数据 2K 页加栈 1 页（VP 9215），只需 3 个有效一级项（0、1、8），共 4 KB + 3×4 KB = 16 KB，为单级 1/256。

**端到端算例**（讲义 18）：14 位 VA、12 位 PA、页 64 B（p=6）；TLB 16 项 4 路 → 4 组，TLBI 2 位、TLBT 6 位；缓存 16 行 × 4 B 直接映射 → CO 2 位、CI 4 位、CT 6 位。

VA `0x03D4` = `00 0011 1101 0100`（14 位）：

| 步骤 | 字段 | 值 | 位数核对 |
| --- | --- | --- | --- |
| 切 VA | VPN / VPO | 0x0F / 0x14 | 8 + 6 = 14 |
| 切 VPN | TLBT / TLBI | 0x03 / 0x3 | 6 + 2 = 8 = VPN |
| 查 TLB | 组 3 标记 03 | 命中，PPN = 0x0D | 无缺页 |
| 拼 PA | PPN×64 + VPO | 0x0D×64 + 0x14 = 0x354 | PPN 6 + PPO 6 = 12 |
| 切 PA | CT / CI / CO | 0x0D / 0x5 / 0x0 | 6 + 4 + 2 = 12 |
| 查缓存 | 行 5 标记 0D | 命中，偏移 0 → 字节 0x36 | — |

VA `0x0020`：VPN 0x00、VPO 0x20，TLBI 0、TLBT 0；组 0 无有效标记 00 → **TLB 未命中**；页表 VPN 00 → PPN 0x28 有效，无缺页；PA = 0x28×64 + 0x20 = 0xA20；CT 0x28、CI 8、CO 0；行 8 标记是 0x24 → **缓存未命中**，从内存取。

**Core i7 位宽**（讲义 18：4 级页表，L1 d-TLB 16 组 4 路，L1 d-cache 32 KB 8 路 64 B 行 = 64 组）：

| 字段 | 位数 | 说明 |
| --- | --- | --- |
| 规范扩展 | 16 | 63–48 位是第 47 位的符号扩展 |
| VPN1–VPN4 | 9×4 = 36 | 四级页表下标 |
| VPO | 12 | 4 KB 页内偏移 |
| TLBT / TLBI | 32 / 4 | 32 + 4 = 36 = VPN |
| PPN / PPO | 40 / 12 | 物理地址 52 位 |
| CT / CI / CO | 40 / 6 / 6 | 40 + 6 + 6 = 52 = PA |

完整 64 位 VA：16 + 36 + 12 = **64**；TLB 视角 32 + 4 + 12 = 48；物理侧 40 + 12 = 52，与缓存切法一致。

<details markdown="1">
<summary>English</summary>

VA = VPN | VPO, PA = PPN | PPO, PPO = VPO. The page table base register PTBR points at the current page table; the VPN indexes a PTE: valid 1 gives PA = PPN concatenated with VPO, valid 0 means a page fault. PTEs also carry read/write/exec/user/dirty/accessed bits (dirty/accessed set by the MMU, cleared by software).

The **TLB** is a small set-associative cache of PTEs inside the MMU: the VPN splits into TLBT (tag) + TLBI (index); a hit eliminates the PTE memory access, only a miss walks the page table.

**Multi-level page tables**: with 4 KB pages, 48-bit addresses and 8-byte PTEs, a single-level table needs 2^48 × 2^-12 × 2^3 = 2^39 B = **512 GB**. Multi-level builds only for mapped ranges: 32-bit addresses, 4 KB pages, 4-byte PTEs, single-level needs 4 MB; two-level with a 4 KB level-1 table, if only 2K code/data pages plus one stack page (VP 9215) are mapped, just 3 valid level-1 entries (0, 1, 8) — 4 KB + 3×4 KB = 16 KB, 1/256 of single-level.

**End-to-end example** (lecture 18): 14-bit VA, 12-bit PA, 64 B pages (p=6); TLB 16 entries 4-way → 4 sets, TLBI 2 bits, TLBT 6 bits; cache 16 lines × 4 B direct-mapped → CO 2 bits, CI 4 bits, CT 6 bits.

VA `0x03D4` = `00 0011 1101 0100` (14 bits):

| Step | Field | Value | Bit-count check |
| --- | --- | --- | --- |
| Split VA | VPN / VPO | 0x0F / 0x14 | 8 + 6 = 14 |
| Split VPN | TLBT / TLBI | 0x03 / 0x3 | 6 + 2 = 8 = VPN |
| TLB lookup | set 3, tag 03 | hit, PPN = 0x0D | no page fault |
| Form PA | PPN×64 + VPO | 0x0D×64 + 0x14 = 0x354 | PPN 6 + PPO 6 = 12 |
| Split PA | CT / CI / CO | 0x0D / 0x5 / 0x0 | 6 + 4 + 2 = 12 |
| Cache lookup | line 5, tag 0D | hit, offset 0 → byte 0x36 | — |

VA `0x0020`: VPN 0x00, VPO 0x20, TLBI 0, TLBT 0; set 0 has no valid tag 00 → **TLB miss**; page table VPN 00 → PPN 0x28, valid, no page fault; PA = 0x28×64 + 0x20 = 0xA20; CT 0x28, CI 8, CO 0; line 8 holds tag 0x24 → **cache miss**, fetch from memory.

**Core i7 bit widths** (lecture 18: 4-level tables, L1 d-TLB 16 sets 4-way, L1 d-cache 32 KB 8-way 64 B lines = 64 sets):

| Field | Bits | Meaning |
| --- | --- | --- |
| Canonical extension | 16 | bits 63–48 sign-extend bit 47 |
| VPN1–VPN4 | 9×4 = 36 | four page-table indexes |
| VPO | 12 | 4 KB page offset |
| TLBT / TLBI | 32 / 4 | 32 + 4 = 36 = VPN |
| PPN / PPO | 40 / 12 | 52-bit physical address |
| CT / CI / CO | 40 / 6 / 6 | 40 + 6 + 6 = 52 = PA |

The full 64-bit VA: 16 + 36 + 12 = **64**; the TLB view is 32 + 4 + 12 = 48; the physical side is 40 + 12 = 52, matching the cache split.

</details>

## 5. Core i7/Linux 案例与内存映射（9.7–9.8）

Core i7 用 4 级页表：CR3 → 页全局目录（PGD）→ 上级目录 → 中间目录 → 页表，每级 512 项（9 位），分别覆盖 512 GB / 1 GB / 2 MB / 4 KB。PTE 关键位：P、R/W、U/S、A、D（仅末级）、XD（禁执行）；物理基址占高 40 位，强制 4 KB 对齐。Linux 用区域管理地址空间：`task_struct.mm` → `mm_struct`（`pgd`、`mmap` 区域链表），每个 `vm_area_struct` 记 `vm_start`/`vm_end`/`vm_prot`（权限）/`vm_flags`（共享或私有）/`vm_next`。缺页三种：不在任何区域 → 段错误；违反权限（如写只读页）→ 段错误；正常 → 换入。

区域靠**内存映射**关联磁盘对象：文件-backed 区域初值来自文件，匿名区域首缺页给全零页（demand-zero）。共享对象让多进程映射同一物理页（VA 可不同）。`fork` 复制 mm_struct/区域/页表，两边页标只读、区域标私有 COW，写故障时才复制页再重执行。`execve` 释放旧区域建新映射：`.text`/`.data` 私有文件-backed，`.bss`/堆/栈 demand-zero，共享库共享。用户级映射用 `mmap`：

```c
/* mmapcopy.c（讲义 18 代码包 18-vm-systems.tar）：把文件映射后直接写出，
 * 数据不经过用户态缓冲区拷贝。编译：gcc -Og -o mmapcopy mmapcopy.c csapp.c */
#include "csapp.h"

void mmapcopy(int fd, int size)
{
    char *bufp;
    bufp = Mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    Write(1, bufp, size);
    return;
}

int main(int argc, char **argv)
{
    struct stat stat;
    int fd;
    if (argc != 2) {
        printf("usage: %s <filename>\n", argv[0]);
        exit(0);
    }
    fd = Open(argv[1], O_RDONLY, 0);
    Fstat(fd, &stat);
    mmapcopy(fd, stat.st_size);
    exit(0);
}
```

按需调页可直接观测（GCC 16.2.1 实测）：映射 16 页匿名内存逐页首触，`getrusage` 数 minor fault：

```c
/* faultdemo.c — gcc -Og -o faultdemo faultdemo.c && ./faultdemo */
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/resource.h>

static long minflt(void) {
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    return ru.ru_minflt;
}

int main(void) {
    size_t len = 16 * 4096;              /* 16 pages */
    long before, after;
    char *p = mmap(NULL, len, PROT_READ|PROT_WRITE,
                   MAP_PRIVATE|MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) { perror("mmap"); exit(1); }
    before = minflt();
    for (size_t i = 0; i < len; i += 4096)
        p[i] = 1;                        /* first touch: demand-zero fault */
    after = minflt();
    printf("minor faults: %ld (pages touched: 16)\n", after - before);
    munmap(p, len);
    return 0;
}
/* 实测输出：minor faults: 16 (pages touched: 16) */
```

<details markdown="1">
<summary>English</summary>

The Core i7 uses 4-level page tables: CR3 → page global directory (PGD) → upper directory → middle directory → page table, 512 entries (9 bits) per level, covering 512 GB / 1 GB / 2 MB / 4 KB. Key PTE bits: P, R/W, U/S, A, D (last level only), XD (execute-disable); the physical base occupies the top 40 bits, forcing 4 KB alignment. Linux manages the address space as areas: `task_struct.mm` → `mm_struct` (`pgd`, `mmap` area list), each `vm_area_struct` recording `vm_start`/`vm_end`/`vm_prot` (permissions)/`vm_flags` (shared or private)/`vm_next`. Three fault cases: in no area → segmentation fault; permission violation (e.g., writing a read-only page) → segmentation fault; normal → page in.

Areas associate with disk objects via **memory mapping**: file-backed areas get initial contents from the file; anonymous areas get a zero page on first fault (demand-zero). Shared objects let processes map the same physical page (VAs may differ). `fork` copies the mm_struct/areas/page tables, marks both sides' pages read-only and areas private COW, copying a page only on a write fault, then re-executing. `execve` frees old areas and builds new mappings: `.text`/`.data` private file-backed, `.bss`/heap/stack demand-zero, shared libraries shared. User-level mapping uses `mmap`:

```c
/* mmapcopy.c（讲义 18 代码包 18-vm-systems.tar）：把文件映射后直接写出，
 * 数据不经过用户态缓冲区拷贝。编译：gcc -Og -o mmapcopy mmapcopy.c csapp.c */
#include "csapp.h"

void mmapcopy(int fd, int size)
{
    char *bufp;
    bufp = Mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    Write(1, bufp, size);
    return;
}

int main(int argc, char **argv)
{
    struct stat stat;
    int fd;
    if (argc != 2) {
        printf("usage: %s <filename>\n", argv[0]);
        exit(0);
    }
    fd = Open(argv[1], O_RDONLY, 0);
    Fstat(fd, &stat);
    mmapcopy(fd, stat.st_size);
    exit(0);
}
```

Demand paging is directly observable (GCC 16.2.1, measured): map 16 anonymous pages, touch each once, count minor faults with `getrusage`:

```c
/* faultdemo.c — gcc -Og -o faultdemo faultdemo.c && ./faultdemo */
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/resource.h>

static long minflt(void) {
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    return ru.ru_minflt;
}

int main(void) {
    size_t len = 16 * 4096;              /* 16 pages */
    long before, after;
    char *p = mmap(NULL, len, PROT_READ|PROT_WRITE,
                   MAP_PRIVATE|MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) { perror("mmap"); exit(1); }
    before = minflt();
    for (size_t i = 0; i < len; i += 4096)
        p[i] = 1;                        /* first touch: demand-zero fault */
    after = minflt();
    printf("minor faults: %ld (pages touched: 16)\n", after - before);
    munmap(p, len);
    return 0;
}
/* 实测输出：minor faults: 16 (pages touched: 16) */
```

</details>

## 6. 动态内存分配（9.9）

堆是 `brk` 之上的运行时区域。显式分配器（`malloc`/`free`）由应用释放，隐式分配器（GC）自动回收。`malloc(size)` 返回至少 size 字节、8（x86）或 16（x86-64）字节对齐的块，size==0 返回 NULL；`free(p)` 的 p 必须来自 malloc/realloc；calloc 清零、realloc 改大小、sbrk 伸缩堆。需要动态分配是因为大小运行时才知道。约束（讲义 19）：请求任意、立即响应、只从空闲内存放块、满足对齐、**不能移动已分配块**。目标冲突：吞吐 vs 峰值利用率 Uk = max(Pi)/Hk。**内部碎片**：块比 payload 大（依赖历史，易测）；**外部碎片**：总量够但无单个大块（依赖未来，难测）。

隐式空闲链表：头字存大小，对齐后恒 0 的最低位存已分配标志；块尾复制头字（**边界标签**），向前合并 O(1)。头为何 8 字节：4 字节头让 payload 落在起点 +4，只有 4 字节对齐；填成 8 字节（DSIZE）payload 才 8 字节对齐——Malloc Lab 要求 8，glibc 在 x86-64 保证 16。放置：first fit 从头找（线性，头部留碎屑）；next fit 从上次处找（更快，碎片更差）；best fit 找最贴合（利用率好，更慢）。剩余 ≥ 最小块才分裂。合并分四种情形：

| 情形 | 前块 | 后块 | 动作 |
| --- | --- | --- | --- |
| 1 | 已分配 | 已分配 | 只清当前块标志 |
| 2 | 已分配 | 空闲 | 与后块合并（n+m2） |
| 3 | 空闲 | 已分配 | 与前块合并（n+m1） |
| 4 | 空闲 | 空闲 | 三块合一（n+m1+m2） |

可跑骨架（教材 9.9.12 简化：8 字节头 + 4 字节尾，已分配块也留尾；GCC 16.2.1 `-Og`/`-O2` 与 ASan/UBSan 实测通过）：

```c
/* implicit.c — gcc -Og -o implicit implicit.c testimpl.c（测试驱动见正文说明） */
#include <stdio.h>
#include <string.h>

#define WSIZE 4
#define DSIZE 8
#define HEAPSIZE (1<<20)
#define PACK(size, a) ((size) | (a))
#define GET(p)    (*(unsigned int *)(p))
#define PUT(p, v) (*(unsigned int *)(p) = (v))
#define HDR(bp)   ((char *)(bp) - WSIZE)          /* size|a 字 */
#define SIZE(bp)  (GET(HDR(bp)) & ~0x7)
#define ALLOC(bp) (GET(HDR(bp)) & 0x1)
#define FTR(bp)   ((char *)(bp) + SIZE(bp) - DSIZE - WSIZE)
#define NEXT(bp)  ((char *)(bp) + SIZE(bp))
#define PREV(bp)  ((char *)(bp) - (GET((char *)(bp) - DSIZE - WSIZE) & ~0x7))
#define ALIGN(s)  (((s) + 7) & ~0x7)
#define MAX(a,b)  ((a) > (b) ? (a) : (b))

static char heap[HEAPSIZE] __attribute__((aligned(16)));
static char *heap_end;                            /* 结尾块起点 */

static void put_block(char *bp, size_t size, int alloc) {
    PUT(HDR(bp), PACK(size, alloc));              /* 先写头，FTR 依赖 SIZE */
    PUT(FTR(bp), PACK(size, alloc));
}

int mm_init(void) {
    PUT(heap + WSIZE, PACK(DSIZE, 1));            /* 序言块: 8B, 已分配 */
    heap_end = heap + DSIZE;
    PUT(heap_end + WSIZE, PACK(DSIZE, 1));        /* 结尾块: 8B, 已分配 */
    return 0;
}

static void *coalesce(char *bp) {
    int prev_alloc = GET((char *)bp - DSIZE - WSIZE) & 0x1; /* 前块尾 */
    int next_alloc = ALLOC(NEXT(bp));
    size_t size = SIZE(bp);
    if (prev_alloc && next_alloc) return bp;          /* 情况 1 */
    if (prev_alloc && !next_alloc) {                  /* 情况 2: 并后 */
        size += SIZE(NEXT(bp));
        put_block(bp, size, 0);
    } else if (!prev_alloc && next_alloc) {           /* 情况 3: 并前 */
        size += SIZE(PREV(bp));
        bp = PREV(bp);
        put_block(bp, size, 0);
    } else {                                          /* 情况 4: 并前后 */
        size += SIZE(PREV(bp)) + SIZE(NEXT(bp));
        bp = PREV(bp);
        put_block(bp, size, 0);
    }
    return bp;
}

static char *find_fit(size_t asize) {                 /* first fit */
    for (char *bp = heap + 2*DSIZE; bp < heap_end + DSIZE; bp = NEXT(bp))
        if (!ALLOC(bp) && SIZE(bp) >= asize) return bp;
    return NULL;
}

static void place(char *bp, size_t asize) {
    size_t csize = SIZE(bp);
    if (csize - asize >= 2*DSIZE) {                   /* 剩余 >= 16 才分裂 */
        put_block(bp, asize, 1);
        put_block(NEXT(bp), csize - asize, 0);
    } else put_block(bp, csize, 1);
}

static void *extend(size_t bytes) {
    if (heap_end + bytes + DSIZE > heap + HEAPSIZE) return NULL;
    char *bp = heap_end + DSIZE;
    put_block(bp, bytes, 0);
    heap_end += bytes;
    PUT(heap_end + WSIZE, PACK(DSIZE, 1));            /* 新结尾块 */
    return coalesce(bp);
}

void *mm_malloc(size_t size) {
    if (size == 0) return NULL;
    size_t asize = ALIGN(MAX(size + DSIZE + WSIZE, 2*DSIZE));
    char *bp = find_fit(asize);
    if (!bp && !(bp = extend(MAX(asize, 4096)))) return NULL;
    place(bp, asize);
    return bp;
}

void mm_free(void *bp) {
    if (!bp) return;
    put_block(bp, SIZE(bp), 0);
    coalesce(bp);
}

void *mm_realloc(void *bp, size_t size) {
    if (!bp) return mm_malloc(size);
    if (size == 0) { mm_free(bp); return NULL; }
    void *nb = mm_malloc(size);
    if (!nb) return NULL;
    size_t old = SIZE(bp) - DSIZE - WSIZE;
    memcpy(nb, bp, old < size ? old : size);
    mm_free(bp);
    return nb;
}
```

隐式链表分配线性时间，实践不用，但分裂与边界标签通用。**显式空闲链表**用双向指针串空闲块，指针放空闲块 payload 区，合并仍需边界标签；插入 LIFO（O(1)，碎片差）vs 地址有序（要搜索，碎片低）。**分离空闲链表**按大小类各维护一条链表（小尺寸每类一档，大尺寸 2 的幂）：类内 first fit 近似全堆 best fit，搜索对数；不够向上找，再不够 `sbrk`。极端是简单分离存储（教材 9.9.14）：定长块，不分裂不合并。

<details markdown="1">
<summary>English</summary>

The heap is the runtime region above `brk`. Explicit allocators (`malloc`/`free`) require the application to free; implicit allocators (GC) reclaim automatically. `malloc(size)` returns at least size bytes aligned to 8 (x86) or 16 (x86-64) bytes, NULL when size==0; `free(p)` requires p from malloc/realloc; calloc zeroes, realloc resizes, sbrk grows/shrinks the heap. Dynamic allocation exists because sizes are known only at runtime. Constraints (lecture 19): arbitrary requests, immediate response, placement only in free memory, alignment satisfied, **allocated blocks cannot move**. Conflicting goals: throughput vs peak utilization Uk = max(Pi)/Hk. **Internal fragmentation**: block larger than payload (depends on history, easy to measure); **external fragmentation**: enough aggregate free memory but no single big block (depends on future, hard to measure).

Implicit free lists: a header word holds the size, the always-zero low bit (from alignment) holds the allocated flag; a copy of the header at the block end (**boundary tag**) makes backward coalescing O(1). Why an 8-byte header: a 4-byte header puts the payload at start + 4, only 4-byte aligned; padding to 8 bytes (the textbook's DSIZE) makes it 8-byte aligned — Malloc Lab requires 8, glibc guarantees 16 on x86-64. Placement: first fit scans from the start (linear, splinters at the front); next fit resumes where the last ended (faster, worse fragmentation); best fit picks the tightest (better utilization, slower). Split only when the remainder is at least a minimum block. Coalescing has four cases:

| Case | Previous | Next | Action |
| --- | --- | --- | --- |
| 1 | Allocated | Allocated | Just clear the current block's flag |
| 2 | Allocated | Free | Coalesce with next (n+m2) |
| 3 | Free | Allocated | Coalesce with previous (n+m1) |
| 4 | Free | Free | Merge all three (n+m1+m2) |

Runnable skeleton (simplified from textbook 9.9.12: 8-byte header + 4-byte footer, footers kept on allocated blocks; tested on GCC 16.2.1 at `-Og`/`-O2` and under ASan/UBSan):

```c
/* implicit.c — gcc -Og -o implicit implicit.c testimpl.c（测试驱动见正文说明） */
#include <stdio.h>
#include <string.h>

#define WSIZE 4
#define DSIZE 8
#define HEAPSIZE (1<<20)
#define PACK(size, a) ((size) | (a))
#define GET(p)    (*(unsigned int *)(p))
#define PUT(p, v) (*(unsigned int *)(p) = (v))
#define HDR(bp)   ((char *)(bp) - WSIZE)          /* size|a 字 */
#define SIZE(bp)  (GET(HDR(bp)) & ~0x7)
#define ALLOC(bp) (GET(HDR(bp)) & 0x1)
#define FTR(bp)   ((char *)(bp) + SIZE(bp) - DSIZE - WSIZE)
#define NEXT(bp)  ((char *)(bp) + SIZE(bp))
#define PREV(bp)  ((char *)(bp) - (GET((char *)(bp) - DSIZE - WSIZE) & ~0x7))
#define ALIGN(s)  (((s) + 7) & ~0x7)
#define MAX(a,b)  ((a) > (b) ? (a) : (b))

static char heap[HEAPSIZE] __attribute__((aligned(16)));
static char *heap_end;                            /* 结尾块起点 */

static void put_block(char *bp, size_t size, int alloc) {
    PUT(HDR(bp), PACK(size, alloc));              /* 先写头，FTR 依赖 SIZE */
    PUT(FTR(bp), PACK(size, alloc));
}

int mm_init(void) {
    PUT(heap + WSIZE, PACK(DSIZE, 1));            /* 序言块: 8B, 已分配 */
    heap_end = heap + DSIZE;
    PUT(heap_end + WSIZE, PACK(DSIZE, 1));        /* 结尾块: 8B, 已分配 */
    return 0;
}

static void *coalesce(char *bp) {
    int prev_alloc = GET((char *)bp - DSIZE - WSIZE) & 0x1; /* 前块尾 */
    int next_alloc = ALLOC(NEXT(bp));
    size_t size = SIZE(bp);
    if (prev_alloc && next_alloc) return bp;          /* 情况 1 */
    if (prev_alloc && !next_alloc) {                  /* 情况 2: 并后 */
        size += SIZE(NEXT(bp));
        put_block(bp, size, 0);
    } else if (!prev_alloc && next_alloc) {           /* 情况 3: 并前 */
        size += SIZE(PREV(bp));
        bp = PREV(bp);
        put_block(bp, size, 0);
    } else {                                          /* 情况 4: 并前后 */
        size += SIZE(PREV(bp)) + SIZE(NEXT(bp));
        bp = PREV(bp);
        put_block(bp, size, 0);
    }
    return bp;
}

static char *find_fit(size_t asize) {                 /* first fit */
    for (char *bp = heap + 2*DSIZE; bp < heap_end + DSIZE; bp = NEXT(bp))
        if (!ALLOC(bp) && SIZE(bp) >= asize) return bp;
    return NULL;
}

static void place(char *bp, size_t asize) {
    size_t csize = SIZE(bp);
    if (csize - asize >= 2*DSIZE) {                   /* 剩余 >= 16 才分裂 */
        put_block(bp, asize, 1);
        put_block(NEXT(bp), csize - asize, 0);
    } else put_block(bp, csize, 1);
}

static void *extend(size_t bytes) {
    if (heap_end + bytes + DSIZE > heap + HEAPSIZE) return NULL;
    char *bp = heap_end + DSIZE;
    put_block(bp, bytes, 0);
    heap_end += bytes;
    PUT(heap_end + WSIZE, PACK(DSIZE, 1));            /* 新结尾块 */
    return coalesce(bp);
}

void *mm_malloc(size_t size) {
    if (size == 0) return NULL;
    size_t asize = ALIGN(MAX(size + DSIZE + WSIZE, 2*DSIZE));
    char *bp = find_fit(asize);
    if (!bp && !(bp = extend(MAX(asize, 4096)))) return NULL;
    place(bp, asize);
    return bp;
}

void mm_free(void *bp) {
    if (!bp) return;
    put_block(bp, SIZE(bp), 0);
    coalesce(bp);
}

void *mm_realloc(void *bp, size_t size) {
    if (!bp) return mm_malloc(size);
    if (size == 0) { mm_free(bp); return NULL; }
    void *nb = mm_malloc(size);
    if (!nb) return NULL;
    size_t old = SIZE(bp) - DSIZE - WSIZE;
    memcpy(nb, bp, old < size ? old : size);
    mm_free(bp);
    return nb;
}
```

Implicit lists allocate in linear time and are unused in practice, but splitting and boundary tags are universal. **Explicit free lists** chain free blocks with doubly linked pointers stored in the free blocks' payload area; coalescing still needs boundary tags. Insertion: LIFO (O(1), worse fragmentation) vs address-ordered (needs search, lower fragmentation). **Segregated free lists** keep one list per size class (each small size its own class, large sizes power-of-two): first fit within a class approximates best fit over the heap, search is logarithmic; on a miss try larger classes, then `sbrk`. The extreme is simple segregated storage (textbook 9.9.14): fixed-size blocks, no splitting, no coalescing.

</details>

## 7. 垃圾回收与十种内存 bug（9.10–9.11）

GC 回收不再可达的堆块。内存是有向图：块是节点、指针是边，堆外含指针处（寄存器、栈、全局）是根；不可达即垃圾。Mark&Sweep：mark 从根深度优先置标记位，sweep 扫堆释放未标记块，不移动块。C 只能**保守**收集：分不清指针与整数，`is_ptr(p)` 只查 p 是否像指向已分配块的指针，整数可能被误认，部分垃圾收不掉；指针可指向块中间，需平衡树（键为块起点）找回块头。

教材 9.11 十种 bug，各一行例子：

| # | Bug | 一行例子 |
| --- | --- | --- |
| 1 | 解引用坏指针 | `scanf("%d", val)`（漏了 `&`） |
| 2 | 读未初始化内存 | `malloc` 后直接 `y[i] += A[i][j]*x[j]` |
| 3 | 栈缓冲区溢出 | `char s[8]; gets(s);` 读入 9 字符 |
| 4 | 假设指针与对象同大小 | `int **p = malloc(N*sizeof(int));` |
| 5 | 差一错误 | `for (i=0; i<=N; i++) p[i] = ...;` |
| 6 | 引用指针而非所指对象 | `*size--`（应为 `(*size)--`） |
| 7 | 误解指针算术 | `p += sizeof(int)`（应为 `p++`） |
| 8 | 引用不存在的变量 | `int *foo(){ int val; return &val; }` |
| 9 | 引用已释放的块 | `free(x);` 之后 `y[i] = x[i]++;` |
| 10 | 内存泄漏 | `malloc` 后直接 `return`；或只 `free(head)` |

工具：gdb、堆一致性检查器、valgrind、glibc `MALLOC_CHECK_=3`（讲义 20）。

<details markdown="1">
<summary>English</summary>

A GC reclaims heap blocks no longer reachable. Memory is a directed graph: blocks are nodes, pointers edges, pointer-holding locations outside the heap (registers, stack, globals) are roots; unreachable means garbage. Mark&Sweep: mark does a depth-first traversal from roots setting mark bits; sweep scans the heap freeing unmarked blocks; it does not move blocks. C collectors must be **conservative**: pointers cannot be distinguished from integers, `is_ptr(p)` only checks whether p looks like a pointer into an allocated block, so integers may be mistaken for pointers and some garbage stays uncollected; pointers may point mid-block, so a balanced tree keyed by block start recovers the header.

The ten bugs from textbook 9.11, one example each:

| # | Bug | One-line example |
| --- | --- | --- |
| 1 | Dereferencing bad pointers | `scanf("%d", val)` (missing `&`) |
| 2 | Reading uninitialized memory | `y[i] += A[i][j]*x[j]` right after `malloc` |
| 3 | Stack buffer overflows | `char s[8]; gets(s);` reading 9 characters |
| 4 | Assuming pointers and pointees are the same size | `int **p = malloc(N*sizeof(int));` |
| 5 | Off-by-one errors | `for (i=0; i<=N; i++) p[i] = ...;` |
| 6 | Referencing a pointer instead of its pointee | `*size--` (should be `(*size)--`) |
| 7 | Misunderstanding pointer arithmetic | `p += sizeof(int)` (should be `p++`) |
| 8 | Referencing nonexistent variables | `int *foo(){ int val; return &val; }` |
| 9 | Referencing freed blocks | `y[i] = x[i]++;` after `free(x);` |
| 10 | Memory leaks | `return` after `malloc`; or `free(head)` only |

Tools: gdb, a heap consistency checker, valgrind, glibc `MALLOC_CHECK_=3` (lecture 20).

</details>

## 与 LAB

| LAB | 入口 | 关键约束 | 常见坑 |
| --- | --- | --- | --- |
| Malloc Lab | [writeup](https://csapp.cs.cmu.edu/3e/malloclab.pdf) / [handout](https://csapp.cs.cmu.edu/3e/malloclab-handout.tar) | 只改 `mm.c` 的 `mm_init`/`mm_malloc`/`mm_free`/`mm_realloc`；payload 8 字节对齐；评分 = 正确性 20 + 性能 35 + 风格 10，性能指数 `P = wU + (1−w)·min(1, T/Tlibc)`，默认 w=0.6 | 初始 `mm.c` 只推 `brk` 从不回收；块头开销吃利用率；已分配块留尾是内部碎片（可省）；`realloc` 尽量原地扩展/收缩；提交前移除 `mm_check` 调用；对齐差 4 字节全盘皆输 |

<details markdown="1">
<summary>English</summary>

| Lab | Entry | Key constraints | Common pitfalls |
| --- | --- | --- | --- |
| Malloc Lab | [writeup](https://csapp.cs.cmu.edu/3e/malloclab.pdf) / [handout](https://csapp.cs.cmu.edu/3e/malloclab-handout.tar) | Modify only `mm_init`/`mm_malloc`/`mm_free`/`mm_realloc` in `mm.c`; 8-byte aligned payloads; grade = correctness 20 + performance 35 + style 10, performance index `P = wU + (1−w)·min(1, T/Tlibc)` with default w=0.6 | The starter `mm.c` just bumps `brk` and never reclaims; header overhead eats utilization; footers on allocated blocks are internal fragmentation (can be dropped); `realloc` should extend/shrink in place; remove `mm_check` calls before submitting; 4 bytes off on alignment fails everything |

</details>

## 参考

- 教材：第 9 章 9.1 Physical and Virtual Addressing、9.2 Address Spaces、9.3 VM as a Tool for Caching、9.4 VM as a Tool for Memory Management、9.5 VM as a Tool for Memory Protection、9.6 Address Translation、9.7 Case Study: The Intel Core i7/Linux Memory System、9.8 Memory Mapping、9.9 Dynamic Memory Allocation、9.10 Garbage Collection、9.11 Common Memory-Related Bugs in C Programs、9.12 Summary
- 讲义：[`17-vm-concepts.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/17-vm-concepts.pdf)（第 17 讲，2015-10-27）、[`18-vm-systems.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/18-vm-systems.pdf)（第 18 讲，2015-10-29）、[`19-malloc-basic.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/19-malloc-basic.pdf)（第 19 讲，2015-11-03）、[`20-malloc-advanced.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/20-malloc-advanced.pdf)（第 20 讲，2015-11-05）
- 一手材料：[官方 LAB 页](https://csapp.cs.cmu.edu/3e/labs.html)、[malloclab.pdf](https://csapp.cs.cmu.edu/3e/malloclab.pdf)、[malloclab-handout.tar](https://csapp.cs.cmu.edu/3e/malloclab-handout.tar)、代码包 [`18-vm-systems.tar`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/code/18-vm-systems.tar)（`mmapcopy.c`/`badrefs.c`）、[`19-malloc-basic.tar`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/code/19-malloc-basic.tar)（`mallocex.c`）
