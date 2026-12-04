# 07 · 需求：BDD 与用户故事

**一句话：** 行为驱动开发（behavior-driven design, BDD）把需求从"签字冻结的文档"变成"客户能读懂、机器能执行的行为描述"，再用点数、速度与 Cucumber 把这份描述一路接到代码和验收测试上。

> 教材：[第 7 章 Requirements: Behavior-Driven Design and User Stories](https://cs169.org/fa26/assets/textbook/07-requirements-bdd-and-user-stories.pdf)（ESaaS 2nd ed.）
> 课程模块：[Module 7](https://cs169.org/fa26/modules/07/)
> 专栏：[UC Berkeley CS169](/learning/cs169/)

## TL;DR

- BDD 追求的是 **validation（做对的东西）**，而不只是 verification（把东西做对）：需求在每一次迭代的对话里被持续精炼，而不是在项目开始时一次定稿。
- 用户故事写在 3x5 英寸卡片（公制 A7）上，一条 1–3 句、用业务语言写、可测试、一个迭代内做得完、对某个干系人有商业价值。
- SMART 是验收故事质量的一把尺子；其中 Relevant 要用"五个为什么"往下钻，钻到"不做这件事我就没工作了"才算摸到底。
- 点数与速度只在同一支队伍内部有意义："一点值几小时"是各队自己约定的，跨队比较 velocity 是误读。
- Cucumber 的真正价值不是测试自动化，而是客户和开发者能指着同一段 Gherkin 说"对，就是这个意思"；只把它当断言工具用，就丢掉了它最贵的部分。

## 1. BDD：先谈行为，再谈实现

软件项目失败的原因很集中：做的不是客户要的、交付太晚、超预算、难以维护，或者四样全占。敏捷用短迭代加可工作的原型来对冲这些风险，而每个迭代的起点就是 BDD：在写代码之前和写代码期间不断追问"这个应用应该表现出什么行为"，让干系人（stakeholders）没有机会各说各话。

在计划-文档（plan-and-document）流程里，需求阶段产出的是设计文档；在 BDD 里，用户故事替代了设计文档的位置。它不追求完整，追求的是"能被讨论、能被排序、能被验收"。故事的形式借自人机交互（human-computer interaction, HCI）社区的习惯：3x5 卡片成本极低、不吓人、可以随手重排，因此适合头脑风暴与排优先级。注意 BDD 假设开发者与客户持续接触；单独写代码、从不和客户说话的"孤狼"开发者其实用不上这套东西。故事的经典格式来自已关闭的创业公司 Connextra，三个子句必须都在，顺序可以调：

```gherkin
Feature: Add a movie to RottenPotatoes
  As a movie fan
  So that I can share a movie with other movie fans
  I want to add a movie to RottenPotatoes database
```

三个子句分别锁定"谁"、"为什么"、"做什么"。锁定干系人不是形式主义：同一个功能，普通用户可能想要"指向信息来源的链接"，运营方却想要"指向预告片的链接"，因为后者能带来广告收入——两种诉求会长出完全不同的界面。

## 2. SMART：一条故事能不能验收

SMART 把"好故事"拆成五条可操作的检查：Specific、Measurable、Achievable、Relevant、Timeboxed。

- **Specific**：`User can search for a movie` 太含糊，`User can search for a movie by title` 才是可实现的。
- **Measurable**：每条故事都要有已知的期望结果，否则无法判断做完没有。`RottenPotatoes should have good response time` 无法测试；`When adding a movie, 99% of Add Movie pages should appear within 3 seconds` 可以。
- **Achievable**：理想情况一个迭代做完一条。如果一支队伍一个迭代连一条都做不完，说明故事太大，要继续拆。
- **Relevant**：必须有商业价值。钻取技巧是连问五个"为什么"：为什么要加 Facebook 功能 → 更多人愿意和朋友一起来看戏 → 票卖得更多 → 剧场更赚钱 → 不至于倒闭 → 不然我就没工作了。
- **Timeboxed**：超出时间预算就停手，选择放弃、拆小或按新估算重排，不要"再给我两天"。软件工期极易低估，逐条记账是唯一能练出估算能力的方式。

```gherkin
Feature: User can search for a movie                 # 含糊
Feature: User can search for a movie by title        # Specific

Feature: RottenPotatoes should have good response time          # 不可测
Feature: When adding a movie, 99% of Add Movie pages
         should appear within 3 seconds                          # Measurable
```

Relevant 还有一个延伸概念：最小可行产品（minimum viable product, MVP）。它是一组功能子集，单独拿出来就已经在真实世界里产生商业价值。因此排优先级时应该先做"能让产品上线"的那批故事，再用 Epic 或 Release 标记把它们圈出来。

## 3. Lo-fi 草图与 storyboard

有了故事，通常还要说明界面长什么样。这里有个反直觉的经验：做得越精致的原型，越会吓住非技术干系人，让他们不敢提"能不能换个位置"。所以要的是 UI 版的 3x5 卡片——蜡笔、彩纸、剪刀，也就是低保真（lo-fi）草图。纸笔改起来、扔掉都不心疼。

一张草图只描述某一瞬间的界面；真正需要对齐的是"点了这个按钮之后看到什么"。电影行业把这套做法叫 storyboard（分镜）：把整部片子当漫画画一遍。UI 的 storyboard 不是线性序列，而是一棵由用户选择驱动的树或图，需要覆盖页面或页面区块、表单与按钮、弹窗三类交互。画的时候要让客户跟着"演"一遍："好，你点了这个按钮，看到的是这个，是你要的吗？"

落地顺序是先结构后样式：按草图把页面切成布局块，用 `div` 搭骨架，公共部分（banner、结构性 div）放进 `views/layouts/application.html.erb`；能跑通之后再上 CSS 和图片。这也是教材推荐 Bootstrap 这类 CSS 框架的原因——它让"看起来还行的原型"变得很便宜。

## 4. 点数、速度与 planning poker

最朴素的进度度量是"每个迭代完成几条故事"，但它会系统性误判，因为故事难度差异巨大。解法是给每条故事一个整数点数（points）表示难度。"一点值多少小时"完全由团队自己定，但点数刻度必须满足两个性质：全队对"一点"的量级有大致共识；点数越多不仅代表工作量更大，也代表不确定性更大。

一个入门方案：1 点约等于一次 3 小时的工作会话，1、2 点能估准，3 点（约 9 小时）就开始没底了。于是再定一条阈值：超过 3 点的故事必须先拆，直到每条都能被高置信度地估出来。有经验之后常用 Fibonacci 刻度 1、2、3、5、8——每个数是前两个之和，用来表达"越大越说不准"。

估点的方法叫 planning poker：迭代计划会上，产品负责人先按客户意愿排序，项目经理逐条念故事确保大家理解，然后每人同时亮出点数（或同时伸 1–5 根手指）。牌面里要有"我不知道"和"这条太复杂，得拆"两种特殊牌。票数不一致就讨论，再投一轮；始终无法收敛，往往是故事本身不 SMART。

| 做法 | 解决什么 | 代价 |
|------|----------|------|
| 数故事条数 | 最直观 | 难度不均，预测失真 |
| 整数点 + planning poker | 吸收难度差异，顺带把项目知识扩散到全队 | 要全员到场，点数不可跨队比较 |
| spike | 把"不知道怎么估"变成"知道怎么做" | spike 的代码必须扔掉，只留结论 |
| Epic / Release marker | 给大功能一个总账和交付边界 | 不能替代逐条故事的点数 |

遇到"要先摸清这块代码或这个库怎么用"的故事，就开一个 spike：一次短调查，允许在 scratch 分支上乱写，结论出来之后代码丢掉，正式实现重写。排好序、估好点、还没开始做的故事集合叫 backlog；每个迭代结束时统计的是完成的总点数而不是条数，这个总点数的移动平均就是速度（velocity）。速度的用途只有一个：让所有干系人对"还要几个迭代"有共同预期。它画成 burn down chart 就是一条向下的线，斜率为速度，与横轴的交点就是预测完成时间。Pivotal Tracker 在这套模型上加了 Icebox（未排序的故事）、Epic（相关故事分组）、Release 标记（一批必须一起交付的故事），这与"经理定死发布日期、团队硬扛"的管理方式正好相反。

## 5. 敏捷报价：卖时间，不卖功能

敏捷团队不做"承诺在 D 日交付 X、Y、Z"的固定报价。Pivotal Labs 的做法是：先 30–60 分钟电话讲清合作方式（按时间和材料计费，不是固定总价），再安排约 90 分钟的 scoping，请客户带上产品负责人、主程、设计师和现有设计稿，团队这边出两名工程师。会上问的全是"哪里会让估算变得不确定"：外部集成、遗留系统、还没定下来的产品定义。

结果是区间而不是数字：需求清楚、设计完成、没有外部依赖，可以给"20 到 22 周"；定义模糊、集成很多，就给"18 到 26 周"；用结对编程的团队，单位是 pair weeks。会后工程师再花 15–30 分钟对齐估算与风险，交给销售写成提案。所以敏捷的"成本估算"本质是在建议客户：多大的团队规模效率最高（Brooks 定律：人加到某个点之后是负收益），然后据此扩编。

## 6. Cucumber：从故事到验收测试

Cucumber 把客户看得懂的故事变成验收测试（acceptance tests），顺便也变成集成测试（integration tests）——前提是显式需求与隐式需求都写成故事。在 Cucumber 语境里，user story 指一个 Feature 加一个或多个 Scenario，每个 Scenario 通常 3–8 步。

```gherkin
Feature: Add a movie to RottenPotatoes

  Scenario: Add a movie
    Given I am on the RottenPotatoes home page
    When I follow "Add new movie"
    Then I should be on the Create New Movie page
    When I fill in "Title" with "Hamilton"
    And I select "PG-13" from "Rating"
    And I press "Save Changes"
    Then I should be on the RottenPotatoes home page
    And I should see "Hamilton"
```

`Given` 铺前置状态，`When` 描述用户动作，`Then` 检查后果，`And`/`But` 只是连接词。一个关键实现细节：这几个关键字对 Cucumber 来说是同一个方法的别名，区别只为人眼服务。

每一步靠正则匹配到 step definition（步骤定义），步骤像方法调用，步骤定义像方法体：

```ruby
Given /^(?:|I )am on (.+)$/ do |page_name|
  visit path_to(page_name)      # Capybara 扮演浏览器
end
```

`(.+)` 捕获 "the RottenPotatoes home page" 这样的字符串传给块参数，所以一条步骤定义能被很多步骤复用。真正操作浏览器的是 Capybara：它点链接、填表单、解析返回的 HTML，让测试以用户的方式驱动应用。别忘了 sad path——标题留空时应该重新显示新建页面并给出错误提示，这条也要有自己的 scenario 和 storyboard。

## 7. 显式/隐式，命令式/声明式

两对容易混淆的分类：

- **显式需求 vs 隐式需求**：显式是干系人写下来的故事，对应验收测试；隐式是显式需求的逻辑推论，对应集成测试。例如"电影默认按上映日期排序"没人会专门写一条故事，但它必须成立。
- **命令式 vs 声明式场景**：命令式场景逐步描述点击、填表，`When` 后面挂一串 `And`；声明式场景只描述世界的状态，用应用自己的领域语言（domain language）说话。

命令式的毛病是又长又不 DRY。要验证"电影按字母序显示"，命令式版本要先把添加电影的全流程抄一遍，18 行里只有最后一行真正在说被验证的行为。声明式版本三行就够，而且改 UI 时不会全红：

```gherkin
Feature: movies should appear in alphabetical order, not added order

  Scenario: view movie list after adding movie (declarative and DRY)
    Given I have added "Zorro" with rating "PG"
    And   I have added "Apocalypse Now" with rating "R"
    Then I should see "Apocalypse Now" before "Zorro" on the RottenPotatoes home page sorted by title
```

秘密在于用已有步骤实现新步骤，这也是最划算的一种复用：

```ruby
Given /I have added "(.*)" with rating "(.*)"/ do |title, rating|
  steps %Q{
    Given I am on the Create New Movie page
    When I fill in "Title" with "#{title}"
    And  I select "#{rating}" from "Rating"
    And  I press "Save Changes"
  }
end

Then /I should see "(.*)" before "(.*)" on (.*)/ do |s1, s2, path|
  steps %Q{ Given I am on #{path} }
  regexp = /#{s1}.*#{s2}/m      # /m 让点号跨行匹配
  expect(page.body).to match(regexp)
end
```

还有两种去重手段：`Scenario Outline` 配 `Examples:` 表格（用 `<placeholder>` 占位，每行跑一遍，步骤定义不用改）；以及把表格直接交给步骤，步骤定义拿到的是以列名为 key 的 hash 数组，可以批量 `Movie.create!`。成熟应用里绝大多数场景应该长成领域语言的样子，只有"UI 细节本身有商业价值"的那些故事才值得写成命令式。

## 常见坑

| 现象 | 原因 | 正确做法 |
|------|------|----------|
| 客户以为高保真 mockup 就是做完了 | 数字原型太像成品 | 一律用纸笔草图对齐，让"这是提案不是实现"没有歧义 |
| 只测 happy path 就宣布故事完成 | 失败路径没写进故事 | 交付前至少覆盖最重要的 sad path |
| 主要断言写成 `Then I should not see ...` | 只能证明"不是这个字符串"，不能证明页面正确 | 配正向断言 `Then I should see ...` |
| `Then I should see "Emma"` 明明没加进购物车却通过 | 用户名也叫 Emma，整页匹配到了 | 用 `within "div#shopping_cart"` 限定范围，并给元素稳定的 id |
| 项目工具变成 to-do list | 跟踪的是"改 Report 模型的导出代码"这类任务 | 只跟踪 story，任务挂在 story 下面 |
| 场景全是命令式，改一次 UI 全挂 | 场景耦合了界面细节 | 逐步把高频步骤沉淀成 domain language |
| 一个迭代连一条故事都做不完 | 故事粒度太大或不可估 | 拆到每点都能高置信度估算，必要时先开 spike |

## 自测

1. 用户故事在 BDD 里替代了计划-文档流程中的什么？为什么 3x5 卡片比电子表格更合适？
   <details><summary>答案</summary>

   它替代设计文档与需求文档的位置。纸卡便宜、非技术干系人不觉得有压力、可以随手重排，因此更适合头脑风暴与排优先级；卡片内容只有 1–3 句业务语言，逼着大家只写行为而不写实现。

   </details>

2. 一条故事写成 `Feature: RottenPotatoes should have good response time`，违反 SMART 的哪几条？
   <details><summary>答案</summary>

   违反 Specific、Measurable、Achievable（一个迭代内无法完成也无法判断完成）、Timeboxed，只满足 Relevant。教材的说法是"五条里只命中一条"。

   </details>

3. 为什么 velocity 不能用来比较两支队伍谁更"高产"？
   <details><summary>答案</summary>

   因为"一点"的含金量由各队自己定义，5 点/迭代和 10 点/迭代可能代表同样的工作量。velocity 只能看同一支队伍随时间的变化，用来预测"还要几个迭代"。

   </details>

4. 命令式场景和声明式场景怎么取舍？两者和"显式/隐式需求"是同一件事吗？
   <details><summary>答案</summary>

   不是同一件事，两组分类彼此独立。命令式场景能锁住 UI 细节，但冗长、不 DRY、改界面就碎；声明式场景短、稳、聚焦行为，但依赖你先把领域语言建起来。显式需求对应验收测试，隐式需求对应集成测试，两者都既可以用命令式也可以用声明式写。

   </details>

## 延伸

- 教材 §7.4 的 planning poker 与 §7.5 的 scoping 流程，是"估算"这件事的两端：一个估故事，一个估项目。
- Gherkin 语法参考：<https://cucumber.io/docs/gherkin/reference/>；Capybara 的 matcher 与 `within` 用法见 <https://rubydoc.info/github/teamcapybara/capybara>。
- 教材 §7.11 的 fallacies and pitfalls 值得单独读一遍，本章"常见坑"只挑了最常踩的几条。
