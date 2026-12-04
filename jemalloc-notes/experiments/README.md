# 第 8-10 章实验代码

配合 [第 8 章](../08-syscall-vma-fault.md)、[第 9 章](../09-kernel-allocators.md)、
[第 10 章](../10-fragmentation-tuning.md) 的可复现实验。全部只依赖 `cc` 与 `/proc`，
**不需要 root、不需要内核头文件、不需要装 perf/bpftrace**。

```bash
cd jemalloc-notes/experiments
make                # 编译 e01~e17
make run-all        # 按章节顺序跑一遍（会吃掉几 GB 内存）
make clean
```

对照环境（书中所有数字来自这台机器）：

| 项目 | 值 |
|---|---|
| 内核 | Linux 6.18.49 (Manjaro, x86_64) |
| CPU / 内存 | 16 核 / 32 GiB |
| 基页 | 4 KiB |
| THP | `enabled=[always]`，`defrag=[madvise]` |
| overcommit | `vm.overcommit_memory=0`，`ratio=50` |
| `/proc/sys/vm/max_map_count` | 1048576（默认 65530 的机器上 `e16_vma_explode` 会提前失败） |

## 清单

| 文件 | 章节 | 演示什么 | 一次实测输出 |
|---|---|---|---|
| `e01_mmap_rss.c` | 8.4 | mmap → touch → DONTNEED → munmap 的 RSS 曲线 | RSS 1904 → 526192 → 1904 kB |
| `e02_cow_pss.c` | 8.5 | fork 后的 COW，用 `smaps_rollup` 看 Pss | Pss 65692 → 32863 → 65631 kB |
| `e03_brk_vs_mmap.c` | 8.2 | malloc 何时走 `brk`、何时走 `mmap`（配 `strace`） | 132 KiB / 1 MiB+4 KiB / 32 MiB+4 KiB |
| `e04_fault_counts.c` | 8.4 | `read()` 与 `mmap` 的缺页次数、fault-around | 64 MiB 文件顺序 touch = 1029 次缺页 |
| `e05_page_tables.c` | 8.6 | 稀疏访问的页表税 | 128 MiB 数据 → 131368 kB `VmPTE` |
| `e06_thp_faults.c` | 8.4 | THP 对缺页次数的影响 | 34 vs 16384（碎片化后 16388） |
| `e07_madv_free_dontneed.c` | 8.7 | `MADV_FREE` 不动 RSS，`MADV_DONTNEED` 立刻掉 | 264176 不变 vs 2032 kB |
| `e08_buddyinfo.c` | 9.4 | 抹 4 GiB 前后的 buddy 分布（THP 吃高阶块） | Normal 的 order-9: 154 → 0 |
| `e09_slab_churn.sh` | 9.14 | 5 万个空文件抬高 `Slab`，`rm -rf` 后回落 | Slab +40 MB，`SUnreclaim` +37 MB |
| `e10_userspace_slab.c` | 10.3 | 60 行用户态 slab allocator，量 28% 装不满开销 | 100 对象 → 2 个 4 KiB slab |
| `e11_trim.c` | 10.3/10.4 | glibc 不 trim 就不还；jemalloc 走 decay | 411784 kB → 2088 kB（trim） |
| `e12_arena.c` | 10.4/10.6 | 多线程小对象的分配器开销（glibc vs jemalloc） | 239800 kB vs 229208 kB |
| `e13_zero_copy.c` | 8.8 | `read+write` / `sendfile` / `copy_file_range` 对比 | 0.84 / 0.91 / 0.96 s per 512 MiB×5 |
| `e14_maps_vma.c` | 8.1 | `/proc/PID/maps` 行格式与 VMA 合并 | 1000 次 mmap 只多 2 个 VMA |
| `e15_syscall_cost.c` | 8.9 | malloc / brk / mmap 的成本量级 | 7.8 ns / 287 ns / 1424 ns |
| `e16_vma_explode.c` | 8.1 | `mprotect` 让 VMA 爆炸 | 26 → 65561 个 VMA |
| `e17_fault_cost.c` | 8.4 | THP 与 4 KiB 页的缺页成本 | 509 vs 946 ns/4K-touch |

## 需要额外参数的三个

```bash
# e04：需要一个文件（64 MiB 就够）
dd if=/dev/urandom of=/tmp/blob.bin bs=1M count=64
./e04_fault_counts /tmp/blob.bin mmap-priv
./e04_fault_counts /tmp/blob.bin read
NOHUGEPAGE=1 ./e04_fault_counts /tmp/blob.bin mmap-priv

# e13：需要一个较大的文件（page cache 预热后测的是拷贝成本）
dd if=/dev/urandom of=/tmp/big.bin bs=1M count=512
./e13_zero_copy /tmp/big.bin

# e03：需要 strace
strace -f -e trace=brk,mmap,munmap ./e03_brk_vs_mmap
```

`e12` 换分配器对比：

```bash
./e12_arena 8 0                                            # glibc，全部存活
LD_PRELOAD=/usr/lib/libjemalloc.so ./e12_arena 8 0         # jemalloc
MALLOC_ARENA_MAX=2 ./e12_arena 8 0                         # 限制 glibc arena
./e12_arena 8 1                                            # 线程结束前全 free
```

## 读数时注意

1. **THP 让数字差别巨大**。`e06`、`e17`、`e04` 的 `read` 模式都依赖"当时有没有 order-9 连续块"。
   想稳定复现 THP 生效：先确认 `grep -A1 Normal /proc/buddyinfo` 里 o9 不为 0；
   想排除 THP：程序里的 `MADV_NOHUGEPAGE` 或 `NOHUGEPAGE=1`。
2. **`VmPTE` / `PageTables` / `PageTables` 系统级数字随其他进程波动**，只看自己进程的
   `VmPTE` 更稳（`e05` 两个都打了）。
3. **`e08` 会吃掉 4 GiB**，跑完不会立刻还给系统的高阶块可能影响后续实验——这也是书里
   "THP 时好时坏"的现场。
4. **`malloc_trim` 是 glibc 专有**：jemalloc 下返回 0（no-op），别用它做跨分配器方案。
5. `e09` 用的是 `mktemp -d`（通常是 tmpfs），create/unlink 很快；如果 `/tmp` 不是 tmpfs，
   时间会长一些但结论不变。
6. 编译 `e15` **不要开优化**（Makefile 里统一 `-O0`），否则循环会被优化掉。

## 需要 root 的部分（书中只给命令，不在实验里跑）

`slabtop`、`/proc/slabinfo`、`/proc/pagetypeinfo`、`/proc/vmallocinfo` 都是 `0400/0600`，
普通用户读不到。想看 SLUB 的每 cache 细节需要 root：

```bash
sudo slabtop -o -s c | head -20
sudo cat /proc/pagetypeinfo | head -40
sudo cat /proc/vmallocinfo | head
sudo bpftrace -e 'tracepoint:kmem:kmalloc /args->bytes > 8192/ { @[kstack] = count(); }'
```