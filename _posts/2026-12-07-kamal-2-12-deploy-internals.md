---
title: "Kamal 2.12：`kamal deploy` 到底做了什么，冻结窗口在哪"
date: 2026-12-07 11:00:00 +0800
categories: [rails-talks, deployment]
tags: [rails-talks, railsworld, kamal, docker, deployment, zero-downtime]
description: >-
  对着 kamal v2.12.0 的源码走一遍 `kamal deploy`：构建与推送在锁外，代理启动、滚动替换、健康检查、清理在锁内；
  新容器先注册到 kamal-proxy 再停旧容器，readiness_delay 默认 7 秒、deploy_timeout 默认 30 秒；
  回滚只能回到还留着的容器，而 prune 只留 5 个。
---

> 本栏目第 3 篇 · 素材：[Kamal Deep Dive](https://www.youtube.com/watch?v=CsWQD81i5-c)，Rails World 2026，Josef Strzibny，28:07。
> 专栏导航：[Rails World 精读](/learning/rails-talks/)。
> 源码：`basecamp/kamal` 标签 `v2.12.0`，commit `bdefb8945a`。

`kamal deploy` 只有一条命令，但它里面藏着一次分布式变更：构建镜像、把镜像推到服务器、用新容器替换旧容器、在此期间保证有人还在接流量、失败要能退回去。这套动作的顺序和边界决定了你在生产上会遇到什么——为什么有时候旧容器还在跑、为什么两个 CI 同时部署不会互相踩、为什么回滚偶尔会失败。

这篇对着 `v2.12.0` 把这条链路走完。概念讲不清的地方都给了行号，方便你对着自己装的版本看。

## TL;DR

- **步骤是硬编码的，不是可编排的**：`deploy` 就是一个 Thor 方法，按顺序 `invoke` 七个动作（`lib/kamal/cli/main.rb:21-53`）。没有 steps 数组，所以想改顺序只能改代码或拆命令。
- **构建/推送在锁外，其余在锁内**（`lib/kamal/cli/main.rb:27-34`）：两个部署可以同时构建镜像，但同一时刻只有一个能改服务器状态。
- **切换顺序是"先注册代理、再停旧容器"**：新容器起来后立刻 `kamal-proxy deploy --target=<container_id>`（`lib/kamal/cli/app/boot.rb:52-60`），健康检查通过后才停旧的（`:70-74`）。
- **回滚受 `retain_containers` 限制**：默认只留 5 个容器，`kamal rollback <旧版本>` 在容器已被 prune 之后会失败（`lib/kamal/cli/main.rb:264-282`、`lib/kamal/configuration.rb:216-218`）。

<details markdown="1">
<summary>English · TL;DR</summary>

- **The step list is hard-coded**, not declarative: `deploy` is a Thor method invoking seven actions in order (`lib/kamal/cli/main.rb:21-53`). No steps array exists, so reordering means changing code.
- **Build and push happen outside the lock, everything else inside** (`:27-34`): two deploys can build concurrently, but only one mutates server state at a time.
- **The switch is "register with the proxy, then stop the old container"**: `kamal-proxy deploy --target=<container_id>` right after boot (`lib/kamal/cli/app/boot.rb:52-60`), and the old container stops only after the new one is healthy (`:70-74`).
- **Rollback is bounded by `retain_containers`** (default 5), so `kamal rollback <old>` fails once the container has been pruned (`lib/kamal/cli/main.rb:264-282`, `lib/kamal/configuration.rb:216-218`).

</details>

## 一、七个步骤与锁的边界

`deploy` 的骨架很短，值得整段读：

```ruby
# lib/kamal/cli/main.rb:21-53（节选）
def deploy(boot_accessories: false)
  modify do
    runtime = print_runtime do
      invoke_options = deploy_options

      if options[:skip_push]
        invoke "kamal:cli:build:pull", [], invoke_options
      else
        invoke "kamal:cli:build:deliver", [], invoke_options
      end

      modify(lock: true) do
        run_hook "pre-deploy", secrets: true
        invoke "kamal:cli:proxy:boot", [], invoke_options
        invoke "kamal:cli:accessory:boot", [ "all" ], invoke_options if boot_accessories
        invoke "kamal:cli:app:stale_containers", [], invoke_options.merge(stop: true)
        invoke "kamal:cli:app:boot", [], invoke_options
        invoke "kamal:cli:prune:all", [], invoke_options
      end
    end
    run_hook "post-deploy", secrets: true, runtime: runtime.round.to_s
  end
end
```

| 顺序 | 动作 | 在锁内？ |
| --- | --- | --- |
| 1 | `build:deliver`（或 `--skip-push` 时 `build:pull`） | 否 |
| 2 | `pre-deploy` hook（带 secrets，迁移一般放这儿） | 是 |
| 3 | `proxy:boot` | 是 |
| 4 | `accessory:boot`（仅 `--boot-accessories`） | 是 |
| 5 | `app:stale_containers --stop` | 是 |
| 6 | `app:boot` | 是 |
| 7 | `prune:all` | 是 |
| 8 | `post-deploy` hook | 否（在锁外） |

两个结论可以直接用在 CI 上：**镜像构建可以并发**（锁只保护服务器状态），**迁移必须在锁内**（`pre-deploy` hook 在锁里，早于新容器启动）。`post-deploy` 在锁外，所以它失败不会留下锁，但也不会回滚任何东西。

<details markdown="1">
<summary>English · Section 1</summary>

The deploy skeleton is short and explicit: build/push (outside the lock), then inside `modify(lock: true)`: pre-deploy hook → proxy boot → optional accessory boot → stop stale containers → app boot → prune. The post-deploy hook runs after the lock is released. Two operational consequences: image builds may run concurrently, and migrations belong in the `pre-deploy` hook because it is inside the lock and before new containers start.

</details>

## 二、滚动替换：谁先接流量，旧容器什么时候停

`app:boot` 先做准备（错误页、assets、SSL 证书），然后按主机分组启动，用一个 barrier 让"第一个健康的主角色容器"给其它角色放行（`lib/kamal/cli/app.rb:3-40`）。真正的替换在 `App::Boot#run`：

```ruby
# lib/kamal/cli/app/boot.rb:14-31
def run
  old_version = old_version_renamed_if_clashing

  wait_at_barrier if queuer?

  begin
    start_new_version
  rescue => e
    close_barrier if gatekeeper?
    stop_new_version
    raise
  end

  release_barrier if gatekeeper?

  if old_version
    stop_old_version(old_version)
  end
end
```

三个细节值得注意：

1. **同版本重复部署不会撞名**：如果本机已有同版本容器，先改名成 `<version>_replaced_<hex>`（`lib/kamal/cli/app/boot.rb:36-44`）。这就是为什么连续两次部署同一 commit 不会报容器已存在。
2. **新容器先加入代理，再停旧容器**：

```ruby
# lib/kamal/cli/app/boot.rb:52-60（节选）
execute *app.run(hostname: hostname)
if running_proxy?
  endpoint = capture_with_info(*app.container_id_for_version(version)).strip
  execute *app.deploy(target: endpoint)
else
  Kamal::Cli::Healthcheck::Poller.wait_for_healthy { capture_with_info(*app.status(version: version)) }
end
```

`app.deploy(target:)` 实际执行的是 `docker exec kamal-proxy kamal-proxy deploy <prefix> --target=<target>`（`lib/kamal/commands/app/proxy.rb:4-6`、`:29-31`）。也就是说**流量切换由代理决定，不由 Kamal 决定**；Kamal 只告诉代理"把新容器挂上来"。
3. **失败时只回滚新容器**：`stop_new_version` 停掉刚起的那个，旧容器继续跑（`lib/kamal/cli/app/boot.rb:62-68`）。这是"零停机"的实际保障。

<details markdown="1">
<summary>English · Section 2</summary>

`App::Boot#run` gives the exact ordering: rename a clashing same-version container, wait at the barrier unless you are the gatekeeper, start the new container, register it with `kamal-proxy deploy --target=<container_id>` (or poll health directly when no proxy), release the barrier, then stop the old container — and on failure stop only the new one, so the old keeps serving (`lib/kamal/cli/app/boot.rb:14-74`, `lib/kamal/commands/app/proxy.rb:4-6`). Traffic switching is the proxy's decision; Kamal only attaches the target.

</details>

## 三、健康检查：`running` 就够了，`healthy` 是加分

健康检查不是"curl 你的 `/up`"——那是你镜像里的 `HEALTHCHECK` 该做的事。Kamal 看的是**容器的状态字段**：

```ruby
# lib/kamal/cli/healthcheck/poller.rb:4-25（节选）
def wait_for_healthy(&block)
  attempt = 1
  timeout_at = Time.now + KAMAL.config.deploy_timeout
  readiness_delay = KAMAL.config.readiness_delay

  status = block.call

  if status == "running"
    if readiness_delay > 0
      sleep readiness_delay
      status = block.call
    end
  end

  unless %w[ running healthy ].include?(status)
    raise Kamal::Cli::Healthcheck::Error, "container not ready after #{KAMAL.config.deploy_timeout} seconds (#{status})"
  end
```

逻辑是：拿到状态，如果是 `running` 就**睡满 readiness 延迟再复查一次**，最终只接受 `running` 或 `healthy`。默认 `readiness_delay` 7 秒、`deploy_timeout` 30 秒（`lib/kamal/configuration.rb:232-238`）——注意 `deploy_timeout` 是**总预算**，不是单次等待，所以 readiness 延迟加上重试必须落在 30 秒内。

这里有个容易踩的点：官方示例配置里写的是 `readiness_delay: 4`、`deploy_timeout: 10`（`lib/kamal/configuration/docs/configuration.yml:152-157`），跟代码默认值 7/30 不一样。**没有显式配置时用 7/30**；照抄示例会得到更紧的超时。应用启动要 20 秒的，不调 `deploy_timeout` 就一定失败。

<details markdown="1">
<summary>English · Section 3</summary>

Kamal doesn't curl your app; it reads the container's status. `running` triggers a sleep of `readiness_delay` and a re-check; only `running` or `healthy` pass, and `deploy_timeout` is the **total budget** (`lib/kamal/cli/healthcheck/poller.rb:4-25`). Defaults are 7s / 30s (`lib/kamal/configuration.rb:232-238`), while the documentation example shows 4/10 (`configuration/docs/configuration.yml:152-157`) — copying the example tightens your timeouts.

</details>

## 四、锁：目录，不是文件

锁是一个远端目录，名字带服务名和 destination：

```ruby
# lib/kamal/commands/lock.rb:47-51
def lock_dir
  dir_name = [ "lock", config.service, config.destination ].compact.join("-")

  File.join(config.run_directory, dir_name)
end
```

`run_directory` 默认 `.kamal`（`lib/kamal/configuration.rb:248-250`），所以真实的锁路径是 `.kamal/lock-<service>`，多 destination 时是 `.kamal/lock-<service>-<destination>`，里面还有一个 `details` 文件记录持有者。用 `kamal lock status` 查，而不是去 `ls .kamal/lock`。

<details markdown="1">
<summary>English · Section 4</summary>

The lock is a directory named `.kamal/lock-<service>[-<destination>]` with a `details` file inside (`lib/kamal/commands/lock.rb:47-51`, `lib/kamal/configuration.rb:248-250`). Use `kamal lock status`; probing `.kamal/lock` will never find it.

</details>

## 五、回滚的边界不是"上一个版本"

`kamal rollback` 的语义是"把已经存在的容器重新启动并接回流量"，所以它**要求那个版本的容器还在机器上**：

```ruby
# lib/kamal/cli/main.rb:264-282（节选）
def container_available?(version)
  on(KAMAL.app_hosts) do
    KAMAL.roles_on(host).each do |role|
      container_id = capture_with_info(*KAMAL.app(role: role, host: host).container_id_for_version(version))
      raise "Container not found" unless container_id.present?
    end
  end
  true
rescue ...
  return false
end
```

而每次部署结束都会 `prune:all`，只保留 `retain_containers`（默认 5）个应用容器（`lib/kamal/configuration.rb:216-218`）。结论：**默认只有 5 层回滚深度**，而且回滚不会重新构建镜像。如果你的发布需要回退到一周前，`retain_containers` 得比 5 大，或者干脆准备"重新部署旧 tag"的路径。另外 `latest` 标签是可变的，不要靠它做版本识别。

<details markdown="1">
<summary>English · Section 5</summary>

`kamal rollback` only re-boots a container that still exists on the hosts (`lib/kamal/cli/main.rb:264-282`), and every deploy prunes down to `retain_containers` (default 5, `lib/kamal/configuration.rb:216-218`). So the default rollback depth is five deploys, rollback never rebuilds, and the mutable `latest` tag is not a version identifier.

</details>

## 六、要做什么

| 场景 | 动作 |
| --- | --- |
| 应用启动慢（> 30 秒） | 显式设 `deploy_timeout`，别用示例里的 10 |
| 用 readiness_delay 当"预热" | 它只是睡一觉再查一次容器状态，不验证你的 `/up`——预热逻辑写在镜像的 `HEALTHCHECK` 或启动脚本里 |
| 长请求被拦腰截断 | 看 `drain_timeout`（默认 30 秒，`lib/kamal/configuration.rb:240-242`），它决定代理等多久再断开旧容器 |
| 迁移 | 放 `pre-deploy` hook（锁内、早于新容器），不要放 `post-deploy` |
| 两个 CI 并行部署 | 构建阶段真正并行，服务器阶段串行；同版本重复部署会改名而不是失败 |
| 需要深回滚 | 调大 `retain_containers`，并把"重部署旧 tag"当成正式路径 |
| 排查"没切换" | 先看 `kamal-proxy` 的 `deploy` 是否执行成功，再看健康检查状态字符串 |

<details markdown="1">
<summary>English · What to do</summary>

| Situation | Action |
| --- | --- |
| Slow boot (> 30s) | Set `deploy_timeout` explicitly; don't copy the 10s example |
| Using readiness_delay as warm-up | It only sleeps and re-checks container status — put warm-up in the image's `HEALTHCHECK` or entrypoint |
| Long requests cut off | Tune `drain_timeout` (default 30s, `lib/kamal/configuration.rb:240-242`) |
| Migrations | `pre-deploy` hook, inside the lock and before new containers |
| Two CI deploys at once | Builds truly run in parallel, server mutation serialises; re-deploying the same version renames rather than fails |
| Deep rollback | Raise `retain_containers` and treat redeploying an old tag as the real path |
| "It didn't switch" | Check the proxy `deploy` call, then the health status string |

</details>

## 参考

- [Kamal Deep Dive](https://www.youtube.com/watch?v=CsWQD81i5-c)，Rails World 2026，Josef Strzibny
- 源码：`basecamp/kamal` `v2.12.0`，commit `bdefb8945a`
- 元数据登记：`_data/rails_talks.yml`；字幕归档路径 `talks/2026/CsWQD81i5-c.md`（`ruby tools/rails_talks.rb fetch --id CsWQD81i5-c` 生成）

<!-- source-index:begin -->

## 源码索引

对照版本：[`basecamp/kamal@bdefb8945ad61751b36d53f789df8c69cf3d0fbb`](https://github.com/basecamp/kamal/tree/bdefb8945ad61751b36d53f789df8c69cf3d0fbb)（kamal v2.12.0）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `lib/kamal/cli/main.rb` | L21-L53 | [查看](https://github.com/basecamp/kamal/blob/bdefb8945ad61751b36d53f789df8c69cf3d0fbb/lib/kamal/cli/main.rb#L21-L53) |
| `lib/kamal/cli/main.rb` | L27-L34 | [查看](https://github.com/basecamp/kamal/blob/bdefb8945ad61751b36d53f789df8c69cf3d0fbb/lib/kamal/cli/main.rb#L27-L34) |
| `lib/kamal/cli/main.rb` | L264-L282 | [查看](https://github.com/basecamp/kamal/blob/bdefb8945ad61751b36d53f789df8c69cf3d0fbb/lib/kamal/cli/main.rb#L264-L282) |
| `lib/kamal/cli/app/boot.rb` | L14-L74 | [查看](https://github.com/basecamp/kamal/blob/bdefb8945ad61751b36d53f789df8c69cf3d0fbb/lib/kamal/cli/app/boot.rb#L14-L74) |
| `lib/kamal/cli/app/boot.rb` | L36-L44 | [查看](https://github.com/basecamp/kamal/blob/bdefb8945ad61751b36d53f789df8c69cf3d0fbb/lib/kamal/cli/app/boot.rb#L36-L44) |
| `lib/kamal/cli/app/boot.rb` | L52-L60 | [查看](https://github.com/basecamp/kamal/blob/bdefb8945ad61751b36d53f789df8c69cf3d0fbb/lib/kamal/cli/app/boot.rb#L52-L60) |
| `lib/kamal/cli/app/boot.rb` | L62-L68 | [查看](https://github.com/basecamp/kamal/blob/bdefb8945ad61751b36d53f789df8c69cf3d0fbb/lib/kamal/cli/app/boot.rb#L62-L68) |
| `lib/kamal/configuration.rb` | L216-L218 | [查看](https://github.com/basecamp/kamal/blob/bdefb8945ad61751b36d53f789df8c69cf3d0fbb/lib/kamal/configuration.rb#L216-L218) |
| `lib/kamal/configuration.rb` | L232-L238 | [查看](https://github.com/basecamp/kamal/blob/bdefb8945ad61751b36d53f789df8c69cf3d0fbb/lib/kamal/configuration.rb#L232-L238) |
| `lib/kamal/configuration.rb` | L240-L242 | [查看](https://github.com/basecamp/kamal/blob/bdefb8945ad61751b36d53f789df8c69cf3d0fbb/lib/kamal/configuration.rb#L240-L242) |
| `lib/kamal/configuration.rb` | L248-L250 | [查看](https://github.com/basecamp/kamal/blob/bdefb8945ad61751b36d53f789df8c69cf3d0fbb/lib/kamal/configuration.rb#L248-L250) |
| `lib/kamal/cli/app.rb` | L3-L40 | [查看](https://github.com/basecamp/kamal/blob/bdefb8945ad61751b36d53f789df8c69cf3d0fbb/lib/kamal/cli/app.rb#L3-L40) |
| `lib/kamal/commands/app/proxy.rb` | L4-L6 | [查看](https://github.com/basecamp/kamal/blob/bdefb8945ad61751b36d53f789df8c69cf3d0fbb/lib/kamal/commands/app/proxy.rb#L4-L6) |
| `lib/kamal/configuration/docs/configuration.yml` | L152-L157 | [查看](https://github.com/basecamp/kamal/blob/bdefb8945ad61751b36d53f789df8c69cf3d0fbb/lib/kamal/configuration/docs/configuration.yml#L152-L157) |
| `lib/kamal/cli/healthcheck/poller.rb` | L4-L25 | [查看](https://github.com/basecamp/kamal/blob/bdefb8945ad61751b36d53f789df8c69cf3d0fbb/lib/kamal/cli/healthcheck/poller.rb#L4-L25) |
| `configuration/docs/configuration.yml` | L152-L157 | [查看](https://github.com/basecamp/kamal/blob/bdefb8945ad61751b36d53f789df8c69cf3d0fbb/configuration/docs/configuration.yml#L152-L157) |
| `lib/kamal/commands/lock.rb` | L47-L51 | [查看](https://github.com/basecamp/kamal/blob/bdefb8945ad61751b36d53f789df8c69cf3d0fbb/lib/kamal/commands/lock.rb#L47-L51) |

<!-- source-index:end -->
