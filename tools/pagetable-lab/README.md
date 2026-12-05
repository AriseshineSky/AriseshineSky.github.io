# pagetable-lab：在自己机器上看页表

配套文章：`_posts/2026-12-05-mmu-page-table-linux.md`（§九 动手实验）。

页表本身在物理内存里，用户态**看不到表项本身**——但可以在四个层次上逼近它。这个目录给出
每一层的最小可运行代码，以及"看到的东西证明了什么"。

| 层 | 需要 root | 能看到什么 | 命令 |
| --- | --- | --- | --- |
| L0 推论层 | 否 | 哪些页 present、soft-dirty、映射粒度、页表占用 | `./run.sh` |
| L1 PFN 层 | 是 | 数据页的真实物理页帧号 | `sudo ./pagelab present 8 3` |
| L2 表项层 | 是 | 内核半区真实表项（PUD/PMD、1 GB 大页、NX/RW） | `/proc/kcore` + `gdb` |
| L3 全链层 | 是 | 自己进程的 PGD→PUD→PMD→PTE 整条链 | `drgn`（可选） |

```bash
gcc -O1 -Wall -o pagelab pagelab.c
./pagelab present 8 3     # 逐页 pagemap
./pagelab decode 0x7ffd00000000
./pagelab vma             # MMUPageSize / AnonHugePages / VmFlags
./pagelab thp 256         # 4 KB 页 vs 大页：缺页次数与 VmPTE
./run.sh                  # L0 全套 + 系统级页表账
```

## L0：pagemap / smaps / VmPTE（无需 root）

`/proc/self/pagemap` 每页 8 字节，bit 63 = present、bit 62 = swapped、bit 61 = file/shared、
bit 60 = exclusively mapped、bit 59 = uffd-wp、bit 55 = soft-dirty、bit 54:0 = PFN（非 root 恒 0）。

```
$ ./pagelab present 8 3
映射 8 页，碰了前 3 页
页  虚拟地址       present  swapped  file    softdirty pfn
0    0x7f7583917000     1        0        0       1         0
...
present 页数 3 / 8；VmPTE=44 kB，VmRSS=2036 kB
```

证明的是：`mmap` 只建 VMA，PTE 的 `P` 位还是 0；碰过才 present。`VmPTE` 是页表页的账
（本机 1 GiB 映射约 2 MiB 页表 ≈ 0.2%）。

## L1：拿到真实 PFN（root）

```
$ sudo ./pagelab present 8 3
页  虚拟地址       present  swapped  file    softdirty pfn
0    0x7f7583917000     1        0        0       1         1a3c2
```

PFN 需要对目标进程有 `CAP_SYS_ADMIN`（内核 4.0 起防 Rowhammer/信息泄露）。物理地址 =
`pfn << 12`，同页内偏移不变。

## L2：读真实页表项（root，`/proc/kcore` + gdb）

页表页的物理地址只有 MMU 和内核知道，用户态最省事的入口是 `/proc/kcore`：它把内核虚拟地址
映射成一个 ELF core，root 可以直接读。

```bash
# 1. 运行时地址（KASLR 之后要和 System.map 区分开）
sudo grep -E " (init_top_pgt|page_offset_base)$" /proc/kallsyms
#    ffffffff83824000 T init_top_pgt
#    ffff888000000000 D page_offset_base

# 2. 读顶层页表的头几项
sudo gdb -q -batch -ex 'x/8gx 0xffffffff83824000' /proc/kcore

# 3. 解码一个表项（P/RW/US/A/D/PS/G/NX + PFN）
./decode_entry.py 0x...
```

`init_top_pgt` 的低 256 项是用户半区（全 0，每个进程换成自己的），高 256 项是内核半区。
沿内核半区某项给出的物理地址（`pfn << 12` + `page_offset_base`）继续读，就能走到 PUD/PMD，
看到 `PS=1` 的 1 GB 大页——**表项里存的是物理地址**，这一点在真实数据上一眼就能确认。

注意：

- KASLR 开着时 `/proc/kallsyms` 的地址才是运行时地址（非 root 会显示 0）；
- 有些内核没开 `CONFIG_PROC_KCORE`，或开了 lockdown（`/sys/kernel/security/lockdown`），
  读 `/proc/kcore` 会被拒；
- `CONFIG_X86_PTDUMP_DEBUGFS` 打开的内核会有 `/sys/kernel/debug/kernel_page_tables`
  （人类可读的整棵内核页表 dump），本机 6.18 只开了 `CONFIG_PTDUMP`，没有这个文件。

## L3：走完自己进程的四级页表（root + drgn，可选）

```bash
pip install drgn   # 需要 root 运行时
```

```python
import drgn
from drgn.helpers.linux.sched import for_each_task

PID = 12345
prog = drgn.program_from_kernel()            # 通过 /proc/kcore 连上活内核
task = next(t for t in for_each_task(prog) if t.pid.value_() == PID)
mm = task.mm
pgd_va = mm.pgd.value_()                     # pgd 是内核虚拟地址（direct map）
base = prog["page_offset_base"].value_()     # direct map 基址

def rd(pa):
    return int.from_bytes(prog.read(base + pa, 8), "little")

def walk(va, pgd_va):
    pa = pgd_va - base                       # __pa(pgd)：虚拟 → 物理
    for shift in (39, 30, 21, 12):
        e = rd(pa + ((va >> shift) & 0x1ff) * 8)
        if not e & 1:
            return f"shift {shift}: P=0（这级没映射）"
        if e & 0x80:                         # PS：叶子大页
            return f"shift {shift}: 大页 PFN={e >> 12 & ((1 << 40) - 1):#x} flags={e:#x}"
        pa = e & ((1 << 52) - 1) & ~0xfff    # 下一级表页的物理地址
    return f"4 KB 页 PFN={pa >> 12:#x}"

print(walk(0x7f7583917000, pgd_va))
```

这就是 MMU 每次 TLB miss 做的事，只不过换成了 Python：`PGD → PUD → PMD → PTE`，每级 9 位索引。

## 已知坑

1. **PFN 读不到**：先确认是 root 且 `capsh --print` 里有 `cap_sys_admin`。
2. **`MMUPageSize` 显示 4 kB 但 `AnonHugePages` 非零**：这是 6.18 默认开启的多尺寸 THP，
   2 MB folio 由 PTE 级映射，页表页照样存在——所以"大页"不等于"页表变小"。
3. **`VmPTE` 与 `/proc/meminfo` 的 `PageTables` 对不上**：`VmPTE` 只统计有 `mm` 的进程，
   内核线程和 `init_mm` 不在里面（本机差约 4 MB）。
4. **`/proc/self/pagemap` 的 bit 与 PTE 的 bit 不是一回事**：pagemap 是内核专门导出的
   观测格式，PTE 的 `RW`/`US`/`NX` 它不暴露。
