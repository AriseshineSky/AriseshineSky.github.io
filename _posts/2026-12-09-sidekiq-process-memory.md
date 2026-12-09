---
title: "Sidekiq 进程的内存账：一次 boot、四份副本，和三种省法"
date: 2026-12-09 20:00:00 +0800
categories: [sidekiq, tuning]
tags: [sidekiq, memory, cow, fork, rails, performance]
description: >-
  `4 × 5 线程` 和 `1 × 20 线程` 做一样多的活，前者多付三份应用副本。用 smaps_rollup 量出
  「独立 exec 338 MB vs fork 共享 71 MB」、第一次 GC 把 ΣPss 从 67 MB 抬到 234 MB，
  以及 `-r FILE` 轻启动把 boot 从 3.75 s / 106 MB 降到 1.91 s / 53 MB。钉 Sidekiq 8.1.8。
---

> 本栏目第 9 篇 · 素材：[Sidekiq wiki: Memory](https://github.com/sidekiq/sidekiq/wiki/Memory)、[Scaling](https://github.com/sidekiq/sidekiq/wiki/Scaling)、[Embedding](https://github.com/sidekiq/sidekiq/wiki/Embedding)、[Ent Multi-Process](https://github.com/sidekiq/sidekiq/wiki/Ent-Multi-Process)，访问日期 2026-12-08（wiki commit `28cef14`）；源码 `sidekiq 8.1.8`；实测用 `rails 8.1.3` / `ruby 3.3.8`。
> 专栏导航：[Sidekiq 从入门到精通](/learning/sidekiq/)。

"Sidekiq 要启动整个 Rails，是不是很浪费？"这个问题问对了一半。boot 确实贵，但**boot 是一次性成本，RSS 是每进程成本**——真正浪费的是 `进程数 × 每份 RSS`，以及"加载了作业根本用不到的那半个框架"。这篇把两笔账分开量，再给出三种省法。

实测都在一个**最小 Rails 应用**上跑（只有 Active Record、两个 model、一个 job 类，没有 ActionView/asset pipeline），脚本在 [`sidekiq-notes/lab/boot_lab/`](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/sidekiq-notes/lab/boot_lab)。绝对数字比真实应用小 3–5 倍，可迁移的是比例。

## TL;DR

- 官方口径：裸 Ruby 进程约 **30 MB**，典型 Rails 应用的 Sidekiq 进程 **300–500 MB**，1–2 GB 也不罕见（[Memory.md](https://github.com/sidekiq/sidekiq/wiki/Memory)）。
- 同一份最小应用：完整 Rails boot **3.75 s / 106 MB**，`-r sidekiq_boot.rb` 轻启动 **1.91 s / 53 MB**（gems 73 → 50）。
- 跑 4 份：独立 `exec` 的 `ΣPss` **338 MB**，`fork` 共享的 `ΣPss` **71 MB**，差 **4.8 倍**；`ps` 看到的 `ΣRss` 两者都是 350–400 MB，**会骗你**。
- 共享会被第一次 GC 打碎：子进程各跑一轮 GC 后 `ΣPss` 从 **67 MB → 234 MB**；fork 前 `GC.start×4 + GC.compact` 只能回 **15%**（200 MB）。
- 线程本身便宜（50 个线程 `VmRSS` 只涨 **1 MB**），但 glibc arena 会预留 **947 MB 虚拟地址**——`MALLOC_ARENA_MAX=2` 是最便宜的一刀。
- 省内存的顺序是 **少副本 → 少加载 → 不另起进程**，不是"把 Rails 扔掉"。

<details markdown="1">
<summary>English</summary>

- Official numbers: ~30 MB for a bare Ruby process, **300–500 MB** for a typical Rails app, 1–2 GB is not unusual.
- Same minimal app: full Rails boot **3.75 s / 106 MB** vs `-r sidekiq_boot.rb` **1.91 s / 53 MB** (73 → 50 gems).
- Four copies: independent `exec` costs **338 MB** of `ΣPss`, `fork` sharing costs **71 MB** — a 4.8× gap. `ps` reports 350–400 MB `ΣRss` for both, which is misleading.
- Sharing collapses on the first GC in each child: `ΣPss` goes **67 MB → 234 MB**. `GC.start×4 + GC.compact` before fork recovers only **15%** (200 MB).
- Threads are cheap (50 threads: `VmRSS` +**1 MB**) but glibc reserves **947 MB** of virtual address space; `MALLOC_ARENA_MAX=2` is the cheapest fix.
- The order is **fewer copies → less code loaded → no second process**, never "drop Rails".

</details>

## 一、把账拆成两笔

| 成本 | 什么时候付 | 跟什么成正比 | 优化手段 |
| --- | --- | --- | --- |
| boot 时间 | 部署、扩容、崩溃重启 | 加载的 gem / 文件数 | bootsnap、少加载、预先 boot 再 fork |
| 常驻内存 | 一直 | **进程数** × 每份应用 | 少副本、fork 共享、不另起进程 |

本机最小应用的两条路径（各跑 3 次取中位）：

```console
$ RAILS_ENV=production ruby measure.rb full
boot= 3.75s  VmHWM= 106 MB  RSS_after_GC=  96 MB  gems=73

$ ruby measure.rb lean          # 只 require active_record + 两个 model + 一个 job
boot= 1.91s  VmHWM=  53 MB  RSS_after_GC=  53 MB  gems=50
```

boot 快 2 倍、内存少一半。真实应用里差距更大：300–500 MB 的进程，少加载 ActionView/ActionMailer/asset pipeline 通常能省 20–40%，而 boot 从 10 s 降到 4–5 s 很常见。

<details markdown="1">
<summary>English</summary>

| Cost | When you pay | Scales with | Lever |
| --- | --- | --- | --- |
| boot time | deploy, scale-out, crash restart | gems and files loaded | bootsnap, fewer requires, fork after boot |
| resident memory | always | **process count** × per-copy size | fewer copies, fork sharing, in-process |

Minimal app on this machine (median of 3): full Rails boot `3.75 s / 106 MB / 73 gems`, lean boot `1.91 s / 53 MB / 50 gems`. On a real 300–500 MB app, dropping ActionView/ActionMailer/asset pipeline usually saves 20–40% and cuts boot from ~10 s to 4–5 s.

</details>

## 二、`ps` 在骗你：要看 `Pss`，不是 `Rss`

4 个进程各占多少内存？`ps` 会把共享页在每个进程里各算一遍。用 `/proc/<pid>/smaps_rollup` 的 `Pss`（共享页按份额摊开）才是物理内存的真相：

```console
# 4 个独立 exec（各自完整 boot，没有共享）
4 exec:        ΣRss= 398 MB  ΣPss= 338 MB  Private_Dirty= 332 MB

# 4 个 fork（父进程 boot 一次，子进程直接干活）
4 fork no-GC:  ΣRss= 354 MB  ΣPss=  71 MB  Private_Dirty=   2 MB
```

`ΣRss` 两者几乎一样（354 vs 398 MB），`ΣPss` 差 4.8 倍（71 vs 338 MB）。也就是说：**同一份代码跑 4 份，用 fork 只花 71 MB，用 4 个独立进程花 338 MB。** 监控大盘上按 `Rss` 加总，会把 fork 方案的占用高估 5 倍——这也是"Sidekiq 很吃内存"的传言来源之一。

<details markdown="1">
<summary>English</summary>

`ps` counts shared pages once per process. `Pss` from `/proc/<pid>/smaps_rollup` splits shared pages proportionally, which is what physical memory actually costs:

```
4 exec:        ΣRss= 398 MB  ΣPss= 338 MB  Private_Dirty= 332 MB
4 fork no-GC:  ΣRss= 354 MB  ΣPss=  71 MB  Private_Dirty=   2 MB
```

Same `ΣRss` (~350–400 MB), 4.8× difference in `ΣPss`. Monitoring that sums `Rss` overstates the fork model by 5×.

</details>

## 三、共享会被第一次 GC 打碎

Ruby 的标记位就写在堆页里（`heap_page` 的 `marking_bits`/`mark_bits`），子进程跑一轮 GC 会把活对象所在的页全部弄脏，`Private_Dirty` 立刻膨胀。四种情形实测：

| 情形 | ΣPss | ΣPrivate_Dirty |
| --- | --- | --- |
| fork 后子进程不 GC | **67 MB** | 1 MB |
| fork 后每个子进程跑一次 GC | **234 MB** | 208 MB |
| fork 前 `GC.start×4 + GC.compact`，子进程不 GC | 67 MB | 1 MB |
| fork 前 `GC.start×4 + GC.compact`，子进程再 GC | **200 MB** | 167 MB |

两个结论：

1. **"一次 boot、N 个进程"省的是"还没跑 GC 的那段时间"**。子进程一进入稳定态（跑过 GC），共享就掉到 200 MB 量级——仍然比独立 exec 的 338 MB 好，但远没有 67 MB 好看。这也是 Sidekiq Enterprise 的 multi-process 文档只说 "modest memory savings" 的原因。
2. **fork 前 `GC.compact` 有效，但只有 15%**（234 → 200 MB）。Puma 的 `nakayoshi_fork` 做的正是这件事（fork 前 4 次 full GC + compact），它不是银弹。

<details markdown="1">
<summary>English</summary>

Ruby writes mark bits into the heap pages, so a child's first GC dirties every page holding live objects:

| Case | ΣPss | ΣPrivate_Dirty |
| --- | --- | --- |
| fork, no GC in child | **67 MB** | 1 MB |
| fork, one GC per child | **234 MB** | 208 MB |
| `GC.start×4 + GC.compact` before fork, no child GC | 67 MB | 1 MB |
| `GC.start×4 + GC.compact` before fork, child GC | **200 MB** | 167 MB |

Two takeaways: fork sharing only holds *until each child GCs* (then ~200 MB, still 1.7× better than 338 MB for exec, but nowhere near 67 MB), and pre-fork compaction buys ~15%, not magic. That is why Sidekiq Enterprise's multi-process page only promises "modest memory savings".

</details>

## 四、线程便宜，但虚拟内存不便宜

50 个线程（模拟 `-c 50`）的代价：

```console
threads:       50 个线程  RSS +1 MB  VmSize +947 MB  (每线程 VmSize +18.9 MB)
```

`VmRSS` 只涨 1 MB —— 线程栈是懒提交的。但 `VmSize` 涨了 947 MB：glibc 每个争用中的线程会新开一个 **malloc arena**，每个 arena 预留 64 MB 虚拟地址。三个推论：

1. `concurrency` 加到 20、50 不会让 RSS 爆炸（真正的成本是 GC 暂停与 CPU 争用），但会让**虚拟内存**爆炸，在容器 `vm.overcommit` 严格或监控看 `VmSize` 的环境里会误报。
2. `MALLOC_ARENA_MAX=2` 是性价比最高的一刀（wiki 原话："closest thing to a silver bullet"）。
3. 每个线程还有 1 MB 的 Ruby VM 栈（128 K 个 VALUE 槽），真的深递归才会提交物理页。

<details markdown="1">
<summary>English</summary>

Fifty threads (a `-c 50` simulation): `VmRSS` +1 MB, `VmSize` +947 MB (~18.9 MB per thread). Thread stacks are lazily committed; the virtual growth comes from glibc creating a 64 MB arena per contending thread. So raising `concurrency` costs GC pauses and CPU contention rather than RSS — but watch `VmSize` in strict-overcommit containers, and set `MALLOC_ARENA_MAX=2` (the wiki's "closest thing to a silver bullet"). Each thread also reserves a 1 MB Ruby VM stack (128 K VALUE slots).

</details>

## 五、三种省法

### 5.1 少副本：1 × 20 而不是 4 × 5

| 方案 | 应用副本 | ΣPss（本机基线） | 代价 |
| --- | --- | --- | --- |
| 4 个独立 Sidekiq 进程，各 `-c 5` | 4 | ~338 MB | 多 3 份 boot + 多 3 份 RSS |
| 1 个进程，`-c 20` | 1 | ~90–110 MB | GC 暂停影响 20 个作业；CPU 打满要降回来 |
| fork 共享（Ent swarm / 自建 supervisor） | 1 次 boot | 67 → 200 MB | 需要父进程监督、`SIDEKIQ_MAXMEM_MB` 式重启 |

wiki 的 Scaling 页给的是同一结论：**先按内存选容器大小，再从 5 线程起步**，CPU "high but not 100%"，不要一上来就 `-c 50`。

### 5.2 少加载：先裁框架，再裁 gem

- `require "rails/all"` → 只 require 用到的 railtie（worker 里通常不需要 ActionView / asset pipeline / ActionCable）；
- web-only 的 gem 放进 Gemfile 的 `:web` group，worker 只用 `Bundler.require(:default, :production, :worker)`；
- 生产环境**不要**关 `eager_load`：Rails 的线程安全与首命中延迟都依赖它，省下的那点内存会以"第一个作业慢 300 ms"的形式还回来。

### 5.3 不另起进程，或只 `require` 一个文件

**嵌入式（7.0+）**：把 Sidekiq 挂在 Puma 的 worker 里，彻底省掉第二个进程和第二次 boot（`lib/sidekiq/embedded.rb:15` 起是 `Embedded#run`，它只是在你自己的进程里起一个 `Launcher`，`embedded: true`）：

```ruby
# config/puma.rb
preload_app!
x = nil
on_worker_boot do
  x = Sidekiq.configure_embed do |config|
    config.concurrency = 2
  end
  x.run
end
on_worker_shutdown { x&.stop }
```

代价：作业与 web 抢 CPU/GC；作业把进程搞崩会带走 web；原本的进程隔离也没了；而且不支持 Puma 的 phased restart（wiki Embedding）。

**轻启动（`-r FILE`）**：`lib/sidekiq/cli.rb:308` 的 `boot_application` 只在 `-r` 指向**目录**时才 require Rails 与 `config/environment.rb`；指向**文件**时只 require 那一个文件（`lib/sidekiq/cli.rb:318`）：

```ruby
# sidekiq_boot.rb —— 只给 worker 用
require "active_record"
require "active_job/railtie"
ActiveRecord::Base.establish_connection(
  YAML.load_file("config/database.yml").fetch(ENV.fetch("RAILS_ENV", "production"))
)
require_relative "app/models/user"
require_relative "app/jobs/hard_job"
```

代价清单：没有 initializer、没有 Zeitwerk（要手动 require）、`config.active_record.*` 要自己配、依赖 Rails 钩子的 gem 失效、邮件/模板类作业还得把 ActionMailer/ActionView 加回来。它适合"作业只碰 AR + 少量服务对象"的团队。

<details markdown="1">
<summary>English</summary>

**Fewer copies**: one process with `-c 20` (~90–110 MB) instead of four with `-c 5` (~338 MB). Enterprise swarm gets you a single boot with fork sharing (67 → 200 MB once children GC). The wiki's Scaling page says the same: size the container by memory, start at five threads, keep CPU high but not 100%.

**Less code**: require only the railties you use, put web-only gems in a `:web` group, and keep `eager_load = true` in production — turning it off trades memory for first-hit latency and thread-safety assumptions.

**No second process**: `Sidekiq.configure_embed` inside Puma's `on_worker_boot` (`lib/sidekiq/embedded.rb:15`) removes the second boot entirely, at the cost of sharing CPU/GC with web, a larger blast radius, and no Puma phased restarts.

**Lean boot**: `lib/sidekiq/cli.rb:308` only boots Rails when `-r` points at a *directory*; a *file* just gets `require`d (`cli.rb:318`). The price: no initializers, no Zeitwerk, manual AR config, and gems that hook Rails stop working.

</details>

## 六、这不是"异步任务"的通病

换成别的运行时，这份成本就消失——因为并发模型不同，不是队列库更高明：

| 平台 | 典型库 | 并发单位 | 应用代码在内存里几份 |
| --- | --- | --- | --- |
| Ruby | Sidekiq | 进程 × 线程 | **N 份**（每进程独立 boot） |
| Ruby | Ent swarm / Puma cluster | fork + COW | 1 次 boot，共享会退化（见第三节） |
| Python | Celery prefork | 父进程 import 后 fork | 近似 1 份（引用计数同样打碎 COW） |
| Python | arq / taskiq | 协程 | 1 份 |
| JVM | JobRunr / Quartz | 线程池 | 1 份（一个 JVM） |
| Go | asynq / machinery | goroutine | 1 份（单二进制） |
| Elixir | Oban / Broadway | BEAM process | 1 份（一个 VM） |
| Node | BullMQ | 事件循环 | 1 份 |
| PHP | Laravel queue:work | 每 worker 一进程 | N 份，但 opcache 共享编译产物 |

两处值得注意：**PHP 看起来最像 Rails**（也是每 worker 一进程），但编译后的字节码放在 opcache 共享内存里，每个进程只多一份运行时状态；**Ruby 的 iseq/类/方法表都在各自堆里**，所以贵在"解释器状态也要复制"，不是队列库的锅。

语义层面，DB 队列（Oban / Solid Queue / GoodJob）确实多一个优势：**入队和业务写入在同一个事务里**。Sidekiq 8 用 `Sidekiq::TransactionAwareClient`（`transactional_push`）补上了这一块，注意它和 Pro 的 Batches 互斥。

<details markdown="1">
<summary>English</summary>

Other runtimes avoid the cost because of their concurrency model, not because their queue libraries are better: JVM threads, Go goroutines, BEAM processes and Node's event loop all run one copy of the code. Python's Celery prefork forks *after* importing the app (COW, broken by refcounts just like Ruby's GC). PHP looks closest to Rails — one process per worker — but opcache shares the compiled bytecode, so only runtime state is duplicated; Ruby duplicates iseqs, classes and method tables too.

On semantics, DB-backed queues (Oban, Solid Queue, GoodJob) have one real edge: enqueue inside the same transaction as the business write. Sidekiq 8 closes most of that gap with `Sidekiq::TransactionAwareClient` (`transactional_push`), which is mutually exclusive with Pro's Batches.

</details>

## 七、在自己的应用上量

```bash
# 1) boot 与 RSS：完整 vs 轻启动
RAILS_ENV=production ruby sidekiq-notes/lab/boot_lab/measure.rb full
ruby sidekiq-notes/lab/boot_lab/measure.rb lean

# 2) 四个进程的真实占用（看 Pss）
RAILS_ENV=production ruby sidekiq-notes/lab/boot_lab/exec_vs_fork.rb

# 3) 找出内存热点
bundle exec derailed bundle:mem | head -20
```

判断阈值：

- `进程数 × 每进程 RSS` 吃掉容器内存 60% 以上 → 先做 5.1（少副本）+ `MALLOC_ARENA_MAX=2`，不用改代码；
- boot > 5 s 且部署频繁 → 5.2 + bootsnap；
- 作业只碰 AR、不需要 initializer → 试 5.3 的 `-r FILE`，通常能砍掉一半内存；
- 作业量很小（每分钟几十个）→ 考虑嵌入式或 Solid Queue in Puma，别养一群 Rails 进程。

## 要做什么

| 场景 | 动作 |
| --- | --- |
| 4 × `-c 5` 的部署 | 先试 1 × `-c 20`，用 CPU 打满率决定是否回退 |
| RSS 只涨不降 | `MALLOC_ARENA_MAX=2` + jemalloc；再查 `find_in_batches` 与单作业数据量 |
| 部署频繁、boot 慢 | 只 require 需要的 railtie + bootsnap；量一次 boot 前后差 |
| 作业只碰 AR | 写 `sidekiq_boot.rb`，用 `-r ./sidekiq_boot.rb` 起 worker，量 RSS 与首命中延迟 |
| 想要 fork 共享 | 上 Ent swarm（`SIDEKIQ_COUNT` / `SIDEKIQ_MAXMEM_MB`），或自建 supervisor（fork 前 `GC.compact`） |
| 队列延迟已经很高 | 先别调内存——这是第 8 篇的"三种病"分诊表 |

<details markdown="1">
<summary>English</summary>

| Case | Action |
| --- | --- |
| Deployed as 4 × `-c 5` | Try 1 × `-c 20` first; revert if CPU saturates |
| RSS only grows | `MALLOC_ARENA_MAX=2` + jemalloc, then audit `find_in_batches` and per-job data size |
| Frequent deploys, slow boot | Require only needed railties + bootsnap; measure boot before/after |
| Jobs only touch AR | Write `sidekiq_boot.rb` and run `-r ./sidekiq_boot.rb`; measure RSS and first-hit latency |
| Want fork sharing | Sidekiq Enterprise swarm (`SIDEKIQ_COUNT`, `SIDEKIQ_MAXMEM_MB`) or your own supervisor with `GC.compact` before fork |
| Queue latency is the problem | Don't tune memory — see the triage table in post 8 |

</details>

## 参考

- Sidekiq wiki：[Memory](https://github.com/sidekiq/sidekiq/wiki/Memory)、[Scaling](https://github.com/sidekiq/sidekiq/wiki/Scaling)、[Embedding](https://github.com/sidekiq/sidekiq/wiki/Embedding)、[Ent Multi-Process](https://github.com/sidekiq/sidekiq/wiki/Ent-Multi-Process)，访问 2026-12-08（commit `28cef14`）。
- 源码：`sidekiq 8.1.8`，`lib/sidekiq/cli.rb:308`、`lib/sidekiq/cli.rb:318`、`lib/sidekiq/embedded.rb:15`、`lib/sidekiq/config.rb:15`。
- 实验脚本：[`sidekiq-notes/lab/boot_lab/`](https://github.com/AriseshineSky/AriseshineSky.github.io/tree/master/sidekiq-notes/lab/boot_lab)（`measure.rb` / `cow_lab.rb` / `exec_vs_fork.rb` + 一个最小 Rails 应用）。

<details markdown="1">
<summary>English</summary>

- Sidekiq wiki: Memory, Scaling, Embedding, Ent Multi-Process — accessed 2026-12-08 (commit `28cef14`).
- Source: `sidekiq 8.1.8`, `lib/sidekiq/cli.rb:308`, `lib/sidekiq/cli.rb:318`, `lib/sidekiq/embedded.rb:15`, `lib/sidekiq/config.rb:15`.
- Lab: `sidekiq-notes/lab/boot_lab/` — a minimal Rails app plus three measurement scripts.

</details>

<!-- source-index:begin -->

## 源码索引

对照版本：[`sidekiq/sidekiq@v8.1.8`](https://github.com/sidekiq/sidekiq/tree/v8.1.8)（Sidekiq 8.1.8）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `lib/sidekiq/embedded.rb` | L15 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/embedded.rb#L15) |
| `lib/sidekiq/cli.rb` | L308 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/cli.rb#L308) |
| `lib/sidekiq/cli.rb` | L318 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/cli.rb#L318) |
| `cli.rb` | L318 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/cli.rb#L318) |
| `lib/sidekiq/config.rb` | L15 | [查看](https://github.com/sidekiq/sidekiq/blob/v8.1.8/lib/sidekiq/config.rb#L15) |

<!-- source-index:end -->
