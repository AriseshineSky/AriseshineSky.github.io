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
> 术语地图：[CRuby 内部术语地图](/posts/cruby-internals-glossary/)。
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
    rb_execution_context_t saved_ec;  /* Fiber 自己的 EC；continuation 才是挂起时的快照 */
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
| 执行上下文 | 自带 `cont.saved_ec`（Fiber 自己的 EC，运行时原地更新） | 指向"当前正在跑的" `ec`（切换时改指针） |
| 机器栈 | 从**共享栈池**借，切换即换指针 | 由 `pthread_create` 给，或从 M:N 栈池借 |
| 原生线程 | 没有 | `nt`，一个 `rb_native_thread` |
| 内核对象 | 无 | pthread / 条件变量 / 中断锁 |
| 中断投递 | 只能由**同一线程**的 `Fiber#raise` / `#kill` 触发 | `pending_interrupt_queue` + `interrupt_lock`，可跨线程 |
| 生命周期 | `resume` 到结束即终止，栈还池 | `join`/`kill`/`value`，有 `ThreadGroup`、`$?` |
| 归属边界 | 绑定在创建它的线程上，跨线程 resume 直接 `FiberError` | Ractor 内的调度单位，可跨线程被调度 |

这就是"Fiber 比 Thread 轻"在 C 层的完整解释：**Fiber 少掉了内核对象和跨线程投递机制，只留下
一个 EC（`cont.saved_ec`）、一块从池里借的栈、以及一台用三个字段实现的状态机。**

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

### 3.1 一次切换到底保存了什么

把切换说成“保存 PC 和寄存器”不算错，但它只覆盖了机器层的一半。按“这份状态归谁所有”分四层，
就能看清 `coroutine_transfer` 为什么（非 CET 路径）只碰 7 个机器字：

| 层 | 具体内容 | 存在哪里 | 谁负责 |
| --- | --- | --- | --- |
| CPU 机器状态 | `rsp`、`rbp`/`rbx`/`r12`-`r15`、返回地址（RIP）、整个 C 栈、CET 影子栈指针 | 旧 Fiber 的栈 + `coroutine_context.stack_pointer` | `coroutine_transfer` |
| YARV VM 状态 | `vm_stack`、`cfp`（含 `pc`/`sp`/`ep`/`iseq`）、`tag`、`local_storage`、`storage`、`errinfo`、`interrupt_flag` | `fiber->cont.saved_ec` | `ec_switch` 只换指针 |
| Fiber 调度状态 | `status`、`value`/`argc`/`kw_splat`、`prev`、`resuming_fiber`、`yielding`、`blocking`、`killed` | `rb_fiber_t` | `fiber_switch` / `fiber_store` |
| 线程/进程共享状态 | TLS、`errno`、signal mask、FP 控制字、堆、全局变量、fd | pthread / 进程 | 故意不按 Fiber 保存 |

#### 机器层：PC 不是一个字段，而是栈上的返回地址

`coroutine_transfer` 是一个普通 C 函数，调用点已经替它把返回地址压进了旧 Fiber 的栈：

```asm
call coroutine_transfer     # 压入返回地址（RIP）
subq $48, %rsp              # 给 6 个 callee-saved 腾位置
movq %rbp, 40(%rsp)         # 保存 rbp
movq %rbx, 32(%rsp)
movq %r12, 24(%rsp)
movq %r13, 16(%rsp)
movq %r14,  8(%rsp)
movq %r15,   (%rsp)
movq %rsp, (%rdi)           # 旧 Fiber 只记一个 rsp
movq (%rsi), %rsp           # 换到新 Fiber 的栈
...
addq $48, %rsp
ret                         # 弹出新栈上的返回地址到 RIP
```

所以 `struct coroutine_context` 里只有 `stack_pointer` 和 `argument`，没有 `pc` 字段
（`coroutine/amd64/Context.h:110-133`）。**PC 就是 `call` 压进去、`ret` 弹出来的那个返回地址**；
它和 6 个寄存器一起躺在旧 Fiber 的栈上。`rsp` 是唯一需要写进结构体的东西，因为它是找到
“返回地址 + 寄存器块 + 局部变量”的入口。新 Fiber 第一次运行时，`coroutine_initialize`
预先在栈顶放好入口地址和 6 个 0，`ret` 就直接落进 `fiber_entry`
（`coroutine/amd64/Context.h:20`、`coroutine/amd64/Context.h:152-214`）。

为什么是这 6 个寄存器？System V AMD64 ABI 把 `rbx`、`rbp`、`r12`-`r15` 定为 callee-saved：
调用者可以假设它们在 `call` 返回后不变；`rax`、`rcx`、`rdx`、`rsi`、`rdi`、`r8`-`r11` 是 caller-saved，
`call` 之后本来就允许被改。切换发生在 `call coroutine_transfer` 之后，编译器已经把活跃的
caller-saved 值落到栈上或搬进 callee-saved 里，所以只保存 callee-saved 就够。**如果切换不是发生在
函数调用边界**——比如信号处理里抢占，或者用内联汇编在表达式中间切——就必须保存所有活跃寄存器，
因为没有 ABI 替你担保哪些值是死的。（这篇只讨论 amd64 SysV；Windows x64 的 callee-saved 集合不同，
`rdi`/`rsi` 和 `xmm6`-`xmm15` 也要保存，但“机器层 / VM 层 / 调度层”的分法不变。）

栈本身也是状态，而且比寄存器更重要：返回地址链、每个 C 帧的局部变量、编译器 spill 的临时值、
调用下一个函数用的出参区，全在栈上。只复制寄存器、不换栈，恢复出来的 `rsp` 会指向另一条调用链，
`ret` 一跳就错。`rbp` 单独列出来，是因为它既是 callee-saved，又是栈回溯的帧链锚点；
漏掉它，异常 backtrace、调试器和 profiler 都会断。

启用 CET 影子栈时，机器层还多一份状态：硬件用第二条栈记录返回地址，`ret` 会同时校验普通栈和
影子栈。`Context.S` 在保存 GPR 之后用 `rdsspq` 读出旧影子栈指针、压进普通栈，恢复时用
`rstorssp` 切回去（`coroutine/amd64/Context.S:38-68`）；`Context.h` 还会为新 Fiber 分配影子栈并
初始化 token（`coroutine/amd64/Context.h:176-213`）。只换 `rsp` 不换影子栈，第一次 `ret` 就会
撞上 shadow stack 校验失败。

#### VM 层：`saved_ec` 不是“挂起时快照”

机器栈只保证 C 代码能接着跑；Ruby 代码的下一步由 VM 的 EC 决定。这里有一个容易读错的名字：
`rb_context_t.saved_ec` 对 Fiber 来说**不是**挂起时复制出来的快照，而是这个 Fiber 自己的 EC。
`ec_switch` 的核心只有一句（另外还顺手更新 ractor 的 current EC、补一次 trap 中断）：

```c
/* cont.c:1054-1081（节选） */
th->ec = &fiber->cont.saved_ec;
```

运行时 `th->ec` 就指向它，EC 原地更新；切走时不需要再拷贝。只有 Continuation 在 capture 时
通过 `cont_save_thread` 做 `*sec = *th->ec` 的整块复制（`cont.c:1529-1541`），恢复时再逐字段拷回
（`cont.c:1863-1888`）。Fiber 创建时 `cont_init` 也会先复制一份创建者的 EC，但那是初始化，不是
挂起快照；`fiber_t_alloc` 清掉 `vm_stack`、`fiber_prepare_stack` 重置 `tag`/`local_storage` 之后，
它就成了这个 Fiber 自己的执行上下文（`cont.c:1667-1676`、`cont.c:2311-2331`、`cont.c:2546-2563`）。

EC 里跟 Fiber 走的东西，至少要包括：

- `vm_stack` 与 `cfp`：YARV 的控制帧栈和当前帧。每个 `rb_control_frame_t` 里有 `pc`、`sp`、`ep`、
  `_iseq`、`self`、`block_code`、`jit_return`（`vm_core.h:956-967`）。所以 Ruby 层也有一个 PC：
  `cfp->pc` 指向 ISEQ 里的当前位置，VM 循环从这里继续。它和机器层的 RIP 是两回事：RIP 决定 `coroutine_transfer`
  返回到 C 的哪一行，`cfp->pc` 决定 VM 循环从 Ruby 字节码的哪一条继续。
- `tag`：`rescue`/`ensure` 的跳转锚点；不同 Fiber 的异常栈不能混。
- `local_storage` 与 `storage`：`Thread#[]`/`Fiber#[]` 及 fiber-local 变量；必须按 Fiber 隔离。
- `interrupt_flag`、`errinfo`、`raised_flag`、`root_lep`/`root_svar`：中断、当前异常、eval 环境，
  都是“这个执行体走到哪了”的一部分（`vm_core.h:1090-1151`）。

还有一组只服务 GC 的字段：`machine.stack_start` / `stack_end`。Fiber 被挂起时，
`fiber_setcontext` 在切换前把旧 Fiber 实际用到的机器栈区间写进 `saved_ec.machine`
（`cont.c:1898-1914`）；这样 GC 在别的 Fiber 上运行时，仍然能扫描到挂起 Fiber 的栈上
那些只有 C 栈引用的 VALUE。漏掉这一步，栈上的对象会被误回收——这跟“程序能不能接着跑”
无关，但跟“跑的时候对象还在不在”有关。

#### Fiber 层：调度语义不是 CPU 状态

`fiber_switch` 在真正换栈之前还会写 `cont->argc`、`cont->kw_splat`、`cont->value`，维护
`prev`/`resuming_fiber`/`yielding`，并按 `th->blocking` 调整线程的阻塞计数
（`cont.c:3040-3059`）；`fiber_store` 负责 `CREATED/RESUMED/SUSPENDED/TERMINATED` 的状态迁移
（`cont.c:2951-2965`）。这些字段不进寄存器，也不进 `coroutine_context`，但它们是恢复后
“这次 resume 该返回什么、下一步允许 resume 谁”的依据。把它们丢了，机器层能 `ret` 回去，
Ruby 层却不知道自己在等什么。

#### 恢复：`ret` 之后分四步交还控制权

切走和切回走的是同一个 `coroutine_transfer`，只是 `rdi`/`rsi` 两个参数对调。恢复侧按顺序发生
四件事：

1. **换 `rsp`、弹寄存器、`ret`。** `movq (%rsi), %rsp` 之后，从目标栈上依次恢复
   `rbp`/`rbx`/`r12`-`r15`，`addq $48, %rsp` 把寄存器块让出来，`movq %rdi, %rax` 把“谁切给我”
   作为返回值交给调用点，最后 `ret` 把栈顶的返回地址弹进 `RIP`（`coroutine/amd64/Context.S:57-86`）。
   栈顶此时有两类可能：
   - 目标 Fiber 之前被切走过：返回地址是它上次停在 `fiber_setcontext` 里
     `call coroutine_transfer` 的下一条指令，返回的 `from` 非 `NULL`；
   - 目标是第一次运行：`coroutine_initialize` 预置的栈顶是入口 `fiber_entry`，`ret` 直接进去
     （`coroutine/amd64/Context.h:152-214`）。
2. **切 EC。** 新 Fiber 在 `fiber_entry` 里第一件事是 `fiber_restore_thread(thread, fiber)`
   （`cont.c:1111`）；旧 Fiber 恢复时则由 `fiber_setcontext` 返回前的
   `fiber_restore_thread(th, old_fiber)` 完成（`cont.c:1935`）。两者都落到 `ec_switch`
   （`cont.c:1055`）：`th->ec = &fiber->cont.saved_ec`，同时更新 Ractor 的 current EC，并在主线程上
   补一次 trap 中断。**EC 里的 `vm_stack`/`cfp`/`tag`/`errinfo`/`local_storage`/`storage` 不需要
   逐字段恢复**——切走期间它们就躺在目标 Fiber 自己的 `saved_ec` 里，恢复只是把 `th->ec` 指回去。
3. **交回 VM 循环。** 从 `fiber_setcontext` 返回到 `fiber_store` → `fiber_switch`
   （`cont.c:2982`）。`fiber_switch` 摘下 `th->ec->fiber_ptr->cont.value` 作为这次
   `resume`/`yield` 的返回值（`cont.c:3077-3078`），检查 `killed`，再返回到调用它的 Ruby 方法。
   此时 `cfp->pc` 仍指向该 Fiber 上次停下的那条字节码，下一轮 `vm_exec` 从这里继续。
4. **恢复调度语义与 GC 视野。** `fiber_switch` 尾部按 `current_fiber->blocking` 回补 `th->blocking`、
   检查中断并触发 `RUBY_EVENT_FIBER_SWITCH`（`cont.c:3069-3075`）；`fiber_setcontext` 在切走前写入
   旧 Fiber 的 `saved_ec.machine.stack_start/end`（`cont.c:1898-1914`），让 GC 在别的 Fiber 上运行时
   知道该扫哪一段栈。新 Fiber 的 `stack_start` 在 `fiber_initialize_coroutine` 里就设好，`stack_end`
   在它第一次被切走时更新。

把这四步和上一节的保存清单对齐：`rsp` 是唯一写进结构体的机器字；6 个 callee-saved 和返回地址
留在各自栈上；EC 和调度元数据原地不动，只换指针。

#### 哪些东西故意不保存

| 不保存 | 原因 |
| --- | --- |
| `rax`/`rcx`/`rdx`/`rsi`/`rdi`/`r8`-`r11` | caller-saved；`call` 边界上编译器已认为它们是死的 |
| `rflags` | 条件码在函数调用边界上本来就不保证；切换不依赖上一条指令的 flag |
| `xmm`/`ymm`/`zmm` | SysV ABI 全是 caller-saved；活跃值由编译器 spill 到栈 |
| MXCSR 控制位 / x87 控制字 | ABI 要求 callee 保留，但 CRuby 的 `coroutine_transfer` 不碰它们；Ruby 也不按 Fiber 改舍入模式 |
| signal mask | 线程级状态；Fiber 共享同一个 pthread，`sigprocmask` 会影响整个线程 |
| `errno` / TLS | 线程级（`__thread`），不是 Fiber 级；`Fiber.yield` 不保存/恢复它 |
| 堆、全局变量、fd、`$stdout` | 进程/线程共享，按设计就不属于某个 Fiber |

最后两行是实践里最容易踩的：在 Fiber 里改 `errno` 或在 C extension 里改 MXCSR 舍入模式，
切到另一个 Fiber 再切回来，值不会自动恢复。Ruby 层通常感觉不到，因为 Ruby 不依赖 `errno`
跨 `yield`；但写 C extension 或 profiler 时要知道这是“线程共享”的边界，不是 Fiber 的。

所以回答开头那个问题：**“保存 PC + 寄存器”只保存了机器层，而且 PC 还不是显式保存的——
它是栈上的返回地址。** 一个 Fiber 能接着跑，至少需要：

1. 机器栈（返回地址链、局部变量、spill、6 个 callee-saved 寄存器块）；
2. 机器栈指针 `rsp`（`coroutine_context.stack_pointer`）；
3. VM 的 EC（`vm_stack`、`cfp`/Ruby PC、`tag`、local storage、storage、errinfo 等）；
4. Fiber 的调度元数据（状态、resume 图、传入值、blocking）；
5. 可选的工具链状态（CET 影子栈、ASan/TSan 的 fake stack / fiber 句柄）。

前四层里，1+2 是 `coroutine_transfer` 的四十行，3 是 `ec_switch` 换指针，4 是 `fiber_switch`
的记账。把这三段分开读，就不会再把“保存寄存器”误当成“保存了整个程序状态”。

### 3.2 Thread 切换：默认交给内核，M:N 复用同一套 `coroutine_transfer`

Fiber 能把保存/恢复压缩成 7 个寄存器，是因为切换发生在同一个线程里、由一段汇编主动完成。
Thread 要分两条路径看，而 4.1 里两条都在。

#### 默认路径：1:1 dedicated pthread

`native_thread_create`（`thread_sched.c:2298`）在 Ractor 没启用 M:N 时走
`native_thread_create_dedicated`（`thread_sched.c:1938`）：它 `pthread_create` 一个原生线程
（`thread_pthread.c:823`），机器栈由 pthread 提供；VM 栈另用 `ruby_xmalloc` 分配后交给
`rb_ec_initialize_vm_stack`（`thread_sched.c:1949`、`vm.c:4216`）。线程入口 `nt_start`
（`thread_sched.c:1978`）→ `call_thread_start_func_2`（`thread_sched.c:1962`）先用
`native_thread_init_stack`（`thread_pthread.c:746`）记录机器栈上下界，再进入
`thread_start_func_2`（`thread.c:703`）跑线程体。

这条路径上，**CRuby 不保存也不恢复通用寄存器**：

- 每个 Ruby 线程有自己的 pthread 栈和自己的 EC，C 栈根本不用换；
- 让出执行权就是在 `thread_sched_wait_running_turn`（`thread_sched.c:716`）里阻塞于
  `rb_native_cond_wait(cond, &sched->lock_)`（`thread_sched.c:794`），底层是 futex；内核在阻塞/唤醒
  一个 pthread 时已经把 `rsp`、通用寄存器、XMM/YMM 状态和 futex 返回点全存好了；
- 被唤醒后 `thread_sched_set_locked` 重新拿到 `sched->running` 令牌，`rb_ractor_thread_switch`
  （`ractor_core.h:320`）把 Ractor 的 `running_ec` 指回 `th->ec`。真正的寄存器恢复发生在
  futex 返回用户态的那一刻，不在 CRuby 代码里。

切换前唯一显式保存的“机器状态”是 `RB_VM_SAVE_MACHINE_CONTEXT`（`internal/thread.h:20-25`）：

```c
#define RB_VM_SAVE_MACHINE_CONTEXT(th)                          \
    do {                                                        \
        FLUSH_REGISTER_WINDOWS;                                 \
        setjmp((th)->ec->machine.regs);                         \
        SET_MACHINE_STACK_END(&(th)->ec->machine.stack_end);    \
    } while (0)
```

这里的 `setjmp` 不是为了之后 `longjmp` 回来，而是给 GC 一个能扫描寄存器的地方：`gc_mark_machine_context`
先按 `machine.stack_start/end` 扫栈，再把 `machine.regs` 整个 `jmp_buf` 当 `VALUE` 数组扫一遍
（`gc.c:3431-3449`）。C 编译器可以把活跃的 `VALUE` 只留在寄存器里，栈上找不到；`setjmp` 把
这些寄存器溅到 `regs` 里，GC 才不会误回收。它出现在三个让出点：阻塞区入口（`thread.c:176` 的宏）、
timeslice 到期（`thread.c:1685`）、`thread_sched_to_waiting_until_wakeup`（`thread_sched.c:1097`）。

CRuby 侧真正保存的只有调度元数据：`sched->running` 令牌的转移、readyq 节点与 `is_ready`、等待原因
`waiting_reason`（`thread_sched.h:90-104`）、线程状态 `th->status`、以及 `th->nt` 的归属
（`native_thread_assign`，`thread_sched.c:1913`）。所以 1:1 线程切换的成本里，寄存器保存是内核
附赠的，CRuby 付的是两次 futex 往返 + 调度器记账——这就是前面那 3 µs 的来源。

#### M:N 路径：Thread 本身也跑在 coroutine 上

`native_thread_create_shared`（`thread_sched_mn.c:1127`）不再一线程一 pthread：`nt_alloc_stack`
从共享栈池取 vm_stack + machine_stack；`rb_ec_initialize_vm_stack` 重建 VM 栈；
`coroutine_initialize(&tctx->co, co_start, machine_stack, machine_stack_size)` 并把
`tctx->co.argument = th`（`thread_sched_mn.c:1139-1154`）；随后把线程挂上 readyq，等某个 shared
native thread（SNT）的 `nt_shared_loop`（`thread_sched.c:2057`）来跑。

它的切换直接复用 Fiber 的 `coroutine_transfer`：

- **同 Ractor 直接交接**：`thread_sched_wait_running_turn` 里 `thread_sched_switch(th, next_th)`
  （`thread_sched.c:833`）→ `thread_sched_switch0`（`thread_sched.c:1201`）→
  `coroutine_transfer0(cth->sched.context, next_th->sched.context, false)`（`thread_sched.c:1219`）。
  换 `rsp` 和 6 个 callee-saved，同时 `thread_sched_switch0` 里的 `ruby_thread_set_native(next_th)`
  把 TLS（current EC 与 native thread 指针）改指下一个线程（`thread_pthread.c:387-405`）。
- **让回调度循环**：`coroutine_transfer0(th->sched.context, nt->nt_context, false)`
  （`thread_sched.c:847`）切回 `nt_shared_loop` 的上下文，SNT 再挑下一个可跑的 Ractor/线程，用
  `thread_sched_switch0(nt->nt_context, next_th, nt, false)`（`thread_sched.c:2083`）切进去。
- **首次运行**：`coroutine_initialize` 预置的栈顶让 `ret` 落进 `co_start`（`thread_sched_mn.c:1089`），
  它做与 `fiber_entry` 几乎相同的事——`thread_sched_set_locked`、加入 running 集合、解锁，然后
  `call_thread_start_func_2(th)`（`thread_sched_mn.c:1104-1109`）；结束时最后一次
  `coroutine_transfer0(&tctx->co, tctx->nt->nt_context, true)` 把控制权和栈交还 SNT 回收
  （`thread_sched_mn.c:1121`）。

所以 M:N 下 **Thread 切换在机器层的保存/恢复清单与 Fiber 完全一致**：旧上下文的 `rsp` 写回它自己的
`context->stack_pointer`，6 个 callee-saved 和返回地址留在旧线程的机器栈上，目标线程的 `rsp` 从
它的 `context` 读出。差别在三处：每个 Thread 有独立的 `th->ec`，切换时只换 TLS 里的 current EC
指针和 `th->nt` 归属；调度元数据多了 running 令牌、readyq、`waiting_reason`、SNT 归属；机器栈和
VM 栈都来自池，线程结束后归还。

| | Fiber | Thread（1:1） | Thread（M:N） |
| --- | --- | --- | --- |
| 机器栈 | Fiber 栈池，切换即换 | pthread 自带的栈 | 线程栈池，切换即换 |
| 谁保存寄存器 | `coroutine_transfer`（6 个 callee-saved + 返回地址在栈上，只写回 `rsp`） | 内核（futex 阻塞/唤醒） | `coroutine_transfer`，与 Fiber 相同 |
| CRuby 显式保存 | `rsp`、机器栈扫描区间 | `setjmp` 的 `jmp_buf`（给 GC）、`stack_end`、调度元数据 | 同 Fiber 的 `rsp` + 调度元数据 + TLS 指针 |
| 谁恢复 | `ret` 回调用点或 `fiber_entry` | futex 返回用户态 | `ret` 回 `thread_sched_switch0` 调用点或 `co_start` |
| 换 EC？ | `th->ec = &fiber->cont.saved_ec` | 不换（每个线程自己的 EC），只更新 Ractor 的 `running_ec` | 不换 EC，更新 TLS current EC 与 `th->nt` |
| 内核参与 | 无 | 有（futex 阻塞/唤醒，调度器选核） | 无（只在 SNT 空闲/切换 Ractor 时才有系统调用） |

## 四、状态机在保护什么

`fiber_status` 只有四个值（`cont.c:268`），状态图也简单：

```
Fiber.new → CREATED ──resume──→ RESUMED ──yield/transfer──→ SUSPENDED
                │                  │                            │
                │                  └──── 跑完 ────→ TERMINATED ←┘
                └────────── kill ─────────────────────↑
```

真正有意思的是 `prev`、`resuming_fiber`、`yielding` 这三个字段——它们不是状态机的一部分，
而是**resume 图的拓扑约束**。`Fiber#resume` 在切换前先做六项检查（`cont.c:3231-3254`）：

```c
if (argc == -1 && FIBER_CREATED_P(fiber))        rb_raise(rb_eFiberError, "cannot raise exception on unborn fiber");
else if (FIBER_TERMINATED_P(fiber))              rb_raise(rb_eFiberError, "attempt to resume a terminated fiber");
else if (fiber == current_fiber)                 rb_raise(rb_eFiberError, "attempt to resume the current fiber");
else if (fiber->prev != NULL)                    rb_raise(rb_eFiberError, "attempt to resume a resumed fiber (double resume)");
else if (fiber->resuming_fiber)                  rb_raise(rb_eFiberError, "attempt to resume a resuming fiber");
else if (fiber->prev == NULL &&
         (!fiber->yielding && fiber->status != FIBER_CREATED)) {
                                                 rb_raise(rb_eFiberError, "attempt to resume a transferring fiber");
}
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

线程的 EC 是"当前正在跑的那个"（`th->ec`，切换时只改指针）；Fiber 的 EC 是它自己的 `cont.saved_ec`，
`ec_switch` 只把 `th->ec` 指过去（`cont.c:1054-1081`）。名字里的 "saved" 容易误导：对 Fiber 来说这块 EC
运行时就在原地更新；只有 Continuation 在 capture 时才在 `cont_save_thread` 里做 `*sec = *th->ec` 的整块快照
（`cont.c:1529-1541`）。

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

### 顺带定义一下：`scheduler` 是什么

前面反复出现、却一直没定义的 `scheduler`，和 `cont.c` 也不在同一个文件里，更不是一个
C 结构体。它是**装在当前线程上的一个普通 Ruby 对象**，只看鸭子类型：

- `Fiber.set_scheduler(obj)` 把 `obj` 存进 `th->scheduler`（`scheduler.c:543`）——线程级，
  不是全局，也不跨线程共享；
- 装的时候只检查五个必选方法：`#block`、`#unblock`、`#kernel_sleep`、`#io_wait`、
  `#fiber_interrupt`（`verify_interface`，`scheduler.c:504-525`），缺一个就 `ArgumentError`；
- CRuby 里**并没有** `Fiber::Scheduler` 这个运行时类（实测 `defined?(Fiber::Scheduler)` 是
  `nil`），文档里的 `Fiber::Scheduler` 只是接口说明（`scheduler.c:370-418`）——`scheduler.c`
  里那段 `rb_define_class_under` 被 `#if 0 /* for RDoc */` 包着；
- 真正可用的实现来自 gem（`async` 等）；仓库里 `test/fiber/scheduler.rb`（不到 500 行）有个
  可直接读的玩具实现：钩子把当前 fiber 登记进 `@readable` / `@writable` / `@waiting`，
  然后把控制权交回调度 fiber（`test/fiber/scheduler.rb:223-247`）；主循环 `run_once` 用
  `IO.select` 等就绪事件，再 `fiber.transfer` 把对应的 fiber 叫醒（`test/fiber/scheduler.rb:68-112`）。

所以 `cont.c` 和 `scheduler.c` 是一条清晰的分工线：

| 文件 | 管什么 | 关键原语 |
| --- | --- | --- |
| `cont.c` | **怎么切**：栈、EC、状态机 | `Fiber.yield` / `resume` / `transfer` |
| `scheduler.c` | **什么时候切、切给谁**：把阻塞翻译成事件等待 | `block` / `unblock` / `kernel_sleep` / `io_wait` |

当非阻塞 fiber 走到 `sleep` 或 `IO#wait`，VM 不再直接阻塞线程，而是调用 scheduler 的
`kernel_sleep`（`scheduler.c:653`）、`block`（`scheduler.c:770`）或 `io_wait`
（`scheduler.c:856`）；钩子登记等待对象后让出控制权，由 scheduler 的事件循环决定何时把
fiber 恢复。`Fiber.schedule` 也只是委托给 scheduler 的 `#fiber`（`scheduler.c:1341`），
默认实现就是 `Fiber.new(blocking: false, &block).resume`。

这也解释了 6.4 那句"Fiber 本身不提供异步"的确切含义：**Fiber 提供挂起/恢复，scheduler 提供
事件循环，两者只靠 `yield`/`resume` 拼接。** 而且调度器是 Ruby 代码，只能看到显式调用钩子
的阻塞点——C 扩展里绕过 Ruby 的裸阻塞调用仍然会卡住整个线程（除非像
`blocking_operation_wait` 那样显式把操作交给调度器），这就是这套机制边界的由来。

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

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@e83592ba14`](https://github.com/ruby/ruby/tree/e83592ba14)。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `vm_core.h` | L894-L896、L956-L967、L1090、L1090-L1151、L1142-L1151、L1191 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L894-L896) |
| `cont.c` | L236、L268、L281、L491、L730、L1014、L1054-L1081、L1055、L1088、L1111、L1480、L1529-L1541、L1667-L1676、L1742、L1863-L1888、L1894、L1898-L1914、L1935、L1970、L2106、L2311-L2331、L2546-L2563、L2547、L2793、L2835-L2840、L2852、L2915、L2951-L2965、L2969、L2982、L3000、L3040-L3044、L3040-L3059、L3064、L3069-L3075、L3077-L3078、L3117、L3202、L3209、L3231、L3231-L3254、L3609 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/cont.c#L236) |
| `coroutine/amd64/Context.S` | L29-L80、L38-L68、L57-L86 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/coroutine/amd64/Context.S#L29-L80) |
| `coroutine/amd64/Context.h` | L20、L110-L133、L152、L152-L214、L176-L213 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/coroutine/amd64/Context.h#L20) |
| `thread_sched.c` | L107-L109、L555、L716、L794、L833、L847、L1097、L1201、L1219、L1913、L1938、L1949、L1962、L1978、L2057、L2083、L2298、L2530 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/thread_sched.c#L107-L109) |
| `thread_pthread.c` | L387-L405、L746、L794、L823 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/thread_pthread.c#L387-L405) |
| `vm.c` | L3873、L4216 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm.c#L3873) |
| `thread.c` | L176、L578-L581、L703、L1685 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/thread.c#L176) |
| `ractor_core.h` | L320 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/ractor_core.h#L320) |
| `internal/thread.h` | L20-L25 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/thread.h#L20-L25) |
| `gc.c` | L2903、L2926、L3431-L3449 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/gc.c#L2903) |
| `thread_sched.h` | L90-L104 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/thread_sched.h#L90-L104) |
| `thread_sched_mn.c` | L1089、L1104-L1109、L1121、L1127、L1139-L1154 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/thread_sched_mn.c#L1089) |
| `scheduler.c` | L370-L418、L504-L525、L543、L653、L770、L770-L789、L856、L1341 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/scheduler.c#L370-L418) |
| `test/fiber/scheduler.rb` | L68-L112、L223-L247 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/test/fiber/scheduler.rb#L68-L112) |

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
