---
title: "Linux 的阻塞/非阻塞 IO、CPU 等待与调度：从 wait queue 到 CPU 频率"
date: 2026-12-16 16:15:00 -0600
categories: [linux, os]
tags: [linux, io, blocking, nonblocking, epoll, io-uring, futex, scheduler, cpu, performance, perf, cgroup]
description: >-
  “阻塞”到底阻塞了谁？等 IO、等锁、等 CPU 时 CPU 在工作吗？这篇把 Linux 的 wait queue、
  TASK_INTERRUPTIBLE/UNINTERRUPTIBLE、socket/磁盘/epoll/io_uring 路径、futex 与自旋锁、CFS/EEVDF 调度、
  P-state/C-state 与 turbo、cgroup 限流/steal 串成一条链，并给开发者一套能直接用的观测命令和
  “后端需要掌握到什么程度”的分级清单。
---

> 相关：[为什么叫堆：Linux 内存管理](/posts/why-heap-linux-memory/)、[cgroup v2 是什么](/posts/cgroup-v2-explained/)、
> [Ruby Fiber 生态：Falcon 与全链路 IO 阻塞](/posts/ruby-fiber-ecosystem-rails-falcon/)、
> 专栏：[jyy 操作系统原理](/learning/jyy-os/)、[并行计算 · CS149](/learning/parallel/)、[分配器阅读笔记](/learning/malloc/)。
> 实测/命令口径：Linux 6.x 通用行为；具体内核版本/云厂商会有差异，以你机器 `/proc`、`perf`、cgroup 文档为准。

"阻塞 IO"和"CPU 在等工作"是两个容易混在一起的说法：

- **阻塞**描述的是**任务（task）的行为**：它调用系统调用后拿不到结果，被挂到等待队列上，调用 `schedule()` 让出 CPU。
- **CPU 等待**描述的是**处理器的状态**：如果当前核上没有别的可运行任务，它进入 idle（C-state）；
  如果有别的 runnable 任务，它继续执行那个任务；如果是在自旋锁上忙等，它则在执行指令（通常是无用功）。

所以"IO 阻塞时 CPU 在干嘛"的准确回答是：**CPU 不一定在等，它可能在做别的事或处于 idle；
而任务本身已经不在运行队列里了。** 等锁也一样——自旋锁是 CPU 在烧，睡眠锁是任务让出 CPU。

## TL;DR

- **阻塞 IO**：无数据/空间时，任务进入等待队列（`TASK_INTERRUPTIBLE` 的 `S` 或 `TASK_UNINTERRUPTIBLE` 的 `D`），
  `schedule()` 切走；事件到达 → 中断/softirq 唤醒 → 重新排队 → 恢复 syscall。
- **非阻塞 IO**：`O_NONBLOCK`/`MSG_DONTWAIT` 下立即返回 `EAGAIN`/`EWOULDBLOCK`；用 `epoll`/`poll`/`io_uring`
  等待就绪/完成，避免忙等。`epoll` 是就绪通知（LT/ET），`io_uring` 是完成通知。
- **CPU 等 IO 时**：任务在 `S`/`D`、不在 runqueue；CPU 跑其他任务或 idle（C-state）。
  `%iowait` 是"CPU idle 且有未完成块 IO"的时间，不是任务实际等待时间，多核上尤其容易误导。
- **等锁时 CPU 是否工作**：取决于锁实现——**自旋锁/自适应锁的 spin 阶段 = CPU 在跑循环（R 状态、烧 cycles）**；
  **futex/睡眠锁 = 任务睡在 wait queue（S/D），CPU 跑别的或 idle**。等数据库行锁则是客户端线程睡在 IO 等待上。
- **调度机制**：是。进程/线程都是 task；现代 fair-class 调度器是 **EEVDF（Linux 6.6+，之前 CFS）**，
  加 nice/权重、CPU affinity、cgroup `cpu.max`/`cpu.weight`、SMT/NUMA、云上 steal time。
- **CPU 快慢不等于主频**：P-state/C-state、turbo/PL1/PL2/温度/活跃核数、`schedutil`/EPP、云 vCPU 共享、
  cgroup 限流、IPC/cache/内存带宽、SMT 竞争都会影响；实际速度 ≈ 频率 × IPC × 有效并行度。
- **开发者怎么知道**：`mpstat -P ALL`、`pidstat -t`、`vmstat`、`ps -o stat,wchan`、`/proc/<pid>/schedstat`、
  `perf stat -d`、`perf record`、`turbostat`、`cpupower`、cgroup `cpu.stat`/`memory.stat`/PSI、BPF `offcputime`/`runqlat`/`biolatency`；
  再配合应用层 spans（DB/Redis/HTTP/GC）。
- **后端需要掌握**：概念模型 + 能读标准指标/工具 + 知道自己框架的 IO 模型（Puma 线程 / Sidekiq 线程 /
  Falcon fiber / Ruby GVL）和常见隐藏等待（DNS/TLS/连接池/DB 锁/GC/cgroup 限流/steal），
  不需要背内核源码和 P-state 表；遇到内核/硬件问题用证据升级排障。

<details markdown="1">
<summary>English</summary>

Blocking I/O makes a task sleep on a wait queue (`S`/`D` state) and call `schedule()`, so the CPU either runs another runnable task or goes idle (C-state); `%iowait` is idle time with outstanding block I/O, not the task's wait time. Nonblocking I/O returns `EAGAIN`/`EWOULDBLOCK` immediately; readiness is waited via `epoll`/`poll` (level/edge-triggered) and completions via `io_uring`. Waiting on a lock depends on the lock: spinlocks/adaptive spin burn CPU in `R`, while futex/sleeping locks put the task to sleep and free the CPU. Linux schedules tasks (threads and processes) with EEVDF (6.6+, previously CFS) plus nice, affinity, cgroup quotas/weights, SMT/NUMA and cloud steal time. CPU speed is frequency × IPC × effective parallelism, affected by P-states/C-states, turbo/power/thermal limits, cache/memory stalls, cgroup throttling and host contention. Backend developers should be fluent in the conceptual model, standard metrics/tools (mpstat/vmstat/pidstat/perf/turbostat/cgroup/PSI/BPF), and their framework's IO model, escalating kernel/hardware questions when evidence points there.

</details>

## 一、先看任务状态：谁在 runqueue，谁在等

Linux 调度器调度的是 **task**（进程和线程都是 task；线程由 `clone(CLONE_VM|...)` 创建，共享地址空间但有独立内核栈/寄存器/TLS，仍是独立调度实体）。

```
task 状态（简化）：
  R  running / runnable   ← 在 CPU 上，或在 runqueue 排队等 CPU
  S  interruptible sleep  ← 等 IO/事件/锁/timer；可被信号唤醒；不在 runqueue
  D  uninterruptible sleep← 常见于块 IO、某些内核锁/文件系统；不响应信号；不在 runqueue
  T  stopped              ← SIGSTOP/SIGTSTP
  Z  zombie               ← 已退出，等父进程回收
```

阻塞 syscall 的通用路径：

```text
用户态 syscall
   ↓
内核发现资源不可用（socket 无数据 / 发送缓冲满 / 页缓存 miss / 锁被占）
   ↓
把 task 挂到该资源的 wait queue，设 TASK_INTERRUPTIBLE/UNINTERRUPTIBLE
   ↓
schedule()  ← 任务离开 runqueue，切换到别的 runnable task 或 idle
   ↓   （很久以后）
硬件中断/softirq/其他 task 完成事件 → wake_up() → task 回到 runqueue
   ↓
被调度执行，从 syscall 恢复，返回结果
```

**CPU 在等待期间做什么？**

```
if (当前 CPU 的 runqueue 还有别的 runnable task)
    跑那个 task（可能是你的其他线程/进程，也可能是别人）
else
    跑 idle task → 进入 C-state（halt/mwait），频率/功耗下降
```

所以等待中的 task 是 off-CPU 的；从外部看：

- 如果整个机器/容器只有这一条任务 → CPU 利用率低、时间在 wall clock 上流逝；
- 如果同一进程还有其他可运行线程 → 它继续跑，单条请求延迟变高但 CPU 不闲；
- 如果有多核且其他核有任务 → 其他核继续忙，等待的核/线程可能被换出。

### 1.1 `%iowait`、load average 的正确读法

- `/proc/stat` 的 `iowait` / `top` 的 `%wa`：**CPU idle 且系统有未完成块 IO** 的时间；它不是"CPU 处理 IO 的时间"，也不等于某个任务的 IO 等待时间；多核上定义模糊，Linux 文档也提示它可能误导。
- `load average` 统计 **R + D** 的 task 数，不是 CPU 使用率。`D` 多说明块 IO/内核等待，`R` 多说明 CPU 竞争/scheduler 排队。
- 网络 IO 等待通常不会体现为 `%wa`（它主要是块 IO/idle 统计）；看任务状态 `S` 和 `wchan`、`offcputime`、应用 span 才准。

## 二、阻塞/非阻塞 IO 在 Linux 里的路径

### 2.1 阻塞 socket 读写

```c
n = read(fd, buf, n);          // 或 recv()/recvfrom()/accept()
```

无数据时：

```text
read() → sock_recvmsg() → tcp_recvmsg()/unix_stream_read_generic()
  → 检查 socket 接收队列为空
  → 在 socket 的 wait queue 上等待（TASK_INTERRUPTIBLE）
  → schedule()
  → NIC 中断 → NAPI/softirq → TCP 协议处理 → 数据入 socket buffer
  → sk_data_ready()/wake_up → task 唤醒 → 复制数据到用户缓冲 → 返回
```

`write`/`send` 在**发送缓冲区满**时也会阻塞（对端读取慢、TCP 窗口满）——这是**背压**，不是等待磁盘/网络“延迟”本身。`connect` 等 TCP 握手；`accept` 等已完成连接的 accept queue。

### 2.2 非阻塞 socket 与 `EAGAIN`

```c
fcntl(fd, F_SETFL, O_NONBLOCK);   // 或 open(..., O_NONBLOCK)
n = read(fd, buf, n);
if (n == -1 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
    // 现在没数据，稍后再试（通常交给 epoll）
}
```

- 无数据时立即返回 `EAGAIN`/`EWOULDBLOCK`，不睡眠；
- 有数据就正常读写；
- 非阻塞不等于“异步”：它只是把“等待重试”的责任交还给调用方，让你能把一个线程复用来处理多个 fd；
- 如果非阻塞 fd 用死循环立刻重试，CPU 会被烧光——必须配合事件通知（`epoll`/`poll`/`io_uring`）。

### 2.3 就绪通知：`select` / `poll` / `epoll`

| 机制 | 模型 | 关键点 |
| --- | --- | --- |
| `select` | 每次调用把 fd 集合拷进内核扫描 | `FD_SETSIZE` 限制（通常 1024），每次 O(n) |
| `poll` | fd 数组 + 事件位 | 无 1024 限制，仍是每次 O(n) |
| `epoll` | 注册一次，事件回调 + ready list | 一般 O(ready events)；`epoll_wait` 睡在 wait queue，事件就绪唤醒 |

`epoll` 关键语义：

- 注册 fd 时，内核在其 socket/文件 wait queue 上挂回调；事件发生时把 fd 放进 ready list，并唤醒 `epoll_wait`；
- `epoll_wait` 返回的只是“就绪”，实际 `read`/`write` 仍要调用；可能 `EAGAIN`（尤其多线程/惊群/边界竞争），必须处理；
- **LT（level-triggered，默认）**：只要还有数据/空间，每次 `epoll_wait` 都会返回；实现简单；
- **ET（edge-triggered，`EPOLLET`）**：状态变化才通知；必须循环读写**直到返回 `EAGAIN`**，否则数据滞留却不再通知；
- 事件回调只负责“标记 ready + wake”，真正的数据复制/处理在 syscall 上下文完成。

### 2.4 完成通知：`io_uring`

- `epoll` 是**就绪（readiness）模型**：内核告诉你“可以读了”，你自己再 `read`；
- `io_uring`（Linux 5.1+）是**完成（completion）模型**：提交 SQ（submission queue）请求，内核执行后把结果放进 CQ（completion queue）；通过共享环形缓冲和 `io_uring_enter` 减少 syscall 次数；
- 适合高吞吐文件/网络 IO、批量提交、固定 buffer/file；但编程模型复杂、内核版本/安全策略（seccomp/容器）要求高；
- 底层仍是块层/网络栈/wait queue，只是接口从“等待就绪”变成“提交-收完成”。

### 2.5 文件/磁盘 IO：page cache 是分水岭

```text
read(file_fd, buf, len)
  ├─ page 在 page cache 且 uptodate → memcpy 到用户空间（CPU 工作，无 IO wait）
  └─ page 不在 cache / 正在回写 → 等待 page 锁 → 提交 bio → 块层/驱动 → 设备完成中断
       → 唤醒 task（常见 D 状态）→ 复制数据 → 返回
```

- 缓冲写 `write()` 通常是**拷到 page cache 并标记 dirty**，可能因 dirty 比例限制触发写回/节流而阻塞；
- **`fsync()`/`fdatasync()`** 才会等待数据真正持久化（磁盘/云盘延迟）；
- `O_DIRECT` 绕过 page cache，直接等待设备 IO（很多数据库使用）；
- 读文件缺页（page fault）也是阻塞点；`mmap` 文件的首次访问会触发缺页 IO。

所以"文件读是阻塞的"要分缓存命中 vs 未命中；一次看似 CPU 的 `File.read` 可能是 D 状态 IO 等待。

## 三、CPU 等锁时在工作吗？

**分锁的类型/阶段，不能笼统回答。**

| 等待方式 | 任务状态 | CPU 在做什么 | 典型场景 |
| --- | --- | --- | --- |
| **自旋锁 / spin phase** | `R` | 跑 `pause`/test-and-set 循环，**烧 CPU cycles**，直到拿到锁或被抢占 | 内核自旋锁、短临界区、adaptive mutex 乐观自旋 |
| **睡眠锁 / futex 等** | `S`/`D`（off-CPU） | 跑别的 runnable task，或 idle；等 `wake_up` | pthread mutex 争用、futex、内核 mutex/rwsem、信号量 |
| **自适应锁（adaptive mutex）** | 先 `R` 后 `S` | 先短暂自旋（若持有者正在运行），失败再 futex 睡眠 | glibc/Pthread adaptive mutex、Linux mutex optimistic spinning |
| **GVL / Ruby 锁** | 线程 `S`（futex/condvar） | 其他持有 GVL 的 Ruby 线程运行，或 idle | CRuby 线程争用 GVL/Mutex |
| **数据库行锁/表锁** | 客户端线程 `S`（等网络回包） | 客户端让出 CPU；数据库服务器端自己调度/可能自旋或睡眠 | PostgreSQL/MySQL 锁等待 |
| **cgroup CPU 限流** | runnable 但被 throttle（不占 CPU） | 该 task 不在 CPU 上，等下一个 quota period；主机可能有空余核也用不了 | 容器 `cpu.max` 配额耗尽 |

要点：

- **自旋锁等待 = CPU 在工作（低效工作）**；如果锁持有者被抢占/睡眠，自旋会浪费一个核，严重时表现为高 `sy`、高 context switch、吞吐低（锁争用）。
- **睡眠锁等待 = CPU 不在这个任务上**；但大量线程同时被唤醒会带来 scheduler/runqueue 压力（惊群）。
- `top` 高 `%sy` + 低吞吐：考虑 syscall 多、锁自旋、内核网络/IO 处理；
- 低 CPU + 高延迟：考虑睡眠等待（IO、DB、futex 睡眠、cgroup 限流、定时器）；
- **Ruby/Rails 特别点**：GVL 是一个大锁；Ruby 线程等 GVL 通过 futex/条件变量睡眠，不是自旋；但 C 扩展释放 GVL 后用 `rb_thread_call_without_gvl` 阻塞自身 OS 线程，在 Fiber 事件循环里会卡住整个 worker。

## 四、这背后确实是 task 调度机制

### 4.1 调度器做了什么

1. 可运行 task 在 per-CPU runqueue 上排队；
2. 时钟中断/阻塞/wakeup 触发 `need_resched`，调度器选择下一个 task；
3. 上下文切换：保存/恢复寄存器、栈指针、地址空间（线程共享 mm，不需要切页表）；TLB/cache 会受影响；
4. 唤醒：`wake_up_process` 把睡眠 task 放回 runqueue，必要时 IPI 另一个 CPU、可能抢占当前 task；
5. 负载均衡：把 runqueue 上的 task 迁到空闲核；NUMA/SMT 拓扑影响放置；亲和性/`nice`/cgroup 权重影响份额。

现代 Linux fair scheduler：

- 6.6 之前是 **CFS**（红黑树按 vruntime）；Linux 6.6+ 引入 **EEVDF**（Earliest Eligible Virtual Deadline First）替代 CFS，按 slice/deadline 选任务；实时任务另有 RT/deadline 类；
- 调度延迟 = 在 runqueue 等多久 + 抢占/唤醒延迟 + C-state 退出延迟；高并发/超卖时会明显；
- `nice` 调整权重；`taskset`/`cpuset` 限制核；cgroup v2 `cpu.weight`（份额）与 `cpu.max`（硬配额/限流）控制容器 CPU；`cpu.stat` 的 `nr_throttled`/`throttled_usec` 能直接看出被限流；
- 云主机上还有宿主机调度导致的 **steal time**（`%st`）——guest 以为自己 runnable，但宿主没给它物理核。

### 4.2 为什么 CPU "等待"不总是意味着空闲

- **runqueue 排队**：task 是 `R`，但核被别的 task 占着 → CPU 在忙，但你的任务在等 CPU；
- **cgroup throttling**：task 是 runnable，但 quota 用完 → 不在 CPU 上，看起来像等待；
- **内存压力/回收**：分配内存触发 direct reclaim/swap，task 可能在 `D` 状态等待 IO/回收，CPU 可能同时在跑 kswapd/其他；
- **自旋锁**：task 在 CPU 上，但做的是空转；
- **Futex/GVL/DB 锁**：task off-CPU，CPU 可能跑别的请求；
- **Steal time**：guest 的 vCPU 可运行但宿主不让它跑，guest 内看 CPU 利用率不高/延迟高。

## 五、CPU 频率：什么时候快、什么时候慢

### 5.1 频率与功耗管理

- CPU 有 **P-state**（频率/电压档）和 **C-state**（idle 深度/唤醒延迟）；Linux `cpufreq` governor（常见 `schedutil`、`powersave`、`performance`）与厂商驱动（`intel_pstate`、`amd-pstate`）动态调频；EPP/能源偏好也影响。
- **Turbo/Boost**：短时间单核/少核可以冲高频，但受 PL1/PL2 功耗墙、温度墙、活跃核数、指令类型（AVX 等重负载）限制；持续满载时全核频率通常低于标称最大睿频。
- 云 vCPU：你看到的主频可能不可信/共享；实际取决于宿主机频率、超卖、steal、同宿主邻居、vCPU 拓扑；容器里还有 cgroup CPU quota。
- 频率调整/休眠唤醒有毫秒级延迟；短 burst 任务可能快，持续 CPU 密集可能降频；idle 核唤醒有 C-state 退出延迟。

### 5.2 有效速度 = 频率 × IPC × 并行/缓存效率

```
执行时间 ≈ 指令数 / (频率 × IPC) + 内存/IO 等待 + 调度/同步等待
```

即使主频高，以下情况也会"慢"：

| 变慢因素 | 表现/原因 |
| --- | --- |
| **内存墙/缓存 miss** | CPU 等 DRAM，`perf stat` 显示 stalled cycles / cache-misses 高、IPC 低 |
| **分支预测失败/SIMD 退化** | IPC 低；代码/数据布局差 |
| **SMT（超线程）竞争** | 同物理核两线程抢执行单元/L1/L2 |
| **NUMA 远端内存** | 跨 socket 访问延迟/带宽差 |
| **降频/热节流/功耗墙** | `turbostat` 看 Bzy_MHz、PkgWatt、温度；满载持续掉频 |
| **调度/runqueue** | 可运行任务多、nice 低、CPU 超卖 |
| **cgroup 限流** | `cpu.stat` `nr_throttled` 增长；即使宿主有空闲核也用不上 |
| **Steal/邻居** | `%st` 高；宿主机争抢 |
| **锁/GC/系统调用** | 应用层 CPU 花在自旋、上下文切换、GC、内核 |
| **IO/内存回收** | 任务睡在 S/D，或 page fault/kswapd 干扰 |

所以"什么时候快"没有单一答案：**数据在缓存、分支可预测、没有内存带宽瓶颈、没有热/功耗/配额限流、调度不排队、单线程/多线程匹配硬件** 时快；反之慢。频率只是其中一项。

## 六、开发者怎么观测（命令速查）

### 6.1 先分清 CPU/IO/锁/调度/配额

```bash
# 每核 CPU、软中断、上下文切换、steal
mpstat -P ALL 1

# 每线程 CPU + 状态 + 当前 CPU 核
pidstat -u -t 1 -p <pid>
ps -eLo pid,tid,psr,stat,pcpu,wchan:32,comm | grep <pid>

# 全系统 runnable / D 状态 / CPU 时间
vmstat 1

# 线程自愿/非自愿上下文切换
cat /proc/<pid>/status | grep -E 'State|voluntary|nonvoluntary'
cat /proc/<pid>/schedstat        # 运行时间、runqueue 等待时间、slice 数
cat /proc/<pid>/wchan            # 睡眠等待的内核函数
# 内核栈（需要权限）
cat /proc/<pid>/stack 2>/dev/null
```

### 6.2 找出 off-CPU 等待

```bash
strace -f -T -tt -p <pid>              # 每个 syscall 耗时，找阻塞 read/recv/epoll_wait/poll
perf sched latency                     # 调度延迟（需 perf/权限）
# bcc / bpftrace（需要 root/BPF 权限）
offcputime-bpfcc -p <pid> 10           # 任务 off-CPU 的原因与内核栈
runqlat-bpfcc 10                       # 在 runqueue 等 CPU 的延迟分布
biolatency-bpfcc 10                    # 块 IO 延迟分布
```

应用层配合 APM / OpenTelemetry spans（DB 查询、Redis、HTTP、GC）、Rails/Puma/Sidekiq 日志：
先确定等在哪一段，再用内核/系统工具确认是 IO、锁、调度还是配额。

### 6.3 看 CPU 真实效率、频率与限流

```bash
perf stat -d -p <pid> sleep 5          # cycles/instructions/IPC/cache-misses/stalled-cycles
perf record -g -p <pid> -- sleep 10    # 火焰图数据
perf top -p <pid>
turbostat --interval 1                  # 实际 Bzy_MHz、C-state、功耗、温度（需权限/硬件）
cpupower frequency-info
cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq
lscpu                                   # 拓扑、NUMA、SMT、模型
numactl --hardware

# 容器/cgroup
cat /sys/fs/cgroup/cpu.max
cat /sys/fs/cgroup/cpu.stat             # nr_throttled / throttled_usec
cat /sys/fs/cgroup/cpu.pressure /io.pressure /memory.pressure
cat /sys/fs/cgroup/memory.current /memory.stat
```

### 6.4 判断表

| 观察 | 更像什么 |
| --- | --- |
| `R` 多、`us` 高、runqueue 长 | CPU-bound / 调度排队 / 并行不足 |
| `D` 多、块 IO 延迟高、`biolatency` 长 | 磁盘/块 IO 等待（`%wa` 只作参考） |
| `S` 多、`wchan` 在 socket/futex，CPU 低 | 网络/DB/futex 等睡眠等待 |
| `S` 多，但 `%sy` 高、context switches 巨大 | 锁争用/自旋、syscall 过多 |
| `st`（steal）高 | 云宿主机争抢 |
| `cpu.stat` throttled 增长 | cgroup CPU quota 限流 |
| `perf stat` IPC 低、cache-miss/stall 高 | 内存/缓存瓶颈或降频 |
| `turbostat` Bzy_MHz 远低于标称 | 功耗/温度/全核睿频限制 |
| 单请求 p99 高但 CPU 利用率低 | 外部 IO/锁等待/GC/排队；看 spans |

## 七、后端开发者需要掌握到什么程度

分三档，按工作内容选：

### 必备（所有后端）

1. **概念模型**：阻塞=任务睡在 wait queue/off-CPU；非阻塞=`EAGAIN`+事件循环；`epoll` 就绪 vs `io_uring` 完成；自旋锁 vs 睡眠锁；上下文切换和 runqueue。
2. **能读基础指标**：`mpstat`/`vmstat`/`pidstat`/`ps stat,wchan`、cgroup `cpu.max`/`cpu.stat`/`memory.stat`/PSI、延迟分位数（p50/p99）。
3. **知道自己框架的 IO 模型**：
   - Puma/Passenger/Unicorn：线程/进程模型，阻塞 IO 睡线程/进程；
   - Sidekiq：线程池 + Redis 阻塞 fetch；并发与连接池匹配；
   - Fiber/Async/Falcon：只有走 Ruby scheduler 的 IO 才让出；阻塞 C 扩展卡整个 worker；
   - CRuby GVL：Ruby 代码同时只一个线程执行；CPU-bound 加线程/多 Fiber 无益。
4. **能识别常见隐藏等待**：DNS、TLS、连接池 checkout、DB 锁/长事务、Redis 阻塞命令、慢磁盘/`fsync`、日志/APM、GC、cgroup 限流、云 steal。
5. **会用证据排障**：先看墙钟时间 vs CPU 时间、线程状态、off-CPU 调用栈、APM span，再改配置/架构。

### 进阶（性能/基础设施/高并发）

- EEVDF/CFS 调度、nice/affinity/cpuset、cgroup v2 CPU 控制器、SMT/NUMA 影响；
- futex/自适应锁、内核 mutex/spinlock、futex PI、锁争用分析（`perf sched`、BPF）；
- `perf stat` IPC/cache-misses、火焰图、BPF `offcputime`/`runqlat`/`biolatency`；
- P-state/C-state/turbo/PL1/PL2/thermal、`turbostat`、云实例 CPU 架构差异；
- 网络栈：NAPI/softirq、socket buffer、TCP 窗口/背压、`epoll` LT/ET、`io_uring`；
- 容器/虚拟化：cgroup 限流、PSI、steal time、多租户干扰。

### 不需要（除非做内核/硬件/性能专项）

- 背 Linux 调度器每个函数、CPU 微架构每级缓存时序、每代 CPU 的 P-state 表、驱动源码；
- 用 `perf`/BPF 做深入分析时再查具体实现即可。后端重点是**定位层次、选择正确模型、用数据验证**，而不是凭"CPU 100%"或"主频高"下结论。

## 八、一页排障流程

```text
1. 请求慢：先看 wall time vs CPU time；确认是单个请求还是全进程/全机器
   ├─ CPU time 高 → perf stat/record 看 IPC、缓存、GC、自旋锁、热点函数
   └─ CPU time 低 → off-CPU 等待：DB/Redis/HTTP/DNS/TLS/文件/锁/定时器
2. 进程级：ps -eLo stat,wchan; /proc/pid/status; pidstat -t
   ├─ R 多/runqueue 长 → CPU 不足/超卖/配额；看 mpstat %us、steal、cpu.stat
   ├─ D 多 → 块 IO/文件系统/内核等待；看 biolatency、iostat、dmesg
   ├─ S 多 → 等事件/锁/futex/网络；看 offcputime、wchan、应用 spans
3. 容器/云：看 cpu.max、cpu.stat throttled、PSI、%steal、neighbors
4. 应用层：DB 连接池/锁、Redis、HTTP 客户端、GC、日志/APM
5. 对照实验：并发/批量/缓存/索引/cgroup 限制，逐项验证
```

> 记住一句话：**“CPU 忙”不等于计算有用，“CPU 闲”不等于没有等待。** 分清 runnable 排队、自旋、
> 睡眠等待、限流和频率，才能把延迟归到正确的层。

## 参考

- jyy 操作系统原理：[进程/并发/IO/持久化](/learning/jyy-os/)、[异步编程模型](/posts/coroutine-unified-model/)
- [为什么叫堆：Linux 内存与 page cache](/posts/why-heap-linux-memory/)、[cgroup v2](/posts/cgroup-v2-explained/)
- [Ruby Fiber 生态：Scheduler/Falcon 全链路 IO 阻塞](/posts/ruby-fiber-ecosystem-rails-falcon/)
- [Ruby / Rails 线程安全](/learning/ruby-thread-safety/)、[并行计算 CS149](/learning/parallel/)
- Linux 手册：`man 2 epoll_wait`、`man 7 epoll`、`man 7 io_uring`、`man 7 futex`、`man 5 proc`、`man 7 cgroups`
- 工具手册：`mpstat(1)`、`pidstat(1)`、`vmstat(8)`、`perf-stat(1)`、`turbostat(8)`、`cpupower(1)`、bcc/bpftrace 工具文档
