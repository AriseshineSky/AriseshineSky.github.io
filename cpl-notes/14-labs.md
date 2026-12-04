# 14 · 实验课：工具链、调试与工程化

**一句话：** 把“能写出一段 C”变成“能编译、能调试、能交给 OJ 判对”，靠的是一套可重复的命令和习惯。

> 视频：[实验 1 · IDE 安装 + OJ 环境介绍](https://www.bilibili.com/video/BV1xJpX6SEN5/) ｜ [实验 2 · 调试指南与技巧](https://www.bilibili.com/video/BV1NJpX6SEAj/) ｜ [实验 3 · AI 辅助编程初探](https://www.bilibili.com/video/BV11wxM6PE8u/) ｜ [实验 4 · 不定行输入](https://www.bilibili.com/video/BV1XmxT6CEPj/) ｜ [实验 5 · 复杂度分析](https://www.bilibili.com/video/BV1v9Wy6EEh5/) ｜ [实验 6 · OJ 题目讲解](https://www.bilibili.com/video/BV1PvWy6hEr3/) ｜ [实验 7 · 多文件项目基础](https://www.bilibili.com/video/BV14nyBzEEtW/) ｜ [实验 8 · ASan 与 UBSan 实用指南](https://www.bilibili.com/video/BV1kY1vziEsU/)
> 说明：本节按视频大纲与工具官方文档整理，非课程原文字稿；不涉及分数线、OJ 题目答案一类课程内部规则。
> 专栏：[CPL 2026 · C 语言程序设计基础](/learning/cpl/)

## TL;DR

- 实验环境只需 `build-essential`（含 `gcc`、`make`、`libc6-dev`）加 `gdb`；IDE 只是编辑器与调试器前端，编译命令才是可复现的底稿。
- 编译期加 `-std=c17 -Wall -Wextra -g`，运行期再加 `-fsanitize=address,undefined`，大多数内存与未定义行为问题会在第一次运行就暴露。
- `scanf` 的返回值是成功转换的项数，读到输入结束返回 `EOF`；按行读用 `fgets`，不要用 `gets`。
- 复杂度看增长阶而不是秒数：`n = 10^5` 时 `O(n^2)` 约 `10^10` 次操作，必然超时；`clock()` 只测 CPU 时间。
- 多文件项目的最小闭环是“头文件声明 + `.c` 实现 + 一条链接命令”，Makefile/CMake 只是把这条命令参数化。

## 1. IDE 安装与 OJ 环境

CLion 与 VS Code 都能用。CLion 开箱集成 CMake 和 GDB，适合多文件项目；VS Code 轻，装 C/C++ 扩展后同样能补全和断点调试。两者都要求本机先有编译器，IDE 自带的 MinGW/MSVC 与 OJ 的 Linux GCC 行为不完全一致，初学阶段直接用 Linux 工具链最省事。

```bash
sudo apt install build-essential gdb
gcc --version          # 确认 gcc 可用，记下版本
gdb --version
code .                 # VS Code；或用 CLion 打开目录
```

第一个程序用命令行跑通，再交给 IDE：

```bash
cat > hello.c <<'EOF'
#include <stdio.h>
int main(void) {
  printf("hello, cpl\n");
  return 0;
}
EOF
gcc -std=c17 -Wall -Wextra -g hello.c -o hello
./hello
```

OJ 的闭环是“本地样例通过 → 提交源码 → 看判题结果”。本地尽量模拟判题机的输入输出：

```bash
printf '1 2\n' > in.txt
./hello < in.txt
./hello < in.txt > out.txt && diff out.txt expected.txt
```

提交时只贴源代码，不要贴 `#include` 之外的本地路径、`freopen` 或调试打印。OJ 通常以 `-O2` 编译，本地也应至少用 `-O2` 复测一遍。

## 2. 调试指南与技巧

先保证有调试信息：`gcc -g -O0`。`-O0` 让变量和行号与源码对应，`-O2` 下变量可能被优化掉，断点也会跳行。

```bash
gcc -g -O0 -Wall -Wextra bug.c -o bug
gdb ./bug
```

GDB 常用命令：

| 命令 | 作用 |
|---|---|
| `b main` / `b bug.c:12` | 在函数或行号下断点 |
| `r` | 运行到第一个断点 |
| `n` | 单步，不进入函数 |
| `s` | 单步，进入函数 |
| `p sum` / `p *p` / `p a[0]@5` | 打印变量、解引用、打印数组前 5 项 |
| `bt` | 打印调用栈，定位是谁调用了当前函数 |
| `watch sum` | 变量被改写时停下 |
| `c` / `q` | 继续 / 退出 |

段错误的定位顺序：`r` 让程序崩，`bt` 看崩溃栈，`frame 0` 切到最内层，`p` 检查指针是否为空或越界。若栈已经损坏，`bt` 可能不可信，改用 ASan 更快：

```bash
gcc -g -O0 -fsanitize=address,undefined bug.c -o bug_asan
./bug_asan
```

VS Code 的 `launch.json` 让 F5 直接调用 GDB，关键是 `program` 指向带 `-g` 的可执行文件：

```json
{
  "version": "0.2.0",
  "configurations": [{
    "name": "gcc 调试",
    "type": "cppdbg",
    "request": "launch",
    "program": "${fileDirname}/a.out",
    "args": [],
    "cwd": "${fileDirname}",
    "externalConsole": false,
    "MIMode": "gdb",
    "preLaunchTask": "gcc build"
  }]
}
```

`preLaunchTask` 对应 `tasks.json` 里的编译任务，或干脆先手动 `gcc -g`。调试时不要同时开 `-O2` 和 `-fsanitize` 去追优化后的变量，先把优化关掉。

## 3. AI 辅助编程初探

AI 适合做四件事：解释报错、给 API 的最小示例、把伪代码翻成 C、帮你列边界用例。不适合直接替你交作业，也不适合在你不理解代码时“让它跑通”。

提问要给足上下文：编译器与版本、完整报错、最小可复现代码、期望输入输出。比如“gcc 13，`-Wall` 报 `warning: implicit declaration of function 'strlen'`，代码如下……”。只贴一句“我的代码错了”通常得到泛泛的猜测。

任何 AI 输出都必须自己验证：编译、跑样例、跑边界、看警告。可以固定成一条命令：

```bash
gcc -std=c17 -Wall -Wextra -Werror -g main.c -o main && ./main < in.txt
```

代码可读性也要自己把关：变量名是否有意义、是否有多余的全局变量、是否把 `scanf` 写进了死循环。学术诚信的边界按课程与学校的规定执行；能确定的原则是：把 AI 当字典和陪练，不要当作者，引用或协作方式按课程要求说明。本课具体的 AIGC 政策以课程通知为准，这里不做推断。

## 4. 不定行输入

行数未知时，用返回值判断，而不是猜一个上限。`scanf` 返回成功赋值的项数；在第一项转换前就遇到输入结束，返回 `EOF`（通常是 `-1`）。

```c
int x, sum = 0;
while (scanf("%d", &x) == 1) sum += x;   /* 读到非数字或 EOF 停止 */
printf("sum=%d\n", sum);
```

读一整行用 `fgets`，它最多读 `size - 1` 个字符并补 `\0`，遇到换行会保留：

```c
char buf[8];
if (fgets(buf, sizeof buf, stdin)) {
  buf[strcspn(buf, "\n")] = '\0';   /* 去掉行尾换行 */
  printf("[%s] len=%zu\n", buf, strlen(buf));
}
```

`scanf("%[^\n]", buf)` 能读含空格的整行，但它不跳过前导空白，也不限制长度；安全写法是 `scanf(" %[^\n]", buf)` 配宽度，如 `%7[^\n]`。`gets` 已从 C11 移除，不要用。

终端里 `Ctrl-D` 不是“输入一个 EOF 字符”，而是把当前行缓冲刷给程序；在行首按才产生 EOF。管道和重定向本身在文件结束时就给 EOF。

行缓冲的坑：`scanf("%d", &n)` 会把换行留在缓冲区，紧接着的 `fgets` 读到空行。要么在两者之间 `getchar()` 吃掉换行，要么统一用 `fgets` + `sscanf`。

行数不定且要保存全部数据时，按倍数扩容，均摊 `O(1)`：

```c
size_t cap = 2, n = 0;
int *a = malloc(cap * sizeof *a);
int x;
while (scanf("%d", &x) == 1) {
  if (n == cap) {
    cap *= 2;
    int *p = realloc(a, cap * sizeof *a);
    if (!p) { free(a); return 1; }
    a = p;                    /* realloc 可能搬走，必须用返回值 */
  }
  a[n++] = x;
}
free(a);
```

## 5. 复杂度分析

大 O 描述上界：存在常数 `c` 和 `n0`，使 `n > n0` 时 `T(n) <= c·f(n)`，记作 `T(n) = O(f(n))`。它忽略常数和低阶项，比较的是输入变大时的趋势。

| 增长阶 | 名称 | `n = 10^6` 的量级 |
|---|---|---|
| `O(1)` | 常数 | 1 |
| `O(log n)` | 对数 | 约 20 |
| `O(n)` | 线性 | `10^6` |
| `O(n log n)` | 线性对数 | 约 `2×10^7` |
| `O(n^2)` | 平方 | `10^12` |
| `O(2^n)` | 指数 | 不可计算 |

数循环：单层 `for (i = 0; i < n; i++)` 是 `n` 次；两层都从 0 到 `n` 是 `n^2`；内层从 `i` 开始时是 `n(n-1)/2`，仍是 `O(n^2)`。循环变量每次乘 2 则是 `O(log n)`。

均摊分析看一串操作的总代价。动态数组每次满时翻倍，`n` 次插入总共搬动约 `2n` 个元素，单次均摊 `O(1)`；若每次只加 1 个容量，总代价变成 `O(n^2)`。

实测用 `clock()` 取 CPU 时间，单位是 `CLOCKS_PER_SEC`：

```c
#include <stdio.h>
#include <time.h>
int main(void) {
  clock_t t0 = clock();
  volatile long s = 0;
  for (long i = 0; i < 10000000; i++) s += i;
  double ms = 1000.0 * (clock() - t0) / CLOCKS_PER_SEC;
  printf("%.1f ms (s=%ld)\n", ms, s);
  return 0;
}
```

编译时用 `-O2` 才接近 OJ；`volatile` 防止循环被优化掉。测墙上时间用 `clock_gettime(CLOCK_MONOTONIC, &ts)`，它不受 CPU 占用率影响。

## 6. OJ 题目讲解

读题按四步：输入格式与范围、输出格式（空格、换行、大小写、是否多组）、样例、边界。范围决定类型：`int` 约到 `2.1×10^9`，和可能超过就用 `long long`，`printf` 用 `%lld`。

```c
int n;
scanf("%d", &n);
long long sum = 0;
for (int i = 0; i < n; i++) {
  long long x;
  scanf("%lld", &x);
  sum += x;
}
printf("%lld\n", sum);
```

多组输入常见两种：读到 `EOF` 为止，或先给 `T` 再循环 `T` 次。前者写 `while (scanf("%d", &n) == 1)`，后者别漏读 `T`。

判题结果对照：

- WA：样例过但隐藏用例错。先查边界（`n=0/1`、全相同、负数）、类型溢出、输出格式。
- TLE：复杂度或常数太大。检查是否在循环里 `printf`、是否用了 `O(n^2)`、是否每次 `strlen`。
- RE：数组越界、空指针、递归太深、除以 0。用 ASan 在本地复现。
- CE：提交语言选错、用了 C++ 头文件、`//` 之外的编译器扩展。

本地对拍是性价比最高的手段：写一个暴力解和一个优化解，随机生成输入，比较输出。

```bash
for i in $(seq 1 200); do
  ./gen > in.txt
  ./brute < in.txt > a.txt
  ./fast  < in.txt > b.txt
  diff -q a.txt b.txt || { echo "diff at $i"; break; }
done
```

## 7. 多文件项目基础

头文件放声明，`.c` 放定义。头文件用包含守卫防止重复展开；`#pragma once` 更简洁但非标准，移植性要求高时用 `#ifndef`。

```c
/* stats.h */
#ifndef STATS_H
#define STATS_H
#include <stddef.h>
long sum(const int *a, size_t n);
double average(const int *a, size_t n);
#endif
```

```c
/* stats.c */
#include "stats.h"
long sum(const int *a, size_t n) {
  long s = 0;
  for (size_t i = 0; i < n; i++) s += a[i];
  return s;
}
double average(const int *a, size_t n) {
  return n ? (double)sum(a, n) / (double)n : 0.0;
}
```

编译与链接可以一步，也可以分开：

```bash
gcc -std=c17 -Wall -Wextra -g -I. main.c stats.c -o app
gcc -std=c17 -Wall -Wextra -g -c main.c stats.c
gcc main.o stats.o -o app
```

`static` 用在文件作用域的全局变量/函数上表示内部链接，别的 `.c` 链接不到；用在函数内局部变量上表示静态存储期，只初始化一次。

Makefile 最小写法，注意命令行前是 Tab：

```make
CC = gcc
CFLAGS = -std=c17 -Wall -Wextra -g

app: main.o stats.o
	$(CC) $(CFLAGS) $^ -o $@

%.o: %.c stats.h
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f app *.o
.PHONY: clean
```

CMake 最小写法：

```cmake
cmake_minimum_required(VERSION 3.16)
project(demo C)
set(CMAKE_C_STANDARD 17)
add_executable(app main.c stats.c)
target_compile_options(app PRIVATE -Wall -Wextra -g)
```

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build
./build/app
```

`-I` 加头文件搜索路径，`-L` 加库搜索路径，`-l` 指定库名（`-lm` 对应 `libm.so`）。链接顺序有讲究：对象文件在前，库在后，静态库被依赖的库还要更靠后。

## 8. ASan 与 UBSan

AddressSanitizer 查内存错误（越界、use-after-free、double free、泄漏），UndefinedBehaviorSanitizer 查未定义行为（有符号溢出、越界下标、空指针解引用等）。两者可一起开：

```bash
gcc -std=c17 -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer main.c -o main
./main
```

典型输出与含义：

- `ERROR: AddressSanitizer: stack-buffer-overflow`：栈数组越界，报告会给出读/写、地址和分配栈。
- `ERROR: AddressSanitizer: heap-use-after-free`：`free` 之后还访问；看 “freed by” 与 “previously allocated by” 两段栈。
- `LeakSanitizer: detected memory leaks` / `SUMMARY: AddressSanitizer: 40 byte(s) leaked in 1 allocation(s)`：有 `malloc` 没配对 `free`，报告里直接给分配位置。
- `runtime error: index 3 out of bounds for type 'int [3]'`：UBSan 的下标越界，通常继续执行，但结果已不可信。

泄漏检测在 Linux 上默认随 ASan 开启，也可显式 `ASAN_OPTIONS=detect_leaks=1 ./main`。ASan 需要编译器插桩，不能只对已有二进制生效；它把程序变慢数倍、内存占用变大，所以只用于调试，不用于最终性能测试。

优化级别与 sanitizer 不冲突：`-O1`/`-O2` 仍可插桩，但变量可能被优化，报错栈的行号偶尔偏移。定位阶段用 `-O0 -g`，复现 OJ 行为时用 `-O2` 但保留 `-g`。UBSan 默认只打印并继续，加 `-fno-sanitize-recover=all` 可让它第一次报错就退出，适合脚本化测试。

## 自测

1. `gcc -g` 与 `gcc -O2` 对调试各有什么影响？
   <details><summary>答案</summary>

   `-g` 生成行号、变量名等调试信息，GDB 才能按源码行下断点；`-O2` 会重排、内联、删除变量，断点可能跳到别的行，`p` 也可能提示变量已被优化掉。调试用 `-g -O0`，复现性能或 OJ 行为再用 `-O2 -g`。

   </details>

2. 为什么 `while (scanf("%d", &x) == 1)` 能在输入结束时退出？如果写成 `!= EOF` 呢？
   <details><summary>答案</summary>

   `scanf` 返回成功转换的项数；输入结束且没有转换成功时返回 `EOF`。写成 `!= EOF` 时，遇到非数字输入会返回 `0`，`0 != EOF` 为真，循环不退出，`x` 保持旧值，可能死循环。

   </details>

3. `scanf("%d", &n)` 后直接 `fgets(buf, sizeof buf, stdin)` 读到什么？
   <details><summary>答案</summary>

   读到 `scanf` 留在缓冲区里的换行，得到一个只含 `"\n"` 的空行。应在两者之间用 `getchar()` 吃掉换行，或统一用 `fgets` 读行再用 `sscanf` 解析。

   </details>

4. 动态数组按 2 倍扩容，为什么单次插入的均摊代价是 `O(1)`？
   <details><summary>答案</summary>

   `n` 次插入中，容量为 `1, 2, 4, …` 时各搬一次，总搬动次数小于 `2n`，总代价 `O(n)`，摊到每次是 `O(1)`。若每次只扩 1 个，搬动总数为 `1+2+…+(n-1) = O(n^2)`。

   </details>

5. ASan 报 `heap-use-after-free` 时，报告里哪两段栈最有用？
   <details><summary>答案</summary>

   “freed by” 指出哪次 `free` 释放了这块内存，“previously allocated by” 指出最初 `malloc` 的位置；再结合当前访问栈，就能找到生命周期错配的代码。

   </details>

## 与实验 / 前后讲的关系

这 8 讲是把前面 00–13 讲的知识接到真实工具链上：第 01 讲的 `scanf`/`printf` 在第 4、6 节变成输入循环与格式陷阱；第 06 讲的整型范围决定第 6 节什么时候必须上 `long long`；第 07–09 讲的指针与第 12 讲的链表，正是 ASan 最常抓到的越界和 use-after-free；第 11 讲的结构体与第 7 节的多文件拆分直接相关。第 5 节的复杂度分析也为后续数据结构与算法课打底。实验课不引入新语法，它训练的是“写完以后怎么证明它是对的”。