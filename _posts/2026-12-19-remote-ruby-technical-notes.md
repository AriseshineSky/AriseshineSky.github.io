---
title: "Remote Ruby 技术摘录：可移植 Ruby、YJIT 的 16%、Puma 的 threat model"
date: 2026-12-19 21:40:00 -0600
categories: [ruby, notes]
tags: [ruby, rails, podcast, performance, yjit, sidekiq, active-storage, security, ci, zeitwerk, prism]
description: >-
  把 Remote Ruby 379 期访谈里真正有技术含量的部分挑出来：mise 的 precompiled Ruby 为什么难做、
  YJIT 从 railsbench 的 50% 掉到生产的 10–16%、Roundhouse 把 Rails 当规格编译到 24,000 rps、
  Sidekiq 滚动部署的 NameError 竞态、Active Storage 表单的四个坑、sanitizer 为什么必须解析成树、
  Zeitwerk 的 const_missing 路线为什么"根本受限"，以及 Puma 仓库里已经落地的 AI 贡献政策。
  每条都带原文时间戳与出处链接，能查到原话。
---

> 素材：Remote Ruby（remoteruby.com，Buzzsprout 2260490），RSS 全量 379 期；
> 本地用 `whisper.cpp`（`ggml-small.en`）转写 12 期高密度访谈，逐条回听核对引文；口播数字都标了"口播"。
> 仓库里能验证的（Rails 源码、Puma 的 `AGENTS.md` / `CONTRIBUTING.md`、Roundhouse 仓库）我单独核过，标"核对"。

这是一份**技术摘录**，不是访谈综述。闲聊、招人、会议、商业模式全部剔除；留下来的要么是数字，要么是机制，要么是"这个坑长什么样、怎么修"。

## TL;DR

- **可移植 Ruby 的核心障碍是编译期烧死的 `--prefix`**：mise 把 Homebrew 的 portable Ruby 接过手，还要给 OpenSSL 打补丁（它不认 `SSL_CERT_FILE`），2026-08-01 才默认切换（§一）。
- **YJIT 的 50% 是 railsbench 的数字，生产是 10%（3.2）→ 16–18%（录制时）**；Rails 7.2 的 `load_defaults` 直接 `self.yjit = true`，而 YJIT 真正开启的时机在 **initializer 之后**（`finisher.rb` 的 `initializer :enable_yjit`）（§二）。
- **同一份 Rails 代码**：CRuby+YJIT 326 rps、JRuby 1,000 rps、Roundhouse 编译后 3,300 / 24,000 rps——代价是"把 Rails 当规格、把部署目标当编译开关"（§三）。
- **GitHub Actions 的三个真实墙**：`GITHUB_TOKEN` 单仓、Caddy on-demand TLS 的 `ask` 被模块化后没法注入 header、GCC 15 让 Ruby 3.1 必须显式 `-std=gnu17`（§四）。
- **滚动发布时 Sidekiq 抛的 `NameError` 不是 bug 而是自愈路径**：旧 worker 反序列化新 payload 失败 → retry → 恢复；要治的是噪音，不是异常本身（§五）。
- **Active Storage 的"编辑即清空"有确定成因**：`multiple: true` 生成 `name[]` + Rails 附带的 hidden reset 字段 → 提交空数组 → `has_many_attached` 赋值即替换（§六）。
- **sanitizer 必须是树操作**：Action Text 只有全局 tag/attr 白名单，"HTML4 解析、HTML5 渲染"本身就是一类漏洞（§七）。
- **经典 autoloader 不是有 bug 而是路线受限**：`const_missing` 拿到的信息不足以复现 Ruby 的常量查找（§八）。
- **Puma 已经把"AI 贡献政策"写成了文件**：`AGENTS.md` + `governance/CONTRIBUTING.md` + `.github/APPROVED_CONTRIBUTORS`，unapproved 的 first-time PR 由 CI 自动关闭（§十一）。

<details markdown="1">
<summary>English · TL;DR</summary>

Portable Ruby breaks on the compile-time `--prefix`, so mise forked Homebrew's portable build, patched OpenSSL (it ignores `SSL_CERT_FILE`), and made precompiled Rubies the default from 2026-08-01.

YJIT's headline 50% is railsbench; production went from ~10% (3.2) to 16-18%. Rails 7.2 sets `self.yjit = true` in `load_defaults`, and YJIT is actually enabled by a finisher initializer — after initializers, not at boot.

Roundhouse treats Rails as a spec and the deployment target as a compiler flag: 326 rps (CRuby+YJIT) → 1,000 (JRuby) → 3,300 → 24,000 rps.

GitHub Actions hits three walls: repo-scoped `GITHUB_TOKEN`, Caddy's module-based on-demand TLS `ask` that can't inject headers, and GCC 15 breaking old Rubies unless `-std=gnu17`.

A Sidekiq `NameError` during rolling deploys is the self-healing path, not the bug. Active Storage's "edit wipes attachments" comes from `multiple: true` plus the hidden reset field. Sanitizers must operate on a parsed tree. The classic autoloader was fundamentally limited, not buggy. And Puma now ships an explicit AI contribution policy in `AGENTS.md`.

</details>

## 零、怎么筛的，以及这份摘录的边界

379 期里大多数是"两个 Rails 开发者聊天"，技术上密度不高。我的筛法是：标题/节目简介里出现**具体系统**（Ruby 分发、JIT、解析器、CI、存储、服务器），或者嘉宾是这些系统的作者。最后转写并逐条核对了 12 期；每一期都另写了一篇带源码与机制拆解的单期精读：

| 期号 | 主题 | 密度 | 单期精读 |
| --- | --- | --- | --- |
| #379 | Nate Berkopec 2：security.md、rack-proof（Lean）、Puma 政策 | 高 | [威胁模型与差分 oracle](/posts/remote-ruby-379-threat-model/) |
| #369 | Rails at Scale：Ractor、Roundhouse、RubyGems trusted publishing | 高 | [Rails 当规格与基础设施账单](/posts/remote-ruby-369-rails-at-scale/) |
| #360 | GitHub Actions 深潜 | 高 | [CI 的三道墙与滚动发布 NameError](/posts/remote-ruby-360-github-actions/) |
| #351 | Sidekiq 队列、Active Storage | 高 | [多附件清空与队列命名](/posts/remote-ruby-351-active-storage-sidekiq/) |
| #341 | Jeff Dickey：mise、precompiled Ruby | 很高 | [可移植 Ruby 与 shim 延迟账](/posts/remote-ruby-341-mise-portable-ruby/) |
| #337 | Kevin Newton：Prism、Psych-Pure、Exreg | 高 | [Prism、Pike VM 与注释保留](/posts/remote-ruby-337-prism-parsers/) |
| #315 | Marco Roth：Herb | 高 | [把 ERB 解析成树](/posts/remote-ruby-315-herb-erb/) |
| #275 | Mike Dalessio：HTML 解析、sanitizer、sqlite3 gem | 很高 | [sanitizer 的树边界与版本错配](/posts/remote-ruby-275-html-sanitizer/) |
| #152（编号缺失） | Tom Rossi：Buzzsprout 规模化 | 高 | [600 ms 与 variant URL 契约](/posts/remote-ruby-152-buzzsprout-scaling/) |
| #225 | 国分崇志：Optimizing Ruby JIT Compilers | 很高 | [YJIT 的取舍：5% 到 16–18%](/posts/remote-ruby-225-yjit-optimization/) |
| #150 | 国分崇志：Yuh-Jit | 很高 | [YJIT 进 3.1 那年的基准分布](/posts/remote-ruby-150-yjit-intro/) |
| #188 | Xavier Noria：Zeitwerk | 高 | [常量槽位与自动加载边界](/posts/remote-ruby-188-zeitwerk/) |

两点边界，先说清楚：

1. **口播数字未经复现**。所有 rps、毫秒、百分比都是嘉宾在节目里说的，我原样引用并标注"口播"。要当基准用，得自己跑。
2. **ASR 会改名字**。`Yjet` = YJIT、`prison` = Prism、`rock` = Rack、`cloud` = Claude、`Meese` = mise。引文保留原始拼写（因为要对得上音频），解释里用正确写法。

---

## 一、为什么"可移植的 Ruby"是 Ruby 生态最难的一块

Jeff Dickey（jdx，mise 作者）这期是整份摘录里信息密度最高的一期。他的起点不是版本管理器，而是 **Heroku CLI 从 Ruby 重写成 Node** 这件事：

> "portable Ruby was a problem. 'Cause that was the biggest issue we had" —— @00:02:17

具体失败长这样：一个项目目录里有 Ruby 1.8.7，进了 `PATH`，Heroku CLI 就跑不起来（@00:03:46）。结论不是"修 CLI"，而是"**CLI 必须被沙箱化，永远不碰用户的 PATH**"（@00:04:06）。这条经验解释了 mise 后面所有的设计取舍。

### 1.1 `--prefix` 是硬编码的

> "there's a prefix directory that gets hard coded as like, this is where Ruby is going to live" —— @00:33:45

> "I didn't know anything about that really until I moved it and realized, oh, it's just looking for that old directory" —— @00:33:56

这是 Ruby 分发的物理约束：`RbConfig::CONFIG["prefix"]`、`rubyhdrdir`、gem 的 `require_paths` 全部指向编译时的路径。把安装树搬走，解释器就找不到 `$LOAD_PATH` 里的标准库。

Ruby 自己有一个 portability 编译开关：

> "there is a flag that you can use when compiling it. I forget what it is, but it's essentially the portability flag" —— @00:42:37

（核对：`./configure --enable-load-relative` 就是干这件事的——把 `prefix` 变成相对于 `$ORIGIN` 的偏移。Jeff 记不清名字，但这个选项确实存在。）

### 1.2 真正难的是 OpenSSL 和 glibc

> "was open SSL out of the box, I guess doesn't look at the SSL cert file environment variable to look up where its certs are" —— @00:43:01

> "Early experimental precompiled builds failed on OpenSSL and glibc compatibility" —— @00:36:38

OpenSSL 会忽略 `SSL_CERT_FILE`，于是 mise **给 OpenSSL 打补丁**让它可重定位。第一波实验构建就是挂在 OpenSSL + glibc 组合上。基础是 Homebrew 那套 portable Ruby（Mike McQuaid 为 Homebrew 做的），Andre Arko 的 `rv` 项目把这件事往前推了一段，mise 再 fork + 加固（@00:34:01、@00:35:55）。

### 1.3 版本寻址的坑：release tag 里没有 build revision

> "you can't access my old builds. So I'm using the GitHub releases like three, three, zero" —— @00:48:22

也就是 `3.3.0` 这种 tag 只能有一个构建产物；重新构建一次，旧产物就没了。对上游（ruby-build 式的"源码编译"）无所谓，对二进制分发就是个真问题：用户环境不同、你要替换坏构建时，没有"3.3.0+build.4"这样的坐标可用。

其他可操作细节：

- 归档回退到 **Ruby 3.2**，构建不出来的版本直接跳过（@00:47:52）。
- **2026-08-01 起 precompiled 成为默认**（@00:37:10）。
- mise 用 CalVer，破坏性变更分两步：`2026.4.0` 先警告，后续版本移除并在编译期 panic（@00:56:59）。

### 1.4 shims vs PATH：不是宗教问题，是延迟问题

这是这期最"硬"的一段，因为有具体代价：

| 模式 | 机制 | 代价 |
| --- | --- | --- |
| shims | shim 是 **指向 mise 二进制的 symlink**；`argv[0] != "mise"` 即进入 shim 模式（@00:15:50） | 每次调用 ~10–15 ms（@00:17:05） |
| PATH/env 激活 | 每个 prompt 重新计算环境变量（@00:16:30） | 有 ~4 ms 的快速路径，检测到没变化就直接返回（@00:17:24） |

值得抄的两条结论：

1. **shims 每次调用都解析**（`mise.toml` / `.tool-versions`），所以它在 Docker 里更可靠（@00:18:09）；
2. **PATH 模式只在交互 shell 生效**，所以 mise 在 Bash/Zsh/Fish 里都挂了 `chpwd` 钩子来近似"cd 时切换"（@00:17:49）——这就是"改了 `mise.toml` 但只有新开窗口生效"这类抱怨的来源。

顺带一提，shim 的诊断成本：`which ruby` 指向 shim 而不是真实二进制，Jeff 自己说这是 shim 模式最大的缺点。这也解释了为什么"用 Rust 还是 Go 写这个工具"不是口味问题——shell 扩展在每次 prompt 上都跑，是延迟关键路径（@00:22:36）。

---

## 二、YJIT：50% 是 railsbench，16% 才是生产

两期 JIT 访谈（2023 的国分崇志、2021 的 YJIT 介绍）合起来正好是"为什么 MJIT 失败了、YJIT 怎么活下来"。

### 2.1 MJIT 的死因：批量 + C 编译器

> "By doing so, MJIT also successfully optimized Rails bench by something like 5%" —— @00:17:40

JIT 把方法攒起来生成**一个 C 文件**再编译，速度只涨 5%，但：

> "It actually takes minutes to compile the whole set of methods" —— @00:18:06

> "MJIT's single-C-compiler design is why it regressed on Rails workloads" —— @00:12:58

教训是**内存布局**：批量编译把方法体集中放置，本身就改变了 hot path 的 cache 行为，收益和 warmup 成本互相抵消。

### 2.2 YJIT 的三个机制

1. **自己发射机器码**，不经 C 编译器（@00:20:45）——于是能控制代码布局，这才有 Ruby 3.2 的 code GC 和 ARM64（@00:21:35）。
2. **基本块 = 无分支段**，任何 `if` 都切块（@00:23:04）；未编译的代码先放一个 **stub 回调编译器**（@00:23:23）。
3. **惰性版本化**：没走到的分支永远不编译（@00:24:07）。这解释了为什么 warmup 重要——Shopify 的应用大约 **每 20 分钟部署一次**（@00:24:27），warmup 太长等于每次部署都在交税。

### 2.3 数字：从 10% 到 16–18%

> "In benchmarks, we were seeing something like 50% speed up in Rails Bench, but in production, it's not that easy" —— @00:24:57

> "as of 3.2, that was something like 10% faster in the main storefront rendering application. And today, I think it's going up to something like 16% or 18%" —— @00:25:20

2021 那期的基准分布也值得记：ActiveRecord ~1.3x、Jekyll ~1.1x、Optcarrot ~1.6x、railsbench ~1.2x（@00:16:50–@00:17:00）。**越接近纯计算越赚，越接近 I/O + 模板越不赚**——和 50% vs 16% 是同一件事。

### 2.4 寄存器分配器：3.2 管临时值，3.3 管局部变量

> "Ruby local variable is still on memory for Ruby 3.2, but for 3.3, we want to use registers for Ruby local variables" —— @00:41:28

3.2 加的是**跨指令临时值**留在寄存器（@00:40:45）；3.3 才轮到局部变量。这条对写 Ruby 的人有直接含义：局部变量多的热方法，在 3.2 上仍是一次次内存读写。

### 2.5 Rails 侧：YJIT 到底什么时候开（核对 Rails 源码）

这期节目里 Mike Dalessio 说了一句很关键的话：

> "Rails will enable YJIT if it can now in Rails 7.2. But what's cool about it is where it turns on YJIT. It's not immediately on Ruby boot" —— @00:44:10

核对 `rails/rails` main（commit `5b9b7c2586ceab4a45a42d5a41706025004c1064`）确实如此：

- `railties/lib/rails/application/configuration.rb:90` — `@yjit = false`
- `:327` — `load_defaults "7.2"` 里 `self.yjit = true`
- `:351` — `load_defaults "8.1"` 改成 `self.yjit = !Rails.env.local?`（开发/测试默认不开，因为会重定义方法）
- `railties/lib/rails/application/finisher.rb:233-243` — `initializer :enable_yjit` 里才真正 `RubyVM::YJIT.enable(**options)`

三个可抄的点：

1. **`config.yjit` 不是布尔开关**：源码里 `options = config.yjit.is_a?(Hash) ? config.yjit : {}`，也就是说你可以写 `config.yjit = { mem_size: ... }`，直接透传给 `RubyVM::YJIT.enable`。
2. **ZJIT 优先**：同一个 initializer 里先看 `config.zjit`，因为"一次只能开一个 JIT"。
3. **在 initializer 之后开**，是为了让编译目标落在应用代码上，而不是框架启动那一堆只跑一次的东西。想让 YJIT 提前生效，得自己 `RubyVM::YJIT.enable`。

---

## 三、并发与编译：Ractor 和 Roundhouse

### 3.1 Ractor-safe 不是"库改一改"

Shopify 发了一份把 Rails 应用改成 Ractor-safe 的实操指南（@00:18:05），障碍很具体：

> "A Ractor-safe replacement for concurrent-ruby is still missing, since it only guarantees thread safety, not Ractor safety" —— @00:20:09

线程安全（共享可变状态 + 锁）和 Ractor 安全（**不允许共享**可变状态）是两个方向相反的约束。这条值得记住：**你不能靠"我们已经 thread-safe 了"来论证 Ractor-ready**。

### 3.2 Roundhouse：把 Rails 当规格

> "Roundhouse treats Rails as a specification and the deployment target as a build flag rather than a runtime choice" —— @00:20:57

它把同一个 Rails 应用编译成 Rust/Swift 二进制、TypeScript bundle、Crystal/Go 服务、Elixir OTP 应用、Kotlin/C#、Python 项目，或者 Spindle 编译后的 Ruby（@00:21:12）。关键是**把"每请求都不会变的决定"提到编译期**：

> "Roundhouse makes once at transpile time. Only the per request residue survives at runtime" —— @00:26:31

关联、校验、模板这些"每个请求结果都一样"的东西全部静态化。

口播基准（同一台 Linux x86 机器，blog fixture 渲染 HTML index）：

| 形态 | rps |
| --- | --- |
| Rails on CRuby + YJIT | 326 |
| Rails on JRuby | ~1,000 |
| Roundhouse → CRuby + YJIT | ~3,300 |
| Roundhouse → JRuby | **24,000** |

（@00:25:16、@00:25:24、@00:25:40。都是口播，没有公开的 harness，别当基准用。）

核对：`roundhouse-rb/roundhouse` 仓库存在，语言 Rust，描述就是原话 "Rails as a specification; the deployment target is a build flag"。它是**实验**，不是"你明天就能用"的东西——但它指出的方向（把 Rails 的隐式契约变成显式规格）比数字更有价值。

### 3.3 另一条路：Spindle

> "Spindle compiles Ruby source code into standalone native executables, performs whole program type inference and generates optimized C code" —— @00:40:21

全程序类型推断 + 生成 C + 单个自包含二进制。配合 Nate（§十一）说的"如果能把 Ruby 子集翻译成 Lean"，就是同一条线上的两个方向：**给 Ruby 找一个可验证的中间表示**。

---

## 四、CI：GitHub Actions 的三个真实墙

### 4.1 `GITHUB_TOKEN` 是单仓的

跨仓库 checkout 直接失败，因为 `GITHUB_TOKEN` 只作用于当前仓库（@00:02:35）。干净的解法是 **org 私有的 GitHub App**：

> "GitHub App installation tokens are ephemeral (about an hour), unlike long-lived personal access tokens" —— @00:03:39

对比 PAT：PAT 长期有效、一旦泄露就是长期风险；installation token 一小时过期，权限还能按安装粒度裁剪。这是"为什么你该把 CI 里的 PAT 换成 App"的标准答案。

### 4.2 Caddy on-demand TLS 的 header 注入死路

自动给**未知域名**签证书要走 on-demand TLS，而 Caddy 会先问应用"这个域名能不能签"。旧版本可以配 `ask` 端点；新版把 `ask` 换成了模块：

> "Caddy replaced the configurable `ask` endpoint with a module that does the same thing but allows no configuration" —— @00:12:37

于是"在 ask 请求里加 header"这件事没法做了（@00:11:33）。他们最后的绕法很具体：

> "was create an additional Caddy host in there. So like pick a number like local host 5,000 and then have the on-demand TLS request go to that" —— @00:13:18

也就是**再起一个 Caddy host 做内部反向代理**，由它来加 header、路由到上游。这类"配置层被产品化后能力反而变窄"的坑，比 API 变更更常见。

### 4.3 数字：15 万分钟 / 4.3 万次

> "we've used almost 150,000 minutes on actions. Cross 43,000 runs" —— @00:22:17

到这个量级，self-hosted runner 就从"想省钱"变成"必须算的账"。

### 4.4 GCC 15 / Ubuntu 26.04 把老 Ruby 打死

新服务器默认上 Ubuntu 26.04 LTS，结果预编译老 Ruby 全挂（@00:26:55）。根因拆得很细：

> "it's using GCC version 15, which has changed some defaults considerably. So like I could get 3.1 to compile" —— @00:27:25

- Ruby **3.1** 需要显式 `-std=gnu17` 才能过 GCC 15（默认标准变了）；
- Ruby **2.6** 即使禁用 MJIT 也过不去，因为 **MJIT 头文件**仍被编译（@00:27:48），所以只给最新的 2.6 打预编译。

这是"维护老版本的真正成本"的教科书例子：不是补丁难写，是**工具链默认值变化**会主动来打你。

### 4.5 CI 抓到的真 bug

顺手一条：用 Prism 编译 AWS SDK 的 `client api.rb` 时**段错误**（@00:24:57）。这类"解析器在真实巨型生成代码上炸"的 bug，只有把 CI 铺开到足够多的真实项目才会暴露。

---

## 五、滚动发布：Sidekiq 的 `NameError` 是自愈信号，不是 bug

这是我觉得最值得抄的一段运维推理。场景：新代码入队了一个**新 job 类**，而还没重启的旧 worker 正在消费同一个队列。

> "And the new code enqueues the new job and old worker picks it up and tries to materialize the class from the queue payload" —— @00:32:11

> "The old worker cannot materialize the constant from the queue payload and raises NameError" —— @00:32:20

关键结论：**Sidekiq 默认开重试**，所以这个 job 会被重新排队、等新 worker 起来后成功（@00:32:44）。也就是说这个 `NameError` 是**发布过程中的正常瞬态**，Active Job 同理。真正的问题是把它当错误上报，把 error tracker 打满。

三条处理：

1. **不要为此改重试机制**——它是自愈的。
2. **程序化忽略**：Mike Perham 的建议是 `NameError` 且 `retry_count < N` 时直接忽略，不上报（@00:35:54）。
3. **删 job 类要分两次发布**：先发一个 no-op 版本、删掉所有调用方，下一版再删类（@00:33:27）。这样"队列里还有旧 payload"的窗口就不存在了。

同样的形状可以用在**任何**"payload 里只有类名字符串"的异步系统上：Sidekiq、Active Job、Resque、Kafka 的 JSON 事件都算。

---

## 六、Active Storage：四个坑，每个都有确定成因

这期（#351）把"编辑页上传"这个所有人都写过、又都写错过的东西拆得极细。

### 6.1 为什么单附件编辑不会清空

> "A file input with no selection is not submitted at all" —— @00:20:54

HTML 的基础行为：用户没选文件，该字段就不在请求里。所以 `has_one_attached` 的编辑表单天然安全。

### 6.2 为什么多附件会清空

两件事叠在一起：

1. `multiple: true` 会让 form builder 把字段名生成成 `name[]`（@00:21:46）——标记成数组；
2. Rails 会为**多选文件字段**额外输出一个 **hidden 的 reset 字段**（@00:22:04）：

> "but only for multiple select file fields. And then that resets it" —— @00:22:04

于是"用户没选文件"也会提交一个空数组，而 Rails 6/6.1 之后 `has_many_attached` 的赋值语义是**替换整个集合**（@00:22:49）——所有图被 purge。

### 6.3 正确写法：把已有附件用 signed ID 重新提交

> "The workaround posts hidden inputs holding each file's signed global ID" —— @00:23:30

```erb
<%# 已有附件：同名字段传 signed id 字符串，Rack 会把它和上传文件分开 %>
<% @post.images.each do |image| %>
  <%= hidden_field_tag "post[images][]", image.signed_id %>
<% end %>
<%= form.file_field :images, multiple: true %>
```

机制：所有值共用一个 param 名，Rack 解析时区分**上传文件对象**和**普通字符串**（@00:23:43）；字符串按 GlobalID 解析回已有附件，上传文件当作新文件（@00:23:59）。

### 6.4 `_destroy` 不适用于附件

> "The `_destroy` convention belongs to accepts_nested_attributes_for and does not apply directly to Active Storage attachments" —— @00:26:49

`has_many_attached` 不是 nested attributes，所以没有 per-record 的 `_destroy`（@00:27:24）。要删只能：传 signed ID + 显式 purge，或者自己写表单。

单附件的删除还有个反直觉点：**删除按钮必须在 file field 之前插一个空 hidden 字段**，否则新上传会被忽略（@00:26:14）——因为同名字段里"后出现的值"才会覆盖。

### 6.5 两个性能数字

> "Rendering 50 reviews causes 50 attachment queries; a `with_attached_images` scope preloads them" —— @00:37:49

> "Each 150px variant URL forces libvips to generate the variant on first request and persist it" —— @00:39:20

列表页渲染 50 条记录 = 50 次附件查询；`with_attached_*` 是标准的 N+1 解。变体更阴：**第一次请求才生成**，所以"上线后页面卡、图是破的"是很典型的现象。解法是**上传时预生成变体**，并放到独立队列：

> "have a separate queue just for that so that it's not like the main jobs" —— @00:41:04

队列命名两种流派：Sidekiq wiki 建议**按紧急度**命名；Gusto 用**按延迟**命名——

> "Gusto's approach was like latency based queue names. So within 30 seconds, within five minutes and so on" —— @00:43:50

按延迟命名更好排优先级预算：你能直接回答"这个队列的 SLA 是多少"，而不是"critical 到底多 critical"。

---

## 七、sanitizer：为什么必须解析成树

Mike Dalessio（Nokogiri / Loofah 作者）这期把 Rails 的 HTML 清洗史讲完了。

### 7.1 白名单的粒度问题

> "I guess I'm adding this attribute and it's allowed anywhere" —— @00:07:19

Action Text 暴露的只有**全局 tag 名单 + 全局属性名单**，所以加一个属性 = 这个属性在所有标签上都合法。而同一个属性名在不同标签下含义不同（`href` 在 `<a>` 和 `<link>` 上完全不是一回事），扁平白名单表达不了。

### 7.2 从正则到树

Rails 最初的 sanitizer 来自 2000 年代中期的 wiki，**用正则而不是真解析器**（@00:08:20）。正则引擎的 CVE 逼着 Rails 重写（@00:09:16），最后采用 Loofah 作为解析后端（@00:09:33）。但 Rails 内的那份实现开始 **drift**：

> "Rails' reimplementation of Loofah drifted, so upstream fixes appeared in Rails months late" —— @00:11:27

这是"下游 vendor 上游"的通用教训：每次上游修一个绕过，下游要再追一遍。

### 7.3 SVG 会切换解析模式

> "Encountering an `<svg>` tag switches HTML parsers into a different parsing mode entirely" —— @00:18:16

所以 SVG 需要**单独的属性白名单**（@00:17:41），而且这个白名单一旦放宽，动画面向的攻击面直接打开。`sanitize` gem 提供的是 per-tag 规则（`a` 上允许 `href`，`link` 上不允许），这是比 Rails 内置更细的一档。

### 7.4 最值得记的一条：解析版本 ≠ 渲染版本

> "and then rendered in a browser that thinks it's HTML five, you can actually introduce vulnerabilities that way" —— @00:31:06

服务端把内容当 **HTML4 解析并清洗**，浏览器当 **HTML5 解析并渲染**，两边对同一段字节的树形理解不同 → 出现"清洗后仍然可注入"。这是一类结构性漏洞，不是某个正则写漏了。修法只有一个方向：**服务端和浏览器用同一套解析规则**。

### 7.5 sqlite3 gem 的两个数字

- 旧调用约定的 deprecation **警告挂了 14 年**，`sqlite3` 2.0 才删（@00:31:58）；
- 单文件 amalgamation 编译要 **20–30 秒**，发生在 `gem install` 时（@00:32:50）——所以有了预编译 gem。

还有个细节：`sqlite3`、`amalgalite`、`extralite` 三个 gem 对"长事务里怎么释放 GVL"各有策略（@00:34:59）。想理解 Ruby 里 C 扩展的并发代价，这是一个特别好的对照样本。

---

## 八、Zeitwerk：常量是"槽位"，不是类型

Xavier Noria 这期最反直觉的一句是：

> "Ruby 的 `class` / `module` 关键字只是创建类对象并存进常量" —— @00:41:43

> "常量与类对象完全解耦：常量只是存储槽，不是类型/命名空间实体" —— @00:41:51

于是：常量可以被删除、被重新指向。所以**不能靠常量名推断类身份**——这正是经典 autoloader 的隐含假设。

### 8.1 经典 autoloader 不是有 bug

> "The problem is that the technique, the classic autoloader used was fundamentally limited" —— @00:44:11

原因是 `const_missing` 拿到的信息不足，而且**执行上下文不足以复现 Ruby 的常量查找全过程**（@00:44:23）。不是"实现得不好"，是钩子本身没有足够信息。想清楚这一点是 2010/2011，但直到 **2018** Ruby 才有了能落地的能力（@00:46:25）。

迁移时间线：Rails 6.0/6.1 双加载器并存 → **Rails 7 不再随框架发布经典加载器**（@00:54:43）。

### 8.2 三个日常会踩的坑

1. `Zeitwerk.for_gem` 一行接入，但**不处理带连字符的 gem**（`folks-bar` → `lib/folks/bar.rb`），要自己按惯例处理（@00:50:11）。
2. `lib/rails/generators` 这类目录会被当成"要管理的命名空间"，所以加了警告（@00:52:44）。
3. **只 push `autoload_paths`、忘了 `eager_load_paths`**，开发环境一切正常、生产 eager load 时这些目录根本不加载（@00:57:17）。计划是让 push `autoload_paths` 自动 eager load，特例走 loader API（@00:57:39）。

### 8.3 `cache_classes` 这个坏名字（核对 Rails 源码）

> "Config cache classes is a Boolean in the flag that tells you if you want to reload or not" —— @00:55:41

名字取反了语义。main 分支已经有 `config.enable_reloading` / `reloading_enabled?`：

```ruby
# railties/lib/rails/application/configuration.rb:420-428
enable_reloading
def enable_reloading
  !cache_classes
end
def enable_reloading=(value)
  self.cache_classes = !value
end
```

旧接口保留（兼容），新代码请用 `enable_reloading`——语义为真，读起来不用在心里取反。

---

## 九、解析器：Prism 的错误恢复与 Exreg 的 Pike VM

### 9.1 为什么又写一个解析器

起点不是"Ruby 需要新解析器"，而是**要写 formatter，先得有可靠 AST**（@00:18:18）。当时 Shopify 实际在维护大约 **5 个解析器**（TruffleRuby、CRuby、Sorbet、RuboCop…），而且都卡在 pattern matching 支持上（@00:19:41）。从立项到交付约 **2.5 年**（@00:20:16）。

结果很直白：Ruby 3.3 起 Prism 成为默认解析器（@00:21:02），采用方包括 JRuby、TruffleRuby、Natalie、PicoRuby 等，**活跃解析器从 ~11 个收敛到 ~3 个**（@00:21:29）。

### 9.2 错误恢复在 Ruby 里特别难

> "Unfortunately, in Ruby, that completely does not exist. There's like absolutely no place you can do that because white space is very semantically significant" —— @00:24:41

C/JS 里可以用分号当**同步点**（出错就跳到下一个分号）；Ruby 里换行和空格有语义（行尾的 `+` 或 `.` 会改变含义），没有可用的锚点。Prism 的三种手段：

1. **上下文栈**：遇到位置异常的 `end`，向上回退，假设它在关外层结构（@00:25:05）；
2. **多分支试解析、选语法错误更少的分支**（最少错误恢复），例如 `class`/`def` 共用 `end` 的歧义（@00:25:40）；
3. **宁可少报错**，也不给出会把人带偏的错误（@00:26:03）。

API 契约最有意思：

> "We will always give you back a tree, just always with a list of error messages" —— @00:26:36

**永不抛语法异常**。连二进制文件都能给你一棵树（虽然没意义）。这条契约让"编辑器/格式化器在用户还在打字时"也能工作——它们是错误恢复的主要消费者。

### 9.3 Exreg：用 Pike VM 干掉回溯

> "there's no backtracking because it's linear with respect to the input string" —— @00:33:47

Pike VM 的做法是**同时推进一个状态集合**（NFA 模拟），每个字符前进一步，代价与输入长度线性相关，没有指数回溯。这是抗 ReDoS 的正解方向；对照物是 Ruby 3.x 给 `Regexp` 加的全局/单次匹配超时（@00:32:31）——超时是止血，Pike VM 是换血。

### 9.4 Psych 为什么需要"纯 Ruby"版本

- `Psych` 包着 libyaml：**能识别注释但解析时丢弃**，AST 里没有注释，所以无法 round-trip（@00:44:11）；
- `Psych::Pure` 的策略是**树和注释分两趟解析，再按位置启发式挂载**（@00:45:40），复用了 syntax_tree formatter 的算法；
- libyaml 没通过完整 YAML 一致性测试（面向 YAML 1.1），唯一完全合规的是 libfyaml，但不支持 Windows（@00:47:57）。

"格式化/重写类工具必须能保住注释"——这条对所有 AST 工具都成立。

### 9.5 Herb：ERB 的问题是没有结构

> "标准 ERB 只看到字符串与 Ruby 片段，对周围 HTML 结构完全无感知" —— @00:03:27

Herb 的关键设计是**把 ERB 标签里的 Ruby 交给 Prism 判断完整性**：

> "But since Herb is using Prism underhood to actually parse the Ruby in these ERB tags, we can understand what's going on" —— @00:13:22

于是 `<% if %>` 和 `<% end %>` 能被配成**一个节点**，中间内容成为它的子节点（@00:12:31）。这一条把"HTML+ERB 静态分析为什么一直做不深"讲清楚了：老解析器只能做字符串匹配，看不出语法结构。

两个顺手可用的能力：

- **`extract` 模式**：只输出 Ruby 字符串，可以直接喂给 standardrb 等既有工具（@00:14:04）。
- **编译期拒绝非法 HTML**：缺闭合标签就不给编译（@00:19:39），理由是"浏览器对错误 HTML 的处理属于未定义行为，所以在编译期把解释空间消掉"（@00:19:47）。

---

## 十、规模化：Buzzsprout 的 600 ms 与 5 分钟轮询

Tom Rossi 这期（2023）不是性能课，但里面有两个数字非常具体。

### 10.1 600 ms 的 S3 存在性检查

早期 Buzzsprout 直接从应用服务器发 MP3，几乎没缓存、没 CDN（@00:14:35）；MP3 在应用服务器上只留 ~90 天，之后进 S3 冷归档（@00:14:44）。一个病毒式传播的播客跑在 **$9/月** 的套餐上，带来 **$10k+** 的带宽账单（@00:15:47），真正的扩容（CloudFront → Cloudflare、Kubernetes）是这么被逼出来的。

最有价值的是这个：

> "Then our server would check S3 to see if the asset exists" —— @00:17:52

> "that request, I wanna say, took 600 milliseconds. Made no sense." —— @00:18:01

Active Storage 的 `/rails/storage/...` 是**重定向路径**：先由应用服务器确认对象存在，再 302 到真实地址。单个请求 600 ms 还能忍，被机器人轮询就能把应用打塌（@00:18:10）。修法很土但正确：**绕过 `/rails/storage`，直接链到资产 URL**（@00:18:15）。

顺带一条反模式：**代理模式 CDN**（把资产拉到 web server 再吐）在 PB 级存储上直接不可用（@00:19:38）。

### 10.2 升级 Rails Edge 改掉 variant URL，打挂整个目录生态

> "it changed the variant URL. So when we deployed it, all of our RSS feeds, hundreds of thousands of RSS feeds" —— @00:24:34

Active Storage 的 variant URL 格式变了 → 几十万个 RSS feed 里的图片 URL 全部变化。连锁反应：

- 所有"轮询 + diff"的下游目录开始疯狂抓取；
- **Amazon 在 24 小时内停止摄入 Buzzsprout 的 feed**（@00:25:11）；
- Podping / pub-sub-hub 这种推送方案存在，但 Amazon、Apple、Spotify 都不用（@00:25:50）；
- 主流目录就是**每 5 分钟轮询一次**（@00:26:20）。

这是个很少被写下来的教训：**URL 是公开契约**。图片 URL 这种"看起来无关紧要"的东西，会被第三方当成变更信号。

### 10.3 基础设施经济学（#369）

- Turbopuffer：向量存 S3（极便宜）+ NVMe 缓存，专门挑 SSD 快的 EC2 机型（@00:42:18）。
- Readwise 全量基础设施 **$3–5k/月**，而"给一个功能加 Elasticsearch"的报价是 **~$30k/月**（@00:43:06）。这就是"别为搜索专门养一个集群"的量化版。
- RubyGems 供应链：**一次性 yank 500+ 恶意包**，起因是 AI agent 滥用共享的发布基础设施（@00:09:05）。应对方是 **trusted publishing**：把 API key 换成"待发布者"，条目里固定 **publisher 类型（GitHub Actions）+ 仓库 owner + 仓库名 + workflow 文件名**（@00:10:59），凭证根本不存在（@00:11:21）。

---

## 十一、安全：把威胁模型写下来，然后自己打自己

Nate Berkopec（Puma 维护者、Speedshop）这期是整份摘录里"方法论含量"最高的。

### 11.1 `security.md` 里该写什么

> "everyone should have a security.md file, which discusses what is your threat model" —— @00:13:26

内容两块：**我们防谁**、**我们信任谁**。他给的例子特别有效：

> "if AWS gets hacked, I'm done. So don't come to me with vulnerabilities about if an AWS account is hijacked" —— @00:14:05

> "Puma can't defend against an attacker with root on the machine" —— @00:14:35

对库来说，还要声明"**哪些位置允许放不可信数据**"。Rack::MiniProfiler 的例子：到处都是能放用户数据再反射给管理员的界面（@00:15:37），不可能全部防住，于是承诺收窄到"**默认配置下出现的东西我们负责 sanitize**，其它你自己负责"（@00:16:05）。

### 11.2 关注"可达性"，不是静态报告

> "stop doing static analysis on security and to instead hack yourself" —— @00:09:45

> "The industry term is reachability" —— @00:11:06

他的论证很硬：Ruby 4.0.x 那个 RCE，理论成立，实际利用要在"一千根圆木来回移动、位置和速度都得刚好、中途来一次 GC 就全乱"的条件下完成（@00:10:27）。**只有真去打一遍，才知道它到底有多难**。LLM 输出的漏洞清单没有这个维度。

对 SaaS 的等价物是**金丝雀用例**：以租户 A 登录，去读租户 B 的员工数据，能读到就是红的失败测试（@00:08:47）。这不需要你懂底层 XSS 机制，只需要懂自己的鉴权模型。

### 11.3 三条可以直接上的监控

1. **segfault / 进程重启监控**：RCE 尝试偏几个字节就会 segfault，Puma 自动重启子进程，从外面看"没有异常"（@00:23:03、@00:23:39）。同理，被 OOM kill 之类的问题也一直藏在这里。
2. **别把整份日志丢给模型**：每个小时起一个会话、给一美元额度，让它 agentic 地搜最近一小时的日志，发现异常就"拉绳"（@00:24:42）。
3. **LLM key 是当下最值钱的目标**：攻击者的模式是打掉存环境变量的大仓库，批量收割 key 转卖（@00:20:37）。所以"环境变量存在哪、谁能读"本身就是威胁模型的一部分。

### 11.4 关于后量子：先问威胁模型

> "Are we saying that somebody has got a tap in a data center somewhere and is hoovering up petabytes of traffic" —— @00:19:49

NSA 建议弃用 256-bit 椭圆曲线之后（@00:02:16），SaaS 该问的是"谁在对你做 harvest-now-decrypt-later"。对一个 Rails SaaS，"DOS 和勒索"才是现实威胁（@00:20:31）。

### 11.5 Puma 的政策：仓库里已经落地了（核对）

节目里说 Puma 改成"首次贡献者的 PR 自动关闭"。我去核了仓库，它比口播更精确——分成三份文件：

- `puma/governance/CONTRIBUTING.md`：**所有 PR（docs-only 除外）必须引用带 `ready` 标签的 issue**；没被批准过的首次贡献者要先在 issue 里说明方案，维护者用 `/approve` 批准（记入 `.github/APPROVED_CONTRIBUTORS`），否则 **CI 自动关闭**。还有 AI 使用披露要求。
- `puma/AGENTS.md`：**给 agent 的规则**——允许开"带最小可复现"的 bug 报告、允许补充复现细节；只有用户在 `APPROVED_CONTRIBUTORS` 里，才允许为 `ready` 的 issue 开 PR；且每条必须带 `_This is AI-assisted. Model: <name>_`。
- `puma/governance/SECURITY.md`：威胁模型写成了可判断的条目——"我们防谁"（能连到 app 端口的人、能看/改 `pumactl` 与控制服务器之间加密流量的人、能到控制服务器但没有 token 的人）、"我们信任谁"（能改配置/环境变量/加载路径的人、能改 Puma 内部代码的人、服务器上的用户账号、正确配置的反向代理…）。

`AGENTS.md` 里有一段话值得单独抄出来：

> "There is an asymmetry principle at work when you post with AI assistance. You generate thousands of words of output and hundreds of lines of code with 10 seconds of prompting, which consumes 15 minutes or more of maintainer human attention."

节目里的数字对照：

> "Rails has like 1,500 pull requests open right now because they don't have a policy like this" —— @00:30:32

> "We were just getting pull requests. At one point we had like 20 by one guy" —— @00:32:30

> "now you can attack it with 10 cents" —— @00:32:51

### 11.6 rack-proof：用 Lean 造一个"完美 HTTP 服务器"当裁判

这是这期最硬的部分，也是 2026 年我最想推荐的一个工程思路。

> "So the whole project basically builds a perfect HTTP server or HTTP parser in Lean" —— @00:51:01

> "we have a bunch of sort of blue code, which runs Puma, Falcon and Pitchfork against this perfect Lean server and says, where do they differ?" —— @00:51:13

做法：把 HTTP RFC（一个 HTTP 服务器相关的有六七份，@00:48:11）和 Rack 规范**逐句**过一遍，判断"这句适不适用 Puma"，适用的那句链接到 Lean 里已经形式化的 HTTP 解析器的对应部分。Lean 侧同时是可执行的解析器，于是变成**差分测试的 oracle**：

> "So it's not a formal proof of Ruby. It's not a formal proof of Puma" —— @00:52:05

对照对象还包括 Rust、Go 的解析器和 **nginx**（@00:51:50）。产出的 bug 数量让他自己都意外（@00:51:37）。

代价与边界也讲得很清楚：

> "There's no translation layer between Ruby into one of these formal languages" —— @00:59:25

C 有形式化版本，Rust 有到 Lean 的 correspondence 层，Elixir 有（José Valim 三天前刚发了类型系统的形式化验证，还因此发现类型系统的 bug，@01:01:53），**Ruby 没有**。所以现在只能靠"人理解那个翻译"，或者"信 AI 的理解"。

他给的方向：Ruby 子集 → Lean 的 correspondence 层，那么 Spindle（Ruby → C）理论上可以 **emit Lean 而不是 C**（@01:02:48）。微码式地说：给 Ruby 找一个能推理的中间表示，然后让机器去证。

最后是他对整件事的总结，我认为是这份摘录里最值得记住的一句：

> "The future is that we are now throwing hurdles in front of AI to jump over" —— @00:53:54

以及反面案例——工具产出的 PR 在生产路径上插了 `sleep(0.001)`：

> "it was like sleeping for like 0.001 on a production path. And I was like, this is dumb" —— @00:53:14

**门是自己设的，验证的是门，不是 diff**。所以出问题的时候，"问题不在那坨 mush，在我的 hoops"（@00:55:47）。

---

## 十二、可以直接抄的清单

| 动作 | 依据 |
| --- | --- |
| 每个仓库加 `SECURITY.md`：写"防谁/信任谁/哪里可以放不可信数据" | #379 @00:13:26、Puma `governance/SECURITY.md` |
| 加 segfault / 进程重启监控（RCE 尝试的第一现场） | #379 @00:23:03 |
| 安全验证用"自打 + 复现"替代静态报告；SaaS 用跨租户金丝雀 | #379 @00:09:45 |
| CI 里把 PAT 换成 GitHub App installation token（~1h 过期） | #360 @00:03:39 |
| `config.yjit = true`（或传 Hash 给 `RubyVM::YJIT.enable`），但知道它**在 initializer 之后**生效 | #275 @00:44:10 + Rails `finisher.rb:233` |
| 滚动发布：删 job 类分两版（先 no-op），并对 `NameError` + 低 retry 次数做静默 | #360 @00:33:27、@00:35:54 |
| 多附件表单：用 `signed_id` 的 hidden 字段重新提交已有附件；别指望 `_destroy` | #351 @00:23:30、@00:26:49 |
| 列表页一律 `with_attached_*`；变体上传时预生成，放独立队列 | #351 @00:37:49、@00:41:04 |
| 队列按**延迟**命名（30s / 5min / 1h），而不是按"紧急度" | #351 @00:43:50 |
| 清洗 HTML 必须走解析树；SVG 单独白名单；服务端解析版本要和浏览器一致 | #275 @00:18:16、@00:31:06 |
| `New`-style 依赖升级：让机器读 changelog + diff，人只看"门"是否通过 | #379 @00:03:48 |
| 资产 URL 视为公开契约，别在没人注意的时候改格式 | #152（2023-12-08）@00:24:34 |
| 只 push `autoload_paths` 不 push `eager_load_paths` = 生产不加载 | #188 @00:57:17 |
| 用 `config.enable_reloading`，不用 `cache_classes`（语义反了） | #188 @00:55:41 + `configuration.rb:423` |
| 解析用户输入的工具：API 契约设成"永远返回 tree + errors，永不抛异常" | #337 @00:26:36 |
| 想要"可移植"的解释器：先看 `--prefix` 与 `--enable-load-relative`，再看 OpenSSL | #341 @00:33:45、@00:43:01 |

---

## 十三、出处索引

| 期 | 集数 | 时间戳 | 链接 |
| --- | --- | --- | --- |
| Nate Berkopec 2 | #379 | 00:02–01:06 | [remoteruby.com/2260490/episodes/20291311](https://www.remoteruby.com/2260490/episodes/20291311) |
| Rails at Scale / Roundhouse | #369 | 00:06–00:48 | [19876448](https://www.remoteruby.com/2260490/episodes/19876448) |
| A Deep Dive into GitHub Actions | #360 | 00:02–00:40 | [19528994](https://www.remoteruby.com/2260490/episodes/19528994) |
| Stripe / File Upload / Sidekiq | #351 | 00:20–00:43 | [19130850](https://www.remoteruby.com/2260490/episodes/19130850) |
| Jeff Dickey on mise | #341 | 00:02–00:56 | [18785026](https://www.remoteruby.com/2260490/episodes/18785026) |
| Kevin Newton on Prism | #337 | 00:18–00:47 | [18619103](https://www.remoteruby.com/2260490/episodes/18619103) |
| Herb with Marco Roth | #315 | 00:03–00:34 | [17631203](https://www.remoteruby.com/2260490/episodes/17631203) |
| Mike Dalessio on HTML parsing | #275 | 00:07–00:44 | [15617996](https://www.remoteruby.com/2260490/episodes/15617996) |
| Scaling Buzzsprout | #152（RSS 无编号，按日期 2023-12-08 定位） | 00:14–00:26 | [14003768](https://www.remoteruby.com/2260490/episodes/14003768) |
| Optimizing Ruby JIT Compilers | #225 | 00:04–00:41 | [13760916](https://www.remoteruby.com/2260490/episodes/13760916) |
| Joined by Xavier Noria | #188 | 00:41–00:58 | [13760953](https://www.remoteruby.com/2260490/episodes/13760953) |
| Yuh-Jit | #150 | 00:15–00:19 | [13760992](https://www.remoteruby.com/2260490/episodes/13760992) |

被引用的仓库/文档（核对用）：

- `rails/rails`，commit `5b9b7c2586ceab4a45a42d5a41706025004c1064`（main，2026-12-20）：
  `railties/lib/rails/application/configuration.rb`（`:90`、`:327`、`:351`、`:420-428`）、
  `railties/lib/rails/application/finisher.rb`（`:233-243`）
- `puma/puma`：`governance/CONTRIBUTING.md`、`governance/SECURITY.md`、`AGENTS.md`、`.github/APPROVED_CONTRIBUTORS`
- `roundhouse-rb/roundhouse`（"Rails as a specification; the deployment target is a build flag"）

---

## 十四、局限

1. **口播 ≠ 基准**。326 / 1,000 / 3,300 / 24,000 rps 是同一台机器、同一个 fixture 的单一数据点；16–18% 是 Shopify 主线 storefront 的均值。想引用请自己复现。
2. **ASR 会漏专有名词**。`Spindle` 在转写里时而写成 `Spinel`，嘉宾也一度说成"matz 的项目"——它是 Sam Ruby 的项目（该集演出笔记里链的就是他的 intertwingly 博客）；`Pike VM` 写成 `Pyke VM`，`YJIT` 写成 `Yjet`。名字我按上下文回查过，但仍有残余风险。
3. **访谈是"当下状态"的快照**。mise 的 precompiled Ruby 默认日期、Rails 的 `config.yjit` 默认值都在演进，代码引用请按 commit 对齐。
4. **筛选必然有偏**。379 期里我只转写了 12 期。按标题判断漏掉的好内容（尤其是一些单点性能调试的闲聊集）几乎肯定存在。