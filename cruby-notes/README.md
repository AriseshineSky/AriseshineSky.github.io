# CRuby 源码笔记

读 [CRuby](https://github.com/ruby/ruby)（`ruby/ruby`）实现的中文笔记。和本博客的 [mruby 笔记](../ruby-notes/README.md) 互补：mruby 用来把对象模型读薄，CRuby 用来看"真家伙"怎么在兼容性、性能、实验特性之间取舍。

- 对照版本：**CRuby master**，`ruby 4.1.0dev (2026-11-02T08:40:53Z master e83592ba14)`（本机 `~/src/ruby`）；
  第 2 章另以 **v3.3.8 / v3.4.11** 发行版为准（`iseq.c` 行号与实测都在发行版上，便于复现）
- 文中 `box.c:406`、`internal/class.h:393` 这类行号**均以该 commit 为准**，换版本会漂移
- 官方文档：源码内 `doc/language/*.md`、`NEWS.md`

博客导读：[Ruby::Box：进程内的命名空间隔离](/posts/ruby-box-namespace/)、
[CRuby 的方法存在哪、怎么找：m_tbl、方法查找、super 与变量内存模型](/posts/cruby-methods-memory-model/)

## 目录

| 文档 | 内容 |
|------|------|
| [01-box.md](./01-box.md) | `Ruby::Box` 的实现：`rb_box_t` 的逐字段解剖（身份/加载状态/GC/生命周期）、`rb_classext_t.box` 与 `box_classext_tbl` 的写时复制、`def->box` 与 `current_box_on_cfp` 的帧级判定、常量/方法查找与缓存失效、per-box 全局变量与 require 状态、原生扩展的每 box 拷贝、代价清单 |
| [02-lex-parse-iseq.md](./02-lex-parse-iseq.md) | 源码到字节码：Prism 词法（换行是 token）、Prism AST（带 location、错误恢复）、Prism/parse.y 两条前端、AST→ISeq 的节点映射与 `[LiCa]` 事件位、`to_a` 的 14 个字段、`to_binary` 的 `YARB` 头与版本校验、ISeq 在内存里的三层（imemo 槽 / constant body / `iseq_encoded`）与 direct threading，以及对 ELF 的逐项对照 |
| [03-bytecode.md](./03-bytecode.md) | YARV 字节码（4.1.0dev）：程序存储形状（ISeq 树 + 每节点扁平 `VALUE[]` + `to_a` 嵌套数组 + `YARB` 索引 arena）、`iseq_encoded` 的指令/操作数布局与宽度表、`insns.def` → `vm.inc` 的生成、Prism → 链表 → 字节码的编码过程、五道编译期优化、`IC`/`IVC`/`CALL_DATA` 内联缓存与 ci 位域、`vm_exec_core` 的 direct-threaded 派发与 `opt_plus` 回退、行号/`catch_table` 元数据、trace/ZJIT 变体与 `YARB` 二进制，附 228 行可跑的迷你 YARV |
| [04-iseq-memory.md](./04-iseq-memory.md) | ISeq 的 C 层生命周期：`rb_iseq_struct`（40 B imemo + `ZALLOC` body + aux union）、`iseq_alloc` 的两次分配、附属块清单（`iseq_encoded`/`insns_info`/`is_entries`/`call_data`/`catch_table`/`mark_bits`…）、`mark_bits` 位图如何让 GC 分辨"操作数 vs 对象引用"、四类内联缓存各自标记什么、`rb_iseq_free` 的三条前置动作（清 IC、通知 YJIT、清 original）、`rb_iseq_memsize` 的逐项计量、lazy-load 与子 iseq 独立的实测（496+896=1392） |
| [lab/iseq_layout.rb](./lab/iseq_layout.rb) | 用 Fiddle + `/proc/self/maps` 打印一个方法的 ISeq 三层地址，并解码 `iseq_encoded` 的前若干 word（指令标签 / VALUE / 指针） |
| [examples/yarv_mini.c](./examples/yarv_mini.c) | 228 行迷你 YARV：复刻 `[opcode][操作数]` 布局、宽度表、相对跳转与 `opt_plus` 回退，手写 `sum(n)` 的字节码并断言 `sum(10)==45` |

## 阅读前先立四句话

1. **box 隔离的是定义空间，不是堆**。对象共享一个 GC 堆；被隔离的是"这个名字在这里解析成什么"。
2. **类定义早就是间接的**：`struct RClass` 只有对象头，真正的定义在 `rb_classext_t` 里。box 只是给 classext 加了一个"属于哪个 box"的维度。
3. **写时复制**：内建类在 master box 里创建、默认可共享；某个 box 第一次改写它时，复制一份 classext 挂进 `box_classext_tbl`。
4. **box 是代码的属性**：方法帧看 `cme->def->box`，TOP 帧看栈上的 `VM_ENV_BOX`。所以同一个线程里可以同时存在多个 box。

## 怎么验证

```bash
cd ~/src/ruby
make -j"$(nproc)"
RUBY_BOX=1 ./ruby -W:no-experimental -e 'p Ruby::Box.current, Ruby::Box.enabled?'
```

- `RUBY_BOX=1` 只在进程启动时生效；其他值等于关闭（`box.c:1096`）。
- 想看每个 box 的 classext，需要 `RUBY_DEBUG=1` 构建，然后调用 `dump_classext(String)`（`box.c:1230` 起）。
- 章节里的四段实验都写了完整脚本与真实输出，可直接复制运行。

## 章节涉及的源码位置

| 主题 | 文件 | 入口 |
|------|------|------|
| box 结构与生命周期 | `box.c`、`internal/box.h` | 字段 `internal/box.h:14`；`box_entry_initialize`（`box.c:170`）、`rb_box_entry_mark`（`:224`）、`box_entry_free`（`:309`） |
| box 创建与启动顺序 | `box.c`、`ruby.c`、`vm.c` | `box_initialize`（`box.c:406`）、`initialize_master_box`（`:930`）、`rb_initialize_mandatory_boxes`（`:1016`）、`Init_top_self`（`vm.c:5171`） |
| classext 与 COW | `internal/class.h`、`class.c` | `RCLASS_EXT_READABLE`（`internal/class.h:393`）、`rb_class_duplicate_classext`（`class.c:329`） |
| 帧级 box | `vm.c`、`vm_core.h`、`method.h` | `current_box_on_cfp`（`vm.c:3423`）、`VM_ENV_BOX`（`vm_core.h:1712`） |
| 方法定义与失效 | `vm_method.c` | `def->box`（`:1228`）、`clear_method_cache_by_id_in_class`（`:462`） |
| 全局变量 | `variable.c` | `gvar_use_box_tbl`（`:1052`） |
| require / 扩展 | `load.c`、`box.c` | `rb_provide`（`load.c:717`）、`rb_box_local_extension`（`box.c:877`） |
| 字节码编码 | `compile.c`、`insns.def` | `iseq_set_sequence`（`:2695`）、`iseq_optimize`（`:4649`）、`rb_iseq_translate_threaded_code`（`:1016`） |
| 字节码执行 | `vm_exec.c`、`vm_exec.h`、`vm.inc` | `vm_exec_core`（`:59`）、`INSN_ENTRY`（`vm_exec.h:80`）、`GET_OPERAND`（`vm_insnhelper.h:98`） |
| 调用与缓存 | `vm_insnhelper.c`、`vm_callinfo.h` | `vm_sendish`（`:6364`）、`rb_call_data`（`:607`）、`vm_ci_*`（`:146`） |
| 指令流元数据 | `iseq.h`、`iseq.c` | `iseq_insn_info_entry`（`:334`）、`rb_catch_type`（`:351`）、`rb_iseq_disasm` |

## 后续可扩展

对象形状（shape）与 ivar 布局、GC 的写屏障与 box（`gc.c` 里的 `gc_mark_classext_*`）、
`RubyVM::InstructionSequence` 与 box 的边界、Ractor 与 box 能否共存、
以及 `cc_tbl` 移出 classext 之后（`doc/language/box.md:351` 的 TODO）COW 频率会降到什么程度。
字节码一章之后可以继续：YJIT/ZJIT 如何消费 iseq（HIR、类型推断、side exit）、
`YARB` 二进制的完整字段与 bootsnap 的缓存策略、`trace_*` 指令与 `TracePoint` 的性能代价。

## 维护

- 行号绑定 `e83592ba14`；升级版本后每章开头与正文里的 `file:line` 需要一起重核。
- 每章末尾有「自测」与「延伸」，新增章节时保持这个结构。
- 实验代码直接写在章节里，能复制粘贴跑；修改章节时请一并重跑实验。