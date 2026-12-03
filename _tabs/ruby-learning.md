---
icon: fas fa-gem
order: 2
---

# Ruby 源码研究

阅读 Ruby 实现源码的中文笔记。目前主线是 **[mruby](https://github.com/mruby/mruby)**：它足够小（`src/` 约 2 万行），但对象模型、方法表、VM 调用约定、GC 与 CRuby 是同一套骨架，适合先把"类与方法"这条主线读通。

对照版本：**mruby 4.1.0-dev**（本机 `~/src/mruby`，commit `f601369`）。文中行号以该版本为准。

## 导读

- [mruby 类是怎么构建出来的](/posts/mruby-class-building/) — 从 `mrb_init_class` 到 `OP_CLASS`，一条流水线的四个工位

## 分章笔记（仓库内）

源文件在站点仓库 [`ruby-notes/`](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/ruby-notes)：

1. [一个类是怎么被构建出来的](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-notes/01-class.md) — `struct RClass`、启动期四层自举、`OP_CLASS` / `OP_EXEC`、metaclass、常量即命名、三个 C 入口的差异
2. [方法表与方法查找](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-notes/02-method.md) — `mrb_method_t` 双形态、ROM / COW 分层表、墓碑与 undef、aspec 位图、2-way 方法缓存
3. [祖先链与 ICLASS](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-notes/03-ancestry.md) — `include` 共享 `mt` 与去重传播、`prepend` 的 origin 节点、单例类链与 `extend`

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