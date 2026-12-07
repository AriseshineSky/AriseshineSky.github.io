---
title: "CRuby GC 全景：从 RVALUE 到 major GC"
date: 2026-12-05 16:00:00 -0600
categories: [ruby, gc]
tags: [ruby, cruby, gc, rgencg, memory, write-barrier, compactor]
description: >-
  以 CRuby v3.3.8 的 gc.c 为基准，把 Ruby 的垃圾回收读通：一个对象为什么占 40 字节、
  GC 由哪四条线触发（以及为什么 major 会突袭）、写屏障怎么保证分代不漏标、惰性清扫为什么
  不降 RSS。全部配本机实测：minor 0.70 ms vs major 6.20 ms、50 MB 存活字符串触发 2 次 major。
---

> 源码对照 **CRuby v3.3.8**（`gc.c` 14470 行，行号以该 tag 为准）。3.4 起 GC 拆成
> `gc/default.c` + `gc/gc.c` 并支持 MMTk，概念不变。完整六章在专栏
> [CRuby GC 源码研究](/learning/ruby-gc/)。

"Ruby 的 GC 是停顿的"这句话信息量约等于零。有用的问法是三个：**一次扫描要碰多少对象**、
**什么时候会强制全扫**、**停顿花在标记还是清扫上**。这篇按这三个问题组织。

先把结论放前面：

1. **一个对象 = 一个 40 字节的 slot**，装不下就按 40/80/160/320/640 升档（size pool）；
   超过 640 B 的载荷走 `malloc`，于是 GC 有两本账。
2. **GC 有四条触发线**，其中两条（oldmalloc 账、未保护对象）会**直接强制 major GC**——
   这是"服务跑几小时突然一次长停顿"最常见的原因。
3. **minor 与 major 的差别只是"看不看老对象"**，实测 218k 存活对象上差 **9 倍**（0.70 vs 6.20 ms）。
4. **分代的正确性靠写屏障**：老对象指向新对象时必须能让 GC 看见，否则新对象会被误回收。
5. **清扫是惰性的**：GC 完 `heap_free_slots` 才会慢慢涨，RSS 更晚；碎片要靠 `GC.compact`。

## 1. 一个对象占多少

CRuby 不用"每个对象一次 malloc"，而是把对象塞进固定大小的槽位。`BASE_SLOT_SIZE = sizeof(RVALUE)`
= 40 字节（64 位），再按 2 的幂分出五个尺寸池（`gc.c:1923`）：

| size pool | slot | 每页 slot 数 | 典型内容 |
| --- | --- | --- | --- |
| 0 | 40 B | 1638 | `Object`、`Class`、小 Hash 头 |
| 1 | 80 B | 819 | 带一两个 ivar 的对象 |
| 2 | 160 B | 409 | 中等对象 |
| 3 | 320 B | 204 | 嵌入式数组/字符串载荷 |
| 4 | 640 B | 102 | 更大的嵌入式载荷 |

页是 64 KB（`HEAP_PAGE_ALIGN_LOG 16`，`gc.c:959`），页头之后是 7 组 bitmap：标记（灰/黑）、
不可回收、**remembered**、WB 未保护、pinned、年龄（每对象 2 bit）。**GC 的记账单位是页，不是对象**
——标记一个对象只是置一位，清扫一页是按位遍历一次，这是 CRuby GC 便宜的根本原因。

实测（`ObjectSpace.dump`）：

```text
$ ruby -robjspace -e 'o=Object.new; puts ObjectSpace.dump(o)'
{"type":"OBJECT", "slot_size":40, "memsize":40, "embedded":true,
 "flags":{"wb_protected":true}}
```

`slot_size:40` 落在 pool 0，`embedded:true` 表示没有额外 malloc 载荷。

## 2. 分配路径与四条触发线

```text
newobj_of()      gc.c:2945   挑池子、算 slot 大小
newobj_alloc()   gc.c:2796   从 freelist 摘一个 slot
heap_prepare()   gc.c:2505   没 slot：先判断要不要 GC，再考虑扩堆
heap_add_pages() gc.c:2387   真的向 OS 要 64 KB 页
```

顺序很关键：**先 GC，再扩堆**。所以"堆在涨"往往说明 GC 已经尽力了。四条触发线：

| 触发线 | 判据 | 级别 |
| --- | --- | --- |
| slot 不足 | 空闲 < `MAX(total, init) × 20%`（`gc.c:5934`） | minor/major |
| malloc 账 | `malloc_increase_bytes` 超 16–32 MB | minor/major |
| **oldmalloc 账** | 老对象新拿的 malloc 内存超 16–128 MB | **强制 major** |
| **未保护对象** | 不支持写屏障的对象数 > 老对象数 1%（`gc.c:8531`） | **强制 major** |

扩堆不是翻倍，而是按"留 40% 空闲"反推页数（`gc.c:2421` 用 `goal_ratio`）：空闲低于 20% 收集、
目标 40%、超过 65% 可以还页（`gc.c:372–379`）。

**实测两条线都复现了：**

```text
10 万个短命 Object.new：minor +12，major +0
5000 个 10 KB 字符串且全部存活（≈50 MB）：minor +2，major +2   ← oldmalloc 顶爆
```

注意第二行：垃圾是"活的字符串"，但因为持有它们的数组被晋升成老对象，这笔内存记在
**oldmalloc** 上，于是直接拉了一次全堆回收。

## 3. 标记：bitmap + 增量 + 写屏障

三色在 CRuby 里就是页上的两组位：灰 = `marking_bits`，黑 = `mark_bits`（`gc.c:6966` 的
`gc_mark_set` 负责置位并告诉调用方"是否第一次"）。主循环 `gc_mark_ptr → gc_mark_children`
（`gc.c:7054`、`7329`）按类型分派扫孩子，`T_DATA` 走 C 扩展的 `dmark`。

标记被拆成四段以便打断（`gc.c:8316/8820/8845/8443`）：`gc_marks_start` 准备、`gc_marks`
尽量多做、`gc_marks_continue` 在分配路径上补一步、`gc_marks_finish` 收尾（finalizer、weakref）。

**增量带来的问题**：标记进行中用户代码还在改引用图。经典漏标场景：

```ruby
@cache[key] = Object.new    # 老对象（已扫过）突然指向新生对象
```

CRuby 用两次保险解决：把老对象重新涂灰（增量期），以及**置该页的 remembered bit**——minor GC
时把这些"脏页"里的老对象当根再扫一遍。这就是 `RB_OBJ_WRITE` 宏背后 `rb_gc_writebarrier`
（`gc.c:9105`）在做的事。

**"受限"在哪**：写屏障不能白付，只有声明了 `RUBY_FL_WB_PROTECTED` 的类型才享受分代优化
（`gc.c:3155`）。C 扩展的 `T_DATA` 如果没声明 `RUBY_TYPED_WB_PROTECTED`，就进
`uncollectible_wb_unprotected_objects` 列表，**每次 minor GC 都要全量标记它们**，一旦超过
老对象的 1% 就强制 major。所以：

```text
$ ruby -e 'p GC.stat.slice(:remembered_wb_unprotected_objects, :remembered_wb_unprotected_objects_limit)'
{:remembered_wb_unprotected_objects=>0, :remembered_wb_unprotected_objects_limit=>90}
```

这两个数逼近时，先去查 C 扩展，而不是调 GC 参数。

## 4. 清扫与分代：9 倍差距从哪来

`gc_sweep`（`gc.c:6246`）不保证扫完：它把页挂进队列，真正清扫发生在后续分配
（`is_lazy_sweeping`，`gc.c:1315`；页上有 `before_sweep` 位）。所以：

- GC 之后 `heap_free_slots` 不会立刻涨；
- RSS 更晚才降，且**只有在整页都空时**才会进 tomb 还回 OS。

分代把"扫多少"直接砍掉一个数量级。每对象 2 bit 的年龄位（`gc.c:1024`），第 3 次存活就晋升
（`RVALUE_OLD_AGE = 3`，`gc.c:1104`），此后的 minor GC 只通过 remembered set 碰它。

本机实测（218 058 个存活对象、146 页）：

| | 20 次总耗时 | 平均 |
| --- | --- | --- |
| minor（`GC.start(full_mark: false)`） | 14 ms | **0.70 ms** |
| major（`GC.start(full_mark: true)`） | 124 ms | **6.20 ms** |

对象状态可以用 `ObjectSpace.dump` 直接看晋升：

```text
刚创建:       {"flags":{"wb_protected":true}}
1 次 GC 后:   {"flags":{"wb_protected":true}}
3-4 次 GC 后: {"flags":{"wb_protected":true,"old":true,"uncollectible":true,"marked":true}}
```

## 5. 压缩：碎片才是不降 RSS 的原因

`heap_free_slots` 很大但 `heap_eden_pages` 不降、RSS 不动，就是碎片。CRuby 默认**不移动对象**，
需要显式压缩：

```ruby
GC.compact                  # 立即压一次
GC.auto_compact = true      # major GC 顺手压
```

代价和"搬了多少对象"成正比：

```text
{:compact_count=>1, :total_moved_objects=>2257, :read_barrier_faults=>0}
100 次手动 major ≈ 63 ms（小堆）
```

所以压缩适合**启动完成后不再频繁分配的长驻进程**（Puma worker preload 之后），不适合高分配率循环。

## 6. `GC.stat` 怎么读

31 个键里日常只看这几组：

| 想知道 | 看 |
| --- | --- |
| GC 是不是变频繁 | `count`、`minor_gc_count`、`major_gc_count` |
| 老年代压力 | `old_objects`、`major_gc_count` 占比 |
| 碎片还是泄漏 | `heap_eden_pages`（不降=碎片）、`heap_tomb_pages` |
| 下一次 major 的原因 | `oldmalloc_increase_bytes` vs `_limit`、`remembered_wb_unprotected_objects` |
| 停顿花在哪 | `time`、`marking_time`、`sweeping_time` |
| 压缩有没有收益 | `total_moved_objects`、`read_barrier_faults` |

线上排查第一步永远是 `GC.latest_gc_info[:major_by]`——它直接说是 `:oldmalloc`、`:malloc`、
`:newobj`、`:force` 还是 `:nofree`。

## 7. 四个最容易踩的坑

1. **设 `RUBY_GC_HEAP_INIT_SLOTS` 没效果**：3.x 读的是按池子的 `RUBY_GC_HEAP_<i>_INIT_SLOTS`
   （`gc.c:12042`），不带索引的只是编译期默认值。
2. **以为增量标记消除了停顿**：标记能打断，`gc_marks_finish` 与清扫仍在 STW 里做；CRuby 3.3
   没有并发标记。
3. **以为 `GC.start(full_mark: false)` 是免费的**：minor 也要从根出发，根多（大栈、大全局表）时
   照样贵。
4. **在 3.3 上用 `GC.config`**：那是 3.4 的 API，3.3 直接 `NoMethodError`。

## 8. 读源码的顺序建议

想自己读 `gc.c` 的话，按这个顺序最省力（每步都有本篇对应章节）：

```text
803   typedef struct rb_objspace    ← 全局账本
353   默认参数                     ← 调参的地图
959   HEAP_PAGE_ALIGN / slot 定级   ← 内存布局
2040  heap_page_add_freeobj         ← freelist 就地复用
2505  heap_prepare                  ← 触发点在哪
6246  gc_sweep                      ← 惰性清扫
6966  gc_mark_set                   ← 三色的位图实现
8316  gc_marks_start                ← 增量标记的入口
9105  rb_gc_writebarrier            ← 分代的正确性
11119 gc_compact                    ← 可选的移动
```

## 9. 自己验证：三个一分钟实验

读完不跑一遍，这些数字就只是别人的数字。三个最小实验（完整 14 个在专栏第 07 篇）：

```ruby
# ① major 是被谁触发的
keep = []; 6000.times { keep << ('z' * 10_000) }
p GC.latest_gc_info[:major_by]        # => :oldmalloc

# ② 晋升到底由什么推动（3 次 major 也会晋升）
require 'objspace'; require 'json'
o = Object.new
3.times { GC.start(full_mark: true) }
p JSON.parse(ObjectSpace.dump(o))['flags']   # => {"old"=>true, ...}

# ③ 参数量化：GC 次数差 36 倍
#    RUBY_GC_HEAP_0_INIT_SLOTS=1000   → minor 73
#    RUBY_GC_HEAP_0_INIT_SLOTS=200000 → minor 2（页数 25 → 151）
```

可执行版：`ruby ruby-gc-notes/lab/gc_lab.rb size|trigger|aging|sweep|fragment|profiler|hotspot|stat`
（源码在 [仓库](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/ruby-gc-notes/lab)）。

## 10. 相关

- 专栏：[CRuby GC 源码研究](/learning/ruby-gc/)（六章源码笔记 + 一章实验手册 + `gc_lab.rb`）
- 内存分配器一侧：[malloc 如何管理内存](/posts/malloc-memory-management-glibc/) ·
  [jemalloc 内存管理全景](/posts/jemalloc-internals-overview/)
- Ruby 运行时：[CRuby 的 8 个关键机制](/posts/cruby-eight-mechanisms/) ·
  [是怎么跑起来的](/posts/cruby-runtime-pipeline/) · [类是怎么构建的](/posts/cruby-class-building/)
