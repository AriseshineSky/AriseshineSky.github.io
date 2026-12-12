# 14 · 并发控制：互斥

**一句话：** 用 lock/unlock 把临界区串行化，让 1+1 重新可算；代价是如何正确、廉价地实现这把锁。

> 视频：[14 - 并发控制：互斥](https://www.bilibili.com/video/BV1hNdhB1Efe/)
> 讲义：[lect14.md](https://jyywiki.cn/OS/2026/lect14.md)
> 专栏：[jyy 操作系统原理 2026](/learning/jyy-os/)

## TL;DR

- 在操作系统课讲并发，是因为系统调用本身就是共享内存的：进程之间不共享内存，但 `syscall` 跳到的是“同一个 C 程序”，每个进程的系统调用部分就成了线程，还能访问同一个文件。操作系统是第一个真正严肃的大型并发程序。
- 互斥（mutually exclusive）的语义只有一句：所有被同一把锁标记的代码块不会并发/并行执行。于是 `sum++` 可以安全地放进临界区。
- 单处理器上 `disable_interrupt()` 就能 stop the world，但多处理器上关中断也没用；而应用程序根本不允许关中断。
- Peterson 算法是“智力体操”：它假设 load/store 瞬间生效且按序执行，在宽松内存模型上既不高效也难以写对。正确方向是让硬件提供原子指令（`cmpxchg`、LL/SC、`ldxr/stxr`）。
- 自旋锁在锁竞争时会空转，且持锁线程被抢占就让出 100% CPU；工程答案是 `futex`：fast path 全在用户态，竞争时才进内核睡眠/唤醒。性能要用控制变量实验量，不是靠感觉。

## 1. 为什么互斥、API 长什么样

上一讲把 1+1 弄丢了。我们希望引入一个语言机制/API：无论怎么执行，`sum` 的求和都正确。这在概念上就是

```c
long sum = 0;
void T_sum() {
  make_it_work { sum++; }
}
```

恭喜，你发明了事务内存（Transactional Memory）；Intel TSX 用 `xbegin`/`xend` 实现了它，而这两个指令又能和所有其它指令的行为产生关联。

在操作系统内核里实现互斥，单处理器上有“简单粗暴一条指令”的版本：

```c
disable_interrupt();
sum++;
enable_interrupt();
```

关中断使当前代码无法被打断。如果是 `while (1)` 就真死机了。多处理器系统上，就算同时关掉所有处理器的中断也没能实现保护——那是另一颗 CPU 在跑。而且用户态程序没有关中断的权限。

所以互斥的 API 抽象成两句话：

```c
lock();     // 任意代码，例如 sum++;
unlock();
```

拟人视角有两个。宿舍厕所的包厢：lock 锁住别人就进不来（但我可以继续），unlock 后别人才可以进。桌上有一把钥匙：lock（acquire）时有钥匙就拿走继续，没钥匙就等；unlock（release）时把钥匙放回桌上。

没有人阻止我们创建多张桌子（多把钥匙），锁的粒度是自己选的：

```c
mutex_t lock_a = MUTEX_INIT();
mutex_t lock_b = MUTEX_INIT();

mutex_lock(&lock_a);
x++;
mutex_unlock(&lock_a);

mutex_lock(&lock_b);
y++;
mutex_unlock(&lock_b);
```

## 2. 用锁的代价：正确性在程序员手里

假设正确使用锁（其他线程的读写与 mutex 内的读写互不干扰），程序行为就和 `lock(); unlock();` 完全等价，甚至和 `stop_the_world()` 完全等价。你高兴得太早了：从设计出这个 API 开始，人类就走上了万劫不复的道路，因为 lock 和 unlock 都是程序员负责的——**写代码时就必须清楚知道什么时间会和谁共享数据**。

链表是标准例子：

```c
struct node {
  lock_t lock;
  struct node *prev, *next;
};
```

遍历需要先锁 `next` 再解锁 `current`；插入、删除需要同时拿到 `prev`、`current`、`next` 三把锁；删除后的内存回收必须由最后一个持有引用的线程完成。实验会教你这些。

还有一个更朴素的翻车方式：

```text
T_1: lock(&l);  sum++; unlock(&l);
T_2: lock(&I);  sum++; unlock(&I);   // 锁的不是同一把
```

不要笑。几十把锁、十几个文件，没有人能确信自己记得住。课上的建议是**从一把大锁保平安开始**，并做好充足的压力测试；Premature optimization is the root of all evil。

那把锁删掉、不并发不就行了？两个定律回答：

- Amdahl：若有 `1/k` 的代码不能并行，则 `T_∞ > T_1 / k`。
- Gustafson（更细致的版本）：能并行的并行计算总是能实现的，`T_p < T_∞ + T_1 / p`。

局部性原理（物体对相邻物体的影响需要时间）说明任何物理世界模拟都可以大规模并行。图书馆对分布式数据存储、大脑对深度神经网络、NP-Hard 问题的搜索（fork-based DFS）都是 embarrassingly parallel 的例子。

## 3. 实现互斥：从 Peterson 到 futex

### 3.1 不正确的尝试

Peterson 算法的原始表述像绕口令：进程 P 可以进入临界区，如果对方不想进，或者自己表达了想进且把机会让给了对方。用厕所复述：

1. 举起自己的旗子（store 手）
2. 把写有对方名字的字条贴在厕所门上（store 门）
3. 持续观察：对方不举旗，或门上名字是自己，就进去

出厕所后放下自己的旗子，不用管门上的字条。

```c
// 两个线程的 Peterson（t 是被让出的一方）
void lock(int self) {
  flag[self] = 1;
  turn = 1 - self;
  while (flag[1 - self] && turn == 1 - self) ;
}
void unlock(int self) { flag[self] = 0; }
```

可以问出很多细节：先贴标签再举旗还对吗？放下旗子后把字条撕掉还对吗？交换观察顺序还对吗？会不会两个人都进不去、或对某一方不公平？讲义的建议是用有限状态空间的暴力搜索（模型检查）或归纳来证明，而不是靠肉眼。

它错在两条简化假设上：load/store 瞬间完成且生效、指令按书写顺序执行。1960 年代还没有高性能编译器和多核机器。要让它真的工作，需要 compiler barrier（`asm volatile("" ::: "memory")` 或 `volatile`）加 memory barrier：

```c
__sync_synchronize();   // x86: mfence；ARM: dmb ish；RISC-V: fence rw, rw
```

即便如此，用 load/store 实现互斥也不是正确的努力方向。

### 3.2 硬件和操作系统来帮忙

先看错误的代码长什么样：

```c
void lock() {
retry:
  if (can_go == YES) {
    can_go = NO;   // 检查完到这里之间，条件可能已不成立
    return;
  } else goto retry;
}
void unlock() { can_go = YES; }
```

错误原因和山寨支付宝一样：`if` 成立与赋值之间被插入了另一个线程。硬件只需要提供“一小段时间的 stop-the-world”：一条不被打断的 load + 计算 + store，也就是原子指令（`ἄτομος`，indivisible）。

```c
if (can_go == YES) { can_go = NO; }
// 编译成：
// movl $YES, %eax
// movl $NO,  %edx
// lock cmpxchgl %edx, (can_go)
```

各体系结构的形态：x86 是 Bus Lock（`lock` 前缀的指令），RISC-V 是 LR/SC 加 A 扩展，来自 MIPS 的 Load-Linked/Store-Conditional (LL/SC)，ARM 是 `ldxr/stxr`、`stadd`。也可以用一条 `lock addq $1, (sum)` 直接做 `+1`。

讲义的线程库提供 `spin_lock`/`spin_unlock`，用 inline assembly 直接调用指令集；实际上 GCC 提供 `__atomic_compare_exchange_n` 等 built-in 做跨体系结构移植，armv8.1 的新原子指令在正确的编译选项下能拿到最佳性能。

自旋锁有两个性能问题：除持锁者外其它处理器都在空转（“一核有难，八核围观”）；应用程序不能关中断，持锁线程被切换就走掉 100% 的资源。应该让操作系统帮忙：

```c
syscall(SYSCALL_acquire, &lk);   // 失败则把线程设为不可执行并切换
syscall(SYSCALL_release, &lk);   // 释放，有等待者就唤醒
```

内核里剩下的复杂工作是自己“关中断 + 自旋”——**自旋锁只用来保护操作系统中非常短的代码块**。现实中这由 `futex` 一个系统调用实现（`man 7 futex`）：fast path 只在用户态做一次原子操作，slow path 才进内核排队睡眠；Ulrich Drepper 的 *Futexes are tricky* 是必读。

自己把这两条路径写出来（三态 futex 锁 + 实测）见 [31 (Aside) · 用 C 实现互斥锁和信号量](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/31-locks-in-c.md)。

最后是定量研究：确定总 `sum++` 次数不变，分布在 T = 1, 2, 4, 8, 16 个线程，三种实现各重复 5 次，统计一次 `sum++` 的平均时间，原始数据存 csv，Jupyter 里画带 error bar 的图。这才是“到底有没有提升性能”的答案，而不是凭直觉。

## 自测

1. 为什么单处理器上关中断能实现互斥，而多处理器上不行？
   <details><summary>答案</summary>

   关中断只阻止当前处理器响应中断、从而阻止调度器在这段代码里切换线程。单处理器上所有线程都跑在这一个核上，所以“不被抢占”就等于“没有并发”。多处理器上另一个核仍在独立执行并访问同一份内存，关本核的中断对它的 load/store 毫无影响。

   </details>

2. 互斥锁为什么不能直接解决“join 返回”这种需求？
   <details><summary>答案</summary>

   互斥只保证临界区不并发，它给出的顺序是“A 在 B 之前”或“B 在 A 之前”，由谁先拿锁决定，不可控。而 join 需要确定的顺序：必须等所有线程结束后 main 才能继续。这需要“等到某个条件成立”的机制，也就是 15 讲的条件变量。

   </details>

3. Peterson 算法在真实机器上失效的两个假设分别是什么？
   <details><summary>答案</summary>

   一是 load/store 瞬间完成且立刻对其它处理器可见；二是指令按程序书写顺序执行。现实中编译器会重排、把变量缓存进寄存器并合并访问，处理器也会乱序执行并用 store buffer/cache 延迟可见性。所以要加 compiler barrier 和 memory barrier，即便如此性能也很差。

   </details>

4. 自旋锁的“一核有难，八核围观”具体指什么？
   <details><summary>答案</summary>

   只有一个线程能拿到锁，其余线程在 `while (!try_lock())` 里反复执行原子指令，占着 CPU 却什么也不做，还持续制造 cache line 争用。如果临界区很长，这些 CPU 时间完全被浪费；更糟的是持锁线程被调度器换下，等待者可能空转到时间片耗尽。

   </details>

5. 为什么 `futex` 的 fast path 不进入内核？
   <details><summary>答案</summary>

   因为无竞争时锁的状态只是一个用户态整数，`cmpxchg` 一次就完成了加锁，内核完全不必参与；只有发现锁已被占用（或需要唤醒等待者）时才执行 `futex` 系统调用，把线程挂到内核等待队列上睡眠。这样常见路径的成本约等于一条原子指令，避免了系统调用开销。

   </details>

## 与实验 / 前后讲的关系

- 13 讲提出非确定性和乱序；本讲给出第一个解法（把临界区串行化），并说明它的实现依赖硬件原子指令和内核支持。15 讲补上“顺序”这一半。
- 本讲的 `spin_lock`、`futex` 是 17 讲（并发 Bug 与应对）的前提：只有知道锁怎么实现，才能理解死锁、优先级反转、锁竞争这些现象。
- 与 lab：M5 要求实现线程库与同步原语，本讲的 `__atomic_compare_exchange_n`、`futex` 语义、以及“一把大锁”的工程建议都直接可用。18 讲的并行数据结构会继续用这里的原子指令做无锁结构。
- 讲义阅读材料：OSTEP 第 29 章（Locked Data Structures）。