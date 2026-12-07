# 07 · 实验手册：用用户态 API 看 GC 在干什么

> 全部实验在 **CRuby v3.3.8**、Linux 6.18、i7-10700 上跑过，命令可复现。
> 代码在 [`lab/gc_lab.rb`](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-gc-notes/lab/gc_lab.rb)：
> `ruby gc_lab.rb size|trigger|aging|sweep|fragment|profiler|hotspot|stat`。

前面六篇讲机制，这一篇讲**怎么证明**。GC 是运行时行为，不改代码就没法观测，所以每个实验都
要回答三个问题：看哪个 API、对照组怎么设、结论对应哪段源码。

## 0. 观测工具一览

| API | 能看到什么 | 精度 | 对应章节 |
| --- | --- | --- | --- |
| `ObjectSpace.dump(obj)` | 单个对象的 `slot_size`、`embedded`、`flags`（old/marked/wb_protected） | 对象 | 02、04 |
| `GC.stat` | 全局计数：次数、页数、slot 数、malloc/oldmalloc 账、耗时 | 堆 | 03、06 |
| `GC.stat_heap` | 按 size pool 的页/slot（可反推每页 slot 数） | 池 | 02 |
| `GC.latest_gc_info` | **上一轮 GC 的原因**（`:major_by`） | 轮 | 03 |
| `ObjectSpace.count_objects` | 按类型（T_OBJECT/T_STRING/…）计数 | 堆 | 02 |
| `GC::Profiler` | **每次 GC** 的耗时表（Index/Use Size/Total Object/GC Time） | 轮 | 06 |
| `ObjectSpace.trace_object_allocations_*` | 存活对象的分配点（文件:行号） | 对象 | 07 |
| `GC.verify_compaction_references` | 压缩可行性 + 按类型 moved 统计（暴露 pinned） | 堆 | 06 |
| `/proc/self/status` 的 `VmRSS` | 真实驻留内存（页表、malloc 载荷都在里面） | 进程 | 05 |

**一句话原则：`GC.stat` 是"GC 自己的账"，`VmRSS` 是"操作系统的账"，两者不一致的地方才是
问题所在**（碎片、malloc 载荷、页未归还）。

> 下文的数字都是**单次运行**的记录：次数类（`minor +12`）每次会有 ±2 的抖动，页数/RSS 类会受
> 当时堆状态影响。看趋势和对照，不要背绝对值。

## 1. 布局实验

### E1 字符串多长会升档

```ruby
require 'objspace'; require 'json'
[15, 16, 55, 56, 150, 200, 201, 601, 620].each do |n|
  d = JSON.parse(ObjectSpace.dump('x' * n))
  emb = d.key?('embedded') ? 'yes' : 'no (malloc)'
  printf("len=%-4d slot_size=%-4d embedded=%s\n", n, d['slot_size'], emb)
end
```

```text
len=15   slot_size=40   embedded=yes
len=16   slot_size=80   embedded=yes
len=55   slot_size=80   embedded=yes
len=56   slot_size=160  embedded=yes
len=150  slot_size=320  embedded=yes
len=200  slot_size=320  embedded=yes
len=201  slot_size=320  embedded=yes
len=601  slot_size=640  embedded=yes
len=620  slot_size=40   embedded=no (malloc)
```

**结论**：载荷嵌入 slot 的边界在 **~610 字节**，超过就**没有 `embedded` 字段**了（载荷转 `malloc`）。所以
"一个 620 字节的字符串"在内存里是 **40 字节 slot + 620 字节 malloc**，两套账分开记（第 03 篇）。

### E2 从 `stat_heap` 反推页大小

```text
$ ruby -e 'GC.stat_heap.each { |i,h| printf("pool%d eden_slots=%d eden_pages=%d\n", i, h[:heap_eden_slots], h[:heap_eden_pages]) }'
pool0 eden_slots=16375 eden_pages=10
pool1 eden_slots=5727  eden_pages=7
```

`16375/10 ≈ 1638`，`1638 × 40 B ≈ 64 KB` —— 不用读源码就验证了 `HEAP_PAGE_ALIGN_LOG 16`。

## 2. 触发实验

### E3 短命对象只惊动 minor

```text
100 000.times { Object.new }
→ minor +12 ~ +14, major +0
```

### E4 存活大字符串把 major 的原因写在脸上

```ruby
keep = []; 6_000.times { keep << ('z' * 10_000) }   # ≈60 MB，全部存活
puts GC.latest_gc_info[:major_by]                    # => :oldmalloc
```

```text
6000 个 10 KB 存活字符串：minor +1, major +1
上一轮 major 的原因: :oldmalloc
```

**这是全篇最值得亲手跑的一次实验**：它把第 03 篇"oldmalloc 账直接强制 major"从推论变成证据。

### E5 初始化参数怎么影响 GC 次数

```bash
for n in 1000 200000; do
  RUBY_GC_HEAP_0_INIT_SLOTS=$n ruby -e '300_000.times { Object.new }
    s = GC.stat; printf("%-7s minor=%-3d pages=%-4d\n", ENV["RUBY_GC_HEAP_0_INIT_SLOTS"], s[:minor_gc_count], s[:heap_allocated_pages])'
done
```

```text
1000    minor=73  pages=25
200000  minor=2   pages=151
```

同一个程序、同一次分配量，GC 次数差 **36 倍**，代价是常驻页数从 25 涨到 151。这就是
"预分配换 GC 次数" 的量化形式，也是 Puma/Unicorn 里 `preload_app!` + 预热的理论依据。

### E6 `GC.disable` 期间到底发生了什么

```text
disable 前: live=18130  count=24
disable 中: live=218139 count=24     ← 20 万对象全堆着，GC 一次都没跑
enable+GC:  live=18127  count=25
```

适合在**短生命周期脚本**里用（如 rake task），不适合长驻服务：`count` 不变但 `live` 线性增长，
内存会被真实吃掉。

## 3. 标记与晋升实验

### E7 3 次 major 也会晋升（推翻一个常见说法）

```ruby
o = Object.new
flags = -> { JSON.parse(ObjectSpace.dump(o))['flags'] }
3.times { GC.start(full_mark: true) }
p flags.call
3.times { GC.start(full_mark: false) }
p flags.call
```

```text
3 次 major 之后:    {"wb_protected"=>true, "old"=>true, "uncollectible"=>true, "marked"=>true}
再 3 次 minor 之后: {"wb_protected"=>true, "old"=>true, "uncollectible"=>true, "marked"=>true}
```

**结论**：晋升不是"活过几次 minor"，而是"被标记过几次"。`gc_aging()`（`gc.c:7027`）在标记
路径上无条件 `RVALUE_AGE_INC`，minor 与 major 都算；只有 WB 未保护页上的对象不计年龄。

### E8 谁在分配：按行号数存活对象

```ruby
ObjectSpace.trace_object_allocations_start
keep = []
2_000.times { keep << ('x' * 50) }
def noisy(arr) = 1_000.times { arr << ('y' * 50) }
noisy(keep)
ObjectSpace.trace_object_allocations_stop
# 再按 (文件, 行号) 统计 keep 里的对象
```

```text
e8.rb:5 → 2000 个
e8.rb:6 → 1000 个
```

**坑**：这个 API 只能数到**还活着**的对象。不 `keep` 引用时，同样 2000 次分配只会数到几十个
（其余早被回收）——这也是 `memory_profiler` 之类 gem 要"暂停 GC 再统计"的原因。

## 4. 清扫与碎片实验

### E9 惰性清扫：2 M 个对象才看得出

```text
a = []; 2_000_000.times { a << Object.new }; a.clear
GC 前 free=4395
GC.start(immediate_sweep: false)  → free=24121     ← 200 万 slot 只扫回 2 万
再分配 1000 个对象                → free=23114     ← 清扫在分配路径上推进
```

小堆上这个实验看不出差别（GC 顺手就扫完了），必须撑到上千页才有"只扫一部分"的现象。

### E10 碎片与 `GC.compact`

```text
compact 前: eden=1598 free=319884 rss=129972 KB
compact 后: eden=1579 free=288744 rss=128756 KB   moved=78616
```

**注意期望管理**：这次压缩只把 RSS 降了约 1%，因为构造出的碎片是"每页仍有一半存活"。真正
收益大的场景是"少数长命对象钉在大量页里"（`eden` 会显著下降）。所以别拿"跑个 compact 看看"
当结论，要配合 `eden_pages` 与 `VmRSS` 一起读。

### E11 用 `verify_compaction_references` 数 pinned

```text
$ ruby -e 'r = GC.verify_compaction_references(expand_heap: true, toward: :empty); p r[:moved]'
{:T_OBJECT=>397, :T_CLASS=>484, ..., :T_SYMBOL=>22, :T_IMEMO=>5978, ...}
```

对比 `r[:considered]`：`T_SYMBOL`（25 个）只移动了 22 个——**3 个是 pinned**，动不了。这个 API
是测试环境里验证"C 扩展有没有把对象钉死"的最快手段。

## 5. 观测实验

### E12 每次 GC 花了多久

```ruby
GC::Profiler.enable
10.times { 50_000.times { Object.new } }
puts GC::Profiler.result
```

```text
GC 81 invokes.
Index  Invoke Time(sec)  Use Size(byte)  Total Size(byte)  Total Object  GC Time(ms)
    1           0.048          770160           1834560         45864       0.660
    2           0.049          770160           1834560         45864       0.396
    3           0.050          770160           1834560         45864       0.260
```

`GC.stat[:time]` 只能给累计值；要**看分布**（P99 停顿）必须用 Profiler 的逐次记录，或者采样
`GC.stat(:time)` 的差分。

### E13 按类型看对象数

```text
$ ruby -robjspace -e 'c=ObjectSpace.count_objects; %i[T_OBJECT T_STRING T_ARRAY T_HASH T_DATA TOTAL].each { |k| print "#{k}=#{c[k]} " }'
T_OBJECT=357 T_STRING=18490 T_ARRAY=1664 T_HASH=130 T_DATA=243 TOTAL=35504
```

"字符串比对象多 50 倍"这类直觉，只有真数一遍才有。

### E14 日常该看的 12 个键

`ruby gc_lab.rb stat` 输出（空进程）：

```text
  count                                10
  minor_gc_count                       7
  major_gc_count                       3
  heap_live_slots                      24137
  old_objects                          16421
  heap_eden_pages                      26
  heap_tomb_pages                      0
  heap_free_slots                      2352
  malloc_increase_bytes                346912
  oldmalloc_increase_bytes             347760
  remembered_wb_unprotected_objects    0
  time                                 4
  latest_gc_info: {:major_by=>:nofree, :gc_by=>:newobj}
```

## 6. 实验方法论（比实验本身重要）

1. **一定要有对照组**：E5 的两个 `INIT_SLOTS`、E7 的 major/minor、E10 的 compact 前后。
   没有对照的"跑了一下"不构成证据。
2. **量三层**：`GC.stat`（GC 的账）→ `VmRSS`（OS 的账）→ `ObjectSpace.dump`（单个对象）。
   三层对不上时，问题几乎总在" malloc 载荷"或"页碎片"。
3. **保留引用再数对象**：E8 的坑。回收掉的对象无法统计。
4. **注意版本**：E1/E14 的键与数值随版本变；3.4 起 GC 拆成 `gc/default.c`，行号漂移；
   `GC.config` 只有 3.4 才有。
5. **别用 GC 参数掩盖分配量**：E5 能换 GC 次数，但换不掉总分配字节；分配量要看
   `total_allocated_objects` 的增长速率。

## 7. 自测

1. 想证明"某个 major 是被老对象持有的 malloc 内存触发的"，用哪个 API 的组合？
   <details><summary>答案</summary>

   `GC.latest_gc_info[:major_by]` 给原因（`:oldmalloc`），`GC.stat[:oldmalloc_increase_bytes]`
   与 `_limit` 给触发时的账本，再配合 `ObjectSpace.dump` 确认持有者确实已 `old:true`。
   三者一致才算证据。

   </details>

2. 为什么 `GC.compact` 之后 `heap_free_slots` 反而**变小**了？
   <details><summary>答案</summary>

   压缩把存活对象搬到页的一端、把空出来的页整页回收（eden 减少），所以"可用 slot"里有一大块
   变成了"已经不存在的页"。`heap_free_slots` 只统计仍属于堆的空 slot，页被还给 OS 后这部分
   就不再计入——对比 `heap_eden_pages` 与 RSS 才不会误读。

   </details>

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@v3_3_8`](https://github.com/ruby/ruby/tree/v3_3_8)（CRuby 3.3.8）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `gc.c` | L7027 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/gc.c#L7027) |

<!-- source-index:end -->
