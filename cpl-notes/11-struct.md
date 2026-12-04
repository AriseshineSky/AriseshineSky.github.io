# 11 · 结构体、联合与枚举：把相关数据打包

**一句话：** 用 `struct` 把异构字段排成一块连续内存，并搞清 `offsetof` 量出来的布局与对齐。

> 视频：[lec10: Struct, Union, Enum](https://www.bilibili.com/video/BV1h3yBzsEps/)
> 讲义：[11-struct.md](https://github.com/courses-at-nju-by-hfwei/cpl-lectures/blob/main/2024-6/11-struct/11-struct.md)（2024 秋季公开版讲义；2026 版在飞书）
> 专栏：[CPL 2026 · C 语言程序设计基础](/learning/cpl/)

## TL;DR

- `struct` 成员按声明顺序存放，但成员之间可能有填充字节，`sizeof` 常常大于各成员大小之和。
- 每个成员对齐到自己的对齐要求，结构体的对齐取最严格成员，`sizeof` 是该对齐的整数倍。
- `p->m` 就是 `(*p).m`；`.` 左边是结构体值，`->` 左边是指向结构体的指针。
- 结构体可以整体赋值、按值传参、按值返回，语义是逐成员复制，填充字节的值不确定。
- `union` 所有成员共享同一块存储，大小至少能装下最大成员，通常按最大对齐向上取整；`enum` 的常量是 `int` 类型的整型常量。

## 1. 定义、初始化与 `.` / `->`

```c
struct Musician {
  char name[16];
  int year;
  double score;
};

struct Musician luo = {"Luo Dayou", 1954, 9.5};
struct Musician *p = &luo;

printf("%s\n", luo.name);      /* 结构体值，用 . */
printf("%d\n", p->year);       /* 指针，用 -> */
printf("%d\n", (*p).year);     /* 与上一行完全等价 */
```

`p->year` 是 `(*p).year` 的语法糖，`->` 只接受指向结构体（或 union）的指针。`.` 的左边必须是结构体值，所以 `p.year` 是类型错误。优先级上 `.` 和 `->` 最高，`*p.year` 会被读成 `*(p.year)`，因此括号不能省。

初始化器按成员声明顺序对应，未给出的成员初始化为 0。C99 起可以用指派初始化器（designated initializer）：

```c
struct Musician c = {.year = 1961, .name = "Cui Jian"};
struct Musician d = c;          /* 整体赋值，逐成员复制 */
```

省略结构体标签、只保留 `typedef` 名是常见写法：

```c
typedef struct { int x, y; } Point;
Point a = {1, 2}, b = a;
```

匿名结构体没有标签，无法自引用，也不能在别的声明里用 `struct XXX` 形式再提一次。

## 2. 内存布局：`offsetof` 与填充

`<stddef.h>` 的 `offsetof(type, member)` 给出成员相对结构体起始地址的字节偏移。讲义用 `offset.c` 量布局：

```c
#include <stddef.h>
#include <stdio.h>

struct Musician { char name[16]; int year; double score; };

int main(void) {
  printf("sizeof = %zu, align = %zu\n",
         sizeof(struct Musician), _Alignof(struct Musician));
  printf("name  @ %zu\n", offsetof(struct Musician, name));
  printf("year  @ %zu\n", offsetof(struct Musician, year));
  printf("score @ %zu\n", offsetof(struct Musician, score));
  return 0;
}
```

在 x86-64 Linux 上输出是 `sizeof = 32, align = 8`，偏移为 0、16、24：`name` 占 16 字节，`int` 从 16 开始正好 4 字节对齐，`double` 需要 8 字节对齐，16+4=20 不是 8 的倍数，于是插入 4 字节填充，`score` 落在 24。总大小 32 正好是 8 的倍数，没有尾填充。

把成员顺序换一下，大小就变了：

```c
struct Bad  { char c; double d; int i; };  /* 24 字节 */
struct Good { double d; int i; char c; };  /* 16 字节 */
```

`Bad` 里 `c` 占 1 字节，`d` 前补 7 字节，`i` 后补 4 字节尾填充；`Good` 里 `d` 占 0–7，`i` 占 8–11，`c` 占 12，尾部补 3 字节到 16。字段相同、顺序不同，内存开销差 8 字节。大数组里这个差别会放大。

填充字节的内容不确定：刚分配的结构体里可能是任意值，`memcmp` 比较两个“逻辑相等”的结构体可能不等。比较结构体要逐成员比。

## 3. 对齐规则

对齐要求（alignment requirement）指对象的地址必须是某个值的整数倍。基本类型通常对齐到自身大小，但 `long double`、`double` 在 32 位 x86 上是例外。规则可以归纳成三条：

- 每个成员的偏移必须是该成员对齐要求的整数倍，编译器在成员之间插入填充。
- 结构体的对齐要求等于所有成员对齐要求的最大值。
- 结构体总大小必须是其对齐要求的整数倍，末尾补尾填充，保证数组里每个元素都对齐。

对齐让 CPU 一次访存就能取到对象；不对齐的访问在 x86 上能跑但更慢，在某些架构上直接触发异常。`_Alignof` 是 C11 的关键字，`<stdalign.h>` 里的 `alignof` 是它的宏别名。可以显式要求更严格的对齐，`_Alignas(16) char buf[16];`。

结构体指针之间的转换没有“自动重排布局”的语义。把 `struct A *` 强转成 `struct B *` 再访问成员，只有在两者布局兼容（如共同初始序列）时才有意义，否则是未定义行为。

## 4. 按值复制与传参

```c
void shout(struct Musician m) { m.year = 0; }   /* 改的是副本 */
void fix(struct Musician *m)  { m->year = 1954; }
```

结构体传参按值传递，整个对象被复制，大结构体开销可观。需要修改或避免复制时传指针，并用 `const struct Musician *` 表明只读。函数返回结构体也按值，编译器通常用隐藏的返回缓冲区（sret）避免多余复制。

标准不保证结构体赋值会复制填充字节，只保证成员值被复制。用 `= {0}` 初始化会把所有成员置零，填充字节是否为零由实现决定；需要把整块内存清零时用 `memset(&m, 0, sizeof m)`。

## 5. `union`：共用同一块存储

`union` 的所有成员从同一地址开始，任一时刻只有一个成员的值是有效的：

```c
union Value {
  int i;
  double d;
  char bytes[8];
};

union Value v;
v.d = 3.14;
printf("%zu\n", sizeof v);   /* 8：最大成员的大小 */
```

写 `v.d` 后再读 `v.i` 属于类型双关（type punning），C 标准允许读取 union 的其他成员，但得到的字节表示依赖实现；C++ 里这样做通常是未定义行为。想安全查看浮点数的位模式，用 `memcpy` 到 `unsigned char[8]`。

union 的典型用法是带标签的变体（tagged union）：

```c
enum Kind { INT, REAL };
struct Number {
  enum Kind kind;
  union { int i; double d; } as;
};
```

`kind` 记录当前哪个成员有效。这是 C 里表达“和类型”的标准手法，访问前必须先查标签。

## 6. `enum`：整型常量

```c
enum Color { RED, GREEN = 5, BLUE };
```

`RED` 是 0，`GREEN` 是 5，`BLUE` 是 6；后续常量在前一个基础上加 1。枚举常量具有 `int` 类型，可以参与整型运算，也可以放进 `switch` 的 `case`。枚举变量本身是实现选择的整型类型，大小通常与 `int` 相同，但不保证；能容纳所有枚举值的某种整型即可。

```c
enum Color c = RED;
printf("%d %zu\n", c, sizeof c);   /* 0 4（常见实现） */
```

C 的 `enum` 不做范围检查：`c = 42;` 编译器可能只给警告。它也不是“只能取枚举值”的强类型，本质是给整型常量起名字。相比 `#define RED 0`，枚举有作用域、能被调试器看到类型名，也不会在预处理阶段被无差别替换。

枚举常量不能取地址，`&RED` 非法；它们不是对象。

### 关键代码 / 命令

```bash
gcc -std=c17 -Wall -Wextra -Wpedantic offset.c -o offset && ./offset
gcc -std=c17 -Wall -Wextra -Wpedantic musician.c -o musician
```

讲义的三个示例是 `musician.c`（结构体与输出格式）、`offset.c`（布局测量）、`sds.c`（带长度字段的动态字符串结构体）。

## 自测

1. `struct { char c; double d; int i; }` 在 x86-64 上是多少字节？成员偏移各是多少？
   <details><summary>答案</summary>

   24 字节。`c` 在 0，`d` 需要在 8 的倍数，补 7 字节后落在 8，`i` 在 16，之后补 4 字节尾填充到 24。对齐要求是 8。

   </details>

2. `p->x` 和 `(*p).x` 有区别吗？`*p.x` 呢？
   <details><summary>答案</summary>

   前两者完全等价。`*p.x` 被解析为 `*(p.x)`，先取成员再解引用，通常类型错误；要写 `(*p).x`。

   </details>

3. 为什么不能对两个结构体用 `memcmp` 判断相等？
   <details><summary>答案</summary>

   成员之间的填充字节和尾填充的值不确定，两个成员值完全相同的结构体，填充字节可能不同，`memcmp` 会返回非零。应逐成员比较。

   </details>

4. `union` 的大小由什么决定？写一个成员读另一个成员安全吗？
   <details><summary>答案</summary>

   至少是最大成员的大小；常见实现会按 union 的最大对齐向上取整。C 允许读其他成员，但结果依赖字节表示和实现（类型双关），跨平台不可靠；要可移植地用 `memcpy` 取字节。

   </details>

5. `enum Color { RED, GREEN = 5, BLUE };` 中三个常量各是多少？`sizeof(enum Color)` 一定是 4 吗？
   <details><summary>答案</summary>

   0、5、6。不一定是 4；标准只要求它能表示所有枚举值，具体类型由实现选择，常见实现是 `int`。

   </details>

## 与实验 / 前后讲的关系

结构体是第 12 讲链表结点的载体：`struct Node { int val; struct Node *next; }` 就是自引用结构体。第 10 讲的函数指针常作为结构体成员组成接口表，第 13 讲的递归也常以结构体指针为参数遍历树。实验课的多文件项目里，配置、解析结果都用结构体在模块间传递；ASan 报的越界读写，很多是算错了含填充的 `sizeof`。