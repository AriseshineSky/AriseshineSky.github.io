---
title: 分配器阅读笔记（glibc × musl × jemalloc）
icon: fas fa-memory
blurb: 用对照读的方式理解分配器：meta 放哪、空闲怎么组织、尺寸怎么分档、什么时候合并——glibc 的 chunk、musl 的 group、jemalloc 的 extent，同一组问题三种答案。
order: 22
group: systems
---

同一个问题（怎么把字节给出去、怎么收回来）在三种设计里怎么变形。**不是 API 文档，而是源码级结构对照 +
可复现实验**：glibc 2.44 的 `malloc.c`（5 326 行）、musl mallocng（核心 773 行）、jemalloc 5.2.1（`src/*.c` 24 328 行）。

## 分章笔记（仓库内）

源文件在站点仓库 [`malloc-notes/`](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/malloc-notes)：

1. [两种元数据哲学：glibc 的 chunk 与 musl 的 group](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/malloc-notes/01-chunk-vs-group.md) —
   musl 的 group/meta/位图与"指针前 4 B 的 index"、1.25 倍几何分档、`MMAP_THRESHOLD 131052`；
   glibc 的 16 B 头 + 边界标签、四级 bin、tcache 延迟合并；四题对照表；"历史包袱"对应的三个真实约束
2. [内存归还：jemalloc 的衰减与 glibc 的 trim](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/malloc-notes/02-memory-return.md) —
   `free` 之后内存停在哪、何时还给内核：jemalloc 的 `dirty` 衰减（200 epoch / 默认 10 s）、
   glibc 的 `munmap`/`malloc_trim`/`systrim`、musl 的整组归还；四组对照表 + 400 MiB 实测
3. [为什么叫堆，Linux 怎么管它](/posts/why-heap-linux-memory/) — 内核侧 VMA/buddy + chunk/bins 细节（文章）
4. [jemalloc 与内存管理研究](/learning/jemalloc/) — 规模化分配器的十篇源码笔记

## 怎么用这个专栏

1. **先读 musl**（一天）：773 行能讲完"分配"，建立"元数据不必放在对象前面"的直觉；
2. **再读 glibc**（三天）：带着"为什么不学 musl"的问题回去，`prev_size`/fastbin/tcache 都会变成答案；
3. **最后看 jemalloc**（一周）：真实服务器在用的那套取舍（per-arena、extent、size class 几何级数）。

## 相关

- [Ruby / Rails 线程安全 · 高级课堂](/learning/ruby-thread-safety/) — 分配器锁竞争在应用层的表现
- [内存与分配器文章](/categories/memory/) — 站内所有相关长文
