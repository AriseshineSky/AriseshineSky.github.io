# 术语表（CS:APP 全课程）

12 篇章节笔记共用这一张表：同一个英文术语全篇同一译法。第二列是正文用的中文，第三列只写**最容易搞混的那条边界**。

## 第 1 章 · 全景

| 术语 | 中文 | 一句话辨析 |
|---|---|---|
| system | 系统 | 硬件 + 操作系统 + 编译器 + 网络四件套的整体，不是"操作系统"的同义词 |
| context | 上下文 | 一个程序运行所需的全部状态（PC、寄存器、内存）；"bits + context" 是第 1 章的定义句 |
| translation | 翻译 | 源文件 → 可执行文件的四步：预处理、编译、汇编、链接 |
| instruction set architecture (ISA) | 指令集体系结构 | 机器码与处理器之间的契约；同一 ISA 上编译的代码可以换 CPU 跑 |
| microarchitecture | 微体系结构 | ISA 的具体实现（流水线、缓存、分支预测），对程序员不可见但决定性能 |
| cache memory | 高速缓存 | 小而快的存储层，靠**局部性**而非"常用数据"生效 |
| Amdahl's law | 阿姆达尔定律 | 加速比上限由不可加速部分决定：`S = 1/((1−α) + α/k)` |
| concurrency / parallelism | 并发 / 并行 | 并发是逻辑上同时推进（可以单核），并行是物理上同时执行 |
| abstraction | 抽象 | 操作系统三大抽象：进程、虚拟内存、文件 |

## 第 2 章 · 信息表示

| 术语 | 中文 | 一句话辨析 |
|---|---|---|
| word size | 字长 | 指针宽度 = 虚拟地址宽度；x86-64 是 8 字节，`long` 与指针同宽 |
| little endian / big endian | 小端 / 大端 | 最低有效字节在最低地址；x86 是小端 |
| two's complement | 补码 | 最高位权重取负；`-x = ~x + 1`，`TMin` 没有对应正数 |
| unsigned / signed conversion | 无符号/有符号转换 | 位模式不变，只是解释变了；同一组位在两种解释下值不同 |
| sign extension | 符号扩展 | `movslq` 用最高位填充；零扩展用 `movz` 系列补 0 |
| truncation | 截断 | 直接砍高位，结果按目标宽度重新解释（模 2^w） |
| integer overflow | 整数溢出 | C 里有符号溢出是**未定义行为**，无符号是模 2^w 回绕 |
| logical vs arithmetic shift | 逻辑/算术右移 | 无符号用逻辑右移（补 0），有符号算术右移（补符号位）；C 里负数右移由实现定义（GCC 算术） |
| NaN / denormalized | 非数 / 非规格化数 | `exp=255, frac≠0` 是 NaN（`NaN != NaN`）；`exp=0, frac≠0` 是非规格化数，用来平滑下溢 |
| rounding mode | 舍入模式 | IEEE 754 默认 round-to-even（向偶数舍入），不是"四舍五入" |
| mantissa / significand | 尾数 / 有效数字 | `double` = 1 符号位 + 11 指数位 + 52 尾数位；有效数字隐含前导 1 所以是 53 位精度 |
| associativity of arithmetic | 算术结合律 | 浮点加法不满足结合律，编译器因此**不会**替你重排（除非 `-ffast-math`） |

## 第 3 章 · 机器级表示

| 术语 | 中文 | 一句话辨析 |
|---|---|---|
| AT&T syntax | AT&T 语法 | `mov src, dst`，寄存器带 `%`，立即数带 `$`，与 Intel 语法操作数顺序相反 |
| operand specifier | 操作数说明符 | `Imm(rb, ri, s)` = `Imm + R[rb] + R[ri]*s`，比例因子只能是 1/2/4/8 |
| condition code | 条件码 | `CF/ZF/SF/OF`，由算术指令顺手设置；`cmp` 只设条件码不写目的 |
| lea | 加载有效地址 | 只算地址不访存，编译器用它做加法与乘常数 |
| jmp / call / ret | 跳转/调用/返回 | `call` 把返回地址压栈，`ret` 弹出到 PC |
| stack frame | 栈帧 | `%rsp` 指向栈顶，函数入口 `sub` 分配、`leave`/`add` 回收 |
| callee-saved / caller-saved | 被调用者保存 / 调用者保存 | `rbx rbp r12–r15` 由被调者保存；`rax rdi–r9 r10 r11` 由调用者负责 |
| register spilling | 寄存器溢出 | 寄存器不够时把局部变量放回栈上 |
| RIP-relative addressing | RIP 相对寻址 | x86-64 默认取全局变量方式，因此位置无关代码（PIC）天然可行 |
| buffer overflow | 缓冲区溢出 | 无边界检查的数组写覆盖返回地址；教材用 `gets` 演示 |
| NX / stack canary / ASLR | 不可执行栈 / 栈保护 / 地址空间随机化 | 三层防御；`canary` 检测，`NX` 与 ROP 对抗，`ASLR` 提高猜测成本 |
| ROP | 返回导向编程 | 不注入代码，只拼 `gadget` 的返回地址链 |

## 第 4 章 · 处理器体系结构

| 术语 | 中文 | 一句话辨析 |
|---|---|---|
| Y86-64 | Y86-64 | 教材定义的 x86-64 精简子集，指令少到能一张表列完，但保留条件码与栈 |
| HCL | 硬件控制语言 | 描述组合逻辑与状态更新的迷你语言，`bool` 写组合逻辑，`int` 写字级逻辑 |
| SEQ | 顺序实现 | 一条指令走完五个阶段才取下一条：取指、译码、执行、访存、写回 |
| pipeline register | 流水线寄存器 | 阶段之间传递数据的寄存器，是流水线得以并发的前提 |
| control hazard | 控制冒险 | 分支结果未知时取错指令；SEQ+ 用**预测 PC**，预测错就 `bubble` |
| data hazard | 数据冒险 | 后一条指令要用前一条还没写回的值；`forwarding`（旁路）解决大部分 |
| load/use hazard | 加载-使用冒险 | `mrmovq` 之后马上用该值，需要 `stall` 一个周期 |
| forwarding | 旁路/转发 | 把执行阶段的结果直接送到下一指令的译码阶段，而不等写回 |
| CPE | 每元素周期数 | 教材的性能单位：处理一个数组元素平均要几个时钟周期 |

## 第 5 章 · 优化

| 术语 | 中文 | 一句话辨析 |
|---|---|---|
| CPE | 每元素周期数 | `CPE = cycles / n`，优化就是把这条线压向延迟下界 |
| latency / throughput | 延迟 / 吞吐 | 一条指令从进到出 vs 多条同时推进；超标量让吞吐 > 1/延迟 |
| loop unrolling | 循环展开 | 减少循环开销与分支，但**不**自动增加并行度 |
| multiple accumulators | 多累加器 | 打破单累加器的数据依赖，把延迟交给多个功能单元掩盖 |
| reassociation | 重结合 | 整数乘法/加法可重排（无溢出前提下），浮点不可以 |
| critical path | 关键路径 | 数据依赖链的长度，决定延迟下界 |
| register spilling | 寄存器溢出 | 展开过度导致寄存器不够，反而变慢 |
| branch prediction | 分支预测 | 现代 CPU 会预测，但预测错误代价约十几个周期；`cmov` 把控制依赖变成数据依赖 |
| aliasing | 别名 | 编译器无法证明 `*dest` 与 `*src` 不重叠时，每次循环都要重新载入 |
| profiling | 性能剖析 | `gprof` / `perf` 找热点，而不是凭直觉猜 |

## 第 6 章 · 存储层次

| 术语 | 中文 | 一句话辨析 |
|---|---|---|
| SRAM / DRAM | 静态/动态随机存取存储器 | SRAM 用触发器（快、贵、作缓存），DRAM 用电容（慢、密、作主存），需定期刷新 |
| row buffer | 行缓冲 | DRAM 按行读出整行，行命中比列命中快得多；这是"局部性"的硬件根源 |
| SSD / flash | 固态盘 / 闪存 | 无机械寻道，但写入前要按块擦除，所以有**写放大**与 GC |
| locality | 局部性 | 时间局部性（刚用过还会用）与空间局部性（附近的会用到）；程序性能的第一来源 |
| cache line / block | 缓存行 / 块 | 与内存交换的最小单位，教材用 64 B（`b = 6` 位块偏移） |
| set / tag / index | 组 / 标记 / 索引 | 地址切成 `t | s | b`；组相联度 `E` 决定冲突有多严重 |
| direct-mapped / set-associative / fully-associative | 直接映射 / 组相联 / 全相联 | `E=1` / `1<E<C/B` / `E=C/B` |
| conflict miss | 冲突失效 | 组不够导致的失效；全相联缓存没有冲突失效 |
| write-through / write-back | 写直达 / 写回 | 写回需要脏位，减少总线流量 |
| write-allocate / no-write-allocate | 写分配 / 非写分配 | 写未命中时是否先取块；通常配写回用写分配 |
| blocking | 分块 | 把大矩阵切成能装进缓存的小块，是 `mem:blocking` 的核心技巧 |
| memory mountain | 内存山 | 教材用 `mountain` 程序测出的 (size, stride) → 吞吐三维图 |

## 第 7 章 · 链接

| 术语 | 中文 | 一句话辨析 |
|---|---|---|
| compiler driver | 编译驱动程序 | `gcc` 本身只是调度器，真正干活的是 `cc1`/`as`/`ld` |
| relocatable / executable / shared object | 可重定位 / 可执行 / 共享目标文件 | `.o` 还不能运行；可执行文件地址已定；`.so` 加载时再定 |
| symbol table | 符号表 | `.symtab` 记录全局符号；`static` 让符号变成本地（local） |
| strong / weak symbol | 强/弱符号 | 函数与已初始化全局变量是强符号；未初始化全局变量是弱符号，重名时强符号胜 |
| relocation entry | 重定位条目 | `.rela.text` 告诉链接器"这个位置要加上某符号的地址" |
| PC-relative relocation | PC 相对重定位 | `R_X86_64_PC32`/`PLT32`，位置无关代码的基础 |
| static library / archive | 静态库 / 归档文件 | `.a` 是一堆 `.o` 的打包；链接器只取出**被引用**的成员 |
| shared library | 共享库 | `.so` 在加载时或运行时链接，多进程共享同一份代码页 |
| PIC | 位置无关代码 | 用 RIP 相对寻址 + GOT，使 `.so` 能被映射到任意地址 |
| GOT / PLT | 全局偏移表 / 过程链接表 | GOT 存符号地址，PLT 是延迟绑定的跳板；`LD_BIND_NOW` 可关掉惰性绑定 |
| interpositioning | 插桩/拦截 | 编译期（`-Wl,--wrap`）、链接期、运行期（`LD_PRELOAD`）三种抢函数 |

## 第 8 章 · 异常控制流

| 术语 | 中文 | 一句话辨析 |
|---|---|---|
| exceptional control flow (ECF) | 异常控制流 | 正常跳转之外的突变：异常、进程切换、信号、非本地跳转 |
| exception / interrupt | 异常 / 中断 | 异常由指令引起（同步），中断由外部设备引起（异步）；处理器里的处理方式相同 |
| trap / fault / abort | 陷阱 / 故障 / 中止 | `trap` 是故意的（系统调用），`fault` 可重执行（缺页），`abort` 不可恢复 |
| logical control flow | 逻辑控制流 | 每个进程看到的"自己的 PC 序列"，互相交错成并发流 |
| context switch | 上下文切换 | 内核保存旧进程的寄存器与页表、恢复新进程；不是免费的 |
| user mode / kernel mode | 用户态 / 内核态 | 用 `%cs` 的 mode 位区分；特权指令与内存保护靠它兜底 |
| system call | 系统调用 | 用户态进入内核的唯一正规入口，x86-64 用 `syscall`，返回 `-1` 且置 `errno` 表示失败 |
| `fork` / `execve` / `exit` | 创建 / 加载 / 终止 | `fork` 一次调用两次返回（子进程返回 0），`execve` 换掉地址空间不换 PID |
| zombie / orphan | 僵尸 / 孤儿 | 已退出未回收是僵尸；父进程先死由 `init` 收养 |
| signal | 信号 | 内核发给进程的"软件中断"，只有 pending 位与 blocked 位，没有队列（同种信号会合并） |
| nonlocal jump | 非本地跳转 | `setjmp`/`longjmp` 绕过栈帧直接跳，用于错误恢复；与 C++ 异常语义不同 |

## 第 9 章 · 虚拟内存

| 术语 | 中文 | 一句话辨析 |
|---|---|---|
| virtual/physical address | 虚拟/物理地址 | CPU 发出虚拟地址，MMU 翻译；进程之间互不可见靠的正是翻译 |
| page table / PTE | 页表 / 页表项 | 多级页表是一棵树，PTE 里有有效位、权限位、脏位 |
| page fault | 缺页 | `fault` 类异常：内核把页换入、更新 PTE，再**重新执行**那条指令 |
| TLB | 快表 | 页表项的缓存；TLB 命中可以省掉多级页表访存 |
| multi-level page table | 多级页表 | 只为已分配的地址区间建页表，省内存 |
| VPO / VPN / TLB index | 页内偏移 / 页号 / TLB 索引 | 一个地址在缓存与 TLB 里的切法不同，第 9 章的核心算例 |
| mmap | 内存映射 | 把文件或匿名内存映射到地址空间；`fork` 与 `execve` 都靠它 |
| heap / brk | 堆 / 程序间断点 | `malloc` 的大块走 `mmap`，小块从 `brk` 维护的堆上切 |
| fragmentation | 碎片 | 内部碎片（块比请求大）与外部碎片（空闲太多但不能满足一个请求） |
| implicit / explicit free list | 隐式/显式空闲链表 | 隐式靠块头长度遍历，显式把空闲块串起来 |
| boundary tag | 边界标签 | 块尾复制块头，使合并前一块变成 O(1) |
| segregated free list | 分离空闲链表 | 按大小分类的多个链表，近似 best fit，快得多 |
| garbage collection | 垃圾回收 | `mark & sweep` 在 C 里只能保守扫描，因为无法区分指针与整数 |

## 第 10 章 · 系统级 I/O

| 术语 | 中文 | 一句话辨析 |
|---|---|---|
| file descriptor | 文件描述符 | 内核对象表里的下标；0/1/2 是 stdin/stdout/stderr |
| `open` / `close` / `read` / `write` | 打开/关闭/读/写 | 无缓冲系统调用；`read` 返回 0 表示 EOF，`short count` 是常态 |
| robust I/O (RIO) | 健壮 I/O | 教材封装的 `rio_readn`/`rio_readlineb`，处理短计数与 EINTR |
| buffered I/O | 带缓冲 I/O | `stdio` 的 `FILE*` 在用户态维护缓冲区，减少系统调用 |
| file metadata / `stat` | 文件元数据 / `stat` | `st_mode` 里有类型与权限位；`S_ISREG` 判断普通文件 |
| directory / `opendir` | 目录 | 目录是"文件名 → inode"的映射；`readdir` 返回的是名字，不是路径 |
| redirect | 重定向 | `dup2(fd, 1)` 把 stdout 换成文件，是 `>` 的实现 |
| shared file / dup | 共享文件表项 | `fork` 后父子共享 offset；`dup` 复制描述符指向同一表项 |
| `select` / `epoll` | I/O 多路复用 | 一个线程等多个 fd；`epoll` 用就绪链表避免 O(n) 扫描 |

## 第 11 章 · 网络编程

| 术语 | 中文 | 一句话辨析 |
|---|---|---|
| client / server | 客户端 / 服务器 | 客户端主动 `connect`，服务器 `bind`+`listen`+`accept` |
| socket | 套接字 | 网络 fd；`AF_INET` + `SOCK_STREAM` 是 TCP |
| `sockaddr_in` | 套接字地址 | `sin_addr` 是 4 字节网络序，`htons`/`htonl` 负责字节序 |
| big-endian network order | 网络字节序 | 网络统一大端，x86 主机是小端，所以必须转换 |
| `getaddrinfo` | 地址解析 | 取代 `gethostbyname`，协议无关、线程安全 |
| iterative / concurrent server | 迭代/并发服务器 | 一个连接处理完再下一个 vs 每连接一个进程/线程 |
| HTTP request/response | HTTP 请求/响应 | 请求行 + 头 + 空行 + 体；`Content-Length` 决定怎么读 |
| proxy / caching proxy | 代理 / 缓存代理 | Proxy Lab：转发 + 缓存 + 并发三件事 |

## 第 12 章 · 并发编程

| 术语 | 中文 | 一句话辨析 |
|---|---|---|
| process-based / event-based / thread-based | 进程/事件/线程并发 | 三种服务器并发模型，代价各不相同 |
| thread | 线程 | 共享地址空间、独立栈与寄存器；`pthread_create` 的 `routine` 必须是指针 |
| race condition | 竞争条件 | 结果依赖调度顺序；本质是"读-改-写"不是原子的 |
| critical section | 临界区 | 访问共享状态、必须互斥执行的代码段 |
| mutex / semaphore | 互斥锁 / 信号量 | 锁是二值特例；信号量有计数，`P`/`V` 即 `wait`/`post` |
| progress / bounded waiting | 进展 / 有限等待 | 互斥的三条件：互斥、进展、有限等待；加上"无死锁"才够用 |
| deadlock | 死锁 | 循环等待；预防手段：加锁顺序、`trylock`、超时 |
| prethreading | 预线程化 | 主线程预先建好 worker，用 `sbuf` 分发连接 |
| producer-consumer | 生产者-消费者 | 有界缓冲区 + 两个信号量（`slots`/`items`）+ 一个互斥锁 |
| readers-writers | 读者-写者 | 第一类（读者优先）会饿死写者；第二类相反 |
| thread safety / reentrancy | 线程安全 / 可重入 | 不共享状态是线程安全；不依赖静态缓冲才是可重入 |
| false sharing | 伪共享 | 两个核改同一缓存行的不同变量，仍然互相失效 |
| strong scaling / weak scaling | 强/弱扩展 | 固定问题规模加核 vs 每核问题规模固定加核 |

## 通用

| 术语 | 中文 | 一句话辨析 |
|---|---|---|
| undefined behavior | 未定义行为 | 标准不规定结果，编译器可以做任何事；有符号溢出、越界、`free` 后使用 |
| ABI | 应用二进制接口 | 调用约定（`rdi,rsi,…`）、对齐、结构体内存布局的契约 |
| object file / section | 目标文件 / 段 | `.text` `.data` `.bss` `.rodata` `.symtab` `.rela` |
| gdb | 调试器 | `x/gx`、`p $rsp`、`disas`、`info registers`；Attack Lab 的主力工具 |
