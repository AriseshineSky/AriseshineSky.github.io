/*
 * ch02_array.c —— 数组与双指针的可跑样例。
 *
 * 本章要建立的肌肉记忆：
 *   1. 数组是"首地址 + 下标 × 元素大小"，a[i] 就是 *(a + i)；
 *   2. 动态数组靠容量倍增换来均摊 O(1)，但必须自己 free；
 *   3. 双指针三型（对撞、快慢、滑动窗口）的适用条件比代码本身更重要；
 *   4. 区间和问题先想前缀和，前缀和 + 哈希表能把 O(n^2) 压成 O(n)。
 *
 * 编译运行：make ch02_array && ./ch02_array
 */
#include "ds.h"

/* ---------- 1. 手写动态数组：容量倍增，均摊 O(1) ---------- */

typedef struct {
    int *data;
    int len;
    int cap;
} Vec;

void vec_init(Vec *v)
{
    v->data = NULL;
    v->len = 0;
    v->cap = 0;
}

/* 返回 1 表示成功。失败时原数组保持可用，不覆盖 v->data。 */
int vec_push(Vec *v, int x)
{
    if (v->len == v->cap) {
        int new_cap = v->cap ? v->cap * 2 : 4;
        int *p = realloc(v->data, (size_t)new_cap * sizeof *p);
        if (p == NULL) {
            return 0; /* 扩容失败：旧块仍然有效，直接返回不写坏指针 */
        }
        v->data = p;
        v->cap = new_cap;
    }
    v->data[v->len++] = x;
    return 1;
}

/* 教学版：越界是调用方的 bug，当场断言掉，而不是返回垃圾值。 */
int vec_get(const Vec *v, int i)
{
    CHECK(i >= 0 && i < v->len);
    return v->data[i];
}

void vec_free(Vec *v)
{
    free(v->data); /* free(NULL) 是合法的空操作 */
    v->data = NULL;
    v->len = 0;
    v->cap = 0;
}

/* ---------- 2. 对撞双指针：有序数组两数之和（前提：能从两端排除） ---------- */

/*
 * 在非递减数组里找两个数之和为 target，找到返回 1 并写下标。
 * a[l] + a[r] 太小只能增大 l，太大只能减小 r —— 每步排除一整侧。
 */
int two_sum_sorted(const int *a, int n, int target, int *out_l, int *out_r)
{
    int l = 0, r = n - 1;
    while (l < r) {
        long long sum = (long long)a[l] + a[r]; /* 防 int 溢出 */
        if (sum == target) {
            *out_l = l;
            *out_r = r;
            return 1;
        }
        if (sum < target) {
            l++; /* 唯一可能：换一个更大的左端 */
        } else {
            r--; /* 唯一可能：换一个更小的右端 */
        }
    }
    return 0;
}

/* ---------- 3. 快慢指针：原地删除 / 原地覆盖（LC 26、LC 283） ---------- */

/*
 * 有序数组去重，返回新长度。r 读、w 写，w 永远 <= r + 1。
 * 比较对象是 a[w - 1]（已确认的最后一个不同值），不是 a[r - 1]。
 */
int remove_duplicates(int *a, int n)
{
    if (n <= 0) {
        return 0;
    }
    int w = 1; /* 新数组长度，也是下一个写入位置 */
    for (int r = 1; r < n; r++) {
        if (a[r] != a[w - 1]) {
            a[w++] = a[r];
        }
    }
    return w;
}

/* 非零元素保持相对顺序前移，其余补零。同一个模板，判据换成 != 0。 */
void move_zeroes(int *a, int n)
{
    int w = 0;
    for (int r = 0; r < n; r++) {
        if (a[r] != 0) {
            a[w++] = a[r];
        }
    }
    while (w < n) {
        a[w++] = 0;
    }
}

/* ---------- 4. 滑动窗口（LC 209）：元素全为正才能"左端只进不退" ---------- */

/*
 * 最短的"和 >= target"的连续子数组长度，不存在返回 0。
 * 窗口和用 long long：多个大 int 相加会溢出 int。
 */
int min_subarray_len(int target, int *a, int n)
{
    if (n <= 0) {
        return 0;
    }
    if (target <= 0) {
        /*
         * 题目保证 target >= 1；这里显式挡掉 <= 0 的输入，
         * 否则 while 里 sum >= target 恒真，l 会越过 r 一直读到数组外。
         */
        return 1;
    }

    int best = n + 1; /* 哨兵：比任何合法长度都大 */
    long long sum = 0;
    int l = 0;
    for (int r = 0; r < n; r++) {
        sum += a[r];
        while (sum >= target) { /* 收缩时机：满足条件才缩，且缩到不再满足为止 */
            int len = r - l + 1;
            if (len < best) {
                best = len;
            }
            sum -= a[l++];
        }
    }
    return best == n + 1 ? 0 : best;
}

/* ---------- 5. 前缀和：区间和 = 两个前缀之差 ---------- */

/* P 的长度必须是 n + 1；P[0] = 0 负责"从下标 0 开始"的区间。 */
void prefix_build(const int *a, int n, long long *p)
{
    p[0] = 0;
    for (int i = 0; i < n; i++) {
        p[i + 1] = p[i] + a[i];
    }
}

/* sum(a[l..r])，闭区间；调用方保证 0 <= l <= r < n。 */
long long range_sum(const long long *p, int l, int r)
{
    return p[r + 1] - p[l];
}

/* ---------- 6. 前缀和 + 哈希表（LC 560） ---------- */

/*
 * 极简拉链哈希表：key 是 long long 前缀和，value 是出现次数。
 * 第 5 章会给出通用哈希表（扩容、删除、迭代器），这里只够用。
 */
struct HNode {
    long long key;
    int cnt;
    struct HNode *next;
};

struct CountMap {
    struct HNode **bucket;
    int nb; /* 桶数，始终是 2 的幂，取模退化成按位与 */
};

static unsigned long long hash_ll(long long x)
{
    /* splitmix64 的混合：把高位差异摊到低位，桶数小也不至于挤成一堆 */
    unsigned long long h = (unsigned long long)x;
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdULL;
    h ^= h >> 33;
    h *= 0xc4ceb9fe1a85ec53ULL;
    h ^= h >> 33;
    return h;
}

static struct CountMap *map_create(int n)
{
    struct CountMap *m = malloc(sizeof *m);
    if (m == NULL) {
        return NULL;
    }
    int nb = 8;
    while ((long long)nb < 2LL * n + 2) {
        nb <<= 1;
    }
    m->bucket = calloc((size_t)nb, sizeof *m->bucket);
    if (m->bucket == NULL) {
        free(m);
        return NULL;
    }
    m->nb = nb;
    return m;
}

static void map_free(struct CountMap *m)
{
    if (m == NULL) {
        return;
    }
    for (int i = 0; i < m->nb; i++) {
        struct HNode *p = m->bucket[i];
        while (p != NULL) {
            struct HNode *next = p->next;
            free(p);
            p = next;
        }
    }
    free(m->bucket);
    free(m);
}

/* 返回 key 的出现次数，不存在返回 0。 */
static int map_get(const struct CountMap *m, long long key)
{
    int idx = (int)(hash_ll(key) & (unsigned long long)(m->nb - 1));
    for (const struct HNode *p = m->bucket[idx]; p != NULL; p = p->next) {
        if (p->key == key) {
            return p->cnt;
        }
    }
    return 0;
}

static void map_inc(struct CountMap *m, long long key)
{
    int idx = (int)(hash_ll(key) & (unsigned long long)(m->nb - 1));
    for (struct HNode *p = m->bucket[idx]; p != NULL; p = p->next) {
        if (p->key == key) {
            p->cnt++;
            return;
        }
    }
    struct HNode *node = malloc(sizeof *node);
    CHECK(node != NULL);
    node->key = key;
    node->cnt = 1;
    node->next = m->bucket[idx];
    m->bucket[idx] = node;
}

/*
 * 和为 k 的连续子数组个数。
 * 前缀和 P[i] = a[0] + ... + a[i-1]（P[0] = 0），则
 *   sum(i..j) = P[j+1] - P[i]
 * 所以对每个右端点 j+1，只要数前面有多少个 P[i] == P[j+1] - k。
 * 边扫边查边插，保证只统计 i < j+1 的合法前缀。
 */
int subarray_sum(int *a, int n, int k)
{
    if (n <= 0) {
        return 0;
    }
    struct CountMap *m = map_create(n);
    if (m == NULL) {
        return 0;
    }

    int count = 0;
    long long prefix = 0;
    map_inc(m, 0); /* 空前缀，处理从下标 0 开始的区间 */
    for (int i = 0; i < n; i++) {
        prefix += a[i];
        count += map_get(m, prefix - (long long)k);
        map_inc(m, prefix); /* 必须"先查后插"，否则会把当前点自己算进去 */
    }

    map_free(m);
    return count;
}

/* ---------- 7. 测试 ---------- */

static int ints_equal(const int *a, const int *b, int n)
{
    for (int i = 0; i < n; i++) {
        if (a[i] != b[i]) {
            return 0;
        }
    }
    return 1;
}

/* 暴力 O(n^2)，只用来交叉验证 subarray_sum。 */
static int subarray_sum_brute(const int *a, int n, int k)
{
    int count = 0;
    for (int i = 0; i < n; i++) {
        long long sum = 0;
        for (int j = i; j < n; j++) {
            sum += a[j];
            if (sum == k) {
                count++;
            }
        }
    }
    return count;
}

int main(void)
{
    /* --- 动态数组：倍增扩容、均摊 O(1)、free 后归零 --- */
    Vec v;
    vec_init(&v);
    CHECK_EQ_INT(v.len, 0);

    for (int i = 0; i < 1000; i++) {
        CHECK(vec_push(&v, i * i) == 1);
    }
    CHECK_EQ_INT(v.len, 1000);
    CHECK(v.cap >= v.len);
    CHECK((v.cap & (v.cap - 1)) == 0); /* 2 的幂：倍增扩容的特征 */
    CHECK_EQ_INT(vec_get(&v, 0), 0);
    CHECK_EQ_INT(vec_get(&v, 999), 998001);
    CHECK_EQ_INT(vec_get(&v, v.len - 1), 998001);

    /* 空数组：data 为 NULL，free 一次就干净 */
    Vec empty;
    vec_init(&empty);
    CHECK(empty.data == NULL);
    CHECK_EQ_INT(empty.len, 0);
    vec_free(&empty);
    CHECK(empty.data == NULL);

    vec_free(&v);
    CHECK(v.data == NULL);
    CHECK_EQ_INT(v.len, 0);
    CHECK_EQ_INT(v.cap, 0);

    /* --- 对撞双指针：样例、无解、空数组、重复值、溢出 --- */
    int t1[] = {2, 7, 11, 15};
    int tl = -1, tr = -1;
    CHECK(two_sum_sorted(t1, 4, 9, &tl, &tr) == 1);
    CHECK_EQ_INT(tl, 0);
    CHECK_EQ_INT(tr, 1);
    CHECK(two_sum_sorted(t1, 4, 100, &tl, &tr) == 0); /* 无解 */
    CHECK(two_sum_sorted(t1, 0, 9, &tl, &tr) == 0);   /* 空数组 */
    CHECK(two_sum_sorted(t1, 1, 2, &tl, &tr) == 0);   /* 单元素不能自己配自己 */

    int t2[] = {1, 1, 2};
    CHECK(two_sum_sorted(t2, 3, 2, &tl, &tr) == 1);
    CHECK_EQ_INT(tl, 0);
    CHECK_EQ_INT(tr, 1); /* 重复值也可以各用一次 */

    int t3[] = {0, INT_MAX};
    CHECK(two_sum_sorted(t3, 2, INT_MAX, &tl, &tr) == 1); /* 和恰好 INT_MAX */
    CHECK_EQ_INT(tr, 1);

    /* --- 前缀和：建表 + 区间和，含 l == r、整段、空数组 --- */
    int pa[] = {1, 2, 3, 4, 5};
    long long p[6];
    prefix_build(pa, 5, p);
    CHECK_EQ_INT(p[0], 0);
    CHECK_EQ_INT(p[1], 1);
    CHECK_EQ_INT(p[5], 15);
    CHECK_EQ_INT(range_sum(p, 0, 0), 1);
    CHECK_EQ_INT(range_sum(p, 0, 4), 15);
    CHECK_EQ_INT(range_sum(p, 1, 3), 9); /* 2 + 3 + 4 */
    CHECK_EQ_INT(range_sum(p, 4, 4), 5);
    CHECK_EQ_INT(range_sum(p, 2, 2), 3);

    long long p_empty[1];
    prefix_build(pa, 0, p_empty); /* n = 0 时只写 P[0]，不读 a */
    CHECK_EQ_INT(p_empty[0], 0);

    /* --- LC 26：空数组、单元素、全相同、无重复、样例 --- */
    int d0[] = {0}; /* 占位：n = 0 时函数根本不读它 */
    CHECK_EQ_INT(remove_duplicates(d0, 0), 0);

    int d1[] = {7};
    CHECK_EQ_INT(remove_duplicates(d1, 1), 1);
    CHECK_EQ_INT(d1[0], 7);

    int d2[] = {5, 5, 5, 5, 5};
    CHECK_EQ_INT(remove_duplicates(d2, 5), 1);
    CHECK_EQ_INT(d2[0], 5);

    int d3[] = {1, 1, 2};
    CHECK_EQ_INT(remove_duplicates(d3, 3), 2);
    CHECK_EQ_INT(d3[0], 1);
    CHECK_EQ_INT(d3[1], 2);

    int d4[] = {0, 0, 1, 1, 1, 2, 2, 3, 3, 4};
    CHECK_EQ_INT(remove_duplicates(d4, 10), 5);
    const int d4_want[] = {0, 1, 2, 3, 4};
    CHECK(ints_equal(d4, d4_want, 5));

    int d5[] = {1, 2, 3};
    CHECK_EQ_INT(remove_duplicates(d5, 3), 3);
    CHECK(ints_equal(d5, (const int[]){1, 2, 3}, 3));

    int d6[] = {-3, -3, -1, 0, 0};
    CHECK_EQ_INT(remove_duplicates(d6, 5), 3);
    CHECK(ints_equal(d6, (const int[]){-3, -1, 0}, 3));

    /* --- LC 283：空数组、全零、无零、样例 --- */
    int z0[] = {0};
    move_zeroes(z0, 0);
    CHECK_EQ_INT(z0[0], 0);

    int z1[] = {0, 0, 0};
    move_zeroes(z1, 3);
    CHECK(ints_equal(z1, (const int[]){0, 0, 0}, 3));

    int z2[] = {1, 2, 3};
    move_zeroes(z2, 3);
    CHECK(ints_equal(z2, (const int[]){1, 2, 3}, 3));

    int z3[] = {0, 1, 0, 3, 12};
    move_zeroes(z3, 5);
    CHECK(ints_equal(z3, (const int[]){1, 3, 12, 0, 0}, 5));

    int z4[] = {1, 2, 0};
    move_zeroes(z4, 3);
    CHECK(ints_equal(z4, (const int[]){1, 2, 0}, 3));

    int z5[] = {0, 0, 1};
    move_zeroes(z5, 3);
    CHECK(ints_equal(z5, (const int[]){1, 0, 0}, 3));

    /* --- LC 209：样例、无解、空数组、只有整段够 --- */
    int s1[] = {2, 3, 1, 2, 4, 3};
    CHECK_EQ_INT(min_subarray_len(7, s1, 6), 2);
    CHECK_EQ_INT(min_subarray_len(4, s1, 6), 1);   /* 单个 4 就够了 */
    CHECK_EQ_INT(min_subarray_len(11, s1, 6), 5);  /* 11 要 5 个：2+3+1+2+4 */
    CHECK_EQ_INT(min_subarray_len(100, s1, 6), 0); /* 总和 15 < 100，无解 */
    CHECK_EQ_INT(min_subarray_len(15, s1, 6), 6);  /* 只有整段够 */
    CHECK_EQ_INT(min_subarray_len(1, s1, 0), 0);   /* 空数组 */

    int s2[] = {1, 1, 1, 1, 1};
    CHECK_EQ_INT(min_subarray_len(3, s2, 5), 3);
    CHECK_EQ_INT(min_subarray_len(5, s2, 5), 5);

    /* 窗口和必须用 long long，否则 1.5e9 + 1.5e9 在 int 里溢出成负数 */
    int s3[] = {1500000000, 1500000000};
    CHECK_EQ_INT(min_subarray_len(2000000000, s3, 2), 2);

    int s4[] = {INT_MAX, INT_MAX};
    CHECK_EQ_INT(min_subarray_len(INT_MAX, s4, 1), 1);
    CHECK_EQ_INT(min_subarray_len(INT_MAX, s4, 2), 1);

    /* --- LC 560：正数、负数、k 为负、k 不存在、空数组 --- */
    int p1[] = {1, 1, 1};
    CHECK_EQ_INT(subarray_sum(p1, 3, 2), 2);

    int p2[] = {1, 2, 3};
    CHECK_EQ_INT(subarray_sum(p2, 3, 3), 2);

    int p3[] = {1, -1, 0};
    CHECK_EQ_INT(subarray_sum(p3, 3, 0), 3);

    int p4[] = {3, -5};
    CHECK_EQ_INT(subarray_sum(p4, 2, -2), 1);

    int p5[] = {-2, 3, -4};
    CHECK_EQ_INT(subarray_sum(p5, 3, -6), 0);
    CHECK_EQ_INT(subarray_sum(p5, 3, -2), 1);

    int p6[] = {0};
    CHECK_EQ_INT(subarray_sum(p6, 1, 0), 1);
    CHECK_EQ_INT(subarray_sum(p6, 0, 0), 0); /* 空数组没有子数组 */

    int p7[] = {1000, -1000, 1000, -1000};
    CHECK_EQ_INT(subarray_sum(p7, 4, 0), 4);

    int p8[] = {0, 0, 0};
    CHECK_EQ_INT(subarray_sum(p8, 3, 0), 6); /* 3 + 2 + 1 个区间 */

    /* 交叉验证：前缀和 + 哈希表必须与暴力解逐个一致 */
    int p9[] = {1, -2, 3, -1, 2, -3, 4, 0, -4, 5};
    const int ks[] = {-5, -4, -3, -2, -1, 0, 1, 2, 3, 4, 5, 6, 7, 15};
    for (size_t i = 0; i < ARRAY_LEN(ks); i++) {
        CHECK_EQ_INT(subarray_sum(p9, (int)ARRAY_LEN(p9), ks[i]),
                     subarray_sum_brute(p9, (int)ARRAY_LEN(p9), ks[i]));
    }

    puts("ch02 ok");
    return 0;
}
