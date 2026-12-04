# 03 · Database Storage I（数据库存储 之一）

> CMU 15-445/645 · Fall 2025 · Lecture #03 · 2025-09-03
> 官方：[slides](https://15445.courses.cs.cmu.edu/fall2025/slides/03-storage1.pdf) · [notes](https://15445.courses.cs.cmu.edu/fall2025/notes/03-storage1.pdf) · [video](https://www.youtube.com/watch?v=PRLXdIMJhOg)
> 本地原文：`raw/text/notes-clean/03.txt` → 逐字重排；字幕 `raw/text/transcript-clean/03.txt`

**一句话**：disk-oriented DBMS 把数据库当成「一堆定长 page 的文件」，page 是磁盘与内存之间搬运的最小单位，slotted page 解决变长 tuple 的页内布局，RID 把逻辑 tuple 绑到物理位置。这一讲回答「一个字节从磁盘到 CPU 要穿过几层结构」。

## 1. 问题从哪来

前提是数据量超过内存。DBMS 假设主存放位置是非易失磁盘（HDD、SSD、网络存储），每次操作都要先搬进内存再算——Von Neumann 架构的直接后果。

两类存储的差别不只是快慢，而是**寻址粒度**：DRAM 字节可寻址；non-volatile 块可寻址，读一个字节也要先把整个 4 KB 块读进来。于是「读多少」不由你要什么决定，而由块大小决定。

延迟量级（slides 延迟表，单位 ns）：L1 1、L2 4、DRAM 100、SSD 16,000、HDD 2,000,000、网络存储 50,000,000、磁带 1,000,000,000。另一组口径：随机 IO 80-100 微秒，顺序 IO 10-100 微秒。结论很直接——尽量顺序读、一次多读，这就是 extent（一次分配多个连续页）的理由。

## 2. 核心机制

### 2.1 为什么不用 mmap

最省事的方案是 `mmap` 让 OS 页缓存替我们管页。notes 明确反对：page fault 会阻塞线程，而 DBMS 不知道哪些页在内存；OS 可在任意时刻刷脏页，破坏事务对写入顺序的要求；访问可能触发 `SIGBUS`；还有 OS 内部结构竞争与 TLB shootdown。`madvise`、`mlock`、`msync` 只能局部补救。

### 2.2 文件、页、页号

数据库是磁盘上的一个或多个文件，切成定长 page，每页有唯一 page ID；多文件时需间接层把 page ID 映射到 (file, offset)。三种页不能混：hardware page（通常 4 KB，设备保证原子写）、OS page（4 KB，x64 另有 2 MB/1 GB 大页）、database page（notes 写 1-16 KB，slides 写 512 B-32 KB）。

页大小是权衡：读密集负载倾向大页（1 MB 以上），一次读进更多 tuple；写密集负载倾向小页（4-16 KB），因为**改一个字节也要写整页**。database page 大于 hardware page 时，一次页写不再原子，崩溃可能留下半个页。

### 2.3 Heap file 与 page directory

heap file 是无序页集合，支持 create/get/write/delete page 与遍历。定位靠 `offset = page_id * page_size`，但删页留洞，所以需要 page directory 记录每个对象的页在哪并与数据页同步；目录还维护空闲空间、空闲页链表、页类型。Replication 不在这一层，通常在文件系统之下（RAID）或之上（逻辑副本）。

### 2.4 页内布局：slotted page

每页有 header：页大小、checksum、版本、事务可见性、压缩与 schema 信息；有些系统（Oracle）要求页自包含。

最朴素的 tuple-oriented 布局是「记 tuple 数量，新 tuple 追加到末尾」。删除会留洞，变长属性无法原地扩展，页很快假满。通用解法是 slotted page：

```
+------------------------------+ offset 0
| Header: nslots | free_start | free_end | checksum | flags |
+------------------------------+
| slot[0] --> 8120             |  slot array 从低地址向高地址生长
| slot[1] --> 8096             |
| ...            free space    |
| ...                          |
| tuple[1]                     |  tuple data 从高地址向低地址生长
| tuple[0]                     |
+------------------------------+ offset 8192
```

插入时 slot 往后长、tuple 从页尾往前长，相遇即页满；删除只标记墓碑，不搬数据；碎片攒到阈值才 compaction。代价是访问多一次间接寻址，换来 O(1) 删除与变长支持。

```cpp
struct PageHeader {
  uint16_t nslots;      // 已用 slot 数
  uint16_t free_start;  // slot array 末尾
  uint16_t free_end;    // tuple 区起始
  uint32_t checksum;
};
// 插入：free_end -= len; memcpy(page + free_end, tuple, len);
//       slot[nslots++] = free_end;
// 删除：slot[i] = TOMBSTONE;  // 空间等 compaction 才回收
```

### 2.5 RID 与 tuple 布局

record id 表示物理位置，通常是 (file id, page id, slot num)，大小 4-10 字节（slides：TID 4、CTID 6、ROWID 8、ROWID 10）。多数系统不把 RID 存进 tuple；SQLite 例外，`ROWID` 是隐藏主键。**应用不能依赖 RID**：页重组、tuple 迁移后它就变了。

tuple 是带 header 的字节序列：header 存并发控制的可见性信息与 NULL bitmap，**不存 schema**（schema 在 catalog 里）。属性一般按建表顺序存放，但必须 word aligned，否则 CPU 访问未对齐地址有额外代价。两种对齐手段：padding（补空位）与 reorder（把 64-bit 属性提前，减少空洞）；reorder 省空间但要维护「逻辑列号到物理偏移」的映射。

变长值（VARCHAR/BLOB）有两种存法：页内「长度 + 数据」，或页内只存指针、数据放 overflow page。超页值必须溢出：PostgreSQL 叫 TOAST（阈值 2 KB），MySQL 是「超过页大小一半」，SQL Server 是「超过页大小」。外部文件存储（Oracle BFILE、SQL Server FILESTREAM）连持久性与事务保证都没有。

### 2.6 数据表示

整数按 C/C++ 原生格式。浮点按 IEEE-754，不精确但 CPU 有指令支持、通常更快；`0.1 + 0.2` 在 20 位精度下是 `0.30000001192092895508`，所以金额必须用 NUMERIC/DECIMAL。定点数用「精确变长二进制 + 元数据」，PostgreSQL 的 `numeric` 用 `ndigits / weight / scale / sign / digits` 描述。时间类型是 32/64 位整数，存 Unix epoch 以来的毫秒或微秒。

NULL 三种表示：header 的 **null bitmap**（行存最常见）、**特殊值**（如 `INT32_MIN`，列存常见）、**每属性一个 flag**（一位也要补齐到 word，最浪费）。

## 3. 对比与权衡

| 页内布局 | 变长 tuple | 删除代价 | 空间利用率 | 什么时候选它 |
|---|---|---|---|---|
| 追加式（num tuples） | 不支持，变长会互相覆盖 | 留洞，无法复用 | 随删除线性下降 | 只读、定长、一次性导入的数据 |
| slotted page | 支持，slot 间接寻址 | O(1) 标记删除 | 要 compaction 才回到高位 | 通用 OLTP 行存，绝大多数系统 |
| log-structured | 支持，只追加 | O(1) 追加墓碑 | 靠后台 compaction | 写密集（第 05 讲展开） |
| index-organized | 按键排序存放 | 随 B+Tree 删除 | 高，无独立堆 | 全表按主键访问（第 05 讲展开） |

## 4. 关键数字

- hardware/OS page 通常 4 KB；database page 在 notes 是 1-16 KB，slides 是 512 B-32 KB。
- 随机 IO 80-100 微秒；顺序 IO 10-100 微秒。
- RID 4-10 字节；TOAST 阈值 2 KB。
- 延迟表：DRAM 100 ns、SSD 16,000 ns、HDD 2,000,000 ns。
- PostgreSQL 默认 8 KB 页、InnoDB 默认 16 KB 页属工程默认值，notes 未给出。

## 5. 工程视角

**page 既是 IO 单位，也是校验单位**。PostgreSQL 默认 8 KB 页，页头有 `pd_lsn`（最后一次修改的 WAL 位置）、`pd_checksum`、`pd_lower/pd_upper`（正是 slotted page 的 free_start/free_end）。用 `pageinspect` 能直接看：

```sql
SELECT * FROM page_header(get_raw_page('orders', 0));
SELECT lp, lp_off, lp_flags FROM heap_page_items(get_raw_page('orders', 0)) LIMIT 5;
```

`lp_off` 是 slot 指向的 tuple 偏移，`lp_flags` 为 0 表示该 slot 已删除（墓碑），页内碎片由此可观测。

**ctid 是 RID，会变**。PostgreSQL 的 `ctid = (page, slot)`；`UPDATE` 产生新版本 tuple，可能落到另一页，旧 ctid 失效。分页用 ctid 做游标，在更新频繁的表上会漏行或重复——物理地址不能当业务键。

**行太大就多一次 IO**。带大 TEXT 的表，点查先读主堆页拿 TOAST 指针，再去 TOAST 表读数据块。症状是 `EXPLAIN (ANALYZE, BUFFERS)` 里 `shared read` 高于返回行数对应的页数。

**fillfactor 决定页内预留空间**。PostgreSQL 可设 `fillfactor=90`，留 10% 给同页更新（HOT update），避免每次更新都写新页并改全部索引。监控 `n_tup_hot_updates / n_tup_updates`，偏低说明 fillfactor 太小或索引列频繁更新。

**InnoDB 的表就是主键 B+Tree**，叶子页存整行，二级索引叶子存主键值而非 RID，所以回表是「按主键再查一次聚簇索引」；这也是 InnoDB 主键要短的原因——每个二级索引都复制一份。

可执行建议：先确认行宽与页大小是否匹配。平均行宽接近页大小时一页只放一两行，顺序扫描 IO 效率极差，应垂直拆分或改列存。

## 6. 常见误区

1. **「页越大越好」** → 写放大也按页算，改一行写整页；写密集负载上大页让刷盘量成倍增长。
2. **「删除行就释放空间」** → slotted page 只标记 slot，空间要 compaction 才回收；大量删除后表文件不缩小。
3. **「RID 可以当稳定主键」** → 页重组、tuple 迁移后 RID 会变，只有逻辑主键稳定。
4. **「float 能存金额」** → IEEE-754 不精确，累加会漂移；必须 NUMERIC/DECIMAL 或整数存最小单位。
5. **「mmap 更省事」** → 失去刷盘顺序控制与故障处理能力，page fault 还会阻塞线程；生产级 DBMS 基本不用它管写路径。

## 7. 自测

**Q1. 为什么「随机访问慢」会改变 DBMS 的数据结构选择？**

<details>
答案：随机 IO 80-100 微秒、顺序 IO 10-100 微秒，差一个量级；B+Tree 与 heap file 都刻意让相关数据物理连续，并用 extent 一次分配多页，把随机写摊成顺序写。
</details>

**Q2. slotted page 的 slot array 与 tuple 为什么从两端相向生长？**

<details>
答案：slot 数量与 tuple 大小都不固定，两端生长让空闲空间始终是一整块连续区域，插入只需比较 free_start 与 free_end，相遇即页满。
</details>

**Q3. 删除一条 tuple 后页内发生了什么？为什么表文件不缩小？**

<details>
答案：slot 被标记为墓碑，tuple 字节还在；空间要等 compaction 重排才回收，且回收只在页内，不把页还给文件系统。
</details>

**Q4. database page 大于 hardware page 时为什么需要额外机制？**

<details>
答案：设备只保证 hardware page（通常 4 KB）的写原子性；更大的页写到一半崩溃会留下半新半旧的页，需要 WAL/doublewrite 来检测与恢复。
</details>

**Q5. 行存为什么用 null bitmap 而不是每属性一个 flag？**

<details>
答案：一位 flag 也要按 word 对齐补齐，n 个属性浪费大量字节；集中到 header 的 bitmap 只占 n 位，读取一次位运算即可。
</details>

**Q6. 变长字段超过页大小会怎样？代价是什么？**

<details>
答案：存到 overflow page（TOAST、MySQL overflow），tuple 内只留指针。代价是每次读取多一次间接 IO，更新大字段可能重写整条溢出链。
</details>

## 8. 与其它讲的关系

- **依赖**：第 01 讲的 relation/tuple 提供逻辑单位，本讲把它落到字节。
- **被谁用**：第 04 讲的 buffer pool 以 page 为单位换入换出，page table 的 key 就是本讲的 page ID；第 05 讲继续讲 log-structured 与 index-organized；第 06 讲列存把「页内按行切」翻转成「按列切」；第 07 讲 B+Tree 的节点就是一个 slotted page。
- **对照**：Project #1 的 `Page`、`Slot`、`RID` 对应本讲的 slotted page、slot array 与 header。

## 9. 术语速查

- `page` — 页 — 磁盘与内存间搬运的定长单位。
- `frame` — 帧 — buffer pool 里装一页的内存槽位。
- `page directory` — 页目录 — page ID 到文件位置的映射。
- `heap file` — 堆文件 — 无序存放 tuple 的页集合。
- `slotted page` — 槽页 — header + slot array + 从尾部生长的 tuple 区。
- `RID` — 记录标识 — (page_id, slot_num)，物理地址，会变。
- `overflow page` — 溢出页 — 存放超过一页的大字段。
- `TOAST` — 大字段外置 — PostgreSQL 的超页值存储机制。
- `word alignment` — 字对齐 — 属性起始地址按字长对齐。
- `extent` — 区段 — 一次连续分配的多个页。
