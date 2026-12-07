# 05 · 清扫与分代：minor 为什么比 major 便宜 9 倍

> 对照 CRuby **v3.3.8**：`gc.c:6246`（`gc_sweep`）、`1315`（`is_lazy_sweeping`）、
> `1034`（`before_sweep`）、`1104`（`RVALUE_OLD_AGE`）、`2040`（`heap_page_add_freeobj`）、
> `6026`（`gc_sweep_step`）、`2136`（`heap_pages_free_unused_pages`）。

标记决定"谁活着"，清扫决定"把谁的空间收回来，以及什么时候真的还回去"。而分代决定的是
**清扫时可以不看谁**——后者才是 CRuby 快的原因。

## 1. 清扫不是一次遍历，是"按需扫页"

`gc_sweep`（`gc.c:6246`）并不保证扫完所有页：它把页挂进 sweeping 队列，真正的清扫发生在

- 分配时发现当前页没有 slot（`heap_prepare` 里 `is_lazy_sweeping()` 判断，`gc.c:2497`）；
- 或显式 `GC.start(immediate_sweep: true)`。

判断一页是否待扫只看一个位：

```c
/* gc.c:1034，struct heap_page 的 flags */
unsigned int before_sweep : 1;   /* 1 = 还没扫 */
```

```c
/* gc.c:1315 */
#define is_lazy_sweeping(objspace) (GC_ENABLE_LAZY_SWEEP && has_sweeping_pages(objspace))
```

惰性清扫有两个直接后果：

1. **GC 之后 RSS 不会立刻下降**：页还没扫，slot 还没回到 freelist；
2. **单次停顿更短**：清扫被摊到后续分配路径上（代价是分配偶尔会变慢）。

## 2. 一页扫完之后：freelist、tomb、还回 OS

```text
page_sweep(page):
  遍历页内每个 slot
    活的（mark_bits 置位）→ 清 mark 位、保留
    死的               → heap_page_add_freeobj() 塞回 freelist（gc.c:2040）
  若有 finalizer      → 记到 final_slots，延迟到后面跑（GC.stat[:heap_final_slots]）
  全页都空            → 挂进 tomb 链表（GC.stat[:heap_tomb_pages]）→ 可还回 OS
```

三个容易混淆的计数：

| `GC.stat` 键 | 含义 | 什么时候降 |
| --- | --- | --- |
| `heap_free_slots` | 空闲 slot（可立刻分配） | GC 回收后升 |
| `heap_eden_pages` | 还有活对象的页 | 页空了才降 |
| `heap_tomb_pages` | 全空、待归还的页 | `free` 给 OS 后降 |

所以"`heap_free_slots` 很多但 `heap_eden_pages` 不降"= 典型的**碎片**，不是泄漏。

## 3. 分代：minor 与 major 的差别只有"看不看老对象"

| | minor GC | major GC |
| --- | --- | --- |
| 根 | 栈/全局变量 + **remembered set** | 同左（remembered set 不再需要） |
| 扫描范围 | 新生代 + 被 remembered 的老对象 | 全堆 |
| 回收对象 | 只有新生代 | 所有代 |
| 晋升 | 存活者 age +1，满 3 晋升 | **同样 age +1**（`gc_aging`，`gc.c:7027` 在标记路径上） |

**注意：age 不是"活过几次 minor"，而是"被标记过几次"。** `gc_aging()`（`gc.c:7027`）在标记
路径上对每个被标记的对象做 `RVALUE_AGE_INC`，所以连续 3 次 **major** 也会把对象晋升——第 07 篇
的 E7 就是这个实验。顺带：WB 未保护页上的对象**完全不计年龄**（`gc_aging` 里直接跳过），
这又是一个"C 扩展拖慢 GC"的侧面。

年龄实现是每个对象 2 bit（`RVALUE_AGE_BIT_COUNT`，`gc.c:1024`，位图在 `age_bits`）：

```c
/* gc.c:1104 */
#define RVALUE_OLD_AGE 3
```

第 3 次存活就被标成 old（`RUBY_FL_PROMOTED`），此后的 minor GC 只通过 remembered set
碰它，不再逐字段扫描。

## 4. 清扫调用链：从 `gc_sweep` 到一页真正还给 OS

```text
gc_sweep (`gc.c:6246`)
├─ gc_sweeping_enter()                           GC 状态切到 sweeping
├─ gc_sweep_start (`gc.c:5891`)                   ← 对 5 个 size pool 各跑一次
│   └─ gc_sweep_start_heap (`gc.c:5867`)          ← sweeping_page = 页链表头，free_pages = NULL
│        └─ !immediate_sweep 时逐页置 before_sweep = TRUE（`gc.c:5876`）
├─ immediate_sweep ? gc_sweep_rest (`gc.c:6099`)  同步扫光所有池
│                  : 每池各 gc_sweep_step 一次    只扫队列开头几页
└─ gc_sweeping_exit()
```

惰性模式下后半截清扫全在分配路径上：

```text
heap_prepare：heap->free_pages == NULL && is_lazy_sweeping()
  → gc_sweep_continue (`gc.c:6111`)
      → 5 个 size pool 各 gc_sweep_step 一次（`gc.c:6120`）
      → 还是没拿到 slot，且 allocatable_pages 也空了 → gc_sweep_rest（`gc.c:6128`）兜底全扫
```

`gc_sweep_step`（`gc.c:6026`）的预算单位是 **slot，不是页**：

- 攒够 `GC_INCREMENTAL_SWEEP_POOL_SLOT_COUNT = 1024`（`gc.c:1314`）个"池内页"空闲 slot 就收手；
- 已释放超过 `GC_INCREMENTAL_SWEEP_SLOT_COUNT = 2048`（`gc.c:1313`）个 slot 就 `break`；
- 全空的页不进 freelist，直接挪进 tomb，但**一次 step 最多挪 3 页**——
  `GC_SWEEP_PAGES_FREEABLE_PER_STEP = 3`（`gc.c:1099`），且全局配额
  `heap_pages_freeable_pages`（`gc.c:1151`）用完就停（判定在 `gc.c:6054`）。
  这份配额是"回收的 slot 比目标空闲量多出几页"算出来的（`gc.c:8503`），所以小堆上它常常
  是 0——空页宁可留着复用，也不还给 OS。

页真正离开进程只有一条路，入口在 `gc_sweep_finish`（`gc.c:5982`）：

```text
gc_sweep_step 发现 heap->sweeping_page == NULL
  → gc_sweep_finish_size_pool (`gc.c:5926`)    slot 不够时先把 tomb 页捞回来（`gc.c:2328`）
  → 所有池都没 sweeping 页了 → gc_sweep_finish（`gc.c:6087`）
      → heap_pages_free_unused_pages（`gc.c:5987`，定义在 `gc.c:2136`）
          → in_tomb && free_slots == total_slots → heap_page_free (`gc.c:2127`)
              → heap_page_body_free (`gc.c:2109`) → munmap (`gc.c:2116`)
```

两个容易记错的名字：v3.3.8 的 `gc.c` 里**既没有 `heap_page_release`，也没有 `madvise`**。
tomb 页是 64 KB 整块 `munmap`（`HEAP_PAGE_ALLOC_USE_MMAP` 为真时，`gc.c:1002`），不是逐页
`madvise(MADV_DONTNEED)`；`malloc_trim(0)`（`gc.c:9998`）只出现在 `rb_gc_prepare_heap` 里，
管的是 malloc 小块，跟 slot 页无关。

所以"惰性"的确切含义是：**GC 结束时只扫了每个池队头的几页**，`gc_sweep_finish`（以及它里面
那次 `munmap`）要等分配路径把整个 sweeping 队列啃完才会跑。下一节量这个延迟。

## 5. 惰性清扫的代价实测：从 `heap_tomb_pages` 看"什么时候显形"

07 的 E9 盯的是 `heap_free_slots`（扫回了多少 slot）；这一节只盯页：`heap_tomb_pages`
什么时候涨、什么时候归零。同一个机制的两面，别当成两个实验。

构造垃圾有个坑：`x = Array.new(3_000_000) { Object.new }; x = nil` 这样写，栈/寄存器里残留的
旧指针会被保守扫描当成活引用，同一个脚本时好时坏（我第一次跑就撞上了：GC 后 `live` 还是
300 万、`tomb` 恒为 0，之后分配只涨 `eden`）。改成把数组挂在常驻变量上再 `clear`，每次都稳。

```ruby
$hold = Array.new(3_000_000) { Object.new }   # 三百万个对象，占满约 1850 页
$hold.clear                                   # 元素全部变孤儿，数组本身还活着

t = Process.clock_gettime(Process::CLOCK_MONOTONIC)
GC.start(full_mark: true, immediate_sweep: false)
p (Process.clock_gettime(Process::CLOCK_MONOTONIC) - t) * 1000    # 停顿 ms
p GC.stat.slice(:heap_eden_pages, :heap_tomb_pages, :heap_free_slots)

9.times { 10.times { Array.new(10_000) { Object.new } } }          # 再分配 90 万个
p GC.stat.slice(:heap_eden_pages, :heap_tomb_pages, :heap_free_slots)
```

同一份脚本只换 `immediate_sweep:`（三次取值一致，机器 i7-10700 / Ruby 3.3.8）：

| | `immediate_sweep: false` | `immediate_sweep: true` |
| --- | --- | --- |
| `GC.start` 停顿 | 1.4 ms | 34.3 ms |
| GC 后 `heap_eden_pages` | 1851 | 979 |
| GC 后 `heap_tomb_pages` | 6 | 0 |
| GC 后 RSS | 147 208 KB | 91 064 KB |
| 再分配 90 万个耗时 | 125 ms | 100 ms |
| 分配后 `eden` / `tomb` | 1032 / 825 | 979 / 0 |

三种读法：

1. **显形的门槛是"页什么时候轮到"，不是"得分配多少个才够"**：GC 结束只扫了 6 页（每池 3 页的
   `unlink_limit`），剩下约 1850 页挂在队列上。之后每约 1000 次分配推进 1 页——一页 ~1638 个
   slot，扫一页就够喂一阵子，所以 `tomb` 与分配量近似 1 页 : 1000 个，线性。
2. **停顿与分配时长只是搬运**：省下的 33 ms 出现在后面 90 万次分配里（100 ms → 125 ms，
   约 +25%，即每个对象多 ~27 ns）。全量清扫不免费，只换付款窗口。
3. **RSS 要等 `gc_sweep_finish`**：`tomb` 涨的时候页还在进程里；继续分配把队列啃完的那一刻：

```text
        GC 后   eden=1851 tomb=  6 free=  24637 rss=147208 KB
   90 万个后    eden=1032 tomb=825 free=1806581 rss=154244 KB
  100 万个后    eden= 980 tomb=877 free=1943950 rss=155052 KB
  110 万个后    eden= 980 tomb=  0 free= 469101 rss= 99704 KB   ← 一次 munmap 877 页，-55 MB
  160 万个后    eden=1002 tomb=  0 free=   5004 rss=105028 KB   ← 新分配又把 slot 吃空
```

三条结论：

- **惰性清扫"显形"的量级是 10^6 次分配**（对 1800 页的堆）——小堆只有几十页时，GC 顺手就
  扫完了，根本量不出来；这也是 07 的 E9 非要把堆撑到 200 万对象的原因。
- **只有约一半的页（877 / 1851）进了 tomb**：扫得越早的页，越可能立刻被后续分配填上，就不再
  "全空"。所以整个过程里 `eden + tomb` 的和基本不变，`tomb` 涨 = `eden` 掉。
- **`heap_tomb_pages` 归零 = `gc_sweep_finish` 刚跑过 = 那批页刚被 `munmap`**。看它一路涨
  不降，说明 sweeping 队列还没啃完，不是内存泄漏；反过来，`GC.start(immediate_sweep: true)`
  能立刻把它压到 0，代价是停顿。

## 6. 实测：gap 就是分代带来的

218 058 个存活对象、146 页的堆上：

```text
20 次 minor GC：14 ms（平均 0.70 ms）
20 次 major GC：124 ms（平均 6.20 ms）
```

**9 倍差距**，而且这还是小堆。生产环境的比值更夸张，因为老对象越多，major 的标记成本线性上升，
minor 几乎不变。

对象晋升的过程可以直接用 `ObjectSpace.dump` 看：

```text
刚创建:      {"flags":{"wb_protected":true}}
1 次 GC 后:  {"flags":{"wb_protected":true}}
3-4 次 GC 后: {"flags":{"wb_protected":true,"old":true,"uncollectible":true,"marked":true}}
```

注意第一次 GC 后并没有 `old`——**晋升需要 3 次存活**，不是一次。

## 7. 两个常被忽略的回收动作

1. **malloc 载荷的释放**：对象被回收时，它指向的 malloc 内存（大字符串、数组缓冲）才一起
   free。"对象只有 40 字节但 RSS 涨了 1 GB"就是这个原因。
2. **finalizer 与 weakref**：带 `ObjectSpace.define_finalizer` 的对象不能立刻回收，
   先在 `gc_marks_finish` 里跑回调；`WeakMap`/`WeakRef` 在标记末尾统一清理。
   `GC.latest_gc_info[:have_finalizer]` 能告诉你本轮有没有 finalizer。

## 8. 自测

1. `GC.start(immediate_sweep: false)`（默认惰性）之后立刻读 `GC.stat[:heap_free_slots]`，为什么
   和 `GC.start(immediate_sweep: true)` 不一样？
   <details><summary>答案</summary>

   惰性清扫只是把页挂进队列，slot 还没回收到 freelist；只有扫描到那页时 `heap_free_slots`
   才增加。所以"GC 完 slot 没回来"正常，等下一轮分配触发扫页。

   </details>

2. 一个对象要在第几次 GC 之后才变成 `old`？为什么是 3 而不是 1？
   <details><summary>答案</summary>

   第 3 次存活之后（`RVALUE_OLD_AGE = 3`）。用 3 而不是 1 是为了过滤掉"活过一两轮但其实很短命"
   的对象——过早晋升会让老年代迅速膨胀，反而增加 major GC 成本。

   </details>

3. 同一次 major GC 之后，为什么 `heap_tomb_pages` 会先涨到几百页、再一次性归零？
   <details><summary>答案</summary>

   涨：分配路径上的 `gc_sweep_step` 把"扫完全空"的页挪进 tomb（`gc.c:6054`，每步最多 3 页），
   但还没释放内存。归零：队列啃完时 `gc_sweep_finish`（`gc.c:5982`）→
   `heap_pages_free_unused_pages`（`gc.c:2136`）把整批 tomb 页 `heap_page_free` / `munmap`。

   </details>

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@v3_3_8`](https://github.com/ruby/ruby/tree/v3_3_8)（CRuby 3.3.8）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `gc.c` | L1002、L1024、L1099、L1151、L1313、L1314、L2109、L2116、L2127、L2136、L2328、L2497、L5867、L5876、L5891、L5926、L5982、L5987、L6026、L6054、L6087、L6099、L6111、L6120、L6128、L6246、L7027、L8503、L9998 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/gc.c#L1002) |

<!-- source-index:end -->
