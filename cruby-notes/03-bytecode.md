# 第 3 章 · YARV 字节码：指令流、操作数与 dispatch 循环

> 对照源码：**CRuby master**，`ruby 4.1.0dev (2026-11-02T08:40:53Z master e83592ba14)`（本机 `~/src/ruby`）。
> 文中 `insns.def:76`、`vm_exec.c:59` 这类行号均以该 commit 为准。
> 系列导航：[CRuby 源码笔记](./README.md)。上一章 [从源码到字节码：Prism → AST → ISeq](./02-lex-parse-iseq.md) 讲的是"源码怎么变成 ISeq"，
> 本章接着讲"ISeq 里的字节码长什么样、编译期怎么优化、`vm_exec_core` 怎么执行它"。
> 两章对照：上一章的实测跑在 3.3.8 / 3.4.11，本章全部结论来自 4.1.0dev（`e83592ba14`）。

## 本章要回答的问题

1. 一行 Ruby 从 Prism 的 AST 变成 `iseq_encoded`，中间经过哪些 C 函数、在哪一步定下字节码？
2. `iseq_encoded` 到底是一块什么内存？指令和操作数怎么排、`width` 从哪来？
3. `getlocal_WC_0`、`putobject_INT2FIX_1_`、`jump_without_ints` 这些"怪名字"是谁生成的？
4. 反汇编里的 `<calldata!mid:+, argc:1, ARGS_SIMPLE>` 是什么？为什么整个调用信息能塞进一个字？
5. `vm_exec_core` 的 goto 派发、`pc`/`sp`/`ep` 三个寄存器到底怎么工作，`opt_plus` 的快路径失败后怎么"假装没执行过"？
6. 行号、局部变量表、`catch table` 存在哪？`rescue`/`ensure` 是怎么靠一张表落地的？
7. 为什么 JIT 之后 opcode 空间里多了 `trace_*` 和 `zjit_*` 两套指令？

## 读完你会知道

- `rb_iseq_t` → `rb_iseq_constant_body` → `iseq_encoded` 三层结构，以及每层里跟字节码有关的字段；
- 一条指令的编码规则：`[opcode 字][操作数…]`，宽度 = `1 + 操作数个数`，跳转是"相对下一条指令"的偏移；
- `insns.def` 这份 DSL 如何被 `tool/insns2vm.rb` 展开成 `vm.inc`（C 函数体）、`insns_info.inc`（名字/宽度/栈效应）、`vmtc.inc`（地址表）；
- 编译期五道优化（peephole / specialized / operands unification / without_ints / block loop），以及它们各自能关掉验证；
- `CALL_DATA` 的内联缓存三元组（`ci`、`cc`、常量/ivar 缓存），`ci` 的位域打包；
- `vm_exec_core` 的 direct-threaded 派发、`GET_OPERAND`/`ADD_PC`/`JUMP` 三个宏，以及 `getlocal`、`opt_plus`、`send`、`leave` 的完整执行路径；
- 元数据三件套：`local_table`、`insns_info`+`positions`、`catch_table`；
- trace/ZJIT 变体指令与 `YARB` 二进制格式的边界。

---

## 3.1 先看三段真实字节码

反汇编用 `--dump=insns`（等价于 `RubyVM::InstructionSequence#disasm`）。先编译三个方法：

```bash
cat > /tmp/bc1.rb <<'EOF'
def add(a, b)
  a + b
end

def sum(n)
  s = 0
  i = 0
  while i < n
    s += i
    i += 1
  end
  s
end

def pick(x)
  if x > 10
    :big
  else
    :small
  end
end
EOF
./ruby --dump=insns /tmp/bc1.rb
```

真实输出（节选）：

```
== disasm: #<ISeq:add@/tmp/bc1.rb:1 (1,0)-(3,3)>
local table (size: 2, argc: 2 [opts: 0, rest: -1, post: 0, block: -1, kw: -1@-1, kwrest: -1])
[ 2] a@0<Arg>   [ 1] b@1<Arg>
0000 getlocal_WC_0                          a@0                       (   2)[LiCa]
0002 getlocal_WC_0                          b@1
0004 opt_plus                               <calldata!mid:+, argc:1, ARGS_SIMPLE>[CcCr]
0006 leave                                                            (   3)[Re]
```

```
== disasm: #<ISeq:sum@/tmp/bc1.rb:5 (5,0)-(13,3)>
0000 putobject_INT2FIX_0_                                             (   6)[LiCa]
0001 setlocal_WC_0                          s@1
0003 putobject_INT2FIX_0_                                             (   7)[Li]
0004 setlocal_WC_0                          i@2
0006 jump                                   27                        (   8)[Li]
0008 putnil
0009 pop
0010 jump                                   27
0012 getlocal_WC_0                          s@1                       (   9)[Li]
0014 getlocal_WC_0                          i@2
0016 opt_plus                               <calldata!mid:+, argc:1, ARGS_SIMPLE>[CcCr]
0018 setlocal_WC_0                          s@1
0020 getlocal_WC_0                          i@2                       (  10)[Li]
0022 putobject_INT2FIX_1_
0023 opt_plus                               <calldata!mid:+, argc:1, ARGS_SIMPLE>[CcCr]
0025 setlocal_WC_0                          i@2
0027 getlocal_WC_0                          i@2                       (   8)
0029 getlocal_WC_0                          n@0
0031 opt_lt                                 <calldata!mid:<, argc:1, ARGS_SIMPLE>[CcCr]
0033 branchif                               12
0035 putnil
0036 pop
0037 getlocal_WC_0                          s@1                       (  12)[Li]
0039 leave                                                            (  13)[Re]
```

```
== disasm: #<ISeq:pick@/tmp/bc1.rb:15 (15,0)-(21,3)>
0000 getlocal_WC_0                          x@0                       (  16)[LiCa]
0002 putobject                              10
0004 opt_gt                                 <calldata!mid:>, argc:1, ARGS_SIMPLE>[CcCr]
0006 branchunless                           11
0008 putobject                              :big                      (  17)[Li]
0010 leave                                                            (  21)[Re]
0011 putobject                              :small                    (  19)[Li]
0013 leave                                                            (  21)[Re]
```

这些输出里有五个必须先拆开的约定：

1. **第一列是字偏移，不是字节偏移**。`pc` 是 `const VALUE *`，所以 `0000 → 0002 → 0004 → 0006` 表示 `getlocal_WC_0` 占 2 个字、`opt_plus` 占 2 个字（1 个指令字 + 1 个 `CALL_DATA` 指针）。
2. **`getlocal_WC_0 a@0` 的 `a@0` 是"局部变量下标"**，不是栈偏移；编码里存的是 `0 + VM_ENV_DATA_SIZE`（见 §3.2.5）。
3. **`branchif 12` 打印的是"目标绝对位置"，不是编码原值**。这条指令在 `0033`、宽度 2，编码里存的是 `12 - (33 + 2) = -23`；反汇编为了好读，把它折算成 `pos + len + op = 12` 再打印（`iseq.c:2696-2698`）。执行时 `JUMP(dst)` 用的是**原值**：`pc += width; pc += dst`。所以同一个数字在两处含义不同，后文 §3.2.4 会把两段代码摆在一起对照。
4. **行号与事件**：`(   9)[LiCa]` 是"这一条指令对应的源码行"和 trace 事件（`Li`=LINE、`Ca`=CALL、`Re`=RETURN、`Cc`=C_CALL、`Cr`=C_RETURN、`Bc`/`Br`=block call/return、`Rs`=RESCUE）。`[CcCr]` 不是"call cache"，是 `RUBY_EVENT_C_CALL|C_RETURN`（`iseq.c:2926-2946`）。
5. **`putobject_INT2FIX_0_` 没有操作数**：`0`/`1` 两个高频常量被编译成了独立指令（宽度 1），这是编译期"操作数合一"的结果（§3.4.4）。

再看异常与 `case`：

```bash
cat > /tmp/bc2.rb <<'EOF'
def safe_div(a, b)
  a / b
rescue ZeroDivisionError => e
  e.message
ensure
  :done
end

def klass(x)
  case x
  when 1, 2 then :small
  when String then :str
  else :other
  end
end
EOF
./ruby --dump=insns /tmp/bc2.rb
```

```
== disasm: #<ISeq:safe_div@/tmp/bc2.rb:1 (1,0)-(7,3)>
== catch table
| catch type: rescue st: 0000 ed: 0006 sp: 0000 cont: 0007
| == disasm: #<ISeq:rescue in safe_div@/tmp/bc2.rb:3 (3,0)-(4,11)>
| 0000 getlocal_WC_0                          "$!"@0
| 0002 opt_getconstant_path                   <ic:0 ZeroDivisionError>
| 0004 checkmatch                             3
| 0006 branchunless                           17
| ...
| 0017 getlocal_WC_0                          "$!"@0
| 0019 throw                                  0
| catch type: retry  st: 0006 ed: 0007 sp: 0000 cont: 0000
| catch type: ensure st: 0000 ed: 0007 sp: 0001 cont: 0008
| == disasm: #<ISeq:ensure in safe_div@/tmp/bc2.rb:6 (6,2)-(6,7)>
| 0000 getlocal_WC_0                          "$!"@0
| 0002 throw                                  0
|------------------------------------------------------------------------
local table (size: 3, argc: 2 [opts: 0, rest: -1, post: 0, block: -1, kw: -1@-1, kwrest: -1])
[ 3] a@0<Arg>   [ 2] b@1<Arg>   [ 1] e@2
0000 getlocal_WC_0                          a@0                       (   2)[LiCa]
0002 getlocal_WC_0                          b@1
0004 opt_div                                <calldata!mid:/, argc:1, ARGS_SIMPLE>[CcCr]
0006 nop                                                              (   1)
0007 nop
0008 leave                                                            (   7)[LiRe]
```

`case` 这里没有 `opt_case_dispatch`，而是三条 `===`：Prism 前端会把"全是字面量"的 `when` 收进一个 `cdhash`，编译成一次 `opt_case_dispatch`；但**只要有一个 `when` 不是字面量**（本例的 `when String`），整条优化就放弃（`prism_compile.c:7645` 的 `pm_compile_case_node_dispatch` 返回 `Qundef`），退回逐条 `===`。

到这里可以画出一次编译的产物：

| 产物 | 存在哪 | 作用 |
|---|---|---|
| 指令流（字数组） | `ISEQ_BODY(iseq)->iseq_encoded` | 真正执行的内容 |
| 指令宽度/操作数类型 | `insns_info.inc` 的 `rb_vm_insn_len_info[]` / `rb_vm_insn_op_offset[]` | 反汇编、GC、JIT 共用 |
| 局部变量表 | `body->local_table`（`ID *`） | `getlocal` 的下标 → 名字 |
| 参数描述 | `body->param` | 参数/opt/rest/kw/block 的布局 |
| 行号/事件 | `body->insns_info` + `positions` | 回溯源码、trace、覆盖率 |
| 异常表 | `body->catch_table` | `rescue`/`ensure`/`retry`/`break` |
| 内联缓存 | `body->is_entries`、`body->call_data` | 常量/ivar/方法调用加速 |

---

## 3.2 数据结构：`iseq_encoded` 是一块 `VALUE` 数组

### 3.2.1 三层结构

```c
/* vm_core.h:610-618（节选） */
struct rb_iseq_struct {
    VALUE flags;                          /* 1: GC 头 + ISEQ_TRANSLATED 等标志 */
    struct rb_iseq_constant_body *body;   /* 2: 真正的"常数体" */
    union {                               /* 3,4: 编译期/运行期复用 */
        struct iseq_compile_data *compile_data;
        struct { VALUE obj; int index; } loader;
        struct { unsigned int local_hooks_cnt; rb_event_flag_t global_trace_events; } exec;
    } aux;
};
```

`body` 里跟字节码直接相关的字段（`vm_core.h:440-600`）：

```c
/* vm_core.h:440（节选） */
struct rb_iseq_constant_body {
    enum rb_iseq_type type;      /* :top/:method/:block/:class/:rescue/:ensure/... */
    unsigned int iseq_size;      /* 指令流总字数（不是指令条数） */
    VALUE *iseq_encoded;         /* 编码后的指令 + 操作数 */
    struct rb_iseq_parameters param;      /* 参数布局 + opt_table */
    rb_iseq_location_t location;
    struct { const struct iseq_insn_info_entry *body; ... unsigned int size; } insns_info;
    const ID *local_table;       /* 局部变量名（下标 → ID） */
    struct iseq_catch_table *catch_table;
    const struct rb_iseq_struct *parent_iseq;
    struct rb_iseq_struct *local_iseq;
    union iseq_inline_storage_entry *is_entries; /* IC / IVC / ICVARC / ISE */
    struct rb_call_data *call_data;              /* CALL_DATA 数组 */
    unsigned int local_table_size, ic_size, ise_size, ivc_size, icvarc_size, ci_size;
    unsigned int stack_max;      /* 栈溢出检查用的最大深度 */
    bool prism;                  /* 是否由 Prism 前端生成 */
    union { iseq_bits_t *list; iseq_bits_t single; } mark_bits; /* 指令流里哪些槽是 VALUE */
};
```

注意 `iseq_size` 是**字数**：`add` 的指令流是 `2+2+2+1 = 7` 个字（`getlocal_WC_0` 2、`getlocal_WC_0` 2、`opt_plus` 2、`leave` 1）。

### 3.2.2 指令 = 1 个 opcode 字 + N 个操作数字

宽度规则在生成器里只有一行（`tool/ruby_vm/models/bare_instruction.rb:66-68`）：

```ruby
def width
  return 1 + operands.size
end
```

所以：

| 指令 | 操作数 | 宽度 | 反汇编里看到的形态 |
|---|---|---|---|
| `leave` / `nop` | 0 | 1 | `leave` |
| `putobject` | 1 (`VALUE`) | 2 | `putobject 10` |
| `getlocal` | 2 (`LINDEX`, `NUM`) | 3 | `getlocal a@0, 0` |
| `getlocal_WC_0` | 1 (`LINDEX`) | 2 | `getlocal_WC_0 a@0` |
| `branchif` | 1 (`OFFSET`) | 2 | `branchif 12` |
| `opt_plus` / `opt_lt` | 1 (`CALL_DATA`) | 2 | `opt_plus <calldata!...>` |

反汇编里那串 `<calldata!...>` 就是 `opt_plus` 唯一的操作数。

操作数类型只有 15 种（`insns_info.inc:43-58`）：

```c
/* insns_info.inc:41（auto-generated） */
enum ruby_insn_type_chars {
    TS_VARIABLE = '.', TS_CALLDATA = 'C', TS_CDHASH = 'H', TS_IC = 'K',
    TS_IVC = 'A', TS_ICVARC = 'J', TS_ID = 'I', TS_ISE = 'T', TS_ISEQ = 'S',
    TS_OFFSET = 'O', TS_VALUE = 'V', TS_LINDEX = 'L', TS_FUNCPTR = 'F',
    TS_NUM = 'N', TS_BUILTIN = 'R',
};
```

### 3.2.3 编译期怎么把操作数写进 `VALUE` 数组

`compile.c` 里先算 `fix_sp_depth` 与 label 位置，再分配 `generated_iseq`，然后按操作数类型逐类编码（`compile.c:2695-2990`，节选）：

```c
/* compile.c:2849-2960（节选，行号见每行注释） */
generated_iseq[code_index] = insn;            /* :2849 第 0 个字：opcode */
types = insn_op_types(insn);
len   = insn_len(insn);
for (j = 0; types[j]; j++) {
    switch (types[j]) {
      case TS_OFFSET: {                        /* :2858 跳转目标 */
        LABEL *lobj = (LABEL *)operands[j];
        generated_iseq[code_index + 1 + j] = lobj->position - (code_index + len);
        break;
      }
      case TS_LINDEX:
      case TS_NUM:
        generated_iseq[code_index + 1 + j] = FIX2INT(operands[j]);
        break;
      case TS_ID:                              /* :2954 */
        generated_iseq[code_index + 1 + j] = SYM2ID(operands[j]);
        break;
      case TS_IC: {                            /* :2898 常量内联缓存 */
        unsigned int ic_index = ISEQ_COMPILE_DATA(iseq)->ic_index++;
        IC ic = &ISEQ_IS_ENTRY_START(body, type)[ic_index].ic_cache;
        ic->segments = array_to_idlist(operands[j]);
        generated_iseq[code_index + 1 + j] = (VALUE)ic;
        break;
      }
      case TS_CALLDATA: {                      /* :2944 */
        const struct rb_callinfo *source_ci = operands[j];
        struct rb_call_data *cd = &body->call_data[ci_index++];
        cd->ci = source_ci;
        cd->cc = vm_cc_empty();
        generated_iseq[code_index + 1 + j] = (VALUE)cd;
        break;
      }
      /* TS_ISEQ / TS_VALUE：写 VALUE，并把槽位记进 mark_bits 供 GC 扫描 */
    }
}
```

三个要点：

1. **跳转存的是相对偏移**：`lobj->position - (code_index + len)`，基准是"下一条指令"。执行时 `JUMP(dst)` 直接 `pc += dst`，不需要知道自己的绝对位置。
2. **多数操作数是"立即数"**：`LINDEX`/`NUM` 存 `FIX2INT`，`ID` 存 `SYM2ID`，`ISEQ`/`VALUE` 存原始 `VALUE` 并登记到 `mark_bits`（GC 据此知道指令流里哪些槽要扫）。
3. **内联缓存存指针**：`IC`/`IVC`/`ICVARC`/`ISE` 都写 `is_entries + i` 的地址，`CALL_DATA` 写 `call_data + i` 的地址。所以字节码里"操作数"既可能是立即数，也可能是一个指针；解码时必须看 `insn_op_types`。

### 3.2.4 反汇编为什么把跳转打印成绝对位置

```c
/* iseq.c:2696-2698 */
case TS_OFFSET:		/* LONG */
    ret = rb_sprintf("%"PRIdVALUE, (VALUE)(pos + len + op));
    break;
```

`op` 是编码里的相对值，`pos + len + op` 才是目标位置。所以 `branchif 12` 里的 `12` 是**已经折算过的绝对位置**，编码里的原始值是 `12 - (33 + 2) = -23`。

### 3.2.5 局部变量下标为什么是 `k + 3`

`getlocal` 的执行体只有一行（`insns.def:76-88`）：

```c
/* insns.def:76 */
DEFINE_INSN
getlocal
(lindex_t idx, rb_num_t level)
()
(VALUE val)
{
    val = *(vm_get_ep(GET_EP(), level) - idx);
    RB_DEBUG_COUNTER_INC(lvar_get);
    (void)RB_DEBUG_COUNTER_INC_IF(lvar_get_dynamic, level > 0);
}
```

`idx` 不是"第几个局部变量"，而是 **ep 的负偏移**。`vm_core.h:1527-1534` 定义了环境指针的布局：

```c
#define VM_ENV_DATA_SIZE             ( 3)
#define VM_ENV_DATA_INDEX_ME_CREF    (-2) /* ep[-2] */
#define VM_ENV_DATA_INDEX_SPECVAL    (-1) /* ep[-1] */
#define VM_ENV_DATA_INDEX_FLAGS      ( 0) /* ep[ 0] */
#define VM_ENV_DATA_INDEX_ENV        ( 1) /* ep[ 1] */
#define VM_ENV_INDEX_LAST_LVAR       (-VM_ENV_DATA_SIZE)
```

即 `ep[0]` 放 flags、`ep[-1]` 放 specval（block/prev ep）、`ep[-2]` 放 me/cref，第一个局部变量在 `ep[-3]`。所以编码时 `idx = 局部下标 + 3`，解码时 `ep - idx` 正好落在局部变量上。反汇编再用 `op - VM_ENV_DATA_SIZE` 还原成 `a@0`（`iseq.c:2728-2739`）：

```c
/* iseq.c:2728 */
case TS_LINDEX: {
    int level;
    if (types[op_no+1] == TS_NUM && pnop) {
        ret = local_var_name(iseq, *pnop, op - VM_ENV_DATA_SIZE);
    }
    else if ((level = rb_insn_unified_local_var_level(insn)) >= 0) {
        ret = local_var_name(iseq, (VALUE)level, op - VM_ENV_DATA_SIZE);
    }
```

这解释了两件事：为什么 `getlocal a@0` 的 `a@0` 是 0，而 `to_a` 里看到的是 `[:getlocal_WC_0, 3]`；以及为什么 `getlocal_WC_0`（level 恒为 0）不需要第二个操作数——level 由指令本身编码了。

### 3.2.6 运行期：`iseq_encoded` 里其实是指令地址

编译完的 `iseq_encoded` 存的是数字 opcode，但在 `iseq_setup` 的最后一步会被**整体替换成 label 地址**（`compile.c:1016-1036`）：

```c
/* compile.c:1016 */
static int
rb_iseq_translate_threaded_code(rb_iseq_t *iseq)
{
#if OPT_DIRECT_THREADED_CODE || OPT_CALL_THREADED_CODE
    const void * const *table = rb_vm_get_insns_address_table();
    VALUE *encoded = (VALUE *)ISEQ_BODY(iseq)->iseq_encoded;

    for (i = 0; i < ISEQ_BODY(iseq)->iseq_size; /* */ ) {
        int insn = (int)ISEQ_BODY(iseq)->iseq_encoded[i];
        int len = insn_len(insn);
        encoded[i] = (VALUE)table[insn];   /* 数字 → 标签地址 */
        i += len;
    }
#endif
    FL_SET((VALUE)iseq, ISEQ_TRANSLATED);
```

于是执行时 `GET_CURRENT_INSN()` 拿到的直接是 label 地址，`goto *` 跳过去就行（direct threaded code，§3.6）。要反汇编或做 JIT 时，再用 `rb_iseq_original_iseq` 把地址翻译回数字（`compile.c:1041-1060`）：

```c
/* compile.c:1041（节选） */
original_code = ALLOC_N(VALUE, ISEQ_BODY(iseq)->iseq_size);
MEMCPY(original_code, ISEQ_BODY(iseq)->iseq_encoded, VALUE, ISEQ_BODY(iseq)->iseq_size);
for (i = 0; i < ISEQ_BODY(iseq)->iseq_size; /* */ ) {
    const void *addr = (const void *)original_code[i];
    const int insn = rb_vm_insn_addr2insn(addr);
    original_code[i] = insn;
    i += insn_len(insn);
}
```

`rb_vm_insn_addr2insn` 靠一张 `encoded_insn_data` 哈希表（地址 → 指令元数据）反查（`iseq.c:4099-4110`）。这就是为什么 `RubyVM::InstructionSequence#to_a` 这种"冷路径"能拿到数字 opcode，而热路径完全不用数字。

### 3.2.7 程序是怎么存的：宏观是树，微观是数组

先给结论，四种视图各是什么形状：

| 视图 | 形状 | 节点之间怎么连 | 代码序列长什么样 |
|---|---|---|---|
| AST | 树 | `node->child` 指针 | 没有（纯语法结构） |
| 内存里的 ISeq | **树**（严格说是去重后的 DAG） | `parent_iseq`/`local_iseq` 指针、`TS_ISEQ` 操作数、`catch_table[i].iseq` | 每个节点一条**扁平 `VALUE[]`** |
| `RubyVM::InstructionSequence#to_a` | 嵌套数组（树） | 子 iseq 直接嵌在父数组的第 12/13 项里 | 每层一个扁平 insns 数组 |
| `to_binary`（`YARB`） | 扁平 arena + 索引 | `parent_iseq_index`、catch 表的 `iseq_index` | `bytecode_offset` + `bytecode_size` 指向一块连续字节 |

#### ① ISeq 树

实测 `def outer; 3.times { |i| i + 1 }; rescue; nil; end` 的节点关系：

```text
<compiled> (type=top)
└── outer (type=method)               ← definemethod 的 ISEQ 操作数
    ├── rescue in outer (type=rescue) ← catch_table[0].iseq
    └── block in outer (type=block)   ← send 的 blockiseq 操作数
```

注意这棵树**没有显式的 children 数组**。`each_child` 是遍历指令流找 `TS_ISEQ` 操作数，再把 catch 表里的续体加进来（`iseq.c:3229-3273`）：

```c
/* iseq.c:3251-3272（节选） */
for (i = 0; i < body->iseq_size;) {
    VALUE insn = code[i];
    int len = insn_len(insn);
    const char *types = insn_op_types(insn);
    for (j = 0; types[j]; j++) {
        switch (types[j]) {
          case TS_ISEQ:
            child = (const rb_iseq_t *)code[i + j + 1];  /* 子 iseq 指针 */
            ...
        }
    }
    i += len;                                            /* 按宽度跳整条指令 */
}
```

#### ② 一个节点内部：扁平数组

```text
rb_iseq_t (T_IMEMO)
└── body: rb_iseq_constant_body
    ├── iseq_encoded: VALUE* ──┐   （iseq_size 个字）
    │                          ▼
    │   [ getlocal_WC_0 | 3 ][ putobject | 3 ][ send | →CALL_DATA | →block iseq ][ leave ]
    │      opcode│操作数        opcode│操作数      opcode│指针操作数…
    ├── local_table: ID[]                     （a@0 这类名字）
    ├── insns_info + positions                （行号/事件）
    ├── catch_table → [ rescue: iseq=子节点, start, end, cont, sp ]
    └── parent_iseq / local_iseq / mandatory_only_iseq → 其它节点
```

运行期这张表的 **opcode 槽**已经被换成 label 地址（§3.2.6），操作数仍在原位——"数组"这个形状在运行期不变，变的只是第 0 个字的含义。

#### ③ `to_a`：树形视图（嵌套数组）

```text
[ "YARVInstructionSequence/SimpleDataFormat", 4, 1, 1,
  {arg_size:, local_size:, stack_max:, …},      # 4  misc
  "outer", path, abs_path, first_lineno,        # 5-8
  :method,                                      # 9  type
  [...],                                        # 10 locals
  {},                                           # 11 params
  [ [:rescue, <子 iseq 的完整嵌套数组>, …] ],   # 12 catch_table —— 嵌套
  [ <pos>, :RUBY_EVENT_LINE,
    [:send, {mid: :times, …}, <子 iseq 嵌套数组>], … ]   # 13 insns —— 嵌套
]
```

子 iseq 在 `TS_ISEQ` 操作数（`iseq.c:3669`）和 catch 表（`:3785`）两个地方被递归序列化成**嵌套数组**，所以 `to_a` 是"每层扁平、层与层嵌套"。

#### ④ `to_binary`（`YARB`）：扁平 arena + 索引

```text
YARB header (magic/version/iseq_list_offset/size/object_list_offset…)
├── iseq_list: [ off0, off1, off2, … ]            ← 偏移数组，不是指针
├── iseq #0:  parent_index=-1, local_index=0, bytecode_offset, bytecode_size, …
├── iseq #1:  parent_index=0,  …                  ← 例如 "outer"
├── iseq #k:  parent_index=1,  …                  ← 例如 "block in outer"
├── iseq #m:  parent_index=1,  …                  ← 例如 "rescue in outer"
└── object table: 常量/字符串/符号（去重）
```

文件里不能存指针，所以全部写成整数下标：`parent_iseq`/`local_iseq`/`mandatory_only_iseq` 是索引（`compile.c:13970-13975`），catch 表存 `iseq_index`（`:13705`），`iseq_list` 本身是一串 offset（`:14357`）；装载时按 `aux.loader.index` 反查（`:15213`）。序列化还会用 `iseq_table` 去重（`compile.c:13048`），所以严格说内存里的结构是**去重后的 DAG**，只是父指针让它看起来像树。另外 `iseq_list` 的顺序由 `st_table` 迭代决定，**不保证**与源码/发现顺序一致——图里的 `#k`/`#m` 只是示意。

#### 为什么是"树 + 数组"，而不是"字节码树"

- **GC 能扫**：只有 `VALUE[]` 里少数槽是对象，`mark_bits` 把它们标出来（`iseq.c:389-400`），GC 按位扫，不需要理解指令语义；
- **派发快**：`pc` 每次只加 `width`，指令与操作数在同一块内存里，缓存友好；
- **序列化能去重**：`iseq_table` 按对象指针去重，同一个子 iseq 只存一份；真做成"指令树"的话，共享与增量加载都会难做。

代价是结构信息在编译期就丢了：`if`/`while`/`case` 只剩 `jump`/`branchif`/`opt_case_dispatch` 的偏移，**无法从字节码还原出 AST**——这是 `to_a` 不能当反编译器用的根本原因。

---

## 3.3 指令从哪来：`insns.def` → `insns2vm.rb` → `vm.inc`

### 3.3.1 `insns.def` 的四段式

每条指令是一段 DSL：名字、操作数、弹栈、压栈、属性注释、C 函数体。

```c
/* insns.def:854-872（send，节选） */
DEFINE_INSN
send
(CALL_DATA cd, ISEQ blockiseq)   /* 操作数（决定宽度与 TS_* 编码） */
(...)                            /* 弹栈：... 表示可变 */
(VALUE val)                      /* 压栈 */
// attr bool zjit_profile = true;
// attr rb_snum_t sp_inc = sp_inc_of_sendish(cd->ci);
{
    VALUE bh = vm_caller_setup_arg_block(ec, GET_CFP(), cd->ci, blockiseq, false);
    val = vm_sendish(ec, GET_CFP(), cd, bh, mexp_search_method);
    JIT_EXEC(ec, val);

    if (UNDEF_P(val)) {           /* JIT 接手了：当前帧已换，重新取寄存器 */
        RESTORE_REGS();
        NEXT_INSN();
    }
}
```

### 3.3.2 生成物

`tool/insns2vm.rb` 把 `insns.def` 展开成五份 `.inc`：

| 生成文件 | 内容 | 读者 |
|---|---|---|
| `insns.inc` | `enum ruby_vminsn_type`（113 条 bare + 113 条 trace + 33 条 zjit） | 全工程 |
| `vm.inc` | 每条指令展开后的 C 函数体 `INSN_ENTRY(x){...}` | `vm_exec.c` |
| `insns_info.inc` | 名字、宽度 `rb_vm_insn_len_info[]`、操作数类型偏移、`sp_inc` | 反汇编、GC、JIT |
| `vmtc.inc` | `insns_address_table[]`（label 地址表） | 派发与 `translate_threaded_code` |
| `optinsn.inc` | 操作数合一规则（`getlocal` → `getlocal_WC_0` 等） | `iseq_optimize` |

### 3.3.3 一条 `getlocal` 的展开

`insns.def` 里的四行执行体，展开后变成 `vm.inc` 里近 40 行（`vm.inc:66-101`，节选）：

```c
/* vm.inc:66（auto-generated） */
INSN_ENTRY(getlocal)
{
    START_OF_ORIGINAL_INSN(getlocal);
    DEBUG_ENTER_INSN("getlocal");

    lindex_t idx = (lindex_t)GET_OPERAND(1);      /* 操作数从 PC 相对位置直接读 */
    rb_num_t level = (rb_num_t)GET_OPERAND(2);
    VALUE val;

    ADD_PC(INSN_ATTR(width));                     /* pc += 3 */
    SETUP_CANARY(leaf);
    COLLECT_USAGE_INSN(INSN_ATTR(bin));
    ...
    /* ### Here we do the instruction body. ### */
    {
        val = *(vm_get_ep(GET_EP(), level) - idx);
    }

    CHECK_VM_STACK_OVERFLOW_FOR_INSN(VM_REG_CFP, INSN_ATTR(retn));
    INC_SP(INSN_ATTR(sp_inc));                    /* sp += 1 */
    TOPN(0) = val;                                /* 结果写到新栈顶 */
    ...
    END_INSN(getlocal);                           /* 派发下一条 */
}
```

这段展开里有四个信息量很大的细节：

- `GET_OPERAND(n)` 就是 `GET_PC()[n]`（`vm_insnhelper.h:98`），没有独立的"解码器"；
- `width` 由生成器算好（`1 + operands.size`），`ADD_PC(width)` 一次跨过整条指令；
- `sp_inc` 来自 `insns.def` 的 `// attr`，没有写就按"压栈数 − 弹栈数"推导；`iseq_set_sequence` 里用它累加出 `stack_max`；
- `SETUP_CANARY`/`CHECK_CANARY` 只在 `RUBY_DEBUG` 或特定构建里生效，用来抓"指令写坏了栈"。

### 3.3.4 属性是编译期契约

`// attr` 那几行不是注释摆设，它们被解析成 C 表达式，参与三件事：

| 属性 | 作用 |
|---|---|
| `leaf` | 该指令不调用 Ruby 方法/不分配（GC 安全点优化） |
| `handles_sp` | 指令自己管理 sp（如 `send`、`leave`），`vm.inc` 会跳过通用的 sp 调整 |
| `sp_inc` / `comptime_sp_inc` | 编译期算 `stack_max`，运行期调 sp |
| `zjit_profile` | ZJIT 是否需要为该指令生成 profiling 钩子 |

---

## 3.4 编译：Prism → 链表 → 字节码

### 3.4.1 前端是 Prism

Ruby 3.4 起 Prism 是默认解析器。编译入口是 `prism_compile.c` 的 `pm_iseq_compile_node`（`prism_compile.c:10691`），它把所有节点丢给 `pm_compile_node`（`:8809`）递归处理。每个节点翻译成若干条 `INSN`，通过宏挂到链表上：

```c
/* prism_compile.c:30-46（节选） */
#define PUSH_INSN(seq, location, insn) \
    ADD_ELEM((seq), (LINK_ELEMENT *) new_insn_body(iseq, (int)(location).line, \
              (int)(location).node_id, BIN(insn), 0))
#define PUSH_INSN1(seq, location, insn, op1) \
    ADD_ELEM((seq), (LINK_ELEMENT *) new_insn_body(iseq, (int)(location).line, \
              (int)(location).node_id, BIN(insn), 1, (VALUE)(op1)))
#define PUSH_LABEL(seq, label)  ADD_ELEM((seq), (LINK_ELEMENT *)(label))
```

`INSN` 是链表元素，操作数先以 Ruby 对象形式挂在上面（`compile.c:90-101`）：

```c
/* compile.c:90 */
typedef struct iseq_insn_data {
    LINK_ELEMENT link;
    enum ruby_vminsn_type insn_id;
    int operand_size;
    int sc_state;
    VALUE *operands;
    struct { int line_no; int node_id; rb_event_flag_t events; } insn_info;
} INSN;
```

### 3.4.2 一个 `while` 的链表长什么样

`pm_compile_loop`（`prism_compile.c:1218`）里先建四个标签（next/redo/break/end），再按固定模板插入指令和标签：

```c
/* prism_compile.c:1226-1255（节选） */
LABEL *next_label  = ISEQ_COMPILE_DATA(iseq)->start_label = NEW_LABEL(location.line);
LABEL *redo_label  = ISEQ_COMPILE_DATA(iseq)->redo_label  = NEW_LABEL(location.line);
LABEL *break_label = ISEQ_COMPILE_DATA(iseq)->end_label   = NEW_LABEL(location.line);
...
PUSH_INSNL(ret, location, jump, next_label);   /* 先跳到条件判断 */
PUSH_LABEL(ret, adjust_label);
PUSH_INSN(ret, location, putnil);
PUSH_LABEL(ret, next_catch_label);
PUSH_INSN(ret, location, pop);
PUSH_INSNL(ret, location, jump, next_label);
PUSH_LABEL(ret, redo_label);
...
```

这解释了三段反汇编里的怪现象：`sum` 开头是 `jump 27`、`0008 putnil; pop; jump 27`——它们是 `while` 的"条件在前、体在后"模板 + `redo`/`break` 的 catch 入口留下的痕迹（`putnil/pop` 对应 `adjust_label` 的栈平衡）。后面 peephole 能删掉一部分无用 `jump`，但在有事件/标签引用时会保留。

### 3.4.3 `iseq_setup_insn`：五道优化

链表建好后，`iseq_setup_insn`（`compile.c:1699`）依次跑：

```c
/* compile.c:1699-1730（节选） */
iseq_optimize(iseq, anchor);
if (ISEQ_COMPILE_DATA(iseq)->option->instructions_unification) {
    iseq_insns_unification(iseq, anchor);
}
iseq_insert_nop_between_end_and_cont(iseq);
```

`iseq_optimize`（`compile.c:4649-4762`）内部再按选项分派：

| 优化 | 开关（默认） | 做什么 | 关掉后能看到 |
|---|---|---|---|
| peephole | `peephole_optimization`（on） | 删 `jump→jump`、`jump→leave`、if/jump 反转、不可达块 | 多出无用的 `jump`/`putnil` |
| specialized | `specialized_instruction`（on） | `send` → `opt_plus`/`opt_lt`/…；`send` → `opt_send_without_block` | 变回 `send` |
| operands unification | `operands_unification`（on） | `getlocal(x,0)` → `getlocal_WC_0`；`putobject 0/1` → `putobject_INT2FIX_0_/1_` | 变回 3 字/2 字的通用形式 |
| without_ints | 仅 builtin iseq | `jump` → `jump_without_ints`（免中断检查） | 用户代码里看不到 |
| block 首 `nop` | 仅 block iseq | 块首的 `nop` 若没有跳转目标就删掉（`nop` 用来触发 block 入口 trace） | 用户代码里看不到 |

peephole 的规则直接写在注释里（`compile.c:3571-3650`，节选）：

```c
/* compile.c:3583-3592 */
if (diobj == niobj) {
    /*   jump LABEL
     *  LABEL:
     * =>
     *   LABEL:        */
    unref_destination(iobj, 0);
    ELEM_REMOVE(&iobj->link);
```

```c
/* compile.c:3613-3630 */
else if (IS_INSN_ID(diobj, leave)) {
    /*  jump LABEL ... LABEL: leave  =>  leave ... LABEL: leave  */
    unref_destination(iobj, 0);
    iobj->insn_id = BIN(leave);
```

operands unification 的规则表是 `defs/opt_operand.def`：

```
getlocal *, 0
getlocal *, 1
setlocal *, 0
setlocal *, 1

putobject INT2FIX(0)
putobject INT2FIX(1)
```

生成器把它们展开成 `optinsn.inc` 里的 `switch`（`optinsn.inc:45-105`，节选）：

```c
/* optinsn.inc:45-105（auto-generated） */
case BIN(getlocal):
    if (op[1] == LONG2NUM(0)) {
        iobj->insn_id = BIN(getlocal_WC_0);
        iobj->operand_size = 1;
        break;
    }
    if (op[1] == LONG2NUM(1)) {
        iobj->insn_id = BIN(getlocal_WC_1);
        iobj->operand_size = 1;
        break;
    }
```

**实验：关掉三个选项看差异**（真实输出）：

```ruby
RubyVM::InstructionSequence.compile_option = { operands_unification: false }
puts RubyVM::InstructionSequence.compile("def f(a) = a + 1").disasm
# 0000 getlocal       a@0, 0      （3 字，带 level）
# 0003 putobject      1           （2 字）
# 0005 opt_plus       <calldata!mid:+, argc:1, ARGS_SIMPLE>

RubyVM::InstructionSequence.compile_option = { specialized_instruction: false }
# 0000 getlocal_WC_0  a@0
# 0002 putobject_INT2FIX_1_
# 0003 send           <calldata!mid:+, argc:1, ARGS_SIMPLE>, nil

RubyVM::InstructionSequence.compile_option = { inline_const_cache: false }
# 0003 getconstant    :String      （而不是 opt_getconstant_path <ic:0 String>）
```

可见"字节码长什么样"不是语言规范，而是**五个编译选项的产物**；`RubyVM::InstructionSequence.compile_option` 在运行时就能改（`vm_opts.h:17-24` 是默认值）。

### 3.4.4 `iseq_set_sequence`：两遍扫描，定位置、算栈深、编码

第一遍只做三件事（`compile.c:2695-2790`）：

```c
/* compile.c:2695-2720（节选） */
int stack_max = fix_sp_depth(iseq, anchor);       /* 走一遍链表求最大栈深 */
...
for (list = FIRST_ELEMENT(anchor); list; list = list->next) {
    switch (list->type) {
      case ISEQ_ELEMENT_INSN:
        sp = calc_sp_depth(sp, iobj);             /* 用 sp_inc 累加 */
        insn_num++;
        code_index += insn_data_length(iobj);     /* insn_len(insn_id) */
        break;
      case ISEQ_ELEMENT_LABEL:
        lobj->position = code_index;              /* 给每个 label 定位 */
        sp = lobj->sp;
        break;
      ...
```

第二遍才真正写 `generated_iseq`（§3.2.3 的编码），并同步填 `insns_info`（行号/事件）与 `positions`。最后 `iseq_set_exception_table`（`compile.c:3098`）把链表里的 `rescue`/`ensure` 标签解析成 `catch_table` 的 `start/end/cont/sp`，`iseq_set_optargs_table` 处理可选参数的跳转表。

`stack_max` 就是这条链上"sp 能到的最大值"，方法调用时用它检查 `SystemStackError`；`arity` 与参数布局则在 `iseq_set_arguments` 里定。

---

## 3.5 操作数住在哪：四类内联缓存 + `CALL_DATA`

`iseq_encoded` 里的操作数，有一半是指向 `body->is_entries` / `body->call_data` 的指针。它们的定义都在 `vm_core.h`：

```c
/* vm_core.h:262-308（节选） */
struct iseq_inline_constant_cache_entry {
    VALUE flags;
    VALUE value;                          /* 缓存到的常量值 */
    const rb_cref_t *ic_cref;             /* 用哪个 cref 解析的 */
    rb_serial_t ractor_id;
};
struct iseq_inline_constant_cache {
    struct iseq_inline_constant_cache_entry *entry;
    const ID *segments;                   /* FOO / FOO::BAR / ::FOO 的路径 */
};
struct iseq_inline_iv_cache_entry {
    uint64_t value;   /* rb_getivar_cache / rb_setivar_cache 打包 */
    ID iv_set_name;
};
union iseq_inline_storage_entry {
    struct { struct rb_thread_struct *running_thread; VALUE value; } once;
    struct iseq_inline_constant_cache ic_cache;
    struct iseq_inline_iv_cache_entry iv_cache;
};
```

| 缓存 | 指令 | 缓存什么 | 失效方式 |
|---|---|---|---|
| `IC` | `opt_getconstant_path` | 常量值 + 解析用的 cref | `ruby_vm_global_constant_state` 变化 |
| `IVC` | `get/setinstancevariable` | ivar 形状缓存（shape id + index） | shape 变化 / ivar 未定义 |
| `ICVARC` | `get/setclassvariable` | 类变量表项 | 类变量重新定义 |
| `ISE` | `once`（`opt_invokebuiltin` 等） | 只执行一次的初始化状态 | 无需失效 |

`segments` 的编码在注释里写得很清楚（`vm_core.h:278-288`）：

```
FOO        {rb_intern("FOO"), 0}
FOO::BAR   {rb_intern("FOO"), rb_intern("BAR"), 0}
::FOO      {idNULL, rb_intern("FOO"), 0}
::FOO::BAR {idNULL, rb_intern("FOO"), rb_intern("BAR"), 0}
```

所以 `opt_getconstant_path <ic:0 ZeroDivisionError>` 的意思是"用 0 号 IC，路径是 `ZeroDivisionError`"；`::` 前缀用 `idNULL` 表示。

### 3.5.1 `CALL_DATA`：ci + cc

方法调用的操作数是一个 `struct rb_call_data`（`vm_callinfo.h:607-610`）：

```c
struct rb_call_data {
    const struct rb_callinfo *ci;   /* 调用的静态信息：mid/argc/flags/kwarg */
    const struct rb_callcache *cc;  /* 运行期缓存：cme、call 函数指针、类型校验 */
};
```

`ci` 在大多少情况下不是结构体，而是**打包进一个 VALUE**（`vm_callinfo.h:91-140`）：

```c
/* vm_callinfo.h:79-85 */
struct rb_callinfo {
    VALUE flags;
    const struct rb_callinfo_kwarg *kwarg;
    VALUE mid;
    unsigned int flag;
    unsigned int argc;
};

/* vm_callinfo.h:96-99（SIZEOF_VALUE == 8） */
#define CI_EMBED_TAG_bits   1
#define CI_EMBED_ARGC_bits 15
#define CI_EMBED_FLAG_bits 16
#define CI_EMBED_ID_bits   32
```

位布局：

```
 63      32 31        16 15        1 0
+---------+------------+-----------+---+
|  mid    |   flag     |   argc    | 1 |   低位 1 表示"这是一个立即数"
+---------+------------+-----------+---+
```

`vm_ci_mid()` / `vm_ci_flag()` / `vm_ci_argc()` 在打包时做移位掩码，否则退回读结构体（`vm_callinfo.h:146-176`）。`flag` 是 `VM_CALL_*` 位集（`vm_callinfo.h:18-38`）：

| 位 | 含义 |
|---|---|
| `ARGS_SPLAT` | `m(*args)` |
| `ARGS_BLOCKARG` | `m(&blk)` |
| `FCALL` / `VCALL` | `m(args)` / 看起来像局部变量的 `m` |
| `ARGS_SIMPLE` | 无 splat/kwarg/block，可走最快路径 |
| `KWARG` / `KW_SPLAT` | 关键字参数 |
| `TAILCALL` | 尾调用优化 |
| `SUPER` / `ZSUPER` | `super` / `super()` |
| `FORWARDING` | `m(...)` |

反汇编里的 `<calldata!mid:+, argc:1, ARGS_SIMPLE>` 就是 `vm_ci_*` 三个访问器 + flag 位拼出来的（`iseq.c:2800-2860`）。

---

## 3.6 执行：三个寄存器、goto 派发、一条指令的全过程

### 3.6.1 入口

```c
/* vm.c:2936-2974（节选） */
vm_exec(rb_execution_context_t *ec)
{
    VALUE result = Qundef;
    EC_PUSH_TAG(ec);
    if ((state = EC_EXEC_TAG()) == TAG_NONE) {
        if (UNDEF_P(result = jit_exec(ec))) {     /* 先问 JIT */
            result = vm_exec_core(ec);            /* 再跑解释器 */
        }
        result = vm_exec_loop(ec, TAG_NONE, &_tag, result);
    }
```

`vm_exec_core`（`vm_exec.c:59`）做三件事：

1. 把 `pc`/`cfp` 绑到固定寄存器（`DECL_SC_REG`，`vm_exec.c:29-54`），让 GCC 不用为每条指令重载；
2. `#include "vmtc.inc"` 造出地址表 `insns_address_table[]`；
3. `#include "vm.inc"` 展开成一大段 `INSN_ENTRY(...)`，用 label 派发。

```c
/* vm_exec.c:59-100（节选） */
DECL_SC_REG(const VALUE *, pc, "14");
DECL_SC_REG(rb_control_frame_t *, cfp, "15");
...
#include "vmtc.inc"
    if (UNLIKELY(ec == 0)) {
        return (VALUE)insns_address_table;   /* 冷启动时把地址表"借"出去 */
    }
    reg_cfp = ec->cfp;
    reg_pc  = reg_cfp->pc;

  first:
    INSN_DISPATCH();
 #include "vm.inc"
    END_INSNS_DISPATCH();
```

对应的宏在 `vm_exec.h`：

```c
/* vm_exec.h:80-116（direct threaded，节选） */
#define INSN_ENTRY(insn)  LABEL(insn): INSN_ENTRY_SIG(insn);      /* :80 */
#define TC_DISPATCH(insn) ... goto *(void const *)GET_CURRENT_INSN(); /* :88 */
#define END_INSN(insn)    DEBUG_END_INSN(); TC_DISPATCH(insn);    /* :104 */
#define NEXT_INSN()       TC_DISPATCH(__NEXT_INSN__)              /* :116 */
```

所以下一条指令怎么找？**PC 里存的就是下一条指令的地址**（`iseq_encoded` 已被 `translate_threaded_code` 换过），`goto *pc` 即可。

### 3.6.2 `getlocal` 执行时三个寄存器怎么变

以 `getlocal_WC_0 a@0`（2 字）为例，`vm.inc:4818-4860` 展开后的语义：

| 步骤 | 代码 | 效果 |
|---|---|---|
| 读操作数 | `idx = GET_OPERAND(1)` | 读 `pc[1]`（= 3，即 `a@0 + 3`） |
| 前进 | `ADD_PC(width)` → `pc += 2` | 指向下一条指令 |
| 取值 | `val = *(vm_get_ep(GET_EP(), 0) - idx)` | `ep[-3]`，即 `a` |
| 压栈 | `INC_SP(1); TOPN(0) = val` | `sp[0] = a; sp += 1` |

`GET_EP()` 是当前帧的环境指针，`vm_get_ep(ep, level)` 则是"往上跳 level 层"（`vm_insnhelper.c:5905-5913`）——`getlocal` 的 `level` 操作数就是给闭包用的。

### 3.6.3 `JUMP`：相对偏移

```c
/* vm_insnhelper.h:92-101 */
#define GET_PC()           (VM_REG_PC)
#define GET_CURRENT_INSN() (*GET_PC())
#define GET_OPERAND(n)     (GET_PC()[(n)])
#define ADD_PC(n)          (SET_PC(VM_REG_PC + (n)))
#define JUMP(dst)          (SET_PC(VM_REG_PC + (dst)))
```

`jump` 的展开是 `JUMP(GET_OPERAND(1))`，而 `ADD_PC(width)` 已经先加过宽度，所以 `dst` 正好是"相对下一条指令"的偏移——与编码时的 `lobj->position - (code_index + len)` 完全对称。

### 3.6.4 `opt_plus`：快路径 + "假装没执行过"的回退

```c
/* insns.def:1386-1398 */
DEFINE_INSN
opt_plus
(CALL_DATA cd)
(VALUE recv, VALUE obj)
(VALUE val)
{
    val = vm_opt_plus(recv, obj);

    if (UNDEF_P(val)) {
        CALL_SIMPLE_METHOD();
    }
}
```

`vm_opt_plus` 只在"两边都是 Fixnum 且 `Integer#+` 没被重定义"等情况下才算（`vm_insnhelper.c:7018-7040`）：

```c
/* vm_insnhelper.c:7018 */
vm_opt_plus(VALUE recv, VALUE obj)
{
    if (FIXNUM_2_P(recv, obj) && OP_UNREDEFINED_P(PLUS, INTEGER)) {
        return rb_fix_plus_fix(recv, obj);       /* 直接算 */
    }
    ...
```

失败时 `CALL_SIMPLE_METHOD()` 做了一件很巧的事（`vm_insnhelper.h:189-193`）：

```c
#define CALL_SIMPLE_METHOD() do { \
    rb_snum_t insn_width = attr_width_opt_send_without_block(0); \
    ADD_PC(-insn_width);          /* PC 回退，重读同一条 CALL_DATA */ \
    DISPATCH_ORIGINAL_INSN(opt_send_without_block); \
} while (0)
```

它把 PC 退回指令开头，然后跳进 `opt_send_without_block` 的 label——因为 `opt_plus` 和 `opt_send_without_block` 的 CALL_DATA 布局完全一样，不需要重新编码。这是一个很典型的"指令共享操作数"的优化。

### 3.6.5 `send` / `opt_send_without_block`：从字节码到方法调用

```c
/* insns.def:901-916 */
DEFINE_INSN
opt_send_without_block
(CALL_DATA cd)
(...)
(VALUE val)
{
    VALUE bh = VM_BLOCK_HANDLER_NONE;
    val = vm_sendish(ec, GET_CFP(), cd, bh, mexp_search_method);
    JIT_EXEC(ec, val);
    if (UNDEF_P(val)) { RESTORE_REGS(); NEXT_INSN(); }
}
```

`vm_sendish`（`vm_insnhelper.c:6364-6398`）做四步：

1. `argc = vm_ci_argc(ci)`，`recv = TOPN(argc)`（接收者在参数下面）；
2. `vm_search_method_fastpath(reg_cfp, cd, CLASS_OF(recv))`：先看 `cd->cc` 是否命中，没命中再走 `vm_search_method`；
3. `vm_cc_call(cc)(ec, GET_CFP(), &calling)`：调用 cc 里缓存的调用函数指针（`vm_call_method` / `vm_call_cfunc` / …）；
4. 返回 `Qundef` 表示"当前帧已被替换"（JIT 或方法帧），调用点需要 `RESTORE_REGS()` 再 `NEXT_INSN()`。

`send` 与 `opt_send_without_block` 的差别只在 block：`send` 多一个 `ISEQ blockiseq` 操作数，用 `vm_caller_setup_arg_block` 造 block handler；`opt_send_without_block` 固定 `VM_BLOCK_HANDLER_NONE`。

调用缓存（`cc`）与全局缓存（gccct）在 `rb_funcall` 路径上的区别，可以对照第 1 章 §1.6.4：`box` 一章里的 `gccct_hash(klass, box_value, mid)` 正是这条链在"没有 CALL_DATA"时的兜底。

### 3.6.6 `leave`：弹帧就是返回

```c
/* insns.def:1192-1219（节选） */
DEFINE_INSN
leave
()
(VALUE val)
(VALUE val)
{
    if (OPT_CHECKED_RUN) {
        const VALUE *const bp = vm_base_ptr(GET_CFP());
        if (GET_SP() != bp) vm_stack_consistency_error(ec, GET_CFP(), bp);
    }
    if (vm_pop_frame(ec, GET_CFP(), GET_EP())) {     /* 返回上层帧 */
        rb_ec_thread_ptr(ec)->retval = val;
        return 0;
    } else {
        RESTORE_REGS();
    }
}
```

`OPT_CHECKED_RUN` 默认开着（`vm_opts.h:45`）：每次 `leave` 都检查"sp 是否回到了帧底"，这是解释器最便宜的自检。

### 3.6.7 用 `to_a` 对照反汇编

`RubyVM::InstructionSequence#to_a` 返回 14 个元素的序列化结构（`iseq.c:2323-2408` 有完整文档）：

```
0  magic "YARVInstructionSequence/SimpleDataFormat"
1  major, 2 minor, 3 format_type(1)
4  misc: {arg_size:, local_size:, stack_max:, node_id:, source_hash:, code_location:, node_ids:, parser:}
5  label, 6 path, 7 absolute_path, 8 first_lineno
9  type (:top/:method/:block/:rescue/:ensure/...)
10 locals, 11 params, 12 catch_table
13 insns: [偏移, :事件, [:指令, 操作数...], ...]
```

实测：

```ruby
RubyVM::InstructionSequence.of(->(x) { x + 1 }).to_a[13]
# => [2, :RUBY_EVENT_LINE, :RUBY_EVENT_B_CALL,
#     [:getlocal_WC_0, 3], [:putobject_INT2FIX_1_],
#     [:opt_plus, {mid: :+, flag: 16, orig_argc: 1}],
#     :RUBY_EVENT_B_RETURN, [:leave]]
```

`flag: 16` 就是 `VM_CALL_ARGS_SIMPLE`（bit 4），`3` 就是 `x@0 + VM_ENV_DATA_SIZE`。`to_a` 的第一个元素 `2` 是第一条指令的**绝对偏移**，后续事件/指令按顺序追加——所以 `to_a` 也能拿来算偏移，和 `--dump=insns` 对得上。

---

## 3.7 元数据：行号、事件、catch table

### 3.7.1 局部变量表与参数

`local_table` 是 `ID` 数组，长度 `local_table_size`，下标与 `getlocal` 的 `idx - 3` 对应。参数布局在 `body->param`（`vm_core.h:469-521`）：

| 字段 | 含义 |
|---|---|
| `lead_num` | 必选参数个数 M |
| `opt_num` + `opt_table` | 可选参数 N 与"M 个必选后跳哪"的跳转表 |
| `rest_start` | `*rest` 的起始下标 |
| `post_num` / `post_start` | 后置参数 |
| `keyword` | 关键字参数表（名字、默认值、必选数） |
| `block_start` | `&block` 的下标 |

可选参数的 prologue 是一段跳转表：`opt_table[i]` 指向"传了 i 个可选参数时从哪开始执行"，这就是 `ruby -e 'def f(a=1); end'` 反汇编开头那一串 `jump` 的来源。

### 3.7.2 行号与事件：两个数组

```c
/* iseq.h:334-337 */
struct iseq_insn_info_entry {
    int line_no;
    rb_event_flag_t events;
};
```

注意它**不含 position**：位置单独存在 `body->insns_info.positions_or_succ_index_table`（`vm_core.h:527-533`），有两种实现（二分查找 / `succ_index_table`）。查询接口是 `rb_iseq_line_no(iseq, pc_offset)` 与 `rb_iseq_event_flags(...)`，反汇编打印的 `(   9)[LiCa]` 就来自这两个函数（`iseq.c:2912-2946`）。

事件位对应 `ruby_event_flag_t`：`LINE`/`CALL`/`RETURN`/`C_CALL`/`C_RETURN`/`B_CALL`/`B_RETURN`/`RESCUE`/`CLASS`/`END`，以及覆盖率专用的 `COVERAGE_LINE`/`COVERAGE_BRANCH`。

### 3.7.3 `catch_table`：异常与 `break` 的落点

```c
/* iseq.h:351-368 */
enum rb_catch_type {
    CATCH_TYPE_RESCUE = INT2FIX(1), CATCH_TYPE_ENSURE = INT2FIX(2),
    CATCH_TYPE_RETRY  = INT2FIX(3), CATCH_TYPE_BREAK  = INT2FIX(4),
    CATCH_TYPE_REDO   = INT2FIX(5), CATCH_TYPE_NEXT   = INT2FIX(6)
};
struct iseq_catch_table_entry {
    enum rb_catch_type type;
    rb_iseq_t *iseq;      /* rescue/ensure 的"续体" iseq；break 时是 key */
    unsigned int start;   /* 保护区间 [start, end) 的字偏移 */
    unsigned int end;
    unsigned int cont;    /* 处理完后跳到哪 */
    unsigned int sp;      /* 进入处理代码时的栈深 */
};
```

`rescue`/`ensure` 的 `iseq` 是一段独立的 iseq（反汇编里 `ISeq:rescue in safe_div`），进入它时栈深度被调成 `sp`。`BREAK` 类型在 `while` 里 `iseq == NULL`，用 `cont` 区分"跳出循环"还是"继续"。

运行时匹配逻辑在 `vm_exec_handle_exception`（`vm.c:3160-3172`）：

```c
/* vm.c:3161-3172（节选） */
if (state == TAG_RAISE) {
    ct = ISEQ_BODY(CFP_ISEQ(cfp))->catch_table;
    if (ct) for (i = 0; i < ct->size; i++) {
        entry = UNALIGNED_MEMBER_PTR(ct, entries[i]);
        if (entry->start < epc && entry->end >= epc) {
            if (entry->type == CATCH_TYPE_RESCUE ||
                entry->type == CATCH_TYPE_ENSURE) {
                catch_iseq = entry->iseq;
                cont_pc = entry->cont;
                cont_sp = entry->sp;
                break;
            }
        }
    }
}
```

`epc` 是"抛出点的指令偏移"（`CFP_PC - iseq_encoded`），半开区间 `[start, end)` 用的是 `start < epc && end >= epc`——因为抛出点落在 `end` 那条指令上时仍属于保护区。

`to_a` 里 catch table 的序列化是 `[type, iseq_or_nil, start_label, end_label, cont_label, sp]`（`iseq.c:3783-3794`），实测：

```ruby
[[:rescue, [...rescue iseq...], :label_3, :label_8, :label_9, 0],
 [:retry,  nil, :label_8, :label_9, :label_3, 0],
 [:ensure, [...ensure iseq...], :label_3, :label_9, :label_10, 1]]
```

---

## 3.8 JIT / trace / ZJIT：opcode 空间的三种变体

`insns.inc` 里的指令不是 113 条，而是 259 条（`VM_INSTRUCTION_SIZE`）：

```c
/* insns.inc:310 */
#define VM_BARE_INSTRUCTION_SIZE 113
```

| 区间 | 数量 | 用途 |
|---|---|---|
| bare | 113 | 正常解释执行 |
| `trace_*` | 113 | 打开 trace 时替换 `iseq_encoded`，先把事件发出再跳回原指令 |
| `zjit_*` | 33 | ZJIT 编译后的"指令"，只有 ZJIT 认识的子集 |

打开 trace 的做法是**改写指令流**：`encoded_iseq_trace_instrument` 把目标槽换成 `trace_xxx` 的 label，执行完再跳回原指令（`iseq.c:4150-4230`）。所以 `iseq_encoded` 的同一个槽在不同时刻可能指向三套 label 之一：

```c
/* iseq.c:4112-4135（节选） */
int
rb_vm_insn_addr2opcode(const void *addr)
{
    insn_data_t *e = ...;
    int opcode = e->insn;
    if (addr == e->trace_encoded_insn)  opcode += VM_BARE_INSTRUCTION_SIZE;
#if USE_ZJIT
    else if (addr == e->zjit_encoded_insn) opcode = e->zjit_insn;
#endif
    return opcode;
}
```

`rb_vm_insn_addr2insn`（精确版）永远返回 bare 指令，这是反汇编/GC 用的；`addr2opcode` 才区分 trace/zjit。JIT 与解释器的交界在 `vm_exec.h:150-180` 的 `JIT_EXEC`/`VM_EXEC` 两个宏，以及 `send`/`opt_send_without_block`/`opt_plus` 里的 `JIT_EXEC(ec, val)`：返回 `Qundef` 就说明"JIT 已经接管并离开了当前帧"。

---

## 3.9 把 iseq 存起来：`YARB` 二进制（4.1.0dev 的头部）

`RubyVM::InstructionSequence#to_binary` 把 iseq 树序列化成一段可缓存、可 mmap 的字节流，`load_from_binary` 再还原。字段语义与"没有 verifier、只能加载自己的缓存"这两点在[第 2 章 §6](./02-lex-parse-iseq.md) 已经讲过；内存/序列化四种视图的对照见 §3.2.7。这里只补 4.1.0dev 的头部与版本差异。格式头在 `compile.c:12839-12856`：

```c
/* compile.c:12839-12856 */
struct ibf_header {
    char magic[4];          /* "YARB" */
    uint32_t major_version; /* = ruby_api_version[0] */
    uint32_t minor_version;
    uint32_t size;
    uint32_t extra_size;
    uint32_t iseq_list_size;
    uint32_t global_object_list_size;
    ibf_offset_t iseq_list_offset;
    ibf_offset_t global_object_list_offset;
    uint8_t endian;         /* 'l' / 'b' */
    uint8_t wordsize;       /* SIZEOF_VALUE */
};
```

写头的那一句（`compile.c:15152`）与实测：

```ruby
iseq = RubyVM::InstructionSequence.compile("def f(a) = a * 2 + 1")
bin  = iseq.to_binary
p [bin.bytesize, bin.byteslice(0, 16)]
# => [344, "YARB\x04\x00\x00\x00\x01\x00\x00\x00X\x01\x00\x00"]
p RubyVM::InstructionSequence.load_from_binary(bin).disasm == iseq.disasm
# => true
```

注意版本：3.3.8/3.4.11 的 `major_version` 是 3，本机 4.1.0dev 是 4（前 8 字节 `YARB\x04\x00\x00\x00`），升级 Ruby 后旧缓存必然失效。

要点：**`YARB` 里没有内联缓存的状态**。`is_entries`（常量/ivar 缓存）和 `call_data->cc`（方法调用缓存）都是运行期才建立的，载入时重建为空。这正是 bootsnap 之类"缓存编译产物"工具能工作的前提：缓存的是"代码长什么样"，不是"上一次跑得多快"。本站另一篇文章 [bootsnap 启动优化](/posts/bootsnap-startup-optimization/) 讲的就是这条链在工程上的用法。

---

## 3.10 手写一个迷你 YARV：`cruby-notes/examples/yarv_mini.c`

读到这里，"指令流就是一个字数组、宽度决定 PC 怎么走、跳转相对下一条指令"这三句话应该能独立复述了。这份 228 行的 C 程序把同样的布局抄了一遍，只保留 8 条指令：

- 编码：`[opcode][操作数...]`，宽度查表 `insn_width[]`（对应 `rb_vm_insn_len_info[]`）；
- 局部变量：`ep[-3]` 起存放，`getlocal idx` 里 `idx = k + 3`；
- 跳转：`pc += width + dst`；反汇编时再折算成绝对位置；
- `opt_plus`：两个 int 走快路径，否则打印 `slow path: send :+`（对应 `CALL_SIMPLE_METHOD()`）。

```bash
cc -std=c11 -O1 -Wall -Wextra -Werror cruby-notes/examples/yarv_mini.c -o /tmp/yarv_mini
/tmp/yarv_mini
```

真实输出（节选）：

```
== disasm: mini sum(n) ==
0000 putobject        0
0002 setlocal_WC_0    4
0004 putobject        0
0006 setlocal_WC_0    5
0008 getlocal_WC_0    5
0010 getlocal_WC_0    3
0012 opt_lt
0013 branchif         2   -> 0017
0015 jump             16   -> 0033
0017 getlocal_WC_0    4
0019 getlocal_WC_0    5
0021 opt_plus
0022 setlocal_WC_0    4
0024 getlocal_WC_0    5
0026 putobject        1
0028 opt_plus
0029 setlocal_WC_0    5
0031 jump             -25   -> 0008
0033 getlocal_WC_0    4
0035 leave

sum(10) = 45
sum(0)  = 0
```

它小而全的价值在于：你可以把 `--dump=insns` 的输出、`to_a` 的 `[:getlocal_WC_0, 3]`、以及 `vm.inc` 里 `ADD_PC`/`GET_OPERAND` 三处对照着看，确认它们是同一件事的三种视角。

---

## 3.11 源码地图与阅读顺序

| 主题 | 文件 | 入口 |
|---|---|---|
| iseq 结构 | `vm_core.h` | `rb_iseq_constant_body`（`:440`）、`rb_iseq_struct`（`:610`） |
| 指令定义 | `insns.def` | `getlocal`（`:76`）、`send`（`:854`）、`leave`（`:1192`）、`jump`（`:1246`）、`opt_plus`（`:1386`） |
| 代码生成器 | `tool/insns2vm.rb`、`tool/ruby_vm/` | `models/bare_instruction.rb`（宽度）、`views/vm.inc.erb` |
| 编码 | `compile.c` | `iseq_set_sequence`（`:2695`）、`iseq_setup`（`:1731`）、`rb_iseq_translate_threaded_code`（`:1016`） |
| 优化 | `compile.c`、`optinsn.inc` | `iseq_optimize`（`:4649`）、`iseq_peephole_optimize`（`:3571`）、`iseq_specialized_instruction`（`:4436`） |
| 前端 | `prism_compile.c` | `pm_iseq_compile_node`（`:10691`）、`pm_compile_node`（`:8809`）、`pm_compile_loop`（`:1218`） |
| 执行 | `vm_exec.c`、`vm_exec.h`、`vm.inc` | `vm_exec_core`（`:59`）、`INSN_ENTRY`（`vm_exec.h:80`）、`NEXT_INSN`（`:116`） |
| 指令宏 | `vm_insnhelper.h` | `GET_OPERAND`（`:98`）、`CALL_SIMPLE_METHOD`（`:189`） |
| 调用 | `vm_insnhelper.c` | `vm_sendish`（`:6364`）、`vm_opt_plus`（`:7018`） |
| 缓存 | `vm_core.h`、`vm_callinfo.h` | `iseq_inline_storage_entry`（`:301`）、`rb_callinfo`（`:79`）、`rb_call_data`（`:607`） |
| 元数据 | `iseq.h`、`compile.c` | `iseq_insn_info_entry`（`:334`）、`rb_catch_type`（`:351`） |
| 反汇编 | `iseq.c` | `rb_iseq_disasm`、`rb_insn_operand_intern`（跳转/局部变量/calldata 打印） |
| 二进制 | `compile.c` | `ibf_header`（`:12839`）、`iseq_ibf_dump_0`（`:15145`） |

建议顺序：

1. 先跑 `--dump=insns`，把 §3.1 的三段输出逐列看懂；
2. 读 `internal` 之外的 `vm_core.h:440-600`，把 `body` 的字段与反汇编的每一列对上；
3. 读 `insns.def` 的 `getlocal`/`send`，再对照 `vm.inc` 的同名段，理解"DSL → C"；
4. 读 `iseq_set_sequence` 的操作数编码，再看 `compile.c:1016` 的线程化；
5. 读 `vm_exec.h` + `vm_exec.c`，最后读 `vm.inc` 里的 `opt_plus`/`send`；
6. 用 `RubyVM::InstructionSequence.compile_option` 逐个关掉优化，观察字节码差异；
7. 最后用 `yarv_mini.c` 把布局复述一遍。

## 小结

1. **字节码是一块 `VALUE` 数组**：`iseq_encoded` 里 `[opcode][操作数…]` 平铺，宽度由 `insns.def` 的操作数个数决定；运行期槽位被换成 label 地址（direct threaded code）。
2. **跳转是相对下一条指令的偏移**；编码 `label - (pos + len)` 与执行 `pc += dst` 是同一条公式的两端。
3. **局部变量下标 = 局部序号 + 3**，因为 `ep[0]` 是 flags、`ep[-1]` 是 specval、`ep[-2]` 是 me/cref；反汇编再减回去显示成 `a@0`。
4. **指令来自 DSL**：`insns.def` → `insns2vm.rb` → `vm.inc`/`insns_info.inc`/`vmtc.inc`；宽度、栈效应、GC 扫描范围全是生成的。
5. **字节码的形态是编译选项的产物**：peephole、specialized、operands unification 各自能关，`getlocal_WC_0` 与 `putobject_INT2FIX_1_` 就是这么来的。
6. **操作数可以是指针**：`IC`/`IVC`/`ICVARC`/`ISE`/`CALL_DATA` 都指向 `body->is_entries` 或 `body->call_data`；`ci` 还能打包进一个 64 位字。
7. **`vm_exec_core` 只有三个寄存器**：`pc`（指向 label 地址）、`cfp`（帧）、`sp`（栈顶）；`GET_OPERAND`/`ADD_PC`/`JUMP` 是全部寻址方式。
8. **`opt_*` 失败时回退很便宜**：`CALL_SIMPLE_METHOD()` 把 PC 退回指令头，直接跳进 `opt_send_without_block`，共享同一份 CALL_DATA。
9. **元数据三件套**：`local_table`（名字）、`insns_info`+`positions`（行号/事件）、`catch_table`（异常/跳转落点）；`leave` 每次都会检查 sp 一致性（`OPT_CHECKED_RUN`）。
10. **JIT 不改字节码，改的是派发目标**：trace/zjit 变体各占 opcode 空间的一段，`addr2opcode` 才能区分；`YARB` 二进制只存代码，不存缓存状态。
11. **存储形状是"树 + 数组"**：ISeq 节点靠 `parent_iseq`/`TS_ISEQ`/catch 表连成树，每个节点内部是扁平 `VALUE[]`；`to_a` 展开成嵌套数组，`YARB` 压成"偏移数组 + 索引"（§3.2.7）。

## 自测

1. `iseq_size` 是"指令条数"还是"字数"？`getlocal a@0, 0` 占几个字？（见 §3.2.1、§3.2.2。）
2. `branchif` 的操作数原值是多少？反汇编为什么打印成目标位置？（见 §3.2.4。）
3. `getlocal_WC_0 a@0` 编码的 `idx` 是几？为什么不是 0？（见 §3.2.5。）
4. 关掉 `operands_unification` 后，`putobject 1` 会变成什么？关掉 `specialized_instruction` 后 `opt_plus` 会变成什么？（见 §3.4.3。）
5. `opt_plus` 的快路径失败后，PC 为什么要回退？回退多少？（见 §3.6.4。）
6. `rescue` 的保护区间判定为什么是 `start < epc && end >= epc`，而不是 `start <= epc && epc < end`？（见 §3.7.3。）
7. `to_a` 里的 `[:getlocal_WC_0, 3]` 的 `3` 与反汇编的 `a@0` 是什么关系？（见 §3.6.7、§3.2.5。）
8. `VM_INSTRUCTION_SIZE`（259）与 `VM_BARE_INSTRUCTION_SIZE`（113）差在哪？（见 §3.8。）
9. 为什么说 ISeq 既是树又是数组？`each_child` 在没有 children 数组的情况下怎么找到子节点？（见 §3.2.7。）
10. `to_a` 与 `to_binary` 分别把子 iseq 放在哪：嵌套数组还是索引？（见 §3.2.7。）

## 延伸

- **第 1 章**：[Ruby::Box 如何实现命名空间隔离](./01-box.md)——本章的 `CALL_DATA`、`cc` 与 `box` 的 `gccct` 缓存是同一套方法查找的两种入口。
- **第 4 章**：[ISeq 的生命周期：C 层怎么分配、标记、释放](./04-iseq-memory.md)——本章讲"怎么跑"，那一章讲"归谁管"：body 的分配清单、`mark_bits` 位图、四类 IC 的标记差异、`rb_iseq_free` 的前置动作与 `memsize` 计量
- **第 2 章**：[从源码到字节码：Prism → AST → ISeq](./02-lex-parse-iseq.md)——词法/AST/`to_a`/`YARB`/ELF 对照；本章默认你已经知道"一条源码最终会变成 ISeq 树"。
- **ISEQ 的二进制格式**：`to_binary`/`load_from_binary` 的完整字段、`tool/iseq_binary_format.rb`，以及 bootsnap 如何利用它；本站导读 [bootsnap 启动优化](/posts/bootsnap-startup-optimization/)。
- **YJIT/ZJIT 如何消费字节码**：`yjit/src/cruby_bindings.inc.rs` 里能看到 `insn_name`/`insn_len` 的 FFI 绑定，以及 ZJIT 如何把 bare 指令映射成自己的 HIR。
- **解释器之外**：`vm_trace.c` 的 trace 指令替换、`mjit`/`yjit` 的 `JIT_EXEC` 交界、`RubyVM::InstructionSequence#each_child` 遍历 iseq 树。
- **动手改一版**：在 `insns.def` 里加一条指令（例如 `opt_pow`），重跑 `tool/insns2vm.rb` 与 `make`，就能看到 `insns.inc`/`vm.inc`/`insns_info.inc` 三处同时变化——这是理解生成器最快的路径。