---
title: CRuby 源码笔记
icon: fas fa-cube
order: 3
blurb: 读 CRuby 源码的中文笔记，与 mruby 专栏互补：看 CRuby 在兼容性、性能与实验特性之间怎么取舍。
---

读 [CRuby](https://github.com/ruby/ruby) 源码的中文笔记。与本博客的 [Ruby 源码研究](/learning/ruby/) 互补：那里用 mruby 把对象模型读薄，这里看 CRuby 在兼容性、性能、实验特性之间怎么取舍。

对照版本：**CRuby master**，`ruby 4.1.0dev (2026-11-02T08:40:53Z master e83592ba14)`。

## 导读

- [Ruby::Box：进程内的命名空间隔离](/posts/ruby-box-namespace/) — 为什么需要 box、它隔离了什么、三套机制（classext COW / 帧级 box / per-box 状态）与代价

## 分章笔记（仓库内）

源文件在站点仓库 [`cruby-notes/`](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/cruby-notes)：

1. [Ruby::Box 如何实现命名空间隔离](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/cruby-notes/01-box.md) — `rb_classext_t.box`、`box_classext_tbl` 写时复制、`def->box` 与 `current_box_on_cfp`、常量/方法缓存失效、per-box 全局变量与 require、原生扩展每 box 拷贝、代价清单
2. [从源码到字节码：Prism → AST → ISeq，以及它和 ELF 的根本差别](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/cruby-notes/02-lex-parse-iseq.md) — 换行是 token、Prism AST 的 location 与错误恢复、两条前端、AST→ISeq 节点映射与事件位、`to_a` 十四字段、`YARB` 头与版本校验、无 verifier 的风险、ELF 段表/`.bss`/`ld.so`/重定位逐项对照与两份 `/proc/pid/maps` 实测

## 推荐阅读顺序

1. 先读导读博文，理解"隔离定义空间而不是堆"这句话
2. `doc/language/box.md`（357 行）——把语义与已知问题过一遍，比读代码快
3. 第 1 章 §1.4（classext COW）→ §1.5（帧级 box）——两条主线
4. 自己用 `RUBY_BOX=1 ./ruby` 跑一遍章末四段实验，再回头看 `vm.c:3423`
5. 第 2 章可以独立读：先用 `Prism.lex` / `Prism.parse` 建立"token → 树"的直觉，再看 `disasm`，
   最后用 `readelf -lW` 与 `/proc/pid/maps` 把 ELF 和 ISeq 的差别落到具体字节上

## 结论速记

- box 隔离类/模块定义、常量、全局变量、`require` 状态；对象与 GC 堆是共享的
- 内建类（master box 里创建）才 boxable；box 内新建的类只属于那个 box
- 读路径先看 `RCLASS_PRIME_CLASSEXT_READABLE_P`，一旦有 box 改过就变慢
- 写路径 COW：复制 `m_tbl`/`const_tbl`/`fields`/`cvc_tbl`，清空 `cc_tbl`、共享 `super`
- `box::FOO` 能工作，因为 Box 对象的常量表指向 box 内 `Object` 的常量表（`box.c:428`）
- box 属于代码：方法帧看 `cme->def->box`，所以 main 的 proc 在 box 里仍按 main 解析
- 代价：COW 触发频繁、`rb_funcall` 全局缓存按 box 分 key、仍是实验特性

## 本机源码与构建

- 源码：`~/src/ruby`（master，`e83592ba14`）
- 构建：`make -j"$(nproc)"`，产物 `./ruby`
- 启用：`RUBY_BOX=1 ./ruby -W:no-experimental ...`（实验特性默认关闭）
- 调试：`RUBY_DEBUG=1` 构建后有 `dump_classext(String)` 可以打印每个 box 的 classext

## 后续可扩展

对象形状（shape）与 ivar 布局、GC 写屏障与 box、Ractor 与 box 的共存、
`cc_tbl` 移出 classext 后的 COW 频率。