# 18 · 并行算法与数据结构

**一句话：** 正确之后要谈性能：减少同步、利用局部性，才能让性能随 CPU 数量一起增长。

> 视频：[18 - 并行算法和数据结构](https://www.bilibili.com/video/BV1WqdTBiEkN/)
> 讲义：[lect18.md](https://jyywiki.cn/OS/2026/lect18.md)
> 专栏：[jyy 操作系统原理 2026](/learning/jyy-os/)

## TL;DR

- `sum++` 是并发编程的基本单位，也是可扩展性（scalability）的分水岭：完全 serializability 让性能无法随线程数增长。
- 并行算法靠**分解**：把问题切成计算图，只要 `job->run()` 的时间远大于互斥的时间，就能 scale up / scale out。
- 高性能计算天生并行，因为物理世界有空间局部性；Mandelbrot set 是 embarrassingly parallel 的典型，OpenMP 只要一行 `#pragma omp parallel for`。
- 并行数据结构的关键是**锁的拆分**：能用原子指令就不用锁，读写锁、分段锁、per-bucket 锁都属于这一类。
- 偷懒的正确姿势是 sloppy counter + `thread_local`：先记在线程本地，攒够一批再合并，用“最终一致性”换掉每次操作都抢全局锁。

## 1. 并行算法：分解计算图

讲义先做了个定量实验：固定 `sum++` 总次数，把它分到 T = 1, 2, 4, 8, 16 个线程上，分别用自旋锁、互斥锁、原子指令实现，每种重复 5 次，统计单次 `sum++` 的平均时间，存成 csv，再用 Jupyter Notebook 画出带 error bar 的图。结论是互斥锁版本几乎不随 CPU 增加而变快——因为它要求完全的 serializability。

想 scale，就得把工作切成可以并行的块：

```c
mutex_lock(&lk);
job = get();
mutex_unlock(&lk);

job->run();    // 绝大部分是线程本地计算
job->done();   // 让后继 job 可以开始
```

`job->run()` 的同步条件就是“所有前驱都执行完毕”：用条件变量直接等这个条件，或者用信号量准备“前驱个数”那么多把钥匙。只要 `job->run()` 远长于加锁时间，计算图的**宽度**就能被吃满，深度则决定关键路径。很多问题天生就是这种结构（讲义举了 LCS）。

**经典高性能计算**（HPC）源自数值密集型科学计算：物理系统模拟（核爆炸、有限元、天气预报、航天、制造、能源、制药）、挖矿（proof-of-work）、AI 推理。它们的共同点是物理世界的空间局部性：把空间划成网格，除边界外每块都能独立算。HPC-China 100 用的基准是 Linpack，即求解稠密矩阵 `Ax = b`，同样可以分块。Newton 法把非线性系统转成稀疏线性系统（FEM），也是一样。

更舒服的一类是 **embarrassingly parallel**：几乎不需要同步和通信。Tree search（fork-based DFS）、Monte Carlo 模拟、视频逐帧处理，以及 Mandelbrot set——每个像素的计算完全独立：

```c
for (int y = 0; y < H; ++y) {
  for (int x = 0; x < W; ++x) putchar(f(x, y) ? '*' : ' ');
  putchar('\n');
}
```

这类计算图可以静态切分，机器-线程两级任务分解，生产者-消费者就能实现“按轮同步”（每轮算一个 Δt）。工业界的两个代表是 MPI（message passing libraries）和 OpenMP（multi-platform shared-memory parallel programming，支持 C/C++ 和 Fortran）：

```c
#pragma omp parallel num_threads(128)
for (int i = 0; i < 1024; i++) { }
```

讲义用实验 `gpt.c` 举例：整个代码和并行相关的只有 5 行，`#pragma omp parallel for` 和 `#pragma omp parallel for collapse(2)`；如果没有 `-fopenmp` 编译选项，`#pragma` 会被直接忽略，程序照样正确、只是不快。真正困难的地方在别处：网络通信、功耗管理、稳定性和容错、软件和工具链。

## 2. 并行数据结构：把锁拆小

HPC 里 `sum++` 相对总计算量很小，不构成瓶颈。但操作系统内核、数据库、网络游戏服务器、HFT 这类系统里，`sum++` 本身就是负载。对它们可以放宽要求：不需要严格顺序，允许 load 看到“不太离谱”的旧值，只要最终一致。

**Sloppy counter。** 每个线程先加自己的本地计数，攒到 100 再合并进全局：

### 关键代码 / 命令

```c
int sum_local[MAX_TID];
void T_sum(int tid) {
  if (++sum_local[tid] == 100) {
    mutex_lock(&lk);
    sum += sum_local[tid];
    mutex_unlock(&lk);
    sum_local[tid] = 0;
  }
}
```

全局锁的竞争降到原来的 1/100。`int sum_local[]` 不好看，语言给了 `thread_local`（C++11 / C23）：每个线程自动得到一份拷贝，可以是任何类型，也可以赋初值。

```c
thread_local int sum_local;
void T_sum() {
  thread_local int t;   // 编译错误：thread_local 只能修饰静态/全局变量
  sum_local++;          // 每个线程有自己的 sum_local
}
```

实现上，不同线程取 `&sum_local` 必须得到不同地址。数据放在 `.tdata` / `.tbss` 段（大小编译时确定），x86-64 用 `fs` 段寄存器做 TLS base：`int x` 是 `x(%rip)`，局部变量是 `y(%rsp)`，`thread_local int z` 是 `z(%fs)`。初始化更麻烦：`thread_local int x = 42;` 必须在每次线程创建时赋值。

**锁的拆分。** 数据结构的本质是 ADT（array、list、tree、graph），它们天生分散存储，于是又有访问的局部性：读写数据结构的一部分，未必需要锁住整个结构。

- 能用原子指令就不用锁（`mymalloc` 的 Online Judge 就这么逃课）。
- Reader/writer lock（`pthread_rwlock_t`）：读并行、写互斥。
- Segment/element-wise lock：按段或按元素加锁。

**Hash table 是标准例子。** `hash(key)` 转成数组下标，O(1) 插入/删除/查找，天然可以 per-bucket lock，甚至每桶一把读写锁。麻烦在 open addressing：并发的查找、删除、遍历都要处理 tombstone；resize 会“摧毁”已有数组，简单做法是 resize 期间阻止一切并发访问（resize 相当于持有 write lock），于是每个操作都要同时拿 bucket lock 和 resize lock——现在能看出死锁是怎么来的了。复杂做法讲义直接写成 `!_(@#^_@&%^!(_#&(!@_&`。结论是：对库函数保持敬畏之心。

## 自测

1. 为什么互斥锁版的 `sum++` 加到 16 个线程也不变快？
   <details><summary>答案</summary>

   因为每次 `sum++` 都进入同一个临界区，互斥锁把所有线程串行化（完全 serializability），吞吐上限就是单线程的临界区吞吐。增加线程只增加排队，不增加并行度；而且缓存行在核间来回弹，实际还可能更慢。

   </details>

2. 什么样的计算图适合用“分解 + 线程池”扩展？“`job->run()` 远大于加锁时间”这个条件为什么重要？
   <details><summary>答案</summary>

   宽度大、块之间依赖少、单块计算量大的图，典型是网格划分、Mandelbrot、LCS 这类。同步本身是串行开销，若单块计算时间和取任务/加锁的时间同量级，Amdahl 定律下加速比会被同步开销吃掉，多线程反而更慢；只有计算远大于同步，加线程才有收益。

   </details>

3. sloppy counter 为什么允许“看到旧值”？它牺牲了什么、换来了什么？
   <details><summary>答案</summary>

   每个线程只在自己的 `sum_local` 上累加，别的线程暂时看不到这部分增量，所以全局 `sum` 是滞后的。牺牲的是读的实时性/严格顺序（最终一致性），换来的是把 100 次全局锁竞争压缩成 1 次，显著提升可扩展性。它适合计数类、允许最终一致的场景，不适合必须读到精确当前值的场景。

   </details>

4. `thread_local` 变量为什么必须用段寄存器寻址，而不能像普通全局变量一样用 `%rip` 相对寻址？
   <details><summary>答案</summary>

   因为要求同一个变量名在不同线程里得到不同地址。`%rip` 相对地址对所有线程是同一个虚拟地址，无法区分线程；把变量放进 `.tdata`/`.tbss`，每个线程的 TLS 块基址不同，再用 `fs` 段寄存器指向当前线程的 TLS base，`z(%fs)` 就随线程变化。代价是首次访问需要 TLS 初始化。

   </details>

5. 为什么哈希表 resize 会让并发实现变复杂？
   <details><summary>答案</summary>

   resize 要重新分配数组并把所有元素搬到新桶，期间元素位置改变，正在进行的查找/插入/删除可能读到旧表或半搬移状态。简单方案是 resize 期间独占（write lock），但每个操作都得多拿一把 resize lock，既降低并发又引入锁顺序问题；复杂方案要支持增量搬移并处理并发遍历。

   </details>

## 与实验 / 前后讲的关系

- 14–17 讲解决“对不对”，本讲开始解决“快不快”；`sum++` 的三种实现对比是把两者连起来的实验。
- 与 lab：M5 的线程库和并行任务要求程序在多核上真的变快，本讲的 sloppy counter、`thread_local`、细粒度锁就是最直接的优化手段；mymalloc 的 OJ 也鼓励用原子指令绕开锁。
- 19 讲把这个思路推到极端：连线程本身都太贵，于是有了协程和 goroutine；20 讲再把执行单元缩小到 SIMT 的线程束。
- 讲义阅读材料没有指定章节，可对照 OSTEP 第 29 章（基于锁的并发数据结构）。