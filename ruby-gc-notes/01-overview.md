# 01 · GC 的坐标系：CRuby 选了哪几条路

> 对照 **CRuby v3.3.8**（`gc.c` 14470 行，行号以该 tag 为准）。3.4 起 GC 被拆成
> `gc/default.c` + `gc/gc.c`（MMTk 可插拔），本篇末尾说明差异。

本专栏共 11 篇：01–07 讲机制，08 讲 C 扩展与 GC 的契约，09 讲 finalizer 与 weakref，
10 讲 3.3/3.4/4.x 的版本变化，11 讲 Ractor。这一篇是入口，先把坐标系与调用链立起来。

讲 GC 的文章常常一上来就讲三色标记，结果是记住了名词、说不清代价。更有效的顺序是先摆出
**五个相互独立的设计维度**，再看 CRuby 各自选了什么——这五个选择组合起来，才决定了"GC 停顿
多长、内存涨多少、能不能并发"。

## 1. 五个维度

| 维度 | 选项 | 决定什么 | CRuby v3.3 |
| --- | --- | --- | --- |
| 回收时机 | 引用计数 / 追踪式 | 是否要扫描全堆 | **追踪式**（mark-sweep） |
| 是否分代 | 单代 / 分代 | 每次 GC 扫多少对象 | **分代**（RGenGC，minor/major） |
| 是否增量 | 一次做完 / 拆成步 | 单次停顿时长 | **增量标记**（可被分配打断） |
| 是否并发 | STW / 并发标记 | 能否和用户线程并行 | **不并发**，只有增量 |
| 是否移动 | 不移动 / 压缩 | 能否消除碎片、能否用 bump 分配 | **默认不移动**，`GC.compact` 可选 |

两个容易误解的地方：

- **CRuby 不是引用计数。** 对象是否存活只由"能不能从根到达"决定，所以环状引用照样能回收
  （引用计数需要额外的环检测）。
- **"增量"不等于"并发"。** 增量只是把一次标记拆成若干步、在中途允许用户代码继续分配；
  标记工作仍然在 GV L 上由同一个线程做，所以它是"缩短单次停顿"而不是"消除停顿"。

## 2. 一次 GC 的骨架

`gc_start()`（`gc.c:9498`）是所有 GC 的入口，它只做四件事：

```c
/* 结构示意，非逐行原文 */
gc_start(objspace, reason):
    gc_marks_start(objspace, full_mark)   /* 准备标记：清 bitmap、备 mark stack */
    gc_marks(objspace, full_mark)         /* 标记（可能只走一部分，留给后续 step） */
    gc_marks_finish(objspace)             /* 收尾：处理 finalizer / weakref */
    gc_sweep(objspace)                    /* 清扫：把不可达的 slot 收回 freelist */
```

对应的函数都在 `gc.c`：`gc_marks_start` 8316、`gc_marks` 8845、`gc_marks_continue` 8820、
`gc_marks_finish` 8443、`gc_sweep` 6246。参数 `full_mark` 决定这是 **major（全堆）** 还是
**minor（只看新生代）**。

## 3. 一次 GC 的完整调用链

上一节是四段骨架，这一节落到具体函数。入口有两条，最后都汇到 `garbage_collect()`：Ruby 层的
`GC.start` 由 builtin primitive 直连 `gc_start_internal`，**不经过** `rb_gc_start`；
`rb_gc_start()` 是留给 C 扩展的另一条门（`rb_gc_start` → `rb_gc`）。

```text
① Ruby 层
GC.start(full_mark: true, immediate_mark: true, immediate_sweep: true)   gc.rb:38
└─ Primitive.gc_start_internal → gc_start_internal(…, compact)          gc.c:9921

② C 层（C 扩展 / 嵌入时）
rb_gc_start() → rb_gc()                                                 gc.c:11251 / gc.c:11258
```

合流之后（缩进表示调用关系，行尾是这个函数的职责）：

```text
gc_start_internal(ec, self, full_mark, immediate_mark, immediate_sweep, compact)   gc.c:9921
│   把 4 个布尔折成 reason 位标志（compact 蕴含 major），是 GC.start 的落点
├─ garbage_collect(objspace, reason)                                    gc.c:9474
│  │   进 VM 大锁；先 gc_rest() 把上一轮欠的增量标记 / 惰性清扫补完
│  └─ gc_start(objspace, reason)                                        gc.c:9498
│     │   reason 翻成 do_full_mark / immediate_sweep / during_compacting，开总计时器
│     ├─ gc_marks(objspace, do_full_mark)                               gc.c:8845
│     │  │   标记总入口，marking 计时器在这一层起停
│     │  ├─ gc_marks_start(objspace, full_mark)                         gc.c:8316
│     │  │     major 清 mark/remembered bitmap、算增量步长；minor 把已晋升对象当黑；
│     │  │     末尾 gc_mark_roots() 从 VM 栈、全局变量、机器栈把对象压进标记栈
│     │  ├─ gc_marks_rest(objspace)                                     gc.c:8786
│     │  │     非增量路径：一次把标记栈抽干，然后收尾
│     │  │     └─ gc_mark_stacked_objects(objspace, …)                  gc.c:7552
│     │  │        从栈里弹对象，逐个交给 gc_mark_children 标灰压栈
│     │  │        └─ gc_mark_children(objspace, obj)                    gc.c:7329
│     │  │           按对象类型，把孩子的 mark bit 置灰并压栈
│     │  ├─ gc_marks_finish(objspace)                                   gc.c:8443
│     │  │     增量收尾：重扫根与 wb-unprotected、gc_update_weak_references() 判 weakref
│     │  │     生死、按空闲 slot 比例决定扩堆还是记 need_major_gc
│     │  └─ gc_marks_continue(objspace, …)                              gc.c:8820
│     │        增量没走完时，下一次分配接着 gc_marks_step()，直到撞进 gc_marks_finish()
│     ├─ gc_sweep(objspace)                                             gc.c:6246
│     │  │   清扫总入口，整个清扫都在 gc_sweeping_enter/exit 之间（也就是 sweep 计时区间）
│     │  ├─ gc_sweep_start(objspace)                                    gc.c:5891
│     │  │     切到 sweeping 态；压缩时先按 pinned 排序；每个 size pool 初始化游标
│     │  ├─ gc_sweep_compact(objspace)                                  gc.c:8747
│     │  │     只有 GC.compact 会进来：真正搬对象、改指针
│     │  ├─ gc_sweep_rest(objspace) → gc_sweep_step(objspace, …)        gc.c:6099 / gc.c:6026
│     │  │     immediate_sweep 时每池扫到底；否则每池只走一步，剩下的摊到后续分配
│     │  │     └─ gc_sweep_page(objspace, heap, &ctx)                   gc.c:5721
│     │  │        扫一页：活的留下、死的进 freelist、整页空的进 tomb
│     │  └─ gc_sweep_finish(objspace)                                   gc.c:5982
│     │        池扫完的收尾：回填 pooled_pages、tomb 页还回 OS、清 sweep 状态
│     └─ gc_sweeping_exit(objspace)                                     gc.c:9857
│           停表，累加进 GC.stat 的 sweeping_time（回 gc_start 后还有 gc_prof_timer_stop、gc_exit）
└─ gc_finalize_deferred(objspace)                                       gc.c:4533
    回到 Ruby 层之前，跑这轮攒下的 finalizer 队列（第 09 篇）
```

两个容易踩的坑：

- **`gc_finish` / `gc_after_sweep` 在 v3.3.8 里不存在。** `grep -nE 'gc_finish|after_sweep' gc.c`
  没有任何输出；清扫收尾被拆成 `gc_sweep_finish_size_pool`（每池，`gc.c:5926`）、
  `gc_sweep_finish`（全局，`gc.c:5982`）和 `gc_sweeping_exit`（停表，`gc.c:9857`）。
- **分配触发的 GC 不走 `GC.start`**，而是从分配快路径 `gc_continue()`（`gc.c:2483`）进来，
  同样落到 `garbage_collect()`（第 03 篇）。所以上表是“显式 GC”的链，也是分配触发那几次的公共尾部。

## 4. 各阶段耗时实测

`GC::Profiler` 给单次 GC 的总耗时（`:GC_TIME`，单位是**秒**），`GC.stat` 给 mark/sweep 的拆分
（`:marking_time` / `:sweeping_time`，单位 ms）。两者叠起来就能算占比——注意 `GC.stat` 这两个
键取自 `ns_to_ms` 截断后的整数，所以小样本下精度只有 1 ms。

机器：Intel i7-10700（16 线程）、31 GB 内存、Linux 6.18、
`ruby 3.3.8 (2025-04-09 revision b200bad6cd) [x86_64-linux]`。

```ruby
def garbage(n) = n.times { Object.new }

def measure(label, iters, gc)
  s0   = GC.stat
  GC::Profiler.clear
  iters.times { yield; gc.call }
  wall = GC::Profiler.raw_data.sum { |r| r[:GC_TIME] } * 1000   # GC_TIME 单位是秒
  st   = GC.stat
  mark = st[:marking_time] - s0[:marking_time]
  swp  = st[:sweeping_time] - s0[:sweeping_time]
  printf("%-12s %2d 次 %6.2f ms/次 | mark %5.1f%% | sweep %5.1f%% | 其余 %5.1f%%\n",
         label, iters, wall / iters,
         100.0 * mark / wall, 100.0 * swp / wall, 100.0 * (wall - mark - swp) / wall)
end

GC.disable                     # 一轮只允许一次显式 GC，便于归因
GC::Profiler.enable
measure("minor",  10, -> { GC.start(full_mark: false) })      { garbage(300_000) }
measure("major",  10, -> { GC.start(full_mark: true) })       { garbage(300_000) }
measure("compact", 10, -> { GC.compact })                     { garbage(300_000) }
live = Array.new(400_000) { Object.new }                      # 故意留一个大存活集
measure("major/存活多", 10, -> { GC.start(full_mark: true) }) { garbage(10_000) }
p GC::Profiler.raw_data.first.keys
p GC.latest_gc_info
p GC.stat.slice(:count, :minor_gc_count, :major_gc_count, :time, :marking_time, :sweeping_time)
```

本机真实输出（一次运行，未取平均）：

```text
minor        10 次   3.47 ms/次 | mark   2.9% | sweep  95.2% | 其余   1.9%
major        10 次   4.35 ms/次 | mark  23.0% | sweep  78.1% | 其余  -1.0%
compact      10 次   6.85 ms/次 | mark  16.1% | sweep  84.7% | 其余  -0.7%
major/存活多    10 次  10.92 ms/次 | mark  98.0% | sweep   0.9% | 其余   1.1%
[:GC_FLAGS, :GC_TIME, :GC_INVOKE_TIME, :HEAP_USE_SIZE, :HEAP_TOTAL_SIZE, :HEAP_TOTAL_OBJECTS, :MOVED_OBJECTS, :GC_IS_MARKED]
{:major_by=>:force, :need_major_by=>nil, :gc_by=>:method, :have_finalizer=>false, :immediate_sweep=>true, :state=>:none, :weak_references_count=>0, :retained_weak_references_count=>0}
{:count=>50, :minor_gc_count=>17, :major_gc_count=>33, :time=>260, :marking_time=>132, :sweeping_time=>127}
```

怎么读这张表：

- **minor 的 mark 只占 2.9%**：只扫根与 remembered set，不碰老年代；时间几乎全花在 3.3 ms
  的 sweep 上，因为每轮刚扔掉 30 万个对象，脏页都得扫（第 05 篇）。
- **major 的 mark 涨到 23%**，`major/存活多` 一行直接到 98%：存活对象越多标记越贵，
  清扫反而几乎不要钱（没多少死对象可扫）。这是“长停顿要减存活对象”的量化版本。
- **compact 没有单独的时间键**。它的 84.7% sweep 里混着搬家成本：同规模 major 每次 4.35 ms，
  `GC.compact` 每次 6.85 ms，差的约 2.5 ms（≈36%）就是压缩——`gc_sweep_compact` 在
  `gc_sweeping_enter/exit` 之间跑，所以只能记进 `sweeping_time`。
- **“其余”出现负数不是 GC 倒着跑**：`GC.stat(:time)` 定义上就等于 `marking_time +
  sweeping_time`（`gc.c:11568`），而 `wall` 来自浮点计时，相减的残差在 1 ms 截断下可能为负；
  它代表 `gc_enter/gc_exit`、finalizer 这类固定开销，量级在 1% 内。
- 顺带一个坑：`GC::Profiler.raw_data` 的单条记录里**没有** `:GC_MARK_TIME` / `:GC_SWEEP_TIME`，
  因为 `GC_PROFILE_MORE_DETAIL` 默认为 0（`gc.c:541`）；想按次拿到 mark/sweep 拆分得重编译
  CRuby，否则只能用 `GC.stat` 的增量。`GC.latest_gc_info` 里的 `:major_by=>:force` 说明这几轮是
  `GC.start(full_mark: true)` 强制出来的 major，`:gc_by=>:method` 说明入口是 Ruby 方法。

这三个数字正好对应前面几节：**mark** 是第 2 节骨架里的 `gc_marks` 三步（细节在第 04 篇），
**sweep** 是同一张骨架里的 `gc_sweep` 与第 5 节说的惰性清扫（第 05 篇），**compact** 是第 1 节
表格里“是否移动”那一行的代价（第 06 篇）。

## 5. 对象的生命周期

```text
newobj_of()  ──分配 slot──▶  young (age 0)
      │                        │  任一次 GC 标记到 → age +1（minor/major 都算）
      │                        ▼
      │                     age 1, 2 …（仍是 young）
      │                        │  再被标记 1 次（共 3 次）
      │                        ▼
      │                     age 3 = RVALUE_OLD_AGE（gc.c:1104）→ 晋升为 old
      │                        │  major GC：从根全量标记
      │                        ▼
      └──不可达──▶ 未标记 ──▶ gc_sweep 收回 slot ──▶ 页空了 → tomb → 还回 OS
```

三个关键点：

1. **分配不等于要内存**：分配只是从当前页的 freelist 摘一个 slot，只有在没有 slot、或
   malloc 记账超限时才触发 GC（第 03 篇）。
2. **晋升靠年龄，不靠"活多久"**：`age_bits` 每个对象 2 bit，满 3 就进老年代（`gc.c:1024`）。
3. **清扫是惰性的**：`gc_sweep` 之后 slot 未必立刻回到 freelist，真正需要时才扫那页
   （第 05 篇），所以"GC 完 RSS 不降"是正常现象。

## 6. 三个记账口径

CRuby 用三本账决定"什么时候该 GC"，这三个数字在 `GC.stat` 里都能看到：

| 账本 | 记什么 | 默认阈值 | stat 键 |
| --- | --- | --- | --- |
| slot 账 | 页里还有多少空 slot | 空闲比例 < 20% 就扩堆 | `heap_free_slots`、`heap_allocated_pages` |
| malloc 账 | C `malloc` 出来的内存增量 | 16–32 MB | `malloc_increase_bytes` |
| oldmalloc 账 | **老对象**间接持有的 malloc 内存增量 | 16–128 MB | `oldmalloc_increase_bytes` |

第三本是分代 GC 的关键：老对象不常被扫描，它们新指向的 malloc 内存如果不受监控，
就会无限增长。所以 `oldmalloc_increase_bytes` 一超限，直接触发 **major GC**——
这也是"为什么我的服务跑一阵子会突然一次长停顿"的常见答案（第 03 篇有实测）。

## 7. 版本差异：3.3 与 3.4

| | v3.3.8 | v3.4 |
| --- | --- | --- |
| 代码组织 | 单文件 `gc.c` | `gc.c`（通用）+ `gc/default.c`（默认实现）+ `gc/gc.c`（MMTk 桥） |
| GC 实现可插拔 | 否 | 是（`--with-modular-gc`，实验性） |
| `GC.config` | 无 | 有（如 `rgengc_allow_full_mark`） |
| 本篇适用 | ✅ 行号基准 | 概念相同，行号会漂移 |

## 8. 自测

1. 为什么"增量标记"不能消除长停顿？停顿还剩在哪两处？
   <details><summary>答案</summary>

   增量只把**标记**拆成步；`gc_marks_finish` 与 `gc_sweep` 仍然在 STW 里做（3.3 的清扫可以
   惰性化，但收尾与部分页清扫仍在分配路径上发生）。另外 major GC 要扫全堆，标记总量大时
   单步也会变长。消除停顿需要并发标记 + 并发清扫，CRuby 3.3 没有。

   </details>

2. 一个对象 `age` 到 3 之后，还会被 minor GC 扫描吗？
   <details><summary>答案</summary>

   不会被**回收**，但它的引用仍要被记录：晋升后的对象在 minor GC 里属于"黑对象"，只有通过
   `remembered_bits`（写屏障记下的、老→新的引用）才会被重新扫描。这也是写屏障存在的理由。

   </details>

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@v3_3_8`](https://github.com/ruby/ruby/tree/v3_3_8)（CRuby 3.3.8）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `gc.c` | L541、L1024、L2483、L5926、L5982、L9498、L9857、L11568 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/gc.c#L541) |

<!-- source-index:end -->
