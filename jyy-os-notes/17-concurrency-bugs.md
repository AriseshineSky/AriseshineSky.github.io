# 17 · 并发 Bug 和应对

**一句话：** 并发程序的所有失败几乎都能归到四类：死锁、数据竞争、原子性违反、顺序违反。

> 视频：[17 - 并发 Bugs 和应对](https://www.bilibili.com/video/BV1Jg96BjE68/)
> 讲义：[lect17.md](https://jyywiki.cn/OS/2026/lect17.md)
> 专栏：[jyy 操作系统原理 2026](/learning/jyy-os/)

## TL;DR

- 并发编程难在人是 sequential creature：“理解所有行为”是 NP-Hard，只能 learn from mistakes，把 bug 归类。
- 死锁的四个必要条件是 mutual-exclusion、wait-for、no-preemption、circular-chain；实际系统里唯一实用的是打破 circular-chain，即 lock ordering。
- 不上锁就有**数据竞争**：不同线程同时访问同一内存、至少一个是写。C/C++ 里这是 undefined behavior。
- 上了锁也还有**原子性违反**（AV）和**顺序违反**（OV）。实证研究统计 105 个真实系统 bug，97% 的非死锁并发 bug 属于这两类。
- 工具是可以造的：`LD_PRELOAD` 拦截 `pthread_mutex_lock` 建锁依赖图查 ABBA（lockdep），ThreadSanitizer 查 happens-before race。

## 1. 死锁：AA 与 ABBA

死锁的定义：一组线程中每个成员都在等另一个成员（包括自己）采取行动。两种最小形态：

- **AA 死锁**：同一个线程对同一把 `pthread_mutex_lock` 加锁两次。mutex 不可重入，第二次永远阻塞。看起来傻，但多层函数调用（递归）、隐藏的控制流（callback、信号、中断）都会让你犯。
- **ABBA 死锁**：哲学家先拿左手叉子再拿右手叉子，`mutex_lock(&avail[lhs]); mutex_lock(&avail[rhs]);`，所有人拿到左手叉子后循环等待。

```c
void T_philosopher() {
  mutex_lock(&avail[lhs]);
  mutex_lock(&avail[rhs]);   // 五个人都卡在这里
  // ...
}
```

死锁的四个必要条件（System deadlocks, 1971，把锁理解成桌上的一把钥匙）：

1. **Mutual-exclusion**：一把钥匙只能被一个人拿到，拿到才能继续。
2. **Wait-for**：拿到钥匙的人还想要更多钥匙。
3. **No-preemption**：不能抢别人的钥匙。
4. **Circular-chain**：形成循环等待。

所谓“必要”，就是打破任意一条就不会死锁。讲义逐条评估：打破 mutual-exclusion 等于把锁的定义整个改掉，需要代码彻底重构（比如改成向 T_waiter 发消息）；打破 wait-for 是“一把大锁保平安”（性能差）或 transaction memory（极难实现）；打破 no-preemption 要能回滚已执行的操作，又是 transaction memory；只有打破 circular-chain 的 lock ordering 实用。

**Lock ordering**：任意时刻系统中的锁是有限的，给所有锁编号，严格按从小到大的顺序获取。正确性证明很短：任意时刻总有一个线程获得编号最大的锁，它总能继续运行，所以不会成环；这个论证还能扩展到 lock group。麻烦在于规模——Linux 内核文档说得直白：新加一把锁时，你根本不知道该把它插进 5000 把锁的层级里的哪个位置。所以更好的做法是封装：锁不暴露在头文件里，也不在持锁时调用本文件之外的非平凡函数。

工程上的答案是“做最坏的假设”：项目规定必须用 RAII，必须写明 lock ordering；更进一步，不信任任何程序员，每次 acquire/release 都打日志。如果存在线程既有 A → B 又有 B → A，直接报错。

### 关键代码 / 命令

```bash
LD_PRELOAD=./locktrace.so ./a.out | python3 check.py
```

lockdep 就是这么做的：拦截 `pthread_mutex_lock`/`unlock`，运行时维护“已持有锁 → 新获取锁”的有向边邻接矩阵，加边前检查是否成环。可能错杀个别正确情况（A → B → spawn → B → A），但那种代码的心智负担本就该避免。

## 2. 不上锁就没有死锁，但有数据竞争

数据竞争（data race）：不同线程同时访问同一内存，且至少有一个是写。

```c
void T_alipay() { if (balance >= amount) { balance -= amount; } }
void T_sum()    { sum++; }
```

以 `sum++` 为例，它其实是 load-modify-store 三条指令，两个线程交错就会丢更新。讲义说，你们遇到的 bug 几乎都是两种情况的变种：**上错了锁**（T_1 锁 A 改 `sum`，T_2 锁 B 改 `sum`）和**忘记上锁**。真实系统更难：被访问的“内存”可以是全局变量、堆、栈；“访问”可能在你没读过的汇编里，甚至是一条 `ret` 指令（讲义说这曾埋下本课最高光的 bug，直接引出 Read-Copy-Update）。

race 的后果取决于时序，跑得快跑得慢结果截然不同。C/C++ 的立场很硬：data race 是 undefined behavior，用了就是你错。Java Memory Model 则试图“定义”race 的可能行为。

检测思路是记录所有 lock/unlock 和 load/store，判断两个访问之间有没有 happens-before。ThreadSanitizer（TSAN）做的就是这件事：找“不同线程、同一变量、至少一个写、且没有 happens-before 关系”的访问对。但它不是万能的——真触发一个 happens-before race 仍然可能需要特定调度。

### 1.1. Aside：伤人性命的并发 Bug

Therac-25 放疗事故（1985–1987）由事件驱动的并发 bug 导致，至少 6 人死亡。软件里的不变式是

```text
assert mode in [Electron(Low), XRay(High)]
assert beam_flattener in [On, Off]
assert not (mode == XRay(High) and beam_flattener == Off)
```

操作员在 Electron (Low) 下选 X-Ray (High)，机器开始移动 beam flattener（约 8 秒）；期间切回 Electron (Low)（正常），再迅速切回 X-Ray (High)，此时 assert 失败（Malfunction 54），操作员下意识按了 Continue。更早的 Therac-20 用电路互锁强制实现这个约束，会直接停机。修复后还有第二个杀人 bug：若操作员在计数器溢出的瞬间发命令，机器会跳过部分 beam accessory 的配置。最终方案是独立的硬件安全机制。教训是：我们太容易假设“模式切换立即生效”，而实际它需要时间、在未来才生效；没有副作用（pure function）就没有并发问题。

## 3. 都上锁了，还有原子性和顺序问题

Threads cannot be implemented as a library。互斥锁提供原子性，忘了就是**原子性违反**（Atomicity Violation, AV）；条件变量/信号量提供同步，忘了就是**顺序违反**（Order Violation, OV）。

ASPLOS'08 的实证研究收集了 105 个真实系统的并发 bug（MySQL 14/9、Apache 13/4、Mozilla 41/16、OpenOffice 6/2），结论是 97% 的非死锁并发 bug 都是原子性或顺序错误——人类确实是 sequential creature。

- **AV（ABA 型）**：代码被别人“强势插入”。即便每一处都上了锁（没有数据竞争），本应原子完成的“检查 + 动作”仍可能被打断。例子是 Diablo I 的复制物品，以及 Therac-25 里“移动 Mirror + 设置状态”两件事被拆开。
- **OV（BA 型）**：事件没按预定顺序发生。典型是 concurrent use-after-free；即使没有 UAF，speculative execution 也能造出 GhostRace。

```c
// 各自都上了锁，但整体不是原子的：AV
T_1: lock(&A); if (ptr) { /* ... */ } unlock(&A);
T_2: lock(&B); ptr = NULL; unlock(&B);
```

对策仍是 harness engineering：把整个执行对齐到时间轴，给每个函数调用标注“做了什么”，再用工具或 AI 查“疑似不该被打断 / 顺序错误”的事件；让 trace 可审计（比如每个函数返回时审计这段时间系统做了什么）。讲义把这类“非形式语义（informal semantics）”看作 Agentic AI 时代的可行方向。

## 自测

1. AA 死锁和 ABBA 死锁分别违反了四个必要条件中的哪几条？
   <details><summary>答案</summary>

   AA 死锁是同线程重复加同一把不可重入锁：它已经持有钥匙（mutual-exclusion 成立）、又在等同一把钥匙（wait-for 成立）、没人能替它释放（no-preemption 成立），但严格说不构成“循环链”，而是自我等待，可视为长度为 1 的环。ABBA 是标准四条件全占：互斥、持有并等待、不可抢占、循环等待。

   </details>

2. 为什么 lock ordering 的证明只要一句“总有线程持有编号最大的锁”？
   <details><summary>答案</summary>

   因为所有线程都按编号递增获取锁，任何等待边都指向编号更大的锁。若存在环，沿着环走锁编号严格递增，回到起点就要求编号大于自身，矛盾。于是持有最大编号锁的线程不可能在等别人，必然能继续运行并释放，系统不会永久停住。

   </details>

3. `sum++` 为什么是数据竞争？把两处 `sum++` 都放进不同的锁里为什么仍然是 bug？
   <details><summary>答案</summary>

   `sum++` 编译成 load / add / store，两条执行流交错会丢更新，且至少一个访问是写，所以是 data race。用两把不同的锁，两个线程之间没有建立任何 happens-before，保护的不是同一个临界区，交错依旧可能，因此仍是数据竞争。

   </details>

4. 有数据竞争但没有死锁，为什么还可能错？AV 和 OV 各举一例。
   <details><summary>答案</summary>

   因为“每处都上锁”只保证单个访问原子，不保证跨多个访问的整体原子性和顺序。AV：检查 `ptr` 非空和用它之间被另一个线程置空（各自都有锁）。OV：线程 A 初始化对象、线程 B 使用对象，但缺少同步，B 可能在 A 完成前就看到对象（甚至 concurrent use-after-free）。

   </details>

5. TSAN 和 lockdep 分别在查什么？各自的局限是什么？
   <details><summary>答案</summary>

   TSAN 查数据竞争：寻找不同线程、同一变量、至少一个写、且没有 happens-before 关系的访问对。局限是真实触发仍依赖特定调度，可能漏报。lockdep 查潜在 ABBA 死锁：用 `LD_PRELOAD` 拦截加解锁，维护锁依赖图并检测成环。局限是可能误报（A → B → spawn → B → A 这类合法情形），且只覆盖它拦得到的锁 API。

   </details>

## 与实验 / 前后讲的关系

- 14 讲建立互斥，15、16 讲建立同步，本讲是反面清单：这三件工具用错了分别会得到死锁、数据竞争、AV/OV。
- 与 lab：本讲没有直接编号，但 M5 的线程库和 M6 的并行任务里，锁顺序、计数器和条件检查是最常见的挂点；lockdep/TSAN 的思路也正是 lab 里“让程序自己报告问题”的做法。
- 18 讲换一个方向：既然锁会毁掉可扩展性，就去看并行算法和并行数据结构如何减少同步。
- 讲义阅读材料：OSTEP 第 32 章（Concurrency Bugs）。