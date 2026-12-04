# 01 · 变量、类型与输入输出

**一句话：** 用 circle、sphere、mol、admin 四个程序讲清变量、数值类型、格式化输出和 scanf 的边界。

> 视频：[lec1: Variables, Types, and I/O](https://www.bilibili.com/video/BV1sNhE66Egj/)
> 讲义：[1-types-io.md](https://github.com/courses-at-nju-by-hfwei/cpl-lectures/blob/main/2024-6/1-types-io/1-types-io.md)（2024 秋季公开版讲义；2026 版在飞书）
> 专栏：[CPL 2026 · C 语言程序设计基础](/learning/cpl/)

## TL;DR

- `int radius = 10;` 一条语句同时完成声明、定义和初始化；变量名指向内存中的一个位置，`&radius` 取这个位置。
- 两个整数相除做整除，`4 / 3` 等于 `1`；要得到小数，至少让一个操作数是浮点类型，如 `4.0 / 3`。
- `printf` 的 `%f` 默认输出 6 位小数；`.2f` 是精度，`15` 是最小字段宽度，`-` 表示左对齐。
- `scanf("%d", &x)` 必须取地址；读 `double` 用 `%lf`，`%c` 不跳过空白，`%s` 遇空白停止且要限宽。
- 格式串与实参类型不匹配属于未定义行为 (undefined behavior, UB)，编译器通常只给警告。

## 1. 变量、标识符与类型

`int radius = 10;` 里，`int` 是类型，`radius` 是标识符，`10` 是初始值。类型决定两件事：这块内存占多少字节，以及其中的位模式如何解释。`int` 在常见平台上占 4 字节，取值范围约 `-2147483648` 到 `2147483647`；C 标准只保证至少 16 位，写跨平台代码时不能假设更多。

标识符由字母、数字、下划线组成，不能以数字开头，区分大小写。以下划线开头的名字保留给编译器和标准库，用户代码不要使用。讲义反复强调“有意义且风格统一”：`radius`、`surface_area` 比 `a`、`b` 更容易读。

变量必须先声明后使用。声明可以不给初值，但局部变量的初值是垃圾值，读它属于 UB，所以应当总是初始化。`const` 修饰的变量只能初始化一次，之后不能赋值，适合存放 `PI` 这类常量。

## 2. 三个数值程序：circle、sphere、mol

### 关键代码 / 命令

求圆周长和面积，输入半径 10，结果各占一行、保留两位小数：

```c
#include <stdio.h>

int main(void) {
  const double PI = 3.14159265358979323846;
  int radius = 10;
  double circumference = 2 * PI * radius;
  double area = PI * radius * radius;
  printf("circumference = %.2f\n", circumference);
  printf("area = %.2f\n", area);
  return 0;
}
```

`2 * PI * radius` 中 `PI` 是 `double`，`int` 会被提升为 `double`，乘法不做整除。若把 `PI` 写成 `3.14` 也能算，但精度差；常量用足够多有效数字，输出时再控制小数位。

球体表面积 `A = 4πr²`、体积 `V = (4/3)πr³`。这里最容易错的是 `4 / 3`：两个整数相除得 `1`，体积会小四分之一。必须写 `4.0 / 3` 或 `4.0 / 3.0`。要求每个结果至少 15 字符、左对齐，格式串写成 `%-15.4f : surface_area`：`-` 左对齐，`15` 是最小宽度，不足补空格，`.4` 是四位小数。

`pow` 可以做幂运算，声明在 `<math.h>`：

```c
#include <math.h>
double volume = 4.0 / 3.0 * PI * pow(radius, 3);
```

Linux 上用 `gcc sphere.c -o sphere -lm` 链接数学库；`<tgmath.h>` 提供按参数类型自动选择版本的宏，但初学阶段直接用 `radius * radius * radius` 更清楚，也没有链接负担。

`mol.c` 计算 6 克氧气的分子数：`6 / 32 × 6.02 × 10²³`。同样要把 `6` 写成 `6.0`，否则整除得 0，整个结果是 0。科学计数法字面量写作 `6.02e23`。输出要求第一行保留三位小数、第二行保留五位有效数字：

```c
double molecules = 6.0 / 32.0 * 6.02e23;
printf("%.3e\n", molecules);
printf("%.5g\n", molecules);
```

`%e` 固定用科学计数法，`%.3e` 是小数点后三位；`%g` 按有效数字输出，自动在 `%f` 和 `%e` 之间选择并去掉多余的尾零。

## 3. 字符、字符串与 admin 程序

`char` 在 C 里就是一种小整数，存的是字符编码。`'A'` 的类型是 `int`，值是 65（ASCII 平台）。`<ctype.h>` 提供 `toupper`、`isdigit` 等函数，参数应当是 `unsigned char` 的值或 `EOF`，直接传负的 `char` 是 UB，稳妥写法是 `toupper((unsigned char) c)`。

C 字符串是以 `'\0'` 结尾的字符数组。`char first_name[] = "Tayu";` 占用 5 字节：`T`、`a`、`y`、`u`、`\0`。写成 `char first_name[5]` 正好放得下，`[10]` 也合法，剩余字节补零，`[2]` 放不下结尾的 `\0`，编译器会报错。

admin 程序要按行、用制表符输出姓名、性别、生日等信息：

```c
#include <ctype.h>
#include <stdio.h>

int main(void) {
  char name[] = "Luo Dayou";
  char gender = 'm';
  printf("%s\t%c\n", name, toupper((unsigned char) gender));
  return 0;
}
```

`%s` 从首地址开始打印，直到遇到 `'\0'`；没有结尾符就会一直读下去。字符串长度用 `<string.h>` 的 `strlen`，它同样依赖 `'\0'`。

## 4. printf 与 scanf 的格式串

`printf` 的转换说明语法是 `%[flags][width][.precision]specifier`。常用说明符：`%d` 十进制 `int`，`%f` `double`，`%e` 科学计数法，`%c` 字符，`%s` 字符串，`%%` 输出百分号。`width` 是最小宽度，`-` 左对齐、`+` 强制带符号；`precision` 对 `%d` 是最少数字位数（不足补前导零），对 `%f` 是小数位数，对 `%s` 是最大输出字符数。

`scanf` 的规则不同。`%d` 跳过前导空白再匹配整数；`%lf` 读 `double`；`%c` 不跳过空白，所以读字符前常写成 `" %c"`，格式串里一个空格表示跳过任意空白；`%s` 读一串非空白字符，且不检查目标数组大小。读字符串必须限宽：

```c
char name[10];
scanf("%9s", name);   /* 最多 9 个字符，留一个位置给 '\0' */
```

`%*` 表示赋值抑制，匹配但丢弃，例如 `%*d`。`scanf` 的返回值是成功赋值的项数，输入失败返回 `EOF`。讲义用 admin-scanf 演示了坏输入：`luo dayou 12` 会让 `%s` 只读到 `luo`，后面的字段全部错位；`12-` 这类残缺日期会让匹配中途失败。防御性写法是检查返回值、限制宽度，或者干脆用 `fgets` 读整行再用 `sscanf` 解析。讲义的结论很直接：不要滥用 `scanf`。

标准输入输出对应 `stdin`、`stdout`、`stderr`。shell 重定向可以把它们接到文件：`./admin < input.txt > output.txt`，`2>` 重定向错误流。

## 自测

1. `int r = 10; double v = 4 / 3 * 3.14 * r * r * r;` 中 `v` 的值错在哪里？
   <details><summary>答案</summary>

   `4 / 3` 是整数除法，结果为 `1`，体积只剩正确值的四分之三。改成 `4.0 / 3.0` 或 `4.0 / 3`。

   </details>

2. `printf("%.2f\n", 2.0 / 3);` 输出什么？如果写成 `%d` 呢？
   <details><summary>答案</summary>

   `%.2f` 输出 `0.67`。写成 `%d` 则类型不匹配，是 UB，可能打印垃圾值；`double` 不能用 `%d` 读。

   </details>

3. 为什么 `scanf("%d", x)` 是错的？
   <details><summary>答案</summary>

   `scanf` 需要知道把结果写到哪里，必须传地址：`scanf("%d", &x)`。只传 `x` 的值，函数会把这个整数当作指针解引用，通常直接崩溃。

   </details>

4. `char s[5]; scanf("%s", s);` 输入 `hello` 会发生什么？怎么改？
   <details><summary>答案</summary>

   缓冲区只有 5 字节，`hello` 加上 `'\0'` 需要 6 字节，发生越界写，是 UB。改成 `scanf("%4s", s)`，或把数组加大。

   </details>

5. `%f` 和 `%lf` 在 `printf` 与 `scanf` 中分别该用哪个？
   <details><summary>答案</summary>

   `printf` 的 `%f` 就接受 `double`（`float` 会自动提升），不需要 `%lf`。`scanf` 必须区分：`%f` 读 `float`，`%lf` 读 `double`。

   </details>

## 与实验 / 前后讲的关系

这一讲的四个程序覆盖了后续所有章节的输入输出基础。第 02 讲的条件和循环会直接复用这里的 `scanf` 与 `printf`；实验课第四讲“不定行输入”专门处理 `scanf` 返回值和 `EOF`；第 06 讲会把整型、浮点的表示、溢出和精度问题系统化。写作业时先确认每个 `%` 对应的实参类型，能避免很大一部分“输出莫名其妙”的错误。