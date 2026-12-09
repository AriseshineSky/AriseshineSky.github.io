---
title: "每一次 bundle install 背后的 Compact Index：格式、增量拉取，与要来的依赖冷却"
date: 2026-12-09 10:00:00 +0800
categories: [rails-talks, ecosystem]
tags: [rails-talks, rubygems, bundler, compact-index, supply-chain, cdn]
description: >-
  Jenny Shen（Shopify）在 Rails World 2026 讲 RubyGems 的 compact index：三个端点怎么组织、
  bundler 用 ETag 只拉新增字节、checksum 怎么参与校验，以及依赖冷却与内容寻址 gem 两件要来的事。
  读完后你知道 ~/.bundle/cache 里那几个文件是什么、为什么"缓存过期"常常不是网络问题。
---

> 本栏目第 6 篇 · 素材：[The RubyGems Compact Index: What Powers Every `bundle install`](https://www.youtube.com/watch?v=Z9XUvK8Sr5c)，Rails World 2026，Jenny Shen，25:08。
> 专栏导航：[Rails World 精读](/learning/rails-talks/)。

`bundle install` 在你机器上留下的那几个文件——`~/.bundle/cache/compact_index/...`——决定了它
"要不要联网、要下多少字节"。这场 talk 讲的就是这套协议：**为什么 RubyGems 不能给每个 bundler
发一份完整索引，以及它怎么用 append-only 文件 + ETag 把每天几百万次请求压到可承受**。

## TL;DR

- 全量索引太大（gems 几十万、版本上百万），所以 RubyGems 用 **compact index**：三个端点
  `/versions`、`/names`、`/info/<gem>`，都是**纯文本、一行一条、可增量**。
- `/versions` 每行 = gem 名 + 版本列表 + **info checksum**；bundler 先拉它，用 checksum 判断某个
  gem 的 `/info` 要不要重取。
- 文件是 **append-only**：发布新版本就往 `/versions` 追加一行，bundler 用 `If-None-Match`/ETag
  只要"新增的字节"，本地再拼起来——所以"第二次 bundle install 很快"不是玄学。
- **checksum 进 lockfile**：能比对 gem 是否被替换过（供应链校验的最小闭环）。
- 基础设施是 CDN + 对象存储：compact index 请求被重定向到专门存放这些文件的桶；**每月一次 rake
  任务**把 `/versions` 里重复的行压掉，否则文件会无限增长。
- 要来的两件事：**依赖冷却（cooldown，例如新版本发布后 7 天内不装）** 与 **内容寻址 gem
  （content-addressable gems）**。

<details markdown="1">
<summary>English</summary>

- A full index is far too large, so RubyGems serves a **compact index**: three plain-text,
  line-oriented, incrementally fetchable endpoints — `/versions`, `/names`, `/info/<gem>`.
- Each `/versions` line carries the gem name, its versions and an **info checksum**; Bundler uses it
  to decide whether a gem's `/info` file must be refetched.
- The files are **append-only**: publishing appends a line, and Bundler asks for new bytes only
  (ETag / `If-None-Match`) and appends locally — which is why the second `bundle install` is fast.
- **Checksums in the lockfile** close the loop on "was this gem replaced?".
- Infrastructure is CDN + object storage: compact-index requests are redirected to the bucket that
  holds these files, and a monthly rake task compacts duplicate lines in `/versions`.
- Two changes are coming: **dependency cooldowns** (e.g. don't install versions younger than 7 days)
  and **content-addressable gems**.

</details>

## 一、三个端点与它们的"成本结构"

```text
/versions        每行：gem 名 + 版本列表 + info checksum        ← 全量最大的一个
/names           只有 gem 名列表                                ← 用于"这个名字存在吗"
/info/<gem>      该 gem 每个版本：依赖 + 依赖版本约束 + checksum  ← 按需、按 gem 单个拉
```

为什么这样切？因为 bundler 的工作是"**先解析、再下载**"：

| 阶段 | 需要什么数据 | 用哪个端点 |
| --- | --- | --- |
| 检查 lockfile 是否还成立 | 某个 gem 的版本列表与依赖 | `/info/<gem>`（只针对 lockfile 里的 gem） |
| 解析新依赖 | 候选版本与约束 | 先 `/versions` 拿版本列表，再按需 `/info` |
| 下载 gem 本体 | 无（走 `/gems/<name>-<version>.gem`） | — |

所以"解析"这一步的网络成本取决于**要拉多少个 `/info`**，而不是 gem 有多少个。

## 二、增量：append-only + ETag

```text
第一次：  GET /versions                      ← 全量（大）
之后：    GET /versions  If-None-Match: <etag>
          → 304，或只返回新增的字节
          本地文件末尾追加（append-only），而不是整体替换
```

这就是 `~/.bundle/cache/compact_index/` 里那些文件存在的意义：**它们是可以被"续写"的本地副本**。
所以：

- **"bundle install 很慢"很少是带宽问题**——第二次通常只传几 KB；
- 但如果本地缓存被清掉（或换了 CI 机器），下一次就是全量拉取；
- `/versions` 会**无限追加**，所以服务端每月有一次压缩任务把重复行合并——这也解释了为什么
  偶发会看到"索引被重建"的现象。

<details markdown="1">
<summary>English</summary>

`/versions` is fetched once and then extended with conditional requests: the server answers `304` or
returns only the new bytes, and Bundler appends them to its local copy. That is why the second install
is fast, why clearing the cache hurts, and why the server needs a periodic compaction task — the file
is append-only by design.

</details>

## 三、checksum：从"能装"到"装的是不是那个"

- `/info/<gem>` 里每个版本带 checksum，bundler 会把它写进 `Gemfile.lock` 的 `CHECKSUMS` 段；
- 之后安装时会比对：**gem 文件被替换/篡改就能被发现**；
- 这是供应链校验的最小闭环——它保证"我拿到的包和 lockfile 记录的是同一个",但不保证"这个版本本身
  是安全的"。所以还需要下面两件事。

## 四、要来的两件事

| 变更 | 解决什么 | 代价 |
| --- | --- | --- |
| **依赖冷却（cooldown）** | 新版本发布后立刻被自动升级，等于把攻击窗口交给攻击者；冷却（例如 7 天）让社区先发现问题 | 修 bug 的版本也会变慢到手；需要 `Gemfile` 级别的豁免 |
| **内容寻址 gem（content-addressable）** | 现在同一个 gem 在镜像/多地上是"按名字+版本"取，理论上可被替换；改成按摘要寻址后，镜像必须给同一份内容 | 需要 RubyGems 与 bundler 同步改；镜像与 CDN 存储布局要变 |

这也是 [Ruby Central 精读](/learning/rubycentral/) 里那几篇供应链文章的另一半：
**协议层的加固（checksum/冷却/寻址）比"多加一个扫描器"更根本**。

<details markdown="1">
<summary>English</summary>

Cooldowns shrink the window in which a malicious release can be auto-installed (at the cost of slowing
down urgent fixes, hence per-Gemfile exemptions). Content-addressable gems make mirrors serve identical
bytes for a given digest instead of trusting name+version. Both require coordinated changes in
RubyGems, Bundler, mirrors and CDNs — protocol-level hardening rather than another scanner.

</details>

## 五、对日常工作的三条用法

| 场景 | 动作 |
| --- | --- |
| CI 每次都要冷启动 | 缓存 `~/.bundle/cache/compact_index`（或 `bundle config set cache_all true` 走 vendor），别只缓存 `vendor/bundle` |
| 想验证"我装的是不是 lockfile 里的" | 检查 `Gemfile.lock` 的 `CHECKSUMS` 段；`bundle install` 会用它校验 |
| 想提前适配冷却 | 关注 `bundle config` / `Gemfile` 里的版本约束写法；对安全修复保留"立即升级"的路径 |

## 自测

1. 为什么 `/versions` 可以用 ETag + append 的方式增量更新，而 `/info/<gem>` 不行？
2. checksum 能防住"gem 被替换"，防不住什么？还需要什么机制？
3. 你的 CI 缓存了 `~/.bundle/cache` 吗？没有的话，每次 `bundle install` 要多下多少字节？

## 相关

- [Ruby Central 精读：供应链与安全](/learning/rubycentral/) —— gem 签名、凭据事故、Bundler 4.1 的加固
- [Bundler 4 为什么变快](/posts/faster-bundler/) —— 客户端这一侧的性能账本
- 原文：[Rails World 2026 · The RubyGems Compact Index](https://www.youtube.com/watch?v=Z9XUvK8Sr5c)
