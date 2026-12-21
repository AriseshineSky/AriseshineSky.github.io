---
title: "CRuby 的块环境逃逸：rb_env_t、imemo_env 与 bmethod"
date: 2026-12-19 07:40:00 -0600
categories: [ruby, internals]
tags: [ruby, cruby, source-code, closure, env, proc, binding, define_method, gc]
description: >-
  局部变量平时住在 `vm_stack` 上，但一旦有 Proc / Binding 要“活过这一帧”，
  `vm_make_env_each` 就会把 `local_size`（局部变量表 N + 3 个环境头）个字整段拷到堆上的 `rb_env_t`（`imemo_env`），
  再额外分配一个 envval 槽（共 N + 4 个字），把栈上 `ep[0]` 改写成这个 env 的指针当 GC 标记，
  并把 `cfp->ep` 与子帧的 `specval` 一起改指过去。逃逸后的第一次 `setlocal` 走 `vm_env_write` 的写屏障分支，
  之后非 shareable env 清掉 `WB_REQUIRED` 回到快路径（只有 shareable env 每次写都要屏障）。这篇把整套搬迁顺序、`define_method` 的 bmethod 接法，
  以及可以用 `ObjectSpace.count_imemo_objects` 数出来的实验一起落地。
---

> 源码：[ruby/ruby](https://github.com/ruby/ruby)，commit `e83592ba14`（`ruby 4.1.0dev`）。行号以该版本为准，文末有 permalink 索引。
> 术语地图：[CRuby 内部术语地图](/posts/cruby-internals-glossary/)。
> 母篇：[CRuby 的方法存在哪、怎么找](/posts/cruby-methods-memory-model/)（§5.3、§5.4 是本篇的起点）。
> 邻篇：[执行上下文与帧链](/posts/cruby-execution-context-frames/)、[环境指针 ep](/posts/cruby-ep-environment-pointer/)。
> 实验用本机同一 commit 的 `./ruby` 加 `objspace` 扩展跑出。

## TL;DR

- **逃逸的三个入口**：创建 `Proc`（`rb_vm_make_proc_lambda`，`vm.c:1761`）、创建 `Binding`（`rb_vm_make_binding`，`vm.c:1805`）、以及整栈转堆 `rb_vm_stack_to_heap`（`vm.c:1275`，Continuation 与 backtrace 用）。
- **`rb_env_t` 只有 5 个字段**：`flags`（imemo 头）、`iseq`、`ep`、`env`、`env_size`（`vm_core.h:1408-1414`），外壳是 `imemo_env`。
- **搬迁的形状是“原样平移 + 多一个 envval”**：`[lvar1..lvarN, me/cref, SPECVAL, FLAGS]` 拷成 `[lvar1..lvarN, me/cref, SPECVAL, FLAGS, Envval]`，`ep` 指向新数组里同一个相对位置（`vm.c:1196-1204`）。
- **栈上那份 `ep[0]` 会被改写成 env 指针**（`VM_STACK_ENV_WRITE(ep, 0, (VALUE)env)`，`vm.c:1248`），专门给还在扫栈的 GC/信号处理用；真正的 `ep` 已经换成堆上那个。
- **逃逸后的第一次写局部变量走写屏障，之后回到快路径**：flags 里 `WB_REQUIRED` 置位后，`setlocal` 从 `VM_STACK_ENV_WRITE` 变成 `vm_env_write_slowpath`；非 shareable env 在 `rb_gc_writebarrier_remember` 后清掉 `WB_REQUIRED`，后续写入直接走快路径，只有 shareable（isolated proc）env 因 `WB_REQUIRED` 保持置位而每次都要跑 `rb_gc_writebarrier`（`vm_insnhelper.c:514-547`）。
- **`define_method` 的帧是“块帧 + 方法语义”**：`self` 用调用时的 receiver，`specval` 用 proc 捕获的 `ep`，所以它能读到定义处的局部变量、又不像闭包那样固定 `self`（`vm_insnhelper.c:4175-4222`）。

<details markdown="1">
<summary>English · TL;DR</summary>

Locals live on the VM stack until something must outlive the frame: creating a `Proc`, creating a `Binding`, or converting the whole stack to the heap. Then `vm_make_env_each` copies `local_size` words (the N locals plus the three header words) into a heap `rb_env_t` (`imemo_env`) and allocates one extra `envval` slot (N + 4 words total), re-points `cfp->ep` and the child frame's `specval`, and overwrites the on-stack flags word with the env pointer so conservative scanners still find it. After that, the first local write goes through `vm_env_write` and its write barrier; for non-shareable envs it clears `WB_REQUIRED` and later writes return to the fast path, while shareable (isolated proc) envs keep the barrier on every write. `define_method` builds a bmethod frame whose `specval` is the proc's captured `ep` and whose `self` is the runtime receiver.

</details>

## 零、什么情况下局部变量必须搬家

局部变量平时在 `vm_stack` 上，帧一弹就无效。但下面三件事会让“这一帧的局部变量”必须在帧消失后继续存在：

| 触发 | 入口 | 说明 |
| --- | --- | --- |
| 创建 `Proc` / `lambda` / 块对象 | `rb_vm_make_proc_lambda`（`vm.c:1761`） | 块被保存下来，`ep` 必须进堆 |
| 创建 `Binding` | `rb_vm_make_binding`（`vm.c:1805`）、`Proc#binding`（`proc.c:4510`） | binding 要能读写局部变量 |
| 整栈复制（Continuation、backtrace） | `rb_vm_stack_to_heap`（`vm.c:1275`） | 干脆把所有可建 binding 的帧都搬上去 |

```c
VALUE
rb_vm_make_proc_lambda(const rb_execution_context_t *ec, const struct rb_captured_block *captured, VALUE klass, int8_t is_lambda)
{
    if (!VM_ENV_ESCAPED_P(captured->ep)) {
        rb_control_frame_t *cfp = VM_CAPTURED_BLOCK_TO_CFP(captured);
        vm_make_env_object(ec, cfp);
    }
    VM_ASSERT(VM_EP_IN_HEAP_P(ec, captured->ep));
    ...
}
```

注意 `VM_ENV_ESCAPED_P(captured->ep)`：同一个帧里造第二个闭包时，env 已经在堆上，直接复用——这就是“同一作用域的两个 proc 共享变量”的底层原因，不是编译器魔法。

## 一、`rb_env_t`：一个 imemo 外壳 + 五个字段

```c
typedef struct {
    VALUE flags;      /* imemo 头 */
    rb_iseq_t *iseq;  /* 这段 env 属于哪个 ISeq（C 帧为 NULL） */
    const VALUE *ep;  /* 指向下面 env 数组里 FLAGS 那个字 */
    const VALUE *env; /* 数组起始（第一个局部变量） */
    unsigned int env_size;
} rb_env_t;
```

创建它的是 `vm_env_new`（`vm_core.h:1760-1768`）：

```c
static inline const rb_env_t *
vm_env_new(VALUE *env_ep, VALUE *env_body, unsigned int env_size, const rb_iseq_t *iseq)
{
    rb_env_t *env = IMEMO_NEW(rb_env_t, imemo_env, (VALUE)iseq);
    env->ep = env_ep;
    env->env = env_body;
    env->env_size = env_size;
    env_ep[VM_ENV_DATA_INDEX_ENV] = (VALUE)env;   // ep[1] = 我自己
    return env;
}
```

所以“逃逸后的 `ep[1]` 是 env 指针”不是约定，而是构造函数写进去的。

## 二、搬迁顺序：`vm_make_env_each` 的 60 行

先看作者留的布局注释（`vm.c:1196-1204`）：

```text
 * # local variables on a stack frame (N == local_size)
 * [lvar1, lvar2, ..., lvarN, SPECVAL]
 *                            ^
 *                            ep[0]
 *
 * # moved local variables
 * [lvar1, lvar2, ..., lvarN, SPECVAL, Envval, BlockProcval (if needed)]
 *  ^                         ^
 *  env->env[0]               ep[0]
```

实际代码（`vm.c:1135-1251`，去掉断言）：

```c
    int local_size = ISEQ_BODY(iseq)->local_table_size;
    ...
    local_size += VM_ENV_DATA_SIZE;            // 3 个环境头

    env_size = local_size + 1 /* envval */;
    env_body = ALLOC_N(VALUE, env_size);
    rb_env_t *env = IMEMO_NEW(rb_env_t, imemo_env, 0);

    MEMCPY(env_body, ep - (local_size - 1 /* specval */), VALUE, local_size);

    env_ep = &env_body[local_size - 1 /* specval */];
    env_ep[VM_ENV_DATA_INDEX_ENV] = (VALUE)env;

    env->iseq = ...; env->ep = env_ep; env->env = env_body; env->env_size = env_size;
    VM_ENV_FLAGS_SET(env_ep, VM_ENV_FLAG_ESCAPED | VM_ENV_FLAG_WB_REQUIRED);

    cfp->ep = env_ep;                                          // 帧改指堆
    if (child_ep) {                                            // 子帧的 specval 也改
        VM_FORCE_WRITE_SPECIAL_CONST(&child_ep[VM_ENV_DATA_INDEX_SPECVAL], VM_GUARDED_PREV_EP(env_ep));
    }
    VM_STACK_ENV_WRITE(ep, 0, (VALUE)env);                     // 栈上原 ep[0] 变成 env 指针
```

几个必须按顺序理解的点：

1. **`MEMCPY` 的起点是 `ep - (local_size - 1)`**，其中 `local_size` 已经把 3 个环境头算进去了，所以拷的是“从最底下那个局部变量到 `ep[0]`”一整段，长度 `local_size`。
2. **`env_ep` 落在拷贝后的同一个相对偏移**，于是堆上 `ep[-2]` 还是 `me/cref`、`ep[-1]` 还是 `specval`、`ep[-3]` 还是最后一个局部变量——所有偏移量代码不用改。
3. **`ep[1]` 被写成 env 指针**，所以 `VM_ENV_ENVVAL(ep)` 能反查到外壳。
4. **`cfp->ep` 换成堆地址之后，栈上那份 `ep[0]` 被改写成 `(VALUE)env`**。这是给“还在扫栈的 GC 与信号处理里的 `rb_profile_frames`”留的线索：如果它们拿着旧的栈地址，至少能从这个字里找到 env 对象。`vm.c:1229-1247` 那两段 `atomic_signal_fence` 的注释就是在保护这个窗口。
5. **`specval` 侧的递归**：如果当前 env 不是“环境起点”（`VM_ENV_LOCAL_P(ep)` 为假，即块帧），就要先沿 `prev_ep` 找到父帧，把父帧也搬上去（`vm.c:1146-1158`）。这就是为什么“块里再建闭包，外层方法的局部变量也一起逃逸”。
6. **块处理器也要逃逸**：`VM_ENV_LOCAL_P(ep)` 为真且 `specval` 是块时，会 `vm_block_handler_escape` 生成一个 Proc 放进 `specval`（`vm.c:1160-1167`）。

## 三、逃逸之后：写局部变量要走写屏障

`setlocal` 的实现只有一行，但 `vm_env_write` 分快慢两条路（`vm_insnhelper.c:538-547`）：

```c
static inline void
vm_env_write(const VALUE *ep, int index, VALUE v)
{
    VALUE flags = ep[VM_ENV_DATA_INDEX_FLAGS];
    if (LIKELY((flags & VM_ENV_FLAG_WB_REQUIRED) == 0)) {
        VM_STACK_ENV_WRITE(ep, index, v);          // 还在栈上：直接写
    }
    else {
        vm_env_write_slowpath(ep, index, v);       // 已在堆上：写屏障
    }
}
```

慢路径（`vm_insnhelper.c:514-536`）分两支：非 shareable 的 env 走 `rb_gc_writebarrier_remember(envval)`（把整段 env 记进 remembered set）+ 直接写 + 清掉 `WB_REQUIRED`，之后再写就回到快路径；shareable（isolated proc）的 env 走 `rb_gc_writebarrier(envval, v)`，只记这一条边，并保留 `WB_REQUIRED`（后面的写还要继续记）。

这条分支也解释了为什么闭包写变量比写普通局部变量慢：**不是查表，而是一次屏障判断 + 可能的 remembered set 插入**。

## 四、`define_method`：bmethod 帧怎么接上 env

`define_method(:dm) { ... }` 注册的不是 ISeq 方法，而是 `VM_METHOD_TYPE_BMETHOD`，方法体里存着那个 Proc。调用时走 `vm_call_bmethod_body`（`vm_insnhelper.c:4152-4173`）：

```c
static inline VALUE
vm_call_bmethod_body(rb_execution_context_t *ec, struct rb_calling_info *calling, const VALUE *argv)
{
    const rb_callable_method_entry_t *cme = vm_cc_cme(cc);
    VALUE procv = cme->def->body.bmethod.proc;
    ...
    GetProcPtr(procv, proc);
    val = vm_invoke_bmethod(ec, proc, calling->recv, CALLING_ARGC(calling), argv,
                            calling->kw_splat, calling->block_handler, vm_cc_cme(cc));
```

而真正压帧的是 `vm_call_iseq_bmethod`（`vm_insnhelper.c:4212-4222`）：

```c
    vm_push_frame(ec, iseq,
                  VM_FRAME_MAGIC_BLOCK | VM_FRAME_FLAG_BMETHOD | VM_FRAME_FLAG_LAMBDA,
                  calling->recv,                        // self = 调用时的 receiver
                  VM_GUARDED_PREV_EP(captured->ep),     // specval = 捕获的 env
                  (VALUE)cme,                           // ep[-2] = 方法项
                  ...);
```

三个后果：

| 现象 | 原因 |
| --- | --- |
| `define_method(:dm) { body_temp }` 能读到类体的局部变量 | 帧的 `specval` 是 proc 捕获的（已逃逸的）env，`getlocal_WC_1` 沿它走 |
| `define_method(:who) { self }` 返回**调用者**而不是定义类 | `self` 传 `calling->recv` |
| `block_given?` 读到的是**定义处环境根**的块：class 体 / 顶层 `define_method` 恒为 `false`（根帧是 class/top，`VM_ENV_BLOCK_HANDLER` 对 boxed 帧直接返回 NONE）；在方法体里 `define_method` 会继承该方法调用时收到的块（传了块就为 `true`，没传为 `false`） | `bmethod` 帧自己的 `specval` 是 `prev_ep`；`VM_CF_BLOCK_HANDLER` 先看 `VM_ENV_BOXED_P`，再 `VM_EP_LEP` 走到环境根读 specval（`vm.c:213-224`）。调用时传进来的块只能用 `|&b|` 拿 |

```ruby
class Body
  define_method(:who) { self }
end
x = Body.new
p x.who.equal?(x)      # => true
```

## 五、实验：用 `imemo_env` 计数把“什么时候逃逸”量出来

`ObjectSpace.count_imemo_objects` 直接数堆上的 `imemo_env`：

```ruby
require "objspace"
def envs = (GC.start; ObjectSpace.count_imemo_objects[:imemo_env].to_i)
```

### 5.1 不逃逸 = 0

```ruby
b = envs
def each_only
  x = 0
  100.times { x += 1 }
  x
end
1000.times { each_only }
p block_no_escape: envs - b
```

```text
{block_no_escape: 0}
```

跑 1000 次带块的迭代，堆上一个 env 都没有——块在栈上即用即弃，`vm_stack` 滚回去就完事。

### 5.2 一个闭包 = 1 个 env，且跟着 Proc 生死

```ruby
def make_proc
  x = 1
  ->{ x }
end
b = envs
keep = []
10.times { keep << make_proc }
p ten_procs_alive: envs - b
keep.clear
p after_release: (envs - b)
```

```text
{ten_procs_alive: 10}
{after_release: 0}
```

10 次调用 = 10 份 env（每次调用都是新帧）；引用一撤，10 份一起被回收。**env 的寿命 = 引用它的 Proc 的寿命**，没有别的持有者。

### 5.3 同一帧的两个闭包 = 1 个 env，变量共享

```ruby
def two_procs
  x = 0
  inc = ->{ x += 1 }
  get = ->{ x }
  [inc, get]
end
b = envs
inc, get = two_procs
GC.start
p envs_for_two_procs: envs - b
3.times { inc.call }
p shared_value: get.call
```

```text
{envs_for_two_procs: 1}
{shared_value: 3}
```

第二次 `->` 命中 `VM_ENV_ESCAPED_P(captured->ep)` 为真，直接复用。

### 5.4 env 里有整张局部变量表，包括之后才赋值的

```ruby
def outer
  a = 1
  inner = ->{ a + 1 }
  b = 2
  [inner, b]
end
pr, b = outer
p after_return: pr.call, b: b
p pr.binding.local_variables
```

```text
{after_return: 2, b: 2}
[:a, :inner, :b]
```

`pr.call` 在 `outer` 返回之后还能算 `a + 1`；而 `b` 是在闭包创建**之后**才赋值的，也一样在 env 里——因为 `env_size` 取的是整个 `local_table_size`，而且之后对 `b` 的写已经走 `vm_env_write` 写进堆上那份了。

`pr.binding` 会再克隆一份 env（`env_clone`，`proc.c:4468-4495`）并挂上当前 cref，所以 `Binding` 能往 env 里塞 dynamic variable（`eval` 用）。

### 5.5 类体里的局部变量：`define_method` 的经典用法

```ruby
b = envs
class Body
  body_temp = :kept
  define_method(:dm) { body_temp }
end
p env_after_class_body: envs - b
p Body.new.dm
```

```text
{env_after_class_body: 1}
:kept
```

类体本身是一个普通帧（`VM_FRAME_MAGIC_CLASS`），`body_temp` 是它的局部变量；`define_method` 注册 bmethod 时 Proc 被方法项持有，env 必须逃逸，所以类体帧弹掉之后 `body_temp` 还在。`def m` 就不行——`def` 只是插入一条 `me`，不捕获 `ep`。

## 六、结论速记

- 逃逸由“有人要留住 `ep`”触发：Proc、Binding、整栈复制。
- `rb_env_t` = imemo 头 + `iseq/ep/env/env_size`；`ep[1]` 指回它。
- 搬迁是整段平移，偏移量不变；栈上旧 `ep[0]` 被改写成 env 指针留给 GC/信号。
- 逃逸后局部变量写入走 `vm_env_write` 的写屏障慢路径。
- bmethod 帧 = 块帧的 `specval` + 方法帧的 `self`/`me`，这是 `define_method` 既有闭包能力又用调用者 `self` 的原因。

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@e83592ba14`](https://github.com/ruby/ruby/tree/e83592ba14)（ruby 4.1.0dev）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `vm.c` | L213-L224 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm.c#L213-L224) |
| `vm.c` | L1135-L1251 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm.c#L1135-L1251) |
| `vm.c` | L1146-L1158 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm.c#L1146-L1158) |
| `vm.c` | L1160-L1167 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm.c#L1160-L1167) |
| `vm.c` | L1196-L1204 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm.c#L1196-L1204) |
| `vm.c` | L1229-L1247 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm.c#L1229-L1247) |
| `vm.c` | L1248 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm.c#L1248) |
| `vm.c` | L1275 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm.c#L1275) |
| `vm.c` | L1761 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm.c#L1761) |
| `vm.c` | L1805 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm.c#L1805) |
| `vm_core.h` | L1408-L1414 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L1408-L1414) |
| `vm_core.h` | L1760-L1768 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_core.h#L1760-L1768) |
| `vm_insnhelper.c` | L514-L536 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_insnhelper.c#L514-L536) |
| `vm_insnhelper.c` | L514-L547 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_insnhelper.c#L514-L547) |
| `vm_insnhelper.c` | L538-L547 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_insnhelper.c#L538-L547) |
| `vm_insnhelper.c` | L4152-L4173 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_insnhelper.c#L4152-L4173) |
| `vm_insnhelper.c` | L4175-L4222 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_insnhelper.c#L4175-L4222) |
| `vm_insnhelper.c` | L4212-L4222 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_insnhelper.c#L4212-L4222) |
| `proc.c` | L4468-L4495 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/proc.c#L4468-L4495) |
| `proc.c` | L4510 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/proc.c#L4510) |

<!-- source-index:end -->

## 参考

- CRuby `e83592ba14`：`vm.c`、`vm_core.h`、`vm_insnhelper.c`、`proc.c`、`vm_eval.c`
- 关联：[方法存在哪、怎么找](/posts/cruby-methods-memory-model/)、[环境指针 ep](/posts/cruby-ep-environment-pointer/)、[执行上下文与帧链](/posts/cruby-execution-context-frames/)