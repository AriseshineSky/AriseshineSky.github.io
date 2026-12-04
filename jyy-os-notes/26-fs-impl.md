# 26 · 文件系统实现

**一句话：** 文件系统就是块设备上的一个数据结构，而一次 `write` 要改好几个位置，于是必须用日志把多写变成原子操作。

> 视频：[26 - 文件系统实现和崩溃一致性](https://www.bilibili.com/video/BV12EV66bErd/)
> 讲义：[lect26.md](https://jyywiki.cn/OS/2026/lect26.md)
> 专栏：[jyy 操作系统原理 2026](/learning/jyy-os/)

## TL;DR

- 文件系统只需要两个原语：`bread`（按块读）和 `bwrite`（按块写）。任何实现了 `struct fuse_operations` 的东西都是文件系统，procfs、sysfs 都算。
- FAT 用一张 `cluster_t fat[4096]` 的链表表示文件，小磁盘够用；UNIX 把顶点（inode）和边（目录项）分开，用 bitmap 分配，ext2 再用 12 个直接指针加三级间接索引兼顾大文件。
- 崩溃一致性的难点不是掉电，而是**多位置写入**加上存储系统的乱序执行（HDD 磁头调度、SSD FTL），`bread`/`bwrite` 实际上是一个 relaxed memory model。
- 解法只有一条：先 append-only 地记录操作历史，再改实际数据结构。这就是 write-ahead log，`TxBegin` → 操作 → flush → `TxEnd`。
- 应用程序同样有崩溃一致性问题。`fsync` 同步数据和全部元数据，`fdatasync` 只同步取回数据所必需的元数据；“写临时文件 + `rename`” 不加 `fsync` 依然不是 crash safe。

## 1. 需求：块设备上放一个数据结构

块设备只是一个“按块访问的字节序列”，接口就两个：

```c
void bread(int blkno, void *buf);   // load
void bwrite(int blkno, void *buf);  // store
void bsync(void);                   // __sync_synchronize
```

真实设备可能是 GPT 分区表切出来的 `/dev/nvme0n1p1`，也可能是 LVM 的 PV→VG→LV 三层映射，或者 NVMe namespace。虚拟化之后，块设备的边界可以很随意。

代价是读写放大：更新一个字节（比如修改时间）也要 `bread` 一块再 `bwrite` 一块，写放大在 SSD FTL 上可能到几万倍。缓解办法是缓存——在内存里留一份，`bread`/`bwrite` 先访问 cache，异步 write back；locality 也帮了忙，把相近文件的 metadata 放在一起。

设计前先做需求分析和统计观察：要持久化文件数据、metadata（name、size、permissions、timestamps）、目录结构；而实际上大多数文件很小（约 2K），少数大文件占了大部分空间，目录通常不超过 20 项，文件系统大约半满。

于是核心问题只有三个：metadata 怎么存、文件内的 virtual→physical 映射用什么数据结构、目录怎么实现。

## 2. FAT：小磁盘的无奈选择

5.25 英寸软盘单面只有 160 KiB，320 个 512B 扇区，任何复杂结构都太奢侈。FAT 的做法是把磁盘切成 cluster（sector 的 2^k 倍，`BPB_SecPerClus`），然后用一张表把 cluster 串成链表：

```c
cluster_t fat[4096];   // FAT-12；0 = free，-1 = EOF
```

文件就是链表，目录就是 `struct dent entries[0];` 这样的“目录文件”，文件名锁死 DOS 的 8+3（`AUTOEXEC.BAT`）。代价：碎片化的大文件 `lseek` 会产生显著读放大，不支持硬链接，长文件名只能打补丁。

## 3. UNIX 的分离：inode、bitmap、目录

UNIX 的选择是把图的顶点和边分开存：

- **inode**：Mode、Links、User/Group、Size、时间戳、索引信息。`fstat` 直接返回 inode 内容，这在 FAT 上很难做。
- **bitmap** 分配空闲块，比 FAT 的链表有更好的 locality。
- **索引**用联合数据结构做快慢路径：ext2 是 12 个直接指针 + 1 个 indirect + 1 个 double indirect + 1 个 triple indirect。代价是 inode 变大。
- **目录**本质是 `using dent = map<string, inode_t>;`，天然支持硬链接。

```c
// ext4 的小优化：<= 60B 的符号链接直接塞进 inode，不占数据块
```

`debugfs` 能在用户态把目录的原始数据结构 dump 出来，甚至渲染成图——这是理解“符号链接到底存在哪”的最快办法。

## 4. 崩溃一致性：multi-write 与乱序

一次 `write(fd, buf, 4096)` 追加写，要动三个位置：

```c
bwrite(d-bitmap);   // 分配数据块
bwrite(data);       // 写入数据
bwrite(iblock);     // 更新 size、time、索引
```

崩溃可能发生在任意两条之间，于是出现“数据块分配了但 inode 没指向它”“inode 变大了但数据块是垃圾”这类中间态。更糟的是层次化存储：block cache → queue（DMA）→ 存储系统上的计算机 → queue，每一层都按自己认为最优的顺序写入，磁盘掉电时写入顺序没有任何保证。

这就是为什么 FSCK 存在：根据磁盘上已有的 G(V,E)，恢复出“最可能”的数据结构。这是个算法题，而且 fsck 自己也可能 crash。教训是“先挣钱，后还债”——数据丢失、目录损坏、文件系统挂不上，然后送去修电脑。

## 5. 日志：append-only 换原子性

重新理解数据结构，有两个视角：

| 视角 | 做法 | 崩溃安全性 |
| --- | --- | --- |
| 存储实际数据结构 | 链表、树，直接原地改 | multi-write，crash unsafe |
| append-only 记录历史操作 | WAL / redo log | 可随时重放重构 |

文件系统的 write-ahead log 就是后者：

```text
写 TXBegin; operations        → flush，等数据落盘
写 TxEnd                      → flush，等 TxEnd 落盘
数据落盘 happens-before TxEnd 落盘
checkpoint：replay(operations) 写进文件系统，回收日志空间
```

崩溃后 fsck 只要 `replay(operations)` 就能恢复。工程上的三个技巧：批处理（xv6、jbd 把多次系统调用的 Tx 合并，jbd 定期 write back）、checksum（ext4 不再标 `TxBegin`/`TxEnd`，直接记 Tx 长度和校验和，顺带检查日志完整性）、只对 inode 和 bitmap 做 journaling（数据占写入绝大部分，这样只保证目录结构一致，数据可能丢）。

同一套思想在别处也出现：LSM-Tree 只有 MemTable 可写，带 WAL，写满就 flush 成 immutable SSTable，结构不好就 merge，小的树 override 大的树。

## 6. 应用程序的一致性：fsync 与 rename

metadata journaling 意味着下面这段看起来天衣无缝的代码仍然 crash unsafe：

```python
Path("a.txt.tmp").write_text(...)
unlink("a.txt")
rename("a.txt.tmp", "a.txt")
```

因为文件内容可能还躺在 cache 里，而 rename 已经进了日志。同步原语有三档：

| 调用 | 范围 | 代价 |
| --- | --- | --- |
| `sync()` | 所有文件系统的所有数据 | performance bug，只在关机/命令行用 |
| `syncfs(fd)` | fd 所在的整个文件系统 | 中 |
| `fsync(fd)` | 文件 data + 全部 metadata | 重 |
| `fdatasync(fd)` | 文件 data + 取回数据必需的 metadata（size、索引） | 最弱但仍可控 |

所以正确的写法是写入后 `fsync` 临时文件，`rename` 之后再 `fsync` 目录。讲义还提到一个实践：用 `strace` 追踪程序对数据文件的写入和 fsync 系列调用，生成 trace 再用 LLM 判定是否存在不一致——crash consistency checker。

## 自测

1. 为什么 `fstat` 在 ext2 上很快，在 FAT 上很麻烦？
   <details><summary>答案</summary>

   ext2 的 size、mode、时间戳、链接数都在 inode 里，`fstat` 直接读内存中已缓存的 inode 即可。FAT 把文件的块链存在全局的 FAT 表里，文件的“大小”要靠遍历链表数出来，metadata 没有集中的落点。

   </details>

2. ext2 为什么要“12 个直接指针 + 三级间接”这种混合结构？
   <details><summary>答案</summary>

   统计上大多数文件很小，12 个直接指针能让小文件不做额外间接块读取（快路径）；大文件则靠间接块把可寻址范围指数级放大（慢路径）。这是用“读取时多一次间接”换“inode 不必为最坏情况预留空间”。

   </details>

3. 只对 inode 和 bitmap 做 journaling，崩溃后能保证什么、不能保证什么？
   <details><summary>答案</summary>

   能保证目录结构和文件系统元数据自洽，`fsck` 之后仍然可挂载、文件仍可见。不能保证刚写入的文件内容还在——数据块不在日志里，崩溃时可能丢。用 `fsync`/`fdatasync` 才能把数据本身钉到盘上。

   </details>

4. 为什么 `TxEnd` 必须等到前面所有数据 flush 完才能写？
   <details><summary>答案</summary>

   日志的语义是“看到 `TxEnd` 就说明整个事务已经完整落盘”。如果 `TxEnd` 先落盘而部分操作还在 cache 里，崩溃后 replay 会依据一个不存在的事务重建数据，反而制造不一致。所以数据落盘必须 happens-before `TxEnd` 落盘。

   </details>

5. 把数据结构和它的历史都 append-only 地写下来，为什么反而更快？
   <details><summary>答案</summary>

   因为现代存储（SSD、SMR、LSM）最擅长顺序追加写，随机原地改要付出擦除、写放大和寻道的代价。日志把随机写变成顺序写，代价只是多写一份加定期 checkpoint；batch 之后这份额外开销可以被摊薄。

   </details>

## 与实验 / 前后讲的关系

- 23 讲给出块设备抽象，24–25 讲给出文件系统 API，本讲把它们接上：API 之下是 inode、bitmap、目录块和日志。
- 与 lab：本讲对应 M8、M9。M8 只给 `bread`/`bwrite`，要复现的是本讲前半段——superblock 布局、空闲块管理、文件索引、目录项；M9 才要求在被任意时刻 kill 的前提下仍然一致，那时唯一可行的手段就是本讲的 WAL：先写日志、flush、写 `TxEnd`、再 checkpoint。
- 27 讲是本讲的直接延伸：数据库把“日志 + 恢复”做成通用产品，并额外加上并发控制。
- 讲义阅读材料是 OSTEP 第 40 章 File System Implementation、第 41 章 Locality and The Fast File System、第 42 章 Crash Consistency、第 43 章 Log-Structured File Systems。