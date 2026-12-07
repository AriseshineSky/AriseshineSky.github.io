# 03 · 分配与触发：GC 到底什么时候跑

> 对照 CRuby **v3.3.8**：`gc.c:2945`（`newobj_of`）、`2796`（`newobj_alloc`）、
> `2505`（`heap_prepare`）、`2387`（`heap_add_pages`）、`2421`（`heap_extend_pages`）、
> `354–399`（默认参数）。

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
| slot 不足 | 没有可分配页（`gc.c:2515–2517`）；sweep 后空闲低于 `MAX(total_slots, init_slots) × 20%` 会扩堆或升级 major（`gc.c:5934`） | minor 或 major | 大量短命对象 |
| malloc 账 | `malloc_increase_bytes > malloc_increase_bytes_limit` | minor/major | 长字符串、`String#*`、解析大 JSON |
| **oldmalloc 账** | `oldmalloc_increase_bytes > oldmalloc_increase_bytes_limit` | **强制 major** | 老对象不断接住新分配的 malloc 内存 |
| 未保护对象 | `uncollectible_wb_unprotected_objects > limit`（`gc.c:8531`） | **强制 major** | 老对象持有不支持写屏障的对象 |
| 显式 | `GC.start` / `GC.stress = true` | 按参数 | 测试、`GC.disable` 段之后 |

注意第三、四条：**它们都会把 GC 升级成 major**（置 `need_major_gc`，在下一次 `gc_start`
时生效）。这就是"服务跑几小时突然一次长停顿"的常见原因
——不是泄漏，而是老年代间接持有的内存把 oldmalloc 账顶爆了。

## 3. 扩堆策略：不是"翻倍"，是"按目标空闲率算"

```c
/* gc.c:2421 heap_extend_pages() 的核心思路 */
double goal_ratio = gc_params.heap_free_slots_goal_ratio;   /* 0.40 */
/* 解 free_slots = f × total_slots × goal_ratio，求出需要多少页 */
```

配套的四个默认值（`gc.c:373–379`）：

| 参数（环境变量 `RUBY_` 前缀） | 默认 | 含义 |
| --- | --- | --- |
| `GC_HEAP_FREE_SLOTS_MIN_RATIO` | 0.20 | 空闲低于 20% 就收集 |
| `GC_HEAP_FREE_SLOTS_GOAL_RATIO` | 0.40 | 扩堆时按"留 40% 空闲"算 |
| `GC_HEAP_FREE_SLOTS_MAX_RATIO` | 0.65 | 空闲超过 65% 可以把页还回去 |
| `GC_HEAP_GROWTH_FACTOR` | 1.8 | goal_ratio 为 0 时的兜底增长因子 |

## 4. 四条触发线的调用链

先澄清一个命名问题：v3.3.8 的 `gc.c` 里没有 `enum gc_reason`，也没有 `gcing_reason`；
原因位定义在 `gc.c:571–600` 的 `gc_profile_record_flag` 里，统一用 `GPR_FLAG_*`。读 3.3
源码时直接搜 `GPR_FLAG_`，不要按 `gc_reason`/`gcing_reason` 去搜。

原因位分两组（`gc.c:571–600`）：

| 位 | 值 | 含义 | 定义 |
| --- | --- | --- | --- |
| `GPR_FLAG_MAJOR_BY_NOFREE` | 0x001 | 没有可分配页，强制 major | `gc.c:574` |
| `GPR_FLAG_MAJOR_BY_OLDGEN` | 0x002 | 老对象数超限，强制 major | `gc.c:575` |
| `GPR_FLAG_MAJOR_BY_SHADY` | 0x004 | 未保护对象超限，强制 major | `gc.c:576` |
| `GPR_FLAG_MAJOR_BY_FORCE` | 0x008 | 显式/兜底的 major | `gc.c:577` |
| `GPR_FLAG_MAJOR_BY_OLDMALLOC` | 0x020 | oldmalloc 账超限，升级 major | `gc.c:579` |
| `GPR_FLAG_MAJOR_MASK` | 0x0ff | 所有 major 位的掩码 | `gc.c:581` |
| `GPR_FLAG_NEWOBJ` | 0x100 | 分配路径 slot 不足 | `gc.c:584` |
| `GPR_FLAG_MALLOC` | 0x200 | malloc 账超限 | `gc.c:585` |
| `GPR_FLAG_METHOD` | 0x400 | `GC.start` 等 Ruby 方法 | `gc.c:586` |
| `GPR_FLAG_CAPI` | 0x800 | C API `rb_gc()` | `gc.c:587` |
| `GPR_FLAG_STRESS` | 0x1000 | `GC.stress = true` | `gc.c:588` |

四条线最后都汇到 `gc_start()`（`gc.c:9498`）：`need_major_gc` 在这里并入 reason
（`gc.c:9530`），`latest_gc_info` 在这里落账（`gc.c:9596`），`GC.latest_gc_info` 再把它
翻译成 `:gc_by` 与 `:major_by`（`gc.c:11363`、`gc.c:11388`）。所以定位"这次 GC 是谁
触发的"，最直接的办法就是看 `GC.latest_gc_info`。

**① 分配路径（slot 不足）**

```text
Object.new
  → newobj_of()                             gc.c:2945
  → newobj_of0()                            gc.c:2905
  → newobj_alloc()                          gc.c:2796
  → ractor_cache_allocate_slot()            gc.c:2683   当前缓存页取不到 slot
  → heap_next_free_page()                   gc.c:2718   eden 的 free_pages 为空
  → heap_prepare()                          gc.c:2505
  → gc_start(objspace, GPR_FLAG_NEWOBJ)     gc.c:2517
```

reason 是 `GPR_FLAG_NEWOBJ`（0x100），`GC.latest_gc_info[:gc_by]` 会给 `:newobj`。注意
`heap_prepare` 的直接判据是 `free_pages == NULL` 且 `heap_increment()` 失败
（`gc.c:2515–2517`），不是每分配一个对象都去读 20%；20% 只在 sweep 结束时决定扩堆还是
升级 major（`gc.c:5934`）。`GC.stress` 打开时，慢路径会直接
`garbage_collect(..., GPR_FLAG_NEWOBJ)`（`gc.c:2871`）。

**② malloc 账超限**

```text
String#* / 大 Array / JSON.parse
  → objspace_xmalloc0()                    gc.c:12610
  → objspace_malloc_fixup()                gc.c:12539
  → objspace_malloc_increase(...) 宏调用   gc.c:12542
  → objspace_malloc_increase_body()        gc.c:12432
  → malloc_increase > malloc_limit         gc.c:12449
  → garbage_collect_with_gvl(..., GPR_FLAG_MALLOC)   gc.c:12454
  → garbage_collect()                      gc.c:9474
  → gc_start()                             gc.c:9490
```

reason 是 `GPR_FLAG_MALLOC`（0x200），`:gc_by=>:malloc`。`malloc_limit` 自己会动：GC 后
如果这次增量超过旧上限，就乘 1.4（封顶 32 MB）；否则乘 0.98（保底 16 MB）
（`gc.c:9413–9424`）。

**③ 显式 GC.start**

```text
GC.start / GC.garbage_collect              gc.rb:38–44
  → Primitive.gc_start_internal           gc.rb:39
  → gc_start_internal()                   gc.c:9921
    reason = FULL_MARK|IMMEDIATE_MARK|IMMEDIATE_SWEEP|METHOD   gc.c:9924–9927
  → garbage_collect(objspace, reason)     gc.c:9941
  → gc_start()                            gc.c:9490
```

`GPR_FLAG_METHOD` 是 0x400，所以 `:gc_by=>:method`。`GC.start` 默认 `full_mark: true`，
但 reason 里没有 major 位，`gc_start` 会补 `GPR_FLAG_MAJOR_BY_FORCE`
（`gc.c:9540–9541`），实测：

```text
$ ruby -e 'GC.start; p GC.latest_gc_info'
{:major_by=>:force, :need_major_by=>nil, :gc_by=>:method, ...}
```

`GC.stress = true` 时 malloc 路径的 reason 是 `STRESS|MALLOC`（`gc.c:12409–12410`）；C API
`rb_gc()` 用 `GPR_DEFAULT_REASON`（`gc.c:597–599`、`gc.c:11261`），`:gc_by` 为 `:capi`。

**④ oldmalloc 账超限**

```text
老对象接住新 malloc 内存
  → objspace_malloc_increase_body()        gc.c:12432
      同时累加 malloc_increase 与 oldmalloc_increase   gc.c:12435–12437
  → 某次 minor GC（可能由 malloc 账或 slot 不足触发）
  → gc_start() 里调用 gc_reset_malloc_info()           gc.c:9602
  → oldmalloc_increase > oldmalloc_increase_limit      gc.c:9441
  → need_major_gc |= GPR_FLAG_MAJOR_BY_OLDMALLOC       gc.c:9442
  → 下一次 GC 进 gc_start：reason |= need_major_gc；do_full_mark = TRUE
                                                       gc.c:9530–9531
```

所以准确的说法是：**oldmalloc 超限不是"立刻发动一次 GC"的开关，而是把下一次 GC 升级成
major 的标记**。检测发生在一次 minor GC 的尾部（`gc_reset_malloc_info` 只在 `!full_mark`
时检查老账，`gc.c:9440–9441`）；如果此后没有下一次 GC（例如 `GC.disable` 或进程空闲），
这个标记就一直挂着。major 真正跑完后，`oldmalloc_increase` 清零（`gc.c:9460`），上限按
1.2 倍放大、封顶 128 MB（`gc.c:9443–9447`）。

在 v3.3.8 上能直接看到这个升级过程：

```text
$ ruby -e 'a=[]; GC.start; 40.times { |i| a << ("z"*1_000_000); s=GC.stat;
  p [i, GC.latest_gc_info[:major_by], GC.latest_gc_info[:gc_by],
     s[:oldmalloc_increase_bytes], s[:oldmalloc_increase_bytes_limit]] }'
...
[15, :force,     :method, 16082632, 16777216]
[16, :oldmalloc, :newobj, 848,      20132659]
```

第 17 次分配（输出里的 i=16）越过 16 MB 后，`need_major_gc` 被置位；`heap_prepare` 在
GC 后仍拿不到页时会再调一次 `gc_start`（`gc.c:2527–2532`），这次就带着
`GPR_FLAG_MAJOR_BY_OLDMALLOC` 跑 major，所以 `:gc_by` 仍是 `:newobj`，`:major_by` 变成
`:oldmalloc`。上限 20132659 就是 16777216 × 1.2 取整。

表里还有一条 `未保护对象`：它也不单独发起 GC，而是在 `gc_marks_finish` 里置
`need_major_gc |= GPR_FLAG_MAJOR_BY_SHADY`（`gc.c:8538–8539`），同样等到下一次
`gc_start` 才生效。

## 5. 扩堆公式与参数实测

### 5.1 公式

`heap_extend_pages()`（`gc.c:2421–2462`）先按目标空闲率反解增长倍数：

```text
goal_ratio = gc_params.heap_free_slots_goal_ratio          # 默认 0.40
if goal_ratio == 0:
    next_used = used * growth_factor                       # 默认 1.8
else:
    f = (total_slots - free_slots) / ((1 - goal_ratio) * total_slots)
    f = clamp(f, 1.1, growth_factor)
    next_used = f * used
extend = max(next_used - used, 1)                          # 单位：页
```

其中 `used` 是传进来的 `total_pages`（`gc.c:5972`），`free_slots` 是这次 sweep 后的
`swept_slots`。代入默认值：sweep 后空闲率 20%、goal 40% 时，
`f = (1 - 0.2) / (1 - 0.4) = 1.333`，即下一次按 1.33 倍页数扩，单次最多 1.8 倍；
`goal_ratio` 设成 0 就完全按 `growth_factor` 乘，不再看空闲率。`growth_max_slots` 非 0
时还会给 `next_used` 封顶（`gc.c:2453–2456`），默认 0 表示不封顶（`gc.c:363`）。

### 5.2 参数表

| 参数（`gc_params` 字段 / 宏） | 默认值 | 环境变量 | 出处 |
| --- | --- | --- | --- |
| `size_pool_init_slots[i]`（`GC_HEAP_INIT_SLOTS`） | 10000 槽/池 | `RUBY_GC_HEAP_<i>_INIT_SLOTS`（`i` 为 size pool 下标） | `gc.c:354`、`gc.c:424`、`gc.c:3878`、`gc.c:12043–12047` |
| `heap_free_slots`（`GC_HEAP_FREE_SLOTS`） | 4096 | `RUBY_GC_HEAP_FREE_SLOTS` | `gc.c:357`、`gc.c:425`、`gc.c:12108` |
| `growth_factor`（`GC_HEAP_GROWTH_FACTOR`） | 1.8 | `RUBY_GC_HEAP_GROWTH_FACTOR` | `gc.c:360`、`gc.c:426`、`gc.c:12114` |
| `growth_max_slots` | 0（不封顶） | `RUBY_GC_HEAP_GROWTH_MAX_SLOTS` | `gc.c:363`、`gc.c:427`、`gc.c:12115` |
| `heap_free_slots_min_ratio` | 0.20 | `RUBY_GC_HEAP_FREE_SLOTS_MIN_RATIO` | `gc.c:373`、`gc.c:429`、`gc.c:12116` |
| `heap_free_slots_goal_ratio` | 0.40 | `RUBY_GC_HEAP_FREE_SLOTS_GOAL_RATIO` | `gc.c:376`、`gc.c:430`、`gc.c:12120` |
| `heap_free_slots_max_ratio` | 0.65 | `RUBY_GC_HEAP_FREE_SLOTS_MAX_RATIO` | `gc.c:379`、`gc.c:431`、`gc.c:12118` |
| `malloc_limit_min/max/growth_factor` | 16 MB / 32 MB / 1.4 | `RUBY_GC_MALLOC_LIMIT`、`RUBY_GC_MALLOC_LIMIT_MAX`、`RUBY_GC_MALLOC_LIMIT_GROWTH_FACTOR` | `gc.c:383`、`gc.c:386`、`gc.c:389`、`gc.c:435–437`、`gc.c:12125–12132` |
| `oldmalloc_limit_min/max/growth_factor` | 16 MB / 128 MB / 1.2 | `RUBY_GC_OLDMALLOC_LIMIT`、`RUBY_GC_OLDMALLOC_LIMIT_MAX`、`RUBY_GC_OLDMALLOC_LIMIT_GROWTH_FACTOR` | `gc.c:393`、`gc.c:399`、`gc.c:396`、`gc.c:439–441`、`gc.c:12135–12139` |
| 运行时 `oldmalloc_increase_limit` | 启动时 16 MB | 初值 `RUBY_GC_OLDMALLOC_LIMIT`，上限 `RUBY_GC_OLDMALLOC_LIMIT_MAX` | `gc.c:3870`、`gc.c:9443–9447`、`gc.c:9463–9467` |

注意最后一行：`GC.stat[:oldmalloc_increase_bytes_limit]` 读的是运行时字段，默认启动后是
`16777216`（16 MiB），不是 128 MB。128 MB 只是它增长的上限。另外，运行时读的是
`RUBY_GC_HEAP_<i>_INIT_SLOTS`；`RUBY_GC_HEAP_INIT_SLOTS` 不是运行时变量（见第 7 节 ③ 的实测）。

### 5.3 实测

固定 workload，只改环境变量：

```ruby
# probe.rb
20.times { Array.new(50_000) { Object.new } }
p GC.stat.values_at(:minor_gc_count, :heap_allocated_pages, :heap_available_slots)
```

```text
$ ruby --disable-gems probe.rb
[23, 99, 152992]
$ RUBY_GC_HEAP_0_INIT_SLOTS=100000 ruby --disable-gems probe.rb
[9, 98, 151352]
$ RUBY_GC_HEAP_FREE_SLOTS_MIN_RATIO=0.05 RUBY_GC_HEAP_FREE_SLOTS_GOAL_RATIO=0.10 RUBY_GC_HEAP_GROWTH_FACTOR=1.1 ruby --disable-gems probe.rb
[47, 104, 161179]
$ RUBY_GC_HEAP_FREE_SLOTS_GOAL_RATIO=0.0 RUBY_GC_HEAP_GROWTH_FACTOR=3.0 ruby --disable-gems probe.rb
[7, 150, 238546]
```

三组环境变量分别改的是"初始槽位""目标空闲率/最小空闲率"和"无目标时的增长因子"，效果
各不相同：

- `RUBY_GC_HEAP_0_INIT_SLOTS=100000`：minor 从 23 降到 9，页数几乎不变（98）。它把
  初始槽位和扩容下限抬高（`min_free_slots = MAX(total_slots, init_slots) × 20%`，
  `gc.c:5934`），所以 GC 更少；但这些槽位是逐步分配页拿到的，页数不会预先占满。
- 低 `MIN_RATIO`/`GOAL_RATIO` + `GROWTH_FACTOR=1.1`：minor 涨到 47，页数并没有更省
  （96–104）。每次只允许扩 1.1 倍，GC 却翻倍，是典型的 GC 抖动。
- `GOAL_RATIO=0` + `GROWTH_FACTOR=3.0`：minor 只有 7，页数却到 150。没有目标空闲率时
  直接乘 3，GC 最少但堆最大。

重复 3 次，`minor_gc_count` 稳定在 23 / 9–10 / 47 / 7；`heap_allocated_pages` 在低增长组
会在 96 和 104 之间跳，因为 tomb heap 里的页会被复活复用（`gc.c:5941–5947`）。看这类
对比要先固定 workload、看趋势，别对单次页数太较真。

## 6. 三本账的阈值

| 账本 | 下限 | 上限 | 增长因子 | 出处 |
| --- | --- | --- | --- | --- |
| malloc | 16 MB | 32 MB | 1.4 | `gc.c:383–389` |
| oldmalloc | 16 MB | 128 MB | 1.2 | `gc.c:393–399` |

下限/上限的意思是：GC 之后如果这些内存被释放了，阈值往下收（最低到下界）；如果没释放，
阈值往上放（最高到上界）。所以**稳定的老年代可以让阈值停在 128 MB**，而抖动的工作负载会
让阈值在 16–128 MB 之间来回。

## 7. 实测

**① 短命对象只触发 minor：**

```text
10 万个 Object.new 之后：minor +12，major +0
```

**② 老年代的 malloc 内存触发 major：**

```text
big = []; 5000.times { big << ("x" * 10_000) }   # ≈50 MB，全部存活
→ minor +2，major +2
```

第二行的 major 触发者要看 `GC.latest_gc_info`：在 v3.3.8 上同样代码得到
`{:major_by=>:oldgen, :gc_by=>:newobj}`，当时 `oldmalloc_increase_bytes` 约 11 MB、低于
上限，先把 GC 升级成 major 的是老对象数量超限（`gc.c:8542`）。字符串本身在 malloc，持有
它的数组被晋升成老对象，这笔内存仍记在 oldmalloc 账上；oldmalloc 账要再涨到上限，才会
成为下一次 major 的原因。

**③ 初始化参数要按池子给：**

```text
$ RUBY_GC_HEAP_0_INIT_SLOTS=100000 ruby -e 'p GC.stat_heap(0)[:heap_allocatable_pages]'
56
$ RUBY_GC_HEAP_INIT_SLOTS=100000 ruby -e 'p GC.stat_heap(0)[:heap_allocatable_pages]'   # 旧变量
1        # ← 没变化（默认就是 1）
```

`gc.c:12042–12047` 读的是 `RUBY_GC_HEAP_<i>_INIT_SLOTS`（按 size pool）；
`GC_HEAP_INIT_SLOTS`（`gc.c:354`）只是编译期默认值，**运行时设它没用**（`gc.c:3878` 把它
抄进每个池子当默认值）。这是网上很多"设了没效果"的根源。

## 8. 自测

1. `GC.stat[:malloc_increase_bytes]` 和 `[:oldmalloc_increase_bytes]` 有什么区别？
   <details><summary>答案</summary>

   前者统计所有对象经 `malloc` 分配的载荷净增（String/Array 等超 slot 的部分），每次 GC
   后重算；后者是**自上次 major GC 以来**的 malloc 净增（minor 不清零，major 清零，
   `gc.c:9459–9460`）。分代 GC 不常扫老对象，所以需要单独一本账兜住"上次 major 之后新
   拿到、但 minor 回收不掉"的 malloc 内存；它一超限就把下一次 GC 升级成 major，而不是
   立刻自己发动一次 GC。

2. 为什么 GC 后要把空闲 slot 补到 20% 以上，而不是等到 0？
   <details><summary>答案</summary>

   因为 GC 本身需要空间工作（标记栈、临时对象），而且扩堆比 GC 贵。留 20% 的余量、GC 后把
   空闲率拉到 40%，是为了让"下一次分配"大概率不用立刻再 GC。

   </details>

3. `GC.latest_gc_info` 里 `:gc_by` 和 `:major_by` 分别回答什么问题？
   <details><summary>答案</summary>

   `:gc_by` 是入口（`:newobj` / `:malloc` / `:method` / `:capi` / `:stress`），`:major_by`
   是升级原因（`:force` / `:oldmalloc` / `:oldgen` / `:nofree` / `:shady`）。`GC.start`
   通常是 `{:gc_by=>:method, :major_by=>:force}`；由 oldmalloc 升级的 major 则是
   `{:gc_by=>:newobj, :major_by=>:oldmalloc}`。

   </details>

4. 把 `RUBY_GC_HEAP_GROWTH_FACTOR` 调大，一定能让 GC 更少、堆更小吗？
   <details><summary>答案</summary>

   不一定。`goal_ratio` 非 0 时，factor 只是公式里 `f` 的上限；实际扩多少由目标空闲率
   反解出的 `f` 决定。要让 factor 直接生效，得同时设
   `RUBY_GC_HEAP_FREE_SLOTS_GOAL_RATIO=0`。实测中 `goal=0 + factor=3.0` 是 GC 最少、
   但页数最多的一组；只改 factor 而保留默认 goal，变化会被 `f` 的上限吃掉。

   </details>

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@v3_3_8`](https://github.com/ruby/ruby/tree/v3_3_8)（CRuby 3.3.8）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `gc.c` | L354、L357、L360、L363、L373、L376、L379、L383、L386、L389、L393、L396、L399、L424、L425、L426、L427、L429、L430、L431、L574、L575、L576、L577、L579、L581、L584、L585、L586、L587、L588、L2871、L2945、L3870、L3878、L5934、L5972、L8531、L8542、L9460、L9498、L9530、L9596、L11261、L11363、L11388、L12108、L12114、L12115、L12116、L12118、L12120 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/gc.c#L354) |

<!-- source-index:end -->
