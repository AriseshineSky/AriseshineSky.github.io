# 04 · 标记与写屏障：RGenGC 的两个核心机制

> 对照 CRuby **v3.3.8**（tag `v3_3_8`，`gc.c` 14470 行）。本篇引用的入口：
> `include/ruby/internal/gc.h:619`（`RB_OBJ_WRITE`）、`gc.c:9105`（`rb_gc_writebarrier`）、
> `gc.c:9048`（分代屏障）、`gc.c:9083`（增量屏障）、`gc.c:8908`（`remembered_bits` 置位）、
> `gc.c:7969`（`WB miss (O->Y)` 检查）、`gc.c:6966`（`gc_mark_set`）、`gc.c:7329`（`gc_mark_children`）。

标记回答了"哪些对象活着"，写屏障回答了"分代/增量之后，怎么保证没漏标"。这两个机制合起来
就是 **RGenGC**（Restricted Generational GC）——"受限"的意思是：只有一部分类型能用分代优化。

本篇重点在写屏障。它是 CRuby 里最容易"写对了但不知道为什么对、写错了也不会立刻报错"的一段代码：
`RB_OBJ_WRITE` 不是给赋值加的保险，**它本身就是那次赋值**；漏掉它的后果不是性能问题，而是悬垂指针。

## 1. 三色标记在 CRuby 里长什么样

经典三色（白/灰/黑）并没有单独的状态字段，而是**页上的两个 bitmap**：

| 状态 | 表示 | 位置 |
| --- | --- | --- |
| 白（未访问） | 两个 bit 都为 0 | — |
| 灰（已发现，待扫描其引用） | `marking_bits` 置位 | `struct heap_page` |
| 黑（已扫描完） | `mark_bits` 置位 | 同上 |

置位函数只有一个入口 `gc_mark_set`（`gc.c:6966`）：已经是黑就直接返回 `false`，调用方据此避免重复入栈。
于是标记的主循环就是"弹出灰对象 → 扫描它的孩子 → 把孩子涂灰"，孩子的扫描按类型分派到
`gc_mark_children()`（`gc.c:7329`）：

```text
gc_mark_ptr(obj)         gc.c:7054   把 obj 涂灰；若原本就是黑，直接返回
  └─ gc_mark_children()  gc.c:7329   按 BUILTIN_TYPE 分派：
       T_OBJECT  → 标记 shape/ivars
       T_ARRAY   → 标记每个元素
       T_HASH    → 标记 key/value + 默认值
       T_STRING  → 通常没有孩子（载荷在 malloc 里，不参与标记）
       T_DATA    → 调 dmark 回调（C 扩展的入口）
```

标记栈用满时（`mark_stack_overflow`）会退化成"从根重新扫一遍"的慢路径——这也是标记阶段
最坏情况复杂度的来源。

## 2. 增量标记：把标记拆成步

一次 major GC 的标记阶段在 `gc_marks_start`（`gc.c:8316`）里初始化，然后：

```text
gc_marks_start(full_mark)   gc.c:8316   清 bitmap、准备 mark stack、从根开始涂灰
gc_marks()                  gc.c:8845   尽量多做一点，但受"步预算"限制
gc_marks_continue()         gc.c:8820   分配路径上被调用：再做一步（用户代码已经跑了）
gc_marks_finish()           gc.c:8443   收尾：处理 finalizer、weakref、remembered 上限
```

"步预算"的意义：一次分配不至于等整个堆标完。代价是**标记进行中用户代码仍在改引用图**，于是
必须有写屏障。而分代 GC 的 minor 根本不扫老对象，同样需要屏障来记"哪个老对象变脏了"。

## 3. `RB_OBJ_WRITE` 不是保险，它就是那次写入

宏只有一行（`include/ruby/internal/gc.h:619`）：

```c
#define RB_OBJ_WRITE(old, slot, young) \
    RBIMPL_CAST(rb_obj_write((VALUE)(old), (VALUE *)(slot), (VALUE)(young), __FILE__, __LINE__))
```

往里是两层 inline（同文件 `790` / `825`）：

```c
static inline VALUE
rb_obj_write(VALUE a, VALUE *slot, VALUE b, const char *filename, int line)
{
    *slot = b;                                   /* 1. 写入无条件发生 */
    rb_obj_written(a, RUBY_Qundef, b, ...);      /* 2. 事后声明 */
    return a;
}

static inline VALUE
rb_obj_written(VALUE a, VALUE oldv, VALUE b, ...)
{
    if (!RB_SPECIAL_CONST_P(b)) {                /* gc.h:804 第一道门 */
        rb_gc_writebarrier(a, b);
    }
    return a;
}
```

三个直接推论：

- **顺序是先写后屏障**。增量屏障会立刻把 `b` 涂灰，而 `a` 的 slot 在这时已经指向 `b`，
  中间不存在"槽位还是旧值、对象已被标记"的窗口。
- **`slot` 必须是 `old` 内部的地址**。传错了（比如把 `self` 当容器、把别的对象的槽位当 `slot`）
  不会报错，只会让屏障记到一个无关对象上——等于没记。
- **返回值是 `old`**，所以宏可以出现在表达式里（`RBIMPL_CAST` 就是为了满足类型系统）。

### 3.1 四道门：什么时候什么都不做

`rb_gc_writebarrier`（`gc.c:9105`）实际行为是一串快速返回，按代价从低到高：

| # | 条件 | 结果 | 位置 |
| --- | --- | --- | --- |
| 1 | `b` 是特殊常量（`nil`/`true`/`false`/Integer/Symbol/flonum/静态对象） | 根本进不来，`RB_SPECIAL_CONST_P` 在 inline 里就挡掉 | `include/ruby/internal/gc.h:804` |
| 2 | 不在增量标记，且 `!RVALUE_OLD_P(a) \|\| RVALUE_OLD_P(b)` | 直接返回（年轻→任何、老→老都不需要） | `gc.c:9116` |
| 3 | 在增量标记，但 `a` 不是黑，或 `b` 不是白 | 什么都不做（没违反三色不变式） | `gc.c:9087` |
| 4 | 在增量标记，`a` 黑 `b` 白，但 `a` 是 wb-unprotected | 跳过"涂子"，因为 `a` 每轮都会被重扫 | `gc.c:9089` |

老/年轻的判定不是"分配时间"，而是 slot 上的 **age 位**：`RVALUE_OLD_AGE` 是 `3`（`gc.c:1104`），
每次被标记 `age` 加一，到 3 才算老。这也是"为什么一个新对象要活过三次 minor GC 才晋升"。

## 4. 分代屏障记"父"，增量屏障涂"子"

两条路径的动作完全不同，混起来就会得出错误结论。

### 4.1 分代屏障：只在一个对象上置一位

`gc_writebarrier_generational`（`gc.c:9048`）只做一件事：

```c
if (!RVALUE_REMEMBERED(a)) {
    RB_VM_LOCK_ENTER_NO_BARRIER();
    { rgengc_remember(objspace, a); }        /* gc.c:8927 */
    RB_VM_LOCK_LEAVE_NO_BARRIER();
}
```

`rgengc_remember` → `rgengc_remembersetbits_set`（`gc.c:8908`）在 **`page->remembered_bits`** 里
给 `a` 这个对象置一位，并置 `page->flags.has_remembered_objects`。**它不碰 `b`**——新对象不进任何集合，
minor GC 会通过"重扫 `a`"找到它。

到 minor GC 时，`rgengc_rememberset_mark`（`gc.c:8976`）把两个来源合成一份扫描集：

```c
bits[j] = remembered_bits[j] | (uncollectible_bits[j] & wb_unprotected_bits[j]);
remembered_bits[j] = 0;      /* 扫完清零，下一轮重新记 */
```

于是得到一个非常重要的性质：**屏障是按"对象 × GC 周期"计费的，不是按写次数**。同一个老对象在
同一个 minor 周期里被写一万次，只有第一次付置位代价，后面都只是查一下 `RVALUE_REMEMBERED`。

### 4.2 增量屏障：立刻扫描孩子

`gc_writebarrier_incremental`（`gc.c:9083`）：

```c
if (RVALUE_BLACK_P(a)) {
    if (RVALUE_WHITE_P(b)) {
        if (!RVALUE_WB_UNPROTECTED(a)) {
            gc_mark_from(objspace, b, a);        /* 涂 b，parent 记为 a（gc.c:9071） */
        }
    }
    else if (RVALUE_OLD_P(a) && !RVALUE_OLD_P(b)) {
        rgengc_remember(objspace, a);            /* 分代那本账照记 */
    }
    if (UNLIKELY(objspace->flags.during_compacting)) {
        MARK_IN_BITMAP(GET_HEAP_PINNED_BITS(b), b);   /* 压缩期间顺便钉住 b */
    }
}
```

三个细节值得单拎出来：

- **涂的是 `b`（孩子），不是 `a`**。`gc_mark_from` 里先 `gc_mark_set_parent(objspace, parent)`（`gc.c:7208`），
  那是给 `b` 记下"我是从 `a` 找到的"（用于 weakref 与 compaction 的引用更新），不是把 `a` 重新涂灰。
- 增量期间照旧记账：即使 `b` 已经是灰/黑（不需要立刻涂），只要 `a` 老、`b` 年轻，还是要 `remember(a)`，
  否则这一轮结束、下一轮 minor GC 就漏了。
- **压缩期间屏障兼职 pin**。此时 `b` 被一个老对象的裸 slot 引用，而压缩器不保证会重扫 `a`；
  把 `b` 钉住（不移动）比事后修正引用更便宜。

### 4.3 两个常见误读

| 误读 | 实际 |
| --- | --- |
| "屏障把老对象重新涂灰" | 分代屏障只置 `remembered` 位（不是标记位）；增量屏障涂的是孩子 |
| "remembered 是按页记的，整页脏了" | `remembered_bits` 是**每个 slot 一位**（`gc.c:1053`），`page->flags.has_remembered_objects` 只是"这页里有脏对象"的快速筛选 |

第二点很实际：按页记的话，一页 409 个 slot 里脏一个就得重扫 408 个对象；按对象记只重扫一个。
`rgengc_rememberset_mark` 遍历页、再遍历位图，正是为了拿到这个粒度。

## 5. `RB_OBJ_WRITTEN` 与 `RB_OBJ_WB_UNPROTECT`：另外两个 API

三个 API 对应三种"写入形态"：

| API | 语义 | 什么时候用 |
| --- | --- | --- |
| `RB_OBJ_WRITE(old, slot, young)` | 写入 + 声明 | 能拿到 `old` 内部槽位地址（99% 的情况） |
| `RB_OBJ_WRITTEN(old, oldv, young)` | 只声明，不写入（`include/ruby/internal/gc.h:631`） | store 由别人完成：`st_table`、`memcpy`、裸指针运算 |
| `RB_OBJ_WB_UNPROTECT(obj)` | 放弃屏障资格（`include/ruby/internal/gc.h:646`） | 确实没法给每次写加屏障的对象 |

`RB_OBJ_WRITTEN` 在 CRuby 里的典型用法：

```c
/* weakmap.c:463：值已经由 st_insert 塞进表里了，只能事后声明 */
RB_OBJ_WRITTEN(self, Qundef, key);

/* vm_method.c:471：方法表 table_owner -> me */
RB_OBJ_WRITTEN(table_owner, Qundef, (VALUE)me);
```

第二个参数 `oldv`（"被替换掉的旧值"）在当前实现里**根本不用**，源码注释写得很直白
（`include/ruby/internal/gc.h:624`："not used in current Ruby"）。传 `Qundef` 就行。

`rb_gc_writebarrier_unprotect`（`gc.c:9143`）代价明显更高，因为它要把对象从分代体系里摘出去：

```text
老对象  → RVALUE_DEMOTE（降代、清 age、清 uncollectible）→ gc_mark_set → gc_remember_unprotected（gc.c:6975）
任何对象 → 打 wb_unprotected 位
```

摘出去之后，这个对象每轮 minor GC 都会被扫（`rgengc_rememberset_mark` 里那个
`uncollectible_bits & wb_unprotected_bits` 就是它），换来的好处是：C 代码可以随便改它的字段。

## 6. 谁真的在调用：热路径上的那几个位置

写屏障不是"偶尔"才发生，它就在最常见的操作里：

| 操作 | 位置 |
| --- | --- |
| `obj.@ivar = val`（IC 命中） | `vm_insnhelper.c:1464` `RB_OBJ_WRITE(obj, &ivtbl->as.shape.ivptr[index], val)`，函数是 `vm_setivar`（`vm_insnhelper.c:1472`） |
| `rb_ivar_set` / 类变量 / 常量表 | `variable.c` 里 10 处 `RB_OBJ_WRITE` |
| 数组元素 | `array.c` 6 处 |
| Hash | `hash.c`：3 处 `RB_OBJ_WRITE` + 7 处 `RB_OBJ_WRITTEN`（`st_table` 存的路径只能事后声明） |
| 方法表 / ISeq 引用 | `vm_insnhelper.c:1998`、`vm_method.c:724` 一带 |

这些位置要么在 VM 指令循环里，要么在 `rb_ary_push` 里，所以 `RB_OBJ_WRITE` 必须是能内联的
（宏 + `static inline`），真正的慢路径 `rb_gc_writebarrier` 才是 `NOINLINE` 的外部函数。

## 7. "受限"在哪：WB 保护位

写屏障不能白付。CRuby 只给"确定安全"的类型打上 `RUBY_FL_WB_PROTECTED`：

```c
/* gc.c:3155，TypedData 的创建路径 */
bool wb_protected = (type->flags & RUBY_FL_WB_PROTECTED) || !type->function.dmark;
```

翻译成规则：

- 内置类型（`T_OBJECT`/`T_ARRAY`/`T_HASH`/`T_STRING`/`T_STRUCT`…）**都有**保护位；
- **C 扩展的 `T_DATA`**：声明了 `RUBY_TYPED_WB_PROTECTED` 才有；**没有 `dmark` 也算有**（没东西可标，
  天然安全）；有 `dmark` 又没声明，就是 wb-unprotected；
- wb-unprotected 的对象在创建时就被打上位（`newobj_init` 里的 `MARK_IN_BITMAP(GET_HEAP_WB_UNPROTECTED_BITS(obj), obj)`，
  `gc.c:2580` 起）。

这个集合有上限：`old_objects × 1%`（`gc.c:366`、`gc.c:8531`），一超就强制 major GC。
所以**大量未声明 WB 保护的 C 扩展会让 GC 退化成"几乎每次都全堆"**：

```text
$ ruby -e 'p GC.stat.slice(:remembered_wb_unprotected_objects, :remembered_wb_unprotected_objects_limit)'
{:remembered_wb_unprotected_objects=>0, :remembered_wb_unprotected_objects_limit=>90}
```

## 8. 三个能直接看见屏障的观测点

### 8.1 `ObjectSpace.dump` 的状态位

```text
$ ruby -robjspace -e 'o = Object.new; puts ObjectSpace.dump(o)'
{"type":"OBJECT", "slot_size":40, "flags":{"wb_protected":true}}

$ ruby -robjspace -e 'o=Object.new; 4.times{GC.start}; puts ObjectSpace.dump(o)'
{"type":"OBJECT", "slot_size":40, "flags":{"wb_protected":true, "old":true, "uncollectible":true, "marked":true}}
```

| flag | 来自 | 含义 |
| --- | --- | --- |
| `wb_protected` | `RUBY_FL_WB_PROTECTED` | 它的引用写入会被 barrier 抓住 |
| `old` | `age == RVALUE_OLD_AGE` | 已晋升，minor GC 不会回收它（但会按 remembered set 重扫） |
| `marked` | `mark_bits` | 最近一次标记把它涂黑了（存活） |
| `uncollectible` | `uncollectible_bits` | 本轮标记中不允许被回收（如正在被 C 代码持有） |

### 8.2 `GC.verify_internal_consistency`：唯一能确定抓到漏屏障的检查

`check_generation_i`（`gc.c:7969`）会对每一对"可达的父子引用"做判定：

```c
if (!RVALUE_OLD_P(child)) {
    if (!RVALUE_REMEMBERED(parent) && !RVALUE_REMEMBERED(child) && !RVALUE_UNCOLLECTIBLE(child)) {
        fprintf(stderr, "verify_internal_consistency_reachable_i: WB miss (O->Y) %s -> %s\n", ...);
        data->err_count++;
    }
}
```

公共入口是 `GC.verify_internal_consistency`（`gc.c:8183`）：老对象指向年轻对象，却既没记进
remembered set、也不在 uncollectible 集合里——那就是漏了一次屏障。

这条检查在**发布版**里也在（不是只有 `RGENGC_CHECK_MODE` 才有），代价是它要做一次全堆标记 + 全堆遍历。
所以正确用法是"测试里跑一次"，而不是运行时开着。

### 8.3 一次真实漏屏障的全程

用一个约 50 行的 C 扩展（`ruby-gc-notes/lab/wb_ext/`）就能把上面三点串起来。关键部分：

```c
typedef struct { VALUE v; } wbdemo_t;
static void wbdemo_mark(void *p) { wbdemo_t *d = p; rb_gc_mark(d->v); }
static const rb_data_type_t wbdemo_type = {
    "WBDemo", { wbdemo_mark, RUBY_TYPED_DEFAULT_FREE, wbdemo_size, },
    0, 0, RUBY_TYPED_WB_PROTECTED
};

static VALUE wbdemo_set_raw(VALUE self, VALUE v) {      /* 错误示范 */
    wbdemo_t *d; TypedData_Get_Struct(self, wbdemo_t, &wbdemo_type, d);
    d->v = v;                                            /* 少了一次 RB_OBJ_WRITE */
    return v;
}
```

实验脚本：`ruby ruby-gc-notes/lab/wb_demo.rb`（自己在 `wb_ext/` 里 `extconf.rb` + `make`，
三个 case 各起一个子进程跑）。

**第一步：把容器晋升成老对象，再塞一个新生字符串。** `GC.verify_internal_consistency` 立刻报（实测输出）：

```text
verify_internal_consistency_reachable_i: WB miss (O->Y) WBDemo -> T_STRING
ruby-gc-notes/lab/wb_demo.rb:48: [BUG] gc_verify_internal_consistency: found internal inconsistency.
```

**第二步：不检查，直接跑一次 minor GC。** `box` 已老、又没被 remember，minor GC 不会重扫它，
那个字符串就被回收了。之后会看到两种结果之一，取决于惰性清扫与槽位复用的先后：

```text
# (a) 槽位先被别的东西复用：静默读到别人的对象（实测）
读到: []（原本是 "young-value"）

# (b) major 在复用之前跑到 dmark：直接 abort（另一种分配模式下实测）
<OBJ_INFO:gc_mark_ptr@gc.c:7072> 0x00007f7c2e19ff58 [0 M    ] T_NONE
[BUG] try to mark T_NONE object
```

(a) 比 (b) 危险得多：程序不崩，只是某个字段的值在某次 GC 之后悄悄变成了另一个对象。

把同一个写入换成 `RB_OBJ_WRITE(self, &d->v, v)`，两件事同时消失：`verify` 不吭声，
minor GC 之后 `box.get` 仍然是那个字符串。

## 9. 代价：按"对象 × GC 周期"计费

用 `instance_variable_set` 压 500 万次（本机 i7-10700，ruby 3.3.8，取三次最好值）：

| 写入 | ns/op |
| --- | --- |
| `young ← young`（第一道门后直接返回） | 49.4 |
| `old ← old`（老→老，不做任何事） | 52.0 |
| `old ← nil`（特殊常量，连函数都没进） | 47.2 |
| `old ← young`（已 remembered，只查一次位） | 51.6 |

四行都在噪声范围内——**稳态下屏障的开销看不见**，因为同一个老对象只会在第一次付出代价。

把"第一次"单独量出来（每轮 minor GC 都清掉 remembered 位，500 个老对象各写一次，200 轮）：

```text
baseline（只做 minor GC，不写）  9.5 ms
with writes                    18.1 ms
→ 每次"写入 + 首次置位 + 拿 VM 锁" ≈ 86 ns
```

减掉稳态写入本身约 50 ns，**首次屏障 ≈ 35 ns**：一次 `RB_VM_LOCK_ENTER_NO_BARRIER` 加一次
`MARK_IN_BITMAP`。这解释了为什么"给一个老缓存对象反复塞新值"不是性能问题，而"每次写都换一个
新的老容器"才是。

代价真正会爆的地方是增量标记期间：那条路径要拿 VM 锁（`gc.c:9126`），而它只在 major GC 的
标记阶段开启——也就是"GC 正在跑的时候，你的代码还在往老对象里写新东西"。

## 10. C 扩展的六条规则

1. **只有"每次写都走 `RB_OBJ_WRITE`/`RB_OBJ_WRITTEN`"的 `T_DATA` 才能声明 `RUBY_TYPED_WB_PROTECTED`**。
   声明了又漏写，就是 8.3 的悬垂指针；不声明最多是慢（每轮 minor GC 都扫它）。
2. **裸赋值 `d->slot = v` 只有一种合法情况：`v` 是特殊常量**（`nil`/Integer/Symbol…）。
3. **`dmark` 里只能 `rb_gc_mark`**，不要在 `dmark` 里改引用图（标记期间改图 = 自己给自己制造增量屏障）。
4. **malloc 出来的结构体不是屏障的对象**。屏障只认 RVALUE 内部的 slot；C 堆里的引用靠 `dmark`
   里的 `rb_gc_mark` 保命。这也是"为什么 `RB_OBJ_WRITE` 的 `slot` 参数必须指向 RVALUE 内部"。
5. **批量写入后补一次 `RB_OBJ_WRITTEN`**，尤其是 `memcpy` / `st_insert` / 裸指针循环写之后。
6. **测试里加一行 `GC.verify_internal_consistency`**（或者只对新建对象 `4.times { GC.start }` 再 verify），
   这是唯一能在 CI 里确定抓到 O->Y 漏屏障的手段。

顺带区分两个常被混用的东西：

- `RB_OBJ_WB_UNPROTECT(obj)` 是"**放弃**屏障"（对象从此每轮被扫）；
- `RB_GC_GUARD(v)` 是"**保住**局部变量"（防止编译器把最后一个引用优化掉），与屏障无关。

## 11. 自测

1. 为什么 `T_STRING` 的字节内容不需要在标记阶段处理？
   <details><summary>答案</summary>

   `T_STRING` 的载荷（字符数组）不是 Ruby 对象，不存在"引用其他对象"的语义；标记只需处理
   slot 里那 40 字节头中的引用（如 ivar）。字符串载荷占的是 malloc 账，扫的是"是否释放"，
   不是"是否可达"。

   </details>

2. 一个 C 扩展没有声明 `RUBY_TYPED_WB_PROTECTED`，会付什么代价？
   <details><summary>答案</summary>

   它创建的对象进 `uncollectible_wb_unprotected_objects` 列表，每次 minor GC 都要被全量标记
   （无法靠写屏障增量感知）。列表超过老对象数的 1% 就强制 major GC，于是分代优化基本失效。

   </details>

3. `old = Object.new` 之后立刻 `old.instance_variable_set(:@x, Object.new)`，会触发屏障吗？
   <details><summary>答案</summary>

   不会。第一道门看的是值（不是特殊常量，通过），第二道门看的是代：`old` 还没晋升（age < 3），
   所以 `!RVALUE_OLD_P(a)` 直接返回。**屏障只关心"老 → 年轻"这一种边**，这正是"分代"两个字的含义。

   </details>

4. 为什么 `RB_OBJ_WRITE` 是先写 slot、再做屏障，而不是反过来？
   <details><summary>答案</summary>

   增量屏障会立刻 `gc_mark_from(objspace, b, a)`，把 `b` 连同它的孩子一起涂灰。如果先涂后写，
   标记器可能在 slot 还是旧值时就读到它（并发/中断点），或者在 `b` 被标记后、写入前发生一次
   pause 让 `a` 被当作"已经处理完"。先写保证"看到 slot 的那一刻，屏障的结论已经成立"。

   </details>

5. 同一个老对象在一个 minor 周期里被写 10000 次（每次都是新的年轻对象），屏障付几次代价？
   <details><summary>答案</summary>

   一次。`rgengc_remember` 里 `RVALUE_REMEMBERED(a)` 已经是真，后面 9999 次只是读一位就返回。
   `remembered_bits` 在 minor GC 的 `rgengc_rememberset_mark` 里被清零，下一轮重新计。
   所以"每次写都换一个新的老容器"才是最坏情况。

   </details>

6. `GC.verify_internal_consistency` 报 `WB miss (O->Y)`，但代码里明明调用了 `RB_OBJ_WRITE`。
   最可能的原因是什么？
   <details><summary>答案</summary>

   传错了 `old`。屏障记的是 `old`，而 minor GC 重扫的也是 `old`。如果 `old` 传成了别的对象
   （甚至 `self` 而实际容器是另一个结构体），被记住的是无关对象，真正持有引用的容器仍是干净的，
   verify 就会在那条边上报错。其次是 `slot` 指向了别处（屏障记到了别的槽位上）。

   </details>

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@v3_3_8`](https://github.com/ruby/ruby/tree/v3_3_8)（CRuby 3.3.8）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `include/ruby/internal/gc.h` | L619、L624、L631、L646、L804 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/include/ruby/internal/gc.h#L619) |
| `gc.c` | L366、L1053、L1104、L2580、L6966、L7208、L7329、L7969、L8183、L8316、L8531、L8908、L8976、L9048、L9083、L9087、L9089、L9105、L9116、L9126、L9143 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/gc.c#L366) |
| `vm_insnhelper.c` | L1464、L1472、L1998 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/vm_insnhelper.c#L1464) |
| `vm_method.c` | L724 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/vm_method.c#L724) |

<!-- source-index:end -->