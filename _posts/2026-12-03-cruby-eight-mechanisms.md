---
title: "CRuby 的 8 个关键机制：从 RBasic 到 YJIT"
date: 2026-12-03 14:00:00 -0600
categories: [ruby, internals]
tags: [ruby, cruby, source-code, object-model, iseq, yjit, concurrency]
description: >-
  CRuby 的运行时可以拆成八个机制：值表示、ISeq、调用栈、方法查找、GC、并发、
  内建库与 C 扩展、JIT。每个机制给出源码入口、一行能跑的探针、以及它如何影响你写的
  Ruby 代码；后半段把八个机制串成"一行 Ruby 代码穿过运行时"的顺序。
---

> 对照版本：**CRuby 4.0.3**（`ruby 4.0.3 (2026-04-21 revision 85ddef263a) +PRISM`），
> 源码钉在 [`ruby/ruby@v4.0.3`](https://github.com/ruby/ruby/tree/v4.0.3)。本文所有探针都原样跑过。
>
> 这是"CRuby 运行时"三篇的第一篇（总览）。后续：[它怎么跑起来](/posts/cruby-runtime-pipeline/)、
> [类是怎么构建的](/posts/cruby-class-building/)。专栏导航：[Ruby 源码研究](/learning/ruby/)。

## 零、为什么先看总览

读 CRuby 源码最常见的失败方式是**从一个点扎进去**：只看 GC，会觉得"一切都在标记"；只看 iseq，
会觉得"一切都是字节码"。实际上这八个机制彼此咬合，谁离开谁都解释不通：

- 为什么 `1.object_id == 3`？→ 值表示
- 为什么 Fiber 的递归深度只有线程的 1/8？→ 调用栈 + 常量
- 为什么 `include` 之后 `ancestors` 里多了一项、但 `superclass` 没变？→ 类布局（iclass）
- 为什么 `n * 2` 会变成 `opt_mult`，第二次调用还更快？→ 方法查找 + 内联缓存
- 为什么 `--yjit` 能让它再快一截？→ JIT

下面每个机制给三样东西：**源码入口、一行探针、它对你的代码意味着什么**。

## 一、值表示：一切皆 `VALUE`，但不是一切都上堆

Ruby 的"对象"在 C 层是一个机器字 `VALUE`（`uintptr_t`）。每个堆对象开头都有 `RBasic`：

```c
struct RBasic {
    VALUE flags;          /* include/ruby/internal/core/rbasic.h:81 */
    const VALUE klass;    /* include/ruby/internal/core/rbasic.h:92 */
};
```

`flags` 里塞了 GC 标记位、冻结位、内嵌字符串标志、对象类型等；`klass` 是它的类。**所有**对象类型
（`RString`、`RArray`、`RClass`……）都以 `RBasic` 开头，所以"这是什么类型"可以靠 `flags` 一眼看出。

但小整数和短浮点根本不在堆上——它们的值直接编码在指针里：

```console
$ ruby -e 'p 1.object_id, 1.0.object_id, :a.object_id'
3
-36028797018963966
10010892
```

- `1.object_id == 3`：Fixnum 是 `(n << 1) | 1`，所以 `1` → 3。
- `1.0.object_id` 是大负数：Flonum 把 double 的一部分比特挪进指针（rotated）。
- `:a` 是 static symbol：不可变符号也不上堆。

这条设计对你写的代码有两个直接后果：小整数运算零分配；`object_id` **不能**当唯一 ID 用于持久化
（同一个值永远同一个 ID，不同进程的 ID 也不同）。

## 二、ISeq：编译产物是一个对象，不是文件

Ruby 源码先被解析、再编译成 **ISeq**（Instruction Sequence，YARV 字节码 + 元数据）。它在运行时
是真实的 Ruby 对象，可以直接拿出来看：

```console
$ ruby -e 'def demo(n) = n * 2
  puts RubyVM::InstructionSequence.of(method(:demo)).disasm'
== disasm: #<ISeq:demo@-e:1 (1,0)-(1,19)>
local table (size: 1, argc: 1 [opts: 0, rest: -1, post: 0, block: -1, kw: -1@-1, kwrest: -1])
[ 1] n@0<Arg>
0000 getlocal_WC_0                          n@0                       (   1)[Ca]
0002 putobject                              2
0004 opt_mult                               <calldata!mid:*, argc:1, ARGS_SIMPLE>[CcCr]
0006 leave                                  [Re]
```

四个要点：

1. **局部变量表**（`local table`）在编译期就定好了：`n` 是参数，占 0 号槽。
2. `getlocal_WC_0` 是"从当前帧的 0 号槽取局部变量"，`WC` = without catch table，数字是内联的操作数
   编码（省一次内存访问）。
3. `opt_mult` 是 `*` 的**特化指令**：编译时就知道这是整数乘法，先走快速路径，失败才回退到普通方法调用。
4. 方括号里是**trace 事件标记**，不是缓存：`[Li]` = line、`[Ca]` = call、`[Re]` = return、
   `[CcCr]` = c_call / c_return。也就是说 `opt_mult` 这条指令在执行时可能给 TracePoint 发事件——
   这解释了"开了 trace 之后程序慢十倍"：每条带标记的指令都要多走一次事件检查。表在
   `iseq.c:2747` 的 `rb_iseq_disasm_insn()` 里，24 行代码把 12 个标记全列了出来。

反汇编入口是 `iseq.c:2971` 的 `rb_iseq_disasm()`，文本化的核心在 `iseq.c:2823` 的
`rb_iseq_disasm_recursive()`。

## 三、调用栈：一个线程一个 VM 栈，"一帧一段"

CRuby 的栈和 C 栈是两回事。每个线程（`rb_execution_context_t`）有一个**value stack**：

```c
VALUE *vm_stack;                 /* vm_core.h:1035：must free, must mark */
```

帧（`rb_control_frame_t`，`vm_core.h:911`）只记录 `pc`（指令指针）、`sp`（栈顶）、`ep`（环境指针）
和 `iseq`。**进一个 Ruby 方法 = 在 value stack 上推一段空间 + 压一个 cfp**，这就是"一栈一帧"。

栈的大小写死在常量里，而且线程和 Fiber 差 8 倍：

```c
#define RUBY_VM_THREAD_VM_STACK_SIZE  ( 128 * 1024 * sizeof(VALUE))  /* vm_core.h:844 */
#define RUBY_VM_FIBER_VM_STACK_SIZE   (  16 * 1024 * sizeof(VALUE))  /* vm_core.h:849 */
```

实测能撑多少层（无限递归到 `SystemStackError`）：

```console
$ ruby -e '$t=0; def dt = ($t+=1; dt); begin; dt; rescue SystemStackError; puts $t; end'
11912
$ ruby -e 'f = Fiber.new { $d=0; def dd = ($d+=1; dd); begin; dd; rescue SystemStackError; puts $d; end }; f.resume'
1487
```

11912 : 1487 ≈ 8 : 1，正好对上 `128 * 1024` 与 `16 * 1024`。**这也解释了为什么 Fiber 里递归更容易爆栈**
——不是你写错了，是默认栈小了 8 倍（`Fiber.new` 的 `stack_size:` 参数可以改）。

## 四、方法查找：cme + 内联缓存

一次 `obj.foo` 在 CRuby 里要回答两个问题：**去哪找方法**、**找到之后怎么记住**。

- 找：从 `klass` 出发沿 `superclass`/iclass 链线性搜索，命中后返回一个 **cme**（callable method entry，
  `method.h:63`）。cme 里存着 `def` 指针 + 定义的类 + 可见性 + 是否接受关键字参数。
- 记：调用点（字节码里的 `calldata`）带一组缓存槽。下次调用先比"类 + method entry 序列号"，
  命中就直接跳——这就是 `opt_send` 系列指令和 `[CcCr]` 注解。

为什么这很重要：**它解释了所有"方法查找"相关的性能问题**。`method_missing`、`define_method`、
`respond_to?` 频繁变化、`Object` 上加方法，都会让调用点的缓存失效（cache miss → 重新查找）。
Redis / Rails 里那些"每次都 `send` 一下"的代码慢，往往不是 `send` 本身，而是它绕过了缓存。

## 五、GC：三色标记 + 写屏障（细节在 GC 专栏）

CRuby 4.0 的 GC 是**三色增量标记 + 分代**，实现在 `gc/default/default.c`（4.0 起 GC 被拆成可替换的
"GC 模块"，`gc/` 目录下有独立 README）。

这个机制对普通代码只有一个实践含义：**写屏障**。当你把一个对象写进另一个对象的引用时，需要通知 GC
"老对象指向了年轻对象"（否则分代 GC 会漏掉）。C 扩展作者必须用 `RB_OBJ_WRITE` 而不是裸指针赋值，
这是最常见的 C 扩展 GC bug。

GC 的细节（标记、清扫、压缩、`GC.stat` 逐字段）在[CRuby GC 专栏](/posts/cruby-gc-internals/)里，这里不重复。

## 六、并发：GVL + Fiber + Ractor + M:N

CRuby 的并发有四层，常常被混为一谈：

| 层次 | 是什么 | 并行？ |
| --- | --- | --- |
| GVL | 一把全局解释器锁，保证同一时刻只有一个线程跑 Ruby 代码 | 否（IO 会释放） |
| Thread | OS 线程 + GVL | 计算不并行，IO 可以重叠 |
| Fiber | 用户态协程，自带栈（见上） | 单线程协作 |
| Ractor | 独立解释器状态 + 独立 GVL，对象默认不可共享 | **是**（真并行） |

4.0 起还有 M:N 线程调度（`RUBY_MN_THREADS`），把大量 Ruby 线程映射到较少的 OS 线程上——它是
"线程模型"的优化，不改变 GVL 的语义。

探针：

```console
$ ruby -e 'p defined?(Ractor), Fiber.new { Fiber.yield 1 }.resume'
"constant"
1
```

对你的代码意味着：**`Thread.new` 不会让 CPU 计算变快**（除非用 Ractor 或多进程）；
Fiber 只解决"等待时的切换成本"，不解决并行。

## 七、内建库与 C 扩展：`Init_*` 的调用顺序

启动时 CRuby 先建好最基本的对象（`Object`、`Module`、`Class`、`BasicObject`），然后按固定顺序调用每个
内建库的 `Init_xxx` 函数，注册类和方法。入口是 `inits.c:21` 的 `rb_call_inits()`。

C 扩展走的是同一条路：`require "foo.so"` → `dlopen` → 调 `Init_foo` → 在你的代码里
`rb_define_class` / `rb_define_method`。所以"C 扩展"在运行时看，就是"往已有的类上挂方法和常量"——
和三篇之后要讲的 Ruby 层 `class Foo` 完全同一套数据结构（`class.c:1593` 的 `rb_define_class()`）。

## 八、JIT：YJIT（Rust）与 RJIT

CRuby 4.0 自带两个 JIT：

- **YJIT**：用 Rust 写的、跑在方法级别的 baseline JIT，把热点 ISeq 编译成机器码，默认关闭。
- **RJIT**：纯 Ruby 写的 JIT（`--rjit`），主要用于研究/实验。

```console
$ ruby -e 'p RubyVM::YJIT.enabled?'
false
$ ruby --yjit -e 'p RubyVM::YJIT.enabled?'
true
```

开关的判断入口在 `yjit/src/yjit.rs:36` 的 `yjit_enabled_p()`。YJIT 的收益集中在"长时间运行 + 大量方法调用"
（Rails、Sidekiq 这类），对短脚本几乎无感——因为它要花时间编译，而脚本已经结束了。

## 九、八个机制串起来：一行代码穿过运行时

```ruby
1 + 2
```

1. **解析**：Prism 生成 AST（4.0 的默认前端）。
2. **编译**：`pm_compile_node`（`prism_compile.c:567`）生成 ISeq。`1 + 2` 不会被折叠成 `3`，
   而是编译成 `putobject_INT2FIX_1_` + `putobject 2` + `opt_plus`——**特化指令**（三个字节的
   内联操作数编码）代替了通用 `putobject`，但语义上仍然是一次加法。
3. **执行**：`vm_exec_core`（`vm_exec.c:45`）取指、分发、`putobject` 把一个 immediate Fixnum 压栈。
4. **不需要 GC**（immediate）、**不需要方法查找**（折叠了）、**不需要 JIT**（太短）。

换成 `user.name`：

1. 解析/编译：`opt_send_without_block`，`calldata` 里带 `mid:name` 和两个缓存槽。
2. 第一次执行：方法查找走 `klass` 链 → 命中 `User#name` → 得到 cme → 填入缓存。
3. 第二次执行：缓存命中，直接跳。
4. 如果 `User` 之后 `include` 了一个覆盖 `name` 的模块，缓存失效（方法 entry 序列号变了）→ 重新查找。

## 结论速记

- 一切皆 `VALUE`，堆对象以 `RBasic` 开头（`flags` + `klass`）；Fixnum/Flonum/static symbol 不上堆。
- 编译产物是 ISeq 对象，可以 `disasm`；局部变量表、栈深、指令都在编译期定好。
- 一栈一帧：线程 128K slots、Fiber 16K slots，实测递归深度 11912 vs 1487（≈8:1）。
- 方法调用 = 沿类链找 cme + 调用点内联缓存；缓存失效是"性能突然变差"的常见原因。
- GC 是分代三色标记；C 扩展必须用写屏障宏。
- 并发四层：GVL / Thread / Fiber / Ractor，只有 Ractor 真并行。
- 内建库和 C 扩展都只是"往类上挂方法"，入口是 `Init_*` 与 `rb_define_class`。
- JIT 默认关闭（`--yjit`），收益在长跑进程；`1 + 2` 这种连方法调用都没有的代码不参与。

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@v4.0.3`](https://github.com/ruby/ruby/tree/v4.0.3)（CRuby 4.0.3（commit `85ddef263a`））。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `iseq.c` | L2747 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/iseq.c#L2747) |
| `iseq.c` | L2823 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/iseq.c#L2823) |
| `iseq.c` | L2971 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/iseq.c#L2971) |
| `vm_core.h` | L911 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/vm_core.h#L911) |
| `method.h` | L63 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/method.h#L63) |
| `inits.c` | L21 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/inits.c#L21) |
| `class.c` | L1593 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/class.c#L1593) |
| `prism_compile.c` | L567 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/prism_compile.c#L567) |
| `vm_exec.c` | L45 | [查看](https://github.com/ruby/ruby/blob/v4.0.3/vm_exec.c#L45) |

<!-- source-index:end -->
