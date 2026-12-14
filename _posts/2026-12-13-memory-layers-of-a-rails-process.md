---
title: "Rails 进程的内存分层：从页框到 Sidekiq 的六层账本"
date: 2026-12-13 01:10:00 -0600
categories: [ruby, gc]
tags: [ruby, rails, memory, gc, jemalloc, glibc, puma, sidekiq, cgroup, rss]
description: >-
  "内存涨了"不是一个问题，是六个问题。内核页框、用户态分配器、CRuby GC、应用对象、
  进程模型、观测工具，每层的负责人、单位、旋钮和故障形态都不一样。本文给一张六层总表、
  一条请求的逐层分配路径、两个可计算的账本，以及"症状 → 层"的排查表和每层速查旋钮。
---

> 这是一篇**索引型**文章：六层里每一层的内部机制，站内都已经有逐行读源码的专栏，这里只做三件事——**分层、记账、归因**。深读入口在每节表格里。
> 相关：[CRuby GC 源码研究](/learning/ruby-gc/)、[jemalloc 与内存管理研究](/learning/jemalloc/)、[分配器阅读笔记（glibc × musl × jemalloc）](/learning/malloc/)、[Sidekiq 从入门到精通](/learning/sidekiq/)、[Ruby / Rails 线程安全](/learning/ruby-thread-safety/)、[上篇：Rails 为什么该换 jemalloc](/posts/rails-jemalloc-theory-and-experiments/)。

"内存涨了"这句话至少能拆成六种完全不同的问题：内核把页缓存算进了 cgroup、分配器把脏页留在 arena 里、GC 的堆页没还、应用层的缓存对象真泄漏、8 个 worker 各占 250 MB、以及你量错了指标（`ps` 把共享页在每个进程里各算一次）。

**跨层归因是最常见的错误**：看到 RSS 涨就去调 GC 参数，看到 `live_slots` 平就说"没有泄漏"，看到容器 OOM 就换分配器。真正的顺序是：先确定症状落在哪一层，再动那一层的旋钮。

## TL;DR

- **六层**：L0 内核（页框/页表/页缓存/cgroup）→ L1 用户态分配器（glibc/jemalloc）→ L2 CRuby 运行时（RVALUE slot、64 KB 页、size pool、GC）→ L3 应用对象（gem 与业务对象、缓存）→ L4 进程模型（Puma/Sidekiq/fork/线程/连接池）→ L5 观测（指标与工具）。
- **两套账不是一套**：Ruby 对象住在 GC 的 64 KB 页里（不走 malloc），只有 **> 640 B 的载荷**才落到 malloc；`SIZE_POOL_COUNT = 5`，slot 从 40 B 到 640 B（[GC 笔记 02](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-gc-notes/02-objects-and-pages.md)）。
- **单进程 RSS 公式**：代码与共享库 + GC 堆页 + malloc 活内存 + 分配器碎片/脏页 + 线程栈。启动时 GC 活对象约 15 MB，而 RSS 约 77 MB——**活对象之外的四项占了 80%**。
- **部署账要换指标**：`ps` 的 RSS 把共享页在每个进程各算一次，判断物理成本要用 **PSS**（`/proc/<pid>/smaps_rollup`）；判断"会不会被 OOM"要看 **cgroup 的 `memory.current`**，它包含 page cache。
- **层间会互相伤害**：GC 参数改变 malloc 的分配模式；分配器的脏页在 fork 后变成 COW 成本（实测 `ΣPss` 67 MB → 234 MB）；线程数改变 glibc 的 arena 数量（50 线程只为栈多花 1 MB，却预留 947 MB 虚拟地址）。
- **排查顺序是自下而上排除**：先确认量的是哪个指标（L5），再算部署算术（L4），再看 GC 账（L2），最后才怀疑分配器（L1）与内核配置（L0）。

<details markdown="1">
<summary>English · TL;DR</summary>

- **Six layers:** kernel (pages, page cache, cgroup) → userspace allocator (glibc/jemalloc) → CRuby runtime (RVALUE slots, 64 KB pages, size pools, GC) → application objects (gems, caches) → process model (Puma/Sidekiq, fork, threads, pools) → observability.
- **Two ledgers, not one:** Ruby objects live in GC-managed 64 KB pages; only payloads **larger than 640 B** reach malloc (`SIZE_POOL_COUNT = 5`, slots 40 B–640 B).
- **Per-process RSS** = code and shared libraries + GC heap pages + live malloc memory + allocator fragmentation and dirty pages + thread stacks. At boot, live Ruby objects were ~15 MB against 79 MB RSS.
- **Deployment needs different metrics:** `ps` counts shared pages per process, so physical cost comes from **PSS**; OOM risk comes from cgroup `memory.current`, which includes page cache.
- **Layers hurt each other:** GC settings change malloc's patterns; allocator dirty pages become COW cost after fork (measured `ΣPss` 67 MB → 234 MB); thread count changes glibc arena count (50 threads cost 1 MB of stack but reserved 947 MB of virtual address space).
- **Diagnose bottom-up in reverse:** confirm the metric first, then the deployment arithmetic, then the GC ledger, and only then the allocator and kernel knobs.

</details>

## 一、六层总表

| 层 | 谁在管 | 计量单位 | 你手里的旋钮 | 这一层坏了的样子 | 深读 |
| --- | --- | --- | --- | --- | --- |
| **L0 内核** | 内核 MM、cgroup | 页框（4 KiB）、VMA、page cache | `memory.max/high`、THP、swappiness、`vm.overcommit` | OOM 但 RSS 没到 limit；RSS 里有大量 `file` 页 | [堆内存与 RSS](/posts/why-heap-linux-memory/) |
| **L1 分配器** | glibc malloc / jemalloc | chunk / extent、size class | `MALLOC_ARENA_MAX`、`MALLOC_CONF`（decay/narenas） | RSS 只涨不跌、`resident ≫ active` | [分配器笔记](/learning/malloc/)、[jemalloc 研究](/learning/jemalloc/) |
| **L2 CRuby** | GC（默认实现） | RVALUE slot、64 KB 页、size pool | `GC.stat` 观察、`GC.compact`、`RUBY_GC_*`、`GC.config` | `live_slots` 涨、major GC 频繁、堆页不还 | [CRuby GC 源码研究](/learning/ruby-gc/) |
| **L3 应用对象** | 你的代码与 gem | 对象图（可达性） | 缓存边界、`WeakMap`、避免全局容器 | 重启才恢复；`memsize_of_all` 持续上涨 | [Active Support 源码](/learning/rails-activesupport/) |
| **L4 进程模型** | Puma / Sidekiq / 容器 | 进程数 × 每进程内存、共享比例 | `workers`、`threads`、`preload_app!`、`nakayoshi_fork`、并发数、连接池 | `ΣRSS` 超 limit；fork 后共享迅速消失 | [Sidekiq 运维](/posts/sidekiq-operations-and-signals/)、[进程内存](/posts/sidekiq-process-memory/) |
| **L5 观测** | 你 | 指标口径 | `RSS/PSS/USS`、`GC.stat`、`stats_print`、heap dump | 用错指标 → 归因错层 | 本文第四节 |

分层的关键不是分类，而是**每层的"单位"不同**：内核按页、分配器按 chunk/extent、GC 按 slot 与页、应用按对象图、部署按进程。**单位不同，就不能直接比较**——这是大部分内存讨论跑偏的根本原因。

<details markdown="1">
<summary>English · The six layers</summary>

Kernel (page frames, VMAs, page cache), allocator (chunks/extents, size classes), CRuby (slots, 64 KB pages, size pools), application (object graph reachability), process model (process count × per-process footprint, sharing ratio), and observability (metric definitions).

The point of layering is that **each layer counts in different units** — pages, chunks, slots, reachable objects, processes. Comparing numbers across units is where most memory arguments go wrong.

</details>

## 二、一条请求穿过六层

以一个"商品详情页"为例，标出每一步在哪一层分配：

| 步骤 | L0 | L1 | L2 | L3/L4 |
| --- | --- | --- | --- | --- |
| 读 socket / body | socket buffer、page cache | 读缓冲（`String`，>640 B → malloc） | — | — |
| 解析参数 | — | 查询字符串切分产生的小字符串缓冲 | `Hash`、`String` 对象进 slot | Rack 中间件栈 |
| `Product.find` | — | `mysql2` 的结果集缓冲（**大块，最易碎片化**） | 每行一个 AR 对象 + `attributes` 哈希 | — |
| 关联预加载 | — | 同上 ×N | 关联对象图 | `includes` 是否生效决定 N |
| 视图渲染 | — | 输出 `String` 反复 `<<` → `realloc` | ERB 编译出的方法、局部变量 | ActionView 的缓存 |
| `JSON.generate` | — | **单个大 buffer** | 中间字符串 | — |
| 写回 response | page cache | 写缓冲 | — | Puma 线程 |

三个观察：

1. **一条请求里"最贵"的分配都在 L1**，而且是 1 KB–8 MB 这段——正是 glibc 的 bin 与 mmap 阈值之间最尴尬的区间（[上篇](/posts/rails-jemalloc-theory-and-experiments/)实测过）。
2. **L2 的贡献是"对象个数"，L1 的贡献是"字节数"**。一个 20 行的列表页可能产生几千个 slot（L2 账）与几百 KB 的缓冲（L1 账）。两个账要分开看。
3. **L3 决定"请求结束后留下什么"**。请求内的临时对象会被 minor GC 收掉；只有被缓存/全局容器抓住的才会变成 `live_slots` 的长期增长。

## 三、两个可以算的账本

### 3.1 单进程

```
RSS ≈ 代码段 + 共享库（libvips/openssl/libyaml…）
    + GC 堆页（slot 数 × slot 大小 / 页利用率）
    + malloc 活内存（>640 B 载荷、C 扩展缓冲）
    + 分配器碎片与脏页（arena slack + decay 未归还）
    + 线程栈（每线程 1–8 MB 虚拟，常驻远小于此）
```

本机启动实测：基线分配器下 RSS 约 77 MB，`memsize_of_all` 15 MB；同一进程改用 jemalloc 时它自己的账本是 `allocated` 38.5 MB、`active` 41.4 MB、`resident` 52.4 MB（此时 RSS 69.4 MB）。**能算的只有第二、三项；第四项只能靠分配器的账本读出来。** 这也是为什么"调 GC 参数"经常无效——它只动第二项。

### 3.2 部署

```
物理内存 ≈ Σ PSS(worker) + Σ PSS(sidekiq) + page cache(容器内读写) + 内核/agent
必须 ≤ memory.max（cgroup v2）
```

一个常见错算式：`8 workers × RSS 250 MB = 2 GB`，于是给 2.5 GB limit。三处错：

- RSS 把共享页在每个进程各算一次（libvips、openssl 被算 8 次），**ΣRSS 会高估**；
- 但 fork 出共享之后，每个子进程**跑一轮 GC 就会破坏共享**（本站实测 `ΣPss` 从 67 MB → 234 MB），**峰值时刻 ΣPSS 可能反过来高于 `ΣRSS 的一半`**；
- cgroup 的 `memory.current` 还含 **page cache**，容器里读日志/静态文件也会计入，于是"RSS 没到 limit 却 OOM"。

<details markdown="1">
<summary>English · Two calculable ledgers</summary>

Per process: code and libraries + GC heap pages + live malloc memory + allocator slack + thread stacks. At boot here that was ~77 MB RSS against 15 MB of live objects, with jemalloc (same app) reporting 38.5 MB allocated and 52.4 MB resident — only the second and third terms are computable from Ruby; the fourth needs the allocator's own ledger, which is exactly why GC tuning often does nothing.

Per deployment: physical use ≈ Σ PSS + page cache ≤ `memory.max`. The naive `8 × 250 MB` estimate fails three ways: RSS double-counts shared pages, a child's first GC destroys fork sharing (67 MB → 234 MB PSS here), and cgroup accounting includes page cache — the usual explanation for "OOM without hitting the RSS limit".

</details>

## 四、症状 → 层：排查决策表

按症状直接定位，别从"最熟悉的层"开始。

| 症状 | 最可能的层 | 第一步（命令/指标） | 判据 |
| --- | --- | --- | --- |
| RSS 单调上涨，重启就恢复 | L1/L2（碎片） | `MALLOC_CONF=stats_print:true` 采样 | `active` 平、`resident` 涨 → 碎片 |
| `live_slots` 持续上涨 | L3（真增长） | `ObjectSpace.memsize_of_all` + heap dump | 对象数跟着涨 → 查全局容器/缓存 |
| `live_slots` 平但 RSS 涨 | L1（脏页/arena） | jemalloc stats 或 `malloc_info` | `resident − active` 很大 |
| 总内存超 limit，单进程都正常 | L4（算术） | `ΣPSS` vs `memory.current` | 进程数 × 每份足迹超预算 |
| OOM 但 RSS 远低于 limit | L0（page cache/cgroup） | `cat /sys/fs/cgroup/memory.stat` | `file` 占比高；`memory.events` 有 `oom` |
| 部署后内存突然翻倍 | L4（fork 共享失效） | `ΣPss` 部署前后对比 | 共享页被 GC 打碎 |
| boot RSS 就很大（>200 MB） | L3（加载了用不到的一半框架） | [derailed_benchmarks](https://github.com/zombocom/derailed_benchmarks) 2.2.1 | 看 `require` 排行 |
| 单请求峰值高、稳态正常 | L1（大 buffer） | [memory_profiler](https://github.com/SamSaffron/memory_profiler) 1.1.0 | 定位到 `JSON`/结果集/图片 |
| GC 次数暴涨、RSS 不降 | L2（GC 参数与堆） | `GC.stat`、`GC.latest_gc_info` | `major_gc_count` 与 `heap_free_slots` |
| 两个 worker 的 RSS 差很多 | L4/L1（分配不均衡） | 按 worker 采样 | 负载不均 or arena 随机性 |

<details markdown="1">
<summary>English · Symptom → layer</summary>

Ten symptoms mapped to the layer that owns them, each with a first command and a decision rule: RSS climbing with flat `active` is fragmentation; climbing `live_slots` is real growth; total over limit with healthy processes is arithmetic; OOM under the RSS limit is cgroup page cache; a post-deploy jump is fork sharing collapsing; a big boot RSS is eager loading; a per-request spike is a large buffer; GC churn without RSS relief is GC parameters; unequal workers are load or arena randomness.

</details>

## 五、层间耦合：四个真实的互相伤害

这一节是全文最值得记的部分——**因为大部分"调了没效果"都发生在这里**。

**1）L2 的 GC 参数会改变 L1 的分配模式。** CRuby 除了 slot 账，还有 malloc 账（`GC.stat[:malloc_increase_bytes]`、`[:oldmalloc_increase_bytes]`）。把 `RUBY_GC_MALLOC_LIMIT` 调小会更早触发 GC，短期降低 L1 的峰值，但也会让大 buffer 更频繁地重新分配 → 反而更容易碎片化。**GC 参数不是内存参数。**

**2）L1 的脏页在 L4 的 fork 之后变成 COW 成本。** fork 时子进程共享父进程的只读页；但每个子进程第一次 GC 都会写标记位、清扫 freelist，共享页迅速变成私有页。本站实测：fork 后 `ΣPss` 67 MB，各子进程跑一轮 GC 后 **234 MB**；fork 前 `GC.start×4 + GC.compact` 只能收回 15%（→200 MB）。Puma 的 `nakayoshi_fork` 做的就是这件事——**它是缓解，不是银弹**。细节在 [Sidekiq 进程内存](/posts/sidekiq-process-memory/)。

**3）L4 的线程数改变 L1 的 arena 数量，但几乎不改变 L2。** 本站实测 50 个线程只让 `VmRSS` 涨 1 MB（栈是惰性提交），却让 glibc 预留了 **947 MB 虚拟地址**（每个线程可能落到不同 arena）。所以"线程很便宜"和"线程把内存吃光"可以同时为真——看的是哪一层。

**4）L0 的口径会推翻前三层的结论。** cgroup 的 `memory.current` 含 page cache；`rss` 含共享页；`VmRSS` 含未回收的脏页。**同一时刻三个数字可以差 30%**。归因之前先确认口径（见下节）。

**5）L3 的缓存会让 L2 看起来"很健康"。** 如果缓存命中率高，`live_slots` 会长期平稳，而缓存本身在长大——因为它存的是**大对象**（几十 KB 的 HTML/JSON），它们的载荷在 L1，不在 slot 里。**`live_slots` 平不代表没涨。**

<details markdown="1">
<summary>English · Four ways layers hurt each other</summary>

GC parameters change malloc's allocation pattern (`malloc_increase_bytes` / `oldmalloc_increase_bytes` exist precisely because GC watches the malloc side; shrinking `RUBY_GC_MALLOC_LIMIT` reduces peaks but re-allocates big buffers more often). Allocator dirty pages become COW cost after fork: `ΣPss` went 67 MB → 234 MB once each child ran a GC, and pre-fork `GC.start×4 + GC.compact` recovered only 15% — which is exactly what Puma's `nakayoshi_fork` does. Thread count changes glibc arenas while barely touching RSS: 50 threads added 1 MB of RSS and reserved 947 MB of virtual address space. And cgroup accounting includes page cache, so `memory.current`, `VmRSS` and `PSS` can differ by 30% at the same instant.

</details>

## 六、排查顺序：30 分钟内能排除的层先排除

1. **定口径（L5）**：这次要回答的是"物理成本"（PSS/`smaps_rollup`）、"会不会被 OOM"（`memory.current` 与 `memory.stat`）、还是"Ruby 对象有没有多"（`GC.stat` + `memsize_of_all`）。三个问题三套数字，选错就白干。
2. **算部署账（L4）**：`进程数 × 每进程足迹`，再看 `ΣPSS / ΣRSS` 的比值（共享比例）。若总额本来就不够，别往下调参数。
3. **看 GC 账（L2）**：`GC.stat` 的 `heap_live_slots`、`heap_free_slots`、`major_gc_count`。活对象平稳 → 排除 L3。
4. **看分配器账（L1）**：jemalloc `stats_print` 的 `active / resident / metadata`；`resident − active` 是脏页与元数据。调 `dirty_decay_ms`、`narenas` 做对照。
5. **看内核账（L0）**：`/sys/fs/cgroup/memory.stat` 的 `anon / file / slab`；`memory.events` 的 `oom`；THP 与 swap。
6. **最后才改代码（L3）**：只有前五步都排除，才说明是真泄漏或真缓存失控。

一个实用的经验值：**先花 10 分钟在第 1–2 步**，能省掉后面 90% 的无效调参。

## 七、每层旋钮速查

| 层 | 旋钮 | 作用 | 风险 |
| --- | --- | --- | --- |
| L0 | `memory.max` / `memory.high` | 硬限制 / 软限制（触发回收而非杀进程） | 设太小 → 频繁直接回收；`high` 不会 OOM 但会变慢 |
| L0 | `vm.swappiness`、THP | 换出策略、透明大页 | 延迟抖动；延迟敏感服务常关 THP |
| L1 | `MALLOC_ARENA_MAX=2`（glibc） | 收敛 arena 数量 | **与 jemalloc 同用时无效**，别同时调 |
| L1 | `MALLOC_CONF=dirty_decay_ms:0,narenas:2`（jemalloc） | 立即归还脏页、收敛 arena | 更多 `madvise`，高 QPS 需压测 |
| L1 | `MALLOC_CONF=background_thread:true` | 归还放到后台线程（Linux） | macOS 不支持 |
| L2 | `GC.compact` | 压缩堆、归还整页 | 一次 STW；fork 前用 |
| L2 | `RUBY_GC_HEAP_*`、`RUBY_GC_MALLOC_LIMIT` | 堆初始/增长、GC 触发阈值 | 盲调会换来更多 GC 或更大常驻 |
| L2 | `GC.config` / `GC.stat` | 运行时观察与调整（如 `rgengc_allow_full_mark`） | 版本差异，需读文档 |
| L3 | 缓存边界（TTL、条目大小上限） | 控制对象图规模 | 命中率下降 |
| L4 | `workers` / `threads` / `preload_app!` | 进程与线程预算 | 线程多 → arena 多；worker 多 → 复制多份 |
| L4 | `nakayoshi_fork`（Puma）/ fork 前 `GC.start+compact` | 减少 COW 打碎 | 只回收 10–20%，不是银弹 |
| L5 | `derailed_benchmarks`、`memory_profiler`、`stackprof`、`heapy` | boot 内存排行、单请求分配归因、采样、堆分析 | 版本见下 |

工具版本（2026-12-13，rubygems）：`puma 8.2.0`、`sidekiq 8.1.8`、`memory_profiler 1.1.0`、`derailed_benchmarks 2.2.1`、`stackprof 0.2.28`、`puma_worker_killer 1.0.0`、`heapy 0.2.0`。

<details markdown="1">
<summary>English · Knobs per layer</summary>

Kernel: `memory.max`/`memory.high`, swappiness, THP. Allocator: `MALLOC_ARENA_MAX` (glibc; moot under jemalloc), `dirty_decay_ms`, `narenas`, `background_thread` (Linux only). CRuby: `GC.compact`, `RUBY_GC_*` limits, `GC.config`. Application: cache TTLs and entry-size caps. Process model: workers, threads, `preload_app!`, `nakayoshi_fork` (a 10–20% mitigation, not a silver bullet). Observability: derailed_benchmarks 2.2.1, memory_profiler 1.1.0, stackprof 0.2.28, heapy 0.2.0 — with puma 8.2.0 and sidekiq 8.1.8 as the runtime versions referenced.

</details>

## 八、四种真实形态的处方

**A. 长跑后 RSS 单调上涨，重启恢复。**
先按第四节确认是碎片（`active` 平、`resident` 涨）还是真增长（`live_slots` 涨）。碎片 → L1 调 decay、L4 加周期性 worker 重启（`puma_worker_killer` 1.0.0 按 RSS 重启 worker，注意它会把冷启动成本摊回来）；真增长 → L3 找容器。

**B. 单进程都"正常"，总体超限。**
这是算术问题：把 `ΣPSS`、page cache、agent 三段分开，重算 `memory.max`；或减少 worker 数（Rails 的 throughput 常常靠线程而非进程）。

**C. 容器 OOM，但 RSS 没到 limit。**
看 `memory.stat` 的 `file` 与 `slab`：容器里读大文件/写日志会把 page cache 计入。对策是 `memory.high` 触发回收、或把日志与临时文件移出 cgroup 记账范围。

**D. boot RSS 就很大。**
用 `derailed_benchmarks` 的 `boot_memory` 排行：通常是"加载了用不到的一半框架"（邮件、Active Storage、Action Text、多数据库适配器）。这是 L3 的选择题：**功能与常驻内存的权衡**，不是调参能解决的。

## 九、监控与验收

上线后至少要能回答这五个问题，每个问题对应一层的指标：

1. **物理成本多少？** → 每进程 PSS 之和 + page cache（不是 ΣRSS）。
2. **会不会 OOM？** → `memory.current / memory.max` 的 7 天 P95，以及 `memory.events` 的 `oom` 计数。
3. **Ruby 侧有没有膨胀？** → `GC.stat[:heap_live_slots]` 与 `memsize_of_all` 的 7 天趋势。
4. **分配器是否在留垃圾？** → jemalloc `active` 与 `resident` 的比值（< 1.2 算健康）。
5. **部署有没有改变共享？** → 部署前后 `ΣPSS` 对照（fork 策略变更时必看）。

把五条做成一张面板，内存问题就从事后救火变成趋势判断——这也是"分层"真正的收益：**每一层都有独立可验证的数字，而不是一个笼统的 RSS 曲线。**

<!-- source-index:begin -->
<!-- source-index:end -->