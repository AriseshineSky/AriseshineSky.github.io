---
title: "Kamal 的架构约定：命令对象、配置树与文档即 schema"
date: 2026-12-30 10:00:00 +0800
categories: [kamal, architecture]
tags: [kamal, ruby, architecture, design-pattern, yaml, validation, zeitwerk]
description: >-
  拆 Kamal 的四条架构约定：Kamal::Commands::* 只产出 argv 数组，执行全交给 CLI；
  Configuration 构造期跑十一条 ensure_* 不变量；docs/*.yml 同时是校验 schema、人类文档和 kamal docs 的输出；
  SSHKit 的补丁全是带版本门槛的小模块。最后给一张「哪条能直接抄」的对照表。
---

> 本栏目第 2 篇 · 对照版本：`basecamp/kamal` commit `a60ddb0813e0006b872a36f8dc7a6475f3289c64`
> （`v2.13.0` 之后 1 个提交）。
> 专栏导航：[Kamal 工程治理](/learning/kamal/) · 上一篇：
> [从零搭建史](/posts/kamal-from-zero-history/)。

上一篇讲的是节奏，这篇讲形状。Kamal 的 `lib/` 有 136 个文件、8,657 行 Ruby，
但真正需要记住的约定只有四条：**命令是值**、**配置在构造期收口**、**文档就是 schema**、
**对第三方的修改要小且有版本门槛**。其余代码都是这四条的展开。

## TL;DR

- **命令对象不执行任何东西**：`Kamal::Commands::*` 返回 argv 数组，用 `combine/chain/pipe/any` 组合
  （`lib/kamal/commands/base.rb:44-81`）；真正执行的是 `SSHKit::DSL` 的 `execute`，在 CLI 层调用。
  这让 885 个测试都能用打印式后端在秒级跑完。
- **配置在构造期就失败**：`Kamal::Configuration#initialize` 先跑 `validate!`，再实例化所有子配置，
  再跑十一条 `ensure_*`（`lib/kamal/configuration.rb:55-92`），包括最低 Kamal 版本
  （`lib/kamal/configuration.rb:370-376`）和「旧 Traefik hook 需要改名」这种迁移检查（`:384-392`）。
- **文档 YAML 同时是三样东西**：校验用的「示例结构」、人类可读的配置文档、`kamal docs` 的输出
  （`lib/kamal/configuration/validation.rb:8-26`、`lib/kamal/cli/main.rb:134-144`）。
  校验会**拒绝未知键**并带路径前缀（`lib/kamal/configuration/validator.rb:200-220`）。
- **对 SSHKit / Net::SSH 的修改全部是小模块 + `prepend`**，每个都有注释说明原因，其中一个还带版本判断
  （net-ssh 7 才打补丁）。补丁集中在 `lib/kamal/sshkit_with_ext.rb` 一个文件里。
- **入口只有两层**：`bin/kamal`（12 行逻辑）负责把异常打印成人能读的 `ERROR (Class): message`，
  `lib/kamal/cli/*` 负责编排；`Zeitwerk` 自动装载，CLI 命名空间显式 eager load。

<details markdown="1">
<summary>English</summary>

- **Command objects execute nothing**: `Kamal::Commands::*` return argv arrays composed with `combine/chain/pipe/any` (`lib/kamal/commands/base.rb:44-81`). Execution is SSHKit's `execute`, called from the CLI layer. That is why 885 tests run in seconds against a printing backend.
- **Configuration fails at construction time**: `Kamal::Configuration#initialize` runs `validate!`, instantiates every sub-config, then runs eleven `ensure_*` invariants (`lib/kamal/configuration.rb:55-92`), including a minimum Kamal version check (`lib/kamal/configuration.rb:370-376`) and a migration check that tells you to rename old Traefik hooks (`:384-392`).
- **The docs YAML is three things at once**: the example structure used for validation, the human documentation, and the output of `kamal docs` (`lib/kamal/configuration/validation.rb:8-26`, `lib/kamal/cli/main.rb:134-144`). Validation **rejects unknown keys** with a path-prefixed error (`lib/kamal/configuration/validator.rb:200-220`).
- **Every SSHKit / Net::SSH patch is a small `prepend`ed module** with a comment explaining why, and one is version-gated (net-ssh 7 only). All patches live in one file, `lib/kamal/sshkit_with_ext.rb`.
- **Two entry layers**: `bin/kamal` (a dozen lines) turns exceptions into `ERROR (Class): message`; `lib/kamal/cli/*` orchestrates. Zeitwerk autoloads; the CLI namespace is explicitly eager-loaded.

</details>

## 一、入口：一个错误类、一次自动装载、一个全局对象

`lib/kamal.rb` 全文 15 行，做四件事：定义 `Kamal::ConfigurationError`（`lib/kamal.rb:1-3`）、
require 基础库、启动 Zeitwerk、把 `Kamal::Cli` 命名空间 eager load：

```ruby
# lib/kamal.rb:12-15
loader = Zeitwerk::Loader.for_gem
loader.ignore(File.join(__dir__, "kamal", "sshkit_with_ext.rb"))
loader.setup
loader.eager_load_namespace(Kamal::Cli) # We need all commands loaded.
```

`sshkit_with_ext.rb` 被排除在自动装载之外，因为它是**加载时就会执行副作用**的补丁文件，
由 `lib/kamal/cli/base.rb:1-2` 显式 require——顺序确定，问题就不会变成「为什么某个测试里补丁没生效」。
`Kamal::Cli` 要 eager load，是因为 Thor 要靠类定义才知道有哪些子命令。

真正的进程入口 `bin/kamal` 只做一件事：把任何异常翻译成一行红字并 `exit 1`，
且先设 `Thread.report_on_exception = false` 防止线程里的异常被打印两次（`bin/kamal:3-4`），
堆栈只在 `VERBOSE` 下打（`bin/kamal:12`，由 `-v` 设置）。

`lib/kamal/cli.rb` 定义四个 CLI 层错误类（`BootError`、`HookError`、`LockError`、`DependencyError`），
然后建了一个全局常量：

```ruby
# lib/kamal/cli.rb:8-9
# SSHKit uses instance eval, so we need a global const for ergonomics
KAMAL = Kamal::Commander.new
```

这个全局对象是全项目最务实也最脆的一处设计，第 5 篇会把它当反例讲；这里先记住它的好处：
命令行子命令之间共享一份「当前主机/角色/配置/是否持锁」的状态，不需要层层传参。

<details markdown="1">
<summary>English · Section 1</summary>

`lib/kamal.rb` is 15 lines: define `Kamal::ConfigurationError`, require the basics, set up Zeitwerk, and eager-load the CLI namespace (`lib/kamal.rb:1-15`). `sshkit_with_ext.rb` is excluded from autoloading because it is a side-effecting patch file loaded explicitly from `lib/kamal/cli/base.rb:1-2`, so load order is deterministic instead of becoming a "why didn't the patch apply in this test" mystery. The CLI namespace is eager-loaded so Thor can see every subcommand class.

`bin/kamal` only turns exceptions into a red `ERROR (Class): message` line and `exit 1`, after setting `Thread.report_on_exception = false` to avoid double-reporting (`bin/kamal:3-4`) and printing backtraces only under `VERBOSE`. `lib/kamal/cli.rb` defines four CLI-layer error classes and one global `KAMAL = Kamal::Commander.new` because "SSHKit uses instance eval" (`lib/kamal/cli.rb:8-9`) — pragmatic, and the least maintainable spot in the repo (see chapter 5).

</details>

## 二、命令对象：只产出 argv 数组

`Kamal::Commands::Base` 里没有任何 `execute`。它提供两类东西：构造命令片段的小函数，和把片段拼起来的组合子。
组合子只有七个，全是私有的：

```ruby
# lib/kamal/commands/base.rb:44-57（节选）
def combine(*commands, by: "&&")
  commands
    .compact
    .collect { |command| Array(command) + [ by ] }.flatten # Join commands
    .tap     { |commands| commands.pop } # Remove trailing combiner
end

def chain(*commands)
  combine *commands, by: ";"
end

def pipe(*commands)
  combine *commands, by: "|"
end
```

另有 `append`（`>>`）、`write`（`>`）、`any`（`||`）和 `shell`（`sh -c`，`lib/kamal/commands/base.rb:79-81`）。
以 proxy 子命令为例，`deploy(target:)` 返回的就是 `[:docker, :exec, <proxy container>, "kamal-proxy", :deploy, ...]`
这样的数组（`lib/kamal/commands/app/proxy.rb:29-31`），调用方写成 `execute *app.deploy(target: endpoint)`。

好处是可验证的：

- **测试断言的是命令内容**，不是「mock 了哪个方法」——第 3 篇的打印式后端直接打印这些数组；
- **脱敏发生在构造阶段**：敏感参数可以是 `Kamal::Utils::Sensitive` 对象（第 4 篇）；
- **命令可以组合**：`combine` 把「建目录 `&&` 写审计日志」拼成一条，而不用知道怎么执行；
- **唯一直接拼 shell 字符串**的地方是 `run_over_ssh`（`lib/kamal/commands/base.rb:13-15`）与 `shell`（`lib/kamal/commands/base.rb:79-81`），
  两处都对单引号做了显式转义，因为要交给本机 shell 或 `ssh -t`。

<details markdown="1">
<summary>English · Section 2</summary>

`Kamal::Commands::Base` never calls `execute`. It offers small constructors and seven private combinators (`combine`, `chain`, `pipe`, `append`, `write`, `any`, `substitute`; `lib/kamal/commands/base.rb:44-81`). A proxy subcommand returns an argv array such as `[:docker, :exec, <proxy container>, "kamal-proxy", :deploy, ...]` (`lib/kamal/commands/app/proxy.rb:29-31`) and the caller runs `execute *app.deploy(...)`.

The benefits are testable: tests assert command contents instead of mocked call chains (chapter 3's printer backend prints those arrays), redaction happens at construction (chapter 4), and commands compose with `combine` without knowing how they run. The only places joining raw shell strings are `run_over_ssh` (`lib/kamal/commands/base.rb:13-15`) and `shell` (`lib/kamal/commands/base.rb:79-81`), both escaping single quotes explicitly because they hand text to a shell or `ssh -t`.

</details>

## 三、配置树：一个入口，构造期收口

`Kamal::Configuration` 是一个门面 + 一个构造期校验器。构造函数的顺序很固定：

```ruby
# lib/kamal/configuration.rb:55-92（节选）
def initialize(raw_config, destination: nil, version: nil, validate: true)
  @raw_config = ActiveSupport::InheritableOptions.new(raw_config)
  ...
  validate! raw_config, example: validation_yml.symbolize_keys, context: "", with: Kamal::Configuration::Validator::Configuration
  @secrets = Kamal::Secrets.new(destination: destination, secrets_path: secrets_path)
  # Eager load config to validate it, these are first as they have dependencies later on
  @servers = Servers.new(config: self)
  @registry = Registry.new(config: @raw_config, secrets: secrets)
  ...
  ensure_destination_if_required
  ensure_required_keys_present
  ...
end
```

三个设计点：

1. **先类型校验、再构造子对象、最后做跨字段不变量**。子对象自己也校验自己的段
   （`Registry`、`Proxy`、`Builder` 等各有一个 `Validator` 子类），根对象只负责它们之间的约束。
2. **跨字段约束以 `ensure_*` 命名，一眼能看出是「不变量」而不是「业务逻辑」**。
   例如 `ensure_no_conflicting_proxy_runs` 检查同一 host 上多个 role 的 proxy run 配置是否一致
   （`lib/kamal/configuration.rb:419-426`）。
3. **把「迁移期错误」也写成校验**：如果发现旧的 `pre-traefik-reboot` hook 文件，直接抛错告诉你改成
   `pre-proxy-reboot`（`lib/kamal/configuration.rb:384-392`）。这不是运行时逻辑，是升级指南的代码化。

另外两个常用的默认值直接写在方法里而不是配置文件里：`retain_containers` 默认 5（`lib/kamal/configuration.rb:217-219`），
`readiness_delay` 默认 7 秒（`lib/kamal/configuration.rb:233-235`）。默认值只有一个去处，`kamal config` 输出的是解析后的值。

<details markdown="1">
<summary>English · Section 3</summary>

`Kamal::Configuration` is a façade plus a construction-time validator. `initialize` runs the type/schema `validate!`, instantiates all sub-configs (each with its own validator subclass), then runs cross-field invariants named `ensure_*` (`lib/kamal/configuration.rb:55-92`), e.g. `ensure_no_conflicting_proxy_runs` (`:419-426`). Migration-period mistakes are invariants too: finding an old `pre-traefik-reboot` hook raises and tells you to rename it (`:384-392`). Defaults live in one place as methods (`retain_containers` 5 at `lib/kamal/configuration.rb:217-219`, `readiness_delay` 7s at `lib/kamal/configuration.rb:233-235`), so `kamal config` prints resolved values.

</details>

## 四、文档即 schema：`docs/*.yml` 的三重身份

`lib/kamal/configuration/docs/` 下有 14 个 YAML 文件、共 1,216 行。它们不是「示例配置」，而是**带注释的示例结构**：
`Validation` 把这个 YAML 解析出来当 schema 用：

```ruby
# lib/kamal/configuration/validation.rb:8-26
def validation_doc
  @validation_doc ||= File.read(File.join(File.dirname(__FILE__), "docs", "#{validation_config_key}.yml"))
end

def validate!(config, example: nil, context: nil, with: Kamal::Configuration::Validator)
  context ||= self.class.validation_config_key
  example ||= validation_yml[self.class.validation_config_key]
  with.new(config, example: example, context: context).validate!
end
```

以 `proxy.yml` 为例，文件本身就是一份合法的 `proxy:` 配置，注释写在每个键上面
（`lib/kamal/configuration/docs/proxy.yml:13-34`）；`Validator` 递归拿用户的配置去对照这个示例：

- 类型不对报错（`validate_type!`）；
- **示例里没有的键直接报未知键**（`check_unknown_keys!`，`lib/kamal/configuration/validator.rb:216-220`）；
- 错误信息带上下文路径：`with_context` 把 `proxy/ssl/...` 逐层拼起来（`:200-206`）；
- 允许扩展的地方只有显式覆写 `allow_extensions?` 的校验器（根配置允许 `x-` 前缀，
  `lib/kamal/configuration/validator/configuration.rb:1-6`）。

示例之外还有每个段的语义校验：`Validator::Proxy` 会检查「开 SSL 必须有 host」「`host` 与 `hosts` 不能同时写」
「只给 pem 不给 key 报错」（`lib/kamal/configuration/validator/proxy.rb:6-34`）；
`Validator::Registry` 把 `username`/`password` 特判成「字符串或单元素数组（用于 secret 查找）」
（`lib/kamal/configuration/validator/registry.rb:1-26`）。

三重身份带来的直接收益：

1. **文档不会过期**：改 schema 必须改 `docs/*.yml`，因为校验就靠它；
2. **`kamal docs [section]` 直接打印这份 YAML**（`lib/kamal/cli/main.rb:134-144`）；
3. **官网文档是生成的**：仓库里的 `bin/docs` 读取同一批 YAML，渲染成 Markdown 写进
   `basecamp/kamal-site`，文件头写明 "generated from the Kamal source, do not edit directly"。

<details markdown="1">
<summary>English · Section 4</summary>

`lib/kamal/configuration/docs/` holds 14 YAML files, 1,216 lines, which are **commented example structures** rather than sample configs. `Validation` loads them as the schema (`lib/kamal/configuration/validation.rb:8-26`): the file is itself a valid `proxy:` config with comments above each key (`lib/kamal/configuration/docs/proxy.yml:13-34`), and `Validator` walks the user's config against it. Wrong types fail, **unknown keys fail** (`lib/kamal/configuration/validator.rb:216-220`), errors carry a `proxy/ssl/...` path via `with_context` (`:200-206`), and `x-` extensions are only allowed where a validator overrides `allow_extensions?` (`lib/kamal/configuration/validator/configuration.rb:1-6`). Section validators add semantic rules, e.g. SSL requires a host and `host`/`hosts` are mutually exclusive (`lib/kamal/configuration/validator/proxy.rb:6-34`); registry credentials may be a string or a one-element array for secret lookup (`lib/kamal/configuration/validator/registry.rb:1-26`).

The payoff: documentation cannot drift because validation depends on it; `kamal docs [section]` prints the same YAML (`lib/kamal/cli/main.rb:134-144`); and the website docs are generated from it by `bin/docs` into `basecamp/kamal-site`, with a "generated, do not edit directly" header.

</details>

## 五、运行时装配：懒加载、可重置、可观测

`Kamal::Commander` 是「一次调用期间的全部运行时状态」。它的关键在**懒加载配置**：

```ruby
# lib/kamal/commander.rb:31-44
def config
  @config ||= Kamal::Configuration.create_from(**@config_kwargs.to_h).tap do |config|
    @config_kwargs = nil
    configure_sshkit_with(config)
  end
end

def configure(**kwargs)
  @config, @config_kwargs = nil, kwargs
end

def configured?
  @config || @config_kwargs
end
```

CLI 初始化时只调用 `configure(...)` 存下参数（`lib/kamal/cli/base.rb:35-45`），真正读配置时再创建，
并在同一时刻把 SSHKit 的并发、DNS 重试、ssh options 配好。`reset` 把全部状态清回默认
（`lib/kamal/commander.rb:16-29`），测试里直接替换常量就能得到一份干净的 commander
（`test/cli/cli_test_case.rb:8-9`）。

可观测性在 `modify` 里收口：所有会改服务器状态的命令都包在 `modify(command:, subcommand:)` 里，
它用 `ActiveSupport::Notifications.instrument("modify.kamal", ...)` 发布事件，
`Output::Formatter` 通过线程局部变量把 host/iostream/severity 附在每条日志上
（`lib/kamal/commander.rb:153-167`、`lib/kamal/output/formatter.rb:1-36`）。文件日志与 OTel 日志
都只是订阅这个事件的 logger，不需要在业务代码里到处写埋点。

还有一个值得单拎的并发工具：`Kamal::Cli::Healthcheck::Barrier`，用 `Concurrent::IVar` 实现
「等第一个主角色容器健康后才放行其他角色」（`lib/kamal/cli/healthcheck/barrier.rb:1-33`）。
`IVar` 的 `set` 只能成功一次，重复设置会抛 `MultipleAssignmentError`，正好用来防止两个并发分支互相覆盖。

<details markdown="1">
<summary>English · Section 5</summary>

`Kamal::Commander` holds all runtime state for one invocation. It configures lazily: the CLI just stores kwargs (`lib/kamal/cli/base.rb:35-45`) and the first `config` call builds `Kamal::Configuration` and configures SSHKit in the same step (`lib/kamal/commander.rb:31-44`); `reset` clears everything (`:16-29`) and tests simply replace the `KAMAL` constant (`test/cli/cli_test_case.rb:8-9`).

Observability funnels through `modify(command:, subcommand:)`, which instruments `"modify.kamal"` with `ActiveSupport::Notifications` (`lib/kamal/commander.rb:153-167`); `Output::Formatter` attaches host/iostream/severity via thread-locals to every log line (`lib/kamal/output/formatter.rb:1-36`). File and OTel loggers just subscribe. For concurrency, `Healthcheck::Barrier` wraps a `Concurrent::IVar` so the first healthy primary-role container opens the gate and duplicate sets raise `MultipleAssignmentError` (`lib/kamal/cli/healthcheck/barrier.rb:1-33`).

</details>

## 六、在别人的边界上打补丁：集中、小、可解释

`lib/kamal/sshkit_with_ext.rb` 近 300 行，全部是对 SSHKit / Net::SSH 的扩展，按手法分三类：

1. **直接加方法**：`capture_with_info`、`capture_with_debug`、`registry_login`（`lib/kamal/sshkit_with_ext.rb:9-33`）；
2. **`prepend` 模块改行为**：`CommandEnvMerge` 让命令数组里混入的 Hash 被当成执行选项
   （`lib/kamal/sshkit_with_ext.rb:53-79`）；`DnsRetriable` 给 `connect_ssh` 加指数退避 + 抖动，且会顺着 `error.cause` 判断
   （`lib/kamal/sshkit_with_ext.rb:86-125`）；`LimitConcurrentStarts` 用 `Concurrent::Semaphore` 限制并发连接数（`lib/kamal/sshkit_with_ext.rb:127-142`）；
3. **带版本条件的历史补丁**：net-ssh 7 才会在 stdout 打印转发诊断，所以只有 `MAJOR < 8` 才 `prepend`
   `NetSshForwardingNoPuts`，并注释了上游 PR 号。

每条补丁都满足三个条件：**一处在文件里、一个注释说明为什么、一个可以单独测的行为**。
`DnsRetriable` 甚至有专门的 `test/sshkit_dns_retry_test.rb`，`LimitConcurrentStarts` 的注释写着
「在这里创建是为了避免多线程懒创建」——这类注释就是给未来读代码的人省一次事故。

<details markdown="1">
<summary>English · Section 6</summary>

`lib/kamal/sshkit_with_ext.rb` is nearly 300 lines of extensions to SSHKit / Net::SSH in three styles: plain helper methods (`capture_with_info`, `capture_with_debug`, `registry_login`; `:9-33`), `prepend`ed modules that change behaviour (`CommandEnvMerge` merges option hashes carried in argv arrays, `lib/kamal/sshkit_with_ext.rb:53-79`; `DnsRetriable` adds jittered exponential backoff and inspects `error.cause`, `lib/kamal/sshkit_with_ext.rb:86-125`; `LimitConcurrentStarts` uses a `Concurrent::Semaphore`, `lib/kamal/sshkit_with_ext.rb:127-142`), and version-gated historical patches (net-ssh 7 prints forwarding diagnostics to stdout, so `NetSshForwardingNoPuts` is prepended only when `MAJOR < 8`, with the upstream PR referenced).

Each patch lives in one file, carries a why-comment, and has a behaviour that can be tested on its own (`test/sshkit_dns_retry_test.rb` exists; the semaphore comment explains it is created inside `configure` to avoid a multi-threaded lazy-init race).

</details>

## 七、四条约定各自的代价

| 约定 | 换来了什么 | 代价 |
| --- | --- | --- |
| 命令对象只产出 argv | 可打印式测试、可脱敏、可组合 | 组合子只有七个，复杂 shell 逻辑要绕回拼字符串 |
| 构造期校验 + 文档 YAML 当 schema | 配置错误在启动时暴露、文档不漂移 | YAML 注释同时承担 schema 与文档，注释写法受格式约束 |
| 全局 `KAMAL` + 懒加载 | CLI 零传参、测试可重置 | 依赖 Thor 内部状态、并发安全靠约定 |
| 集中式 monkey-patch | 升级依赖时只有一处要看 | 上游改内部接口时得跟着改补丁 |

<details markdown="1">
<summary>English · Section 7</summary>

| Convention | What it buys | What it costs |
| --- | --- | --- |
| Command objects return argv | Printer-based tests, redaction, composition | Only seven combinators; complex shell needs string fallbacks |
| Constructor validation + docs-as-schema | Config errors surface at boot; docs cannot drift | YAML comments serve as schema and docs, so their format is constrained |
| Global `KAMAL` + lazy config | Zero-argument CLI plumbing; resettable in tests | Relies on Thor internals; thread safety by convention |
| Centralised monkey patches | One place to review on dependency upgrades | Every upstream internal change must be mirrored |

</details>

## 参考

- 仓库：`basecamp/kamal`，对照 commit [`a60ddb0813e0006b872a36f8dc7a6475f3289c64`](https://github.com/basecamp/kamal/tree/a60ddb0813e0006b872a36f8dc7a6475f3289c64)
- 上一篇：[Kamal 从零搭建史](/posts/kamal-from-zero-history/)
- 下一篇：[Kamal 的测试与 CI](/posts/kamal-testing-and-ci/)
- 站内相关：[Kamal 2.12：`kamal deploy` 到底做了什么](/posts/kamal-2-12-deploy-internals/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`basecamp/kamal@a60ddb0813e0006b872a36f8dc7a6475f3289c64`](https://github.com/basecamp/kamal/tree/a60ddb0813e0006b872a36f8dc7a6475f3289c64)（v2.13.0 之后 1 个提交，2026-12-18）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `lib/kamal/commands/base.rb` | L13-L15 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/commands/base.rb#L13-L15) |
| `lib/kamal/commands/base.rb` | L44-L81 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/commands/base.rb#L44-L81) |
| `lib/kamal/commands/base.rb` | L79-L81 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/commands/base.rb#L79-L81) |
| `lib/kamal/configuration.rb` | L55-L92 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/configuration.rb#L55-L92) |
| `lib/kamal/configuration.rb` | L217-L219 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/configuration.rb#L217-L219) |
| `lib/kamal/configuration.rb` | L233-L235 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/configuration.rb#L233-L235) |
| `lib/kamal/configuration.rb` | L370-L376 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/configuration.rb#L370-L376) |
| `lib/kamal/configuration.rb` | L384-L392 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/configuration.rb#L384-L392) |
| `lib/kamal/configuration.rb` | L419-L426 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/configuration.rb#L419-L426) |
| `lib/kamal/configuration/validation.rb` | L8-L26 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/configuration/validation.rb#L8-L26) |
| `lib/kamal/cli/main.rb` | L134-L144 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/cli/main.rb#L134-L144) |
| `lib/kamal/configuration/validator.rb` | L200-L220 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/configuration/validator.rb#L200-L220) |
| `lib/kamal/configuration/validator.rb` | L216-L220 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/configuration/validator.rb#L216-L220) |
| `lib/kamal.rb` | L1-L3 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal.rb#L1-L3) |
| `lib/kamal.rb` | L1-L15 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal.rb#L1-L15) |
| `lib/kamal/cli/base.rb` | L1-L2 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/cli/base.rb#L1-L2) |
| `lib/kamal/cli/base.rb` | L35-L45 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/cli/base.rb#L35-L45) |
| `lib/kamal/cli.rb` | L8-L9 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/cli.rb#L8-L9) |
| `lib/kamal/commands/app/proxy.rb` | L29-L31 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/commands/app/proxy.rb#L29-L31) |
| `lib/kamal/configuration/docs/proxy.yml` | L13-L34 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/configuration/docs/proxy.yml#L13-L34) |
| `lib/kamal/configuration/validator/configuration.rb` | L1-L6 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/configuration/validator/configuration.rb#L1-L6) |
| `lib/kamal/configuration/validator/proxy.rb` | L6-L34 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/configuration/validator/proxy.rb#L6-L34) |
| `lib/kamal/configuration/validator/registry.rb` | L1-L26 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/configuration/validator/registry.rb#L1-L26) |
| `lib/kamal/commander.rb` | L16-L29 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/commander.rb#L16-L29) |
| `lib/kamal/commander.rb` | L31-L44 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/commander.rb#L31-L44) |
| `lib/kamal/commander.rb` | L153-L167 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/commander.rb#L153-L167) |
| `test/cli/cli_test_case.rb` | L8-L9 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/cli/cli_test_case.rb#L8-L9) |
| `lib/kamal/output/formatter.rb` | L1-L36 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/output/formatter.rb#L1-L36) |
| `lib/kamal/cli/healthcheck/barrier.rb` | L1-L33 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/cli/healthcheck/barrier.rb#L1-L33) |
| `lib/kamal/sshkit_with_ext.rb` | L9-L33 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/sshkit_with_ext.rb#L9-L33) |
| `lib/kamal/sshkit_with_ext.rb` | L53-L79 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/sshkit_with_ext.rb#L53-L79) |
| `lib/kamal/sshkit_with_ext.rb` | L86-L125 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/sshkit_with_ext.rb#L86-L125) |
| `lib/kamal/sshkit_with_ext.rb` | L127-L142 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/sshkit_with_ext.rb#L127-L142) |

<!-- source-index:end -->
