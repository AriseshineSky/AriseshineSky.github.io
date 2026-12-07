# 08 · C 扩展与 GC 的契约

> 对照 CRuby **v3.3.8**：`include/ruby/internal/core/rtypeddata.h:251`（dcompact）、`gc.c:7114`（rb_gc_mark_movable）、`gc.c:7143`（rb_gc_mark_weak）、`gc.c:9314`（rb_gc_register_address）。

Ruby 的 GC 只看得见两种东西：RVALUE 里的 VALUE，和根集合里的 VALUE。C 扩展把真正的状态放在
`malloc` 出来的结构体里，于是出现两套可见性——Ruby 看得见包装对象，看不见结构体里的引用。
契约可以压成三句话：

- 结构体里的每个 VALUE，都要在 `dmark` 里报告，否则它可能被当成垃圾回收；
- 老对象里写入年轻对象，必须走写屏障，否则 minor GC 会漏标；
- 压缩时，愿意被移动就实现 `dcompact` 并自己修指针，不愿意就让 `rb_gc_mark` 把孩子 pin 住。

这三句话分别对应本篇的第 3、4、5 节。所有行号在 v3.3.8 上逐条核对过，实验在本机 3.3.8 上跑过。

## 1. TypedData 的四个回调：谁在什么时候被调

`rb_data_type_t` 是一个静态常量，Ruby 只保存指向它的指针。它的布局在
`include/ruby/internal/core/rtypeddata.h:200` 起：

```c
/* include/ruby/internal/core/rtypeddata.h:200 起，节选 */
struct rb_data_type_struct {
    const char *wrap_struct_name;          /* :207 诊断用的类型名 */
    struct {
        RUBY_DATA_FUNC dmark;              /* :221 标记结构体里的 VALUE */
        RUBY_DATA_FUNC dfree;              /* :230 释放结构体 */
        size_t (*dsize)(const void *);     /* :240 只给 objspace 算 memsize */
        RUBY_DATA_FUNC dcompact;           /* :251 压缩后修指针 */
        void *reserved[1];                 /* :257 必须填 0 */
    } function;
    const rb_data_type_t *parent;          /* :290 类型继承 */
    void *data;                            /* :296 扩展自用，Ruby 不管 */
    VALUE flags;                           /* :309 四个 flag 的位或 */
};
```

调用点各有唯一入口，读源码时按这张表找：

| 回调 | 什么时候被调 | 调用点 |
| --- | --- | --- |
| `dmark` | 标记阶段，包装对象被标灰后扫描孩子 | `gc.c:7456` 调回调；声明式类型不调回调，偏移表在 `gc.c:7449` 处理 |
| `dcompact` | 压缩的"更新引用"阶段，对象已经搬完 | `gc.c:10834` |
| `dfree` | 清扫阶段对象被回收时 | `gc.c:3500`（立即）或 `gc.c:3508`（转 zombie 延后） |
| `dsize` | 只在 `ObjectSpace.memsize_of` 里 | `gc.c:3205` |

`dmark` 不是"通知"，是**唯一的**引用声明渠道。`gc_mark_children` 的 `T_DATA` 分支先取结构体指针
（`gc.c:7442`），再按是否声明式标记分派（`gc.c:7445`），最后才调用扩展的 `dmark`（`gc.c:7456`）。
没有 `dmark` 的 TypedData 等于告诉 GC"我这个结构体不持有任何 VALUE"。

`reserved[1]`（`include/ruby/internal/core/rtypeddata.h:257`）是给未来第五个回调留的槽位。
扩展把结构体布局编译进了自己的 `.so`，如果上游直接在 `dcompact` 后面加字段，老扩展传进来的 `rb_data_type_t` 会短一截，读越界。
所以新字段只能占用 `reserved`。头文件写得很直白：**必须填 0**；今天的 Ruby 不读它，未来的版本会。

回调的使用限制写在各自的 `@warning` 里
（`include/ruby/internal/core/rtypeddata.h:218`、`include/ruby/internal/core/rtypeddata.h:227`、
`include/ruby/internal/core/rtypeddata.h:248`）：

- `dmark` 和 `dcompact` 在 GC 期间执行，**不能分配对象**，也不能调用可能分配的 Ruby API；
  `dfree` 也不应依赖 Ruby 分配；
- 不能抛异常穿过 C 栈；`dcompact` 里除了用 `rb_gc_location` 更新引用（以及像 weakmap 那样按新
  地址重插表项），不应做别的副作用；
- `dfree` 的 GVL 约束取决于 `FREE_IMMEDIATELY`（见 2.1）；
- `rb_data_type_t` 必须有静态生命周期（`static const`）。把它放在栈上、或从临时结构体拷贝，
  包装对象活过这个函数后，`type` 指针就是悬垂的——这是最难查的一类崩溃。

## 2. 四个 flag 的真实含义

四个值都在同一个 enum 里，位是复用的 `RUBY_FL_*`：

| flag | 值 | 定义 | 一句话 |
| --- | --- | --- | --- |
| `RUBY_TYPED_FREE_IMMEDIATELY` | 1 | `include/ruby/internal/core/rtypeddata.h:140` | `dfree` 在 sweep 阶段立刻调，不进 zombie 队列 |
| `RUBY_TYPED_EMBEDDABLE` | 2 | `include/ruby/internal/core/rtypeddata.h:142` | 结构体可以内嵌进 RVALUE slot，不额外 malloc |
| `RUBY_TYPED_FROZEN_SHAREABLE` | `RUBY_FL_SHAREABLE` | `include/ruby/internal/core/rtypeddata.h:156` | 冻结后允许 `Ractor.make_shareable` |
| `RUBY_TYPED_WB_PROTECTED` | `RUBY_FL_WB_PROTECTED` | `include/ruby/internal/core/rtypeddata.h:177` | 类型参与分代，扩展自己负责写屏障 |

### 2.1 `FREE_IMMEDIATELY`：省一次 zombie，但赌 `dfree` 不碰 GVL

`rb_data_free` 先读这个位（`gc.c:3485`），置位就当场调 `dfree`（`gc.c:3500`）；不置位则
`make_zombie`（`gc.c:3508`），把 `dfree` 推迟到 finalizer 阶段。后果有两层：

- 内存：没置位时，对象 slot 和结构体内存都要多活一轮，批量释放大对象时 RSS 会滞后；
- 安全：延后阶段允许释放 GVL，`dfree` 里做 `fclose`、`write` 这类可能阻塞/解锁的操作是安全的。
  置位后 `dfree` 在 sweep 中执行，此时 VM 仍持锁；`dfree` 一旦解锁 GVL，别的线程会在 GC 中途跑起来。

头文件把这个取舍写在 `include/ruby/internal/core/rtypeddata.h:130` 附近：只有确定 `dfree` 不会解锁 GVL 时才置位。写错的两种
方式都真实存在——该置位没置位换来的是更慢的释放和更高的峰值内存；不该置位却置位是随机的堆损坏或崩溃。

### 2.2 `EMBEDDABLE`：结构体住进 slot，有两条硬约束

`rb_data_typed_object_zalloc` 在 `gc.c:3172` 检查这个位，然后用
`rb_gc_size_allocatable_p(embed_size)`（`gc.c:3178`）判断 slot 装不装得下，装得下就把结构体放在
`RTypedData` 头后面，并打上 `TYPED_DATA_EMBEDDED`。两条约束：

- 必须同时有 `FREE_IMMEDIATELY`，否则直接 `rb_raise(TypeError, "Embeddable TypedData must be freed
  immediately")`（`gc.c:3173`、`gc.c:3174`）。内嵌数据没有独立 malloc 块，只能随 slot 一起回收。
- 不能用 `TypedData_Wrap_Struct` 包一个已经 malloc 好的指针：`gc.c:3162` 会抛
  `"Cannot wrap an embeddable TypedData"`（`gc.c:3163`）。

回收路径也要注意：只有"非内嵌"的才 `xfree`（`gc.c:3198` 判断 `RTYPEDDATA_EMBEDDED_P`，释放路径在
`gc.c:3501`）。如果 `dfree` 里无条件 `xfree(data)`，内嵌对象会 free 到 RVALUE slot 中间，直接
`invalid pointer`。另一条约束是：内嵌数据跟着 slot 一起搬，C 侧不能把 `RTYPEDDATA_GET_DATA` 的
返回值缓存到下一次调用，下次用时必须重新从对象上取。

实测（本机 3.3.8，`RUBY_TYPED_EMBEDDABLE` 单独使用）：

```text
TypeError: Embeddable TypedData must be freed immediately
```

### 2.3 `WB_PROTECTED`：不是"优化开关"，是"我会写屏障"的承诺

`typed_data_alloc` 这样决定新对象是否受写屏障保护（`gc.c:3155`）：

```c
bool wb_protected = (type->flags & RUBY_FL_WB_PROTECTED) || !type->function.dmark;
```

两个推论。第一，没有 `dmark` 的类型自动是 wb-protected——它不可能持有引用，屏障对它没意义。
第二，置了位就必须在**每个**把 VALUE 写进结构体的地方用 `RB_OBJ_WRITE`（或 `RB_OBJ_WRITTEN`）。

不置位时，对象在分配时被打上 wb-unprotected 位（`gc.c:2618`），此后：

- `gc_aging` 直接跳过它（`gc.c:7035` 的 `if (!RVALUE_PAGE_WB_UNPROTECTED(page, obj))`），年龄永远
  不涨，永远年轻，每轮 minor 都要重新扫；
- 老对象引用它时，屏障不能指望它自己，GC 只能把父对象记进 remembered set
  （`gc.c:7005`）；扫描 remembered set 时再把 `uncollectible_bits & wb_unprotected_bits`
  并进来（`gc.c:8998`），每轮 minor 都要重扫；
- 未保护对象累计超过老对象数的默认 1%（`gc.c:366`）就强制 major（`gc.c:8539`），
  分代优化基本失效。

实测同一份代码、只差这个 flag，5 次 minor 之后：

```text
protected:   {"wb_protected"=>true, "old"=>true, "uncollectible"=>true, "marked"=>true}
unprotected: {}                       # 没有 old，也没有 wb_protected
```

置位但漏屏障的后果见第 6 节：`GC.verify_internal_consistency` 会打印 `WB miss (O->Y)` 然后 abort。

### 2.4 `FROZEN_SHAREABLE`：Ractor 的门票，不是"线程安全"证明

`frozen_shareable_p` 对 TypedData 只认这个位（`ractor.c:2993`）；没有它，
`Ractor.make_shareable` 直接抛 `Ractor::Error`（`ractor.c:3022`）。实测：

```text
Ractor::Error: can not make shareable object for #<WBTest::Plain:0x00007f0202360d20>
```

置位以后，`make_shareable` 会冻结对象并打上 shareable 位，但结构体里的可变状态仍然由你负责。
在 Ractor 之间共享一个还会被改写的结构体，是数据竞争，不是 GC 问题。

一个真实例子把四个 flag 用全了：`time.c:1901` 的 `time_data_type` 同时置了
`FREE_IMMEDIATELY | FROZEN_SHAREABLE | WB_PROTECTED | EMBEDDABLE`；`weakmap.c:194` 则是
`FREE_IMMEDIATELY | WB_PROTECTED | EMBEDDABLE`——弱表不需要跨 Ractor 共享。

## 3. 引用怎么保：六个 mark 函数的分工

它们不是同义词，区别只有两点：**会不会 pin**，**能不能容忍非 VALUE 的机器字**。

| 函数 | 定义 | pin？ | 容忍垃圾？ | 配套要求 |
| --- | --- | --- | --- | --- |
| `rb_gc_mark` | `gc.c:7120` | 是 | 否 | 无，最保守 |
| `rb_gc_mark_maybe` | `gc.c:6960` | 是 | 是 | 无 |
| `rb_gc_mark_locations` | `gc.c:6574` | 是 | 是 | 一段 VALUE 数组/栈区间 |
| `rb_gc_mark_values` | `gc.c:6580` | 否 | 否 | 必须全是有效 VALUE |
| `rb_gc_mark_movable` | `gc.c:7114` | 否 | 否 | 必须实现 `dcompact` + `rb_gc_location` |
| `rb_gc_mark_weak` | `gc.c:7143` | 否 | 否 | 只给弱表类结构，必须在 GC 中调用 |

`rb_gc_mark` 的实现只有一行（`gc.c:7122`）：

```c
void
rb_gc_mark(VALUE ptr)
{
    gc_mark_and_pin(&rb_objspace, ptr);
}
```

`gc_mark_and_pin`（`gc.c:7099`）先 `gc_pin`（`gc.c:7102`），再 `gc_mark_ptr`。而 `gc_pin` 只在
`during_compacting` 时才真正置 pin 位（`gc.c:7087`）——普通 GC 里"mark"就是 mark，只有压缩那轮
才额外记一笔"别搬它"。所以"`rb_gc_mark` 会 pin"这句话的准确范围是：**压缩期间**。

`rb_gc_mark_maybe` 是保守版（`gc.c:6935`）：先用 `is_pointer_to_heap` 判断这个机器字是否指向堆
（`gc.c:6939`），是才继续；`T_ZOMBIE`/`T_NONE` 直接跳过（`gc.c:6943`），其余走
`gc_mark_and_pin`（`gc.c:6948`）。它用于栈扫描、`rb_gc_register_address` 的根、以及任何"可能是
VALUE 也可能是整数"的槽位。

`rb_gc_mark_locations` 只是把区间逐个槽位喂给 `gc_mark_maybe`（`gc.c:6576`）：

```c
void
rb_gc_mark_locations(const VALUE *start, const VALUE *end)
{
    gc_mark_locations(&rb_objspace, start, end, gc_mark_maybe);
}
```

`rb_gc_mark_values` 相反，循环里直接 `gc_mark`（`gc.c:6586`），不 pin、不做合法性检查。它适合
"确定是 VALUE 的紧凑数组"，用错会把整数当指针解引用。

`rb_gc_mark_movable` 是唯一允许孩子移动的入口（`gc.c:7114` → `gc_mark`，`gc.c:7110`）：

```c
void
rb_gc_mark_movable(VALUE ptr)
{
    gc_mark(&rb_objspace, ptr);
}
```

用了它，结构体里的那个 VALUE 就是"会过期的地址"；压缩后必须用 `rb_gc_location`（`gc.c:10545`）
取新地址，它内部只看 `T_MOVED` 槽（`gc.c:10553`），没搬过就原样返回（`gc.c:10558`）。

`rb_gc_mark_weak` 是另一类东西（`gc.c:7143`）：它把**槽位的地址**登记进
`objspace->weak_references`（`gc.c:7171`），目标死亡时 GC 把槽位写成 `Qundef`（`gc.c:8429`）。
三个细节：

- 只在该轮 GC 中有效，非 GC 期直接返回（`gc.c:7147`）；
- minor GC + 目标已是老对象时提前返回（`gc.c:7162`），因为老对象这轮不会被回收；
- 目标已经是 `T_NONE` 会 `rb_bug`（`gc.c:7156`），不是"安全忽略"。

真实用法在 `weakmap.c:103`、`weakmap.c:104`：弱表的 key 和 value 都用它标记，槽位地址就是
`&entry->key` / `&entry->val`。要提前撤销，用 `rb_gc_remove_weak`（`gc.c:7177`）。

## 4. 不在 RVALUE 里的引用：全局变量与栈

C 全局变量不在 GC 的扫描范围里。声明一个 `static VALUE` 而不注册，等于告诉 GC"这个对象没人要"：

```c
static VALUE g_cache = Qnil;   /* 错：GC 看不到 g_cache */

void
init_cache(void)
{
    g_cache = rb_str_new_cstr("cached");
    /* rb_str_new_cstr 返回后，下一次 GC 就可能回收它 */
}
```

正确做法是注册地址，而不是注册值：

```c
static VALUE g_cache = Qnil;

void
init_cache(void)
{
    rb_gc_register_address(&g_cache);   /* gc.c:9314 */
    g_cache = rb_str_new_cstr("cached");
}
```

`rb_gc_register_address` 分配一个 `gc_list` 节点，把**变量的地址**存进去（`gc.c:9321` 到
`gc.c:9324`），根扫描时逐节点读 `*list->varptr`（`gc.c:7683`、`gc.c:7684`）：

```c
for (list = global_list; list; list = list->next) {
    gc_mark_maybe(objspace, *list->varptr);
}
```

注意这里用的是 `gc_mark_maybe`——它会 pin（第 3 节）。所以**注册过的对象在压缩时不会移动**，
这对 C 侧缓存裸地址的扩展是个便利，也意味着滥用注册会制造不可压缩的堆。

`rb_gc_unregister_address`（`gc.c:9339`）只摘链表节点，不动变量的值。它默认这个地址一定在链表里：
`tmp = global_list; if (tmp->varptr == addr)`（`gc.c:9344`）。如果链表已经空了（把最后一个注册项
unregister 两次就会这样），`tmp` 是 NULL，下一行就是空指针解引用。注册过别的地址时，unregister
一个不在表里的地址只是白走一趟链表，不会报错——所以它对"地址还在不在"完全不设防。

三条边界：

| VALUE 存在哪 | GC 看得见吗 | 正确工具 |
| --- | --- | --- |
| 结构体（TypedData 的 `data`） | 看不见，除非 `dmark` 报告 | `dmark` 里 mark |
| `static` / 全局变量 | 看不见 | `rb_gc_register_address` |
| 栈上的局部变量 | 看得见（机器栈是根） | 无需处理，但别让编译器提前判死 |

最后一行就是 `RB_GC_GUARD` 的用途。它定义在 `include/ruby/internal/memory.h:161`：

```c
#define RB_GC_GUARD(v) \
    (*__extension__ ({ \
        volatile VALUE *rb_gc_guarded_ptr = &(v); \
        __asm__("" : : "m"(rb_gc_guarded_ptr)); \
        rb_gc_guarded_ptr; \
    }))
```

内联汇编对编译器说"这个地址被用过了"，于是它不敢把 `v` 的栈槽优化掉。用法是放在最后一次使用
**之后**：

```c
VALUE s = rb_str_new_cstr("x");
some_c_function(RSTRING_PTR(s));   /* 只用到了指针，编译器认为 s 已死 */
RB_GC_GUARD(s);                    /* 让 s 活到这一行 */
```

边界必须说清楚：`RB_GC_GUARD` 只保护**当前函数栈帧里的这个局部变量**。它不能把引用延长到函数返回
之后，不能替代 `dmark`，也不能替代注册。把 `RB_GC_GUARD` 写进一个 helper 函数去"保护"调用方的
对象是无效的——helper 返回后屏障就没了。`rb_gc_register_address` 内部也用了它一次（`gc.c:9330`），
防的是"先赋值、后注册"这个窗口里对象被扫掉。

## 5. 压缩与 movable：`dcompact` 到底保了什么

先看 pin 是怎么记的。`gc_pin`（`gc.c:7084`）只在 `during_compacting` 置位（`gc.c:7087`），
置的是页上的 `pinned_bits`；调用它的只有两条路：`gc_mark_and_pin`（`gc.c:7099`，即
`rb_gc_mark`/`rb_gc_mark_maybe`）和 `try_move` 搬完之后给转发槽补一位（`gc.c:5418`）。

于是有一个常见说法需要纠正：**"不实现 `dcompact`，对象会被 pin"在 3.3.8 里不成立。**
`gc_is_moveable_obj`（`gc.c:10003`）把 `T_DATA` 直接列进可移动分支（`gc.c:10027`），只要没有
`FL_FINALIZE`（`gc.c:10036`）就返回 `TRUE`（`gc.c:10049`）。我实测过：一个没有 `dcompact` 的
TypedData 在 `GC.verify_compaction_references` 之后地址确实变了。

那为什么很多扩展不实现 `dcompact` 也不出事？因为它们的 `dmark` 用的是 `rb_gc_mark`，**孩子被
pin 住了**。容器搬家只换 RVALUE 的位置，C 结构体在 malloc 里没动，结构体里也没有存自己的地址；
孩子没动，里面的 VALUE 就仍然有效。真正危险的是混用：

| `dmark` 用的函数 | 有 `dcompact` | 结果 |
| --- | --- | --- |
| `rb_gc_mark` | 不需要 | 孩子被 pin；容器可搬，结构体内容仍有效 |
| `rb_gc_mark_movable` | 有，且用 `rb_gc_location` | 孩子可搬，压缩后指针被修正 |
| `rb_gc_mark_movable` | 没有 | 孩子搬走，结构体里留着旧地址（`T_MOVED` 槽） |

第三种情况的实测（同一个类型，只把 `dmark` 从 `rb_gc_mark` 换成 `rb_gc_mark_movable`，不写
`dcompact`）：

```text
child before=0x7f34b6c2e560   struct ref=0x7f34b6c2e560
child after =0x7f34b6a5e258   struct ref=0x7f34b6c2e560   stale=true
```

再读一次 `o.child`：

```text
-e:9: [BUG] Segmentation fault at 0x0000000000000000
ruby 3.3.8 (2025-04-09 revision b200bad6cd) [x86_64-linux]
```

`dcompact` 的调用点在"更新引用"阶段：`gc_update_object_references` 的 `T_DATA` 分支
（`gc.c:10818`）取出函数指针（`gc.c:10833`），非空才调（`gc.c:10834`）。此时对象已经被搬完，
所以回调里读到的每个 VALUE 都可能是 `T_MOVED`，必须逐个过 `rb_gc_location`：

```c
typedef struct { VALUE name; long count; } box_t;

static void
box_compact(void *p)
{
    box_t *b = p;
    b->name = rb_gc_location(b->name);   /* 唯一正确读法 */
}
```

不要写 `if (BUILTIN_TYPE(b->name) == T_MOVED)` 再自己取 `RMOVED`：`RMOVED` 是内部结构，
`rb_gc_location` 才是公开契约，而且它顺手处理了特殊常量与 ASAN 的 poison（`gc.c:10551`）。

表格类结构有现成组合：`dmark` 里用 `rb_mark_tbl_no_pin`（`include/ruby/internal/gc.h:115`），
`dcompact` 里用 `rb_gc_update_tbl_refs`（`include/ruby/internal/gc.h:148`）。弱表给了完整范例
（`weakmap.c:155`、`weakmap.c:157`）：先取新 key，再更新 value；如果 key 变了，因为表是按
**地址**哈希的，还得重新插入（`weakmap.c:161` 起的判重与 `weakmap.c:166` 的 `st_insert`）。

还有一个方向性错误值得单独说：`rb_gc_location` 只应在压缩的更新阶段调用。平时调用它返回原值，
不会报错，所以写错了也不会有提示——但把它当成"每次读字段前都刷新一下"的保险，是误解。

## 6. 漏 mark 与漏屏障：两种后果，两套查法

| 漏了什么 | GC 的错误认知 | 后果 | 能否被 verify 抓到 |
| --- | --- | --- | --- |
| `dmark` 里漏一个字段 | 那个对象不可达 | 被回收，C 侧留悬垂 VALUE；再读/再 free 就是 UAF 或 double free | 不能，verify 只检查它看得见的边 |
| 老对象写入年轻对象没屏障 | 年轻对象只被老对象引用，但没记住 | 下一次 minor 把它当垃圾收掉 | 能，报 `WB miss (O->Y)` |

漏 mark 更隐蔽：`GC.verify_internal_consistency` 从根出发遍历，扩展结构体里的引用本来就不在
图上，GC 无从知道"这里应该有一条边"。唯一可靠的查法是 ASAN/Valgrind 加上压力测试，或者把
`dmark` 写成"字段清单"并逐项对账。

漏屏障可以精确复现。下面这个扩展故意提供两个 setter：一个用 `RB_OBJ_WRITE`，一个直接赋值。

```c
#include <ruby.h>

struct wb_obj { VALUE child; };

static void wb_mark(void *p) { struct wb_obj *o = p; rb_gc_mark(o->child); }
static void wb_free(void *p) { xfree(p); }
static size_t wb_size(const void *p) { return sizeof(struct wb_obj); }

static const rb_data_type_t wb_type = {
    "wbtest/plain",
    { wb_mark, wb_free, wb_size, },          /* dcompact 故意留空 */
    0, 0, RUBY_TYPED_FREE_IMMEDIATELY | RUBY_TYPED_WB_PROTECTED,
};

static VALUE wb_alloc(VALUE klass) {
    struct wb_obj *o;
    return TypedData_Make_Struct(klass, struct wb_obj, &wb_type, o);
}

static VALUE wb_set(VALUE self, VALUE v) {
    struct wb_obj *o;
    TypedData_Get_Struct(self, struct wb_obj, &wb_type, o);
    RB_OBJ_WRITE(self, &o->child, v);        /* 正确：写 + 屏障 */
    return v;
}

static VALUE wb_buggy_set(VALUE self, VALUE v) {
    struct wb_obj *o;
    TypedData_Get_Struct(self, struct wb_obj, &wb_type, o);
    o->child = v;                            /* 错误：只写，不声明 */
    return v;
}

void Init_wbtest(void) {
    VALUE m = rb_define_module("WBTest");
    VALUE c = rb_define_class_under(m, "Plain", rb_cObject);
    rb_define_alloc_func(c, wb_alloc);
    rb_define_method(c, "child=", wb_set, 1);
    rb_define_method(c, "buggy_child=", wb_buggy_set, 1);
}
```

驱动程序：先把包装对象"养"成老对象（每轮 minor 被标记一次，年龄 +1，三次到老），再做
老 → 年轻的写入。

```ruby
require "wbtest"
o = WBTest::Plain.allocate
3.times { GC.start(full_mark: false) }   # o 晋升为老对象
o.buggy_child = Object.new               # 漏屏障的那次写入
GC.verify_internal_consistency
```

输出（本机 3.3.8）：

```text
verify_internal_consistency_reachable_i: WB miss (O->Y) wbtest/plain -> T_OBJECT
wbmiss.rb:5: [BUG] gc_verify_internal_consistency: found internal inconsistency.
```

进程以 SIGABRT 结束（exit 134）。把 `buggy_child=` 换成 `child=`，同一脚本输出 `no error`、exit 0。
这正是第 04 篇说的 `WB miss`，只是这次是自己写的扩展触发的。

检查本身不依赖 debug 构建。默认 `RGENGC_CHECK_MODE` 是 0（`gc.c:508`），但那句 `#if` 只包住了
额外的 dump；`GC.verify_internal_consistency`（`gc.c:8183`）照样会遍历堆，对每个老对象检查孩子
（`gc.c:8038` 起的条件），命中 `check_generation_i` 的判定（`gc.c:7976` 到 `gc.c:7979`）就打印
（`gc.c:7980`），最后 `rb_bug`（`gc.c:8214`）。所以它不是一个可以"忽略返回值"的 API：要么安静
返回 `nil`，要么进程死掉。增量标记期间还会额外检查黑对象指向白对象的边（`gc.c:8044`）。

版本注记：3.3.8 没有独立的写屏障审计工具，`require "gc/wbcheck"` 会 `LoadError`。`gc/wbcheck`
属于 4.x 线的后续版本；本机 4.0.3 的 stdlib 里仍然没有它（同样 `LoadError`），说明它比 4.0 更晚。
在 3.3 上能做的，就是第 6 节这种"故意写错 + 对照组"的扩展测试。

## 7. 可直接照抄的骨架

一个完整的、压缩安全的 TypedData 扩展。目录里放两个文件，`ruby extconf.rb && make` 即可。

骨架里每个字段都能对回源码：`.dmark` 的调用点是 `gc.c:7456`，`.dcompact` 的调用点是
`gc.c:10834`，`.flags` 里的两个位定义在 `include/ruby/internal/core/rtypeddata.h:140` 和
`include/ruby/internal/core/rtypeddata.h:177`，`.reserved` 的零值要求见
`include/ruby/internal/core/rtypeddata.h:257`。

```ruby
# extconf.rb
require "mkmf"
create_makefile("box")
```

```c
/* box.c */
#include <ruby.h>

typedef struct {
    VALUE name;      /* 唯一的 Ruby 引用 */
    long  count;
} box_t;

static void
box_mark(void *p)
{
    box_t *b = p;
    rb_gc_mark_movable(b->name);       /* 允许 name 移动 */
}

static void
box_compact(void *p)
{
    box_t *b = p;
    b->name = rb_gc_location(b->name); /* 压缩后修指针 */
}

static void
box_free(void *p)
{
    xfree(p);
}

static size_t
box_memsize(const void *p)
{
    return sizeof(box_t);
}

static const rb_data_type_t box_type = {
    .wrap_struct_name = "box",
    .function = {
        .dmark    = box_mark,
        .dfree    = box_free,
        .dsize    = box_memsize,
        .dcompact = box_compact,
        /* .reserved 不写就是 0，必须保持 0 */
    },
    .parent = NULL,
    .data   = NULL,
    .flags  = RUBY_TYPED_FREE_IMMEDIATELY | RUBY_TYPED_WB_PROTECTED,
};

static VALUE
box_alloc(VALUE klass)
{
    box_t *b;
    VALUE obj = TypedData_Make_Struct(klass, box_t, &box_type, b);
    b->name = Qnil;
    b->count = 0;
    return obj;
}

static VALUE
box_name(VALUE self)
{
    box_t *b;
    TypedData_Get_Struct(self, box_t, &box_type, b);
    return b->name;
}

static VALUE
box_name_set(VALUE self, VALUE name)
{
    box_t *b;
    TypedData_Get_Struct(self, box_t, &box_type, b);
    RB_OBJ_WRITE(self, &b->name, name);   /* 不要写成 b->name = name */
    return name;
}

static VALUE
box_count(VALUE self)
{
    box_t *b;
    TypedData_Get_Struct(self, box_t, &box_type, b);
    return LONG2NUM(b->count);
}

static VALUE
box_count_set(VALUE self, VALUE n)
{
    box_t *b;
    TypedData_Get_Struct(self, box_t, &box_type, b);
    b->count = NUM2LONG(n);               /* 非 VALUE，不需要屏障 */
    return n;
}

void
Init_box(void)
{
    VALUE c = rb_define_class("Box", rb_cObject);
    rb_define_alloc_func(c, box_alloc);
    rb_define_method(c, "name", box_name, 0);
    rb_define_method(c, "name=", box_name_set, 1);
    rb_define_method(c, "count", box_count, 0);
    rb_define_method(c, "count=", box_count_set, 1);
}
```

验证脚本（`GC.verify_compaction_references` 会把堆翻一遍，强制暴露漏掉的 `dcompact`）：

```ruby
require "box"
b = Box.new
b.name = "hello" * 10
3.times { GC.start(full_mark: false) }
GC.verify_compaction_references(expand_heap: true, toward: :empty)
raise "broken" unless b.name == "hello" * 10
puts "ok"
```

### 常见错误对照表

| 写法 | 症状 | 正确做法 |
| --- | --- | --- |
| `dmark` 漏字段 | 对象被回收，随机崩溃/脏数据 | 每个 VALUE 字段都要 mark；字段多就列表对账 |
| `rb_data_type_t` 放栈上或临时拷贝 | `type` 指针悬垂，`ObjectSpace`/GC 崩 | `static const rb_data_type_t` |
| 置了 `WB_PROTECTED`，setter 直接赋值 | `WB miss (O->Y)`，minor 后对象消失 | 所有 VALUE 写入走 `RB_OBJ_WRITE` |
| `rb_gc_mark_movable` + 没有 `dcompact` | 压缩后结构体里是旧地址，段错误 | 补 `dcompact`，逐个 `rb_gc_location` |
| `dcompact` 里直接读字段 | 读到 `T_MOVED`，仍在用旧槽 | 每个字段都过 `rb_gc_location` |
| `EMBEDDABLE` + `TypedData_Wrap_Struct` | `TypeError: Cannot wrap an embeddable TypedData` | 用 `TypedData_Make_Struct`/`rb_data_typed_object_zalloc` |
| `EMBEDDABLE` 不带 `FREE_IMMEDIATELY` | `TypeError: Embeddable TypedData must be freed immediately` | 两个 flag 一起置 |
| 内嵌对象的 `dfree` 里 `xfree(data)` | free 进 RVALUE slot，堆损坏 | 先判 `RTYPEDDATA_EMBEDDED_P`，或干脆不 free |
| 全局 `static VALUE` 不注册 | 对象被回收，读到垃圾 | `rb_gc_register_address`，并保证变量活得够久 |
| 注册栈变量地址后函数返回 | GC 读已释放的栈槽 | 只注册静态/堆上地址 |
| `dmark` 里 `rb_str_new` / 调 Ruby 方法 | GC 中断言失败或递归崩溃 | 回调里只读、只 mark |
| `reserved[0]` 填了非零 | 今天没事，升级后行为未定义 | 保持 0，用 designated initializer 就别写它 |

## 自测

1. `dmark` 里用 `rb_gc_mark` 和 `rb_gc_mark_movable`，对"孩子"和"容器"分别意味着什么？
   <details><summary>答案</summary>

   `rb_gc_mark` 在压缩期间会 pin 孩子（`gc.c:7120` → `gc.c:7099` → `gc.c:7084`），孩子不移动，
   结构体里的旧地址一直有效；容器自己仍然可以被搬。`rb_gc_mark_movable` 只标记不 pin
   （`gc.c:7114` → `gc.c:7110`），孩子可以移动，因此必须实现 `dcompact` 并用 `rb_gc_location`
   把结构体里的地址改到新位置，否则压缩后就是悬垂引用。

   </details>

2. 为什么 `rb_gc_mark_maybe` 可以接受任意机器字，而 `rb_gc_mark_values` 不行？
   <details><summary>答案</summary>

   `rb_gc_mark_maybe`（`gc.c:6960`）走的是 `gc_mark_maybe`：先 `is_pointer_to_heap` 判断这个字
   是否落在堆页内（`gc.c:6939`），不是就静默忽略，是才 mark，并跳过 `T_ZOMBIE`/`T_NONE`
   （`gc.c:6943`）。`rb_gc_mark_values`（`gc.c:6580`）直接对每个元素 `gc_mark`（`gc.c:6586`），
   没有任何合法性判断，传整数进去会被当成 VALUE 解引用。

   </details>

3. 一个 `static VALUE g_cache` 为什么必须 `rb_gc_register_address(&g_cache)`？注册之后它还会被
   压缩移动吗？
   <details><summary>答案</summary>

   全局变量不在 GC 的根里，GC 看不到它；注册的是**地址**（`gc.c:9314`、`gc.c:9324`），根扫描时
   读 `*list->varptr`（`gc.c:7684`）。根扫描用的是 `gc_mark_maybe`，它内部 `gc_mark_and_pin`
   （`gc.c:6948`），压缩期间会置 pin 位（`gc.c:7087`），所以注册过的对象不会移动。代价是这部分
   堆永远不可压缩。

   </details>

4. 扩展置了 `RUBY_TYPED_WB_PROTECTED`，但某个 setter 忘了 `RB_OBJ_WRITE`。
   `GC.verify_internal_consistency` 会输出什么？为什么 release 构建也能跑这个检查？
   <details><summary>答案</summary>

   把一个老对象写成指向年轻对象、且没有 remembered 位时，输出
   `verify_internal_consistency_reachable_i: WB miss (O->Y) ...`（`gc.c:7980`），随后
   `rb_bug`（`gc.c:8214`）abort。默认 `RGENGC_CHECK_MODE` 为 0（`gc.c:508`），但那只是关掉了
   额外的 dump；`GC.verify_internal_consistency`（`gc.c:8183`）本身仍会遍历堆，对老对象检查
   孩子（`gc.c:8038`），判定在 `gc.c:7976` 到 `gc.c:7979`。所以它是"要么返回 nil、要么杀进程"，
   不能当普通诊断 API 用。

   </details>

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@v3_3_8`](https://github.com/ruby/ruby/tree/v3_3_8)（CRuby 3.3.8）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `include/ruby/internal/core/rtypeddata.h` | L130、L140、L142、L156、L177、L200、L218、L227、L248、L251、L257 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/include/ruby/internal/core/rtypeddata.h#L130) |
| `gc.c` | L366、L508、L2618、L3155、L3162、L3163、L3172、L3173、L3174、L3178、L3198、L3205、L3485、L3500、L3501、L3508、L5418、L6574、L6576、L6580、L6586、L6935、L6939、L6943、L6948、L6960、L7005、L7035、L7084、L7087、L7099、L7102、L7110、L7114、L7120、L7122、L7143、L7147、L7156、L7162、L7171、L7177、L7442、L7445、L7449、L7456、L7683、L7684、L7976、L7979、L7980、L8038、L8044、L8183、L8214、L8429、L8539、L8998、L9314、L9321、L9324、L9330、L9339、L9344、L10003、L10027、L10036、L10049、L10545、L10551、L10553、L10558、L10818、L10833、L10834 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/gc.c#L366) |
| `ractor.c` | L2993、L3022 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/ractor.c#L2993) |
| `time.c` | L1901 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/time.c#L1901) |
| `weakmap.c` | L103、L104、L155、L157、L161、L166、L194 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/weakmap.c#L103) |
| `include/ruby/internal/memory.h` | L161 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/include/ruby/internal/memory.h#L161) |
| `include/ruby/internal/gc.h` | L115、L148 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/include/ruby/internal/gc.h#L115) |

<!-- source-index:end -->
