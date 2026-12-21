---
title: "把威胁模型写进仓库：SECURITY.md、可达性与差分 oracle"
date: 2026-12-21 09:30:00 -0600
categories: [ruby, notes]
tags: [remote-ruby, ruby, rails, security, puma, threat-model, monitoring, formal-methods]
description: >-
  Nate Berkopec 这期把「安全」拆成可执行的东西：SECURITY.md 里写防谁、信任谁、哪里能放不可信数据；
  用可达性替代静态报告；SaaS 用跨租户金丝雀当失败测试；三条监控抓 RCE 的第一现场。
  最硬的一段是用 Lean 写一个「完美 HTTP 服务器」给 Puma/Falcon/Pitchfork 当差分 oracle——它不是 Ruby 或 Puma 的证明。
---

> 素材：Remote Ruby #379 — Nate Berkopec 2，[remoteruby.com/2260490/episodes/20291311](https://www.remoteruby.com/2260490/episodes/20291311)。
> 原文摘录：[Remote Ruby 技术摘录](/posts/remote-ruby-technical-notes/)。
> 说明：本文是单期精读；节目里的数字均为口播、未复现，正文标「口播」。仓库侧事实（Puma 的三份治理文件）按摘录的核对结果转述。

这期的价值在于**它把安全从「态度」变成了「可判定的条目」**。一个库该声明自己防不住什么；一个 SaaS 该写出哪个请求是红的；一个维护者该承认自己设的门只验证门、不验证 diff。

下面按「声明 → 验证 → 观察 → 治理」四层走。每一层都能直接落到文件或代码上。

## TL;DR

- `SECURITY.md` 该回答三个问题：**我们防谁**、**我们信任谁**、**不可信数据允许出现在哪**（@00:13:26）。写不出来，说明威胁模型还没成型。
- 声明的价值在于**拒绝无效报告**：「AWS 被攻破我就完了」这种前提下的漏洞不该报给库作者（@00:14:05）；「机器上有 root 的攻击者 Puma 防不住」（@00:14:35）。
- 安全验证的方向要从静态报告转向**可达性**（@00:09:45、@00:11:06）：Ruby 4.0.x 那个 RCE 理论成立，但实际利用要在极窄的条件下完成（@00:10:27）。
- SaaS 的等价物是**跨租户金丝雀**：以租户 A 登录去读租户 B 的数据，能读到就是红的失败测试（@00:08:47）。不需要懂底层机制，只需要懂自己的鉴权模型。
- 三条监控：segfault / 进程重启（RCE 尝试偏几个字节就会崩，Puma 自动重启，外面看不见，@00:23:03、@00:23:39）、每小时一美元额度（口播）的日志 agent（@00:24:42）、把 LLM key 当资产看待（@00:20:37）。
- Puma 把政策落成了三份文件：`governance/CONTRIBUTING.md`（PR 必须引用 `ready` issue，`/approve` 记入 `.github/APPROVED_CONTRIBUTORS`）、`AGENTS.md`（AI 使用披露 + 不对称原理）、`governance/SECURITY.md`（威胁模型）。
- rack-proof 用 Lean 写「完美 HTTP 服务器」当差分 oracle，跑 Puma/Falcon/Pitchfork 对照（@00:51:01、@00:51:13）——**它不是 Ruby 的证明，也不是 Puma 的证明**（@00:52:05）。

<details markdown="1">
<summary>English</summary>

The value here is that it turns security from an **attitude into decidable entries**. A library should state what it cannot defend against; a SaaS should write down which request must fail; a maintainer should admit the hurdles only verify the hurdles, not the diff.

Four layers below: declare → verify → observe → govern. Each maps directly onto a file or a piece of code.

- `SECURITY.md` should answer three questions: **who we defend against**, **who we trust**, and **where untrusted data may live** (@00:13:26). If you cannot write it, the threat model does not exist yet.
- The declaration's value is **rejecting invalid reports**: vulnerabilities premised on "if AWS gets hacked, I'm done" do not belong in a library's inbox (@00:14:05), and "Puma can't defend against an attacker with root on the machine" (@00:14:35).
- Verification should move from static reports to **reachability** (@00:09:45, @00:11:06): the Ruby 4.0.x RCE is theoretically sound but needs extremely narrow conditions to exploit (@00:10:27).
- The SaaS equivalent is a **cross-tenant canary**: sign in as tenant A, try to read tenant B's data, and a successful read is a red failing test (@00:08:47). You do not need to understand the low-level mechanism, only your own authorization model.
- Three monitors: segfault/process restarts (an RCE attempt a few bytes off crashes the worker, Puma restarts it, and from outside nothing looks wrong — @00:23:03, @00:23:39); an hourly log agent on a one-dollar budget (@00:24:42, spoken); and LLM keys treated as assets (@00:20:37).
- Puma landed the policy as three files: `governance/CONTRIBUTING.md` (PRs must reference a `ready` issue; `/approve` records into `.github/APPROVED_CONTRIBUTORS`), `AGENTS.md` (AI disclosure plus the asymmetry principle), and `governance/SECURITY.md` (the threat model).
- rack-proof builds a "perfect HTTP server" in Lean as a differential oracle against Puma/Falcon/Pitchfork (@00:51:01, @00:51:13) — **it is not a proof of Ruby, nor of Puma** (@00:52:05).

</details>

## 一、`SECURITY.md` 的三个空位

> "everyone should have a security.md file, which discusses what is your threat model" —— @00:13:26

威胁模型不是形容词，是三个能填空的位置：**我们防谁**（网络上的匿名请求者、能调到 app 端口的人、能改配置的人）、**我们信任谁**（能改 `puma.rb`、环境变量、加载路径的人）、**不可信数据允许出现在哪**（明确的入口清单 + 谁负责 sanitize）。填不出来，说明模型还没成型。节目的两个例子把「防谁」写得极硬：

> "if AWS gets hacked, I'm done. So don't come to me with vulnerabilities about if an AWS account is hijacked" —— @00:14:05

> "Puma can't defend against an attacker with root on the machine" —— @00:14:35

第三格最难写，因为它是**库与使用者之间的责任切分**。`Rack::MiniProfiler` 的例子很典型：它到处是「能放用户数据、再反射给管理员看」的界面（@00:15:37），不可能全部防住，于是承诺收窄到一句可执行的话——**默认配置下出现的东西我们负责 sanitize，其它你自己负责**（@00:16:05）。

这句话的形状值得套用到任何「会反射用户输入」的工具上：不是承诺「我们安全」，而是承诺「默认输出经过清洗，你自定义的部分不在承诺范围内」。

<details markdown="1">
<summary>English</summary>

> "everyone should have a security.md file, which discusses what is your threat model" —— @00:13:26

A threat model is not an adjective; it is three fillable blanks: **who we defend against** (anonymous requesters, whoever can reach the app port, whoever can change config), **who we trust** (whoever can edit `puma.rb`, environment variables, the load path), and **where untrusted data may live** (an explicit entry-point list plus who sanitizes). If you cannot fill them in, the model does not exist. Two examples on the show make the first blank very hard-edged:

> "if AWS gets hacked, I'm done. So don't come to me with vulnerabilities about if an AWS account is hijacked" —— @00:14:05

> "Puma can't defend against an attacker with root on the machine" —— @00:14:35

The third blank is hardest because it **splits responsibility between library and user**. `Rack::MiniProfiler` is the canonical case: it is full of surfaces where user data can be stored and reflected back to an admin (@00:15:37), and not all of it can be defended, so the promise narrows to one executable sentence — **what appears under the default configuration is sanitized by us; anything you customize is yours** (@00:16:05).

The shape generalizes to any tool that reflects user input: do not promise "we are secure", promise "default output is sanitized, and your customizations are outside the promise".

</details>

## 二、可达性：把「理论成立」变成「我打给你看」

> "stop doing static analysis on security and to instead hack yourself" —— @00:09:45

> "The industry term is reachability" —— @00:11:06

论证很硬：Ruby 4.0.x 那个 RCE，理论成立，但实际利用要求在极窄的条件下完成——像上千根圆木来回移动、位置和速度都得刚好，中途一次 GC 就全乱（@00:10:27）。**只有真去打一遍，才知道它到底有多难。** LLM 输出的漏洞清单没有这个维度：它能列出「代码里有 `eval`」，但判断不了「从这个入口能不能走到那个 `eval`，参数可不可控」。

对 SaaS，等价物不需要你懂内存布局，只需要懂鉴权模型：

```ruby
# spec/security/tenant_isolation_spec.rb
RSpec.describe "cross-tenant access", type: :request do
  let(:tenant_a) { create(:tenant) }
  let(:tenant_b) { create(:tenant) }
  let(:user_a)   { create(:user, tenant: tenant_a) }

  it "cannot read another tenant's records" do
    record = create(:employee, tenant: tenant_b)

    sign_in(user_a)
    get "/employees/#{record.id}"

    expect(response).to have_http_status(:not_found)   # 红 = 越权成立，不是 :ok
  end
end
```

这类用例有三个必须遵守的约定，否则它会退化成装饰：

1. **断言要断言「读不到」，不是「不报错」**：`404`/`403` 都行，`200` 一律红；
2. **对象必须真的属于另一个租户**：用 `create(:employee, tenant: tenant_b)`，不要用当前用户的记录；
3. **每个资源类型一份**：`/employees/:id` 通过不代表 `/invoices/:id` 通过，越权漏洞总是长在你没写测试的那个 controller 上。

<details markdown="1">
<summary>English</summary>

> "stop doing static analysis on security and to instead hack yourself" —— @00:09:45

> "The industry term is reachability" —— @00:11:06

The argument is hard-edged: the Ruby 4.0.x RCE is theoretically sound, but exploiting it requires extremely narrow conditions — like a thousand logs shuffling back and forth with positions and velocities all landing right, and one GC in the middle scrambles everything (@00:10:27). **Only by actually attacking it do you learn how hard it is.** An LLM's vulnerability list has no such dimension: it can report "there is an `eval` in this code" but cannot judge "can this entry point reach that `eval`, with attacker-controlled arguments".

For a SaaS, the equivalent needs no memory-layout expertise, only your authorization model:

```ruby
# spec/security/tenant_isolation_spec.rb
RSpec.describe "cross-tenant access", type: :request do
  let(:tenant_a) { create(:tenant) }
  let(:tenant_b) { create(:tenant) }
  let(:user_a)   { create(:user, tenant: tenant_a) }

  it "cannot read another tenant's records" do
    record = create(:employee, tenant: tenant_b)

    sign_in(user_a)
    get "/employees/#{record.id}"

    expect(response).to have_http_status(:not_found)   # red = cross-tenant read succeeded
  end
end
```

Three conventions keep this from decaying into decoration:

1. **Assert "cannot read", not "no error"**: `404` or `403` are fine; `200` is always red;
2. **The record must truly belong to the other tenant**: `create(:employee, tenant: tenant_b)`, not the current user's own record;
3. **One spec per resource type**: `/employees/:id` passing says nothing about `/invoices/:id`; privilege-escalation bugs live in the controller you did not write a test for.

</details>

## 三、三条监控：抓 RCE 的第一现场

| 监控 | 为什么它有效 | 落地形状 |
| --- | --- | --- |
| segfault / 进程重启 | RCE 尝试偏几个字节就崩，Puma 自动重启子进程，从外面看「没有异常」（@00:23:03、@00:23:39） | 每次 worker fork 计数，突增即告警 |
| 日志 agent | 别把整份日志丢给模型；每小时起一个会话、一美元额度，让它 agentic 地搜最近一小时（@00:24:42） | 定时任务 + 硬预算 + 「拉绳」出口 |
| LLM key 资产化 | 攻击者打掉存环境变量的大仓库、批量收割 key 转卖（@00:20:37） | 明确「存在哪、谁能读、泄露后怎么轮换」 |

这条最容易被忽略，因为它**在外部门禁上不可见**：进程崩了、Puma 拉起来，你的 uptime 监控和 5xx 面板都可能毫无波动。所以监控对象要选「worker 的启动次数」而不是「请求的错误率」——`config/puma.rb` 里用 `on_worker_boot` 每 fork 计一次，计数突增就说明有 worker 在悄悄死掉。

第二条的关键不是「用 LLM 看日志」，而是**给它设预算和出口**。整份日志塞进上下文的成本与噪声都不可控；按小时切片、给硬额度、让它主动「拉绳」，才是可运维的形状。第三条最反直觉：如果攻击者的目标是收割 key，那么「环境变量存在哪、谁能读」本身就是威胁模型的一部分，不是运维细节。

<details markdown="1">
<summary>English</summary>

| Monitor | Why it works | Implementation shape |
| --- | --- | --- |
| segfault / process restarts | An RCE attempt a few bytes off crashes the worker; Puma restarts the child and from outside "nothing looks wrong" (@00:23:03, @00:23:39) | Count every worker fork; alert on a spike |
| A log agent | Do not dump the whole log into a model; start an hourly session with a one-dollar budget and let it agentically search the last hour (@00:24:42) | Scheduled job + hard budget + a "pull the cord" exit |
| LLM keys as assets | Attackers hit large repos holding environment variables and harvest keys for resale (@00:20:37) | Decide where they live, who can read them, how to rotate after a leak |

The first is the most overlooked because it is **invisible to external gates**: the process dies, Puma respawns it, and neither your uptime monitor nor your 5xx dashboard moves. So monitor worker boot counts rather than request error rates — one increment per fork via `on_worker_boot` in `config/puma.rb`, and a spike means workers are dying quietly.

The second is not about "using an LLM on logs" but about **giving it a budget and an exit**. Dumping an entire log into a context window is neither cheap nor controllable; hour-sized slices with a hard budget and an explicit escalation path are operable. The third is the most counterintuitive: if attackers are harvesting keys, then "where environment variables live and who can read them" is part of the threat model, not an ops detail.

</details>

## 四、后量子：先问「谁在 tap 你的流量」

> "Are we saying that somebody has got a tap in a data center somewhere and is hoovering up petabytes of traffic" —— @00:19:49

NSA 建议弃用 256-bit 椭圆曲线之后（@00:02:16），后量子成了安全清单上的固定项。但对一个 Rails SaaS，先要问的是「harvest now, decrypt later 里那个 harvest 是谁在做」。如果没有人有能力在中间长期抄走你的入站流量，这条威胁对你就是零权重；而对一个 Rails SaaS，**DOS 和勒索才是现实威胁**（@00:20:31）。

这条推理的通用形式是：**威胁模型是按「谁有能力」排序的，不是按「新闻热度」排序的**。把威胁列成表，每行写「谁能做、成本多少、我能不能观察到」，你会发现大多数条目被自己的第二列打掉了。

<details markdown="1">
<summary>English</summary>

> "Are we saying that somebody has got a tap in a data center somewhere and is hoovering up petabytes of traffic" —— @00:19:49

After the NSA recommended deprecating 256-bit elliptic curves (@00:02:16), post-quantum became a fixed line item on security checklists. But for a Rails SaaS the first question is who is doing the "harvest" in harvest-now-decrypt-later. If nobody can sit in the middle and copy your inbound traffic for years, that threat has zero weight for you — and for a Rails SaaS, **DOS and extortion are the realistic threats** (@00:20:31).

The general form: **rank threats by who is capable, not by news volume**. Put them in a table with columns for "who can do it", "at what cost", "can I observe it", and most rows eliminate themselves in the second column.

</details>

## 五、Puma 的三份治理文件

节目里说 Puma 改成「首次贡献者的 PR 自动关闭」。去核仓库会发现它比口播更精确，落在三个文件上：

| 文件 | 内容 | 可执行的部分 |
| --- | --- | --- |
| `governance/CONTRIBUTING.md` | 所有 PR（docs-only 除外）必须引用带 `ready` 标签的 issue | 未获批的首次贡献者需先在 issue 说明方案，维护者 `/approve` 记入 `.github/APPROVED_CONTRIBUTORS`，否则 CI 自动关闭；含 AI 使用披露要求 |
| `AGENTS.md` | 给 agent 的规则 | 允许开「带最小可复现」的 bug 报告、可补充复现细节；**只有**在 `APPROVED_CONTRIBUTORS` 里，才允许为 `ready` 的 issue 开 PR；每条必须带 `_This is AI-assisted. Model: <name>_` |
| `governance/SECURITY.md` | 威胁模型写成可判定条目 | 「我们防谁」：能连到 app 端口的人、能看/改 `pumactl` 与控制服务器之间加密流量的人、能到控制服务器但没有 token 的人 |

这三份文件的分工值得照抄：**贡献流程**（谁能开 PR）、**agent 规则**（AI 能做什么）、**威胁模型**（我们不承诺什么）是三个不同的问题，混在一个 `CONTRIBUTING.md` 里必然写不清。

`AGENTS.md` 里那段不对称原理是全篇最该抄的一句：

> "There is an asymmetry principle at work when you post with AI assistance. You generate thousands of words of output and hundreds of lines of code with 10 seconds of prompting, which consumes 15 minutes or more of maintainer human attention."

配套的口播数字说明这个门不是凭空的：Rails 有 1,500 个开放的 PR，正是因为「没有这样的政策」（@00:30:32）；Puma 曾经「一度有一个人开了 20 个 PR」（@00:32:30）；而现在「10 美分就能对它发起攻击」（@00:32:51）。

<details markdown="1">
<summary>English</summary>

The show says Puma moved to "auto-close first-time contributors' PRs". Checking the repo shows something more precise, spread over three files:

| File | Content | Executable part |
| --- | --- | --- |
| `governance/CONTRIBUTING.md` | Every PR (docs-only excepted) must reference an issue labeled `ready` | Unapproved first-time contributors explain their approach in the issue; a maintainer's `/approve` records them in `.github/APPROVED_CONTRIBUTORS`, otherwise CI closes the PR; includes AI-usage disclosure |
| `AGENTS.md` | Rules for agents | May open bug reports with a minimal reproduction and add repro detail; may open a PR for a `ready` issue **only** if the user is in `APPROVED_CONTRIBUTORS`; every comment must carry `_This is AI-assisted. Model: <name>_` |
| `governance/SECURITY.md` | The threat model as decidable entries | "Who we defend against": whoever can reach the app port, whoever can read/modify the encrypted traffic between `pumactl` and the control server, whoever can reach the control server without a token |

The division of labor is worth copying: **contribution process** (who may open a PR), **agent rules** (what AI may do), and **threat model** (what we do not promise) are three different questions, and folding them into one `CONTRIBUTING.md` guarantees they stay vague.

The asymmetry principle in `AGENTS.md` is the single most copyable paragraph:

> "There is an asymmetry principle at work when you post with AI assistance. You generate thousands of words of output and hundreds of lines of code with 10 seconds of prompting, which consumes 15 minutes or more of maintainer human attention."

The spoken numbers show the gate is not arbitrary: Rails has 1,500 open PRs precisely because "they don't have a policy like this" (@00:30:32); Puma once had "like 20 by one guy" (@00:32:30); and now "you can attack it with 10 cents" (@00:32:51).

</details>

## 六、rack-proof：拿 Lean 写个「完美服务器」当裁判

> "So the whole project basically builds a perfect HTTP server or HTTP parser in Lean" —— @00:51:01

> "we have a bunch of sort of blue code, which runs Puma, Falcon and Pitchfork against this perfect Lean server and says, where do they differ?" —— @00:51:13

做法是**逐句对齐规格**：把与 HTTP 服务器相关的几份 RFC（他数下来大约六七份，@00:48:11）和 Rack 规范逐句过一遍，判断「这句适不适用于 Puma」，适用的那句链接到 Lean 里已形式化的 HTTP 解析器对应位置。Lean 侧同时是可执行的解析器，于是它变成**差分测试的 oracle**：同一请求交给 Lean 侧和 Puma/Falcon/Pitchfork（以及 Rust、Go 的解析器与 nginx，@00:51:50）各算一遍，比差异。

边界必须说清，他自己强调了：

> "So it's not a formal proof of Ruby. It's not a formal proof of Puma" —— @00:52:05

它证明的是「Lean 里那个模型符合规格」，然后**用这个模型去挑出实现之间的差异**。差异是不是 bug 还要人判断，但被挑出来的数量让他自己都意外（@00:51:37）。

缺的那一层也讲得很清楚：

> "There's no translation layer between Ruby into one of these formal languages" —— @00:59:25

C 有形式化版本，Rust 有到 Lean 的 correspondence 层，Elixir 也有（José Valim 三天前刚发类型系统的形式化验证，还因此发现了类型系统的 bug，@01:01:53），**Ruby 没有**。所以现在只能靠「人理解那个翻译」，或者「信 AI 的理解」。他给的方向：给 Ruby 的一个子集建 correspondence 层，那么 Spindle（Ruby → C）理论上可以 **emit Lean 而不是 C**（@01:02:48）。

<details markdown="1">
<summary>English</summary>

> "So the whole project basically builds a perfect HTTP server or HTTP parser in Lean" —— @00:51:01

> "we have a bunch of sort of blue code, which runs Puma, Falcon and Pitchfork against this perfect Lean server and says, where do they differ?" —— @00:51:13

The method is **sentence-by-sentence spec alignment**: walk the HTTP server RFCs (he counted about six or seven, @00:48:11) and the Rack spec one sentence at a time, decide whether Puma is in scope, and link in-scope sentences to the corresponding part of a formally specified HTTP parser in Lean. The Lean side is also executable, which turns it into **a differential-testing oracle**: feed the same request to Lean and to Puma/Falcon/Pitchfork (plus the Rust and Go parsers and nginx, @00:51:50) and compare.

The boundary matters, and he states it himself:

> "So it's not a formal proof of Ruby. It's not a formal proof of Puma" —— @00:52:05

What it proves is "the Lean model matches the spec", and then it **uses that model to surface differences between implementations**. Whether a difference is a bug still needs a human, but the number it surfaced surprised him (@00:51:37).

The missing layer is equally clear:

> "There's no translation layer between Ruby into one of these formal languages" —— @00:59:25

C has a formalized version, Rust has a correspondence layer to Lean, Elixir has one too (José Valim had published formal verification of the type system three days earlier and found a bug in the type system because of it, @01:01:53), but **Ruby does not**. So today you rely on "a human understands the translation" or "trust the AI's understanding". His direction: build a correspondence layer for a Ruby subset, and Spindle (Ruby → C) could in theory **emit Lean instead of C** (@01:02:48).

</details>

## 七、门是自己设的，验证的是门

> "The future is that we are now throwing hurdles in front of AI to jump over" —— @00:53:54

反面案例来自工具产出、上到生产路径的那个 PR：

> "it was like sleeping for like 0.001 on a production path. And I was like, this is dumb" —— @00:53:14

也就是 `sleep(0.001)` 被放进了生产代码——一个能让「测试变绿」的改动，通过了所有门。所以出问题时，**要怀疑的是门，不是 AI**：门只能验证它检查的那件事，而 LLM 极擅长在被检查的那件事上做对、在被忽略的地方随意。

可操作的三条：

1. 每加一条门，写下它**证明什么、不证明什么**（就像 rack-proof 自己声明「不是 Ruby 的证明」）；
2. 对「动生产路径」的 diff 单独设门（性能敏感路径、`sleep`、重试、超时）；
3. 把 AI 披露写进流程，而不是写进道德（Puma 的 `_This is AI-assisted. Model: <name>_` 就是这个形状）。

<details markdown="1">
<summary>English</summary>

> "The future is that we are now throwing hurdles in front of AI to jump over" —— @00:53:54

The counter-example is the tool-produced PR that reached a production path:

> "it was like sleeping for like 0.001 on a production path. And I was like, this is dumb" —— @00:53:14

That is `sleep(0.001)` landing in production code — a change that makes tests go green, passing every gate. So when something breaks, **suspect the gates, not the AI**: a gate only verifies the thing it checks, and LLMs are very good at being right about that exact thing while improvising everywhere else.

Three actions:

1. For every gate, write down what it **does and does not prove** (the way rack-proof declares itself "not a proof of Ruby");
2. Add a separate gate for diffs touching production paths (hot paths, `sleep`, retries, timeouts);
3. Put AI disclosure into the process, not into ethics (Puma's `_This is AI-assisted. Model: <name>_` is exactly that shape).

</details>

## 要做什么

| 场景 | 动作 |
| --- | --- |
| 仓库没有 `SECURITY.md` | 先写三格：防谁 / 信任谁 / 不可信数据能放哪；库再加一句「我们的 sanitize 承诺到哪」 |
| 收到漏洞报告 | 先问可达性：谁能到入口、参数可不可控、需要什么前置条件 |
| 多租户 SaaS | 每个资源类型一条跨租户金丝雀请求，断言 `404/403`，不是断言「不报错」 |
| Puma / 任何多进程服务 | 监控 worker fork 计数与 segfault，别只看 5xx 和 uptime |
| 想用 LLM 看日志 | 按小时切片、给硬预算、留「拉绳」出口；别整份塞上下文 |
| 环境变量里有 LLM key | 当资产处理：谁能读、泄露后怎么轮换、能否改成短期凭证 |
| 有人提后量子 | 先问「谁有能力长期 tap 你的流量」；对大多数 SaaS，DOS 与勒索的权重更高 |
| 维护开源库 | 三份文件分开写：贡献流程 / agent 规则 / 威胁模型 |
| 用形式化工具 | 在 README 里声明它证明什么、不证明什么；差异仍需人判断 |

<details markdown="1">
<summary>English</summary>

| Case | Action |
| --- | --- |
| Repo has no `SECURITY.md` | Write the three blanks: who we defend against / who we trust / where untrusted data may live; for libraries, add where the sanitize promise ends |
| A vulnerability report arrives | Ask about reachability first: who reaches the entry point, are arguments controllable, what preconditions are required |
| Multi-tenant SaaS | One cross-tenant canary request per resource type, asserting `404/403` rather than "no error" |
| Puma or any multi-process server | Monitor worker fork counts and segfaults, not just 5xx and uptime |
| Wanting an LLM to read logs | Slice by the hour, set a hard budget, keep an escalation exit; never dump the whole log into context |
| LLM keys in environment variables | Treat them as assets: who can read them, how to rotate after a leak, can they become short-lived credentials |
| Someone raises post-quantum | First ask who is capable of tapping your traffic long-term; for most SaaS, DOS and extortion weigh more |
| Maintaining an open-source library | Keep three files separate: contribution process / agent rules / threat model |
| Using a formal-methods tool | State in the README what it proves and does not prove; differences still need human judgment |

</details>

## 参考

- [Remote Ruby #379 — Nate Berkopec 2](https://www.remoteruby.com/2260490/episodes/20291311)
- [puma/puma](https://github.com/puma/puma)、[governance/SECURITY.md](https://github.com/puma/puma/blob/main/governance/SECURITY.md)、[governance/CONTRIBUTING.md](https://github.com/puma/puma/blob/main/governance/CONTRIBUTING.md)、[AGENTS.md](https://github.com/puma/puma/blob/main/AGENTS.md)
- [nateberkopec/rack-proof](https://github.com/nateberkopec/rack-proof)
- [Lean 语言官网](https://lean-lang.org/)
- 单期摘录与全量索引：[Remote Ruby 技术摘录](/posts/remote-ruby-technical-notes/)

<details markdown="1">
<summary>English</summary>

- [Remote Ruby #379 — Nate Berkopec 2](https://www.remoteruby.com/2260490/episodes/20291311)
- [puma/puma](https://github.com/puma/puma), [governance/SECURITY.md](https://github.com/puma/puma/blob/main/governance/SECURITY.md), [governance/CONTRIBUTING.md](https://github.com/puma/puma/blob/main/governance/CONTRIBUTING.md), [AGENTS.md](https://github.com/puma/puma/blob/main/AGENTS.md)
- [nateberkopec/rack-proof](https://github.com/nateberkopec/rack-proof)
- [Lean language site](https://lean-lang.org/)
- Episode excerpt and full index: [Remote Ruby technical excerpts](/posts/remote-ruby-technical-notes/)

</details>
