---
title: "线程本地变量：每个线程一份的全局变量，以及它在 Fiber 与线程池里为什么会串"
date: 2026-12-17 14:00:00 +0800
categories: [ruby, internals]
tags: [thread-local, tls, concurrency, fiber, ruby, c, java, python]
description: >-
  线程本地变量让同名变量在每个线程里各有一份存储，读写不需要加锁。本文从 errno 讲到 C 的
  `_Thread_local`、Java 的 `ThreadLocal`、Python 的 `threading.local` 与 Ruby 里 `Thread.current[]`
  （fiber-local）和 `thread_variable_*`（thread-local）的区别，再拆 x86-64 上 TLS 块的 `%fs`/`%gs`
  访问与静态/动态模型，最后给出线程池、Fiber 与 async 场景下的串值修复清单和可复现探针。
---

> 实测环境：Ruby 3.3.8、GCC 16.2.1、Python 3.14.10（x86-64 Linux）。
> 相关：[CurrentAttributes](/posts/activesupport-current-attributes/)（Rails 自己造的执行上下文）、
> [Ruby Fiber 的 C 层解剖](/posts/ruby-fiber-c-internals/)、
> [Ruby Fiber 生态实战](/posts/ruby-fiber-ecosystem-rails-falcon/)。
> 注：这里的 TLS 是 **thread-local storage**，不是传输层安全（Transport Layer Security）。

线程本地变量（thread-local variable）是一个"名字全局共享、存储每线程私有"的变量：
所有线程看到同一个变量名，但读写落到各自线程的那一份上，因此**不需要锁**。
它等于给每个线程准备了一个全局变量，代价是这份状态变成了**隐式参数**——
函数签名里看不出来，线程复用、Fiber 切换、async 任务交错时最容易在这里出事故。

## TL;DR

- **语义**：同名变量每线程一份；线程 A 写入的值，线程 B 永远读不到。`errno` 是 C 库里的经典例子。
- **写法**：C11 `_Thread_local`、C++11 `thread_local`（GCC 扩展 `__thread`）；Java `ThreadLocal`；Python `threading.local`；Ruby 里要分清 `Thread.current[:k]`（**fiber-local**）与 `Thread#thread_variable_get/set`（thread-local）。
- **Rails 的 `CurrentAttributes` 不在 `Thread.current` 里**：它存在 `ExecutionContext`，由 `ActiveSupport::IsolatedExecutionState` 承载，默认隔离级别是 `:thread`，Fiber 并发服务要设成 `:fiber`。
- **底层**：每个线程有一块 TLS 块，x86-64 Linux 通过 `%fs` 段寄存器定位（macOS/Windows x64 用 `%gs`）。静态 TLS 是一次偏移访问（initial-exec/local-exec），`dlopen` 进来的库先用 general-dynamic 调 `__tls_get_addr`。
- **线程池必须清**：线程被复用，上一个请求/Job 的值会留给下一个。Java 在 `finally` 里 `remove()`，Ruby 在 `ensure` 里置 `nil` 或用框架的 `executor.wrap`。
- **async 场景线程不再等于逻辑任务**：Python 用 `contextvars`，Node 用 `AsyncLocalStorage`，Java 用 `ScopedValue`，Rails 设 `isolation_level = :fiber`。
- **Go 故意没有 TLS**：goroutine 会在 OS 线程间迁移，官方要求显式传 `context.Context`。

<details markdown="1">
<summary>English</summary>

A thread-local variable has one name shared by all threads but one storage slot per thread, so reads and writes need no lock. C uses `_Thread_local`, C++ `thread_local`, Java `ThreadLocal`, Python `threading.local`, and Ruby distinguishes `Thread.current[:k]` (fiber-local) from `thread_variable_get/set` (thread-local). Rails' `CurrentAttributes` is not stored in `Thread.current`; it lives in `ExecutionContext` on `IsolatedExecutionState`, `:thread` by default and `:fiber` for fiber servers. Under the hood each thread owns a TLS block addressed through `%fs` on x86-64 Linux (`%gs` on macOS/Windows); static TLS is one offset access while `dlopen`ed libraries use general-dynamic and `__tls_get_addr`. Because pooled threads are reused, values must be cleared (`remove()`, `ensure`, or `executor.wrap`), and async runtimes need context objects (`contextvars`, `AsyncLocalStorage`, `ScopedValue`) since one OS thread carries many logical tasks. Go deliberately offers no TLS because goroutines migrate across threads.

</details>

## 一、从 `errno` 说起：线程本地变量是"隐式参数"

假设一个库函数的接口是 `int parse(int fd)`，不能改签名，但又想让它记录"最近一次错误原因"。
用全局 `int last_error;` 的话，两个线程同时出错就会互相覆盖；加锁又只能保护写入，读到的仍可能是别的线程的错误。
线程本地变量正好解决这个矛盾：名字还是 `last_error`，但每个线程各有一份。

C 标准库的 `errno` 就是这个模式的化身——它通常是个宏，展开成取当前线程的错误号位置
（glibc 里是 `__errno_location()`，而不是一个普通的全局 `int`）。同样的历史问题还有
`strtok`、`rand`、`localtime`：它们返回或改写静态缓冲区，不可重入；`strtok_r`、`rand_r`、`localtime_r`
用显式传状态的方式修好了它们，而 `errno` 为了兼容性继续用线程本地存储。

它带来的收益和代价是同一枚硬币：

| 收益 | 代价 |
| --- | --- |
| 读写不需要锁，天然无数据竞争 | 状态是隐式参数，调用链上看不见 |
| 不改函数签名，老 API 也能线程安全 | 线程复用、Fiber、异步任务切换时容易残留或串值 |
| 每线程独立状态（RNG、arena、session、request id） | 测试时难以注入，生命周期和销毁顺序有坑 |

<details markdown="1">
<summary>English</summary>

A library with a fixed signature still needs per-call error state; a global would race across threads and a lock would not make reads belong to the caller. A thread-local gives each thread its own `last_error`. `errno` is the canonical C example: it is typically a macro expanding to a per-thread location (`__errno_location()` in glibc), not a plain global `int`. Non-reentrant functions such as `strtok`, `rand` and `localtime` share the same root cause and were fixed with explicit-state variants (`strtok_r`, `rand_r`, `localtime_r`), while `errno` kept the TLS approach for compatibility. The benefit is lock-free, race-free access without signature changes; the cost is hidden state that leaks across reused threads, fibers and async tasks.

</details>

## 二、各语言里长什么样

| 语言 | 机制 | 隔离粒度 | 退出/清理 |
| --- | --- | --- | --- |
| C11 / C++11 | `_Thread_local` / `thread_local`（GCC：`__thread`） | OS 线程 | C++ 非平凡类型在线程退出时析构 |
| Java | `ThreadLocal<T>`、`InheritableThreadLocal` | 线程 | 必须手动 `remove()`；线程池里尤其 |
| Python | `threading.local()` | OS 线程 | 线程退出自动丢弃；async 任务会串 |
| Python async | `contextvars.ContextVar` | 逻辑上下文/任务 | `reset(token)` 恢复 |
| Ruby | `Thread.current[:k]` | **Fiber** | Fiber 结束/切走就看不见 |
| Ruby | `Thread#thread_variable_get/set` | OS 线程 | 线程结束丢弃 |
| Node.js | `AsyncLocalStorage` | 异步调用链 | `run()` 回调结束恢复 |
| Rails | `IsolatedExecutionState` | `:thread` 或 `:fiber`（可配） | `ExecutionContext` push/pop |
| Go | 无内置 TLS | — | 显式 `context.Context` |

C 的写法（C11）：

```c
#include <stdio.h>
#include <pthread.h>

_Thread_local int counter = 0;   /* 每个线程各有一份，初始值来自 TLS 镜像 */

static void *worker(void *arg) {
    counter += 10;
    printf("thread: counter=%d\n", counter);
    return NULL;
}

int main(void) {
    counter = 5;
    pthread_t t;
    pthread_create(&t, NULL, worker, NULL);
    pthread_join(t, NULL);
    printf("main: counter=%d\n", counter);
    return 0;
}
```

输出是 `thread: counter=10` 和 `main: counter=5`——子线程的 `counter` 不是主线程 `5` 的拷贝，
而是从 TLS 初始镜像重新开始（`0 + 10`）。

C++ 里 `thread_local` 还能配合有构造/析构的类型：

```cpp
thread_local std::vector<int> buffer;  // 每线程构造一次，线程退出时析构
```

Java 的 `ThreadLocal` 是一个带弱引用 key 的 map 条目，存在 `Thread` 对象自己的 `ThreadLocalMap` 里：

```java
public final class RequestContext {
    private static final ThreadLocal<String> REQUEST_ID = new ThreadLocal<>();

    public static void set(String id) { REQUEST_ID.set(id); }
    public static String get() { return REQUEST_ID.get(); }
    public static void clear() { REQUEST_ID.remove(); }  // 线程池里必须调用
}
```

Python 的 `threading.local()` 按 OS 线程隔离：

```python
import threading

local = threading.local()

def handle(req_id):
    local.request_id = req_id   # 只有当前线程能看见
```

Python 的 async 场景要用 `contextvars` 才能按任务隔离：

```python
from contextvars import ContextVar

request_id = ContextVar("request_id", default=None)

token = request_id.set("r1")
try:
    ...
finally:
    request_id.reset(token)     # 恢复进入时的值
```

Node.js 是单线程事件循环，线程本地没有意义，等价物是按异步调用链传播的 `AsyncLocalStorage`：

```javascript
import { AsyncLocalStorage } from "node:async_hooks";

const als = new AsyncLocalStorage();

als.run({ requestId: "r1" }, () => {
  setImmediate(() => console.log(als.getStore()?.requestId)); // r1
});
```

Go 没有提供线程本地变量。goroutine 会被调度器在 OS 线程之间迁移，"线程本地"对 goroutine 不成立；
官方做法是把 `context.Context` 作为第一个参数显式传下去（`runtime.LockOSThread` 只用于绑定线程的场景，
并不提供语言级 TLS 变量）。

<details markdown="1">
<summary>English</summary>

C11 has `_Thread_local` (GCC also `__thread`); a thread's copy is initialized from the TLS image, not copied from the creating thread, which is why the worker prints `counter=10` while main prints `5`. C++ `thread_local` also runs constructors and destructors per thread. Java `ThreadLocal` stores values in a `ThreadLocalMap` owned by the `Thread` object, keyed by a weak reference; `remove()` in a `finally` is mandatory for pooled threads. Python's `threading.local()` is per OS thread and is therefore wrong for asyncio tasks sharing a thread word, where `contextvars.ContextVar` with `set`/`reset` is the right tool. Node.js has no threads in the request path; `AsyncLocalStorage` propagates a store along the async call chain. Go deliberately has no TLS: goroutines migrate between OS threads, so context is passed explicitly via `context.Context`.

</details>

## 三、Ruby 的坑：`Thread.current[:k]` 是 fiber-local，不是 thread-local

这是 Ruby 最容易被名字骗到的地方。`Thread.current[:request_id]` 看起来是"线程本地"，
但从 Ruby 1.9 起它就是 **fiber-local**：同一个线程里新建一个 Fiber，读不到外层写进去的值。
真正的线程级变量是 `thread_variable_get/set`：

```ruby
Thread.current[:request_id] = "r1"                    # fiber-local
Thread.current.thread_variable_set(:trace_id, "t1")   # thread-local

Fiber.new do
  p Thread.current[:request_id]                   # nil
  p Thread.current.thread_variable_get(:trace_id) # "t1"
end.resume
```

实测输出：

```text
nil
"t1"
```

- `Thread.current[]` / `[]=`：fiber-local，随 Fiber 隔离；CRuby 里对应 fiber 的局部存储表，[Fiber 的 C 层解剖](/posts/ruby-fiber-c-internals/)里能看到它和 `Fiber#[]` 共用同一套机制。
- `Thread#thread_variable_get/set`、`thread_variables`：线程级，同一线程的所有 Fiber 共享。
- 很多 gem 写 `Thread.current[:foo]` 其实想要的是"当前执行单元"的隔离——在 Fiber 并发下反而是更安全的默认值；
  但如果你确实要"同一线程里的所有 Fiber 共享一个计数器"，就必须用 `thread_variable_*`。

Rails 的 `Current` 两者都不用：它把值放在 `ExecutionContext` 的表里，
再由 `ActiveSupport::IsolatedExecutionState` 决定按线程还是按 Fiber 隔离。
默认是 `:thread`，所以 Fiber 并发的服务（Falcon + async）必须设：

```ruby
# config/application.rb
config.active_support.isolation_level = :fiber
```

否则同一线程里多个 Fiber 的 `Current` 会互相看见。详见
[CurrentAttributes](/posts/activesupport-current-attributes/) 与
[Fiber 生态实战](/posts/ruby-fiber-ecosystem-rails-falcon/)。

<details markdown="1">
<summary>English</summary>

Ruby's biggest naming trap: since Ruby 1.9, `Thread.current[:key]` is fiber-local, not thread-local. A new `Fiber` in the same thread sees `nil` for `Thread.current[:request_id]` but still sees `Thread.current.thread_variable_get(:trace_id)`. `thread_variable_get/set` and `thread_variables` are the real thread-level API. Rails' `Current` uses neither: values live in `ExecutionContext`, carried by `ActiveSupport::IsolatedExecutionState`, whose default level is `:thread`; fiber-based servers such as Falcon must set `config.active_support.isolation_level = :fiber` or sibling fibers in one thread will share `Current` state.

</details>

## 四、底层：TLS 块、`%fs`/`%gs` 与静态/动态模型

编译器和链接器把带 TLS 存储期的变量放进每个模块的 TLS 段：`.tdata` 放带初始值的，`.tbss` 放零初始化的，
每个线程创建时拿到一块自己的 TLS 块（TLS block）。运行时把**线程指针**（thread pointer）放在一个专用寄存器里，
访问 TLS 变量就是这个寄存器加偏移：

```asm
# gcc -O2 -S 在 x86-64 Linux 上访问 _Thread_local int tlsvar 的结果
movl    %fs:tlsvar@tpoff, %eax
```

各平台的线程指针寄存器不同：

| 平台 | 线程指针寄存器 |
| --- | --- |
| x86-64 Linux | `%fs` |
| x86-64 macOS | `%gs` |
| x86-64 Windows | `%gs`（TEB） |
| AArch64 Linux | `tpidr_el0` |

**静态 TLS 与动态 TLS**。ELF 为 TLS 访问定义了若干模型，常见的有：

- **local-exec / initial-exec**：偏移在链接或加载时就能确定，访问是一条带偏移的 `mov`，
  要求模块的 TLS 块在**静态 TLS 区域**里（主程序启动时就分配好）。`initial-exec` 更快，但通过 `dlopen`
  加载的库如果静态 TLS 余量不够，会报 `cannot allocate memory in static TLS block`。
- **general-dynamic**：共享库默认模型，访问时把"模块 ID + 模块内偏移"传给 `__tls_get_addr`，
  由动态加载器分配/查找当前线程的 TLS 块，必要时懒分配。多一次函数调用，换来 `dlopen` 自由。
- **local-dynamic**：在 general-dynamic 基础上缓存模块基址，适合同一模块内多次访问；
  部分新架构还有更快的 TLS descriptor（TLSDESC）形式。

除了语言内建的 TLS 变量，POSIX 还提供 `pthread_key_create` / `pthread_setspecific` / `pthread_getspecific`
作为动态键：键的数量有限（`PTHREAD_KEYS_MAX` 通常 1024），但能在线程退出时调用析构函数，
适合"运行时才知道要几个槽位"的库。C++ 的 `thread_local` 非平凡析构则通过 `__cxa_thread_atexit`
注册线程退出回调，顺序与构造相反但与其他线程本地对象之间不保证顺序。

<details markdown="1">
<summary>English</summary>

Each module gets a TLS segment (`.tdata` for initialized data, `.tbss` for zeroed), and every thread receives its own TLS block. Access is an offset from a dedicated thread-pointer register: `%fs` on x86-64 Linux, `%gs` on x86-64 macOS and Windows, `tpidr_el0` on AArch64 Linux; GCC emits `movl %fs:tlsvar@tpoff, %eax`. ELF defines TLS access models: local-exec/initial-exec fix the offset at link or load time and are a single offset access, but require space in the static TLS block (a `dlopen`ed library needing too much can fail with "cannot allocate memory in static TLS block"); general-dynamic passes a module ID and offset to `__tls_get_addr` at runtime and is the portable default for shared libraries; local-dynamic caches the module base, and newer targets use TLSDESC. POSIX `pthread_key_create` offers a bounded number of dynamic keys with thread-exit destructors; C++ `thread_local` destructors are registered per thread via `__cxa_thread_atexit`.

</details>

## 五、串值现场：线程池、Fiber 与 async

**线程池复用线程**。线程本地变量的生命周期跟着线程，不是跟着任务；线程池里的线程可以活几个小时，
上一个任务留下的值就是下一个任务的"惊喜"：

```ruby
# 常驻 worker：忘记清理时，下一个 job 会读到上一个 job 的 request_id
Thread.current[:request_id] = job.request_id
perform(job)
# 没有 ensure 清理 -> 下一个 job 的日志可能带错 request_id
```

修法是把设置与清理配对：用 `begin ... ensure`、中间件或框架的 wrap。
Rails 的 `ActionDispatch::Executor` 在 `to_run` 里 push 一个新的 `ExecutionContext`、在 `to_complete` 里 `clear_all` + pop；
Sidekiq 的 `JobLogger` 会把 `Thread.current[:sidekiq_context]` 在 `ensure` 里清掉
（见 [Sidekiq 内存分配与释放](/posts/sidekiq-memory-allocation-free-path/)）。
Java 的对应写法是：

```java
RequestContext.set(id);
try {
    handle();
} finally {
    RequestContext.clear();   // 不 remove，线程池线程的 ThreadLocalMap 就一直留着 value
}
```

`InheritableThreadLocal` 还要小心：它只在**创建 Thread 时**复制一次父线程的值，
线程池里的线程是预先创建并复用的，所以既不会继承当前任务的值，也不会自动清理；
同理，不要指望它把上下文传进线程池。

**Fiber / async**。一个 OS 线程上交错跑很多逻辑任务时，"线程本地"不再等于"任务本地"：

- **Ruby**：Fiber 之间彼此隔离 `Thread.current[]`；`CurrentAttributes` 等依赖 `IsolatedExecutionState` 的要设 `:fiber`。
- **Python**：asyncio 任务都跑在同一个线程，`threading.local()` 会让多个任务共享同一份属性；
  用 `contextvars.ContextVar`，`asyncio.create_task` 会复制当前 context。
- **Node.js**：用 `AsyncLocalStorage.run(store, fn)` 或 `als.enterWith(store)`，沿 Promise / 定时器传播。
- **Java**：`InheritableThreadLocal` 不等于 async 上下文；JDK 25 转正的 `ScopedValue` 提供有界生命周期的不可变上下文，
  配合结构化并发使用。
- **Go**：goroutine 没有线程绑定，显式传 `context.Context` 是唯一的正确做法。

<details markdown="1">
<summary>English</summary>

Pooled threads outlive tasks, so an uncleared value leaks into the next job; always pair set with `ensure`, a middleware, or an executor wrap. Rails' `ActionDispatch::Executor` pushes a fresh `ExecutionContext` in `to_run` and clears plus pops in `to_complete`; Sidekiq nils `Thread.current[:sidekiq_context]` in an `ensure`; Java must call `ThreadLocal.remove()` in a `finally` or the pooled thread's `ThreadLocalMap` keeps the value. `InheritableThreadLocal` copies only at thread creation, which is wrong for pre-created pool threads. When one OS thread runs many logical tasks, thread-local no longer means task-local: Ruby fibers isolate `Thread.current[]` and Rails needs `isolation_level = :fiber`; Python asyncio shares `threading.local()` across tasks and needs `contextvars`; Node uses `AsyncLocalStorage`; Java 25's `ScopedValue` provides bounded immutable context; Go passes `context.Context` explicitly.

</details>

## 六、可复现验证

**C（GCC 16.2.1，`gcc -std=c11 -pthread tls.c && ./a.out`）**：

```text
thread: counter=10
main: counter=5
```

**Python 3.14.10**：

```python
import threading

local = threading.local()
local.x = "main"

def worker():
    print("thread x:", getattr(local, "x", None))
    local.x = "worker"
    print("thread x after:", local.x)

t = threading.Thread(target=worker)
t.start()
t.join()
print("main x:", local.x)
```

```text
thread x: None
thread x after: worker
main x: main
```

**Ruby 3.3.8**：

```ruby
Thread.current[:a] = 1
t = Thread.current
t.thread_variable_set(:b, 2)
Fiber.new {
  puts "in fiber: a=#{Thread.current[:a].inspect} b=#{Thread.current.thread_variable_get(:b).inspect}"
}.resume
```

```text
in fiber: a=nil b=2
```

三个输出分别验证：线程间互不可见、初始值来自 TLS 镜像而不是拷贝、Ruby 的 `Thread.current[]` 是 fiber-local。

<details markdown="1">
<summary>English</summary>

The C probe prints `thread: counter=10` and `main: counter=5`, proving per-thread copies initialized from the TLS image. The Python probe prints `None`, `worker`, `main`, proving per-thread attributes. The Ruby probe prints `in fiber: a=nil b=2`, proving `Thread.current[]` is fiber-local while `thread_variable_*` is shared across fibers in the same thread.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 常驻 worker 读到上一个 Job 的 request id | 线程池复用线程，值没清 | `ensure` 里清理；用框架的 wrap/middleware；Java 用 `finally { remove(); }` |
| 同一线程的两个 Fiber 读到彼此的值 | 用了 `thread_variable_*` 想要隔离，或 `isolation_level = :thread` | 隔离用 `Thread.current[]`；Rails 设 `config.active_support.isolation_level = :fiber` |
| asyncio 任务间属性串了 | 用了 `threading.local()` | 换成 `contextvars.ContextVar`，用 `set`/`reset(token)` |
| `InheritableThreadLocal` 在线程池里失效 | 只在创建线程时复制父线程值 | 显式传值或用任务包装器设置/清理 |
| `dlopen` 报 `cannot allocate memory in static TLS block` | 插件用了 initial-exec 模型且静态 TLS 余量不足 | 用 general-dynamic 编译，或减少静态 TLS 使用 |
| 新线程里 `Current` / `Time.zone` 是空/默认值 | `IsolatedExecutionState` 不跨线程 | 显式传值，或在线程内 `executor.wrap`，用 `use_zone` 临时切换 |
| 想在函数间隐式传值 | 线程本地变量就是隐式参数 | 优先显式参数/context 对象；TLS 只用于签名固定或库级状态 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| A worker sees the previous job's request id | Pooled threads are reused and the value was not cleared | Clear in `ensure`, use middleware/executor wrap, or `remove()` in a Java `finally` |
| Two fibers in one thread see each other's value | Using `thread_variable_*` for isolation, or `isolation_level = :thread` | Isolate with `Thread.current[]`; set `config.active_support.isolation_level = :fiber` for Rails |
| asyncio tasks leak attributes | `threading.local()` is per thread | Use `contextvars.ContextVar` with `set`/`reset(token)` |
| `InheritableThreadLocal` fails with a pool | It only copies when a thread is created | Pass values explicitly or set/clear in a task wrapper |
| `dlopen` fails with `cannot allocate memory in static TLS block` | Plugin uses initial-exec and static TLS is exhausted | Build with general-dynamic or reduce static TLS |
| `Current` / `Time.zone` are empty or default in a new thread | `IsolatedExecutionState` is not shared across threads | Pass values explicitly, wrap in `executor.wrap`, use `use_zone` |
| Want implicit values across functions | Thread-locals are implicit parameters | Prefer explicit arguments or context objects; use TLS only for fixed signatures or library state |

</details>

## 参考

- [ELF Handling For Thread-Local Storage（Ulrich Drepper）](https://akkadia.org/drepper/tls.pdf)：TLS 模型与 `__tls_get_addr` 的原始说明。
- [`pthread_key_create(3)`](https://man7.org/linux/man-pages/man3/pthread_key_create.3.html)：动态 TLS 键与线程退出析构。
- [Java `ThreadLocal` API](https://docs.oracle.com/en/java/javase/25/docs/api/java.base/java/lang/ThreadLocal.html)：`ThreadLocal` 与 `remove()` 的语义。
- [Python `threading.local`](https://docs.python.org/3/library/threading.html#threading.local) 与 [`contextvars`](https://docs.python.org/3/library/contextvars.html)：线程本地与异步上下文的边界。
- [Ruby `Thread` 文档](https://docs.ruby-lang.org/en/master/Thread.html)：`[]`（fiber-local）与 `thread_variable_get/set`（thread-local）。
- [Node.js `AsyncLocalStorage`](https://nodejs.org/api/async_context.html)：异步调用链上的上下文传播。
- [Go blog: Contexts and structs](https://go.dev/blog/context-and-structs)：为什么 Go 用显式上下文而不是 TLS。
- 站内：[CurrentAttributes](/posts/activesupport-current-attributes/)、[Ruby Fiber 的 C 层解剖](/posts/ruby-fiber-c-internals/)、[Ruby Fiber 生态实战](/posts/ruby-fiber-ecosystem-rails-falcon/)、[Sidekiq 内存分配与释放](/posts/sidekiq-memory-allocation-free-path/)。
