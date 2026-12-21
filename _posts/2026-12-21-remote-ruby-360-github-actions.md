---
title: "GitHub Actions 的三道墙：单仓 token、App 安装令牌、GCC 15 的默认值"
date: 2026-12-21 08:30:00 -0600
categories: [ruby, notes]
tags: [remote-ruby, ruby, github-actions, ci, sidekiq, toolchain, caddy]
description: >-
  一集把 CI 从「能跑」推到「能维护」的实操拆解：`GITHUB_TOKEN` 为什么让跨仓库 checkout 直接失败、
  App installation token 为什么是替换 PAT 的标准答案、Caddy on-demand TLS 的 ask 端点模块化后怎么绕。
  最扎人的两处是 15 万分钟 / 4.3 万次的口播用量，和滚动发布时那个其实能自愈的 `NameError`。
---

> 素材：Remote Ruby #360 — A Deep Dive into GitHub Actions，[remoteruby.com/2260490/episodes/19528994](https://www.remoteruby.com/2260490/episodes/19528994)。
> 原文摘录：[Remote Ruby 技术摘录](/posts/remote-ruby-technical-notes/)。
> 说明：本文是单期精读；节目里的数字均为口播、未复现，正文标「口播」。

这期的价值不在「GitHub Actions 怎么用」，而在**它撞墙的地方**：跨仓库拿代码、给未知域名签证书、给一屋子老 Ruby 打预编译包。三件事的共同形状是——工具把能力做成了产品特性，特性带着默认值，而默认值不站在你这边。

## TL;DR

- `GITHUB_TOKEN` 是**单仓**的：由 GitHub 在 job 开始时签发，作用域锁在托管 workflow 的仓库，跨仓库 `actions/checkout` 直接失败（@00:02:35）。替代方案是 GitHub App 的 installation token，约一小时过期（@00:03:39）——而 PAT 长期有效，CI 里的 `secrets.PAT` 等于把长期钥匙塞进流水线。
- Caddy 的 on-demand TLS 靠 `ask` 端点判断「这个域名该不该签」。新版本把可配置的 `ask` 换成「做同一件事但不接受配置」的模块（@00:12:37），于是「在 ask 请求里加 header」这条路断了（@00:11:33）。
- 口播用量「几乎 150,000 分钟 / 43,000 次运行」（@00:22:17），折算约每次 3.5 分钟——这个均值比总量有用。
- Ubuntu 26.04 上 GCC 15 改了默认 C 标准，Ruby 3.1 要显式 `-std=gnu17`（@00:27:25）；Ruby 2.6 连 MJIT 头文件都绕不开（@00:27:48）。
- 滚动发布时旧 worker 解析不出新 job 类，抛 `NameError`（@00:32:11、@00:32:20），Sidekiq 默认重试让它自愈（@00:32:44）。别上报，删类分两版发布。

<details markdown="1">
<summary>English</summary>

What makes this episode useful is not "how to use GitHub Actions" but **where it hits a wall**: pulling code from another repository, issuing certificates for unknown domains, and building precompiled packages for a shelf of old Rubies. The shared shape: the tool turns a capability into a product feature, the feature ships a default, and the default is not on your side.

- `GITHUB_TOKEN` is **single-repository**: minted at job start, scoped to the repo hosting the workflow, so a cross-repository `actions/checkout` fails outright (@00:02:35). The replacement is a GitHub App installation token, expiring in about an hour (@00:03:39), where a PAT is long-lived — so `secrets.PAT` in CI puts a long-lived key into the pipeline.
- Caddy's on-demand TLS uses an `ask` endpoint to decide whether a domain may get a certificate. Newer versions replaced the configurable `ask` with "a module that does the same thing but allows no configuration" (@00:12:37), killing "add a header to the ask request" (@00:11:33).
- Spoken usage: "almost 150,000 minutes on actions. Cross 43,000 runs" (@00:22:17) — about 3.5 minutes per run, and that average matters more than the total.
- On Ubuntu 26.04, GCC 15 changed the default C standard; Ruby 3.1 needs an explicit `-std=gnu17` (@00:27:25), and Ruby 2.6 cannot dodge the MJIT headers (@00:27:48).
- During a rolling deploy an old worker cannot materialize the new job class and raises `NameError` (@00:32:11, @00:32:20); default retries heal it (@00:32:44). Do not report it, and delete classes across two releases.

</details>

## 一、`GITHUB_TOKEN` 的单仓边界

`GITHUB_TOKEN` 不是「GitHub 的 token」，而是**为一次 job run 签发的安装令牌**：job 开始时生成，作用域是托管该 workflow 的仓库，job 结束即失效。它代表「当前仓库的机器人」，不是「你个人的替身」。

所以最常撞的墙是把私有兄弟仓库拉进构建：

{% raw %}
```yaml
# 反例：跨仓库 checkout 用 GITHUB_TOKEN → Resource not accessible by integration
- uses: actions/checkout@v4
  with:
    repository: acme/private-sibling
    token: ${{ secrets.GITHUB_TOKEN }}
```
{% endraw %}

失败原因是作用域，不是权限没开：`GITHUB_TOKEN` 的权限项（`contents`、`pull-requests`…）都是**对当前仓库**说的，去 Settings 的 `Workflow permissions` 里翻不到答案（@00:02:35）。附带一课是收窄默认权限：顶层 `permissions: contents: read` 给所有 job 设上限，需要的 job 再单独开 `contents: write`——这一项管的是 `GITHUB_TOKEN` 自己，和下一节的 App token 是两套东西。

<details markdown="1">
<summary>English</summary>

`GITHUB_TOKEN` is not "GitHub's token" but **an installation token minted for one job run**: created at job start, scoped to the repo hosting the workflow, dead when the job ends. It represents "the bot for this repo", not "a stand-in for you".

Hence the usual wall — pulling a private sibling repo into a build:

{% raw %}
```yaml
# Anti-pattern: cross-repo checkout with GITHUB_TOKEN → Resource not accessible by integration
- uses: actions/checkout@v4
  with:
    repository: acme/private-sibling
    token: ${{ secrets.GITHUB_TOKEN }}
```
{% endraw %}

The reason is scope, not a missing toggle: every permission `GITHUB_TOKEN` carries (`contents`, `pull-requests`, …) is scoped **to the current repo**, so digging through Settings → `Workflow permissions` will not help (@00:02:35). The companion lesson is narrowing the default — a top-level `permissions: contents: read` caps every job, and specific jobs opt into `contents: write`; this controls `GITHUB_TOKEN` itself, a separate mechanism from the App token below.

</details>

## 二、GitHub App installation token：拿过期时间换风险

替代方案的形状是「注册一个 org 私有 GitHub App → 安装到目标仓库 → 在 workflow 里换 token」。三个名词各管一件事：App 持有私钥（进 secret）；Installation 决定它能访问哪里；installation token 是运行时换出来的短期凭证，约一小时过期（@00:03:39）。

{% raw %}
```yaml
- uses: actions/create-github-app-token@v1
  id: app-token
  with:
    app-id: ${{ vars.APP_ID }}
    private-key: ${{ secrets.APP_PRIVATE_KEY }}
    owner: acme
    repositories: private-sibling
```
{% endraw %}

换出来的 `{% raw %}${{ steps.app-token.outputs.token }}{% endraw %}` 直接当 `actions/checkout` 的 `token:` 用。

理由只有一条：**token 是一小时的，私钥不是**。PAT 泄露，攻击者拿到的是「有效期到你想起来撤销」的凭证；installation token 泄露，最坏是一小时窗口，且权限是「App 权限 ∩ 该安装的权限」。注意 `private-key` 是 App 私钥，不该出现在任何能被 PR 触发的 workflow 里（`pull_request_target` + `secrets` 是经典自杀姿势）。

<details markdown="1">
<summary>English</summary>

The replacement has a fixed shape: register an org-private GitHub App → install it on target repos → exchange it for a token inside the workflow. Three nouns, three jobs: the App holds the private key (stored as a secret); the Installation decides where it can reach; the installation token is the short-lived runtime credential, expiring in about an hour (@00:03:39).

{% raw %}
```yaml
- uses: actions/create-github-app-token@v1
  id: app-token
  with:
    app-id: ${{ vars.APP_ID }}
    private-key: ${{ secrets.APP_PRIVATE_KEY }}
    owner: acme
    repositories: private-sibling
```
{% endraw %}

The minted `{% raw %}${{ steps.app-token.outputs.token }}{% endraw %}` is then used as the `token:` for `actions/checkout`.

There is one reason: **the token lasts an hour, the private key does not**. A leaked PAT gives an attacker a credential valid until you remember to revoke it; a leaked installation token gives a one-hour window, with permissions equal to "app permissions ∩ installation permissions". Note that `private-key` is the App key and must never live in a PR-triggerable workflow (`pull_request_target` plus `secrets` is the classic self-inflicted wound).

</details>

## 三、Caddy on-demand TLS：ask 端点被模块化之后

给「用户自带域名」签证书要走 on-demand TLS：Caddy 不预先枚举域名，而是在第一次见到 SNI 时问一句「这个域名能签吗」。回答者就是全局选项里的 `on_demand_tls { ask <url> }`——请求拿到 2xx 就签。

问题在「谁在调这个端点」：请求由 Caddy 自己构造，你控制不了它的 header，而这类端点通常要带「我是边缘代理」的凭证才可信——节目里的原始诉求正是**在 ask 请求里加 header**（@00:11:33）。新版本把这条路堵了：

> "Caddy replaced the configurable `ask` endpoint with a module that does the same thing but allows no configuration" —— @00:12:37

他们的绕法很具体，也是可复用的招：

> "was create an additional Caddy host in there. So like pick a number like local host 5,000 and then have the on-demand TLS request go to that" —— @00:13:18

也就是 `ask` 指向**第二个 Caddy site**（如 `localhost:5000`），它唯一的工作是加 header 再反代到应用：

```caddyfile
{
	on_demand_tls {
		ask http://localhost:5000/internal/tls/ask   # 指向内部 Caddy
	}
}

http://localhost:5000 {
	reverse_proxy localhost:3000 {
		header_up X-Edge-Proxy "caddy-internal"
	}
}
```

这类坑的形状值得记住：**配置层被产品化之后，能力反而变窄**。`ask` 从任意 URL 变成固定行为的模块，功能上「一样」，但你依赖的副作用（自定义 header、超时、重试）没了。应对方式永远是同一种：在中间塞一层你能控制的东西。

<details markdown="1">
<summary>English</summary>

Certificates for customer-owned domains require on-demand TLS: Caddy does not enumerate domains up front; on first seeing an SNI it asks "may I issue for this domain?". The answer comes from the global `on_demand_tls { ask <url> }` option — a 2xx response means yes.

The problem is **who calls this endpoint**: Caddy builds the request itself, so you cannot set its headers, and such endpoints usually need an "I am the edge proxy" credential to be trustworthy — which is exactly what they wanted to add (@00:11:33). Newer versions closed that door:

> "Caddy replaced the configurable `ask` endpoint with a module that does the same thing but allows no configuration" —— @00:12:37

Their workaround is concrete and reusable:

> "was create an additional Caddy host in there. So like pick a number like local host 5,000 and then have the on-demand TLS request go to that" —— @00:13:18

That is, point `ask` at a **second Caddy site** (say `localhost:5000`) whose only job is to add the header and proxy to the app:

```caddyfile
{
	on_demand_tls {
		ask http://localhost:5000/internal/tls/ask   # point at internal Caddy
	}
}

http://localhost:5000 {
	reverse_proxy localhost:3000 {
		header_up X-Edge-Proxy "caddy-internal"
	}
}
```

Remember the shape: **once a configuration seam is productized, capability narrows**. `ask` went from an arbitrary URL to a module with fixed behavior — "the same" functionally, but the side effects you relied on (custom headers, timeouts, retries) are gone. The fix is always the same: put a layer you control in the middle.

</details>

## 四、15 万分钟 / 4.3 万次：把用量算成一条公式

> "we've used almost 150,000 minutes on actions. Cross 43,000 runs" —— @00:22:17

口播数字，但量级可信：150,000 分钟约 2,500 小时，除以 43,000 次运行是**每次约 3.5 分钟**。这个均值比总量有用，因为它决定你该优化什么。到自托管这步别凭「听说便宜」，用 `gha_cost = minutes × price_per_minute` 对比 `self_cost = runner_hours × instance_hourly + 维护工时 × 人力成本`。

能压的是 `minutes` 的三个因子：每 job 墙钟时长（拆串行的 lint/test、加 `actions/cache`）、冗余 job 数（matrix 只对主分支全量展开）、排队与重试（用 `concurrency: {group: ci-{% raw %}${{ github.ref }}{% endraw %}, cancel-in-progress: true}` 取消同一分支上过期的 run）。第三项最容易漏、收益也最直接。

自托管的真实成本不在机器，在**你从此拥有一台要打补丁、要清磁盘、要处理「runner 挂了没人知道」的机器**。节目把 self-hosted 的账摆出来（@00:22:17），不是为了推销自托管，而是说：到这个量级，账必须自己算。

<details markdown="1">
<summary>English</summary>

> "we've used almost 150,000 minutes on actions. Cross 43,000 runs" —— @00:22:17

Spoken numbers, credible magnitude: 150,000 minutes is ~2,500 hours, which over 43,000 runs is **~3.5 minutes per run**. That average drives what you optimize. At the self-hosting decision, do not reason from "I heard it is cheaper": compare `gha_cost = minutes × price_per_minute` with `self_cost = runner_hours × instance_hourly + maintenance_hours × labor_cost`.

What you can shrink is `minutes`, via three factors: per-job wall clock (split serial lint/test, add `actions/cache`), redundant job count (full matrix only on main), and queueing/reruns (cancel stale runs on a branch with `concurrency: {group: ci-{% raw %}${{ github.ref }}{% endraw %}, cancel-in-progress: true}`). The third is the most overlooked and pays fastest.

The real self-hosted cost is not the machine but **owning a box that needs patching, disk cleanup, and a story for "the runner died and nobody noticed"**. The episode shows the arithmetic (@00:22:17) not to sell self-hosting but to say: at this volume, the math is yours.

</details>

## 五、环境层两种墙：GCC 15 的默认值与生成代码的段错误

新服务器默认上 Ubuntu 26.04 LTS，给老 Ruby 打预编译包全线失败（@00:26:55）。根因不是补丁，而是**编译器默认值变了**：

> "it's using GCC version 15, which has changed some defaults considerably. So like I could get 3.1 to compile" —— @00:27:25

GCC 15 把 C 的默认标准从 `gnu17` 推到 `gnu23`，老扩展源码里依赖旧默认的写法（隐式函数声明、旧式原型）直接不过。Ruby 3.1 的解法是把它按回去：

```bash
RUBY_CFLAGS="-std=gnu17" rbenv install 3.1.6
# ruby-build 直接调用时等价
ruby-build 3.1.6 ~/.rbenv/versions/3.1.6 --with-cflags="-std=gnu17"
```

Ruby 2.6 更糟：**即使禁用 MJIT，MJIT 头文件仍被编译**（@00:27:48），不是加 flag 能解决的，只能少打几个版本——他们只给最新的 2.6 打预编译。教训比 flag 重要：**维护老版本的成本不在补丁难写，而在别人家的默认值会变**。你能控制的只有预编译矩阵的上限，以及每条产物的可复现构建记录（编译器版本、CFLAGS、补丁集）。

同一类墙在解析器上也会出现：用 Prism 编译 AWS SDK 的 `client api.rb` 时段错误（@00:24:57）。这类文件是生成器产物——单文件巨大、方法极多、几乎没有分支嵌套，和「手写、结构复杂的中型文件」是两种输入分布，而解析器的测试语料通常偏后者。

```bash
# 只解析一个文件，把段错误从 CI 日志里隔离出来
bundle exec ruby -rprism -e 'p Prism.parse_file(ARGV[0]).errors.size' -- path/to/client_api.rb
```

段错误（而非解析错误）意味着进程直接没了：没有异常栈，只有 `Segmentation fault` 或 `exit code 139`。所以解析器要钉版本、升级时跑自己的语料而不只跑 gem 测试，并且要能降级（退回旧解析器，别让整条流水线陪葬）。

<details markdown="1">
<summary>English</summary>

New servers default to Ubuntu 26.04 LTS, and precompiling old Rubies fails across the board (@00:26:55). The cause is not a patch but **a changed compiler default**:

> "it's using GCC version 15, which has changed some defaults considerably. So like I could get 3.1 to compile" —— @00:27:25

GCC 15 moved the default C standard from `gnu17` to `gnu23`, so extension sources relying on old defaults (implicit declarations, old-style prototypes) fail. Ruby 3.1's fix forces it back:

```bash
RUBY_CFLAGS="-std=gnu17" rbenv install 3.1.6
# equivalent when calling ruby-build directly
ruby-build 3.1.6 ~/.rbenv/versions/3.1.6 --with-cflags="-std=gnu17"
```

Ruby 2.6 is worse: **even with MJIT disabled the MJIT headers are still compiled** (@00:27:48), so no flag saves it — ship fewer builds; they precompile only the newest 2.6. The lesson outlives the flag: **supporting old versions is expensive because other people's defaults change, not because patches are hard**. You control the matrix ceiling and a reproducible build record per artifact (compiler version, CFLAGS, patch set).

The same class of wall shows up in parsers: compiling the AWS SDK's `client api.rb` with Prism segfaulted (@00:24:57). Such files are generator output — one huge file, enormous method count, almost no nested branching — a different input distribution from "hand-written, structurally complex, medium-sized files", which is what parser corpora usually favor.

```bash
# Parse one file; isolate the segfault from the CI log
bundle exec ruby -rprism -e 'p Prism.parse_file(ARGV[0]).errors.size' -- path/to/client_api.rb
```

A segfault rather than a parse error means the process is gone: no backtrace, just `Segmentation fault` or `exit code 139`. So pin the parser, run your own corpus on upgrade rather than only the gem suite, and keep a fallback path so a parser crash does not take the pipeline down.

</details>

## 六、滚动发布：`NameError` 是自愈信号，不是 bug

场景很常见：新代码入队了一个**新 job 类**，还没重启的旧 worker 正在消费同一个队列。

> "And the new code enqueues the new job and old worker picks it up and tries to materialize the class from the queue payload" —— @00:32:11

> "The old worker cannot materialize the constant from the queue payload and raises NameError" —— @00:32:20

关键在下一步：Sidekiq 默认开重试，job 会被重新排队，等新 worker 起来后成功（@00:32:44）。**这个 `NameError` 是发布过程的正常瞬态**——不是数据损坏，不是代码错误，而是「队列里还有旧 payload、消费者还是旧版本」这个窗口的必然产物。Active Job 同理：常量在反序列化阶段解析，早于 `perform`，所以 `rescue_from` 管不到，`retry_on` 也拦不住。

真问题是它把 error tracker 打满了。节目引的 Mike Perham 建议是程序化忽略：`NameError` 且 `retry_count < N` 时不上报（@00:35:54）。

```ruby
# config/initializers/sidekiq.rb
Sidekiq.configure_server do |config|
  config.error_handlers << lambda do |ex, ctx, _cfg|
    # 滚动发布窗口：这台 worker 还没拿到新类
    next if ex.is_a?(NameError) && ctx["retry_count"].to_i < 3

    ErrorTracker.notify(ex, context: ctx)
  end
end
```

用「重试次数」而不是「时间窗」当判据，是因为它天然对齐 Sidekiq 语义：真·拼错的类名会在耗尽重试后仍然失败，那时你该收到告警。第三条是根因消除：**删 job 类分两次发布**（@00:33:27）——v1 删掉所有调用方、把 `perform` 变 no-op，等队列排空；v2 再删类。

这个形状能套到**任何 payload 里只有类名字符串**的异步系统：Sidekiq、Active Job、Resque、Kafka 的 JSON 事件。判据是：消费端必须解析出生产者写进去的类名，你就受这条约束。

<details markdown="1">
<summary>English</summary>

The setup is common: new code enqueues a **new job class**, and a worker that has not restarted yet is consuming the same queue.

> "And the new code enqueues the new job and old worker picks it up and tries to materialize the class from the queue payload" —— @00:32:11

> "The old worker cannot materialize the constant from the queue payload and raises NameError" —— @00:32:20

The key is what follows: Sidekiq retries by default, the job is requeued and succeeds once a new worker is up (@00:32:44). **The `NameError` is a normal transient of the deploy** — not corruption, not a code bug, but the inevitable product of the window where the queue holds old payloads and the consumer is old. Same for Active Job: the constant resolves during deserialization, before `perform`, so `rescue_from` cannot see it and `retry_on` cannot catch it.

The real problem is that it floods the error tracker. The advice quoted on the show, from Mike Perham: skip reporting when it is a `NameError` with `retry_count < N` (@00:35:54).

```ruby
# config/initializers/sidekiq.rb
Sidekiq.configure_server do |config|
  config.error_handlers << lambda do |ex, ctx, _cfg|
    # Rolling-deploy window: this worker does not have the new class yet
    next if ex.is_a?(NameError) && ctx["retry_count"].to_i < 3

    ErrorTracker.notify(ex, context: ctx)
  end
end
```

Using retry count rather than a time window aligns with Sidekiq's semantics: a genuinely misspelled class keeps failing after retries are exhausted, and that is when you want the alert. The third piece removes the cause: **delete job classes across two releases** (@00:33:27) — v1 removes every caller and turns `perform` into a no-op, letting the queue drain; v2 deletes the class.

```ruby
# v1: the class still exists but does nothing — let the old-payload window drain
class LegacyReportJob < ApplicationJob
  def perform(*); end
end
```

The shape generalizes to **any async system whose payload is just a class name**: Sidekiq, Active Job, Resque, JSON events on Kafka. The test is simple — if the consumer must resolve a class name the producer wrote, you are bound by this constraint.

</details>

## 要做什么

| 场景 | 动作 |
| --- | --- |
| CI 要 checkout 私有兄弟仓库 | 建 org 私有 GitHub App + `actions/create-github-app-token`，别用 `secrets.PAT` |
| 用 `GITHUB_TOKEN` 的 workflow | 顶层 `permissions: contents: read`，需要的 job 单独开写权限 |
| 同分支连推触发多次 CI | `concurrency: {group: ci-{% raw %}${{ github.ref }}{% endraw %}, cancel-in-progress: true}` |
| 给用户自带域名签证书 | Caddy `on_demand_tls { ask ... }`，ask 指向应用侧鉴权端点 |
| ask 端点需要自定义 header | 起第二个 Caddy site（内部端口）加 header + 反代，ask 指向它 |
| Ubuntu 26.04 上编译 Ruby 3.1 | `RUBY_CFLAGS="-std=gnu17"` 或 `--with-cflags="-std=gnu17"` |
| 维护 < 3.1 的预编译 Ruby | 给矩阵设上限，每条产物记录编译器版本与 CFLAGS |
| 解析器升级前 | 用真实生成代码（如 `client api.rb`）跑一遍，别只跑 gem 自带测试 |
| 滚动发布时 error tracker 被打满 | 忽略 `NameError` 且 `retry_count` 低的上报；按上节两版删 job 类 |
| 要算 self-hosted runner | `minutes × 单价` 对比 `runner_hours × 实例价 + 维护工时` |

<details markdown="1">
<summary>English</summary>

| Case | Action |
| --- | --- |
| CI must check out a private sibling repo | Register an org-private GitHub App and use `actions/create-github-app-token`, not `secrets.PAT` |
| Workflows using `GITHUB_TOKEN` | Top-level `permissions: contents: read`, with write requested per job |
| Rapid pushes to one branch duplicate CI | `concurrency: {group: ci-{% raw %}${{ github.ref }}{% endraw %}, cancel-in-progress: true}` |
| Certificates for customer-owned domains | Caddy `on_demand_tls { ask ... }` pointing at an app-side authorization endpoint |
| The ask endpoint needs a custom header | Run a second Caddy site on an internal port that adds the header and proxies; point `ask` at it |
| Compiling Ruby 3.1 on Ubuntu 26.04 | `RUBY_CFLAGS="-std=gnu17"` or `--with-cflags="-std=gnu17"` |
| Precompiling Rubies older than 3.1 | Cap the matrix and record compiler version plus CFLAGS per artifact |
| Before upgrading a parser | Run it against real generated code such as `client api.rb`, not just the gem's tests |
| Error tracker flooded during rolling deploys | Ignore `NameError` reports with low `retry_count`; delete job classes across two releases |
| Deciding on self-hosted runners | Compare `minutes × unit price` with `runner_hours × instance price + maintenance hours` |

</details>

## 参考

- [Remote Ruby #360 — A Deep Dive into GitHub Actions](https://www.remoteruby.com/2260490/episodes/19528994)
- [GitHub Docs: `GITHUB_TOKEN` 概念与作用域](https://docs.github.com/en/actions/concepts/security/github_token)、[用 `GITHUB_TOKEN` 认证](https://docs.github.com/en/actions/tutorials/authenticate-with-github_token)
- [actions/create-github-app-token](https://github.com/actions/create-github-app-token)
- [Caddy：全局选项（`on_demand_tls`）](https://caddyserver.com/docs/caddyfile/options)、[`tls` 指令（`on_demand`）](https://caddyserver.com/docs/caddyfile/directives/tls)
- [GCC 15 变更（C 默认标准）](https://gcc.gnu.org/gcc-15/changes.html)
- [Sidekiq Wiki: Retries](https://github.com/sidekiq/sidekiq/wiki/Retries)、[Error Handling](https://github.com/sidekiq/sidekiq/wiki/Error-Handling)
- 单期摘录与全量索引：[Remote Ruby 技术摘录](/posts/remote-ruby-technical-notes/)

<details markdown="1">
<summary>English</summary>

- [Remote Ruby #360 — A Deep Dive into GitHub Actions](https://www.remoteruby.com/2260490/episodes/19528994)
- [GitHub Docs: `GITHUB_TOKEN` concept and scope](https://docs.github.com/en/actions/concepts/security/github_token), [authenticating with `GITHUB_TOKEN`](https://docs.github.com/en/actions/tutorials/authenticate-with-github_token)
- [actions/create-github-app-token](https://github.com/actions/create-github-app-token)
- [Caddy: global options (`on_demand_tls`)](https://caddyserver.com/docs/caddyfile/options), [`tls` directive (`on_demand`)](https://caddyserver.com/docs/caddyfile/directives/tls)
- [GCC 15 changes (default C standard)](https://gcc.gnu.org/gcc-15/changes.html)
- [Sidekiq Wiki: Retries](https://github.com/sidekiq/sidekiq/wiki/Retries), [Error Handling](https://github.com/sidekiq/sidekiq/wiki/Error-Handling)
- Episode excerpt and full index: [Remote Ruby technical excerpts](/posts/remote-ruby-technical-notes/)

</details>
