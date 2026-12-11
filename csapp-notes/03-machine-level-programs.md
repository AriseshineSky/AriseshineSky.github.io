# 03 · 机器级表示：程序

**一句话：** C 的每一个构造都能落到三件东西上——寄存器、条件码、栈帧；读懂 `gcc -Og -S` 的输出，就是读懂了"程序在机器上到底是什么"。

> 教材：CS:APP3e 第 3 章 Machine-Level Representation of Programs（3.1–3.12）
> 讲义：[`05-machine-basics.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/05-machine-basics.pdf)、[`06-machine-control.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/06-machine-control.pdf)、[`07-machine-procedures.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/07-machine-procedures.pdf)、[`08-machine-data.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/08-machine-data.pdf)、[`09-machine-advanced.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/09-machine-advanced.pdf)（第 5–9 讲，2015-09-15 至 2015-09-29）
> 视频：[15-213 Fall 2015 录像](https://scs.hosted.panopto.com/Panopto/Pages/Sessions/List.aspx#folderID=%22b96d90ae-9871-4fae-91e2-b1627b43e25e%22)
> 专栏：[CS:APP 双语笔记](/learning/csapp/)
> LAB：[Bomb Lab](https://csapp.cs.cmu.edu/3e/bomblab.pdf)（反汇编）、[Attack Lab](https://csapp.cs.cmu.edu/3e/attacklab.pdf)（栈与 ROP）

## TL;DR

- x86-64 有 16 个 64 位通用寄存器，同一个寄存器的 32/16/8 位视图有各自的名字（`%rax` / `%eax` / `%ax` / `%al`），写 32 位视图会把高 32 位清零
- 操作数就一种形式：`Imm(rb, ri, s)` = `Imm + R[rb] + R[ri] * s`，`s ∈ {1,2,4,8}`；`lea` 只算这个地址不访存，所以编译器拿它做"乘 3、乘 5 加常数"
- 条件码 `CF/ZF/SF/OF` 由算术指令顺手设置，`cmp` 与 `test` 只设条件码；条件传送 `cmov` 把"分支"变成"数据选择"，但当两个分支都会访存/触发异常时编译器必须改回分支
- `call` 把返回地址压栈（所以函数入口处 `%rsp ≡ 8 (mod 16)`），参数前 6 个走 `%rdi %rsi %rdx %rcx %r8 %r9`，第 7 个开始走栈；`%rbx %rbp %r12–%r15` 由被调用者保存
- 缓冲区溢出在教材里用 `gets` 演示，但 `gets` 已从 C11 与 glibc 中移除；用 `strcpy` 复现同样效果：有栈保护 → `*** stack smashing detected ***`（SIGABRT，退出码 134），关掉保护 → SIGSEGV（139）
- 浮点走另一套寄存器（`%xmm0–%xmm15`），比较用 `ucomiss`/`ucomisd` 而不是 `cmp`，且 `NaN` 会让 `CF=ZF=PF=1`，这就是 `a == b` 要编译成两条判断的原因

<details markdown="1">
<summary>English</summary>

- x86-64 has 16 general-purpose 64-bit registers, each with 32/16/8-bit views under their own names (`%rax` / `%eax` / `%ax` / `%al`); writing a 32-bit view zeroes the upper 32 bits
- There is exactly one operand form: `Imm(rb, ri, s)` = `Imm + R[rb] + R[ri] * s` with `s ∈ {1,2,4,8}`; `lea` computes that address without touching memory, which is why compilers use it for "multiply by 3, times 5 plus a constant"
- The condition codes `CF/ZF/SF/OF` are set as a side effect of arithmetic, while `cmp` and `test` set only the codes; conditional moves turn a branch into a data selection, but when both sides would access memory or fault, the compiler must fall back to a branch
- `call` pushes the return address (so at function entry `%rsp ≡ 8 (mod 16)`); the first six arguments go in `%rdi %rsi %rdx %rcx %r8 %r9`, the seventh and later on the stack; `%rbx %rbp %r12–%r15` are callee-saved
- The textbook demonstrates buffer overflow with `gets`, which C11 and glibc have since removed; `strcpy` reproduces the effect: with stack protection → `*** stack smashing detected ***` (SIGABRT, exit 134), without it → SIGSEGV (139)
- Floating point uses its own registers (`%xmm0–%xmm15`) and compares with `ucomiss`/`ucomisd` rather than `cmp`; `NaN` sets `CF=ZF=PF=1`, which is why `a == b` compiles into two tests

</details>

## 1. 机器码、寄存器与数据格式（3.1–3.3）

编译器后端的目标是**指令集体系结构**（ISA），不是某颗芯片：ISA 规定程序员可见的状态（16 个通用寄存器、条件码、PC、内存）与指令编码，微体系结构（流水线、缓存、分支预测）是实现细节。x86-64 是 IA32 的 64 位扩展，由 AMD 提出、Intel 后来跟进；教材 3.1 用"寄存器从 8 个涨到 16 个"概括这次变化。

16 个通用寄存器各有用途上的惯例（`%rsp` 是栈指针，`%rip` 是 PC，严格说不在通用寄存器之列）：

| 64 位 | 32 位 | 16 位 | 8 位 | 惯用角色 |
| --- | --- | --- | --- | --- |
| `%rax` | `%eax` | `%ax` | `%al` | 返回值；`idiv` 的被除数 |
| `%rbx` | `%ebx` | `%bx` | `%bl` | 被调用者保存的通用寄存器 |
| `%rcx` | `%ecx` | `%cx` | `%cl` | 第 4 个参数；移位量 |
| `%rdx` | `%edx` | `%dx` | `%dl` | 第 3 个参数；`idiv` 的高位 |
| `%rsi` | `%esi` | `%si` | `%sil` | 第 2 个参数 |
| `%rdi` | `%edi` | `%di` | `%dil` | 第 1 个参数 |
| `%rsp` | `%esp` | `%sp` | `%spl` | 栈顶指针 |
| `%rbp` | `%ebp` | `%bp` | `%bpl` | 被调用者保存（`-O0` 用作帧指针） |
| `%r8`–`%r15` | `%r8d`–`%r15d` | `%r8w`–`%r15w` | `%r8b`–`%r15b` | `%r8 %r9` 是第 5、6 个参数 |

指令后缀表示操作宽度：`b`（1 字节）、`w`（2 字节）、`l`（4 字节）、`q`（8 字节），于是同一个动作有 `movb/movw/movl/movq`。**写 32 位视图会清零高 32 位**（`movl $0, %eax` 等价于 `xorl %eax, %eax`），这是 x86-64 的硬规则，也是"零扩展为什么只需要 `movl`"的原因。

教材用 `-Og` 作为教学优化级别：它保留源码结构，又不像 `-O0` 那样把每个变量都扔到栈上。先看一条最简单的函数，注意 `-S` 的产物只有 `.text` 段里的标签与指令（本节所有反汇编都由本机 `gcc (GCC) 16.2.1` + `-fno-pie -no-pie` 实测，你的地址会不同）：

```c
/* loop.c */
long sum(long *a, long n) {
    long s = 0;
    for (long i = 0; i < n; i++)
        s += a[i];
    return s;
}
```

```bash
gcc -Og -fno-pie -S -o - loop.c | grep -v '^\s*\.'
# sum:
#         movl    $0, %eax
#         movl    $0, %edx
#         jmp     .L2
# .L3:
#         addq    (%rdi,%rax,8), %rdx
#         addq    $1, %rax
# .L2:
#         cmpq    %rsi, %rax
#         jl      .L3
#         movq    %rdx, %rax
#         ret
```

三件事一眼能看出来：`%rdi` 是数组首地址、`%rsi` 是 `n`（符合参数顺序）；`(%rdi,%rax,8)` 就是 `a[i]`（比例因子 8 来自 `sizeof(long)`）；`cmp` + `jl` 构成循环的守卫，且守卫放在**入口**（`jmp .L2`）而不是底部，这是 `for` 与 `do-while` 的差别。

<details markdown="1">
<summary>English</summary>

The compiler backend targets an **instruction set architecture** (ISA), not a chip: the ISA defines the programmer-visible state (16 general-purpose registers, condition codes, PC, memory) and the instruction encoding, while the microarchitecture (pipeline, caches, branch prediction) is an implementation detail. x86-64 is the 64-bit extension of IA32, proposed by AMD and later adopted by Intel; the textbook's section 3.1 summarizes the change as "8 registers become 16".

Each of the 16 registers has a conventional role (`%rsp` is the stack pointer, `%rip` is the PC, strictly speaking not a general-purpose register):

| 64-bit | 32-bit | 16-bit | 8-bit | Conventional role |
| --- | --- | --- | --- | --- |
| `%rax` | `%eax` | `%ax` | `%al` | Return value; dividend for `idiv` |
| `%rbx` | `%ebx` | `%bx` | `%bl` | Callee-saved general purpose |
| `%rcx` | `%ecx` | `%cx` | `%cl` | 4th argument; shift count |
| `%rdx` | `%edx` | `%dx` | `%dl` | 3rd argument; high half of `idiv` |
| `%rsi` | `%esi` | `%si` | `%sil` | 2nd argument |
| `%rdi` | `%edi` | `%di` | `%dil` | 1st argument |
| `%rsp` | `%esp` | `%sp` | `%spl` | Stack top pointer |
| `%rbp` | `%ebp` | `%bp` | `%bpl` | Callee-saved (frame pointer at `-O0`) |
| `%r8`–`%r15` | `%r8d`–`%r15d` | `%r8w`–`%r15w` | `%r8b`–`%r15b` | `%r8 %r9` are the 5th and 6th arguments |

Instruction suffixes give the operand width: `b` (1 byte), `w` (2), `l` (4), `q` (8), so the same move exists as `movb/movw/movl/movq`. **Writing a 32-bit view clears the upper 32 bits** (`movl $0, %eax` is equivalent to `xorl %eax, %eax`). That is a hard rule of x86-64 and the reason zero extension needs nothing more than a `movl`.

The textbook teaches with `-Og`: it preserves source structure without spilling every variable to the stack the way `-O0` does. Start with one simple function — note that the `-S` output is just labels and instructions inside `.text` (every disassembly in this section was produced locally with `gcc (GCC) 16.2.1` and `-fno-pie -no-pie`; your addresses will differ):

```c
/* loop.c */
long sum(long *a, long n) {
    long s = 0;
    for (long i = 0; i < n; i++)
        s += a[i];
    return s;
}
```

```bash
gcc -Og -fno-pie -S -o - loop.c | grep -v '^\s*\.'
# sum:
#         movl    $0, %eax
#         movl    $0, %edx
#         jmp     .L2
# .L3:
#         addq    (%rdi,%rax,8), %rdx
#         addq    $1, %rax
# .L2:
#         cmpq    %rsi, %rax
#         jl      .L3
#         movq    %rdx, %rax
#         ret
```

Three things are visible at once: `%rdi` is the array base and `%rsi` is `n` (matching argument order); `(%rdi,%rax,8)` is `a[i]`, with the scale factor 8 coming from `sizeof(long)`; `cmp` + `jl` form the loop guard, and the guard sits at the **entry** (`jmp .L2`) rather than the bottom, which is exactly how a `for` differs from a `do-while`.

</details>

## 2. 操作数、数据移动与算术（3.4–3.5）

x86-64 只有一种通用的地址计算形式：

```
Imm(rb, ri, s)     →     EA = Imm + R[rb] + R[ri] * s
```

`Imm` 是常数偏移，`rb` 是基址寄存器，`ri` 是变址寄存器，`s` 只能是 1、2、4、8（对应 1/2/4/8 字节元素）。`loop.c` 里的 `(%rdi,%rax,8)` 就是把 `rb=%rdi`、`ri=%rax`、`s=8`、`Imm=0` 填进去的结果。

| 指令 | 语义 | 说明 |
| --- | --- | --- |
| `movq S, D` | `D ← S` | 源与目的不能同时是内存 |
| `movzbq S, D` | 零扩展后搬 | 无符号小类型 → 大类型 |
| `movsbq S, D` | 符号扩展后搬 | 有符号 `char` → `long` |
| `movslq S, D` | 32 位符号扩展到 64 位 | `int` → `long` 的标准做法 |
| `pushq S` | `%rsp ← %rsp − 8`，再存 `S` | 先减后写 |
| `popq D` | 先读，再 `%rsp ← %rsp + 8` | 与 `pushq` 对称 |
| `leaq S, D` | `D ← &S`（只算地址） | 不影响条件码，可当算术用 |

`lea` 是这章最容易被低估的指令。`leaq 7(%rdx,%rdx,4), %rax` 算的是 `rdx + 4*rdx + 7 = 5*rdx + 7`，一个周期完成，还不动条件码。编译器用它实现"乘小常数"（3、5、9 倍）与"加法而不改标志位"。

真正改变寄存器值的算术：

```c
long arith(long x, long y) { return x * 12 + y; }
```

```bash
gcc -Og -fno-pie -S -o - arith.c | grep -v '^\s*\.'
# arith:
#         leaq    (%rdi,%rdi,2), %rax    # rax = 3x
#         leaq    (%rsi,%rax,4), %rax    # rax = 4*(3x) + y = 12x + y
#         ret
```

两个 `lea` 取代了两条乘法。乘变量才需要 `imulq`（两种形式：`imulq S, D` 与 `imulq I, S, D`）；除法则固定用 `idivq`：被除数是 `%rdx:%rax` 这 128 位，所以除之前要先 `cqto`（把 `%rax` 的符号位扩展进 `%rdx`），商在 `%rax`、余数在 `%rdx`。这也是"除以常数被编译成乘加与移位"的原因——`idiv` 要几十个周期，乘法只要几个。

移位有两个方向：`sal`/`shl`（左移）、`sar`（算术右移，补符号位）、`shr`（逻辑右移，补 0）。C 里对负数右移是实现定义的，GCC 生成 `sar`；移位量大于等于位宽时，x86 只取低 6 位（64 位操作数），C 里这是未定义行为。

<details markdown="1">
<summary>English</summary>

x86-64 has exactly one general address-computation form:

```
Imm(rb, ri, s)     →     EA = Imm + R[rb] + R[ri] * s
```

`Imm` is a constant offset, `rb` a base register, `ri` an index register, and `s` may only be 1, 2, 4 or 8 (matching 1/2/4/8-byte elements). The `(%rdi,%rax,8)` in `loop.c` is what you get by plugging in `rb=%rdi`, `ri=%rax`, `s=8`, `Imm=0`.

| Instruction | Semantics | Note |
| --- | --- | --- |
| `movq S, D` | `D ← S` | source and destination cannot both be memory |
| `movzbq S, D` | move with zero extension | unsigned small type → large type |
| `movsbq S, D` | move with sign extension | signed `char` → `long` |
| `movslq S, D` | sign-extend 32 to 64 bits | the standard `int` → `long` step |
| `pushq S` | `%rsp ← %rsp − 8`, then store `S` | decrement first |
| `popq D` | load, then `%rsp ← %rsp + 8` | symmetric with `pushq` |
| `leaq S, D` | `D ← &S` (address only) | leaves condition codes alone; usable as arithmetic |

`lea` is the most underrated instruction in this chapter. `leaq 7(%rdx,%rdx,4), %rax` computes `rdx + 4*rdx + 7 = 5*rdx + 7` in one cycle without touching the flags. Compilers use it for "multiply by a small constant" (3, 5, 9) and for "add without disturbing the flags".

The arithmetic that actually writes a register:

```c
long arith(long x, long y) { return x * 12 + y; }
```

```bash
gcc -Og -fno-pie -S -o - arith.c | grep -v '^\s*\.'
# arith:
#         leaq    (%rdi,%rdi,2), %rax    # rax = 3x
#         leaq    (%rsi,%rax,4), %rax    # rax = 4*(3x) + y = 12x + y
#         ret
```

Two `lea`s replace two multiplications. Multiplying by a variable needs `imulq` (two forms: `imulq S, D` and `imulq I, S, D`); division always uses `idivq`. The dividend is the 128-bit pair `%rdx:%rax`, so you must run `cqto` first to sign-extend `%rax` into `%rdx`; the quotient lands in `%rax` and the remainder in `%rdx`. This is also why dividing by a constant is compiled into multiply-add-shift sequences — `idiv` costs dozens of cycles while a multiply costs a few.

Shifts go two ways: `sal`/`shl` (left), `sar` (arithmetic right, replicating the sign bit), `shr` (logical right, filling zeros). Right-shifting a negative value is implementation-defined in C, and GCC emits `sar`; when the shift count reaches the operand width, x86 uses only its low 6 bits (for 64-bit operands), while C calls that undefined behavior.

</details>

## 3. 控制：条件码、跳转、条件传送、循环与 switch（3.6）

控制流全靠四个条件码：`CF`（无符号进位/借位）、`ZF`（结果为零）、`SF`（结果为负）、`OF`（有符号溢出）。算术指令顺手设置它们，`cmp` 与 `test` 是两条**只改条件码**的专用指令：`cmp S1, S2` 计算 `S2 − S1` 但不写回，`test S1, S2` 计算 `S1 & S2`。

跳转与置位指令按"哪种解释下比较为真"分组：

| 比较 | 有符号 | 无符号 | 含义 |
| --- | --- | --- | --- |
| `=` | `je` / `sete` | 同 | `ZF` |
| `≠` | `jne` / `setne` | 同 | `~ZF` |
| `<` | `jl` / `setl` | `jb` / `setb` | `SF ^ OF`（无符号看 `CF`） |
| `≤` | `jle` / `setle` | `jbe` / `setbe` | `(SF ^ OF) \| ZF` |
| `>` | `jg` / `setg` | `ja` / `seta` | `~(SF ^ OF) & ~ZF`（无符号 `~CF & ~ZF`） |
| `≥` | `jge` / `setge` | `jae` / `setae` | `~(SF ^ OF)`（无符号 `~CF`） |

`if` 在汇编里只是一对标签加一条条件跳转（教材 3.6.5 的 goto 形式）。真正有意思的是**条件传送**：把"可能跳"变成"两边都算、再选一个"。

```c
long absdiff(long x, long y) {
    long result;
    if (x < y) result = y - x; else result = x - y;
    return result;
}
```

```bash
gcc -O1 -fno-pie -S -o - absdiff.c | grep -v '^\s*\.'
# absdiff:
#         movq    %rsi, %rdx
#         subq    %rdi, %rdx        # rdx = y - x
#         movq    %rdi, %rax
#         subq    %rsi, %rax        # rax = x - y
#         cmpq    %rsi, %rdi        # compare x : y
#         cmovl   %rdx, %rax        # if x < y, take y - x
#         ret
```

`cmov` 避免了分支预测失败（预测错误要清空流水线），所以在"两个结果都算得出来"时更快。但它有个硬约束：**两个分支都会被求值**。若某个分支里有解引用或除法，源程序里"不该执行"的副作用会真的发生，编译器就只能老实生成分支。教材 3.6.6 用 `long cread(long *xp) { return (xp ? *xp : 0); }` 说明这一点：`*xp` 不能无条件求值。

循环都被翻译成 `goto`：`do-while` 是"体 + 测试 + 回跳"；`while` 与 `for` 多一个**入口守卫**（前面 `loop.c` 的 `jmp .L2` 就是这个守卫），这样 `n == 0` 时循环体一次都不执行。

`switch` 在 case 密集时编译成跳转表，`jmp *.L4(,%rdi,8)` 一条指令完成分发：

```c
long switch_eg(long x, long y, long z) {
    long w = 1;
    switch (x) {
    case 1: w = y * z; break;
    case 2: w = y + z; break;
    case 3: w = y - z; break;
    case 5: w = y / z; break;
    case 6: w = y; break;
    default: w = 0;
    }
    return w;
}
```

```bash
gcc -Og -fno-pie -no-pie -o swmain sw.c swmain.c
objdump -d --no-show-raw-insn swmain | sed -n '/<switch_eg>:/,/ret/p' | head -6
# 401116:  mov    %rdx,%rcx
# 401119:  cmp    $0x6,%rdi
# 40111d:  ja     401147 <switch_eg+0x31>     ← unsigned compare: negatives hit default
# 40111f:  jmp    *0x402008(,%rdi,8)          ← table base + 8*x
```

跳转表本身是 `.rodata` 里的一串 8 字节地址（用 `objdump -s -j .rodata swmain` 可以看到 `47114000 00000000` 这样的条目）。注意 `ja` 用的是**无符号**比较：`x = -1` 在无符号解释下远大于 6，于是自然落进 `default`，一条指令同时挡住了上界与负数——教材 3.6.8 把这个技巧叫"用无符号比较挡住负下标"。

<details markdown="1">
<summary>English</summary>

Control flow rests entirely on four condition codes: `CF` (unsigned carry/borrow), `ZF` (zero result), `SF` (negative result), `OF` (signed overflow). Arithmetic instructions set them as a side effect, while `cmp` and `test` are the two instructions that **only** set codes: `cmp S1, S2` computes `S2 − S1` without writing it back, and `test S1, S2` computes `S1 & S2`.

Jump and set instructions group by "which interpretation makes the comparison true":

| Comparison | Signed | Unsigned | Meaning |
| --- | --- | --- | --- |
| `=` | `je` / `sete` | same | `ZF` |
| `≠` | `jne` / `setne` | same | `~ZF` |
| `<` | `jl` / `setl` | `jb` / `setb` | `SF ^ OF` (unsigned uses `CF`) |
| `≤` | `jle` / `setle` | `jbe` / `setbe` | `(SF ^ OF) \| ZF` |
| `>` | `jg` / `setg` | `ja` / `seta` | `~(SF ^ OF) & ~ZF` (unsigned `~CF & ~ZF`) |
| `≥` | `jge` / `setge` | `jae` / `setae` | `~(SF ^ OF)` (unsigned `~CF`) |

An `if` is just a pair of labels plus one conditional jump (the goto form in section 3.6.5). The interesting case is the **conditional move**, which turns "maybe jump" into "compute both, then select":

```c
long absdiff(long x, long y) {
    long result;
    if (x < y) result = y - x; else result = x - y;
    return result;
}
```

```bash
gcc -O1 -fno-pie -S -o - absdiff.c | grep -v '^\s*\.'
# absdiff:
#         movq    %rsi, %rdx
#         subq    %rdi, %rdx        # rdx = y - x
#         movq    %rdi, %rax
#         subq    %rsi, %rax        # rax = x - y
#         cmpq    %rsi, %rdi        # compare x : y
#         cmovl   %rdx, %rax        # if x < y, take y - x
#         ret
```

`cmov` avoids branch misprediction (a miss flushes the pipeline), so it wins whenever both results are cheap to compute. But it carries a hard constraint: **both sides are evaluated**. If a side dereferences a pointer or divides, side effects that the source program never performs would really happen, and the compiler must fall back to a branch. Section 3.6.6 makes this point with `long cread(long *xp) { return (xp ? *xp : 0); }`, where `*xp` must not be evaluated unconditionally.

Loops are all translated to `goto`: `do-while` is "body, test, jump back"; `while` and `for` add an **entry guard** (the `jmp .L2` in `loop.c` above), so the body runs zero times when `n == 0`.

`switch` becomes a jump table when the cases are dense, dispatching with a single `jmp *.L4(,%rdi,8)`:

```c
long switch_eg(long x, long y, long z) {
    long w = 1;
    switch (x) {
    case 1: w = y * z; break;
    case 2: w = y + z; break;
    case 3: w = y - z; break;
    case 5: w = y / z; break;
    case 6: w = y; break;
    default: w = 0;
    }
    return w;
}
```

```bash
gcc -Og -fno-pie -no-pie -o swmain sw.c swmain.c
objdump -d --no-show-raw-insn swmain | sed -n '/<switch_eg>:/,/ret/p' | head -6
# 401116:  mov    %rdx,%rcx
# 401119:  cmp    $0x6,%rdi
# 40111d:  ja     401147 <switch_eg+0x31>     ← unsigned compare: negatives hit default
# 40111f:  jmp    *0x402008(,%rdi,8)          ← table base + 8*x
```

The table itself is a run of 8-byte addresses in `.rodata` (`objdump -s -j .rodata swmain` shows entries like `47114000 00000000`). Note that `ja` is an **unsigned** comparison: `x = -1` is far above 6 when read unsigned, so it lands in `default` on its own. One instruction blocks both the upper bound and negative indices — the trick section 3.6.8 highlights.

</details>

## 4. 过程：栈帧与调用约定（3.7）

过程调用要解决三件事：控制转移、数据传递、局部存储。x86-64 的答案分别是 `call`/`ret`、前 6 个参数走寄存器、栈帧。

`call L` 把**下一条指令的地址**（返回地址）压栈，然后跳到 `L`；`ret` 从栈顶弹出返回地址写进 `%rip`。所以进入函数时 `%rsp` 一定是 `8 (mod 16)`（`call` 压了 8 字节），而 ABI 要求在**执行 `call` 之前** `%rsp` 是 16 的倍数——这条规则在 `-O2` 下决定了编译器怎么分配栈空间。

参数与返回值的位置（教材 3.7.2 的约定）：

| 位置 | 用途 |
| --- | --- |
| `%rdi %rsi %rdx %rcx %r8 %r9` | 第 1–6 个整型/指针参数 |
| 栈上 `8(%rsp)` 起 | 第 7 个及以后的参数（调用者准备） |
| `%rax` | 整型/指针返回值 |
| `%rbx %rbp %r12–%r15` | 被调用者保存：要用就先 `push`，返回前恢复 |
| `%rax %rcx %rdx %rsi %rdi %r8–%r11` | 调用者保存：跨调用还要用就自己存 |

第 7 个参数在栈上这件事可以直接看出来：

```bash
gcc -Og -fno-pie -S -o - args7.c | grep -v '^\s*\.'
# sum7:
#         addq    %rsi, %rdi
#         addq    %rdx, %rdi
#         addq    %rcx, %rdi
#         addq    %r8, %rdi
#         leaq    (%rdi,%r9), %rax     # the first six arguments
#         addq    8(%rsp), %rax        # the seventh: above the return address
#         ret
```

`8(%rsp)` 里的 8 正是"跳过返回地址"。局部变量只有在**取到地址**（`&x`、数组、`alloca`）或寄存器不够用时才放到栈上；能放寄存器的都放寄存器，这也是 `-O0` 与 `-Og` 输出差别巨大的原因。

递归不需要特殊支持：每次 `call` 都新建一帧，`%rbx` 这类被调用者保存寄存器由每层自己 `push`/`pop`。教材 3.7.6 用 `rfact` 说明栈的增长与回收是对称的——`ret` 之前的 `pop` 顺序必须与 `push` 相反。

<details markdown="1">
<summary>English</summary>

A procedure call has to solve three problems: transferring control, passing data, and storing locals. x86-64's answers are `call`/`ret`, the first six arguments in registers, and stack frames.

`call L` pushes the address of the **next instruction** (the return address) and jumps to `L`; `ret` pops that address into `%rip`. So on entry to a function `%rsp` is always `8 (mod 16)` (`call` pushed 8 bytes), while the ABI requires `%rsp` to be a multiple of 16 **before** executing a `call` — a rule that decides how `-O2` lays out stack space.

Where arguments and return values live (the convention in section 3.7.2):

| Location | Purpose |
| --- | --- |
| `%rdi %rsi %rdx %rcx %r8 %r9` | 1st through 6th integer/pointer arguments |
| stack, starting at `8(%rsp)` | 7th and later arguments (prepared by the caller) |
| `%rax` | integer/pointer return value |
| `%rbx %rbp %r12–%r15` | callee-saved: `push` before use, restore before returning |
| `%rax %rcx %rdx %rsi %rdi %r8–%r11` | caller-saved: save yourself if you need them across a call |

That the 7th argument sits on the stack is directly visible:

```bash
gcc -Og -fno-pie -S -o - args7.c | grep -v '^\s*\.'
# sum7:
#         addq    %rsi, %rdi
#         addq    %rdx, %rdi
#         addq    %rcx, %rdi
#         addq    %r8, %rdi
#         leaq    (%rdi,%r9), %rax     # the first six arguments
#         addq    8(%rsp), %rax        # the seventh: above the return address
#         ret
```

The 8 in `8(%rsp)` is exactly "skip the return address". Locals go to the stack only when their **address is taken** (`&x`, arrays, `alloca`) or when registers run out; everything else stays in registers, which is why `-O0` and `-Og` output differ so much.

Recursion needs no special support: each `call` builds a fresh frame, and callee-saved registers such as `%rbx` are pushed and popped by each level. Section 3.7.6 uses `rfact` to show that stack growth and reclamation are symmetric — the `pop`s before `ret` must reverse the `push` order.

</details>

## 5. 数组、结构体与数据对齐（3.8–3.9）

数组的寻址公式只有一条：`T A[L][C]` 的元素 `A[i][j]` 在 `A + (i * C + j) * sizeof(T)`。编译器把 `i * C` 提前算好，循环里只剩一次比例寻址，于是二维数组的内层循环恰好对应"连续访问"——这就是第 6 章缓存里"行优先遍历快、列优先遍历慢"的机器级原因。

定长数组与变长数组（VLA）的差别只在 `C` 是常数还是运行时值：前者乘常数用 `lea`/`imul` 立即数，后者要真的 `imul` 一次。教材 3.8.5 用 `int var_ele(long n, int A[n][n], long i, long j)` 演示后者。

结构体的布局规则是两条：**每个成员按自己的对齐要求放**（`char` 1、`short` 2、`int` 4、`long`/指针 8），**总大小补齐到最大成员对齐**。于是：

```c
struct S { int i; char c; long l; };
/* i: 0..3, c: 4, padding: 5..7, l: 8..15  → sizeof = 16 */
```

`c` 后面空出的 3 个字节是内部碎片，换来的是 `l` 的 8 字节对齐——不对齐的 8 字节访问在 x86-64 上虽能跑（可能跨缓存行变慢），但 ABI 与编译器都按对齐假设生成代码。重排成员（把大的放前面）能省下这些字节，这是"结构体排序"这类工具的由来。

`union` 让多个成员共享起始地址，读法与写法可以不同：

```c
union U { unsigned long u; double d; };
/* one 8-byte region: u sees the bit pattern, d sees the floating value */
```

教材 3.9.2 用它解释"字节序可见性"：向 `union` 的 `double` 写 1.0，再从 `unsigned long` 读，得到 `0x3FF0000000000000`（小端机器上就是把 `00 00 00 00 00 00 F0 3F` 按小端拼回来）。这也是为什么第 2 章的字节序内容要在第 3 章再出现一次：只有到机器级，"同一串位、两种解释"才有可执行的形式。

<details markdown="1">
<summary>English</summary>

Array addressing has a single formula: element `A[i][j]` of `T A[L][C]` lives at `A + (i * C + j) * sizeof(T)`. The compiler hoists `i * C` out, leaving one scaled address computation inside the loop, so the inner loop of a 2-D array is exactly a contiguous walk — the machine-level reason chapter 6 finds row-major traversal fast and column-major traversal slow.

Fixed-size and variable-length arrays (VLAs) differ only in whether `C` is a constant or a runtime value: the former multiplies by a constant via `lea`/`imul` with an immediate, the latter needs a real `imul`. Section 3.8.5 demonstrates the second case with `int var_ele(long n, int A[n][n], long i, long j)`.

Struct layout follows two rules: **each member is placed at its own alignment** (`char` 1, `short` 2, `int` 4, `long`/pointer 8), and **the total size is padded up to the largest member alignment**. Hence:

```c
struct S { int i; char c; long l; };
/* i: 0..3, c: 4, padding: 5..7, l: 8..15  → sizeof = 16 */
```

The three bytes after `c` are internal fragmentation bought in exchange for 8-byte alignment of `l` — a misaligned 8-byte access still works on x86-64 (it may straddle a cache line and slow down), but the ABI and the compiler both assume alignment. Reordering members (largest first) reclaims those bytes, which is where "struct packing" tools come from.

A `union` makes members share a starting address, so you can write one way and read another:

```c
union U { unsigned long u; double d; };
/* one 8-byte region: u sees the bit pattern, d sees the floating value */
```

Section 3.9.2 uses this to make byte order visible: store 1.0 through the `double` member and read the `unsigned long` back to get `0x3FF0000000000000` (on a little-endian machine, that is `00 00 00 00 00 00 F0 3F` read back in little-endian order). It is also why chapter 2's byte-order material resurfaces here: "one bit pattern, two interpretations" only becomes executable at the machine level.

</details>

## 6. 指针、gdb 与缓冲区溢出（3.10）

指针在机器级就是"一个 8 字节整数，解引用时当作地址"。三级指针 `int ***p` 的读法是"取 8 字节 → 再取 8 字节 → 再取 4 字节"，每一层都是一次 `mov`：

| 表达式 | 汇编形状 | 语义 |
| --- | --- | --- |
| `p` | 寄存器/栈上的地址 | 值本身 |
| `*p` | `movq (%rdi), %rax` | 读 8 字节 |
| `**p` | `movq (%rdi), %rax; movq (%rax), %rax` | 两次访存 |
| `&p` | `leaq 8(%rsp), %rax` | 算地址，不访存 |

教材 3.10.2 给了一份 `gdb` 速查（官方也有单独的 [gdb 笔记 PDF](https://csapp.cs.cmu.edu/3e/docs/gdbnotes-x86-64.pdf)）。Bomb Lab 实际用得上的只有六条：

```bash
gdb ./bomb
(gdb) b phase_1            # break at a function entry
(gdb) run                  # run to the breakpoint
(gdb) disas phase_1        # disassemble the current function
(gdb) x/s $rdi             # read %rdi as an address, as a string
(gdb) x/8gx $rsp           # eight 8-byte words at the top of the stack
(gdb) stepi                # single-step one machine instruction
```

**缓冲区溢出**：教材 3.10.3 的 `echo` 用 `gets` 读进一个没有边界检查的栈数组。`gets` 已经不在现代工具链里（C11 移除了它，glibc 也早已删掉声明），本机复现同样机制要用 `strcpy`：

```c
/* over.c -- gcc -Og -fno-pie -no-pie -o over over.c */
#include <stdio.h>
#include <string.h>

void echo_it(const char *s) {
    char buf[8];
    strcpy(buf, s);   /* the textbook uses gets(buf) here */
    puts(buf);
}
```

本机（x86-64、GCC 16.2.1、glibc 2.44）三组实测：

| 构建方式 | 输入 | 结果 |
| --- | --- | --- |
| 默认（`-fstack-protector` 生效） | 8 个 `A` | 正常打印 `AAAAAAAA` |
| 默认 | 32 个 `A` | `*** stack smashing detected ***`，SIGABRT，退出码 134 |
| `-fno-stack-protector` | 32 个 `A` | 直接 SIGSEGV，退出码 139 |
| 默认 | — | `readelf -lW` 显示 `GNU_STACK ... RW`（无 `E`），即 NX 默认开启 |

栈保护的实现可以直接在反汇编里看到：函数序言 `mov %fs:0x28,%rax; mov %rax,0x8(%rsp)`，返回前再比较一次，不等就调 `__stack_chk_fail`。

三层防御与它们的绕过方式（教材 3.10.4）：

| 防御 | 机制 | 绕过 |
| --- | --- | --- |
| 栈保护（canary） | `%fs:0x28` 处的随机值，覆盖即检测到 | 泄露 canary（格式化字符串、越界读）后原样写回 |
| 不可执行栈（NX/XD） | 栈页无执行权限 | 不注入代码，改用已有的 `gadget` —— ROP |
| ASLR | 栈、堆、库基址随机化 | 泄露一个地址算偏移；或暴力重试（32 位下成功率可观） |

所以教材的结论是"这些防御提高成本，不解决问题"：真正的修法是**不写越界**——用 `fgets(buf, sizeof buf, stdin)` 这类带长度的接口，把"长度"写进类型系统或接口契约里。

<details markdown="1">
<summary>English</summary>

At the machine level a pointer is "an 8-byte integer used as an address when dereferenced". Reading `int ***p` means "load 8 bytes → load 8 bytes → load 4 bytes", one `mov` per level:

| Expression | Assembly shape | Meaning |
| --- | --- | --- |
| `p` | address in a register or on the stack | the value itself |
| `*p` | `movq (%rdi), %rax` | load 8 bytes |
| `**p` | `movq (%rdi), %rax; movq (%rax), %rax` | two memory accesses |
| `&p` | `leaq 8(%rsp), %rax` | compute an address, no access |

Section 3.10.2 ships a `gdb` cheat sheet (there is also a standalone [gdb notes PDF](https://csapp.cs.cmu.edu/3e/docs/gdbnotes-x86-64.pdf)). Bomb Lab really only needs six commands:

```bash
gdb ./bomb
(gdb) b phase_1            # break at a function entry
(gdb) run                  # run to the breakpoint
(gdb) disas phase_1        # disassemble the current function
(gdb) x/s $rdi             # read %rdi as an address, as a string
(gdb) x/8gx $rsp           # eight 8-byte words at the top of the stack
(gdb) stepi                # single-step one machine instruction
```

**Buffer overflow**: the `echo` function in section 3.10.3 reads into an unchecked stack array with `gets`. `gets` is gone from modern toolchains (C11 removed it and glibc dropped the declaration long ago), so reproducing the same mechanism locally needs `strcpy`:

```c
/* over.c -- gcc -Og -fno-pie -no-pie -o over over.c */
#include <stdio.h>
#include <string.h>

void echo_it(const char *s) {
    char buf[8];
    strcpy(buf, s);   /* the textbook uses gets(buf) here */
    puts(buf);
}
```

Three measured variants on this machine (x86-64, GCC 16.2.1, glibc 2.44):

| Build | Input | Result |
| --- | --- | --- |
| default (`-fstack-protector` active) | 8 × `A` | prints `AAAAAAAA` normally |
| default | 32 × `A` | `*** stack smashing detected ***`, SIGABRT, exit code 134 |
| `-fno-stack-protector` | 32 × `A` | plain SIGSEGV, exit code 139 |
| default | — | `readelf -lW` shows `GNU_STACK ... RW` (no `E`), i.e. NX is on by default |

The protection is visible in the disassembly: the prologue does `mov %fs:0x28,%rax; mov %rax,0x8(%rsp)` and the epilogue compares it again, calling `__stack_chk_fail` on mismatch.

The three defenses and how they are bypassed (section 3.10.4):

| Defense | Mechanism | Bypass |
| --- | --- | --- |
| stack canary | random value at `%fs:0x28`, checked after overwrite | leak the canary (format string, out-of-bounds read), write it back |
| non-executable stack (NX/XD) | stack pages lack execute permission | no injected code; chain existing `gadgets` instead — ROP |
| ASLR | randomizes stack, heap, library bases | leak one address to compute the offset, or brute-force (feasible on 32-bit) |

Hence the textbook's conclusion: these defenses raise the cost, they do not solve the problem. The real fix is not writing out of bounds — use length-bounded interfaces such as `fgets(buf, sizeof buf, stdin)` and push length into the type system or the interface contract.

</details>

## 7. 浮点代码（3.11）

浮点走另一套寄存器：`%xmm0`–`%xmm15`，每个 128 位（SSE/AVX 下更宽，但一次只用一个 `float`/`double` 的位置）。整型与浮点的指令**完全分开**，这就是为什么 `float` 与 `int` 之间的转换要专门的 `cvt` 指令，也是为什么浮点代码里 `%rax` 常常只当搬运工。

| 动作 | 单精度 | 双精度 |
| --- | --- | --- |
| 载入/存出 | `movss`（4 字节） | `movsd`（8 字节） |
| 加减乘除 | `addss` `subss` `mulss` `divss` | `addsd` `subsd` `mulsd` `divsd` |
| 比较 | `ucomiss` / `comiss` | `ucomisd` / `comisd` |
| 整型 → 浮点 | `cvtsi2ss` | `cvtsi2sd` |
| 单 ↔ 双 | `cvtss2sd` | `cvtsd2ss` |
| 浮点 → 整型（截断） | `cvttss2si` | `cvttsd2si` |

参数传递也有自己的寄存器：浮点参数走 `%xmm0`–`%xmm7`，返回值在 `%xmm0`；混合签名按各自序列独立编号（第 3 个浮点参数在 `%xmm2`，第 3 个整型参数在 `%rdx`）。

比较是这节最容易踩坑的地方。`ucomiss S1, S2` 比较 `S2` 与 `S1`，设置 `ZF/PF/CF`：

| 关系 | `ZF` | `PF` | `CF` |
| --- | --- | --- | --- |
| 无序（有 NaN） | 1 | 1 | 1 |
| `S2 > S1` | 0 | 0 | 0 |
| `S2 < S1` | 0 | 0 | 1 |
| `S2 == S1` | 1 | 0 | 0 |

于是 `a == b` 不能只测 `ZF`——NaN 也把 `ZF` 置 1，必须同时确认 `PF = 0`（有序）。这就是教材 3.11.6 说的"C 的 `==` 在浮点上编译成两条判断"（`ucomiss` + `jp` 跳过 + `je`）。`ucomiss` 与 `comiss` 的差别在 NaN：`comiss` 遇到 NaN 会发 `invalid` 异常，`ucomiss` 只在 `SIGFPE` 被显式打开时才报。

浮点常量常被编译器塞进 `.rodata`（`1.0` 的位模式），或者用 `xorpd %xmm0, %xmm0` 造 0——不要因为是浮点就以为"没有清零指令"。

<details markdown="1">
<summary>English</summary>

Floating point has its own registers: `%xmm0`–`%xmm15`, each 128 bits wide (wider under AVX, but one `float`/`double` slot is used at a time). Integer and floating-point instructions are **completely separate**, which is why conversions between `float` and `int` need dedicated `cvt` instructions and why `%rax` often just ferries bits around in floating-point code.

| Action | Single precision | Double precision |
| --- | --- | --- |
| load / store | `movss` (4 bytes) | `movsd` (8 bytes) |
| add, sub, mul, div | `addss` `subss` `mulss` `divss` | `addsd` `subsd` `mulsd` `divsd` |
| compare | `ucomiss` / `comiss` | `ucomisd` / `comisd` |
| integer → float | `cvtsi2ss` | `cvtsi2sd` |
| single ↔ double | `cvtss2sd` | `cvtsd2ss` |
| float → integer (truncating) | `cvttss2si` | `cvttsd2si` |

Argument passing has its own registers too: floating-point arguments go in `%xmm0`–`%xmm7` with the return value in `%xmm0`, and a mixed signature numbers each sequence independently (the 3rd float argument is in `%xmm2`, the 3rd integer argument in `%rdx`).

Comparison is where this section bites. `ucomiss S1, S2` compares `S2` against `S1` and sets `ZF/PF/CF`:

| Relation | `ZF` | `PF` | `CF` |
| --- | --- | --- | --- |
| unordered (a NaN present) | 1 | 1 | 1 |
| `S2 > S1` | 0 | 0 | 0 |
| `S2 < S1` | 0 | 0 | 1 |
| `S2 == S1` | 1 | 0 | 0 |

So `a == b` cannot test `ZF` alone — NaN sets `ZF` as well, and `PF = 0` (ordered) must be confirmed too. That is what section 3.11.6 means by "C's `==` compiles into two tests on floating point" (`ucomiss` + skip on `jp` + `je`). The difference between `ucomiss` and `comiss` is NaN: `comiss` raises `invalid` on a NaN, while `ucomiss` only does when `SIGFPE` is explicitly enabled.

Floating constants are usually parked in `.rodata` (the bit pattern of `1.0`) or produced with `xorpd %xmm0, %xmm0` for zero — do not assume "there is no clear instruction" just because the value is floating point.

</details>

## 与 LAB

| LAB | 入口 | 关键约束 | 常见坑 |
| --- | --- | --- | --- |
| Bomb Lab | [bomblab.pdf](https://csapp.cs.cmu.edu/3e/bomblab.pdf) · [自测用 bomb.tar](https://csapp.cs.cmu.edu/3e/bomb.tar) | 6 个 phase，每关一个输入；官方评分里前 4 关各 10 分、第 5/6 关各 15 分；自测版关闭了上报评分服务器的功能 | 用 `b`/`disas`/`x/s $rdi` 读比较逻辑，而不是盲试；`strings` 常能直接看到预期格式；关掉 `ASLR` 让地址可复现 |
| Attack Lab | [attacklab.pdf](https://csapp.cs.cmu.edu/3e/attacklab.pdf) · [自测用 target1.tar](https://csapp.cs.cmu.edu/3e/target1.tar) | 五个目标：CTARGET 的 `touch1`/`touch2`/`touch3`（代码注入），RTARGET 的 `touch2`/`touch3`（ROP）；cookie 在 `cookie.txt`；`hex2raw` 生成注入串；ROP 只能用 `start_farm` 到 `end_farm` 之间的字节 | 字节序写反是最常见的失败原因（`0x401234` 要写成 `34 12 40 00`）；缓冲区内放代码的地址要用 `%rsp` 的当前值算；`ret` 要 8 字节对齐，必要时补 `nop`；自测二进制要加 `-q` 才不会去连不存在的评分服务器 |

<details markdown="1">
<summary>English</summary>

| Lab | Entry | Key constraints | Common pitfalls |
| --- | --- | --- | --- |
| Bomb Lab | [bomblab.pdf](https://csapp.cs.cmu.edu/3e/bomblab.pdf) · [self-study bomb.tar](https://csapp.cs.cmu.edu/3e/bomb.tar) | six phases, one input each; in the official grading the first four are worth 10 points and phases 5–6 are worth 15; the self-study binary has the grading-server notification disabled | read the comparison with `b`/`disas`/`x/s $rdi` instead of guessing; `strings` often reveals the expected format; disable `ASLR` to keep addresses reproducible |
| Attack Lab | [attacklab.pdf](https://csapp.cs.cmu.edu/3e/attacklab.pdf) · [self-study target1.tar](https://csapp.cs.cmu.edu/3e/target1.tar) | five targets: `touch1`/`touch2`/`touch3` on CTARGET (code injection) and `touch2`/`touch3` on RTARGET (ROP); the cookie lives in `cookie.txt`; `hex2raw` builds the payload; ROP may only use bytes between `start_farm` and `end_farm` | byte order is the most common failure (`0x401234` must be written `34 12 40 00`); the address of code inside the buffer must be computed from the current `%rsp`; `ret` needs 8-byte alignment, pad with `nop` if necessary; the self-study binaries need `-q` so they do not contact a nonexistent grading server |

</details>

## 参考

- 教材：第 3 章 Machine-Level Representation of Programs（3.1 历史、3.2 程序编码、3.3 数据格式、3.4 访问信息、3.5 算术与逻辑、3.6 控制、3.7 过程、3.8 数组、3.9 异构数据结构、3.10 控制与数据结合、3.11 浮点代码）
- 讲义：[`05-machine-basics.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/05-machine-basics.pdf)（第 5 讲，2015-09-15）、[`06-machine-control.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/06-machine-control.pdf)（第 6 讲，2015-09-17）、[`07-machine-procedures.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/07-machine-procedures.pdf)（第 7 讲，2015-09-22）、[`08-machine-data.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/08-machine-data.pdf)（第 8 讲，2015-09-24）、[`09-machine-advanced.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/09-machine-advanced.pdf)（第 9 讲，2015-09-29）
- 讲义代码：[`code/05-machine-basics.tar`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/code/05-machine-basics.tar) 起，共五份 tarball
- 一手材料：[gdb notes for x86-64](https://csapp.cs.cmu.edu/3e/docs/gdbnotes-x86-64.pdf)、[Web Aside ASM:EASM](https://csapp.cs.cmu.edu/3e/waside/waside-embedded-asm.pdf)（汇编与 C 混写）、[官方 LAB 页](https://csapp.cs.cmu.edu/3e/labs.html)
- 本机验证环境：x86-64、`gcc (GCC) 16.2.1`、glibc 2.44、Linux；所有反汇编与退出码均为本机实测，地址随工具链与 `-fno-pie -no-pie` 设置而变
