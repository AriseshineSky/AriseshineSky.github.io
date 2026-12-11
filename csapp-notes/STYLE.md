# CS:APP 专栏写作规范

这个文件是 `csapp-notes/` 里 12 篇章节笔记的**契约**。写任何一篇之前先读完它，写完之后按第 6 节自查。

素材只有两个来源，其它一律不引：

1. **教材**：Bryant & O'Hallaron, *Computer Systems: A Programmer's Perspective*, 3rd Edition（CS:APP3e）。章节号、节标题以官方目录为准（`https://csapp.cs.cmu.edu/3e/pieces/preface3e.pdf`）。
2. **CMU 15-213 Fall 2015 的官方讲义**（Bryant / O'Hallaron 本人授课，讲义已按 3e 更新）：
   `https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/<file>.pdf`

教材正文是纸质书，**不要假装读到了第几页**；引用教材一律写 `第 N 章 N.x 节`，不写页码。

## 1. 文件与命名

`csapp-notes/NN-slug.md`，`NN` 就是教材章号（`01`–`12`），不复用 15-213 的讲次号。两者不是一一对应（第 6 章对应第 11–12 讲，第 9 章对应第 17–19 讲），混淆会误导读者。

## 2. 每篇骨架

````markdown
# 03 · 机器级表示：程序

**一句话：** <这一章建立的那个模型，一句话，允许具体到寄存器或指令名>

> 教材：CS:APP3e 第 3 章（3.1–3.12）
> 讲义：[05 machine-basics][06 control][07 procedures][08 data][09 advanced]（15-213 Fall 2015，第 5–9 讲）
> 视频：[15-213 Fall 2015 录像](panopto 链接)
> 专栏：[CS:APP 双语笔记](/learning/csapp/)
> LAB：[Bomb Lab](https://csapp.cs.cmu.edu/3e/bomblab.pdf)

## TL;DR

- 4–6 条，每条带一个可验证的事实（指令名、位宽、常数、命令）

<details markdown="1">
<summary>English</summary>

- 与上面一一对应，不是逐字机翻，但数量必须一致

</details>

## 1. 小节标题

中文正文：先给机制，再给代码/表格，最后给"所以程序员要做什么"。

```c
/* 真实可跑，配编译命令 */
```

<details markdown="1">
<summary>English</summary>

English version of this section. Code blocks and tables must stay identical (translate table headers only).

</details>

## 2. 小节标题

…（4–8 节）

## 与 LAB

| LAB | 入口 | 关键约束 | 常见坑 |
| --- | --- | --- | --- |
| Bomb Lab | [writeup][handout] | … | … |

<details markdown="1">
<summary>English</summary>

| Lab | Entry | Key constraints | Common pitfalls |
| --- | --- | --- | --- |

</details>

## 参考

- 教材：第 N 章 <节标题列举>
- 讲义：[`05-machine-basics.pdf`](url)（第 5 讲，2015-09-15）
- 一手材料：<官方 lab 页 / Web Aside / ABI 文档>
````

## 3. 双语规则

- **中文是正文，英文是折叠块**，每节一个，位置在该节末尾。这是仓库既有约定（见 `docs/bilingual-post-template.md`）。
- `<details markdown="1">` 的 `markdown="1"` 不能省，否则 kramdown 不解析里面的 Markdown。
- 折叠块内**不要**再写一级/二级标题；用段落、列表、表格即可。
- 代码块两边**一字不差**：变量名、指令名、寄存器名、注释都不翻译。
- 表格在英文侧翻译表头与说明列，数字与代码保持原样。
- 英文不是机翻腔：一句一主语，避免 "This chapter will introduce to you…"。写完后挑三段出声读一遍。

## 4. 事实规则

- 只写能从教材/讲义/官方文档核实的内容。讲义没讲的，写"教材有、但 15-213 未安排讲次"（第 4 章就是这种情况），不要编造课堂内容。
- 每个具体数字都要自洽或可推导：`2^31 − 1 = 2147483647`、`double` 的 52 位尾数、`offset = 6` 位（64 B 块）这类要给出"为什么"。**不要**写没有来源的性能数字（"快 3 倍"）。
- 版本相关的地方标注环境：x86-64 + GCC + Linux，`gcc -Og`。教材的部分示例随 GCC 版本变化，凡是对齐到具体输出，写上 `gcc (GCC) x.y` 与本机实测。
- 不写"业界普遍认为""据说"。没有一手材料的判断，直接不写。
- 不复制教材原文段落。改写为**结构化笔记**：表格、清单、推导、可跑代码。

## 5. 代码与命令

- x86-64 一律 **AT&T 语法**（与教材一致），需要时给 `objdump -d` 的反汇编而不是手写假汇编。
- 每个 C 片段给编译命令，例如 `gcc -Og -S ex.c`、`gcc -Og -o ex ex.c && ./ex`。
- 汇编里出现的常量、偏移要么来自示例代码，要么明确标"示意"。
- 涉及未定义行为（有符号溢出、`malloc` 后未初始化读）要显式写出来，这是教材的立场。

## 6. 交稿前自查

1. 文件头 `> 教材 / 讲义 / 视频 / 专栏 / LAB` 五行齐全，链接可点。
2. 每节都有 `<details markdown="1"><summary>English</summary>`，且与中文段落一一对应。
3. TL;DR 中英条数一致。
4. 有"与 LAB"表格，链接指向 `https://csapp.cs.cmu.edu/3e/labs.html` 上的真实文件（`datalab.pdf` / `bomb.tar` / `target1.tar` / `shlab-handout.tar` …）。
5. 术语与 `GLOSSARY.md` 一致（同一英文词全篇同一译法）。
6. 没有页码、没有编造时间戳、没有"据说"。
7. 至少一个表格、至少一个可跑代码块或可复现命令。
