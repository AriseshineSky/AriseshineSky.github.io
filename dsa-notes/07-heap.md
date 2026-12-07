# 07 · 堆与优先队列

**一句话：** 堆是"完全二叉树压进数组"换来的**部分有序**结构：只保证堆顶是最值，`push`/`pop` 各 O(log n)，自底向上建堆 O(n)；于是"只要前 K 个"就用大小为 K 的小顶堆把候选集压到 O(K)，"动态中位数"就用一对大顶/小顶堆把数据切成两半。

> 专栏：[数据结构与算法 · C 实现](/learning/dsa/)
> 代码：[examples/ch07_heap.c](./examples/ch07_heap.c)

## TL;DR

- 堆的存储是**完全二叉树 + 数组下标**：`parent(i) = (i-1)/2`、`left(i) = 2i+1`、`right(i) = 2i+2`。n 个结点恰好占 `a[0..n-1]`，没有空洞、没有指针。
- `push` = 尾部追加 + **上浮**；`pop` = 取走堆顶 + 把尾部搬到堆顶 + **下沉**。两者都只沿一条根到叶的路径走，O(log n)。
- 下沉时**先选出较小的孩子**，再和它交换。选错孩子会把更小的元素压到下面，堆序当场破裂。
- 自底向上建堆从**最后一个非叶结点** `n/2 - 1` 开始倒着下沉。总代价是 `Σ k·(n/2^{k+1})` 这样的等比级数，收敛到 O(n)，不是 O(n log n)。
- 堆排序 = 建大顶堆 + 反复"堆顶与末尾交换、堆缩小、下沉"。时间 O(n log n)、空间 O(1)，但**不稳定**、缓存不友好、对有序输入没有加速。
- 求"第 K 大 / 前 K 高频"用**大小为 K 的小顶堆**：堆里是当前最好的 K 个，堆顶是这 K 个里最差的；新元素只有比堆顶更好才挤进来。O(n log K) 时间、O(K) 空间，且能流式处理。
- 动态中位数用**大顶堆存左半 + 小顶堆存右半**，不变式是"左堆大小等于右堆，或比右堆多一个"以及"左堆顶 ≤ 右堆顶"。`addNum` O(log n)，`findMedian` O(1)。
- 合并 K 条升序链表：小顶堆里放每条链表的当前头结点，弹一个就把它的后继压回去，O(N log K)、O(K) 空间；分治两两合并同样是 O(N log K)，常数更小但递归占栈。
- 三个高频坑：**下标从 0 开始**时父子公式别写成 1-based；**下沉选孩子**别只跟左孩子比；**中位数求平均**别用 `(a + b) / 2` 直接加 `int`。

## 本章要回答的问题

1. 为什么堆可以用数组存，而普通二叉树不行？0-based 下标下父子公式怎么推？
2. `push` 和 `pop` 各做了什么？为什么 `pop` 要把最后一个元素搬到堆顶，而不是把某个孩子提上来？
3. 为什么自底向上建堆是 O(n)？"每个结点 O(log n)"的直觉错在哪？
4. 堆排序已经 O(n log n) + O(1) 了，为什么工程里很少直接用它？
5. 求第 K 大为什么用**小顶堆**？用大顶堆或全排序差在哪？K 很小时能快多少？
6. 双堆求中位数的不变式到底是什么？为什么允许左堆比右堆多一个？
7. 合并 K 条链表，堆里应该放多少元素？和分治两两合并相比怎么选？

## 1. 完全二叉树：把树压进数组

### 两种"满"

- **满二叉树（perfect）**：每一层都填满。高度 h（根到叶的边数）时有 `2^{h+1} - 1` 个结点。
- **完全二叉树（complete）**：除最后一层外全满，最后一层从左到右连续填充，中间没有空洞。

完全二叉树的关键性质是：**给定 n，树的形状就唯一确定了**。所以不需要存"孩子在哪"，只需要一个数组和下标运算：

```c
static int parent(int i) { return (i - 1) / 2; }
static int left(int i)   { return 2 * i + 1; }
static int right(int i)  { return 2 * i + 2; }
```

| 关系 | 0-based（本章用） | 1-based（教科书常见） |
| --- | --- | --- |
| 根 | `0` | `1` |
| 父亲 | `(i - 1) / 2` | `i / 2` |
| 左孩子 | `2i + 1` | `2i` |
| 右孩子 | `2i + 2` | `2i + 1` |

两套公式只差一个平移。C 的数组从 0 开始，所以本章统一用 0-based；看到别人的代码写 `2*i` 时，先确认他的根是不是存在 `a[1]`。

### 几个必须背下来的下标事实

n 个结点存在 `a[0..n-1]`：

- **最后一个非叶结点**是 `n/2 - 1`。因为下标 `i` 有孩子当且仅当 `2i + 1 < n`，解出 `i < (n-1)/2`，整数除法下就是 `i <= n/2 - 1`。
- **第一个叶结点**是 `n/2`。叶结点没有孩子，正好是后半段。
- 高度（根到叶的边数）是 `floor(log2 n)`。单结点高度 0，空树约定 -1。
- 第 k 层（根为第 0 层）的编号范围是 `[2^k - 1, 2^{k+1} - 2]`，最多 `2^k` 个结点。

用 n = 10 验证：最后一个非叶是 `10/2 - 1 = 4`，叶子是 5..9。下标 4 的左孩子是 9、右孩子是 10（越界），所以 4 确实还有左孩子；下标 5 的左孩子是 11，早越界了。边界正好卡住。

```c
/* n = 10 时，非叶结点是 0..4，叶子是 5..9 */
for (int i = n / 2 - 1; i >= 0; i--) {
    /* 从最后一个非叶开始倒着下沉，就是 O(n) 建堆 */
}
```

### 为什么普通二叉树不能这么存

下标法要求"结点的编号位置固定"。完全二叉树没有空洞，`a[i]` 一定存在；一般二叉树如果缺了某个分支，按完全二叉树编号就会留出空槽。最坏情况是一棵只有左孩子的"左斜树"，n 个结点要占 `2^n - 1` 个槽位——指数级浪费。

所以第 06 章的普通二叉树用 `left`/`right` 指针，本章的堆用数组。这不是两种审美，而是**形状是否受约束**决定的：

| 形状 | 存储 | 代价 |
| --- | --- | --- |
| 任意二叉树（BST、表达式树、目录树） | 链式 `left`/`right` | 每结点两个指针，随机访存 |
| 完全二叉树（堆、优先队列、线段树） | 数组下标 | 形状必须"完全" |

堆的"完全"不是巧合，而是操作本身维持的：`push` 在数组末尾追加（最后一层从左往右填），`pop` 把末尾搬到堆顶（把最后一个位置空出来）。**数组尾部就是树的最后一层最右端**，所有操作都只在这一头发生，形状自然不会破。

数组存储还带来一个实际好处：连续内存、缓存友好。堆顶 `a[0]` 永远在 cache line 里，下沉时虽然会跳到 `2i+1`，但整体访问模式仍比链式树可预测。

## 2. 上浮与下沉：push/pop 的全部实现

### 堆序：只保证父子，不保证兄弟

小顶堆只要求一条：

```text
a[parent(i)] <= a[i]       对所有 i > 0
```

它**不要求**左孩子 ≤ 右孩子，也**不要求**数组整体有序。数组里 `a[1]` 和 `a[2]` 谁大谁小完全随意；唯一确定的是 `a[0]` 是全局最小值。这就是"部分有序"——足够快地拿到最值，又不必付出排序的代价。

大顶堆把 `<=` 换成 `>=`，本章的通用堆用一个比较器参数切换：

```c
typedef bool (*HeapLess)(int lhs, int rhs);

typedef struct {
    int *data;
    int len;
    int cap;
    HeapLess less;   /* less(a, b) 为真表示 a 更靠近堆顶 */
} IntHeap;

static bool less_min(int a, int b) { return a < b; }
static bool less_max(int a, int b) { return a > b; }
```

### push：尾部追加，然后一路上浮

新元素先放到 `a[len]`，此时它可能比父亲小，破坏堆序。上浮就是不断和父亲比较、交换，直到父亲不比它大或到达根：

```c
static void heap_push(IntHeap *h, int v)
{
    heap_reserve(h, h->len + 1);
    int i = h->len++;
    h->data[i] = v;

    while (i > 0) {
        int parent = (i - 1) / 2;
        if (!h->less(h->data[i], h->data[parent])) {
            break;
        }
        int tmp = h->data[i];
        h->data[i] = h->data[parent];
        h->data[parent] = tmp;
        i = parent;
    }
}
```

`while (i > 0)` 这个条件不能省。C 的整数除法向零截断，`(-1) / 2 == 0`，所以如果先算 `parent = (i-1)/2` 再判断，根结点的父亲会算成自己，可能死循环。先判断 `i > 0`，再算父亲，最稳。

上浮的交换次数最多是树高 `floor(log2 n)`，所以 `push` 是 O(log n)。注意它**不需要看兄弟**：只要比父亲小就换，换上去之后继续和新的父亲比。

### pop：取走堆顶，把尾部搬到堆顶，然后下沉

删除堆顶后，根位置空了。最省事的补法是**把数组最后一个元素搬到根**，再把长度减一：

```c
static int heap_pop(IntHeap *h)
{
    CHECK(h->len > 0);
    int top = h->data[0];

    h->len--;
    if (h->len > 0) {
        h->data[0] = h->data[h->len];   /* 尾部搬到堆顶 */
        heap_sift_down(h, 0, h->len);
    }
    return top;
}
```

为什么搬尾部，而不是把较小的孩子直接提上来？因为孩子提上来后，它原来的位置又空了，会形成一个"洞"，而且被提上来的孩子有两个子树要重新处理，形状也不再是完全二叉树。搬尾部能保持"完全二叉树"的形状：数组前 `len` 个位置仍然连续。

搬上来之后，根可能比孩子大，需要**下沉**：

```c
static void heap_sift_down(IntHeap *h, int i, int len)
{
    for (;;) {
        int left = 2 * i + 1;
        if (left >= len) {
            return;
        }
        int best = left;                 /* 先假设左孩子更小 */
        int right = left + 1;
        if (right < len && h->less(h->data[right], h->data[left])) {
            best = right;                /* 右孩子更小才改选 */
        }
        if (!h->less(h->data[best], h->data[i])) {
            return;                      /* 堆序已满足 */
        }
        int tmp = h->data[i];
        h->data[i] = h->data[best];
        h->data[best] = tmp;
        i = best;
    }
}
```

下沉的关键是 **`best` 先取左孩子，再用右孩子比较一次**。如果直接拿左孩子和父结点换，而右孩子其实更小，换完之后右孩子仍然小于新父亲，堆序还是坏的。一个反例：

```text
        1
       / \
      5   3        （1 和 5 换是错的，换完 5 仍然 > 3）
```

正确做法是先在 5 和 3 里选出 3，再让 1 和 3 换：

```text
        1
       / \
      5   3
      ↓
        3
       / \
      5   1
```

`pop` 的代价也是一条根到叶的路径，O(log n)。长度减到 0 时没有元素可搬，分支直接跳过；长度变成 1 时搬过来的是原末尾，和根不是同一个位置（原长度本来就是 1 时，减完就是 0，分支也不执行）。

### 两个操作合起来看

| 操作 | 动作 | 时间 | 会不会破坏完全二叉树 |
| --- | --- | --- | --- |
| `push` | 末尾追加 + 上浮 | O(log n) | 不会，末尾就是下一层的最左空位 |
| `pop` | 取根 + 末尾搬根 + 下沉 | O(log n) | 不会，末尾被腾空 |
| `peek` | 读 `a[0]` | O(1) | 不会 |
| `size` / `empty` | 读 `len` | O(1) | 不会 |

## 3. 为什么建堆是 O(n)

### 先看两种建堆

**自顶向下（一个个 push）**：从空堆开始，把 n 个元素依次 `push`。每次最多上浮 `log n` 层，最坏 O(n log n)。这种写法正确，但不是最优。

**自底向上（heapify）**：先把 n 个元素原样放进数组，然后从最后一个非叶结点 `n/2 - 1` 开始，倒着对每个结点做一次下沉：

```c
static void heap_build(IntHeap *h, const int *vals, int n)
{
    heap_reserve(h, n);
    if (n > 0) {
        memcpy(h->data, vals, (size_t)n * sizeof *vals);
    }
    h->len = n;
    for (int i = n / 2 - 1; i >= 0; i--) {
        heap_sift_down(h, i, n);
    }
}
```

为什么从 `n/2 - 1` 开始？因为 `n/2..n-1` 都是叶子，叶子没有孩子，下沉一次就返回，纯属浪费。从最后一个"有孩子的结点"开始，保证处理 `i` 时它的左右子树都已经是堆（倒序保证了这一点），于是对 `i` 做一次下沉就能把以 `i` 为根的子树修成堆。

### 等比级数：大部分结点根本沉不下去

"每个结点 O(log n)" 是一个**上界**，但它对大多数结点太松了。按结点的高度（到叶子的最长距离）分组：

- 高度 0 的结点（叶子）有大约 `n/2` 个，下沉代价 0；
- 高度 1 的结点有大约 `n/4` 个，下沉代价最多 1；
- 高度 2 的结点有大约 `n/8` 个，下沉代价最多 2；
- ……
- 高度 k 的结点有大约 `n/2^{k+1}` 个，下沉代价最多 k。

总代价：

```text
S(n) = Σ_{k=0}^{h} k · (n / 2^{k+1})
     = (n/2) · Σ_{k=0}^{h} k / 2^k
     < (n/2) · Σ_{k=0}^{∞} k / 2^k
     = (n/2) · 2
     = n
```

最后一步用了恒等式 `Σ_{k≥0} k x^k = x / (1-x)^2`，取 `x = 1/2` 得 2。所以总代价**小于 n**，是 O(n)。

对一棵满二叉树可以算得更精确。高度为 h 的满二叉树有 `2^{h+1} - 1` 个结点，高度为 k 的结点有 `2^{h-k}` 个：

```text
S = Σ_{k=0}^{h} k · 2^{h-k}
  = 2^{h+1} - h - 2
  = n - (h + 1)
  < n
```

n = 15（h = 3）时，S = 0·8 + 1·4 + 2·2 + 3·1 = 11 = 15 - 4。确实小于 n。

直观上：**越靠近底部的结点越多，但它们要沉的距离越短；越靠近顶部的结点越少，虽然沉得远，但数量被指数级压下去了**。这是一个"数量增长"和"单点代价增长"互相抵消的等比级数，所以总和收敛。

任意 n 的完全二叉树可以补成一棵满二叉树（补上的叶子高度为 0，不增加建堆代价），满树结点数不超过 2n，所以结论对任意 n 成立，常数最多翻倍。

### 为什么这个结论重要

建堆 O(n) 是堆排序和"用堆解决 Top-K"的基础。如果建堆是 O(n log n)，那堆排序并不比归并排序省时间，只是省空间；正因为建堆线性，堆排序的 `O(n log n)` 全部来自后面的 n 次 pop，而 Top-K 里"先建一个 K 大小的堆"只花 O(K)，不是 O(K log K)。

## 4. 堆排序：O(n log n) + O(1)，但工程里很少直接用

### 算法

堆排序分两步：

1. 把整个数组建成**大顶堆**，此时 `a[0]` 是最大值；
2. 反复把 `a[0]` 和当前末尾 `a[end]` 交换，堆的有效长度减一，再对新的根下沉。每一轮都把当前最大值放到它最终的位置。

```c
static void sift_down_max(int *a, int i, int n)
{
    for (;;) {
        int l = 2 * i + 1;
        if (l >= n) {
            return;
        }
        int best = l;
        int r = l + 1;
        if (r < n && a[r] > a[l]) {
            best = r;
        }
        if (a[best] <= a[i]) {
            return;
        }
        int t = a[i]; a[i] = a[best]; a[best] = t;
        i = best;
    }
}

static void heap_sort(int *a, int n)
{
    for (int i = n / 2 - 1; i >= 0; i--) {
        sift_down_max(a, i, n);
    }
    for (int end = n - 1; end > 0; end--) {
        int t = a[0]; a[0] = a[end]; a[end] = t;
        sift_down_max(a, 0, end);
    }
}
```

复杂度：建堆 O(n)，后面 n-1 轮每轮下沉 O(log n)，总计 O(n log n)。空间 O(1)，不需要递归，也不需要额外数组。

### 为什么工程里不用

- **不稳定**。交换堆顶和末尾会跨越大量元素，相等元素的相对顺序保不住。例如 `[2a, 2b, 1]` 排序后可能变成 `[1, 2b, 2a]`。
- **缓存不友好**。下沉每次跳到 `2i+1`，访问跨度越来越大，和快速排序的顺序扫描相比 cache miss 多。
- **不自适应**。已经有序的数组，快速排序（三数取中）接近 O(n log n) 但常数小，插入排序甚至 O(n)；堆排序仍然老老实实 O(n log n)。
- **常数大**。虽然都是 O(n log n)，堆排序的实测通常比归并、快速慢一截。

所以 C++ 标准库的 `std::sort` 把堆排序当**兜底**：introsort = 快速排序 + 深度超限时切堆排序 + 小区间插入排序。快速排序保证平均快，堆排序保证最坏 O(n log n)、空间 O(1)。C 的 `qsort` 具体实现因库而异（glibc 常见的是归并排序），但"快速路径 + 最坏情况兜底"的设计思路是一样的。

堆排序的真正价值不是"排序"，而是**优先队列**：只维护"当前最值"，允许动态插入删除，代价 O(log n)。排序只是把所有元素依次 pop 出来的副产品。

## 5. Top-K 与双堆：两个"只保留一部分"的不变式

### 5.1 第 K 大：大小为 K 的小顶堆

问题：从 n 个数里找第 K 大。最直接的做法是排序后取 `a[n-K]`，O(n log n)；更好的做法是维护一个**大小为 K 的小顶堆**。

不变式：**堆里始终是"目前扫描过的元素中最大的 K 个"，堆顶是这 K 个里最小的**。

- 前 K 个元素直接入堆；
- 从第 K+1 个开始，如果新元素 `> 堆顶`，说明它比当前 K 个里最差的那个更值得留下：弹出堆顶、压入新元素；
- 如果新元素 `<= 堆顶`，它连这 K 个里最差的都比不过，直接丢掉。

扫描结束后，堆顶就是第 K 大。

```c
static int find_kth_largest(const int *nums, int n, int k)
{
    CHECK(nums != NULL && n > 0 && k >= 1 && k <= n);

    IntHeap h;
    heap_init(&h, k, less_min);

    for (int i = 0; i < n; i++) {
        if (heap_size(&h) < k) {
            heap_push(&h, nums[i]);
        } else if (nums[i] > heap_peek(&h)) {
            (void)heap_pop(&h);
            heap_push(&h, nums[i]);
        }
    }

    int ans = heap_peek(&h);
    heap_free(&h);
    return ans;
}
```

**为什么必须是小顶堆？** 因为要淘汰的是"这 K 个里最差的"，而小顶堆的堆顶恰好是最差的。如果用大顶堆，堆顶是这 K 个里最好的，最差的藏在叶子附近，要找到它得 O(K)——每次替换都 O(K)，总代价退化成 O(nK)。**堆顶必须暴露你要淘汰的那个元素**，这是选堆方向的第一原则。

复杂度：时间 O(n log K)，空间 O(K)。K = 1 时退化成"扫一遍取最大值" O(n)；K = n 时堆里装下所有元素，等价于建堆 + 堆排序，O(n log n)。

和快速选择（quickselect）比较：quickselect 平均 O(n)、原地，但最坏 O(n²)，且会打乱输入、不能流式处理。堆的 O(n log K) 在 K 远小于 n 时接近线性，而且数据一个个到来时也能用——这是"流式 Top-K"的标准解法。

### 5.2 前 K 高频：先计数，再套同一个堆

频率统计是另一件事，堆的部分完全一样：把"频率"当成比较键，维护大小为 K 的小顶堆，堆顶是当前 K 个里频率最低的。

计数有两条路：

- **哈希表**：O(n) 统计，O(m) 空间（m 是不同元素个数），再 O(m log K) 筛。适合值域大、元素分散的情况。
- **排序后分组**：把数组排序，相同的值挤在一起，扫一遍就能统计。O(n log n) 时间、O(1) 额外空间（如果允许改输入）。代码短，但比哈希慢一个 log。

筛选用**小顶堆**或**桶排序**：

| 方案 | 时间 | 空间 | 适用 |
| --- | --- | --- | --- |
| 哈希计数 + 大小为 K 的小顶堆 | O(n + m log K) | O(m + K) | 通用，可流式，K 小时接近线性 |
| 哈希计数 + 桶排序 | O(n + m) | O(n + m) | 频率范围小（≤ n），要额外 n+1 个桶 |
| 排序计数 + 小顶堆 | O(n log n + m log K) | O(n + K) | 代码最短，适合笔试手写 |

桶排序为什么能 O(n)？因为频率最大不超过 n，可以开 `n+1` 个桶，`bucket[f]` 存所有频率为 f 的值，从 `f = n` 倒着取满 K 个即可。代价是必须知道频率上界，且要 O(n) 个桶；如果值域极大、n 也极大，桶的内存不划算。本章示例代码选的是"哈希计数 + 小顶堆"，因为它在流式和任意值域下都稳。

### 5.3 动态中位数：一对堆把数据切成两半

问题：数据流不断到来，随时查询中位数。

维护两个堆：

- `low`：**大顶堆**，存较小的一半；
- `high`：**小顶堆**，存较大的一半。

不变式有两条：

1. **顺序**：`low` 里的每个元素 ≤ `high` 里的每个元素。实际只需保证 `low 顶 ≤ high 顶`，因为堆顶分别是两边的极值。
2. **大小**：`low.size == high.size`，或者 `low.size == high.size + 1`。

满足这两条时：

- 元素个数为偶数：中位数 = `(low 顶 + high 顶) / 2`；
- 元素个数为奇数：中位数 = `low 顶`（因为左堆多一个）。

```c
static void add_num(MedianFinder *mf, int num)
{
    if (heap_empty(&mf->low) || num <= heap_peek(&mf->low)) {
        heap_push(&mf->low, num);
    } else {
        heap_push(&mf->high, num);
    }

    if (heap_size(&mf->low) > heap_size(&mf->high) + 1) {
        heap_push(&mf->high, heap_pop(&mf->low));
    } else if (heap_size(&mf->high) > heap_size(&mf->low)) {
        heap_push(&mf->low, heap_pop(&mf->high));
    }
}

static double find_median(const MedianFinder *mf)
{
    int nl = heap_size(&mf->low);
    int nh = heap_size(&mf->high);

    CHECK(nl + nh > 0);
    if (nl == nh) {
        /* 先转 double 再相加：两个 int 相加可能溢出。 */
        return ((double)heap_peek(&mf->low) + (double)heap_peek(&mf->high)) / 2.0;
    }
    return (double)heap_peek(&mf->low);
}
```

插入时先按 `low 顶` 分流：小于等于它的进左半，否则进右半。这样只可能让左堆多一个，或者右堆多一个；再用两次"搬堆顶"把大小修回不变式。`<=` 而不是 `<` 是为了让重复值稳定地进左堆，避免两个堆的大小来回抖。

**为什么允许左堆多一个？** 因为奇数个元素时，中位数就是中间那个，放在左堆顶部最容易取。如果改成右堆多一个，`findMedian` 就要取右堆顶，逻辑仍然对，只是和"左堆顶"的约定不一致。两条不变式必须配套，不能只改一半。

复杂度：`addNum` 是 1 次 `push`，最多再加 1 次 `pop` + 1 次 `push`，O(log n)；`findMedian` 只读堆顶，O(1)；空间 O(n)。

对比其他做法：有序数组插入是 O(n)（要搬元素）；平衡 BST 可以 O(log n) 但 C 里要自己写旋转，代码量大；双堆是"用两个现成的优先队列拼出一个动态中位数"，实现最短。

## 6. 合并 K 条链表：堆 vs 分治

### 6.1 大小为 K 的小顶堆

K 条链表，每条内部升序。全局最小值一定在**某条链表的当前头结点**里，不可能是某条链表的第二个结点（因为它的前驱更小）。所以堆里只需要放 K 个"当前头"：

1. 把每条非空链表的头结点压入小顶堆；
2. 弹出堆顶（全局最小），接到结果链表尾部；
3. 如果这个结点还有后继，把后继压回堆；
4. 重复直到堆空。

```c
static struct ListNode *merge_k_lists(struct ListNode **lists, int listsSize)
{
    if (lists == NULL || listsSize <= 0) {
        return NULL;
    }

    ListHeap h;
    lheap_init(&h, listsSize);
    for (int i = 0; i < listsSize; i++) {
        if (lists[i] != NULL) {
            lheap_push(&h, lists[i]);
        }
    }

    struct ListNode dummy = {0, NULL};
    struct ListNode *tail = &dummy;

    while (h.len > 0) {
        struct ListNode *node = lheap_pop(&h);

        tail->next = node;
        tail = node;
        if (node->next != NULL) {
            lheap_push(&h, node->next);
        }
    }
    tail->next = NULL;

    lheap_free(&h);
    return dummy.next;
}
```

复杂度：设所有链表总共 N 个结点。每个结点入堆一次、出堆一次，堆大小最多 K，所以 O(N log K)，空间 O(K)。K = 1 时退化成遍历一条链表 O(N)；K = N（每条链表一个结点）时 O(N log N)。

### 6.2 分治两两合并

另一条路：把 K 条链表两两配对，合并成 K/2 条，再两两合并……直到剩一条。合并两条有序链表是 O(len1 + len2)，每一层所有链表的总长度都是 N，共 `log K` 层，所以也是 O(N log K)。

```c
/* 合并两条有序链表（不带头结点） */
static struct ListNode *merge_two(struct ListNode *a, struct ListNode *b)
{
    struct ListNode dummy = {0, NULL};
    struct ListNode *tail = &dummy;

    while (a != NULL && b != NULL) {
        if (a->val <= b->val) {
            tail->next = a;
            a = a->next;
        } else {
            tail->next = b;
            b = b->next;
        }
        tail = tail->next;
    }
    tail->next = (a != NULL) ? a : b;
    return dummy.next;
}

static struct ListNode *merge_range(struct ListNode **lists, int lo, int hi)
{
    if (lo > hi) {
        return NULL;
    }
    if (lo == hi) {
        return lists[lo];
    }
    int mid = lo + (hi - lo) / 2;
    struct ListNode *left = merge_range(lists, lo, mid);
    struct ListNode *right = merge_range(lists, mid + 1, hi);
    return merge_two(left, right);
}
```

### 6.3 怎么选

| 方案 | 时间 | 空间 | 优点 | 缺点 |
| --- | --- | --- | --- | --- |
| 顺序两两合并 | O(NK) | O(1) | 代码最简单 | K 大时退化成平方级 |
| 小顶堆 | O(N log K) | O(K) | 思路统一，天然适合流式 | 每次操作有堆的常数开销 |
| 分治两两合并 | O(N log K) | O(log K) 递归栈 | 常数小、缓存友好、不需要堆 | 递归深度 log K，链表数组要能随机访问 |

K 不大、链表很长时，分治通常更快：它只做顺序扫描，没有堆的交换和比较开销。K 很大、或者数据是"动态到来"的（比如合并多个日志流），堆更自然。面试里两种都要会，先写堆，再提分治作为优化。

### 6.4 易错点

- **下标从 0 开始**：`parent = (i-1)/2`、`left = 2i+1`、`right = 2i+2`。写成 1-based 的 `i/2`、`2i` 会整体错位，小数据可能碰巧过，大数据必错。
- **下沉只跟左孩子比**：必须先选出较小的孩子，再和父结点比。只跟左孩子换会破坏右子树的堆序（第 2 节的反例）。
- **根结点算父亲**：`(0-1)/2` 在 C 里等于 0，如果不先判 `i > 0`，根会和自己交换，甚至死循环。
- **`pop` 忘了 `len--` 或忘了下沉**：前者会把旧堆顶留在数组里，后者会让堆序逐渐坏掉。`pop` 的顺序必须是"取顶 → 长度减一 → 末尾搬到根 → 下沉"。
- **Top-K 用大顶堆**：要保留最大的 K 个，必须用小顶堆把"最差的那个"顶在堆顶。方向反了，淘汰的会是当前最好的元素。
- **第 K 大 vs 第 K 小**：第 K 大用大小为 K 的小顶堆；第 K 小用大小为 K 的大顶堆。记法是"堆顶是你要淘汰的那一端"。
- **`k = 0` / `k > n`**：题目通常保证 `1 <= k <= n`，但本地测试要自己判，否则 `peek` 空堆会读到垃圾。
- **中位数 `(a + b) / 2` 溢出**：两个接近 `INT_MAX` 的数相加会溢出 `int`。先转 `double`，或用 `a + (b - a) / 2`（注意 `b - a` 也可能溢出，最稳是 `long long` 或 `double`）。
- **大顶堆用取负实现**：`-INT_MIN` 是未定义行为。示例代码用比较器切换大小顶，避免了取负；如果坚持取负，至少确认值域不含 `INT_MIN`。
- **合并 K 条链表时堆容量**：堆里最多同时有 K 个结点（每条链表一个），容量开 `listsSize` 就够；开成 N 会浪费，开小了会越界。
- **空链表数组**：`listsSize == 0`、`lists == NULL`、数组里全是 `NULL`，三种情况都要返回 `NULL`，不能直接解引用 `lists[0]`。
- **合并后释放**：堆解法复用原结点，结果链表和输入链表共享内存，只能 `free` 一次；不要既释放输入又释放输出。

## LeetCode 实战

四道题对应本章四条主线：LC 215 是"大小为 K 的小顶堆"，LC 347 是"计数 + 同一个堆"，LC 23 是"大小为 K 的堆做 K 路归并"，LC 295 是"一对堆维护动态中位数"。

> 说明：LeetCode 的 C 环境已经定义了 `struct ListNode`（LC 23），也提供了 `MedianFinder` 的接口；下面代码为了自包含，保留了必要的结构体定义和辅助函数。本地完整可运行的版本在 `examples/ch07_heap.c`。

### LC 215 · 数组中的第 K 个最大元素（中等）

**题意**：给定整数数组 `nums` 和整数 `k`，返回数组中第 `k` 个最大的元素。注意是"排序后的第 k 个最大"，不是第 k 个不同元素。`1 <= k <= numsSize`。

**思路**：维护大小为 `k` 的小顶堆，堆里是当前最大的 k 个，堆顶是这 k 个里最小的。先把前 k 个元素建堆；从第 k+1 个开始，只有 `nums[i] > 堆顶` 才替换堆顶并下沉。扫描结束后堆顶就是答案。全程手写堆，不调用 `qsort`。

**复杂度**：时间 O(k + (n-k) log k) = O(n log k)，空间 O(k)。

```c
#include <stdlib.h>

static void swap_int(int *a, int *b)
{
    int t = *a;
    *a = *b;
    *b = t;
}

/* 小顶堆下沉：n 是堆的有效长度 */
static void sift_down(int *a, int i, int n)
{
    for (;;) {
        int l = 2 * i + 1;
        if (l >= n) {
            return;
        }
        int best = l;
        int r = l + 1;
        if (r < n && a[r] < a[l]) {
            best = r;
        }
        if (a[best] >= a[i]) {
            return;
        }
        swap_int(&a[i], &a[best]);
        i = best;
    }
}

int findKthLargest(int *nums, int numsSize, int k)
{
    int *h = malloc((size_t)k * sizeof *h);
    if (h == NULL) {
        return 0;
    }

    for (int i = 0; i < k; i++) {
        h[i] = nums[i];
    }
    for (int i = k / 2 - 1; i >= 0; i--) {
        sift_down(h, i, k);
    }

    for (int i = k; i < numsSize; i++) {
        if (nums[i] > h[0]) {
            h[0] = nums[i];
            sift_down(h, 0, k);
        }
    }

    int ans = h[0];
    free(h);
    return ans;
}
```

**易错点**：

- `k == numsSize` 时循环 `for (i = k; ...)` 一次都不进，答案就是整个数组的最小值，正确；但如果你把"建堆"写成只处理 `k-1` 个元素，就会漏掉最后一个。
- `k == 1` 时堆里只有一个元素，`sift_down` 的 `l = 1 >= n` 立刻返回，等价于扫一遍取最大值，正确。
- 全部元素相同：`nums[i] > h[0]` 永远为假，堆不变，返回该值，正确。
- 负数：比较用的是有符号 `int`，`-1 > -3` 正常，不需要特殊处理。
- 不要用 `qsort` 排序后取 `nums[n-k]` 蒙混：面试要求手写堆时，排序解会被认为没有答到考点。即使允许排序，O(n log n) 也不如 O(n log k)。
- 建堆循环从 `k/2 - 1` 开始；`k = 1` 时 `k/2 - 1 = -1`，循环不执行，堆里只有 `h[0]`，正确。

### LC 347 · 前 K 个高频元素（中等）

**题意**：给整数数组 `nums` 和整数 `k`，返回出现频率前 `k` 高的元素。可以按任意顺序返回。题目保证答案唯一（频率相同的元素不会卡在边界上）。

**思路**：先计数，再用大小为 `k` 的小顶堆按频率筛选。下面的完整代码用"排序后分组"计数：复制一份数组、排序、扫一遍得到 `(值, 频率)` 列表；然后维护大小为 k 的 `(频率, 值)` 小顶堆，堆顶是当前 k 个里频率最低的。示例文件 `ch07_heap.c` 则用开放寻址哈希表计数，把计数从 O(n log n) 降到 O(n)，堆的部分完全一样。

**复杂度**：排序计数版 O(n log n + m log k)，空间 O(n + k)；哈希计数版 O(n + m log k)，空间 O(m + k)。m 是不同元素个数。

```c
#include <stdlib.h>

typedef struct {
    int val;
    int freq;
} Item;

static int cmp_int(const void *pa, const void *pb)
{
    int a = *(const int *)pa;
    int b = *(const int *)pb;
    return (a > b) - (a < b);
}

static void swap_item(Item *a, Item *b)
{
    Item t = *a;
    *a = *b;
    *b = t;
}

/* 按 freq 的小顶堆下沉 */
static void sift_down(Item *a, int i, int n)
{
    for (;;) {
        int l = 2 * i + 1;
        if (l >= n) {
            return;
        }
        int best = l;
        int r = l + 1;
        if (r < n && a[r].freq < a[l].freq) {
            best = r;
        }
        if (a[best].freq >= a[i].freq) {
            return;
        }
        swap_item(&a[i], &a[best]);
        i = best;
    }
}

int *topKFrequent(int *nums, int numsSize, int k, int *returnSize)
{
    *returnSize = 0;

    int *copy = malloc((size_t)numsSize * sizeof *copy);
    if (copy == NULL) {
        return NULL;
    }
    for (int i = 0; i < numsSize; i++) {
        copy[i] = nums[i];
    }
    qsort(copy, (size_t)numsSize, sizeof *copy, cmp_int);

    Item *uniq = malloc((size_t)numsSize * sizeof *uniq);
    if (uniq == NULL) {
        free(copy);
        return NULL;
    }
    int m = 0;
    for (int i = 0; i < numsSize; i++) {
        if (m == 0 || uniq[m - 1].val != copy[i]) {
            uniq[m].val = copy[i];
            uniq[m].freq = 1;
            m++;
        } else {
            uniq[m - 1].freq++;
        }
    }
    free(copy);

    Item *heap = malloc((size_t)k * sizeof *heap);
    if (heap == NULL) {
        free(uniq);
        return NULL;
    }
    int hn = 0;

    for (int i = 0; i < m; i++) {
        if (hn < k) {
            heap[hn] = uniq[i];
            int j = hn++;
            while (j > 0) {                 /* 上浮 */
                int p = (j - 1) / 2;
                if (heap[p].freq <= heap[j].freq) {
                    break;
                }
                swap_item(&heap[p], &heap[j]);
                j = p;
            }
        } else if (uniq[i].freq > heap[0].freq) {
            heap[0] = uniq[i];
            sift_down(heap, 0, k);
        }
    }
    free(uniq);

    int *out = malloc((size_t)k * sizeof *out);
    if (out == NULL) {
        free(heap);
        return NULL;
    }
    for (int i = 0; i < k; i++) {
        out[i] = heap[i].val;               /* 顺序无所谓 */
    }
    *returnSize = k;
    free(heap);
    return out;
}
```

**易错点**：

- `k` 是"不同元素的个数"，不是频率。不要写成返回前 k 个元素。
- 计数时 `m == 0 || uniq[m-1].val != copy[i]` 的顺序不能反，否则 `m == 0` 时先访问 `uniq[-1]`。
- 堆里存的是 `(freq, val)`，比较键是 `freq`；如果只存 `val`，弹出时还得反查频率，复杂度会上去。
- 频率相同、又恰好卡在第 k 个边界时，题目保证答案唯一；如果题目不保证，就要定义稳定的 tie-break（比如按值排序）。
- 桶排序版本虽然 O(n)，但需要 `n+1` 个桶，且桶内元素要用链表或动态数组存；频率范围大、n 大时内存不划算。面试里说清取舍即可。
- 返回数组由调用方 `free`，LeetCode 会负责；本地测试要自己释放（示例文件里做了）。

### LC 23 · 合并 K 个升序链表（困难）

**题意**：给一个链表数组 `lists`，每条链表内部升序，把它们合并成一条升序链表，返回头结点。`listsSize` 可以为 0，数组元素可以为 `NULL`。

**思路**：小顶堆里放每条链表的当前头结点，按 `val` 比较。每次弹出全局最小结点接到结果尾部；如果它有后继，把后继压回堆。堆的大小始终不超过 K，所以每次操作 O(log K)，总共 N 次操作，O(N log K)。

**复杂度**：时间 O(N log K)，空间 O(K)，N 是所有链表的结点总数。

```c
#include <stdlib.h>

struct ListNode {
    int val;
    struct ListNode *next;
};

typedef struct {
    struct ListNode **a;
    int n;
    int cap;
} NodeHeap;

static void swap_node(struct ListNode **a, struct ListNode **b)
{
    struct ListNode *t = *a;
    *a = *b;
    *b = t;
}

static void sift_down(NodeHeap *h, int i)
{
    for (;;) {
        int l = 2 * i + 1;
        if (l >= h->n) {
            return;
        }
        int best = l;
        int r = l + 1;
        if (r < h->n && h->a[r]->val < h->a[l]->val) {
            best = r;
        }
        if (h->a[best]->val >= h->a[i]->val) {
            return;
        }
        swap_node(&h->a[i], &h->a[best]);
        i = best;
    }
}

static void heap_push(NodeHeap *h, struct ListNode *node)
{
    int j = h->n++;
    h->a[j] = node;
    while (j > 0) {
        int p = (j - 1) / 2;
        if (h->a[p]->val <= h->a[j]->val) {
            break;
        }
        swap_node(&h->a[p], &h->a[j]);
        j = p;
    }
}

static struct ListNode *heap_pop(NodeHeap *h)
{
    struct ListNode *top = h->a[0];
    h->a[0] = h->a[--h->n];
    if (h->n > 0) {
        sift_down(h, 0);
    }
    return top;
}

struct ListNode *mergeKLists(struct ListNode **lists, int listsSize)
{
    if (lists == NULL || listsSize <= 0) {
        return NULL;
    }

    NodeHeap h;
    h.a = malloc((size_t)listsSize * sizeof *h.a);
    if (h.a == NULL) {
        return NULL;
    }
    h.n = 0;
    h.cap = listsSize;

    for (int i = 0; i < listsSize; i++) {
        if (lists[i] != NULL) {
            heap_push(&h, lists[i]);
        }
    }

    struct ListNode dummy = {0, NULL};
    struct ListNode *tail = &dummy;

    while (h.n > 0) {
        struct ListNode *node = heap_pop(&h);
        tail->next = node;
        tail = node;
        if (node->next != NULL) {
            heap_push(&h, node->next);
        }
    }
    tail->next = NULL;
    free(h.a);
    return dummy.next;
}
```

**易错点**：

- `listsSize == 0` 时不能 `malloc(0)` 后继续用；先判空返回。`lists == NULL` 同理。
- 数组里可能有 `NULL` 链表，入堆前必须判 `lists[i] != NULL`，否则 `node->val` 空指针解引用。
- 堆容量开 `listsSize` 就够：每条链表最多贡献一个"当前头"。弹出后压入的是同一条链表的后继，总数不会超过 K。
- 弹出后不要忘记 `node->next` 可能为 `NULL`，此时不压堆。
- 最后 `tail->next = NULL` 是防御性写法：按算法最后一个结点一定是某条链表的尾，`next` 本来就是 `NULL`；显式置空能防止后续改代码时把结果链表接回旧链。
- 合并复用原结点，不要新建结点又忘了释放旧的；也不要对输入链表和结果链表各 `free` 一次。
- 和分治比较：堆解法 O(N log K)、O(K) 空间；分治 O(N log K)、O(log K) 栈，常数更小。K 很大时堆的比较次数是 `N log K`，分治也是，但分治的顺序扫描更缓存友好。

### LC 295 · 数据流的中位数（困难）

**题意**：设计一个数据结构，支持 `addNum(num)` 从数据流中加入整数，`findMedian()` 返回当前所有元素的中位数。偶数个时返回中间两个数的平均值。

**思路**：大顶堆 `low` 存较小的一半，小顶堆 `high` 存较大的一半。维持"左堆大小等于右堆，或比右堆多一个"以及"左堆顶 ≤ 右堆顶"。插入时按左堆顶分流，再按大小关系搬一次堆顶；查询时看大小是否相等。

**复杂度**：`addNum` O(log n)，`findMedian` O(1)，空间 O(n)。

```c
#include <stdlib.h>

typedef struct {
    int *lo;    /* 大顶堆：较小的一半 */
    int *hi;    /* 小顶堆：较大的一半 */
    int ln, lc;
    int hn, hc;
} MedianFinder;

static int better(int a, int b, int is_max)
{
    return is_max ? (a > b) : (a < b);
}

static void sift_down(int *a, int n, int i, int is_max)
{
    for (;;) {
        int l = 2 * i + 1;
        if (l >= n) {
            return;
        }
        int best = l;
        int r = l + 1;
        if (r < n && better(a[r], a[l], is_max)) {
            best = r;
        }
        if (!better(a[best], a[i], is_max)) {
            return;
        }
        int t = a[i];
        a[i] = a[best];
        a[best] = t;
        i = best;
    }
}

static void sift_up(int *a, int i, int is_max)
{
    while (i > 0) {
        int p = (i - 1) / 2;
        if (!better(a[i], a[p], is_max)) {
            return;
        }
        int t = a[i];
        a[i] = a[p];
        a[p] = t;
        i = p;
    }
}

static void push(int **a, int *n, int *cap, int v, int is_max)
{
    if (*n == *cap) {
        int nc = (*cap == 0) ? 16 : (*cap * 2);
        int *grown = realloc(*a, (size_t)nc * sizeof *grown);
        if (grown == NULL) {
            return;                 /* 演示代码：工程里应报错 */
        }
        *a = grown;
        *cap = nc;
    }
    (*a)[(*n)++] = v;
    sift_up(*a, *n - 1, is_max);
}

static int pop(int *a, int *n, int is_max)
{
    int top = a[0];
    a[0] = a[--(*n)];
    if (*n > 0) {
        sift_down(a, *n, 0, is_max);
    }
    return top;
}

MedianFinder *medianFinderCreate(void)
{
    return calloc(1, sizeof(MedianFinder));
}

void medianFinderAddNum(MedianFinder *mf, int num)
{
    if (mf->ln == 0 || num <= mf->lo[0]) {
        push(&mf->lo, &mf->ln, &mf->lc, num, 1);
    } else {
        push(&mf->hi, &mf->hn, &mf->hc, num, 0);
    }

    if (mf->ln > mf->hn + 1) {
        push(&mf->hi, &mf->hn, &mf->hc, pop(mf->lo, &mf->ln, 1), 0);
    } else if (mf->hn > mf->ln) {
        push(&mf->lo, &mf->ln, &mf->lc, pop(mf->hi, &mf->hn, 0), 1);
    }
}

double medianFinderFindMedian(MedianFinder *mf)
{
    if (mf->ln + mf->hn == 0) {
        return 0.0;
    }
    if (mf->ln == mf->hn) {
        return ((double)mf->lo[0] + (double)mf->hi[0]) / 2.0;
    }
    return (double)mf->lo[0];
}

void medianFinderFree(MedianFinder *mf)
{
    if (mf == NULL) {
        return;
    }
    free(mf->lo);
    free(mf->hi);
    free(mf);
}
```

**易错点**：

- 两个堆的大小关系反了：必须保证左堆不小于右堆、最多多一个，否则奇数个时中位数可能落在右堆顶。
- 分流条件用 `num <= lo[0]` 而不是 `<`：重复值进左堆，大小关系更稳定。用 `<` 也不会错，但要在别处多一次平衡。
- 平衡时只搬一次就够：插入只会让一边多一个，搬一个堆顶就能恢复。不要写成 while 循环搬多次（虽然也不会错，但没必要）。
- `(lo[0] + hi[0]) / 2` 用 `int` 会溢出；先转 `double`，或用 `long long`。
- 取负实现大顶堆时，`-INT_MIN` 溢出；上面的代码用 `is_max` 比较器，不取负。
- `push` 的 `realloc` 失败被忽略只是演示；工程代码要返回错误或终止。
- 空数据流调用 `findMedian` 没有定义，本地可以返回 0.0，LeetCode 保证查询前至少有一个元素。

## 复杂度账本

n 是堆中元素个数，N 是所有链表结点总数，K 是题目给定的 K，m 是不同元素个数。

| 操作 / 题目 | 时间 | 空间 | 备注 |
| --- | --- | --- | --- |
| `peek` | O(1) | O(1) | 只读 `a[0]` |
| `push` | O(log n) | O(1) | 尾部追加 + 上浮 |
| `pop` | O(log n) | O(1) | 末尾搬根 + 下沉 |
| `size` / `empty` | O(1) | O(1) | 读 `len` |
| 自底向上建堆 | O(n) | O(1) | 从 `n/2-1` 倒着下沉 |
| 自顶向下建堆（逐个 push） | O(n log n) | O(1) | 正确但常数/阶更差 |
| 堆排序 | O(n log n) | O(1) | 不稳定，缓存不友好 |
| 优先队列插入/删除 | O(log n) | O(1) | 堆的核心用途 |
| LC 215 小顶堆 | O(n log K) | O(K) | K=1 时 O(n) |
| LC 215 快速选择 | 平均 O(n)，最坏 O(n²) | O(1) | 会打乱输入，不能流式 |
| LC 215 全排序 | O(n log n) | O(n) 或 O(log n) | 不满足手写堆的要求 |
| LC 347 哈希计数 + 小顶堆 | O(n + m log K) | O(m + K) | 通用、可流式 |
| LC 347 排序计数 + 小顶堆 | O(n log n + m log K) | O(n + K) | 代码短 |
| LC 347 哈希计数 + 桶排序 | O(n + m) | O(n + m) | 频率范围必须 ≤ n |
| LC 23 小顶堆 K 路归并 | O(N log K) | O(K) | 每次弹一个、压一个后继 |
| LC 23 分治两两合并 | O(N log K) | O(log K) 栈 | 常数小、缓存友好 |
| LC 23 顺序两两合并 | O(NK) | O(1) | K 大时退化 |
| LC 295 `addNum` | O(log n) | O(1) | 1 次 push + 至多 1 次 pop/push |
| LC 295 `findMedian` | O(1) | O(1) | 只读堆顶 |
| LC 295 总空间 | — | O(n) | 两个堆合计 n 个元素 |

## 自测

1. n = 10 的完全二叉树存在 `a[0..9]`。最后一个非叶结点是谁？第一个叶结点是谁？下标 9 的父亲是谁？如果误用 1-based 公式 `parent = i/2`，下标 9 的父亲会算成谁？
   <details><summary>答案</summary>

   最后一个非叶是 `n/2 - 1 = 4`，第一个叶是 `n/2 = 5`，下标 9 的父亲是 `(9-1)/2 = 4`。0-based 下 4 的左孩子是 9、右孩子是 10（越界），所以 4 是最后一个还有孩子的结点。若误用 `i/2`，9 的父亲会算成 4——恰好也是 4，这是巧合；换成下标 8 就会算成 4，而正确父亲是 `(8-1)/2 = 3`，整棵树立刻错位。所以不能靠个别下标碰巧对来验证公式。

   </details>

2. 对 `[5, 3, 8, 1, 9, 2]` 逐个 `push` 建小顶堆，再连续 `pop`。堆顶在每一步是什么？如果改成自底向上 `heap_build`，结果数组一样吗？
   <details><summary>答案</summary>

   逐个 push 的堆数组是 `[1, 3, 2, 5, 9, 8]`，堆顶 1；连续 pop 得到 `1, 2, 3, 5, 8, 9`。本例自底向上建堆恰好也得到 `[1, 3, 2, 5, 9, 8]`，换一组输入数组就可能不同，但**堆顶和 pop 序列一定相同**。堆只保证父子关系，不保证数组唯一；不要用"数组完全相等"来测试建堆，应该测 `peek` 和连续 `pop` 的单调性。

   </details>

3. 高度 h = 3 的满二叉树有 15 个结点。自底向上建堆的总下沉次数是多少？用公式 `n - (h+1)` 验证。为什么不是 `15 × 3 = 45`？
   <details><summary>答案</summary>

   总下沉次数 = `0×8 + 1×4 + 2×2 + 3×1 = 11`，公式 `15 - (3+1) = 11`。`15 × 3` 是"每个结点都沉到最底层"的上界，但叶子（8 个）一次都不沉，高度 1 的结点最多沉 1 层，真正沉满 3 层的只有根 1 个。数量多的结点代价小，数量少的结点代价大，加权和是等比级数，收敛到 n 而不是 n log n。

   </details>

4. 求 `[5, 1, 9, 3, 7]` 的第 2 大，k = 2。小顶堆在每一步的内容是什么？如果改成"大小为 2 的大顶堆"，会错在哪？
   <details><summary>答案</summary>

   小顶堆过程：入 5 → `[5]`；入 1 → `[1,5]`；9 > 1，替换 → `[5,9]`；3 不大于 5，丢弃；7 > 5，替换 → `[7,9]`。堆顶 7 就是第 2 大（排序后 9,7,5,3,1）。大顶堆大小为 2 时，堆顶是当前最大值 9，最差的元素藏在叶子里；新元素到来时你不知道该和谁比、该淘汰谁，要找最小值得 O(K) 扫描，总代价退化成 O(nK)。**堆顶必须是你想淘汰的那一端。**

   </details>

5. 依次 `addNum(4)`、`addNum(-1)`、`addNum(3)`，双堆的内容和 `findMedian` 各是什么？为什么允许左堆多一个？
   <details><summary>答案</summary>

   4：low = `[4]`，high = `[]`，中位数 4。−1：−1 ≤ 4，进 low，low = `[4,-1]`（大顶堆顶 4），high 空，中位数 4。3：3 ≤ 4，进 low，low 变成 3 个，触发平衡，把 low 顶 4 搬到 high；low = `[-1,3]`（顶 3），high = `[4]`，中位数 3。排序后 `[-1,3,4]`，中位数 3，正确。允许左堆多一个是为了奇数个时中位数直接落在左堆顶；如果右堆多一个，就要改成读右堆顶，两条不变式必须配套。

   </details>

6. 合并 K 条链表时，堆里为什么只放 K 个结点而不是 N 个？如果把所有结点一次性压进堆，复杂度和空间各是多少？
   <details><summary>答案</summary>

   每条链表内部升序，所以某条链表的第二个结点一定不小于它的头结点；全局最小值只可能出现在某条链表的当前头。堆里放 K 个"当前头"就足够覆盖所有候选，弹出一个后把它的后继补进来，堆大小始终 ≤ K。如果一次性压入 N 个结点，建堆 O(N)，每次 pop O(log N)，总时间 O(N log N)，空间 O(N)——当 K 远小于 N 时，白白多了一个 log 因子和 N 个指针的内存。K 路归并的"K"就是堆的大小，这是算法的关键。

   </details>

7. 双堆求中位数时，为什么 `(lo[0] + hi[0]) / 2` 可能出错？给一个具体数值，并写出两种正确写法。
   <details><summary>答案</summary>

   两个堆顶都接近 `INT_MAX` 时，`int` 相加会溢出。例如 `lo[0] = hi[0] = 2_000_000_000`，`2e9 + 2e9 = 4e9 > INT_MAX ≈ 2.147e9`，溢出成负数，除以 2 得到错误的中位数。正确写法：`((double)lo[0] + (double)hi[0]) / 2.0`，或 `(long long)lo[0] + (long long)hi[0]` 后再除。注意 `lo[0] + (hi[0] - lo[0]) / 2` 也有风险：`hi[0] - lo[0]` 对极端异号值可能溢出，最稳还是先提升到更宽的类型。

   </details>

8. 堆排序已经 O(n log n) + O(1) 了，为什么 `qsort` 不直接用它？举一个堆排序不稳定的例子。
   <details><summary>答案</summary>

   堆排序不稳定、缓存不友好、对有序输入没有自适应加速，常数也比快速排序大。C++ 的 `std::sort` 通常用 introsort：主体快速排序，递归深度超过 `2 log n` 时切换到堆排序保证最坏 O(n log n)，小区间用插入排序；C 的 `qsort` 具体实现因库而异。堆排序在这里的角色是"兜底"，不是"主力"。不稳定例子：`[2a, 2b, 1]` 建大顶堆后堆顶是 2a，和末尾 1 交换得到 `[1, 2b, 2a]`，再下沉/交换后最终可能输出 `[1, 2b, 2a]`，两个 2 的相对顺序从 `2a, 2b` 变成了 `2b, 2a`。

   </details>

## 延伸

- **d 叉堆**：把 `2i+1` 换成 `d*i+1`，树高降到 `log_d n`，push 上浮更快，但 pop 下沉时要在 d 个孩子里找最小，代价 `d log_d n`。d = 4 在缓存和比较次数之间比较平衡，某些优先队列实现会用它。
- **可并堆**：二叉堆合并两个堆是 O(n)，左偏树、斜堆、二项堆、斐波那契堆把 merge 做到 O(log n) 或摊还 O(1)。斐波那契堆的 decrease-key 是 O(1)，这是 Dijkstra 理论最优 O(E + V log V) 的来源；但常数大，工程里常用配对堆或二叉堆。
- **优先队列的真实用途**：Dijkstra/Prim 的最短边选择、Huffman 编码、任务调度（最早截止优先）、事件模拟（下一个事件）、合并 K 个有序流、定时器（最小堆存到期时间）。这些场景都只关心"当前最值"，不关心全局有序，正是堆的舒适区。
- **Top-K 的其它解法**：快速选择平均 O(n)、原地，但最坏 O(n²)；计数/桶排序在值域小时 O(n)；如果数据是流式的、K 很小，大小为 K 的堆是最稳的。面试里可以三种都提，再按"是否流式、能否改输入、K 与 n 的比例"选。
- **对顶堆的变体**：滑动窗口中位数需要在窗口移动时删除元素，普通堆不支持 O(log n) 删除任意元素，常见做法是"懒删除"（堆里存值和下标，过期元素弹出时丢弃）或改用平衡树/两个 multiset。思路仍是"左半大顶 + 右半小顶"。
- **堆与排序的联系**：堆排序是"选择排序 + 堆加速选择"；优先队列是"堆的抽象接口"；`std::priority_queue`、Python 的 `heapq`、Java 的 `PriorityQueue` 都是同一个东西的不同包装。C 没有标准优先队列，所以本章手写了一个，理解它之后换语言只是换 API。
- **外部排序的 K 路归并**：大文件排序时，内存里放不下所有数据，先分块排序写临时文件，再用 K 路归并把它们合并。这里的"K 路归并"和 LC 23 是同一个算法，只是数据从链表换成了文件缓冲区；K 受文件描述符和内存限制，堆里放的是每个缓冲区的当前最小记录。
- **下一章：图**。图的 BFS 用队列，Dijkstra 用优先队列，Prim 用最小堆，拓扑排序用入度队列。本章的堆会在那里反复出现；如果现在能闭着眼睛写出 `push`/`pop` 和"大小为 K 的堆"，下一章的算法就只剩下"图怎么存"和"松弛哪条边"两个问题。
