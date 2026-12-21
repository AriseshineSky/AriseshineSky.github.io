---
title: "CRuby 是怎么跑起来的：Prism → ISeq → YARV 一栈一帧的 VM"
date: 2026-12-03 13:20:00 -0600
categories: [ruby, internals]
tags: [ruby, cruby, source-code, vm, iseq, prism, bytecode]
description: >-
  沿着一条 Ruby 表达式走完 CRuby 的四个阶段：Prism 解析、pm_compile_node 生成 ISeq、
  YARV 计算 goto 分发、一栈一帧的调用栈。附真实反汇编输出、ISeq#to_a 的结构解读，
  以及线程 11912 帧 / Fiber 1487 帧的实测（对应 128K / 16K 个 VALUE 槽）。
---

> 对照版本：**CRuby 4.0.3**（`+PRISM`），源码钉在 [`ruby/ruby@v4.0.3`](https://github.com/ruby/ruby/tree/v4.0.3)。
> 术语地图：[CRuby 内部术语地图](/posts/cruby-internals-glossary/)。
> 三篇之一：[八个关键机制](/posts/cruby-eight-mechanisms/) / **本篇** / [类是怎么构建的](/posts/cruby-class-building/)。

## 零、四个阶段

```
源码 ──Prism──▶ AST ──pm_compile_node──▶ ISeq ──vm_exec_core──▶ 执行
       解析              编译               字节码+元数据          一栈一帧
```

这四段各自回答一个问题：**语法对不对**（解析）、**怎么变成指令**（编译）、**指令是什么**（ISeq）、
**怎么跑**（VM）。理解了这四段，`Method#source_location`、`RubyVM::InstructionSequence`、
`--dump=insns`、`TracePoint` 这些工具就从"玄学"变成了"某个阶段的可视化"。

## 一、Prism：4.0 的默认前端

4.0 的 `RUBY_DESCRIPTION` 里带 `+PRISM`，意思是解析器已经是 Prism（C 写的、可独立使用的 Ruby 解析器）。
它是纯 C 的，只负责"源码 → AST"，不生成字节码：

```console
$ ruby -rprism -e 'r = Prism.parse("def f(n) = n*2")
  p r.class, r.value.class, r.value.statements.body.first.class, r.value.statements.body.first.name'
Prism::ParseResult
Prism::ProgramNode
Prism::DefNode
:f
```

`Prism::ParseResult` 里有 AST（`.value`）、错误列表、注释、魔法注释等。这条接口对工具链很有用：
语法高亮、格式化（rubyfmt）、静态分析都可以直接用它，不用启动整个 VM。

想对比旧前端：`ruby --parser=parse.y`。两个前端产出的 AST 不同（Prism 用 `pm_node_t`，parse.y 用
`NODE *`），所以编译入口也分两条。

## 二、编译：AST → 指令序列

Prism 这条路的编译入口是 `prism_compile.c:567` 的 `pm_compile_node()`：一个大 `switch`，按节点类型
生成指令。`iseq.c:1095` 的 `pm_iseq_new_with_opt()` 负责把"一个作用域"包成 ISeq 对象（顶层、
方法、block、eval 各有入口）。

parse.y 那条路的对应函数是 `compile.c:864` 的 `rb_iseq_compile_node()`。

编译期确定的东西（后面会一直用到）：

| 编译期决定 | 存在哪 | 运行时还用吗 |
| --- | --- | --- |
| 局部变量表（名字 → 槽号） | ISeq 的 `local_table` | 用（`getlocal` 的操作数就是槽号） |
| 栈深上限 `stack_max` | ISeq 元数据 | 用（进帧时检查，不够就扩栈） |
| 指令序列 + 操作数 | `iseq_encoded` | 用 |
| 行号表、事件标记 | 附加表 | 用（backtrace、TracePoint） |
| 内联缓存槽 | 指令的操作数里的 `calldata` | 用 |

## 三、ISeq：不只是一个字节数组

```console
$ ruby -e 'def demo(n) = n * 2
  a = RubyVM::InstructionSequence.of(method(:demo)).to_a
  p a[0]; p a[4].slice(:arg_size, :local_size, :stack_max); p a[13].size'
"YARVInstructionSequence/SimpleDataFormat"
{arg_size: 1, local_size: 1, stack_max: 2}
7
```

`to_a` 是 ISeq 的"可序列化视图"（`iseq.c` 里的 `iseq_to_a`），数组下标固定：`[4]` 是 misc（元数据）、
`[13]` 是指令数组。三个元数据值得解释：

- `arg_size: 1`：接受 1 个参数（不含 block）。
- `local_size: 1`：帧里需要 1 个局部变量槽。
- `stack_max: 2`：**执行这段代码最多需要 2 个栈槽**——编译期算出来的精确值，进帧时按它分配。

这就是"一栈一帧"里"一帧多大"的答案：不是固定大小，而是**调用者的栈顶 + 被调用者的 stack_max**。

### 3.1 物理位置：ISeq 分三层，而且都不在同一个地方

`to_a` 是逻辑视图。物理上，一个方法的方法体分散在三块互不相邻的内存里：

| 层 | 结构 | 谁分配 | 落在哪 | 谁回收 |
| --- | --- | --- | --- | --- |
| 对象头 | `struct rb_iseq_struct`：`flags`/`wrapper`/`body`/16 B union，正好 **5 个 word = 40 B**（`vm_core.h:572`） | `iseq_imemo_alloc()`（`iseq.h:176`） | **Ruby 堆页里的一个 40 B slot**（T_IMEMO，64 KB 一页） | GC；`gc_is_moveable_obj` 的 `case T_IMEMO` 说明它可被 compaction 移动（`gc/default/default.c:6907`） |
| 元数据 | `struct rb_iseq_constant_body`：`type`、`iseq_size`、`iseq_encoded`、`param`、`local_table`、`catch_table`、`insns_info`…（`vm_core.h:405`） | `ZALLOC`（`iseq.c:543`） | **Ruby 的 malloc**（`[heap]` 或 mmap），计入 `malloc_increase_bytes` | `rb_iseq_free` → `xfree` |
| 指令数组 | `VALUE *iseq_encoded`（`vm_core.h:409`） | `ALLOC_N(VALUE, code_index)`（`compile.c:2668`），编译收尾时填进 body（`compile.c:2916`） | 同上（另一块 malloc） | 同上 |
| 辅助表 | `mark_bits`（`vm_core.h:537`）、`call_data`、`opt_table`、`local_table`（ID 数组）、`catch_table`、IC 槽 | `ZALLOC_N`/`ALLOC_N` | 同上 | 同上 |
| 指令元表 | `rb_insn_data` / `insn_name` | 编译期 | **libruby 的 .rodata** | 永不 |

实测（`cruby-notes/lab/iseq_layout.rb`；下面是本机 ruby 3.3.8 的输出，4.0.3 的字段偏移一致、地址当然不同）：

```console
wrapper  0x00007f036b6408c8  rw-p anon            ← RubyVM::InstructionSequence 的 T_DATA 包装
iseq     0x00007f036b640d00  rw-p anon            ← 页首 0x7f036b640000 + 0xd00
body     0x000055a8ca13cc70  rw-p data [heap]     ← Ruby xmalloc
encoded  0x000055a8ca13a8b0  rw-p data [heap]     ← Ruby xmalloc
iseq_size = 7 个 word = 56 B；memsize_of(wrapper) = 544 B
```

**`iseq_size` 数的是 word，不是字节。** 一条指令 = 1 个 word 的操作码位 + N 个操作数 word，N 由
`insns.def` 的声明决定（`getlocal (lindex_t idx, rb_num_t level)` 在 `insns.def:77`、
`putobject (VALUE val)` 在 `insns.def:351`、`opt_mult (CALL_DATA cd)` 在 `insns.def:1329`）。
`demo(n) = n * 2` 的 7 个 word 解出来是：

```console
[0] 0x7f036bb1d085  指令标签（code）    ← getlocal_WC_0 的 handler 地址
[1] 0x3             VALUE 1            ← lindex 1（n 的槽号）
[2] 0x7f036bb1d9d5  指令标签            ← putobject
[3] 0x5             VALUE 2            ← 字面量 2
[4] 0x7f036bb1fd48  指令标签            ← opt_mult
[5] 0x55a8ca13a9a0  指针 → [heap]       ← CALL_DATA（内联缓存）
[6] 0x7f036bb1d468  指令标签            ← leave
```

**第 0 个 word 不是 opcode 编号，而是 handler 的代码地址。** 这就是第五节要讲的 direct threading：
`vm_exec.h:89` 的 `goto *(void const *)GET_CURRENT_INSN()`，而 `GET_CURRENT_INSN()` 就是
`(*GET_PC())`（`vm_insnhelper.h:97`）。所以**内存里的 Ruby 字节码不是可移植的字节序列**——它是
"宿主代码地址 + VALUE"的数组，换进程、换机器、换编译选项都不一样。能跨进程搬的只有
`to_binary`（`rb_iseq_ibf_dump`）那套序列化格式，以及 `--dump=insns` 的文本。

**GC 怎么扫它**：`iseq_encoded` 是 VALUE 数组，但它不在 Ruby 堆里，所以 GC 必须显式扫。
`rb_iseq_mark_and_move()`（`iseq.c:364`）用 `body->mark_bits` 这张**按 word 的位图**
（编译期在 `compile.c:2755` 用 `ISEQ_MBITS_SET` 给每个对象操作数置位），只把确认为引用的格子
当真引用（`iseq_scan_bits()`，`iseq.c:241`）。compaction 时同一个函数把里面的引用改到新地址，
并同步 `ISEQ_ORIGINAL_ISEQ`。两个推论：

- `ID`/`lindex`/`num` 操作数不会被误当成 VALUE；
- **不要缓存 `rb_iseq_t *` 或 `iseq_encoded` 的裸指针**——除非 `GC.disable` 或明确 pin，
  compaction 之后它们就是悬垂的。

**一个方法占多少**：`rb_iseq_memsize()`（`iseq.c:485`）逐项相加——`sizeof(body)` + `iseq_size × 8`
+ `insns_info` + `local_table_size × sizeof(ID)` + `mark_bits` + `catch_table` + `opt_table` + keyword + IC 槽。
上面那个 7 word 的小方法实测 544 B，其中编码数组只占 56 B；`ObjectSpace.memsize_of(iseqw)` 走的
就是这条路径（`iseqw_memsize`，`iseq.c:1572`）。

**4.0 的一个细节**：`iseq_imemo_alloc()` 在 4.x 用 `SHAREABLE_IMEMO_NEW`（`iseq.h:178`），也就是
ISeq 对象本身是 **shareable** 的（跨 Ractor 共享），但 `gc_is_moveable_obj` 里 `T_IMEMO` 仍返回
可移动（`gc/default/default.c:6935`）——"别缓存裸指针"的告诫在 4.x 照样成立。

## 四、指令：特化、内联操作数、事件标记

```console
$ ruby -e 'puts RubyVM::InstructionSequence.compile("1 + 2").disasm'
== disasm: #<ISeq:<compiled>@<compiled>:1 (1,0)-(1,5)>
0000 putobject_INT2FIX_1_                                             (   1)[Li]
0001 putobject                              2
0003 opt_plus                               <calldata!mid:+, argc:1, ARGS_SIMPLE>[CcCr]
0005 leave
```

四个细节：

1. **`putobject_INT2FIX_1_` 是特化指令**：把 `1` 内联进指令名（省掉操作数），语义等价于
   `putobject 1`。这类"操作数统一/指令统一"是编译选项 `operands_unification` 的效果。
2. **`opt_plus` 是 `+` 的特化**：先走整数快速路径（不查方法表），失败再走通用 `send`。
   注意 `1 + 2` **没有**被常量折叠成 `3`——特化 ≠ 折叠。
3. **`calldata`** 里带 `mid`（方法名 ID）、`argc`、标志位（`ARGS_SIMPLE` 表示没有 splat/kw/block 的
   简单调用），以及内联缓存的槽位。方法查找的"第二次更快"就发生在这里。
4. **`[Li]` / `[CcCr]` 是 trace 事件标记**：`Li` = line、`Cc` = c_call、`Cr` = c_return。
   完整表在 `iseq.c:2747`：`Li Cl En Ca Re Cc Cr Bc Br Rs Cli Cbr`。这些标记让 TracePoint 能在正确的
   指令上触发——也让"开 trace 就慢"变成可解释的（每条带标记的指令都要检查一次事件）。

## 五、VM：计算 goto + 一栈一帧

主循环在 `vm_exec.c:45` 的 `vm_exec_core()`。它的结构是经典的**直接线程化（direct threading）**：
把每条指令的地址放进一个数组，取地址、跳过去，指令末尾再取下一个地址——比 `switch` 少一次跳转预测失败，
但代价是"指令处理函数必须是全静态的、可复制的"（这也解释了为什么 YJIT 能复用这套指令表）。

进一个方法时发生的事，浓缩在 `vm_insnhelper.c:372` 的 `vm_push_frame()` 里：

1. 检查 `vm_stack` 剩余空间够不够 `stack_max`，不够就申请更大的栈（并复制）。
2. 把 `cfp`（`rb_control_frame_t`，`vm_core.h:911`）推到下一个槽位，填 `pc`/`sp`/`ep`/`iseq`。
3. 设置 `sp = ep + local_size`，局部变量槽就已经"存在"了（未赋值的是 `nil`）。

于是"调用栈"在内存里就是两段：**一个连续的 `VALUE *vm_stack`**（`vm_core.h:1035`）+ 一串指向它的 cfp。
没有 malloc、没有链表——这就是 CRuby 能扛住深递归的原因。

### 5.1 栈有多大：常量说 8 倍，实测也是 8 倍

```c
#define RUBY_VM_THREAD_VM_STACK_SIZE  ( 128 * 1024 * sizeof(VALUE))  /* vm_core.h:844 */
#define RUBY_VM_FIBER_VM_STACK_SIZE   (  16 * 1024 * sizeof(VALUE))  /* vm_core.h:849 */
```

```console
$ ruby -e '$t=0; def dt = ($t+=1; dt); begin; dt; rescue SystemStackError; puts $t; end'
11912
$ ruby -e 'f = Fiber.new { $d=0; def dd = ($d+=1; dd); begin; dd; rescue SystemStackError; puts $d; end }; f.resume'
1487
```

11912 / 1487 ≈ 8.0。**这条实测把"Fiber 里容易爆栈"从经验变成了算式**：默认栈是线程的 1/8，
所以要递归很深时用 `Fiber.new(stack_size: 4 * 1024 * 1024)` 显式指定。

## 六、自己动手看每一步

```bash
# 1) 看指令（不运行）
ruby --dump=insns -e 'a = [1,2].map { |x| x * 2 }'

# 2) 从 ISeq 对象反查
ruby -e 'iseq = RubyVM::InstructionSequence.compile("1+2"); puts iseq.disasm, iseq.to_a[4]'

# 3) 看 block 被编译成独立的 ISeq
ruby -e 'puts RubyVM::InstructionSequence.of([1].method(:map)).nil?'   # true：C 方法没有 ISeq

# 4) 看方法的真实位置
ruby -e 'def f; end; p method(:f).source_location'

# 5) 看 ISeq 在内存里的三层（Fiddle 读结构体 + /proc/self/maps 判定映射）
ruby cruby-notes/lab/iseq_layout.rb
```

`--dump=insns` 的输出里，block 会被单独列一个 ISeq（`block in <main>`），因为 block 是**独立的作用域**，
有自己的局部变量表（`[1] x@0<AmbiguousArg>`——`AmbiguousArg` 表示它既可能是 block 参数也可能是
块内新变量，靠运行时首次赋值确定）。

## 结论速记

- 四段：Prism 解析 → `pm_compile_node` 生成 ISeq → `vm_exec_core` 分发 → 一栈一帧执行。
- Prism 是 4.0 的默认前端（`+PRISM`），`--parser=parse.y` 仍可回到旧路（编译入口 `compile.c:864`）。
- ISeq 的 `to_a` 是可序列化视图：`[4]` 元数据（`arg_size`/`local_size`/`stack_max`）、`[13]` 指令。
- 指令里有三种"编译期决定"：特化（`putobject_INT2FIX_1_`、`opt_plus`）、内联操作数、trace 事件标记
  （`[Li]`/`[CcCr]`，表在 `iseq.c:2747`）。
- `stack_max` 是编译期算出的精确栈需求；进帧时检查并可能扩栈（`vm_push_frame`）。
- ISeq 物理上分三层：40 B 的 imemo 槽（Ruby 堆页）＋ `constant body`（malloc）＋ `iseq_encoded`（malloc）；
  `iseq_size` 数 word，一条指令 = handler 地址 + N 个操作数，默认构建里**不存 opcode 编号**。
- 线程栈 128K slots、Fiber 16K slots，实测递归深度 11912 vs 1487，正好 8 倍。
- 方法调用点带内联缓存；`opt_*` 走快速路径，失败回退通用 `send`。

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@v4.0.3`](https://github.com/ruby/ruby/tree/v4.0.3)（CRuby 4.0.3（commit `85ddef263a`））。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `prism_compile.c` | L567 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/prism_compile.c#L567) |
| `iseq.c` | L241 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/iseq.c#L241) |
| `iseq.c` | L364 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/iseq.c#L364) |
| `iseq.c` | L485 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/iseq.c#L485) |
| `iseq.c` | L543 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/iseq.c#L543) |
| `iseq.c` | L1095 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/iseq.c#L1095) |
| `iseq.c` | L1572 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/iseq.c#L1572) |
| `iseq.c` | L2747 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/iseq.c#L2747) |
| `compile.c` | L864 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/compile.c#L864) |
| `compile.c` | L2668 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/compile.c#L2668) |
| `compile.c` | L2755 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/compile.c#L2755) |
| `compile.c` | L2916 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/compile.c#L2916) |
| `vm_core.h` | L405 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/vm_core.h#L405) |
| `vm_core.h` | L409 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/vm_core.h#L409) |
| `vm_core.h` | L537 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/vm_core.h#L537) |
| `vm_core.h` | L572 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/vm_core.h#L572) |
| `vm_core.h` | L911 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/vm_core.h#L911) |
| `vm_core.h` | L1035 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/vm_core.h#L1035) |
| `iseq.h` | L176 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/iseq.h#L176) |
| `iseq.h` | L178 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/iseq.h#L178) |
| `gc/default/default.c` | L6907 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/gc/default/default.c#L6907) |
| `gc/default/default.c` | L6935 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/gc/default/default.c#L6935) |
| `vm_exec.h` | L89 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/vm_exec.h#L89) |
| `vm_insnhelper.h` | L97 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/vm_insnhelper.h#L97) |
| `vm_exec.c` | L45 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/vm_exec.c#L45) |
| `vm_insnhelper.c` | L372 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/vm_insnhelper.c#L372) |

<!-- source-index:end -->
