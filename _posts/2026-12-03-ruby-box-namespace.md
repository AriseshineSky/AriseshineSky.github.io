---
title: "Ruby::Box：进程内的命名空间隔离是怎么实现的"
date: 2026-12-03 14:30:00 -0600
categories: [ruby, internals]
tags: [ruby, cruby, box, namespace, monkey-patch, source-code]
description: >-
  以 CRuby master（e83592ba14）为线索拆 Ruby::Box：内建类为什么能在 box 里被单独改写
  （rb_classext_t.box + box_classext_tbl 写时复制）、box 为什么是「代码的属性」而不是
  「线程的属性」（def->box 与 current_box_on_cfp）、全局变量与 require 状态怎么分家，
  以及这套设计付出的代价。
---

> 源码：[ruby/ruby](https://github.com/ruby/ruby)，对照本机 `~/src/ruby` 的 **master**（commit `e83592ba14`，`ruby 4.1.0dev`）。文中行号均以该版本为准。
> 术语地图：[CRuby 内部术语地图](/posts/cruby-internals-glossary/)。
> 完整分章见仓库 [`cruby-notes/`](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/cruby-notes)，导航页：[CRuby 源码笔记](/learning/cruby/)。

Monkey patch 是 Ruby 最顺手的能力，也是最容易出事的地方：两个 gem 各自给 `String` 加方法，谁后加载谁生效；两个 gem 依赖不同版本的同一个库，只能升或只能改。进程内想"各过各的"，历史上只有三条路——refinement（只改方法查找）、Ractor（隔离内存、通信受限）、子进程（隔离一切、但贵）。

`Ruby::Box` 走的是第四条：**同一进程、同一个堆，但每个 box 有自己的一套"类定义、常量、全局变量、require 状态"**。开启方式只有一行：

```bash
RUBY_BOX=1 ./ruby -W:no-experimental app.rb
```

（实验特性，必须进程启动时设置；其他值等于关闭，`box.c:1096`。）

## 一、先看它到底隔离了什么

```ruby
X = 1
$g = "main"
class Foo
  def who = "main Foo"
end

box = Ruby::Box.new
box.eval(<<~RUBY)
  X = 2
  $g = "box"
  class Foo
    def who = "box Foo"
    def peek = [X, $g, ::X]
  end
RUBY
```

跑出来是：

```
main  X=1  ::X=1  $g=main  Foo#who=main Foo
box   X=2  $g(box)=box  Foo#who=box Foo   peek=[2, "box", 2]
```

四件事同时成立：常量 `X` 分家、`$g` 分家、同名类 `Foo` 是两个不同的类、box 里的 `::X` 也指向 box 内顶层常量。

再试内建类：

```ruby
box.eval('class String; def shout = upcase + "!"; end')
# main: "hi".respond_to?(:shout) => false
# box : "hi".respond_to?(:shout) => true
```

`String` 这个类对象只有一个，但"`String` 的方法表"在 box 里有另一份。**隔离的是定义空间，不是对象**：所有 box 共用一个 GC 堆，跨 box 传对象是允许的，只是方法按调用点所在的 box 解析。

## 二、`rb_box_t`：一个 box 的运行时大礼包

前面说"box 隔离了定义空间"，但**隔离状态到底存在哪**？答案是 `rb_box_t`
（`internal/box.h:14`，Ruby::Box 对象用 TypedData 包着它）。把 24 个字段按用途分组，
整篇文章的三个机制就都对上了落点：

```c
/* internal/box.h:14（完整字段，去掉注释） */
struct rb_box_struct {
    VALUE box_object;                  /* 对应的 Ruby::Box 对象（C 侧回指） */
    long  box_id;                      /* 生成 per-box 扩展文件名用 */

    VALUE top_self;                    /* 这个 box 的 main 对象（顶层 self） */

    VALUE load_path;                   /* 自己的 $LOAD_PATH */
    VALUE load_path_snapshot;          /* 快照：判断"有没有被改过" */
    VALUE load_path_check_cache;       /* realpath/可读性检查的缓存 */
    VALUE expanded_load_path;          /* 展开后的路径缓存（省重复展开） */
    rb_len_t expanded_load_path_maxlen;

    VALUE loaded_features;             /* 自己的 $LOADED_FEATURES */
    VALUE loaded_features_snapshot;
    VALUE loaded_features_realpaths;   /* feature → realpath */
    VALUE loaded_features_realpath_map;
    struct st_table *loaded_features_index;  /* 按 basename/索引快速查 */
    struct st_table *loading_table;          /* require 进行中（循环检测） */
    VALUE ruby_dln_libmap;             /* 本 box 的 dlopen 句柄表 */

    VALUE gvar_tbl;                    /* 全局变量快照表 */
    struct st_table *classext_cow_classes;  /* 本 box 里 COW 过的类 */

    bool is_root;                      /* root box */
    bool is_user;                      /* 用户可见的 box */
    bool is_optional;                  /* Ruby::Box.new 出来的（非 main） */
};
```

### 字段与机制的对应

| 字段组 | 回答的问题 | 对应正文 |
| --- | --- | --- |
| `box_object` / `box_id` / `top_self` | 这个 box 的"身份"：C ↔ Ruby 互指、id、顶层 self | 一、四 |
| `load_path*`（5 个字段） | `$LOAD_PATH` 是否隔离、**改过没有**、展开结果缓存 | 五 |
| `loaded_features*` + `loading_table` | 哪些文件已加载、按 realpath 去重、循环 require 检测 | 五 |
| `ruby_dln_libmap` | 每个 box 各自的 dlopen 句柄 → 原生扩展每 box 一份拷贝 | 五 |
| `gvar_tbl` | 全局变量的快照语义 | 五 |
| `classext_cow_classes` | 哪些类的 classext 在本 box 被复制过（缓存失效 + 释放时回滚） | 三 |
| `is_root` / `is_user` / `is_optional` | 四种 box 的身份判定 | 本节 |

### 三个布尔位，四种 box

标志位不是随便组合的，它们与一组宏（`internal/box.h:57-63`）绑定：

```c
#define BOX_ROOT_P(box)     (box && box->is_root)
#define BOX_USER_P(box)     (box && box->is_user)
#define BOX_OPTIONAL_P(box) (box && box->is_optional)
#define BOX_MASTER_P(box)   (box && !box->is_root && !box->is_user)   /* 两个都没有 */
#define BOX_MAIN_P(box)     (box && box->is_user && !box->is_optional)
#define BOX_MUTABLE_P(box)  (box && (box->is_root || box->is_user))
```

实测（`RUBY_BOX=1 ./ruby`，`inspect` 直接把位打出来了）：

```text
master=#<Ruby::Box:1,master>           ← is_root=false, is_user=false
root  =#<Ruby::Box:2,root>             ← is_root=true
main  =#<Ruby::Box:3,user,main>        ← is_user=true, is_optional=false
a     =#<Ruby::Box:4,user,optional>    ← is_user=true, is_optional=true（Ruby::Box.new）
```

`box_id` 是全局自增的（root `0`，master `1`，root 之上的用户 box 从 `2`/`3` 开始），
它存在的唯一理由是**给每个 box 的扩展拷贝生成不同文件名**——同一个 `.so` 要
`dlopen` 多次而不冲突，就得靠这个 id 区分路径。

### 生命周期：谁分配、谁标记、谁回滚

- **分配**：`Ruby::Box.new` 走 `TypedData_Make_Struct(klass, rb_box_t, &rb_box_data_type, entry)`
  （`box.c:361`）；master box 用另一个 `rb_master_box_data_type`——两个类型，因为它们的
  创建路径与所有权不同。
- **标记**：box 的 `dmark` 会 `rb_gc_mark` 12 个 VALUE（`box_object`、`top_self`、`load_path`
  三件套、`loaded_features` 四件套、`ruby_dln_libmap`、`gvar_tbl`），
  再加 `rb_mark_set(classext_cow_classes)`——注意它 mark 的是**集合里的类对象**，
  不是 `st_table` 本身。
- **回滚**：box 释放时 `st_foreach(box->classext_cow_classes, free_classext_for_box, box)`
  逐个把这个 box 复制出去的 classext 释放掉。**这是"隔离不泄漏"的关键**：没有这份记账，
  一个 box 结束时你根本不知道该清理哪些类。

一句话总结：**`rb_box_t` 就是"一个 box 的隔离状态清单"**——凡是需要按 box 区分的东西，
都能在这 24 个字段里找到对应项；找不到的，就说明它压根没被隔离（比如对象与 GC 堆）。

## 三、机制一：给类定义加一个 `box` 维度

CRuby 早前就把"类对象"和"类定义"拆开了：`struct RClass` 只有对象头，定义放在 `rb_classext_t` 里（`super`、`m_tbl`、`const_tbl`、子类、ivar 布局……）。box 只是给这个结构加了第一个字段：

```c
/* internal/class.h:40 */
struct rb_classext_struct {
    const rb_box_t *box;
    VALUE super;
    ...
    struct rb_id_table *m_tbl;
    struct rb_id_table *const_tbl;
```

需要多份定义的类，对象会大一点：

```c
/* internal/class.h:110 */
struct RClass_boxable {
    struct RClass_and_rb_classext_t base;   /* 普通 RClass + prime classext */
    st_table *box_classext_tbl;             /* box_object -> rb_classext_t * */
};
```

**谁 boxable？** 只有 master box（所有 box 的母版，不跑用户代码）里创建的类，也就是内建类（`class.c:639`）。box 里新建的 `class Foo` 本来就只属于那个 box，不需要复制，prime 直接可写（`class.c:630`）。

读的时候先看"有没有被任何 box 改过"，没有就直接用共享的 prime：

```c
/* internal/class.h:393 */
RCLASS_EXT_READABLE(VALUE obj) {
    if (RCLASS_PRIME_CLASSEXT_READABLE_P(obj)) {
        return RCLASS_EXT_PRIME(obj);     /* 快路径：一条 if */
    }
    box = rb_current_box();                /* 只有被改过的类才走到这里 */
    ...
    return RCLASS_EXT_READABLE_LOOKUP(obj, box);
}
```

`RCLASS_M_TBL(c)` / `RCLASS_CONST_TBL(c)` 这些遍布 VM 的宏，第一跳就是这个函数（`internal/class.h:204-206`）。所以"没被改过的类"在启用 box 后几乎零成本。

改的时候才复制（COW，`class.c:329`）：

| 复制 | 共享 / 置空 |
|---|---|
| `m_tbl`（方法表）、`const_tbl`（常量表） | `super`（超类链不变） |
| `fields_obj`（类实例变量）、`cvc_tbl`（类变量） | `subclasses`、`allocator`、`included` 等 |
| — | `cc_tbl`、`callable_m_tbl` **置空**（调用缓存必须每 box 一份） |

复制出来的 classext 用 `RCLASS_SET_BOX_CLASSEXT`（`internal/class.h:305`）挂进哈希表，并把类记进 `box->classext_cow_classes`（`class.c:195`）——后者是缓存失效时"这个 box 改过谁"的清单。

顺带解释一个看着神奇的现象：`box::FOO` 为什么能读到 box 内的顶层常量？因为 Box 对象（它是 `Module` 的子类）创建时，常量表被直接指向了"box 内 `Object`"的常量表：

```c
/* box.c:428（box_initialize 节选） */
    RCLASS_SET_PRIME_CLASSEXT_WRITABLE(box_value, true);
    object_classext = RCLASS_EXT_WRITABLE_IN_BOX(rb_cObject, box);
    RCLASS_SET_CONST_TBL(box_value, RCLASSEXT_CONST_TBL(object_classext), true);
```

顶层常量存在"box 内 `Object`"的常量表里，Box 对象查的是同一张表，所以 `box::FOO` 恰好等于 box 里的 `::FOO`。

## 四、机制二：box 属于代码，不属于线程

如果 box 是线程/执行上下文的属性，一切都会简单——也很容易做错。CRuby 的做法是把它烙在**方法定义**上：

```c
/* method.h:209（rb_method_definition_t 的最后一个字段） */
    const rb_box_t *box;

/* vm_method.c:1228 */
    def->box = rb_current_box();
```

于是调用时怎么知道现在在哪个 box？看栈帧（`vm.c:3423`）：

```c
/* vm.c:3423（节选） */
static const rb_box_t *
current_box_on_cfp(const rb_execution_context_t *ec, const rb_control_frame_t *cfp)
{
    const VALUE *lep = VM_EP_RUBY_LEP(ec, cfp);
    if (VM_ENV_FRAME_TYPE_P(lep, VM_FRAME_MAGIC_METHOD) ||
        VM_ENV_FRAME_TYPE_P(lep, VM_FRAME_MAGIC_CFUNC)) {
        cme = check_method_entry(lep[VM_ENV_DATA_INDEX_ME_CREF], TRUE);
        return cme->def->box;          /* 方法帧：看方法在哪定义 */
    }
    else if (VM_ENV_FRAME_TYPE_P(lep, VM_FRAME_MAGIC_TOP) ||
             VM_ENV_FRAME_TYPE_P(lep, VM_FRAME_MAGIC_CLASS)) {
        return VM_ENV_BOX(lep);        /* TOP/CLASS 帧：box 在栈上 */
    }
    ...
}
```

`box.eval(str)` 就是把 box 写进新压入的 TOP 帧（`box.c:980` → `vm.c:3300` → `vm_set_top_stack`，`vm.c:943`）。C 代码要在指定 box 里跑回调，用 `rb_vm_call_cfunc_in_box`（`vm.c:3371`），做法一样。

这解释了一个初看反直觉的现象：

```ruby
p_main = proc { X }          # main 定义，X=1
p_box  = box.eval('proc { X }')   # box 定义，X=2

box.eval('->(pr){ pr.call }').call(p_main)   # => 1
p_box.call                                   # => 2
```

proc 在别的 box 里执行，读到的仍是**定义处**的 `X`。同理，main 里 `def main_peek` 定义的方法在 box 里 `defined?` 为 nil——它属于 main 的 `Object`，而 box 有自己的一份 `Object` 方法表。这是强隔离的必然结果。

## 五、机制三：全局变量、require、原生扩展

**全局变量**存在 `rb_box_t.gvar_tbl`（一个 Hash，key 是变量名符号），并且是"快照语义"：box 第一次读某个全局变量时把当前值 `clone` 一份存进自己的表，之后各自演进（`variable.c:1052`、`:1096`）。

**require 状态**是 box 结构体里的一组字段：`loaded_features`、`loading_table`、`load_path`……（`internal/box.h:24-35`）。`box.require` 先给当前帧打 `VM_FRAME_FLAG_BOX_REQUIRE`（`box.c:914`），`require` 内部再用 `rb_vm_loading_box`（`vm.c:3486`）找"新文件该加载进哪个 box"。于是同一个文件可以在两个 box 里各加载一次，`$LOADED_FEATURES` 也各自独立。

**原生扩展**最麻烦：`.so` 有静态变量，没有"按 box 复制定义"的机制。做法是复制文件——把 `.so` 拷进 `_ruby_box_*` 临时目录，各 box `dlopen` 各自的副本（`box.c:877`），静态状态自然分开。

## 六、代价：这套设计不便宜

| 代价 | 说明 |
|---|---|
| classext 复制 | 第一次在某个 box 改某个内建类时发生，复制方法表/常量表/类变量/类实例变量 |
| 读路径变慢 | 该类被任一 box 改过之后，每次读都要 `rb_current_box()` + 哈希查找 |
| 缓存失效成本 | 方法重定义要遍历 prime + 所有 box 的 classext（`vm_method.c:462`） |
| `rb_funcall` 变慢 | 全局 cc 缓存（gccct）的 key 里带 box：`(klass ^ box) >> 3 ^ mid`（`vm_eval.c:406`） |
| COW 触发过频 | `cc_tbl`/`callable_m_tbl`/`cvc_tbl` 都在 classext 里，**普通方法调用**就可能写它们，导致复制（`doc/language/box.md:351` 的待改进项） |

还有一条是行为上的 breaking change：内建方法在 root box 里运行，所以你在 box 里重写 `Hash#each` 不会影响 `Hash#map`（`doc/language/box.md:333`）。想改就得连 `Hash#map` 一起改。对"内置方法终于不会被用户 monkey patch 破坏"来说这是优点，对依赖"改底层就能改上层"的代码来说是坑。

## 七、这套设计给我们的启示

1. **间接层要早做**：正因为 3.x 就把 `RClass` 和 `rb_classext_t` 拆开了，box 才能靠"多份 classext"落地，而不是改上千处 `RCLASS_*` 调用点。
2. **快路径要能"回到不隔离的状态"**：`RCLASS_PRIME_CLASSEXT_READABLE_P` 一个判断，让没用 box 的进程几乎零成本。
3. **运行时状态要显式建模**：box 不是线程属性，而是帧/方法定义属性——这让"同一线程里同时存在多个 box"和"proc 跨 box 携带定义"都自然成立。
4. **缓存的 key 要跟着隔离维度走**：inline cache 放 classext、gccct 的 key 混入 box，否则就是"用错 box 的方法"。

## 系列

本章属于新的 [CRuby 源码笔记](/learning/cruby/) 专栏，完整版（含四段可复现实验、每个函数的分步讲解、`RCLASS_EXT_*` 的读写路径图）：

1. [Ruby::Box 如何实现命名空间隔离](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/cruby-notes/01-box.md) — 本文

后续计划：对象形状（shape）与 ivar 布局、GC 写屏障与 box、Ractor 与 box 能否共存。

## 复现

```bash
cd ~/src/ruby && make -j"$(nproc)"
RUBY_BOX=1 ./ruby -W:no-experimental -e 'p Ruby::Box.current, Ruby::Box.enabled?'
# #<Ruby::Box:3,user,main>
# true
```

想看每个 box 的 classext 长什么样，需要 `RUBY_DEBUG=1` 构建，然后 `dump_classext(String)`（`box.c:1230` 起）——那是理解写时复制最直观的工具。

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@e83592ba14`](https://github.com/ruby/ruby/tree/e83592ba14)（ruby 4.1.0dev）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `box.c` | L877 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/box.c#L877) |
| `box.c` | L914 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/box.c#L914) |
| `box.c` | L980 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/box.c#L980) |
| `box.c` | L1096 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/box.c#L1096) |
| `box.c` | L1230 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/box.c#L1230) |
| `class.c` | L195 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L195) |
| `class.c` | L329 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L329) |
| `class.c` | L630 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L630) |
| `class.c` | L639 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/class.c#L639) |
| `internal/class.h` | L204-L206 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/class.h#L204-L206) |
| `internal/class.h` | L305 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/class.h#L305) |
| `vm.c` | L943 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm.c#L943) |
| `vm.c` | L3300 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm.c#L3300) |
| `vm.c` | L3371 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm.c#L3371) |
| `vm.c` | L3423 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm.c#L3423) |
| `vm.c` | L3486 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm.c#L3486) |
| `variable.c` | L1052 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/variable.c#L1052) |
| `internal/box.h` | L24-L35 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/internal/box.h#L24-L35) |
| `vm_method.c` | L462 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_method.c#L462) |
| `vm_eval.c` | L406 | [查看](https://github.com/ruby/ruby/blob/e83592ba14/vm_eval.c#L406) |

<!-- source-index:end -->
