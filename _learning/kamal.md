---
title: Kamal 工程治理
icon: fas fa-ship
blurb: 五篇把 basecamp/kamal 当 Ruby 工程治理教材读：提交考古、命令对象与文档即 schema 的架构约定、打印机后端与 compose 机房的测试体系、密钥与部署锁与发布供应链，最后一张可迁移清单和三个反例。版本钉在 commit a60ddb08（v2.13.0 之后 1 个提交）。
order: 38
group: engineering
---

Kamal 是一个约 8,600 行 Ruby 的部署工具，却带着 12,000 行测试、2,483 个提交、
92 个 tag 和 187 位贡献者。它值得当教材读的原因不在功能，而在**治理密度**：
每一个工程习惯都能在仓库里找到对应的文件、行号和提交，而不是停在「最佳实践」的口号上。

这个专栏只回答两个问题：**它从零到二是怎么搭起来的**，以及**哪些做法可以原样搬到自己的仓库**。

对照版本统一钉在 `basecamp/kamal` commit `a60ddb0813e0006b872a36f8dc7a6475f3289c64`
（`v2.13.0` 之后 1 个提交，2026-12-18）。正文里的 `file:line` 全部是这个提交的行号，
每篇文末的「源码索引」给出固定 commit 的 permalink；历史事实给 commit 链接，不随主分支漂移。

三条约定：

1. **中文是正文，英文是每节末尾的折叠块**（`<details markdown="1">`）；代码块两边一字不差。
2. **数字可复算**：提交数、文件数、行数、测试数都来自本仓库的 `git log` / `git ls-tree` / `wc -l`，
   文里写清口径，方便你对着自己的 clone 复现。
3. **只写源码和提交里能看到的东西**。作者的意图只在 commit message 明确写了的地方引用，其余标为推断。

## 分章

1. [Kamal 从零搭建史：2,483 个提交里的取舍顺序](/posts/kamal-from-zero-history/) —
   第一天晚上一个竖切片 + 同一天补上测试和集中校验；第二天为了 redaction 把命令改成 argv 数组；
   第 7 天换 Thor、第 13 天上 CI；三个月内加端到端集成测试；改名、39 次 `Extract` 重构，
   再到 2024 年补 RuboCop、配置校验、拆出 kamal-proxy 与 1.x→2.0 升级路径
2. [Kamal 的架构约定：命令对象、配置树与文档即 schema](/posts/kamal-architecture-and-docs-schema/) —
   `Kamal::Commands::*` 只产出 argv 数组、执行交给 CLI；`Configuration` 构造期跑十一条 `ensure_*` 不变量；
   `lib/kamal/configuration/docs/*.yml` 同时是校验 schema、人类文档和 `kamal docs` 的输出；
   `sshkit_with_ext.rb` 里的补丁为什么都是小模块 + 版本门槛
3. [Kamal 的测试与 CI：打印机后端、compose 机房与依赖矩阵](/posts/kamal-testing-and-ci/) —
   `SSHKit::Backend::Printer` 让 885 个测试不碰网络；杀掉 sshkit 的驱逐线程；用精确 argv/env 桩守住
   「密钥不进命令行」；compose 里的 deployer + 三台特权 VM + 本地 TLS registry + Hub 缓存；
   多 Gemfile 矩阵、删 lockfile 再解析、Ruby 3.4 开 frozen-string-literal
4. [Kamal 的安全与发布治理：密钥不进 argv、部署锁与供应链](/posts/kamal-security-release-and-supply-chain/) —
   `Sensitive` 一个对象堵住 inspect/YAML/SSHKit/`kamal config` 四条泄漏路径；`escape_shell_value` 的
   真实 shell 往返测试；registry 密码改成 0600 文件 + `--password-stdin`；部署锁的等待/超时/人工锁区分；
   审计日志与 `KAMAL_*` 标签；`bin/release`、多架构 provenance + SBOM、SHA 钉死的 Actions
5. [从 Kamal 抄什么：十条可迁移实践与三个反例](/posts/kamal-engineering-playbook/) —
   十条能在一周内落到自己仓库的动作（每条给证据和改法），以及三个别照抄的地方：
   全局 `KAMAL` 常量 + 反射 Thor 内部状态、monkey-patch SSHKit/Net::SSH、把集成测试塞进默认 `bin/test`

## 怎么读

- **只想改自己仓库**：直接读第 5 篇的清单，再按需跳回 2–4 篇看证据。
- **带团队做工程治理**：第 1 篇看节奏（什么时候该补什么），第 3 篇看 CI 与测试分层，第 4 篇看安全账本。
- **研究 Ruby 项目怎么组织**：第 2 篇是主线，第 1 篇的 `Extract` 提交是配套的演化记录。
- **已经在用 Kamal 部署**：先看 [Kamal 2.12：`kamal deploy` 到底做了什么](/posts/kamal-2-12-deploy-internals/)
  看运行时流程，再看本专栏看仓库是怎么被治理的。

## 相关专栏

- [Rails World 精读](/learning/rails-talks/) — 其中 [Kamal 2.12 部署链路](/posts/kamal-2-12-deploy-internals/) 是运行时视角的对照
- [Sidekiq 从入门到精通](/learning/sidekiq/) — 另一个「读一个 gem 读到源码行号」的专栏
- [Git 原理与实战](/learning/git/) — 第 1 篇的提交考古用到的对象模型
- [一线工程博客精读](/learning/engineering-blogs/) — 换到公司工程博客的同类取舍
