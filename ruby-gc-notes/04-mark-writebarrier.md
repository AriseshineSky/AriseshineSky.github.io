# 04 · 标记与写屏障：RGenGC 的两个核心机制

> 对照 CRuby **v3.3.8**：`gc.c:6966`（`gc_mark_set`）、`7054`（`gc_mark_ptr`）、
> `7329`（`gc_mark_children`）、`8316/8820/8845/8443`（增量标记四函数）、
> `9083/9105`（写屏障）、`3155`（WB 保护位判定）。

标记回答了"哪些对象活着"，写屏障回答了"分代/增量之后，怎么保证没漏标"。这两个机制合起来
就是 **RGenGC**（Restricted Generational GC）——"受限"的意思是：只有一部分类型能用分代优化。

## 1. 三色标记在 CRuby 里长什么样

经典三色（白/灰/黑）并没有单独的状态字段，而是**页上的两个 bitmap**：

| 状态 | 表示 | 位置 |
| --- | --- | --- |
| 白（未访问） | 两个 bit 都为 0 | — |
| 灰（已发现，待扫描其引用） | `marking_bits` 置位 | `struct heap_page` |
| 黑（已扫描完） | `mark_bits` 置位 | 同上 |

置位函数只有一个入口：

```c
/* gc.c:6966，简化 */
static bool
gc_mark_set(rb_objspace_t *objspace, VALUE obj)
{
    /* 若已是 black（mark_bits）直接返回 false：
       「已经处理过」，调用方据此避免重复入栈 */
}
```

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
必须有写屏障。

## 3. 写屏障：分代 GC 必须付的税

没有写屏障时，下面这个经典错误就会漏标：

```ruby
@cache[key] = Object.new      # 老对象（黑）突然指向了一个新生对象（白）
```

如果此时正在增量标记（或正在做 minor GC，老对象根本不扫），新对象就会被漏掉、被误回收。
CRuby 的解法是**两次保险**：

1. **把老对象重新涂灰**（`gc_mark_set_parent`，`gc.c:7208`）——增量标记期间的 barrier；
2. **记住这页脏了**：置 `page->remembered_bits` 里对应位，minor GC 时把这些页里的老对象
   当作"根"再扫一遍（`remembered` = 记住集）。

入口是赋值宏 `RB_OBJ_WRITE(old, slot, new)`，最终落到：

```c
/* gc.c:9083 / 9105 */
static void gc_writebarrier_incremental(VALUE a, VALUE b, rb_objspace_t *objspace);
void rb_gc_writebarrier(VALUE a, VALUE b)
{
    /* 若 a 是「未受保护」的老对象 → 记进 remembered_wb_unprotected_objects
       若 a 有 WB 保护位 → 置页上的 remembered bit
       若正在增量标记 → 顺便把 b 涂灰 */
}
```

## 4. "受限"在哪：WB 保护位

写屏障不能白付。CRuby 只给"确定安全"的类型打上 `RUBY_FL_WB_PROTECTED`：

```c
/* gc.c:3155 */
bool wb_protected = (type->flags & RUBY_FL_WB_PROTECTED) || !type->function.dmark;
```

翻译成规则：

- 内置类型（`T_OBJECT`/`T_ARRAY`/`T_HASH`/`T_STRING`/`T_STRUCT`…）**都有**保护位——
  它们的引用写入都经过 `RB_OBJ_WRITE`，能被 barrier 抓住；
- **C 扩展的 `T_DATA`**：只有声明了 `RUBY_TYPED_WB_PROTECTED` 才有保护位；否则进
  `uncollectible_wb_unprotected_objects` 列表，**每次 minor GC 都要全量标记它们**（因为没法
  知道它们什么时候偷偷改了引用）。

这个列表有上限：`old_objects × 1%`（`gc.c:363–366`、`8531–8538`），一超就强制 major GC。
所以**大量未声明 WB 保护的 C 扩展会让 GC 退化成"几乎每次都全堆"**——这是排查 Ruby GC
性能问题时最值得先看的一项：

```text
$ ruby -e 'p GC.stat.slice(:remembered_wb_unprotected_objects, :remembered_wb_unprotected_objects_limit)'
{:remembered_wb_unprotected_objects=>0, :remembered_wb_unprotected_objects_limit=>90}
```

## 5. 实测：对象的状态位

```text
$ ruby -robjspace -e 'o = Object.new; puts ObjectSpace.dump(o)'
{"type":"OBJECT", "slot_size":40, "flags":{"wb_protected":true}}

$ ruby -robjspace -e 'o=Object.new; 4.times{GC.start}; puts ObjectSpace.dump(o)'
{"type":"OBJECT", "slot_size":40, "flags":{"wb_protected":true, "old":true, "uncollectible":true, "marked":true}}
```

四个 flag 正好对应本篇的三件事：

| flag | 来自 | 含义 |
| --- | --- | --- |
| `wb_protected` | `RUBY_FL_WB_PROTECTED` | 它的引用写入会被 barrier 抓住 |
| `old` | `age == RVALUE_OLD_AGE` | 已晋升，minor GC 不会回收它（但会按 remembered set 重扫） |
| `marked` | `mark_bits` | 最近一次标记把它涂黑了（存活） |
| `uncollectible` | `uncollectible_bits` | 本轮标记中不允许被回收（如正在被 C 代码持有） |

## 6. 自测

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
