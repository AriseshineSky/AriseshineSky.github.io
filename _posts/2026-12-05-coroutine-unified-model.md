---
title: "协程的统一模型：栈、挂起点与调度权（C / Python / Ruby）"
date: 2026-12-05 09:00:00 +0800
categories: [engineering, language-design]
tags: [coroutine, fiber, asyncio, ucontext, context-switch, c, python, ruby]
description: >-
  把 C、Python、Ruby 三种协程实现放回同一组维度上对照：栈在谁手里、能在哪里挂起、控制权怎么
  转移、调度器由谁提供、阻塞点由谁接管。附本机实测的切换成本（汇编 7.7 ns / Ruby Fiber 65 ns /
  生成器 97 ns / ucontext 157 ns / asyncio 往返 1.9 µs）与 10 万协程的内存账本。
---

> 这是《协程实现》专栏第 1 篇，专栏导航：[协程实现研究](/learning/coroutine/)。本篇只做一件事：
> **给出一个能同时容纳 C、Python、Ruby 的统一模型**，并用实测数字把"哪种协程适合什么场景"
> 从直觉变成可计算的判断。后续 7 篇再逐个往下钻，每篇都会给出可复现的实验。
>
> 实验环境：i7-10700（16 线程，2.9 GHz）/ Linux 6.18.49 / gcc 16.2.1 `-O2` /
> Python 3.14.7 / Ruby 3.3.8，全部单线程、绑核运行。

## 一、三种语言说的"协程"其实不是一个东西

先看三份官方文档的原话：

- CPython 文档：协程是"**可以在 `await` 处挂起的函数**"，`async def` 定义的函数调用后得到协程对象，
  它的执行需要事件循环驱动。
- Ruby 文档：Fiber 是"**实现轻量级协作并发的原语**，与线程的区别是它永不抢占"，并且
  "**每个 fiber 都自带一个栈**"。
- POSIX 文档：`swapcontext()` 保存当前上下文、恢复另一个上下文，`makecontext()` 在一个新栈上
  造一个入口。

三句话描述的层面完全不同：Python 讲的是**语法层**（怎么写出可挂起的代码），Ruby 讲的是
**原语层**（VM 里多了一种执行体），C 讲的是**上下文层**（怎么换栈、换寄存器）。所以"协程是什么"
不可能有唯一答案，能统一的只有**它由哪几块拼起来**。

历史上这三个东西出现的顺序也解释了差异：Python 2005 年用生成器（[PEP 342](https://peps.python.org/pep-0342/)）
就能写协程，2015 年才把 `async/await` 提到语法层（[PEP 492](https://peps.python.org/pep-0492/)）；
Ruby 2007 年直接进 VM，做成 [Fiber](https://www.infoq.cn/news/2007/09/ruby-1-9-fibers/)；C 到现在
也没有标准协程原语，`ucontext` 是 POSIX 选项，主流做法是自己搬汇编（libco、NtyCo、libaco 全都是）。

## 二、拆到只剩四件事

去掉语法糖以后，任何协程实现都必须回答四个问题：

1. **上下文放在哪**：栈内存、寄存器、以及"恢复到哪一行"的记录。
2. **能在哪里停**：挂起点集合是"任意位置"还是"只有编译器/运行时的标记点"。
3. **控制权怎么转移**：谁把 CPU 交给谁，是"呼者→被呼者"的单向（非对称），还是"任选目标"（对称）。
4. **谁来决定下一个是谁**：调度器是内建的、外部注入的，还是根本没有。

一句话版本：

> **协程 =（可恢复的上下文）+（显式挂起点集合）+（转移规则）**；调度器是可选项。

四个问题的答案，决定了一个实现的所有工程性质。下表是三种语言在本机上的实际取值：

| 维度 | C（手写） | Python（asyncio） | Ruby（Fiber） |
| --- | --- | --- | --- |
| 上下文载体 | 你自己从堆/静态区切的栈 + 寄存器 | **生成器帧对象**（GC 堆），无独立栈 | VM 管理的**独立机器栈** + VM 栈 |
| 恢复点记录 | 栈顶指针（返回地址在栈上） | 帧对象里的 `f_lasti` / `f_stacktop` | 保存的寄存器（含 PC/SP） |
| 挂起点 | 任意位置（你写切换原语的地方） | **只能在 `await` 处** | 任意位置、任意调用深度 |
| 转移规则 | 自己定（本文实现为对称） | 只有非对称（`__await__`/`send`） | 非对称 `resume/yield`；`transfer` 对称 |
| 调度器 | 没有，必须自建 | `asyncio` 事件循环内建 | 无内建；Ruby 3.0+ 可用 `Fiber.set_scheduler` 注入 |
| 阻塞点接管 | 自己 hook：替换 syscall 或把 fd 交给 epoll | 只有 async 库经过 `await` 才算不阻塞 | `Fiber::Scheduler` 钩子（`io_wait`/`sleep`/…） |
| 函数传染性 | 无（同色） | **强**：`async` 沿调用链传播 | 无（同色） |
| 单协程内存（实测） | 64 KiB 虚拟 / 4.95 KiB RSS | 0.47 KiB | 12.9 KiB |
| 切换成本（实测） | **7.7 ns**（汇编）/ 157 ns（ucontext） | 97 ns（生成器）/ 1879 ns（asyncio 往返） | **65 ns**（`resume`/`yield`） |

这张表有四行值得单独解释。

**（1）栈在谁手里。** C 的协程栈是一块普通内存，你自己 `mmap` 出来，所以"有栈"的好处和代价
全归你：好处是能在任意深度挂起，代价是每个协程都要预留地址空间。Python 根本没有独立栈——协程
就是一个堆上的帧对象，`yield` 时把帧存起来，`send` 时接着跑，所以它能做到 0.47 KiB/协程。
Ruby 在两者之间：Fiber 有自己的机器栈，但分配、增长、守卫都由 VM 管，你只能通过 `resume/yield`
间接操作它。

**（2）挂起点是不是任意。** 这是"有栈 vs 无栈"唯一实质性的区别。C 和 Ruby 可以在 `f() → g() → h()`
的第三层里挂起，整个调用链都活着；Python 只能在 `await` 表达式处挂起，所以"想在深层挂起"就必须
把 `async` 一路标上去。这就是**函数着色**，也是 Python 异步改造最大的成本来源。

**（3）对称与非对称。** `resume/yield` 是有方向的：yield 一定回到 resume 的那个人。`transfer`
没有方向：可以直接跳到任意 fiber，且不会回到调用者——这既方便实现 actor/状态机，也容易写出
"回不到 main" 的死环（本文踩过，见第七节的 `rb_transfer.rb`）。

**（4）调度权归谁。** 这三种实现里只有 Python 是"协程 + 调度器"打包出售的。C 完全没有；Ruby 有
原语但没有循环，直到 Ruby 3.0 的 `Fiber::Scheduler` 接口出现，才允许第三方（`async` gem、Falcon）
接管阻塞调用。判断一个 Ruby 协程方案是否"生产可用"，第一问就是**它有没有实现 scheduler 接口**。

## 三、实测：切换成本横跨 200 倍

同一台机器上，把"两个执行体来回切换 200 万次"跑出来（每个数字取 3 次运行的中位数）：

| 实现 | 一次切换 | 备注 |
| --- | --- | --- |
| C 手写汇编（7 个 callee-saved + 换 `rsp`） | **7.7 ns** | 纯用户态，无系统调用 |
| Ruby `Fiber#transfer` | 61 ns | 对称切换 |
| Ruby `Fiber#resume/#yield` | **65 ns** | 非对称切换 |
| Python 生成器 `send`/`yield` | 97 ns | 不含事件循环与 Task |
| C `ucontext` `swapcontext` | 157 ns | |
| 单独一次 `sigprocmask()` | 107 ns | 见下方归因 |
| Python `asyncio`：`await sleep(0)` 一次往返 | **1879 ns** | 含 Task、Future、loop 全部开销 |

`ucontext` 比手写汇编慢 20 倍，原因不是"glibc 写得差"，而是 **`swapcontext` 每次都要恢复信号
屏蔽字**。用 `strace` 数一遍就清楚了：

```console
$ strace -c -e trace=rt_sigprocmask ./c_switch      # 100 万次 swapcontext 对
% time     seconds  usecs/call     calls    errors syscall
------ ----------- ----------- --------- --------- ----------------
100.00    2.051548           1   2000001           rt_sigprocmask
```

200 万次切换 = 200 万次 `rt_sigprocmask`，一次不多一次不少；单测这个系统调用是 107 ns，
加上换栈本身的十几个纳秒，正好凑出 157 ns。**这就是 libco、NtyCo 全部放弃 `ucontext` 自己写
汇编的唯一原因**——不是嫌 API 丑，是嫌它进内核。

另一个反直觉的数字是 asyncio 的 1.9 µs。它和"协程切换"不是一回事：`await sleep(0)` 走完
`Task.__step` → Future → 回调队列 → 下一次 loop 迭代，中间有若干次 Python 层函数调用、一次
堆分配和一次队列操作。**协程切换本身只占其中 5%**，剩下 95% 是调度器成本。这直接决定了一个
工程判断：

> 协程的切换成本（10 ns ~ 2 µs）几乎永远不是 QPS 的瓶颈；决定性能的是**调度器每轮做多少事**、
> **阻塞点有没有被接管**。任何"用协程把 QPS 提升 N 倍"的说法，前提都是原来的 IO 被阻塞了。

## 四、实测：10 万协程的内存账本

同样开 10 万个协程（C 用 64 KiB `mmap` 栈、Ruby 建 10 万 Fiber 各跑一次、Python 建 10 万协程
各跑到第一个 `await`）：

| 实现 | 虚拟内存 | RSS | 每协程 RSS |
| --- | --- | --- | --- |
| C + `ucontext`，64 KiB 栈 | +6250 MiB | +482 MiB | 4.95 KiB（跑过一次） |
| Ruby Fiber | — | +1287 MiB | **12.9 KiB** |
| Python 协程 | — | +46 MiB | **0.47 KiB** |

三个结论：

1. **有栈不等于贵，但等于"要预留地址空间"**。C 的 10 万协程虚拟占用 6.2 GiB，RSS 只有 482 MiB
   ——因为栈是懒提交的，协程没跑到深处就不占物理页。但只要地址空间碎片化、或者你在 32 位环境、
   或者容器限制了 `RLIMIT_AS`，这 6 GiB 就会先炸。
2. **Python 的 20 万协程是可行的**，代价转移到了别处：每个 `await` 都可能分配 Future，
   事件循环的堆/队列增长比协程对象本身快得多。
3. **Ruby Fiber 落在中间**，12.9 KiB 里主要是按需提交的栈页。真按 10 万并发算，光栈就是
   1.2 GiB，所以 Ruby 世界的生产实践是"几千 Fiber + scheduler"，而不是"百万 Fiber"。

## 五、"能不能在任意深度挂起"到底值多少钱

写一个三层调用：`read_config() → parse() → next_token()`。要求：在 `next_token()` 里"等下一块
数据"，同时**整条调用链保持原样**。

- **C**：切换的是整个栈，所以 `co_yield()` 写在 `next_token()` 里，`parse()` 和 `read_config()`
  的局部变量全部原样活着。零改造。
- **Ruby**：同理，`Fiber.yield` 可以写在任意深度。
- **Python**：`next_token()` 必须变成 `async def`，于是 `parse()` 也必须 `async`，`read_config()`
  也必须 `async`，调用它们的入口还得在事件循环里。**改动向上传染到最先调用它的地方**。

这就是异步 Python 项目里最常见的重构成本：不是"学不会 async"，而是"改动扩散到整个调用图，
且中间任何一层用了同步库，传染链就断了"。

| 场景 | C | Python | Ruby |
| --- | --- | --- | --- |
| 在深层函数挂起 | 直接写 | 全链路 `async` | 直接写 |
| 用同步第三方库 | 可以（只要不阻塞调度器线程） | 断开：只能 `run_in_executor` | 可以（但阻塞会卡住整个线程） |
| 改造老代码 | 加栈 + 替换阻塞点 | 传染式重写 | 基本无侵入（靠 scheduler） |

## 六、生产能否落地，取决于"阻塞点归谁管"

这是我在三个语言里踩过同一类坑之后留下的判断标准。协程只解决"切换"，**不解决"阻塞"与"抢占"**：只要
有一个阻塞调用没被接管，或者一段纯 CPU 死循环迟迟不 `yield`/`await`，单个调度线程就停在那里，所有协程一起卡住（包括心跳与健康检查）。

| | 谁负责把阻塞变成挂起 | 漏掉的后果 | 兜底手段 |
| --- | --- | --- | --- |
| C | 你自己：替换 `read/write/connect/poll`（libco 的 `co_hook_sys_call`）或让所有 fd 走 epoll | 一个 `fread` 就能让整个调度器停摆 | 阻塞操作丢进独立线程池；或把 fd 交给网络层 |
| Python | 只有 `await` 点是安全的；`async` 库负责底层 | 一个 `time.sleep` / `requests.get` / 同步 DB 驱动 = 整个 loop 的 p99 等于阻塞时长 | `run_in_executor`、换 async 驱动、多进程隔离 |
| Ruby | `Fiber::Scheduler` 钩子（`io_wait`、`sleep`、`socket`…） | C 扩展内部阻塞不经过钩子，仍会卡死线程 | 多线程 + 每线程 scheduler；脏活隔离到进程 |

所以选型的第一问不是"语法好不好看"，而是：**我依赖的库里，有多少阻塞点能被我接管？**
- C：控制力最强，代价是每个 syscall 都要自己确认。
- Python：控制力取决于生态，`http` 有 `httpx/aiohttp`，数据库有 `asyncpg/aiomysql`，但长尾库永远缺。
- Ruby：控制力取决于钩子覆盖面，纯 Ruby 的 IO 基本都覆盖了，C 扩展是盲区。

## 七、本篇实验的完整代码

四段代码可独立编译运行，语义相同：两个执行体来回切换 200 万次，报"每次切换多少纳秒"。

### 7.1 C：手写汇编（7.7 ns）

```c
/* c_asm.c —— gcc -O2 -o c_asm c_asm.c */
#include <stdio.h>
#include <time.h>

#define N 1000000
static void *sp_main, *sp_co;
static char stack[64 * 1024] __attribute__((aligned(16)));

extern void co_switch(void **save_sp, void *new_sp);

__asm__(
".text\n"
".globl co_switch\n"
".type co_switch,@function\n"
"co_switch:\n"
"  pushq %rbp\n  pushq %rbx\n  pushq %r12\n  pushq %r13\n  pushq %r14\n  pushq %r15\n"
"  movq %rsp, (%rdi)\n"          /* 旧栈顶存进 *save_sp */
"  movq %rsi, %rsp\n"            /* 换栈 */
"  popq %r15\n  popq %r14\n  popq %r13\n  popq %r12\n  popq %rbx\n  popq %rbp\n"
"  ret\n"                        /* 返回到新栈上的地址 */
".size co_switch, .-co_switch\n");

static void entry(void) {
    for (int i = 0; i < N; i++) co_switch(&sp_co, sp_main);
    for (;;) co_switch(&sp_co, sp_main);
}

static double now_ns(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e9 + t.tv_nsec;
}

int main(void) {
    /* 新栈布局：高地址放返回地址，它下面是 6 个"被保存的寄存器"，再下面才是栈 */
    char *top = stack + sizeof(stack);
    *(void **)(top - 16) = (void *)entry;   /* ret 弹出它，就跳进 entry */
    sp_co = top - 64;                       /* 48(6 个寄存器) + 8(返回地址) + 8(对齐) */

    double t0 = now_ns();
    for (int i = 0; i < N; i++) co_switch(&sp_main, sp_co);
    double t1 = now_ns();
    printf("asm      : %.2f ns/switch\n", (t1 - t0) / (2.0 * N));
    return 0;
}
```

三个容易写错的地方，我第一次全踩了：

1. **栈布局**。`co_switch` 先 `push` 6 个寄存器再 `ret`，所以新栈顶部必须是"6 个寄存器 + 返回
   地址"的顺序；少摆 48 字节 `ret` 就会弹到 0，直接 `SIGSEGV`（`rip = 0x0`）。
2. **对齐**。SysV ABI 要求函数入口处 `rsp ≡ 8 (mod 16)`，所以返回地址要放在 16 字节对齐位
   再往下 8 字节的位置。放错不会崩在小函数里，但会在某个用到 `movaps` 的调用里炸。
3. **对称性**。`co_switch(&sp_co, sp_main)` 与 `co_switch(&sp_main, sp_co)` 是对称的，没有
   caller/callee 概念，这也是它只有 7 ns 的原因之一：什么都不用记录，只换 `rsp`。

### 7.2 C：`ucontext`（157 ns）

```c
/* c_switch.c —— gcc -O2 -o c_switch c_switch.c */
#include <stdio.h>
#include <time.h>
#include <ucontext.h>
#include <sys/mman.h>

#define N 1000000
static ucontext_t main_ctx, co_ctx;

static void co_body(void) {
    for (int i = 0; i < N; i++) swapcontext(&co_ctx, &main_ctx);
}

int main(void) {
    size_t sz = 64 * 1024;
    void *st = mmap(NULL, sz, PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    getcontext(&co_ctx);
    co_ctx.uc_stack.ss_sp = st;
    co_ctx.uc_stack.ss_size = sz;
    co_ctx.uc_link = &main_ctx;
    makecontext(&co_ctx, co_body, 0);

    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    for (int i = 0; i < N; i++) swapcontext(&main_ctx, &co_ctx);
    clock_gettime(CLOCK_MONOTONIC, &b);
    double ns = ((b.tv_sec - a.tv_sec) * 1e9 + (b.tv_nsec - a.tv_nsec)) / (2.0 * N);
    printf("ucontext : %.1f ns/switch\n", ns);
    return 0;
}
```

### 7.3 Python：生成器 ping-pong（97 ns）

```python
# py_switch.py
import time

N = 1_000_000

def ping():
    for _ in range(N):
        yield

g1, g2 = ping(), ping()
t0 = time.perf_counter_ns()
for _ in range(N):
    next(g1)          # 一次 send(None) = 一次恢复
    next(g2)
t1 = time.perf_counter_ns()
print(f"generator: {(t1 - t0) / (2 * N):.1f} ns/switch")
```

这里没有 asyncio——因为**生成器本身就是协程的底座**：`next()` 唤醒帧，`yield` 挂起帧，两者
都只在 PyFrame 上改几个指针。`asyncio` 在这之上加了 Task/Future/loop，才变成 1.9 µs。想彻底
搞清这条链路，最值得看的是 David Beazley 的两门课（见第九节）。

### 7.4 Ruby：Fiber（65 ns）

```ruby
# rb_switch.rb
N = 1_000_000
f = Fiber.new { loop { Fiber.yield } }   # 非对称：yield 一定回到 resume 的调用者
t0 = Process.clock_gettime(Process::CLOCK_MONOTONIC, :nanosecond)
N.times { f.resume }
t1 = Process.clock_gettime(Process::CLOCK_MONOTONIC, :nanosecond)
printf("fiber: %.1f ns/switch\n", (t1 - t0).to_f / (2 * N))
```

对称版本 `transfer` 要小心，这是我实测踩的坑：

```ruby
# 错误写法：两个 fiber 互 transfer，main 永远回不来，程序挂死
N = 1_000_000
a = b = nil                             # 必须先声明，否则块里的 b 会被当成方法调用（NameError）
a = Fiber.new { loop { b.transfer } }
b = Fiber.new { loop { a.transfer } }
N.times { a.transfer }                  # ← 卡在这里，main fiber 再也拿不回控制权
```

> 我第一次写这个「互 transfer」示例时直接用了未声明的 `b`，Ruby 报的是 `undefined local
> variable or method 'b'`——因为块捕获的是**创建时已存在的局部变量**，前向引用不存在。
> 声明成 `b = nil` 之后才是真正的死环。这类细节只有真的跑一遍才知道。

正确写法是让其中一个终点显式回到 main fiber：`f = Fiber.new { loop { main.transfer } }`，
这样 `main → f → main` 才算"一次往返 = 2 次切换"，实测 61 ns。

### 7.5 内存测量

```ruby
# rb_mem.rb
def rss_kb = File.read("/proc/self/status")[/VmRSS:\s+(\d+)/, 1].to_i
n = 100_000
before = rss_kb
fibers = Array.new(n) { Fiber.new { Fiber.yield } }
fibers.each(&:resume)                 # 每个都真的跑起来、压过一帧
printf("%.1f KiB/fiber\n", (rss_kb - before).to_f / n)   # 12.9
```

```python
# py_mem.py
class Suspend:                        # 一个只挂起一次的 awaitable
    def __await__(self):
        yield
        return None

def rss_kb():
    return int([l for l in open("/proc/self/status") if l.startswith("VmRSS:")][0].split()[1])

async def body():
    await Suspend()

n = 100_000
before = rss_kb()
coros = [body() for _ in range(n)]    # 创建（未启动）
created = rss_kb()
for c in coros:
    c.send(None)                      # 跑到第一个 await 并挂起
print(f"created {(created-before)/n:.2f} KiB, total {(rss_kb()-before)/n:.2f} KiB")
```

C 侧用 `status_kb("VmSize:")` / `status_kb("VmRSS:")` 读 `/proc/self/status`，10 万个协程各配一块
`mmap(MAP_NORESERVE)` 的 64 KiB 栈，创建后与"每个跑过一次"后各取一次读数，就得到虚拟 6.25 GiB /
RSS 0.47 GiB 的差异——虚拟与 RSS 之间的距离，就是"有栈"这件事真实的成本结构。

### 7.6 复现

```console
$ gcc -O2 -o c_asm c_asm.c   && ./c_asm
$ gcc -O2 -o c_switch c_switch.c && ./c_switch
$ python3 py_switch.py && python3 py_mem.py
$ ruby rb_switch.rb   && ruby rb_mem.rb
$ strace -c -e trace=rt_sigprocmask ./c_switch     # 只为了看那一行 2000001
```

## 八、专栏路线（全部工程向）

| # | 主题 | 落点 |
| --- | --- | --- |
| 01 | 统一模型与三语言定位（本篇） | 栈/挂起点/转移规则/调度权，切换成本与内存实测 |
| 02 | C：上下文切换的三条路 | `ucontext` vs `setjmp/longjmp` vs 汇编；把本篇的 7.7 ns 版本做成可用的 `co_ctx_switch` |
| 03 | C：调度器与 IO 协程化 | epoll + run queue + timeout 堆；对照 libco 的 `co_hook_sys_call` 与 NtyCo 的 200 行实现 |
| 04 | Python：从生成器到 `async/await` | 帧对象、`f_lasti`、`yield from` 委托、手写一个 200 行事件循环 |
| 05 | Python：asyncio 内核与生产化 | Task/Future 生命周期、selector、背压与 `run_in_executor` 的边界 |
| 06 | [Ruby：Fiber 的 C 层解剖](/posts/ruby-fiber-c-internals/) | `cont.c` 的栈池/守卫页/状态机、`coroutine_transfer`、Fiber 与 Thread 的六项对照 |
| 07 | Ruby：Scheduler 与 async/falcon | 钩子覆盖面、`io_wait` 的实现、C 扩展盲区 |
| 08 | 三语言对照与选型 | 8 组基准 + 事故清单 + 决策树 |

## 九、延伸阅读：本篇用到的权威资料

**通用（先把模型立住）**

- [Coroutines in C — Simon Tatham](https://www.chiark.greenend.org.uk/~sgtatham/coroutines.html)
  以及配套的 [`coroutine.h`](https://www.chiark.greenend.org.uk/~sgtatham/coroutine.h)：用状态机 +
  `switch` 实现无栈协程的经典，理解了它才能明白"无栈"到底无的是什么。
  同作者的后续两篇：[C++20 原生协程](https://www.chiark.greenend.org.uk/~sgtatham/quasiblog/coroutines-c++20/)、
  [协程哲学](https://www.chiark.greenend.org.uk/~sgtatham/quasiblog/coroutines-philosophy/)，第三篇是罕见
  把"为什么协程比回调好"讲清楚的文字。
- [Protothreads — Adam Dunkels](https://dunkels.com/adam/pt/)，[论文 PDF](https://dunkels.com/adam/dunkels06protothreads.pdf)：
  学术界的无栈协程定义，用几字节/协程在传感器节点上做阻塞式编程。
- [Yossi Kreinin: Coroutines in one page of C](https://yosefk.com/blog/coroutines-in-one-page-of-c.html)：
  `setjmp/longjmp` + 少量内联汇编，一页纸讲完，适合对照本篇 7.1。
- [Wikipedia: Coroutine](https://en.wikipedia.org/wiki/Coroutine)：对称/非对称、Conway 1963 的历史、
  各语言现状，查名词用。
- [makecontext(3) man page](https://man7.org/linux/man-pages/man3/makecontext.3.html)：`ucontext` 的
  权威语义（包括它为什么被标记为 obsolete）。

**C 实现**

- [wangbojing/NtyCo](https://github.com/wangbojing/NtyCo)：200 余行的有栈协程库，配
  [原理讲解](https://zhuanlan.zhihu.com/p/595518111) 与
  [B 站训练营（上/下）](https://www.bilibili.com/video/BV1Ha4y1Y76x/) 逐行实现，中文资料里最完整的一条链。
- [Tencent/libco](https://github.com/Tencent/libco) + [源码分析系列](https://www.cyhone.com/articles/analysis-of-libco/)：
  微信后台的协程库，重点是共享栈、`co_hook_sys_call` 的 IO 协程化、以及它为什么不用 `ucontext`。
- [hnes/libaco](https://github.com/hnes/libaco)：追求极致切换速度的非对称协程库（附带设计说明），
  对比本篇 7.7 ns 的手写版本差异很直观。
- 《Linux 高性能网络：协程系列 01–10》（muyuyuzhong，[01 概述](https://www.jianshu.com/p/fdf4ee4e867b)）：
  从起源、案例到调度器实现的完整连载，最像"专栏"的一整套中文资料。
- [使用 C 语言实现协程](https://mthli.xyz/coroutines-in-c/)：`ucontext` 与汇编两条路都给了代码，
  中文里少见的严谨写法。
- [从头到尾理解有栈协程实现原理](https://zhuanlan.zhihu.com/p/94018082)、
  [自己动手实现一个有栈协程（Linux AMD64）](https://zhuanlan.zhihu.com/p/672745563)、
  [彻底搞懂协程：设计与实现细节](https://zhuanlan.zhihu.com/p/706448777)：三篇分别从"用户态线程"
  "寄存器视角""设计权衡"切进去，互为补充。
- [Tsoding: coroutines in GNU C](https://github.com/tsoding/coroutines) 与直播录像
  [I made Coroutines from scratch](https://www.youtube.com/watch?v=sYSP_elDdZw)（[B 站中字](https://www.bilibili.com/video/BV1jx9dBHEzk/)）：
  现场从汇编写起，最能看出"6 个寄存器 + 一个 `rsp`"的直觉。

**Python 实现**

- 官方规范：[PEP 342](https://peps.python.org/pep-0342/)（生成器变协程）、PEP 380（`yield from`
  委托）、[PEP 492](https://peps.python.org/pep-0492/)（`async/await`）、PEP 3156（asyncio）。
  读源码前先读这四份，能省掉大量猜测。
- David Beazley：[A Curious Course on Coroutines and Concurrency](https://www.youtube.com/watch?v=Z_OAlIhXziw)
  （PyCon 2009，课程材料含完整代码）、[Build Your Own Async](https://www.youtube.com/watch?v=Y4Gt3Xjd7G8)
  （现场手写事件循环，[代码 gist](https://gist.github.com/dabeaz/f86ded8d61206c757c5cd4dbb5109f74)）、
  [Python Concurrency From the Ground Up: LIVE!](https://www.youtube.com/watch?v=MCs5OvhV9S4)
  （PyCon 2015，三种并发模型的现场对决）。免费教材
  [Python Mastery](https://github.com/dabeaz-course/python-mastery) 第 8 章把生成器与协程串成一条线。
- Guido van Rossum & A. Jesse Jiryu Davis，*A Web Crawler With asyncio Coroutines*（PyCon 2014）：
  asyncio 设计者本人讲协程怎么驱动真实 IO，本篇第三节"调度器成本占 95%"的视角就是从这里来的。
- 《小白的 asyncio：原理、源码到实现》系列（[第 1 篇](https://zhuanlan.zhihu.com/p/64991670)，
  [腾讯云镜像](https://cloud.tencent.com/developer/article/1560282)）：中文里唯一把 CPython 源码、
  帧结构、`Task.__step` 讲到能自己复刻的连载。
- 廖雪峰 [协程](https://liaoxuefeng.com/books/python/async-io/coroutine/) → [asyncio](https://liaoxuefeng.com/books/python/async-io/asyncio/)：
  从零起步的入口，够用且不出错。

**Ruby 实现**

- 官方：[Fiber](https://docs.ruby-lang.org/en/master/Fiber.html)（含 `transfer` 的对称语义）、
  [Fiber::Scheduler](https://docs.ruby-lang.org/en/master/Fiber/Scheduler.html)（钩子清单）。
- 《Ruby Fiber 指南》1–5（庄周梦蝶 / dennis，基础→参数传递→过滤器→迭代器→应用），
  [镜像](https://developer.aliyun.com/article/85082)：按《Programming in Lua》的协程章节顺序写，
  中文里最好的 Fiber 入门连载。
- [Fibers & Cooperative Scheduling in Ruby — Ilya Grigorik](https://www.igvita.com/2009/05/13/fibers-cooperative-scheduling-in-ruby/)：
  用 Fiber 做事件驱动调度的经典长文，解释了"为什么 Ruby 有 Fiber 却长期没有生产级异步"。
- [Why on earth do fibers exist?](https://thesmartnik.com/why-on-earth-do-fibers-exist.html)：
  从 continuation / Generator 讲到 Fiber，把设计动机讲透了。
- [Delimited Continuations in Ruby, Part 2: Generators and Coroutines](https://max.computer/blog/delimited-continuations-in-ruby-part-2-generators-and-coroutines/)：
  用 delimiter continuation 复刻 Fiber，最深的一篇。
- Samuel Williams：[Asynchronous Rails](https://www.youtube.com/watch?v=9tOMD491mFY)、
  [Real World Applications with the Ruby Fiber Scheduler](https://rubykaigi.org/2022/presentations/ioquatix.html)；
  Bruno Sutic 的 [Async Ruby 逐字稿](https://brunosutic.com/talks/async-ruby-rubyconf-2021-transcript)。
  这三份是"Ruby 3 之后异步怎么写才不翻车"的实践权威。

**中文视频补充**

- [C/C++ 实现协程：上下文如何切换？](https://www.bilibili.com/video/BV1jY4y1W7CJ/)：汇编切栈的可视化讲解。
- [【python】asyncio 的理解与入门](https://www.bilibili.com/video/BV1oa411b7c9/) 与续作
  [await 机制详解](https://www.bilibili.com/video/BV1ST4y1m7No/)：把 `await` 展开成状态机讲。

## 结论速记

- 协程 = 可恢复上下文 + 挂起点集合 + 转移规则；调度器是可选件，Python 只是把它打包卖了。
- 有栈（C/Ruby）能任意深度挂起；无栈（Python）只能在 `await` 挂起，代价是函数着色。
- 切换成本实测：汇编 7.7 ns、Fiber 65 ns、生成器 97 ns、`ucontext` 157 ns、asyncio 往返 1879 ns。
- `ucontext` 慢在**每次切换一次 `rt_sigprocmask`**（strace 实测 2,000,001 次），这是 libco/NtyCo
  自己写汇编的直接原因。
- 内存实测：Python 0.47 KiB/协程、Ruby 12.9 KiB、C 64 KiB 虚拟 + 4.95 KiB RSS；有栈的成本是
  **地址空间**，不是物理页。
- 协程切换永远不是 QPS 瓶颈；瓶颈是调度器每轮的开销和**没被接管的阻塞点**。
- 选型第一问：我依赖的库里，阻塞点能不能被我接管？C 靠自己 hook，Python 靠生态，Ruby 靠 scheduler 钩子。
- 把协程写挂的两种经典方式：C 忘了摆栈布局（`rip=0`）、Ruby 用 `transfer` 写出回不到 main 的死环。