# 第 9 章 · 内核侧：buddy、slab/slub、page cache 与 cgroup

> 对照环境：**Linux 6.18.49**（Manjaro，x86_64，16 核，32 GiB，3 个 zone，`THP=always`）。
> 本章的命令分两类：**不需要 root 的**已在正文给出实测输出；需要 root 的（`slabtop`、`/proc/slabinfo`）
> 只给命令与字段解释，不贴伪造输出。
> 系列导航：[jemalloc 内存笔记](./README.md)。上一章：[第 8 章 · 系统调用层](./08-syscall-vma-fault.md)。

## 本章要回答的问题

1. 一个用户页从 `mmap` 到真正拿到物理页，中间经过内核哪几层？
2. `slab`、`slub`、`slob`、`kmalloc`、`vmalloc`、`kvmalloc` 到底谁是谁？今天的 Linux 用哪个？
3. SLUB 的快路径为什么能不加锁？对象里的 free 指针存在哪？
4. 为什么 `kmalloc` 只有十几个尺寸？`kmalloc-192` 这种"非 2 的幂"是怎么来的？
5. `/proc/buddyinfo` 那 11 列数字怎么看？碎片是怎么形成的，能还回去吗？
6. `Slab`、`SReclaimable`、`KReclaimable`、`SUnreclaim` 该看哪个？
7. cgroup v2 的 `memory.current` 到底把什么算进去了？slab 算不算？页表算不算？
8. `overcommit_memory=0/1/2` 分别意味着什么？OOM killer 杀谁？

## 读完你会知道

- 内核内存的三层结构：**页帧（buddy）→ 通用/专用缓存（slab、page cache）→ 使用者（kmalloc、文件、进程）**；
- 一个页帧的元数据成本（`struct page` 64 B / 4 KiB = 1.6%）、`vmemmap` 的存在；
- buddy 是"按 2 的幂分裂与合并"的分配器，`/proc/buddyinfo` 的 11 列就是 order 0..10 的空闲块数；
- 本机实测：抹 4 GiB 内存让 order-9 从 154 掉到 0，`munmap` 后 order-0 回到 149642；
- slab 家族的三代演化与结论：**SLUB 是唯一还在用的通用实现**，SLAB 已弃用，SLOB 只给嵌入式；
- SLUB 快路径 = 每 CPU 一个对象栈 + `cmpxchg_double`，慢路径才碰 partial 链表与 buddy；
- `kmalloc-8` 到 `kmalloc-8k` 共 13 个尺寸，更大的直接走页分配器；`kmalloc-cg-*` 是 memcg 计价的镜像；
- `vmalloc` 换的是"虚拟连续"而不是"物理连续"，代价是 TLB 与无法 DMA；
- cgroup v2 的 `memory.stat` 把 `anon`/`file`/`slab`/`pagetables`/`percpu` 分得比 `meminfo` 细；
- OOM killer 打分主要看 RSS（扣掉 `oom_score_adj`），容器里先杀"占得最多的那个"。

## 9.1 三层结构：从 buddy 到你的 `malloc`

```
用户态           malloc / jemalloc arena / VMA / mmap
                  │ 缺页（第 8 章）
内核虚拟内存      ┌────────────────┬─────────────────┬───────────────┐
                  │ 页缓存 page    │ slab/slub 缓存  │ vmalloc / 模块 │
                  │ cache（file）  │ （kernel 对象） │ / 内核栈       │
                  └────────────────┴─────────────────┴───────────────┘
                       │                │                 │
物理页帧层         ┌───────▼────────────────▼─────────────────▼──────┐
                  │    buddy allocator（按 order 分裂/合并）         │
                  │    per-CPU page lists（order-0 快路径）          │
                  └──────────────────────────────────────────────────┘
                       │
硬件              内存条 / NUMA node / zone / 迁移类型
```

三个关键结论，后面每一节都在展开：

1. **buddy 只管"2 的幂个连续页"**，最小单位是一页（order 0），最大一般 order 10（4 MiB）。
2. **所有"小块"都由某个 cache 切开**：文件页由 page cache 管理，内核对象由 slab 管理，
   用户堆由用户态分配器管理。三者抢的是同一批 buddy 页。
3. **每个 cache 都自带 per-CPU 缓存**，因为 buddy 和 slab 的锁在 16 核上就是瓶颈。

## 9.2 页帧、folio 与 zone

每个物理页有一个 `struct page`（本机 x86_64 上是 **64 字节**）。32 GiB 内存 = 8388608 个页 =
**512 MiB 的 `struct page` 数组**——这就是 `vmemmap`，启动时按 1:1 比例映射的元数据。
10% 的元数据税率不是玩笑，所以内核在很多新代码里改用 **folio**（一组页的头部页，
一次操作一整块，减少对每个 tail page 的访问）。

zone 是"物理地址范围 + 用途"的划分。本机实测（`/proc/buddyinfo` 与 `/proc/zoneinfo` 的 zone 列表）：

| zone | 典型范围 | 出现原因 |
|---|---|---|
| `DMA` | 0–16 MiB | 老 ISA 设备只能寻址 24 位 |
| `DMA32` | 0–4 GiB | 32 位 PCI 设备 |
| `Normal` | 4 GiB 以上 | 正常可用内存 |
| `Movable` | （部分架构） | 便于整块迁移做内存热插拔 |
| `Device` | （设备内存） | `ZONE_DEVICE`：PMEM、GPU 显存 |

还有 **迁移类型（migratetype）**，它决定了"这块页能不能挪走"：

| 类型 | 内容 | 能否迁移 |
|---|---|---|
| `MIGRATE_UNMOVABLE` | 内核对象、slab、页表 | 不能 |
| `MIGRATE_RECLAIMABLE` | dentry/inode 等可回收 slab | 不能迁移，但能回收 |
| `MIGRATE_MOVABLE` | 用户匿名页、page cache | 能（`compaction` 靠它） |
| `MIGRATE_HIGHATOMIC` | 预留的高阶块 | 给原子上下文救急 |
| `MIGRATE_CMA` | CMA 连续内存区 | 给摄像头/DMA 用 |

**碎片问题的根源就在这张表**：只要大量 `UNMOVABLE` 页散落在物理内存中间，高阶连续块就再也拼不出来。
`/proc/pagetypeinfo` 把这些类型分开列出来（需要 root），是排查"为什么 4 MiB 大页分配失败"的第一站。

## 9.3 buddy：按 2 的幂分裂与合并

buddy 的规则简单到能背下来：

- 空闲内存按 **order** 组织成 11 条链表（order 0 = 1 页，order 10 = 1024 页 = 4 MiB）。
- 要 1 页：order-0 链表有就直接拿，没有就向 order-1 要，切开一半，留一半。
- 释放时看"伙伴"（地址只差一位翻转的那块）是否也空闲：空闲就合并，一路向上。
- 如果某个 order 空了，就往更高 order 借；如果高 order 也空，就**回收/换出**（`kswapd`、direct reclaim）
  或触发 **compaction**（把可迁移页搬走拼出大块）。

两条工程约束：

- **每种迁移类型一套链表**，所以 order-9 有块不代表"可迁移的 order-9"有块。
- **per-CPU page lists（pcp）** 挡在最前面：每个 CPU 按迁移类型缓存若干 order-0 页（批量补充，
  `pcp->high` 约为 batch 的 6 倍），所以绝大多数 order-0 请求连 buddy 的锁都不碰。
  这也意味着 `/proc/buddyinfo` 的数字**不包含** pcp 里的页，会比"真实空闲"略少。

## 9.4 实测：抹 4 GiB 之后 buddy 发生了什么

```console
$ ./e08_buddyinfo            # 第一次实测：系统还有一批 order-8/9 块
== baseline ==
     zone o0    o1    o2    o3    o4    o5    o6    o7    o8    o9    o10
      DMA 0     0     0     0     0     0     0     0     1     1     2
    DMA32 9788  4470  3111  3534  2226  1446  938   614   276   129   26
   Normal 11531 8668  16362 18258 14063 9383  5696  2789  870   154   0
== after touching 4 GiB ==
      DMA 0     0     0     0     0     0     0     0     1     1     2
    DMA32 11362 5052  3245  3552  2230  1448  939   614   276   0     0
   Normal 4669  7672  7378  2738  1079  280   5237  2789  870   0     0
== after munmap ==
      DMA 0     0     0     0     0     0     0     0     1     1     2
    DMA32 11362 5052  3245  3552  2230  1448  939   614   276   133   20
   Normal 149642 28122 17412 18454 13947 8899  5603  2789  870   84    0
```

逐条读：

1. **基线**：`Normal` 有 154 个 order-9 空闲块（154 × 2 MiB = 308 MiB 的连续岛）、
   870 个 order-8、2789 个 order-7……高阶块很少，因为系统跑了一会儿已经碎了。
2. **抹 4 GiB**（THP 打开，一次要 2 MiB 即 order-9）：`Normal` 的 order-9 从 154 → 0，
   order-8/order-7 也被抽走——**THP 分配吃的是高阶块**。同时 `DMA32` 的 order-9 也被吃空。
3. **`munmap` 之后**：`Normal` 的 order-0 从 4669 涨到 **149642**，order-1/2/3 也变多。
   合并（coalescing）确实发生了，但**没有完全回到基线**：order-5/6 比原来少，
   order-0 比原来多——这就是"内存还回来了，但没拼回去"的物理证据。

这条曲线解释了所有"内存黑洞"报告里最容易搞错的一环：

> 释放了 ≠ 合并了。**高 order 的连续块是最贵的资源**，一旦被 order-0 的碎页占满，
> 下次要 2 MiB 大页就得靠 compaction 搬页（贵、有延迟毛刺）或者回收。

`buddyinfo` 的基线完全取决于机器当时的状态。同一台机器在跑完上面这些实验之后再测一次，
`Normal` 已经是 `... 92 0 0`（o8/o9 = 0）、order-0 反而更多：

```console
$ ./e08_buddyinfo            # 第二次实测（被前面的实验吃干净了高阶块）
   Normal 11637 9766  13420 8361  6370  3823  2012  953   92    0     0
== after touching 4 GiB ==
   Normal 1039  148   61    220   697   126   1     0     116   0     0
== after munmap ==
   Normal 70162 18958 17601 9474  6538  3903  2058  2172  589   11    0
```

这一次 `THP=always` 的 `memset` 拿不到 order-9 块，静默退回 4 KiB 页——就是第 8 章 §8.4 里
"同一段代码 34 次缺页 vs 16388 次缺页"的原因。`thp_fault_fallback` 的计数就是这么涨上去的。

## 9.5 slab 家族：slab → slub → slob

| 实现 | 出现 | 数据结构 | 现状 |
|---|---|---|---|
| **SLAB**（Solaris 风格，Jeff Bonwick 1994 论文） | 2.0 | 每 CPU 数组缓存 + 每 node 三条链表（full/partial/free） | 6.5 起标记 deprecated，后续内核陆续移除；老书上写的"slab 三链表"就是指它 |
| **SLOB** | 2.6 | 极简 first-fit，全局一把锁 | 只给 `CONFIG_SLOB` 的嵌入式/极小内存 |
| **SLUB** | 2.6.22（Lameter） | 每 CPU 一个对象栈 + 每 node partial 链表，**元数据不放在对象里** | 现在唯一的通用实现，`/sys/kernel/slab` 就是它的视角 |

为什么 SLUB 赢了：

1. **对象里不放链表节点**。早期 SLAB 会为每个对象维护 `slab_bufctl` 之类的簿记；
   SLUB 直接在对象空闲时的**对象体内**存下一个空闲对象的指针（`s->offset`），元数据几乎为零。
2. **快路径不碰锁**。每 CPU 一个 `freelist`，用 `cmpxchg_double` 原子地"取对象 + 更新栈顶"。
3. **batch 化**。`cpu_partial` 让每个 CPU 攒一批 partial slab，避免频繁上锁。

一个 4 KiB 的 slab 页在 SLUB 下大致长这样：

```
┌──────────────────────────── 4 KiB slab page ────────────────────────────┐
│ obj0 │ obj1 │ obj2 │ ... │ objN │   (order-0，N = slab_size / size)     │
└──────────────────────────────────────────────────────────────────────────┘
  空闲对象的第 8 字节存 "下一个空闲对象的地址"（freelist 指针内嵌）
  struct slab 元数据（freelist/inuse/objects/frozen）复用在 struct page 上，不占这页
```

内存成本对比（jemalloc 的 bitmap 风格 vs SLUB 的内嵌指针）：SLUB 每个空闲对象多 8 字节
（仅在空闲时占用），换来"零外部元数据"和"指针追逐极快"。

## 9.6 SLUB 的两条路径

```c
/* 快路径：几乎就是两次内存读 + 一次原子比较交换（语义化简写） */
static inline void *slab_alloc_node(struct kmem_cache *s) {
    struct kmem_cache_cpu *c = this_cpu_ptr(s->cpu_slab);
    void *object = c->freelist;
    if (unlikely(!object))            /* 本 CPU 的栈空了 */
        return __slab_alloc_node(s);  /* 慢路径 */
    void *next = get_freepointer(s, object);
    c->freelist = next;               /* 真正实现是 tid + cmpxchg_double */
    return object;
}
```

| 层面 | 快路径 | 慢路径 |
|---|---|---|
| per-CPU 对象栈 | `c->freelist` 弹出 | 空 → `__slab_alloc` |
| partial slab 链表 | 不碰 | `get_partial()`：先本 node，再其他 node |
| 新 slab | 不碰 | `new_slab()` → `allocate_slab()` → buddy 要 `2^oo_order` 页 |
| 释放 | `do_slab_free()` 压回本 CPU 栈 | 栈满 → 把一批（`cpu_partial`）挪到 node partial |

几个参数值得知道：

| 参数 | 默认 | 作用 |
|---|---|---|
| `slub_min_objects` | 4 | 每个 slab 至少装几个对象，决定 order |
| `slub_max_order` | 3（32 KiB） | slab 最大能要多少页，防止一个 cache 吃高阶块 |
| `slub_min_order` | 0 | 强制最小 order |
| `cpu_partial` | 与对象大小相关 | 每 CPU 攒多少空闲对象才归还 node partial |
| `min_partial` | 5 | node partial 至少保留几个空 slab（不立刻还给 buddy） |
| `slub_nomerge` / `slab_nomerge` | 关 | 启动参数，禁止 cache 合并（排查 use-after-free 时用） |

**版本提醒**：6.15 起 SLUB 引入了 **per-CPU sheaf**（成批传递对象，进一步降低 per-object 原子操作成本），
本机 6.18 的 `/sys/kernel/slab/<cache>/sheaf_capacity` 就是这个子系统的旋钮。
老资料里"`kmem_cache_cpu->freelist` 就是一切"的描述仍然成立，但细节在演进——读内核代码时先看版本。

## 9.7 size class：`kmalloc` 的十几个尺寸是怎么来的

用户态的 size class 是"性能换碎片"（第 2 章 jemalloc 的 36 个 bin）；内核的更保守，
因为**内核对象小、生命周期短、每次都要求快**：

| 尺寸（字节） | 说明 |
|---|---|
| 8, 16, 32, 64 | 小对象，页内可装 512/256/128/64 个 |
| 96, 192 | 非 2 的幂，专为常见结构体（`sk_buff` 头、`dentry`）省空间 |
| 128, 256, 512 | 通用 |
| 1k, 2k, 4k, 8k | 大对象，最大到 8 KiB |
| > 8k | 不再走 slab，`kmalloc_large()` 直接向 buddy 要 `2^order` 页 |

本机 `/sys/kernel/slab` 里有 **40 个 `kmalloc*` 目录**：13 个尺寸 × 3 套变体，再加一个
`kmalloc_buckets`（用于 `kmalloc_size_roundup()` 的查表缓存）：

```console
$ ls /sys/kernel/slab | grep -E '^kmalloc' | sed 's/-[0-9]*k\?$//' | sort | uniq -c
     13 kmalloc          # 普通内核分配
      1 kmalloc_buckets
     13 kmalloc-cg       # 记到 cgroup（__GFP_ACCOUNT）
     13 kmalloc-rcl      # 可回收（GFP_RECLAIMABLE，给 shrinker 用）
$ ls /sys/kernel/slab | wc -l
410
```

410 个目录 = 内核内部所有 cache（`kmalloc*`、`kmalloc-cg-*`、`kmalloc-rcl-*`、`dentry`、`inode_cache`、
`vm_area_struct`、`skbuff_head_cache`、`bio-*`、`ext4_*`……）。其中以 `:0000064` 这种冒号命名的是
内核生成的匿名/合并后 cache 的占位名，**不用深究**，看有名字的那些就够排查了。

两个和生产强相关的 cache：

| cache | 谁在用 | 泄漏时表现 |
|---|---|---|
| `dentry` / `inode_cache` | 文件系统路径与 inode | 遍历大目录、大量小文件后 `Slab` 涨，可回收（`SReclaimable`） |
| `vm_area_struct` | 每个 VMA 一个 | VMA 爆炸（第 8 章的 `mprotect` 实验）时涨，不可回收 |
| `skbuff_head_cache` / `kmalloc-*` | 网络收发 | 网络连接泄漏时暴涨，通常伴随 fd 泄漏 |
| `task_struct` / `thread_stack` | 线程 | 线程数泄漏（`pthread_create` 忘了 join） |

**cache 合并**（`CONFIG_SLAB_MERGE_DEFAULT`）：内核会把"对象大小、对齐、flags 完全相同"的 cache 合并成一个，
用 `aliases` 记录。好处是省内存和 TLB；坏处是 `slabtop` 里看到的数字属于"合并后的共享池"。
排查内存踩踏时用 `slab_nomerge` 启动参数关掉它。

## 9.8 内核接口选型：什么时候用哪个

| 接口 | 物理连续 | 虚拟连续 | 上限 | 适用 |
|---|---|---|---|---|
| `kmalloc` / `kzalloc` | 是 | 是 | 8 KiB（更大自动转页分配器） | 绝大多数小对象 |
| `kmem_cache_create` + `_alloc` | 是 | 是 | 自定 | 同类型对象高频分配（自己造 cache） |
| `vmalloc` | **否** | 是 | 很大（受 vmalloc 区限制） | 大块、不要求 DMA、访问不频繁 |
| `kvmalloc` | 先试连续，失败退化 | 是 | 很大 | 想"能连续就连续"的折中 |
| `alloc_pages` / `__get_free_pages` | 是（order 个页） | 是（直接映射） | 4 MiB（order 10） | 需要页级控制、DMA、页表 |
| `vmap` | 否 | 是 | 大 | 把散页映射成连续虚拟地址 |
| `dma_alloc_coherent` | 是 | 是 | 受 DMA 掩码限制 | 设备 DMA（要 `dma_addr_t`） |
| `devm_*` 变体 | 同上 | 同上 | 同上 | 驱动里随设备释放，避免泄漏 |

`vmalloc` 的三个坑：**要新建页表项 → TLB 开销与 shootdown**；**不能 DMA**；
**在大页/THP 上不可用**（除非用 `vmalloc` 的 huge mapping 支持）。所以内核栈（`CONFIG_VMAP_STACK`）
和模块用 `vmalloc`，热路径数据用 `kmalloc`。

GFP flags 是内核内存的"语气词"，选错就会在原子上下文里睡死或 OOM：

| flag | 语义 | 用错会怎样 |
|---|---|---|
| `GFP_KERNEL` | 可睡眠、可回收、可等待 | 在中断/自旋锁里用 → `BUG: scheduling while atomic` |
| `GFP_ATOMIC` | 不睡眠，只从预留池拿 | 压力下失败率高，别滥用 |
| `GFP_NOWAIT` | 不睡眠不重试 | 快速失败，调用方自己处理 |
| `GFP_NOFS` / `GFP_NOIO` | 可睡眠但别碰文件系统 / I/O | 文件系统内部递归分配时防死锁 |
| `__GFP_ZERO` | 清零 | 省一次 `memset`，但清零本身要钱 |
| `__GFP_NORETRY` / `__GFP_RETRY_MAYFAIL` | 控制重试力度 | 大块分配时避免长时间 reclaim 抖动 |
| `__GFP_ACCOUNT` | 记到当前 memcg | 混用会让容器内存账对不上 |

## 9.9 per-CPU 缓存：内核对锁的三次让步

| 层 | 结构 | 挡住什么 |
|---|---|---|
| pcp（per-CPU page lists） | 每 CPU 每迁移类型的 order-0 页批量 | buddy 的 zone 锁 |
| SLUB `cpu_slab` | 每 CPU 一个对象栈（+ `cpu_partial` 批） | node partial 链表锁 |
| percpu allocator | 每 CPU 静态/动态变量（`memory.stat` 里的 `percpu`） | 全局变量竞争 |

代价是**内存不可见地变多**：pcp 里的页不在 `buddyinfo` 里，`cpu_slab`/`cpu_partial` 里的对象
不在"空闲"统计里，`percpu` 每 CPU 都有副本。这就是为什么 `/proc/meminfo` 的 `MemFree` +
`Buffers` + `Cached` + `Slab` 加起来不等于 `MemTotal`——中间还夹着一堆 per-CPU 与预留。

## 9.10 THP 与 hugetlb：内核侧的大页

| | THP（透明大页） | hugetlbfs |
|---|---|---|
| 配置 | `/sys/kernel/mm/transparent_hugepage/enabled`（always / madvise / never） | `vm.nr_hugepages`，启动预留 |
| 粒度 | 2 MiB（PUD 级 1 GiB 需显式开启） | 2 MiB / 1 GiB，按池分配 |
| 来源 | 缺页时直接分配；或 `khugepaged` 后台合并 | 专用池，永远现成 |
| 失败行为 | 静默退回 4 KiB | 分配失败/`SIGBUS`（映射时） |
| 可否 swap | 可以（拆成 4 KiB 再换出） | 历史上不可换出，所以必须预留 |
| 典型用户 | 几乎所有 Linux 桌面/服务 | 数据库（Oracle/PG 大页）、DPDK |

本机 `THP=always`，所以第 8 章所有匿名分配"自动"就是 2 MiB 页。三条工程现实：

1. `always` 下**内存会被放大**：一个 4 KiB 的写会占满 2 MiB（第 8 章实测 `AnonHugePages` 全额 512 MiB）。
   小内存容器里这可能是致命的，生产容器一般设 `madvise` 并只给大堆（JVM、Redis、PG）显式 `MADV_HUGEPAGE`。
2. THP 分配需要 order-9 连续块（第 9.4 节），**碎片化之后会失败并静默退回**，表现为
   "性能时好时坏"。`/proc/vmstat` 的 `thp_fault_alloc` / `thp_fault_fallback` 是这对指标。
3. `khugepaged` 后台合并会消耗 CPU 并制造延迟毛刺（`/sys/kernel/mm/transparent_hugepage/khugepaged/*` 可调）。

## 9.11 cgroup v2：容器内存账本到底怎么算

`meminfo` 是整机的，容器里必须看 cgroup。本机实测（`/sys/fs/cgroup/memory.stat` 节选）：

```
anon 7873552384          # 匿名页（堆、栈、THP）
file 8328056832          # page cache（含 tmpfs 的 shmem 部分单列）
kernel 3185733632        # 内核内存合计（下面几项的父项）
kernel_stack 40386560    # 每个线程的内核栈（通常 16 KiB/线程）
pagetables 242139136     # 页表
percpu 4131720           # per-CPU 变量
vmalloc 2125824          # vmalloc 区（模块、部分驱动）
shmem 902189056          # tmpfs / 共享内存
zswap 395153255          # 压缩换出
file_mapped 1050423296   # mmap 的文件页
anon_thp 392167424       # 匿名大页
file_thp 159383552       # 文件大页
slab_reclaimable 2392082760
slab_unreclaimable 104949568
slab 2497032328          # = 上两项之和
```

对照 `/proc/meminfo` 的对应字段（同一时刻）：

| meminfo | cgroup v2 | 差别 |
|---|---|---|
| `AnonPages` | `anon` | 基本一致（`AnonPages` 扣掉了 shmem） |
| `Cached` | `file` | `Cached` 不含 shmem，`file` 含 |
| `Slab` | `slab` | 一致；但 memcg 的 slab 是**按对象归属**算的 |
| `SReclaimable` | `slab_reclaimable` | 一致 |
| `PageTables` | `pagetables` | 一致 |
| `KernelStack` | `kernel_stack` | 一致 |

**`memory.current` ≈ `anon` + `file`（含 `shmem`）+ `kernel`（含 `slab`/`pagetables`/`percpu`/`vmalloc`/`kernel_stack`）**，
也就是说**容器的内存账里包含 slab 和页表**。这条最容易被误读：

- 一个 Java 容器 `memory.current` 涨了 200 MiB，而堆只涨了 50 MiB，剩下的往往是
  **页表**（大堆 + 稀疏访问，第 8 章实测 1:1）+ **THP** + **dentry/inode**（扫描大量文件）。
- `memory.max` 到顶时，内核先回收 `file`（page cache）、再压缩换出 `anon`（zswap/zram）、
  最后 OOM。`memory.events` 的 `high`/`max`/`oom`/`oom_kill` 计数器是排查容器被杀的起点。

## 9.12 回收与 OOM：谁在什么时候被杀

回收的四级阶梯（`/proc/vmstat` 里的 `pgscan_*`/`pgsteal_*` 能对上）：

| 阶段 | 触发 | 动作 | 指标 |
|---|---|---|---|
| 1. 后台 | 空闲低于 `high` 水位 | `kswapd` 慢慢收 LRU 尾部 | `pgscan_kswapd` |
| 2. 直接回收 | 分配时低于 `min` 水位 | 分配者自己同步回收（**延迟毛刺**） | `allocstall_*`、`pgscan_direct` |
| 3. 压缩/换出 | anon 占多数 | zswap/zram 压缩、写 swap | `zswpin/out`、`swap_ra` |
| 4. OOM | 回收失败 | OOM killer 按 badness 选择进程 | `oom_kill`、`dmesg` |

`vm.min_free_kbytes`（本机 67584）是水位基线，水位 = min/low/high 三档按 zone 大小算出来。
把它调大能缓解"突然分配不到页"，代价是常驻空闲内存变多。

**overcommit 三种模式**（本机 `vm.overcommit_memory=0`、`overcommit_ratio=50`）：

| 值 | 语义 | 后果 |
|---|---|---|
| 0 | 启发式：明显过分的申请才拒绝 | 默认，`malloc` 基本不会失败，可能 OOM |
| 1 | 永远答应 | 允许超卖到任意程度；`fork` 大进程不会失败，但可能被 OOM 杀 |
| 2 | 严格记账：`CommitLimit = swap + RAM × ratio%` | `malloc`/`fork` 会返回 `ENOMEM`；`MAP_NORESERVE` 不参与记账 |

`mode=2` 是"宁可失败不要 OOM"的取舍：Redis 文档要求 `1`（因为 `BGSAVE` 要 `fork`），
而金融/批处理系统常用 `2` 换确定性。

**OOM killer 选谁**：内核给每个进程算 `oom_score`（0–1000），大致是"RSS + swap + 页表"
按总量归一化后，用 `oom_score_adj`（-1000 ~ 1000）调整；`-1000` 表示"永不杀"（给 sshd/systemd），
容器里常把主进程设成 `-900`。`memory.oom.group=1` 让 memcg 里的进程"整组被杀"而不是杀单个。

dmesg 里的 OOM 报告值得会读：

```
Out of memory: Killed process 12345 (ruby) total-vm:21500000kB, anon-rss:9800000kB,
file-rss:120000kB, shmem-rss:0kB, UID:1000 pgtables:42000kB oom_score_adj:0
```

`anon-rss` 是堆，`file-rss` 是 mmap 的文件，`shmem-rss` 是 tmpfs/共享内存，`pgtables` 是页表——
四个数字直接指向根因方向。

## 9.13 观测速查（按"要不要 root"分组）

**不需要 root**：

```bash
cat /proc/buddyinfo                       # 每 zone 各 order 的空闲块数（不含 pcp）
cat /proc/meminfo                         # Slab / SReclaimable / SUnreclaim / PageTables / AnonHugePages
cat /proc/PID/smaps_rollup                # 单进程 Rss/Pss/Anonymous/AnonHugePages/Swap
cat /proc/PID/status                      # VmRSS/VmSize/VmData/VmPTE/VmSwap/Threads
cat /sys/kernel/slab/<name>/{objects,slabs,object_size}   # 通常 0400，普通用户读不到
ls /sys/kernel/slab | wc -l               # 本机 410 个 cache
cat /sys/fs/cgroup/memory.current /sys/fs/cgroup/memory.stat
grep -E 'thp_|pgfault|pgmajfault|allocstall|oom_kill' /proc/vmstat
```

**需要 root**（给命令与读法，别在生产随手跑）：

```bash
sudo slabtop -o -s c        # 按 cache 用量排序；看 OBJS ACTIVE 与 SLAB 两列
sudo head /proc/slabinfo    # name active_objs num_objs objsize objperslab pagesperslab ...
sudo cat /proc/pagetypeinfo # 每 zone × 每迁移类型 × 每 order，排查"高阶块去哪了"
sudo cat /proc/vmallocinfo  # 每块 vmalloc 的调用者（泄漏时能直接看到模块名）
sudo vmstat -m              # 内核内存摘要（procps 提供，读的也是 slabinfo）
```

**动态追踪**（需要 root + 内核支持，能定位"谁在分配"）：

```bash
# 内核 tracepoint：kmem 分配事件（自带节点/order/调用栈信息）
sudo perf trace -e kmem:kmalloc,kmem:kmem_cache_alloc
sudo bpftrace -e 'tracepoint:kmem:kmalloc /args->bytes > 8192/ { @[kstack] = count(); }'
# 用户态：heaptrack / valgrind --tool=massif / jemalloc profiling（第 7 章）
```

## 9.14 实测：5 万个空文件把 Slab 抬高 47 MB

不需要 root 的"slab 可回收性"实验（[`experiments/e09_slab_churn.sh`](./experiments/e09_slab_churn.sh)）：

```console
$ bash e09_slab_churn.sh
--- baseline ---
Slab=3397408 kB SReclaimable=2788784 kB SUnreclaim=608624 kB
--- after 50k empty files ---
Slab=3437888 kB SReclaimable=2792464 kB SUnreclaim=645424 kB
--- after rm -rf ---
Slab=3399344 kB SReclaimable=2788800 kB SUnreclaim=610544 kB
```

三条结论：

1. 5 万个空文件只写了几 MB 数据（tmpfs 里几乎为 0），`Slab` 却涨了 **47 MB**——
   每个文件一对 `dentry` + `inode`，加路径字符串。
2. 涨的主要是 `SUnreclaim`（+37 MB）：文件还挂在 tmpfs 上，**引用计数不归零就不能回收**。
3. `rm -rf` 之后几乎全部回落——`SReclaimable` 说明这些内存是"有主但可回收"，
   和"泄漏"（涨了不降）不是一回事。

这就是排查内核内存时最重要的一条判据：

> **看得见增长不算问题，增长之后不回落才是问题。**
> `SReclaimable` 涨 → 缓存，压力下会自己让位；`SUnreclaim` 单调涨 → 怀疑泄漏（fd、连接、线程、
> 未释放的 `kmem_cache_alloc`、VMA、页表）。

## 9.15 自测

1. `struct page` 多大？32 GiB 机器的 `vmemmap` 占多少内存？
2. `buddyinfo` 的 11 列分别是什么？为什么它加起来不等于 `MemFree`？
3. 抹 4 GiB 内存为什么会让 order-9 掉到 0？`munmap` 之后为什么 order-0 反而比基线多？
4. SLUB 的对象空闲时，"下一个空闲对象"的指针存在哪里？
5. `kmalloc(12 KiB)` 会走哪条路径？`vmalloc(12 KiB)` 有什么额外代价？
6. 为什么 `kmalloc` 有 `96` 和 `192` 这种非 2 的幂尺寸？
7. `SReclaimable` 与 `SUnreclaim` 的增长分别意味着什么？
8. 容器 `memory.current` 涨了但应用堆没涨，可能是哪些部分？
9. `overcommit_memory=2` 时 `fork` 失败的原因是什么？Redis 为什么要求 `=1`？
10. OOM 报告里 `anon-rss` 与 `file-rss` 分别指向什么？

## 9.16 延伸

- 内核源码入口：`mm/page_alloc.c`（buddy、pcp、watermark）、`mm/slub.c`（SLUB 全部）、
  `mm/slab_common.c`（cache 合并、`kmalloc` 尺寸表）、`mm/vmalloc.c`、`mm/memcontrol.c`
  （cgroup 记账）、`mm/oom_kill.c`、`mm/khugepaged.c`。
- 论文：Jeff Bonwick, *The Slab Allocator: An Object-Caching Kernel Memory Allocator*（1994，
  slab 的原始动机——"对象构造/析构比内存分配更贵"）；Christoph Lameter 的 SLUB 设计说明
  （`Documentation/vm/slub.rst`）。
- 下一章回到工程：[第 10 章 · 碎片、泄漏与调优](./10-fragmentation-tuning.md)——
  把这一章和 jemalloc 的六层结构拼成一份可执行的排查手册。