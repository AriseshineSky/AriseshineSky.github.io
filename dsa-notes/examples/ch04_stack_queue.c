/*
 * ch04_stack_queue.c —— 栈与队列的可跑样例。
 *
 * 本章要建立的肌肉记忆：
 *   1. 顺序栈只有一个"可写位置"top：压栈写 data[top++]、弹栈读 data[--top]，
 *      所有"空/满"判断都能从 top 一个变量推出来；
 *   2. 两个栈能拼出队列：in 只进、out 只出，out 空了才整批倒，
 *      每个元素至多被搬一次，于是 pop 的均摊代价是 O(1)；
 *   3. 循环队列用 (head + len) % cap 求尾，用 len 区分"满"和"空"，
 *      不必浪费一个格子；
 *   4. 单调栈的栈内下标对应的高度单调递增，"弹出时结算"：
 *      某根柱子被弹出，意味着它第一次遇到了比自己矮的右边界；
 *   5. 单调队列存的是下标而不是值，队头过期要靠下标判断，靠值判断会错。
 *
 * 编译运行：make ch04_stack_queue && ./ch04_stack_queue
 */
#include "ds.h"

/* ================= 1. int 顺序栈：top 是"下一个可写位置" ================= */

typedef struct {
    int *data;
    int top; /* 元素个数，同时是下一个可写位置的下标；空栈 top == 0 */
    int cap;
} IntStack;

static void stack_init(IntStack *s)
{
    s->data = NULL;
    s->top = 0;
    s->cap = 0;
}

static void stack_destroy(IntStack *s)
{
    free(s->data);
    s->data = NULL;
    s->top = 0;
    s->cap = 0;
}

static bool stack_empty(const IntStack *s)
{
    return s->top == 0;
}

static int stack_size(const IntStack *s)
{
    return s->top;
}

/* 保证栈里还能再放 need 个元素；容量按 2 倍增长。 */
static void stack_reserve(IntStack *s, int need)
{
    if (s->cap - s->top >= need) {
        return;
    }
    int cap = (s->cap > 0) ? s->cap : 4;
    while (cap - s->top < need) {
        cap *= 2;
    }
    int *p = realloc(s->data, (size_t)cap * sizeof *p);
    CHECK(p != NULL);
    s->data = p;
    s->cap = cap;
}

static void stack_push(IntStack *s, int v)
{
    stack_reserve(s, 1);
    s->data[s->top] = v; /* 先写再挪 top */
    s->top++;
}

/* 契约：调用者保证栈非空。 */
static int stack_pop(IntStack *s)
{
    CHECK(s->top > 0);
    s->top--; /* 先挪 top，读到的才是栈顶 */
    return s->data[s->top];
}

/* 契约：调用者保证栈非空。 */
static int stack_peek(const IntStack *s)
{
    CHECK(s->top > 0);
    return s->data[s->top - 1];
}

/* ================= 2. 字符栈：LC 20 有效的括号 ================= */

typedef struct {
    char *data;
    int top;
    int cap;
} CharStack;

static void cstack_init(CharStack *s, int cap)
{
    s->data = malloc((size_t)cap * sizeof *s->data);
    CHECK(s->data != NULL);
    s->top = 0;
    s->cap = cap;
}

static void cstack_destroy(CharStack *s)
{
    free(s->data);
    s->data = NULL;
    s->top = 0;
    s->cap = 0;
}

static void cstack_push(CharStack *s, char c)
{
    CHECK(s->top < s->cap); /* 容量取串长，最多压入 n 个字符 */
    s->data[s->top] = c;
    s->top++;
}

static char cstack_pop(CharStack *s)
{
    CHECK(s->top > 0);
    s->top--;
    return s->data[s->top];
}

/* 左右括号是否配对。 */
static bool bracket_match(char open, char close)
{
    return (open == '(' && close == ')') || (open == '[' && close == ']') ||
           (open == '{' && close == '}');
}

/*
 * LC 20：合法括号串 —— 左括号入栈，右括号必须与栈顶配对。
 * 不变式：扫到第 i 个字符时，栈里恰好是"尚未闭合的左括号"，自底向上按出现顺序排列。
 */
bool is_valid_brackets(const char *s)
{
    int n = (int)strlen(s);
    if (n % 2 != 0) {
        return false; /* 合法括号串长度必为偶数，省掉一次完整扫描 */
    }

    CharStack st;
    cstack_init(&st, n + 1);

    bool ok = true;
    for (int i = 0; i < n; i++) {
        char c = s[i];
        if (c == '(' || c == '[' || c == '{') {
            cstack_push(&st, c);
        } else {
            if (st.top == 0) { /* 右括号比左括号多 */
                ok = false;
                break;
            }
            if (!bracket_match(cstack_pop(&st), c)) {
                ok = false;
                break;
            }
        }
    }
    if (ok && st.top != 0) { /* 左括号比右括号多 */
        ok = false;
    }

    cstack_destroy(&st);
    return ok;
}

/* ================= 3. MinStack：辅助栈存"到当前为止的最小值" ================= */

typedef struct {
    int *data;
    int *mins; /* mins[i] == min(data[0..i])，与 data 同增同减 */
    int top;
    int cap;
} MinStack;

static void minstack_init(MinStack *s)
{
    s->data = NULL;
    s->mins = NULL;
    s->top = 0;
    s->cap = 0;
}

static void minstack_destroy(MinStack *s)
{
    free(s->data);
    free(s->mins);
    s->data = NULL;
    s->mins = NULL;
    s->top = 0;
    s->cap = 0;
}

static void minstack_reserve(MinStack *s, int need)
{
    if (s->cap - s->top >= need) {
        return;
    }
    int cap = (s->cap > 0) ? s->cap : 4;
    while (cap - s->top < need) {
        cap *= 2;
    }
    int *d = realloc(s->data, (size_t)cap * sizeof *d);
    CHECK(d != NULL);
    s->data = d;
    int *m = realloc(s->mins, (size_t)cap * sizeof *m);
    CHECK(m != NULL);
    s->mins = m;
    s->cap = cap;
}

static void minstack_push(MinStack *s, int v)
{
    minstack_reserve(s, 1);
    s->data[s->top] = v;
    /* 第 i 层的最小值 = min(本层值, 第 i-1 层的最小值) */
    s->mins[s->top] = (s->top == 0 || v < s->mins[s->top - 1]) ? v : s->mins[s->top - 1];
    s->top++;
}

static void minstack_pop(MinStack *s)
{
    CHECK(s->top > 0);
    s->top--; /* mins[top] 一起丢，上一层的最小值自动"恢复" */
}

static int minstack_top(const MinStack *s)
{
    CHECK(s->top > 0);
    return s->data[s->top - 1];
}

static int minstack_get_min(const MinStack *s)
{
    CHECK(s->top > 0);
    return s->mins[s->top - 1];
}

/* ================= 4. MyQueue：双栈拼队列 ================= */

typedef struct {
    IntStack in;  /* 只负责压入 */
    IntStack out; /* 只负责弹出；队头永远是 out 的栈顶 */
} MyQueue;

static void myqueue_init(MyQueue *q)
{
    stack_init(&q->in);
    stack_init(&q->out);
}

static void myqueue_destroy(MyQueue *q)
{
    stack_destroy(&q->in);
    stack_destroy(&q->out);
}

static void myqueue_push(MyQueue *q, int v)
{
    stack_push(&q->in, v);
}

/* 把 in 整批倒进 out（倒完顺序正好反过来），仅在 out 空时调用。 */
static void myqueue_shift(MyQueue *q)
{
    if (!stack_empty(&q->out)) {
        return;
    }
    while (!stack_empty(&q->in)) {
        stack_push(&q->out, stack_pop(&q->in));
    }
}

static int myqueue_pop(MyQueue *q)
{
    myqueue_shift(q);
    return stack_pop(&q->out);
}

static int myqueue_peek(MyQueue *q)
{
    myqueue_shift(q);
    return stack_peek(&q->out);
}

static bool myqueue_empty(const MyQueue *q)
{
    return stack_empty(&q->in) && stack_empty(&q->out);
}

/* ================= 5. 单调队列：LC 239 滑动窗口最大值 ================= */

/*
 * dq 里存的是下标 head <= i1 < i2 < ... < tail-1，满足：
 *   (a) 全部落在当前窗口内；
 *   (b) 对应的值严格递减，于是队头永远是窗口最大值。
 * 同一时刻不会存在"值更大但更靠左"的元素——它会被后来的更大值挤掉。
 *
 * 返回结果个数；out 至少需要 (n - k + 1) 个位置。
 * n <= 0、k <= 0 或 k > n 时返回 0。
 */
int max_sliding_window(int *a, int n, int k, int *out)
{
    if (n <= 0 || k <= 0 || k > n) {
        return 0;
    }

    int *dq = malloc((size_t)n * sizeof *dq);
    CHECK(dq != NULL);

    int head = 0; /* 队头下标 */
    int tail = 0; /* 队尾后一位：有效区间是 [head, tail) */
    int m = 0;    /* 已写入 out 的个数 */

    for (int i = 0; i < n; i++) {
        /* 1. 队头过期：它的下标已经滑出窗口左边界 i - k + 1 */
        if (head < tail && dq[head] <= i - k) {
            head++;
        }
        /* 2. 队尾更小的都不可能再当最大值（右边更靠后且更大），弹掉 */
        while (head < tail && a[dq[tail - 1]] <= a[i]) {
            tail--;
        }
        /* 3. 当前下标入队 */
        dq[tail] = i;
        tail++;
        /* 4. 窗口凑满 k 个，队头就是答案 */
        if (i >= k - 1) {
            out[m] = a[dq[head]];
            m++;
        }
    }

    free(dq);
    return m;
}

/* ================= 6. 单调栈：LC 84 柱状图中最大的矩形 ================= */

/*
 * 栈底先压 -1 当"最左边界哨兵"，末尾补一个高度 0 的哨兵逼所有柱子出栈。
 * 不变式：栈里存下标，且对应高度单调递增；
 *   栈顶柱子 h 的左边界是它下面那个下标 left，右边界是当前 i，
 *   因为夹在 left 与 h 之间的柱子都比 h 高。于是宽度 = i - left - 1。
 * 结算时机：柱子被弹出时结算 —— 那是它第一次遇到右侧比它矮的柱子。
 */
int largest_rectangle_area(int *h, int n)
{
    if (n <= 0) {
        return 0;
    }

    int *hs = malloc((size_t)(n + 1) * sizeof *hs); /* 末尾补 0 的副本 */
    CHECK(hs != NULL);
    for (int i = 0; i < n; i++) {
        hs[i] = h[i];
    }
    hs[n] = 0; /* 右边界哨兵：保证最后所有柱子都能被弹出结算 */

    int *stk = malloc((size_t)(n + 2) * sizeof *stk);
    CHECK(stk != NULL);

    int sp = 0;
    stk[sp] = -1; /* 左边界哨兵：下标 -1 表示"左边没有更矮的柱子" */
    sp++;

    long long best = 0;
    for (int i = 0; i <= n; i++) {
        while (sp > 1 && hs[stk[sp - 1]] >= hs[i]) {
            sp--;
            int height = hs[stk[sp]]; /* 被结算的柱子 */
            int left = stk[sp - 1];   /* 它左边第一个比它矮的下标 */
            long long area = (long long)height * (i - left - 1);
            if (area > best) {
                best = area;
            }
        }
        stk[sp] = i;
        sp++;
    }

    free(stk);
    free(hs);
    return (int)best;
}

/* ================= 测试 ================= */

static void test_stack(void)
{
    IntStack s;
    stack_init(&s);

    CHECK(stack_empty(&s));
    CHECK_EQ_INT(stack_size(&s), 0);
    CHECK_EQ_INT(s.cap, 0); /* 空栈不分配 */

    stack_push(&s, 42);
    CHECK(!stack_empty(&s));
    CHECK_EQ_INT(stack_peek(&s), 42);
    CHECK_EQ_INT(stack_pop(&s), 42);
    CHECK(stack_empty(&s));

    /* 后进先出：压 1..5，弹出顺序必须是 5,4,3,2,1 */
    for (int i = 1; i <= 5; i++) {
        stack_push(&s, i);
    }
    CHECK_EQ_INT(stack_size(&s), 5);
    for (int i = 5; i >= 1; i--) {
        CHECK_EQ_INT(stack_peek(&s), i);
        CHECK_EQ_INT(stack_pop(&s), i);
    }
    CHECK(stack_empty(&s));

    /* 扩容：1000 次压入跨过多个 2 倍增长边界 */
    for (int i = 0; i < 1000; i++) {
        stack_push(&s, i);
    }
    CHECK_EQ_INT(stack_size(&s), 1000);
    CHECK(s.cap >= 1000);
    for (int i = 999; i >= 0; i--) {
        CHECK_EQ_INT(stack_pop(&s), i);
    }
    CHECK(stack_empty(&s));

    /* 弹空后再压：扩容过的缓冲区要能复用 */
    stack_push(&s, -7);
    CHECK_EQ_INT(stack_pop(&s), -7);
    CHECK(stack_empty(&s));

    stack_destroy(&s);
}

static void test_brackets(void)
{
    /* 空串、单字符 */
    CHECK(is_valid_brackets(""));
    CHECK(!is_valid_brackets("("));
    CHECK(!is_valid_brackets(")"));
    CHECK(!is_valid_brackets("["));

    /* LC 20 样例 */
    CHECK(is_valid_brackets("()"));
    CHECK(is_valid_brackets("()[]{}"));
    CHECK(!is_valid_brackets("(]"));
    CHECK(!is_valid_brackets("([)]"));
    CHECK(is_valid_brackets("{[]}"));

    /* 嵌套与相邻 */
    CHECK(is_valid_brackets("(([]))"));
    CHECK(is_valid_brackets("{[()()]}"));
    CHECK(!is_valid_brackets("(("));
    CHECK(!is_valid_brackets("))"));
    CHECK(!is_valid_brackets(")("));
    CHECK(!is_valid_brackets("({[})]"));

    /* 深嵌套：栈必须能涨到 n 深 */
    char deep[201];
    for (int i = 0; i < 100; i++) {
        deep[i] = '(';
        deep[199 - i] = ')';
    }
    deep[200] = '\0';
    CHECK(is_valid_brackets(deep));
    deep[199] = ']';
    CHECK(!is_valid_brackets(deep));
}

static void test_min_stack(void)
{
    MinStack s;
    minstack_init(&s);

    /* LC 155 样例 */
    minstack_push(&s, -2);
    minstack_push(&s, 0);
    minstack_push(&s, -3);
    CHECK_EQ_INT(minstack_get_min(&s), -3);
    minstack_pop(&s);
    CHECK_EQ_INT(minstack_top(&s), 0);
    CHECK_EQ_INT(minstack_get_min(&s), -2);

    minstack_push(&s, -1);
    CHECK_EQ_INT(minstack_get_min(&s), -2); /* 新值不是更小，最小值不变 */
    minstack_pop(&s);
    minstack_pop(&s);
    CHECK_EQ_INT(minstack_top(&s), -2);
    CHECK_EQ_INT(minstack_get_min(&s), -2); /* 只剩一个元素 */
    minstack_pop(&s);

    /* 单调递减压入：每层最小值都在变 */
    for (int i = 10; i >= 1; i--) {
        minstack_push(&s, i);
    }
    CHECK_EQ_INT(minstack_get_min(&s), 1);
    for (int i = 1; i <= 10; i++) { /* 逐层弹出，最小值应当"退回"到 i */
        CHECK_EQ_INT(minstack_get_min(&s), i);
        CHECK_EQ_INT(minstack_top(&s), i);
        minstack_pop(&s);
    }

    /* 相等值：1,1 弹掉一个后最小值仍是 1 */
    minstack_push(&s, 1);
    minstack_push(&s, 1);
    minstack_pop(&s);
    CHECK_EQ_INT(minstack_get_min(&s), 1);
    minstack_pop(&s);

    minstack_destroy(&s);
}

static void test_queue(void)
{
    MyQueue q;
    myqueue_init(&q);

    CHECK(myqueue_empty(&q));

    /* LC 232 样例 */
    myqueue_push(&q, 1);
    myqueue_push(&q, 2);
    CHECK_EQ_INT(myqueue_peek(&q), 1);
    CHECK_EQ_INT(myqueue_pop(&q), 1);
    CHECK(!myqueue_empty(&q));
    CHECK_EQ_INT(myqueue_pop(&q), 2);
    CHECK(myqueue_empty(&q));

    /* 先进先出：压 1..5，弹 2 个，再压 6，剩下顺序必须是 3,4,5,6 */
    for (int i = 1; i <= 5; i++) {
        myqueue_push(&q, i);
    }
    CHECK_EQ_INT(myqueue_pop(&q), 1);
    CHECK_EQ_INT(myqueue_pop(&q), 2);
    myqueue_push(&q, 6);
    CHECK_EQ_INT(myqueue_peek(&q), 3);
    CHECK_EQ_INT(myqueue_pop(&q), 3);
    CHECK_EQ_INT(myqueue_pop(&q), 4);
    CHECK_EQ_INT(myqueue_pop(&q), 5);
    CHECK_EQ_INT(myqueue_pop(&q), 6);
    CHECK(myqueue_empty(&q));

    /* 反复交错：每次 peek 都不该破坏顺序 */
    for (int round = 0; round < 3; round++) {
        for (int i = 0; i < 4; i++) {
            myqueue_push(&q, round * 10 + i);
        }
        for (int i = 0; i < 4; i++) {
            CHECK_EQ_INT(myqueue_peek(&q), round * 10 + i);
            CHECK_EQ_INT(myqueue_pop(&q), round * 10 + i);
        }
    }
    CHECK(myqueue_empty(&q));

    myqueue_destroy(&q);
}

static void test_window(void)
{
    int out[16];

    /* LC 239 样例 */
    int a[] = {1, 3, -1, -3, 5, 3, 6, 7};
    int n = (int)ARRAY_LEN(a);
    int m = max_sliding_window(a, n, 3, out);
    CHECK_EQ_INT(m, 6);
    int want[] = {3, 3, 5, 5, 6, 7};
    for (int i = 0; i < m; i++) {
        CHECK_EQ_INT(out[i], want[i]);
    }

    /* k == 1：每个元素自成一窗 */
    m = max_sliding_window(a, n, 1, out);
    CHECK_EQ_INT(m, n);
    for (int i = 0; i < n; i++) {
        CHECK_EQ_INT(out[i], a[i]);
    }

    /* k == n：整段只有一个窗口 */
    m = max_sliding_window(a, n, n, out);
    CHECK_EQ_INT(m, 1);
    CHECK_EQ_INT(out[0], 7);

    /* 全部相等 */
    int same[] = {4, 4, 4, 4};
    m = max_sliding_window(same, 4, 2, out);
    CHECK_EQ_INT(m, 3);
    for (int i = 0; i < m; i++) {
        CHECK_EQ_INT(out[i], 4);
    }

    /* 递减：队头每次都要过期，检验下标过期判断 */
    int desc[] = {5, 4, 3, 2, 1};
    m = max_sliding_window(desc, 5, 2, out);
    CHECK_EQ_INT(m, 4);
    int want_desc[] = {5, 4, 3, 2};
    for (int i = 0; i < m; i++) {
        CHECK_EQ_INT(out[i], want_desc[i]);
    }

    /* 递增：每来一个新值就把队尾全弹掉 */
    int asc[] = {-9, -8, -7};
    m = max_sliding_window(asc, 3, 2, out);
    CHECK_EQ_INT(m, 2);
    CHECK_EQ_INT(out[0], -8);
    CHECK_EQ_INT(out[1], -7);

    /* 非法参数 */
    CHECK_EQ_INT(max_sliding_window(a, n, 0, out), 0);
    CHECK_EQ_INT(max_sliding_window(a, n, n + 1, out), 0);
    CHECK_EQ_INT(max_sliding_window(a, 0, 1, out), 0);
}

static void test_rectangle(void)
{
    /* LC 84 样例 */
    int a[] = {2, 1, 5, 6, 2, 3};
    CHECK_EQ_INT(largest_rectangle_area(a, 6), 10);

    int b[] = {2, 4};
    CHECK_EQ_INT(largest_rectangle_area(b, 2), 4);

    int one[] = {7};
    CHECK_EQ_INT(largest_rectangle_area(one, 1), 7);

    /* 零高度：不能形成面积 */
    int zero[] = {0};
    CHECK_EQ_INT(largest_rectangle_area(zero, 1), 0);

    /* 全部相等：整个宽度 * 高度 */
    int same[] = {5, 5, 5, 5};
    CHECK_EQ_INT(largest_rectangle_area(same, 4), 20);

    int two[] = {1, 1};
    CHECK_EQ_INT(largest_rectangle_area(two, 2), 2);

    /* 递增与递减都取中间那段 3 * 3 = 9 */
    int asc[] = {1, 2, 3, 4, 5};
    CHECK_EQ_INT(largest_rectangle_area(asc, 5), 9);
    int desc[] = {5, 4, 3, 2, 1};
    CHECK_EQ_INT(largest_rectangle_area(desc, 5), 9);

    /* 空数组 */
    int empty[] = {0};
    CHECK_EQ_INT(largest_rectangle_area(empty, 0), 0);

    /* 大高度：面积用 long long 算，不能溢出 int */
    int tall[] = {100000, 100000};
    CHECK_EQ_INT(largest_rectangle_area(tall, 2), 200000);
}

int main(void)
{
    test_stack();
    test_brackets();
    test_min_stack();
    test_queue();
    test_window();
    test_rectangle();

    puts("ch04 ok");
    return 0;
}
