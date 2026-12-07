---
title: "RubyGems.org 的四年加固：MFA、Trusted Publishing 与 lockfile 校验到底防住了什么"
date: 2026-12-06 20:00:00 +0800
categories: [rubycentral, supply-chain]
tags: [rubycentral, rubygems, supply-chain, mfa, trusted-publishing, bundler]
description: >-
  Ruby Shield 在 2026 年 6 月结束，Shopify 四年 100 万美元换来三处默认值改动：MFA 从累计下载量
  1.8 亿次的 gem 起强制、发布改用 OIDC 短时凭据、Bundler 4 默认校验 lockfile checksums。
  文末把九节机制压成一张可执行清单，含 rubyntlm ≥ 0.6.6。
---

> 本栏目第 1 篇 · 素材：[Ruby Shield: A Reflection on Four Years of Securing the Ruby Supply Chain](https://rubycentral.org/news/ruby-shield-a-reflection-on-four-years-of-securing-the-ruby-supply-chain/)，2026-09-08（2026-09-12 修订）；[Strengthening Security for the Ruby Ecosystem](https://rubycentral.org/news/strengthening-security-for-the-ruby-ecosystem-2-2/)，2026-06-10；数据补充：[Ruby Central's OSS Changelog: October 2026](https://rubycentral.org/news/ruby-centrals-oss-changelog-october-2026/)，2026-10-28。
>
> 专栏导航：[Ruby Central 精读](/learning/rubycentral/)。

Ruby Shield 是 Shopify 与 Ruby Central 在 2022 年 7 月启动的四年定向资助：Shopify 出 100 万美元加 Ruby/Rails Infrastructure 团队的工程时间，投什么由 Ruby Central 决定，2026 年 6 月结束。

把它当技术材料读，是因为这两篇公告按"机制 + 默认值"写复盘，而不是按里程碑。四年里真正改变 `gem install` 与 `bundle install` 行为的动作只有几条：认证从可选变强制、发布从长期 token 换成短时凭据、校验从服务端延伸到客户端，以及一组把"投毒到被安装"时间窗压窄的改动。下面按攻击链顺序拆，每节给机制、影响面和它没盖住的部分。

## TL;DR

- **账号侧**：MFA 对下载量最高的 gem 的 owner 变强制，起点是累计下载量 **1.8 亿次**以上的 gem，之后逐步扩大；硬件安全密钥与 passkey（WebAuthn）是其中抗钓鱼的那一档。
- **发布侧**：长期 API token 换成 OIDC 短时凭据，没有可泄露的长效 secret，每次发布可回溯到 repository + workflow。
- **客户端**：**Bundler 4 起 lockfile checksums 是默认行为**，安装前逐版本校验，挡住"发布之后、安装之前"被替换这一段 registry 看不见的窗口。
- **发现侧**：Security Engineers in Residence（Alpha-Omega 资助）做漏洞发现，134 条复核里 120 条（90%）被判无效——瓶颈在人工确认，不在扫描。

<details markdown="1">
<summary>English</summary>

- **Accounts**: MFA became mandatory for maintainers of the most-downloaded gems, starting with owners of gems above **180 million** total downloads and expanding from there; hardware security keys and passkeys (WebAuthn) are the phishing-resistant option.
- **Publishing**: long-lived API tokens were replaced by short-lived credentials exchanged over OIDC, so there is no long-lived secret to leak and every release can be traced back to a repository and workflow.
- **Client side**: **lockfile checksums are the default from Bundler 4** — each gem version is verified before installation, closing the window between publication and installation that the registry cannot see.
- **Discovery**: the Security Engineers in Residence program (funded by Alpha-Omega) does the finding. Of 134 evaluated findings, 120 (90%) were rejected, which puts the bottleneck on human confirmation, not scanning.

</details>

## 一、账号接管：为什么 MFA 是第一步

供应链攻击最常见的入口是账号接管：偷到或猜到维护者凭据，用这个账号发布一个恶意版本，让成千上万个已经信任该 gem 的项目把它拉走。整条链上，注册表唯一能改的环节就是最上游那个——凭据有多难偷。RubyGems.org 原本就提供 MFA，Ruby Shield 把它从可选变成强制，且从受影响面最大的账号开始：先覆盖累计下载量 **1.8 亿次**以上 gem 的 owner，再逐步扩大。公告没有给出后续每一级的门槛，只写了 "expanding coverage from there"。

在此之上加了硬件安全密钥与 passkey（WebAuthn）。这一档与 TOTP 的差别是**抗钓鱼**，不是"多一步"：一次性验证码可以被实时转发到攻击者页面再提交；WebAuthn 的断言绑定 origin 和私钥，被钓鱼站拿到也无法在别的域重放。对维护者来说，这把"钓鱼"从可行攻击路径里删掉了。

<details markdown="1">
<summary>English</summary>

Account takeover is the most common entry point: steal or guess a maintainer's credentials, then publish a malicious version of a gem that thousands of projects already trust. Along that chain the only link the registry can change is the first one — how hard the credential is to steal. RubyGems.org already offered MFA. Ruby Shield made it mandatory, starting where the blast radius is largest: owners of gems above **180 million** total downloads, expanding coverage from there. The announcement gives no thresholds for later stages; it only says coverage expanded.

Hardware security keys and passkeys (WebAuthn) came on top. The difference from TOTP is phishing resistance rather than an extra step: a one-time code can be relayed to a real login page in real time, while a WebAuthn assertion is bound to an origin and a private key, so a credential captured by a phishing site cannot be replayed elsewhere.

</details>

## 二、Trusted Publishing：token 不是被偷，是被复制

即使认证再强，长期 API token 本身就是负债：它躺在 CI 配置和开发机上，泄露一次就能被任何发现它的人重放——原文是 "a single leaked token can be replayed by anyone who finds it"。MFA 管的是人登录，管不到一个已经存在于环境变量里的字符串。Trusted Publishing 换掉这条路径：不存永久 token，把 gem 与受信环境（例如某个 GitHub Actions workflow）绑定，每次发布通过 OpenID Connect 交换一个短时凭据。三个直接后果：没有可泄露的长效 secret；凭据几乎立即过期，可重放的窗口极短；provenance 变得可见，发布出来的东西能对应回产生它的 repository 和 workflow。

第三条是长期收益：出问题时不必从"哪个 token 发的包"倒推，直接看发布来源。workflow 侧唯一必须做对的是让 job 有权取 OIDC token：

```yaml
permissions:
  id-token: write
  contents: read
```

公告未给出 rubygems.org 侧绑定 gem 时需要填的字段；但 4.1.0.beta2 的说明写了 "gem push attaches provenance to your releases with no extra setup"。

<details markdown="1">
<summary>English</summary>

Even with strong authentication, long-lived API tokens remain a liability: they sit in CI configurations and on developer machines, and one leak can be replayed by anyone who finds it. MFA governs a human login; it does not govern a string that already lives in an environment variable. Trusted Publishing replaces that path: instead of storing a permanent token, a gem author connects the gem to a trusted environment such as a GitHub Actions workflow, and each publish exchanges a short-lived credential over OpenID Connect. Three consequences follow: nothing long-lived to leak; credentials expire almost immediately, so the replay window is tiny; and provenance becomes visible, tying a release to the repository and workflow that produced it.

The third one is the long-term payoff — incident response starts from the publish origin instead of "which token pushed this". On the workflow side the one thing that must be right is granting the job permission to fetch an OIDC token:

```yaml
permissions:
  id-token: write
  contents: read
```

The announcement does not detail the fields needed when binding a gem on rubygems.org. The 4.1.0.beta2 notes do state that "gem push attaches provenance to your releases with no extra setup".

</details>

## 三、Bundler lockfile checksums：补上 registry 补不了的那一段

registry 能保证"我发出去的是什么"，保证不了"你装进来的是什么"。中间有一段它看不见的窗口：gem 发布之后、被安装之前，包可能在任何一跳（镜像、缓存、传输）被替换。认证和授权对这一段完全无感，因为它们检查的是"谁有权发布"，不是"你拿到的字节是不是当初那一份"。Lockfile Checksums 在客户端补这一段：开启后 Bundler 把每个版本的 checksum 记进 lockfile，安装前逐条校验，不匹配就在进入开发机或生产部署之前失败。这项工作花了将近两年、四名工程师。**默认值变化：Bundler 4 起默认开启。** 已有项目可以补齐：

```bash
bundle lock --add-checksums
```

边界要说清：它校验的是 lockfile 里钉住的版本，把"我锁定过的字节"变成可验证断言；它不判断这个版本本身是否恶意——那归 MFA、provenance 和冷却管。

<details markdown="1">
<summary>English</summary>

The registry can guarantee what it published; it cannot guarantee what you installed. Between publication and installation there is a window it cannot see, where a package can be substituted at any hop — mirror, cache, transport. Authentication and authorization are blind to it, because they check who may publish, not whether the bytes you received are the ones that were published. Lockfile checksums close that gap on the client: when enabled, Bundler records the checksum of every gem version in the lockfile and verifies each one before installation, so a tampered or substituted package fails before it reaches a developer machine or a production deploy. The work took nearly two years and four engineers. **Default change: on by default from Bundler 4.** Existing projects can add checksums with:

```bash
bundle lock --add-checksums
```

Know the boundary: it verifies the versions pinned in the lockfile, turning "the bytes I locked" into a checkable assertion. It does not judge whether that version is malicious — that belongs to MFA, provenance and cooldowns.

</details>

## 四、密码复用：登录时校验，命中就发重置链接

密码复用是一条很稳定的接管通道：某个不相关站点泄露的凭据被原样重放到包注册表，攻击者不需要做任何针对 Ruby 的工作。RubyGems.org 现在在登录时把用户密码与 Have I Been Pwned 数据库比对（changelog 补充：注册和密码重置时也做）。命中已泄露密码时，用户会看到解释，并**自动收到重置链接**，改完密码即可继续使用。

关键在实现约束：检查是私下完成的，**不会把完整密码或完整哈希发给第三方**——公告只给出这条底线，没有说明具体的局部比对方式。这里没有可配置项，它是登录路径上的固定行为。

<details markdown="1">
<summary>English</summary>

Password reuse is a durable takeover channel: a credential leaked by an unrelated site gets replayed against a package registry, and the attacker needs no Ruby-specific work at all. RubyGems.org now compares the password against the Have I Been Pwned database at login (the changelog adds registration and password reset). When a compromised password is detected, the user sees an explanation and is **automatically sent a reset link**, then carries on as normal.

The implementation constraint is the interesting part: the check is done privately, **without ever sending the full password or its full hash to a third party**. That is the only guarantee the announcement states; it does not describe how the local comparison is done. There is nothing to configure; it is fixed behaviour on the login path.

</details>

## 五、推送端点：不解析 metadata 也能认出恶意 gem

旧验证逻辑把 gem 的 metadata 解包成 Ruby 对象再检查。问题在于"解包成对象"本身就是攻击面：构造过的 gem 能让这一步消耗不成比例的资源，把 DoS 打在 push 进程上——目标不是数据，是发布通道的可用性。新规则反过来：**完全不解析 metadata**，只按位置提取期望的那几个值，于是能在更早的阶段识别这类 gem。schema 不是拍出来的——Aaron Patterson 审计了已发布的 180,000+ 个 gem，用真实 metadata 建出结构，push 再拿它校验。

同一批工作还有配套的滥用响应：保留 gem 名的保护、一次性邮箱域名封禁、webhook 限流、垃圾账号清理、滥用事件期间可临时开启的注册闸门；监控接在 login、signup 和 gem-push 的行为上，于是"调查可疑活动"从一次性救火变成可重复流程。

<details markdown="1">
<summary>English</summary>

The old validation path unpacked a gem's metadata into Ruby objects and inspected the result. Unpacking is itself an attack surface: a crafted gem can make that step consume disproportionate resources and mount a denial of service against the push process. The target is not data, it is the availability of the publishing channel. The new rules invert this: they detect these gems **without parsing the metadata at all**, extracting only the values they expect, which catches the pattern much earlier. The schema is not guesswork — Aaron Patterson audited all 180,000+ published gems to build a structure from real metadata, and pushes are validated against it.

The same stretch added abuse response: protection on reserved gem names, blocks on disposable email domains, webhook rate limits, spam-account cleanup, and temporary registration controls that can be switched on during an active abuse event. Monitoring is wired into login, signup and gem-push behaviour, so investigating suspicious activity became a repeatable workflow instead of a one-off scramble.

</details>

## 六、依赖冷却：把"投毒即被安装"的时间窗拿掉

投毒者赌的是一个很窄的窗口：账号被拿下、恶意版本发布，接下来几分钟内任何一次 `bundle install` 都直接解析到它。版本刚发布时没人举报，也没有检测覆盖它。冷却的机制是把"新"本身当风险信号：一个版本在公开发布满配置的时长之前一律被拒。于是解析器不会在投毒后的头几个小时选中它，这段时间留给检测、举报和下架。

前置条件是 Bundler 必须知道每个版本的发布时间。RubyGems.org 的 Compact Index 原本不提供该字段，为此重建索引，让它为每个版本返回 publish 时间——changelog 记载由 Jenny Shen 与 Shopify 团队用 dual-write 迁移加开关切换完成，客户端无感知。

默认值现状：冷却随 **Bundler 4.0.13**（2026 年 6 月）发布，是 **opt-in**；4.1.0.beta1 扩到 `gem install`、`update`、`outdated`。参数与命令细节见专栏另一篇（原文 *Cool down before you install*），这里只讲机制。

<details markdown="1">
<summary>English</summary>

An attacker who takes over an account is betting on a narrow window: the account is compromised, a malicious version ships, and any `bundle install` in the following minutes resolves straight to it. Nothing is reported yet and no detection covers a version that just appeared. Cooldowns treat newness itself as a risk signal: a version is refused until it has been public for a configured period. Resolution therefore cannot pick a poisoned release in its first hours, and that time goes to detection, reporting and takedown.

The prerequisite is that Bundler must know when each version was published. RubyGems.org's Compact Index did not carry that field, so it was rebuilt to serve each version's time of publish — the changelog records that Jenny Shen and the team at Shopify did it through a dual-write migration and a flagged cutover, with no disruption for clients.

Current defaults: cooldowns shipped with **Bundler 4.0.13** in June 2026 as **opt-in**; 4.1.0.beta1 extends them to `gem install`, `update` and `outdated`. Flag names and commands are covered in a separate post in this column (source: *Cool down before you install*); this section stays on mechanism.

</details>

## 七、运营成熟度：runbook 从 9 份到 72 份

安全机制最终落在一个能在凌晨三点被叫醒的人身上。四年里这一层的变化可以逐项点名：

- **值班**：从"一小队无薪志愿者"变成 follow-the-sun 轮转，任何一小时都有人醒着负责；现在是 primary + secondary 两轮，changelog 列了具体名单。
- **runbook**：覆盖监控与常见运维任务的文档从 **9 份增长到 72 份**，任何 on-call 工程师都能处理自己不熟悉的系统。
- **入职与离职**：标准 onboarding session 把新工程师、安全岗、轮转贡献者走一遍栈；离职则有 checklist 逐项列出要撤销的每一个访问点——公告只说"每一个访问点"，**没有点名具体条目**（例如是否含密码管理器访问，素材未给出）。
- **政策与平台**：书面 PII 政策、明确的团队角色、每次事故留书面 postmortem；站点跑在 Ruby 4 与 Rails 8.1 上，每天超过 10 亿次请求。

这一串看似与供应链无关，实际直接缩小攻击面：一个离职者忘掉的旧凭据，就是一条不需要 0-day 的入口。

<details markdown="1">
<summary>English</summary>

Security mechanisms ultimately rest on a person who can be woken at 3 a.m. Over four years this layer changed in ways that can be listed:

- **On-call**: from a small team of unpaid volunteers to a follow-the-sun rotation, with an engineer awake and responsible at every hour; today there are primary and secondary rotations, with names listed in the changelog.
- **Runbooks**: documentation for monitors and common operational tasks grew from **9 to 72**, so any on-call engineer can respond to a system they have never touched.
- **Onboarding and offboarding**: a standard session walks every new engineer, security hire and rotating contributor through the stack; the offboarding checklist catalogues every access point to revoke. The announcement says "every access point" and **does not name individual items** (whether password-manager access is on the list is not stated in the material).
- **Policy and platform**: a written PII policy, defined team roles, a written postmortem for every incident; the service runs on Ruby 4 and Rails 8.1 and serves over a billion requests a day.

None of this looks like supply-chain work, yet it shrinks the attack surface directly: a forgotten credential belonging to someone who left is an entry point that needs no 0-day.

</details>

## 八、Security Engineers in Residence：AI 便宜了"发现"，人贵在"确认"

Alpha-Omega 资助的这个项目建立在一个观察上：让发现变便宜的同一批 AI 工具，也把"原始信号"变成攻击者可以立刻使用的东西。攻击者拿到信号就动手；负责任的报告者不能——必须先有人确认漏洞是真的、在实践中意味着什么、值不值得占用维护者的时间。这一步只能由人做，而人是稀缺的一端。

流程因此固定成四步：扫描优先项目 → 人工确认 → **用 Ruby 的部署语境评估严重性，而不是通用评分** → 与维护者协调披露（上限 90 天）。没有报告会在人工确认之前到达维护者手里。团队按"能判断"来配：Dushan Karovich-Wynne 负责扫描、确认与披露，Colby Swandale 负责技术，Marty Haught 掌方向，另有 Matt Mongeau、Patrick Linnane（Homebrew 维护者）、Maciej Mensfeld、Mike Dalessio（Rails 安全团队代表），以及提供 Ruby Core 视角的 @kou 和熟悉包生态结构的 Andrew Nesbitt。

首个案例是报给 Nokogiri 维护者的 CSS 查询 tokenizer ReDoS，被快速确认并修复。选它做第一个不是因为它影响最大，而是因为它够小，能把"扫描 → 确认 → 披露"压测一遍。

数据（来自 2026 年 10 月 changelog）：

| 项 | 数值 |
| --- | --- |
| 名单上的 gem | 619 个 |
| 合计下载量 | 1580 亿次 |
| 单个 gem 下载量过 10 亿 | 26 个 |
| 已扫描 | 317 个 |
| 复核过的发现 | 134 条 |
| 被判无效（不可达 / 预期行为 / 重复） | 120 条（90%） |
| 已报给维护者或 advisory 渠道 | 约 15 条 |
| 已开的安全公告 | 6 个 |

那 90% 是这套流程最重要的产出：不做人工确认，维护者会收到九成噪音。一个已公开的结论在 rubyntlm（9400 万+ 下载的 NTLM 认证 gem）：它的 NTLMv2 密码校验**忽略传进来的密码，总是拿空密码比对**，于是任何知道有效用户名的人都能登录依赖它的应用。维护者评为 critical，9.3/10，修复版本 **0.6.6**。

<details markdown="1">
<summary>English</summary>

The Alpha-Omega-funded program rests on one observation: the same AI tooling that makes finding cheap also turns a raw signal into something an attacker can act on immediately. An attacker moves the moment a tool surfaces something; a responsible reporter cannot. Someone has to confirm the vulnerability is real, work out what it means in practice, and decide whether it is worth a maintainer's time. That step is human, and people are the scarce part.

The workflow is fixed at four steps: scan prioritized projects → confirm by hand → **assess severity using Ruby deployment context rather than a generic score** → coordinate disclosure with maintainers (90 days is the upper limit). Nothing reaches a maintainer before a person has confirmed it. The team is assembled for judgement: Dushan Karovich-Wynne leads scanning, verification and disclosure, Colby Swandale works the technical side, Marty Haught steers the program, joined by Matt Mongeau, Patrick Linnane (a Homebrew maintainer), Maciej Mensfeld, Mike Dalessio (Rails Security team rep), with @kou for the Ruby Core perspective and Andrew Nesbitt on package-ecosystem structure.

The first engagement was a ReDoS in the CSS query tokenizer reported to the Nokogiri maintainers, quickly validated and fixed. It was picked because it was small enough to pressure-test the scan → verify → disclose path, not because it was the largest risk.

Numbers, from the October 2026 changelog:

| Item | Value |
| --- | --- |
| Gems on the list | 619 |
| Combined downloads | 158 billion |
| Gems past 1 billion downloads each | 26 |
| Scanned so far | 317 |
| Findings evaluated | 134 |
| Rejected (unreachable / intended behaviour / duplicate) | 120 (90%) |
| Reported to maintainers or advisory channels | about 15 |
| Security advisories opened | 6 |

That 90% is the program's most important output: without human confirmation, maintainers would receive nine parts noise to one part signal. One public result sits in rubyntlm (an NTLM authentication gem with over 94 million downloads): its NTLMv2 password check **ignored the password it was given and compared every login against an empty password**, so any application relying on it let in anyone who knew a valid username. The maintainer rated it critical, 9.3 out of 10, and fixed it in **0.6.6**.

</details>

## 九、要做什么

| 场景 | 动作 |
| --- | --- |
| 有发版权限的任何 gem | 在 RubyGems.org 开启 MFA，优先用硬件安全密钥或 passkey（WebAuthn） |
| 从 CI 发布 gem | 绑定受信 workflow 并切到 Trusted Publishing，用 `permissions: id-token: write` 取 OIDC token |
| 任何跑 `bundle install` 的仓库 | 确认 Bundler 4（checksums 默认开）或执行 `bundle lock --add-checksums`，把 `Gemfile.lock` 连同 checksum 一起提交 |
| 依赖多、更新快的服务 | 评估依赖冷却：先在非关键仓库开启，量一下"发布到解析到"的实际延迟 |
| 用了 rubyntlm | 升级到 `0.6.6` 或更高 |
| 维护 gem 或想报漏洞 | 联系 gem-security@rubygems.org，或把项目提交给该计划复核 |

<details markdown="1">
<summary>English</summary>

Treat the first row as policy rather than a task: any account that can publish a gem can ship code to every project depending on it, so MFA there is a precondition, not a hardening step.

| Case | Action |
| --- | --- |
| Any gem you can publish | Enable MFA on RubyGems.org, preferring a hardware security key or passkey (WebAuthn) |
| Publishing gems from CI | Bind the gem to a trusted workflow and switch to Trusted Publishing, requesting the OIDC token with `permissions: id-token: write` |
| Any repository running `bundle install` | Confirm Bundler 4 (checksums on by default) or run `bundle lock --add-checksums`, and commit `Gemfile.lock` together with the checksums |
| Services with many dependencies that move fast | Evaluate dependency cooldowns: enable them on a non-critical repository first and measure the real publish-to-resolve delay |
| Using rubyntlm | Upgrade to `0.6.6` or later |
| Maintaining a gem, or reporting a vulnerability | Email gem-security@rubygems.org, or submit the project for review |

</details>

## 参考

- [Ruby Shield: A Reflection on Four Years of Securing the Ruby Supply Chain](https://rubycentral.org/news/ruby-shield-a-reflection-on-four-years-of-securing-the-ruby-supply-chain/)，2026-09-08（2026-09-12 修订）
- [Strengthening Security for the Ruby Ecosystem: A Team of Security Engineers in Residence](https://rubycentral.org/news/strengthening-security-for-the-ruby-ecosystem-2-2/)，2026-06-10
- 数据补充：[Ruby Central's OSS Changelog: October 2026](https://rubycentral.org/news/ruby-centrals-oss-changelog-october-2026/)，2026-10-28