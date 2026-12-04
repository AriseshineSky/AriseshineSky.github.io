# 11 · 可执行文件：链接和加载

**一句话：** 可执行文件只是“进程初始状态的描述”，链接把描述拼起来，加载把它变成地址空间。

> 视频：[11 - 链接和加载](https://www.bilibili.com/video/BV1CoDzB5Eey/)
> 讲义：[lect11.md](https://jyywiki.cn/OS/2026/lect11.md)
> 专栏：[jyy 操作系统原理 2026](/learning/jyy-os/)

## TL;DR

- 可执行文件是三重身份：操作系统里的一个文件对象、一个字节序列、一个描述进程初始内存布局的数据结构。第三重身份才是这门课关心的。
- `a.out` 的 `struct exec` 只有七八个字段，连 `.text` 的 offset 都没有（位置是平台/ABI 相关的常数），不支持动态链接、调试信息、内存对齐、thread-local，所以才有 ELF。
- ELF 为机器效率设计：大量 bitfield、offset、交叉引用，人不友好但紧凑。讲义的做法是造一个 FLE（Funny Little Executable），用人类可读的格式描述同样的信息，再写一个 loader 去加载它。
- 加载器就在内核里，`execve` 解析 path，`binfmt_elf.c` 把所有 `PT_LOAD` 映射进地址空间，再按 System V ABI 3.4 摆好 Initial Process Stack；`#!` 由 `binfmt_script.c` 处理，Linux 把 `B C` 当成一个参数。
- 动态链接的关键是“先有鸡还是先有蛋”：第一条指令不是程序的 `_start`，而是 ELF 的 `INTERP` 段里写死的 `ld-linux.so`。代码共享靠 PLT/GOT 的两级跳转，数据要多付一层间接访问。

## 1. 从 a.out 到 ELF

学操作系统之前，可执行文件是“双击能弹出窗口的东西”；学完之后它至少是三样东西：文件系统里的一个对象、一个可以当字符串编辑的字节序列、一个描述了进程初始内存布局的数据结构。最后这个视角是本节的全部。

UNIX 的 `a.out`（assembler output）可以短到一眼看完：

```c
struct exec {
  uint32_t a_midmag;   // Machine ID & Magic
  uint32_t a_text;     // Text segment size
  uint32_t a_data;     // Data segment size
  uint32_t a_bss;      // BSS segment size
  uint32_t a_syms;     // Symbol table size
  uint32_t a_entry;    // Entry point
  uint32_t a_trsize;   // Text reloc table size
  uint32_t a_drsize;   // Data reloc table size
};
```

它是人造物，复杂的东西都是从简单演变过来的：这份结构甚至没有 offset 字段，`.text` 放在哪里是平台/ABI 约定的常数。没有动态链接、没有调试信息、没有内存对齐、没有 thread-local，所以今天的系统用 ELF。

ELF 的问题在另一个方向：它是为机器效率设计的，高效、紧凑，代价是大量 bitfield、offset、交叉引用。人类偏好“信息立即可见”的平坦结构。讲义把这件事拆成两步：

1. 把 ELF 转成一个容易阅读的格式；
2. 实现一个加载器去加载它。

这就是 FLE（Funny Little Executable）：自行设计的、能实现静态链接和加载的二进制格式，外加相应的编译器、链接器（复用 gcc/ld）和加载器。FLE 文件直接把一段可读、可写、可执行的位置无关代码连同数据映射到内存并跳转执行。2.0 版本甚至考虑用 Markdown 作载体——人类可读绝对优先：

```text
ELF [class=64 endian=le osabi=sysv machine=x86_64 type=ET_DYN pie=true entry=_start]
  PT_LOAD [flags=R|X align=0x1000]
    .text [type=PROGBITS flags=A|X align=16]
_start: 48 c7 c0 01 00 00 00   # mov rax,1 ; sys_write
        48 c7 c7 01 00 00 00   # mov rdi,1 ; fd=1
        48 8d 35 {pcrel32: msg -. - 4}
        48 c7 c2 {u32: msg_end - msg}
        0f 05                  # syscall
```

这段的价值不在格式本身，而在它逼你回答：链接器到底要做什么？加载器到底要做什么？答案是——只需要“代码、符号、重定位”三件事。

## 2. 内核里的加载器：execve 与 shebang

加载器不是魔法，是内核实现的一部分。`execve(path, argv, envp)` 负责解析 path、完成加载，代码在 `fs/binfmt_elf.c` 里，上课讲过的概念几乎都能在那儿搜到：Initial Process Stack（`argc`、`argv`、`envp`）、Auxiliary Vector（auxv）、关键字 `PT_LOAD`。有代码的地方就有 bug，比如 CVE-2024-46826。

`#!` 是 UNIX 对注释的妙用（也可能是滥用）：`execve` 一个以 `#!` 开头的脚本文件时，内核改用第一行里的解释器来执行。规则是

```text
Path("S").read_text() == "#!A B C"
S x y  →  execve("A", ["A", "B C", "S", "x", "y"], envp)
```

注意 `"B C"` 是一个参数，脚本路径 `S` 是第二个参数。这个细节 POSIX 没规定，macOS（BSD）会把 `B C` 拆成两个参数。Linux 的实现是 `binfmt_script.c`，先检查前两个字节是不是 `#!`：

```c
/* Not ours to exec if we don't start with "#!". */
if ((bprm->buf[0] != '#') || (bprm->buf[1] != '!'))
  return -ENOEXEC;
```

## 3. 动态链接：为什么需要、怎么做到

静态链接的世界里，运行库是复制进每个程序的。为每个游戏复制一份 `d3dx9_xxx.dll` 显然不是好主意。动态链接把“运行库和应用代码”拆开：整个系统只有一份 glibc 副本，可以独立升级（于是有了 Dependency Hell），也可以做大型项目的分解（`libjvm.so`、`libart.so`）。

Linux 上可以直接观察共享。讲义的例子是造一个巨大的 `bloat()`，编进 `libbloat.so`，再创建 1000 个进程动态链接并调用它。如果每个进程都有一份副本，内存占用会到 10GB；实际不会。顺便还能看到 ASLR 的效果，以及“动态链接库是位置无关代码（Position Independent Code）”。`/proc/[pid]/fd` 和 `lsof libbloat.so` 能看到所有进程打开/映射的文件。

“先有鸡还是先有蛋”在这里非常具体：静态链接时 `_start` 在 `crt1.o` 里；libc 动态链接时 `_start` 和 `__libc_start_main` 在哪？答案是 `crt1.o` 仍然是静态链接的（程序必须有 `_start`），而动态链接 a.out 的第一条指令不是程序的 `_start`，是 `ld-linux.so` 的入口——它“写死”在 ELF 的 `INTERP`（interpreter）段里。用 gdb 的 `info proc mappings` 或 `pmap` 可以验证；glibc 是靠 `ld-linux.so` 调 `mmap` 系统调用把库映射进来的。

`ld.so` 手册（`man 8 ld.so`）是一座金矿：`LD_LIBRARY_PATH`（类似 `PATH`）、`LD_DEBUG=libs ls`、`ldd /bin/ls`、`LD_BIND_NOW=1`（调试用）、`LD_SHOW_AUXV=1 ls`（里面有 `AT_SYSINFO_EHDR`）。`LD_PRELOAD` 是 hook 机制：谁先被加载并首次满足未定义符号，谁就生效。所以在任何库之前 load 一个 `.so`，就能覆盖任何符号。讲义的 demo 是“变速齿轮”——覆盖与时间相关的函数（`gettimeofday`、`usleep`、`alarm`），记录启动时刻并维护 10 倍速的虚拟时间；同样的手法可以劫持 `rand()`、给 `malloc`/`free` 加非侵入式 trace。

真正实现动态链接要面对“跳转指令的地址必须链接时确定”这个约束：

```text
aarch64 bl: 26 位立即数，±128M
x86-64  call: 32 位立即数，±2GB
```

解法是 Lampson 那句“所有问题都可以加一层间接”：同一个二进制里就直接跳；跨二进制就跳进一小段 trampoline（PLT），PLT 查表 `call *TABLE[printf]`，这张表就是 GOT（Global Offset Table），需要重定位，和静态链接类似。

数据不能像代码一样两级跳转：

```c
extern int x;
x = 1;   // 同一个 .so:       mov $1, x(%rip)
         // 另一个 .so:       mov GOT[x], %rdi; mov $1, (%rdi)
```

所以 `-fPIC` 默认给所有 extern 数据加一层间接访问；同库内想省掉这层，用 `__attribute__((visibility("hidden")))` 告诉编译器。

## 自测

1. 为什么说“可执行文件是进程初始状态的描述”？
   <details><summary>答案</summary>

   内核执行 `execve` 时并不“运行”这个文件，而是读它的结构：把每个 `PT_LOAD` 段映射到指定地址、按段的 flags 设置权限、把 `PT_GNU_STACK`/`PT_TLS` 处理好，最后把 `argc`/`argv`/`envp`/auxv 摆到栈上、把 PC 设成 ELF entry（有 INTERP 时是 interp 的 entry）。文件里的字节只是这张“内存布局说明书”的内容。

   </details>

2. `a.out` 为什么没有 `.text` 的 offset 字段，而 ELF 必须有？
   <details><summary>答案</summary>

   `a.out` 的布局由平台/ABI 固定：`a_text`/`a_data`/`a_bss` 按约定顺序连续放置，段起始地址是常数。ELF 要支持多种体系结构、多种段类型、任意对齐和动态链接，段可以出现在文件的任意位置，所以每个 program header 都必须自带 `p_offset`、`p_vaddr`、`p_filesz`、`p_memsz`、`p_align`。

   </details>

3. 动态链接的程序，第一条执行的指令属于谁？
   <details><summary>答案</summary>

   属于动态链接器 `ld-linux.so`。ELF 的 `INTERP` 段里写死了它的路径，内核加载 a.out 时把这个解释器也映射进来，并把 PC 设成它的 entry。`ld-linux.so` 完成重定位、初始化，再把控制权交给程序的 `_start`（来自静态链接的 `crt1.o`）。

   </details>

4. `LD_PRELOAD` 为什么能覆盖 `printf`？
   <details><summary>答案</summary>

   符号解析是“首次满足即生效”。`LD_PRELOAD` 指定的 `.so` 会在其它库之前被加载进符号查找顺序，于是 `printf` 的未定义符号第一次就被它满足，后面 libc 里的定义不再被采用。所以能用来替换时间函数做“变速齿轮”，也能劫持 `rand()`、记录 `malloc` 调用。

   </details>

5. 为什么 `extern` 数据比 `extern` 函数多一层开销？
   <details><summary>答案</summary>

   函数调用可以用 PLT 做 trampoline，跳转目标延迟到运行时查 GOT，指令本身仍是直接的 `call`。数据访问是 `mov` 的一部分，没有“跳两次”的位置，所以 `-fPIC` 只能把“地址”放进 GOT，先生成 `mov GOT[x], %rdi` 再 `mov $1, (%rdi)`，多一次访存。用 hidden visibility 可以让编译器知道符号不会跨库，从而退回 RIP 相对寻址。

   </details>

## 与实验 / 前后讲的关系

- 09、10 讲从 libc 侧拆程序：`_start`、`crt1.o`、musl。本讲从文件格式侧拆同一个东西，两讲在 `crt1.o` 与 `_start` 处接上。
- 05 讲的 `execve`、06 讲的 `mmap`/`mprotect` 是本讲加载器的两个原语：加载就是一组 `mmap` 加一次栈的布置。
- 07 讲的文件描述符解释了 `/proc/[pid]/fd` 和 `lsof` 为什么能看到库文件。
- 与 lab：M4 直接建立在这套机制上——`klib`、`crt1.o`、链接脚本、以及把 `argv`/`envp` 从初始栈上取出来的代码，都是本节内容的动手版。
- 12 讲接着问：内核加载的第一个进程从哪来？答案在 initramfs。