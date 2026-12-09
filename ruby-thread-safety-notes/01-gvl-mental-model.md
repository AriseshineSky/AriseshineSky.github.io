# 01 · 心智模型：并发、并行，以及 GVL 到底保证了什么

> 对照 **CRuby 3.3.8 / 3.4.11**、**Rails 8.1.3**；实验在本机跑过。
> 系列导航：[Ruby/Rails 线程安全·高级课堂](./README.md)。

培训的第一天不讲锁，先把三个词分开，否则后面每一次讨论都会跑偏：

| 概念 | 含义 | 在 Ruby 里的对应物 |
| --- | --- | --- |
| **并发（concurrency）** | 多个任务在**时间上重叠**地推进（不一定同时执行） | `Thread`、`Fiber`、异步 IO |
| **并行（parallelism）** | 多个任务在**同一时刻**真正同时执行 | 多进程（Puma workers）、Ractor、C 扩展里的线程 |
| **线程安全（thread safety）** | 多线程并发调用同一段代码/同一份状态，**不需要调用方额外同步**，结果仍正确 | 本文要训练的东西 |

一句话：**并发是"怎么排班"，并行是"几个人同时干"，线程安全是"同时干也不会出错"。**

## 1. CRuby 的线程模型：一个 GVL，多个线程

CRuby 有真正的 OS 线程（`Thread.new` 每个都是 pthread），但同一时刻**只有一个**能执行 Ruby 字节码：
它必须持有 **GVL（Global VM Lock，旧称 GIL）**。所以 CPU 密集的纯 Ruby 代码**不会并行**：

```ruby
t0 = Process.clock_gettime(Process::CLOCK_MONOTONIC)
4.times.map { Thread.new { 200_000_000.times { |i| i * 2 } } }.each(&:join)
puts(Process.clock_gettime(Process::CLOCK_MONOTONIC) - t0)   # ≈ 与串行相同
```

但**阻塞操作会释放 GVL**：`IO`、`sleep`、数据库驱动、`Queue#pop` 等——这时别的线程可以跑。
这就是"Ruby 用线程做 IO 并发"能成立的原因，也是 Rails 里 Puma 多线程模型的根基。

## 2. 两层调度：为什么"OS 抢占"不等于"Ruby 交错"

最容易被讲错的一点：线程切换不是 Ruby 创造的，但**Ruby 层的交错**确实是 Ruby 控制的。因为它有两层：

| 层 | 决定什么 | 谁在控制 |
| --- | --- | --- |
| OS 调度器 | 哪个内核线程（LWP）此刻占用 CPU 核 | 内核：时间片、优先级、抢占 |
| **GVL** | 哪个 Ruby 线程**可以执行 Ruby 字节码** | CRuby：只有持锁者能进 VM |
| **中断检查点** | 持锁者何时把锁交出去 | CRuby：`RUBY_VM_CHECK_INTS` |

OS 随时可以抢占正在跑 Ruby 的那个线程——**但抢占时别的 Ruby 线程拿不到 GVL，所以依然不能执行
Ruby 代码**。OS 抢占只造成"Ruby 线程暂时不在跑"，不造成 Ruby 层的交错。
真正制造交错的是 **GVL 的移交**，而移交只发生在检查点。所以更准确的说法是：

> **Ruby 不控制 OS 调度，它控制"谁能持有 GVL"；因为执行 Ruby 代码必须先持锁，
> GVL 的移交点就等价于 Ruby 层的调度点。**

### 检查点长什么样（源码证据）

`insns.def` 里带 `RUBY_VM_CHECK_INTS(ec)` 的指令集中在**控制流**上（本机 `~/src/ruby`）：

```text
1245 jump          1258 branchif      1273 branchunless
1288 branchnil     1191 leave         1227 throw
```

再加方法调用（`send`）与所有阻塞操作（`sleep`、IO、`Queue#pop`、`Mutex#lock`，走
`rb_thread_call_without_gvl` 显式放锁）。**回边就是 `jump`（向后跳）**——这就是"循环每轮有一次
让出机会"的来源。

### 时间片是谁在数：一个定时器线程

CRuby 有一个 timer thread，按 `thread_default_quantum_ms = 100`（`thread.c:122`，
可用环境变量 **`RUBY_THREAD_TIMESLICE`** 改，单位毫秒）醒来，给当前持锁线程发信号置"中断标志"；
**真正交锁发生在这个线程下一次走到检查点时**。所以它是"计时器触发 + 协作式让出"的混合：

```text
timer(每 100ms) → 给持锁线程发信号 → 置 interrupt_flag
                                      ↓
              持锁线程下一次执行 jump / branchif / send / 阻塞调用
                                      ↓
                        RUBY_VM_CHECK_INTS → 交 GVL → 别的线程跑
```

这解释了一个常见现象：**循环里没有方法调用，但每轮都有回边，所以两个线程照样交替推进**——
交错发生在"两条 Ruby 语句之间"，而不是语句内部。

### C 层面：GVL 交接到底怎么实现

"睡在条件变量上"这句话要落到代码上，得先纠正一个直觉：**CRuby 没有一把叫 GVL 的互斥锁**。
4.x 里"谁有权执行 Ruby 代码"由每个 ractor 的调度器结构表示（`thread_sched.h:181`）：

```c
struct rb_thread_sched {
    rb_nativethread_lock_t lock_;              // 保护下面所有字段
    struct rb_thread_struct *running;          // 持有执行权的线程（≈ GVL 持有者）
    struct rb_thread_struct *runnable_hot_th;  // 刚跑过的线程，可被优先唤醒
    struct ccan_list_head readyq;              // 可运行队列
    bool enable_mn_threads;                    // M:N 模式开关
};
```

**`sched->running == th` 就等价于"th 持有 GVL"**。所以"拿锁/放锁"其实是"在 `lock_` 保护下
把 `running` 换成自己/别人"。

**等待端**（`thread_sched.c:766` 起，`thread_sched_wait_running_turn()` 节选）：

```c
while ((next_th = sched->running) != th) {          // ← 虚假唤醒在这里被消化
    if (th_has_dedicated_nt(th)) {                  // 有专属原生线程（默认 1:1）
        thread_sched_set_unlocked(sched, th);        // 放掉 lock_
        rb_native_cond_wait(&th->nt->readyq, &sched->lock_);   // ← 真正睡下去
        thread_sched_set_locked(sched, th);          // 醒来后重新持有 lock_
    }
    else {
        coroutine_transfer0(th->sched.context, nt->nt_context, false);  // M:N：纯用户态栈切换
    }
}
```

**唤醒端**（`thread_sched_wakeup_next_thread()`）：从 `readyq` 摘一个 → `thread_sched_set_running()`
（即交 GVL）→ `thread_sched_wakeup_running_thread()` → `rb_native_cond_signal()`。
用的是 **`signal`（唤醒一个）而不是 `broadcast`**，所以没有惊群；`broadcast` 只用于 Ractor barrier、
关机这类"全体放行"的场合。底层原语就是 pthread（`thread_pthread.c:213/237`），Linux 上由 glibc
用 **futex** 实现——一次交接 ≈ 一次 `FUTEX_WAKE` + 一次 `FUTEX_WAIT`：

```c
/* thread_pthread.c:213，注意要重试 EAGAIN */
void rb_native_cond_signal(rb_nativethread_cond_t *cond) {
    int r;
    do { r = pthread_cond_signal(cond); } while (r == EAGAIN);
    if (r != 0) rb_bug_errno("pthread_cond_signal", r);
}
```

还有两个细节：

- **定时器不抢锁**：它只给持锁线程置中断标志，真正的换手发生在该线程下一个检查点（见上一节）；
- **`runnable_hot_th`**：刚跑过的线程可被优先唤醒"抢回"执行权，减少多核上的核间迁移。

**实测**（`strace -f -c -e trace=futex`）：两个 CPU 密集线程跑约 2.4 s 的工作，全程只有 **57 次
futex 调用**（≈28 次交接，对应 100 ms 量子）——没有自旋，没有惊群。

### 交接贵不贵：实测切换率与浪费排序

机制在上节已经看过：等待者睡在条件变量上、不自旋，唤醒只 `signal` 一个线程。所以"OS 把 CPU
给了一个拿不到 GVL 的线程"最坏只是**一次唤醒 + 一次立刻入睡**，不会烧 CPU。
实测（统计 `/proc/self/task/*/status` 的切换数）：

| 场景 | 墙钟 | 上下文切换 | 折算 |
| --- | --- | --- | --- |
| 纯 CPU 1 线程 | 0.66 s | 4 | — |
| 纯 CPU 2 线程 | 1.36 s | 136 | **~100 次/秒** |
| 纯 CPU 4 线程 | 2.73 s | 273 | ~100 次/秒 |
| sleep 型 IO 2 线程 | 0.21 s | 4 | 阻塞不增加切换 |
| **每轮 `Thread.pass`** | **98.84 s** | **133_346** | ~1349 次/秒 |

三条读数：

1. **默认调度几乎不浪费**：2 线程跑 1.36 s 只有 136 次切换 ≈ `1.36 / 0.1` 个 100 ms 量子——
   **每 100 ms 才交一次锁**，不是每个 OS tick 都交；
2. **IO 阻塞不引起交接**：`sleep` 的线程主动放锁去睡，另一个直接接管；
3. **真正的浪费来自显式让出**：`Thread.pass` 每轮一次 → 13 万次切换、**慢 72 倍**（约 **2.5 µs/次交接**）。

"没有并行"的代价也能算出来：4 线程 2.73 s vs 单线程 0.66 s × 4 = 2.64 s，**多出约 3%**。
也就是说 CPU 密集多线程拿不到加速（总吞吐不变），但**几乎没有额外损耗**。

浪费从大到小：

| 排名 | 来源 | 成本 | 处理 |
| --- | --- | --- | --- |
| 1 | 热循环里 `Thread.pass` / 高频 `Mutex` 争抢 | ~2.5 µs/次，可放大 70× | 去掉 `pass`；缩小临界区；改用 `Queue` |
| 2 | 量子到期（每 100 ms） | 全进程约 3% | 通常可接受；CPU 密集可调大 `RUBY_THREAD_TIMESLICE` |
| 3 | 长 C 调用持锁不放 | **不是切换浪费，是饿死** | 挪进进程/作业，或换算法 |
| 4 | OS 抢占了持锁者 | 一次 futex 唤醒 + 入睡，不重试 | 不用管 |

### 什么时候就不是 Ruby 说了算

三种情况会打破上面的模型：

**① 长 C 调用持有 GVL、循环里没有检查点 → 其他线程被饿死。** 本机实测（对照组）：

```text
C 层   data.sort!（800 万整数）：1.20s 内另一线程推进        0 次
Ruby 层 while 循环（同等时长）：1.41s 内另一线程推进 85_312_494 次
```

两段代码耗时相近，差别只在"有没有检查点"。这就是"一个慢 C 调用把 Puma 所有请求线程拖住"的
底层原因（队头阻塞）。

**② C 扩展主动放锁（`rb_thread_call_without_gvl`）→ 真并发就来了。** 此时 C 代码与 Ruby 线程
可以同时访问同一块内存，GVL 完全不管；竞态出现在 C 层——这是数据库驱动、压缩库必须自己保证
线程安全的理由。

**③ 没有 GVL 的实现**（JRuby、TruffleRuby）：`@count += 1` 会裂，因为"语句内部没有检查点"
这个前提根本不存在，OS 抢占就是交错。

### 两个工程后果

| 后果 | 含义 |
| --- | --- |
| **意外原子性** | 直线上没有调用的读-改-写"看起来安全"，但它依赖实现细节，不是语言承诺 |
| **队头阻塞** | 一次长 C 调用 = 整进程 Ruby 代码停摆，P99 会被它拉爆 |

## 3. GVL 保证与不保证

| 它保证 | 它**不**保证 |
| --- | --- |
| 同一时刻只有一个线程在执行 Ruby 字节码 | 你的**多步逻辑**是原子的（读-改-写会被打断） |
| 单个对象的单次操作不会"撕裂"（例如 `Array#<<` 内部的指针更新） | 跨实现的语义（JRuby/TruffleRuby 没有 GVL） |
| C 扩展不改全局状态时，Ruby 层基本安全 | C 扩展**释放 GVL** 后访问共享结构的安全性 |
| — | 可见性/顺序（内存模型层面的 happens-before） |
| — | **OS 抢占本身不会造成 Ruby 层交错**（没有 GVL 就跑不了 Ruby 代码） |

**关键细节**：GVL 的线程切换发生在**中断检查点**（方法调用、回边、阻塞操作）。
所以 `@count += 1` 这种"一条直线上没有调用"的读-改-写，通常不会被切开；一旦中间出现
`sleep`/IO/DB 调用，它就会裂。下面这组实验就是全部证据（本机 `ruby 3.3.8`）：

```ruby
# A. 没有调度点：GVL 兜住了
@a = 0
10.times.map { Thread.new { 100_000.times { @a += 1 } } }.each(&:join)
@a    # => 1_000_000  ✅

# B. 在 RMW 中间插入让出：立刻丢更新
@b = 0
10.times.map { Thread.new { 1_000.times { tmp = @b; sleep 0.00001; @b = tmp + 1 } } }.each(&:join)
@b    # => 1000（期望 10_000）  ❌

# C. 同一段代码加 Mutex：恢复正确
@c = 0; m = Mutex.new
10.times.map { Thread.new { 1_000.times { m.synchronize { @c += 1 } } } }.each(&:join)
@c    # => 10_000  ✅
```

**结论（培训要点）**：GVL 缩小了竞态窗口，但**没有消除竞态**。任何"看起来没事"的代码，
都要能回答"它的原子性来自哪里"——是单条指令、是锁、还是数据结构本身。

## 4. 线程安全是"代码 + 契约"

同一个类可以既是线程安全的、又不是：

```ruby
class Counter
  def initialize = @n = 0
  def incr = @n += 1        # GVL 下通常安全，但契约是"不要依赖实现"
  attr_reader :n
end
```

判断"它安全吗"必须连**使用方式**一起问：

- 只有 `incr` 会修改 `@n`，而它没有调度点 → 在 CRuby 上**实际上**安全；
- 但如果 `incr` 里加了 `Rails.logger.info`（IO）→ 立刻不安全。

所以文档里要写清契约：**"线程安全" / "读多写少时安全，但迭代期间不可写" / "调用方必须持锁"**。
后面每一章都会回到这句话。

## 5. 本章实验（自己跑一遍）

**实验 4（量切换成本）：**

```ruby
def switches
  Dir["/proc/self/task/*/status"].sum do |f|
    s = File.read(f)
    s[/voluntary_ctxt_switches:\s+(\d+)/, 1].to_i + s[/nonvoluntary_ctxt_switches:\s+(\d+)/, 1].to_i
  end
end
# 对比：纯 CPU 循环 / sleep 型 IO / 每轮 Thread.pass —— 看切换数与墙钟的比值
```

**实验 3（对照组，证明"检查点"才是关键）：**

```ruby
def progress_during
  progress = 0; stop = false
  t = Thread.new { until stop; progress += 1; end }
  sleep 0.05; before = progress
  yield
  stop = true; t.join
  progress - before
end

data = Array.new(8_000_000) { rand(1_000_000) }
puts "C 层 sort!:  #{progress_during { data.sort! }} 次"          # → 0
i = 0
puts "Ruby while: #{progress_during { i += 1 while i < 60_000_000 }} 次"  # → 数千万
```


```bash
# 1) 验证 CPU 密集不并行（把 N 调大，观察墙钟时间不随线程数下降）
ruby -e 't=Process.clock_gettime(Process::CLOCK_MONOTONIC);
  4.times.map{Thread.new{150_000_000.times{|i| i*2}}}.each(&:join);
  p Process.clock_gettime(Process::CLOCK_MONOTONIC)-t'

# 2) 验证阻塞操作释放 GVL（sleep 版本的总时间远小于串行）
ruby -e 't=Process.clock_gettime(Process::CLOCK_MONOTONIC);
  4.times.map{Thread.new{sleep 1}}.each(&:join);
  p Process.clock_gettime(Process::CLOCK_MONOTONIC)-t'   # ≈1s，而不是 4s
```

## 6. 自测

1. 为什么 `sleep` 版本 4 个线程 1 秒就结束，而 CPU 密集版本不是？这分别对应"并发"还是"并行"？
2. 实验 A 里的 `@a += 1` 为什么没丢更新？换到 JRuby 会怎样？
3. 如果要给 `Counter` 写一句线程安全契约，你会怎么写？（提示：区分"实现细节"与"承诺"）
4. OS 抢占是每时每刻都在发生的，为什么它不会让 `@count += 1` 裂？"检查点"在这件事里起什么作用？
5. `data.sort!` 与一个等长的 Ruby 循环，为什么前者会让其他 Ruby 线程完全停摆？
