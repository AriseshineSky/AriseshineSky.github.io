---
title: Ruby 源码研究
icon: fas fa-gem
blurb: 以 CRuby 4.0.3 为主线的运行时笔记：值表示与对象布局、ISeq 与 YARV 指令、一栈一帧的调用栈、方法查找与内联缓存、类与 iclass、并发与 JIT。全部结论对着源码行号与可复现探针。
order: 1
group: ruby
---

这个专栏只读 **CRuby**（官方实现），目标是回答"我写的这行 Ruby，运行时到底做了什么"。

对照版本：**CRuby 4.0.3**（`ruby 4.0.3 (2026-04-21 revision 85ddef263a) +PRISM`），源码钉在
[`ruby/ruby@v4.0.3`](https://github.com/ruby/ruby/tree/v4.0.3) 上。文中 `file:line` 与文末的
permalink 都以该 tag 为准，所以上游改动不会让链接指错位置。

## 导读：运行时的三篇

1. [CRuby 的 8 个关键机制：从 RBasic 到 YJIT](/posts/cruby-eight-mechanisms/) —
   值表示、ISeq、调用栈、方法查找、GC、并发、内建库与 C 扩展、JIT，一篇建立全局地图
2. [CRuby 是怎么跑起来的：Prism → ISeq → YARV 一栈一帧的 VM](/posts/cruby-runtime-pipeline/) —
   四个阶段逐段拆开：Prism 解析、`pm_compile_node` 生成指令、计算 goto 分发、`stack_max` 与帧布局；
   实测线程 11912 帧 / Fiber 1487 帧
3. [CRuby 的类是怎么构建出来的：从 rb_define_class 到 defineclass 指令](/posts/cruby-class-building/) —
   `RClass` + `rb_classext_t`、`defineclass` 指令、include/prepend 生成的 iclass、单例类、常量表
4. [从官方文档到源码：Ruby 文档的使用路线](/posts/rdoc/) — **方法篇**：用 `ri`、`make rdoc`、注册宏三步把 `Array#map` 这类方法名定位到 `rb_ary_collect` 这样的 C 函数，再回到上面三篇读机制

## 相关专栏

找不到某个方法的 C 实现时，先走 [文档 → 注册宏 → C 函数](/posts/rdoc/) 这条路，别在 `array.c` 里瞎翻。

- [CRuby GC 源码研究](/learning/ruby-gc/) — RVALUE 与 size pool、GC 触发线、写屏障与分代
- [CRuby 源码笔记](/learning/cruby/) — Ruby::Box 的进程内命名空间隔离
- [协程实现研究](/learning/coroutine/) — 其中[Ruby Fiber 的 C 层解剖](/posts/ruby-fiber-c-internals/)
  用 4.1.0dev（`e83592ba14`）拆 `cont.c`：栈池与守卫页、`coroutine_transfer`、resume 图的三条不变量，
  以及 Fiber 与 Thread 的六项 C 层对照（创建 1.4 µs vs 28 µs、切换 95 ns vs 3.1 µs）

## 分章笔记（重写中）

仓库里 `ruby-notes/` 的八章笔记原先以 mruby 为主线（它的 `src/` 小、读起来快），现在正在**逐章改写成
CRuby**，目标章节：

1. 类与对象布局 —— `RClass` / `rb_classext_t` / `RBasic` 标志位，对照 `class.c`
2. 方法表与查找 —— `rb_method_entry_t` / cme / 全局方法缓存，对照 `vm_method.c`
3. 祖先链与 iclass —— `include` / `prepend` / `origin_`，对照 `class.c` 与 `vm_insnhelper.c`
4. 解析与 AST —— Prism 的 `pm_node_t` 与 `Prism.parse`，对照 `prism/`
5. 编译与指令集 —— `pm_compile_node`、ISEQ 的 `stack_max`、特化指令
6. VM、栈与帧 —— `vm_exec_core`、`rb_control_frame_t`、`vm_push_frame`
7. 常量与哈希表 —— `const_tbl`、`rb_id_table`、词法作用域查找
8. 并发与 JIT —— GVL / Fiber / Ractor / M:N、YJIT 与 RJIT

## 读法

1. 先读导读第一篇，把八个机制的"入口函数"记住
2. 第二篇跟着一条表达式走完四段，理解 `stack_max` 与 `vm_stack`
3. 第三篇回到类系统，重点看 iclass 为什么能"插队"而不改 `superclass`
4. 之后按需钻进 GC / 并发 / JIT —— 每篇都最好配一个能跑出来的探针

```bash
ruby -v                                   # 4.0.3 +PRISM
ruby --dump=insns -e 'a = [1,2].map { |x| x * 2 }'
ruby -e 'p RubyVM::InstructionSequence.of(method(:puts)).class'   # C 方法没有 ISeq
```

## 延伸阅读

- [Ruby 的 include、extend、prepend 与方法查找链](/posts/ruby-include-extend-prepend-lookup/) ——
  从用户层看 `ancestors` / `singleton_class` / `super` / `ActiveSupport::Concern` 的 `extend` 规则，
  和本栏目的 iclass 源码篇互为表里
- [class_eval、instance_eval、module_eval 的区别](/posts/ruby-class-eval-instance-eval-module-eval/) ——
  `def`/`define_method`/`attr_accessor` 在类上下文与单例上下文分别落到哪张方法表，
  block/string 常量作用域、`instance_exec`/`class_exec`，以及 Rails 里 Concern/routes/模板编译的真实用法
- [线程本地变量：每个线程一份的全局变量](/posts/what-are-thread-local-variables/) ——
  从 `errno`、`_Thread_local`、`ThreadLocal` 讲到 x86-64 的 TLS 块与 `%fs`/`%gs`，
  以及 Ruby 里 `Thread.current[]`（fiber-local）与 `thread_variable_*`（thread-local）的区别和线程池串值修复