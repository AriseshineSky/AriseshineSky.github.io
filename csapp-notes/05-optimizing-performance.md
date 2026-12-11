# 05 · 优化程序性能：把 CPE 压向关键路径的下界

**一句话：** 性能 = 指令数 × 每元素周期数（CPE），编译器负责前者的大头，程序员负责后者：消除优化阻碍、喂饱功能单元、缩短关键路径。

> 教材：CS:APP3e 第 5 章 Optimizing Program Performance（5.1–5.15）
> 讲义：[`10-optimization.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/10-optimization.pdf)（第 10 讲，2015-10-01）
> 视频：[15-213 Fall 2015 录像](https://scs.hosted.panopto.com/Panopto/Pages/Sessions/List.aspx#folderID=%22b96d90ae-9871-4fae-91e2-b1627b43e25e%22)
> 专栏：[CS:APP 双语笔记](/learning/csapp/)
> LAB：[Cache Lab](https://csapp.cs.cmu.edu/3e/cachelab.pdf) B 部分（trans 优化；完整 LAB 见第 6 章笔记）

## TL;DR

- 编译器的底线是不改变程序行为：过程调用（可能有副作用）与内存别名是两大优化阻碍，分析基本只在过程内、基于静态信息（5.1）
- `CPE = cycles / n`，`T = CPE×n + Overhead`；本机（i7-10700，gcc 16.2.1，`-O1`）实测 combine4 的 double 加法 CPE ≈4.0，2×2 展开 + 双累加器降到 ≈2.0 ≈ 4/2
- 三个基本优化：`vec_length` 移出循环、用指针直读代替逐元素函数调用、在寄存器里累加而不是每次写内存（combine1 → combine4）
- 讲义的 Haswell 数据：FP 乘延迟 5、每周期发射 1；FP 加延迟 3、发射 1；延迟下界由关键路径决定，吞吐下界由功能单元数量决定
- k×1 循环展开只减开销不破依赖；k×k 多累加器与重结合把 CPE 压向 `D/k`；浮点重结合会改变舍入结果，编译器不会替你做
- 分支预测错误要作废投机执行并重新取指，讲义只说代价是"多个时钟周期"；找热点用 gprof / Valgrind / perf

<details markdown="1">
<summary>English</summary>

- The compiler's bottom line is preserving program behavior: procedure calls (possible side effects) and memory aliasing are the two big optimization blockers, and analysis is mostly intra-procedural and static (5.1)
- `CPE = cycles / n` and `T = CPE×n + Overhead`; on this machine (i7-10700, gcc 16.2.1, `-O1`) combine4 measures ≈4.0 CPE for double addition, and 2×2 unrolling with two accumulators brings it to ≈2.0 ≈ 4/2
- Three basic optimizations: hoist `vec_length` out of the loop, replace per-element function calls with direct pointer access, and accumulate in a register instead of storing to memory every iteration (combine1 → combine4)
- The lecture's Haswell figures: FP multiply has latency 5 and issues 1 per cycle; FP add has latency 3 and issues 1 per cycle; the latency bound comes from the critical path, the throughput bound from the number of functional units
- k×1 loop unrolling only cuts overhead; k×k multiple accumulators and reassociation push CPE toward `D/k`; floating-point reassociation changes rounding, so the compiler will not do it for you
- A branch misprediction invalidates speculative work and refetches; the slides only say the cost is "multiple clock cycles"; find hot spots with gprof / Valgrind / perf

</details>

## 1. 编译器能做什么、不能做什么（5.1）

优化编译器做寄存器分配、指令选择与调度、死代码消除，但**不改变渐近复杂度**。根本约束是不能改变程序行为，所以遇到不确定就保守；分析基本只在过程内、基于静态信息（较新 GCC 会做单文件内的跨过程分析，不跨文件）。教材推荐调试用 `-Og`，`-O1/-O2/-O3` 逐级加强；本讲实测都用 `-O1`。

阻碍之一是**过程调用**：调用可能有副作用（改全局状态）、同样参数可能返回不同值，编译器只能当黑盒。讲义例子是字符串转小写：

```c
/* lower1: strlen 在循环条件里，每次迭代都调用 */
void lower1(char *s) {
    size_t i;
    for (i = 0; i < strlen(s); i++)
        if (s[i] >= 'A' && s[i] <= 'Z')
            s[i] -= ('A' - 'a');
}
/* lower2: 把调用移出循环（代码移动） */
void lower2(char *s) {
    size_t i;
    size_t len = strlen(s);
    for (i = 0; i < len; i++)
        if (s[i] >= 'A' && s[i] <= 'Z')
            s[i] -= ('A' - 'a');
}
```

```bash
gcc -O1 -S lower.c    # 看 lower1 循环体里的 call strlen
```

`strlen` 只能扫到 `'\0'`：长度 N 要调 N 次，各花 N、N−1、…、1 步，合计 O(N²)；讲义实测长度翻倍时间翻四倍，移出调用后变线性。另一阻碍是**内存别名**，见第 3 节。

<details markdown="1">
<summary>English</summary>

Optimizing compilers do register allocation, instruction selection and scheduling, and dead-code elimination, but they **do not change asymptotic complexity**. The fundamental constraint is preserving program behavior, so they stay conservative whenever uncertain; analysis is mostly intra-procedural and static (newer GCC does interprocedural analysis within one file, not across files). The textbook recommends `-Og` for debugging, with `-O1/-O2/-O3` progressively stronger; this lecture's measurements all use `-O1`.

One blocker is **procedure calls**: a call may have side effects (mutating global state) or return different values for the same arguments, so the compiler treats it as a black box. The lecture's example converts a string to lower case:

```c
/* lower1: strlen 在循环条件里，每次迭代都调用 */
void lower1(char *s) {
    size_t i;
    for (i = 0; i < strlen(s); i++)
        if (s[i] >= 'A' && s[i] <= 'Z')
            s[i] -= ('A' - 'a');
}
/* lower2: 把调用移出循环（代码移动） */
void lower2(char *s) {
    size_t i;
    size_t len = strlen(s);
    for (i = 0; i < len; i++)
        if (s[i] >= 'A' && s[i] <= 'Z')
            s[i] -= ('A' - 'a');
}
```

```bash
gcc -O1 -S lower.c    # 看 lower1 循环体里的 call strlen
```

`strlen` can only learn the length by scanning to `'\0'`: length N means N calls costing N, N−1, …, 1 steps, i.e. O(N²); the lecture measures that doubling the length quadruples lower1's time, and hoisting the call makes it linear. The other blocker is **memory aliasing**, in section 3.

</details>

## 2. 用 CPE 表达性能：测量模式与 combine 示例（5.2–5.3）

教材用**每元素周期数**（CPE）度量向量程序：`CPE = cycles / n`，`T = CPE×n + Overhead`，CPE 是 T–n 直线的斜率（讲义 CPE 图：psum1 斜率 9.0，psum2 6.0）。running example 是 `combine()`：对 `vec` 的元素做 `OP`（`+`/`*`，单位元 `IDENT` 0/1），`data_t` 可为 int/long/float/double。combine1 最朴素：循环条件调 `vec_length`，逐元素调带边界检查的 `get_vec_element`，累加器在 `*dest` 内存里。

测量用 x86 周期计数器（讲义代码 `clock.c` 的模式）：`rdtsc` 读时间戳，`start_counter()`/`get_counter()` 包住被测函数。注意睿频下 `rdtsc` 计的是固定频率 TSC 节拍而非核心周期：本笔记在被测函数前后各跑一条延迟 1 周期的串行整数加法链，标定 TSC/核心周期比例，连续跑 10 遍，12 轮取中位数，两次标定相差超 5%（频率漂移）的轮次作废。下面程序自包含可跑：

```c
/* cpe.c — CPE measurement, CS:APP3e 5.2-5.9 pattern (rdtsc + calibrated median)
 * gcc -O1 -o cpe cpe.c && ./cpe
 */
#include <stdio.h>
#include <stdlib.h>

typedef struct { long len; double *data; } vec;
static long vec_length(vec *v) { return v->len; }
static int get_vec_element(vec *v, long i, double *val) {
    if (i >= v->len) return 0;
    *val = v->data[i];
    return 1;
}

static unsigned hi0, lo0;
static void start_counter(void) {
    asm("rdtsc; movl %%edx,%0; movl %%eax,%1"
        : "=r"(hi0), "=r"(lo0) :: "%edx", "%eax");
}
static double get_counter(void) {
    unsigned hi, lo;
    asm("rdtsc; movl %%edx,%0; movl %%eax,%1"
        : "=r"(hi), "=r"(lo) :: "%edx", "%eax");
    return (double)(hi - hi0) * 4294967296.0 + (unsigned)(lo - lo0);
}
/* TSC ticks for a serial chain of latency-1 integer adds */
static double cal_ticks(long n) {
    long x = 0;
    start_counter();
    for (long i = 0; i < n; i++)
        asm volatile("addq $1, %0" : "+r"(x));
    return get_counter();
}

#define GEN1(NAME, OP, IDENT) \
static void NAME(vec *v, double *dest) { \
    *dest = IDENT; \
    for (long i = 0; i < vec_length(v); i++) { \
        double val; get_vec_element(v, i, &val); \
        *dest = *dest OP val; \
    } \
}
#define GEN4(NAME, OP, IDENT) \
static void NAME(vec *v, double *dest) { \
    long n = vec_length(v); double *d = v->data, t = IDENT; \
    for (long i = 0; i < n; i++) t = t OP d[i]; \
    *dest = t; \
}
#define GEN21(NAME, OP, IDENT) \
static void NAME(vec *v, double *dest) { \
    long n = vec_length(v), lim = n - 1; double *d = v->data, x = IDENT; \
    long i; \
    for (i = 0; i < lim; i += 2) x = (x OP d[i]) OP d[i+1]; \
    for (; i < n; i++) x = x OP d[i]; \
    *dest = x; \
}
#define GEN22(NAME, OP, IDENT) \
static void NAME(vec *v, double *dest) { \
    long n = vec_length(v), lim = n - 1; double *d = v->data; \
    double x0 = IDENT, x1 = IDENT; long i; \
    for (i = 0; i < lim; i += 2) { x0 = x0 OP d[i]; x1 = x1 OP d[i+1]; } \
    for (; i < n; i++) x0 = x0 OP d[i]; \
    *dest = x0 OP x1; \
}
GEN1(c1add, +, 0.0) GEN1(c1mul, *, 1.0)
GEN4(c4add, +, 0.0) GEN4(c4mul, *, 1.0)
GEN21(u21add, +, 0.0) GEN21(u21mul, *, 1.0)
GEN22(u22add, +, 0.0) GEN22(u22mul, *, 1.0)

typedef void (*fn)(vec *, double *);
/* Bracket the timed passes with two calibration chains run back-to-back
   under sustained load, so all three windows see the same core frequency.
   CPE = f_ticks / (passes*n) / ratio, ratio = cal_ticks / n_cal. */
static int dcmp(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}
/* median over rounds: robust to occasional frequency drift that slips
   past the 5% bracket check */
static double best_cpe(fn f, vec *v, long n, int reps) {
    double dest, ok[64], any[64];
    int nok = 0, nany = 0;
    long nc = 1 << 23;
    for (int r = 0; r < reps; r++) {
        double c1 = cal_ticks(nc);
        start_counter();
        for (int p = 0; p < 10; p++) f(v, &dest);
        double ft = get_counter();
        double c2 = cal_ticks(nc);
        double r1 = c1/nc, r2 = c2/nc;
        double cpe = ft / (10.0*n) / ((r1+r2)/2);
        any[nany++] = cpe;
        if (r1 > r2*1.05 || r2 > r1*1.05) continue;  /* frequency moved */
        ok[nok++] = cpe;
    }
    double *a = nok >= 3 ? ok : any;
    int m = nok >= 3 ? nok : nany;
    qsort(a, m, sizeof(double), dcmp);
    return a[m/2];
}
int main(void) {
    long n = 1 << 20;
    vec v = { n, malloc(n * sizeof(double)) };
    for (long i = 0; i < n; i++) v.data[i] = 1.0;
    volatile long z = 0;              /* warm up: let turbo settle */
    for (long i = 0; i < (1L << 29); i++) z += i;
    (void)z;
    struct { const char *name; fn add, mul; } t[] = {
        { "combine1 (-O1)", c1add, c1mul }, { "combine4", c4add, c4mul },
        { "unroll 2x1", u21add, u21mul },   { "unroll 2x2", u22add, u22mul },
    };
    printf("n=%ld  CPE = f_ticks/(passes*n)/ratio, ratio = TSC ticks per core cycle\n", n);
    for (int k = 0; k < 4; k++) {
        double ca = best_cpe(t[k].add, &v, n, 12);
        double cm = best_cpe(t[k].mul, &v, n, 12);
        printf("%-16s %6.2f %6.2f\n", t[k].name, ca, cm);
    }
    free(v.data);
    return 0;
}
```

本机实测（i7-10700，gcc 16.2.1，`-O1`，n = 2²⁰ = 1048576，每轮 10 遍，12 轮取中位数）。公式：`CPE = f_ticks / (passes×n) / ratio`，ratio = TSC 节拍/核心周期（标定链节拍数/加法数）：

| 方法 | double + | double * |
| --- | --- | --- |
| combine1（-O1） | 9.16 | 9.16 |
| combine4 | 4.00 | 4.04 |
| 展开 2×1 | 4.03 | 4.01 |
| 展开 2×2 | 2.03 | 2.07 |

推导：combine4 每元素一条串行 `addsd`/`mulsd`，CPE≈4 说明本机 double 加/乘延迟约 4 周期（延迟下界 4.00）；2×2 把链拆成两条，预测 `CPE = D/k = 4/2 = 2.00`，实测 ≈2.0，一致。对照讲义在 Haswell 上的实测（double 列）：

| 方法 | double + | double * |
| --- | --- | --- |
| combine1（-O1） | 10.17 | 11.14 |
| combine4 | 3.01 | 5.01 |
| 展开 2×1 | 3.01 | 5.01 |
| 展开 2×2 | 1.51 | 2.51 |
| 延迟下界 | 3.00 | 5.00 |
| 吞吐下界 | 1.00 | 0.50 |

下界随微体系结构而变（Haswell 加 3 乘 5，本机都是 4），不是常数。

<details markdown="1">
<summary>English</summary>

The textbook measures vector programs in **cycles per element** (CPE): `CPE = cycles / n`, `T = CPE×n + Overhead`, so CPE is the slope of the T-versus-n line (lecture CPE plot: psum1 slope 9.0, psum2 6.0). The running example is `combine()`: reduce the elements of a `vec` with `OP` (`+` or `*`, identity `IDENT` 0 or 1); `data_t` can be int, long, float, or double. combine1 is the naive version: `vec_length` in the loop condition, the bounds-checking `get_vec_element` per element, and the accumulator in memory at `*dest`.

Measurement uses the x86 cycle counter (the pattern of the lecture code `clock.c`): `rdtsc` reads the timestamp, `start_counter()`/`get_counter()` bracket the function. Caveat: under turbo, `rdtsc` counts fixed-frequency TSC ticks, not core cycles, so this note runs a serial chain of latency-1 integer adds immediately before and after the timed passes to calibrate the TSC-per-core-cycle ratio, takes the median over 12 rounds of 10 passes, and discards rounds whose two calibrations differ by more than 5% (frequency drift). The program below is self-contained and runnable:

```c
/* cpe.c — CPE measurement, CS:APP3e 5.2-5.9 pattern (rdtsc + calibrated median)
 * gcc -O1 -o cpe cpe.c && ./cpe
 */
#include <stdio.h>
#include <stdlib.h>

typedef struct { long len; double *data; } vec;
static long vec_length(vec *v) { return v->len; }
static int get_vec_element(vec *v, long i, double *val) {
    if (i >= v->len) return 0;
    *val = v->data[i];
    return 1;
}

static unsigned hi0, lo0;
static void start_counter(void) {
    asm("rdtsc; movl %%edx,%0; movl %%eax,%1"
        : "=r"(hi0), "=r"(lo0) :: "%edx", "%eax");
}
static double get_counter(void) {
    unsigned hi, lo;
    asm("rdtsc; movl %%edx,%0; movl %%eax,%1"
        : "=r"(hi), "=r"(lo) :: "%edx", "%eax");
    return (double)(hi - hi0) * 4294967296.0 + (unsigned)(lo - lo0);
}
/* TSC ticks for a serial chain of latency-1 integer adds */
static double cal_ticks(long n) {
    long x = 0;
    start_counter();
    for (long i = 0; i < n; i++)
        asm volatile("addq $1, %0" : "+r"(x));
    return get_counter();
}

#define GEN1(NAME, OP, IDENT) \
static void NAME(vec *v, double *dest) { \
    *dest = IDENT; \
    for (long i = 0; i < vec_length(v); i++) { \
        double val; get_vec_element(v, i, &val); \
        *dest = *dest OP val; \
    } \
}
#define GEN4(NAME, OP, IDENT) \
static void NAME(vec *v, double *dest) { \
    long n = vec_length(v); double *d = v->data, t = IDENT; \
    for (long i = 0; i < n; i++) t = t OP d[i]; \
    *dest = t; \
}
#define GEN21(NAME, OP, IDENT) \
static void NAME(vec *v, double *dest) { \
    long n = vec_length(v), lim = n - 1; double *d = v->data, x = IDENT; \
    long i; \
    for (i = 0; i < lim; i += 2) x = (x OP d[i]) OP d[i+1]; \
    for (; i < n; i++) x = x OP d[i]; \
    *dest = x; \
}
#define GEN22(NAME, OP, IDENT) \
static void NAME(vec *v, double *dest) { \
    long n = vec_length(v), lim = n - 1; double *d = v->data; \
    double x0 = IDENT, x1 = IDENT; long i; \
    for (i = 0; i < lim; i += 2) { x0 = x0 OP d[i]; x1 = x1 OP d[i+1]; } \
    for (; i < n; i++) x0 = x0 OP d[i]; \
    *dest = x0 OP x1; \
}
GEN1(c1add, +, 0.0) GEN1(c1mul, *, 1.0)
GEN4(c4add, +, 0.0) GEN4(c4mul, *, 1.0)
GEN21(u21add, +, 0.0) GEN21(u21mul, *, 1.0)
GEN22(u22add, +, 0.0) GEN22(u22mul, *, 1.0)

typedef void (*fn)(vec *, double *);
/* Bracket the timed passes with two calibration chains run back-to-back
   under sustained load, so all three windows see the same core frequency.
   CPE = f_ticks / (passes*n) / ratio, ratio = cal_ticks / n_cal. */
static int dcmp(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}
/* median over rounds: robust to occasional frequency drift that slips
   past the 5% bracket check */
static double best_cpe(fn f, vec *v, long n, int reps) {
    double dest, ok[64], any[64];
    int nok = 0, nany = 0;
    long nc = 1 << 23;
    for (int r = 0; r < reps; r++) {
        double c1 = cal_ticks(nc);
        start_counter();
        for (int p = 0; p < 10; p++) f(v, &dest);
        double ft = get_counter();
        double c2 = cal_ticks(nc);
        double r1 = c1/nc, r2 = c2/nc;
        double cpe = ft / (10.0*n) / ((r1+r2)/2);
        any[nany++] = cpe;
        if (r1 > r2*1.05 || r2 > r1*1.05) continue;  /* frequency moved */
        ok[nok++] = cpe;
    }
    double *a = nok >= 3 ? ok : any;
    int m = nok >= 3 ? nok : nany;
    qsort(a, m, sizeof(double), dcmp);
    return a[m/2];
}
int main(void) {
    long n = 1 << 20;
    vec v = { n, malloc(n * sizeof(double)) };
    for (long i = 0; i < n; i++) v.data[i] = 1.0;
    volatile long z = 0;              /* warm up: let turbo settle */
    for (long i = 0; i < (1L << 29); i++) z += i;
    (void)z;
    struct { const char *name; fn add, mul; } t[] = {
        { "combine1 (-O1)", c1add, c1mul }, { "combine4", c4add, c4mul },
        { "unroll 2x1", u21add, u21mul },   { "unroll 2x2", u22add, u22mul },
    };
    printf("n=%ld  CPE = f_ticks/(passes*n)/ratio, ratio = TSC ticks per core cycle\n", n);
    for (int k = 0; k < 4; k++) {
        double ca = best_cpe(t[k].add, &v, n, 12);
        double cm = best_cpe(t[k].mul, &v, n, 12);
        printf("%-16s %6.2f %6.2f\n", t[k].name, ca, cm);
    }
    free(v.data);
    return 0;
}
```

Measured on this machine (i7-10700, gcc 16.2.1, `-O1`, n = 2²⁰ = 1048576, 10 passes per round, median of 12 rounds). Formula: `CPE = f_ticks / (passes×n) / ratio`, where ratio = TSC ticks per core cycle (calibration-chain ticks / adds):

| Method | double + | double * |
| --- | --- | --- |
| combine1 (-O1) | 9.16 | 9.16 |
| combine4 | 4.00 | 4.04 |
| unroll 2×1 | 4.03 | 4.01 |
| unroll 2×2 | 2.03 | 2.07 |

Derivation: combine4 issues one serial `addsd`/`mulsd` per element, so CPE≈4 says this machine's double add/multiply latency is about 4 cycles (latency bound 4.00). 2×2 splits the chain in two, predicting `CPE = D/k = 4/2 = 2.00`; the measurement ≈2.0 agrees. For comparison, the lecture's Haswell measurements (double columns):

| Method | double + | double * |
| --- | --- | --- |
| combine1 (-O1) | 10.17 | 11.14 |
| combine4 | 3.01 | 5.01 |
| unroll 2×1 | 3.01 | 5.01 |
| unroll 2×2 | 1.51 | 2.51 |
| Latency bound | 3.00 | 5.00 |
| Throughput bound | 1.00 | 0.50 |

The bounds vary with the microarchitecture (Haswell: add 3, multiply 5; here: both 4); they are not constants.

</details>

## 3. 三个基本优化：代码移动、减少调用、消除内存引用（5.4–5.6）

**代码移动与强度削弱**（5.4）：把结果不变的计算移出循环。`set_row` 把 `n*i` 提为 `ni`，`-O1` 汇编只做一次 `imulq` 加 `leaq` 行指针；再进一步用 `ni += n` 代替乘法，`(i-1)*n`、`i*n`、`(i+1)*n` 共享一次 `i*n`（3 次乘法 → 1 次）。

**减少过程调用**（5.5）：combine1 每元素调 `get_vec_element` 做边界检查；combine4 改用 `get_vec_start` 拿指针直接索引，并把 `vec_length` 移出循环。

**消除不必要的内存引用**（5.6）：combine1 每次迭代读写 `*dest`；combine4 用局部变量 `t` 在寄存器累加，最后写回。编译器不能自动做，因为**别名**：两个指针可能指向同一位置。讲义例子：

```c
/* sum_rows1: 中间结果写内存 */
void sum_rows1(double *a, double *b, long n) {
    long i, j;
    for (i = 0; i < n; i++) {
        b[i] = 0;
        for (j = 0; j < n; j++)
            b[i] += a[i*n + j];
    }
}
/* sum_rows2: 寄存器累加，消除别名顾虑 */
void sum_rows2(double *a, double *b, long n) {
    long i, j;
    for (i = 0; i < n; i++) {
        double val = 0;
        for (j = 0; j < n; j++)
            val += a[i*n + j];
        b[i] = val;
    }
}
```

```bash
gcc -O1 -S sum_rows.c   # 对比两个内层循环
```

取 `double A[9] = {0,1,2,4,8,16,32,64,128}; double *B = A+3;`，调 `sum_rows1(A, B, 3)`：i=0 把 A[3] 改成 3；i=1 先清零 A[4] 再累加 a[3]+a[4]+a[5] = 3+3+16 = 22（a[4] 已被自己改过）；i=2 得 32+64+128 = 224。B 最终 [3, 22, 224]：写 `b[i]` 改变了后续读 `a` 的结果，编译器必须保留每次存储。讲义的 `-O1` 内层循环（AT&T）：

```
# sum_rows1 内层循环：每次迭代 load + add + store
movsd   (%rsi,%rax,8), %xmm0    # 读 b[i]
addsd   (%rdi), %xmm0           # 加 a[i*n+j]
movsd   %xmm0, (%rsi,%rax,8)    # 写回 b[i]
# sum_rows2 内层循环：只剩 load + add
addsd   (%rdi), %xmm0
```

本机 gcc 16.2.1 `-O1` 的 combine4（`objdump -d cpe`）同样把累加器留在 `%xmm0`：

```
16e0: f2 0f 58 00    addsd  (%rax),%xmm0
16e4: 48 83 c0 08    add    $0x8,%rax
16e8: 48 39 d0       cmp    %rdx,%rax
16eb: 75 f3          jne    16e0 <c4add+0x14>
```

引入局部累加器，等于告诉编译器"这里没有别名"。

<details markdown="1">
<summary>English</summary>

**Code motion and strength reduction** (5.4): move computations with invariant results out of the loop. `set_row` hoists `n*i` into `ni`; the `-O1` assembly does one `imulq` plus a `leaq` row pointer. Further, `ni += n` replaces the multiply, and `(i-1)*n`, `i*n`, `(i+1)*n` share one `i*n` (3 multiplies → 1).

**Reducing procedure calls** (5.5): combine1 calls the bounds-checking `get_vec_element` for every element; combine4 takes the pointer from `get_vec_start` and indexes directly, with `vec_length` hoisted out of the loop.

**Eliminating unneeded memory references** (5.6): combine1 reads and writes `*dest` every iteration; combine4 accumulates in the local `t` (a register) and stores once at the end. The compiler cannot do this automatically because of **aliasing**: two pointers may refer to the same location. The lecture's example:

```c
/* sum_rows1: 中间结果写内存 */
void sum_rows1(double *a, double *b, long n) {
    long i, j;
    for (i = 0; i < n; i++) {
        b[i] = 0;
        for (j = 0; j < n; j++)
            b[i] += a[i*n + j];
    }
}
/* sum_rows2: 寄存器累加，消除别名顾虑 */
void sum_rows2(double *a, double *b, long n) {
    long i, j;
    for (i = 0; i < n; i++) {
        double val = 0;
        for (j = 0; j < n; j++)
            val += a[i*n + j];
        b[i] = val;
    }
}
```

```bash
gcc -O1 -S sum_rows.c   # 对比两个内层循环
```

Take `double A[9] = {0,1,2,4,8,16,32,64,128}; double *B = A+3;` and call `sum_rows1(A, B, 3)`: i=0 changes A[3] to 3; i=1 first zeroes A[4], then accumulates a[3]+a[4]+a[5] = 3+3+16 = 22 (a[4] was modified by the loop itself); i=2 yields 32+64+128 = 224. B ends up [3, 22, 224]: writing `b[i]` changes what later reads of `a` return, so the compiler must keep every store. The lecture's `-O1` inner loops (AT&T):

```
# sum_rows1 内层循环：每次迭代 load + add + store
movsd   (%rsi,%rax,8), %xmm0    # 读 b[i]
addsd   (%rdi), %xmm0           # 加 a[i*n+j]
movsd   %xmm0, (%rsi,%rax,8)    # 写回 b[i]
# sum_rows2 内层循环：只剩 load + add
addsd   (%rdi), %xmm0
```

On this machine, gcc 16.2.1 `-O1` likewise keeps combine4's accumulator in `%xmm0` (`objdump -d cpe`):

```
16e0: f2 0f 58 00    addsd  (%rax),%xmm0
16e4: 48 83 c0 08    add    $0x8,%rax
16e8: 48 39 d0       cmp    %rdx,%rax
16eb: 75 f3          jne    16e0 <c4add+0x14>
```

Introducing a local accumulator is your way of telling the compiler "there is no aliasing here".

</details>

## 4. 现代处理器模型：延迟下界与吞吐下界（5.7）

超标量处理器每周期**发射并执行多条指令**：指令控制（取指、译码、分支预测）把指令流变成操作，乱序调度到功能单元，结果按序退休。功能单元是流水线的：讲义例子中延迟 3 周期的乘法器，3 个乘法 7 个周期完成。

讲义给出的 Haswell 功能单元：2 个 load（带地址计算）、1 个 store（带地址计算）、4 个整数单元、2 个 FP 乘、1 个 FP 加、1 个 FP 除。延迟与发射特性（讲义 Haswell 表）：

| 指令 | 延迟（周期） | 发射间隔（周期） |
| --- | --- | --- |
| Load / Store | 4 | 1 |
| 整数乘法 | 3 | 1 |
| 整数除法 | 3–30 | 3–30 |
| 单/双精度 FP 乘 | 5 | 1 |
| 单/双精度 FP 加 | 3 | 1 |
| 单/双精度 FP 除 | 3–15 | 3–15 |

除法流水不起来（发射间隔 = 延迟），乘法每周期可进一条。两条下界：**延迟下界** = 关键路径（最长数据依赖链）延迟之和 / 元素数；**吞吐下界** = 每元素操作数 / 功能单元每周期发射能力。combine4 的 `t = t OP d[i]` 是串行链，CPE 钉在 OP 延迟上（Haswell 加 3.00 乘 5.00，本机 ≈4）。吞吐下界与依赖无关：2 个 FP 乘单元 → double 乘 1/2 = 0.50；1 个 FP 加单元 → 1.00；整数加受每周期 2 个 load 限制 → 0.50。优化就是把 CPE 从延迟下界压向吞吐下界。

<details markdown="1">
<summary>English</summary>

A superscalar processor **issues and executes multiple instructions per cycle**: instruction control (fetch, decode, branch prediction) turns the stream into operations, schedules them out of order onto the functional units, and retires results in order. Units are pipelined: in the lecture's example, a multiplier with 3-cycle latency completes 3 multiplies in 7 cycles.

The lecture lists these Haswell functional units: 2 load (with address computation), 1 store (with address computation), 4 integer, 2 FP multiply, 1 FP add, 1 FP divide. Latency and issue characteristics (lecture Haswell table):

| Instruction | Latency (cycles) | Issue interval (cycles) |
| --- | --- | --- |
| Load / Store | 4 | 1 |
| Integer multiply | 3 | 1 |
| Integer divide | 3–30 | 3–30 |
| Single/double FP multiply | 5 | 1 |
| Single/double FP add | 3 | 1 |
| Single/double FP divide | 3–15 | 3–15 |

Division does not pipeline (issue interval equals latency); multiplication accepts one per cycle. Two bounds: the **latency bound** is the critical-path (longest data-dependence chain) latency sum divided by the element count; the **throughput bound** is operations per element divided by unit issue capacity per cycle. combine4's `t = t OP d[i]` is a serial chain, pinning CPE to the latency of OP (Haswell: add 3.00, multiply 5.00; here ≈4). The throughput bound is dependence-free: 2 FP multiply units → double multiply 1/2 = 0.50; 1 FP add unit → 1.00; integer addition, limited by 2 loads per cycle → 0.50. Optimization pushes CPE from the latency bound toward the throughput bound.

</details>

## 5. 循环展开与并行：多累加器与重结合（5.8–5.9）

**k×1 展开**：一次迭代做 k 个元素的 OP，循环开销与分支数除以 k，但依赖链没断——`x = (x OP d[i]) OP d[i+1]` 仍是串行。本机实测 2×1 与 combine4 几乎相同（4.03 vs 4.00）；讲义里只有整数加受益（1.27 → 1.01，到达延迟下界）。

**k×k 展开 + 多累加器**：k 个独立累加器各走一条链，最后合并。n 个元素、OP 延迟 D 时约需 `(n/k + 1)×D` 个周期，`CPE ≈ D/k`。本机 2×2 实测 ≈2.0，与预测 4/2 = 2.00 一致；讲义 Haswell 2×2 把 double 乘从 5.01 压到 2.51。

**重结合**（2×1a）：改括号为 `x = x OP (d[i] OP d[i+1])`，相邻元素先算、与累加器无关，关键路径减半。**浮点加/乘不满足结合律**，重结合改变舍入结果，编译器不会自动做（除非 `-ffast-math`）；整数加/乘在不溢出前提下可重排，有符号溢出本身是未定义行为。

展开度 L 必须是 K 的倍数；收益递减，不能超吞吐下界，短向量要付尾部清理开销。再往上是 SIMD：AVX2 的 16 个 YMM 寄存器各 32 字节（8 float 或 4 double），一条指令并行算完（`gcc -O3 -mavx2`，Web Aside `opt:simd`）；讲义向量最好成绩 double 乘 0.16 CPE。

<details markdown="1">
<summary>English</summary>

**k×1 unrolling**: one iteration performs the OP for k elements, dividing loop overhead and branch count by k, but the dependence chain is unbroken — `x = (x OP d[i]) OP d[i+1]` is still serial. Here 2×1 measures essentially the same as combine4 (4.03 vs 4.00); in the lecture only integer addition benefits (1.27 → 1.01, reaching the latency bound).

**k×k unrolling with multiple accumulators**: k independent accumulators each run their own chain and merge at the end. With n elements and OP latency D, about `(n/k + 1)×D` cycles are needed, so `CPE ≈ D/k`. The local 2×2 measurement is ≈2.0, matching the predicted 4/2 = 2.00; on the lecture's Haswell, 2×2 cuts double multiply from 5.01 to 2.51.

**Reassociation** (2×1a): reparenthesize as `x = x OP (d[i] OP d[i+1])` so neighboring elements combine first, independent of the accumulator; the critical path halves. **Floating-point add/multiply are not associative**, reassociation changes rounding, and the compiler will not do it automatically (absent `-ffast-math`); integer add/multiply may be reordered when overflow is impossible, and signed overflow itself is undefined behavior.

The unrolling factor L must be a multiple of K; returns diminish, you cannot beat the throughput bound, and short vectors pay for cleanup. Beyond that lies SIMD: AVX2's 16 YMM registers hold 32 bytes each (8 floats or 4 doubles), processed by one instruction (`gcc -O3 -mavx2`, Web Aside `opt:simd`); the lecture's best vector result for double multiply is 0.16 CPE.

</details>

## 6. 限制因素：寄存器溢出、分支预测、内存性能（5.10–5.12）

讲义汇总（Haswell，int 加 / int 乘 / double 加 / double 乘）：最好 0.54 / 1.01 / 1.01 / 0.52，延迟下界 1.00 / 3.00 / 3.00 / 5.00，吞吐下界 0.50 / 1.00 / 1.00 / 0.50——已贴着吞吐下界，相对未优化的 combine1 整数加 22.68 提升 22.68/0.54 = 42 倍。

**寄存器溢出**（5.11.1）：累加器超出寄存器数量时局部变量被放回栈上，访问变内存读写，反而更慢。讲义 double 乘扫描：K=10、L=10 得 0.51，K=12 反而 0.52。

**分支预测**（5.11.2）：指令控制跑在执行前面，遇条件分支就预测并投机执行，但**不改寄存器与内存的架构状态**；预测错则作废投机指令、重新取指。讲义只说代价是"多个时钟周期，可能成为主要性能限制"，未给数值。循环出口那次误预测摊到 n 次迭代可忽略；伤的是数据依赖的不可预测分支。

**内存性能**（5.12，教材内容，本讲未展开）：Haswell 每周期最多 2 load、1 store，load 流水化（延迟 4、发射 1）。store 先进存储缓冲再落缓存/内存，**随后的 load 必须检查缓冲中有无别名地址**（store-to-load 转发），"写后读"形成真实依赖——这正是 `sum_rows1` 每迭代写 `b[i]` 慢的硬件原因。

<details markdown="1">
<summary>English</summary>

The lecture's summary (Haswell; int add / int multiply / double add / double multiply): best 0.54 / 1.01 / 1.01 / 0.52, latency bounds 1.00 / 3.00 / 3.00 / 5.00, throughput bounds 0.50 / 1.00 / 1.00 / 0.50 — right at the throughput bounds, 22.68/0.54 = 42× over unoptimized combine1 integer add (22.68).

**Register spilling** (5.11.1): when accumulators exhaust the register file, locals go back on the stack and accesses become memory reads/writes — slower, not faster. In the lecture's double-multiply sweep, K=10 with L=10 gives 0.51 while K=12 gives 0.52.

**Branch prediction** (5.11.2): instruction control runs ahead of execution, predicting conditional branches and executing speculatively **without modifying architectural register or memory state**; on a misprediction it invalidates the speculative instructions and refetches. The slides only say the cost is "multiple clock cycles, possibly a major performance limiter", without a number. The loop-exit misprediction amortizes over n iterations and is negligible; what hurts is unpredictable, data-dependent branches.

**Memory performance** (5.12, textbook material, not expanded in this lecture): Haswell sustains at most 2 loads and 1 store per cycle; loads are pipelined (latency 4, issue 1). A store enters the store buffer before reaching cache/memory, so **a subsequent load must check the buffer for aliasing addresses** (store-to-load forwarding); write-then-read creates a real dependence — the hardware reason `sum_rows1`, writing `b[i]` every iteration, is slow.

</details>

## 7. 性能剖析：先测量，再优化（5.13–5.15）

教材 5.14 的立场：用剖析器找热点，而不是凭直觉。三条工具路线：

```bash
# gprof：插桩式剖析（教材 5.14.1 与官方 profile-eg 示例）
gcc -O1 -pg -o dict dictionary.c options.c
./dict -f shakespeare.txt          # 运行产生 gmon.out
gprof ./dict gmon.out > prof.txt
# Valgrind：callgrind 做指令级成本剖析；lackey 产生地址踪迹（Cache Lab 用）
valgrind --tool=callgrind ./dict
valgrind --log-fd=1 --tool=lackey -v --trace-mem=yes ls -l
# perf：Linux 采样式剖析（本笔记补充的常用命令，非讲义内容）
perf record -g ./dict && perf report
```

官方学生页的 `profile-eg.tar`（配 `README.profile-eg`）正是 5.14 的字典统计例子（1-gram/2-gram），`make all` 生成 `stable1.txt`/`stable2.txt`。优化服从阿姆达尔定律 `S = 1/((1−α) + α/k)`：只优化热点，别为冷代码牺牲可读性。动作清单：选对算法 → 消除调用与别名阻碍 → 盯最内层循环 → 展开 + 多累加器 → 缓存友好（第 6 章）→ 每步用 CPE 验证。

<details markdown="1">
<summary>English</summary>

The textbook's stance in 5.14: find hot spots with a profiler, not intuition. Three tool paths:

```bash
# gprof：插桩式剖析（教材 5.14.1 与官方 profile-eg 示例）
gcc -O1 -pg -o dict dictionary.c options.c
./dict -f shakespeare.txt          # 运行产生 gmon.out
gprof ./dict gmon.out > prof.txt
# Valgrind：callgrind 做指令级成本剖析；lackey 产生地址踪迹（Cache Lab 用）
valgrind --tool=callgrind ./dict
valgrind --log-fd=1 --tool=lackey -v --trace-mem=yes ls -l
# perf：Linux 采样式剖析（本笔记补充的常用命令，非讲义内容）
perf record -g ./dict && perf report
```

The students page's `profile-eg.tar` (with `README.profile-eg`) is exactly the dictionary-statistics example of section 5.14 (1-gram/2-gram); `make all` produces `stable1.txt`/`stable2.txt`. Optimization obeys Amdahl's law `S = 1/((1−α) + α/k)`: optimize hot spots only, never sacrifice readability for cold code. Checklist: pick the right algorithm → remove call and aliasing blockers → focus on innermost loops → unroll with multiple accumulators → cache-friendly code (chapter 6) → verify each step with CPE.

</details>

## 与 LAB

| LAB | 入口 | 关键约束 | 常见坑 |
| --- | --- | --- | --- |
| Cache Lab B 部分（trans 优化） | [cachelab.pdf](https://csapp.cs.cmu.edu/3e/cachelab.pdf) / [cachelab-handout.tar](https://csapp.cs.cmu.edu/3e/cachelab-handout.tar) | `transpose_submit` 最多 12 个 int 局部变量、无递归、无数组、无 malloc、不得改 A；按 (s=5,E=1,b=5) 缓存的失效数评分 | 三种尺寸（32×32、64×64、61×67）要分别设计；writeup 明确允许按尺寸分支 |
| 讲义代码 | [10-optimization.tar](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/code/10-optimization.tar) | `vec.c/vec.h` 与 `.64s`/`.O1-64s` 汇编对照 | 讲义汇编来自当年的 GCC，本机 gcc 16 输出会有差异，以语义为准 |

<details markdown="1">
<summary>English</summary>

| Lab | Entry | Key constraints | Common pitfalls |
| --- | --- | --- | --- |
| Cache Lab Part B (trans optimization) | [cachelab.pdf](https://csapp.cs.cmu.edu/3e/cachelab.pdf) / [cachelab-handout.tar](https://csapp.cs.cmu.edu/3e/cachelab-handout.tar) | `transpose_submit` may use at most 12 int locals, no recursion, no arrays, no malloc, and must not modify A; scored by miss count on an (s=5,E=1,b=5) cache | The three sizes (32×32, 64×64, 61×67) need separate designs; the writeup explicitly allows branching on size |
| Lecture code | [10-optimization.tar](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/code/10-optimization.tar) | `vec.c/vec.h` plus `.64s`/`.O1-64s` assembly for comparison | The lecture assembly came from the GCC of that year; local gcc 16 output differs, so compare semantics |

</details>

## 参考

- 教材：第 5 章 5.1 Capabilities and Limitations of Optimizing Compilers / 5.2 Expressing Program Performance / 5.3 Program Example / 5.4 Eliminating Loop Inefficiencies / 5.5 Reducing Procedure Calls / 5.6 Eliminating Unneeded Memory References / 5.7 Understanding Modern Processors / 5.8 Loop Unrolling / 5.9 Enhancing Parallelism / 5.10 Summary of Results for Optimizing Combining Code / 5.11 Some Limiting Factors / 5.12 Understanding Memory Performance / 5.13 Life in the Real World: Performance Improvement Techniques / 5.14 Identifying and Eliminating Performance Bottlenecks / 5.15 Summary
- 讲义：[`10-optimization.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/10-optimization.pdf)（第 10 讲，2015-10-01）
- 一手材料：[10-optimization.tar](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/code/10-optimization.tar)、[Web Aside OPT:SIMD](https://csapp.cs.cmu.edu/3e/waside/waside-simd.pdf)、[官方 LAB 页](https://csapp.cs.cmu.edu/3e/labs.html)、[学生页](https://csapp.cs.cmu.edu/3e/students.html)（`profile-eg.tar`、`README.profile-eg`）

<details markdown="1">
<summary>English</summary>

- Textbook: chapter 5, 5.1 Capabilities and Limitations of Optimizing Compilers / 5.2 Expressing Program Performance / 5.3 Program Example / 5.4 Eliminating Loop Inefficiencies / 5.5 Reducing Procedure Calls / 5.6 Eliminating Unneeded Memory References / 5.7 Understanding Modern Processors / 5.8 Loop Unrolling / 5.9 Enhancing Parallelism / 5.10 Summary of Results for Optimizing Combining Code / 5.11 Some Limiting Factors / 5.12 Understanding Memory Performance / 5.13 Life in the Real World: Performance Improvement Techniques / 5.14 Identifying and Eliminating Performance Bottlenecks / 5.15 Summary
- Lecture: [`10-optimization.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/10-optimization.pdf) (lecture 10, 2015-10-01)
- Primary sources: [10-optimization.tar](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/code/10-optimization.tar), [Web Aside OPT:SIMD](https://csapp.cs.cmu.edu/3e/waside/waside-simd.pdf), [official lab page](https://csapp.cs.cmu.edu/3e/labs.html), [students page](https://csapp.cs.cmu.edu/3e/students.html) (`profile-eg.tar`, `README.profile-eg`)

</details>
