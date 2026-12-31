---
title: "Kamal 的测试与 CI：打印机后端、compose 机房与依赖矩阵"
date: 2026-12-30 11:00:00 +0800
categories: [kamal, quality]
tags: [kamal, ruby, testing, minitest, ci, github-actions, docker, dependency-management]
description: >-
  12,030 行测试对 8,657 行库代码：打印机后端让 885 个测试不碰网络；测试夹具杀掉 sshkit 的后台线程；
  compose 集成测试里起 deployer、三台特权 VM、本地 TLS registry 和 Hub 拉取缓存；
  CI 用多 Gemfile 矩阵、删 lockfile 再解析、Ruby 3.4 开 frozen-string-literal 来测未来。
---

> 本栏目第 3 篇 · 对照版本：`basecamp/kamal` commit `a60ddb0813e0006b872a36f8dc7a6475f3289c64`
> （`v2.13.0` 之后 1 个提交）。
> 专栏导航：[Kamal 工程治理](/learning/kamal/) · 上一篇：
> [架构约定](/posts/kamal-architecture-and-docs-schema/)。

一个要同时操纵本机 Docker、远端 SSH、文件上传和 HTTP 健康检查的 CLI，测试通常只有两条路：
要么大量 mock 到失真，要么每次跑测试都真的连机器。Kamal 走了第三条：**远程执行用打印式后端，
本地执行也用同一个后端；只有一条独立的集成测试线真的起机房。** 这篇拆这套测试与 CI 的每一层。

口径：`test/` 下有 182 个 Ruby 文件、12,030 行，885 个 `test "..."` 定义（`grep -rn '^\s*test "' test`）；
`lib/` 是 136 个文件、8,657 行。2026-12-18 的 HEAD。

## TL;DR

- **远程命令全部改走 `SSHKit::Backend::Printer`**（`test/test_helper.rb:19-20`），本地 `run_locally` 也被
  同一个后端接管（`test/test_helper.rb:37-45`）；测试断言的是打印出来的命令数组，没有任何网络。
- **测试夹具顺手修了依赖的线程泄漏**：sshkit 在 require 时就起一个连接池驱逐线程，夹具把池换成 size 0
  并杀掉那条线程，避免 Mocha teardown 报错（`test/test_helper.rb:11-28`）。
- **安全不变量由桩函数的签名守住**：`stub_command` 要求 `capture_command` 的 **argv 与 env 精确匹配**
  （`test/test_helper.rb:160-165`），于是「把凭据写进命令行」会让测试直接失败。
- **shell 转义用真 shell 往返测试**，不只对字符串字面量断言（`test/utils_test.rb:65-73`）。
- **集成测试是一个 compose 机房**：deployer + 三台特权 VM + 本地 TLS registry + Docker Hub 拉取缓存
  + 负载均衡器 + OTel collector（`test/integration/docker-compose.yml:17-97`）。
  每工作区用哈希生成独立的 `COMPOSE_PROJECT_NAME`，端口全用临时端口（`test/integration/integration_test.rb:8-25`）。
- **CI 解析三种依赖组合**：Ruby 3.2/3.3/3.4/4.0 × {`Gemfile`, `rails_edge`}，外加 3.4 + `net_ssh_7`；
  解析前**删掉 `Gemfile.lock`**，Ruby 3.4 上开 `--enable=frozen-string-literal`
  （`.github/workflows/ci.yml:46-101`）。
- **CI 自身也被审**：RuboCop、actionlint、zizmor 三个独立 job，所有 action 钉到 40 位 SHA 且
  `persist-credentials: false`（`.github/workflows/ci.yml:9-45`）。

<details markdown="1">
<summary>English</summary>

- **Every remote command runs through `SSHKit::Backend::Printer`** (`test/test_helper.rb:19-20`) and local `run_locally` is hijacked to the same backend (`:37-45`), so tests assert printed command arrays with no network at all.
- **The fixture also fixes a dependency's thread leak**: sshkit spawns a connection-pool eviction thread at require time; the helper swaps in a size-0 pool and kills that thread to stop Mocha teardown errors (`test/test_helper.rb:11-28`).
- **A security invariant is enforced by a stub signature**: `stub_command` requires the exact argv and env passed to `capture_command` (`test/test_helper.rb:160-165`), so putting a credential on the command line fails a test.
- **Shell escaping is tested by a real round trip through `/bin/sh`** (`test/utils_test.rb:65-73`), not just literal string assertions.
- **Integration tests are a compose data centre**: deployer, three privileged VMs, a local TLS registry, a Docker Hub pull-through cache, a load balancer and an OTel collector (`test/integration/docker-compose.yml:17-97`), with a per-worktree hashed project name and ephemeral ports (`test/integration/integration_test.rb:8-25`).
- **CI resolves three dependency combinations**: Ruby 3.2/3.3/3.4/4.0 × {`Gemfile`, `rails_edge`} plus 3.4 + `net_ssh_7`, deletes `Gemfile.lock` before resolving, and enables `--enable=frozen-string-literal` on Ruby 3.4 (`.github/workflows/ci.yml:46-101`).
- **CI audits itself**: separate RuboCop, actionlint and zizmor jobs; every action pinned to a 40-char SHA with `persist-credentials: false` (`.github/workflows/ci.yml:9-45`).

</details>

## 一、打印机后端：让 885 个测试不碰网络

全文件的开关就两处：

```ruby
# test/test_helper.rb:19-20
# Applies to remote commands only.
SSHKit.config.backend = SSHKit::Backend::Printer
```

SSHKit 的 `Printer` 后端会把每条命令按 `execute` 收到的形式打印出来，而不是连接主机。
但 `run_locally`（hook、本地构建、docker login）默认走 local backend，所以夹具连它也接管了：

```ruby
# test/test_helper.rb:37-45
# Ensure local commands use the printer backend too.
module SSHKit
  module DSL
    def run_locally(&block)
      SSHKit::Backend::Printer.new(SSHKit::Host.new(:local), &block).run
    end
  end
end
```

再加上给 `upload!` 补了一行打印（`test/test_helper.rb:30-35`），整条「命令怎么被组装、上传了什么文件」
就变成了可断言的标准输出。CLI 测试用 `assert_match "/usr/bin/env .kamal/hooks/pre-deploy"/` 这种形式
检查 hook 是否执行（`test/cli/cli_test_case.rb:43-46`），完全不关心 SSH。

**夹具里最值钱的是那 18 行线程清理**。sshkit 在 `require` 时创建一个 30 秒空闲的连接池，
池子会起一个后台驱逐线程；测试如果 stub 了 `sleep` 之类的全局方法，Mocha 拆桩之后那条线程会撞上
未初始化的 Mocha（`Mocha::NotInitializedError`）。Kamal 的做法是：

```ruby
# test/test_helper.rb:13-28（节选）
threads_before_sshkit = Thread.list
require "sshkit"
require "kamal"
...
SSHKit::Backend::Netssh.pool = SSHKit::Backend::ConnectionPool.new(0)
(Thread.list - threads_before_sshkit).each(&:kill)
```

这是「**测试基础设施也要负责收尾**」的典型：不是绕过报错，而是把依赖的隐式全局状态掐干净。
注释里写清了机制、症状、以及为什么必须这么做，这种注释比任何测试技巧都稀缺。

<details markdown="1">
<summary>English · Section 1</summary>

Two lines switch remote execution to the printing backend (`test/test_helper.rb:19-20`), and a small monkey patch routes `run_locally` through the same printer (`:37-45`), plus a stub for `upload!` (`:30-35`). CLI tests then assert on printed command arrays such as `/usr/bin/env .kamal/hooks/pre-deploy` (`test/cli/cli_test_case.rb:43-46`) without touching SSH.

The most valuable fixture is the thread cleanup: requiring sshkit creates a 30-second connection pool with a background eviction thread, which trips over Mocha after teardown when a test stubs global methods. The helper snapshots `Thread.list` before requiring sshkit, swaps in a size-0 pool, and kills any thread spawned in between (`test/test_helper.rb:13-28`). It does not suppress the error — it removes the hidden global state, and the comment explains mechanism, symptom, and reason.

</details>

## 二、夹具与两类「会自己失败的测试」

### 1. 精确 argv/env 桩：把安全不变量写成测试

`SecretAdapterTestCase#stub_command` 不是普通的 `any_instance.stubs(:capture_command)`，
它对调用参数做了**精确匹配**：

```ruby
# test/test_helper.rb:160-165
# Commands run via capture_command must match argv and env exactly, so a credential
# can only be expected in env and an unexpected shell or argv form fails the stub.
def stub_command(*argv, env: {}, succeed: true)
  Kamal::Secrets::Adapters::Base.any_instance.stubs(:capture_command) \
    .with { |*args, **options| args == argv && options == { env: env } && (succeed ? `true` : `false`) }
end
```

于是 1Password 的测试里写 `stub_command("op", "item", "get", ..., env: { ... })`，
只要实现把 session 从 env 挪回 `--session` 参数，测试就失败——**这是用测试守住设计决定**。
基础适配器测试更直接：`capture_command` 必须不经 shell 执行 argv（`test/secrets/base_adapter_test.rb:4-11`
传入 `"$HOME;`id`"` 这种带元字符的参数，断言输出原样保留）。

### 2. 真 shell 往返：回归测试复现事故

`escape_shell_value` 的测试不止检查期望字符串，还有一条真调 `/bin/sh` 的往返：

```ruby
# test/utils_test.rb:65-73
test "escape_shell_value round trips through the shell" do
  skip "requires a POSIX shell" unless File.executable?("/bin/sh")

  [ '#{x}', '#@x', '#$x', "a#b", '\\#{x}', '\\\\#@x', '##{x}', 'pa#{ss}w#$rd' ].each do |value|
    output, error, status = Open3.capture3("/bin/sh", "-c", "printf %s #{Kamal::Utils.escape_shell_value(value)}")
    assert_predicate status, :success?, "shell failed for #{value.inspect}: #{error}"
    assert_equal value, output, "round trip failed for #{value.inspect}"
  end
end
```

这些输入不是随便造的例子：`#{x}` 正是最近一次修 bug 的原因（`b3a204cd` "Stop escaping # before {, $ and @ in shell values"，
后续 `f8786d3c`/`0dd0b36d` 补测试）。修完 bug 把事故输入原样留在测试集里，是最便宜的回归保险。

### 3. 其余几个小工具

- **测试名用循环生成**：`%i[ service image registry ].each { |key| test "#{key} config required" }`
  （`test/configuration_test.rb:30-42`），少写重复代码，失败信息仍带键名；
- **46 个配置 fixture**（`test/fixtures/deploy_*.yml`）把「配置 × 特性」组合当数据测；
- **CLI 测试重置全局常量**（`test/cli/cli_test_case.rb:4-10`），`with_argv` 临时改 `ARGV` 再还原
  （`test/cli/cli_test_case.rb:48-54`）；
- **行号过滤**：`extend Rails::LineFiltering`（`test/test_helper.rb:59-62`）配合
  `bin/test` 里的 `require "rails/plugin/test"`，可以跑 `bin/test test/utils_test.rb:65`。

<details markdown="1">
<summary>English · Section 2</summary>

`SecretAdapterTestCase#stub_command` matches the exact argv and env of `capture_command` (`test/test_helper.rb:160-165`), turning a design decision into a test: if an implementation moves a credential from env back onto the command line, the stub fails. The base-adapter test directly checks that argv is executed without a shell, feeding values like `"$HOME;`id`"` and expecting them verbatim (`test/secrets/base_adapter_test.rb:4-11`).

Shell escaping gets a real round trip through `/bin/sh` (`test/utils_test.rb:65-73`) over the exact inputs from a recent bug (`b3a204cd`, followed by `f8786d3c` and `0dd0b36d`). Elsewhere: loop-generated test names (`test/configuration_test.rb:30-42`), 46 `deploy_*.yml` config fixtures, a reset of the `KAMAL` constant (`test/cli/cli_test_case.rb:4-10`), `with_argv` save/restore (`test/cli/cli_test_case.rb:48-54`), and `Rails::LineFiltering` (`test/test_helper.rb:59-62`) with `bin/test` requiring `rails/plugin/test` so `bin/test path:line` works.

</details>

## 三、集成机房：真的 SSH、真的 Docker、可并行

`test/integration/docker-compose.yml` 定义了九个服务（其中 `shared` 负责初始化共享卷），角色分得很清楚：

| 服务 | 作用 | 关键配置 |
| --- | --- | --- |
| `deployer` | 跑 `kamal` 命令的容器 | `privileged: true`，挂载仓库与共享卷（`:17-30`） |
| `registry` | 本地 TLS registry | 监听 4443，证书来自共享卷（`:32-44`） |
| `hub-cache` | Docker Hub 拉取缓存 | `registry:3` + `REGISTRY_PROXY_REMOTEURL`（`:46-65`） |
| `vm1`/`vm2`/`vm3` | 三台目标机（docker-in-docker） | `privileged: true`，各挂共享卷，vm1 暴露 443（`:67-97`） |
| `otel_collector` | 收部署日志 | 共享 `otel` 卷（`test/integration/docker-compose.yml:99-103`） |
| `load_balancer` | 入口，暴露 80/443 | 依赖三台 VM（`test/integration/docker-compose.yml:105-113`） |

`hub-cache` 的注释值得整段读：它的存在是因为 Docker Hub 匿名拉取限额按 IP 算，
CI 与本地反复拉基础镜像会打满；所以机房自带一个 pull-through cache，四台内层 docker daemon
都把 `registry-mirrors` 指向它。本地跑时还会复用你机器上已有的 `docker login` 凭据
（`test/integration/integration_test.rb:52-63`），CI 里则读 `DOCKERHUB_TOKEN`。

两条防冲突设计：

```ruby
# test/integration/integration_test.rb:8-11
# Stable per-worktree Compose project name: the same across repeated runs in a given
# worktree (so `down` still tears down the right stack), but unique across worktrees
# so two suites can run concurrently without clashing on container/network/volume names.
COMPOSE_PROJECT = "kamal-test-#{Digest::SHA256.hexdigest(File.expand_path("../..", __dir__))[0, 8]}"
```

- **每工作区一个 Compose 项目名**：`git worktree` 里并行跑两套测试不会撞容器名与网络名；
- **端口全部用临时端口**：`docker compose port load_balancer 80` 查实际映射（`:20-23`、`test/integration/integration_test.rb:84-89`），
  不再写死 8080；
- **起栈失败重试一次**（`compose_up_with_retry`，`test/integration/integration_test.rb:185-194`），镜像只构建一次（`$IMAGES_BUILT`，`test/integration/integration_test.rb:196-200`）；
- **失败时把六个容器的日志全打出来**，前提是 `DEBUG_CONTAINER_LOGS=1`（`test/integration/integration_test.rb:27-36`）；
- **teardown 永远 `down -t 0`**，不留孤儿容器。

测试本身是场景式的：`test/integration/app_test.rb` 走完 `deploy → stop → start → boot → logs → images →
containers → exec（含 --raw 管道 md5 校验）→ maintenance → live → remove`，并断言每一步的 HTTP 状态码和
容器名；`main_test.rb` 覆盖 `deploy → redeploy → rollback` 与 hooks 顺序。这些都是单元测试很难替代的。

<details markdown="1">
<summary>English · Section 3</summary>

`test/integration/docker-compose.yml` runs nine services (including a `shared` volume initialiser): a privileged `deployer` running `kamal` (`:17-30`), a local TLS `registry` on 4443 (`:32-44`), a `hub-cache` pull-through cache (`:46-65`, whose comment explains Docker Hub's per-IP anonymous pull limit and points every inner daemon's `registry-mirrors` at it), three privileged `vm1..vm3` docker-in-docker targets (`:67-97`), an `otel_collector` (`test/integration/docker-compose.yml:99-103`), and a `load_balancer` exposing 80/443 (`test/integration/docker-compose.yml:105-113`).

Collision avoidance: a per-worktree hashed `COMPOSE_PROJECT_NAME` so parallel worktrees do not clash (`test/integration/integration_test.rb:8-11`), ephemeral host ports discovered through `docker compose port` (`:20-23`, `test/integration/integration_test.rb:84-89`), one retry of `compose up` (`test/integration/integration_test.rb:185-194`) with images built once (`test/integration/integration_test.rb:196-200`), container logs dumped on failure under `DEBUG_CONTAINER_LOGS` (`test/integration/integration_test.rb:27-36`), and unconditional `down -t 0` in teardown. Local runs reuse the developer's existing Docker Hub login (`:52-63`); CI uses `DOCKERHUB_TOKEN`.

The tests are scenarios: `app_test.rb` walks deploy → stop → start → boot → logs → images → containers → exec (including an md5 pipe check with `--raw`) → maintenance → live → remove, asserting HTTP codes and container names; `main_test.rb` covers deploy → redeploy → rollback and hook ordering.

</details>

## 四、依赖治理：多 Gemfile 矩阵 + 删 lockfile + 测未来 Ruby

Gemspec 的每个约束都有理由：

```ruby
# kamal.gemspec:14-26（节选）
spec.add_dependency "activesupport", ">= 7.0"
spec.add_dependency "sshkit", ">= 1.23.0", "< 2.0"
spec.add_dependency "net-ssh", ">= 7.3", "< 9.0"
# Floors, so Bundler can't satisfy net-ssh 8 by downgrading these to ancient releases without an upper bound
spec.add_dependency "net-scp", ">= 4.1", "< 5.0"
spec.add_dependency "net-sftp", ">= 4.0", "< 5.0"
spec.add_dependency "thor", "~> 1.3"
spec.add_dependency "dotenv", "~> 3.1"
spec.add_dependency "zeitwerk", ">= 2.6.18", "< 3.0"
spec.add_dependency "ed25519", "~> 1.4" # Only needed by net-ssh 7, drop with the net-ssh < 8 support
...
```

那条 `net-scp`/`net-sftp` 下限注释来自一次真实的依赖解析问题：放宽 `net-ssh < 9` 之后，Bundler
可以通过把 `net-scp` 降级到远古版本来满足约束，所以给它们补了下限和上限。`ed25519` 的注释说明它是
net-ssh 7 专用，等 `net-ssh < 8` 支持删掉就可以一起删。

为了真的测到两条次要依赖线，仓库里有两个额外 Gemfile：

```ruby
# gemfiles/net_ssh_7.gemfile:1-7
# Kamal still supports net-ssh 7, and only this Gemfile exercises its code paths
source "https://rubygems.org"
git_source(:github) { |repo| "https://github.com/#{repo}.git" }

gem "net-ssh", "~> 7.3"

gemspec path: "../"
```

`gemfiles/rails_edge.gemfile:1-9` 则直接指向 GitHub 上 Rails 的 `main`，用来提前发现自己
对 ActiveSupport 的用法踩到下一个版本。CI 的测试矩阵把它们拼起来：

```yaml
# .github/workflows/ci.yml:50-63
ruby-version:
  - "3.2"
  - "3.3"
  - "3.4"
  - "4.0"
gemfile:
  - Gemfile
  - gemfiles/rails_edge.gemfile
exclude:
  - ruby-version: "3.2"
    gemfile: gemfiles/rails_edge.gemfile
include:
  - ruby-version: "3.4"
    gemfile: gemfiles/net_ssh_7.gemfile
```

三个容易被忽略的细节（`.github/workflows/ci.yml:73-101`）：

1. **解析前删 `Gemfile.lock`**（`.github/workflows/ci.yml:73-74`）：矩阵要测的是「新解析」，不是「锁文件里的旧版本」；
2. **`BUNDLE_GEMFILE` 用绝对路径**（`.github/workflows/ci.yml:67`）：`ruby/setup-ruby` 的 `bundler-cache` 按它缓存；
3. **Ruby 3.4 上开 `--enable=frozen-string-literal`**（`.github/workflows/ci.yml:98-101`）：在语言强制之前先把自己代码里的
   字符串可变问题找出来；用 `startsWith(matrix.ruby-version, '3.4.')` 而不是 `==`，为 3.4.x 补丁版本留余地。

<details markdown="1">
<summary>English · Section 4</summary>

Every gemspec constraint has a reason (`kamal.gemspec:14-26`); the `net-scp`/`net-sftp` floors carry a comment explaining that after loosening `net-ssh < 9`, Bundler could otherwise satisfy constraints by downgrading them to ancient releases, and `ed25519` is annotated as net-ssh 7-only.

Two extra Gemfiles exercise secondary dependency lines: `gemfiles/net_ssh_7.gemfile:1-7` (with a comment saying only this Gemfile exercises those code paths) and `gemfiles/rails_edge.gemfile:1-9` (Rails `main`). The CI matrix combines Ruby 3.2/3.3/3.4/4.0 with {`Gemfile`, `rails_edge`}, excludes 3.2+edge, includes 3.4+`net_ssh_7` (`.github/workflows/ci.yml:46-64`), and does three subtle things at `.github/workflows/ci.yml:73-101`: deletes `Gemfile.lock` so the matrix tests fresh resolution, uses an absolute `BUNDLE_GEMFILE` for `bundler-cache`, and enables `--enable=frozen-string-literal` on Ruby 3.4 using `startsWith(..., '3.4.')` so patch versions keep matching.

</details>

## 五、CI 的三个 job 与供应链细节

`ci.yml` 的 job 是分开的：

| job | 做什么 | 关键配置 |
| --- | --- | --- |
| `rubocop` | 代码风格 | `BUNDLE_ONLY: rubocop`（`.github/workflows/ci.yml:13-29`） |
| `lint-actions` | 审计工作流本身 | `rhysd/actionlint` + `zizmorcore/zizmor-action`（`.github/workflows/ci.yml:30-45`） |
| `tests` | 矩阵 + Docker 机房 | `fail-fast: false`，overlay2 配置（`.github/workflows/ci.yml:46-107`） |

`rubocop` 单独 job 并用 `BUNDLE_ONLY=rubocop`，是因为 `rubocop-rails-omakase` 只在 `Gemfile` 的
`:rubocop` 组里（`Gemfile:6-8`），不想让它进运行时 bundle；`.rubocop.yml` 只有两行：

```yaml
# .rubocop.yml:1-2
inherit_gem:
  rubocop-rails-omakase: rubocop.yml
```

omakase 意味着「不讨论风格」，仓库里 `rubocop:disable` 数量为 0（`grep -rn 'rubocop:disable' lib test`
无输出）——风格问题修掉，而不是注释掉。

工作流安全上三件事值得抄：

- **顶层 `permissions: contents: read`**，发布工作流顶层 `permissions: {}` 再按 job 授予（`.github/workflows/ci.yml:9-10`、
  `.github/workflows/docker-publish.yml:13-20`）；
- **所有 action 钉 40 位 SHA**，后面跟版本注释（`.github/workflows/ci.yml:20`），
  并全部带 `persist-credentials: false`（`.github/workflows/ci.yml:22`）；
- **依赖更新成组、每周一次、带 10 天 cooldown**（`.github/dependabot.yml:1-23`），
  不在上游发布后的几小时内自动跟。

`tests` job 里还有两个「被 GitHub runner 坑过」的痕迹：Docker 数据根目录换到 `/mnt/docker` 并用 overlay2
（`.github/workflows/ci.yml:82-96`），以及 `if: always()` 的 `df -h` + `du -sh /mnt/docker`（`.github/workflows/ci.yml:103-107`）——
集成机房要拉四五个镜像、起九台容器，磁盘是实打实的约束。

<details markdown="1">
<summary>English · Section 5</summary>

Three CI jobs: `rubocop` with `BUNDLE_ONLY: rubocop` (`.github/workflows/ci.yml:13-29`) because `rubocop-rails-omakase` lives only in the Gemfile's `:rubocop` group (`Gemfile:6-8`) and `.rubocop.yml` is two lines (`inherit_gem: rubocop-rails-omakase`); `lint-actions` running actionlint and zizmor (`.github/workflows/ci.yml:30-45`); and `tests` with `fail-fast: false` and the Docker setup (`.github/workflows/ci.yml:46-107`). There are zero `rubocop:disable` comments in the repo — style is fixed, not silenced.

Workflow hardening: top-level `permissions: contents: read` (`.github/workflows/ci.yml:9-10`) and `permissions: {}` in the publish workflow with per-job grants (`.github/workflows/docker-publish.yml:13-20`); every action pinned to a 40-char SHA with a version comment (`.github/workflows/ci.yml:20`); `persist-credentials: false` on checkouts (`.github/workflows/ci.yml:22`); grouped weekly Dependabot updates with a 10-day cooldown (`.github/dependabot.yml:1-23`).

The test job carries scars from GitHub runners: Docker's data-root moved to `/mnt/docker` with overlay2 (`.github/workflows/ci.yml:82-96`) and an always-run `df -h` / `du -sh /mnt/docker` (`.github/workflows/ci.yml:103-107`), because the compose stack pulls several images and runs nine containers.

</details>

## 六、这套测试的成本与边界

- **集成测试跑在默认 `bin/test` 里**：由于 `bin/test` 只是 `require "rails/plugin/test"`（`bin/test:1-5`），
  它会执行全部 `test/**/*_test.rb`，包含 `test/integration/`。代价是本地跑测试必须有 Docker，
  CI 必须调 Docker 存储驱动；收益是「真的能部署」每次 PR 都验证。
- **测试代码大于库代码**（12,030 对 8,657 行）：这是有意的投资，但它也意味着读代码时先看 `lib/`，
  遇到行为疑问再看 `test/`，测试往往比注释更准确。
- **约 45% 的 `lib/` 提交同时改测试**（1,316 个里 589 个）：不是每条提交都带测试，
  所以 `bin/test` 全绿是合入门槛而不是开发过程中的每一步。

<details markdown="1">
<summary>English · Section 6</summary>

Integration tests live inside the default `bin/test`: `bin/test` only requires `rails/plugin/test` (`bin/test:1-5`), which runs every `test/**/*_test.rb` including `test/integration/`. The cost is a Docker daemon for local test runs and storage-driver tuning in CI; the benefit is that "it really deploys" is verified on every PR. Test code is larger than library code (12,030 vs 8,657 lines) by design. About 45% of `lib/` commits also touch tests (589 of 1,316), so a green suite is a merge gate rather than a step after every edit.

</details>

## 参考

- 仓库：`basecamp/kamal`，对照 commit [`a60ddb0813e0006b872a36f8dc7a6475f3289c64`](https://github.com/basecamp/kamal/tree/a60ddb0813e0006b872a36f8dc7a6475f3289c64)
- 上一篇：[架构约定](/posts/kamal-architecture-and-docs-schema/)
- 下一篇：[安全与发布治理](/posts/kamal-security-release-and-supply-chain/)
- 相关提交：[`b3a204cd`](https://github.com/basecamp/kamal/commit/b3a204cd)（shell 转义）、
  [`f8786d3c`](https://github.com/basecamp/kamal/commit/f8786d3c)（显式 POSIX shell 测试）
- 工作流文件路径以 `.` 开头，不进入下面的自动索引表，固定链接：
  [`.github/workflows/ci.yml`](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/.github/workflows/ci.yml)、
  [`.github/workflows/docker-publish.yml`](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/.github/workflows/docker-publish.yml)、
  [`.github/dependabot.yml`](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/.github/dependabot.yml)

<!-- source-index:begin -->

## 源码索引

对照版本：[`basecamp/kamal@a60ddb0813e0006b872a36f8dc7a6475f3289c64`](https://github.com/basecamp/kamal/tree/a60ddb0813e0006b872a36f8dc7a6475f3289c64)（v2.13.0 之后 1 个提交，2026-12-18）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `test/test_helper.rb` | L11-L28 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/test_helper.rb#L11-L28) |
| `test/test_helper.rb` | L13-L28 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/test_helper.rb#L13-L28) |
| `test/test_helper.rb` | L19-L20 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/test_helper.rb#L19-L20) |
| `test/test_helper.rb` | L30-L35 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/test_helper.rb#L30-L35) |
| `test/test_helper.rb` | L37-L45 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/test_helper.rb#L37-L45) |
| `test/test_helper.rb` | L59-L62 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/test_helper.rb#L59-L62) |
| `test/test_helper.rb` | L160-L165 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/test_helper.rb#L160-L165) |
| `test/utils_test.rb` | L65-L73 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/utils_test.rb#L65-L73) |
| `test/integration/docker-compose.yml` | L17-L97 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/integration/docker-compose.yml#L17-L97) |
| `test/integration/docker-compose.yml` | L99-L103 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/integration/docker-compose.yml#L99-L103) |
| `test/integration/docker-compose.yml` | L105-L113 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/integration/docker-compose.yml#L105-L113) |
| `test/integration/integration_test.rb` | L8-L11 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/integration/integration_test.rb#L8-L11) |
| `test/integration/integration_test.rb` | L8-L25 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/integration/integration_test.rb#L8-L25) |
| `test/integration/integration_test.rb` | L27-L36 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/integration/integration_test.rb#L27-L36) |
| `test/integration/integration_test.rb` | L52-L63 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/integration/integration_test.rb#L52-L63) |
| `test/integration/integration_test.rb` | L84-L89 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/integration/integration_test.rb#L84-L89) |
| `test/integration/integration_test.rb` | L185-L194 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/integration/integration_test.rb#L185-L194) |
| `test/integration/integration_test.rb` | L196-L200 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/integration/integration_test.rb#L196-L200) |
| `test/cli/cli_test_case.rb` | L4-L10 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/cli/cli_test_case.rb#L4-L10) |
| `test/cli/cli_test_case.rb` | L43-L46 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/cli/cli_test_case.rb#L43-L46) |
| `test/cli/cli_test_case.rb` | L48-L54 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/cli/cli_test_case.rb#L48-L54) |
| `test/secrets/base_adapter_test.rb` | L4-L11 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/secrets/base_adapter_test.rb#L4-L11) |
| `test/configuration_test.rb` | L30-L42 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/test/configuration_test.rb#L30-L42) |
| `kamal.gemspec` | L14-L26 | [查看](https://github.com/basecamp/kamal/blob/a60ddb0813e0006b872a36f8dc7a6475f3289c64/kamal.gemspec#L14-L26) |

<!-- source-index:end -->
