# 06 · VM、栈与对象

> 对照 mruby **4.1.0-dev**（commit `f601369`）。行号以该版本为准。

这一章回答三个问题：mruby 的运行时到底是"双栈"吗？一次 `send` 在 C 里怎么走？`Foo.new` 最终落到哪块内存？

---

## 1. 结论：不是双栈，是"一栈 + 一帧数组 + C 栈"

```c
/* include/mruby.h:206 */
struct mrb_context {
  struct mrb_context *prev;          /* fiber 链 */
  mrb_value *stbase, *stend;         /* ① 唯一的求值栈（mrb_value 数组） */
  mrb_callinfo *ci;                  /* ② 当前帧描述符 */
  mrb_callinfo *cibase, *ciend;      /*    帧数组 */
  struct RBasic **svars;             /* 每个帧的特殊变量（$~ 等），惰性分配 */
  enum mrb_fiber_state status : 4;
  mrb_bool vmexec : 1;
  uint16_t base_level;               /* 跨 fiber 的调用深度累计 */
  struct RFiber *fib;
};
```

| 结构 | 装什么 | 初值 / 增长 | 位置 |
|---|---|---|---|
| ① value stack | `self`、实参、局部变量、表达式临时值（**也就是"寄存器"**） | 128 槽，1.5x，`mrb_realloc` | `stbase..stend` |
| ② callinfo 数组 | 每帧 48 字节元信息（`stack` 指针指进 ①） | 32 帧，2x | `cibase..ciend` |
| ③ C 栈 | C 方法调用、`mrb_funcall` 递归、fiber 嵌套 | 系统管 | 进程栈 |

所以：

- **没有**独立的"操作数栈"和"调用栈"——操作数是帧窗口里的寄存器 `regs[a]`，这与 YARV 的栈机是根本区别
- "双栈"的说法多半来自 ①+② 这两个数组：一个放值，一个放帧
- fiber 切换是**换整个 `mrb_context`**（`mrb->c = cxt`），不是复制栈；`base_level` 把嵌套 fiber 的深度累加到同一个上限里

```c
/* src/vm.c:34 */
#define STACK_INIT_SIZE    128
#define CALLINFO_INIT_SIZE  32
#define MRB_CALL_LEVEL_MAX 512        /* ASAN 下 64：一个 mrb_vm_exec 帧实测约 200KB */
```

`stack_init()`（`vm.c:126`）建立 `cibase[0]` 这个"假帧"：`stack = stbase`、`u.target_class = Object`、`vis = private`，之后所有帧都以它为基。

---

## 2. 帧描述符：48 字节装下一次调用的全部元信息

```c
/* include/mruby.h:174 */
typedef struct {
  uint8_t n:4;        /* 位置参数个数；15 = "打包成 Array 放在 stack[1]" */
  uint8_t kw:1;       /* 是否有关键字 */
  uint8_t cci;        /* 调用来源：CINFO_NONE / DIRECT / RESUMED / SKIP */
  uint8_t vis;        /* 可见性(2bit) + given_class + module_function + separate_module */
  uint8_t given;      /* OP_ENTER 改写 n 之前的实参个数（ArgumentError 文案用，饱和到 255） */
  mrb_sym mid;
  const struct RProc *proc;   /* 正在跑的 proc（C 方法为 NULL 或 ROM proc） */
  struct RProc *blk;          /* 传进来的块 */
  mrb_value *stack;           /* ★ 本帧窗口在 value stack 上的起点 */
  const mrb_code *pc;         /* 本帧的指令指针 */
  union {
    struct REnv *env;         /* 需要逃逸的局部变量环境 */
    struct RClass *target_class; /* 方法查找起点（self 的类，super 时是父类） */
    const void *keep_context; /* C 函数切换了 context 时的标记 */
  } u;
} mrb_callinfo;
```

3 个 bit 字段 + 1 个字节的组合是有意的：**每帧省 8 字节，在 512 层调用上限下就是 4KB**。

---

## 3. 主循环与分派

```c
/* src/vm.c:3543（节选） */
mrb_vm_exec(mrb_state *mrb, const struct RProc *begin_proc, const mrb_code *iseq)
{
  const mrb_irep *irep = begin_proc->body.irep;
  int ai = mrb_gc_arena_save(mrb);
  struct mrb_jmpbuf *prev_jmp = mrb->jmp, c_jmp;
  ...
#ifndef MRB_USE_VM_SWITCH_DISPATCH
  static const void * const optable[] = {
#define OPCODE(x,_) &&L_OP_ ## x,
#include <mruby/ops.h>
#undef OPCODE
  };
#endif
  mrb_callinfo *ci = mrb->c->ci;
  CI_PROC_SET(ci, begin_proc);
  ci->pc = iseq;

RETRY_TRY_BLOCK:
  MRB_TRY(&c_jmp) {                      /* ← C 侧 raise 的 longjmp 落点 */
    mrb->jmp = &c_jmp;
    ...
```

```c
/* src/vm.c:2595 / 2603 */
#define CASE(insn,ops) case insn: DECODE_OPERANDS(ops); L_ ## insn ## _BODY:
#define NEXT           goto L_END_DISPATCH        /* switch 版 */
#define NEXT           CALL_CODE_HOOKS(); goto *optable[insn]   /* 线程化版（默认） */
#define JUMP           NEXT
#define regs (ci->stack)                          /* vm.c:2846 */
```

要点：

- **计算 goto**（GCC/Clang）默认开启，`MRB_USE_VM_SWITCH_DISPATCH` 可退回 `switch`
- 每条指令一个标号 `L_OP_xxx_BODY`，`OP_EXT1/2/3` 通过"重读+重解码"跳回同一标号（`vm.c:5363`），指令体只有一份
- 循环顶部有 `CHECK_VM_INTERRUPT(mrb)`：处理中断标志（信号、task 调度）
- `REDUCE(mrb)`：在 `send` 等分配点推进增量 GC，实现"分配驱动"的回收节奏
- `mrb_gc_arena_save/restore`：C 侧临时值靠 arena 保根

---

## 4. 帧的建立、扩容与销毁

### `cipush()`（`vm.c:946`）

```c
static mrb_callinfo*
cipush(mrb_state *mrb, mrb_int push_stacks, uint8_t cci, struct RClass *target_class,
       const struct RProc *proc, struct RProc *blk, mrb_sym mid, uint16_t argc)
{
  struct mrb_callinfo *ci = c->ci + 1;
  if (ci < c->ciend) c->ci = ci;
  else {
    ptrdiff_t size = ci - c->cibase;
    if (size + c->base_level >= MRB_CALL_LEVEL_MAX)
      mrb_exc_raise(mrb, mrb_obj_value(mrb->stack_err));   /* SystemStackError */
    c->cibase = mrb_realloc_with_gc_disabled(mrb, c->cibase, sizeof(mrb_callinfo)*size*2);
    c->ci = ci = c->cibase + size;
    c->ciend = c->cibase + size * 2;
    if (c->svars) { /* 同步扩容，新的一半清零 */ }
  }
  ci->mid = mid;  CI_PROC_SET(ci, proc);  ci->blk = blk;
  ci->stack = ci[-1].stack + push_stacks;   /* ★ 帧窗口 = 上一帧窗口 + 偏移 */
  ci->n = argc & 0xf;  ci->kw = (argc>>4) ? 1 : 0;
  ci->cci = cci;  ci->vis = MRB_METHOD_PUBLIC_FL;  ci->given = 0;
  ci->u.target_class = target_class;
  return ci;
}
```

注意 `push_stacks`：**新帧的窗口起点 = 调用者窗口 + 返回寄存器号 `a`**。也就是说被调方的 `R0` 正好覆盖调用方的 `R(a)`——返回值天然落在正确位置，不需要"复制回来"。

### `stack_extend()`（`vm.c:239`）

```c
if (!ci->stack || ci->stack + room >= c->stend) stack_extend_alloc(mrb, room);
```

扩容走 `mrb_realloc`（1.5x，`MRB_STACK_GROWTH` 是下限 128），成功后必须**修正所有指向旧栈的指针**：

```c
/* vm.c:146 */
static inline void
envadjust(mrb_state *mrb, mrb_value *oldbase, mrb_value *newbase)
{
  mrb_callinfo *ci = mrb->c->cibase;
  while (ci <= mrb->c->ci) {
    struct REnv *e = mrb_vm_ci_env(ci);
    /* 修正 ci->stack、env->stack、闭包捕获的栈基址 */
    ...
  }
}
```

### `cipop()`（`vm.c:1274`）

```c
if (mrb_likely((!ci->u.env || ci->u.env->tt != MRB_TT_ENV) && !ci->blk)) {
  c->ci--;              /* 快路径：无 env、无 block，纯指针递减 */
  return c->ci;
}
/* 慢路径：处理逃逸 env（mrb_env_detach）、孤儿 block、svars 收养 */
```

**帧的销毁绝大多数情况只是 `c->ci--`**，没有任何分配——这是 mruby 调用开销低的关键。

---

## 5. `OP_ENTER`：参数搬运的唯一入口

`OP_ENTER` 的操作数是 aspec，`vm_op_enter()`（`vm.c:2968`）用 `MRB_ASPEC_*` 解出 `m1/o/r/m2/kd`，然后：

```c
mrb_int const len = m1 + o + r + m2;   /* 形参总槽数（不含 kw/block） */

/* 快路径：无 opt/rest/post/kw/block 且非打包 → 只校验个数 + 清局部变量 */
if ((a & ~0x7c0001) == 0 && argc < 15 && MRB_PROC_STRICT_P(ci->proc)) {
  if (mrb_unlikely(argc+ci->kw != m1)) { argnum_error(mrb, m1); return VM_RAISE; }
  mrb_int pos = m1+2;                  /* self + m1 + blk */
  stack_clear(&regs[pos], irep->nlocals-pos);
  return VM_NEXT;
}
```

慢路径按下面顺序搬运：

| 情况 | 动作 |
|---|---|
| `argc < m1+m2` | 缺的必选/后置参数补 `nil`（`stack_clear`） |
| `r`（`*rest`） | `mrb_ary_new_from_values()` 打包剩余实参，放 `regs[m1+o+1]` |
| `m2`（后置参数） | 从末尾 `value_move` 到 `regs[len-m2+1]` |
| `kd`（`**kw`） | 关键字 hash 放 `regs[len+kd]`，没有就 `mrb_hash_new_capa(0)` |
| block | 放 `regs[kw_pos+1]`，并 `mrb_gc_protect(blk)`（先保护再写） |
| 可选参数 | `ci->pc += 已给个数*3`，**跳过**对应的 3 字节 `JMP` 与默认值初始化（见 [05 §3](./05-codegen-bytecode.md#3-op_enter参数区的寄存器布局)） |
| 非 strict（block/proc） | 若 `argc==1` 且实参是 Array 且形参 >1，自动展开 |

最后把 `ci->n` 改写为形参槽数（≥15 时饱和到 15，用打包数组表示），并清掉 `nlocals` 之外的寄存器。

---

## 6. `OP_SEND`：一次调用的完整旅程

`OP_SEND/SEND0/SENDB/SSEND/SSEND0/SSENDB/SUPER` 共用一个实现体（`vm.c:4099` 起，`L_SENDB:`）：

```c
L_SENDB:
  mid = irep->syms[b];
L_SENDB_SYM:
  CHECK_VM_INTERRUPT(mrb);
  REDUCE(mrb);                              /* GC 步进 */

  /* ① 整理参数区 */
  if (c < CALL_MAXARGS) { bidx = a + c + 1; }
  else { /* n=15：实参是 Array；打包 kwargs 成 hash，nk=15 */ }
  if (SEND 系列) { SET_NIL_VALUE(regs[new_bidx]); }    /* 无块 → 写 nil */
  else blk = ensure_block(mrb, regs[bidx]);

  /* ② 压帧 */
  ci = cipush(mrb, a, CINFO_DIRECT, NULL, NULL, BLK_PTR(blk), 0, c);
  recv = regs[0];
  ci->u.target_class = (insn == OP_SUPER) ? CI_TARGET_CLASS(ci-1)->super
                                         : mrb_class(mrb, recv);

  /* ③ 方法查找（2-way 缓存 + 祖先链） */
  m = mrb_vm_find_method(mrb, ci->u.target_class, &ci->u.target_class, mid);
  if (MRB_METHOD_UNDEF_P(m)) m = prepare_missing(mrb, ci, recv, mid, insn==OP_SUPER);
  else ci->mid = mid;

  /* ④ 可见性检查：private/protected，OP_SSEND/OP_SUPER 豁免显式 self */
  ...
  ci->cci = CINFO_NONE;

  /* ⑤ 分派 */
  if (MRB_METHOD_PROC_P(m)) {
    const struct RProc *p = MRB_METHOD_PROC(m);
    MRB_PROC_RESOLVE_ALIAS(ci, p);                 /* alias 的 super 起点修正 */
    CI_PROC_SET(ci, p);
    if (attr_reader/attr_writer 且参数匹配) { /* 原地 ivar 快路径：弹帧、NEXT */ }
    if (!MRB_PROC_CFUNC_P(p)) {                    /* Ruby 方法：换 irep */
      irep = p->body.irep;
      stack_extend(mrb, max(irep->nregs, 4));
      ci->pc = irep->iseq;
      JUMP;                                        /* 同一个 C 帧里继续跑 */
    }
    recv = MRB_PROC_CFUNC(p)(mrb, recv);           /* C 方法：真的 C 调用 */
  } else {
    check_argument_count(mrb, ci, MRB_MT_ASPEC(m.flags));
    recv = MRB_METHOD_FUNC(m)(mrb, recv);
  }

  /* ⑥ cfunc 收尾 */
  mrb_gc_arena_shrink(mrb, ai);
  if (mrb->exc) goto L_RAISE;
  ci = mrb->c->ci;
  ci->stack[0] = recv;         /* 返回值写回发起者的 R(a) */
  ci = cipop(mrb);
  JUMP;
```

值得单独记住的三点：

- **Ruby 方法不产生 C 递归**：只是换 `irep`/`pc` 后 `JUMP`，同一个 `mrb_vm_exec` C 帧继续跑。所以 Ruby 层深递归消耗的是 value stack + callinfo，不是 C 栈
- **C 方法产生 C 递归**：`MRB_METHOD_FUNC(m)(mrb, recv)`。`mrb_funcall` 从 C 里再调 Ruby 又会进一层 `mrb_vm_exec`——`MRB_CALL_LEVEL_MAX` 就是给这条路设的上限
- **`alias` 的 super 语义**靠 `MRB_PROC_RESOLVE_ALIAS(ci, p)` 在分派前解引用（proc 里存了原方法名与上层 proc）

`prepare_missing()`（`mrb_vm_find_method` 失败时）会把 `:mid` unshift 进参数数组、把 `ci->mid` 改成 `:method_missing` 再查一次；`NoMethodError` 最后由默认的 `method_missing` 抛。

### `CINFO_*` 状态机

| 值 | 含义 |
|---|---|
| `CINFO_NONE` | 普通帧（Ruby 方法或已进入的 C 方法） |
| `CINFO_DIRECT` | 刚从 `OP_SEND` 压入、尚未分派 |
| `CINFO_SKIP` | C 函数切换了 context（fiber resume/yield），返回时不能按普通帧弹栈 |
| `CINFO_RESUMED` | 恢复执行，需要回到上一层 `mrb_vm_exec` |

`cci` 与 `u.keep_context` 配合，处理"`Fiber#resume` 从 C 方法里切走再切回"这种跨 context 的情况。

---

## 7. 返回、`ensure` 与 `break`

```c
CASE(OP_RETURN, B) {
  retval = regs[a];
  goto L_RETURN;
  ...
L_RETURN:
  /* cipop 可能分配（env 分离），返回堆对象要先保根 */
  if (!mrb_immediate_p(retval)) mrb_gc_protect(mrb, retval);
  return_ci = ci;
  CHECKPOINT_RESTORE(RBREAK_TAG_BREAK) { ... }        /* break 的跳板 */
  CHECKPOINT_MAIN(RBREAK_TAG_BREAK) {
    for (;;) {
      UNWIND_ENSURE(mrb, ci, ci->pc, RBREAK_TAG_BREAK, return_ci, retval);
      if (ci == return_ci) break;
      ci = cipop(mrb);                                /* 逐帧退栈 */
      ...检查 catch handler...
    }
  }
```

- `OP_BREAK` / `OP_RETURN_BLK` 不是简单返回：要沿调用链找**目标帧**（`upper` 或 env 所在帧），途中经过的每帧都要跑 `ensure`
- `CHECKPOINT_*` 宏用于把 `mrb_vm_exec` 里巨大的 `goto` 网络切成可恢复的检查点（fiber 切出时保存 `pc`，切回时 `CHECKPOINT_RESTORE` 跳回）
- `OP_TDEF/SDEF`、`OP_ALIAS`、`OP_UNDEF` 完成后都会 `mrb_gc_arena_restore(mrb, ai)`，因为分派可能分配

---

## 8. 异常：两条完全不同的路

| 触发点 | 机制 | 落点 |
|---|---|---|
| Ruby 层 `raise` / VM 内错误 | `goto L_RAISE` + **irep 的 catch handler 表** | 同一 `mrb_vm_exec` 内跳到 `target` |
| C 函数里 `mrb_raise` | `MRB_TRY`/`setjmp` + `longjmp(mrb->jmp)` | 回到 `mrb_vm_exec` 的 `MRB_TRY(&c_jmp)` |

catch 表就存在 irep 里（`include/mruby/irep.h:52`）：

```c
struct mrb_irep_catch_handler {
  uint8_t  type;      /* ensure / rescue */
  uint8_t  begin[4];  /* 保护区间起点（含） */
  uint8_t  end[4];    /* 终点（不含） */
  uint8_t  target[4]; /* 命中后跳到哪儿 */
};
```

`mrbc -v` 会把它打出来（`def f; yield; rescue => e; e; ensure; puts :done; end`）：

```text
catch type: ensure  begin: 0004 end: 0064 target: 0064
catch type: rescue  begin: 0004 end: 0013 target: 0016
catch type: ensure  begin: 0021 end: 0057 target: 0057
...
016 EXCEPT  R5       ; 取 mrb->exc 到寄存器
021 GETCONST R6 StandardError
024 RESCUE  R5 R6    ; R6 = R5.is_a?(R6)
027 JMPIF   R6 -> 034
052 SETGV   $! R4
055 RAISEIF R5       ; 不匹配就继续抛
```

`EXCEPT/RESCUE/RAISEIF/SETGV $!` 四件套就是 `rescue` 的实现：**没有 `OP_ONERR`，保护区间完全由 catch 表描述**，`ensure` 也是在 unwind 时按表跳转。

---

## 9. 对象：`mrb_value` 分级 → 头部 → 实例变量

### 9.1 先分级：不是所有值都在堆上

默认 `MRB_WORD_BOXING`（`build/host/include/mrbconf.h:64`）：`nil / true / false / Fixnum / Symbol / Float` 直接编码进一个机器字，`mrb_immediate_p(v) == (mrb_type(v) <= MRB_TT_CPTR)`。所以 `1`、`:sym`、`nil` 不分配。

### 9.2 `Class#new` 是一段**静态字节码**

```c
/* src/class.c:5528 */
static const mrb_code new_iseq[] = {
  OP_ENTER, 0x0, 0x10, 0x3,  // *args, **kw, &blk
  OP_SSEND, 4, 0, 0,         // R4 = self.allocate
  OP_MOVE,  0, 4,            // R0 = R4          ← 返回值席位
  OP_MOVE,  4, 3,            // R4 = R3 (&blk)
  OP_MOVE,  3, 2,            // R3 = R2 (**kw)
  OP_MOVE,  2, 1,            // R2 = R1 (*args)
  OP_SSENDB, 1, 1, 255,      // self.initialize(*args, **kw, &blk)
  OP_RETURN, 0
};
static const mrb_irep new_irep = { 4, 6, 0, MRB_IREP_STATIC, new_iseq, ... };
static const struct RProc new_proc = { ..., { &new_irep }, ... };   /* ROM proc */
```

`mrb_init_class()` 用 `mrb_define_method_raw(mrb, Class, :new, m)` 把这个 ROM proc 挂上去（`class.c:5554`）。所以 **`new` 本身也是"字节码方法"**，它做三件事：`allocate`、摆参数、`initialize`。

### 9.3 `mrb_obj_alloc`：类型校验 + freelist

```c
/* src/gc.c:948 */
MRB_API void* mrb_obj_alloc(mrb_state *mrb, enum mrb_vtype ttype, struct RClass *cls)
{
  /* ① cls 必须是 CLASS/SCLASS/MODULE/ENV */
  tt = MRB_INSTANCE_TT(cls);              /* 类的低 5 位 */
  /* ② ttype 必须与类的 instance tt 一致
        （SCLASS/ICLASS/ENV/BIGINT 例外；Object 允许 CPTR/CDATA/ISTRUCT） */
  /* ③ ttype > MRB_TT_FREE */
  return mrb_obj_alloc_core(mrb, ttype, cls);   /* gc.c:827 */
}
```

`mrb_obj_alloc_core` 里：`gc_debt++` → 按需推进增量 GC（`mrb_incremental_gc` / 显式的 `incremental_gc_run`）→ 从 freelist 取槽（不足时先尝试回收，再扩页）→ 用零值 `RVALUE` 初始化头部。

### 9.4 头部 12 字节（`sizeof(RBasic)` 因对齐为 16）

```c
/* include/mruby/object.h:10 */
#define MRB_OBJECT_HEADER \
  struct RClass *c;        /* 8B 它的类 */ \
  enum mrb_vtype tt:8;     /* 类型 tag */ \
  unsigned int gc_color:3; /* 三色标记 */ \
  unsigned int frozen:1;   /* freeze 位 */ \
  uint32_t flags:20        /* 类 flags / 对象 flags（如 MRB_FL_OBJ_SHAPED） */
```

`struct RObject` 只多一个 `iv`；`RString`/`RArray`/`RHash`/`RClass`/`RProc` 各在头部后追加自己的字段。**"类继承"在内存层就是 C 结构体的包含关系 + `MRB_INSTANCE_TT` 约束**，没有虚表，也没有 `RBasic` 之外的多态机制。

### 9.5 实例变量：shape（隐藏类）

```c
MRB_OBJ_SHAPED_P(o)  /* tt == MRB_TT_OBJECT && flags & MRB_FL_OBJ_SHAPED */
```

形状树（`include/mruby/internal.h:1006`）记录"哪些符号放在第几个槽"，同形状的对象共享形状、**不再各自存键**：

- 首次写 iv 时按 `(parent shape, sym)` 找/建子形状
- 读走 `mrb_shape_lookup(shape, sym) → idx`，`OP_GETIV` 有原地快路径（`vm.c:4370`）
- 形状深度上限 `MRB_SHAPE_MAX_IVS`（128），超过就退回传统 `iv_tbl`
- `RClass` / `RHash` 不用 shape，继续用 `iv_tbl`（常量就在里面，见 [07](./07-constants-hash.md)）

### 9.6 GC 交互

- 写屏障是**手写**的：`mrb_field_write_barrier(parent, child)` 出现在 `mrb_define_method_raw`、`prepare_singleton_class`、`include_module_at`、`h_key_for` 等处
- arena 保护 C 侧临时值：VM 里到处是 `mrb_gc_arena_save/restore/shrink(ai)`
- `OP_RETURN` 有个专门注释：返回堆对象前必须 `mrb_gc_protect(retval)`，因为 `cipop` 可能触发分配

---

## 10. 数字速查

| 项 | 值 | 位置 |
|---|---|---|
| value stack 初始 | 128 槽，1.5x | `vm.c:34, 195` |
| callinfo 初始 | 32 帧 × 48B，2x | `vm.c:35, 946` |
| 调用深度上限 | 512（ASAN 64） | `vm.c:53` |
| 参数打包阈值 | 15（`CALL_MAXARGS`） | `vm.c:106` |
| 对象头字段 | 12 字节（`c` 8 + 位段 4），`sizeof(RBasic)`=16 | `object.h:10` |
| 典型对象大小 | `RObject` 24B、`RClass`/`RHash`/`RString`/`RArray`/`RProc` 40B | 实测 `sizeof` |
| shape 上限 | 128 个 iv | `internal.h:1010` |

## 11. 自查清单

1. 为什么说 mruby 不是双栈？三个"栈"分别装什么？
2. `cipush` 的 `push_stacks` 为什么等于指令里的 `a`？
3. Ruby 方法调用为什么不消耗 C 栈，C 方法为什么消耗？
4. `OP_ENTER` 如何"跳过"可选参数的默认值？
5. `ensure` 依靠什么数据结构执行？`EXCEPT/RESCUE/RAISEIF` 各自做什么？
6. `Foo.new` 的字节码有哪几条？`allocate` 在哪一步校验 `tt`？
7. 为什么 `OP_RETURN` 里要先 `mrb_gc_protect`？

上一章：[05 · 代码生成与字节码](./05-codegen-bytecode.md) ｜ 下一章：[07 · 常量与哈希表](./07-constants-hash.md)

<!-- source-index:begin -->

## 源码索引

对照版本：[`mruby/mruby@f601369`](https://github.com/mruby/mruby/tree/f601369)（mruby 4.1.0-dev）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `src/vm.c` | L53、L106、L126、L239、L946、L1274、L2968、L4099、L4370、L5363 | [查看](https://github.com/mruby/mruby/blob/f601369/src/vm.c#L53) |
| `include/mruby/irep.h` | L52 | [查看](https://github.com/mruby/mruby/blob/f601369/include/mruby/irep.h#L52) |
| `include/mrbconf.h` | L64 | [查看](https://github.com/mruby/mruby/blob/f601369/include/mrbconf.h#L64) |
| `src/class.c` | L5554 | [查看](https://github.com/mruby/mruby/blob/f601369/src/class.c#L5554) |
| `include/mruby/internal.h` | L1006 | [查看](https://github.com/mruby/mruby/blob/f601369/include/mruby/internal.h#L1006) |
| `include/mruby/object.h` | L10 | [查看](https://github.com/mruby/mruby/blob/f601369/include/mruby/object.h#L10) |
| `include/mruby/internal.h` | L1010 | [查看](https://github.com/mruby/mruby/blob/f601369/include/mruby/internal.h#L1010) |

<!-- source-index:end -->
