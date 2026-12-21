---
title: "可移植 Ruby 是怎么做出来的：mise 的 --prefix、OpenSSL 补丁与 shim 延迟账"
date: 2026-12-21 07:30:00 -0600
categories: [ruby, notes]
tags: [remote-ruby, ruby, mise, version-manager, openssl, packaging, performance]
description: >-
  mise 作者把可移植 Ruby 拆成三层：编译期烧死的 --prefix、不认证书环境变量
  的 OpenSSL 与 glibc 基线、二进制寻址缺 build revision。读者能拿到重建 tag、
  mise.lock 钉法与 shim（10–15ms，口播）的取舍；2026-08-01 起 precompiled 是默认。
---

> 素材：Remote Ruby #341 — Jeff Dickey on mise，[remoteruby.com/2260490/episodes/18785026](https://www.remoteruby.com/2260490/episodes/18785026)。
> 原文摘录：[Remote Ruby 技术摘录](/posts/remote-ruby-technical-notes/)。
> 说明：本文是单期精读；节目里的数字均为口播、未复现，正文标「口播」（ASR 把 mise 写成「Meese」）。

版本管理器看起来是「下载 + 切换软链」，实际难点全在「把一个在 A 机器上编译的解释器，搬到 B 机器的任意目录里跑起来」。这期讲的就是这条链路上真正会断的地方：
`--prefix`、OpenSSL 的证书查找、glibc 基线、二进制寻址，以及最后那个绕不开的延迟账。

文中区分两类事实：节目里说的（标口播，时间戳可回听）与现在 mise 文档/发布说明写的（给链接）。
两者不一致时以现在的实现为准——这个项目两年里改了不少。

## TL;DR

- 起点不是版本管理器，而是 **Heroku CLI 从 Ruby 重写成 Node**：项目目录里有个 Ruby 1.8.7 进了 `PATH`，CLI 就跑不起来（@00:03:46），结论是「**CLI 必须沙箱化，永远不碰用户的 PATH**」（@00:04:06）。
- 可移植性的第一道墙是**编译期硬编码的 `--prefix`**（@00:33:45、@00:33:56）：`RbConfig::CONFIG["prefix"]`、`rubyhdrdir`、gem 的 `require_paths` 全指向编译时路径。Ruby 自己的开关是 `--enable-load-relative`（节目里 Jeff 记不清名字，@00:42:37）。
- 第二、三道墙是 **OpenSSL 与 glibc**：第一波实验构建就挂在这两者上（@00:36:38）；现在 `jdx/ruby` 把证书查找顺序写死为 `SSL_CERT_FILE` / `SSL_CERT_DIR` → `JDX_RUBY_*` → 系统 bundle → 随包 CA。
- 版本寻址的老坑是「release tag 只能有一个构建产物」（@00:48:22）；现在改成 **`3.3.11-1` / `3.3.11-2` 这类重建 tag**，配合 `mise.lock` 钉住具体 URL，`mise lock ruby` 更新、`mise install --force ruby` 重装。
- **2026-08-01 起 precompiled 是默认**（口播 @00:37:10，[v2026.8.0](https://github.com/jdx/mise/releases/tag/v2026.8.0) 同日发布）：`ruby.compile` 未设置时先试 `jdx/ruby` 二进制，缺失才回落源码编译；`ruby.compile=false` 变成「只允许二进制，装不到就失败」。
- shims 与 PATH 激活不是口味问题：shim 每次调用约 **10–15 ms**（口播，@00:17:05），PATH 模式有约 **4 ms** 的快路径（口播，@00:17:24）；而 v2026.8.0 自测 Linux x64 shim 派发降到 **5.929 ms**（低 15.2%）。

<details markdown="1">
<summary>English</summary>

Version managers look like "download plus symlink", but the hard part is making an interpreter compiled on machine A run from an arbitrary directory on machine B. This episode is exactly that chain:
`--prefix`, OpenSSL certificate lookup, the glibc baseline, binary addressing, and finally the unavoidable latency bill.

Two kinds of facts are kept apart below: what the show says (marked spoken, with timestamps) and what mise's docs and release notes say today (linked). Where they disagree, current behaviour wins — this project changed a lot in two years.

- The origin was not a version manager but **Heroku's CLI rewrite from Ruby to Node**: a Ruby 1.8.7 in a project directory landed on `PATH` and the CLI stopped working (@00:03:46). The conclusion: **CLIs must be sandboxed and never touch the user's PATH** (@00:04:06).
- The first wall is the **compile-time `--prefix`** (@00:33:45, @00:33:56): `RbConfig::CONFIG["prefix"]`, `rubyhdrdir` and gem `require_paths` all point at the build path. Ruby's own switch is `--enable-load-relative` (Jeff could not recall the name, @00:42:37).
- The second and third walls are **OpenSSL and glibc**: the first experimental builds failed there (@00:36:38). `jdx/ruby` now fixes the certificate order at `SSL_CERT_FILE` / `SSL_CERT_DIR` → `JDX_RUBY_*` → system bundles → bundled CA.
- The old addressing bug was "a release tag can only hold one build" (@00:48:22). Today there are **rebuilt tags like `3.3.11-1` / `3.3.11-2`** pinned through `mise.lock`, refreshed with `mise lock ruby` and `mise install --force ruby`.
- **Precompiled is the default since 2026-08-01** (spoken @00:37:10; [v2026.8.0](https://github.com/jdx/mise/releases/tag/v2026.8.0) shipped the same day): with `ruby.compile` unset, mise tries `jdx/ruby` binaries and falls back to a source build; `ruby.compile=false` now means "binaries only, fail if missing".
- Shims versus PATH activation is a latency question, not taste: a shim costs about **10–15 ms** per call (spoken, @00:17:05) and PATH mode has a **~4 ms** fast path (spoken, @00:17:24). v2026.8.0's own Linux x64 benchmark puts shim dispatch at **5.929 ms**, 15.2% lower.

</details>

## 一、起点：被用户目录里的 Ruby 1.8.7 打死

mise 的第一推动力不是「我想做版本管理器」，而是 Heroku 把 CLI 从 Ruby 重写成 Node 时踩的坑：

> "portable Ruby was a problem. 'Cause that was the biggest issue we had" —— @00:02:17

具体失败形态很好笑但很典型：某个项目目录里装着 Ruby 1.8.7，它进了 `PATH`，于是 Heroku CLI 就跑不起来了（@00:03:46）。1.8.7 与 3.x 之间隔着十几个大版本，语法、`require` 语义、甚至 `Hash#each` 的返回值都不一样。

这条经验直接决定了 mise 的设计：

> CLI 必须被沙箱化，永远不碰用户的 `PATH` —— @00:04:06

也就是说：**工具自己的运行时不能被用户的运行时污染**。这条约束推到极致就是你得自带一个「能在任意目录、任意 `PATH` 下跑起来」的 Ruby——所有后面的 `--prefix`、OpenSSL、glibc 问题都是它的副作用。可迁移结论：CLI 若是「脚本 + 宿主解释器」，就继承了宿主环境的一切不确定性；分发成自带运行时的二进制，换来的是「用户装什么版本都不影响我」。

<details markdown="1">
<summary>English</summary>

mise did not start from "I want a version manager"; it started from what broke when Heroku rewrote its CLI from Ruby to Node:

> "portable Ruby was a problem. 'Cause that was the biggest issue we had" — @00:02:17

The failure is funny and very typical: a project directory contained Ruby 1.8.7, that Ruby reached `PATH`, and the Heroku CLI stopped working (@00:03:46). 1.8.7 and 3.x are more than a dozen major versions apart: syntax, `require` semantics and even `Hash#each`'s return value differ.

That experience set the design rule:

> CLIs must be sandboxed and never touch the user's `PATH` — @00:04:06

In other words: **a tool's own runtime must not be polluted by the user's runtime**. Pushed to its limit that means shipping a Ruby that runs from any directory under any `PATH` — and every later problem (`--prefix`, OpenSSL, glibc) is a side effect. The transferable lesson: a CLI built as "script plus host interpreter" inherits everything uncertain about that host; a binary with a bundled runtime buys "whatever the user installed does not affect me".

</details>

## 二、`--prefix`：编译期就烧死的路径

> "there's a prefix directory that gets hard coded as like, this is where Ruby is going to live" —— @00:33:45

> "I didn't know anything about that really until I moved it and realized, oh, it's just looking for that old directory" —— @00:33:56

这不是 Ruby 的怪癖，是所有 autotools 风格构建的默认行为。搬走安装树之后，下面这些东西还指着旧路径：

| 位置 | 内容 | 搬走后 |
| --- | --- | --- |
| `RbConfig::CONFIG["prefix"]` | 安装根 | 指向不存在的目录 |
| `RbConfig::CONFIG["rubyhdrdir"]` | 头文件 | 编译 C 扩展时找不到 |
| gem 的 `require_paths` | 已安装 gem 的 `lib` | `require` 失败 |
| `$LOAD_PATH` 中的标准库 | `.rb` / `.so` | 启动即报错 |

本地验证方式（不用真的搬目录，直接看配置里烧了什么）：

```sh
ruby -e 'puts RbConfig::CONFIG.values_at("prefix", "rubyhdrdir", "rubylibdir")'
# /home/sky/.rbenv/versions/3.3.8
# /home/sky/.rbenv/versions/3.3.8/include/ruby-3.3.0
# /home/sky/.rbenv/versions/3.3.8/lib/ruby/3.3.0
```

Ruby 自己有一个 portability 编译开关：

> "there is a flag that you can use when compiling it. I forget what it is, but it's essentially the portability flag" —— @00:42:37

Jeff 记不清名字，这个开关是 `./configure --enable-load-relative`：把 `prefix` 变成相对于可执行文件位置的偏移，于是整个目录可以搬。注意它解决的是「路径偏移」，不解决「依赖库在哪」——下一节的 OpenSSL 和 glibc 就不在这个开关的管辖范围内。

<details markdown="1">
<summary>English</summary>

> "there's a prefix directory that gets hard coded as like, this is where Ruby is going to live" — @00:33:45

> "I didn't know anything about that really until I moved it and realized, oh, it's just looking for that old directory" — @00:33:56

This is not a Ruby quirk but the default of every autotools-style build. Move the install tree and these still point at the old path:

| Location | Content | After moving |
| --- | --- | --- |
| `RbConfig::CONFIG["prefix"]` | install root | points at a missing directory |
| `RbConfig::CONFIG["rubyhdrdir"]` | headers | C extensions cannot compile |
| gem `require_paths` | installed gems' `lib` | `require` fails |
| stdlib entries in `$LOAD_PATH` | `.rb` / `.so` | errors at startup |

How to check locally (no need to actually move anything):

```sh
ruby -e 'puts RbConfig::CONFIG.values_at("prefix", "rubyhdrdir", "rubylibdir")'
# /home/sky/.rbenv/versions/3.3.8
# /home/sky/.rbenv/versions/3.3.8/include/ruby-3.3.0
# /home/sky/.rbenv/versions/3.3.8/lib/ruby/3.3.0
```

Ruby has a portability switch of its own:

> "there is a flag that you can use when compiling it. I forget what it is, but it's essentially the portability flag" — @00:42:37

Jeff could not recall it; the flag is `./configure --enable-load-relative`, which makes `prefix` an offset relative to the executable so the tree can move. It only fixes path offsets — it says nothing about where dependent libraries live, which is the next section's problem.

</details>

## 三、OpenSSL 与 glibc：真正难的两块

> "Early experimental precompiled builds failed on OpenSSL and glibc compatibility" —— @00:36:38

OpenSSL 的问题是「它不一定会按你设的环境变量找证书」：

> "was open SSL out of the box, I guess doesn't look at the SSL cert file environment variable to look up where its certs are" —— @00:43:01

对可移植分发的意思是：**证书路径不能靠用户环境变量约定**，否则 TLS 在别人机器上就是随机失败。当前 `jdx/ruby` 的做法是把证书源做成一张有优先级的表（README 原文顺序）：

| 优先级 | 来源 | 路径 |
| --- | --- | --- |
| 1 | 标准 OpenSSL 覆盖 | `SSL_CERT_FILE`、`SSL_CERT_DIR` |
| 2 | 可移植 Ruby 专用覆盖 | `JDX_RUBY_SSL_CERT_FILE`、`JDX_RUBY_SSL_CERT_DIR` |
| 3 | 系统 bundle | `/etc/ssl/certs/ca-certificates.crt`、`/etc/pki/tls/certs/ca-bundle.crt` 等 |
| 4 | 随包 CA bundle | 最后的兜底 |

这比「给 OpenSSL 打补丁让它可重定位」（口播里的说法）更好维护：**优先级表是行为契约，补丁是行为分叉**。

glibc 的问题是另一类：Linux 上源码编译的 Ruby 会链接**构建机**的 glibc 符号版本，于是「在 Ubuntu 24.04 上构建的产物在 22.04 上跑不起来」。当前 `jdx/ruby` 的处理是「Linux 二进制在 `recipes/targets.yml` 里钉死的 manylinux2014 容器里构建」——把 ABI 基线钉在旧系统上，向后兼容新系统。

血统解释了为什么这事突然可行：`Homebrew/homebrew-portable-ruby`（Mike McQuaid 为 Homebrew 做的）→ `spinel-coop/rv-ruby`（Andre Arko 的 `rv`）→ `jdx/ruby`（mise fork + 加固）。口播提到的是同一条链（@00:34:01、@00:35:55），`jdx/ruby` README 的 `Thanks` 段落也确认了它。

<details markdown="1">
<summary>English</summary>

> "Early experimental precompiled builds failed on OpenSSL and glibc compatibility" — @00:36:38

OpenSSL's problem is that it may not look where you told it to:

> "was open SSL out of the box, I guess doesn't look at the SSL cert file environment variable to look up where its certs are" — @00:43:01

For portable distribution that means **certificate paths cannot rely on user environment variables**, or TLS randomly fails on other machines. `jdx/ruby` now expresses this as a priority table (order from the README):

| Priority | Source | Paths |
| --- | --- | --- |
| 1 | standard OpenSSL overrides | `SSL_CERT_FILE`, `SSL_CERT_DIR` |
| 2 | portable-Ruby overrides | `JDX_RUBY_SSL_CERT_FILE`, `JDX_RUBY_SSL_CERT_DIR` |
| 3 | system bundles | `/etc/ssl/certs/ca-certificates.crt`, `/etc/pki/tls/certs/ca-bundle.crt`, … |
| 4 | bundled CA | last-resort fallback |

That is easier to maintain than "patch OpenSSL to be relocatable" (the spoken version): **a priority table is a behavioural contract, a patch is a behavioural fork**.

glibc is a different class of problem: a Ruby compiled from source on Linux links against the **build machine's** glibc symbol versions, so "built on Ubuntu 24.04" fails on 22.04. `jdx/ruby` builds its Linux binaries inside the pinned manylinux2014 containers listed in `recipes/targets.yml` — pinning the ABI baseline to old systems so newer ones stay compatible.

The lineage explains why this became feasible: `Homebrew/homebrew-portable-ruby` (Mike McQuaid, for Homebrew) → `spinel-coop/rv-ruby` (Andre Arko's `rv`) → `jdx/ruby` (mise fork plus hardening). The episode describes the same chain (@00:34:01, @00:35:55), as does `jdx/ruby`'s README `Thanks` section.

</details>

## 四、寻址与分发：build revision、默认切换与 CalVer

二进制分发的隐痛是**坐标不够用**：

> "you can't access my old builds. So I'm using the GitHub releases like three, three, zero" —— @00:48:22

`3.3.0` 这种 tag 只能挂一个产物，重建一次旧产物就没了。用户环境不同、你要替换坏构建时，没有「`3.3.0+build.4`」这样的坐标可用。现在的解法正是补上这个坐标（[mise Ruby 文档](https://mise.jdx.dev/lang/ruby.html)）：

> jdx/ruby sometimes publishes a new build of a Ruby version without changing the version … Each build has its own release tag, such as `3.3.11-1` or `3.3.11-2`; mise still treats the version as `3.3.11`. — mise Ruby docs

配套是 `mise.lock` 钉 URL，而不是钉版本号：

```toml
[[tools.ruby]]
version = "3.3.11"

[tools.ruby."platforms.linux-x64"]
url = "https://github.com/jdx/ruby/releases/download/3.3.11-1/ruby-3.3.11.x86_64_linux.tar.gz"
```

```sh
mise lock ruby            # 重新解析到最新 build
mise install --force ruby # 按 lock 重装
```

也就是说：**版本号是可读坐标，URL 是可复现坐标**——CI 上钉后者，`mise.toml` 上写前者。默认切换的时间线：

| 时间 | 状态 | 依据 |
| --- | --- | --- |
| 2025-12-13 | 实验性：`mise settings ruby.compile=false` 才启用 | [讨论 #7268](https://github.com/jdx/mise/discussions/7268) |
| 2026-08-01 | **precompiled 成为默认**，缺失才回落源码 | [v2026.8.0](https://github.com/jdx/mise/releases/tag/v2026.8.0) |
| 现在 | `ruby.compile=true` 强制源码；`false` 表示只允许二进制 | [Ruby 文档](https://mise.jdx.dev/lang/ruby.html) |

一个容易被旧文章误导的点：`ruby.compile=false` 的语义**变了**。它在实验期是「启用 precompiled」，现在默认就是 precompiled，于是 `false` 变成「只允许 precompiled，装不到就失败」——在没有构建工具链的机器上这是正确选择，在需要打补丁的机器上是陷阱。

还有两个细节：二进制平台矩阵是 macOS arm64 + Linux arm64/x86_64（glibc，manylinux2014）；musl（Alpine）与 NixOS 默认仍然编译源码（`all_compile` 默认为真，官方标注该默认将在 2027.8.0 变更）。归档回退到 **Ruby 3.2**、构建不出来的版本直接跳过（口播，@00:47:52）。

CalVer 的破坏性变更走两步：`2026.4.0` 先警告，后续版本移除并在编译期 panic（口播，@00:56:59）。这条对写库的人有参考价值——**先让旧用法在运行时可见地警告一个版本，再让它编译不过**。

<details markdown="1">
<summary>English</summary>

The quiet pain of binary distribution is that **version coordinates are not enough**:

> "you can't access my old builds. So I'm using the GitHub releases like three, three, zero" — @00:48:22

A tag like `3.3.0` can hold exactly one artifact, so rebuilding destroys the old one. With varied user environments and bad builds to replace, there is no `3.3.0+build.4` to point at. Today's fix adds that coordinate ([mise Ruby docs](https://mise.jdx.dev/lang/ruby.html)):

> jdx/ruby sometimes publishes a new build of a Ruby version without changing the version … Each build has its own release tag, such as `3.3.11-1` or `3.3.11-2`; mise still treats the version as `3.3.11`. — mise Ruby docs

The companion is `mise.lock` pinning a URL rather than a version:

```toml
[[tools.ruby]]
version = "3.3.11"

[tools.ruby."platforms.linux-x64"]
url = "https://github.com/jdx/ruby/releases/download/3.3.11-1/ruby-3.3.11.x86_64_linux.tar.gz"
```

```sh
mise lock ruby            # 重新解析到最新 build
mise install --force ruby # 按 lock 重装
```

So: **a version is a readable coordinate, a URL is a reproducible one** — pin the URL in CI, write the version in `mise.toml`. The default switch timeline:

| Date | State | Source |
| --- | --- | --- |
| 2025-12-13 | experimental: requires `mise settings ruby.compile=false` | [discussion #7268](https://github.com/jdx/mise/discussions/7268) |
| 2026-08-01 | **precompiled becomes the default**, source build as fallback | [v2026.8.0](https://github.com/jdx/mise/releases/tag/v2026.8.0) |
| now | `ruby.compile=true` forces source; `false` allows binaries only | [Ruby docs](https://mise.jdx.dev/lang/ruby.html) |

One trap for readers of older posts: the meaning of `ruby.compile=false` **changed**. It used to enable precompiled builds; now precompiled is the default, so `false` means "binaries only, fail otherwise" — correct on hosts without a toolchain, a trap when you need to patch Ruby.

Two more details: the platform matrix is macOS arm64 plus Linux arm64/x86_64 (glibc, manylinux2014); musl (Alpine) and NixOS still compile from source by default (`all_compile` defaults to true, and the docs mark that default as changing in 2027.8.0). The archive falls back to **Ruby 3.2** and skips versions that fail to build (spoken, @00:47:52).

CalVer breaking changes take two steps: `2026.4.0` warns first, a later release removes the code and panics at compile time (spoken, @00:56:59). Worth copying: **make the old usage visibly warn for one release before it stops compiling**.

</details>

## 五、shims vs PATH：延迟账

这是整期最「硬」的一段，因为有可量化的代价。两种激活方式的机制不同：

| 模式 | 机制 | 代价 |
| --- | --- | --- |
| shims | shim 是**指向 mise 二进制的 symlink**；`argv[0] != "mise"` 即进入 shim 模式（@00:15:50） | 每次调用约 **10–15 ms**（口播，@00:17:05） |
| PATH / env 激活 | 每个 prompt 重新计算环境变量（@00:16:30） | 有约 **4 ms** 的快速路径，检测到没变化就直接返回（口播，@00:17:24） |

两条结论值得抄：

1. **shims 每次调用都解析**（`mise.toml` / `.tool-versions`），所以它在 Docker 里更可靠（@00:18:09）；
2. **PATH 模式只在交互 shell 生效**，所以 mise 在 Bash/Zsh/Fish 里都挂了 `chpwd` 钩子来近似「cd 时切换」（@00:17:49）——这就是「改了 `mise.toml` 但只有新开窗口生效」这类抱怨的来源。

v2026.8.0 的自测给了一组当期的数字（维护者在 AMD Ryzen 9 7950X3D 上测的 Linux x64 官方二进制，预热 20 次、测量 200 次）：

| 工作负载 | v2026.7.18 | v2026.8.0 |
| --- | ---: | ---: |
| Node shim dispatch | 6.990 ms | **5.929 ms**（−15.2%） |
| `current` | 7.667 ms | 6.961 ms（−9.2%） |

这些数字和方法学都写在发布说明里，比口播的 10–15 ms 更贴近现在的实现——**shim 派发的目标区间已经不是 10 ms 级，而是 5–6 ms 级**。顺带一提，`which ruby` 指向 shim 而不是真实二进制，是 Jeff 自己承认的 shim 模式最大缺点。

「用 Rust 还是 Go 写这个工具」也因此不是口味问题：shell 扩展每次 prompt 都跑，处于延迟关键路径上（@00:22:36）；同理，任何「每次命令都过一次代理进程」的设计，都要先算清这层固定开销。

<details markdown="1">
<summary>English</summary>

The most concrete stretch of the episode, because the cost is quantifiable. The two activation modes differ mechanically:

| Mode | Mechanism | Cost |
| --- | --- | --- |
| shims | a shim is a **symlink to the mise binary**; `argv[0] != "mise"` selects shim mode (@00:15:50) | about **10–15 ms** per call (spoken, @00:17:05) |
| PATH / env activation | recomputes environment variables per prompt (@00:16:30) | a **~4 ms** fast path when nothing changed (spoken, @00:17:24) |

Two conclusions worth copying:

1. **Shims resolve on every call** (`mise.toml` / `.tool-versions`), which makes them more reliable in Docker (@00:18:09);
2. **PATH mode only applies to interactive shells**, so mise installs `chpwd` hooks in Bash/Zsh/Fish to approximate "switch on cd" (@00:17:49) — the source of "I edited `mise.toml` but only new windows see it".

v2026.8.0's own benchmark gives current numbers (maintainer-run on Linux x64 official binaries, AMD Ryzen 9 7950X3D, 20 warmups, 200 measured runs):

| Workload | v2026.7.18 | v2026.8.0 |
| --- | ---: | ---: |
| Node shim dispatch | 6.990 ms | **5.929 ms** (−15.2%) |
| `current` | 7.667 ms | 6.961 ms (−9.2%) |

Both numbers and methodology are in the release notes and are closer to today's implementation than the spoken 10–15 ms — **shim dispatch now targets 5–6 ms, not 10**. Also, `which ruby` pointing at a shim rather than the real binary is the biggest drawback Jeff admits to.

Which explains why "Rust or Go" is not a taste question: the shell extension runs on every prompt, on the latency-critical path (@00:22:36); any design where every command passes through a proxy process has to account for that fixed cost first.

</details>

## 要做什么

| 场景 | 动作 |
| --- | --- |
| 需要一个不污染用户环境的 Ruby | `mise use -g ruby@3.3.11`（默认走 `jdx/ruby` 二进制）；要源码构建则 `mise settings ruby.compile=true` |
| CI 里要可复现 | 提交 `mise.lock`，钉住 `.../3.3.11-1/...tar.gz` 这类 URL；换 build 时 `mise lock ruby && mise install --force ruby` |
| 机器没有编译工具链 | `mise settings ruby.compile=false`（只允许二进制，缺失即失败） |
| Alpine / NixOS / musl | 预期编译源码；或自建二进制后配 `ruby.precompiled_url` + `ruby.precompiled_arch` / `_os` |
| 怀疑 Ruby 装到了错的目录 | `ruby -e 'puts RbConfig::CONFIG["prefix"]'`；自己编译可移植版加 `--enable-load-relative` |
| TLS 在别人机器上偶发失败 | 别依赖 `SSL_CERT_FILE` 一定生效；按 `SSL_CERT_FILE` → `JDX_RUBY_*` → 系统 bundle → 随包 CA 的顺序排查 |

<details markdown="1">
<summary>English</summary>

| Case | Action |
| --- | --- |
| Needing a Ruby that does not pollute the user's environment | `mise use -g ruby@3.3.11` (binaries from `jdx/ruby` by default); `mise settings ruby.compile=true` to build from source |
| Reproducible builds in CI | Commit `mise.lock` pinning URLs like `.../3.3.11-1/...tar.gz`; on a new build run `mise lock ruby && mise install --force ruby` |
| A host with no toolchain | `mise settings ruby.compile=false` (binaries only; fails when none exist) |
| Alpine / NixOS / musl | Expect source builds, or host your own binaries and set `ruby.precompiled_url` with `ruby.precompiled_arch` / `_os` |
| Suspecting Ruby was installed to the wrong place | `ruby -e 'puts RbConfig::CONFIG["prefix"]'`; add `--enable-load-relative` to your own portable build |
| TLS failing intermittently on other machines | Do not assume `SSL_CERT_FILE` wins; check `SSL_CERT_FILE` → `JDX_RUBY_*` → system bundles → bundled CA |

</details>

## 参考

- [Remote Ruby #341 — Jeff Dickey on mise](https://www.remoteruby.com/2260490/episodes/18785026)（口播时间戳以此为准）
- [mise Ruby 文档](https://mise.jdx.dev/lang/ruby.html)：precompiled 默认、`ruby.compile`、平台矩阵、重建 tag 与 `mise.lock`
- [mise v2026.8.0 发布说明](https://github.com/jdx/mise/releases/tag/v2026.8.0)（2026-08-01）：precompiled Ruby 成为默认、shim 延迟基准
- [mise 讨论 #7268：Precompiled Ruby Binaries](https://github.com/jdx/mise/discussions/7268)（2025-12-13）：实验期启用方式与平台支持
- [jdx/ruby](https://github.com/jdx/ruby)：产物命名、manylinux2014 构建、证书查找优先级、血统与 SLSA provenance
- 站内：[Remote Ruby 技术摘录](/posts/remote-ruby-technical-notes/)（多期对照，含本期 §一）
