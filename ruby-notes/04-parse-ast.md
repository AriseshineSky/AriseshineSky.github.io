# 04 · 解析与 AST：Prism 接管之后

> 对照 mruby **4.1.0-dev**（commit `f601369`）。行号以该版本为准。

结论先说：**这一版 mruby 没有自己的 AST 了。** 前端换成了 [Prism](https://github.com/ruby/prism)，AST 是 Prism 的 `pm_node`（C 结构体 + arena），mruby 侧只在 codegen 时读它，读完立即释放；`mrb_parser_state` 退化成一个**兼容壳**，它的 `tree` 字段存的其实是**编译产物 irep**，不是语法树。

老版本（3.x 及以前）是 `parse.y` + lrama + `include/mruby/compile.h` 里那套 `mrb_ast_node` 链表；`mrb_ast_node` 这个类型名还留着，但已无实际用途。

---

## 1. 调用链

```
mrb_load_string(src)
  └─ mrb_parse_nstring(mrb, s, len, c)                 mruby_compat.c:491
       └─ parse_source(mrb, s, len, c)                 mruby_compat.c:241
            └─ parse_into(p, s, len, c)                mruby_compat.c:191
                 ├─ mrc_ccontext_new(mrb)              ← 编译器上下文（mrc_ccontext）
                 ├─ copy_context_to_mrc(mc, c)         ← 继承 filename/lineno/options
                 └─ mrc_load_string_cxt(mc, &src, len) compile.c:493
                      ├─ mrc_parse_string_cxt(...)     compile.c:481
                      │    ├─ mrc_pm_parser_init(...)  compile.c:224   ← pm_parser_init
                      │    └─ mrc_pm_parse(...)        compile.c:247   ← pm_parse → pm_node*
                      ├─ mrc_load_exec(c, ast)         compile.c:16
                      │    ├─ 诊断搬进 mrc_diagnostic_list
                      │    ├─ mrc_generate_code(c, ast)   ← codegen（见 05）
                      │    └─ 可选 mrc_codedump_all
                      └─ mrc_prism_release_tree(c, ast)  compile.c:293  ← AST 到此销毁
```

一次 `mrb_load_string` 里，**解析 + 代码生成是连在一起做完的**（都在 `mrc_load_string_cxt` 内），所以"拿 AST 出来看看再做点别的"这条路在 mruby 里不存在——除了 `mrbc` 的调试开关。

---

## 2. `mrb_parser_state`：只剩壳

```c
/* include/mruby/compile.h:86 */
struct mrb_parser_state {
  mrb_state *mrb;
  mempool *pool;
  mrb_ast_node *cells;          /* 遗留：老 AST 的 arena */
  const char *s, *send;         /* 源码指针（不是 token 流） */
  ...
  mrb_ast_node *locals;         /* 顶层局部变量（兼容用） */
  ...
  void *ylval;                  /* 实际存的是 mrc_ccontext* */
  size_t nerr, nwarn;
  mrb_ast_node *tree;           /* ❗实际存的是 mrc_irep*，见下 */
  ...
  const struct RProc *upper;
  struct mrb_parser_message error_buffer[10];   /* 前 10 条错误 */
  struct mrb_parser_message warn_buffer[10];
  mrb_sym* filename_table;
  uint16_t filename_table_length, current_filename_index;
  uint16_t prev_file_lineno;
};
```

`parse_into` 里那句类型转换是理解这套兼容层的关键：

```c
/* mrbgems/mruby-compiler/src/mruby_compat.c:209（节选） */
parse_source = source;
irep = mrc_load_string_cxt(mc, &parse_source, len);   /* 解析 + codegen 一起完成 */
p->tree = (mrb_ast_node*)irep;                        /* ← tree 是 irep */
update_context_locals_from_irep(mrb, c, mc, irep);
copy_diagnostics_to_parser(mrb, p, mc);               /* 诊断 → error_buffer */
```

于是老代码 `p->tree` 看着像 AST，实际是 `mrc_irep`；`mrb_generate_code()`（`mruby_compat.c:566`）只是把它 dump 再 reload 成 `mrb_irep`（见 05 §7）。

---

## 3. Prism 怎么干活

```c
/* mrbgems/mruby-compiler/src/compile.c:224 */
mrc_pm_parser_init(mrc_parser_state *p, uint8_t **source, size_t size, mrc_ccontext *cc)
{
  pm_parser_init(&cc->node_arena, p, *source, size, cc->options);   /* ① */
  pm_parser_lex_callback_set(p, partial_hook, cc);                  /* ② */
}

/* compile.c:247 */
mrc_node *
mrc_pm_parse(mrc_ccontext *cc)
{
  mrc_node *node = pm_parse(cc->p);                                 /* ③ */
  ...
}
```

- **① arena 分配**：AST 节点从 `cc->node_arena` 批量分配，`pm_parser_cleanup` 一次性回收。没有逐个 `free`，也**不占 mruby 堆**——语法树不参与 GC
- **② lex 回调**：`partial_hook` 让宿主在词法阶段介入。mruby 用它做**增量 REPL**（`mrc_ccontext.partial_hook`，配合 `mrc_ccontext_partial_hook()`），`mirb` / PICO-IRB 靠它判断"这行还没写完"
- **③ 递归下降 + Pratt**：Prism 是手写递归下降（不是 yacc），错误恢复与位置信息（`pm_location_t`）都比老 lrama 版精确

另外有一个针对 C 栈的保护（`compile.c:83`）：Prism 自己只对**表达式**深度设限，对模式匹配（pattern）嵌套不设，于是 mruby 在 lexer 回调里额外数括号，超过 `PRISM_DEPTH_MAXIMUM` 就把 token 改成 EOF 让 Prism 自然停下——否则深层嵌套的 pattern 会把 C 栈打爆。

### 观察 AST 的两种办法

```bash
# 1) mrbc -v 会设 c->dump_ast = c->dump_result = TRUE（mrbc.c:299）
#    但 AST 美化打印需要编译时打开 MRC_DUMP_PRETTY；默认构建只有 irep dump
build/host/bin/mrbc -v -o /dev/null foo.rb

# 2) 直接用 Prism 的 C API（在 mrbgems/mruby-compiler/lib/prism 里）
#    pm_parse() 出来的 pm_node* 可以自己遍历，节点布局见 prism.h / ast.h
```

---

## 4. 诊断：从 `pm_diagnostic_t` 到 `SyntaxError`

```c
/* compile.c:16（节选） */
mrc_load_exec(mrc_ccontext *c, mrc_node *ast)
{
  if (0 < pm_parser_errors_size(c->p)) {
    const pm_diagnostic_t *e = pm_parser_errors_first(c->p);
    while (e) {
      mrc_diagnostic_list_append(c, c->p->start + pm_diagnostic_location(e).start,
                                 pm_diagnostic_message(e), MRC_PARSER_ERROR);
      e = pm_diagnostic_next(e);
    }
    return NULL;                 /* 有错就不产 irep */
  }
  ...
  irep = mrc_generate_code(c, ast);
}
```

三级搬运：

1. Prism 的 `pm_diagnostic_t`（消息 + 位置）
2. → `mrc_diagnostic_list`（编译器侧列表，`mrc_diagnostic.c`）
3. → `mrb_parser_state.error_buffer[10]`（`copy_diagnostics_to_parser`），最后被 `mrb_load_exec`（`mruby_compat.c:596`）翻译成 `SyntaxError` 异常

所以 `rescue SyntaxError => e; e.message` 拿到的是 Prism 的原文（英文），位置信息在 `mrb_parser_state` 里，Ruby 层看不到行列号——这是 mruby 与 CRuby 的一个可见差距。

---

## 5. 多文件与文件名表

`mrbc a.rb b.rb -o out.mrb` 需要把多个文件拼成一段源码，同时保留"每段来自哪个文件"：

- `read_input_files()`（`compile.c:400` 附近）按 `c->filename_table[]` 依次读入并拼接，每段记录 `start` 偏移
- `codegen()` 每次进入新节点时会比较 `filename_table[i+1].start <= node->location.start`，命中就切 `s->filename_index`，并把上一段的行号表写进 `irep->debug_info`（`codegen.c:5195`）
- `local variable names` 与 `catch handlers` 都挂在 irep 上（`irep->lv` / `clen`），`mrbc -v` 能打出来

---

## 6. 与 CRuby、老 mruby 的对照

| | 老 mruby（≤3.x） | 本版 mruby（4.x） | CRuby |
|---|---|---|---|
| 语法分析 | `parse.y` + lrama（LALR） | **Prism 递归下降** | `parse.y` + lrama（3.4 起可选 Prism） |
| AST | 自建 `node` + `mrb_ast_node` 链表 | Prism `pm_node`（arena） | `NODE` + `rb_ast_t` |
| AST 生命周期 | 编译期 | 编译期（codegen 后立刻 `mrc_prism_release_tree`） | 编译期 |
| AST 可扩展 | 改 `parse.y` | 改 Prism（上游 C 源码） | `parse.y` / Prism |
| 错误信息 | 自建 `error_buffer` | Prism 诊断 + 同上 | `SyntaxError` 带完整位置 |
| 增量解析 | `partial_hook` | `partial_hook`（Prism lex 回调） | `Ripper` / Prism |

**代价**：mruby 再也无法用很小的 `parse.y` 换语法；Prism 是几万行的 C，`mrbc` 体积明显变大（这也是老 mruby 用户的一个实际关切）。**收益**：语法与 CRuby 对齐（`it`、pattern matching、`...` 等都跟得上），错误信息质量提升，且前端可以独立测试。

## 7. 自查清单

1. `mrb_parser_state.tree` 里到底是什么？为什么这么设计？
2. AST 占用的是 mruby 堆还是 arena？谁负责释放？
3. 语法错误怎样从 Prism 变成 `SyntaxError`？中间经过哪三层结构？
4. `partial_hook` 在哪一层被调用，mruby 用它做什么？
5. 为什么 `mrbc a.rb b.rb` 需要 `filename_table`，它和 `irep->debug_info` 什么关系？
6. Prism 的深度限制留了什么洞，mruby 怎么补的？

下一章：[05 · 代码生成与字节码](./05-codegen-bytecode.md)

<!-- source-index:begin -->

## 源码索引

对照版本：[`mruby/mruby@f601369`](https://github.com/mruby/mruby/tree/f601369)（mruby 4.1.0-dev）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `mrbgems/mruby-compiler/src/mruby_compat.c` | L566、L596 | [查看](https://github.com/mruby/mruby/blob/f601369/mrbgems/mruby-compiler/src/mruby_compat.c#L566) |
| `mrbgems/mruby-compiler/src/compile.c` | L83、L400 | [查看](https://github.com/mruby/mruby/blob/f601369/mrbgems/mruby-compiler/src/compile.c#L83) |
| `mrbgems/mruby-compiler/src/codegen.c` | L5195 | [查看](https://github.com/mruby/mruby/blob/f601369/mrbgems/mruby-compiler/src/codegen.c#L5195) |

<!-- source-index:end -->
