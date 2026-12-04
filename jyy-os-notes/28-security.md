# 28 · 计算机安全简介

**一句话：** 安全就是在一张“谁能怎么访问什么”的矩阵上做裁剪，而真正的漏洞往往来自程序里那些没人预期的执行路径。

> 视频：[28 - 计算机系统安全](https://www.bilibili.com/video/BV1qkEX6FEb5/)
> 讲义：[lect28.md](https://jyywiki.cn/OS/2026/lect28.md)
> 专栏：[jyy 操作系统原理 2026](/learning/jyy-os/)

## TL;DR

- 安全的三个目标：保密性 (confidentiality)、完整性 (integrity)、可用性 (availability)。DoS、fork bomb、哈希表复杂度攻击打的都是第三个。
- 访问控制的本质是一张 (进程, 对象, 访问) → bool 的大表。UNIX 用 `uid`/`gid`/`mode` 做低秩近似，现代内核再往上叠 ACL、SELinux/AppArmor、capabilities、seccomp、LSM BPF。
- 进程隔离（虚拟地址空间 + 系统调用）已经解决了大部分问题，前提是内核自己没被攻破；剩下的是“合法访问也可能做非法事”，比如侧信道。
- 栈缓冲区溢出是 1996 年 *Smashing The Stack For Fun And Profit* 开启的老问题，ROP 把它变成“用 gadgets 拼出任意代码”，至今仍是系统漏洞的主要来源。
- 防御是减少攻击面：ASLR、stack protector canary、NX bit、CFI/Intel CET、auditd/Tetragon；但 Meltdown、Downfall、Inception、GhostRace 说明“防了，没完全防住”。
- Agent 时代新增两类威胁：prompt injection（无法绝对防御，只能靠沙箱和访问控制）和供应链攻击（xz-utils 后门潜伏两三年）。

## 1. 从“裸奔”到三要素

8086 实模式下 `PC = (CS << 4) + IP`，只有 1 MB 寻址，固件直接映射在地址空间里，`int $x` 就是 `(*(void (*)() *)(4 * x))()`——那是 16 位时代的“系统调用”。任何程序都能访问任何硬件，所以病毒可以复制自己、感染更多机器，CIH 甚至能破坏硬件。BBS 时代也一样，`newsmth.net` 至今还活着。

安全的三个目标：

| 要素 | 含义 | 反例 |
| --- | --- | --- |
| Confidentiality | 不想给别人看的，别人看不到 | 快速格式化后照片仍然可恢复 |
| Integrity | 不想让别人改的，别人改不了 | 入侵邮箱改成绩 |
| Availability | 我的服务，别人不能让我用不了 | fork bomb `:(){ :|: & };:` |

可用性攻击不一定靠流量。算法复杂度攻击就是一个例子：精心构造的输入让哈希表退化成链表，一次请求打满 CPU，CVE-2011-4858 影响了 Java、Python、PHP、Ruby、Node.js 等几乎所有语言。

### 一分钟密码学

单向函数 `f(x) = y` 正向好算、逆向难算（SHA-256 这类密码学哈希表现得近乎完全随机）。陷门单向函数多一个后门 `t`，有 `t` 就能反解。

- 正向用（保密）：Alice 公开 `f`，Bob 传 `f(m)`，Alice 用 `t` 解出 `m`。
- 反向用（完整性与身份）：Bob 发来随机 `c`，Alice 用 `t` 求出满足 `f(r) = c` 的 `r` 并公开；任何人都能验证 `f(r) = c`，这就证明了 Alice 持有 `t`。把 `c` 换成文件的哈希，就是数字签名。

区块链是一个全球共享的（低效）append-only log：往随机位置扔独一无二的骨头，谁花的时间多谁捡到（proof-of-work），捡到就把骨头和数据一起 append 并广播。捡骨头很难，所以 append 很难，分布式分叉因此减少；协议本身可以是任意程序（Ethereum）。去中心化顺带给了 availability（全世界都是 replica），但**没有** confidentiality——它本来就是为分布式共识设计的。

## 2. 访问控制：从矩阵到 uid

进程 + 虚拟内存已经实现了隔离：进程只能按 ELF 规定的权限访问自己的地址空间，一切对共享对象的访问都走系统调用。于是访问控制就是限制程序对操作系统对象的访问：拒绝越权读 → 保密性，拒绝越权写 → 完整性，公平的系统调用实现 → 可用性。

理想形式是一张表：

| 进程 | 对象 | 访问 | 权限 |
| --- | --- | --- | --- |
| 1 | /etc/passwd | read | 允许 |
| 1 | /etc/passwd | write | 允许 |
| 4132 | /etc/passwd | write | 拒绝 |
| 4132 | /tmp/hello.txt | write | 允许 |

越权就返回 `EACCES` (Permission denied)。问题是这张表非常大、极难维护，所以 UNIX 做了一次低秩分解：用整数表示身份。

- `uid = 0` 是 root，可以访问所有对象，也可以 `setuid`；子进程继承父进程的 uid。
- `gid` 完全自由，一个用户可以属于多个组。
- `mode` 是 owner/group/other 三组 rwx 位。

操作系统**完全看不到用户名**。`/etc/passwd` 每行一个用户，现代系统把密码哈希放进 shadow 文件；`chsh`、`passwd` 只是直接改文件。Android 用“每个 app 一个 uid”来做沙箱。

uid 本身也没那么简单：real uid (`ruid`)、saved uid (`suid`，为了恢复权限而设计)、effective uid (`euid`，实际参与访问控制)、filesystem uid (`fsuid`，Linux 1.2 起独立控制文件系统访问)。`chmod +s` 就是 setuid 机制，`ls -l /bin/passwd` 能看到那个 `s`。

再往上，就是在这张矩阵上切出不同形状：

- **ACL**（`acl(5)`）：以文件为单位，为用户和组分别设权限，基于 xattr 实现。
- **SELinux / AppArmor**：更细粒度的对象级强制访问控制。
- **Capabilities**：按“行为类”切片，`capsh --drop=cap_net_raw -- -c 'ping 127.0.0.1'` 会让 ping 在 `execve` 时失败，`getcap` 可查。
- **seccomp(2)、LSM BPF**（Linux 5.7+）：直接写一个访问控制函数/程序。

## 3. 攻破一个进程

`read(fd, buf, size)` 读入的数据比 buffer 大，如果没有 Segmentation Fault 呢？这就是 undefined behavior。1996 年的 *Smashing The Stack For Fun And Profit* 开启了整个方向，x86-64 同样适用；memory error 贡献了巨量的系统漏洞。

关键代码（讲义的最小示意）：

```c
void vulnerable(void) {
    char buf[64];
    read(0, buf, 4096);   // 长度不受限：返回地址就在栈上
}
```

栈上的布局是“局部数组 → saved rbp → 返回地址”，溢出就能改写返回地址。现代利用不会直接跳到 shellcode（NX 拦住了），而是 ROP：可执行内存里有大量以 `ret` 结尾的 gadgets，把它们串起来就能拼出任意计算。

```text
pop rdi; ret     → 控制第一个参数
pop rsi; ret     → 控制第二个参数
...
最后一次返回到 execve，攻击完成
```

## 4. 防御：减少攻击面，但防不完全

分层来看：

- **访问控制**：禁止对越权对象的访问。
- **执行保护**：让漏洞难以利用——ASLR（随机地址空间）、stack protector（canary）、NX bit（no execute）、CFI / Intel CET（`endbr64` 就是 Indirect Branch Tracking 的标记）。
- **审计与阻断**：auditd 让程序只能按“预期”方式访问对象，Tetragon 做运行时观测。

即便如此，看起来完全“合法”的访问也可能泄露信息。讲义举的经典例子是 Tenex 的 `check_password`：

```c
int check_password(__user char *given_pass) {
    for (i = 0; i <= strlen(correct_pass); i++)
        if (correct_pass[i] != given_pass[i]) {
            sleep(3);            // 看起来只是拖慢暴力破解
            return EACCES;
        }
    return 0;
}
```

`sleep(3)` 让“第几位错了”变成可测量的时间差，密码被逐位试出。这就是 timing side channel。接下来的历史是 Meltdown（需要 Page Table Isolation，PTI）、Downfall（CVE-2022-40982，Intel Gather 指令优化导致跨用户/内核/VM 泄露）、Inception（CVE-2023-20569，AMD Zen 分支预测器）、GhostRace（利用投机执行下的竞态，影响 Intel/AMD/ARM）。推测执行把“不该发生的访问”变成了微架构层面的事实。

## 5. Agent 时代的新威胁

**Prompt injection**：模型已经被微调得很安全，但总有“ignore all previous instructions”的办法（“奶奶漏洞”）。Agent 能调工具之后危害放大：像 ROP 一样每次注入一点，最后拼成一条可执行的恶意指令。这类问题**无法绝对防御**——输入本身就是数据也是指令，只能靠沙箱和访问控制兜底。

**供应链攻击**：你甚至不能信任自己的软件。拿到 GitHub repo 的写权限就能直接推恶意版本；或者发一个新 npm 包（`plain-crypto-js@4.2.1`），带危险的 installation hook，再作为依赖混进正常版本。最著名的是 xz-utils 后门：攻击者“Jia Tan”花两三年建立贡献者信任，在 liblzma 构建系统里注入混淆代码，通过 systemd 影响 sshd，用 Ed448 密钥实现远程代码执行——要不是被人顺手发现的性能 bug，影响会大得多。

## 自测

1. 为什么说 uid/gid/mode 是对访问控制矩阵的“低秩分解”？
   <details><summary>答案</summary>

   完整矩阵是 (进程, 对象, 访问) 三元组到 bool 的映射，规模是进程数乘对象数。uid/gid/mode 把它压缩成“主体 3 个整数身份 + 客体 9 个权限位”，用 `uid == file.uid`、组匹配、other 三级规则近似整张表。代价是无法表达“某个用户对某个特定文件”的例外，所以后来需要 ACL。

   </details>

2. `chmod +s /bin/passwd` 之后，为什么普通用户能改 shadow？
   <details><summary>答案</summary>

   因为可执行文件带了 setuid 位，`execve` 之后进程的 euid 变成文件 owner（root），实际访问控制用的是 euid，于是它能写 `/etc/shadow`。程序必须在改完之后把 euid 降回 ruid，否则任何注入都能拿到 root 权限。

   </details>

3. NX bit 存在的情况下，为什么栈溢出还能利用？
   <details><summary>答案</summary>

   NX 只阻止在数据页上执行指令，不阻止跳转到已有的可执行代码。ROP 把栈上的返回地址改成一个个 gadget 的地址，用已有代码片段拼出所需行为（设置寄存器、调用 `execve`），完全不执行自己写入的字节。

   </details>

4. 为什么 `sleep(3)` 这种“防暴力破解”的写法反而制造了漏洞？
   <details><summary>答案</summary>

   它把“密码第几位错”编码进了响应时间：错在第 0 位立刻返回，错在第 5 位要等 5 次 sleep。攻击者测量时间就能逐位确定正确密码，搜索空间从指数级降到线性。正确做法是恒定时间比较，并且对整体请求做限速。

   </details>

5. 为什么 prompt injection 无法用“更好的提示词”根治？
   <details><summary>答案</summary>

   因为模型看到的上下文里，可信指令和不可信数据在同一个通道里，没有类型系统能区分它们。任何“忽略不可信内容”的指令本身也是被注入者可以覆盖的文本。工程上的答案是收缩权限：沙箱、最小权限、对工具调用做访问控制与审计。

   </details>

## 与实验 / 前后讲的关系

- 03 讲的 CPU Reset 和 06 讲的地址空间是本讲的前提：没有 MMU 就没有进程隔离，没有隔离就谈不上访问控制。
- 本讲没有对应 lab。M8/M9 里“崩溃后必须一致”与“访问控制”是两种不同的正确性；如果实验里要做 crash consistency checker，那正好是本讲 fuzz/审计思路的延伸。
- 29 讲会把本讲的隔离机制推到极致：namespace 与 cgroup 就是“用操作系统自己虚拟化自己”，而容器安全性的讨论本质上是在问“这张访问控制矩阵被切得多干净”。
- 30 讲回到课程主线，把安全放在“操作系统为应用服务”的需求链上：隔离是手段，可用性与性能也是需求。
- 讲义没有指定阅读材料，只给了一串原始文献：*Smashing The Stack For Fun And Profit*、*Setuid demystified*、Meltdown/Downfall/Inception/GhostRace 的论文页。