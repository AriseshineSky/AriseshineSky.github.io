# 07 · 指针与数组：7 句话

**一句话：** 用“地址 + 类型”解释指针，再用 4 + 3 句话把指针和数组的关系一次说清。

> 视频：[lec7: Pointers](https://www.bilibili.com/video/BV11pxX6tEfy/)
> 讲义：[7-pointers.md](https://github.com/courses-at-nju-by-hfwei/cpl-lectures/blob/main/2024-6/7-pointers-arrays/7-pointers.md)（2024 秋季公开版讲义；2026 版在飞书）
> 专栏：[CPL 2026 · C 语言程序设计基础](/learning/cpl/)

## TL;DR

- 指针是存放地址的变量，指针的类型决定解引用时读几个字节、指针算术走多远。
- `*p` 是左值，能出现在 `var` 能出现的任何位置，包括赋值左边。
- 表达式里数组名等价于首元素地址，但它本身不是变量，不能赋值、不能 `++`。
- `arr[i]` 等价于 `*(arr + i)`，是左值；`&arr` 与 `arr` 值相同但类型不同，`+1` 的步长也不同。
- `malloc` 在堆上分配、`free` 归还；越界、悬空指针和重复释放都是未定义行为。

## 1. 指针是内存的抽象（第 1 句）

> Pointers provide an abstraction to memory.

程序看到的不是物理内存，而是一片从 0 开始编号的地址空间。每个字节有一个地址，对象占据一段连续地址。指针把“第几个字节”变成一个可以存、可以算、可以传的值，于是函数能间接访问调用者的数据，数据结构能用地址把分散的结点串起来。

## 2. 变量有类型、值和地址（第 2 句）

> A variable has its type, value, and address.

```c
int var = 42;
int *ptr = &var;
printf("%d %d\n", var, *ptr);   /* 42 42 */
*ptr = 7;
printf("%d\n", var);            /* 7 */
```

`var` 的类型是 `int`，值是 42，地址是 `&var`。`&` 取地址，结果的类型是 `int *`；`*` 解引用，`*ptr` 就是 `var` 这个对象。指针的类型不是装饰：`int *` 解引用读 4 字节，`char *` 读 1 字节，`double *` 读 8 字节，步长也按各自类型算。

未初始化的指针里是垃圾值，解引用是未定义行为；指针不指向任何对象时赋 `NULL`，用之前判断 `if (p != NULL)`。函数返回局部变量的地址、`free` 之后继续用，都会得到悬空指针 (dangling pointer)。

## 3. 变量可以当左值或右值（第 3 句）

> A variable can be used as an lvalue or an rvalue.

左值 (lvalue) 指一个可以定位的对象，能放在赋值号左边；右值 (rvalue) 是读出来的值，只能放在右边。`var` 在 `var = 1;` 里是左值，在 `int x = var;` 里是右值。`*ptr` 也是左值，因为 `*ptr` 定位到了 `var` 那个对象：

```c
*ptr = 10;       /* 合法：写 var */
int y = *ptr;    /* 合法：读 var */
```

`&var` 的结果不是左值，`&var = ...` 没有意义；字面量 `42` 也不是左值。

## 4. 指针是存放地址的变量（第 4 句）

> A pointer is a variable that contains the address of a variable. `int *ptr = &var;` `*ptr` can occur in any context where `var` could.

K&R 的这句话是整讲的支点。指针本身也是变量，有类型、值和地址，所以存在“指向指针的指针”（第 09 讲）。`*ptr` 与 `var` 指同一个对象，凡是用 `var` 的地方都可以换成 `*ptr`：读、写、取地址 `&*ptr`（等价于 `ptr`）、传给函数。

这也解释了第 05 讲的 `Swap`：

```c
void Swap(int *a, int *b) {
  int t = *a;
  *a = *b;
  *b = t;
}
```

形参 `a`、`b` 是地址的副本，`*a` 定位到调用者的变量，写入才有效。

## 5. 表达式里数组名是首元素地址（第 5 句）

> In expressions, the name of an array is a synonym for the address of its first element.

```c
int arr[5] = {10, 20, 30, 40, 50};
int *p = arr;              /* 等价于 &arr[0] */
printf("%d\n", *p);        /* 10 */
printf("%d\n", *(p + 2));  /* 30 */
```

`arr` 在表达式里退化为 `int *`，值等于 `&arr[0]`。指针加法以元素为单位：`p + 2` 的地址比 `p` 大 `2 * sizeof(int)` 字节。

“在表达式里”有例外：`sizeof(arr)` 得到整个数组的字节数 20；`&arr` 得到“指向整个数组”的指针；用字符串字面量初始化字符数组时也不退化。除这几种情况，数组名都当首元素地址用。

`&arr` 和 `arr` 的值相同，类型不同：

```c
printf("%td\n", (char *)(arr + 1) - (char *)arr);   /* 4 */
printf("%td\n", (char *)(&arr + 1) - (char *)&arr); /* 20 */
printf("%zu %zu\n", sizeof(arr), sizeof(&arr));     /* 20 8 */
```

`arr + 1` 走一个 `int`；`&arr + 1` 的类型是 `int (*)[5]`，走一整个 5 个 `int` 的数组。

## 6. arr[i] 是左值（第 6 句）

> `arr[i]` is an lvalue.

下标运算的定义就是指针加法加解引用：`arr[i]` 等价于 `*(arr + i)`。既然 `*(arr + i)` 定位到一个元素，它当然是左值，可以赋值、可以取地址：

```c
arr[2] = 99;
printf("%d %d %d\n", arr[2], *(arr + 2), 2[arr]);  /* 99 99 99 */
```

加法可交换，所以 `2[arr]` 也合法，等价于 `*(2 + arr)`。这不是推荐写法，但能说明下标只是语法糖。`p[i]` 对任何指针都成立，`p` 不必是数组名。

## 7. 数组名不是变量（第 7 句）

> But an array name is NOT a variable. (unmodifiable lvalue)

数组名标识一块连续对象，它本身不能被重新绑定：

```c
int arr[5];
int *p = arr;
/* arr = p;   错误：数组名不可赋值 */
/* arr++;     错误：数组名不是可修改左值 */
p++;          /* 合法：p 是指针变量 */
```

`arr` 是“不可修改的左值” (unmodifiable lvalue)：能取地址、能参与运算，但不能放在赋值左边。数组的大小在定义时就固定，名字始终指同一块内存。函数形参写成 `int a[]` 后 `a` 已经是指针变量，`a++` 合法，这一点常让人误以为“数组可以改”。

## 8. 动态内存：malloc 与 free

数组长度在编译期或运行到定义处就固定。需要按输入规模分配时用堆：

### 关键代码 / 命令

```c
#include <stdlib.h>

int n = 5;
int *dyn = malloc((size_t)n * sizeof(int));
if (dyn == NULL) { /* 分配失败 */ }
for (int i = 0; i < n; i++) dyn[i] = i * i;
printf("%d\n", dyn[4]);   /* 16 */
free(dyn);
dyn = NULL;
```

`malloc(size_t size)` 返回 `void *`，C 里可以隐式转成任何对象指针，失败返回 `NULL`。`free(void *ptr)` 归还整块内存，`ptr` 必须是 `malloc`/`calloc`/`realloc` 返回的地址或 `NULL`。释放后原指针悬空，继续解引用是未定义行为；重复 `free` 也是。分配 0 字节的行为由实现定义，可能返回 `NULL` 也可能返回可释放的指针。

指针算术只在同一数组（含末尾后一个位置）内有定义，越界解引用是未定义行为。`malloc` 得到的内存不初始化，`calloc` 会清零。

## 自测

1. `int arr[5]; int *p = arr;` 中 `p + 1` 和 `arr + 1` 有什么区别？
   <details><summary>答案</summary>

   值相同，都指向 `arr[1]`。区别在 `p` 是可修改的指针变量，`arr` 是不可修改的数组名；`p++` 合法，`arr++` 非法。

   </details>

2. `sizeof(arr)`、`sizeof(&arr)`、`sizeof(arr + 0)` 分别是多少？
   <details><summary>答案</summary>

   对 `int arr[5]`：20、8、8。`sizeof(arr)` 看整个数组；`&arr` 是指针；`arr + 0` 已经退化为指针。

   </details>

3. 为什么 `&arr + 1` 比 `arr + 1` 走得远？
   <details><summary>答案</summary>

   `&arr` 的类型是 `int (*)[5]`，指向整个数组，`+1` 跨 5 个 `int`；`arr` 退化为 `int *`，`+1` 只跨 1 个 `int`。

   </details>

4. `2[arr]` 为什么合法？它等于什么？
   <details><summary>答案</summary>

   `arr[2]` 定义为 `*(arr + 2)`，加法可交换，所以 `2[arr]` 是 `*(2 + arr)`，等于 `arr[2]`。

   </details>

5. `free(p)` 之后马上 `p = NULL` 有什么好处？
   <details><summary>答案</summary>

   避免悬空指针被再次解引用或再次 `free`。置空后解引用会立即崩溃而不是悄悄读写已归还的内存，重复 `free(NULL)` 是安全的。

   </details>

## 与实验 / 前后讲的关系

这一讲把第 05 讲的“数组形参为什么能改调用者”落到地址上，也把第 04 讲 `a[r][c]` 的地址计算解释成指针算术。第 08 讲把这套规则用到以 `'\0'` 结尾的字符数组上，第 09 讲处理指针的指针和指针数组，第 12 讲链表则完全建立在“用指针串起分散对象”之上。实验课第八讲的 ASan 能直接抓出这里的越界和 use-after-free。