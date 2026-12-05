# 08 · mruby 与 CRuby 差异对照

> 对照前提：**mruby 4.1.0-dev**（commit `f601369`，本机 `~/src/mruby`，默认 `default.gembox` 构建）与 **CRuby 4.0.3**（本机 rbenv）。所有尺寸、字节码、能力、耗时都是两台同一台机器上的实测，命令附在每节末尾，换机器数字会变但量级关系稳定。

这篇不重复前七章的机制细节，只回答一个问题：**把 mruby 当 Ruby 用时，哪些地方不一样，为什么。**

---

## 1. 定位：一个库 vs 一个平台

| | mruby | CRuby |
|---|---|---|
| 交付物 | `libmruby.a` + 头文件，链进宿主；`mrbc` 产出 `.mrb` | `ruby` + `libruby.so` + RubyGems |
| 运行单元 | `mrb_state`，**同进程可多个**互不干扰 | 一进程一 VM（MVM 已废弃） |
| 装什么 | **编译期** gembox 决定 | 运行期 `gem install` / `require` |
| 裁剪 | `MRB_NO_FLOAT` / `MRB_NO_STDIO` / `MRB_32BIT` / 裸机 `hw-*` | 面向 POSIX/Win/macOS |
| 体积（本机未 strip 的调试构建） | `bin/mruby` 11.1 MB、`libmruby.a` 15.5 MB | `bin/ruby` 233 KB（动态链接 libruby） |

目标不同决定一切：mruby 要"**可预测**"（启动、内存峰值、代码体积都能算），CRuby 要"**够用且快**"（生态、JIT、并发、调试工具）。

---

## 2. 前端与字节码

### 2.1 前端

| | mruby | CRuby |
|---|---|---|
| 解析器 | **Prism**（4.x 起；`parse.y` + `mrb_ast_node` 已退场） | `parse.y` + lrama，3.4 起可 `--parser=prism` |
| AST 寿命 | 解析 → codegen → `mrc_prism_release_tree()`，编译器内部 | 编译期，`RubyVM::AbstractSyntaxTree` 可窥视 |
| 错误 | Prism 诊断 → `error_buffer[10]` → `SyntaxError`（无行列对象） | 完整位置 + `SyntaxError#path/line` |

⚠️ 一个常见误解：**两边"都用 Prism"只共享解析器**，AST 到字节码的路径完全不同。

### 2.2 字节码

| | mruby | CRuby |
|---|---|---|
| 模型 | **寄存器机**（`regs[a]`，第二个操作数隐含 `a+1`） | **栈机**（push/pop） |
| 指令数 | 119 条（`include/mruby/ops.h`） | 248 个名字（Ruby 4.0.3 `RubyVM::INSTRUCTION_NAMES.size`） |
| 编码 | 1~6 字节变长，8 位寄存器 + `EXT1/2/3` 加宽 | 定长 8 字节 |
| 跳转 | `int16` 偏移 + iseq 内链表回填 | 定长 + label 链表，无 32KB 限制 |
| 参数 | `OP_ENTER` 在**被调方**搬运 | 调用方准备，`iseq` 带参数元信息 |
| 预编译 | `mrbc` → `.mrb`（RITE），一等公民 | `iseq.to_binary`（bootsnap 之类） |

同一段程序 `a = 1; b = 2; c = a + b; puts c`：

```
mruby: 10 条指令 / ilen = 25 字节
  000 LOADI_1 R1 / 002 LOADI_2 R2 / 004 MOVE R4 R1 / 007 MOVE R5 R2 /
  010 ADD R4 (R5) / 012 MOVE R3 R4 / 015 MOVE R5 R3 / 018 SSEND R4 :puts n=1 /
  022 RETURN R4 / 024 STOP

CRuby: 12 条指令 / ≈96 字节（12 × 8）
  0000 putobject_INT2FIX_1_   0001 setlocal_WC_0 a
  0003 putobject 2            0005 setlocal_WC_0 b
  0007 getlocal_WC_0 a        0009 getlocal_WC_0 b
  0011 opt_plus               0013 setlocal_WC_0 c
  0015 putself                0016 getlocal_WC_0 c
  0018 opt_send_without_block 0020 leave
```

mruby 少两条是因为寄存器式不需要 `putself`（`self` 常驻 `R0`）也不需要 `leave`（`OP_RETURN` 就是退出）。

---

## 3. 执行栈模型

| | mruby | CRuby |
|---|---|---|
| Ruby 方法调用 | 换 `irep`/`pc` 后 `JUMP`，**不消耗 C 栈** | 在同一 `mrb_vm_exec` 等价循环里换帧 |
| 栈结构 | **1 个 value stack**（`mrb_value[]`）+ **1 个 callinfo 数组**（48B/帧）+ C 栈 | VM stack（控制帧 + 操作数混排）+ machine stack |
| 帧信息 | 独立 `mrb_callinfo`，`stack` 指针指进 value stack | `rb_control_frame_t` 在 VM stack 上 |
| fiber | 换整个 `mrb_context`（含自己的两个数组） | 换 machine stack/VM stack |
| 深度上限 | `MRB_CALL_LEVEL_MAX = 512`（ASAN 64） | 依 `vm_stack_size` / machine stack |

**所以"mruby 是双栈"是误读**：是"一栈（值）+ 一阵列（帧）+ C 栈"，没有"操作数栈 vs 调用栈"的分离。

---

## 4. 对象与 GC

### 4.1 尺寸（本机 `sizeof` 实测）

| 结构 | mruby | 备注 |
|---|---|---|
| `mrb_value` | **8 B** | word boxing：nil/true/false/Fixnum/Symbol/Float 内联 |
| `RBasic` | 16 B | 字段 12 B（`c` 8 + `tt:8`/`gc_color:3`/`frozen:1`/`flags:20` 共 4），对齐后 16 |
| `RObject` | **24 B** | 头 + `iv` 指针 |
| `RClass` / `RHash` / `RString` / `RArray` / `RProc` | **40 B** | 头 + 3 指针量级字段 |
| `mrb_callinfo` | 48 B | 帧描述符 |
| `mrb_irep` | 72 B | 编译单元头 |

CRuby 4.0.3（`ObjectSpace.memsize_of`）：`Object.new` **40 B**、`{}` **160 B**、`[]` **40 B**、`"x"` **40 B**。

### 4.2 GC

| | mruby | CRuby |
|---|---|---|
| 标记 | 三色 + 显式灰栈（溢出退化） | 三色 + 增量标记 |
| 分代 | **有**：minor 只扫 young，major 增量进行（`src/gc.c:166` 注释） | 有（WB 保护的 minor/major） |
| 清扫 | freelist + 页（页全空才归还） | 分代 + **压缩**（`GC.compact`） |
| 步进驱动 | 分配债务（`gc_debt`）+ 可选 scheduler 驱动 | 分配阈值 + 后台线程 |
| 根 | globals、符号表、整个 value stack、callinfo、arena | 类似 + machine stack 保守扫描 |
| `GC.stat` | 子集：`[:debt, :live, :full, :generational, :step_limit, …]` | 全量字段 |
| `GC.compact` | ❌ | ✅ |

---

## 5. 数据结构对照

| 机制 | mruby | CRuby |
|---|---|---|
| 方法查找 | 分层 `mrb_mt_tbl`（ROM 层 + COW 顶层）+ 2-way 直接映射缓存（256 槽） | `st_table` + inline cache + `rb_callcache` |
| 方法注册 | `mrb_define_method_raw` 唯一入口 | `rb_add_method` / `rb_define_method` |
| 常量存储 | **类对象的 `iv` 表**（有序 sym 数组 + 无分支二分） | 独立 `const_tbl`（`st_table`） |
| 常量缓存 | 每 state 64 项，key = `(irep, sym)` | 每 ISeq global constant cache |
| 实例变量 | shape（隐藏类，≤128）→ 超限退回 `iv_tbl` | shape + iv 表 |
| `Hash` | 插入序数组（EA）+ 位压缩索引桶（IB），≤16 项线性 | `st_table` |
| 符号 | presym / ≤4 字符内联打包 / 差值链 | `rb_id_table` + 固定符号表 |
| 内部哈希 | `khash.h`（单块内存，2bit/桶 flags，二次探测，87.5% 装载） | `st_table`（开放寻址） |

---

## 6. 能力矩阵（本机实测）

`mruby` 列为默认 gembox 构建；`CRuby` 列区分「核心」与「stdlib 需 require」。

| 能力 | mruby | CRuby |
|---|---|---|
| `Struct` / `Set` / `Time` / `Regexp` / `Rational` / `Complex` | ✅（gem，默认已含） | ✅ |
| `Fiber` / `Enumerator` / `Enumerator::Lazy` | ✅ | ✅ |
| `ObjectSpace.each_object` | ✅（部分） | ✅ |
| `eval` / `binding` | ✅（`mruby-eval` / `mruby-binding`） | ✅ |
| `method(:x).source_location` | ✅ | ✅ |
| `autoload` | ✅（常量槽哨兵） | ✅ |
| `case/in` 模式匹配 | ✅ | ✅ |
| `Refinement` | ❌（`MRB_USE_REFINEMENTS` 默认未开，`refine` 不存在） | ✅ |
| `Thread` | ⚠️ **空壳**：`Thread.instance_methods(false) == []` | ✅ |
| 真并发 | 协作式 `mruby-task` / `mruby-task-thread`（可选） | Thread / Ractor + GVL |
| `Ractor` | ❌ | ✅ |
| `TracePoint` | ❌ | ✅ |
| `RubyVM`（`InstructionSequence` 等） | ❌（用 `mrbc -v` / irep dump 替代） | ✅ |
| `GC.compact` | ❌ | ✅ |
| `Marshal` | ❌（有 RITE/`.mrb`，但不是 `Marshal` 格式） | ✅ |
| `JSON` / `YAML` / `Date` / `SecureRandom` / `Digest` | ❌ | ✅（stdlib，需 `require`） |
| `require` / RubyGems | ❌（编译期 gembox 取代） | ✅ |
| `Encoding` / `String#encode` / `force_encoding` | ❌（`mruby-encoding` 可选，默认未含） | ✅ |
| `Kernel#system` | ❌（`fork`/`exec`/backtick 有） | ✅ |
| `__dir__` | ❌（`__FILE__` 有） | ✅ |
| `Dir` / `File` / `IO` / `ENV` / `Socket` / `Signal` / `Process` | ✅（gem） | ✅ |
| `Integer` 任意精度 | ✅（`mruby-bigint`；未编入则溢出抛 `RangeError: integer overflow`） | ✅ |
| 冻结字符串字面量 | ❌（`"abc".frozen? == false`，无 `# frozen_string_literal`） | ✅（3.x 起默认冻结） |

测法：`defined?(X)` / `respond_to?(m, true)` / 直接调用，mruby 与 `ruby --disable-gems` 各跑一遍同一脚本。

---

## 7. 语义差异清单（迁移时最容易踩）

| 语义 | mruby | CRuby |
|---|---|---|
| 整数溢出 | 有 bigint 就升；没编则 `RangeError`（`src/vm.c:4627`） | 自动 Bigint |
| 关键字参数 | 支持 `**kw` / `**nil`，但边界（如 `Hash` 自动转 kw）与 3.x 不同 | 长期演进后的完整语义 |
| 冻结字符串 | 字面量不冻结 | 3.0+ 默认冻结（magic comment 可关） |
| 错误信息 | Prism 文案 + 简化 backtrace，无 `did_you_mean` | 完整位置 + 建议 |
| `super` 与 `alias` | `MRB_PROC_ALIAS` + `e.target_class` 修正起点 | 类似机制 |
| `Thread` | 空壳类 | 真线程 + GVL |
| `Encoding` | 无（字符串是字节序列 + 可选编码 gem） | 完整 |
| `$!` / `$~` | 有（`svars` 独立数组） | 有 |
| `fork` | 有（`mruby-process`），但无 `system` | 有 |
| `Exception#backtrace` | 有，格式简化 | 有 |
| 顶层 `main` 对象 | `mrb->top_self`，`inspect` 打印 `main` | `main` |

---

## 8. 工具链

| | mruby | CRuby |
|---|---|---|
| 交互 | `mirb` | `irb` |
| 调试 | `mrdb`（`mruby-bin-debugger`） | `debug` / `rdbg` |
| 字节码 | `mrbc -v`（AST+irep dump）、`--no-optimize`、`--no-ext-ops` | `RubyVM::InstructionSequence#disasm` |
| 预编译 | `mrbc` + `mruby-strip` | `iseq.to_binary` |
| 包管理 | gembox（`build_config.rb`） | RubyGems / Bundler |
| 文档 | `mrdoc`（可选） | RDoc / ri |

---

## 9. 性能（本机粗测）

| 项 | mruby | CRuby 4.0.3 |
|---|---|---|
| 空程序启动 | **1 ms** | 50 ms（`--disable-gems`） |
| `while` 累加 3,000,000 次 | **0.071 s** | 0.103 s（无 JIT） |
| 峰值 RSS（最小程序） | **4.6 MB** | 14.7 MB |
| `bin/mruby` 体积 | 11.1 MB（未 strip，含 Prism + 全部默认 gem） | 233 KB（动态链接 libruby） |

结论：**启动与内存 mruby 明显占优**；紧循环这类纯整数解释执行两者同量级（mruby 的寄存器式省掉了栈操作，CRuby 开 YJIT 后会反超）。体积对比要注意 mruby 这边是未 strip 的调试构建。

---

## 10. CRuby 代码迁到 mruby 的检查表

1. **删掉 `require`**：改到 `build_config.rb` 里加 gem；没有对应 gem 的功能要自己写或找替代
2. **`Thread` 别用**：改成单线程 + Fiber，或引入 `mruby-task` 的协作式调度
3. **`Encoding` 相关全部去掉**：`force_encoding` / `encode` 在默认构建里不存在
4. **`Marshal` / `JSON` / `YAML` / `Date`**：换成自定义序列化（RITE 不适合做数据格式）或自带解析器
5. **字符串别依赖冻结**：`# frozen_string_literal` 是空操作，`String` 键进 Hash 时会**被 dup 并冻结**（这是 Hash 的实现行为）
6. **整数溢出要显式处理**：要么编入 `mruby-bigint`，要么接受 `RangeError`
7. **`Refinement` 用不了**：改用显式模块或包装类
8. **错误信息别解析**：backtrace 与 message 格式都比 CRuby 简
9. **`system` 不可用**：用 `Process.fork/exec` 或宿主提供的 C 接口
10. **依赖 `GC.compact` / `ObjectSpace` 细节的代码**：删掉，mruby 无压缩、`ObjectSpace` 只实现子集

---

## 11. 源码索引：想看某个机制该读哪

| 想读什么 | mruby | CRuby |
|---|---|---|
| 类与单例类 | `src/class.c:355`、`:5655` | `object.c`、`class.c` |
| 方法表与查找 | `src/class.c:1174`、`:3562` | `vm_method.c`、`vm_insnhelper.c` |
| 常量 | `src/variable.c:1543`、`:2006` | `variable.c` |
| Hash | `src/hash.c`（EA/IB） | `hash.c`（`st_table` 在 `st.c`） |
| 字节码定义 | `include/mruby/ops.h`、`opcode.h` | `insns.def`、`iseq.c` |
| 代码生成 | `mrbgems/mruby-compiler/src/codegen.c` | `compile.c` |
| VM 主循环 | `src/vm.c:3543` | `vm_exec.c`、`vm_insnhelper.c` |
| 对象分配与 GC | `src/gc.c:827`、`:948` | `gc.c`、`gc/default.c` |
| 解析器 | `mrbgems/mruby-compiler/lib/prism/` | `parse.y` / `prism/` |

---

## 12. 自查清单

1. 为什么说 mruby 的"双栈"是误读？三个栈分别是什么？
2. 同一段 Ruby，mruby 的字节码为什么通常比 YARV 短？
3. mruby 有没有分代 GC？它和 CRuby 的差别在"压缩"还是"分代"？
4. `Thread.new` 在默认 mruby 构建里能做什么？
5. 哪三件事在 mruby 里**必须**在编译期决定，而 CRuby 是运行期决定？
6. 从 CRuby 迁移代码时，`String` 相关的两个坑是什么？

上一章：[07 · 常量与哈希表](./07-constants-hash.md) ｜ 返回：[目录](./README.md)

<!-- source-index:begin -->

## 源码索引

对照版本：[`mruby/mruby@f601369`](https://github.com/mruby/mruby/tree/f601369)（mruby 4.1.0-dev）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `src/gc.c` | L166、L827 | [查看](https://github.com/mruby/mruby/blob/f601369/src/gc.c#L166) |
| `src/vm.c` | L3543、L4627 | [查看](https://github.com/mruby/mruby/blob/f601369/src/vm.c#L3543) |
| `src/class.c` | L355、L1174 | [查看](https://github.com/mruby/mruby/blob/f601369/src/class.c#L355) |
| `src/variable.c` | L1543 | [查看](https://github.com/mruby/mruby/blob/f601369/src/variable.c#L1543) |

<!-- source-index:end -->
