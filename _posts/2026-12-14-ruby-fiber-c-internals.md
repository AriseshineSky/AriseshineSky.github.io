---
title: "Ruby Fiber 的 C 层解剖：cont.c 里的栈、状态机与线程边界"
date: 2026-12-14 14:40:00 -0600
categories: [ruby, internals]
tags: [ruby, cruby, fiber, thread, coroutine, context-switch, source-code]
description: >-
  把 Fiber 拆到 C 层：rb_fiber_t 里存了什么、第一次 resume 之前为什么没有栈、
  fiber_setcontext 的四十行怎么换掉 rsp、resume 图的三条不变量从哪来；再把 Fiber 与 Thread
  放到同一张表上比——创建 1.4 µs vs 28 µs、每实例 12 KiB vs 20 KiB、切换 95 ns vs 3.1 µs，
  以及 4.1 开了 M:N 之后"线程"还剩多少是 pthread。
---

> 源码：[ruby/ruby](https://github.com/ruby/ruby)，对照本机 `~/src/ruby` 的 **master**（commit `e83592ba14`，`ruby 4.1.0dev`）。文中行号均以该版本为准。
> 这是《协程实现》专栏第 6 篇，导航：[协程实现研究](/learning/coroutine/)。实验代码在仓库
> [`coroutine-notes/06-fiber-vm-stack/`](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/coroutine-notes/06-fiber-vm-stack)，
> `bash run.sh` 一条命令跑完。
> 实验环境：i7-10700（16 线程，2.9 GHz）/ Linux 6.18.49 / ruby 4.1.0dev `e83592ba14`，单进程单机。

第 1 篇给出过一张对照表，把 Ruby 的定位写成"有栈协程进了 VM：栈由 VM 分配、增长、守卫，你只能
通过 `resume/yield` 间接操作"。那句话是对的，但它只是结论。这一篇把结论拆开，回答五个具体问题：

1. 一个 Fiber 在 C 里到底是什么数据结构？和 Thread 差在哪几个字段？
2. `Fiber.new` 时有没有分配栈？栈什么时候才出现、从哪来、用完去哪？
3. `resume` 到 `yield` 之间，CPU 上真正发生了什么？为什么只要几十纳秒？
4. 为什么"double resume"必须报错，而 `transfer` 不会？状态机在保护什么？
5. 同一个 Ractor 里，Fiber 与 Thread 的边界在哪？4.1 的 M:N 调度改变了什么？

## 一、一个执行体 = 一个 EC + 两座栈

先立骨架。CRuby 里"能跑代码的东西"不是 Thread，也不是 Fiber，而是 `rb_execution_context_t`（EC，`vm_core.h:1090`）：

```c
// vm_core.h:1090
struct rb_execution_context_struct {
    VALUE *vm_stack;            /* 控制帧栈（VALUE 数组） */
    size_t vm_stack_size;
    rb_control_frame_t *cfp;    /* 当前帧指针 */

    struct rb_vm_tag *tag;      /* rescue/ensure 的跳转锚点 */
    rb_atomic_t interrupt_flag; /* 中断标志：抢占、Ctrl-C、Thread#raise 都落在这里 */

    rb_fiber_t *fiber_ptr;      /* 这个 EC 属于哪个 fiber */
    struct rb_thread_struct *thread_ptr; /* 以及哪个线程 */

    struct rb_id_table *local_storage;   /* thread/fiber local */
    VALUE storage;              /* Fiber[...] 的 storage */

    struct {
        VALUE *stack_start;     /* 机器栈的高/低水位，GC 靠它扫栈 */
        VALUE *stack_end;
        size_t stack_maxsize;
        jmp_buf regs;
    } machine;
};
```

EC 挂两座栈：`vm_stack`（YARV 的控制帧，Ruby 层调用只动它）和 `machine`（真正的 C 栈，穿过
C 函数时才动，字段见 `vm_core.h:1142-1151`）。Fiber 与 Thread 的差别，本质上就是**这两座栈归谁
分配、切换时怎么换**；两座栈各自的边界在第五节量化。

Fiber 本体是一个 `rb_context_t`（`cont.c:236`）加几个字段（`cont.c:281`）：

```c
// cont.c:236
typedef struct rb_context_struct {
    enum context_type type;     /* CONTINUATION_CONTEXT 或 FIBER_CONTEXT */
    int argc, kw_splat;
    VALUE self, value;          /* resume/yield 之间传的值 */
    struct cont_saved_vm_stack saved_vm_stack; /* 只有 continuation 用 */
    struct {
        VALUE *stack;           /* 机器栈已用的那一段（GC 扫描用） */
        VALUE *stack_src;
        size_t stack_size;
    } machine;
    rb_execution_context_t saved_ec;  /* 挂起时 EC 的完整快照 */
    rb_jmpbuf_t jmpbuf;               /* 只有 continuation 用 */
    struct rb_jit_cont *jit_cont;
} rb_context_t;
```

```c
// cont.c:281
struct rb_fiber_struct {
    rb_context_t cont;
    VALUE first_proc;                  /* Fiber.new 的 block */
    struct rb_fiber_struct *prev;      /* resume 图的父节点 */
    struct rb_fiber_struct *resuming_fiber;
    BITFIELD(enum fiber_status, status, 2);  /* created/resumed/suspended/terminated */
    unsigned int yielding : 1;
    unsigned int blocking : 1;         /* 会不会让调度器接管阻塞调用 */
    unsigned int killed : 1;
    struct coroutine_context context;  /* 只有 rsp + 影子栈指针 */
    struct fiber_pool_stack stack;     /* 从共享池借来的那块栈 */
};
```

对照线程（`vm_core.h:1191`）：

```c
// vm_core.h:1191
typedef struct rb_thread_struct {
    VALUE self;
    rb_ractor_t *ractor;
    rb_vm_t *vm;
    struct rb_native_thread *nt;       /* 真正的 pthread（或 M:N 的共享 nt） */
    rb_execution_context_t *ec;        /* 当前正在用的 EC */
    struct rb_thread_sched_item sched; /* 调度队列节点、等待原因 */
    VALUE last_status;                 /* $? */
    ...
    rb_nativethread_lock_t interrupt_lock;
    VALUE pending_interrupt_queue;     /* Thread#raise / Timeout 的投递队列 */
    struct rb_waiting_list *join_list;
    rb_fiber_t *root_fiber;            /* 每个线程都有一个根 fiber */
    VALUE scheduler;                   /* Fiber.scheduler */
    unsigned int blocking;
    ...
} rb_thread_t;
```

| 维度 | `rb_fiber_t` | `rb_thread_t` |
| --- | --- | --- |
| 本体的归属 | 一个 Ruby 对象（`TypedData`），GC 管理 | 一个 Ruby 对象（`TypedData`），GC 管理 |
| 执行上下文 | 自带 `cont.saved_ec`（挂起时整块快照） | 指向"当前正在跑的" `ec`（切换时改指针） |
| 机器栈 | 从**共享栈池**借，切换即换指针 | 由 `pthread_create` 给，或从 M:N 栈池借 |
| 原生线程 | 没有 | `nt`，一个 `rb_native_thread` |
| 内核对象 | 无 | pthread / 条件变量 / 中断锁 |
| 中断投递 | 只能由**同一线程**的 `Fiber#raise` / `#kill` 触发 | `pending_interrupt_queue` + `interrupt_lock`，可跨线程 |
| 生命周期 | `resume` 到结束即终止，栈还池 | `join`/`kill`/`value`，有 `ThreadGroup`、`$?` |
| 归属边界 | 绑定在创建它的线程上，跨线程 resume 直接 `FiberError` | Ractor 内的调度单位，可跨线程被调度 |

这就是"Fiber 比 Thread 轻"在 C 层的完整解释：**Fiber 少掉了内核对象和跨线程投递机制，只留下
一个 EC 快照、一块从池里借的栈、以及一台用三个字段实现的状态机。**

## 二、`Fiber.new` 不分配栈

第一遍读 `cont.c` 最容易错过的一行是这句：

```c
// cont.c:2525 fiber_initialize()
fiber->cont.saved_ec.storage = storage;
fiber->first_proc = proc;
fiber->stack.base = NULL;      /* ← 没有栈 */
fiber->stack.pool = fiber_pool; /* 只记住从哪个池借 */
```

`stack.base = NULL` 意味着 `Fiber.new` 不碰 `mmap`。栈要到第一次被调度时才出现：

```c
// cont.c:2951 fiber_store()
if (FIBER_CREATED_P(next_fiber)) {
    fiber_prepare_stack(next_fiber);
}
```

`fiber_prepare_stack` 做三件事（`cont.c:2547`）：从池里拿一块栈、从这块栈的**低地址端切出**
`vm_stack`（`fiber_pool_stack_alloca`，`cont.c:491`）、把 coroutine 的入口指向 `fiber_entry`：

```c
// cont.c:1122 fiber_initialize_coroutine()
fiber->stack = fiber_pool_stack_acquire(fiber_pool);
vm_stack = fiber_pool_stack_alloca(&fiber->stack, fiber_pool->vm_stack_size);
* vm_stack_size = fiber_pool->vm_stack_size;

coroutine_initialize(&fiber->context, fiber_entry,
                     fiber_pool_stack_base(&fiber->stack), fiber->stack.available);
sec->machine.stack_start = fiber->stack.current;
sec->machine.stack_maxsize = fiber->stack.available;
```

栈池本身也值得看一眼。它一次 `mmap` 出一批栈，每块栈的**尾部一页**用 `mprotect(PROT_NONE)`
设成守卫页（`cont.c:730`），块与块之间首尾相接；Fiber 结束后不 `munmap`，而是把栈推回空闲链表
（`fiber_pool_stack_release`，`cont.c:1014`）：

```c
// cont.c:793 fiber_pool_initialize()
fiber_pool->size = ((size / RB_PAGE_SIZE) + 1) * RB_PAGE_SIZE;
...
// cont.c:3808 Init_Cont()
fiber_pool_initialize(&shared_fiber_pool, stack_size, minimum_count, maximum_count, vm_stack_size);
```

尺寸来自 `vm_core.h:894-896`：机器栈 64K 个 `VALUE`（**512 KiB**），VM 栈 16K 个 `VALUE`
（**128 KiB**）。两者相加再加一页守卫页 ≈ **644 KiB 虚拟地址空间 / 个**，实测 10 万个
resume 后停住的 Fiber 一共 +63.5 GiB 虚拟内存，正好对上。

RSS 只有 **12.0 KiB/个**（实测），因为 `mmap` 的页是惰性的：栈往下长多少，才实际碰多少页。
而 `Fiber.new` 之后不 resume 的 10 万个对象只花 **0.9 KiB/个**——那就是 `rb_fiber_t` 加一个
`Proc` 的量级，栈一个字节都没分配。

## 三、切换的那四十行

`Fiber#resume` 走到 `fiber_switch`（`cont.c:2982`）时，做的事情按顺序是：

1. 把参数塞进目标 Fiber 的 `cont->value`（`resume` 的返回值将来就是 `Fiber.yield` 的返回值）；
2. 维护 resume 图：`current->resuming_fiber = resuming_fiber`、`target->prev = current`；
3. 把 `th->blocking` 减去当前 fiber 的贡献；
4. `fiber_store(target, th)`：做状态迁移，然后 `fiber_setcontext`。

真正的切换在 `fiber_setcontext`（`cont.c:1894`）：

```c
/* save old_fiber's machine stack - to ensure efficient garbage collection */
if (!FIBER_TERMINATED_P(old_fiber)) {
    STACK_GROW_DIR_DETECTION;
    SET_MACHINE_STACK_END(&th->ec->machine.stack_end);
    /* 省略 STACK_DIR_UPPER 方向判断：记下本次用到的栈区间 */
    old_fiber->cont.machine.stack_size = th->ec->machine.stack_end - th->ec->machine.stack_start;
    old_fiber->cont.machine.stack      = th->ec->machine.stack_start;
}
old_fiber->cont.saved_ec.machine.stack_start = th->ec->machine.stack_start;
old_fiber->cont.saved_ec.machine.stack_end   = FIBER_TERMINATED_P(old_fiber) ? NULL : th->ec->machine.stack_end;

struct coroutine_context *from = coroutine_transfer(&old_fiber->context, &new_fiber->context);
if (from == NULL) rb_syserr_fail(errno, "coroutine_transfer");

fiber_restore_thread(th, old_fiber);   /* 换 th->ec */
```

`coroutine_transfer` 是 `coroutine/amd64/Context.S:29-80` 里二十来行汇编，和第 2 篇手写的
`co_ctx_switch` 几乎一模一样：

```asm
subq $48, %rsp            # 6 个 callee-saved 的位置
movq %rbp, 40(%rsp); movq %rbx, 32(%rsp); movq %r12, 24(%rsp)
movq %r13, 16(%rsp); movq %r14,  8(%rsp); movq %r15,   (%rsp)
movq %rsp, (%rdi)         # 保存旧上下文的 rsp
movq (%rsi), %rsp         # 换成新上下文的 rsp
...                       # 恢复 6 个寄存器
addq $48, %rsp
ret                       # 跳到新栈上的返回地址
```

值得强调三点：

- **没有系统调用**。没有 `sigprocmask`（`ucontext` 的老毛病）、没有 `futex`、没有内核参与。
- **没有换地址空间**，所以没有 TLB flush、没有 CR3 写。这是它比线程切换便宜两个数量级的根本原因。
- **`struct coroutine_context` 只存一个 `rsp`**（`coroutine/amd64/Context.h:152` 的
  `coroutine_initialize` 把栈顶对齐到 16 字节，压入 `NULL` 和入口地址，让第一次 `ret`
  落进 `fiber_entry`）。六个 callee-saved 寄存器是在切换时压在被切走的那个栈上的——不在结构体里。

`fiber_entry`（`cont.c:1088`）是新 Fiber 的第一条 C 代码，它做两件事：`fiber_restore_thread`
把 `th->ec` 换到目标 EC（`ec_switch`，`cont.c:1055`，其中还顺手补一次 trap 中断，防止信号在切换
窗口里丢掉），然后 `rb_fiber_start`（`cont.c:2793`）用 `rb_vm_invoke_proc` 执行那个 block。

于是"一次切换"的真实成本是：**7 个寄存器 + 一次 `ret` + 几次指针赋值**。实测（3 次运行取中位数）：

| 操作 | ns/次 |
| --- | --- |
| `Fiber#resume` / `Fiber.yield` | 92–106 |
| `Fiber#transfer` | 43–61 |
| 两个 Thread 经 `Queue` 交接 | 3000–3200 |

`transfer` 比 `resume/yield` 快将近一倍，差在 `fiber_switch` 里那段只有 `resume` 才走的记账
（`prev`/`resuming_fiber`/`yielding`，`cont.c:3040-3044`）以及 `fiber_resume_kw` 的五项检查
（`cont.c:3231`）。**这点差距在百万次切换里才看得出来，不该拿来选型**——真正贵的是线程的 3 µs，
而那 3 µs 里有 2 个系统调用和一次调度器决策。

## 四、状态机在保护什么

`fiber_status` 只有四个值（`cont.c:268`），状态图也简单：

```
Fiber.new → CREATED ──resume──→ RESUMED ──yield/transfer──→ SUSPENDED
                │                  │                            │
                │                  └──── 跑完 ────→ TERMINATED ←┘
                └────────── kill ─────────────────────↑
```

真正有意思的是 `prev`、`resuming_fiber`、`yielding` 这三个字段——它们不是状态机的一部分，
而是**resume 图的拓扑约束**。`Fiber#resume` 在切换前先做五项检查（`cont.c:3231`）：

```c
if (argc == -1 && FIBER_CREATED_P(fiber))        rb_raise(rb_eFiberError, "cannot raise exception on unborn fiber");
else if (FIBER_TERMINATED_P(fiber))              rb_raise(rb_eFiberError, "attempt to resume a terminated fiber");
else if (fiber == current_fiber)                 rb_raise(rb_eFiberError, "attempt to resume the current fiber");
else if (fiber->prev != NULL)                    rb_raise(rb_eFiberError, "attempt to resume a resumed fiber (double resume)");
else if (fiber->resuming_fiber)                  rb_raise(rb_eFiberError, "attempt to resume a resuming fiber");
```

为什么"double resume"必须报错？因为非对称 resume 隐含一条**树**结构：每个被 resume 的 fiber
只有一个"父"，yield 时按 `prev` 回到父（`return_fiber`，`cont.c:2915`）。如果允许一个父同时
resume 两个子 fiber，yield 就不知道该回谁——这不是实现限制，是 `resume/yield` 这套语义自身的
冲突。`transfer` 没有这个问题，因为它根本不需要"回哪去"：目标是自己指定的，所以它只在
`fiber_switch` 里传 `resuming_fiber = NULL`，不建立父子关系。

同一套字段还解释了另外两个行为：

- **Fiber 不能跨线程**。`fiber_switch` 第一件事就是比对 `cont_thread_value(cont) != th->self`
  （`cont.c:3000`），不等就 `FiberError: fiber called across threads`。原因很实在：`saved_ec`
  里的 `interrupt_flag`、`local_storage`、`tag` 链都是绑定线程的，跨线程恢复等于把两个线程的
  VM 状态拼在一起。
- **`Fiber#kill` 用的是一条不可捕获的异常**。`rb_fiber_m_kill`（`cont.c:3609`）置 `killed = 1`，
  被唤醒的 fiber 在 `fiber_check_killed`（`cont.c:2969`）里跳 `RUBY_TAG_FATAL`、`errinfo = RUBY_FATAL_FIBER_KILLED`，
  `rb_fiber_start` 认这个特殊值并静默终止（`cont.c:2835-2840`）——所以 `rescue Exception` 拦不住它。

终止路径也闭环：`rb_fiber_terminate`（`cont.c:3209`）→ `rb_fiber_close`（`cont.c:3202`）置
`TERMINATED` 并释放 EC 资源 → 切回父 fiber → 栈在返回途中还给池（`cont.c:3064` 的
`fiber_stack_release`）。注意顺序：**先把 `machine.stack` 置空再切走**，否则 GC 会去扫一块
已经还给池的栈。

## 五、两座栈，两套上限

`bench_stack.rb` 用一个 lambda 递归到 `SystemStackError`，分别测"纯 Ruby 调用"（只吃 VM 栈）
和"穿过 C 函数"（`[n].each { ... }`，还要吃机器栈）：

| 执行体 | 纯 Ruby 递归 | 穿过 C 递归 |
| --- | --- | --- |
| root fiber（线程主栈） | 11910 | 4094 |
| `Fiber.new` | 1483 | 510 |
| `Thread.new` | 11909 | 1162 |

读这张表要注意两件事：

1. **纯 Ruby 递归的深度只由 VM 栈决定**。Fiber 的 VM 栈是 128 KiB、Thread 是 1 MiB，正好 8 倍，
   深度也正好 8 倍（1483 × 8 ≈ 11900）。这说明 YARV 下 Ruby 到 Ruby 的调用**不消耗机器栈**，
   只在 `vm_stack` 上压控制帧。
2. **穿过 C 的递归才吃机器栈**，深度直接砍到 1/3 左右；Fiber 的 512 KiB 机器栈只有 Thread
   1 MiB 的一半，于是 510 vs 1162。

上限是算出来的，不是撞出来的：每次函数调用前 VM 调 `rb_ec_stack_check`（`gc.c:2926`），它比较
`stack_maxsize` 与当前水位（`stack_check`，`gc.c:2903`），超了就直接抛 `SystemStackError`。
守卫页是最后一道保险——如果 C 扩展自己递归过头，撞到 `PROT_NONE` 那一页会 `SIGSEGV`，
在 `[lo, hi)` 区间里被 CRuby 的 SIGSEGV handler 认出来（第 2 篇 `demo_guard.c` 演示过同一机制）。

由此得到一条实践结论：**Fiber 的栈是固定尺寸的**。Rails 里那些"深递归 + C 扩展"的代码路径，
在 Fiber 里会比在线程里更早炸。真需要更深，改 `RUBY_FIBER_MACHINE_STACK_SIZE`（`vm.c:3873`
读的就是这个环境变量），代价是每 Fiber 的虚拟地址空间线性上升。

## 六、Fiber 与 Thread：C 层的六个决定性差异

### 6.1 谁在真正跑

`Thread.new` 在默认路径下打一次 `pthread_create`（`thread_pthread.c:823`，由
`native_thread_create` 分派，`thread_sched.c:2298`），线程的机器栈由 pthread 提供（
`thread_pthread.c:794`），VM 栈由 `rb_ec_initialize_vm_stack`（`vm.c:4216`）在启动时建立。
Fiber 完全没有这一步：它的"启动"就是 `coroutine_initialize` 往自己那块池化栈上压几个指针。

创建成本的差距就是这一步的距离：

| 操作 | 成本 |
| --- | --- |
| `Fiber.new`（不 resume） | 0.46 µs / 0.9 KiB |
| `Fiber.new + resume + 跑完` | 1.37 µs |
| `Thread.new + join` | 28.4 µs |

20 倍。而且这还没算线程的 2.5 MiB 虚拟地址空间——10 万个 Thread 会把 `VmSize` 顶到 250 GiB，
10 万个 Fiber 只要 63 GiB。

### 6.2 谁持有 EC

线程的 EC 是"当前正在跑的那个"（`th->ec`，切换时只改指针）；Fiber 的 EC 是"挂起时的整块快照"
（`cont.saved_ec`，`cont_save_thread` 直接 `*sec = *th->ec`，`cont.c:1529`）。

这里有个容易忽略的不对称：**每个线程都必然有一个 root fiber**。`rb_threadptr_root_fiber_setup`
（`cont.c:2852`）在创建线程时造一个 `rb_fiber_t`，用 `coroutine_initialize_main` 把它的
`stack_pointer` 设成 `NULL`（表示"栈就是当前 pthread 的栈，别管"）。所以你写的
`Fiber.current` 永远不是 `nil`——主线程里它是一个 root fiber，`resume/yield` 的父子关系也是
以它为根。

### 6.3 调度权：一个靠抢，一个靠让

Fiber 的让出点只有寥寥几个：`Fiber.yield`、`Fiber#resume`/`#transfer`、fiber 结束、
`Fiber#kill`/`#raise`（后者其实也是 resume）。**没有任何人能打断一个正在跑的 Fiber。**
`bench_preempt.rb` 里一节死循环的 fiber 会让主 fiber 永远回不来——不是卡住，是 cooperative
语义上就不该回来。

Thread 不一样。timer thread（`thread_sched.c:2530`）会周期性做 timeslice 检查，给正在跑的
线程置中断标志；线程在 VM 的检查点响应后进入调度。调度器用 `sched->running` 这个"令牌"保证
同一 Ractor 内只有一个线程在跑 Ruby 代码（`thread_sched_set_running`，`thread_sched.c:555`；
其他人 `thread_sched_wait_running_turn`，`thread_sched.c:716`）。这就是 GVL 在本版本里的形态。

实测（同一台 16 核机器，一次运行的结果；多跑几次 ratio 在 1.0–1.1 与 0.5–0.6 之间波动）：

```
1 thread  x 40,000,000 次加法   0.633 s
2 threads x 20,000,000 次加法   0.647 s   ratio 1.02   ← 没有并行
2 Ractors x 20,000,000 次加法   0.316 s   ratio 0.50   ← 真并行
```

**Fiber 和 Thread 在这条上是一致的：它们都不是并行单位。** 想用满 CPU 只有 Ractor（或进程）。
Fiber 提供的只是"更便宜的切换"，不是"更多的 CPU"。

### 6.4 阻塞：Fiber 阻塞的是整个线程

一个 Fiber 调用 `sleep` / `read` / `Net::HTTP.get`，默认会阻塞它所在的**整个线程**——因为
底层 `poll/read` 是阻塞系统调用，内核不认 Fiber。

CRuby 为此加了两个东西：

- 一个 `blocking` 标志。`Fiber.new(blocking: false)` 创建非阻塞 Fiber，`Fiber.blocking{}`
  临时变成阻塞（`fiber_blocking_yield`，`cont.c:3117` 里改 `th->blocking` 计数）。
- 一组 scheduler 钩子。设了 `Fiber.set_scheduler(obj)`（`scheduler.c:543`）之后，`io_wait`
  （`scheduler.c:856`）、`block/unblock`（`scheduler.c:770-789`）、`kernel_sleep` 这些阻塞点
  会先问 scheduler，由它决定"是挂起这个 fiber 还是真的阻塞"。

所以正确的表述是：**Fiber 本身不提供异步，scheduler 才提供异步**。没有 scheduler 时，
`Fiber.new(blocking: false)` 只是把标志位置成 0，行为与阻塞 Fiber 一样。这也是判断一个 Ruby
异步方案是否可用的第一问：它实现 scheduler 接口了吗，覆盖面够不够（Fiber 钩不住 C 扩展里的
阻塞调用，那是这套机制的天花板）。

### 6.5 生命周期与隔离

| | `rb_fiber_t` | `rb_thread_t` |
| --- | --- | --- |
| 结束方式 | 跑完 / `kill` / `raise`，栈还池 | `join` / `kill` / `raise`，回收 pthread |
| 结果传递 | `resume` 的返回值 | `Thread#value`、`$?` |
| 错误传播 | 未捕获异常 → 回到父 fiber | `report_on_exception` / `abort_on_exception` |
| 跨执行体搬动 | 禁止（`fiber called across threads`） | 由 Ractor 调度，可换 nt |
| 中断投递 | 只能同线程 | `pending_interrupt_queue` + `interrupt_lock` |
| 可阻塞 IO 并行 | 否（除非 scheduler 换栈） | 是（阻塞时让出 running 令牌） |

### 6.6 M:N 之后，"Thread = pthread" 只剩默认路径

4.1 的线程调度器已经不保证一个 Ruby 线程一个 pthread。`RUBY_MN_THREADS` 默认值是 0
（`thread_sched.c:107-109` 的注释）：

```
-1 = 什么都不走 M:N；0 = 默认（Ractor 的线程走 M:N，主 Ractor 不走）；
 1 = 主 Ractor 的线程也走；2 = 连主线程也走
```

走 M:N 时 `native_thread_create` 会转向 `native_thread_create_shared`（`thread_sched_mn.c:1127`），
从共享栈池里切栈、在共享 nt 上跑——**换句话说，M:N 的 Thread 本身就是用协程实现的**。
`thread.c:578-581` 的注释把这点写得很直白："带 coroutine context 的线程不拥有它的原生线程"。

这不改变上文的任何结论（Fiber 仍然是 VM 层的栈切换，Thread 仍然受 running 令牌约束），
但它改变了一个工程直觉：**"线程贵"这个前提正在被削平**。以后判断"该用 Thread 还是 Fiber"，
成本差异会越来越小，剩下的差异是语义：需不需要跨线程投递中断、需不需要 `join`、能不能
被调度器抢占。

## 七、顺带一说：Continuation 为什么躺在同一个文件里

`cont.c` 里除了 Fiber，还有 `Continuation`。两者共用一个 `rb_context_t`，但实现哲学相反：

- **Continuation 拷贝栈**。`cont_capture`（`cont.c:1742`）把当前机器栈整段 `MEMCPY` 到堆上
  （`cont_save_machine_stack`，`cont.c:1480`），`callcc` 返回后靠 `ruby_longjmp` +
  `cont_restore_0`（`cont.c:1970`）把栈内容原样拷回去，所以一个 continuation 可以被调用多次。
- **Fiber 换栈**。栈是 Fiber 自己的，切过去就行，一次性的，结束后还池。

同一个结构体、两个字段（`machine.stack` / `machine.stack_src`）承担了这两种语义：对 Fiber
来说 `stack_src` 基本不用，对 Continuation 来说它是命根子。这也解释了为什么 `rb_callcc`
（`cont.c:2106`）在现代 CRuby 里仍然存在但基本没人用——它是 `setjmp/longjmp` 时代的遗产，
而 Fiber 是"重新实现一遍，但这次用换栈"。

## 八、拿这些结论做什么

1. **别把 Fiber 当异步用。** 没有 scheduler，`Fiber` 只是个能中途返回的闭包；`sleep` 照样
   阻塞线程。要异步，先确认框架实现了 scheduler（`async` gem、Falcon 是这条路上的）。
2. **Fiber 的优势是内存与创建成本，不是切换成本。** 切换 95 ns vs 3.1 µs 听起来是 33 倍，
   但两者都在"每次操作不到微秒"的量级；真正拉开差距的是每实例 12 KiB vs 20 KiB + 2.5 MiB
   虚拟地址空间，以及 1.4 µs vs 28 µs 的创建。
3. **不要指望 Fiber 并行。** 同一 Ractor 内 Thread 也不并行；并行单位是 Ractor。
4. **不要跨线程搬 Fiber。** 这是 C 层直接禁止的（`cont_thread_value` 比对），不是风格问题。
5. **Fiber 的栈是固定尺寸。** 深递归 + C 扩展的组合在 Fiber 里更容易 `SystemStackError`；
   必要时调 `RUBY_FIBER_MACHINE_STACK_SIZE`，并意识到代价是虚拟地址空间。
6. **M:N 之后线程变便宜了**，选型的默认答案会更偏向 Thread；Fiber 该留给"需要十万个轻量
   执行体"和"由 scheduler 统一接管阻塞"的场景。

## 九、复现

```console
$ cd coroutine-notes/06-fiber-vm-stack
$ RUBY=/home/sky/src/ruby/ruby bash run.sh
ruby: ruby 4.1.0dev (2026-11-02T08:40:53Z master e83592ba14) +PRISM [x86_64-linux]

===== 1. 切换成本 =====
Fiber resume/yield                  105.6 ns/switch
Fiber transfer (2 per round)         61.3 ns/switch
Thread handoff (Queue)             3170.2 ns/switch
...
```

每个脚本都可以单独跑，`N=` 环境变量改迭代次数。数字随机器变化，**要比较的是同一台机器上的
比例**，不是绝对值。

## 十、源码索引

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@e83592ba14`](https://github.com/ruby/ruby/tree/e83592ba14)。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `vm_core.h` | L894-L896 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L894-L896) |
| `vm_core.h` | L1090 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L1090) |
| `vm_core.h` | L1142-L1151 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L1142-L1151) |
| `vm_core.h` | L1191 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L1191) |
| `cont.c` | L236 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L236) |
| `cont.c` | L268 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L268) |
| `cont.c` | L281 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L281) |
| `cont.c` | L491 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L491) |
| `cont.c` | L730 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L730) |
| `cont.c` | L1014 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L1014) |
| `cont.c` | L1055 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L1055) |
| `cont.c` | L1088 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L1088) |
| `cont.c` | L1480 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L1480) |
| `cont.c` | L1529 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L1529) |
| `cont.c` | L1742 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L1742) |
| `cont.c` | L1894 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L1894) |
| `cont.c` | L1970 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L1970) |
| `cont.c` | L2106 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L2106) |
| `cont.c` | L2547 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L2547) |
| `cont.c` | L2793 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L2793) |
| `cont.c` | L2835-L2840 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L2835-L2840) |
| `cont.c` | L2852 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L2852) |
| `cont.c` | L2915 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L2915) |
| `cont.c` | L2969 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L2969) |
| `cont.c` | L2982 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L2982) |
| `cont.c` | L3000 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L3000) |
| `cont.c` | L3040-L3044 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L3040-L3044) |
| `cont.c` | L3064 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L3064) |
| `cont.c` | L3117 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L3117) |
| `cont.c` | L3202 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L3202) |
| `cont.c` | L3209 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L3209) |
| `cont.c` | L3231 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L3231) |
| `cont.c` | L3609 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L3609) |
| `coroutine/amd64/Context.S` | L29-L80 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/coroutine/amd64/Context.S#L29-L80) |
| `coroutine/amd64/Context.h` | L152 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/coroutine/amd64/Context.h#L152) |
| `gc.c` | L2903 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc.c#L2903) |
| `gc.c` | L2926 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc.c#L2926) |
| `vm.c` | L3873 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm.c#L3873) |
| `vm.c` | L4216 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm.c#L4216) |
| `thread_pthread.c` | L794 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/thread_pthread.c#L794) |
| `thread_pthread.c` | L823 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/thread_pthread.c#L823) |
| `thread_sched.c` | L107-L109 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/thread_sched.c#L107-L109) |
| `thread_sched.c` | L555 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/thread_sched.c#L555) |
| `thread_sched.c` | L716 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/thread_sched.c#L716) |
| `thread_sched.c` | L2298 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/thread_sched.c#L2298) |
| `thread_sched.c` | L2530 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/thread_sched.c#L2530) |
| `scheduler.c` | L543 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/scheduler.c#L543) |
| `scheduler.c` | L770-L789 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/scheduler.c#L770-L789) |
| `scheduler.c` | L856 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/scheduler.c#L856) |
| `thread_sched_mn.c` | L1127 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/thread_sched_mn.c#L1127) |
| `thread.c` | L578-L581 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/thread.c#L578-L581) |

<!-- source-index:end -->

---

**延伸阅读**

- [Fiber 文档](https://docs.ruby-lang.org/en/master/Fiber.html)：`blocking:`/`storage:` 的
  语义，以及 "Non-blocking fibers" 一节对 scheduler 的约定。
- [Fiber::Scheduler 文档](https://docs.ruby-lang.org/en/master/Fiber/Scheduler.html)：钩子的
  完整列表；对照 `scheduler.c` 读，能看清哪些阻塞点被接管了。
- [Samuel Williams: Fiber scheduler 的设计动机](https://github.com/ruby/ruby/blob/master/scheduler.c)
  （`scheduler.c` 顶部的注释）：为什么钩子是 `block/unblock/io_wait` 这三个粒度。
- 本专栏第 1 篇的对照表、第 2 篇的 `co_ctx_switch`：本篇的 `coroutine_transfer` 与它是同一套
  ABI 约束下的两种写法，对照读能看清 CRuby 额外存的只有"栈区间"和"ASAN/影子栈"。
