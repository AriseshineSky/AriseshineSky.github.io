# 02 · 方法表与方法查找

> 对照 mruby **4.1.0-dev**（commit `f601369`）。行号以该版本为准。

上一章讲"类怎么建出来"，这一章讲"方法怎么挂上去、又怎么被找到"。mruby 这里的设计比 CRuby 简单得多：**没有 khash、没有 `me` 链表、没有 inline cache 的复杂状态机**，只有一条 `mrb_mt_tbl` 分层链 + 一个 2-way 直接映射缓存。

---

## 1. 一个方法的两种形态

```c
/* include/mruby.h:270 */
typedef struct {
  uint32_t flags;                 /* 可见性 + aspec + FUNC 位 */
  union {
    const struct RProc *proc;     /* Ruby 方法：字节码 */
    mrb_func_t func;              /* C 方法：函数指针 */
  } as;
} mrb_method_t;
```

判别只看 flags 的第 24 位（`include/mruby/proc.h:251`）：

```c
#define MRB_METHOD_FUNC_FL        (1 << 24)
#define MRB_METHOD_PRIVATE_FL     (1 << 25)
#define MRB_METHOD_PROTECTED_FL   (1 << 26)
#define MRB_METHOD_VDEFAULT_FL    ((1 << 25) | (1 << 26))   /* 待定，按作用域求值 */
#define MRB_METHOD_VISIBILITY_MASK ((1 << 25) | (1 << 26))

#define MRB_METHOD_FUNC_P(m)  ((m).flags & MRB_METHOD_FUNC_FL)
#define MRB_METHOD_UNDEF_P(m) ((m).as.proc == NULL)         /* 注意：读的是 union 的同一地址 */
```

三个容易踩的点：

- **`FUNC` 位是唯一的形态标记**。`proc == NULL && FUNC == 0` 表示 `undef`（阻断继承）；`FUNC && func == NULL` 表示 `remove` 墓碑（跳过本层）。两者语义完全不同，见 §3
- 可见性只有两位，却有三态：`PRIVATE` / `PROTECTED` / `VDEFAULT`（等于两位同时置位）。`VDEFAULT` 表示"`def` 没写限定符，等到注册时按当前 cref 的可见性求值"
- `as.func` 与 `as.proc` 是同一个 union 成员，所以 `MRB_METHOD_UNDEF_P` 对 C 方法永远为假（C 函数指针不为 NULL）

---

## 2. 方法表：`mrb_mt_tbl`

```c
/* include/mruby/class.h:135 */
typedef struct mrb_mt_entry {
  union mrb_mt_ptr val;   /* func 或 proc（func 放第一位，便于 ROM 表静态初始化） */
  mrb_sym key;            /* 纯符号，不带 flag */
  uint32_t flags;         /* 方法 flag + aspec */
} mrb_mt_entry;

typedef struct mrb_mt_tbl {
  int                size;
  int                alloc;   /* bit30: MRB_MT_READONLY_BIT, bit29: MRB_MT_FROZEN_BIT */
  mrb_mt_entry      *ptr;
  struct mrb_mt_tbl *next;    /* 分层：COW 顶层链到 ROM 层 */
} mrb_mt_tbl;
```

**为什么不是哈希表？** 因为单个类的方法表通常只有几个到几十个条目，且插入集中在启动期。`mt_get()` 就是"逐层 + 层内线性扫描"：

```c
/* src/class.c:88（节选） */
static mrb_bool
mt_get(mrb_state *mrb, mrb_mt_tbl *t, mrb_sym sym, union mrb_mt_ptr *pp, uint32_t *fp)
{
  while (t) {
    mrb_mt_entry *entries = t->ptr;
    for (int i = 0; i < t->size; i++) {
      if (entries[i].key == sym) {
        if (MRB_MT_REMOVED_P(entries[i])) return FALSE;   /* 墓碑：当作不存在 */
        *pp = entries[i].val; *fp = entries[i].flags;
        return TRUE;
      }
    }
    t = t->next;
  }
  return FALSE;
}
```

`alloc` 的低位放容量，bit30 / bit29 放状态（`MRB_MT_READONLY_BIT` / `MRB_MT_FROZEN_BIT`）——为了省内存的老式 bit packing，改容量时要用 `MT_ALLOC(t)` 掩掉高位。

---

## 3. 方法表的分层结构

方法表是**分层**的：一条 `next` 链，从"可写顶层"指向"只读底层"。

```text
c->mt ──▶ [可写堆层]  ──next──▶  [ROM 层]  ──next──▶ NULL
          运行期新增/覆盖           MRB_MT_INIT_ROM 建的
```

- **ROM 层**由 `mrb_mt_init_rom()`（`src/class.c:182`）创建：`ptr` 直接指向静态 `mrb_mt_entry` 数组，`alloc` 带 `MRB_MT_READONLY_BIT`。包装用的 `mrb_mt_tbl` 堆分配，登记进 `mrb->rom_mt` 链表，`mrb_close` 时统一释放
- 插入 ROM 层时如果已经存在堆层，**不能换 `c->mt` 指针**（ICLASS 可能正共享它），于是把 ROM 层插到堆层**后面**，并给堆层打上 `MRB_MT_FROZEN_BIT`；下次写入时 `mt_writable` 只清掉这个标记、复用原层
- 所以这两个 bit 都是**"这一层能不能原地改"**的元信息，与 `Object#freeze` 无关——冻结类由 `mrb_check_frozen(class)` 在 `mt_writable` 开头拦截，抛 `FrozenError`

写入口只有一个：`mt_writable()`（`src/class.c:1089`）：

```c
static mrb_mt_tbl*
mt_writable(mrb_state *mrb, struct RClass *frozen, struct RClass *table)
{
  mrb_mt_tbl *h = table->mt;

  if (frozen->tt == MRB_TT_SCLASS && mrb_frozen_p(frozen)) {
    /* 冻结单例类：真正要检查的是宿主对象 */
    mrb_check_frozen_value(mrb, mrb_iv_get(frozen, MRB_SYM(__attached__)));
  } else {
    mrb_check_frozen(mrb, frozen);
  }
  if (!h) return table->mt = mt_new(mrb);
  if (mt_frozen_p(h)) {
    /* 只清 flag、不换指针：ICLASS 与模块共享 mt 指针，换指针会断链 */
    h->alloc &= ~MRB_MT_FROZEN_BIT;
    return h;
  }
  if (mt_readonly_p(h)) {
    /* COW：新建可写顶层，链到 ROM 层 */
    mrb_mt_tbl *top = mt_new(mrb);
    top->next = h;
    return table->mt = top;
  }
  return h;
}
```

注意 `frozen` 与 `table` 是两个参数：prepend 之后类自己已经不是方法的归属者，但 `FrozenError` 必须报在**用户写的那个类**上。这类"两个 RClass 指针"的细节在 `class.c` 里到处都是。

### undef 与 remove 的区别

| 操作 | 写入的条目 | `mt_get` 行为 | 效果 |
|------|-----------|---------------|------|
| `undef_method` | `{proc = NULL, flags 无 FUNC}` | 返回 TRUE，`find_method` 见 `ptr.proc == 0` 直接 `break` | **阻断**祖先链继续找，`NoMethodError` |
| `remove_method` | `{func = NULL, flags 有 FUNC}`（墓碑） | `MRB_MT_REMOVED_P` → 返回 FALSE | 只删本层，**继续**向父类找 |

`remove_method` 为什么要留墓碑？因为 ROM 层还在（`h->next`），直接删掉会让 ROM 里的同名方法"复活"。所以先 `mt_chain_has(h->next, mid)` 判断下层有没有，有就压一个墓碑：

```c
/* src/class.c:4631（节选，位于 mrb_remove_method） */
if (h->next && mt_chain_has(h->next, mid)) {
  union mrb_mt_ptr tombstone; tombstone.func = NULL;
  mt_put(mrb, h, mid, MRB_MT_FUNC, tombstone);
}
```

---

## 4. 注册：`mrb_define_method_raw()`

**所有**方法注册——`def`、`define_method`、`mrb_define_method`、`attr_accessor`、`alias`——最终都收敛到这一个函数（`src/class.c:1174`）：

```c
MRB_API void
mrb_define_method_raw(mrb_state *mrb, struct RClass *c, mrb_sym mid, mrb_method_t m)
{
  union mrb_mt_ptr ptr;
  struct RClass *named = c;          /* 用户写的那个类，用于冻结报错 */
  MRB_CLASS_ORIGIN(c);               /* 跳过 prepend 的 origin，落到真正的表 */

  mrb_mt_tbl *h = mt_writable(mrb, named, c);
  if (MRB_METHOD_PROC_P(m)) {
    struct RProc *p = (struct RProc*)MRB_METHOD_PROC(m);
    ptr.proc = p;
    if (p) {
      if (p->gc_color != MRB_GC_RED) {          /* RED = ROM 里的静态 irep，不写 */
        p->flags |= MRB_PROC_SCOPE;
        p->c = NULL;
        mrb_field_write_barrier(mrb, (struct RBasic*)c, (struct RBasic*)p);
        if (!MRB_PROC_ENV_P(p) && p->e.target_class == NULL) {
          MRB_PROC_SET_TARGET_CLASS(p, c);
        }
      }
    }
  } else {
    ptr.func = MRB_METHOD_FUNC(m);
  }

  int flags = m.flags;
  if (mid == initialize || mid == initialize_copy || mid == respond_to_missing) {
    MRB_SET_VISIBILITY_FLAGS(flags, MRB_METHOD_PRIVATE_FL);      /* 三个特例强制 private */
  } else if ((flags & MT_VMASK) == MT_VDEFAULT) {
    find_visibility_scope(mrb, c, 0, &ci, &e);                   /* 按当前 cref / env 求值 */
    MRB_SET_VISIBILITY_FLAGS(flags, ...);
    modfunc = ...;                                              /* module_function 状态 */
  }

  mt_put(mrb, h, mid, flags, ptr);

  if (!mrb->bootstrapping) {
    mc_clear_by_id(mrb, mid);        /* 失效方法缓存 */
    mrb_builtin_op_update(mrb, mid); /* 运算符内建化：+ - == 等可能被替换 */
    if (mid == MRB_OPSYM(eq)) eq_defined_mark(mrb, named);
  }
  if (modfunc) define_modfunc_copy(mrb, c, mid, m);
}
```

值得记的六件事：

1. **`MRB_CLASS_ORIGIN` 永远在第一步**。prepend 之后 `c->mt` 是 NULL，真表在 `c->super`（origin ICLASS）上
2. **`p->c = NULL`**：方法 proc 不绑定"定义时所在对象的类"，`super` 靠 `e.target_class`，`self` 靠调用时传
3. **写屏障**：`mrb_field_write_barrier(c, p)`，否则 GC 的增量标记会漏掉"类 → 方法 proc"
4. **可见性不是存进去的，是求值出来的**。`private` 关键字只改 cref 上一个状态位，`def` 注册时才把 `VDEFAULT` 解成 `PRIVATE`
5. **`mrb->bootstrapping` 期间不做缓存失效**——那时缓存还不存在，`mrb_init_class` 里几百次注册不必付出代价
6. **`define_modfunc_copy`**：`module_function` 的方法要在模块的**单例类**上再放一份，让 `M.foo` 与 `include M; foo` 都能调

### 配套的 `method_added` 钩子

`mrb_define_method_raw` **不**触发 `method_added`。触发点在调用者：

```c
/* src/vm.c:5288 OP_DEF */
mrb_define_method_raw(mrb, target, mid, m);
mrb_method_added(mrb, target, mid);
```

这样 C 侧批量注册（几百个 `mrb_define_method`）不会产生几百次 Ruby 回调。写 mrbgem 时如果自己调 `mrb_define_method_raw`，要记得手动补 `mrb_method_added`。

---

## 5. aspec：C 方法的参数规格

`mrb_define_method(mrb, c, "foo", foo, MRB_ARGS_REQ(1) | MRB_ARGS_BLOCK())` 里的 `mrb_aspec` 是一个 **uint32 位图**（`include/mruby.h:1132`）：

```text
bit 23       NOBLOCK      （拒绝传块）
bit 18-22    req   (5 bit)
bit 13-17    opt   (5 bit)
bit 12       rest
bit 7-11     post  (5 bit，块后置参数)
bit 2-6      key   (5 bit，必选关键字个数 n1)
bit 1        kdict      （是否带关键字字典 `**kdict`）
bit 0        block      （显式声明接收块）
```

`MRB_ARGS_KEY(n1,n2)` 就是 `((n1 & 0x1f) << 2) | (n2 ? 1 << 1 : 0)`，注意它只占 bit 1-6，和 `BLOCK` 的 bit 0 紧挨着。

| 宏 | 位 | 含义 |
|----|----|------|
| `MRB_ARGS_NONE()` | 0 | 无参 |
| `MRB_ARGS_REQ(n)` | `n << 18` | n 个必选 |
| `MRB_ARGS_OPT(n)` | `n << 13` | n 个可选 |
| `MRB_ARGS_REST()` | `1 << 12` | `*args` |
| `MRB_ARGS_POST(n)` | `n << 7` | 块后置参数 |
| `MRB_ARGS_KEY(n1,n2)` | `(n1 << 2) \| (n2 ? 1<<1 : 0)` | 关键字（n1 必选、n2 可选） |
| `MRB_ARGS_BLOCK()` | `1` | 显式声明接收块 |
| `MRB_ARGS_NOBLOCK()` | `1 << 23` | 拒绝传块 |
| `MRB_ARGS_ANY()` | = `REST` | 同 `*args` |

这不是纯文档，而是**运行时会真校验**。VM 在跳到 C 函数之前调用：

```c
/* src/vm.c:1741，调用点 1990 / 4281 */
check_argument_count(mrb, ci, MRB_MT_ASPEC(m.flags));
/*   min = REQ + POST
     max = REST ? -1 : min + OPT  */
```

越界抛 `ArgumentError: wrong number of arguments`。注意 `mrb_get_args()` 本身**不用** aspec——它按格式字符串（`"o|i"`、`"*"`、`"&"`）取参数；aspec 只负责"调用边界检查"，格式串负责"逐个取值并做类型转换"。Ruby 方法的同类信息存在 irep 的 `OP_ENTER` 里，也由 VM 校验。

C 方法的签名固定为：

```c
mrb_value foo(mrb_state *mrb, mrb_value self);   /* 参数在 mrb->c->ci 里，用 mrb_get_args 取 */
```

因此 `MRB_METHOD_CFUNC_P(m)` 对"C 方法"和"以 C 函数实现的 proc"都返回真（`include/mruby/proc.h:276`）：

```c
#define MRB_METHOD_CFUNC_P(m) (MRB_METHOD_FUNC_P(m) || (MRB_METHOD_PROC(m)?(MRB_PROC_CFUNC_P(MRB_METHOD_PROC(m))):FALSE))
```

---

## 6. 查找：`mrb_vm_find_method()`

发送方法时（`OP_SEND`）第一件事就是 `mrb_vm_find_method(mrb, c, &c, mid)`（`src/class.c:3562`）：

```c
mrb_method_t
mrb_vm_find_method(mrb_state *mrb, struct RClass *c, struct RClass **cp, mrb_sym mid)
{
#ifndef MRB_NO_METHOD_CACHE
  struct RClass *oc = c;
  int h = mrb_int_hash_func(mrb, ((intptr_t)oc >> 4) ^ mid) & (MRB_METHOD_CACHE_SIZE/2-1);
  struct mrb_cache_entry *mc = &mrb->cache[h * 2];

  if (mc->c == c && mc->mid == mid) { *cp = mc->c0; return mc->m; }   /* way 0 */
  mc++;
  if (mc->c == c && mc->mid == mid) { *cp = mc->c0; return mc->m; }   /* way 1 */
#endif

  while (c) {
    mrb_mt_tbl *h = c->mt;
    if (h) {
      if (mt_get(mrb, h, mid, &ptr, &flags)) {
        if (ptr.proc == 0) break;         /* undef：阻断 */
        *cp = c;                          /* 方法真正的归属类 */
        m = create_method_value(mrb, flags, ptr);
#ifndef MRB_NO_METHOD_CACHE
        mc--;
        if (mc->c != NULL) mc[1] = mc[0]; /* way0 → way1，2-way LRU */
        mc->c = oc; mc->c0 = c; mc->mid = mid; mc->m = m;
#endif
        return m;
      }
    }
    c = c->super;                          /* ICLASS 也在这条链上 */
  }
  MRB_METHOD_FROM_PROC(m, NULL);
  return m;
}
```

几个设计要点：

- **缓存键是 `(接收者的类, mid)`，值是 `(方法所在类, mrb_method_t)`**。所以命中后 `*cp` 能正确指回"方法真正定义在哪个类上"——`super` 查找依赖这个值
- **`oc` 与 `c` 分开**：`oc` 是原始接收者类（cache key），`c` 会沿链走（cache value 里的 `c0`）
- **2-way set associative**：`MRB_METHOD_CACHE_SIZE` 默认 256，`h * 2` 起两个槽。查找顺序 way0 → way1，写入时把 way0 降级到 way1。没有时钟位，是"最旧淘汰"的近似
- **`c->mt == NULL` 直接跳过**。模块的 `mt` 由 `boot_initmod` 保证非空，但单例类、ICLASS 都可能是 NULL
- **ICLASS 不特殊处理**：因为 `ic->mt` 就是模块的 `mt` 指针，沿 `super` 走到 ICLASS 时自然等于在模块里查
- **refinement 走另一条路**：`mrb_vm_find_refined_method()` 每个类前先问作用域里的 refinement，且**不读不写缓存**（缓存里存的是"不带 refinement"的答案）

哈希函数是 `((intptr_t)oc >> 4) ^ mid`：`>> 4` 去掉对象头里低位的 tag/对齐冗余，再与符号 id 异或。够用、零分配。

---

## 7. 缓存一致性

| 变更 | 失效方式 | 位置 |
|------|----------|------|
| 单个方法增删改 | `mc_clear_by_id(mid)`：扫描全部槽，`mid` 相同则清 `c` | `src/class.c:3224` |
| `include` / `prepend` | `mrb_method_cache_clear()`：整体清零 | `src/class.c:3203` |
| 类被 freeze | 走 `mt_writable`，不改缓存 | — |
| refinement 激活 | 不碰缓存（查找时绕过） | — |

`mc_clear_by_id` 的写法很朴素——**O(cache size) 扫描**，而不是哈希桶定位：

```c
static void
mc_clear_by_id(mrb_state *mrb, mrb_sym id)
{
  struct mrb_cache_entry *mc = mrb->cache;
  for (int i = 0; i < MRB_METHOD_CACHE_SIZE; mc++, i++) {
    if (mc->mid == id) mc->c = NULL;      /* c == NULL 即无效 */
  }
}
```

256 次比较在方法定义时完全可接受——**定义是冷路径，查找是热路径**，这是整个设计的取舍。

`MRB_NO_METHOD_CACHE` 宏可以彻底去掉这套机制（嵌入式裁剪内存时用），代价是每次 `send` 都走完整祖先链。

---

## 8. `alias` / `undef` / `remove` / `module_function` 对照

| 操作 | 实现要点 | 回调 |
|------|----------|------|
| `alias_method :a, :b` | 先 `mrb_method_search_vm(:b)` 拿到原方法；若原方法是 Ruby 方法，则**造一个带 `MRB_PROC_ALIAS` 标志的新 proc**，`body.mid = :b`、`upper = 原 proc`、`e.target_class = 原归属类`（`src/class.c:4351`） | 无（`alias` 关键字在 VM 里另调 `mrb_method_added`） |
| `undef_method :a` | `MRB_METHOD_FROM_PROC(m, NULL)` + `mrb_define_method_raw` | `method_undefined` / `singleton_method_undefined` |
| `remove_method :a` | `mt_del` + 必要时压墓碑 | `method_removed` / `singleton_method_removed` |
| `module_function :a` | 注册一份后再 `define_modfunc_copy` 到单例类 | `method_added` |

`alias` 为什么不在方法表里做"指针复制"？因为 `super` 语义变了：`alias` 出来的方法里写 `super`，必须从**原方法所在类**继续往上找，而不是从别名所在的类。`MRB_PROC_ALIAS` + `body.mid`/`upper` 这组字段就是为了让 VM 在 `OP_SUPER` 时能还原正确的搜索起点。

---

## 9. 怎么验证

```bash
# 关掉方法缓存，看行为是否一致（性能会掉，语义不该变）
cd ~/src/mruby
MRUBY_CONFIG=build_config.rb rake clean
CFLAGS='-DMRB_NO_METHOD_CACHE -g -O0' rake
build/host/bin/mruby -e 'class A; def x; 1; end; end; p A.new.x'
```

```ruby
# undef 阻断继承 vs remove 回落到父类
class P; def x; :p; end; end
class C < P; undef_method :x; end
begin; C.new.x; rescue NoMethodError => e; p e.class; end   #=> NoMethodError

class D < P
  def x; :d; end       # remove_method 只能删"本层"已有的方法
  remove_method :x     # 删掉 D 自己的定义 → 查找回落到 P
end
p D.new.x                                                    #=> :p（父类兜底）

# 标准库里的真实用例：Integer 在元类上 undef 了 new（src/numeric.c:2892）
class MyInt < Integer; end
begin; MyInt.new;   rescue NoMethodError => e; p e.class; end   #=> NoMethodError
begin; MyInt.allocate; rescue TypeError => e; p e.message; end  #=> "allocator undefined for MyInt"

# 可见性是在注册时求值的
class E
  private
  def a; :a; end     # 注册时就变成 PRIVATE
  public
  def b; :b; end
end
p E.private_instance_methods.include?(:a)   #=> true
p E.new.respond_to?(:a)                     #=> false
```

## 10. 自查清单

1. 一个 `mrb_method_t` 如何区分"C 方法 / Ruby 方法 / undef / 墓碑"？（`flags` bit24 与 union 是否为 NULL 的组合）
2. 方法表为什么分层，`mt_writable` 在 frozen 时为什么不换指针？（ICLASS 与模块共享 `mt`）
3. `remove_method` 为什么需要墓碑，`undef_method` 为什么不需要？
4. 方法缓存的 key 与 value 分别是什么？为什么 `*cp` 必须写成"方法真正所在类"？
5. 为什么 `mrb_define_method_raw` 里要 `p->c = NULL` 并把 `MRB_PROC_SCOPE` 置上？
6. `MRB_ARGS_REQ(2) | MRB_ARGS_OPT(1)` 对应 Ruby 的什么签名？校验发生在哪一步？

上一章：[01 · 一个类是怎么被构建出来的](./01-class.md) ｜ 下一章：[03 · 祖先链与 ICLASS](./03-ancestry.md)

<!-- source-index:begin -->

## 源码索引

对照版本：[`mruby/mruby@f601369`](https://github.com/mruby/mruby/tree/f601369)（mruby 4.1.0-dev）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `include/mruby/proc.h` | L251、L276 | [查看](https://github.com/mruby/mruby/blob/f601369/include/mruby/proc.h#L251) |
| `src/class.c` | L182、L1089、L1174、L3203、L3224、L3562、L4351 | [查看](https://github.com/mruby/mruby/blob/f601369/src/class.c#L182) |
| `include/mruby.h` | L1132 | [查看](https://github.com/mruby/mruby/blob/f601369/include/mruby.h#L1132) |

<!-- source-index:end -->
