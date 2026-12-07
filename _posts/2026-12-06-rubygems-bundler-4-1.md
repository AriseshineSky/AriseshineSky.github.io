---
title: "RubyGems / Bundler 4.1：依赖冷却、provenance 与内容寻址 gem"
date: 2026-12-06 20:20:00 +0800
categories: [rubycentral, rubygems]
tags: [rubycentral, rubygems, bundler, supply-chain, provenance]
description: >-
  4.1.0.beta2（10 月 8 日）把解析报错从“倒整张图”改成定位冲突约束，RubyGems 与 Bundler 共用一个 gem 缓存，
  凭据可搬进操作系统凭据库，`gem push` 默认附 provenance。cooldown 是 opt-in，`--cooldown 0` 放行紧急补丁；
  legacy API key 已全部吊销，401 就去 RubyGems.org 新建 key。
---

> 本栏目第 2 篇 · 素材：[Ruby Central's OSS Changelog: October 2026](https://rubycentral.org/news/ruby-centrals-oss-changelog-october-2026/)，2026-10-28。
> 专栏导航：[Ruby Central 精读](/learning/rubycentral/)。

多数 changelog 读完不需要做任何事。这一份不一样：4.1 的变更里至少有四项会改变 `bundle install` 的实际行为——解析器报错说什么、gem 缓存怎么复用、凭据存在哪、发布时附带什么。同一份材料里还有一次已经收尾的凭据事故，和一条 9.3 分的 gem 漏洞。

版本现状：`4.1.0.beta2` 于 10 月 8 日发布，beta1 于 9 月 9 日发布。4.1 尚未 GA，下文的“现在”指 beta 通道；要试就按材料里的建议 `gem update --system --pre`。

<details markdown="1">
<summary>English</summary>

Most changelogs end with nothing to do. This one is different: at least four of the 4.1 changes alter what `bundle install` actually does — what the resolver says when it fails, how the gem cache is reused, where credentials live, and what gets attached to a release. The same document also contains a closed credential incident and a gem vulnerability rated 9.3.

Where the version stands: `4.1.0.beta2` shipped on October 8th, beta1 on September 9th. 4.1 is not GA, so "now" below means the beta channel; the material's advice is `gem update --system --pre`.

</details>

## 一、依赖解析：从“整张图”到“冲突的那两条约束”

素材只有一句话，但足够定位改动：解析更快；Gemfile 无法满足时，错误现在告诉你**哪些约束真的冲突**，而不是把整张依赖图倒出来。差别是“输出量”和“可操作性”同时改善：以前打印整张解析图——每个候选版本、每条依赖边，成因靠自己在几百行里找；现在只给互斥的那几条约束，冲突原因被点明。根源在于解析器要在候选集上反复回溯，打印完整失败状态是最省事的实现，但那份输出是给解析器自己看的。

排障顺序因此变了：不再需要“删一半 gem 再跑一次”的二分法，先读错误点名的那两条约束，再看是谁引入的。

<details markdown="1">
<summary>English</summary>

One sentence, but it pins the change: resolution is faster, and when a Gemfile cannot be satisfied the error now tells you **which constraints actually conflict** instead of dumping the whole dependency graph. Two things improve at once — output volume and actionability. Before, you got the whole resolution graph: every candidate version, every dependency edge, and you found the contradiction yourself among hundreds of lines. Now you get the few mutually exclusive constraints, with the cause named. The root cause of the old shape: the resolver backtracks over candidate sets, and printing the full failure state is the cheapest thing to implement on the error path — written for the resolver, not for you.

The debugging order changes accordingly: no more "delete half the gems and rerun" bisection. Read the two constraints the error names, then look at what introduced them.

</details>

## 二、RubyGems 与 Bundler 共享一个 gem 缓存

以前 `gem install` 和 `bundle install` 各自维护下载与安装目录，同一个 `nokogiri` 在不同项目、不同工具下被反复取一遍。4.1 让安装复用**两者共享**的 gem 缓存，同一个 gem 在所有项目里只下载一次；收益是双份的，网络（镜像带宽、CI 冷启动）和磁盘。

配套的新设置是 `prune`：把 bundle path 里的**缓存和 git metadata** 清掉。它清缓存类产物，不动你的 gem；那些 `.git` 目录和下载残留正是磁盘占用的大头。缓存位置收敛了，清理才有统一目标——这也是共享缓存先行的原因。键名与写法在官方 What's New in RubyGems/Bundler 4.1, Part 1 里，别照记忆抄。

<details markdown="1">
<summary>English</summary>

Previously `gem install` and `bundle install` each kept their own download and install directories, so the same `nokogiri` was fetched again per project and per tool. 4.1 makes installs reuse a gem cache **shared between the two**, so the same gem is downloaded once for all of your projects — double payoff, in network (mirror bandwidth, cold CI starts) and disk.

The companion setting is `prune`: it strips **caches and git metadata** from your bundle path. It removes cache-like artifacts, not your gems; those `.git` directories and download leftovers are what eat the disk. Cleaning up only has one target once the cache location converges — which is why the shared cache comes first. The exact key name and syntax live in the official What's New in RubyGems/Bundler 4.1, Part 1; do not type it from memory.

</details>

## 三、凭据离开纯文本文件

RubyGems.org 的凭据可以从纯文本文件搬进**操作系统的凭据库**。价值不在“更方便”，而在缩小泄漏面：纯文本凭据会被备份工具、dotfiles 仓库、容器镜像层和随手一个 `cat` 带走。迁移之后要确认的是“谁能读到它”，而不是“它有没有写进去”。按素材能确定的范围：

- **本机与多机器**：凭据库是 per-user 的，每台机器、每个账号各自迁移一次；迁完删掉原文件，别让两份凭据同时存在。
- **CI**：runner 上通常没有可用的桌面凭据库，素材也没承诺 CI 自动化，所以仍按原有方式注入 key（环境变量或流水线 secret），并确认它是新 key。
- **与下文事故叠加**：迁移正好是重建 key 的时机——旧 key 已在 7 月被全部吊销。

<details markdown="1">
<summary>English</summary>

RubyGems.org credentials can move out of a plain text file and into the **operating system's credential store**. The value is not convenience but a smaller leak surface: a plain-text credentials file gets swept up by backup tools, dotfiles repos, container image layers, and the occasional `cat`. After migrating, verify "who can read it", not "did it get written". Within what the material supports:

- **Your machine and many machines**: the store is per-user, so every machine and account migrates separately; delete the original file afterwards, never keeping two live copies.
- **CI**: runners usually have no usable desktop credential store, and the material promises no CI automation here — keep injecting the key as your pipeline already does (environment variable or pipeline secret), and confirm it is a new key.
- **Overlap with the incident below**: migration is a good moment to reissue, since every old key was revoked in July.

</details>

## 四、`gem push` 默认带 provenance

`gem push` 现在会为发布附上 provenance，**不需要额外配置**。这比功能本身重要：任何需要“记得打开”的安全选项，实际开启率都接近零。

provenance 回答 lockfile 回答不了的问题：这个包**是谁、从哪条流水线**发出来的，绑定的是发布动作的身份与出处，也就是签名者的工作负载身份。分工别混：provenance 管“这版 gem 由谁在哪条流水线上构建并发布”；lockfile checksum 管“你手上这份字节是否等于 registry 当时提供的那份”。前者防上游账号被冒用后照常发布，后者防传输或存储环节被换包。checksum 那条链在 [RubyGems 供应链加固](/posts/rubygems-supply-chain-hardening/)里讲过，这里不展开。

<details markdown="1">
<summary>English</summary>

`gem push` now attaches provenance to releases with **no extra setup**. That matters more than the feature: any security switch you must remember to turn on has an adoption rate near zero.

Provenance answers what a lockfile cannot: **who** published this package and **from which pipeline**, binding the identity and origin of the publishing action — the workload identity of the signer. Keep the division of labour straight: provenance covers who built and published this gem on which pipeline; the lockfile checksum covers whether the bytes you hold are the bytes the registry served. The first defends against a taken-over upstream account publishing normally; the second against a package swapped in transit or at rest. The checksum side is covered in [RubyGems supply-chain hardening](/posts/rubygems-supply-chain-hardening/).

</details>

## 五、Gemfile 的新能力：override、丢弃依赖、prune

三项都是“改要求”，不是“改来源”：`override` 重写某个 gem 的**版本要求**，用来压过传递依赖提出的要求，而不是再写一行重复的 `gem`；beta2 新增的粒度更细——丢弃或替换某个 gem 的**一个依赖**，即一条依赖边；`prune` 清 bundle path 的缓存与 git metadata（见第二节）。

官方 Part 1 只描述了语义，没有给出 DSL 写法。所以这里不写示例——照一份没核对过关键字的片段抄进 Gemfile，是最容易制造假知识的地方。要确认写法，去看官方 Part 1 原文。
该不该用，看一条线：冲突来自**别人**的 gemspec 就用 override；来自你自己的 Gemfile 就直接改那一行。

<details markdown="1">
<summary>English</summary>

All three rewrite requirements; none changes where gems come from. `override` rewrites the **version requirements** on a gem, to beat requirements from transitive dependencies rather than duplicate a `gem` line. Beta2 adds a finer grain: drop or replace **one dependency** of a gem — a single dependency edge. `prune` strips caches and git metadata from your bundle path (see section two).

The official Part 1 describes the semantics but not the DSL. So there is no snippet here: pasting a fragment whose keywords were never checked is the easiest way to manufacture false knowledge. Check the original Part 1 for the exact form.
One line decides it: if the conflict comes from **someone else's** gemspec, override it; if it comes from your own Gemfile, edit that line.

</details>

## 六、依赖冷却：把投毒窗口变成可等待的时间

针对 RubyGems 的供应链攻击大多利用一个很窄的窗口：账号被攻破、恶意版本发布，随后几分钟内的任何 `bundle install` 都直奔它。检测需要时间，冷却就是把这段时间买回来。机制是解析期过滤——cooldown 拒绝发布时间少于 **N 天**的版本。三个操作性细节：

- **opt-in**：不是默认行为，得自己开。
- **`--cooldown 0`**：立刻放行所有版本，用于紧急补丁；这个逃生舱必须存在，否则它会在你最需要打补丁的那天挡住你。
- **覆盖面**：Bundler 4.0.13（今年 6 月）首发，`4.1.0.beta1` 把它带到 `gem install`、`gem update`、`gem outdated`；以前绕过 Bundler 直接 `gem install` 的机器完全不受保护。

底层依赖一项数据改造：Compact Index 现在包含**每个版本的发布时间**，Jenny Shen 和 Shopify 的团队用 dual-write 迁移加开关切换（flagged cutover）上线，对客户端没有造成中断。这句值得单独记：在这个站点每天承接 10 亿次以上请求、每次安装都要读 Compact Index 的前提下，加字段危险的不是写，是切换那一刻的读一致性。

<details markdown="1">
<summary>English</summary>

Most supply-chain attacks on RubyGems exploit a narrow window: an account is compromised, a malicious version ships, and any `bundle install` in the minutes that follow resolves straight to it. Detection takes time; cooldowns buy it back. The mechanism is filtering at resolution time — cooldowns hold back versions published fewer than **N days** ago. Three operational details:

- **Opt-in**: not the default; you turn it on.
- **`--cooldown 0`**: releases everything immediately, for urgent patches. This escape hatch has to exist, or it blocks you on the day you most need a fix.
- **Coverage**: it shipped in Bundler 4.0.13 in June; `4.1.0.beta1` brings it to `gem install`, `gem update`, and `gem outdated`. Machines that bypassed Bundler and installed directly were previously unprotected.

Underneath sits a data change: the compact index now includes **when each version was published**. Jenny Shen and the team at Shopify added it through a dual-write migration and a flagged cutover, with no disruption for clients. That sentence deserves its own note: on a site serving over a billion requests a day, where every install reads the compact index, adding a field is not dangerous to write — it is dangerous at the instant of the cutover, on reads.

</details>

## 七、内容寻址 gem 与按 ABI 打包的原生扩展

目标是把 native extension **按 Ruby ABI 打包**：原生 gem 体积更小，对 gem 作者更易维护。时间线分两段，别记混：

| 版本 | 内容 |
| --- | --- |
| `4.1.0.beta1` | 支持**安装** content-addressable gem |
| `4.1.0.beta2` | 新增 `gem build --content-addressable`，并在 `Gem::PackageTask` 里支持 |

它打开了“在 RubyGems.org 的机器上构建 gem”的门。这条路走通后，`bundle install` 不必再在**你的**机器上编译原生扩展——那是最慢、也最容易因编译器与系统库差异失败的一步。beta1 只解决“装”，beta2 才有“构建”；要在 CI 里产出这类 gem，得用 beta2 之后的工具链。

<details markdown="1">
<summary>English</summary>

The goal is to **package native extensions per Ruby ABI**: smaller native gems, easier for gem owners to maintain. The timeline has two halves; do not conflate them:

| Version | What landed |
| --- | --- |
| `4.1.0.beta1` | Support for **installing** content-addressable gems |
| `4.1.0.beta2` | `gem build --content-addressable`, plus support in `Gem::PackageTask` |

It opens the door to building gems on RubyGems.org hardware. If that path lands, `bundle install` no longer has to compile native extensions on **your** machine — the slowest step, and the one most likely to fail on compiler or system-library differences. beta1 only installs; building arrives in beta2, so producing these gems in CI needs the toolchain from beta2 on.

</details>

## 八、一次 CDN 缓存事故与 legacy API key 的退场

7 月，Truffle Security 的 Luke Marshall 报告：legacy API key 端点的响应**可能被 CDN 缓存**，并在最长一小时内被发给**别人**。这是最坏的一类 bug——不是“可能泄漏”，而是“凭据已经发错了对象，只是可能没人用”。

处置：三天内上线修复并下线旧端点；吊销**全部** legacy API key；通知所有**曾经持有过** legacy key 的账号（不是“当前持有”）；访问日志没有 legacy key 被恶意使用的迹象。症状与动作：`gem push`、`gem yank`、`gem owner` 从旧配置发出时返回 **401**，那就去 RubyGems.org 新建 API key，更新本地与 CI 配置。“曾经持有过”这个粒度值得单独看：吊销按历史算，不按“现在还配着”算——你那个多年没动过的发布脚本，key 已死，而且是故意死的。

<details markdown="1">
<summary>English</summary>

In July, Luke Marshall of Truffle Security reported that responses from the legacy API key endpoint **could be cached by the CDN** and served to the **wrong person** for up to an hour. That is the worst class of bug: not "might leak", but "the credential was already handed to the wrong party, possibly with nobody using it".

The response: a fix deployed three days later and the old endpoint retired; **every** legacy API key revoked; everyone whose account had **ever** held one notified — not just current holders; access logs showing no sign of malicious use. Symptoms and action: a **401** from `gem push`, `gem yank`, or `gem owner` on an older setup means creating a new API key on RubyGems.org and updating local and CI configuration. That scope is worth its own beat: revocation is scoped by history, not by what is still configured — the release script nobody has touched in years has a dead key, deliberately.

</details>

## 九、两个可以今天就做完的动作

**一、`rubyntlm` 升到 0.6.6 或更高。** 这个 NTLM 认证 gem 有 9400 万次以上下载；它的 NTLMv2 密码校验**忽略了传进来的密码**，把所有登录都拿空密码比对，于是任何知道合法用户名的人都能进来。维护者定为 critical，9.3 分，修复版本是 `rubyntlm 0.6.6`。用了就升，别评估。

**二、给 AI 助手喂当前文档。** guides.rubygems.org 任意页面 URL 后加 `.md` 返回干净 Markdown，`llms.txt` 给全量索引，于是模型答 RubyGems 问题时可以读当前文档而不是引过期文档。

```text
https://guides.rubygems.org/<page>.md
https://guides.rubygems.org/llms.txt
```

<details markdown="1">
<summary>English</summary>

**One: get `rubyntlm` to 0.6.6 or later.** This NTLM authentication gem has over 94 million downloads; its NTLMv2 password check **ignored the password it was given** and checked every login against an empty password instead, so an application relying on it let in anyone who knew a valid username. The maintainer rated it critical, 9.3 out of 10, and shipped the fix in `rubyntlm 0.6.6`. If you use it, upgrade; this is not an assessment exercise.

**Two: feed your AI assistant current docs.** Any guides.rubygems.org page URL with `.md` appended returns clean Markdown, and `llms.txt` gives an agent the whole index, so answers about RubyGems can come from the current documentation instead of something stale.

```text
https://guides.rubygems.org/<page>.md
https://guides.rubygems.org/llms.txt
```

</details>

## 十、要做什么

| 场景 | 动作 |
| --- | --- |
| 想试 4.1 | `gem update --system --pre`，在非生产环境跑一次完整 `bundle install` |
| CI 里 API key 401 | 在 RubyGems.org 新建 API key，替换本地与 CI 的旧 key |
| 想开依赖冷却 | 开启 cooldown 并设 N 天；紧急补丁用 `--cooldown 0` 放行 |
| 用原生扩展的 gem | 在 beta2 上试 `gem build --content-addressable`，看产物体积 |
| 维护者想发 provenance | 无需配置，直接 `gem push`，发布后确认已附带 |
| 依赖 `rubyntlm` | 升到 0.6.6 或更高 |
| 用 AI 助手查 RubyGems 文档 | 页面 URL 加 `.md`，或让它读 `llms.txt` |
| 磁盘吃紧 | 开 `prune` 清 bundle path 的缓存与 git metadata |

<details markdown="1">
<summary>English</summary>

| Case | Action |
| --- | --- |
| Want to try 4.1 | `gem update --system --pre`, then a full `bundle install` outside production |
| API key 401 in CI | Create a new API key on RubyGems.org; replace the old one locally and in CI |
| Want cooldowns | Turn cooldown on and pick N days; let urgent patches through with `--cooldown 0` |
| Gems with native extensions | Try `gem build --content-addressable` on beta2 and watch artifact size |
| Maintainer shipping provenance | No setup — just `gem push`, then confirm it is attached |
| Depending on `rubyntlm` | Upgrade to 0.6.6 or later |
| Asking an AI assistant about RubyGems docs | Append `.md` to the page URL, or point it at `llms.txt` |
| Disk pressure | Turn on `prune` to strip caches and git metadata from the bundle path |

</details>

## 参考

- [Ruby Central's OSS Changelog: October 2026](https://rubycentral.org/news/ruby-centrals-oss-changelog-october-2026/)，2026-10-28
- What's New in RubyGems/Bundler 4.1, Part 1: override and prune（材料中链接的官方说明）
- Cool down before you install（材料中链接的官方说明）
- [bundler.io](https://bundler.io/)：Bundler 命令的持续来源
- [guides.rubygems.org](https://guides.rubygems.org/)：guides 与 `llms.txt` 索引的持续来源

<details markdown="1">
<summary>English</summary>

Primary source: [Ruby Central's OSS Changelog: October 2026](https://rubycentral.org/news/ruby-centrals-oss-changelog-october-2026/), 2026-10-28. The two write-ups it links — What's New in RubyGems/Bundler 4.1, Part 1: override and prune, and Cool down before you install — cover the DSL and cooldown details this post deliberately leaves out. For ongoing reference: [bundler.io](https://bundler.io/) for commands, [guides.rubygems.org](https://guides.rubygems.org/) for guides and the `llms.txt` index.

</details>