# 12 · 并发编程：把交错执行收束成确定的答案

**一句话：** 并发流可以是进程、事件或线程，但只要有**共享变量**，执行顺序就变成程序的一部分；同步（信号量、互斥锁）的作用是把"所有可能的交错"删到只剩安全的那几条轨迹，而并行的收益上限由 Amdahl 定律和缓存一致性决定。

> 教材：CS:APP3e 第 12 章 Concurrent Programming（12.1–12.8）
> 讲义：[`23-concprog.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/23-concprog.pdf) [`24-sync-basic.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/24-sync-basic.pdf) [`25-sync-advanced.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/25-sync-advanced.pdf) [`26-parallelism.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/26-parallelism.pdf)（第 23–26 讲，2015-11-17 / 11-19 / 11-24 / 12-01）
> 视频：[15-213 Fall 2015 录像](https://scs.hosted.panopto.com/Panopto/Pages/Sessions/List.aspx#folderID=%22b96d90ae-9871-4fae-91e2-b1627b43e25e%22)
> 专栏：[CS:APP 双语笔记](/learning/csapp/)
> LAB：[Proxy Lab](https://csapp.cs.cmu.edu/3e/proxylab.pdf)

## TL;DR

- 并发流的三种来源：进程（内核替你交错，地址空间私有）、事件（你手动交错，共享地址空间）、线程（内核交错 + 共享地址空间，两者的混合体）
- `cnt++` 不是一条指令，而是 `L`（`movq cnt(%rip),%rdx`）、`U`（`addq $1,%rdx`）、`S`（`movq %rdx,cnt(%rip)`）三步；两个线程各加一万次，讲义实测出现 `BOOM! cnt=13051`
- 进度图把两个线程的指令序列当坐标轴：临界区在图上是一个矩形区域（unsafe region），轨迹进不去才算正确；信号量用不变式 `s >= 0` 造出一个包住它的 forbidden region
- 生产者-消费者要三个信号量：`mutex`（护缓冲区）、`slots`（初值 n）、`items`（初值 0）；`P` 的顺序写反就会"攥着锁睡觉"，直接死锁
- 死锁的根因是循环等待：两个线程以相反顺序拿两把锁，进度图上出现死锁区域；**按同一顺序获取**即可消除，释放顺序无所谓
- 并行求和（n = 2^31，讲义实测）：单线程基线都是 5.36 s；8 线程时全局加锁 536 s（越加核越慢）、写全局数组 1.64 s、写局部变量 0.32 s——锁的同步开销与缓存行争用都能用秒量出来

<details markdown="1">
<summary>English</summary>

- Concurrency has three sources: processes (the kernel interleaves for you, private address spaces), events (you interleave by hand, one shared address space), and threads (kernel interleaving plus a shared address space — a hybrid of the two)
- `cnt++` is not one instruction but three: `L` (`movq cnt(%rip),%rdx`), `U` (`addq $1,%rdx`), `S` (`movq %rdx,cnt(%rip)`); with two threads adding ten thousand times each, the lecture measures `BOOM! cnt=13051`
- A progress graph uses the two threads' instruction sequences as axes: the critical section becomes a rectangle (the unsafe region), and a trajectory is correct only if it never enters it; a semaphore's invariant `s >= 0` creates a forbidden region that encloses it
- Producer-consumer needs three semaphores: `mutex` (guards the buffer), `slots` (initially n), and `items` (initially 0); writing the two `P` operations in the wrong order makes a thread sleep while holding the lock, which deadlocks
- Deadlock comes from circular waiting: two threads acquire two locks in opposite orders and a deadlock region appears in the progress graph; **acquiring in the same order** eliminates it, while release order does not matter
- Parallel summation (n = 2^31, measured in the lecture): every version starts from the same 5.36 s single-thread baseline; on 8 threads the global-lock version costs 536 s (more cores, slower), the global-array version 1.64 s, and the local-variable version 0.32 s — both lock overhead and cache-line contention are measurable in seconds

</details>

## 1. 基于进程的并发（12.1）

最简单的并发服务器是每次 `accept` 之后 `fork` 一个子进程去服务。两处 `close` 是必须的：子进程关掉**继承来的** `listenfd`，父进程关掉 `connfd`（内核按引用计数管 socket，`fork` 后 `refcnt(connfd) = 2`，不关连接就一直开着）。另一处是回收：父进程用 `SIGCHLD` 处理函数收尸，而且必须写成循环 `while (waitpid(-1, 0, WNOHANG) > 0);`——信号处理函数是另一条并发流，它与主流程交错，可能在你查表的时候又有子进程退出，只 `waitpid` 一次会留下僵尸。

进程版的共享模型很干净：描述符**不**共享，打开文件表共享，全局变量**不**共享。所以"不容易意外共享"是它的优点，代价是 `fork`/`waitpid` 的控制开销（讲义给的 Linux 数字：创建加回收一个进程约 20K 周期，线程约 10K 周期或更少），以及跨进程共享数据必须上 IPC——命名管道（FIFO）、System V 共享内存与信号量。

<details markdown="1">
<summary>English</summary>

The simplest concurrent server `fork`s a child per `accept`. Two `close` calls are mandatory: the child closes the **inherited** `listenfd`, and the parent closes `connfd` (the kernel reference-counts sockets, so `refcnt(connfd) = 2` after `fork`, and the connection stays open until both are closed). The other necessity is reaping: the parent installs a `SIGCHLD` handler, and it must loop — `while (waitpid(-1, 0, WNOHANG) > 0);` — because a signal handler is another concurrent flow interleaved with the main one; a child may exit while you are looking elsewhere, and a single `waitpid` leaves zombies.

The process model's sharing story is clean: descriptors are **not** shared, the open file table is, global variables are **not**. So "hard to share by accident" is the upside; the price is the control overhead of `fork`/`waitpid` (the lecture's Linux numbers: about 20K cycles to create and reap a process, about 10K or less for a thread) plus IPC — named pipes (FIFOs), System V shared memory and semaphores — whenever processes must share data.

</details>

## 2. 基于 I/O 多路复用的并发（12.2）

事件驱动服务器维护一个活跃连接数组（`connfd` 的集合），然后循环：用 `select` 或 `epoll` 找出哪些描述符有输入待处理，`listenfd` 有输入就 `accept` 并把新 `connfd` 加进数组，其余有输入的逐个服务。程序只有一个逻辑控制流，地址空间也只有一份。

它的强项是开销：没有进程或线程切换，`select` 一个调用就能问完所有描述符，讲义说这是高性能 Web 服务器与搜索引擎的选择（Node.js、nginx、Tornado），而且因为只有一条流，可以直接用 `gdb` 单步。弱项有三个：代码比前两种复杂得多；**很难做细粒度并发**——一次 `read` 可能只读到半个 HTTP 头，剩下的必须靠状态机记住"这个连接读到哪了"；以及单线程结构**吃不到多核**。

<details markdown="1">
<summary>English</summary>

An event-driven server keeps an array of active connections (a set of `connfd`s) and loops: use `select` or `epoll` to find which descriptors have pending input, `accept` and append a new `connfd` when `listenfd` has input, and service each ready connection in turn. The program has exactly one logical control flow and one address space.

Its strength is overhead: no process or thread switches, one `select` call interrogates every descriptor, and the lecture calls this the design of choice for high-performance Web servers and search engines (Node.js, nginx, Tornado); with a single flow you can also single-step in `gdb`. Its three weaknesses: the code is far more complex than the other two designs; **fine-grained concurrency is hard** — one `read` may deliver half an HTTP header and the rest must be remembered by an explicit state machine; and a single thread of control **cannot use multiple cores**.

</details>

## 3. 基于线程的并发（12.3）

线程版服务器和进程版几乎同构，只是把 `fork` 换成 `pthread_create`。关键细节有三条：`connfd` 必须**在堆上**传进去（`connfdp = Malloc(sizeof(int)); *connfdp = Accept(...)`），直接把主线程栈上 `connfd` 的地址传进线程是致命的竞争；线程例程第一件事是把值取出来并 `Free` 掉那个参数（`int connfd = *((int *)vargp); Free(vargp);`）；线程要 `Pthread_detach(pthread_self())`，否则它一直是 joinable，终止后资源无人回收，服务器跑久了就泄漏。

线程例程的签名是 `void *routine(void *arg)`：参数与返回值都是 `void *`，所以传整数要强转，传结构体指针要保证生命周期覆盖线程的使用期。线程与进程的差别一句话说清：线程共享全部代码和数据（只剩各自的栈），进程通常不共享；线程更便宜，但"数据能随便共享"既是它最大的优点也是最大的缺点。

<details markdown="1">
<summary>English</summary>

The thread-based server is almost isomorphic to the process one, with `pthread_create` in place of `fork`. Three details matter: `connfd` must be passed **on the heap** (`connfdp = Malloc(sizeof(int)); *connfdp = Accept(...)`), because handing the address of a stack variable in the main thread to a thread is a deadly race; the thread routine's first act is to copy the value out and `Free` the argument (`int connfd = *((int *)vargp); Free(vargp);`); and the thread must call `Pthread_detach(pthread_self())`, or it stays joinable, its resources are never reclaimed after termination, and a long-running server leaks.

A thread routine's signature is `void *routine(void *arg)`: both argument and return value are `void *`, so integers need a cast and struct pointers must outlive the thread's use of them. The thread-versus-process difference in one sentence: threads share all code and data (only their stacks are private) while processes normally do not; threads are cheaper, and "data is easy to share" is at once their greatest strength and their greatest weakness.

</details>

## 4. 线程内存模型与共享变量（12.4）

概念模型：每个线程有自己的线程上下文（线程 ID、栈、栈指针、PC、条件码、通用寄存器），共享进程剩下的部分（代码、数据、堆、共享库、打开的文件、已安装的信号处理函数）。但这个模型**没有被严格实施**：寄存器确实各自独立，可任何线程都能读写别人的栈——概念与实现的这点错位正是错误的来源。

于是一个变量是否"共享"不能靠"全局变量共享、栈变量私有"来判断，得看**有多少线程引用了它的实例**。全局变量在虚拟内存里只有一份；非 `static` 的局部变量每个线程栈各一份；局部 `static` 变量只有一份（在 `.data` 里）。讲义那个 `sharing.c` 的分析结果：`ptr`、`cnt`（局部 `static`）、`msgs`（主线程栈上，但被 `ptr` 间接引用）是共享的，`i` 和 `myid` 不是。

<details markdown="1">
<summary>English</summary>

The conceptual model: each thread has its own thread context (thread ID, stack, stack pointer, PC, condition codes, general-purpose registers) and shares the rest of the process (code, data, heap, shared libraries, open files, installed handlers). But this model is **not strictly enforced**: registers really are private, yet any thread can read and write another thread's stack — that mismatch between concept and implementation is a major source of errors.

So whether a variable is "shared" cannot be decided by "globals are shared, stack variables are private"; you must ask **how many threads reference an instance of it**. A global variable has exactly one instance in virtual memory; a non-`static` local has one instance per thread stack; a local `static` has exactly one instance (in `.data`). The lecture's analysis of `sharing.c`: `ptr`, `cnt` (a local `static`), and `msgs` (on the main thread's stack but referenced indirectly through `ptr`) are shared, while `i` and `myid` are not.

</details>

## 5. 信号量、进度图与互斥（12.5.1–12.5.4）

`badcnt.c` 里两个线程各执行一万次 `cnt++`（`cnt` 是 `volatile long`），结果有时是 `OK cnt=20000`，有时是 `BOOM! cnt=13051`。原因在汇编里：`cnt++` 展开成 `L`/`U`/`S` 三步，而"任何顺序一致的交错都合法"，于是两次自增可能只加了一次。

进度图把这件事画出来：两条轴分别是两个线程的指令顺序，图上一个点 `(Inst1, Inst2)` 是一个执行状态，一条**轨迹**是一串合法的状态转移。把 `L`、`U`、`S` 圈起来就是关于 `cnt` 的临界区；两个线程的临界区在图上叠成的矩形就是 **unsafe region**，轨迹一旦进入，结果就错。定义：轨迹不进任何 unsafe region 就叫安全，而关于 `cnt` 正确**当且仅当**轨迹安全。

信号量是 Dijkstra 的非负全局整数，只有两个操作：`P(s)` 在 `s` 非零时原子地减一并返回，在 `s` 为零时挂起线程直到被 `V` 唤醒；`V(s)` 原子地加一，并唤醒恰好一个在 `P` 上等待的线程。不变式 `s >= 0` 永远成立。C 接口是 `sem_init(&s, 0, val)`、`sem_wait`（=P）、`sem_post`（=V），教材再包一层 `P`/`V`。

把 `mutex` 初始化为 1，用 `P(&mutex)`/`V(&mutex)` 包住 `cnt++`，就在进度图上造出一个 forbidden region：它的边界由 `s >= 0` 决定，正好把 unsafe region 整个包住，任何轨迹都进不去。代价很真实——讲义直接标注 `goodcnt` 比 `badcnt` 慢好几个数量级。

<details markdown="1">
<summary>English</summary>

In `badcnt.c` two threads each run `cnt++` ten thousand times (`cnt` is `volatile long`), and the result is sometimes `OK cnt=20000` and sometimes `BOOM! cnt=13051`. The assembly explains it: `cnt++` expands to `L`/`U`/`S`, and "any sequentially consistent interleaving is possible", so two increments can add one.

A progress graph draws this out: one axis per thread's instruction order, a point `(Inst1, Inst2)` is an execution state, and a **trajectory** is a sequence of legal state transitions. Circling `L`, `U`, `S` gives the critical section with respect to `cnt`; the rectangle where the two threads' critical sections overlap is the **unsafe region**, and a trajectory that enters it produces the wrong result. By definition a trajectory is safe iff it enters no unsafe region, and a trajectory is correct with respect to `cnt` **iff** it is safe.

A semaphore is Dijkstra's non-negative global integer with two operations: `P(s)` atomically decrements `s` and returns if `s` is nonzero, and suspends the thread until a `V` restarts it if `s` is zero; `V(s)` atomically increments `s` and restarts exactly one thread blocked in `P`. The invariant `s >= 0` always holds. The C interface is `sem_init(&s, 0, val)`, `sem_wait` (=P), and `sem_post` (=V), with the textbook adding `P`/`V` wrappers.

Initializing `mutex` to 1 and wrapping `cnt++` in `P(&mutex)`/`V(&mutex)` creates a forbidden region in the progress graph: its boundary follows from `s >= 0`, it encloses the unsafe region completely, and no trajectory can enter it. The price is real — the lecture labels `goodcnt` as orders of magnitude slower than `badcnt`.

</details>

## 6. 生产者-消费者、sbuf 与预线程化（12.5.4–12.5.5）

有界缓冲区需要**三个**信号量：`mutex` 保护缓冲区本身，`slots` 计可用空位（初值 n），`items` 计已有条目（初值 0）。插入是 `P(slots)` → `P(mutex)` → 写入 → `V(mutex)` → `V(items)`，取出对称。两个 `P` 的顺序不能换：反过来先拿 `mutex` 再等 `slots`，缓冲区满时生产者会**攥着锁睡觉**，消费者永远拿不到锁去腾空间，直接死锁。

```c
/* pc.c -- gcc -Og -pthread -o pc pc.c && ./pc
 * 2 producers insert 4 items each, 2 consumers take 4 each, 4 slots */
#include <stdio.h>
#include <semaphore.h>
#include <pthread.h>

#define N 4
#define NITEMS 4
#define NPROD 2
#define NCONS 2

static int buf[N], front = 0, rear = 0;
static sem_t mutex, slots, items;      /* 1 mutex + 2 counting semaphores */

static void sbuf_insert(int item)
{
    sem_wait(&slots);                  /* P: wait for a free slot */
    sem_wait(&mutex);                  /* P: lock the buffer */
    buf[(++rear) % N] = item;
    sem_post(&mutex);                  /* V: unlock */
    sem_post(&items);                  /* V: announce one item */
}

static int sbuf_remove(void)
{
    int item;
    sem_wait(&items);                  /* P: wait for an item */
    sem_wait(&mutex);
    item = buf[(++front) % N];
    sem_post(&mutex);
    sem_post(&slots);                  /* V: announce one free slot */
    return item;
}

static void *producer(void *vargp)
{
    long id = (long)vargp, i;
    for (i = 0; i < NITEMS; i++)
        sbuf_insert((int)(id * 100 + i));
    return NULL;
}

static void *consumer(void *vargp)
{
    int i, item;
    (void)vargp;
    for (i = 0; i < NPROD * NITEMS / NCONS; i++) {
        item = sbuf_remove();
        printf("consumed %d\n", item);
    }
    return NULL;
}

int main(void)
{
    pthread_t pid[NPROD], cid[NCONS];
    long i;

    sem_init(&mutex, 0, 1);
    sem_init(&slots, 0, N);
    sem_init(&items, 0, 0);

    for (i = 0; i < NPROD; i++) pthread_create(&pid[i], NULL, producer, (void *)i);
    for (i = 0; i < NCONS; i++) pthread_create(&cid[i], NULL, consumer, (void *)i);
    for (i = 0; i < NPROD; i++) pthread_join(pid[i], NULL);
    for (i = 0; i < NCONS; i++) pthread_join(cid[i], NULL);
    return 0;
}
```

本机实测（`gcc (GCC) 16.2.1`）：8 条消费记录一条不差、无重复，但**顺序由调度决定**——连跑三次，两次是 `0 2 3 100 1 101 102 103`，一次恰好是插入顺序 `0 1 2 3 100 101 102 103`。正确性只由信号量保证，输出顺序不属于契约。

预线程化服务器把这个缓冲区放进服务器：主线程 `accept` 之后只做 `sbuf_insert(&sbuf, connfd)`，N 个 worker 线程循环 `sbuf_remove` 然后服务。共享的计数字节数这类状态，用 `static pthread_once_t once = PTHREAD_ONCE_INIT;` 加 `Pthread_once(&once, init)` 保证只初始化一次——这就是下面第 8 节"一次性初始化"的实例。

<details markdown="1">
<summary>English</summary>

A bounded buffer needs **three** semaphores: `mutex` guards the buffer itself, `slots` counts free slots (initially n), and `items` counts available items (initially 0). Insertion is `P(slots)` → `P(mutex)` → write → `V(mutex)` → `V(items)`, and removal is symmetric. The order of the two `P` operations is not negotiable: taking `mutex` first and then waiting on `slots` makes a producer sleep **while holding the lock**, so no consumer can ever get in to free a slot — a straight deadlock.

```c
/* pc.c -- gcc -Og -pthread -o pc pc.c && ./pc
 * 2 producers insert 4 items each, 2 consumers take 4 each, 4 slots */
#include <stdio.h>
#include <semaphore.h>
#include <pthread.h>

#define N 4
#define NITEMS 4
#define NPROD 2
#define NCONS 2

static int buf[N], front = 0, rear = 0;
static sem_t mutex, slots, items;      /* 1 mutex + 2 counting semaphores */

static void sbuf_insert(int item)
{
    sem_wait(&slots);                  /* P: wait for a free slot */
    sem_wait(&mutex);                  /* P: lock the buffer */
    buf[(++rear) % N] = item;
    sem_post(&mutex);                  /* V: unlock */
    sem_post(&items);                  /* V: announce one item */
}

static int sbuf_remove(void)
{
    int item;
    sem_wait(&items);                  /* P: wait for an item */
    sem_wait(&mutex);
    item = buf[(++front) % N];
    sem_post(&mutex);
    sem_post(&slots);                  /* V: announce one free slot */
    return item;
}

static void *producer(void *vargp)
{
    long id = (long)vargp, i;
    for (i = 0; i < NITEMS; i++)
        sbuf_insert((int)(id * 100 + i));
    return NULL;
}

static void *consumer(void *vargp)
{
    int i, item;
    (void)vargp;
    for (i = 0; i < NPROD * NITEMS / NCONS; i++) {
        item = sbuf_remove();
        printf("consumed %d\n", item);
    }
    return NULL;
}

int main(void)
{
    pthread_t pid[NPROD], cid[NCONS];
    long i;

    sem_init(&mutex, 0, 1);
    sem_init(&slots, 0, N);
    sem_init(&items, 0, 0);

    for (i = 0; i < NPROD; i++) pthread_create(&pid[i], NULL, producer, (void *)i);
    for (i = 0; i < NCONS; i++) pthread_create(&cid[i], NULL, consumer, (void *)i);
    for (i = 0; i < NPROD; i++) pthread_join(pid[i], NULL);
    for (i = 0; i < NCONS; i++) pthread_join(cid[i], NULL);
    return 0;
}
```

Measured locally (`gcc (GCC) 16.2.1`): all 8 consumed records appear exactly once, but the **order is up to the scheduler** — three consecutive runs gave `0 2 3 100 1 101 102 103` twice and the insertion order `0 1 2 3 100 101 102 103` once. Correctness is guaranteed only by the semaphores; output order is not part of the contract.

Prethreading puts this buffer inside the server: the main thread `accept`s and then only `sbuf_insert(&sbuf, connfd)`, while N worker threads loop on `sbuf_remove` and serve. Shared state such as a byte counter is initialized exactly once with `static pthread_once_t once = PTHREAD_ONCE_INIT;` plus `Pthread_once(&once, init)` — an instance of the one-time initialization discussed in Section 8.

</details>

## 7. 线程用于并行：分解、加速比与缓存（12.6）

并行求和是最小可用的例子：把 `1…n-1` 切成 t 段，每段 `n/t` 个元素，每个线程算一段。三种写法差出三个数量级（讲义在 Shark 机器上测，Intel Xeon E5520 @ 2.27 GHz、8 核、每核 2 路超线程，n = 2^31）：

| 写法 | 1 | 2 | 4 | 8 | 16 线程 |
| --- | --- | --- | --- | --- | --- |
| `psum-mutex`（全局变量加锁） | 51 s | 456 s | 790 s | 536 s | 681 s |
| `psum-array`（写全局数组 `psum[myid]`） | 5.36 s | 4.24 s | 2.54 s | 1.64 s | 0.94 s |
| `psum-local`（局部变量，最后一次写回） | 1.98 s | 1.14 s | 0.60 s | 0.32 s | 0.33 s |

三行的教训分别是：锁把并行变成串行（临界区里只有一次加法，同步开销压倒一切，多核反而更慢）；写同一个数组的不同元素仍然互相拖累——8 个 `long` 正好 64 字节，落在**同一条缓存行**里，一个核写就让其他核的副本失效（讲义没有用"伪共享"这个词，它只把原因说成"减少内存引用"）；局部变量版本才接近线性。

量化的两个定义：加速比 `S_p = T_1 / T_p`，效率 `E_p = S_p / p`。`psum-local` 的 1/2/4/8/16 线程对应 `S_p = 1 / 1.74 / 3.30 / 6.19 / 6.00`、`E_p = 100% / 87% / 82% / 77% / 75%`（16 线程只有 8 核，所以第 16 行是超线程的收益递减）。Amdahl 定律给出上限：可加速部分占比 p、加速 k 倍时 `T_k = pT/k + (1−p)T`，`k → ∞` 时 `T_∞ = (1−p)T`；讲义算例 `T = 10, p = 0.9, k = 9` 只得到 2.0，而极限是 1.0。**强扩展**是固定问题规模加核（上表就是），**弱扩展**是每核工作量固定、问题规模随核数变大——26 讲只算强扩展的加速比与效率，弱扩展是同一个公式换定义。

并行快排把这些结论用上了：子问题小到阈值就串行排，否则 `partition` 之后派两个任务；讲义实测 2^27 个随机数最好 6.84X。Amdahl 解释了上限——顶层 `partition` 串行不可加速，第 k 层最多 2^(k-1) 倍。

<details markdown="1">
<summary>English</summary>

Parallel summation is the smallest useful example: split `1…n-1` into t ranges of `n/t` elements and give each thread one range. Three versions differ by three orders of magnitude (measured by the lecture on a Shark machine: Intel Xeon E5520 @ 2.27 GHz, 8 cores, 2-way hyperthreading each, n = 2^31):

| Version | 1 | 2 | 4 | 8 | 16 threads |
| --- | --- | --- | --- | --- | --- |
| `psum-mutex` (lock around a global variable) | 51 s | 456 s | 790 s | 536 s | 681 s |
| `psum-array` (write `psum[myid]` in a global array) | 5.36 s | 4.24 s | 2.54 s | 1.64 s | 0.94 s |
| `psum-local` (local variable, written back once) | 1.98 s | 1.14 s | 0.60 s | 0.32 s | 0.33 s |

The three lessons: a lock serializes the work (the critical section holds a single addition, so synchronization cost dominates and more cores make it slower); writing distinct elements of one array still drags the cores down — 8 `long`s are exactly 64 bytes, so they share **one cache line**, and one core's write invalidates the others' copies (the lecture never uses the term "false sharing" — it attributes the win to "reducing memory references"); only the local-variable version scales near linearly.

Two quantitative definitions: speedup `S_p = T_1 / T_p` and efficiency `E_p = S_p / p`. For `psum-local`, 1/2/4/8/16 threads give `S_p = 1 / 1.74 / 3.30 / 6.19 / 6.00` and `E_p = 100% / 87% / 82% / 77% / 75%` (16 threads on 8 cores shows hyperthreading's diminishing return). Amdahl's law bounds it: with fraction p speedable by k, `T_k = pT/k + (1−p)T`, and as `k → ∞`, `T_∞ = (1−p)T`; the lecture's example `T = 10, p = 0.9, k = 9` yields only 2.0 against a floor of 1.0. **Strong scaling** fixes the problem size and adds cores (the table above); **weak scaling** fixes the work per core and grows the problem with the core count — lecture 26 only computes speedup and efficiency for strong scaling, and weak scaling is the same formulas under a different definition.

Parallel quicksort applies these lessons: subproblems below a threshold are sorted serially, otherwise `partition` and spawn two tasks; the lecture measures a best speedup of 6.84X on 2^27 random values. Amdahl explains the ceiling — the top-level `partition` is serial and cannot be sped up, so level k is limited to 2^(k-1)X.

</details>

## 8. 线程安全、竞争与死锁（12.7）

**线程安全**的定义：多线程反复调用它，结果总对。不安全的函数分四类，各有一味药：

| 类别 | 病 | 药 |
| --- | --- | --- |
| 1 | 不保护共享变量 | 用 `P`/`V` 包住（`goodcnt`），代价是慢 |
| 2 | 跨调用保留状态（`rand` 的 `static unsigned next`） | 把状态当参数传：`rand_r(&seed)`，这也是唯一的解法——第 2 类只能靠**可重入**救 |
| 3 | 返回指向静态变量的指针（`ctime`、`asctime`、`localtime`、`inet_ntoa`） | 让调用者提供缓冲区，或者 lock-and-copy：加锁取回共享指针再 `strcpy` 到私有区 |
| 4 | 调用了不安全的函数 | 把被调用的换掉 |

可重入是线程安全的**子集**：可重入函数不访问任何共享数据，因此不需要任何同步操作。标准库基本安全，例外就是上面那张名单；讲义为其中大多数给出了 `_r` 版本，`inet_ntoa` 是唯一没有对应版本的（表里标 none）。一次性初始化用 `Pthread_once`；想让一个全局变量"每个线程一份"，C11 的 `_Thread_local`（GCC 的 `__thread`）就是语言级的做法——这一点 15-213 的第 23–26 讲没有展开，属于教材 12.7 之外的语言设施。

**竞争**（race）是"正确性依赖于一个线程先到 x、另一个后到 y"。经典写法 `Pthread_create(&tid[i], NULL, thread, &i)` 把主线程的 `i` 传给 N 个线程，线程解引用时 `i` 早已被改成别的值；修法是每个线程 `Malloc` 一个自己的 `int`。讲义在单核笔记本和多核服务器上各跑一遍，多核上错值明显更多——竞争的概率随真并行上升，但**不为零**。

**死锁**的典型场景是两个线程需要两把锁，却以相反顺序获取：

```c
/* lecture 25's count(): thread 0 takes mutex[0] first, thread 1 takes mutex[1] */
void *count(void *vargp)
{
    int i;
    int id = (int) vargp;
    for (i = 0; i < NITERS; i++) {
        P(&mutex[id]); P(&mutex[1-id]);
        cnt++;
        V(&mutex[id]); V(&mutex[1-id]);
    }
    return NULL;
}
/* fix: both threads P(&mutex[0]) then P(&mutex[1]); release order is immaterial */
```

进度图上，两把锁各自的 forbidden region 交出一块**死锁区域**：轨迹一旦进入，就停在"等一把永远不回来的锁"的状态上，而进入与否取决于调度——所以讲义强调死锁常常是**非确定性的**（也是一种竞争）。消除办法是把获取顺序统一（释放顺序无关）；其他手段是 `trylock` 或带超时的加锁。**饥饿**是第三种病：读者-写者的第一类解（读者优先）里，源源不断的读者会让写者永远等下去，第二类解（写者优先）反过来饿死读者——两种解都可能饿死某一方。

三个并发服务器模型收在一张表里：

| 模型 | 共享资源的难度 | 开销 | 调度控制 | 多核 | 调试 |
| --- | --- | --- | --- | --- | --- |
| 进程 | 难（要 IPC），但**难以意外共享** | 高（20K 周期/次） | 无 | 能 | 一般 |
| 事件 | 天然共享（同一地址空间） | 极低 | **完全可控** | **不能** | 容易单步，但状态机难写 |
| 线程 | 容易，**可能太容易** | 中（10K 周期/次） | 几乎没有 | 能 | 难，事件顺序不可重现 |

<details markdown="1">
<summary>English</summary>

A function is **thread-safe** if it always produces correct results when called repeatedly from concurrent threads. Unsafe functions fall into four classes, each with its own cure:

| Class | Disease | Cure |
| --- | --- | --- |
| 1 | Fails to protect shared variables | Wrap with `P`/`V` (`goodcnt`), at the cost of speed |
| 2 | Keeps state across calls (`rand`'s `static unsigned next`) | Pass the state in: `rand_r(&seed)` — the only fix, since class 2 can only be saved by **reentrancy** |
| 3 | Returns a pointer to a static variable (`ctime`, `asctime`, `localtime`, `inet_ntoa`) | Let the caller supply a buffer, or lock-and-copy: lock, fetch the shared pointer, `strcpy` into private space |
| 4 | Calls an unsafe function | Replace the callee |

Reentrancy is a **subset** of thread safety: a reentrant function touches no shared data, so it needs no synchronization at all. The standard library is mostly safe, with the exceptions in the list above; the lecture pairs most of them with an `_r` version, and `inet_ntoa` is the one with none (the table says "none"). One-time initialization uses `Pthread_once`; to make a global "one copy per thread", C11's `_Thread_local` (GCC's `__thread`) is the language-level answer — a facility lectures 23–26 of 15-213 do not develop, and one that sits outside textbook Section 12.7.

A **race** is when correctness depends on one thread reaching point x before another reaches point y. The classic `Pthread_create(&tid[i], NULL, thread, &i)` hands the main thread's `i` to N threads, and by the time a thread dereferences it, `i` has moved on; the fix is to `Malloc` a private `int` per thread. The lecture runs this on a single-core laptop and a multi-core server, and the multi-core box produces far more wrong values — the probability of a bad race outcome rises with true parallelism but is **never zero**.

**Deadlock**'s typical scenario is two threads needing two locks and acquiring them in opposite orders:

```c
/* lecture 25's count(): thread 0 takes mutex[0] first, thread 1 takes mutex[1] */
void *count(void *vargp)
{
    int i;
    int id = (int) vargp;
    for (i = 0; i < NITERS; i++) {
        P(&mutex[id]); P(&mutex[1-id]);
        cnt++;
        V(&mutex[id]); V(&mutex[1-id]);
    }
    return NULL;
}
/* fix: both threads P(&mutex[0]) then P(&mutex[1]); release order is immaterial */
```

In the progress graph the two locks' forbidden regions overlap in a **deadlock region**: once a trajectory enters, it stops, waiting for a lock that never comes back, and whether it enters depends on scheduling — which is why the lecture stresses that deadlock is often **nondeterministic** (a race as well). The cure is a uniform acquisition order (release order is irrelevant); other tools are `trylock` or locking with a timeout. **Starvation** is the third disease: in the first readers-writers solution (readers favored) an endless stream of readers starves writers, while the second (writers favored) starves readers — either solution can starve one side.

The three concurrent server models, in one table:

| Model | Sharing resources | Overhead | Scheduling control | Multi-core | Debugging |
| --- | --- | --- | --- | --- | --- |
| Process | Hard (needs IPC), but **hard to share by accident** | High (20K cycles each) | None | Yes | Fair |
| Event | Inherent (one address space) | Very low | **Total** | **No** | Easy to single-step, but the state machine is hard |
| Thread | Easy — **perhaps too easy** | Medium (10K cycles each) | Almost none | Yes | Hard; event orderings are not repeatable |

</details>

## 与 LAB

| LAB | 入口 | 关键约束 | 常见坑 |
| --- | --- | --- | --- |
| Proxy Lab | [writeup](https://csapp.cs.cmu.edu/3e/proxylab.pdf) / [handout](https://csapp.cs.cmu.edu/3e/proxylab-handout.tar) | Part II 要并发（每连接一线程或预线程化，线程 detached）；Part III 的缓存必须允许多读单写 | 把主线程栈上的 `connfd` 地址传进线程（竞争）；线程不 `detach` 导致泄漏；缓存用一把大锁；忘了 `signal(SIGPIPE, SIG_IGN)` |

<details markdown="1">
<summary>English</summary>

| Lab | Entry | Key constraints | Common pitfalls |
| --- | --- | --- | --- |
| Proxy Lab | [writeup](https://csapp.cs.cmu.edu/3e/proxylab.pdf) / [handout](https://csapp.cs.cmu.edu/3e/proxylab-handout.tar) | Part II requires concurrency (thread per connection or prethreading, detached threads); Part III's cache must allow many readers and one writer | Passing the address of a stack `connfd` into a thread (a race); forgetting to `detach` (leaks); guarding the cache with one big lock; forgetting `signal(SIGPIPE, SIG_IGN)` |

</details>

## 参考

- 教材：第 12 章 12.1 Concurrent Programming with Processes、12.2 Concurrent Programming with I/O Multiplexing、12.3 Concurrent Programming with Threads、12.4 Shared Variables in Threaded Programs、12.5 Synchronizing Threads with Semaphores（12.5.1 Progress Graphs、12.5.2 Semaphores、12.5.3 Using Semaphores for Mutual Exclusion、12.5.4 Using Semaphores to Schedule Shared Resources、12.5.5 Putting It Together: A Concurrent Server Based on Prethreading）、12.6 Using Threads for Parallelism、12.7 Other Concurrency Issues（12.7.1 Thread Safety、12.7.2 Reentrancy、12.7.3 Using Existing Library Functions in Threaded Programs、12.7.4 Races、12.7.5 Deadlocks）、12.8 Summary
- 讲义：[`23-concprog.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/23-concprog.pdf)（第 23 讲，2015-11-17）、[`24-sync-basic.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/24-sync-basic.pdf)（第 24 讲，2015-11-19）、[`25-sync-advanced.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/25-sync-advanced.pdf)（第 25 讲，2015-11-24）、[`26-parallelism.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/26-parallelism.pdf)（第 26 讲，2015-12-01）
- 一手材料：[官方 LAB 页](https://csapp.cs.cmu.edu/3e/labs.html)、代码包 [`23-concprog.tar`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/code/23-concprog.tar)（`echoserverp.c`/`echoservert.c`/`race.c`）、[`24-sync-basic.tar`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/code/24-sync-basic.tar)（`badcnt.c`/`goodcnt.c`/`sharing.c`）、[`25-sync-advanced.tar`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/code/25-sync-advanced.tar)（`sbuf.c`/`echoservert_pre.c`/`echo_cnt.c`/`rw1.c`）、[`26-parallelism.tar`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/code/26-parallelism.tar)（`psum-mutex.c`/`psum-array.c`/`psum-local.c`/`pqsort/`）
