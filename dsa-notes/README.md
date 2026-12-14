# 数据结构与算法 · C 实现

用 C 把常见数据结构与算法**从零写一遍**的笔记：每章先讲清"为什么这样设计"，再给出可编译、带断言的实现，最后用 LeetCode 题目收口。不依赖任何框架，每份代码都是自包含的单个 `.c` 文件。

- 专栏首页：[/learning/dsa/](https://kakeyaconjecture.top/learning/dsa/)
- 导读：[数据结构与算法：用 C 把地基打一遍](https://kakeyaconjecture.top/posts/data-structures-algorithms-in-c/)
- 环境：`gcc 16` / `clang`，`-std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined`

## 十章地图

| 章 | 主题 | 手写的数据结构 / 算法 | 示例代码 | LeetCode |
|----|------|----------------------|----------|----------|
| [01](./01-complexity-and-c-conventions.md) | 复杂度与 C 实现约定 | 快速幂、fast doubling、均摊分析 | [`ch01_complexity.c`](./examples/ch01_complexity.c) | 344、509、50 |
| [02](./02-array-two-pointers.md) | 数组与双指针 | 动态数组、对撞/快慢指针、滑动窗口、前缀和 | [`ch02_array.c`](./examples/ch02_array.c) | 26、283、209、560 |
| [03](./03-linked-list.md) | 链表 | dummy 结点、二级指针改头、反转、Floyd 判环 | [`ch03_list.c`](./examples/ch03_list.c) | 206、21、19、142 |
| [04](./04-stack-queue.md) | 栈与队列 | 顺序栈、双栈队列、循环队列、单调栈/单调队列 | [`ch04_stack_queue.c`](./examples/ch04_stack_queue.c) | 20、155、232、239、84 |
| [05](./05-hash-and-strings.md) | 哈希表与字符串 | 拉链哈希表、rolling hash、KMP、Trie | [`ch05_hash_string.c`](./examples/ch05_hash_string.c) | 1、242、28、208 |
| [06](./06-binary-tree.md) | 二叉树 | 三序递归/迭代、层序、BST 验证、直径 | [`ch06_tree.c`](./examples/ch06_tree.c) | 94、102、98、543 |
| [07](./07-heap.md) | 堆与优先队列 | 数组堆、O(n) 建堆、Top-K、双堆中位数、K 路归并 | [`ch07_heap.c`](./examples/ch07_heap.c) | 215、347、23、295 |
| [08](./08-sort-and-binary-search.md) | 排序与二分查找 | 归并、三数取中快排、三路快排、二分三模板、答案二分 | [`ch08_sort_search.c`](./examples/ch08_sort_search.c) | 912、704、33、875 |
| [09](./09-graph-and-union-find.md) | 图与并查集 | 邻接表/CSR、BFS/DFS、Kahn 拓扑、Dijkstra、A\*（`f = g + h`）、DSU | [`ch09_graph_dsu.c`](./examples/ch09_graph_dsu.c) | 200、207、743、1091、752、684 |
| [10](./10-dynamic-programming.md) | 动态规划 | 四步法、0-1/完全背包、LIS 两种做法、编辑距离 | [`ch10_dp.c`](./examples/ch10_dp.c) | 322、416、300、72 |

42 道题里简单 13、中等 25、困难 4。

## 每章的结构

1. **一句话** + `TL;DR`：先给结论，方便复习时只扫这一屏；
2. **正文 3~6 节**：数据结构怎么摆、指针怎么走、不变式是什么、边界在哪；
3. **LeetCode 实战**：每题给题意、思路、复杂度、可直接提交的 C、易错点；
4. **复杂度账本**：把本章所有操作的时间/空间列成表；
5. **自测**：不给答案的选择题/简答题，用来确认自己是真的懂了。

## 怎么跑代码

```bash
cd dsa-notes/examples
make            # 编译全部章节
make test       # 依次运行，全部断言通过后打印 ALL PASSED
make ch05_hash_string   # 只跑一章
make clean
```

命名约定：仓库里的函数名用 `snake_case`（例如 `remove_duplicates`、`max_sliding_window`），提交到 LeetCode 时改回平台给的名字即可（`removeDuplicates`、`maxSlidingWindow`）。第 3 章开头给出了对照表。

示例统一用 `-fsanitize=address,undefined`：**内存泄漏、越界、未定义行为都会直接让测试失败**。这不是装饰——链表一章里所有测试都必须在 `free` 干净后才算通过，因为 LeetCode 不检查泄漏，而工程会。

每个 `.c` 都是自包含的（只依赖 [`ds.h`](./examples/ds.h) 的断言宏与标准库），可以单独复制到本地或 OJ 环境编译：

```bash
cc -std=c11 -O2 -Wall -Wextra ch07_heap.c -o heap && ./heap
```

## 42 道 LeetCode 速查

| 难度 | 题号 | 题目 | 章 |
|------|------|------|----|
| 简单 | 344 | 反转字符串 | [01](./01-complexity-and-c-conventions.md) |
| 简单 | 509 | 斐波那契数 | [01](./01-complexity-and-c-conventions.md) |
| 中等 | 50 | Pow(x, n) | [01](./01-complexity-and-c-conventions.md) |
| 简单 | 26 | 删除有序数组中的重复项 | [02](./02-array-two-pointers.md) |
| 简单 | 283 | 移动零 | [02](./02-array-two-pointers.md) |
| 中等 | 209 | 长度最小的子数组 | [02](./02-array-two-pointers.md) |
| 中等 | 560 | 和为 K 的子数组 | [02](./02-array-two-pointers.md) |
| 简单 | 206 | 反转链表 | [03](./03-linked-list.md) |
| 简单 | 21 | 合并两个有序链表 | [03](./03-linked-list.md) |
| 中等 | 19 | 删除链表的倒数第 N 个结点 | [03](./03-linked-list.md) |
| 中等 | 142 | 环形链表 II | [03](./03-linked-list.md) |
| 简单 | 20 | 有效的括号 | [04](./04-stack-queue.md) |
| 中等 | 155 | 最小栈 | [04](./04-stack-queue.md) |
| 简单 | 232 | 用栈实现队列 | [04](./04-stack-queue.md) |
| 困难 | 239 | 滑动窗口最大值 | [04](./04-stack-queue.md) |
| 困难 | 84 | 柱状图中最大的矩形 | [04](./04-stack-queue.md) |
| 简单 | 1 | 两数之和 | [05](./05-hash-and-strings.md) |
| 简单 | 242 | 有效的字母异位词 | [05](./05-hash-and-strings.md) |
| 中等 | 28 | 找出字符串中第一个匹配项的下标 | [05](./05-hash-and-strings.md) |
| 中等 | 208 | 实现 Trie（前缀树） | [05](./05-hash-and-strings.md) |
| 简单 | 94 | 二叉树的中序遍历 | [06](./06-binary-tree.md) |
| 中等 | 102 | 二叉树的层序遍历 | [06](./06-binary-tree.md) |
| 中等 | 98 | 验证二叉搜索树 | [06](./06-binary-tree.md) |
| 简单 | 543 | 二叉树的直径 | [06](./06-binary-tree.md) |
| 中等 | 215 | 数组中的第 K 个最大元素 | [07](./07-heap.md) |
| 中等 | 347 | 前 K 个高频元素 | [07](./07-heap.md) |
| 困难 | 23 | 合并 K 个升序链表 | [07](./07-heap.md) |
| 困难 | 295 | 数据流的中位数 | [07](./07-heap.md) |
| 中等 | 912 | 排序数组 | [08](./08-sort-and-binary-search.md) |
| 简单 | 704 | 二分查找 | [08](./08-sort-and-binary-search.md) |
| 中等 | 33 | 搜索旋转排序数组 | [08](./08-sort-and-binary-search.md) |
| 中等 | 875 | 爱吃香蕉的珂珂 | [08](./08-sort-and-binary-search.md) |
| 中等 | 200 | 岛屿数量 | [09](./09-graph-and-union-find.md) |
| 中等 | 207 | 课程表 | [09](./09-graph-and-union-find.md) |
| 中等 | 743 | 网络延迟时间 | [09](./09-graph-and-union-find.md) |
| 中等 | 1091 | 二进制矩阵中的最短路径 | [09](./09-graph-and-union-find.md) |
| 中等 | 752 | 打开转盘锁 | [09](./09-graph-and-union-find.md) |
| 中等 | 684 | 冗余连接 | [09](./09-graph-and-union-find.md) |
| 中等 | 322 | 零钱兑换 | [10](./10-dynamic-programming.md) |
| 中等 | 416 | 分割等和子集 | [10](./10-dynamic-programming.md) |
| 中等 | 300 | 最长递增子序列 | [10](./10-dynamic-programming.md) |
| 中等 | 72 | 编辑距离 | [10](./10-dynamic-programming.md) |

## 各章操作复杂度速查

| 结构 | 访问 | 查找 | 插入 | 删除 | 备注 |
|------|------|------|------|------|------|
| 动态数组 | O(1) | O(n) | 尾部均摊 O(1) | O(n) | 缓存友好，扩容翻倍 |
| 单链表 | O(n) | O(n) | 头部 O(1) | 已知前驱 O(1) | 每结点多一个指针 |
| 栈 / 队列 | O(1) 顶/头 | — | O(1) | O(1) | 单调栈把"找下一个更大"降到 O(n) |
| 哈希表（拉链） | — | 平均 O(1) | 平均 O(1) | 平均 O(1) | 最坏 O(n)，靠扩容控负载因子 |
| 二叉搜索树 | O(h) | O(h) | O(h) | O(h) | h 退化成 n 时等于链表 |
| 二叉堆 | O(1) 取顶 | O(n) | O(log n) | O(log n) | 建堆 O(n)，只保证偏序 |
| 并查集 | — | 近似 O(1) | — | — | 路径压缩 + 按大小合并 |
| Dijkstra（邻接表+堆） | — | — | — | — | O((V+E) log V)，不支持负权 |
| A*（邻接表+堆） | — | — | — | — | 最坏同 Dijkstra；`h` 一致时展开数可少一到两个量级，`h ≡ 0` 即 Dijkstra |

## 三条阅读路线

- **系统补基础**：01 → 02 → 03 → 04 → 05 → 06 → 07 → 08 → 09 → 10，按目录顺序读，每章跑一遍代码。
- **准备面试**：01 的复杂度阈值 → 02/03/08（双指针、链表、二分）→ 04（单调栈）→ 06/07（树与堆）→ 09/10（图与 DP）。
- **只查模板**：直接看每章的「LeetCode 实战」与「复杂度账本」，代码块可直接复制到 OJ。

## 维护

- 代码改动后必须跑 `cd dsa-notes/examples && make test`，`ALL PASSED` 才算完成；新增章节只要放一个 `chNN_*.c` 就会被 Makefile 自动纳入。
- 章节里的 LeetCode 题号与标题以写作时的题面为准；题面若改签名，先改示例文件再同步正文。
- 本目录不放二进制：`examples/.gitignore` 已忽略编译产物。