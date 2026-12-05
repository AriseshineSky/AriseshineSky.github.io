---
title: Ruby 源码研究
icon: fas fa-gem
order: 2
blurb: 以 mruby 为主线读 Ruby 实现：对象模型与执行管线两条线、七个章节，对照 mruby 4.1.0-dev 源码逐行核对。
---

阅读 Ruby 实现源码的中文笔记。目前主线是 **[mruby](https://github.com/mruby/mruby)**：它足够小（`src/` 约 2 万行），却包含完整的编译器、寄存器 VM、对象模型与 GC，是理解 Ruby 实现的低成本入口。七章分两条线：**对象模型**（类 / 方法 / 祖先链）与**执行管线**（Prism → 字节码 → VM → 对象与常量）。

对照版本：**mruby 4.1.0-dev**（本机 `~/src/mruby`，commit `f601369`）。文中行号以该版本为准。

## 导读

- [mruby 类是怎么构建出来的](/posts/mruby-class-building/) — 从 `mrb_init_class` 到 `OP_CLASS`，一条流水线的四个工位
- [mruby 是怎么跑起来的](/posts/mruby-runtime-pipeline/) — Prism → 寄存器字节码 → 一栈一帧的 VM，附 mruby/CRuby 差异对照
- [mruby 与 CRuby 的 8 个大区别](/posts/mruby-vs-cruby/) — 交付、字节码、栈、对象、GC、标准库、性能的实测对照

CRuby 自己的 GC（与 mruby 的单代 mark-sweep 正好对照）另开了一个专栏：
[CRuby GC 源码研究](/learning/ruby-gc/) — RVALUE 与 size pool、四条触发线、写屏障与分代、
[全景导读](/posts/cruby-gc-internals/)。

## 分章笔记（仓库内）

源文件在站点仓库 [`ruby-notes/`](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/ruby-notes)：

1. [一个类是怎么被构建出来的](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-notes/01-class.md) — `struct RClass`、启动期四层自举、`OP_CLASS` / `OP_EXEC`、metaclass、常量即命名、三个 C 入口的差异
2. [方法表与方法查找](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-notes/02-method.md) — `mrb_method_t` 双形态、ROM / COW 分层表、墓碑与 undef、aspec 位图、2-way 方法缓存
3. [祖先链与 ICLASS](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-notes/03-ancestry.md) — `include` 共享 `mt` 与去重传播、`prepend` 的 origin 节点、单例类链与 `extend`
4. [解析与 AST](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-notes/04-parse-ast.md) — Prism 前端、`pm_node` arena、`mrb_parser_state` 只是兼容壳、诊断链
5. [代码生成与字节码](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-notes/05-codegen-bytecode.md) — `sp` 即寄存器号、`EXT` 加宽、`int16` 跳转回填、`TDEF` 融合、irep 的 dump/reload
6. [VM、栈与对象](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-notes/06-vm-stack-object.md) — 一栈一帧数组、`OP_SEND` 全流程、`OP_ENTER` 搬运、catch 表、`Class#new` 的静态字节码
7. [常量与哈希表](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-notes/07-constants-hash.md) — 常量在类 `iv` 里、irep 键常量缓存、Hash 的 EA/IB 两态、khash 与符号表
8. [mruby 与 CRuby 差异对照](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-notes/08-mruby-vs-cruby.md) — 字节码/栈/对象尺寸/GC 实测、能力矩阵、迁移检查表、源码索引

## 推荐阅读顺序

1. 导读博文先建立"四件事"心智模型
2. `mrb_init_class()` → `boot_defclass()` → `mrb_class_new()`：先看世界怎么生出来
3. `OP_CLASS` / `OP_EXEC` / `OP_DEF`：把语法和 C 函数接上
4. `mrb_define_method_raw()` ↔ `mrb_vm_find_method()`：注册与查找对称读
5. 最后 `include_module_at()` / `mrb_prepend_module()`：祖先链为什么能保持 O(1) 查找

## 验证优先于通读

```bash
cd ~/src/mruby
rake                                          # build/host/bin/{mruby,mirb,mrbc}
build/host/bin/mirb
printf 'class Foo\n  def hi; 1; end\nend\n' > /tmp/foo.rb
build/host/bin/mrbc -v -o /dev/null /tmp/foo.rb             # 看字节码与 TDEF 融合
```

每条结论最好都能用一个 `-e` 脚本或一次断点复现；只有说得出"哪个函数、哪个字段、哪一步写进去"的笔记才算读完。

## 后续可扩展

`OP_SEND` 与 `mrb_callinfo` 栈帧、`mrb_get_args` 的 aspec 解析细节、GC 对 `MRB_TT_ICLASS` / `MRB_TT_SCLASS` 的特殊处理、`mrb_init_mrbgems` 的初始化顺序、以及和 CRuby 对应机制的差异对照。