---
title: "Kamal 的安全与发布治理：密钥不进 argv、部署锁与供应链"
date: 2026-12-30 12:00:00 +0800
categories: [kamal, security]
tags: [kamal, ruby, security, secrets, release, supply-chain, github-actions, deployment-lock]
description: >-
  一个部署工具最怕把密钥写进日志与命令行。Kamal 用一个 Sensitive 对象堵住 inspect / YAML /
  SSHKit / kamal config 四条泄漏路径；凭据走 env、0600 临时文件和 --password-stdin 而不是 argv；
  部署锁区分自动锁与人工锁并支持等待超时；发布是 14 行脚本加 SHA 钉死的 Actions、provenance 与 SBOM。
---

> 本栏目第 4 篇 · 对照版本：`basecamp/kamal` commit `a60ddb0813e0006b872a36f8dc7a6475f3289c64`
> （`v2.13.0` 之后 1 个提交，2026-12-18）。
> 专栏导航：[Kamal 工程治理](/learning/kamal/) · 上一篇：
> [测试与 CI](/posts/kamal-testing-and-ci/)。

部署工具站在两个信任边界上：一边拿着生产服务器的 SSH 权限，一边拿着 registry、云厂商、
密码管理器的凭据。它的安全账本和普通 Web 应用不一样——**威胁模型里「本机其他用户看得到进程列表」
和「日志会发到远端」都是默认存在的**。Kamal 这两年在这一层的改动非常密，值得单独拆一篇。

## TL;DR

- **一个 `Sensitive` 值对象堵住四条泄漏路径**：`inspect`、`YAML.dump`、SSHKit 日志、`kamal config`
  （`lib/kamal/utils/sensitive.rb:1-19`、`lib/kamal/utils.rb:52-63`、`lib/kamal/cli/main.rb:127-132`）。
- **凭据不进 argv**：通用适配器用 `IO.popen(env, argv)` 不开 shell（`lib/kamal/secrets/adapters/base.rb:34-38`）；
  1Password 的 session 放 env 而不是 `--session`（`lib/kamal/secrets/adapters/one_password.rb:14-20`）；
  registry 密码上传到 `0600` 临时文件再 `--password-stdin`（`lib/kamal/sshkit_with_ext.rb:22-33`、
  `lib/kamal/commands/registry.rb:2-9`），2026-12-18 的 `54121811` 才把这个补上。
- **这些约定由测试守住**：`stub_command` 对 argv 与 env 精确匹配（`test/test_helper.rb:160-165`），
  把凭据放回命令行会挂测试；shell 转义有真 `/bin/sh` 往返测试（`test/utils_test.rb:65-73`）。
- **部署锁不是「加个文件」**：锁由远端 `mkdir` 的原子性提供，异常也释放、已持锁不重入、
  `--lock-wait` 会区分「自动锁可等」与「人工锁直接失败」（`lib/kamal/cli/base.rb:110-129`、`lib/kamal/cli/base.rb:156-190`）。
- **每一步变更都有审计行**，hook 环境变量带 `KAMAL_*` 标签（`lib/kamal/commands/auditor.rb:10-19`、
  `lib/kamal/tags.rb:11-31`）。
- **发布链路短而可审计**：`bin/release` 14 行 bash；镜像带 `provenance: mode=max` 与 `sbom: true`
  （`.github/workflows/docker-publish.yml:50-61`）；Actions 全钉 SHA、Dependabot 带 10 天 cooldown。

<details markdown="1">
<summary>English</summary>

- **One `Sensitive` value object closes four leak paths**: `inspect`, `YAML.dump`, SSHKit logs and `kamal config` (`lib/kamal/utils/sensitive.rb:1-19`, `lib/kamal/utils.rb:52-63`, `lib/kamal/cli/main.rb:127-132`).
- **Credentials never touch argv**: the generic adapter runs `IO.popen(env, argv)` without a shell (`lib/kamal/secrets/adapters/base.rb:34-38`); the 1Password session travels in env rather than `--session` (`lib/kamal/secrets/adapters/one_password.rb:14-20`); the registry password is uploaded to a 0600 temp file and fed through `--password-stdin` (`lib/kamal/sshkit_with_ext.rb:22-33`, `lib/kamal/commands/registry.rb:2-9`), fixed only on 2026-12-18 by commit `54121811`.
- **Tests enforce the rules**: `stub_command` matches argv and env exactly (`test/test_helper.rb:160-165`), so moving a credential back onto the command line fails a test; shell escaping has a real `/bin/sh` round trip (`test/utils_test.rb:65-73`).
- **The deploy lock is more than a file**: atomicity comes from remote `mkdir`, it releases on exceptions, does not re-enter when already held, and `--lock-wait` distinguishes an automatic lock worth waiting for from a manual lock that fails fast (`lib/kamal/cli/base.rb:110-129`, `lib/kamal/cli/base.rb:156-190`).
- **Every mutation writes an audit line** and hooks receive `KAMAL_*` tags (`lib/kamal/commands/auditor.rb:10-19`, `lib/kamal/tags.rb:11-31`).
- **The release chain is short and auditable**: `bin/release` is 14 lines of bash; images carry `provenance: mode=max` and `sbom: true` (`.github/workflows/docker-publish.yml:50-61`); Actions are SHA-pinned and Dependabot has a 10-day cooldown.

</details>

## 一、`Sensitive`：一个对象，四条泄漏路径

密钥在 Ruby 里通常以 `String` 存在，而字符串会通过很多非显式通道泄漏：异常堆栈、`p`/`puts`、
`to_yaml`、日志格式化器拼接。Kamal 的解法是把敏感值包成一个**行为像字符串、但每条通道都指向脱敏值**
的对象：

```ruby
# lib/kamal/utils/sensitive.rb:4-19
class Kamal::Utils::Sensitive
  # So SSHKit knows to redact these values.
  include SSHKit::Redaction

  attr_reader :unredacted, :redaction
  delegate :to_s, to: :unredacted
  delegate :inspect, to: :redaction

  def initialize(value, redaction: "[REDACTED]")
    @unredacted, @redaction = value, redaction
  end

  # Sensitive values won't leak into YAML output.
  def encode_with(coder)
    coder.represent_scalar nil, redaction
  end
end
```

四个通道各自被关掉：

| 通道 | 机制 | 测试 |
| --- | --- | --- |
| 正常使用（拼进命令） | `to_s` 委托给原值 | `test/utils_test.rb:25-27` |
| `inspect` / `pp` / 异常 | 委托给 `[REDACTED]` | `test/utils_test.rb:29-31` |
| SSHKit 日志 | `include SSHKit::Redaction` | `test/utils_test.rb:33-35` |
| `YAML.dump` | `encode_with` | `test/utils_test.rb:37-39` |

再配两个工具函数：`argumentize(..., sensitive: true)` 把 `--label key=value` 里整个参数包成
`Sensitive`，且可以把脱敏文本改成 `key=[REDACTED]`（`lib/kamal/utils.rb:15-27`）；
`redacted(value)` 递归把嵌套 Hash/Array 里的敏感对象替换掉（`lib/kamal/utils.rb:52-63`），
`kamal config` 打印配置前先过一遍它（`lib/kamal/cli/main.rb:127-132`）。
这就是为什么 `kamal config` 的帮助文字敢写 "Show combined config (including secrets!)"：
**它其实只显示脱敏后的值，但调用方不需要知道哪几个值是密钥**。

<details markdown="1">
<summary>English · Section 1</summary>

Secrets are Strings in Ruby, and strings leak through implicit channels: backtraces, `p`/`puts`, `to_yaml`, log formatters. Kamal wraps sensitive values in an object that behaves like a string on normal use but maps every other channel to the redacted value (`lib/kamal/utils/sensitive.rb:1-19`): `to_s` delegates to the real value, `inspect` to `[REDACTED]`, `include SSHKit::Redaction` lets SSHKit redact it, and `encode_with` keeps it out of YAML dumps — each covered by a test in `test/utils_test.rb:25-39`. `argumentize(..., sensitive: true)` wraps whole arguments and can customise the redaction text (`lib/kamal/utils.rb:15-27`); `redacted(value)` walks nested hashes and arrays (`:52-63`) and `kamal config` runs config through it before printing (`lib/kamal/cli/main.rb:127-132`) — callers never have to know which values are secret.

</details>

## 二、Shell 转义与 env 文件：字符串进 shell 就是边界

命令是 argv 数组，但最终仍要变成 shell 能执行的文本（`ssh -t`、`sh -c`、env 文件）。
Kamal 把转义收在两个函数里，并给了非常具体的注释：

```ruby
# lib/kamal/utils.rb:6-12
DOLLAR_SIGN_WITHOUT_SHELL_EXPANSION_REGEX = /\$(?!{[^\}]*\})/

# String#dump escapes a '#' that precedes '{', '$' or '@' with a backslash. A shell
# keeps that backslash inside double quotes, so strip it, leaving any escaped
# backslashes before it alone. For example, dump turns '#{x}' into '"\#{x}"';
# this removes only the backslash before #, producing '"#{x}"'.
DUMP_ESCAPED_INTERPOLATION_HASH_REGEX = /(?<!\\)((?:\\\\)*)\\#(?=[{$@])/
```

转义函数本身（`lib/kamal/utils.rb:65-77`）做三件事：按 ASCII/非 ASCII 切分保留 UTF-8 原样、
`String#dump` 加双引号、用两个正则修 `#` 与 `$` 的过度转义。`Kamal::EnvFile` 里对 Docker env 文件的
规则不同（双引号在 env 文件里是字面量），所以单独实现一份（`lib/kamal/env_file.rb:37-43`）。

配套的测试才是重点：除了字面量断言，还有**真调用 `/bin/sh` 的往返测试**（`test/utils_test.rb:65-73`），
覆盖 `#{x}`、`\#{x}`、`##{x}`、`` pa#{ss}w#$rd `` 这类组合；测试在没有 `/bin/sh` 的平台会 clean skip。
`lib/kamal/utils.rb:8-12` 的注释和 `test/utils_test.rb:57-63` 的用例名一一对应——注释解释机制，
测试钉住事故输入。

<details markdown="1">
<summary>English · Section 2</summary>

Commands are argv arrays but still become shell text (`ssh -t`, `sh -c`, env files). Escaping lives in two functions with unusually specific comments (`lib/kamal/utils.rb:6-12`): the regex that strips `String#dump`'s backslash before `#` when followed by `{`, `$` or `@`, with an example showing `'#{x}'` → `'"#{x}"'`. `escape_shell_value` (`:65-77`) splits ASCII/non-ASCII to keep UTF-8 intact, dumps, then fixes over-escaping. `Kamal::EnvFile` needs different rules for Docker env files, where double quotes are literal (`lib/kamal/env_file.rb:37-43`).

The test is the point: besides literal assertions there is a real round trip through `/bin/sh` (`test/utils_test.rb:65-73`) over `#{x}`, `\#{x}`, `##{x}`, `pa#{ss}w#$rd`, skipped cleanly without a POSIX shell. The comment and the test cases correspond one to one — the comment explains the mechanism, the test pins the incident input.

</details>

## 三、凭据不进 argv：三个真实修补

`ps` 能看到同机其他用户的命令行参数，所以「密钥放命令行」在部署工具里是实打实的风险。
现在仓库里有三处明确的规避：

**1. 秘密适配器不开 shell、凭据只走 env。** 基类里只有一个执行入口：

```ruby
# lib/kamal/secrets/adapters/base.rb:34-38
# Runs the command directly, without a shell, and returns its output, setting $? like backticks.
# Pass credentials through env so they never appear in a process's command line.
def capture_command(*argv, env: {})
  IO.popen(env, argv, &:read)
end
```

`IO.popen(env, argv)` 直接 `execve`，参数不过 shell，所以 `$HOME`、反引号这类字符原样传给子进程
（`test/secrets/base_adapter_test.rb:4-11` 就在测这一点）。1Password 适配器解析 `op signin` 的输出，
把 session 拆成 `OP_SESSION_<id>` 环境变量而不是 `--session`（`lib/kamal/secrets/adapters/one_password.rb:14-20`）；
对应提交是 `927dd29c`（"Pass the 1Password session token via env, not argv"）与 `b3684c5e`
（"Run Bitwarden commands without a shell"）。

**2. registry 密码走 0600 临时文件 + stdin。** 这是 2026-12-18 的 `54121811` 修的：
`docker login -p` 会把密码暴露在本地和每台主机上 shell 与 docker 的 argv 里。现在的流程是
上传到 `mktemp -d` 下的 `registry-password` 文件（mode `0600`），用 `--password-stdin` 读取，
无论成功失败 `ensure` 里删掉目录：

```ruby
# lib/kamal/sshkit_with_ext.rb:22-33
# The password goes through a private file so it never appears in a process's command line
def registry_login(registry_config = nil)
  registry_config ||= KAMAL.config.registry
  return if registry_config.local?

  directory = capture(:mktemp, "-d")
  password_file = File.join(directory, "registry-password")
  upload! StringIO.new(registry_config.password), password_file, mode: "0600"
  execute *KAMAL.registry.login(registry_config: registry_config, password_file: password_file.shellescape)
ensure
  execute :rm, "-rf", directory.shellescape if directory.present?
end
```

命令侧用 `sensitive(...)` 包了用户名，密码根本不在参数里（`lib/kamal/commands/registry.rb:2-9`）。

**3. 取密钥是串行的。** 取某个 secret 可能触发交互式提示（1Password 登录），多线程同时取会弹多次，
所以 `Kamal::Secrets` 用 `Mutex` 包住 `secrets.fetch(key)`（`lib/kamal/secrets.rb:47-52`），
`to_h` 也加锁（`lib/kamal/secrets.rb:22-24`）。对应提交 `9d5d7ffc`（"Load secrets once when threads call `Secrets#to_h` together"）。

<details markdown="1">
<summary>English · Section 3</summary>

`ps` exposes argv to other local users, so credentials on the command line are a real risk in a deploy tool. Three explicit mitigations exist today.

First, secret adapters run without a shell and pass credentials only in env: `capture_command` is `IO.popen(env, argv, &:read)` (`lib/kamal/secrets/adapters/base.rb:34-38`), which goes straight to execve, so metacharacters like `` $HOME;`id` `` pass through verbatim (`test/secrets/base_adapter_test.rb:4-11`). The 1Password adapter turns `op signin` output into `OP_SESSION_<id>` env instead of `--session` (`lib/kamal/secrets/adapters/one_password.rb:14-20`), from commits `927dd29c` and `b3684c5e`.

Second, the registry password goes through a 0600 temp file and stdin, fixed by `54121811` on 2026-12-18: `docker login -p` exposed it in the argv of shell and docker locally and on every host. Now `registry_login` uploads the password to a file in a fresh `mktemp -d` directory (`lib/kamal/sshkit_with_ext.rb:22-33`), logs in with `--password-stdin` (`lib/kamal/commands/registry.rb:2-9`), and removes the directory in `ensure` even on failure.

Third, fetching secrets is serialised with a `Mutex` (`lib/kamal/secrets.rb:47-52`, `lib/kamal/secrets.rb:22-24`) because a fetch may prompt the user interactively and multiple threads would prompt repeatedly (commit `9d5d7ffc`).

</details>

## 四、部署锁与审计：并发安全和事后追问

### 部署锁

锁不是本地文件，而是**主服务器上的一个目录**，用 `mkdir` 的原子性实现互斥（`lib/kamal/commands/lock.rb:5-16`）。
CLI 侧的逻辑在 `lib/kamal/cli/base.rb:110-129`：已持锁直接执行（hook 里再触发部署不会死锁），
否则获取——**异常路径也会释放锁**，且释放失败只打印错误不掩盖原始异常。
`--lock-wait` 的等待循环（`lib/kamal/cli/base.rb:156-190`）有一个很实用的区分：

```ruby
# lib/kamal/cli/base.rb:174-176
unless status.include?(AUTOMATIC_DEPLOY_LOCK_MESSAGE)
  raise LockError, "Deploy lock held manually, not waiting. Run 'kamal lock help' for more information"
end
```

自动锁（记录里写着 `Automatic deploy lock`）可以等；人工锁（有人手动 `kamal lock acquire` 在做维护）
直接失败并提示去看 lock help——**不猜测人的意图**。等待用 `deadline` + 每次 `sleep [interval, remaining].min`，
不会睡过头（`lib/kamal/cli/base.rb:181-189`）。

### 审计与标签

每个改服务器的步骤都通过 `KAMAL.auditor.record(...)` 追加一行到远端 `.kamal/<service>-audit.log`
（`lib/kamal/commands/auditor.rb:10-19`），记录经 `escape_shell_value` 转义后用 `echo >>` 写入。
审计行带一套统一标签：`recorded_at`、`performer`（git email 或 `whoami`）、`destination`、`version`、
`service_version`、`service`（`lib/kamal/tags.rb:11-31`）。同一套标签也以 `KAMAL_*` 环境变量传给 hook：

```ruby
# lib/kamal/tags.rb:29-31
def env
  tags.transform_keys { |detail| "KAMAL_#{detail.upcase}" }
end
```

hook 运行时还会合并 `hosts`、`roles`、`lock`、`command`、`subcommand` 等上下文（`lib/kamal/cli/base.rb:230-260`），
失败会包成 `HookError` 并让部署失败。`kamal audit` 读取最后 50 行（`lib/kamal/commands/auditor.rb:17-19`），
配合 `recorded_at` 与 `performer`，事后能回答「谁在什么时候把哪个版本推到哪台机器」。

<details markdown="1">
<summary>English · Section 4</summary>

The deploy lock is a directory on the primary host, relying on `mkdir` atomicity (`lib/kamal/commands/lock.rb:5-16`). In the CLI (`lib/kamal/cli/base.rb:110-129`), an already-held lock re-enters without re-acquiring (so hooks can trigger deploys safely), exceptions still release the lock, and a release failure is reported without masking the original error. The `--lock-wait` loop (`lib/kamal/cli/base.rb:156-190`) distinguishes automatic locks — which it waits for with a deadline and bounded sleeps — from a manual lock, raising immediately with a pointer to `kamal lock help` (`lib/kamal/cli/base.rb:174-176`): it does not guess human intent.

Every state-changing step appends an audit line to `.kamal/<service>-audit.log` on the host through `KAMAL.auditor.record(...)` (`lib/kamal/commands/auditor.rb:10-19`), escaped with `escape_shell_value`. Audit lines and hook environments share one tag set — `recorded_at`, `performer`, `destination`, `version`, `service_version`, `service` (`lib/kamal/tags.rb:11-31`) — exported as `KAMAL_*` env vars (`:29-31`) plus `hosts`, `roles`, `lock`, `command`, `subcommand` (`lib/kamal/cli/base.rb:230-260`), with hook failures wrapped as `HookError`. `kamal audit` tails the last 50 lines (`lib/kamal/commands/auditor.rb:17-19`), which answers "who pushed which version where, and when".

</details>

## 五、兼容升级：把迁移写成代码

安全治理的一部分是**让旧用户安全地迁移**。Kamal 2.0 换了数据面（Traefik → kamal-proxy），处理方式有三层：

1. **最低版本门槛**：配置里写 `minimum_version`，当前版本不够直接拒绝启动
   （`lib/kamal/configuration.rb:370-376`）；对 kamal-proxy 也有类似的最低版本检查（`1f721739`）。
2. **迁移期错误信息**：发现旧 hook 文件名时不是静默忽略，而是报错并告诉你要改成什么
   （`lib/kamal/configuration.rb:384-392`）。
3. **显式迁移命令**：`kamal upgrade` 把 Traefik 换成 kamal-proxy 并重启 accessories，
   支持 `--rolling` 逐台主机执行（`lib/kamal/cli/main.rb:200-229`）；危险操作默认要确认（`confirming`，
   `lib/kamal/cli/base.rb:131-139`），`-y` 才能跳过。

<details markdown="1">
<summary>English · Section 5</summary>

Part of security governance is letting existing users migrate safely. Kamal 2.0 changed the data plane (Traefik → kamal-proxy) in three layers: a `minimum_version` config gate (`lib/kamal/configuration.rb:370-376`) plus a minimum kamal-proxy version check (`1f721739`); migration-time errors that tell you to rename old hook files instead of silently ignoring them (`:384-392`); and an explicit `kamal upgrade` command, with `--rolling`, to swap Traefik for kamal-proxy and restart accessories (`lib/kamal/cli/main.rb:200-229`). Destructive commands require confirmation unless `-y` is passed (`lib/kamal/cli/base.rb:131-139`).

</details>

## 六、发布与供应链：短链路 + 可验证产物

### 发布脚本就 14 行

```bash
# bin/release（全文）
VERSION=$1
printf "module Kamal\n  VERSION = \"$VERSION\"\nend\n" > ./lib/kamal/version.rb
bundle
git add Gemfile.lock lib/kamal/version.rb
git commit -m "Bump version for $VERSION"
git push
git tag v$VERSION
git push --tags
gem build kamal.gemspec
gem push "kamal-$VERSION.gem" --host https://rubygems.org
rm "kamal-$VERSION.gem"
```

没有 release gem、没有 changelog 生成器。发布 = 一个固定提交信息（`Bump version for X`）+ 一个 tag
+ 一次 `gem push`。这条链路简单到可以在出问题时手工重放任意一步；缺点是它依赖本机的 rubygems 凭据，
没有仓库级的签名或审批门。

### 镜像与工作流供应链

Docker 发布工作流（`.github/workflows/docker-publish.yml:13-20`、`.github/workflows/docker-publish.yml:50-61`）有三层保护：

- **权限最小化**：顶层 `permissions: {}`，只有构建 job 拿到 `contents: read` + `packages: write`；
- **所有 action 钉 40 位 SHA**（`.github/workflows/docker-publish.yml:24`、`.github/workflows/docker-publish.yml:29`、`.github/workflows/docker-publish.yml:32`、`.github/workflows/docker-publish.yml:35`、`.github/workflows/docker-publish.yml:52`），后面跟版本注释；
- **产物可验证**：`platforms: linux/amd64,linux/arm64`、`provenance: mode=max`、`sbom: true`——
  镜像带 SLSA provenance 和 SBOM，拉下来能核对它是谁、从哪个 commit、用什么构建的。

CI 侧加上前面第 3 篇讲过的 actionlint + zizmor 审计和 Dependabot 的 10 天 cooldown
（`.github/workflows/ci.yml:30-45`、`.github/dependabot.yml:9-12`），以及 gemspec 里带上下限的依赖
（`kamal.gemspec:14-26`）：供应链风险被拆成「构建可复现」「依赖不会突然降级」「工作流不被注入」
「新版本不立刻采用」四个具体动作，而不是一句「注意供应链安全」。

<details markdown="1">
<summary>English · Section 6</summary>

`bin/release` is 14 lines of bash: rewrite `lib/kamal/version.rb`, `bundle`, commit with "Bump version for X", push, tag, push tags, build and push the gem, delete the artifact. No release gem, no changelog generator — repairable by hand step by step, at the cost of relying on local rubygems credentials and having no repository-level signing or approval gate.

The Docker publish workflow (`.github/workflows/docker-publish.yml:13-20`, `.github/workflows/docker-publish.yml:50-61`) applies three protections: `permissions: {}` at the top with per-job grants; every action pinned to a 40-char SHA with a version comment; and verifiable artifacts — multi-arch builds with `provenance: mode=max` and `sbom: true` (SLSA provenance plus SBOM attached to the image). Together with actionlint/zizmor (`.github/workflows/ci.yml:30-45`), Dependabot's 10-day cooldown (`.github/dependabot.yml:9-12`) and bounded gemspec dependencies (`kamal.gemspec:14-26`), supply-chain risk is broken into four concrete actions — reproducible builds, no surprise downgrades, no workflow injection, no instant adoption of fresh releases.

</details>

## 七、一张自查表

| 检查项 | Kamal 的做法 | 你的仓库最小改法 |
| --- | --- | --- |
| 密钥会不会被 `inspect`/`to_yaml` 打出来 | `Sensitive` 对象 + `encode_with` + `SSHKit::Redaction` | 先给日志/配置导出包一层脱敏对象，再加 2 个测试 |
| 凭据会不会出现在 `ps` | env / stdin / 0600 临时文件，绝不放 argv | 搜一遍 `` `cmd --token` `` 与 `-p` 形式 |
| 字符串进 shell 转义对不对 | `String#dump` + 正则 + 真 shell 往返测试 | 至少给自己的转义函数加一条 `/bin/sh` 往返测试 |
| 两个部署会不会同时改机器 | 远端 `mkdir` 锁 + 异常释放 + 人工锁区分 | 先加一个部署锁，再上 CI |
| 出错后能不能追问「谁推了什么」 | 审计日志 + `KAMAL_*` 标签 | 每次变更打一行带 who/when/version 的日志 |
| 依赖/工作流会不会被替换 | SHA 钉死、cooldown、provenance + SBOM | 先给 Actions 钉 SHA、开 Dependabot cooldown |

<details markdown="1">
<summary>English · Section 7</summary>

| Check | What Kamal does | Smallest change in your repo |
| --- | --- | --- |
| Can secrets appear in `inspect`/`to_yaml`? | `Sensitive` object + `encode_with` + `SSHKit::Redaction` | Wrap log/config export values in a redacting object and add two tests |
| Can credentials show up in `ps`? | env / stdin / 0600 temp file, never argv | Grep for `` `cmd --token` `` and `-p` forms |
| Is shell escaping correct? | `String#dump` + regexes + a real shell round trip | Add at least one `/bin/sh` round-trip test for your escaper |
| Can two deploys mutate at once? | Remote `mkdir` lock + release on error + manual-lock distinction | Add a deploy lock, then CI |
| Can you answer "who pushed what"? | Audit log + `KAMAL_*` tags | Write one who/when/version line per mutation |
| Can dependencies or workflows be swapped? | SHA pinning, cooldown, provenance + SBOM | Pin Actions to SHAs and enable Dependabot cooldown |

</details>

## 参考

- 仓库：`basecamp/kamal`，对照 commit [`a60ddb0813e0006b872a36f8dc7a6475f3289c64`](https://github.com/basecamp/kamal/tree/a60ddb0813e0006b872a36f8dc7a6475f3289c64)
- 关键提交：[`54121811`](https://github.com/basecamp/kamal/commit/54121811)（registry 密码走 stdin）、
  [`927dd29c`](https://github.com/basecamp/kamal/commit/927dd29c)（1Password session 走 env）、
  [`b3684c5e`](https://github.com/basecamp/kamal/commit/b3684c5e)（Bitwarden 不开 shell）、
  [`9d5d7ffc`](https://github.com/basecamp/kamal/commit/9d5d7ffc)（secrets 串行加载）、
  [`b3a204cd`](https://github.com/basecamp/kamal/commit/b3a204cd)（`#{x}` 转义）
- 上一篇：[测试与 CI](/posts/kamal-testing-and-ci/)
- 下一篇：[从 Kamal 抄什么：十条可迁移实践与三个反例](/posts/kamal-engineering-playbook/)
- 工作流文件路径以 `.` 开头，不进入下面的自动索引表，固定链接：
  [`.github/workflows/docker-publish.yml`](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/.github/workflows/docker-publish.yml)、
  [`.github/workflows/ci.yml`](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/.github/workflows/ci.yml)、
  [`.github/dependabot.yml`](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/.github/dependabot.yml)

<!-- source-index:begin -->

## 源码索引

对照版本：[`basecamp/kamal@a60ddb0813e0006b872a36f8dc7a6475f3289c64`](https://github.com/basecamp/kamal/tree/a60ddb0813e0006b872a36f8dc7a6475f3289c64)（v2.13.0 之后 1 个提交，2026-12-18）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `lib/kamal/utils/sensitive.rb` | L1-L19 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/utils/sensitive.rb#L1-L19) |
| `lib/kamal/utils.rb` | L6-L12 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/utils.rb#L6-L12) |
| `lib/kamal/utils.rb` | L8-L12 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/utils.rb#L8-L12) |
| `lib/kamal/utils.rb` | L15-L27 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/utils.rb#L15-L27) |
| `lib/kamal/utils.rb` | L52-L63 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/utils.rb#L52-L63) |
| `lib/kamal/utils.rb` | L65-L77 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/utils.rb#L65-L77) |
| `lib/kamal/cli/main.rb` | L127-L132 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/cli/main.rb#L127-L132) |
| `lib/kamal/cli/main.rb` | L200-L229 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/cli/main.rb#L200-L229) |
| `lib/kamal/secrets/adapters/base.rb` | L34-L38 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/secrets/adapters/base.rb#L34-L38) |
| `lib/kamal/secrets/adapters/one_password.rb` | L14-L20 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/secrets/adapters/one_password.rb#L14-L20) |
| `lib/kamal/sshkit_with_ext.rb` | L22-L33 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/sshkit_with_ext.rb#L22-L33) |
| `lib/kamal/commands/registry.rb` | L2-L9 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/commands/registry.rb#L2-L9) |
| `test/test_helper.rb` | L160-L165 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/test_helper.rb#L160-L165) |
| `test/utils_test.rb` | L25-L27 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/utils_test.rb#L25-L27) |
| `test/utils_test.rb` | L25-L39 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/utils_test.rb#L25-L39) |
| `test/utils_test.rb` | L29-L31 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/utils_test.rb#L29-L31) |
| `test/utils_test.rb` | L33-L35 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/utils_test.rb#L33-L35) |
| `test/utils_test.rb` | L37-L39 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/utils_test.rb#L37-L39) |
| `test/utils_test.rb` | L57-L63 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/utils_test.rb#L57-L63) |
| `test/utils_test.rb` | L65-L73 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/utils_test.rb#L65-L73) |
| `lib/kamal/cli/base.rb` | L110-L129 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/cli/base.rb#L110-L129) |
| `lib/kamal/cli/base.rb` | L131-L139 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/cli/base.rb#L131-L139) |
| `lib/kamal/cli/base.rb` | L156-L190 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/cli/base.rb#L156-L190) |
| `lib/kamal/cli/base.rb` | L174-L176 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/cli/base.rb#L174-L176) |
| `lib/kamal/cli/base.rb` | L181-L189 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/cli/base.rb#L181-L189) |
| `lib/kamal/cli/base.rb` | L230-L260 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/cli/base.rb#L230-L260) |
| `lib/kamal/commands/auditor.rb` | L10-L19 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/commands/auditor.rb#L10-L19) |
| `lib/kamal/commands/auditor.rb` | L17-L19 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/commands/auditor.rb#L17-L19) |
| `lib/kamal/tags.rb` | L11-L31 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/tags.rb#L11-L31) |
| `lib/kamal/env_file.rb` | L37-L43 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/env_file.rb#L37-L43) |
| `test/secrets/base_adapter_test.rb` | L4-L11 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/secrets/base_adapter_test.rb#L4-L11) |
| `lib/kamal/secrets.rb` | L22-L24 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/secrets.rb#L22-L24) |
| `lib/kamal/secrets.rb` | L47-L52 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/secrets.rb#L47-L52) |
| `lib/kamal/commands/lock.rb` | L5-L16 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/commands/lock.rb#L5-L16) |
| `lib/kamal/configuration.rb` | L370-L376 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/configuration.rb#L370-L376) |
| `lib/kamal/configuration.rb` | L384-L392 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/lib/kamal/configuration.rb#L384-L392) |
| `kamal.gemspec` | L14-L26 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/kamal.gemspec#L14-L26) |

<!-- source-index:end -->
