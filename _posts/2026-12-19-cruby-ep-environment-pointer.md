---
title: "CRuby 的环境指针 ep 解剖：flags、specval、me/cref 与局部变量槽"
date: 2026-12-19 05:40:00 -0600
categories: [ruby, internals]
tags: [ruby, cruby, source-code, vm, stack-frame, environment, local-variable, cref]
description: >-
  每个栈帧都有一个 `ep`，它指的不是局部变量，而是一个 3 字的“环境头”：
  `ep[0]` 是 flags（magic + 帧标志 + env 标志），`ep[-1]` 是 specval（块处理器 / 上一个 ep / Box 指针），
  `ep[-2]` 是方法项或 cref，`ep[-3]` 往下才是局部变量。搞清这四个偏移，
  `getlocal idx, level` 的操作数、`Module.nesting`、`block_given?`、`define_method` 的能力边界就都能从同一个模型推出来。
---

> 源码：[ruby/ruby](https://github.com/ruby/ruby)，commit `e83592ba14`（`ruby 4.1.0dev`）。行号以该版本为准，文末有 permalink 索引。
> 术语地图：[CRuby 内部术语地图](/posts/cruby-internals-glossary/)。
> 母篇：[CRuby 的方法存在哪、怎么找：m_tbl、方法查找、super 与变量内存模型](/posts/cruby-methods-memory-model/)。
> 邻篇：[执行上下文与帧链](/posts/cruby-execution-context-frames/)（`ec`、`vm_stack`、`cfp` 的上一级）、
> [块环境逃逸](/posts/cruby-block-env-escape/)（`ep[1]` 里什么时候会出现 `imemo_env`）。
> 实验输出均来自本机同一 commit 编出来的 `./ruby`。

## TL;DR

- **`ep` 是“环境指针”，不是“局部变量指针”**。它指向帧里最后一个 `VALUE`（flags），局部变量在它下面的负偏移处。四个偏移是写死的常量：`ep[-2]` = me/cref、`ep[-1]` = specval、`ep[0]` = flags、`ep[1]` = envval（`vm_core.h:1529-1532`）。
- **`ep[0]` 一个 64 位字里塞了三样东西**：bit16-30 是帧 magic（`VM_FRAME_MAGIC_MASK = 0x7fff0001` 里的 `0x7fff0000` 段，bit0 是 GC 标记 tag）、bits5-12 是帧标志（`BMETHOD`/`LAMBDA`/`CFRAME`/`FINISH`…）、bits1-4 是 env 标志（`LOCAL`/`ESCAPED`/`WB_REQUIRED`/`ISOLATED`）（`vm_core.h:1487-1524`）。
- **`ep[-1]` 有三种含义**，靠 `VM_ENV_FLAG_LOCAL` 和帧类型区分：块处理器（method/cfunc 帧收到的块）、`prev_ep`（块帧指回外层）、`rb_box_t *`（class/top 帧，Ruby::Box）（`vm_core.h:1670-1723`）。
- **`ep[-2]` 有两种**：方法/cfunc/bmethod 帧放方法项 `me`，class/top 帧放 cref（eval 帧是 `Qfalse` 或 cref，`vm_check_frame` 不对它做要求）。常量查找就是沿 ep 链往上找第一个 cref，方法帧的 cref 还要从 `me->def->body.iseq.cref` 反查（`vm_insnhelper.c:860-905`）。
- **局部变量是倒着编号的**：第一个局部变量（第一个参数）在最低地址 `ep[-(n+2)]`，最后一个在 `ep[-3]`；`getlocal` 的操作数不是下标而是 `n + 2 - i`（`compile.c:1971-1980`）。实测 `a, b` 两个局部变量的操作数分别是 4 和 3。
- **`level` 参数就是“沿 specval 走几层”**：`vm_get_ep` 循环 `GET_PREV_EP`（`vm_insnhelper.c:5905-5913`），所以块里读外层变量是 `getlocal_WC_1`，读自己的是 `_WC_0`。

<details markdown="1">
<summary>English · TL;DR</summary>

`ep` points at the single word that holds a frame's flags, not at its locals. Three fixed offsets surround it: `ep[-2]` holds either a method entry or a cref, `ep[-1]` is the specval (block handler, previous `ep`, or a `Ruby::Box` pointer), `ep[0]` packs frame magic, frame flags and env flags, and `ep[1]` becomes the `rb_env_t` once the environment escapes. Local variables live below at negative offsets, numbered in reverse: the first local sits at the lowest address, and the `getlocal` operand is `n + 2 - i` rather than a plain index. The `level` operand walks `specval` upwards, which is exactly what a block needs to reach its defining scope.

</details>

## 零、一张图：`ep` 前后各是什么

方法 `def m(x); a = 1; [x, a]; end` 调用后的这一帧，内存（从低地址到高地址）是这样：

```text
       低地址                                                             高地址
  ┌────────────┬─────────┬──────────────┬──────────┬──────────┬─────────┐
  │ x          │ a       │ me (方法项)  │ specval  │  flags   │ 操作数… │
  │ ep[-(n+2)] │ ep[-3]  │   ep[-2]     │  ep[-1]  │  ep[0]   │         │
  └────────────┴─────────┴──────────────┴──────────┴──────────┴─────────┘
                                                                 ▲
                                                                 ep
```

这不是我画的示意图，而是 `vm_push_frame` 压栈顺序的直接结果：先 `local_size` 个 `Qnil`，再 `cref_or_me`、`specval`、`type`，最后 `ep = sp - 1`（`vm_insnhelper.c:394-415`）。

```c
    for (int i=0; i < local_size; i++) {
        *sp++ = Qnil;
    }

    *sp++ = cref_or_me; /* ep[-2] / Qnil or T_IMEMO(cref) or T_IMEMO(ment) */
    *sp++ = specval     /* ep[-1] / block handler or prev env ptr */;
    *sp++ = type;       /* ep[-0] / ENV_FLAGS */
    ...
    .ep = sp - 1,
```

“env”这个词容易误解：这 3 个字（`me/cref`、`specval`、`flags`）是**环境头**，局部变量属于环境体。逃逸时 `vm_make_env_each` 一起搬走的是 `local_size + 3` 个字，再额外加一个 `envval`（`vm.c:1160-1230`），见邻篇。

## 一、四个索引常量：写死在头文件里的协议

```c
#define VM_ENV_DATA_SIZE             ( 3)

#define VM_ENV_DATA_INDEX_ME_CREF    (-2) /* ep[-2] */
#define VM_ENV_DATA_INDEX_SPECVAL    (-1) /* ep[-1] */
#define VM_ENV_DATA_INDEX_FLAGS      ( 0) /* ep[ 0] */
#define VM_ENV_DATA_INDEX_ENV        ( 1) /* ep[ 1] */

#define VM_ENV_INDEX_LAST_LVAR              (-VM_ENV_DATA_SIZE)
```

以及一句“最后一个局部变量在 `ep[-3]`”的旁证。全 VM 里所有的地方都只通过这四个常量读写环境头，`VM_ENV_DATA_SIZE` 就是“头有多长”。

## 二、`flags`：一个 `VALUE`，三种信息

`ep[0]` 必须是特殊常量（`FIXNUM_P`），因为它的低位兼作 GC 标记 tag。位布局写在同一段注释里（`vm_core.h:1487-1495`）：

```text
  MMMM MMMM MMMM MMMM ___F FFFF FFFE EEEX (LSB)
  │                   │  │          │   └─ X   : GC 标记用（看起来像 Fixnum）
  │                   │  │          └───── EEE : 4 位 env 标志
  │                   │  └──────────────── FF  : 8 位帧标志
  │                   └─────────────────── F   : 帧标志的低位（FINISH 用 0x0020 起）
  └─────────────────────────────────────────── M.. : 15 位帧 magic
```

### 2.1 magic：9 种帧类型

`VM_FRAME_MAGIC_METHOD`/`BLOCK`/`CLASS`/`TOP`/`CFUNC`/`IFUNC`/`EVAL`/`RESCUE`/`DUMMY`（`vm_core.h:1498-1508`），掩码是 `0x7fff0001`。这些数值都长得像 `0x11110001`、`0x22220001`——故意选成“错一位也不像”的形状，配合 `VM_FRAME_MAGIC_MASK` 可以在 `rb_bug` 里立刻看出帧被写坏了。

`VM_FRAME_TYPE(cfp)` 就是读 `cfp->ep[0]` 再 `& VM_FRAME_MAGIC_MASK`（`vm_core.h:1572-1584`），所以**判断帧类型不需要碰 C 结构，只要 ep 还在**。

### 2.2 帧标志：8 位

| 位 | 含义 | 谁在用 |
| --- | --- | --- |
| `VM_FRAME_FLAG_FINISH` `0x0020` | 这个帧返回时整个方法/块结束（不必再跳回去继续执行） | `VM_FRAME_FINISHED_P` |
| `VM_FRAME_FLAG_BMETHOD` `0x0040` | `define_method` 压出来的帧 | `VM_FRAME_BMETHOD_P` |
| `VM_FRAME_FLAG_CFRAME` `0x0080` | C 帧（`rb_define_method`） | `RUBYVM_CFUNC_FRAME_P` |
| `VM_FRAME_FLAG_LAMBDA` `0x0100` | lambda 语义（arity、`return`） | `VM_FRAME_LAMBDA_P` |
| `VM_FRAME_FLAG_MODIFIED_BLOCK_PARAM` `0x0200` | `&blk` 参数被改写过 | 参数处理 |
| `VM_FRAME_FLAG_CFRAME_KW` `0x0400` | C 方法收 keyword | `rb_vm_cframe_keyword_p` |
| `VM_FRAME_FLAG_PASSED` `0x0800` | 块是“传进去的”而非捕获的 | 块调度 |
| `VM_FRAME_FLAG_BOX_REQUIRE` `0x1000` | 该帧需要用 Box | `VM_FRAME_BOX_REQUIRE_P` |

### 2.3 env 标志：真正的“环境状态”

```c
    VM_ENV_FLAG_LOCAL       = 0x0002,   // ep[-1] 是块处理器 / Box，而不是 prev_ep
    VM_ENV_FLAG_ESCAPED     = 0x0004,   // 这个 env 已经搬到堆上
    VM_ENV_FLAG_WB_REQUIRED = 0x0008,   // 写这个 env 要走写屏障
    VM_ENV_FLAG_ISOLATED    = 0x0010,   // Proc#isolate 后的只读 env
```

`VM_ENV_LOCAL_P(ep)` 是整篇里最重要的谓词之一：

- 为真：`ep[-1]` 是**块处理器**（方法收到的那个块），或者 class/top 帧的 Box 指针。表示“这是一段环境的起点”。
- 为假：`ep[-1]` 是**上一个 ep**，表示“我这个帧是某个外层环境的延伸”（块帧、bmethod 帧）。

`VM_EP_LEP(ep)`（`vm.c:79-87`）就是 `while (!VM_ENV_LOCAL_P(ep)) ep = VM_ENV_PREV_EP(ep);`，一路走到这段环境的根——`binding`、`eval` 都在用它。

## 三、`specval`：一个字段三种含义

`ep[-1]` 是最容易被写错的字段，因为它的含义随帧类型变化：

| 帧 | `ep[-1]` 是什么 | 代码 |
| --- | --- | --- |
| Ruby 方法帧 | 调用方传入的块处理器（`VM_BLOCK_HANDLER_NONE` = 0 表示没块） | `vm_insnhelper.c:3506-3511` |
| C 方法帧 | 同上 | `vm_eval.c:144` |
| 块帧 / ifunc 帧 | `prev_ep`（外层环境的 ep，带 `GC_GUARDED_PTR` 低位 tag） | `vm_insnhelper.c:4212-4222` |
| bmethod 帧 | 同上（`VM_GUARDED_PREV_EP(captured->ep)`） | `vm_insnhelper.c:4212-4222` |
| class 体 / 顶层 | `rb_box_t *`（当前 Box 的指针） | `insns.def:820-825` |

```ruby
p block_given?               # 顶层：false —— specval 是 box 指针，不是块
class Body
  p block_given?             # 类体：false —— 同上
  define_method(:dm) { block_given? }
  def m = block_given?
end
p Body.new.dm                # false —— bmethod 帧的 specval 是 prev_ep
p Body.new.m                 # false —— 方法帧的 specval 是 NONE
def with_block = block_given?
p with_block { }             # true  —— 方法帧的 specval 是块处理器
```

对应的读取函数也都做了分支（`vm_core.h:1670-1710`）：

```c
static inline int VM_ENV_LOCAL_P(const VALUE *ep)
{ return VM_ENV_FLAGS(ep, VM_ENV_FLAG_LOCAL) ? 1 : 0; }

static inline const VALUE *VM_ENV_PREV_EP(const VALUE *ep)
{
    VM_ASSERT(VM_ENV_LOCAL_P(ep) == 0);
    return GC_GUARDED_PTR_REF(ep[VM_ENV_DATA_INDEX_SPECVAL]);
}

static inline bool VM_ENV_BOXED_P(const VALUE *ep)
{ return VM_ENV_FRAME_TYPE_P(ep, VM_FRAME_MAGIC_CLASS) || VM_ENV_FRAME_TYPE_P(ep, VM_FRAME_MAGIC_TOP); }
```

注意 `GC_GUARDED_PTR`：`prev_ep` 存值时会把最低位置 1（`vm_core.h:1483-1485`），这样 GC 扫栈时不会把这个“指回栈内的指针”误当成一个 Ruby 对象地址。`VM_ENV_PREV_EP` 取用时清掉低两位。

## 四、`ep[-2]`：`me` 还是 `cref`，看帧类型

`vm_check_frame` 里有一张作者自己写的对照表（`vm_insnhelper.c:217-233`），标签是 `BLK / ME / CREF / CFRAME`：

| 帧 magic | 有块（LOCAL） | 有 `me` | 有 `cref` |
| --- | --- | --- | --- |
| `METHOD` | ✔ | ✔ | ✘ |
| `CLASS` | ✔ | ✘ | ✔ |
| `TOP` | ✔ | ✘ | ✔ |
| `CFUNC` | ✔ | ✔ | ✘ |
| `BLOCK` | ✘ | ✘ | ✘ |
| `IFUNC` | ✘ | ✘ | ✘ |
| `EVAL` | ✘ | ✘ | ✘ |
| `RESCUE` | ✘ | ✘ | ✘ |
| `DUMMY` | ✔ | ✘ | ✘ |

（`define_method` 的帧会额外把 `req_me` 置真，`vm_insnhelper.c:150-152`。）

“有 `me`”与“有 `cref`”是互斥的两条链：

```c
const rb_callable_method_entry_t *
rb_vm_frame_method_entry(const rb_control_frame_t *cfp)     // vm_insnhelper.c:820
{
    const VALUE *ep = cfp->ep;
    rb_callable_method_entry_t *me;

    while (!VM_ENV_LOCAL_P(ep)) {
        if ((me = check_method_entry(ep[VM_ENV_DATA_INDEX_ME_CREF], FALSE)) != NULL) return me;
        ep = VM_ENV_PREV_EP(ep);
    }
    return check_method_entry(ep[VM_ENV_DATA_INDEX_ME_CREF], TRUE);
}

static inline rb_cref_t *
vm_env_cref(const VALUE *ep)                                 // vm_insnhelper.c:896
{
    rb_cref_t *cref;
    while (!VM_ENV_LOCAL_P(ep)) {
        if ((cref = check_cref(ep[VM_ENV_DATA_INDEX_ME_CREF], FALSE)) != NULL) return cref;
        ep = VM_ENV_PREV_EP(ep);
    }
    return check_cref(ep[VM_ENV_DATA_INDEX_ME_CREF], TRUE);
}
```

关键在 `check_cref` 的分支（`vm_insnhelper.c:870-885`）：`imemo_ment` 取出方法是**从方法项里反查 ISeq 的 cref**（`me->def->body.iseq.cref`），`imemo_cref` 直接返回。也就是说方法帧本身没有 cref，但 cref 可以从方法项里“无限追溯”——`Module.nesting` 走的正是这条链：

```ruby
class Outer
  CONST = :outer
  class Inner
    p Module.nesting   # => [Outer::Inner, Outer]
    p CONST            # => :outer  ← 常量查找沿 cref 的 next 往上
  end
  p Module.nesting     # => [Outer]
end
```

`rb_cref_t` 本身很朴素（`method.h:45-51`）：`klass_or_self`、`next`、`refinements`、`scope_visi`。`CREF_CLASS` 与 `CREF_CLASS_FOR_DEFINITION` 的差别解释了 `class << self; def foo` 为什么定义在单例类上：前者返回“当前人看的类”，后者返回“def 该落的类”（`eval_intern.h:197-220`）。

还有一处细节：`ep[-2]` 偶尔是 `imemo_svar`（`$~`、`$_` 挂在某个块作用域时），`check_method_entry` / `check_cref` 里都留了 `can_be_svar` 分支去剥一层（`vm_insnhelper.c:800-815`）。

## 五、局部变量槽：编号是倒着来的

先看 `getlocal` 的实现（`insns.def:77-99`）：

```c
DEFINE_INSN
getlocal
(lindex_t idx, rb_num_t level)
()
(VALUE val)
{
    val = *(vm_get_ep(GET_EP(), level) - idx);
}

DEFINE_INSN
setlocal
(lindex_t idx, rb_num_t level)
(VALUE val) ()
{
    vm_env_write(vm_get_ep(GET_EP(), level), -(int)idx, val);
}
```

`idx` 不是局部变量表里的下标，而是**从 ep 往下数第几个字**。编译时的换算只有一行（`compile.c:1971-1980`）：

```c
    ADD_INSN2(seq, line_node, getlocal, INT2FIX((idx) + VM_ENV_DATA_SIZE - 1), INT2FIX(level));
```

真实数字看一下就清楚了。`def m(x); a = 1; b = 2; c = 3; [x, a, b, c]; end` 的原始字节码（`RubyVM::InstructionSequence#to_a`）：

```text
[:x, :a, :b, :c]                 # local table，n = 4
[:setlocal_WC_0, 5]              # a
[:setlocal_WC_0, 4]              # b
[:setlocal_WC_0, 3]              # c
[:getlocal_WC_0, 6]              # x
[:getlocal_WC_0, 5]              # a
[:getlocal_WC_0, 4]              # b
[:getlocal_WC_0, 3]              # c
```

对照公式 `operand = n + 2 - i`：`x` 是 `i=0` → `6`，`a` 是 `i=1` → `5`，`c` 是 `i=3` → `3`。也就是：

- `i = 0`（第一个参数 / 第一个局部变量）在 **最低**地址 `ep[-(n+2)]`；
- `i = n-1`（最后声明的局部变量）在 **`ep[-3]`**，紧贴环境头。

这条规则和“参数从左边开始排”是一致的：`vm_invoke_builtin_delegate` 里取参数的写法就是 `cfp->ep - local_table_size - VM_ENV_DATA_SIZE + 1 + start_index`（`vm_insnhelper.c:7892`），`start_index` 增加时地址增加，所以第 0 个参数在最下面。

顺带解释一个常见疑惑：**局部变量的“默认值”为什么不总在栈上初始化**。`vm_push_frame` 里的循环只给“参数之外的”局部变量填 `Qnil`（`local_size` 传的是 `local_table_size - param_size`），参数由调用方写进这段区间，所以 `def m(x)` 里 `x` 一开始就有值。

## 六、`level`：沿 `specval` 往上走

```c
static VALUE
vm_get_ep(const VALUE *const reg_ep, rb_num_t lv)
{
    const VALUE *ep = reg_ep;
    for (rb_num_t i = 0; i < lv; i++) {
        ep = GET_PREV_EP(ep);      // ep[-1] 清低位，vm_insnhelper.h:127
    }
    return ep;
}
```

`GET_PREV_EP(ep)` 就是 `((VALUE *)((ep)[VM_ENV_DATA_INDEX_SPECVAL] & ~0x03))`（`vm_insnhelper.h:126`）。所以 `level = 1` 表示“跳到定义这个块的那一帧”，`level = 2` 是再外一层。

```ruby
class Body
  body_temp = :kept
  define_method(:dm) { body_temp }
end
```

```text
== disasm: #<ISeq:block in <class:Body>@-e:4 (4,21)-(4,34)>
0000 getlocal_WC_1                          body_temp@0               (   4)[LiBc]
0002 leave                                  [Br]
```

块自己的 local table 是空的，`body_temp` 来自 `level = 1` 的类体帧——如果那个帧已经弹出，就必须先逃逸到堆上，见邻篇。

`level` 每加一层都意味着“这个环境必须活着”，这也是为什么 `binding` / `Proc` 会让中间所有帧的 env 连续逃逸：`vm_make_env_each` 会递归地把 `prev_ep` 那一侧也搬走（`vm.c:1145-1158`）。

## 七、`ep` 也可能在堆上

局部变量逃逸后，`ep` 指向的不再是 `vm_stack`，而是 `imemo_env` 里的 `VALUE[]`。判据是 `VM_ENV_FLAG_ESCAPED`，`ep[1]` 变成 `rb_env_t *`：

```c
static inline VALUE
VM_ENV_ENVVAL(const VALUE *ep)
{
    VALUE envval = ep[VM_ENV_DATA_INDEX_ENV];
    VM_ASSERT(VM_ENV_ESCAPED_P(ep));
    VM_ASSERT(envval == Qundef || imemo_type_p(envval, imemo_env));
    return envval;
}
```

这一条是下一篇的主题，这里只留一个可以自己在 Ruby 层观察的入口：`ObjectSpace.count_imemo_objects[:imemo_env]`。普通方法里跑 1000 次块，env 数是 0；返回一个 `Proc` 就多 1 个；返回两个闭包共享同一帧则是 1 个而不是 2 个。

## 八、结论速记

- `ep` 指向 flags；`ep[-1]` specval、`ep[-2]` me/cref、`ep[1]` envval（逃逸后）。
- `VM_ENV_FLAG_LOCAL` 决定 `ep[-1]` 是“块处理器/Box 指针”还是“上一个 ep”。
- 方法帧存 `me`、类体/顶层帧存 `cref`；常量查找靠 cref 链，方法项的 cref 由 `me->def->body.iseq.cref` 提供。
- 局部变量倒着编号：第一个在最低地址，最后一个是 `ep[-3]`；`getlocal` 的操作数是 `n + 2 - i`。
- `level` 就是 `specval` 链上的跳数；跳出去的每一层都必须还在（栈上或逃逸到堆）。

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@e83592ba14`](https://github.com/ruby/ruby/tree/e83592ba14)（ruby 4.1.0dev）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `vm_core.h` | L1483-L1485 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L1483-L1485) |
| `vm_core.h` | L1487-L1495 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L1487-L1495) |
| `vm_core.h` | L1487-L1524 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L1487-L1524) |
| `vm_core.h` | L1498-L1508 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L1498-L1508) |
| `vm_core.h` | L1529-L1532 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L1529-L1532) |
| `vm_core.h` | L1572-L1584 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L1572-L1584) |
| `vm_core.h` | L1670-L1710 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L1670-L1710) |
| `vm_core.h` | L1670-L1723 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L1670-L1723) |
| `vm_insnhelper.c` | L150-L152 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_insnhelper.c#L150-L152) |
| `vm_insnhelper.c` | L217-L233 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_insnhelper.c#L217-L233) |
| `vm_insnhelper.c` | L394-L415 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_insnhelper.c#L394-L415) |
| `vm_insnhelper.c` | L800-L815 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_insnhelper.c#L800-L815) |
| `vm_insnhelper.c` | L860-L905 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_insnhelper.c#L860-L905) |
| `vm_insnhelper.c` | L870-L885 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_insnhelper.c#L870-L885) |
| `vm_insnhelper.c` | L3506-L3511 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_insnhelper.c#L3506-L3511) |
| `vm_insnhelper.c` | L4212-L4222 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_insnhelper.c#L4212-L4222) |
| `vm_insnhelper.c` | L5905-L5913 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_insnhelper.c#L5905-L5913) |
| `vm_insnhelper.c` | L7892 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_insnhelper.c#L7892) |
| `compile.c` | L1971-L1980 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/compile.c#L1971-L1980) |
| `vm.c` | L79-L87 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm.c#L79-L87) |
| `vm.c` | L1145-L1158 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm.c#L1145-L1158) |
| `vm.c` | L1160-L1230 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm.c#L1160-L1230) |
| `vm_eval.c` | L144 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_eval.c#L144) |
| `insns.def` | L77-L99 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/insns.def#L77-L99) |
| `insns.def` | L820-L825 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/insns.def#L820-L825) |
| `method.h` | L45-L51 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/method.h#L45-L51) |
| `eval_intern.h` | L197-L220 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/eval_intern.h#L197-L220) |
| `vm_insnhelper.h` | L126 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_insnhelper.h#L126) |

<!-- source-index:end -->

## 参考

- CRuby `e83592ba14`：`vm_core.h`、`vm_insnhelper.c`、`vm_insnhelper.h`、`vm.c`、`vm_eval.c`、`compile.c`、`insns.def`、`method.h`、`eval_intern.h`
- 关联：[执行上下文与帧链](/posts/cruby-execution-context-frames/)、[块环境逃逸](/posts/cruby-block-env-escape/)、[方法存在哪](/posts/cruby-methods-memory-model/)