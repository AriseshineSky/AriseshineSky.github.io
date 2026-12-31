---
title: "从 Kamal 抄什么：十条可迁移实践与三个反例"
date: 2026-12-30 13:00:00 +0800
categories: [kamal, playbook]
tags: [kamal, ruby, engineering, checklist, ci, architecture, anti-pattern]
description: >-
  把前四篇压成一张清单：十条能在一周内落到自己仓库的工程治理动作（每条给 Kamal 里的证据、
  最小改法和成本），以及三个别照抄的地方——全局 KAMAL 常量加反射 Thor 内部状态、
  monkey-patch SSHKit/Net::SSH、把整套 compose 集成测试塞进默认 bin/test。
---

> 本栏目第 5 篇 · 对照版本：`basecamp/kamal` commit `a60ddb0813e0006b872a36f8dc7a6475f3289c64`
> （`v2.13.0` 之后 1 个提交）。
> 专栏导航：[Kamal 工程治理](/learning/kamal/) · 上一篇：
> [安全与发布治理](/posts/kamal-security-release-and-supply-chain/)。

前四篇分别讲了历史、架构、测试与 CI、安全与发布。最后一篇只做一件事：**把它压成能执行的东西**。
十条实践按「投入从低到高」排，每条给 Kamal 里的证据、你的仓库里的最小改法和代价；
最后三个反例是「别照抄」的部分，同样给理由。

## TL;DR

- **十条里最便宜的三条**：给 Actions 钉 40 位 SHA + Dependabot cooldown（半小时内能做完）；
  给日志/配置输出包一层脱敏对象；把 `Gemfile.lock` 在 CI 里删掉再解析。
- **最贵但收益最大的两条**：命令返回 argv 数组而不是字符串（决定后面能否做打印式测试、脱敏、dry-run）；
  把文档 YAML 变成校验 schema（文档不会漂移，但 YAML 注释写法从此受约束）。
- **别照抄的三个例子**：全局 `KAMAL` 常量 + 通过 `instance_variable_get("@_invocations")` 反射 Thor 内部状态；
  在 `sshkit_with_ext.rb` 里集中 monkey-patch SSHKit/Net::SSH；把一套要起九台容器的集成测试放进默认 `bin/test`。
- **落地顺序**：先「形态」（命令是值、配置收口）→ 再「护栏」（打印式测试、精确 argv 桩、CI 矩阵）
  → 再「契约」（文档即 schema、最低版本门槛）→ 最后「发布与供应链」（SHA、provenance、脱敏审计）。

<details markdown="1">
<summary>English</summary>

- **The three cheapest of the ten**: pin Actions to 40-char SHAs and enable Dependabot cooldown (under half an hour); wrap log/config output in a redacting object; delete `Gemfile.lock` in CI before resolving.
- **The two most expensive, highest-return ones**: commands return argv arrays instead of strings (it determines whether printer-based tests, redaction, and dry runs are possible later); turn docs YAML into the validation schema (docs cannot drift, at the cost of constrained YAML comments).
- **Three things not to copy**: the global `KAMAL` constant plus reflecting Thor internals with `instance_variable_get("@_invocations")`; centralising monkey patches of SSHKit/Net::SSH in `sshkit_with_ext.rb`; putting a nine-container compose integration suite inside default `bin/test`.
- **Order of adoption**: shape first (commands as values, validation at construction) → guardrails (printer tests, exact-argv stubs, CI matrix) → contracts (docs-as-schema, minimum version gate) → release and supply chain (SHA pinning, provenance, redacting audit).

</details>

## 一、十条可迁移实践

| # | 实践 | Kamal 里的证据 | 最小改法 | 代价 |
| --- | --- | --- | --- | --- |
| 1 | Actions 钉 SHA + cooldown | `.github/workflows/ci.yml:19-22`、`.github/dependabot.yml:9-12` | 批量替换 `uses:` 为 40 位 SHA 加版本注释；Dependabot 加 `cooldown: default-days: 7` | 升级要手动改 SHA，但可脚本化 |
| 2 | 日志/导出的脱敏值对象 | `lib/kamal/utils/sensitive.rb:4-19` | 新加 `Redacted` 类，实现 `to_s`/`inspect`/`encode_with`，导出前递归替换 | 需要列出哪些字段敏感 |
| 3 | CI 里删 lockfile 再解析 | `.github/workflows/ci.yml:73-74` | 矩阵 job 第一步 `rm Gemfile.lock`；保留 lockfile 用于生产安装 | 解析耗时增加，可接受 |
| 4 | 工作流自身审计 | `.github/workflows/ci.yml:30-45` | 加 actionlint + zizmor 两个 step，顶层 `permissions: contents: read` | 偶尔要处理 lint 报错 |
| 5 | 精确 argv/env 桩守住凭据 | `test/test_helper.rb:160-165` | 现有 stub 改成比对完整 argv 与 env，而不是 `any_instance.stub` | 测试写起来更啰嗦，但会抓真 bug |
| 6 | 命令返回 argv 数组 | `lib/kamal/commands/base.rb:44-49` | 抽出 `run(cmd_array)` 边界，新代码一律返回数组；旧代码逐步迁移 | 迁移期两套风格并存 |
| 7 | 构造期校验 + 跨字段不变量 | `lib/kamal/configuration.rb:55-92` | 在 `Configuration#initialize` 末尾加 `ensure_*`，所有默认值集中在方法里 | 启动失败变早，错误信息要写好 |
| 8 | 文档即 schema | `lib/kamal/configuration/validation.rb:8-10`、`lib/kamal/configuration/validator.rb:200-220` | 先从一个配置文件入手：docs 示例 + 未知键拒绝 + 路径化错误 | 注释格式受约束；语义校验仍要写代码 |
| 9 | 部署锁 + 审计日志 | `lib/kamal/cli/base.rb:110-129`、`lib/kamal/commands/auditor.rb:10-19` | 远端 `mkdir` 锁，异常释放；每次变更 `echo` 一行 who/when/version | 需要在所有变更路径上包一层 |
| 10 | 可验证产物与最低版本门槛 | `.github/workflows/docker-publish.yml:55-58`、`lib/kamal/configuration.rb:370-376` | 镜像加 `provenance`/`sbom`；配置加 `minimum_version` 并在启动时检查 | 镜像构建时间略增 |

几条展开说明：

- **第 2 条的关键是「不需要调用方知道哪个值敏感」**。`Sensitive` 作为一个普通参数进入 argv 数组
  （`lib/kamal/utils.rb:15-27`、`lib/kamal/commands/app/proxy.rb:29-31`），SSHKit 日志和 YAML 导出自然脱敏；
  一旦要求业务代码「打印时记得调用 `redact`」，就一定会漏。
- **第 5 条不是测试技巧而是设计约束**。`stub_command` 断言的是 `capture_command` 收到的 argv 和 env 的
  精确值（`test/test_helper.rb:160-165`）；实现只要把凭据从 env 挪到参数，测试就挂。
- **第 7 条把「迁移错误」也算成不变量**。旧配置名直接报错并告诉用户改成什么
  （`lib/kamal/configuration.rb:384-392`），比写一条 changelog 有效得多。
- **第 8 条的自检能力**：`kamal docs` 直接打印同一份 schema（`lib/kamal/cli/main.rb:134-144`），
  运行时和文档永远是同一份；`.rubocop.yml:1-2` 的两行配置说明工具本身不需要花时间讨论。
- **第 9 条的分岔**：`--lock-wait` 只等自动锁、人工锁直接失败（`lib/kamal/cli/base.rb:156-190`）；
  审计与 hook 共享 `KAMAL_*` 标签（`lib/kamal/tags.rb:11-31`），事后追责、事前调试用同一套字段。
- **第 10 条的两个「不继续欠债」动作**：`minimum_version` 拒绝过旧客户端
  （`lib/kamal/configuration.rb:370-376`），`minimum kamal-proxy` 同理；生产安装用锁文件、
  CI 用新解析，两条路都保留。

<details markdown="1">
<summary>English · Section 1</summary>

Ten practices, cheapest first, each with Kamal evidence, smallest change, and cost: (1) SHA-pin Actions and add a Dependabot cooldown (`.github/workflows/ci.yml:19-22`, `.github/dependabot.yml:9-12`); (2) a redacting value object for logs and exports (`lib/kamal/utils/sensitive.rb:4-19`) — the point is callers never need to know which value is secret, since `Sensitive` rides along as an ordinary argument in argv arrays (`lib/kamal/utils.rb:15-27`, `lib/kamal/commands/app/proxy.rb:29-31`); (3) delete the lockfile in CI before resolving (`.github/workflows/ci.yml:73-74`) while production installs keep it; (4) audit workflows with actionlint and zizmor plus least-privilege `permissions` (`.github/workflows/ci.yml:30-45`); (5) exact argv/env stubs as a design constraint (`test/test_helper.rb:160-165`); (6) commands return argv arrays (`lib/kamal/commands/base.rb:44-49`); (7) construction-time validation plus cross-field invariants (`lib/kamal/configuration.rb:55-92`), including migration errors phrased as invariants (`:384-392`); (8) docs-as-schema with unknown-key rejection and path-prefixed errors (`lib/kamal/configuration/validation.rb:8-10`, `lib/kamal/configuration/validator.rb:200-220`), self-checkable via `kamal docs` (`lib/kamal/cli/main.rb:134-144`) and a two-line `.rubocop.yml:1-2`; (9) deploy lock plus audit log, where `--lock-wait` waits only for automatic locks and fails fast on manual ones (`lib/kamal/cli/base.rb:156-190`), and audit/hook tags share one `KAMAL_*` vocabulary (`lib/kamal/tags.rb:11-31`); (10) verifiable artifacts plus minimum version gates (`.github/workflows/docker-publish.yml:55-58`, `lib/kamal/configuration.rb:370-376`).

</details>

## 二、三个别照抄的地方

### 1. 全局 `KAMAL` 常量 + 反射 Thor 内部状态

`KAMAL = Kamal::Commander.new` 的注释说得很直白：SSHKit 用 `instance_eval`，为了写法方便（`lib/kamal/cli.rb:8-9`）。
本身还好，真正脆的是配套读取「当前命令/子命令名」的方式：

```ruby
# lib/kamal/cli/base.rb:286-304
def subcommand
  @kamal_subcommand ||= begin
    invocation_class, invocation_commands = *first_invocation
    if invocation_class != Kamal::Cli::Main
      invocation_commands[0]
    elsif subcommand_class = Kamal::Cli::Main.subcommand_classes[invocation_commands[0]]
      # `kamal app boot` records Main's `app` first, then App's `boot`
      instance_variable_get("@_invocations").fetch(subcommand_class, []).first
    end
  end
end

def first_invocation
  instance_variable_get("@_invocations").first
end

def reset_invocation(cli_class)
  instance_variable_get("@_invocations")[cli_class].pop
end
```

`@_invocations` 是 Thor 的私有状态，`subcommand` 的注释本身就承认这是对 Thor 行为的反向工程；
`reset_invocation` 还被 `kamal upgrade --rolling` 用来擦除调用记录（`lib/kamal/cli/main.rb:207-217`）。
它能工作，一半靠 `thor` 被钉在 `~> 1.3`，一半靠测试覆盖。**可迁移的部分是「CLI 层要能拿到
command/subcommand 给审计与 hook 用」，不是「用 `instance_variable_get` 去偷」**：
换成在 `Base#initialize` 时从 `ARGV`/选项里显式记录，或在包装 Thor 的入口处传上下文，都更稳。
全局常量本身在小工具里可以接受，但代价是测试必须**替换常量**（`test/cli/cli_test_case.rb:4-10`）、
同一进程里并发跑两个配置不可能。

<details markdown="1">
<summary>English · Anti-pattern 1</summary>

`KAMAL = Kamal::Commander.new` is justified by a comment — SSHKit uses `instance_eval`, so a global constant is convenient (`lib/kamal/cli.rb:8-9`). The fragile part is how command/subcommand names are recovered: `subcommand`, `first_invocation` and `reset_invocation` call `instance_variable_get("@_invocations")` (`lib/kamal/cli/base.rb:286-304`), reaching into Thor's private state; `reset_invocation` is even used by `kamal upgrade --rolling` (`lib/kamal/cli/main.rb:207-217`). It works because `thor` is pinned to `~> 1.3` and the behaviour is tested. The transferable part is "the CLI layer must expose command/subcommand to audit and hook context", not the reflection — record it explicitly from `ARGV`/options in `Base#initialize` or pass a context from a thin wrapper. The global constant forces tests to replace it (`test/cli/cli_test_case.rb:4-10`) and makes two configurations in one process impossible.

</details>

### 2. 集中 monkey-patch SSHKit / Net::SSH

`lib/kamal/sshkit_with_ext.rb` 是好写法（小模块、注释、版本门槛、有测试），但它是**必要之恶**而不是榜样。
它要解决的问题大多是上游缺口或行为差异：parallel runner 只报第一个失败还要等后续线程、
DNS 临时失败不重试、并发建连数不可限、net-ssh 7 往 stdout 打转发诊断、命令数组里不能带执行选项。
每一个补丁都依赖上游内部方法签名（`connect_ssh`、`with_ssh`、`command(args, options)`、`build_command`），
上游改一次就要跟着改。Kamal 的应对是：全部放一个文件、每条加注释、给关键补丁写测试
（`lib/kamal/sshkit_with_ext.rb:9-33`、`lib/kamal/sshkit_with_ext.rb:53-79`、`lib/kamal/sshkit_with_ext.rb:86-125`、`lib/kamal/sshkit_with_ext.rb:127-142`）。
**可迁移的是这套「补丁纪律」**，不是「去 patch 你的依赖」：先把问题报告给上游，能用配置绕开就别 patch，
必须 patch 时照这个模板做，并接受它在每次升级时的维护成本。

<details markdown="1">
<summary>English · Anti-pattern 2</summary>

`lib/kamal/sshkit_with_ext.rb` is written well — small `prepend`ed modules, why-comments, version gates, tests (e.g. `lib/kamal/sshkit_with_ext.rb:9-33`, `lib/kamal/sshkit_with_ext.rb:53-79`, `lib/kamal/sshkit_with_ext.rb:86-125`, `lib/kamal/sshkit_with_ext.rb:127-142`) — but it is a necessary evil, not a model. Most patches compensate for upstream gaps or behaviour differences: a parallel runner that loses errors after the first failure, DNS failures not retried, no concurrency cap, net-ssh 7 writing forwarding diagnostics to stdout, and no way to carry execution options in argv arrays. Each patch depends on upstream private method signatures (`connect_ssh`, `with_ssh`, `command(args, options)`, `build_command`) and must be revisited on every upgrade. Copy the discipline (one file, a comment each, tests for critical patches), not the instinct to patch dependencies: report upstream first, prefer configuration, and accept the maintenance cost when you must.

</details>

### 3. 把整套 compose 集成测试放进默认 `bin/test`

`bin/test` 只有五行（`bin/test:1-5`），`require "rails/plugin/test"` 会跑所有 `test/**/*_test.rb`，
包括 `test/integration/`。这套集成测试很值（第 3 篇），但它意味着：本地跑单元测试需要有 Docker 守护进程、
CI 需要调存储驱动（`.github/workflows/ci.yml:82-96`）、一次全绿要拉四五个镜像起九台容器。
对 Kamal 这种「价值就是真的部署」的工具，这个交换是划算的；对一般业务仓库，更常见的做法是：
**`bin/test` 默认只跑单元测试，集成测试放到单独的 `bin/test-integration` 或单独的 CI job / workflow_dispatch**，
并用同样的可并行化设计（每工作区独立项目名、临时端口，`test/integration/integration_test.rb:8-11`）。

<details markdown="1">
<summary>English · Anti-pattern 3</summary>

`bin/test` is five lines (`bin/test:1-5`) and `require "rails/plugin/test"` runs every `test/**/*_test.rb`, integration included. The suite is valuable (chapter 3), but it means local test runs need a Docker daemon, CI needs storage-driver tuning (`.github/workflows/ci.yml:82-96`), and a green run pulls several images and starts nine containers. For a tool whose value is "it really deploys", the trade is worth it; for a typical product repo, keep `bin/test` unit-only and move integration to a separate script or CI job / `workflow_dispatch`, reusing the parallel-friendly design (per-worktree project name, ephemeral ports; `test/integration/integration_test.rb:8-11`).

</details>

## 三、一周落地顺序

如果只有一个工程师、一周时间，按这个顺序做收益最高：

| 天 | 动作 | 验证方式 |
| --- | --- | --- |
| 周一 | Actions 全部钉 40 位 SHA；顶层 `permissions: contents: read`；加 actionlint + zizmor | CI 新增 job 能跑；zizmor 无 high |
| 周二 | Dependabot 分组 + `cooldown: default-days: 7`；CI 矩阵里删一次 `Gemfile.lock` | 开一个依赖 PR 看是否合并成一组 |
| 周三 | 找一个已有输出密钥风险的地方（配置导出/日志），加脱敏值对象 + 两条测试 | `inspect` 与 `YAML.dump` 测试通过 |
| 周四 | 挑一个命令/脚本入口，改成返回 argv 数组、执行集中在一处 | 新增测试断言数组内容，不 mock 执行 |
| 周五 | 给配置对象加两条 `ensure_*` 不变量（必填项 + 跨字段冲突） | 错误配置在启动时带路径报错 |

下周再做三件较重的：文档 YAML 当 schema（先从一个配置段开始）、部署锁 + 审计行、
镜像 provenance/SBOM 与 `minimum_version` 门槛。

<details markdown="1">
<summary>English · Section 3</summary>

With one engineer and one week: Monday — pin all Actions to 40-char SHAs, top-level `permissions: contents: read`, add actionlint + zizmor (verify the new job runs and zizmor reports no high findings); Tuesday — group Dependabot with `cooldown: default-days: 7`, delete `Gemfile.lock` once in the CI matrix (open a dependency PR and see it batch); Wednesday — pick one place that can leak secrets (config export/logs), add a redacting value object and two tests (`inspect` and `YAML.dump` pass); Thursday — pick one command/script entry point and return argv arrays with execution in one place (a new test asserts the array, no execution mock); Friday — add two `ensure_*` invariants to the config object (required keys + a cross-field conflict) and verify path-prefixed errors at boot. Next week: docs YAML as schema starting with one config section, deploy lock + audit lines, image provenance/SBOM plus a minimum version gate.

</details>

## 四、结语：把「治理」翻译成可检查的文件

这个专栏里出现的东西，没有一样是抽象原则：每一条都能落成仓库里的一个文件、一段代码或一条 CI 配置，
并且都能在 Kamal 的提交历史里找到它被引入的时间和原因。如果只记一句话：
**好的工程治理让正确的事成为默认路径**——命令是数组所以能脱敏、文档是 schema 所以不会过期、
配置在启动就失败所以部署不会中途炸、发布脚本短到能重放、审计日志写到远端所以事后可问。
剩下的，就是挑一条今天就能做的开始。

<details markdown="1">
<summary>English · Section 4</summary>

Nothing in this column is an abstract principle: each item becomes a file, a piece of code, or a CI line, and each can be traced to when and why it entered Kamal's history. If you remember one sentence: good engineering governance makes the right thing the default path — commands are arrays so redaction is natural, docs are the schema so they cannot rot, configuration fails at boot so deploys do not blow up halfway, the release script is short enough to replay, and audit lines live on the server so you can ask questions after the fact. Pick one and start today.

</details>

## 参考

- 仓库：`basecamp/kamal`，对照 commit [`a60ddb0813e0006b872a36f8dc7a6475f3289c64`](https://github.com/basecamp/kamal/tree/a60ddb0813e0006b872a36f8dc7a6475f3289c64)
- 本专栏前四篇：[从零搭建史](/posts/kamal-from-zero-history/) ·
  [架构约定](/posts/kamal-architecture-and-docs-schema/) ·
  [测试与 CI](/posts/kamal-testing-and-ci/) ·
  [安全与发布治理](/posts/kamal-security-release-and-supply-chain/)
- 专栏首页：[Kamal 工程治理](/learning/kamal/)
- 工作流与点文件路径不进入下面的自动索引表，固定链接：
  [`.github/workflows/ci.yml`](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/.github/workflows/ci.yml)、
  [`.github/workflows/docker-publish.yml`](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/.github/workflows/docker-publish.yml)、
  [`.github/dependabot.yml`](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/.github/dependabot.yml)、
  [`.rubocop.yml`](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/.rubocop.yml)

<!-- source-index:begin -->

## 源码索引

对照版本：[`basecamp/kamal@a60ddb0813e0006b872a36f8dc7a6475f3289c64`](https://github.com/basecamp/kamal/tree/a60ddb0813e0006b872a36f8dc7a6475f3289c64)（v2.13.0 之后 1 个提交，2026-12-18）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `lib/kamal/utils/sensitive.rb` | L4-L19 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/utils/sensitive.rb#L4-L19) |
| `test/test_helper.rb` | L160-L165 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/test_helper.rb#L160-L165) |
| `lib/kamal/commands/base.rb` | L44-L49 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/commands/base.rb#L44-L49) |
| `lib/kamal/configuration.rb` | L55-L92 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/configuration.rb#L55-L92) |
| `lib/kamal/configuration.rb` | L370-L376 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/configuration.rb#L370-L376) |
| `lib/kamal/configuration.rb` | L384-L392 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/configuration.rb#L384-L392) |
| `lib/kamal/configuration/validation.rb` | L8-L10 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/configuration/validation.rb#L8-L10) |
| `lib/kamal/configuration/validator.rb` | L200-L220 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/configuration/validator.rb#L200-L220) |
| `lib/kamal/cli/base.rb` | L110-L129 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/cli/base.rb#L110-L129) |
| `lib/kamal/cli/base.rb` | L156-L190 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/cli/base.rb#L156-L190) |
| `lib/kamal/cli/base.rb` | L286-L304 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/cli/base.rb#L286-L304) |
| `lib/kamal/commands/auditor.rb` | L10-L19 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/commands/auditor.rb#L10-L19) |
| `lib/kamal/utils.rb` | L15-L27 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/utils.rb#L15-L27) |
| `lib/kamal/commands/app/proxy.rb` | L29-L31 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/commands/app/proxy.rb#L29-L31) |
| `lib/kamal/cli/main.rb` | L134-L144 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/cli/main.rb#L134-L144) |
| `lib/kamal/cli/main.rb` | L207-L217 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/cli/main.rb#L207-L217) |
| `lib/kamal/tags.rb` | L11-L31 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/tags.rb#L11-L31) |
| `lib/kamal/cli.rb` | L8-L9 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/cli.rb#L8-L9) |
| `test/cli/cli_test_case.rb` | L4-L10 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/cli/cli_test_case.rb#L4-L10) |
| `lib/kamal/sshkit_with_ext.rb` | L9-L33 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/sshkit_with_ext.rb#L9-L33) |
| `lib/kamal/sshkit_with_ext.rb` | L53-L79 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/sshkit_with_ext.rb#L53-L79) |
| `lib/kamal/sshkit_with_ext.rb` | L86-L125 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/sshkit_with_ext.rb#L86-L125) |
| `lib/kamal/sshkit_with_ext.rb` | L127-L142 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/sshkit_with_ext.rb#L127-L142) |
| `test/integration/integration_test.rb` | L8-L11 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/integration/integration_test.rb#L8-L11) |

<!-- source-index:end -->
