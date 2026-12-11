# 04 · 处理器体系结构：从 ISA 到流水线

**一句话：** ISA 是软件与硬件之间的契约，流水线是履行这份契约的实现方式；一旦并发执行，代价就变成两种冒险——数据要旁路、控制要预测，而预测错了就得插气泡。

> 教材：CS:APP3e 第 4 章 Processor Architecture（4.1–4.6）
> 讲义：**15-213 Fall 2015 没有这一章的讲次**。全学期 27 讲里第 4 章只出现在 Architecture Lab 与课后阅读中；本章以教材结构 + 官方 Y86-64 模拟器文档为准：[`simguide.pdf`](https://csapp.cs.cmu.edu/3e/simguide.pdf)、[`archlab.pdf`](https://csapp.cs.cmu.edu/3e/archlab.pdf)、Web Aside [`arch:vlog`](https://csapp.cs.cmu.edu/3e/waside/waside-verilog.pdf)（Verilog 版流水线 Y86-64）与 [`arch:hcl`](https://csapp.cs.cmu.edu/3e/waside/waside-hcl.pdf)（各处理器版本的 HCL）
> 视频：[15-213 Fall 2015 录像](https://scs.hosted.panopto.com/Panopto/Pages/Sessions/List.aspx#folderID=%22b96d90ae-9871-4fae-91e2-b1627b43e25e%22)（不含第 4 章内容）
> 专栏：[CS:APP 双语笔记](/learning/csapp/)
> LAB：[Architecture Lab](https://csapp.cs.cmu.edu/3e/archlab.pdf)、模拟器源码 [`sim.tar`](https://csapp.cs.cmu.edu/3e/sim.tar)

## TL;DR

- Y86-64 是 x86-64 的精简子集：15 个寄存器（`%rax`–`%r14`）、8 字节定长操作数、没有浮点、没有 `%r15`；一条指令 1 字节 `icode:ifun` 开头，后面才是寄存器字节或 8 字节常数
- 指令编码的规律是"有寄存器就多 1 字节"：`halt`/`ret`/`nop` 只有 1 字节，`rrmovq` 是 2 字节（`icode:ifun` + `rA:rB`），`irmovq`/`rmmovq`/`mrmovq`/`jXX`/`call` 是 10 字节（再跟 8 字节立即数或地址）
- HCL 只描述两件事：组合逻辑（`bool` 表达式、`int` 表达式、`case` 多路选择）与时序逻辑（寄存器在时钟沿更新），所以一个处理器 = 组合逻辑 + 时钟
- SEQ 一条指令走完六个阶段（取指、译码、执行、访存、写回、更新 PC），CPI 天然是 1，但时钟周期必须容忍最慢阶段
- 流水线把吞吐量变成"1 / 最慢阶段延迟"，代价是三种冒险：数据冒险靠**旁路**（forwarding），加载-使用冒险靠**停顿 + 气泡**，控制冒险靠**预测 PC**，预测错就插气泡
- Architecture Lab 的 `ncopy` 基线是 897 周期 / 63 元素 = 14.24 CPE，平均 15.18；拿到 60 分需要平均 CPE < 7.50（官方最佳 7.48）

<details markdown="1">
<summary>English</summary>

- Y86-64 is a trimmed subset of x86-64: 15 registers (`%rax`–`%r14`), fixed 8-byte operands, no floating point, and no `%r15`; every instruction starts with a 1-byte `icode:ifun`, followed by a register byte or an 8-byte constant
- The encoding rule is "registers add one byte": `halt`/`ret`/`nop` are 1 byte, `rrmovq` is 2 bytes (`icode:ifun` plus `rA:rB`), and `irmovq`/`rmmovq`/`mrmovq`/`jXX`/`call` are 10 bytes (plus 8 bytes of immediate or address)
- HCL describes exactly two things: combinational logic (`bool` expressions, `int` expressions, `case` multiplexers) and sequential logic (registers updated on the clock edge); a processor is therefore combinational logic plus a clock
- SEQ runs one instruction through all six stages (fetch, decode, execute, memory, write back, PC update), so its CPI is trivially 1, but the clock period must tolerate the slowest stage
- Pipelining turns throughput into "1 / slowest stage delay" and buys three hazards: data hazards are fixed by **forwarding**, load-use hazards by **stall plus bubble**, and control hazards by **predicting the PC**, injecting bubbles when the prediction is wrong
- The Architecture Lab's baseline `ncopy` costs 897 cycles for 63 elements = 14.24 CPE, averaging 15.18; full marks require an average CPE below 7.50 (the official best is 7.48)

</details>

## 1. Y86-64：一个能一张表列完的 ISA（4.1）

Y86-64 的设计目的是"可教"：把 x86-64 裁到能用一节课讲完，但保留条件码、栈与异常这些关键机制。它去掉的东西同样重要：没有浮点、没有 `%r15`、没有变长指令、整数只有 8 字节一种宽度；`addq/subq/andq/xorq` 都只有"寄存器 + 寄存器"形式，**没有**"立即数 + 寄存器"的 `OPq`——这正是教材要在习题里引入 `iaddq V, rB` 的原因。

**程序员可见状态**有五部分：15 个通用寄存器、条件码 `ZF/SF/OF`、程序计数器 `PC`、内存（按 8 字节小端寻址的字节数组）、状态码 `Stat`。

| `icode` | 指令 | 助记符 | 编码长度 |
| --- | --- | --- | --- |
| 0 | `nop` | `nop` | 1 |
| 1 | `halt` | `halt` | 1 |
| 2 | `rrmovq` | `rrmovq rA, rB` | 2 |
| 3 | `irmovq` | `irmovq V, rB` | 10 |
| 4 | `rmmovq` | `rmmovq rA, D(rB)` | 10 |
| 5 | `mrmovq` | `mrmovq D(rB), rA` | 10 |
| 6 | `OPq` | `addq` `subq` `andq` `xorq` | 2（`ifun` 区分四种运算） |
| 7 | `jXX` | `jmp` `jle` `jl` `je` `jne` `jge` `jg` | 9 |
| 8 | `call` | `call Dest` | 9 |
| 9 | `ret` | `ret` | 1 |
| A | `pushq` | `pushq rA` | 2 |
| B | `popq` | `popq rA` | 2 |

`iaddq` 不在这张表里——它是教材习题里要求读者加进 SEQ 的新指令，Architecture Lab 的 Part B 就是实现它。这条设计很妙：加一条"立即数与寄存器相加"的指令，迫使你走一遍取指、译码、执行、写回四处的改动。官方模拟器源码 `sim/misc/isa.c` 的指令表里已经收录了 `iaddq`（10 字节：`icode:ifun` + 寄存器字节 + 8 字节立即数），所以 YAS/YIS 能汇编和模拟它，真正缺这条指令的是 `seq-full.hcl`。

编码规则只有三条：

1. 第一个字节总是 `icode:ifun`（高 4 位指令码，低 4 位功能码）。
2. 需要寄存器操作数时跟一个字节，`rA` 在高 4 位、`rB` 在低 4 位；不需要的那个填 `0xF`（`irmovq` 的源、`rrmovq` 的 `ifun` 之外的空位都是 `F`）。
3. 需要常数或地址时跟 8 字节小端立即数。

于是 `rrmovq %rsp, %rax` 编码为 `20 04`（`icode=2, ifun=0`；`rA=0`（`%rax`）、`rB=4`（`%rsp`）——注意源在前、目的在后，与 AT&T 的 `src, dst` 顺序一致）；`irmovq $0x1234, %rbx` 编码为 `30 f3 3412 0000 0000 0000`。

状态码有四个：`AOK`、`HLT`（执行了 `halt`）、`ADR`（取指或访存地址越界）、`INS`（非法指令）。Y86-64 **没有异常处理**：遇到 `ADR`/`INS` 就置状态码并停止，这一点与真实处理器（第 8 章：异常表、返回地址、处理程序）差别很大，是本 ISA 最大的教学简化。

一段循环求和的 Y86-64 代码长这样（语义等价于教材 4.1.5 的 `sum`）：

```asm
# long sum(long *start, long count)
# %rdi = start, %rsi = count
sum:
        xorq    %rax, %rax          # sum = 0
        andq    %rsi, %rsi          # set CC on count
        jmp     test
loop:
        mrmovq  (%rdi), %r10        # r10 = *start
        addq    %r10, %rax          # sum += r10
        irmovq  $8, %r11
        addq    %r11, %rdi          # start++
        irmovq  $1, %r11
        subq    %r11, %rsi          # count--
test:
        jne     loop                # uses the codes from the previous step
        ret
```

这段代码体现了 Y86-64 与 x86-64 的两个差别：没有 `incq`/`decq`，所以循环计数要用 `irmovq $1` + `subq`；`jne` 依赖上一条算术指令设置的条件码，所以循环测试与自减是**同一条指令的两半**。

<details markdown="1">
<summary>English</summary>

Y86-64 exists to be teachable: it trims x86-64 down to something one lecture can cover while keeping condition codes, the stack, and exceptions. What it removes matters just as much: no floating point, no `%r15`, no variable-length instructions, and only 8-byte integer data; `addq/subq/andq/xorq` come only in "register + register" form — there is **no** `OPq` with an immediate operand, which is precisely why the textbook introduces `iaddq V, rB` as a homework exercise.

**Programmer-visible state** has five parts: 15 general-purpose registers, the condition codes `ZF/SF/OF`, the program counter `PC`, memory (a byte array addressed in 8-byte little-endian words), and the status code `Stat`.

| `icode` | Instruction | Mnemonic | Encoding length |
| --- | --- | --- | --- |
| 0 | `nop` | `nop` | 1 |
| 1 | `halt` | `halt` | 1 |
| 2 | `rrmovq` | `rrmovq rA, rB` | 2 |
| 3 | `irmovq` | `irmovq V, rB` | 10 |
| 4 | `rmmovq` | `rmmovq rA, D(rB)` | 10 |
| 5 | `mrmovq` | `mrmovq D(rB), rA` | 10 |
| 6 | `OPq` | `addq` `subq` `andq` `xorq` | 2 (`ifun` selects the operation) |
| 7 | `jXX` | `jmp` `jle` `jl` `je` `jne` `jge` `jg` | 9 |
| 8 | `call` | `call Dest` | 9 |
| 9 | `ret` | `ret` | 1 |
| A | `pushq` | `pushq rA` | 2 |
| B | `popq` | `popq rA` | 2 |

`iaddq` is not in the table — it is the instruction the textbook's homework asks you to add to SEQ, and Part B of the Architecture Lab implements exactly that. The design is clever: adding "immediate plus register" forces you through fetch, decode, execute, and write back. The official simulator source lists `iaddq` in its instruction table in `sim/misc/isa.c` (10 bytes: `icode:ifun` + register byte + 8-byte immediate), so YAS and YIS can already assemble and simulate it; what lacks the instruction is `seq-full.hcl`.

There are only three encoding rules:

1. The first byte is always `icode:ifun` (instruction code in the high nibble, function code in the low nibble).
2. If register operands are needed, one byte follows with `rA` in the high nibble and `rB` in the low nibble; the unused one is `0xF` (`irmovq`'s source, for example).
3. If a constant or address is needed, 8 little-endian bytes follow.

So `rrmovq %rsp, %rax` encodes as `20 04` (`icode=2, ifun=0`; `rA=0` for `%rax`, `rB=4` for `%rsp` — source first, destination second, matching AT&T order), and `irmovq $0x1234, %rbx` encodes as `30 f3 3412 0000 0000 0000`.

There are four status codes: `AOK`, `HLT` (a `halt` executed), `ADR` (an instruction fetch or memory access went out of bounds), and `INS` (invalid instruction). Y86-64 has **no exception handling**: on `ADR`/`INS` it sets the status and stops. That is its biggest pedagogical simplification, and the contrast with chapter 8 (exception tables, return addresses, handlers) is the point.

A looping sum in Y86-64 looks like this (semantically the `sum` of textbook section 4.1.5):

```asm
# long sum(long *start, long count)
# %rdi = start, %rsi = count
sum:
        xorq    %rax, %rax          # sum = 0
        andq    %rsi, %rsi          # set CC on count
        jmp     test
loop:
        mrmovq  (%rdi), %r10        # r10 = *start
        addq    %r10, %rax          # sum += r10
        irmovq  $8, %r11
        addq    %r11, %rdi          # start++
        irmovq  $1, %r11
        subq    %r11, %rsi          # count--
test:
        jne     loop                # uses the codes from the previous step
        ret
```

Two differences from x86-64 show up here: there is no `incq`/`decq`, so the counter needs `irmovq $1` plus `subq`; and `jne` depends on codes set by the immediately preceding arithmetic instruction, so the loop test and the decrement are two halves of the same step.

</details>

## 2. HCL：用两种表达式描述硬件（4.2）

HCL（Hardware Control Language）不是编程语言，它是**写法的约束**：一个处理器被拆成两类东西，组合逻辑与时序逻辑，HCL 只允许你描述这两种。

组合逻辑 = 输出只取决于当前输入。HCL 给了两种表达式：

```
bool Eq = (A == B);                 # 1 bit: boolean expression
bool lt = (A < B);                  # signed comparison
int  out = [ s : A; 1 : B; ];       # 64 bits: multiplexer (s = 0 picks A, s = 1 picks B)
int  alu = [ icode == 2 : valA;     # case form: first true condition wins
             icode == 6 : aluA;
             1 : 0; ];
```

硬件元件就是这两类表达式的组合：与/或/非门 → 组合电路 → 多路选择器（mux）→ 字级（64 位）电路 → 算术逻辑单元（ALU）。ALU 的 HCL 描述里只有 `add`/`sub`/`and`/`xor` 四种操作加一个比较，条件码 `OF`/`ZF`/`SF` 由结果直接算出——注意 `OF` 在 HCL 里的写法是"两个正数相加得负数，或两个负数相加得正数"，这正好对应第 3 章"`OF` 什么时候置位"的机器级定义。

时序逻辑 = 输出取决于**时钟沿**上的状态。HCL 里只有两种：寄存器（`word` 或 `bool`，写 = 在时钟沿更新）与随机访问内存（`rmem`/`wmem`，读是组合逻辑，写是时钟沿）。所以：

| 你的直觉 | HCL 的现实 |
| --- | --- |
| 变量赋值 | 只在时钟沿发生；组合逻辑里不能"赋值" |
| 函数的多次调用 | 硬件是**同时**求值的，没有调用顺序 |
| `if` 分支开销 | mux 与 case 是纯组合逻辑，没有"跳转"概念；分支的代价在下一节的 PC 选择上 |

这也是 HCL 里最容易写错的地方：写了 `r10 = ...` 却忘了它只在时钟沿生效，于是同一个周期里后面读到的是旧值。教材 4.2.5 用寄存器文件（register file）说明：Y86-64 的寄存器堆有两个读端口与一个写端口，写端口在时钟沿生效，读端口是组合逻辑——**同周期写后立刻读**得到的是旧值，这条规则直接决定了第 5 节旁路逻辑的必要性。

<details markdown="1">
<summary>English</summary>

HCL (Hardware Control Language) is not a programming language; it is a constraint on notation. A processor is split into exactly two kinds of things — combinational and sequential logic — and HCL lets you describe those two.

Combinational logic means the output depends only on current inputs. HCL offers two expression forms:

```
bool Eq = (A == B);                 # 1 bit: boolean expression
bool lt = (A < B);                  # signed comparison
int  out = [ s : A; 1 : B; ];       # 64 bits: multiplexer (s = 0 picks A, s = 1 picks B)
int  alu = [ icode == 2 : valA;     # case form: first true condition wins
             icode == 6 : aluA;
             1 : 0; ];
```

Hardware components are built from these: AND/OR/NOT gates → combinational circuits → multiplexers → word-level (64-bit) circuits → the arithmetic logic unit. The ALU's HCL has only `add`/`sub`/`and`/`xor` plus a comparison, and `OF`/`ZF`/`SF` come straight out of the result — note that HCL writes `OF` as "two positives summing to a negative, or two negatives summing to a positive", which is exactly the machine-level definition from chapter 3.

Sequential logic means the output depends on state **at the clock edge**. HCL has only two such elements: registers (`word` or `bool`, written on the clock edge) and random access memory (`rmem`/`wmem`, where reads are combinational and writes happen at the edge). Hence:

| Your intuition | HCL reality |
| --- | --- |
| variable assignment | happens only at the clock edge; combinational logic cannot "assign" |
| calling a function repeatedly | hardware evaluates **simultaneously**; there is no call order |
| cost of an `if` | mux and case are pure combinational logic with no notion of jumping; the cost of a branch lives in next-PC selection |

This is where HCL is most often miswritten: you write `r10 = ...` and forget that it takes effect only at the edge, so later reads in the same cycle see the old value. Section 4.2.5 makes the point with the register file: Y86-64's register file has two read ports and one write port; writes land at the clock edge while reads are combinational, so **writing then reading in the same cycle returns the old value** — a rule that directly motivates the forwarding logic in section 5.

</details>

## 3. SEQ：一条指令六个阶段（4.3）

SEQ 是"每周期一条指令"的实现，把一条指令拆成六个阶段：

| 阶段 | 干什么 | 关键元件 |
| --- | --- | --- |
| 取指（Fetch） | 从 `PC` 读 10 字节，拆出 `icode`/`ifun`/`rA`/`rB`/`valC`/`valP` | 指令内存、PC 自增逻辑（`valP = PC + 1/2/9/10`） |
| 译码（Decode） | 从寄存器堆读 `valA`、`valB` | 寄存器堆（两个读端口） |
| 执行（Execute） | ALU 算 `valE`（算术结果或地址） | ALU、条件码逻辑 |
| 访存（Memory） | 读 `valM` 或写内存 | 数据内存 |
| 写回（Write back） | 把 `valE`/`valM` 写回寄存器 | 寄存器堆写端口 |
| 更新 PC（PC update） | `PC = valC`/`valP`/`valM`（`ret`/`jXX`） | PC 寄存器 |

每个阶段由一小段 HCL 描述，再把六段串起来：SEQ 的硬件结构图就是这六个盒子加中间那根总线式的数据通路。时序上有一条硬规则：**寄存器只在时钟沿更新**，所以一个周期里所有组合逻辑的输入都是本周期开始时的值，输出在时钟沿一次性锁存。这就是 SEQ 的 CPI = 1 的原因，也是它的致命缺点——时钟周期必须等于**最慢阶段**的延迟，快阶段只能空等。教材的五个阶段延迟里取指与访存最贵，于是后面流水线的收益几乎全部来自"让贵阶段满负荷"。

`ret` 在 SEQ 里很简单：写回阶段把 `valM`（从栈上弹出的返回地址）送进 PC。到了流水线，这一条指令会变成整章最麻烦的特例（见第 5 节）。

<details markdown="1">
<summary>English</summary>

SEQ is the "one instruction per cycle" implementation, splitting each instruction into six stages:

| Stage | What happens | Key components |
| --- | --- | --- |
| Fetch | read 10 bytes at `PC`, extract `icode`/`ifun`/`rA`/`rB`/`valC`/`valP` | instruction memory, PC increment logic (`valP = PC + 1/2/9/10`) |
| Decode | read `valA`, `valB` from the register file | register file (two read ports) |
| Execute | ALU computes `valE` (arithmetic result or address) | ALU, condition-code logic |
| Memory | read `valM` or write memory | data memory |
| Write back | write `valE`/`valM` into the register file | register-file write port |
| PC update | `PC = valC`/`valP`/`valM` (for `ret`/`jXX`) | PC register |

Each stage is a short piece of HCL, and SEQ is those six pieces wired together: the hardware diagram is six boxes plus the datapath between them. One timing rule dominates: **registers update only at the clock edge**, so within a cycle every combinational input is the value from the start of that cycle and all results latch at once. That is why SEQ's CPI is 1, and also its fatal flaw — the clock period must equal the **slowest stage**, so fast stages sit idle. Among the textbook's five stage delays, fetch and memory are the expensive ones, so almost all of pipelining's gain comes from keeping expensive stages busy.

`ret` is trivial in SEQ: the write-back stage feeds `valM` (the return address popped from the stack) into the PC. In the pipeline, this one instruction becomes the whole chapter's hardest special case (see section 5).

</details>

## 4. 流水线的一般原理（4.4）

流水线要区分两个指标：**延迟**（一条指令从进入到完成）与**吞吐量**（单位时间完成多少条）。非流水线的延迟是各阶段之和，吞吐量是 1/延迟；理想流水线的延迟不变（还是各阶段之和），吞吐量变成 1/**最慢阶段**。

经典的三段流水线（取指 100ps、译码 100ps、执行 100ps）在稳定状态下每 100ps 完成一条，而不是每 300ps。代价有三：

| 限制 | 后果 |
| --- | --- |
| 阶段不均衡 | 吞吐量由最慢阶段决定；把慢阶段再切一刀才有收益 |
| 流水线寄存器开销 | 每个阶段之间要加寄存器（有建立时间），所以周期略大于最慢组合延迟 |
| 反馈路径 | 有反馈（跳转、`ret`、异常）时"后面已经取进来的指令"可能是错的 |

第三条是本章的核心。SEQ+ 把"更新 PC"从第六阶段挪到**周期开头**（提前算出下一条 PC），这是流水线的前置改造：PC 必须在取指之前就绪，否则第一级永远等上一级的 PC。教材 4.4.4 用"带反馈的组合电路"说明：一旦电路里有环（PC ← 指令执行结果），流水线就必须对环做出选择——预测，或者停顿。

<details markdown="1">
<summary>English</summary>

Pipelining separates two metrics: **latency** (time for one instruction from start to finish) and **throughput** (instructions completed per unit time). Non-pipelined, latency is the sum of stage delays and throughput is 1/latency; an ideal pipeline keeps latency unchanged and turns throughput into 1/**slowest stage**.

The textbook's three-stage example (fetch 100 ps, decode 100 ps, execute 100 ps) retires one instruction every 100 ps instead of every 300 ps. The price comes in three forms:

| Limitation | Consequence |
| --- | --- |
| unbalanced stages | throughput is set by the slowest stage; only splitting that stage helps |
| pipeline register overhead | registers sit between stages (with setup time), so the cycle slightly exceeds the slowest combinational delay |
| feedback paths | with feedback (jumps, `ret`, exceptions) the instructions already fetched may be wrong |

The third is the heart of the chapter. SEQ+ moves "update PC" from the sixth stage to the **start of the cycle** (computing the next PC early) — a prerequisite for pipelining, since the PC must be ready before fetch or the first stage waits forever. Section 4.4.4 frames this with "combinational circuits with feedback": once the circuit contains a loop (PC ← instruction result), the pipeline must decide what to do about that loop — predict, or stall.

</details>

## 5. PIPE：流水线 Y86-64 与三种冒险（4.5）

PIPE 把五个阶段（取指 F、译码 D、执行 E、访存 M、写回 W）之间插上流水线寄存器，于是同一时刻五条指令各占一个阶段。教科书式的收益立刻兑现：吞吐量约等于 1 / 最慢阶段。但三条"指令之间互相影响"的路径全部暴露出来。

### 5.1 数据冒险与旁路

```
mrmovq (%rdi), %r10     # the value only exists after the M stage
addq   %r10, %rax       # needed in the E stage
```

值要等在 M 阶段结束才有，而使用它的指令在下一个周期就进了 E 阶段。两种解法：

| 情况 | 解法 | 代价 |
| --- | --- | --- |
| 前一条指令在 E 阶段就能算出结果（算术、`irmovq`） | **旁路**（forwarding）：把 `e_valE`/`M_valE` 直接接到 ALU 输入端 | 无（只加多路选择器） |
| 前一条是 `mrmovq`（值要到 M 阶段才有）——**加载-使用冒险** | **停顿**（stall）：让 D 与 F 停一拍，同时给 E 插一个气泡 | 1 个周期 |

旁路的优先级是硬编码的：`e_valE`（最近）> `M_valE` > 寄存器堆读出的值，并且要判断"目的寄存器不是 `0xF`、且确实等于源寄存器"。教材 4.5.5 的 HCL 片段就是这个优先级链——写错顺序就会拿到旧值。

### 5.2 控制冒险与 PC 预测

取指阶段必须知道下一条 PC，但分支的结果要到 E 阶段才知道。PIPE 的做法是**预测**：`jXX` 预测"跳转"，`ret` 预测……预测不了。

| 情形 | 处理 | 气泡数 |
| --- | --- | --- |
| 普通顺序指令 | 预测 `valP` | 0 |
| `jXX` | 预测"跳"（`valC`），E 阶段验证 | 猜对 0，猜错 2 |
| `ret` | 目标地址要到 W 阶段才写回 PC | 3 |

猜错时，已经进入 D 与 E 的两条指令是错的，控制逻辑把它们替换成气泡（`bubble`），并把 PC 改成正确值。`ret` 更糟：返回地址在 W 阶段才从内存弹出，F/D/E 三级的指令全部作废，所以要插 3 个气泡。这是"预测 + 事后修正"的通用模式：**代价 = 猜错的概率 × 清空的深度**。

### 5.3 异常与流水线控制

Y86-64 的异常只有"置状态码并停止"，所以流水线只需要处理一件小事：**异常要按程序顺序生效**。若一条指令在 E 阶段发现 `INS`，而它后面还有指令已经进了流水线，正确行为是"这条之前的所有指令都完成，这条之后的都不许改状态"。PIPE 用"记录最早出现的异常状态码，禁止后续写回"实现，思路与真实处理器的精确异常（第 8 章）相同。

流水线的控制逻辑最终就是一张表：把"源/目的寄存器匹配、`mrmovq` 在 E 阶段、分支猜错、`ret` 在流水线中、异常"这些条件组合起来，决定每一级是**正常推进**、**停顿**还是**插气泡**。教材 4.5.8 的 `Pipeline control` 一节列的就是这张表，它也是 4.6 节"未完成的事"里被点名的地方（这些控制逻辑在真实处理器里由更复杂的机制承担）。

### 5.4 性能

指令数 `I`、平均每条指令的气泡数 `p`，则 `C = (1 + p) × I`，`CPI = C / I = 1 + p`。教材 4.5.9 的估算是：分支占比 20%、其中 40% 猜错（每条 2 个气泡），加载-使用冒险占比 25%，`ret` 占比 4%，合起来 `p ≈ 0.2×0.4×2 + 0.25 + 0.04×3 = 0.53`，CPI ≈ 1.53。这个数字是**估算**，不是实测；教材同时给出它自己那版 `ncopy` 在 PIPE 上的 CPE 约 1.1，两者不是同一个程序，不能混着引用。

<details markdown="1">
<summary>English</summary>

PIPE inserts pipeline registers between five stages (fetch F, decode D, execute E, memory M, write back W), so five instructions occupy five stages at once. The textbook payoff appears immediately: throughput is roughly 1 / slowest stage. But all three "instructions affect each other" paths become visible.

### 5.1 Data hazards and forwarding

```
mrmovq (%rdi), %r10     # the value only exists after the M stage
addq   %r10, %rax       # needed in the E stage
```

The value exists only at the end of M, while the consumer enters E the very next cycle. There are two answers:

| Case | Fix | Cost |
| --- | --- | --- |
| the producer computes its result in E (arithmetic, `irmovq`) | **forwarding**: wire `e_valE`/`M_valE` straight into the ALU inputs | free (just multiplexers) |
| the producer is `mrmovq` (value available only in M) — a **load-use hazard** | **stall**: hold D and F for one cycle and inject a bubble into E | 1 cycle |

Forwarding priority is hard-wired: `e_valE` (newest) > `M_valE` > the value read from the register file, and it must also check that the destination is not `0xF` and really matches a source register. The HCL fragment in section 4.5.5 is exactly that priority chain — get the order wrong and you forward a stale value.

### 5.2 Control hazards and PC prediction

Fetch must know the next PC, but a branch outcome is known only in E. PIPE **predicts**: `jXX` is predicted taken, while `ret` cannot be predicted at all.

| Case | Handling | Bubbles |
| --- | --- | --- |
| ordinary sequential instruction | predict `valP` | 0 |
| `jXX` | predict taken (`valC`), verify in E | 0 if right, 2 if wrong |
| `ret` | target is written to the PC only in W | 3 |

On a misprediction the two instructions already in D and E are wrong, so control logic replaces them with bubbles and corrects the PC. `ret` is worse: the return address is popped in W, so the instructions in F, D and E are all void, costing three bubbles. This is the general "predict, then repair" pattern: **cost = probability of being wrong × depth of the flush**.

### 5.3 Exceptions and pipeline control

Y86-64's only exception behavior is "set the status code and stop", so the pipeline need only guarantee one thing: **exceptions take effect in program order**. If an instruction in E discovers `INS` while later instructions are already in flight, the correct behavior is "everything before it completes, nothing after it may change state". PIPE implements this by recording the earliest status code and suppressing later write backs — the same idea as precise exceptions in real processors (chapter 8).

Pipeline control ultimately reduces to one table: combine "source/destination register match, `mrmovq` in E, mispredicted branch, `ret` in flight, exception" and decide, for each stage, whether to **advance**, **stall**, or **insert a bubble**. Section 4.5.8's "Pipeline control" is that table, and section 4.6 lists it among the "unfinished business" that real processors handle with more machinery.

### 5.4 Performance

With `I` instructions and an average of `p` bubbles per instruction, `C = (1 + p) × I` and `CPI = 1 + p`. Section 4.5.9 estimates: 20% of instructions are branches with a 40% misprediction rate (2 bubbles each), 25% are load-use hazards, and 4% are `ret`, giving `p ≈ 0.2×0.4×2 + 0.25 + 0.04×3 = 0.53`, so CPI ≈ 1.53. That figure is an **estimate**, not a measurement; the textbook separately reports a CPE near 1.1 for its own `ncopy` on PIPE. The two refer to different programs and must not be quoted interchangeably.

</details>

## 与 LAB

Architecture Lab 三个部分环环相扣：先在 `sim/misc` 写 Y86-64 程序，再在 `sim/seq` 给 SEQ 加指令，最后在 `sim/pipe` 里同时改程序与 HCL 去压 CPE。

| 部分 | 入口 | 关键约束 | 常见坑 |
| --- | --- | --- | --- |
| Part A（30 分） | [archlab.pdf](https://csapp.cs.cmu.edu/3e/archlab.pdf) 第 4 节 · `sim/misc` | 写 `sum.ys`（迭代求和链表）、`rsum.ys`（递归版）、`copy.ys`（块复制）；三者的结果都要在 `%rax` 里得到 `0xcba`；必须遵守 x86-64 的调用约定，包括保存被调用者保存寄存器 | 忘了 `ret` 前恢复 `%rbx`/`%r12`；`rsum` 的递归深度导致栈溢出；`copy.ys` 写到 `dest` 之外（评分会检查内存未被破坏）；用 `YAS` 汇编 + `YIS` 模拟，不要手算编码 |
| Part B（60 分） | 同文件第 5 节 · `sim/seq` | 给 SEQ 加 `iaddq V, rB`（教材习题里的指令）：改 `seq-full.hcl` 的取指/译码/执行/写回四处，并写清"这条指令要做哪些计算" | 只改执行阶段忘了写回；`iaddq` 的立即数在 `valC` 里，译码阶段要特殊处理 `rA = 0xF`；`y86-code` 回归测试必须全过（不能只在 `ptest` 里过） |
| Part C（100 分） | 同文件第 6 节 · `sim/pipe` | 同时改 `ncopy.ys` 与 `pipe-full.hcl`，用 `benchmark.pl` 测 1–64 元素的平均 CPE；基线 897 周期 / 63 元素 = **14.24 CPE**，平均 **15.18**；平均 CPE < 7.50 才拿满分（官方最佳 7.48）；`ncopy` 汇编后不得超过 1000 字节（`check-len.pl`） | 为了让 CPE 好看而写死数组长度（评分用任意长度）；只改 HCL 不加 `iaddq` 会卡在数据冒险上；忘了 `correctness.pl` 只验正确性、`benchmark.pl` 只测性能；循环展开过度导致 `ncopy.ys` 超过 1000 字节 |

<details markdown="1">
<summary>English</summary>

The three parts of the Architecture Lab build on each other: first write Y86-64 programs in `sim/misc`, then extend SEQ with a new instruction in `sim/seq`, and finally optimize both program and HCL in `sim/pipe` to push CPE down.

| Part | Entry | Key constraints | Common pitfalls |
| --- | --- | --- | --- |
| Part A (30 pts) | [archlab.pdf](https://csapp.cs.cmu.edu/3e/archlab.pdf) §4 · `sim/misc` | write `sum.ys` (iterative list sum), `rsum.ys` (recursive), `copy.ys` (block copy); all three must return `0xcba` in `%rax`; follow the x86-64 calling convention, including callee-saved registers | forgetting to restore `%rbx`/`%r12` before `ret`; recursion in `rsum` overflowing the stack; `copy.ys` writing past `dest` (grading checks memory is intact); use `YAS` + `YIS` instead of hand-encoding |
| Part B (60 pts) | §5 · `sim/seq` | add `iaddq V, rB` to SEQ (the textbook's homework instruction): touch fetch/decode/execute/write back in `seq-full.hcl` and explain the computations | changing only execute and forgetting write back; `iaddq`'s immediate lives in `valC`, and decode must special-case `rA = 0xF`; the `y86-code` regression suite must pass too, not just `ptest` |
| Part C (100 pts) | §6 · `sim/pipe` | modify both `ncopy.ys` and `pipe-full.hcl`, measure average CPE over 1–64 elements with `benchmark.pl`; the baseline is 897 cycles for 63 elements = **14.24 CPE**, averaging **15.18**; an average CPE below 7.50 earns full marks (the official best is 7.48); `ncopy` must assemble to at most 1000 bytes (`check-len.pl`) | hard-wiring the array length to make CPE look good (grading uses arbitrary lengths); changing only the HCL and stalling on data hazards; forgetting that `correctness.pl` only checks correctness while `benchmark.pl` only measures speed; unrolling so aggressively that `ncopy.ys` exceeds 1000 bytes |

</details>

## 参考

- 教材：第 4 章 Processor Architecture（4.1 Y86-64 指令集、4.2 逻辑设计与 HCL、4.3 顺序实现 SEQ、4.4 流水线的一般原理、4.5 流水线实现 PIPE、4.6 小结与 Y86-64 模拟器）
- 官方材料：[`simguide.pdf`](https://csapp.cs.cmu.edu/3e/simguide.pdf)（YAS/YIS/HCL2C 与模拟器使用）、[`sim.tar`](https://csapp.cs.cmu.edu/3e/sim.tar)（SEQ/PIPE 全部 HCL 与 HCL2C 工具）、[`archlab.pdf`](https://csapp.cs.cmu.edu/3e/archlab.pdf) + [`archlab-handout.tar`](https://csapp.cs.cmu.edu/3e/archlab-handout.tar)
- Web Asides：[`arch:vlog`](https://csapp.cs.cmu.edu/3e/waside/waside-verilog.pdf)（流水线 Y86-64 的 Verilog 实现，可与 HCL 版对读）、[`arch:hcl`](https://csapp.cs.cmu.edu/3e/waside/waside-hcl.pdf)（SEQ/SEQ+/PIPE 的完整 HCL 清单）
- 课程材料：[15-213 Fall 2015 schedule](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/schedule.html) —— 该学期 27 讲中没有第 4 章的讲次，本章内容只出现在课后阅读与 Architecture Lab 中
- 相关章节：第 3 章（指令与条件码的机器级含义）、第 5 章（CPE 与关键路径：流水线性能分析的上层视角）、第 6 章（真实处理器里的缓存与访存延迟）
