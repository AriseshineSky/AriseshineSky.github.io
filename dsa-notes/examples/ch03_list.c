/*
 * ch03_list.c —— 链表的可跑样例。
 *
 * 本章要建立的肌肉记忆：
 *   1. 链表没有下标，只有"头指针 + next 链"，改的是指针本身而不是下标；
 *   2. dummy（哨兵）结点让头插头删与中间操作走同一段代码；
 *   3. 反转链表的迭代三步顺序固定：存后继、反向指、前驱当前各前进一格；
 *   4. 快慢指针里 fast = 2 * slow，判环后 head 与 slow 同速前进必在入口相遇；
 *   5. 改链之前先保住后继，free 之前先保住地址。
 *
 * 编译运行：make ch03_list && ./ch03_list
 */
#include "ds.h"

struct ListNode {
    int val;
    struct ListNode *next;
};

/* ---------- 测试用构造与释放 ---------- */

/* 用 dummy 结点尾插建表，返回真正的头（可能是 NULL）。 */
struct ListNode *list_from_array(const int *a, int n)
{
    struct ListNode dummy;
    dummy.val = 0;
    dummy.next = NULL;

    struct ListNode *tail = &dummy;
    for (int i = 0; i < n; i++) {
        struct ListNode *node = malloc(sizeof *node);
        CHECK(node != NULL);
        node->val = a[i];
        node->next = NULL;
        tail->next = node;
        tail = node;
    }
    return dummy.next;
}

/* 释放无环链表。环形链表必须先断环，否则这里会转死。 */
void list_free(struct ListNode *head)
{
    while (head != NULL) {
        struct ListNode *next = head->next;
        free(head);
        head = next;
    }
}

/* 取第 pos 个结点（0 起）；越界返回 NULL。 */
struct ListNode *node_at(struct ListNode *head, int pos)
{
    if (pos < 0) {
        return NULL;
    }
    for (int i = 0; i < pos; i++) {
        if (head == NULL) {
            return NULL;
        }
        head = head->next;
    }
    return head;
}

int list_len(const struct ListNode *head)
{
    int n = 0;
    for (; head != NULL; head = head->next) {
        n++;
    }
    return n;
}

/* 断言链表内容等于数组 a[0..n-1]，且长度恰好为 n。 */
void check_list(const struct ListNode *head, const int *a, int n)
{
    const struct ListNode *p = head;
    for (int i = 0; i < n; i++) {
        CHECK(p != NULL);
        CHECK_EQ_INT(p->val, a[i]);
        p = p->next;
    }
    CHECK(p == NULL); /* 不多不少，长度也对 */
}

/* ---------- LC 206 反转链表：迭代三步 ---------- */

struct ListNode *reverse_list(struct ListNode *head)
{
    struct ListNode *prev = NULL;
    while (head != NULL) {
        struct ListNode *next = head->next; /* 1. 先保住后继 */
        head->next = prev;                  /* 2. 反向指回前驱 */
        prev = head;                        /* 3. 前驱与当前各前进一格 */
        head = next;
    }
    return prev; /* 走完时 prev 是新头，head 已经是 NULL */
}

/* 递归版：先反转头之后的整条链，再让自己变成"新尾"。 */
struct ListNode *reverse_list_rec(struct ListNode *head)
{
    if (head == NULL || head->next == NULL) {
        return head; /* 空表或单结点：自己就是新头 */
    }
    struct ListNode *new_head = reverse_list_rec(head->next);
    head->next->next = head;
    head->next = NULL;
    return new_head;
}

/* ---------- LC 21 合并两个有序链表 ---------- */

struct ListNode *merge_two_lists(struct ListNode *a, struct ListNode *b)
{
    struct ListNode dummy;
    dummy.val = 0;
    dummy.next = NULL;

    struct ListNode *tail = &dummy;
    while (a != NULL && b != NULL) {
        if (a->val <= b->val) { /* <= 保证稳定：相等时先取 a */
            tail->next = a;
            a = a->next;
        } else {
            tail->next = b;
            b = b->next;
        }
        tail = tail->next;
    }
    tail->next = (a != NULL) ? a : b; /* 剩下那半条直接挂上去，O(1) */
    return dummy.next;
}

/* ---------- LC 19 删除倒数第 N 个结点：dummy + 快慢距离 n ---------- */

/* 返回新的头。n 由题目保证合法（1 <= n <= 长度），这里用 CHECK 兜住。 */
struct ListNode *remove_nth_from_end(struct ListNode *head, int n)
{
    struct ListNode dummy;
    dummy.val = 0;
    dummy.next = head; /* dummy 是"第 0 个"，删真头时就不必特判 */

    struct ListNode *fast = &dummy;
    struct ListNode *slow = &dummy;

    for (int i = 0; i <= n; i++) { /* fast 先走 n + 1 步 */
        CHECK(fast != NULL);
        fast = fast->next;
    }
    while (fast != NULL) { /* 再一起走，直到 fast 越过尾结点 */
        fast = fast->next;
        slow = slow->next;
    }

    struct ListNode *dead = slow->next;
    slow->next = dead->next; /* dead 一定非 NULL：n 合法时 slow 不是尾 */
    free(dead);
    return dummy.next;
}

/* ---------- LC 141 环形链表：只判有无环 ---------- */

bool has_cycle(const struct ListNode *head)
{
    const struct ListNode *slow = head;
    const struct ListNode *fast = head;
    while (fast != NULL && fast->next != NULL) {
        slow = slow->next;
        fast = fast->next->next;
        if (slow == fast) {
            return true;
        }
    }
    return false;
}

/* ---------- LC 142 环形链表 II：返回入环的第一个结点 ---------- */

struct ListNode *detect_cycle(struct ListNode *head)
{
    struct ListNode *slow = head;
    struct ListNode *fast = head;

    while (fast != NULL && fast->next != NULL) {
        slow = slow->next;       /* 每步 1 格 */
        fast = fast->next->next; /* 每步 2 格 */
        if (slow == fast) {      /* 相遇：说明有环，进入第二阶段 */
            struct ListNode *finder = head;
            while (finder != slow) { /* 同速前进，必在入口相遇 */
                finder = finder->next;
                slow = slow->next;
            }
            return finder;
        }
    }
    return NULL; /* fast 走到 NULL：无环 */
}

/* ---------- 断言：样例与边界 ---------- */

static void test_reverse(void)
{
    int a[] = {1, 2, 3, 4, 5};
    int want[] = {5, 4, 3, 2, 1};

    struct ListNode *l = list_from_array(a, (int)ARRAY_LEN(a));
    l = reverse_list(l);
    check_list(l, want, (int)ARRAY_LEN(want));
    list_free(l);

    /* 递归版必须与迭代版结果一致 */
    l = list_from_array(a, (int)ARRAY_LEN(a));
    l = reverse_list_rec(l);
    check_list(l, want, (int)ARRAY_LEN(want));
    list_free(l);

    /* 空链表 */
    CHECK(reverse_list(NULL) == NULL);
    CHECK(reverse_list_rec(NULL) == NULL);

    /* 单结点 */
    int one[] = {7};
    int one_want[] = {7};
    l = list_from_array(one, 1);
    l = reverse_list(l);
    check_list(l, one_want, 1);
    list_free(l);

    l = list_from_array(one, 1);
    l = reverse_list_rec(l);
    check_list(l, one_want, 1);
    list_free(l);

    /* 两结点 */
    int two[] = {1, 2};
    int two_want[] = {2, 1};
    l = list_from_array(two, 2);
    l = reverse_list(l);
    check_list(l, two_want, 2);
    list_free(l);

    l = list_from_array(two, 2);
    l = reverse_list_rec(l);
    check_list(l, two_want, 2);
    list_free(l);
}

static void test_merge(void)
{
    int a[] = {1, 2, 4};
    int b[] = {1, 3, 4};
    int want[] = {1, 1, 2, 3, 4, 4};

    struct ListNode *l1 = list_from_array(a, 3);
    struct ListNode *l2 = list_from_array(b, 3);
    struct ListNode *m = merge_two_lists(l1, l2);
    check_list(m, want, (int)ARRAY_LEN(want));
    list_free(m);

    /* 一边为空：结果就是另一边 */
    l1 = list_from_array(a, 3);
    m = merge_two_lists(l1, NULL);
    check_list(m, a, 3);
    list_free(m);

    l2 = list_from_array(b, 3);
    m = merge_two_lists(NULL, l2);
    check_list(m, b, 3);
    list_free(m);

    /* 两边都空 */
    CHECK(merge_two_lists(NULL, NULL) == NULL);

    /* 完全不相交：一边全部小于另一边 */
    int small[] = {1, 2};
    int big[] = {3, 4, 5};
    int joined[] = {1, 2, 3, 4, 5};
    l1 = list_from_array(small, 2);
    l2 = list_from_array(big, 3);
    m = merge_two_lists(l1, l2);
    check_list(m, joined, 5);
    list_free(m);

    /* 交替：必须逐个取，不能整段挂 */
    int odd[] = {1, 3, 5, 7};
    int even[] = {2, 4, 6, 8};
    int alt[] = {1, 2, 3, 4, 5, 6, 7, 8};
    l1 = list_from_array(odd, 4);
    l2 = list_from_array(even, 4);
    m = merge_two_lists(l1, l2);
    check_list(m, alt, 8);
    CHECK_EQ_INT(list_len(m), 8);
    list_free(m);
}

static void test_remove_nth(void)
{
    int a[] = {1, 2, 3, 4, 5};

    /* LC 样例：删倒数第 2 个 */
    int want2[] = {1, 2, 3, 5};
    struct ListNode *l = list_from_array(a, 5);
    l = remove_nth_from_end(l, 2);
    check_list(l, want2, 4);
    list_free(l);

    /* 删尾（n = 1） */
    int want1[] = {1, 2, 3, 4};
    l = list_from_array(a, 5);
    l = remove_nth_from_end(l, 1);
    check_list(l, want1, 4);
    list_free(l);

    /* 删头（n = 长度） */
    int want_head[] = {2, 3, 4, 5};
    l = list_from_array(a, 5);
    l = remove_nth_from_end(l, 5);
    check_list(l, want_head, 4);
    list_free(l);

    /* 单结点且 n = 1：结果为空链表，这是最容易漏的边界 */
    int one[] = {1};
    l = list_from_array(one, 1);
    l = remove_nth_from_end(l, 1);
    CHECK(l == NULL);
    list_free(l); /* free(NULL) 是合法的空操作 */

    /* 两结点 n = 2 */
    int two[] = {1, 2};
    int two_want[] = {2};
    l = list_from_array(two, 2);
    l = remove_nth_from_end(l, 2);
    check_list(l, two_want, 1);
    list_free(l);
}

static void test_cycle(void)
{
    /* 无环：NULL、单结点、多结点都要返回 NULL */
    CHECK(detect_cycle(NULL) == NULL);
    CHECK(!has_cycle(NULL));

    int one[] = {1};
    struct ListNode *l = list_from_array(one, 1);
    CHECK(detect_cycle(l) == NULL);
    CHECK(!has_cycle(l));
    list_free(l);

    int plain[] = {1, 2, 3, 4};
    l = list_from_array(plain, 4);
    CHECK(detect_cycle(l) == NULL);
    CHECK(!has_cycle(l));
    list_free(l);

    /* LC 142 样例：3 -> 2 -> 0 -> -4 -> 2，pos = 1，入口是值为 2 的结点 */
    int c1[] = {3, 2, 0, -4};
    l = list_from_array(c1, 4);
    struct ListNode *tail = node_at(l, 3);
    struct ListNode *entry = node_at(l, 1);
    tail->next = entry; /* 造环 */
    CHECK(has_cycle(l));
    CHECK(detect_cycle(l) == entry);
    CHECK_EQ_INT(detect_cycle(l)->val, 2);
    tail->next = NULL; /* 先断环，否则 list_free 会转死 */
    list_free(l);

    /* pos = 0：整条链是一个环，入口就是头 */
    l = list_from_array(c1, 4);
    tail = node_at(l, 3);
    tail->next = l;
    CHECK(detect_cycle(l) == l);
    tail->next = NULL;
    list_free(l);

    /* 单结点自环：slow 与 fast 第一次比较就相等，入口是自己 */
    l = list_from_array(one, 1);
    l->next = l;
    CHECK(has_cycle(l));
    CHECK(detect_cycle(l) == l);
    l->next = NULL;
    list_free(l);

    /* 入口在尾结点（pos = 长度 - 1） */
    int c2[] = {1, 2, 3, 4, 5, 6, 7, 8};
    l = list_from_array(c2, 8);
    tail = node_at(l, 7);
    entry = node_at(l, 7);
    tail->next = entry; /* 自环在尾部 */
    CHECK(detect_cycle(l) == entry);
    tail->next = NULL;
    list_free(l);

    /* 环很长且入口靠前：pos = 2 */
    l = list_from_array(c2, 8);
    tail = node_at(l, 7);
    entry = node_at(l, 2);
    tail->next = entry;
    CHECK(detect_cycle(l) == entry);
    CHECK_EQ_INT(detect_cycle(l)->val, 3);
    tail->next = NULL;
    list_free(l);
}

int main(void)
{
    test_reverse();
    test_merge();
    test_remove_nth();
    test_cycle();

    puts("ch03 ok");
    return 0;
}
