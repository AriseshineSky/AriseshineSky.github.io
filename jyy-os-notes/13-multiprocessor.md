# 13 · 多处理器编程：从入门到放弃

**一句话：** 给状态机模型加一个 `spawn()` 就有了线程，也同时失去了确定性、顺序执行和“1+1=2”。

> 视频：[13 - 多处理器编程：从入门到放弃](https://www.bilibili.com/video/BV1vgQGBREyJ/)
> 讲义：[lect13.md](https://jyywiki.cn/OS/2026/lect13.md)
> 专栏：[jyy 操作系统原理 2026](/learning/jyy-os/)

## TL;DR

- 并发是逻辑上的“同时执行”（可由操作系统轮流模拟），并行是真正同时执行、有共享内存的多处理器；SimpleC 的“选一个线程走一步”是并发模型，“每个线程同时走一步”是并行模型。
- 实现共享内存的线程只需在状态机模型上加一个 `spawn(fn)`：多一个状态机、独立栈、共享全局变量。`join()` 就是 `while (num_done != num_threads);`。
- 非确定性来自“线程执行速度没有保证”：`sum++` 是 load + store 两条指令，`-O1` 能把 `for (i<N) sum++` 优化成 `sum = N`（结果 100000000），`-O2` 甚至变成 `2n`（200000000）。
- 编译器不是唯一的“编译器”——处理器自己也做动态调度和缓存，宽松内存模型（relaxed memory model）允许 load 读到本地 cache 的旧值，`x=1; t=y;` 与 `y=1; t=x;` 可以同时读到 0。
- 讲义的结论不是“学会写无锁代码”，而是 **Don't play with shared memory**：`asm volatile("" ::: "memory")` 和 `volatile` 都不是推荐方案，后面的课要用互斥把并发退回到顺序。

## 1. 并发编程的动机与模型

第一个动机是系统调用可能执行很久：

```c
void http_server(int fd) {
  while (1) {
    buf = alloc_buf();
    nread = read(fd, buf, 1024);  // syscall，可能要等很久
    handle_request(buf, nread);
  }
}
```

在 `read` 阻塞时程序可以“不闲着”，同时执行若干个 `handle_request`。

第二个动机是多处理器系统本身就是共享内存的，不用白不用。注意 `fork()` 之后父子进程“形同陌路”，无法直接用内存通信——共享内存是另一个 API。这里还有个先有鸡还是先有蛋的问题：一开始设计了对称多处理（Symmetric Multiprocessing），就下不了车了，即便是 NUMA 也要维持共享内存的模型。

C 程序的状态机模型是：初始状态 `main(argc, argv, envp)`，状态迁移是执行一条语句（指令）。扩展它就有了多线程模型：

- 增加一个特殊系统调用 `spawn()`，也就是增加一个状态机（线程），有独立的栈，但共享全局变量；
- 状态迁移变成“选择一个状态机执行一条语句”。

“恭喜你，你已经了解了并发的全部”——吗？不，你打开了魔鬼的盒子。

讲义用 `thread.h` 做实验，它是对 POSIX `pthreads(7)` 的减法，只适合最简单的程序：

```c
#include <thread.h>

int x = 0, y = 0;

void inc_x() { while (1) { x++; sleep(1); } }
void inc_y() { while (1) { y++; sleep(2); } }

int main() {
  spawn(inc_x);
  spawn(inc_y);
  while (1) {
    printf("\033[2J\033[H");
    printf("x = %d, y = %d", x, y);
    fflush(stdout);
  }
}
```

`spawn(fn)` 创建入口函数为 `void fn(int tid)` 的线程并立即开始执行（`tid` 从 1 开始编号），`join()` 等待所有运行线程返回，`main` 返回默认会 join 所有线程。这个程序“证明”了全局变量确实是共享的。它还留下三个可验证的问题：多线程真的利用了多处理器吗？线程是否有独立栈（范围多大）？如何用 gdb 单步调试多线程？讲义的做法是把访问过的栈空间标记出来，从而得到每个线程栈的大概范围。

## 2. 放弃之一：状态迁移不再确定

数学的确定性是同一个输入产生唯一输出。程序的确定性来自“`s' = f(s)`，`f` 是函数”：给定相同初始状态，程序总是执行相同指令序列。这份确定性给了我们“可控、可复现”的感觉，也是我们喜欢函数式编程的原因。

程序“自身”本来是完全确定的：内存和计算指令确定（`rdrand`、`rdtsc` 是例外），不确定的只有初始状态（`argv`、`envp`、`auxv`）和系统调用（`getpid`、`read`）。共享内存并发打破了这一点：线程执行速度没有保证，load 可能读到其他线程的 store，也可能读不到。

最经典的例子是山寨支付宝：

```c
unsigned int balance = 100;

int T_alipay_withdraw(int amount) {
  if (balance >= amount) {
    balance -= amount;
    return SUCCESS;
  } else {
    return FAIL;
  }
}
```

两个线程同时各取 100，可能都通过 `balance >= amount` 检查，最后余额变成 `100 - 100 - 100` 的补码结果。现实中的对应物是 Mt. Gox 被盗 650,000 BTC（当时约 280 亿美元），以及 Diablo I 的物品复制 bug。

求和是同一个问题的算术版：

```c
#define N 100000000
long sum = 0;

void T_sum() {
  for (int i = 0; i < N; i++) { sum++; }
}

int main() {
  create(T_sum); create(T_sum); join();
  printf("sum = %ld\n", sum);
}
```

`sum++` 包含一个 load 和一个 store，两个线程交错就可能丢更新。三个线程各循环 3 次，sum 的最小值是多少？这类“从结果反推可能的执行”本质上很难：trace recovery 是 NP-Complete 的（Gibbons & Korach 的那个结果），讲义还提到用这个题做 vibe code 的游戏。

1960 年代大家争先在共享内存上实现原子性（互斥），但几乎所有实现都是错的，直到 Dekker 算法也只能保证两个线程。并发还影响一切：libc 的函数还能在多线程程序里调用吗？`printf` 有缓冲区，两个线程同时执行 `buf[pos++] = ch` 很危险——所以 `printf(3)` 的说明里专门讲线程安全。

## 3. 放弃之二：顺序执行的幻想，以及编译器/处理器

我们想要极致的性能，所以编译器除了 FFI（系统调用）不能动，语句完全不需要按 SimpleC 写的来。Inline、常量传播、死代码删除这些都叫“语义等价的优化”——但“语义等价”是针对确定性程序的假设，一旦读到其它线程写入的值，这个假设就破了。

典型翻车是自旋等待：

```c
while (!flag);   // “等另一个线程举起旗子，我就能继续”
```

在顺序程序语义下 `flag` 在循环里没被修改，编译器可以把它提到寄存器里只读一次，于是循环变成死循环。这正是 “Ad hoc synchronization considered harmful” 讨论的那类 bug。

再回到求和，加上优化：

```text
-O1: 100000000   (n)
-O2: 200000000   (2n)
```

`-O1` 把循环合并成一次赋值，`-O2` 更进一步按“两次 `T_sum` 各加 N”推导出 `2N`。要阻止它，讲义给了两种方法，但都不推荐：

```c
// 方法 1：插入不可优化的代码块（compiler barrier）
while (!flag) { asm volatile ("" ::: "memory"); }

// 方法 2：标记变量 load/store 不可优化
int volatile flag;
while (!flag);
```

真正的第二层“编译”在处理器里。`.c → .s` 由编译器调换语句顺序、删除死代码；`.s → CPU 内部状态` 由处理器做 on-the-fly 的动态数据流分析，擅自调整指令执行顺序，而它依然假设确定性。

宽松内存模型（relaxed memory model）是这一切的产物：store 先写入本地 memory（cache），再慢慢同步给其他处理器；load 允许读到本地 cache 的旧值。经典的 litmus test 是：

```c
int x = 0, y = 0;

void T_1() { x = 1; int t = y; }
void T_2() { y = 1; int t = x; }
```

把可能的运行结果排列一遍会发现 `t1 == 0 && t2 == 0` 也可能出现。Intel 做了一个“错误”的决定：x86 有很强的内存模型（TSO），既没有强到好编程，又给性能拖后腿，还给 ARM 模拟 x86 增加麻烦（Rosetta 2 的 TSOEnabler 就是在补这个）。用这类 litmus test 可以“逆向”出 memory model 的类型——Russ Cox 的 *Memory Models* 是延伸阅读。

讲义把这套机制概括为“图方便，把刀直接递给程序员”的过度开放：共享内存多线程让你 1+1 都不会写，宽松内存模型让你 1、2、3 都数不对，`malloc/free` 让你 Use After Free，`open/close` 让你忘记 close。AI 时代的想法是：AI 是核动力牛马，不需要图方便，只要给它 critical path 上极限性能的能力，让它麻烦一点没问题。

## 自测

1. `spawn()` 相对 `fork()` 的关键差别是什么？
   <details><summary>答案</summary>

   `fork()` 复制出独立地址空间的进程，父子之后无法直接用内存通信；`spawn()` 只是在同一地址空间里增加一个执行流：独立栈、独立寄存器上下文，但全局变量和堆是共享的。代价是失去了进程间的隔离——一个线程的野指针可以破坏所有线程。

   </details>

2. 为什么 `sum++` 在两个线程下可能得到小于 `2N` 的结果？
   <details><summary>答案</summary>

   因为 `sum++` 不是一条原子指令，它编译成 load、add、store 三步。两个线程可能都 load 到同一个旧值，各自加一后写回，其中一次更新被覆盖（丢失更新，lost update）。最坏情况是每次 load 都读到同一个值，结果是 1 而不是 2N。

   </details>

3. `-O1` 下 `for (int i = 0; i < N; i++) sum++;` 为什么可能只加 N 而不是 2N？
   <details><summary>答案</summary>

   编译器在“单线程、无数据竞争”的假设下把循环归纳成 `sum = N`（严格说是 `sum += N`），并且认为两次 `T_sum` 之间没有可观察的交互，于是按顺序程序语义合并。它不认为另一个线程会并发修改 `sum`，因为 C 语言把数据竞争定义为 undefined behavior。

   </details>

4. `asm volatile ("" ::: "memory")` 和 `int volatile flag` 分别阻止了什么？
   <details><summary>答案</summary>

   前者是 compiler barrier：告诉编译器这条空指令会读写任意内存，因此不能把跨越它的内存访问重排或缓存到寄存器。后者让每次读 `flag` 都真的从内存读、每次写都真的写回，不允许把值保存在寄存器里。两者都只管编译器，不管处理器的乱序和 cache 一致性，所以对真正的内存序问题不够。

   </details>

5. 在宽松内存模型下，`T_1` 的 `t = y` 与 `T_2` 的 `t = x` 为什么可能都读到 0？
   <details><summary>答案</summary>

   因为两个 store 可以先进入各自的本地 cache/store buffer 而没有对其他处理器可见，两个 load 都从自己的 cache 取到旧值 0。这不是“指令没执行”，而是可见性/顺序没有保证。要排除这种结果需要内存屏障（如 `__sync_synchronize()`），它会生成 `mfence`、`dmb ish` 或 `fence rw,rw`。

   </details>

## 与实验 / 前后讲的关系

- 本讲是并发三讲的第一讲：只提出问题和模型，不给解法。14 讲用互斥（lock/unlock）把临界区串行化，15 讲用条件变量实现确定的先后关系。
- 05 讲的状态机模型在这里被直接扩展：仍然是“初始状态 + 状态迁移”，只是迁移的选择权交给了调度器。
- 与 lab：M5、M6 都建立在这套线程模型上。M5 要求你在用户态实现线程库与同步原语，必然会遇到本讲的非确定性；M6 的并行化任务（如 klib 里的并行数据结构、计算任务划分）要求你先能安全地共享内存，再用计算图划分工作。
- 讲义阅读材料：OSTEP 第 25–27 章（Dialogue on Concurrency、Concurrency and Threads、Thread API），延伸阅读 Russ Cox 的 *Memory Models*。