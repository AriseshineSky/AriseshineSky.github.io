---
title: "Sidekiq 运维：信号、部署窗口与可观测性"
date: 2026-12-09 02:00:00 +0800
categories: [sidekiq, operations]
tags: [sidekiq, operations, deployment, signals, monitoring]
description: >-
  TSTP 只是 quiet，TERM 才是退出；默认 25 秒的超时会把没跑完的作业推回 Redis。
  把部署窗口、Kubernetes/Heroku 的差异、Web UI 的生产暴露、Stats/Prometheus/StatsD 三条观测线，
  以及 Enterprise rolling restart 为什么能做到不杀作业讲清楚。钉 8.1.8。
---

> 本栏目第 7 篇 · 素材：[Signals](https://github.com/sidekiq/sidekiq/wiki/Signals)、[Deployment](https://github.com/sidekiq/sidekiq/wiki/Deployment)、[Monitoring](https://github.com/sidekiq/sidekiq/wiki/Monitoring)、[Metrics](https://github.com/sidekiq/sidekiq/wiki/Metrics)、[Logging](https://github.com/sidekiq/sidekiq/wiki/Logging)、[Kubernetes](https://github.com/sidekiq/sidekiq/wiki/Kubernetes)、[Heroku](https://github.com/sidekiq/sidekiq/wiki/Heroku)、[Ent Rolling Restarts](https://github.com/sidekiq/sidekiq/wiki/Ent-Rolling-Restarts)、[Ent Leader Election](https://github.com/sidekiq/sidekiq/wiki/Ent-Leader-Election)、[Pro Metrics](https://github.com/sidekiq/sidekiq/wiki/Pro-Metrics)、[API](https://github.com/sidekiq/sidekiq/wiki/API)，Sidekiq wiki（访问日期 2026-12-08，wiki commit `28cef14`）。
> 专栏导航：[Sidekiq 从入门到精通](/learning/sidekiq/)。

Sidekiq 的运维文档只有一句核心：TSTP 早发，TERM 晚发。这句话底下压着三层机制：信号只在 trap 里往 `IO.pipe` 写一个字符串，主线程读出来再分派；`ProcessSet#quiet!` 这类 API 连 pipe 都不走，往 Redis 的 `<identity>-signals` 里 `LPUSH`，等心跳 `RPOP` 回来再 `Process.kill` 自己；TERM 之后是 `-t` 秒宽限，到点先 `bulk_requeue` 把作业推回 Redis，再杀线程。平台超时（Kubernetes 的 `terminationGracePeriodSeconds`、Heroku 的 30 秒）又压在这层宽限上面，配错就是作业重跑或直接丢。

下面按"发下去会发生什么"组织：一张信号表、一个部署窗口、六个生命周期钩子、三条观测线（外加 Prometheus 与 StatsD 的真实位置）、`-v` 与 TTIN 的调试路径，最后是 Pro/Ent 的 rolling restart 和 leader election 为什么是另一套东西。行号按 `gem unpack sidekiq-8.1.8` 的 `lib/sidekiq/` 写成完整路径，文末把它们钉到 v8.1.8 的 permalink。

## TL;DR

- TTIN 打全部线程的 backtrace（`lib/sidekiq/cli.rb:203`），TSTP 只 quiet（`lib/sidekiq/cli.rb:199`），TERM 才退出（`lib/sidekiq/cli.rb:198`）；默认宽限 25 秒（`lib/sidekiq/config.rb:16`），到点先 `bulk_requeue` 再杀线程（`lib/sidekiq/manager.rb:107`、`lib/sidekiq/manager.rb:111`）。
- USR1 在 5.0 之前是 quiet，8.1.8 不再注册；USR2 只在 `Sidekiq.pro?` 为真且非 JRuby 时 trap（`lib/sidekiq/cli.rb:53`），OSS 上 `kill -USR2` 只会得到一句 "No USR2 signal handler registered"（`lib/sidekiq/cli.rb:226-229`）。
- 部署脚本必须在 TERM 之后再给 N+5 秒（Deployment.md）；Kubernetes 用 `command: ["bundle","exec","sidekiq"]` 让 TERM 直达 ruby 进程，`preStop` 钩子 wiki 明确标了 "NOT NEEDED"（Kubernetes.md）。
- 三条观测线别混：`Sidekiq::Stats`/`ProcessSet` 每次调用现算 Redis（`lib/sidekiq/api.rb:144`、`1041`），Web UI 的 `/stats` 是它的 JSON 壳（`lib/sidekiq/web/application.rb:348`），Metrics 是直方图 flush 进 Redis 的 8 小时/72 小时数据（`lib/sidekiq/metrics/tracking.rb:54-55`）；Prometheus 只能靠第三方 exporter（Related-Projects.md）。
- Ent 的 rolling restart 是 einhorn + USR2、不设退出时限，和 OSS 的 TSTP+TERM（进程内 deadline）是两套机制（Ent-Rolling-Restarts.md、`lib/sidekiq/manager.rb:87`）。

<details markdown="1">
<summary>English</summary>

- TTIN dumps backtraces for every thread (`lib/sidekiq/cli.rb:203`), TSTP only quiets (`lib/sidekiq/cli.rb:199`), TERM is what exits (`lib/sidekiq/cli.rb:198`). The default grace is 25 seconds (`lib/sidekiq/config.rb:16`); on expiry Sidekiq `bulk_requeue`s jobs and then kills threads (`lib/sidekiq/manager.rb:107`, `lib/sidekiq/manager.rb:111`).
- USR1 was quiet before 5.0 and is no longer registered in 8.1.8. USR2 is trapped only when `Sidekiq.pro?` is true and the VM is not JRuby (`lib/sidekiq/cli.rb:53`); on OSS, `kill -USR2` just prints "No USR2 signal handler registered" (`lib/sidekiq/cli.rb:226-229`).
- Deploy scripts must allow N+5 seconds after TERM (Deployment.md). On Kubernetes, `command: ["bundle","exec","sidekiq"]` delivers TERM straight to the Ruby process, and the wiki marks the `preStop` hook "NOT NEEDED" (Kubernetes.md).
- Do not conflate the three observability paths: `Sidekiq::Stats`/`ProcessSet` compute from Redis on every call (`lib/sidekiq/api.rb:144`, `1041`), the Web UI's `/stats` is a JSON shell over the same object (`lib/sidekiq/web/application.rb:348`), and Metrics is a histogram flushed to Redis with 8-hour/72-hour retention (`lib/sidekiq/metrics/tracking.rb:54-55`). Prometheus only exists through third-party exporters (Related-Projects.md).
- Ent rolling restarts are einhorn + USR2 with no exit deadline, a different mechanism from OSS TSTP+TERM with its in-process deadline (Ent-Rolling-Restarts.md, `lib/sidekiq/manager.rb:87`).

</details>

## 一、四个信号一张表（外加 USR1 与两个边角）

| 信号 | 发下去会发生什么 | 源码入口 |
| --- | --- | --- |
| `TTIN` | 遍历 `Thread.list`，把每个线程的 `TID-xxx` 名字与 backtrace 以 warn 级写进日志；没有 backtrace 的写 `<no backtrace available>` | `lib/sidekiq/cli.rb:203` |
| `TSTP` | 记一行 "Received TSTP, no longer accepting new work"，再 `launcher.quiet`：所有 Manager 停止取新作业，当前作业继续跑，进程不退出 | `lib/sidekiq/cli.rb:199`、`lib/sidekiq/launcher.rb:47` |
| `TERM` | 在 `-t` 秒内退出；到点仍有忙线程就 requeue 再杀 | `lib/sidekiq/cli.rb:198`、`lib/sidekiq/manager.rb:87` |
| `USR2` | 只在 Pro/Ent 且非 JRuby 时注册；Ent 用它触发 rolling restart，OSS 收到只 warn 一句然后忽略 | `lib/sidekiq/cli.rb:53`、`lib/sidekiq/cli.rb:226-229` |
| `USR1` | 5.0 之前的 quiet 信号，8.1.8 完全不注册 | Signals.md |
| `INT` | 与 TERM 同路：`raise Interrupt`，被 `rescue Interrupt` 接住后 `launcher.stop` | `lib/sidekiq/cli.rb:195`、`lib/sidekiq/cli.rb:131` |
| `INFO` | Linux 上根本没有这个信号；handler 打一句 DEPRECATED 后按 TTIN 处理 | `lib/sidekiq/cli.rb:213` |

**trap 里几乎不干活。** 每个信号的 trap 只调用链上的旧 handler，然后 `self_write.puts(sig)`（`lib/sidekiq/cli.rb:55`、`64`）；真正的分派在主线程：`launch` 里 `self_read.wait_readable` 循环读字符串，交给 `handle_signal`（`lib/sidekiq/cli.rb:127-129`、`226`）。这也是 handler 里能安全用 logger 的原因——trap 上下文里 logger 不是 async-signal-safe 的。

**没注册的信号不会静默。** `handle_signal` 查 `SIGNAL_HANDLERS`，查不到就 `logger.warn("No #{sig} signal handler registered, ignoring")`（`lib/sidekiq/cli.rb:226-229`），所以 OSS 上 `kill -USR2` 是"看起来成功、其实什么都没发生"，而 USR2 进 trap 列表的条件写得很直白：`Sidekiq.pro? && !jruby?`（`lib/sidekiq/cli.rb:53`）。

**quiet 是可查状态。** 心跳把 `quiet` 写成 `<identity>` hash 的字段（`lib/sidekiq/launcher.rb:183`），`sidekiqmon` 靠它给进程打 `[quiet]` 标签，Web UI 的 Processes 页同理。安静下来的进程不会自己走：Ent 文档专门提醒，手工 quiet 过的进程要自己再 TERM（Ent-Rolling-Restarts.md）。

没有信号的环境（JRuby、Heroku、Windows）走 API，效果等价（API.md）：

```ruby
require "sidekiq/api"
Sidekiq::ProcessSet.new.each(&:quiet!)        # 等价 TSTP
Sidekiq::ProcessSet.new.each(&:dump_threads)  # 等价 TTIN
```

实现是 `signal(sig)` 往 `"#{identity}-signals"` 里 `LPUSH` 并 `EXPIRE 60`（`lib/sidekiq/api.rb:1227-1232`）；心跳末尾 `RPOP` 这个列表（`lib/sidekiq/launcher.rb:186`），拿到就 `Process.kill(signal, Process.pid)`（`lib/sidekiq/launcher.rb:194`）。心跳 10 秒一轮（`lib/sidekiq/launcher.rb:87`），所以 API 注释写 "asynchronous and it can take 5-10 seconds"（`lib/sidekiq/api.rb:1188-1191`）——延迟来自心跳周期，不是网络。

<details markdown="1">
<summary>English</summary>

| Signal | What happens when you send it | Source |
| --- | --- | --- |
| `TTIN` | Walks `Thread.list` and logs every thread's `TID-xxx` name plus backtrace at warn level; threads without a backtrace get `<no backtrace available>` | `lib/sidekiq/cli.rb:203` |
| `TSTP` | Logs "Received TSTP, no longer accepting new work", then `launcher.quiet`: Managers stop fetching, current jobs keep running, the process stays alive | `lib/sidekiq/cli.rb:199`, `lib/sidekiq/launcher.rb:47` |
| `TERM` | Exits within `-t` seconds; if threads are still busy at the deadline, requeue first, then kill | `lib/sidekiq/cli.rb:198`, `lib/sidekiq/manager.rb:87` |
| `USR2` | Trapped only for Pro/Ent on a non-JRuby VM; Ent uses it for rolling restarts, OSS warns once and ignores | `lib/sidekiq/cli.rb:53`, `lib/sidekiq/cli.rb:226-229` |
| `USR1` | The quiet signal before 5.0; not registered at all in 8.1.8 | Signals.md |
| `INT` | Same path as TERM: `raise Interrupt`, caught by `rescue Interrupt`, which calls `launcher.stop` | `lib/sidekiq/cli.rb:195`, `lib/sidekiq/cli.rb:131` |
| `INFO` | Does not exist on Linux; the handler prints a DEPRECATED line and behaves like TTIN | `lib/sidekiq/cli.rb:213` |

**The trap does almost nothing.** Each trap calls the previous handler, then `self_write.puts(sig)` (`lib/sidekiq/cli.rb:55`, `64`). Dispatching happens on the main thread: `launch` loops on `self_read.wait_readable` and calls `handle_signal` (`lib/sidekiq/cli.rb:127-129`, `226`). That is why handlers may use the logger at all — a logger is not async-signal-safe inside a trap.

**Unregistered signals are not silent.** `handle_signal` looks up `SIGNAL_HANDLERS` and on a miss logs "No #{sig} signal handler registered, ignoring" (`lib/sidekiq/cli.rb:226-229`). So `kill -USR2` on OSS looks successful and does nothing, and the condition for trapping it is explicit: `Sidekiq.pro? && !jruby?` (`lib/sidekiq/cli.rb:53`).

**Quiet is queryable state.** The heartbeat writes a `quiet` field into the `<identity>` hash (`lib/sidekiq/launcher.rb:183`); `sidekiqmon` uses it to tag a process `[quiet]`, and so does the Web UI's Processes page. A quieted process never leaves on its own: the Ent docs say a manually quieted process must be manually terminated too (Ent-Rolling-Restarts.md).

Environments without signals (JRuby, Heroku, Windows) use the API, which is equivalent (API.md):

```ruby
require "sidekiq/api"
Sidekiq::ProcessSet.new.each(&:quiet!)        # equivalent to TSTP
Sidekiq::ProcessSet.new.each(&:dump_threads)  # equivalent to TTIN
```

The implementation is `signal(sig)`: `LPUSH` onto `"#{identity}-signals"` plus `EXPIRE 60` (`lib/sidekiq/api.rb:1227-1232`). The heartbeat `RPOP`s that list (`lib/sidekiq/launcher.rb:186`) and calls `Process.kill(signal, Process.pid)` (`lib/sidekiq/launcher.rb:194`). The heartbeat runs every 10 seconds (`lib/sidekiq/launcher.rb:87`), which is why the API comment says "asynchronous and it can take 5-10 seconds" (`lib/sidekiq/api.rb:1188-1191`) — the latency is the heartbeat period, not the network.

</details>

## 二、部署窗口：TSTP 早，TERM 晚

Deployment.md 的流程只有两句：部署一开始发 TSTP，部署结束时发 TERM。中间的整个部署时长（Capistrano 常常 60 秒以上）就是作业收尾窗口，于是绝大多数作业在 TERM 到达前已经跑完，`-t` 只是兜底。systemd 上的写法：

```bash
# 部署开始
systemctl kill -s TSTP sidekiq
# 部署结束，代码已切换
systemctl kill -s TERM sidekiq
```

**TERM 之后还要再等 N+5 秒。** Deployment.md 的原话是 "must give Sidekiq N+5 seconds to shutdown cleanly after the TERM signal"：发完 TERM 立刻 KILL，在 OSS 上是丢作业，在 Pro 的 `super_fetch` 上是重复执行。

**"队列清空"不等于"没有忙线程"。** `enqueued` 是 list 长度，`busy` 是 `processes` hash 里的字段（`lib/sidekiq/launcher.rb:180`）。wiki 没规定用哪个指标判断收尾完成，只给了"早 TSTP、晚 TERM"这个顺序约束；真要等，等 `ProcessSet` 的 `busy` 归零比等 `Stats#enqueued` 归零更接近事实。

**`-t` 是进程内的硬截止。** 默认 25（`lib/sidekiq/config.rb:16`），下限 3（`lib/sidekiq/cli.rb:341`），因为 `BasicFetch` 的 `BRPOP` 自己要阻塞 2 秒（`lib/sidekiq/fetch.rb:13`），再加上 Manager 的轮询间隔（`lib/sidekiq/manager.rb:122`）。TERM 的完整调用链只有一条：trap 里 `raise Interrupt`（`lib/sidekiq/cli.rb:198`），主线程 `rescue Interrupt` 调 `launcher.stop`（`lib/sidekiq/cli.rb:131-133`），`stop` 先算 `deadline = now + config[:timeout]`（`lib/sidekiq/launcher.rb:57-58`）再 quiet，逐个 Manager `stop(deadline)`（`lib/sidekiq/launcher.rb:60-63`）；Manager 到点还满（`lib/sidekiq/manager.rb:61`）就 `hard_shutdown`——`bulk_requeue` 未完成作业（`lib/sidekiq/manager.rb:107`）、`processor.kill`（`lib/sidekiq/manager.rb:111`），再等最多 3 秒让 `ensure` 跑（`lib/sidekiq/manager.rb:117`），最后 `fire_event(:exit)`（`lib/sidekiq/launcher.rb:71`）。

| 环境 | 关键配置 | 依据 |
| --- | --- | --- |
| Kubernetes（默认） | `-t 25` 配 `terminationGracePeriodSeconds: 30`，Sidekiq 的宽限建议小于平台宽限 | Kubernetes.md |
| Kubernetes（长作业） | `-t 100` 配 `terminationGracePeriodSeconds: 120`，两者同步放大 | Kubernetes.md |
| Kubernetes（启动方式） | `command: ["bundle","exec","sidekiq"]` + `args`，不要 `/bin/sh -c` | Kubernetes.md |
| Heroku | 平台硬限 30 秒，`-t 25` 留 5 秒；pre-deploy hook 用 `quiet!` 争取更多时间，hook 失败还要补 `stop!` | Heroku.md |
| systemd | `systemctl kill -s TSTP sidekiq` 手动 quiet；`restart` 仍是 stop + start | Deployment.md |

`/bin/sh -c` 的问题不是风格：TERM 只送到 shell，ruby 进程收不到，只能等 `SIGKILL`。反过来，用 exec 形式之后 wiki 明确说不需要 `preStop` 钩子（Kubernetes.md 在示例上方直接写了 "NOT NEEDED"）——k8s 本来就会给容器主进程发 TERM，Sidekiq 的 TERM handler 就是优雅停机。

Kubernetes 的 readiness 要自己造：Sidekiq 一起来就取作业，不会等 probe（Kubernetes.md），所以用生命周期钩子写文件：

```ruby
# config/initializers/sidekiq.rb
SIDEKIQ_READY = Rails.root.join("tmp/sidekiq_ready")

Sidekiq.configure_server do |config|
  config.on(:startup)  { FileUtils.touch(SIDEKIQ_READY) }
  config.on(:shutdown) { FileUtils.rm_f(SIDEKIQ_READY) }
end
```

<details markdown="1">
<summary>English</summary>

Deployment.md boils down to two lines: TSTP at the very start of the deploy, TERM at the end. The whole deploy duration (Capistrano runs often take 60+ seconds) is the drain window, so most jobs finish before TERM arrives and `-t` is only a backstop. On systemd:

```bash
# deploy starts
systemctl kill -s TSTP sidekiq
# deploy ends, code already switched
systemctl kill -s TERM sidekiq
```

**Wait N+5 seconds after TERM.** Deployment.md says deploy scripts "must give Sidekiq N+5 seconds to shutdown cleanly after the TERM signal". Sending KILL right after TERM loses jobs on OSS and causes duplicate execution with Pro's `super_fetch`.

**"Queue empty" is not "no busy threads".** `enqueued` is a list length; `busy` is a field in the `processes` hash (`lib/sidekiq/launcher.rb:180`). The wiki prescribes no metric for "drain finished", only the ordering (TSTP early, TERM late). If you must wait, waiting for `busy` to hit zero in `ProcessSet` is closer to the truth than `Stats#enqueued`.

**`-t` is an in-process hard deadline.** Default 25 (`lib/sidekiq/config.rb:16`), floor 3 (`lib/sidekiq/cli.rb:341`), because `BasicFetch` blocks 2 seconds in `BRPOP` (`lib/sidekiq/fetch.rb:13`) plus the Manager's polling pause (`lib/sidekiq/manager.rb:122`). There is exactly one TERM chain: the trap raises `Interrupt` (`lib/sidekiq/cli.rb:198`), the main thread's `rescue Interrupt` calls `launcher.stop` (`lib/sidekiq/cli.rb:131-133`), `stop` computes `deadline = now + config[:timeout]` (`lib/sidekiq/launcher.rb:57-58`), quiets, then calls `stop(deadline)` on every Manager (`lib/sidekiq/launcher.rb:60-63`). A Manager still full at the deadline (`lib/sidekiq/manager.rb:61`) runs `hard_shutdown`: `bulk_requeue` unfinished jobs (`lib/sidekiq/manager.rb:107`), then `processor.kill` (`lib/sidekiq/manager.rb:111`), waits up to 3 more seconds for `ensure` blocks (`lib/sidekiq/manager.rb:117`), and finally `fire_event(:exit)` runs (`lib/sidekiq/launcher.rb:71`).

| Environment | Key setting | Source |
| --- | --- | --- |
| Kubernetes (default) | `-t 25` with `terminationGracePeriodSeconds: 30`; Sidekiq's grace should stay below the platform's | Kubernetes.md |
| Kubernetes (long jobs) | `-t 100` with `terminationGracePeriodSeconds: 120`, scaled together | Kubernetes.md |
| Kubernetes (command) | `command: ["bundle","exec","sidekiq"]` plus `args`, never `/bin/sh -c` | Kubernetes.md |
| Heroku | hard 30-second platform limit; `-t 25` leaves 5; `quiet!` in a pre-deploy hook buys more time, and a failed hook still needs `stop!` | Heroku.md |
| systemd | `systemctl kill -s TSTP sidekiq` to quiet manually; `restart` is still stop + start | Deployment.md |

The `/bin/sh -c` problem is not style: TERM goes only to the shell, the Ruby process never sees it, and you wait for `SIGKILL`. Conversely, with the exec form the wiki states no `preStop` hook is needed (Kubernetes.md labels it "NOT NEEDED"), because k8s already sends TERM to the container's main process and Sidekiq's TERM handler is the graceful shutdown.

Readiness on Kubernetes has to be built by hand: Sidekiq fetches as soon as it can and will not wait for a probe (Kubernetes.md), so write a file from lifecycle hooks:

```ruby
# config/initializers/sidekiq.rb
SIDEKIQ_READY = Rails.root.join("tmp/sidekiq_ready")

Sidekiq.configure_server do |config|
  config.on(:startup)  { FileUtils.touch(SIDEKIQ_READY) }
  config.on(:shutdown) { FileUtils.rm_f(SIDEKIQ_READY) }
end
```

</details>

## 三、Job 生命周期钩子

`config.rb` 的 `DEFAULTS` 里 `lifecycle_events` 有六项：`startup`、`quiet`、`shutdown`、`exit`，外加两个心跳事件 `heartbeat` 和 `beat`（`lib/sidekiq/config.rb:25-33`）。注册入口 `config.on(event)` 只收 Symbol，名字不在表里直接 `ArgumentError`（`lib/sidekiq/config.rb:299-302`）。触发点与语义：

| 事件 | 触发位置 | 语义 |
| --- | --- | --- |
| `startup` | `lib/sidekiq/cli.rb:109` | 多线程开始之前，`reverse: false`、`reraise: true`：这里抛异常会终止启动 |
| `quiet` | `lib/sidekiq/launcher.rb:53` | TSTP 之后，`reverse: true`（后注册的先跑） |
| `shutdown` | `lib/sidekiq/launcher.rb:67` | TERM 之后，和各 Manager 收尾并行 |
| `exit` | `lib/sidekiq/launcher.rb:71` | 心跳清完、进程真正退出前（8.0.2 新增） |
| `heartbeat` | `lib/sidekiq/launcher.rb:191` | 第一次心跳或断线后恢复，只触发一次 |
| `beat` | `lib/sidekiq/launcher.rb:192` | 每 10 秒一次，显式 `oneshot: false` |

`fire_event` 默认 `oneshot: true`，触发完就 `arr.clear`，所以除 `beat` 外每个事件一辈子只跑一次（`lib/sidekiq/component.rb:82-100`）；`reverse: true` 把数组反转再遍历，效果是"后注册先执行"，与收尾按依赖倒序的直觉一致。

`quiet` 是幂等的：`launcher.quiet` 第一行 `return if @done`（`lib/sidekiq/launcher.rb:47-48`）。所以先 TSTP 再 TERM 时，`quiet` 事件只在 TSTP 那一刻触发一次，TERM 直接进 `stop` 的收尾阶段——`config.on(:quiet)` 里不能假设 TERM 时会再跑一遍。

钩子最常见的两个用途，一是给 Kubernetes 造 readiness 文件（上一节），二是 7.3 之后的长作业中断检查。Deployment.md 的建议是作业自己认领中断：

```ruby
def perform
  big_list_of_items.find_each do |item|
    process(item)
    raise Sidekiq::Shutdown if interrupted?
  end
end
```

`interrupted?` 只在 `Processor` 收到 terminate 后为真（`lib/sidekiq/job.rb:167` 读 `Processor#stopping?`，`lib/sidekiq/processor.rb:45-46` 置 `@done`），配合迭代作业可以在超时前主动让出，让作业以"已中断"的形式回到队列，而不是被 `hard_shutdown` 硬杀。

<details markdown="1">
<summary>English</summary>

`DEFAULTS` in `config.rb` defines six `lifecycle_events`: `startup`, `quiet`, `shutdown`, `exit`, plus two heartbeat events, `heartbeat` and `beat` (`lib/sidekiq/config.rb:25-33`). Registration is `config.on(event)`, Symbols only, unknown names raise `ArgumentError` (`lib/sidekiq/config.rb:299-302`). Where each one fires:

| Event | Fired at | Meaning |
| --- | --- | --- |
| `startup` | `lib/sidekiq/cli.rb:109` | Before multithreading starts, `reverse: false`, `reraise: true`: an exception here aborts boot |
| `quiet` | `lib/sidekiq/launcher.rb:53` | After TSTP, `reverse: true` (last registered runs first) |
| `shutdown` | `lib/sidekiq/launcher.rb:67` | After TERM, concurrently with Manager teardown |
| `exit` | `lib/sidekiq/launcher.rb:71` | After the heartbeat is cleared, right before exit (added in 8.0.2) |
| `heartbeat` | `lib/sidekiq/launcher.rb:191` | First heartbeat or recovery from an outage, once only |
| `beat` | `lib/sidekiq/launcher.rb:192` | Every 10 seconds, explicitly `oneshot: false` |

`fire_event` defaults to `oneshot: true` and calls `arr.clear` afterwards, so every event except `beat` runs at most once per process (`lib/sidekiq/component.rb:82-100`). `reverse: true` reverses the array before iterating, i.e. last registered runs first, matching the intuition that teardown unwinds dependencies in reverse.

`quiet` is idempotent: `launcher.quiet` starts with `return if @done` (`lib/sidekiq/launcher.rb:47-48`). When you send TSTP and later TERM, the `quiet` event fires only at TSTP and TERM goes straight into `stop`'s teardown — a `config.on(:quiet)` block must not assume it runs again on TERM.

The two common uses are the Kubernetes readiness file (previous section) and, since 7.3, cooperative interruption of long jobs. Deployment.md recommends letting the job own the interruption:

```ruby
def perform
  big_list_of_items.find_each do |item|
    process(item)
    raise Sidekiq::Shutdown if interrupted?
  end
end
```

`interrupted?` becomes true only after the `Processor` is told to terminate (`lib/sidekiq/job.rb:167` reads `Processor#stopping?`, set by `lib/sidekiq/processor.rb:45-46`); with iterable jobs it lets a job yield before the deadline and return to the queue as interrupted instead of being killed by `hard_shutdown`.

</details>

## 四、观测三条线

| 线 | 数据从哪来 | 新鲜度 | 适合 |
| --- | --- | --- | --- |
| `Sidekiq::Stats` / `ProcessSet` | 每次调用现算 Redis（`lib/sidekiq/api.rb:51`、`144`、`183`） | 受心跳限制，10 秒（`lib/sidekiq/launcher.rb:87`） | 告警脚本、`sidekiqmon`、队列延迟探针 |
| Web UI `/stats` | 同一个 `Sidekiq::Stats`（`lib/sidekiq/web/application.rb:348`） | 同上 | 人工看、curl 抓 JSON |
| Metrics（7.0+） | 进程内直方图 flush 进 Redis（`lib/sidekiq/metrics/tracking.rb:54-55`） | 8 小时细粒度 / 72 小时中粒度 | 作业耗时分布、部署前后对比 |

**Stats 是两段式。** `Stats.new` 在 `initialize` 里先跑 `fetch_stats_fast!`（`lib/sidekiq/api.rb:51`），一条 pipeline 拿到 processed/failed/scheduled/retry/dead/processes（`lib/sidekiq/api.rb:144-181`）；只有访问 `workers_size`、`enqueued` 这些字段时才补 `fetch_stats_slow!`，代价是 O(进程数 + 队列数)（`lib/sidekiq/api.rb:183-207`）。高频轮询 `workers_size` 比轮询 `processed` 贵得多。

**ProcessSet 的"5 秒"是错的。** API.md 写 "near real-time (updated every 5 sec)"，源码却是 `BEAT_PAUSE = 10`（`lib/sidekiq/launcher.rb:87`）。死进程判定同样靠心跳：`<identity>` hash `EXPIRE 60`（`lib/sidekiq/launcher.rb:185`），`ProcessSet#cleanup` 每分钟最多跑一次（`lib/sidekiq/api.rb:1017-1019`），把 info 已过期的成员 `SREM` 掉。结果是进程崩了之后，最多 60 秒它还在列表里。`each` 本身用一次 `sscan` 加一条 pipeline 的 `hmget`（`lib/sidekiq/api.rb:1041-1057`）。

**Web UI 该不该对外。** Monitoring.md 给了完整认证配方（Devise 的 `authenticate :user`、Clearance 约束、`Rack::Auth::Basic` + `secure_compare`），以及反代必须设 `X-Script-Name`、Rack session 必须可用（按钮报 Forbidden 就是 session 没配）。真正的理由是 API.md 开头那句"anything you can do in the UI can be scripted"：retry、delete、kill、清队列全是写操作，对外暴露等于把队列写权限放到公网。要么只在内网/VPN，要么套认证中间件，要么干脆不挂载、只暴露只读的 `/stats`。

**Metrics 是相关性工具，不是 APM。** 7.0 引入（Metrics.md），桶按 1.5 倍增长、第一桶 0–20ms；8.0 起保留 72 小时（Changes.md:215），源码 `MID_TERM` 三天、`SHORT_TERM` 八小时（`lib/sidekiq/metrics/tracking.rb:54-55`），默认只画最近一小时。它回答"哪个作业变慢了、部署前后有没有拐点"，Metrics.md 自己写明不替代 AppSignal/DataDog 这类 APM。部署标记用 `Sidekiq::Deploy.mark!`（`lib/sidekiq/deploy.rb:33`），同一 label 一分钟内只记一次（`lib/sidekiq/deploy.rb:49`），marks 保留 90 天（`lib/sidekiq/deploy.rb:19`）。

**Prometheus 没有官方端点。** wiki 的 Metrics 页讲的是上面那套 Redis 直方图，和 Prometheus 无关；官方只给两条第三方路径——`Related-Projects.md` 列的 sidekiq-prometheus-exporter、discourse 的 prometheus_exporter、yabeda-sidekiq，或把 Pro 的 StatsD 用 `statsd_exporter` 转成 Prometheus 格式（Pro-Metrics.md）。任何"Sidekiq 自带 `/metrics`"的说法在 8.1.8 上都不成立。

**StatsD 是 Pro 的。** 配置形状是 `config.dogstatsd = -> { Datadog::Statsd.new(..., tags: ["env:...", "service:sidekiq"]) }` 加 `Sidekiq::Middleware::Server::Statsd` 中间件；Pro 8.0 起所有指标自带 `sidekiq.` 前缀，不用再声明 namespace（Pro-Metrics.md）。指标是 `jobs.count`、`jobs.success`、`jobs.failure`、`jobs.perform`、`jobs.perform_dist`，带 `worker:` 与 `queue:` tag。StatsD 走 UDP 时每个包可能做一次 DNS 解析，Pro-Metrics.md 专门警告过。

<details markdown="1">
<summary>English</summary>

| Path | Data source | Freshness | Good for |
| --- | --- | --- | --- |
| `Sidekiq::Stats` / `ProcessSet` | Computed from Redis on each call (`lib/sidekiq/api.rb:51`, `144`, `183`) | Bounded by the heartbeat, 10 seconds (`lib/sidekiq/launcher.rb:87`) | Alert scripts, `sidekiqmon`, queue-latency probes |
| Web UI `/stats` | The same `Sidekiq::Stats` (`lib/sidekiq/web/application.rb:348`) | Same | Humans, or `curl` for JSON |
| Metrics (7.0+) | In-process histogram flushed to Redis (`lib/sidekiq/metrics/tracking.rb:54-55`) | 8 hours fine-grained / 72 hours medium | Job duration distributions, before/after deploy |

**Stats is two-stage.** `Stats.new` runs `fetch_stats_fast!` in `initialize` (`lib/sidekiq/api.rb:51`), one pipeline for processed/failed/scheduled/retry/dead/processes (`lib/sidekiq/api.rb:144-181`). Only reading `workers_size`, `enqueued` and friends adds `fetch_stats_slow!` at O(processes + queues) (`lib/sidekiq/api.rb:183-207`). Polling `workers_size` at high frequency is far dearer than polling `processed`.

**The "5 seconds" in ProcessSet is wrong.** API.md says "near real-time (updated every 5 sec)" while the source uses `BEAT_PAUSE = 10` (`lib/sidekiq/launcher.rb:87`). Dead-process detection rides the same heartbeat: the `<identity>` hash gets `EXPIRE 60` (`lib/sidekiq/launcher.rb:185`) and `ProcessSet#cleanup` runs at most once a minute (`lib/sidekiq/api.rb:1017-1019`), `SREM`-ing members whose info expired. A crashed process can linger for up to 60 seconds. `each` itself does one `sscan` plus a pipelined `hmget` (`lib/sidekiq/api.rb:1041-1057`).

**Should the Web UI be public?** Monitoring.md has the full authentication recipes (Devise's `authenticate :user`, Clearance constraints, `Rack::Auth::Basic` with `secure_compare`), plus the requirements that a reverse proxy set `X-Script-Name` and that a Rack session exist (a `Forbidden` on a button means the session is misconfigured). The real reason is API.md's opening line, "anything you can do in the UI can be scripted": retry, delete, kill and clearing a queue are writes, so a public UI hands out write access to the queue. Keep it on an internal network or VPN, wrap it in auth middleware, or skip the mount and expose only the read-only `/stats` JSON.

**Metrics is a correlation tool, not an APM.** Introduced in 7.0 (Metrics.md), buckets grow by 1.5x starting at 0-20ms; since 8.0 data is kept 72 hours (Changes.md:215), and the source has `MID_TERM` at three days and `SHORT_TERM` at eight hours (`lib/sidekiq/metrics/tracking.rb:54-55`) with a one-hour default view. It answers "which job got slower and did the line move at the deploy"; Metrics.md says outright it does not replace AppSignal/DataDog-class APMs. Deploy marks come from `Sidekiq::Deploy.mark!` (`lib/sidekiq/deploy.rb:33`), the same label at most once per minute (`lib/sidekiq/deploy.rb:49`), kept 90 days (`lib/sidekiq/deploy.rb:19`).

**There is no official Prometheus endpoint.** The wiki's Metrics page describes the Redis histogram above and has nothing to do with Prometheus; the wiki offers only third-party paths — sidekiq-prometheus-exporter, discourse's prometheus_exporter and yabeda-sidekiq in `Related-Projects.md`, or converting Pro's StatsD with `statsd_exporter` (Pro-Metrics.md). "Sidekiq ships a `/metrics` endpoint" is false on 8.1.8.

**StatsD belongs to Pro.** The shape is `config.dogstatsd = -> { Datadog::Statsd.new(..., tags: ["env:...", "service:sidekiq"]) }` plus the `Sidekiq::Middleware::Server::Statsd` middleware; since Pro 8.0 every metric carries a `sidekiq.` prefix, so no namespace is needed (Pro-Metrics.md). Metrics are `jobs.count`, `jobs.success`, `jobs.failure`, `jobs.perform`, `jobs.perform_dist`, tagged `worker:` and `queue:`. Pro-Metrics.md warns that UDP StatsD can trigger a DNS lookup per packet.

</details>

## 五、日志与在线调试

日志格式在 `Sidekiq::Logger::Formatters` 里：`Pretty`（带 ANSI 颜色，TTY 默认）、`Plain`、`WithoutTimestamp`（Heroku 默认，因为平台自己加时间戳）、`JSON`（`lib/sidekiq/logger.rb:52`、`58`、`64`、`70`）。默认 logger 的选择在 `config.logger`：`ENV["DYNO"]` 存在就用 `WithoutTimestamp`，否则 `Pretty`（`lib/sidekiq/config.rb:305-314`）。`tid` 是 `thread.object_id ^ Process.pid` 的 36 进制（`lib/sidekiq/logger.rb:36`），同一线程的日志行可以靠它串起来，不同进程不会撞；`Sidekiq::Context` 的键值以 `k=v` 拼在 tid 后面（`lib/sidekiq/logger.rb:40-50`），给请求 ID、租户之类的上下文用。

`-v` 只做一件事：把 logger 调到 DEBUG（`lib/sidekiq/cli.rb:378`、`lib/sidekiq/cli.rb:401-406`）。顺带支持 `DEBUG_INVOCATION=1`，这是 systemd 的 `RestartMode=debug` 在崩溃重启时塞进来的（`lib/sidekiq/cli.rb:403-405` 注释）。DEBUG 下错误处理器打 `full_message`（带完整 backtrace），否则只打 `detailed_message`（`lib/sidekiq/config.rb:55-58`）。代价是每个 poll、每次心跳都进日志；Logging.md 的建议正好相反——生产把级别调到 `WARN`，需要细看时用 `sidekiq_options log_level: :warn` 按 worker 调，或 7.3 起直接 `config[:skip_default_job_logging] = true` 关掉作业的 start/done 两行。

TTIN 是排查卡死的第一手段。8.1.8 的实现就在 `handle_signal` 里同步遍历 `Thread.list`，按 `TID-#{(thread.object_id ^ Process.pid).to_s(36)}` 打线程名与 backtrace（`lib/sidekiq/cli.rb:203-212`）。因为它在主线程执行，包含 `BRPOP` 阻塞的 fetch 线程在内都会出现；如果连 TTIN 都不响应，问题在 GVL 或 native 扩展里，不在 Sidekiq。Heroku 上没法 `kill`，用 API：`Sidekiq::ProcessSet.new.each(&:dump_threads)`（`lib/sidekiq/api.rb:1212`），下一次心跳会把信号取回去执行。

Profiling 是 8.0.0 的新功能（Changes.md:211）。用法是在 payload 里塞一个 `profile` token，`Processor#dispatch` 外面包一层 `profile(job_hash)`（`lib/sidekiq/processor.rb:123`、`lib/sidekiq/processor.rb:141`），命中就走 `Sidekiq::Profiler`：

```ruby
# 只 profile 这一次调用
SomeJob.set(profile: "mike").perform_async(42)

# 内存模式；wiki 写的是字符串键，源码会自己 symbol 化
SomeJob.set(profile: "mike", profile_options: {mode: "retained", gc: true}).perform_async(42)
```

默认 `mode: :wall`（`lib/sidekiq/profiler.rb:9`），配置来自 `job["profiler_options"]` 的 symbol 化结果（`lib/sidekiq/profiler.rb:66-70`）。Vernier 是采样式 profiler，但 wiki 没写采样频率与开销——要判断生产能不能开，得看 Vernier 自己的文档。落库只发生在作业成功时（`lib/sidekiq/profiler.rb:47-48` 注释），写入 `profiles` 有序集合加 `<token>-<jid>` hash，TTL 一天（`lib/sidekiq/profiler.rb:8`、`lib/sidekiq/profiler.rb:53-55`）；Web UI 的 Profiles 页只是把数据 POST 给 `profiler.firefox.com` 换一个可分享链接（`lib/sidekiq/web/config.rb:24-25`）。

<details markdown="1">
<summary>English</summary>

Log formats live in `Sidekiq::Logger::Formatters`: `Pretty` (ANSI colors, TTY default), `Plain`, `WithoutTimestamp` (the Heroku default, since the platform adds its own timestamp) and `JSON` (`lib/sidekiq/logger.rb:52`, `58`, `64`, `70`). The default logger picks `WithoutTimestamp` when `ENV["DYNO"]` is set and `Pretty` otherwise (`lib/sidekiq/config.rb:305-314`). `tid` is `thread.object_id ^ Process.pid` in base 36 (`lib/sidekiq/logger.rb:36`), so lines from one thread can be stitched together and processes never collide; `Sidekiq::Context` pairs are appended as `k=v` after the tid (`lib/sidekiq/logger.rb:40-50`), which is what request IDs and tenant labels use.

`-v` does exactly one thing: sets the logger to DEBUG (`lib/sidekiq/cli.rb:378`, `lib/sidekiq/cli.rb:401-406`). It also honours `DEBUG_INVOCATION=1`, which systemd's `RestartMode=debug` injects when restarting a crashed process (`lib/sidekiq/cli.rb:403-405` comment). At DEBUG the error handler logs `full_message` (full backtrace), otherwise `detailed_message` only (`lib/sidekiq/config.rb:55-58`). The cost is a line per poll and per heartbeat, and Logging.md recommends the opposite for production: set the level to `WARN`, use `sidekiq_options log_level: :warn` per worker, or since 7.3 set `config[:skip_default_job_logging] = true` to drop the start/done pair.

TTIN is the first tool for a stuck process. In 8.1.8 it sits inside `handle_signal`, walking `Thread.list` synchronously and logging each thread's name and backtrace as `TID-#{(thread.object_id ^ Process.pid).to_s(36)}` (`lib/sidekiq/cli.rb:203-212`). Because it runs on the main thread, every thread shows up, including fetch threads blocked in `BRPOP`. If a process will not even answer TTIN, the problem is the GVL or a native extension, not Sidekiq. On Heroku you cannot `kill`, so use the API: `Sidekiq::ProcessSet.new.each(&:dump_threads)` (`lib/sidekiq/api.rb:1212`); the next heartbeat picks it up.

Profiling is an 8.0.0 feature (Changes.md:211). You put a `profile` token in the payload; `Processor#dispatch` wraps execution in `profile(job_hash)` (`lib/sidekiq/processor.rb:123`, `lib/sidekiq/processor.rb:141`), and on a hit it goes through `Sidekiq::Profiler`:

```ruby
# profile just this one call
SomeJob.set(profile: "mike").perform_async(42)

# memory mode; the wiki passes string keys, the source symbolizes them
SomeJob.set(profile: "mike", profile_options: {mode: "retained", gc: true}).perform_async(42)
```

The default is `mode: :wall` (`lib/sidekiq/profiler.rb:9`) and options come from symbolizing `job["profiler_options"]` (`lib/sidekiq/profiler.rb:66-70`). Vernier is a sampling profiler, but the wiki gives no sampling rate and no overhead figure — check Vernier's own docs before enabling it in production. Data is persisted only for successful jobs (`lib/sidekiq/profiler.rb:47-48` comment), into a `profiles` sorted set plus a `<token>-<jid>` hash with a one-day TTL (`lib/sidekiq/profiler.rb:8`, `lib/sidekiq/profiler.rb:53-55`); the Web UI's Profiles tab merely POSTs the data to `profiler.firefox.com` for a shareable link (`lib/sidekiq/web/config.rb:24-25`).

</details>

## 六、Pro 与 Ent：rolling restart、leader election、metrics

**Rolling restart 是进程管理器的事，不是信号的事。** Ent 1.7.0 起支持（Ent-Rolling-Restarts.md）：用 `einhorn -m10 -- bundle exec sidekiqswarm [...cli args...]` 拉起，部署完执行 `einhornsh --execute upgrade`；如果新进程 10 秒后还活着，einhorn 给旧进程发 USR2，旧进程"立刻停止取新作业，但不设退出时限，直到所有作业跑完"。它没有"不杀作业"的魔法，只是把"停止取活"和"退出进程"彻底解耦，用两个进程重叠换时间；`sidekiq` 和 `sidekiqswarm` 两个 binary 都支持。

代价 wiki 列得很清楚：新旧进程并存、内存翻倍；新旧代码同时跑，数据库迁移要兼容；手工 quiet 过的进程不在 rolling restart 范围内，得自己 TERM。而 OSS 的 TSTP+TERM 是单进程内 deadline 驱动的（`lib/sidekiq/manager.rb:87`），到点必须杀——两套机制不能互相替代，USR2 也不是"更优雅的 TERM"。

**Leader election 只让一个进程跑 cron。** Ent 在 `dear-leader` 这个 key 上选主：leader 每 15 秒续约，follower 每 60 秒检查一次，leader 退出时主动 step down（Ent-Leader-Election.md）；不需要 Raft/Paxos，因为 Redis 就是共识点。OSS 侧只有读接口：`ProcessSet#leader` 读 `dear-leader`（`lib/sidekiq/api.rb:1099-1104`），`Process#leader?` 比较当前 identity（`lib/sidekiq/api.rb:1221-1223`）；选举与续约的代码不在 OSS（本机没有 Pro/Ent 的 gem）。典型用法是把周期任务、Kubernetes HPA 需要的队列延迟发布点挂在 leader 上（Ent-Leader-Election.md、Kubernetes.md）；进程太多时用 `SIDEKIQ_LEADER=false` 让它退出选举。

**Pro 的 metrics 是 StatsD，前缀 `sidekiq.`。** 从 Pro 8.0 起所有指标都带这个前缀，不需要再配 namespace（Pro-Metrics.md），指标名与 tag 见上一节。`jobs.perform_dist` 用 Datadog 的 `distribution` 类型，不想要这套私有扩展就 `config[:use_datadog_extensions] = false`。Web UI 那种历史曲线不在 Pro metrics 范围里，另有 Ent Historical Metrics 一页。一句话对照：OSS 给你信号、`-t` 和 API；Pro 给你 StatsD 指标与更可靠的 fetch；Ent 给你进程管理器集成（swarm + rolling restart）、leader 和更大的观测面——运维动作的边界由前三样决定。

<details markdown="1">
<summary>English</summary>

**Rolling restarts belong to the process manager, not to signals.** Available since Ent 1.7.0 (Ent-Rolling-Restarts.md): start with `einhorn -m10 -- bundle exec sidekiqswarm [...cli args...]`, deploy, then run `einhornsh --execute upgrade`. If the new process is still alive after 10 seconds, einhorn sends USR2 to the old one, which "will stop fetching jobs immediately but will not exit until all jobs are complete", with no time limit. There is no magic that avoids killing jobs: it decouples "stop fetching" from "exit the process" and overlaps two processes to buy time. Both the `sidekiq` and `sidekiqswarm` binaries work.

The wiki lists the costs plainly: old and new processes coexist, so memory doubles; old and new code run at the same time, so migrations must stay compatible; a manually quieted process is outside the rolling restart, so you must TERM it yourself. OSS TSTP+TERM is driven by an in-process deadline (`lib/sidekiq/manager.rb:87`) and must kill at expiry. The two mechanisms are not interchangeable, and USR2 is not "a gentler TERM".

**Leader election runs cron on exactly one process.** Ent elects a leader on the `dear-leader` key: the leader renews every 15 seconds, followers check every 60 seconds, and a leader steps down on exit (Ent-Leader-Election.md). No Raft or Paxos is needed because Redis is the point of consensus. OSS only ships the read side: `ProcessSet#leader` reads `dear-leader` (`lib/sidekiq/api.rb:1099-1104`) and `Process#leader?` compares the current identity (`lib/sidekiq/api.rb:1221-1223`); election and renewal live outside OSS (no Pro/Ent gems on this machine). Typical uses are periodic jobs and the queue-latency publisher Kubernetes HPA needs (Ent-Leader-Election.md, Kubernetes.md); with many processes, `SIDEKIQ_LEADER=false` opts one out.

**Pro metrics are StatsD, prefixed with `sidekiq.`.** Since Pro 8.0 every metric carries that prefix and no namespace is needed (Pro-Metrics.md); names and tags are in the previous section. `jobs.perform_dist` uses Datadog's proprietary `distribution` type; disable those extensions with `config[:use_datadog_extensions] = false`. Historical trend charts are outside Pro metrics and live on the Ent Historical Metrics page. In one line: OSS gives you signals, `-t` and the API; Pro adds StatsD metrics and more reliable fetching; Ent adds process-manager integration (swarm + rolling restarts), a leader, and a wider observability surface — operational limits are set by the first three.

</details>

## 参考

- [Signals](https://github.com/sidekiq/sidekiq/wiki/Signals)、[Deployment](https://github.com/sidekiq/sidekiq/wiki/Deployment)、[Monitoring](https://github.com/sidekiq/sidekiq/wiki/Monitoring)、[Metrics](https://github.com/sidekiq/sidekiq/wiki/Metrics)、[Logging](https://github.com/sidekiq/sidekiq/wiki/Logging)、[Kubernetes](https://github.com/sidekiq/sidekiq/wiki/Kubernetes)、[Heroku](https://github.com/sidekiq/sidekiq/wiki/Heroku)、[Profiling](https://github.com/sidekiq/sidekiq/wiki/Profiling)、[API](https://github.com/sidekiq/sidekiq/wiki/API)、[Related Projects](https://github.com/sidekiq/sidekiq/wiki/Related-Projects)、[Ent Rolling Restarts](https://github.com/sidekiq/sidekiq/wiki/Ent-Rolling-Restarts)、[Ent Leader Election](https://github.com/sidekiq/sidekiq/wiki/Ent-Leader-Election)、[Pro Metrics](https://github.com/sidekiq/sidekiq/wiki/Pro-Metrics)，访问日期 2026-12-08，wiki commit `28cef14`。
- 源码：`sidekiq 8.1.8`（`lib/sidekiq/version.rb:4` 为 `VERSION = "8.1.8"`），`gem unpack sidekiq-8.1.8` 到 `/tmp/sidekiq-8.1.8/`；正文行号均指该目录下 `lib/sidekiq/`。行为变更参见同目录 `Changes.md`（8.0.0 的 Profiling 与 72 小时 metrics、8.0.2 的 `:exit` 事件、8.0.6 的 metrics 在 `:exit` flush）。

<!-- source-index:begin -->

## 源码索引

对照版本：[`sidekiq/sidekiq@v8.1.8`](https://github.com/sidekiq/sidekiq/tree/v8.1.8)（Sidekiq 8.1.8）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `lib/sidekiq/cli.rb` | L53、L55、L109、L127-L129、L131、L131-L133、L195、L198、L199、L203、L203-L212、L213、L226-L229、L341、L378、L401-L406、L403-L405 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/cli.rb#L53) |
| `lib/sidekiq/config.rb` | L16、L25-L33、L55-L58、L299-L302、L305-L314 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/config.rb#L16) |
| `lib/sidekiq/manager.rb` | L61、L87、L107、L111、L117、L122 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/manager.rb#L61) |
| `lib/sidekiq/api.rb` | L51、L144、L144-L181、L183-L207、L1017-L1019、L1041-L1057、L1099-L1104、L1188-L1191、L1212、L1221-L1223、L1227-L1232 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/api.rb#L51) |
| `lib/sidekiq/web/application.rb` | L348 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/web/application.rb#L348) |
| `lib/sidekiq/metrics/tracking.rb` | L54-L55 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/metrics/tracking.rb#L54-L55) |
| `lib/sidekiq/launcher.rb` | L47、L47-L48、L53、L57-L58、L60-L63、L67、L71、L87、L180、L183、L185、L186、L191、L192、L194 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/launcher.rb#L47) |
| `lib/sidekiq/fetch.rb` | L13 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/fetch.rb#L13) |
| `lib/sidekiq/component.rb` | L82-L100 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/component.rb#L82-L100) |
| `lib/sidekiq/job.rb` | L167 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/job.rb#L167) |
| `lib/sidekiq/processor.rb` | L45-L46、L123、L141 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/processor.rb#L45-L46) |
| `lib/sidekiq/deploy.rb` | L19、L33、L49 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/deploy.rb#L19) |
| `lib/sidekiq/logger.rb` | L36、L40-L50、L52 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/logger.rb#L36) |
| `lib/sidekiq/profiler.rb` | L8、L9、L47-L48、L53-L55、L66-L70 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/profiler.rb#L8) |
| `lib/sidekiq/web/config.rb` | L24-L25 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/web/config.rb#L24-L25) |
| `lib/sidekiq/version.rb` | L4 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/version.rb#L4) |

<!-- source-index:end -->
