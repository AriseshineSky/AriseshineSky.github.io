# 12 · 链表：用指针把结点串起来

**一句话：** 用 `next` 指针代替连续下标，把插入删除的指针改写和头指针变化讲清楚。

> 视频：[lec11: Linked List](https://www.bilibili.com/video/BV1PF1rzWEgC/)
> 讲义：[12-linkedlist.md](https://github.com/courses-at-nju-by-hfwei/cpl-lectures/blob/main/2024-6/12-linkedlist/12-linkedlist.md)（2024 秋季公开版讲义；2026 版在飞书）
> 专栏：[CPL 2026 · C 语言程序设计基础](/learning/cpl/)

## TL;DR

- 单链表结点是自引用结构体：`struct Node { int val; struct Node *next; };`，结点分散在堆上，靠指针串起来。
- 插入和删除必须先保住后继指针再改链，顺序写反会丢链或泄漏。
- 头插、头删会改变头指针本身，函数要么返回新头，要么收 `struct Node **`。
- 哨兵（sentinel/dummy）结点让头插、头删与中间操作走同一段代码，不必特判。
- 双向链表每个结点多一个 `prev`，删除给定结点是 O(1)；循环链表尾结点的 `next` 指回头结点。

## 1. 结点与头指针

数组靠“首地址 + 下标 × 元素大小”定位元素，链表只保存第一个结点的地址，其余靠每个结点里的 `next` 找：

```c
#include <stdio.h>
#include <stdlib.h>

struct Node {
  int val;
  struct Node *next;
};

struct Node *head = NULL;   /* 空链表 */
```

空链表用空指针表示，这是最省事的约定。结构体里出现 `struct Node *` 是指针，大小固定，所以 `struct Node` 能包含指向自身的指针——这是自引用结构（self-referential structure），第 11 讲的结构体不能直接包含自身，只能包含自身的指针。

每个结点用 `malloc` 单独分配，地址不连续，因此不能用 `head[i]` 访问，也不保证按分配顺序排列。“不连续”换来的是 O(1) 插入删除，代价是每个结点多一个指针，且无法随机访问。

## 2. 遍历、头插与尾插

```c
void print_list(const struct Node *p) {
  for (; p != NULL; p = p->next)
    printf("%d -> ", p->val);
  puts("NULL");
}
```

头插三步：分配、填值、把新结点接到原头前面，最后让头指针指向新结点。

```c
struct Node *push_front(struct Node *head, int v) {
  struct Node *n = malloc(sizeof *n);
  if (n == NULL) return head;
  n->val = v;
  n->next = head;
  return n;
}
```

尾插必须走到最后一个结点，单链表没有尾指针时是 O(n)。维护 `tail` 指针可降到 O(1)，但删除尾结点又需要前驱，单链表仍要 O(n)。

`sizeof *n` 比 `sizeof(struct Node)` 更抗类型改动：把 `n` 的类型换掉，分配大小自动跟随。

## 3. 插入与删除的顺序

在 `prev` 之后插入，两句赋值的顺序不能互换：

```c
n->next = prev->next;   /* 先接住后继 */
prev->next = n;         /* 再让前驱指向新结点 */
```

反过来先写 `prev->next = n`，原来 `prev->next` 的值就丢了，后面整条链失联，还泄漏内存。

删除 `prev` 的后继：

```c
struct Node *dead = prev->next;
prev->next = dead->next;
free(dead);
```

必须先把 `dead` 存下来，否则改完链就再也找不到要释放的结点。`free` 只释放内存，不会把指针置空，释放后继续用 `dead` 是悬空指针。

## 4. 头指针会变：二级指针

删除头结点时，`head` 本身要改成 `head->next`。如果函数只收 `struct Node *`，改的是副本，调用者的 `head` 仍指向已释放的结点。三种解法：返回新头、收 `struct Node **`、用哨兵结点。

二级指针写法把“头结点”和“中间结点”统一成“某个指针指向的结点”：

```c
int remove_value(struct Node **head, int v) {
  struct Node **link = head;
  while (*link != NULL && (*link)->val != v)
    link = &(*link)->next;
  if (*link == NULL) return 0;         /* 没找到 */
  struct Node *dead = *link;
  *link = dead->next;                  /* 改的是 head 或某个 next */
  free(dead);
  return 1;
}
```

`link` 是指向“指针”的指针：开始时指向 `head`，之后指向某个结点的 `next` 成员。`*link = dead->next` 一句同时覆盖了“删头”和“删中间”，没有特判。这就是第 09 讲二级指针的直接应用。调用要写 `remove_value(&head, 3)`。

用返回值改头也可以：

```c
struct Node *remove_head(struct Node *head) {
  if (head == NULL) return NULL;
  struct Node *new_head = head->next;
  free(head);
  return new_head;
}
/* 调用：head = remove_head(head); */
```

缺点是每个调用点都必须记得赋值，漏写就留下悬空指针。接口多了以后容易出错。

## 5. 哨兵结点

哨兵是一个不存有效数据的结点，永远存在，`head` 指向它，真正的第一个元素是 `head->next`：

```c
struct Node *make_list(void) {
  struct Node *sentinel = malloc(sizeof *sentinel);
  if (sentinel != NULL) sentinel->next = NULL;
  return sentinel;
}

void insert_after(struct Node *pos, int v) {
  struct Node *n = malloc(sizeof *n);
  if (n == NULL) return;
  n->val = v;
  n->next = pos->next;
  pos->next = n;
}
```

有了哨兵，空链表和非空链表结构一致，头插就是在哨兵后插入，删除第一个元素也不需要改 `head`。代价是一个额外结点和一层间接，遍历要从 `head->next` 开始。Linux 内核的 `list_head` 用的是更彻底的循环哨兵：头结点同时是链表的一部分，空链表时 `next` 和 `prev` 都指向自己。

## 6. 双向链表与循环链表

双向链表结点多一个 `prev`：

```c
struct DNode {
  int val;
  struct DNode *prev, *next;
};
```

给定结点指针时，删除是 O(1)，不必从头找前驱：

```c
void dremove(struct DNode *n) {
  n->prev->next = n->next;
  if (n->next != NULL) n->next->prev = n->prev;
  free(n);
}
```

这里假定 `n` 不是第一个结点，或者头结点带哨兵且 `prev` 不为空；否则要单独处理 `n->prev == NULL`。双向链表每个结点两个指针，插入时要改四条链，顺序同样重要。

循环单链表让尾结点的 `next` 指回头结点，从任意结点出发都能走遍全表。讲义用 `josephus.c` 演示：`n` 个人围成圈，每数到 `k` 出圈，求最后剩下的人。

```c
int josephus(int n, int k) {
  struct Node *head = NULL;
  for (int i = n; i >= 1; i--)          /* 建成 1..n 的环 */
    head = push_front(head, i);
  struct Node *last = head;
  while (last->next != NULL) last = last->next;
  last->next = head;

  struct Node *p = last;                /* p 是报数起点的前一个结点 */
  while (p->next != p) {                /* 只剩一个结点 */
    for (int i = 1; i < k; i++) p = p->next;
    struct Node *dead = p->next;        /* 报数到 k 的人 */
    p->next = dead->next;
    free(dead);
  }
  int survivor = p->val;
  free(p);
  return survivor;
}
```

`p` 始终指向“当前报数起点的前一个结点”，删掉 `p->next` 后下一轮仍从 `p` 开始数，因此不必在删除后移动 `p`。约瑟夫问题有闭式解：把人数写成 `n = 2^m + l`（`0 ≤ l < 2^m`），最后剩下的是第 `2l + 1` 个人（1 起编号）。模拟是 O(nk)，闭式解是 O(log n)。

### 关键代码 / 命令

```bash
gcc -std=c17 -Wall -Wextra -Wpedantic -fsanitize=address linkedlist.c -o linkedlist
./linkedlist
```

链表代码的错误大多在指针改写顺序和释放时机，用 AddressSanitizer 跑一遍比肉眼检查有效。

## 自测

1. 头插时把 `n->next = head; head = n;` 写成 `head = n; n->next = head;` 会怎样？
   <details><summary>答案</summary>

   第二句让 `n->next` 指向 `n` 自己，链表变成自环，原链表整体丢失。正确顺序是先接后继，再改头指针。

   </details>

2. 为什么删除结点要先保存 `dead` 再改链？
   <details><summary>答案</summary>

   改完 `prev->next` 后就没有指针指向被删结点了，既无法 `free` 也无法再访问；而且 `free` 之后该地址内容不可用，必须先保存地址。

   </details>

3. 用二级指针删除结点，为什么不需要特判头结点？
   <details><summary>答案</summary>

   `link` 指向“持有该结点地址的那个指针”：删头时它指向 `head`，删中间时指向前驱的 `next`。`*link = dead->next` 对两种情况是同一操作。

   </details>

4. 哨兵结点带来什么好处和代价？
   <details><summary>答案</summary>

   好处是空表和非空表代码统一，头插头删不用改 `head`，少一类边界 bug；代价是多一个结点、遍历从 `head->next` 开始、多一层间接。

   </details>

5. 循环链表判空和判尾的条件分别是什么？
   <details><summary>答案</summary>

   常见的“头指针 + 尾结点指回头”表示里，空表是 `head == NULL`；遍历结束条件是 `p->next == head`，不是 `p->next == NULL`。若用循环哨兵，空表是 `head->next == head`。

   </details>

## 与实验 / 前后讲的关系

链表把第 07 讲的指针、第 09 讲的二级指针、第 11 讲的自引用结构体合在一起用。第 13 讲的递归遍历树，结点结构与链表同源，只是多一个子指针；归并排序在链表上实现可以做到 O(1) 额外空间。实验课的 OJ 题里，链表题最常见的事故是忘记释放和野指针，ASan 会直接指出 `heap-use-after-free` 的位置。