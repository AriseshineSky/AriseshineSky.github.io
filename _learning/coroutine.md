---
title: 协程实现研究
icon: fas fa-random
blurb: 用同一组维度（栈在谁手里、在哪能挂起、控制权怎么转移、调度器归谁、阻塞点归谁管）对照 C / Python / Ruby 三种协程实现，全部结论都配可复现的本机实验：切换成本、内存账本、调度器与 IO 协程化。
order: 24
group: systems
---

这个专栏只讨论一件事：**协程到底是怎么被实现出来的**。不写"协程很轻量"这种结论，只给四样东西：
可运行的代码、本机的实测数字、源码位置、以及为什么那样设计。

选这三种语言，是因为它们恰好覆盖了协程实现的三种形态：

- **C** — 没有语言支持，栈是自己切的、调度器是自己写的，能看到全部机制（`ucontext` / 汇编 / hook）。
- **Python** — 无栈协程的教科书：生成器帧 + `await` 链 + 事件循环，能看清"状态机"这个本质。
- **Ruby** — 有栈协程进了 VM：Fiber 自带机器栈，Ruby 3 起还能用 `Fiber::Scheduler` 把阻塞 IO
  改成挂起，是"无侵入异步"的另一种答案。

## 分章

1. [协程的统一模型：栈、挂起点与调度权（C / Python / Ruby）](/posts/coroutine-unified-model/) —
   四维度对照表、切换成本实测（7.7 ns ~ 1879 ns）、10 万协程的内存账本、阻塞点归属与选型判断
2. [C 协程的三条上下文切换路线：ucontext / setjmp·longjmp / 汇编](/posts/c-context-switch/) —
   建栈与守卫页、跳板传参、resume/yield、栈水位；三条路全部实测，并解剖 glibc 2.44 的 `jmp_buf`
3. C：调度器与 IO 协程化 —— epoll + run queue + timeout 堆，对照 libco 的 `co_hook_sys_call` 与 NtyCo
4. Python：从生成器到 `async/await` —— 帧对象、`f_lasti`、`yield from` 委托、手写 200 行事件循环
5. Python：asyncio 内核与生产化 —— Task/Future 生命周期、selector、背压、`run_in_executor` 的边界
6. [Ruby Fiber 的 C 层解剖：cont.c 里的栈、状态机与线程边界](/posts/ruby-fiber-c-internals/) ——
   `rb_fiber_t` 的字段、栈池与守卫页、`coroutine_transfer` 的四十行、resume 图的三个不变量；
   与 Thread 的六项 C 层对照（创建 1.4 µs vs 28 µs、切换 95 ns vs 3.1 µs、12 KiB vs 20 KiB）
7. [Ruby Fiber 生态实战：Scheduler、Async、Falcon 与 Rails 全链路](/posts/ruby-fiber-ecosystem-rails-falcon/) ——
   钩子覆盖面、`io_wait` 实现、Rails `isolation_level = :fiber`、PostgreSQL/MySQL/Redis/HTTP/日志/C 扩展的阻塞点，
   以及 Shopify BFCM 2025 Falcon 迁移的真实收益、事故与公开 talk/blog
7b. [Ruby Scheduler 的 C 层：scheduler.c 里的钩子与调用点](/posts/ruby-fiber-scheduler-c-internals/) ——
   `thread->scheduler` 与三条可见性规则、`verify_interface` 的五个必选方法、每个钩子只是一次 `rb_funcall`、
   `io.c`/`thread.c`/`thread_sync.c` 里的触发点、三条"装了却没反应"的原因，以及实测钩子开销（裸切换 91 ns，
   经钩子的 `sleep(0)` 163–167 ns）
8. 三语言对照与选型 —— 8 组基准 + 生产事故清单 + 决策树

**专题**：[CPU 眼里的进程、线程、Fiber 切换](/posts/cpu-perspective-process-thread-fiber-switch/) ——
从硬件视角看寄存器、内核栈、页表/CR3/TLB、TLS、FPU/SIMD 与缓存：进程 vs 线程 vs Fiber 的直接/间接成本、
公开 benchmark 与 talk（Eli Bendersky、Tsuna、lmbench、OSTEP、Samuel Williams、Paul Turner、Brendan Gregg）。

## 实测基线（第 1 篇）

同一台机器（i7-10700 / Linux 6.18.49 / gcc 16.2.1 / Python 3.14.7 / Ruby 3.3.8），每次切换的纳秒数：

| 实现 | ns/switch |
| --- | --- |
| C 手写汇编（7 个 callee-saved + 换 `rsp`） | 7.7 |
| Ruby `Fiber#transfer` | 61 |
| Ruby `Fiber#resume/#yield` | 65 |
| Python 生成器 `send`/`yield` | 97 |
| C `ucontext` `swapcontext` | 157 |
| Python `asyncio`（`await sleep(0)` 往返） | 1879 |
| 同栈"空切换"（只 push/pop/ret，指令下限） | 2.3 |
| `setjmp`/`longjmp` 跨栈（FORTIFY 下 abort） | 7.2 |
| `co.c` 封装后的 `resume`/`yield` | 9.5 |

每协程内存：Python 0.47 KiB / Ruby 12.9 KiB / C 64 KiB 虚拟（4.95 KiB RSS）。

## 怎么读

先读第 1 篇建立统一模型，然后按语言挑一路往下钻：**想搞懂原理走 C**（第 2-3 篇，机制全在明面上），
**想在 Python 项目里落地走第 4-5 篇**，**想在 Rails/Ruby 侧做异步走第 6-7 篇**（想直接读 C 桥接就跳到 7b），最后第 9 篇收口。

## 关键参考资料

- [Coroutines in C（Simon Tatham）](https://www.chiark.greenend.org.uk/~sgtatham/coroutines.html)、
  [Protothreads 论文](https://dunkels.com/adam/dunkels06protothreads.pdf)：无栈协程的两个源头
- [NtyCo](https://github.com/wangbojing/NtyCo)、[libco](https://github.com/Tencent/libco)、[libaco](https://github.com/hnes/libaco)：三个可读的 C 实现
- [PEP 342](https://peps.python.org/pep-0342/) / [PEP 492](https://peps.python.org/pep-0492/) /
  [Beazley: Build Your Own Async](https://www.youtube.com/watch?v=Y4Gt3Xjd7G8)：Python 侧规范与最好的现场教学
- [Ruby Fiber 文档](https://docs.ruby-lang.org/en/master/Fiber.html)、
  [Fiber::Scheduler](https://docs.ruby-lang.org/en/master/Fiber/Scheduler.html)、
  [Ruby Fiber 指南（中文连载）](https://developer.aliyun.com/article/85082)

## 相关专栏

- [并行计算 · CS149](/learning/parallel/) — 本专栏讲的是「怎么切换、怎么调度」；CS149 第 5、14–16 讲
  把同一个调度器换成量化的语言：工作窃取的开销、伪共享的代价、内存序到底约束什么。
- [Ruby / Rails 线程安全](/learning/ruby-thread-safety/) — Fiber 与线程共享同一个 GVL，两栏对照才有完整图景。
- [jyy 操作系统原理 · 并发四讲](/learning/jyy-os/) — 第 19 讲「异步编程模型」与本专栏第 1 篇是同一套模型的两种讲法。