# 06 · 存储层次：金字塔靠局部性成立

**一句话：** 存储器是"小而快在上、大而慢在下"的金字塔，每层是下一层的缓存；程序的时间与空间局部性让整体便宜如底层、快如顶层。

> 教材：CS:APP3e 第 6 章 The Memory Hierarchy（6.1–6.7）
> 讲义：[`11-memory-hierarchy.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/11-memory-hierarchy.pdf)（第 11 讲，2015-10-06）、[`12-cache-memories.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/12-cache-memories.pdf)（第 12 讲，2015-10-08）
> 视频：[15-213 Fall 2015 录像](https://scs.hosted.panopto.com/Panopto/Pages/Sessions/List.aspx#folderID=%22b96d90ae-9871-4fae-91e2-b1627b43e25e%22)
> 专栏：[CS:APP 双语笔记](/learning/csapp/)
> LAB：[Cache Lab](https://csapp.cs.cmu.edu/3e/cachelab.pdf)

## TL;DR

- SRAM 每 bit 4–6 个晶体管、无需刷新、成本约 100 倍，做缓存；DRAM 每 bit 1 管 1 电容、要刷新、访问约慢 10 倍，做主存（讲义 11 对比表）
- 磁盘访问 = 寻道 + 旋转延迟 + 传输；7200 RPM、平均寻道 9 ms、400 扇区/磁道 → ≈13 ms，前两项主导
- SSD 以页读写、写前整块擦除（约 1 ms）、块寿命约 10 万次擦写：改一页要搬走整块其余页，这就是写放大
- AMAT = 命中时间 + 失效率 × 失效代价：命中 1 周期、代价 100 周期时，命中率 97%→99% 让平均访问从 4 周期降到 2 周期
- 缓存 C = S×E×B，地址切 t|s|b：32 KB、8 路、64 B → S=64（s=6）、b=6、t=64−12=52；Cache Lab B 部分用 (s=5,E=1,b=5) 的 1 KB 直接映射缓存评分
- i7 Haswell：L1i/L1d 各 32 KB 8 路 4 周期，L2 256 KB 10 周期，L3 共享 8 MB 40–75 周期，块一律 64 B；分块把矩阵乘失效从 (9/8)n³ 降到 n³/(4B)

<details markdown="1">
<summary>English</summary>

- SRAM uses 4–6 transistors per bit, needs no refresh, costs about 100× more, and serves as cache; DRAM uses 1 transistor + 1 capacitor per bit, needs refresh, is about 10× slower, and serves as main memory (lecture 11 comparison table)
- Disk access = seek + rotational latency + transfer; at 7200 RPM, 9 ms average seek, 400 sectors/track it is ≈13 ms, dominated by the first two
- SSDs read/write in pages, erase whole blocks before writing (~1 ms), and blocks survive ~100,000 erases: modifying one page relocates the rest of the block — that is write amplification
- AMAT = hit time + miss rate × miss penalty: with a 1-cycle hit and 100-cycle penalty, raising the hit rate from 97% to 99% cuts average access from 4 cycles to 2
- Cache C = S×E×B and the address splits t|s|b: 32 KB, 8-way, 64 B gives S=64 (s=6), b=6, t=64−12=52; Cache Lab Part B scores on a 1 KB direct-mapped cache with (s=5,E=1,b=5)
- i7 Haswell: L1i/L1d 32 KB each, 8-way, 4 cycles; L2 256 KB, 10 cycles; shared L3 8 MB, 40–75 cycles; 64 B blocks everywhere; blocking cuts matrix-multiply misses from (9/8)n³ to n³/(4B)

</details>

## 1. SRAM 与 DRAM：两种随机存取存储器（6.1.1）

SRAM 每 bit 用 4–6 个晶体管构成双稳态触发器，供电即保持；DRAM 每 bit 只有 1 个晶体管加 1 个电容，电容漏电，必须定期刷新（读出再写回）。讲义对比表：

| | SRAM | DRAM |
| --- | --- | --- |
| 晶体管/bit | 4 或 6 | 1 |
| 访问时间 | 1X | 10X |
| 需要刷新 | 否 | 是 |
| 需要 EDC | 可选 | 是 |
| 成本 | 100x | 1X |
| 用途 | 缓存 | 主存、帧缓冲 |

DRAM 芯片组织为 d×w：16×8 即 16 个超单元、每个 8 bit。读超单元 (2,1)：RAS（行访问选通）把第 2 行整行拷入行缓冲，CAS（列访问选通）从缓冲取第 1 列送数据引脚。行缓冲让同一行的后续列访问变快——局部性的硬件根源之一。多芯片拼成内存模块：8 片 8M×8 DRAM 组成 64 MB 模块，每片供 8 bit，合出 64 bit 字。CPU 经系统总线、内存总线与 I/O 桥访问主存，`movq A, %rax` 是三步读事务：放地址、内存回数据、写入寄存器。增强型 DRAM 改用同步时钟与预取缓冲：DDR/DDR2/DDR3 每周期每引脚传 2/4/8 bit，Core i7 支持 DDR3。

<details markdown="1">
<summary>English</summary>

SRAM stores each bit in a bistable latch of 4–6 transistors and holds it as long as power is on; DRAM uses 1 transistor plus 1 capacitor per bit, and the capacitor leaks, so it must be refreshed periodically (read out and written back). The lecture's comparison:

| | SRAM | DRAM |
| --- | --- | --- |
| Transistors/bit | 4 or 6 | 1 |
| Access time | 1X | 10X |
| Needs refresh | No | Yes |
| Needs EDC | Maybe | Yes |
| Cost | 100x | 1X |
| Applications | Cache memories | Main memories, frame buffers |

A DRAM chip is organized as d×w: 16×8 means 16 supercells of 8 bits each. Reading supercell (2,1): RAS (row access strobe) copies the whole row 2 into the row buffer, then CAS (column access strobe) sends column 1 from the buffer to the data pins. The row buffer makes subsequent column accesses to the same row fast — one hardware root of locality. Chips combine into memory modules: eight 8M×8 DRAMs form a 64 MB module, each chip supplying 8 bits of the 64-bit word. The CPU reaches main memory over the system bus, memory bus, and I/O bridge; `movq A, %rax` is a three-step read transaction: place the address, memory returns the data, the register is written. Enhanced DRAMs use a synchronous clock and prefetch buffers: DDR/DDR2/DDR3 transfer 2/4/8 bits per pin per cycle, and the Core i7 supports DDR3.

</details>

## 2. 磁盘与固态盘：几何、延迟、写放大（6.1.2–6.1.4）

磁盘由盘片组成，每片两面，每面是同心磁道，磁道切成扇区（典型 512 B），对齐的磁道构成柱面；现代盘分记录区，外圈扇区更多，容量按平均扇区数算：

```
容量 = 字节/扇区 × 平均扇区/磁道 × 磁道/面 × 面/片 × 片/盘
     = 512 × 300 × 20000 × 2 × 5
     = 30,720,000,000 B = 30.72 GB        （讲义算例）
```

访问时间 = 平均寻道 + 平均旋转延迟 + 平均传输。讲义算例：7200 RPM、平均寻道 9 ms、平均 400 扇区/磁道 → 旋转 = ½ × 60/7200 s ≈ 4 ms，传输 = 60/7200/400 s ≈ 0.02 ms，合计 ≈ 13 ms，寻道与旋转主导：扇区第一个 bit 最贵，其余近乎免费。对照讲义：SRAM 约 4 ns/双字、DRAM 约 60 ns。磁盘控制器把几何抽象成逻辑块；读扇区时控制器用 DMA 直写主存，完成后发中断通知 CPU。

SSD 无机械部件：读写以页为单位（通常 512 B–4 KB，教材 6.1.3；讲义"512KB"系讹误），写前必须整块擦除（约 1 ms），块含 32–128 页；改一页要搬走块内其余页——这就是写放大。块约 10 万次擦写后磨损，闪存翻译层做磨损均衡。讲义引 Intel SSD 730：顺序读 550 MB/s、写 470，随机读 365、写 303；2015 年每字节价格约为磁盘 30 倍。

技术趋势（讲义 Storage Trends 表，1985→2015）：

| 指标 | 1985 | 2015 | 改善倍数 |
| --- | --- | --- | --- |
| DRAM $/MB | 880 | 0.02 | 44,000 |
| DRAM 访问（ns） | 200 | 20 | 10 |
| 磁盘 $/GB | 100,000 | 0.03 | 3,333,333 |
| 磁盘访问（ms） | 75 | 3 | 25 |

同期 CPU 时钟 6→3000 MHz（500 倍），DRAM 访问只快 10 倍：CPU–内存差距持续拉大，存储层次由此而来。

<details markdown="1">
<summary>English</summary>

A disk consists of platters, each with two surfaces; each surface holds concentric tracks, tracks are divided into sectors (typically 512 B), and aligned tracks form a cylinder. Modern disks use recording zones with more sectors on outer tracks, so capacity uses the average sector count:

```
容量 = 字节/扇区 × 平均扇区/磁道 × 磁道/面 × 面/片 × 片/盘
     = 512 × 300 × 20000 × 2 × 5
     = 30,720,000,000 B = 30.72 GB        （讲义算例）
```

Access time = average seek + average rotational latency + average transfer. The lecture's example: 7200 RPM, 9 ms average seek, 400 sectors/track on average → rotation = ½ × 60/7200 s ≈ 4 ms, transfer = 60/7200/400 s ≈ 0.02 ms, total ≈ 13 ms, dominated by seek and rotation: the first bit of a sector is the expensive one, the rest are nearly free. For scale, the slides give SRAM at about 4 ns per doubleword and DRAM at about 60 ns. The disk controller abstracts the geometry into logical blocks; on a sector read it DMAs the data straight into main memory and interrupts the CPU when done.

SSDs have no moving parts: reads and writes happen in pages (typically 512 B–4 KB per textbook 6.1.3; the lecture's "512KB" is a typo), a page can only be written after its whole block is erased (~1 ms), and a block holds 32–128 pages; modifying one page relocates the rest of the block — that is write amplification. A block wears out after about 100,000 erases, and the flash translation layer does wear leveling. The slides quote Intel SSD 730: sequential read 550 MB/s, write 470, random read 365, write 303; in 2015 an SSD cost about 30× more per byte than a disk.

Technology trends (lecture Storage Trends table, 1985→2015):

| Metric | 1985 | 2015 | Improvement |
| --- | --- | --- | --- |
| DRAM $/MB | 880 | 0.02 | 44,000 |
| DRAM access (ns) | 200 | 20 | 10 |
| Disk $/GB | 100,000 | 0.03 | 3,333,333 |
| Disk access (ms) | 75 | 3 | 25 |

Over the same period CPU clocks went 6→3000 MHz (500×) while DRAM access improved only 10×: the CPU–memory gap keeps widening, and the memory hierarchy follows.

</details>

## 3. 局部性：步长实验（6.2）

局部性原理：程序倾向访问最近用过或地址相近的数据与指令。**时间局部性**——刚用过的还会再用（循环里反复引用的 `sum`）；**空间局部性**——地址附近的会被用到（顺序扫数组、顺序取指）。步长 1 的引用模式最好。可跑实验：同一 4096×4096 int 矩阵（64 MiB），行优先与列优先求和，函数取自讲义代码 `sumarrayrows.c`/`sumarraycols.c`，计时 main 为本笔记所加：

```c
/* stride experiment: row-major vs column-major sum, 4096x4096 int (64 MiB)
 * based on 15213 code/12-cache-memories/sumarray{rows,cols}.c
 * gcc -O2 -o stride stride.c && ./stride
 */
#include <stdio.h>
#include <time.h>
#define M (1<<12)
#define N M
int a[M][N];
int sumarrayrows(int a[M][N]) {
    int i, j, sum = 0;
    for (i = 0; i < M; i++)
        for (j = 0; j < N; j++)
            sum += a[i][j];
    return sum;
}
int sumarraycols(int a[M][N]) {
    int i, j, sum = 0;
    for (j = 0; j < N; j++)
        for (i = 0; i < M; i++)
            sum += a[i][j];
    return sum;
}
int main(void) {
    for (int i = 0; i < M; i++)
        for (int j = 0; j < N; j++)
            a[i][j] = ((j%2 == 0) ? 1 : -1);
    double br = 1e9, bc = 1e9;
    volatile int sink;
    for (int r = 0; r < 5; r++) {
        clock_t t0 = clock(); sink = sumarrayrows(a);
        double dr = (double)(clock()-t0)/CLOCKS_PER_SEC;
        t0 = clock(); sink = sumarraycols(a);
        double dc = (double)(clock()-t0)/CLOCKS_PER_SEC;
        if (dr < br) br = dr;
        if (dc < bc) bc = dc;
    }
    printf("rows: %.4f s (%.1f MB/s)\ncols: %.4f s (%.1f MB/s)\nratio: %.1fx\n",
           br, 64.0/br, bc, 64.0/bc, bc/br);
    return sink != 0;
}
```

本机实测（i7-10700，gcc 16.2.1 `-O2`，5 次取最小）：行扫 3.1 ms，列扫 23.2 ms，约 7.4 倍。推导：int 4 B、缓存行 64 B，行扫每 16 个元素才失效一次（失效率 1/16）；列扫步长 4096×4 B = 16 KiB，每次访问都失效（失效率 1）。理论失效比 16:1，实测时间比 7.4:1——预取与内存级并行缩小了差距。三维的 `sumarray3d` 把最内层循环换成 j（`a[k][i][j]` 的 j 连续）即得步长 1。

<details markdown="1">
<summary>English</summary>

The principle of locality: programs tend to use data and instructions whose addresses are near or equal to ones used recently. **Temporal locality** — recently referenced items will be referenced again (the variable `sum` touched every iteration); **spatial locality** — items with nearby addresses tend to be used close together in time (scanning an array in order, fetching instructions sequentially). Stride-1 reference patterns are best. A runnable experiment: sum the same 4096×4096 int matrix (64 MiB) row-major versus column-major; the functions come from the lecture code `sumarrayrows.c`/`sumarraycols.c`, the timing main is added by this note:

```c
/* stride experiment: row-major vs column-major sum, 4096x4096 int (64 MiB)
 * based on 15213 code/12-cache-memories/sumarray{rows,cols}.c
 * gcc -O2 -o stride stride.c && ./stride
 */
#include <stdio.h>
#include <time.h>
#define M (1<<12)
#define N M
int a[M][N];
int sumarrayrows(int a[M][N]) {
    int i, j, sum = 0;
    for (i = 0; i < M; i++)
        for (j = 0; j < N; j++)
            sum += a[i][j];
    return sum;
}
int sumarraycols(int a[M][N]) {
    int i, j, sum = 0;
    for (j = 0; j < N; j++)
        for (i = 0; i < M; i++)
            sum += a[i][j];
    return sum;
}
int main(void) {
    for (int i = 0; i < M; i++)
        for (int j = 0; j < N; j++)
            a[i][j] = ((j%2 == 0) ? 1 : -1);
    double br = 1e9, bc = 1e9;
    volatile int sink;
    for (int r = 0; r < 5; r++) {
        clock_t t0 = clock(); sink = sumarrayrows(a);
        double dr = (double)(clock()-t0)/CLOCKS_PER_SEC;
        t0 = clock(); sink = sumarraycols(a);
        double dc = (double)(clock()-t0)/CLOCKS_PER_SEC;
        if (dr < br) br = dr;
        if (dc < bc) bc = dc;
    }
    printf("rows: %.4f s (%.1f MB/s)\ncols: %.4f s (%.1f MB/s)\nratio: %.1fx\n",
           br, 64.0/br, bc, 64.0/bc, bc/br);
    return sink != 0;
}
```

Measured here (i7-10700, gcc 16.2.1 `-O2`, minimum of 5 runs): row scan 3.1 ms, column scan 23.2 ms, about 7.4×. Derivation: with 4-byte ints and 64-byte lines, the row scan misses once per 16 elements (miss rate 1/16); the column scan strides 4096×4 B = 16 KiB and misses on every access (miss rate 1). The theoretical miss ratio is 16:1, the measured time ratio 7.4:1 — prefetching and memory-level parallelism narrow the gap. For the 3-D `sumarray3d`, making j the innermost loop (`a[k][i][j]` has contiguous j) yields stride 1.

</details>

## 4. 层次结构与 AMAT（6.3）

层次：L0 寄存器 → L1/L2/L3 缓存（SRAM）→ L4 主存（DRAM）→ L5 本地磁盘 → L6 远端存储。每层 k 是 k+1 层的缓存，数据按块传输；因为局部性，程序访问 k 层远多于 k+1 层，于是整体"便宜如底层、快如顶层"。失效分三类：**冷失效**（缓存还空）、**冲突失效**（多个块映射到同一位置：按 i mod 4 放置时交替访问块 0、8，每次都失效）、**容量失效**（工作集超过缓存容量）。讲义给出的各层典型延迟（周期）：寄存器 0、TLB 0、L1 4、L2 10、虚拟内存 100、磁盘缓存 100,000。

平均访问时间 **AMAT = 命中时间 + 失效率 × 失效代价**。讲义算例：命中 1 周期、失效代价 100 周期，命中率 97% → 1 + 0.03×100 = 4 周期；99% → 1 + 0.01×100 = 2 周期。命中率只差 2 个百分点，平均时间差一倍——所以用失效率思考。讲义典型值：L1 失效率 3–10%，L2 可 <1%；命中时间 L1 4、L2 10 周期；去主存失效代价 50–200 周期，趋势上升。

<details markdown="1">
<summary>English</summary>

The hierarchy: L0 registers → L1/L2/L3 caches (SRAM) → L4 main memory (DRAM) → L5 local disks → L6 remote storage. Each level k caches level k+1, and data moves in blocks; because of locality, programs touch level k far more often than k+1, so the whole system costs like the bottom and serves like the top. Misses come in three kinds: **cold misses** (the cache is still empty), **conflict misses** (several blocks map to the same slot: with placement i mod 4, alternating blocks 0 and 8 misses every time), and **capacity misses** (the working set exceeds the cache). Typical latencies from the slides (cycles): registers 0, TLB 0, L1 4, L2 10, virtual memory 100, disk cache 100,000.

Average memory access time: **AMAT = hit time + miss rate × miss penalty**. The lecture's example: 1-cycle hit, 100-cycle penalty; 97% hits → 1 + 0.03×100 = 4 cycles, 99% hits → 1 + 0.01×100 = 2 cycles. Two percentage points of hit rate double the average time — think in miss rates. Typical slide values: L1 miss rate 3–10%, L2 can be <1%; hit times 4 (L1) and 10 (L2) cycles; a miss to main memory costs 50–200 cycles, trending upward.

</details>

## 5. 缓存组织：S、E、B 与地址切分（6.4.1–6.4.4）

缓存参数 (S, E, B)：S = 2^s 个组，每组 E = 2^e 行，每行 B = 2^b 字节数据，容量 **C = S×E×B**（不含有效位与标记）。m 位地址切三段：**t 位标记 | s 位组索引 | b 位块偏移**，t = m − s − b。读流程：组索引定位组 → 组内逐行比标记且有效位为 1 → 命中则按块偏移取字节。

算例（讲义 i7 的 L1d）：C = 32 KB = 32768 B，E = 8，B = 64 → S = 32768/(8×64) = 64，s = 6，b = 6，t = 64 − 6 − 6 = 52；验算 64×8×64 = 32768 ✓。访问字节地址 15036：块偏移 = 15036 mod 64 = 60，组号 = (15036/64) mod 64 = 42，标记 = 15036/4096 = 3；回算 3×4096 + 42×64 + 60 = 15036 ✓。

E=1 是**直接映射**，1<E<C/B 是**组相联**，E=C/B 是**全相联**（没有冲突失效）。讲义的 4 bit 地址模拟（M=16 B，B=2，直接映射 S=4/E=1 即 t=1,s=2,b=1；2 路 S=2/E=2 即 t=2,s=1,b=1）：

| 地址 | 二进制 | 直接映射 | 2 路组相联 |
| --- | --- | --- | --- |
| 0 | 0000 | miss | miss |
| 1 | 0001 | hit | hit |
| 7 | 0111 | miss | miss |
| 8 | 1000 | miss | miss |
| 0 | 0000 | miss | hit |

直接映射里块 0 与块 8 同组，互相驱逐，最后一次访问冲突失效；2 路组相联容得下两者。组内替换常用 **LRU**（最近最少使用）。

<details markdown="1">
<summary>English</summary>

Cache parameters (S, E, B): S = 2^s sets, E = 2^e lines per set, B = 2^b data bytes per line, capacity **C = S×E×B** (excluding valid bits and tags). An m-bit address splits into **t tag bits | s set-index bits | b block-offset bits**, with t = m − s − b. A read: the set index selects the set → compare tags across the set's lines with the valid bit set → on a hit, extract the bytes at the block offset.

Worked example (the lecture i7's L1d): C = 32 KB = 32768 B, E = 8, B = 64 → S = 32768/(8×64) = 64, s = 6, b = 6, t = 64 − 6 − 6 = 52; check 64×8×64 = 32768 ✓. Accessing byte address 15036: offset = 15036 mod 64 = 60, set = (15036/64) mod 64 = 42, tag = 15036/4096 = 3; reconstruct 3×4096 + 42×64 + 60 = 15036 ✓.

E=1 is **direct-mapped**, 1<E<C/B is **set-associative**, E=C/B is **fully associative** (no conflict misses). The lecture's 4-bit-address simulation (M=16 B, B=2; direct-mapped S=4/E=1 means t=1,s=2,b=1; 2-way S=2/E=2 means t=2,s=1,b=1):

| Address | Binary | Direct-mapped | 2-way set-associative |
| --- | --- | --- | --- |
| 0 | 0000 | miss | miss |
| 1 | 0001 | hit | hit |
| 7 | 0111 | miss | miss |
| 8 | 1000 | miss | miss |
| 0 | 0000 | miss | hit |

In the direct-mapped cache, blocks 0 and 8 share a set and evict each other, so the last access is a conflict miss; the 2-way cache holds both. Replacement within a set typically uses **LRU** (least recently used).

</details>

## 6. 写策略与真实层次（6.4.5–6.4.7）

写命中：**写直达**（立即写下层）或**写回**（等驱逐才写，需脏位标记"与下层不同"）。写失效：**写分配**（先取块进缓存再改）或**非写分配**（直写下层）。典型组合是写直达+非写分配、写回+写分配；后者是主流，因为局部性——写过的块往往马上还要读写，留在缓存里最划算。

讲义的 Core i7 Haswell 层次：每核 L1i/L1d 各 32 KB、8 路、4 周期；L2 统一 256 KB、8 路、10 周期；L3 统一 8 MB、16 路、40–75 周期、全核共享；块大小一律 64 B。L1 分指令/数据，L2/L3 统一；另有 TLB 缓存地址翻译（第 9 章展开）。参数影响（教材 6.4.7）：缓存越大命中率越高，但命中时间可能变长；块越大空间局部性越好，但行数变少、失效代价变大；相联度越高冲突越少，但硬件更贵、更慢。

<details markdown="1">
<summary>English</summary>

Write hits: **write-through** (write to the next level immediately) or **write-back** (defer until eviction, needing a dirty bit to mark "differs from the lower level"). Write misses: **write-allocate** (fetch the block into cache, then modify) or **no-write-allocate** (write straight to the lower level). The typical pairings are write-through + no-write-allocate and write-back + write-allocate; the latter is the norm because of locality — a block just written is likely to be read or written again soon, so keeping it in cache pays.

The lecture's Core i7 Haswell hierarchy: per core, L1i/L1d of 32 KB each, 8-way, 4 cycles; unified L2 of 256 KB, 8-way, 10 cycles; unified L3 of 8 MB, 16-way, 40–75 cycles, shared by all cores; 64 B blocks everywhere. L1 splits instruction/data, L2/L3 are unified; a TLB also caches address translations (chapter 9). Parameter impact (textbook 6.4.7): a larger cache raises the hit rate but may lengthen hit time; a larger block exploits spatial locality better but leaves fewer lines and raises the miss penalty; higher associativity cuts conflicts but costs more hardware and speed.

</details>

## 7. 缓存友好代码与内存山（6.5–6.6.1）

缓存友好代码：盯最内层循环，反复引用同一变量（时间），步长 1 访问（空间）。**内存山**把读吞吐（MB/s）画成 (工作集大小, 步长) 的函数：山脊是时间局部性（工作集越小越快），山坡是空间局部性（步长越大越慢）。`mountain` 程序用 4×4 展开的 `test()` 遍历，先跑一遍热身缓存再计时。官方代码包自带 Haswell 2.1 GHz 实测（`mountain4x4-corei7h.txt`，MB/s）：

| 大小 | s1 | s8 | s15 |
| --- | --- | --- | --- |
| 32k | 14101 | 12466 | 12006 |
| 256k | 12564 | 3856 | 4805 |
| 8m | 8998 | 1300 | 1216 |
| 128m | 8350 | 1131 | 839 |

32k 装进 L1，步长影响小；128m 落到主存，s15 只剩 839 MB/s。跑法：

```bash
tar xf mountain.tar && cd mountain && make && ./mountain
# 或讲义代码包：12-cache-memories/mountain/ 下 make && ./mountain
```

<details markdown="1">
<summary>English</summary>

Cache-friendly code: focus on the innermost loops, reference the same variables repeatedly (temporal), and access with stride 1 (spatial). The **memory mountain** plots read throughput (MB/s) against (working-set size, stride): ridges are temporal locality (smaller is faster), slopes are spatial locality (larger strides are slower). The `mountain` program traverses with a 4×4-unrolled `test()`, calling it once to warm the caches before timing. The official code tarball ships Haswell 2.1 GHz results (`mountain4x4-corei7h.txt`, MB/s):

| Size | s1 | s8 | s15 |
| --- | --- | --- | --- |
| 32k | 14101 | 12466 | 12006 |
| 256k | 12564 | 3856 | 4805 |
| 8m | 8998 | 1300 | 1216 |
| 128m | 8350 | 1131 | 839 |

32k fits in L1, so stride barely matters; 128m lands in main memory, where s15 drops to 839 MB/s. To run:

```bash
tar xf mountain.tar && cd mountain && make && ./mountain
# 或讲义代码包：12-cache-memories/mountain/ 下 make && ./mountain
```

</details>

## 8. 分块：把工作集装进缓存（6.6.2–6.6.3、6.7）

矩阵乘 C=A×B（double，O(n³) 次运算）每个输入元素被用 O(n) 次，天生有时间局部性，但朴素写法用不上。讲义分析（块 32 B = 4 double，缓存远小于矩阵）：ijk 内层 A 行扫失效率 0.25、B 列扫 1.0、C 在寄存器 0，合计 1.25 次/迭代；kij/ikj 为 0.5；jki/kji 为 2.0。不分块总失效 **(9/8)n³**：每轮内层 n/8 + n = 9n/8 次，共 n² 轮。

**分块**（blocking）把矩阵切成 B×B 小块，装进缓存用完再换。Web Aside `mem:blocking` 的 bijk 版把 A、C 切 1×bsize 行条、B 切 bsize×bsize 块（图 1，假设 n 整除 bsize；`matmult/bmm.c` 另有处理余数的完整版）：

```c
void bijk(array A, array B, array C, int n, int bsize)
{
    int i, j, k, kk, jj;
    double sum;
    int en = bsize * (n/bsize); /* Amount that fits evenly into blocks */

    for (i = 0; i < n; i++)
        for (j = 0; j < n; j++)
            C[i][j] = 0.0;

    for (kk = 0; kk < en; kk += bsize) {
        for (jj = 0; jj < en; jj += bsize) {
            for (i = 0; i < n; i++) {
                for (j = jj; j < jj + bsize; j++) {
                    sum = C[i][j];
                    for (k = kk; k < kk + bsize; k++) {
                        sum += A[i][k]*B[k][j];
                    }
                    C[i][j] = sum;
                }
            }
        }
    }
}
```

工作集推理：A 行条、B 块、C 行条三块要同时驻留，需 **3B²×8 B < C**。总失效降到 **n³/(4B)**：每块轮 2n/B × B²/8 = nB/4 次（略去 C），共 (n/B)² 轮。取 B=6 示意：3×36×8 = 864 B，远小于 32 KB 的 L1；失效比 (9/8)/(1/24) = 27 倍。B 越大越好，受 3B²<C 约束。官方实验 bsize=25（Pentium III Xeon）：约 20 → 10 周期/迭代，n≈100 后分块反超；aside 提醒：现代 Core i7 上不分块版本也能达到同样性能。小结：空间局部性来自顺序访问，时间来自"取进来就反复用"；分块就是在应用层造块，兑现时间局部性。

<details markdown="1">
<summary>English</summary>

Matrix multiply C=A×B (doubles, O(n³) operations) uses each input element O(n) times, so it has inherent temporal locality — but naive code fails to exploit it. The lecture's analysis (32 B blocks = 4 doubles, cache much smaller than the matrices): in ijk, the inner loop misses 0.25 per iteration on A (row-wise), 1.0 on B (column-wise), 0.0 on C (register), totaling 1.25; kij/ikj give 0.5; jki/kji give 2.0. Without blocking, total misses are **(9/8)n³**: each of the n² inner-loop rounds costs n/8 + n = 9n/8.

**Blocking** partitions the matrices into B×B chunks, loads a chunk into cache, uses it up, then moves on. The bijk version of Web Aside `mem:blocking` slices A and C into 1×bsize row slivers and B into bsize×bsize blocks (Figure 1, assuming n is a multiple of bsize; `matmult/bmm.c` has the full version handling remainders):

```c
void bijk(array A, array B, array C, int n, int bsize)
{
    int i, j, k, kk, jj;
    double sum;
    int en = bsize * (n/bsize); /* Amount that fits evenly into blocks */

    for (i = 0; i < n; i++)
        for (j = 0; j < n; j++)
            C[i][j] = 0.0;

    for (kk = 0; kk < en; kk += bsize) {
        for (jj = 0; jj < en; jj += bsize) {
            for (i = 0; i < n; i++) {
                for (j = jj; j < jj + bsize; j++) {
                    sum = C[i][j];
                    for (k = kk; k < kk + bsize; k++) {
                        sum += A[i][k]*B[k][j];
                    }
                    C[i][j] = sum;
                }
            }
        }
    }
}
```

Working-set reasoning: the A sliver, B block, and C sliver must reside together, requiring **3B²×8 B < C**. Total misses drop to **n³/(4B)**: each block round costs 2n/B × B²/8 = nB/4 (omitting C), over (n/B)² rounds. With B=6 as an illustration: 3×36×8 = 864 B, far below a 32 KB L1; the miss ratio is (9/8)/(1/24) = 27×. Larger B is better, bounded by 3B²<C. The official experiment used bsize=25 on a Pentium III Xeon: about 20 → 10 cycles per iteration, blocking winning past n≈100; the aside cautions that on modern Core i7 systems unblocked versions can match the best blocked one. Summary: spatial locality comes from sequential access, temporal locality from reusing what was loaded; blocking manufactures application-level chunks to cash it in.

</details>

## 与 LAB

| LAB | 入口 | 关键约束 | 常见坑 |
| --- | --- | --- | --- |
| Cache Lab A 部分（缓存模拟器） | [cachelab.pdf](https://csapp.cs.cmu.edu/3e/cachelab.pdf) / [cachelab-handout.tar](https://csapp.cs.cmu.edu/3e/cachelab-handout.tar) | `csim.c` 约 200–300 行，参数 `-s <s> -E <E> -b <b> -t <trace>`，LRU 替换，输出与 `csim-ref` 完全一致；忽略 I 行；假设访问不跨块；任意参数用 malloc 建结构；结尾调 `printSummary` | `M` 是一次 load 加一次 store（两次访问）；`I` 行首无空格，`L/S/M` 有前导空格 |
| Cache Lab B 部分（转置优化） | 同上 | `transpose_submit` ≤12 个 int 局部变量、无递归、无数组、无 malloc、不改 A；按 (s=5,E=1,b=5) 缓存失效数评分：32×32 m<300 满分、64×64 m<1300、61×67 m<2000 | 三种尺寸分别设计（writeup 允许按尺寸分支）；超过 600/2000/3000 失效记 0 分 |
| 踪迹生成 | valgrind | `valgrind --log-fd=1 --tool=lackey -v --trace-mem=yes ls -l` | 64 位十六进制地址 + 访问字节数 |

<details markdown="1">
<summary>English</summary>

| Lab | Entry | Key constraints | Common pitfalls |
| --- | --- | --- | --- |
| Cache Lab Part A (cache simulator) | [cachelab.pdf](https://csapp.cs.cmu.edu/3e/cachelab.pdf) / [cachelab-handout.tar](https://csapp.cs.cmu.edu/3e/cachelab-handout.tar) | `csim.c`, about 200–300 lines, flags `-s <s> -E <E> -b <b> -t <trace>`, LRU replacement, output identical to `csim-ref`; ignore I lines; assume accesses never cross blocks; malloc structures for arbitrary parameters; call `printSummary` at the end | `M` is a load plus a store (two accesses); `I` lines have no leading space, `L/S/M` do |
| Cache Lab Part B (transpose optimization) | Same | `transpose_submit`: ≤12 int locals, no recursion, no arrays, no malloc, A unmodified; scored by misses on an (s=5,E=1,b=5) cache: full credit at m<300 (32×32), m<1300 (64×64), m<2000 (61×67) | Design per size (the writeup allows branching on size); above 600/2000/3000 misses scores 0 |
| Trace generation | valgrind | `valgrind --log-fd=1 --tool=lackey -v --trace-mem=yes ls -l` | 64-bit hex addresses plus access sizes |

</details>

## 参考

- 教材：第 6 章 6.1 Storage Technologies（6.1.1 Random Access Memory / 6.1.2 Disk Storage / 6.1.3 Solid State Disks / 6.1.4 Storage Technology Trends）/ 6.2 Locality / 6.3 The Memory Hierarchy / 6.4 Cache Memories（6.4.1–6.4.7）/ 6.5 Writing Cache-Friendly Code / 6.6 Putting It Together: The Impact of Caches on Program Performance（6.6.1 The Memory Mountain / 6.6.2 Rearranging Loops to Increase Spatial Locality / 6.6.3 Exploiting Locality in Your Programs）/ 6.7 Summary
- 讲义：[`11-memory-hierarchy.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/11-memory-hierarchy.pdf)（第 11 讲，2015-10-06）、[`12-cache-memories.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/12-cache-memories.pdf)（第 12 讲，2015-10-08）
- 一手材料：[12-cache-memories.tar](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/code/12-cache-memories.tar)（`mountain/`、`matmult/`、`sumarray*.c`）、[Web Aside MEM:BLOCKING](https://csapp.cs.cmu.edu/3e/waside/waside-blocking.pdf)、[Cache Lab writeup](https://csapp.cs.cmu.edu/3e/cachelab.pdf)、[官方 LAB 页](https://csapp.cs.cmu.edu/3e/labs.html)、[学生页](https://csapp.cs.cmu.edu/3e/students.html)（`mountain.tar`）

<details markdown="1">
<summary>English</summary>

- Textbook: chapter 6, 6.1 Storage Technologies (6.1.1 Random Access Memory / 6.1.2 Disk Storage / 6.1.3 Solid State Disks / 6.1.4 Storage Technology Trends) / 6.2 Locality / 6.3 The Memory Hierarchy / 6.4 Cache Memories (6.4.1–6.4.7) / 6.5 Writing Cache-Friendly Code / 6.6 Putting It Together: The Impact of Caches on Program Performance (6.6.1 The Memory Mountain / 6.6.2 Rearranging Loops to Increase Spatial Locality / 6.6.3 Exploiting Locality in Your Programs) / 6.7 Summary
- Lectures: [`11-memory-hierarchy.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/11-memory-hierarchy.pdf) (lecture 11, 2015-10-06), [`12-cache-memories.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/12-cache-memories.pdf) (lecture 12, 2015-10-08)
- Primary sources: [12-cache-memories.tar](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/code/12-cache-memories.tar) (`mountain/`, `matmult/`, `sumarray*.c`), [Web Aside MEM:BLOCKING](https://csapp.cs.cmu.edu/3e/waside/waside-blocking.pdf), [Cache Lab writeup](https://csapp.cs.cmu.edu/3e/cachelab.pdf), [official lab page](https://csapp.cs.cmu.edu/3e/labs.html), [students page](https://csapp.cs.cmu.edu/3e/students.html) (`mountain.tar`)

</details>
