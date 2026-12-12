# 31 (Aside) · 用 C 实现互斥锁和信号量

**一句话：** 14 讲把锁推到 "futex" 就停了，16 讲的 P/V 又是建在 mutex + condvar 上的——这一篇把那一层自己写出来：两个原语、两个结构体、三百行 C，外加一台 10 核机器上的实测。

> 前置：[14 · 并发控制：互斥](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/14-mutex.md)（为什么 Peterson 不行、`cmpxchg` 与 futex 的分工）、[16 · 并发控制：信号量](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/16-semaphore.md)（P/V 语义与计算图）
> 专栏：[jyy 操作系统原理 2026](/learning/jyy-os/)
> 代码：`jyy-os-notes/lab/locks/`（`make run` 直接复现本文所有数字）

## TL;DR

- **一把锁只需要两个原语**：`compare_exchange`（用户态的原子读改写）和 `compare_and_wait`（内核态"值还是 old 就让我睡"）。缺前者无法互斥，缺后者只能空转。
- **三态状态机是 futex 锁的全部精髓**：`0` 空闲、`1` 已锁无人等、`2` 已锁有人等。只有 `2` 才需要进内核唤醒，所以**无竞争时全程零系统调用**——实测 1.5 ns/次，等于一条 CAS。
- **futex 的 `expected` 参数就是"不丢唤醒"的机制**：内核在挂起线程前再比一次值，值变了就立刻返回。这和 15 讲 `cond_wait` 必须配 `while` 是同一件事的两面。
- **信号量 = 计数 + 等待者登记**：`count > 0` 时 P 只做一次 CAS；只有 `count == 0` 才登记 waiter 并睡在 `count` 上。V 先加计数，再看有没有等待者。
- **实测的三条结论**：无竞争 1.5 ns；10 线程争用涨到 292 ns（两个数量级）；信号量做线程交接一次约 1.8 µs，**成本主要在唤醒和上下文切换**，不在原子操作。

## 1. 14 讲停在哪里

14 讲的最后一段给出了方向，但没给出实现：

```c
syscall(SYSCALL_acquire, &lk);   // 失败则把线程设为不可执行并切换
syscall(SYSCALL_release, &lk);   // 释放，有等待者就唤醒
```

这段话对应的真实系统调用就是 `futex`。但 `futex` 不是一个"加锁系统调用"，它只做两件很小的事：

| 原语 | 语义 | 谁实现 |
| --- | --- | --- |
| `atomic_compare_exchange(addr, old, new)` | 如果 `*addr == old` 则写入 `new` 并返回成功 | CPU 指令（`cmpxchg` / `casal`） |
| `k_wait(addr, expected)` | 如果 `*addr == expected` 则睡，直到被 `k_wake` 叫醒**或值被改变** | 内核（Linux `futex(FUTEX_WAIT)`，macOS `__ulock_wait`） |
| `k_wake(addr, n)` | 叫醒至多 n 个睡在 `addr` 上的线程 | 内核 |

三者加起来就是一把完整的锁。注意 `k_wait` 的第二个参数：**它不是"睡到值变成 X"，而是"如果值还是 expected 就睡"**。这个设计反直觉，但它才是并发原语不丢唤醒的原因（第 3 节会看到）。

`k_wait` 在两个平台上的形态（`kernel_wait.h`）：

```c
#if defined(__linux__)
static inline int k_wait(uint32_t *addr, uint32_t expected) {
  return (int)syscall(SYS_futex, addr, FUTEX_WAIT_PRIVATE, expected, NULL, NULL, 0);
}
#elif defined(__APPLE__)
/* Darwin 没有 futex，但内核有等价的 ulock，libpthread 自己在用 */
static inline int k_wait(uint32_t *addr, uint32_t expected) {
  return __ulock_wait(UL_COMPARE_AND_WAIT | ULF_NO_ERRNO, addr, expected, 0);
}
#endif
```

## 2. 自旋锁：先写最短的那把

```c
typedef struct { atomic_flag flag; } spinlock_t;

static inline void spin_lock(spinlock_t *lk) {
  while (atomic_flag_test_and_set_explicit(&lk->flag, memory_order_acquire))
    cpu_relax();                     /* x86: pause，arm64: yield */
}

static inline void spin_unlock(spinlock_t *lk) {
  atomic_flag_clear_explicit(&lk->flag, memory_order_release);
}
```

三处细节值得停一下：

1. **`memory_order_acquire/release` 不是装饰**。14 讲提到的 compiler barrier 与 memory barrier，在 C11 里就是这个。少了 `acquire`，编译器可以把临界区里的读提到 `test_and_set` 之前；少了 `release`，临界区里的写可能被推到 `unlock` 之后。两种都会在 ARM 上真的炸（x86 的 TSO 太强，容易掩盖问题）。
2. **`cpu_relax()` 是性能不是正确性**。自旋时循环体反复写同一条 cache line，`pause`/`yield` 让出流水线并降低热度。
3. **这把锁没有"睡眠"这条路**。抢不到就一直烧 CPU——所以它只在临界区短到几十个周期时可用。

## 3. futex 互斥锁：三态状态机

自旋锁的问题不是"慢"，而是"白烧"。要支持睡眠，就多一个状态位来记录"有没有人在等"：

```text
state = 0   未加锁
state = 1   已加锁，没有等待者      → unlock 直接清零，不必进内核
state = 2   已加锁，可能有等待者在睡 → unlock 必须唤醒
```

`unlock` 只要看一眼自己把状态从几减到几，就知道该不该付系统调用的钱。**这条分支就是 futex 锁的全部收益来源。**

```c
typedef struct {
  atomic_uint state;   /* 0 / 1 / 2 */
  atomic_ulong waits;  /* 进内核睡眠次数（仅用于观察） */
  atomic_ulong spins;  /* 自旋阶段的 CAS 次数 */
} mutex_t;

static inline void mutex_lock(mutex_t *m) {
  unsigned expected = 0;

  /* fast path：一条 cmpxchg 拿到锁，无系统调用 */
  if (atomic_compare_exchange_strong_explicit(&m->state, &expected, 1,
                                              memory_order_acquire,
                                              memory_order_relaxed))
    return;

  /* 中间态：先自旋赌对方马上放锁（临界区常见只有几条指令） */
  for (int i = 0; i < MUTEX_SPIN_LIMIT; i++) {
    if (atomic_load_explicit(&m->state, memory_order_relaxed) == 0) {
      expected = 0;
      if (atomic_compare_exchange_weak_explicit(&m->state, &expected, 1,
                                                memory_order_acquire,
                                                memory_order_relaxed))
        return;
    }
    atomic_fetch_add_explicit(&m->spins, 1, memory_order_relaxed);
    cpu_relax();
  }

  /* slow path：宣告「有人在等」再睡 */
  while (atomic_exchange_explicit(&m->state, 2, memory_order_acquire) != 0) {
    atomic_fetch_add_explicit(&m->waits, 1, memory_order_relaxed);
    k_wait((uint32_t *)&m->state, 2);
  }
}

static inline void mutex_unlock(mutex_t *m) {
  /* 从 1 减到 0：没人等，直接完事（返回 1 == 不需要唤醒）
     从 2 减到 1：有人等 → 先清零，再叫醒一个 */
  if (atomic_fetch_sub_explicit(&m->state, 1, memory_order_release) != 1) {
    atomic_store_explicit(&m->state, 0, memory_order_release);
    k_wake_one((uint32_t *)&m->state);
  }
}
```

四个容易写错的地方，每一个都对应一个真实 bug：

- **`unlock` 必须先 `store 0` 再 `k_wake`**。反过来的话，被唤醒的线程醒来一看 `state` 还是 2，而它睡的期望值就是 2——`k_wait` 会立刻返回并继续循环，但因为锁还没空出来，它很快就会又睡回去。唤醒被"浪费"了（第 5 节的 179874 次睡眠里有相当一部分就是这么来的）。
- **`k_wait` 的 expected 必须是 2**，也就是线程自己刚用 `exchange` 写下去的值。这样"我看到 2 → 我睡在 2 上"是自洽的；如果别人在此期间把状态改成 0/1，内核比较失败，直接返回，不会睡在错误的值上。
- **`exchange(&state, 2)` 而不是 `store(&state, 2)`**。用 `exchange` 才能读到"换成 2 之前的值"：若读到 0，说明锁刚好空出来，我们拿到锁了，不必睡。
- **`fetch_sub` 而不是 `fetch_and(~...)`**。状态是 1/2 而不是位掩码，减法刚好表达"从'有等待者'退回'无等待者'"。

`memory_order` 在这里的意思：`acquire` 保证拿到锁之后能看到前一个持锁者写的所有东西（临界区里的 `counter++`），`release` 保证解锁之前写的都先可见。

## 4. 信号量：P/V 直接建在原语上

16 讲的 P/V 是这么写的（`cond_wait` 版本）：

```c
void P(sem_t *sem) {
  mutex_lock(&sem->lk);
  while (!(sem->count > 0)) cond_wait(&sem->cv, &sem->lk);
  sem->count--;
  mutex_unlock(&sem->lk);
}
```

这版依赖两个尚未实现的东西。把 `cond_wait(&cv, &lk)` 拆成"睡在某个地址上、醒来重查"，就得到不依赖任何锁的信号量：

```c
typedef struct {
  atomic_int count;    /* 剩余 token；只在 > 0 时被取走，所以永不为负 */
  atomic_int waiters;  /* 已登记、准备睡的线程数 */
  atomic_ulong waits, wakes;   /* 统计用 */
} sem_t;

static inline void sem_P(sem_t *s) {
  for (;;) {
    int c = atomic_load_explicit(&s->count, memory_order_relaxed);

    if (c > 0) {
      if (atomic_compare_exchange_weak_explicit(&s->count, &c, c - 1,
                                                memory_order_acquire,
                                                memory_order_relaxed))
        return;
      continue;                       /* 被抢了，重读 */
    }

    /* 没有 token：先登记，再复查，然后睡 */
    atomic_fetch_add_explicit(&s->waiters, 1, memory_order_seq_cst);
    if (atomic_load_explicit(&s->count, memory_order_seq_cst) <= 0) {
      atomic_fetch_add_explicit(&s->waits, 1, memory_order_relaxed);
      k_wait((uint32_t *)&s->count, 0);
    }
    atomic_fetch_sub_explicit(&s->waiters, 1, memory_order_seq_cst);
  }
}

static inline void sem_V(sem_t *s) {
  atomic_fetch_add_explicit(&s->count, 1, memory_order_release);

  if (atomic_load_explicit(&s->waiters, memory_order_seq_cst) > 0) {
    atomic_fetch_add_explicit(&s->wakes, 1, memory_order_relaxed);
    k_wake_one((uint32_t *)&s->count);
  }
}
```

**"复查一次再睡"那三行是整个信号量最容易漏掉的地方。** 如果去掉复查：

```c
/* 错误版本 */
atomic_fetch_add(&s->waiters, 1);
k_wait(&s->count, 0);      /* 如果 V 在这之前已经执行过，token 就永久丢了 */
```

时序是：P 读到 `count == 0` → V 把 `count` 变成 1 并 `k_wake`（此时没有等待者，唤醒落空）→ P 才执行 `k_wait(&count, 0)`。因为 P 睡之前没再看一眼，内核比较时看到 `count == 1 ≠ 0`……

等一下，`futex` 恰好在这一点上救了你：`k_wait` 是"值还是 0 才睡"，此时值已是 1，于是立刻返回 `EAGAIN`，P 回到循环重试，拿到 token。**所以 `k_wait` 的 expected 参数本身就是那一次复查**。上面代码里的重启是为了在"值被改成了负数"这类更复杂的情况下也不出错（`sem_trywait` 之类的变体需要它）。

这解释了 15 讲那句"`while` 不能换 `if`"：`if` 只判断一次，`while` 判断到条件真的成立——而"判断"与"睡"之间的空隙，正是别人插手的窗口。`k_wait(addr, expected)` 把这个窗口压到零，但它**只处理"值变了"这一种情况**，条件里更复杂的部分仍要靠重新检查。

### 有界缓冲区：两个信号量 + 一把锁

```c
sem_init(&empty, DEPTH);   /* 空位数：一开始就有 DEPTH 个 token */
sem_init(&fill, 0);        /* 已填项数：一开始是 0 */

/* 生产者 */                        /* 消费者 */
sem_P(&empty);                      sem_P(&fill);
mutex_lock(&buf_lk);                mutex_lock(&buf_lk);
buf[tail] = item;                   item = buf[head];
tail = (tail + 1) % DEPTH;          head = (head + 1) % DEPTH;
mutex_unlock(&buf_lk);              mutex_unlock(&buf_lk);
sem_V(&fill);                       sem_V(&empty);
```

不变式 `empty + fill + 在生产的 + 在消费的 = DEPTH` 就是这段代码的正确性证明；16 讲也讲过，信号量管"出入口"，缓冲区本身还得靠那把锁。

## 5. 实测：三个数量级的差距

平台：10 核 arm64（Darwin 24.5，clang -O2），每格跑 5 次取中位数，`range` 是 5 次的最小–最大。workload 完全一样：每线程 40 万次 `lock; counter++; unlock`。

```text
lock             threads     ns/op(med)          range kernel waits spin tries
----------------------------------------------------------------------------------
spinlock              1            1.6     2–2                 0          0
spinlock              4           95.9    85–102               0          0
spinlock             10          380.1   328–391               0          0

mutex(futex)          1            1.5     1–1                 0          0
mutex(futex)          4           84.4    68–89            39177    2326435
mutex(futex)         10          292.2   227–333          179874   24465109

pthread_mutex         1            3.7     4–4                 0          0
pthread_mutex        10           15.9    15–17                0          0
```

三个可以直接读出来的结论：

1. **无竞争时，我们的锁 = 一条 CAS**。1.5 ns，比 `pthread_mutex`（3.7 ns，多一次函数调用与记录）还快一点。这正是 futex 设计目标：fast path 全在用户态。
2. **争用一来，代价涨两个数量级**：10 线程 292 ns，而且 40 万次操作里有 179874 次真的进了内核睡眠。这说明一半以上的加锁都在"抢不到 → 睡 → 被叫醒 → 再抢"。
3. **`pthread_mutex` 在争用时反而比我们快 18 倍**（15.9 ns vs 292 ns）。原因不是它更会自旋，而是它**直接交接（handoff）**：解锁时把锁交给等待队列里的下一个线程，被唤醒者不需要再和"空转的第三者"抢。我们的实现是"唤醒后大家重新抢"，抢输的那个白睡一轮——这就是经典的 wake-and-lose，上面统计里的 179874 次睡眠大部分来自它。

> 这台机器的核是异构的（4 大 6 小），所以同一配置的 range 可能很宽（spinlock 8 线程 169–282），4 线程那一行甚至可能比 8 线程还慢——线程被调度到小核上就会这样。**看趋势，别看小数点。**

信号量这一侧（2 生产者 + 2 消费者，缓冲区 8，40 万条）：

```text
bounded buffer: consumed=400000/400000  checksum=79999800000 (expect 79999800000)  OK
  throughput: 3.24 M items/s  |  sem_P sleeps=195920  sem_V wakes=479287
handoff (2 threads, 300000 round trips): 1798.2 ns per handoff
```

`1798 ns` 这个数字值得记住：一次 P/V 交接的成本 ≈ 一次上下文切换。所以"用信号量传递消息"在热路径上永远打不过"用原子操作传递消息"——这也是 19 讲协程、18 讲无锁结构存在的理由。

## 6. 三个坑

**坑 1：丢唤醒。** 只在自己读到 `count == 0` 之后设置标志、却不复查，就会在"我读完、我睡下"之间漏掉别人的 V。`k_wait(addr, expected)` 把这段窗口关上，但它要求**你睡的那个值真的能代表条件**。用 `cond_wait` 时对应的是"必须 `while`"，用信号量时对应的是"`count` 必须单调地在 V 里增加"。

**坑 2：惊群。** 一次 `k_wake_all` 叫醒 10 个线程去抢 1 个 token，9 个白跑（外加 9 次上下文切换）。所以 `V` 里唤醒的数量必须和自己刚刚增加了多少资源匹配：加一个 token 就 `wake_one`。

**坑 3：内存序写错，x86 上看不出来。** 用 `relaxed` 做锁，单线程测试全绿、x86 CI 全绿，一到 ARM 服务器就偶发数据错乱。缓解办法是 17 讲那套：TSAN、压力测试、以及**别自己写锁**——除非你像这一篇一样只是想知道它为什么这样写。

## 自测

1. 为什么 `unlock` 要用 `fetch_sub` 而不是 `store 0`？
   <details><summary>答案</summary>

   `store 0` 会丢掉"有没有人在等"这个信息，于是每次解锁都只能盲目唤醒（多付系统调用，还可能惊群）。`fetch_sub` 的返回值告诉你减之前是 1 还是 2：减前是 1 说明无人等待，可以不清零也不唤醒；减前是 2 才需要清零并唤醒一个。

   </details>

2. 我们的锁在 10 线程争用下比 `pthread_mutex` 慢 18 倍，最关键的差别是什么？
   <details><summary>答案</summary>

   交接策略。我们的 `unlock` 清零后唤醒一个等待者，被唤醒者要和其他（可能正在自旋的）线程重新竞争，常常抢输再睡回去（wake-and-lose）。glibc/macOS 的实现在有等待者时倾向于**直接交接**：把锁的所有权转给队首线程，被唤醒者醒来即持锁，不存在二次竞争。次要因素才是自旋策略与阈值。

   </details>

3. `k_wait(addr, 0)` 里的 `0` 如果写错成 `1` 会怎样？
   <details><summary>答案</summary>

   内核比较的是"当前值是否等于 1"。真实值是 0 时，比较失败，`k_wait` 立刻返回——线程不会睡，而是回到循环里空转，等于把信号量退化成了自旋锁（正确性还在，CPU 全烧掉）。反过来，若期望值比真实情况"旧"，就会出现真正危险的情况：睡在一个别人已经改过、而且不会再改回来的值上，可能永久睡死。

   </details>

4. 为什么信号量做线程交接要 1.8 µs，而无竞争加锁只要 1.5 ns？
   <details><summary>答案</summary>

   交接涉及两次调度：唤醒方要把对方从等待队列移到运行队列（内核态，几微秒），被唤醒方要等调度器真正切到它（上下文切换）。原子操作只在用户态改一个 cache line，几十纳秒；系统调用与调度是三个数量级之外的事。所以"减少同步次数"比"优化同步指令"重要得多（18 讲 sloppy counter 的全部动机）。

   </details>

## 与前后讲的关系

- **14 讲**给出了方向（原子指令 + 内核睡眠），本篇给出实现与实测；两篇合起来就是"锁是什么、为什么这样写"。
- **15 讲**的条件变量在本篇里被"打开"成了 `k_wait` + 复查；理解这一点，`cond_wait` 的 `while` 就不需要背了。
- **16 讲**的 P/V 在本篇里去掉了对 mutex + condvar 的依赖，直接用 `count` 与 `waiters` 两个原子量实现，并给出有界缓冲区的完整正确性校验。
- **17 讲**的死锁、优先级反转、数据竞争，其前提都是本篇这种实现；**18 讲**的并行数据结构会继续用同一批原子指令，只是不再需要那把锁。

## 复现

```bash
cd jyy-os-notes/lab/locks
make run
```

`bench_mutex.c` 打印三把锁 × 5 种线程数的中位数与极差，并统计进内核睡眠/自旋次数（这两个计数器只在我们的实现里有，`pthread_mutex` 那两列恒为 0 是"未插桩"，不是"没发生"）。`bench_sem.c` 校验有界缓冲区的条数与校验和，再测两个线程之间的 P/V 交接延迟。