---
title: "cgroup 是什么：从 systemd 的 CGroup: / 看懂 Linux 的资源控制"
date: 2026-12-15 16:05:00 -0600
categories: [linux, cgroup]
tags: [linux, cgroup, systemd, cgroup-v2, container, memory, cpu, psi, oom, backend]
description: >-
  从 `systemctl status` 里的 `CGroup: /` 和 `init.scope` 出发，拆开 cgroup v2：它是进程的层级组织 +
  资源控制器，不是 namespace 的替代品。把 cpu / memory / io / pids / cpuset 的接口文件、systemd 的
  slice / scope / service 映射、容器的 requests / limits、OOM 与 PSI 串成一条线，并逐行解释一份
  systemd 255 / Ubuntu 24.04 的输出。
---

先看一段很容易被误读的输出：

```text
$ sudo systemctl status
● <hostname>
    State: running
    Units: 467 loaded (incl. loaded aliases)
     Jobs: 0 queued
   Failed: 0 units
    Since: Mon 2025-11-24 19:43:50 UTC; 1 year 0 months ago
  systemd: 255.4-1ubuntu8.18
   CGroup: /
           ├─init.scope
           │ └─1 /usr/lib/systemd/systemd --system --deserialize=70
```

很多人第一次看到 `CGroup: /` 会以为「这台机器没有配 cgroup」或「一切都在根 cgroup 里」。
恰恰相反：这棵以 `/` 为根的树就是 **cgroup v2 的根**，`init.scope` 是 systemd 给 PID 1 自己建的
scope；完整输出里还会并列出现 `system.slice`、`user.slice`、`machine.slice` 等分支——
每个 systemd unit 都挂在这棵树上的某一个节点里。你贴出的片段只截到了第一支。

先把结论放前面：

1. **cgroup 管「进程属于哪个组、这个组能用多少资源」；namespace 管「进程能看到什么」。**
   容器 = namespace + cgroup + rootfs + capability/seccomp，少了 cgroup 就只是「隔离了视野，没隔离账单」。
2. **cgroup v2 只有一棵统一树**，挂载在 `/sys/fs/cgroup`（`stat -fc %T /sys/fs/cgroup` 显示
   `cgroup2fs`）。v1 那种每个控制器一棵树的时代在 Ubuntu 24.04 / systemd 255 上已经结束。
3. **cgroup 是接口，不是命令**：控制器通过 `/sys/fs/cgroup/...` 下的一组文本文件暴露；
   `cpu.max`、`memory.max`、`pids.max`、`io.max` 这些文件就是「限制」本身。
4. **systemd 是这棵树的管家**：`.slice` 是中间节点（不放进程），`.service` / `.scope` 是叶子
   （放进程）；`systemctl set-property`、`MemoryMax=`、`CPUQuota=` 最终都写成对应 cgroup 文件。
5. **别把 `memory.max` 当 RSS，也别把 `cpu.max` 当平均使用率**：memcg 把 page cache 也算在
   `memory.current` 里；CFS quota 按 100ms 周期发 CPU，平均使用 30% 也可能因为瞬时突发被 throttle。
6. **排查顺序**：`/proc/<pid>/cgroup` 找路径 → `memory.current` / `cpu.max` / `memory.events` 看限制与
   事件 → `*.pressure`（PSI）看真实停顿，而不是只看利用率。

<details markdown="1">
<summary>English</summary>

- **cgroup controls "which group a process belongs to and how much it may consume"; namespaces control
  "what a process can see".** A container needs both: without cgroups it is visibility isolation without
  accounting or limits.
- **cgroup v2 has one unified hierarchy** mounted at `/sys/fs/cgroup` (`stat -fc %T` reports `cgroup2fs`),
  unlike v1's multiple per-controller hierarchies. Ubuntu 24.04 with systemd 255 uses the unified hierarchy.
- **cgroup is a filesystem interface**, not a command: controllers expose text files such as `cpu.max`,
  `memory.max`, `pids.max`, `io.max`; reading and writing those files is the API.
- **systemd owns the hierarchy**: `.slice` units are internal nodes with no processes, while `.service` and
  `.scope` are leaves that hold processes. `systemctl status` with no unit shows the manager's own status
  and the root cgroup tree (`CGroup: /`).
- **`memory.max` is not RSS** (it includes reclaimable page cache), and **`cpu.max` is not average
  utilization** (CFS bandwidth is enforced per period; throttling can happen even at low average usage).
- **Use PSI (`cpu.pressure`, `memory.pressure`, `io.pressure`) to measure stalls**, not just utilization.
  Look up a process's cgroup via `/proc/<pid>/cgroup`, then inspect its files under `/sys/fs/cgroup`.

</details>

## 一、逐行读懂那段 `systemctl status`

`systemctl status` 不带参数时，显示的不是某个服务，而是 **systemd 系统管理器（PID 1）自己的状态**。
所以 `CGroup: /` 是整棵 cgroup 树的根，不是某个服务的限制配置。

| 行 | 含义 |
| --- | --- |
| `● <hostname>` | 管理器状态块（这里把主机名抽象成 `<hostname>`） |
| `State: running` | 管理器运行状态正常；若启动失败或单元进入失败状态会显示 `degraded` 等 |
| `Units: 467 loaded (incl. loaded aliases)` | 已加载进内存的 unit 数量（含别名），不等于全是 active |
| `Jobs: 0 queued` | 当前没有排队中的 unit 启动/停止事务 |
| `Failed: 0 units` | 没有处于 failed 状态的 unit |
| `Since: Mon 2025-11-24 19:43:50 UTC; 1 year ...` | 管理器启动（通常是本次启动）时间，说明这台机器已经连续跑了约一年 |
| `systemd: 255.4-1ubuntu8.18` | systemd 版本与发行版包版本；255 属于 Ubuntu 24.04 一代 |
| `CGroup: /` | 当前显示的是根 cgroup 的进程树 |
| `├─init.scope` | systemd 为 PID 1 自己创建的 scope 单元，路径是 `/init.scope` |
| `│ └─1 /usr/lib/systemd/systemd --system --deserialize=70` | PID 1：systemd 系统模式，启动时从 fd 70 反序列化上一阶段状态 |

几个细节值得单独说：

- **`init.scope` 为什么单独存在？** PID 1 是服务管理器本身，不能像普通服务一样放在
  `system.slice` 里；systemd 把它放进 `init.scope`，这样停止某个 service 不会误伤管理器。
- **`--deserialize=70` 不是 cgroup 参数。** 它是 systemd 在 switch-root 或 `daemon-reexec` 时，
  通过继承的文件描述符（这里是 fd 70）把上一阶段的序列化状态接回来的机制。cgroup 只是恰好把
  PID 1 命令行原样显示在树里。
- **完整树通常还有哪些分支？** 一台常规 systemd 机器的根下至少有：
  - `/init.scope`：PID 1；
  - `/system.slice`：系统服务（如 `ssh.service`、`docker.service`）；
  - `/user.slice`：登录用户会话（如 `user-1000.slice/session-2.scope`）；
  - `/machine.slice`：systemd 管理的容器/虚拟机（其它运行时也可能有自己的路径）。
- **想看某个 unit 自己的 cgroup，而不是根树：**

  ```bash
  systemctl status ssh.service --no-pager
  systemctl show ssh.service -p ControlGroup
  cat /proc/1/cgroup
  ```

  在 cgroup v2 上，`/proc/1/cgroup` 的输出形如 `0::/init.scope`；`0::` 表示「v2 统一层次」，
  冒号后面就是它在这棵树里的路径。

## 二、cgroup 是什么，不是什么

内核文档给出的定义很短：cgroup 是**把进程按层级组织起来，并沿这棵树以受控、可配置的方式分配系统资源**
的机制。它由两部分组成：

| 部分 | 职责 |
| --- | --- |
| **cgroup core** | 组织进程层级、维护 `cgroup.procs` / `cgroup.threads`、处理迁移与通知 |
| **controllers** | 按资源类型做分配与限制：`cpu`、`memory`、`io`、`pids`、`cpuset` 等 |

必须记住的几条规则：

1. **每个进程在一棵树里只属于一个 cgroup**；线程默认跟进程同组（v2 还支持 threaded 模式，但那是
   给特殊场景用的，普通服务不涉及）。
2. **fork 继承**：子进程出生在父进程当时所在的 cgroup；把一个进程迁移到别的 cgroup，
   不会连带迁移它已有的子进程。
3. **控制器是层级生效的**：父节点设的限制，子节点无法突破；子节点只能在父节点给的额度内继续切分。
4. **cgroup 不是 namespace**。对比一下：

| 维度 | namespace | cgroup |
| --- | --- | --- |
| 解决的问题 | 进程**看到什么**（PID、网络、挂载、主机名、用户） | 进程**能用多少**（CPU、内存、IO、PID 数、CPU 核） |
| 典型入口 | `unshare`、`clone(CLONE_NEW*)` | `/sys/fs/cgroup`、`systemd`、`systemd-run` |
| 隔离方向 | 视图隔离：容器里 `ps` 只看得到自己的进程 | 资源隔离：容器吃满自己限额，不会拖垮整机 |
| 失败表现 | 看不到不该看的东西 | OOM 被杀、CPU 被 throttle、fork 返回 `EAGAIN`、IO 被限速 |

容器运行时（Docker / containerd / Kubernetes）两样都要做：namespaces 让容器有独立的进程树和网络，
cgroup 让它的 `MemoryMax` / `CPUQuota` / `TasksMax` 真正生效。

### v1 与 v2 的简短历史

- **v1**：每个控制器可以挂载成独立层级（`/sys/fs/cgroup/memory`、`/sys/fs/cgroup/cpu`……），
  同一个进程在不同控制器里的分组可以完全不同；再加上 `cpuset`、`net_cls`、`devices` 各自一套，
  监控、迁移和 systemd 管理都很容易错位。
- **v2**：只有一棵统一树，所有控制器挂在同一棵树上；接口统一成 `cgroup.*` + `<controller>.*`；
  引入 `cgroup.subtree_control`、no-internal-process 约束、线程模式和更干净的委派（delegation）语义。
  现代发行版（包括 Ubuntu 24.04）默认就是 v2。

检查当前机器：

```bash
stat -fc %T /sys/fs/cgroup     # cgroup2fs 表示已启用统一 v2
cat /proc/self/cgroup          # 0::/user.slice/... 或 0::/system.slice/...
mount | grep cgroup            # cgroup2 on /sys/fs/cgroup type cgroup2 (...)
```

如果看到 `cgroup2fs` 并且 `/proc/self/cgroup` 只有一行 `0::/...`，就不要再按 v1 的
`/sys/fs/cgroup/memory/...` 路径查资料了。

## 三、接口长什么样：`/sys/fs/cgroup` 是文件系统

cgroup v2 把「组」做成目录，「控制」做成目录里的文件。创建一个子组就是 `mkdir`，把一个进程放进组就是
写 `cgroup.procs`，给组设限制就是写对应的控制器文件。下面以**演示用结构**为例（不要直接手改 systemd
管理的生产层级；实操用 `systemd-run` 或 drop-in）：

```text
/sys/fs/cgroup/
├── cgroup.controllers        # 本 cgroup 可用的控制器
├── cgroup.subtree_control    # 本 cgroup 向子组启用的控制器
├── cgroup.procs              # 属于本 cgroup 的进程 PID
├── cgroup.threads            # 线程 TID（普通 domain 与 procs 基本一致）
├── cgroup.events             # populated / frozen 状态
├── cgroup.freeze             # 写 1 冻结整棵子树
├── cgroup.kill               # 写 1 向整棵子树发 SIGKILL
├── system.slice/
│   ├── ssh.service/
│   │   ├── cgroup.procs
│   │   ├── cpu.max
│   │   ├── memory.max
│   │   ├── memory.current
│   │   ├── memory.events
│   │   ├── pids.max
│   │   ├── pids.current
│   │   └── ...
│   └── ...
└── user.slice/
    └── ...
```

几个核心文件的语义：

| 文件 | 读/写 | 说明 |
| --- | --- | --- |
| `cgroup.procs` | 读/写 | 列出本组所有进程的 PID；写入一个 PID 即把该进程迁移进来 |
| `cgroup.threads` | 读/写 | 列出/迁移线程 TID；普通服务不需要操作它 |
| `cgroup.controllers` | 只读 | 本 cgroup **可用**的控制器列表（由内核和父节点能力决定） |
| `cgroup.subtree_control` | 读/写 | 本 cgroup 向**子节点**启用的控制器，写 `+cpu +memory -io` 这种格式 |
| `cgroup.events` | 只读 | `populated` 表示本组或后代里是否有活进程；`frozen` 表示是否冻结 |
| `cgroup.type` | 只读 | `domain` 或 `threaded` 等类型 |
| `cgroup.freeze` | 写 | 写 `1` 冻结本组及所有后代；写 `0` 解冻 |
| `cgroup.kill` | 写 | 写 `1` 对整个子树发 SIGKILL，原子处理并发 fork 与迁移 |
| `cgroup.max.depth` / `cgroup.max.descendants` | 读/写 | 限制子树深度/后代数量，防止 cgroup 树被无限创建 |
| `cgroup.pressure` | 读/写 | `1`/`0` 打开或关闭本 cgroup 的 PSI 统计（默认开） |

### 两条最容易踩的层级规则

1. **Top-down constraint**：父节点必须在 `cgroup.subtree_control` 里启用了某控制器，子节点
   才能在 `cgroup.controllers` 里看到并启用它。你不能在子节点里突然打开一个父节点没下发的控制器。
2. **No internal process constraint**：非根 cgroup 只要在 `cgroup.subtree_control` 里启用了
   *domain* 控制器，就不能再直接放进程；进程必须落在叶子节点上。
   这就是为什么 systemd 的 `.slice` 只当下层节点，真正跑进程的是 `.service` / `.scope`。
   根 cgroup（`/`）不受此限制。

所以如果你手写 v2 实验，正确顺序是：建父组和子组 → 把进程移进子组 → 在父组的
`subtree_control` 里启用控制器 → 在子组里写限制文件。反了会被内核拒绝。

### 控制器文件什么时候出现

控制器的接口文件（`cpu.*`、`memory.*` 等）**由父节点启用控制器时在子节点里生成**。
`cgroup.controllers` 是「可用」，`cgroup.subtree_control` 是「已向子组启用」；两者不等于同一个东西。
例如根 cgroup 的 `cgroup.subtree_control` 里有 `+cpu +memory +pids`，它的直接子节点
`system.slice` 才会有 `cpu.weight`、`memory.max` 这些文件。

## 四、控制器逐个拆

### 4.1 CPU：quota 与 weight 是两件事

| 文件 | 语义 |
| --- | --- |
| `cpu.max` | 带宽硬上限，格式 `<quota> <period>`，微秒；默认 `max 100000` |
| `cpu.weight` | 相对权重，范围 1–10000，默认 100；只在同层兄弟都有可运行任务时按比例分 |
| `cpu.weight.nice` | 用 nice 值（-20..19）读写权重，适合对齐传统 nice |
| `cpu.stat` | 累计使用与限流统计：`usage_usec`、`user_usec`、`system_usec`、`nr_periods`、`nr_throttled`、`throttled_usec`、`nr_bursts`、`burst_usec` |
| `cpu.max.burst` | 允许临时透支的额度（微秒），默认 0 |
| `cpu.pressure` | CPU PSI，看任务因等 CPU 而停顿的比例 |

`cpu.max` 的读法：

```text
# 每 100ms 周期最多用 50ms CPU 时间 = 单核的 50%
cpu.max: 50000 100000

# 不限制
cpu.max: max 100000

# 每 100ms 最多 150ms = 最多吃满 1.5 个核（跨核并行）
cpu.max: 150000 100000
```

这里有两个常见误区：

- **`cpu.weight=200` 不是「能用 2 倍 CPU」**，它只是在兄弟 cgroup 竞争时比默认
  `100` 多分到一倍权重；没有竞争或父级限制很紧时，weight 不会凭空变出核。
- **平均 CPU 不高也可能被 throttle**。CFS bandwidth 按周期发额度：一个 100ms 周期里前
  20ms 跑满、后面闲着，平均看起来只有 20%，但高峰瞬间仍可能耗尽 quota 被节流。
  判断有没有被节流看 `cpu.stat` 里的 `nr_throttled` / `throttled_usec` 和 `cpu.pressure`，
  而不是只看 `top` 的瞬时百分比。

### 4.2 Memory：`memory.max` 不是 RSS

`memory.current` 统计的不只是匿名页：

- 用户态匿名页（堆、栈、匿名 mmap）；
- 文件页 page cache（可回收，但计入当前用量）；
- 内核对象（dentry/inode、部分 slab）；
- TCP socket buffer；
- `shmem` / tmpfs 占用等。

关键文件：

| 文件 | 语义 |
| --- | --- |
| `memory.current` | 当前（含后代）总用量，字节 |
| `memory.max` | 硬上限；超过且回收不过来时在该 cgroup 内触发 OOM killer |
| `memory.high` | 节流阈值；超过后进程被减速并承受强回收压力，**不会直接 OOM**，极端情况可暂时突破 |
| `memory.min` / `memory.low` | 最低/尽力保护：尽量避免回收该组内存（不是「预留」给它的独占内存） |
| `memory.swap.max` | swap 用量上限；`max` 表示不限制 |
| `memory.oom.group` | 写 `1` 时 OOM 把整组（含后代）作为一个整体杀，避免半死状态 |
| `memory.peak` | 历史峰值 |
| `memory.reclaim` | 写字节数主动触发回收（例如 `echo 1G > memory.reclaim`） |
| `memory.stat` | `anon`、`file`、`slab`、`shmem`、`sock`、`pgfault`、`pgmajfault` 等明细 |
| `memory.events` | `low/high/max/oom/oom_kill/oom_group_kill` 事件计数（层级累计） |
| `memory.events.local` | 只看本 cgroup 自己的事件，不含后代累计 |
| `memory.pressure` | 内存 PSI（`some` / `full`） |

为什么 `memory.current` 接近 `memory.max` 不一定是坏事？因为 page cache 是可回收的：读大文件会把
file cache 顶上来，内核在触顶时会先回收干净页，**只有匿名页、脏页和不可回收内存压不下去时才会
OOM**。所以排查看 `memory.stat` 的 `anon` / `file` / `slab`、`memory.events` 的 `max` / `oom_kill`，
再决定是不是泄漏。容器里执行 `free -m` 看到「内存快满」但容器没挂，也常常是这个原因。

`memory.events` 的计数器含义：

- `high`：超过 `memory.high` 被节流/进入直接回收的次数；
- `max`：接近 `memory.max` 的次数；
- `oom`：内存触顶且分配将失败的次数；
- `oom_kill`：被（任意层）OOM killer 杀掉的进程数；
- `oom_group_kill`：整组 OOM 次数（`memory.oom.group=1` 生效时）。

### 4.3 IO：按块设备限速

`io` 控制器作用在块设备层，`io.max` 的键是设备号 `MAJOR:MINOR`（用 `lsblk` 或
`stat -c '%t:%T' /dev/...` 查）：

```bash
# 8:16 读限 2 MiB/s，写限 120 IOPS
echo '8:16 rbps=2097152 wiops=120' > io.max
```

| 文件 | 语义 |
| --- | --- |
| `io.max` | `rbps` / `wbps` / `riops` / `wiops` 四个方向的上限；`max` 表示取消该项 |
| `io.weight` | 按设备（或 `default`）设置相对权重，默认 100，范围 1–10000 |
| `io.stat` | 每设备读写字节、IO 次数、队列深度、平均延迟等 |
| `io.pressure` | IO PSI |
| `io.latency` | 按延迟目标保护（需要 `CONFIG_BLK_CGROUP_IOCOST`） |

几个工程注意点：

- **`io.max` 不等于「应用写文件就限速」**：buffered write 通常先落到 page cache，真正回写时才受
  块层限制；而 page cache 的用量又记在 `memory.current`，所以内存和 IO 经常一起调。
- **磁盘设备号会变**（容器、云盘热插拔），写自动化规则时按设备解析而不是硬编码。
- 数据库、日志、容器镜像拉取共存时，`io.weight`/`io.max` 比单看吞吐更有用；配合 `io.pressure`
  判断是否真的在等 IO。

### 4.4 PIDs：限制的是线程数

`pids` 控制器看的是内核里的 **TID**（线程 ID），不只是进程数：

| 文件 | 语义 |
| --- | --- |
| `pids.max` | 本组及后代的任务数硬上限，默认 `max` |
| `pids.current` | 当前任务数 |
| `pids.events` | 触限拒掉 fork/clone 的事件计数 |

超过 `pids.max` 时 `fork()`/`clone()` 返回 `EAGAIN`。它常用来挡 fork bomb：一个进程可以靠
不断开线程把整机 `pid_max` 吃光，内存限制未必来得及触发，而 `pids.max` 能提前卡死。
systemd 的 `TasksMax=` 就是写这个文件。

注意**组织操作不受此限制**：你可以把已经存在的进程迁进一个 `pids.current > pids.max` 的组，
但之后它再创建新线程就会被拒。

### 4.5 cpuset：绑核与 NUMA

`cpuset` 控制任务能跑在哪些 CPU、哪些 NUMA 内存节点：

| 文件 | 语义 |
| --- | --- |
| `cpuset.cpus` | 允许的 CPU 列表（如 `0-3,8`）；受父节点约束 |
| `cpuset.mems` | 允许的内存节点列表（NUMA 机器上有意义） |
| `cpuset.cpus.effective` | 考虑父级与 CPU 热插拔后的实际生效 CPU |
| `cpuset.mems.effective` | 实际生效的内存节点 |

systemd 对应 `AllowedCPUs=` / `AllowedMemoryNodes=`。`cpuset` 不是用来「加速」的：它常用于
隔离实时/延迟敏感负载、把大 NUMA 机的任务限制在本地节点，避免跨节点访存。对普通 Web 服务，
乱绑核反而可能让调度器失去负载均衡空间。

### 4.6 其它控制器与 PSI

现代内核的 `cgroup.controllers` 可能还列出：

- `hugetlb`：巨页配额；
- `rdma`：RDMA 资源；
- `misc`：给非标设备做计费/限制的挂载点；
- `dmem`：较新内核里的设备内存控制（是否出现取决于内核版本与配置）。

v1 常见的 `devices`、`net_cls`、`net_prio` 在 v2 里不再通过独立控制器文件表达，而是改用
eBPF 程序和 cgroup 钩子实现；`perf_event` 在部分内核上保留。**结论：以实际
`cgroup.controllers` 为准，文档里没看到不代表内核不支持，看到了也不代表已经启用。**

PSI（Pressure Stall Information）是 cgroup 上非常值得用的一层观测。三类文件
`cpu.pressure` / `memory.pressure` / `io.pressure` 采用同样格式：

```text
some avg10=0.00 avg60=0.00 avg300=0.00 total=56316962
full avg10=0.00 avg60=0.00 avg300=0.00 total=55623546
```

- `some`：至少有一个任务因该资源停顿的时间占比；
- `full`：所有非空闲任务同时停顿的时间占比（例如全体都在等 IO 或内存回收）；
- `avg10/60/300`：10s / 60s / 300s 的加权平均百分比，`total` 是累计微秒数。

系统级在 `/proc/pressure/{cpu,io,memory}`；写入阈值还能用 `poll()` 等待触发（OOM 预警、自动扩容等）。
在较新的内核里 cgroup 的 `cpu.pressure` 也会有 `full` 行；老内核上可能只显示 `some`，以实际输出为准。

## 五、systemd 如何把 unit 映射成 cgroup

现在回到你贴的那段输出。systemd 的职责不是「另造一套资源限制」，而是把 unit 模型翻译成 cgroup 树：

| unit 类型 | cgroup 位置 | 是否放进程 |
| --- | --- | --- |
| `.slice` | `/system.slice`、`/user.slice`、`foo.slice`、`foo-bar.slice`（`foo-bar.slice` 是 `foo.slice` 的子节点） | 默认不放（no-internal-process） |
| `.service` | `/system.slice/<name>.service`，或 `Slice=` 指定的 slice 下 | 是，服务的进程 |
| `.scope` | `/system.slice/<name>.scope` 或 `/user.slice/.../session-N.scope` | 是，外部创建后被 systemd 接管的进程 |
| 用户会话 | `/user.slice/user-1000.slice/session-2.scope` | 登录 shell、X、终端里的进程 |
| 用户级服务 | `/user.slice/user-1000.slice/user@1000.service/app.slice/...` | 由 `systemctl --user` 或用户 systemd 管理 |
| 容器（systemd cgroup 驱动） | `/system.slice/docker-<id>.scope` 或 `/system.slice/cri-containerd-<id>.scope` | 容器 init 及其子进程 |

几个关键点：

1. **slice 是纯层级节点**：`-.slice` 是根 slice，`system.slice` 与 `user.slice` 是它下面的
   分支；slice 名字里的 `-` 表示嵌套，例如 `foo-bar.slice` 挂在 `foo.slice` 下。
2. **service/scope 是叶子**：真正执行任务的进程都落在叶子 cgroup 里。所以你在
   `systemctl status` 看到的 `init.scope` 是 PID 1 所在的叶子，而不是 slice。
3. **用户级 systemd 通过 delegation 拿到子树**：`user@1000.service` 被 systemd 委派了
   `/user.slice/user-1000.slice/user@1000.service` 子树（`Delegate=` 语义），用户级 unit 再在
   这棵子树里建 `app.slice`、`session.slice`、`init.scope` 等，互不越界。
4. **systemd 用它做进程追踪**：停止一个 service 时，systemd 不需要靠猜进程树，它知道该 unit 的
   所有进程都在对应 cgroup 里；通过 `cgroup.procs`、`cgroup.events`（`populated`）、
   `cgroup.freeze`、`cgroup.kill` 就能完整地冻结/终止/确认清空。

### systemd 配置项与 cgroup 文件的对应

| systemd 指令 | cgroup v2 文件 | 注意 |
| --- | --- | --- |
| `CPUWeight=` | `cpu.weight` | 相对权重，不是硬上限 |
| `CPUQuota=` | `cpu.max` | `CPUQuota=20%` → 单核 20%，即 `20000 100000`（默认 period 100ms） |
| `CPUQuotaPeriodSec=` | `cpu.max` 的 period | 改周期，通常不用 |
| `MemoryMax=` | `memory.max` | 硬上限，触发 cgroup 内 OOM；建议作为最后防线 |
| `MemoryHigh=` | `memory.high` | 节流/回收主机制，优先用它做内存控制 |
| `MemoryMin=` / `MemoryLow=` | `memory.min` / `memory.low` | 保护，不是硬预留 |
| `MemorySwapMax=` | `memory.swap.max` | swap 上限 |
| `TasksMax=` | `pids.max` | 统计线程数 |
| `IOWeight=` | `io.weight` | 每设备或 `default` 权重 |
| `IOReadBandwidthMax=` 等 | `io.max` | 需要指定设备路径/设备号 |
| `AllowedCPUs=` | `cpuset.cpus` | 受父级限制，实际看 `cpuset.cpus.effective` |
| `AllowedMemoryNodes=` | `cpuset.mems` | NUMA 场景 |
| `Delegate=` | 把子树权限交给 unit 内进程 | 用户 systemd、容器运行时的基础 |
| `OOMPolicy=`（service） | 配合 `memory.oom.group` | `continue` / `stop` / `kill`；`kill` 会设 `memory.oom.group=1` |

实操命令：

```bash
# 给运行中的 unit 临时调限制（落成 drop-in；systemctl daemon-reload 后仍在）
systemctl set-property myapp.service MemoryMax=512M CPUQuota=50% TasksMax=200

# 只看某个 unit 的 cgroup 路径和关键属性
systemctl show myapp.service -p ControlGroup -p MemoryMax -p CPUQuotaPerSecUSec -p TasksMax

# 跑一个临时 scope 看自己的 cgroup 与限制（退出即消失；--user 则作用于用户管理器）
systemd-run --user --scope -p MemoryMax=256M -p CPUQuota=50% \
  bash -c 'cat /proc/self/cgroup; d=/sys/fs/cgroup$(cut -d: -f3 /proc/self/cgroup); cat "$d/memory.max" "$d/cpu.max"'
```

警告：**不要在 systemd 管理的层级上直接 `mkdir` 或 `echo > cgroup.procs` 做长期配置**。
systemd 会按自己的状态同步层级，你手写的东西可能在下次 reload/重启时被覆盖或造成 unit 状态错乱。
实验请用 `systemd-run` 创建临时 unit，持久配置用 drop-in 或 `systemctl set-property`。

## 六、容器与 Kubernetes 视角

容器运行时最终做的事情可以浓缩成一条链路：

```text
container create
  ├── namespaces: pid / net / mnt / uts / ipc / user / cgroup
  ├── rootfs + capabilities + seccomp
  └── cgroup: 建一个子组，把容器 init 放进去，写 cpu/memory/io/pids 限制
```

### 6.1 容器的 cgroup 放在哪

- 使用 **systemd cgroup 驱动**（Docker `"exec-opts": ["native.cgroupdriver=systemd"]`，
  containerd / Kubernetes 默认也推荐）时，运行时通过 systemd 创建 transient scope：
  Docker 是 `/system.slice/docker-<id>.scope`，containerd 常见
  `/system.slice/cri-containerd-<id>.scope`。
- 使用 **cgroupfs 驱动**时，运行时自己直接建 `/sys/fs/cgroup/docker/<id>` 或
  `/sys/fs/cgroup/kubepods/...`。
- 两种驱动混用是常见故障源（kubelet 配 systemd、containerd 配 cgroupfs 时会出现统计/清理对不上）；
  Kubernetes 节点上检查 `crictl info` 或 `kubelet --cgroup-driver`，确保一致。

容器内看 `/proc/self/cgroup` 常常是 `0::/`，因为 **cgroup namespace** 把容器自己的 cgroup
当成了视图中的根；容器里的 `/sys/fs/cgroup` 通常只读挂载（或通过 cgroup namespace 虚拟化），
所以容器内看不到宿主机的整棵树，也一般看不到父级限额。

### 6.2 Kubernetes QoS 与 cgroup v2

Kubernetes 的 QoS 类和 cgroup 设置的大致关系：

| QoS | 条件 | 限制落到哪里 |
| --- | --- | --- |
| Guaranteed | 所有容器都有 requests 且与 limits 相等 | CPU `cpu.max`、内存 `memory.max` 按 limit 设置 |
| Burstable | 至少一个容器设了 requests/limits，但不满足 Guaranteed | limit 设硬上限，request 影响调度、CPU 权重等相对保护 |
| BestEffort | 所有容器都没有 requests/limits | 基本不设上限，节点资源紧张时最先被驱逐 |

几个常见误区：

- **request 不是硬预留**。调度器按 request 决定把 Pod 放到哪台节点，cgroup 侧对 request 的体现
  主要是权重/保护类参数，不是「这台机器先划 2 核给它」。
- **limit 才会触发节流/OOM**。`CPUQuota` / `cpu.max` 被用满会 CFS throttle（表现为延迟抖动，
  但进程不一定慢到报错）；`memory.max` 被用满且回收不下去会 OOM，容器被杀时退出码常见 137
  （128 + SIGKILL），Kubernetes 显示 `OOMKilled`。
- **page cache 也算进 memory.current**。一个只读大文件、跑得很快的容器可能因为 file cache
  接近 limit 被回收而看起来「内存高」，但只要 `anon` 不高、没有 `oom_kill`，通常不是泄漏。
- **节点 OOM 与 cgroup OOM 不同**：cgroup 触顶时，内核优先在该 cgroup 内挑选进程杀，不会
  随便杀到别的组（`memory.oom.group=1` 时整组杀）；节点级 OOM 才可能影响整机。
  kubelet 的驱逐（eviction）又是另一层策略，按 request/可用资源等条件提前驱逐 Pod。

排查容器内存问题时，在宿主机上找容器自己的 cgroup 路径（`crictl inspect` / `systemctl status`
/ `/proc/<pid>/cgroup`），然后读 `memory.stat`、`memory.events`、`memory.pressure` 比在容器里跑
`free` 更可靠。

## 七、一张排查清单

```bash
# 1. 我是谁：进程在哪个 cgroup
cat /proc/<pid>/cgroup
# 例：0::/system.slice/myapp.service

# 2. 进目录看限制与实时值
d=/sys/fs/cgroup$(awk -F: '{print $3}' /proc/<pid>/cgroup)
cat "$d/cpu.max" "$d/cpu.weight"
cat "$d/cpu.stat"
cat "$d/memory.max" "$d/memory.high" "$d/memory.current"
cat "$d/memory.stat"
cat "$d/memory.events"
cat "$d/pids.max" "$d/pids.current"
cat "$d/memory.pressure" "$d/cpu.pressure" "$d/io.pressure"

# 3. 找到对应的 systemd unit，用管理面看
systemctl status <unit>
systemctl show <unit> -p ControlGroup,MemoryMax,CPUQuotaPerSecUSec,TasksMax
systemd-cgls /system.slice/myapp.service
```

读数的顺序建议是：

1. **先确认树的位置**：是 `system.slice` 下的 system service，还是 `user.slice` 下的 user scope？
2. **再看限制**：`memory.max` / `cpu.max` 是 `max` 还是具体数？没有限制的故障往往不是 cgroup 造成的。
3. **看事件**：`memory.events` 的 `max` / `oom_kill` 是否在涨，`cpu.stat` 的 `nr_throttled`、`throttled_usec`
   是否在涨；这比瞬时 `top` 更能解释「周期性的卡顿」。
4. **看 PSI**：`memory.pressure` 的 `some`/`full` 是否长期为 0，`io.pressure` 是否在等磁盘，
   `cpu.pressure` 是否在等调度；PSI 给的是「实际停顿」的时间占比。
5. **最后下钻明细**：`memory.stat` 看 anon/file/slab/shmem，`io.stat` 看设备延迟，
   `pids.current` 看线程是否爆炸，`cpuset.cpus.effective` 看绑核是否生效。

## 八、常见误区速记

| 误解 | 实际 |
| --- | --- |
| cgroup = 容器 | cgroup 是内核的资源控制机制；容器还需要 namespaces、rootfs、capabilities 等 |
| `memory.max` 限制的是 RSS | 限制的是 memcg 总内存，包含 file cache、slab、socket buffer、shmem 等；可回收 page cache 触顶不必然 OOM |
| `cpu.weight` 是 CPU 上限 | 是兄弟间相对权重；硬上限是 `cpu.max`；`cpu.max` 看的是每周期额度，短时突发会被 throttle |
| `pids.max` 限制进程数 | 内核统计的是 TID/线程数；超出后 `fork`/`clone` 返回 `EAGAIN` |
| `systemctl status` 的 `CGroup: /` 表示所有东西都在根 cgroup | 它显示的是整棵 cgroup 树的根，`init.scope`、`system.slice`、`user.slice` 都是它的子分支 |
| `--deserialize=70` 是 cgroup 限额参数 | 是 systemd 内部通过 fd 70 传递序列化状态的启动参数，与资源限制无关 |
| 直接改 `/sys/fs/cgroup/...` 就好 | 在 systemd 机器上，长期配置应通过 unit / drop-in / delegation；手改会被管理面覆盖 |
| cgroup v2 还要找 `/sys/fs/cgroup/memory` | 统一层次只有 `/sys/fs/cgroup` 一棵树；`stat -fc %T /sys/fs/cgroup` 是 `cgroup2fs` |

## 九、参考资料

- Linux 内核文档（v6.6，固定版本）：[Control Group v2](https://github.com/torvalds/linux/blob/v6.6/Documentation/admin-guide/cgroup-v2.rst)
  —— `cpu` / `memory` / `io` / `pids` / `cpuset` 接口文件的权威定义
- Linux 内核文档（v6.6，固定版本）：[PSI - Pressure Stall Information](https://github.com/torvalds/linux/blob/v6.6/Documentation/accounting/psi.rst)
- systemd 255 文档：[systemd.resource-control](https://www.freedesktop.org/software/systemd/man/255/systemd.resource-control.html)
  —— `CPUWeight=`、`CPUQuota=`、`MemoryMax=`、`TasksMax=`、`Delegate=` 与 cgroup 文件的对应
- systemd 255 文档：[systemd.service — OOMPolicy=](https://www.freedesktop.org/software/systemd/man/255/systemd.service.html)
  —— `continue` / `stop` / `kill` 与 `memory.oom.group` 的关系
- systemd：[Control Group Delegation](https://systemd.io/CGROUP_DELEGATION/)
  —— 用户级 systemd 与容器运行时如何共享 cgroup 子树
