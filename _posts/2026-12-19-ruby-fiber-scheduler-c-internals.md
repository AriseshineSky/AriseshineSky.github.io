---
title: "Ruby Scheduler 的 C 层：scheduler.c 里的钩子，和它们被谁调用"
date: 2026-12-19 00:00:00 -0600
categories: [ruby, internals]
tags: [ruby, cruby, fiber, fiber-scheduler, io, coroutine, source-code]
description: >-
  上一篇讲 Scheduler 的生态（谁的钩子覆盖到哪、Falcon 怎么用），这一篇只读 C：
  调度器存在 thread->scheduler、set 时校验五个必选方法、每个钩子都是一次 rb_funcall，
  而真正的触发点在 io.c / thread.c / thread_sync.c 里。附三条"装了调度器却不生效"的原因与实测开销
  （raw Fiber 切换 91 ns，经过钩子的 sleep(0) 167 ns）。
---

> 源码：[ruby/ruby](https://github.com/ruby/ruby)，commit `e83592ba14`（`ruby 4.1.0dev`）。行号以该版本为准，文末有 permalink 索引。
> 术语地图：[CRuby 内部术语地图](/posts/cruby-internals-glossary/)。
> 这是《协程实现》专栏第 7 篇的 C 层补充（7b）。第 7 篇讲**生态与覆盖面**，这一篇讲**桥接**：C 在哪些地方停下来问 Ruby。
> 实验在本机 `ruby 3.3.8`（arm64 macOS）上跑，与 4.1 的接口差异单独标注。

## TL;DR

- **调度器是 per-thread 的一个字段**：`thread->scheduler`（`scheduler.c:493`、`:543`）。不是全局，也不在 VM 上——所以"两个线程各用不同调度器"是允许的。
- **set 时必须实现五个方法**：`block`、`unblock`、`kernel_sleep`、`io_wait`、`fiber_interrupt`（`scheduler.c:503-525`）。C 侧不做 duck typing 容错，缺一个就直接 `ArgumentError`。
- **钩子本体只有一行**：`rb_funcall(scheduler, id_kernel_sleep, 1, timeout)`（`:653`）、`rb_funcall(scheduler, id_block, 2, blocker, timeout)`（`:770`）……**一次钩子 = 一次 Ruby 方法调用**，这就是它的全部成本模型。
- **触发点在别处**：`io.c` 的 `rb_io_wait`（`io.c:1516`）、`thread_sync.c` 的 `Mutex#lock` / `ConditionVariable#wait`（`thread_sync.c:247-249`、`:576`）、`thread.c` 的 `Thread#join`（`:1278`）。C 只是在"本来要阻塞"的地方插了一句"要不要交给调度器"。
- **主 fiber 不会触发任何钩子**：钩子只对 `Fiber.new(blocking: false)` / `Fiber.schedule` 创建的 fiber 生效（`include/ruby/fiber/scheduler.h:99`）。这是"我装了调度器但没反应"的第一个原因。

<details markdown="1">
<summary>English · TL;DR</summary>

The scheduler is a per-thread field (`thread->scheduler`, `scheduler.c:493`/`:543`), not a global. `Fiber.set_scheduler` verifies five methods — `block`, `unblock`, `kernel_sleep`, `io_wait`, `fiber_interrupt` (`:503-525`) — and raises if one is missing.

Each hook is exactly one Ruby call: `rb_funcall(scheduler, id_kernel_sleep, 1, timeout)` (`:653`). The interesting part is where C asks: `rb_io_wait` (`io.c:1516`), `Mutex#lock` and `ConditionVariable#wait` (`thread_sync.c:247-249`, `:576`), `Thread#join` (`thread.c:1278`). And hooks only fire on non-blocking fibers (`scheduler.h:99`), which is the first reason a scheduler can appear to do nothing.

</details>

## 一、调度器存在哪，什么时候"看不见"

```text
rb_thread_t
  ├─ scheduler ──► 用户传入的 Ruby 对象（Async::Scheduler 之类）
  └─ blocking  ──► 进入"故意阻塞区"的计数（rb_thread_call_without_gvl 等）

rb_fiber_scheduler_current_for_threadptr(thread)     scheduler.c:568-579
    thread->blocking == 0 ? thread->scheduler : Qnil
```

三条可见性规则都出自这十几行：

1. **per-thread**：`rb_fiber_scheduler_get`（`:493`）直接返回 `GET_THREAD()->scheduler`，带 `ruby_thread_has_gvl_p()` 断言。没有 GVL 就不能问"当前调度器是谁"。
2. **阻塞区里不可见**：`thread->blocking != 0` 时返回 `Qnil`（`:568-579`）。这是刻意的——调度器自身的工作（或任何 `rb_thread_call_without_gvl` 的 C 代码）不应该再被钩子拦一次，否则会自己调自己。
3. **线程结束即清空**：`thread.c:731-744` 在事件线程收尾时 `rb_fiber_scheduler_set(Qnil)`，并在 `rb_ensure` 的 ensure 里把 `thread->scheduler` 置空——保证 `close` 一定会跑。

`rb_fiber_scheduler_set`（`:543`）替换调度器时的顺序也值得注意：**先 `close` 旧的，再装新的**。

```c
if (thread->scheduler != Qnil) {
    rb_ensure(fiber_scheduler_close, thread->scheduler,
              fiber_scheduler_close_ensure, (VALUE)thread);
}
thread->scheduler = scheduler;
```

注释写了理由：不这样就要考虑"旧调度器的 fiber 与新区调度器交互"的所有组合。

<details markdown="1">
<summary>English · Where it lives</summary>

`thread->scheduler` is a per-thread value; `rb_fiber_scheduler_get` (`:493`) asserts the GVL and returns it. `fiber_scheduler_current_for_threadptr` (`:568-579`) hides it while `thread->blocking != 0`, so work done deliberately without the GVL never re-enters the hooks. Thread teardown clears it under `rb_ensure` (`thread.c:731-744`), and `rb_fiber_scheduler_set` (`:543`) closes the previous scheduler before installing a new one — the comment explains that this avoids reasoning about fibers from two schedulers at once.

</details>

## 二、`set` 时的五个必选方法

`scheduler.c:409` 的注释写得很直白——“The #block, #unblock, #kernel_sleep, #io_wait, and #fiber_interrupt hooks are mandatory.”，而校验发生在 `verify_interface`（`:503-525`）：逐个 `rb_respond_to`，缺哪个就 `ArgumentError: Scheduler must implement #<name>`：

| 方法 | 谁调用它 | 语义 |
| --- | --- | --- |
| `block(blocker, timeout)` | `Mutex#lock`、`Thread#join` | 当前 fiber 因等待而挂起 |
| `unblock(blocker, fiber)` | `Mutex#unlock`、`Thread#exit` | 唤醒某个被 block 的 fiber |
| `kernel_sleep(duration)` | `sleep`、`ConditionVariable#wait` | 非阻塞睡眠 |
| `io_wait(io, events, timeout)` | `IO#read`/`#write`/`IO.select` | 等 IO 就绪 |
| `fiber_interrupt(fiber, exception)` | 4.1 加入必选清单 | 向被中断的 fiber 投递异常；配套 `rb_fiber_scheduler_interrupt_target` 结构（`:57-80`） |

接口故意收得很窄：C 只认这五个名字，其余（`io_read`、`io_write`、`address_resolve`、`close`、`fiber`）都是**可选**的，用 `rb_check_funcall` 探测，不存在就走原来的阻塞路径。

<details markdown="1">
<summary>English · The five required methods</summary>

`verify_interface` (`:503-525`) checks `block`, `unblock`, `kernel_sleep`, `io_wait` and the 4.1 addition `fiber_interrupt`, raising `ArgumentError` for each missing one. Everything else — `io_read`, `io_write`, `address_resolve`, `close`, `fiber` — is optional and probed with `rb_check_funcall`, falling back to blocking behaviour when absent.

</details>

## 三、三层桥：Ruby 方法 → C 调用点 → 钩子

```text
  sleep(1)                        IO#read                        mutex.synchronize
     │                               │                                 │
     ▼                               ▼                                 ▼
 thread.c / kernel.c            io.c:1516 rb_io_wait           thread_sync.c:247-249
     │                               │                                 │
     └──────────────┬────────────────┴─────────────────┬───────────────┘
                    ▼                                  ▼
      rb_fiber_scheduler_current()（有调度器才继续，否则原路阻塞）
                    │
                    ▼
      scheduler.c 的桥：rb_funcall(scheduler, id_xxx, n, ...)
                    │
                    ▼
      你的 Ruby 方法：Async::Scheduler#kernel_sleep / #io_wait / #block
```

每个桥函数都短到可以背下来（`scheduler.c`）：

```c
VALUE rb_fiber_scheduler_kernel_sleep(VALUE scheduler, VALUE timeout) {
    return rb_funcall(scheduler, id_kernel_sleep, 1, timeout);
}
VALUE rb_fiber_scheduler_block(VALUE scheduler, VALUE blocker, VALUE timeout) {
    return rb_funcall(scheduler, id_block, 2, blocker, timeout);
}
```

调用点分布（`e83592ba14`，只列主路径）：

| 钩子 | C 函数 | 触发点 |
| --- | --- | --- |
| `io_wait` | `rb_fiber_scheduler_io_wait` | `io.c:1516-1522`（`rb_io_wait`）、`:1597`/`:1641`（等读/等写）、`:12789`（`IO#wait`） |
| `io_read`/`io_write` | `rb_fiber_scheduler_io_read_memory` 等 | `io.c:1331`、`:1365`（直接读写缓冲，避免一次 `io_wait` + 一次 `read`） |
| `kernel_sleep` | `rb_fiber_scheduler_kernel_sleep(v)` | `thread_sync.c:576`（`ConditionVariable#wait` 的超时） |
| `block` | `rb_fiber_scheduler_block` | `thread_sync.c:247-249`（`Mutex#lock`）、`thread.c:1278`/`:1292`（`Thread#join`）、`:1612` |
| `unblock` | `rb_fiber_scheduler_unblock` | `thread_sync.c:53`、`:465`（解锁）、`thread.c:448`、`:2001` |

这就是"无侵入异步"的全部秘密：**没有新增线程、没有改写 `IO#read`，只是在这些原本要 `poll`/`futex` 的地方多问一句**。如果调度器不存在或钩子返回 `false`，原路径照旧。

<details markdown="1">
<summary>English · Three layers</summary>

Ruby's `sleep`, `IO#read`, `Mutex#synchronize` reach C in `thread.c`, `io.c:1516`, `thread_sync.c:247-249`. Each site asks `rb_fiber_scheduler_current()`; when a scheduler exists it calls one short bridge in `scheduler.c`, which is a single `rb_funcall` into your Ruby object. If there is no scheduler — or the hook is optional and missing — the original blocking path runs unchanged. That is the whole "non-invasive async" trick: no extra threads, no rewritten IO, one question inserted where the poll would have been.

</details>

## 四、四个钩子的源码细节

**`io_wait` 的参数不是数字而是对象。** `rb_io_wait` 传的是 `VALUE io`（IO 对象本身）和 `events` 位掩码；调度器通常直接调 `io.wait(events, timeout)`——也就是说钩子里可以再用一次 Ruby 的阻塞 API，因为它已经在一个非阻塞 fiber 上。

**`kernel_sleep` 每次都会分配一个 Float。** `rb_fiber_scheduler_make_timeout`（`scheduler.c:632-639`）把 C 的 `struct timeval` 转成 `rb_float_new(sec + usec/1e6)`；`nil` 表示无限等。于是"每次 sleep 都有一个小对象"，这是钩子成本的一部分。

**`unblock` 要保存 `errno` 并屏蔽中断。** `rb_fiber_scheduler_unblock`（`:789`）在调用前 `int saved_errno = errno;`，并在整个 `rb_funcall` 期间设 `ec->interrupt_mask |= PENDING_INTERRUPT_MASK`。源码注释给了两个真实理由：`io_binwrite` 依赖 `errno` 做错误处理；unblock 执行到一半被中断会让 fiber 永久卡住。

**`yield` 有兜底。** `rb_fiber_scheduler_yield`（`:671`）先 `rb_check_funcall(scheduler, id_yield, 0, NULL)`；没有这个方法就退化成 `kernel_sleep(0)`——"让一轮"等价于"睡 0 秒"。这就是很多最小实现可以不写 `yield` 的原因。

```text
一次阻塞读在调度器下的状态机：

  fiber A: IO#read ──► io.c rb_io_wait ──► scheduler#io_wait(io, READABLE, nil)
                                              │
                                              ├─ 调度器把 A 挂起：Fiber.yield
                                              ▼
  调度器主循环：epoll/IO.select 等到可读 ──► fiber A.resume
                                              │
  fiber A: 回到 io.c ──► 真正 read(2) ────────┘
```

<details markdown="1">
<summary>English · Four details worth citing</summary>

`io_wait` receives the IO object, so a scheduler may reuse Ruby's own blocking API inside a non-blocking fiber. `kernel_sleep` allocates a Float per call (`make_timeout`, `:632-640`). `unblock` saves `errno` and masks interrupts around the user call (`:789`), because `io_binwrite` reads `errno` afterwards and an interrupted unblock would strand a fiber. And `yield` falls back to `kernel_sleep(0)` when the scheduler doesn't implement it (`:671`).

</details>

## 五、为什么"装了调度器却没反应"：三个原因

| 现象 | 原因 | 依据 |
| --- | --- | --- |
| 主线程里 `sleep` / `IO#read` 还是阻塞 | 主 fiber 是 `blocking: true`，钩子只对非阻塞 fiber 生效 | `scheduler.h:99`；本机实测：主 fiber 上 `rb_io_wait` 不调 `io_wait` |
| 某个库里的调用突然不走钩子 | 它进了 `rb_thread_call_without_gvl` 之类的阻塞区，此时 `current` 返回 `nil` | `scheduler.c:568-579` |
| 明明有 scheduler，`Fiber.schedule` 的代码却不跑 | `fiber` 钩子只负责**创建**，需要调度器自己 `resume` | 实测：只实现 `fiber` 时，新 fiber 停在 "created" |

第一条最容易被误判成"调度器写错了"。实测（`ruby 3.3.8`）：

```ruby
Fiber.set_scheduler(MyScheduler.new)
Fiber.current.blocking?        # => true  → 主 fiber 不触发钩子
Fiber.new(blocking: false) { Fiber.current.blocking? }.resume  # => false
```

<details markdown="1">
<summary>English · Three reasons a scheduler looks broken</summary>

The root fiber is blocking, so hooks never fire there (`scheduler.h:99`, measured). Calls inside a deliberate blocking region see `nil` from `rb_fiber_scheduler_current_for_threadptr`. And `Fiber.schedule` only creates the fiber through your `fiber` hook — if nothing resumes it, nothing runs.

</details>

## 六、一个 40 行的最小调度器，和它的开销

只实现 `io_wait` + `kernel_sleep` 就足以观察钩子（完整代码在仓库 `coroutine-notes/07b-scheduler-c/mini_scheduler.rb`）：

```ruby
class MiniScheduler
  def initialize = (@log = Hash.new(0); @ready = []; @waiting = [])
  def fiber(&blk) = (@log[:fiber] += 1; f = Fiber.new(blocking: false, &blk); @ready << f; f)
  def io_wait(io, events, timeout = nil)
    @log[:io_wait] += 1
    @waiting << [Fiber.current, io, events, timeout && now + timeout]
    Fiber.yield
    events
  end
  def kernel_sleep(duration = nil)
    @log[:kernel_sleep] += 1
    @waiting << [Fiber.current, nil, 0, duration && now + duration]
    Fiber.yield
    true
  end
  def block(*) = true    # 只为通过 verify_interface
  def unblock(*) = true
  def run
    loop do
      while (f = @ready.shift) do f.resume if f.alive? end
      break if @waiting.empty?
      # IO.select + 超时 → 把 ready 的 fiber 放回 @ready（细节见文件）
    end
  end
end
```

跑一段 `read` + `sleep` 的负载，计数正好对上：

```text
{:fiber=>1, :io_wait=>1, :kernel_sleep=>1, :close=>1}
```

**开销**（`ruby 3.3.8`，200k 次，`Process::CLOCK_MONOTONIC`）：

| 路径 | ns/次（两次运行） |
| --- | --- |
| 纯 Ruby 方法调用（钩子成本的量级基准） | 24.4 – 24.7 |
| 裸 `Fiber.yield`/`resume` | 90.5 – 91.1 |
| `sleep(0)` 经 `kernel_sleep` 钩子 | 163.0 – 166.9 |
| **钩子增量**（后两者之差） | **72.5 – 75.8** |

约 75 ns ≈ 一次 `rb_funcall` + 一次 `rb_float_new` + 调度器那边的队列与哈希操作。把它和第 1 篇的基线放一起看：`Fiber#transfer` 61 ns、`resume/yield` 65 ns（那台机器），**经过 scheduler 的一次让出大约是两次裸切换的钱**。这解释了为什么 Async 的 `sleep(0)` 比 `Fiber.yield` 慢一倍多，也解释了为什么"高频小 IO 每包让出一次"在 Ruby 里并不便宜。

> 版本差异：本节源码是 4.1（`e83592ba14`），实验机是 3.3.8。4.1 的 `verify_interface` 多要求 `fiber_interrupt`；3.3.8 上只实现 `block`/`unblock`/`kernel_sleep`/`io_wait` 即可通过（上面的 MiniScheduler 就这么跑的）。行号与接口以文首 commit 为准。

<details markdown="1">
<summary>English · A 40-line scheduler and its cost</summary>

Implementing only `io_wait` and `kernel_sleep` is enough to observe the hooks: a read plus a sleep produces exactly `{io_wait: 1, kernel_sleep: 1}` (plus `fiber`/`close`). Measured on ruby 3.3.8 over 200k iterations: plain method call 24.4 ns, raw `Fiber.yield`/`resume` 91.1 ns, `sleep(0)` through the hook 163–167 ns — so the hook adds 72–76 ns, one `rb_funcall` plus a `rb_float_new` and the scheduler's own bookkeeping. Yielding through a scheduler costs roughly two raw fiber switches, which is why `sleep(0)` in Async is noticeably more expensive than `Fiber.yield`.

The source is 4.1 (`e83592ba14`) while the measurements ran on 3.3.8, whose `verify_interface` does not yet require `fiber_interrupt`.

</details>

## 七、和前后几篇的关系

- **第 6 篇**（[cont.c 解剖](/posts/ruby-fiber-c-internals/)）讲的是"切"：栈、`coroutine_transfer`、状态机。这一篇讲"切给谁"——调度器只是在 `Fiber.yield` 之上加了一层"等你的人会 resume 你"的约定。
- **第 7 篇**（[Scheduler 生态](/posts/ruby-fiber-ecosystem-rails-falcon/)）讲"哪些库真的会走钩子"。本篇的调用点表就是那篇的地基：只有列在这里的 C 路径会被接管，其余（C 扩展里的 `read(2)`、`libmysqlclient`）一律绕过。
- **第 1 篇**的切换基线在这里被延长了一格：`Fiber` 切换 → 加钩子 → Async 的一次 `sleep`。三档数字可以放在同一张表里比较。

## 参考

- CRuby：`scheduler.c`（桥）、`include/ruby/fiber/scheduler.h`（接口契约）、`io.c`、`thread.c`、`thread_sync.c`；commit `e83592ba14`
- [Fiber::Scheduler 文档](https://docs.ruby-lang.org/en/master/Fiber/Scheduler.html)
- 站内：[Ruby Fiber 的 C 层解剖](/posts/ruby-fiber-c-internals/)、[Fiber 生态实战](/posts/ruby-fiber-ecosystem-rails-falcon/)、[协程统一模型](/posts/coroutine-unified-model/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@e83592ba14`](https://github.com/ruby/ruby/tree/e83592ba14)（ruby 4.1.0dev）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `scheduler.c` | L409 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/scheduler.c#L409) |
| `scheduler.c` | L493 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/scheduler.c#L493) |
| `scheduler.c` | L503-L525 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/scheduler.c#L503-L525) |
| `scheduler.c` | L568-L579 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/scheduler.c#L568-L579) |
| `scheduler.c` | L632-L639 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/scheduler.c#L632-L639) |
| `io.c` | L1331 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/io.c#L1331) |
| `io.c` | L1516 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/io.c#L1516) |
| `io.c` | L1516-L1522 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/io.c#L1516-L1522) |
| `thread_sync.c` | L53 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/thread_sync.c#L53) |
| `thread_sync.c` | L247-L249 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/thread_sync.c#L247-L249) |
| `thread_sync.c` | L576 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/thread_sync.c#L576) |
| `include/ruby/fiber/scheduler.h` | L99 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/include/ruby/fiber/scheduler.h#L99) |
| `thread.c` | L448 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/thread.c#L448) |
| `thread.c` | L731-L744 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/thread.c#L731-L744) |
| `thread.c` | L1278 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/thread.c#L1278) |
| `scheduler.h` | L99 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/scheduler.h#L99) |

<!-- source-index:end -->
