# 第 4 章 · ISeq 的生命周期：C 层怎么分配、标记、释放这份字节码

> 对照 **CRuby master**，`ruby 4.1.0dev (2026-11-02T08:40:53Z master e83592ba14)`（本机 `~/src/ruby`）。
> `iseq.c` / `vm_core.h` 行号以该 commit 为准。
> 系列导航：[CRuby 源码笔记](./README.md)；执行侧见[第 3 章](./03-bytecode.md)，序列化见[第 2 章 §6](./02-lex-parse-iseq.md)。

第 3 章讲的是"字节码怎么跑"（`iseq_encoded`、dispatch、操作数）。这一章讲**它归谁管**：
一块 iseq 由几个 malloc 块组成、GC 怎么知道哪些字是对象、什么时候释放、占多少内存。
读完你会对 `iseq_memsize` 里的每一项都心里有数——因为那张表就是"分配清单"的另一面。

## 4.1 对象模型：40 字节的 imemo 加一块外部 body

```c
/* vm_core.h:610 */
struct rb_iseq_struct {
    VALUE flags;                          /* 1：ISEQ_TRANSLATED 等 */
    struct rb_iseq_constant_body *body;   /* 2：真正的常量体，malloc 出来 */
    union {                               /* 3,4：编译期/运行期二选一 */
        struct iseq_compile_data *compile_data;   /* 编译期临时数据 */
        struct { VALUE obj; int index; } loader;  /* 加载二进制时 */
        struct { unsigned int local_hooks_cnt;
                 rb_event_flag_t global_trace_events; } exec;  /* 运行期 hook */
    } aux;
};
```

关键点：**ISeq 不是一个"大对象"，而是"一个小对象 + 一块外部内存"**。

- 对象本身是 **`T_IMEMO`**（`imemo_iseq = 7`，`internal/imemo.h:40`），只占 40 字节的 slot；
- `body` 由 `rb_iseq_constant_body_alloc()` 用 `ZALLOC` 分配（`iseq.c:655`），
  里面放指令数组、行号表、局部变量表、catch table 等**大小随代码变化**的东西；
- `aux` 是 union：编译期指向 `compile_data`，编译完释放；运行期复用为 hook 计数。

实测（`ObjectSpace.dump`）能直接看到这个二元结构：

```text
{"type":"DATA", "struct":"T_IMEMO/iseq", "slot_size":40, "memsize":528,
 "flags":{"wb_protected":true}, "references":["0x..."]}
```

`slot_size:40` 是那个 imemo；`memsize:528` 是 imemo + body + 各附属数组的总和；
`references` 里的地址就是 body 链出去的附属块。

## 4.2 分配：`iseq_alloc()` 只做两件事

```c
/* iseq.c:662 */
static rb_iseq_t *
iseq_alloc(void)
{
    rb_iseq_t *iseq = iseq_imemo_alloc();          /* T_IMEMO 对象 */
    ISEQ_BODY(iseq) = rb_iseq_constant_body_alloc(); /* ZALLOC body */
    return iseq;
}
```

`body` 之后的内容都是**按需追加**的。把 `rb_iseq_free()`（`iseq.c:188`）与
`rb_iseq_memsize()`（`iseq.c:587`）对着读，就得到完整的"附属块清单"：

| 分配的东西 | 谁用它 | 大小怎么定 |
| --- | --- | --- |
| `body->iseq_encoded` | 指令流（`VALUE` 数组，含操作数） | `iseq_size × sizeof(VALUE)` |
| `body->insns_info.body` / `node_ids` / `positions_or_succ_index_table` | 行号、事件、节点 id | 按指令数 |
| `body->is_entries` | 内联缓存：IC / IVC / ICVARC / ISE 连续排列 | `ic_size + ivc_size + icvarc_size + ise_size` |
| `body->call_data` | 每条 `send` 的 `CALL_DATA`（ci + cc） | `ci_size` |
| `body->catch_table` | `rescue`/`ensure`/`break` 的跳转表 | `iseq_catch_table_bytes(size)` |
| `body->param.opt_table` | 可选参数的跳转表 | `opt_num + 1` |
| `body->mark_bits` | **GC 位图**：哪些字是对象引用（见 4.3） | `ISEQ_MBITS_BUFLEN(iseq_size)` |
| `body->local_table` / `lvar_states` | 局部变量名与状态 | `local_table_size` |
| `body->variable`（CAS 惰性建） | `script_lines` / `coverage` / `original_iseq` | 固定结构 |
| `body->param.keyword` | 关键字参数表与默认值 | 按参数个数 |
| `body->outer_variables` | 外层局部变量（block 捕获） | id table |
| `aux.compile_data` | 编译期临时数据 | 编译完 `compile_data_free` |

`rb_iseq_free()` 里逐项 `SIZED_FREE_N(...)` 就是这张表的镜像——**分配与释放严格对称**，
这也是排查 iseq 泄漏时最该对照的两段代码。

## 4.3 GC 怎么知道 `iseq_encoded` 里哪个字是对象

这是 C 层管理最精妙的一处。`iseq_encoded` 是一个 `VALUE` 数组，但每个字可能是：

- opcode 编号（小整数）
- 整数操作数（局部变量下标、跳转偏移）
- **真正的对象引用**（`putobject` 的常量、`putstring` 的字符串、`send` 的 `CALL_DATA`）

GC 不能逐个猜，于是编译期就在 `mark_bits` 里打好标记（`iseq.h:22-25`）：

```c
#define ISEQ_MBITS_SIZE      sizeof(iseq_bits_t)
#define ISEQ_MBITS_SET(buf,i)   (buf[(i)/BITS] |= ((iseq_bits_t)1 << ((i)%BITS)))
```

标记时只扫置位的字：

```c
/* iseq.c:387，节选 rb_iseq_mark_and_move_each_body_value */
if (body->mark_bits.list) {
    if (ISEQ_MBITS_BUFLEN(size) == 1)
        iseq_scan_bits(ctx, 0, body->mark_bits.single, code, original_iseq);
    else
        for (i...) iseq_scan_bits(ctx, i, body->mark_bits.list[i], code, original_iseq);
}
```

**所以"字节码里的对象"有两个身份**：执行时它就是一个操作数（`GET_OPERAND`），
GC 时它是"位图里标了 1 的那一格"。忘了打位图 → 对象被误回收；多打 → 泄漏。

同一段函数还负责标记三类内联缓存，注意它们的语义差别：

| 缓存 | 标记什么 | 为什么 |
| --- | --- | --- |
| IVC（inline constant cache） | **跳过** | 只存 `class_serial` 之类的整数，没有对象引用 |
| ICVARC | `icvarc->entry` | 指向 callable method entry |
| ISE（`once`） | `is->once.value` | 存的是已执行结果对象 |
| IC（call cache） | `ic->entry`（`rb_gc_mark_and_move_ptr_ctx`） | 指向 method entry，且压缩时要改指针 |

`rb_iseq_mark_and_move()`（`iseq.c:412`）这名字里的 **move** 很重要：iseq 的对象引用
是**可移动**的（compaction 时会被更新），所以这里用的是 `mark_and_move` 系列而非简单 `mark`。

## 4.4 释放：三条容易忽略的前置动作

`rb_iseq_free()` 在真正 free 之前先做三件事：

1. **清 IC 引用**：`iseq_clear_ic_references(iseq)`——缓存里可能还挂着 class/method entry；
2. **通知 JIT**：`ISEQ_TRANSLATED` 置位说明这段字节码被 YJIT 翻译过，
   要调 `rb_yjit_iseq_free()` 并把 `rb_yjit_live_iseq_count--`（ZJIT 同理）；
3. **释放 `original_iseq`**：trace/JIT 需要"原始指令副本"时存在 `body->variable->original_iseq`，
   这份也要清（`ISEQ_ORIGINAL_ISEQ_CLEAR`）。

然后才是那一长串 `SIZED_FREE_N`。顺序上先清"指向别处的引用"，再 free 自己的内存——
否则 GC 在并发场景下可能读到半释放的 iseq。

## 4.5 生命周期：编译期 → 运行期 → 回收

```text
编译期：compile_data（链表、标签、临时表）
   │  iseq_set_sequence 定位置、算栈深、编码进 iseq_encoded
   │  写 mark_bits / insns_info / catch_table / local_table
   ▼
运行期：body 只读；variable 惰性建（script_lines / coverage / original_iseq）
   │  YJIT 可能把 body 翻译成机器码（ISEQ_TRANSLATED）
   ▼
不可达：GC 扫到 imemo 对象 → rb_iseq_free() → 通知 JIT → 逐块 free
```

两个特例：

- **lazy load**：`USE_LAZY_LOAD` 打开时 `ISEQ_BODY(iseq)` 可以先为 `NULL`，
  第一次使用时 `rb_iseq_check()` 触发 `rb_iseq_complete()` 补全 body（`vm_core.h:636`）；
- **子 iseq 是独立对象**：`def` 的方法体、block 各有一份自己的 imemo + body，
  `to_binary`/`memsize` 都**不会自动包含子 iseq**（见 4.6 实测）。

## 4.6 实测：一个 iseq 到底占多少

```text
$ ruby -robjspace -e ' i = RubyVM::InstructionSequence.compile("1+2"); p ObjectSpace.memsize_of(i) '
528

$ ruby -robjspace -e '
  big = RubyVM::InstructionSequence.compile("def calc(a,b); x=a+b; y=x*2; [x,y].map{|v| v.to_s}; end")
  kids = []; big.each_child { |k| kids << k }
  p [big, kids].flatten.map { |i| [i.label, ObjectSpace.memsize_of(i)] }'
[["<compiled>", 496], ["calc", 896]]
```

要点：

- **顶层 496 + 子 896 = 1392**，而 `memsize_of(big)` 只报 496——想算整棵树必须
  自己 `each_child` 递归；
- 一个再简单的 iseq 也要 500 B 上下，因为 body、insns_info、ICs 都是按最小值分配的；
- C 方法没有 iseq：`RubyVM::InstructionSequence.of(Object.method(:puts))` 返回 `nil`。

分配量（本机）：

```text
50.times { RubyVM::InstructionSequence.compile("def m_N(a); a + 1; end") }
→ T_IMEMO +204 个，malloc_increase +98 544 B
```

**一次 `compile` 不是"一个 iseq"**：它会创建顶层 iseq、方法 iseq，以及若干 imemo
（callinfo/ment 之类），平均下来每次编译约 2 KB。跑完 GC 后 `T_IMEMO` 会回落到基线，
说明匿名 iseq 被正常回收——这正是 4.4 那条释放路径在工作。

## 4.7 和第 3 章的分工

| 问题 | 去哪一章 | 关键结构 |
| --- | --- | --- |
| 字节码长什么样、怎么执行 | 第 3 章 | `iseq_encoded`、dispatch、`CALL_DATA` |
| 字节码归谁管、占多少、怎么回收 | **本章** | `rb_iseq_struct.body`、`mark_bits`、`is_entries`、`rb_iseq_memsize` |
| 怎么存盘、怎么校验版本 | 第 2 章 §6 | `YARB` 头、`load_from_binary` |

一句话：**执行看 `iseq_encoded`，管理看 `body` + 位图 + 分配清单**。

## 4.8 自测

1. `ObjectSpace.memsize_of(iseq)` 为什么小于"整棵 iseq 树"的总和？怎么补全？
2. `iseq_encoded` 里混着 opcode、整数和对象指针，GC 靠什么区分？如果编译期忘了设那一位，会发生什么？
3. 为什么 `rb_iseq_free` 要先 `iseq_clear_ic_references` 再 free，而不是直接 free？
4. YJIT 打开时，一个 iseq 被回收多了哪两步？`ISEQ_TRANSLATED` 是谁置的？

## 延伸

- [第 3 章](./03-bytecode.md)：`iseq_encoded` 的三层结构与 dispatch 循环
- [第 2 章](./02-lex-parse-iseq.md)：`to_binary` 的 `YARB` 头与版本校验
- 源码顺序建议：`iseq_alloc`（662）→ `rb_iseq_constant_body_alloc`（655）→
  `rb_iseq_mark_and_move`（412）→ `rb_iseq_free`（188）→ `rb_iseq_memsize`（587）→
  `iseq.h:22`（`ISEQ_MBITS_*`）
