---
title: "mruby 与 CRuby 的 8 个大区别"
date: 2026-12-03 14:00:00 -0600
categories: [ruby, mruby]
tags: [ruby, mruby, cruby, comparison, vm, gc, bytecode]
description: >-
  同一门语言，两种实现：mruby 4.1.0-dev 与 CRuby 4.0.3 在交付形态、字节码模型、
  栈结构、对象尺寸、GC、标准库、并发与调试工具上的实测差异，附迁移检查表。
---

> 对照版本：**mruby 4.1.0-dev**（commit `f601369`，默认 gembox 构建）与 **CRuby 4.0.3**（rbenv）。文中所有尺寸、字节码、耗时均为同机实测。
> 完整版（含源码索引）见 [`ruby-notes/08-mruby-vs-cruby.md`](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-notes/08-mruby-vs-cruby.md)，专栏导航：[Ruby 源码研究](/learning/ruby/)。

同一个语言规范，两个实现走了很远的两条路。下面按"影响最大"排序。

## 1. 交付形态：库 vs 平台

| | mruby | CRuby |
|---|---|---|
| 交付 | `libmruby.a` + 头文件，链进宿主 | `ruby` + `libruby.so` + RubyGems |
| 装什么 | **编译期** gembox 决定 | 运行期 `gem install` |
| 运行单元 | `mrb_state`，**同进程可多个** | 一进程一 VM |
| 裁剪 | `MRB_NO_FLOAT` / `MRB_NO_STDIO` / `MRB_32BIT` / 裸机 | 面向 POSIX/Win/macOS |

这条决定了后面所有差异：mruby 要"可预测"（启动、内存、体积能算），CRuby 要"够用且快"（生态、JIT、工具）。

## 2. 字节码模型：寄存器机 vs 栈机

| | mruby | CRuby |
|---|---|---|
| 模型 | 寄存器机（`regs[a]`，第二操作数隐含 `a+1`） | 栈机（push/pop） |
| 指令数 | **119** 条 | **248** 个名字（4.0.3） |
| 编码 | 1~6 字节变长 + `EXT1/2/3` 加宽 | 定长 8 字节 |
| 跳转 | `int16` + iseq 内链表回填 | 定长 + label 链，无 32KB 限制 |

`a = 1; b = 2; c = a + b; puts c`：

```
mruby：10 条 / 25 字节
LOADI_1 R1 / LOADI_2 R2 / MOVE R4 R1 / MOVE R5 R2 / ADD R4 (R5)
MOVE R3 R4 / MOVE R5 R3 / SSEND R4 :puts n=1 / RETURN R4 / STOP

CRuby：12 条 / ≈96 字节
putobject_INT2FIX_1_ / setlocal a / putobject 2 / setlocal b /
getlocal a / getlocal b / opt_plus / setlocal c / putself / getlocal c /
opt_send_without_block / leave
```

mruby 少两条：`self` 常驻 `R0`（不需要 `putself`），`OP_RETURN` 直接退出（不需要 `leave`）。

## 3. 栈结构：一栈一帧数组 vs VM stack

```
mruby：① value stack（mrb_value[]，寄存器就在这） + ② callinfo 数组（48B/帧） + ③ C 栈
CRuby：VM stack（控制帧 + 操作数混排） + machine stack
```

关键差别：**mruby 的 Ruby 方法调用不消耗 C 栈**——`OP_SEND` 发现是 Ruby 方法时只换 `irep`/`pc` 然后 `JUMP`。所以"mruby 是双栈"是误读，它是"一栈 + 一阵列 + C 栈"。

## 4. 对象尺寸：8 / 24 / 40 vs 40

| 结构 | mruby（`sizeof` 实测） | CRuby（`ObjectSpace.memsize_of`） |
|---|---|---|
| 值 | `mrb_value` **8 B**（word boxing，nil/整数/符号/浮点内联） | `VALUE` 8 B |
| 普通对象 | `RObject` **24 B** | `Object.new` **40 B** |
| 类/字符串/数组/TypedData | `RClass`/`RString`/`RArray`/`RProc` **40 B** | 40~160 B 视内容 |
| Hash | `RHash` **40 B** + EA/IB | `{}` **160 B** |
| 帧描述符 | `mrb_callinfo` 48 B | `rb_control_frame_t` 在 VM stack 上 |

mruby 的对象头只有 12 字节字段（`c` 8 + `tt:8`/`gc_color:3`/`frozen:1`/`flags:20` 共 4），`sizeof(RBasic)` 因对齐才是 16。

## 5. GC：都有分代，差别在压缩

| | mruby | CRuby |
|---|---|---|
| 标记 | 三色 + 显式灰栈 | 三色 + 增量标记 |
| 分代 | **有**（minor 只扫 young，major 增量） | 有 |
| 清扫 | freelist + 页 | 分代 + **压缩**（`GC.compact`） |
| 步进 | 分配债务 `gc_debt` | 分配阈值 + 后台线程 |
| `GC.compact` | ❌ | ✅ |

纠正一个流传的说法："mruby 没有分代 GC"是错的——它只是没有**压缩**，并且 major 是增量做的。

## 6. 数据结构：有序数组 + 位压缩桶 vs st_table

| 机制 | mruby | CRuby |
|---|---|---|
| 方法查找 | 分层方法表（ROM/COW）+ 2-way 缓存 | `st_table` + inline cache |
| 常量 | 存在类的 `iv` 表里（有序 sym 数组 + 无分支二分） | 独立 `const_tbl` |
| 常量缓存 | 每 state 64 项，key = `(irep, sym)` | 每 ISeq global constant cache |
| `Hash` | 插入序数组 + 位压缩索引桶（≤16 项线性） | `st_table` |
| 符号 | presym / ≤4 字符内联 / 差值链 | `rb_id_table` |

## 7. 标准库与并发：能力矩阵（实测）

| 能力 | mruby（默认 gembox） | CRuby |
|---|---|---|
| Struct / Set / Time / Regexp / Rational / Complex | ✅ | ✅ |
| Fiber / Enumerator / Lazy | ✅ | ✅ |
| eval / binding | ✅ | ✅ |
| 模式匹配 `case/in` | ✅ | ✅ |
| Refinement | ❌（默认未开） | ✅ |
| **Thread** | ⚠️ 空壳（`instance_methods(false) == []`） | ✅ |
| Ractor / TracePoint / RubyVM | ❌ | ✅ |
| Marshal | ❌ | ✅ |
| JSON / YAML / Date / SecureRandom | ❌ | ✅（stdlib） |
| require / RubyGems | ❌（编译期 gembox） | ✅ |
| Encoding / `String#encode` | ❌（可选 gem） | ✅ |
| `Kernel#system` | ❌（`fork`/backtick 有） | ✅ |
| 冻结字符串字面量 | ❌ | ✅（3.0+ 默认） |

## 8. 性能：启动与内存 mruby 赢，热路径看 JIT

| 项 | mruby | CRuby 4.0.3 |
|---|---|---|
| 空程序启动 | **1 ms** | 50 ms（`--disable-gems`） |
| `while` 累加 3e6 | **0.071 s** | 0.103 s（无 JIT） |
| 峰值 RSS | **4.6 MB** | 14.7 MB |

紧循环这种纯整数解释执行两者同量级（mruby 的寄存器式省了栈操作）；CRuby 开 YJIT 后会反超。启动与内存则是数量级差距——这就是 mruby 用在嵌入式的原因。

## 9. 从 CRuby 迁到 mruby 的检查表

1. **删掉 `require`**：改到 `build_config.rb` 加 gem
2. **`Thread` 别用**：单线程 + Fiber，或 `mruby-task` 协作式调度
3. **Encoding 相关去掉**：`force_encoding`/`encode` 默认不存在
4. **Marshal/JSON/YAML/Date 换成自定义序列化**
5. **别依赖字符串冻结**：字面量不冻结；但 `String` 作为 Hash 键会被 **dup 并冻结**（实现行为）
6. **整数溢出显式处理**：编入 `mruby-bigint`，否则 `RangeError`
7. **Refinement 用不了**：改显式模块或包装类
8. **别解析错误信息**：backtrace 与 message 都比 CRuby 简
9. **`system` 不可用**：用 `fork`/`exec` 或宿主 C 接口
10. **不要依赖 `GC.compact` 与 `ObjectSpace` 细节**

## 小结

| 一句话 | mruby | CRuby |
|---|---|---|
| 它是什么 | 可嵌入的 Ruby 子集实现 | 完整 Ruby 平台 |
| 强在哪 | 启动、内存、体积、可裁剪 | 生态、JIT、并发、工具 |
| 学实现读哪个 | ✅ `src/` 约 2 万行含完整编译链 | 工程细节多，入门成本高 |

两个实现共享 Ruby 语义与对象模型骨架——**拿 mruby 学实现，拿 CRuby 学工程**，是性价比最高的组合。

## 系列目录

1. [01 · 一个类是怎么被构建出来的](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-notes/01-class.md)
2. [02 · 方法表与方法查找](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-notes/02-method.md)
3. [03 · 祖先链与 ICLASS](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-notes/03-ancestry.md)
4. [04 · 解析与 AST](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-notes/04-parse-ast.md)
5. [05 · 代码生成与字节码](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-notes/05-codegen-bytecode.md)
6. [06 · VM、栈与对象](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-notes/06-vm-stack-object.md)
7. [07 · 常量与哈希表](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-notes/07-constants-hash.md)
8. [08 · mruby 与 CRuby 差异对照](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/ruby-notes/08-mruby-vs-cruby.md)