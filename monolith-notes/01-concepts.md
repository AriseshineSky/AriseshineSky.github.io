# 01 · 概念谱系：单体、模块化单体、微服务、分布式单体

> 对照资料访问日期 **2026-12-08**。本章只建立词汇与判据，不给实现方案。

## 1. 四个词，四个不同的问题

| 词 | 说的是什么 | 判断依据 |
| --- | --- | --- |
| 单体（monolith） | **部署单元**只有一个；代码内部没有强制边界 | 一个 `bundle exec puma` 就能起全站 |
| 模块化单体（modular monolith） | 部署单元仍是一个，但**内部有被强制的边界**，模块只通过公开接口通信 | CI 里有一条会因为「跨包引用」失败的检查 |
| 微服务（microservices） | **部署单元多个**，模块间通信变成网络调用 | 每个服务有自己的发布流水线与失败域 |
| 分布式单体（distributed monolith） | 部署拆开了，耦合没拆开：共享数据库、必须一起发布、一个挂了全挂 | 改一处要同时发几个服务 |

前三个是选择，第四个是事故。把「代码难改」当成「要拆服务」的理由，最容易落进第四格。

「Majestic Monolith」是 DHH 2016 年给出的立场，不是另一种架构：它主张**有意识地**接受单体，而不是被框架默认带成一个大泥球。原文对微服务的态度并不是骂：

> “This is a great pattern. No, really. Not being sarcastic here. If you’re Amazon or Google … it’s a wonderful way to parallelize opportunities for improvement.”
> —— [The Majestic Monolith](https://signalvnoise.com/svn3/the-majestic-monolith/)，2016-02-29

他反对的是**照抄**：组织规模差两个数量级时，适用的模式往往正好相反。

## 2. 模块化单体到底「模块」在哪

Simon Brown 的系列（2013 起，「package by component」，GOTO Berlin 2018 的 *Modular Monoliths*，以及《Clean Architecture》的「The missing chapter」）给了最清楚的定义方式：**模块化与部署单元是两件事**。

他把代码组织方式分四档：

1. **package by layer**：`controllers/`、`services/`、`repositories/` 横向分层。问题是按技术角色切，不按业务切；新人加功能时可以直接从 controller 跳到 repository，绕过 service —— 依赖箭头依然「朝下」，图依然无环，但业务规则被旁路了。
2. **package by feature**：按功能竖切，能「喊出」业务域，但每个 feature 内部仍是分层，跨 feature 的公共能力无处安放。
3. **ports & adapters / 六边形 / 洋葱 / clean**：把 domain 放「里面」，基础设施放「外面」，外面依赖里面。方向明确，但一个业务能力的 controller + service + repository 会散落在两个区域里。
4. **package by component**：**把「一个业务组件」的 web、controller、service、persistence 放进同一个包**，包对外只暴露一个门面（facade）；「里面」的类可以是包私有。这是布朗认为最贴合单体代码库的一种，`OrdersController` 再也无法绕过 `OrdersService` 直接拿 `OrdersRepository`，因为它们在同一个包里、且不允许从包外拿到。

对 Rails 的映射是直接的：`app/models`、`app/controllers`、`app/services` 就是「package by layer」；`app/models/billing/*` + `app/controllers/billing/*` + `app/services/billing/*` 是「按概念散着放」；而 `components/billing/{app/models,app/controllers,...}` 才是 by component。

## 3. 一个可操作的定义

模块化单体 = 同时满足四条：

1. **一个部署单元、一个数据库连接池**（可以先是一个库）；
2. **模块 = 拥有自己数据和行为的目录**，能独立读、独立改；
3. **跨模块只能走公开接口**，且这条规则**由工具或加载器强制**，不是靠 code review 的自觉；
4. **依赖图无环**，并且写在某个可被校验的地方（`package.yml`、engine 的命名空间、gemspec）。

第 3 条是关键分水岭。没有第 3 条时你得到的只是「目录整理得更整齐的单体」——2026 年那篇实测文章把这件事说得很直白：把文件挪到 `packages/` 下本身什么都不改变，Zeitwerk 只加载 autoload path 上的东西，而 Ruby 的常量是全局的（[Modular monolith in Rails: what Packwerk will not fix](https://blog.oxyconit.com/modular-monolith-rails-what-packwerk-will-not-fix/)，2026-08-31）。

## 4. 收益与代价

| 收益（有出处的） | 代价（有出处的） |
| --- | --- |
| 新人只需理解自己那部分；CI 只跑受影响组件的测试；改动只要守住契约就敢动 —— Shopify 2019/2020 给的三个目标 | 一切边界都要人先画出来，工具不替你决定包怎么切；切错了比不切更糟 —— Shopify 2024 复盘 |
| 保留「以后能拆服务」的选择权，今天不付分布式成本 —— David Silva 2026-06 | 静态检查只看得见常量引用，方法调用与对象传递它看不见，容易产生「检查通过但耦合还在」的错觉 —— 同上两篇 |
| 归属清晰后可并行分发全库杂务（如 Rails 升级）—— Shopify 2020 | 边界维护本身是持续成本：todo 燃尽、strict 模式推进、跨包违例的仲裁 |
| 模块间是进程内方法调用，不存在网络失败、最终一致、跨服务事务 —— David Silva | 模块化不解决人的问题；用边界掩盖「没有 owner、没有 review、没有测试」只会给假信心 |

## 5. 什么时候不要做

David Silva 在 2026-06 的版本里专门写了一节「When NOT to build a modular monolith」，四类：

- **应用还小、团队还小**：跨边界碰撞还不是日常痛点时，强制边界是净支出；而且此时**你还不知道真正的 seam 在哪**，猜出来的墙比没有墙更难拆。
- **说不出域的名字**：团队对「模块是哪些」没有共识时，模块化是在编码一个你还不懂的领域模型。
- **就是个瘦 CRUD**：给一个后台表单应用上 engines 是「为了架构而架构」。
- **想用它解决人的问题**：缺归属、缺评审、缺测试，边界帮不上忙。

还有一条 Rails 8 特有的算术：Solid Queue / Solid Cache / Solid Cable 让「队列、缓存、WebSocket 需要独立基础设施」这个经典拆分理由消失了 —— **拆服务的门槛被抬高，而不是降低**（见第 09 章）。

## 6. 本章缺口

- 没有任何来源给出「多少行代码 / 多少人才该做」的数字阈值。David Silva 明确说明那是个人经验判据，真正的触发点是「跨边界改动带来的痛感」。
- Simon Brown 的「package by component」原始例子是 Java；Rails 侧的等价物（engine / pack）是社区各自的映射，不是他的原话。