# 06 · 压缩、可观测性与调优

> 对照 CRuby **v3.3.8**：`gc.c:11119`（`gc_compact`）、`gc.c:1044` 起（`pinned_bits`）、
> `353–399`（默认参数）、`12042–12046`（按池子的 INIT_SLOTS 环境变量）、
> `gc.c:10545`（`rb_gc_location`）、`gc.c:2421`（`heap_extend_pages`）。

前三篇讲机制，这一篇讲"怎么用"：碎片怎么收拾、指标怎么读、参数怎么调、哪里最容易调错。

## 1. 压缩：把碎片挪走

CRuby 默认**不移动对象**（这点和 JVM 的 copying/compacting 收集器相反）。所以碎片会一直累积：
`heap_free_slots` 不少，但没有一页是空的，RSS 就下不来。`GC.compact` 就是补丁：

```ruby
GC.compact                      # 立刻压缩一次
GC.auto_compact = true          # 让 major GC 顺手压缩
GC.verify_compaction_references(expand_heap: true, toward: :empty)  # 测试用
```

机制上有三个新东西（都在 `struct heap_page` 与 gc.c 里）：

| 机制 | 作用 |
| --- | --- |
| `pinned_bits` | 标记不能移动的 slot（被 `rb_gc_mark` 标过、在 finalizer 表里、或类型本身不可移动） |
| `T_MOVED` | 移动后原位置留的转发指针（`destination` 指向新地址），读到它必须过 `rb_gc_location` |
| read barrier | 页被 `mprotect(PROT_NONE)` 保护，踩到老地址就触发，把对象搬回原位；代价记在 `read_barrier_faults` |

**代价可以量。** 本机一个小堆上压一次：

```text
$ ruby -e 'p GC.stat.slice(:compact_count, :total_moved_objects, :read_barrier_faults)'
{:compact_count=>1, :total_moved_objects=>2257, :read_barrier_faults=>0}

$ ruby -e 't=GC.stat(:time); 100.times { GC.start }; p GC.stat(:time)-t'
63          # 100 次手动 major ≈ 63 ms
```

压缩的成本和"搬了多少对象"成正比（`total_moved_objects`），所以它适合
**启动完成后不再频繁分配的长驻进程**（如 Puma worker preload 之后），不适合高分配率的循环。

## 2. compaction 的 read barrier

### 2.1 移动留下的是 `T_MOVED`，不是原对象

`GC.compact` 把对象从 src 槽搬到 dest 槽后，**src 槽不回收**，而是改写成转发指针：

```c
struct RMoved {                 /* gc.c:644 */
    VALUE flags;
    VALUE dummy;
    VALUE destination;          /* 新地址 */
    shape_id_t original_shape_id;
};
```

搬运时 `src->as.moved.flags = T_MOVED`（`gc.c:10157`），类型值定义在
`include/ruby/internal/value_type.h:142`。所以老地址上的 `RVALUE` 已经不是原对象了：
`BUILTIN_TYPE(v) == T_MOVED`（判断函数 `gc_object_moved_p`，`gc.c:1743`）。

### 2.2 读引用为什么必须过 read barrier

引用分两类，谁负责修完全不同：

| 引用存放位置 | 谁负责改成新地址 | 不改会怎样 |
| --- | --- | --- |
| 栈、`ivar`、数组元素、常量表等 VM 内引用 | GC 自己扫根和 VM 表时改写（例如 `*ref = rb_gc_location(*ref)`，`gc.c:10829`） | —— |
| TypedData 里的 `VALUE`、`st_table`、自己 malloc 的结构体 | **你**，在 `dcompact` 回调里调 `rb_gc_location` | 读到 `T_MOVED`，`RVALUE` 头被当成对象的 flags/data |

`rb_gc_location`（`gc.c:10545`，声明在 `include/ruby/internal/gc.h:210`）逻辑只有一句：
`T_MOVED` 就返回 `RMOVED(v)->destination`，否则原样返回。TypedData 的 `dcompact`
就是干这个的（`include/ruby/internal/core/rtypeddata.h:247`），漏写它 = C 结构体里留着老地址。

而「你的结构体能不能被搬」取决于 `dmark` 里用哪个 API：`rb_gc_mark` 就是
`gc_mark_and_pin`（`gc.c:7122`），被它标过的对象直接钉住；要用 `rb_gc_mark_movable`
（`gc.c:7114`）才允许移动，然后必须在 `dcompact` 里把 VALUE 过一遍 `rb_gc_location`。

漏了会怎样？CRuby 有兜底：压缩游标离开一页后就把整页 `mprotect` 成 `PROT_NONE`
（`gc.c:8773`；常量定义在 `gc.c:5353`，`enum {HEAP_PAGE_LOCK = PROT_NONE, ...}` 在
`gc.c:5352`），惰性清扫碰到「半压缩」页时也会先上锁（`gc.c:8643`）。只要页里还有
`T_MOVED` 槽，**任何读或写**都触发 SIGSEGV/SIGBUS。handler
（`read_barrier_handler`，`gc.c:5450`）解锁该页，对页里每个 `T_MOVED` 槽做**反向移动**：
`gc_move(objspace, object, forwarding_object, ...)`（`gc.c:6161`）把对象从 dest 搬回 src，
老指针继续有效；每次这样的抢救都让 `read_barrier_faults` 加一（`gc.c:5472`）。

所以 read barrier 的语义不是「帮你追指针」，而是「**发现还有人用老地址，就把对象搬回去**」：
语义正确，但那次移动白做、该页继续碎片化。faults 长期非 0，说明某个 C 扩展没有更新引用。

### 2.3 实测：谁被移动、谁被 pin 住

```text
$ ruby compact_final.rb      # 40 万个 T_OBJECT（留一半）+ 20 万个临时 String，压一次
considered=54171 moved=54160 未动=11
  T_OBJECT  considered= 52957 moved= 52955 未动=   2
  T_STRING  considered=  1052 moved=  1050 未动=   2
  T_CLASS   considered=    60 moved=    60 未动=   0
  T_HASH    considered=    60 moved=    53 未动=   7
  T_ICLASS  considered=    15 moved=    15 未动=   0
  T_DATA    considered=    11 moved=    11 未动=   0
  T_ARRAY   considered=     9 moved=     9 未动=   0
  T_MODULE  considered=     7 moved=     7 未动=   0
moved_up={} moved_down={:T_STRING=>1, :T_HASH=>8}
total_moved_objects 0 -> 54160, read_barrier_faults=0
eden/tomb/alloc pages: 178/0/178 -> 178/0/178, RSS 27644 -> 27652 KB

$ GC.verify_compaction_references(expand_heap: true, toward: :empty)
verify_compaction_references: moved +217341, eden pages 178 -> 942, available 275386 -> 702690, faults=0
{:compact_count=>2, :total_moved_objects=>271501, :read_barrier_faults=>0}
```

读法：

- **`considered` 是压缩游标扫过的对象数，`moved` 是真的换了地址的对象数**（计数点分别在
  `gc.c:8680` 和 `gc_compact_move` 里），差值 = 没动过。返回值由 `GC.latest_compact_info`
  （`gc.c:11013`）产出，`GC.compact` 压完顺手返回同一份（`gc.c:11119`）。
- 没动的三档原因：已经就位（游标相遇）、`pinned_bits` 被钉住（`gc.c:1044`）、类型本身不可移动
  （`gc_is_moveable_obj`，`gc.c:10003`）。**带 finalizer 的对象不可移动**——finalizer 表是
  以地址为键的 numtable（`gc.c:10036`）。
- 本次 `T_HASH` 有 7 个没动：`rb_mark_hash` 走 `mark_st` → `pin_key_pin_value`（`gc.c:6719`、
  `gc.c:6690`），用 `st_table` 存的哈希就是被钉住的。另一次小堆实测里 `T_SYMBOL`
  `considered=21 / moved=0`：已分配 id 的动态符号在 `gc_is_moveable_obj` 里直接
  `return FALSE`（`gc.c:10014`）。
- `verify_compaction_references(expand_heap: true)` 是**测试专用作弊模式**：先给每个 size pool
  补足空页保证「每个对象都能搬」，所以能搬的都搬了（+217341 个），页数也从 178 涨到 942。
  它在测试里的作用是断言「没有任何对象卡在 `T_MOVED`」（`gc.c:11165`）。
- 三组场景（空堆、40 万对象、`auto_compact` 连压 8 次）`read_barrier_faults` 全是 0：
  CRuby 自己的引用都更新过，faults 只有漏更新的外部指针才会顶起来。

压缩的收益不体现在 `heap_eden_pages` 立刻下降（上例 178 → 178：填的是洞，不是回收页），
而体现在后续分配少 `mmap` 新页；要真正还页得靠 `heap_free_slots_max_ratio` 那一侧的空页回收。

## 3. `GC.stat`：全键表

### 3.1 31 个键，一个不落

键名全部来自 `enum gc_stat_sym`（`gc.c:11438`）与 `S(...)` / `SET(...)` 两张清单
（`gc_stat_internal`，`gc.c:11544`）。默认构建（`RGENGC_ESTIMATE_OLDMALLOC` 打开、
`RGENGC_PROFILE` 关闭）恰好 31 个，分九组：

| 类别 | 键 | 读法 |
| --- | --- | --- |
| 页容量 | `heap_allocated_pages` / `heap_sorted_length` / `heap_allocatable_pages` | 已分配页 / 页表容量（只增）/ 尚未落地的预留页 |
| 页分布 | `heap_eden_pages` / `heap_tomb_pages` | eden 在用 / tomb 待回收；tomb 长期为 0 = 不还页 |
| slot 容量 | `heap_available_slots` | eden+tomb 的全部槽位（`gc.c:5309`） |
| slot 账 | `heap_live_slots` / `heap_free_slots` / `heap_final_slots` / `heap_marked_slots` | 活对象 / 可分配 / zombie 占位 / 上轮标记到的 |
| 累计分配 | `total_allocated_objects` / `total_freed_objects` / `total_allocated_pages` / `total_freed_pages` | 速率曲线、页周转 |
| 分代 | `old_objects` / `old_objects_limit` / `remembered_wb_unprotected_objects` / `remembered_wb_unprotected_objects_limit` | 老年代存量与阈值、WB 未保护对象与阈值 |
| malloc 账 | `malloc_increase_bytes` / `malloc_increase_bytes_limit` / `oldmalloc_increase_bytes` / `oldmalloc_increase_bytes_limit` | 每次 GC 后按 1.4 / 1.2 倍率调；后两个键仅在 `RGENGC_ESTIMATE_OLDMALLOC` 下存在 |
| 次数与时间 | `count` / `minor_gc_count` / `major_gc_count` / `time` / `marking_time` / `sweeping_time` | 前三个是次数，后三个是**累计**毫秒 |
| 压缩 | `compact_count` / `total_moved_objects` / `read_barrier_faults` | 压了几次 / 总共搬了多少对象 / 抢救了几次 |

3 + 2 + 1 + 4 + 4 + 4 + 4 + 6 + 3 = 31（行数与 `GC.stat.keys.size` 对得上）。
还有两组不在默认构建里：`RGENGC_PROFILE` 会额外给 6 个 `total_generated_*` /
`total_shade_*` / `total_promoted_count` 键；`weak_references_count` 只出现在
`GC.latest_gc_info` 里，不在 `GC.stat` 里（`gc.c:11311`）。

`GC.stat_heap` 按 size pool 分开算，每池 12 个键（`enum gc_stat_heap_sym`，`gc.c:11666`）：
`slot_size`、`heap_allocatable_pages`、`heap_eden_pages`、`heap_eden_slots`、`heap_tomb_pages`、
`heap_tomb_slots`、`total_allocated_pages`、`total_freed_pages`、`force_major_gc_count`、
`force_incremental_marking_finish_count`、`total_allocated_objects`、`total_freed_objects`。
本机 5 个池的 `slot_size` 是 40 / 80 / 160 / 320 / 640。

### 3.2 三条恒等式（先验证，再拿去用）

读源码得到的是定义，不是猜测：

```c
objspace_available_slots() { return Σ(eden->total_slots + tomb->total_slots); }   /* gc.c:5309 */
objspace_live_slots()      { return total_allocated_objects - total_freed_objects
                                    - heap_pages_final_slots; }                    /* gc.c:5323 */
objspace_free_slots()      { return objspace_available_slots(objspace)
                                    - objspace_live_slots(objspace)
                                    - heap_pages_final_slots; }                    /* gc.c:5329 */
```

于是：

1. `heap_live_slots + heap_free_slots + heap_final_slots = heap_available_slots`
   （严格形式；`final_slots == 0` 时退化成 `live + free = available`）
2. `heap_eden_pages + heap_tomb_pages = heap_allocated_pages`
   （C 侧的断言写成 `== heap_allocated_pages - 1`，因为 `gc.c:2298` 是在页还没挂进 eden/tomb
   的时候检查的）
3. `heap_live_slots = total_allocated_objects - total_freed_objects - heap_final_slots`

外加一条不等式，用来判断预留页是否超标：
`heap_eden_pages + heap_allocatable_pages <= heap_sorted_length`。

实测（每个阶段都重算一遍，含压缩和 `verify_compaction_references`）：

```text
$ ruby ident.rb
启动           live+free+final=avail:true  eden+tomb=alloc:true  alloc-freed=live:true  count=minor+major:true  eden+allocatable<=sorted:true
分配 5 万       live+free+final=avail:true  eden+tomb=alloc:true  alloc-freed=live:true  count=minor+major:true  eden+allocatable<=sorted:true
GC.start      live+free+final=avail:true  eden+tomb=alloc:true  alloc-freed=live:true  count=minor+major:true  eden+allocatable<=sorted:true
GC.compact    live+free+final=avail:true  eden+tomb=alloc:true  alloc-freed=live:true  count=minor+major:true  eden+allocatable<=sorted:true
verify_refs   live+free+final=avail:true  eden+tomb=alloc:true  alloc-freed=live:true  count=minor+major:true  eden+allocatable<=sorted:true

两段式 (live+free==avail) 差值 = final_slots = 0
```

注意第 1 条的细节：本机所有观测点上 `heap_final_slots` 都是 0（finalizer 在 GC 内同步跑完），
所以两段式看起来永远成立；但 `gc.c:5329` 的定义里确实减了 `final_slots`，一旦有 zombie 挂起
（`make_zombie` 会给页 `final_slots++`，`gc.c:3448`），两段式就会差这么多。写监控时用三段式。

还有一条容易踩的：`GC.stat_heap` 的 `total_allocated_objects - total_freed_objects` 是**按池**
推导的活对象数，取样时刻与全局计数器不同步，实测会比 `heap_live_slots` 差十几个 slot。
算比例用全局 `GC.stat`，定位碎片落到哪个池才用 `GC.stat_heap`。

把上面五条写成一个循环，在上面 5 个阶段 + 3000 次交错的 `GC.start` /
`GC.start(immediate_sweep: false)` / `GC.compact` / 纯分配之间反复校验，失败次数 0——
这也是「这些等式可以直接拿去写断言」的依据。

### 3.3 日常只需要这 12 个

| 类别 | 键 | 读法 |
| --- | --- | --- |
| 次数 | `count` / `minor_gc_count` / `major_gc_count` | major 占比高 = 老年代压力大 |
| 存活 | `heap_live_slots` / `old_objects` | 两者之比 ≈ 晋升比例 |
| 容量 | `heap_eden_pages` / `heap_tomb_pages` / `heap_available_slots` | eden 只增不减 + tomb=0 → 碎片 |
| 空闲 | `heap_free_slots` | 低 = 快 GC 了 |
| malloc 账 | `malloc_increase_bytes` / `oldmalloc_increase_bytes`（含 `_limit`） | 逼近 limit = 下一次 major |
| 暂停 | `time` / `marking_time` / `sweeping_time`（ms） | marking 占大头 → 堆太大或 WB 失效 |
| 工作量 | `total_allocated_objects` / `total_freed_objects` | 画分配率曲线用 |
| 压缩 | `compact_count` / `total_moved_objects` / `read_barrier_faults` | 压缩是否有收益 |
| WB | `remembered_wb_unprotected_objects`（含 `_limit`） | 逼近 limit = C 扩展没有 WB 保护 |

`GC.stat_heap` 按 size pool 给同样的容量信息；`GC.latest_gc_info` 给"上一轮为什么跑"：

```text
$ ruby -e 'GC.start; p GC.latest_gc_info'
{:major_by=>:force, :need_major_by=>nil, :gc_by=>:method, :have_finalizer=>false,
 :immediate_sweep=>true, :state=>:none, :weak_references_count=>0, :retained_weak_references_count=>0}
```

线上排查第一步应该是 `latest_gc_info[:major_by]`——它直接告诉你这次 major 是 `:oldmalloc`、
`:malloc`、`:newobj`、`:force` 还是 `:nofree`。

## 4. 调优公式：默认值怎么合并成「下一次阈值」

所有参数只有一份：`static ruby_gc_params_t gc_params = {...}`（`gc.c:446`）。初值来自
`gc.c:356`–`gc.c:399` 的宏，环境变量在 `ruby_gc_set_params`（`gc.c:12104`）里覆盖。

### 4.1 默认值表

| 旋钮（`RUBY_GC_` 前缀） | 默认 | 源码 | 作用点 |
| --- | --- | --- | --- |
| `HEAP_FREE_SLOTS` | 4096 | `gc.c:357` | 每池空闲 slot 的绝对下限（要乘 ractor 数，最多 ×8） |
| `HEAP_GROWTH_FACTOR` | 1.8 | `gc.c:360` | 长堆倍率上限，同时是 f 的上限 |
| `HEAP_GROWTH_MAX_SLOTS` | 0（关） | `gc.c:363` | 单次长堆的 slot 硬上限 |
| `HEAP_FREE_SLOTS_MIN_RATIO` | 0.20 | `gc.c:373` | sweep 后空闲低于它就长堆或标 major |
| `HEAP_FREE_SLOTS_GOAL_RATIO` | 0.40 | `gc.c:376` | 长堆的目标空闲比例（0 = 退回纯 G 倍率） |
| `HEAP_FREE_SLOTS_MAX_RATIO` | 0.65 | `gc.c:379` | 超过它的空 slot 允许还页 |
| `HEAP_OLDOBJECT_LIMIT_FACTOR` | 2.0 | `gc.c:369` | major 后老年代阈值 = `old_objects × 它` |
| `HEAP_REMEMBERED_WB_UNPROTECTED_OBJECTS_LIMIT_RATIO` | 0.01 | `gc.c:366` | WB 未保护对象阈值的下限项 |
| `MALLOC_LIMIT` / `_MAX` / `_GROWTH_FACTOR` | 16 MB / 32 MB / 1.4 | `gc.c:383`、`gc.c:386`、`gc.c:389` | malloc 触发的动态阈值 |
| `OLDMALLOC_LIMIT` / `_MAX` / `_GROWTH_FACTOR` | 16 MB / 128 MB / 1.2 | `gc.c:393`、`gc.c:399`、`gc.c:396` | 老年代 malloc 阈值 |

两个覆盖细节容易踩：`RUBY_GC_MALLOC_LIMIT` 改的是 `malloc_limit_min`，**并且**把当前的
`malloc_limit` 直接赋成它（`gc.c:12125`）；`RUBY_GC_OLDMALLOC_LIMIT` 也是直接改
`oldmalloc_increase_limit`（`gc.c:12135`）。所以调 min 等于同时抬高动态调节的起点。

### 4.2 页数增长：`heap_extend_pages`（`gc.c:2421`）

输入是某个 size pool 的 `free`（本轮 sweep 出来的 `freed + empty` slot）、`total_slots`
（eden + tomb）、`used`（页数）。令 `G = 1.8`、`goal = 0.40`：

- `goal == 0`：`next_used = used × G`
- `total_slots == 0`：`next_used = minimum_pages_for_size_pool`（即 `INIT_SLOTS = 10_000` 对应页数）
- 否则先解 `free = f × total × goal`，即 `f = (total - free) / ((1 - goal) × total)`
  （源码注释就是这两行，`gc.c:2434`），把 `f` 夹到 `[1.1, G]`（`gc.c:2439`），
  再 `next_used = f × used`
- 若 `growth_max_slots > 0`：`next_used ≤ used + growth_max_slots / 1638`
- `extend = max(next_used - used, 1)`，写进 `size_pool->allocatable_pages`，之后
  `heap_increment`（`gc.c:2466`）每次只从里面取一页

`f` 的物理含义：**「活对象占比 / (1 - goal)」的放大系数**。活对象少、空洞多时
`f` 接近 1.1（慢慢长）；堆快满时 `f` 顶到 1.8（一次多要 80%）。这个公式就是
`RUBY_GC_HEAP_GROWTH_FACTOR` 与 `_FREE_SLOTS_GOAL_RATIO` 的真正合并点。

### 4.3 什么时候长堆、什么时候标 major

`sweep` 结束对每个池算（`gc_sweep_finish_size_pool`，`gc.c:5934`）：

```text
min_free = max(total_slots, INIT_SLOTS) × HEAP_FREE_SLOTS_MIN_RATIO      # 0.20
```

`swept < min_free` 时依次尝试：

1. 从 tomb 堆复活空页（不碰 mmap）；
2. 还不能满足，则判 `grow_heap`：若「距上次 major 不满 `RVALUE_OLD_AGE`（=3，`gc.c:1104`）次 GC」
   或「本池比初始尺寸小」→ 长堆，调 `heap_extend_pages`（`gc.c:5972`）；
3. 否则只对「增长型堆」（`empty_slots == 0` 或 `freed > empty`）标
   `GPR_FLAG_MAJOR_BY_NOFREE`。

full mark 结束时重算老年代阈值（`gc.c:8528`–`gc.c:8546`）：

```text
old_objects_limit = old_objects × OLDOBJECT_LIMIT_FACTOR                    # ×2.0，gc.c:8535
wb_limit          = max(wb_unprotected × 2.0, old_objects × 0.01)          # gc.c:8531
```

`old_objects > old_objects_limit` → 标 `MAJOR_BY_OLDGEN`（`gc.c:8542`）；
`wb_unprotected > wb_limit` → 标 `MAJOR_BY_SHADY`（`gc.c:8539`）。标了之后**下一轮** GC
只要 `need_major_gc != 0` 就强制 full mark（`gc.c:9529`）。另外 `heap_free_slots_max_ratio`
（0.65）在 `gc_marks_finish` 里算「可还页」（`gc.c:8484`），它决定 RSS 能不能降。

### 4.4 malloc / oldmalloc：每次 GC 后按倍率调

```text
malloc（`gc.c:9414`，起点 `malloc_limit = malloc_limit_min`，`gc.c:1914`；`gc.c:9421` 是下限）:
  inc > limit  -> limit = min(inc × 1.4, 32 MB)
  否则          -> limit = max(limit × 0.98, 16 MB)
  触发点：分配路径上 malloc_increase > malloc_limit 就发 GPR_FLAG_MALLOC（gc.c:12449）

oldmalloc（`gc.c:9441`；起点是 `oldmalloc_increase_limit = oldmalloc_limit_min`，`gc.c:3870`）:
  minor 结束且 increase > limit -> 标 MAJOR_BY_OLDMALLOC，limit = min(limit × 1.2, 128 MB)
  major 结束 -> increase 归零；若这轮 major 不是 by oldmalloc
               -> limit = max(limit / ((1.2 - 1)/10 + 1), 16 MB) = limit / 1.02（gc.c:9463）
```

注意不对称：`malloc` 有自己的触发点，`oldmalloc` 只是「给下一轮投票」——它只在
`gc_reset_malloc_info` 里被检查，必须等下一次 GC 才生效。所以 `latest_gc_info[:major_by]`
里 `:oldmalloc` 通常比 `:malloc` 晚一拍。

### 4.5 把公式跑一遍

```ruby
# tune.rb —— 照 gc.c 的公式复算「下一轮阈值」（常量即 v3.3.8 默认值）
PAGE_OBJ_LIMIT = 1638            # (65536 - 8) / 40，gc.c:971
INIT_SLOTS     = 10_000          # GC_HEAP_INIT_SLOTS，gc.c:354
G, GOAL, MINR  = 1.8, 0.40, 0.20
OLD_FACTOR     = 2.0

def extend_pages(free, total, used)          # gc.c:2421
  f = (total - free).to_f / ((1 - GOAL) * total)
  f = G if f > G
  f = 1.1 if f < 1.1
  n = (f * used).to_i - used
  n.zero? ? 1 : n
end

s = GC.stat
puts "全局 live=#{s[:heap_live_slots]} free=#{s[:heap_free_slots]} available=#{s[:heap_available_slots]}"

printf("%-3s %6s %9s %9s %9s %9s %8s\n", "池", "slot", "slots", "live≈", "free", "min_free", "增长页")
GC.stat_heap.each do |i, h|
  total = h[:heap_eden_slots] + h[:heap_tomb_slots]
  used  = h[:heap_eden_pages] + h[:heap_tomb_pages]
  live  = h[:total_allocated_objects] - h[:total_freed_objects]
  free  = total - live
  min_free = ([total, INIT_SLOTS].max * MINR).to_i
  printf("%-3d %6d %9d %9d %9d %9d %8d\n", i, h[:slot_size], total, live, free, min_free,
         extend_pages(free, total, used))
end

# 给定 heap_live_slots 反推单池(40B)阈值：[100_000, 500_000, 1_000_000].each ...
# 老年代：old_objects_limit = old_objects * OLD_FACTOR
# malloc：inc > limit ? min(inc * 1.4, 32MB) : max(limit * 0.98, 16MB)
# oldmalloc：minor 超限则标 major 且 min(limit * 1.2, 128MB)；真 major 后 limit / 1.02
```

真实输出（`ruby tune.rb`）：

```text
全局 live=20298 free=4565 available=24863

池     slot     slots     live≈      free  min_free   增长页
0        40     16375     14893      1482      3275        5
1        80      5728      3745      1983      2000        1
2       160      2454      1600       854      2000        1
3       320       204        16       188      2000        1
4       640       102        75        27      2000        1

给定 heap_live_slots 反推单池(40B)阈值:
live=100000   total=117936    free=17936   f=1.41 min_free=23587    next_used=101   (页)  extend=29
live=500000   total=517608    free=17608   f=1.61 min_free=103521   next_used=508   (页)  extend=192
live=1000000  total=1017198   free=17198   f=1.64 min_free=203439   next_used=1017  (页)  extend=396

old_objects=16415 -> old_objects_limit=32830
malloc: increase=176872 limit=16777216 -> next=16777216
oldmalloc: increase=176872 limit=16777216 -> 不标 major; 下轮真 major 时 limit=16777216
```

怎么读这张表：池 0 的 `free = 1482 < min_free = 3275`，所以这轮 sweep 会先复活 tomb 页，
仍不够且满足 `grow_heap` 的判据（4.3 节）时才长 5 页；池 3 / 4 的 `min_free` 被
`INIT_SLOTS × 0.2 = 2000` 抬住了——小池子永远按「至少 1 万 slot」的标准留余量，
这就是 `RUBY_GC_HEAP_<i>_INIT_SLOTS` 影响启动期 GC 次数的原因（`gc.c:12042` 起按池读）。

手算示例取第二行：`live = 500_000`，按「留 10 页余量」取 `used = 316` 页 →
`total = 316 × 1638 = 517_608`，`free = 17_608`，
`f = 500_000 / (0.6 × 517_608) = 1.61`，`next_used = 1.61 × 316 ≈ 508` 页，
于是 `extend = 508 - 316 = 192` 页——一次多要 60%，离 `G = 1.8` 的上限还有距离。
关键是 `f` 乘的是**当前页数**，不是 slot 数：`GROWTH_FACTOR` 封顶单次增幅，
`FREE_SLOTS_GOAL_RATIO` 决定目标空闲比例，两者通过同一个 `f` 合在一起。

## 5. 调优：症状对参数

| 症状 | 先看 | 可动的旋钮（环境变量，`RUBY_GC_` 前缀） |
| --- | --- | --- |
| 启动慢、早期 GC 太多 | `heap_allocated_pages` 与 `GC.count` | `HEAP_<i>_INIT_SLOTS`（按池子！） |
| GC 太频繁（minor 次数高） | `heap_free_slots` 曲线 | `HEAP_FREE_SLOTS_GOAL_RATIO`（0.4 → 0.5） |
| 单次 major 太长 | `marking_time`、`heap_live_slots` | 减少长驻对象；`HEAP_OLDOBJECT_LIMIT_FACTOR` |
| RSS 只涨不降 | `heap_eden_pages`、`heap_tomb_pages` | `GC.compact`；`HEAP_FREE_SLOTS_MAX_RATIO` |
| major 被 oldmalloc 顶爆 | `oldmalloc_increase_bytes` vs `_limit` | `OLDMALLOC_LIMIT`（默认 128 MB 上限） |
| major 来自未保护对象 | `remembered_wb_unprotected_objects` | 给 C 扩展加 `RUBY_TYPED_WB_PROTECTED` |
| 分配率极高、暂停敏感 | `total_allocated_objects`/秒 | 先减分配（对象复用、`freeze`），再谈调参 |

最后一行是最重要的：**GC 参数只能改变"分摊方式"，改不了"分配量"**。减少对象分配几乎总是比
调参更有效——这也是 `String#freeze`、`# frozen_string_literal: true`、对象池在生产里常见的
原因。

## 6. 四个常见的调参错误

1. **设 `RUBY_GC_HEAP_INIT_SLOTS` 却没效果**：3.x 读的是按池子的
   `RUBY_GC_HEAP_<i>_INIT_SLOTS`（`gc.c:12042–12046`）；不带索引的变量只是编译期默认值。
2. **以为 `GC.stat[:time]` 是墙钟**：它是累计的 GC 时间（ms），多次读要相减；而且不含
   finalizer 的延迟执行。
3. **以为 `GC.stat[:count]` 包含所有 GC**：`count = minor_gc_count + major_gc_count`，
   但 `GC.start(full_mark: false)` 之类的显式调用会让 minor 计数快速上涨，看起来像"GC 变频繁"。
4. **在 3.3 上用 `GC.config`**：`GC.config`（如 `rgengc_allow_full_mark: false`）是 **3.4** 才有的；
   3.3 下写了会直接 `NoMethodError`。

## 7. 自测

1. `heap_free_slots` 不低、`heap_eden_pages` 也不降，最先该怀疑什么？怎么验证？
   <details><summary>答案</summary>

   碎片。验证方法：`GC.compact` 之后再看 `heap_eden_pages`/`heap_tomb_pages` 与 RSS；
   若 RSS 明显下降、eden 减少，说明之前是"空闲 slot 分散在活着的页里"，而不是泄漏。
   也可以用 `GC.verify_compaction_references(toward: :empty)` 在测试环境确认没有 pinned 阻塞。

   补充：第 2.3 节的实测里 `GC.compact` 后 `heap_eden_pages` 并没有立刻下降、RSS 只动了几 KB——
   压缩填的是洞，整页空出来才能还。所以「eden 减少」只在碎片严重到能腾空整页时才看得到，
   看不到不代表压缩没生效，要看 `total_moved_objects`。

   </details>

2. 为什么用 jemalloc 替换系统 malloc，通常不会改变 `GC.stat` 里的 slot 账？
   <details><summary>答案</summary>

   slot 账统计的是 40 B 起步的 RVALUE 页（64 KB 页、bitmap 管理），这套内存由 GC 自己用
   `mmap`/页管理，不经过 malloc；jemalloc 只影响"malloc 账"里那部分载荷（大字符串、数组缓冲）。

   </details>

3. `GC.stat` 里 `heap_live_slots + heap_free_slots < heap_available_slots`，差的那部分是什么？
   为什么日常两段式又总成立？
   <details><summary>答案</summary>

   差的是 `heap_final_slots`：待执行 finalizer 的 zombie 槽位。定义上
   `heap_free_slots = available - live - final_slots`（`gc.c:5329`），所以严格恒等式是三段式。
   finalizer 在 GC 内同步跑完时 `final_slots` 回落到 0，两段式就成立；一旦有 zombie 挂起
   （`make_zombie`，`gc.c:3448`），两段式会正好差这么多个 slot。

   </details>

4. 一个 C 扩展在 `dmark` 里用 `rb_gc_mark`（而不是 `rb_gc_mark_movable`）标了持有的 VALUE，
   压缩时会发生什么？
   <details><summary>答案</summary>

   那个对象进不了「可移动」集合，被当作 pinned（`pinned_bits`，`gc.c:1044`）留在原地，
   `GC.compact` 里表现为 `considered` 有它、`moved` 没它。功能上安全，代价是它周围的空洞
   永远填不上。要参与压缩，必须在 `dcompact` 里用 `rb_gc_location` 改写自己持有的 VALUE ——
   这也正是 `include/ruby/internal/core/rtypeddata.h:247` 那段注释的意思。全部写对的全套是：
   `rb_gc_mark_movable`（`gc.c:7114`）标 + `dcompact` 里 `rb_gc_location` 改；
   而 `rb_gc_mark`（`gc.c:7122`）一开始就把对象钉死了。

   </details>

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@v3_3_8`](https://github.com/ruby/ruby/tree/v3_3_8)（CRuby 3.3.8）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `gc.c` | L356、L357、L360、L363、L366、L369、L373、L376、L379、L383、L386、L389、L393、L396、L399、L446、L1044、L1104、L1743、L1914、L2298、L2421、L2434、L2439、L2466、L3448、L3870、L5309、L5329、L5352、L5353、L5450、L5472、L5934、L5972、L6161、L6690、L6719、L7114、L7122、L8484、L8528、L8539、L8542、L8546、L8643、L8680、L8773、L9414、L9421、L9441、L9529、L10003、L10014、L10036、L10157、L10545、L10829、L11013、L11119、L11165、L11311、L11438、L11544、L11666、L12042、L12104、L12125、L12135 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/gc.c#L356) |
| `include/ruby/internal/value_type.h` | L142 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/include/ruby/internal/value_type.h#L142) |
| `include/ruby/internal/gc.h` | L210 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/include/ruby/internal/gc.h#L210) |
| `include/ruby/internal/core/rtypeddata.h` | L247 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/include/ruby/internal/core/rtypeddata.h#L247) |

<!-- source-index:end -->
