---
title: "C 的参数传递：走寄存器还是栈"
date: 2026-12-04 07:30:00 -0600
categories: [C, ABI]
tags: [c, abi, assembly, x86-64, calling-convention, sysv, backend]
description: >-
  C 标准不管参数怎么传，管这件事的是 ABI。本机 x86-64 Linux 用 SysV AMD64，
  前 6 个整数参数在 rdi/rsi/rdx/rcx/r8/r9，前 8 个浮点在 xmm0-7，多的才落栈；
  结构体按 eightbyte 分类走寄存器或整块 memcpy 到栈上。文中所有汇编都是在本机
  gcc 16.2.1 上编译出来的，顺带解释为什么大家都记得"C 的参数在栈上"——那是
  i386 cdecl 和 -O0 的残影。
---

一段代码明明只传了三个 `int`，`-O0` 的反汇编里却看到 `movl %edi, -20(%rbp)` 再
`movl -20(%rbp), %eax`，于是很多人（包括我早期）得出"参数走栈"的结论。这个结论在
Linux x86-64 上是错的，在 32 位 Linux 上是对的，而这中间的差别不在 C 语言，在 ABI。

先把结论放前面：

1. **C 标准完全不规定调用约定。** 参数怎么传、谁清栈、返回值放哪，全由 ABI 决定。
   本机 `uname -m` = `x86_64`、`gcc` 16.2.1，对应 **System V AMD64 ABI**。
2. **整数/指针参数走寄存器**，顺序 `rdi, rsi, rdx, rcx, r8, r9`；**浮点参数走
   `xmm0`–`xmm7`**；两套寄存器**独立计数**。第 7 个整数参数、第 9 个浮点参数才开始落栈。
3. **结构体按 8 字节为单位分类**：全部 INTEGER/SSE 且不超过 16 字节 → 塞寄存器；
   超过 16 字节、或含未对齐字段 → **MEMORY 类，调用方在栈上拷一份完整副本**。
4. 返回大结构体时 `rdi` 被"返回槽指针"占用，第一个真实参数挪到 `rsi`——老式无原型
   声明崩在这里。
5. 你看到的栈，绝大多数是**局部变量和寄存器溢出（spill）**，不是参数传递。
6. **变参函数是唯一真的把参数搬进内存的场合**：ABI 规定一块 `reg_save_area`，
   `va_arg` 在那儿翻。

## 一、C 标准不管，ABI 管

C11 标准里没有任何一句描述寄存器或栈。它只说"函数调用时实参被转换为形参类型并求值"。
具体怎么落地，属于"实现定义"里最容易被忽略的那一层：**平台 ABI**。

所以同一段 C：

| 平台 / ABI | 整数参数 | 浮点参数 | 溢出到栈的起点 |
| --- | --- | --- | --- |
| **SysV AMD64**（Linux、macOS、本机） | `rdi,rsi,rdx,rcx,r8,r9` | `xmm0`–`xmm7` | 第 7 / 第 9 个 |
| **Windows x64** | `rcx,rdx,r8,r9` | `xmm0`–`xmm3` | 第 5 / 第 5 个，且预留 32 字节 shadow space |
| **i386 cdecl**（32 位 Linux） | 没有 | 没有 | **从第 1 个开始，全在栈上** |
| **AArch64 AAPCS64** | `x0`–`x7` | `v0`–`v7` | 第 9 个 |

后面每一段我都只拿本机这台 `x86_64` + SysV 说话，其它 ABI 只用来证明"这是约定，不是语言"。

## 二、SysV AMD64 的参数分配表

整数类和 SSE 类各有一套寄存器，**互不干扰**。所以
`void f(int a, double b, int c, double d)` 的分配是 `edi, xmm0, esi, xmm1`，不是
"前 2 个进寄存器、后 2 个进栈"。

### 证据 1：整数和浮点都在寄存器里

```c
int add(int a, int b) { return a + b; }
double dadd(double a, double b) { return a + b; }
```

`gcc -O1 -S` 出来的东西干净得没有一行内存访问：

```
add:
        leal    (%rdi,%rsi), %eax     # a=rdi, b=rsi
        ret
dadd:
        addsd   %xmm1, %xmm0          # a=xmm0, b=xmm1
        ret
```

`ret` 之前没有一次 `mov ... (%rsp)`，参数根本没碰过栈。

### 证据 2：第 7、8 个整数参数才落栈

```c
int many(int a,int b,int c,int d,int e,int f,int g,int h){
    return a+b+c+d+e+f+g+h;
}
```

```
many:
        addl    %esi, %edi          # b  rsi
        addl    %edx, %edi          # c  rdx
        addl    %ecx, %edi          # d  rcx
        addl    %r8d, %edi          # e  r8
        leal    (%rdi,%r9), %eax    # f  r9
        addl    8(%rsp), %eax       # g  -> 栈
        addl    16(%rsp), %eax      # h  -> 栈
        ret
```

注意是 `8(%rsp)` 而不是 `(%rsp)`：`call` 已经把返回地址压到 `0(%rsp)`，所以**入口时
第一个栈参数在 `rsp+8`**。这个是读反汇编最常见的 off-by-8。

调用方那一侧同样能对上，`-O1` 下编译器在 `call` 前才把第 7、8 个参数推上去：

```
        pushq   $8              # h
        pushq   $7              # g
        movl    %ebp, %r9d      # f
        movl    $5,   %r8d      # e
        movl    $4,   %ecx      # d
        movl    $3,   %edx      # c
        movl    $2,   %esi      # b
        movl    %ebp, %edi      # a
        call    many@PLT
```

## 三、结构体按值传：eightbyte 分类

这是 ABI 里最容易踩坑的一节。规则是把结构体按 8 字节切成若干块（eightbyte），
每块归类：

| 类别 | 含义 |
| --- | --- |
| INTEGER | 整数/指针成员，用整数寄存器 |
| SSE | `float`/`double` 成员，用 `xmm` |
| X87 / X87UP | `long double`，走 x87 栈 |
| MEMORY | **大于 16 字节**、含未对齐成员、或前面已经用光寄存器 → 整块放栈 |

一句话：**≤ 16 字节且每块都是 INTEGER/SSE 的，走寄存器；其余整块 memcpy 到栈上。**

### 8 字节结构体：一个整数寄存器打包

```c
struct small { int x, y; };
int take_small(struct small s) { return s.x + s.y; }
```

```
take_small:
        movq    %rdi, %rax      # x 和 y 被压进同一个 rdi：低 32 位 = x，高 32 位 = y
        shrq    $32, %rax       # 取出高半部分的 y
        leal    (%rax,%rdi), %eax
        ret
```

调用方打包的方式是构造一个 64 位立即数：

```
        movabsq $25769803776, %rax     # = 6 << 32，即 y=6 放在高半
        orq     %rax, %r12             # 再把 x 或进低半
        movq    %r12, %rdi
        call    take_small@PLT
```

这解释了那个经典 bug：**声明和定义用了两个"布局不同"的结构体，程序不报错但数据错乱**。
寄存器里没有类型标签，`rdi` 里到底是什么，全靠双方对同一份布局的约定。

### 32 字节结构体：MEMORY 类，调用方在栈上复制

```c
struct big { long a, b, c, d; };     /* 32 字节，超过 16，直接 MEMORY */
long take_big(struct big b) { return b.a + b.d; }
```

```
take_big:
        movq    32(%rsp), %rax   # d 在 rsp+8+24
        addq    8(%rsp), %rax    # a 在 rsp+8
        ret
```

`%rsp+8` 是 a，`+16` 是 b，`+24` 是 c，`+32` 是 d。即使函数体只读两个字段，
**调用方也必须把整个 32 字节原样拷过去**：

```
        subq    $32, %rsp
        movdqa  48(%rsp), %xmm0
        movups  %xmm0, (%rsp)       # 拷第 1 个 16 字节
        movdqa  64(%rsp), %xmm1
        movups  %xmm1, 16(%rsp)     # 拷第 2 个 16 字节
        call    take_big@PLT
```

这就是"传大结构体慢"的物理来源：每次调用一次 memcpy，跟函数体做多少事无关。

### 混合类：`double` + `long` 各占一个寄存器

```c
struct mix { double d; long i; };
double take_mix(struct mix m) { return m.d + (double)m.i; }
```

```
take_mix:
        movapd  %xmm0, %xmm1
        pxor    %xmm0, %xmm0
        cvtsi2sdq %rdi, %xmm0      # d 在 xmm0，i 在 rdi
        addsd   %xmm1, %xmm0
        ret
```

两个 8 字节块分类不同，就分别落到 SSE 和 INTEGER 两套寄存器里——这正是"两套寄存器
独立计数"的直接后果。

### 返回大结构体：`rdi` 被返回槽指针占用（sret）

```c
struct big make(long n) { struct big r = {n,n,n,n}; return r; }
```

```
make:
        movq    %rdi, %rax      # rax = 调用方给的返回槽地址，按约定要原样返回
        movq    %rsi, (%rdi)    # n 在 rsi！rdi 已经被返回槽占了
        movq    %rsi, 8(%rdi)
        movq    %rsi, 16(%rdi)
        movq    %rsi, 24(%rdi)
        ret
```

MEMORY 类返回值由调用方分配空间，地址通过 `rdi` 隐式传入（**hidden sret pointer**）。
后果是：这个函数的第一个真实参数从 `rsi` 开始。C89 那种
`struct big make();  /* 无原型 */` 的声明一旦和真实定义撞上，参数就整体错位一格，
在 x86-64 上表现为随机的段错误——这类历史 bug 在老的 K&R 风格代码里还能翻到。

## 四、那为什么所有人都以为"参数走栈"？

### 原因 1：`-O0` 把每个参数都先存进 frame

同一份 `caller(n)`，`-O0` 和 `-O1` 的对比最直观：

```
caller:                          # -O0
        movl    %edi, -68(%rbp)  # 先把 n 存进栈帧
        movl    -68(%rbp), %eax  # 再读回来
        movl    $2, %esi
        movl    %eax, %edi       # 最后照样装进参数寄存器
        call    add@PLT
```

`-O1` 下同一个调用的前三条指令直接消失，`add` 的结果被折叠成常量 `55`。
关键点：**`-O0` 里那个来回搬运只是"给每个变量一个地址好调试"，参数最终仍然走 `edi/esi`。**
只读 `-O0` 反汇编就很容易得出错误结论。

### 原因 2：`pushq %rbp` 是帧记录，不是传参

`-O0` 的每个函数都有：

```
        pushq   %rbp
        movq    %rsp, %rbp
        subq    $N, %rsp
```

`rbp/rbx/r12–r15` 是 **callee-saved**，被调用者想用就得先存；`rax/rcx/rdx/rsi/rdi/r8–r11`
是 **caller-saved**（也正好是全部参数寄存器）。前者是现场保护，后者是"用完不管"，
跟参数在哪儿无关。

### 原因 3：真实的栈帧长这样

```
        高地址
   +-------------------+
   | 栈上参数 arg7...  |  <- 调用方 push
   +-------------------+
   | 返回地址          |  <- call 压入，0(%rsp)
   +-------------------+
   | 保存的 %rbp       |
   +-------------------+
   | 保存的 rbx/r12..  |
   +-------------------+
   | 局部变量 / spill  |  <- rsp 相对寻址
   +-------------------+  <- %rsp
   | red zone 128 字节 |  <- 叶子函数免调整栈指针就能用
        低地址
```

**red zone**：不调用其它函数的叶子函数，可以直接用 `%rsp` 以下 128 字节，不必
`subq`。这是 x86-64 相对 i386 的一个便利，也是信号处理器必须跳过它的原因。

### 原因 4：16 字节对齐会额外制造 `subq`

ABI 要求**执行 `call` 的那一刻 `%rsp` 是 16 的倍数**，于是函数入口 `%rsp % 16 == 8`。
拿上面 `-O1` 的 `caller` 走一遍（入口记作 8）：

```
pushq %r12      -> 0
pushq %rbp      -> 8
pushq %rbx      -> 0
subq  $32       -> 0      # 到这里可以 call 了
call  add@PLT            # 调用点 rsp % 16 == 0 ✓
pushq $8        -> 8
pushq $7        -> 0
call  many@PLT           # ✓
subq  $32       -> 0
call  take_big@PLT       # ✓
addq  $80, %rsp          # 收掉 32+32+16
```

对齐一旦算错，第一个崩的通常是 `movaps`（要求 16 字节对齐）和变参函数里的
`xmm` 保存——这类崩溃看起来像"随机"的，其实是栈指针偏了 8。

## 五、变参函数：唯一真的把参数搬进内存的场景

`printf` 这类函数没法直接读寄存器——被调用方不知道调用方用了几个。ABI 因此规定一块
**register save area**，并约定 `%al` = 用到的 SSE 寄存器个数：

```c
long sum(int n, ...) {
    va_list ap; va_start(ap, n);
    long s = 0;
    for (int i = 0; i < n; i++) s += va_arg(ap, int);
    va_end(ap);
    return s;
}
```

```
sum:
        subq    $88, %rsp
        movq    %rsi, 40(%rsp)     # rdx..r9 全量溢出到 reg save area
        movq    %rdx, 48(%rsp)
        movq    %rcx, 56(%rsp)
        movq    %r8,  64(%rsp)
        movq    %r9,  72(%rsp)
        ...
        movl    $8,   (%rsp)       # gp_offset
        leaq    96(%rsp), %rax     # overflow_arg_area：真正的栈上参数
        leaq    32(%rsp), %rax     # reg_save_area
```

调用方负责填 `%al`：

```
callit:
        movl    $10, %esi
        movl    $20, %edx
        movl    $30, %ecx
        movl    $3,  %edi
        movl    $0,  %eax          # 0 个 SSE 寄存器（没有浮点参数）
        call    sum
```

`printf("%f", 1.0)` 就是 `movl $1, %eax`。手写汇编调变参函数忘了 `%al`，拿到的是
上次残留的 xmm 内容——历史上真实的 bug 来源。

## 六、换个 ABI 看同一段 C

本机装了 multilib，可以直接把 32 位的生成代码拿出来对照：

```
$ gcc -m32 -O1 -S m32.c
f:                                   # int f(int a, int b, int c)
        movl    8(%esp), %eax        # a
        addl    4(%esp), %eax        # b
        addl    12(%esp), %eax       # c
        ret
```

i386 cdecl 下**所有参数都在栈上**，用 `%esp` 偏移读。这就是"参数走栈"这个说法真正的
出身：1990 年代到 2000 年代初的 C 代码全在 i386 上。x86-64 换掉了它，但教科书的这句
话没跟着换。

## 七、后端视角的几个坑

1. **原型不一致 = 静默数据错乱。** 寄存器里没有类型信息。`float` 还是 `double`、
   `long` 还是 `int`、结构体布局差一个字段，都会让参数落到错误的寄存器/类别上。
   这也是为什么 `-Wmissing-prototypes`、`-Wstrict-prototypes` 值得打开。
2. **大结构体按值传 = 每次调用一次 memcpy。** 32 字节的 struct 在热路径上比
   `const struct *` 慢一个数量级很常见。反过来，**≤ 16 字节的小 struct 走寄存器，
   比传指针还快**（省一次内存读），这是 `struct point { int x, y; }` 这类类型的优势。
3. **变参里的默认提升。** `float` 会被提升成 `double`，`short`/`char` 提升成 `int`。
   本来想传 `float` 的地方实际传了 `double`，SSE 类别相同但位模式不同，`va_arg(ap, float)`
   是**未定义行为**（必须是 `double`）。
4. **不要假设参数寄存器在函数入口之后还有效。** 它们全是 caller-saved，函数体第一次
   `call` 之后就可能是任意值。想保留就先存。
5. **尾调用优化会抹掉栈帧。** `-O2` 下的 `jmp` 替代 `call` 让 `backtrace` 少一层，
   这不是 ABI 问题，但排查 core dump 时经常被骗。

## 八、在本机复现

```bash
mkdir -p /tmp/cabi && cd /tmp/cabi

# 1. 寄存器传参、第 7 个落栈、结构体分类、sret
cat > demo.c <<'EOF'
int add(int a, int b) { return a + b; }
double dadd(double a, double b) { return a + b; }
int many(int a,int b,int c,int d,int e,int f,int g,int h){return a+b+c+d+e+f+g+h;}
struct small { int x, y; };
struct big   { long a,b,c,d; };
struct mix   { double d; long i; };
int take_small(struct small s) { return s.x + s.y; }
long take_big(struct big b)    { return b.a + b.d; }
double take_mix(struct mix m)  { return m.d + (double)m.i; }
EOF
gcc -O1 -S -fno-asynchronous-unwind-tables -o demo.s demo.c
grep -A5 -E '^(add|many|take_big|take_mix):' demo.s

# 2. 变参：观察 %al 和 reg save area
gcc -O1 -S -fno-asynchronous-unwind-tables -o - va.c | sed -n '/^sum:/,/ret/p'

# 3. 32 位 cdecl 对照
gcc -m32 -O1 -S -o - m32.c
```

更好用的两条：

```bash
gcc -O2 -c demo.c && objdump -d --no-show-raw-insn demo.o   # 无源码噪声
gdb -batch -ex 'disassemble /s main' ./a.out               # 汇编与源码交错
```

## 小结

| 你在反汇编里看到的 | 它其实是什么 |
| --- | --- |
| `mov %edi, -20(%rbp)` | `-O0` 的变量存储，参数仍走寄存器 |
| `pushq %rbp` | 帧记录 / callee-saved 保护 |
| `subq $32, %rsp` | 局部空间 + 16 字节对齐 |
| `pushq $8` / `8(%rsp)` | 第 7 个及以后的整数参数，真的在栈上 |
| `movq %rsi, 40(%rsp)` | 变参函数的 register save area |
| `movq %rsi, (%rdi)` | MEMORY 类返回值的 sret 写回 |

记住三句话就够了：**整数走 `rdi…r9`、浮点走 `xmm0…7`、超量和小结构体才落栈**；
**栈上的东西绝大多数是局部变量**；**具体怎么分，看你平台的 ABI，而不是看 C 标准**。