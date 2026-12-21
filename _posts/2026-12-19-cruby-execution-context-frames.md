---
title: "CRuby 的执行上下文 ec 与帧链 cfp：vm_stack 里一上一下长出来的两半"
date: 2026-12-19 05:00:00 -0600
categories: [ruby, internals]
tags: [ruby, cruby, source-code, vm, stack-frame, execution-context, fiber, backtrace]
description: >-
  `ec` 不是“线程的执行上下文”，而是“fiber 的”：线程只是持有当前 fiber 的那份 `ec`。
  一份 `ec` 里有两样东西——一段 `VALUE` 数组 `vm_stack` 和一条 `rb_control_frame_t` 链 `cfp`；
  值栈从低地址往上压，帧结构从高地址往下排，中间撞上就是 `SystemStackError`。
  再把 7 个 cfp 槽、`vm_push_frame` 的逐行动作、默认栈大小与 `caller_locations` 的取帧方式落到源码上。
---

> 源码：[ruby/ruby](https://github.com/ruby/ruby)，commit `e83592ba14`（`ruby 4.1.0dev`）。行号以该版本为准，文末有 permalink 索引。
> 术语地图：[CRuby 内部术语地图](/posts/cruby-internals-glossary/)。
> 母篇：[CRuby 的方法存在哪、怎么找：m_tbl、方法查找、super 与变量内存模型](/posts/cruby-methods-memory-model/)（那张「每个线程/执行上下文的一侧」总图的展开）。
> 邻篇：[环境指针 ep 解剖](/posts/cruby-ep-environment-pointer/)（`ep[1]/ep[0]/ep[-1]/...` 各是什么）、
> [块环境逃逸](/posts/cruby-block-env-escape/)（栈帧上的 env 什么时候搬到堆）。
> 实验用本机同一 commit 编出来的 `./ruby`（`ruby 4.1.0dev (2026-11-02T08:40:53Z master e83592ba14) +PRISM [x86_64-linux]`），输出贴在对应小节。

## TL;DR

- **`ec` 挂在 fiber 上，不挂在 thread 上**：`rb_thread_t` 只有一个 `rb_execution_context_t *ec` 指针（`vm_core.h:1197`），指向“当前正在跑的那个 fiber 的 `ec`”。线程启动时先造一个 root fiber，把 `th->ec = &fiber->cont.saved_ec`（`cont.c:2869`）；`Fiber#resume` 只是把 `th->ec` 换成另一个 fiber 的 `saved_ec`（`cont.c:1061`）。所以 `vm_stack`/`cfp` 天然是 fiber-local 的。
- **一份 `ec` 里有两段栈**：Ruby 值栈 `vm_stack`（`VALUE *` + 元素个数，`vm_core.h:1092-1093`）和 C 机器栈的边界（`ec->machine.stack_start/stack_end/stack_maxsize`，`vm_core.h:1142-1151`）。前者是 VM 自己排的帧，后者不只给 GC 做保守扫描：它还用于 C 机器栈溢出检查（`stack_check` / `rb_ec_stack_check`，`gc.c:2861-2929`），C 扩展里调用 `rb_funcall`/cfunc 前会检查（`vm_eval.c:383-389`）。
- **`vm_stack` 里两个方向相反的生长**：值（局部变量、操作数栈）从低地址往高地址压，`rb_control_frame_t` 从高地址往低地址排（`RUBY_VM_NEXT_CONTROL_FRAME(cfp)` 就是 `cfp - 1`，`vm_core.h:1798`）。撞上就是 `SystemStackError`，判定只有一句 `if (cfp <= &bound[1])`（`vm_core.h:2141-2144`）。
- **一个帧就是 7 个机器字**：`pc`、`sp`、`_iseq`、`self`、`ep`、`block_code`、`jit_return`（`vm_core.h:956-967`）。`self` 是帧上的字段而不是局部变量，`GET_SELF()` 就是读它（`vm_insnhelper.h:132`）。
- **默认大小是“字”不是“字节”**：线程 128K words（64 位 ≈ 1 MB），fiber 16K words（≈ 128 KB）（`vm_core.h:889-895`），可用 `RUBY_THREAD_VM_STACK_SIZE` / `RUBY_FIBER_VM_STACK_SIZE` 覆盖（`vm.c:3858-3869`）。实测同一份 `def f(n) = f(n+1)` 递归在 main 上约 10918 层、fiber 约 1362 层；换成 lambda 变体则约 11911 / 1485 层（帧形状不同，每帧 words 也不同）。

<details markdown="1">
<summary>English · TL;DR</summary>

An `rb_execution_context_t` belongs to a fiber; a thread only points at the running fiber's context (`th->ec = &fiber->cont.saved_ec`), and `Fiber#resume` swaps that pointer. One context holds two stacks: the Ruby value stack (`vm_stack` + `vm_stack_size`) and the bounds of the machine stack, which are used both by the conservative GC and by the C-stack overflow check (`rb_ec_stack_check`). Inside `vm_stack`, values grow upward while `rb_control_frame_t` entries grow downward (`RUBY_VM_NEXT_CONTROL_FRAME` is `cfp - 1`); when they meet you get `SystemStackError` from a single pointer comparison. A frame is seven words: `pc`, `sp`, `_iseq`, `self`, `ep`, `block_code`, `jit_return`. Defaults are 128K words per thread and 16K words per fiber, both overridable by environment variables.

</details>

## 零、先掐掉一个常见说法：ec 属于 fiber，不属于线程

`rb_thread_t` 里只有一个 `ec` 指针，不是一份内嵌的 `ec`：

```c
struct rb_thread_struct {
    ...
    rb_execution_context_t *ec;        // ← 当前正在跑的那个 fiber 的 ec
    ...
};
```

线程启动时（`thread_start_func_2` 路径）先做 root fiber：`rb_threadptr_root_fiber_setup` 分配一个 `rb_fiber_t`，把 `fiber->cont.saved_ec` 写好，然后：

```c
    th->ec = &fiber->cont.saved_ec;      // cont.c:2869
```

之后每次 `Fiber#resume` / `Fiber.yield`，切 context 的收尾动作就是换指针（`cont.c:1055-1073`）：

```c
static inline void
ec_switch(rb_thread_t *th, rb_fiber_t *fiber)
{
    rb_execution_context_t *ec = &fiber->cont.saved_ec;
    ...
    rb_ractor_set_current_ec(th->ractor, th->ec = ec);   // cont.c:1061
    ...
    VM_ASSERT(ec->fiber_ptr->cont.self == 0 || ec->vm_stack != NULL);
}
```

由此可以推出三件事，都可以在 Ruby 层验证：

1. 一个线程同时只有一份“活的” `ec`，但一坨 fiber 各自冻着一份 `saved_ec`；
2. `Thread#[]` 那种 fiber-local 存储挂在 `ec->local_storage`（`vm_core.h:1111`），`Thread#thread_variable_get` 挂在 `rb_thread_t` 上——两者不是一回事，因为前者跟着 fiber 走；
3. `Fiber.yield` 之后，这个 fiber 的 `vm_stack` 和 `cfp` 还完整地留在它的 `saved_ec` 里，下次 `resume` 接着压。

```ruby
f = Fiber.new do
  Fiber.yield [Fiber.current.class, Thread.current.class]   # 我是一份 fiber
  :back
end
p f.resume
p f.resume
```

```text
[Fiber, Thread]
:back
```

## 一、`ec` 的字段：四组，别混着看

`struct rb_execution_context_struct` 从 `vm_core.h:1090` 开始，字段可以按“谁在用”分成四组：

| 组 | 字段 | 行 | 说明 |
| --- | --- | --- | --- |
| 栈 | `vm_stack`、`vm_stack_size`、`cfp` | `vm_core.h:1092-1094` | `vm_stack` 是 `malloc` 来的 `VALUE[]`，大小以 **word** 计；`cfp` 指向当前帧 |
| 归属 | `fiber_ptr`、`thread_ptr`、`serial`、`ractor_id` | `vm_core.h:1105-1108` | 反向指回 fiber/thread；`serial` 每次新建 ec 自增，用于 GC 与 JIT 的“这是新的 ec 吗” |
| 存储 | `local_storage`、`storage`、`root_lep`、`root_svar` | `vm_core.h:1111-1120` | `thread_local` 风格的 fiber-local 表、可继承的 fiber storage、`eval` 的根 ep、`$~`/`$_` 的 svar |
| 临时与 GC | `errinfo`、`passed_block_handler`、`raised_flag`、`gen_fields_cache`、`machine` | `vm_core.h:1126-1151` | 正在抛的异常、`rb_iterate` 传的块、`ivar` 通用字段缓存，以及 C 栈边界与保存的寄存器 |

两个容易看漏的点：

- **`gen_fields_cache`**（`vm_core.h:1136-1139`）是 `rb_obj_fields` 给 String/Array 这类没有 `RObject` 布局的对象准备的「对象 → 它的 `imemo_fields`」一级缓存。它是 `ec` 级的，因为这种对象的 `fields_obj` 关系在单个 fiber 内稳定，跨 fiber 复用反而要处理弱引用失效。
- **`machine`**（`vm_core.h:1142-1151`）里存着 `stack_start/stack_end/stack_maxsize` 和 `jmp_buf regs`。GC 会把这些“寄存器里可能还攥着对象”的字当成 `VALUE` 逐个扫（`gc.c:3447-3448`）：

```c
    int num_regs = sizeof(ec->machine.regs)/(sizeof(VALUE));
    each_location(ctx, (VALUE*)&ec->machine.regs, num_regs, gc_mark_machine_stack_location_maybe, data);
```

也就是说：**同一个 ec 里，VM 栈是显式数组，机器栈靠边界 + 保存寄存器做保守扫描**。这两件事没有共用一套元数据。另外，`machine.stack_maxsize` 还参与 C 机器栈溢出检查：`rb_ec_stack_check`（`gc.c:2925-2929`）调 `stack_check`（`gc.c:2902-2913`），在 `vm_eval.c:383-389` 等调用 cfunc 前触发，撞上同样抛 `SystemStackError`；Fiber 也会用它算机器栈用量（`cont.c:1485-1493`）。

## 二、`vm_stack` 的布局：一上一下，中间相撞

初始化在 `rb_ec_initialize_vm_stack`（`vm.c:4216`）。关键三行是把 `cfp` 放到这段数组的**末尾**，把 `sp` 放在**开头**：

```c
void
rb_ec_initialize_vm_stack(rb_execution_context_t *ec, VALUE *stack, size_t size)
{
    rb_ec_set_vm_stack(ec, stack, size);

    ec->cfp = (void *)(ec->vm_stack + ec->vm_stack_size);   // 指向数组末端

    vm_push_frame(ec,
        NULL /* dummy iseq */,
        VM_FRAME_MAGIC_DUMMY | VM_ENV_FLAG_LOCAL | VM_FRAME_FLAG_FINISH | VM_FRAME_FLAG_CFRAME,
        Qnil, VM_BLOCK_HANDLER_NONE, 0, 0,
        ec->vm_stack, 0, 0);                                // sp = 数组开头
}
```

于是整段内存是这样用的（地址从左到右增大）：

```text
ec->vm_stack                                                    ec->vm_stack + vm_stack_size
     │                                                                        │
     ▼                                                                        ▼
  ┌──────┬──────┬──────┬──────┬─────────────────────────┬──────┬──────┬──────┐
  │ lv0  │ lv1  │ env… │ opnd │          （空闲）        │ cfp0 │ cfp1 │ cfp2 │
  └──────┴──────┴──────┴──────┴─────────────────────────┴──────┴──────┴──────┘
  ▲                    ▲                                   ▲
  sp 起点              各帧的 locals / 操作数栈往上长          cfp 链往下长（cfp - 1）
                       ─────────────────────►               ◄─────────────────────
```

- 值那一侧：`vm_push_frame` 先把 `local_size` 个 `Qnil` 压进去，再压 `cref_or_me`、`specval`、`flags` 三个环境字，`ep = sp - 1`（`vm_insnhelper.c:394-415`）。
- 帧那一侧：`RUBY_VM_NEXT_CONTROL_FRAME(cfp)` 就是 `(cfp) - 1`（`vm_core.h:1798`），新帧永远在比旧帧更低的地址；`RUBY_VM_END_CONTROL_FRAME(ec)` 就是 `vm_stack + vm_stack_size`（`vm_core.h:1803-1807`）。
- 两者相撞的判定只有一句话（`vm_core.h:2138-2145`）：

```c
#define CHECK_VM_STACK_OVERFLOW0(cfp, sp, margin) do {                       \
    const struct rb_control_frame_struct *bound = (void *)&(sp)[(margin)];   \
    if (UNLIKELY((cfp) <= &bound[1])) {                                      \
        vm_stackoverflow();                                                  \
    }                                                                        \
} while (0)
```

`vm_stackoverflow()` 抛的就是 `SystemStackError`——它**不是**把 C 栈跑爆，而是 VM 自己的值栈压到帧数组上了。

这条异常路径本身也有细节（`vm_insnhelper.c:59-79`）：`ec_stack_overflow` 先把 `ec->errinfo` 设成 VM 启动时预分配好的 `SystemStackError`，再**就地抓一次 backtrace**（`rb_ec_backtrace_object`），然后 `EC_JUMP_TAG(TAG_RAISE)`。必须此时抓，是因为栈马上就要被解开，之后再也走不回来了。它也顺手置 `raised_flag = RAISED_STACKOVERFLOW`，防止在展开过程中再次触发同类异常。

默认大小（`vm_core.h:889-897`，单位是 `sizeof(VALUE)`，64 位就是 8 字节）：

| 常量 | 值 | 64 位实际 |
| --- | --- | --- |
| `RUBY_VM_THREAD_VM_STACK_SIZE` | `128 * 1024 * sizeof(VALUE)` | 1 MB |
| `RUBY_VM_FIBER_VM_STACK_SIZE` | `16 * 1024 * sizeof(VALUE)` | 128 KB |
| `RUBY_VM_THREAD_MACHINE_STACK_SIZE` | `128 * 1024 * sizeof(VALUE)` | 1 MB |

**实测一：默认能压多少帧**（同一段递归，分别跑 `def` 版与 lambda 版）：

```ruby
$depth = 0
def f(n) = ($depth = n; f(n + 1))
begin; f(0); rescue SystemStackError; end
puts "main depth=#{$depth}"

lam = ->(n) { $depth = n; lam.(n + 1) }
begin; lam.(0); rescue SystemStackError; end
puts "lambda depth=#{$depth}"
```

```text
main   depth=10918   # def 版，每帧约 12 words
thread depth=10919   # Thread.new 里同样的 def 递归
fiber  depth=1362    # Fiber.new 里同样的 def 递归

main   depth=11911   # lambda 版，每帧约 11 words
thread depth=11912
fiber  depth=1485
```

main 与 thread 深度几乎一致，因为共享同一份 128K words 默认值；fiber 只有约 1/8（16K words）。按 1 MB / 10918 ≈ 96 字节 ≈ 12 words/帧、128 KB / 1362 ≈ 96 字节验算，限制确实就是 `vm_stack_size`；lambda 版每帧少一个槽，所以能多跑约 1000 层。

**实测二：改环境变量，深度按比例变**：

```bash
RUBY_THREAD_VM_STACK_SIZE=4194304 ./ruby -e '...'   # 512K words
RUBY_FIBER_VM_STACK_SIZE=524288   ./ruby -e '...'
```

```text
thread depth=43687    # 默认 def 版 10918 ≈ ×4
fiber  depth=5458     # 默认 def 版 1362  ≈ ×4
```

`RUBY_THREAD_VM_STACK_SIZE=1048576`（正好等于默认的 131072 words）时深度不变，这也反过来证明默认值就是它。读取与对齐在 `vm_default_params_setup`（`vm.c:3858-3869`）：它只保证不低于 `*_MIN`、并按 `RUBY_VM_SIZE_ALIGN` 向上取整。

**实测三：局部变量也吃这份栈**——同样是递归，多声明 10 个局部变量：

```text
lambda 帧上限=11911
10 个局部变量时=6239    # 每帧多约 10 个 word（11 → 21），深度腰斩
```

局部变量不是“名字在表里、值在堆上”，它的值就在这一帧 `ep` 下面的连续槽里。这也是为什么深递归时“少写几个局部变量”真的能多跑几千层。

## 三、`rb_control_frame_t`：7 个槽，各有各的读者

```c
typedef struct rb_control_frame_struct {
    const VALUE *pc;        // cfp[0]  正在执行的指令位置（CFP_PC）
    VALUE *sp;              // cfp[1]  操作数栈顶
    const rb_iseq_t *_iseq; // cfp[2]  CFP_ISEQ(cfp) 读，可能是 NULL（C 帧）
    VALUE self;             // cfp[3]  GET_SELF() 读的就是这个
    const VALUE *ep;        // cfp[4]  环境指针（见邻篇）
    const void *block_code; // cfp[5]  iseq / ifunc / 转发的块处理器
    void *jit_return;       // cfp[6]  JIT 返回地址
#if VM_DEBUG_BP_CHECK
    VALUE *bp_check;        // cfp[7]  只在 debug 构建
#endif
} rb_control_frame_t;
```

几个使用上的连带结论：

- **`self` 在帧上，不在 `ep` 里**。所以方法的 `self`、块的 `self`、类体的 `self` 各自独立，`instance_eval` 只改块帧的 `self`（captured block 的 `self` 字段）。母篇 §八 讲的是同一件事。
- **`_iseq` 可能是 `NULL`**：纯 C 方法（`rb_define_method`）压的是 C 帧，`RUBYVM_CFUNC_FRAME_P(cfp)` 判类型，`VM_FRAME_RUBYFRAME_P` 判“有没有 Ruby 层 ISeq”。`caller_locations` 跳过的正是这些帧。
- **`cfp[5] block_code` 和 `ep[-1] specval` 是两套块表示**：前者用于“这个帧就是块本身”（block/ifunc 帧），后者用于“这个帧收到了一个块”（method/cfunc 帧）。哪个有效由帧类型决定，见邻篇的对照表。
- **帧类型是 `flags` 里的 magic**：`VM_FRAME_MAGIC_METHOD`/`BLOCK`/`CLASS`/`TOP`/`CFUNC`/`IFUNC`/`EVAL`/`RESCUE`/`DUMMY`（`vm_core.h:1498-1508`），低位还有 `FINISH`/`BMETHOD`/`CFRAME`/`LAMBDA`/`PASSED` 等标志（`vm_core.h:1511-1518`）。`VM_FRAME_TYPE(cfp)` 读的就是 `ep[0]` 里的 magic 位。

## 四、`vm_push_frame`：一次调用到底写了什么

`vm_push_frame`（`vm_insnhelper.c:372-441`）是整个 VM 里最热的函数之一，去掉断言后核心就 30 行：

```c
    rb_control_frame_t *const cfp = RUBY_VM_NEXT_CONTROL_FRAME(ec->cfp);   // 高地址 → 低地址

    CHECK_VM_STACK_OVERFLOW0(cfp, sp, local_size + stack_max);
    vm_check_canary(ec, sp);

    for (int i=0; i < local_size; i++) {          // 1) 未赋值的局部变量先填 nil
        *sp++ = Qnil;
    }

    *sp++ = cref_or_me;   /* ep[-2] / Qnil or T_IMEMO(cref) or T_IMEMO(ment) */
    *sp++ = specval     /* ep[-1] / block handler or prev env ptr */;
    *sp++ = type;       /* ep[-0] / ENV_FLAGS */

    *cfp = (const struct rb_control_frame_struct) {
        .pc = pc, .sp = sp, ._iseq = iseq, .self = self,
        .ep = sp - 1,                                  // 2) ep 指向 flags 那个字
        .block_code = NULL, .jit_return = NULL,
    };

    ec->cfp = cfp;                                     // 3) 提升栈顶
```

三个参数来源值得记一下，因为“谁负责压参数”是不同的：

| 调用形态 | 谁把 receiver/参数放上栈 | `sp` 传进来时指向 | 行 |
| --- | --- | --- | --- |
| 普通 Ruby 方法 | 调用方把 `recv` 和实参压在 `cfp->sp` 之上 | 实参之后 | `vm_insnhelper.c:3506-3511` |
| `define_method` 出的方法 | 同上，但帧带 `VM_FRAME_FLAG_BMETHOD`，`self` 用 `calling->recv` | 实参之后 | `vm_insnhelper.c:4212-4222` |
| 类体 `class Foo` | `defineclass` 指令自己压帧，`specval` 传的是 `GC_GUARDED_PTR(box)` | 当前 `GET_SP()` | `insns.def:820-825` |
| 顶层 | `vm.c` 里直接 `VM_FRAME_MAGIC_TOP` | 同上 | `vm.c:950` |

注意类体那行的 `specval` 不是块处理器，而是当前 `Ruby::Box` 的指针（`VM_ENV_BOXED_P` 会认出 class/top 帧，`vm_core.h:1692-1696`）。这是 4.x 加 Box 之后 `ep[-1]` 的第三种含义。

弹帧就是反过来一行：

```c
static inline int
vm_pop_frame(rb_execution_context_t *ec, rb_control_frame_t *cfp, const VALUE *ep)
{
    VALUE flags = ep[VM_ENV_DATA_INDEX_FLAGS];
    ...
    ec->cfp = RUBY_VM_PREVIOUS_CONTROL_FRAME(cfp);   // cfp + 1
    return flags & VM_FRAME_FLAG_FINISH;
}
```

`ec->vm_stack` 本身不动、也不清零——返回就是 `sp`/`cfp` 回退，新帧直接覆盖旧数据。局部变量的“生命周期”就是这样实现的，没有 `free`。

## 五、谁在读这条链：backtrace 与 profiler 共用一份代码

`caller_locations`、`Thread#backtrace`、`rb_profile_frames`、`stackprof` 走的都是 `thread_profile_frames`（`vm_backtrace.c:2117`），核心是一个指针循环：

```c
    const rb_control_frame_t *cfp = ec->cfp, *end_cfp = RUBY_VM_END_CONTROL_FRAME(ec);
    ...
    for (i=0; i<limit && cfp != end_cfp; cfp = RUBY_VM_PREVIOUS_CONTROL_FRAME(cfp)) {
        if (VM_FRAME_RUBYFRAME_P_UNCHECKED(cfp) && CFP_PC(cfp)) {
            ...
            buff[i] = (VALUE)iseq;    // 或者 cme（方法项）
        }
    }
```

从当前帧往高地址走（`cfp + 1`），跳过非 Ruby 帧和 `pc == NULL` 的帧，直到 `vm_stack + vm_stack_size`。这解释了两个现象：

- **C 方法不出现在 `caller_locations` 里**（`map`、`each` 这类 C 实现会消失，但它们的块帧在）；
- **`caller_locations.size` 和 VM 帧数不等**：前者只数 Ruby 帧。实测在 1000 层递归处是 1001 条（含 `caller_locations` 自己的那一层调用者）。

```text
caller_locations at depth 1000: 1001
```

## 六、结论速记

- `ec` 的归属是 **fiber**；`thread->ec` 是指针，切换 fiber 就是换指针（`cont.c:1061`）。
- 一份 `ec` 里有两个栈：显式的 `vm_stack`（`VALUE[]`）和隐式的机器栈边界 + 保存寄存器（给保守 GC 用）。
- `vm_stack` 内部：值往上、帧往下，撞上即 `SystemStackError`，判定在 `vm_core.h:2141-2144`。
- 一个帧 7 个槽，`self` 与 `ep` 都是帧字段；`ep` 下面才是局部变量。
- 默认 128K words / 16K words，环境变量可放大；递归深度与局部变量个数都直接吃这份预算。

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@e83592ba14`](https://github.com/ruby/ruby/tree/e83592ba14)（ruby 4.1.0dev）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `vm_core.h` | L889-L895 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L889-L895) |
| `vm_core.h` | L889-L897 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L889-L897) |
| `vm_core.h` | L956-L967 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L956-L967) |
| `vm_core.h` | L1090 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L1090) |
| `vm_core.h` | L1092-L1093 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L1092-L1093) |
| `vm_core.h` | L1092-L1094 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L1092-L1094) |
| `vm_core.h` | L1105-L1108 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L1105-L1108) |
| `vm_core.h` | L1111 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L1111) |
| `vm_core.h` | L1111-L1120 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L1111-L1120) |
| `vm_core.h` | L1126-L1151 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L1126-L1151) |
| `vm_core.h` | L1136-L1139 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L1136-L1139) |
| `vm_core.h` | L1142-L1151 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L1142-L1151) |
| `vm_core.h` | L1197 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L1197) |
| `vm_core.h` | L1498-L1508 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L1498-L1508) |
| `vm_core.h` | L1511-L1518 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L1511-L1518) |
| `vm_core.h` | L1692-L1696 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L1692-L1696) |
| `vm_core.h` | L1798 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L1798) |
| `vm_core.h` | L1803-L1807 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L1803-L1807) |
| `vm_core.h` | L2138-L2145 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L2138-L2145) |
| `vm_core.h` | L2141-L2144 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L2141-L2144) |
| `cont.c` | L1055-L1073 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L1055-L1073) |
| `cont.c` | L1061 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L1061) |
| `cont.c` | L1485-L1493 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L1485-L1493) |
| `cont.c` | L2869 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L2869) |
| `gc.c` | L2861-L2929 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc.c#L2861-L2929) |
| `gc.c` | L2902-L2913 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc.c#L2902-L2913) |
| `gc.c` | L2925-L2929 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc.c#L2925-L2929) |
| `gc.c` | L3447-L3448 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc.c#L3447-L3448) |
| `vm_eval.c` | L383-L389 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_eval.c#L383-L389) |
| `vm_insnhelper.h` | L132 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_insnhelper.h#L132) |
| `vm.c` | L950 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm.c#L950) |
| `vm.c` | L3858-L3869 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm.c#L3858-L3869) |
| `vm.c` | L4216 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm.c#L4216) |
| `vm_insnhelper.c` | L59-L79 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_insnhelper.c#L59-L79) |
| `vm_insnhelper.c` | L372-L441 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_insnhelper.c#L372-L441) |
| `vm_insnhelper.c` | L394-L415 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_insnhelper.c#L394-L415) |
| `vm_insnhelper.c` | L3506-L3511 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_insnhelper.c#L3506-L3511) |
| `vm_insnhelper.c` | L4212-L4222 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_insnhelper.c#L4212-L4222) |
| `insns.def` | L820-L825 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/insns.def#L820-L825) |
| `vm_backtrace.c` | L2117 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_backtrace.c#L2117) |

<!-- source-index:end -->

## 参考

- CRuby `e83592ba14`：`vm_core.h`、`vm.c`、`vm_insnhelper.c`、`vm_insnhelper.h`、`vm_backtrace.c`、`cont.c`、`insns.def`、`gc.c`
- 关联：[环境指针 ep 解剖](/posts/cruby-ep-environment-pointer/)、[块环境逃逸](/posts/cruby-block-env-escape/)、[CRuby 是怎么跑起来的](/posts/cruby-runtime-pipeline/)