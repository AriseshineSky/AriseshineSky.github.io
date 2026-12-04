# 10 · 函数指针：把函数当作数据

**一句话：** 函数也有地址，存进指针、传进参数、放进数组，通用算法就能复用同一份代码。

> 讲义：[10-function-pointers.md](https://github.com/courses-at-nju-by-hfwei/cpl-lectures/blob/main/2024-6/10-function-pointers/10-function-pointers.md)（2024 秋季公开版讲义；2026 版在飞书，本节对应讲义有此章但 2026 未单列视频）
> 专栏：[CPL 2026 · C 语言程序设计基础](/learning/cpl/)

## TL;DR

- 函数名在表达式里转换成“指向函数的指针”，`f` 与 `&f` 的值相同，`(*f)(x)` 和 `f(x)` 等价。
- 声明 `int (*cmp)(const void *, const void *)` 中 `(*cmp)` 的括号不能省，省掉就变成“返回指针的函数”。
- `typedef` 是让函数指针类型可读的主要手段：`typedef int (*CmpFn)(const void *, const void *);`
- `qsort` / `bsearch` 用函数指针把“比较规则”外置：数据用 `void *` + 元素大小 + 元素个数描述。
- 函数指针只能解引用和比较相等，不能做算术；`f + 1` 非法。

## 1. 函数名是什么

程序里的函数编译后占据一段机器码，入口有地址。C 规定：函数指示符（function designator）出现在表达式中时，除 `sizeof` 和一元 `&` 的操作数外，都转换成指向该函数的指针。

```c
int square(int x) { return x * x; }

int (*p)(int) = square;   /* 等价于 = &square */
printf("%d\n", (*p)(5));  /* 25，等价于 p(5) */
printf("%d\n", p == square);  /* 1 */
```

`*p` 得到函数指示符，随后又转换回指针，所以 `(*p)(5)` 和 `p(5)` 都是合法调用。`sizeof(square)` 在标准 C 里非法，函数类型没有大小；`sizeof p` 才是指针大小。

把函数当数据（first-class citizen）的意义在于：调用者可以把“做什么”延迟到运行时决定，而“怎么遍历、怎么划分区间”这类骨架只写一次。讲义用 `integrate.c`、`sort.c`、`bsearch.c` 三个程序演示同一个模式：算法接受一个函数参数。

## 2. 声明与 `typedef`

`decl.c` 的主题就是读声明。规则：从标识符出发，先向右结合，再向左，括号改变顺序。

| 声明 | 读法 |
|---|---|
| `int *f(int);` | 函数，收 `int`，返回 `int *` |
| `int (*f)(int);` | 指针，指向“收 `int` 返回 `int`”的函数 |
| `int (*f[3])(int);` | 3 个元素的数组，元素是函数指针 |
| `void (*f)(void);` | 指针，指向不收参数、不返回值的函数 |

`*f` 必须先和 `f` 结合，而 `[]`、`()` 的优先级高于 `*`，所以指向函数的指针必须写括号。声明里形参名可省：`int (*)(int)` 已是完整类型，可以出现在 `sizeof` 之外的类型位置。

```c
typedef int (*BinOp)(int, int);
typedef void (*Callback)(void *);

BinOp add = NULL;
int apply(BinOp op, int a, int b) { return op(a, b); }
```

`typedef` 定义的是类型别名，不是新类型，与直接用原类型完全兼容。有了别名，函数指针作形参、作结构体成员、作数组元素都不再难读。函数指针类型还允许写成 `int (BinOp)(int, int)` 这种“函数类型别名”，但更常见的仍是“指针类型别名”。

## 3. 把函数当参数：数值积分

讲义给的定积分近似：

$$\int_a^b f(x)\,\mathrm{d}x \approx \sum_{i=0}^{n-1} f(x_i)\frac{b-a}{n},\qquad x_i = a + \frac{b-a}{n} i$$

被积函数 `f` 是唯一的变量部分，抽成参数后，求积分的代码只写一遍：

```c
#include <math.h>

double integrate(double (*f)(double), double a, double b, int n) {
  double h = (b - a) / n;
  double sum = 0.0;
  for (int i = 0; i < n; i++)
    sum += f(a + h * i) * h;
  return sum;
}

double square(double x) { return x * x; }

int main(void) {
  printf("%f\n", integrate(square, 0.0, 1.0, 1000)); /* ≈ 0.333 */
  printf("%f\n", integrate(sin, 0.0, 3.14159265358979, 1000)); /* ≈ 2 */
  return 0;
}
```

`integrate` 不知道也不关心被积函数是什么，它只按契约调用：收一个 `double`，返回一个 `double`。类型不匹配时编译器会报错或警告，这是函数指针相对 `void *` 的优势——调用约定在类型里。

## 4. 回调排序：`qsort`

`qsort` 的签名是

```c
void qsort(void *base, size_t nmemb, size_t size,
           int (*compar)(const void *, const void *));
```

它只知道“起始地址、元素个数、每个元素多少字节”，交换元素时按字节搬 `size` 个。比较两个元素的办法由调用者提供：`compar` 返回负数、零、正数，分别表示第一个小于、等于、大于第二个。

```c
#include <stdio.h>
#include <stdlib.h>

int cmp_int(const void *a, const void *b) {
  int x = *(const int *)a;
  int y = *(const int *)b;
  return (x > y) - (x < y);
}

int main(void) {
  int a[] = {3, 1, 4, 1, 5, 9, 2, 6};
  size_t n = sizeof a / sizeof a[0];
  qsort(a, n, sizeof a[0], cmp_int);
  for (size_t i = 0; i < n; i++) printf("%d ", a[i]);
  putchar('\n');
  return 0;
}
```

`(x > y) - (x < y)` 不会溢出，比 `x - y` 安全：两个 `int` 相减可能越界。形参必须精确匹配 `const void *` 才能直接传；写成 `const int *` 会类型不兼容。排序字符串表时比较函数里用 `strcmp`，且要比较 `char *const *` 指向的内容，返回 `strcmp(*(char *const *)a, *(char *const *)b)`。

`qsort` 不稳定，相等元素的相对次序不保证。要稳定排序得自己写归并排序，或把原始下标作为第二关键字。

## 5. `bsearch`：同一个回调，另一种算法

```c
void *bsearch(const void *key, const void *base, size_t nmemb, size_t size,
              int (*compar)(const void *, const void *));
```

`bsearch` 在已排序数组里二分查找，返回指向匹配元素的 `void *`，找不到返回 `NULL`。指针不能直接赋给 `int *`，要显式转换：

```c
int key = 4;
int *hit = bsearch(&key, a, n, sizeof a[0], cmp_int);
if (hit != NULL) printf("found %d at %td\n", *hit, hit - a);
```

`compar` 的第一个参数始终是 `&key`，第二个是数组元素，所以比较函数的参数顺序有语义。`bsearch` 要求数组已按同一个 `compar` 排好序；用 `cmp_int` 排序却用另一个规则查找，结果未定义。

代价是 `void *` 丢掉了类型：编译器无法检查 `size` 与实际元素类型是否一致。`size` 写错不会报错，只会读到越界或错位的数据，这是这类通用接口的固有风险。

## 6. 函数指针数组与分派

一组签名相同的操作可以放进数组，用下标代替 `switch`：

```c
double f1(double x) { return x + 1; }
double f2(double x) { return x * x; }
double f3(double x) { return x / 2; }

double (*ops[3])(double) = {f1, f2, f3};
double run(int op, double x) { return ops[op](x); }
```

初始化器里的 `f1` 同样经历函数到指针的转换。数组元素可以重新赋值，所以运行时能替换实现。这也是回调表的雏形：结构体里放一组函数指针，就是 C 里的“虚函数表”。

函数指针之间只有相等比较有意义；标准不保证函数地址的大小与 `void *` 相同，把函数指针存进 `void *` 不是可移植做法。`dlsym` 之类的接口需要额外转换，属于 POSIX 扩展，不在标准 C 内。

### 关键代码 / 命令

```bash
gcc -std=c17 -Wall -Wextra -Wpedantic integrate.c -lm -o integrate
gcc -std=c17 -Wall -Wextra -Wpedantic sort.c -o sort
```

`-Wpedantic` 会拦住把函数指针赋给 `void *` 这类非标准写法。

## 自测

1. `int (*f)(int)` 和 `int *f(int)` 有什么区别？
   <details><summary>答案</summary>

   前者是变量 `f`，类型为“指向 `int(int)` 函数的指针”；后者是函数声明，`f` 收 `int` 返回 `int *`。前者可以重新赋值指向别的函数，后者是函数本身。

   </details>

2. 为什么 `qsort` 的比较函数形参必须是 `const void *`？
   <details><summary>答案</summary>

   `qsort` 不知道元素类型，只能传元素地址，用 `const void *` 表示“只读的任意对象”。形参写成别的指针类型与函数指针类型不兼容，直接传会编译失败或告警；需要在函数内先转换成真实元素类型的指针再解引用。

   </details>

3. 用 `cmp_int` 对 `int` 数组排序后，能否用一个按降序比较的函数调用 `bsearch`？
   <details><summary>答案</summary>

   不能。`bsearch` 要求数组按传入的比较函数有序；降序比较函数在升序数组上二分，会走向错误的一半，结果未定义。

   </details>

4. `return (x > y) - (x < y);` 为什么不用 `return x - y;`？
   <details><summary>答案</summary>

   `x - y` 可能超出 `int` 范围，是有符号溢出，行为未定义。两个关系表达式的结果是 0 或 1，相减只得到 -1、0、1，不会溢出。

   </details>

5. 函数指针数组相对 `switch` 的好处和代价是什么？
   <details><summary>答案</summary>

   好处是分派表可以在运行时构造和替换，新增操作只改表；代价是没有编译期的穷尽性检查，下标越界或漏填 `NULL` 会在调用时崩溃。

   </details>

## 与实验 / 前后讲的关系

这一讲把第 09 讲的“指针可以指向任何对象”推到函数：指针类型决定解引用后的调用方式。第 11 讲的结构体里常放函数指针组成接口表，第 12 讲链表的遍历也可以接受 `void (*visit)(Node *)` 回调。实验课的调试与 ASan 部分会遇到“函数指针为空导致跳转到 0”的崩溃；多文件项目里把回调声明在头文件，是模块解耦的常规做法。