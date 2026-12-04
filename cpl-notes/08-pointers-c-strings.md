# 08 · 指针进阶：C 字符串

**一句话：** C 字符串只是以 `'\0'` 结尾的字符数组，所有字符串函数都在这个约定上工作。

> 视频：[lec8: Pointer+](https://www.bilibili.com/video/BV1tgW16iEPH/)
> 讲义：[8-pointers-strings.md](https://github.com/courses-at-nju-by-hfwei/cpl-lectures/blob/main/2024-6/8-pointers-c-strings/8-pointers-strings.md)（2024 秋季公开版讲义；2026 版在飞书）
> 专栏：[CPL 2026 · C 语言程序设计基础](/learning/cpl/)

## TL;DR

- C 字符串是以空字符 `'\0'` 结尾的字节序列（NTBS），长度不含结尾的 `'\0'`。
- 字符串字面量存放在只读区域，通过 `char *` 改写它是未定义行为；要改就复制到 `char[]` 里。
- `strlen` 从指针一路数到 `'\0'`，`sizeof` 在编译期给出整个数组的字节数，两者不是一回事。
- `strcmp` 只保证返回负数、0、正数，不保证是 -1/0/1。
- `strcpy`、`strcat` 不检查目标缓冲区大小，目标必须够大且已以 `'\0'` 结尾。

## 1. NTBS：以 `'\0'` 结尾的字节串

讲义把 C 字符串称为 null-terminated byte string (NTBS)。它没有单独的类型，就是一段连续的 `char`，最后一个字符是值为 0 的 `'\0'`。所有标准字符串函数都靠扫描这个结尾确定长度，因此：

- 字符数组不保证以 `'\0'` 结尾，除非你显式放了它。
- 中间出现 `'\0'` 时，字符串在那里就“结束”了，后面的内容不算字符串的一部分。
- `'\0'` 本身占一个字节，容量计算必须算上它。

```c
char a[] = "hello";        /* 6 个字节：h e l l o \0 */
char b[5] = {'h','e','l','l','o'};  /* 没有 '\0'，不能当字符串用 */
```

`b` 传给 `strlen` 会越界读，直到碰巧遇到 0，行为未定义。

## 2. 字符串字面量与可写性

`"hello"` 是字符串字面量，类型是 `char[6]`，静态存储期。标准规定修改字面量的内容属于未定义行为；实现通常把它放在只读段，写入会触发段错误 (segmentation fault)。

```c
char *p = "hello";     /* 指向只读字面量 */
/* p[0] = 'H';         未定义行为，通常崩溃 */

char q[] = "hello";    /* 复制一份到栈上，可写 */
q[0] = 'H';            /* 合法，q 变成 "Hello" */
```

所以想把字符串当参数传、又声明“不修改”时，写 `const char *`。这样 `p[0] = 'H'` 在编译期就报错，而不是运行时崩溃。字符串字面量可以合并，两个内容相同的字面量可能指向同一地址；不要依赖它们地址不同。

`char *p = "hello"` 和 `char q[] = "hello"` 的区别在 `sizeof` 上也很明显：`sizeof(p)` 是指针大小 8，`sizeof(q)` 是 6。

## 3. strlen 与 sizeof

```c
char a[] = "hello";
const char *b = "hello";
printf("%zu %zu\n", sizeof(a), strlen(a));  /* 6 5 */
printf("%zu %zu\n", sizeof(b), strlen(b));  /* 8 5 */
```

`sizeof` 是编译期运算符，看类型：数组得到整个数组的字节数，指针得到指针本身的大小。`strlen` 是运行期函数，从给定地址开始数到第一个 `'\0'`，不含结尾符。

这带来两个常见错误。第一，把数组传给函数后 `sizeof` 失效：

```c
void f(const char s[]) {
  printf("%zu\n", sizeof(s));   /* 8，不是数组长度 */
}
```

形参 `const char s[]` 已调整为 `const char *`。第二，在循环条件里反复调用 `strlen`：

```c
for (size_t i = 0; i < strlen(s); i++) { /* O(n^2) */ }
```

`strlen` 每次都要重新扫描，应该先存进变量。`strlen` 的返回类型是 `size_t`（无符号），和 `int` 混用要小心负数比较。

## 4. 四个基本函数

讲义列了 `strlen.c`、`strcmp.c`、`strcpy.c`、`strcat.c`，要求在指针层面写出它们。核心都是“读一个字符、移动指针、判断结尾”：

```c
size_t my_strlen(const char *s) {
  const char *p = s;
  while (*p != '\0') p++;
  return (size_t)(p - s);
}

int my_strcmp(const char *a, const char *b) {
  while (*a != '\0' && *a == *b) { a++; b++; }
  return (unsigned char)*a - (unsigned char)*b;
}

char *my_strcpy(char *dst, const char *src) {
  char *p = dst;
  while ((*p++ = *src++) != '\0') { }
  return dst;
}

char *my_strcat(char *dst, const char *src) {
  char *p = dst;
  while (*p != '\0') p++;
  while ((*p++ = *src++) != '\0') { }
  return dst;
}
```

`strcmp` 按字典序比较，返回第一个不同字符的差值：`strcmp("abc", "abd")` 是负数，相等返回 0，`"abd"` 在前时返回正数。标准只保证符号，不保证绝对值是 1。比较时转成 `unsigned char`，因为 `char` 可能带符号，直接相减在扩展字符上会出错。

`strcpy` 复制到 `dst` 的 `'\0'` 为止，返回 `dst` 以便链式调用。`strcat` 先找到 `dst` 的结尾，再把 `src` 接上。两者都不检查容量。

## 5. 缓冲区与 memcpy / memmove

`strcpy` 和 `strcat` 最大的坑是目标缓冲区溢出：

```c
char buf[8];
strcpy(buf, "0123456789");   /* 越界写，未定义行为 */
```

目标必须能装下源串加 `'\0'`。`strncpy(dst, src, n)` 看似安全，但它最多复制 `n` 个字符，源串长度不小于 `n` 时不会补 `'\0'`；`strncat` 的 `n` 是“最多追加多少”，不是目标容量。安全写法是自己检查长度，或用 `snprintf`。

需要按字节复制任意数据（可能含 `'\0'`）时用 `<string.h>` 的 `memcpy` 和 `memmove`，它们收 `void *` 和字节数，不做字符串判断。源和目标重叠时必须用 `memmove`，它保证像先复制到临时缓冲区一样正确；`memcpy` 在重叠时是未定义行为。讲义 README 提到的 `substring-replace` 练习就是用这两个函数实现子串替换，替换前后长度变化时要先算好新长度并移动尾部。

### 关键代码 / 命令

```c
#include <stdio.h>
#include <string.h>

int main(void) {
  char buf[32];
  strcpy(buf, "foo");
  strcat(buf, "bar");
  printf("%s %zu\n", buf, strlen(buf));   /* foobar 6 */
  printf("%d %d\n", strcmp("abc", "abd"), strcmp("abc", "abc"));
  /* -1 0 */
  return 0;
}
```

实际编译运行时 `strcmp("abc", "abd")` 在这台 glibc 上返回 -1，但代码只应依赖“负数”这个事实。

## 自测

1. `char a[] = "hi";` 的 `sizeof(a)` 和 `strlen(a)` 分别是多少？
   <details><summary>答案</summary>

   3 和 2。数组含 `'h'`、`'i'`、`'\0'` 三个字节，`strlen` 不数结尾的 `'\0'`。

   </details>

2. 为什么 `char *p = "hello"; p[0] = 'H';` 危险？
   <details><summary>答案</summary>

   `p` 指向字符串字面量，字面量不可修改。写入是未定义行为，通常落在只读段而崩溃。应写成 `char p[] = "hello";` 复制一份。

   </details>

3. 函数形参写成 `void f(char s[])`，函数内 `sizeof(s)` 为什么不是数组长度？
   <details><summary>答案</summary>

   数组形参被调整为 `char *`，`sizeof` 得到指针大小。长度必须用 `strlen` 求，或另传一个参数。

   </details>

4. `strcmp` 可以直接写 `if (strcmp(a, b) == 1)` 判断 `a > b` 吗？
   <details><summary>答案</summary>

   不可以。标准只规定返回值小于、等于、大于 0 三种情况，具体数值由实现决定。应写 `> 0`。

   </details>

5. 源和目标重叠时为什么必须用 `memmove` 而不是 `memcpy`？
   <details><summary>答案</summary>

   `memcpy` 假定两块内存不重叠，重叠时复制顺序可能覆盖尚未读取的字节，行为未定义。`memmove` 会处理重叠，结果等价于先复制到临时缓冲区。

   </details>

## 与实验 / 前后讲的关系

这一讲把第 07 讲的指针算术应用到字符数组：`*p++`、`p - s`、`'\0'` 判断都是同一套规则。第 09 讲继续处理“字符串的数组”，即 `char *names[]`。实验课第四讲的不定行输入、第六讲的 OJ 字符串题都会直接用到 `strlen`、`strcpy` 和缓冲区边界；实验课第八讲的 ASan 能定位越界写。