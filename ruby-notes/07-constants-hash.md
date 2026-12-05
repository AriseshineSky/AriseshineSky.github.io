# 07 · 常量管理与哈希表实现

> 对照 mruby **4.1.0-dev**（commit `f601369`）。行号以该版本为准。

mruby 里有**四套完全不同的表**，读源码前必须先分清：

| 名字 | 用途 | 实现 | 位置 |
|---|---|---|---|
| `iv_tbl` | 对象实例变量、**类/模块的常量** | 有序 sym 数组 + 无分支二分 | `src/variable.c:21` |
| `struct RHash` | Ruby 的 `Hash` | 插入序数组（EA）+ 位压缩索引桶（IB） | `src/hash.c` |
| `khash`（宏生成） | GC 根表、对象专属全局变量 | 单块内存（keys\|vals\|2bit flags），二次探测 | `include/mruby/khash.h` |
| `mrb->symtbl` | 符号名表 | 顺序数组 + 8 位哈希桶 + delta 链 | `src/symbol.c` |

---

## 1. 常量：没有独立常量表，就存在类的 `iv` 里

```c
/* include/mruby/class.h:16 */
struct RClass {
  MRB_OBJECT_HEADER;
  struct iv_tbl *iv;      /* ← 实例变量和常量共用这张表 */
  struct mrb_mt_tbl *mt;
  struct RClass *super;
};
```

区分完全靠**符号命名空间**：`@y` 与 `X` 是两个不同的 `mrb_sym`，所以共享一张表也不冲突。

```c
/* src/variable.c:698 */
static struct iv_tbl* class_iv_ptr(struct RClass *c)
{ return c->tt == MRB_TT_ICLASS ? c->c->iv : c->iv; }   /* ICLASS 上取模块本体 */
```

实测：

```
[:X]        Foo.constants          # 内部 iv（__classname__ 等）被 ISUPPER 过滤掉
[:@y]       Foo.instance_variables # 常量被 '@' 前缀过滤掉
```

### 1.1 `iv_tbl` 布局：一块内存、前半值后半键、键有序

```c
/* src/variable.c:21 */
typedef struct iv_tbl { int size, alloc; mrb_value *ptr; } iv_tbl;
```

```
ptr[0]                ptr[alloc]                       + alloc*4
┌─────────────────────┬────────────────────────────────┐
│  mrb_value 值 ×alloc │  mrb_sym 键 ×alloc（升序）      │
└─────────────────────┴────────────────────────────────┘
    vals[lo] = ptr[lo]        keys = (mrb_sym*)&ptr[alloc]
```

每槽 12 字节（8 + 4）；`alloc` 从 2 起翻倍，`h->ptr` 用 `mrb_realloc` 尽量原地扩展（`iv_rehash`，`variable.c:47`），键区整体 `memmove` 到新偏移。

| 操作 | 算法 | 复杂度 |
|---|---|---|
| `iv_get` (`:148`) | 无分支二分 | O(log n) |
| `iv_put` (`:103`) | 二分定位 + `memmove` 右移 | O(n) |
| `iv_del` (`:171`) | 二分定位 + `memmove` 左移压实 | O(n) |

```c
/* src/variable.c:96 —— 无分支二分，最后一步用 (p[0] < target) 无跳转修正 */
static inline int
iv_bsearch_idx(mrb_sym *keys, int size, mrb_sym target) {
  int n = size; mrb_sym *p = keys;
  while (n > 1) {
    int half = n >> 1;
    MRB_MEM_PREFETCH(p + (half >> 1));
    mrb_sym mid_sym = p[half];
    p = (mid_sym < target) ? p + half : p;    /* 编译成 CMOV */
    n -= half;
  }
  return (int)(p - keys) + (p[0] < target);
}
```

**为什么敢用 O(n) 插入？** 一个类的常量通常只有几个到几十个，读远多于写；有序数组换来"零额外指针、单块内存、cache 友好"。而对象实例变量走 shape（[06 §9.5](./06-vm-stack-object.md#95-实例变量shape隐藏类)），只有 `RClass` / `RHash` / `RData` 这类少量、需按名字查的对象才用 `iv_tbl`。

### 1.2 写入：`mrb_const_set` 顺带完成"命名"

```c
/* src/variable.c:2006 */
MRB_API void
mrb_const_set(mrb_state *mrb, mrb_value mod, mrb_sym sym, mrb_value v)
{
  mod_const_check(mrb, mod);                       /* 必须是 class/module */
  if (mrb_type(v) == MRB_TT_CLASS || mrb_type(v) == MRB_TT_MODULE) {
    mrb_class_name_class(mrb, mrb_class_ptr(mod), mrb_class_ptr(v), sym);  /* 起名字 */
  }
  mrb_obj_iv_set(mrb, mrb_obj_ptr(mod), sym, v);   /* ← 常量写入 iv 表 */
  mrb_const_cache_clear(mrb);                      /* 整体清空常量缓存 */
  if (!mrb->bootstrapping) {
    mrb_value name = mrb_symbol_value(sym);
    mrb_funcall_argv(mrb, mod, MRB_SYM(const_added), 1, &name);   /* const_added 钩子 */
  }
}
```

这就是 [01 §6](./01-class.md#6-名字从哪来常量即命名空间) 里"常量即命名"的落点：`setup_class()` 只有一行 `mrb_const_set`，命名、可达性、缓存失效、钩子一次做完。`mrb_const_remove`（`variable.c:2036`）同样要 `mrb_const_cache_clear()`。

### 1.3 读取：四层

```
OP_GETCONST R(a) :Sym                          src/vm.c:3838
  │ ① 常量缓存：mrb->const_cache[64]（direct-mapped，key = irep 地址 ^ sym）
  ▼ 未命中
mrb_vm_const_get(mrb, sym, &cachep)             src/variable.c:1863
  │ ② 当前 cref 的类                    const_lookup(c)
  │ ③ 词法作用域链 proc->upper …         lexical_scope_p / proc_class
  │ ④ class << self：沿 __attached__ 回到宿主类
  ▼
const_get(..., skip=TRUE) → const_get_nohook    src/variable.c:1723 / 1749
  │ ⑤ 沿 c->super（跳过 prepended 类；模块找不到回落 Object）
  ▼
const_missing → 默认注册的钩子抛 NameError
```

```c
/* include/mruby.h:306 */
struct mrb_const_cache_entry { const struct mrb_irep *irep; mrb_sym sym; mrb_value value; };
```

```c
/* src/vm.c:3838（节选） */
uint32_t h = mrb_int_hash_func(mrb, ((intptr_t)irep) ^ sym) & (MRB_CONST_CACHE_SIZE-1);
struct mrb_const_cache_entry *cc = &mrb->const_cache[h];
if (cc->irep == irep && cc->sym == sym) { regs[a] = cc->value; NEXT; }
```

**key 里为什么要有 irep？** 同一个 `:Foo` 在不同词法作用域可能解析到不同常量；用"编译单位 + 符号"做 key，一次解析对该 irep 永久有效。配套两个坑：

- `cachep` 传出参数：命中 deprecated 常量、或走了 `const_missing` 时不写缓存（钩子必须每次都被调用）
- `mrb_const_cache_forget_irep()`（`variable.c:1991`）：irep 释放前清掉以它为 key 的项——否则新 irep 复用同一地址会读到上一作用域的答案

### 1.4 私有 / 废弃常量：藏在一个隐藏常量里

```c
/* src/variable.c:1632 */
static int
mrb_const_flags(mrb_state *mrb, struct RClass *c, mrb_sym sym)
{
  c = const_owner(c);
  if (!iv_get(mrb, c->iv, MRB_SYM(__const_flags__), &h) || !mrb_hash_p(h)) return 0;
  ...
}
```

`private_constant` / `deprecate_constant` 把标记写进名为 `__const_flags__` 的隐藏 Hash（sym → `MRB_CONST_PRIVATE | MRB_CONST_DEPRECATED`），并清缓存。于是：

- `A::B` 路径读（`mrb_vm_const_get_path`）检查私有位 → `"private constant M::P referenced"`
- `Module#constants` 用 `const_i`（`variable.c:2104`）过滤：`ISUPPER(s[0]) && !(flags & MRB_CONST_PRIVATE)`
- deprecated 常量每次读都 warning，并强制绕过缓存

```ruby
module M; P = 3; private_constant :P; end
p M.constants          #=> []
begin; M::P; rescue NameError => e; p e.message; end   #=> "private constant M::P referenced"
```

### 1.5 autoload：常量槽里放一个哨兵

`autoload :X, "x.rb"` 不建第二张表，而是在常量槽存一个 `mrb_data` 对象（`struct autoload`，`variable.c:1459`）。`const_lookup` 见到哨兵就 `autoload_load()` 再重读槽位；正在加载（`al->loading`）则当作"未找到"，避免递归。文件加载后常量值覆盖哨兵，哨兵自然消失。

### 1.6 与 CRuby 对照

| | mruby | CRuby |
|---|---|---|
| 存储 | `RClass.iv`（与实例变量同表） | `RClass.const_tbl` + `rb_const_entry_t` |
| 结构 | 有序 sym 数组 + 无分支二分 | `st_table` |
| 缓存 | 每 state 64 项，key=(irep,sym) | 每 ISeq global constant cache |
| 私有/废弃 | 隐藏常量 `__const_flags__` | `rb_const_entry_t` 的 flag 位 |
| 失效 | 整体清空 / 按 irep 清 | `rb_clear_constant_cache` |

**取舍**：结构体更小、实现更短；代价是写常量要整体清缓存，常量与 iv 共享一张有序表。

---

## 2. `Hash`：EA + IB 两态

mruby 的 `Hash` **不是 khash**，因为它必须保证**插入顺序**。设计词表写在 `src/hash.c:15`：

| 缩写 | 含义 |
|---|---|
| **EA** | Entry Array：按插入顺序存 `{key, val}` |
| **AR** | Array 模式：没有索引桶，线性扫 EA，`size <= 16` |
| **IB** | Index Buckets：桶里存 EA 下标，宽度按容量自适应 |
| **HT** | Hash Table 模式：有 IB，`size > 16`，开放寻址 |

```c
/* include/mruby/hash.h:18（64 位布局，48 字节） */
struct RHash {
  MRB_OBJECT_HEADER;        /* 12B 字段（含 c 与位段），后续字段按对齐排布 */
  uint32_t size;            /* 元素数 */
  struct iv_tbl *iv;        /* 偏移与 RObject.iv 一致（有静态断言） */
  uint32_t ea_capa;         /* EA 容量 */
  uint32_t ea_n_used;       /* EA 已用槽（含墓碑） */
  union {
    struct hash_entry *ea;  /* AR */
    struct hash_table *ht;  /* HT：ea + ib[] */
  } hsh;
};
```

`flags` 里还压了 `MRB_HASH_HT`、`MRB_HASH_IB_BIT`（每桶位宽）、`MRB_HASH_COMPARE_BY_IDENTITY`；32 位构建把 `ea_capa`/`ea_n_used` 也塞进 flags 位段。

### 2.1 AR ↔ HT：阈值 16

```c
#define AR_MAX_SIZE 16       /* src/hash.c:70 */
```

- **AR**：`ea` 就是插入序数组，查找线性扫描 `ea_get_by_key`
- **HT**：超过 16 项时 `ht_init(...)` 建出 `struct hash_table`（EA + `ib[]`）

```c
/* src/hash.c:78 */
typedef struct hash_entry { mrb_value key, val; } hash_entry;   /* 16B/项 */
typedef struct hash_table { hash_entry *ea; uint32_t ib[]; } hash_table;
```

**EA 永远按插入顺序**，`each` / `keys` / `to_a` 顺扫即可——这就是"Ruby Hash 有序"的实现。删除只把 `entry->key` 写成 `undef` 墓碑（`entry_deleted_p`），压缩时才 `memmove`（`ea_compress`）。

### 2.2 IB：位压缩下标桶 + 二次探测

IB 每桶存的是 **EA 下标**，宽度 `ib_bit` 随容量自适应（能装下 `capa-1` 即可），并跨 32 位字位压缩：

```c
/* src/hash.c:885 —— 二次探测：pos = initial + (step²+step)/2 */
it->step++;
it->pos = ib_it_pos_for(it, it->initial_pos + (it->step * it->step + it->step) / 2);
```

| 属性 | 取值 |
|---|---|
| 冲突解决 | 开放寻址 + 二次探测（三角数） |
| 装载上限 | 3/4（`ib_upper_bound_for(capa) = capa>>2 \| capa>>1`） |
| 空/删标记 | 空 = 全 1 位；删 = 保留值 `ib_it_deleted_value()` |
| 内存 | 2048 桶 × 11 位 = 2816 B ≈ **1.4 B/桶**（指针数组要 16KB） |

### 2.3 查找与键语义

```c
/* src/hash.c:1049（结构节选） */
static mrb_bool
ht_get(mrb_state *mrb, struct RHash *h, mrb_value key, mrb_value *valp)
{
  index_buckets_iter it;
  IB_CYCLE_BY_KEY(mrb, h, key, it) {
    if (ib_it_empty_p(&it)) return FALSE;      /* 探测到空桶 → 不存在 */
    if (ib_it_deleted_p(&it)) continue;        /* 墓碑 → 继续 */
    if (entry_holds_key_p(mrb, h, ib_it_entry(&it), key)) {
      *valp = ib_it_entry(&it)->val; return TRUE;
    }
  }
  return FALSE;
}
```

`obj_eql`（`hash.c:447`）为常见类型提供免回调的快速路径：

| key 类型 | 比较 |
|---|---|
| String | `mrb_str_equal` |
| Symbol | sym id |
| Integer | 值 |
| Float | 值；NaN 特判（≠ 自身，但"同一对象"要能取回） |
| 其他 | `mrb_funcall(:eql?)`，用 `H_CHECK_MODIFIED` 包住 |

`compare_by_identity` → 改走 `mrb_obj_eq`（纯指针，零回调）。哈希值最后统一混洗（`key_hash_code`，`hash.c:373`）：

```c
hash_code ^= hash_code >> 16;
hash_code *= 0x45d9f3b;
hash_code ^= hash_code >> 16;
```

字符串走 `mrb_str_hash`；Symbol 直接用 sym id（注释特别说明 64 位 word boxing 下不能 `mrb_fixnum()` 截断，否则符号键会分散到两条探测链）；identity 哈希用 `mrb_obj_id` 高低 32 位异或。

**String 键会被复制并冻结**：

```c
/* src/hash.c:1322 */
if (mrb_string_p(key) && !mrb_frozen_p(mrb_str_ptr(key)) && !h_identity_p(h)) {
  key = mrb_str_dup(mrb, key);
  mrb_str_ptr(key)->frozen = 1;
  mrb_field_write_barrier_value(mrb, (struct RBasic*)h, key);
}
```

### 2.4 两个安全设计

```c
/* src/hash.c:278 */
#define H_CHECK_MODIFIED(mrb, h)   /* 快照 data / n_buckets，回调后比对，
                                      变了就抛 "hash table modified during callback" */
```

`hash` / `eql?` 可以调回 Ruby，Ruby 可以改同一个 Hash；rehash 会 `free` 旧 `data`，此时缓存的 `keys`/`flags` 指针就悬空。迭代跳墓碑用 `entry_skip_deleted_bounded(e, end)`，注释点名 GHSA-jfmr-44fc-gfhg / GHSA-2778-fvwg-5m8w 两个越界读修复。

---

## 3. `khash`：内部专用轻量表

```c
/* include/mruby/khash.h:90 */
typedef struct kh_##name {
  void *data;          /* 单块分配：[keys][vals][flags] */
  khint_t n_buckets;   /* 2 的幂 */
  khint_t size;
} kh_##name##_t;       /* 16 字节（老版本三指针是 32 字节） */
```

- `flags` 是 **2 bit/桶**（empty/deleted），4 桶 1 字节
- 探测 `k = (k + ++step) & mask`（三角数，二次探测），装载上限 **87.5%**（`KH_UPPER_BOUND`）
- 小表优化：`n_buckets == 0` 表示退化为线性数组
- 实际使用者：`gcroot`（GC 根，`gc.c:36`）、`giv`（对象专属全局变量，`variable.c:589`）

## 4. 符号表：常量名的最终来源

常量名是 `mrb_sym`，`mrb_intern` 有三级快路径（`src/symbol.c:289`）：

```
find_symbol(name, len)
  ├─ ① presym：编译期预生成符号表，按长度 + 名字二分（MRB_PRESYM_MAX 以内）
  ├─ ② inline symbol：名字 ≤ 4 字符且都在 [A-Za-z0-9_] 中，
  │     每字符 6 bit 直接打包进 sym 的高位 → 零内存
  └─ ③ 运行期符号：
        n 小 → 线性扫 mrb->symtbl
        n 大 → 256 桶（首字节哈希）+ symlink 差分链（uint8 delta）
```

```c
/* src/symbol.c:170 —— 内联符号打包 */
static mrb_sym
sym_inline_pack(const char *name, size_t len)
{
  const size_t pack_length_max = 4;   /* 4 × 6bit = 24bit，从第 20 位起 */
  ...
  sym |= bits << (20 - i*6);
}
```

`mrb_sym` 是 `uint32_t`；`SYMBOL_INLINE_P(sym) = (sym >= (1<<20))`。所以 `:X`、`:foo`、`:puts` 这类短名**完全不占内存**，直接编码在符号 id 里——对"常量键"尤其划算。

---

## 5. 复杂度与内存速查

| 结构 | 查找 | 插入/删除 | 内存 |
|---|---|---|---|
| `iv_tbl`（常量、类 iv） | O(log n) 无分支二分 | O(n) `memmove` | 12 B/项 |
| Hash AR（≤16） | O(n) 线性 | O(1) 追加 | 16 B/项 |
| Hash HT（>16） | O(1) 期望（≤3/4 装载） | O(1) 期望 | 16 B/项 + ~1.4 B/桶 |
| `khash` | O(1) 期望（≤7/8 装载） | O(1) 期望 | 16 B/桶 + 0.25 B flags |
| `symtbl` | presym O(log n) / inline O(1) / hash O(1) | 追加 | 8 B/符号 + 名字 |

## 6. 自查清单

1. 常量存在哪？为什么和实例变量共用一张表也不会冲突？
2. `iv_tbl` 的键区为什么不和值区交错存放？`iv_bsearch_idx` 为什么要写成无分支？
3. 常量缓存的 key 为什么包含 irep 地址？什么时候不能写缓存？
4. `private_constant` 的标记存在哪？`A::B` 与 `Module#const_get` 的私有检查有何不同？
5. Hash 为什么不用 khash？AR/HT 的切换阈值是多少？
6. IB 桶里存的是什么？删除为什么只打墓碑？
7. `H_CHECK_MODIFIED` 防的是什么攻击面？
8. 哪些符号完全不占内存？条件是什么？

上一章：[06 · VM、栈与对象](./06-vm-stack-object.md) ｜ 返回：[目录](./README.md)

<!-- source-index:begin -->

## 源码索引

对照版本：[`mruby/mruby@f601369`](https://github.com/mruby/mruby/tree/f601369)（mruby 4.1.0-dev）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `src/variable.c` | L21 | [查看](https://github.com/mruby/mruby/blob/f601369/src/variable.c#L21) |
| `src/variable.c` | L47、L589、L1459、L1991、L2036、L2104 | [查看](https://github.com/mruby/mruby/blob/f601369/src/variable.c#L47) |
| `src/hash.c` | L15 | [查看](https://github.com/mruby/mruby/blob/f601369/src/hash.c#L15) |
| `src/hash.c` | L373、L447 | [查看](https://github.com/mruby/mruby/blob/f601369/src/hash.c#L373) |
| `src/gc.c` | L36 | [查看](https://github.com/mruby/mruby/blob/f601369/src/gc.c#L36) |
| `src/symbol.c` | L289 | [查看](https://github.com/mruby/mruby/blob/f601369/src/symbol.c#L289) |

<!-- source-index:end -->
