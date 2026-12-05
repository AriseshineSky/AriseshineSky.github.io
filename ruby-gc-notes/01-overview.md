# 01 · GC 的坐标系：CRuby 选了哪几条路

> 对照 **CRuby v3.3.8**（`gc.c` 14470 行，行号以该 tag 为准）。3.4 起 GC 被拆成
> `gc/default.c` + `gc/gc.c`（MMTk 可插拔），本篇末尾说明差异。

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

## 3. 对象的生命周期

```text
newobj_of()  ──分配 slot──▶  young (age 0)
      │                        │  minor GC：从根 + remembered set 标记
      │                        │  存活 → age +1
      │                        ▼
      │                     age 1, 2 …（仍是 young）
      │                        │  再活过一次 minor GC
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

## 4. 三个记账口径

CRuby 用三本账决定"什么时候该 GC"，这三个数字在 `GC.stat` 里都能看到：

| 账本 | 记什么 | 默认阈值 | stat 键 |
| --- | --- | --- | --- |
| slot 账 | 页里还有多少空 slot | 空闲比例 < 20% 就扩堆 | `heap_free_slots`、`heap_allocated_pages` |
| malloc 账 | C `malloc` 出来的内存增量 | 16–32 MB | `malloc_increase_bytes` |
| oldmalloc 账 | **老对象**间接持有的 malloc 内存增量 | 16–128 MB | `oldmalloc_increase_bytes` |

第三本是分代 GC 的关键：老对象不常被扫描，它们新指向的 malloc 内存如果不受监控，
就会无限增长。所以 `oldmalloc_increase_bytes` 一超限，直接触发 **major GC**——
这也是"为什么我的服务跑一阵子会突然一次长停顿"的常见答案（第 03 篇有实测）。

## 5. 版本差异：3.3 与 3.4

| | v3.3.8 | v3.4 |
| --- | --- | --- |
| 代码组织 | 单文件 `gc.c` | `gc.c`（通用）+ `gc/default.c`（默认实现）+ `gc/gc.c`（MMTk 桥） |
| GC 实现可插拔 | 否 | 是（`--with-modular-gc`，实验性） |
| `GC.config` | 无 | 有（如 `rgengc_allow_full_mark`） |
| 本篇适用 | ✅ 行号基准 | 概念相同，行号会漂移 |

## 6. 自测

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
