# 02 · 一个对象占多少：RVALUE、slot、页与 size pool

> 对照 CRuby **v3.3.8**。相关行号：`gc.c:803`（objspace）、`gc.c:959–1102`（页与 bitmap）、
> `gc.c:1923`（size pool 初始化）、`internal/gc.h:186–190`（`SIZE_POOL_COUNT`）。

读 GC 之前必须先回答一个朴素的问题：**堆里的"一个对象"具体是什么？** CRuby 的答案是
"一个 40 字节的 slot"，而所有 GC 的记账单位（标记位、年龄位、freelist、页）都建立在这个
固定大小的 slot 上。

## 1. `RVALUE`：40 字节的通用容器

CRuby 的对象不是每个类型一个 `malloc`，而是统一塞进 `RVALUE`：

```c
/* gc.c 内，字段是 union，省略大部分成员 */
struct RVALUE {
    union {
        struct {
            struct RBasic basic;   /* flags(VALUE) + klass(VALUE) = 16 字节 */
            union { ... } as;      /* 各类型自己的载荷 */
        };
        struct RBasic basic;
        ...
    } as;
    /* RVALUE_OVERHEAD：按需追加到 slot 末尾（GC_DEBUG 时才占空间） */
} RVALUE;
```

于是：

- `BASE_SLOT_SIZE == sizeof(RVALUE)`（`gc.c:964`）= **40 字节**（64 位机器）；
- 前 16 字节是所有对象共享的头：`flags`（立即值/冻结/标记等）与 `klass`；
- 对象越小越好，`Object.new` 的 `memsize` 就正好是 40（下面实测）。

## 2. 五个 size pool：装不下就升档

一个 slot 只能放得下 40 字节的对象。字符串、数组这类载荷可变的类型怎么办？CRuby 的做法是
**按尺寸分池子**，池子的 slot 大小是 40 的 2 的幂：

```c
/* gc.c:1923 */
size_pool->slot_size = (1 << i) * BASE_SLOT_SIZE;   /* i = 0..4 */
```

| size pool | slot 大小 | 每页 slot 数（64 KB 页） | 典型对象 |
| --- | --- | --- | --- |
| 0 | 40 B | 1638 | `Object`、`Class`、小型 Hash 头 |
| 1 | 80 B | 819 | 带一两个 ivar 的对象、小字符串 |
| 2 | 160 B | 409 | 中等对象 |
| 3 | 320 B | 204 | 数组/字符串的嵌入式载荷 |
| 4 | 640 B | 102 | 更大一点的嵌入式载荷 |

`SIZE_POOL_COUNT` 是 **5**（`internal/gc.h:186–190`），写死在编译期。超过 640 字节的载荷
不再进 slot，而是走 `malloc`——这也解释了为什么 `GC.stat` 里除了 slot 账还有 **malloc 账**。

## 3. 页：64 KB，每页自带 7 组 bitmap

```c
/* gc.c:959–961 */
#define HEAP_PAGE_ALIGN_LOG 16          /* 1 << 16 = 64 KB */
```

GC 不逐对象记账，而是**逐页**记账。页的元数据与 bitmap 一起构成 `struct heap_page`
（`gc.c:1044` 起）：

| 字段/bitmap | 作用 |
| --- | --- |
| `slot_size` / `total_slots` / `free_slots` | 这一页的容量与当前空闲数 |
| `freelist` | 侵入式空闲链表，节点就写在 slot 自己的内存里 |
| `flags.before_sweep` | 这页还没扫（惰性清扫的状态位） |
| `flags.in_tomb` | 页已空，挂在 tomb 链表上等着还给 OS |
| `mark_bits` / `marking_bits` | 标记状态（黑 / 灰），每个对象 1 bit |
| `uncollectible_bits` | 不可回收对象（如被 C 扩展持有、正在标记中） |
| `remembered_bits` | **写屏障**记下的"老对象里有新引用"（第 04 篇） |
| `wb_unprotected_bits` | 不支持写屏障的类型（第 04 篇） |
| `pinned_bits` | 压缩时不能移动的槽（第 06 篇） |
| `age_bits` | 每个对象 2 bit 的年龄（`RVALUE_AGE_BIT_COUNT`，`gc.c:1024`） |

"逐页 + bitmap"这个设计是 CRuby GC 便宜的根本原因：标记一个对象只是置一个位，清扫一页是
按位遍历一次，不需要到处维护链表指针。

## 4. freelist：空闲 slot 自己就是链表节点

分配一条空闲 slot 不需要额外内存：

```c
/* gc.c:2040，简化 */
static void
heap_page_add_freeobj(rb_objspace_t *objspace, struct heap_page *page, VALUE obj)
{
    /* 把 obj 写回页里，并把它链到 page->freelist 头部 */
    *(VALUE *)obj = (VALUE)page->freelist;
    page->freelist = (RVALUE *)obj;
    page->free_slots++;
}
```

所以 `free` 一个对象是 O(1) 的"塞回链表头"，分配是 O(1) 的"摘链表头"。真正贵的是
**找出哪些对象可以 free**——那才是标记要干的事。

## 5. 全局视角：`rb_objspace_t`

整个堆的元数据在 `gc.c:803` 的 `rb_objspace_t` 里，读源码时按这几组看：

```c
/* gc.c:803 起，节选 */
typedef struct rb_objspace {
    rb_size_pool_t size_pools[SIZE_POOL_COUNT];   /* 5 个池子，各自有 eden/tomb 页表 */
    struct {
        size_t size_pool_init_slots[SIZE_POOL_COUNT];
        double growth_factor;
        ...
    } gc_params;                                  /* 第 03 篇的调参表 */
    struct {
        /* 计数：minor/major 次数、marking/sweeping 时间等 → GC.stat */
    } profile;
    struct {
        /* RGenGC 状态：旧对象标记位、remembered 上限、是否在增量标记中 */
    } rgengc;
    size_t heap_allocatable_pages;                 /* 内核愿意再给多少页 */
} rb_objspace;
```

`GC.stat` 里那些 `heap_*` 键，就是这里几个计数器的直接投影——所以调 GC 之前先读
`gc.c:803–900` 这一段，比读任何博客都快。

## 6. 实测

```text
$ ruby -robjspace -e 'o = Object.new; puts ObjectSpace.dump(o)'
{"address":"0x7fe8234b9ca0", "type":"OBJECT", "shape_id":5, "slot_size":40,
 "class":"0x7fe823c4fd20", "embedded":true, "ivars":0, "memsize":40,
 "flags":{"wb_protected":true}}
```

三个字段直接对应本篇：

- `slot_size: 40` —— 落在 size pool 0；
- `memsize: 40` —— 这只对象只花了一个 slot；
- `embedded: true` —— 没有额外的 malloc 载荷（字符串/数组才可能 `false`）。

再看 size pool 的真实分布（空进程，什么都没干）：

```text
$ ruby -e 'GC.stat_heap.each { |i,h| printf("pool%d slot=%3dB eden_pages=%d eden_slots=%d\n", i, h[:slot_size], h[:heap_eden_pages], h[:heap_eden_slots]) }'
pool0 slot= 40B eden_pages=10 eden_slots=16375
pool1 slot= 80B eden_pages= 7 eden_slots=5727
pool2 slot=160B eden_pages= 6 eden_slots=2452
pool3 slot=320B eden_pages= 1 eden_slots=204
pool4 slot=640B eden_pages= 1 eden_slots=102
```

`eden_slots / eden_pages` 正好是上一节表里的每页 slot 数（1638 / 819 / 409 / 204 / 102），
可以用它来反推页大小 —— 16375/10 ≈ 1638，`1638 × 40B ≈ 64 KB`，对上了。

连空进程的 5 个池子都有页，因为 Ruby 自己在启动时就分配了各种尺寸的对象。再塞一批
200–400 字节的字符串，pool3/pool4 立刻涨起来（本机从 1 页涨到 10/13 页）：

```text
$ ruby -e 'a = (1..5000).map { |i| "x" * (i % 400) }; GC.stat_heap.each { |i,h| printf("pool%d eden_pages=%d\n", i, h[:heap_eden_pages]) }'
pool0 eden_pages=12
pool1 eden_pages=7
pool2 eden_pages=6
pool3 eden_pages=10
pool4 eden_pages=13
```

所以"Ruby 内存涨了"必须先问一句：**涨在哪个池子？** 40 字节的池子是对象数量问题，
320/640 的池子是字符串/数组载荷问题，两者调优手段完全不同。

## 7. 自测

1. 为什么 CRuby 不按对象实际大小分配，而要分成 5 个固定尺寸的池子？
   <details><summary>答案</summary>

   固定尺寸才能用 freelist 做 O(1) 分配/释放，并让"页 + bitmap"的记账方式成立；变长分配会导致
   外部碎片与更复杂的空闲管理。代价是**内部碎片**：一个 41 字节的对象要占 80 字节的 slot。

   </details>

2. `GC.stat[:heap_free_slots]` 很大，是否说明内存能还回去？
   <details><summary>答案</summary>

   不一定。空闲 slot 散落在一个个 eden 页里，只有当**整页**都空时才会进 tomb 并还给 OS。碎片化的
   空闲 slot 依然占着 RSS——这正是 3.3 引入 `GC.compact` 要解决的问题（第 06 篇）。

   </details>
