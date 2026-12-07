# 第 2 章 · 从源码到字节码：Prism → AST → ISeq，以及它和 ELF 的根本差别

> 对照 **CRuby v3.3.8**（`ruby 3.3.8 (2025-04-09 revision b200bad6cd)`）与 **v3.4.11**（`+PRISM`）。
> `iseq.c` 行号以 v3.3.8 为准；实测数据来自本机。
> 系列导航：[CRuby 源码笔记](./README.md)。

一条 Ruby 源码要走四步才变成可执行的东西：**词法 → 语法（AST）→ 字节码（ISeq）→ 执行/序列化**。
而它和 C 程序"编译成 ELF 由 kernel 加载"是两套完全不同的模型——**Ruby 没有链接器，也没有
`execve` 意义上的装载**。这一章把两条链路并排走一遍。

## 1. 两条前端：parse.y 与 Prism

| | 传统前端 | Prism（3.3 可选，3.4 默认） |
| --- | --- | --- |
| 入口 | `parse.y`（yacc 语法） | `prism/`（手写递归下降 + C 实现） |
| 产物 | `NODE_*` 树 + `iseq_compile` | `pm_node_t` 树 + `prism_compile.c` 直接生成 iseq |
| 怎么切 | `--parser=parse.y` | `--parser=prism` |

```bash
$ ruby -v
ruby 3.4.11 (2026-09-23 revision 592f1ffdb3) +PRISM [x86_64-linux]   # +PRISM = 默认走 Prism
```

容易误解的一点：`RubyVM::AbstractSyntaxTree.parse` **不是** Prism 的树。它在 3.3/3.4 上都能返回
`RubyVM::AbstractSyntaxTree::Node`，那是**旧 AST 形状的包装**；想拿真正的 Prism 树要用 `Prism.parse`。
把两者混着讲，是很多文章读起来别扭的原因。

## 2. 词法：`Prism.lex` 给的是 token 流

```ruby
require "prism"
Prism.lex("a = 1 + 2\nfoo(a)\n").value
# => [[:IDENTIFIER, "a"], [:EQUAL, "="], [:INTEGER, "1"], [:PLUS, "+"],
#     [:INTEGER, "2"], [:NEWLINE, "\n"], [:IDENTIFIER, "foo"], [:PARENTHESIS_LEFT, "("]]
```

几个值得注意的设计：

- **换行是 token**（`:NEWLINE`）。Ruby 的语句分隔靠它，而不是靠分号或缩进，这是"省略 `;`"的实现基础。
- token 自带 **`location`**（起止行列）与 **`lex_state`**：同一个 `-` 是二元减号、一元负号还是
  字符串插值的一部分，由状态机决定。
- 注释默认不产出 token，但保留位置信息给 `Prism.parse_comments`。

对照 C：`gcc -E` 之后是 token 流，但 C 的"换行"在预处理阶段就被吃掉了；Ruby 的换行是语法的一部分。

## 3. 语法：AST 是带位置的树

```ruby
tree = Prism.parse("a = 1 + 2\nfoo(a)\n").value
tree.class                      # => Prism::ProgramNode
tree.statements.body.map(&:class)
# => [Prism::LocalVariableWriteNode, Prism::CallNode]
n = tree.statements.body.first
n.location                      # => (1,0)-(1,9)
```

节点命名几乎就是语法本身：`CallNode`（方法调用）、`LocalVariableWriteNode`、`IfNode`、`DefNode`、
`StringNode`、`BlockNode`……每个节点带 **location**（行列、字节偏移），这是后面行号表、错误信息、
`#__LINE__` 与调试器能工作的原料。

Prism 还有两个工程上的优点：

1. **错误恢复**：`Prism.parse("def f(;")` 不抛异常，返回带 `errors` 的树 + 部分 AST——编辑器/LSP
   就是靠这个在代码写坏时继续给提示；
2. **AST 是稳定 API**：`Prism.parse` 的树形状被当公共接口，`RubyVM::AbstractSyntaxTree` 反而不是。

## 4. AST → 字节码：`compile` 与 `disasm`

```ruby
src  = "def add(a, b); a + b; end"
iseq = RubyVM::InstructionSequence.compile(src, "demo.rb", "/tmp/demo.rb", 1)
puts iseq.disasm
```

```text
== disasm: #<ISeq:<compiled>@demo.rb:1 (1,0)-(1,3)>
0000 definemethod    :add, add   (   1)[Li]
0003 putobject       :add
0005 leave

== disasm: #<ISeq:add@demo.rb:1 (1,0)-(1,3)>
local table (size: 2, argc: 2 [opts: 0, rest: -1, post: 0, block: -1])
[ 2] a@0<Arg>   [ 1] b@1<Arg>
0000 getlocal_WC_0  a@0            (   2)[LiCa]
0002 getlocal_WC_0  b@0
0004 opt_plus       <calldata!mid:+, argc:1, ARGS_SIMPLE>[CcCr]
0006 leave                        (   3)[Re]
```

节点到指令的映射是"一节点一指令（或几条）"的直接翻译：

| Prism 节点 | 生成的指令 | 说明 |
| --- | --- | --- |
| `DefNode` | `definemethod` | 同时把方法体编译成**子 iseq** |
| `LocalVariableReadNode` | `getlocal_WC_0` | `WC_0`/`WC_1` 是特化变体：把操作数编进指令名，省一次 operands 读取 |
| `CallNode`（带已知操作符） | `opt_plus` / `opt_send_without_block` | 先试内联快路径，否则走方法查找 |
| `IntegerNode` / `StringNode` | `putobject` / `putstring` | 常量池引用 |
| `IfNode` | `branchif` / `jump` | 跳转目标在编译期回填 |
| `BlockNode` | `send` + `send` 上的 block iseq | 块是独立 iseq |

`[LiCa]`、`[CcCr]` 这类标记是 **事件位**：`Li`=行事件、`Ca`=调用事件、`Re`=return 事件，
调试器、`TracePoint`、profiler 就靠它们把字节码位置映射回源码位置。

`compile_option` 里能看到优化开关（本机）：

```text
{:inline_const_cache=>true, :peephole_optimization=>true, :specialized_instruction=>true,
 :operands_unification=>true, :tailcall_optimization=>false, :frozen_string_literal=>false, ...}
```

所以"Ruby 是解释执行"这句话要打补丁：**它有编译期优化**（常量缓存、专用指令、peephole），
只是没有机器码（除非开 YJIT）。

## 5. ISeq 里到底存了什么

`iseq.to_a` 是理解 ISeq 结构最快的入口，刚好 14 个字段：

| # | 字段 | 本机例子 |
| --- | --- | --- |
| 0 | magic | `"YARVInstructionSequence/SimpleDataFormat"` |
| 1–3 | major / minor / format | `3, 3, 1` |
| 4 | misc | `{arg_size:, local_size:, stack_max:, node_id:, code_location:}` |
| 5–8 | label / path / absolute_path / first_lineno | `"<compiled>"`, `"demo.rb"`, … |
| 9 | type | `:top` / `:method` / `:block` / `:class` … |
| 10 | locals | 局部变量表（名字 + 槽位） |
| 11 | params | argc / optional / rest / block / keyword |
| 12 | catch_table | `rescue`/`ensure`/`break` 的跳转表 |
| 13 | bytecode | 指令数组（每条是 `[opcode, operands…]`） |

三个容易忽略的点：

- **`stack_max` 是编译期算出来的**：VM 据此在栈上开帧，不需要运行时探测；
- **子 iseq 是嵌套的**：`definemethod`/`send` 引用的块各自是独立 ISeq，`iseq.each_child` 能遍历；
- **常量池里放的是 Ruby 对象**（`putobject` 的 `:add`、字符串字面量），不是 ELF 那种数字偏移。

## 6. 字节码怎么保存：`to_binary` / `load_from_binary`

```ruby
b = RubyVM::InstructionSequence.compile("1+2").to_binary
b.bytesize                                   # => 184
b[0, 16].unpack("C*")                        # => [89,65,82,66, 3,0,0,0, 3,0,0,0, 184,0,0,0]
```

- 前 4 字节是 **`YARB`**（`RUBY` 反过来），然后是 **4 字节格式版本**（本机 3.3.8 与 3.4.11 都是 3）；
- 之后是各 ISeq 的元数据、id 表、对象表（常量/字符串/符号），具体字段由 `rb_iseq_ibf_dump()`
  决定，属于实现细节，不应依赖；
- 两种损坏方式，错误信息都很直白：

```text
改 magic    -> RuntimeError: unknown binary format
改版本号 3→9 -> RuntimeError: unmatched version file (9.3 for 3.3)
```

这就是"**升级 Ruby 后旧的字节码缓存必须全部失效**"的底层原因：版本号变了，`load_from_binary`
直接拒绝。

**一个必须知道的警告**，来自 `iseq.c` 的注释原文：

```text
This loader does not have a verifier, so that loading broken/modified
binary causes critical problem.  You should not load binary data provided by others.
```

也就是说 `load_from_binary` **不做安全校验**：它没有 ELF 那样的段权限、没有签名、没有边界检查。
所以：

- 只能加载**自己生成**的字节码（例如 bootsnap 的缓存）；
- 永远不要把别人给的 `.bin`、或从网络下载的 iseq 喂给 `load_from_binary`；
- 反过来说，ELF 由 kernel 做基本校验 + `PT_GNU_STACK`/`W^X` 等保护，而 iseq 没有任何一层。

## 7. 对照 ELF：从"装载"到"链接"全都不一样

先看 C 这边（本机 gcc 16.2.1）：

```text
$ size hello
   text    data     bss     dec     hex filename
   1459     600       8    2067     813 hello

$ readelf -lW hello
  INTERP  0x0003ac 0x0003ac ... R      [Requesting program interpreter: /lib64/ld-linux-x86-64.so.2]
  LOAD    0x000000 0x000000 ... R      ← 只读段（.rodata / .init_array 等）
  LOAD    0x001000 0x1000   ... R E    ← 代码段，mmap 成 PROT_READ|PROT_EXEC
  LOAD    0x002000 0x2000   ... R
  LOAD    0x002dd0 0x3dd0   ... RW  MemSiz 0x260 > FileSiz 0x258   ← 多出来的 8 字节就是 .bss
  DYNAMIC ...
```

执行时的顺序是：**kernel 读 ELF header → 按 `PT_LOAD` 建映射 → 把 `INTERP` 指定的
`ld-linux-x86-64.so.2` 也映射进来 → `ld.so` 处理 `DYNAMIC`/重定位/`PLT`/`GOT` → 跳到 `_start`**。

Ruby 这边只有第一步是"像"的：

| 环节 | C / ELF | Ruby / ISeq |
| --- | --- | --- |
| 谁负责装载 | kernel（`execve`）+ `ld.so` | Ruby 自己（`load_from_binary` / 运行时编译） |
| "代码"在哪 | `PT_LOAD` 的 `R E` 段，**页权限可执行** | Ruby 堆上的 `iseq` 对象 + 字节码数组，**不可执行**（除非 JIT） |
| 符号解析 | `ld.so` 重定位（`R_X86_64_JUMP_SLOT`、`PLT`/`GOT`） | 运行时方法查找 + inline cache（`opt_send_without_block`） |
| 数据段 / bss | `.data` 有初值、`.bss` 只有大小，装载时清零 | 常量池、局部变量表、catch table；堆对象由 GC 管理 |
| 入口 | `_start` → `__libc_start_main` → `main` | `rb_iseq_eval` → VM 循环 → 解释 `iseq` |
| 版本兼容 | ABI 兼容即可（还可静态链接） | 字节码格式版本绑定 Ruby 版本（IBF version） |
| 校验 | kernel 检查 ELF 头 + 段权限；loader 有边界检查 | `load_from_binary` **无 verifier** |
| 共享 | 同一个 `.so`/可执行文件可被多进程 `mmap` 共享物理页 | 每个进程各自持有一份 iseq（fork 后 COW） |

一句话：**ELF 是"给装载器看的布局描述"，ISeq 是"给 VM 看的对象图"**。前者关心"哪个字节落在哪个
页、什么权限"，后者关心"这条指令的操作数指向哪个对象、异常跳到哪"。

## 8. 内存分布对比

C 程序（`hello`）运行时的典型布局：

```text
高地址
  stack             │ argv/env、局部变量、返回地址（向下长）
  vdso / vvar       │ 内核映射给用户态的代码与数据（clock_gettime 等）
  mmap 区           │ libc.so / ld-linux 的 R-X / RW 段
  heap              │ brk 起点往上（malloc）
  .bss              │ 零初始化数据（映射时扩展出 MemSiz - FileSiz）
  .data             │ 有初值的全局/静态
  .rodata           │ 只读常量
  .text             │ 机器码（R E）
低地址
```

CRuby 进程（`ruby -e 'sleep 3'`，本机实测统计）完全不同：

```text
$ awk '{print $2, $6}' /proc/<pid>/maps | sort | uniq -c | sort -rn | head
  45 rw-p                                  ← 匿名：GC 页、malloc arena、iseq、栈池……
  32 ---p                                  ← 线程栈的 guard page
   3 r--p /usr/lib/libc.so.6               ← 依赖的 .so（每个三段：R / R E / RW）
   3 r--p /home/.../enc/encdb.so           ← C 扩展也是普通 ELF .so
   3 r--p /home/.../enc/trans/transdb.so
   ...
   1 r-xp [vdso]
   1 --xp [ffffffffff600000-...] [vsyscall]
```

三点值得注意：

1. **"Ruby 的代码"要分三层看**，三层的映射属性完全不同：

   - `rb_iseq_t` 这个对象头（`vm_core.h:534`，5 个 word = 40 B）住在 **`rw-p` 匿名页**上，
     是 GC 堆里的一个槽位；
   - `rb_iseq_constant_body` 与 `iseq_encoded` 是 `ruby_xmalloc` 出来的 **`[heap]` / 匿名 mmap**，
     GC 靠 `rb_iseq_mark_and_move()`（`iseq.c:319`）+ `mark_bits` 位图（`iseq.c:219`）扫其中的引用；
   - 但 `iseq_encoded[0]` 里存的**不是 opcode 编号，而是 handler 的地址**：默认构建是
     direct threaded code，`vm_exec.h:89` 的 `goto *(void const *)GET_CURRENT_INSN()`
     （`GET_CURRENT_INSN()` = `(*GET_PC())`，`vm_insnhelper.h:84`）直接跳进 libruby 的 `.text`。

   所以"Ruby 程序没有机器码"只说对了一半：指令处理函数一直是机器码，只是它们属于 libruby、
   不属于你的 `.rb`。`iseq_encoded` 本质上是**"指向 libruby 代码的指针数组 + 操作数"**，
   所以它没有可移植的字节序列（要跨进程只能用 `to_binary`）。看自己机器上的实际地址：

   ```bash
   ruby cruby-notes/lab/iseq_layout.rb
   ```
2. **C 扩展是 ELF**：`encdb.so`、`monitor.so` 这类走的是"常规 `dlopen` + 重定位"那条路，
   所以"Ruby 程序里也有 ELF 装载"——只是装载的是扩展，不是你的 `.rb`。
3. **guard page 多**：32 个 `---p` 是线程栈的保护页；Ruby 的线程比 C 程序多得多。

## 9. 一条命令跑完这条链路

```bash
# 1) 词法
ruby -rprism -e 'p Prism.lex("a = 1 + 2\n").value.map { |t,_| t.type }'

# 2) 语法（Prism 树）
ruby -rprism -e 't = Prism.parse("a = 1 + 2\n").value; p t.statements.body.map(&:class)'

# 3) 字节码
ruby -e 'puts RubyVM::InstructionSequence.compile("def f(a); a + 1; end").disasm'

# 4) 结构
ruby -e 'p RubyVM::InstructionSequence.compile("1+2").to_a[0..4]'

# 5) 序列化 + 版本校验
ruby -e 'b = RubyVM::InstructionSequence.compile("1+2").to_binary
         p [b.bytesize, b[0,8]]; b2 = b.dup; b2.setbyte(4, 9)
         begin; RubyVM::InstructionSequence.load_from_binary(b2)
         rescue => e; puts e.class, e.message; end'

# 6) 和 ELF 对照
gcc -O0 -o /tmp/hello hello.c && size /tmp/hello && readelf -lW /tmp/hello | head -20

# 7) ISeq 在内存里的三层：imemo 槽 / constant body / iseq_encoded
ruby cruby-notes/lab/iseq_layout.rb
```

## 10. 自测

1. 为什么"升级 Ruby 之后 bootsnap 缓存必须重建"？如果只改 Ruby 的 patch 版本（3.3.8 → 3.3.9），
   字节码一定失效吗？看哪个字段可以判断。
2. `opt_plus` 和 `opt_send_without_block` 都在"调用方法"，为什么要分成两条指令？各自的快路径是什么？
3. `readelf -lW` 里 `MemSiz > FileSiz` 的那个 LOAD 段说明了 `.bss` 的什么性质？Ruby 里有对应的东西吗？
4. 为什么说 `load_from_binary` 比 `dlopen` 更危险？列出两条具体原因。
