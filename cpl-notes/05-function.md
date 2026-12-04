# 05 · 函数：定义、声明与按值传递

**一句话：** 把程序拆成可复用的小块，并搞清实参到形参之间到底复制了什么。

> 视频：[lec5: Function](https://www.bilibili.com/video/BV1XkJa6aEEw/)
> 讲义：[5-function.md](https://github.com/courses-at-nju-by-hfwei/cpl-lectures/blob/main/2024-6/5-function/5-function.md)（2024 秋季公开版讲义；2026 版在飞书）
> 专栏：[CPL 2026 · C 语言程序设计基础](/learning/cpl/)

## TL;DR

- 函数定义给出函数体，函数声明（原型）只告诉编译器名字、参数类型和返回类型；调用点之前必须能看到声明。
- C 只有按值传递：形参是实参的副本，函数内改形参不影响调用者。
- 数组作形参时退化为指向首元素的指针，函数内 `sizeof` 得到的是指针大小，长度必须另外传。
- 要修改调用者的变量，传它的地址，形参写成 `int *`，函数里用 `*p` 读写。
- `static` 局部变量只初始化一次，生命周期贯穿整个程序，但作用域仍限于所在的块。

## 1. 定义、声明与 return

讲义用 `game-of-life.c` 和 `leap.c` 演示为什么要把代码拆成函数：重复的代码只写一遍，名字代替注释，修改时只改一处。函数定义由返回类型、函数名、形参列表和函数体组成；形参 (formal parameter) 是定义里的变量，实参 (actual argument) 是调用时传进去的表达式。

```c
#include <stdbool.h>

bool is_leap(int year) {
  return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
}
```

`return` 把值交回调用者并立即结束函数。讲义特别提到用它消除“指示变量”：二分查找里不必先设 `int found = 0;` 再在循环后判断，找到就直接 `return index;`，循环结束再 `return -1;`。判断素数的 `is_prime` 同理，发现因子就 `return 0`，跑完循环 `return 1`。

函数声明（原型）只写签名，例如 `bool is_leap(int year);`。它让编译器在调用处检查参数个数和类型。C99 起不再允许隐式声明，看不到原型就调用属于违规，编译器至少会给警告。返回类型为 `void` 的函数不返回值，可以写 `return;` 提前退出，也可以什么都不写；`stars.c` 里两种写法都出现过。形参声明了却不用时，写 `(void)arg;` 明确表示“故意不用”，可以消掉警告。

## 2. 按值传递：形参是副本

先看一个反例：

```c
void swap_bad(int a, int b) {
  int t = a;
  a = b;
  b = t;
}
```

调用 `swap_bad(x, y)` 后 `x`、`y` 不变。原因是每次调用都会建立一份新的活动记录，形参 `a`、`b` 是独立变量，初始化时复制了 `x`、`y` 的值；交换的只是副本。这个规则叫按值传递 (pass by value)，C 里没有引用传递。

要改调用者的变量，就把地址传进去：

```c
void swap(int *a, int *b) {
  int t = *a;
  *a = *b;
  *b = t;
}

int x = 1, y = 2;
swap(&x, &y);   /* x == 2, y == 1 */
```

这里传的仍然是值，只不过值是 `x` 和 `y` 的地址。形参 `a` 是“指向 int 的指针”这个副本，`*a` 通过地址访问到调用者的对象，所以写入能保留下来。讲义中 `selection-sort.c` 的 `Swap` 正是这个模式。

数组看起来像例外，其实不是：`void f(int a[])` 调用时传的是首元素地址的副本。函数通过这个地址改 `a[i]`，改的是调用者的数组元素，所以效果“传进去了”；但函数内给 `a` 重新赋值只改本地指针，不会影响调用者。

## 3. 数组作参数：退化成指针

```c
int sum(const int a[], int n) {
  int s = 0;
  for (int i = 0; i < n; i++) s += a[i];
  return s;
}

int arr[10] = {0};
printf("%zu\n", sizeof(arr));      /* 40 */
printf("%d\n", sum(arr, 10));
```

形参写成 `int a[]` 或 `int a[10]`，编译器都会把它调整成 `int *a`，方括号里的数字被忽略。所以函数内 `sizeof(a)` 在 64 位平台上打印 8，不是 40；长度必须作为另一个参数 `n` 传进来。这也是 `binary-search.c` 的签名要同时收 `const int dict[]` 和 `int len` 的原因。

`const` 修饰形参表示函数承诺不写这些元素，调用者可以放心把只读数据传进来。注意 `const int a[]` 里的 `const` 落在元素上，不是“指针不能改”。

函数不能返回局部数组的地址：局部数组在函数返回时生命周期结束，返回的指针立刻悬空。需要返回新数组时，要么由调用者传入缓冲区，要么用第 07 讲的 `malloc` 在堆上分配。

## 4. 作用域、存储期与 static

作用域 (scope) 决定名字在哪些源代码位置可见，生命周期 (storage duration) 决定对象什么时候存在。讲义列了两组：

- 块作用域：`{ }` 内定义的局部变量，出了块就不可见。
- 文件作用域：在所有函数外定义的全局变量，整个文件可见。
- 自动存储期 (automatic)：普通局部变量，进入块时创建，离开时销毁，不会自动初始化，初值是未定义的。
- 静态存储期 (static)：全局变量和 `static` 局部变量，程序启动时创建，未显式初始化则清零。

局部变量可以遮蔽同名的全局变量，讲义把这种情况叫 hidden，并明确建议避免：读代码的人很难判断某个名字指的是哪个对象。

```c
int counter(void) {
  static int c = 0;   /* 只初始化一次 */
  return ++c;
}
```

连续调用 `counter()` 会返回 1、2、3。`c` 的作用域仍然只在函数内，但存储期是静态的。文件作用域的 `static` 含义不同：它给函数或全局变量内部链接 (internal linkage)，别的源文件链接不到，用于隐藏实现细节。第 14 讲的实验课做多文件项目时会用到。

## 5. 把选择排序拆成函数

讲义用 `selection-sort.c` 展示函数调用函数：`GetMinIndex` 在一段区间里找最小元素下标，`Swap` 交换两个位置，主函数只负责循环。

### 关键代码 / 命令

```c
int GetMinIndex(const int a[], int begin, int end) {
  int min = begin;
  for (int i = begin + 1; i < end; i++) {
    if (a[i] < a[min]) min = i;
  }
  return min;
}

void Swap(int *a, int *b) {
  int t = *a;
  *a = *b;
  *b = t;
}

void SelectionSort(int a[], int n) {
  for (int i = 0; i < n - 1; i++) {
    int min = GetMinIndex(a, i, n);
    if (min != i) Swap(&a[i], &a[min]);
  }
}
```

`GetMinIndex` 用 `const`，因为它只读；`Swap` 用指针，因为它必须写回；`SelectionSort` 的 `a` 虽然没有 `const`，实际改的是元素而不是指针本身。三个函数的职责分开后，每一段都能单独测试。

## 自测

1. 为什么 `swap_bad(x, y)` 交换不了 `x`、`y`？
   <details><summary>答案</summary>

   形参是副本，函数交换的是自己栈帧里的 `a`、`b`，调用者的 `x`、`y` 从未被写入。改成收 `int *` 并传 `&x`、`&y` 才行。

   </details>

2. `void f(int a[10])` 里 `sizeof(a)` 是多少？为什么？
   <details><summary>答案</summary>

   64 位平台上是 8，即一个指针的大小。数组形参被调整为 `int *`，方括号里的 10 不参与类型，也不做边界检查。

   </details>

3. 函数里的 `static int c = 0;` 和普通 `int c = 0;` 有什么区别？
   <details><summary>答案</summary>

   普通局部变量每次进入块都重新创建，初值不确定（写了 `= 0` 则每次执行初始化）；`static` 局部变量只在程序启动时初始化一次，之后跨调用保留值，但名字仍只在函数内可见。

   </details>

4. `void` 函数里写 `return;` 和什么都不写有区别吗？
   <details><summary>答案</summary>

   没有返回值上的区别。`return;` 用于提前结束函数，例如在某个条件分支里退出；函数末尾自然结束等价于返回。

   </details>

5. 既然 C 是按值传递，为什么函数修改数组元素调用者能看到？
   <details><summary>答案</summary>

   传的是首元素地址的副本。地址指向调用者的数组，通过地址解引用写入的就是原数组；但函数内让指针指向别处，只改副本，调用者看不到。

   </details>

## 与实验 / 前后讲的关系

这一讲把第 04 讲的排序、二分查找代码从 `main` 里拆出来，形成“定义—声明—调用”的结构。第 07 讲会用指针重新解释 `Swap` 为什么必须收地址，第 10 讲把函数本身也当作可以传递的值（函数指针）。实验课第七讲的多文件项目要求把函数声明放进头文件，正是本节原型规则的工程化。