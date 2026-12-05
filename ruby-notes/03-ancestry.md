# 03 · 祖先链与 ICLASS

> 对照 mruby **4.1.0-dev**（commit `f601369`）。行号以该版本为准。

前两章提到 `super` 是一条单链表、`include` 会插入 `MRB_TT_ICLASS` 节点。这一章把这条链彻底拆开：为什么"共享方法表指针"能既省内存又保持语义，`prepend` 的 origin 节点解决什么问题，以及 `ancestors` 为什么要跳过某些节点。

---

## 1. 祖先链 = `super` 单链表

```
Foo.new.bar  →  查找路径（mrb_vm_find_method 沿 super 走）

Foo ──super──▶ #<ICLASS Bar> ──super──▶ Bar ──super──▶ #<ICLASS M> ──super──▶ Object ──▶ Kernel ──▶ BasicObject
│                 │                       │                │
mt: 自己方法      mt = Bar.mt             mt: 自己方法     mt = M.mt（同一个指针）
```

三个要点：

- **没有数组**。祖先链是纯链表，`super` 查找、`is_a?`、`respond_to?` 都是 O(链长)
- **ICLASS 不是类**，只是一个"指向模块方法表的转发节点"。`tt == MRB_TT_ICLASS`，`->c` 指回模块本身
- **`Class#superclass` 必须跳过 ICLASS**，而 `Module#ancestors` 要把 ICLASS 背后的模块打印出来（见 §5）

---

## 2. `include`：插入共享 `mt` 的 ICLASS

`include_class_new()`（`src/class.c:2221`）：

```c
static struct RClass*
include_class_new(mrb_state *mrb, struct RClass *m, struct RClass *super)
{
  struct RClass *ic = MRB_OBJ_ALLOC(mrb, MRB_TT_ICLASS, mrb->class_class);
  if (m->tt == MRB_TT_ICLASS) m = m->c;
  MRB_CLASS_ORIGIN(m);
  ic->mt = m->mt;              /* ★ 共享，不复制 */
  ic->super = super;
  ic->c = m;                   /* 指回模块，供 ancestors / inspect 使用 */
  return ic;
}
```

**共享 `mt` 指针是整个设计的支点**，它带来两个可观察的语义：

1. `include` 之后模块**再新增方法**，已经 include 它的类立刻能看到——因为查的是同一张表
2. 一个模块被 100 个类 include，方法也只存一份

代价是：改方法表时必须小心 `mt` 指针的稳定性。这就是 `mt_writable` 在 frozen 情况下"只清 flag 不换指针"的原因（见 [02-method](./02-method.md#3-方法表的三层结构)）。

`include_class_new` 对模块的**祖先链**也做了兼容：如果 `m` 本身是 ICLASS，先拆回真模块（`m = m->c`），再 `MRB_CLASS_ORIGIN` 跳过 prepend 壳。

---

## 3. `include_module_at()`：插入位置与去重

真正的插入逻辑（`src/class.c:2240`，节选）：

```c
static int
include_module_at(mrb_state *mrb, struct RClass *c, struct RClass *ins_pos,
                  struct RClass *m, int search_super)
{
  struct RClass *m0 = m;
  void *klass_mt = find_origin(c)->mt;

  while (m) {
    struct RClass *p = c->super;
    int original_seen = FALSE, superclass_seen = FALSE;

    if (c == ins_pos) original_seen = TRUE;
    if (m->flags & MRB_FL_CLASS_IS_PREPENDED) goto skip;
    if (klass_mt && klass_mt == m->mt) return -1;        /* cyclic include */

    while (p) {                                          /* 去重：链上已有就不插 */
      if (c == p) original_seen = TRUE;
      if (p->tt == MRB_TT_ICLASS) {
        if (p->mt == m->mt) {
          if (!superclass_seen && original_seen) ins_pos = p;   /* 插入点上移 */
          goto skip;
        }
      } else if (p->tt == MRB_TT_CLASS) {
        if (!search_super) break;
        superclass_seen = TRUE;
      }
      p = p->super;
    }

    ic = include_class_new(mrb, m, ins_pos->super);
    m->flags |= MRB_FL_CLASS_IS_INHERITED;
    ins_pos->super = ic;                                  /* 头插 */
    mrb_field_write_barrier(mrb, (struct RBasic*)ins_pos, (struct RBasic*)ic);
    ins_pos = ic;
  skip:
    m = m->super;                                         /* 模块自身的父链也一并插 */
  }
  ...
}
```

四件事值得注意：

- **`while (m)` 循环走的是模块自己的 `super` 链**。`module B; end; module A; include B; end` 之后再 `class C; include A; end`，会把 A、B 两个 ICLASS 都插进去——`ancestors` 因此能看到 `C, A, B, ...`
- **去重靠 `p->mt == m->mt`**，即"链上是否已经有指向同一张表（同一模块）的 ICLASS"。所以 `include M` 两次只留一份，且**第二次的位置更靠后**（`ins_pos = p`），保持"先 include 的优先级更高"的语义
- **cyclic 检测靠 `klass_mt == m->mt`**：`module M; include M; end` 会返回 -1，调用方抛 `ArgumentError: cyclic include detected`
- **`m->flags |= MRB_FL_CLASS_IS_INHERITED`**：标记"这个模块被 include 过"，后面模块再新增 include 需要传播给所有 includer（见下）

顺带解释一个容易记反的语义：`mrb_mod_include()`（`src/class.c:2521`）是**倒序遍历参数**的（`while (argc--)`），所以 `include A, B` 会先插 B、再插 A，最终链是 `[H, A, B]`——**写在前面的参数优先级更高**。`prepend` 相反，`prepend A; prepend B` 得到 `[B, A, H]`，后 prepend 的赢。

### 传播：模块的模块变更要"回填"

```c
/* src/class.c:2324（节选） */
if (mrb->bootstrapping == 0) {
  mrb_method_cache_clear(mrb);
  mrb_builtin_op_update(mrb, 0);       /* include 可能带来运算符，全部重查 */
  if (m0->flags & MRB_FL_CLASS_EQ_DEFINED) eq_defined_mark(mrb, c);
}
if (c->tt == MRB_TT_MODULE && (c->flags & MRB_FL_CLASS_IS_INHERITED)) {
  struct RClass *data[2] = { c, m };
  mrb_objspace_each_objects(mrb, fix_include_module, data);   /* ★ 扫全堆 */
}
```

`fix_include_module`（`src/class.c:2295`）会遍历**所有对象**，找到 `super` 链里含 `c` 的类，把新模块补插进去。这就是"给已被 include 的模块再加一个 include，所有下游自动更新"的实现方式——代价是一次全堆扫描，属于冷路径（模块定义期），可以接受。

---

## 4. `prepend`：origin ICLASS

`prepend` 要让模块方法**覆盖**类自己的方法，而方法表是"类自己的"，不能直接插到类前面。mruby 的做法是把类"掏空"，方法挪到一个 origin 节点里：

```c
/* src/class.c:2392（节选） */
MRB_API void
mrb_prepend_module(mrb_state *mrb, struct RClass *c, struct RClass *m)
{
  mrb_check_frozen(mrb, c);
  if (!(c->flags & MRB_FL_CLASS_IS_PREPENDED)) {
    struct RClass *origin = MRB_OBJ_ALLOC(mrb, MRB_TT_ICLASS, c);   /* 注意 c 当元类 */
    origin->flags |= MRB_FL_CLASS_IS_ORIGIN | MRB_FL_CLASS_IS_INHERITED;
    origin->super = c->super;
    c->super = origin;
    origin->mt = c->mt;      /* 把类原有的方法表整体交给 origin */
    c->mt = NULL;            /* 类自己变成空壳 */
    mrb_field_write_barrier(mrb, (struct RBasic*)c, (struct RBasic*)origin);
    c->flags |= MRB_FL_CLASS_IS_PREPENDED;
  }
  if (include_module_at(mrb, c, c, m, 0) < 0) {
    mrb_raise(mrb, E_ARGUMENT_ERROR, "cyclic prepend detected");
  }
  ...
}
```

执行 `class C; prepend M; end` 之前的链：

```
C (mt = C 自己的方法) ──▶ Object ──▶ ...
```

之后：

```
C (mt = NULL, IS_PREPENDED) ──▶ #<ICLASS M> ──▶ #<ICLASS origin(C)> ──▶ Object ──▶ ...
                                    │                    │
                                 M.mt                原来的 C.mt
```

于是：

- `C.new.x` 先查 `C.mt`（NULL，跳过）→ `M.mt` → 命中，**prepend 生效**
- `def` 之后再写在 `C` 上？不行——`c->mt == NULL` 会让 `mt_writable` 新建一个可写层，**新方法落在 C 上、优先级高于 M**。这正是 Ruby 语义：`prepend` 之后类里重新 `def`，新方法覆盖 prepend 的模块
- 所有"改方法表"的入口都要先 `MRB_CLASS_ORIGIN(c)` 跳过这层壳，否则会写到错误的位置

```c
/* include/mruby/class.h:63 */
#define MRB_CLASS_ORIGIN(c) do {\
  if ((c)->flags & MRB_FL_CLASS_IS_PREPENDED) {\
    (c) = (c)->super;\
    while (!((c)->flags & MRB_FL_CLASS_IS_ORIGIN)) (c) = (c)->super;\
  }\
} while (0)
```

注意它是**宏、原地改写指针**，所以 `mrb_define_method_raw` 一开始要把用户给的类存进 `named`，冻结报错才能报在正确的对象上。

一个类只会有**一个** origin 节点（第二次 prepend 复用），但可以有多个 prepend 的 ICLASS，按 prepend 的**逆序**排在前面（后 prepend 的优先级更高）。

---

## 5. `ancestors` 为什么跳过类本身

```c
/* src/class.c:2677 */
static mrb_value
mrb_mod_ancestors(mrb_state *mrb, mrb_value self)
{
  struct RClass *c = mrb_class_ptr(self);
  mrb_value result = mrb_ary_new(mrb);

  while (c) {
    if (c->tt == MRB_TT_ICLASS) {
      mrb_ary_push(mrb, result, mrb_obj_value(c->c));        /* 打印模块 */
    } else if (!(c->flags & MRB_FL_CLASS_IS_PREPENDED)) {
      mrb_ary_push(mrb, result, mrb_obj_value(c));           /* 被 prepend 的类不打印自己 */
    }
    c = c->super;
  }
  return result;
}
```

两个分支对应两种"不该原样出现"的节点：

- `ICLASS` → 换成它背后的模块（`c->c`），用户看到的是模块名
- `IS_PREPENDED` 的类 → 跳过，因为它原本的位置在 origin 里，而 origin 是 ICLASS（会被上一分支替换成类本身）

所以：

```ruby
module M; end
class C; prepend M; end
p C.ancestors   #=> [M, C, Object, Kernel, BasicObject]
```

反直觉但正确：`C` 出现在 `M` **之后**。

---

## 6. 单例类链与 `extend`

`extend` 不过是 `include` 到单例类上（`src/class.c:2597`）：

```c
MRB_API mrb_value
mrb_obj_extend(mrb_state *mrb, mrb_value obj)
{
  ...
  mrb_value cc = mrb_singleton_class(mrb, obj);      /* 先造单例类 */
  while (argc--) {
    mrb_value mod = argv[argc];
    if (mrb_func_basic_p(mrb, mod, extend_object, mrb_mod_extend_object))
      mrb_include_module(mrb, mrb_class_ptr(cc), mrb_class_ptr(mod));
    else
      mrb_funcall_argv(mrb, mod, extend_object, 1, &obj);   /* 用户覆盖了 extend_object */
    if (!mrb_func_basic_p(mrb, mod, extended, mrb_do_nothing))
      mrb_funcall_argv(mrb, mod, extended, 1, &obj);
  }
  return obj;
}
```

由此得到完整的"类方法继承"链条：

```
Foo.singleton_class ──super──▶ Object.singleton_class ──super──▶ Class ──▶ Module ──▶ Object
        │
        └── 定义 Foo.new / Foo.helper 的地方
```

- `def self.x` / `class << self; def x` → 写进 `Foo.singleton_class.mt`
- `extend M` → 往 `Foo.singleton_class` 的 `super` 链插 ICLASS(M)
- `class Bar < Foo` → `Bar.singleton_class.super == Foo.singleton_class`（`prepare_singleton_class` 分支①），所以 `Bar` 能调 `Foo` 的类方法
- `include M`（M 里含 `def self.x`）不影响 includer 的类方法——但 `module_function` 会：它在**模块的单例类**上复制一份

`include` / `prepend` / `extend` 的 Ruby 入口都遵循同一套"钩子可覆盖"模式：

```c
if (mrb_func_basic_p(mrb, m, append_features, mrb_mod_append_features))
  mrb_include_module(mrb, c, mrb_class_ptr(m));
else
  mrb_funcall_argv(mrb, m, append_features, 1, &mod);   /* 用户自定义 append_features */
if (!mrb_func_basic_p(mrb, m, included, mrb_do_nothing))
  mrb_funcall_argv(mrb, m, included, 1, &mod);          /* included 钩子 */
```

`mrb_func_basic_p` 判断"这个方法还是不是 C 实现"，没被覆盖才走快路径——**既保留 Ruby 的可扩展性，又避免每次 include 都走一次 Ruby 方法调用**。

---

## 7. 验证

```ruby
module M;  def who; :m;  end; end
module N;  def who; :n;  end; end

class Base; end
class C < Base
  include M
  def who; :c; end
end
p C.ancestors          #=> [C, M, Base, Object, Kernel, BasicObject]
p C.new.who            #=> :c（类自己的方法优先于 include）

class D < Base
  include M
  prepend N
  def who; :d; end
end
p D.ancestors          #=> [N, D, M, Base, Object, Kernel, BasicObject]
p D.new.who            #=> :n（prepend 优先）

# 共享方法表：include 之后给模块加方法，立刻可见
module Late; end
class E; include Late; end
module Late; def late; :yes; end; end
p E.new.late           #=> :yes

# 去重 + 顺序：重复 include 不改变优先级
module A; def x; :a; end; end
module B; def x; :b; end; end
class F; include A; include B; end
class G; include A; include B; include A; end
p F.new.x, G.new.x     #=> :b, :b
p F.ancestors          #=> [F, B, A, Object, Kernel, BasicObject]

# extend 走单例类
module Helper; def help; :ok; end; end
obj = Object.new
obj.extend(Helper)
p obj.singleton_class.ancestors.include?(Helper)   #=> true
p Object.new.respond_to?(:help)                    #=> false
```

几个断言都能用 `-e` 直接跑：

```bash
cd ~/src/mruby && build/host/bin/mruby -e 'module M; end; class C; prepend M; end; p C.ancestors'
```

## 8. 自查清单

1. `include` 是复制方法还是共享方法表？共享带来什么可观察语义？
2. 为什么 `include M` 两次只留一个 ICLASS，且第二次的位置更靠后？
3. `prepend` 为什么要把 `c->mt` 搬到 origin 并置 NULL？之后在类里重新 `def` 会落在哪？
4. `MRB_CLASS_ORIGIN` 为什么是宏而不是函数？"原地改写指针"带来什么隐患？
5. `C.ancestors` 里 `C` 为什么排在 prepend 的模块之后？
6. `extend M` 与 `include M` 在链上分别插入哪里？`module_function` 又有什么不同？

上一章：[02 · 方法表与方法查找](./02-method.md) ｜ 返回：[目录](./README.md)

<!-- source-index:begin -->

## 源码索引

对照版本：[`mruby/mruby@f601369`](https://github.com/mruby/mruby/tree/f601369)（mruby 4.1.0-dev）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `src/class.c` | L2221、L2240、L2295、L2521、L2597 | [查看](https://github.com/mruby/mruby/blob/f601369/src/class.c#L2221) |

<!-- source-index:end -->
