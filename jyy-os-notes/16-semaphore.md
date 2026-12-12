# 16 · 并发控制：同步与信号量

**一句话：** 把互斥锁的“一把钥匙”推广成计数器，就用 P/V 同时做互斥和计数型的同步。

> 视频：[16 - 并发控制：信号量](https://www.bilibili.com/video/BV1yQogB2Esf/)
> 讲义：[lect16.md](https://jyywiki.cn/OS/2026/lect16.md)
> 专栏：[jyy 操作系统原理 2026](/learning/jyy-os/)

## TL;DR

- 同步的本质是造出一次 happens-before：`P`（Acquire）拿走一个 token，`V`（Release）放回一个 token，每个成功返回的 `P` 都能配上一个先发生的 `V`。
- 信号量就是“带计数器的互斥锁”：`P` 是 `while (!(count > 0)); count--;`，`V` 是 `count++;`。初始 count 相当于预先执行了 count 次 `V`。
- 三种用法：count = 1 当互斥锁；s = 0 做一次临时 A → B；count = n 控制并发数不超过 n。计算图可以为每条边或每个节点计数。
- 生产者-消费者用 `empty`/`fill` 两个信号量就写完，还能精确维持 `empty + fill + P_hold + C_hold = depth` 这个全局不变式。
- 信号量的短板是“只认计数器”：条件若是“`<` 或 `>` 都能打印”这种“或”，或者带 `open`/`close` 的增强版，就只能退回条件变量或引入调度线程。

## 1. 从计算图到“桌上多把钥匙”

上一讲用条件变量实现了任意有向无环图（DAG）的同步：边 `u → v` 表示 u 的计算 happen-before v 的计算。讲义先给了一个“奇妙的想法”——直接用互斥锁实现同步：为每条边 e: u → v 准备一把锁，并由管理员收走钥匙。

```c
T_main: lock(e); spawn_threads();
T_u:    work(u); unlock(e);   // 做完任务，把钥匙放回桌上
T_v:    lock(e); work(v);     // 拿到钥匙才能开始
```

它能跑，是因为 acquire/release 天然建立了 happens-before；但这是 pthread mutex 不允许的 undefined behavior（在一个线程解锁、另一个线程去加另一把已被持有的锁）。

把“一把钥匙”松开成“多把钥匙”，思路就通了：Acquire 是 `while (!(k == 1)); k = 0;`，Release 是 `k = 1;`。既然可以有一个 k，为什么不允许 `k > 1`？于是：

- Acquire：`while (!(c > 0)); c--;`
- Release：`c++;`

现实中的比方是停车场、游泳馆、餐厅：有空位就直接进，没有就排队。恭喜，你发明了信号量（semaphore）。

## 2. 信号量 API 与 P/V 语义

信号量 = 带一个计数器 count 的互斥锁。`P`（Prolaag，try + decrease，也叫 down/wait）拿走一个 token，`V`（Verhoog，increase，也叫 up/post/signal）放回一个 token。

### 关键代码 / 命令

```c
void P(sem_t *sem) {          // Acquire
  mutex_lock(&sem->lk);
  while (!(sem->count > 0)) {
    cond_wait(&sem->cv, &sem->lk);
  }
  sem->count--;               // 消耗一个 token
  mutex_unlock(&sem->lk);
}

void V(sem_t *sem) {          // Release
  mutex_lock(&sem->lk);
  sem->count++;               // 创建一个 token
  cond_broadcast(&sem->cv);
  mutex_unlock(&sem->lk);
}
```

这一版 P/V 依赖 `mutex` 与 `cond_wait`；不依赖任何锁、直接用原子操作和 `k_wait` 写出来的版本，以及它的实测数据，在 [31 (Aside) · 用 C 实现互斥锁和信号量](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/jyy-os-notes/31-locks-in-c.md)。

两条性质值得记住：初始的 `count` 相当于先执行了 count 次 release（桌上本来就有这么多钥匙）；每个 `P` 都能找到一个和它配对、且发生在前面的 `V`，所以 `P` 返回时 token 一定真实存在。讲义也提醒了一句：信号量只管出入口，停车位本身还需要别的机制管理。

## 3. 用信号量实现同步

**当互斥锁用。** `sem_t sem = SEM_INIT(1);` 就是“只有一个车位的停车场”。`lock()` 是 `P(&sem)`，`unlock()` 是 `V(&sem)`。所以说互斥锁是信号量的特例，信号量是互斥锁的扩展。

**做一次临时的 happens-before。** `s = 0`，A 里 `V(s)`，B 里 `P(s)`，就得到 A → B。这正是开头“用锁做同步”的合法版本。

**控制并发数 ≤ n。** 游泳池手环、停车场车位、餐厅桌子，计数本身就是需求。

**实现计算图。** 对 join 来说，可以“为每条边计数”：worker 结束 `V(done_t)`，main 依次 `P(done_1) … P(done_n)`；也可以“为每个节点计数”：worker 各 `V(done)` 一次，main 收齐 n 个手环。推广到任意 DAG：

```c
// 每条边 e: u -> v 一个信号量，初值 0
T_u: work(u); V(e);      // 做完把钥匙放到这条边上
T_v: P(e); work(v);      // 拿到钥匙才开始

// 或者每个节点 u 一个信号量，初值为 u 的入度
T_u: for (each in-edge) P(u); work(u);
```

## 4. 生产者-消费者：信号量最漂亮的例子

把生产者-消费者简化成打印括号、缓冲区深度为 `depth`：

```c
sem_t empty = SEM_INIT(depth);   // 空位
sem_t fill  = SEM_INIT(0);       // 已放入的数据

void T_produce() { P(&empty); printf("("); V(&fill); }
void T_consume() { P(&fill);  printf(")"); V(&empty); }
```

从 empty 桌上拿钥匙 → produce → 往 fill 桌上放钥匙；消费者反过来。全局不变式是

```text
empty + fill + P_hold + C_hold = depth
```

每个线程手里的 `P_hold`/`C_hold` 就是它已经拿走、还没还回去的 token，所以这个等式恒成立。讲义的类比是“把球从 empty 口袋取走、push 后放入 filled 口袋”。一个坑：produce/consume 本身是并行的，`printf` 是线程安全的，但你自己实现的缓冲区数据结构仍然需要额外的互斥。

## 5. 信号量 v.s. 条件变量

信号量干净、优雅，完美解决生产者-消费者；但 `count` 不总能代表同步条件。条件变量万能（任何全局状态都能当条件），代价是 `while (!cond) wait(...)` 那段自旋/模板代码“看起来脏”。

讲义用两个反例说明边界。

**`<><_` 问题。** 三类线程死循环打印 `<`、`>`、`_`，要同步出 `<><_` 和 `><>_`。打印 `_` 之后，“可以打印 `<` **或** `>`”——这个“或”单个信号量表达不了。硬要做也行：给每个字符一个信号量，打印完 `_` 抛硬币决定唤醒谁；但那已经不是信号量的语义了。信号量必须等“一个计数器”，条件变量可以等“任意全局状态的条件”。

**哲学家吃饭。** 五个哲学家，吃饭要同时拿到左右手叉子。条件变量的写法是 `while (!(avail[lhs] && avail[rhs])) wait;`，背模板即可。直接用信号量 `P(&sem[lhs]); P(&sem[rhs]);` 看起来没问题，实际会 ABBA 死锁。两个 workaround：额外用一个信号量限制同时上桌的人数不超过 4（五人中至少一人能拿到两把叉子）；或者给叉子编号、永远先拿编号小的（lock ordering）。能用，但不“优雅”——数值型资源不总能代表同步条件。

**增强版生产者-消费者。** 四类线程 `put`/`get`/`close`/`open`：`close` 后要等所有正在进行的操作结束才能关，`open` 要能重新打开。条件变量里就是一次 `broadcast` 加对 `all_closed`、`can_reopen` 的判断；信号量实现起来非常麻烦。

反过来，用信号量实现条件变量也不是小事。讲义引了 2003 年的报告说这件事 surprisingly tricky：

```c
void wait(cond_t *cv, mutex_t *mutex) {
  cv->nwait++;
  mutex_unlock(mutex);
  P(&cv->sleep);          // 唤醒可能在这里丢失
  mutex_lock(mutex);
}
void broadcast(cond_t *cv) {
  mutex_lock(&cv->lock);
  for (int i = 0; i < cv->nwait; i++) V(&cv->sleep);
  cv->nwait = 0;
  mutex_unlock(&cv->lock);
}
```

问题叫**唤醒丢失**（lost wakeup）：一个“早就 wait 但还没执行到 P”的线程会抢走这次唤醒。release-wait 必须是不可分割的原子操作，这件事只能交给操作系统，实际实现靠 futex。另一个办法是引入一个“调度线程” T_waiter（就像哲学家问题里发叉子的服务员），把全局条件一起送给它，由它决定谁继续：

```c
void T_philosopher(int tid) {
  while (1) { send_message_to_waiter(); P(&can_proceed[tid]); }
}
```

看起来多了一次消息传递，但调度本身几乎是 O(1)，只要任务分解得当，性能损失可以忽略。

## 自测

1. 为什么说“初始 count = n 相当于执行了 n 次 release”？
   <details><summary>答案</summary>

   因为 `V` 只做 `count++`，`P` 只做 `count--` 并等待 `count > 0`。构造时直接把 count 置成 n，和先连续 V 了 n 次在状态上完全等价：此时允许 n 个 `P` 立即返回，第 n+1 个 `P` 会阻塞，直到有人 `V`。

   </details>

2. 用信号量实现 join，为什么“每个节点计数”和“每条边计数”都能工作？
   <details><summary>答案</summary>

   两者都在为 happens-before 关系计数。每条边计数时，前驱 `V(e)`、后继 `P(e)`，一个 token 对应一条依赖；每个节点计数时，节点 u 的信号量初值取 u 的入度，u 自己 `P(u)` 入度次，等价于“收齐所有前驱的 token”。join 是所有前驱都结束时才继续，所以 main 依次 `P(done_t)` 或收 n 个 `P(done)` 都成立。

   </details>

3. 生产者-消费者里 `empty + fill + P_hold + C_hold = depth` 是怎么保持的？
   <details><summary>答案</summary>

   每次 `P(&empty)` 让 `empty` 减一、`P_hold` 加一；`V(&fill)` 让 `fill` 加一、`P_hold` 减一。消费者方向同理。每一步都是“一侧减一、另一侧加一”，总量不变，而初始时 `empty = depth`、其余为 0，所以恒等式始终成立。

   </details>

4. 五个哲学家、每人 `P(&sem[lhs]); P(&sem[rhs]);` 为什么会死锁？两种 workaround 分别打破了哪个必要条件？
   <details><summary>答案</summary>

   五人同时拿到左手叉子后都在等右手叉子，形成循环等待（circular-chain），且叉子不可抢占、每人已持有一把（no-preemption / wait-for）。限流信号量让最多 4 人上桌，5 把叉子中必有一人拿到两把，循环等待无法形成；lock ordering 规定先拿编号小的叉子，也就消除了环。

   </details>

5. 用信号量实现条件变量时，“唤醒丢失”具体发生在哪个窗口？
   <details><summary>答案</summary>

   在 `nwait++` 之后、真正 `P(&cv->sleep)` 之前。此时线程已经登记为等待者，但还没在信号量上排队；`broadcast` 看到 `nwait` 非零就发出 `V`，这个 token 被别的 `P`（或之后才进入的线程）拿走，正在 wait 的线程永远等不到属于自己的唤醒。根因是“释放锁 + 进入等待”没有做成原子操作。

   </details>

## 与实验 / 前后讲的关系

- 13 讲丢掉了顺序，14 讲用互斥拿回“不并发”，15 讲用条件变量拿回“顺序”，本讲给出同一件事的另一种原语：计数型同步。三种原语可以互相实现，但代价不同。
- 与 lab：本讲在映射表里没有直接对应编号，但它描述的模式在 M5（线程库与 `join`、计算图任务划分）和 M6（并行任务调度）里都会用到——用信号量等“收齐 n 个完成”往往比条件变量更短。
- 17 讲把这里埋下的坑系统化：ABBA 死锁、数据竞争、原子性违反和顺序违反，以及对应的 Sanitizer 类工具。
- 讲义阅读材料：OSTEP 第 31 章（Semaphores）。