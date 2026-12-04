# 03 · while / do-while 与循环模式

**一句话：** 借星号金字塔、素数、二分查找、数位、选择排序和回文，归纳循环的退出条件与常见写法。

> 视频：[lec3: While/Do-while, and Array](https://www.bilibili.com/video/BV1oBad6iEWg/)
> 讲义：[3-for-a-while.md](https://github.com/courses-at-nju-by-hfwei/cpl-lectures/blob/main/2024-6/3-for-a-while/3-for-a-while.md)（2024 秋季公开版讲义；2026 版在飞书）
> 专栏：[CPL 2026 · C 语言程序设计基础](/learning/cpl/)

## TL;DR

- `while` 先判条件，可能一次都不执行；`do-while` 先执行一次再判断，适合“至少处理一位数字”。
- `break` 只跳出最内层循环；判断素数时 `i * i <= n` 才是充分条件，写成 `<` 会漏掉平方数。
- 二分查找要求数组有序，循环条件是 `low <= high`，`mid = low + (high - low) / 2` 可避免 `low + high` 溢出。
- `while (scanf("%d", &x) == 1)` 用返回值判断读入项数，输入结束返回 `EOF`。
- 选择排序每轮记录最小值下标再交换；交换必须借助临时变量，C 没有引用。

## 1. 双重 for：打印星号金字塔

外层控制行，内层控制每行的字符数。第 `i` 行先打印 `ROWS - i` 个空格，再打印 `2 * i - 1` 个星号：

```c
#include <stdio.h>

#define ROWS 5

int main(void) {
  for (int i = 1; i <= ROWS; i++) {
    for (int j = 0; j < ROWS - i; j++) {
      putchar(' ');
    }
    for (int j = 0; j < 2 * i - 1; j++) {
      putchar('*');
    }
    putchar('\n');
  }
  return 0;
}
```

`putchar` 输出单个字符，比 `printf("%c", c)` 轻。两个内层循环互不嵌套，各自独立计数，变量 `i`、`j` 的作用域都在自己的 `for` 里。写双重循环时先确定“行数”和“每行内容”，再决定内层边界，比直接试数可靠。

## 2. 素数判定与 break

### 关键代码 / 命令

素数是大于 1、且只能被 1 和自身整除的整数。最直接的判定是从 2 试到 `n - 1`，一旦找到因子就说明不是素数，可以立刻退出：

```c
int is_prime = 1;
if (number < 2) {
  is_prime = 0;
}
for (int i = 2; i * i <= number; i++) {
  if (number % i == 0) {
    is_prime = 0;
    break;
  }
}
```

标志初始化为 1，表示“先假定是素数”，找到反例再改成 0。若初始化为 0，循环里没有任何地方把它改回 1，结果永远是“不是素数”。`break` 只跳出当前这层 `for`，不影响外层。

上界用 `i * i <= number` 而不是 `i < number`：若 `n = a × b` 且 `a <= b`，则 `a <= √n`，所以只需试到 `√n`。写成 `i * i < number` 会漏掉 `n = 9` 这类平方数，因为 `3 * 3 == 9` 不满足 `<`。对很大的 `int`，`i * i` 可能溢出，工程代码可改用 `i <= number / i` 或 `long long`。C99 起可以 `#include <stdbool.h>` 用 `bool`、`true`、`false`，本质仍是 0/1。

## 3. while / do-while：数位与二分查找

`while` 适合“不知道要循环多少次、只知道终止条件”的场景。数一个整数的位数：

```c
int count = 0;
while (value != 0) {
  count++;
  value /= 10;
}
```

`value = 0` 时循环一次都不进，答案是 0 位，这不符合直觉。改成 `do-while`：

```c
int count = 0;
do {
  count++;
  value /= 10;
} while (value != 0);
```

先执行一次，`0` 也能得到 1 位。注意 `do-while` 的 `while (...)` 后面必须有分号。

二分查找在有序数组上进行。维护 `[low, high]` 区间，每轮砍掉一半：

```c
int low = 0, high = n - 1, index = -1;
while (low <= high) {
  int mid = low + (high - low) / 2;
  if (a[mid] == key) {
    index = mid;
    break;
  }
  if (a[mid] < key) {
    low = mid + 1;
  } else {
    high = mid - 1;
  }
}
```

`index` 初始化为 `-1` 表示“没找到”，最后统一在循环外打印。`low <= high` 不能写成 `<`，否则区间只剩一个元素时不会检查。`mid` 写成 `(low + high) / 2` 在 `low`、`high` 接近 `INT_MAX` 时会溢出，`low + (high - low) / 2` 没有这个问题。若数组有重复元素，这个版本只保证找到某一个；要找最左或最右，命中后不能立刻 `break`，而要继续收缩区间。

读不定数量的整数，靠 `scanf` 的返回值控制循环：

```c
int x;
while (scanf("%d", &x) == 1) {
  /* 处理 x */
}
```

成功读入一个整数返回 1，格式不匹配返回 0，输入结束返回 `EOF`。终端里手动结束输入：Linux/macOS 按 `Ctrl+D`，Windows 按 `Ctrl+Z`，都要在行首按。

## 4. 数组上的循环：选择排序与回文

选择排序每轮在未排序区间找最小值，放到区间开头：

```c
for (int i = 0; i < n - 1; i++) {
  int min = i;
  for (int j = i + 1; j < n; j++) {
    if (a[j] < a[min]) {
      min = j;
    }
  }
  int temp = a[i];
  a[i] = a[min];
  a[min] = temp;
}
```

外层只走到 `n - 2`，因为最后一个元素自然就位。交换三步不能省：`a[i] = a[min]; a[min] = a[i];` 会把两个位置都覆盖成同一个值。比较次数约为 `n(n-1)/2`，时间复杂度 O(n²)，但交换次数最多 `n-1` 次。

回文判断用两个下标从两端向中间靠：

```c
char s[21];
scanf("%20s", s);
int left = 0, right = (int) strlen(s) - 1;
int is_palindrome = 1;
while (left < right) {
  if (s[left] != s[right]) {
    is_palindrome = 0;
    break;
  }
  left++;
  right--;
}
```

`%20s` 限制最多读 20 个字符，给 `'\0'` 留位置。`strlen` 返回 `size_t`，是无符号类型，直接减 1 再和 `0` 比较可能下溢，所以转成 `int`。讲义还提到逗号表达式，例如 `left++, right--`，它从左到右求值并返回最后一个表达式的值，适合放在 `for` 的迭代部分，但不要滥用。

## 自测

1. 判断 9 是否为素数时，循环条件写成 `i * i < number` 会得到什么结果？为什么？
   <details><summary>答案</summary>

   会把 9 误判为素数。试到 `i = 3` 时 `3 * 3 == 9`，不满足 `<`，循环提前结束，没有检查到因子 3。应写 `<=`。

   </details>

2. `while` 和 `do-while` 在 `value = 0` 时统计位数，结果分别是什么？
   <details><summary>答案</summary>

   `while` 版本得到 0，循环体一次都不执行；`do-while` 版本得到 1，因为先执行一次再判断。

   </details>

3. 二分查找的数组必须满足什么条件？把 `low <= high` 改成 `low < high` 会漏掉什么情况？
   <details><summary>答案</summary>

   必须按升序（或降序）有序。改成 `<` 后，当区间只剩一个元素时循环不执行，可能漏掉目标正好是那个元素的情况。

   </details>

4. `while (scanf("%d", &x) == 1)` 在输入 `12 abc` 时怎样结束？返回什么？
   <details><summary>答案</summary>

   读到 12 后下一次遇到 `abc`，`%d` 匹配失败，`scanf` 返回 0，循环条件为假，循环结束。`abc` 留在输入缓冲区里。

   </details>

5. 选择排序中交换两个元素为什么不能直接写 `a[i] = a[min]; a[min] = a[i];`？
   <details><summary>答案</summary>

   第一条赋值已经把 `a[i]` 的旧值覆盖，第二条再把同一个值写回 `a[min]`，两个位置都变成原来的 `a[min]`。必须先用临时变量保存 `a[i]`。

   </details>

## 与实验 / 前后讲的关系

这一讲把第 02 讲的 `for` 扩展成完整的循环工具箱：计数循环、条件循环、至少执行一次的循环，以及 `break` 提前退出。第 04 讲会用这些工具写生命游戏、归并和插入排序，其中双重循环和边界判断会再次出现。实验课第四讲“不定行输入”直接对应 `while (scanf(...) == 1)` 和 `EOF`；实验课第五讲会用这里的素数、二分、排序作为复杂度分析样本。调试时优先检查循环边界和 `break` 的作用范围，能解决大部分死循环与漏算问题。