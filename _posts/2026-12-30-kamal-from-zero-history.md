---
title: "Kamal 从零搭建史：2,483 个提交里的取舍顺序"
date: 2026-12-30 09:00:00 +0800
categories: [kamal, history]
tags: [kamal, ruby, engineering, git, deployment, open-source]
description: >-
  把 basecamp/kamal 的 git 历史当教材读：第一天晚上一个竖切片 + 同一天补测试与集中校验，
  第二天为 redaction 把命令改成 argv 数组，第 7 天换 Thor、第 13 天上 CI，三个月内加端到端集成测试；
  改名、39 次 Extract 重构，再到 2024 年补 RuboCop、文档即 schema、拆出 kamal-proxy 和 1.x→2.0 升级路径。
---

> 本栏目第 1 篇 · 对照版本：`basecamp/kamal` commit `a60ddb0813e0006b872a36f8dc7a6475f3289c64`
> （`v2.13.0` 之后 1 个提交，2026-12-18）。历史事实给 commit 链接，当前状态给 `file:line`，
> 文末「源码索引」钉住 permalink。
> 专栏导航：[Kamal 工程治理](/learning/kamal/)。

读完一个项目的 README，你知道它能做什么；读完它的 `git log`，你才知道作者**先做什么、后做什么、
什么被推迟了、什么被反复重构**。Kamal 的历史特别适合拿来做这件事：它从 2023-01-07 的一个晚上长到
现在的 2,483 个提交、92 个 tag、187 位作者，过程几乎全部留在提交里，没有 squash 掉。

这篇按时间线走一遍，只抽每个阶段**可复用的取舍**。数字口径：`git log --oneline | wc -l`（含 merge，
2026-12-18 的 HEAD）；文件数与行数用 `git ls-tree` + `wc -l`，`lib/` 不含 `test/`。

## TL;DR

- **第一个晚上就给了竖切片 + 测试 + 集中校验**：`f7f61f69`（"First"）是 Rails engine + rake 任务 + 三个命令类；
  同一天 21:49 加测试（`e8cb0b17`）、21:56 把校验集中到配置对象（`e852543c`）、21:58 补「未知键拒绝」测试。
- **第二天为「能脱敏」改了命令的数据形态**：`998525c9`（"Switch to cmd array so we can redact"）
  把命令从拼接字符串改成 argv 数组——后面所有安全与测试能力都站在这个决定上。
- **节奏是「先竖切片、再抽边界、最后拆产品」**：前三个月 299 / 209 / 220 提交，先跑通；
  2023 下半年 39 次 `Extract` 提交做重构；2024 年才补 RuboCop、配置校验文档化，并把代理拆成独立仓库。
- **治理是第二年补的，不是第一天就有的**：RuboCop 在 `3ecfb374`（2024-03-05），
  「文档即 schema」在 `4f317b84`（2024-05-28），kamal-proxy 实验版在 `eab717e0`（2024-07-17）。
- **改名不是洁癖，是产品边界**：`c4a203e6`（2023-08-22）把 `mrsk` 改成 `kamal`，227 天，在 v1.0.0 之前一个月。
- **维护线是真实的**：`v1.9.0` 与 `v2.0.0` 同一天（2024-09-26）发布，`v1.9.3` 到 2025-06-25 还在发。

<details markdown="1">
<summary>English</summary>

- **Day one already had a vertical slice, tests, and centralised validation**: `f7f61f69` ("First") is a Rails engine with rake tasks and three command classes; the same evening added tests (`e8cb0b17`, 21:49), moved validation into the configuration object (`e852543c`, 21:56), and added an unknown-key rejection test (`8652567d`, 21:58).
- **Day two changed the data shape of commands so secrets could be redacted**: `998525c9` ("Switch to cmd array so we can redact") turned shell strings into argv arrays — later security and testing work all stands on this.
- **The rhythm was slice first, extract seams second, split the product last**: 299 / 209 / 220 commits in the first three months to get it running; 39 `Extract` commits in late 2023; RuboCop, docs-as-schema validation, and the proxy extraction only arrived in 2024.
- **Governance arrived in year two, not on day one**: RuboCop at `3ecfb374` (2024-03-05), docs-as-schema at `4f317b84` (2024-05-28), experimental kamal-proxy at `eab717e0` (2024-07-17).
- **The rename marked a product boundary**: `c4a203e6` (2023-08-22) renamed `mrsk` to `kamal`, 227 days in and one month before v1.0.0.
- **The maintenance line is real**: `v1.9.0` shipped the same day as `v2.0.0` (2024-09-26), and `v1.9.3` followed on 2025-06-25.

</details>

## 一、第一天晚上：一个竖切片，加上测试和集中校验

第一个提交 `f7f61f69`（2023-01-07 15:32，DHH，message 只有一个词 "First"）
的目录树小到可以一眼看完：`lib/mrsk.rb`、`lib/mrsk/configuration.rb`、`lib/mrsk/engine.rb`、
`lib/mrsk/commands/{app,registry,traefik}.rb`、`lib/tasks/mrsk/*.rake`、`mrsk.gemspec`、`bin/release`。
它已经能按一份配置生成 `docker run` 命令并部署到服务器——先有一条能端到端跑通的路，再谈结构。

当天 21:49 的第一个测试提交 `e8cb0b17`（"Add testing"）给 `v0.0.1` 留下了一个只有两个用例的
`test/configuration_test.rb`：「必填键缺失要报错」和「absolute_image 要拼得对」。
21:56 的 `e852543c`（"Move all config validation to main object"）把散在各处的校验挪进 `Configuration`，
21:58 的 `8652567d`（"Test valid keys protection"）立刻给「未知键必须拒绝」补了测试。

三件事在同一天完成：**先跑通、再把校验收口、再给收口加回归测试**。今天在 `lib/kamal/configuration.rb:81-91`
看到的十一条 `ensure_*` 不变量，就是那晚那条 `Move all config validation to main object` 的直接后裔：

```ruby
# lib/kamal/configuration.rb:81-91
ensure_destination_if_required
ensure_required_keys_present
ensure_valid_kamal_version
ensure_retain_containers_valid
ensure_valid_service_name
ensure_no_traefik_reboot_hooks
ensure_one_host_for_ssl_roles
ensure_unique_hosts_for_ssl_roles
ensure_local_registry_remote_builder_has_ssh_url
ensure_no_conflicting_proxy_runs
ensure_valid_hooks_output!
```

<details markdown="1">
<summary>English · Section 1</summary>

The first commit `f7f61f69` (2023-01-07 15:32, DHH, message "First") is small enough to read at a glance: `lib/mrsk.rb`, `lib/mrsk/configuration.rb`, `lib/mrsk/engine.rb`, three command classes (`app`, `registry`, `traefik`), rake tasks, a gemspec, and `bin/release`. It already turns a config into `docker run` commands — a vertical slice that runs end to end before any structure.

The same evening, `e8cb0b17` ("Add testing", 21:49) shipped `test/configuration_test.rb` with two tests in `v0.0.1`: required-key errors and correct `absolute_image` assembly. `e852543c` (21:56) moved all validation into `Configuration`, and `8652567d` (21:58) added the unknown-key rejection test. Today's eleven `ensure_*` invariants in `lib/kamal/configuration.rb:81-91` are direct descendants of that evening.

</details>

## 二、第二天：为了脱敏，把命令改成 argv 数组

第二天 16:20 的 `998525c9`（"Switch to cmd array so we can redact"）是一个外观很小、后果很大的决定。
在那之前命令是拼出来的 shell 字符串，字符串里混进密钥就没法在输出时区分「哪一段该脱敏」；
改成数组后，每个参数还带着类型与元数据——于是 `Kamal::Utils::Sensitive` 这种对象可以作为一个参数传进命令，
SSHKit 的 redaction 和日志格式化都能认出来（细节见第 4 篇）。

现在的 `lib/kamal/commands/base.rb` 里，所有组合子都围绕数组工作：

```ruby
# lib/kamal/commands/base.rb:44-49
def combine(*commands, by: "&&")
  commands
    .compact
    .collect { |command| Array(command) + [ by ] }.flatten # Join commands
    .tap     { |commands| commands.pop } # Remove trailing combiner
end
```

这也是为什么这个项目后来能用 `SSHKit::Backend::Printer` 在几秒内跑完近 900 个测试：
命令是值，执行是另一层的事。

时间线继续往前走：

| 日期 | commit | 动作 |
| --- | --- | --- |
| 2023-01-07 | `f7f61f69` | 第一个提交：竖切片 |
| 2023-01-07 | `e8cb0b17` / `e852543c` | 加测试 / 校验收口 |
| 2023-01-08 | `998525c9` | 命令改 argv 数组，为 redaction |
| 2023-01-14 | `fed64ef2` | 弃 rake 任务，改成 Thor 独立可执行文件（第 7 天） |
| 2023-01-20 | `fe453ed3` | 第一条 CI 工作流（第 13 天） |
| 2023-04-12 | `bcf8a927` | 第一套真正部署到 VM 的集成测试（第 3 个月） |

<details markdown="1">
<summary>English · Section 2</summary>

`998525c9` ("Switch to cmd array so we can redact", day two, 16:20) is a tiny-looking change with large consequences. Before it, commands were shell strings; once a secret was concatenated into a string there was no way to mark which argument should be redacted. As argv arrays, arguments carry metadata — so `Kamal::Utils::Sensitive` can be passed as one element and SSHKit redaction and log formatters recognise it (see chapter 4). Every combinator in `lib/kamal/commands/base.rb` operates on arrays, and this is also why ~900 tests can run in seconds with `SSHKit::Backend::Printer`: commands are values, execution is a separate layer.

The rest of the ramp-up: day 7 switched from rake tasks to a Thor executable (`fed64ef2`), day 13 added the first CI workflow (`fe453ed3`), and month 3 added an integration test that really deploys to VMs (`bcf8a927`).

</details>

## 三、前三个月：高频提交 + 在 1.0 之前补端到端测试

按提交作者日期统计，2023 年 1–3 月分别有 **299 / 209 / 220** 个提交，之后迅速回落
（4 月 92、6 月 27）。这是典型的「先找形状」：功能面和命令面在头三个月基本定型，
但架构还不是现在这个样子。

值得注意的是集成测试的位置：`bcf8a927`（2023-04-12，"Run a mrsk deploy integration test"）
在 v1.0.0（2023-09-18）之前五个月就出现了。这套测试不是 mock：它用 docker-compose 起
deployer、三台特权 VM、本地 TLS registry 和负载均衡器，真的走 SSH 和 `docker run`
（第 3 篇细讲）。一个部署工具的价值几乎全在「真的能部署」，所以端到端验证被提前到了 1.0 之前，
而不是等稳定了再补。

<details markdown="1">
<summary>English · Section 3</summary>

By author date, Jan–Mar 2023 saw **299 / 209 / 220** commits, dropping sharply after (92 in April, 27 in June) — the shape-finding phase. The important detail is timing: `bcf8a927` (2023-04-12, "Run a mrsk deploy integration test") landed five months before v1.0.0 (2023-09-18). It is not a mock: docker-compose starts a deployer, three privileged VMs, a local TLS registry and a load balancer, and the test deploys over real SSH and Docker. A deployment tool's value is "it actually deploys", so end-to-end verification was pulled forward before 1.0 rather than deferred.

</details>

## 四、一岁之内：改名，以及 39 次 `Extract`

2023-08-22 的 `c4a203e6` 把整个命名空间从 `Mrsk` 改成 `Kamal`——距第一个提交 227 天，距 v1.0.0 还有一个月。
改名之后紧接着是一串边界重构，`git log --grep=Extract` 能数出 **39** 个提交，例如：

- `cfbfb37e`（2023-09-16）"Extract Kamal::Git as gateway for all git usage"：
  把散落各处的 `` `git ...` `` 收进 `lib/kamal/git.rb:1-6` 一个网关模块；
- `873be0b7`（2023-09-16）"Extract Kamal::EnvFile"：环境变量的 Docker env-file 编码独立成
  `lib/kamal/env_file.rb:1-15`；
- `e99e1955`（2024-03-22）"Extract app boot steps"：启动步骤从 CLI 里抽成独立对象。

这类提交的 message 都是同一个句式：「Extract X」，不解释为什么——因为为什么在提交前的讨论里，
而**边界本身**写在代码里。抽出来的对象都有同一个特征：**只做一件事、可以单独测、被多处复用**。
`Kamal::Git` 至今仍然是一组直接调 `` `git ...` `` 的模块函数（`lib/kamal/git.rb:16-22`），
没有过度封装成接口或类层次，这是「抽边界」而不是「抽抽象」的写法。

<details markdown="1">
<summary>English · Section 4</summary>

`c4a203e6` (2023-08-22) renamed the namespace from `Mrsk` to `Kamal`, 227 days after the first commit and one month before v1.0.0. It was followed by a wave of boundary refactors — `git log --grep=Extract` counts **39** commits, e.g. `cfbfb37e` extracted `Kamal::Git` as the single gateway for every git call (`lib/kamal/git.rb:1-6`), `873be0b7` extracted `Kamal::EnvFile` (`lib/kamal/env_file.rb:1-15`), and `e99e1955` extracted the app boot steps out of the CLI. These objects do one thing, are testable in isolation, and are reused. `Kamal::Git` is still just module functions shelling out to git (`lib/kamal/git.rb:16-22`) — boundary extraction, not abstraction theatre.

</details>

## 五、第二年：补上治理，然后把代理拆成产品

2024 年的提交不再堆功能，而是补工程治理。按时间排：

| 日期 | commit | 补的是什么 |
| --- | --- | --- |
| 2024-03-05 | `3ecfb374` | 接入 RuboCop |
| 2024-03-21 | `30e0c443` | 改用 `rubocop-rails-omakase`（`.rubocop.yml` 只有两行） |
| 2024-05-28 | `4f317b84` | Configuration validation：文档 YAML 变成校验 schema |
| 2024-07-17 | `eab717e0` | kamal-proxy 实验模式 |
| 2024-09-16 | `1f721739` | kamal-proxy 0.1.0 + `minimum_version` 门槛 |
| 2024-09-17 | `7f15fd14` | `kamal upgrade`：1.x → 2.0 的迁移命令 |
| 2024-09-18 | `a6b983de` | 2.0.0.beta1 |
| 2024-09-26 | `8c32e6af` / `9db14037` | 2.0.0 与 1.9.0 同日发布 |

两个细节能看出治理的取舍：

1. **先把新东西做成「实验模式」，再给最低版本门槛**。`eab717e0` 之后两个月，
   `1f721739` 才把代理版本钉到 0.1.0 并在配置校验里加最低版本检查
   （今天在 `lib/kamal/configuration.rb:370-376` 的 `ensure_valid_kamal_version`）。
   迁移不是让用户自己踩，而是专门写了 `kamal upgrade`（`lib/kamal/cli/main.rb:200-229`），
   甚至带 `--rolling` 逐台升级。
2. **旧线不弃养**。`v1.9.0` 与 `v2.0.0` 同一天发布，之后 `v1.9.3` 到 2025-06-25 才收尾；
   `origin/1-9-stable`、`origin/1-8-stable` 分支仍在。对一个部署工具来说，用户手里的生产集群不可能一夜升级。

而「部署」本身在 `lib/kamal/cli/main.rb:34-49` 被固定成锁内的五步（hook → proxy → 旧容器 → 新容器 → prune），
锁的边界在 `lib/kamal/cli/base.rb:110-129` 的 `with_lock` 里：异常也会释放锁、已持锁则不重复获取。
这些是 2023-08 到 2024-09 一年多里一点点收出来的，不是第一天就设计好的。

<details markdown="1">
<summary>English · Section 5</summary>

2024 was about governance rather than features: RuboCop (`3ecfb374`, then `rubocop-rails-omakase` at `30e0c443`), docs-as-schema configuration validation (`4f317b84`), experimental kamal-proxy (`eab717e0`), proxy 0.1.0 plus a `minimum_version` gate (`1f721739`), the `kamal upgrade` migration command with `--rolling` (`7f15fd14`), 2.0.0.beta1, and 2.0.0 shipping on the same day as 1.9.0 (2024-09-26).

Two trade-offs stand out: ship the new data plane behind an experimental flag and add a version floor before making it mandatory (`lib/kamal/configuration.rb:370-376`), and provide an explicit migration command (`lib/kamal/cli/main.rb:200-229`) instead of letting users discover breakage. The 1.x line was not abandoned — `v1.9.3` shipped on 2025-06-25 and `1-9-stable` still exists. Meanwhile the deploy sequence and its lock boundary crystallised into `lib/kamal/cli/main.rb:34-49` and `lib/kamal/cli/base.rb:110-129` over more than a year, not on day one.

</details>

## 六、把今天的体积也算一遍

同一个 HEAD（2026-12-18）上的几个数字：

| 指标 | 数值 | 怎么算 |
| --- | --- | --- |
| 提交数（含 merge） | 2,483 | `git log --oneline \| wc -l` |
| merge 提交 | 705 | `git log --oneline --merges \| wc -l` |
| 作者 | 187 | `git log --format='%an' \| sort -u \| wc -l` |
| tag | 92 | `git tag \| wc -l` |
| `lib/` | 136 个文件 / 8,657 行 Ruby | `find lib -name '*.rb' \| xargs wc -l` |
| `test/` | 182 个文件 / 12,030 行 Ruby | 同上，含集成测试 |
| 测试定义 | 885 个 `test "..."` | `grep -rn '^\s*test "' test` |
| RuboCop 抑制注释 | 0 条 | `grep -rn 'rubocop:disable' lib test` |

几个能从数字直接读出来的结论：

- **测试代码比库代码大**：12,030 对 8,657。这是有意为之（第 3 篇讲它换来了什么）。
- **v1.0.0 时测试文件是 80 个，现在是 182 个**：功能没翻倍，测试投入翻了倍。
- **约 45% 的 `lib/` 提交同时改了 `test/`**（1,316 个里有 589 个；最近 400 个里有 202 个）：
  功能与测试大多在同一个提交里，但并非严格 TDD，允许「先实现、下一个提交补测」。
- **`bin/release` 一直是一个 14 行的 bash 脚本**：发布这件事没有长出框架。
- **版本号只有一个来源**：`lib/kamal/version.rb:1-3` 的 `VERSION` 常量，`kamal.gemspec:1-12`
  用 `require_relative` 读它，发布脚本只是重写这一个文件再 `git tag`。

<details markdown="1">
<summary>English · Section 6</summary>

At the same HEAD: 2,483 commits (705 merges), 187 authors, 92 tags, 136 Ruby files / 8,657 lines under `lib/`, 182 files / 12,030 lines under `test/` including integration tests, 885 `test "..."` definitions, and zero `rubocop:disable` comments.

What the numbers say: tests are larger than the library on purpose; test files grew from 80 at v1.0.0 to 182 today while features did not double; about 45% of `lib/` commits also touch `test/` (589 of 1,316 all-time, 202 of the last 400), so tests usually land with the feature but not always in strict TDD order; release tooling stayed a 14-line bash script without growing a framework; and the version lives in exactly one place (`lib/kamal/version.rb:1-3`), read by `kamal.gemspec:1-12` and rewritten by the release script before tagging.

</details>

## 七、给读者的三条迁移结论

1. **先做能端到端跑的竖切片，但同一天就要给它配一条最便宜的回归测试。**
   第一个提交的结构可以粗糙，`test/configuration_test.rb` 那种「两个用例」也可以，
   但它逼你立刻决定「校验收口在哪个对象」。
2. **数据形态的选择要服务于安全与测试，而不是先写顺手。**
   「命令是 argv 数组」在第二天看起来只是风格，后面成了 redaction、打印式测试和 dry-run 的地基。
3. **治理补课有顺序：先边界（Extract）、再工具（RuboCop）、再契约（文档即 schema）、最后拆产品。**
   在需求还没定型时上全套治理，只会得到没人遵守的配置；定型之后再补，每一项都有人受益。

<details markdown="1">
<summary>English · Section 7</summary>

Three transferable conclusions: (1) ship a rough end-to-end slice first, but give it the cheapest regression test the same day — it forces you to decide where validation lives; (2) choose data shapes for security and testability, not convenience — commands as argv arrays looked like style on day two and became the foundation for redaction, printer-based tests, and dry runs; (3) governance has an order: extract boundaries, then add tooling, then codify contracts (docs-as-schema), then split products. Tooling imposed before requirements settle produces configs nobody follows; added after, every piece has a beneficiary.

</details>

## 参考

- 仓库：`basecamp/kamal`，对照 commit [`a60ddb0813e0006b872a36f8dc7a6475f3289c64`](https://github.com/basecamp/kamal/tree/a60ddb0813e0006b872a36f8dc7a6475f3289c64)
- 关键提交（链接指向 github.com/basecamp/kamal/commit/…）：
  [`f7f61f69`](https://github.com/basecamp/kamal/commit/f7f61f69) ·
  [`e852543c`](https://github.com/basecamp/kamal/commit/e852543c) ·
  [`998525c9`](https://github.com/basecamp/kamal/commit/998525c9) ·
  [`fed64ef2`](https://github.com/basecamp/kamal/commit/fed64ef2) ·
  [`fe453ed3`](https://github.com/basecamp/kamal/commit/fe453ed3) ·
  [`bcf8a927`](https://github.com/basecamp/kamal/commit/bcf8a927) ·
  [`c4a203e6`](https://github.com/basecamp/kamal/commit/c4a203e6) ·
  [`4f317b84`](https://github.com/basecamp/kamal/commit/4f317b84) ·
  [`eab717e0`](https://github.com/basecamp/kamal/commit/eab717e0) ·
  [`7f15fd14`](https://github.com/basecamp/kamal/commit/7f15fd14)
- 站内相关：[Kamal 2.12：`kamal deploy` 到底做了什么](/posts/kamal-2-12-deploy-internals/)、
  [Git 原理与实战](/learning/git/)
- 下一篇：[Kamal 的架构约定：命令对象、配置树与文档即 schema](/posts/kamal-architecture-and-docs-schema/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`basecamp/kamal@a60ddb0813e0006b872a36f8dc7a6475f3289c64`](https://github.com/basecamp/kamal/tree/a60ddb0813e0006b872a36f8dc7a6475f3289c64)（v2.13.0 之后 1 个提交，2026-12-18）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `lib/kamal/configuration.rb` | L81-L91 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/configuration.rb#L81-L91) |
| `lib/kamal/configuration.rb` | L370-L376 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/configuration.rb#L370-L376) |
| `lib/kamal/git.rb` | L1-L6 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/git.rb#L1-L6) |
| `lib/kamal/git.rb` | L16-L22 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/git.rb#L16-L22) |
| `lib/kamal/env_file.rb` | L1-L15 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/env_file.rb#L1-L15) |
| `lib/kamal/cli/main.rb` | L34-L49 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/cli/main.rb#L34-L49) |
| `lib/kamal/cli/main.rb` | L200-L229 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/cli/main.rb#L200-L229) |
| `lib/kamal/cli/base.rb` | L110-L129 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/cli/base.rb#L110-L129) |
| `lib/kamal/version.rb` | L1-L3 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/version.rb#L1-L3) |
| `kamal.gemspec` | L1-L12 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/kamal.gemspec#L1-L12) |

<!-- source-index:end -->
