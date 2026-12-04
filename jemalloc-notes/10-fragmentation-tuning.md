# 第 10 章 · 工程实践：碎片、泄漏、分配器选型与调优

> 对照环境：**Linux 6.18.49** / glibc 2.4x / jemalloc 5.3.1（`/usr/lib/libjemalloc.so`）
> 与 5.2.1 release 构建（`/tmp/jemalloc-rel`），16 核 32 GiB，`THP=always`。
> 本章所有数字都是本机跑出来的，实验代码见附录清单。
> 系列导航：[jemalloc 内存笔记](./README.md)。上一章：[第 9 章 · 内核侧分配](./09-kernel-allocators.md)。

## 本章要回答的问题

1. 内核的 slab 和用户态的 jemalloc/ptmalloc，本质上是同一套设计吗？
2. `free` 之后 RSS 不降，有几种完全不同的原因？各自怎么确认？
3. 内部碎片、外部碎片、页级碎片分别在哪一层产生，怎么量？
4. 内存单调增长时，判断"泄漏"还是"缓存"的流程是什么？
5. glibc、jemalloc、tcmalloc、mimalloc 各自强在哪，后端服务怎么选？
6. 有哪些开关值得写进部署配置，哪些是迷信？
7. 一个线上服务突然 OOM/RSS 暴涨，按什么顺序查？

## 读完你会知道

- 同一个设计在两层复用：**size class / 线程（CPU）本地缓存 / slab(span) / 账本 / 衰减归还**；
- "RSS 不降"有四种真相：**碎片、未衰减的缓存、page cache、THP**，四者判据完全不同；
- 实测：glibc 400 MiB 全部 `free` 后 RSS 仍 411 MB，`malloc_trim(0)` 后 2 MB；
- 实测：jemalloc 默认 `dirty_decay_ms:10000` 下同样场景保留 127 MB，`dirty_decay_ms:0` 后 5.1 MB；
- 实测：8 线程各 200k×128 B 的存活数据，glibc 239.8 MB vs jemalloc 229.2 MB（约 5% 差）；
- 泄漏排查的正确顺序是**先分类（anon/file/slab/页表）、再定位分配点**，工具是最后一步；
- 选型的原则不是"谁最快"，而是"谁的可观测性和归还可控"；
- 值得进配置的开关不到十个，其余都是噪声。

## 10.1 同一套设计，两个世界

把第 9 章的内核结构、第 3~5 章的 jemalloc 结构、glibc 的结构并排看，会发现它们在解同一组矛盾：

| 概念 | 内核（SLUB） | jemalloc | glibc ptmalloc |
|---|---|---|---|
| 尺寸量化 | `kmalloc-8 .. kmalloc-8k` | 232 个 size class（36 个 small bin） | tcache/small/large bin + fastbin |
| 本地缓存 | per-CPU `cpu_slab` 对象栈 | 每线程 tcache（LIFO 栈） | 每线程 tcache（64 项/尺寸）+ 每线程 arena |
| 切块单位 | slab（`2^order` 页） | slab ⊂ extent | chunk（`malloc_chunk`，16 字节头） |
| 大块来源 | buddy（`alloc_pages`） | extent → `mmap`/`sbrk` | `mmap`（>128 KiB）/ `brk` |
| 空闲账本 | node partial 链表 + `min_partial` | `slabs_nonfull`/`slabs_full` + `retained` | unsorted/small/large bin + top chunk |
| 归还策略 | `discard_slab`（空 slab 还给 buddy） | `dirty → muzzy → retained` 衰减 | `malloc_trim` / `M_TRIM_THRESHOLD` / `munmap` |
| 元数据位置 | `struct page` 复用 + 对象内 freelist 指针 | 外部 rtree + `extent_t` | 对象前 16 字节 chunk 头 |
| 线程扩展 | per-CPU（天然按核分片） | arena（默认 4×CPU）+ tcache | arena（默认 8×CPU）+ tcache |

一句话总结这张表：

> **所有分配器都是"量化 + 分片 + 缓存 + 账本 + 衰减"这五件事的不同配比。**
> 内核的约束是"不能睡、不能失败、元数据要省"；用户态的约束是"多线程要能扩展、碎片要可控、RSS 要能还"。

理解了共性和差异，剩下的事就是**判断你遇到的问题属于哪一层**——这正是下一节的内容。

## 10.2 四层账本与判读决策树

同一时刻，"内存用了多少"有四个互相不能替代的口径：

| 口径 | 命令 | 回答的问题 |
|---|---|---|
| 进程 | `/proc/PID/status`、`smaps_rollup` | 这个进程占了多少虚拟/常驻/私有？ |
| cgroup | `memory.current`、`memory.stat` | 这个容器/服务占了多少，属于哪一类？ |
| 整机 | `/proc/meminfo`、`vmstat` | 机器还剩多少，谁在换出？ |
| 内核结构 | `slabtop`、`buddyinfo`、`/proc/vmstat` | 内核吃在哪，碎片到什么程度？ |

判读决策树（按这个顺序问，不要跳步）：

```
RSS / memory.current 涨了
├─ 1. file 涨（memory.stat）          → page cache：读写文件、日志、镜像层
│                                      判据：SReclaimable 高，压力下自动降
├─ 2. anon 涨（memory.stat anon）      → 应用堆：真用、泄漏、或碎片
│   ├─ smaps_rollup Anonymous 单调涨     → 泄漏或持久对象
│   ├─ Anonymous 平稳但 RSS 高           → 碎片 / THP（看 AnonHugePages）
│   └─ Pss 远小于 Rss                    → 共享（fork/COW、共享库、mmap 文件）
├─ 3. slab 涨（memory.stat slab）      → 内核对象：dentry/inode/skbuff/vm_area_struct
│                                      判据：SUnreclaim 单涨不降 = 内核泄漏
├─ 4. pagetables 涨                    → 映射太碎（VMA 爆炸）或大堆稀疏访问
├─ 5. kernel_stack / percpu 涨         → 线程数涨
└─ 6. shmem 涨                         → tmpfs、/dev/shm、匿名 MAP_SHARED
```

每一步都有"不需要 root"的替代手段，容器里尤其重要：

```bash
# 容器内也能看（cgroup v2）
cat /sys/fs/cgroup/memory.current
awk '$1=="anon"||$1=="file"||$1=="slab"||$1=="pagetables"||$1=="shmem"{print}' /sys/fs/cgroup/memory.stat
# 自己进程的账本
grep -E 'Vm(RSS|Size|Data|PTE|Swap|HWM)' /proc/self/status
cat /proc/self/smaps_rollup
```

## 10.3 三种碎片：在哪一层产生，怎么量

### 内部碎片：量化本身带来的（不可消除，只能调）

- 内核：`kmalloc(200)` 落到 `kmalloc-256`，浪费 56 B（22%）。
- jemalloc：`malloc(33)` 拿到 48 B（第 2 章）。
- glibc：chunk 头 16 B + 对齐到 16 B；`malloc(100)` 实际占 112 B。

量法：写个 slab 模拟器，直接算（本机 `e10_userspace_slab.c`，64 B 对象、4 KiB slab）：

```console
$ ./e10_userspace_slab
allocs=100 slabs=2 slab_bytes=8192 user_bytes=6400 overhead=28.0%
obj[0]=0x7f8292932040 obj[1]=0x7f8292932080 stride=64
obj[63]=0x7f8292933000 obj[64]=0x7f8292930040 (跨 slab)
```

100 个 64 B 对象实际要 2 个 slab（8192 B），28% 是"最后一个 slab 没装满"造成的——
**这就是 slab 分配的固有成本**：每多开一个 slab，就多一份"装不满"。内核用 `min_partial=5`
控制它保留多少半空的 slab，jemalloc 用 `slabs_nonfull` 堆 + `slabcur` 控制同一个人。

### 外部碎片：空闲总量够、但没有合适的洞

两种表现方式：

1. **用户态堆的空洞**：`free` 掉的块夹在两个存活块之间，无法还给内核。
2. **arena 之间不能互相借**：jemalloc 每个 arena 独立管理，A 的 `retained` 不能给 B 用。

实测（`e11_trim.c`，6400 × 64 KiB = 400 MiB，全部低于 glibc 的 `M_MMAP_THRESHOLD`，走堆）：

```console
$ ./e11_trim                                # glibc
allocated 400 MiB : RSS=411456 kB
all freed         : RSS=411784 kB           # 一块都没还
malloc_trim(0)    : 1
after trim        : RSS=2088 kB             # 一次 trim 全还
```

`free` 之后 RSS 一点没降，`malloc_trim(0)` 之后几乎全降——**这是"外部/顶chunk 碎片"最干净的证据**：
内存是空闲的（`mallinfo2().fordblks` 会显示），但 glibc 的默认策略是"留着备用"，
只有显式 trim 或撞到 `M_TRIM_THRESHOLD` 才还给内核。

### 页级碎片：buddy 的高 order 块

第 9.4 节实测：抹 4 GiB 让 `Normal` 的 order-9 从 154 掉到 0，`munmap` 后 order-0 涨到 149642，
高阶块没完全拼回来。后果是：

- THP 分配失败 → 静默退回 4 KiB（`/proc/vmstat` 的 `thp_fault_fallback`）；
- 需要 `alloc_pages(order>0)` 的内核路径（网卡 DMA 环、`vmalloc` 大块）开始重试/回收；
- `compaction` 被频繁唤醒 → 延迟毛刺。

对策（按代价从低到高）：**减少不必要的 order>0 分配**（THP 改 `madvise`）、
**给关键路径用预留池**（hugetlb、`MIGRATE_HIGHATOMIC`）、`/proc/sys/vm/compaction_proactiveness` 调大
让后台整理更积极、或者干脆**重启**（生产上"重启就好"往往是碎片，不是泄漏）。

## 10.4 "free 了 RSS 不降"的四种真相

这是被问得最多的现象，四种原因必须分开确认：

| 真相 | 判据 | 处理 |
|---|---|---|
| ① 分配器留着（未到衰减/未 trim） | `Anonymous` 平稳，`malloc_trim` 有效或 `dirty_decay_ms` 到期后下降 | 调衰减，别急着改代码 |
| ② 外部碎片（洞在中间） | `malloc_trim` 无效，RSS 长期平稳不涨 | 换分配器或减少大小混用 |
| ③ page cache / mmap 文件 | `memory.stat` 的 `file` 高，`SReclaimable` 高 | 正常行为，别动 |
| ④ THP 放大 | `AnonHugePages` 占 RSS 大部分，只写了少量字节 | `madvise` + 只给大堆 `MADV_HUGEPAGE` |

实测三种分配器在同一段"400 MiB 分配完再全部 free"的代码上的行为：

```console
$ ./e11_trim                                     # glibc，默认
allocated 400 MiB : RSS=411456 kB
all freed         : RSS=411784 kB
after trim        : RSS=2088 kB

$ LD_PRELOAD=/tmp/jemalloc-rel/lib/libjemalloc.so ./e11_trim   # jemalloc 默认 decay=10s
allocated 400 MiB : RSS=439696 kB
all freed         : RSS=127508 kB           # 已经还了一部分（大 extent 直接归还）
after trim        : RSS=127508 kB           # malloc_trim 对 jemalloc 是 no-op（返回 0）

$ LD_PRELOAD=... MALLOC_CONF=dirty_decay_ms:0 ./e11_trim       # 立刻衰减
all freed         : RSS=5076 kB
```

三个数字讲了三件事：

1. **glibc 的默认策略是"攒着"**：不 trim 就不还，这是吞吐换来的；`M_TRIM_THRESHOLD`
   只解决"顶 chunk"，中间的空洞靠 `malloc_trim` 也未必全还。
2. **jemalloc 的 `free` 有代价也有节奏**：大块（extent 级）直接归还，小块走 `dirty → muzzy` 衰减；
   默认 10 秒，所以短时间看 RSS 高是设计行为（第 5 章）。
3. **`malloc_trim` 不是通用解**：它是 glibc 的私有接口，jemalloc 返回 0（no-op）。
   跨分配器的正确做法是调各自的衰减参数，或者干脆不管（RSS 稳态不是问题）。

再看"存活数据"场景（8 线程 × 200k × 128 B ≈ 195 MB 用户数据，全部保持存活）：

```console
$ ./e12_arena 8 0                                             # glibc：RSS=239800 kB
$ LD_PRELOAD=/tmp/jemalloc-rel/lib/libjemalloc.so ./e12_arena 8 0
                                                              # jemalloc：RSS=229208 kB
$ LD_PRELOAD=/usr/lib/libjemalloc.so ./e12_arena 8 0           # 发行版 5.3.1：227612 kB
$ MALLOC_ARENA_MAX=2 ./e12_arena 8 0                           # glibc 限 arena：239764 kB
```

存活数据下 **jemalloc 的元数据与碎片开销比 glibc 低约 5%**（228 vs 240 MB）。
这不是"jemalloc 一定更省"，而是"这个负载（大量小对象 + 多线程 + 全部存活）恰好打到
glibc 每线程 arena 的碎片弱点"。换个负载（大量短命大块）结论可能反过来，
`MALLOC_ARENA_MAX` 在这个负载上也几乎不起作用（碎片在 arena 内部，不在 arena 之间）。

线程结束时**全部 free** 的对比更有意思：

```console
$ ./e12_arena 8 1                                             # glibc：RSS=15828 kB
$ LD_PRELOAD=/tmp/jemalloc-rel/lib/libjemalloc.so ./e12_arena 8 1   # jemalloc：23184 kB
```

glibc 这一次反而降得更低——因为它会在 `free` 时收缩顶 chunk、线程退出时归还整个 heap；
jemalloc 则按 `dirty_decay_ms` 的节奏慢慢还。**"谁省内存"必须绑定具体负载，否则只是信仰。**

## 10.5 泄漏排查：先分类，再定位，最后上工具

顺序不能颠倒。**一上来就 `valgrind`/`heaptrack` 是浪费**，因为一半的"泄漏"根本不在堆上。

### 第 1 步：确认是真涨还是稳态

```
# 就是看趋势：每 10 秒采一次，跑 30 分钟
while :; do date +%T; grep -E 'VmRSS|VmData|VmPTE' /proc/$PID/status | tr '\n' ' '; \
  awk '$1=="anon"||$1=="file"||$1=="slab"||$1=="pagetables"{printf "%s=%s ",$1,$2}' \
  /sys/fs/cgroup$(awk -F: '{print $3}' /proc/$PID/cgroup)/memory.stat; echo; sleep 10; done
```

判据：**阶梯式上涨（每次 GC/请求后不回落到同一水位）= 泄漏；锯齿且基线不动 = 正常。**

### 第 2 步：分类到 anon / file / slab / pagetables

见 10.2 的决策树。这一分类决定了后面用哪套工具：
anon → 用户态分配器；slab → 内核对象；pagetables → VMA/映射；file → I/O 路径。

### 第 3 步：用工具定位分配点

| 场景 | 工具 | 成本 | 备注 |
|---|---|---|---|
| C/C++/Ruby 扩展/Rust FFI | `heaptrack`、`valgrind --tool=massif` | 慢 10~50× | 只适合本地复现 |
| 任何用 jemalloc 的进程 | `MALLOC_CONF=prof:true,lg_prof_sample:19` + `jeprof` | 5~20% | 生产可用，第 7 章 |
| glibc | `LD_PRELOAD=libtcmalloc` + heap profiler，或 `mtrace()` | 中 | glibc 自身可观测性弱是它的短板 |
| 内核对象 | `sudo slabtop -o -s c`、`sudo vmstat -m`、`perf trace -e kmem:*` | 低~中 | 先看是哪个 cache 涨 |
| 内核分配点 | `sudo bpftrace -e 'tracepoint:kmem:kmalloc /args->bytes>8192/ {@[kstack]=count()}'` | 中 | 直接得到调用栈 |
| 进程未释放内存（malloc 内部） | bcc `memleak -p $PID` | 中 | 需要内核头/BPF |
| Go | `pprof` heap profile（`GODEBUG=gctrace=1` 看 GC 水位） | 低 | 堆外还要看 `runtime.MemStats.Sys` |
| JVM | `-XX:NativeMemoryTracking=summary` + `jcmd VM.native_memory` | 中 | 堆外/元空间/线程栈/GC 结构 |
| Python | `tracemalloc`、`gc.get_objects()`、`memray` | 低 | 循环引用要 `gc` 配合 |
| Ruby | `ObjectSpace` 计数、`derailed_benchmarks`、`rss_bytes` 曲线 | 低 | 常是 gem/native 扩展泄漏 |

### 第 4 步：确认因果关系

工具给出的"分配点"经常是**调用最频繁的地方**而不是**泄漏的地方**。三个交叉验证手段：

1. **压测对照**：同一请求跑 1 万次 vs 10 万次，看增长是否线性（泄漏）还是饱和（缓存）。
2. **重启对照**：重启后 RSS 回到基线但 `memory.current` 仍高 → 内存挂在 page cache 或内核对象上。
3. **canary/限额**：给可疑模块设上限（连接池、缓存条数），看曲线是否被"削平"。

## 10.6 分配器选型

| | glibc ptmalloc | jemalloc | tcmalloc | mimalloc |
|---|---|---|---|---|
| 分片 | arena（默认 8×CPU）+ tcache | arena（默认 4×CPU）+ tcache | per-thread cache（新版 per-CPU） | per-thread heap + segment |
| 大块 | `mmap`（默认 128 KiB 起，动态上调） | extent → `mmap` | span/page heap | segment → `mmap` |
| 归还 | `malloc_trim` / `M_TRIM_THRESHOLD` | `dirty/muzzy` 衰减（默认 10 s / 0） | release rate + `ReleaseFreeMemory` | purge（`MIMALLOC_PURGE_DELAY`） |
| 可观测性 | `mallinfo2`、`malloc_stats`（弱） | `mallctl` stats + heap profiling（强） | heap profiler、`GetStats` | `MIMALLOC_SHOW_STATS`（中） |
| 强项 | 零依赖、通用 | 多线程扩展 + 可观测性 + 存活对象碎片低 | 极致的分配吞吐（Google 规模验证） | 体积小、安全模式、启动快 |
| 弱项 | 多线程碎片、几乎无 profiling | 元数据比 glibc 多（小进程更明显） | 集成/调参复杂、归还激进 | 生态相对小 |
| 典型用户 | 默认 everywhere | Redis、Rails/Sidekiq、Cassandra、Rust（可选） | Google 全家桶、gRPC C++ | 对体积/安全敏感的场景 |

选型不是比 benchmark，而是回答四个问题：

1. **多线程吗？** 多线程且对象小 → jemalloc/tcmalloc 的收益明显。
2. **对象大小分布集中吗？** 集中在少数几个尺寸（网络缓冲、连接对象）→ 线程缓存命中率高。
3. **能否容忍 RSS 缓慢归还？** 不能 → 选归还激进的（mimalloc purge、tcmalloc release rate），
   或者干脆自己调衰减（jemalloc `dirty_decay_ms:1000`）。
4. **需要线上 profiling 吗？** 需要 → jemalloc（`prof:true`）几乎是唯一顺手的选项。

## 10.7 参数清单：值得进部署配置的那些

**glibc ptmalloc**（环境变量或 `GLIBC_TUNABLES`）：

| 开关 | 默认 | 作用 |
|---|---|---|
| `MALLOC_ARENA_MAX` | 8×CPU | 限制 arena 数，容器里常设 2~4 抑制碎片 |
| `MALLOC_MMAP_THRESHOLD_` | 128 KiB（动态上调至 32 MiB） | 多大的块直接 `mmap` |
| `MALLOC_TRIM_THRESHOLD_` | 128 KiB | 顶 chunk 多大才 trim |
| `MALLOC_TOP_PAD_` | 0 | 每次 `brk` 多要多少（减少 `brk` 次数） |
| `malloc_trim(0)` | — | 手动归还，定时调用或请求结束时调用 |

**jemalloc**（`MALLOC_CONF`，第 7 章有完整表）：

| 开关 | 默认 | 场景 |
|---|---|---|
| `narenas:2` | 4×CPU | 容器/小进程降低元数据 |
| `dirty_decay_ms:1000`、`muzzy_decay_ms:0` | 10000 / 0 | 想让 RSS 更快降 |
| `background_thread:true` | false | 多线程服务让衰减在后台做，减少尾延迟 |
| `tcache:false` | true | 排查"是不是缓存导致的"时关掉复现 |
| `prof:true,lg_prof_sample:19` | 关 | 线上堆采样（5~20% 开销） |
| `stats_print:true` | 关 | 退出时打快照，配合压测 |

**tcmalloc / mimalloc**：

| 开关 | 作用 |
|---|---|
| `TCMALLOC_MAX_TOTAL_THREAD_CACHE_BYTES` | 限制线程缓存总量（默认偏大，多线程下 RSS 高就调它） |
| `TCMALLOC_RELEASE_RATE` | 归还速率，调大更积极 |
| `TCMALLOC_HEAP_LIMIT_MB` | 硬上限，超了不 OOM 而是分配失败 |
| `MIMALLOC_PURGE_DELAY` | 延迟多久 purge（0 = 立刻） |
| `MIMALLOC_EAGER_COMMIT` / `MIMALLOC_ARENA_EAGER_COMMIT` | 是否预提交（省缺页，费 RSS） |
| `MIMALLOC_SHOW_STATS` | 退出时打印统计 |

**内核/容器侧**（这些往往比换分配器更有效）：

| 参数 | 建议 | 原因 |
|---|---|---|
| `cgroup memory.max` | 按 P99 峰值 × 1.3 设 | 让内核早回收而不是 OOM |
| `cgroup memory.high` | 比 max 低 10~20% | 提前限流，避免硬杀 |
| `memory.oom.group` | 关键服务设 1 | 整组退出而不是杀单个 worker |
| `THP enabled` | 大堆服务 `madvise`，小容器 `never` | 避免 2 MiB 放大（第 8、9 章） |
| `vm.overcommit_memory` | 默认 0；Redis 用 1；批处理可 2 | 见第 9.12 |
| `vm.swappiness` | 数据库 1~10，通用 60 | 减少 anon 抖动 |
| `vm.min_free_kbytes` | 按内存 1% 左右 | 水位太低会频繁 direct reclaim |
| `RLIMIT_MEMLOCK` | 用 `mlock` 就调 | 否则 `mlock` 失败（第 8 章） |

## 10.8 线上 playbook：现象 → 指标 → 根因 → 动作

| 现象 | 先看什么 | 常见根因 | 动作 |
|---|---|---|---|
| RSS 缓慢单调上涨 | `smaps_rollup` 的 `Anonymous` | 应用泄漏（缓存无上限、连接未关） | 采样 profile；给缓存设上限 |
| RSS 平稳但接近上限后被 OOM | `memory.stat` 的 `file`/`slab` | page cache 或 dentry 无法回收 | 提高 `memory.max`；避免在容器内遍历海量小文件 |
| `free` 之后 RSS 不降 | `AnonHugePages`、`malloc_trim` | THP 放大 / 分配器缓存 / 碎片 | `madvise`；调衰减；换分配器 |
| 内存没涨但被 OOM | OOM 报告的 `anon-rss` vs `file-rss` | 同机其他容器 / `shmem` 记账 | 看 `memory.stat`；查 tmpfs 与 `/dev/shm` |
| 延迟周期性毛刺 | `/proc/vmstat` `allocstall`、`pgscan_direct` | direct reclaim、THP 失败、compaction | 提高 `min_free_kbytes`；`THP=madvise`；`memory.high` 限流 |
| `fork` 失败 `ENOMEM` | `vm.overcommit_memory`、`CommitLimit` | `mode=2` 记账不足 | 改回 0/1，或用 `MAP_NORESERVE` |
| `mmap` 失败 `ENOMEM` | `vm.max_map_count`、VMA 数 | VMA 爆炸（JIT/线程多/JVM） | 调大 `max_map_count`（Redis/JVM 常见） |
| 容器内存涨得比堆快 | `memory.stat` `pagetables` | 大堆稀疏访问 + 页表税（实测 1:1） | 预热（`MAP_POPULATE`/touch）、减少映射数 |
| 内核内存只涨不降 | `slabtop` 的 `SUnreclaim` | fd/连接/线程泄漏、内核模块、`kmem_cache` 未释放 | 定位 cache；查 fd 数（`/proc/PID/fd`）与线程数 |

两条通用的"急救"动作，代价从低到高：

1. **重启**（真的有用：释放碎片、回收 slab、重置 THP），但要同时保住现场数据（`smaps`、`slabtop`、OOM 报告）。
2. **扩容/提高限额**，同时给曲线加监控——不加监控的扩容只是把事故推迟到下一次。

## 10.9 容量规划：给内存装护栏

| 运行时 | 护栏 | 说明 |
|---|---|---|
| 容器 | `memory.max` + `memory.high` + `oom.group` | 硬限 + 软限 + 整组杀 |
| Go | `GOMEMLIMIT` | 软上限，让 GC 提前工作；配合 `debug.SetMemoryLimit` |
| JVM | `-XX:MaxRAMPercentage=75` + `-XX:MaxMetaspaceSize` + `NMT` | 堆外也必须留出空间（线程栈、GC 结构、code cache） |
| Ruby/Rails | jemalloc + `WEB_CONCURRENCY` 按"每 worker RSS × 并发" | Puma worker 数不是越多越好；fork 前 `GC.start` + `compact` |
| Ruby Sidekiq | 并发 × 单 job 峰值 + jemalloc | 大对象 job 会让 RSS 阶梯上涨，配 `dirty_decay_ms` 更快归还 |
| Python | `PYTHONMALLOC`、worker 数 × 单进程峰值 | 多进程靠 OS 回收比逐进程调优更可靠 |
| Redis | `maxmemory` + `maxmemory-policy` + `overcommit=1` | fork 做 RDB/AOF rewrite 时内存会翻倍（COW） |
| PostgreSQL | `shared_buffers`（25%）+ `work_mem` × 连接数 | `work_mem` 是最容易超卖的一项 |

一条经验法则：**内存安全余量 = 峰值 RSS 的 30%，并且必须包含"fork 时 COW 翻倍"与"THP 放大"两种情况。**
Ruby/Redis 的线上事故里，"fork 之后内存翻倍"和"THP 让 4 KiB 变 2 MiB"各占相当比例。

## 10.10 速查表

```bash
# 进程
grep -E 'Vm(RSS|Size|Data|PTE|Swap|HWM)' /proc/PID/status
cat /proc/PID/smaps_rollup
cat /proc/PID/smaps | grep -E '^(Rss|Pss|Shared_Dirty|Private_Dirty)' | sort | uniq -c
# 容器
cat /sys/fs/cgroup/memory.current
grep -E '^(anon|file|slab|pagetables|shmem|kernel|percpu|vmalloc)' /sys/fs/cgroup/memory.stat
cat /sys/fs/cgroup/memory.events
# 整机
grep -E 'MemTotal|MemFree|MemAvailable|AnonPages|AnonHugePages|Slab|SReclaimable|SUnreclaim|PageTables|Cached|Shmem' /proc/meminfo
cat /proc/buddyinfo
grep -E 'pgfault|pgmajfault|thp_fault|allocstall|oom_kill|pgscan_direct' /proc/vmstat
# 内核对象（root）
sudo slabtop -o -s c | head -20
sudo cat /proc/vmallocinfo | head
# 分配器
MALLOC_CONF=stats_print:true ./prog            # jemalloc 退出时打 stats
LD_PRELOAD=libjemalloc.so MALLOC_CONF=prof:true,lg_prof_sample:19 ./prog
mallinfo2()                                     # glibc
```

## 10.11 自测

1. `free` 之后 RSS 不降的四类原因分别怎么确认？
2. `malloc_trim(0)` 对 jemalloc 为什么无效？替代手段是什么？
3. 为什么"存活对象多 + 多线程 + 小对象"时 jemalloc 通常比 glibc 省？
4. 一个服务 `memory.current` 涨 300 MB，`anon` 只涨 80 MB，剩下的最可能在哪？
5. 排查泄漏时为什么"先分类"比"先上 valgrind"重要？
6. `MALLOC_ARENA_MAX` 调小为什么能降 RSS？代价是什么？
7. Redis 为什么要求 `vm.overcommit_memory=1`？
8. 容器里 `THP=always` + 小堆应用，可能出什么问题？
9. 页表税在什么负载下会到"数据:页表 = 1:1"？
10. 你负责的服务的"内存安全余量"应该按什么算？

## 10.12 延伸

- 与本系列的关系：第 1~7 章讲**一个分配器怎么做**，第 8~9 章讲**它脚下是什么**，本章讲**怎么在工程上用它**。
- 可继续深入的方向：
  - `ptmalloc` 源码（glibc `malloc/malloc.c`）—— 对照 10.1 的表格逐行读，能解释 10.4 的所有现象；
  - tcmalloc 的 `HugePageFiller` 与 per-CPU cache（近年重写），是"jemalloc 思路 + 大页"的另一条路线；
  - `memcg` 的 slab 记账（`obj_cgroup`）—— 容器里"内存没涨但被限制"的常见来源；
  - eBPF：`kmem:*` tracepoint + `memleak`，把"谁在分配"变成可观测指标；
  - 真实事故复盘：GitHub 的 `unicorn` 内存、Shopify 的 jemalloc 调优、Cloudflare 的 THP 经历，都值得对着本章的 playbook 读一遍。