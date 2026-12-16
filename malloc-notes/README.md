# 分配器阅读笔记（glibc × musl × jemalloc）

用"对照读"的方式理解内存分配器：**同一个问题（怎么把字节给出去、怎么收回来）在三种设计里怎么变形**。
不是 API 文档，也不是基准测试报告，而是**源码级的结构对照 + 可复现的实验**。

- 对照版本：**glibc 2.44**（tag `glibc-2.44` / `c3a3a98`，`malloc/malloc.c` 5 326 行）、
  **musl mallocng**（`ifduyue/musl` @ `7813e911`，`src/malloc/mallocng/` 核心 ≈773 行）、
  **jemalloc 5.2.1**（`ea6b3e9`，`src/*.c` 24 328 行）
- 每个结论都对着源码；能跑的实验给出命令与预期输出
- 与站内文章互补：[为什么叫堆](/posts/why-heap-linux-memory/)（内核侧 + chunk 细节）、
  [glibc malloc 的一条完整路径](/posts/malloc-memory-management-glibc/)、[jemalloc 全景](/posts/jemalloc-internals-overview/)

## 阅读地图

| 顺序 | 目标 | 材料 | 时间 |
| --- | --- | --- | --- |
| 1 | 建立"元数据放哪"的直觉 | [01-chunk-vs-group.md](./01-chunk-vs-group.md)（musl 只需一天） | 1 天 |
| 2 | 搞清"free 之后内存去哪" | [02-memory-return.md](./02-memory-return.md)：jemalloc 衰减 vs glibc trim vs musl 整组归还 | 半天 |
| 3 | 把"生产基线"读通 | 同篇 §glibc 三天路线 + 站内 heap 文章 §五–§十 | 3 天 |
| 4 | 看规模化取舍 | [jemalloc 与内存管理研究](/learning/jemalloc/) 10 章 | 1 周 |

## 为什么先 musl 再 glibc

glibc 的 `malloc.c` 是**教科书级注释 + 20 年历史层**的混合物：学得到真东西，但第一周容易被
`#if`、宏套宏和 tcache/fastbin 的双层结构劝退。musl 的 mallocng 是 2019 年重写的，
**773 行**就把"怎么分配"讲完了，而且用了一种完全不同的设计（**没有 chunk 头**）。

先花一天读 musl，你会带着一个清晰的问题回来看 glibc：**"为什么不学 musl 那样省掉头？"**
——然后 glibc 里那些看似莫名其妙的东西（`prev_size`、`fastbin` 不合并、tcache 7 个上限）
就都变成了答案。

## 约定

- glibc 行号以 `malloc/malloc.c` **2.41/2.44** 为准（两版关键结构与常量一致）
- musl 行号以 GitHub 镜像 `ifduyue/musl` master 为准（mallocng 自 1.2.0 起未大改）
- 实验只在用户态，不涉及内核改动
