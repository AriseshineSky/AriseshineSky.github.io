/*
 * ch10_dp.c —— 动态规划：零钱兑换、分割等和子集、LIS、编辑距离。
 *
 * 本章要建立的肌肉记忆：
 *   1. 四步法：定义状态（dp 的含义用一句话说清）→ 找转移（最后一步是什么）
 *      → 定初值（空集/空串/金额 0）→ 定遍历顺序（谁先算出来）；
 *   2. 记忆化搜索和递推是同一张表：写出暴力递归，加上"算过就查表"就是
 *      记忆化；把递归的依赖关系反过来填，就是递推。前者好写，后者省栈；
 *   3. 0-1 背包每件物品只能用一次：一维数组必须 j 从大到小（逆序），
 *      因为 dp[j - w] 要的是"上一行"的值，正序会被本行刚更新的值污染；
 *   4. 完全背包每件物品可以用无限次：j 从小到大（正序），因为 dp[j - w]
 *      要的正是"本行已经更新过的值"，即"再用一次第 i 件物品"；
 *   5. LIS 有两条路：O(n^2) 的 dp（以 i 结尾的最长长度）和 O(n log n) 的
 *      贪心 + 二分（tails[k] = 长度 k+1 的上升子序列的最小结尾）；
 *   6. 编辑距离 dp[i][j] 是前缀对前缀，三种操作对应三个邻居，滚动数组
 *      只留两行，把空间从 O(mn) 压到 O(min(m, n))。
 *
 * 编译运行：make ch10_dp && ./ch10_dp
 */
#include "ds.h"

/* ================= 0. 工具 ================= */

/* 确定性 LCG：每次跑的数据一样，随机交叉验证才可复现。 */
static unsigned int g_seed = 20251010u;

static int rand_int(int lo, int hi) /* 闭区间 [lo, hi] */
{
    g_seed = g_seed * 1103515245u + 12345u;
    return lo + (int)((g_seed >> 16) % (unsigned int)(hi - lo + 1));
}

/* ================= 1. LC 322 零钱兑换（完全背包） ================= */

/*
 * dp[j] = 凑出金额 j 所需的最少硬币数；凑不出记 INT_MAX。
 *
 * 外层枚举硬币、内层金额正序，这是完全背包的标准写法：
 * 处理硬币 c 时，dp[j - c] 可能已经在"同一枚硬币"这一轮里被更新过，
 * 于是 dp[j] = dp[j - c] + 1 就等价于"再用一枚 c"——无限次使用成立。
 *
 * 若把内层改成逆序，就退化成 0-1 背包（每枚硬币最多一次），
 * 对 [1,2,5] / 7 这种"每枚最多用一次也够"的样例仍然给出 2，
 * 但在 [3,5] / 9 上会错成 -1（3 + 5 只有 8）。
 */
int coin_change(const int *coins, int n, int amount)
{
    if (amount < 0) {
        return -1;
    }
    if (amount == 0) {
        return 0;
    }
    if (coins == NULL || n <= 0) {
        return -1;
    }

    int *dp = malloc(((size_t)amount + 1) * sizeof *dp);

    if (dp == NULL) {
        return -1;
    }

    dp[0] = 0;
    for (int j = 1; j <= amount; j++) {
        dp[j] = INT_MAX;
    }

    for (int i = 0; i < n; i++) {
        int c = coins[i];

        if (c <= 0) {
            continue; /* 防御：0 或负面额会让正序循环原地打转 */
        }
        for (int j = c; j <= amount; j++) {
            /* 先判 INT_MAX，避免 dp[j - c] + 1 溢出成负数 */
            if (dp[j - c] != INT_MAX && dp[j - c] + 1 < dp[j]) {
                dp[j] = dp[j - c] + 1;
            }
        }
    }

    int answer = (dp[amount] == INT_MAX) ? -1 : dp[amount];

    free(dp);
    return answer;
}

/*
 * 记忆化搜索版：和上面的递推是同一张表，只是填表方向相反。
 * memo[j] 三态：-2 没算过、-1 算过但凑不出、>= 0 最少硬币数。
 */
static int coin_dfs(const int *coins, int n, int rest, int *memo)
{
    if (rest == 0) {
        return 0;
    }
    if (rest < 0) {
        return -1;
    }
    if (memo[rest] != -2) {
        return memo[rest];
    }

    int best = -1;

    for (int i = 0; i < n; i++) {
        int sub = coin_dfs(coins, n, rest - coins[i], memo);

        if (sub >= 0 && (best < 0 || sub + 1 < best)) {
            best = sub + 1;
        }
    }

    memo[rest] = best;
    return best;
}

static int coin_change_memo(const int *coins, int n, int amount)
{
    if (amount < 0) {
        return -1;
    }
    if (amount == 0) {
        return 0;
    }
    if (coins == NULL || n <= 0) {
        return -1;
    }

    int *memo = malloc(((size_t)amount + 1) * sizeof *memo);

    if (memo == NULL) {
        return -1;
    }
    for (int j = 0; j <= amount; j++) {
        memo[j] = -2;
    }

    int answer = coin_dfs(coins, n, amount, memo);

    free(memo);
    return answer;
}

/* ================= 2. LC 416 分割等和子集（0-1 背包） ================= */

/*
 * 问题等价于：能不能从 nums 里挑一个子集，和恰好是 sum / 2。
 * dp[j] = 用已处理的数能否凑出 j。每个数只能用一次，所以内层 j 必须逆序。
 *
 * 逆序的理由：dp[j] 的新值依赖 dp[j - v]，而那个位置在"本行"还没被本轮
 * 改写（逆序时 j - v < j，尚未遍历到），读到的就是"上一行"的旧值。
 * 正序则 dp[j - v] 可能刚被 nums[i] 更新过，等于把同一个数用了两次。
 */
bool can_partition(const int *nums, int n)
{
    if (nums == NULL || n <= 0) {
        return true; /* 空集分成两个空集，和为 0 == 0 */
    }

    long long sum = 0;

    for (int i = 0; i < n; i++) {
        if (nums[i] > 0) {
            sum += nums[i];
        }
    }
    if (sum % 2 != 0) {
        return false; /* 奇数总和不可能对半分 */
    }

    int target = (int)(sum / 2);
    bool *dp = calloc((size_t)target + 1, sizeof *dp);

    if (dp == NULL) {
        return false;
    }

    dp[0] = true;

    for (int i = 0; i < n; i++) {
        int v = nums[i];

        if (v <= 0 || v > target) {
            continue; /* 超过 target 的数不可能进任何合法子集 */
        }
        for (int j = target; j >= v; j--) { /* 逆序 = 0-1 背包 */
            if (dp[j - v]) {
                dp[j] = true;
            }
        }
    }

    bool answer = dp[target];

    free(dp);
    return answer;
}

/* ================= 3. LC 300 最长递增子序列 ================= */

/*
 * O(n^2)：dp[i] = 以 nums[i] 结尾的最长严格递增子序列长度。
 * 转移看所有 j < i 且 nums[j] < nums[i]，答案取 max(dp[i])，
 * 不是 dp[n - 1]——最长的那条不一定以最后一个元素结尾。
 */
int length_of_lis(const int *nums, int n)
{
    if (nums == NULL || n <= 0) {
        return 0;
    }

    int *dp = malloc((size_t)n * sizeof *dp);

    if (dp == NULL) {
        return 0;
    }

    int best = 1;

    for (int i = 0; i < n; i++) {
        dp[i] = 1;
        for (int j = 0; j < i; j++) {
            if (nums[j] < nums[i] && dp[j] + 1 > dp[i]) {
                dp[i] = dp[j] + 1;
            }
        }
        if (dp[i] > best) {
            best = dp[i];
        }
    }

    free(dp);
    return best;
}

/*
 * O(n log n)：贪心 + 二分（patience sorting）。
 * tails[k] = 所有长度为 k + 1 的递增子序列里，最小的那个结尾。
 * tails 本身严格递增，于是可以二分找第一个 >= x 的位置替换它：
 *   - 替换不会让已有长度变差（结尾更小只会更容易接后面的数）；
 *   - 找不到 >= x 的位置说明 x 比所有结尾都大，长度 +1。
 * 注意 tails 不是某个真实的 LIS，只有它的长度是答案。
 */
int length_of_lis_fast(const int *nums, int n)
{
    if (nums == NULL || n <= 0) {
        return 0;
    }

    int *tails = malloc((size_t)n * sizeof *tails);

    if (tails == NULL) {
        return 0;
    }

    int len = 0;

    for (int i = 0; i < n; i++) {
        int x = nums[i];
        int lo = 0;
        int hi = len; /* 在 [0, len) 里找第一个 >= x 的下标 */

        while (lo < hi) {
            int mid = lo + (hi - lo) / 2;

            if (tails[mid] < x) {
                lo = mid + 1;
            } else {
                hi = mid;
            }
        }

        tails[lo] = x;
        if (lo == len) {
            len++; /* 追加到末尾，说明找到了更长的子序列 */
        }
    }

    free(tails);
    return len;
}

/* ================= 4. LC 72 编辑距离 ================= */

/*
 * dp[i][j] = word1 的前 i 个字符变成 word2 的前 j 个字符所需的最少操作数。
 *
 * 最后一个字符相等：不用操作，dp[i][j] = dp[i-1][j-1]；
 * 否则三种操作取最小再加 1：
 *   替换 dp[i-1][j-1]、删除 dp[i-1][j]、插入 dp[i][j-1]。
 * 初值：dp[0][j] = j（全插入）、dp[i][0] = i（全删除）。
 */
int min_distance(const char *word1, const char *word2)
{
    if (word1 == NULL) {
        word1 = "";
    }
    if (word2 == NULL) {
        word2 = "";
    }

    int m = (int)strlen(word1);
    int n = (int)strlen(word2);
    size_t cols = (size_t)n + 1;
    int *dp = malloc(((size_t)m + 1) * cols * sizeof *dp);

    if (dp == NULL) {
        return -1;
    }

    for (int j = 0; j <= n; j++) {
        dp[j] = j;
    }

    for (int i = 1; i <= m; i++) {
        dp[(size_t)i * cols] = i;
        for (int j = 1; j <= n; j++) {
            size_t row = (size_t)i * cols;
            size_t prev_row = (size_t)(i - 1) * cols;

            if (word1[i - 1] == word2[j - 1]) {
                dp[row + (size_t)j] = dp[prev_row + (size_t)(j - 1)];
            } else {
                int best = dp[prev_row + (size_t)(j - 1)]; /* 替换 */

                if (dp[prev_row + (size_t)j] < best) {
                    best = dp[prev_row + (size_t)j];       /* 删除 */
                }
                if (dp[row + (size_t)(j - 1)] < best) {
                    best = dp[row + (size_t)(j - 1)];      /* 插入 */
                }
                dp[row + (size_t)j] = best + 1;
            }
        }
    }

    int answer = dp[(size_t)m * cols + (size_t)n];

    free(dp);
    return answer;
}

/*
 * 滚动数组版：dp[i][*] 只依赖 dp[i-1][*] 和本行左边一格，所以两行就够。
 * 再让列数取 min(m, n)（必要时交换两个串），空间从 O(mn) 压到 O(min(m, n))。
 */
int min_distance_rolling(const char *word1, const char *word2)
{
    if (word1 == NULL) {
        word1 = "";
    }
    if (word2 == NULL) {
        word2 = "";
    }

    int m = (int)strlen(word1);
    int n = (int)strlen(word2);

    if (n > m) { /* 让较短的串当列，滚动数组只开 n + 1 个格子 */
        const char *tmp_s = word1;
        int tmp_i = m;

        word1 = word2;
        word2 = tmp_s;
        m = n;
        n = tmp_i;
    }

    size_t cols = (size_t)n + 1;
    int *prev = malloc(cols * sizeof *prev);
    int *cur = malloc(cols * sizeof *cur);

    if (prev == NULL || cur == NULL) {
        free(prev);
        free(cur);
        return -1;
    }

    for (int j = 0; j <= n; j++) {
        prev[j] = j;
    }

    for (int i = 1; i <= m; i++) {
        cur[0] = i;
        for (int j = 1; j <= n; j++) {
            if (word1[i - 1] == word2[j - 1]) {
                cur[j] = prev[j - 1];
            } else {
                int best = prev[j - 1];

                if (prev[j] < best) {
                    best = prev[j];
                }
                if (cur[j - 1] < best) {
                    best = cur[j - 1];
                }
                cur[j] = best + 1;
            }
        }

        int *swap = prev; /* 本行变成下一轮的"上一行" */
        prev = cur;
        cur = swap;
    }

    int answer = prev[n];

    free(prev);
    free(cur);
    return answer;
}

/* ================= 5. main：样例 + 边界 + 交叉验证 ================= */

int main(void)
{
    /* ---- LC 322 零钱兑换 ---- */
    {
        int coins[] = {1, 2, 5};

        CHECK_EQ_INT(coin_change(coins, (int)ARRAY_LEN(coins), 11), 3);
        CHECK_EQ_INT(coin_change(coins, (int)ARRAY_LEN(coins), 0), 0);   /* target 为 0 */
        CHECK_EQ_INT(coin_change(coins, (int)ARRAY_LEN(coins), 3), 2);   /* 1 + 2 */

        int two[] = {2};

        CHECK_EQ_INT(coin_change(two, (int)ARRAY_LEN(two), 3), -1);      /* 无法凑出 */
        CHECK_EQ_INT(coin_change(two, (int)ARRAY_LEN(two), 2), 1);
        CHECK_EQ_INT(coin_change(NULL, 0, 5), -1);                       /* 空数组 */
        CHECK_EQ_INT(coin_change(NULL, 0, 0), 0);                        /* 空数组 + 金额 0 */

        int three_five[] = {3, 5};

        CHECK_EQ_INT(coin_change(three_five, (int)ARRAY_LEN(three_five), 9), 3);
        CHECK_EQ_INT(coin_change(three_five, (int)ARRAY_LEN(three_five), 7), -1);

        int too_big[] = {5};

        CHECK_EQ_INT(coin_change(too_big, (int)ARRAY_LEN(too_big), 3), -1);

        /* 递推 vs 记忆化搜索：同一张表，两条路必须给同一个答案 */
        int cases[] = {0, 1, 2, 3, 4, 5, 7, 11, 17, 23, 40};

        for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
            CHECK_EQ_INT(coin_change(coins, (int)ARRAY_LEN(coins), cases[k]),
                         coin_change_memo(coins, (int)ARRAY_LEN(coins), cases[k]));
            CHECK_EQ_INT(coin_change(three_five, (int)ARRAY_LEN(three_five), cases[k]),
                         coin_change_memo(three_five, (int)ARRAY_LEN(three_five), cases[k]));
        }
    }

    /* ---- LC 416 分割等和子集 ---- */
    {
        int a[] = {1, 5, 11, 5};

        CHECK(can_partition(a, (int)ARRAY_LEN(a)) == true);

        int b[] = {1, 2, 3, 5};

        CHECK(can_partition(b, (int)ARRAY_LEN(b)) == false);

        int c[] = {2, 2};

        CHECK(can_partition(c, (int)ARRAY_LEN(c)) == true);

        int one[] = {1};

        CHECK(can_partition(one, (int)ARRAY_LEN(one)) == false); /* 总和奇数 */

        int single_even[] = {2};

        CHECK(can_partition(single_even, (int)ARRAY_LEN(single_even)) == false);

        int zeros[] = {0, 0};

        CHECK(can_partition(zeros, (int)ARRAY_LEN(zeros)) == true);  /* target 为 0 */
        CHECK(can_partition(NULL, 0) == true);                       /* 空数组 */

        int big[] = {100, 100, 100, 100, 100, 100, 100, 100};

        CHECK(can_partition(big, (int)ARRAY_LEN(big)) == true);
        CHECK(can_partition(b, 2) == false); /* 只取前 2 个：1 + 2 = 3，总和 3 是奇数 */
    }

    /* ---- LC 300 最长递增子序列 ---- */
    {
        int a[] = {10, 9, 2, 5, 3, 7, 101, 18};

        CHECK_EQ_INT(length_of_lis(a, (int)ARRAY_LEN(a)), 4);
        CHECK_EQ_INT(length_of_lis_fast(a, (int)ARRAY_LEN(a)), 4);

        int same[] = {7, 7, 7, 7};

        CHECK_EQ_INT(length_of_lis(same, (int)ARRAY_LEN(same)), 1);      /* 严格递增 */
        CHECK_EQ_INT(length_of_lis_fast(same, (int)ARRAY_LEN(same)), 1);

        int sorted[] = {1, 2, 3, 4};

        CHECK_EQ_INT(length_of_lis(sorted, (int)ARRAY_LEN(sorted)), 4);
        CHECK_EQ_INT(length_of_lis_fast(sorted, (int)ARRAY_LEN(sorted)), 4);

        int reverse[] = {4, 3, 2, 1};

        CHECK_EQ_INT(length_of_lis(reverse, (int)ARRAY_LEN(reverse)), 1);
        CHECK_EQ_INT(length_of_lis_fast(reverse, (int)ARRAY_LEN(reverse)), 1);

        int one[] = {42};

        CHECK_EQ_INT(length_of_lis(one, (int)ARRAY_LEN(one)), 1);       /* 单元素 */
        CHECK_EQ_INT(length_of_lis_fast(one, (int)ARRAY_LEN(one)), 1);

        CHECK_EQ_INT(length_of_lis(NULL, 0), 0);                        /* 空数组 */
        CHECK_EQ_INT(length_of_lis_fast(NULL, 0), 0);

        /* 随机交叉验证：O(n^2) 是对的，用它检验 O(n log n) */
        for (int round = 0; round < 200; round++) {
            int n = rand_int(1, 32);
            int buf[32];

            for (int i = 0; i < n; i++) {
                buf[i] = rand_int(-20, 20);
            }
            CHECK_EQ_INT(length_of_lis_fast(buf, n), length_of_lis(buf, n));
        }
    }

    /* ---- LC 72 编辑距离 ---- */
    {
        CHECK_EQ_INT(min_distance("horse", "ros"), 3);
        CHECK_EQ_INT(min_distance_rolling("horse", "ros"), 3);

        CHECK_EQ_INT(min_distance("intention", "execution"), 5);
        CHECK_EQ_INT(min_distance_rolling("intention", "execution"), 5);

        CHECK_EQ_INT(min_distance("", ""), 0);                          /* 两串都空 */
        CHECK_EQ_INT(min_distance_rolling("", ""), 0);

        CHECK_EQ_INT(min_distance("abc", "abc"), 0);                     /* 两串相同 */
        CHECK_EQ_INT(min_distance_rolling("abc", "abc"), 0);

        CHECK_EQ_INT(min_distance("", "abc"), 3);                        /* 一空 */
        CHECK_EQ_INT(min_distance_rolling("", "abc"), 3);

        CHECK_EQ_INT(min_distance("abc", ""), 3);                        /* 另一侧空 */
        CHECK_EQ_INT(min_distance_rolling("abc", ""), 3);

        CHECK_EQ_INT(min_distance(NULL, "xy"), 2);
        CHECK_EQ_INT(min_distance_rolling(NULL, "xy"), 2);

        CHECK_EQ_INT(min_distance("a", "b"), 1);                         /* 单字符替换 */
        CHECK_EQ_INT(min_distance_rolling("a", "b"), 1);

        CHECK_EQ_INT(min_distance("kitten", "sitting"), 3);
        CHECK_EQ_INT(min_distance_rolling("kitten", "sitting"), 3);

        /* 随机交叉验证：二维版是对的，用它检验滚动版 */
        for (int round = 0; round < 200; round++) {
            char s[16];
            char t[16];
            int m = rand_int(0, 12);
            int n = rand_int(0, 12);

            for (int i = 0; i < m; i++) {
                s[i] = (char)('a' + rand_int(0, 2));
            }
            s[m] = '\0';
            for (int i = 0; i < n; i++) {
                t[i] = (char)('a' + rand_int(0, 2));
            }
            t[n] = '\0';

            CHECK_EQ_INT(min_distance_rolling(s, t), min_distance(s, t));
        }
    }

    puts("ch10 ok");
    return 0;
}
