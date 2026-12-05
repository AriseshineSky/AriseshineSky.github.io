# 01 · 一个类是怎么被构建出来的

> 对照 mruby **4.1.0-dev**（commit `f601369`）。行号以该版本为准。

一条 `class Foo < Bar; ... end` 背后，mruby 要做四件事：

1. 分配 `struct RClass`，挂上父类 `super` 与一张空方法表 `mt`
2. 给它配一个**单例类**（metaclass），让 `Foo.new` 这类"类方法"有地方放
3. 把它**注册为某个命名空间的常量**——这一步才让它有名字
4. 用一个新作用域执行类体，把 `def` 塞进方法表

启动期的 `BasicObject` / `Object` / `Module` / `Class` 走同一套构造函数，只是顺序特殊：`mrb_init_class()` 必须先手工造出这四层，才有 `mrb->class_class` 可用来当其它类的"类是 Class"。

---

## 1. 数据结构：`struct RClass`

```c
/* include/mruby/class.h:16 */
struct RClass {
  MRB_OBJECT_HEADER;      /* tt / c(自己的类) / flags / gc 色标 */
  struct iv_tbl *iv;      /* 类对象自己的实例变量表 */
  struct mrb_mt_tbl *mt;  /* 方法表 */
  struct RClass *super;   /* 父类，或祖先链上的下一个节点（可能是 ICLASS） */
};
```

四个 `tt` 值都复用这个结构：

| `tt` | 含义 | `super` 指向 | `mt` |
|------|------|--------------|------|
| `MRB_TT_CLASS` | 普通类 | 父类 | 自己的方法表 |
| `MRB_TT_MODULE` | 模块 | 被 include 后仍是自己的父链 | 自己的方法表 |
| `MRB_TT_SCLASS` | 单例类 | 见 §5 | 自己新建 |
| `MRB_TT_ICLASS` | include/prepend 插入的**委托节点** | 链上下一个 | **与模块共享同一指针** |

`flags` 里最重要的几位（`include/mruby/class.h:55`）：

```
20 frozen · 19 is_prepended · 18 is_origin · 17 is_inherited(方法缓存用)
16 eq_defined(祖先里有人自定义了 ==) · 9 const_flags · 6 prohibit Class#allocate
0-5 instance type（这个类 new 出来的对象该用哪种 tt，如 MRB_TT_OBJECT / MRB_TT_DATA）
```

`MRB_INSTANCE_TT(c)` 就是取低 5 位——**"类"同时是"对象布局的模板"**，`mrb_class_new` 会把这个值沿继承链复制下去。

---

## 2. 启动期：`mrb_init_class()` 的四层自举

```c
/* src/class.c:5655（节选） */
bob = boot_defclass(mrb, 0,   MRB_TT_OBJECT);            /* BasicObject, 没有父类 */
obj = boot_defclass(mrb, bob, MRB_TT_OBJECT);            /* Object */
mod = boot_defclass(mrb, obj, MRB_TT_MODULE);            /* Module */
cls = boot_defclass(mrb, mod, MRB_TT_CLASS);             /* Class */

/* 修线：此刻才把"类是 Class"补上 */
bob->c = obj->c = mod->c = cls->c = cls;

make_metaclass(mrb, bob); make_metaclass(mrb, obj);
make_metaclass(mrb, mod); make_metaclass(mrb, cls);

mrb_define_const_id(mrb, obj, MRB_SYM(Object), ...);
mrb_define_const_id(mrb, obj, MRB_SYM(Module), ...);
mrb_define_const_id(mrb, obj, MRB_SYM(Class),  ...);

mrb_class_name_class(mrb, NULL, bob, MRB_SYM(BasicObject));
...                                   /* 命名 */
MRB_MT_INIT_ROM(mrb, bob, bob_rom_entries);   /* 只读方法表 */
init_class_new(mrb, cls);                     /* Class#new */
```

### `boot_defclass()` 只做四件事

```c
/* src/class.c:2193（节选） */
static struct RClass*
boot_defclass(mrb_state *mrb, struct RClass *super, enum mrb_vtype tt)
{
  struct RClass *c = MRB_OBJ_ALLOC(mrb, MRB_TT_CLASS, mrb->class_class);
  MRB_SET_INSTANCE_TT(c, tt);
  if (super) {
    c->super = super;
    mrb_field_write_barrier(mrb, (struct RBasic*)c, (struct RBasic*)super);
    c->flags |= MRB_FL_CLASS_IS_INHERITED;
    c->flags |= super->flags & MRB_FL_CLASS_EQ_DEFINED;
  } else {
    mrb_assert(mrb->object_class == NULL);   /* 只允许 BasicObject 走这条路 */
  }
  c->mt = mt_new(mrb);
  return c;
}
```

注意两个易错点：

- **`c->c` 此刻还是 `mrb->class_class`，启动时它是 NULL**。所以 `mrb_init_class` 里要 `bob->c = ... = cls` 事后补上，否则第一层自举根本无法"类是 Class"。这也解释了为什么 `boot_defclass` 自己不设 `c->c`。
- **方法表是单独 `mt_new` 出来的空表**，不是共享的。ROM 表（`bob_rom_entries`）是后来通过 `MRB_MT_INIT_ROM` 追加的一个只读层，见 [02-method](./02-method.md#3-方法表的三层结构)。

### 为什么 `Class.superclass == Module`、`Module.superclass == Object`

这不是"约定"，而是 `boot_defclass` 的链式参数决定的：`cls` 的 `super` 传的就是 `mod`。同时 `Class.class == Class`、`Class.superclass == Module`、`Module.class == Class` 三者能同时成立，靠的正是 `obj->c = cls` 与 `super` 两条**互不相干**的指针。

---

## 3. 运行期：`class Foo < Bar` 的字节码

编译器把 `class` 语句拆成 **建类** + **执行类体** 两段。用 `mrbc -v` 看真实字节码：

```text
# class Foo < Object; def hi; 1; end; end
irep 0 (顶层)                            irep 1 (类体)
000 LOADNIL  R1          ; base = nil → 取当前 cref 的类
002 GETCONST R2 Object   ; super
005 CLASS    R1 :Foo     ; R1 = mrb_vm_define_class(base, R2, :Foo)
008 EXEC     R1 I[0]     ; 以 self = R1、cref = R1 执行 irep 1
                                         000 TDEF   R1 :hi I[0]
                                         004 RETURN R1
```

注意两点：**`CLASS` 的两个操作数是连续的寄存器**（`R1` = base、`R2` = super），对应 C 里的 `regs[a]` 与 `regs[a+1]`；**类体里的 `def` 只是一条 `TDEF`**，不是 `TCLASS + METHOD + DEF` 三条（融合规则见本节末尾）。

### `OP_CLASS`（`src/vm.c:5213`）

```c
CASE(OP_CLASS, BB) {
  mrb_sym id = irep->syms[b];
  mrb_value base = regs[a];          /* 命名空间：Foo::Bar 里的 Foo */
  mrb_value super = regs[a+1];       /* < Bar 里的 Bar，没有则为 nil */

  if (mrb_nil_p(base)) {             /* 顶层：用当前 cref 的类 */
    baseclass = mrb_vm_cref_class(mrb, ci);
    if (!baseclass) baseclass = mrb->object_class;
    base = mrb_obj_value(baseclass);
  }
  c = mrb_vm_define_class(mrb, base, super, id);
  regs[a] = mrb_obj_value(c);
  ...
}
```

`base` 为 nil 的分支就是"写在哪个类里就定义在哪个类里"：

```ruby
class Outer
  class Inner; end   # base = Outer，产出 Outer::Inner
end
```

### `mrb_vm_define_class()`（`src/class.c:640`）

```c
if (!mrb_nil_p(super)) { ...必须是 Class...; s = mrb_class_ptr(super); }
check_if_class_or_module(mrb, outer);

if (mrb_const_lookup_at(mrb, mrb_class_ptr(outer), id, &old, TRUE)) {
  /* 已存在：复用。但父类不一致就报 superclass mismatch */
  if (s && mrb_class_real(c->super) != s) mrb_raisef(...);
  return c;                      /* 重开类 */
}
c = mrb_class_new(mrb, s);
setup_class(mrb, mrb_class_ptr(outer), c, id);     /* 注册常量 */
mrb_class_inherited(mrb, mrb_class_real(c->super), c);  /* 触发 inherited 钩子 */
```

**顺序很关键**：先查常量（重开类不重建），再分配，再注册常量，最后才调 `inherited`。所以 `inherited` 里 `self.name` 已经有值，`superclass` 也已就绪——这正是 CRuby 的语义，也是"先 const_set 再回调"的设计动机。

### `OP_EXEC`（`src/vm.c:5248`）

```c
const mrb_irep *nirep = irep->reps[b];
struct RProc *p = mrb_proc_new(mrb, nirep);
p->c = NULL;
MRB_PROC_SET_TARGET_CLASS(p, c);          /* 类体里 def 的目标类 */
p->flags |= MRB_PROC_SCOPE | MRB_PROC_CREF;
ci = cipush(mrb, a, 0, c, p, NULL, 0, 0); /* self = c */
```

于是类体是**一个普通方法帧**：`self` 是类，`cref` 是类，`def` 写的目标类由此得出。这也是 `class Foo; p self; end` 打印 `Foo` 的原因。

类体里的关键 opcode：

| opcode | 位置 | 作用 |
|--------|------|------|
| `OP_TCLASS` | `src/vm.c:5318` | 把当前 cref 的类放进寄存器（非融合路径用） |
| `OP_SCLASS` | `src/vm.c:5310` | `mrb_singleton_class()`，即 `class << self` |
| `OP_METHOD` | `src/vm.c:5187` | 造方法 `RProc`（`mrb_method_proc_new`，标记 `MRB_PROC_SCOPE`） |
| `OP_DEF` | `src/vm.c:5279` | `mrb_define_method_raw()` + `mrb_method_added()` |
| `OP_TDEF` | `src/vm.c:5291` | **融合版**：直接 `check_target_class()` + `vm_define_method()` |
| `OP_SDEF` | `src/vm.c:5301` | 同 `OP_TDEF`，但目标是 `mrb_singleton_class(recv)` |
| `OP_ALIAS` / `OP_UNDEF` | `src/vm.c:5323` | `mrb_alias_method` / undef |

### `def` 为什么只需一条 `TDEF`

`mrbgems/mruby-compiler/src/codegen.c:6209` 里对 `PM_DEF_NODE` 做了**指令融合**：

```c
if (cast->receiver == NULL) {
  if (idx <= 0xff) {
    /* TDEF fusion: TCLASS + METHOD + DEF -> TDEF */
    genop_3(s, OP_TDEF, cursp(), sym, idx);
  }
  else {
    genop_1(s, OP_TCLASS, cursp());
    genop_2(s, OP_METHOD, cursp(), idx);
    genop_2(s, OP_DEF, cursp(), sym);
  }
}
```

irep 索引超过 255 时回退到三条指令（`TDEF` 是 `BBB` 格式，两个操作数各占 1 字节）。`def self.x` 同理融合成 `SDEF`。所以读 VM 时要同时看两套路径：**融合版**走 `vm_define_method()`，**分解版**走 `OP_METHOD` 造 `RProc` + `OP_DEF` 写入。

---

## 4. `mrb_class_new()`：普通类唯一的构造函数

```c
/* src/class.c:4247（节选） */
MRB_API struct RClass*
mrb_class_new(mrb_state *mrb, struct RClass *super)
{
  if (super) mrb_check_inheritable(mrb, super);   /* 拒绝模块 / 单例类 / Class 本身 */
  else       super = mrb->object_class;

  struct RClass *c = boot_defclass(mrb, super, MRB_INSTANCE_TT(super));
  c->flags |= super->flags & MRB_FL_UNDEF_ALLOCATE;
  make_metaclass(mrb, c);
  return c;
}
```

逐步看：

1. `mrb_check_inheritable`（`src/class.c:4210`）只拦三种情况：`tt != MRB_TT_CLASS`（所以模块和单例类都当不了父类）、`tt == MRB_TT_SCLASS`、以及 `super == Class` 本身。**它并不阻止 `class MyInt < Integer`**——`Integer` 只是做了两件事：

   ```c
   /* src/numeric.c:2891 */
   MRB_UNDEF_ALLOCATOR(integer);                          /* 置 MRB_FL_UNDEF_ALLOCATE */
   mrb_undef_class_method_id(mrb, integer, MRB_SYM(new)); /* 单例类上压一个 undef */
   ```

   于是 `MyInt.new` 抛的是 `NoMethodError: undefined method 'new'`（**undef 沿单例类链传播**，子类也拿不到 `Class#new`），而 `MyInt.allocate` 才抛 `TypeError: allocator undefined for MyInt`。这个例子恰好把"继承"与"undef 阻断"两条机制串起来了
2. 缺省父类是 `Object`（`BasicObject` 做不到，因为它自身没父类）
3. **实例布局继承**：`MRB_INSTANCE_TT(super)` 直接抄父类的 tt，所以 `class MyStr < String` 的实例是 `MRB_TT_STRING`，`mrb_obj_alloc` 才知道怎么分配
4. **分配器开关继承**：`MRB_FL_UNDEF_ALLOCATE` 表示"禁止 `Class#allocate`"，会沿链传播
5. `make_metaclass` → `prepare_singleton_class`：见下一节

`mrb_module_new()`（`src/class.c:4279`）是它的模块版：`tt = MRB_TT_MODULE`、`super` 保持 NULL、**没有** metaclass 之外的额外步骤，靠 `boot_initmod` 保证 `mt` 非空。

---

## 5. metaclass：`prepare_singleton_class()`（`src/class.c:355`）

```c
static void
prepare_singleton_class(mrb_state *mrb, struct RBasic *o)
{
  if (o->c->tt == MRB_TT_SCLASS) return;             /* 已有，幂等返回 */

  struct RClass *sc = MRB_OBJ_ALLOC(mrb, MRB_TT_SCLASS, mrb->class_class);
  sc->flags |= MRB_FL_CLASS_IS_INHERITED;
  sc->mt = NULL; sc->iv = NULL;

  if (o->tt == MRB_TT_CLASS) {          /* ① 普通类：sc 的父类 = 父类的单例类 */
    c = (struct RClass*)o;
    sc->super = c->super ? c->super->c : mrb->class_class;
  }
  else if (o->tt == MRB_TT_SCLASS) {    /* ② 给单例类再建单例类（class << self 嵌套） */
    ...
    make_metaclass(mrb, c->super);
    sc->super = c->super->c;
  }
  else {                                 /* ③ 普通对象：sc 的父类 = 对象的类 */
    sc->super = o->c;
    prepare_singleton_class(mrb, (struct RBasic*)sc);   /* 递归，链式补齐 */
  }
  o->c = sc;
  mrb_obj_iv_set(mrb, (struct RObject*)sc, MRB_SYM(__attached__), mrb_obj_value(o));
  sc->frozen = o->frozen;
}
```

三条分支对应三种"类方法"的来源：

- **①** `Foo.singleton_class.superclass == Foo.superclass.singleton_class`。所以 `Object.new`、`Class.new` 之类的类方法能沿"单例类链"继承：`class Bar < Foo; end` 里 `Bar.new` 找的是 `Foo` 单例类上的 `new`
- **③** 普通对象 `obj` 的单例类是"劫持 `obj->c`"实现的——`obj` 的类指针从 `String` 变成 sclass，sclass 的 `super` 才是 `String`。所以单例方法完全不碰 `String` 的方法表
- 递归那一行是为了让 `obj.singleton_class.singleton_class` 也存在（Ruby 里 `obj.singleton_class.singleton_class` 合法）

`__attached__` 这个隐藏 iv 记住"这个单例类挂给谁了"，`mrb_singleton_class_clone`、`mt_writable` 的冻结检查、`singleton_method_added` 回调都靠它反查宿主。

> 小知识：`mrb_init_class` 末尾对 `Class` 执行 `mrb_undef_method_id(mrb, cls, MRB_SYM(module_function))`（`src/class.c:5702`）——`Class` 从 `Module` 继承了 `module_function`，但 Ruby 语义里 `Class` 不该有它，于是显式 undef。

---

## 6. 名字从哪来：常量即命名空间

mruby 没有独立的"名字"字段，`Class#name` 是从两处推出来的：

```c
/* src/class.c:308 */
void mrb_class_name_class(mrb, outer, c, id)
{
  if (c 已有 __classname__) return;
  if (outer == NULL || outer == mrb->object_class)
    name = mrb_symbol_value(id);          /* 顶层类只存一个 symbol */
  else {
    name = mrb_class_path(mrb, outer);    /* 嵌套：父路径 + "::" + id */
    if (mrb_nil_p(name)) {                /* 父类自己还没名字 */
      mrb_obj_iv_set_force(c, __outer__, outer);   /* 先记住父，等父有名字再拼 */
      return;
    }
    mrb_str_cat_lit(mrb, name, "::");
    mrb_str_cat(mrb, name, n, len);
  }
  mrb_obj_iv_set_force(c, __classname__, name);
}
```

真正的命名点其实在 `mrb_const_set` 里（`src/variable.c:2006`）：

```c
MRB_API void
mrb_const_set(mrb_state *mrb, mrb_value mod, mrb_sym sym, mrb_value v)
{
  mod_const_check(mrb, mod);
  if (mrb_type(v) == MRB_TT_CLASS || mrb_type(v) == MRB_TT_MODULE) {
    mrb_class_name_class(mrb, mrb_class_ptr(mod), mrb_class_ptr(v), sym);  /* ← 命名 */
  }
  mrb_obj_iv_set(mrb, mrb_obj_ptr(mod), sym, v);
  mrb_const_cache_clear(mrb);
  if (!mrb->bootstrapping) mrb_funcall_argv(mrb, mod, MRB_SYM(const_added), 1, &name);
}
```

于是 `setup_class()` 只有一行也有了解释——**`mrb_const_set` 已经把"挂常量"和"起名字"合并了**：

```c
static void
setup_class(mrb_state *mrb, struct RClass *outer, struct RClass *c, mrb_sym id)
{
  mrb_const_set(mrb, mrb_obj_value(outer), id, mrb_obj_value(c));
}
```

| 写法 | 命名时机 | 结果 |
|------|----------|------|
| `class Foo; end` | `OP_CLASS` → `setup_class` → `mrb_const_set` | `__classname__ = :Foo`（顶层类存 symbol，省一次字符串分配） |
| `class Outer; class Inner; end; end` | 同上，`outer = Outer` | `__classname__ = "Outer::Inner"` |
| `X = Class.new` | 常量赋值走 `OP_SETCONST` → `mrb_const_set` | 立即得到 `"X"` |
| `class << obj` | 从不进常量表 | 永远匿名 |
| `Class.new`（没赋给常量） | 不会被命名 | `mrb_class_path` 返回 nil，`to_s` 打印 `#<Class:0x...>` |

嵌套但**外层还没有名字**时，`mrb_class_name_class` 先存一个 `__outer__` 就返回，等 `mrb_class_path` 被调用时才补全：

```c
name = mrb_class_path(mrb, outer);
if (mrb_nil_p(name)) {                    /* 父类自己还没名字 */
  mrb_obj_iv_set_force(mrb, c, MRB_SYM(__outer__), mrb_obj_value(outer));
  return;
}
```

`mrb_class_path`（`src/class.c:4108`）先读 `__classname__`；没有则调 `mrb_class_find_path`（`src/variable.c:2487`）沿 `__outer__` 往上，再用 `find_class_sym` 反扫父类的常量表找出"自己叫哪个名字"，拼好后**回写** `__classname__` 并删掉 `__outer__`。里层还带了一个 `detect_outer_loop`（龟兔算法）防止 `__outer__` 成环。

**"注册为常量"同时是"进入可达性图"的一步**：只有挂在某个可达命名空间上的类才不会被 GC 收走。

---

## 7. 三个入口的差异对照

| 入口 | 实现 | 注册常量 | 触发 `inherited` | 备注 |
|------|------|----------|------------------|------|
| `class Foo < Bar` | `mrb_vm_define_class` `class.c:640` | ✅ | ✅ | 语义最完整，重开类会做父类校验 |
| `mrb_define_class()` | `define_class` `class.c:556` | ✅ | ❌ | 给 mrbgems 建类；`super == NULL` 会 warn 并落到 `Object` |
| `mrb_define_class_under()` | `mrb_define_class_under_id` `class.c:910` | ✅（outer 下） | ❌ | 建嵌套类，如 `MRuby::Build` |
| `Class.new(Bar)` | `mrb_class_new_class` `class.c:3955` | ❌ | ✅ | 匿名；随后调用 `initialize` 或执行块 |
| `mrb_class_new()` | `class.c:4247` | ❌ | ❌ | 纯分配，连名字都没有 |

`mrb_define_class` 不触发 `inherited` 常被误解。原因：它面向 C 侧的 gem 初始化，此时 `mrb->bootstrapping` 为真、Ruby 层钩子还不该跑；而 `mrb_vm_define_class` 是 `class` 关键字专用，必须遵守 Ruby 语义。

`Class.new` 的顺序也值得一读：

```c
/* src/class.c:3955（节选） */
mrb_value new_class = mrb_obj_value(mrb_class_new(mrb, mrb_class_ptr(super)));
mrb_class_inherited(mrb, mrb_class_ptr(super), mrb_class_ptr(new_class));  /* 先 inherited */
mrb_sym mid = MRB_SYM(initialize);
if (mrb_func_basic_p(mrb, new_class, mid, mrb_class_initialize)) mrb_class_initialize(...);
else mrb_funcall_with_block(...);                                          /* 再 initialize */
```

`Class#initialize` 是 `Module#initialize` 的同类实现：把块用 `mrb_yield_with_class` 以**新类为 self** 执行，等价于手写类体。

---

## 8. 两张图

**静态关系**（`super` 是竖线，`->c` 全部指向 `Class`）：

```text
BasicObject  super ──▶ NULL          c ──▶ Class
Object       super ──▶ BasicObject   c ──▶ Class
Module       super ──▶ Object        c ──▶ Class
Class        super ──▶ Module        c ──▶ Class   （Class.class == Class）
Foo          super ──▶ Object        c ──▶ Foo 的单例类
```

**建类的动态流程**：

```text
OP_CLASS
  ├─ base  = 寄存器 / 当前 cref 的类
  ├─ super = 寄存器（nil → Object）
  ▼
mrb_vm_define_class
  ├─ 常量已存在 ──▶ 校验父类 ──▶ 返回（重开类）
  └─ 不存在
       ├─ mrb_class_new(super)          ← boot_defclass: RClass + mt_new
       │    └─ make_metaclass           ← sclass，super = super->c
       ├─ setup_class → mrb_const_set   ← 注册常量 + 起名字
       └─ mrb_class_inherited           ← 回调钩子
  ▼
OP_EXEC（self = 类，cref = 类）
  └─ TDEF / DEF / SCLASS / ALIAS ...    ← 往方法表里写
```

## 9. 自查清单

读完这一章，应能不看源码回答：

1. `Foo.class` 与 `Foo.superclass` 分别读 `RClass` 的哪个字段？（`->c` / `->super`）
2. 新建一个类时，`mt` 是复制的还是新建的？`super` 呢？（新建 `mt`；`super` 直接指向父类）
3. 一个类何时才有名字？（`mrb_const_set` 那一刻，`src/variable.c:2006`）
4. 为什么 `mrb_define_class` 不触发 `inherited`，而 `class Foo` 会？
5. `class << self` 为什么能让 `def new` 只影响这个类而不污染父类？（`obj->c` 被换成了 sclass）
6. `class MyInt < Integer` 能通过编译吗？`MyInt.new` 抛什么？`MyInt.allocate` 又抛什么？（前者可以；`.new` 抛 `NoMethodError`，因为 `Integer` 的元类上 undef 了 `new`；`.allocate` 抛 `TypeError: allocator undefined`）

下一章：[02 · 方法表与方法查找](./02-method.md)

<!-- source-index:begin -->

## 源码索引

对照版本：[`mruby/mruby@f601369`](https://github.com/mruby/mruby/tree/f601369)（mruby 4.1.0-dev）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `include/mruby/class.h` | L55 | [查看](https://github.com/mruby/mruby/blob/f601369/include/mruby/class.h#L55) |
| `src/vm.c` | L5187、L5213、L5248、L5279、L5291、L5301、L5310、L5318、L5323 | [查看](https://github.com/mruby/mruby/blob/f601369/src/vm.c#L5187) |
| `src/class.c` | L355、L640、L4108、L4210、L4279、L5702 | [查看](https://github.com/mruby/mruby/blob/f601369/src/class.c#L355) |
| `mrbgems/mruby-compiler/src/codegen.c` | L6209 | [查看](https://github.com/mruby/mruby/blob/f601369/mrbgems/mruby-compiler/src/codegen.c#L6209) |
| `src/variable.c` | L2006、L2487 | [查看](https://github.com/mruby/mruby/blob/f601369/src/variable.c#L2006) |
| `src/class.c` | L556、L640、L910、L3955、L4247 | [查看](https://github.com/mruby/mruby/blob/f601369/src/class.c#L556) |

<!-- source-index:end -->
