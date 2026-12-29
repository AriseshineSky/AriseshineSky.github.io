---
title: CRuby 源码笔记
icon: fas fa-cube
blurb: 读 CRuby 源码的中文笔记，与 mruby 专栏互补：看 CRuby 在兼容性、性能与实验特性之间怎么取舍。
order: 2
group: ruby
---

读 [CRuby](https://github.com/ruby/ruby) 源码的中文笔记。与本博客的 [Ruby 源码研究](/learning/ruby/) 互补：那里用 mruby 把对象模型读薄，这里看 CRuby 在兼容性、性能、实验特性之间怎么取舍。

对照版本：**CRuby master**，`ruby 4.1.0dev (2026-11-02T08:40:53Z master e83592ba14)`。

## 导读

- [CRuby 内部术语地图：对象系统、shape、方法查找、GC 与 VM](/posts/cruby-internals-glossary/) — 按层串起 `VALUE`/`RBasic`、shape 树、`RClass`/`m_tbl`、ISeq/帧、heap page 与 GC 位图，配术语速查表和阅读路线
- [Ruby::Box：进程内的命名空间隔离](/posts/ruby-box-namespace/) — 为什么需要 box、它隔离了什么、三套机制（classext COW / 帧级 box / per-box 状态）与代价
- [从官方文档到源码：Ruby 文档的使用路线](/posts/rdoc/) — 定位方法：`ri` / "Show source" / `make rdoc` / grep 注册宏，把 Ruby 方法名映到下面各章引用的 `file:line`
- [CRuby 的方法存在哪、怎么找：m_tbl、方法查找、super 与变量内存模型](/posts/cruby-methods-memory-model/) — `m_tbl`/method entry/definition、`cc_tbl` 缓存与 `search_method0`、`super` 用 `RCLASS_SUPER(RCLASS_ORIGIN(...))`、实例/类/类变量与类体局部变量的内存位置，配对象模型与栈帧图
- 方法内存模型的五篇详版（同一 commit `e83592ba14`，各自可独立读）：
  - [执行上下文 ec 与帧链 cfp](/posts/cruby-execution-context-frames/) — `ec` 属于 fiber、`vm_stack` 值栈往上/帧往下、7 个 cfp 槽、默认 128K/16K words 与实测递归深度
  - [环境指针 ep 解剖](/posts/cruby-ep-environment-pointer/) — `ep[1]/ep[0]/ep[-1]/ep[-2]` 各是什么、`LOCAL` 位决定 specval 的三种含义、局部变量倒序编号与 `getlocal` 操作数换算
  - [实例变量存在哪：shape、内联字段与 imemo_fields](/posts/cruby-ivar-shape-fields/) — `RObject.as.ary` 内联容量、shape 树分叉与回溯、四条写路径、GC 标记与 compaction 收回字段
  - [类对象结构：RClass、rb_classext_t 与单例类](/posts/cruby-rclass-classext-singleton/) — classext 全字段表、类对象的 `klass` 是单例类、`prepend` 与 origin、类对象的面积从哪来
  - [块环境逃逸：rb_env_t、imemo_env 与 bmethod](/posts/cruby-block-env-escape/) — 搬迁顺序、写屏障、bmethod 帧的 `self`/`specval`，用 `count_imemo_objects` 把逃逸时机量出来
- [CRuby 的类与单例类：同一个 RClass，差在 FL_SINGLETON、attached_object 和谁给谁当类](/posts/cruby-class-vs-singleton-class/) — `FL_SINGLETON` 位与 `classext.as` 三分 union、`make_metaclass`/`make_singleton_class` 两条构造路径、`class_real` 为什么跳过单例类、`def self.x` 的落点与元类 super 链、不能 new/继承/复制与 GC 强引用
- [CRuby 的对象结构：RBasic、RObject、对象分配与 object_id](/posts/cruby-object-rbasic-robject/) — `VALUE` 立即值编码、`RBasic` 头与 `flags`/`shape_id`、`RObject` 内嵌/外挂字段、`Object.new` 的分配函数链、`max_iv_count` 与 size class、`object_id` 的 `SHAPE_OBJ_ID` 转移与 `rb_obj_fields` 分派
- [CRuby shape 系统的边界](/posts/cruby-shape-system/) — 跨版本差异（freeze 一位、object_id 一次转移）、容量与 127 的分水岭、8 次分叉后退化、T_CLASS 的 shape 镜像
- [沿着一个实例变量的生命周期读 CRuby：从 `@name = 'Sky'` 到 Shape IC](/posts/cruby-ivar-lifecycle-reading-path/) — 沿一个 ivar 的创建、读取、修改、删除串起动态 API 与 YARV 指令、Shape 转移、单/多 Ractor 并发和每指令 IVC，配 7 天阅读计划
- [Object Shapes 提案（Feature #18776）](/posts/cruby-object-shapes-proposal/) — 2022 原始设计：全局 shape 树与转移、IC 只比 shape ID、frozen/embedded 编码、65,536 上限与 32 位方案、评审要点与合入后演进

## 分章笔记（仓库内）

源文件在站点仓库 [`cruby-notes/`](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/cruby-notes)：

1. [Ruby::Box 如何实现命名空间隔离](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/cruby-notes/01-box.md) — `rb_classext_t.box`、`box_classext_tbl` 写时复制、`def->box` 与 `current_box_on_cfp`、常量/方法缓存失效、per-box 全局变量与 require、原生扩展每 box 拷贝、代价清单
2. [从源码到字节码：Prism → AST → ISeq，以及它和 ELF 的根本差别](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/cruby-notes/02-lex-parse-iseq.md) — 换行是 token、Prism AST 的 location 与错误恢复、两条前端、AST→ISeq 节点映射与事件位、`to_a` 十四字段、`YARB` 头与版本校验、无 verifier 的风险、ELF 段表/`.bss`/`ld.so`/重定位逐项对照与两份 `/proc/pid/maps` 实测
3. [YARV 字节码：指令流、操作数与 dispatch 循环](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/cruby-notes/03-bytecode.md) — 程序存储形状（ISeq 树 vs 扁平 `VALUE[]`，`to_a` 嵌套 vs `YARB` 索引）、`iseq_encoded` 的 `[opcode][操作数…]` 布局与宽度表、局部变量下标为什么是 `k+3`、`insns.def` → `vm.inc`/`insns_info.inc`/`vmtc.inc` 的生成、Prism 链表到字节码的编码与五道编译期优化（可逐个关掉验证）、`IC`/`IVC`/`CALL_DATA` 与 ci 位域打包、`vm_exec_core` 的 direct-threaded 派发与 `opt_plus` 的 PC 回退、行号/`catch_table`、trace/ZJIT 变体、`YARB` 头部版本，附 228 行可跑的迷你 YARV
4. [ISeq 的生命周期：C 层怎么分配、标记、释放这份字节码](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/cruby-notes/04-iseq-memory.md) — `rb_iseq_struct` 的三段布局、`iseq_alloc` 的 imemo+ZALLOC 两次分配、附属块清单与 `rb_iseq_free` 的逐项对称、`mark_bits` 位图（哪些字是对象引用）与四类内联缓存的标记差异、YJIT/`ISEQ_TRANSLATED` 的释放钩子、`memsize` 只算自己不算子 iseq（496+896=1392 实测）

## 推荐阅读顺序

1. 先读导读博文，理解"隔离定义空间而不是堆"这句话
2. `doc/language/box.md`（357 行）——把语义与已知问题过一遍，比读代码快
3. 第 1 章 §1.4（classext COW）→ §1.5（帧级 box）——两条主线
4. 自己用 `RUBY_BOX=1 ./ruby` 跑一遍章末四段实验，再回头看 `vm.c:3423`
5. 第 2 章可以独立读：先用 `Prism.lex` / `Prism.parse` 建立"token → 树"的直觉，再看 `disasm`，
   最后用 `readelf -lW` 与 `/proc/pid/maps` 把 ELF 和 ISeq 的差别落到具体字节上
6. 第 3 章建议配着源码读：`--dump=insns` 看形态 → `vm_core.h` 对字段 → `insns.def` 与 `vm.inc`
   对一条指令 → `iseq_set_sequence` 看编码 → `vm_exec.h`/`vm_exec.c` 看派发；最后跑
   `cruby-notes/examples/yarv_mini.c` 把布局复述一遍

## 结论速记

- box 隔离类/模块定义、常量、全局变量、`require` 状态；对象与 GC 堆是共享的
- 内建类（master box 里创建）才 boxable；box 内新建的类只属于那个 box
- 读路径先看 `RCLASS_PRIME_CLASSEXT_READABLE_P`，一旦有 box 改过就变慢
- 写路径 COW：复制 `m_tbl`/`const_tbl`/`fields`/`cvc_tbl`，清空 `cc_tbl`、共享 `super`
- `box::FOO` 能工作，因为 Box 对象的常量表指向 box 内 `Object` 的常量表（`box.c:428`）
- box 属于代码：方法帧看 `cme->def->box`，所以 main 的 proc 在 box 里仍按 main 解析
- 代价：COW 触发频繁、`rb_funcall` 全局缓存按 box 分 key、仍是实验特性
- 字节码是一块 `VALUE` 数组：`[opcode][操作数…]`，宽度 = `1 + 操作数个数`；运行期槽位被换成 label 地址
- 跳转存相对偏移（基准是下一条指令），局部变量下标 = 序号 + 3（`ep[0]` 是 flags）
- `getlocal_WC_0` / `putobject_INT2FIX_1_` 是编译期"操作数合一"的产物；关掉 `operands_unification` 就变回通用形式
- `opt_plus` 快路径失败时把 PC 退回指令头，直接跳 `opt_send_without_block`，两者共享同一份 `CALL_DATA`
- 程序存储是"树 + 数组"：ISeq 节点靠 `parent_iseq`/`TS_ISEQ`/catch 表连成树，节点内部是扁平 `VALUE[]`；`to_a` 展开为嵌套数组，`YARB` 压为偏移数组 + 索引

## 本机源码与构建

- 源码：`~/src/ruby`（master，`e83592ba14`）
- 构建：`make -j"$(nproc)"`，产物 `./ruby`
- 启用：`RUBY_BOX=1 ./ruby -W:no-experimental ...`（实验特性默认关闭）
- 调试：`RUBY_DEBUG=1` 构建后有 `dump_classext(String)` 可以打印每个 box 的 classext
- 字节码：`./ruby --dump=insns file.rb`、`RubyVM::InstructionSequence.compile_option`、`to_a`/`to_binary`
- 示例：`cruby-notes/examples/yarv_mini.c`（228 行迷你 YARV，`cc -std=c11 -Wall -Wextra -Werror` 可编译）

## 后续可扩展

GC 写屏障与 box、Ractor 与 box 的共存、
`cc_tbl` 移出 classext 后的 COW 频率；字节码之后可继续：YJIT/ZJIT 如何消费 iseq、
`YARB` 的完整字段与 bootsnap 缓存策略、`trace_*` 与 `TracePoint` 的性能代价。