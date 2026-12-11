# 02 · 位与整数：位模式加解释等于值

**一句话：** 一棵 `w` 位的位向量本身没有值，`B2U` 与 `B2T` 两种解释才让它变成数；溢出、回绕、舍入不是错误，而是这套编码的算术本身。

> 教材：CS:APP3e 第 2 章 Representing and Manipulating Information（2.1–2.5）
> 讲义：[`02-03-bits-ints.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/02-03-bits-ints.pdf)（第 2–3 讲，2015-09-03 / 09-08）、[`04-float.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/04-float.pdf)（第 4 讲，2015-09-10）
> 视频：[15-213 Fall 2015 录像](https://scs.hosted.panopto.com/Panopto/Pages/Sessions/List.aspx#folderID=%22b96d90ae-9871-4fae-91e2-b1627b43e25e%22)
> 专栏：[CS:APP 双语笔记](/learning/csapp/)
> LAB：[Data Lab](https://csapp.cs.cmu.edu/3e/datalab.pdf)

## TL;DR

- 一个 hex digit 是 4 位，一个字节是 2 个 digit；x86 是小端，`int 15213` 在内存里是 `6d 3b 00 00`
- `w = 32` 时 `TMax = 2^31 − 1 = 2147483647`，`TMin = −2^31`，`UMax = 2^32 − 1`；`|TMin| = TMax + 1`
- 有符号与无符号互转不改位模式，只改解释；混在一个表达式里时无符号赢，`-1 > 0U` 为真
- 有符号加法溢出是 C 的未定义行为，无符号是模 2^32 回绕；检测靠 `OF`（同号相加得异号）
- 乘常数会被 `lea`/`shl` 拆开（`x*12` 是 `leaq (%rax,%rax,2)` + `salq $2`），除以 2^k 要对负数加偏置 `2^k−1`
- IEEE 754 的 bias 是 `2^(k−1) − 1`：single 8 位指数 → 127，double 11 位 → 1023；`NaN != NaN`

<details markdown="1">
<summary>English</summary>

- One hex digit is 4 bits and one byte is 2 digits; x86 is little endian, so `int 15213` sits in memory as `6d 3b 00 00`
- With `w = 32`: `TMax = 2^31 − 1 = 2147483647`, `TMin = −2^31`, `UMax = 2^32 − 1`, and `|TMin| = TMax + 1`
- Converting between signed and unsigned changes only the interpretation, never the bits; mix them in one expression and unsigned wins, so `-1 > 0U` is true
- Signed addition overflow is undefined behavior in C while unsigned wraps modulo 2^32; detection uses `OF` (same signs in, different sign out)
- Multiplication by a constant becomes `lea`/`shl` (`x*12` is `leaq (%rax,%rax,2)` then `salq $2`), and dividing by 2^k needs a bias of `2^k−1` for negative values
- The IEEE 754 bias is `2^(k−1) − 1`: 127 for the 8-bit single exponent, 1023 for the 11-bit double exponent; `NaN != NaN`

</details>

## 1. 十六进制、字长与指针宽度

十六进制是"给程序员看的二进制"：一个 digit 4 位，两个 digit 一字节，`0xFA1D37B` 与 `0xfa1d37b` 同值，前缀 `0` 或 `0x` 都行。教材 2.1.1 只要求一条换算：字节 `0x00`–`0xFF` 与十进制 0–255 一一对应。

字长（word size）决定两件事：整数寄存器多宽、指针多宽。指针宽度就是虚拟地址宽度，32 位机最多寻址 `2^32` 字节 = 4 GiB；x86-64 的理论上限是 `2^64` 字节 ≈ 1.8 × 10^19 B（讲义写 18.4 EB）。

| C 类型 | 典型 32 位 | x86-64 | 说明 |
| --- | --- | --- | --- |
| `char` | 1 | 1 | 1 字节，不一定是有符号 |
| `short` | 2 | 2 | |
| `int` | 4 | 4 | 32 位平台与 64 位平台都是 4 |
| `long` | 4 | 8 | **两平台不同宽，这是移植事故的主因** |
| `float` / `double` | 4 / 8 | 4 / 8 | IEEE 754 single / double |
| `long double` | 10/12 | 16 | x86 上是 80 位扩展精度 |
| 指针 | 4 | 8 | 等于字长 |

```c
#include <stdio.h>

int main(void) {
    printf("char %zu short %zu int %zu long %zu\n",
           sizeof(char), sizeof(short), sizeof(int), sizeof(long));
    printf("float %zu double %zu long double %zu ptr %zu\n",
           sizeof(float), sizeof(double), sizeof(long double), sizeof(void *));
    return 0;
}
```

```bash
gcc -Og -o sizes sizes.c && ./sizes
# char 1 short 2 int 4 long 8
# float 4 double 8 long double 16 ptr 8
```

<details markdown="1">
<summary>English</summary>

Hexadecimal is binary written for humans: one digit is exactly 4 bits and two digits are exactly one byte, so `0xFA1D37B` and `0xfa1d37b` are the same value and the prefix `0` or `0x` both work. Section 2.1.1 really asks for one conversion: bytes `0x00`–`0xFF` map one-to-one onto 0–255.

Word size decides two things: how wide an integer register is, and how wide a pointer is. Pointer width is virtual address width, so a 32-bit machine can address at most `2^32` bytes = 4 GiB, while x86-64 tops out at `2^64` bytes ≈ 1.8 × 10^19 B (the slides say 18.4 EB).

| C type | Typical 32-bit | x86-64 | Note |
| --- | --- | --- | --- |
| `char` | 1 | 1 | One byte, not necessarily signed |
| `short` | 2 | 2 | |
| `int` | 4 | 4 | 4 bytes on both 32- and 64-bit platforms |
| `long` | 4 | 8 | **Different width on the two platforms; the main source of porting bugs** |
| `float` / `double` | 4 / 8 | 4 / 8 | IEEE 754 single / double |
| `long double` | 10/12 | 16 | 80-bit extended precision on x86 |
| Pointer | 4 | 8 | Equals the word size |

```c
#include <stdio.h>

int main(void) {
    printf("char %zu short %zu int %zu long %zu\n",
           sizeof(char), sizeof(short), sizeof(int), sizeof(long));
    printf("float %zu double %zu long double %zu ptr %zu\n",
           sizeof(float), sizeof(double), sizeof(long double), sizeof(void *));
    return 0;
}
```

```bash
gcc -Og -o sizes sizes.c && ./sizes
# char 1 short 2 int 4 long 8
# float 4 double 8 long double 16 ptr 8
```

</details>

## 2. 字节序、字符串与代码：一段真实 dump

字节序只回答一个问题：多字节的字里哪个字节放低地址。x86 是**小端**：最低有效字节在最低地址。教材 2.1.3 的 `show_bytes` 让它可打印：

```c
#include <stdio.h>
typedef unsigned char *pointer;

void show_bytes(pointer start, size_t len) {
    size_t i;
    for (i = 0; i < len; i++)
        printf("%p\t0x%.2x\n", start + i, start[i]);
    printf("\n");
}

int main(void) {
    int a = 15213;                  /* 0x3B6D */
    show_bytes((pointer) &a, sizeof(int));
    char s[6] = "18213";
    show_bytes((pointer) s, sizeof(s));
    return 0;
}
```

```bash
gcc -Og -o show show.c && ./show
# 0x7fffb445339c  0x6d
# 0x7fffb445339d  0x3b
# 0x7fffb445339e  0x00
# 0x7fffb445339f  0x00
#
# 0x7fffb44533a2  0x31
# 0x7fffb44533a3  0x38
# 0x7fffb44533a4  0x32
# 0x7fffb44533a5  0x31
# 0x7fffb44533a6  0x33
# 0x7fffb44533a7  0x00
```

`15213 = 0x3B6D`，小端所以在内存里倒着放成 `6d 3b`。字符串不受字节序影响：每字符一字节，`"18213"` 是 `31 38 32 33 00`，因为 `'0'` 是 `0x30`、数字 `i` 是 `0x30+i`，末尾的 `00` 是 `'\0'`。栈地址每次运行都不同，这是 ASLR，不是字节序。

代码也是字节。讲义里一段反汇编：

```
8048366:  81 c3 ab 12 00 00    add  $0x12ab,%ebx
```

`0x12ab` 这个小端立即数在机器码里写成 `ab 12 00 00`，读反汇编时必须反着看。

<details markdown="1">
<summary>English</summary>

Byte order answers exactly one question: for a multi-byte word, which byte goes at the lowest address. x86 is **little endian** — least significant byte at the lowest address. The `show_bytes` helper from section 2.1.3 turns that into something printable:

```c
#include <stdio.h>
typedef unsigned char *pointer;

void show_bytes(pointer start, size_t len) {
    size_t i;
    for (i = 0; i < len; i++)
        printf("%p\t0x%.2x\n", start + i, start[i]);
    printf("\n");
}

int main(void) {
    int a = 15213;                  /* 0x3B6D */
    show_bytes((pointer) &a, sizeof(int));
    char s[6] = "18213";
    show_bytes((pointer) s, sizeof(s));
    return 0;
}
```

```bash
gcc -Og -o show show.c && ./show
# 0x7fffb445339c  0x6d
# 0x7fffb445339d  0x3b
# 0x7fffb445339e  0x00
# 0x7fffb445339f  0x00
#
# 0x7fffb44533a2  0x31
# 0x7fffb44533a3  0x38
# 0x7fffb44533a4  0x32
# 0x7fffb44533a5  0x31
# 0x7fffb44533a6  0x33
# 0x7fffb44533a7  0x00
```

`15213 = 0x3B6D`, and little endian stores it backwards as `6d 3b`. Strings are unaffected by byte order: one byte per character, so `"18213"` is `31 38 32 33 00` because `'0'` is `0x30` and digit `i` is `0x30+i`, with the trailing `00` being `'\0'`. The stack address differs on every run; that is ASLR, not byte order.

Code is bytes too. Here is a disassembly fragment from the slides:

```
8048366:  81 c3 ab 12 00 00    add  $0x12ab,%ebx
```

The immediate `0x12ab` is stored little endian as `ab 12 00 00`, so you read disassembly bytes backwards.

</details>

## 3. 布尔代数、掩码、逻辑运算与移位

C 的 `& | ~ ^` 按位施加，可当集合运算用：`w` 位向量表示 `{0,…,w−1}` 的子集，`&` 交、`|` 并、`^` 对称差、`~` 补。掩码全靠这一条：

```c
#include <stdio.h>
int main(void) {
    unsigned x = 0x69;
    printf("x & 0xFF   = 0x%02X\n", x & 0xFF);
    printf("x | 0x0F   = 0x%02X\n", x | 0x0F);
    printf("x ^ 0xFF   = 0x%02X\n", x ^ 0xFF);
    printf("x && 0x55  = %d\n", 0x69 && 0x55);
    printf("x &  0x55  = 0x%02X\n", 0x69 & 0x55);
    printf("-15213 >> 1 = %d\n", -15213 >> 1);
    printf("(short)0x12345678 = 0x%04X\n", (short)0x12345678);
    return 0;
}
```

```bash
gcc -Og -o bits bits.c && ./bits
# x & 0xFF   = 0x69
# x | 0x0F   = 0x6F
# x ^ 0xFF   = 0x96
# x && 0x55  = 1
# x &  0x55  = 0x41
# -15213 >> 1 = -7607
# (short)0x12345678 = 0x5678
```

注意第三、四行的差别：`&&` 返回 0 或 1，`&` 按位算得 `0x41`。`&&` 还会短路，所以 `p && *p` 不解引用空指针；讲义称混用 `&&` 与 `&` 是 C 里最常见的失误之一。

| 表达式 | 结果 | 原因 |
| --- | --- | --- |
| `0x69 & 0x55` | `0x41` | 按位与 |
| `0x69 && 0x55` | `1` | 逻辑与，非零即真 |
| `01100010 << 3` | `00010000` | 左移补 0，移出的位丢掉 |
| `10100010 >> 2`（逻辑） | `00101000` | 补 0 |
| `10100010 >> 2`（算术） | `11101000` | 复制符号位 |

C 只规定移位量为负或不小于字长是未定义行为；**有符号负数右移是 implementation-defined**，GCC 做算术右移（实测 `-15213 >> 1 == -7607`），Java 用 `>>>` 表示逻辑右移。

<details markdown="1">
<summary>English</summary>

C applies `& | ~ ^` bitwise, which doubles as set arithmetic: a `w`-bit vector denotes a subset of `{0,…,w−1}`, with `&` intersection, `|` union, `^` symmetric difference, `~` complement. Masking rests entirely on this:

```c
#include <stdio.h>
int main(void) {
    unsigned x = 0x69;
    printf("x & 0xFF   = 0x%02X\n", x & 0xFF);
    printf("x | 0x0F   = 0x%02X\n", x | 0x0F);
    printf("x ^ 0xFF   = 0x%02X\n", x ^ 0xFF);
    printf("x && 0x55  = %d\n", 0x69 && 0x55);
    printf("x &  0x55  = 0x%02X\n", 0x69 & 0x55);
    printf("-15213 >> 1 = %d\n", -15213 >> 1);
    printf("(short)0x12345678 = 0x%04X\n", (short)0x12345678);
    return 0;
}
```

```bash
gcc -Og -o bits bits.c && ./bits
# x & 0xFF   = 0x69
# x | 0x0F   = 0x6F
# x ^ 0xFF   = 0x96
# x && 0x55  = 1
# x &  0x55  = 0x41
# -15213 >> 1 = -7607
# (short)0x12345678 = 0x5678
```

Note the third and fourth lines: `&&` yields 0 or 1, while `&` computes `0x41` bitwise. `&&` also short-circuits, which is why `p && *p` never dereferences a null pointer; the slides call mixing up `&&` and `&` one of the most common C oopsies.

| Expression | Result | Why |
| --- | --- | --- |
| `0x69 & 0x55` | `0x41` | Bitwise and |
| `0x69 && 0x55` | `1` | Logical and, nonzero is true |
| `01100010 << 3` | `00010000` | Left shift fills with 0 and drops shifted-out bits |
| `10100010 >> 2` (logical) | `00101000` | Fills with 0 |
| `10100010 >> 2` (arithmetic) | `11101000` | Replicates the sign bit |

C only says that shifting by a negative amount or by at least the word size is undefined behavior; **right-shifting a negative signed value is implementation-defined**. GCC performs an arithmetic shift (measured: `-15213 >> 1 == -7607`, not `-7606`), and Java gives logical right shift its own operator, `>>>`.

</details>

## 4. 无符号与补码：范围是推出来的

两种编码只差最高位的权重：

```
B2U(x) = Σ xi·2^i                     (i = 0 … w−1)
B2T(x) = −x(w−1)·2^(w−1) + Σ xi·2^i   (i = 0 … w−2)
```

无符号的最大值是"每一位都取 1"：`Σ 2^i = 2^w − 1`。补码的最大值让符号位取 0、其余全取 1，正好是 `2^(w−1) − 1`；最小值让符号位取 1、其余取 0，就是 `−2^(w−1)`。两者相差 1（`|TMin| = TMax + 1`），因为 0 占了非负那一半，这就是范围不对称的全部原因。

| w | 8 | 16 | 32 | 64 |
| --- | --- | --- | --- | --- |
| `UMax = 2^w − 1` | 255 | 65 535 | 4 294 967 295 | 18 446 744 073 709 551 615 |
| `TMax = 2^(w−1) − 1` | 127 | 32 767 | 2 147 483 647 | 9 223 372 036 854 775 807 |
| `TMin = −2^(w−1)` | −128 | −32 768 | −2 147 483 648 | −9 223 372 036 854 775 808 |

`15213 = 0x3B6D`，取负是 `0x10000 − 0x3B6D = 0xC493`（16 位字）。C 的 `limits.h` 把这些常数变成名字（`INT_MAX`、`INT_MIN`、`ULONG_MAX`），但值随平台变。取补码最小值不要写 `-2147483648`（一元负号作用在 `2147483648` 上，后者在 32 位 `int` 里已溢出），写 `INT_MIN` 或 `-2147483647 - 1`。

<details markdown="1">
<summary>English</summary>

The two encodings differ only in the weight of the most significant bit:

```
B2U(x) = Σ xi·2^i                     (i = 0 … w−1)
B2T(x) = −x(w−1)·2^(w−1) + Σ xi·2^i   (i = 0 … w−2)
```

The largest unsigned value sets every bit: `Σ 2^i = 2^w − 1`. The largest two's-complement value clears the sign bit and sets the rest, giving `2^(w−1) − 1`; the smallest sets the sign bit and clears the rest, giving `−2^(w−1)`. They differ by one (`|TMin| = TMax + 1`) because zero occupies part of the nonnegative half — that is the whole reason the two's-complement range is asymmetric.

| w | 8 | 16 | 32 | 64 |
| --- | --- | --- | --- | --- |
| `UMax = 2^w − 1` | 255 | 65 535 | 4 294 967 295 | 18 446 744 073 709 551 615 |
| `TMax = 2^(w−1) − 1` | 127 | 32 767 | 2 147 483 647 | 9 223 372 036 854 775 807 |
| `TMin = −2^(w−1)` | −128 | −32 768 | −2 147 483 648 | −9 223 372 036 854 775 808 |

`15213 = 0x3B6D`, so its negation is `0x10000 − 0x3B6D = 0xC493` in a 16-bit word. C's `limits.h` gives these constants names (`INT_MAX`, `INT_MIN`, `ULONG_MAX`), but the values are platform dependent. Never write `-2147483648` for the minimum: that is unary minus on `2147483648`, which already overflows a 32-bit `int`. Write `INT_MIN` or `-2147483647 - 1`.

</details>

## 5. 转换、符号扩展与截断

有符号与无符号互转**不改位模式**，只改解释，所以在 4 位下 `1000` 既是 8 也是 −8。负数转无符号要加 `2^w`，无符号转有符号遇到大于 `TMax` 的要减 `2^w`。危险的是隐式转换：一个表达式里同时出现有符号与无符号，有符号那个会被当成无符号，连 `<`、`>` 也一样，于是 `-1 > 0U` 为真。

扩展与截断各一条规则：

- **符号扩展**：把符号位复制 k 份。`short y = -15213`（`C4 93`）扩成 `int` 是 `FF FF C4 93`，x86-64 用 `movslq`；无符号则零扩展（`movzbl`/`movzwl`）。
- **截断**：直接砍掉高位，结果按目标宽度重新解释，等价于取模 `2^w`。`(short) 0x12345678` 得 `0x5678`（实测）。

教材 2.2.8 的告诫围绕一个入口：用 `unsigned` 当循环变量又往下数。

```c
unsigned i;
for (i = cnt - 2; i >= 0; i--)   /* i 永远 >= 0，死循环 */
    a[i] += a[i+1];
```

改成 `i < cnt` 或用 `size_t` 才是讲义的"正确写法"；`0 - 1` 在无符号里是 `UMax`，这是标准保证的模算术。

<details markdown="1">
<summary>English</summary>

Signed-to-unsigned and back **change no bits**, only the interpretation, so in 4 bits `1000` is both 8 and −8. Converting a negative value to unsigned adds `2^w`; converting an unsigned value above `TMax` to signed subtracts `2^w`. The danger is implicit conversion: when one expression mixes signed and unsigned, the signed operand is treated as unsigned, comparisons included, so `-1 > 0U` is true.

Expansion and truncation have one rule each:

- **Sign extension**: replicate the sign bit k times. `short y = -15213` (`C4 93`) becomes `FF FF C4 93` as an `int`, which x86-64 does with `movslq`; unsigned values are zero-extended instead (`movzbl`/`movzwl`).
- **Truncation**: drop the high bits and reinterpret at the target width, which is the same as reducing modulo `2^w`. `(short) 0x12345678` gives `0x5678` (measured).

The advice in section 2.2.8 centres on one trap: using `unsigned` as a loop index while counting down.

```c
unsigned i;
for (i = cnt - 2; i >= 0; i--)   /* i 永远 >= 0，死循环 */
    a[i] += a[i+1];
```

Writing `i < cnt`, or simply using `size_t`, is the form the slides call correct; `0 - 1` is `UMax` in unsigned arithmetic, and the standard guarantees that modular behavior rather than leaving it undefined.

</details>

## 6. 加法、取负、溢出与条件码；乘法与除以 2 的幂

教材 2.3 的主线：**有符号与无符号加法在位级上是同一个运算**，区别只在溢出怎么算。硬件算 `w+1` 位真和再丢掉最高位：

- 无符号溢出的标志是丢掉的进位，也就是 `CF`；
- 有符号溢出的判据是"两个同号相加得到异号"，硬件给出 `OF`。

条件码 `ZF`（结果为零）、`SF`（结果为负）、`CF`、`OF` 由 `addq` 顺手设置；`jl`（有符号小于）看 `SF ≠ OF`，`jb`（无符号小于）看 `CF = 1`。取负是 `~x + 1`，因为 `~x + x = -1`；`TMin` 取负还是 `TMin`，这是唯一的例外。

无符号回绕是**定义好的**模 `2^w` 算术；有符号溢出是 C 的**未定义行为**，编译器可以假定它不发生（教材对这一点很明确）。想让溢出可见，就用 `-fsanitize=signed-integer-overflow` 让运行时检查报错，而不是靠观察结果。

乘法：`mulq` 是无符号，积放 `rdx:rax` 共 128 位；`imulq` 有符号，单操作数形式同样写 `rdx:rax`，两操作数形式 `imulq %rsi, %rax` 只留低 64 位并在溢出时置 `OF`/`CF`。低 `w` 位对有符号与无符号完全相同，所以 C 的 `*` 只看低位。

编译器不会真去乘，它会拆成 `lea` 与移位（教材 2.3.6，本机 `gcc -Og -S` 实测）：

```
mul12:
	leaq	(%rdi,%rdi,2), %rax     # t = x + x*2 = 3x
	salq	$2, %rax                # t << 2  = 12x

udiv8:
	movq	%rdi, %rax
	shrq	$3, %rax                # 逻辑右移：无符号除 8

idiv8:
	leaq	7(%rdi), %rax           # 7 = 2^3 - 1，偏置
	testq	%rdi, %rdi
	cmovns	%rdi, %rax              # 非负就不用偏置
	sarq	$3, %rax                # 算术右移
```

除以 2^k 用右移，但算术右移是向下取整（`-15213 >> 1 = -7607`），而 C 的 `/` 向零取整，所以负数要加偏置 `2^k − 1`。讲义给的形如 `(x + (1<<k) - 1) >> k`，反汇编是 `testq`/`js`/`addq $7`；本机 gcc 16.2.1 改用 `cmovns` 把分支变成条件传送，语义相同。

<details markdown="1">
<summary>English</summary>

The thread running through section 2.3: **signed and unsigned addition are one bit-level operation**, and only the definition of overflow differs. The hardware computes the true `w+1`-bit sum and drops the top bit:

- For unsigned, the discarded carry out is the overflow flag, `CF`;
- For signed, the test is "two operands of the same sign producing the opposite sign", which the hardware reports as `OF`.

The condition codes `ZF` (result zero), `SF` (result negative), `CF` and `OF` are set as a side effect of `addq`; `jl` (signed less) looks at `SF ≠ OF` and `jb` (unsigned less) looks at `CF = 1`. Negation is `~x + 1` because `~x + x = -1`; the single exception is `TMin`, whose negation is itself.

Unsigned wraparound is **well-defined** arithmetic modulo `2^w`; signed overflow is **undefined behavior** in C and the compiler may assume it never happens (the textbook is explicit about this). To make overflow visible, build with `-fsanitize=signed-integer-overflow` and let the runtime report it rather than trying to read the result.

Multiplication: `mulq` is unsigned and writes the 128-bit product to `rdx:rax`; `imulq` is signed, the one-operand form also writes `rdx:rax`, and the two-operand form `imulq %rsi, %rax` keeps only the low 64 bits while setting `OF`/`CF` on overflow. The low `w` bits are identical for both, which is why C's `*` only looks at those.

The compiler mostly does not multiply at all; it decomposes into `lea` and shifts (section 2.3.6, `gcc -Og -S` on this machine):

```
mul12:
	leaq	(%rdi,%rdi,2), %rax     # t = x + x*2 = 3x
	salq	$2, %rax                # t << 2  = 12x

udiv8:
	movq	%rdi, %rax
	shrq	$3, %rax                # 逻辑右移：无符号除 8

idiv8:
	leaq	7(%rdi), %rax           # 7 = 2^3 - 1，偏置
	testq	%rdi, %rdi
	cmovns	%rdi, %rax              # 非负就不用偏置
	sarq	$3, %rax                # 算术右移
```

Dividing by 2^k is a right shift, but arithmetic shift rounds toward −∞ while C's `/` rounds toward zero, so negative dividends need a bias of `2^k − 1`. The slides give the form `(x + (1<<k) - 1) >> k` and show `testq`/`js`/`addq $7`; gcc 16.2.1 here uses `cmovns` to turn the branch into a conditional move, with the same semantics.

</details>

## 7. IEEE 754：字段、偏置与特殊值

一个浮点数在语义上是 `v = (−1)^s · M · 2^E`，位上有三段：

| 格式 | 总位 | s | exp | frac | bias | 正规化 E 范围 |
| --- | --- | --- | --- | --- | --- | --- |
| single | 32 | 1 | 8 | 23 | 127 | −126 … 127 |
| double | 64 | 1 | 11 | 52 | 1023 | −1022 … 1023 |
| extended | 80 | 1 | 15 | 63/64 | 16383 | Intel 的 `long double` |

偏置的公式是 `Bias = 2^(k−1) − 1`：8 位指数 → `2^7 − 1 = 127`；11 位 → `2^10 − 1 = 1023`。取这个值的理由是把无符号的指数域映射到以 0 为中心的区间，`Exp = 1…254` 对应 `E = −126…127`，两端 `Exp = 0` 与 `255` 被留作特殊值。尾数存的是小数部分，前导 1 隐含，所以 `M = 1.xxx…x`：`double` 的 52 位 frac 加隐含 1 得到 53 位精度。

把 `15213.0` 编码一遍：`15213 = 11101101101101₂ = 1.1101101101101₂ × 2^13`，所以 `E = 13`、`Exp = 13 + 127 = 140 = 10001100₂`，frac 是 `1101101101101` 后面补 10 个 0（共 23 位）：

```
0 10001100 11011011011010000000000
```

`exp` 全 0 时编码换成**非规格化数**：`E = 1 − Bias`，`M = 0.frac`，用来在 0 附近均匀铺开，避免下溢出现"突然断崖"。`exp` 全 1 时：frac 全 0 是 `±∞`，frac 非 0 是 `NaN`（`√−1`、`∞ − ∞`、`∞ × 0`）。`NaN` 与任何值比较都是无序的，所以 `NaN != NaN` 为真 —— 想让 `x == x` 恒成立必须排除 NaN。

<details markdown="1">
<summary>English</summary>

A floating-point value means `v = (−1)^s · M · 2^E`, spread over three bit fields:

| Format | Total bits | s | exp | frac | bias | Normalized E range |
| --- | --- | --- | --- | --- | --- | --- |
| single | 32 | 1 | 8 | 23 | 127 | −126 … 127 |
| double | 64 | 1 | 11 | 52 | 1023 | −1022 … 1023 |
| extended | 80 | 1 | 15 | 63/64 | 16383 | Intel's `long double` |

The bias formula is `Bias = 2^(k−1) − 1`: 8 exponent bits give `2^7 − 1 = 127`, 11 give `2^10 − 1 = 1023`. The reason for that value is that it maps the unsigned exponent field onto an interval centred on zero: `Exp = 1…254` covers `E = −126…127`, and the two ends `Exp = 0` and `255` are reserved for special values. The stored significand is only the fractional part, with an implied leading 1, so `M = 1.xxx…x` and `double`'s 52 frac bits plus that hidden 1 give 53 bits of precision.

Encoding `15213.0`: `15213 = 11101101101101₂ = 1.1101101101101₂ × 2^13`, so `E = 13`, `Exp = 13 + 127 = 140 = 10001100₂`, and frac is `1101101101101` padded with 10 zeros to 23 bits:

```
0 10001100 11011011011010000000000
```

When `exp` is all zeros the encoding switches to **denormalized values**: `E = 1 − Bias` and `M = 0.frac`, which spread representable values evenly near zero and avoid a cliff at underflow. When `exp` is all ones, frac of all zeros is `±∞` and a nonzero frac is `NaN` (`√−1`, `∞ − ∞`, `∞ × 0`). `NaN` compares unordered against everything, so `NaN != NaN` is true — making `x == x` always hold requires excluding NaN.

</details>

## 8. 舍入、浮点加法不满足结合律、编译器的自由度

IEEE 754 有四种舍入模式，默认**向偶数舍入**（round-to-even）：恰在两数中点时取最低位为 0 的那个。

| 模式 | $1.40 | $1.60 | $1.50 | $2.50 | −$1.50 |
| --- | --- | --- | --- | --- | --- |
| 向零 | $1 | $1 | $1 | $2 | −$1 |
| 向下（−∞） | $1 | $1 | $1 | $2 | −$2 |
| 向上（+∞） | $2 | $2 | $2 | $3 | −$1 |
| 向偶数（默认） | $1 | $2 | $2 | $2 | −$2 |

选偶数而不是"四舍五入"的原因：其它模式都有统计偏差，一列正数反复舍入会系统性偏大或偏小。"中点"在二进制里就是舍入位右边恰好是 `100…0₂`。

浮点运算的定义是"先算精确结果，再舍入一次"，所以它满足单调性，却**不满足结合律与分配律**。讲义的两个例子在本机（`gcc 16.2.1`，`float`）复现如下：

```c
#include <stdio.h>

int main(void) {
    float f = 3.14f;
    printf("%g\n", (f + 1e10f) - 1e10f);      /* 0 */
    printf("%g\n", f + (1e10f - 1e10f));      /* 3.14 */
    printf("%g\n", (1e20f * 1e20f) * 1e-20f); /* inf */
    printf("%g\n", 1e20f * (1e20f * 1e-20f)); /* 1e+20 */
    return 0;
}
```

```bash
gcc -Og -o fp fp.c && ./fp
```

原因可以算出来：`1e10 ≈ 2^33`，`float` 在那里相邻值的间隔是 `2^(33−23) = 2^10 = 1024`，加 3.14 直接被吞掉。同样的表达式用 `double` 会得到 `3.14`，因为 `double` 在 `2^33` 附近的间隔只有 `2^(33−52) = 2^−19 ≈ 1.9 × 10^−6`。

这正是编译器不能随便优化的原因：`(a+b)+c` 不能改写成 `a+(b+c)`，`x/x` 不能折叠成 1（`x` 可能是 0、∞ 或 NaN），`x == x` 不能折叠成真。GCC 只在 `-ffast-math` 下放弃这些保证，那个开关同时关掉 NaN 与 `-0.0` 的语义。

<details markdown="1">
<summary>English</summary>

IEEE 754 defines four rounding modes, the default being **round-to-even**: exactly halfway between two values, pick the one whose least significant bit is 0.

| Mode | $1.40 | $1.60 | $1.50 | $2.50 | −$1.50 |
| --- | --- | --- | --- | --- | --- |
| Toward zero | $1 | $1 | $1 | $2 | −$1 |
| Down (−∞) | $1 | $1 | $1 | $2 | −$2 |
| Up (+∞) | $2 | $2 | $2 | $3 | −$1 |
| To even (default) | $1 | $2 | $2 | $2 | −$2 |

The reason for choosing even over "round half up": every other mode is statistically biased, so a long column of positive numbers drifts consistently high or low. In binary, "halfway" means the bits right of the rounding position are exactly `100…0₂`.

Floating-point operations are defined as "compute exactly, then round once", so they are monotonic but **neither associative nor distributive**. The two examples from the slides reproduce on this machine (`gcc 16.2.1`, `float`):

```c
#include <stdio.h>

int main(void) {
    float f = 3.14f;
    printf("%g\n", (f + 1e10f) - 1e10f);      /* 0 */
    printf("%g\n", f + (1e10f - 1e10f));      /* 3.14 */
    printf("%g\n", (1e20f * 1e20f) * 1e-20f); /* inf */
    printf("%g\n", 1e20f * (1e20f * 1e-20f)); /* 1e+20 */
    return 0;
}
```

```bash
gcc -Og -o fp fp.c && ./fp
```

The reason is arithmetic: `1e10 ≈ 2^33`, where adjacent `float` values are `2^(33−23) = 2^10 = 1024` apart, so adding 3.14 is swallowed. The same expressions in `double` give `3.14`, because near `2^33` a `double`'s spacing is only `2^(33−52) = 2^−19 ≈ 1.9 × 10^−6`.

This is exactly why the compiler may not optimize freely: `(a+b)+c` cannot become `a+(b+c)`, `x/x` cannot fold to 1 (`x` might be 0, ∞ or NaN), and `x == x` cannot fold to true. GCC gives up those guarantees only under `-ffast-math`, which also discards NaN and `-0.0` semantics.

</details>

## 与 LAB

| LAB | 入口 | 关键约束 | 常见坑 |
| --- | --- | --- | --- |
| Data Lab（13 题） | [datalab.pdf](https://csapp.cs.cmu.edu/3e/datalab.pdf) / [datalab-handout.tar](https://csapp.cs.cmu.edu/3e/datalab-handout.tar) | 整数题只能用 `! ~ & ^ \| + << >>` 与直线代码（无循环无分支），常数不超过 8 位，每题有算子数上限 | 忘记 `TMin` 是自反的；`~0` 与 `0xFF` 混用；`-1` 当掩码 |
| 浮点题（`floatScale2` 等） | 同上 | 允许 `if`/循环，但**不许用浮点类型与浮点常量**，参数与返回值都是 `unsigned` | 非规格化数要单独处理；溢出要返回 `±∞` 而不是回绕 |
| 自测工具 | `make` 后跑 `./btest`、`./dlc -e bits.c`、`./driver.pl` | `dlc` 检查算子数与规则 | `#include <stdio.h>` 会干扰 `dlc`；声明必须在语句之前 |

<details markdown="1">
<summary>English</summary>

| Lab | Entry | Key constraints | Common pitfalls |
| --- | --- | --- | --- |
| Data Lab (13 puzzles) | [datalab.pdf](https://csapp.cs.cmu.edu/3e/datalab.pdf) / [datalab-handout.tar](https://csapp.cs.cmu.edu/3e/datalab-handout.tar) | Integer puzzles allow only `! ~ & ^ \| + << >>` in straight-line code (no loops, no branches), constants no longer than 8 bits, and a per-function operator cap | Forgetting that `TMin` is its own negation; mixing `~0` with `0xFF`; using `-1` as a mask |
| Floating-point puzzles (`floatScale2` etc.) | Same | `if` and loops are allowed, but **no floating-point types or constants**; arguments and results are `unsigned` | Denormalized inputs need their own branch; overflow must return `±∞` instead of wrapping |
| Self-check tools | After `make`, run `./btest`, `./dlc -e bits.c`, `./driver.pl` | `dlc` checks operator counts and the rules | `#include <stdio.h>` confuses `dlc`; declarations must precede statements |

</details>

## 参考

- 教材：第 2 章 2.1 Information Storage（2.1.1–2.1.9）/ 2.2 Integer Representations（2.2.1–2.2.8）/ 2.3 Integer Arithmetic（2.3.1–2.3.8）/ 2.4 Floating Point（2.4.1–2.4.6）/ 2.5 Summary
- 讲义：[`02-03-bits-ints.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/02-03-bits-ints.pdf)（第 2–3 讲）、[`04-float.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/04-float.pdf)（第 4 讲）
- 一手材料：[Data Lab writeup](https://csapp.cs.cmu.edu/3e/datalab.pdf)、[`datalab-handout.tar`](https://csapp.cs.cmu.edu/3e/datalab-handout.tar)、[官方 LAB 页](https://csapp.cs.cmu.edu/3e/labs.html)

<details markdown="1">
<summary>English</summary>

- Textbook: chapter 2, 2.1 Information Storage (2.1.1–2.1.9) / 2.2 Integer Representations (2.2.1–2.2.8) / 2.3 Integer Arithmetic (2.3.1–2.3.8) / 2.4 Floating Point (2.4.1–2.4.6) / 2.5 Summary
- Lectures: [`02-03-bits-ints.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/02-03-bits-ints.pdf) (lectures 2–3), [`04-float.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/04-float.pdf) (lecture 4)
- Primary sources: [Data Lab writeup](https://csapp.cs.cmu.edu/3e/datalab.pdf), [`datalab-handout.tar`](https://csapp.cs.cmu.edu/3e/datalab-handout.tar), [official lab page](https://csapp.cs.cmu.edu/3e/labs.html)

</details>
