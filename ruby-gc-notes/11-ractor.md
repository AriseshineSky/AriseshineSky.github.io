# 11 · Ractor 与 GC：一个堆、多个分配缓存

> 对照 CRuby **v3.3.8**：`ractor_core.h:190`（per-ractor `newobj_cache`）、`gc.c:2683`（ractor_cache_allocate_slot）、`gc.c:2800`（分配快路径）、`gc.c:9126`（屏障里的全局锁）、`include/ruby/internal/fl_type.h:266`（RUBY_FL_SHAREABLE）。

关于 Ractor 和 GC，最常见的误解是"每个 Ractor 有自己的堆，所以并行分配能线性扩展"。前半句在 3.3 里是错的，后半句也因此不成立：**堆只有一份，Ractor 只多了一个分配缓存**。

这一篇不重讲标记和写屏障（第 04 篇），只回答四个问题：缓存长什么样、快路径为什么不用锁、GC 为什么必须停掉所有 Ractor、以及多 Ractor 之后 `GC.stat` 的哪些数字还能信。

## 1. 先纠正一个常见误解：Ractor 并没有各自独立的堆

整个进程的堆就是 `gc.c:803` 的 `rb_objspace_t`。5 个 size pool 和它们的 eden/tomb 页表都在这个结构体里：

```c
/* gc.c:803 起，节选 */
typedef struct rb_objspace {
    ...
    rb_size_pool_t size_pools[SIZE_POOL_COUNT];   /* gc.c:832 */
    ...
} rb_objspace_t;
```

而且 `rb_objspace` 本身是个宏，指向当前 VM 的 objspace：

```c
/* gc.c:1131–1132 */
#define rb_objspace (*rb_objspace_of(GET_VM()))
#define rb_objspace_of(vm) ((vm)->objspace)
```

`GET_VM()` 展开成 `rb_current_vm()`（`vm_core.h:1893`），后者直接返回全局的 `ruby_current_vm_ptr`（`vm.c:529`、`vm_core.h:1995`）。换句话说：**无论从哪个 Ractor 调用 `&rb_objspace`，拿到的都是同一个地址**。所以 `gc.c` 里到处出现的 `&rb_objspace` 不需要按 Ractor 区分。

Ractor 结构体里跟分配有关的字段只有一个：

```c
/* ractor_core.h:190 */
    rb_ractor_newobj_cache_t newobj_cache;
```

它的定义在 `internal/gc.h:203–211`，内容非常小：

```c
/* internal/gc.h:203–211，简化 */
typedef struct ractor_newobj_size_pool_cache {
    struct RVALUE *freelist;        /* 这个 ractor 私有的一段空闲 slot 链 */
    struct heap_page *using_page;   /* 这段 freelist 来自哪一页 */
} rb_ractor_newobj_size_pool_cache_t;

typedef struct ractor_newobj_cache {
    size_t incremental_mark_step_allocated_slots;      /* 增量标记预算 */
    rb_ractor_newobj_size_pool_cache_t size_pool_caches[SIZE_POOL_COUNT];
} rb_ractor_newobj_cache_t;
```

对照一下"谁在哪儿"：

| 东西 | 粒度 | 出处 |
| --- | --- | --- |
| 5 个 size pool、eden/tomb 页表、`total_allocated_objects` | 进程一份 | `gc.c:832`、`gc.c:785` |
| 每页的 bitmap、freelist、年龄位 | 进程一份（页级） | 第 02 篇 |
| 5 组 `{freelist, using_page}` | **每个 Ractor 一份** | `internal/gc.h:203` |
| 增量标记预算计数 | **每个 Ractor 一份** | `internal/gc.h:209` |
| 对象归属 id（调试用） | 每对象，仅 `RACTOR_CHECK_MODE` | `gc.c:702`、`gc.c:711` |

所以 Ractor 借用的是"分配缓存"这个概念，不是"堆"。第 7 节的实测可以直接验证这一点：1 个 Ractor 分配 1M 和 4 个 Ractor 各分配 1M，`GC.stat(:heap_allocated_pages)` 都是 **29 页**。如果每个 Ractor 有独立堆，页数不可能一样。

## 2. 分配快路径：拿自己 cache 的 freelist

`Object.new` 最终走到 `newobj_of0`（`gc.c:2905`）。只要不在 GC 中、没开 `GC.stress`、没有 newobj hook，并且对象支持写屏障，就走下面这条：

```c
/* gc.c:2926–2932 */
    if (!UNLIKELY(during_gc ||
                  ruby_gc_stressful ||
                  gc_event_newobj_hook_needed_p(objspace)) &&
            wb_protected) {
        obj = newobj_alloc(objspace, cr, size_pool_idx, false);   /* 注意 false */
        newobj_init(klass, flags, wb_protected, objspace, obj);
    }
```

最后一个参数 `vm_locked = false` 是关键：快路径进来时没有持 VM 锁。`newobj_alloc`（`gc.c:2796`）拿的是**传进来的那个 ractor** 的缓存：

```c
/* gc.c:2800–2802 */
    rb_ractor_newobj_cache_t *cache = &cr->newobj_cache;

    VALUE obj = ractor_cache_allocate_slot(objspace, cache, size_pool_idx);
```

再往下就是一次链表弹出（`gc.c:2683`）：

```c
/* gc.c:2683 起，简化 */
static inline VALUE
ractor_cache_allocate_slot(rb_objspace_t *objspace, rb_ractor_newobj_cache_t *cache,
                           size_t size_pool_idx)
{
    rb_ractor_newobj_size_pool_cache_t *size_pool_cache = &cache->size_pool_caches[size_pool_idx];
    RVALUE *p = size_pool_cache->freelist;

    if (is_incremental_marking(objspace)) {
        if (cache->incremental_mark_step_allocated_slots >= INCREMENTAL_MARK_STEP_ALLOCATIONS) {
            return Qfalse;                     /* 预算用完，交给慢路径 */
        }
        if (p) {
            cache->incremental_mark_step_allocated_slots++;
        }
    }

    if (p) {
        VALUE obj = (VALUE)p;
        size_pool_cache->freelist = p->as.free.next;   /* gc.c:2703，O(1) 弹出 */
        ...
        return obj;
    }
    ...
}
```

缓存空了怎么办？`newobj_alloc` 返回 `Qfalse` 的那一支会先拿锁，然后向堆要一整页，并且**把这一页的 freelist 整体搬进自己的 cache**：

```c
/* gc.c:2752–2754，ractor_cache_set_page */
    size_pool_cache->freelist = page->freelist;
    page->free_slots = 0;
    page->freelist = NULL;
```

于是这一页上所有还没分配的 slot 都归这个 Ractor 私有，别的 Ractor 看不到（`page->free_slots` 被清零）。页的交接在 VM 锁下完成，`heap_next_free_page` 里还有 `ASSERT_vm_locking()`（`gc.c:2720`）。

**为什么这条路径不需要锁**：freelist 是一个单链表，节点就写在空闲 slot 自己的内存里（第 02 篇），而每个 Ractor 的 `size_pool_cache->freelist` 只有一个 Ractor 的线程会碰；页的归属转移已经在上锁的那一步完成。新对象是 young/white，`newobj_init` 也不需要写屏障。

但"完全无共享写"这句话不成立，有一个例外必须点出来：

```c
/* gc.c:2842，newobj_alloc 尾部 */
    size_pool->total_allocated_objects++;
```

`size_pool` 是 objspace 里的全局数组，这个 `++` 在无锁快路径上执行，而 `size_t` 的自增不是原子操作。4 个 Ractor 并行分配时会丢更新，第 7 节有实测：4M 次分配只记到约 3.04M。这是 3.3.8 里 `GC.stat` 堆账失真的直接原因。

## 3. 慢路径与锁：页用完、GC、以及吞吐上限

缓存空了之后，路径分两种：

```text
ractor_cache_allocate_slot → Qfalse
   → newobj_alloc: 若调用方没持锁，先 RB_VM_LOCK_ENTER_CR_LEV   gc.c:2809
       → 若正在增量标记：gc_continue() 做一步标记，预算清零      gc.c:2819
       → heap_next_free_page()                                   gc.c:2827
            → heap_prepare() 决定「先 GC 还是先扩堆」             gc.c:2505
       → ractor_cache_set_page() 拿走整页 freelist               gc.c:2828
```

`heap_prepare` 在锁内，可能直接触发一次 GC；`gc_continue` 走 `gc_enter`（`gc.c:2486`），而 `gc_enter` 会停掉所有 Ractor（下一节）。

另一条慢路径是 `newobj_slowpath`（`gc.c:2856`），用于 `wb_unprotected` 对象、`during_gc`、newobj hook、`GC.stress` 这几种情况。它一进门就拿锁，全程串行：

```c
/* gc.c:2861 */
    RB_VM_LOCK_ENTER_CR_LEV(cr, &lev);
```

三条路径的代价可以列成一张表：

| 路径 | 触发条件 | 锁 | 代价 |
| --- | --- | --- | --- |
| 快路径 `newobj_alloc(vm_locked=false)` | 本 Ractor 的 freelist 非空 | 无（除全局计数器 `++`） | 一次指针弹出 |
| 换页 `newobj_alloc(vm_locked=true)` | freelist 空、页也空 | VM 锁，可能 GC 或扩堆 | 一次加锁 + `heap_prepare`，且会串行化所有 Ractor |
| 慢路径 `newobj_slowpath` | wb_unprotected / during_gc / hook / GC.stress | VM 锁全程 | 与单线程分配同价，但无并行 |

补一个容易忽略的细节：这些"全局锁"只在多 Ractor 模式下才真的存在。`rb_vm_lock_enter` 进来先看这一条：

```c
/* vm_sync.h:74 */
    if (rb_multi_ractor_p()) {
```

单 Ractor 进程里所有 `RB_VM_LOCK_ENTER*` 都是空操作。所以第 7 节的单线程基线是"没有锁"的价格，而 4 Ractor 的数字才是"带锁"的价格。

那么并行分配的实际上限是什么？不是内存带宽，而是这几段全局串行区：

1. 每 1638 个 40 B slot 就要换一页（`HEAP_PAGE_ALIGN_LOG 16`，第 02 篇），换页要拿 VM 锁；
2. 换页时如果没有 free page，就触发 GC；就算只是推进惰性清扫，也要过 `gc_continue` → `gc_enter` 的 barrier（`gc.c:2486`），所有 Ractor 跟着停；
3. 增量标记期间，每个 Ractor 每分配 500 个对象就必须停下来做一步标记（`gc.c:2691`，`INCREMENTAL_MARK_STEP_ALLOCATIONS` 定义在 `gc.c:979`）。

第 7 节的实测是：同样分配 1M 个对象，单 Ractor 每对象 87 ns，4 个 Ractor 每对象 109 ns。**Ractor 越多，单位分配成本越高**。

## 4. GC 是全局停顿：一次 minor 停所有 Ractor

GC 入口是 `gc_enter`（`gc.c:9780`）：

```c
/* gc.c:9780–9806，简化 */
static inline void
gc_enter(rb_objspace_t *objspace, enum gc_enter_event event, unsigned int *lock_lev)
{
    RB_VM_LOCK_ENTER_LEV(lock_lev);

    switch (event) {
      case gc_enter_event_rest:
        if (!is_marking(objspace)) break;
        /* fall through */
      case gc_enter_event_start:
      case gc_enter_event_continue:
        // stop other ractors
        rb_vm_barrier();
        break;
      ...
    }
    ...
    during_gc = TRUE;      /* gc.c:9801 */
}
```

`rb_vm_barrier()`（`vm_sync.c:198`）会让所有正在跑的 Ractor 跑到安全点并停住；增量标记的每一步（`gc_enter_event_rest`）也要 barrier。而且分配路径上的 `gc_continue` 用的是 `gc_enter_event_continue`（`gc.c:2486`），同样落进上面这个 barrier 分支——连"顺手做一步惰性清扫"都要把所有 Ractor 停一下。原因很实在：**所有 Ractor 的机器栈都是 GC 根**。

- `rb_vm_mark`（`vm.c:2890`）遍历 `vm->ractor.set`，标记每个 Ractor 的 `self`（`vm.c:2904`）；
- Ractor 对象的 `dmark` 是 `ractor_mark`（`ractor.c:205`），它会标记该 Ractor 的所有 thread 对象（`ractor.c:225`）；
- thread 对象的 `dmark` 会扫它的机器栈：`vm.c:3354` 对非当前 ec 调用 `rb_gc_mark_machine_stack`。

所以如果不 barrier，GC 就可能读到另一个 Ractor 正在改写的栈槽——既可能漏标，也可能标到半个 VALUE。

写屏障同样绕不开这把锁。`rb_gc_writebarrier`（`gc.c:9105`）的非增量分支走分代屏障，也要拿锁才能碰全局 remembered set（`gc.c:9058`）；增量分支在 `gc.c:9126`：

```c
/* gc.c:9124–9135，简化 */
        bool retry = false;
        /* slow path */
        RB_VM_LOCK_ENTER_NO_BARRIER();
        {
            if (is_incremental_marking(objspace)) {
                gc_writebarrier_incremental(a, b, objspace);
            }
            else {
                retry = true;
            }
        }
        RB_VM_LOCK_LEAVE_NO_BARRIER();
```

`NO_BARRIER` 不是"不写屏障"，而是**抢锁时不加入正在进行的 Ractor barrier**（`vm_sync.c:62` 起，`no_barrier` 为真就跳过 `rb_ractor_sched_barrier_join`）。这一点很关键：写屏障可能就发生在另一次 GC 的 barrier 期间，如果这里再去等 barrier，就会自己等自己。锁本身仍然要拿，因为 remembered set 和增量标记栈是全局的。

所以 GC 的并发模型可以一句话概括：**标记由拿到 VM 锁的那个 Ractor 推进（同一时刻只有一个，增量标记期间也可能是任意来分配的 Ractor）；清扫是惰性的，由之后来分配、拿到锁的 Ractor 一步步推进；barrier 一开，其他 Ractor 全部停住。**分配可以并行，收集不能。

## 5. 跨 Ractor 引用：只有 shareable 能过去

理解单一堆为什么不塌，关键在对象怎么跨 Ractor。`ractor_basket_prepare_contents`（`ractor.c:941`）只有三种处理：

```c
/* ractor.c:946–957，简化 */
    if (rb_ractor_shareable_p(obj)) {
        type = basket_type_ref;        /* 直接传引用 */
        v = obj;
    }
    else if (!RTEST(move)) {
        v = ractor_copy(obj);          /* 深拷贝，两个 ractor 各一份 */
        type = basket_type_copy;
    }
    else {
        type = basket_type_move;       /* 移动：拷贝后原对象被清空 */
        v = ractor_move(obj);
    }
```

也就是说，堆里**不存在指向"另一个 Ractor 的可变对象"的指针**。跨 Ractor 的引用只可能指向 shareable 对象，而 shareable 对象是冻结的。这一条让单一堆的标记不需要处理 Ractor 之间的可变别名。

shareable 的表示就是一个 flag：

```c
/* include/ruby/internal/fl_type.h:266 */
    RUBY_FL_SHAREABLE    = (1<<8),
```

判定入口是内联函数 `rb_ractor_shareable_p`（`include/ruby/ractor.h:249`）：立即值直接为真；带 flag 的直接为真；否则走 `rb_ractor_shareable_p_continue`（`ractor.c:3105`）做一次深度遍历。flag 的测试就是 `FL_TEST_RAW`（`include/ruby/ractor.h:235`）。

"冻结就自动 shareable"这句话只对了一半。规则在 `shareable_p_enter`（`ractor.c:3084`）里：

1. 已经带 `RUBY_FL_SHAREABLE`：跳过；
2. `Class` / `Module` / `T_ICLASS`：直接 `mark_shareable`（`ractor.c:3093`），类永远可共享；
3. 对象**已冻结**，且 `frozen_shareable_p` 通过（`ractor.c:3096`）：继续遍历它的子对象；
4. 否则判定失败。

遍历成功时，`mark_shareable` 会给沿途每个对象补上 flag：

```c
/* ractor.c:3042–3046 */
static enum obj_traverse_iterator_result
mark_shareable(VALUE obj)
{
    FL_SET_RAW(obj, RUBY_FL_SHAREABLE);
    return traverse_cont;
}
```

所以 `Object#freeze` 本身**不会**设置 `RUBY_FL_SHAREABLE`；第一次 `Ractor.shareable?` 是一次 O(图大小) 的深遍历检查（只检查，不冻结），成功之后 flag 才被打上，后续判定变成 O(1)。`Ractor.make_shareable`（`ractor.c:3049`）则是主动做这件事：深冻结整张图，冻结不了就抛 `IsolationError`（`ractor.c:3017` 起）。

`frozen_shareable_p`（`ractor.c:2986`）里还有一条给 C 扩展的规则：`T_DATA` 默认不可共享，除非类型声明了 `RUBY_TYPED_FROZEN_SHAREABLE`（`ractor.c:2993`）。这个宏的值其实就是 flag 本身：

```c
/* include/ruby/internal/core/rtypeddata.h:156 */
    RUBY_TYPED_FROZEN_SHAREABLE = RUBY_FL_SHAREABLE,
```

本机实测（`Ractor.shareable?` 与传参后的 `object_id`）：

```text
shareable? mutable=false frozen_str=true frozen_ary_specials=true frozen_ary_with_str=false
main  object_id: [60, 80, 100, 120]
ractor 内看到:  [[140, false], [80, true], [100, true], [160, true]]
                 ↑ 可变字符串被拷贝     ↑ 冻结的字符串/数组是同一对象
```

注意最后一项：`["x"].freeze` 本身冻结了，但子字符串没冻结，所以整张图不可共享；传给 `Ractor.new` 时被深拷贝，副本仍是冻结的（`frozen?` 为 true），`object_id` 变了。

GC 视角下，shareable 对象没有任何特殊待遇：它们在同一个堆、同一套页和 bitmap 里，回收规则不变，也没有"永久代"。区别只是（a）被冻结、打了 flag，（b）可能同时被多个 Ractor 的栈引用。标记时从多个根到达同一个对象，靠 mark bit 去重即可。

另一个可以观察到的后果是隔离：多 Ractor 模式下，`ObjectSpace.each_object` 只返回 shareable 对象（`gc.c:4150`）；`_id2ref` 也拒绝非 shareable 的对象 id（`gc.c:4859`）。第 7 节里 main 看不到另一个 Ractor 持有的 50 万个 `Object` 就是这个过滤。

## 6. 分配缓存与 GC 的账

### 6.1 GC 后清缓存：把整页还回去

GC 清扫开始时，会对每个 Ractor 调一次 `rb_gc_ractor_newobj_cache_clear`（`gc.c:9264`）：

```c
/* gc.c:9264–9280，简化 */
void
rb_gc_ractor_newobj_cache_clear(rb_ractor_newobj_cache_t *newobj_cache)
{
    newobj_cache->incremental_mark_step_allocated_slots = 0;

    for (size_t size_pool_idx = 0; size_pool_idx < SIZE_POOL_COUNT; size_pool_idx++) {
        rb_ractor_newobj_size_pool_cache_t *cache = &newobj_cache->size_pool_caches[size_pool_idx];

        struct heap_page *page = cache->using_page;
        RVALUE *freelist = cache->freelist;
        heap_page_freelist_append(page, freelist);   /* 剩下的 slot 还给页 */

        cache->using_page = NULL;
        cache->freelist = NULL;
    }
}
```

调用点在 `gc_sweep_start`（`gc.c:5891`）的末尾：

```c
/* gc.c:5919–5922 */
    rb_ractor_t *r = NULL;
    ccan_list_for_each(&GET_VM()->ractor.set, r, vmlr_node) {
        rb_gc_ractor_newobj_cache_clear(&r->newobj_cache);
    }
```

清的是两样东西：**每个 Ractor 的增量标记预算**（`gc.c:9266` 置 0）和**每个 size pool 缓存里还没分配的 slot**（`gc.c:9275` 链回页）。已经分配出去的对象不受影响。

为什么必须在 sweep 之前清：页要重新进入分配池，而一页的 freelist 可能一半在这个 Ractor 的 cache 里、一半在页上。不还回去，页的 `free_slots` 就只算了页上那段，cache 里那段的去向在页上不可见，页也就无法被完整地回收或再分配。

`incremental_mark_step_allocated_slots` 是 per-ractor 的预算：增量标记期间，一个 Ractor 每分配 500 个对象就得回来做一步标记（`gc.c:2691` 检查，`gc.c:979` 定义）。因为预算是各自独立的，Ractor 越多，两次全局 marking step 之间允许的总分配量越大（近似 500 × Ractor 数）。而在 `gc_marks_finish` 里，堆的空闲 slot 目标同样按 Ractor 数放大：

```c
/* gc.c:8488、8495、8510–8511，节选 */
        const int r_cnt = GET_VM()->ractor.cnt;
        const int r_mul = r_cnt > 8 ? 8 : r_cnt;      /* 最多按 8 倍算 */
        ...
            total_init_slots += gc_params.size_pool_init_slots[i] * r_mul;
        ...
        if (min_free_slots < gc_params.heap_free_slots * r_mul) {
            min_free_slots = gc_params.heap_free_slots * r_mul;
        }
```

### 6.2 为什么 Ractor 多的时候 GC.stat 的 heap 数字看着"稠"

四个原因叠在一起：

**① 页是共享的，数字也是进程级的。** `heap_allocated_pages` 不区分 Ractor，第 7 节实测 1 个 Ractor 分配 1M 和 4 个各分配 1M 都是 29 页。所以"Ractor 占了多少内存"在 `GC.stat` 里根本分不出来。

**② 一页只归一个 Ractor 用。** `ractor_cache_set_page` 把 `page->free_slots` 设成 0（`gc.c:2753`），页上剩余的 slot 只有持有者知道。而进程级的空闲账是 `objspace_free_slots`（`gc.c:5327`），由 `total_allocated_objects - total_freed_objects` 反推（`gc.c:5323`）——它并不知道这些 slot 已经被某个 Ractor 锁在 cache 里。"账面上有空闲、实际抢不到页"就是这样来的；再叠加 ③ 的放大，同样的 4M 次分配，单 Ractor 触发 523 次 minor，4 个 Ractor 是 566~570 次。

**③ 空闲 slot 的账也按 Ractor 数放大。** `total_init_slots` 和 `min_free_slots` 都乘了 `r_mul`（`gc.c:8495`、`gc.c:8511`），上限 8 倍。前者抬高 `max_free_slots`，于是 GC 之后愿意释放的页更少（`heap_pages_freeable_pages` 变小）；后者抬高"空闲不够"的门槛，更容易判定需要 full marking。两个方向都让 `heap_allocated_pages` 看起来更"稠"。

**④ 分配计数器会丢更新。** `gc.c:2842` 的 `size_pool->total_allocated_objects++` 在无锁路径上，多个 Ractor 同时自增会丢；而 `total_freed_objects` 是 GC 在单线程里累加的（`gc.c:5788`）。于是 `objspace_live_slots`（`gc.c:5321`）可能算出 `allocated - freed < 0`，在 `size_t` 上直接下溢。第 7 节的实测是 `18446744073708590182`，等于 2^64 − 961434；而 ⑥ 表里 4 Ractor 丢失的计数是 95.97 万，两者同量级。所以多 Ractor 下能信的只有两类数字：**页数/eden/tomb** 和 **GC 次数/时间**；`heap_live_slots`、`total_allocated_objects` 这类对象计数都只能当参考。

## 7. 实测

环境：

```text
$ ruby -v
ruby 3.3.8 (2025-04-09 revision b200bad6cd) [x86_64-linux]
$ nproc
16
```

所有实验都是同一台机器、同一进程模型：每个配置先 `GC.start`，再计时，重复 3 次取中位数。分配体是纯 `Object.new` 循环（40 B，pool 0），不保留引用，因此测的是分配 + GC 的稳态成本。脚本放在 `/tmp`，不进仓库。

**① 单线程 vs 4 个 Ractor 各 100 万：**

```ruby
def alloc(n) = (i = 0; while i < n; Object.new; i += 1; end)
# 1 Ractor: alloc(1_000_000)
# 4 Ractor: 4.times.map { Ractor.new(1_000_000) { |n| alloc(n) } }.each(&:take)
```

| 配置 | 总分配 | 墙钟（中位） | minor | major | heap_allocated_pages | 每对象 |
| --- | --- | --- | --- | --- | --- | --- |
| 1 Ractor × 1M | 1M | 0.087 s | +130 | 0 | 29 | 87 ns |
| 4 Ractor × 1M | 4M | 0.435 s | +570 | 0 | 29 | 109 ns |

3 次波动：单 Ractor 0.086–0.095 s，4 Ractor 0.415–0.463 s。4 倍的对象量花了 5 倍时间，**每对象成本从 87 ns 涨到 109 ns**。

**② 固定总量 4M，改变 Ractor 数：**

| Ractor 数 | 墙钟（中位） | minor | 每对象 |
| --- | --- | --- | --- |
| 1 | 0.340 s | +523 | 85 ns |
| 2 | 0.445 s | +532 | 111 ns |
| 4 | 0.528 s | +566 | 132 ns |

总量相同，Ractor 越多越慢。这是单一堆 + 全局锁最直接的证据：并行没有换来吞吐，只换来了锁竞争和更频繁的换页/GC。

**③ 老→新写（写屏障）叠加分配：**每个 Ractor 先 `GC.start` 把 holder 晋升成老对象，然后循环 `holder[0] = Object.new`：

| 配置 | 墙钟（中位） | 每对象 |
| --- | --- | --- |
| 1 Ractor × 1M | 0.102 s | 102 ns |
| 4 Ractor × 1M | 0.546 s | 136 ns |

比纯分配的 87→109 ns 恶化得更明显（102→136 ns），方向与 `rb_gc_writebarrier` 里那把全局锁一致。这不是严格证明（缓存、内存带宽也在变），但和源码对得上。

**④ `GC.stat` 是不是进程级共享的：**让 Ractor 收到信号后执行 `GC.start`，把 `GC.stat(:count)` 回传：

```ruby
port = Ractor.new { Ractor.receive; GC.start; GC.stat(:count) }
before = GC.stat(:count)
port.send(:go)
inner = port.take
after = GC.stat(:count)
```

```text
before=12 inner=13 after=13
```

Ractor 里那次 GC 把进程计数从 12 推到 13，main 立刻读到 13。**GC 计数是进程级的，不是每 Ractor 一份。**

**⑤ 一个堆：另一个 Ractor 持有 50 万个对象时，main 的 `GC.stat` 看得见：**

```ruby
port = Ractor.new do
  keep = Array.new(500_000) { Object.new }
  Ractor.yield(:allocated)
  Ractor.receive
  keep.size
end
```

| 时点 | heap_allocated_pages | heap_live_slots | `ObjectSpace.each_object(Object)` |
| --- | --- | --- | --- |
| 基线 | 25 | 18,049 | 11,743 |
| 另一 Ractor 持有 50 万 | 330 | 518,098 | 9,092 |
| Ractor 结束、未 GC | 348 | 526,494 | 9,092 |
| `GC.start` 之后 | 204 | 18,100 | 9,092 |

三件事同时成立（这个脚本没有预热，所以基线是 25 页，比上表的 29 页低）：

- 页数从 25 涨到 330，说明这 50 万个对象进的是**同一个堆**（≈305 页 × 1638 slot）；
- `heap_live_slots` 从 18,049 涨到 518,098，main 的统计把别的 Ractor 的对象算进去了；
- `ObjectSpace.each_object(Object)` 反而从 11,743 降到 9,092——多 Ractor 模式下它只返回 shareable 对象（`gc.c:4150`），那 50 万个不可共享的 `Object` 一个都看不见。

GC 之后页数只回到 204 而不是 25，是第 05 篇说的"空闲页不还给 OS"。

**⑥ 分配计数器丢更新：**固定 4M 次分配，比较 `GC.stat(:total_allocated_objects)` 的增量和预期：

| Ractor 数 | 4M 分配的计数增量 | 丢失 | heap_live_slots |
| --- | --- | --- | --- |
| 1 | 4,000,025 | −25（Ractor 自身对象的分配） | 24,177 |
| 2 | 3,713,784 | 286,216 | 18446744073709121524 |
| 4 | 3,040,266 | 959,734 | 18446744073706021338 |
| 8 | 2,865,137 | 1,134,863 | 18446744073702583094 |

1 个 Ractor 几乎精确；4 个丢约 23%，8 个丢约 28%。这就是 6.2 节 ④ 的实证：`gc.c:2842` 的 `++` 不是原子的，`total_freed_objects` 却是准的，于是 `heap_live_slots` 变成 18 位数。**多 Ractor 下不要用 `heap_live_slots` 做容量判断。**

## 自测

1. Ractor 没有独立堆，为什么仍然可以并行分配？
   <details><summary>答案</summary>

   因为并行的是"从自己的 freelist 弹一个 slot"，不是"管理堆"。每个 Ractor 的 `newobj_cache` 里存着 5 个 size pool 的私有 freelist（`internal/gc.h:203`），弹 slot 只碰自己的链表和对象内存，不需要锁。只有 freelist 用完、需要换页时才拿 VM 锁（`gc.c:2809`），而换页可能触发全局 GC。

   </details>

2. `ractor_cache_set_page` 为什么要把 `page->free_slots` 清零（`gc.c:2753`）？
   <details><summary>答案</summary>

   因为这一页的 freelist 被整体搬进了 Ractor 的 cache（`gc.c:2752`），页上还剩多少 slot 只有这个 Ractor 知道。清零是"所有权转移"的标记：别的 Ractor 和堆的分配路径都不该再从这页拿 slot。GC 的 sweep 阶段会通过 `rb_gc_ractor_newobj_cache_clear`（`gc.c:9264`）把剩余的 freelist 还回页，恢复页的完整记账。

   </details>

3. 增量标记期间，一个 Ractor 最多连续分配多少对象就要做一次 marking step？4 个 Ractor 时这个"步长"变成多少？
   <details><summary>答案</summary>

   500 个（`INCREMENTAL_MARK_STEP_ALLOCATIONS`，`gc.c:979`；检查在 `gc.c:2691`）。预算是 per-ractor 的，所以 4 个 Ractor 各自可以分配 500 个，全局在两次 marking step 之间最多前进约 2000 个对象。注意这和 `gc_marks_finish` 里乘 `r_mul` 的 `min_free_slots` / `total_init_slots`（`gc.c:8495`、`gc.c:8511`）是两笔独立的账：那个乘数管的是堆的空闲 slot 目标，不是标记预算。

   </details>

4. 4 个 Ractor 各分配 1M 之后，`GC.stat(:heap_live_slots)` 为什么是 `18446744073708590182`？
   <details><summary>答案</summary>

   这是 `size_t` 下溢。`heap_live_slots` = `total_allocated_objects - total_freed_objects - heap_pages_final_slots`（`gc.c:5323`）。`total_allocated_objects` 在无锁快路径上自增（`gc.c:2842`），多 Ractor 并发时丢更新；`total_freed_objects` 由 GC 单线程累加（`gc.c:5788`），是准的。两者相减为负，按无符号回绕就得到 2^64 附近的大数。本次实测的偏差是 961434，与 ⑥ 表里 4 Ractor 丢失的 95.97 万一致。

   </details>

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@v3_3_8`](https://github.com/ruby/ruby/tree/v3_3_8)（CRuby 3.3.8）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `ractor_core.h` | L190 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/ractor_core.h#L190) |
| `gc.c` | L702、L711、L785、L803、L832、L979、L2486、L2683、L2691、L2720、L2752、L2753、L2796、L2800、L2809、L2842、L2856、L2905、L4150、L4859、L5321、L5323、L5327、L5788、L5891、L8495、L8511、L9058、L9105、L9126、L9264、L9266、L9275、L9780 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/gc.c#L702) |
| `include/ruby/internal/fl_type.h` | L266 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/include/ruby/internal/fl_type.h#L266) |
| `vm_core.h` | L1893、L1995 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/vm_core.h#L1893) |
| `vm.c` | L529、L2890、L2904、L3354 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/vm.c#L529) |
| `internal/gc.h` | L203、L209 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/internal/gc.h#L203) |
| `vm_sync.c` | L62、L198 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/vm_sync.c#L62) |
| `ractor.c` | L205、L225、L941、L2986、L2993、L3017、L3049、L3084、L3093、L3096、L3105 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/ractor.c#L205) |
| `include/ruby/ractor.h` | L235、L249 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/include/ruby/ractor.h#L235) |

<!-- source-index:end -->
