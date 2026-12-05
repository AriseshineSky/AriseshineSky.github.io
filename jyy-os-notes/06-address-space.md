# 06 · 进程的地址空间

**一句话：** 操作系统用 mmap 系列系统调用管理每个进程的“内存”这张表，让指针的每一次解引用都有确定的去处。

> 视频：[06 - (入侵) 进程的地址空间；mmap, munmap, mprotect](https://www.bilibili.com/video/BV18nAjz9EcW/)
> 讲义：[lect6.md](https://jyywiki.cn/OS/2026/lect6.md)
> 专栏：[jyy 操作系统原理 2026](/learning/jyy-os/)

## TL;DR

- CrazyOS 的 `struct proc` 里有一块 `uint8_t mem[MEM_SIZE]`，代码、数据、堆、栈全在这同一份内存里；这就是进程地址空间的原型。
- 地址空间里的字节“是什么”由 ISA 决定，“放哪”由链接与可执行文件格式决定，“初始是什么样”由操作系统加载器加 ABI 决定。
- `execve` 之后的初始状态只在 System V ABI 第 3.4 节 “Process Initialization” 里规定了一部分：部分寄存器，加上放在栈上的 `argv`、`envp` 字符串；其余来自 ELF 的 `PT_LOAD` 段，每段有 rwx 权限。
- 管理地址空间只需要三个系统调用：`mmap` 增/改映射、`munmap` 删映射、`mprotect` 改权限；`MAP_ANONYMOUS` 申请匿名内存，给 `fd` 则把文件搬进地址空间。
- 所有和内存相关的功能底层几乎都是 `mmap`：malloc 的大块内存、Memory-mapped I/O、`shm_open` 共享内存、JIT 生成代码。
- 一个进程可以访问别的进程的地址空间（`ptrace`、`process_vm_writev`、`/proc/[pid]/mem`），这既是调试器的基础，也是游戏修改器的原理。
- “映射进地址空间”和“允许访问”是两套开关：内核那一半确实映射在每个进程里（所以 `syscall` 不用换页表），但页表项的 U/S 位让用户态一碰就 `SIGSEGV`；KPTI 是“真不映射”的版本，代价是每次进出内核都要切 CR3。

## 1. 地址空间就是 struct proc 里的那块 mem

05 讲留下的问题很具体：进程是有“内存”的。CrazyOS 把它写死成一个结构体：

```c
#define MEM_SIZE (1 << 20)
#define MEM_OFFSET 0x80000000u
#define STACK_TOP (MEM_OFFSET + MEM_SIZE)

struct proc {
  struct CPUState cpu;     // points to mem[MEM_SIZE]
  uint8_t mem[MEM_SIZE];   // OS-internal state (pid, buf, buf_len, ...)
};
```

堆栈指针指向 `mem` 的某个位置，PC 指向 `mem` 里的某条指令，全局变量也在 `mem` 里。**代码、数据、堆、栈都在同一份内存里**，这就是地址空间。

指针能不能访问它？讲义直接上手：

```c
volatile char *ptr = input();
*ptr;      // load
*ptr = 1;  // store
```

`volatile` 是必须的：它告诉编译器“这个地址的读写有副作用、不能被优化掉或重排”，否则编译器看到 `*ptr;` 这种没有结果的语句会直接删掉。

接着做的是[重新理解指针](https://jyywiki.cn/OS/demos/virtualization/pointers)：写一个程序让指针分别指向代码、数据、栈，打印地址并读出内容，再验证指向 `main` 的指针读出来的确实是 `main` 的二进制指令。

这里引出全课的关键问题——**计算机世界里没有魔法**。每个字节都一定是有规定的：地址空间里每个字节是怎么来的，谁规定的。讲义把这个问题的答案拆成三层：

| 问题 | 由谁规定 |
| --- | --- |
| 字节“是什么” | 本身不带类型，由 CPU 的 ISA 决定 |
| 字节“放哪” | 编译/汇编生成 `.text`、`.rodata` 等段，链接器决定布局 |
| 字节“初始是什么样” | 操作系统加载器 + ABI 约定 |

加载器要做的事：加载程序段、清零 bss、建立初始 CPU 状态（PC、SP）、准备运行时栈内容（`argc`、`argv`、`envp`、`auxv`），并划定堆、栈这些动态区域。

## 2. execve 之后地址空间里到底有什么

System V ABI 的 “Process Initialization” 一节只规定了**一部分**初始状态：几个寄存器和栈。`argv` 和 `envp` 指向的字符串本身就摆在栈上。剩下的来自 binary 里的 `PT_LOAD` 段——内存是分成一段一段的，每段有自己的访问权限。

讲义的态度是“概念是概念，实现是实现”，所以直接去看：

- `minimal.S` 这样几乎没有数据的程序，地址空间里“什么也没有”；
- 真实进程的地址空间可以用 `/proc/[pid]/maps` 读出来。

对应的 demo 是[探索进程地址空间](https://jyywiki.cn/OS/demos/virtualization/addr-space)：给一个 pid，解析它的地址空间，逐段说明是什么，如果该段可执行，就把第一个 KB 的内容反汇编（兼容 x86-64 和 arm64）。这个工具只需要读 `procfs`、解析 ELF、接一个反汇编库。

顺带回答“malloc 的内存从哪来”：从 `minimal.S` 出发，地址空间里什么都没有，而 MMU 是操作系统给进程强制戴上的 VR 眼镜，所以**应该有一个系统调用可以配置它**。UNIX 的原始答案是 `brk`/`sbrk`——`.bss` 后面有一个 “break”，往上推就是分配内存。今天真正的机制是 mmap。

## 3. mmap / munmap / mprotect

三个系统调用，语义就是“在 `struct proc` 上增加/删除/修改一段可访问的内存”：

```c
// 映射
void *mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset);
int munmap(void *addr, size_t length);

// 修改映射权限
int mprotect(void *addr, size_t length, int prot);
```

参数里两个关键点：

- `MAP_ANONYMOUS`：匿名映射，即申请内存，背后没有文件；
- 给 `fd`：把文件“搬到”进程地址空间里，读写这块内存就是读写文件。

`prot` 是 `PROT_READ` / `PROT_WRITE` / `PROT_EXEC` 的组合，`mprotect` 事后还能改。讲义还举了个“更疯狂的想法”：用这套 API Vibe Code 一个全功能的 CrazyOS。

两个例子说明它的用法：

**申请大量内存**。`mmap` 瞬间完成分配，因为系统调用返回的那一刻进程可能一个字节的物理内存都没拿到，直到首次访问触发缺页异常才真正分配。`mmap`/`munmap` 为 `malloc`/`free` 提供了机制，用 `strace` 或 gdb 就能看到这一层。

**Everything is a file**。映射一个大文件、只访问其中一小部分：

```python
with open("/dev/sda", "rb") as fp:
    mm = mmap.mmap(fp.fileno(), prot=mmap.PROT_READ, length=128 << 30)
    hexdump.hexdump(mm[:512])
```

128 GiB 的映射不需要 128 GiB 内存，读前 512 字节就只碰一个块设备扇区。AddressSanitizer 也是这个套路：用 mmap 分配 shadow memory，`strace` 里看得很清楚。

### 关键代码 / 命令

```c
#include <sys/mman.h>
#include <stdio.h>

int main() {
  // 匿名映射一页，可读写
  char *p = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (p == MAP_FAILED) { perror("mmap"); return 1; }
  p[0] = 'A';

  // 改成只读后再写，会收到 SIGSEGV
  mprotect(p, 4096, PROT_READ);
  printf("%c\n", p[0]);
  munmap(p, 4096);
  return 0;
}
```

`mmap` 失败返回 `MAP_FAILED`（即 `(void *)-1`），不是 NULL；`length` 会按页向上取整。

## 4. 内核空间为什么在每个进程的地址空间里

`/proc/[pid]/maps` 里列出来的全是用户半区（`0x7fff_ffff_f000` 往下），上面那一半 —— x86-64 的 `0xffff_8000_0000_0000` 往上 —— 是内核（唯一的例外是 `[vsyscall]` 那一行，4.4 再说）。问题很自然：**既然用户程序碰不到，为什么不干脆不映射，让它彻底不存在？**

因为“映射”和“可访问”是两套独立的机制，而“不映射”买到的东西远不如想象的多。

### 4.1 翻译表和权限位是两个开关

| 机制 | 由谁实现 | 决定什么 | 违反的后果 |
| --- | --- | --- | --- |
| 页表项存在 | MMU 查表 | 这个地址能不能翻译（有没有映射） | `#PF` |
| 页表项 U/S 位 | MMU 查表 | `CPL=3` 时能不能访问这页 | `#PF` |
| `CR4.SMEP` / `SMAP` | CPU | 内核态不能执行用户页 / 不能读写用户页 | `#PF` |
| `CR0.WP` | CPU | 内核态也不能写只读页 | `#PF` |

用户态看到的都是 `SIGSEGV`，**架构上分不出 “没映射” 和 “映射了但不许碰”**——这正是保护该有的样子。想确认内核页确实在表里，得换个角度（4.3、4.4 给了两个观测点）。本机实测三个探针：

```text
$ gcc -O0 probe.c -o probe && ./probe
用户栈附近          : 0x7fff809c9828
mmap 默认落点       : 0x7fcb5251e000
mmap 到内核半区     : 失败 (errno=12 Cannot allocate memory)
读内核地址          : 信号 11，shell 报 139
```

- 用户栈永远贴着用户半区顶端往下长 —— 这条边界就是 `TASK_SIZE`；
- 往内核半区 `mmap(MAP_FIXED)` 直接 `ENOMEM`（地址超过 `TASK_SIZE`，内核连 “建映射” 都不给）；
- 直接解引用内核地址是 `SIGSEGV`（而且 `maps` 里根本不会有这一行）。

### 4.2 为什么必须映射：CPU 没有 “进程” 这个概念

MMU 只认当前 `CR3` 指向的那张表，不知道 “现在是哪个进程”。而内核替进程干活时，**用的就是这张表**：

1. **陷入内核不换 `CR3`。** x86-64 的 `syscall` / 中断 / 异常只改 `CPL`、换栈，页表不动；跳进去的第一条内核指令取指就用当前 `CR3` 翻译。内核不在表里，第一条指令就 `#PF`。
2. **内核要同时看见两边。** `read(fd, buf, n)` 里，内核代码在 `0xffff...` 半区、要写的 `buf` 在用户半区，一张表里两边都在，才能一句 `copy_from_user` 完成。
3. **内核态现场挂在高半区。** 每个线程的内核栈、`thread_info`、`current`（x86 从栈指针 / GS 反推）都在高半区，本来就是这个进程地址空间的一部分。

代价对比：

| 设计 | 每次 syscall / 中断 | 访问用户内存 | 备注 |
| --- | --- | --- | --- |
| 内核映射在同一张表（默认） | 0 次切表、0 次 TLB 失效 | 直接解引用 | 内核页表在所有进程间**共享** |
| 入口切到独立内核页表 | 写 `CR3` + TLB 失效（PCID 可缓解） | 用户映射要镜像进内核表 | KPTI 走这条 |

“共享”是设计的关键：所有进程 `PGD` 的高 256 项（index 256–511）指向同一批内核页表（`init_top_pgt`），所以 “每个进程都映射 128 TiB 内核空间” 几乎不占内存，只多几个表项。x86-64 因此敢把地址空间对半分；32 位时代不敢，才有 3G/1G 拆分和用户内存不够用的历史（见 [32 位 Linux 的 3G/1G 地址空间](/posts/linux-32bit-1g-kernel-space/)）。顺带记住：4 级页表下 `0x0000_7fff_ffff_ffff` 以上、`0xffff_8000_0000_0000` 以下中间那片是**非规范地址**，访问它连翻译都不做，直接 `#GP`。

### 4.3 真有人把内核从地址空间里撤掉：KPTI

Meltdown 之后 Linux 加了 KPTI（Kernel Page Table Isolation，`CONFIG_PAGE_TABLE_ISOLATION`）：用户页表里只留极小一块 `cpu_entry_area`（固定地址 `0xffff_fe00_0000_0000`，装 trampoline、per-CPU entry stack、GDT/IDT/TSS），入口先切 `CR3` 再进内核。这就回答了最初的问题：**可以不让应用“看到”，代价是每次进出内核都要切表**（PCID 只能减小 TLB 失效，不能消除 `CR3` 写），系统调用密集型负载会明显变慢。

注意它仍然必须在用户页表里留一小块——连 “换页表” 的那几条指令都得有地方放。所以 “彻底不让应用看到内核” 工程上做不到，只能做到 “只留一条门缝”。

同类设计不止一个：

| 平台 / 方案 | 做法 | 代价 |
| --- | --- | --- |
| x86-64 + KPTI | 双页表，入口切 `CR3` | syscall / 中断变慢 |
| ARM64 | 硬件分好 `TTBR0`（用户）/ `TTBR1`（内核），内核常驻 `TTBR1` | 内核态必须有映射，省不掉 |
| 32 位 x86 的 4G/4G split 补丁（历史） | 内核独立地址空间，进出刷 TLB | 性能太差，被 x86-64 高半区方案取代 |
| 微内核 | 内核在独立地址空间，靠 IPC 通信 | 每次通信都要切表 / 拷贝 |

### 4.4 反方向的两个观测点

**vDSO / vsyscall：内核故意映射给用户的一页。** 同一套机制，权限位反着设，语义就从 “禁止” 变成 “共享”。`clock_gettime` 之所以不用进内核，就是因为内核把一页代码（vDSO，在用户半区）和一小段 vsyscall 页（`0xffff_ffff_ff60_0000`，**在内核半区**）映射了进来：

```text
$ grep ffff /proc/self/maps
ffffffffff600000-ffffffffff601000 --xp 00000000 00:00 0                  [vsyscall]
```

这一行说明两件事：地址空间里 “在不在” 和 “能不能用” 确实是两个开关；而 `--xp`（没有 `r`、没有 `w`）这种权限组合，只有映射机制能表达。

**从内核侧确认。** 非 root 看 `/proc/kallsyms` 里 `_stext` 是 `0000000000000000`（`kptr_restrict`），root 能看到 `0xffffffff8...`；`/sys/kernel/debug/x86/pti_enabled`（需 root）直接告诉你有没有开 KPTI；`/sys/devices/system/cpu/vulnerabilities/meltdown` 则说明机器需不需要它。本机是 `Not affected`，PTI 不必开，所以内核半区是完整映射的。

**一句话：映射进地址空间买的是 “零成本的模式切换”，不是 “安全”；安全由页表项的权限位负责。** 想让内核从地址空间消失当然可以，那就是 KPTI，代价付在每次系统调用的入口。

> MMU、页表项、TLB 和 CR3 之间具体怎么分工（包括 `pgd` 是虚拟地址而 CR3 是物理地址、一次缺页的完整路径、TLB 覆盖范围实测），见 [页表在 RAM 里，MMU 只负责走](/posts/mmu-page-table-linux/)。

### 关键代码 / 命令

三个探针可以用一个小程序一次跑完（子进程负责去碰内核地址，免得把父进程打死）：

```c
#define _GNU_SOURCE
#include <stdio.h>
#include <errno.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/wait.h>

#define KADDR 0xffff800000000000UL

int main(void) {
  int local;
  printf("用户栈附近          : %p\n", (void *)&local);
  printf("mmap 默认落点       : %p\n",
         mmap(NULL, 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));

  errno = 0;
  void *hi = mmap((void *)KADDR, 4096, PROT_READ | PROT_WRITE,
                  MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
  printf("mmap 到内核半区     : %s (errno=%d %s)\n",
         hi == MAP_FAILED ? "失败" : "成功", errno, strerror(errno));

  fflush(stdout);
  if (fork() == 0) { volatile char c = *(volatile char *)KADDR; (void)c; _exit(0); }
  int st; waitpid(-1, &st, 0);
  if (WIFSIGNALED(st))
    printf("读内核地址          : 信号 %d，shell 报 %d\n", WTERMSIG(st), 128 + WTERMSIG(st));
  return 0;
}
```

配套的几条只读命令：

```bash
grep ffff /proc/self/maps                                  # 只会有 [vsyscall] 那一行
cat /sys/devices/system/cpu/vulnerabilities/meltdown       # 要不要 KPTI
sudo cat /sys/kernel/debug/x86/pti_enabled                 # KPTI 实际开没开
sudo grep -E " _stext$" /proc/kallsyms                     # 内核代码的真实地址
```

## 5. 一切内存功能底层都是 mmap

讲义列的清单：

- **内存分配**：进程内的分配器向操作系统要大块内存，切小了给 `malloc`。`sbrk`/`brk` 被保留，但操作系统内部用 mmap 实现。
- **Memory-mapped I/O**：如 `/dev/gpiomem`，读写几个地址就等于操作硬件寄存器。
- **进程间共享内存**：`shm_open()` 返回一个文件，再用 mmap 映射，两个进程映射同一个文件就共享了物理页。
- **Just-in-time 生成代码**：先 `mmap` 出可写内存，写入机器码，再 `mprotect` 成 `PROT_READ | PROT_EXEC` 执行。W^X 策略下必须分两步，不能同时可写可执行。

这就是“机制与策略分离”的样子：内核只提供“改变这段虚拟地址到物理内存的映射”这一种机制，分配器、共享内存、JIT 都是在这个机制上长出来的策略。

## 6. 入侵地址空间：从金手指到调试器

既然地址空间只是内存加上一张映射表，那“访问别的进程的地址空间”就不是魔法。

卡带机时代的金手指（Game Genie）本质是一次映射：

```c
mmap(NULL, rom_size, PROT_READ | PROT_EXEC, MAP_PRIVATE, rom_fd, 0);
```

插卡就是 mmap，然后在 ROM 里预先放一张 LUT 做代码替换。今天对应的“合法入侵”是 Debug Registers 和 Intel Processor Trace。

软件层面更直接：进入游戏时 EXP = 4,950，打一个怪变成 5,100，扫描内存找出唯一符合的 `int *p`，改成 1,000,000，再打一个小怪就满级。Game Wizard 32、Cheat Engine、金山游侠都是这个原理——它们用的正是操作系统给调试器准备的那套机制（`ptrace`、`/proc/[pid]/mem`、`process_vm_writev`）。

这个办法对某些游戏不生效，因为状态不放在固定地址的可写内存里：

```c
state_new = new State(state);
state_new.update(exp);
state = state_new;
```

每次更新都换一份新对象，扫描一个旧地址没有意义。要对付它就得知道程序的语义，本质上是为某个游戏写一个定制的 gdb 脚本——“变速齿轮”patch 所有和时间相关的系统调用（`sleep`、`alarm`）也是同一类做法。

## 自测

1. `struct proc` 里的 `mem` 和真实进程的地址空间是什么关系？`volatile` 在指针那段代码里为什么必要？
   <details><summary>答案</summary>

   `mem` 是地址空间的原型：一份连续的字节数组，代码、数据、堆、栈都在里面，CPU 只认 `mem` 加偏移。真实进程的地址空间是同一概念的虚拟化实现——每个进程一张独立的映射表，MMU 负责翻译。`volatile` 必要是因为 `*ptr;` 这条 load 没有可观察结果，编译器会把它优化掉；加上 `volatile` 才保证真的去访问那个地址（可能触发缺页或 SIGSEGV），观察到现象。

   </details>

2. `execve` 之后，`argv` 字符串存在哪里？由谁规定？
   <details><summary>答案</summary>

   存在进程的初始栈上。System V ABI 的 “Process Initialization”（3.4 节）规定初始 CPU 状态和栈布局：栈顶放 `argc`、`argv` 指针数组、`envp` 指针数组、`auxv`，字符串本身也在栈上。ELF 的 `PT_LOAD` 段只负责代码和已初始化数据，`argv` 是加载器在栈上现搭的。

   </details>

3. 为什么 `mmap` 申请 1 GiB 内存可以瞬间返回？什么时候才真正占用物理内存？
   <details><summary>答案</summary>

   因为 `mmap` 只建立虚拟地址到“还没有物理页”的映射，不分配物理内存。首次读写某个页时触发缺页异常，内核此时才分配物理页（匿名映射给零页）。所以 `mmap` 的耗时与 `length` 基本无关，实际占用取决于访问了多少页。

   </details>

4. `shm_open` + `mmap` 为什么能实现进程间共享内存？`mprotect` 在这里起什么作用？
   <details><summary>答案</summary>

   `shm_open` 返回一个文件描述符，两个进程各自 `mmap` 同一个文件（同一个 offset、同样长度），内核让两者的虚拟页映射到同一批物理页，一方的写立刻对另一方可见。`mprotect` 用来调权限：共享内存常设成 `PROT_READ | PROT_WRITE`，JIT 场景则是先可写、写入代码后改成可读可执行。

   </details>

5. 为什么用“扫描内存找数值”的金手指对 `state = new State(state)` 这种写法失效？
   <details><summary>答案</summary>

   因为每次更新都构造新对象，数值所在的地址一直在变，按“某个地址上的值”扫描找不到稳定目标。要修改它必须理解程序语义（哪个字段是 EXP、更新路径是什么），也就是写针对性的调试脚本而不是盲扫。

   </details>

6. 内核地址用户态访问不到，那为什么不把它从每个进程的页表里删掉？
   <details><summary>答案</summary>

   因为“有没有映射”和“能不能访问”是两个开关：删掉映射省下的只是几个共享的表项，代价却是内核运行时要换页表。`syscall`/中断进入内核不切 `CR3`，内核指令要用当前这张表取指，内核还要在同一张表里同时够到用户 `buf` 和内核代码，每个线程的内核栈/`current` 也在高半区。真正“删掉”的方案是 KPTI，它仍然要在用户页表里留 `cpu_entry_area` 那一小块，并为此付出每次进出内核切 `CR3` 的开销。

   </details>

## 与实验 / 前后讲的关系

- 05 讲说 `fork` 复制状态机，本讲把被复制的那份“内存”展开成地址空间；07 讲接着处理进程里另外那些不属于内存的状态（打开的文件）。
- 第 4 节（内核为什么常驻高半区）是理解 07 讲 “execve 不换地址空间的上半部分”、以及 lab 里为什么内核代码能直接用用户指针的前提；`/proc/[pid]/maps` 只描述用户侧，内核映射不在其中。
- 与 lab：M1 需要理解 `execve` 后进程的初始内存布局（`PT_LOAD`、栈上的 `argv`）才能正确加载程序；`mmap` 也是后续 M 系列里实现大块内存分配和共享的基础。
- 05 讲的 `fork` 复制的是地址空间的语义快照（写时复制），本讲的 `mmap` 则是改变这张映射表的唯一入口——两者共同构成“进程的封闭世界”。
- 讲义推荐 OSTEP 第 12 章 Dialogue、第 13 章 Address Spaces、第 14 章 Memory API。