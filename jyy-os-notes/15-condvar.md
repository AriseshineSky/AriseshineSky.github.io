# 15 · 并发控制：条件变量和万能同步方法

**一句话：** 条件变量把“等某个条件成立”变成一次睡眠，用同一套模板可以实现任意 happens-before 关系。

> 视频：[15 - 并发控制：条件变量和万能同步方法](https://www.bilibili.com/video/BV1t3dQBAEzd/)
> 讲义：[lect15.md](https://jyywiki.cn/OS/2026/lect15.md)
> 专栏：[jyy 操作系统原理 2026](/learning/jyy-os/)

## TL;DR

- 互斥只解决“不并发”，没给确定性：A→B 还是 B→A 不可控，连 `join()` 都还不会实现。
- 同步（synchronization）是让两个以上随时间变化的量保持相对关系。共同点是“握手”：等条件发生再继续，条件现在不成立就一定有个操作会让它成立。握手瞬间产生全局同步点和 happens-before 关系。
- 条件变量的语义是 `cond_wait(&cv, &lk)` 一次性完成“释放锁 + 进入等待”，被 `signal`/`broadcast` 唤醒时重新获得锁。它避免了轮询自旋。
- 万能模板只有两段：等待方 `lock; while (!cond) wait; ...; unlock`，通知方 `lock; 改状态; broadcast; unlock`。`while` 不能换成 `if`。
- 生产者-消费者是这个模板的应用：生产条件是 `depth < n`，消费条件是 `depth > 0`，用 `signal` 而不用 `broadcast` 会唤醒错的线程；同一个模板可以推广到任意 DAG 计算图。

## 1. 同步：从握手到 happens-before

并发控制有两个基本问题。互斥解决“不会同时发生”，同步解决“先后顺序确定”。人类（线程）天生是异步的：点好外卖就不管了，送到了会有通知。

同步的定义借自物理：两个或两个以上随时间变化的量在变化过程中保持一定的相对关系。同步电机靠磁锁定，同步电路靠时钟信号，我们靠 wall-clock time（10:10 上课）。

代码里到处是同一个形状：

```c
// 同步电路
while (!posedge(clk)) ;
ff_out = ff_in;

// 线程 join
spawn(T_1); spawn(T_2); /* ... */ spawn(T_n);
while (!all_threads_done()) ;

// 23:59:59 大活门口不见不散
study_until(23, 50, 00);
goto_("大活门口");
while (!freak_guy_arrived()) ;
```

共性是实现一次“握手”：等到某个条件发生，然后继续分叉执行；如果现在条件不发生，一定存在一个操作会让它发生。握手的瞬间就有了一个全局同步的状态（同步点），达到同步点就是达到“全局意义上容易理解”的状态，它确立了 happens-before 关系：时钟上升沿 → `posedge(clk)`，最后一个线程结束 → `all_threads_done()`，迟到的人到达 → `freak_guy_arrived()`。

讲义用“程序放音乐”做例子：乐团指挥希望每个成员听到信号后开始演奏一拍，也就是建立 happens-before。不用条件变量时只能自旋：

```c
do {
  mutex_lock(&lk);
  can_proceed = check_condition();
  mutex_unlock(&lk);
} while (!can_proceed);
assert(can_proceed);
```

共享变量的访问必须用 mutex 保护，acquire/release 保证可见性；但这个循环在等待期间一直在抢锁，浪费 CPU。

## 2. 条件变量：API 与万能模板

如果不希望自旋，就让操作系统提供一个 API：

```c
mutex_lock(&lk);
while (!check_condition()) {
  cond_wait(&cv, &lk);      // 原子地：释放 lk + 进入等待
}
mutex_unlock(&lk);
```

`cond_wait` 的关键是“释放锁”和“立即等待”瞬间同时完成——如果分成两步，中间就可能错过通知（lost wakeup）。等待的线程通过 `cond_signal(&cv)` 或 `cond_broadcast(&cv)` 唤醒；被唤醒时 `cond_wait` 返回前会重新获得 `lk`。

于是“万能同步”只有四步：想清楚同步条件是什么；记住模板；上好锁；条件不成立就 wait。

```c
// 线程 1（通知方）
mutex_lock(&lk);
// 修改可能使 sync_cond() 成立的共享状态
cond_broadcast(&cv);
mutex_unlock(&lk);

// 线程 2（等待方）
mutex_lock(&lk);                 // Acquire
while (!sync_cond()) {
  cond_wait(&cv, &lk);           // 等待并自动释放 lk，醒来时重新获得 lk
}
// ... 执行后续操作
mutex_unlock(&lk);
```

同步电路、线程 join、不见不散、乐团指挥，全部套这个模板。

## 3. 生产者-消费者与计算图

讲义说 99% 的实际并发问题都可以用生产者-消费者解决（master-slave / scheduler-worker 模式）。Producer 和 Consumer 共享一个缓冲区：有空格就放入，否则等待；有数据就取走，否则等待。同一个 object 的生产必须 happens-before 消费。

为了看清结构，把它简化成括号匹配：

```c
void T_producer() { printf("("); }
void T_consumer() { printf(")"); }
```

要求输出的括号序列合法，且嵌套深度不超过 n（缓冲区大小）。n = 3 时 `((())())` 合法，`(((())))` 和 `(())` 不合法。

生产/消费的条件就是：嵌套深度 `d < n` 可以生产，`d > 0` 可以消费。然后抄代码：

```c
void T_producer() {
  mutex_lock(&lk);
  while (!(depth < n)) { cond_wait(&cv, &lk); }
  assert(depth < n);
  depth++;
  printf("(");
  cond_broadcast(&cv);
  mutex_unlock(&lk);
}

void T_consumer() {
  mutex_lock(&lk);
  while (!(depth > 0)) { cond_wait(&cv, &lk); }
  assert(depth > 0);
  depth--;
  printf(")");
  cond_broadcast(&cv);
  mutex_unlock(&lk);
}
```

这里有个“看起来正确其实很危险”的细节：Producer 如果把 `broadcast` 换成 `signal`，它可能唤醒的是另一个等待中的 producer，而不是 consumer，于是大家继续睡，程序卡住。条件是“两种角色都可能满足/不满足”时，用 `broadcast` 最稳；用 `signal` 必须能证明被唤醒的线程确实能推进。

讲义还给了“奇怪”的同步题：若干线程分别死循环打印 `<`、`>`、`_`，要同步成总是出现 `<><_` 和 `><>_` 的组合。方法仍是回答三个问题：打印 `<` 的条件、打印 `>` 的条件、打印 `_` 的条件。能列出条件，就能用条件变量解决。

推广到计算图：DAG `G(V, E)`，节点是计算任务（可以用 shared memory），边 `(u, v)` 表示 v 要用 u 产生的值，也就是一个 happens-before 关系——v 开始时必须能看到 u 对共享内存的所有修改。这是理解并行计算非常基础的模型：只要节点独立计算时间足够长，算法就能高效并行；计算图还可以是动态的，一边算一边产生新节点。

实现方法有两种。给每个节点一个线程和条件变量：

```c
void T_u() {
  // u 的计算
  mutex_lock(v->lock);
  v->n_done++;
  cond_signal(v->cv);
  mutex_unlock(v->lock);
}

void T_v() {
  mutex_lock(v->lock);
  while (!(v->n_done == v->n_predecessors)) {
    cond_wait(v->cv, v->lock);
  }
  mutex_unlock(v->lock);
  // v 的计算
}
```

或者实现一个调度器（Executor Pool）：一个生产者 scheduler，多个消费者 worker：

```c
mutex_lock(&lk);
while (!(all_done || has_job(tid))) {
  cond_wait(&worker_cv[tid], &lk);
}
mutex_unlock(&lk);
if (all_done) break; else process_job(tid);
cond_signal(&sched_cv);
```

两种方法都是“生产 happens-before 消费”：前者 T_u 为 T_v 生产一份完成计数，T_v 消费够 `n_predecessors` 份才继续；后者 worker 生产 ready、消费 job。

讲义还提到一个坑：为每条边分配一把互斥锁、用 `acquire(lock of u->v)` / `release` 来实现 happens-before 的程序“能正常运行”，但那是 pthread mutex 不允许的 undefined behavior（在一个线程解锁、另一个线程加锁已经持有的锁）。同步要交给条件变量，不要拿互斥锁当信号用。

## 自测

1. 为什么 `cond_wait` 必须“释放锁”和“进入等待”同时完成？
   <details><summary>答案</summary>

   否则存在一个窗口：等待方释放了锁但还没挂到等待队列上，通知方此时拿到锁、改状态、`broadcast`，发现没有等待者就直接过去。等待方随后才睡下，永远等不到这次通知（lost wakeup）。把两步做成原子操作才没有这个窗口。

   </details>

2. `while (!cond) cond_wait(...)` 里的 `while` 为什么不能写成 `if`？
   <details><summary>答案</summary>

   因为被唤醒不等于条件成立：可能有多个等待者被 `broadcast` 唤醒而只有第一个能推进，也可能在唤醒到重新获得锁之间另一个线程改回了状态（Mesa 语义下 signal 只是“提示”）。醒来必须重新检查条件，不成立就继续等。

   </details>

3. 生产者-消费者里把 `broadcast` 改成 `signal` 可能出现什么问题？
   <details><summary>答案</summary>

   唤醒的可能是同类线程。例如 producer 放入数据后 `signal`，被唤醒的是另一个正等空位的 producer，它发现 `depth == n` 又睡回去，而真正能推进的 consumer 没被唤醒。如果所有等待者都是同类，系统就卡死。用 `broadcast` 或按角色分两个条件变量可以避免。

   </details>

4. 用条件变量实现计算图时，`v->n_done == v->n_predecessors` 这个条件为什么放在锁里检查？
   <details><summary>答案</summary>

   `n_done` 是被多个前驱线程并发修改的共享变量，读写都必须在锁内，否则会丢计数并且检查与等待之间会出现竞态。条件变量本身就要求与互斥锁配对使用：条件是对共享状态的判断，判断必须在持有锁时做。

   </details>

5. 为什么说“能列出同步条件”就等于“能解决问题”？
   <details><summary>答案</summary>

   因为条件变量的模板是固定的：等待方在锁内 `while (!cond) wait`，通知方在锁内改状态后 `broadcast`。剩下的唯一创造性工作是准确描述“什么状态下这个线程可以继续”。同步电路、join、乐团、括号、`<><_` 都是同一件事的不同条件表达式。

   </details>

## 与实验 / 前后讲的关系

- 13 讲丢掉确定性和顺序，14 讲用互斥找回“不并发”，本讲用条件变量找回“顺序”，三讲合起来才是完整的并发控制入门。16 讲会用信号量给出另一套等价原语。
- 与 lab：本讲没有直接对应的 lab 编号，但 M5 的线程库要求实现 `join()`，它的本质就是 `while (num_done != num_threads) cond_wait(...)`；M6 的并行任务划分（计算图、worker pool）用的正是本讲的两种实现方式。
- 17 讲会把这里“看起来正确”的坑系统化：死锁、lost wakeup、虚假唤醒、锁顺序。
- 讲义阅读材料：OSTEP 第 30 章（Condition Variables）。