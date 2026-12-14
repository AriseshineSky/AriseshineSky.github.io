---
title: 数据结构与算法 · C 实现
icon: fas fa-sitemap
blurb: 用 C 从零写一遍数据结构与算法：十章覆盖数组、链表、栈队列、哈希与字符串、树、堆、排序与二分、图与最短路（含 A*）、动态规划，每章配可编译带断言的实现与 42 道 LeetCode 题目。
order: 25
group: systems
---

这个专栏做一件事：**把数据结构与算法用手写 C 重写一遍**。不背结论，每章给四样东西——为什么这样设计、能跑的代码、复杂度账本、以及用 LeetCode 题目做的验证。

和只讲思路的题解不同，这里的代码全部可编译、可断点、可在 sanitizer 下跑：`-fsanitize=address,undefined` 会直接抓住链表忘 `free`、数组越界、`int` 溢出这些 LeetCode 不检查的错误。42 道 LeetCode 题按主题分散在十章里，题号在每章开头列明，正文给完整可提交的 C 函数。

## 导读

- [数据结构与算法：用 C 把地基打一遍](/posts/data-structures-algorithms-in-c/) — 为什么再写一套 DSA 笔记、十章怎么排、每章的五件套，以及贯穿全书的四条判断

## 分章笔记（仓库内）

源文件在站点仓库 [`dsa-notes/`](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/dsa-notes)，代码在 `dsa-notes/examples/`：

| 章 | 主题 | 手写实现 | 题目 |
|----|------|----------|------|
| [01](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/dsa-notes/01-complexity-and-c-conventions.md) | 复杂度与 C 实现约定 | 快速幂、fast doubling、均摊分析、断言与 sanitizer | 344、509、50 |
| [02](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/dsa-notes/02-array-two-pointers.md) | 数组与双指针 | 动态数组、对撞/快慢指针、滑动窗口、前缀和 | 26、283、209、560 |
| [03](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/dsa-notes/03-linked-list.md) | 链表 | dummy 结点、二级指针改头、反转、Floyd 判环 | 206、21、19、142 |
| [04](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/dsa-notes/04-stack-queue.md) | 栈与队列 | 顺序栈、双栈队列、循环队列、单调栈、单调队列 | 20、155、232、239、84 |
| [05](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/dsa-notes/05-hash-and-strings.md) | 哈希表与字符串 | 拉链哈希表、rolling hash、KMP、Trie | 1、242、28、208 |
| [06](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/dsa-notes/06-binary-tree.md) | 二叉树 | 三序递归/迭代、层序、BST 验证、直径 | 94、102、98、543 |
| [07](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/dsa-notes/07-heap.md) | 堆与优先队列 | 数组堆、O(n) 建堆、Top-K、双堆中位数、K 路归并 | 215、347、23、295 |
| [08](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/dsa-notes/08-sort-and-binary-search.md) | 排序与二分查找 | 归并、三数取中快排、三路快排、二分三模板、答案二分 | 912、704、33、875 |
| [09](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/dsa-notes/09-graph-and-union-find.md) | 图与并查集 | 邻接表/CSR、BFS/DFS、Kahn 拓扑、Dijkstra、A\*（启发式与 `f = g + h`）、DSU | 200、207、743、1091、752、684 |
| [10](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/dsa-notes/10-dynamic-programming.md) | 动态规划 | 四步法、0-1/完全背包、LIS 两种做法、编辑距离 | 322、416、300、72 |

题目总索引（含难度）、操作复杂度速查、42 题的分布表在 [`dsa-notes/README.md`](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/dsa-notes/README.md)。

## 怎么跑

```bash
cd dsa-notes/examples
make            # 编译全部章节
make test       # 依次运行，全部断言通过后打印 ALL PASSED
make ch05_hash_string   # 只跑一章
```

示例统一开 `-std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined`，断言失败或内存不干净都会让 `make test` 直接退出。

## 三条阅读路线

- **系统补基础**：01 → 10 顺序读，每章跑一遍代码，再看「自测」。
- **准备面试**：01 的复杂度阈值 → 02/03/08（双指针、链表、二分）→ 04（单调栈）→ 06/07（树与堆）→ 09/10（图与 DP）。
- **只查模板**：直接跳到每章的「LeetCode 实战」与「复杂度账本」，代码块可直接复制到 OJ。

## 结论速记

- **先看 n 的范围，再选复杂度**：n ≤ 20 可以指数级，n ≤ 10⁵ 基本只剩 O(n log n)，这个反推比背定义有用。
- **数组的问题是"下标怎么走"，链表的问题是"指针别丢"**：双指针的合法性来自"两个下标只朝一个方向走"，链表操作的前提是"先保住后继再改链"。
- **栈与队列的价值在"延迟决策"**：单调栈在弹出时结算，单调队列在队头给出窗口极值，都是把 O(n²) 压成 O(n)。
- **哈希表靠扩容，Trie 靠公共前缀**：前者是"把比较换成计算"，后者是"把重复前缀存一次"。
- **树的递归要问"这个函数返回什么"，而不是"这行代码做什么"**：三序、高度、直径、BST 验证都是同一套后序语义的不同返回值。
- **堆只保证偏序**：取顶 O(1)、插入删除 O(log n)，建堆 O(n)；要全序就排序，要前 K 个就用大小为 K 的堆。
- **排序考的是取舍，二分考的是不变式**：二分的三个模板区别只在"区间开闭、收缩方式、返回值含义"这三件事。
- **图的三种基本操作**：遍历（BFS/DFS）、排序（拓扑）、最短路（Dijkstra），加上并查集处理“动态连通性”。
- **A\* 只换了 Dijkstra 的一个键**：`f = g + h`，`h ≡ 0` 就是 Dijkstra。`h` 不高估保证解最优，`h` 一致（`h(u) ≤ w(u,v) + h(v)`）才保证“弹出即钉死”；`h` 高估当场变次优，这是它唯一的风险点。示例里同一张 `61×61` 网格，Dijkstra 展开 2618 个点，octile 启发的 A\* 只展开 61 个。
- **DP 的四步法**：定义状态 → 写转移 → 定初值 → 定遍历顺序；0-1 背包逆序、完全背包正序，差别就在"读到的是上一行还是本行"。

## 边界

- 不覆盖高级结构：线段树、树状数组、平衡树（AVL/红黑树）、后缀数组、可持久化结构 —— 这些属于下一阶段。
- 题目以写作时的 LeetCode 题面为准；平台若改函数签名，先改 `dsa-notes/examples/` 里的实现再同步正文。
- 示例代码优先"读懂 + 可验证"，不追求工程级容错（例如 OOM 分支通常直接返回失败）。