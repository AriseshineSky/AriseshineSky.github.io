# 01 · SaaS、敏捷与云：为什么"想清楚再动手"会失败

**一句话：** 这一章用 HealthCare.gov 的崩溃说明"先把文档写完再编码"的 Waterfall 流程为什么在需求会变的项目上必然失效，并给出替代组合——敏捷迭代、测试前置、可组合的服务，以及把 SaaS 跑在云的集群上。

> 教材：[第 1 章 Introduction to Software as a Service, Agile Development, and Cloud Computing](https://cs169.org/fa26/assets/textbook/01-introduction-to-saas-agile-and-cloud-computing.pdf)（ESaaS 2nd ed.）
> 课程模块：[Module 1](https://cs169.org/fa26/modules/01/)
> 专栏：[UC Berkeley CS169](/learning/cs169/)

## TL;DR

- Plan-and-Document（Waterfall / Spiral / RUP）把可预测性押在"前期把需求写全"上，而软件项目失败的主因恰恰是需求在开发期间变化。
- Agile 不是"不写文档"，而是把文档换成用户故事与测试用例，用每 1–4 周一次的可运行原型换取客户的真实反馈。
- 质量有两个方向：verification 问"是否按规格做对"，validation 问"是否做了客户真正要的东西"；只有验收测试站在 validation 这一侧。
- SaaS 的核心红利是"只有一份部署"：升级即时生效，因此它与高频迭代的 Agile 天然同频——这正是教材选 Rails 当教学框架的理由。
- 最常见的坑是"学会框架 X 就万事大吉"：框架三年一换，可迁移的是设计判断力，而不是某个 DSL 的写法。

## 1. 一个反面教材：HealthCare.gov

2010 年通过的 ACA 要求联邦政府在 2013 年 10 月 1 日上线一个保险比价网站。项目做了三年，上线首月：可用性 40%，平均响应 8 秒，10% 的表单提交出现严重错误，安全专家直接判定"不安全"。同期 Amazon.com 的可用性是 99.99%，响应 0.2 秒——服务的人还多几个数量级。

值得注意的是舆论的归因：不是"程序员太差"，而是"开发方法不对"。政府按采购法规要求承包商走 Plan-and-Document 流程，合同金额还会随工期延长而上涨，于是"擅长拿合同的公司"而不是"擅长交付的公司"拿到了项目。

这一章剩下的部分就是回答：为什么这种流程会失败，以及在什么条件下另一种流程能赢。

## 2. Plan-and-Document：把软件当桥梁造

软件工程这个词诞生于 1969 年，目标很明确：让软件的质量、成本和工期像造桥一样可预测。做法是先在纸面上把一切想清楚，再动手。1970 年 Royce 给出的经典五阶段就是后来被称为 Waterfall 的东西：

1. Requirements analysis and specification
2. Architectural design
3. Implementation and integration
4. Verification
5. Operation and maintenance

它的哲学是"越早发现的错误越便宜"，所以每个阶段做完才进入下一阶段。代价是发布周期 6–18 个月，而且客户要到很晚才看到东西。Brooks 那句"Plan to throw one away; you will, anyhow"就是针对这一点：客户看到原型之后才知道自己要什么。

Spiral（Boehm, 1986）把原型塞回流程，每圈四步：定本轮目标 → 评估备选方案与风险 → 开发并验证原型 → 规划下一轮。但它最初的迭代是 6–24 个月，客户一年才被拉进来一次，效果有限。RUP 把阶段绑到业务上（Inception / Elaboration / Construction / Transition），并强调六个工程学科与迭代，本质仍是"计划驱动、文档驱动"。CMM 则从组织层面给流程打分，从 Initial 到 Optimizing 五级。

| 流程 | 迭代粒度 | 客户介入 | 交付物重心 |
|------|----------|----------|------------|
| Waterfall | 无迭代，一次到底 | 需求阶段之后基本消失 | 规格说明书 |
| Spiral | 6–24 个月一圈 | 每圈一次 | 原型 + 计划 |
| RUP | 阶段内可多轮迭代 | 按阶段 | 用例、架构、文档 |

## 3. Agile：把"变化"从风险改写成输入

2001 年 2 月的 Agile Manifesto 只有四条价值观，且都写成"左边比右边更值钱"，而不是"右边不要"：

- Individuals and interactions over processes and tools
- Working software over comprehensive documentation
- Customer collaboration over contract negotiation
- Responding to change over following a plan

教材采用的变体是 XP（Extreme Programming）：1–2 周一个迭代，测试先于代码写，用 user story 对齐需求，用 velocity 度量"每轮真正交付了多少功能"。Scrum 的差别是 2–4 周一个 sprint 加每日站会，Kanban 则来自丰田的准时制，用卡片墙做流水线控流。三者共享同一个判断：小步交付、持续反馈。

为什么它能赢？四份跨 20 年的调研给了一致的答案：大项目（≥ $10M）里只有 10% 按时按预算，38% 被取消或放弃，52% 超期、超预算、功能缺口；而小项目（< $1M，通常用 Agile）有 76% 达标。Agile 的胜利首先是"项目规模可控"的胜利。

选择流程时可以用 Sommerville 的十个问题做筛子：需要详尽规格吗？客户是否不可用？系统是否庞大、复杂、实时、受强监管？团队是否地理分散、技能偏弱？只要多数回答"否"，就该用 Agile。

## 4. 质量与测试：两个方向，四级粒度

质量的定义是 fitness for use，且必须同时对客户和开发者有价值：客户要"答案对、不崩、好用"，开发者要"能调试、能改"。因此：

- **Verification**：Did you build the thing right?（照规格做了吗）
- **Validation**：Did you build the right thing?（规格本身对吗）

测试无法穷举——一个 64 位输入、每次测试 1 纳秒，穷举要 500 年——所以只能分层：unit（单个方法）→ module（跨类）→ integration（接口假设是否一致）→ system / acceptance（整体是否满足规格）。层越高，越依赖下层替它兜底。

XP 把"先写测试"按层级切成两半：单元与模块级用 TDD，系统/集成/验收级用 BDD（第 7、8 章展开）。这样做的收益不是覆盖率数字，而是"你永远有一份可执行的规格"。

## 5. 生产力：四个机制，一个原则

硬件每 18 个月翻倍，逼着软件提高抽象层级。教材归纳出四条路径：

1. **Clarity via conciseness**：同样意思写得更短、更接近自然语言。
2. **Synthesis**：让程序生成程序，例如 Rails 用 Ruby 的 metaprogramming 在运行时合成方法。
3. **Reuse**：过程 → 库 → OOP → 设计模式 → mix-in，每一层都在扩大"可复用的单位"。
4. **Automation via tools**：编译器、Makefile、版本控制、测试框架。

第一条可以先用两行代码感受：

```ruby
# 同一个断言，两种写法
assert_greater_than_or_equal_to(a, b)
expect(a).to be >= b
```

第二种少一半字符，而且不需要记住参数顺序——认知负担低，维护成本就低。但"短"必须服务"清楚"，压缩成 `a>=b` 的谜语不算。

复用的反面是复制粘贴，于是有了 DRY：*Every piece of knowledge must have a single, unambiguous, authoritative representation within a system.* 注意它约束的是"知识"，不是"字符"——两个碰巧长得一样的循环不必强行合并。

## 6. SaaS 与 SOA：一份部署，多个服务

SaaS 是软件跑在互联网服务器上、用户通过浏览器访问。相对 SaaP（装在自己设备上的软件），它的好处可以归成三条：用户不用安装、不用担心硬件和版本；数据集中在服务端，不会因为设备丢了就没了；开发者只维护一份代码，可以随时升级、先对小比例真实用户灰度。

第三条是关键：**单一部署让"每周上线"成为默认选项**，而 Agile 的反馈闭环正好需要这个前提。所以 SaaS、Agile、高生产力框架构成了教材说的"virtuous triangle"。

但 SaaS 一开始缺了 SaaP 拥有的一样东西：第三方库式的复用。补上它的是 SOA——服务之间只通过接口访问彼此的数据，不允许直接读对方的数据库。Amazon 在 2002 年由 Bezos 下过一道著名的命令：所有子系统必须通过服务接口暴露数据，且接口要设计成将来能开放给外部开发者。把服务切到极小、单一职责，就是 microservice。

## 7. 云：把 10 万台机器当一台用

SaaS 对基础设施提了三个要求：通信、可伸缩、可用。通信由互联网解决；后两个由 cluster 解决。cluster 用商用小机器加以太网交换机拼出规模，成本约为同等"big iron"的二十分之一，代价是单机更不可靠——所以可靠性必须由软件冗余来补，这也是为什么现代服务要跨地域多机房。

云的商业模式来自规模经济：自建机房利用率常常只有 10%–20%，而 warehouse scale computer 动辄十万台服务器，采购和运维的单位成本低得多，于是可以按小时零售。用 1000 台跑 1 小时和 1 台跑 1000 小时价格相同，这句话是整个 SaaS 创业生态的前提。

虚拟化是让这一切可运维的关键：virtual machine monitor 让每个应用以为自己独占一台机器；OS 级虚拟化（Docker）进一步共享内核，只隔离进程与文件系统；再往上是 FaaS（如 AWS Lambda），开发者只交函数，按调用付费。

## 8. 浏览器与移动：universal client 的代价

Web 之所以能当通用客户端，是因为 HTML 描述**结构**、CSS 描述**外观**、两者分离。分离的好处是同一份内容可以在 12 列网格的 Bootstrap 里自动折成手机布局，也能照顾读屏软件。

```html
<div class="container">
  <h1>Introduction</h1>
  <p class="lead">This article reviews <i>Dietary Preferences of Penguins</i>.</p>
</div>
```

这段标记里没有任何字体或颜色信息，`class` 只是给 CSS 选择器留的钩子。同一份 HTML 换个 stylesheet 就换一张脸——这正是 CSS Zen Garden 想证明的事。

移动端流量超过桌面之后，"mobile-first"成了默认起手式，三条路线各有取舍：

| 做法 | 拿到什么 | 付出什么 |
|------|----------|----------|
| 响应式 Web（多页应用） | 一套语言与工具链，无需用户升级 | 不在应用商店，离网体验差 |
| PWA | 响应式的全部好处 + 可离线 | 商店可见性仍弱 |
| 平台原生 App | 性能与硬件权限最好 | 多套代码、用户手动升级、旧版本要长期兼容 |

最后一行是 SaaS 红利的一次回吐：装在自己手机上的 App，又变回了需要用户手动更新的 SaaP。

## 9. 美丽代码 vs 遗留代码

软件和硬件相反：硬件出厂即定型，软件却应该越活越久。现实数据也支持这点——维护成本里 60% 花在加新功能，只有 17% 花在修 bug，也就是说"遗留系统"多数是成功系统。

教材给了一对词：legacy code 是"还在用、但难改"的代码；beautiful code 是"活得久、还好改"的代码。最糟的不是遗留，而是上线不久就被丢弃的代码。Agile 之所以要覆盖这个话题：从第二个迭代起，你做的就是"在已有代码上加功能"，这正是维护遗留系统所需的同一套技能。

## 10. 四个必须记住的谬误

- **"Agile 适合所有项目"**：安全攸关系统（如医疗、航天）往往需要前置的严格验证，Agile 不是万能钥匙。
- **"软件没有制造成本，所以改动免费"**：分发成本接近零，但设计与测试成本是实打实的。
- **"不看历史也能选对技术"**：不了解 threads vs events 的争论就选 Node.js，不了解关系模型怎么赢的就上 NoSQL，都是在重走别人踩过的坑。
- **"最快的路是学会框架 X"**：前端热点从 Prototype.js 换到 jQuery、Angular、React，唯一不贬值的是"如何学新东西"。

## 常见坑

| 现象 | 原因 | 正确做法 |
|------|------|----------|
| 迭代做完了，客户说"不是我要的" | 只做了 verification，没做 validation | 每个迭代交付可点的原型，让客户在真实界面上改需求 |
| 需求文档写了 200 页，仍然返工 | 把"写全"当成"想全"，变更被当成例外 | 用 user story + 验收测试承载需求，允许重排优先级 |
| 单元测试全绿，集成后照样崩 | 只测了单元内部，没测接口假设 | 补 integration 测试，明确每个边界的输入契约 |
| 微服务拆完，故障反而更多 | 复杂度只是被分布，没被消除 | 先定模块边界与失败策略，再决定拆不拆 |
| 云上账单失控 | 把"按需付费"当成"免费扩容" | 设预算告警，按利用率而不是峰值预留容量 |

## 自测

1. Spiral 和 Agile 都在做原型、都拉客户参与，本质差别在哪？
   <details><summary>答案</summary>

   差别在反馈频率。Spiral 的客户可能 6–24 个月才被拉进来一次，Agile 至少每两周一次。原型本身不稀奇，能多快拿到"这样不对"的信号才是关键。

   </details>

2. 一个团队把测试全部放在发布前两周集中做，问题出在哪一层？
   <details><summary>答案</summary>

   他们把测试当成 Waterfall 的 verification 阶段。缺陷发现得越晚修复越贵，而且集中测试拿不到 validation 信号——客户的需求偏差在这时已经固化进代码了。

   </details>

3. 为什么说 SaaS 与 Agile 是互相加强的，而不是恰好都流行？
   <details><summary>答案</summary>

   SaaS 只有一份部署，升级不需要用户配合，因此"两周发一版"在工程上可行；反过来，频繁发布又要求流程能承受变化，这正是 Agile 的设计目标。若换成 SaaP，每次发版都要走分发与兼容矩阵，迭代成本会立刻抬升。

   </details>

4. 团队想用云省成本，但把自建机房原样搬上去，账单翻了三倍。用这一章的概念解释。
   <details><summary>答案</summary>

   云的价格优势来自规模经济与按需弹性，不来自"机器更便宜"。如果把长期常开的负载按峰值实例预留、又保持低利用率，就等于用零售价买自建机房的低效率。正确做法是按利用率规划、用弹性伸缩承接峰值。

   </details>

## 延伸

- 教材 §1.2–1.3 的四种流程对比，以及 Figure 1.4 的四份项目调研数据
- 教材 §1.11 Fallacies and Pitfalls，四条谬误的完整论述
- Agile Manifesto 原文：<https://agilemanifesto.org/>
