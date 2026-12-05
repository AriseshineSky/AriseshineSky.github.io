# mruby 源码研究

阅读 [mruby](https://github.com/mruby/mruby) 源码的中文笔记。目标不是复述 API，而是把**执行链**读通：源码怎么变成字节码、字节码在哪块内存上跑、对象与方法怎么组织；最后与 CRuby 做一次实测对照。

- 对照版本：**mruby 4.1.0-dev**（本机 `~/src/mruby`，commit `f601369`，2026-12-03）
- 文中 `src/class.c:566` 这类行号**均以该 commit 为准**，跨版本会漂移
- 官方文档：[doc/](https://github.com/mruby/mruby/tree/master/doc)、[include/mruby.h](https://github.com/mruby/mruby/blob/master/include/mruby.h)

博客导读：

- [mruby 类是怎么构建出来的](/posts/mruby-class-building/)
- [mruby 是怎么跑起来的](/posts/mruby-runtime-pipeline/)
- [mruby 与 CRuby 的 8 个大区别](/posts/mruby-vs-cruby/)

## 目录

| 文档 | 内容 |
|------|------|
| [01-class.md](./01-class.md) | `struct RClass` 布局、启动期四层自举、`class Foo < Bar` 的字节码与 VM 路径、metaclass、常量为名、C API 对照 |
| [02-method.md](./02-method.md) | `mrb_method_t` 双形态、方法表分层（ROM / COW / tombstone）、注册路径、可见性、方法查找与 2-way 缓存 |
| [03-ancestry.md](./03-ancestry.md) | ICLASS、`include` / `prepend` / `extend`、singleton class 链、`MRB_CLASS_ORIGIN` |
| [04-parse-ast.md](./04-parse-ast.md) | Prism 前端、`pm_node` arena、`mrb_parser_state` 兼容壳、诊断 → `SyntaxError` |
| [05-codegen-bytecode.md](./05-codegen-bytecode.md) | 作用域即 irep、`sp` 即寄存器号、`EXT` 加宽、跳转回填、`TDEF/GETIDX0` 融合、dump/reload |
| [06-vm-stack-object.md](./06-vm-stack-object.md) | 单 value stack + callinfo 数组 + C 栈、`OP_SEND` 全流程、`OP_ENTER` 搬运、catch 表、对象构建 |
| [07-constants-hash.md](./07-constants-hash.md) | 常量存在类 `iv` 里、irep 键常量缓存、`__const_flags__`、Hash 的 EA/IB 两态、khash、符号表 |
| [08-mruby-vs-cruby.md](./08-mruby-vs-cruby.md) | 与 CRuby 4.0.3 的实测对照：字节码、栈、对象尺寸、GC、能力矩阵、迁移检查表、源码索引 |

## 读源码前先立五句话

1. **类是对象**：`struct RClass` 的头部就是对象头（`tt` / `c` / flags），`Class` 也只是它的一个实例。
2. **方法不在类里，在方法表里**：`RClass.mt` 指向 `mrb_mt_tbl`，是一张 `sym → {flags, func|proc}` 表，可以分层（`next` 链）。
3. **祖先链是 `super` 单链表**，`include` 不复制方法，而是插入一个共享 `mt` 指针的 `MRB_TT_ICLASS` 节点。
4. **字节码是寄存器机**：`cursp()` 就是表达式栈高度，指令只带一个寄存器操作数（`a+1` 隐含第二个），操作数超过 255 用 `EXT` 前缀加宽。
5. **运行时是"一栈一帧数组"**：一个 `mrb_value` 求值栈 + 一个 48 字节/帧的 `mrb_callinfo` 数组，Ruby 方法调用不消耗 C 栈。

## 建议阅读顺序

1. `class.c` 末尾的 `mrb_init_class()`（`src/class.c:5655`）：先看世界怎么被生出来，再倒推细节
2. `boot_defclass()` → `mrb_class_new()` → `prepare_singleton_class()`：三个构造函数读通，类就通了
3. `vm.c` 里 `OP_CLASS` / `OP_EXEC` / `OP_DEF` 三个 case：把「语法」和「C 函数」接上
4. `mrb_define_method_raw()` → `mt_put()` → `mrb_vm_find_method()`：注册与查找对称读
5. 再看 Prism → codegen：`codegen.c` 的 `switch (nint(tree))` 和 `genop_*` 就是完整的前端
6. 最后看 `include_module_at()` / `mrb_prepend_module()`（祖先链）与 `iv_tbl` / `hash.c`（常量与 Hash）

## 怎么验证（而不是只读）

```bash
cd ~/src/mruby
rake                                  # 产出 build/host/bin/{mruby,mirb,mrbc}
build/host/bin/mirb                   # 交互式验证
printf 'class Foo < Object\n  def hi; 1; end\nend\n' > /tmp/foo.rb
build/host/bin/mrbc -v -o /dev/null /tmp/foo.rb                     # 看字节码
```

几条常用的验证脚本：

```ruby
# 1) 类的身份：类的类是 Class，Class 的类是 Class
p Foo.class                      #=> Class
p Class.class                    #=> Class
# 2) 单例类链：类的单例类的父类 = 父类的单例类
p Foo.singleton_class.superclass #=> #<Class:Object>
# 3) 常量即名字
p Foo.name                       #=> "Foo"
X = Class.new; p X.name          #=> "X"（赋值给常量那一刻才有名字）
# 4) include 不改方法表，只插链
module M; def hi; :m; end; end
class A; include M; end
p A.ancestors                    #=> [A, M, Object, Kernel, BasicObject]
```

需要断点时，`include/mruby/debug.h` 与 `make CFLAGS='-g -O0'` 足够；`mrb->bootstrapping` 为真期间所有缓存与回调都被跳过，看启动流程时不用担心缓存干扰。

## 后续可扩展

`OP_SEND` 调用约定与 `mrb_callinfo` 栈帧、`mrb_get_args` 的 aspec 解析、`MRB_USE_DEBUG_HOOK`、GC 的 `MRB_TT_ICLASS` 特殊处理、`mrbgems` 的 gem 初始化顺序（`mrb_init_mrbgems`）。

<!-- source-index:begin -->

## 源码索引

对照版本：[`mruby/mruby@f601369`](https://github.com/mruby/mruby/tree/f601369)（mruby 4.1.0-dev）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `src/class.c` | L566、L5655 | [查看](https://github.com/mruby/mruby/blob/f601369/src/class.c#L566) |

<!-- source-index:end -->
