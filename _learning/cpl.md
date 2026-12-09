---
title: CPL 2026 · C 语言程序设计基础
icon: fas fa-c
blurb: 南京大学软件学院 2026「C 语言程序设计基础」（why_hy_y）12 讲正课 + 8 讲实验课的笔记：从 hello.c 到指针、结构体和链表，外加调试、OJ 与 sanitizer 的工程习惯。
order: 27
group: courses
---

南京大学软件学院 2026 年秋季「C 语言程序设计基础」（CPL，课程编号 25000700，授课教师王慧妍 why_hy_y）的课程笔记。12 讲正课把 C 从 `hello.c` 推到链表，8 讲实验课补上"能编译、能调试、能交到 OJ 判对"的工程习惯——后者往往比语法更决定大一新生的体感。

- 课程站：[docs.cpl.icu](https://docs.cpl.icu/)（课表、OJ 与资料入口）
- 视频：[B 站合集](https://space.bilibili.com/49964811/channel/collectiondetail?sid=9103493)（正课 12 讲 + 实验课 8 讲）
- 讲义：2026 版在飞书（需南大身份登录）；公开可用的是 [cpl-lectures](https://github.com/courses-at-nju-by-hfwei/cpl-lectures) 仓库的 slide markdown

## 导读

- [CPL 2026 课程笔记：从 hello.c 到链表](/posts/cpl-2026-course-notes/) — 课程结构、四条学习路线、这门课真正想训练什么

## 分章笔记（仓库内）

源文件在站点仓库 [`cpl-notes/`](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/cpl-notes)：

| 章 | 主题 |
|----|------|
| [00](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/cpl-notes/00-intro.md) | 进 C 世界：预处理/编译/汇编/链接四个阶段、工具链、工程习惯 |
| [01](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/cpl-notes/01-types-io.md) | 变量、类型与 I/O：`4/3` 整除、`%.2f`/`%.5g`、`scanf` 必须取地址 |
| [02](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/cpl-notes/02-if-for-array.md) | 条件与 `for`：短路求值、取最小值、闰年、数组越界 |
| [03](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/cpl-notes/03-for-a-while.md) | `while`/`do-while`：金字塔、素数、二分查找、选择排序、回文 |
| [04](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/cpl-notes/04-loops.md) | 循环进阶：生命游戏、归并与插入排序、循环不变式 |
| [05](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/cpl-notes/05-function.md) | 函数：按值传递、`swap` 为什么失败、作用域与栈帧 |
| [06](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/cpl-notes/06-data-types.md) | 数据类型：宽度、溢出、无符号陷阱、浮点精度 |
| [07](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/cpl-notes/07-pointers-arrays.md) | 指针与数组的 7 句话：数组退化、`&arr` vs `arr` |
| [08](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/cpl-notes/08-pointers-c-strings.md) | C 字符串：`'\0'` 约定、`strlen` vs `sizeof`、字面量不可写 |
| [09](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/cpl-notes/09-double-pointers.md) | 二级指针与指针数组：`char **argv`、用二级指针改指针本身 |
| [10](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/cpl-notes/10-function-pointers.md) | 函数指针：`typedef`、`qsort` 回调、函数指针数组 |
| [11](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/cpl-notes/11-struct.md) | 结构体、联合、枚举：布局与对齐、`offsetof` |
| [12](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/cpl-notes/12-linkedlist.md) | 链表：结点与 `next`、头指针变化用二级指针 |
| [13](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/cpl-notes/13-recursion.md) | 递归：三要素、调用栈、汉诺塔与树遍历 |
| [14](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/cpl-notes/14-labs.md) | 实验课 8 讲：IDE/OJ、gdb、AI 辅助、不定行输入、复杂度、多文件项目、ASan/UBSan |

## 这些笔记的来源与边界

**没有字幕**：B 站 AI 字幕需要登录才可取，笔记以公开 slide 讲义为骨架。slide 每个主题只有 1–7 KB 的要点，所以正文把要点讲透——解释为什么、给可编译的最小例子、点出常见坑——并用 `gcc -std=c17 -Wall -Wextra` 实际验证代码。实验课 8 讲没有文字稿，第 14 章是按视频大纲与工具官方文档整理的通用要点，不是课程原文字稿。

## 结论速记

- C 只有值传递，指针参数能改调用者的变量，是因为传的是地址这个值
- 数组名在表达式里退化为首元素地址，所以 `sizeof(arr)` 只在定义处可信
- 字符串是 `'\0'` 结尾的字符数组，`strlen` 要走到结尾、`sizeof` 看定义处的数组长度
- 整数宽度有限：溢出是 UB，有符号无符号混用在 `-1 < 1u` 这种地方翻车
- 大一课程里绝大多数"本地对、OJ 错"来自溢出、越界、未初始化与格式符不匹配——用 `-fsanitize=address,undefined` 能提前抓住

## 后续可扩展

OJ 题解集、`-Wall -Wextra` 常见警告逐条解读、用 `gdb` + `rr` 复现越界、
把 CPL 实验改写成 CMake + sanitizer + CI 的小工程模板。