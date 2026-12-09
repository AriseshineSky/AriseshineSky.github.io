---
title: "Bundler 4 为什么变快：连接池、并行 git clone，与一段 50 行的版本比较"
date: 2026-12-09 11:00:00 +0800
categories: [ruby, ecosystem]
tags: [ruby, bundler, rubygems, performance, rubykaigi]
description: >-
  Edouard Chin 在 RubyKaigi 2026 讲 Bundler 4 的性能改造：36 MB、125 个 gem 却要 30 秒——
  瓶颈不在带宽；10 个 git gem 原来要 10–12 秒；一段 50 行的版本比较拖慢解析。三个改动带来的
  实测提升与剩余问题（native 编译）。
---

> 素材：[Faster Bundler, Happier Developers](https://rubykaigi.org/2026/presentations/Edouard-chin.html)，RubyKaigi 2026，Edouard Chin（Bundler 维护者），[视频](https://www.youtube.com/watch?v=5VxrqvwUy6g) · [slides](https://speakerdeck.com/edouardchin/ruby-kaigi-2026-faster-bundler-happier-developers)。
> 相关：[Ruby/Rails 线程安全 · 高级课堂](/learning/ruby-thread-safety/)（连接池与池化资源的同一套思路）。

Python 的 `uv` 把"包管理器应该多快"的标准抬高了。Bundler 维护者的起点是一组最朴素的对照：

```text
他这条网线：下载 36 MB ≈ 2 秒
同一条命令：bundle install（125 个 gem / 36 MB）> 30 秒
```

**差的那 28 秒不在网络上**，而在 Bundler 自己。这场 talk 就是把那 28 秒拆开的过程。

## TL;DR

- `bundle install` 分三段：**resolve → download → install**；瓶颈分别落在解析（版本比较）、
  下载（连接池太小，worker 排队）、git gem（串行 clone）。
- 三个主要改动：**加大 HTTP 连接池**（不让 worker 等连接）、**并行 git clone**、
  **把版本比较改便宜**（原来是一段 50 行、多循环多分支的实现）。
- 实测：40 个 git gem 从十几秒降到 **< 2 秒（约 6 倍）**；纯解析/下载场景有 **5 倍以上**的提升。
- **剩余问题**：native extension 编译（调了 make jobs 仍不够），以及"compact index 只在公开
  RubyGems 上成立"——私有源/镜像不暴露 compact index 时会退化成拉 gemspec。

<details markdown="1">
<summary>English</summary>

- `bundle install` runs in three phases — resolve, download, install — and each had its own
  bottleneck: expensive version comparison, an undersized HTTP connection pool, and serial git clones.
- The three main fixes: a bigger connection pool (no worker waiting for a connection), parallel git
  cloning, and a cheap version comparison (it used to be ~50 lines with nested loops and branches).
- Measured: 40 git gems dropped from the low teens of seconds to under 2 s (~6x); resolve/download
  profiles improved more than 5x.
- Still imperfect: native extension compilation, and the fact that the compact index only exists on
  public RubyGems — private mirrors fall back to fetching gemspecs.

</details>

## 一、三段流水线与各自的瓶颈

```text
resolve   ← 读 Gemfile / lockfile，反复比较版本与依赖约束
download  ← 并行拉 .gem（HTTP 连接池在这里）
install   ← 解包、跑扩展、按依赖顺序落位（不能瞎并行）
```

演讲里最有价值的一句是方法论：**先做能复现的 profile，再改**。他们刻意构造"改前改后同样的
`bundle install`"，否则数字没有可比性。

| 现象 | 归因 |
| --- | --- |
| 下载 36 MB 只要 2 秒，install 却 >30 秒 | 不是带宽，是解析与调度 |
| 10 个 git gem（无传递依赖、无 native）要 10–12 秒 | git clone 是串行的 |
| profile 里线程大量时间在等 | HTTP 连接池太小，worker 排队等连接 |

## 二、三个改动

**① 连接池：让 worker 不等连接。** 与第 5 章讲的数据库连接池是同一类问题——池子小于并发数，
线程就排在那儿。Bundler 4 提高了 HTTP 连接数，profile 里"等待"消失。

**② 并行 git clone。** git gem 不能走 compact index（它不是 RubyGems 上的 gem），要 clone 仓库再
读 gemspec：

```text
之前：clone A → clone B → clone C → …（串行）
之后：并发 clone，完成一个解析一个
```

**③ 版本比较便宜。** 这是最"反直觉"的一条：一段 50 行、带多层循环与条件判断的比较逻辑，
在解析阶段被调用了几十万次；改成更直接的数据结构与比较路径后，解析时间显著下降。

## 三、实测数字

| 场景 | 之前 | 之后 | 倍数 |
| --- | --- | --- | --- |
| 10 个 git gem（无传递依赖、无 native） | 10–12 s | 明显更快（profile 里线程不再空等） | — |
| 40 个 git gem | 十几秒 | **< 2 s** | **≈6×** |
| 解析/下载综合 profile | — | — | **> 5×** |

**注意这些数字的量级**：它们都是"网络很快、gem 数量中等"的开发者机器场景。真实 CI 里，
如果每次都是冷缓存 + 私有源，瓶颈会换位置（见下节）。

## 四、还没解决的两件事

1. **native extension 编译**：Bundler 4 调整了 make 的并行 job 数，但"编译 C 扩展"仍是 install
   阶段的大头——这已经不是包管理器能单独解决的（需要在构建缓存/预编译 gem 上做文章）。
2. **compact index 的前提**：只有当 gem 源暴露 compact index 时，解析才能快；私有源/镜像不暴露时
   会退化成"拉每个 gemspec"，速度直接掉一个档。这也是为什么[上一篇 Compact Index 精读](/posts/rubygems-compact-index/)
   值得单独读。

## 五、对你的三条用法

| 场景 | 动作 |
| --- | --- |
| CI 慢在"下载/解析" | 先 profile 三段耗时（`BUNDLE_VERBOSE=1`、或分段计时），别盲加缓存 |
| CI 慢在"编译扩展" | 缓存编译产物或改用预编译 gem；调 `MAKEFLAGS`/`BUNDLE_JOBS` |
| 用私有源 | 确认它是否提供 compact index；否则解析会退化为 gemspec 拉取 |

## 自测

1. 为什么"下载 36 MB 用 2 秒、install 用 30 秒"能直接排除带宽问题？
2. git gem 为什么不能享受 compact index 的加速？
3. 你的 CI 里 `bundle install` 的三段各占多少？如果没量过，从哪一段开始量？

## 相关

- [每一次 bundle install 背后的 Compact Index](/posts/rubygems-compact-index/) —— 服务端协议
- [Ruby Central 精读](/learning/rubycentral/) —— Bundler 4.1 的发布与供应链加固
- 原文：[RubyKaigi 2026 · Faster Bundler, Happier Developers](https://rubykaigi.org/2026/presentations/Edouard-chin.html)
