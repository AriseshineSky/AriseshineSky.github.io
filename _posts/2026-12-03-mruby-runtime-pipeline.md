---
title: "mruby 是怎么跑起来的：Prism → 寄存器字节码 → 一栈一帧的 VM"
date: 2026-12-03 13:20:00 -0600
categories: [ruby, mruby]
tags: [ruby, mruby, source-code, vm, parser, bytecode, hash-table]
description: >-
  把 mruby 4.x 的执行管线拆成四段读：Prism 前端与 AST、单趟 codegen 与寄存器分配、
  计算 goto 的寄存器机、以及"一个 value stack + 一个 callinfo 数组"的栈模型。
  附常量/哈希表的 C 实现，以及与 CRuby 的主要差异对照。
---

> 源码：[mruby/mruby](https://github.com/mruby/mruby)，对照本机 `~/src/mruby` 的 **4.1.0-dev**（commit `f601369`，2026-12-03）。行号均以该版本为准。
> 完整分章见仓库 [`ruby-notes/`](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/ruby-notes)，导航页：[Ruby 源码研究](/learning/ruby/)。

上一篇只拆了"类是怎么构建的"。这一篇顺着执行链再走一遍：一行 Ruby 源码怎么变成 AST、又怎么变成字节码、最后在哪块内存上跑起来。

## 1. 管线全景

```
source text
   │  Prism 递归下降（arena 分配，不碰 mruby 堆）
   ▼
pm_node AST ──codegen.c 单趟──▶ mrc_irep ──dump/reload(RITE)──▶ mrb_irep → RProc
                                                                    │
                                          mrb_vm_exec（寄存器机）◀──┘
                                                                    │
                            mrb_value 求值栈 + mrb_callinfo 数组 ───┘
```

两处与直觉不同：

- **mruby 4.x 没有自己的 AST**。`parse.y` / `mrb_ast_node` 那套已经退场，前端完全是 Prism；`mrb_parser_state.tree` 里装的其实是**编译产物 irep**（`mruby_compat.c:209` 处直接 `p->tree = (mrb_ast_node*)irep`）
- **编译产物要过一次 RITE 二进制**。`mrb_generate_code()` 先 dump 再 `mrb_read_irep` 读回，让"内存里的 irep"与"磁盘上的 .mrb"走同一条构造路径

## 2. 解析：Prism 的 AST 只活到 codegen 结束

```c
/* mrbgems/mruby-compiler/src/compile.c:224 */
mrc_pm_parser_init(mrc_parser_state *p, uint8_t **source, size_t size, mrc_ccontext *cc)
{
  pm_parser_init(&cc->node_arena, p, *source, size, cc->options);
  pm_parser_lex_callback_set(p, partial_hook, cc);     /* 增量解析（REPL） */
}
```

AST 节点从 `cc->node_arena` 批量分配，`pm_parse()` 返回后立刻交给 codegen，然后 `mrc_prism_release_tree()` 一次性回收。语法错误走 `pm_diagnostic_t → mrc_diagnostic_list → mrb_parser_state.error_buffer[10] → SyntaxError` 三级搬运。

## 3. 代码生成：`sp` 就是寄存器号

```c
#define cursp() (s->sp)          /* 下一个可用寄存器 */
#define push()  push_n_(s,1)
#define nregs_update do { if (s->sp > s->nregs) s->nregs = s->sp; } while (0)
```

没有图着色、没有活跃区间分析：**子表达式的值留在它被求值时的寄存器里，父节点原地复用**。

```ruby
a = 1; b = 2; c = a + b; puts c
```
```text
000 LOADI_1 R1        ; a
002 LOADI_2 R2        ; b
004 MOVE    R4 R1     ; 取 a 到栈顶
007 MOVE    R5 R2     ; 取 b 到栈顶+1
010 ADD     R4 (R5)   ; R4 = R4 + R5，结果写回 R4（第二个操作数隐含）
012 MOVE    R3 R4     ; c
015 MOVE    R5 R3
018 SSEND   R4 :puts n=1
022 RETURN  R4
```

寄存器号只有 8 位，超过就加宽（`codegen.c:318`）：

```
a>255 && b>255 → EXT3, i, a:16, b:16
b>255          → EXT2, i, a:8,  b:16
a>255          → EXT1, i, a:16, b:8
else           → i, a:8, b:8
```

跳转是"占位 + 链表回填"，链节点就存在被跳过的 2 字节偏移位里，偏移是 `int16`（所以有 `"too big jmp offset"`）。`def` 还会融合成一条 `TDEF`（`TCLASS+METHOD+DEF` 三合一），`arr[0]` 融合成 `GETIDX0`——`mrbc --no-optimize` 可以关掉这些看对比。

## 4. VM：计算 goto 的寄存器机

```c
static const void * const optable[] = {
#define OPCODE(x,_) &&L_OP_ ## x,
#include <mruby/ops.h>
#undef OPCODE
};
#define CASE(insn,ops) case insn: DECODE_OPERANDS(ops); L_ ## insn ## _BODY:
#define NEXT CALL_CODE_HOOKS(); goto *optable[insn]
#define regs (ci->stack)        /* regs[0] = self */
```

119 条指令，定长 1~6 字节。`OP_EXT1/2/3` 通过"重读操作数 + 跳回同一标号"实现，指令体只写一份。

一次 `OP_SEND`（`vm.c:4113`）：

1. 整理参数区（`n=15` 表示实参是打包数组；kwargs 打包成 hash）
2. `cipush` 压帧：**新帧窗口起点 = 调用者窗口 + 返回值寄存器 `a`**
3. `mrb_vm_find_method`（2-way 缓存 + 祖先链）
4. 未命中 → `prepare_missing` → `method_missing`
5. 可见性检查（`OP_SSEND`/`OP_SUPER` 对显式 `self` 豁免）
6. Ruby 方法：换 `irep`、`stack_extend`、`JUMP`（**不消耗 C 栈**）；C 方法：真调 C 函数
7. cfunc 收尾：`ci->stack[0] = retval` → `cipop`

## 5. 是不是"双栈"？—— 不是

```
① value stack：mrb_value[]，128 槽起，1.5x 增长     ← self / 实参 / 局部变量 / 临时值（即"寄存器"）
② callinfo   ：mrb_callinfo[]，32 帧起，2x 增长     ← 每帧 48 字节，stack 指针指进 ①
③ C stack    ：C 方法与 mrb_funcall 递归用           ← MRB_CALL_LEVEL_MAX=512 就是给这条路设的
```

- **没有**"操作数栈 vs 调用栈"分离：操作数就是帧窗口里的 `regs[a]`
- fiber 切换是**换整个 `mrb_context`**，不复制栈
- 栈 realloc 后要 `envadjust()` 修正 `ci->stack` 与所有逃逸 `REnv`
- 帧销毁通常是 `c->ci--`（`cipop` 快路径），无分配

## 6. 对象：`Class#new` 本身就是一段静态字节码

```c
/* src/class.c:5528 */
static const mrb_code new_iseq[] = {
  OP_ENTER, 0x0, 0x10, 0x3,   /* *args, **kw, &blk */
  OP_SSEND, 4, 0, 0,          /* R4 = self.allocate */
  OP_MOVE,  0, 4,             /* R0 = R4（返回值席位） */
  OP_MOVE,  4, 3, OP_MOVE, 3, 2, OP_MOVE, 2, 1,   /* 摆 initialize 的实参 */
  OP_SSENDB, 1, 1, 255,       /* self.initialize(...) */
  OP_RETURN, 0
};
```

`allocate` → `mrb_obj_alloc()`（校验 `tt` 与类的 `MRB_INSTANCE_TT` 一致）→ `mrb_obj_alloc_core()`（推进增量 GC、从 freelist 取槽、零初始化）→ 对象头 12 字节字段（`c` 8B + `tt:8` / `gc_color:3` / `frozen:1` / `flags:20` 共 4B；`sizeof(RBasic)` 因对齐为 16）。

实例变量走 shape（隐藏类）：同形状对象共享键布局，`GETIV` 有原地快路径；`RClass`/`RHash` 仍用 `iv_tbl`。

## 7. 常量与哈希表（两套完全不同的表）

**常量就存在类的 `iv` 表里**——`mrb_const_set()` 只是一次 `iv_put`，外加"给类命名 + 清常量缓存 + 调 `const_added`"。

`iv_tbl` 的布局很巧：一块内存，前半是 `mrb_value` 值，后半是**升序的 `mrb_sym` 键**；查找是无分支二分（CMOV 风格），插入/删除是 `memmove`。

读常量四层：`OP_GETCONST` 先查 64 项缓存（key = `irep 地址 ^ sym`）→ crest 类 → 词法作用域链 → `super` 链 → `const_missing`。私有/废弃标记藏在隐藏常量 `__const_flags__` 里。

`Hash` 是另一套：**插入序数组（EA）+ 位压缩索引桶（IB）**，16 项以下退化成线性搜索；IB 每桶存 EA 下标、宽度自适应、二次探测、装载 3/4，内存约 1.4 字节/桶。`khash.h` 只服务内部（GC 根、对象专属全局变量），符号表则有 presym / 4 字符内联 / 差分链三级。

## 8. 与 CRuby 的主要差异

| 维度 | mruby | CRuby |
|---|---|---|
| 定位 | 嵌入式、可裁剪、静态链接进宿主 | 通用解释器 + 完整 stdlib |
| 交付 | `libmruby.a` + gembox 选择，`mrb_state` 可多实例 | libruby + RubyGems 生态 |
| 前端 | Prism（4.x 起，无自建 AST） | `parse.y` + lrama，3.4 起可选 Prism |
| 字节码 | 寄存器机，1~6 字节变长 + `EXT`，`int16` 跳转 | YARV 栈机，定长 8 字节，无此限制 |
| JIT | 无 | YJIT / ZJIT / RJIT（可选） |
| 栈模型 | 1 个 value stack + callinfo 数组 | VM stack（帧+操作数）+ machine stack |
| 对象头 | 12B 字段（`c` + `tt:8`+位段），`Object` 实例 24B | `RVALUE` 40B + `BUILTIN_TYPE` + 分代位 |
| 方法表 | 分层 `mrb_mt_tbl`（ROM/COW）+ 2-way 缓存 | `st_table` + inline cache |
| 常量 | 类 `iv` 表 + irep 键缓存 | `const_tbl` + global constant cache |
| Hash | EA + IB（位压缩桶） | `st_table`（开放寻址） |
| GC | 三色增量 + 可选分代（minor/major，默认开）+ freelist + arena，**无压缩** | 分代 + 增量标记 + 压缩 |
| 异常 | catch 表 + C 侧 `longjmp` | catch table + `rb_ec_tag` 跳转 |
| 并发 | 无内建 Thread，fiber 可选，协作式 task scheduler | Thread / Ractor / fiber + GVL |
| 库 | 无 RubyGems、无 `require`、无 Marshal/JSON/YAML/Date，regexp/struct/set/time 需 gembox 开启 | 全量 |
| 裁剪 | `MRB_NO_FLOAT` / `MRB_NO_STDIO` / `MRB_32BIT` / bare metal（hw-* gem） | 面向 POSIX |
| 工具 | `mrbc`（预编译 .mrb）、`mruby-strip`、`mirb`、`mrdb` | `irb`、`rdoc`、`RubyVM::InstructionSequence` |

体感上的差异：**mruby 追求"可预测"**——启动快、内存可算、能裁到几百 KB；**CRuby 追求"够用且快"**——生态、JIT、并发、调试工具齐全。两者共享 Ruby 语义与对象模型骨架，所以拿 mruby 学实现、拿 CRuby 学工程，是性价比最高的组合。

## 9. 系列目录

1. [01 · 一个类是怎么被构建出来的](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-notes/01-class.md)
2. [02 · 方法表与方法查找](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-notes/02-method.md)
3. [03 · 祖先链与 ICLASS](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-notes/03-ancestry.md)
4. [04 · 解析与 AST](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-notes/04-parse-ast.md)
5. [05 · 代码生成与字节码](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-notes/05-codegen-bytecode.md)
6. [06 · VM、栈与对象](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-notes/06-vm-stack-object.md)
7. [07 · 常量与哈希表](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-notes/07-constants-hash.md)

<!-- source-index:begin -->

## 源码索引

对照版本：[`mruby/mruby@f601369`](https://github.com/mruby/mruby/tree/f601369)（mruby 4.1.0-dev）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `mrbgems/mruby-compiler/src/mruby_compat.c` | L209 | [查看](https://github.com/mruby/mruby/blob/f601369/mrbgems/mruby-compiler/src/mruby_compat.c#L209) |
| `mrbgems/mruby-compiler/src/codegen.c` | L318 | [查看](https://github.com/mruby/mruby/blob/f601369/mrbgems/mruby-compiler/src/codegen.c#L318) |
| `src/vm.c` | L4113 | [查看](https://github.com/mruby/mruby/blob/f601369/src/vm.c#L4113) |

<!-- source-index:end -->
