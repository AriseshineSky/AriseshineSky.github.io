# 29 · 虚拟机和容器

**一句话：** 虚拟机用“直接执行 + 拦特权指令”把整台机器卖 n 次，容器则用 namespace 和 cgroup 把操作系统自己切成 n 份。

> 视频：[29 - 虚拟机和容器](https://www.bilibili.com/video/BV1uaEB66EAH/)
> 讲义：[lect29.md](https://jyywiki.cn/OS/2026/lect29.md)
> 专栏：[jyy 操作系统原理 2026](/learning/jyy-os/)

## TL;DR

- 全系统模拟（取指令、译码、执行）性能不到 native 的 10%；QEMU 的 dyngen 用 `memcpy` 把连续的非跳转指令拼起来交给编译器优化，是“比解释执行好一些”的方案。
- Disco（SOSP'97）的关键是**直接执行**：让虚拟 CPU 直接在真实 CPU 上跑，VMM 只控制“VR 眼镜”（CR3 和页表），把有系统级副作用的指令 trap 出来模拟。
- Xen 的 paravirtualization 改操作系统主动配合；这些工作反过来推动了硬件：VT-x (2005)、VT-d (2006)、EPT (2008)、VIRTIO。
- 操作系统级虚拟化不需要模拟硬件：`chroot`（1979）只虚拟化文件系统一个命名空间，pid 也不是必须全局唯一——加一个“osid”就行。
- 于是有了 Linux namespaces（pid/user/mnt/ipc/net/time/uts，`clone` 带 `CLONE_NEW*`、`setns`、`unshare`）和正交的 cgroups（`/sys/fs/cgroup`）。
- namespace + cgroup + OverlayFS 分层镜像 = 容器，也就是 docker。K8s 再把它做成声明式的“容器编排”。

## 1. 全系统虚拟化：从模拟器到直接执行

最直接的做法是全系统模拟：取指令、译码、执行——就是 NEMU。简单，但性能不及 native 的 10%，致命。

QEMU 早期的 dyngen 换了个思路：**借用**一个有优化能力的编译器，为每条指令生成优化后的本机代码，运行时把连续的非跳转指令用 `memcpy` 组装起来并 relocate。讲义给的 PowerPC 例子：

```c
// 手写的 op（T0 通常是寄存器）
// op_movl_T0_r1; op_addl_T0_im; op_movl_r1_T0
void op_addl_T0_im(void) {
    T0 = T0 + ((long)(&__op_param1));
}
```

这只是“比解释执行好一些”，真正的 JIT 要把连续指令交给编译器做 profile-guided 优化。

转折点是 Disco（SOSP'97，作者 Mendel Rosenblum，也是 LFS 的作者，后来创办 VMware）。背景很朴素：ISP 卖的是物理机，而 bbs、邮件、Web 的 CPU 空闲率常在 90% 以上；虚拟机用起来和物理机完全一样，于是一台能当 n 台卖，还可以 oversubscribe。

Disco 的技术主张是“直接执行”：

- 不管是操作系统还是进程，看到的都是虚拟地址空间，区别只在于操作系统能改“VR 眼镜”（CR3、页映射）。
- VMM 只要控制住这副眼镜：模拟所有**有系统级副作用**的指令，包括关中断、I/O、所有对 CR3 和页表的修改，必要时“改写”一份 shadow page table 塞进 CR3。
- 这样就能在 Ring 3 里模拟执行 Ring 0 的代码（实际实现常用 Ring 1，或者 patch 掉特权指令）。

## 2. 硬件辅助与空间/时间转移

Xen（2003）走 paravirtualization：修改操作系统，让它主动配合。非特权代码直接在 Ring 1 执行，做分页、中断这些操作时 trap 到 Ring 0 由 hypervisor 处理。代价是要改 guest OS，好处是没有动态二进制翻译的开销。

这些工作最终影响了硬件设计：Intel VT-x（2005）、VT-d（2006）、EPT（2008），以及 VIRTIO（半虚拟化 I/O 设备的标准）。

虚拟机还有一个副产品：操作系统的**状态变成了可管理的对象**。

- ReVirt（OSDI'02）：记录并 replay 整机指令级执行，用于入侵分析——时间转移。
- Optimizing migration of virtual computers（OSDI'02）：把一台机器的状态通过 384 kbps 的 DSL 在几分钟内搬走——空间转移。

## 3. 操作系统级虚拟化：chroot 到 namespaces

换个问法：操作系统自己能不能虚拟化自己？应用只能看到系统调用 API，那操作系统只要“假装”自己在一个虚拟机里执行系统调用就够了。比如 `pstree` 看到一棵虚拟的进程树，pid 1 是 init。

关键观察是 **pid 不必是整个操作系统唯一的**。给每个进程加一个 `osid`，创建新 osid 时 pid 从 1 开始分配，`fork()` 继承父进程的 osid，再加一个 `vos(fs_root)` 之类的调用——功能上就差不多了。

顺带一个教训：pid 会被回收利用。`ps | grep SomeProcess` 之后 `kill -9 31181`，如果反射弧太长就可能错杀别的进程，pid 机制本身无法避免 TOCTTOU。解法是把 pid 变成 fd：`pidfd_open(pid)` 拿到稳定引用，`pidfd_send_signal(fd, sig)` 发信号，进程数据结构只要有引用计数就不会被回收。PID 是一个 leaky abstraction（TOCTTOU、僵尸进程、托孤）。

这个想法很古老：`chroot`（1979，Version 7 Unix）把进程的文件系统视图限制在某个子目录下，`chroot("/path/to/root")` 之后进程看到的 `/` 就是那个目录。但它只虚拟化了文件系统**一个**命名空间，PID、网络、用户都还是共享的，逃逸也很容易。

把“操作系统里有什么对象”列一遍，就知道还需要虚拟化什么：

| namespace | 隔离的东西 |
| --- | --- |
| pid | 进程号与进程树 |
| user | 用户和组（很重要，决定谁能当“容器里的 root”） |
| mnt | 文件系统和挂载点 |
| ipc | 信号量、消息队列、共享内存 |
| net | 网络设备、协议栈、端口（容器里也能有 `localhost:5000`） |
| time | 系统时间和时区 |
| uts | 主机名和域名 |

操作接口是 `clone` 时带 `CLONE_NEW*` 标志，外加 `setns`、`unshare` 改变某个对象的 osid。`/proc/[pid]/ns/` 下能看到这些，`lsns` 可以列出。

## 4. cgroups 与容器

namespace 解决“看见什么”，资源还要解决“能用多少”。cgroups 就是“圈一些进程，设定资源使用策略”，接口在 `/sys/fs/cgroup`，`cat /proc/*/cgroup` 能看到每个进程归属。

它是和 namespace **正交**的机制：一个管视图，一个管配额。两者合用就是容器：

```bash
# 概念上的最小容器：只有 busybox 的“系统中的系统”
unshare --pid --fork --mount-proc --uts --net --ipc chroot ./rootfs /bin/sh
```

再加上 25 讲讲过的 OverlayFS 分层镜像，就是 docker。

讲义对这个历史有个评价：VMware 把人类“带歪了”。2000 年就有 FreeBSD Jails，2006 年才引入 cgroups 和 namespaces，2008 年有 LXC。Richard Sutton 的 *The Bitter Lesson* 在这里也适用：具体机制不重要，有 meta-mechanism 就行。

## 5. 云原生：K8s 与“云时代的虚拟机”

如果应用只需要 Linux，容器和虚拟机在功能上完全一样，开销低很多，安全性略低。于是同一台物理机可以部署更多服务。

Kubernetes 做的是“容器编排”：把容器（Pod）当作无状态的虚拟机，动态、透明地管理——容器出错、网络异常、节点崩溃都可以在别处重启；访问和路由是声明式的，配好之后只访问 Gateway API，自动路由到正确容器，自动负载均衡和健康检查。

云原生的三条假设正好对应三种不可靠：

- 机器不可靠 → 多副本、自动故障转移。
- 人工不可靠 → 声明式，运维交给系统。
- 环境不可靠 → 容器化带来确定性。

## 自测

1. 全系统模拟和 Disco 的“直接执行”差在哪里？
   <details><summary>答案</summary>

   全系统模拟对每条 guest 指令都做取指、译码、执行，代价是几十倍的 slowdown。直接执行让 guest 的非特权代码原封不动在真实 CPU 上跑，VMM 只处理特权指令和页表切换（trap 出来模拟，或用 shadow page table）。所以 native 性能基本保留，代价是 VMM 必须准确识别“有系统级副作用”的指令。

   </details>

2. 为什么 `chroot` 单独用不足以做容器？
   <details><summary>答案</summary>

   它只改变文件系统视图。进程仍然共享 PID 空间、网络栈、IPC 和 uid 空间，能看到并影响容器外的进程；而且 root 在 chroot 内仍可能通过 `chroot` 逃逸（经典做法是在新根里再 `chroot` 并 `chdir("..")`）。容器需要 namespace 把每一类对象都切开。

   </details>

3. namespace 和 cgroup 正交，具体指什么？
   <details><summary>答案</summary>

   namespace 决定进程“看得见哪些对象”，cgroup 决定进程“能用多少资源”。可以只加 namespace 不加限制（看得见隔离但能跑满 CPU），也可以只加 cgroup 不加 namespace（同一视图里限速）。容器镜像、编排系统把两者组合起来用。

   </details>

4. `pidfd_open` 解决了什么 pid 解决不了的问题？
   <details><summary>答案</summary>

   pid 会被回收：你查到 31181 是目标进程，等发出 `kill` 时它可能已退出，31181 被分配给另一个进程，于是误杀。pidfd 是一个 fd，持有它会让进程数据结构保留引用计数，`pidfd_send_signal` 永远作用于当初那个进程。这是把 leaky abstraction 换成稳定句柄的通用手法。

   </details>

5. 为什么说硬件虚拟化（VT-x/EPT）出现之后，Xen 式的 paravirtualization 反而不那么必要了？
   <details><summary>答案</summary>

   paravirtualization 的动机是软件模拟特权指令代价高，所以要改 guest OS 配合。VT-x 提供了新的 CPU 执行模式，guest 的特权指令可以直接由硬件 trap 到 hypervisor；EPT 让页表二级翻译由硬件完成，不必维护 shadow page table。于是不用改 guest OS 也能接近原生性能。

   </details>

## 与实验 / 前后讲的关系

- 03 讲到 CPU Reset、06 讲到页表、07 讲到“一切皆文件”、25 讲到 OverlayFS：本讲把这些零件组装成“一台机器”和“一个容器”。
- 本讲没有对应 lab。M9 的崩溃一致性在容器里依然成立：容器共享内核，`fsync` 语义不因 namespace 改变。
- 28 讲的访问控制是本讲的另一半：namespace 切开视图，cgroup 限制配额，但真正的隔离强度取决于内核有没有漏洞——容器共享内核，这是它比虚拟机“安全性略低”的来源。
- 30 讲把本讲放回课程主线：虚拟化是“操作系统为应用服务”的极端形态——连“一台机器”都变成了 API。
- 讲义提到的原始文献：Disco（SOSP'97）、Xen and the art of virtualization（2003）、ReVirt（OSDI'02）、Optimizing migration of virtual computers（OSDI'02）、The Bitter Lesson。