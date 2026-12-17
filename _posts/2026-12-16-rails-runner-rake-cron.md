---
title: "Rails 的 runner、Rake task 与 cron job：执行、定义与调度怎么分工"
date: 2026-12-16 16:10:00 -0600
categories: [rails, internals]
tags: [rails, runner, rake, cron, whenever, solid-queue, sidekiq-cron, deployment, operations]
description: >-
  rails runner、Rake task、cron job 不是同一层的东西：前两个是“在 Rails 里执行代码”的方式，
  cron 是“按时间触发”的调度层。这篇按 Rails 8.1.3 源码拆开 runner 的 executor 包装、
  bin/rails 找不到命令时如何回落到 Rake、Rake 的 environment/args/测试与幂等边界，再给 cron、
  whenever、systemd、K8s CronJob、Solid Queue recurring、Sidekiq Cron 的选型与生产踩坑清单。
---

> 专栏：[Rails 后端进阶地图](/learning/rails-backend/) · 相关：[Rails 启动与装配](/learning/rails-railties/)、
> [Sidekiq 会丢任务吗](/posts/sidekiq-lose-jobs/)、[Redis 深度研究](/learning/redis/)。
> 源码对照 **rails 8.1.3**（本机 gem）；官方文档与项目链接访问日期 **2026-12-16**。
> Rails 参考：[Command Line](https://guides.rubyonrails.org/command_line.html#bin-rails-runner)、
> [Threading and Code Execution](https://guides.rubyonrails.org/threading_and_code_execution.html)。

"用 `rails runner` 还是写个 Rake task？定时任务直接放 crontab 不就行了？"
这三个词经常被放在一起比较，但它们其实回答三个不同的问题：

1. **怎么执行代码**：`rails runner` 启动 Rails 后执行一段 Ruby/脚本文件；
2. **怎么定义可复用命令**：Rake task 把操作命名、分组、参数化，交由 `bin/rails <task>` 调用；
3. **怎么按时间触发**：cron / systemd timer / K8s CronJob / `whenever` / Solid Queue recurring /
   Sidekiq Cron 负责"几点跑"，它本身不提供 Rails 执行环境。

经典组合是 **cron → runner/rake**，或者 **应用内调度器（Solid Queue / Sidekiq Cron）→ job**；
理解它们的层级与边界，才能避免"每个请求都 boot Rails"、"cron 环境里找不到 gem"、
"上一轮没跑完下一轮又进来"这些问题。

## TL;DR

| 维度 | `rails runner` | Rake task | Cron job（调度层） |
| --- | --- | --- | --- |
| 本质 | Rails 命令：boot 应用后执行代码/文件 | `lib/tasks/*.rake` 中的命名任务 | 按时间表达式触发命令或 job |
| 是否 boot Rails | ✅ | 依赖 `:environment` 时才 boot | 取决于被触发的是 runner/rake 还是常驻 worker |
| Executor 包装 | ✅ 默认 `Rails.application.executor.wrap`（8.1.3） | ❌ 默认不自动包整段 task | N/A |
| 定义位置 | 内联代码或仓库脚本（如 `lib/scripts/`） | `lib/tasks/*.rake` + service 对象 | crontab / `whenever` / systemd / K8s / `config/recurring.yml` |
| 参数 | `-e`、inline code、脚本文件、`ARGV`/ENV | `task :x, [:arg]`、ENV | 调度层传参/命令 |
| 调度/重试/可见性 | ❌ | ❌ | 调度有；重试/可见性取决于调度器和被调用 job |
| 进程模型 | 一次命令一个进程，跑完退出 | 一次任务一个进程，跑完退出 | 普通 cron 每次新进程；应用调度器复用常驻 worker |
| 最适合 | 一次性运维、排查、backfill 脚本 | 可复用、可发现、可测试的维护操作 | 周期任务；业务周期任务优先落在 job 调度器 |

- `bin/rails <unknown>` 找不到 Rails command 时会回落到 Rake（`railties/lib/rails/command.rb:61-67`）；
  所以 `bin/rails db:migrate` 和 `bin/rails maintenance:backfill_orders` 最终都走 Rake。
- `rails runner` 的三种输入：`-`（stdin）、存在的 `.rb` 文件（`Kernel.load`）、否则当作 Ruby 字符串
  `eval`（`railties/lib/rails/commands/runner/runner_command.rb:35-50`）。默认包在 Executor 里，
  `--skip-executor` 可关闭（`railties/lib/rails/commands/runner/runner_command.rb:10`、
  `railties/lib/rails/commands/runner/runner_command.rb:68-73`）。
- Rake task 应该是 **薄编排层**：解析参数、调用 service，真正逻辑放 `app/services` / `lib`；
  GitLab 有 Rake 测试规范，Chatwoot 的 backend guideline 明确要求 task 只做 orchestrator。
- cron 的坑：环境变量（PATH/RAILS_ENV/BUNDLE_GEMFILE）、时区/DST、重叠执行、无重试/无监控、
  每次 boot Rails 的成本、日志与退出码；周期业务任务优先用 Solid Queue recurring 或 Sidekiq Cron，
  它们能复用 worker、重试、进 dead/监控。
- 决定顺序：**一次性 → runner；可复用运维命令 → rake；周期业务任务 → 应用调度器；系统级周期 → cron/systemd/K8s CronJob**；
  高频/长任务不要用"cron 每分钟 boot 一个 Rails"。

<details markdown="1">
<summary>English</summary>

`rails runner`, Rake tasks and cron jobs are different layers. Runner is a Rails command that boots the app and executes inline Ruby, a script file or stdin, wrapping execution in `Rails.application.executor.wrap` by default (Rails 8.1.3, `--skip-executor` opts out). Rake tasks are named, discoverable, testable commands in `lib/tasks/*.rake`; `bin/rails` falls back to Rake when no Rails command matches (`railties/lib/rails/command.rb:61-67`), tasks boot via `:environment` but are not automatically wrapped in the Executor, and should be thin orchestrators around service objects. Cron/systemd/K8s CronJob/`whenever`/Solid Queue recurring/Sidekiq Cron are scheduling layers: plain cron spawns a new process each run with a minimal environment and no retries/monitoring; application-level schedulers reuse workers and provide retries/visibility. Pick runner for one-off ops, Rake for reusable operator commands, application schedulers for periodic business jobs, and system cron/timers for infrastructure-level periodic work; avoid high-frequency or long-running work via cron+runner.

</details>

## 一、先把三层拆开：执行 vs 定义 vs 触发

```text
触发层（when / how often）
  system cron · systemd timer · K8s CronJob · whenever · GitHub Actions schedule
  Solid Queue recurring · Sidekiq Cron
        │
        ▼
执行层（run）
  bin/rails runner  ──►  Rails 应用进程（boot → Executor wrap → 执行代码/脚本）
  bin/rails <task>  ──►  Rake 任务（:environment → 执行 task body → service）
  background job    ──►  Sidekiq / Solid Queue worker（常驻，不每次 boot）
        │
        ▼
业务逻辑层
  app/services / lib / models（真正可测试的代码）
```

- **`rails runner`、Rake task** 都属于"执行层"：启动一个进程，boot Rails，做完就退出；
- **cron** 属于"触发层"：它不关心你执行的是 Ruby、Shell 还是 HTTP 请求，只负责按时间启动命令；
- **background job**（Sidekiq/Solid Queue）是第三种执行层：常驻 worker 进程，由调度器/队列把任务送进来；
  周期任务可以挂在应用调度器上，避免每次重新 boot Rails。

<details markdown="1">
<summary>English · Three layers</summary>

Scheduling layers (cron, systemd, Kubernetes CronJob, `whenever`, Solid Queue recurring, Sidekiq Cron) decide *when*. Execution layers (`rails runner`, Rake tasks, background-job workers) decide *how*. Business logic belongs in services/models and should be shared by all entrypoints. Runner and Rake boot Rails and exit per invocation; background workers stay alive and receive jobs.

</details>

## 二、`rails runner`：boot 一次、执行一次、退出

### 2.1 源码做了什么

`railties/lib/rails/commands/runner/runner_command.rb`：

```ruby
# :10
class_option :skip_executor, type: :boolean, aliases: "-w",
  desc: "Don't wrap with Rails Executor", default: false

# :30-35
boot_application!
Rails.application.load_runner
ARGV.replace(command_argv)
wrap_with_executor = !options[:skip_executor]

# :36-50（三种输入）
if code_or_file == "-"
  # eval($stdin.read, ...)
elsif File.exist?(code_or_file)
  # Kernel.load expanded_file_path
else
  # eval(code_or_file, TOPLEVEL_BINDING, __FILE__, __LINE__)
end

# :68-73
def conditional_executor(enabled, **args, &block)
  if enabled
    Rails.application.executor.wrap(**args, &block)
  else
    yield
  end
end
```

要点：

- 先 `boot_application!`（相当于加载 `config/environment`），再 `load_runner`；
- 参数 `ARGV.replace(command_argv)`：`bin/rails runner script.rb arg1` 里的额外参数会进入脚本的 `ARGV`；
- 输入按"`-` → 存在的文件 → 否则当作 Ruby 代码字符串"判断；所以脚本路径不存在时会被当成 Ruby 代码 `eval`，
  报错可能表现为语法错误（GitLab 文档也特别提醒：路径必须用完整路径且对执行用户可读）；
- **默认包在 `Rails.application.executor.wrap` 里**（`source: "application.runner.railties"`）：
  这使得 autoloading、executor 钩子、连接清理等与请求内一致；`--skip-executor` 用于长驻脚本自行管理执行边界；
- `-e production` / `RAILS_ENV=production` 指定环境（`EnvironmentArgument`）。

### 2.2 适合的场景

- 一次性线上排查：查数、定位异常状态、触发一次重试；
- 一次性数据修复/backfill：写一个仓库内脚本，经过 review 后执行；
- 调试 Rails 内的某个服务/模型行为；
- 给 cron/K8s 定时调用的**短脚本**（每次 boot 可以接受时）。

```ruby
# lib/scripts/backfill_orders.rb
abort "Refusing: set CONFIRM=1" unless ENV["CONFIRM"] == "1"

dry_run = ENV["DRY_RUN"] == "1"
Rails.logger.info("backfill_orders start env=#{Rails.env} dry_run=#{dry_run}")

Order.find_each(batch_size: 500) do |order|
  if dry_run
    Rails.logger.info("would process order=#{order.id}")
  else
    order.update_columns(status: "processed")
  end
end

Rails.logger.info("backfill_orders done")
```

```bash
bin/rails runner -e production lib/scripts/backfill_orders.rb
DRY_RUN=1 bin/rails runner -e production lib/scripts/backfill_orders.rb
```

### 2.3 不适合的场景

- **高频/长驻服务**：每次启动都要 boot Rails、建立连接，长驻应该用 job worker/daemon；
- **需要自动重试/死信/可见性的周期任务**：runner 没有这些，交给 Sidekiq/Solid Queue；
- 需要复杂参数解析/命名发现的固定运维操作：写成 Rake task 更可复用、可测试；
- 在 `bin/rails runner` 里拼接外部输入代码字符串：有注入/转义风险，传文件或用环境变量/ARGV。

<details markdown="1">
<summary>English · rails runner</summary>

Runner boots the application (`boot_application!`), loads the runner hooks, replaces `ARGV` with extra args, and chooses stdin (`-`), an existing file (`Kernel.load`), or inline Ruby (`eval`). By default it wraps execution in `Rails.application.executor.wrap` (`--skip-executor` disables it). Use it for one-off ops, backfills and debugging, with logic kept in service objects and explicit guards (`CONFIRM`, `DRY_RUN`, batch sizes, timeouts). Avoid it for high-frequency or long-running services and for schedules needing retries/dead-letter visibility.

</details>

## 三、Rake task：把运维操作做成有名字的命令

### 3.1 `bin/rails <task>` 怎么走到 Rake

`railties/lib/rails/command.rb`：

```ruby
# :61-67
command = find_by_namespace(namespace, command_name)
if command && command.all_commands[command_name]
  command.perform(command_name, args, config)
else
  invoke_rake(full_namespace, args, config)
end

# :148-150
def invoke_rake(task, args, config)
  args = ["--describe", task] if HELP_MAPPINGS.include?(args[0])
  find_by_namespace("rake").perform(task, args, config)
end
```

`RakeCommand`（`railties/lib/rails/commands/rake/rake_command.rb:19-28`、
`railties/lib/rails/commands/rake/rake_command.rb:36-46`）加载 Rakefile/任务，
对未识别的任务抛 `UnrecognizedCommandError`，并用 `rake.standard_exception_handling { rake.top_level }`
执行，让未捕获异常以非零状态退出。

注意：**`bin/rails runner` 有显式 Executor wrap；Rake task 没有自动包整个 task**。
`:environment` 只负责 boot 应用；如果任务依赖 executor 钩子/连接清理，应该显式
`Rails.application.executor.wrap do ... end` 或把工作交给 service/job。

### 3.2 标准写法：task 只做编排

```ruby
# lib/tasks/maintenance.rake
namespace :maintenance do
  desc "Backfill order status in batches (DRY_RUN=1 for dry run)"
  task backfill_orders: :environment do |_task, args|
    dry_run = ENV["DRY_RUN"] == "1"
    Maintenance::BackfillOrders.new(dry_run: dry_run).call
  end
end
```

```ruby
# app/services/maintenance/backfill_orders.rb
module Maintenance
  class BackfillOrders
    def initialize(dry_run: false)
      @dry_run = dry_run
    end

    def call
      Order.find_each(batch_size: 500) do |order|
        # business logic + logging + idempotency
      end
    end
  end
end
```

- `namespace` 分组，`desc` 让 `bin/rails -T` 可读；
- `:environment` 是前置依赖：需要 models/ActiveRecord 时必须加；纯 shell/文件操作可不需要；
- 任务参数用 `task :foo, [:id] => :environment do |_t, args| ... end`；
- 需要"环境开关"（`DRY_RUN`/`CONFIRM`）时优先用 ENV，避免 shell 引号/参数解析问题；
- 抛出异常就让它非零退出，不要 `rescue => e; puts e; end` 把失败吞掉。

Chatwoot 的 [Backend Guidelines](https://chatwoot.help/hc/handbook/articles/1743728412-backend-guidelines) 把这条写成了规范：
**"Rake tasks should only serve as an orchestrator. Move core logic to services or jobs."**
GitLab 的 [Testing Rake tasks](https://docs.gitlab.com/development/testing_guide/testing_rake_tasks/) 也给出 RSpec
测试方式：`type: :task` 或 `spec/tasks`、`run_rake_task(<task>)`、`:silence_stdout`/`:silence_output`。

### 3.3 Rake 语义上的坑

- `Rake::Task["foo"].invoke` 在一个进程里**只会执行一次**；重复调用需 `reenable`；
  业务代码里不要靠调 Rake task 复用逻辑，直接调用 service；
- 任务定义时不执行，但不要在 `.rake` 文件顶层加载模型/连数据库（否则 `rails -T` 或加载 Rake 就触发副作用）；
- `Rake::Task#execute` 不跑依赖/不标记完成，`invoke` 才跑依赖；不要在应用代码里玩这些语义；
- 长任务要自己控制事务/批次/超时/锁；Rake 不提供调度、重试、并发控制；
- 测试：unit test service；再加一个 smoke test 确认 task 存在并调用正确 service。

### 3.4 什么时候用 Rake

| 场景 | 例子 |
| --- | --- |
| 可复用的运维/管理命令 | `maintenance:backfill_orders`、`data:fix_xxx` |
| Deploy/release 钩子 | 发布前检查、清理、预计算 |
| cron/K8s 调用的细入口 | `bin/rails maintenance:cleanup` |
| 可发现、有参数、有说明的任务 | `bin/rails -T` 列出 |
| 需要被团队/runbook 引用的固定操作 | 文档写 `bin/rails ...` |

<details markdown="1">
<summary>English · Rake tasks</summary>

`bin/rails` tries a Rails command first and falls back to Rake when no command matches (`railties/lib/rails/command.rb:61-67`, `:148-150`); `RakeCommand` loads the Rakefile, checks the task exists, and runs it under Rake's standard exception handling (`rake_command.rb:19-28`, `:36-46`). Tasks boot via `:environment` but are not automatically wrapped in Rails Executor. Keep `.rake` files as thin orchestrators calling service objects; use `namespace`/`desc`/task args/ENV, let exceptions exit non-zero, and do not put heavy logic or model loading at task-definition time. Test services normally and smoke-test the task with `run_rake_task` (GitLab's RSpec `type: :task` pattern). Remember Rake's `invoke` runs once per process unless reenabled; prefer calling services directly from application code.

</details>

## 四、Cron job：调度层，不是 Ruby/Rails 的执行环境

### 4.1 四种常见"cron"

| 方案 | 触发方式 | 执行什么 | 适合 |
| --- | --- | --- | --- |
| **系统 cron / crontab** | `0 * * * *` 等 5/6 段表达式 | 任意 shell 命令，通常调用 `bin/rails runner`/`bin/rails task` | 简单周期任务、基础设施脚本 |
| **`whenever` gem** | Ruby DSL 生成 crontab | `runner "..."` / `rake "..."` / `command "..."` | 想把 cron 配置放进 Rails 仓库、随部署更新 |
| **systemd timer** | systemd OnCalendar | 任意命令（ExecStart） | 单机/主机服务，比 cron 有更好的日志/依赖/重启控制 |
| **Kubernetes CronJob** | cron 表达式 schedule | 一次性 Pod 执行命令 | 容器化部署、云原生；注意与 Deployment 的 worker 区分 |
| **Solid Queue recurring** | `config/recurring.yml` 的 `schedule:`（Rails 8 默认队列） | 入队 ActiveJob，由常驻 worker 执行 | 周期业务任务，要复用 worker、重试、可见性 |
| **Sidekiq Cron**（`sidekiq-cron` gem） | cron/YAML 配置 | 把 job 推入 Sidekiq 队列，由 worker 执行 | 已有 Sidekiq 的 Rails 应用做周期任务 |
| **GitHub Actions / CI schedule** | workflow `on: schedule` | CI runner 执行命令 | 与 CI 相邻的定时任务、外部任务；不适合作为应用内主调度 |

关键区别：**系统 cron 每次启动新进程（每次 boot Rails）**；**Solid Queue/Sidekiq Cron 把"周期触发"
变成"入队一个 job"**，worker 常驻不重复 boot，且复用队列的重试/dead/观测。

### 4.2 `whenever` 示例

```ruby
# Gemfile
gem "whenever", require: false
```

```ruby
# config/schedule.rb
every 1.hour do
  runner "Maintenance::RefreshCache.call"
end

every 1.day, at: "3:00 am" do
  rake "maintenance:backfill_orders"
end
```

```bash
bundle exec whenever                 # 打印将生成的 crontab
bundle exec whenever --update-crontab
```

注意：`whenever` 只是生成 crontab 行，**运行时仍受系统 cron 的环境限制**；部署时要重新
`--update-crontab`，容器/K8s 里通常不适合靠 crontab 文件。

### 4.3 直接用 crontab

```cron
SHELL=/bin/bash
PATH=/usr/local/bin:/usr/bin:/bin

# 每小时清理，flock 防重叠，RAILS_ENV 显式，工作目录固定
0 * * * * cd /app && RAILS_ENV=production /usr/bin/flock -n /tmp/app_cleanup.lock \
  bin/rails runner lib/scripts/cleanup.rb >> /var/log/app/cleanup.log 2>&1
```

必须显式处理：

- `cd /app`：cron 的默认目录是 `$HOME`，不是应用根；
- 绝对路径/完整 PATH；`bin/rails` 需要的 Ruby/Bundler 环境（rbenv/asdf 等初始化）；
- `RAILS_ENV=production`（或 `-e production`）；
- 日志重定向到文件/stdout，并配置日志轮转；
- `flock`/Redis lock/DB advisory lock 防重入；
- `timeout`/应用内 `statement_timeout` 防长期占锁；
- 监控退出码与"多久没跑"的 dead-man's switch（cron 不会替你告警）。

### 4.4 应用内调度器（Rails 8 推荐方向）

Rails 8 默认使用 Solid Queue，[Solid Queue](https://github.com/rails/solid_queue) 支持
`config/recurring.yml` 形式的 recurring tasks（把周期任务作为 job 入队），同时支持 fiber worker 等能力；
如果项目已经重度使用 Sidekiq，可用 [sidekiq-cron](https://github.com/sidekiq-cron/sidekiq-cron) 把周期
job 推到 Sidekiq 队列。

```yaml
# config/recurring.yml（Solid Queue 风格示意，具体字段以你使用的版本 README 为准）
production:
  cleanup_old_sessions:
    class: CleanupSessionsJob
    schedule: every hour
```

相比裸 cron 的优势：

- 复用常驻 worker，不用每次 boot Rails；
- 有队列的重试、失败记录、dead/监控；
- 任务本身可测试（就是一个 job class）；
- 不会因 cron 环境问题（PATH/rbenv/环境变量）失败；
- 可用数据库锁/队列语义做并发控制。

代价：需要常驻 worker 进程和队列监控；job 必须幂等；不要用调度器跑超长 CPU 任务阻塞 worker。

<details markdown="1">
<summary>English · Cron layer</summary>

Cron is a trigger, not a Rails runtime. System crontab, `whenever`, systemd timers, Kubernetes CronJobs and GitHub Actions spawn a process per schedule and inherit a minimal environment — specify `cd`, PATH, `RAILS_ENV`, absolute paths, logging, `flock`/locks, timeouts and monitoring. Plain cron gives no retries/visibility and boots Rails on every run. Application schedulers (Solid Queue `config/recurring.yml`, Sidekiq Cron) enqueue recurring jobs into a resident worker, reusing retries/dead sets/observability and avoiding repeated boot and cron-environment issues. Use them for periodic business tasks; keep cron/systemd/K8s for host/infrastructure-level tasks.

</details>

## 五、怎么选：场景矩阵

| 需求 | 推荐方式 | 原因 |
| --- | --- | --- |
| 临时查数/排查/触发一次操作 | `bin/rails runner` | 立刻可跑，不改代码库结构 |
| 一次性数据 backfill | 仓库脚本 + `runner`（加 `CONFIRM`/`DRY_RUN`/batch/锁） | 可 review、可复现、具备保护 |
| 团队反复执行的维护操作 | Rake task → service | 命名/参数/`-T` 可发现、可测试、可写进 runbook |
| 部署/发布钩子 | Rake task | 和 release 流程绑定，失败非零退出 |
| 每小时/每天业务周期任务 | Solid Queue recurring / Sidekiq Cron | 常驻 worker、重试、监控、不重复 boot |
| 每分钟级指标/同步 | 常驻 worker/调度器，不是 cron+runner | 每次 boot Rails 太贵、易重叠 |
| 主机磁盘/日志清理 | systemd timer / cron 直接执行 shell | 不需要 Rails 环境 |
| K8s 里周期批处理 | CronJob → thin script/rake/job | 容器隔离、资源限额、可观测 |
| 长耗时/大任务 | 入队后台 job，分批处理 | 避免阻塞 worker、可重试可恢复 |
| 强依赖外部输入拼代码 | 不要 `eval`/不要拼 runner 字符串 | 代码注入风险；用脚本/参数校验 |

<details markdown="1">
<summary>English · Choosing the right mechanism</summary>

One-off debugging → `rails runner`. Reviewed backfill → repo script + runner with guards. Reusable team operations/deploy hooks → Rake task calling a service. Periodic business work → Solid Queue recurring or Sidekiq Cron (resident workers, retries, observability), not cron+runner every minute. Host/infra cleanup → cron/systemd directly. Kubernetes periodic batch → CronJob calling a thin script/task/job. Long/heavy work → background jobs in batches. Never build evaluated code from untrusted input.

</details>

## 六、生产检查清单

### runner

- 脚本进仓库、从 service 调用；加 `CONFIRM`/`DRY_RUN`；
- `-e production`/`RAILS_ENV` 显式，打印目标环境与 DB；
- `find_each`/`in_batches`，小事务、超时、锁/幂等；
- 异常非零退出；不要吞错；
- 长驻脚本才考虑 `--skip-executor`，并自行管理 executor/连接。

### Rake

- `.rake` 文件只做编排，逻辑在 service；
- `desc` + `namespace` + 参数校验；
- 需要 executor 时显式 `Rails.application.executor.wrap`；
- 加任务 smoke test（GitLab `run_rake_task` 风格）；
- 不要从业务代码调用 Rake task，直接调 service。

### cron / 调度器

- 首选应用调度器（Solid Queue recurring / Sidekiq Cron）承载业务周期任务；
- 裸 cron 必须固定 `cd`/PATH/`RAILS_ENV`、绝对路径、日志、锁、timeout；
- 时区统一（Rails `config.time_zone` vs cron 系统时区），注意 DST；
- 防重入：`flock`/advisory lock/唯一键/幂等；
- 监控"失败次数 + 最后成功时间"（dead-man's switch）；
- 高频/长任务不要用 cron 每次启动 Rails；交给常驻 worker。

<details markdown="1">
<summary>English · Production checklist</summary>

Runner: keep scripts in repo, call services, add `CONFIRM`/`DRY_RUN`, explicit environment, batching/timeouts/locks/idempotency, non-zero exits; use `--skip-executor` only for long-running scripts with explicit lifecycle. Rake: thin orchestrator, `namespace`/`desc`/validated args, explicit Executor wrap when needed, task smoke tests, never call Rake tasks from business code. Cron/scheduler: prefer application-level recurring jobs for business work; for bare cron set working dir/PATH/`RAILS_ENV`/absolute paths, log redirection, locks/timeouts; align time zones/DST; monitor failures and last-success (dead-man's switch); avoid high-frequency or long-running work through cron+runner.

</details>

## 参考

- Rails Guides：[The Rails Command Line](https://guides.rubyonrails.org/command_line.html)（runner / custom Rake tasks）、[Threading and Code Execution](https://guides.rubyonrails.org/threading_and_code_execution.html)
- Rails 源码：`railties/lib/rails/commands/runner/runner_command.rb`、`railties/lib/rails/commands/rake/rake_command.rb`、`railties/lib/rails/command.rb`
- GitLab：[Rails console / Rails Runner](https://docs.gitlab.com/administration/operations/rails_console/)、[Rake tasks](https://docs.gitlab.com/administration/raketasks/)、[Testing Rake tasks](https://docs.gitlab.com/development/testing_guide/testing_rake_tasks/)
- Chatwoot：[Backend Guidelines — Avoid Side Effects in lib/tasks](https://chatwoot.help/hc/handbook/articles/1743728412-backend-guidelines)
- [Solid Queue](https://github.com/rails/solid_queue)、[sidekiq-cron](https://github.com/sidekiq-cron/sidekiq-cron)、[whenever](https://github.com/javan/whenever)
- 站内：[Sidekiq 会丢任务吗](/posts/sidekiq-lose-jobs/)、[Rails 后端进阶地图](/learning/rails-backend/)、[Rails 启动与装配](/learning/rails-railties/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（Rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `railties/lib/rails/command.rb` | L61-L67 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/command.rb#L61-L67) |
| `railties/lib/rails/commands/runner/runner_command.rb` | L10 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/commands/runner/runner_command.rb#L10) |
| `railties/lib/rails/commands/runner/runner_command.rb` | L35-L50 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/commands/runner/runner_command.rb#L35-L50) |
| `railties/lib/rails/commands/runner/runner_command.rb` | L68-L73 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/commands/runner/runner_command.rb#L68-L73) |
| `railties/lib/rails/commands/rake/rake_command.rb` | L19-L28 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/commands/rake/rake_command.rb#L19-L28) |
| `railties/lib/rails/commands/rake/rake_command.rb` | L36-L46 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/commands/rake/rake_command.rb#L36-L46) |
| `rake_command.rb` | L19-L28 | [查看](https://github.com/rails/rails/blob/v8.1.3/rake_command.rb#L19-L28) |

<!-- source-index:end -->
