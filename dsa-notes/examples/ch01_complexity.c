/*
 * ch01_complexity.c —— 复杂度与 C 实现约定的可跑样例。
 *
 * 本章要建立的肌肉记忆：
 *   1. 先想清楚"n 是什么、循环体跑多少次"，再动手写代码；
 *   2. 边界值（0、1、INT_MIN、类型上限）在写完主逻辑的同一分钟就测掉；
 *   3. 所有溢出都靠"先扩宽类型再运算"避免，而不是靠祈祷。
 *
 * 编译运行：make ch01_complexity && ./ch01_complexity
 */
#include "ds.h"

/* ---------- 1. 原地反转：O(n) 时间 / O(1) 空间（LeetCode 344） ---------- */

void reverse_string(char *s, int n)
{
    for (int i = 0, j = n - 1; i < j; i++, j--) {
        char t = s[i];
        s[i] = s[j];
        s[j] = t;
    }
    /* n <= 1 时 i < j 立刻为假，循环体一次都不执行 —— 空串与单元素天然安全 */
}

/* ---------- 2. 斐波那契：迭代版 O(n)，只用两个变量 ---------- */

long long fib_iter(int n)
{
    long long a = 0; /* F(0) */
    long long b = 1; /* F(1) */
    for (int i = 0; i < n; i++) {
        long long c = a + b;
        a = b;
        b = c;
    }
    return a;
}

/* ---------- 3. 斐波那契：fast doubling，O(log n) ---------- */

/*
 * 恒等式（k >= 0）：
 *   F(2k)   = F(k) * (2 * F(k+1) - F(k))
 *   F(2k+1) = F(k)^2 + F(k+1)^2
 * 一次递归只算一半规模，所以总乘法次数是 O(log n)。
 */
static void fib_pair(int n, long long *out_f, long long *out_f1)
{
    if (n == 0) {
        *out_f = 0;
        *out_f1 = 1;
        return;
    }

    long long a, b;
    fib_pair(n >> 1, &a, &b);      /* a = F(k), b = F(k+1), k = n / 2 */
    long long c = a * (2 * b - a); /* c = F(2k)   */
    long long d = a * a + b * b;   /* d = F(2k+1) */
    if (n & 1) {
        *out_f = d;
        *out_f1 = c + d;
    } else {
        *out_f = c;
        *out_f1 = d;
    }
}

long long fib_fast(int n)
{
    long long f, f1;
    fib_pair(n, &f, &f1);
    return f;
}

/* ---------- 4. 快速幂：n 为负时先取倒数（LeetCode 50） ---------- */

double my_pow(double x, int n)
{
    /*
     * 关键：不能用 int 存 -n。n == INT_MIN 时 -n 溢出（UB），
     * 必须先把指数扩宽到 long long 再取负。
     */
    long long e = n;
    if (e < 0) {
        x = 1.0 / x;
        e = -e; /* 现在 e 最多 2147483648，long long 装得下 */
    }

    double r = 1.0;
    while (e > 0) {
        if (e & 1) {
            r *= x;
        }
        x *= x;
        e >>= 1;
    }
    return r;
}

/* ---------- 5. 测试 ---------- */

/* 自己写浮点比较，避免为 fabs 去链接 libm */
static double ds_abs(double v)
{
    return v < 0 ? -v : v;
}

static int ds_near(double a, double b)
{
    double diff = ds_abs(a - b);
    double scale = ds_abs(a) > ds_abs(b) ? ds_abs(a) : ds_abs(b);
    return diff <= 1e-9 * (scale > 1.0 ? scale : 1.0);
}

int main(void)
{
    /* --- 344：样例 + 空串 + 单元素 + 偶数长度 --- */
    char s1[] = "hello";
    reverse_string(s1, 5);
    CHECK_EQ_STR(s1, "olleh");

    char s2[] = "";
    reverse_string(s2, 0);
    CHECK_EQ_STR(s2, "");

    char s3[] = "a";
    reverse_string(s3, 1);
    CHECK_EQ_STR(s3, "a");

    char s4[] = "ab";
    reverse_string(s4, 2);
    CHECK_EQ_STR(s4, "ba");

    char s5[] = "A man, a plan, a canal: Panama";
    reverse_string(s5, (int)strlen(s5));
    CHECK_EQ_STR(s5, "amanaP :lanac a ,nalp a ,nam A");

    /* 反转两次回到原串：性质测试比逐例断言更容易抓住 off-by-one */
    char s6[] = "abcdefg";
    reverse_string(s6, 7);
    reverse_string(s6, 7);
    CHECK_EQ_STR(s6, "abcdefg");

    /* --- 509：三种写法的结果必须一致 --- */
    const int ns[] = {0, 1, 2, 3, 10, 20, 45};
    const long long want[] = {0, 1, 1, 2, 55, 6765, 1134903170LL};
    for (size_t i = 0; i < ARRAY_LEN(ns); i++) {
        CHECK_EQ_INT(fib_iter(ns[i]), want[i]);
        CHECK_EQ_INT(fib_fast(ns[i]), want[i]);
    }
    /* 朴素递归版 fib(n) 在 n = 45 时要算约 2^45 次，这里只作对照，不真跑 */

    /* F(90) = 2880067194370816120 < LLONG_MAX，是 long long 的最后一块安全区 */
    CHECK(fib_fast(90) == 2880067194370816120LL);
    CHECK(fib_iter(90) == 2880067194370816120LL);
    CHECK(fib_fast(90) > 0); /* 若溢出成负数，这条会先炸 */

    /* --- 50：正整数、负指数、0 次、底数为 1、INT_MIN --- */
    CHECK(ds_near(my_pow(2.0, 10), 1024.0));
    CHECK(ds_near(my_pow(2.0, -2), 0.25));
    CHECK(ds_near(my_pow(2.0, 0), 1.0));
    CHECK(ds_near(my_pow(1.0, INT_MIN), 1.0));
    CHECK(ds_near(my_pow(-2.0, 3), -8.0));
    CHECK(ds_near(my_pow(-2.0, -3), -0.125));
    CHECK(ds_near(my_pow(0.5, 3), 0.125));
    CHECK(ds_near(my_pow(2.0, INT_MIN), 0.0)); /* 2^-2^31 下溢为 0，不是错误 */

    puts("ch01 ok");
    return 0;
}
