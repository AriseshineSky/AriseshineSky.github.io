# 10 · 3.3 → 3.4/4.x：GC 被拆开之后

> 对照 **ruby/ruby `e83592ba14`（4.x 开发分支）**，与其余章节的 v3.3.8 区分：本篇所有 `path:line` 都指前者；`gc/default/default.c` 就是原来的 `gc.c`。

前九篇钉在 v3.3.8 上，读的是 14470 行的单文件 `gc.c`。从 3.4 开始，这个文件被拆成“对外接口”和“可替换实现”两层，4.x 又把 Ractor、全局 GC、ZJIT 的东西继续塞进同一套接口。结果是：**函数还在，文件、行号、宏签名都变了**。

这一篇不重讲标记和写屏障，只回答一个工程问题：拿旧章节的 `gc.c:NNNN` 去读新源码，为什么会错，以及该怎么找。

## 1. 目录结构：接口留下，实现搬走

先纠正一个常见说法：4.x 并没有 `gc/gc.c`。对外接口仍然叫仓库根的 `gc.c`（7100 行），只是它不再包含 GC 算法；默认实现搬到了 `gc/default/default.c`（13731 行）。所以看到“`gc/gc.c`”时，实际要找的是根目录那个 `gc.c`。

| 路径（`e83592ba14`） | 行数 | 职责 |
| --- | --- | --- |
| `gc.c`（仓库根） | 7100 | `Init_GC`、`GC` 模块方法、公共 `rb_gc_*` C API、modular GC 加载器；非 modular 构建在这里 include 默认实现 |
| `gc/gc.h` | 285 | 给 GC 实现用的私有 API：VM lock、`st_table` 引用更新、对象信息、`MODULAR_GC_FN` |
| `gc/gc_impl.h` | 192 | Modular GC API 的契约：84 条 `GC_IMPL_FN` 声明，外加 ZJIT fastpath 的数据结构 |
| `gc/default/default.c` | 13731 | 默认 GC 的全部实现：3.3 的 `gc.c` 核心搬到这里，覆盖 objspace、页、标记、清扫、压缩 |
| `gc/default/zjit_fastpath.h` | 22 | ZJIT 内联分配要用的偏移量结构 |
| `gc/mmtk/mmtk.c` | 1909 | MMTk 后端的 C 侧胶水；Rust 代码在 `gc/mmtk/src`（2697 行），同步自 ruby/mmtk |
| `gc/wbcheck/wbcheck.c` | 2081 | 自带的写屏障检查器，本身就是一个 GC 实现 |
| `gc/extconf_base.rb` | 52 | `create_gc_makefile`，统一产出 `librubygc.<name>.so` |

三个细节值得记住：

- 非 modular 构建里，根 `gc.c` 用 `#include "gc/default/default.c"` 把默认实现拉进同一个翻译单元。这样做是为了让优化器看见跨层调用，代价是 `gc.c` 的编译单元巨大。
- `gc/extconf_base.rb:7` 给所有 GC 实现加 `-DBUILDING_MODULAR_GC`；同一个头文件里 `GC_IMPL_FN` 随之从 `static` 变成空宏。也就是说，“是不是独立库”是编译期决定的，不是运行期 if。
- `gc/extconf_base.rb:36` 的 `create_makefile("librubygc.#{name}")` 决定了库名。默认 GC 编出来是 `librubygc.default.so`，不是 `gc.so`。

行数不能简单相加：3.3.8 的 `gc.c` 是 14470 行，4.x 的根 `gc.c` 加 `default.c` 是 20831 行。多出来的部分是 Ractor 本地堆、全局 GC、页池和 ZJIT 接口，不是把旧代码复制了一遍。

## 2. Modular GC API：三个开关

modular GC 的使用方式在 `gc/README.md` 里写得很短，代码里对应三处：

| 开关 | 作用 | 代码/文档位置 |
| --- | --- | --- |
| `--with-modular-gc=<dir>` | 配置 Ruby 时指定 GC 共享库的安装目录 | `gc/README.md` 的 Building 一节 |
| `make install-modular-gc MODULAR_GC=<impl>` | 编译并安装某个实现到上面的目录；`impl` 为 `default` 或 `mmtk` | 同一节；每个实现自带 `extconf.rb` |
| `RUBY_GC_LIBRARY=<name>` | 启动时选择实现 | 根 `gc.c` 的 `ruby_modular_gc_init` |

`RUBY_GC_LIBRARY` 的值**不是路径**，只是一个名字。加载器会拼成 `MODULAR_GC_DIR + "librubygc." + name + DLEXT` 再 `dlopen`，并且只允许字母、数字、`-`、`_`，防止从目录外加载共享库。名字拼错不会回退到默认 GC，而是打印 `cannot be opened` 后 `exit`。

接口面本身由 `gc/gc_impl.h` 定义。它不是“建议实现这些”，而是缺一个符号就加载失败：

```c
GC_IMPL_FN void *rb_gc_impl_objspace_alloc(void);        /* gc/gc_impl.h:55 */
GC_IMPL_FN void rb_gc_impl_start(void *objspace_ptr, ...); /* gc/gc_impl.h:66 */
GC_IMPL_FN void rb_gc_impl_writebarrier(void *objspace_ptr, VALUE a, VALUE b); /* gc/gc_impl.h:137 */
GC_IMPL_FN VALUE rb_gc_impl_stat(void *objspace_ptr, VALUE hash_or_sym);       /* gc/gc_impl.h:180 */
```

84 条函数覆盖启动、分配、标记、弱引用、压缩、finalizer、fork、统计。`gc/gc.h` 则是“实现方可以调 Ruby 内部能力”的另一半：VM lock、`rb_raw_obj_info`、引用表更新、`rb_gc_vm_context`。它的头注释写得很直白（`gc/gc.h:9`）：这是默认 GC 和其他实现的私有头，不是扩展 API。

于是分层的实际含义是：

```text
Ruby VM / C API
      │  根 gc.c：参数检查、GC 模块方法、Ractor/objspace 选择
      ▼
rb_gc_functions 函数表  ──dlopen──▶  librubygc.default.so / librubygc.mmtk.so
      │                                   │
      └──────── 非 modular：直接调用 ──────┘
```

调用多一层函数指针，换来的是 GC 可以换实现。默认构建没有这层间接调用：`default.c` 被 include 进来，`GC_IMPL_FN` 展开成 `static`，链接器直接内联。

## 3. `GC.config`：运行时开关，不是 `GC::OPTS` 的替代品

3.4 的 NEWS 只记了两条 GC 变化：新增 `GC.config`，以及参数 `rgengc_allow_full_mark`（`doc/NEWS/NEWS-3.4.0.md` 的 GC 段）。很容易顺手写成“`GC.config` 替代了 `GC::OPTS`”，但源码不支持这个说法：

| | v3.3.8 | `e83592ba14` |
| --- | --- | --- |
| `GC::OPTS` | 编译期常量数组，列出 `USE_RGENGC`、`RGENGC_CHECK_MODE` 等 | 仍在，`gc/default/default.c:13713`，内容还是编译选项 |
| 运行时配置 | 没有对应 API | `GC.config` / `GC.config(rgengc_allow_full_mark: ...)` |
| 返回值 | — | `{rgengc_allow_full_mark: true, implementation: "default"}` |

`GC::OPTS` 是“这个 Ruby 编的时候开了哪些开关”，只读；`GC.config` 是“这个 GC 现在怎么跑”，可读可写。两者维度不同。真正的新东西是：3.3 没有常驻的运行时开关能改 major GC 的触发策略，4.x 给了第一个。

默认 GC 的配置结构只有一个字段（`gc/default/default.c:645`）：

```c
struct rb_gc_config {
    bool full_mark;
} gc_config;
```

读写通过两个宏（`gc/default/default.c:1485`、`gc/default/default.c:1486`），对外的哈希键叫 `rgengc_allow_full_mark`：

```c
/* gc/default/default.c:11539 */
rb_hash_aset(hash, sym("rgengc_allow_full_mark"), RBOOL(gc_config_full_mark_val));
```

`implementation` 这个键不是默认 GC 加的，而是公共层在 `gc_config_get` 里补上的；`GC.config` 的 Ruby 包装还把它标成只读，写入会 `ArgumentError`。默认实现的 setter 只认一个键（`gc/default/default.c:11548`），其他键静默忽略；改值之前先 `gc_rest(objspace)`，把进行中的增量标记和惰性清扫跑完。

### 3.1 设成 `false` 到底关了什么

不是“少做一次 major”这么简单，源码里至少有三处后果：

1. **自动触发不再全标记。** `gc_start` 在算出 `do_full_mark` 之后，最后一道判断是 `if (!gc_config_full_mark_val) do_full_mark = FALSE;`（`gc/default/default.c:9031`）。连 `GPR_FLAG_MAJOR_BY_FORCE` 这类“本应强制 major”的原因也会被压掉。
2. **对象不再晋升。** `gc_aging` 开头直接返回（`gc/default/default.c:6419`），age 不再增加，新对象永远是 young。已有的 old 对象仍然是 old，但新对象不会再补进老年代。
3. **显式的 `GC.start`（默认 `full_mark: true`）/ `GC.compact` 仍然全标记。** `rb_gc_impl_start` 会临时把配置改成 `TRUE`，跑完再恢复（`gc/default/default.c:10426`）；`gc_compact` 同样（`gc/default/default.c:13216`）。所以“关掉 full mark”关的是自动路径，不是用户显式要求；`GC.start(full_mark: false)` 则本来就只要 minor。

这也解释了一个容易踩的坑：`GC.config(rgengc_allow_full_mark: false)` 之后，`GC.stat[:major_gc_count]` 可能长期不涨，但某次 `GC.start` 又会做一次全堆标记。看到计数跳变时，先分清是自动触发还是显式调用。

Ractor 吸收堆的路径还留了一条注释（`gc/default/default.c:10358`）：合并过来的页带着源 objspace 的 mark/age 状态，本来要靠下一次 collection 重建视图；注释说可以用 `GC.config(rgengc_allow_full_mark: false)` 绕过这次强制 major，但前提是被吸收的堆在 minor GC 下也能正确工作。这说明 `false` 的影响面已经超出“标记阶段”，会改变跨 objspace 合并后的第一次回收策略。

## 4. `gc/wbcheck`：把写屏障检查做成一个 GC

3.3 用户能用的写屏障检查只有一条路：`GC.verify_internal_consistency`。它遍历堆，对每条父子边检查两个条件：

- 父老、子年轻，但父和子都没有 remembered 位、子也不是 uncollectible → `WB miss (O->Y)`；
- 父是 black、子还是 white，且父不是 wb-unprotected → `WB miss (B->W)`。

问题在于它是**瞬时快照**：只在你调用的那一刻看颜色和代，靠 `remembered_bits` 反推“这条边应该被屏障记录过”。如果一条边是在上次标记之后新加的、父对象又还没变老，它不会报；如果父对象是 wb-unprotected，颜色检查直接跳过。

4.x 的 `gc/wbcheck` 换了一个思路：**不猜，记账**。它本身是一个完整的 GC 实现（`gc/wbcheck/wbcheck.c`，2081 行），用同一套 Modular GC API 挂在 Ruby 下面，堆大小和默认 GC 对齐（`gc/wbcheck/wbcheck.c:81`）。这个文件没有一段统领性的头注释，插桩范围只能从对象信息结构的字段注释读出来（`gc/wbcheck/wbcheck.c:201`、`gc/wbcheck/wbcheck.c:203`），对每个对象维护三样东西：

```text
gc_mark_snapshot        上次快照时这个对象引用谁
writebarrier_children   两次快照之间，写屏障报告过哪些新引用
current_refs            现在实际引用谁
```

验证时比较 `current_refs` 与 `gc_mark_snapshot ∪ writebarrier_children`：出现在 current 里、但两个集合都没有的引用，就是漏掉的屏障（`gc/wbcheck/wbcheck.c:327` 的比较循环，`gc/wbcheck/wbcheck.c:398` 收集 missed）。它不看父对象老不老、黑不黑，只看“这条边有没有被报告过”。

| 行为 | 默认 GC + `GC.verify_internal_consistency`（3.3） | `gc/wbcheck`（4.x） |
| --- | --- | --- |
| 检查对象 | 所有活对象的父子边 | 已建立快照的 wb-protected 对象（`gc/wbcheck/wbcheck.c:740`） |
| 判据 | O->Y 缺少 remembered、B->W 颜色违例 | 当前引用集减去“上次快照 + 屏障记录” |
| 能否发现 young 父对象漏屏障 | 不能（父还不是 old） | 能，只要这条边在两次快照之间出现 |
| 能否发现 wb-unprotected 父对象漏屏障 | 颜色检查跳过 | 也跳过，不验证这类对象 |
| 检查时机 | 手动调用时 | 每次 full GC；可选每次屏障后 |
| 代价 | 一次堆遍历 | 每个对象保存引用集，慢得多 |

它由三个环境变量控制：

| 变量 | 作用 |
| --- | --- |
| `WBCHECK_DEBUG=1` | 打印对象、引用、屏障记录 |
| `WBCHECK_VERIFY_AFTER_WB=1` | 每次写屏障后立刻验证父对象（`gc/wbcheck/wbcheck.c:1031`、`gc/wbcheck/wbcheck.c:1361`） |
| `WBCHECK_WARN_USELESS_WB=1` | 报告“记了屏障但对象已不再引用它”的无效屏障 |

屏障入口本身只做记账（`gc/wbcheck/wbcheck.c:1335`）：如果父对象已有快照，就把 `b` 追加到 `writebarrier_children`（`gc/wbcheck/wbcheck.c:1356`）。到 sweep 边界如果 `missed_write_barrier_parents > 0`，直接 `rb_bug`（`gc/wbcheck/wbcheck.c:316`），错误信息里带父对象和缺失的子对象（`gc/wbcheck/wbcheck.c:294`）。这比 `verify_internal_consistency` 的“发现不一致就 abort”更有指向性：它告诉你哪条边没被报告。

限制也要说清楚：wbcheck 只验证 wb-protected 对象；wb-unprotected 对象只能靠“每轮重扫”来保证正确，wbcheck 不会为它们报告漏屏障。它把 `rb_gc_impl_writebarrier_unprotect` 简化成把 `wb_protected` 置 false（`gc/wbcheck/wbcheck.c:1374` 一带），不模拟默认 GC 的降代和 remembered 集合；而且它自己的分配器、页管理都是为验证服务的，不能拿它的 `GC.stat` 当性能数据。README 的实现列表里也没有它，它是“同一套 extconf 的第三个实现”，不是默认 GC 的一个调试开关。

## 5. 3.4 起能看到的行为差异

NEWS 3.4.0 只明确记了 `GC.config` 和 `rgengc_allow_full_mark`。下面其余几条是在 `e83592ba14` 上能读到的差异，可能落在 3.4 之后的 4.x 开发期，不能都算 3.4.0 的新增。

### 5.1 `GC.config` 带来的运行时切换

见上一节。真正的新能力是“不改环境变量、不重启进程就能关掉自动 major”。代价是关闭后不再晋升，长期存活的新对象会一直留在 young 区被反复扫描，所以文档建议先用 `Process.warmup` 把该晋升的对象推到老年代，再关。

### 5.2 `GC.stat` 的键变了

4.x 的 `enum gc_stat_sym`（`gc/default/default.c:11113`）与 3.3.8 的同一枚举对比，变化如下：

| 变化 | 键 | 依据 |
| --- | --- | --- |
| 新增 | `total_malloc_bytes`、`total_free_bytes` | `gc/default/default.c:11131`、`gc/default/default.c:11132` |
| 新增 | `heap_empty_pages`、`heap_allocatable_bytes` | `gc/default/default.c:11119`、`gc/default/default.c:11120` |
| 新增 | `global_gc_count`、`global_gc_invocation_count` | `gc/default/default.c:11137`、`gc/default/default.c:11138` |
| 新增 | `page_pool_arenas`、`page_pool_arenas_freed`、`page_pool_total_pages`、`page_pool_discarded_pages` | `gc/default/default.c:11158`–`gc/default/default.c:11161` |
| 移除 | `heap_sorted_length`、`heap_allocatable_pages`、`heap_tomb_pages` | 4.x 枚举里已无这些名字 |
| 移除 | `weak_references_count` | 从 `GC.stat` 移到 `GC.latest_gc_info`，见 `gc/default/default.c:11093` |
| 新增参数 | `GC.stat(process: true)` | `rb_gc_impl_stat` 在 objspace 为 NULL 时走 `gc_process_stat`（`gc/default/default.c:11307`） |

`page_pool_*` 和 `heap_tomb_pages` 的替换是同一个架构变化：4.x 把空闲页体放进**全局页池**（`global_objspace->page_pool`，`gc/default/default.c:11273`），不再由每个 objspace 自己维护 tomb 页列表。于是“墓碑页数”这个 per-objspace 指标消失，换成进程级的 arena/pages 计数。

`weak_references_count` 的迁移尤其容易踩：3.3.8 里它同时在 `GC.stat` 和 `GC.latest_gc_info` 里；4.x 只保留后者。旧代码读 `GC.stat[:weak_references_count]` 会得到 `nil`（或按 key 读取时 `ArgumentError`），不是 0。

### 5.3 ZJIT fastpath：GC 把分配器的偏移量交给 JIT

3.3 的 JIT（YJIT）没有 GC 专用的分配内联接口，对象分配仍然落到 C 的分配路径。4.x 为 ZJIT 加了一个接口：GC 把 bump allocator 的关键偏移量填进一个结构体，JIT 生成内联分配代码。

结构体在 `gc/default/zjit_fastpath.h:10`：

```c
struct rb_gc_zjit_default_new_obj_fastpath {
    size_t cursor_offset;                    /* alloc_cursor 在 cache 里的偏移 */
    size_t cursor_end_offset;                /* alloc_cursor_end */
    size_t slot_size;                        /* 这次分配占多少字节 */
    size_t total_allocated_objects_offset;   /* 统计计数器的偏移 */
    VALUE flags;
    VALUE klass;
};
```

默认 GC 在 `rb_gc_impl_zjit_new_obj_fastpath`（`gc/default/default.c:3475`）里算好这些偏移，并写入 `fastpath->kind = RB_GC_ZJIT_FASTPATH_DEFAULT`（`gc/default/default.c:3505`）。ZJIT 侧拿到的就是“读哪个地址、比较哪个地址、写回哪个地址”，生成类似下面的代码：

```text
cursor = load(cache + cursor_offset)
new_cursor = cursor + slot_size
if (new_cursor > load(cache + cursor_end_offset)) goto slow_path
store(cache + cursor_offset, new_cursor)
total_allocated_objects += 1
obj->flags = flags; obj->klass = klass
```

ZJIT 的注释把边界写得很清楚（`zjit/src/codegen/gc_fastpath.rs:68`）：两条内联路径都直接推 bump 指针，不调用 `rb_newobj`，所以不会触发 `NEWOBJ` 内部事件；如果这种 hook 已经启用，就走 C 路径，并安装 patch point 以便之后启用时丢弃这段代码。它实现的是 `ractor_cache_allocate_slot` 的 fast path，不含 `ractor_cache_advance_region` 的中等路径（`zjit/src/codegen/gc_fastpath.rs:160`）。

另一个配套接口是写屏障判定：`rb_gc_impl_zjit_writebarrier_required_offset`（`gc/default/default.c:3515`）返回 `zjit_during_incremental_marking` 的偏移，JIT 可以直接读这个字节决定要不要走屏障慢路径。这说明 4.x 的 GC 接口不只服务于“换 GC”，也服务于“让 JIT 知道 GC 的内部布局”。代价是布局成了 ABI 的一部分：`gc/default/zjit_fastpath.h:19` 用 `RBIMPL_STATIC_ASSERT` 保证结构体能塞进 `union rb_gc_zjit_fastpath_data` 的 19 个 word 里，改字段要同步改断言。

MMTk 有自己的一份 `gc/mmtk/zjit_fastpath.h`（36 行，字段多得多：mutator、bump pointer、obj free buffer、post_alloc 函数指针）。`gc/wbcheck` 则直接返回 `false`，让 ZJIT 退回 C 路径。这就是 Modular GC API 的好处：JIT 不需要知道用的是哪个 GC，只需要读 `kind` 再按对应布局生成代码。

## 6. 行号漂移：按函数名搜，不要按行号搬

最危险的地方不是数字变了，而是 **`gc.c` 这个路径在两边都存在，但内容完全不同**：v3.3.8 的 `gc.c` 是 14470 行的全部实现，`e83592ba14` 的根 `gc.c` 是 7100 行的接口层。同一个行号在两边指向不相干的代码，所以本篇把 4.x 锚点全部写成 `gc/default/default.c:NNNN`。

下表左列是 3.3.8 的行号（纯数字，不是本篇锚点），右列是 4.x 的锚点：

| 函数 | v3.3.8 `gc.c` | `e83592ba14` | 位移 |
| --- | --- | --- | --- |
| `gc_start` | 9498 | `gc/default/default.c:8989` | -509 |
| `gc_marks_start` | 8316 | `gc/default/default.c:8223` | -93 |
| `gc_marks` | 8845 | `gc/default/default.c:8279` | -566 |
| `gc_marks_continue` | 8820 | `gc/default/default.c:8120` | -700 |
| `gc_marks_finish` | 8443 | `gc/default/default.c:7768` | -675 |
| `gc_sweep` | 6246 | `gc/default/default.c:6142` | -104 |
| `gc_mark_set` | 6966 | `gc/default/default.c:6402` | -564 |
| `gc_mark_children` | 7329 | `gc/default/default.c:6708` | -621 |

位移从 -93 到 -700，没有统一偏移量，所以“旧行号加/减一个常数”必然失败。写屏障那组还额外改了名：

```text
v3.3.8  gc.c 9105  rb_gc_writebarrier
4.x     根 gc.c    rb_gc_writebarrier          ← 只是包装，转调函数表
        default.c 8555  rb_gc_impl_writebarrier ← 真正实现
        default.c 8496  gc_writebarrier_generational
        default.c 8533  gc_writebarrier_incremental
```

比行号更隐蔽的是**宏签名**。4.x 支持多 objspace，很多原来读全局 `rb_objspace` 的宏现在要多传一个参数：

```c
/* v3.3.8 */
if (!RVALUE_REMEMBERED(a)) rgengc_remember(objspace, a);

/* 4.x */
if (!RVALUE_REMEMBERED(objspace, a)) rgengc_remember(objspace, a);
```

所以从旧章节抄代码片段时，即使函数名和逻辑都对，宏也需要按新签名改。`gc_marks_continue` 还少了 `rb_size_pool_t *size_pool` 参数（3.3 按 size pool 组织，4.x 改成按 heap/页池），这类变化只能看函数签名，不能看行号。

实际读新源码时用这三条：

```bash
# 1. 按函数定义搜（^ 锚定行首，避免调用点）
rg -n '^gc_marks_finish\(' gc/default/default.c

# 2. 找某个版本里的定义
git grep -n '^gc_marks_finish(' e83592ba14 -- gc/default/default.c

# 3. 生成函数索引，整文件跳转
ctags -x --c-kinds=f gc/default/default.c | rg 'gc_(mark|sweep|start)'
```

顺序应该是“旧章节给函数名 → 在新文件里搜函数名 → 在函数体内按相邻语句定位”，而不是“旧行号 → 新行号”。旧章节里的行号只用于确认“我当时读的是哪一段”，不是跨版本的坐标。

## 7. 自测

1. `GC.config(rgengc_allow_full_mark: false)` 之后调用默认的 `GC.start`，还会做 full mark 吗？
   <details><summary>答案</summary>

   会。默认的 `GC.start` 传入 `full_mark: true`，`rb_gc_impl_start` 在入口把配置临时改成 `TRUE`，跑完恢复（`gc/default/default.c:10426`）；`GC.compact` 也一样（`gc/default/default.c:13216`）。被关掉的是 `gc_start` 里的自动判断（`gc/default/default.c:9031`），不是用户显式发起的回收。`GC.start(full_mark: false)` 是另一回事：它在进入 `gc_start` 之前就把 `GPR_FLAG_FULL_MARK` 清掉了。

   </details>

2. 关掉 full mark 后，为什么新对象不再晋升？这对 `GC.stat` 有什么可见影响？
   <details><summary>答案</summary>

   `gc_aging` 在配置为 false 时直接返回（`gc/default/default.c:6419`），age 不再增加，达不到 `RVALUE_OLD_AGE` 就不会变成 old。已有的老对象仍是老对象，所以堆变成“一批冻结的 old + 永远 young 的新对象”。可见影响是 `old_objects` 不再增长、`major_gc_count` 长期不动，但 young 区可能越来越大，minor GC 的扫描量上升。这也是文档建议先 `Process.warmup` 再关的原因。

   </details>

3. 代码里确实调了 `RB_OBJ_WRITE`，`gc/wbcheck` 还是报 missed write barrier，最可能是什么原因？
   <details><summary>答案</summary>

   传错了父对象或槽位。wbcheck 记的是“父对象 `a` 的引用集变化”：屏障把 `b` 记到 `a` 的 `writebarrier_children`，验证时也只比较 `a` 的 current refs。如果 `a` 不是真正的容器（比如传了 `self`，实际容器是另一个结构体），真正被改的那个对象没有屏障记录，它的 current refs 里会多出一条既不在快照也不在屏障集合的边，于是报错。其次是 `slot` 指向了别的对象：值写进了 B，屏障却记在 A 上，B 仍然会漏。另一种可能是父对象被 `RB_OBJ_WB_UNPROTECT` 了——wbcheck 对 wb-unprotected 对象直接跳过验证（`gc/wbcheck/wbcheck.c:740`），不会报，但默认 GC 会靠每轮重扫兜底。

   </details>

4. 旧章节写 `gc.c` 9048 是 `gc_writebarrier_generational`。在 `e83592ba14` 上该去哪里找？为什么不能直接把行号加一个偏移？
   <details><summary>答案</summary>

   去 `gc/default/default.c:8496`。位移是 -552，但同文件其他函数的位移从 -93 到 -700 不等，没有统一偏移。更根本的原因是根 `gc.c` 从 14470 行的实现变成了 7100 行的接口层，同一个 `gc.c` 行号在两边指向不同代码。正确做法是搜函数名 `^gc_writebarrier_generational\(`，再看它周围的 `NOINLINE` 声明和调用点；如果函数改名了（如 `rb_gc_writebarrier` → `rb_gc_impl_writebarrier`），先在前者里找转调，再进实现。

   </details>

<!-- source-index:begin -->

## 源码索引

对照版本：[`ruby/ruby@e83592ba14cf1a43d097f915c99188aa0e397540`](https://github.com/ruby/ruby/tree/e83592ba14cf1a43d097f915c99188aa0e397540)（4.x 开发分支 e83592ba14）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `gc/extconf_base.rb` | L7、L36 | [查看](https://github.com/ruby/ruby/blob/e83592ba14cf1a43d097f915c99188aa0e397540/gc/extconf_base.rb#L7) |
| `gc/gc.h` | L9 | [查看](https://github.com/ruby/ruby/blob/e83592ba14cf1a43d097f915c99188aa0e397540/gc/gc.h#L9) |
| `gc/default/default.c` | L645、L1485、L1486、L3475、L3505、L3515、L6142、L6402、L6419、L6708、L7768、L8120、L8223、L8279、L8496、L8989、L9031、L10358、L10426、L11093、L11113、L11119、L11120、L11131、L11132、L11137、L11138、L11158、L11161、L11273、L11307、L11548、L13216、L13713 | [查看](https://github.com/ruby/ruby/blob/e83592ba14cf1a43d097f915c99188aa0e397540/gc/default/default.c#L645) |
| `gc/wbcheck/wbcheck.c` | L81、L201、L203、L294、L316、L327、L398、L740、L1031、L1335、L1356、L1361、L1374 | [查看](https://github.com/ruby/ruby/blob/e83592ba14cf1a43d097f915c99188aa0e397540/gc/wbcheck/wbcheck.c#L81) |
| `gc/default/zjit_fastpath.h` | L10、L19 | [查看](https://github.com/ruby/ruby/blob/e83592ba14cf1a43d097f915c99188aa0e397540/gc/default/zjit_fastpath.h#L10) |

<!-- source-index:end -->
