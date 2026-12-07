# 第 1 章 · Ruby::Box 如何实现命名空间隔离

> 对照源码：**CRuby master**，`ruby 4.1.0dev (2026-11-02T08:40:53Z master e83592ba14)`（本机 `~/src/ruby`）。
> 文中 `box.c:406` 形式的行号均以该 commit 为准。
> 系列导航：[CRuby 源码笔记](./README.md)。

## 本章要回答的问题

1. `Ruby::Box` 到底隔离了什么？是对象、堆，还是"定义的空间"？
2. 同一个 `String` 类，为什么在 box 里加的方法外面看不见？类对象被复制了吗？
3. box 是"线程属性"还是"代码属性"？为什么 box 里调用 main 定义的 `proc` 仍读到 main 的 `X`？
4. `box::FOO` 是怎么解析到 box 内顶层常量的？
5. `require` 一个 `.so` 扩展时，为什么每个 box 都要一份拷贝？
6. `rb_box_t` 里每个字段分别由谁维护？box 什么时候被释放，什么时候会变成悬空指针？

## 读完你会知道

- `rb_classext_t` 上的 `box` 字段与 `box_classext_tbl` 哈希表如何做到"每个 box 一份类定义"；
- 写时复制（COW）发生在哪个函数，复制了哪些表、哪些没复制；
- 一个方法帧的 box 由 `cme->def->box` 决定，TOP 帧由栈上的 `VM_ENV_BOX` 决定；
- 常量/方法缓存在 box 存在时如何失效，为什么 `rb_funcall` 的全局缓存要把 box 编进 key；
- 全局变量、`require` 状态、原生扩展各自怎么隔离；
- `rb_box_t` 那 18 个字段各自的写入者/读取者，以及它为什么是裸指针、谁负责保活；
- 这套设计的代价：classext COW 的触发频率、缓存命中率下降、实验性限制。

---

## 1.1 为什么要 box

Ruby 进程里只有一个"定义空间"：`String#blank?` 一旦被某个 gem 定义，全进程都生效；两个 gem 依赖不同版本的 `json`，要么升级要么打架。历史上能缓解这个问题的工具各有取舍：

| 方案 | 隔离对象 | 代价 |
|---|---|---|
| `Module#refine` | 方法查找（词法作用域内） | 只能改方法，不能隔离常量/全局变量；调用点要 `using` |
| `Ractor` | 内存对象（不可变共享 + 拷贝） | 不能共享可变对象，通信要消息；对既有 gem 不兼容 |
| 子进程 | 整个进程 | 启动成本、IPC、无法共享句柄 |
| **`Ruby::Box`** | **类/模块定义、常量、全局变量、require 状态** | 同一进程内共享堆；实验性；内置方法行为变化 |

`doc/language/box.md:3` 对它的定位只有一句话："provide separated spaces in a Ruby process, to isolate application code, libraries and monkey patches"。

注意"separated spaces"指的是**定义空间**（哪些类方法、哪些常量、哪些全局变量可见），而不是堆。对象仍然在同一个 GC 堆里，跨 box 传递对象是允许的——隔离的是"这个名字在这个 box 里解析成什么"，不是"这块内存属于谁"。

## 1.2 先看语义：四种 box

`doc/language/box.md:69` 定义了 box 的类型，代码里对应 `rb_box_t` 的三个布尔字段编码出的四种类型（`internal/box.h:40-42`，详见 §1.4.8）：

```
[master]  ← 所有 box 的母版，不运行代码
   │
   ├── [root]   内建类/模块在这里定义、运行
   │
   ├── [main]   ruby 命令行指定的主程序跑在这里
   │
   ├── [optional]  Ruby::Box.new 创建的普通用户 box
   └── [optional]  ...
```

| 类型 | 判定宏（`internal/box.h:56-61`） | 说明 |
|---|---|---|
| master | `BOX_MASTER_P` | 只作为复制源；`classext_cow_classes` 恒为 NULL |
| root | `BOX_ROOT_P` | 内建类在此运行；`Ruby::Box.root` |
| main | `BOX_MAIN_P`（user 且非 optional） | 主程序；`Ruby::Box.main` |
| user/optional | `BOX_USER_P` / `BOX_OPTIONAL_P` | `Ruby::Box.new` |

`RUBY_BOX=1` 之外的值一律视为关闭（`box.c:1096`），且必须在进程启动时设置：

```c
/* box.c:1096 */
Init_enable_box(void)
{
    const char *env = getenv("RUBY_BOX");
    if (env && strlen(env) == 1 && env[0] == '1') {
        ruby_box_enabled = true;
    }
    else {
        ruby_box_init_done = true;
    }
}
```

root / main 两个 box 在内建库加载之前就建好（`ruby.c:1853` 调 `rb_initialize_mandatory_boxes()`，实现在 `box.c:1016`），这样 RubyGems 这类"写在 Ruby 里的启动代码"也能各自在自己的 box 里跑。

### 四条可观察的保证

跑一段实验（`RUBY_BOX=1 ./ruby -W:no-experimental`，完整脚本见 §1.11）：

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

```
main  X=1  ::X=1  $g=main  Foo#who=main Foo
box   X=2  $g(box)=box  Foo#who=box Foo   peek=[2, "box", 2]
```

四件事同时成立：

1. 常量 `X` 在两个 box 里是两个不同的常量（`box::X == 2`）；
2. 全局变量 `$g` 各自独立；
3. 同名类 `Foo` 在两个 box 里是不同的类，方法互不覆盖；
4. box 里的 `::X` 也指向 box 内顶层常量（`2`），不是 main 的 `1`。

再试内建类：

```ruby
box.eval('class String; def shout = upcase + "!"; end')
puts "main: #{"hi".respond_to?(:shout)}  box: #{box.eval('"hi".respond_to?(:shout)')}"
```

```
main: false  box: true
```

`String` 这个类对象只有一个，但"`String` 的方法表"在 box 里有另一份。这正是本章要拆开的核心机制。

## 1.3 总图：隔离由六处结构共同完成

| 想隔离的东西 | 存放位置 | 关键代码 |
|---|---|---|
| 类/模块的方法表 | `rb_classext_t.m_tbl`（每个 box 一份） | `internal/class.h:442` |
| 常量表 | `rb_classext_t.const_tbl` | `internal/class.h:393` |
| 类变量 / 类实例变量 | `cvc_tbl` / `fields_obj` | `class.c:329`（复制处） |
| 方法的"定义归属" | `rb_method_definition_t.box` | `method.h:209` |
| 全局变量 | `rb_box_t.gvar_tbl` | `internal/box.h:37` |
| `require` 状态 | `rb_box_t.loaded_features` 等 | `internal/box.h:24-35` |
| 当前执行代码属于哪个 box | 栈帧（`VM_ENV_BOX` 或 `cme->def->box`） | `vm.c:3423` |
| 原生扩展的静态状态 | 每个 box 一份 `.so` 拷贝 | `box.c:877` |

`rb_box_t` 本身是一个"每 box 的运行时大礼包"（`internal/box.h:14`）：

```c
/* internal/box.h:14（完整字段） */
struct rb_box_struct {
    VALUE box_object;                  /* 对应的 Ruby::Box 对象 */
    long  box_id;                      /* 生成 per-box 扩展文件名 */
    VALUE top_self;                    /* 这个 box 的 main 对象 */
    VALUE load_path;                   /* 自己的 $LOAD_PATH */
    VALUE load_path_snapshot;          /* 快照：判断是否被改过 */
    VALUE load_path_check_cache;       /* 可读性/realpath 检查缓存 */
    VALUE expanded_load_path;          /* 展开后的路径缓存 */
    rb_len_t expanded_load_path_maxlen;
    VALUE loaded_features;             /* 自己的 $LOADED_FEATURES */
    VALUE loaded_features_snapshot;
    VALUE loaded_features_realpaths;
    VALUE loaded_features_realpath_map;
    struct st_table *loaded_features_index;
    struct st_table *loading_table;    /* require 进行中（循环检测） */
    VALUE ruby_dln_libmap;             /* 本 box 的 dlopen 句柄表 */
    VALUE gvar_tbl;                    /* 全局变量快照表 */
    struct st_table *classext_cow_classes;  /* 在本 box 里 COW 过的类 */
    bool is_root, is_user, is_optional;
};
```

两个容易低估的字段：

- `classext_cow_classes`：既是缓存失效的依据，也是**释放时回滚的依据**——box 结束时
  `st_foreach(..., free_classext_for_box, box)` 逐个释放本 box 复制出去的 classext；
- `ruby_dln_libmap`：每个 box 自己的 `dlopen` 句柄表。原生扩展"每 box 一份拷贝"不是提示词，
  而是这张表 + `box_id` 拼出的不同文件名。

标志位与宏一一对应（`internal/box.h:57-63`）：`BOX_ROOT_P` / `BOX_USER_P` / `BOX_OPTIONAL_P` /
`BOX_MASTER_P`（两个都 false）/ `BOX_MAIN_P`（user 且非 optional）/ `BOX_MUTABLE_P`。
`inspect` 把它们打了出来：`#<Ruby::Box:1,master>`、`#<Ruby::Box:2,root>`、
`#<Ruby::Box:3,user,main>`、`#<Ruby::Box:4,user,optional>`。
GC 标记列表见 `box.c:229-245`（12 个 VALUE + `rb_mark_set(classext_cow_classes)`）。

## 1.4 `rb_box_t`：逐字段解剖

`internal/box.h:14-43` 里的成员按来源分成五组：身份、main 对象、加载状态、全局变量、classext 归属，最后三个 bool 编码 box 的类型。这一节按组过一遍：谁写、谁读、GC 怎么处理、box 什么时候死。后面几节（classext、方法、require）都会回来引用这些字段。

### 1.4.1 布局：18 个字、144 字节

```c
/* internal/box.h:14（完整，注释已移除） */
struct rb_box_struct {
    VALUE box_object;                       /* :19  对应的 Ruby::Box 对象 */
    long box_id;                            /* :20  进程内编号 */
    VALUE top_self;                         /* :22  这个 box 的 main 对象 */
    VALUE load_path;                        /* :24 */
    VALUE load_path_snapshot;               /* :25 */
    VALUE load_path_check_cache;            /* :26 */
    VALUE expanded_load_path;               /* :27 */
    rb_len_t expanded_load_path_maxlen;     /* :28 */
    VALUE loaded_features;                  /* :29 */
    VALUE loaded_features_snapshot;         /* :30 */
    VALUE loaded_features_realpaths;        /* :31 */
    VALUE loaded_features_realpath_map;     /* :32 */
    struct st_table *loaded_features_index; /* :33 */
    struct st_table *loading_table;         /* :34 */
    VALUE ruby_dln_libmap;                  /* :35 */
    VALUE gvar_tbl;                         /* :37 */
    struct st_table *classext_cow_classes;  /* :38 */
    bool is_root, is_user, is_optional;     /* :40-42 */
};
```

64 位、`rb_len_t == long` 的构建里它是 **17 个 8 字节字段 + 1 个装三个 bool 的字 = 144 字节**（`gdb -ex 'ptype /o rb_box_t' ./ruby` 实测，最后有 5 字节 padding）。字段少、访问热，所以作者没有用 union 或 enum，直接平铺 + 宏。

| 组 | 字段 | 一句话职责 |
|---|---|---|
| 身份 | `box_object`、`box_id` | Ruby 侧把手 + 进程内编号 |
| main 对象 | `top_self` | 这个 box 里 `self` 的备胎 |
| 加载状态 | `load_path*`(5)、`loaded_features*`(4)、`loaded_features_index`、`loading_table`、`ruby_dln_libmap` | `$LOAD_PATH` / `$LOADED_FEATURES` / `require` 的每 box 副本与缓存 |
| 全局变量 | `gvar_tbl` | user box 的 `$g` 存储 |
| classext 归属 | `classext_cow_classes` | 本 box COW 过的类（释放时要用） |
| 类型标志 | `is_root`、`is_user`、`is_optional` | 四种 box 的编码 |

有一个结构性事实要先交代：**`rb_box_t` 不是 Ruby 对象**。它是 `Ruby::Box::Entry` 这个 TypedData 里的裸结构体（`box.c:358` 的 `rb_box_entry_alloc`），`Ruby::Box` 对象只是它的把手。所以它能被 `def->box`、`classext->box`、栈帧 specval 以**裸指针**形式引用——GC 根本看不到这些引用。§1.4.9 会讲这套约定的代价。

### 1.4.2 `box_object`：唯一的 Ruby 侧把手

设置它的两条路径都很直接：

```c
/* box.c:406 box_initialize（节选） */
entry = rb_class_new_instance_pass_kw(0, NULL, rb_cBoxEntry);  /* :419 */
box = get_box_struct_internal(entry);
box->box_object = box_value;                                   /* :421 */
box->box_id = box_generate_id();                               /* :422 */
rb_define_singleton_method(box->load_path, "resolve_feature_path",
                           rb_resolve_feature_path, 1);        /* :423 */
```

```c
/* box.c:930 initialize_master_box（节选） */
master->classext_cow_classes = NULL;   /* :951 master 上不会有 COW */
vm->master_box = master;               /* :953 */
if (rb_box_available()) {
    master_box = rb_obj_alloc(rb_cBox);                            /* :960 */
    master->box_id = box_generate_id();                            /* :964 */
    master->box_object = master_box;                               /* :965 */
    entry = TypedData_Wrap_Struct(rb_cBoxEntry, &rb_master_box_data_type, master);
    rb_ivar_set(master_box, id_box_entry, entry);
    rb_gc_register_mark_object(master_box);                        /* :970-971 */
    rb_gc_register_mark_object(entry);
}
else {
    master->box_id = 1;                                            /* :974 */
    master->box_object = Qnil;                                     /* :975 */
}
```

反向取值只有一个入口：`rb_get_box_t`（`box.c:375-390`）。它每次调用都要 `CONST_ID(__box_entry__)` + `rb_attr_get` 走一遍实例变量查找：

```c
/* box.c:375 */
rb_box_t *
rb_get_box_t(VALUE box)
{
    if (NIL_P(box)) return (rb_box_t *)rb_root_box();   /* nil 当 root 用 */
    VM_ASSERT(BOX_OBJ_P(box));
    CONST_ID(id_box_entry, "__box_entry__");
    entry = rb_attr_get(box, id_box_entry);
    return get_box_struct_internal(entry);
}
```

那个实例变量对 Ruby 侧是隐形的：`CONST_ID` 用的是不带 `@` 的名字，`rb_intern` 按名字解析出的 ID 类型不是 `ID_INSTANCE`，于是 `rb_is_instance_id()` 为假，`instance_variables` / `inspect` 都会跳过它（`variable.c:2515`、`object.c:751`）。实测 `b.instance_variables == []`，而 `b.instance_variable_get(:__box_entry__)` 直接报 `NameError`（Ruby 侧不允许非 `@` 开头的 ivar 名）。这正是 `doc/language/box.md` 的 TODO "Make an internal data container class `Ruby::Box::Entry` invisible" 想要的半成品效果：类还在（`Ruby::Box::Entry` 是个公开常量），实例变量已经看不到了。

`box_object` 的读者遍布各处，可以当成"从 C 回 Ruby"的唯一出口：

| 位置 | 用途 |
|---|---|
| `load.c:901` | `load_wrapping`：optional box 的 `load` 拿它当 wrapper |
| `load.c:1260` | `load_ext`：`rb_box_local_extension(box->box_object, ...)` 复制 `.so` |
| `vm_eval.c:468-476` | `gccct` 的 cache key：`box_value = box->box_object` |
| `proc.c:2870-2873` | `Method#box` 的返回值 |
| `class.c:188`、`internal/class.h:365` | `box_classext_tbl` 的 key（按 Box 对象索引） |
| `ruby.c:817` | `-r` 的库用 `main_box->box_object` 当接收者 `require` |
| `gc.c:3860`、`vm.c:4006`、`imemo.c:483` | GC 侧的保活标记（见 §1.4.9） |

注意 `box_object` 可以是 `0`：`box_entry_initialize` 先把它置 0（`box.c:175`，注释 "These will be updated immediately"），`box_initialize` 立刻补上。`rb_get_box_object`（`box.c:393`）断言非 0，GC 的 `rb_gc_update_references` 也做了 `if (box->box_object)` 判断。禁用模式（没设 `RUBY_BOX=1`）下 master 的 `box_object` 就是 `Qnil`，而 `Ruby::Box.master/root/main` 这些单例方法只在启用时定义（`box.c:1311-1313`），所以从 Ruby 侧摸不到这个"空把手"。

### 1.4.3 `box_id`：进程内单调编号

```c
/* box.c:154 */
static long box_id_counter = 0;

static long
box_generate_id(void)
{
    long id;
    RB_VM_LOCKING() { id = ++box_id_counter; }
    return id;
}
```

- 编号从 1 开始：master 1、root 2、main 3，之后每个 `Ruby::Box.new` 递增。实测 `#<Ruby::Box:1,master> #<Ruby::Box:2,root> #<Ruby::Box:3,user,main> #<Ruby::Box:4,user,optional>`。
- 三个用处：`inspect`（`box.c:1055`）、box 内扩展副本的文件名（`box.c:886`，`<tmpdir>/_ruby_box_<pid>/<box_id>_<seq>_<basename>`）、`vm_dump.c` 的崩溃报告（`vm_dump.c:1502` 打印当前 box id/类型，`vm_dump.c:176/394` 每帧打印 `b:%04ld`，超过 4 位会 `% 10000` 截断）。
- 它只保证"当前进程内唯一"；扩展文件名里另有 pid 与 `box_ext_seq` 兜底。

### 1.4.4 `top_self`：每个 box 的 main 对象

创建路径分成两种，值得单独记：

| box | `top_self` 谁创建 |
|---|---|
| master | `Init_top_self`（`vm.c:5171-5178`）——那时 `root_box` 还是 NULL，`rb_root_box()` 回退到 master（见 §1.4.10） |
| root / main / user | `box_entry_initialize`（`box.c:178-180`），经 `rb_class_new_instance(rb_cBox)` → `box_initialize` → Entry 分配 |

```c
/* box.c:178 */
box->top_self = rb_obj_alloc(rb_cObject);
rb_define_singleton_method(box->top_self, "to_s", box_main_to_s, 0);
rb_define_alias(rb_singleton_class(box->top_self), "inspect", "to_s");
```

所以任何 box 的 `top_self` 打印出来都是 `main`。读者有四个：

```c
/* vm.c:5162 */
VALUE
rb_vm_top_self(void)
{
    const rb_box_t *box = rb_current_box();
    VM_ASSERT(box);
    VM_ASSERT(box->top_self);
    return box->top_self;
}
```

1. `rb_vm_top_self()`——返回**当前 box** 的 `top_self`，调用点包括新线程初始化（`vm.c:4982`）、启动期 `require_libraries`（`ruby.c:788`）、`eval`/`binding` 的缺省 self（`vm_eval.c:2129/2222`）、`load_wrapping` 里克隆模板（`load.c:849/854`），以及把顶层方法装到 `rb_singleton_class(rb_vm_top_self())`（`vm_method.c:3827`、`eval.c:2340` 等）；
2. `load_wrapping`（`load.c:832-870`）：`box.load "x.rb"` 时把 `th->top_self` 换成 `box->top_self`，文件里的 `self` 才是这个 box 的 main；
3. 线程创建（`vm.c:4291`）：`th->top_self = box->top_self`；
4. autoload（`variable.c:3212-3220`）：用 `box->top_self` 当接收者调 `require`，让 box 里的 RubyGems/Zeitwerk 钩子生效。

反过来，**`Box#eval` 不用它**：`vm_set_top_stack`（`vm.c:943-955`）压 TOP 帧时 `self` 取的是 `rb_ec_thread_ptr(ec)->top_self`，box 只进 specval。实测 `box.eval("self").equal?(self) == true`——`eval` 出来的顶层 `self` 还是调用线程的那个。这个不对称是理解 `eval` 与 `load` 行为差异的关键。

实测 master / root / main 的 `top_self` 互不相同（gdb：`140736922321056` / `140736922353376` / `140736922353440`）：master 那份是启动期用的，root/main 各自在 `rb_initialize_mandatory_boxes` 里新建。

### 1.4.5 加载状态：12 个字段组成的缓存机器

这 12 个字段是同一个模式的三份拷贝：**"用户可见的数组 + 用于检测改动的快照 + 派生缓存"**。

| 字段 | 谁写 | 谁读 | GC |
|---|---|---|---|
| `load_path` | `box.c:181` 初始 `rb_ary_dup(master->load_path)`；`ruby.c:756` 启动期 push；`load.c:180` 是 `$LOAD_PATH` 的 getter | `load.c:59-113`、`search_required` | mark + update |
| `load_path_snapshot` | `load.c:111` 在重建 expanded 后 `rb_ary_replace` | `load.c:119-123` 判断共享是否被打破 | mark + update |
| `load_path_check_cache` | `load.c:126-152` 三态：`0`=无需重算、`Qtrue`=含非 String 元素、String=含相对路径时记下的 cwd | 同上 | mark + update |
| `expanded_load_path` | `load.c:107` | `load.c:163`、`file.c:8219/8266` | mark + update |
| `expanded_load_path_maxlen` | `load.c:161`，**只在 `maxlen != 0` 时写** | `load.c:172` | 标量 |
| `loaded_features` | `load.c:705` push；`ruby.c:2572-2584` 编码转换 | `rb_provide_feature`、`feature_provided` | mark + update |
| `loaded_features_snapshot` | `load.c:704` 先清空、`load.c:707` 再同步 | `load.c:192/372/404` | mark + update |
| `loaded_features_realpaths` | `load.c:379-410` 重建 | `load.c:1397` 判断是否已加载 | mark + update |
| `loaded_features_realpath_map` | 同上；master 上 `rb_obj_hide`（`box.c:945-947`） | `load.c:380/785/1367`、`realpath_internal_cached` | mark + update |
| `loaded_features_index` | `load.c:368-421` 重建 | `load.c:198/418` | **不标记**（值是 FIXNUM 或 malloc 的 darray） |
| `loading_table` | `load.c:993-1047`（lock/unlock）；master 在 `Init_master_box`（`box.c:1090-1093`）单独 init | 同上 | 值用 `rb_mark_tbl` 标记（thread shield） |
| `ruby_dln_libmap` | `load.c:1411` 写入 handle | `load.c:1797` `dln_symbol` | mark + update |

**快照不是拷贝，是"共享检测"**。Ruby 的数组在被修改前共享同一块缓冲区（`rb_ary_shared_with_p`），所以只要没人动 `$LOAD_PATH`，`snapshot` 与 `load_path` 就还"共享"；一旦用户 `unshift` 就会分离，此时 `get_expanded_load_path` 重建缓存：

```c
/* load.c:119-135（节选） */
if (!rb_ary_shared_with_p(load_path_snapshot, load_path)) {
    /* 用户改过 $LOAD_PATH：整条重建 */
    rb_construct_expanded_load_path(box, EXPAND_ALL, &has_relative, &has_non_cache, &maxlen);
    if (has_relative)      box->load_path_check_cache = rb_dir_getwd_ospath();
    else if (has_non_cache) box->load_path_check_cache = non_cache;  /* Qtrue */
    else                    box->load_path_check_cache = 0;
}
else if ((check_cache = box->load_path_check_cache) == non_cache) {
    /* 只有非 String 元素需要每次展开 */
    rb_construct_expanded_load_path(box, EXPAND_NON_CACHE, ...);
}
```

`$LOADED_FEATURES` 那组还有一个顺序技巧：push 之前先清空 snapshot，避免往"共享缓冲区"里 push 触发整块拷贝（`load.c:700-707`）：

```c
rb_ary_clear(box->loaded_features_snapshot);
rb_ary_push(features, feature);
features_index_add(box, feature, INT2FIX(RARRAY_LEN(features)-1));
reset_loaded_features_snapshot(box);
```

**`expanded_load_path_maxlen` 是不写初值的那一个**。`box_entry_initialize`（`box.c:170-198`）与 `initialize_master_box`（`box.c:930-951`）都没给它赋值，靠的是 `TypedData_Make_Struct` 底层走 `ruby_calloc`（`include/ruby/internal/core/rtypeddata.h:573-576`）而 master 是静态存储——自然为 0。之后只在 `maxlen != 0` 时更新，所以负载变小后它会偏大。好在它只用于 `file.c:8219/8266` 预分配缓冲区，偏大是安全的；读代码时别把它当成"精确值"。

**`loading_table` 是每 box 的 require 锁**：key 是 `ruby_strdup` 的 C 字符串，value 是 `rb_thread_shield_new()`（`load.c:993-1010`），所以同一 box 里循环 require 才会报 "circular require"，不同 box 完全独立。key 由 `free_loading_table_entry`（`box.c:250-255`）用 `xfree` 回收，GC 只标记 value（`rb_mark_tbl`）。master 需要在 `Init_master_box` 单独初始化，因为 `initialize_master_box` 跑的时候还不可能有 box 对象。

**`ruby_dln_libmap`** 把"这个 box 里 `.so` 的路径"映射到 dlopen 句柄，`dln_symbol`（`load.c:1790-1800`）查它拿符号；配合 §1.8.3 的"每 box 一份 `.so` 拷贝"，同一个扩展在每个 box 里是不同句柄、不同静态变量。

### 1.4.6 `gvar_tbl`：只有 user box 用

```c
/* variable.c:1052 */
static inline bool
gvar_use_box_tbl(const rb_box_t *box, const struct rb_global_entry *entry)
{
    return BOX_USER_P(box) &&
        !entry->var->box_dynamic &&
        (!entry->var->box_ready || entry->var->setter != rb_gvar_readonly_setter);
}
```

三个条件里第一个最重要：**只有 user box（含 main）走 per-box 表，root box 与 master 仍写全局表**。所以"box 隔离全局变量"这句话要限定成 `Ruby::Box.new` 出来的 box。

存储就是一个 Ruby `Hash`：key 是 `rb_id2sym(var->id)`，value 是值。读路径是"首次读时快照 + `clone`"（`variable.c:1114-1130`），详见 §1.7。`box_dynamic` 与 readonly setter 是例外：前者是 `$stdout` 这类挂了钩子的变量，后者是不允许赋值的变量。

### 1.4.7 `classext_cow_classes`：box 死前要还的债

类型是 `st_table *`（numtable：类对象 VALUE → 0），只有 master 是 `NULL`（`box.c:951` 注释："classext CoW never happen on the master box"）。写入在 `rb_class_set_box_classext`：

```c
/* class.c:179-196（节选） */
VM_ASSERT(BOX_MUTABLE_P(box));
st_update(RCLASS_CLASSEXT_TBL(obj), (st_data_t)box->box_object, set_box_classext_update, (st_data_t)&args);
rb_gc_writebarrier_remember(obj);
st_insert(box->classext_cow_classes, (st_data_t)obj, 0);
```

三个读者说明它不是缓存而是**归还清单**：

1. `box_entry_free`（`box.c:309-317`）遍历它，把每个 classext 从类对象上摘掉并释放；
2. `rb_class_unlink_classext`（`class.c:88-95`）摘的同时把它从这个集合里删掉，两条路都通向"集合里剩下的 = 还没还的"；
3. `rb_box_entry_mark` 用 `rb_mark_set`（`box.c:244-246`）把这个集合里的**类对象**标记起来——注意标记的是 key（类），不是 box 自己。

`free_classext_for_box` 里那段 `T_NONE` 特判（`box.c:288-292`）是这套"双向引用"必须手工维护的证据：`RUBY_FREE_AT_EXIT` 可能让类先于 box 被释放（释放类时已经把它在这个 box 里的 classext 还掉了），所以遍历时可能遇到空壳，只能跳过。另一个小瑕疵：`box_entry_memsize`（`box.c:322-333`）只算了结构体本身与两张 st_table，没算 `classext_cow_classes`。

### 1.4.8 三个 bool：四种 box 的编码

| box | `is_root` | `is_user` | `is_optional` | 判定宏 | 来源 |
|---|---|---|---|---|---|
| master | false | false | false | `BOX_MASTER_P` | 静态零初始化，没有 `is_master` 字段 |
| root | true | false | false | `BOX_ROOT_P` | `box_value_initialize(true, false, false)` |
| main | false | true | false | `BOX_MAIN_P` | `box_value_initialize(false, true, false)` |
| optional | false | true | true | `BOX_OPTIONAL_P` | `box_entry_initialize` 里预设（`box.c:195-196`） |

master 用"两个都 false"表示，宏也照此写（`internal/box.h:56-61`）：

```c
#define BOX_MASTER_P(box)   (box && !box->is_root && !box->is_user)
#define BOX_MUTABLE_P(box)  (box && (box->is_root || box->is_user))
#define BOX_MAIN_P(box)     (box && box->is_user && !box->is_optional)
```

`is_user` 是"要不要按 box 隔离"的总开关，至少六处在用它：

1. 全局变量表（`variable.c:1052`）；
2. 原生扩展复制（`load.c:1254-1258`，只有 `BOX_USER_P` 才拷 `.so`）；
3. `gccct` 的 key（`vm_eval.c:468-476`，非 user box 的 `box_value = 0`）；
4. 栈帧/环境里标记 `box->box_object`（`vm.c:4003-4007`、`imemo.c:481-487`）；
5. 只有 master 里创建的类才 boxable（`class.c:639-643`）；
6. 类反向保活 box（`gc.c:3858-3870`，`BOX_USER_P(RCLASS_PRIME_BOX(obj))`）。

`BOX_MUTABLE_P`（root 或 user）只出现在断言里：不允许在 master 上挂非 prime 的 classext（`internal/class.h:309`、`class.c:186`）。换句话说 master 只能被读、被复制，不能成为"当前执行 box"去改写类定义——这与"master 不运行代码"的语义一致。

### 1.4.9 生命周期：谁保活、谁悬空

`rb_box_t` 有两种 data type（`box.c:335-352`）：

```c
static const rb_data_type_t rb_box_data_type = {
    "Ruby::Box::Entry",
    { rb_box_entry_mark, box_entry_free, box_entry_memsize, rb_box_gc_update_references },
    0, 0, RUBY_TYPED_FREE_IMMEDIATELY // TODO: enable RUBY_TYPED_WB_PROTECTED ...
};
static const rb_data_type_t rb_master_box_data_type = {
    "Ruby::Box::Master",
    { rb_box_entry_mark, free_box_st_tables, box_entry_memsize, rb_box_gc_update_references },
    &rb_box_data_type, 0, RUBY_TYPED_THREAD_SAFE_FREE
};
```

master 那份是 `TypedData_Wrap_Struct` 包静态内存，所以 dfree 只清 st_table、不 `free` 结构体本身，并额外要求线程安全。两条 TODO 都写着同一件事：**这些字段的写入还没配写屏障**（`RUBY_TYPED_WB_PROTECTED` 未开）。所以看到 `box->expanded_load_path = ary`（`load.c:107`）这种裸赋值不要以为是漏了 `RB_OBJ_WRITE`——它是已知待办。

GC 处理清单：

| 操作 | 覆盖范围 | 备注 |
|---|---|---|
| `rb_box_entry_mark`（`box.c:224-247`） | 12 个 VALUE + `loading_table`（`rb_mark_tbl`）+ `classext_cow_classes`（`rb_mark_set`） | `box_object`/`top_self` 有存在性判断 |
| `rb_box_gc_update_references`（`box.c:200-221`） | 同样那 12 个 VALUE | 压缩整理（compaction）时改指针 |
| 不标记 | `loaded_features_index`（值是 FIXNUM 或 malloc 的 darray）、`box_id`、`maxlen`、三个 bool | 所以 index 的 value 里绝对不能放 VALUE |
| `box_entry_free`（`box.c:309-317`） | 先归还 classext，再 free 两张 st_table，最后 `SIZED_FREE(box)` | 顺序不能反：`free_classext_for_box` 还要读 box |

引用方向（实线是 GC 看得见的引用，虚线是裸指针）：

```
Ruby::Box 对象 ──ivar "__box_entry__"──> Ruby::Box::Entry ──mark/dfree──> rb_box_t
      ▲                                                                      │
      └────────────── box->box_object ◀───────────────────────────────────────┘

rb_classext_t.box            - - - - > rb_box_t     (裸指针，GC 不追踪)
rb_method_definition_t.box   - - - - > rb_box_t     (裸指针，GC 不追踪)
栈帧/环境 specval ──GC_GUARDED_PTR──> rb_box_t     (只顺带标 box_object)
该 box 里创建的类 ──RCLASS_PRIME_BOX──> box_object  (gc.c:3860/3869)
```

由此可以列出一张"谁保活"的表（都实测过）：

| 持有者 | 能否保活 box | 依据 |
|---|---|---|
| Ruby 代码里引用 Box 对象 | 能 | Entry 是它的 ivar |
| 该 box 里创建、仍可达的类/模块 | 能 | `gc.c:3858-3870`；实测把 `box::Foo` 留着，box 不被回收 |
| 该 box 里创建、仍可达的 proc / block / 活着的栈帧 | 能 | `vm.c:4003-4007`、`imemo.c:481-487`；实测 `proc` 存活时 box 存活 |
| `Method` 对象、`def->box`、COW 出来的 classext | **不能** | 全是裸指针，COW 表的 key 也没被 GC 标记 |

最后一行是真实可复现的悬空读取（要加 `--disable-gems`，否则 gem prelude 会在 box 里定义模块，把 box 保活）：

```ruby
box = Ruby::Box.new
box.eval('class String; def bpk3 = 42; end')
m = box.eval('"abc".method(:bpk3)')
p m.call        # 42
box = nil
4.times { GC.start }
p m.call        # 42     —— me/def 被 Method 对象直接 mark，还能跑
p m.box         # 要么是垃圾数字，要么直接崩
```

```
/home/sky/src/ruby/ruby(RBASIC_CLASS+0x0) [..] vm_eval.c:473
/home/sky/src/ruby/ruby(gccct_method_search) [..] vm_eval.c:465
[BUG] Segmentation fault    # exit 139
```

`Method#box`（`proc.c:2862-2875`）就是 `data->me->def->box->box_object`，没有任何校验：它从已释放的 `rb_box_t` 里读出假 VALUE，`p` 再拿这个假对象去查方法，就崩在 `gccct` 的 `RBASIC_CLASS(recv)`（`vm_eval.c:473`）。这就是实验特性的边界：**box 的生命周期由 Ruby 侧的引用决定，C 侧的裸指针假定它一直活着**。

相比之下，完全没被引用的普通 box 是能被回收的（`--disable-gems` 下实测 100 个 `Ruby::Box.new` 全部回收）；但 gem prelude 生效时它们不会被回收（同法实测 100 个全留着），说明这条回收路径本身也还没被完整验证。

崩溃报告走另一条路：`rb_current_box_in_crash_report`（`box.c:144-150`）在 `ruby_box_crashed` 为真时返回 NULL，避免在崩溃处理器里再碰 box 结构。

### 1.4.10 启动顺序：master 是原型

把 `inits.c` 和 `box.c` 的回退逻辑拼起来，会得到一个不直观但很重要的事实：

1. `inits.c:29` 的 `CALL(top_self)` 早于 `:56` 的 `CALL(Box)`，所以 `Init_top_self`（`vm.c:5171-5178`）执行时 `root_box` 还是 NULL，`rb_root_box()` 回退到 master（`box.c:98-103`），于是那两行看着像"给 root 设 top_self"的代码其实设的是 **master 的**，`vm->root_box` 也暂时指向 master。
2. `rb_current_box` / `rb_loading_box` 有同样的回退（`box.c:113-141`）：root 还没建好时，启动期跑的代码（`ruby_init_loadpath`、gem prelude、内建库）都算在 master 上。在 `rb_initialize_mandatory_boxes` 下断点实测：master 的 `load_path` 已有 8 条、`expanded_load_path_maxlen == 52`，而 root/main 还没出生。
3. 因此 master 成了"原型/快照源"：`box_entry_initialize` 用 `rb_ary_dup(master->load_path)`、`rb_ary_dup(master->loaded_features)`、`rb_hash_dup(master->loaded_features_realpaths)` 起步（`box.c:181-189`）。实测 `Ruby::Box.master.load_path == Ruby::Box.root.load_path == Ruby::Box.new.load_path`，三者的 `$LOADED_FEATURES` 都是启动期那 11 条。
4. 之后 root/main 才在 `rb_initialize_mandatory_boxes`（`box.c:1016-1040`）里创建，gem 相关的模块在 root/main 里注册（`ruby.c:1853-1870`）；每个新的 user box 又会在自己里面把 gem prelude 跑一遍（`box.c:437-443`），所以这种构建下每 `Ruby::Box.new` 都会再打印一次 "`RubyGems' were not loaded."。

这解释了为什么 `load_path` 这些字段在 master 上也有值：不是给 master 用的，是给"复制给新 box"用的。也解释了 §1.4.4 里 master 的 `top_self` 为什么必须存在——`rb_vm_top_self()` 断言它非空，而启动期当前 box 就是 master。

## 1.5 类与模块：给 `rb_classext_t` 加一层指针

### 1.5.1 类对象与类定义早就是分开的

CRuby 从 3.x 起就把"类对象"和"类定义"拆开了：`struct RClass` 只有对象头与 `object_id`，真正的定义（超类、方法表、常量表、子类、ivar 布局……）放在 `rb_classext_t` 里：

```c
/* internal/class.h:40（struct rb_classext_struct 的第一个字段） */
struct rb_classext_struct {
    const rb_box_t *box;
    VALUE super;
    VALUE fields_obj;
    struct rb_id_table *m_tbl;
    struct rb_id_table *const_tbl;
    ...
};
```

`box` 这个字段就是全部隔离机制的支点：**每个 classext 都属于某个 box**。

而类对象这边，box 需要时挂一张哈希表：

```c
/* internal/class.h:110 */
struct RClass_boxable {
    struct RClass_and_rb_classext_t base;   /* 普通 RClass + 它的 prime classext */
    st_table *box_classext_tbl;             /* box_object -> rb_classext_t * */
};
```

类对象带 `RCLASS_BOXABLE` 标志（`internal/class.h:276`）时才用这个更大的结构；不带标志的类只有一份 prime classext，永远不需要隔离。

### 1.5.2 谁需要 boxable：`class_alloc0`

```c
/* class.c:578（节选） */
static VALUE
class_alloc0(enum ruby_value_type type, VALUE klass, bool boxable)
{
    const rb_box_t *box = rb_current_box();
    ...
    if (boxable) {
        boxable_klass = /* sizeof(struct RClass_boxable) */;
    }
    ...
    RCLASS_PRIME_BOX((VALUE)obj) = box;
    RCLASS_SET_PRIME_CLASSEXT_WRITABLE((VALUE)obj, !boxable || BOX_USER_P(box));
```

```c
/* class.c:639 */
static VALUE
class_alloc(enum ruby_value_type type, VALUE klass)
{
    bool boxable = rb_box_available() && BOX_MASTER_P(rb_current_box());
    return class_alloc0(type, klass, boxable);
}
```

判定规则只有一条：**在 master box 里创建的类才 boxable**。这对应两种类：

| 类的来源 | boxable? | prime classext | 含义 |
|---|---|---|---|
| 内建类（`String`、`Object`…，在 master 里建） | 是 | 默认可读，第一次被别人改写后不再可写 | 所有 box 共享同一份"原始定义"，谁改谁 COW |
| 在 box 里 `class Foo` 新建的类 | 否 | 直接可写 | 它本来就只存在于这个 box，不需要复制 |

`class.c:630` 那句 `!boxable || BOX_USER_P(box)` 的意思是：不可 boxable 的类（box 内新建）直接给可写的 prime；可 boxable 的类只有在 user box 里创建时才直接可写（实际不会发生，因为 user box 里创建的类不会 boxable）。

### 1.5.3 读路径：能读 prime 就别问 box

所有对类定义的访问都走两个内联函数，名字很像但语义不同：

```c
/* internal/class.h:393（读） */
RCLASS_EXT_READABLE(VALUE obj) {
    if (RCLASS_PRIME_CLASSEXT_READABLE_P(obj)) {
        return RCLASS_EXT_PRIME(obj);      /* 快路径：没有任何 box 改过它 */
    }
    box = rb_current_box();                 /* 延迟到这一步才查 box */
    if (BOX_MASTER_P(box)) {
        return RCLASS_EXT_PRIME(obj);
    }
    return RCLASS_EXT_READABLE_LOOKUP(obj, box);
}
```

```c
/* internal/class.h:360 */
RCLASS_EXT_TABLE_LOOKUP_INTERNAL(VALUE obj, const rb_box_t *box) {
    st_data_t classext_ptr;
    st_table *classext_tbl = RCLASS_CLASSEXT_TBL(obj);
    if (classext_tbl) {
        if (rb_st_lookup(classext_tbl, (st_data_t)box->box_object, &classext_ptr)) {
            return (rb_classext_t *)classext_ptr;
        }
    }
    return NULL;
}
```

而 `RCLASS_M_TBL(c)` / `RCLASS_CONST_TBL(c)` 这些到处都在用的宏，第一跳就是 `RCLASS_EXT_READABLE(c)`（`internal/class.h:203-208`）。于是"`String` 在 box 里有哪些方法"这件事，在**一次哈希查找**里就分流了。

慢路径只在"这个类被某个 box 改过"之后才启用；没被改过的类（绝大多数）仍然是一条 `if` 加一次指针解引用——这是这套设计能落地的前提。

### 1.5.4 写路径：COW，复制该复制的

```c
/* internal/class.h:408 */
RCLASS_EXT_WRITABLE_LOOKUP(VALUE obj, const rb_box_t *box) {
    ext = RCLASS_EXT_TABLE_LOOKUP_INTERNAL(obj, box);
    if (ext) return ext;

    RB_VM_LOCKING() {
        ext = RCLASS_EXT_TABLE_LOOKUP_INTERNAL(obj, box);   /* 双检，防并发 */
        if (!ext) {
            ext = rb_class_duplicate_classext(RCLASS_EXT_PRIME(obj), obj, box, &first_set);
            if (first_set) {
                RCLASS_SET_PRIME_CLASSEXT_WRITABLE(obj, false);  /* 从此 prime 只读 */
            }
        }
    }
    return ext;
}
```

`rb_class_duplicate_classext`（`class.c:329`）是这套机制的心脏。它复制什么、不复制什么，决定了隔离的边界：

| 成员 | 复制？ | 原因 |
|---|---|---|
| `super` | 复制引用 | 超类链不因 box 改变（`Superclasses can't be changed after initialization`） |
| `m_tbl` | 复制成新表 | 方法定义要按 box 分开 |
| `const_tbl` | 复制成新表（`shared` 时共享） | 常量要按 box 分开 |
| `fields_obj` | 克隆 | 类实例变量按 box 分开 |
| `cvc_tbl` | 复制 | 类变量按 box 分开 |
| `cc_tbl` | **置空** | 调用缓存必须每个 box 一份 |
| `callable_m_tbl` | **置空** | `super` 链的解析结果按 box 懒生成 |
| `subclasses` / `allocator` / `attached_object` / `includer` | 不复制 | 与 box 无关，永远看 prime |

源文件里的注释把这个取舍写得很清楚：

```c
/* class.c:329（节选，注释） */
    /*
     * cc_tbl is for method inline cache, and method calls from different boxes never occur on
     * the same code, so the copied classext should have a different cc_tbl from the prime one.
     * RCLASSEXT_CC_TBL(copy) = NULL
     */
```

复制出来的 classext 用 `RCLASS_SET_BOX_CLASSEXT`（`internal/class.h:305`）挂进哈希表，同时把类记进 `box->classext_cow_classes`（`class.c:195`）：

```c
/* class.c:188（节选） */
    st_update(RCLASS_CLASSEXT_TBL(obj), (st_data_t)box->box_object,
              set_box_classext_update, (st_data_t)&args);
    rb_gc_writebarrier_remember(obj);
    st_insert(box->classext_cow_classes, (st_data_t)obj, 0);
```

`first_set` 还有第二层含义：**一个类被任意 box 改过之后，prime 就不能再被当作可写**，所有写操作都必须走 box 分流。这一步在 `RCLASS_SET_PRIME_CLASSEXT_WRITABLE(obj, false)` 里完成，同时也让 `RCLASS_PRIME_CLASSEXT_READABLE_P` 变假——于是读路径也进入慢车道。这也解释了为什么 `doc/language/box.md:321` 把"COW 触发太多"列为待优化项。

### 1.5.5 `box::FOO` 的秘密：Box 对象与 Object 共用一张常量表

box 对象是个 `Module`（`box.c:1298` 用 `rb_define_class_under(mRuby, "Box", rb_cModule)`），但它没有自己的常量表——创建时被指向了"box 内 `Object` 的常量表"：

```c
/* box.c:428（box_initialize 节选） */
    RCLASS_SET_PRIME_CLASSEXT_WRITABLE(box_value, true);
    object_classext = RCLASS_EXT_WRITABLE_IN_BOX(rb_cObject, box);
    RCLASS_SET_CONST_TBL(box_value, RCLASSEXT_CONST_TBL(object_classext), true);
```

`RCLASS_EXT_WRITABLE_IN_BOX(rb_cObject, box)` 会为这个 box 复制一份 `Object` 的 classext（如果还没有），然后把 Box 对象的常量表直接指过去。因此：

- box 内写入的顶层常量，写进的是"box 内 `Object`"的常量表；
- `box::FOO` 查的就是同一张表，所以看得到；
- main box 的 `Object` 常量表是另一份，所以 `FOO` 在外面 `NameError`。

同一段代码也解释了为什么 `box::String` 是合法的：`box::String` 走的是 box 内 `Object` 的常量表，而 `String` 是内建常量，在这张表里指向同一个 `String` 类对象（`doc/language/box.md:171`）。

## 1.6 方法：box 是"代码的属性"，不是"线程的属性"

### 1.6.1 每个方法定义记住自己在哪个 box 出生

```c
/* method.h:209（rb_method_definition_t 的最后一个字段） */
    const rb_box_t *box;
```

```c
/* vm_method.c:1228（rb_method_definition_create） */
    def->box = rb_current_box();
```

只要方法定义时在哪个 box，这个 `def->box` 就固定下来。之后无论谁调用它，方法体都按这个 box 解析。

> 代码考古：`internal/box.h:63-66` 还留着 `BOX_METHOD_DEFINITION(mdef) (mdef ? mdef->ns : NULL)` 这样的宏，引用的 `ns` 字段在当前 `method.h` 里已经改名为 `box`，而且这三个宏没有任何使用者。它们是从 "namespace" 改名为 "box" 时的遗留，读代码时别被误导。

### 1.6.2 当前 box：一次帧遍历

`Ruby::Box.current` 最终落到 `rb_vm_current_box`（`vm.c:3466`），核心是 `current_box_on_cfp`（`vm.c:3423`）：

```c
/* vm.c:3423（节选） */
static const rb_box_t *
current_box_on_cfp(const rb_execution_context_t *ec, const rb_control_frame_t *cfp)
{
    const VALUE *lep = VM_EP_RUBY_LEP(ec, cfp);
    if (VM_ENV_FRAME_TYPE_P(lep, VM_FRAME_MAGIC_METHOD) ||
        VM_ENV_FRAME_TYPE_P(lep, VM_FRAME_MAGIC_CFUNC)) {
        cme = check_method_entry(lep[VM_ENV_DATA_INDEX_ME_CREF], TRUE);
        /* ... builtin 方法的 caller_user_box 特例 ... */
        return cme->def->box;                 /* 方法帧：看方法在哪定义 */
    }
    else if (VM_ENV_FRAME_TYPE_P(lep, VM_FRAME_MAGIC_TOP) ||
             VM_ENV_FRAME_TYPE_P(lep, VM_FRAME_MAGIC_CLASS)) {
        return VM_ENV_BOX(lep);               /* TOP/CLASS 帧：box 存在栈上 */
    }
    ...
}
```

TOP/CLASS 帧的 box 从栈帧环境里读（`vm_core.h:1712`）：

```c
/* vm_core.h:1712 */
static inline const rb_box_t *
VM_ENV_BOX(const VALUE *ep)
{
    VM_ASSERT(VM_ENV_BOXED_P(ep));
    VM_ASSERT(VM_ENV_LOCAL_P(ep));
    return (const rb_box_t *)GC_GUARDED_PTR_REF(ep[VM_ENV_DATA_INDEX_SPECVAL]);
}
```

于是"在某个 box 里执行代码"就是**把 box 写进要压入的帧**。`Box#eval` 走这条路：

```c
/* box.c:980 */
static VALUE
rb_box_eval(VALUE box_value, VALUE str)
{
    iseq = rb_iseq_compile_iseq(str, rb_str_new_cstr("eval"));
    box = (const rb_box_t *)rb_get_box_t(box_value);
    return rb_iseq_eval(iseq, box);            /* vm.c:3300 */
}
```

`rb_iseq_eval(iseq, box)` → `vm_set_top_stack(ec, iseq, box)`（`vm.c:943`），把 `box` 作为 `GC_GUARDED_PTR(box)` 放进新 TOP 帧的 specval。C 代码需要"在指定 box 里跑一段回调"时用 `rb_vm_call_cfunc_in_box`（`vm.c:3371`），做法完全相同——压一个带 box 的 TOP 帧，执行，弹栈。

### 1.6.3 为什么 box 不是线程属性：proc 实验

```ruby
X = 1
box = Ruby::Box.new
box.eval('X = 2')
p_main = proc { X }
p_box  = box.eval('proc { X }')

box.eval('->(pr){ pr.call }').call(p_main)   # => 1
p_box.call                                   # => 2
```

```
proc(main) called in box  => 1
proc(box)  called in main => 2
```

如果 box 是线程/执行上下文的属性，`p_main` 在 box 里执行应该读到 2。实际读到 1，因为 proc 的方法帧携带的是它**定义时**的 `def->box`（`proc.c:2870` 也是用 `data->me->def->box` 取 box）。反过来，box 里定义的 proc 在 main 里调用仍是 2。

同时这也意味着：**main box 里定义的顶层方法是 main 的 `Object` 的私有实例方法，box 里看不见**：

```ruby
def main_peek = X
box.eval('defined?(main_peek)')   # => nil
```

这是强隔离的必然结果，也是 `doc/language/box.md:258` 明确写的"top level methods in boxes are not accessible from outside"。

### 1.6.4 缓存：每个 box 一份，失效要扫全部

方法调用会用两类缓存：

1. **inline call cache（CC）**：存在 `rb_classext_t.cc_tbl` 里。因为 classext 按 box 复制、`cc_tbl` 复制时被置空，所以不同 box 天然不共享缓存。
2. **全局 cc 缓存（gccct）**：`rb_funcall()` 这类没有调用点的 C 调用走它，key 里必须带 box：

```c
/* vm_eval.c:406 */
static VALUE
gccct_hash(VALUE klass, VALUE box_value, ID mid)
{
    return ((klass ^ box_value) >> 3) ^ (VALUE)mid;
}
```

`doc/language/box.md:313` 直说："`rb_funcall()` calls have a performance penalty when Ruby Box is enabled"。

方法被重新定义时，缓存失效要覆盖所有 box。`clear_method_cache_by_id_in_class`（`vm_method.c:462`）不再只清当前类，而是用 `rb_class_classext_foreach`（`class.c:450`）遍历这个类的**所有 classext**（prime + 每个 box 的副本），逐个失效其中的 `cme`：

```c
/* vm_method.c:446（节选） */
    struct invalidate_callable_method_entry_foreach_arg arg = { ... };
    rb_class_classext_foreach(klass, invalidate_callable_method_entry_in_every_m_table_i, (void *)&arg);
```

代码注释里还专门处理了一个 corner case：在某个 box 里 `ensure_origin` 生成的 per-box origin ICLASS，它的 `m_tbl` 是当时的拷贝，当前执行 box 可能通过 `RCLASS_ORIGIN(owner)` 看不到它，所以要遍历所有 classext 的 `origin_` 字段把它找出来（`vm_method.c:523` 起）。这类细节说明"多份类定义"不是加个 hashtable 就完事的。

## 1.7 全局变量：per-box 哈希表 + 快照语义

全局变量不在 classext 里，它们有独立的全局表。box 存在时，读写都先经过一个判定：

```c
/* variable.c:1052 */
static inline bool
gvar_use_box_tbl(const rb_box_t *box, const struct rb_global_entry *entry)
{
    return BOX_USER_P(box) &&
        !entry->var->box_dynamic &&
        (!entry->var->box_ready || entry->var->setter != rb_gvar_readonly_setter);
}
```

成立时，值存进 `box->gvar_tbl`（一个 `Hash`），key 是变量名符号：

```c
/* variable.c:1060（rb_gvar_set 节选） */
    if (!isolation_error && gvar_use_box_tbl(box, entry)) {
        use_box_tbl = true;
        rb_hash_aset(box->gvar_tbl, rb_id2sym(entry->var->id), val);
        retval = val;
    }
```

读路径更有意思（`variable.c:1096`）：第一次读某个全局变量时，把**当前值拷贝一份**存进 box 表，之后这个 box 就用自己的副本：

```c
/* variable.c:1116（节选） */
    if (RTEST(rb_hash_has_key(gvars, key))) {
        retval = rb_hash_aref(gvars, key);
    }
    else {
        bool cache = var->getter != rb_gvar_undef_getter;
        retval = (*var->getter)(entry->id, var->data);
        if (rb_obj_respond_to(retval, rb_intern("clone"), 1)) {
            retval = rb_funcall(retval, rb_intern("clone"), 0);
        }
        if (cache) rb_hash_aset(gvars, key, retval);
    }
```

为什么要 `clone()`？因为 `$stdout` 这类变量指向可变对象，直接共享会让 box 里的修改影响全局；而快照语义让 box 一开始看到的是"进入时的值"，之后各自演进。`$LOAD_PATH` / `$LOADED_FEATURES` 这两个特殊变量不走这条路，它们由 box 结构体里的专用字段承载（`internal/box.h:24-35`）。

## 1.8 `require` / `load` / 原生扩展

### 1.8.1 每个 box 自己的已加载集合

```c
/* internal/box.h:24-35（节选） */
    VALUE load_path;
    VALUE load_path_snapshot;
    VALUE expanded_load_path;
    VALUE loaded_features;
    VALUE loaded_features_snapshot;
    VALue loaded_features_realpaths;
    struct st_table *loaded_features_index;
    struct st_table *loading_table;
```

`rb_feature_provided`（`load.c:684`）直接拿 `rb_current_box()` 查；`rb_provide`（`load.c:717`）把 feature 写进当前 box 的 `loaded_features`。所以同一个文件在两个 box 里可以各 require 一次，`$LOADED_FEATURES` 也各自独立——前面的实验里 `box.loaded_features count=1` 而 main 为 0，第二次 `box.require_relative` 返回 `false`。

### 1.8.2 "加载进哪个 box"由 loading box 决定

`box.require(...)` 先给当前帧打一个标记：

```c
/* box.c:914 */
static VALUE
rb_box_require(VALUE box, VALUE fname)
{
    rb_vm_frame_flag_set_box_require(GET_EC());   /* VM_FRAME_FLAG_BOX_REQUIRE，vm.c:3394 */
    return rb_require_string(fname);
}
```

`require` 内部需要知道"把新文件加载进哪个 box"，这时用的不是"当前 box"而是 **loading box**（`vm.c:3486`）：

```c
/* vm.c:3486（节选） */
const rb_box_t *
rb_vm_loading_box(const rb_execution_context_t *ec)
{
    ...
    while (RUBY_VM_VALID_CONTROL_FRAME_P(cfp, end_cfp)) {
        if (VM_ENV_FLAGS(cfp->ep, VM_FRAME_FLAG_BOX_REQUIRE)) {
            if (RTEST(cfp->self) && BOX_OBJ_P(cfp->self)) {
                /* Box#require / #require_relative / #load：用接收者 box */
            }
            ...
        }
    }
}
```

`doc/language/box.md:301` 把这两个概念分开命名：current box 是"正在执行的代码属于哪个 box"，loading box 是"新文件要加载进哪个 box"。这也是 `$LOAD_PATH` 的归属由 loading box 决定的原因（`doc/language/box.md:343` 把这列为潜在坑）。

### 1.8.3 原生扩展：每个 box 一份 `.so`

C 扩展有静态变量，无法像 Ruby 代码那样"按 box 复制定义"。jemalloc 式的做法（见第 2 章）是复制文件：把 `.so` 复制进 `_ruby_box_*` 临时目录，各 box `dlopen` 各自的副本，静态状态自然分开：

```c
/* box.c:877（节选） */
VALUE
rb_box_local_extension(VALUE box_value, VALUE path, VALUE *cleanup)
{
    ...
    /* copy <path> to <tmp>/_ruby_box_<pid>_<seq>/<basename> and dlopen it */
```

这段逻辑与 `load.c:1394` 的 `run_static_ext_init` 配合：`Box#require` 加载 `.so` 时走"复制 + 在指定 box 里初始化"的路径，而不是普通的 `dlopen`。

## 1.9 什么没有被隔离

| 东西 | 是否隔离 | 说明 |
|---|---|---|
| 对象本身（堆） | 否 | 所有 box 共用一个 GC 堆，跨 box 传对象是允许的 |
| 对象的方法查找 | 取决于**调用点** | 对象没有"所属 box"，方法按调用点的 box 解析；`box::Foo` 只是"box 内 Object 里的 Foo 常量" |
| 全局的 C 级状态 | 否 | 扩展的静态变量靠"每 box 一份 .so"绕开，进程级状态仍共享 |
| 内建方法的行为 | 部分 | 内建方法在 root box 运行，box 里的 monkey patch 改不到它们（`doc/language/box.md:333`，是 breaking change） |
| `TOPLEVEL_BINDING` | 否 | `doc/language/box.md:12` 列为 TODO |

最后一条值得展开：`Hash#map` 在 root box 里执行，它内部调 `Hash#each` 也在 root box，所以你在 box 里重写 `Hash#each` **不会**影响 `Hash#map`。要改就得连 `Hash#map` 一起改。这是与"全局 monkey patch"最不一样的地方，也是 box 的卖点（内置方法终于安全了）。

## 1.10 代价清单

| 代价 | 触发条件 | 量级/影响 |
|---|---|---|
| classext 复制 | 第一次在某个 box 里改某个内建类 | 一次 `ZALLOC` + 复制 m_tbl/const_tbl/cvc_tbl/fields |
| 读路径变慢 | 该类被任一 box 改过之后 | 每次读要 `rb_current_box()` + `st_lookup` |
| CC 表失效 | 上述 COW | 新 classext 的 `cc_tbl` 为空，需要重新预热 |
| `rb_funcall` 变慢 | 启用 box 后 | gccct 的 key 含 box，命中率下降（`doc/language/box.md:308`） |
| 缓存失效成本 | 方法/常量重新定义 | 要遍历 prime + 所有 box 的 classext |
| COW 触发过多 | `cc_tbl`/`callable_m_tbl`/`cvc_tbl` 都在 classext 里，调用方法本身就会改它们 | `doc/language/box.md:351` 的已知问题 |
| 实验性 | `RUBY_BOX=1` | 启动即打 warning；`Ruby::Box` 行为可能变 |

一条容易被忽略的代价：`cc_tbl`、`callable_m_tbl`、`cvc_tbl` 本质是"缓存"，但它们住在 classext 里，所以**一次普通的方法调用**就可能让 classext 被复制（因为要写缓存表）。源码注释（`doc/language/box.md:351`）把这个列为设计待改进点：理想情况是把这三张表挪出 classext，只复制真正被改动的定义。

## 1.11 动手验证

### 环境

```bash
cd ~/src/ruby && make -j"$(nproc)"      # 已经构建过，二进制就是 ./ruby
./ruby -v
# ruby 4.1.0dev (2026-11-02T08:40:53Z master e83592ba14) +PRISM [x86_64-linux]
```

### 实验一：常量 / 全局变量 / 类 / 内建类

```bash
cat > /tmp/box_demo1.rb <<'EOF'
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

puts "main  X=#{X}  ::X=#{::X}  $g=#{$g}  Foo#who=#{Foo.new.who}"
puts "box   X=#{box::X}  $g(box)=#{box.eval('$g')}  Foo#who=#{box::Foo.new.who}   peek=#{box::Foo.new.peek.inspect}"

box.eval('class String; def shout = upcase + "!"; end')
puts "String#shout? main=#{String.instance_methods.include?(:shout)} box=#{box.eval('String.instance_methods.include?(:shout)')}"
puts "main upcase=#{"hi".upcase}  box shout=#{box.eval('"hi".shout')}"
EOF
RUBY_BOX=1 ./ruby -W:no-experimental /tmp/box_demo1.rb
```

真实输出：

```
main  X=1  ::X=1  $g=main  Foo#who=main Foo
box   X=2  $g(box)=box  Foo#who=box Foo   peek=[2, "box", 2]
String#shout? main=false box=true
main upcase=HI  box shout=HI!
```

### 实验二：box 的类型与 `current`

```bash
RUBY_BOX=1 ./ruby -W:no-experimental -e '
puts "current=#{Ruby::Box.current.inspect} main?=#{Ruby::Box.current.main?}"
box = Ruby::Box.new
puts "new=#{box.inspect} class=#{box.class} is_module=#{box.is_a?(Module)}"
puts "inside current=#{box.eval("Ruby::Box.current.inspect")}"
'
```

```
current=#<Ruby::Box:3,user,main> main?=true
new=#<Ruby::Box:4,user,optional> class=Ruby::Box is_module=true
inside current=#<Ruby::Box:4,user,optional>
```

`box_id` 的递增（`box.c:154`）与 `inspect` 的格式（`box.c:1046`）就是这些输出的来源。

### 实验三：box 是代码属性

```bash
RUBY_BOX=1 ./ruby -W:no-experimental -e '
X = 1; def main_peek = X
box = Ruby::Box.new; box.eval("X = 2")
p_main = proc { X }
p_box  = box.eval("proc { X }")
puts "in box: main_peek defined? #{box.eval("defined?(main_peek)").inspect}"
puts "proc(main) called in box = #{box.eval("->(pr){ pr.call }").call(p_main)}"
puts "proc(box)  called in main = #{p_box.call}"
'
```

```
in box: main_peek defined? nil
proc(main) called in box = 1
proc(box)  called in main = 2
```

### 实验四：`require` 状态

```bash
mkdir -p /tmp/boxreq/lib && cd /tmp/boxreq
printf 'INNER = "inner-loaded"\n$inner_global = "inner"\n' > lib/inner.rb
printf 'OUTER = "outer-loaded"\nrequire_relative "inner"\n' > lib/outer.rb
RUBY_BOX=1 ~/src/ruby/ruby -W:no-experimental -e '
box = Ruby::Box.new
box.require_relative "lib/outer"
puts "box::OUTER=#{box::OUTER} box::INNER=#{box::INNER}"
puts "main sees OUTER? #{Object.const_defined?(:OUTER, false)}"
puts "loaded count box=#{box.eval("$LOADED_FEATURES.grep(/outer/).size")} main=#{$LOADED_FEATURES.grep(/outer/).size}"
puts "second require => #{box.require_relative("lib/outer")}"
'
```

```
box::OUTER=outer-loaded box::INNER=inner-loaded
main sees OUTER? false
loaded count box=1 main=0
second require => false
```

### 实验五：`rb_box_t` 的布局与身份

先用 `gdb` 直接读结构体布局（不需要 `RUBY_DEBUG` 构建，二进制带类型信息即可）：

```bash
cd ~/src/ruby
gdb -batch -q -ex 'file ./ruby' -ex 'ptype /o rb_box_t' 2>/dev/null \
  | sed -n '/struct rb_box_struct/,/total size/p'
```

```
type = struct rb_box_struct {
/*      0      |       8 */    VALUE box_object;
/*      8      |       8 */    long box_id;
/*     16      |       8 */    VALUE top_self;
/*     24      |       8 */    VALUE load_path;
...
/*    128      |       8 */    struct st_table *classext_cow_classes;
/*    136      |       1 */    bool is_root;
/*    137      |       1 */    bool is_user;
/*    138      |       1 */    bool is_optional;
/* XXX  5-byte padding   */

                               /* total size (bytes):  144 */
```

再从 Ruby 侧看身份与 flags（`--disable-gems` 只是为了让输出干净）：

```bash
RUBY_BOX=1 ./ruby -W:no-experimental --disable-gems -e '
p Ruby::Box.master, Ruby::Box.root, Ruby::Box.main, Ruby::Box.new
b = Ruby::Box.new
p [b.master?, b.root?, b.main?, b.instance_variables]
p [Ruby::Box.main.main?, Ruby::Box.root.main?]
'
```

```
#<Ruby::Box:1,master>
#<Ruby::Box:2,root>
#<Ruby::Box:3,user,main>
#<Ruby::Box:4,user,optional>
[false, false, false, []]
[true, false]
```

`box_id` 的递增、`is_*` 三个 bool 的组合、以及"Entry 实例变量不可见"（`instance_variables` 为空）都在这六行输出里。

### 实验六：master 是原型 + box 的生命周期

第一段验证"新 box 从 master 拷贝起步"：

```bash
RUBY_BOX=1 ./ruby -W:no-experimental --disable-gems -e '
m, r, b = Ruby::Box.master.load_path, Ruby::Box.root.load_path, Ruby::Box.new.load_path
p [m.size, m == r, m == b, m.equal?(r)]
p [Ruby::Box.main.eval("$LOADED_FEATURES.size"), $LOADED_FEATURES.size]
'
```

```
[8, true, true, false]
[11, 11]
```

内容相同但不是同一个数组（`equal? == false`）——正是 `box.c:181-189` 那几行 `rb_ary_dup` / `rb_hash_dup` 的效果。

第二段验证保活规则：

```bash
cat > /tmp/box_lifetime.rb <<'EOF'
# A: 在 box 里创建的类会保活 box
box = Ruby::Box.new
k = box.eval('class OnlyHere; end; OnlyHere')
wm = ObjectSpace::WeakMap.new
wm[:box] = box
box = nil
4.times { GC.start }
p [:class_keeps_box, !wm[:box].nil?, k.name]

# B: Method 对象不保活 box
box2 = Ruby::Box.new
box2.eval('class String; def bpk3 = 42; end')
m = box2.eval('"abc".method(:bpk3)')
wm[:box2] = box2
box2 = nil
4.times { GC.start }
p [:method_keeps_box, !wm[:box2].nil?, m.call]
p [:method_box, m.box]
EOF
RUBY_BOX=1 ./ruby -W:no-experimental --disable-gems /tmp/box_lifetime.rb
```

```
[:class_keeps_box, true, "OnlyHere"]
[:method_keeps_box, false, 42]
[BUG] Segmentation fault at 0x...        # p m.box 读到已释放的 rb_box_t
... gccct_method_search / vm_eval.c:473 ...
* Ruby Box: enabled
* Current box id: 3, type: main           # 崩溃报告里的 box_id（vm_dump.c:1502）
```

把最后一行改成不打印就能避免崩溃，但悬空读取依然存在：`me`/`def` 被 `Method` 对象直接 mark，所以 `m.call` 能跑；`def->box` 是裸指针，box 被回收后就是悬空。

## 1.12 阅读路线

想自己读通这条链，按下面的顺序最省力：

1. `doc/language/box.md`——先看语义与已知问题（357 行，读完比读代码快得多）；
2. `internal/box.h`（103 行）+ `box.c:170-333`（`box_entry_initialize`、`rb_box_entry_mark`、`box_entry_free`、`box_entry_memsize`）——先把 `rb_box_t` 的字段、GC、释放看明白（§1.4）；
3. `box.c` 的 `box_initialize`（`:406`）、`rb_box_eval`（`:980`）、`rb_initialize_mandatory_boxes`（`:1016`）——把"box 是什么、怎么创建"建起来；
4. `internal/class.h:281-460`——`RCLASS_CLASSEXT_TBL`、`RCLASS_EXT_READABLE/WRITABLE` 与两个 lookup；
5. `class.c:329`（`rb_class_duplicate_classext`）——COW 到底复制了什么；
6. `vm.c:3423`（`current_box_on_cfp`）——box 如何从栈帧里读出来；
7. `vm_method.c:1228` 与 `:462`——方法定义归属与失效；
8. `variable.c:1052-1180`——全局变量表；
9. `load.c:684/717` + `box.c:877`——require 与原生扩展。

## 小结

1. box 隔离的是**定义空间**，不是堆：对象共享，类的"定义"按 box 分叉。
2. 支点是 `rb_classext_t.box` 与 `struct RClass_boxable.box_classext_tbl`：每个类可以有多份 classext，prime 一份、每个改过它的 box 一份。
3. 只有 master box 里创建的类（内建类）才 boxable；box 内新建的类本来就只属于那个 box。
4. 读路径的代价是"一次 `RCLASS_PRIME_CLASSEXT_READABLE_P` 判断"；类一旦被某 box 改过，所有读都要 `rb_current_box()` + 哈希查找。
5. 写路径是 COW：复制 `m_tbl`/`const_tbl`/`fields`/`cvc_tbl`，清空 `cc_tbl`/`callable_m_tbl`，共享 `super`/`subclasses`/`allocator`。
6. box 属于**代码**而不是线程：方法帧读 `cme->def->box`，TOP 帧读 `VM_ENV_BOX`；所以 main 的 proc 在 box 里仍按 main 解析。
7. `box::FOO` 能工作，是因为 Box 对象的常量表被指向了"box 内 Object"的常量表（`box.c:430`）。
8. 全局变量存 `box->gvar_tbl`，首次读时 `clone` 一份快照；`$LOAD_PATH`/`$LOADED_FEATURES` 用 box 的专用字段。
9. 原生扩展靠"每个 box 一份 `.so` 拷贝"隔离静态状态；`require` 状态、loading box 都在 box 结构体里。
10. 代价：classext 会被缓存写操作频繁触发 COW，`rb_funcall` 的全局缓存要带 box 参与 hash，整体仍是实验特性。
11. `rb_box_t` 是 `Ruby::Box::Entry` 里的裸结构体（144 字节），C 里到处都是指向它的裸指针；保活靠 Ruby 侧的引用（Box 对象、box 内仍可达的类、box 内的 proc/活栈帧），而 `def->box` / COW 出来的 classext / `Method` 对象不保活——这是这套实验特性最危险的一条边界。

## 自测

1. `String` 类对象有几个？它的 `m_tbl` 在启用 box 后可能有几份？（见 §1.5.2、§1.5.4。）
2. `RCLASS_PRIME_CLASSEXT_WRITABLE` 从 true 变成 false 的时机是什么？（见 §1.5.4。）
3. 为什么 `cc_tbl` 复制时被置空，而 `m_tbl` 要真正复制？（见 §1.5.4、§1.6.4。）
4. `box.eval` 之后，新压入的 TOP 帧的 box 存在哪里？（见 §1.6.2。）
5. 在 box 里 `class Hash; def each; ...; end; end`，能改变 `Hash#map` 的行为吗？为什么？（见 §1.9。）
6. `rb_box_t` 一共几个字节？哪几个字段是 GC 不标记的？（见 §1.4.1、§1.4.9。）
7. 为什么 `Ruby::Box.new` 出来的 box 一开始就有 8 条 `$LOAD_PATH`，而代码里只写了 `rb_ary_dup(master->load_path)`？（见 §1.4.10。）
8. 什么情况下一个 box 会被 GC 回收，什么情况下 `Method#box` 会读到垃圾？（见 §1.4.9。）
9. `rb_root_box()` 在 root 还没创建时返回什么？这个回退在启动期造成了哪两个副作用？（见 §1.4.10。）

## 延伸

- 下一章计划：CRuby 的对象形状（shape）与 ivar 布局——`rb_classext_t.fields_obj` 的另一面。
- 相关文件：`box.c`、`internal/box.h`、`internal/class.h`、`class.c`、`vm.c`、`vm_method.c`、`variable.c`、`load.c`、`doc/language/box.md`。
- 想看结构体布局：`gdb -batch -ex 'file ./ruby' -ex 'ptype /o rb_box_t'`（§1.11 实验五），比在草稿纸上算偏移快得多。
- 想动手改一版：`RUBY_DEBUG=1` 构建后可以用 `dump_classext(String)`（`box.c:1230` 起，`#if RUBY_DEBUG`）把每个 box 的 classext 打出来，是理解 COW 最直观的工具。