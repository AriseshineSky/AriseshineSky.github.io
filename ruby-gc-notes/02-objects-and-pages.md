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

## 5. 从 VALUE 到 slot：一次解引用要走几步

`VALUE` 就是 slot 的地址——**前提是它不是立即值**。`FIXNUM`、`FLONUM`、`nil`、`true`、
`false`、静态 Symbol 都没有 slot，判断宏是 `RB_SPECIAL_CONST_P`
（`include/ruby/internal/special_consts.h:327`）；只有返回 false 的才是堆对象，才能做下面
这套指针运算。

从"一个裸指针"走到"这个对象的标记位"只有三步，全是位运算：

```c
/* gc.c:1078-1080 */
#define GET_PAGE_BODY(x)   ((struct heap_page_body *)((bits_t)(x) & ~(HEAP_PAGE_ALIGN_MASK)))
#define GET_PAGE_HEADER(x) (&GET_PAGE_BODY(x)->header)
#define GET_HEAP_PAGE(x)   (GET_PAGE_HEADER(x)->page)
```

1. **向下对齐到 64 KB 页首**。`HEAP_PAGE_ALIGN_MASK` 就是 `0xFFFF`（`gc.c:969`），页大小
   `1 << 16`（`HEAP_PAGE_ALIGN_LOG`，`gc.c:961`）。因为页体本身按 64 KB 对齐
   （`heap_page_body_allocate` 结尾的 `GC_ASSERT((uintptr_t)page_body % HEAP_PAGE_ALIGN == 0)`），
   地址低 16 位恰好就是页内偏移。**一条 `and` 就够，不需要查任何表。**
2. **取页头**。页体第一个字段是 `struct heap_page_header`，里面只有一个
   `struct heap_page *page`（`gc.c:728`），所以 `&body->header` 与页体首地址同值，这一步
   是零成本偏移。
3. **取元数据指针**。`body->header.page` 指向 `struct heap_page`。注意这个结构**不在页里**：
   `heap_page_allocate` 是 `page = calloc1(sizeof(struct heap_page))`（`gc.c:2242`）单独分配
   的，页体里只有 header + RVALUE 数组。所以"从对象找 GC 元数据"是一次指针解引用，不是
   区间树或哈希查找。

拿到 page 之后才知道 `slot_size`、`freelist`、`mark_bits`。

### 5.1 页内偏移 → bitmap 下标

标记状态不在对象头里，而在 page 的 bitmap 里：`mark_bits` 记"已标记（黑）"，`marking_bits` 记
"增量标记中（灰）"，两者都是 `bits_t [26]`（`gc.c:1051`）。定位某个 slot 的位用同一套下标算法
（`gc.c:1082-1088`）：

```c
#define NUM_IN_PAGE(p)   (((bits_t)(p) & HEAP_PAGE_ALIGN_MASK) / BASE_SLOT_SIZE)
#define BITMAP_INDEX(p)  (NUM_IN_PAGE(p) / BITS_BITLENGTH)
#define BITMAP_OFFSET(p) (NUM_IN_PAGE(p) & (BITS_BITLENGTH-1))
#define BITMAP_BIT(p)    ((bits_t)1 << BITMAP_OFFSET(p))
#define MARKED_IN_BITMAP(bits, p) ((bits)[BITMAP_INDEX(p)] & BITMAP_BIT(p))
```

三个容易看错的地方：

- 除的是 `BASE_SLOT_SIZE`（40，`gc.c:964`），**不是** `page->slot_size`；
- `BITS_BITLENGTH` 是 64，`bits_t` 就是 `uintptr_t`（`gc.c:721-724`）；
- `HEAP_PAGE_BITMAP_LIMIT` = `ceil(65536/40/64)` = 26 个 word（`gc.c:972`），一套 bitmap
  覆盖 1638 个"40 字节单元"。

为什么大池子能共用这套下标？因为 640 = 16 × 40、320 = 8 × 40、160 = 4 × 40、80 = 2 × 40，
slot 间距永远是 40 的倍数，同一页里的对象不会撞到同一个 bit，只是 bit 图变稀疏。
`heap_page_allocate` 为此专门保证 `NUM_IN_PAGE(start) * BASE_SLOT_SIZE % stride == 0`
（`gc.c:2264`），`page->start` 在 `gc.c:2311` 落定。

代价：pool4 的一页只有 102 个对象，却照样背着 26 word × 7 张图（mark / uncollectible /
marking / remembered / wb_unprotected / pinned，外加每对象 2 bit 的 age，`gc.c:1057`），
合计约 1.6 KB 元数据/页。

### 5.2 一张图：40 字节槽位与 bitmap 位

以本机实测的一页为例（`Object.new`，pool0）：

```text
obj  = 0x7f446ca3b378
page = obj & ~0xFFFF = 0x7f446ca30000    ; 页首（该页 slot 0 在 +24）
off  = 0x0000b378 = 45944                ; 页内偏移
NUM_IN_PAGE  = 45944 / 40 = 1148         ; 整数除法
BITMAP_INDEX = 1148 / 64 = 17
BITMAP_OFFSET = 1148 & 63 = 60
→ page->mark_bits[17] 的 bit 60
```

页内布局与 bit 的对应（假设页首地址 ≡ 16 mod 40，于是 slot 0 落在 +24）：

```text
偏移      内容                         NUM_IN_PAGE   bitmap 位
0x0000  +---------------------------+
        | header.page    (8 B)      |      --          --
0x0008  | 对齐填充       (16 B)     |      --          --
0x0018  | slot 0  RVALUE  (40 B)    |       0        w0.bit0
0x0040  | slot 1                    |       1        w0.bit1
0x0068  | slot 2                    |       2        w0.bit2
  ...   | ...                       |     ...          ...
0x09F0  | slot 63                   |      63        w0.bit63
0x0A18  | slot 64                   |      64        w1.bit0
        +---------------------------+
```

一个 `bits_t` word 装 64 个 slot，下标就是 `NUM_IN_PAGE & 63`：

```text
mark_bits[0]   bit63 ................................ bit2 bit1 bit0
               slot63 ............................... slot2 slot1 slot0
mark_bits[1]   bit0  bit1  ...
               slot64 slot65 ...
```

slot 0 的页内偏移不是常量：`start` 先跳过 8 字节页头，再向上对齐到 40（`gc.c:2249-2264`）。
所以 pool0 里见过 +8、+24、+40 三种起点，取决于页首地址 mod 40；大池子在
`NUM_IN_PAGE(start) == 1` 时还要再加 `slot_size - 40`，把 bit 起点推到与 slot 大小对齐的位置。

读一个标记位，总共两次内存读（页头里的 page 指针、page 里的 word）加一次移位与测试。
这才是"标记一个对象很便宜"的真正原因：**对象本身的内存完全不用碰**，标记只写 bitmap，
清扫才按位走一遍页。对应宏是 `GET_HEAP_MARKING_BITS(x)`（`gc.c:1097`）与
`RVALUE_PAGE_MARKING(page, obj)`（`gc.c:1607`）。

## 6. 大对象不在 slot 里：载荷走 malloc

`RVALUE` 只有 40 字节，而 `struct RString` 正好把它填满：16 B `RBasic` + 8 B `len`
+ 8 B `as.heap.ptr` + 8 B `as.heap.aux.capa`。所以**一个 10 KB 的字符串，对象头也只占一个
slot**；字符内容要么嵌进 slot 尾部，要么另外 `malloc`：

```c
/* string.c:864-887，节选 */
static VALUE
str_new0(VALUE klass, const char *ptr, long len, int termlen)
{
    if (STR_EMBEDDABLE_P(len, termlen)) {
        str = str_alloc_embed(klass, len + termlen);
    }
    else {
        str = str_alloc_heap(klass);
        RSTRING(str)->as.heap.aux.capa = len;
        RSTRING(str)->as.heap.ptr =
            rb_xmalloc_mul_add_mul(sizeof(char), len, sizeof(char), termlen);
    }
    /* ... */
}
```

### 6.1 嵌入阈值：615 字节

先纠正一个常见引用：**3.3 的源码里根本搜不到 `RSTRING_EMBED_LEN_MAX` 这个宏**（全树 grep 无
命中）；现在只剩历史常量 `RBIMPL_RVALUE_EMBED_LEN_MAX = 3`
（`include/ruby/internal/core/rbasic.h:43`），真正的阈值是运行期按 slot 大小算出来的：

```c
/* string.c:194：这个 slot 还能装多少字节载荷 */
static inline long
str_embed_capa(VALUE str)
{
    return rb_gc_obj_slot_size(str) - offsetof(struct RString, as.embed.ary);
}

/* string.c:206 与 string.c:230 */
static inline size_t rb_str_embed_size(long capa) { return offsetof(struct RString, as.embed.ary) + capa; }

static inline bool
STR_EMBEDDABLE_P(long len, long termlen)
{
    return rb_gc_size_allocatable_p(rb_str_embed_size(len + termlen));
}
```

`offsetof(struct RString, as.embed.ary)` = 16 + 8 = **24**；`rb_gc_size_allocatable_p`
只问"这个尺寸塞得进最大的池子吗"，即 `<= 640`（`gc.c:2677`，`size_pool_slot_size(4)` 见
`gc.c:2654`）。对 UTF-8/ASCII（`termlen = 1`）就是：

```text
24 + len + 1 <= 640   →   len <= 615
```

| 落在哪个 slot | 可嵌载荷 | ASCII 最大长度 |
| --- | --- | --- |
| 40 B | 16 B | 15 |
| 80 B | 56 B | 55 |
| 160 B | 136 B | 135 |
| 320 B | 296 B | 295 |
| 640 B | 616 B | 615 |
| 超过 615 → malloc | — | 对象退回 40 B slot |

实测边界（`ObjectSpace.dump`，本机 3.3.8）：

```text
len=15  slot_size=40   embedded=true   memsize=40
len=16  slot_size=80   embedded=true   memsize=80
len=55  slot_size=80   embedded=true   memsize=80
len=56  slot_size=160  embedded=true   memsize=160
len=135 slot_size=160  embedded=true   memsize=160
len=136 slot_size=320  embedded=true   memsize=320
len=295 slot_size=320  embedded=true   memsize=320
len=296 slot_size=640  embedded=true   memsize=640
len=615 slot_size=640  embedded=true   memsize=640
len=616 slot_size=40   （无 embedded 键）  memsize=657
```

最后一行是本篇重点：**616 字节的字符串反而落在最小的 40 字节池**，因为字符体已经不在 slot
里了；`657 = 40（slot）+ 616（字符）+ 1（NUL）`。数组同理，嵌入上限是 3 个元素
（`RBIMPL_EMBED_LEN_MAX_OF(VALUE)`，`include/ruby/internal/core/rbasic.h:45-46` 由
`RBIMPL_RVALUE_EMBED_LEN_MAX` 算出）：`[1,2,3]` 只占 40 B，第 4 个元素就要求 80 B 的 slot
或外挂缓冲区。

### 6.2 slot 40 B，memsize 8040

```text
$ ruby -robjspace -e 'a = Array.new(1000, 1); p ObjectSpace.memsize_of(a); puts ObjectSpace.dump(a)'
8040
{"address":"0x7fb3c057c260", "type":"ARRAY", "shape_id":0, "slot_size":40,
 "class":"0x7fb3db9f1370", "length":1000, "memsize":8040,
 "flags":{"wb_protected":true}}
```

8000 = `1000 × sizeof(VALUE)`，来自 `rb_ary_memsize`（`array.c:883`：只有 `ARY_OWNS_HEAP_P`
才返回 `ARY_CAPA * sizeof(VALUE)`）。`memsize_of` 的算法就是"类型私有载荷 + 一个 slot"：

```c
/* gc.c:5028 起，节选 */
size_t size = 0;
/* ... */
case T_STRING:  size += rb_str_memsize(obj); break;   /* gc.c:5079 */
case T_ARRAY:   size += rb_ary_memsize(obj); break;   /* gc.c:5082 */
/* ... */
return size + rb_gc_obj_slot_size(obj);               /* gc.c:5149 */
```

字符串的堆载荷口径在 `rb_str_memsize`（`string.c:1569`）：只有"非嵌入、非共享、非 nofree"
才算 `capa + termlen`（`STR_HEAP_SIZE`，`string.c:178`），共享子串一律返回 0 —— 内存算在
parent 上。所以 `memsize_of` 是**浅层**的，别拿它求引用图总大小。

两种布局对上层是隐藏的，访问器自己会分叉：

- `RSTRING_PTR`（`include/ruby/internal/core/rstring.h:416`）走 `rbimpl_rstring_getmem`，
  嵌入时直接把 `as.embed.ary` 当成 `as.heap.ptr` 返回
  （`include/ruby/internal/core/rstring.h:400`）——指向 slot 内部，压缩后会失效，不能长期持有；
- `RARRAY_CONST_PTR`（`include/ruby/internal/core/rarray.h:297`）按 `RARRAY_EMBED_FLAG` 选
  `as.ary` 或 `as.heap.ptr`（`include/ruby/internal/core/rarray.h:301-306`）。

### 6.3 这本账怎么变成 GC

malloc/realloc 每次尺寸变化都记一笔：

```c
/* gc.c:12432-12449，节选 */
static bool
objspace_malloc_increase_body(...)
{
    if (new_size > old_size) {
        ATOMIC_SIZE_ADD(malloc_increase, new_size - old_size);
        ATOMIC_SIZE_ADD(objspace->rgengc.oldmalloc_increase, new_size - old_size);
    }
    /* ... */
    if (malloc_increase > malloc_limit && ...) {
        garbage_collect_with_gvl(objspace, GPR_FLAG_MALLOC);
    }
}
```

- `malloc_increase` 就是 `objspace->malloc_params.increase`（`gc.c:1144`），`GC.stat` 里叫
  `:malloc_increase_bytes`（`gc.c:11587`），`malloc_limit` 随每次 GC 后的实测值伸缩；
- 老对象上的 malloc 记在另一本账 `rgengc.oldmalloc_increase`（`:oldmalloc_increase_bytes`），
  推的是 major GC（第 03 篇）；
- 所以**一次 100 MB 的 `String` 分配不进任何 size pool，却照样能触发 GC**：触发点是 malloc
  账超限，不是 `heap_eden_pages` 不够。反过来，`GC.stat_heap` 里 pool4 涨往往是大载荷，
  pool0 涨只是对象变多。

最后一个容易误读的点：非嵌入对象**不输出** `"embedded": false`，而是整个键都不出现
（`ext/objspace/objspace_dump.c:476` 只在 `STR_EMBED_P` 为真时追加 `"embedded":true`）。
判断"有没有 malloc 载荷"，看 `memsize > slot_size` 比看这个键可靠。

## 7. 全局视角：`rb_objspace_t`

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

## 8. 实测

```text
$ ruby -robjspace -e 'o = Object.new; puts ObjectSpace.dump(o)'
{"address":"0x7fe8234b9ca0", "type":"OBJECT", "shape_id":5, "slot_size":40,
 "class":"0x7fe823c4fd20", "embedded":true, "ivars":0, "memsize":40,
 "flags":{"wb_protected":true}}
```

三个字段直接对应本篇：

- `slot_size: 40` —— 落在 size pool 0；
- `memsize: 40` —— 这只对象只花了一个 slot；
- `embedded: true` —— 没有额外的 malloc 载荷。注意 dump **只输出 `true`**，非嵌入时整个键缺失（`ext/objspace/objspace_dump.c:476`），所以判据是 `memsize > slot_size`，不是“`embedded` 是不是 false”。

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

## 9. 自测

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

3. `GET_HEAP_PAGE(obj)` 为什么能用一个 `& ~0xFFFF` 就算出页首？
   <details><summary>答案</summary>

   页体按 64 KB 对齐，地址低 16 位就是页内偏移，清零即得页首；页头里存着
   `struct heap_page *`，再解一次引用就拿到元数据。代价是页必须整块对齐分配
   （`rb_aligned_malloc` 或 `mmap`），换来的是标记时零查找。

   </details>

4. bitmap 的下标为什么除以 40，而不是 `page->slot_size`？
   <details><summary>答案</summary>

   一套 bitmap 只有 26 个 word，覆盖 1638 个 40 字节单元；所有 slot_size 都是 40 的倍数，
   用 40 做单位能保证不同池子的对象不撞位，大池子只是 bit 稀疏。若按 slot_size 索引，
   bitmap 长度就得随池子变化，页结构也没法统一。

   </details>

5. `"x" * 616` 的 `slot_size` 为什么比 `"x" * 615` 还小？
   <details><summary>答案</summary>

   615 还能嵌进 640 的 slot（24 + 615 + 1 = 640）；616 超额，字符体改走 malloc，对象退回
   40 字节 slot，`memsize = 40 + 617 = 657`。`slot_size` 只看对象头，`memsize` 才含载荷。

   </details>

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@v3_3_8`](https://github.com/ruby/ruby/tree/v3_3_8)（CRuby 3.3.8）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `gc.c` | L721-L724、L728、L803、L961、L964、L969、L972、L1024、L1044、L1051、L1057、L1082-L1088、L1097、L1144、L1607、L1923、L2242、L2249-L2264、L2264、L2311、L2654、L2677、L11587 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/gc.c#L721-L724) |
| `include/ruby/internal/special_consts.h` | L327 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/include/ruby/internal/special_consts.h#L327) |
| `include/ruby/internal/core/rbasic.h` | L43、L45-L46 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/include/ruby/internal/core/rbasic.h#L43) |
| `array.c` | L883 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/array.c#L883) |
| `string.c` | L178、L1569 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/string.c#L178) |
| `include/ruby/internal/core/rstring.h` | L400、L416 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/include/ruby/internal/core/rstring.h#L400) |
| `include/ruby/internal/core/rarray.h` | L297、L301-L306 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/include/ruby/internal/core/rarray.h#L297) |
| `ext/objspace/objspace_dump.c` | L476 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/ext/objspace/objspace_dump.c#L476) |

<!-- source-index:end -->
