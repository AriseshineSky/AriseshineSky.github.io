# 09 · 二级指针与指针数组

**一句话：** 分清“指针的数组”和“数组的指针”，才能解释字符串表、二维数组和 `argv`。

> 视频：[lec9: Pointer++](https://www.bilibili.com/video/BV1fUs86EEv6/)
> 讲义：[9-double-pointers.md](https://github.com/courses-at-nju-by-hfwei/cpl-lectures/blob/main/2024-6/9-double-pointers/9-double-pointers.md)（2024 秋季公开版讲义；2026 版在飞书）
> 专栏：[CPL 2026 · C 语言程序设计基础](/learning/cpl/)

## TL;DR

- `char *names[3]` 是“3 个 `char *` 组成的数组”，占 24 字节；每个元素指向一个字符串。
- 排序字符串表时交换的是指针，字符串本身没有移动。
- `int (*p)[3]` 是指向“3 个 int 的数组”的指针，`int *p[3]` 是 3 个指针的数组，两者类型完全不同。
- 二维数组传参必须写成 `int a[][3]` 或 `int (*a)[3]`，不能写成 `int **`。
- `char *argv[]` 作形参时调整为 `char **argv`；`argv[argc]` 保证是 `NULL`。

## 1. 指针数组：`char *names[]`

```c
char *names[] = {"pear", "apple", "orange"};
printf("%zu\n", sizeof(names));   /* 24：3 个指针 */
printf("%s\n", names[1]);         /* apple */
```

`names` 是一个数组，元素类型是 `char *`。三个字符串字面量存在别处，`names` 只保存它们的首地址。因为 `[]` 的优先级高于 `*`，`char *names[3]` 读作 `char *(names[3])`：先数组，后指针。

指针数组适合表示长度不一的字符串集合。若用二维字符数组 `char names[3][10]`，每行都要按最长字符串留空间，短字符串会浪费；指针数组只为指针付固定开销，字符串可以分散存放。代价是字符串字面量不可写，要修改必须另外分配。

数组元素是指针，所以 `names[1]` 本身是左值，可以重新指向别的字符串：`names[1] = "banana";` 合法。

## 2. 字符串排序：交换指针

讲义用 `selection-sort-strings.c` 排序字符串表。比较用 `strcmp`，交换用临时 `char *`：

```c
void SortStrings(char *names[], int n) {
  for (int i = 0; i < n - 1; i++) {
    int min = i;
    for (int j = i + 1; j < n; j++) {
      if (strcmp(names[j], names[min]) < 0) min = j;
    }
    if (min != i) {
      char *t = names[i];
      names[i] = names[min];
      names[min] = t;
    }
  }
}
```

排序后输出 `apple orange pear`。整个过程只改了 `names` 里三个指针的排列，字符串内容一个字节都没动。对比第 05 讲的 `Swap(int *, int *)`：那里交换的是 `int` 对象，这里交换的是 `char *` 对象，所以形参类型变成 `char **`。`names` 传给函数后退化为 `char **`。

如果字符串存在可写的二维数组里，排序要么交换指针（需要额外建指针表），要么用 `strcpy` 真正搬运内容，后者更慢且要保证每行容量够。

## 3. 二维数组与指向数组的指针

二维数组 `int scores[2][3]` 是“2 个元素、每个元素是 `int[3]`”的数组。表达式里 `scores` 退化为指向首行的指针，类型是 `int (*)[3]`，不是 `int **`。

```c
void PrintRows(int (*rows)[3], int n) {
  for (int i = 0; i < n; i++)
    printf("%d %d %d\n", rows[i][0], rows[i][1], rows[i][2]);
}

int scores[2][3] = {{1,2,3}, {4,5,6}};
PrintRows(scores, 2);
```

`rows[i]` 的类型是 `int[3]`，再 `[j]` 取到元素。编译器靠列数 3 计算 `rows + i` 的步长，所以列数不能省。形参也可以写成 `int rows[][3]`，含义相同。

两种声明的对照：

| 声明 | 含义 | `+1` 的步长 |
|---|---|---|
| `int *a[3]` | 3 个 `int *` 的数组 | 不适用（数组名） |
| `int (*a)[3]` | 指向 `int[3]` 的指针 | 3 个 `int`，12 字节 |
| `int **a` | 指向 `int *` 的指针 | 1 个指针，8 字节 |

把 `int **` 当成二维数组用会出错：它假定内存里先有一张指针表，再通过每个指针找行；二维数组根本没有这张表。反过来，把 `int (*)[3]` 传给 `int **` 形参，编译器会警告类型不兼容。

读复杂声明可以从名字出发，先看右边再看左边：`int (*a)[3]` 中 `a` 先与 `*` 结合，说明是指针，再与 `[3]` 结合，说明指向 3 个 `int` 的数组。

## 4. `char *argv[]` 与 `char **argv`

```c
int main(int argc, char *argv[]) {
  for (int i = 0; i < argc; i++)
    printf("argv[%d] = %s\n", i, argv[i]);
  return 0;
}
```

`argv` 是“指向 `char *` 的指针”，每个元素指向一个命令行参数字符串。形参里的 `char *argv[]` 会被调整为 `char **argv`，两种写法在函数参数位置上完全等价；但在局部变量定义里不等价：`char *a[3]` 是数组，`char **a` 是指针。

标准保证 `argv[0]` 是程序名（可能为空串），`argv[1]` 到 `argv[argc-1]` 是参数，`argv[argc]` 是 `NULL`。所以也可以写成：

```c
for (char **p = argv; *p != NULL; p++)
  printf("%s\n", *p);
```

运行 `./echo alpha beta`，输出中 `argv[0]` 是 `./echo`，随后是 `alpha`、`beta`。讲义 `echo.c` 就是这件事的最小演示。`argc` 一定不小于 0；访问 `argv[i]` 前用 `i < argc` 约束。

## 5. 用二级指针修改指针本身

第 05 讲的 `Swap` 用一级指针修改 `int`。如果要在函数里修改“指针变量”本身，就需要传指针的地址，形参是二级指针：

```c
int AllocInts(int **p, int n) {
  *p = malloc((size_t)n * sizeof(int));
  if (*p == NULL) return 0;
  for (int i = 0; i < n; i++) (*p)[i] = i;
  return 1;
}

int *p = NULL;
if (AllocInts(&p, 4)) printf("%d\n", p[3]);   /* 3 */
free(p);
```

`p` 是 `int *`，`&p` 是 `int **`。函数内 `*p` 就是调用者的 `p`，给它赋值就改变了调用者指向哪里。若形参写成 `int *p`，函数内 `p = malloc(...)` 只改副本，调用者的 `p` 仍是 `NULL`，这就是常见的“函数里分配、外面拿不到”的 bug。

同一套规则可以继续套：三级指针修改二级指针。实际工程里超过二级就该用结构体封装。

## 6. 指针类型为什么重要

讲义反复强调 “Pointer Types Greatly Matter”。指针的值都是一个地址，但类型决定三件事：解引用时访问多少字节、指针算术走多远、赋值和传参时是否兼容。`char *` 加 1 走 1 字节，`int *` 加 1 走 4 字节，`int (*)[3]` 加 1 走 12 字节。

`const` 的位置也属于类型：`const char *p` 是“指向只读字符的指针”，不能通过 `p` 写；`char * const p` 是“常量指针”，`p` 本身不能改指向，但能写它指向的字符。字符串函数统一用 `const char *` 接收输入，就是为了同时接受字面量和可写数组。

### 关键代码 / 命令

```c
char *names[] = {"pear", "apple", "orange"};
int n = (int)(sizeof(names) / sizeof(names[0]));
SortStrings(names, n);            /* apple orange pear */
int scores[2][3] = {{1,2,3},{4,5,6}};
PrintRows(scores, 2);
```

`sizeof(names) / sizeof(names[0])` 是数组元素个数的常用写法，只在 `names` 仍是数组的作用域里有效；传进函数后它就退化成指针，这个比值没有意义。

## 自测

1. `char *a[5]` 和 `char (*a)[5]` 分别是什么？
   <details><summary>答案</summary>

   前者是 5 个 `char *` 的数组；后者是一个指针，指向 `char[5]` 数组。前者的 `sizeof` 是 40（64 位），后者是 8。

   </details>

2. 为什么二维数组不能直接传给 `int **` 形参？
   <details><summary>答案</summary>

   二维数组 `int a[2][3]` 退化为 `int (*)[3]`，内存里是连续的 6 个 `int`，没有指针表。`int **` 会先读一个指针再解引用，与真实布局不符，行为未定义。

   </details>

3. 排序 `char *names[]` 时为什么只交换指针就够？
   <details><summary>答案</summary>

   数组元素就是指针，元素的顺序决定字符串表的顺序。交换两个指针就交换了两个字符串的位置，字符串内容无需移动。

   </details>

4. 函数里 `p = malloc(...)` 为什么调用者拿不到？怎么改？
   <details><summary>答案</summary>

   形参 `p` 是调用者指针的副本，重新赋值只改副本。应传 `&p`，形参写成 `int **p`，函数内写 `*p = malloc(...)`。

   </details>

5. `argv[argc]` 是什么？这允许什么写法？
   <details><summary>答案</summary>

   标准保证它是空指针 `NULL`。因此可以用 `for (char **p = argv; *p != NULL; p++)` 遍历，不必依赖 `argc`。

   </details>

## 与实验 / 前后讲的关系

这一讲把第 08 讲的“字符串指针”扩展成“字符串指针的数组”，把第 07 讲的指针算术扩展到“指向数组的指针”。第 10 讲的函数指针、第 11 讲的结构体指针都会复用这里的类型阅读方法，第 12 讲链表则用二级指针简化“删除头结点”的代码。实验课第七讲的多文件项目里，`main` 的 `argv` 处理和配置表都用到指针数组。