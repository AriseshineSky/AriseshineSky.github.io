# 05 · 哈希表与字符串

**一句话：** 哈希表用"哈希函数 + 冲突处理"把任意键摊成桶下标，换来期望 O(1) 的查改；字符串则是哈希表的第一个大客户——多项式 rolling hash 让"比子串"变成"比整数"，而 KMP 换一条路，用 `pi` 数组记住"已经匹配的那段里有多少能复用"，让文本指针永不后退。

> 专栏：[数据结构与算法 · C 实现](/learning/dsa/)
> 代码：[examples/ch05_hash_string.c](./examples/ch05_hash_string.c)

## TL;DR

- 哈希表只有三件事：**哈希函数**（把键打散）、**下标映射**（`h & (nb - 1)`）、**冲突处理**（撞了怎么办）。第三件事决定了一切工程差异。
- 拉链法（chaining）把冲突元素挂成链表，负载因子可以 > 1，删除直接摘链；开放寻址（open addressing）在表内继续找空槽，缓存友好但负载因子必须 < 1，且**删除必须留墓碑**。本章实现用拉链，LeetCode 单文件题用开放寻址更省代码。
- 负载因子 `α = size / nb` 是哈希表的"油门"：拉链法查找代价是 `Θ(1 + α)`，控制在 0.75~1；开放寻址的期望探测次数是 `1/(1-α)`，α = 0.9 时已经平均 10 次，所以通常压在 0.7 以下。
- **扩容必须整表 rehash**：下标是 `h & (nb - 1)`，`nb` 一变，所有旧下标全部失效。每次翻倍，n 次 put 的总搬运量 < 2n，**均摊 O(1)**；单次 put 最坏 O(n)。
- 字符串哈希 = 多项式 rolling hash：`h = h * BASE + c`，用 `uint64_t` 让溢出**按定义**回绕成 mod 2^64。`int` 版同样的写法是**有符号溢出 = UB**，UBSan 会当场报。
- KMP 的 `pi[i]` 定义只有一句话：**`pat[0..i]` 的"最长真前缀 = 真后缀"的长度**（真 = 不能是整个串）。失配时 `k = pi[k-1]` 就是"把模式串右移到下一个还可能匹配的位置"，文本指针 `i` 不后退，总计 O(n+m)。
- Trie 把公共前缀折叠成一条链：查"完整单词"必须看 `is_end`，查"前缀"只看路径是否存在。插入/查询 O(L)，代价是每个结点 26 个指针（208 字节），空间与"总字符数 × 字母表"同阶。
- 本章四道 LC（1/242/28/208）分别对应：哈希表一次遍历、26 个计数器、KMP、Trie 五件套。

## 本章要回答的问题

1. 哈希函数为什么不能直接写 `key % nb`？`h & (nb - 1)` 对 `nb` 提了什么硬要求？
2. 拉链法和开放寻址各自的"最坏情况"长什么样？为什么开放寻址**删除不能直接置空**？
3. 负载因子 0.75 这个数字是哪来的？扩容为什么必须整表搬，n 次 put 的均摊账怎么算？
4. 为什么 `hm_get` 要返回 `bool` 加一个 `int *out`，而不是"查不到返回 -1"？
5. 字符串的 rolling hash 里，`uint64_t` 的自然溢出为什么是合法的，换成 `int` 为什么就是 UB？子串哈希的公式怎么推？
6. `pi[i]` 到底在数什么？为什么失配时跳 `pi[k-1]` 而不是回退到 0 重扫，而总复杂度还是 O(n+m)？
7. Trie 比起"哈希表 + 遍历所有键"到底省在哪？为什么它查"前缀"是 O(L) 而不是 O(键数)？

## 1. 哈希函数与冲突处理：从键到桶的两条路

哈希表要解决一个数组解决不了的问题：**键不是 0..n-1 的稠密下标**（字符串、负数、10^9 量级的整数）。做法分三步：

```
key --hash--> 64/32 位整数 --mod nb--> 桶下标 --冲突处理--> 槽位
```

第一步是哈希函数，第二步是取模（桶数取 2 的幂时退化成按位与），第三步才是哈希表的灵魂。

### 哈希函数：三个要求，一个反例

好的哈希函数要**确定性**（同键同结果）、**均匀**（任何键分布都摊得开）、**快**（常数时间、无分支、无内存访问）。整数最省事的写法是乘法散列 + 混合：

```c
/* 32 位整数混合：异或右移 + 乘法，两轮就够把相邻 key 拆散 */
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
```

反例值得记住：`nb = 8` 时若直接 `idx = key & 7`，键 `{0, 8, 16, 24, ...}` 会**全部落进 0 号桶**（低 3 位全是 0）。把桶数扩到 1024 之后，它们只是散到 `0, 8, 16, ..., 1016` 这 128 个桶——**7/8 的桶永远空着**，且每桶链长是原来的 8 倍。扩桶只缓解"桶太少"，救不了"低位没信息"：哈希函数和桶数各有各的职责。

`hash_int` 里的乘法是关键：乘一个奇数在 mod 2^32 下是双射，把低位差异"抬"到高位，再异或回来。大质数乘法散列（Knuth 的 `2654435761`）只需要一步：

```c
idx = (unsigned int)key * 2654435761u >> (32 - log2_nb); /* 取高 log2_nb 位 */
```

它要求桶数是 2 的幂并且用**高位**，与 `h & (nb - 1)` 用低位正好互补。两种都对，混着用（乘法散列之后又 `& (nb-1)`）就白乘了。

### 冲突：拉链 vs 开放寻址

桶数有限、键无限，冲突必然发生（鸽笼原理）。两条路线的差别不是"谁更快"，而是"把冲突放到哪里"：

| 维度 | 拉链法（separate chaining） | 开放寻址（open addressing） |
| --- | --- | --- |
| 冲突元素放哪 | 桶外的链表结点（堆上 `malloc`） | 表内下一个空槽（线性/二次/双重探测） |
| 负载因子 α 上限 | 可以 > 1（Java 的 `HashMap` 默认 0.75） | 必须 < 1，工程上压到 0.5~0.7 |
| 查找代价 | `Θ(1 + α)`：先算桶，再走链 | 未命中 `Θ(1/(1-α))`（命中约 `(1/α)·ln(1/(1-α))`），α=0.9 时约 10 次探测 |
| 单次最坏 | O(n)（所有键挤一个桶） | O(n)（长探测簇） |
| 删除 | 找到前驱，摘链，`free`，O(1+α) | **不能置空**，必须写墓碑 `DELETED` |
| 缓存局部性 | 差：每个结点一次随机访存 | 好：连续探测，同一缓存行 |
| 额外空间 | 每结点一个 `next` 指针 + malloc 头（约 16 字节） | 无指针，但要预留空槽（α=0.5 就是两倍表） |
| 实现复杂度 | 低（链表操作） | 中（探测序列、状态标记、表满检测） |
| 典型代表 | `std::unordered_map`、Java `HashMap`、本章示例 | Rust `HashMap`、Python `dict`、Go `map` |

**开放寻址为什么删除必须留墓碑**：线性探测的查找依赖"遇到空槽就停"。若把删掉的槽设为空，后面的键就"断链"了——查找会在空槽处提前放弃，明明存在的键被判为不存在。所以删除要写一个特殊标记 `DELETED`：查找时**穿过**它继续走，插入时可以复用它。代价是墓碑会越积越多，α 的"有效值"上升，最终仍要靠 rehash 清掉。

**拉链法为什么敢让 α 到 1**：链长是随机的。把 n 个键随机投进 nb 个桶，单桶长度的期望是 α，方差也是 α 量级；α = 0.75 时绝大多数桶只有 0 或 1 个结点，"平均常数次比较"成立。这也是为什么哈希表的复杂度总带着"**期望**"两个字：最坏情况（所有键同桶）依然是 O(n)，而好的哈希函数 + 随机化只能让最坏情况"难以被构造"，不能删除它。

### 负载因子：α 是哈希表的油门

`α = size / nb`。它不是实现细节，而是"性能旋钮"（下表探测次数是**查找失败**的期望，查找成功要便宜一些）：

| α | 拉链法平均链长 | 开放寻址期望探测次数 `1/(1-α)` | 结论 |
| --- | --- | --- | --- |
| 0.25 | 0.25 | 1.33 | 浪费 3/4 的空间 |
| 0.5 | 0.5 | 2 | 空间换时间，稳妥 |
| 0.75 | 0.75 | 4 | 拉链法常用默认值 |
| 0.9 | 0.9 | 10 | 探测开始明显变慢 |
| 1.0 | 1.0 | ∞ | 开放寻址**表满**，插入死循环 |

所以拉链法在 `α > 3/4` 时扩容，开放寻址在 `α > 0.7` 左右扩容。

### 扩容：翻倍 + 整表搬运

```c
static void hm_grow(HashMap *m)
{
    int new_nb = m->nb * 2;
    HNode **fresh = calloc((size_t)new_nb, sizeof *fresh);
    CHECK(fresh != NULL);

    for (int i = 0; i < m->nb; i++) {
        HNode *p = m->bucket[i];
        while (p != NULL) {
            HNode *next = p->next;          /* ① 先存后继 */
            unsigned int idx = hash_int(p->key) & (unsigned int)(new_nb - 1);
            p->next = fresh[idx];           /* ② 头插进新桶，顺序无关 */
            fresh[idx] = p;
            p = next;                       /* ③ 再走老链表 */
        }
    }
    free(m->bucket);
    m->bucket = fresh;
    m->nb = new_nb;
}
```

三处细节都是踩过的坑：

- **① 先存 `next`**。②里把 `p->next` 改写成了新桶的头指针，之后再读 `p->next` 就走进了新表，老链表剩下的结点全部丢失（同时泄漏）。
- **② 用 `new_nb - 1` 算新下标**。用旧 `nb` 算出来的下标在新表里毫无意义。反过来，"下标依赖 `nb`"也正是**不能只扩容不搬运**的原因：没有任何办法把旧桶 i 整体搬到新桶 j —— 同一个桶里的键，在新 `nb` 下可能分散到多个桶。
- **不能"就地翻倍"**。有人想 `realloc` 把桶数组拉长一倍，然后把第 i 个桶的链拆到 i 和 i+nb 两个桶里——只有在哈希函数形如 `h = f(key) & (nb-1)` 且 f 已知、低位不变时才成立；一般哈希函数不保证，所以整表 rehash 是唯一通用的做法。

### 均摊账：n 次 put 的搬运总量 < 2n

从不小于 8 开始、α 到 3/4 就翻倍，那么一次扩容发生在 size ≈ 0.75·nb 时，搬 0.75·nb 个结点，随后桶数翻倍。总搬运量是等比级数：

| 扩容序号 | 扩容前 nb | 搬运结点数 | 累计 |
| --- | --- | --- | --- |
| 1 | 8 | 6 | 6 |
| 2 | 16 | 12 | 18 |
| 3 | 32 | 24 | 42 |
| 4 | 64 | 48 | 90 |
| 5 | 128 | 96 | 186 |
| … | … | … | 收敛到 < 2n |

所以 n 次 put 的总代价 < 3n，**均摊 O(1)**；单次 put 最坏 O(n)（正好赶上扩容）。这与第 4 章顺序栈的倍增扩容是同一笔账，只是"搬运"从 `memcpy` 变成了"逐个重算下标"。

**缩容要滞后**。如果 `α < 0.25` 就缩一半，那么在 0.25 附近反复 put/erase 会触发"扩容—缩容—扩容"的**抖动**（thrashing），每次都 O(n)。工程做法是缩容阈值远低于扩容阈值（例如扩 0.75 / 缩 0.1），或者干脆不缩。

## 2. 手写 int→int 拉链哈希表

数据结构只有三个字段，但每个都有明确语义：

```c
typedef struct HNode {
    int key;
    int val;
    struct HNode *next;
} HNode;

typedef struct {
    HNode **bucket; /* bucket[i] 是第 i 个桶的链表头 */
    int nb;         /* 桶数，始终是 2 的幂：idx = h & (nb - 1) */
    int size;       /* 键值对个数；负载因子 = size / nb */
} HashMap;
```

`size` 必须单独存，不能靠"遍历数结点"得到——否则每次判断负载因子都要 O(n)。`nb` 单独存，是因为 `sizeof(bucket)` 只给你指针大小。

### put：先查重，再扩容，最后头插

```c
/* 返回 true 表示插入了新键，false 表示覆盖了已有的值 */
static bool hm_put(HashMap *m, int key, int val)
{
    unsigned int idx = hash_int(key) & (unsigned int)(m->nb - 1);

    for (HNode *p = m->bucket[idx]; p != NULL; p = p->next) {
        if (p->key == key) {
            p->val = val;   /* 重复 key 覆盖：size 不变 */
            return false;
        }
    }

    if ((long long)(m->size + 1) * 4 > (long long)m->nb * 3) {
        hm_grow(m);
        idx = hash_int(key) & (unsigned int)(m->nb - 1); /* 桶数变了，idx 必须重算 */
    }

    HNode *n = malloc(sizeof *n);
    CHECK(n != NULL);
    n->key = key;
    n->val = val;
    n->next = m->bucket[idx];   /* 头插 O(1)，不需要尾指针 */
    m->bucket[idx] = n;
    m->size++;
    return true;
}
```

顺序很讲究：

1. **先查重**。先扩容再查重不是错，但"重复 key 覆盖"这条路径会白搬一次表；更重要的是，如果先扩容再顺着**旧** `idx` 插入，结点会被放进错误的桶，之后永远查不到。
2. **扩容后重算 `idx`**。这是本节最容易漏的一行。
3. **扩容判断用乘法而不是除法**：`(size+1) * 4 > nb * 3` 等价于 `α > 0.75`，但避免了浮点，也避免了 `size/nb` 的整数截断。乘 4 可能溢出 int，所以左边转 `long long`。

### get：为什么是 `bool` + `int *out`

```c
/* 找到返回 true 并写出 *out；键不存在返回 false，不碰 *out */
static bool hm_get(const HashMap *m, int key, int *out)
{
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
```

"查不到返回 -1"在 LC 1 里能用（下标非负），但**通用哈希表不能这么设计**：`-1`、`0`、`INT_MIN` 都可能是合法的 value。把"是否存在"和"值是多少"分成两个返回值，调用方就不可能误判。C 里两个返回值最自然的写法就是"返回 bool，值走指针"（或返回 `struct { bool ok; int val; }`）。

### free：先存后继

```c
for (int i = 0; i < m->nb; i++) {
    HNode *p = m->bucket[i];
    while (p != NULL) {
        HNode *next = p->next; /* 先存后继再 free */
        free(p);
        p = next;
    }
}
free(m->bucket);
free(m);
```

`free(p); p = p->next;` 是标准 use-after-free：ASan 会直接报 `heap-use-after-free`。这也是为什么本章示例的每个 `free` 循环都写成"先存 `next`"。

完整实现（含 `hm_create` 的 2 的幂取整、`hash_int`、`hm_grow`）在 [`examples/ch05_hash_string.c`](./examples/ch05_hash_string.c)。第 2 章做前缀和用的 `CountMap`（见 [examples/ch02_array.c](./examples/ch02_array.c)）是同一套拉链思路的极简版：key 是 `long long` 前缀和、value 是出现次数，没有扩容——本章把扩容补上了。**删除**在拉链法里只是"找到前驱、摘链、free、`size--`"，留作练习（开放寻址的删除才是真麻烦，见第 1 节的墓碑）。

## 3. 字符串哈希：多项式 rolling hash 与 uint64 自然溢出

字符串不能直接当下标，得先变成整数。最常用的两种：

```c
/* FNV-1a：先异或再乘，任意字节流都摊得开 */
static uint64_t hash_fnv1a(const char *s)
{
    uint64_t h = 1469598103934665603ULL; /* FNV offset basis */
    for (; *s != '\0'; s++) {
        h ^= (unsigned char)*s;
        h *= 1099511628211ULL;           /* FNV prime */
    }
    return h;
}

/* 多项式 rolling hash：把字符串看成 BASE 进制数 */
static uint64_t hash_poly(const char *s)
{
    uint64_t h = 0;
    for (; *s != '\0'; s++) {
        h = h * 131 + (unsigned char)*s;
    }
    return h;
}
```

两者都**必须**用无符号类型。原因不是"无符号更好看"，而是 C 标准的两条硬规定：

- 无符号整数的运算**按 2^N 取模**，溢出有定义（N1570 §6.2.5p9）。所以 `uint64_t` 的乘法溢出就是"自动 mod 2^64"，正是我们想要的。
- 有符号整数溢出是**未定义行为**（§6.5p5）。`int h = h * 131 + c` 一旦越界，编译器可以假设它不会发生，于是删掉检查、改变循环、甚至直接返回常数。`-fsanitize=undefined` 会打印 `signed integer overflow: ... cannot be represented in type 'int'`。

这就是本章示例的 `hash_int` 全程用 `unsigned int` 的原因：哈希函数天生要在"模 2^N 的环"里算。

### 前缀哈希与 O(1) 子串比较

多项式哈希的真正威力在于能**增量**算前缀：

```c
/* H[i] = hash(s[0..i-1])，H[0] = 0；P[i] = BASE^i */
H[i + 1] = H[i] * BASE + s[i];
P[i + 1] = P[i] * BASE;
```

于是任意子串 `s[l..r]`（长度 `len = r-l+1`）的哈希是：

```
hash(l, r) = H[r+1] - H[l] * P[len]
```

推导：`H[r+1]` 把 `s[0..r]` 看成 BASE 进制数，最高位是 `s[0]`；把 `H[l]` 乘 `BASE^len` 正好"左移 len 位"，对齐到同一量级，相减就只剩 `s[l..r]` 那一段。两个串长度相同、哈希相同，就**大概率**是同一个串——这就是 Rabin–Karp 的基础。

```c
/* 在 haystack 里找 needle，返回起始下标，找不到 -1（期望 O(n+m)） */
static int rabin_karp(const char *h, const char *n)
{
    int m = (int)strlen(n);
    int len = (int)strlen(h);
    if (m == 0) return 0;
    if (len < m) return -1;

    uint64_t ph = hash_poly(n);
    uint64_t p = 1;                  /* BASE^(m-1) */
    for (int i = 0; i < m - 1; i++) {
        p *= 131;
    }

    uint64_t wh = 0;                 /* 窗口哈希 */
    for (int i = 0; i < m; i++) {
        wh = wh * 131 + (unsigned char)h[i];
    }
    for (int i = 0;; i++) {
        if (wh == ph && memcmp(h + i, n, (size_t)m) == 0) {
            return i;                /* 哈希命中后仍要逐字节确认，防碰撞 */
        }
        if (i + m >= len) break;
        wh = (wh - (unsigned char)h[i] * p) * 131 + (unsigned char)h[i + m];
    }
    return -1;
}
```

窗口滑动那行是 rolling 的核心：**先把最左字符的贡献减掉，再整体乘 BASE 左移一位，最后加上新字符**。`wh - h[i]*p` 可能"借位"变成巨大的 `uint64_t`，但因为一切都在 mod 2^64 下进行，减法结果正是我们想要的余数——无符号回绕在这里不是 bug，是特性。

### 碰撞：概率、攻击与对策

`uint64_t` 的空间是 2^64，n 个子串两两比较的碰撞概率约 `n²/2^65`（生日界）。n = 10^5 时约 `2.7 × 10^-10`，工程上够用；但：

- **可被构造**。mod 2^64 的多项式哈希对固定 BASE 存在已知的碰撞串（"anti-hash" 测试），Codeforces 上专门有卡单哈希的题目。
- **对策一：随机 BASE**。进程启动时随机取一个奇数 BASE，攻击者无法预知，构造就失效。
- **对策二：双哈希**。同时用两个不同模数（例如 `2^64` 与 `10^9+7`），碰撞概率降到乘积量级。
- **对策三：哈希命中后 `memcmp` 确认**（如上面的 Rabin–Karp）。代价是每次命中 O(m)，最坏退化成 O(nm)，但期望仍是 O(n+m)。

哈希表里的字符串键也是同理：`std::hash<std::string>` 这类实现都会在内部做混合，语言层面还会加随机种子防 HashDoS。

## 4. KMP：`pi` 数组到底是什么

### 暴力匹配慢在哪

```c
for (i = 0; i + m <= n; i++) {
    j = 0;
    while (j < m && h[i + j] == p[j]) j++;
    if (j == m) return i;
}
```

失配时 `i` 只前进 1、`j` 归 0，把刚刚匹配上的 m-1 个字符的信息**全部丢掉重来**。`h = "aaaa...a"`、`p = "aaa...ab"` 时每轮都比 m 次，总计 O(nm)。

KMP 的想法：失配时**文本指针不许后退**，只允许模式串右移。右移多少不靠猜，靠 `pi` 数组直接查。

### 定义：最长"真前缀 = 真后缀"

> `pi[i]` = `pat[0..i]` 这个前缀里，**最长的、既是真前缀又是真后缀**的那段的长度。

"真"（proper）的意思是"不能等于整体"：否则每个串的 `pi[i]` 都等于 `i+1`，毫无信息。`pi[0]` 恒为 0。

以 `pat = "ababaca"` 为例：

| i | 0 | 1 | 2 | 3 | 4 | 5 | 6 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `pat[i]` | a | b | a | b | a | c | a |
| `pat[0..i]` | a | ab | aba | abab | ababa | ababac | ababaca |
| 最长真前缀=真后缀 | — | — | `a` | `ab` | `aba` | — | `a` |
| `pi[i]` | 0 | 0 | 1 | 2 | 3 | 0 | 1 |

注意 `i = 4`：`"ababa"` 的前缀 `"aba"` 与后缀 `"aba"` 相等，长度 3；`"ab"` 与 `"ba"` 不等，`"a"` 与 `"a"` 也相等但更短，取最长 3。

### 构造：一次扫描，`k` 是"当前能复用的长度"

```c
/* pi[i] = pat[0..i] 的"最长真前缀 = 真后缀"的长度 */
static int *build_pi(const char *pat, int m)
{
    int *pi = malloc((size_t)m * sizeof *pi);
    CHECK(pi != NULL);

    pi[0] = 0;
    for (int i = 1, k = 0; i < m; i++) {
        while (k > 0 && pat[i] != pat[k]) {
            k = pi[k - 1];   /* 失配：退到次长的可复用后缀 */
        }
        if (pat[i] == pat[k]) {
            k++;             /* 接上一位，长度 +1 */
        }
        pi[i] = k;
    }
    return pi;
}
```

`k` 进入循环时的含义是：**`pat[0..i-1]` 的最长真前缀=真后缀长度**（也就是 `pi[i-1]`）。于是：

- 若 `pat[i] == pat[k]`，那条"前缀=后缀"的匹配又延长了一个字符，`k++` 就是 `pi[i]`；
- 若不等，说明长度 `k` 的那条候选前缀废了，要退到**更短的**候选。关键洞察是：`pat[0..k-1]` 的后缀里，能与 `pat[0..i-1]` 的后缀对上的最长长度恰好是 `pi[k-1]` —— 也就是对前缀自身再做一次同样的推理。所以 `k = pi[k-1]`，而不是 `k--`。

逐行跑一遍 `"ababaca"`：

| i | `pat[i]` | 进入时 k | 做了什么 | 退出时 k = `pi[i]` |
| --- | --- | --- | --- | --- |
| 0 | a | — | 规定 `pi[0] = 0` | 0 |
| 1 | b | 0 | `b ≠ a`，k 已为 0，不动 | 0 |
| 2 | a | 0 | `a == a` → `k = 1` | 1 |
| 3 | b | 1 | `b == pat[1] = b` → `k = 2` | 2 |
| 4 | a | 2 | `a == pat[2] = a` → `k = 3` | 3 |
| 5 | c | 3 | `c ≠ pat[3] = b` → `k = pi[2] = 1`；`c ≠ pat[1] = b` → `k = pi[0] = 0`；`c ≠ pat[0] = a` → k 保持 0 | 0 |
| 6 | a | 0 | `a == a` → `k = 1` | 1 |

`k` 永远 `< i`，所以 `pat[k]` 不会越界——这是"真前缀"这个限制带来的额外好处。

### 匹配：失配时模式串右移，文本指针不动

```c
static int str_str(const char *haystack, const char *needle)
{
    if (haystack == NULL || needle == NULL) return -1;
    int m = (int)strlen(needle);
    if (m == 0) return 0;                  /* 空模式串按 C 标准返回 0 */
    int n = (int)strlen(haystack);
    if (n < m) return -1;

    int *pi = build_pi(needle, m);
    int k = 0;                             /* 已匹配的模式串前缀长度 */
    int found = -1;

    for (int i = 0; i < n; i++) {
        while (k > 0 && haystack[i] != needle[k]) {
            k = pi[k - 1];                 /* 模式串右移，i 不后退 */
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
```

**不变式**：进入每轮 `for` 时，`haystack[i-k .. i-1] == needle[0 .. k-1]`，且 `k` 是满足这个条件的**最大**值。`while` 里的每次 `k = pi[k-1]` 都在保持不变式的前提下把 `k` 调小，直到能接上新字符或 `k = 0`。

用 `"abababc"` 找 `"ababac"` 走一遍失配点：

```
haystack:  a b a b a b c
                     ↑ i = 5
needle:    a b a b a c
                     ↑ k = 5，h[5]='b' ≠ p[5]='c'，失配

已匹配 p[0..4] = "ababa"，它的最长真前缀=真后缀是 "aba"（pi[4] = 3）
=> 右移 2 位，让 "aba" 重新对上文本后缀，k 变成 3，i 仍是 5

haystack:  a b a b a b c
               a b a b a c     ← 模式串右移 2 位
                   ↑ k = 3，h[5]='b' == p[3]='b'，继续
```

对比暴力法：暴力会把 `i` 退回到 1、`k` 归零，从头再比；KMP 把已经确认的信息（`"aba"` 这段前缀）直接搬过来复用。

### 为什么总计 O(n+m)

`k` 的变化只有两种：每轮 `for` 最多 `k++` 一次（+1），`while` 里每次 `k = pi[k-1]` 都严格减小（至少 -1）。所以：

- `k` 的总增量 ≤ n（每轮最多一次 `++`）；
- 因为 `k ≥ 0`，`k` 的总减量 ≤ 总增量 ≤ n；
- 因此 `while` 循环体总共执行 ≤ n 次，整个扫描是 O(n)。

构造 `pi` 的循环同理（`i` 走 m 步，`k` 的上升与回退也照同一本势能账），所以两边合计 **O(n+m)**，空间 O(m)（`pi` 数组）。

### 常见变体与同一份 `pi` 的其它用途

- **next 数组 vs pi 数组**。很多教材把 `next` 定义为 `pi` 右移一位（`next[i] = pi[i-1]`），甚至 `next[0] = -1`，目的是把 `while (k > 0 && ...)` 的 `k > 0` 判断也省掉（用 `-1` 做哨兵）。两者等价，只是下标约定不同；**面试时一定要先说清自己的 `pi[i]` 定义**，否则代码对不上。
- **找所有出现位置**：`k == m` 时记录 `i-m+1`，然后 `k = pi[m-1]` 继续（不要 break），这样不会漏掉重叠出现（`"aaaa"` 里找 `"aa"` 有 3 个）。
- **最短循环节**：若 `m % (m - pi[m-1]) == 0`，则最短循环节长度是 `m - pi[m-1]`；否则整串是唯一循环节。`"abcabcabc"` 的 `pi[8] = 6`，`9 - 6 = 3`，`9 % 3 == 0` → 循环节 `"abc"`。
- **每个前缀出现的次数**：从 `pi` 树（把 i 连到 `pi[i-1]`）自底向上累加计数，可以 O(m) 求出所有前缀的出现次数。

## 5. Trie：把公共前缀折叠成一棵树

哈希表能查"这个完整的键在不在"，但查不了"有没有以 `app` 开头的键"——除非把所有键遍历一遍。Trie（前缀树）把键按字符拆开，公共前缀共享同一条链：

```
root
 ├─ a ─ p ─ p*               "app"
 │          └─ l ─ e*        "apple"
 └─ b ─ a ─ n ─ a ─ n ─ a*   "banana"
```

`*` 表示 `is_end = true`。注意 `"app"` 是 `"apple"` 路径上的一个结点——**一个结点既是某个单词的结尾，也可以继续往下长**，这就是 `search` 与 `startsWith` 只差一个 `is_end` 判断的原因。

```c
#define TRIE_SIGMA 26

typedef struct TrieNode {
    struct TrieNode *child[TRIE_SIGMA];
    bool is_end;   /* 有单词在此结束；只走过前缀的中间结点是 false */
} TrieNode;

typedef struct {
    TrieNode *root;
    int words;     /* 不同单词的个数 */
} Trie;
```

```c
/* 插入：缺哪段补哪段，最后一个结点置 is_end */
static bool trie_insert(Trie *t, const char *word)
{
    if (t == NULL || word == NULL || *word == '\0') return false;
    TrieNode *cur = t->root;
    for (const char *p = word; *p != '\0'; p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 'a' || c > 'z') return false;
        int i = c - 'a';
        if (cur->child[i] == NULL) {
            cur->child[i] = trie_node_new();   /* calloc(1, sizeof *p) */
        }
        cur = cur->child[i];
    }
    if (!cur->is_end) {
        cur->is_end = true;
        t->words++;
    }
    return true;
}

/* 沿路径走到底；路径不存在返回 NULL，空串返回 root */
static TrieNode *trie_walk(const Trie *t, const char *s)
{
    if (t == NULL || s == NULL) return NULL;
    TrieNode *cur = t->root;
    for (const char *p = s; *p != '\0'; p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 'a' || c > 'z') return NULL;
        cur = cur->child[c - 'a'];
        if (cur == NULL) return NULL;
    }
    return cur;
}

static bool trie_search(const Trie *t, const char *word)
{
    TrieNode *n = trie_walk(t, word);
    return n != NULL && n->is_end;   /* 路径存在还不够，必须正好是单词结尾 */
}

static bool trie_starts_with(const Trie *t, const char *prefix)
{
    return trie_walk(t, prefix) != NULL;
}
```

释放必须**后序**（先放 26 个孩子，再放自己），否则先 `free` 父结点就找不到孩子了：

```c
static void trie_node_free(TrieNode *n)
{
    if (n == NULL) return;
    for (int i = 0; i < TRIE_SIGMA; i++) {
        trie_node_free(n->child[i]);
    }
    free(n);
}
```

### 复杂度与空间账

| 操作 | 时间 | 说明 |
| --- | --- | --- |
| `insert` / `search` / `startsWith` | O(L) | L 是单词长度，与字典大小 n **无关** |
| 空间 | O(总字符数 × 26 指针) | 实际远小于上界：共享前缀只存一份 |

每个结点是 26 个指针（208 字节）加一个 `bool`，对齐后 216 字节，而它"代表"的一个字符只占 1 字节——**Trie 是典型的"用空间换 O(L) 查询"**。三种省空间的办法：

- **哈希表存子结点**：`child` 换成 `HNode *` 链，空间降到 O(实际边数)，代价是每步多一次哈希。
- **有序数组 / 双数组 Trie**（double-array trie）：把树压进两个整型数组，日本分词器 `MeCab` 用它存词典，查询是纯数组访存。
- **压缩前缀（radix tree / Patricia trie）**：把"单链"压成一个带字符串的结点，`Linux` 的页缓存索引、路由表（`nginx` 的 location 匹配）都用这个变体。

### 什么时候该用 Trie

- **前缀类查询**：自动补全、输入法候选、IP 路由最长前缀匹配、词典的"以 X 开头"。
- **按字典序输出**：对 Trie 做先序遍历，天然得到字典序（哈希表做不到，除非排序）。
- **共享前缀省空间**：存 10 万个 URL，前缀重复度极高。
- **01-Trie 求最大异或**（LC 421）：把整数按二进制位建 Trie，贪心走相反的位。
- **网格搜索去重**（LC 212 单词搜索 II）：Trie 让 DFS 在"当前路径已不是任何单词前缀"时立刻剪枝，这是它比"哈希集合 + 逐词搜索"快一个量级的原因。

对比一下"查前缀"的三种数据结构：

| 方案 | 查前缀 | 插单词 | 空间 |
| --- | --- | --- | --- |
| 哈希表 | O(n)：必须遍历所有键 | 期望 O(L) | O(总字符) |
| 排序数组 + 二分 | O(L log n)：二分到区间再扫 | O(n)（搬移） | O(总字符) |
| Trie | **O(L)** | O(L) | O(总字符 × 字母表) |

## 6. 易错点

- **哈希函数用有符号整数**。`int h = h * 131 + c` 溢出是 UB，`-Werror` 下不一定报，但 UBSan 会。全部换成 `uint32_t` / `uint64_t` / `unsigned int`。
- **桶数不是 2 的幂却用 `& (nb - 1)`**。`nb = 10` 时 `& 9` 只能取到 0、1、8、9 四个值，桶直接废掉 60%。要么保证 2 的幂（本章做法），要么老老实实 `% nb`。
- **`nb == 0` 时算 `nb - 1`**。空表必须至少 8 个桶；`calloc(0, ...)` 的返回值可能是 `NULL` 也可能是可 `free` 的指针，两种都不能拿来当"空表"。
- **桶数组用 `malloc` 而不是 `calloc`**。未初始化的 `HNode *` 是野指针，第一次插入就写飞。`calloc` 是零初始化的唯一保证。
- **扩容时忘了重算 `idx`**，或忘了先存 `p->next`。前者把结点插进错误桶（查不到），后者断链兼泄漏。
- **`free(p); p = p->next;`**：标准 use-after-free。先存 `next`。
- **用 `0` / `-1` 表示"查不到"**。value 值域里可能就有 `-1`。要"bool + out 参数"或独立的哨兵结构。
- **开放寻址删除直接置空**：探测链断裂，后面的键全部查不到。必须写 `DELETED` 墓碑，查找时穿过、插入时复用。
- **开放寻址在表满时 `while` 死循环**。插入前必须保证"至少还有一个空槽"（容量 ≥ 2n，或 α 上限 0.7 + 扩容）。
- **拿字符串指针当键比较**。`if (p->key == key)` 对 `char *` 比的是地址；必须 `strcmp`，并且存的是**副本**（`strdup`）而不是调用方的临时缓冲区。
- **`char` 有符号导致下标为负**。`cnt[s[i] - 'a']` 在 `s[i]` 是高位字节（>127）时可能越界写。先转 `(unsigned char)`，并检查范围。
- **KMP 里把 `while` 写成 `if`**。`pat[i] != pat[k]` 可能连续失配多次，一次 `k = pi[k-1]` 退不到 0。
- **`k == m` 之后继续访问 `needle[k]`**。命中后必须 `break`（或先把 `k` 拨回 `pi[m-1]` 再继续找下一个），否则越界读。
- **空 needle 的语义**。C 标准 `strstr(h, "")` 返回 `h`（即下标 0），LeetCode 28 同样约定返回 0。别写 `return -1`。
- **Trie 的 `search` 只看路径不看 `is_end`**：`"app"` 是 `"apple"` 的前缀，路径一定存在，但没插入过 `"app"` 时它不是单词。
- **Trie 的 `is_end` 只置不查**：重复插入同一个词时若每次都 `words++`，"单词数"会虚高（本章示例先判 `!is_end`）。
- **Trie 递归释放深度 = 最长单词长度**。10^5 字符的单词会让默认 8 MB 栈溢出；工程实现要改成显式栈或迭代后序。
- **`cnt[26]` 假设小写字母**。题目改成"任意 ASCII"就要开到 256；改成 Unicode 就得先按码点解码（UTF-8 多字节），不能按 `char` 数。

## LeetCode 实战

四道题刚好覆盖本章四条主线：LC 1 是哈希表的一次遍历，LC 242 是"能用数组当哈希就不用哈希表"，LC 28 是 KMP，LC 208 是 Trie。

### LC 1 · 两数之和（简单）

**题意**：给整数数组 `nums` 和目标 `target`，找出**两个不同下标** `i ≠ j` 使 `nums[i] + nums[j] == target`，返回这两个下标（任意顺序，保证恰有一个答案）。`2 <= n <= 10^4`，`-10^9 <= nums[i], target <= 10^9`。

**思路**：把"找两个数"变成"对每个 `x` 问一句：`target - x` 之前出现过吗"。边扫边把 `nums[i] -> i` 插进哈希表，查询在插入之前做——这样既保证 `i ≠ j`，又让重复值（`[3,3]`）取到最早的下标。`target - nums[i]` 惯用 `long long` 算：本题约束下差值的范围是 `[-2·10^9, 2·10^9]`，刚好卡在 `int` 边界内，但值域稍一放宽（或 `nums[i] == INT_MIN`）就会溢出成 UB。

**复杂度**：时间 O(n) 期望（哈希表 O(1) 均摊），空间 O(n)。暴力是 O(n²) / O(1)。

这里给**开放寻址**版（单文件、无链表，LeetCode 上更省代码；本章示例文件里是拉链版，两版都 O(n) 期望）：

```c
#include <limits.h>
#include <stdlib.h>

/* 32 位混合：让相邻 key 落到不同桶 */
static unsigned int mix(unsigned int x)
{
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}

int *twoSum(int *nums, int numsSize, int target, int *returnSize)
{
    *returnSize = 0;

    int cap = 8;
    while (cap < 2 * numsSize) {
        cap <<= 1;  /* 2 的幂，且至少两倍于元素数：保证永远有空槽 */
    }
    int *keys = malloc((size_t)cap * sizeof *keys);
    int *slot = calloc((size_t)cap, sizeof *slot); /* 存"下标 + 1"，0 表示空槽 */
    int *out = NULL;

    for (int i = 0; i < numsSize && out == NULL; i++) {
        long long need = (long long)target - nums[i]; /* 先扩宽：int 减法会溢出 */
        if (need >= INT_MIN && need <= INT_MAX) {
            unsigned int h = mix((unsigned int)(int)need) & (unsigned int)(cap - 1);
            while (slot[h] != 0) {          /* 线性探测 */
                if (keys[h] == (int)need) {
                    out = malloc(2 * sizeof *out);
                    out[0] = slot[h] - 1;
                    out[1] = i;
                    *returnSize = 2;
                    break;
                }
                h = (h + 1) & (unsigned int)(cap - 1);
            }
        }
        if (out != NULL) {
            break;
        }

        /* 插入 nums[i]；同值重复插入无妨，查找时总会先命中最早存进去的那份 */
        unsigned int h = mix((unsigned int)nums[i]) & (unsigned int)(cap - 1);
        while (slot[h] != 0) {
            h = (h + 1) & (unsigned int)(cap - 1);
        }
        keys[h] = nums[i];
        slot[h] = i + 1;
    }

    free(keys);
    free(slot);
    return out; /* 交给 LeetCode 释放 */
}
```

**易错点**：

- **先插后查**：`target = 2 * nums[i]` 时 `nums[i]` 会配到自己，返回 `i == j`。查询必须在插入之前。
- **`target - nums[i]` 用 int**：本题约束下恰好不溢出，但这是"运气"——`nums` 值域一旦放宽或出现 `INT_MIN`，`int` 减法就是 UB。先转 `long long`，再判断结果是否落在 `int` 范围内。
- **重复值覆盖了下标**：`[3,3], 6`。若用 `map[nums[i]] = i` 无条件覆盖，第一次的 0 被覆盖成 1，之后查 `3` 得到 1，再配当前 1 → `i == j`。所以"存在就不插"。
- **`slot` 存 0 当下标**：0 既是合法下标又是"空槽"标记，冲突。存 `i + 1`（或另开 `used` 数组）。
- **表满死循环**：容量不足 `2n` 时 `while (slot[h] != 0)` 永不退出。`cap >= 2 * numsSize` 是硬要求。
- `cap` 用 `1 << k` 手算且忘了 n 可能为 1：`2 * 1 = 2 < 8`，靠 `cap = 8` 兜底。

### LC 242 · 有效的字母异位词（简单）

**题意**：给两个字符串 `s`、`t`，判断 `t` 是否是 `s` 的字母异位词（字符种类与出现次数完全相同，顺序无关）。只含小写英文字母，`1 <= 长度 <= 5·10^4`。

**思路**：长度不等直接 `false`；否则用一个 26 槽计数器，扫一遍：`s` 的字符 +1、`t` 的字符 -1，最后 26 个计数全零即互为异位词。**这就是"键值域很小且稠密"时最朴素的哈希**——字符 `c` 的哈希值就是 `c - 'a'`，连哈希函数都不用写，O(1) 空间。

**复杂度**：时间 O(n)，空间 O(1)（26 个 `int` 是常数）。排序后逐字符比较是 O(n log n)、空间 O(1)（原地排序）或 O(n)（副本），能过但不是最优。

```c
#include <stdbool.h>
#include <string.h>

bool isAnagram(char *s, char *t)
{
    size_t ls = strlen(s);
    size_t lt = strlen(t);
    if (ls != lt) {
        return false;   /* 长度不同，字符数必然对不上 */
    }

    int cnt[26] = {0};
    for (size_t i = 0; i < ls; i++) {
        cnt[s[i] - 'a']++;
        cnt[t[i] - 'a']--;
    }

    for (int i = 0; i < 26; i++) {
        if (cnt[i] != 0) {
            return false;
        }
    }
    return true;
}
```

**易错点**：

- **只比长度不比计数**：`"aacc"` 与 `"ccca"` 长度相同但不是异位词，必须落到计数上。
- **开两个数组分别统计再比较**：对，但多一倍空间；一个 +1 一个 -1 更好，最后只需检查"是否全零"，不用逐个比较两个数组。
- **`cnt` 不初始化**：`int cnt[26];` 是栈上垃圾值，必须 `= {0}`。
- **用 `strlen` 前后各算一次**：O(n) 也算两遍，先存变量。
- **含非小写字母时 `s[i] - 'a'` 越界**：本题保证小写，通用实现要开 256 槽并转 `unsigned char`（本章示例文件还额外做了范围检查）。
- **以为"异位词"要求顺序不同**：`s == t` 也算（`"a"` 与 `"a"` 返回 `true`）。
- **Unicode**：按字节统计对 UTF-8 中文是"字节异位词"，不是"字符异位词"，需要先按码点解码。

### LC 28 · 找出字符串中第一个匹配项的下标（中等）

**题意**：给 `haystack` 和 `needle`，返回 `needle` 在 `haystack` 中第一次出现的下标，不存在返回 `-1`；`needle` 为空串返回 `0`。`1 <= haystack.length, needle.length <= 10^4`。

**思路**：KMP。先对 `needle` 建 `pi` 数组（`pi[i]` = `needle[0..i]` 的最长真前缀=真后缀长度），再单指针扫 `haystack`，失配时 `k = pi[k-1]` 右移模式串，文本指针不后退。

**复杂度**：预处理 O(m)，匹配 O(n+m)；空间 O(m)。暴力 O(nm) 在 `10^4` 规模、随机数据下也能过，但 `"aaaa...a"` 找 `"aaa...ab"` 会退化，且面试要的就是 KMP。

```c
#include <stdlib.h>
#include <string.h>

/* pi[i] = needle[0..i] 的"最长真前缀 = 真后缀"的长度 */
static int *build_pi(const char *pat, int m)
{
    int *pi = malloc((size_t)m * sizeof *pi);
    pi[0] = 0;

    for (int i = 1, k = 0; i < m; i++) {
        while (k > 0 && pat[i] != pat[k]) {
            k = pi[k - 1];      /* 退到次长的可复用后缀；k < i，pat[k] 不越界 */
        }
        if (pat[i] == pat[k]) {
            k++;                /* 当前字符接在最长真前缀之后 */
        }
        pi[i] = k;
    }
    return pi;
}

int strStr(char *haystack, char *needle)
{
    int m = (int)strlen(needle);
    if (m == 0) {
        return 0;               /* 空模式串：C 标准与 LC 都约定返回 0 */
    }
    int n = (int)strlen(haystack);
    if (n < m) {
        return -1;              /* needle 比 haystack 长，pi 都不用建 */
    }

    int *pi = build_pi(needle, m);
    int k = 0;                  /* 已匹配前缀长度：h[i-k..i-1] == needle[0..k-1] */
    int ans = -1;

    for (int i = 0; i < n; i++) {
        while (k > 0 && haystack[i] != needle[k]) {
            k = pi[k - 1];      /* 模式串右移，i 不后退 */
        }
        if (haystack[i] == needle[k]) {
            k++;
        }
        if (k == m) {
            ans = i - m + 1;
            break;
        }
    }

    free(pi);
    return ans;
}
```

**易错点**：

- **`while` 写成 `if`**：连续失配时退不彻底。
- **`k = pi[k-1]` 写成 `k--`**：会退到"比实际可复用长度更长"的位置，错过匹配。
- **`pi` 定义为"最长公共前后缀长度（含自身）"**：那就恒等于 `i+1`，整个算法失效。"真"这个字是定义的一部分。
- **`k == m` 后继续循环**：`needle[k]` 越界（`k == m`）。本题找到第一个就返回，直接 `break`；若要找全部，先 `k = pi[m-1]` 再继续。
- **空 needle 返回 -1**：标准语义是 0。
- **`pi` 没 `free`**：LeetCode 不报错（进程结束回收），但 ASan 会报 leak，面试也可能被追问内存。
- **`int` 存 `strlen`**：字符串 ≤ 10^4 没事，通用代码用 `size_t` 更稳（但要小心 `size_t` 减法回绕）。
- **以为 KMP 一定比暴力快**：短串、无重复数据下，KMP 的 `pi` 预处理反而更慢；O(n+m) 的价值在"最坏情况有保证"。

### LC 208 · 实现 Trie（前缀树）（中等）

**题意**：实现 `Trie` 类：`insert(word)`、`search(word)`（整词精确匹配）、`startsWith(prefix)`（是否有单词以该前缀开头）。`word` / `prefix` 只含小写字母，长度 ≤ 2000，调用次数 ≤ 3·10^4。

**思路**：每个结点 26 个孩子指针 + `is_end`。插入沿路补结点、末尾置 `is_end`；`search` 与 `startsWith` 共用"沿路径走到底"的函数，区别只在最后是否检查 `is_end`。

**复杂度**：三个操作都是 O(L)（L 为单词/前缀长度），与已插入单词数无关；空间 O(总字符数 × 26 指针)，实际因为共享前缀远小于上界。

```c
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#define SIGMA 26

typedef struct TrieNode {
    struct TrieNode *child[SIGMA];
    bool is_end;
} TrieNode;

typedef struct {
    TrieNode *root;
} Trie;

/* calloc 一次搞定：child 全 NULL、is_end 为 false */
static TrieNode *node_new(void)
{
    return calloc(1, sizeof(TrieNode));
}

Trie *trieCreate(void)
{
    Trie *t = malloc(sizeof *t);
    t->root = node_new();
    return t;
}

void trieInsert(Trie *obj, char *word)
{
    TrieNode *cur = obj->root;
    for (const char *p = word; *p != '\0'; p++) {
        int i = *p - 'a';
        if (cur->child[i] == NULL) {
            cur->child[i] = node_new();   /* 只补缺失的那段前缀 */
        }
        cur = cur->child[i];
    }
    cur->is_end = true;
}

/* 沿路径走到底；路径不存在返回 NULL */
static TrieNode *walk(const Trie *obj, const char *s)
{
    const TrieNode *cur = obj->root;
    for (const char *p = s; *p != '\0'; p++) {
        cur = cur->child[*p - 'a'];
        if (cur == NULL) {
            return NULL;
        }
    }
    return (TrieNode *)cur;
}

bool trieSearch(Trie *obj, char *word)
{
    TrieNode *n = walk(obj, word);
    return n != NULL && n->is_end;   /* 路径存在还不够，必须正好是单词结尾 */
}

bool trieStartsWith(Trie *obj, char *prefix)
{
    return walk(obj, prefix) != NULL;
}

static void node_free(TrieNode *n)
{
    if (n == NULL) {
        return;
    }
    for (int i = 0; i < SIGMA; i++) {
        node_free(n->child[i]);      /* 后序：先放孩子再放自己 */
    }
    free(n);
}

void trieFree(Trie *obj)
{
    node_free(obj->root);
    free(obj);
}
```

**易错点**：

- **`search` 漏了 `is_end`**：插入 `"apple"` 后 `search("app")` 返回 `true`，错。
- **`startsWith` 也去查 `is_end`**：`app` 是 `apple` 的前缀但没单独插入，`startsWith("app")` 必须 `true`。
- **`is_end` 用 `int` 却不初始化**：`malloc` 不是 `calloc`，野值当 `true`。
- **重复插入同一个词把计数加两次**：若维护 `words`，先判 `!is_end`。
- **释放用先序或只 `free(root)`**：泄漏所有结点，ASan 报 `direct-leak`。
- **`child` 数组用 `malloc` 不初始化**：必须 `calloc`。
- **字母表假设 26**：题目含大写/数字时要扩到 52/62 或改用哈希表存孩子。
- **递归深度 = 单词长度**：本题 2000 没事；若单词可达 10^5，递归 `node_free` 会爆栈，要改显式栈。
- **LeetCode 的 C 接口把参数写成 `char *`**（非 `const`），签名对不上会编译错误；`walk` 里 `const` 和 `TrieNode *` 的转换记得加显式 cast 消警告。

## 复杂度账本

n 为键/元素个数，m 为模式串长度，L 为单词长度，α 为负载因子。

| 操作 / 题目 | 时间 | 空间 | 备注 |
| --- | --- | --- | --- |
| 哈希表 `put` / `get`（拉链，α ≤ 0.75） | 期望 O(1)，最坏 O(n) | O(n) | 最坏 = 所有键同桶 |
| 哈希表 `put` / `get`（开放寻址，α ≤ 0.7） | 期望 O(1/(1-α))，最坏 O(n) | O(nb) | α=0.9 时平均 10 次探测 |
| 哈希表扩容一次 | O(n) | 2 倍 | n 次 put 总计 < 2n 次搬运，均摊 O(1) |
| 拉链法删除 | O(1 + α) | — | 找到前驱摘链；开放寻址需墓碑 |
| 整数哈希 `hash_int` | O(1) | O(1) | 两轮异或/乘法 |
| 字符串哈希（单串） | O(L) | O(1) | 多项式或 FNV-1a |
| 前缀哈希预处理 | O(n) | O(n) | `H[i]`、`P[i]` 两个数组 |
| 子串哈希查询 | O(1) | — | `H[r+1] - H[l]·P[len]` |
| Rabin–Karp | 期望 O(n+m)，最坏 O(nm) | O(1) | 最坏 = 每次哈希命中都 `memcmp` |
| KMP 预处理 | O(m) | O(m) | `pi` 数组 |
| KMP 匹配 | O(n+m) | O(m) | 文本指针不后退 |
| 暴力匹配 | O(nm) | O(1) | `"aaaa…"` 找 `"aa…ab"` 的最坏情形 |
| Trie 插入 / 查询 / 前缀 | O(L) | O(总字符 × 26 指针) | 与字典大小无关 |
| Trie 全量释放 | O(结点数) | O(深度) 栈 | 后序递归 |
| LC 1 两数之和（哈希） | O(n) 期望 | O(n) | 边查边插 |
| LC 1 暴力 | O(n²) | O(1) | 对照用 |
| LC 242 异位词（计数） | O(n) | O(1) | 26 个计数器 |
| LC 242 排序比较 | O(n log n) | O(1)~O(n) | 原地排序 / 副本 |
| LC 28（KMP） | O(n+m) | O(m) | 本题 n, m ≤ 10^4 |
| LC 28 暴力 | O(nm) | O(1) | 数据弱时也能过 |
| LC 208 每个操作 | O(L) | O(L) 新结点 | L ≤ 2000 |

## 自测

1. 桶数 `nb = 16`，哈希函数是 `idx = key % nb`。键集 `{0, 16, 32, 48}` 会怎样？如果换成 `hash_int(key) & 15` 呢？
   <details><summary>答案</summary>

   四个键全部落在 0 号桶，链长 4，查找退化成 O(4)。桶数翻倍到 32 只能把它们拆成两桶（键 0、32 在 0 号桶，16、48 在 16 号桶）——32 个桶里只用到 2 个。根因是键的低 5 位只有"全 0"和"仅第 4 位为 1"两种，`% nb` / `& (nb-1)` 都只看低位。换 `hash_int` 后，混合函数把高位差异摊到低位，四个键会散到不同桶（大概率）。教训：**桶数只决定"有多少格子"，哈希函数才决定"键怎么分布"**；键有明显低位规律（页对齐地址、`10^k` 的倍数、ASCII 小写字母）时，必须先混合。

   </details>

2. 拉链哈希表在 `α = 3` 时还能正常工作吗？查找的期望代价是多少？开放寻址在 `α = 3` 时会怎样？
   <details><summary>答案</summary>

   拉链法可以：每个桶平均挂 3 个结点，查找期望比较 `1 + α/2 ≈ 2.5` 次（命中时），仍是 O(1) 量级，只是常数变大、内存变多。开放寻址不行：`α > 1` 意味着元素比槽多，物理上装不下；即使 `α = 0.99`，期望探测次数已是 100 次，且插入可能找不到空槽而死循环。这就是"拉链法容忍高负载、开放寻址必须留空"的根源。

   </details>

3. 为什么扩容必须"整表 rehash"，而不能像动态数组那样只 `realloc` 拉长？如果哈希函数恰好是 `h = key & (nb-1)`，能不能只把桶 i 的链分到 i 和 i+nb？
   <details><summary>答案</summary>

   因为下标依赖 `nb`：`idx = h(key) & (nb-1)` 或 `h(key) % nb`，`nb` 一改，同一个键的新下标与旧下标没有简单对应关系，所以每个结点都必须用新 `nb` 重算。若哈希函数就是 `key & (nb-1)` 且 `nb` 翻倍，那么旧下标 `i` 的键在新表里只可能落在 `i` 或 `i+nb`（因为只看低 k+1 位，多出来的那一位要么 0 要么 1），确实可以"拆链"而不用重算哈希——但这是特例，不是通用做法；一旦哈希函数带混合（如本章 `hash_int`），这个性质就没了。

   </details>

4. `int h = 0; for (p = s; *p; p++) h = h * 131 + *p;` 在 `s = "hello world"` 上会溢出吗？溢出后行为是什么？正确的写法是什么？
   <details><summary>答案</summary>

   会溢出（`131^11` 远超 `INT_MAX`）。`int` 溢出是**未定义行为**（C11 §6.5p5），不是"回绕成负数"；开了 `-fsanitize=undefined` 会打印 `signed integer overflow`，优化时编译器还可能据此做任意推导。正确写法是把 `h` 声明成 `uint64_t`（或 `uint32_t`）并把字符转 `(unsigned char)`：无符号运算按 2^N 取模有定义，回绕正是"mod 2^64 的多项式哈希"。同时注意 `*p` 为负（`char` 有符号 + 非 ASCII 字节）会污染结果。

   </details>

5. `pat = "ababab"` 的 `pi` 数组是什么？`pi[5]` 说明了什么？最短循环节是多长？
   <details><summary>答案</summary>

   `pi = [0, 0, 1, 2, 3, 4]`。`pi[5] = 4` 表示 `"ababab"` 的最长真前缀=真后缀是 `"abab"`（长度 4）。最短循环节 = `m - pi[m-1] = 6 - 4 = 2`，即 `"ab"`，且 `6 % 2 == 0` 验证成立。

   </details>

6. KMP 匹配时 `k` 从 3 降到 1 再降到 0，共降了 3 次。为什么整个匹配过程里 `k` 的总下降次数不会超过 n？
   <details><summary>答案</summary>

   因为 `k` 每次只 +1（`k++` 在每轮 `for` 最多一次），而 `k ≥ 0` 是下界。总下降量 ≤ 总上升量 ≤ 循环轮数 n。把 `k` 看成"势能"：`k++` 是充电 1，`k = pi[k-1]` 是放电（至少 1，可能更多）。总放电量不可能超过总充电量，所以 `while` 循环体总执行次数 ≤ n，匹配是 O(n)，加预处理 O(m) 得 O(n+m)。这也解释了为什么"看起来有两层循环"却不是 O(n²)：内层循环的迭代次数被势能记账吃掉了。

   </details>

7. 插入 `"apple"`、`"app"`、`"apply"` 之后，Trie 里有多少个结点？为什么 `search("appl")` 是 `false` 而 `startsWith("appl")` 是 `true`？
   <details><summary>答案</summary>

   1 个 root + `a`、`ap`、`app`、`appl`、`apple`、`apply` 共 6 个非根结点 = 7 个结点（`"app"` 复用 `app` 结点，只多一个 `is_end = true`）。`search("appl")` 的路径存在（`appl` 结点是 `apple`/`apply` 的中间结点），但 `is_end` 为 `false`，说明没有单词在此结束，所以 `false`；`startsWith` 只看路径，所以 `true`。这两个函数共用"走路径"，差别只有最后一行——这也是 LC 208 只写一个 `walk` 就够的原因。

   </details>

8. 用哈希表实现 LC 208 的三个操作，复杂度各是多少？为什么工程上仍然用 Trie？
   <details><summary>答案</summary>

   哈希表：`insert`/`search` 期望 O(L)（先算字符串哈希 O(L)，再比较），但 `startsWith` 必须遍历所有已插入单词逐个判断前缀，O(总字符数 × L)。Trie 的 `startsWith` 是 O(L)，与字典规模无关。此外 Trie 天然支持按字典序输出、带通配/模糊的批量前缀检索、以及 DFS 中的前缀剪枝（LC 212）。代价是空间：每个结点 26 个指针（208 字节），而哈希表只存实际字符。所以"前缀查询是主要负载"选 Trie，"只要精确匹配"选哈希表。

   </details>

## 延伸

- 哈希表的工程实现值得对比着读：`std::unordered_map`（拉链 + 素数桶 + 桶内自增长）、Rust `std::collections::HashMap`（开放寻址 + Robin Hood + SipHash 防 HashDoS）、Python `dict`（开放寻址 + 紧凑索引数组，3.6 起有序）、Go `map`（bucket 数组 + 每桶 8 个槽 + 溢出桶）。它们的差异几乎全部由"负载因子上限"和"删除怎么做"推出来。
- 哈希函数家族：MurmurHash3、xxHash、CityHash、SipHash（带密钥、抗 HashDoS）、wyhash。整数场景记住"乘一个奇数 + 异或右移"就够；字符串场景记住 FNV-1a 和多项式两族。
- 一致性哈希（consistent hashing）：把桶也映射到一个环上，扩容时只搬 `1/(k+1)` 的数据。这是分布式缓存、分库分表的基石，也是"扩容必须整表 rehash"在分布式下的对应解法。
- 字符串匹配的其它路线：Rabin–Karp（哈希，期望线性）、Z 函数（`z[i]` = 以 i 开头的后缀与整串的最长公共前缀）、Boyer–Moore（从右往左比，坏字符/好后缀规则，实践中最快的单模式匹配）、Aho–Corasick（把 KMP 的 `pi` 思想推广到多模式，等价于 Trie + 失配指针，`grep -F`、敏感词过滤都用它）。KMP 的 `pi` 与 AC 自动机的 `fail` 指针是同一个东西：**"失配后能复用的最长后缀"**。
- 后缀数组 / 后缀自动机：把"所有子串"压成 O(n) 结构，配合 LCP 数组可在 O(log n) 内比较任意两个后缀，是字符串竞赛题的主力。入门路径：`pi` → Z 函数 → 后缀数组（倍增 + 基数排序）→ 后缀自动机。
- 01-Trie 与可持久化 Trie：LC 421 最大异或、LC 1707 与数组中元素的最大异或值（排序 + 离线）、可持久化 Trie 求区间最大异或。它们把"位"当成字母表，与本章第 5 节是同一份代码，只是 `SIGMA = 2`、深度 = 位数。
- 布隆过滤器（Bloom filter）：用 k 个哈希函数 + 一个位数组回答"一定不在 / 可能在"，空间是哈希表的几十分之一，代价是有假阳性、不能删除（计数布隆过滤器可以）。这是"哈希 + 位图"的直接产物，缓存穿透防护、`Chrome` 的恶意 URL 检查都在用。
- 下一章：树与二叉搜索树。哈希表用"打散"换 O(1)，BST 用"有序"换 O(log n) 与范围查询——两种取舍正好相反，对照着看能记住"什么时候不该用哈希表"。
