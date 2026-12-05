---
title: "mruby 类是怎么构建出来的：从 mrb_init_class 到 OP_CLASS"
date: 2026-12-03 13:00:00 -0600
categories: [ruby, mruby]
tags: [ruby, mruby, source-code, object-model, class, method-table]
description: >-
  以 mruby 4.1.0-dev 源码为线索，把「一个类如何被构建」拆成四步：分配 RClass、
  挂单例类、注册常量、执行类体。对照启动期自举与 OP_CLASS / OP_EXEC 两条路径，
  并说明方法表、ICLASS 祖先链为什么这样设计。
---

> 源码：[mruby/mruby](https://github.com/mruby/mruby)，对照本机 `~/src/mruby` 的 **4.1.0-dev**（commit `f601369`，2026-12-03）。文中行号均以该版本为准。
> 完整分章见仓库 [`ruby-notes/`](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/ruby-notes)，导航页：[Ruby 源码研究](/learning/ruby/)。

读 mruby 的 `class` 实现，最容易迷路的地方是：`src/class.c` 有六千多行，`mrb_define_class`、`mrb_class_new`、`boot_defclass`、`prepare_singleton_class`、`mrb_vm_define_class` 长得都像"建类"。其实它们是一条流水线上的不同工位。

先给结论：**一个类算"建成"，要同时满足四件事**——

1. 分配 `struct RClass`，挂上父类 `super` 与空方法表 `mt`
2. 配一个**单例类**（metaclass），让 `Foo.new` 这类"类方法"有地方落
3. 被 `mrb_const_set` 注册进某个命名空间——**这一步才让它有名字**
4. 用新作用域执行类体，把 `def` 塞进方法表

启动期的 `BasicObject` / `Object` / `Module` / `Class` 走同一套构造函数，只是顺序特殊。

## 1. 数据结构：一个类就是一个对象

```c
/* include/mruby/class.h:16 */
struct RClass {
  MRB_OBJECT_HEADER;      /* tt / c(自己的类) / flags / gc 标记 */
  struct iv_tbl *iv;      /* 类对象自己的实例变量 */
  struct mrb_mt_tbl *mt;  /* 方法表 */
  struct RClass *super;   /* 父类，或祖先链上的下一个节点 */
};
```

四个 `tt` 复用这个结构：

| `tt` | 角色 | `super` | `mt` |
|------|------|---------|------|
| `MRB_TT_CLASS` | 普通类 | 父类 | 自己的表 |
| `MRB_TT_MODULE` | 模块 | 自己的父链 | 自己的表 |
| `MRB_TT_SCLASS` | 单例类 | 父类的单例类 | 新建 |
| `MRB_TT_ICLASS` | `include` 插入的转发节点 | 链上下一个 | **与模块共享指针** |

`flags` 低 5 位是 **instance type**：这个类 `new` 出来的对象该用哪种 `tt`（`MRB_TT_OBJECT` / `MRB_TT_DATA` / `MRB_TT_STRING`…）。所以"类"同时还是"对象布局的模板"，`mrb_class_new` 会把它沿继承链复制下去。

## 2. 启动期：`mrb_init_class()` 的四层自举

```c
/* src/class.c:5655（节选） */
bob = boot_defclass(mrb, 0,   MRB_TT_OBJECT);   /* BasicObject，无父类 */
obj = boot_defclass(mrb, bob, MRB_TT_OBJECT);   /* Object */
mod = boot_defclass(mrb, obj, MRB_TT_MODULE);   /* Module */
cls = boot_defclass(mrb, mod, MRB_TT_CLASS);    /* Class */

bob->c = obj->c = mod->c = cls->c = cls;        /* ★ 事后才补"类是 Class" */
make_metaclass(mrb, bob);  make_metaclass(mrb, obj);
make_metaclass(mrb, mod);  make_metaclass(mrb, cls);
```

为什么要"事后补"？因为 `boot_defclass` 里 `MRB_OBJ_ALLOC(mrb, MRB_TT_CLASS, mrb->class_class)` 用到的 `mrb->class_class` 此刻**还是 NULL**——世界上还没有 Class，第一个类只能先造出来再说。

```c
/* src/class.c:2193（节选） */
static struct RClass*
boot_defclass(mrb_state *mrb, struct RClass *super, enum mrb_vtype tt)
{
  struct RClass *c = MRB_OBJ_ALLOC(mrb, MRB_TT_CLASS, mrb->class_class);
  MRB_SET_INSTANCE_TT(c, tt);
  if (super) {
    c->super = super;
    c->flags |= MRB_FL_CLASS_IS_INHERITED;
    c->flags |= super->flags & MRB_FL_CLASS_EQ_DEFINED;
  }
  c->mt = mt_new(mrb);          /* 每个类一张独立的空表 */
  return c;
}
```

这段代码解释了三个常见疑问：

- **`Class.superclass == Module` 不是约定**，而是 `boot_defclass(mrb, mod, ...)` 的参数决定的
- `Class.class == Class` 与 `Class.superclass == Module` 能同时成立，因为 `->c` 和 `->super` 是两条互不相干的指针
- 启动期的方法表是**空表**，几百个内建方法靠 `MRB_MT_INIT_ROM` 作为只读层挂上去

## 3. 运行期：`class Foo < Bar` 走两条 opcode

```text
# class Foo < Object; def hi; 1; end; end 的真实字节码（mrbc -v）
irep 0 (顶层)                          irep 1 (类体)
000 LOADNIL  R1        ; base = nil → 当前 cref 的类
002 GETCONST R2 Object ; super
005 CLASS    R1 :Foo   ; R1 = mrb_vm_define_class(base, R2, :Foo)
008 EXEC     R1 I[0]   ; 以 self = R1、cref = R1 执行类体
                                       000 TDEF   R1 :hi I[0]
                                       004 RETURN R1
```

两处容易看错的地方：**`CLASS` 的两个操作数是相邻寄存器**（`R1` = base、`R2` = super），对应 `regs[a]` 与 `regs[a+1]`；类体里的 `def` 只有一条 `TDEF`——编译器把 `TCLASS + METHOD + DEF` 融合了（`codegen.c:6217`，irep 索引超过 255 时回退到三条）。

`OP_CLASS`（`src/vm.c:5213`）只做参数整理——`base` 为 nil 时取当前 cref 的类（所以写在哪个类里就定义在哪个里），然后交给 `mrb_vm_define_class`：

```c
/* src/class.c:640（节选） */
if (mrb_const_lookup_at(mrb, mrb_class_ptr(outer), id, &old, TRUE)) {
  /* 已存在：复用；父类不一致就报 superclass mismatch */
  if (s && mrb_class_real(c->super) != s) mrb_raisef(...);
  return c;
}
c = mrb_class_new(mrb, s);
setup_class(mrb, mrb_class_ptr(outer), c, id);            /* 注册常量 */
mrb_class_inherited(mrb, mrb_class_real(c->super), c);    /* 触发 inherited */
```

顺序很关键：**先查常量 → 再分配 → 再注册 → 最后回调**。所以 `inherited` 钩子里 `self.name` 已经有值。

`OP_EXEC`（`src/vm.c:5248`）把类体变成一个普通方法帧：

```c
struct RProc *p = mrb_proc_new(mrb, nirep);
MRB_PROC_SET_TARGET_CLASS(p, c);            /* 类体里 def 的目标类 */
p->flags |= MRB_PROC_SCOPE | MRB_PROC_CREF;
ci = cipush(mrb, a, 0, c, p, NULL, 0, 0);   /* self = c */
```

所以 `class Foo; p self; end` 打印 `Foo`，而 `def` 知道该往哪张表里写。

## 4. `mrb_class_new()`：普通类唯一的构造函数

```c
/* src/class.c:4247（节选） */
MRB_API struct RClass*
mrb_class_new(mrb_state *mrb, struct RClass *super)
{
  if (super) mrb_check_inheritable(mrb, super);
  else       super = mrb->object_class;

  struct RClass *c = boot_defclass(mrb, super, MRB_INSTANCE_TT(super));
  c->flags |= super->flags & MRB_FL_UNDEF_ALLOCATE;
  make_metaclass(mrb, c);
  return c;
}
```

四步各有含义：

| 步骤 | 作用 |
|------|------|
| `mrb_check_inheritable` | 只拦"不是 CLASS / 是单例类 / 是 `Class` 本身"。**不拦 `class X < Integer`**——`Integer` 标了 `MRB_FL_UNDEF_ALLOCATE` 并在元类上 `undef new`，所以能继承，但 `X.new` 抛 `NoMethodError`、`X.allocate` 抛 `TypeError: allocator undefined` |
| `MRB_INSTANCE_TT(super)` | 实例布局继承：`class MyStr < String` 的实例是 `MRB_TT_STRING` |
| `MRB_FL_UNDEF_ALLOCATE` | "禁止 `Class#allocate`" 开关也要继承 |
| `make_metaclass` | 挂单例类，见下 |

### 单例类：`prepare_singleton_class()`（`src/class.c:355`）

```c
if (o->tt == MRB_TT_CLASS) {           /* ① 普通类 */
  sc->super = c->super ? c->super->c : mrb->class_class;
} else if (o->tt == MRB_TT_SCLASS) {   /* ② 单例类的单例类 */
  ...
} else {                               /* ③ 普通对象 */
  sc->super = o->c;
  prepare_singleton_class(mrb, (struct RBasic*)sc);   /* 递归补齐链 */
}
o->c = sc;                             /* ★ 实质是"劫持对象的类指针" */
```

分支 ③ 是理解单例方法的关键：`obj.singleton_class` 不是"给对象加了个类"，而是把 `obj->c` 从 `String` 换成 sclass，sclass 的 `super` 才是 `String`。所以单例方法完全不污染原类的方法表。

分支 ① 则保证了：

```
Foo.singleton_class.super == Object.singleton_class
class Bar < Foo  ⇒  Bar.singleton_class.super == Foo.singleton_class
```

这就是"类方法可以继承"的实现方式。

## 5. 名字：常量即命名空间

mruby 没有名字字段，命名发生在 `mrb_const_set` 里：

```c
/* src/variable.c:2006（节选） */
MRB_API void
mrb_const_set(mrb_state *mrb, mrb_value mod, mrb_sym sym, mrb_value v)
{
  if (mrb_type(v) == MRB_TT_CLASS || mrb_type(v) == MRB_TT_MODULE) {
    mrb_class_name_class(mrb, mrb_class_ptr(mod), mrb_class_ptr(v), sym);  /* ★ */
  }
  mrb_obj_iv_set(mrb, mrb_obj_ptr(mod), sym, v);
  ...
}
```

于是 `setup_class()` 只有一行 `mrb_const_set` 也说得通了——**"挂常量"和"起名字"是同一步**：

| 写法 | 结果 |
|------|------|
| `class Foo; end` | `__classname__ = :Foo`（顶层存 symbol） |
| `class Outer; class Inner; end; end` | `__classname__ = "Outer::Inner"` |
| `X = Class.new` | 赋值即命名，得到 `"X"` |
| `class << obj` / 裸 `Class.new` | 匿名，`to_s` 打印 `#<Class:0x...>` |

嵌套且外层还没名字时，`mrb_class_name_class` 只记一个 `__outer__`，等 `mrb_class_path` 被问时再沿 `__outer__` 链拼（里面还带了个龟兔算法防环）。

## 6. 方法表：为什么查找这么快

方法不在类里，在 `RClass.mt` 指向的分层表里：

```c
typedef struct mrb_mt_entry {       /* include/mruby/class.h:135 */
  union mrb_mt_ptr val;    /* func 或 proc */
  mrb_sym key;
  uint32_t flags;          /* 可见性 + aspec + FUNC 位 */
} mrb_mt_entry;

typedef struct mrb_mt_tbl {
  int size, alloc;         /* alloc 高位藏 READONLY / FROZEN */
  mrb_mt_entry *ptr;
  struct mrb_mt_tbl *next; /* COW 顶层 → 只读 ROM 层 */
} mrb_mt_tbl;
```

所有注册——`def`、`define_method`、`mrb_define_method`、`alias`——都收敛到 `mrb_define_method_raw()`（`src/class.c:1174`）。查找则是 `mrb_vm_find_method()`（`src/class.c:3562`）：先查 256 项的 2-way 缓存，key 是 `(接收者类, mid)`，value 是 `(方法真正所在的类, mrb_method_t)`；未命中就沿 `super` 走，每层线性扫描。

没有 khash，因为单类方法表通常只有几十项，且写入集中在启动期——**定义是冷路径，查找是热路径**，这个取舍贯穿整个设计。

细节（分层写入、undef 与 remove 墓碑的区别、可见性求值、缓存失效）见 [02 · 方法表与方法查找](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-notes/02-method.md)。

## 7. 祖先链：`include` 不复制方法

`include` 只插一个 `MRB_TT_ICLASS` 节点，并让它**共享模块的方法表指针**：

```c
ic->mt = m->mt;    /* 同一个指针，不复制 */
ic->c  = m;        /* 指回模块 */
```

带来两个可观察语义：模块**事后新增方法**，已 include 它的类立刻可见；一个模块被 100 个类 include，方法只存一份。

`prepend` 则要把类"掏空"：分配一个 origin ICLASS 接手 `c->mt`，把 `c->mt` 置 NULL，再把模块插到两者之间。所以 `C.ancestors` 里 `C` 会出现在 prepend 的模块**之后**：

```ruby
module M; end
class C; prepend M; end
p C.ancestors     #=> [M, C, Object, Kernel, BasicObject]
```

## 8. 三个建类入口的差异

| 入口 | 实现 | 注册常量 | 触发 `inherited` |
|------|------|----------|------------------|
| `class Foo < Bar` | `mrb_vm_define_class` `class.c:640` | ✅ | ✅ |
| `mrb_define_class()` | `define_class` `class.c:556` | ✅ | ❌ |
| `Class.new(Bar)` | `mrb_class_new_class` `class.c:3955` | ❌ | ✅ |

`mrb_define_class` 不触发 `inherited` 常被误解：它面向 mrbgems 初始化，此时 `mrb->bootstrapping` 为真，Ruby 层钩子不该跑；`class` 关键字必须守 Ruby 语义，所以走另一条路。

## 9. 怎么验证这些结论

```bash
cd ~/src/mruby
rake                                   # build/host/bin/{mruby,mirb,mrbc}
build/host/bin/mirb
```

```ruby
class Foo; end
p Foo.class                       #=> Class
p Foo.singleton_class.superclass  #=> #<Class:Object>（分支①的推论）
X = Class.new; p X.name           #=> "X"（常量赋值即命名）

module M; def hi; :m; end; end
class A; include M; end
p A.ancestors                     #=> [A, M, Object, Kernel, BasicObject]
```

再看一眼字节码，验证"建类 + 执行类体"两段式：

```bash
printf 'class Foo < Object\n  def hi; 1; end\nend\n' > /tmp/foo.rb
build/host/bin/mrbc -v -o /dev/null /tmp/foo.rb
```

## 小结

| 问题 | 答案 |
|------|------|
| 类是什么 | 一个 `RClass` 对象，`->c` 是单例类，`->super` 是父类 |
| 怎么建 | `boot_defclass` 分配 → `mrb_class_new` 补实例布局与单例类 → `setup_class`/`mrb_const_set` 命名 |
| 名字从哪来 | 从常量来，`mrb_const_set` 里写 `__classname__` |
| 方法存哪 | `RClass.mt` 的分层 `mrb_mt_tbl` 链，与模块共享指针 |
| 继承怎么快 | 祖先链是 `super` 单链表 + 2-way 方法缓存，`include` 只插转发节点 |

## 系列目录

1. [01 · 一个类是怎么被构建出来的](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-notes/01-class.md) — `RClass` 布局、启动期自举、`OP_CLASS` / `OP_EXEC`、metaclass、命名、C API 对照
2. [02 · 方法表与方法查找](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-notes/02-method.md) — `mrb_method_t`、ROM / COW 分层、墓碑与 undef、aspec、2-way 缓存
3. [03 · 祖先链与 ICLASS](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-notes/03-ancestry.md) — `include` 去重与传播、`prepend` 的 origin、单例类链与 `extend`

<!-- source-index:begin -->

## 源码索引

对照版本：[`mruby/mruby@f601369`](https://github.com/mruby/mruby/tree/f601369)（mruby 4.1.0-dev）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `mrbgems/mruby-compiler/src/codegen.c` | L6217 | [查看](https://github.com/mruby/mruby/blob/f601369/mrbgems/mruby-compiler/src/codegen.c#L6217) |
| `src/vm.c` | L5213 | [查看](https://github.com/mruby/mruby/blob/f601369/src/vm.c#L5213) |
| `src/vm.c` | L5248 | [查看](https://github.com/mruby/mruby/blob/f601369/src/vm.c#L5248) |
| `src/class.c` | L355 | [查看](https://github.com/mruby/mruby/blob/f601369/src/class.c#L355) |
| `src/class.c` | L1174 | [查看](https://github.com/mruby/mruby/blob/f601369/src/class.c#L1174) |
| `src/class.c` | L3562 | [查看](https://github.com/mruby/mruby/blob/f601369/src/class.c#L3562) |
| `src/class.c` | L556 | [查看](https://github.com/mruby/mruby/blob/f601369/src/class.c#L556) |
| `src/class.c` | L640 | [查看](https://github.com/mruby/mruby/blob/f601369/src/class.c#L640) |
| `src/class.c` | L3955 | [查看](https://github.com/mruby/mruby/blob/f601369/src/class.c#L3955) |

<!-- source-index:end -->
