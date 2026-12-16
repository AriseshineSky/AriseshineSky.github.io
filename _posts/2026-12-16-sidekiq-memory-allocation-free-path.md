---
title: "Sidekiq 里一次内存的申请与释放：从 BRPOP 到 munmap 的六段路"
date: 2026-12-16 00:10:00 +0800
categories: [sidekiq, tuning]
tags: [sidekiq, rails, ruby, memory, gc, malloc, jemalloc, glibc]
description: >-
  一条 job 的内存不是"Ruby 对象用完就还"。这篇把 Sidekiq server 的申请链拆成三段
  （Redis 回复与 JSON 解析、RVALUE slot 与 64 KB 页、malloc 到缺页），把释放链也拆成三段
  （Sidekiq/Rails 先清理引用、GC 的惰性清扫与整页 munmap、free 之后的 tcache/arena/decay），
  并用一个最小 job 实测"RSS 15 MB → 55 MB → 16 MB，但 Ruby 堆页仍留着 34 页"。
---

> 本栏目第 10 篇 · 对照 `sidekiq 8.1.8`、`rails 8.1.4`、`CRuby v3.3.8`、`jemalloc 5.2.1`、`glibc 2.44`；实测环境 Linux 6.18 / x86-64 / Ruby 3.3.8。
> 专栏导航：[Sidekiq 从入门到精通](/learning/sidekiq/)。相关：[Rails 进程的内存分层](/posts/memory-layers-of-a-rails-process/)、[Sidekiq 进程的内存账](/posts/sidekiq-process-memory/)、[jemalloc 全景](/posts/jemalloc-internals-overview/)、[glibc malloc 的一条完整路径](/posts/malloc-memory-management-glibc/)、[CRuby GC 内部](/posts/cruby-gc-internals/)。

"Sidekiq 跑一个 job 会分配多少内存？"答案取决于你追到哪一层。停在使用者视角，只有一句 `JSON.parse` 加一次 `perform`；追到 C 里，它是 `String` 对象头、GC 页里的 slot、glibc 的 tcache、jemalloc 的 slab、缺页中断和页框分配器。**"申请"跨五层，"释放"同样跨五层，而且两边不对称**——申请时一次 `malloc` 能直接落进新 `mmap`，释放时对象先死、slot 再回 freelist、整页才 `munmap`，分配器还要决定留多少脏页。

这篇按一个 job 的生命周期，把申请与释放各拆成三段：

1. 申请上：`BRPOP` 回复 → `JSON.parse` → job 对象 / ActiveRecord 对象；
2. 申请中：对象怎么落到 40–640 B 的 slot 和 64 KB 页，超过 640 B 的载荷去了哪；
3. 申请下：`malloc` → glibc/jemalloc → `mmap/brk` → 缺页才有物理页；
4. 释放上：Sidekiq 和 Rails 先清掉哪些引用，哪些东西故意不还；
5. 释放中：GC mark/sweep、惰性清扫、`obj_free` → `xfree`、整页 `munmap`；
6. 释放下：`free` 之后停在 tcache / arena / slab / extent，最后怎么变成 RSS 的下降。

最后用 `sidekiq-notes/lab/memory_path/job_memory_lab.rb` 的实测把六段路对上数字。

## TL;DR

- **申请链**：`BRPOP` 的回复 → `UnitOfWork` + job JSON `String` → `JSON.parse` 生成 `Hash`/`Array`/`String` → `klass.new`、ActiveJob 反序列化与 AR 对象（RVALUE slot，5 档 40/80/160/320/640 B，64 KB 一页）→ 大于 640 B 的载荷和 C 扩展缓冲走 `xmalloc`→`malloc` → glibc/jemalloc → `mmap`/`brk` → **首次写入缺页时才拿物理页框**。
- **Sidekiq 自己不留 job**：`Processor#process_one` 执行完把 `@job` 置 `nil`，`JobLogger#prepare` 在 `ensure` 里清掉线程局部上下文。真正留下的是线程栈、连接池、Rails 查询缓存（executor complete 才清）、常量/类级缓存，以及分配器的 arena/slab。
- **释放链**：局部引用消失（不代表立刻释放）→ GC 被 slot 不足 / `malloc_increase` / oldmalloc / 显式调用触发 → 标记、**惰性清扫** → 死对象的 `obj_free` 调用 `rb_str_free`/`rb_ary_free` → `xfree`→`free`；slot 回 freelist，**整页全空**才从 tomb 走到 `munmap(64 KB)`。
- **Ruby 3.3.8 的 GC 页归还方式只有整页 `munmap`**，不是逐页 `madvise`；`malloc_trim(0)` 只出现在 `rb_gc_prepare_heap`（启动/显式调用）里，不跟着每次 GC 跑。
- **`free` 不等于还内核**：glibc 先回每线程 tcache（2.44 默认每档 16 个），再回 arena bins；只有 mmap 出来的大块立刻 `munmap`。jemalloc 回 tcache → slab/extent → dirty，默认 `dirty_decay_ms=10000`，10 秒后才衰减归还。
- **实测最小 job**：RSS 从 **15.1 MB** 到 job 期间的 **54.9 MB**（40 MiB 字符串走 mmap），GC 后回到 **15.8 MB**；但 GC 堆页从 **26 页留到 34 页**——空闲 slot 比例还没超过 Ruby 的回收阈值，留页是复用，不是泄漏。另跑 80 万短命对象，堆页 **520 → 89**、RSS **57.5 → 23.7 MB**，才看到整页归还。
- **排错顺序**：先用 `heap_live_slots` 判泄漏，用 `heap_eden_pages` 判碎片，用 `malloc_increase_bytes` 看 malloc 侧压力；RSS 平而 `live_slots` 平是正常的；只有 `live_slots` 单调涨才是应用层真泄漏。

<details markdown="1">
<summary>English</summary>

- **Allocation chain:** the `BRPOP` reply → a `UnitOfWork` plus the job JSON `String` → `JSON.parse` produces `Hash`/`Array`/`String` objects → `klass.new`, ActiveJob deserialization and ActiveRecord objects (RVALUE slots in five size pools 40/80/160/320/640 B, 64 KB per page) → payloads over 640 B and C-extension buffers take `xmalloc`→`malloc` → glibc/jemalloc → `mmap`/`brk` → **physical frames only arrive on the first write page fault**.
- **Sidekiq itself does not retain the job:** `Processor#process_one` sets `@job = nil` after execution and `JobLogger#prepare` clears the thread-local context in `ensure`. What remains is thread stacks, connection pools, the Rails query cache (cleared only when the executor completes), constants/class-level caches, and allocator arenas/slabs.
- **Release chain:** local references disappear (which is not a free) → GC fires on slot exhaustion / `malloc_increase` / oldmalloc / an explicit call → mark, **lazy sweep** → the dead object's `obj_free` calls `rb_str_free`/`rb_ary_free` → `xfree`→`free`; the slot returns to the freelist, and only a **fully empty page** goes from tomb to `munmap(64 KB)`.
- **In Ruby 3.3.8 GC pages are returned only by whole-page `munmap`**, not per-page `madvise`; `malloc_trim(0)` appears only in `rb_gc_prepare_heap` (startup or explicit call), not on every GC.
- **`free` is not "back to the kernel":** glibc first returns chunks to the per-thread tcache (16 per bin by default in 2.44), then to arena bins; only mmap'd large blocks are unmapped immediately. jemalloc returns to tcache → slab/extent → dirty, and decays for 10 seconds by default (`dirty_decay_ms=10000`).
- **Measured minimal job:** RSS went from **15.1 MB** to **54.9 MB** during the job (the 40 MiB string used mmap) and back to **15.8 MB** after GC; but GC heap pages stayed at **34 instead of 26** — the free-slot ratio had not crossed Ruby's threshold, so pages are kept for reuse, not leaked. A second scene with 800k short-lived objects took pages **520 → 89** and RSS **57.5 → 23.7 MB**, which is what page return looks like.
- **Diagnostic order:** use `heap_live_slots` to detect a leak, `heap_eden_pages` to detect fragmentation, and `malloc_increase_bytes` for malloc pressure. Flat RSS with flat live slots is normal; only a monotonically rising `live_slots` is a real application leak.

</details>

## 一、全景：一次 job 的五层账本

Sidekiq server 的 `Processor` 是一个长寿命线程，它循环做三件事：`fetch` 拿到一个 `UnitOfWork`（含从 Redis 取回的 job JSON 字符串），`process` 解析并执行，然后回到循环（`sidekiq/lib/sidekiq/processor.rb:78`、`sidekiq/lib/sidekiq/processor.rb:86-90`）。这中间的内存要分五层记账：

| 层 | 谁在分配 | 一次 job 里的东西 | 什么时候释放 | 看什么指标 |
| --- | --- | --- | --- | --- |
| **L0 网络/Redis** | Redis client 的读缓冲 | `BRPOP` 回复、两个 Ruby `String`、`UnitOfWork` | job 的 `uow` 出作用域后成为垃圾 | 连接池大小、socket 缓冲 |
| **L1 Ruby 对象** | CRuby `newobj_of` | job `Hash`、`Array`、字符串、`Job` 实例、AR 对象 | GC 标记为死 → 清扫 | `GC.stat[:heap_live_slots]` |
| **L2 GC 堆页** | CRuby 堆 | 每个对象占 40–640 B 的 slot；64 KB 一页 | 整页全空 → tomb → `munmap` | `heap_eden_pages`、`heap_tomb_pages` |
| **L3 分配器** | glibc `malloc` / jemalloc | 大于 640 B 的字符串体、数组/哈希表缓冲、SQL 结果集、图像缓冲 | `free` → tcache/bins/slab → decay/trim | RSS/Uss、分配器 stats |
| **L4 内核** | `mmap/brk` + 缺页 | VMA、页表、物理页框 | `munmap`/`madvise` 后页框回 buddy | `smaps_rollup`、cgroup `memory.current` |

一条 job 的走向可以压缩成这条链：

```text
BRPOP reply
  └─ L0  UnitOfWork(queue, jobstr) + socket read buffer
      └─ L1  JSON.parse(jobstr) → Hash + String keys/values + Array
          ├─ L1  klass.new / ActiveJob#deserialize → 作业对象、AR 对象
          ├─ L2  40–640 B 的 RVALUE slot 从 64 KB 页里切
          ├─ L3  >640 B 的载荷 → xmalloc → malloc → tcache/arena/slab
          └─ L4  mmap/brk 只建 VMA；首次写 → 缺页 → buddy 给页框 → RSS 才涨
                 ↓ job 返回，引用逐个消失
      GC 标记/惰性清扫 → obj_free → xfree → free → decay/trim → munmap/madvise
```

注意最后一段的方向：**从"引用消失"到"RSS 下降"之间隔着三到四个异步/批量步骤**，这是"内存涨了"最常见的解释，也是为什么"一个 job 结束后 RSS 不立刻掉"通常不是 bug。

<details markdown="1">
<summary>English · The five ledgers of one job</summary>

A Sidekiq server `Processor` is a long-lived thread looping over three steps: `fetch` returns a `UnitOfWork` (holding the job JSON string from Redis), `process` parses and runs it, then the loop repeats (`sidekiq/lib/sidekiq/processor.rb:78`, `sidekiq/lib/sidekiq/processor.rb:86-90`). The memory along the way belongs to five ledgers:

| Layer | Who allocates | In one job | When it is released | What to watch |
| --- | --- | --- | --- | --- |
| **L0 network/Redis** | Redis client read buffer | `BRPOP` reply, two Ruby `String`s, `UnitOfWork` | becomes garbage when `uow` leaves scope | connection pool, socket buffers |
| **L1 Ruby objects** | CRuby `newobj_of` | job `Hash`, arrays, strings, `Job` instance, AR objects | GC marks dead → sweep | `GC.stat[:heap_live_slots]` |
| **L2 GC heap pages** | CRuby heap | slots of 40–640 B in 64 KB pages | fully empty page → tomb → `munmap` | `heap_eden_pages`, `heap_tomb_pages` |
| **L3 allocator** | glibc `malloc` / jemalloc | string bodies > 640 B, array/hash buffers, SQL result sets, image buffers | `free` → tcache/bins/slab → decay/trim | RSS/USS, allocator stats |
| **L4 kernel** | `mmap/brk` + faults | VMAs, page tables, page frames | `munmap`/`madvise` returns frames to buddy | `smaps_rollup`, cgroup `memory.current` |

The path of one job compresses to the chain above. The key asymmetry: **between "references are gone" and "RSS drops" sit three or four asynchronous or batched steps.** That is the usual explanation for "memory grew" and why RSS not dropping immediately after a job is normally not a bug.

</details>

## 二、申请（1）：从 BRPOP 到 JSON.parse

`BasicFetch#retrieve_work` 是 server 侧的第一跳（`sidekiq/lib/sidekiq/fetch.rb:39-49`）：

```ruby
# sidekiq/lib/sidekiq/fetch.rb:48-49（节选）
queue, job = redis { |conn| conn.blocking_call(TIMEOUT, "brpop", *qs, TIMEOUT) }
UnitOfWork.new(queue, job, config) if queue
```

`conn.blocking_call` 的回复里带着一个 Ruby `String`（整条 job 的 JSON）和一个队列名 `String`；`UnitOfWork.new` 是 `Struct`（`sidekiq/lib/sidekiq/fetch.rb:15`），分配一个 `Ruby` 结构对象，字段只是引用。**这一步的字节数几乎全在 `job` 这个字符串上**：如果 JSON 不大于约 615 字节，正文可以内联进 640 B 的 slot；真实 job 往往有几 KB（几十个参数、ActiveJob 包装后的 `arguments` 数组），正文就走 `malloc` 了。实测脚本里 3370 字节的 `jobstr`，`ObjectSpace.memsize_of` 是 3411 字节：40 B 的对象头 + ~3.37 KB 的外部缓冲。

下一跳是 `Processor#process`（`sidekiq/lib/sidekiq/processor.rb:167-174`）：

```ruby
# sidekiq/lib/sidekiq/processor.rb:168,174（节选）
jobstr = uow.job
job_hash = Sidekiq.load_json(jobstr)
```

而 `Sidekiq.load_json` 就是一行 `JSON.parse`（`sidekiq/lib/sidekiq.rb:61-62`）。解析会把一个 JSON 字符串变成一棵 Ruby 对象树：

- 顶层和每个嵌套对象一个 `Hash`，每个数组一个 `Array`；
- 每个键、每个字符串值各一个 `String`（短的内联在 slot 里，长的正文走 `malloc`）；
- 整型/浮点/布尔是立即值，不额外占对象；但 `Hash` 的键值表、`Array` 的元素缓冲仍然通过 `xmalloc` 分配；
- 所以"解析一条 job"的分配量 ≈ 对象个数 × slot + 所有非内联字符串/表缓冲的字节数，而且**每一步都可能触发 GC**（见第三节的 malloc 账）。

如果应用走 ActiveJob，还会多一层包装：Sidekiq 的 adapter 用 `Sidekiq::ActiveJob::Wrapper` 接收 job（`sidekiq/lib/active_job/queue_adapters/sidekiq_adapter.rb:13-15`），`perform` 调 `ActiveJob::Base.execute`（`rails/activejob/lib/active_job/execution.rb:26-30`）。`execute` 先 `deserialize`（`rails/activejob/lib/active_job/core.rb:69-75`），再在 `perform_now` 里才反序列化参数（`rails/activejob/lib/active_job/core.rb:193-197`）；`ActiveJob::Arguments.deserialize` 会遍历参数（`rails/activejob/lib/active_job/arguments.rb:82-83`），遇到 GlobalID 参数时调 `GlobalID::Locator.locate`（`rails/activejob/lib/active_job/arguments.rb:132-133`）——这一步会去数据库查记录，**分配一整个 ActiveRecord 对象图和结果集缓冲**。也就是说，ActiveJob job 会多出 wrapper 对象、`job_data` 哈希和参数反序列化对象，payload 本身也更大（第 6 章测过约 30% 的包装开销），且大头在参数反序列化之后。

<details markdown="1">
<summary>English · Allocation 1: from BRPOP to JSON.parse</summary>

`BasicFetch#retrieve_work` is the first hop on the server (`sidekiq/lib/sidekiq/fetch.rb:39-49`): `conn.blocking_call` returns a Ruby `String` holding the whole job JSON plus a queue-name `String`, and `UnitOfWork.new` (`sidekiq/lib/sidekiq/fetch.rb:15`) allocates a `Struct` whose fields are references. Nearly all bytes here live in the `job` string: under ~615 bytes the body is embedded in a 640 B slot; a real job with dozens of args, or an ActiveJob-wrapped job, is usually several KB and its body goes to `malloc`. In the lab, a 3370-byte `jobstr` reports `ObjectSpace.memsize_of == 3411` — a 40 B object header plus a ~3.37 KB external buffer.

The next hop is `Processor#process` (`sidekiq/lib/sidekiq/processor.rb:167-174`) calling `Sidekiq.load_json(jobstr)`, a one-line `JSON.parse` (`sidekiq/lib/sidekiq.rb:61-62`). Parsing turns one JSON string into an object tree: one `Hash` per object, one `Array` per array, one `String` per key and string value (short ones inline in the slot, long bodies via `malloc`), while hash tables and array buffers still come from `xmalloc`. So parsing a job costs approximately (object count × slot) plus the bytes of non-embedded strings and table buffers — and any of these allocations can trigger GC.

With ActiveJob there is another layer: Sidekiq's adapter uses `Sidekiq::ActiveJob::Wrapper` (`sidekiq/lib/active_job/queue_adapters/sidekiq_adapter.rb:13-15`) whose `perform` calls `ActiveJob::Base.execute` (`rails/activejob/lib/active_job/execution.rb:26-30`). `execute` deserializes the job (`rails/activejob/lib/active_job/core.rb:69-75`) and `perform_now` deserializes the arguments (`rails/activejob/lib/active_job/core.rb:193-197`); `ActiveJob::Arguments.deserialize` walks them (`rails/activejob/lib/active_job/arguments.rb:82-83`), and a GlobalID argument invokes `GlobalID::Locator.locate` (`rails/activejob/lib/active_job/arguments.rb:132-133`), which queries the database and allocates an entire ActiveRecord object graph plus result-set buffers. An ActiveJob job therefore allocates extra wrapper objects, the `job_data` hash and deserialized arguments, and its payload is larger too (chapter 6 measured about 30% wrapper overhead); the bulk lands after argument deserialization.

</details>

## 三、申请（2）：slot、64 KB 页与大于 640 B 的载荷

`Processor#dispatch` 把作业类实例化并交给 `perform`（`sidekiq/lib/sidekiq/processor.rb:128-154`）：

```ruby
# sidekiq/lib/sidekiq/processor.rb:146-152,227-228（节选）
@reloader.call do
  klass = Object.const_get(job_hash["class"])
  instance = klass.new
  instance.jid = job_hash["jid"]
  instance._context = self
  @retrier.local(instance, jobstr, queue) { yield instance }
end
# execute_job:
instance.perform(*cloned_args)
```

`@reloader.call` 是 Rails 的 `Sidekiq::Rails::Reloader`，它把整段执行包进 `Rails.application.reloader.wrap`（`sidekiq/lib/sidekiq/rails.rb:16-20`）：这是 Rails 的"unit of work"边界，负责代码重载、数据库连接租约和查询缓存的生命周期（第五节再说释放）。`klass.new` 分配 Job 实例；`perform` 里的局部变量和对象继续按下面的路径落地。

### 3.1 对象先要一个 40–640 B 的 slot

CRuby 里除了立即值，几乎所有 Ruby 对象都从 GC 堆页里切一个 slot（RVALUE）。`BASE_SLOT_SIZE` 就是 `sizeof(RVALUE)` 40 字节（`ruby/gc.c:964`），5 个 size pool 的 slot 大小按 `slot_size = (1 << i) * BASE_SLOT_SIZE` 从 40 长到 640 字节（`ruby/gc.c:1920-1923`），页大小是 64 KiB（`ruby/gc.c:959-971`，`HEAP_PAGE_ALIGN_LOG = 16`），Linux 上 `PAGE_SIZE <= HEAP_PAGE_SIZE` 时页体直接用 `mmap`（`ruby/gc.c:996-1002`）。

一次 `Object.new` 的分配路径是：

```text
newobj_of()            ruby/gc.c:2945   选 size pool、准备 RVALUE
  → newobj_alloc()     ruby/gc.c:2796   从 ractor cache / 页 freelist 取 slot
  → heap_prepare()     ruby/gc.c:2505   没 slot：先 gc_continue（增量标记/惰性清扫）
                                       → 仍无页：heap_increment → gc_start(GPR_FLAG_NEWOBJ)
                                       → GC 后仍无页：扩堆
  → heap_add_pages()   ruby/gc.c:2387
      → heap_page_allocate()       ruby/gc.c:2227
          → heap_page_body_allocate() ruby/gc.c:2179 → mmap(64 KiB) ruby/gc.c:2187
          → calloc1(sizeof(heap_page))                   ruby/gc.c:2242
```

`heap_prepare` 的顺序很关键（`ruby/gc.c:2505-2519`）：**先继续增量标记/惰性清扫，再尝试 `heap_increment`（复用/扩页），仍不行才 `gc_start(GPR_FLAG_NEWOBJ)`**。这意味着"堆在涨"通常是 GC 已经尝试过了；如果对象是短命垃圾，GC 会用已有页的 freelist，不向内核要新页。

### 3.2 大于 640 B 的正文走 `xmalloc`，并记到 malloc 账

对象头在 slot 里，但数据不总是。`str_new0` 是字符串构造的核心（`ruby/string.c:864-888`）：`STR_EMBEDDABLE_P` 成立时 `str_alloc_embed` 把正文塞进 slot；否则 `str_alloc_heap` 只留 40 B 头，正文用 `rb_xmalloc_mul_add_mul` 走 `xmalloc`。数组扩容、哈希表、JSON 缓冲、`mysql2`/`pg` 结果集、`vips` 图像缓冲等同理。

`xmalloc` 的底层是 `objspace_xmalloc0`（`ruby/gc.c:12610-12617`）：`TRY_WITH_GC(size, mem = malloc(size))`。每次分配都会记账（`ruby/gc.c:12432-12440`）：

```text
malloc_increase_bytes += new_size - old_size
oldmalloc_increase_bytes += new_size - old_size
```

当 `malloc_increase > malloc_limit` 且当前线程持有 GVL 时，触发一次 `GPR_FLAG_MALLOC` 的 GC（`ruby/gc.c:12447-12454`）；如果一次 minor GC 后 `oldmalloc_increase` 还超过上限，就会把 `need_major_gc` 置为 `GPR_FLAG_MAJOR_BY_OLDMALLOC`（`ruby/gc.c:9440-9442`），**下一次 GC 升成 major**。这就是"一个 job 读了大结果集后突然来一次长停顿"的常见来源：不是对象槽不够，而是大缓冲区把 oldmalloc 账顶爆了。

<details markdown="1">
<summary>English · Allocation 2: slots, 64 KB pages, and payloads over 640 B</summary>

`Processor#dispatch` instantiates the job class and hands it to `perform` (`sidekiq/lib/sidekiq/processor.rb:128-154`): `@reloader.call` wraps the block in `Rails.application.reloader.wrap` (`sidekiq/lib/sidekiq/rails.rb:16-20`), the Rails unit-of-work boundary that handles code reloading, connection leases and query-cache lifetime. `klass.new` allocates the job instance; locals and objects in `perform` take the paths below.

**Every object first takes a 40–640 B slot.** Except for immediates, CRuby objects are cut out of GC heap pages as RVALUE slots. `BASE_SLOT_SIZE` is `sizeof(RVALUE)` = 40 bytes (`ruby/gc.c:964`); five size pools scale by `slot_size = (1 << i) * BASE_SLOT_SIZE` up to 640 B (`ruby/gc.c:1920-1923`). A page is 64 KiB (`ruby/gc.c:959-971`), and on Linux with `PAGE_SIZE <= HEAP_PAGE_SIZE` the page body is `mmap`'d (`ruby/gc.c:996-1002`).

The allocation path is `newobj_of` (`ruby/gc.c:2945`) → `newobj_alloc` (`ruby/gc.c:2796`, ractor cache or page freelist) → `heap_prepare` (`ruby/gc.c:2505`) → `gc_continue` → `heap_increment` or `gc_start(GPR_FLAG_NEWOBJ)` → `heap_add_pages` (`ruby/gc.c:2387`) → `heap_page_allocate` (`ruby/gc.c:2227`) → `heap_page_body_allocate` (`ruby/gc.c:2179`) → `mmap(64 KiB)` (`ruby/gc.c:2187`), plus `calloc1` for heap-page metadata (`ruby/gc.c:2242`). The order in `heap_prepare` matters: incremental marking/lazy sweep first, then page reuse/extension, and only then a new GC cycle. A growing heap usually means GC has already tried.

**Payloads over 640 B take `xmalloc` and enter the malloc ledger.** `str_new0` (`ruby/string.c:864-888`) embeds short strings (`str_alloc_embed`) and puts longer bodies behind a heap pointer via `rb_xmalloc_mul_add_mul`. Array buffers, hash tables, JSON buffers, `mysql2`/`pg` result sets and `vips` image buffers behave the same way. `objspace_xmalloc0` (`ruby/gc.c:12610-12617`) runs `TRY_WITH_GC(size, mem = malloc(size))` and accounts `malloc_increase_bytes` / `oldmalloc_increase_bytes` (`ruby/gc.c:12432-12440`). When `malloc_increase > malloc_limit` under the GVL, a `GPR_FLAG_MALLOC` GC runs (`ruby/gc.c:12447-12454`); if `oldmalloc_increase` is still over limit after a minor GC, `need_major_gc` is set to `GPR_FLAG_MAJOR_BY_OLDMALLOC` (`ruby/gc.c:9440-9442`) and the next GC becomes major. A job reading a huge result set and then taking a long GC pause is usually this oldmalloc trigger, not slot exhaustion.

</details>

## 四、申请（3）：malloc 之下——分配器与缺页

走到 `objspace_xmalloc0` 的 `malloc(size)` 之后，控制权交给 libc 分配器。Sidekiq 进程最常见两个实现：

### 4.1 glibc 2.44：tcache → bins → top → `sysmalloc`

- 每个线程有一组 **tcache**（2.44 里每档默认 16 个，共 76 个 bin，首次 free 才分配这 760 B 结构）；小尺寸命中时无锁，直接弹栈顶。
- tcache 没命中进 `_int_malloc`：依次查 small bin、unsorted bin、large bin、top chunk；2.44 已经没有 fastbin 了（`MALLOC_MXFAST` 退化成空操作）。
- 都不够就进 `sysmalloc`：主 arena 用 `brk` 扩 `[heap]`；超过 `mmap_threshold`（默认 **128 KiB**，释放过 mmap 块后会上调到该块大小，上限 32 MiB）或非主 arena 的大块走 `mmap`。**arena 默认 8 × CPU**，每个线程按需绑定，每个 arena 各留各的空闲 chunk。细节与实测见 [glibc malloc 的一条完整路径](/posts/malloc-memory-management-glibc/)。

### 4.2 jemalloc 5.2.1：tcache → bin/slab → extent → `mmap`

- `je_malloc` 先在内联快路径判断 tsd、尺寸 ≤ 4096、ticker（`jemalloc/src/jemalloc.c:2323-2341`），命中 tcache 只需几次数组访问；
- 没命中走 `malloc_default → imalloc_body`（`jemalloc/src/jemalloc.c:2028`）→ `arena_malloc_hard`（`jemalloc/src/arena.c:1514`），把请求按 size class 量化后从 slab 位图切 region；新 slab 要新 extent 时走 `extent_grow_retained`（`jemalloc/src/extent.c:1297`）→ `pages_map`（`jemalloc/src/pages.c:179`）→ `mmap`。
- size class 在 x86_64 上共 232 档（36 个 small 档，最大 small 是 14336 B）；量化会带来最多约 20% 的内部碎片，换来 O(1) 的位图分配和统一的统计。细节见 [jemalloc 内存管理全景](/posts/jemalloc-internals-overview/)。

### 4.3 内核：`mmap` 只建 VMA，缺页才给页框

`mmap` 和 `brk` 增加的只是**虚拟地址空间里的 VMA**，不是物理内存：`mmap` 本身只做簿记（实测约 1.7 µs），一个用户页都不分配。第一次写入某个页时才触发缺页：

```text
写入未映射页 → #PF → handle_mm_fault → 分配物理页（buddy）→ 建立 PTE → 返回用户态重试
```

所以 RSS 是"被触摸过的页"的计数；cgroup 的 `memory.current` 在缺页记账时增长（包含 page cache、页表、slab），不是 `malloc` 返回时就涨。THP 开启时内核还可能一次给 2 MiB 大页，峰值更明显。内核侧细节见 [jemalloc 笔记第 8 章：系统调用与缺页](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/08-syscall-vma-fault.md) 与 [为什么叫堆](/posts/why-heap-linux-memory/)。

| 对比项 | glibc 2.44 | jemalloc 5.2.1 |
| --- | --- | --- |
| 线程缓存 | tcache，每档 16 个；76 档 | tcache，per-size cache bin；LIFO |
| 复用结构 | chunk + bins + top | extent + slab + bin/slabcur/nonfull/full |
| 大块/新内存 | `brk`（主 arena）/ `mmap`（≥128 KiB 起，阈值动态） | `mmap` extent，按 size class 切 slab 或整块 large |
| 归还策略 | 小块留在 tcache/arena；mmap 块 `free` 即 `munmap` | dirty → decay（默认 10 s）→ `madvise`/`munmap` |
| 常见旋钮 | `MALLOC_ARENA_MAX`、`malloc_trim(0)` | `MALLOC_CONF=dirty_decay_ms:0,narenas:2,background_thread:true` |

<details markdown="1">
<summary>English · Allocation 3: below malloc — allocator and page faults</summary>

Once `objspace_xmalloc0` calls `malloc(size)`, the libc allocator takes over. Sidekiq runs on glibc or jemalloc.

**glibc 2.44:** every thread has a tcache (16 entries per bin by default in 2.44, 76 bins, the 760 B structure allocated lazily on first free); a hit needs no lock. Misses enter `_int_malloc` (small bins, unsorted, large bins, top chunk; fastbins are gone in 2.44) and then `sysmalloc`: the main arena grows `[heap]` with `brk`; requests at or above `mmap_threshold` (128 KiB default, raised dynamically up to 32 MiB) or large non-main-arena blocks use `mmap`. There are 8 × CPU arenas by default, each with its own lock and free chunks. See the glibc malloc post for source detail.

**jemalloc 5.2.1:** `je_malloc` runs an inline fast path (tsd, size ≤ 4096, ticker; `jemalloc/src/jemalloc.c:2323-2341`) that reads the tcache bin; misses go `malloc_default → imalloc_body` (`jemalloc/src/jemalloc.c:2028`) → `arena_malloc_hard` (`jemalloc/src/arena.c:1514`), quantizing to a size class and carving a region out of a slab bitmap; a new slab may need a new extent via `extent_grow_retained` (`jemalloc/src/extent.c:1297`) → `pages_map` (`jemalloc/src/pages.c:179`) → `mmap`. x86_64 has 232 size classes (36 small, max small 14336 B); quantization wastes up to ~20% inside the class in exchange for O(1) bitmap allocation and uniform stats.

**Kernel:** `mmap`/`brk` only add a VMA to the virtual address space — `mmap` is bookkeeping (~1.7 µs measured) and allocates no user page. The first write to a page raises a fault: `handle_mm_fault` allocates a physical page from the buddy allocator, installs a PTE, and retries the instruction. RSS counts touched pages; cgroup `memory.current` grows when pages are charged (including page cache, page tables and slab), not when `malloc` returns. With THP enabled a single fault can bring in a 2 MiB page. See jemalloc notes chapter 8 and Why Is It Called the Heap for the kernel side.

| | glibc 2.44 | jemalloc 5.2.1 |
| --- | --- | --- |
| Thread cache | tcache, 16 per bin, 76 bins | tcache, per-size cache bins, LIFO |
| Reuse structures | chunk + bins + top | extent + slab + bin (`slabcur`/nonfull/full) |
| Large/new memory | `brk` (main arena) / `mmap` (≥128 KiB, dynamic threshold) | `mmap` extent, split into slabs or used whole for large |
| Return policy | small chunks stay in tcache/arena; mmap chunks `munmap` immediately | dirty → decay (10 s default) → `madvise`/`munmap` |
| Common knobs | `MALLOC_ARENA_MAX`, `malloc_trim(0)` | `MALLOC_CONF=dirty_decay_ms:0,narenas:2,background_thread:true` |

</details>

## 五、释放（1）：引用消失之后，Sidekiq 与 Rails 先清什么

`perform` 返回、异常处理结束、`process` 返回后，局部变量消失，但有几个"必须先做"的清理动作决定了哪些东西真的变成垃圾：

1. **`Processor` 不保存 job**：`process_one` 是 `@job = fetch; process(@job) if @job; @job = nil`（`sidekiq/lib/sidekiq/processor.rb:86-90`）。`@job` 是 `UnitOfWork`，同时持有 `jobstr`，这里置 nil 后 server 侧没有它的引用；`BasicFetch` 的 `acknowledge` 是空操作（`sidekiq/lib/sidekiq/fetch.rb:15-18`），Pro 的可靠 fetch 会在这时 ACK Redis。
2. **线程局部 context 被清掉**：`JobLogger#prepare` 建一个小 Hash `h` 放到 `Thread.current[:sidekiq_context]`（`sidekiq/lib/sidekiq/job_logger.rb:33-42`），`ensure` 里一定置 `nil`（`sidekiq/lib/sidekiq/job_logger.rb:49-50`）。所以日志上下文不会跨 job 留对象；`JobLogger#call` 结束时往 `Sidekiq::Context` 写的 `elapsed` 也跟着被清掉（`sidekiq/lib/sidekiq/job_logger.rb:19`）。
3. **Rails executor 的 complete 钩子**：`@reloader.call` 包住整个作业（`sidekiq/lib/sidekiq/processor.rb:146`、`sidekiq/lib/sidekiq/rails.rb:16-20`）。作业结束时，`ActiveRecord::QueryCache::ExecutorHooks.complete` 关闭并清空查询缓存（`rails/activerecord/lib/active_record/query_cache.rb:50-55`），`ConnectionPool::ExecutorHooks.complete` 释放本线程的活跃连接、还给连接池（`rails/activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb:219-228`）。**查询缓存的结果集数组在 job 执行期间会一直攒着**，到 complete 才变成垃圾；连接对象本身留在池里，不是释放。
4. **失败重试会再解析一遍并放大**：`JobRetry#local` rescue 后重新 `Sidekiq.load_json(jobstr)` 得到第二份 `msg`（`sidekiq/lib/sidekiq/job_retry.rb:128`），填 `error_message`/`error_class`，若开了 `backtrace` 还会清洗并把回溯序列化（`sidekiq/lib/sidekiq/job_retry.rb:170-178`）；最后 `Sidekiq.dump_json(msg)` 再生成一份 JSON 推进 Redis（`sidekiq/lib/sidekiq/job_retry.rb:204-206`）。所以失败路径的瞬时峰值会明显高于成功路径：原始 `job_hash`、重新解析的 `msg`、错误/回溯字符串和 `dump_json` 的 JSON 缓冲叠在一起；`backtrace: true` 要付字符串和 JSON 两份代价（`sidekiq/lib/sidekiq/job_retry.rb:326-327`）。

**不随 job 结束释放的东西**：`Processor#run` 是 `process_one until @done`（`sidekiq/lib/sidekiq/processor.rb:78`），线程本身和它的机器栈/VM 栈活到进程退出；Redis 连接池、ActiveRecord 连接池、加载的类/常量、类级缓存也都在；作业里创建但被全局容器/缓存抓住的对象不会死。Rails executor 的 complete 只负责"引用和连接"，**它不会调用 `GC.start`，也不会 `malloc_trim` 或让分配器把页还给内核**。

<details markdown="1">
<summary>English · Release 1: what Sidekiq and Rails clear first</summary>

After `perform` returns, exception handling unwinds and `process` returns, locals are gone — but a few cleanup steps decide what actually becomes garbage:

1. **The `Processor` drops the job:** `process_one` is `@job = fetch; process(@job) if @job; @job = nil` (`sidekiq/lib/sidekiq/processor.rb:86-90`). `@job` is the `UnitOfWork` that also holds `jobstr`; once it is nil the server holds no reference. `BasicFetch#acknowledge` is a no-op (`sidekiq/lib/sidekiq/fetch.rb:15-18`); Sidekiq Pro's reliable fetch ACKs Redis here.
2. **Thread-local context is cleared:** `JobLogger#prepare` puts a small hash on `Thread.current[:sidekiq_context]` (`sidekiq/lib/sidekiq/job_logger.rb:33-42`) and always nils it in `ensure` (`sidekiq/lib/sidekiq/job_logger.rb:49-50`). No logging context leaks across jobs; `Sidekiq::Context`'s `elapsed` write (`sidekiq/lib/sidekiq/job_logger.rb:19`) goes away with it.
3. **Rails executor completion hooks:** `@reloader.call` wraps the job (`sidekiq/lib/sidekiq/processor.rb:146`, `sidekiq/lib/sidekiq/rails.rb:16-20`). At completion, `ActiveRecord::QueryCache::ExecutorHooks.complete` disables and clears the query cache (`rails/activerecord/lib/active_record/query_cache.rb:50-55`) and `ConnectionPool::ExecutorHooks.complete` releases the thread's active connection back to the pool (`rails/activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb:219-228`). Query-cache result arrays accumulate **during** the job and only become garbage at complete; the connection object stays in the pool.
4. **Retries re-parse and amplify:** on rescue, `JobRetry#local` parses `jobstr` a second time into `msg` (`sidekiq/lib/sidekiq/job_retry.rb:128`), fills `error_message`/`error_class`, cleans and serializes a backtrace if enabled (`sidekiq/lib/sidekiq/job_retry.rb:170-178`), then `Sidekiq.dump_json(msg)` builds another JSON string for Redis (`sidekiq/lib/sidekiq/job_retry.rb:204-206`). So a failing path peaks clearly above a successful one: the original `job_hash`, the re-parsed `msg`, error/backtrace strings and the `dump_json` buffer coexist; `backtrace: true` pays for both the strings and the JSON (`sidekiq/lib/sidekiq/job_retry.rb:326-327`).

**What does not go away with the job:** `Processor#run` loops `process_one until @done` (`sidekiq/lib/sidekiq/processor.rb:78`), so the thread and its machine/VM stacks live until process exit; Redis and ActiveRecord connection pools, loaded classes/constants and class-level caches remain; objects captured by global containers or caches never die. Rails executor completion only clears references and connections — **it does not call `GC.start`, `malloc_trim`, or make the allocator return pages to the kernel**.

</details>

## 六、释放（2）：GC 的标记、惰性清扫与整页 munmap

引用消失只是"可回收"，真正回收由下一次 GC 完成。触发器有四条：slot 页不够（`heap_prepare` 里 `gc_start(GPR_FLAG_NEWOBJ)`，`ruby/gc.c:2514-2518`）、`malloc_increase_bytes` 超过 `malloc_limit`（`ruby/gc.c:12449-12454`）、`oldmalloc_increase_bytes` 超过上限（`ruby/gc.c:9440-9442`）以及显式 `GC.start`。Sidekiq 自己不调 GC，所以 GC 总是发生在某个 job 或归还循环的分配点上。

GC 分两段：

**标记**：从根（线程栈、VM 栈、全局变量/常量、remembered set）出发标记活对象；这一篇不重复三色 bitmap 与写屏障，见 [CRuby GC 内部](/posts/cruby-gc-internals/) 与 [GC 笔记第 4 章](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-gc-notes/04-mark-writebarrier.md)。

**清扫**：`gc_sweep`（`ruby/gc.c:6246`）并不一次扫完所有页，它把页挂进 sweeping 队列、打上 `before_sweep`，后续分配在 `heap_prepare` 里继续 `gc_sweep_continue`、`gc_sweep_step`（`ruby/gc.c:6026`）按预算扫页。对每个死对象：

```text
gc_sweep_page → obj_free()                  ruby/gc.c:3522
                  ├─ T_STRING → rb_str_free()  ruby/gc.c:3603 → ruby/string.c:1542
                  ├─ T_ARRAY  → rb_ary_free()  ruby/gc.c:3606 → ruby/array.c:858
                  └─ T_HASH / T_OBJECT → 释放外部表 / ivar
                → heap_page_add_freeobj()   ruby/gc.c:2040  slot 回 freelist
                → objspace_xfree()          ruby/gc.c:12825-12835
                    → objspace_malloc_increase(..., FREE) { free(ptr); }  # 调用 libc free
```

注意 `objspace_malloc_increase` 是在 `free(ptr)` 之后才把 `malloc_increase_bytes` 减掉的（`ruby/gc.c:12831-12835`），所以 `GC.stat[:malloc_increase_bytes]` 反映的是**还没来得及 free 的外部字节**；清扫完成前它不会降。

页什么时候离开进程？只有整页全空、并且超出 Ruby 的目标空闲比例时：

```text
全页无活对象 → 移入 tomb heap（GC.stat[:heap_tomb_pages]）
  → gc_sweep_finish()                 ruby/gc.c:5982
      → heap_pages_free_unused_pages() ruby/gc.c:2136
          → heap_page_free()           ruby/gc.c:2127
              → heap_page_body_free()  ruby/gc.c:2109
                  → munmap(page_body, HEAP_PAGE_SIZE)  ruby/gc.c:2116   # 64 KiB 整页
```

几个容易记错的点：

- **Ruby 3.3.8 对 GC 槽页不做 `madvise`**，只有整页 `munmap`；`malloc_trim(0)` 仅在启动路径 `rb_gc_prepare_heap` 里（`ruby/gc.c:9987-9998`），不是每次 GC 都调。
- 如果一页上还留着一个活对象，这一页就不能进 tomb——这就是**堆碎片**。`GC.compact` 把活对象搬到一侧，才能凑出整页；但整页是否归还还受空闲 slot 比例策略约束（`ruby/gc-notes` 第 3、5 章实测了 `free_slots_max_ratio = 0.65`）。
- **finalizer 会延迟释放**：带 `dfree` 的 `TypedData` 对象在清扫时先 `make_zombie`（`ruby/gc.c:3434`），资源要等 postponed job 跑 finalizer 才释放；所以带 C 扩展句柄的对象不会在同一轮清扫里立刻 `xfree`。

`GC.stat` 里怎么对应这几步：

| 键 | 含义 | 什么时候看 |
| --- | --- | --- |
| `heap_live_slots` | 活对象占的 slot 数 | 单调涨 = 应用层泄漏 |
| `heap_free_slots` | 已回 freelist 的 slot 数 | 清扫后会涨；高不一定是坏事 |
| `heap_eden_pages` | 还有活对象的页 | 不降 = 碎片或页保留 |
| `heap_tomb_pages` | 全空、待归还的页 | 瞬时值；`gc_sweep_finish` 后常回到 0 |
| `malloc_increase_bytes` | 自上次 GC 的 malloc 增量 | 大字符串/结果集/JSON 的压力计 |
| `oldmalloc_increase_bytes` | 老对象持有的 malloc 增量 | 超过上限会让下一次 GC 升 major |

<details markdown="1">
<summary>English · Release 2: GC mark, lazy sweep, and whole-page munmap</summary>

Gone references are only collectable; the next GC actually reclaims them. GC fires on one of four triggers: no free slot page (`gc_start(GPR_FLAG_NEWOBJ)` inside `heap_prepare`, `ruby/gc.c:2514-2518`), `malloc_increase_bytes > malloc_limit` (`ruby/gc.c:12449-12454`), `oldmalloc_increase_bytes` over its limit (`ruby/gc.c:9440-9442`), or an explicit `GC.start`. Sidekiq never calls GC itself, so collections happen at allocation points inside a job or the loop.

**Mark** walks roots (thread stacks, VM stacks, globals/constants, remembered set) and marks live objects; the tricolor bitmap and write barriers are covered in the CRuby GC post and GC notes chapter 4.

**Sweep** does not scan every page at once: `gc_sweep` (`ruby/gc.c:6246`) queues pages with `before_sweep`, and subsequent allocations continue through `gc_sweep_continue` / `gc_sweep_step` (`ruby/gc.c:6026`) with a budget. For each dead object, `obj_free` (`ruby/gc.c:3522`) dispatches to `rb_str_free` (`ruby/gc.c:3603`, `ruby/string.c:1542`) or `rb_ary_free` (`ruby/gc.c:3606`, `ruby/array.c:858`) and frees external tables; the slot goes back to the freelist via `heap_page_add_freeobj` (`ruby/gc.c:2040`). External memory returns through `objspace_xfree` (`ruby/gc.c:12825-12835`), where `free(ptr)` runs inside `objspace_malloc_increase(..., FREE)`; the malloc counter is decremented after `free`, so `malloc_increase_bytes` only drops once sweeping reaches those objects.

**When does a page leave the process?** Only when every slot is free and Ruby's free-slot ratio target allows it: the page goes to the tomb heap (`heap_tomb_pages`), then `gc_sweep_finish` (`ruby/gc.c:5982`) → `heap_pages_free_unused_pages` (`ruby/gc.c:2136`) → `heap_page_free` (`ruby/gc.c:2127`) → `heap_page_body_free` (`ruby/gc.c:2109`) → `munmap(page_body, 64 KiB)` (`ruby/gc.c:2116`).

Three details easy to get wrong: Ruby 3.3.8 does **not** `madvise` GC slot pages — only whole-page `munmap`; `malloc_trim(0)` appears only in the startup helper `rb_gc_prepare_heap` (`ruby/gc.c:9987-9998`), not on every GC; and finalizable `TypedData` objects first become `T_ZOMBIE` via `make_zombie` (`ruby/gc.c:3434`) and release their resources from a postponed job, not in the same sweep. Fragmentation is simply pages that still hold one live object; `GC.compact` can pack them so whole pages become empty, but whether pages are returned is still bounded by the free-slot target ratio (0.65 in the GC notes).

`GC.stat` maps to these steps: `heap_live_slots` (growth = leak), `heap_free_slots` (grows after sweep), `heap_eden_pages` (flat = fragmentation or retained pages), `heap_tomb_pages` (transient; often 0 after `gc_sweep_finish`), `malloc_increase_bytes` (large string/result-set/JSON pressure), and `oldmalloc_increase_bytes` (over limit forces the next GC major).

</details>

## 七、释放（3）：`free` 之后，内存停在哪一层

`ruby/gc.c:12831-12835` 调用的 `free(ptr)` 之后，故事还没有结束：**libc 的 `free` 默认不把页还给内核**。

### 7.1 glibc：tcache → bins → 只有大块立刻 munmap

- 小块先压回本线程的 tcache（2.44 每档 16 个）；满了才进 `_int_free`，在 arena 里与相邻空闲 chunk 合并，按大小挂到 small/large/unsorted bin，或贴着 top 合并。
- **只有 `IS_MMAPPED` 的 chunk（≥ `mmap_threshold` 单独 mmap 出来的）在 free 时直接 `munmap`**。小块即使全 free，RSS 也常常不动，因为页还在 arena 的 freelist 里。
- 想让主 arena 归还得靠 `malloc_trim(0)`（内部 `madvise(MADV_DONTNEED)`）或缩小 top；这也解释了站内实测：400 MiB 全 free 后 RSS 一动不动，`malloc_trim(0)` 才掉到 2.8 MB（见 [glibc malloc 文章](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/_posts/2026-12-04-malloc-memory-management-glibc.md)）。
- 多线程（Sidekiq 每个 Processor 一个线程）会把分配摊到多个 arena 上；每个 arena 各自留空闲 chunk，所以 RSS 近似等于**所有 arena 的空闲量之和**。Sidekiq wiki 把 `MALLOC_ARENA_MAX=2` 称为最接近银弹的一刀，代价是锁竞争，见 [Sidekiq 调优与排错](/posts/sidekiq-tuning-and-pitfalls/)。

### 7.2 jemalloc：tcache → slab 退役 → dirty → decay

- `je_free` 先走 `free_fastpath`（`jemalloc/src/jemalloc.c:2806`、`jemalloc/src/jemalloc.c:2863`）：如果调用方没给 size，就通过 rtree 反查 `szind` 与是否 slab；命中 tcache 就压回去。栈满时倒一半回 bin。
- slab 释放到 `nfree == nregs` 时整块退役：`arena_slab_reg_dalloc` 清位图，`arena_dalloc_bin_locked_impl` 发现全空后 `arena_dalloc_bin_slab`（`jemalloc/src/arena.c:1695-1699`）。
- 退役的 extent 先挂进 `extents_dirty`（`jemalloc/src/arena.c:255-267`）。**默认 `dirty_decay_ms=10000`**：10 秒内还留在 dirty，之后 decay 才调 `pages_purge_forced`（`jemalloc/src/pages.c:327`，`madvise(MADV_DONTNEED)`，或编译期选择 `MADV_FREE` 的 lazy purge，`jemalloc/src/pages.c:310-320`）；如果开启了 retain，extent 还会进 retained 而不是 `munmap`（`jemalloc/src/extent.c:1807`）。`MALLOC_CONF=dirty_decay_ms:0` 让 free 时立刻 purge；`background_thread:true` 把衰减放到后台线程。
- 这就是"jemalloc 通常比 glibc RSS 低、但 `free` 后不是立刻掉"的原因：它给了 decay 一个时间窗口。调参见 [jemalloc 全景](/posts/jemalloc-internals-overview/) 与 [jemalloc 笔记第 6 章](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/06-alloc-free-path.md)。

### 7.3 内核：`madvise` 与 `munmap` 才真正降 RSS

- `madvise(MADV_DONTNEED)` 立刻丢页，RSS 立刻降；`MADV_FREE` 只打标记，RSS 暂不变，等内存压力才回收。`munmap` 把页框还给 buddy。站内实测 512 MiB 映射：`mmap` 后 RSS 只涨 64 KB，逐页写入后涨满 512 MiB，`MADV_DONTNEED` 立刻回到 1.9 MB（见 [jemalloc 笔记第 8 章](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jemalloc-notes/08-syscall-vma-fault.md)）。
- cgroup 的 `memory.current` 还包含 page cache、slab、页表；所以容器 OOM 时 RSS 可能远低于 limit。`ps` 的 RSS 会把共享页在每个进程各算一次，判断物理成本用 PSS（`/proc/<pid>/smaps_rollup`）。
- 在 fork 出的 Sidekiq/Puma 子进程里，共享页会被第一次 GC 打碎：GC 写 mark bit 就会弄脏整页，`ΣPss` 从 67 MB 涨到 234 MB（站内实测，见 [Rails 进程的内存分层](/posts/memory-layers-of-a-rails-process/) 与 [Sidekiq 进程的内存账](/posts/sidekiq-process-memory/)）。

<details markdown="1">
<summary>English · Release 3: where memory sits after free</summary>

After the `free(ptr)` at `ruby/gc.c:12831-12835`, the story is not over: **libc `free` usually does not return pages to the kernel.**

**glibc:** small chunks go back to the thread's tcache (16 per bin in 2.44); when full they enter `_int_free`, merge with neighbours in the arena, and land in small/large/unsorted bins or merge with top. **Only `IS_MMAPPED` chunks (separately mmap'd at or above `mmap_threshold`) are unmapped on free.** Freely freed small chunks leave RSS untouched because pages stay in the arena's free lists. Reclaiming the main arena needs `malloc_trim(0)` (internally `madvise(MADV_DONTNEED)`) or shrinking top; the site's measurement: after freeing 400 MiB RSS did not move, and `malloc_trim(0)` took it to 2.8 MB. Threads (one Processor thread each) spread allocations across arenas, each keeping its own free chunks, so RSS approaches the sum of all arena slack; Sidekiq's wiki calls `MALLOC_ARENA_MAX=2` the closest thing to a silver bullet, at the cost of lock contention.

**jemalloc:** `je_free` first tries `free_fastpath` (`jemalloc/src/jemalloc.c:2806`, `jemalloc/src/jemalloc.c:2863`): without a size hint it reads the rtree to recover `szind` and the slab flag, then pushes into the tcache; a full bin flushes half. A slab whose `nfree == nregs` is retired (`arena_slab_reg_dalloc` and `arena_dalloc_bin_locked_impl` → `arena_dalloc_bin_slab`, `jemalloc/src/arena.c:1695-1699`). Retired extents go to `extents_dirty` (`jemalloc/src/arena.c:255-267`); with the default `dirty_decay_ms=10000` they stay dirty for 10 seconds, and decay later calls `pages_purge_forced` (`jemalloc/src/pages.c:327`, `madvise(MADV_DONTNEED)`, or the lazy `MADV_FREE` path at `jemalloc/src/pages.c:310-320`). With retain enabled extents may move to retained instead of being unmapped (`jemalloc/src/extent.c:1807`). Setting `dirty_decay_ms:0` purges immediately; `background_thread:true` moves decay to a background thread. This is why jemalloc usually keeps RSS lower than glibc but still does not drop RSS the instant `free` returns.

**Kernel:** `madvise(MADV_DONTNEED)` drops pages and RSS immediately; `MADV_FREE` only marks them and waits for pressure. `munmap` returns frames to buddy. Measured on this site with a 512 MiB mapping: after `mmap` RSS grew only 64 KB; touching every page grew it to 512 MiB; `MADV_DONTNEED` brought it back to 1.9 MB immediately. cgroup `memory.current` also includes page cache, slab and page tables, so a container can OOM below its RSS limit; `ps` RSS double-counts shared pages across processes, so deployment math uses PSS (`/proc/<pid>/smaps_rollup`). After fork, the first GC in each child dirties shared pages (mark bits), taking measured `ΣPss` from 67 MB to 234 MB.

</details>

## 八、实测：一个最小 job 的申请/释放账

脚本在 [`sidekiq-notes/lab/memory_path/job_memory_lab.rb`](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/sidekiq-notes/lab/memory_path/job_memory_lab.rb)，不启动 Rails，只模拟 server 侧拿到 job JSON 后的动作：`JSON.parse` → `klass.new` → `perform`（2000 个小 Hash/字符串 + 100 个 2 KiB 字符串 + 一个 40 MiB 大字符串）→ 丢引用 → GC。环境：Linux 6.18.63 / glibc 2.44 / Ruby 3.3.8 / 16 核。

```console
$ ruby sidekiq-notes/lab/memory_path/job_memory_lab.rb
== 场景 1：一条 job 的申请与释放 ==
jobstr bytes=3370 memsize=3411
baseline                   rss= 15164 KB  heap_live_slots=19351 heap_free_slots=7148 heap_allocated_pages=26 heap_eden_pages=26 heap_tomb_pages=0 malloc_increase_bytes=1384 total_allocated_objects=68645 minor_gc_count=7 major_gc_count=7
after job (before GC)      rss= 54916 KB  heap_live_slots=23565 heap_free_slots=8662 heap_allocated_pages=34 heap_eden_pages=34 heap_tomb_pages=0 malloc_increase_bytes=848 total_allocated_objects=79086 minor_gc_count=8 major_gc_count=7
after GC.start x3          rss= 15856 KB  heap_live_slots=19366 heap_free_slots=12861 heap_allocated_pages=34 heap_eden_pages=34 heap_tomb_pages=0 malloc_increase_bytes=848 total_allocated_objects=79112 minor_gc_count=8 major_gc_count=11
after GC.compact           rss= 15856 KB  heap_live_slots=19376 heap_free_slots=12851 heap_allocated_pages=34 heap_eden_pages=34 heap_tomb_pages=0 malloc_increase_bytes=848 total_allocated_objects=79145 minor_gc_count=8 major_gc_count=12

== 场景 2：80 万短命对象，观察堆页归还 ==
baseline                   rss= 15856 KB  heap_live_slots=19404 heap_free_slots=12823 heap_allocated_pages=34 heap_eden_pages=34 heap_tomb_pages=0 malloc_increase_bytes=3752 total_allocated_objects=79173 minor_gc_count=8 major_gc_count=12
after 800k Object.new      rss= 57524 KB  heap_live_slots=819372 heap_free_slots=8631 heap_allocated_pages=520 heap_eden_pages=520 heap_tomb_pages=0 malloc_increase_bytes=848 total_allocated_objects=879204 minor_gc_count=16 major_gc_count=14
after GC.start x3          rss= 23688 KB  heap_live_slots=19371 heap_free_slots=106598 heap_allocated_pages=89 heap_eden_pages=89 heap_tomb_pages=0 malloc_increase_bytes=848 total_allocated_objects=879232 minor_gc_count=16 major_gc_count=17
```

读数拆成五条：

1. **`jobstr` 3370 B / `memsize_of` 3411 B**：确认正文超过 615 B 的嵌入上限，走 `xmalloc`；`JSON.parse` 之后 `heap_live_slots` 涨 4214，是解析出的 Hash/Array/String 与作业体对象。
2. **RSS 15.1 MB → 54.9 MB → 15.9 MB**：job 里 40 MiB 字符串超过 glibc 32 MiB 的 max mmap threshold，走独立 `mmap`；GC 清扫到 `obj_free` 时 `free` → `munmap`，39 MB 立刻还回内核。剩下的 ~700 KB 是 2 KiB 字符串、Hash 表等小块留在 glibc arena 里，以及多出的 8 个 GC 页。
3. **`heap_live_slots` 回到 baseline，但 `heap_eden_pages` 26 → 34 没降**：清扫把 slot 还回 freelist（`heap_free_slots` 7,148 → 12,861），但这些页上的空闲 slot 比例还没超过 Ruby 的 65% 目标，Ruby 把它们留下来给下一个 job 复用——这是复用，不是泄漏。`GC.compact` 只解开碎片，不改变"按比例保留空闲 slot"的策略，所以 RSS 也没动。
4. **场景 2 才看到整页归还**：80 万对象把页推到 520 页，GC 后回到 89 页、RSS 57.5 → 23.7 MB；`heap_tomb_pages` 快照是 0，因为这一轮 `gc_sweep_finish` 已经把可归还的 tomb 页 `munmap` 掉了，tomb 是过程状态不是最终状态。
5. **`malloc_increase_bytes` 848**：这是上次 GC 之后的计数，不要把它当"当前 malloc 活内存"；要看活内存用分配器 stats（jemalloc `allocated/active/resident`）或 `ObjectSpace.memsize_of_all`。

<details markdown="1">
<summary>English · Measurement: allocation and release ledger of one minimal job</summary>

The script lives at [`sidekiq-notes/lab/memory_path/job_memory_lab.rb`](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/sidekiq-notes/lab/memory_path/job_memory_lab.rb). It starts no Rails app and only simulates the server side after receiving a job JSON: `JSON.parse` → `klass.new` → `perform` (2000 small hashes/strings + 100 × 2 KiB strings + one 40 MiB string) → drop references → GC. Environment: Linux 6.18.63 / glibc 2.44 / Ruby 3.3.8 / 16 cores.

Five readings:

1. **`jobstr` 3370 B vs `memsize_of` 3411 B** confirms the body exceeds the 615 B embed limit and goes through `xmalloc`; `heap_live_slots` rises by 4214 after `JSON.parse`, covering the parsed Hash/Array/String graph and the job body objects.
2. **RSS 15.1 → 54.9 → 15.9 MB**: the 40 MiB string is above glibc's 32 MiB max mmap threshold, so it is a separate `mmap`; when the sweep reaches `obj_free`, `free` → `munmap` returns 39 MB to the kernel immediately. The remaining ~700 KB is small chunks (2 KiB strings, hash tables) staying in glibc arenas plus 8 extra GC pages.
3. **`heap_live_slots` returns to baseline while `heap_eden_pages` stays 34 instead of 26**: sweep returns slots to the freelist (`heap_free_slots` 7,148 → 12,861), but the free-slot ratio has not crossed Ruby's 65% target, so the pages stay for the next job — reuse, not a leak. `GC.compact` removes fragmentation but does not change that ratio policy, so RSS stays.
4. **Only scene 2 shows page return**: 800k objects push pages to 520; after GC they fall to 89 with RSS 57.5 → 23.7 MB. The `heap_tomb_pages` snapshot is 0 because `gc_sweep_finish` already `munmap`'d the returnable tomb pages; tomb is an intermediate state.
5. **`malloc_increase_bytes` 848** is the counter since the last GC, not current live malloc bytes; use allocator stats (`allocated/active/resident` in jemalloc) or `ObjectSpace.memsize_of_all` for live malloc memory.

</details>

### 8.1 生产对照：一个真实导入 worker 的内存曲线

最小 job 能把机制对上数字，但真实 worker 长什么样？下面是一个生产 Rails 应用的导入类 Sidekiq 进程（已脱敏）：单进程 3 线程，容器内存上限 4 GiB，job 耗时 p50 约 3.7 秒、p99 约 7.4 秒。数字来自容器监控里的**不可回收内存**，不是 RSS，也没有同期的 `GC.stat`。

> 版本与正文不同：生产是 Ruby 3.4.11、Sidekiq 7.3.10、Rails 8.1.4，并通过 `LD_PRELOAD` 加载 jemalloc（按基础镜像的发行版推断为 5.3.0）。所以这里只对照现象，不套用正文的源码行号。Ruby 3.4 的 `GC.stat` 也没有 `heap_tomb_pages`，对应地要看 `heap_empty_pages`。
{: .prompt-info }

| 阶段 | 不可回收内存 | 说明 |
| --- | --- | --- |
| 启动后 10 分钟内 | 约 650–745 MiB | 大部分是 Rails 启动本身 |
| 开始跑 job 约 20 分钟 | 约 800–940 MiB | 预热：代码路径、连接、缓存、堆页陆续到位 |
| 再持续负载约 7 小时 | 再涨约 100 MiB | 斜率明显变缓，但没有完全走平 |
| 负载停止，CPU 归零 15 分钟 | 914 → 919 MiB | 没有下降 |

三条读数：

1. **job 停了，内存没有跟着降。** 空闲 15 分钟远超 jemalloc 默认 10 秒的 decay 窗口。一个合理的解释是：没有新的分配，Ruby 就没有机会触发 GC；没开 `background_thread` 时，jemalloc 的 decay 也要靠分配和释放来推进。但这是推断，只凭容器监控分不清内存留在活对象、GC 空闲页还是分配器里。
2. **"空闲就不降"也不是定律。** 同一服务的另一个实例，曾在几乎空闲时从约 1256 MiB 降到约 1010 MiB。
3. **长寿命实例会继续涨。** 有一个实例在 3.6 天里从约 690 MiB 涨到约 1420 MiB，主要涨在有负载的时段，空闲时大体持平。这条曲线**不能**证明泄漏：对象滞留、堆碎片和缓存增长都可能画出同样的形状。

另外，其中一个容器还有约 210 MiB 可回收内存（主要是 page cache），这就是 7.3 节说的"cgroup 内存不等于 RSS"。

要把第 3 条钉到某一层，需要每分钟按**进程**采一组数：RSS、`heap_live_slots`、`heap_free_slots`、`heap_eden_pages`，加上 jemalloc 的 `allocated/active/resident`。按 job 记录前后差值不太可靠，因为多个线程共用一个进程，别的 job 的分配也会算进来。

<details markdown="1">
<summary>English · Production comparison: the memory curve of a real import worker</summary>

This is an anonymized import-type Sidekiq process from a production Rails app: one process, 3 threads, a 4 GiB container limit, job durations of about 3.7 s at p50 and 7.4 s at p99. The numbers are **non-evictable container memory**, not RSS, and there is no matching `GC.stat` data.

Versions differ from the body of this post: Ruby 3.4.11, Sidekiq 7.3.10, Rails 8.1.4, and jemalloc through `LD_PRELOAD` (5.3.0, inferred from the base image's distribution). Compare the behavior, not the source line numbers. `GC.stat` in Ruby 3.4 has no `heap_tomb_pages`; look at `heap_empty_pages` instead.

| Phase | Non-evictable memory | Note |
| --- | --- | --- |
| First 10 minutes after boot | about 650–745 MiB | mostly Rails boot itself |
| About 20 minutes into jobs | about 800–940 MiB | warm-up: code paths, connections, caches, heap pages |
| About 7 more hours of load | about 100 MiB more | much slower growth, but not fully flat |
| Load stopped, CPU at zero for 15 minutes | 914 → 919 MiB | no drop |

1. **The jobs stopped and memory did not follow.** Fifteen idle minutes is far beyond jemalloc's default 10-second decay window. A plausible explanation is that without allocations Ruby has no occasion to start a GC, and without `background_thread` jemalloc's decay is also driven by allocation and free activity. This is an inference: container metrics alone cannot tell live objects, free GC pages and allocator slack apart.
2. **"Idle never shrinks" is not a law either.** Another instance of the same service fell from about 1256 to about 1010 MiB while nearly idle.
3. **Long-lived instances keep growing.** One went from about 690 to about 1420 MiB over 3.6 days, mostly during load and roughly flat when idle. That curve does **not** prove a leak: retained objects, heap fragmentation and cache growth can all draw the same shape.

One container also held about 210 MiB of evictable memory (mostly page cache), which is section 7.3's point that cgroup memory is not RSS.

To pin the third reading to a layer, sample once a minute **per process**: RSS, `heap_live_slots`, `heap_free_slots`, `heap_eden_pages`, plus jemalloc's `allocated/active/resident`. Per-job deltas are less reliable because threads share one process, so other jobs' allocations are counted too.

</details>

## 九、要做什么：按层排查

看到现象先别改 GC 参数。按下面顺序把问题钉到一层：

| 现象 | 落在哪层 | 先看什么 | 动作 |
| --- | --- | --- | --- |
| 一个 job 跑完 RSS 不降 | L2/L3 正常保留 | `heap_live_slots` 平、`heap_eden_pages` 平、RSS 到平台期 | 不用治；除非平台期超预算，再考虑减少 worker 数或周期性重启 |
| `heap_live_slots` 持续单调涨 | L1 应用对象 | 7 天趋势、heap dump（`ObjectSpace.dump_all`） | 查全局容器、类级缓存、查询缓存、未释放的 job 引用；这不是 `GC.start` 能解决的 |
| `heap_live_slots` 平但 RSS 斜着涨 | L2 碎片 / L3 分配器 | `heap_eden_pages` 不降、分配器 `resident - active`、`smaps_rollup` | 先 `GC.compact` 看是否碎片；再看 glibc arena（`MALLOC_ARENA_MAX=2`）或 jemalloc `dirty_decay_ms:0` |
| 单个 job 瞬时峰值很高 | L1/L3 负载本身 | `memory_profiler`、`stackprof`、`GC.stat` 前后差值 | `find_each`/`in_batches`、`ActiveRecord::Base.uncached`、流式解析 JSON、分块上传；避免整表/整文件进内存 |
| 失败 job 后 RSS 台阶式上涨 | L1 重试路径 | `backtrace` 选项、错误日志大小 | 默认 `backtrace: false`；确实要回溯就用小数行数或放在错误服务里 |
| 容器 OOM 但 RSS 没到 limit | L4 内核/cgroup | `memory.current/stat`、`file`、`slab`、PSS | 看 page cache/页表/slab，不只看 RSS；调 `memory.high` 或移出 cgroup 记账 |
| 线程多了 RSS 台阶上涨 | L3/L4 进程模型 | `MALLOC_ARENA_MAX`、线程数、`VmSize` | 先量线程数与 arena；glibc 收敛 arena 或换 jemalloc；限制并发线程数 |

最后两条可操作原则：

- **少分配比快回收更值钱**：减少一个 100 MB 的临时结果集，胜过调十次 GC 参数；大对象能流式处理就不要整块读进 `String`。
- **先在可控的小 job 上量出形状**：用脚本量 `GC.stat`、`smaps_rollup`、分配器 stats，再决定是不是要改 `GC.compact`/`MALLOC_ARENA_MAX`/`dirty_decay_ms`；不要用 `GC.start` 拍脑袋降 RSS。

<details markdown="1">
<summary>English · What to do: diagnose by layer</summary>

Before touching GC knobs, pin the symptom to a layer:

| Symptom | Layer | Look at first | Action |
| --- | --- | --- | --- |
| RSS does not drop after a job | L2/L3 normal retention | flat `heap_live_slots`, flat `heap_eden_pages`, RSS plateau | nothing; if the plateau exceeds budget, reduce workers or add rolling restarts |
| `heap_live_slots` climbs monotonically | L1 application objects | 7-day trend, heap dump (`ObjectSpace.dump_all`) | find global containers, class-level caches, query caches, retained job references — `GC.start` will not fix this |
| `heap_live_slots` flat but RSS climbs | L2 fragmentation / L3 allocator | flat `heap_eden_pages`, allocator `resident - active`, `smaps_rollup` | try `GC.compact` for fragmentation; then glibc arenas (`MALLOC_ARENA_MAX=2`) or jemalloc `dirty_decay_ms:0` |
| One job spikes memory | L1/L3 workload itself | `memory_profiler`, `stackprof`, before/after `GC.stat` | `find_each`/`in_batches`, `ActiveRecord::Base.uncached`, streaming JSON, chunked uploads; never load whole tables/files |
| RSS ratchets after failed jobs | L1 retry path | `backtrace` option, error log size | keep `backtrace: false` by default; if needed, cap lines or use an error service |
| Container OOM below the RSS limit | L4 kernel/cgroup | `memory.current/stat`, `file`, `slab`, PSS | inspect page cache/page tables/slab, not only RSS; tune `memory.high` or move data out of the cgroup |
| RSS steps up with more threads | L3/L4 process model | `MALLOC_ARENA_MAX`, thread count, `VmSize` | measure threads and arenas; cap glibc arenas or switch to jemalloc; limit concurrency |

Two practical rules: **allocating less beats reclaiming faster** (removing a 100 MB temporary result set beats any GC tuning), and **measure the shape on a small controlled job first** (`GC.stat`, `smaps_rollup`, allocator stats) before changing `GC.compact`, `MALLOC_ARENA_MAX` or `dirty_decay_ms` — never lower RSS by sprinkling `GC.start`.

</details>

## 参考

- Sidekiq wiki：[Memory](https://github.com/sidekiq/sidekiq/wiki/Memory)、[Scaling](https://github.com/sidekiq/sidekiq/wiki/Scaling)、[Problems and Troubleshooting](https://github.com/sidekiq/sidekiq/wiki/Problems-and-Troubleshooting)，访问日期 2026-12-08（wiki commit `28cef14`）。
- 源码：`sidekiq 8.1.8`（`v8.1.8`，commit `424412339d5a45605bf64edb205385374dad523f`）、`rails 8.1.4`、`CRuby v3.3.8`（`b200bad6cd`）、`jemalloc 5.2.1`（`ea6b3e9`）、`glibc 2.44`。
- 站内专栏：[CRuby GC 源码研究](/learning/ruby-gc/)、[jemalloc 与内存管理研究](/learning/jemalloc/)、[分配器阅读笔记](/learning/malloc/)、[Sidekiq 从入门到精通](/learning/sidekiq/)。
- 实验：[`sidekiq-notes/lab/memory_path/job_memory_lab.rb`](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/sidekiq-notes/lab/memory_path/job_memory_lab.rb)。

<!-- source-index:begin -->

## 源码索引

对照版本：[`sidekiq/sidekiq@v8.1.8`](https://github.com/sidekiq/sidekiq/tree/v8.1.8) · [`rails/rails@v8.1.4`](https://github.com/rails/rails/tree/v8.1.4) · [`ruby/ruby@v3_3_8`](https://github.com/ruby/ruby/tree/v3_3_8) · [`jemalloc/jemalloc@ea6b3e9`](https://github.com/jemalloc/jemalloc/tree/ea6b3e9)。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 仓库 | 文件 | 引用位置 | 源码 |
| --- | --- | --- | --- |
| sidekiq/sidekiq | `lib/sidekiq/processor.rb` | L78、L86-L90、L128-L154、L146、L167-L174 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/processor.rb#L78) |
| sidekiq/sidekiq | `lib/sidekiq/fetch.rb` | L15、L15-L18、L39-L49 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/fetch.rb#L15) |
| sidekiq/sidekiq | `lib/sidekiq.rb` | L61-L62 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq.rb#L61-L62) |
| sidekiq/sidekiq | `lib/active_job/queue_adapters/sidekiq_adapter.rb` | L13-L15 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/active_job/queue_adapters/sidekiq_adapter.rb#L13-L15) |
| rails/rails | `activejob/lib/active_job/execution.rb` | L26-L30 | [查看](https://github.com/rails/rails/blob/v8.1.4/activejob/lib/active_job/execution.rb#L26-L30) |
| rails/rails | `activejob/lib/active_job/core.rb` | L69-L75、L193-L197 | [查看](https://github.com/rails/rails/blob/v8.1.4/activejob/lib/active_job/core.rb#L69-L75) |
| rails/rails | `activejob/lib/active_job/arguments.rb` | L82-L83、L132-L133 | [查看](https://github.com/rails/rails/blob/v8.1.4/activejob/lib/active_job/arguments.rb#L82-L83) |
| sidekiq/sidekiq | `lib/sidekiq/rails.rb` | L16-L20 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/rails.rb#L16-L20) |
| ruby/ruby | `gc.c` | L959-L971、L964、L996-L1002、L1920-L1923、L2040、L2109、L2116、L2127、L2136、L2179、L2187、L2227、L2242、L2387、L2505、L2505-L2519、L2514-L2518、L2796、L2945、L3434、L3522、L3603、L3606、L5982、L6026、L6246、L9440-L9442、L9987-L9998、L12432-L12440、L12447-L12454、L12449-L12454、L12610-L12617、L12825-L12835、L12831-L12835 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/gc.c#L959-L971) |
| ruby/ruby | `string.c` | L864-L888、L1542 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/string.c#L864-L888) |
| jemalloc/jemalloc | `src/jemalloc.c` | L2028、L2323-L2341、L2806、L2863 | [查看](https://github.com/jemalloc/jemalloc/blob/ea6b3e9/src/jemalloc.c#L2028) |
| jemalloc/jemalloc | `src/arena.c` | L255-L267、L1514、L1695-L1699 | [查看](https://github.com/jemalloc/jemalloc/blob/ea6b3e9/src/arena.c#L255-L267) |
| jemalloc/jemalloc | `src/extent.c` | L1297、L1807 | [查看](https://github.com/jemalloc/jemalloc/blob/ea6b3e9/src/extent.c#L1297) |
| jemalloc/jemalloc | `src/pages.c` | L179、L310-L320、L327 | [查看](https://github.com/jemalloc/jemalloc/blob/ea6b3e9/src/pages.c#L179) |
| sidekiq/sidekiq | `lib/sidekiq/job_logger.rb` | L19、L33-L42、L49-L50 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/job_logger.rb#L19) |
| rails/rails | `activerecord/lib/active_record/query_cache.rb` | L50-L55 | [查看](https://github.com/rails/rails/blob/v8.1.4/activerecord/lib/active_record/query_cache.rb#L50-L55) |
| rails/rails | `activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb` | L219-L228 | [查看](https://github.com/rails/rails/blob/v8.1.4/activerecord/lib/active_record/connection_adapters/abstract/connection_pool.rb#L219-L228) |
| sidekiq/sidekiq | `lib/sidekiq/job_retry.rb` | L128、L170-L178、L204-L206、L326-L327 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/job_retry.rb#L128) |
| ruby/ruby | `array.c` | L858 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/array.c#L858) |

<!-- source-index:end -->
