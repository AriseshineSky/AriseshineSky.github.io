# 06 · 二叉树

**一句话：** 二叉树是"每个结点最多两个孩子"的递归结构，前中后三序的唯一差别是"访问根"放在两次递归的前/中/后；递归好写但吃调用栈，所以中序还要会写"一路压左"的显式栈版，层序要会用数组当队列并先快照 `level_size`；BST 的合法性是**全序**约束（带上下界，且界必须是 `long long`），直径是后序顺手算出的"左右高度之和"的最大值——数的是边，不是点。

> 专栏：[数据结构与算法 · C 实现](/learning/dsa/)
> 代码：[examples/ch06_tree.c](./examples/ch06_tree.c)

## TL;DR

- 二叉树只有 `left`/`right` 两个指针，**链式存储的代价是随机访存**：每次 `node->left` 都可能是一次 cache miss，这一点和数组/哈希表完全相反。下标法（`2i+1` / `2i+2`）只对**完全二叉树**不浪费空间，堆正是靠这个前提用数组存树。
- 三序的代码只差一行：`visit` 在两次递归的**前面**（前序）、**中间**（中序）、**后面**（后序）。所以不要背三个模板，记住那一行放在哪。
- 写递归的第一步是**用一句话说清函数的语义**（"返回以 `node` 为根的子树高度"），返回值就是这句话里的那个量。语义含糊的递归一定写崩——你会开始往函数里塞第二个 `out` 参数来救场。
- 迭代中序 = 手动维护递归的调用栈：**一路压左**，弹栈即访问，然后转右。栈里躺着的都是"路过但还没访问、且左子树已经处理完"的结点。
- 层序的关键是 `level_size = tail - head` 这个**快照**。先记住本轮有几个结点，再固定处理这么多个，本轮新入队的孩子自然留到下一轮。
- BST 要求"**左子树全部 < 根 < 右子树全部**"，不是"左孩子 < 根 < 右孩子"。所以验证必须传上下界；界要用 `long long`（`LLONG_MIN`/`LLONG_MAX`），`int` 初值会被 `INT_MIN` 结点撞穿。
- BST 的另一条等价路线：**中序必定严格递增**。判据是 `prev` 与当前值比较；`[2, 2]` 这种重复值在这条路上会立刻暴露——用 `>=` 判非法，不是 `>`。
- 高度、直径的口径必须先定死：本章的 `height_nodes` 用"**结点数**"（空树 0、单结点 1），而直径用"**边数**"（单结点 0、`[1,2,3]` 直径 2、`[1,2,3,4,5]` 直径 3）。两者靠一句话换算：**路径结点数 = 边数 + 1**，所以 `best = left + right` 直接就是边数。
- 高度必须**后序**算：先拿到左右子树的高度，才能合并出父结点的答案。写成"对每个结点都调一次 `height`"是 O(n²)，链式树上直接超时。

## 本章要回答的问题

1. 二叉树为什么几乎总用链式存储？下标法（`2i+1`）什么时候才可用，堆为什么偏偏用它？
2. 递归三序的代码差别到底在哪一行？为什么 BST 的中序就是升序？
3. "递归函数的语义"具体怎么写？为什么先写语义再写代码能挡掉一大半 bug？
4. 迭代中序为什么要"一路压左"？栈里存的到底是什么？为什么弹出那一刻就可以访问了？
5. 层序怎么保证"一层一层"输出？`level_size` 为什么必须先存下来，不能直接用 `tail - head`？
6. 为什么"左孩子 < 根 < 右孩子"不足以判定 BST？上下界法和中序单调法各自的代价与适用场景？
7. 树高、直径的口径怎么统一？为什么直径要用后序算，O(n²) 的写法错在哪？

## 1. 链式存储与 TreeNode

树和数组、链表最根本的区别是**它是递归定义的**：一棵树 = 一个根 + 两棵子树。这个定义直接翻译成 C 就是自引用结构体：

```c
struct TreeNode {
    int val;
    struct TreeNode *left;
    struct TreeNode *right;
};
```

在 x86-64 上 `sizeof(struct TreeNode) == 24`：`int` 占 4 字节，后面 4 字节填充（因为指针要求 8 字节对齐），两个指针各 8 字节。四百万个结点就是 96 MB——**指针比数据贵 5 倍**，这是二叉树在内存上的第一笔账。

### 为什么不用数组下标

完全二叉树可以用下标法：根存 `a[0]`，结点 `i` 的孩子是 `2i+1` 和 `2i+2`，父亲是 `(i-1)/2`。好处是零指针、连续内存、`.left` 就是一次加法。

但一般二叉树用下标法会**指数级浪费**：一棵 n 个结点的"左斜树"（每个结点只有左孩子）按完全二叉树编号会占到 `2^n - 1` 个槽位，指数爆炸。所以：

| 场景 | 存储 | 理由 |
| --- | --- | --- |
| 任意形状的树（BST、表达式树、目录树） | 链式（`left`/`right`） | 形状任意，数组下标要么浪费要么不存在 |
| 完全二叉树（堆、优先队列、线段树） | 数组下标 | 形状由"完全"保证，`2i+1` 永远合法且不浪费 |

本章全部用链式；下一章的堆会切回数组，那正是"完全二叉树"这个特例的红利。

### 建树、释放与哨兵

LeetCode 用层序序列 + `null` 描述一棵树，本地复现最省事的做法是用 `-1` 当哨兵：

```c
#define NIL (-1)

/* vals 是层序序列，NIL 表示"这个位置没有结点" */
static struct TreeNode *tree_build(const int *vals, int n)
{
    if (n <= 0 || vals[0] == NIL) {
        return NULL;
    }
    struct TreeNode **queue = malloc((size_t)n * sizeof *queue);
    struct TreeNode *root = node_new(vals[0]);
    int head = 0, tail = 0;
    queue[tail++] = root;

    for (int i = 1; i < n && head < tail;) {
        struct TreeNode *cur = queue[head++];      /* 当前待补孩子的结点 */
        if (i < n) { if (vals[i] != NIL) { cur->left = node_new(vals[i]); queue[tail++] = cur->left; } i++; }
        if (i < n) { if (vals[i] != NIL) { cur->right = node_new(vals[i]); queue[tail++] = cur->right; } i++; }
    }
    free(queue);
    return root;
}
```

两点值得记：

- **哨兵值会吃掉一个合法值**。用 `-1` 当空位，就意味着结点值不能是 `-1`。想测 `INT_MIN`，就手工 `node_new(INT_MIN)` 搭，不要走序列。工程上更稳的做法是传 `const int *` 加一个 `bool *is_null`，或者干脆用 `NULL` 指针数组。
- 队列容量取 `n` 就够：每个入队的结点都消耗序列里的一个元素，所以 `tail <= n` 恒成立，不需要动态扩容。

释放必须**后序**——先孩子后自己：

```c
static void tree_free(struct TreeNode *root)
{
    if (root == NULL) { return; }
    tree_free(root->left);
    tree_free(root->right);
    free(root);          /* 顺序反了就是 use-after-free */
}
```

写成先 `free(root)` 再递归孩子，ASan 会在第一次 `root->left` 上当场报 `heap-use-after-free`。另外注意：递归释放的栈深等于树高，左斜树 10^5 个结点就会爆栈（第 6 节细说）。

最后一个新手坑：**LeetCode 已经定义好了 `struct TreeNode`**，你把本章的结构体原样粘进去会得到 `redefinition of 'struct TreeNode'`。本地示例文件里定义它，是为了让 `make ch06_tree` 独立可跑。

## 2. 递归三序与「递归函数的语义」

### 三序只差一行

```c
/* 前序：根 → 左 → 右 */
static void preorder(const struct TreeNode *n, int *out, int *k)
{
    if (n == NULL) { return; }
    out[(*k)++] = n->val;
    preorder(n->left, out, k);
    preorder(n->right, out, k);
}

/* 中序：左 → 根 → 右 */
static void inorder(const struct TreeNode *n, int *out, int *k)
{
    if (n == NULL) { return; }
    inorder(n->left, out, k);
    out[(*k)++] = n->val;      /* 唯一的差别：访问挪到两次递归中间 */
    inorder(n->right, out, k);
}

/* 后序：左 → 右 → 根 */
static void postorder(const struct TreeNode *n, int *out, int *k)
{
    if (n == NULL) { return; }
    postorder(n->left, out, k);
    postorder(n->right, out, k);
    out[(*k)++] = n->val;      /* 访问挪到最后 */
}
```

三个函数结构完全相同，`if (n == NULL) return;` 是**唯一**的终止条件，`n->val` 这一行在三个位置分别对应前/中/后。**记住那一行的位置，不要背代码。**

中序为什么对 BST 是升序？一句话归纳：中序先输出整棵左子树（由归纳假设，升序且全部小于根），再输出根，再输出整棵右子树（升序且全部大于根），拼起来就是升序。反过来，"中序严格递增"也能推出 BST 定义——这就是第 4 节中序单调法的依据。

### 「递归函数的语义」：先写一句话，再写代码

写树递归最容易犯的错是"一边递归一边惦记全局状态"，然后把函数改得四不像。可靠的做法是先给函数写一句**能当合同用**的话：

> `height_nodes(node)` 返回**以 `node` 为根的子树高度（结点数口径）**；`node == NULL` 时为 0，叶子为 1。

这句话里三个信息必须齐全：

1. **参数**是什么（`node` 是子树的根，可以是 `NULL`）；
2. **返回值**是什么（结点数口径的高度，不是"边数"——这两个差一，第 5 节专门算这笔账）；
3. **边界**是什么（空树 = 0）。

有了这句话，函数体只剩机械的两步：写边界，写"用子问题的答案拼出本问题的答案"。以高度为例（`best` 版本见第 5 节，这里先看不带状态的简化版）：

```c
static int height_nodes(const struct TreeNode *node)
{
    if (node == NULL) { return 0; }          /* 边界：与语义里的约定一致 */
    int l = height_nodes(node->left);        /* 子问题：左子树高度 */
    int r = height_nodes(node->right);       /* 子问题：右子树高度 */
    return 1 + (l > r ? l : r);              /* 合并：自己这个结点 + 较高的那支 */
}
```

第 5 节的直径是同一套写法的进阶版：语义从"返回高度"扩成"返回高度**并且**顺手更新全局最大值"，因为直径的答案可能藏在任意一棵子树内部，不能在返回值里只带一个数。

语义写清楚还会顺带暴露两类 bug：

- **返回值口径不一致**。`height_nodes` 空树返回 0、单结点返回 1，这是"结点数"；而直径的公式 `left + right` 给出的是"边数"。两者恰好差一，且这个一被公式吸收了（见第 5 节），所以一旦你把 `height_nodes` 改成边数口径（空树 -1），直径公式就会少 2。
- **把"访问"放错位置**。想求"第 k 小的值"，那必须是中序；想求"自底向上聚合（子树和、直径、是否平衡）"，那必须是后序；想"自顶向下传约束（上下界、路径和）"，那必须是前序。**序 = 信息的流动方向**，选错序就是选错数据流。

### 显式栈：为什么迭代中序要"一路压左"

递归中序的调用栈里存的是什么？把 `inorder(node)` 展开看：

```
inorder(4)
├─ inorder(2)        ← 调用还没返回，4 挂在栈上
│  ├─ inorder(1)     ← 1 挂在栈上
│  │  └─ NULL        ← 返回，1 左子树处理完
│  ├─ visit(1)
│  └─ inorder(NULL)
├─ visit(2)          ← 2 的左子树处理完，可以访问了
└─ inorder(3)
```

规律很清楚：**递归向左走的过程中经过的每个结点，都在等"左子树处理完"这件事**，所以它们必须被记住——这就是栈。于是显式栈版只有三个动作：

1. **一路压左**：`while (cur) { push(cur); cur = cur->left; }`——对应递归里连续向左的调用；
2. **弹栈即访问**：弹出 `cur` 时，它的左子树一定已经处理完（因为我们是从左链上退回来的），所以现在轮到它自己；
3. **转右**：`cur = cur->right`，回到第 1 步——对应递归里的第二次调用 `inorder(node->right)`。

```c
int *inorder_traversal(struct TreeNode *root, int *returnSize)
{
    *returnSize = 0;
    int stack_cap = 16, top = 0;
    struct TreeNode **stack = malloc((size_t)stack_cap * sizeof *stack);
    int out_cap = 16;
    int *out = malloc((size_t)out_cap * sizeof *out);

    struct TreeNode *cur = root;
    while (cur != NULL || top > 0) {          /* 两个条件缺一不可 */
        while (cur != NULL) {                 /* 1. 一路压左 */
            if (top == stack_cap) { stack_cap *= 2; stack = realloc(stack, (size_t)stack_cap * sizeof *stack); }
            stack[top++] = cur;
            cur = cur->left;
        }
        cur = stack[--top];                   /* 2. 弹出 = 左子树走完，访问根 */
        if (*returnSize == out_cap) { out_cap *= 2; out = realloc(out, (size_t)out_cap * sizeof *out); }
        out[(*returnSize)++] = cur->val;
        cur = cur->right;                     /* 3. 转向右子树 */
    }
    free(stack);
    return out;
}
```

`while (cur != NULL || top > 0)` 里的两个条件各管一段：`cur != NULL` 负责"还有左链可压"，`top > 0` 负责"还有祖先没访问"。少写第二个，右子树一空就提前退出；少写第一个，根为空时进不去循环。

拿 `[4,2,6,1,3]` 走一遍：

| 步 | 动作 | 栈（底→顶） | 输出 |
| --- | --- | --- | --- |
| 1 | 压 4、2、1 | 4 2 1 | — |
| 2 | 弹 1，转右（空） | 4 2 | 1 |
| 3 | 弹 2，压 3 | 4 3 | 1 2 |
| 4 | 弹 3 | 4 | 1 2 3 |
| 5 | 弹 4，压 6 | 6 | 1 2 3 4 |
| 6 | 弹 6 | — | 1 2 3 4 6 |

复杂度：每个结点入栈一次、出栈一次，时间 O(n)；栈深 = 树高 h，空间 O(h)。递归版也是 O(h)，但**用的是系统调用栈**，且每帧还有返回地址和保存寄存器，链式树上 h = n 时两者都会崩，只是显式栈崩得更晚、更容易改成动态扩容。

顺带记住另外两序的迭代写法，面试常问：

- **前序**：弹栈即访问，然后**先压右、后压左**（栈是反的，这样左孩子先出）。
- **后序**：需要额外记住"上一个访问的结点"来判断右子树是否已处理，或者用"根右左"的前序变体再反转结果。这两个都比中序麻烦，能用递归就用递归。

## 3. 层序遍历与数组队列

层序 = BFS。模板只有五行，但**分层**那个细节是全部考点：

```c
int **level_order(struct TreeNode *root, int *returnSize, int **returnColumnSizes)
{
    *returnSize = 0;
    *returnColumnSizes = NULL;
    if (root == NULL) { return NULL; }         /* 空树：三个出参都要交代清楚 */

    int q_cap = 16, head = 0, tail = 0;
    struct TreeNode **queue = malloc((size_t)q_cap * sizeof *queue);
    queue[tail++] = root;

    int row_cap = 0;
    int **levels = NULL;
    int *cols = NULL;

    while (head < tail) {
        int level_size = tail - head;          /* ← 快照：本轮就处理这么多 */
        int *row = malloc((size_t)level_size * sizeof *row);

        for (int i = 0; i < level_size; i++) {
            struct TreeNode *node = queue[head++];
            row[i] = node->val;
            if (node->left != NULL) {
                if (tail == q_cap) { q_cap *= 2; queue = realloc(queue, (size_t)q_cap * sizeof *queue); }
                queue[tail++] = node->left;
            }
            if (node->right != NULL) {
                if (tail == q_cap) { q_cap *= 2; queue = realloc(queue, (size_t)q_cap * sizeof *queue); }
                queue[tail++] = node->right;
            }
        }

        if (*returnSize == row_cap) {          /* 行指针数组 + 列计数一起扩容 */
            row_cap = row_cap ? row_cap * 2 : 4;
            levels = realloc(levels, (size_t)row_cap * sizeof *levels);
            cols = realloc(cols, (size_t)row_cap * sizeof *cols);
        }
        levels[*returnSize] = row;
        cols[*returnSize] = level_size;
        (*returnSize)++;
    }

    free(queue);
    *returnColumnSizes = cols;
    return levels;
}
```

### `level_size` 为什么必须先存下来

如果写成 `for (int i = 0; i < tail - head; i++)`，那么循环条件里的 `tail - head` 会**随着新孩子入队而变大**：第 1 轮从 1 个结点开始，处理根时把两个孩子塞进队列，条件变成 `i < 2`，于是同一轮里把第二层也吃了——最后退化成"一个超长的单层"，分层信息全丢。

先写 `int level_size = tail - head;` 就是给本轮拍一张照片：本轮的世界里只有这 `level_size` 个结点，新入队的 `[tail, ...)` 属于下一轮。这是 BFS 分层、右视图、每层最大值、锯齿遍历等一系列题的**同一个开关**。

### 为什么是数组队列而不是环形队列

`head`/`tail` 都只增不减，队列的"有效区间"是 `[head, tail)`。这看起来浪费前面已经出队的位置，但层序的队列长度上界是"相邻两层结点数之和" ≤ n，按 n 给容量（或用 `realloc` 翻倍）完全可以接受，代码还少一半。

环形队列（`head = (head + 1) % cap`）适合**长期运行**的队列，比如滑动窗口、任务调度、生产者/消费者——那些场景里队列会跑几百万轮，不能一直往后长。层序只跑 n 步，不值得为复用空间付出取模和"满/空判别"的复杂度。

### C 里 `int **` + `returnColumnSizes` 的内存形状

LeetCode 的 C 接口没有 vector，二维数组要拆成三件套返回，形状是这样的：

```
levels ──> [ ● , ● , ● ]        行指针数组，*returnSize = 3
             |   |   |
             v   v   v
           [3] [9,20] [15,7]     每行独立 malloc，长度可以不同
cols ────> [1, 2, 2]            *returnColumnSizes 指向它
```

由此推出几条硬规矩：

- 每一行**单独 `malloc`**，不能指望 `levels` 是一块 `n × n` 的连续内存；
- `*returnColumnSizes` 的类型是 `int **`——你要把 `cols` 这个指针**写进调用方的指针**，所以是二级指针；
- 空树时三个出参都要写：`*returnSize = 0`、`*returnColumnSizes = NULL`、`return NULL`。少写 `*returnColumnSizes`，评测机会去读一个未初始化指针，直接崩或随机错；
- 调用方释放要**逐行 free 再 free 行指针**（示例里的 `levels_free`），顺序反过来就是泄漏。

## 4. BST 的定义与验证：上下界法 vs 中序单调法

### 定义是全序，不是父子

> 二叉搜索树：对**每个**结点 `x`，其左子树中所有结点的值 **严格小于** `x->val`，右子树中所有结点的值 **严格大于** `x->val`。

注意"**所有**"和"**子树**"这两个词。很多人的实现是这样的：

```c
/* 错：只比较父子 */
static bool bad_is_bst(const struct TreeNode *n)
{
    if (n == NULL) { return true; }
    if (n->left  && n->left->val  >= n->val) { return false; }
    if (n->right && n->right->val <= n->val) { return false; }
    return bad_is_bst(n->left) && bad_is_bst(n->right);
}
```

对下面这棵树，它返回 `true`，但答案应该是 `false`：

```
        5
       / \
      1   6
         /
        4        ← 4 是 6 的左孩子（4 < 6，父子关系合法）
```

`4` 确实小于它的父亲 `6`，但 `4` 在 `5` 的**右子树**里，必须大于 `5`。父子比较看不到"祖先"这个维度，所以它只能验证"局部有序"，而 BST 要的是"**全局有序**"。

这就是为什么 LC 98 的正确解法必须**把祖先的约束一路传下去**。

### 上下界法：把允许区间作为参数

递归时给每个子树带一个开区间 `(low, high)`：左子树的上界收紧成当前值，右子树的下界收紧成当前值。

```c
#include <stdbool.h>
#include <limits.h>

static bool check(const struct TreeNode *node, long long low, long long high)
{
    if (node == NULL) { return true; }                 /* 空树合法 */
    if ((long long)node->val <= low || (long long)node->val >= high) {
        return false;                                  /* 开区间，等于也算违规 */
    }
    return check(node->left,  low,  node->val) &&
           check(node->right, node->val, high);
}

bool isValidBST(struct TreeNode *root)
{
    return check(root, LLONG_MIN, LLONG_MAX);
}
```

三个容易写错的点：

1. **界必须是 `long long`**。若写成 `check(root, INT_MIN, INT_MAX)` 并把参数声明为 `int`，那么一个单结点 `INT_MIN` 的树会被判为非法：`INT_MIN <= INT_MIN` 成立，直接 `return false`。正确解法的初值必须**严格小于任何 `int`**，`LLONG_MIN`/`LLONG_MAX` 正好满足。示例里专门测了 `10 / (INT_MIN) / (INT_MAX)` 这棵树。
2. **比较前先转宽**。`node->val` 是 `int`，`low`/`high` 是 `long long`，C 的整型提升会把它抬到 `long long`，不会溢出；但如果你写成 `int` 版再想"手动判断边界"，很容易在 `node->val - 1` 这种地方溢出成 UB。
3. **左右界的更新方向别搞反**：走左时改的是 `high`（上界），走右时改的是 `low`（下界）。写反了单结点都能过、多层就错。

上下界法的优点是**能早停**（一发现违规立刻返回），而且天然处理"值域互不相同"之外的语义——你想允许相等，就把 `<=`/`>=` 改成 `<`/`>`，规则明确。

### 中序单调法：BST ⇔ 中序严格递增

因为中序是"左 → 根 → 右"，而 BST 又要求左 < 根 < 右，归纳可得：**树是 BST 当且仅当中序序列严格递增**。于是验证变成"扫一遍中序，检查相邻是否递增"：

```c
static bool inorder_check(const struct TreeNode *node, const struct TreeNode **prev)
{
    if (node == NULL) { return true; }

    if (!inorder_check(node->left, prev)) { return false; }

    if (*prev != NULL && (*prev)->val >= node->val) {   /* 必须严格递增 */
        return false;
    }
    *prev = node;                                       /* 记住"上一个访问的结点" */

    return inorder_check(node->right, prev);
}

bool isValidBST(struct TreeNode *root)
{
    const struct TreeNode *prev = NULL;
    return inorder_check(root, &prev);
}
```

`prev` 必须是**指针的指针**（或者说"跨递归共享的可变状态"）：中序里访问顺序是全局的，每层递归都要读写同一个 `prev`。这是"递归里带状态"的正当用法——语义仍然是"检查以 `node` 为根的子树内部是否递增，并把 `prev` 推进到最后一个访问的结点"。

两法对比：

| 维度 | 上下界法 | 中序单调法 |
| --- | --- | --- |
| 时间 | O(n)，可早停 | O(n)，也能早停 |
| 空间 | O(h) 调用栈 | O(h) 调用栈（迭代版同） |
| 代码量 | 少（两个参数） | 少（一个 `prev`） |
| 额外好处 | 直接体现定义，改严格/非严格只改一个字符 | 顺手得到"有序序列"，可复用到"第 k 小""转有序数组" |
| 坑 | 界必须是 `long long` | `prev` 的初值必须是 `NULL`，且比较用 `>=` 判非法 |

LC 98 还有第三种写法：**Morris 中序**，用叶子结点的空右指针临时指回祖先，空间 O(1)。代价是会改树结构，必须在遍历结束时恢复，代码量大且容易写错——竞赛里值得，面试里写上下界法更稳。

**重复值**是这里的分水岭。LC 98 的约定是"严格 BST"，所以 `[2, 2]` 必须返回 `false`。如果你的业务允许重复（multiset BST），必须先定"重复值放左边还是右边"，再把判据改成 `>` / `<`。**先定约定再写代码**，否则你会写出"插入允许相等、验证不允许"的自相矛盾实现。

## 5. 高度的后序计算与直径（边数 vs 结点数）

### 先把口径钉死

"高度"这个词在中文教材里有两种常见定义，差一：

| 说法 | 空树 | 单结点（叶子） | `[1,2,3]`（根 1，两孩子） | 用途 |
| --- | --- | --- | --- | --- |
| 高度 = **结点数**（本章 `height_nodes`，也是 LC 104 `maxDepth`） | 0 | 1 | 2 | 树高、平衡判定、层数 |
| 高度 = **边数**（图论口径） | -1 | 0 | 1 | 与"路径长度"同一量纲 |
| 深度（根为第 0 层） | — | 0 | 1 | 自顶向下传层号 |

两种定义都对，但**必须全程只用一种**，并且在"换算"的地方一次算清。本章示例选**结点数**，因为递推式最干净：

```text
height_nodes(NULL) = 0
height_nodes(叶子) = 1                 # 1 + max(0, 0)
height_nodes(父)   = 1 + max(左, 右)    # 每个结点给自己记一个"点"
```

而 LC 543 的直径数的是**边数**：单结点 0、空树 0、`[1,2,3]` 是 2。

两者靠一句话对上：**路径的结点数 = 边数 + 1**。所以"经过结点 v 的路径"有 `left + right + 1` 个结点，也就是 `left + right` 条边。于是直径的公式里**不需要任何 +1/-2 修正**：

```
直径(边数) = max over 所有结点 v  ( height_nodes(v->left) + height_nodes(v->right) )
```

验证三个边界：单结点 `0 + 0 = 0` ✓；`[1,2,3]` 的根 `1 + 1 = 2` ✓；空树没有结点可枚举，答案是 0（`best` 初值就是 0）✓。

这也是最容易翻车的地方：如果你把 `height` 改成"边数"口径（空树 -1、叶子 0），同一个公式就得写成 `left + right + 2`，少这个 2 就全错；反过来，把结点数口径的高度拿去当"路径长度"用，会稳定多算一。**先定口径，再写公式，最后用单结点/空树各验一次。**

### 直径 = 每个结点上"左右高度之和"的最大值

关键观察：任意一条路径都有一个**最高点**（离根最近的那个结点），在最高点处，路径被拆成"向左下走"和"向右下走"两段，经过的边数分别是 `l` 和 `r`，总长 `l + r`。而 `l` 正是"左子树里最深的那个叶子到左孩子的边数 + 1"，在结点数口径下就等于 `height_nodes(v->left)`——**口径的那一次换算，就发生在这里**。

于是有两种写法：

**错法（O(n²)）**：对每个结点各调一次 `height`。

```c
static int slow_diameter(const struct TreeNode *n, int *dummy)
{
    if (n == NULL) { return 0; }
    int l = slow_diameter(n->left, dummy);
    int r = slow_diameter(n->right, dummy);
    int through = height_nodes(n->left, dummy) + height_nodes(n->right, dummy);
    return max3(through, l, r);
}
```

`height` 是 O(子树大小)，外层又遍历所有结点，总代价 `Σ subtree_size(v) = O(n·h)`：平衡树 O(n log n)，**左斜树 O(n²)**。10^5 的链式树直接超时。

**正法（O(n) 后序）**：高度只算一次，算的过程中顺手更新最大值。

```c
static int height_nodes(const struct TreeNode *node, int *best)
{
    if (node == NULL) { return 0; }

    int left  = height_nodes(node->left,  best);   /* 后序：先拿子树答案 */
    int right = height_nodes(node->right, best);

    if (left + right > *best) { *best = left + right; }  /* 以本结点为最高点的边数 */
    return 1 + (left > right ? left : right);            /* 返回给父亲用：结点数口径 */
}
```

一个函数同时干两件事：**返回**"我这棵子树的高度"给父亲，**写 `best`** 记录"以我为最高点的路径长度"。这两件事的语义不冲突，因为它们服务不同的消费者——返回值服务祖先，`best` 服务全局。这正是"递归函数语义"要写清的地方：语义是"返回高度，并更新 `best`"，不是"返回直径"。

为什么必须后序？因为 `left + right` 依赖两个子树的完整高度，**子问题的答案必须先到手**。前序/中序都会在拿到右子树高度之前就想算 `left + right`，只能靠"再递归一次"补救，那就退回 O(n²) 了。

同族题都是这个模板：

- **平衡二叉树**（LC 110）：后序返回高度，一旦发现 `|l - r| > 1` 就返回 `-1` 当"已不平衡"的哨兵，O(n) 且能剪枝。
- **二叉树的最大路径和**（LC 124）：后序返回"从本结点往下走的最大单边贡献"（负数就剪成 0），`best` 记 `node->val + l + r`。口径从"边数"换成"值之和"。
- **二叉树的坡度**（LC 563）：后序返回子树和，`best` 累加 `|l - r|`。

## 6. 易错点：空树、单结点、重复值、递归深度

**空树（`root == NULL`）**——几乎所有树题的隐藏用例：

- `inorderTraversal(NULL, &n)` 要 `n = 0` 且返回可 `free` 的值（`NULL` 或空数组，别返回未初始化指针）；
- `levelOrder` 要同时写 `*returnSize = 0`、`*returnColumnSizes = NULL`、`return NULL`；
- `isValidBST(NULL)` 是 **`true`**（空树是 BST，写成 `false` 直接挂）；
- `diameterOfBinaryTree(NULL)` 是 `0`；
- 高度/最小深度等题，空树的口径要先查题面。

**单结点**——口径差一的照妖镜：

- 直径 0（边数）而不是 1；
- 高度 0（边数）或 1（结点数），选一个；
- 层序是一行一列 `[[x]]`，不是 0 行；
- BST 一定合法（哪怕值是 `INT_MIN` 或 `INT_MAX`）。

**重复值**——BST 定义的隐含分歧：

- LC 98 要求严格：`[2,2]`、`[2,null,2]` 都非法，判据用 `>=` / `<=`；
- 允许重复的 BST 必须先定"重复值往左还是往右"，否则插入和查找的路径会不一致；
- 中序单调法如果写成 `prev->val > node->val` 才报错，就会把 `[2,2]` 判成合法。

**递归深度**——链式树是退化的链表：

- n = 10^5 的左斜树，递归深度就是 10^5。Linux 默认栈 8 MB，每帧几十字节到上百字节，通常在 10^5 量级就会 `SIGSEGV`；开了 ASan 之后每帧更大，问题来得更早；
- 所以"能写迭代就写迭代"在中序/前序上是划算的（第 2 节的显式栈），后序迭代麻烦一点但也可做；
- `tree_free` 也是递归的，释放一棵深树同样会爆栈——工程代码里要改成显式栈或线索化。

**其它常踩的坑**：

- `malloc` 后忘记把 `left`/`right` 置 `NULL`：野指针，遍历时随机崩。用 `calloc` 或 `node_new` 统一初始化。
- `free` 顺序：先孩子后自己（后序）。反过来 ASan 立刻报 `heap-use-after-free`。
- 层序的 `level_size` 不快照：一层变一锅粥（第 3 节）。
- `int **` 逐行 `malloc` 却只 `free(levels)`：每行都泄漏。
- 建树哨兵 `-1` 与真实值 `-1` 混淆：换哨兵或换接口。
- `height` 里 `l + r` 用 `int`：n 到 10^5 时高度也就 10^5，不会溢出；但 LC 124 的"值之和"会溢出 `int`，那题要用 `long long` 或按题面约束处理。
- 递归函数带 `static` 全局变量存 `prev`/`best`：多线程、多次调用之间不隔离。单文件示例没问题，工程里要改成参数传递。

## LeetCode 实战

四道题对应本章四条主线：LC 94 是显式栈（迭代中序），LC 102 是数组队列 + C 的二维返回，LC 98 是上下界（顺带说清"父子比较为什么不够"），LC 543 是后序 + 口径。

> 注意：LeetCode 的 C 环境**已经定义了 `struct TreeNode`**，下面代码里不要重复定义；本地示例文件 `ch06_tree.c` 才需要自己定义。

### LC 94 · 二叉树的中序遍历（简单）

**题意**：给二叉树根结点，返回它的**中序**遍历（左 → 根 → 右）结果数组。结点数 `[0, 100]`，`-100 <= val <= 100`。要求用迭代写（面试默认加这一条）。

**思路**：显式栈模拟递归，三个动作——一路压左、弹栈访问、转右。用 `cur` 表示"当前要处理的子树根"，`cur != NULL` 时压栈并向左下探；`cur == NULL` 时说明左链到底了，弹栈访问，然后去右子树。循环条件必须同时写 `cur != NULL || top > 0`。

**复杂度**：时间 O(n)（每个结点进出栈各一次），空间 O(h)（栈深 = 树高，最坏 n）。

```c
#include <stdlib.h>

int *inorderTraversal(struct TreeNode *root, int *returnSize)
{
    *returnSize = 0;

    int cap = 16;
    int top = 0;
    struct TreeNode **stack = malloc((size_t)cap * sizeof *stack);
    int out_cap = 16;
    int *out = malloc((size_t)out_cap * sizeof *out);
    if (stack == NULL || out == NULL) {   /* 本地跑要判，LeetCode 上可省 */
        free(stack);
        free(out);
        return NULL;
    }

    struct TreeNode *cur = root;
    while (cur != NULL || top > 0) {
        while (cur != NULL) {            /* 一路压左 */
            if (top == cap) {
                cap *= 2;
                struct TreeNode **grown = realloc(stack, (size_t)cap * sizeof *stack);
                if (grown == NULL) { free(stack); free(out); return NULL; }
                stack = grown;
            }
            stack[top++] = cur;
            cur = cur->left;
        }
        cur = stack[--top];              /* 左子树走完，访问根 */
        if (*returnSize == out_cap) {
            out_cap *= 2;
            int *grown = realloc(out, (size_t)out_cap * sizeof *out);
            if (grown == NULL) { free(stack); free(out); return NULL; }
            out = grown;
        }
        out[(*returnSize)++] = cur->val;
        cur = cur->right;                /* 转右子树 */
    }

    free(stack);
    if (*returnSize == 0) { free(out); return NULL; }  /* 空树 */
    return out;
}
```

**易错点**：

- **循环条件只写 `cur != NULL`**：右子树为空时提前退出，只输出左链；只写 `top > 0` 则空树进不去（其实空树无所谓，但根非空时第一次进不去）。
- **弹栈后忘记 `cur = cur->right`**：死循环，一直弹同一个结点。
- 空树返回 `NULL` 但 `*returnSize` 忘记置 0，评测机按随机长度读。
- 输出数组用固定 `int out[100]` 在本地能过，在 LeetCode 上要 `malloc`（返回的指针不能指向栈）。
- 递归版三行就能过本题，但面试官问"迭代"时不要拿递归糊弄；反过来，别在栈深 10^5 的树上用递归。

### LC 102 · 二叉树的层序遍历（中等）

**题意**：返回**按层**分组的结点值，即 `int **`，第 i 行是第 i 层的值，`*returnColumnSizes[i]` 给出该行长度。

**思路**：数组队列 + `level_size` 快照。每轮开始先 `level_size = tail - head`，然后只处理这么多结点，把它们的孩子追加到 `tail` 之后。每层单独 `malloc` 一行，行指针数组和列计数数组一起翻倍扩容。

**复杂度**：时间 O(n)，空间 O(w)，w 是最大层宽（队列 + 当前行），最坏 O(n)（完全二叉树最后一层约 n/2）。

```c
#include <stdlib.h>

int **levelOrder(struct TreeNode *root, int *returnSize, int **returnColumnSizes)
{
    *returnSize = 0;
    *returnColumnSizes = NULL;
    if (root == NULL) {
        return NULL;
    }

    int q_cap = 16;
    int head = 0;
    int tail = 0;
    struct TreeNode **queue = malloc((size_t)q_cap * sizeof *queue);
    if (queue == NULL) { return NULL; }
    queue[tail++] = root;

    int row_cap = 0;
    int **levels = NULL;
    int *cols = NULL;

    while (head < tail) {
        int level_size = tail - head;              /* 关键：快照 */
        int *row = malloc((size_t)level_size * sizeof *row);
        if (row == NULL) { break; }                /* 简化处理 */

        for (int i = 0; i < level_size; i++) {
            struct TreeNode *node = queue[head++];
            row[i] = node->val;
            if (node->left != NULL) {
                if (tail == q_cap) {
                    q_cap *= 2;
                    struct TreeNode **grown = realloc(queue, (size_t)q_cap * sizeof *queue);
                    if (grown == NULL) { free(row); free(queue); return NULL; }
                    queue = grown;
                }
                queue[tail++] = node->left;
            }
            if (node->right != NULL) {
                if (tail == q_cap) {
                    q_cap *= 2;
                    struct TreeNode **grown = realloc(queue, (size_t)q_cap * sizeof *queue);
                    if (grown == NULL) { free(row); free(queue); return NULL; }
                    queue = grown;
                }
                queue[tail++] = node->right;
            }
        }

        if (*returnSize == row_cap) {
            row_cap = row_cap ? row_cap * 2 : 4;
            int **grown_levels = realloc(levels, (size_t)row_cap * sizeof *levels);
            if (grown_levels == NULL) { free(row); free(queue); return NULL; }
            levels = grown_levels;
            int *grown_cols = realloc(cols, (size_t)row_cap * sizeof *cols);
            if (grown_cols == NULL) { free(row); free(queue); return NULL; }
            cols = grown_cols;
        }
        levels[*returnSize] = row;
        cols[*returnSize] = level_size;
        (*returnSize)++;
    }

    free(queue);
    *returnColumnSizes = cols;
    return levels;
}
```

**易错点**：

- **`level_size` 不快照**：见第 3 节，所有层会粘成一层。
- **`*returnColumnSizes` 忘记赋值**：LeetCode 读未初始化指针。它是 `int **`，要写 `*returnColumnSizes = cols;`。
- **行列混淆**：`returnSize` 是**行数**（层数），`returnColumnSizes` 是每行**列数**。名字很像，别写反。
- **每行 `malloc` 长度写成 `n`**：能过但浪费；按 `level_size` 分配更准确，也顺便检验你真的分好层了。
- **空树返回 `malloc(0)`**：`*returnSize = 0` 时返回 `NULL` 最干净；返回非空指针也可以，但别让 `*returnSize` 与内容不一致。
- **释放**：LeetCode 帮你释放，本地测试要逐行 `free` 再 `free(levels)`。
- 队列用 `head`/`tail` 单调递增，别在出队时把 `head` 归零或 `memmove`——那是 O(n) 的额外开销。

### LC 98 · 验证二叉搜索树（中等）

**题意**：判断一棵树是否是**严格** BST：左子树所有值 < 根 < 右子树所有值。结点数 `[1, 10^4]`，`-2^31 <= val <= 2^31 - 1`。

**为什么单纯比较父子不够**：

```
        5
       / \
      1   6
         /
        4
```

对每条父子边检查都成立（`1 < 5`、`6 > 5`、`4 < 6`），但 `4` 位于 `5` 的右子树里，必须 `> 5`——**BST 是"与所有祖先"的关系，不是"与父亲"的关系**。父子比较只能发现"局部逆序"，发现不了"跨越祖先的逆序"。同理，下面这棵树对父子检查也合法，但整体非法：

```
        10
       /
      5
       \
        12     ← 12 > 5，但 12 > 10 且位于左子树
```

结论：正确实现必须让每个结点知道"我的值允许落在哪个开区间"，这个区间只能由祖先一路上收紧得到——这就是上下界法。

**思路**：`check(node, low, high)` 表示"以 `node` 为根的子树，所有值必须落在开区间 `(low, high)` 内"。走左子树时 `high = node->val`，走右子树时 `low = node->val`。初值用 `LLONG_MIN`/`LLONG_MAX`（`long long`），避免 `INT_MIN` 结点被初值撞死。

**复杂度**：时间 O(n)（每个结点一次，可早停），空间 O(h) 递归栈。

```c
#include <stdbool.h>
#include <limits.h>

static bool check(const struct TreeNode *node, long long low, long long high)
{
    if (node == NULL) {
        return true;                                  /* 空树合法 */
    }
    if ((long long)node->val <= low || (long long)node->val >= high) {
        return false;                                 /* 开区间：相等也非法 */
    }
    return check(node->left,  low,  node->val) &&     /* 左：收紧上界 */
           check(node->right, node->val, high);       /* 右：收紧下界 */
}

bool isValidBST(struct TreeNode *root)
{
    return check(root, LLONG_MIN, LLONG_MAX);
}
```

等价的**中序单调**写法（面试里可以作为第二种解法说出）：

```c
static bool inorder_check(const struct TreeNode *node, const struct TreeNode **prev)
{
    if (node == NULL) { return true; }

    if (!inorder_check(node->left, prev)) { return false; }
    if (*prev != NULL && (*prev)->val >= node->val) { return false; }
    *prev = node;
    return inorder_check(node->right, prev);
}

bool isValidBST2(struct TreeNode *root)
{
    const struct TreeNode *prev = NULL;
    return inorder_check(root, &prev);
}
```

**易错点**：

- **只比较父子**：本节开头那两棵树都会误判为合法，这是本题第一大坑。
- **界用 `int`**：`INT_MIN`/`INT_MAX` 作初值时，值为 `INT_MIN` 的结点会被判非法（`<= low` 成立）。必须 `long long` + `LLONG_MIN`/`LLONG_MAX`。
- **区间写成闭区间**：`node->val < low || node->val > high` 会放过重复值，`[2,2]` 被判合法。LC 98 要求严格。
- **左右界更新写反**：左子树本该收紧 `high`。
- **`prev` 用值类型而不是指针**：递归里的 `prev` 必须是共享状态（`const struct TreeNode **`），用局部 `int prev` 每层都重置，校验形同虚设。
- **`prev` 初值给 0 当"没有前驱"**：0 是合法结点值，必须用 `NULL` 指针区分。
- 结点数 10^4：递归深度最坏 10^4，多数环境安全；如果换成 10^5 的链，要改迭代中序。
- 用静态全局 `prev`：多次调用之间不重置，评测机连续跑多个用例就会错。

### LC 543 · 二叉树的直径（简单）

**题意**：返回树中任意两结点间最长路径的**边数**。注意路径不一定经过根。

**思路**：后序求高度（结点数口径：空树 0、单结点 1），在"向上返回高度"的同时用 `best` 记录"以本结点为最高点的路径边数 = 左高 + 右高"。因为任何路径都有唯一的最高点，所以扫一遍所有结点就覆盖了所有路径。那个 `+1` 已经被"路径结点数 = 边数 + 1"这个换算吃掉了，代码里不用再补。

**复杂度**：时间 O(n)（每个结点访问一次），空间 O(h) 递归栈（最坏 n）。

```c
static int height_nodes(const struct TreeNode *node, int *best)
{
    if (node == NULL) {
        return 0;                          /* 空树：0 个结点 */
    }
    int left  = height_nodes(node->left,  best);
    int right = height_nodes(node->right, best);
    if (left + right > *best) {
        *best = left + right;              /* 穿过本结点的最长路径（边数） */
    }
    return 1 + (left > right ? left : right);
}

int diameterOfBinaryTree(struct TreeNode *root)
{
    int best = 0;                          /* 空树 / 单结点都是 0 条边 */
    height_nodes(root, &best);
    return best;
}
```

**易错点**：

- **答案返回高度而不是 `best`**：`height_nodes(root, &best)` 的返回值是"整棵树的高度"，不是直径。直径可能藏在某棵子树内部（示例里的 `[1,2,null,3,4,5,null]` 就是这种：根左右高度只给出 2，真答案 3）。
- **口径混用**：如果改写成 `if (left + right + 1 > *best)`（把公式当"结点数"用），单结点会输出 1 而不是 0，整棵树都多一。先用单结点和空树验一次。
- **对每个结点重算高度**：O(n²)，链式树超时（第 5 节）。
- **`best` 用值传递**：递归里必须传指针（`int *best`）或返回结构体，否则每层一个副本，更新丢失。
- **空树**：`height_nodes(NULL, &best)` 返回 0，`best` 保持 0，正确；但如果你在 `main` 里忘了初始化 `best`，空树会返回垃圾值。
- 直径路径的两端一定是叶子（除非树只有一个结点），可以用这一点自查答案：答案 ≥ 任意叶子的深度。

## 复杂度账本

n 为结点数，h 为树高（链式树最坏 h = n），w 为最大层宽。

| 操作 / 题目 | 时间 | 空间 | 备注 |
| --- | --- | --- | --- |
| 前序 / 中序 / 后序（递归） | O(n) | O(h) 系统栈 | 三序只差一行 |
| 中序（显式栈迭代） | O(n) | O(h) 堆上栈 | 每结点进出栈各一次 |
| 前序（迭代，先压右后压左） | O(n) | O(h) | 弹栈即访问 |
| 后序（迭代） | O(n) | O(h) | 需 `last` 指针或反转结果 |
| 中序（Morris） | O(n) | O(1) | 临时改右指针，结束要恢复 |
| 层序（数组队列） | O(n) | O(w) 队列 + O(n) 输出 | 每轮快照 `level_size` |
| 树高（后序） | O(n) | O(h) | 结点数口径：空树 0、单结点 1 |
| 直径（后序，一次遍历） | O(n) | O(h) | `best = max(l + r)` |
| 直径（每结点重算高度） | O(n·h) → 左斜树 O(n²) | O(h) | 反面教材 |
| 建树（层序数组 + 队列） | O(n) | O(n) 队列 | 队列容量取 n 足够 |
| 释放整棵树（后序递归） | O(n) | O(h) | 深树会爆栈 |
| BST 验证（上下界） | O(n) | O(h) | 可早停 |
| BST 验证（中序单调） | O(n) | O(h) | 顺带得到有序序列 |
| BST 验证（Morris） | O(n) | O(1) | 实现复杂度高 |
| LC 94 中序遍历 | O(n) | O(n) 输出 + O(h) 栈 | 输出本身占 O(n) |
| LC 102 层序遍历 | O(n) | O(w) 队列 + O(n) 输出 | `int **` 每行独立 `malloc` |
| LC 98 验证 BST | O(n) | O(h) | 界必须 `long long` |
| LC 543 直径 | O(n) | O(h) | 返回边数 |

## 自测

1. 一棵 7 个结点的满二叉树，前序是 `[1,2,4,5,3,6,7]`、中序是 `[4,2,5,1,6,3,7]`。后序是什么？如果只给前序和后序，能唯一确定这棵树吗？
   <details><summary>答案</summary>

   后序是 `[4,5,2,6,7,3,1]`：前序的根是 1，中序里 1 左边 `[4,2,5]` 是左子树、右边 `[6,3,7]` 是右子树，递归下去即可。**前序 + 后序不能唯一确定**：一棵"只有左孩子 2"的树和"只有右孩子 2"的树，前序都是 `[1,2]`、后序都是 `[2,1]`，无法区分。前序/后序 + 中序才能唯一重建，因为中序提供了"根的左边有几个结点"这个唯一的划分信息。

   </details>

2. 迭代中序里如果把 `while (cur != NULL || top > 0)` 改成 `while (cur != NULL)`，哪类输入会出错？改成 `while (top > 0)` 呢？
   <details><summary>答案</summary>

   只留 `cur != NULL`：凡是"某个结点有左子树但没有右子树"的树都会提前结束。例如 `[2,1]`：先压 2、1，弹 1 输出，`cur = 1->right = NULL`，此时栈里还有 2，但 `cur == NULL` 使外层循环退出，只输出 `[1]`。只留 `top > 0`：空树时栈为空、不进循环（结果正确，但纯属巧合）；根非空时首轮 `cur = root` 不为空而 `top == 0`，直接跳过，输出空数组——全错。两个条件分别对应"还有左链可压"和"还有祖先没访问"，缺一不可。

   </details>

3. 层序遍历里，如果把 `int level_size = tail - head;` 删掉，循环写成 `for (int i = head; i < tail; i++)`，会发生什么？用 `[3,9,20,null,null,15,7]` 举例说明。
   <details><summary>答案</summary>

   循环边界 `tail` 在循环体内会随着孩子入队而增长，于是同一轮会把子结点也处理掉。第 1 轮开始 `head = 0`、`tail = 1`，处理 3 时把 9、20 入队使 `tail = 3`，条件变成 `i < 3`，于是 9、20 也在同一轮被处理，并把 15、7 入队使 `tail = 5`……最终得到一个 `[[3,9,20,15,7]]` 的单层数组，分层信息彻底丢失。`level_size` 快照的作用就是"用本轮开始时的边界冻结循环次数"。

   </details>

4. 判断 BST 时，为什么 `check(root, INT_MIN, INT_MAX)` 用 `int` 参数会错？给一个必然失败的具体输入。
   <details><summary>答案</summary>

   单结点 `[INT_MIN]`：调用 `check(root, INT_MIN, INT_MAX)`，判据 `node->val <= low` 即 `INT_MIN <= INT_MIN` 成立 → 返回 `false`，但正确答案是 `true`。根因是"开区间的端点必须严格小于/大于所有合法值"，而 `INT_MIN` 本身就是合法值，无法用 `int` 表达"比 INT_MIN 还小"。改成 `long long` + `LLONG_MIN`/`LLONG_MAX` 即可（64 位下 `LLONG_MIN < INT_MIN` 恒成立）。同理 `[INT_MAX]` 会撞上界。

   </details>

5. 中序单调法验证 BST 时，`prev` 的初值是 `NULL`，判据是 `(*prev)->val >= node->val`。如果改成 `>` 会漏掉什么输入？如果 `prev` 用局部变量（每层各一份）又会怎样？
   <details><summary>答案</summary>

   改成 `>` 会漏掉重复值：`[2,2]` 的中序是 `[2,2]`，`2 > 2` 为假，被判合法；而 LC 98 要求严格 BST，正确答案是 `false`。用局部 `prev` 则每层递归都从 `NULL` 开始，"上一个访问的结点"永远是空，判据形同虚设，任何树都返回 `true`。中序的访问顺序是全局的，`prev` 必须是跨递归共享的状态，所以传 `const struct TreeNode **`。

   </details>

6. `[1,2,3,4,5]` 的直径是多少？如果题目问的是"直径上的结点数"呢？`height_nodes` 的返回值和 `best` 各是什么口径？
   <details><summary>答案</summary>

   边数口径：最长路径是 `4-2-1-3` 或 `5-2-1-3`，3 条边，答案 3。若题目问"这条路径上的结点数"，答案 4，即 `best + 1`（空树要单独返回 0，别让 0 变成 1）。注意 `height_nodes` 的**返回值**是结点数口径（空树 0、单结点 1），而 `best` 记的是 `left + right`，也就是边数——同一个函数里两种口径并存，靠"路径结点数 = 边数 + 1"这一步换算衔接。**别在递归中间混着加**，换算只发生在出口处。

   </details>

7. 一棵左斜树有 10^5 个结点。递归中序、迭代中序、递归 `tree_free` 各自会怎样？
   <details><summary>答案</summary>

   递归中序：深度 10^5，每帧含返回地址、保存寄存器、局部变量，通常几十到上百字节，合计几 MB 到十几 MB，超过默认 8 MB 栈 → `SIGSEGV`（开了 ASan 每帧更大，更早崩）。迭代中序：显式栈在堆上，`realloc` 按需增长，10^5 个指针约 800 KB，安全。递归 `tree_free`：同样深度 10^5，同样爆栈——这是很多人忽略的一点，"遍历能过"不代表"释放能过"。工程上要么改显式栈，要么用 Morris/线索化，要么限制输入深度。

   </details>

8. 判断"平衡二叉树"（每个结点左右子树高度差 ≤ 1）时，为什么"对每个结点调一次 `height`"是 O(n²)？后序带哨兵的写法为什么是 O(n)？
   <details><summary>答案</summary>

   前者对每个结点 v 计算 `height(v->left)` 和 `height(v->right)`，代价是 `subtree_size(v)`，总和 `Σ subtree_size(v)`。平衡树上约 `n log n`，**左斜树上退化成 `1+2+...+n = O(n²)`**。后序带哨兵：`check(node)` 返回高度，一旦 `|l - r| > 1` 或子树已返回 `-1` 就立刻返回 `-1`（表示"已不平衡"），每个结点只被访问一次，且大部分树在发现不平衡后立刻剪枝，总代价 O(n)、空间 O(h)。关键在于"高度只算一次，结果向上传递"，与 LC 543 的 `best` 是同一个套路。

   </details>

## 延伸

- **遍历的第四种写法：Morris**。用叶子结点的空右指针临时指回中序后继，把空间从 O(h) 压到 O(1)。它是"线索二叉树"的动态版：不改结构、跑完恢复。LC 94 / 98 / 99（恢复 BST）都能用，代价是代码难写、且遍历过程中树处于"半损坏"状态。
- **由遍历序列重建树**。前序 + 中序、后序 + 中序可以唯一重建（用哈希表存中序下标，O(n)）；前序 + 后序不行（第 2 节自测第 1 题）。层序 + 中序也可以。LC 105 / 106 是标准题。
- **BST 的工程价值**：有序遍历、范围查询、前驱/后继、第 k 小。哈希表能 O(1) 精确查找，但**不能**高效回答"小于 x 的有多少个"——这是选 BST 而不是哈希表的唯一理由，也是数据库索引（B+ 树）的出发点。
- **自平衡**：普通 BST 在有序插入下退化成链表（O(n) 查找）。AVL 用旋转维持高度差 ≤ 1，红黑树用颜色约束把树高压在 2log n 内。C++ `std::map`、Java `TreeMap`、Linux 的 `rbtree` 都是红黑树。它们的共同点是"用 O(log n) 的局部旋转换全局 O(log n) 的高度"。
- **完全二叉树的数组化**：堆、优先队列、线段树、树状数组都建立在"完全二叉树可以用下标表示"上。下一章会看到：`a[i]` 的孩子是 `2i+1`/`2i+2`，于是"上浮/下沉"只用下标运算，连指针都省了——这是第 1 节那张表的另一半。
- **树的序列化**：JSON、XML、表达式树、文件系统、DOM 全是树。序列化要解决"空孩子怎么表示"（本章的 `NIL` 哨兵），反序列化要解决"如何恢复形状"（层序 + 队列，或前序 + 递归）。LC 297 是这道题的标准版。
- **DFS 序与树状数组**：对树做一次前序遍历，把子树映射成欧拉区间 `[tin, tout]`，于是"子树求和/子树修改"就变成"区间操作"，可以套线段树或树状数组。这是把树拍平成数组的通用技巧（LC 2325、树上差分）。
- **下一章：堆与优先队列**。它把"完全二叉树 + 数组下标"这个特例用到极致：插入上浮、删除下沉，都是 O(log n)，且不需要任何指针。回头看第 1 节"什么时候能用下标法"，答案就在那里。
