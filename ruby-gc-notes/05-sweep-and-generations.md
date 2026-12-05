# 05 · 清扫与分代：minor 为什么比 major 便宜 9 倍

> 对照 CRuby **v3.3.8**：`gc.c:6246`（`gc_sweep`）、`1315`（`is_lazy_sweeping`）、
> `1034`（`before_sweep`）、`1104`（`RVALUE_OLD_AGE`）、`2040`（`heap_page_add_freeobj`）。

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

## 4. 实测：gap 就是分代带来的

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

## 5. 两个常被忽略的回收动作

1. **malloc 载荷的释放**：对象被回收时，它指向的 malloc 内存（大字符串、数组缓冲）才一起
   free。"对象只有 40 字节但 RSS 涨了 1 GB"就是这个原因。
2. **finalizer 与 weakref**：带 `ObjectSpace.define_finalizer` 的对象不能立刻回收，
   先在 `gc_marks_finish` 里跑回调；`WeakMap`/`WeakRef` 在标记末尾统一清理。
   `GC.latest_gc_info[:have_finalizer]` 能告诉你本轮有没有 finalizer。

## 6. 自测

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
