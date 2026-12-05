# 05 · 代码生成与字节码

> 对照 mruby **4.1.0-dev**（commit `f601369`）。行号以该版本为准。

上一章把源码变成了 Prism 的 `pm_node`。这一章讲它怎么变成**寄存器机指令**：为什么"表达式栈高度就是寄存器号"、超长寄存器怎么用 `EXT` 前缀加宽、跳转为什么要链表回填、以及编译器做了哪些窥孔融合。

入口是 `mrc_load_exec()` 里的最后一步：

```c
/* mrbgems/mruby-compiler/src/compile.c:48 */
irep = mrc_generate_code(c, ast);      /* AST → mrc_irep */
if (c->dump_result) mrc_codedump_all(c, irep);
```

---

## 1. 一个作用域 = 一个 `mrc_codegen_scope` = 一个 irep

```c
/* mrbgems/mruby-compiler/src/codegen.c:111（节选） */
typedef struct scope {
  mrc_pool *mpool;          /* 本作用域的临时内存池，结束即整体释放 */
  struct scope *prev;       /* 外层作用域（嵌套 irep） */

  mrc_constant_id_list *lv; /* 局部变量名列表 → irep->lv */

  uint16_t sp;              /* ★ 当前求值栈高度 = 下一个可用寄存器号 */
  uint32_t pc;              /* 当前 iseq 写指针 */
  uint32_t lastpc, lastlabel;
  uint16_t ainfo:15;        /* 参数 info（调试用） */
  uint32_t aspec;           /* 本作用域 OP_ENTER 的操作数 */
  mrc_bool mscope:1;

  struct loopinfo *loop;    /* 循环上下文链：next/redo/break 目标 */
  const char *filename;  uint16_t lineno;  const uint8_t *loc;

  mrc_code *iseq;  uint16_t *lines;  uint32_t icapa;   /* 指令 + 行号，两条平行数组 */
  mrc_irep *irep;  mrc_pool_value *pool;  mrc_sym *syms;  mrc_irep **reps;
  struct mrc_irep_catch_handler *catch_table;

  uint16_t nlocals, nregs;
  int ai;                   /* 当前作用域起始的栈位置 */
  int rlev;                 /* 递归深度（MRC_CODEGEN_LEVEL_MAX） */
  uint16_t for_depth;
  struct scope *innermost;  /* 出错时用来回收整条作用域链 */
} mrc_codegen_scope;
```

`scope_new()`（`codegen.c:521`）每次遇到 program / class / module / `class << self` / `def` / block / lambda 就开一个新作用域；`scope_add_irep()`（`codegen.c:454`）把子 irep 挂到父 irep 的 `reps[]` 上，`ilen`/`rlen` 都是 16 位，上限 `UINT16_MAX`。

---

## 2. 寄存器分配：没有图着色，只有 `sp`

```c
#define cursp() (s->sp)                                                   /* :438 */
#define push()  push_n_(s,1)                                              /* :434 */
#define pop()   pop_n_(s,1)                                               /* :436 */
#define nregs_update do { if (s->sp > s->nregs) s->nregs = s->sp; } while (0)  /* :402 */
```

规则只有一条：**子表达式的值留在它被求值时的寄存器里，父节点原地复用**。

- 叶子节点 `codegen(..., VAL)` 先 `genop_1(s, OP_LOADI_1, cursp())` 再 `push()`
- 二元运算：左操作数在 `R(a)`，右操作数在 `R(a+1)`，结果写回 `R(a)`（所以指令只有 `a` 一个操作数）
- 语句序列中每条语句结束 `pop()`，栈回到语句边界
- 局部变量从 `R1` 开始按声明顺序占位（`R0` 是 `self`），`nlocals = nregs = sp`（`codegen.c:570/596`）

```c
/* scope_finish：局部变量数不能超过 255（OP_ENTER 的操作数限制） */
if (0xff < s->nlocals) codegen_error(s, "too many local variables");   /* :1223 */
```

一个直接的后果：**mruby 的"寄存器"永远等于表达式嵌套深度**，所以 `a + (b + (c + d))` 只用 4 个寄存器，而不是给每个临时值分配新号。代价是无法做跨语句的寄存器复用优化——但编译器足够简单。

---

## 3. `OP_ENTER`：参数区的寄存器布局

每个方法/block 的第一条指令都是 `OP_ENTER`，操作数是 **24 位**（`W` 格式）aspec（见 [02 · aspec](./02-method.md#5-aspec-c-方法的参数规格)）。参数在寄存器里的排列顺序由 `lambda_body()` 固定算出：

```c
/* codegen.c:4041（节选） */
nregs = ma + mma + oa + ra + pa + ppa + ka + kd + ba;
/*      必选  解构  可选  rest post 解构  kw   kwrest block */
```

即：

```
R0        self
R1..      必选参数（多重赋值参数会占多个槽）
         可选参数（默认值由方法体开头的 JMP + 赋值序列填充）
         rest（*args，Array）
         后置参数（a, *r, b 里的 b）
         关键字（ka 个）+ **kw（kd 个）
         &blk
之后      局部变量（nlocals 之外的部分）
```

`OP_ENTER` 在运行期由 `vm_op_enter()`（`src/vm.c:2968`）执行：把调用方压进 `regs[1..]` 的实参**按形参布局重新搬运**，补 `nil`、打包 rest、拆 kwargs。

**可选参数的默认值不是"由 OP_ENTER 调用"，而是由它跳过。** 编译器给每个可选参数在参数区开头放一条 3 字节 `JMP`：

```text
def f(a = 1, b = 2)
000 ENTER 0:2:0:0:0:0:0:0   ; m1=0, o=2（OP_ENTER 占 4 字节：1 字节指令 + 3 字节操作数）
004 JMP   -> 013            ; a 的默认值块入口
007 JMP   -> 015            ; b 的默认值块入口
010 JMP   -> 017            ; 全部已给 → 直接进方法体
013 LOADI_1 R1              ; a = 1（未给时执行）
015 LOADI_2 R2              ; b = 2
017 <method body>
```

`vm_op_enter()` 只要 `ci->pc += 已给可选参数个数 * 3`，就自然落在正确的 `JMP` 上——**一个可选参数一条 3 字节跳转，跳过它的默认值初始化**。详见 [06](./06-vm-stack-object.md#5-op_enter参数搬运的唯一入口)。

---

## 4. 发射指令：1 字节操作数 + `EXT` 前缀

```c
/* codegen.c:318 */
genop_1(s, i, a):
  a > 0xff → OP_EXT1, i, a:16
  else     → i, a:8

/* codegen.c:334 */
genop_2(s, i, a, b):
  a>255 && b>255 → OP_EXT3, i, a:16, b:16
  b>255          → OP_EXT2, i, a:8,  b:16
  a>255          → OP_EXT1, i, a:16, b:8
  else           → i, a:8, b:8
```

于是常见指令是 2~3 字节，异常宽的操作数才付出 `EXT` 的额外 1 字节 + 扩展宽度。VM 侧的对应实现是"回到前缀后重新解码"（见 [06 §3](./06-vm-stack-object.md#3-主循环与分派)），所以每条指令体只写一份。

`mrbc --no-ext-ops` 会禁用这套机制（`c->no_ext_ops`），调试编码问题时有用。

---

## 5. 控制流：占位 + 链表回填

`if` / `while` / `case` 在生成时还不知道目标地址，于是：

```c
/* codegen.c:863 */
static uint32_t
genjmp(mrc_codegen_scope *s, mrc_code i, uint32_t pc)
{
  /* 写一条偏移为 0 的跳转，把位置串进 iseq 内的 16 位链 */
  ...
}

/* codegen.c:1421 */
static uint32_t
dispatch(mrc_codegen_scope *s, uint32_t pos0)
{
  if (pos0 == JMPLINK_START) return 0;
  pos1 = pos0 + 2;
  offset = s->pc - pos1;
  if (offset > INT16_MAX) codegen_error(s, "too big jmp offset");
  newpos = (int16_t)PEEK_S(s->iseq+pos0);
  emit_S(s, pos0, (uint16_t)offset);      /* 回填 */
  return newpos ? pos1+newpos : 0;        /* 走链表下一项 */
}

static void
dispatch_linked(mrc_codegen_scope *s, uint32_t pos)   /* 一次性回填整条链 */
```

三条约束由此而来：

1. **跳转偏移是 int16**，单个方法体的 `if/while` 跨度不能超过 ±32KB → `"too big jmp offset"`
2. 链节点就存在**被跳过的 2 字节偏移位**里，不需要额外的补丁表
3. 循环用 `struct loopinfo`（`codegen.c:99`）记录 `next`/`redo`/`break` 三个目标 PC，`break` 在 block 里要跨帧，所以 `LOOP_BLOCK` 类型额外处理

---

## 6. 窥孔融合：编译器里的"顺手优化"

指令流的后处理不存在，融合是**发射时**做的：看上一条指令（`mrc_last_insn()` / `mrc_prev_pc()` / `mrc_decode_insn()`）能否和当前合并。

### 6.1 `def` 的融合（最有效的一条）

```c
/* codegen.c:6216 */
if (cast->receiver == NULL) {
  if (idx <= 0xff) {
    genop_3(s, OP_TDEF, cursp(), sym, idx);      /* TCLASS+METHOD+DEF → TDEF */
  } else {
    genop_1(s, OP_TCLASS, cursp());
    genop_2(s, OP_METHOD, cursp(), idx);
    genop_2(s, OP_DEF, cursp(), sym);
  }
}
else if (idx <= 0xff) {
  genop_3(s, OP_SDEF, cursp(), sym, idx);        /* SCLASS+METHOD+DEF → SDEF */
}
```

省掉一次 `RProc` 分配 + 两次寄存器搬运；超过 255 个嵌套 irep 时回退。

### 6.2 `a[0]` 的融合

```c
/* codegen.c:1400（节选） */
/* GETIDX0 fusion: MOVE dst arr; LOADI_0 dst+1 -> GETIDX0 dst arr */
struct mrc_insn_data data = mrc_last_insn(s);
if (data.insn == OP_LOADI_0 && data.a == dst+1 && addr_pc(s, data.addr) != s->lastlabel) {
  struct mrc_insn_data data0 = mrc_decode_insn(mrc_prev_pc(s, data.addr));
  if (data0.insn == OP_MOVE && data0.a == dst && data0.b != dst) {
    s->pc = addr_pc(s, data0.addr);      /* 回退 pc，改写 */
    genop_2(s, OP_GETIDX0, dst, data0.b);
    return TRUE;
  }
}
```

`GETIDX0` 就是"取下标 0"，`arr[0]` 省掉一次 `LOADI_0`。注意 `s->lastlabel == s->pc` 的检查——**跳转目标处不能回退改写**，否则别的分支会跳进被删掉的指令中间。这类"不要跨 label 优化"的判断在 `no_optimize()`（`codegen.c:630`）里也用到：

```c
return no_optimize(s) || s->lastlabel == s->pc || s->pc == 0 || s->pc == s->lastpc;
```

`mrbc --no-optimize` 关掉全部融合，用来对比"优化前后"的字节码。

---

## 7. irep：`scope_finish()` 收尾成什么

```c
/* codegen.c:1219（节选） */
irep->iseq = mrc_realloc(c, s->iseq, sizeof(mrc_code)*s->pc + catchsize);
s->iseq = NULL;
irep->ilen = s->pc;
if (0 < irep->clen) memcpy((void*)(irep->iseq + irep->ilen), s->catch_table, catchsize);
irep->pool = simple_realloc(c, s->pool, sizeof(mrc_pool_value)*irep->plen);
irep->syms = simple_realloc(c, s->syms, sizeof(mrc_sym)*irep->slen);
irep->nlocals = s->nlocals;
irep->nregs   = s->nregs;
```

两个细节：

- **指令流与 catch handler 表合在一块内存**里（catch 表紧跟 `iseq + ilen`），这就是 `mrb_irep` 注释里"catch 表放在 iseq 之后，避免结构体膨胀"的由来
- pool / syms 从"只增不减的临时数组"精确 `realloc` 到实际长度；`refcnt` 初始化为 1

`mrb_irep`（VM 侧）字段见 [01 §2](./01-class.md)，与 `mrc_irep` 一一对应；转换靠 dump/reload：

```c
/* mrbgems/mruby-compiler/src/mruby_compat.c:566 附近 */
mrb_generate_code(mrb, p):
  rt.irep = (mrc_irep*)p->tree;
  result = mrb_protect_error(mrb, roundtrip, &rt, &failed);
  /* roundtrip: mrb_codedump(irep) → RITE 二进制 → mrb_read_irep() */
```

**为什么要绕一圈二进制？** 因为 `mrb_read_irep` 是"从磁盘 .mrb 加载 irep"的唯一构造路径，让内存里的 irep 与 .mrb 完全同构，dump 格式的 bug 在开发期就暴露；代价是每次编译多一次序列化（`eval` 也付这个成本）。

---

## 8. 一个完整例子，逐条读

```ruby
# /tmp/x2.rb
a = 1
b = 2
c = a + b
puts c
```

```text
irep 0 nregs=7 nlocals=4 pools=0 syms=1 reps=0 ilen=25
local variable names:
  R1:a  R2:b  R3:c
000 LOADI_1  R1   (1)
002 LOADI_2  R2   (2)
004 MOVE     R4  R1        ; 取 a 到栈顶
007 MOVE     R5  R2        ; 取 b 到栈顶+1
010 ADD      R4  (R5)      ; R4 = R4 + R5，结果写回 R4
012 MOVE     R3  R4        ; 赋给局部变量 c
015 MOVE     R5  R3        ; 取 c 作为实参
018 SSEND    R4  :puts n=1 ; self.puts(c)，结果写 R4
022 RETURN   R4
024 STOP
```

逐点对应前面讲的机制：

- `R1..R3` 是局部变量（`nlocals=4` 含 `self`），`R4..R6` 是表达式临时区，`nregs=7` 是峰值
- `ADD` 只带一个操作数 `R4`，第二个操作数**隐含为 `R5`**（`regs[a+1]`）
- `SSEND` 而不是 `SEND`：接收者是 `self`（隐式），运行期可见性检查可以豁免
- 每行指令 2~3 字节，`ilen=25` 与 `pc` 完全吻合

再对比 `class Foo; def hi; 1; end; end`：

```text
000 LOADNIL  R1          ; base = nil → 用当前 cref 的类
002 GETCONST R2 Object   ; super
005 CLASS    R1 :Foo
008 EXEC     R1 I[0]     ; 进入类体 irep
   I[0]: 000 TDEF R1 :hi I[0]   ; 融合后的方法定义
         004 RETURN R1
011 RETURN   R1
013 STOP
```

`EXEC` 与 `rep`（嵌套 irep）的关系就是"`irep->reps[b]` + `OP_EXEC` 换帧"，与 [01 §3](./01-class.md#3-运行期class-foo--bar-的字节码) 呼应。

---

## 9. 与 YARV 的生成器对照

| | mruby `codegen.c` | CRuby `compile.c` |
|---|---|---|
| 目标机 | 寄存器机（`regs[a]`） | 栈机（push/pop） |
| 寄存器分配 | `sp` 直通，无分配器 | 栈深度即指令语义，无寄存器 |
| 指令宽度 | 1~6 字节 + `EXT` 加宽 | 定长 8 字节 |
| 跳转 | iseq 内 16 位偏移链，`int16` 限制 | 定长 + `iseq` 内 `LABEL` 链表，无 32KB 限制 |
| 参数 | `OP_ENTER` 在**被调方**搬运 | 调用方准备，`iseq` 参数元信息 |
| 融合 | `TDEF/SDEF`、`GETIDX0` 等发射期融合 | `opt_*` 系列指令 + peephole |
| 产物 | `mrc_irep` → dump/reload → `mrb_irep` | `rb_iseq_t`，直接可用 |

## 10. 自查清单

1. `cursp()` 与 `irep->nregs` 的关系是什么？为什么 `nlocals` 限制 255？
2. `a + b` 为什么只编码一个操作数？
3. `OP_EXT1/2/3` 分别在什么条件下发射？VM 如何保证指令体不重复？
4. 跳转回填链存在哪儿？为什么有 `INT16_MAX` 限制？
5. `TDEF` 在什么情况下会退回 `TCLASS+METHOD+DEF`？
6. 为什么 `mrb_generate_code()` 要 dump 再 reload？不这么做会失去什么保证？

上一章：[04 · 解析与 AST](./04-parse-ast.md) ｜ 下一章：[06 · VM、栈与对象](./06-vm-stack-object.md)

<!-- source-index:begin -->

## 源码索引

对照版本：[`mruby/mruby@f601369`](https://github.com/mruby/mruby/tree/f601369)（mruby 4.1.0-dev）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `mrbgems/mruby-compiler/src/codegen.c` | L99、L454、L521、L630 | [查看](https://github.com/mruby/mruby/blob/f601369/mrbgems/mruby-compiler/src/codegen.c#L99) |
| `src/vm.c` | L2968 | [查看](https://github.com/mruby/mruby/blob/f601369/src/vm.c#L2968) |

<!-- source-index:end -->
