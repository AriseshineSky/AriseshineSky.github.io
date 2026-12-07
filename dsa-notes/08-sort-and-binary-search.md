# 08 · 排序与二分查找

**一句话：** 排序是"把无序变成有序"的一次性投资，二分是"在有序上每步砍掉一半"的复利；排序选型的四个指标是时间、空间、稳定性、能否原地，而二分只有三条主线——闭区间找值、左边界 `lower_bound`、对答案二分——写错任何一处边界，代码就在某个测试点上死循环或返回假位置。

> 专栏：[数据结构与算法 · C 实现](/learning/dsa/)
> 代码：[examples/ch08_sort_search.c](./examples/ch08_sort_search.c)

## TL;DR

- 排序算法先看四个指标：**平均/最坏时间、额外空间、稳定性、是否需要随机访问**。比较排序的下界是 Ω(n log n)；计数/基数/桶排序靠"值域有限"绕过这个下界。
- 归并排序：稳定、最坏也是 O(n log n)、需要 O(n) 辅助数组；稳定性只来自合并时那一行 `if (a[i] <= a[j])`——写成 `<` 就不稳定了。
- 快速排序：平均 O(n log n)、原地、常数小；最坏 O(n²)。触发最坏情况的正是"**已排序输入 + 固定取首元素当轴**"，三数取中或随机化把这条路堵死。
- 三路快排把数组切成 `<轴 | ==轴 | >轴` 三段，等于轴的元素一次归位，于是"全相同数组"从 O(n²) 变 O(n)，只多两个指针。
- `qsort` 的比较器签名是 `int (*)(const void *, const void *)`：要返回**负数/0/正数三态**，不能返回 `a - b`（`int` 溢出、`long` 截断、`unsigned` 反转），也不能返回布尔值。
- 二分只有三个模板：**闭区间 `while (lo <= hi)`** 找具体值、**左闭右开 `while (lo < hi)`** 找边界（`lower_bound`）、**对答案二分**（对单调谓词找最小可行值）。
- `lower_bound` 的返回值是"第一个 `>= target` 的下标"，**找不到时返回 `n`**，不是 `-1`；`-1` 是 `binary_search` 的约定，两者语义不同，不能混用。
- 旋转数组仍能二分，是因为 `mid` 一定把区间切出一半**单调**：`a[lo] <= a[mid]` 时左半有序，否则右半有序；只在有序那一半里判断目标是否落区间。
- 四个高频坑：`mid = (lo + hi) / 2` 溢出、循环条件与收缩不配套导致死循环、`mid` 该 `+1`/`-1` 时漏写、返回值到底是下标还是插入位置。

## 本章要回答的问题

1. 归并、快排、堆排、计数排序，工程里按什么顺序选？"稳定"到底值多少钱？
2. 归并排序的分治怎么切、合并怎么写？稳定性来自哪一行代码、为什么辅助数组只分配一次？
3. 快排的 `partition` 到底在维护什么不变式？最坏 O(n²) 是怎么被"已有序输入"触发的？三数取中为什么能救？
4. 三路快排的三个指针 `lt / i / gt` 各管什么？为什么 `a[i] > pivot` 交换后 `i` 不前进？
5. `qsort` 的回调为什么长这样？比较器写错的几种典型症状是什么？为什么 `qsort` 不能保证稳定？
6. 二分的三个模板分别解决什么问题？区间开闭、循环条件、收缩方式、返回值这四件事怎么配套？
7. 旋转数组为什么还能对半砍？LC 875 的"答案"为什么也能二分？二分的四个坑分别长什么样？

## 1. 排序算法对照表

先把结论摆出来：**默认用库函数；要求稳定选中归并；要原地且能容忍最坏情况选快排；只关心最值用堆；值域小且是整数考虑计数/基数。**

| 算法 | 平均 | 最坏 | 额外空间 | 稳定 | 典型适用场景 |
| --- | --- | --- | --- | --- | --- |
| 插入排序 | O(n²) | O(n²) | O(1) | 是 | 小数组（n ≤ 16）、近有序、快排的收尾 |
| 冒泡排序 | O(n²) | O(n²) | O(1) | 是 | 教学；带提前退出时对近有序是 O(n) |
| 选择排序 | O(n²) | O(n²) | O(1) | 否 | 交换次数最少（≤ n−1 次）；教学 |
| 归并排序 | O(n log n) | O(n log n) | O(n) | 是 | 稳定排序、链表排序、外部排序、求逆序对 |
| 快速排序 | O(n log n) | O(n²) | O(log n) 栈 | 否 | 通用原地排序、内存敏感、缓存友好 |
| 堆排序 | O(n log n) | O(n log n) | O(1) | 否 | 最坏情况兜底、嵌入式、不允许额外内存 |
| 计数排序 | O(n + k) | O(n + k) | O(k) | 是（可写成） | 值域 k 很小（分数、年龄、字符） |
| 基数排序 | O(d(n + k)) | O(d(n + k)) | O(n + k) | 是（LSD） | 定长整数/字符串、值域可控 |
| 桶排序 | O(n + k) | O(n²) | O(n + k) | 视实现 | 数据近似均匀分布 |

### 为什么比较排序卡在 Ω(n log n)

n 个元素有 n! 种排列，每次比较只回答"是/否"一个问题，所以判定树至少要有 n! 个叶子，深度 ≥ log₂(n!) = Θ(n log n)。这不是"还没人想出更快的算法"，而是**信息论下界**：任何只靠比较的排序都不可能更快。

想突破就得**不看比较，直接看值**：计数排序用值当数组下标，基数排序按位分桶，桶排序按区间分桶。代价是它们都要求值域可控，并且通常需要额外空间，所以不是通用替代品。

### 工程里怎么选

- **能用库函数就用库函数**：`qsort`（C）或 `std::sort`（C++）。手写排序只在算法题、教学、以及"必须稳定但不想额外分配"这类特殊场景下才划算。
- **要稳定**：C 的 `qsort` **不保证稳定**。glibc 的 `qsort` 长期是归并排序（需要临时空间），2.37 起换成 introsort；musl 用 smoothsort。都不可依赖稳定性。要稳定就自己归并，或者排序时把原始下标当第二关键字。
- **要最坏可预测**：选归并或堆排。快排虽然平均更快，但最坏情况会被特意构造的输入打中（这是真实攻击面）。
- **小数组**：插入排序常数最小，几乎所有成熟实现都在 16 个元素以下切到插入排序。

## 2. 归并排序：分治与合并

### 分治的三段式

归并排序把问题拆成"排序左半、排序右半、合并两个有序段"：

```c
static void merge_sort_range(int *a, int *tmp, int lo, int hi)  /* [lo, hi) */
{
    if (hi - lo < 2) return;              /* 0 或 1 个元素天然有序 */
    int mid = lo + (hi - lo) / 2;
    merge_sort_range(a, tmp, lo, mid);    /* 左边有序 */
    merge_sort_range(a, tmp, mid, hi);    /* 右边有序 */
    merge_run(a, tmp, lo, mid, hi);       /* 合起来有序 */
}
```

递归树的形状是"每层把总长度切成两半，共 log n 层"，每层合并总代价 O(n)，所以总时间 O(n log n)——**不管输入长什么样**。这是归并相对快排最大的优势：没有最坏情况。

### 合并：两个指针 + 临时数组

合并 `a[lo, mid)` 与 `a[mid, hi)` 只需要三个指针：

```c
static void merge_run(int *a, int *tmp, int lo, int mid, int hi)
{
    int i = lo, j = mid, k = lo;

    while (i < mid && j < hi) {
        if (a[i] <= a[j]) {        /* <= 而不是 < ：相等时左边先走 */
            tmp[k++] = a[i++];
        } else {
            tmp[k++] = a[j++];
        }
    }
    while (i < mid) tmp[k++] = a[i++];   /* 右边耗尽，左边剩的照抄 */
    while (j < hi)  tmp[k++] = a[j++];   /* 左边耗尽，右边剩的照抄 */
    memcpy(a + lo, tmp + lo, (size_t)(hi - lo) * sizeof *a);
}
```

三个细节：

1. **`<=` 就是稳定性**。`a[i] == a[j]` 时先取左边，左段元素在原始数组里本来就在右边元素之前，所以相等元素的相对次序永远不变。把 `<=` 改成 `<` 编译能过、排序结果也对，但稳定性没了——这种 bug 只在"元素带 payload"时才暴露。
2. **两段里必有一段先耗尽**，剩下的那段本身有序，直接整段照抄，不需要再比较。
3. **`tmp` 要按 `a + lo` 偏移写**，不能每次都从 `tmp[0]` 开始写再拷回 `a[0]`——那样递归到右半时会把左半覆盖掉。示例代码统一用"和原数组同一下标"的约定。

### 辅助数组只分配一次

朴素写法在每层 `merge` 里 `malloc`，分配次数 O(n)，常数和碎片都难看。正确做法是**在入口分配一次，递归里共享**：

```c
void merge_sort(int *a, int n)
{
    if (a == NULL || n < 2) return;
    int *tmp = malloc((size_t)n * sizeof *tmp);
    CHECK(tmp != NULL);
    merge_sort_range(a, tmp, 0, n);
    free(tmp);
}
```

`merge_sort_range` 只接收 `tmp`、从不 `free`，所以每层都能直接用同一块缓冲区。

### 一个几乎免费的优化

如果左段最大值不超过右段最小值，两段拼起来本来就有序，合并是白干：

```c
if (a[mid - 1] <= a[mid]) return;   /* 已经整体有序，跳过合并 */
```

这一句让"完全有序"输入降到 O(n)（递归仍然要跑，但每次都是 O(1) 判断），也让 Timsort 那类自适应排序的核心思想变得直观：**先检查便宜的条件，再决定要不要做贵的工作**。

### 归并的两个天然主场

- **链表排序**：链表不能随机访问，快排的 partition 要来回跳，归并只需改 `next` 指针，且辅助空间可以做到 O(1)（快慢指针切半 + 合并）。
- **外部排序**：内存装不下时，先分块读进来排序写临时文件（run），再做 K 路归并（第 07 章的堆正好用来选 K 路的最小值）。

## 3. 快速排序：partition、三数取中与随机化

### partition 是快排的全部

快排只做一件事：**选一个轴（pivot），把数组重排成"小于轴的一堆、轴、大于轴的一堆"，然后对两堆递归**。轴归位后位置就是最终位置，不用再动。

以 Lomuto 版为例（取末尾元素为轴）：

```c
static int lomuto_partition(int *a, int lo, int hi)
{
    int pivot = a[hi];
    int i = lo;                     /* [lo, i) 是"小于 pivot"的区域 */
    for (int j = lo; j < hi; j++) {
        if (a[j] < pivot) {
            swap_int(&a[i], &a[j]);
            i++;
        }
    }
    swap_int(&a[i], &a[hi]);        /* 轴放到分界线上 */
    return i;
}
```

不变式只有一句话：**`[lo, i)` 全小于 pivot，`[i, j)` 全大于等于 pivot**。每读一个元素，要么扩大小于区（交换 + `i++`），要么把它留在原地。循环结束时 `i` 就是轴该待的位置。

`partition` 的正确性可以单独测：只看"返回下标左边全小于轴、右边全大于等于轴、元素多重集不变"三条，不需要真的排完序。示例代码里 `check_sorted` 就是用"和 `qsort` 的结果逐元素相同"来验证多重集不变。

### 最坏情况是怎么被触发的

每次 partition 都极不均匀（一侧 0 个、另一侧 n−1 个）时，递归深度是 n，总代价 O(n²)。触发条件非常具体：

- **取首元素或末元素当轴 + 输入已经有序或逆序**。这时轴永远是最大值或最小值，每轮只切掉一个元素。
- **输入全相同**（Lomuto 版）：`a[j] < pivot` 永远为假，轴被换到 `lo`，每轮也只切掉一个。

这就是为什么"给快排喂有序数组"是经典的压力测试：不是理论上的坏运气，而是**确定性的退化**。

### 三数取中：把"有序输入"变成好情况

做法很土：比较 `a[lo]`、`a[mid]`、`a[hi]` 三个值，取中位数当轴。三次比较把"有序输入取到极值轴"这条路堵死了——有序时 `a[mid]` 恰好是中间值，切分均匀，递归深度回到 O(log n)。

```c
static int median_of_three(int *a, int lo, int hi)
{
    int mid = lo + (hi - lo) / 2;
    if (a[mid] < a[lo]) swap_int(&a[mid], &a[lo]);
    if (a[hi]  < a[lo]) swap_int(&a[hi],  &a[lo]);
    if (a[hi]  < a[mid]) swap_int(&a[hi], &a[mid]);
    return mid;             /* 返回后 a[lo] <= a[mid] <= a[hi] */
}
```

注意它**顺手改动了三个位置的值**，这是可以接受的：partition 本来就要打乱数组，只要不丢元素、不重复元素就行。

### 随机化：等价手段，更好证明

随机选轴（或者先整体洗牌）也能把期望复杂度压到 O(n log n)，而且对**任何**输入（包括攻击者构造的）期望都是 O(n log n)：因为随机化之后，"每次都选到极值"的概率链式相乘，期望代价收敛。三数取中是随机化的确定性近似——快、无随机源、但对某些特意构造的"三数取中杀手输入"仍可能退化。

两者都别只做一半：**三数取中 + 小区间插入排序 + 只递归较小一侧** 是工程标配三件套。

### 只递归较小的一侧

快排的栈深度可以压到 O(log n)：每次只对较小的一侧递归，较大的一侧用 `while` 循环继续处理：

```c
while (lo < hi) {
    int p = partition(a, lo, hi);
    if (p - lo < hi - p) {
        quick_sort_range(a, lo, p - 1);   /* 递归小的一侧 */
        lo = p + 1;                       /* 大的一侧改成循环 */
    } else {
        quick_sort_range(a, p + 1, hi);
        hi = p - 1;
    }
}
```

小的一侧最多是当前长度的一半，所以递归深度 ≤ log n；大的一侧被循环消化，不占栈。

### 小区间切插入排序

`n ≤ 16` 时快排的递归开销比插入排序大。切过去不仅更快，也让"递归到底层"这件事消失：

```c
if (hi - lo + 1 <= QUICK_INSERTION_CUTOFF) {
    insertion_sort_range(a, lo, hi + 1);
    return;
}
```

注意插入排序的区间是 `[lo, hi]` 闭区间，传参时要写 `hi + 1`——**闭开区间混用是这一段最常见的 off-by-one**。

## 4. 三路快排与 qsort：重复元素和回调签名

### 两路 partition 在重复元素上的病

Lomuto 版把"等于轴"的元素全归到右边。如果数组是 `[5,5,5,5,5,5]`，每轮 partition 只把轴放到最左边，剩下 n−1 个元素继续递归——总共 n 层，O(n²)。

现实数据里重复值非常常见（状态码、年龄、分数、日志级别），所以"能处理重复"不是锦上添花。

### 三路 partition：荷兰国旗问题

用三个指针把区间切成三段，一次扫描就位：

```c
int lt = lo, gt = hi, i = lo + 1;   /* pivot = a[lo] */
while (i <= gt) {
    if (a[i] < pivot) {
        swap_int(&a[lt], &a[i]);
        lt++; i++;
    } else if (a[i] > pivot) {
        swap_int(&a[i], &a[gt]);
        gt--;                       /* 注意：i 不前进 */
    } else {
        i++;                        /* 等于轴：留在中间 */
    }
}
```

循环结束后的布局（这一段必须背下来）：

```text
[lo .......... lt-1][lt ....... gt][gt+1 ......... hi]
     < pivot            == pivot         > pivot
```

三个不变式：

- `[lo, lt)` 全 `< pivot`；
- `[lt, i)` 全 `== pivot`；
- `(gt, hi]` 全 `> pivot`；
- `[i, gt]` 是还没看的区域。

两个容易写错的地方：

1. **`a[i] > pivot` 时交换完 `gt--` 但不能 `i++`**。从 `gt` 换过来的元素还没被检查过，必须留在 `i` 位置再判一次。写成 `i++` 会漏掉元素，排序结果错但不会崩——最难查的那种。
2. **`lt` 初始是 `lo` 而不是 `lo + 1`**，因为 `pivot = a[lo]` 本身属于 `== pivot` 段，`i` 才从 `lo + 1` 开始。

三路之后，`== pivot` 的整段不需要再递归：

```c
quick_sort_range(a, lo, lt - 1, three_way);   /* 只有小于段 */
quick_sort_range(a, gt + 1, hi, three_way);   /* 只有大于段 */
```

全相同数组一轮就结束，退化问题消失：**比较次数 O(n)，递归 0 次**。

### qsort 的回调签名

C 标准库的 `qsort` 是"只能靠回调比较"的通用排序：

```c
void qsort(void *base, size_t nmemb, size_t size,
           int (*compar)(const void *, const void *));
```

`void *` 表示"我不知道元素类型"，所以比较器必须自己把指针转回真实类型：

```c
static int cmp_int_asc(const void *pa, const void *pb)
{
    int a = *(const int *)pa;
    int b = *(const int *)pb;
    return (a > b) - (a < b);   /* 三态：-1 / 0 / 1 */
}
```

`(a > b) - (a < b)` 是 C 里写三态比较的惯用法：`a > b` 得 1、`a < b` 得 0，相减得到 1/0，反向得到 −1/0，两个布尔值都参与运算，**不会溢出**。

### 比较器的四个坑

1. **`return a - b;` 会溢出**。`a = INT_MAX`、`b = -1` 时 `INT_MAX + 1` 是未定义行为（实践中回绕成 `INT_MIN`），排序结果直接乱。即使 `int` 范围内不溢出，用 `long` 元素时 `*(long *)pa - *(long *)pb` 返回 `long` 再截成 `int`，大差值也会翻号。
2. **`return a > b;` 返回布尔值**。看起来能用（`qsort` 只关心符号），但它把"相等"和"大于"混成同一个值，元素相等时比较器不满足反对称性，某些实现的快排会越界或死循环。三态必须完整。
3. **`unsigned` 元素写 `a - b` 永远非负**（无符号相减回绕成巨大正数），排序结果表现为"根本没排"。
4. **比较器必须是全序**：`cmp(a,a) == 0`，`cmp(a,b) == -cmp(b,a)`，传递性成立。写成"按绝对值比"这种非全序关系，结果未定义。

### qsort 不稳定，而且不可移植地稳定

`qsort` 不保证稳定，同一个数组在不同 libc 上可能给出不同的相等元素顺序。需要稳定时两条路：

- 自己写归并排序（本章第 2 节）；
- 给元素加一个"原始下标"字段，比较器里用下标破平：`if (key 相同) return index_a - index_b;`——**排序键变成全序，稳定性就不再是问题**。

### 结构体排序的完整写法

```c
typedef struct {
    int key;
    int idx;          /* 原始下标，用来兜底成稳定排序 */
} Item;

static int cmp_item(const void *pa, const void *pb)
{
    const Item *x = pa, *y = pb;
    if (x->key != y->key) return (x->key > y->key) - (x->key < y->key);
    return (x->idx > y->idx) - (x->idx < y->idx);
}
```

`const Item *x = pa;` 依赖 `void *` 隐式转任意对象指针（C 允许，C++ 不允许，所以在 C++ 里要写 `static_cast`）。

## 5. 二分查找的三个模板

二分的本质不是"在有序数组里找数"，而是"**在单调结构上反复砍掉一半**"。三种模板对应三种问法。

### 模板 A：闭区间找值

问法："等于 `target` 的元素在哪？找不到返回 −1。"

```c
int binary_search(const int *a, int n, int target)
{
    int lo = 0, hi = n - 1;             /* 闭区间 [lo, hi]，两端都是候选 */
    while (lo <= hi) {                  /* lo == hi 时还有一个候选 */
        int mid = lo + (hi - lo) / 2;
        if (a[mid] == target) return mid;
        if (a[mid] < target) lo = mid + 1;   /* mid 已被排除 */
        else                 hi = mid - 1;   /* mid 已被排除 */
    }
    return -1;                          /* 区间空了，确定不存在 */
}
```

要点：**闭区间的循环条件是 `lo <= hi`，收缩一律 `±1`**，因为 `mid` 已经被检查过，必须从候选里踢掉。

### 模板 B：左闭右开找边界

问法："第一个 `>= target` 的位置在哪？"（`lower_bound`）

```c
int lower_bound(const int *a, int n, int target)
{
    int lo = 0, hi = n;                 /* 左闭右开 [lo, hi)，答案可能是 n */
    while (lo < hi) {                   /* 区间非空才继续 */
        int mid = lo + (hi - lo) / 2;
        if (a[mid] < target) lo = mid + 1;   /* mid 不可能是答案 */
        else                 hi = mid;       /* mid 可能是答案，保留它 */
    }
    return lo;                          /* lo == hi，就是第一个 >= target 的位置 */
}
```

四个必须记住的点：

1. **`hi` 初始是 `n` 而不是 `n − 1`**，因为答案允许是"插到末尾"。
2. **循环条件是 `lo < hi`**，因为 `hi` 是开区间端点，不是候选。
3. **只有一边 `+1`，另一边直接 `hi = mid`**。写成 `hi = mid - 1` 会漏掉答案，写成 `lo = mid` 会死循环。
4. **返回值是 `[0, n]` 范围内的下标**，找不到时是 `n`。用它判断"存在"要写 `pos < n && a[pos] == target`。

`upper_bound`（第一个 `> target`）只差一个符号：把 `a[mid] < target` 改成 `a[mid] <= target`。有了这两个，一堆问题变成一行：

```c
int p     = lower_bound(a, n, x);              /* 第一个 >= x 的下标 */
int count = upper_bound(a, n, x) - p;          /* x 出现的次数 */
bool has_x = (p < n) && (a[p] == x);           /* x 到底存不存在 */
```

### 模板 C：对答案二分

问法："满足某个单调条件的最小值是多少？"——**答案本身是整数，且"可行性"随答案单调**。

LC 875 是最干净的模板：吃香蕉的速度 `k` 越大，耗时越少。于是"能否在 h 小时内吃完"这个谓词对 `k` 单调（`false...false, true...true`），可以二分找第一个 `true`：

```c
int lo = 1, hi = max_pile;          /* 答案一定在这个闭区间里 */
while (lo < hi) {
    int mid = lo + (hi - lo) / 2;
    if (can_finish(piles, n, mid, h)) hi = mid;   /* mid 可行：答案 ≤ mid */
    else                              lo = mid + 1; /* mid 不可行：答案 > mid */
}
return lo;                           /* 收敛到最小可行值 */
```

对答案二分要回答三个问题，缺一不可：

- **单调性**：谓词是不是"先假后真"？如果可行性不单调，二分的前提就不成立。
- **答案区间**：`lo` 与 `hi` 的初值必须覆盖答案，且两端分别"不可行/可行"。LC 875 里 `lo = 1` 不一定可行（可能要更快），但 `hi = max(piles)` 一定可行（一小时吃完一堆）；这个**不对称**是正常的，模板只要求"答案在区间内"。
- **`check` 的规模**：单调性保证正确性，但 `check` 是 O(n) 的，总代价 O(n log(max))。如果 `check` 里还有排序、还有 O(n²)，整体就会爆炸。

### 三个模板的对照

| 模板 | 区间 | 循环条件 | 收缩 | 返回 | 典型题 |
| --- | --- | --- | --- | --- | --- |
| A 找值 | 闭 `[lo, hi]` | `lo <= hi` | `lo = mid+1` / `hi = mid-1` | 下标或 −1 | LC 704 |
| B 找边界 | 左闭右开 `[lo, hi)` | `lo < hi` | `lo = mid+1` / `hi = mid` | `[0, n]` 的下标 | 找左右边界、求插入位置 |
| C 找答案 | 闭 `[lo, hi]` | `lo < hi` | `lo = mid+1` / `hi = mid` | 最小可行值 | LC 875 |

注意 B 和 C 的收缩方式**一模一样**，只是语义不同：B 的区间是"候选下标"，C 的区间是"候选答案值"。这也解释了为什么 B 的 `hi` 初值是 `n`、C 的 `hi` 初值是 `max`——都是"答案可能取到的最右端"。

## 6. 旋转数组为什么还能二分，以及二分的四个易错点

### 旋转数组的形状

把递增数组 `[0,1,2,4,5,6,7]` 在某个位置切开再拼起来，得到 `[4,5,6,7,0,1,2]`。这仍然是"两段递增"：

```text
下标:  0  1  2  3  4  5  6
值:    4  5  6  7  0  1  2
       └── 第一段 ──┘└─ 第二段 ─┘
                   ↑ 断崖（唯一的下降沿）
```

它不是整体有序，但**只在一个位置下降**。二分的核心要求是"每步能砍掉一半"，而这里的关键观察是：

> 取 `mid` 之后，`[lo, mid]` 与 `[mid, hi]` 两段里**必有一整段是单调递增的**。

证明很直观：区间 `[lo, hi]` 内至多有一个下降沿。如果 `a[lo] <= a[mid]`，说明从 `lo` 走到 `mid` 没跨过下降沿（跨过就会变小），所以左半单调；否则下降沿就在左半，右半从 `mid` 到 `hi` 没跨过它，右半单调。

于是算法：

```c
while (lo <= hi) {
    int mid = lo + (hi - lo) / 2;
    if (a[mid] == target) return mid;

    if (a[lo] <= a[mid]) {                  /* 左半有序 */
        if (a[lo] <= target && target < a[mid]) hi = mid - 1;
        else                                    lo = mid + 1;
    } else {                                /* 右半有序 */
        if (a[mid] < target && target <= a[hi]) lo = mid + 1;
        else                                    hi = mid - 1;
    }
}
return -1;
```

三个细节：

1. **判断"左半有序"用 `a[lo] <= a[mid]`，不是 `<`**。`lo == mid` 时（区间只剩两个元素），`a[lo] == a[mid]`，必须走"左半有序"分支，否则会判成右半有序而错判。
2. **有序那一半用闭区间判断**：左半是 `[a[lo], a[mid])`（`a[mid]` 已判过不等），右半是 `(a[mid], a[hi]]`。四条不等号的方向写反一条就会漏解。
3. **杂乱分支不需要额外判断**："目标不在有序那一半，就一定在另一半"。这是二分能保持 O(log n) 的原因——**一次比较决定方向，不是两次**。

### 有重复元素就不行了

当 `a[lo] == a[mid] == a[hi]` 时（比如 `[1,1,1,3,1]`），`a[lo] <= a[mid]` 成立但左半并不真的单调——无法判断哪半有序。标准解法是退化处理：

```c
if (a[lo] == a[mid] && a[mid] == a[hi]) { lo++; hi--; continue; }
```

最坏 O(n)（全相同数组），但平均仍是 O(log n)。**记住这个前提差异**：LC 33 保证元素互不相同，"含重复元素"的变体不保证，两份代码不能直接复用。

### 易错点一：mid 溢出

`int mid = (lo + hi) / 2;` 在 `lo`、`hi` 都接近 `INT_MAX` 时溢出成负数，接着 `a[mid]` 越界。虽然数组下标到不了 21 亿，但**这道题的变体（对答案二分，答案值域 1e9）经常到得了**，养成习惯：

```c
int mid = lo + (hi - lo) / 2;    /* 恒等于 floor((lo+hi)/2)，但不溢出 */
```

顺带记一下上取整写法 `lo + (hi - lo + 1) / 2`，它在"收缩写 `lo = mid`"的模板里是必需的。

### 易错点二：死循环

死循环几乎总是"区间没缩小"造成的。两个典型：

```c
/* 错：mid 可能等于 lo，lo = mid 不前进 */
while (lo < hi) {
    int mid = (lo + hi) / 2;
    if (ok(mid)) hi = mid; else lo = mid;      /* lo = mid 卡住 */
}

/* 错：闭区间却用 lo < hi，最后一个元素永远不检查 */
while (lo < hi) {
    /* lo == hi 时直接退出，nums[hi] 从没被比较过 */
}
```

自查方法：**每轮结束后，新区间必须是旧区间的真子集**。对 `lo = mid` 这种写法，要么改成 `lo = mid + 1`，要么让 `mid` 上取整。

### 易错点三：边界收缩漏 ±1

`a[mid] < target` 时 `mid` 已经确定不是答案，必须 `lo = mid + 1`。写成 `lo = mid` 会在 `lo + 1 == hi` 时死循环；而 `hi = mid - 1` 写成 `hi = mid` 则可能把答案排除在外（`lower_bound` 里恰恰要保留 `mid`）。**判断标准只有一个：`mid` 有没有被验证过。验证过就 `±1`，没验证过就保留。**

### 易错点四：返回值含义混淆

| 函数 | 找不到时返回 | 表示 |
| --- | --- | --- |
| `binary_search` | `-1` | "不存在" |
| `lower_bound` | `n` | "应插入到末尾" |
| `search_rotated` | `-1` | "不存在" |

混用会写出 `if (lower_bound(a,n,x) == -1)` 这种永远为假的判断（`lower_bound` 从不返回 −1）。同理，用 `lower_bound` 判断存在必须再查一次值：

```c
int p = lower_bound(a, n, x);
bool exists = (p < n) && (a[p] == x);   /* 少了 a[p] == x 就变成"有 >= x 的元素" */
```

还有一个隐蔽的坑：`n == 0` 时模板 A 的 `hi = n - 1 = -1`，`lo = 0`，`while (0 <= -1)` 不成立，直接返回 −1——**恰好正确**，但如果你把 `lo`/`hi` 声明成 `unsigned`，`0 <= -1` 会变成一个巨大的数，直接越界访问。**二分里的下标一律用有符号 `int`。**

## LeetCode 实战

四道题对应本章四条主线：LC 912 是"手写 O(n log n) 的稳定排序"，LC 704 是"闭区间模板的最小形态"，LC 33 是"部分有序仍能二分"，LC 875 是"对答案二分"。

> 说明：LC 912 明确要求不能直接调库排序，下面给的是完整的手写归并。`qsort` 只出现在示例文件里当"裁判"，用来交叉验证结果。

### LC 912 · 排序数组（中等）

**题意**：给整数数组 `nums`，升序排序并返回。要求时间复杂度 O(n log n)，且**不能用内置排序函数**。`1 <= numsSize <= 5*10^4`，`-5*10^4 <= nums[i] <= 5*10^4`。

**思路**：手写归并排序。相比快排，归并有三个好处：最坏也保证 O(n log n)（不会被特意构造的输入打中）、稳定、思路是"切半 + 合并"这种不会写错的形状。辅助数组在入口分配一次，递归里共享。

**复杂度**：时间 O(n log n)（最好/平均/最坏都是），空间 O(n)。

```c
#include <stdlib.h>
#include <string.h>

/* 合并 a[lo, mid) 与 a[mid, hi) */
static void merge_run(int *a, int *tmp, int lo, int mid, int hi)
{
    int i = lo, j = mid, k = lo;

    while (i < mid && j < hi) {
        if (a[i] <= a[j]) tmp[k++] = a[i++];   /* <= 保证稳定 */
        else              tmp[k++] = a[j++];
    }
    while (i < mid) tmp[k++] = a[i++];
    while (j < hi)  tmp[k++] = a[j++];

    memcpy(a + lo, tmp + lo, (size_t)(hi - lo) * sizeof *a);
}

static void msort(int *a, int *tmp, int lo, int hi)
{
    if (hi - lo < 2) return;

    int mid = lo + (hi - lo) / 2;
    msort(a, tmp, lo, mid);
    msort(a, tmp, mid, hi);
    if (a[mid - 1] <= a[mid]) return;          /* 已整体有序，跳过合并 */
    merge_run(a, tmp, lo, mid, hi);
}

int *sortArray(int *nums, int numsSize, int *returnSize)
{
    *returnSize = numsSize;
    if (nums == NULL || numsSize < 2) return nums;

    int *tmp = malloc((size_t)numsSize * sizeof *tmp);
    if (tmp == NULL) return nums;              /* 分配失败：退化为原样返回 */
    msort(nums, tmp, 0, numsSize);
    free(tmp);
    return nums;
}
```

**易错点**：

- **`tmp` 的下标必须和 `a` 一致**（用 `tmp[k]` 且 `k` 从 `lo` 起），不能每次从 `tmp[0]` 开始写——递归到右半时会覆盖左半结果。
- `merge_run` 最后一定要 `memcpy` 回 `a`，否则下一层合并读到的是旧数据；`memcpy` 长度是 `(hi - lo) * sizeof *a`，不是 `(hi - lo)` 个字节。
- `hi - lo < 2` 而不是 `< 1`：单元素也要返回，否则 `mid = lo` 会导致无限递归。
- 归并的递归深度是 log n，`n = 5*10^4` 时约 16 层，栈没问题；但**在 LeetCode 上给 `msort` 传大数组时不要在递归里 `malloc`**，5 万次分配会被判超时。
- 题目允许返回原数组（原地排），不要额外 `malloc` 一份结果数组，否则空间从 O(n) 变 O(2n)（虽然仍能过，但没必要）。

### LC 704 · 二分查找（简单）

**题意**：给升序数组 `nums`（元素互不相同）和目标 `target`，返回下标，不存在返回 −1。

**思路**：模板 A，闭区间。这道题的价值在于**把模板写对**：区间、循环条件、收缩三者必须配套。

**复杂度**：时间 O(log n)，空间 O(1)。

```c
int search(int *nums, int numsSize, int target)
{
    int lo = 0, hi = numsSize - 1;

    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (nums[mid] == target) return mid;
        if (nums[mid] < target) lo = mid + 1;
        else                    hi = mid - 1;
    }
    return -1;
}
```

**易错点**：

- `while (lo < hi)` 是错的：`numsSize == 1` 时循环一次都不进，永远返回 −1。
- `hi = mid` 是错的：`lo == hi` 时区间不再收缩，死循环。
- `numsSize == 0` 时 `hi = -1`，循环不成立返回 −1，正确——但前提是 `hi` 是有符号类型。
- 本题元素互不相同，所以返回哪个下标都是唯一解；换成"有重复元素、要求返回第一个或最后一个位置"的题，就必须改用 `lower_bound` / `upper_bound` 找边界。

### LC 33 · 搜索旋转排序数组（中等）

**题意**：升序数组在某个未知下标处被旋转（例如 `[0,1,2,4,5,6,7]` 变成 `[4,5,6,7,0,1,2]`），数组中元素**互不相同**。给 `target`，返回其下标，不存在返回 −1。要求 O(log n)。

**思路**：每轮 `mid` 之后判断哪一半单调；目标在单调那一半的范围内就收缩到那一半，否则去另一半。

**复杂度**：时间 O(log n)，空间 O(1)。

```c
int search(int *nums, int numsSize, int target)
{
    int lo = 0, hi = numsSize - 1;

    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;

        if (nums[mid] == target) return mid;

        if (nums[lo] <= nums[mid]) {                     /* 左半 [lo, mid] 有序 */
            if (nums[lo] <= target && target < nums[mid]) hi = mid - 1;
            else                                          lo = mid + 1;
        } else {                                         /* 右半 [mid, hi] 有序 */
            if (nums[mid] < target && target <= nums[hi]) lo = mid + 1;
            else                                          hi = mid - 1;
        }
    }
    return -1;
}
```

**易错点**：

- `nums[lo] <= nums[mid]` 里的 `=` 不能丢：`lo == mid` 时必须走左半分支，否则逻辑错位。
- 左半的判断是 `nums[lo] <= target && target < nums[mid]`：左边取等（`nums[lo]` 还没被排除），右边不取等（`nums[mid]` 已经判过）。右半对称：`nums[mid] < target && target <= nums[hi]`。
- 左边界必须取等：写成 `nums[lo] < target` 会把 `target == nums[lo]` 判成"不在左半"，于是跳到右半，最后返回 −1。例如 `nums = [4,5,6,7,0,1,2]`、`target = 4` 时就会漏解。
- 有重复元素时本代码会错（旋转数组的"重复元素版"），必须加 `nums[lo] == nums[mid] && nums[mid] == nums[hi]` 的退化分支：两端同时收缩一格。
- 二分终止后 `lo > hi`，返回 −1，注意不要返回 `lo`（那会返回插入位置，本题要求 −1）。

### LC 875 · 爱吃香蕉的珂珂（中等）

**题意**：`piles[i]` 是第 i 堆香蕉的数量，珂珂每小时选一堆吃 `k` 根（这堆不足 `k` 根就吃完，这一小时不能再去别的堆）。给了 `h` 小时，求能在 `h` 小时内吃完的**最小** `k`。`1 <= pilesSize <= h <= 10^9`，`piles[i] <= 10^9`。

**思路**：答案 `k` 在 `[1, max(piles)]` 里，且"能否在 h 小时内吃完"对 `k` 单调（`k` 越大越容易）。于是对答案二分，找第一个 `true`。

**复杂度**：时间 O(n log(max(piles)))，空间 O(1)。`n = 10^4`、`max = 10^9` 时约 `10^4 × 30 = 3×10^5` 次操作。

```c
#include <stdbool.h>

static bool can_finish(const int *piles, int n, int k, int h)
{
    long long hours = 0;

    for (int i = 0; i < n; i++) {
        hours += ((long long)piles[i] + k - 1) / k;   /* 向上取整 */
        if (hours > h) return false;                  /* 提前剪枝 */
    }
    return hours <= h;
}

int minEatingSpeed(int *piles, int pilesSize, int h)
{
    int lo = 1, hi = 0;

    for (int i = 0; i < pilesSize; i++) {
        if (piles[i] > hi) hi = piles[i];             /* 上界：最大堆 */
    }

    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (can_finish(piles, pilesSize, mid, h)) hi = mid;
        else                                     lo = mid + 1;
    }
    return lo;
}
```

**易错点**：

- **向上取整必须写成 `(p + k - 1) / k`**，用 `p / k` 会把余数抹掉（`piles = {3}, k = 2` 算成 1 小时，实际 2 小时）。写成 `ceil((double)p / k)` 也行但慢且有精度风险。
- **`hours` 必须是 `long long`**：`n = 10^4`、每堆 `10^9`、`k = 1` 时总小时数 10^13，`int` / `long`（32 位）直接溢出。
- `hi` 初值取 `max(piles)` 而不是 `sum(piles)`：两者都能保证"可行"（`sum` 相当于一小时吃一根），但 `max` 把区间压得更小，收敛更快。
- `lo = 1` 而不是 `0`：速度 0 永远吃不完，放进区间会让 `mid = 0` 触发除零。
- `while (lo < hi)` + `hi = mid` 是"找最小可行值"的标准组合；写成 `lo <= hi` 会多转一轮，写成 `hi = mid - 1` 会漏掉答案。
- `h >= pilesSize` 保证有解（每小时一堆），不需要处理"无解"。

## 复杂度账本

n 是数组长度，k 是值域（计数排序）或基数（基数排序），d 是位数，max 是 `piles` 最大值。

| 算法 / 题目 | 时间 | 空间 | 稳定 | 备注 |
| --- | --- | --- | --- | --- |
| 插入排序 | 最好 O(n)，平均/最坏 O(n²) | O(1) | 是 | n ≤ 16 时最快 |
| 归并排序 | O(n log n)（三种情况都是） | O(n) | 是 | 递归栈 O(log n) 另计 |
| 归并排序（链表） | O(n log n) | O(1)（自底向上） | 是 | 只改 `next`；递归版栈 O(log n) |
| 快排（两路 Lomuto） | 平均 O(n log n)，最坏 O(n²) | O(log n) 栈 | 否 | 全相同输入退化 |
| 快排（三数取中 + 三路） | 平均 O(n log n)，最坏 O(n²) | O(log n) 栈 | 否 | 重复元素多时接近 O(n) |
| 快排（随机化） | 期望 O(n log n) | O(log n) 栈 | 否 | 对任何输入期望成立 |
| 堆排序 | O(n log n) | O(1) | 否 | 最坏有保证，常数大 |
| 计数排序 | O(n + k) | O(k) | 是 | k 必须小 |
| 基数排序（LSD） | O(d(n + k)) | O(n + k) | 是 | 定长键 |
| 比较排序下界 | Ω(n log n) | — | — | 判定树 |
| LC 912 归并 | O(n log n) | O(n) | 是 | 题解主选 |
| LC 912 三路快排 | 平均 O(n log n)，最坏 O(n²) | O(log n) | 否 | 常数小，但有最坏情况 |
| LC 704 二分 | O(log n) | O(1) | — | 闭区间模板 |
| LC 33 旋转二分 | O(log n) | O(1) | — | 每轮只砍一半 |
| 旋转二分（含重复元素） | 平均 O(log n)，最坏 O(n) | O(1) | — | 退化到线性 |
| LC 875 答案二分 | O(n log max) | O(1) | — | check 是 O(n) |
| `lower_bound` / `upper_bound` | O(log n) | O(1) | — | 返回 `[0, n]` 下标 |
| `qsort` | O(n log n) 典型 | 实现相关 | 否 | 不稳定 |

## 自测

1. 对 `[5, 2, 9, 1, 5, 6]` 手工跑一遍归并排序，写出每一层合并后的数组。稳定排序后两个 5 的相对顺序如何？如果把 `a[i] <= a[j]` 改成 `<`，结果数组会不同吗？
   <details><summary>答案</summary>

   切分：`[5,2,9]` / `[1,5,6]`；再切成 `[5,2]`、`[9]`、`[1,5]`、`[6]`；继续到单元素。合并 `[5]`+`[2]` → `[2,5]`，再与 `[9]` 合并 → `[2,5,9]`；合并 `[1]`+`[5]` → `[1,5]`，与 `[6]` 合并 → `[1,5,6]`；最后合并 `[2,5,9]` 与 `[1,5,6]` → `[1,2,5,5,6,9]`。原数组里第一个 5（下标 0）在第二个 5（下标 4）之前，结果里也是它在前。把 `<=` 改成 `<` 后，最后一轮合并时 `[2,5a,9]` 的 5a 与 `[1,5b,6]` 的 5b 相等，会先取右边的 5b，输出 `[1,2,5b,5a,6,9]`——**数组值相同，顺序不同**，这就是稳定性丢失，只看数字是发现不了的。

   </details>

2. 给快排喂一个已经完全升序的 `[1,2,3,...,n]`，如果每次固定取 `a[lo]` 当轴，递归深度和比较次数各是多少？三数取中之后呢？
   <details><summary>答案</summary>

   取首元素当轴时，轴是当前最小值，切分成"空 + n−1 个"，递归深度 n，比较次数 `(n−1)+(n−2)+...+1 = n(n−1)/2`，即 O(n²)。三数取中后 `mid` 位置的值恰好是中间值，每轮切得均匀，深度 O(log n)，总比较 O(n log n)。注意三数取中**不改变"数据有序"这个事实**，它改变的是"轴恰好是极值"这个巧合；随机化是同一个目标的另一种实现。

   </details>

3. 用三路 partition 处理 `[4, 4, 4, 4, 4]`，写出 `lt / i / gt` 每一步的值和最终区间。为什么全相同数组是 O(n) 而不是 O(n²)？
   <details><summary>答案</summary>

   `pivot = a[0] = 4`，`lt = 0`、`gt = 4`、`i = 1`。每一步 `a[i] == pivot`，走 `i++`：`i` 从 1 开始，每轮加一变成 2、3、4，读到 `i = 5 > gt = 4` 时退出循环。最终 `lt = 0`、`gt = 4`，等于段是 `[0,4]` 整段，小于段和大于段都空，一次 partition 就结束，递归 0 次。总比较 4 次 = O(n)。两路 Lomuto 每轮只把轴放到一端，剩下 n−1 个继续递归，于是 n 轮、O(n²)。**差别就在"等于轴的元素是否一次归位"。**

   </details>

4. 下面这个比较器有什么问题？举出至少两个会出错的具体输入。
   ```c
   static int cmp(const void *pa, const void *pb)
   {
       return *(const int *)pa - *(const int *)pb;
   }
   ```
   <details><summary>答案</summary>

   问题一：`int` 相减可能溢出。`a = 2000000000`、`b = -2000000000` 时差值是 4e9，超出 `int` 范围，是未定义行为（实践中回绕成负数），排序结果会把大数判成小数。问题二：换成 `long` 元素时 `*(long*)pa - *(long*)pb` 返回 `long`，函数声明返回 `int`，大差值被截断，符号可能翻。问题三：换成 `unsigned` 元素时差值永远非负，`qsort` 认为"没有元素需要交换"，排序完全不生效。正确写法是 `return (a > b) - (a < b);`，只产生 −1/0/1。

   </details>

5. 写出 `lower_bound` 在 `a = [1,3,3,3,7]` 上查询 `0 / 3 / 5 / 8` 的返回值，并说明每次循环 `lo`、`hi`、`mid` 怎么走（任选一个查询展开）。
   <details><summary>答案</summary>

   返回值依次是 `0`、`1`、`4`、`5`（`n = 5`）。查 `3`：`lo=0, hi=5`，`mid=2`，`a[2]=3 >= 3` → `hi=2`；`lo=0, hi=2`，`mid=1`，`a[1]=3 >= 3` → `hi=1`；`lo=0, hi=1`，`mid=0`，`a[0]=1 < 3` → `lo=1`；`lo == hi == 1`，返回 1，即第一个 3 的下标。查 `8`：每次 `a[mid] < 8` 都成立，`lo` 一路涨到 5，返回 5 = n，表示"应插到末尾"。**注意它从不返回 −1。**

   </details>

6. 旋转数组 `[6,7,8,1,2,3,4,5]` 中查 `target = 2`，写出每轮的 `lo / mid / hi` 与走了哪一半。
   <details><summary>答案</summary>

   初始 `lo=0, hi=7`，`mid=3`，`a[3]=1 != 2`。`a[lo]=6 > a[mid]=1`，说明左半跨过了下降沿，于是走"右半有序"分支（右半是 `1,2,3,4,5`，确实单调）；判断 `a[mid]=1 < 2 && 2 <= a[hi]=5` 成立 → `lo = 4`。第二轮 `lo=4, hi=7`，`mid=5`，`a[5]=3 != 2`；`a[lo]=2 <= a[mid]=3` 成立，左半 `[4,5]` 单调，判断 `a[lo]=2 <= 2 && 2 < a[mid]=3` 成立 → `hi = mid - 1 = 4`。第三轮 `lo=hi=4`，`mid=4`，`a[4]=2`，返回 4。**注意每轮只做一次"哪半有序"判断 + 一次"目标在不在这一半"判断，这就是它能保持 O(log n) 的原因。**

   </details>

7. `can_finish` 里的 `hours` 用 `int` 行不行？既然有 `if (hours > h) return false;` 的提前剪枝，是不是就不会溢出了？`(piles[i] + k - 1)` 这个加法有风险吗？
   <details><summary>答案</summary>

   不行。`n = 10^4`、每堆 `10^9`、`k = 1` 时总耗时是 `10^13` 量级，`int` 上限只有 `2.147×10^9`。提前剪枝确实挡住了本题约束内（`h <= 10^9`）的大部分溢出——累加上限约 `h + max(pile)`，还在 `int` 内——但这是**靠输入约束兜底**：一旦把剪枝改写成"先求总和再比较"、把 `h` 上界放宽（题目变体、或复用到别的题），溢出立刻出现，`hours` 回绕成负数，`hours > h` 恒假，`can_finish` 反而返回 `true`，二分收敛到不可行的答案。所以 `hours` 一律用 `long long`。另外 `(piles[i] + k - 1)` 里的加法也必须先把 `piles[i]` 转成 `long long`——`piles[i]` 接近 `INT_MAX` 时，`piles[i] + k - 1` 会先溢出再参与除法。

   </details>

8. 一个长度为 1000 的有序数组，用 `binary_search` 最多比较多少次？用 `lower_bound` 呢？为什么是同一个数量级？
   <details><summary>答案</summary>

   `binary_search` 最多 `⌈log₂(1000+1)⌉ = 10` 次循环；`lower_bound` 的区间长度从 1000 开始每次减半，`⌈log₂ 1000⌉ = 10` 次。两者都是"每轮把候选集减半"，差别只在循环条件（`lo <= hi` vs `lo < hi`）和返回值语义，所以**比较次数量级相同，最多差一次**。这也是为什么 `lower_bound` 可以用来查值：`O(log n)` 找边界再加一次 `a[pos] == target` 判断，总代价不变。

   </details>

## 延伸

- **Timsort 与自适应排序**：Python 的 `sorted`、Java 的对象排序都用 Timsort——先找天然递增/递减的 run，短的用插入排序补齐，再用归并合并 run。它利用"真实数据常常部分有序"这一点，最好情况 O(n)。归并的"跳过已有序段"那一句是它的最小内核。
- **introsort 与 pdqsort**：C++ 的 `std::sort` 是 introsort：快排为主，递归深度超过 `2 log n` 切换到堆排序保证最坏 O(n log n)，小区间插入排序。pdqsort 再加"检测到退化模式就换 partition 策略"，比 introsort 快 10%–20%。**工业界的"快排"从来不是纯快排。**
- **外部排序**：数据大于内存时，分块排序写临时文件（run），再 K 路归并。选 K 的关键是"缓冲区个数 × 块大小 ≤ 内存"，堆（第 07 章）用来从 K 个当前记录里选最小。数据库的 `ORDER BY`、`GROUP BY` 溢出到磁盘时走的就是这条路。
- **基数排序的两种方向**：LSD（从最低位开始，必须稳定）和 MSD（从最高位开始，可以提前分桶递归）。字符串排序用的 MSD + 三向快排（Bentley-Sedgewick）是"三路 partition 按字符切"的直接应用，和本章的三路快排是同一个思想。
- **`bsearch` 与 `lower_bound` 的差别**：C 标准库的 `bsearch` 只告诉你"在不在"，不告诉你"第一个在哪"。要去重、要计数、要范围查询，都得自己写 `lower_bound`/`upper_bound`。C++ 的 `std::lower_bound` 就是模板 B，支持自定义比较器。
- **浮点二分与三分搜索**：浮点二分的终止条件是"区间长度小于 eps"而不是 `lo < hi`；三分搜索用于单峰/单谷函数的极值，每轮比较 `m1`、`m2` 两点丢掉一段，代价是每轮两次求值。
- **二分 + 贪心/DP**："分割数组的最大值""运载能力""制作 m 束花"这一类题都是"答案二分 + O(n) 的贪心 check"。识别特征是题目问"**最小/最大的某个容量/速度/天数，使得……可行**"，且可行性随答案单调。这类题的难点不在二分，在写出正确的 `check`。
- **下一章：图**。图的存储（邻接矩阵/邻接表）、BFS/DFS、拓扑排序、Dijkstra、并查集、最小生成树。排序在这里的作用变成了"Kruskal 按边权排序"和"Dijkstra 用优先队列取最小边"——本章的两种能力会在那里反复出现。
