# 02 · 没有 release 的错误，不可归因

## 现象

想回答一个最基本的问题——**「这个错误是哪个版本引入的？」**——Sentry 答不了。
因为 478 个未解决 issue 里，**478 个的 `firstRelease` 是空**。

```
$ curl ... /issues/?query=is:unresolved | jq '[.[] | select(.firstRelease == null)] | length'
478
```

于是每次排查都退化成同一套手工流程：拿 `firstSeen` 的时间戳 → 翻 CI/CD 的部署记录 →
找落在那个时间窗里的 commit → 猜是哪一个。

## 为什么这件事比它看起来重要

不带 release 的错误聚合，丢掉的不是「一个字段」，而是三件事：

1. **归因**：问题出在「哪个部署」变成了人工考古；
2. **回归检测**：一个已经 resolved 的错误在下一个版本重新出现，Sentry 的
   `regressed` 状态就是靠 release 判断的——没有 release，它只会安静地继续累加；
3. **发布闸门**：没法做「本版本新增错误数 > N 就回滚」这种自动决策，
   因为「本版本新增」这个集合根本不存在。

顺带说一个观察：**这个项目的错误分布极度版本化**——
头部三个 issue 的 `firstSeen → lastSeen` 窗口分别是 3 天、13 天、2 天。
换句话说，错误不是均匀渗出的，它们是**跟着部署脉冲式出现、又跟着修复脉冲式消失**。
这种形态下，「按版本看错误」几乎是唯一有效的视角，而它恰好缺失。

## 改法

**① 后端：release = git sha，一次配置管三个运行时。**

```ruby
# config/initializers/sentry.rb
Sentry.init do |config|
  config.dsn = ENV["SENTRY_DSN"]
  config.release = ENV.fetch("RELEASE_SHA", "dev")     # 部署时注入
  config.environment = ENV.fetch("RAILS_ENV", "development")
end
```

Rails 服务端、Sidekiq worker、`rails runner` 任务都读这个 initializer，
所以只要部署环境里 `RELEASE_SHA` 一致，三处的错误就自动并到同一个 release 下。

**② 前端：SDK 初始化时显式传 release。**

```js
Sentry.init({ dsn, release: window.__RELEASE_SHA__, environment });
```

前端最容易漏，而前端错误恰恰是「版本错配」类问题的第一现场（见 [第 10 章](./10-frontend.md)）。

**③ 部署流水线里创建 release 并绑 commit。**

```bash
sentry-cli releases new "$REV"
sentry-cli releases set-commits "$REV" --auto    # 需要仓库集成
sentry-cli releases finalize "$REV"
```

有了 commit 绑定，Sentry 才能做 suspect commits（“这个错误大概率是这三个 commit 碰的”）。

**④ 把 release 用在两处自动化上。**

- 发布后 30 分钟内，若 `release:$REV` 的新 issue 数超过阈值 → 自动回滚或告警；
- 修复上线时用 `sentry-cli issues resolve --in-next-release`，
  让「下一个版本里如果还出现就自动标 regressed」。

## 检查项

- [ ] 每个运行时（web / worker / 前端 / 定时脚本）都上报了同一个 release 标识
- [ ] release 标识是**不可变**的（commit sha 或 build id，不是 `latest` / 分支名）
- [ ] CI 里有 `releases new/set-commits/finalize` 三步
- [ ] 发布后有一条「新版本新增错误」的自动检查
- [ ] `environment` 也分了（production / staging 混在一起看会毁掉所有指标）

## 一句话

**release 是错误监控的坐标系。** 没有它，你只有一堆带时间戳的异常；
有了它，你才能说「这是这次部署引入的」「这个上周修过又回来了」——
而这两句话是所有发布纪律的起点。

成本：一个 initializer 里两行配置 + CI 里三行命令。
