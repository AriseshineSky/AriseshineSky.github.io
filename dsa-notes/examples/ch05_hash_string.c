/*
 * ch05_hash_string.c —— 哈希表与字符串的可跑样例。
 *
 * 本章要建立的肌肉记忆：
 *   1. 哈希表 = 哈希函数（把键摊成下标）+ 冲突处理（下标撞了怎么办）；
 *      拉链法把冲突元素挂在桶外，开放寻址在表内继续找空槽，两者的
 *      负载因子上限、删除方式、缓存行为完全不同；
 *   2. 扩容必须整表 rehash：下标是 h & (nb - 1)，nb 一变旧下标全部失效；
 *      每次翻倍，n 次 put 的搬运总量是 O(n)，故均摊 O(1)；
 *   3. 字符串哈希就是多项式 rolling hash：h = h * B + c，用无符号整数
 *      让溢出自然回绕成 mod 2^64（有符号溢出是 UB，UBSan 当场报）；
 *   4. KMP 的 pi[i] 是"pat[0..i] 的最长真前缀=真后缀长度"，失配时
 *      k = pi[k-1] 把模式串右移，文本指针 i 永不后退，所以 O(n+m)；
 *   5. Trie 把公共前缀折叠成一条链，插入/查询都是 O(L)，代价是每个
 *      结点 26 个指针；搜索"单词"必须看 is_end，前缀只看路径存在。
 *
 * 编译运行：make ch05_hash_string && ./ch05_hash_string
 */
#include "ds.h"

#include <stdint.h>

/* ================= 1. int -> int 拉链哈希表 ================= */

typedef struct HNode {
    int key;
    int val;
    struct HNode *next;
} HNode;

typedef struct {
    HNode **bucket; /* bucket[i] 是第 i 个桶的链表头 */
    int nb;         /* 桶数，始终是 2 的幂，于是取模退化成 h & (nb - 1) */
    int size;       /* 键值对个数；负载因子 = size / nb */
} HashMap;

/*
 * 32 位整数混合（MurmurHash3 finalizer 的近亲）：
 *   - 异或右移把高位差异摊到低位，低位差异摊到高位；
 *   - 乘法让相邻 key 不再落到相邻桶。
 * 直接用 key & (nb - 1) 的话，{0, 8, 16, 24, ...} 会全挤进同一个桶，
 * 桶数再大也没用。
 */
static unsigned int hash_int(int key)
{
    unsigned int h = (unsigned int)key;

    h ^= h >> 16;
    h *= 0x7feb352dU;
    h ^= h >> 15;
    h *= 0x846ca68bU;
    h ^= h >> 16;
    return h;
}

static HashMap *hm_create(int want_buckets)
{
    int nb = 8; /* 最小 8 个桶：单桶链太长时查找退化成链表 */

    while (nb < want_buckets) {
        nb <<= 1; /* 保持 2 的幂，才能用按位与取模 */
    }

    HashMap *m = malloc(sizeof *m);
    CHECK(m != NULL);
    m->bucket = calloc((size_t)nb, sizeof *m->bucket);
    CHECK(m->bucket != NULL);
    m->nb = nb;
    m->size = 0;
    return m;
}

/* 桶数翻倍并把所有结点搬到新桶里：这一步就是"整表 rehash" */
static void hm_grow(HashMap *m)
{
    int new_nb = m->nb * 2;
    HNode **fresh = calloc((size_t)new_nb, sizeof *fresh);

    CHECK(fresh != NULL);
    for (int i = 0; i < m->nb; i++) {
        HNode *p = m->bucket[i];
        while (p != NULL) {
            HNode *next = p->next; /* 先存后继：下面要改 p->next */
            unsigned int idx = hash_int(p->key) & (unsigned int)(new_nb - 1);
            p->next = fresh[idx]; /* 头插，顺序无关紧要 */
            fresh[idx] = p;
            p = next;
        }
    }
    free(m->bucket);
    m->bucket = fresh;
    m->nb = new_nb;
}

/* 返回 true 表示插入了新键，false 表示覆盖了已有的值 */
static bool hm_put(HashMap *m, int key, int val)
{
    CHECK(m != NULL);

    unsigned int idx = hash_int(key) & (unsigned int)(m->nb - 1);

    for (HNode *p = m->bucket[idx]; p != NULL; p = p->next) {
        if (p->key == key) {
            p->val = val; /* 重复 key 覆盖：size 不变 */
            return false;
        }
    }

    /* 负载因子超过 3/4 就扩，保证链表平均长度 <= 1 */
    if ((long long)(m->size + 1) * 4 > (long long)m->nb * 3) {
        hm_grow(m);
        idx = hash_int(key) & (unsigned int)(m->nb - 1); /* 桶数变了，idx 必须重算 */
    }

    HNode *n = malloc(sizeof *n);
    CHECK(n != NULL);
    n->key = key;
    n->val = val;
    n->next = m->bucket[idx];
    m->bucket[idx] = n;
    m->size++;
    return true;
}

/* 找到返回 true 并写出 *out；键不存在返回 false，不碰 *out */
static bool hm_get(const HashMap *m, int key, int *out)
{
    CHECK(m != NULL);

    unsigned int idx = hash_int(key) & (unsigned int)(m->nb - 1);
    for (const HNode *p = m->bucket[idx]; p != NULL; p = p->next) {
        if (p->key == key) {
            if (out != NULL) {
                *out = p->val;
            }
            return true;
        }
    }
    return false;
}

static void hm_free(HashMap *m)
{
    if (m == NULL) {
        return;
    }
    for (int i = 0; i < m->nb; i++) {
        HNode *p = m->bucket[i];
        while (p != NULL) {
            HNode *next = p->next; /* 先存后继再 free，否则 use-after-free */
            free(p);
            p = next;
        }
    }
    free(m->bucket);
    free(m);
}

/* ================= 2. LC 1 两数之和：边查边插 ================= */

/*
 * 返回 malloc 出来的 {i, j}（i < j），*return_size = 2；
 * 无解则返回 NULL 且 *return_size = 0。调用者负责 free。
 */
static int *two_sum(const int *nums, int n, int target, int *return_size)
{
    CHECK(return_size != NULL);
    *return_size = 0;
    if (nums == NULL || n < 2) {
        return NULL;
    }

    HashMap *seen = hm_create(2 * n); /* 先按 2n 个桶开，通常一次都不用扩 */

    for (int i = 0; i < n; i++) {
        long long need = (long long)target - nums[i]; /* 先扩宽：int - int 可能溢出 */
        int j = -1;

        if (need >= INT_MIN && need <= INT_MAX && hm_get(seen, (int)need, &j)) {
            int *out = malloc(2 * sizeof *out);
            CHECK(out != NULL);
            out[0] = j;
            out[1] = i;
            hm_free(seen);
            *return_size = 2;
            return out;
        }

        /* 只在键不存在时插入：重复值保留最早下标，[3,3]/6 才得到 {0,1} */
        int old = 0;
        if (!hm_get(seen, nums[i], &old)) {
            hm_put(seen, nums[i], i);
        }
    }

    hm_free(seen);
    return NULL;
}

/* ================= 3. LC 242 字母异位词：26 个计数器 ================= */

/*
 * 题目保证只含小写英文字母。长度不等直接 false；
 * 否则一趟扫描里 a 的字符 +1、b 的字符 -1，最后全零即互为异位词。
 * 含其它字节时本函数返回 false（见第 6 节"易错点"）。
 */
static bool is_anagram(const char *a, const char *b)
{
    if (a == NULL || b == NULL) {
        return false;
    }
    size_t la = strlen(a);
    size_t lb = strlen(b);
    if (la != lb) {
        return false;
    }

    int cnt[26] = {0};
    for (size_t i = 0; i < la; i++) {
        unsigned char ca = (unsigned char)a[i];
        unsigned char cb = (unsigned char)b[i];
        if (ca < 'a' || ca > 'z' || cb < 'a' || cb > 'z') {
            return false;
        }
        cnt[ca - 'a']++;
        cnt[cb - 'a']--;
    }

    for (int i = 0; i < 26; i++) {
        if (cnt[i] != 0) {
            return false;
        }
    }
    return true;
}

/* ================= 4. LC 28 KMP：pi 数组与失配跳转 ================= */

/* pi[i] = pat[0..i] 的"最长真前缀 = 真后缀"的长度；真 = 不等于整个串 */
static int *build_pi(const char *pat, int m)
{
    int *pi = malloc((size_t)m * sizeof *pi);

    CHECK(pi != NULL);
    pi[0] = 0;
    for (int i = 1, k = 0; i < m; i++) {
        /* 失配就退到"次长的可复用后缀"；k 始终 < i，pat[k] 不会越界 */
        while (k > 0 && pat[i] != pat[k]) {
            k = pi[k - 1];
        }
        if (pat[i] == pat[k]) {
            k++; /* 当前字符接在最长真前缀后面，长度 +1 */
        }
        pi[i] = k;
    }
    return pi;
}

/* 返回首次出现的下标，没有返回 -1；空 needle 按 C 标准返回 0 */
static int str_str(const char *haystack, const char *needle)
{
    if (haystack == NULL || needle == NULL) {
        return -1;
    }

    int m = (int)strlen(needle);
    if (m == 0) {
        return 0;
    }

    int n = (int)strlen(haystack);
    if (n < m) {
        return -1; /* needle 比 haystack 长，pi 都不用建 */
    }

    int *pi = build_pi(needle, m);
    int k = 0; /* 已匹配前缀长度：h[i-k..i-1] == needle[0..k-1] */
    int found = -1;

    for (int i = 0; i < n; i++) {
        while (k > 0 && haystack[i] != needle[k]) {
            k = pi[k - 1]; /* 模式串右移，i 不后退 */
        }
        if (haystack[i] == needle[k]) {
            k++;
        }
        if (k == m) {
            found = i - m + 1;
            break;
        }
    }

    free(pi);
    return found;
}

/* 朴素 O(nm) 版本，只在测试里用来交叉验证 KMP */
static int str_str_naive(const char *haystack, const char *needle)
{
    int m = (int)strlen(needle);
    int n = (int)strlen(haystack);

    if (m == 0) {
        return 0;
    }
    for (int i = 0; i + m <= n; i++) {
        int j = 0;
        while (j < m && haystack[i + j] == needle[j]) {
            j++;
        }
        if (j == m) {
            return i;
        }
    }
    return -1;
}

/* ================= 5. LC 208 Trie ================= */

#define TRIE_SIGMA 26

typedef struct TrieNode {
    struct TrieNode *child[TRIE_SIGMA];
    bool is_end; /* 有单词在此结束；只走过前缀的中间结点是 false */
} TrieNode;

typedef struct {
    TrieNode *root;
    int words; /* 不同单词的个数 */
} Trie;

/* calloc 一次搞定：child 全 NULL、is_end 为 false */
static TrieNode *trie_node_new(void)
{
    TrieNode *p = calloc(1, sizeof *p);

    CHECK(p != NULL);
    return p;
}

static Trie *trie_create(void)
{
    Trie *t = malloc(sizeof *t);

    CHECK(t != NULL);
    t->root = trie_node_new();
    t->words = 0;
    return t;
}

/* 返回 false 表示参数非法（NULL / 空串 / 非小写字母），空串不算单词 */
static bool trie_insert(Trie *t, const char *word)
{
    if (t == NULL || word == NULL || *word == '\0') {
        return false;
    }

    TrieNode *cur = t->root;
    for (const char *p = word; *p != '\0'; p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 'a' || c > 'z') {
            return false;
        }
        int i = c - 'a';
        if (cur->child[i] == NULL) {
            cur->child[i] = trie_node_new(); /* 只补齐缺的那段前缀 */
        }
        cur = cur->child[i];
    }

    if (!cur->is_end) {
        cur->is_end = true;
        t->words++;
    }
    return true;
}

/* 沿路径走到底返回终点结点；路径不存在返回 NULL。空串返回 root。 */
static TrieNode *trie_walk(const Trie *t, const char *s)
{
    if (t == NULL || s == NULL) {
        return NULL;
    }

    TrieNode *cur = t->root;
    for (const char *p = s; *p != '\0'; p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 'a' || c > 'z') {
            return NULL;
        }
        cur = cur->child[c - 'a'];
        if (cur == NULL) {
            return NULL;
        }
    }
    return cur;
}

static bool trie_search(const Trie *t, const char *word)
{
    TrieNode *n = trie_walk(t, word);

    return n != NULL && n->is_end; /* 路径存在还不够，必须正好是单词结尾 */
}

static bool trie_starts_with(const Trie *t, const char *prefix)
{
    return trie_walk(t, prefix) != NULL;
}

/* 后序递归释放：先放孩子，再放自己 */
static void trie_node_free(TrieNode *n)
{
    if (n == NULL) {
        return;
    }
    for (int i = 0; i < TRIE_SIGMA; i++) {
        trie_node_free(n->child[i]);
    }
    free(n);
}

static void trie_free(Trie *t)
{
    if (t == NULL) {
        return;
    }
    trie_node_free(t->root);
    free(t);
}

/* ================= 6. 测试 ================= */

static unsigned int rng_state = 20240601u;

static unsigned int rng_next(void)
{
    rng_state = rng_state * 1103515245u + 12345u;
    return rng_state >> 16;
}

static void test_hashmap(void)
{
    HashMap *m = hm_create(8);

    CHECK_EQ_INT(m->nb, 8);
    CHECK_EQ_INT(m->size, 0);

    /* 基本 put / get */
    CHECK(hm_put(m, 42, 100));
    CHECK(hm_put(m, -7, 200));
    CHECK(hm_put(m, 0, 300));
    CHECK_EQ_INT(m->size, 3);

    int v = -1;
    CHECK(hm_get(m, 42, &v));
    CHECK_EQ_INT(v, 100);
    CHECK(hm_get(m, -7, &v));
    CHECK_EQ_INT(v, 200);
    CHECK(hm_get(m, 0, &v));
    CHECK_EQ_INT(v, 300);

    /* 重复 key 覆盖：值变、size 不变 */
    CHECK(!hm_put(m, 42, 999));
    CHECK(hm_get(m, 42, &v));
    CHECK_EQ_INT(v, 999);
    CHECK_EQ_INT(m->size, 3);

    /* 不存在的 key */
    CHECK(!hm_get(m, 43, &v));
    v = -1;
    CHECK(!hm_get(m, 43, &v));
    CHECK_EQ_INT(v, -1); /* 查不到时不写 *out */

    /* 极值 key */
    CHECK(hm_put(m, INT_MIN, 1));
    CHECK(hm_put(m, INT_MAX, 2));
    CHECK(hm_get(m, INT_MIN, &v));
    CHECK_EQ_INT(v, 1);
    CHECK(hm_get(m, INT_MAX, &v));
    CHECK_EQ_INT(v, 2);

    /* 大量插入：必然触发多次扩容，扩容后旧键必须全部还在 */
    int big = 1000;
    for (int i = 0; i < big; i++) {
        CHECK(hm_put(m, i * 7919 + 1, i)); /* +1: 避开上面已占用的 key 0 */
    }
    CHECK_EQ_INT(m->size, big + 5);
    CHECK((m->nb & (m->nb - 1)) == 0); /* 桶数仍是 2 的幂 */
    CHECK((long long)m->size * 4 <= (long long)m->nb * 3 + 4); /* 负载因子受控 */

    for (int i = 0; i < big; i++) {
        CHECK(hm_get(m, i * 7919 + 1, &v));
        CHECK_EQ_INT(v, i);
    }

    /* 覆盖全部键后 size 仍不变 */
    for (int i = 0; i < big; i++) {
        CHECK(!hm_put(m, i * 7919 + 1, -i));
    }
    CHECK_EQ_INT(m->size, big + 5);
    CHECK(hm_get(m, 7919 * 3 + 1, &v));
    CHECK_EQ_INT(v, -3);

    hm_free(m);
    hm_free(NULL); /* 允许 free(NULL) */
}

static void test_two_sum(void)
{
    int size = -1;
    int *out = NULL;

    /* LC 样例 */
    int a[] = {2, 7, 11, 15};
    out = two_sum(a, 4, 9, &size);
    CHECK(out != NULL);
    CHECK_EQ_INT(size, 2);
    CHECK_EQ_INT(out[0], 0);
    CHECK_EQ_INT(out[1], 1);
    free(out);

    /* 重复元素：必须用两个不同下标 */
    int dup[] = {3, 3};
    out = two_sum(dup, 2, 6, &size);
    CHECK(out != NULL);
    CHECK_EQ_INT(size, 2);
    CHECK_EQ_INT(out[0], 0);
    CHECK_EQ_INT(out[1], 1);
    free(out);

    /* 负数与乱序 */
    int neg[] = {-1, -2, -3, -4, -5};
    out = two_sum(neg, 5, -8, &size);
    CHECK(out != NULL);
    CHECK_EQ_INT(size, 2);
    CHECK_EQ_INT(neg[out[0]] + neg[out[1]], -8);
    free(out);

    /* 和接近 INT_MAX：中间量必须用 long long 算 */
    int wide[] = {INT_MAX, 1, -1, INT_MIN};
    out = two_sum(wide, 4, 0, &size);
    CHECK(out != NULL);
    CHECK_EQ_INT(wide[out[0]] + wide[out[1]], 0);
    free(out);

    /* 无解 / 元素不足 */
    int none[] = {1, 2, 3};
    CHECK(two_sum(none, 3, 100, &size) == NULL);
    CHECK_EQ_INT(size, 0);
    CHECK(two_sum(none, 1, 1, &size) == NULL);
    CHECK_EQ_INT(size, 0);
    CHECK(two_sum(none, 0, 1, &size) == NULL);
    CHECK_EQ_INT(size, 0);

    int zero[] = {0, 0};
    out = two_sum(zero, 2, 0, &size);
    CHECK(out != NULL);
    CHECK_EQ_INT(size, 2);
    CHECK_EQ_INT(out[0], 0);
    CHECK_EQ_INT(out[1], 1);
    free(out);

    int big[] = {1000000000, -1000000000, 5, 7};
    out = two_sum(big, 4, 12, &size);
    CHECK(out != NULL);
    CHECK_EQ_INT(big[out[0]] + big[out[1]], 12);
    free(out);
}

static void test_anagram(void)
{
    CHECK(is_anagram("anagram", "nagaram"));
    CHECK(!is_anagram("rat", "car"));
    CHECK(is_anagram("", ""));
    CHECK(!is_anagram("", "a"));
    CHECK(!is_anagram("a", "ab"));
    CHECK(is_anagram("a", "a"));
    CHECK(is_anagram("aacc", "ccaa"));
    CHECK(!is_anagram("aacc", "ccca"));
    CHECK(!is_anagram(NULL, "a"));
    CHECK(!is_anagram("a", NULL));

    /* "看起来像"的用例：长度不同、乱序相同 */
    CHECK(!is_anagram("abcd", "abdc ")); /* 长度不同 */
    CHECK(is_anagram("abcd", "dcba"));
    CHECK(!is_anagram("listen", "listens"));
}

static void test_kmp(void)
{
    /* pi 数组本身就是可以断言的对象 */
    int *pi = build_pi("ababaca", 7);
    int want[] = {0, 0, 1, 2, 3, 0, 1};
    for (int i = 0; i < 7; i++) {
        CHECK_EQ_INT(pi[i], want[i]);
    }
    free(pi);

    pi = build_pi("aaaa", 4);
    for (int i = 0; i < 4; i++) {
        CHECK_EQ_INT(pi[i], i); /* 全同字符：pi 线性增长 */
    }
    free(pi);

    pi = build_pi("abcabcd", 7);
    int want2[] = {0, 0, 0, 1, 2, 3, 0};
    for (int i = 0; i < 7; i++) {
        CHECK_EQ_INT(pi[i], want2[i]);
    }
    free(pi);

    pi = build_pi("a", 1);
    CHECK_EQ_INT(pi[0], 0); /* 单字符没有真前缀 */
    free(pi);

    /* LC 样例 */
    CHECK_EQ_INT(str_str("sadbutsad", "sad"), 0);
    CHECK_EQ_INT(str_str("leetcode", "leeto"), -1);
    CHECK_EQ_INT(str_str("mississippi", "issip"), 4);
    CHECK_EQ_INT(str_str("hello", "ll"), 2);
    CHECK_EQ_INT(str_str("aabaaabaaac", "aabaaac"), 4);

    /* 边界 */
    CHECK_EQ_INT(str_str("abc", ""), 0);  /* 空 needle：标准语义返回 0 */
    CHECK_EQ_INT(str_str("", "a"), -1);
    CHECK_EQ_INT(str_str("", ""), 0);
    CHECK_EQ_INT(str_str("a", "ab"), -1); /* needle 比 haystack 长 */
    CHECK_EQ_INT(str_str("aaa", "aaaa"), -1);
    CHECK_EQ_INT(str_str("ab", "ab"), 0);
    CHECK_EQ_INT(str_str("ab", "b"), 1);
    CHECK_EQ_INT(str_str(NULL, "b"), -1);

    /* 与朴素实现交叉验证：随机小串上两者必须逐例一致 */
    char hay[13];
    char pat[6];
    for (int round = 0; round < 3000; round++) {
        int hn = (int)(rng_next() % 13u); /* 0..12 */
        int pn = (int)(rng_next() % 6u);  /* 0..5 */
        for (int i = 0; i < hn; i++) {
            hay[i] = (char)('a' + (int)(rng_next() % 3u));
        }
        hay[hn] = '\0';
        for (int i = 0; i < pn; i++) {
            pat[i] = (char)('a' + (int)(rng_next() % 3u));
        }
        pat[pn] = '\0';
        CHECK_EQ_INT(str_str(hay, pat), str_str_naive(hay, pat));
    }
}

static void test_trie(void)
{
    Trie *t = trie_create();

    CHECK(trie_insert(t, "apple"));
    CHECK_EQ_INT(t->words, 1);

    CHECK(trie_search(t, "apple"));
    CHECK(!trie_search(t, "app"));     /* 前缀存在但不是单词结尾 */
    CHECK(trie_starts_with(t, "app")); /* 前缀只要路径存在 */
    CHECK(!trie_starts_with(t, "banana"));

    CHECK(trie_insert(t, "app"));
    CHECK_EQ_INT(t->words, 2);
    CHECK(trie_search(t, "app"));      /* 插入后 is_end 才为真 */
    CHECK(trie_starts_with(t, "app")); /* 已有单词也可以是别的前缀 */

    /* 重复插入不增加计数 */
    CHECK(trie_insert(t, "app"));
    CHECK_EQ_INT(t->words, 2);

    CHECK(trie_insert(t, "application"));
    CHECK(trie_insert(t, "apply"));
    CHECK(trie_insert(t, "banana"));
    CHECK_EQ_INT(t->words, 5);

    CHECK(trie_search(t, "apply"));
    CHECK(trie_search(t, "application"));
    CHECK(!trie_search(t, "appl"));    /* 路径存在但非单词 */
    CHECK(!trie_search(t, "apples"));  /* 比任何单词都长 */
    CHECK(trie_starts_with(t, "appl"));
    CHECK(trie_starts_with(t, ""));    /* 空前缀恒真：走 0 步停在 root */
    CHECK(!trie_search(t, ""));        /* 空串不是单词 */

    /* 非法参数：不插入、不计入 words */
    CHECK(!trie_insert(t, ""));
    CHECK(!trie_insert(t, NULL));
    CHECK(!trie_insert(t, "Hello")); /* 大写不在字母表内 */
    CHECK_EQ_INT(t->words, 5);

    /* 大小写敏感、字母表外的字符在查询里也只是"不存在" */
    CHECK(!trie_search(t, "Apple"));
    CHECK(!trie_search(t, "app1"));
    CHECK(!trie_search(t, NULL));

    trie_free(t);
    trie_free(NULL);
}

int main(void)
{
    test_hashmap();
    test_two_sum();
    test_anagram();
    test_kmp();
    test_trie();

    puts("ch05 ok");
    return 0;
}
