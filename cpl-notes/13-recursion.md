# 13 · 递归：函数调用自己

**一句话：** 用“假设小问题已被解决”的方式写函数，再看它在调用栈上到底发生了什么。

> 讲义：[13-recursion.md](https://github.com/courses-at-nju-by-hfwei/cpl-lectures/blob/main/2024-6/13-recursion/13-recursion.md)（2024 秋季公开版讲义；2026 版在飞书，本节对应讲义有此章但 2026 未单列视频）
> 专栏：[CPL 2026 · C 语言程序设计基础](/learning/cpl/)

## TL;DR

- 递归函数必须有两部分：不再调用自身的基准情形（base case），以及把问题变小的递归步。
- 每次调用都得到自己的栈帧，形参和局部变量互不干扰；递归深度受栈大小限制。
- 递归对应数学归纳法：只关心“怎么变小”“怎么合并”，小问题的解可以假设已经拿到。
- 朴素 `fib` 递归是指数时间，因为同一子问题被重复展开；改迭代或记忆化才降到线性。
- C 不保证尾递归优化；`gcc -O2` 可能把简单尾递归变成循环，但语言层面不承诺。

## 1. 递归三要素：像数学家一样想

讲义把递归和数学归纳法并列：证明 `P(n)` 时，假设 `P(n-1)` 成立，再推出 `P(n)`。写递归时也一样——假设“小问题”的答案已经拿到，只负责把当前问题化归过去。

需要回答四个问题：

- 更小的问题是什么？
- 怎么把原问题化成它？
- 拿到小问题的解之后怎么合并？
- 最小的任务是什么？

讲义用“镜子”作比喻：镜子能替你解决小问题，你只管设计化归。这四问里，确定“更小的问题”最难，基准情形反而最容易写错——多写一层或少写一层都会导致无限递归或漏解。

```c
int sum(const int a[], int n) {
  if (n == 0) return 0;          /* 基准情形：空数组和为 0 */
  return a[n - 1] + sum(a, n - 1);
}

int min_re(const int a[], int n) {
  if (n == 1) return a[0];       /* 基准情形：一个元素 */
  int m = min_re(a, n - 1);      /* 相信镜子给出前 n-1 个的最小值 */
  return a[n - 1] < m ? a[n - 1] : m;
}
```

`min_re` 的基准情形必须是 `n == 1`：如果写 `n == 0`，就会去读 `a[-1]`。所有递归函数的边界都要按“最小的合法输入”来定，而不是凭直觉。

## 2. 递归在机器上是什么

函数调用不是跳转，而是一套约定：调用者把实参放进寄存器或栈，把返回地址压栈，被调用者建立栈帧存放形参、局部变量和保存的寄存器。递归调用只是把同一段代码再压一层。

```c
int fact(int n) {
  if (n <= 1) return 1;
  return n * fact(n - 1);
}
```

`fact(4)` 的栈上依次出现 `fact(4)`、`fact(3)`、`fact(2)`、`fact(1)` 四层。每层的 `n` 是独立对象，`fact(1)` 返回后，`fact(2)` 用自己的 `n = 2` 乘上返回值 1，再逐层回传。所谓“回溯”就是这些栈帧依次弹出。

这解释了两件事：递归深度等于同时存活的栈帧数；栈空间用尽会崩溃（Linux 主线程默认栈通常 8 MB，每帧大小取决于局部变量）。递归一万层可能没事，一百万层几乎一定段错误。

递归函数的“返回值”沿调用链回传，因此写递归时可以先假定子调用成功返回，只写合并逻辑。这也是调试递归的入手点：打印进入和返回时的参数，对照预期深度。

## 3. 线性递归：`gcd` 与 `fib`

欧几里得算法是天然的递归：

$$\gcd(a,b) = \gcd(b, a \bmod b),\qquad \gcd(a,0) = a$$

```c
int gcd(int a, int b) {
  return b == 0 ? a : gcd(b, a % b);
}
```

它同时是尾递归：递归调用是函数的最后一个动作，返回值不再参与运算。深度是 O(log min(a,b))：每两步规模至少减半（`a % b < b`，而 `b % (a % b) < b / 2`）。

斐波那契的定义直接翻译成代码：

```c
long long fib(int n) {
  return n < 2 ? n : fib(n - 1) + fib(n - 2);
}
```

`fib(n)` 展开成一棵二叉树，`fib(1)` 被重复计算多次，调用次数随 `n` 指数增长。`fib(40)` 要算上亿次调用，而迭代版本只要 40 步。递归写法忠实于定义，但把“同一子问题”重复求解了。修法有两种：自底向上的迭代，或自顶向下加一张表（记忆化，memoization）。

```c
long long fib_iter(int n) {
  long long a = 0, b = 1;
  for (int i = 0; i < n; i++) {
    long long t = a + b;
    a = b;
    b = t;
  }
  return a;
}
```

`long long` 也会溢出：`fib(93)` 超过 64 位有符号范围。递归和迭代都绕不开这个上限。

## 4. 分治：二分查找与归并排序

二分查找的递归形式把区间折半：

```c
int bsearch_re(const int a[], int lo, int hi, int key) {
  if (lo > hi) return -1;                 /* 空区间，找不到 */
  int mid = lo + (hi - lo) / 2;           /* 防溢出 */
  if (a[mid] == key) return mid;
  if (a[mid] < key) return bsearch_re(a, mid + 1, hi, key);
  return bsearch_re(a, lo, mid - 1, key);
}
```

`mid = (lo + hi) / 2` 在 `lo`、`hi` 接近 `INT_MAX` 时会溢出，`lo + (hi - lo) / 2` 不会。递归深度 O(log n)，每层只处理一半数据。

归并排序是“先递归排两半，再合并”：

```c
#include <string.h>

void merge(int a[], int lo, int mid, int hi, int tmp[]) {
  int i = lo, j = mid + 1, k = lo;
  while (i <= mid && j <= hi)
    tmp[k++] = a[i] <= a[j] ? a[i++] : a[j++];
  while (i <= mid) tmp[k++] = a[i++];
  while (j <= hi) tmp[k++] = a[j++];
  memcpy(a + lo, tmp + lo, (size_t)(hi - lo + 1) * sizeof a[0]);
}

void mergesort(int a[], int lo, int hi, int tmp[]) {
  if (lo >= hi) return;                   /* 0 或 1 个元素已有序 */
  int mid = lo + (hi - lo) / 2;
  mergesort(a, lo, mid, tmp);
  mergesort(a, mid + 1, hi, tmp);
  merge(a, lo, mid, hi, tmp);
}
```

基准情形是 `lo >= hi`，不是 `lo == hi`：空区间也可能传进来。归并排序的递归深度是 O(log n)，栈帧数远小于元素个数；额外空间 O(n) 来自 `tmp`。`a[i] <= a[j]` 里的等号决定稳定性，写成 `<` 会让相等元素逆序。

## 5. 汉诺塔：递归的经典形态

把 `n` 个盘子从 `from` 移到 `to`，借助 `via`：

```c
void hanoi(int n, char from, char via, char to) {
  if (n == 0) return;                     /* 没有盘子要做 */
  hanoi(n - 1, from, to, via);            /* 上面 n-1 个先挪到 via */
  printf("%d: %c -> %c\n", n, from, to);  /* 最大的盘子直接搬 */
  hanoi(n - 1, via, from, to);            /* 再把 n-1 个挪到 to */
}
```

基准情形是 `n == 0` 而不是 `n == 1`，这样 `n == 1` 也能走同一条路径，不必特判。代价是每层多一次空调用，`2^n - 1` 次移动对应约 `2^(n+1)` 次函数调用。

汉诺塔说明递归的“相信镜子”：不必模拟 `n-1` 个盘子怎么挪，只要保证“借助 `to` 把它们挪到 `via`”这件事成立。移动次数满足 `T(n) = 2T(n-1) + 1`，解得 `T(n) = 2^n - 1`。

## 6. 树上的递归

二叉树天然递归：一棵树是“根 + 左子树 + 右子树”，子树还是树。

```c
struct TreeNode {
  int val;
  struct TreeNode *left, *right;
};

void inorder(const struct TreeNode *t) {
  if (t == NULL) return;      /* 空树 */
  inorder(t->left);
  printf("%d ", t->val);
  inorder(t->right);
}
```

空指针就是树的基准情形。前序、中序、后序的差别只是 `printf` 放在两次递归之间的位置。求高度同理：`1 + max(height(left), height(right))`，空树高度取 0 或 -1 要统一约定。

树的递归深度等于树高。普通二叉搜索树在有序插入时退化成链，深度 O(n)，递归遍历可能栈溢出；平衡树把高度压到 O(log n)。这也说明“递归深度”是算法复杂度的一部分，不能只看时间复杂度。

## 7. 什么时候不该用递归

递归的代价是栈空间和函数调用开销。以下情况优先写迭代：

- 递归深度与输入规模同阶（遍历长链表、按顺序处理百万行数据）。
- 子问题大量重叠且没有记忆化（朴素 `fib`）。
- 语言不保证尾递归优化，而深度又不可控。

C 标准没有“尾调用优化”这一说。`gcc -O2` 常把 `gcd` 这种简单尾递归编译成循环，但换编译器、换优化级别就可能变回真实调用，不能依赖。

### 关键代码 / 命令

```bash
gcc -std=c17 -Wall -Wextra -Wpedantic recursion.c -o recursion
ulimit -s            # 查看栈上限（KB）
```

栈溢出表现为 `Segmentation fault`，用 `ulimit -s` 可以确认是不是栈限制导致的。讲义的示例文件是 `min-re.c`、`sum-re.c`、`fib-re.c`、`gcd-re.c`、`bsearch-re.c`、`mergesort.c`。

## 自测

1. 写 `min_re` 时基准情形写成 `n == 0` 会怎样？
   <details><summary>答案</summary>

   `n == 0` 时会执行 `a[n-1]`，即读 `a[-1]`，越界访问，行为未定义。最小合法输入是 1 个元素，基准情形应为 `n == 1`。

   </details>

2. 为什么朴素 `fib` 递归慢，而 `gcd` 递归不慢？
   <details><summary>答案</summary>

   `fib` 每层分裂成两个子调用，子问题重叠，调用次数指数增长；`gcd` 每层只有一个子调用，规模按余数至少减半，深度 O(log min(a,b))。

   </details>

3. `hanoi(3, 'A', 'B', 'C')` 一共移动几次？函数被调用几次？
   <details><summary>答案</summary>

   移动 `2^3 - 1 = 7` 次。调用次数满足 `C(n) = 2C(n-1) + 1`、`C(0) = 1`，得 `C(n) = 2^(n+1) - 1`，即 15 次。

   </details>

4. 二分查找里 `mid = (lo + hi) / 2` 有什么问题？
   <details><summary>答案</summary>

   `lo + hi` 可能超过 `int` 上限，有符号溢出是未定义行为。写成 `lo + (hi - lo) / 2`，差值不会超过 `hi` 的范围。

   </details>

5. 归并排序的基准情形为什么写 `lo >= hi` 而不是 `lo == hi`？
   <details><summary>答案</summary>

   空区间（`lo > hi`）也可能作为参数出现；只判 `lo == hi` 会继续递归，区间不再缩小，导致无限递归和栈溢出。

   </details>

## 与实验 / 前后讲的关系

递归把第 05 讲的函数调用、第 11 讲的自引用结构体、第 12 讲的链表结点串起来：树的结点就是带两个 `next` 的结构体。第 10 讲的函数指针可以让递归遍历接受 `visit` 回调，把“遍历”和“处理”分开。实验课的复杂度分析会用递归式估算分治算法；调试递归时，栈帧视图和 ASan 的栈溢出报告是最直接的证据。