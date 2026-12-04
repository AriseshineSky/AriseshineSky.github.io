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

## 4. 一切内存功能底层都是 mmap

讲义列的清单：

- **内存分配**：进程内的分配器向操作系统要大块内存，切小了给 `malloc`。`sbrk`/`brk` 被保留，但操作系统内部用 mmap 实现。
- **Memory-mapped I/O**：如 `/dev/gpiomem`，读写几个地址就等于操作硬件寄存器。
- **进程间共享内存**：`shm_open()` 返回一个文件，再用 mmap 映射，两个进程映射同一个文件就共享了物理页。
- **Just-in-time 生成代码**：先 `mmap` 出可写内存，写入机器码，再 `mprotect` 成 `PROT_READ | PROT_EXEC` 执行。W^X 策略下必须分两步，不能同时可写可执行。

这就是“机制与策略分离”的样子：内核只提供“改变这段虚拟地址到物理内存的映射”这一种机制，分配器、共享内存、JIT 都是在这个机制上长出来的策略。

## 5. 入侵地址空间：从金手指到调试器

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

## 与实验 / 前后讲的关系

- 05 讲说 `fork` 复制状态机，本讲把被复制的那份“内存”展开成地址空间；07 讲接着处理进程里另外那些不属于内存的状态（打开的文件）。
- 与 lab：M1 需要理解 `execve` 后进程的初始内存布局（`PT_LOAD`、栈上的 `argv`）才能正确加载程序；`mmap` 也是后续 M 系列里实现大块内存分配和共享的基础。
- 05 讲的 `fork` 复制的是地址空间的语义快照（写时复制），本讲的 `mmap` 则是改变这张映射表的唯一入口——两者共同构成“进程的封闭世界”。
- 讲义推荐 OSTEP 第 12 章 Dialogue、第 13 章 Address Spaces、第 14 章 Memory API。