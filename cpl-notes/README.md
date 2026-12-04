# CPL 2026：C 语言程序设计基础课程笔记

南京大学软件学院 2026 年秋季「C 语言程序设计基础」（CPL，课程编号 25000700，授课教师王慧妍 why_hy_y）的中文学习笔记。目标是把课堂的 12 讲正课加 8 讲实验课压成可复习的一页：这一讲讲清了什么、代码到底怎么写、坑在哪里。

- 课程站（课表、OJ、资料入口）：<https://docs.cpl.icu/>
- 视频：B 站合集（UP：why_hy_y）<https://space.bilibili.com/49964811/channel/collectiondetail?sid=9103493>，正课 12 讲 + 实验课 8 讲
- 讲义：2026 版讲义在飞书（需南大身份登录），公开可用的是 [cpl-lectures](https://github.com/courses-at-nju-by-hfwei/cpl-lectures) 仓库里的 slide markdown（`2024-6/` 为最近一套完整版）

## 这些笔记的来源

**没有字幕**：B 站 AI 字幕需要登录才可取，因此笔记以公开 slide 讲义为骨架：

- 讲义 slide 本身只有要点（每个主题 1–7 KB），所以正文做了"把要点讲透"的工作：解释为什么、给出可编译的最小例子、点出常见坑；
- slide 里没有代码正文的地方，按 slide 的文件名与要点（`circle.c`、`sphere.c`、`mol.c`、`admin.c`、`stars.c` …）用标准 C 重建，并用 `gcc -std=c17 -Wall -Wextra` 实际编译运行验证；
- 实验课 8 讲没有文字稿，`14-labs.md` 按视频大纲与工具官方文档（gcc/gdb/ASan/UBSan/Make/CMake）整理，不是课程原文字稿；
- 不编造课程内部信息（OJ 规则、考核细节、教师原话）。

2026 版讲义与 2024 版 slide 的内容是对同一套 CPL 课程体系的迭代，主题与顺序一致；差异点以 2026 视频标题为准（例如 2026 把「函数指针」「递归」并入其他讲次，本专栏按讲义编号保留了这两章）。

## 目录

| 文档 | 内容 |
|------|------|
| [00-intro.md](./00-intro.md) | 进 C 世界：源码到可执行文件的四个阶段、工具链、版本控制与代码风格 |
| [01-types-io.md](./01-types-io.md) | 变量、类型与 I/O：`circle`/`sphere`/`mol`/`admin` 四个程序；`4/3` 整除、`%.2f` 与 `%.5g`、`scanf` 必须取地址 |
| [02-if-for-array.md](./02-if-for-array.md) | 条件、`for` 与一维数组：短路求值、取最小值、闰年判断、数组越界 |
| [03-for-a-while.md](./03-for-a-while.md) | `while`/`do-while` 与循环模式：星号金字塔、素数、二分查找、数位、选择排序、回文 |
| [04-loops.md](./04-loops.md) | 循环进阶与多维数组：生命游戏、归并与插入排序、双指针、循环不变式 |
| [05-function.md](./05-function.md) | 函数的声明与定义、按值传递（`swap` 为什么失败）、作用域与栈帧 |
| [06-data-types.md](./06-data-types.md) | 整型宽度与溢出、有符号/无符号混用、浮点精度、`char` 与字符编码 |
| [07-pointers-arrays.md](./07-pointers-arrays.md) | 指针与数组的 7 句话：`&`/`*`、数组退化、`arr[i]` 是左值、`&arr` 与 `arr` 的区别 |
| [08-pointers-c-strings.md](./08-pointers-c-strings.md) | C 字符串：`'\0'` 约定、`strlen` vs `sizeof`、字面量不可写、`strcmp` 只依赖返回值符号 |
| [09-double-pointers.md](./09-double-pointers.md) | 指针的数组 vs 数组的指针、`char **argv`、二维数组传参、用二级指针改指针本身 |
| [10-function-pointers.md](./10-function-pointers.md) | 函数指针：声明与 `typedef`、`qsort` 回调、函数指针数组（讲义有，2026 视频未单列） |
| [11-struct.md](./11-struct.md) | `struct`/`union`/`enum`：内存布局与对齐、`->` 与 `.`、`offsetof`、共用存储 |
| [12-linkedlist.md](./12-linkedlist.md) | 链表：结点与 `next`、插入删除的指针改写、头指针变化用二级指针 |
| [13-recursion.md](./13-recursion.md) | 递归：三要素、调用栈、汉诺塔与树遍历（讲义有，2026 视频未单列） |
| [14-labs.md](./14-labs.md) | 实验课 8 讲汇总：IDE/OJ、gdb 调试、AI 辅助、不定行输入、复杂度、OJ 题解、多文件项目、ASan/UBSan |

## 按学习目标走的路线

1. **零基础起步**：00 → 01 → 02 → 03 → 04，每讲都把代码敲一遍，再去做 OJ 对应题
2. **指针这座山**：07 → 08 → 09 三讲连读，配 10（函数指针）打通"指针是数据/代码的通用地址"
3. **从会写到写对**：06（溢出与精度）+ 14（调试、ASan）—— 大多数"本地对、OJ 错"都出在这两处
4. **数据结构过渡**：11 → 12 → 13，正好是数据结构课的前置

## 常用命令（本专栏各章验证时用的同一套）

```bash
gcc -std=c17 -Wall -Wextra -g hello.c -o hello
gcc -std=c17 -Wall -Wextra -fsanitize=address,undefined -g buggy.c -o buggy
gdb -tui ./hello -ex run -ex bt
```

## 相关

- 专栏导航页：[CPL 2026 · C 语言程序设计基础](/learning/cpl/)
- 博客导读：[CPL 2026 课程笔记：从 `hello.c` 到链表](/posts/cpl-2026-course-notes/)
- 另一门课：[jyy 操作系统原理 2026](/learning/jyy-os/)