# 09 · C 标准库和实现

**一句话：** C 程序在系统调用之上能长成整个应用世界，全靠 libc 这层把 ABI、ISA 和对象封装起来的可移植抽象。

> 视频：[09 - C 标准库原理](https://www.bilibili.com/video/BV1GHXCBkEZf/)
> 讲义：[lect9.md](https://jyywiki.cn/OS/2026/lect9.md)
> 专栏：[jyy 操作系统原理 2026](/learning/jyy-os/)

## TL;DR

- 用 06/07 讲的三类 API（进程、内存、对象）就已经能构建应用生态；C → C++/Python → Java/Node.js 这条分层链的底座是 libc。
- C 的“完全体”还包括跨语言边界的能力：与汇编实现的函数按 ABI 链接（FFI）、inline assembly。
- 标准化的力量：ISO C 稳定、不担心升级破坏实现、移植性世界最佳；POSIX C 是它的子集（`unistd.h` 等），几乎所有“能用”的操作系统都提供一定兼容。
- 学 libc 不要读 glibc：历史包袱重、优化多，新手体验极差。改用 musl，用 `-g3 -O1` 编译出 `musl-gcc` 就能单步调试。
- freestanding 部分不依赖操作系统：`stddef.h`、`limits.h`、`stdint.h`、`float.h`、`inttypes.h` 定义平台常数，`stdarg.h` 处理变参，`string.h`/`stdlib.h`/`math.h` 是“随手可以实现”的函数。
- `setjmp`/`longjmp` 是栈上的“标记”加长跳转；`FILE *` 背后是一个文件描述符；程序真正从 `_start` 开始，最终把控制权交给 `__libc_start_main`。

## 1. C 的完全体：FFI 与 inline assembly

SimpleC 复习过指针、数组、结构体、函数调用——这些都是内存和寄存器的直接操作。但那不是 C 的全部：C 还能跨越语言边界。

- C 可以和汇编实现的函数**链接**（ABI）；
- C 可以使用 inline assembly。

一个没有 libc 也能跑的 `_start`：

```c
void _start() {
  __asm__("mov $60, %eax\n"   // syscall: exit
          "xor %edi, %edi\n"  // status: 0
          "syscall");
}
```

`_start` 是 ELF 入口，不走 `main`，所以这段代码用 `gcc -nostdlib` 就能编译链接。GCC 的扩展汇编语法是 `Instructions : Outputs : Inputs : Clobbers : GotoLabels`，讲义的评价是“一个设计得很糟的嵌入式 DSL”“地球人绝对写不对”：

```c
int a = 7, b = 5, result;
__asm__ ("leal (%1,%1,4), %0"   // result = a*5
         : "=r" (result)         // output operand
         : "r" (a));             // input operand
printf("%d * %d = %d\n", a, b, result);
```

这段的意图是让 `result = a * 5`，但 `b` 根本没参与，打印出来的 `5` 是变量本身的值——正是这类错误说明为什么 inline asm 难写。

## 2. 为什么是 libc：分层与标准化

讲义给了一条“在抽象层上累积抽象层”的时间线：1950s 只有汇编；1960s 高级语言开始普及（C、Pascal、结构化程序设计、UNIX）；1970s 用汇编编程等于行为艺术；2010s C 语言成了“古法编程”（虽然还挺好用），Python/Java/JavaScript 上位；2026 年用高级语言编程也快成行为艺术——自然语言就是编程语言。

C 能当底座，靠的是标准化：

- **ISO C**：稳定可靠，不用担心升级版本破坏实现，移植性世界最佳；
- **POSIX C**：ISO C 的子集加扩展（`unistd.h` 等），几乎所有“能用”的操作系统都提供一定兼容性。

学实现时不建议直接读 glibc：代码有沉重历史包袱，还有大量针对“理解原理”构成阻碍的优化。讲义的原则是“总有办法的”——换一个更适合学习的实现：**musl**。用 `-g3 -O1` 编出 `musl-gcc`，就能拿它编译“小程序”，从汇编指令一路看到系统调用。

### 关键代码 / 命令

```c
#include <stdlib.h>

void qsort(void *base, size_t nmemb, size_t size,
           int (*compar)(const void *, const void *));
```

`qsort` 的类型签名就是“高级汇编语言”的样子：不知道元素类型，只能按 `size` 逐字节搬，靠函数指针比较。`rand`、`atoi`、`qsort` 这些都被讲义归为“课后习题”。

## 3. freestanding：不依赖操作系统的部分

C 代码是直接翻译成指令在机器上执行的。有些标准库功能必须依赖操作系统（`putchar`、`exit`），另一部分完全不需要——即 [freestanding](https://en.cppreference.com/w/cpp/freestanding) 环境。

| 头文件 | 内容 |
| --- | --- |
| `stddef.h`、`float.h`、`limits.h`、`inttypes.h`、`stdint.h` | 机器/平台相关的常数和定义，你所有“不知道”的定义都在里面 |
| `stdarg.h` | 变参的语义与 ABI 相关参数解析，因为寄存器传参，实现相当复杂 |
| `string.h` | `memcpy`、`memmove`、`strcpy` 等字符串/数组操作 |
| `stdlib.h` | `rand`、`atoi`、`qsort` 等常用功能 |
| `math.h` | 浮点函数 |

`stddef.h` 里有个有趣的 `offsetof(T, m)`：给结构体类型和成员名，算出成员偏移。它必须靠编译器内建实现，因为标准 C 没有办法在不产生对象的情况下取成员地址。`inttypes.h` 里的 `PRIdPTR`、`PRIuPTR` 则是给 `printf` 用的格式串宏，`gcc -E` 之后能看到它们展开成 `"ld"`、`"lu"` 之类。

`math.h` 里那个经典问题：什么数满足 `!(a > a || a < a || a == a)`？答案是 NaN——它与任何数（包括自己）的比较都为假。

## 4. setjmp / longjmp：栈上的标记

回到 SimpleC 的模拟器（形式语义），执行循环就是取指、执行：

```text
pc = stack[-1].PC
stack[-1].PC.next()
inst[pc].execute()
```

`setjmp`/`longjmp` 在这个模型里特别清楚：`setjmp` 在栈上留一个标记，`longjmp` 把栈砍回标记处再跳回去。

```python
match inst[pc]:
    case "call setjmp":
        buf.depth = len(stack)
        buf.pc = stack[-1].PC
        stack[-1].retval = 0
    case "call longjmp":
        stack = stack[:buf.depth]
        stack[-1].PC = buf.pc
        stack[-1].retval = (x if x != 0 else 1)
    case _:
        inst[pc].execute()
```

两处细节直接来自 C 标准：`setjmp` 第一次返回 0，`longjmp` 之后 `setjmp` 再返回一次、值是 `longjmp` 的实参；如果实参是 0，就改成 1，以保证“返回 0”只表示首次返回。

## 5. stdio：文件描述符之上的封装

`stdio.h` 的 `FILE *` 背后其实是一个文件描述符——C 和 UNIX 的设计就是这样密不可分。用 gdb 可以直接看 `stdout` 的内部结构。stdio 封装了文件描述符上的系统调用：`fseek`、`fgetpos`、`ftell`、`feof` 等等。

`printf` 家族的核心是：

```c
int vfprintf(FILE *, const char *, va_list);
```

`printf`、`fprintf`、`sprintf`、`snprintf` 都只是把参数打包成 `va_list` 再调 `vfprintf`，讲义说“这些代码理应没有 code clones”——variadic 的展开只有一处实现。

### 进程管理与错误处理

| API | 行为 |
| --- | --- |
| `abort` | 给自己发送 SIGABRT，从而触发 core dump |
| `exit` | 正常退出，包含刷 stdio 缓冲区、跑 `atexit` 注册的 handler |
| `atexit` | 注册 exit handler，只在正常退出时被调用 |
| `system` | 启动一个 shell 执行命令 |
| `popen`/`pclose` | 通过管道通信 |

`popen` 的手册自己承认设计有缺陷：“Since a pipe is by definition unidirectional, the type argument may specify only reading or writing, *not both*”——所以返回的流天然是只读或只写的。

错误处理是 libc 里最日常的部分。所有 API 都可能失败：

```bash
$ gcc nonexist.c
gcc: error: nonexist.c: No such file or directory
```

系统调用在手册的 ERRORS 一节明确规定了返回的错误码，`errno` 存放它，`perror` 把 `errno` 翻译成那句反复出现的 “No such file or directory”。这句话不是巧合，你也可以用 `strerror` 山寨出同样效果；换个语言环境试试 `LANGUAGE=zh_CN ls nonexist`。

## 6. 进程运行环境与 C runtime

环境变量通过 `envp` 影响程序行为，UNIX 用“环境变量 + 子进程默认继承”实现：

```c
int main(int argc, char *argv[], char *envp[]);
```

`man 7 environ` 里有全局变量 `environ`。它由谁赋值？`environ` 是一个变量（符号），但进程初始化时的 `envp` 因为 ASLR 并不知道在栈上哪个位置，所以只能是 libc 干的——验证方法是设一个 watch point。布局依据仍是 System V ABI 的 “Initial Process Stack”。

程序终究是从 `_start` 开始运行的，这也是 libc 的一部分：二进制文件会链接 `crt1.o`（C runtime），由它把控制权交给 `__libc_start_main`，之后才调 `main`；除此之外还会看到 `crtbegin.o`、`crtend.o`、`crtn.o`。所以“从第一条指令开始调试 musl libc”是可行的——好消息是 `crt1.o` 做的事情不多。

## 自测

1. `_start` 和 `main` 是什么关系？为什么 `crt1.o` 是必需的？
   <details><summary>答案</summary>

   `_start` 是 ELF 入口，内核执行程序时先到这里；`main` 只是普通函数。`crt1.o` 提供的 `_start` 负责从栈上取 `argc`、`argv`、`envp`，初始化 libc（包括设置 `environ`），再调用 `__libc_start_main`，最后才调 `main`，返回时调用 `exit`。没有它就得自己写 `_start` 和退出逻辑。

   </details>

2. 为什么讲义建议读 musl 而不是 glibc？
   <details><summary>答案</summary>

   glibc 有很重的历史包袱和大量优化，代码路径绕，新手读起来极差；musl 实现简洁、贴近原理，用 `-g3 -O1` 编译后单步调试能清楚看到从指令到系统调用的全过程。理解原理用 musl，实际部署仍可用 glibc。

   </details>

3. `setjmp` 为什么既可能返回 0 又可能返回非 0？`longjmp(buf, 0)` 会怎样？
   <details><summary>答案</summary>

   `setjmp` 保存栈位置和 PC 后首次返回 0；之后 `longjmp(buf, x)` 恢复栈和 PC，使 `setjmp` 再次返回，值是 `x`。为了区分“首次返回”，标准规定 `longjmp` 传 0 时改成返回 1，所以 `longjmp(buf, 0)` 让 `setjmp` 返回 1。

   </details>

4. `printf` 和 `vfprintf` 是什么关系？为什么标准库要这么分层？
   <details><summary>答案</summary>

   `printf(fmt, ...)` 把可变参数打包成 `va_list`，调用 `vfprintf(stdout, fmt, ap)`；`fprintf`、`sprintf`、`snprintf` 同理。这样格式化逻辑只实现一次（避免 code clone），变参的能力被收敛到一个入口，其他函数只是不同的输出目标和参数来源。

   </details>

5. `errno` 和返回值是什么关系？为什么 `perror` 能打印出对应的错误说明？
   <details><summary>答案</summary>

   系统调用和库函数失败时通常返回 −1（或 NULL 等特殊值）并设置全局的 `errno` 为手册 ERRORS 一节列出的某个宏（如 `ENOENT`）。`perror` 读当前 `errno`，用 `strerror` 把它翻译成字符串（受 `LC_MESSAGES`/`LANGUAGE` 影响）。注意 `errno` 在成功调用后不保证被清零。

   </details>

## 与实验 / 前后讲的关系

- 07 讲用 `open`/`read`/`write` 直接访问对象，本讲把同一批系统调用包进 `FILE *` 和 `printf`——抽象层累加的具体样子。
- 10 讲接着做工程化的事：编译自己的 musl、读 DWARF 调试信息、单步调 `printf`/`setjmp`/`gettimeofday`，最后讨论 `malloc` 的实现。
- 与 lab：M4 要处理 libc 与系统调用的边界（`crt1.o`、`_start`、`__libc_start_main`、`errno` 语义），本讲的 freestanding 头文件和 runtime 启动流程是直接前提。
- 讲义阅读材料：在 AI 的帮助下调试 musl libc 中你感兴趣的函数。