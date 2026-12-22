---
title: "Rails 开发环境与数据库授权：从 bin/setup 到最小权限生产角色"
date: 2026-12-21 10:00:00 -0600
categories: [ruby, rails]
tags: [rails, ruby, development, database, postgresql, mysql, kamal, solid-queue, deployment, best-practices]
description: >-
  Rails 8.1 的默认模板已经把「装依赖、建库、起服务」收进 bin/setup 与 bin/dev，但数据库授权仍是
  官方指南没有讲透的一块：开发、测试、生产各用什么角色，迁移与运行时怎么分权，为什么 schema dump
  带不走 GRANT。这篇把官方文档、Rails World 主题演讲与社区实践整理成一套可照抄的流程，
  附 PostgreSQL / MySQL 最小权限 SQL 与开发、生产两套进程管理方式。
---

> 官方依据：Rails Guides（[Getting Started](https://guides.rubyonrails.org/getting_started.html)、
> [Configuring Rails Applications](https://guides.rubyonrails.org/configuring.html)、
> [Command Line](https://guides.rubyonrails.org/command_line.html)、
> [Active Record and PostgreSQL](https://guides.rubyonrails.org/active_record_postgresql.html)、
> [Multiple Databases](https://guides.rubyonrails.org/active_record_multiple_databases.html)）；
> 发布说明 [Rails 8.0: No PaaS Required](https://rubyonrails.org/2024/11/7/rails-8-no-paas-required)（2024-11-07）、
> [Rails 8.1: Job continuations, structured events, local CI](https://rubyonrails.org/2025/10/22/rails-8-1)（2025-10-22）。
> 源码对照：`rails/rails` **v8.1.3**（`90588c2`）、`rails/jsbundling-rails` **v1.3.1**、
> `rails/cssbundling-rails` **v1.4.3**、`rails/tailwindcss-rails` **v4.4.0**、
> `ElMassimo/vite_ruby` **vite_rails@3.0.19 / vite_ruby@3.9.2**（`6df6c968`）、`ddollar/foreman` **v0.90.0**。
> 正文里的 `file:line` 以 `<目录>/` 前缀区分仓库（`rails/`、`jsbundling/`、`cssbundling/`、
> `tailwindcss/`、`vite/`、`foreman/`）。
> 站内相关：[Foreman 详解](/posts/foreman-procfile-process-manager/)、[Expand/Contract 迁移](/posts/rails-expand-contract-migrations/)、[Rails 资源管线全景](/posts/rails-asset-pipelines-2026/)。

Rails 的开发体验一直以「一条命令跑起来」著称，但这条命令背后其实有两层东西：一层是 Rails 8 已经
默认生成好的 `bin/setup` / `bin/dev` / `bin/ci` 工作流，另一层是官方文档几乎没展开的**数据库角色与授权**。
前者决定了新同学多快能跑起项目，后者决定了上线后一次 SQL 注入或一个 bug 能造成多大破坏。

这篇把两类问题放在一起讲：开发、测试、生产各自用什么角色、怎么授权，迁移和运行时怎么分权，
以及前后端进程在开发和生产中分别由谁启动、由谁管理。

## TL;DR

- Rails 8.1 的 `bin/setup` 是幂等入口：`bundle install` → `bin/rails db:prepare` → 清日志/临时文件 → `exec bin/dev`；CI 用 `bin/setup --skip-server`，本地 `bin/ci` 与 `config/ci.rb` 对齐同一套检查。
- `bin/dev` 在纯 Rails 8.1 里只是 `exec ./bin/rails server` 的包装。`jsbundling-rails` / `cssbundling-rails` / `tailwindcss-rails` 的安装器会用 `force: true` 覆盖它，替换成 `foreman start -f Procfile.dev` 的多进程启动器（细节和差异见第三节）；`vite_rails` 只写 `Procfile.dev`，**不覆盖** `bin/dev`。
- 生产数据库拆两个角色：**迁移角色**（拥有 schema、执行 DDL）和**运行时角色**（只有 DML）。用 `ALTER DEFAULT PRIVILEGES` 保证以后新建的表也自动授权；开发/测试保持同样的结构，权限问题才不会留到上线才暴露。
- Rails 的 schema dump 固定带 `--no-privileges --no-owner`（`rails/activerecord/lib/active_record/tasks/postgresql_database_tasks.rb:40`），所以 `db:schema:load` **不会还原 GRANT 和 owner**。授权脚本要独立版本化，并在测试库加载 schema 之后重新执行。
- 生产默认进程拓扑是 `Thruster → Puma`（`./bin/thrust ./bin/rails server`），后台任务由 Solid Queue 承担（默认 `SOLID_QUEUE_IN_PUMA=true`，也可以拆成独立的 `bin/jobs` 容器）。注意 Rails 8 的 Docker entrypoint 在 `rails server` 启动前会执行 `db:prepare`：拆角色后要把它改成独立的迁移发布步骤。

<details markdown="1">
<summary>English</summary>

Rails has always been famous for "one command to get running", but that command sits on two layers: the Rails 8 defaults (`bin/setup` / `bin/dev` / `bin/ci`), and the database roles and grants that the official guides barely discuss. The first decides how fast a new developer gets a working app; the second decides how much damage a SQL injection or an application bug can do in production.

This post covers both: which roles development, test and production should use, how to split migration and runtime privileges, and which process starts and manages frontend/backend work in development and production.

- Rails 8.1 `bin/setup` is the idempotent entry point: `bundle install` → `bin/rails db:prepare` → clear logs/tmp → `exec bin/dev`. CI uses `bin/setup --skip-server`; locally `bin/ci` and `config/ci.rb` run the same checks.
- Bare Rails 8.1 `bin/dev` is only a wrapper around `exec ./bin/rails server`. The installers for `jsbundling-rails`, `cssbundling-rails` and `tailwindcss-rails` overwrite it (`force: true`) with a `foreman start -f Procfile.dev` multi-process launcher (differences in section 3); `vite_rails` only writes `Procfile.dev` and does **not** replace `bin/dev`.
- Split production into two database roles: a **migration role** (owns the schema, runs DDL) and a **runtime role** (DML only). Use `ALTER DEFAULT PRIVILEGES` so future tables are granted automatically; mirror the same structure in dev/test so permission issues surface before deploy.
- Rails dumps schema with `--no-privileges --no-owner` (`rails/activerecord/lib/active_record/tasks/postgresql_database_tasks.rb:40`), so `db:schema:load` **does not restore GRANTs or ownership**. Keep grants in versioned provisioning and re-apply them after loading schema into the test database.
- The default production topology is `Thruster → Puma` (`./bin/thrust ./bin/rails server`), with Solid Queue for background jobs (`SOLID_QUEUE_IN_PUMA=true` by default, or a separate `bin/jobs` container). The Rails 8 Docker entrypoint runs `db:prepare` before `rails server`; once roles are split, move that into a dedicated migration release step.

</details>

## 一、可查的来源：官方指南、发布说明与 talk

关于「Rails 开发环境与启动方式」的官方材料，Rails Guides 和两篇发布说明已经覆盖了机制；真正的数据库授权实践则更多来自社区和一线公司的运维经验。

| 类型 | 来源 | 讲什么 |
| --- | --- | --- |
| 官方指南 | [Getting Started](https://guides.rubyonrails.org/getting_started.html) | `db:create`、`rails server`、开发期自动重载 |
| 官方指南 | [Command Line](https://guides.rubyonrails.org/command_line.html) | `db:prepare`、`db:migrate`、`credentials`、`dbconsole` |
| 官方指南 | [Configuring Rails Applications](https://guides.rubyonrails.org/configuring.html) | `RAILS_ENV`、`database.yml`、`DATABASE_URL` 合并规则 |
| 官方指南 | [Active Record and PostgreSQL](https://guides.rubyonrails.org/active_record_postgresql.html)、[Multiple Databases](https://guides.rubyonrails.org/active_record_multiple_databases.html) | 多库配置、连接与迁移路径 |
| 官方发布 | [Rails 8.0: No PaaS Required](https://rubyonrails.org/2024/11/7/rails-8-no-paas-required)（2024-11-07） | Kamal 2、Thruster、Solid Cache/Queue/Cable、Propshaft、认证生成器 |
| 官方发布 | [Rails 8.1](https://rubyonrails.org/2025/10/22/rails-8-1)（2025-10-22）、[8.1 Release Notes](https://guides.rubyonrails.org/8_1_release_notes.html) | Active Job Continuations、结构化事件、本地 CI（`bin/ci` + `config/ci.rb`） |
| 主题演讲 | [Rails World 2024 Opening Keynote](https://www.youtube.com/watch?v=-cEn_83zRFw)（DHH，[RubyEvents 页面](https://www.rubyevents.org/talks/opening-keynote-rails-world-2024)） | 「No PaaS needed」：Rails 8 默认部署栈 |
| 主题演讲 | [Rails World 2025 Opening Keynote](https://www.rubyevents.org/talks/opening-keynote-rails-world-2025) | Rails 8.1 的新默认 |
| 会议演讲 | [RailsConf 2025: 10 Costly Database Performance Mistakes](https://www.rubyevents.org/talks/10-costly-database-performance-mistakes-and-how-to-fix-them) | 生产数据库常见坑 |
| 社区文章 | [Using Separate Database Users for Migrations in Rails](https://jacopretorius.net/2025/05/using-separate-database-users-for-migrations-in-rails.html)（2025-04-30） | 迁移角色与运行时角色分离的三种做法 |
| 社区文章 | [pganalyze: Row-Level Security in Ruby on Rails](https://pganalyze.com/blog/postgres-row-level-security-ruby-rails) | 独立用户跑迁移 + RLS |
| 社区文章 | [Procfile.dev, bin/dev, and Rails 7](https://railsnotes.xyz/blog/procfile-bin-dev-rails7)、[Building a better bin/dev script](https://mattbrictson.com/blog/better-bin-dev-script) | `bin/dev` 与 `Procfile.dev` 工作原理 |
| 社区文章 | [Rails development inside a Docker container (Evil Martians)](https://evilmartians.com/chronicles/ruby-on-whales-docker-for-ruby-rails-development)、[Dev Containers in Rails](https://www.rorvswild.com/blog/2025/dev-containers-rails) | Docker / devcontainer 开发环境 |
| 社区文章 | [Grants missing in the test database](https://www.fawkssoftwareconsulting.com/blog/2026/11/your-rls-policies-might-not-be-doing-anything/)、[Proving Isolation: Testing RLS in Rails](https://www.fawkssoftwareconsulting.com/blog/2026/12/rails-postgres-rls-testing/) | schema load 不还原授权导致的测试陷阱 |

Rails World 的录像都可以在 [RubyEvents](https://www.rubyevents.org) 按会议检索；Rails 8.1 的另一项相关演讲是 [Lightning Talks: New and Improved Features in Rails 8.1](https://www.rubyevents.org/talks/lightning-talks-new-and-improved-features-in-rails-8-1)，其中提到了 Shopify 的自动角色切换实践。

<details markdown="1">
<summary>English</summary>

For "how to set up and run Rails", the official guides and the two release posts already document the mechanics. Database grant practice mostly comes from community and production operations experience.

| Type | Source | What it covers |
| --- | --- | --- |
| Guide | [Getting Started](https://guides.rubyonrails.org/getting_started.html) | `db:create`, `rails server`, dev reloading |
| Guide | [Command Line](https://guides.rubyonrails.org/command_line.html) | `db:prepare`, `db:migrate`, `credentials`, `dbconsole` |
| Guide | [Configuring Rails Applications](https://guides.rubyonrails.org/configuring.html) | `RAILS_ENV`, `database.yml`, `DATABASE_URL` merging |
| Guide | [Active Record and PostgreSQL](https://guides.rubyonrails.org/active_record_postgresql.html), [Multiple Databases](https://guides.rubyonrails.org/active_record_multiple_databases.html) | Multi-DB config and migration paths |
| Release | [Rails 8.0: No PaaS Required](https://rubyonrails.org/2024/11/7/rails-8-no-paas-required) (2024-11-07) | Kamal 2, Thruster, Solid Cache/Queue/Cable, Propshaft, auth generator |
| Release | [Rails 8.1](https://rubyonrails.org/2025/10/22/rails-8-1) (2025-10-22), [8.1 Release Notes](https://guides.rubyonrails.org/8_1_release_notes.html) | Active Job Continuations, structured events, local CI (`bin/ci` + `config/ci.rb`) |
| Keynote | [Rails World 2024 Opening Keynote](https://www.youtube.com/watch?v=-cEn_83zRFw) (DHH, [RubyEvents](https://www.rubyevents.org/talks/opening-keynote-rails-world-2024)) | "No PaaS needed": the Rails 8 default deployment stack |
| Keynote | [Rails World 2025 Opening Keynote](https://www.rubyevents.org/talks/opening-keynote-rails-world-2025) | What Rails 8.1 changes by default |
| Talk | [RailsConf 2025: 10 Costly Database Performance Mistakes](https://www.rubyevents.org/talks/10-costly-database-performance-mistakes-and-how-to-fix-them) | Common production database mistakes |
| Article | [Using Separate Database Users for Migrations in Rails](https://jacopretorius.net/2025/05/using-separate-database-users-for-migrations-in-rails.html) (2025-04-30) | Three ways to separate migration and runtime roles |
| Article | [pganalyze: Row-Level Security in Ruby on Rails](https://pganalyze.com/blog/postgres-row-level-security-ruby-rails) | Separate migration user + RLS |
| Article | [Procfile.dev, bin/dev, and Rails 7](https://railsnotes.xyz/blog/procfile-bin-dev-rails7), [Building a better bin/dev script](https://mattbrictson.com/blog/better-bin-dev-script) | How `bin/dev` and `Procfile.dev` work |
| Article | [Rails development inside a Docker container (Evil Martians)](https://evilmartians.com/chronicles/ruby-on-whales-docker-for-ruby-rails-development), [Dev Containers in Rails](https://www.rorvswild.com/blog/2025/dev-containers-rails) | Docker / devcontainer development setups |
| Article | [Grants missing in the test database](https://www.fawkssoftwareconsulting.com/blog/2026/11/your-rls-policies-might-not-be-doing-anything/), [Proving Isolation: Testing RLS in Rails](https://www.fawkssoftwareconsulting.com/blog/2026/12/rails-postgres-rls-testing/) | Test-database pitfalls from schema loads that drop grants |

Rails World recordings can be browsed by conference on [RubyEvents](https://www.rubyevents.org). Another relevant Rails 8.1 talk is [Lightning Talks: New and Improved Features in Rails 8.1](https://www.rubyevents.org/talks/lightning-talks-new-and-improved-features-in-rails-8-1), which mentions Shopify's automatic role-switching work.

</details>

## 二、Rails 8.1 默认生成的项目长什么样

以下默认值来自 Rails 8.1.3 的 app 生成器模板（`railties` gem 的 `templates/` 目录），这也是「官方最佳实践」最直接的落点：`rails new` 生成什么，官方就推荐从什么起步。

- **`bin/setup`**：`bundle check || bundle install`；有 Node 时安装 JS 依赖；`bin/rails db:prepare`（带 `--reset` 时执行 `db:reset`）；清理日志与 `tmp`；最后 `exec bin/dev`（除非传入 `--skip-server`）。整个脚本设计为幂等，重复执行结果一致。
- **`bin/dev`**：裸 Rails 8.1 只有一行 `exec "./bin/rails", "server", *ARGV`。`jsbundling-rails` / `cssbundling-rails` / `tailwindcss-rails` 的安装任务会用 `force: true` 覆盖它（检查并安装 `foreman` gem、默认 `PORT=3000`、`exec foreman start -f Procfile.dev ...`）；`vite_rails` 不覆盖 `bin/dev`。完整对比见第三节「深入 `bin/dev`」。
- **`Procfile.dev`**：由各家前端 gem 追加或写入。典型形态：
  ```procfile
  web: env RUBY_DEBUG_OPEN=true bin/rails server
  js: yarn build --watch
  css: yarn build:css --watch
  worker: bin/jobs
  ```
  `tailwindcss-rails` 写入的是 `css: bin/rails tailwindcss:watch`；`vite_rails` 增加 `vite: bin/vite dev`。
- **`bin/ci` + `config/ci.rb`**（Rails 8.1 新增）：本地 CI DSL，默认步骤依次是 `bin/setup --skip-server`、`bin/rubocop`、`bin/bundler-audit`、`bin/importmap audit`（如使用 importmap）、`bin/brakeman`、`bin/rails test`、`RAILS_ENV=test bin/rails db:seed:replant`。同一份声明既能在本地跑，也能在云端 CI 跑。
- **Gemfile 默认值**：`solid_cache`、`solid_queue`、`solid_cable`（Rails 8 的「Solid 三件套」）、`kamal`、`thruster`、`bootsnap`；development/test 组：`brakeman`、`rubocop-rails-omakase`、`bundler-audit`、`debug`。
- **`config/database.yml`**：开发与测试各一个库；生产使用 `primary` 加 `cache` / `queue` / `cable` 四个连接，后三者分别指向独立数据库并使用 `db/cache_migrate`、`db/queue_migrate`、`db/cable_migrate` 作为迁移路径。密码来自环境变量；`DATABASE_URL` 会覆盖合并 YAML 中的连接配置，非主库还有 `CACHE_DATABASE_URL` / `QUEUE_DATABASE_URL` / `CABLE_DATABASE_URL`。
- **生产环境配置**：`eager_load = true`、SSL 相关开关、带 `request_id` 标签的 STDOUT 日志、把 `/up` 健康检查从日志中静音；Solid Cache/Queue 的 install 生成器会写入 `config.cache_store = :solid_cache_store` 与 `config.active_job.queue_adapter = :solid_queue` / `config.solid_queue.connects_to = { database: { writing: :queue } }`。
- **Dockerfile 与 entrypoint**：多阶段构建，构建期用 `SECRET_KEY_BASE_DUMMY=1 ./bin/rails assets:precompile` 预编译资源；entrypoint 在参数为 `./bin/rails server` 时先执行 `./bin/rails db:prepare`；默认 `CMD` 是 `./bin/thrust ./bin/rails server`。
- **凭证**：`config/credentials.yml.enc` + `RAILS_MASTER_KEY`（本地可用 `config/master.key`），`bin/rails credentials:edit` 编辑；Rails 7.2+ 支持按环境拆分 credentials。

<details markdown="1">
<summary>English</summary>

These defaults come from the Rails 8.1.3 app generator templates (the `templates/` directory in the `railties` gem). That is the most direct form of "official best practice": whatever `rails new` generates is the recommended starting point.

- **`bin/setup`**: `bundle check || bundle install`; install JS dependencies if Node is present; `bin/rails db:prepare` (or `db:reset` with `--reset`); clear logs and `tmp`; finally `exec bin/dev` unless `--skip-server` is passed. The script is idempotent.
- **`bin/dev`**: in bare Rails 8.1 it is just `exec "./bin/rails", "server", *ARGV`. The install tasks for `jsbundling-rails`, `cssbundling-rails` and `tailwindcss-rails` overwrite it (`force: true`) with a foreman launcher; `vite_rails` does not touch `bin/dev`. See section 3 for the full comparison.
- **`Procfile.dev`**: appended to or written by the frontend gems. Typical shape:
  ```procfile
  web: env RUBY_DEBUG_OPEN=true bin/rails server
  js: yarn build --watch
  css: yarn build:css --watch
  worker: bin/jobs
  ```
  `tailwindcss-rails` writes `css: bin/rails tailwindcss:watch`; `vite_rails` adds `vite: bin/vite dev`.
- **`bin/ci` + `config/ci.rb`** (new in Rails 8.1): a local CI DSL. Default steps: `bin/setup --skip-server`, `bin/rubocop`, `bin/bundler-audit`, `bin/importmap audit` (when using importmap), `bin/brakeman`, `bin/rails test`, `RAILS_ENV=test bin/rails db:seed:replant`. The same declaration runs locally and in cloud CI.
- **Gemfile defaults**: `solid_cache`, `solid_queue`, `solid_cable` (the Solid trifecta), `kamal`, `thruster`, `bootsnap`; development/test: `brakeman`, `rubocop-rails-omakase`, `bundler-audit`, `debug`.
- **`config/database.yml`**: one database each for development and test; production defines `primary` plus `cache`, `queue`, `cable` connections pointing to separate databases with `db/cache_migrate`, `db/queue_migrate`, `db/cable_migrate` migration paths. Passwords come from ENV; `DATABASE_URL` merges over YAML, and non-primary connections accept `CACHE_DATABASE_URL` / `QUEUE_DATABASE_URL` / `CABLE_DATABASE_URL`.
- **Production config**: `eager_load = true`, SSL settings, STDOUT logs tagged with `request_id`, `/up` health check silenced in logs. The Solid Cache/Queue install generators inject `config.cache_store = :solid_cache_store` and `config.active_job.queue_adapter = :solid_queue` / `config.solid_queue.connects_to = { database: { writing: :queue } }`.
- **Dockerfile and entrypoint**: multi-stage build, assets precompiled at build time with `SECRET_KEY_BASE_DUMMY=1 ./bin/rails assets:precompile`; the entrypoint runs `./bin/rails db:prepare` when the command is `./bin/rails server`; default `CMD` is `./bin/thrust ./bin/rails server`.
- **Credentials**: `config/credentials.yml.enc` + `RAILS_MASTER_KEY` (or `config/master.key` locally), edited via `bin/rails credentials:edit`; Rails 7.2+ supports per-environment credentials.

</details>

## 三、开发环境：从零到 bin/dev

一条可复现的开发环境搭建流程：

1. **固定工具链**。提交 `.ruby-version`、`Gemfile` 里的 Ruby 约束；使用 Node 打包器时提交 `.node-version` / `package.json` + lockfile；数据库镜像固定主版本（如 `postgres:17`），避免 `latest` 某天升级把本地环境弄坏。运行器可选 rbenv / asdf / mise，或者走下一节的 devcontainer。
2. **准备依赖服务**。Rails 8 默认 SQLite，开发期零外部服务；用 Postgres / MySQL 时用 `compose.yml` 起一个带命名卷的数据库容器，并加 `healthcheck`；只有仍在使用 Redis（Sidekiq 等）时才需要额外起 Redis，Solid 三件套直接用数据库。
3. **配置与密钥**。`config/database.yml` 的开发/测试连接从环境变量读取主机、端口、用户、密码；提交 `.env.example`，`.env` 与 `master.key` 进 `.gitignore`；`.env` 用 `dotenv-rails` 加载；非敏感配置写在 `config/application.rb` 或 `config/environments/*.rb`。
4. **一次性引导**。执行 `bin/setup`。把项目特有的步骤（复制 `.env.example`、等待数据库健康检查、灌种子）写进 `bin/setup`，让新机器和 CI 走同一条路径；`db/seeds.rb` 写成幂等的 `find_or_create_by!`。
5. **启动**。有 JS/CSS watcher 时用 `bin/dev`；纯 importmap + Propshaft 时 `bin/rails server` 就够。使用 `Procfile.dev` 时，foreman 是基础方案；tmux 用户更适合 Overmind：`overmind start -f Procfile.dev`，再 `overmind connect web` 附着到服务进程里用断点调试。`--env /dev/null` 可以避免 foreman 再次读取 `.env`（dotenv 已经加载过）；各安装器生成的 `bin/dev` 差异见下文。
6. **调试与测试**。`RUBY_DEBUG_OPEN=true` + `rdbg -A`、`web-console`、`bin/rails console`；运行测试前 `RAILS_ENV=test bin/rails db:prepare`，然后 `bin/rails test`；Rails 8.1 项目直接 `bin/ci`。
7. **可选：容器化开发**。Evil Martians 的 "Ruby on Whales" 把开发环境拆成 Dockerfile + `compose.yml` + `dip.yml`；VS Code Dev Containers 方案则把 `DB_HOST=db` 写进 compose 环境变量。关键是无论用不用容器，入口都保持 `bin/setup` 和 `bin/dev`，不要维护两套流程。

### 深入 `bin/dev`：从一行脚本到多进程启动器

**裸 Rails 8.1：只是一个 `exec` 壳。** 生成器写入的 `bin/dev` 只有一行 `exec "./bin/rails", "server", *ARGV`（`rails/railties/lib/rails/generators/rails/app/templates/bin/dev.tt:1`）。`exec` 直接替换当前 shell 进程，不留下多余的父进程，所以 Ctrl-C、`TERM` 和退出码都直接落到 Puma；`*ARGV` 原样透传，`bin/dev -p 4000` 等价于 `bin/rails server -p 4000`。`bin/setup` 的最后一步也是 `exec "bin/dev"`（`rails/railties/lib/rails/generators/rails/app/templates/bin/setup.tt:43`），这就是为什么 `bin/setup` 跑完会直接进入服务。没有 `Procfile.dev`，没有 foreman，也没有 watcher。

**谁把它换掉：是前端 gem 的安装任务，不是 Rails 本身。** `rails new` 的 JS/CSS 选项会调用对应安装任务（`rails/railties/lib/rails/generators/app_base.rb:713-738`），这些任务在写入 `Procfile.dev` 之后用 `force: true` 覆盖 `bin/dev`：

| 安装器（对照版本） | 是否覆盖 `bin/dev` | 追加到 `Procfile.dev` | 生成的 `bin/dev` 关键行为 |
| --- | --- | --- | --- |
| `jsbundling-rails` v1.3.1 | 是（`jsbundling/lib/install/install.rb:35-36`） | `js: yarn build --watch`（`jsbundling/lib/install/install_procfile.rb:1-5`） | 缺 foreman 时 `gem install foreman`；默认 `PORT=3000`；`exec foreman start -f Procfile.dev --env /dev/null "$@"`（`jsbundling/lib/install/dev:3-11`） |
| `cssbundling-rails` v1.4.3 | 是（`cssbundling/lib/install/install.rb:58-59`） | `css: yarn build:css --watch` 或 `bun run build:css --watch`（`cssbundling/lib/install/install.rb:48-52`） | 与 jsbundling 相同的 11 行脚本（`cssbundling/lib/install/dev:3-11`） |
| `tailwindcss-rails` v4.4.0 | 是（`tailwindcss/lib/install/install_tailwindcss.rb:50-52`） | `css: bin/rails tailwindcss:watch`（`tailwindcss/lib/install/install_tailwindcss.rb:40-44`） | 检查 foreman、默认 PORT，导出 `RUBY_DEBUG_OPEN` / `RUBY_DEBUG_LAZY`，`exec foreman start -f Procfile.dev "$@"`，**没有 `--env /dev/null`**（`tailwindcss/lib/install/dev:3-16`） |
| `vite_rails` v3.0.19（`vite_ruby` v3.9.2） | **否** | `vite: bin/vite dev`（`vite/vite_ruby/lib/vite_ruby/cli/install.rb:77-81`）+ `web: bin/rails s`（`vite/vite_rails/lib/vite_rails/cli.rb:28-35`） | 不写 `bin/dev`；裸 Rails 项目装完后 `bin/dev` 仍是那一行 `exec ./bin/rails server`，需自己用 foreman/Overmind 启动 `Procfile.dev` 或手工改 `bin/dev` |

几个容易忽略的细节：

- `Procfile.dev` 是**追加**语义：已有文件就 `append_to_file`，没有才从模板复制（`jsbundling/lib/install/install_procfile.rb:1-8`、`cssbundling/lib/install/install.rb:48-56`、`tailwindcss/lib/install/install_tailwindcss.rb:40-48`）；而 `bin/dev` 是**覆盖**语义。同时装多个前端 gem 时，`Procfile.dev` 会累积条目，但只有最后安装的那个 gem 的 `bin/dev` 生效——例如先装 `jsbundling-rails` 再装 `tailwindcss-rails`，会保留 `js:` 条目、丢掉 `--env /dev/null`。装完先 `cat bin/dev Procfile.dev` 核对。
- 安装器与 `bin/dev` 都可能执行 `gem install foreman`（安装时在 `jsbundling/lib/install/install_procfile.rb:7-8`，运行时在 `jsbundling/lib/install/dev:3-6`）。foreman 是全局 gem，不在 `Gemfile.lock` 里；离线环境或 devcontainer 镜像里没有预装 foreman 会直接失败，最好在镜像里预先装好，或改用 Overmind。
- 各安装器生成的 `Procfile.dev` 形态（`jsbundling/lib/install/Procfile.dev:1-2`、`cssbundling/lib/install/Procfile_for_node.dev:1-2`、`tailwindcss/lib/install/Procfile.dev:1-2`）：
  ```procfile
  # jsbundling-rails
  web: env RUBY_DEBUG_OPEN=true bin/rails server
  js: yarn build --watch

  # cssbundling-rails
  web: env RUBY_DEBUG_OPEN=true bin/rails server
  css: yarn build:css --watch

  # tailwindcss-rails
  web: bin/rails server
  css: bin/rails tailwindcss:watch
  ```
  注意 jsbundling/cssbundling 只把 `RUBY_DEBUG_OPEN=true` 加在 `web` 命令行上，而 tailwind 的 `bin/dev` 把它导出给所有子进程（`tailwindcss/lib/install/dev:11-14`）。

**foreman 接手之后做了什么。**

1. `bin/dev` 里 `PORT="${PORT:-3000}"` 只在 `PORT` 未设置或为空时填默认值；`"$@"` 被追加到 `foreman start` 参数末尾。因此 `bin/dev web` 会变成 `foreman start ... web`，只启动 `web` 这一个 formation；`bin/dev -p 4000` 会把 `-p` 传给 foreman。
2. `foreman start` 的流程是：检查 `Procfile.dev` 存在 → 加载 env 文件 → 解析 Procfile → 默认 formation `all=1` → `engine.start`（`foreman/lib/foreman/cli.rb:41-46`）。
3. Procfile 解析只认 `^([A-Za-z0-9_-]+):\s*(.+)$` 的行，空行和注释被忽略（`foreman/lib/foreman/procfile.rb:92-98`）；每个条目默认起一个子进程，日志名是 `web.1`、`js.1`、`css.1` 这种形式。
4. **端口分配**：基础端口优先级是 `-p` > env 文件里的 `PORT` > 当前环境 `ENV["PORT"]` > `5000`（`foreman/lib/foreman/engine.rb:271-285`）；每个条目再按在 Procfile 里的顺序加 `index * 100`，多实例再加 `instance - 1`。foreman 给每个子进程显式写入 `PORT` 和 `PS`（`foreman/lib/foreman/engine.rb:362-378`），所以默认情况下 `web` 拿到 3000、`js` 3100、`css` 3200；`bin/dev -p 4000` 则变成 4000 / 4100 / 4200。Vite 的 dev server 端口来自自己的配置文件（默认 3036），并不跟随 foreman 分配的端口。
5. **输出与生命周期**：子进程的 stdout/stderr 合并进管道，由 foreman 按行加上 `HH:MM:SS web.1 |` 前缀再输出（`foreman/lib/foreman/engine/cli.rb:56-67`、`foreman/lib/foreman/process.rb:48-55`）。因为不是每个进程一个 TTY，`debug` gem 远程调试要开 `RUBY_DEBUG_OPEN`（`rdbg -A` 附着）。信号处理上，foreman 捕获 `INT` / `TERM` / `HUP`；**任意一个子进程退出**就会跳出主循环（`foreman/lib/foreman/engine.rb:422-440`），随后给所有子进程发 `SIGTERM`，默认等待 5 秒（`foreman/lib/foreman/cli.rb:20-27`），超时后 `SIGKILL`（`foreman/lib/foreman/engine.rb:464-492`）。foreman 不会自动重启挂掉的进程——`js` watcher 因语法错误退出，Rails 也会被一起停掉；这是与 Puma 插件/容器编排最大的差别。

**`.env` 与 `--env /dev/null` 的差别（容易踩的坑）。** `foreman start` 默认会在项目根目录找 `.env` 并加载（`foreman/lib/foreman/cli.rb:153-161`），它自带的解析器只认行首 `KEY=VALUE`，不处理 `export`、行内注释或复杂转义（`foreman/lib/foreman/env.rb:7-20`），然后把值注入子进程环境。`jsbundling-rails` 和 `cssbundling-rails` 传 `--env /dev/null`，等于让 foreman 读一个空文件：`.env` 交给 `dotenv-rails` 处理，同时保证 `bin/dev` 导出的 `PORT=3000` 不会被 `.env` 里的 `PORT` 覆盖。`tailwindcss-rails` 的 `bin/dev` 没有传 `--env /dev/null`，所以它既会自己读 `.env`，又可能因为 `.env` 里的 `PORT` 改变 foreman 基础端口（`base_port` 先看 env 文件里的 `PORT`，再看 `ENV`，`foreman/lib/foreman/engine.rb:283-285`）；如果项目同时用了 `dotenv-rails`，还会出现两套 `.env` 解析器。建议团队统一：要么 `.env` 只交给 `dotenv-rails`，并给 `bin/dev` 补上 `--env /dev/null`；要么不用 dotenv，只让 foreman 加载 `.env`。

**Tailwind 的另一条路：Puma 插件。** 如果只是 Tailwind watch，可以在 `config/puma.rb` 里加 `plugin :tailwindcss if ENV.fetch("RAILS_ENV", "development") == "development"`，Puma 启动时会 fork 子进程执行 `bin/rails tailwindcss:watch`（`tailwindcss/lib/puma/plugin/tailwindcss.rb:7-31`），这样只跑 `bin/rails server` 单进程即可，不再需要 foreman 和 `Procfile.dev`。watch 任务最终调用 tailwind 二进制并加 `-w`（`tailwindcss/lib/tailwindcss/commands.rb:24-28`、`tailwindcss/lib/tasks/build.rake:14-27`），并且 `assets:precompile` 会挂上 `tailwindcss:build`（`tailwindcss/lib/tasks/build.rake:35`）。

**实用建议与排查顺序。**

- 只想跑 web（挂断点、看干净日志）用 `bin/dev web`；需要真正的 TTY、可附着调试或单独重启某个进程，用 `overmind start -f Procfile.dev` + `overmind connect web`。
- 装完 `vite_rails` 发现 `bin/dev` 仍是单行脚本，这是正常的：手动 `foreman start -f Procfile.dev`，或把 `bin/dev` 改成 foreman 版本。Vite dev server 默认监听 3036，由 `ViteRuby::DevServerProxy` 在 Rails 开发中间件里代理（`vite/vite_ruby/lib/vite_ruby/dev_server_proxy.rb:17-24`）。

前端方案在开发期的差别：

| 方案 | 开发期进程 | 生产构建 | 适用场景 |
| --- | --- | --- | --- |
| `importmap-rails`（默认） | 无需额外进程 | Propshaft 指纹，无构建步骤 | #NOBUILD，不需要转译 |
| `jsbundling-rails`（esbuild / bun / rollup / webpack） | `Procfile.dev` 里的 `js: ... --watch` | 构建到 `app/assets/builds` 后 `assets:precompile` | TypeScript、JSX、npm 依赖 |
| `cssbundling-rails` / `tailwindcss-rails` / `dartsass-rails` | `css: ... --watch` | Dockerfile 里构建 | Tailwind / Sass |
| `vite_rails` | `vite: bin/vite dev` + `web: bin/rails s`（安装器不替换 `bin/dev`） | 预编译阶段执行 Vite 构建 | 需要 HMR 或现代前端工具链 |

打包器产物统一落在 `app/assets/builds/`（加 `.gitkeep`，内容 gitignore），由 Propshaft 生成带指纹的资源。

<details markdown="1">
<summary>English</summary>

A reproducible development setup flow:

1. **Pin the toolchain.** Commit `.ruby-version` and the Ruby constraint in `Gemfile`; commit `.node-version` / `package.json` + lockfile when using a Node bundler; pin the database image major version (e.g. `postgres:17`) instead of `latest`. Use rbenv / asdf / mise, or the devcontainer option below.
2. **Provide services.** Rails 8 defaults to SQLite (no external service in development). With Postgres or MySQL, start it from `compose.yml` with a named volume and a healthcheck. Redis is only needed if you still use Sidekiq or similar; the Solid trifecta uses the database directly.
3. **Config and secrets.** Read host, port, user and password for development/test from environment variables in `config/database.yml`; commit `.env.example` and gitignore `.env` and `master.key`; load `.env` with `dotenv-rails`; keep non-secret config in `config/application.rb` or `config/environments/*.rb`.
4. **Bootstrap once.** Run `bin/setup`. Put project-specific steps (copying `.env.example`, waiting for the database healthcheck, seeding) into `bin/setup` so fresh machines and CI follow the same path; make `db/seeds.rb` idempotent with `find_or_create_by!`.
5. **Start.** Use `bin/dev` when JS/CSS watchers are needed; with importmap + Propshaft, `bin/rails server` is enough. For `Procfile.dev`, foreman works; tmux users prefer Overmind: `overmind start -f Procfile.dev`, then `overmind connect web` to attach a debugger to the server process. `--env /dev/null` stops foreman from re-reading `.env` (dotenv already loaded it); see the subsection below for how each installer differs.
6. **Debug and test.** `RUBY_DEBUG_OPEN=true` + `rdbg -A`, `web-console`, `bin/rails console`; before tests run `RAILS_ENV=test bin/rails db:prepare`, then `bin/rails test`; on Rails 8.1 projects simply run `bin/ci`.
7. **Optional: containerised development.** Evil Martians' "Ruby on Whales" splits the environment into a Dockerfile + `compose.yml` + `dip.yml`; VS Code Dev Containers can pass `DB_HOST=db` from compose. Either way, keep `bin/setup` and `bin/dev` as the single entry points instead of maintaining two workflows.

### Inside `bin/dev`: from a one-line shim to a multi-process launcher

**Bare Rails 8.1 is just an `exec` shim.** The generated `bin/dev` is a single line, `exec "./bin/rails", "server", *ARGV` (`rails/railties/lib/rails/generators/rails/app/templates/bin/dev.tt:1`). `exec` replaces the shell process, so there is no extra parent: Ctrl-C, `TERM` and the exit status go straight to Puma. `*ARGV` is forwarded verbatim, so `bin/dev -p 4000` is equivalent to `bin/rails server -p 4000`. `bin/setup` also finishes with `exec "bin/dev"` (`rails/railties/lib/rails/generators/rails/app/templates/bin/setup.tt:43`), which is why setup ends up in the server. No `Procfile.dev`, no foreman, no watcher.

**The frontend gem installers replace it, not Rails itself.** The JS/CSS options of `rails new` invoke the matching install task (`rails/railties/lib/rails/generators/app_base.rb:713-738`), and those tasks overwrite `bin/dev` with `force: true` after writing `Procfile.dev`:

| Installer (version checked) | Replaces `bin/dev`? | Appends to `Procfile.dev` | Key behaviour of generated `bin/dev` |
| --- | --- | --- | --- |
| `jsbundling-rails` v1.3.1 | Yes (`jsbundling/lib/install/install.rb:35-36`) | `js: yarn build --watch` (`jsbundling/lib/install/install_procfile.rb:1-5`) | Installs `foreman` via `gem install` if missing; defaults `PORT=3000`; `exec foreman start -f Procfile.dev --env /dev/null "$@"` (`jsbundling/lib/install/dev:3-11`) |
| `cssbundling-rails` v1.4.3 | Yes (`cssbundling/lib/install/install.rb:58-59`) | `css: yarn build:css --watch` or `bun run build:css --watch` (`cssbundling/lib/install/install.rb:48-52`) | Same 11-line script as jsbundling (`cssbundling/lib/install/dev:3-11`) |
| `tailwindcss-rails` v4.4.0 | Yes (`tailwindcss/lib/install/install_tailwindcss.rb:50-52`) | `css: bin/rails tailwindcss:watch` (`tailwindcss/lib/install/install_tailwindcss.rb:40-44`) | Checks foreman, defaults PORT, exports `RUBY_DEBUG_OPEN` / `RUBY_DEBUG_LAZY`, `exec foreman start -f Procfile.dev "$@"`, **without `--env /dev/null`** (`tailwindcss/lib/install/dev:3-16`) |
| `vite_rails` v3.0.19 (`vite_ruby` v3.9.2) | **No** | `vite: bin/vite dev` (`vite/vite_ruby/lib/vite_ruby/cli/install.rb:77-81`) + `web: bin/rails s` (`vite/vite_rails/lib/vite_rails/cli.rb:28-35`) | Does not write `bin/dev`; a bare Rails app keeps the one-line `exec ./bin/rails server` after installation, so run `foreman start -f Procfile.dev` yourself or replace `bin/dev` manually |

Details that are easy to miss:

- `Procfile.dev` uses **append** semantics: append if the file exists, copy a template otherwise (`jsbundling/lib/install/install_procfile.rb:1-8`, `cssbundling/lib/install/install.rb:48-56`, `tailwindcss/lib/install/install_tailwindcss.rb:40-48`). `bin/dev` uses **overwrite** semantics. Install several frontend gems and the Procfile accumulates entries while only the last installer's `bin/dev` survives — installing `jsbundling-rails` then `tailwindcss-rails` keeps the `js:` entry but drops `--env /dev/null`. Run `cat bin/dev Procfile.dev` after installing.
- Both the installers and `bin/dev` may run `gem install foreman` (at install time in `jsbundling/lib/install/install_procfile.rb:7-8`, at runtime in `jsbundling/lib/install/dev:3-6`). foreman is a global gem, not in `Gemfile.lock`; offline environments or devcontainer images that do not preinstall it fail immediately. Preinstall it in the image, or use Overmind.
- Generated `Procfile.dev` shapes (`jsbundling/lib/install/Procfile.dev:1-2`, `cssbundling/lib/install/Procfile_for_node.dev:1-2`, `tailwindcss/lib/install/Procfile.dev:1-2`):
  ```procfile
  # jsbundling-rails
  web: env RUBY_DEBUG_OPEN=true bin/rails server
  js: yarn build --watch

  # cssbundling-rails
  web: env RUBY_DEBUG_OPEN=true bin/rails server
  css: yarn build:css --watch

  # tailwindcss-rails
  web: bin/rails server
  css: bin/rails tailwindcss:watch
  ```
  jsbundling/cssbundling add `RUBY_DEBUG_OPEN=true` only to the `web` command, whereas Tailwind's `bin/dev` exports it to every child (`tailwindcss/lib/install/dev:11-14`).

**What foreman does after taking over.**

1. In `bin/dev`, `PORT="${PORT:-3000}"` only fills in a default when `PORT` is unset or empty; `"$@"` is appended to the `foreman start` arguments. So `bin/dev web` becomes `foreman start ... web` and starts only the `web` formation; `bin/dev -p 4000` passes `-p` to foreman.
2. `foreman start` checks that `Procfile.dev` exists → loads the env file → parses the Procfile → defaults the formation to `all=1` → calls `engine.start` (`foreman/lib/foreman/cli.rb:41-46`).
3. Procfile parsing accepts only lines matching `^([A-Za-z0-9_-]+):\s*(.+)$`; blank lines and comments are ignored (`foreman/lib/foreman/procfile.rb:92-98`). Each entry becomes one child process by default, logged as `web.1`, `js.1`, `css.1`.
4. **Port assignment**: base port precedence is `-p` > `PORT` from the env file > `ENV["PORT"]` > `5000` (`foreman/lib/foreman/engine.rb:271-285`); each entry adds `index * 100` by Procfile order, plus `instance - 1` for extra instances. foreman explicitly sets `PORT` and `PS` on each child (`foreman/lib/foreman/engine.rb:362-378`), so by default `web` gets 3000, `js` 3100 and `css` 3200; `bin/dev -p 4000` yields 4000 / 4100 / 4200. Vite's dev server port comes from its own config (3036 by default) and does not follow foreman's port.
5. **Output and lifecycle**: child stdout/stderr are merged into a pipe and foreman prefixes each line with `HH:MM:SS web.1 |` (`foreman/lib/foreman/engine/cli.rb:56-67`, `foreman/lib/foreman/process.rb:48-55`). Because there is no TTY per process, remote debugging with the `debug` gem needs `RUBY_DEBUG_OPEN` (attach with `rdbg -A`). foreman handles `INT` / `TERM` / `HUP`; **when any child exits** the main loop breaks (`foreman/lib/foreman/engine.rb:422-440`) and foreman sends `SIGTERM` to all children, waits 5 seconds by default (`foreman/lib/foreman/cli.rb:20-27`), then sends `SIGKILL` (`foreman/lib/foreman/engine.rb:464-492`). foreman never restarts crashed processes — a `js` watcher exiting on a syntax error also stops Rails. That is the biggest difference from the Puma plugin or container orchestration.

**`.env` vs `--env /dev/null` (a common trap).** By default `foreman start` looks for `.env` in the project root and loads it (`foreman/lib/foreman/cli.rb:153-161`). Its parser only accepts `KEY=VALUE` at the start of a line; it does not handle `export`, inline comments or complex escapes (`foreman/lib/foreman/env.rb:7-20`), and it injects those values into child environments. `jsbundling-rails` and `cssbundling-rails` pass `--env /dev/null`, so foreman reads an empty file: `.env` remains `dotenv-rails`' job, and `PORT=3000` exported by `bin/dev` cannot be overridden by a `PORT` in `.env`. `tailwindcss-rails` does **not** pass `--env /dev/null`, so it reads `.env` itself and a `PORT` there can change foreman's base port (`base_port` checks the env file's `PORT` before `ENV`, `foreman/lib/foreman/engine.rb:283-285`); with both dotenv-rails and foreman you get two `.env` parsers. Pick one convention: either let `dotenv-rails` own `.env` and add `--env /dev/null` to `bin/dev`, or skip dotenv and let foreman load `.env`.

**The Tailwind alternative: a Puma plugin.** For Tailwind watch alone, add `plugin :tailwindcss if ENV.fetch("RAILS_ENV", "development") == "development"` to `config/puma.rb`. Puma forks a child running `bin/rails tailwindcss:watch` at boot (`tailwindcss/lib/puma/plugin/tailwindcss.rb:7-31`), so `bin/rails server` alone suffices and no foreman/`Procfile.dev` is needed. The watch task ultimately runs the Tailwind binary with `-w` (`tailwindcss/lib/tailwindcss/commands.rb:24-28`, `tailwindcss/lib/tasks/build.rake:14-27`), and `assets:precompile` is enhanced with `tailwindcss:build` (`tailwindcss/lib/tasks/build.rake:35`).

**Practical advice and troubleshooting order.**

- To run only web (for breakpoints or quieter logs), use `bin/dev web`; for a real TTY, attachable debugging or restarting one process independently, use `overmind start -f Procfile.dev` + `overmind connect web`.
- If `bin/dev` is still the one-line script after installing `vite_rails`, that is expected: run `foreman start -f Procfile.dev` manually, or replace `bin/dev` with a foreman version. The Vite dev server listens on 3036 by default and is proxied in Rails development by `ViteRuby::DevServerProxy` (`vite/vite_ruby/lib/vite_ruby/dev_server_proxy.rb:17-24`).

Frontend options in development:

| Option | Dev process | Production build | When |
| --- | --- | --- | --- |
| `importmap-rails` (default) | none | Propshaft digests, no build | #NOBUILD, no transpilation |
| `jsbundling-rails` (esbuild / bun / rollup / webpack) | `js: ... --watch` in `Procfile.dev` | build into `app/assets/builds`, then `assets:precompile` | TypeScript, JSX, npm packages |
| `cssbundling-rails` / `tailwindcss-rails` / `dartsass-rails` | `css: ... --watch` | build step in Dockerfile | Tailwind / Sass |
| `vite_rails` | `vite: bin/vite dev` + `web: bin/rails s` (installer does not replace `bin/dev`) | Vite build during precompile | HMR or modern frontend tooling |

Bundler output goes to `app/assets/builds/` (keep it gitignored with a `.gitkeep`); Propshaft fingerprints the assets.

</details>

## 四、数据库授权：开发、测试、生产

### 原则

1. **环境隔离**：每个环境独立数据库（最好独立实例或独立主机）；测试库会反复被清空重建，绝不能和开发或生产共用。
2. **最小权限**：运行时角色只拿 DML（`SELECT/INSERT/UPDATE/DELETE` + 序列 `USAGE, SELECT`）；DDL（`CREATE/ALTER/DROP`）只属于迁移角色。这样应用 bug、SQL 注入或被攻破的进程都无法改 schema、删表。
3. **角色分离也是 RLS 的前提**：Postgres 的表所有者默认绕过行级安全（除非 `FORCE ROW LEVEL SECURITY`），所以应用角色不能是表和 schema 的所有者。
4. **开发/测试与生产同构**：三套环境都用同样的「迁移角色 + 运行时角色」结构，权限错误才会在本地和 CI 暴露，而不是上线后才发现。
5. **密码不进代码库**：只用 credentials / 环境变量 / 密钥管理（Kamal 支持 1Password、Bitwarden 等集成）；远程连接加 TLS（如 `sslmode=require`）；定期轮换。

### PostgreSQL

开发与测试（本地图省事，直接用 owner）：

```sql
CREATE ROLE myapp_dev LOGIN PASSWORD 'devpass' CREATEDB;
CREATE DATABASE myapp_development OWNER myapp_dev;
CREATE DATABASE myapp_test        OWNER myapp_dev;
```

生产拆两个角色：

```sql
-- 迁移角色：拥有 schema 与对象，只在发布/迁移步骤使用
CREATE ROLE myapp_migrator LOGIN PASSWORD :'mig_pw' NOSUPERUSER NOCREATEDB NOCREATEROLE;
-- 运行时角色：只做 DML
CREATE ROLE myapp_app      LOGIN PASSWORD :'app_pw' NOSUPERUSER NOCREATEDB NOCREATEROLE;

CREATE DATABASE myapp_production OWNER myapp_migrator;
REVOKE ALL ON DATABASE myapp_production FROM PUBLIC;
GRANT CONNECT ON DATABASE myapp_production TO myapp_migrator, myapp_app;

\connect myapp_production
REVOKE ALL ON SCHEMA public FROM PUBLIC;
GRANT USAGE, CREATE ON SCHEMA public TO myapp_migrator;
GRANT USAGE         ON SCHEMA public TO myapp_app;

-- 已存在的对象
GRANT SELECT, INSERT, UPDATE, DELETE ON ALL TABLES    IN SCHEMA public TO myapp_app;
GRANT USAGE, SELECT                  ON ALL SEQUENCES IN SCHEMA public TO myapp_app;

-- 以后迁移角色新建的对象也要自动授权（漏了这一步，下一次迁移就会让应用报错）
ALTER DEFAULT PRIVILEGES FOR ROLE myapp_migrator IN SCHEMA public
  GRANT SELECT, INSERT, UPDATE, DELETE ON TABLES TO myapp_app;
ALTER DEFAULT PRIVILEGES FOR ROLE myapp_migrator IN SCHEMA public
  GRANT USAGE, SELECT ON SEQUENCES TO myapp_app;
```

几个容易漏的点：

- Solid 的三件套在生产使用额外数据库（`cache` / `queue` / `cable`），每个库都要以 `myapp_migrator` 为 owner 建库并执行同样的授权（或者按库拆角色）。
- 想再收紧，可以在初始化完成后收回 `myapp_app` 对 `schema_migrations` 的写权限；Rails 运行时只需要读它。
- **把 `db:migrate` 指到迁移角色**：Rails 没有原生的「迁移角色」配置项，通用做法是给迁移单独一个环境变量，通过 `DATABASE_URL` 覆盖：

  ```procfile
  web: bundle exec puma -C config/puma.rb
  migrate: DATABASE_URL="${DATABASE_URL_MIGRATIONS:?set DATABASE_URL_MIGRATIONS}" bundle exec rails db:migrate
  ```

  本地用 `foreman run migrate`；生产把「带 `DATABASE_URL_MIGRATIONS` 执行 `bin/rails db:migrate`」作为独立的发布步骤。
- **`db:prepare` 自动迁移的坑**：Rails 8 的 Docker entrypoint 在启动 `./bin/rails server` 前会执行 `./bin/rails db:prepare`。如果 Web 容器用的是运行时角色，它没有 DDL 权限，自动迁移必然失败；如果给它 DDL 权限，角色分离就失去意义。正确做法是覆盖 entrypoint 去掉这一步，用迁移角色凭据单独跑发布任务/容器。
- **schema dump 不带 GRANT**：Active Record 的 PostgreSQL 任务调用 `pg_dump --schema-only --no-privileges --no-owner`（`rails/activerecord/lib/active_record/tasks/postgresql_database_tasks.rb:40`），所以 `schema.rb` 和 `structure.sql` 都不会保存授权和 owner。授权要放在版本化的运维脚本（Terraform / Ansible / 初始化 SQL）里，或者在迁移角色下执行幂等的 `GRANT` 迁移。测试库尤其要注意：每次从 schema 重建后要重新执行授权脚本，否则权限/RLS 测试要么跑不起来，要么在错误角色下静默通过。
- **RLS**：在迁移里 `ENABLE ROW LEVEL SECURITY` 并 `CREATE POLICY ... TO myapp_app`；应用角色不是表 owner，策略才会生效。请求内用 `SET LOCAL app.customer_id = ...` 之类的会话变量传递租户。

### MySQL

```sql
-- 开发与测试
CREATE DATABASE myapp_development CHARACTER SET utf8mb4;
CREATE DATABASE myapp_test        CHARACTER SET utf8mb4;
CREATE USER 'myapp_dev'@'localhost' IDENTIFIED BY 'devpass';
GRANT ALL PRIVILEGES ON myapp_development.* TO 'myapp_dev'@'localhost';
GRANT ALL PRIVILEGES ON myapp_test.*        TO 'myapp_dev'@'localhost';

-- 生产运行时（不给 DDL）
CREATE USER 'myapp_app'@'10.%' IDENTIFIED BY '...';
GRANT SELECT, INSERT, UPDATE, DELETE, CREATE TEMPORARY TABLES, EXECUTE, SHOW VIEW
  ON myapp_production.* TO 'myapp_app'@'10.%';

-- 生产迁移
CREATE USER 'myapp_migrator'@'10.%' IDENTIFIED BY '...';
GRANT SELECT, INSERT, UPDATE, DELETE, CREATE, ALTER, DROP, INDEX, REFERENCES,
      CREATE TEMPORARY TABLES, LOCK TABLES, CREATE VIEW, SHOW VIEW, TRIGGER
  ON myapp_production.* TO 'myapp_migrator'@'10.%';
```

要点：按来源主机限制账号（`'user'@'10.%'`），不给 `*.*` 全局权限；建外键需要 `REFERENCES`；MySQL 的 DDL 不是事务性的，迁移失败可能留下半截结构，迁移角色分离更重要；`DATABASE_URL_MIGRATIONS` 的发布步骤在 MySQL 下同样适用。

### SQLite 生产（Rails 8 默认）

SQLite 没有角色概念，安全边界是文件系统：应用用独立 OS 用户运行，目录权限 `700`/`600`，每个环境独立目录，不与其他进程共享数据文件路径；使用 Rails 默认的 WAL 模式；备份用 `sqlite3 .backup` 或 Litestream。Solid 的 `primary` / `cache` / `queue` / `cable` 是多个文件，备份要一起覆盖。

### 开发/测试防误连生产

在初始化器或 `bin/rails` 包装里加启动校验：当 `RAILS_ENV != "production"` 时，比对数据库主机、库名、`DATABASE_URL` 是否命中生产标识，命中直接拒绝启动；`test` 环境无条件拒绝。开发期需要看生产数据时，只允许显式开启的**只读副本角色**。这比口头约定或 `.env` 分离可靠得多。

<details markdown="1">
<summary>English</summary>

### Principles

1. **Environment isolation**: one database per environment, ideally separate instances/hosts. The test database is wiped and rebuilt constantly and must never be shared.
2. **Least privilege**: the runtime role gets DML only (`SELECT/INSERT/UPDATE/DELETE` plus sequence `USAGE, SELECT`); DDL (`CREATE/ALTER/DROP`) belongs exclusively to the migration role. Application bugs, SQL injection or a compromised process then cannot alter the schema or drop tables.
3. **Role separation is also what makes RLS work**: in Postgres, table owners bypass row-level security unless `FORCE ROW LEVEL SECURITY` is set, so the app role must not own the tables or schema.
4. **Dev/test mirror production**: use the same migration-role + runtime-role structure in all environments so permission errors surface locally and in CI instead of after deploy.
5. **No passwords in the repo**: credentials, environment variables or a secrets manager (Kamal integrates with 1Password, Bitwarden, etc.); require TLS for remote connections (`sslmode=require`); rotate regularly.

### PostgreSQL

Development/test (convenient, owner role):

```sql
CREATE ROLE myapp_dev LOGIN PASSWORD 'devpass' CREATEDB;
CREATE DATABASE myapp_development OWNER myapp_dev;
CREATE DATABASE myapp_test        OWNER myapp_dev;
```

Production, two roles:

```sql
-- Migration role: owns schema and objects, used only by the release/migration step
CREATE ROLE myapp_migrator LOGIN PASSWORD :'mig_pw' NOSUPERUSER NOCREATEDB NOCREATEROLE;
-- Runtime role: DML only
CREATE ROLE myapp_app      LOGIN PASSWORD :'app_pw' NOSUPERUSER NOCREATEDB NOCREATEROLE;

CREATE DATABASE myapp_production OWNER myapp_migrator;
REVOKE ALL ON DATABASE myapp_production FROM PUBLIC;
GRANT CONNECT ON DATABASE myapp_production TO myapp_migrator, myapp_app;

\connect myapp_production
REVOKE ALL ON SCHEMA public FROM PUBLIC;
GRANT USAGE, CREATE ON SCHEMA public TO myapp_migrator;
GRANT USAGE         ON SCHEMA public TO myapp_app;

-- Existing objects
GRANT SELECT, INSERT, UPDATE, DELETE ON ALL TABLES    IN SCHEMA public TO myapp_app;
GRANT USAGE, SELECT                  ON ALL SEQUENCES IN SCHEMA public TO myapp_app;

-- Future objects created by the migration role (skip this and the next migration breaks the app)
ALTER DEFAULT PRIVILEGES FOR ROLE myapp_migrator IN SCHEMA public
  GRANT SELECT, INSERT, UPDATE, DELETE ON TABLES TO myapp_app;
ALTER DEFAULT PRIVILEGES FOR ROLE myapp_migrator IN SCHEMA public
  GRANT USAGE, SELECT ON SEQUENCES TO myapp_app;
```

Common omissions:

- Solid's trifecta uses extra databases in production (`cache`, `queue`, `cable`). Create each with `owner = myapp_migrator` and apply the same grants (or use per-database roles).
- For extra tightening, revoke write access to `schema_migrations` from `myapp_app` after setup; Rails only needs to read it at runtime.
- **Pointing `db:migrate` at the migration role**: Rails has no native "migration role" setting. The common pattern is a dedicated env var overriding `DATABASE_URL`:

  ```procfile
  web: bundle exec puma -C config/puma.rb
  migrate: DATABASE_URL="${DATABASE_URL_MIGRATIONS:?set DATABASE_URL_MIGRATIONS}" bundle exec rails db:migrate
  ```

  Locally run `foreman run migrate`; in production run `bin/rails db:migrate` with `DATABASE_URL_MIGRATIONS` as a separate release step.
- **The `db:prepare` trap**: the Rails 8 Docker entrypoint runs `./bin/rails db:prepare` before starting `./bin/rails server`. If the web container uses the runtime role, automatic migration fails (no DDL); granting it DDL defeats the split. Override the entrypoint to drop that step, and run migrations as a dedicated release job/container with migration credentials.
- **Schema dumps drop grants**: Active Record's PostgreSQL task calls `pg_dump --schema-only --no-privileges --no-owner` (`rails/activerecord/lib/active_record/tasks/postgresql_database_tasks.rb:40`), so neither `schema.rb` nor `structure.sql` preserves grants or ownership. Keep grants in versioned provisioning (Terraform / Ansible / init SQL), or in idempotent `GRANT` migrations run as the migration role. This matters most for the test database: re-apply the grant script after every schema rebuild, otherwise permission/RLS tests either fail to run or silently pass under the wrong role.
- **RLS**: in migrations run `ENABLE ROW LEVEL SECURITY` and `CREATE POLICY ... TO myapp_app`; policies only apply because the app role is not the table owner. Pass tenant context inside a transaction with `SET LOCAL app.customer_id = ...`.

### MySQL

```sql
-- Development and test
CREATE DATABASE myapp_development CHARACTER SET utf8mb4;
CREATE DATABASE myapp_test        CHARACTER SET utf8mb4;
CREATE USER 'myapp_dev'@'localhost' IDENTIFIED BY 'devpass';
GRANT ALL PRIVILEGES ON myapp_development.* TO 'myapp_dev'@'localhost';
GRANT ALL PRIVILEGES ON myapp_test.*        TO 'myapp_dev'@'localhost';

-- Production runtime (no DDL)
CREATE USER 'myapp_app'@'10.%' IDENTIFIED BY '...';
GRANT SELECT, INSERT, UPDATE, DELETE, CREATE TEMPORARY TABLES, EXECUTE, SHOW VIEW
  ON myapp_production.* TO 'myapp_app'@'10.%';

-- Production migrations
CREATE USER 'myapp_migrator'@'10.%' IDENTIFIED BY '...';
GRANT SELECT, INSERT, UPDATE, DELETE, CREATE, ALTER, DROP, INDEX, REFERENCES,
      CREATE TEMPORARY TABLES, LOCK TABLES, CREATE VIEW, SHOW VIEW, TRIGGER
  ON myapp_production.* TO 'myapp_migrator'@'10.%';
```

Notes: restrict accounts by source host (`'user'@'10.%'`) and never grant `*.*`; creating foreign keys needs `REFERENCES`; MySQL DDL is non-transactional, so a failed migration can leave half-applied structure — role separation matters even more; the `DATABASE_URL_MIGRATIONS` release step applies to MySQL as well.

### Production SQLite (Rails 8 default)

SQLite has no roles; the security boundary is the filesystem. Run the app as a dedicated OS user, use `700`/`600` directory/file permissions, keep a separate directory per environment, never share the data file path with other processes, keep Rails' default WAL mode, and back up with `sqlite3 .backup` or Litestream. Solid's `primary` / `cache` / `queue` / `cable` are separate files — back up all of them.

### Preventing dev/test from reaching production

Add a boot check in an initializer or `bin/rails` wrapper: when `RAILS_ENV != "production"`, compare the database host, database name and `DATABASE_URL` against known production identifiers and refuse to boot on a match; the `test` environment always refuses. If development needs production data, allow only an explicitly opted-in **read-only replica role**. This is far more reliable than verbal convention or separate `.env` files.

</details>

## 五、开发与生产：前后端进程怎么起、怎么管

### 开发期

- 一个入口：`bin/dev`。它通过 `Procfile.dev` 同时启动 web（Puma）、JS/CSS watcher，以及可选的 `worker: bin/jobs`（Solid Queue）。默认 importmap 项目不需要任何 watcher，`bin/rails server` 即可。
- 后台任务：开发期用 Solid Queue 时把 worker 加进 `Procfile.dev`，或开启 Puma 插件；Solid Queue 开发期轮询日志较多时可用 `config.solid_queue.silence_polling = true` 静音。
- 调试：`bin/rails console`、`RUBY_DEBUG_OPEN=true` 配合 `rdbg -A`、`web-console`；`/up` 是不经过完整中间件栈的健康检查端点。

### 生产环境

- **构建**：Rails 8 Dockerfile 多阶段构建，构建期预编译资源（`SECRET_KEY_BASE_DUMMY=1 ./bin/rails assets:precompile`），运行期注入 `RAILS_MASTER_KEY`；Gem 与 bootsnap 缓存分层，镜像可复现。
- **Web 进程**：`./bin/thrust ./bin/rails server`，由 Thruster 挡在 Puma 前面做静态资源缓存、压缩和 X-Sendfile，小到中型部署不需要额外的 Nginx；Puma 通过 `WEB_CONCURRENCY`、`RAILS_MAX_THREADS` 调整并发。
- **后台任务**：Solid Queue 默认作为 Puma 插件运行（生成的 `deploy.yml` 里设置 `SOLID_QUEUE_IN_PUMA: true`，`config/puma.rb` 在检测到该环境变量时 `plugin :solid_queue`）；规模变大或需要独立扩缩容时，拆成单独容器运行 `bin/jobs`。Rails 8.1 的 Active Job Continuations 正好配合 Kamal 默认约 30 秒的优雅停机窗口：长任务把进度存进 cursor，中断后从断点继续。
- **部署**：Kamal 2 是 Rails 8 的默认部署工具：`kamal setup` 初始化服务器，`kamal deploy` 做零停机发布，kamal-proxy 负责 Let's Encrypt 证书与多应用路由；密钥通过 `.kamal/secrets`（可接 1Password / Bitwarden 等）注入。不用 Kamal 时，等价的组合是 Docker Compose + Nginx（或 Caddy）+ systemd。
- **迁移顺序**：把「用 `DATABASE_URL_MIGRATIONS` 跑 `bin/rails db:migrate`」作为发布前置步骤，保证新代码上线前 schema 已就绪；配合 Expand/Contract 与 `strong_migrations` 让滚动发布期间新旧代码共存。
- **资源与缓存**：Propshaft 指纹文件名 + 生产环境 `public_file_server.headers` 的 `max-age=1 year`；需要时设置 `config.asset_host` 接 CDN。
- **可观测与备份**：日志输出到 STDOUT 并带 `request_id`，Rails 8.1 可用 `Rails.event.notify(...)` 输出结构化事件；`/up` 作为健康检查；数据库/SQLite 文件定期备份并做恢复演练。

<details markdown="1">
<summary>English</summary>

### Development

- One entry point: `bin/dev`. Through `Procfile.dev` it starts web (Puma), JS/CSS watchers and optionally `worker: bin/jobs` (Solid Queue). With importmap, no watcher is needed: `bin/rails server` is enough.
- Background jobs: when using Solid Queue in development, add the worker to `Procfile.dev` or enable the Puma plugin; if polling is noisy, set `config.solid_queue.silence_polling = true`.
- Debugging: `bin/rails console`, `RUBY_DEBUG_OPEN=true` with `rdbg -A`, `web-console`; `/up` is a health endpoint that bypasses most of the middleware stack.

### Production

- **Build**: the Rails 8 Dockerfile is multi-stage and precompiles assets at build time (`SECRET_KEY_BASE_DUMMY=1 ./bin/rails assets:precompile`); runtime injects `RAILS_MASTER_KEY`; gems and bootsnap caches are layered for reproducible images.
- **Web process**: `./bin/thrust ./bin/rails server`, with Thruster in front of Puma for static asset caching, compression and X-Sendfile — no extra Nginx needed for small/medium deployments. Tune Puma with `WEB_CONCURRENCY` and `RAILS_MAX_THREADS`.
- **Background jobs**: Solid Queue runs as a Puma plugin by default (generated `deploy.yml` sets `SOLID_QUEUE_IN_PUMA: true`; `config/puma.rb` enables `plugin :solid_queue` when the env var is present). When scale grows or you need independent scaling, run a separate container with `bin/jobs`. Rails 8.1's Active Job Continuations pairs with Kamal's default ~30-second graceful shutdown: long jobs persist a cursor and resume from the last completed step.
- **Deploy**: Kamal 2 is the Rails 8 default: `kamal setup` provisions servers, `kamal deploy` ships zero-downtime releases, kamal-proxy handles Let's Encrypt certificates and multi-app routing, and `.kamal/secrets` injects secrets (with 1Password / Bitwarden integrations). Without Kamal, the equivalent is Docker Compose + Nginx (or Caddy) + systemd.
- **Migration order**: run `bin/rails db:migrate` with `DATABASE_URL_MIGRATIONS` as a pre-release step so the schema is ready before new code takes traffic; use Expand/Contract and `strong_migrations` so old and new code coexist during rolling deploys.
- **Assets and caching**: Propshaft fingerprinted filenames plus production `public_file_server.headers` (`max-age=1 year`); set `config.asset_host` for a CDN when needed.
- **Observability and backups**: logs to STDOUT tagged with `request_id`, Rails 8.1 `Rails.event.notify(...)` for structured events, `/up` as the health check, regular database/SQLite backups with restore drills.

</details>

## 六、落地清单

| 场景 | 动作 |
| --- | --- |
| 新机器 / 新同事 | 固定 `.ruby-version` 与依赖镜像；`bin/setup` 一键准备；`bin/dev` 启动 |
| 本地依赖数据库 | `compose.yml` 起 Postgres/MySQL，固定大版本 + 命名卷 + healthcheck；或用默认 SQLite |
| CI | `bin/setup --skip-server` + `bin/ci`；Rails 8.1 项目直接复用 `config/ci.rb` |
| 防止误连生产 | 启动校验 + `test` 无条件拒绝 + 开发只允许显式开启的只读副本 |
| PostgreSQL 生产 | `myapp_migrator`（owner，DDL）与 `myapp_app`（DML）；`ALTER DEFAULT PRIVILEGES`；Solid 附加库同样授权 |
| MySQL 生产 | `myapp_app` 只给 DML + `CREATE TEMPORARY TABLES`/`EXECUTE`/`SHOW VIEW`；`myapp_migrator` 补 DDL；按来源主机限制账号 |
| 迁移发布 | 用 `DATABASE_URL_MIGRATIONS` 执行 `bin/rails db:migrate`；覆盖 Docker entrypoint 里的自动 `db:prepare` |
| 测试库授权丢失 | 遵守「schema dump 不带 GRANT」；每次 schema 加载后重跑授权脚本 |
| 生产进程管理 | `./bin/thrust ./bin/rails server` + Solid Queue（Puma 插件或独立 `bin/jobs` 容器）；Kamal 2 部署 |
| 密钥 | credentials / `RAILS_MASTER_KEY` / `.kamal/secrets`；`.env*` 与 `master.key` 不入库 |

<details markdown="1">
<summary>English</summary>

| Case | Action |
| --- | --- |
| New machine / new developer | Pin `.ruby-version` and dependency images; one-shot `bin/setup`; start with `bin/dev` |
| Local database dependency | `compose.yml` with pinned Postgres/MySQL major version, named volume and healthcheck; or use default SQLite |
| CI | `bin/setup --skip-server` + `bin/ci`; Rails 8.1 projects reuse `config/ci.rb` |
| Prevent prod access | Boot-time guard + unconditional refusal in `test` + explicit read-only replica only in development |
| PostgreSQL production | `myapp_migrator` (owner, DDL) and `myapp_app` (DML); `ALTER DEFAULT PRIVILEGES`; grant Solid's extra databases too |
| MySQL production | `myapp_app` gets DML plus `CREATE TEMPORARY TABLES`/`EXECUTE`/`SHOW VIEW`; `myapp_migrator` adds DDL; restrict accounts by source host |
| Migration release | Run `bin/rails db:migrate` with `DATABASE_URL_MIGRATIONS`; override the automatic `db:prepare` in the Docker entrypoint |
| Lost grants in test DB | Remember schema dumps carry no grants; re-run the grant script after every schema load |
| Production process management | `./bin/thrust ./bin/rails server` + Solid Queue (Puma plugin or separate `bin/jobs` container); deploy with Kamal 2 |
| Secrets | Credentials / `RAILS_MASTER_KEY` / `.kamal/secrets`; keep `.env*` and `master.key` out of git |

</details>

## 参考

- [Getting Started with Rails](https://guides.rubyonrails.org/getting_started.html) · [Configuring Rails Applications](https://guides.rubyonrails.org/configuring.html) · [Rails Command Line](https://guides.rubyonrails.org/command_line.html) · [Active Record and PostgreSQL](https://guides.rubyonrails.org/active_record_postgresql.html) · [Multiple Databases](https://guides.rubyonrails.org/active_record_multiple_databases.html) · [Asset Pipeline](https://guides.rubyonrails.org/asset_pipeline.html) · [Working with JavaScript in Rails](https://guides.rubyonrails.org/working_with_javascript_in_rails.html) · [Rails 8.1 Release Notes](https://guides.rubyonrails.org/8_1_release_notes.html)
- [The Rails Doctrine](https://rubyonrails.org/doctrine)
- [Rails 8.0: No PaaS Required](https://rubyonrails.org/2024/11/7/rails-8-no-paas-required)（2024-11-07）
- [Rails 8.1: Job continuations, structured events, local CI](https://rubyonrails.org/2025/10/22/rails-8-1)（2025-10-22）
- [Rails World 2024 Opening Keynote — David Heinemeier Hansson](https://www.youtube.com/watch?v=-cEn_83zRFw) · [RubyEvents 页面](https://www.rubyevents.org/talks/opening-keynote-rails-world-2024)
- [Rails World 2025 Opening Keynote — RubyEvents](https://www.rubyevents.org/talks/opening-keynote-rails-world-2025)
- [RailsConf 2025: 10 Costly Database Performance Mistakes](https://www.rubyevents.org/talks/10-costly-database-performance-mistakes-and-how-to-fix-them)
- [Lightning Talks: New and Improved Features in Rails 8.1](https://www.rubyevents.org/talks/lightning-talks-new-and-improved-features-in-rails-8-1)
- [Using Separate Database Users for Migrations in Rails](https://jacopretorius.net/2025/05/using-separate-database-users-for-migrations-in-rails.html)（2025-04-30）
- [pganalyze: Row-Level Security in Ruby on Rails](https://pganalyze.com/blog/postgres-row-level-security-ruby-rails)
- [Grants missing in the test database](https://www.fawkssoftwareconsulting.com/blog/2026/11/your-rls-policies-might-not-be-doing-anything/) · [Proving Isolation: Testing RLS in Rails](https://www.fawkssoftwareconsulting.com/blog/2026/12/rails-postgres-rls-testing/)
- [Procfile.dev, bin/dev, and Rails 7](https://railsnotes.xyz/blog/procfile-bin-dev-rails7) · [Building a better bin/dev script](https://mattbrictson.com/blog/better-bin-dev-script)
- [Ruby on Whales: Docker for Ruby and Rails development](https://evilmartians.com/chronicles/ruby-on-whales-docker-for-ruby-rails-development) · [Dev Containers in Rails](https://www.rorvswild.com/blog/2025/dev-containers-rails) · [Setting up dev containers in Rails](https://jonathanyeong.com/writing/setting-up-rails-dev-containers/)
- [strong_migrations](https://github.com/ankane/strong_migrations)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3) · [`rails/jsbundling-rails@v1.3.1`](https://github.com/rails/jsbundling-rails/tree/v1.3.1) · [`rails/cssbundling-rails@v1.4.3`](https://github.com/rails/cssbundling-rails/tree/v1.4.3) · [`rails/tailwindcss-rails@v4.4.0`](https://github.com/rails/tailwindcss-rails/tree/v4.4.0) · [`ElMassimo/vite_ruby@6df6c968b6756c49d201f24eab1cca1c74bfb252`](https://github.com/ElMassimo/vite_ruby/tree/6df6c968b6756c49d201f24eab1cca1c74bfb252) · [`ddollar/foreman@v0.90.0`](https://github.com/ddollar/foreman/tree/v0.90.0)。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 仓库 | 文件 | 引用位置 | 源码 |
| --- | --- | --- | --- |
| rails/rails | `activerecord/lib/active_record/tasks/postgresql_database_tasks.rb` | L40 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/tasks/postgresql_database_tasks.rb#L40) |
| rails/rails | `railties/lib/rails/generators/rails/app/templates/bin/dev.tt` | L1 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/generators/rails/app/templates/bin/dev.tt#L1) |
| rails/rails | `railties/lib/rails/generators/rails/app/templates/bin/setup.tt` | L43 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/generators/rails/app/templates/bin/setup.tt#L43) |
| rails/rails | `railties/lib/rails/generators/app_base.rb` | L713-L738 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/generators/app_base.rb#L713-L738) |
| rails/jsbundling-rails | `lib/install/install.rb` | L35-L36 | [查看](https://github.com/rails/jsbundling-rails/blob/v1.3.1/lib/install/install.rb#L35-L36) |
| rails/jsbundling-rails | `lib/install/install_procfile.rb` | L1-L5、L1-L8、L7-L8 | [查看](https://github.com/rails/jsbundling-rails/blob/v1.3.1/lib/install/install_procfile.rb#L1-L5) |
| rails/jsbundling-rails | `lib/install/dev` | L3-L6、L3-L11 | [查看](https://github.com/rails/jsbundling-rails/blob/v1.3.1/lib/install/dev#L3-L6) |
| rails/cssbundling-rails | `lib/install/install.rb` | L48-L52、L48-L56、L58-L59 | [查看](https://github.com/rails/cssbundling-rails/blob/v1.4.3/lib/install/install.rb#L48-L52) |
| rails/cssbundling-rails | `lib/install/dev` | L3-L11 | [查看](https://github.com/rails/cssbundling-rails/blob/v1.4.3/lib/install/dev#L3-L11) |
| rails/tailwindcss-rails | `lib/install/install_tailwindcss.rb` | L40-L44、L40-L48、L50-L52 | [查看](https://github.com/rails/tailwindcss-rails/blob/v4.4.0/lib/install/install_tailwindcss.rb#L40-L44) |
| rails/tailwindcss-rails | `lib/install/dev` | L3-L16、L11-L14 | [查看](https://github.com/rails/tailwindcss-rails/blob/v4.4.0/lib/install/dev#L3-L16) |
| ElMassimo/vite_ruby | `vite_ruby/lib/vite_ruby/cli/install.rb` | L77-L81 | [查看](https://github.com/ElMassimo/vite_ruby/blob/6df6c968b6756c49d201f24eab1cca1c74bfb252/vite_ruby/lib/vite_ruby/cli/install.rb#L77-L81) |
| ElMassimo/vite_ruby | `vite_rails/lib/vite_rails/cli.rb` | L28-L35 | [查看](https://github.com/ElMassimo/vite_ruby/blob/6df6c968b6756c49d201f24eab1cca1c74bfb252/vite_rails/lib/vite_rails/cli.rb#L28-L35) |
| rails/jsbundling-rails | `lib/install/Procfile.dev` | L1-L2 | [查看](https://github.com/rails/jsbundling-rails/blob/v1.3.1/lib/install/Procfile.dev#L1-L2) |
| rails/cssbundling-rails | `lib/install/Procfile_for_node.dev` | L1-L2 | [查看](https://github.com/rails/cssbundling-rails/blob/v1.4.3/lib/install/Procfile_for_node.dev#L1-L2) |
| rails/tailwindcss-rails | `lib/install/Procfile.dev` | L1-L2 | [查看](https://github.com/rails/tailwindcss-rails/blob/v4.4.0/lib/install/Procfile.dev#L1-L2) |
| ddollar/foreman | `lib/foreman/cli.rb` | L20-L27、L41-L46、L153-L161 | [查看](https://github.com/ddollar/foreman/blob/v0.90.0/lib/foreman/cli.rb#L20-L27) |
| ddollar/foreman | `lib/foreman/procfile.rb` | L92-L98 | [查看](https://github.com/ddollar/foreman/blob/v0.90.0/lib/foreman/procfile.rb#L92-L98) |
| ddollar/foreman | `lib/foreman/engine.rb` | L271-L285、L283-L285、L362-L378、L422-L440、L464-L492 | [查看](https://github.com/ddollar/foreman/blob/v0.90.0/lib/foreman/engine.rb#L271-L285) |
| ddollar/foreman | `lib/foreman/engine/cli.rb` | L56-L67 | [查看](https://github.com/ddollar/foreman/blob/v0.90.0/lib/foreman/engine/cli.rb#L56-L67) |
| ddollar/foreman | `lib/foreman/process.rb` | L48-L55 | [查看](https://github.com/ddollar/foreman/blob/v0.90.0/lib/foreman/process.rb#L48-L55) |
| ddollar/foreman | `lib/foreman/env.rb` | L7-L20 | [查看](https://github.com/ddollar/foreman/blob/v0.90.0/lib/foreman/env.rb#L7-L20) |
| rails/tailwindcss-rails | `lib/puma/plugin/tailwindcss.rb` | L7-L31 | [查看](https://github.com/rails/tailwindcss-rails/blob/v4.4.0/lib/puma/plugin/tailwindcss.rb#L7-L31) |
| rails/tailwindcss-rails | `lib/tailwindcss/commands.rb` | L24-L28 | [查看](https://github.com/rails/tailwindcss-rails/blob/v4.4.0/lib/tailwindcss/commands.rb#L24-L28) |
| rails/tailwindcss-rails | `lib/tasks/build.rake` | L14-L27、L35 | [查看](https://github.com/rails/tailwindcss-rails/blob/v4.4.0/lib/tasks/build.rake#L14-L27) |
| ElMassimo/vite_ruby | `vite_ruby/lib/vite_ruby/dev_server_proxy.rb` | L17-L24 | [查看](https://github.com/ElMassimo/vite_ruby/blob/6df6c968b6756c49d201f24eab1cca1c74bfb252/vite_ruby/lib/vite_ruby/dev_server_proxy.rb#L17-L24) |

<!-- source-index:end -->
