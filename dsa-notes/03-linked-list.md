# 03 · 链表

**一句话：** 链表把"下标算术"换成"指针跳转"，于是随机访问从 O(1) 退到 O(n)，换来 O(1) 的改链能力；本章的四个模板——dummy 结点、反转三步、快慢指针、双链合并——覆盖了链表题 90% 的写法，剩下的 10% 是别把链改丢。

> 专栏：[数据结构与算法 · C 实现](/learning/dsa/)
> 代码：[examples/ch03_list.c](./examples/ch03_list.c)

## TL;DR

- 单链表只有一个"入口"：头指针。`head` 是 `struct ListNode *` 类型的**变量**，它自己也可能被改，这是链表 bug 的第一大来源。
- dummy（哨兵）结点把"头结点"变成"第 0 个结点"，`dummy.next = head`，删头与删中间走同一句 `prev->next = prev->next->next`；不用 dummy 就得特判或返回新头。
- 二级指针 `struct ListNode **link` 是 dummy 的零成本版本：`link` 依次指向 `head` 和各个 `next`，`*link = dead->next` 一句同时覆盖删头与删中间。
- 反转链表的迭代三步顺序不可换：**存后继 → 反向指 → 前驱/当前各前进一格**。递归版是 O(n) 栈空间的"先反转头之后，再让自己变成新尾"。
- 快慢指针一次遍历解决三件事：找中点（fast 走 2 格）、判环（相遇即有环）、找入口（相遇后 head 与 slow 同速前进，必在入口相遇）。
- 合并两条有序链、删除倒数第 N 个结点，本质都是"用 dummy 把结果链的尾巴固定住"，`tail->next` 只往前长，不回头。
- 三个必踩的 C 级坑：改 `next` 前没存后继（丢链）、丢了头指针（泄漏）、`free(p)` 之后还用 `p->next`（use-after-free）。

## 本章要回答的问题

1. 为什么链表函数经常要返回"新的头"，或者收 `struct ListNode **`？只收 `struct ListNode *` 会错在哪里？
2. dummy 结点到底省掉了哪些 `if`？它是堆上的还是栈上的，要不要 `free`？
3. 反转链表的 `prev/cur/next` 三行赋值，为什么换个顺序就丢链？递归版多花的那 O(n) 空间买到了什么？
4. Floyd 判环里"快慢指针相遇后，一个从头走、一个从相遇点走，同速前进必在入口相遇"——这句话怎么推出来？
5. 删除倒数第 N 个结点为什么让 fast 先走 `n + 1` 步而不是 `n` 步？差这一步对应哪个边界？

## 1. 结点与头指针：链表没有下标

数组用"首地址 + i × 元素大小"定位第 i 个元素，一步到位；链表的结点分散在堆上，每个结点只知道自己的值和下一个结点的地址：

```c
struct ListNode {
    int val;
    struct ListNode *next;
};

struct ListNode *head = NULL; /* 空链表 */
```

`struct ListNode` 里出现 `struct ListNode *` 是指针，大小固定（8 字节），所以结构体能包含指向自身的指针——这是自引用结构（self-referential structure），不能直接包含自身类型的成员。

由此推出链表与数组的第一组差别：

| | 数组 | 单链表 |
| --- | --- | --- |
| 取第 i 个 | O(1)，一次地址乘法 | O(i)，从头走 i 步 |
| 头插 | O(n)，整体后移 | O(1)，改两句指针 |
| 已知前驱时删除 | O(n)，整体前移 | O(1)，改一句指针 |
| 内存布局 | 连续，缓存友好 | 分散，每步一次可能的缓存未命中 |
| 额外开销 | 无 | 每个结点一个指针（64 位下 8 字节） |
| 长度 | 随数组一起存 | 要么另存，要么每次数一遍 |

"取第 i 个"这件事在链表上是**遍历**，不是计算。所以链表题的通用骨架永远是：

```c
for (struct ListNode *p = head; p != NULL; p = p->next) {
    /* 处理 p->val */
}
```

写这个循环要记住两件事。第一，`p != NULL` 是唯一正确的终止条件，`p->next != NULL` 是"停在最后一个结点"（尾插、找尾时用），别混。第二，循环体里如果会 `free(p)` 或改 `p->next`，必须先把 `p->next` 存进局部变量，否则 `p = p->next` 读的是已经被改掉或已经释放的内存。这一点在第 6 节展开。

头指针是个普通变量，它保存"第一个结点的地址"。空链表用 `NULL` 表示，这是 C 里最省事的约定，也是 `free(NULL)`、`reverse(NULL)` 这些边界必须能跑通的原因。

```c
/* 头插：新结点成为新的第一个，返回新的头 */
struct ListNode *push_front(struct ListNode *head, int v)
{
    struct ListNode *node = malloc(sizeof *node);
    if (node == NULL) {
        return head; /* 分配失败：原链表不动 */
    }
    node->val = v;
    node->next = head; /* 先接住原链 */
    return node;       /* 再把"头"交回去 */
}
```

注意签名：**返回新头**，调用点必须写 `head = push_front(head, 1);`。漏掉赋值，新结点就泄漏了，而 `head` 还指着旧链——这是链表函数最容易出的接口设计错误。

## 2. dummy 结点与二级指针：为什么能统一头插头删

考虑"删除第一个值为 v 的结点"。如果用"前驱指针"的写法，删除头结点时没有前驱，必须特判：

```c
struct ListNode *remove_value_naive(struct ListNode *head, int v)
{
    if (head == NULL) {
        return NULL;
    }
    if (head->val == v) { /* 特判：删的是头 */
        struct ListNode *new_head = head->next;
        free(head);
        return new_head;
    }
    struct ListNode *prev = head;
    while (prev->next != NULL && prev->next->val != v) {
        prev = prev->next;
    }
    if (prev->next != NULL) {
        struct ListNode *dead = prev->next;
        prev->next = dead->next;
        free(dead);
    }
    return head;
}
```

两段几乎一样的改链代码，只因为"持有点地址的那个指针"不同：删头时是 `head` 变量，删中间时是某个结点的 `next` 成员。把这两种情况统一，就是本章最重要的两个技巧。

**技巧一：dummy 结点。** 在真头前面垫一个不存有效数据的结点，让"头"也变成"某个结点的 next"：

```c
struct ListNode *remove_value_dummy(struct ListNode *head, int v)
{
    struct ListNode dummy;   /* 栈上，不用 free */
    dummy.val = 0;
    dummy.next = head;

    struct ListNode *prev = &dummy;
    while (prev->next != NULL && prev->next->val != v) {
        prev = prev->next;
    }
    if (prev->next != NULL) {
        struct ListNode *dead = prev->next;
        prev->next = dead->next;
        free(dead);
    }
    return dummy.next; /* 头被删掉时，这里自动是新头 */
}
```

`prev` 从 `&dummy` 出发，删头就是"删 dummy 的后继"，与删中间完全同构。返回 `dummy.next` 而不是 `head`，因为 `head` 可能已经被 `free` 了。

两个细节：dummy 放**栈上**就够（作用域只在函数内），既不用 `malloc` 也不用 `free`；返回的是 `dummy.next`，不是 `&dummy`——返回局部变量的地址是典型的悬空指针。

**技巧二：二级指针。** dummy 的代价是多一个结点、多一层间接。如果连这个都不想要，就用"指向指针的指针"：

```c
int remove_value_link(struct ListNode **head, int v)
{
    struct ListNode **link = head; /* link 指向"持有结点地址的那个指针" */
    while (*link != NULL && (*link)->val != v) {
        link = &(*link)->next; /* 走到下一个 next 成员的地址 */
    }
    if (*link == NULL) {
        return 0; /* 没找到 */
    }
    struct ListNode *dead = *link;
    *link = dead->next; /* 改 head 或改某个 next，同一句话 */
    free(dead);
    return 1;
}
/* 调用：remove_value_link(&head, 3); */
```

关键在 `link` 的类型：`struct ListNode **`。它一开始等于 `&head`，之后每次变成 `&prev->next`。`*link` 读出来是"当前这个位置的结点"，`*link = ...` 写回去就是"把这一格指针改成别的结点"。删头时改的是调用者的 `head` 变量本身，删中间时改的是前驱的 `next` 成员——同一句赋值，没有分支。

dummy 与二级指针是同一件事的两种实现：**把"哪个指针指向当前结点"这件事变成数据，而不是代码里的分支**。选择标准很简单：要返回新头、或者函数签名不方便改（LeetCode 只给 `struct ListNode *`），用 dummy；能自由设计接口、又想省掉那个结点，用二级指针。

链表函数改头有三种约定，选一种并严格贯彻：

| 约定 | 签名 | 调用点 | 风险 |
| --- | --- | --- | --- |
| 返回新头 | `Node *f(Node *head, ...)` | `head = f(head, ...)` | 漏赋值 → 悬空 + 泄漏 |
| 二级指针 | `void f(Node **head, ...)` | `f(&head, ...)` | 得先取地址，不能传临时值 |
| 带 dummy 的结构体 | `struct List { Node dummy; }` | `f(&list, ...)` | 多一个结点，遍历从 `dummy.next` 起 |

## 3. 反转链表：迭代三步与递归

反转是链表题的"九九乘法表"，所有"局部反转""K 个一组反转""回文链表"都是在它上面加条件。迭代版只有五行，但三行赋值的顺序不能动：

```c
struct ListNode *reverse_list(struct ListNode *head)
{
    struct ListNode *prev = NULL;
    while (head != NULL) {
        struct ListNode *next = head->next; /* 1. 先保住后继 */
        head->next = prev;                  /* 2. 反向指回前驱 */
        prev = head;                        /* 3. 前驱与当前各前进一格 */
        head = next;
    }
    return prev; /* 走完时 prev 是新头 */
}
```

用 `1 -> 2 -> 3` 走一遍（`cur` 就是 `head`）：

| 轮次 | 开始时 cur / prev | 存下的 next | 改完 cur->next | 轮末 cur / prev |
| --- | --- | --- | --- | --- |
| 1 | 1 / NULL | 2 | 1 -> NULL | 2 / 1 |
| 2 | 2 / 1 | 3 | 2 -> 1 | 3 / 2 |
| 3 | 3 / 2 | NULL | 3 -> 2 | NULL / 3 |

循环不变量：**`prev` 是已反转部分的头，`head` 是未反转部分的头，两者之间恰好断开**。维护住这条不变量，就不会写出 `head->next = prev` 在前、`next = head->next` 在后的版本——那样 `next` 拿到的是刚写进去的 `prev`，链立刻自环或断掉。

递归版换一种视角：要反转 `1 -> 2 -> 3`，先反转 `2 -> 3` 得到 `3 -> 2`，再让 `1` 接到 `2` 后面：

```c
struct ListNode *reverse_list_rec(struct ListNode *head)
{
    if (head == NULL || head->next == NULL) {
        return head; /* 空表或单结点：自己就是新头 */
    }
    struct ListNode *new_head = reverse_list_rec(head->next);
    head->next->next = head; /* 让原来的后继指回自己 */
    head->next = NULL;       /* 自己暂时成为新尾，先断开旧的后继 */
    return new_head;
}
```

`head->next->next = head` 依赖一个事实：递归返回时，`head->next` 仍然是原后继，且它现在是反转后链表的**尾结点**（它的 `next` 已被递归里的上一层改成 `NULL` 或被别的结点占用）。所以这两句的顺序同样重要：先让后继指回自己，再把自己的 `next` 清空，否则会形成 `head` 与 `head->next` 的双向环。

递归版的代价是调用栈 O(n)。`10^5` 个结点的链表在默认 8 MB 栈上会栈溢出（每层至少几十字节），LeetCode 提交递归版偶发 `stack-overflow` 就是这个原因。**默认写迭代版**，递归版只在函数式风格的题解里出现。

## 4. 快慢指针：中点、判环、环入口

快慢指针在链表上比数组上更有用，因为"回退"很贵。三件事共用同一个骨架：

```c
struct ListNode *slow = head;
struct ListNode *fast = head;
while (fast != NULL && fast->next != NULL) {
    slow = slow->next;       /* 1 格 */
    fast = fast->next->next; /* 2 格 */
}
```

循环结束时有两种情况：`fast == NULL`（长度为偶数，`slow` 落在后半段的第一个）或 `fast->next == NULL`（长度为奇数，`slow` 正好是正中间）。想把 `slow` 停在"前半段的最后一个"，把条件改成 `fast->next != NULL && fast->next->next != NULL`，这是回文链表（LC 234）里"前半段反转后与后半段比对"需要的落点。

### 4.1 判环（LC 141）

`fast` 每步比 `slow` 多走 1 格。若链无环，`fast` 先到 `NULL`，循环结束；若有环，两者都进入环，相对速度是 1 格/步，环长有限，所以**至多环长步就会相遇**。这条"相对速度 1，必然追上"的论证是判环正确性的全部内容，和"跑道套圈"是同一件事。

注意循环条件必须是 `fast != NULL && fast->next != NULL` 两连判，且顺序不能反：先判 `fast->next` 会在 `fast == NULL` 时解引用空指针。

### 4.2 环入口（LC 142）：Floyd 判定

设：

- `a` = 从头结点到入口结点的边数；
- `b` = 从入口结点到相遇结点的边数；
- `L` = 环长，`c` = 从相遇结点继续走到入口结点的边数，因此 `b + c = L`。

相遇时 `slow` 走了 `a + b`，`fast` 走了 `a + b + kL`（多绕了 `k ≥ 1` 圈），而 `fast` 的速度是 `slow` 的两倍：

```text
2(a + b) = a + b + kL
=> a + b = kL
=> a = kL - b = (k - 1)L + (L - b) = (k - 1)L + c
```

最后一步用了 `L - b = c`。这个式子的读法是：**从头走 `a` 步到达入口；从相遇点走 `c` 步（绕 `k-1` 整圈之后）也到达入口。** 两者速度都是 1 格/步，所以同时出发、同时到达——第一次重合的位置就是入口：

```c
struct ListNode *detect_cycle(struct ListNode *head)
{
    struct ListNode *slow = head;
    struct ListNode *fast = head;

    while (fast != NULL && fast->next != NULL) {
        slow = slow->next;
        fast = fast->next->next;
        if (slow == fast) {        /* 第一阶段：确认有环并拿到相遇点 */
            struct ListNode *finder = head;
            while (finder != slow) { /* 第二阶段：同速前进，必在入口相遇 */
                finder = finder->next;
                slow = slow->next;
            }
            return finder;
        }
    }
    return NULL; /* fast 走到 NULL：无环 */
}
```

三个容易想错的点：

1. **`k` 不必是 1。** 当 `a` 很大、环很短时 `fast` 会多绕好几圈，但结论 `a ≡ c (mod L)` 不变，所以第二阶段照样成立。
2. **`c = 0` 的退化情况不用特判。** 若相遇点恰好是入口（`a` 是 `L` 的倍数时会发生），第二阶段一开始 `finder` 和 `slow` 差 `a` 步，走 `a` 步后 `slow` 绕回入口，正好重合。
3. **`slow` 与 `finder` 要用两个变量。** 直接把 `slow = head` 再往前走会丢掉相遇点信息；虽然"从头走 `a` 步"的版本也能写对，但复用 `slow` 更容易写错。

复杂度：时间 O(n)（`slow` 至多走 `a + b < 2n` 步），空间 O(1)。用哈希表记录访问过的结点是 O(n) 空间的另一解，面试时可以先说它，再说 Floyd 把它降到 O(1)——这才是这道题想考的东西。

## 5. 合并与删除倒数第 N：给结果链钉一根尾巴

### 5.1 合并两条有序链（LC 21）

归并排序的 `merge` 步骤。与数组版唯一的区别：链表版不需要额外数组，改 `next` 就能把结点"搬"到新链上，空间 O(1)。

```c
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
    tail->next = (a != NULL) ? a : b; /* 剩下那半条整段挂上，O(1) */
    return dummy.next;
}
```

不变量：**`dummy.next` 到 `tail` 是已排好的前缀，`a`、`b` 各是两条链未取部分的头**。三个易错点：

- `tail` 每次必须前进（`tail = tail->next`），漏了就会反复覆盖同一个位置，结果链只剩一个结点。
- 循环结束后剩下的那半条**整段挂上**，不要再用 `while` 一个个搬——它本来就有序，整段挂是 O(1)，这也是这题"不额外开空间"的关键。
- 用 `<=` 而不是 `<`：相等时先取 `a`，合并结果稳定；如果题目要求"相等时交替"或"先取 b"，改这一处即可。

### 5.2 删除倒数第 N 个（LC 19）

要求"一趟扫描"。做法是让 `fast` 先走，使 `fast` 与 `slow` 之间隔 `n` 个结点；然后两者同步前进，`fast` 越过尾结点时 `slow` 正好停在**待删结点的前驱**上。

```c
struct ListNode *remove_nth_from_end(struct ListNode *head, int n)
{
    struct ListNode dummy;
    dummy.val = 0;
    dummy.next = head; /* dummy 是"第 0 个"，删真头时不必特判 */

    struct ListNode *fast = &dummy;
    struct ListNode *slow = &dummy;

    for (int i = 0; i <= n; i++) { /* fast 先走 n + 1 步 */
        fast = fast->next;
    }
    while (fast != NULL) { /* 再一起走，直到 fast 越过尾结点 */
        fast = fast->next;
        slow = slow->next;
    }

    struct ListNode *dead = slow->next;
    slow->next = dead->next;
    free(dead);
    return dummy.next;
}
```

为什么是 `n + 1` 步而不是 `n` 步？因为 `slow` 要停在**前驱**，而 `dummy` 在真头之前一格。列举两个边界：

- `n = 1`（删尾）：`fast` 走 2 步到第 2 个结点，同步走到 `fast` 停在第 `len` 个（尾结点）时，`slow` 停在 `len - 1`，即尾结点前驱。✅
- `n = len`（删头）：`fast` 走 `len + 1` 步到 `NULL`，`while` 一次都不执行，`slow` 仍停在 `dummy`，删的是 `dummy.next`，返回 `dummy.next` 自动变成原来的第二个结点。✅

若只走 `n` 步，`slow` 会停在待删结点本身，就需要另存前驱，删头时还得特判——这正是 dummy 省掉的那段代码。

## 6. 内存管理与易错点

链表的 bug 不分布在算法层，全集中在"指针指向谁""什么时候能释放"这两件事上。按发生率排序：

**1. 改链前没存后继（丢链）。** `p->next = q;` 之后再读 `p->next` 拿到的是 `q`，原来的后继彻底失联——既走不过去，也 `free` 不掉。任何"改 `next` 之前还要用旧 `next`"的场合，第一行必须是 `struct ListNode *next = p->next;`。

**2. 丢了头指针（泄漏）。** `head = head->next;` 之后再想释放原来的头就没机会了，ASan 的 LeakSanitizer 会在进程退出时报 `Direct leak`。链表是"只有前驱知道后继"的单向结构，任何结点一旦失去唯一入口就是永久泄漏。

**3. `free` 之后继续用（use-after-free）。** 这是最常见的一种。错误写法：

```c
for (struct ListNode *p = head; p != NULL; p = p->next) { /* 错 */
    free(p);
}
```

`free(p)` 之后再读 `p->next` 是 UAF，ASan 报 `heap-use-after-free`。正确写法是先把 `next` 复制出来：

```c
struct ListNode *p = head;
while (p != NULL) {
    struct ListNode *next = p->next; /* 先存，再释放 */
    free(p);
    p = next;
}
```

**4. 环形链表用上面的循环释放会死循环。** 有环时"沿着 `next` 走到 `NULL`"永远走不到。要么先断环（`tail->next = NULL`），要么另记已访问结点。这也是 `ch03_list.c` 里造环测试的收尾动作：`tail->next = NULL; list_free(l);`。

**5. dummy 结点被 `free`。** 栈上的 dummy 不能 `free`，`free(&dummy)` 是 UB（ASan 会报 `attempting free on address which was not malloc()-ed`）。堆上的 dummy 则必须 `free`，且要先 `free` 它指向的链。一句话：**dummy 在哪分配，就在哪释放**。

**6. 返回局部变量的地址。** `return &dummy;` 是悬空指针。返回的必须是 `dummy.next`（一个堆上结点的地址）或新头指针。

**7. 接口约定不统一。** 同一个文件里有的函数返回新头、有的改 `**head`，调用点很容易漏赋值。写完先自查一遍：每个可能改头的函数，调用点是否都"接住了"返回值。

`ch03_list.c` 里所有测试都在 `-fsanitize=address,undefined` 下跑过，覆盖了空链表、单结点、`n == 长度`、无环返回 `NULL`、单结点自环、入口在尾结点这几种边界。链表代码的指针错误用眼睛看不出来，让 sanitizer 跑一遍比检查半小时有效。

## LeetCode 实战

下面四题的函数名用的是本仓库风格（`snake_case`）。提交到 LeetCode 时改成平台给的名字即可：`reverse_list` → `reverseList`、`merge_two_lists` → `mergeTwoLists`、`remove_nth_from_end` → `removeNthFromEnd`、`detect_cycle` → `detectCycle`。四份代码都在 `examples/ch03_list.c` 里跑过断言。

### LC 206 · 反转链表（简单）

**题意**：给单链表头结点 `head`，反转整条链并返回新的头。

**思路**：三指针迭代。`prev` 是已反转部分的头，`cur` 是未反转部分的头，`next` 暂存后继。每轮把 `cur` 从原链摘下、头插到 `prev` 前面，然后三个指针依次前移。循环不变量见第 3 节。

**复杂度**：时间 O(n)，每个结点恰好访问一次；空间 O(1)。递归写法时间同为 O(n)，但栈空间 O(n)。

```c
struct ListNode {
    int val;
    struct ListNode *next;
};

struct ListNode *reverseList(struct ListNode *head)
{
    struct ListNode *prev = NULL;
    while (head != NULL) {
        struct ListNode *next = head->next; /* 1. 先保住后继 */
        head->next = prev;                  /* 2. 反向指回前驱 */
        prev = head;                        /* 3. 前驱与当前各前进一格 */
        head = next;
    }
    return prev;
}
```

**易错点**：

- 把第 1、2 行写反：`head->next = prev` 之后 `head->next` 已经是 `prev`，`next` 拿到的不是原后继，链直接断。
- 返回 `head` 而不是 `prev`：循环结束时 `head == NULL`，返回 `NULL` 会丢掉整条链，LeetCode 报 `[]`。
- 忘了 `prev` 的初值是 `NULL`：新尾的 `next` 必须是 `NULL`，否则遍历新链时越界。
- 空链表、单结点无需特判，循环天然处理——**不要**加 `if (head == NULL) return NULL;` 之外的额外分支。

### LC 21 · 合并两个有序链表（简单）

**题意**：给两条升序链表 `list1`、`list2`，把它们合并成一条升序链表并返回头结点，要求原地改链（不新建结点）。

**思路**：dummy + `tail`。每次比较两个头，把较小的那个结点接到 `tail` 后面，然后该链前进一格；某条链走空后，把另一条整段挂到 `tail->next`。

**复杂度**：时间 O(m + n)，每个结点只被接一次；空间 O(1)（只用了 dummy 和三个指针，**没有新建结点**，所以不需要也不能 `free` 任何结点）。

```c
struct ListNode {
    int val;
    struct ListNode *next;
};

struct ListNode *mergeTwoLists(struct ListNode *list1, struct ListNode *list2)
{
    struct ListNode dummy;
    dummy.val = 0;
    dummy.next = NULL;

    struct ListNode *tail = &dummy;
    while (list1 != NULL && list2 != NULL) {
        if (list1->val <= list2->val) {
            tail->next = list1;
            list1 = list1->next;
        } else {
            tail->next = list2;
            list2 = list2->next;
        }
        tail = tail->next;
    }
    tail->next = (list1 != NULL) ? list1 : list2;
    return dummy.next;
}
```

**易错点**：

- 漏掉 `tail = tail->next;`：每次都覆盖 `dummy` 的后继，最后只剩一个结点。
- 忘了收尾的 `tail->next = ...`：剩下那半条整段丢失（也是泄漏），结果链被截断。
- 用 `<` 而不是 `<=` 不影响正确性，但会改变相等元素的相对次序；要稳定就写 `<=`。
- 用 `malloc` 复制结点也能过题，但那是 O(m + n) 空间，且原链要另外释放——题目要的原地合并没有做到。

### LC 19 · 删除链表的倒数第 N 个结点（中等）

**题意**：给链表头和整数 `n`（保证 `1 ≤ n ≤ 长度`），删除倒数第 `n` 个结点，返回新的头。

**思路**：dummy + 快慢指针固定间距。`fast` 先从 `dummy` 走 `n + 1` 步，此时 `fast` 与 `slow` 相隔 `n` 个结点；两者同步前进，`fast` 走到 `NULL` 时 `slow` 正好是待删结点的前驱。删除后返回 `dummy.next`。

**复杂度**：时间 O(L)，L 为链表长度，只扫一遍；空间 O(1)。

```c
struct ListNode {
    int val;
    struct ListNode *next;
};

struct ListNode *removeNthFromEnd(struct ListNode *head, int n)
{
    struct ListNode dummy;
    dummy.val = 0;
    dummy.next = head;

    struct ListNode *fast = &dummy;
    struct ListNode *slow = &dummy;

    for (int i = 0; i <= n; i++) { /* fast 先走 n + 1 步 */
        fast = fast->next;
    }
    while (fast != NULL) {
        fast = fast->next;
        slow = slow->next;
    }

    struct ListNode *dead = slow->next;
    slow->next = dead->next;
    free(dead);
    return dummy.next;
}
```

**易错点**：

- `fast` 只走 `n` 步：`slow` 会停在待删结点上，拿不到前驱；若还照写 `slow->next = slow->next->next`，删的是倒数第 `n-1` 个。
- 不用 dummy、直接让 `fast = head` 走 `n` 步：删头（`n == 长度`）时 `fast` 走成 `NULL`，`while` 里立刻解引用空指针；或者必须为删头写特判。
- 忘了 `free(dead)`：LeetCode 不管内存，但本地 ASan 会报泄漏；面试时被追问"内存谁负责"就答不上来。
- `n` 由题目保证合法，所以 `fast` 走 `n + 1` 步不会越界；自己封装接口时应校验 `1 ≤ n ≤ len`，本章示例用 `CHECK(fast != NULL)` 兜住。

### LC 142 · 环形链表 II（中等）

**题意**：给链表头，若链表有环，返回入环的第一个结点；无环返回 `NULL`。要求空间 O(1)。

**思路**（Floyd，完整推导见第 4.2 节）：

1. 用快慢指针判环（这就是 LC 141）。`fast` 每步 2 格、`slow` 每步 1 格，若有环必相遇，否则 `fast` 先到 `NULL`。
2. 相遇后，把 `finder` 放到 `head`，与 `slow` 一起每步 1 格前进；`finder == slow` 时的结点就是入口。

为什么第 2 步成立：设头到入口为 `a`、入口到相遇点为 `b`、环长为 `L`，则 `slow` 走了 `a + b`、`fast` 走了 `a + b + kL`，且 `2(a + b) = a + b + kL`，所以 `a = kL - b = (k - 1)L + (L - b) = (k - 1)L + c`，即"从头走 `a` 步"与"从相遇点走 `c` 步"到达同一个结点（入口）。同速前进，先重合的位置就是入口。

**复杂度**：时间 O(n)（第一阶段 `slow` 至多 `a + b < 2n` 步，第二阶段至多 `a < n` 步）；空间 O(1)。

```c
struct ListNode {
    int val;
    struct ListNode *next;
};

struct ListNode *detectCycle(struct ListNode *head)
{
    struct ListNode *slow = head;
    struct ListNode *fast = head;

    while (fast != NULL && fast->next != NULL) {
        slow = slow->next;
        fast = fast->next->next;
        if (slow == fast) { /* 有环，slow 是相遇点 */
            struct ListNode *finder = head;
            while (finder != slow) {
                finder = finder->next;
                slow = slow->next;
            }
            return finder;
        }
    }
    return NULL; /* 无环 */
}
```

**易错点**：

- 第二阶段把 `slow` 重置成 `head` 后**两个都走**，写成了 `while (slow != fast) slow = slow->next;`（只动一个）——死循环。
- 循环条件写成 `fast->next != NULL && fast->next->next != NULL` 却仍访问 `fast->next->next`：长度偶数时 `fast->next` 为 `NULL`，越界。
- 用 `while (fast != slow)` 在第二阶段：若入口就是头，`finder` 一开始就等于入口但 `slow` 还在环内，逻辑上要靠"走 `a` 步后重合"兜住；写成 `while (finder != slow)` 才对，别把 `fast` 也牵扯进来。
- 把"相遇点"当成"入口"返回：`slow` 是相遇点，入口在它前面 `c` 步。
- 用哈希表能过题但空间 O(n)，不满足进阶要求；面试时先讲哈希再讲 Floyd 并说明 trade-off，是加分项。

## 复杂度账本

n 为结点数，m 为第二条链长度，L 为环长：

| 操作 | 时间 | 空间 | 说明 |
| --- | --- | --- | --- |
| 访问第 i 个结点 | O(i) | O(1) | 只能从头走，没有地址乘法 |
| 头插 / 头删 | O(1) | O(1) | 改 1~2 个指针；头删要返回新头 |
| 尾插（无尾指针） | O(n) | O(1) | 要走到最后一个结点 |
| 尾插（维护 tail） | O(1) | O(1) | 但删尾仍 O(n)，需要前驱 |
| 已知前驱删除 | O(1) | O(1) | `prev->next = prev->next->next` |
| 已知结点删除（单链表） | O(n) | O(1) | 必须找前驱；双向链表才是 O(1) |
| 按值查找 | O(n) | O(1) | 线性扫描 |
| 求长度 | O(n) | O(1) | 除非另存 `len` 字段 |
| 遍历 / 打印 | O(n) | O(1) | 每结点一次访存 |
| LC 206 反转（迭代） | O(n) | O(1) | 三指针，每结点一次改链 |
| LC 206 反转（递归） | O(n) | O(n) | 调用栈深度 = 结点数 |
| LC 21 合并 | O(m + n) | O(1) | 原地改链，不新建结点 |
| LC 19 删除倒数第 n | O(n) | O(1) | 一趟扫描，固定间距 |
| LC 141 判环 | O(n) | O(1) | 相对速度 1，至多 L 步相遇 |
| LC 142 找入口 | O(n) | O(1) | 两阶段，各至多 n 步 |
| 快慢找中点 | O(n) | O(1) | `fast` 走 2 格 |
| 链表归并排序 | O(n log n) | O(log n) | 递归版栈空间；迭代版可 O(1) |
| 双向链表已知结点删除 | O(1) | O(1) | 改两条链，需额外 `prev` 指针 |
| 数组对照：访问 / 头插 | O(1) / O(n) | — | 链表恰好把这组代价对调 |

## 自测

1. `remove_value` 写成 `struct ListNode *f(struct ListNode *head, int v)` 且 `head->val == v` 时不返回新头，只做 `head = head->next; free(old);`，会发生什么？
   <details><summary>答案</summary>

   `head` 是形参（副本），改它不影响调用者的变量。调用者的 `head` 仍指向已被 `free` 的结点，下一次访问就是 use-after-free；同时新头只有函数内部知道，返回后泄漏。这正是"返回新头"或"收 `**head`"这两种约定存在的原因。

   </details>

2. dummy 结点放栈上和放堆上，代码上各要改什么？本章的 `merge_two_lists` 返回 `dummy.next`，为什么不是 `&dummy`？
   <details><summary>答案</summary>

   栈上只需一个局部结构体，不需要 `malloc`/`free`，函数返回后自动失效——所以不能返回 `&dummy`（悬空指针），只能返回它指向的堆结点 `dummy.next`。堆上要 `malloc`，用完 `free(dummy)`，还得先释放它指向的链。

   </details>

3. 反转链表时把 `next = head->next;` 挪到 `head->next = prev;` 之后，`1 -> 2 -> 3` 会变成什么？
   <details><summary>答案</summary>

   第一轮：`head->next = prev`（`NULL`）把 `1 -> 2` 断成 `1 -> NULL`，此时再读 `head->next` 得到 `NULL` 而不是 `2`。`next` 变成 `NULL`，循环结束，`prev` 停在 `1`，结果是单结点 `1`，`2 -> 3` 整段泄漏。链在第 1 步就丢了。

   </details>

4. Floyd 判环里如果 `fast` 每步走 3 格而不是 2 格，还能用"相遇后从头同速前进"找入口吗？
   <details><summary>答案</summary>

   不能直接用。原推导依赖 `2(a + b) = a + b + kL`，速度比 3 时会得到 `3(a + b) = a + b + kL`，于是 `a + b = kL / 2`，`a` 与 `c` 不再同余，第二阶段"同速前进在入口相遇"的结论失效。判环（是否有环）仍然成立——相对速度 2 与环长未必互素，但在有限环上依然会相遇；只是找入口要另想公式。教科书结论是"速度差为 1，必相遇"，找入口的推导则专门依赖 2 倍速。

   </details>

5. LC 19 里 `n == 长度` 时，`fast` 走 `n + 1` 步到达 `NULL`，`while` 循环一次都不执行。此时 `slow` 停在哪里，`dead` 是哪个结点，返回什么？
   <details><summary>答案</summary>

   `slow` 仍停在 `dummy`（一步未动），`dead = dummy.next` 是原来的头结点，`slow->next = dead->next` 让 `dummy.next` 指向第二个结点，返回 `dummy.next` 就是新头。若链表只有一个结点（`n == 1 == 长度`），返回 `NULL`，`list_free(NULL)` 是合法的空操作。

   </details>

## 延伸

- 本章只覆盖单链表。双向链表每个结点多一个 `prev`，已知结点删除降到 O(1)，是 LRU 缓存（LC 146：哈希表 + 双向链表）的基础；循环链表让尾结点指回头，约瑟夫环、轮转调度都用它。
- Linux 内核的 `list_head` 是"侵入式链表"：把 `next`/`prev` 塞进业务结构体里，用 `container_of` 从成员地址反推结构体地址，这样一套链表代码能服务任意类型，且不需要为每个类型写一遍。
- 链表排序：归并排序天然适合链表（合并只需改指针，O(1) 额外空间），快排因为无法随机访问而退化。LC 148 就是"快慢找中点 + 合并"的组合，正好是本章第 4、5 节的拼装。
- 跳表（skip list）用多层索引把查找从 O(n) 降到期望 O(log n)，是 Redis 有序集合的底层结构之一；理解它最好的入口就是"链表只能顺序走"这个痛点。
- 工程上的链表很少裸用 `malloc`：结点大小固定、数量可控时，用内存池/arena 一次分配一大块再切成结，既省掉每次分配的开销，也让缓存更友好。这也解释了为什么"链表插入是 O(1)"在真实程序里常常打不过数组。
- 下一章：栈与队列。链表是它们最自然的实现之一（链栈、链队列），而"只在一端插入删除"的限制会把本章的指针操作压缩成两三个固定动作。
