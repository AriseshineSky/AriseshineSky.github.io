# 06 · 数据类型：宽度、溢出与精度

**一句话：** 类型规定了值域和可做的运算，而宽度有限这件事会在溢出和浮点误差里露出牙齿。

> 视频：[lec6: Data Types](https://www.bilibili.com/video/BV1XmxT6CEW5/)
> 讲义：[6-data-types.md](https://github.com/courses-at-nju-by-hfwei/cpl-lectures/blob/main/2024-6/6-data-types/6-data-types.md)（2024 秋季公开版讲义；2026 版在飞书）
> 专栏：[CPL 2026 · C 语言程序设计基础](/learning/cpl/)

## TL;DR

- 变量的类型决定它能取哪些值、能做哪些运算；`int`、`long` 的宽度由实现决定，不要写死。
- 无符号运算不会“溢出”，而是按 \(2^N\) 取模回绕 (wrap)；有符号溢出是未定义行为 (undefined behavior)。
- 有符号和无符号混用会先把有符号值转成无符号，`-1 < 1u` 的结果是假。
- 浮点数按 IEEE 754 存储，`float` 约 6 位有效数字，`double` 约 15 位；`0.1 + 0.2 != 0.3`。
- `char` 只用来存字符，不要假设它默认有符号还是无符号。

## 1. 类型是什么

讲义把类型定义成两条：一个变量可能取值的集合，以及这些值上允许的运算。`int` 能做 `%`，`double` 不能；`double` 能表示 0.5，`int` 不能。C 的类型系统还区分对象类型和函数类型：变量、数组、指针属于对象类型，函数有函数类型。

宽度不固定是第一个坑。标准只保证 `short <= int <= long <= long long` 的相对顺序和最小范围，具体字节数由架构和 ABI 决定。在 x86-64 Linux 上实测：

```c
printf("%zu %zu %zu %zu %zu\n",
       sizeof(short), sizeof(int), sizeof(long), sizeof(long long), sizeof(void *));
/* 2 4 8 8 8 */
```

同一段代码在 32 位 Windows 上 `long` 是 4 字节。需要“恰好 32 位”时用 `<stdint.h>` 的 `int32_t`、`uint64_t`；需要表示大小或下标时用 `size_t`，它通常是 `typedef unsigned long`（64 位）或 `unsigned int`（32 位）。讲义还提到 `time_t` 这类用 `typedef` 起的名字，好处是把平台差异藏在一个地方。

`sizeof` 的结果类型就是 `size_t`，所以打印用 `%zu`。`sizeof(char)` 恒为 1，C 标准把字节定义成 `char` 的大小。

## 2. 范围、溢出与回绕

`<limits.h>` 给出每个整型的边界。32 位 `int` 的 `INT_MAX` 是 2147483647，`INT_MIN` 是 -2147483648，`UINT_MAX` 是 4294967295。

无符号整数的运算按模 \(2^N\) 计算，超出范围就回绕：

```c
unsigned u = 0;
u = u - 1;
printf("%u\n", u);        /* 4294967295 */
```

这不是错误，标准明确规定了结果。有符号整数溢出则相反：`INT_MAX + 1` 是未定义行为，编译器可以假设它不会发生，从而做出让代码“看起来坏了”的优化。判断加法是否溢出要在加之前检查，例如 `if (a > INT_MAX - b)`；不要指望溢出后的值。

混用有符号和无符号是更隐蔽的坑。通常的算术转换会把有符号操作数转成无符号：

```c
int neg = -1;
unsigned one = 1;
printf("%d\n", neg < one);        /* 0，即假 */
printf("%u\n", (unsigned)neg);    /* 4294967295 */
```

`-1` 被重解释成一个很大的无符号数，比较结果自然反了。循环里写 `for (unsigned i = n - 1; i >= 0; i--)` 会死循环，也是同一个原因。打开 `-Wall -Wextra` 时 GCC 的 `-Wsign-compare` 会提示这类比较。

## 3. 隐式转换与显式转换

讲义列了隐式转换发生的四个位置：

- 算术和逻辑表达式里，先做整值提升 (integer promotion)：`char`、`short`、`bool` 先提升到 `int`（或 `unsigned int`），再按“通常算术转换”统一类型。
- 定义初始化和赋值时，右边转成左边的类型。
- 函数调用时，实参转成形参的类型。
- 函数返回时，返回值转成声明的返回类型。

收窄转换 (narrowing conversion) 最危险：`double d = 3.9; int i = d;` 得到 3，小数部分直接丢掉；把大的 `long` 塞进 `short` 结果由实现定义。需要明确表达“我知道会转换”时用强制转换 `(type)expression`，但转换本身不会做范围检查：

```c
double d = 3.9;
int i = (int)d;      /* 3 */
```

强制转换只是让编译器闭嘴，不改变位模式也不保证值合法。浮点转整数时，值超出目标类型范围同样是未定义行为。

## 4. 浮点数：IEEE 754 与精度

`float`、`double`、`long double` 按 IEEE 754 存储：符号位、指数位、尾数位。单精度 24 位有效位，约 6 位十进制数字（`FLT_DIG == 6`）；双精度 53 位，约 15 位（`DBL_DIG == 15`）。这解释了为什么大整数在 `float` 里会丢精度，也解释了下面这段：

```c
double a = 0.1, b = 0.2;
printf("%d\n", a + b == 0.3);        /* 0 */
printf("%.17g\n", a + b);            /* 0.30000000000000004 */
printf("%.17g\n", 1.0 / 3.0);        /* 0.33333333333333331 */
```

0.1、0.2、0.3 在二进制里都是无限循环小数，只能存近似值，相加后的舍入结果与字面量 `0.3` 的近似值不相等。比较浮点数要用容差：

```c
#include <math.h>
if (fabs(a - b) < 1e-9) { /* 视为相等 */ }
```

`<float.h>` 还定义了 `DBL_EPSILON`，表示 1.0 与下一个可表示 double 之间的间距。讲义提到次正规数 (subnormal)：指数位全 0 时用来表示比最小正规数还小的值，精度随之下降。浮点运算不满足结合律，`(a + b) + c` 和 `a + (b + c)` 可能不同；需要高精度求和时用 Kahan 求和之类的补偿算法。讲义的建议很直接：能不用浮点就不用，必须用时尽量调用 `math.h` 里经过验证的函数。

## 5. char 与常见写法

`char` 是 1 字节的整数类型，用来存字符编码。`'A'` 的值是 65（ASCII），`sizeof(char)` 是 1。标准没有规定 `char` 默认有符号还是无符号，所以不要把大于 127 的值塞进 `char` 再当数字用；需要明确时写 `signed char` 或 `unsigned char`。判断字符分类用 `<ctype.h>` 的 `isdigit`、`isalpha`，它们接受 `unsigned char` 的值或 `EOF`。

### 关键代码 / 命令

```c
#include <stdio.h>
#include <limits.h>
#include <float.h>

int main(void) {
  printf("INT_MAX=%d UINT_MAX=%u\n", INT_MAX, UINT_MAX);
  unsigned u = 0;
  printf("0u-1u=%u\n", u - 1);          /* 4294967295 */
  printf("-1<1u=%d\n", -1 < 1u);        /* 0 */
  printf("FLT_DIG=%d DBL_DIG=%d\n", FLT_DIG, DBL_DIG);
  printf("0.1+0.2==0.3: %d\n", 0.1 + 0.2 == 0.3);
  return 0;
}
```

编译时加 `-Wall -Wextra`，上面 `-1 < 1u` 的比较会收到警告。这类警告几乎总是指向真正的逻辑错误，不要用强制转换压掉。

## 自测

1. 为什么 `unsigned u = 0; u = u - 1;` 不是未定义行为？
   <details><summary>答案</summary>

   无符号整数的运算被标准定义为模 \(2^N\)，结果就是 `UINT_MAX`。有符号溢出才是未定义行为。

   </details>

2. `-1 < 1u` 为什么是假？
   <details><summary>答案</summary>

   比较前做通常算术转换，`int` 的 `-1` 被转成 `unsigned int`，变成 4294967295，大于 1。

   </details>

3. `double` 能精确表示 0.1 吗？为什么 `0.1 + 0.2 == 0.3` 为假？
   <details><summary>答案</summary>

   不能。0.1 的二进制展开是无限循环的，只能存最近的近似值。两个近似值相加再舍入，得到的近似值与 0.3 的近似值不相等。

   </details>

4. 32 位和 64 位平台上 `sizeof(long)` 一定相同吗？
   <details><summary>答案</summary>

   不一定。标准只保证它不小于 `int`。x86-64 Linux 的 LP64 模型里是 8，32 位 Windows 的 LLP64 模型里是 4。需要固定宽度用 `int32_t` 等。

   </details>

5. 为什么判断 `int` 加法溢出要写成 `a > INT_MAX - b`？
   <details><summary>答案</summary>

   一旦执行 `a + b` 就已经溢出，行为未定义，之后怎么比较都没意义。先把 `b` 移到右边，用不会溢出的减法提前判断。

   </details>

## 与实验 / 前后讲的关系

这一讲把第 01 讲的 `int`、`double`、`char` 展开成完整的值域和转换规则。第 07 讲的指针大小、第 08 讲的 `size_t strlen` 返回值都依赖这里的宽度讨论；实验课第八讲的 UBSan 专门检查有符号溢出、越界和非法移位，正好对应本讲的未定义行为。