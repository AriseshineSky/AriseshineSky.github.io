---
title: Git 原理与实战
icon: fas fa-code-commit
blurb: 把 git 当成内容寻址的对象数据库来读：四个对象、41 字节的分支文件、二进制 index、delta 压缩的 packfile，再把每条日常命令翻译回"读写对象 + 移动引用"。每一章都用空仓库里的实验说话。
order: 32
group: engineering
---

这个专栏回答一个问题：**为什么 git 的行为是这样的**。答案几乎总能落到四个地方——对象库、
引用、index、packfile。看懂这四样，`rebase` 为什么改哈希、`reset` 之后还能不能救、
`status` 为什么偶尔"撒谎"，就不再需要靠搜索和记忆。

方式上坚持两条：

- **能实验的就不描述**：每个结论都在 `/tmp` 的空仓库里跑一遍，贴真实输出（`cat-file`、`xxd`、
  `verify-pack`、`strace`）。
- **引用源码就钉版本**：C 代码引用统一按 [`git/git`](https://github.com/git/git) 的 tag 给 permalink，
  见每篇文末的「源码索引」，避免行号随版本漂移。

## 分章

1. [Git 的工作原理（一）：四个对象、一个引用、一个索引](/posts/git-object-model/) —
   对象格式与内容寻址、手工 `mktree`/`commit-tree` 造提交、分支是 41 字节文件、index 的 stat 缓存与
   `--assume-unchanged` 陷阱、240 KiB → 8 KiB 的 packfile
2. [Git 的工作原理（二）：index 深挖](/posts/git-index-internals/) ——
   v2/v3/v4 与前缀压缩、`TREE`/`UNTR`/`link`/`sdir` 扩展、racy-git 判定、split/sparse index 实测
3. 引用与 reflog —— packed-refs、引用事务、`HEAD` 游离、worktree 与多个 index、reflog 的边界
4. 合并的实现 —— merge-base（多个候选时怎么办）、三路合并、`ort` 策略、rename 检测、`rerere`
5. packfile 与 delta —— repack/gc 策略、`pack.window`/`pack.depth` 的取舍、bitmap、commit-graph
6. 传输协议 —— `fetch`/`push` 的协商、protocol v2、partial clone / `--filter`、LFS 的对象流
7. 历史手术手册 —— `rebase`/`amend`/`filter-repo` 的对象级解释，误操作的恢复路径
8. 大仓库工程 —— sparse checkout、partial clone、monorepo 的实测数据与取舍

## 实测基线

`git 2.55.0` / Linux 6.18.49 / ext4：

| 项目 | 数值 |
| --- | --- |
| 分支引用文件 | 41 字节（40 hex + `\n`） |
| blob `hello git\n`（SHA-1） | `8d0e4123…` |
| 同上（SHA-256 仓库） | `0cee7efe…`，ID 长度 64 |
| `.git/index`（1 个文件） | 137 字节，魔数 `DIRC` |
| 松散对象 → pack | 60 对象 / 240 KiB → 8 KiB（约 30×） |
| delta 深度（20 个版本的同一文件） | 19 个 blob 全为深度 1 |
| index v2 → v4（10,000 文件） | 845 KB → 703 KB（‑17%） |
| split index 的主 index | 12 KB（+ `sharedindex.*`） |
| sparse index（只检出 1/200 目录） | 845 KB → 24 KB，`--sparse` 249 条 vs 10,000 条 |

## 怎么读

只想知道"怎么用不踩坑"：读第 1 篇的第六、七节（命令翻译表 + 五个反直觉点）。
想彻底搞懂：第 1 篇打底，然后按需挑第 4 篇（合并）或第 7 篇（历史手术）。
带团队/大仓库：第 5、6、8 篇。

## 关键参考

- [Pro Git](https://git-scm.com/book/zh/v2)（中文版免费）：第 10 章 "Git 内部原理" 是这专栏的地基
- [git/git](https://github.com/git/git)：`Documentation/gitformat-*.adoc` 是最权威的格式文档
- [`Documentation/gitformat-loose.adoc`](https://github.com/git/git/blob/v2.55.0/Documentation/gitformat-loose.adoc)、
  [`gitformat-index.adoc`](https://github.com/git/git/blob/v2.55.0/Documentation/gitformat-index.adoc)、
  [`gitformat-pack.adoc`](https://github.com/git/git/blob/v2.55.0/Documentation/gitformat-pack.adoc)：三种落盘格式