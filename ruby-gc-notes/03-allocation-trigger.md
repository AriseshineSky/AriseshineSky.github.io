# 03 · 分配与触发：GC 到底什么时候跑

> 对照 CRuby **v3.3.8**：`gc.c:2945`（`newobj_of`）、`2796`（`newobj_alloc`）、
> `2505`（`heap_prepare`）、`2387`（`heap_add_pages`）、`2421`（`heap_extend_pages`）、
> `353–399`（默认参数）。

"GC 什么时候跑"比"GC 怎么标记"更影响线上表现。CRuby 的答案不是"内存用完时"，而是
**四条互不相同的触发线**，每条线对应一本账。

## 1. 分配路径

```text
Object.new → rb_class_new_instance
   → newobj_of()            gc.c:2945   挑 size pool、算 slot 大小
   → newobj_alloc()         gc.c:2796   从当前 ractor 的缓存/页的 freelist 取 slot
   → heap_prepare()         gc.c:2505   没 slot 了：先看见是否要 GC，再考虑扩堆
   → heap_add_pages()       gc.c:2387   真的向 OS 要页（64 KB 一页）
```

关键顺序在 `heap_prepare` 里：**先判断要不要 GC，再决定扩堆**。所以"堆已经在涨"通常意味着
GC 已经尽力了；反过来，如果 GC 之后空闲 slot 仍然不够，才扩堆。

## 2. 四条触发线

| 触发线 | 判据（简化） | 触发级别 | 典型场景 |
| --- | --- | --- | --- |
| slot 不足 | `free_slots < MAX(total_slots, init_slots) × 20%`（`gc.c:5934`） | minor 或 major | 大量短命对象 |
| malloc 账 | `malloc_increase_bytes > malloc_increase_bytes_limit` | minor/major | 长字符串、`String#*`、解析大 JSON |
| **oldmalloc 账** | `oldmalloc_increase_bytes > oldmalloc_increase_bytes_limit` | **强制 major** | 老对象不断接住新分配的 malloc 内存 |
| 未保护对象 | `uncollectible_wb_unprotected_objects > limit`（`gc.c:8531`） | **强制 major** | 老对象持有不支持写屏障的对象 |
| 显式 | `GC.start` / `GC.stress = true` | 按参数 | 测试、`GC.disable` 段之后 |

注意第三、四条：**它们都直接强制 major GC**。这就是"服务跑几小时突然一次长停顿"的常见原因
——不是泄漏，而是老年代间接持有的内存把 oldmalloc 账顶爆了。

## 3. 扩堆策略：不是"翻倍"，是"按目标空闲率算"

```c
/* gc.c:2421 heap_extend_pages() 的核心思路 */
double goal_ratio = gc_params.heap_free_slots_goal_ratio;   /* 0.40 */
/* 解 free_slots = f × total_slots × goal_ratio，求出需要多少页 */
```

配套的四个默认值（`gc.c:372–379`）：

| 参数（环境变量 `RUBY_` 前缀） | 默认 | 含义 |
| --- | --- | --- |
| `GC_HEAP_FREE_SLOTS_MIN_RATIO` | 0.20 | 空闲低于 20% 就收集 |
| `GC_HEAP_FREE_SLOTS_GOAL_RATIO` | 0.40 | 扩堆时按"留 40% 空闲"算 |
| `GC_HEAP_FREE_SLOTS_MAX_RATIO` | 0.65 | 空闲超过 65% 可以把页还回去 |
| `GC_HEAP_GROWTH_FACTOR` | 1.8 | goal_ratio 为 0 时的兜底增长因子 |

## 4. 三本账的阈值

| 账本 | 下限 | 上限 | 增长因子 | 出处 |
| --- | --- | --- | --- | --- |
| malloc | 16 MB | 32 MB | 1.4 | `gc.c:382–390` |
| oldmalloc | 16 MB | 128 MB | 1.2 | `gc.c:392–399` |

下限/上限的意思是：GC 之后如果这些内存被释放了，阈值往下收（最低到下界）；如果没释放，
阈值往上放（最高到上界）。所以**稳定的老年代可以让阈值停在 128 MB**，而抖动的工作负载会
让阈值在 16–128 MB 之间来回。

## 5. 实测

**① 短命对象只触发 minor：**

```text
10 万个 Object.new 之后：minor +12，major +0
```

**② 老年代的 malloc 内存触发 major：**

```text
big = []; 5000.times { big << ("x" * 10_000) }   # ≈50 MB，全部存活
→ minor +2，major +2
```

第二行的 major 就是 oldmalloc 账顶爆的结果——字符串本身在 malloc，持有它的数组被晋升成
老对象，于是这笔内存记在 oldmalloc 上。

**③ 初始化参数要按池子给：**

```text
$ RUBY_GC_HEAP_0_INIT_SLOTS=100000 ruby -e 'p GC.stat_heap(0)[:heap_eden_pages]'
20
$ RUBY_GC_HEAP_INIT_SLOTS=100000 ruby -e 'p GC.stat[:heap_allocated_pages]'   # 旧变量
25        # ← 没变化
```

`gc.c:12042–12046` 读的是 `RUBY_GC_HEAP_<i>_INIT_SLOTS`（按 size pool）；
`GC_HEAP_INIT_SLOTS`（`gc.c:353`）只是编译期默认值，**运行时设它没用**（`gc.c:3878` 把它
抄进每个池子当默认值）。这是网上很多"设了没效果"的根源。

## 6. 自测

1. `GC.stat[:malloc_increase_bytes]` 和 `[:oldmalloc_increase_bytes]` 有什么区别？
   <details><summary>答案</summary>

   前者统计所有对象经 `malloc` 分配的载荷增量（String/Array 等超 slot 的部分）；后者只统计
   **老对象**间接持有的那部分。分代 GC 不常扫老对象，所以需要单独一本账来保证它们新拿的
   内存也会触发回收——oldmalloc 一超限就是 major GC。

   </details>

2. 为什么 `heap_free_slots` 占 `heap_available_slots` 的比例低于 20% 就会触发 GC，而不是等到 0？
   <details><summary>答案</summary>

   因为 GC 本身需要空间工作（标记栈、临时对象），而且扩堆比 GC 贵。留 20% 的余量、GC 后把
   空闲率拉到 40%，是为了让"下一次分配"大概率不用立刻再 GC。

   </details>
