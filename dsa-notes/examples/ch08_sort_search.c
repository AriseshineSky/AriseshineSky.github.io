/*
 * ch08_sort_search.c —— 排序与二分查找：手写归并/快排，再到四道 LeetCode。
 *
 * 本章要建立的肌肉记忆：
 *   1. 归并排序是"先分到单元素，再把两段有序的相邻区间合并"，合并时用
 *      <= 取左边，稳定性就来自这一个符号；辅助数组只分配一次，O(n) 空间；
 *   2. 快排的全部内容就是 partition：选轴、把小于轴的挪到左边、大于轴的
 *      挪到右边、轴归位，然后递归两半。三数取中把"已有序输入"从 O(n^2)
 *      的最坏情况里救出来，随机化是另一个等价手段；
 *   3. 三路快排把数组切成 <轴 | ==轴 | >轴 三段，重复元素一次扫平，
 *      全相同数组从 O(n^2) 变成 O(n)；
 *   4. 二分只有三种写法值得背：闭区间 while (l <= r)、左边界 lower_bound
 *      （左闭右开 while (l < r)）、以及"对答案二分"（单调谓词 + 找最小可行值）；
 *   5. 旋转数组仍能二分，是因为 mid 一定把区间切出一半"单调"的：要么
 *      [lo, mid] 有序，要么 [mid, hi] 有序，先判断目标在不在有序那一半；
 *   6. 二分的四个坑：mid 用 (l + r) / 2 会溢出、区间开闭与收缩不配套会死循环、
 *      返回值到底是"下标"还是"第一个 >= 的位置"、找不到时返回 -1 还是 n。
 *
 * 编译运行：make ch08_sort_search && ./ch08_sort_search
 */
#include "ds.h"

/* ================= 0. 工具 ================= */

static void swap_int(int *a, int *b)
{
    int t = *a;
    *a = *b;
    *b = t;
}

static bool is_sorted(const int *a, int n)
{
    for (int i = 1; i < n; i++) {
        if (a[i - 1] > a[i]) {
            return false;
        }
    }
    return true;
}

static int cmp_int_asc(const void *pa, const void *pb)
{
    int a = *(const int *)pa;
    int b = *(const int *)pb;

    return (a > b) - (a < b);
}

/* 确定性 LCG：不依赖 rand() 的实现，每次运行数据一样，断言才可复现。 */
static unsigned int g_seed = 20250808u;

static int rand_int(int lo, int hi) /* 闭区间 [lo, hi] */
{
    g_seed = g_seed * 1103515245u + 12345u;
    return lo + (int)((g_seed >> 16) % (unsigned int)(hi - lo + 1));
}

/* ================= 1. 归并排序：[lo, hi) 两段有序区间合并 ================= */

/*
 * 合并 a[lo, mid) 与 a[mid, hi) 到 tmp[lo, hi)，再整体搬回 a。
 * 取左边用 <= ：相等时左边先走，相对次序不变 —— 这就是稳定。
 */
static void merge_run(int *a, int *tmp, int lo, int mid, int hi)
{
    int i = lo;
    int j = mid;
    int k = lo;

    while (i < mid && j < hi) {
        if (a[i] <= a[j]) {
            tmp[k++] = a[i++];
        } else {
            tmp[k++] = a[j++];
        }
    }
    while (i < mid) {
        tmp[k++] = a[i++];
    }
    while (j < hi) {
        tmp[k++] = a[j++];
    }
    memcpy(a + lo, tmp + lo, (size_t)(hi - lo) * sizeof *a);
}

static void merge_sort_range(int *a, int *tmp, int lo, int hi)
{
    if (hi - lo < 2) {
        return; /* 0 或 1 个元素天然有序 */
    }

    int mid = lo + (hi - lo) / 2;
    merge_sort_range(a, tmp, lo, mid);
    merge_sort_range(a, tmp, mid, hi);

    /* 两段已整体有序时合并是白干：这一句让"近有序"输入接近 O(n)。 */
    if (a[mid - 1] <= a[mid]) {
        return;
    }
    merge_run(a, tmp, lo, mid, hi);
}

void merge_sort(int *a, int n)
{
    if (a == NULL || n < 2) {
        return;
    }

    int *tmp = malloc((size_t)n * sizeof *tmp);
    CHECK(tmp != NULL);
    merge_sort_range(a, tmp, 0, n);
    free(tmp);
}

/* ================= 2. 快速排序：三数取中 + 两种 partition ================= */

#define QUICK_INSERTION_CUTOFF 16

/* 小区间用插入排序收尾：比继续递归快，也顺手把递归深度压下去。 */
static void insertion_sort_range(int *a, int lo, int hi) /* [lo, hi) */
{
    for (int i = lo + 1; i < hi; i++) {
        int v = a[i];
        int j = i - 1;

        while (j >= lo && a[j] > v) {
            a[j + 1] = a[j];
            j--;
        }
        a[j + 1] = v;
    }
}

/*
 * 三数取中：把 lo / mid / hi 三个位置排好，返回中位数的下标。
 * 返回后保证 a[lo] <= a[mid] <= a[hi]，于是 a[mid] 是三者中间值。
 * 输入原本有序时，mid 位置恰好是中间值，递归深度从 O(n) 变回 O(log n)。
 */
static int median_of_three(int *a, int lo, int hi)
{
    int mid = lo + (hi - lo) / 2;

    if (a[mid] < a[lo]) {
        swap_int(&a[mid], &a[lo]);
    }
    if (a[hi] < a[lo]) {
        swap_int(&a[hi], &a[lo]);
    }
    if (a[hi] < a[mid]) {
        swap_int(&a[hi], &a[mid]);
    }
    return mid;
}

/*
 * 两路 partition（Lomuto）：pivot 值放到末尾，< pivot 的全塞到左边。
 * 缺点：全相同元素时每轮只归位一个，退化成 O(n^2)。
 */
static int lomuto_partition(int *a, int lo, int hi)
{
    int mid = median_of_three(a, lo, hi);

    swap_int(&a[mid], &a[hi]);
    int pivot = a[hi];
    int i = lo;

    for (int j = lo; j < hi; j++) {
        if (a[j] < pivot) {
            swap_int(&a[i], &a[j]);
            i++;
        }
    }
    swap_int(&a[i], &a[hi]);
    return i;
}

/*
 * 三路 partition（荷兰国旗）：循环结束时
 *   [lo, lt)  < pivot
 *   [lt, gt]  == pivot
 *   (gt, hi]  > pivot
 * 等于 pivot 的元素一次归位，下一轮不再参与。
 */
static void quick_sort_range(int *a, int lo, int hi, bool three_way)
{
    while (lo < hi) {
        if (hi - lo + 1 <= QUICK_INSERTION_CUTOFF) {
            insertion_sort_range(a, lo, hi + 1);
            return;
        }

        if (three_way) {
            int mid = median_of_three(a, lo, hi);

            swap_int(&a[lo], &a[mid]);
            int pivot = a[lo];
            int lt = lo;
            int gt = hi;
            int i = lo + 1;

            while (i <= gt) {
                if (a[i] < pivot) {
                    swap_int(&a[lt], &a[i]);
                    lt++;
                    i++;
                } else if (a[i] > pivot) {
                    swap_int(&a[i], &a[gt]);
                    gt--; /* 换过来的是没看过的元素，i 不前进 */
                } else {
                    i++;
                }
            }

            /* 只递归较小的一半，大的一半用循环做 —— 栈深度 O(log n)。 */
            if (lt - lo < hi - gt) {
                quick_sort_range(a, lo, lt - 1, three_way);
                lo = gt + 1;
            } else {
                quick_sort_range(a, gt + 1, hi, three_way);
                hi = lt - 1;
            }
        } else {
            int p = lomuto_partition(a, lo, hi);

            if (p - lo < hi - p) {
                quick_sort_range(a, lo, p - 1, three_way);
                lo = p + 1;
            } else {
                quick_sort_range(a, p + 1, hi, three_way);
                hi = p - 1;
            }
        }
    }
}

void quick_sort_ex(int *a, int n, bool three_way)
{
    if (a == NULL || n < 2) {
        return;
    }
    quick_sort_range(a, 0, n - 1, three_way);
}

/* 默认入口：三数取中 + 三路 partition（重复元素多也不怕）。 */
void quick_sort(int *a, int n)
{
    quick_sort_ex(a, n, true);
}

/* ================= 3. 二分查找的三种模板 ================= */

/* 模板 A：闭区间 [lo, hi]。找不到返回 -1。 */
int binary_search(const int *a, int n, int target)
{
    int lo = 0;
    int hi = n - 1;

    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2; /* 不用 (lo + hi) / 2，防溢出 */

        if (a[mid] == target) {
            return mid;
        }
        if (a[mid] < target) {
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    return -1;
}

/*
 * 模板 B：左闭右开 [0, n)。返回第一个 >= target 的下标；
 * target 比所有元素都大时返回 n（"插入位置"的语义）。
 */
int lower_bound(const int *a, int n, int target)
{
    int lo = 0;
    int hi = n;

    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;

        if (a[mid] < target) {
            lo = mid + 1; /* mid 一定不是答案 */
        } else {
            hi = mid; /* mid 可能是答案，保留 */
        }
    }
    return lo;
}

/* 顺手写一个 upper_bound：第一个 > target 的下标，区间写法完全对称。 */
int upper_bound(const int *a, int n, int target)
{
    int lo = 0;
    int hi = n;

    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;

        if (a[mid] <= target) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}

/* ================= 4. 模板 C：对答案二分（LC 875） ================= */

/*
 * 谓词：速度 k 时能否在 h 小时内吃完。k 越大耗时越少 —— 单调。
 * 注意向上取整：(p + k - 1) / k 必须用 long long 累加，防溢出。
 */
static bool can_finish(const int *piles, int n, int k, int h)
{
    long long hours = 0;

    for (int i = 0; i < n; i++) {
        hours += ((long long)piles[i] + k - 1) / k;
        if (hours > h) {
            return false; /* 提前剪枝，也顺便防 hours 继续变大 */
        }
    }
    return hours <= h;
}

/*
 * 答案区间是 [1, max(piles)]：下界 1（不能停），上界取最大堆
 * （一小时吃完一堆，n 堆 n 小时，一定可行）。
 */
int min_eating_speed(const int *piles, int n, int h)
{
    int lo = 1;
    int hi = 0;

    for (int i = 0; i < n; i++) {
        if (piles[i] > hi) {
            hi = piles[i];
        }
    }
    if (hi == 0) {
        return 1; /* 空数组：LeetCode 不会给，这里给个确定值 */
    }

    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;

        if (can_finish(piles, n, mid, h)) {
            hi = mid; /* mid 可行，答案可能是它，也可能是更小的 */
        } else {
            lo = mid + 1; /* mid 不可行，答案严格更大 */
        }
    }
    return lo;
}

/* ================= 5. 旋转数组里的二分（LC 33） ================= */

/*
 * 前提：无重复元素（LC 33）。mid 一定把 [lo, hi] 切出一半单调：
 *   a[lo] <= a[mid]  => 左半 [lo, mid] 有序
 *   否则              => 右半 [mid, hi] 有序
 * 只在"有序的那一半"里判断目标是否落在区间内，落入就收缩到那一半。
 */
int search_rotated(const int *a, int n, int target)
{
    int lo = 0;
    int hi = n - 1;

    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;

        if (a[mid] == target) {
            return mid;
        }

        if (a[lo] <= a[mid]) { /* 左半有序（lo == mid 时也走这条） */
            if (a[lo] <= target && target < a[mid]) {
                hi = mid - 1;
            } else {
                lo = mid + 1;
            }
        } else { /* 右半有序 */
            if (a[mid] < target && target <= a[hi]) {
                lo = mid + 1;
            } else {
                hi = mid - 1;
            }
        }
    }
    return -1;
}

/* ================= 6. 测试辅助 ================= */

/*
 * 三重校验：结果升序、与 qsort 的参考结果逐元素相同（等价于"多重集不变"）、
 * 长度没被动过。qsort 在这里只当裁判，不当答案。
 */
static void check_sorted(const int *got, const int *orig, int n, const char *what)
{
    int *ref = NULL;

    CHECK(is_sorted(got, n));
    if (n > 0) {
        ref = malloc((size_t)n * sizeof *ref);
        CHECK(ref != NULL);
        memcpy(ref, orig, (size_t)n * sizeof *ref);
        qsort(ref, (size_t)n, sizeof *ref, cmp_int_asc);
        for (int i = 0; i < n; i++) {
            if (got[i] != ref[i]) {
                fprintf(stderr, "FAIL %s: index %d got %d want %d\n",
                        what, i, got[i], ref[i]);
                exit(1);
            }
        }
        free(ref);
    }
}

/* 朴素线性扫描版 lower_bound，用来交叉验证二分的返回下标。 */
static int lower_bound_naive(const int *a, int n, int target)
{
    int i = 0;

    while (i < n && a[i] < target) {
        i++;
    }
    return i;
}

int main(void)
{
    /* ---------- 归并排序：空 / 单元素 / 两元素 / 已知样例 ---------- */
    int empty[1] = {0};
    merge_sort(empty, 0); /* 空数组不能崩 */
    merge_sort(NULL, 0);
    CHECK(is_sorted(empty, 0));

    int one[] = {42};
    merge_sort(one, 1);
    CHECK_EQ_INT(one[0], 42);

    int two[] = {9, 3};
    merge_sort(two, 2);
    CHECK_EQ_INT(two[0], 3);
    CHECK_EQ_INT(two[1], 9);

    int sample[] = {5, 2, 9, 1, 5, 6};
    int sample_orig[] = {5, 2, 9, 1, 5, 6};
    merge_sort(sample, (int)ARRAY_LEN(sample));
    check_sorted(sample, sample_orig, (int)ARRAY_LEN(sample), "merge_sort sample");

    /* ---------- 归并排序：逆序 / 全相同 / 已有序 ---------- */
    int rev[] = {9, 7, 5, 3, 1, 0, -2};
    int rev_orig[] = {9, 7, 5, 3, 1, 0, -2};
    merge_sort(rev, (int)ARRAY_LEN(rev));
    check_sorted(rev, rev_orig, (int)ARRAY_LEN(rev), "merge_sort reverse");
    CHECK_EQ_INT(rev[0], -2);
    CHECK_EQ_INT(rev[ARRAY_LEN(rev) - 1], 9);

    int same[] = {7, 7, 7, 7, 7};
    int same_orig[] = {7, 7, 7, 7, 7};
    merge_sort(same, (int)ARRAY_LEN(same));
    check_sorted(same, same_orig, (int)ARRAY_LEN(same), "merge_sort all-equal");

    int asc[] = {1, 2, 3, 4, 5};
    int asc_orig[] = {1, 2, 3, 4, 5};
    merge_sort(asc, (int)ARRAY_LEN(asc));
    check_sorted(asc, asc_orig, (int)ARRAY_LEN(asc), "merge_sort ascending");

    /* ---------- 归并排序：随机数组（小值域制造重复 + 大值域） ---------- */
    const int sizes[] = {0, 1, 2, 3, 7, 16, 17, 64, 257};

    for (int s = 0; s < (int)ARRAY_LEN(sizes); s++) {
        int n = sizes[s];
        /* 至少分配 1 个槽位：n == 0 时 memcpy 也不接触空指针（UBSan 会管）。 */
        size_t cap = (size_t)(n > 0 ? n : 1);
        int *a = malloc(cap * sizeof *a);
        int *orig = malloc(cap * sizeof *orig);

        CHECK(a != NULL && orig != NULL);

        for (int pass = 0; pass < 2; pass++) {
            int lo = pass == 0 ? -20 : -1000000000;
            int hi = pass == 0 ? 20 : 1000000000;
            for (int i = 0; i < n; i++) {
                a[i] = rand_int(lo, hi);
            }
            memcpy(orig, a, (size_t)n * sizeof *a);
            merge_sort(a, n);
            check_sorted(a, orig, n, "merge_sort random");
        }

        /* 同一个乱数组，换三路快排再验一遍（含大量重复值） */
        for (int i = 0; i < n; i++) {
            a[i] = rand_int(-5, 5);
        }
        memcpy(orig, a, (size_t)n * sizeof *a);
        quick_sort(a, n);
        check_sorted(a, orig, n, "quick_sort random-dups");

        /* 经典两路快排只在小区间验，全相同输入它本来就是 O(n^2) */
        if (n <= 64) {
            for (int i = 0; i < n; i++) {
                a[i] = rand_int(-3, 3);
            }
            memcpy(orig, a, (size_t)n * sizeof *a);
            quick_sort_ex(a, n, false);
            check_sorted(a, orig, n, "quick_sort two-way");
        }

        free(a);
        free(orig);
    }

    /* ---------- 快排边界：全相同、已有序、逆序、单元素 ---------- */
    int q_same[100];
    for (int i = 0; i < 100; i++) {
        q_same[i] = 4;
    }
    int q_same_orig[100];
    memcpy(q_same_orig, q_same, sizeof q_same);
    quick_sort(q_same, 100);
    check_sorted(q_same, q_same_orig, 100, "quick_sort all-equal");

    int q_asc[300];
    int q_asc_orig[300];
    for (int i = 0; i < 300; i++) {
        q_asc[i] = i;
        q_asc_orig[i] = i;
    }
    quick_sort(q_asc, 300);
    check_sorted(q_asc, q_asc_orig, 300, "quick_sort ascending");

    int q_desc[300];
    int q_desc_orig[300];
    for (int i = 0; i < 300; i++) {
        q_desc[i] = 300 - i;
        q_desc_orig[i] = 300 - i;
    }
    quick_sort(q_desc, 300);
    check_sorted(q_desc, q_desc_orig, 300, "quick_sort descending");

    int q_one[] = {1};
    quick_sort(q_one, 1);
    CHECK_EQ_INT(q_one[0], 1);
    quick_sort(NULL, 0);

    /* ---------- lower_bound / upper_bound 语义 ---------- */
    int sorted[] = {1, 2, 2, 2, 3, 5};
    const int sn = (int)ARRAY_LEN(sorted);

    CHECK_EQ_INT(lower_bound(sorted, sn, 2), 1); /* 第一个 2 */
    CHECK_EQ_INT(lower_bound(sorted, sn, 3), 4);
    CHECK_EQ_INT(lower_bound(sorted, sn, 4), 5); /* 4 不存在：插入位置 */
    CHECK_EQ_INT(lower_bound(sorted, sn, 0), 0); /* 比所有元素都小 */
    CHECK_EQ_INT(lower_bound(sorted, sn, 6), sn); /* 比所有元素都大：n */
    CHECK_EQ_INT(lower_bound(sorted, 0, 9), 0); /* 空数组 */

    CHECK_EQ_INT(upper_bound(sorted, sn, 2), 4); /* 第一个 > 2 */
    CHECK_EQ_INT(upper_bound(sorted, sn, 5), sn);
    CHECK_EQ_INT(upper_bound(sorted, sn, 0), 0);

    /* 交叉验证：随机数组上二分与线性扫描必须给出同一个下标 */
    for (int t = 0; t < 200; t++) {
        int n = rand_int(0, 40);
        int buf[40];
        for (int i = 0; i < n; i++) {
            buf[i] = rand_int(-10, 10);
        }
        quick_sort(buf, n);
        int target = rand_int(-12, 12);
        int got = lower_bound(buf, n, target);
        int want = lower_bound_naive(buf, n, target);

        CHECK_EQ_INT(got, want);
        /* 语义自检：位置之前全部 < target，位置上（若存在）>= target */
        CHECK(got >= 0 && got <= n);
        for (int i = 0; i < got; i++) {
            CHECK(buf[i] < target);
        }
        for (int i = got; i < n; i++) {
            CHECK(buf[i] >= target);
        }
    }

    /* ---------- binary_search：闭区间模板 ---------- */
    int bs[] = {-5, -1, 0, 3, 3, 8, 12};
    const int bn = (int)ARRAY_LEN(bs);

    CHECK_EQ_INT(binary_search(bs, bn, -5), 0);
    CHECK_EQ_INT(binary_search(bs, bn, 12), bn - 1);
    CHECK_EQ_INT(binary_search(bs, bn, 0), 2);
    CHECK(binary_search(bs, bn, 3) == 3 || binary_search(bs, bn, 3) == 4);
    CHECK_EQ_INT(binary_search(bs, bn, 4), -1);
    CHECK_EQ_INT(binary_search(bs, bn, -6), -1);
    CHECK_EQ_INT(binary_search(bs, bn, 13), -1);
    CHECK_EQ_INT(binary_search(bs, 0, 1), -1); /* 空数组 */

    int bs_one[] = {6};
    CHECK_EQ_INT(binary_search(bs_one, 1, 6), 0);
    CHECK_EQ_INT(binary_search(bs_one, 1, 5), -1);

    /* ---------- LC 33：旋转数组 ---------- */
    int rot[] = {4, 5, 6, 7, 0, 1, 2};
    const int rn = (int)ARRAY_LEN(rot);

    CHECK_EQ_INT(search_rotated(rot, rn, 0), 4);
    CHECK_EQ_INT(search_rotated(rot, rn, 4), 0);
    CHECK_EQ_INT(search_rotated(rot, rn, 2), 6);
    CHECK_EQ_INT(search_rotated(rot, rn, 7), 3);
    CHECK_EQ_INT(search_rotated(rot, rn, 3), -1); /* 不存在 */
    CHECK_EQ_INT(search_rotated(rot, rn, -1), -1); /* 小于最小值 */
    CHECK_EQ_INT(search_rotated(rot, rn, 8), -1); /* 大于最大值 */

    /* 旋转点在 0 号位：等于普通有序数组 */
    int rot0[] = {0, 1, 2, 4, 5, 6, 7};
    CHECK_EQ_INT(search_rotated(rot0, (int)ARRAY_LEN(rot0), 0), 0);
    CHECK_EQ_INT(search_rotated(rot0, (int)ARRAY_LEN(rot0), 7), 6);
    CHECK_EQ_INT(search_rotated(rot0, (int)ARRAY_LEN(rot0), 3), -1);

    /* 旋转点在末尾（等价于整体右移一位）：{5,1,2,3,4} */
    int rot_end[] = {5, 1, 2, 3, 4};
    CHECK_EQ_INT(search_rotated(rot_end, (int)ARRAY_LEN(rot_end), 5), 0);
    CHECK_EQ_INT(search_rotated(rot_end, (int)ARRAY_LEN(rot_end), 4), 4);
    CHECK_EQ_INT(search_rotated(rot_end, (int)ARRAY_LEN(rot_end), 6), -1);

    /* 全部同值：无重复前提被破坏，这里只保证不崩（LC 33 不测这种输入） */
    int rot_same[] = {1, 1, 1};
    CHECK(search_rotated(rot_same, (int)ARRAY_LEN(rot_same), 1) >= 0);

    int rot_one[] = {1};
    CHECK_EQ_INT(search_rotated(rot_one, 1, 1), 0);
    CHECK_EQ_INT(search_rotated(rot_one, 1, 2), -1);
    CHECK_EQ_INT(search_rotated(rot_one, 0, 1), -1); /* 空数组 */
    CHECK_EQ_INT(search_rotated(NULL, 0, 1), -1);

    /* 交叉验证：随机旋转数组里，二分结果必须与线性扫描一致 */
    for (int t = 0; t < 200; t++) {
        int n = rand_int(1, 30);
        int buf[30];
        int pivot = rand_int(0, n - 1);

        /* 生成 "0..n-1 的递增序列再旋转"：严格递增 + 唯一峰谷结构 */
        for (int i = 0; i < n; i++) {
            buf[i] = (i - pivot + n) % n;
        }
        int target = rand_int(-1, n);
        int got = search_rotated(buf, n, target);
        int want = -1;

        for (int i = 0; i < n; i++) {
            if (buf[i] == target) {
                want = i;
                break;
            }
        }
        CHECK_EQ_INT(got, want);
    }

    /* ---------- LC 875：对答案二分 ---------- */
    int piles1[] = {3, 6, 7, 11};
    CHECK_EQ_INT(min_eating_speed(piles1, (int)ARRAY_LEN(piles1), 8), 4);

    int piles2[] = {30, 11, 23, 4, 20};
    CHECK_EQ_INT(min_eating_speed(piles2, (int)ARRAY_LEN(piles2), 5), 30);
    CHECK_EQ_INT(min_eating_speed(piles2, (int)ARRAY_LEN(piles2), 6), 23);

    /* h == n：一小时一堆，速度必须等于最大堆 */
    int piles3[] = {1, 1, 1, 1};
    CHECK_EQ_INT(min_eating_speed(piles3, (int)ARRAY_LEN(piles3), 4), 1);

    /* h 极小（== n）且堆很大 */
    int piles4[] = {312884470};
    CHECK_EQ_INT(min_eating_speed(piles4, 1, 1), 312884470);

    /* h 很宽松：速度 1 就够 */
    int piles5[] = {2, 2};
    CHECK_EQ_INT(min_eating_speed(piles5, (int)ARRAY_LEN(piles5), 100), 1);

    /* 边界：最小可行速度可行，再慢一点就不可行（单调性自检） */
    for (int t = 0; t < 100; t++) {
        int n = rand_int(1, 8);
        int buf[8];
        int sum = 0;

        for (int i = 0; i < n; i++) {
            buf[i] = rand_int(1, 50);
            sum += buf[i];
        }
        int h = rand_int(n, sum); /* h 在 [n, sum] 内一定有解 */
        int k = min_eating_speed(buf, n, h);

        CHECK(can_finish(buf, n, k, h));
        if (k > 1) {
            CHECK(!can_finish(buf, n, k - 1, h)); /* 再慢一点就吃不完 */
        }
    }

    puts("ch08 ok");
    return 0;
}
