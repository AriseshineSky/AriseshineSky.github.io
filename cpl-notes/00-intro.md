# 00 · 进 C 世界：工具链、第一段程序与工程习惯

**一句话：** 用一段 hello.c 走完从源码到可执行文件的全过程，并建立版本控制与代码风格习惯。

> 视频：[lec0: Introduction to the C world](https://www.bilibili.com/video/BV1EXec6xECo/)
> 讲义：[0-intro.md](https://github.com/courses-at-nju-by-hfwei/cpl-lectures/blob/main/2024-6/0-intro/0-intro.md)（2024 秋季公开版讲义；2026 版在飞书）
> 专栏：[CPL 2026 · C 语言程序设计基础](/learning/cpl/)

## TL;DR

- 课程把程序拆成四块：输入、数据、运算、输出；学语言是为了让计算机执行自己的想法，而不是背语法。
- `gcc hello.c` 一次完成预处理、编译、汇编、链接；`-E`、`-S`、`-c` 可以让它分别停在每一步。
- `#include <stdio.h>` 只是把函数声明插进源文件，`printf` 的函数体要到链接阶段才由 libc 提供。
- `main` 的返回类型是 `int`，`return 0` 表示程序正常结束；普通语句以分号结尾，预处理指令不以分号结尾。
- 构建目录和 IDE 配置属于本机产物，应写进 `.gitignore`，不要提交到仓库。

## 1. 程序 = 输入 + 数据 + 运算 + 输出

讲义用一个“猜数字”游戏说明这件事：玩家反复输入猜测，程序保存目标数字和猜测次数，比较大小后输出提示，直到猜中。这个循环里没有高深语法，却已经包含了一个完整程序的全部要素。语言的作用是把这些要素写成计算机能执行的指令。

C 的表达方式很直接：数据用变量和类型描述，运算用运算符和语句描述，输入输出通过标准库函数完成。课程后面所有例子，包括求圆周长、判断闰年、排序，都是这四块的不同组合。先想清楚数据是什么、要做什么运算，再动手写代码，比先纠结语法有效。

## 2. 从 hello.c 到可执行文件

最小的 C 程序只有五行：

```c
#include <stdio.h>

int main(void) {
  printf("Hello, world!\n");
  return 0;
}
```

`#include <stdio.h>` 是预处理指令，编译器在真正编译前把 `stdio.h` 的内容原样插入，其中包含 `printf` 的声明。没有声明，编译器就不知道 `printf` 接受什么参数、返回什么类型。`main` 是程序入口，操作系统调用它；`void` 表示不接受命令行参数；`return 0` 把 0 交还给系统，惯例上代表成功。

`printf` 的第一个参数是字符串字面量，`\n` 是换行转义字符。字符串里普通字符原样输出，`%` 开头的部分留给后面的参数填充，这一点在下一讲展开。

编译和运行只需要两行：

```bash
gcc -std=c17 -Wall -Wextra hello.c -o hello
./hello
```

`-std=c17` 指定标准版本，`-Wall -Wextra` 打开常用警告。警告不是错误，但大多数警告指向真实的 bug，尤其是格式化字符串和未初始化变量。用 `clang` 代替 `gcc` 也可以，两者都实现了 C 标准。

### 关键代码 / 命令

把编译过程拆开看，四步各自产出不同文件：

```bash
gcc -E hello.c -o hello.i   # 预处理：展开 #include、宏和条件编译
gcc -S hello.i -o hello.s   # 编译：生成汇编代码
gcc -c hello.s -o hello.o   # 汇编：生成目标文件（机器码，尚未链接）
gcc hello.o -o hello        # 链接：与 libc 等库合并成可执行文件
```

链接阶段才会解析 `printf` 的地址。如果用到 `<math.h>` 里的 `pow`、`sqrt`，在 Linux 上还要加 `-lm`，因为数学库默认不链接：

```bash
gcc sphere.c -o sphere -lm
```

## 3. 工程习惯：CMake、Git 与代码风格

源文件多起来以后，手写 `gcc` 命令会失控。CMake 用一份描述文件生成构建系统，最小的 `CMakeLists.txt` 如下：

```cmake
cmake_minimum_required(VERSION 3.20)
project(hello C)
set(CMAKE_C_STANDARD 17)
add_executable(hello hello.c)
```

构建命令是 `cmake -S . -B build` 加 `cmake --build build`。`-S` 指定源码目录，`-B` 指定构建目录，所有中间文件都落在 `build/` 里，清理时直接删目录即可。

Git 负责记录每次可工作的状态。典型流程是 `git add`、`git commit`、`git push`。`.gitignore` 用来排除不需要版本管理的东西：`build/`、`.idea/`、可执行文件、编辑器临时文件。把构建产物提交上去，既污染历史，也会在别人的机器上产生冲突。

代码风格不是审美问题。统一缩进、运算符两侧加空格、函数之间留空行，能让阅读者把注意力放在逻辑上。讲义建议在 IDE 里选一套现成风格（如 Google C++ Style 的 C 部分），并打开保存时自动格式化。标识符要有意义：`radius` 比 `r` 好，`is_prime` 比 `flag` 好；不要用下划线开头，这类名字保留给编译器和标准库。

## 自测

1. `gcc -E hello.c` 的输出里还能看到 `#include <stdio.h>` 吗？为什么？
   <details><summary>答案</summary>

   看不到。`-E` 只做预处理，`#include` 会被 `stdio.h` 的实际内容替换，宏也会展开。输出是纯 C 代码，不再含预处理指令。

   </details>

2. 为什么 `printf` 需要 `#include <stdio.h>`，而 `return 0` 不需要任何头文件？
   <details><summary>答案</summary>

   `printf` 是标准库函数，编译器需要它的声明来检查参数；声明在 `stdio.h` 中。`return` 是语言关键字，由编译器直接处理，不依赖库。

   </details>

3. 把 `main` 的 `return 0` 改成 `return 1`，程序还能运行吗？`0` 和 `1` 分别代表什么？
   <details><summary>答案</summary>

   能运行。返回值交给操作系统作为退出状态，`0` 表示成功，非零表示失败。具体非零值的含义由程序自己约定。

   </details>

4. 为什么不该把 `build/` 和 `.idea/` 提交到 Git？
   <details><summary>答案</summary>

   它们是本机生成的构建产物和 IDE 配置，可由源码重新生成；提交后会造成无意义的 diff、仓库膨胀，并且在不同平台间互相干扰。

   </details>

## 与实验 / 前后讲的关系

这一讲是全部后续内容的地基：实验课第一讲配置 IDE 与 OJ 环境，第二讲学调试，都建立在“能编译、能运行、能定位错误”之上。`hello.c` 里出现的预处理、`main`、`printf`、分号，会在第 01 讲展开成变量、类型和格式化 I/O；CMake 与 Git 则贯穿课程项目，从单文件程序一直用到多文件工程。