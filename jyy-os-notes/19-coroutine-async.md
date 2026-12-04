# 19 · 异步编程模型：协程、Goroutine 与计算图

**一句话：** 线程太贵，于是要么把它做轻（协程），要么换一种方式描述计算图（事件与 Promise）。

> 视频：[19 - 协程、Goroutine、异步编程](https://www.bilibili.com/video/BV1dVRdBpEze/)
> 讲义：[lect19.md](https://jyywiki.cn/OS/2026/lect19.md)
> 专栏：[jyy 操作系统原理 2026](/learning/jyy-os/)

## TL;DR

- 出发点还是 workload：malloc 的观察是“小对象分配最频繁”，所以 slab + 线程本地缓存就够了；优化脱离 workload 就是耍流氓。
- 线程代价远大于函数调用，于是有两条路：**轻量化线程**（coroutine，只在 `yield` 时切换）和**描述计算图**（Promise/Future、async/await）。
- 纯用户态协程有一个致命缺点：一个 `sleep`/`read` 就阻塞所有协程。解法是 `O_NONBLOCK` + `EAGAIN` + `epoll`/`eventfd` 这类“设计成 fd”的机制。
- 把“阻塞写法的语法”翻译成“非阻塞 + yield”，再配一个每 CPU 一个的调度器，就是 goroutine。
- Go 的口号是“不要通过共享内存通信，而要通过通信共享内存”；JavaScript 则选了另一条路：禁止并行、禁止阻塞 I/O，用事件队列 + Promise + async/await 描述计算图。

## 1. 从 malloc 说起：先看 workload

讲义用 malloc/free 作为“脱离 workload 做优化就是耍流氓”的例子。观察是：**大对象分配后读写数量应当远大于它的大小**，否则本身就是 performance bug（申请 16MB 扫一遍就释放）。推论是小对象创建/分配最频繁：小对象是字符串、临时对象；中对象是容器；大对象生存期很长。实验表明几乎只要管好小对象，它的分配/回收 scalability 就是主要瓶颈。于是：

- 分配走 segregated lists（slab）：每个 slab 里的对象一样大，每个线程本地持有一些 slab，fast path 直接在线程本地完成（类比 sloppy counter，连全局读者都没有），slow path 才 `mmap()`。
- 回收是 O(1)，小对象回到自己线程的 slab。

讲义还引了 1995 年的 malloc 综述提醒：segregated free lists 1964 年就提出了，真正有价值的是理解真实程序行为，而不是重复“科研实践”。

## 2. 线程的代价与轻量化线程

线程要占资源：线程栈、内核里的数据结构（`/proc/[pid]/` 下的文件就是这些结构的投射），还有 pid 这类需要循环使用的编号；切换还要进内核。讲义的实验 `thread-cost` 通过反复创建线程、统计某个可计数的资源变化来估算一个线程的开销。

我们想要“随时随地”的并行计算，但 `spawn`/`join` 的代价远大于函数调用。方案 I 是轻量化线程，让 spawn/join 接近函数调用：

```text
t1 = spawn(f); t2 = spawn(g); t3 = spawn(h);
join(t1); join(t2); join(t3);
```

方案 II 是异步编程，改变执行模型，允许直接描述并行/并发的计算图：

```text
j1 = enqueue_job(f); j2 = enqueue_job(g); j3 = enqueue_job(h);
wait_job_complete(j1); wait_job_complete(j2); wait_job_complete(j3);
```

**用户空间线程。** 放弃中断驱动的上下文切换，保持 spawn/join，但只在 `yield` 时切到别的线程；只要编译器能封存函数运行时状态就行（类似闭包）。Python generator、C++20 coroutine 都是这个路子，代价是 nested yield 很难写。它本质上是个小“操作系统”模拟器：

```python
threads = [T_worker(i) for i in range(1000000)]
while True:
    random.choice(threads).send(None)
```

致命缺点是：长时间等待的系统调用无法并行。`sleep`、`read` 会阻塞所有线程。mutex_lock + yield 还会直接造成 AA 型死锁。

## 3. 异步 I/O 与 goroutine

解法是**异步 I/O**。`man 2 open` 里的 `O_NONBLOCK` 让系统调用不与 I/O 完成同步：`read` 可能返回已读字节数，也可能返回 `EAGAIN`——这时候就可以 `yield` 了。

### 关键代码 / 命令

```c
while (read_async(fd, buf, size) == -EAGAIN) {
  yield();
}
```

配套的 API 是 `epoll`（`man -P cat 7 epoll`），还有 `eventfd`、`timerfd`、`io_uring`。设计成 fd 就能被 epoll 监听：主循环 epoll，创建协程干活，eventfd 做同步。站在操作系统设计者的视角，这套东西很自然。

**Programming-language trick。** 程序员脑子里最舒服的仍是线程 + blocking I/O：

```c
sleep(1);                 // wait_until(T >= cur + 1s);
read(fd, buf, size);      // wait_until(fd has data);
```

让编译器把它改写成

```c
put_my_self_into_sleep(1); yield();
while (read_async(fd, buf, size) == -EAGAIN) { yield(); }
```

恭喜，你发明了 goroutine：每个 CPU 上一个 Go worker thread 做协程调度，用起来像线程，开销像协程。

Go 还带回了一个 UNIX 时代的好东西——管道。`(cat *.txt; cat *.cpp) | wc -l` 本身就是计算图加生产者-消费者同步，于是有了 channel：

```go
done := make(chan int)
for i := 0; i < n; i++ {
    go func(i int) { /* 算第 i 块 */; done <- i }(i)
}
for i := 0; i < n; i++ { <-done }
```

> Do not communicate by sharing memory; instead, share memory by communicating. —— *Effective Go*

讲义的解释是：信号量/条件变量实现了同步，但没实现“通信”，数据传递完全靠手工，漏一把锁就错。channel 把同步和传递合成一个动作。实验 `mandelbrot-go` 用多个 goroutine 按行分块算 Mandelbrot，通过 `done` channel 汇报，monitor 用 `select` 同时监听完成信号和定时器实现实时预览，最后由 `finish` channel 通知主线程退出。

## 4. 另一条路：事件、Promise 与 async/await

1995 年 Brendan Eich 用 10 天糅合 C、Java、Scheme、Self 造出 JavaScript。Web 1.0 时代是 HTTP、HTML、`<font>`、`<table>`；XMLHttpRequest（约 1999，注意当时后端 Java 用 XML）让网页能“后台刷新”，jQuery（2006）的 `$` 给出了 DOM 查询这个编程抽象（今天就是 `document.querySelector`）。

JavaScript 要面对并发，但它选择了最简单的模型——**event-based concurrency**：

- 禁止任何计算节点并行；
- 没有任何 blocking I/O；
- 所有 event handler 按顺序执行，run to completion；网络请求、`sleep` 都只是往队列里插入一个新事件（计算图中的一个节点）。

异步回调（callback）在事件完成时排队调用 `success`/`error`，动态地往计算图里加节点：

```js
$.ajax({ url: '/api/user', success: function(user) {
  $.ajax({ url: `/api/user/${user.id}/friends`, success: function(friends) {
    $.ajax({ url: `/api/friend/${friends[0].id}`, /* ... */ });
  }});
}});
```

A → B → C 的顺序逻辑被硬拆成几段，这就是“回调地狱（callback hell）”。

**Promise** 把“未来会完成的节点”变成一等对象：

```js
Promise.all([
  fetch('/a').then(r => r.json()),
  fetch('/b').then(r => r.json()),
]).then(/* succeeded */).catch(/* error handling, 也能接住 fetch 里的异常 */);
```

注意 `Promise.all()` 会立即返回一个新的 Promise。

**async/await** 是语法糖，用同步写法表达异步流程：`async function f()` 等价于返回 `new Promise(...)` 的函数，`await f()` 等价于 `Promise.resolve(f()).then(...)`。

```js
async function fetchData(token) {
  const response = await fetch(`/api/submissions/?token=${token}`);
  return response.json();
}
await Promise.all([fetchData('1234'), fetchData('5678')]);
```

ES6（ECMAScript 2015）之后生态起飞：Angular/React/Vue、Express/Next/Nest、Electron 和 vscode、Ink 和 Claude Code、React Native、asm.js 与 WebAssembly。

## 自测

1. 为什么“只在 yield 时切换”的协程实现不了真正的并行？
   <details><summary>答案</summary>

   因为同一时刻只有一个执行流在跑，切换点由程序显式 `yield` 决定，操作系统看不到这些“线程”，也没法在它们之间做抢占式调度。所以多个协程只能在一个 CPU 核上交错执行；一个协程里的阻塞系统调用（`sleep`、`read`）会把整个进程挂住，其他协程都动不了。

   </details>

2. `O_NONBLOCK` + `EAGAIN` 解决了什么问题？为什么还需要 `epoll`？
   <details><summary>答案</summary>

   `O_NONBLOCK` 让 `read`/`write` 立刻返回而不是阻塞，返回 `EAGAIN` 时就说明数据没到，可以 `yield` 让出执行流，从而不让一个 I/O 拖住所有协程。但“什么时候数据会到”需要被通知，`epoll` 就是用来同时等待一批 fd 的可读/可写事件，避免对所有 fd 轮询。`eventfd`、`timerfd`、`io_uring` 都是把“事件”做成 fd 以便被 epoll 统一管理。

   </details>

3. goroutine 与用户态协程的关键差别是什么？
   <details><summary>答案</summary>

   goroutine 由运行时（每个 CPU 一个 worker thread）调度，遇到阻塞系统调用时运行时会把这个 goroutine 换下、让别的 goroutine 继续跑，所以对外表现为“像线程一样可阻塞”，不需要程序员手写 `yield`。用户态协程没有这层运行时和异步 I/O 支持，阻塞调用会卡住整个进程，且 nested yield 难以实现。

   </details>

4. JavaScript 的 event-based 模型为什么能避免数据竞争？代价是什么？
   <details><summary>答案</summary>

   因为它禁止计算节点并行：所有 handler 在同一个线程上 run-to-completion 地顺序执行，任意两个 handler 不会同时访问内存，自然没有 data race。代价是无法利用多核做计算并行（只能靠 Worker 等机制），而且任何阻塞 I/O 都会卡死整个事件循环，所以必须全程异步回调/Promise。

   </details>

5. `Promise.all()` 和依次 `await` 两个请求有什么区别？
   <details><summary>答案</summary>

   `Promise.all` 立即返回一个新的 Promise，内部两个 `fetch` 同时发起，总耗时约等于较慢的那个；依次 `await` 则是串行，总耗时是两者之和。`Promise.all` 在任一失败时整体 reject，且返回的新 Promise 不会因为其中一个先完成而提前完成。

   </details>

## 与实验 / 前后讲的关系

- 18 讲用 sloppy counter、`thread_local` 降低同步开销；本讲进一步质疑线程本身的开销，把“轻量执行流 + 显式调度”做成编程模型。
- 与 lab：本讲对应 M3、M6、M7。如果实验里需要一边等 I/O 一边推进别的任务，`O_NONBLOCK` + `EAGAIN` + `epoll`（以及 `eventfd`、`timerfd` 这类“把事件做成 fd”的机制）就是讲义给出的手段；M6 的计算图调度也正好对应本讲的 spawn/join 与 job 队列两种写法。
- 20 讲继续往下压：从“一个 CPU 上很多轻量线程”走到“一个指令流管很多 SIMT 线程”。
- 讲义阅读材料没有指定章节；goroutine 部分可对照 Go 官方 *Effective Go* 的 Concurrency 一节。