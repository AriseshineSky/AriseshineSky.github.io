# 09 · finalizer、WeakMap 与“快死的对象”

> 对照 CRuby **v3.3.8**：`gc.c:854`（finalizer_table）、`gc.c:4263`（rb_define_finalizer_no_check）、
> `gc.c:4533`（gc_finalize_deferred）、`weakmap.c:103`（rb_gc_mark_weak）。

前八篇讲“怎么找出活人”。这一篇讲“死人的遗言”：**对象已经被判死，但它的字节还没（或刚刚）被收回**
的那一小段窗口。四个机制都活在这个窗口里：

| 机制 | 谁被“弱”掉 | 真正清理/执行的时刻 |
| --- | --- | --- |
| `ObjectSpace.define_finalizer` | 无（对象被标成 zombie，slot 暂不归还） | GC 结束后，postponed job 在中断检查点跑 |
| `ObjectSpace::WeakMap` | key **和** value | 标记末尾写 `Qundef`，下一次遍历时删条目 |
| `ObjectSpace::WeakKeyMap` | 只有 key（value 是强引用） | 同上 |
| `WeakRef` | 一层 `WeakMap` + `Delegator` | 调用转发时查 map，查不到抛 `RefError` |

共同点：它们都**不是**“对象死了立刻通知你”，而是“GC 说它死了，然后某个更晚的时刻才轮到你的代码”。
把这句话记住，这一篇剩下的都只是它的推论。

## 1. finalizer 存在哪里：一张 `st_table` + 对象上的一个 flag

两个数据结构，别再混：

| 结构 | 内容 | 什么时候写 | 什么时候删 |
| --- | --- | --- | --- |
| `finalizer_table`（`gc.c:854`） | `obj -> [callable, ...]`，普通 `st_table` | `define_finalizer` 时 | finalizer 真正执行时 `st_delete`（`gc.c:4475`） |
| `heap_pages_deferred_final`（就是 `objspace->heap_pages.deferred_final`） | 待执行的 zombie 单向链表 | sweep 发现 `FL_FINALIZE` 时 | `finalize_deferred_heap_pages` 原子取空（`gc.c:4515`） |

`rb_define_finalizer_no_check`（`gc.c:4263`）做四件事：打位（`gc.c:4269`）、查重（`gc.c:4279`）、
追加（`gc.c:4288`）、首次插入（`gc.c:4293`）。逐行看：

```c
RBASIC(obj)->flags |= FL_FINALIZE;      /* 1. 打位，sweep 时就靠它认出“别回收” */

if (st_lookup(finalizer_table, obj, &data)) {   /* 2. 已有数组 */
    for (i = 0; i < len; i++) {                 /*    线性查重 */
        if (rb_equal(recv, block)) { block = recv; goto end; }
    }
    rb_ary_push(table, block);                  /* 3. 不同就追加 */
}
else {
    table = rb_ary_new3(1, block);
    RBASIC_CLEAR_CLASS(table);                  /*    内部数组不属于任何类 */
    st_add_direct(finalizer_table, obj, table); /* 4. 首次插入 */
}
```

两个容易忽略的点：

- 查重用 `rb_equal`，所以**同一个 callable 对象重复定义只留一份**；不同对象即使 `==` 也各留一份。
- `RBASIC_CLEAR_CLASS(table)`：这个数组是 GC 自己用的，清掉 class 免得被 `ObjectSpace.each_object`
  之类的遍历看到、也免得被单例方法污染。

Ruby 层的入口 `define_final`（`gc.c:4364`）额外做两道检查：`should_be_finalizable`（`FL_ABLE` +
`rb_check_frozen`）和 `should_be_callable`。实测：

```text
ObjectSpace.define_finalizer(Object.new.freeze, Rec.new)  # FrozenError
ObjectSpace.define_finalizer(1, Rec.new)                  # ArgumentError: cannot define finalizer for Integer
```

**对象是什么时候“进表”的？** 定义时就进 `finalizer_table` 了；sweep 时进的是那条 zombie 链表。
`obj_free`（`gc.c:3522`）在释放一个 slot 的最后一刻才检查这个位（`gc.c:3816` → `gc.c:3817`）：

```c
if (FL_TEST(obj, FL_FINALIZE)) {
    make_zombie(objspace, obj, 0, 0);   /* 变成 T_ZOMBIE，挂进链表 */
    return FALSE;                       /* FALSE = 这个 slot 别加进 freelist */
}
```

`make_zombie`（`gc.c:3434`）把对象自己的 `flags` 改写成 `T_ZOMBIE`（`gc.c:3437`）——**注意它已经不
是原来的对象了**，原类型信息在这一刻就丢了；然后 CAS 进链表（`gc.c:3443`），并给两个计数器加一：
`page->final_slots++` 和 `heap_pages_final_slots++`（`gc.c:3447`、`gc.c:3448`）。后者就是你读到的
`GC.stat[:heap_final_slots]`（`gc.c:11579`）。

所以“带 finalizer 的对象多占内存”是真的：它在 finalizer 跑完之前一直占着一个 slot，而这个 slot
不算 free 也不算 live —— `objspace_live_slots` 里要减掉它。

`rb_undefine_finalizer`（`gc.c:4233`）是唯一的反向操作，两行：`st_delete` + `FL_UNSET(FL_FINALIZE)`。
注意它**不会**影响已经成 zombie 的对象（那个已经不在表里了）。

同一对象多次 define 的实测顺序（`Rec` 带 `@tag`，`same` 是同一个 callable 对象）：

```ruby
o = Object.new
ObjectSpace.define_finalizer(o, Rec.new(:a))     # => [0, #<Rec @tag=:a>]
ObjectSpace.define_finalizer(o, Rec.new(:b))
ObjectSpace.define_finalizer(o, Rec.new(:a))     # 另一个实例，tag 相同，不算重复
o2 = Object.new
ObjectSpace.define_finalizer(o2, same)
ObjectSpace.define_finalizer(o2, same)           # 同一个对象，被查重掉
```

```text
ran: [:a, :b, :a, :same]
```

## 2. 为什么不能在 sweep 里直接跑 Ruby 代码

sweep 期间的主线程状态是这样的：`gc_enter` 的临界区还没退，对象图一半已经断了（`obj_free` 已经把
`T_STRING` 的缓冲 `free` 掉、`T_ARRAY` 的 malloc 载荷还了），freelist 正在被逐页改写。这时候跑 Ruby
代码意味着：

1. **可能分配** → 分配路径看到 `is_lazy_sweeping` 就会去扫页 → 在正在扫的页上重入 sweep；
2. **可能抛异常** → sweep 没有 tag，一抛就把 `gc_mode` 卡在 `gc_mode_sweeping`；
3. **可能调 `GC.start`** → 直接重入 GC。

所以 CRuby 把它切成两段：sweep 只做“登记”，执行交给 postponed job。完整时序：

```text
gc_sweep_page (`gc.c:5721`)
  └─ obj_free 看到 FL_FINALIZE (`gc.c:3816`)
       └─ make_zombie (`gc.c:3434`)
            ├─ flags = T_ZOMBIE (`gc.c:3437`)
            ├─ CAS 进 heap_pages_deferred_final (`gc.c:3443`)
            └─ page->final_slots++ / heap_pages_final_slots++ (`gc.c:3447`)
  └─ 这一页扫完： if (heap_pages_deferred_final && !finalizing) (`gc.c:5790`)
       └─ if (th)  ← 没有线程就不登记 (`gc.c:5792`)
            └─ gc_finalize_deferred_register (`gc.c:4543`)
                 └─ rb_postponed_job_trigger (`vm_trace.c:1785`)
                      └─ 置 POSTPONED_JOB_INTERRUPT 位 (`vm_trace.c:1791`)

───── 这里 GC 已经结束：state 变回 :none ─────

下一次中断检查点：rb_threadptr_execute_interrupts (`thread.c:2428`)
  └─ if (postponed_job_interrupt) rb_postponed_job_flush (`thread.c:2438`)
       （实现在 `vm_trace.c:1822`）
       └─ gc_finalize_deferred (`gc.c:4533`)
            ├─ if (ATOMIC_EXCHANGE(finalizing, 1)) return;  ← 防重入 (`gc.c:4536`)
            └─ finalize_deferred (`gc.c:4524`)
                 ├─ interrupt_mask |= PENDING_INTERRUPT_MASK     (`gc.c:4527`)
                 └─ finalize_deferred_heap_pages (`gc.c:4515`)
                      └─ while (原子取空链表) → finalize_list (`gc.c:4481`)
                           ├─ run_final (`gc.c:4466`)
                           │    ├─ dfree(data)          ← 纯 C，先跑
                           │    └─ st_delete + run_finalizer (`gc.c:4424`)
                           │         └─ EC_PUSH_TAG 捕异常
                           └─ 之后才 page->final_slots-- / 归还 slot (`gc.c:4503`)
```

“延迟到什么时候”有三个必要条件，缺一个就不跑：

1. **那页已经被扫**。惰性清扫时 `gc_sweep` 只对每个 size pool 推一次 `gc_sweep_step`（`gc.c:6026`），
   剩下的靠分配路径的 `gc_sweep_continue`（`gc.c:6111`）。页没扫 → 没有 zombie → 谈不上执行。
2. **有当前线程**（`gc.c:5792` 的 `if (th)`）。GC 发生在没有 `GET_THREAD()` 的上下文里时，这一轮
   根本不会登记 postponed job，只能等 exit。
3. **到达中断检查点**：方法调用返回、循环回边、`Thread.pass`、阻塞操作。纯 C 的长循环里不会跑。

最关键的一点：`ec->interrupt_mask |= PENDING_INTERRUPT_MASK`（`gc.c:4527`）说明 finalize 期间
**pending interrupt 是被屏蔽的**，`finalizing` 原子位又挡住重入 —— 这是“finalizer 里不能依赖
Thread 调度语义”的根源。

实测（E1）：在 `GC.start` 前后各打一行，finalizer 里打印 `GC.count` / `state` / `heap_final_slots`：

```text
A: GC.start 之前
  [finalizer] GC.count=11 state=none heap_final_slots=1
B: GC.start 之后
```

三条结论一次读出：

- `state=none`：finalizer 跑的时候 GC 早已结束，不是“在 sweep 里跑”；
- `GC.count=11`：已经是本轮之后的计数；
- 但它打印在 `B` 之前 —— 因为 `GC.start` 这个 C 方法返回时立刻过了一次中断检查。所以准确的说法是
  **“在本条 Ruby 语句之后、下一条 Ruby 语句之前”**，而不是“GC 里”或“很久以后”。

`heap_final_slots=1` 也不是笔误：`finalize_list` 是先 `run_final` 再减计数（`gc.c:4503` 在
`run_final` 之后），所以 finalizer 内部读到的值包含它自己。批量跑时能看见它一路递减：

```text
fin#1  slots=22 state=none
fin#2  slots=21 state=none
...
fin#19 slots=4  state=none
fin#0  slots=3  state=none
after: slots=0
```

顺手还能看出两件事：`finalize_list` 是**链表头插**，所以执行顺序是逆序（`fin#0` 最后跑）；
`finalize_deferred_heap_pages` 是 `while` 循环直到链表空（`gc.c:4518`），所以 **finalizer 里再触发
GC 产生的新 zombie 会在同一轮被处理**。

## 3. 对象复活与 finalizer 链

**纯 Ruby 里几乎不可能“复活”。** finalizer 只拿到一个 `object_id`（`run_finalizer` 里
`saved.objid = rb_obj_id(obj)`），拿不到对象；而此刻对象的 `flags` 已经是 `T_ZOMBIE`
（`gc.c:3437`），`finalize_list` 跑完立刻把 slot 还给 freelist（`gc.c:4504`）。实测用
`ObjectSpace._id2ref(id)` 去捞：

```text
id recorded: true
id2ref raised: RangeError
```

想“复活”的唯一写法是让 finalizer 能碰到对象，而那必然是一条强引用，于是对象**根本不会死**。这才是
现实里真正会踩的坑：

```ruby
def make
  o = Object.new
  ObjectSpace.define_finalizer(o, proc { $ran += 1 })   # proc 捕获了整个局部作用域，包括 o
  o
end
```

```text
1. after GC: ran=0
2. main 结束
3. at_exit handler
4. finalizer（捕获了 o，只在退出时跑）
```

注意 `4` 排在 `3` 后面：**finalizer 在 at_exit 之后跑**（`rb_objspace_call_finalizer`，`gc.c:4635`）。
而且这里**一条警告都没有**。`rb_warn("finalizer references object to be finalized")`（`gc.c:4378`）
只在“block 的 receiver 就是被 finalize 的对象”时触发，也就是这种写法：

```ruby
class Bad
  def initialize
    ObjectSpace.define_finalizer(self, proc { ... })   # proc 的 self 就是 obj
  end
end
# => warning: finalizer references object to be finalized
```

捕获局部变量 `o` 不报警，但危害完全一样。所以官方推荐的写法是**把状态装进 callable 对象**，让
finalizer 的 `self` 既不是被 finalize 的对象、也不引用它（源码里的 `Remover` 例子，`gc.c:4341`）：

```ruby
class Res                                  # 只持有“状态”，不引用被 finalize 的对象
  def initialize(name) = @name = name
  def call(_id) = $stdout.print "closed ", @name, "\n"
end

class Good
  def initialize = ObjectSpace.define_finalizer(self, Res.new("good"))
end

class Bad
  def initialize
    ObjectSpace.define_finalizer(self, proc { $stdout.print "closed bad\n" })  # proc 捕获 self
  end
end

Good.new
Bad.new
GC.start(full_mark: true, immediate_sweep: true)
$stdout.print "--- 这一行出现在 good 之后 ---\n"
```

```text
warning: finalizer references object to be finalized
closed good
--- 这一行出现在 good 之后 ---
closed bad
```

`Good` 在 GC 时就跑了；`Bad` 拖到退出时才跑 —— 两者的差别只是 finalizer 有没有强引用被 finalize
的对象，而唯一的提示是定义时那行 warning（而且只有 `Bad` 这种 `self` 当 receiver 的写法才有）。

**finalizer 链（fork bomb）** 是这套机制最脏的一面：finalizer 里再造带 finalizer 的对象。

```ruby
class Spawner
  def initialize(log, depth) = (@log = log; @depth = depth)
  def call(_id)
    @log[0] += 1
    ObjectSpace.define_finalizer(Object.new, Spawner.new(@log, @depth + 1)) if @depth < 2
  end
end
```

```text
GC1: +16  累计 16  heap_final_slots=0
GC2: +16  累计 32  heap_final_slots=0
GC3: +16  累计 48  heap_final_slots=0
GC4: +0   累计 48  heap_final_slots=0
```

有界版本在第 4 轮收敛。把 `if @depth < 2` 去掉、改成每次无条件造 2 个，就会变成每轮 ×2，而且
**进程在 exit 阶段挂死**（我本机跑了 180 秒没退，只能 kill）。原因就在 `rb_objspace_call_finalizer`
里的这段（`gc.c:4652`）：

```c
while (finalizer_table->num_entries) {
    st_foreach(finalizer_table, force_chain_object, (st_data_t)&list);
    while (list) { run_finalizer(...); st_delete(...); }
}
```

exit 时 finalizer 表永远非空 → 死循环。一个 finalizer 造两个，就是标准的指数爆炸。

## 4. 为什么不能拿 finalizer 释放资源

CRuby 自己的注释就把话说死了（`gc.c:4359`）：finalization 不可预测，**除了进程退出时，永不保证执行**。
具体五条，每条都能实测：

| 问题 | 实测/源码 | 后果 |
| --- | --- | --- |
| 不知道何时跑 | 取决于扫页 + 中断检查点（第 2 节） | 文件句柄可能占住几分钟 |
| 可能完全不跑 | `exit!(0)` 直接 `_exit`，finalizer 一条都不跑 | 数据丢失 |
| 异常被吞 | `run_finalizer` 用 `EC_PUSH_TAG`（`gc.c:4424`），只 `rb_warn` | 进程 rc 仍是 0 |
| 拿不到对象 | 只给 `object_id` | 想做“自我清理”就得强引用自己 |
| 跨实现不一致 | JRuby/TruffleRuby 走 JVM 的 Reference/Cleaner | 时机、线程模型都不同 |

第 3 条值得单独看：异常在 finalizer 里 raise，进程照常退出，只有一行 warning，而且这行 warning
**默认就会打印**（`warn_exception_in_finalizer` 的后半句）——`$VERBOSE = nil` 才静音：

```text
<internal:gc>:39: warning: Exception in finalizer #<Boom:0x00007f48...>
a12_order.rb:3:in `call': boom (RuntimeError)
        from a12_order.rb:5:in `<main>'
rc=0
```

对比一下 C 层的 finalizer 就很清楚了。`run_final`（`gc.c:4466`）的顺序是：

```c
if (RZOMBIE(zombie)->dfree) {            /* 1. 纯 C 的析构，sweep 里直接调，安全 */
    RZOMBIE(zombie)->dfree(RZOMBIE(zombie)->data);
}
if (st_delete(finalizer_table, &key, &table)) {   /* 2. 然后才跑 Ruby 代码 */
    run_finalizer(objspace, zombie, (VALUE)table);
}
```

`dfree` 是 TypedData 的析构（`make_zombie(objspace, obj, dfree, data)` 那条路，`gc.c:3434`），它在
GC 里跑不违反任何规则；**能跑的只有 C 代码，不能跑的是 Ruby 代码**。这就是为什么 C 扩展的
`TypedData` 可以用 dfree 管内存，而 Ruby 层不能靠 finalizer 管资源。

正确做法：

| 场景 | 用什么 | 为什么 |
| --- | --- | --- |
| 文件/套接字 | `File.open { }` 或 `ensure f.close` | 作用域结束立刻关 |
| 临时文件/目录 | `Tempfile`、`Dir.mktmpdir`（都带 `ensure`） | 同上，且退出时兜底 |
| 连接池 | `ensure pool.release(conn)` | finalizer 时连接早已超时 |
| 需要“最后兜底” | `define_finalizer` **只记日志/打告警**，不做释放 | 允许它不跑 |
| C 扩展内存 | TypedData 的 `dfree` | 在 GC 里跑是合法的 |

## 5. WeakMap 两种

两者都是 `T_DATA`，内部一张 `st_table`，但“弱在哪里”完全不同：

| | `ObjectSpace::WeakMap` | `ObjectSpace::WeakKeyMap` |
| --- | --- | --- |
| key | 弱 | 弱 |
| value | **弱** | **强**（`rb_gc_mark_movable`，`weakmap.c:628`） |
| key 比较 | 对象身份（`wmap_cmp`/`wmap_hash`，`weakmap.c:198`） | key 的 `#hash`/`#==`（`wkmap_cmp`，`weakmap.c:743`） |
| 方法 | `each`/`keys`/`values`/`size`（含 `Enumerable`） | `[]` `[]=` `delete` `getkey` `key?` `clear` `inspect` |
| key 限制 | 任意 | 必须可 GC（Integer → `ArgumentError`，`weakmap.c:846`） |
| 典型用途 | 给对象挂附属数据、缓存 | 对象去重/规范化（`getkey`） |

`WeakMap` 为什么不直接把对象存进 `st_table`？文件开头的注释（`weakmap.c:9`）解释了：`rb_gc_mark_weak`
需要一个**稳定的可写指针地址**，好在判死时往里写 `Qundef`；`st_table` resize 会让 entry 地址变化，
所以只存指向 malloc 出来的 `weakmap_entry` 的指针（key 和 value 相邻分配）。

**判死与删除是两个时刻**，这是最实用的知识点。三步：

1. **登记**：marker 阶段 `wmap_mark`（`weakmap.c:110`）→ `wmap_mark_weak_table_i` →
   `rb_gc_mark_weak(&entry->key)`（`weakmap.c:103`）。`rb_gc_mark_weak`（`gc.c:7143`）本身不标记任何
   东西，只把指针塞进 `objspace->weak_references`（`gc.c:7171`）。两个早退：
   - 不在 GC 里（`gc.c:7147`）；
   - **minor GC 遇到老对象**（`gc.c:7162`）——老对象这轮不可能被回收，不用进表。所以弱引用至少
     要等到一次扫到它的 GC，条目的消失通常发生在 major。
2. **判死**：`gc_marks_finish` 末尾调 `gc_update_weak_references`（`gc.c:8468`，实现 `gc.c:8417`），
   把没被标记的指针原地写成 `Qundef`（`gc.c:8429`）。
3. **删除**：下一次 `wmap_foreach` 才会 `st_delete`（`weakmap.c:52` 的 `wmap_foreach_i`，判活失败就
   `ST_DELETE`）。触发点有两个：下一轮 GC 的 marker（`wmap_mark`）、或者你自己调 `each`/`keys`/`inspect`。

于是出现一个反直觉现象：**`size` 会短暂大于真实条目数**。因为 `wmap_size`（`weakmap.c:579`）读的是
`st_table_size`，不遍历、不清理：

```ruby
GC.disable
m = ObjectSpace::WeakMap.new
k = Object.new
m[k] = Object.new       # key/value 都只被 map 弱引用
k = nil
out = []
out << m.size           # 建好之后
GC.enable
GC.start(full_mark: true, immediate_sweep: true)
GC.disable
out << m.size           # GC#1 之后：判死，但还没删
out << m.keys.size      # 遍历一次（顺带删死条目）
out << m.size
GC.enable
GC.start(full_mark: true, immediate_sweep: true)   # GC#2
GC.disable
out << m.size           # GC#2 之后
```

```text
size/keys/after-keys/size2/size3 = [1, 1, 0, 0, 0]
```

读法：GC#1 把 key 写成 `Qundef`，但条目还在表里 → `size` 仍是 1；`keys` 触发 `wmap_foreach`，删掉
死条目并返回 `[]`；此后 `size` 归 0。`WeakKeyMap` 完全一样：`inspect` 的 `size=1` 要等下一轮 GC
才变 0。

**遍历时的可见性**：`each` 里永远看不到死条目（`weakmap.c:64` 的判活失败就直接删并跳过），而且遍历
期间持有 GVL、不会并发发生 GC，所以 `each` 的可见性是自洽的——只是**开始遍历那一刻**可能看到“已经
死了但还没删”的条目被静默丢掉。

还有一个实现细节值得抄：`wmap_foreach_i` 里删掉条目后**不能立刻 free**（`weakmap.c:76` 的注释）——
`ST_DELETE` 会重新 hash key，而 hash 要读 entry，读已释放内存就是 UAF。所以用 `dead_entry` 把 free
推迟到下一次迭代。

实测两处对比，正好说明“value 弱 vs 强”：

```text
# WeakKeyMap：只丢 value 的强引用
value 只被 map 引用: key?=true value=Object      ← value 被 map 强引用着
key 也丢了: inspect=#<ObjectSpace::WeakKeyMap:... size=1>   ← 这一轮还没删

# key 用 #hash/#== 比较
同 hash/== 的新对象取到: "seven"                  ← WeakKeyMap（rb_any_hash/rb_any_cmp）
WeakMap 同 hash/== 取到: nil                      ← WeakMap（按对象身份）
整数 key: ArgumentError - WeakKeyMap keys must be garbage collectable
```

顺带一个和 compact 有关的细节：`WeakMap` 有 `wmap_compact`（`weakmap.c:177`），`WeakKeyMap` 也有
（`weakmap.c:718`）——压缩时它们要把 entry 里的 `VALUE` 更新成新地址，否则弱引用会指向旧位置。
这也是“弱引用不是免费的”的一部分。

## 6. `WeakRef`：一层 `WeakMap` + `Delegator`

`lib/weakref.rb` 一共 58 行，全部逻辑就三处：继承（`lib/weakref.rb:19`）、底层的 WeakMap
（`lib/weakref.rb:29`）、把 `self` 当 key 登记（`lib/weakref.rb:39`）。

```ruby
class WeakRef < Delegator
  @@__map = ::ObjectSpace::WeakMap.new

  def initialize(orig)
    case orig
    when true, false, nil then @delegate_sd_obj = orig
    else @@__map[self] = orig          # key=WeakRef 自己, value=原对象
    end
    super
  end

  def __getobj__
    @@__map[self] or defined?(@delegate_sd_obj) ? @delegate_sd_obj :
      Kernel::raise(RefError, "Invalid Reference - probably recycled", Kernel::caller(2))
  end

  def weakref_alive?
    @@__map.key?(self) or defined?(@delegate_sd_obj)
  end
end
```

要点：

- **key 是 `WeakRef` 自己，value 是原对象**。所以“原对象死掉”表现为“map 里这一条的 value 变
  `Qundef`”，`@@__map[self]` 返回 nil。
- `RefError` 的触发点只有一个：`__getobj__` 里取不到值、且没有 `@delegate_sd_obj`（`lib/weakref.rb:46`）。
  所有方法转发（`Delegator#method_missing`）都会先过 `__getobj__`，所以“任何一次调用”都可能抛。
- `weakref_alive?` 是唯一不抛错的探测。
- 立即值（`true/false/nil`、Integer、Symbol）走 `@delegate_sd_obj`，**根本不过 GC**，永远活着。
- `super` 那行本来会把 `orig` 存进 `@delegate_sd_obj`（`Delegator#initialize` 就是 `__setobj__`，
  `lib/delegate.rb:75`），但 `WeakRef#__setobj__` 被重写成空方法（`lib/weakref.rb:49`）——这就是整套
  设计的关键一步：**强引用被主动切断，只留 WeakMap 那一条弱引用**。

实测：

```text
delegate: hi alive=true
after GC alive=                ← nil，不是 false
RefError: Invalid Reference - probably recycled
nil weakref alive=instance-variable nil?=false
Integer weakref: 43
```

第二行和第四行是两个 API 陷阱：

- `weakref_alive?` 返回的是 `true` / `nil` / 字符串 `"instance-variable"`（`defined?` 的返回值），
  **不是布尔值**，只能当真值用。
- `WeakRef.new(nil).nil?` 是 `false`——`nil?` 在 `Object` 上已经有了，永远不会走 `Delegator` 的
  `method_missing`，所以**不转发**。想判断“包的是不是 nil”只能先取 `__getobj__`。

成本也别忘了：每个 `WeakRef` 是一个对象 + 一条 `WeakMap` 条目 + 一层 `method_missing` 转发。只想要
“弱引用”时直接用 `WeakMap`/`WeakKeyMap` 快得多，`WeakRef` 只在“需要像原对象一样使用”时才值得。

## 7. 两个可跑实验

### E1：finalizer 到底在什么时刻跑

```ruby
# ruby e1_finalizer_when.rb
class Fin
  def call(_id)
    $stdout.print "  [finalizer] GC.count=", GC.count,
                  " state=", GC.latest_gc_info[:state],
                  " heap_final_slots=", GC.stat[:heap_final_slots], "\n"
  end
end

o = Object.new
ObjectSpace.define_finalizer(o, Fin.new)   # 用 callable 对象，不捕获 o
o = nil
$stdout.print "A: GC.start 之前\n"
GC.start(full_mark: true, immediate_sweep: true)
$stdout.print "B: GC.start 之后\n"
```

```text
A: GC.start 之前
  [finalizer] GC.count=11 state=none heap_final_slots=1
B: GC.start 之后
```

怎么读：

1. `state=none` + `GC.count` 已 +1 → finalizer 不在 GC 里跑；
2. 打印位置在 `A` 和 `B` 之间 → 它在 `GC.start` 返回后的第一个中断检查点跑，**同一条语句之后、
   下一条语句之前**；
3. `heap_final_slots=1` → `finalize_list` 先跑 finalizer 再减计数（`gc.c:4503`），所以里面读到的是
   “含自己”的数。

变体（同样是这一节的一部分）：

| 变体 | 观测 | 对应源码 |
| --- | --- | --- |
| 20 个对象一起 | `slots` 从 22 一路减到 3，最后 `after: slots=0`，顺序逆序 | 链表头插 + `while` 取空（`gc.c:4518`） |
| `GC.disable` 之后不再 GC | `ran=0`、`heap_final_slots=0`，直到 exit 才 `finalizer 跑了` | 没有 sweep 就没有 zombie（`gc.c:3816`） |
| proc 捕获对象 | GC 后一次都不跑，`at_exit` 之后才跑 | 强引用 + `gc.c:4635` |

### E2：WeakMap 条目在 GC 之后什么时候消失

```ruby
# ruby e2_weakmap_when.rb
GC.disable
m = ObjectSpace::WeakMap.new
k = Object.new
m[k] = Object.new       # key/value 都只被 map 弱引用
k = nil
out = []
out << m.size           # 建好之后
GC.enable
GC.start(full_mark: true, immediate_sweep: true)
GC.disable
out << m.size           # GC#1 之后：判死，但还没删
out << m.keys.size      # 遍历一次：顺手删掉死条目
out << m.size
GC.enable
GC.start(full_mark: true, immediate_sweep: true)
GC.disable
out << m.size           # GC#2 之后
$stdout.print "size/keys/after-keys/size2/size3 = ", out.inspect, "\n"
```

```text
size/keys/after-keys/size2/size3 = [1, 1, 0, 0, 0]
```

`GC.disable` 包住关键区间，是为了排除“插值字符串恰好触发 GC”这种噪声——这几个数只有在这种
受控条件下才稳定复现。`[1, 1, 0, 0, 0]` 精确对上源码的三步：GC#1 判死写 `Qundef`
（`gc.c:8429`）、`size` 读 `st_table_size` 不清垃圾（`weakmap.c:579`）、`keys` 触发
`wmap_foreach_i` 的 `ST_DELETE`（`weakmap.c:52`）。

## 自测

1. finalizer 里读 `GC.stat[:heap_final_slots]`，为什么第一个对象读到的是 1 而不是 0？
   <details><summary>答案</summary>

   `finalize_list`（`gc.c:4481`）的顺序是：`next_zombie = RZOMBIE(zombie)->next` → `run_final` →
   加 VM lock → 才 `page->final_slots--` / `heap_pages_final_slots--`（`gc.c:4503`）→ 把 slot 还给
   freelist。所以 finalizer 执行期间，自己那个 zombie 还挂在计数里。批量验证：20 个对象时从 22
   递减到 3，最后一个跑完之后才归 0。

   </details>

2. `WeakMap#size` 为什么可能比 `keys.size` 大？谁负责把死的条目真正删掉？
   <details><summary>答案</summary>

   判死和删除是两步：`gc_marks_finish` 里 `gc_update_weak_references`（`gc.c:8417`）只把未标记的
   指针原地写成 `Qundef`（`gc.c:8429`），表里的条目还在。`size` 走 `st_table_size`（`weakmap.c:579`），
   不遍历所以不清；`keys`/`each`/`inspect` 走 `wmap_foreach` → `wmap_foreach_i`（`weakmap.c:52`），
   判活失败才 `ST_DELETE`。下一轮 GC 的 `wmap_mark`（`weakmap.c:110`）也会顺带清一遍。

   </details>

3. 为什么 `ObjectSpace.define_finalizer(o, proc { ... })` 里如果 proc 引用了 `o`，对象就永远不会被
   回收，而且连警告都没有？
   <details><summary>答案</summary>

   proc 是闭包，捕获的是**整个局部作用域**（环境指针），因此它强引用 `o` → 可达性上 `o` 永远活着
   （CRuby 是标记清除，没有引用计数，这里说的是“可达”）→ GC 判不了死 → finalizer 只能等到
   `rb_objspace_call_finalizer`（`gc.c:4635`）在 exit 时强制跑。警告（`gc.c:4378`）只在
   `rb_callable_receiver(block) == obj` 时触发，也就是 block 的接收者就是被 finalize 的对象
   （例如 `define_finalizer(self, proc {...})` 写在实例方法里）；捕获一个普通局部变量不在检查
   范围内。正确写法是把状态放进 callable 对象（`gc.c:4341` 的 `Remover`）。

   </details>

4. `WeakRef::RefError` 到底在什么时候抛？为什么 `weakref_alive?` 可能返回 `nil` 甚至一个字符串？
   <details><summary>答案</summary>

   `RefError` 只在 `__getobj__`（`lib/weakref.rb:44`）里抛：`@@__map[self]` 取不到（value 已经被
   回收成 `Qundef`）且没有 `@delegate_sd_obj`。所有方法转发都先调 `__getobj__`，所以“任何一次调用”
   都可能抛。`weakref_alive?`（`lib/weakref.rb:55`）写成
   `@@__map.key?(self) or defined?(@delegate_sd_obj)`：死掉时 `or` 右边是 `defined?` 的 `nil`，立即值
   分支下是字符串 `"instance-variable"`，所以它返回真值/nil，不是布尔值。

   </details>

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@v3_3_8`](https://github.com/ruby/ruby/tree/v3_3_8)（CRuby 3.3.8）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `gc.c` | L854、L3434、L3437、L3443、L3447、L3448、L3522、L3816、L3817、L4233、L4263、L4269、L4279、L4288、L4293、L4341、L4359、L4364、L4378、L4424、L4466、L4475、L4481、L4503、L4504、L4515、L4518、L4524、L4527、L4533、L4536、L4543、L4635、L4652、L5721、L5790、L5792、L6026、L6111、L7143、L7147、L7162、L7171、L8417、L8429、L8468、L11579 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/gc.c#L854) |
| `weakmap.c` | L9、L52、L64、L76、L103、L110、L177、L198、L579、L628、L718、L743、L846 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/weakmap.c#L9) |
| `vm_trace.c` | L1785、L1791、L1822 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/vm_trace.c#L1785) |
| `thread.c` | L2428、L2438 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/thread.c#L2428) |
| `lib/weakref.rb` | L19、L29、L39、L44、L46、L49、L55 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/lib/weakref.rb#L19) |
| `lib/delegate.rb` | L75 | [查看](https://github.com/ruby/ruby/blob/v3_3_8/lib/delegate.rb#L75) |

<!-- source-index:end -->
