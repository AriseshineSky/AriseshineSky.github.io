---
title: "C 协程的三条上下文切换路线：ucontext / setjmp·longjmp / 汇编"
date: 2026-12-05 09:30:00 +0800
categories: [c, abi]
tags: [coroutine, c, context-switch, ucontext, setjmp, assembly, x86-64]
description: >-
  把一个 30 行的"能跳"示例做成可用的有栈协程原语：建栈与守卫页、跳板传参、resume/yield、
  栈水位。三条路全部实测：汇编 7.1 ns、setjmp/longjmp 7.2 ns（但 FORTIFY 下直接 abort）、
  ucontext 157 ns（每次一次 rt_sigprocmask），并解剖 glibc 2.44 的 jmp_buf 证明它不可手造。
---

> 《协程实现》专栏第 2 篇，导航：[协程实现研究](/learning/coroutine/)。上一篇给出了统一模型和
> 一个 30 行的汇编切换；这一篇把它做成**能用的原语**，并把另外两条路（`ucontext`、`setjmp`）
> 一起量一遍，说明为什么最终只能选汇编。
>
> 全部代码在 [`coroutine-notes/02-ctx-switch/`](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/coroutine-notes/02-ctx-switch)，
> `bash run.sh` 一条命令编译并跑完所有实验。
> 实验环境：i7-10700（16 线程，2.9 GHz）/ Linux 6.18.49 / glibc 2.44 / gcc 16.2.1 `-O2`。

## 一、从"能跳"到"能用"，还差六件事

上一篇的 30 行汇编只证明了"能换栈"。真拿去用会立刻撞上六个问题：

1. **栈从哪来**：`malloc` 的栈溢出会静默踩到别的内存，需要 `mmap` + 守卫页。
2. **第一次怎么进去**：新栈上没有任何返回地址，`ret` 该跳到哪？
3. **参数怎么传**：新协程拿到自己的 `co*` 指针吗？
4. **resume / yield 怎么配对**：谁记住"从哪来、回哪去"？
5. **结束怎么收场**：函数返回后不能真的 `ret`（栈上没有调用者）。
6. **上下文里到底该存什么**：6 个通用寄存器够不够？浮点/舍入模式呢？

这篇一条条补完，然后拿同一套测试去量另外两条路。

## 二、先定下限：ABI 说必须存哪些寄存器

协程切换发生在**函数调用边界**上（等价于一次 `call` 加一次 `return`），所以只需要遵守
SysV x86-64 ABI 对"调用"的约定：

| 类别 | 寄存器 | 切换时要不要存 |
| --- | --- | --- |
| callee-saved | `rbx` `rbp` `r12` `r13` `r14` `r15` | **要**（被调用者保证不变，跨切换必须保持） |
| 栈指针 / 返回地址 | `rsp` `rip` | **要**（换栈的本质） |
| caller-saved | `rax` `rcx` `rdx` `rsi` `rdi` `r8`–`r11` | 不用（编译器已在调用点假设它们被破坏） |
| 向量寄存器 | `xmm0`–`xmm15` | 不用（全是 caller-saved） |
| 浮点控制状态 | `MXCSR`（舍入模式、异常掩码）、x87 控制字 | **ABI 没要求，但会泄漏**（见 5.7） |
| 信号屏蔽字 | `sigmask` | 标准不要求；`ucontext` 存了，代价极高 |

于是"最小上下文"就是 **6 个 GPR + `rsp` + `rip` = 64 字节**。三条路的差别不在这个下限，而在于
**它们额外存了什么、以及切换时要不要进内核**。实测（同一套 fenv 测试，见 `fpu_demo.c` 与
`fpu_which` 逻辑）：

| 方案 | 存的内容 | 恢复 `MXCSR` | 切换成本 |
| --- | --- | --- | --- |
| 手写汇编 | 6 GPR + `rsp` + `rip` | ✗ 不恢复（可加） | 7.1 ns |
| `setjmp`/`longjmp` | 6 GPR + `rsp` + `rip`（`rbp`/`rsp`/`rip` 被混淆） | ✗ 不恢复 | 7.2 ns |
| `swapcontext` | 6 GPR + `rsp`/`rip` + **信号屏蔽字** + FPU 控制状态 | ✓ 恢复 | 157 ns |

```console
$ ./fpu_demo
不存 MXCSR: main 侧 fegetround=2048 ← 被协程污染     # 2048 = FE_UPWARD
存 MXCSR  : main 侧 fegetround=0 ← 干净
sw_plain: 8.39 ns/switch
sw_fpu  : 8.03 ns/switch          # 多两条指令，落在噪声里
```

这条数据挺重要：**"省掉 FPU 状态"其实省不到东西**（`stmxcsr`/`ldmxcsr` 各约 1 个周期），但会留下
一个"协程改了舍入模式，所有协程跟着变"的隐蔽 bug。libco、NtyCo 都没存，属于已知限制。

## 三、路线 A：`ucontext` —— 157 ns 里有 107 ns 是信号屏蔽字

```c
/* ctx_ucontext.c 核心部分 */
static ucontext_t main_ctx, co_ctx;

static void co_body(void) {
    for (int i = 0; i < N; i++) swapcontext(&co_ctx, &main_ctx);
}

int main(void) {
    void *st = mmap(NULL, 64 * 1024, PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    getcontext(&co_ctx);            /* 填当前上下文 */
    co_ctx.uc_stack.ss_sp = st;     /* 指定新栈 */
    co_ctx.uc_stack.ss_size = 64 * 1024;
    co_ctx.uc_link = &main_ctx;     /* 函数返回后回到哪 */
    makecontext(&co_ctx, co_body, 0);
    for (int i = 0; i < N; i++) swapcontext(&main_ctx, &co_ctx);
}
```

机制上有三点值得记住：

- `makecontext` 会在新栈上伪造一个"刚被调用"的帧，所以第一次 `swapcontext` 进去就能直接执行
  `co_body`——**跳板这件事它替你做掉了**。
- `uc_link` 是"函数返回后跳到哪"，这解决了"结束怎么收场"。
- `uc_stack` 指向的内存必须在协程整个生命周期内有效，且**不能让 `ucontext` 自己 `free`**。

成本：`swapcontext` 每次都要保存/恢复信号屏蔽字，而这是个系统调用。`strace` 数得清清楚楚：

```console
$ strace -c -e trace=rt_sigprocmask ./ctx_ucontext     # 200 万次切换
% time     seconds  usecs/call     calls    errors syscall
------ ----------- ----------- --------- --------- ----------------
100.00    2.051548           1   2000001           rt_sigprocmask
```

200 万次切换 = 200 万次 `rt_sigprocmask`，一次不多一次不少；单测 `sigprocmask()` 是 107 ns，
换栈本身十几个纳秒——**157 ns 的结构就这两块**。这就是 libco、NtyCo 宁可写汇编也不用
`ucontext` 的唯一原因：不是 API 丑，是它每次切换都进内核。

`ucontext` 什么时候仍然合适：一次性/冷路径（进程启动、测试夹具）、原型验证、需要保存信号屏蔽字的
特殊场景。**不要**放在热路径上。

## 四、路线 B：`setjmp`/`longjmp` —— 能跑 7.2 ns，但有三颗地雷

`setjmp` 保存的寄存器集合和我们的汇编几乎一样。先解剖它：glibc 2.44 的 `jmp_buf` 是 200 字节，
前 64 字节是 8 个槽。反汇编 `__sigsetjmp` 能看到每个槽存什么：

```console
$ objdump -d /usr/lib/libc.so.6 | awk '/<__sigsetjmp@@/,/^$/'
   3e214: mov    %rbx,(%rdi)                     # [0] rbx
   3e221: xor    (%r11),%rax                     # rbp ^ guard
   3e224: rol    $0x11,%rax                      # 再循环左移 17
   3e228: mov    %rax,0x8(%rdi)                  # [1] rbp（被混淆）
   3e22c: mov    %r12,0x10(%rdi)                 # [2] r12
   ...                                            # [3] r13 同理
   3e234: mov    %r14,0x20(%rdi)                 # [4] r14
   3e238: mov    %r15,0x28(%rdi)                 # [5] r15
   3e23c: lea    0x8(%rsp),%rdx
   3e248: xor    (%r11),%rdx
   3e24b: rol    $0x11,%rdx
   3e24f: mov    %rdx,0x30(%rdi)                 # [6] rsp（被混淆）
   3e266: mov    %rax,0x38(%rdi)                 # [7] rip（被混淆）
```

`%r11` 里装的是 `__pointer_chk_guard` 的地址（glibc 私有变量），也就是说 **`rbp`/`rsp`/`rip`
三个槽不是明文地址**。自己反混淆一遍就能验证（`inspect_jmpbuf.c`，`ldd` 显示 glibc 2.44）：

```console
$ ./inspect_jmpbuf
__pointer_chk_guard = 0x7f3428bdfa90
guard = 0xb9a61a31f2cd083e, 真实 rsp ≈ 0x7fff6ead3b0f
  rbp* raw=0xcb9d38c0699d734c  还原=0x00007fff6ead3cf0
  rsp* raw=0xcb9d38c0659d734c  还原=0x00007fff6ead3af0  <- 明文是地址了
  rip* raw=0x9f05e6b953ef734c  还原=0x000055b30191a1c9  <- 明文是地址了
```

还原公式就是 `ror(raw, 17) ^ guard`，三个槽全部落回合理地址：`rbp`/`rsp` 在栈上，`rip` 在代码段。
**顺带一个冷知识**：glibc 2.44 把 guard 从 `fs:0x30` 挪到了 libc 里的全局变量，所以网上那些
"读 `fs:0x30` 反混淆"的代码在新 glibc 上直接失效（我实测读到 0）。

### 用 `setjmp`/`longjmp` 真的做协程

可以，而且不慢：协程侧 `setjmp` 保存自己、`longjmp` 跳到调用者；调用者 `setjmp` 保存自己、
`longjmp` 跳回协程。第一次进入协程仍然需要一次汇编跳板（新栈上没有 `setjmp` 的落脚点）：

```c
/* ctx_setjmp.c 核心 */
void co_main(void) {
    for (volatile int i = 0; i < SWITCHES; i++)
        if (setjmp(co_env) == 0) longjmp(main_env, 1);   /* yield：跳到 main 的栈 */
    done = 1;
    longjmp(main_env, 1);                                 /* 结束 */
}

int main(void) {
    /* ... mmap 一块栈，把 co_body 放到栈顶当返回地址，先 co_switch 进去一次 ... */
    for (volatile int i = 0; i < SWITCHES; i++) {
        if (done) break;
        if (setjmp(main_env) == 0) longjmp(co_env, 1);    /* resume：跳进协程的栈 */
    }
}
```

实测 **7.20 ns/switch**，和手写汇编（7.1 ns）基本打平。但这条路有三颗地雷：

**地雷 1：`_FORTIFY_SOURCE=2` 直接 abort。**

```console
$ gcc -O2 -D_FORTIFY_SOURCE=2 -o ctx_setjmp_chk ctx_setjmp.c ctx_setjmp_entry.S
$ ./ctx_setjmp_chk
*** longjmp causes uninitialized stack frame ***: terminated
```

原因：开了 FORTIFY 之后 `longjmp` 被替换成 `__longjmp_chk`，它要求"目标 `rsp` 必须落在当前线程
自己的栈上"，否则判定为"跳进了一个已经返回的栈帧"。实测方向性很清楚：

| 方向 | 是否放行 |
| --- | --- |
| 协程 → main（跳回线程栈） | ✓ 放行 |
| main → 协程（跳进 mmap 栈） | ✗ abort |

而协程**必须**能从 main 跳进去——所以这条路在开了强化编译的生产构建里根本走不通。

**地雷 2：手造 `jmp_buf` 不可移植。** 想绕过跳板直接"构造一个指向新栈的 `jmp_buf`"，需要同时猜对
槽位顺序、`xor+rol17` 混淆、以及 guard 存在哪（glibc 2.44 已经挪位置了）。换 libc、换版本就废。

**地雷 3：`setjmp` 也不保存 `MXCSR`，且跨 `setjmp` 修改的非 `volatile` 局部变量是未定义的。**
后者不是理论问题——`gcc -Wall` 会直接给你 `-Wclobbered` 警告，我这份代码里两个循环变量就是这样被迫
加上 `volatile` 的：

```console
ctx_setjmp.c:35:14: warning: variable 'i' might be clobbered by 'longjmp' or 'vfork' [-Wclobbered]
```

**结论**：`setjmp`/`longjmp` 只适合**同栈跳转**（异常模拟、状态机、测试里的 `assert`），
不适合做有栈协程。它省下的那 2 ns 不值这三颗地雷。

## 五、路线 C：汇编 + 自己建栈（正确姿势）

### 5.1 切换本体：15 条指令

```c
__asm__(
".globl co_ctx_switch\n"
"co_ctx_switch:\n"                     /* rdi = from, rsi = to */
"  pushq %rbp\n  pushq %rbx\n  pushq %r12\n  pushq %r13\n  pushq %r14\n  pushq %r15\n"
"  movq %rsp, (%rdi)\n"                /* from->sp = 当前栈顶 */
"  movq (%rsi), %rsp\n"                /* rsp = to->sp     */
"  popq %r15\n  popq %r14\n  popq %r13\n  popq %r12\n  popq %rbx\n  popq %rbp\n"
"  ret\n"                             /* 返回到 to 的栈上 */
);
```

就这么点东西。注意它默认是**对称**的：谁都能切到谁，没有 caller/callee 概念。非对称语义
（`resume`/`yield`）在 C 层用"记住 `caller` 指针"实现，不在汇编里。

### 5.2 新栈布局：三个必须摆对的东西

```
高地址  ┌──────────────────────────┐ ← stack + total（16 字节对齐）
        │  8B 对齐留白              │
        ├──────────────────────────┤ ← top - 16
        │  返回地址 = co_trampoline │  ret 弹出它
        ├──────────────────────────┤ ← top - 24
        │  rbp 槽                   │  ↑
        │  rbx 槽                   │  │ co_ctx_switch 的 6 次 pop
        │  r12 槽 = co*  ← 传参用   │  │
        │  r13 槽                   │  │
        │  r14 槽                   │  │
        │  r15 槽                   │ ← top - 64 = co->ctx.sp
        ├──────────────────────────┤
        │                          │
        │  协程栈（向下增长）        │
        │                          │
低地址  ├──────────────────────────┤
        │  守卫页 PROT_NONE         │  mmap 低地址端留一页
        └──────────────────────────┘
```

三件事摆错任何一个都会立刻 `SIGSEGV`：

1. **顺序**：`co_ctx_switch` 先 pop 6 个寄存器再 `ret`，所以栈顶必须是"6 槽 + 返回地址"。
   我第一次只摆了返回地址，`ret` 弹到 0，gdb 里 `rip = 0x0`。
2. **对齐**：SysV ABI 要求函数入口 `rsp ≡ 8 (mod 16)`，所以返回地址要落在 16 字节对齐位再往下
   8 字节处（`top - 16`）。
3. **传参**：新栈上没有调用者给你传参数。办法是把 `co*` 预先写进 `r12` 槽——它会在 pop 之后
   落进 `r12`，跳板再从 `r12` 取：

```c
"co_trampoline:\n"
"  movq %r12, %rdi\n"      /* 被 pop 出来的 r12 就是 co* */
"  call co_trampoline_c\n"
"  ud2\n"
```

对应的建栈代码：

```c
char *top = (char *)reg + total;
memset(top - 64, 0, 64);
*(void **)(top - 16) = (void *)co_trampoline;   /* 返回地址 */
*(void **)(top - 40) = c;                       /* 这一槽 pop 之后进 r12 */
c->ctx.sp = top - 64;
```

### 5.3 resume / yield：非对称语义在 C 层

```c
static __thread co   g_main;      /* 主流程的上下文影子 */
static __thread co  *g_cur;       /* NULL = 还没进过协程 */

void co_resume(co *c)
{
    co *prev = co_current();
    c->caller = &prev->ctx;       /* 只存指针：prev 的 sp 要等它切出后才更新 */
    g_cur = c;
    c->state = CO_RUNNING;
    co_ctx_switch(&prev->ctx, &c->ctx);
    g_cur = prev;                 /* 回到 prev 之后才恢复"当前" */
}

void co_yield(void)
{
    co *cur = co_current();
    co_ctx_switch(&cur->ctx, cur->caller);
}
```

一个容易写错的地方：`c->caller` 要存**指针**而不是 `co_ctx` 的拷贝。因为 `prev->ctx.sp` 是在
`co_ctx_switch` 内部才被写入的，拷贝会存到旧值。

### 5.4 结束：不能真的 `ret`

协程函数返回后，栈上没有"调用者"可返回。所以跳板在 `call co_trampoline_c` 之后放一条 `ud2`，
而 `co_trampoline_c` 里干的是"标记死亡 → 切回 caller"：

```c
static void co_trampoline_c(co *c)
{
    c->fn(c->arg);
    c->state = CO_DEAD;
    co_ctx_switch(&c->ctx, c->caller);   /* 结束后回到 resume 我的人 */
    abort();                             /* 万一又被唤醒 */
}
```

### 5.5 守卫页：栈溢从"静默踩内存"变成"立刻 SIGSEGV"

```c
size_t total = stack_size + pg;
void *reg = mmap(NULL, total, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
mprotect(reg, pg, PROT_NONE);        /* 低地址端一页守卫 */
```

实测（16 KiB 栈、无限递归、`SA_ONSTACK` + `sigaltstack` 里打印）：

```console
$ ./demo_guard
SIGSEGV at 0x7f027aef4f28  guard=[0x7f027aef4000, 0x7f027aef5000)  -> 落在守卫页，栈溢被拦住
协程 state=1（进程还活着，其他协程不受影响）
```

注意 `state=1` 是 `CO_RUNNING`——协程死在半路，状态机停在"运行中"。**守卫页只能兜住，不能恢复**：
正确处理是把它标记为不可用（或整个进程退出），不要想着 `siglongjmp` 回主循环继续用这块栈。

### 5.6 栈水位：用 0xCD 填充量出真实用量

```c
size_t co_stack_used(co *c)
{
    unsigned char *base = (unsigned char *)c->stack + page;
    size_t i = 0;
    while (i < c->stack_size && base[i] == 0xCD) i++;
    return c->stack_size - i;        /* 栈从高地址往下长 */
}
```

`co_create` 时把整块栈填 `0xCD`，跑完之后从低地址扫第一个被改写的字节，就得到峰值水位。
用 `volatile char pad[128]` 撑帧，量出来的每层成本是 **136 字节**：

```console
$ ./demo_depth
depth=10   到达 10 层, 栈水位 1840 bytes, 剩余 63696 bytes
depth=55   到达 55 层, 栈水位 7824 bytes, 剩余 57712 bytes
depth=100  到达 100 层, 栈水位 13808 bytes, 剩余 51728 bytes
```

换算一下：**8 KiB 栈只够约 55 层这种帧，64 KiB 约 480 层**。这就是"默认栈多大"这个问题的答案
——取决于你的调用链深度，别照抄 64 KiB。

### 5.7 `MXCSR` 与 x87 控制字：省不掉的几条指令

前面 `fpu_demo` 已经量过：不存 `MXCSR` 会让协程的舍入模式泄漏给所有人，而存它的成本在噪声里。
要存的话，在 `co_ctx` 里加一个 `unsigned int mxcsr`（若要同时覆盖 `long double` / x87 运算，
glibc 的 `fesetround` 会同时修改 `MXCSR` 和 x87 控制字 `fcw`，可再加 `unsigned short fcw`），切换里加：

```c
"  stmxcsr 8(%rdi)\n"     /* from->mxcsr = 当前 SSE/AVX 控制字 */
"  ldmxcsr 8(%rsi)\n"     /* 恢复 to 的控制字 */
/* 如需兼容 x87 / long double：fnstcw 12(%rdi) / fldcw 12(%rsi) */
```

## 六、实测总表

同一套测试、同一台机器，全部是"每方向纳秒数"：

| 方案 | ns/switch | 能否换栈 | 备注 |
| --- | --- | --- | --- |
| 同栈"空切换"（只 push/pop/ret） | **2.30** | 否 | 指令成本下限 |
| 汇编 `co_ctx_switch`（裸） | **7.1** | 是 | 6 个 callee-saved + `rsp`；同机多次测在 7.1–7.8 之间（上一篇记的 7.7 是同一支程序） |
| `setjmp` / `longjmp` | 7.2 | 是（未定义） | FORTIFY 下 abort |
| 汇编 + `co.c` 包装（`resume`/`yield`） | 9.5 | 是 | TLS、`caller`、`state` 的开销 |
| 同上，10 万协程轮转 | 14.0 | 是 | 工作集变大 → TLB/cache 代价 |
| `swapcontext` | 157 | 是 | 每次一次 `rt_sigprocmask` |

其它实测：

| 项目 | 数值 |
| --- | --- |
| `co_create`（8 KiB 栈，mmap + mprotect） | 2.87 µs |
| `co_destroy` | 1.6 µs |
| 10 万协程 RSS（8 KiB 栈） | 4.12 KiB/协程（共 402 MiB） |
| 10 万协程的首次 `resume` | 114 ns（含首次进栈的 cache miss） |
| 栈水位 | ~136 B/层 |
| 栈大小对切换成本的影响（8/64/512 KiB） | 9.5 / 9.4 / 9.3 ns（**几乎无影响**） |

三个解读：

1. **7 ns 里只有 2.3 ns 是指令**。剩下约 4.8 ns 买的是"换到一个不同的栈"——`ret` 无法被分支
   预测命中，加上栈顶 cache line 的来回切换。这也是为什么再优化指令数意义不大。
2. **工作集效应比指令数更重要**：2 个协程 9.5 ns，10 万个协程 14 ns。真实服务里协程数上万时，
   切换成本里一大半是 TLB 和缓存，而不是寄存器存取。
3. **创建比切换贵约 300 倍**（2.87 µs vs 9.5 ns）。`mmap` 一次就是微秒级，所以生产上协程要**池化**
   ——这跟线程池的道理一样，只不过协程池便宜到可以按连接数建。

## 七、这个原语的边界（下一篇要补什么）

- **单线程与 TLS 陷阱**：`g_cur` 在 TLS 里，多线程只是"每个线程一份"，`co` 之间不能跨线程 `resume`
  ——需要 per-thread run queue 和跨线程唤醒（下一篇）。如果要做跨线程 work-stealing，还要注意
  **编译器会缓存 TLS 变量（包括 `errno`）的地址到 callee-saved 寄存器**：协程在线程 A 切出、在线程 B
  恢复后，缓存的地址仍指向线程 A 的 TLS。
- **没有调度器**：`co_resume` 必须由当前协程或 main 主动调用；一旦协程里发生阻塞 IO，
  整个线程停摆。
- **没有超时**：需要 `timeout` 堆 + 定时器。
- **只有非对称**：想要 actor 风格的 `transfer`，得再加一个入口（参考 Ruby 的 `Fiber#transfer`）。
- **栈不可增长**：固定大小 + 守卫页，只能"早死"，不能"扩容"。
- **工具链与硬件兼容**：
  - **调试与采样（CFI）**：裸汇编没有 `.cfi_*` 指令，`gdb` / `perf` 回溯到 `co_trampoline` 会断掉，
    生产库通常会补 `.cfi_undefined rip` 标明栈底。
  - **AddressSanitizer（ASan）**：在 `-fsanitize=address` 下自己换栈会触发栈溢出误报，需要调用
    `__sanitizer_start_switch_fiber` / `__sanitizer_finish_switch_fiber` 通知运行时。
  - **Intel CET / Shadow Stack**：开启 `-fcf-protection=full` 时，硬件影子栈会拦截对伪造返回地址的 `ret`。

这些正好是 C 协程库（libco / NtyCo）剩下的全部工作量：下一篇做调度器和 IO 协程化（epoll +
run queue + `hook` 掉阻塞 syscall）。

## 八、代码与复现

代码在 [`coroutine-notes/02-ctx-switch/`](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/coroutine-notes/02-ctx-switch)：

| 文件 | 作用 |
| --- | --- |
| `co.h` / `co.c` | 原语本体（本篇第五节的全部内容） |
| `bench_switch.c` | 两个协程来回切 200 万次（可传栈大小） |
| `bench_create.c` / `bench_many.c` | 创建/销毁成本、10 万协程轮转 |
| `demo_depth.c` / `demo_guard.c` | 栈水位、守卫页拦截 |
| `fpu_demo.c` | `MXCSR` 泄漏与成本 |
| `ctx_ucontext.c` / `ctx_setjmp.c` | 路线 A / 路线 B |
| `inspect_jmpbuf.c` | 解剖 glibc `jmp_buf` |

```console
$ cd coroutine-notes/02-ctx-switch && bash run.sh
```

## 结论速记

- 上下文的最小集合由 ABI 决定：6 个 callee-saved GPR + `rsp` + `rip` = 64 字节；caller-saved 不用管。
- `ucontext` 慢在**每次切换一次 `rt_sigprocmask`**（strace：200 万次切换 = 200 万次系统调用），
  157 ns 里 107 ns 是它。
- `setjmp`/`longjmp` 只要 7.2 ns，但**开了 FORTIFY 就无法从 main 跳进协程栈**（`__longjmp_chk`
  要求目标 `sp` 在线程栈上），且手造 `jmp_buf` 依赖 libc 私有布局与混淆规则（glibc 2.44 连 guard
  的位置都换了）。
- 汇编版 7.1 ns：其中 2.3 ns 是指令，约 4.8 ns 是"换栈"本身（`ret` 预测失败 + 栈顶 cache line）。
- 建栈必须摆对三件事：**6 槽 + 返回地址的顺序、16 字节对齐、用 `r12` 槽传 `co*`**。
- 守卫页让栈溢从"静默踩内存"变成"立刻 SIGSEGV"，但只能兜住、不能恢复。
- 栈水位实测 ~136 B/层：8 KiB 栈 ≈ 55 层，64 KiB ≈ 480 层——默认栈大小要按调用链算。
- `MXCSR` 该存：`setjmp` 和手写汇编都不存（会泄漏舍入模式），`swapcontext` 存；多两条指令的成本在噪声里。
- 创建（2.87 µs）比切换（9.5 ns）贵约 300 倍，协程要池化；切换成本随工作集从 9.5 ns 涨到 14 ns。