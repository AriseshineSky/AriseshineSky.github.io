/*
 * ch07_heap.c —— 堆与优先队列：从数组下标到四道 LeetCode。
 *
 * 本章要建立的肌肉记忆：
 *   1. 堆是"完全二叉树 + 数组下标"：孩子是 2i+1 / 2i+2，父亲是 (i-1)/2，
 *      不需要任何指针，n 个结点恰好占 n 个槽位；
 *   2. push 是"尾部插入 + 上浮"，pop 是"堆顶取出 + 尾部搬到堆顶 + 下沉"；
 *      下沉时必须先选出较小的孩子，再和它交换；
 *   3. 自底向上建堆从 n/2-1 开始下沉，总代价是等比级数，O(n) 而不是 O(n log n)；
 *   4. 求第 K 大 / 前 K 高频用"大小为 K 的小顶堆"：堆顶是这 K 个里最差的，
 *      新元素只有比堆顶更好才值得挤进来，时间 O(n log K)、空间 O(K)；
 *   5. 动态中位数用"大顶堆存左半 + 小顶堆存右半"，维持
 *      "左堆大小 == 右堆大小，或左堆多一个"以及"左堆顶 <= 右堆顶"；
 *   6. 合并 K 条升序链表用大小为 K 的小顶堆，每弹出一个结点就把它的后继压回去，
 *      时间 O(N log K)；分治两两合并是另一条 O(N log K) 的路，常数更小但代码更长。
 *
 * 编译运行：make ch07_heap && ./ch07_heap
 */
#include "ds.h"

/* ================= 1. 通用 int 堆（小顶堆 / 大顶堆只差一个比较器） ================= */

typedef bool (*HeapLess)(int lhs, int rhs);

typedef struct {
    int *data;
    int len;
    int cap;
    HeapLess less; /* less(a, b) 为真表示 a 应该更靠近堆顶 */
} IntHeap;

static bool less_min(int a, int b)
{
    return a < b;
}

static bool less_max(int a, int b)
{
    return a > b;
}

static void heap_init(IntHeap *h, int cap, HeapLess less)
{
    if (cap < 1) {
        cap = 1;
    }
    h->data = malloc((size_t)cap * sizeof *h->data);
    CHECK(h->data != NULL);
    h->len = 0;
    h->cap = cap;
    h->less = less;
}

static void heap_free(IntHeap *h)
{
    free(h->data);
    h->data = NULL;
    h->len = 0;
    h->cap = 0;
}

static int heap_size(const IntHeap *h)
{
    return h->len;
}

static bool heap_empty(const IntHeap *h)
{
    return h->len == 0;
}

static int heap_peek(const IntHeap *h)
{
    CHECK(h->len > 0);
    return h->data[0];
}

static void heap_reserve(IntHeap *h, int need)
{
    if (need <= h->cap) {
        return;
    }
    int cap = h->cap;
    while (cap < need) {
        cap *= 2;
    }
    int *grown = realloc(h->data, (size_t)cap * sizeof *grown);
    CHECK(grown != NULL);
    h->data = grown;
    h->cap = cap;
}

/* 下沉：把 i 位置的元素一路换到它该去的地方。len 是当前有效长度。 */
static void heap_sift_down(IntHeap *h, int i, int len)
{
    for (;;) {
        int left = 2 * i + 1;
        if (left >= len) {
            return;
        }
        int best = left; /* 先假设左孩子更小 */
        int right = left + 1;
        if (right < len && h->less(h->data[right], h->data[left])) {
            best = right; /* 右孩子更小才改选 */
        }
        if (!h->less(h->data[best], h->data[i])) {
            return; /* 两个孩子都不比父结点更该上浮，堆序已满足 */
        }
        int tmp = h->data[i];
        h->data[i] = h->data[best];
        h->data[best] = tmp;
        i = best;
    }
}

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

static int heap_pop(IntHeap *h)
{
    CHECK(h->len > 0);
    int top = h->data[0];
    h->len--;
    if (h->len > 0) {
        h->data[0] = h->data[h->len]; /* 尾部搬到堆顶 */
        heap_sift_down(h, 0, h->len);
    }
    return top;
}

/* 自底向上建堆：从最后一个非叶结点开始，等价于"先把所有子树修好"。 */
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

/* ================= 2. LC 215 · 数组中的第 K 个最大元素 ================= */

/*
 * 维护一个大小为 K 的小顶堆：堆里是"目前见过的最大的 K 个数"，
 * 堆顶是这 K 个里最小的，也就是第 K 大的候选。
 * 新元素比堆顶大，说明它比堆里最差的那个更值得留下：弹出堆顶、压入新元素。
 * 扫描结束后堆顶就是第 K 大。
 *
 * 时间 O(n log K)，空间 O(K)。K = n 时退化成 O(n log n)（等于堆排序）。
 */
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

/* ================= 3. LC 347 · 前 K 个高频元素 ================= */

/*
 * 先用开放寻址哈希表做频率统计（O(n)），再用大小为 K 的小顶堆筛频率。
 * 堆里存 (freq, value)，按 freq 比较；堆顶是当前 K 个里频率最低的。
 *
 * 时间 O(n + m log K)，m 是不同元素个数；空间 O(m + K)。
 * 另一条路是桶排序：频率最大不超过 n，把"频率 -> 元素列表"放进 n+1 个桶，
 * 从高频往低频取满 K 个即可，时间 O(n + m)、空间 O(n + m)，代价是频率范围必须小。
 */
typedef struct {
    int *keys;
    int *counts;
    unsigned char *used;
    int cap;
    int count;
} CountMap;

static unsigned hash_int(int key)
{
    return (unsigned)key * 2654435761u;
}

static void map_init(CountMap *m, int want)
{
    int cap = 16;
    while (cap < want) {
        cap *= 2;
    }
    m->keys = calloc((size_t)cap, sizeof *m->keys);
    m->counts = calloc((size_t)cap, sizeof *m->counts);
    m->used = calloc((size_t)cap, sizeof *m->used);
    CHECK(m->keys != NULL && m->counts != NULL && m->used != NULL);
    m->cap = cap;
    m->count = 0;
}

static void map_free(CountMap *m)
{
    free(m->keys);
    free(m->counts);
    free(m->used);
    m->keys = NULL;
    m->counts = NULL;
    m->used = NULL;
    m->cap = 0;
    m->count = 0;
}

static int map_slot(const CountMap *m, int key)
{
    unsigned mask = (unsigned)m->cap - 1u;
    unsigned i = hash_int(key) & mask;

    while (m->used[i] && m->keys[i] != key) {
        i = (i + 1u) & mask;
    }
    return (int)i;
}

static void map_put(CountMap *m, int key, int count)
{
    int i = map_slot(m, key);

    if (!m->used[i]) {
        m->used[i] = 1;
        m->keys[i] = key;
        m->count++;
    }
    m->counts[i] = count;
}

static void map_grow(CountMap *m)
{
    CountMap bigger;

    map_init(&bigger, m->cap * 2);
    for (int i = 0; i < m->cap; i++) {
        if (m->used[i]) {
            map_put(&bigger, m->keys[i], m->counts[i]);
        }
    }
    map_free(m);
    *m = bigger;
}

static void map_add(CountMap *m, int key)
{
    if ((m->count + 1) * 10 > m->cap * 7) {
        map_grow(m);
    }
    int i = map_slot(m, key);

    if (!m->used[i]) {
        m->used[i] = 1;
        m->keys[i] = key;
        m->counts[i] = 1;
        m->count++;
    } else {
        m->counts[i]++;
    }
}

typedef struct {
    int freq;
    int val;
} FreqItem;

typedef struct {
    FreqItem *data;
    int len;
    int cap;
} FreqHeap;

static void fheap_init(FreqHeap *h, int cap)
{
    if (cap < 1) {
        cap = 1;
    }
    h->data = malloc((size_t)cap * sizeof *h->data);
    CHECK(h->data != NULL);
    h->len = 0;
    h->cap = cap;
}

static void fheap_free(FreqHeap *h)
{
    free(h->data);
    h->data = NULL;
    h->len = 0;
    h->cap = 0;
}

static void fheap_push(FreqHeap *h, FreqItem item)
{
    CHECK(h->len < h->cap); /* 调用方保证容量就是 K */
    int i = h->len++;

    h->data[i] = item;
    while (i > 0) {
        int parent = (i - 1) / 2;
        if (h->data[i].freq >= h->data[parent].freq) {
            break;
        }
        FreqItem tmp = h->data[i];
        h->data[i] = h->data[parent];
        h->data[parent] = tmp;
        i = parent;
    }
}

static FreqItem fheap_pop(FreqHeap *h)
{
    CHECK(h->len > 0);
    FreqItem top = h->data[0];

    h->len--;
    if (h->len > 0) {
        h->data[0] = h->data[h->len];
        int i = 0;
        for (;;) {
            int left = 2 * i + 1;
            if (left >= h->len) {
                break;
            }
            int best = left;
            int right = left + 1;
            if (right < h->len && h->data[right].freq < h->data[left].freq) {
                best = right;
            }
            if (h->data[best].freq >= h->data[i].freq) {
                break;
            }
            FreqItem tmp = h->data[i];
            h->data[i] = h->data[best];
            h->data[best] = tmp;
            i = best;
        }
    }
    return top;
}

static int *top_k_frequent(const int *nums, int n, int k, int *returnSize)
{
    *returnSize = 0;
    CHECK(nums != NULL && n >= 0 && k >= 1);

    CountMap m;
    map_init(&m, n > 0 ? n * 2 : 16);
    for (int i = 0; i < n; i++) {
        map_add(&m, nums[i]);
    }

    if (k > m.count) {
        k = m.count; /* 本地演示放宽约束；LeetCode 保证 K <= 不同元素个数 */
    }
    if (k == 0) {
        map_free(&m);
        return NULL;
    }

    FreqHeap h;
    fheap_init(&h, k);
    for (int i = 0; i < m.cap; i++) {
        if (!m.used[i]) {
            continue;
        }
        FreqItem item = {m.counts[i], m.keys[i]};

        if (h.len < k) {
            fheap_push(&h, item);
        } else if (item.freq > h.data[0].freq) {
            (void)fheap_pop(&h);
            fheap_push(&h, item);
        }
    }

    int *out = malloc((size_t)h.len * sizeof *out);
    CHECK(out != NULL);
    *returnSize = h.len;
    for (int i = 0; i < *returnSize; i++) {
        out[i] = fheap_pop(&h).val;
    }

    fheap_free(&h);
    map_free(&m);
    return out;
}

/* ================= 4. LC 23 · 合并 K 个升序链表 ================= */

struct ListNode {
    int val;
    struct ListNode *next;
};

/* 堆里存"某条链表的当前头结点"，按 node->val 比较。 */
typedef struct {
    struct ListNode **data;
    int len;
    int cap;
} ListHeap;

static void lheap_init(ListHeap *h, int cap)
{
    if (cap < 1) {
        cap = 1;
    }
    h->data = malloc((size_t)cap * sizeof *h->data);
    CHECK(h->data != NULL);
    h->len = 0;
    h->cap = cap;
}

static void lheap_free(ListHeap *h)
{
    free(h->data);
    h->data = NULL;
    h->len = 0;
    h->cap = 0;
}

static void lheap_push(ListHeap *h, struct ListNode *node)
{
    CHECK(h->len < h->cap);
    int i = h->len++;

    h->data[i] = node;
    while (i > 0) {
        int parent = (i - 1) / 2;
        if (h->data[i]->val >= h->data[parent]->val) {
            break;
        }
        struct ListNode *tmp = h->data[i];
        h->data[i] = h->data[parent];
        h->data[parent] = tmp;
        i = parent;
    }
}

static struct ListNode *lheap_pop(ListHeap *h)
{
    CHECK(h->len > 0);
    struct ListNode *top = h->data[0];

    h->len--;
    if (h->len > 0) {
        h->data[0] = h->data[h->len];
        int i = 0;
        for (;;) {
            int left = 2 * i + 1;
            if (left >= h->len) {
                break;
            }
            int best = left;
            int right = left + 1;
            if (right < h->len && h->data[right]->val < h->data[left]->val) {
                best = right;
            }
            if (h->data[best]->val >= h->data[i]->val) {
                break;
            }
            struct ListNode *tmp = h->data[i];
            h->data[i] = h->data[best];
            h->data[best] = tmp;
            i = best;
        }
    }
    return top;
}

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

/* ================= 5. LC 295 · 数据流的中位数 ================= */

/*
 * low  是大顶堆，存较小的一半；high 是小顶堆，存较大的一半。
 * 不变式：
 *   1) low 的每个元素 <= high 的每个元素（只需保证 low 顶 <= high 顶）；
 *   2) low.size == high.size，或 low.size == high.size + 1。
 * 这样中位数要么是 low 顶，要么是两个堆顶的平均。
 */
typedef struct {
    IntHeap low;
    IntHeap high;
} MedianFinder;

static MedianFinder *median_finder_create(void)
{
    MedianFinder *mf = malloc(sizeof *mf);

    CHECK(mf != NULL);
    heap_init(&mf->low, 16, less_max);
    heap_init(&mf->high, 16, less_min);
    return mf;
}

static void median_finder_free(MedianFinder *mf)
{
    if (mf == NULL) {
        return;
    }
    heap_free(&mf->low);
    heap_free(&mf->high);
    free(mf);
}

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

/* ================= 6. 测试辅助与断言 ================= */

static struct ListNode *list_from_array(const int *vals, int n)
{
    struct ListNode dummy = {0, NULL};
    struct ListNode *tail = &dummy;

    for (int i = 0; i < n; i++) {
        struct ListNode *node = malloc(sizeof *node);

        CHECK(node != NULL);
        node->val = vals[i];
        node->next = NULL;
        tail->next = node;
        tail = node;
    }
    return dummy.next;
}

static void list_free(struct ListNode *head)
{
    while (head != NULL) {
        struct ListNode *next = head->next;

        free(head);
        head = next;
    }
}

static void check_list(const struct ListNode *head, const int *want, int n)
{
    int i = 0;

    for (const struct ListNode *p = head; p != NULL; p = p->next, i++) {
        CHECK(i < n);
        CHECK_EQ_INT(p->val, want[i]);
    }
    CHECK_EQ_INT(i, n);
}

static bool int_contains(const int *a, int n, int v)
{
    for (int i = 0; i < n; i++) {
        if (a[i] == v) {
            return true;
        }
    }
    return false;
}

static bool double_eq(double a, double b)
{
    double diff = a - b;

    if (diff < 0) {
        diff = -diff;
    }
    return diff < 1e-9;
}

int main(void)
{
    /* ---- 堆的基本行为：小顶堆 push / peek / pop 有序 ---- */
    IntHeap h;
    int vals[] = {5, 3, 8, 1, 9, 2};

    heap_init(&h, 2, less_min);
    for (int i = 0; i < (int)ARRAY_LEN(vals); i++) {
        heap_push(&h, vals[i]);
    }
    CHECK_EQ_INT(heap_size(&h), 6);
    CHECK_EQ_INT(heap_peek(&h), 1);
    CHECK(!heap_empty(&h));

    int prev = INT_MIN;
    while (!heap_empty(&h)) {
        int v = heap_pop(&h);

        CHECK(v >= prev);
        prev = v;
    }
    CHECK_EQ_INT(heap_size(&h), 0);
    heap_free(&h);

    /* ---- 自底向上建堆：堆顶必须是最小值 ---- */
    IntHeap built;
    heap_init(&built, 1, less_min);
    heap_build(&built, vals, (int)ARRAY_LEN(vals));
    CHECK_EQ_INT(heap_size(&built), 6);
    CHECK_EQ_INT(heap_peek(&built), 1);
    CHECK_EQ_INT(heap_pop(&built), 1);
    CHECK_EQ_INT(heap_pop(&built), 2);
    heap_free(&built);

    /* ---- LC 215：样例 + 边界 k=1 / k=n / 全部相同 / 负数 ---- */
    int a215[] = {3, 2, 1, 5, 6, 4};
    CHECK_EQ_INT(find_kth_largest(a215, (int)ARRAY_LEN(a215), 2), 5);

    int b215[] = {3, 2, 3, 1, 2, 4, 5, 5, 6};
    CHECK_EQ_INT(find_kth_largest(b215, (int)ARRAY_LEN(b215), 4), 4);
    CHECK_EQ_INT(find_kth_largest(b215, (int)ARRAY_LEN(b215), 1), 6);
    CHECK_EQ_INT(find_kth_largest(b215, (int)ARRAY_LEN(b215), 9), 1);

    int c215[] = {7, 7, 7, 7};
    CHECK_EQ_INT(find_kth_largest(c215, (int)ARRAY_LEN(c215), 1), 7);
    CHECK_EQ_INT(find_kth_largest(c215, (int)ARRAY_LEN(c215), 4), 7);

    int d215[] = {-10, -3, -7, -1};
    CHECK_EQ_INT(find_kth_largest(d215, (int)ARRAY_LEN(d215), 2), -3);
    CHECK_EQ_INT(find_kth_largest(d215, (int)ARRAY_LEN(d215), 4), -10);

    /* ---- LC 347：样例 + 单元素 + 全部相同 + 负数 ---- */
    int a347[] = {1, 1, 1, 2, 2, 3};
    int size347 = 0;
    int *top = top_k_frequent(a347, (int)ARRAY_LEN(a347), 2, &size347);

    CHECK_EQ_INT(size347, 2);
    CHECK(int_contains(top, size347, 1));
    CHECK(int_contains(top, size347, 2));
    free(top);

    int b347[] = {1};
    top = top_k_frequent(b347, (int)ARRAY_LEN(b347), 1, &size347);
    CHECK_EQ_INT(size347, 1);
    CHECK_EQ_INT(top[0], 1);
    free(top);

    int c347[] = {4, 4, 4, 4};
    top = top_k_frequent(c347, (int)ARRAY_LEN(c347), 1, &size347);
    CHECK_EQ_INT(size347, 1);
    CHECK_EQ_INT(top[0], 4);
    free(top);

    int d347[] = {-1, -1, -2, -2, -2, -3};
    top = top_k_frequent(d347, (int)ARRAY_LEN(d347), 2, &size347);
    CHECK_EQ_INT(size347, 2);
    CHECK(int_contains(top, size347, -1));
    CHECK(int_contains(top, size347, -2));
    free(top);

    /* ---- LC 23：三条链表 + 空数组 + 全 NULL + 单链表 ---- */
    int l1[] = {1, 4, 5};
    int l2[] = {1, 3, 4};
    int l3[] = {2, 6};
    struct ListNode *lists[3] = {
        list_from_array(l1, (int)ARRAY_LEN(l1)),
        list_from_array(l2, (int)ARRAY_LEN(l2)),
        list_from_array(l3, (int)ARRAY_LEN(l3)),
    };
    struct ListNode *merged = merge_k_lists(lists, 3);
    int want23[] = {1, 1, 2, 3, 4, 4, 5, 6};

    check_list(merged, want23, (int)ARRAY_LEN(want23));
    list_free(merged);

    CHECK(merge_k_lists(NULL, 0) == NULL);
    struct ListNode *null_lists[3] = {NULL, NULL, NULL};
    CHECK(merge_k_lists(null_lists, 3) == NULL);

    int solo_vals[] = {9, 10};
    struct ListNode *solo[1] = {list_from_array(solo_vals, 2)};
    merged = merge_k_lists(solo, 1);
    check_list(merged, solo_vals, 2);
    list_free(merged);

    int none_vals[] = {1, 2, 3};
    struct ListNode *mixed[3] = {NULL, list_from_array(none_vals, 3), NULL};
    merged = merge_k_lists(mixed, 3);
    check_list(merged, none_vals, 3);
    list_free(merged);

    /* ---- LC 295：样例 + 奇偶 + 重复 + 负数 ---- */
    MedianFinder *mf = median_finder_create();

    add_num(mf, 1);
    CHECK(double_eq(find_median(mf), 1.0));
    add_num(mf, 2);
    CHECK(double_eq(find_median(mf), 1.5));
    add_num(mf, 3);
    CHECK(double_eq(find_median(mf), 2.0));
    add_num(mf, 4);
    CHECK(double_eq(find_median(mf), 2.5));
    median_finder_free(mf);

    mf = median_finder_create();
    add_num(mf, 6);
    add_num(mf, 10);
    add_num(mf, 2);
    CHECK(double_eq(find_median(mf), 6.0));
    add_num(mf, 5);
    CHECK(double_eq(find_median(mf), 5.5));
    add_num(mf, 5);
    CHECK(double_eq(find_median(mf), 5.0));
    add_num(mf, -3);
    CHECK(double_eq(find_median(mf), 5.0));
    median_finder_free(mf);

    mf = median_finder_create();
    for (int i = 0; i < 5; i++) {
        add_num(mf, 8);
    }
    CHECK(double_eq(find_median(mf), 8.0));
    median_finder_free(mf);

    puts("ch07 ok");
    return 0;
}
