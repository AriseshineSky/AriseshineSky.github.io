---
title: "UC Berkeley CS169 课程笔记：从需求到部署的软件工程闭环"
date: 2026-12-04 22:30:00 +0800
categories: [Software Engineering]
tags: [software-engineering, agile, tdd, bdd, refactoring, rails, devops, cs169, berkeley]
description: >-
  UC Berkeley CS169A「Introduction to Software Engineering」的课程地图：12 个模块如何串成
  需求、设计、开发、测试、重构、部署的完整闭环，以及这门课真正想训练的三件事。
---

> 课程站：[cs169.org/fa26](https://cs169.org/fa26/) · 教材：[Engineering Software as a Service](https://saasbook.info/)（Fox & Patterson, 2nd ed.） · 逐章笔记：[UC Berkeley CS169](/learning/cs169/)

UC Berkeley 的 CS169A 是一门奇怪的软件工程课：它用 Ruby on Rails 上课，却反复说"你学的不是 Rails"；它讲敏捷，但不把 Scrum 当成仪式清单；它要求你交付一个能部署的应用，却在评分里给测试、重构和回顾会留出实打实的权重。

奇怪之处正是它值得推荐的理由。大多数软件工程教材停在"应该先写需求、应该多写测试"这种正确但无法执行的层面；CS169 的 12 章每一章都落到一个可以当场做的动作：把客户的一句话写成 Gherkin 场景，为一个还不存在的类写 RSpec，在别人的代码里先写 characterization test 再改结构，或者给一个慢查询加索引并用数据证明它变快了。

这篇导读说明三件事：12 个模块怎么串成一条生命周期、这门课反复训练的三个判断、以及不同背景的人怎么读这套笔记。

## 一、12 个模块：一条产品生命周期，四次换挡

教材一章对应课程一个 module，顺序基本就是"一个服务从想法到上线"的顺序：

| 段落 | 模块 | 在回答什么 |
|------|------|------------|
| 一、为什么（01–03） | SaaS/敏捷、Ruby、HTTP/REST | 为什么计划驱动会失败；用什么语言和架构把服务搭起来 |
| 二、怎么搭（04–06） | Rails MVC、Rails 进阶、JavaScript | 模型/视图/控制器怎么分工；关联、认证和客户端如何接上 |
| 三、怎么保证对（07–09） | BDD、TDD、遗留代码与重构 | 怎么把客户语言变成可验收的行为；怎么在改动中不破坏行为 |
| 四、怎么长期活着（10–12） | 敏捷团队、设计模式、DevOps | 团队如何协作；结构如何演进；性能、部署与安全如何兜底 |

这个顺序有一个容易被忽略的设计：**测试（07–08）排在框架（04–06）之后，但在项目（CHIP 10.5）之前**。先让你亲手体会"没有测试时改代码有多慌"，再给你 TDD 和 BDD 两套工具，最后才让你带团队跑三个 iteration。方法论不是开学第一周灌下去的，而是在你有了痛感之后才出现。

## 二、三个反复出现的判断

### 1. Verification 与 validation 是两件事

教材用 HealthCare.gov 开场：项目按合同、按流程、按规格交付了，但上线首月可用性只有 40%。这不是"没把东西做对"，而是"做对了错误的东西"。

- **Verification**：Did you build the thing right?（实现符合规格吗）
- **Validation**：Did you build the right thing?（规格符合客户真正需要的吗）

传统流程把大部分精力放在 verification，因为规格被假定为正确；敏捷把 validation 提前，用每 1–4 周一次的可运行原型换客户的真实反馈。CS169 的 BDD 部分就是 validation 的具体技术：用户故事、SMART、lo-fi 草图、Cucumber 场景，都是为了让"客户真正要什么"在写代码之前就暴露出来。

### 2. 测试是可执行的规格，不是收尾工作

TDD 的 Red–Green–Refactor 循环只有三步，但每一步都在改变你对"完成"的定义：

```ruby
# Red：先写一个会失败的测试
describe Movie do
  it "returns movies sorted by title" do
    expect(Movie.sorted_by_title.map(&:title)).to eq(["Aladdin", "Amelie"])
  end
end

# Green：写最少的代码让它通过
# Refactor：在测试保护下改结构，行为不变
```

课程把测试分成不同粒度：单元测试锁住方法行为，模块测试锁住类之间的协作，集成/验收测试锁住用户可见的流程。层级越高，越接近"客户能看懂的规格"；层级越低，越适合在重构时快速反馈。只写单元测试会漏掉集成假设，只写验收测试则跑得太慢、定位太难。

### 3. 重构与设计模式是"变化管理"，不是审美

第 9 章先给 legacy code 下了一个操作性定义：**没有测试的代码就是 legacy**，哪怕它是你上周写的。因为无法安全修改，它就自动获得了 legacy 的全部属性。所以重构的第一步不是改结构，而是写 characterization test——先记录"它现在到底做什么"，包括那些看起来像 bug 的行为。

有了 ground truth，才谈得上 Extract Class、Replace Conditional with Polymorphism、依赖注入和 seam。第 11 章的设计模式也遵循同一逻辑：模式是用来给**已经出现的变化点**留缝，而不是提前给每个类加一层抽象。课程甚至专门讲模式的代价——viscosity、immobility、repetition、complexity——过度设计会让下一次修改更贵。

第 12 章把这条线延伸到运行中的系统：性能要用测量而不是直觉（先找 N+1 和缺索引），部署要有环境、CI、staging、回滚和 feature flag，安全要从注入、XSS、CSRF、mass assignment 这些应用层入口开始堵。这些不是"运维的事"，而是设计时就要留位置的事。

## 三、课程怎么逼你把方法用一遍

CS169 的作业结构本身就是教学设计：

- **11 个 CHIPS**：从 HTTP/URI、ActiveRecord、routes、表单，到关联、RSpec、Cucumber，每个模块配一个动手作业。单个作业很小，但拼起来就是一个能部署的 Rails 应用——你会反复经历"加一个功能 → 改坏一个旧测试 → 修好 → 再重构"。
- **CHIP 10.5 团队项目**：按 Agile 跑三个 iteration，每轮交付代码、demo、回顾和同伴评估。它逼你在真实的时间压力下做取舍：故事切多大、估点偏了多少、测试欠债什么时候还、review 卡在哪里。
- **Quiz 与 self-check**：题目主要来自编程作业里的实践和概念，靠背 API 过不了；你需要在"为什么这样设计"的层面理解。
- **Reading**：短文章加书面回应，讨论性能、AI 生成代码的脆弱性这类没有标准答案的工程判断。

换句话说，这门课的成绩不是由一次期末考试定义的：CHIPS、项目、quiz、self-check、reading、出勤各占一块，持续交付本身就是评分对象。

## 四、不同背景怎么读这套笔记

- **写业务代码多年、没系统学过工程方法**：01 → 07 → 08 → 09 → 10。先把 validation、可执行规格、legacy 与重构、团队协作这条主线打通，Rails 细节按需查。
- **想搭一个真服务**：01 → 03 → 04 → 05 → 06 → 12。重点看 HTTP/REST 的资源建模、Rails 的约定优于配置，以及部署与安全清单。
- **正在接手遗留系统**：09 → 08 → 11。顺序很重要：先 characterization test，再重构，最后才考虑模式；反过来容易把系统改成"更难维护的新系统"。
- **要带一个小团队做项目**：07 → 10 → 08。用户故事、估点、迭代节奏、测试纪律，这四件事立起来，项目才有可预测性。

逐章笔记在专栏里：[UC Berkeley CS169 · 软件工程](/learning/cs169/)。每章都包含这一章的问题、关键代码、常见坑和折叠答案的自测。

## 五、来源与边界

这套笔记以官方免费教材的 12 章 PDF 为骨架，逐章对照写成；小节号、代码和调研数字尽量回指教材。课程结构（12 个 module、11 个 CHIPS、CHIP 10.5 三个 iteration、5 次 quiz）来自 2026 秋季公开的课程站和 syllabus，不编造未公开的作业内容、评分细节或教师原话。

视频没有做逐字转写：Kaltura 录像需要 Berkeley 身份，笔记按教材与模块页的章节结构组织，需要听原话时按模块页的链接去看。第 6 章教材仍是 beta 稿，章节号后续可能移动。

最后区分一下同名课程：这是 **CS169A**，Fox/Patterson 的 SaaS/Agile 版本。Berkeley 历史上还有 Eric Brewer 讲授的 CS169，以研究论文阅读和自选团队项目为主，课程号相同但内容不同。本专栏只覆盖前者。

另一门值得对照的课是 [jyy 操作系统原理 2026](/learning/jyy-os/)：一个往下看内核抽象，一个往上看产品与团队，两者合起来正好是"系统如何工作"和"系统如何被做出来"。