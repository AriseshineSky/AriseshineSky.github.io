/*
 * ch06_tree.c —— 二叉树的四种基本走法 + 两个性质判定。
 *
 * 本章要建立的肌肉记忆：
 *   1. 二叉树只有两个指针 left/right，"链式存储"意味着每个结点独立
 *      malloc：访问子结点是一次随机访存，没有数组的缓存局部性；
 *   2. 递归三序（前/中/后）差别只在"访问根"放在两次递归的哪一边，
 *      写递归时先写清"这个函数返回什么、对谁负责"，再写循环体；
 *   3. 迭代中序 = 用显式栈替换调用栈，核心动作是"一路压左"：
 *      栈里躺着的正是"还没访问、但左子树已经处理完"的结点；
 *   4. 层序用数组当队列（head/tail 双指针），每轮先记下 tail - head
 *      再固定处理这么多个，就自然分好了层；
 *   5. BST 的定义是全序约束而非父子约束，所以验证必须带上下界
 *      （long long，否则 INT_MIN 会撞上初值）；中序单调是等价的另一条路；
 *   6. 高度用后序算（要等左右都算完），直径 = 左右高度之和的最大值，
 *      数的是"边数"而不是"结点数"，单结点直径是 0。
 *
 * 编译运行：make ch06_tree && ./ch06_tree
 */
#include "ds.h"

/* 层序数组里用 -1 表示"这个位置没有结点"（LeetCode 的 null）。 */
#define NIL (-1)

/* ================= 1. 链式存储与建树/释放辅助 ================= */

struct TreeNode {
    int val;
    struct TreeNode *left;
    struct TreeNode *right;
};

static struct TreeNode *node_new(int val)
{
    struct TreeNode *n = malloc(sizeof *n);

    CHECK(n != NULL);
    n->val = val;
    n->left = NULL;
    n->right = NULL;
    return n;
}

/*
 * 按 LeetCode 的层序序列建树：vals[0] 是根，之后每个非 NIL 的槽位
 * 依次补到"当前还没被补满"的结点的左、右孩子上。
 * 队列容量取 n 就够：每个入队的结点都消耗一个数组元素。
 */
static struct TreeNode *tree_build(const int *vals, int n)
{
    if (n <= 0 || vals[0] == NIL) {
        return NULL;
    }

    struct TreeNode **queue = malloc((size_t)n * sizeof *queue);
    CHECK(queue != NULL);

    struct TreeNode *root = node_new(vals[0]);
    int head = 0;
    int tail = 0;
    queue[tail++] = root;

    for (int i = 1; i < n && head < tail;) {
        struct TreeNode *cur = queue[head++];

        if (i < n) {
            if (vals[i] != NIL) {
                cur->left = node_new(vals[i]);
                queue[tail++] = cur->left;
            }
            i++;
        }
        if (i < n) {
            if (vals[i] != NIL) {
                cur->right = node_new(vals[i]);
                queue[tail++] = cur->right;
            }
            i++;
        }
    }

    free(queue);
    return root;
}

/* 后序释放：先放孩子再放自己，顺序反了就是 use-after-free。 */
static void tree_free(struct TreeNode *root)
{
    if (root == NULL) {
        return;
    }
    tree_free(root->left);
    tree_free(root->right);
    free(root);
}

static int tree_size(const struct TreeNode *root)
{
    if (root == NULL) {
        return 0;
    }
    return 1 + tree_size(root->left) + tree_size(root->right);
}

/* ================= 2. 中序遍历的迭代版（LC 94） ================= */

/*
 * 思路：模拟递归。递归版是
 *     if (node) { inorder(node->left); visit(node); inorder(node->right); }
 * 所以"一路向左"时经过的每个结点都还没访问、必须记住——这就是栈。
 * 弹栈那一刻，该结点的左子树已经走完，于是可以访问；然后转右子树。
 *
 * 返回的数组由调用方 free；空树时 returnSize = 0 且返回 NULL。
 */
int *inorder_traversal(struct TreeNode *root, int *returnSize)
{
    *returnSize = 0;

    int stack_cap = 16;
    int top = 0;
    struct TreeNode **stack = malloc((size_t)stack_cap * sizeof *stack);
    CHECK(stack != NULL);

    int out_cap = 16;
    int *out = malloc((size_t)out_cap * sizeof *out);
    CHECK(out != NULL);

    struct TreeNode *cur = root;
    while (cur != NULL || top > 0) {
        while (cur != NULL) { /* 一路压左，直到撞上 NULL */
            if (top == stack_cap) {
                stack_cap *= 2;
                struct TreeNode **grown =
                    realloc(stack, (size_t)stack_cap * sizeof *stack);
                CHECK(grown != NULL);
                stack = grown;
            }
            stack[top++] = cur;
            cur = cur->left;
        }
        cur = stack[--top]; /* 弹出 = 左子树处理完了，现在访问根 */
        if (*returnSize == out_cap) {
            out_cap *= 2;
            int *grown = realloc(out, (size_t)out_cap * sizeof *out);
            CHECK(grown != NULL);
            out = grown;
        }
        out[(*returnSize)++] = cur->val;
        cur = cur->right; /* 转向右子树，重复同一套流程 */
    }

    free(stack);
    if (*returnSize == 0) {
        free(out);
        return NULL;
    }
    return out;
}

/* ================= 3. 层序遍历（LC 102） ================= */

/*
 * 数组当队列：head 出、tail 入。外层每轮先算 level_size = tail - head，
 * 再固定处理这么多个结点——本轮新入队的孩子落在 [tail, ...)，不会被
 * 本轮吃掉，于是天然按层切分。
 *
 * 返回 int** 的每一行是独立 malloc 的，*returnColumnSizes 给出每行长度，
 * 两者都由调用方释放；空树返回 NULL / 0。
 */
int **level_order(struct TreeNode *root, int *returnSize, int **returnColumnSizes)
{
    *returnSize = 0;
    *returnColumnSizes = NULL;
    if (root == NULL) {
        return NULL;
    }

    int q_cap = 16;
    int head = 0;
    int tail = 0;
    struct TreeNode **queue = malloc((size_t)q_cap * sizeof *queue);
    CHECK(queue != NULL);
    queue[tail++] = root;

    int row_cap = 0;
    int **levels = NULL;
    int *cols = NULL;

    while (head < tail) {
        int level_size = tail - head;
        int *row = malloc((size_t)level_size * sizeof *row);
        CHECK(row != NULL);

        for (int i = 0; i < level_size; i++) {
            struct TreeNode *node = queue[head++];
            row[i] = node->val;

            if (node->left != NULL) {
                if (tail == q_cap) {
                    q_cap *= 2;
                    struct TreeNode **grown =
                        realloc(queue, (size_t)q_cap * sizeof *queue);
                    CHECK(grown != NULL);
                    queue = grown;
                }
                queue[tail++] = node->left;
            }
            if (node->right != NULL) {
                if (tail == q_cap) {
                    q_cap *= 2;
                    struct TreeNode **grown =
                        realloc(queue, (size_t)q_cap * sizeof *queue);
                    CHECK(grown != NULL);
                    queue = grown;
                }
                queue[tail++] = node->right;
            }
        }

        if (*returnSize == row_cap) {
            row_cap = row_cap ? row_cap * 2 : 4;
            int **grown_levels =
                realloc(levels, (size_t)row_cap * sizeof *levels);
            CHECK(grown_levels != NULL);
            levels = grown_levels;
            int *grown_cols = realloc(cols, (size_t)row_cap * sizeof *cols);
            CHECK(grown_cols != NULL);
            cols = grown_cols;
        }
        levels[*returnSize] = row;
        cols[*returnSize] = level_size;
        (*returnSize)++;
    }

    free(queue);
    *returnColumnSizes = cols;
    return levels;
}

static void levels_free(int **levels, int rows)
{
    for (int i = 0; i < rows; i++) {
        free(levels[i]);
    }
    free(levels);
}

/* ================= 4. 验证 BST（LC 98） ================= */

/*
 * 上下界法：递归时把"这个子树允许的开区间"传下去。
 *   - 走 left 时，上界收紧成 node->val；
 *   - 走 right 时，下界收紧成 node->val。
 * 用 long long 而不是 int：初值必须比任何 int 都小/大，否则
 * 结点值恰好等于 INT_MIN/INT_MAX 时会被误判。
 */
static bool bst_check(const struct TreeNode *node, long long low, long long high)
{
    if (node == NULL) {
        return true; /* 空树是 BST（不要返回 false！） */
    }
    if ((long long)node->val <= low || (long long)node->val >= high) {
        return false; /* 严格大于下界、严格小于上界；等于也算违规 */
    }
    return bst_check(node->left, low, node->val) &&
           bst_check(node->right, node->val, high);
}

bool is_valid_bst(struct TreeNode *root)
{
    return bst_check(root, LLONG_MIN, LLONG_MAX);
}

/* ================= 5. 高度与直径（LC 543） ================= */

/*
 * 后序求高度：先拿到左右子树的高度，才能算"以本结点为拐点的路径长度"，
 * 顺手用 best 记录全局最大，避免再写一遍 O(n^2) 的重复计算。
 *
 * 口径（很容易差一，先说清）：本函数返回**结点数**口径的高度——
 * 空树 0、叶子 1、父结点 1 + max(左, 右)。
 * 于是「以本结点为最高点的路径」有 left + right + 1 个结点，
 * 也就是 left + right 条边，正好是题目要的直径。
 */
static int height_nodes(const struct TreeNode *node, int *best)
{
    if (node == NULL) {
        return 0;
    }

    int left = height_nodes(node->left, best);
    int right = height_nodes(node->right, best);

    if (left + right > *best) {
        *best = left + right; /* 路径穿过本结点时经过的边数 */
    }
    return 1 + (left > right ? left : right);
}

int diameter_of_binary_tree(struct TreeNode *root)
{
    int best = 0; /* 单结点/空树都是 0 条边 */

    height_nodes(root, &best);
    return best;
}

/* ================= 测试 ================= */

static void test_inorder(void)
{
    int n = -1;
    int *r;

    /* 空树：0 个元素，返回 NULL */
    r = inorder_traversal(NULL, &n);
    CHECK_EQ_INT(n, 0);
    CHECK(r == NULL);
    free(r);

    /* 单结点 */
    struct TreeNode *one = node_new(42);
    r = inorder_traversal(one, &n);
    CHECK_EQ_INT(n, 1);
    CHECK_EQ_INT(r[0], 42);
    free(r);
    tree_free(one);

    /* LC 样例 [1,null,2,3] -> [1,3,2] */
    int a[] = {1, NIL, 2, 3};
    struct TreeNode *t = tree_build(a, (int)ARRAY_LEN(a));
    CHECK_EQ_INT(tree_size(t), 3);
    r = inorder_traversal(t, &n);
    CHECK_EQ_INT(n, 3);
    CHECK_EQ_INT(r[0], 1);
    CHECK_EQ_INT(r[1], 3);
    CHECK_EQ_INT(r[2], 2);
    free(r);
    tree_free(t);

    /* 只有左链的树 3 <- 2 <- 1：中序是 [3,2,1]，栈深 = 结点数 */
    struct TreeNode *chain = node_new(1);
    chain->left = node_new(2);
    chain->left->left = node_new(3);
    r = inorder_traversal(chain, &n);
    CHECK_EQ_INT(n, 3);
    CHECK_EQ_INT(r[0], 3);
    CHECK_EQ_INT(r[1], 2);
    CHECK_EQ_INT(r[2], 1);
    free(r);
    tree_free(chain);

    /* 负值照常参与比较，别被 NIL 之类的哨兵污染 */
    int neg[] = {0, -3, 7, NIL, -5, NIL, NIL};
    t = tree_build(neg, (int)ARRAY_LEN(neg));
    r = inorder_traversal(t, &n);
    CHECK_EQ_INT(n, 4);
    CHECK_EQ_INT(r[0], -3);
    CHECK_EQ_INT(r[1], -5);
    CHECK_EQ_INT(r[2], 0);
    CHECK_EQ_INT(r[3], 7);
    free(r);
    tree_free(t);

    /* 100 个结点的左斜树：栈要扩容，输出是 100..1（这是递归版最怕的形状） */
    struct TreeNode *deep = NULL;
    for (int v = 100; v >= 1; v--) { /* 倒着挂：最终根是 1，左链 2..100 */
        struct TreeNode *node = node_new(v);
        node->left = deep;
        deep = node;
    }
    CHECK_EQ_INT(tree_size(deep), 100);
    r = inorder_traversal(deep, &n);
    CHECK_EQ_INT(n, 100);
    for (int i = 0; i < 100; i++) {
        CHECK_EQ_INT(r[i], 100 - i);
    }
    free(r);
    tree_free(deep);
}

static void test_level_order(void)
{
    int rows = -1;
    int *cols = NULL;
    int **lv;

    /* 空树 */
    lv = level_order(NULL, &rows, &cols);
    CHECK_EQ_INT(rows, 0);
    CHECK(lv == NULL);
    CHECK(cols == NULL);

    /* 单结点：一层一列 */
    struct TreeNode *one = node_new(-1);
    lv = level_order(one, &rows, &cols);
    CHECK_EQ_INT(rows, 1);
    CHECK_EQ_INT(cols[0], 1);
    CHECK_EQ_INT(lv[0][0], -1);
    levels_free(lv, rows);
    free(cols);
    tree_free(one);

    /* LC 样例 [3,9,20,null,null,15,7] */
    int a[] = {3, 9, 20, NIL, NIL, 15, 7};
    struct TreeNode *t = tree_build(a, (int)ARRAY_LEN(a));
    lv = level_order(t, &rows, &cols);
    CHECK_EQ_INT(rows, 3);
    CHECK_EQ_INT(cols[0], 1);
    CHECK_EQ_INT(cols[1], 2);
    CHECK_EQ_INT(cols[2], 2);
    CHECK_EQ_INT(lv[0][0], 3);
    CHECK_EQ_INT(lv[1][0], 9);
    CHECK_EQ_INT(lv[1][1], 20);
    CHECK_EQ_INT(lv[2][0], 15);
    CHECK_EQ_INT(lv[2][1], 7);
    levels_free(lv, rows);
    free(cols);
    tree_free(t);

    /* 只有左链：每层一个结点，"按层"退化成"按深度" */
    struct TreeNode *chain = node_new(1);
    chain->left = node_new(2);
    chain->left->left = node_new(3);
    lv = level_order(chain, &rows, &cols);
    CHECK_EQ_INT(rows, 3);
    CHECK_EQ_INT(cols[0], 1);
    CHECK_EQ_INT(cols[1], 1);
    CHECK_EQ_INT(cols[2], 1);
    CHECK_EQ_INT(lv[0][0], 1);
    CHECK_EQ_INT(lv[1][0], 2);
    CHECK_EQ_INT(lv[2][0], 3);
    levels_free(lv, rows);
    free(cols);
    tree_free(chain);

    /* 31 个结点的满树（5 层）：队列会跨过初始容量 16 的边界 */
    int full[] = {1,  2,  3,  4,  5,  6,  7,  8,  9,  10, 11, 12, 13, 14, 15, 16,
                  17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31};
    t = tree_build(full, (int)ARRAY_LEN(full));
    lv = level_order(t, &rows, &cols);
    CHECK_EQ_INT(rows, 5);
    CHECK_EQ_INT(cols[0], 1);
    CHECK_EQ_INT(cols[1], 2);
    CHECK_EQ_INT(cols[2], 4);
    CHECK_EQ_INT(cols[3], 8);
    CHECK_EQ_INT(cols[4], 16);
    CHECK_EQ_INT(lv[4][0], 16);
    CHECK_EQ_INT(lv[4][15], 31);
    levels_free(lv, rows);
    free(cols);
    tree_free(t);
}

static void test_bst(void)
{
    CHECK(is_valid_bst(NULL)); /* 空树是 BST */

    struct TreeNode *one = node_new(INT_MAX);
    CHECK(is_valid_bst(one)); /* 值域打满仍是合法单结点 */
    tree_free(one);

    /* 合法 BST：[2,1,3] */
    int ok[] = {2, 1, 3};
    struct TreeNode *t = tree_build(ok, (int)ARRAY_LEN(ok));
    CHECK(is_valid_bst(t));
    tree_free(t);

    /* 非法：右子树的 4 小于祖先 5，只看父子关系查不出来 */
    int bad[] = {5, 1, 6, NIL, NIL, 4, NIL};
    t = tree_build(bad, (int)ARRAY_LEN(bad));
    CHECK(!is_valid_bst(t));
    tree_free(t);

    /* 非法：左子树里藏了个 3，比祖先 5 还小 */
    int bad2[] = {5, 1, 4, NIL, NIL, 3, 6};
    t = tree_build(bad2, (int)ARRAY_LEN(bad2));
    CHECK(!is_valid_bst(t));
    tree_free(t);

    /* 重复值：BST 要求严格不等，等于父结点即违规 */
    int dup[] = {2, 2};
    t = tree_build(dup, (int)ARRAY_LEN(dup));
    CHECK(!is_valid_bst(t));
    tree_free(t);

    int dup2[] = {2, NIL, 2};
    t = tree_build(dup2, (int)ARRAY_LEN(dup2));
    CHECK(!is_valid_bst(t));
    tree_free(t);

    /* 含 INT_MIN 的合法 BST：用 int 上下界会误判，必须 long long */
    struct TreeNode *ext = node_new(10);
    ext->left = node_new(INT_MIN);
    ext->right = node_new(INT_MAX);
    CHECK(is_valid_bst(ext));
    tree_free(ext);

    /* INT_MIN 出现在右子树：越界 */
    struct TreeNode *wrong = node_new(0);
    wrong->right = node_new(INT_MIN);
    CHECK(!is_valid_bst(wrong));
    tree_free(wrong);
}

static void test_diameter(void)
{
    CHECK_EQ_INT(diameter_of_binary_tree(NULL), 0);

    struct TreeNode *one = node_new(7);
    CHECK_EQ_INT(diameter_of_binary_tree(one), 0); /* 单结点 0 条边 */
    tree_free(one);

    /* 两个结点：1 条边 */
    struct TreeNode *two = node_new(1);
    two->left = node_new(2);
    CHECK_EQ_INT(diameter_of_binary_tree(two), 1);
    tree_free(two);

    /* LC 样例 [1,2,3,4,5] -> 3（4-2-1-3 或 5-2-1-3） */
    int a[] = {1, 2, 3, 4, 5};
    struct TreeNode *t = tree_build(a, (int)ARRAY_LEN(a));
    CHECK_EQ_INT(diameter_of_binary_tree(t), 3);
    tree_free(t);

    /* 只有左链的 4 个结点：直径 3，最高点不在"看起来像根"的地方 */
    struct TreeNode *chain = node_new(1);
    chain->left = node_new(2);
    chain->left->left = node_new(3);
    chain->left->left->left = node_new(4);
    CHECK_EQ_INT(diameter_of_binary_tree(chain), 3);
    tree_free(chain);

    /* 路径不经过根：答案藏在左子树内部 */
    int deeper[] = {1, 2, NIL, 3, 4, 5, NIL};
    t = tree_build(deeper, (int)ARRAY_LEN(deeper));
    CHECK_EQ_INT(tree_size(t), 5);
    CHECK_EQ_INT(diameter_of_binary_tree(t), 3); /* 5-3-2-4 */
    tree_free(t);
}

int main(void)
{
    test_inorder();
    test_level_order();
    test_bst();
    test_diameter();

    puts("ch06 ok");
    return 0;
}
