# 09 · 遗留代码：表征测试与持续重构

**一句话：** 遗留代码（legacy code）不是"老代码"，而是"没有测试、改起来没底"的代码；对付它的顺序是固定的：先探索并钉住现状（characterization tests），再为可测试性重构，最后才动功能。

> 教材：[第 9 章 Software Maintenance: Enhancing Legacy Software Using Refactoring and Agile Methods](https://cs169.org/fa26/assets/textbook/09-software-maintenance-legacy-refactoring.pdf)（ESaaS 2nd ed.）
> 课程模块：[Module 9](https://cs169.org/fa26/modules/09/)
> 专栏：[UC Berkeley CS169](/learning/cs169/)

## TL;DR

- Feathers 的定义最好用：遗留代码就是"缺少足够测试、让你不敢改的代码"——与作者是谁、写于哪年无关，你三个月前写的也算。
- 改遗留代码只有两种姿势：Edit and Pray（改完手动戳两下就上线祈祷）和 Cover and Modify（先补测试当安全网）。只有后者能积累。
- 表征测试（characterization test）记录的是"现在实际怎么跑"，包括 bug；它不是需求，是基准线。写它的技巧是故意断言错的结果，再照报错改。
- 重构只改结构不改行为；判断代码"不美"有两个入口：定量的度量（cyclomatic complexity、ABC score）和定性的坏味道（code smell），SOFA 则是方法层面的四条底线。
- 重构不是阶段而是习惯：每次改动都顺手做小重构，成本低、风险小；等到不得不重构时才做，就得先搭探索和补测试的脚手架。

## 1. 什么让代码变成遗留代码

Lehman 第一定律说，软件系统必须持续演化，否则会逐渐失去价值。维护（maintenance）就是这件持续的事，教材沿用经典四分类：纠错性（修 bug）、完善性（加功能）、适应性（换运行环境）、预防性（改善结构以便将来维护）。可维护性（maintainability）就是"改进这个产品有多容易"。

四类维护都绕不开重构（refactoring）：在不改变功能的前提下调整代码结构。注意它和"加功能"是两件事——重构让代码更好读、更好测，既不修 bug，也不顺手加需求。

遗留代码难，通常不是因为技术古老，而是设计意图丢失：原班人马走了，补丁叠了一层又一层，文档早和代码对不上。于是有两种改法。Edit and Pray 是熟悉一小块、改掉、手动点两下、部署、祈祷。Cover and Modify 是先造出覆盖待改代码的测试当安全网，改完立刻知道行为变没变。Feathers 由此给出精确的定义：遗留代码是缺少足够测试、无法安心修改的代码。

敏捷的四步"自举"流程可以直接套用：找出 change points（真正要动的地方）；必要时补表征测试，把现状钉成基准线；判断附近是否需要重构（典型动作是打断依赖），让代码可测、能容纳这次改动；等这一圈既好测又有覆盖，再改功能，新测试即回归网。

## 2. 探索一个陌生代码库

探索的目标是同时理解客户视角和开发者视角，做法是 outside-in：拉一个 scratch 分支把应用在开发环境跑起来；跟着干系人复现用户故事（最好请熟练客户演示，边点边说想改什么，维护者旁听）；看数据库 schema 与核心类的关系；粗读代码，量化规模与测试覆盖。

第一步不能省：在线上做实验会碰客户数据，也可能拖慢服务。开发库最省事的造法是克隆生产库；不能克隆或数据太大时，就从生产库抽 fixture：

```shell
# 生产机器上
RAILS_ENV=production rake db:schema:dump
RAILS_ENV=production rake db:fixtures:extract
# 把 db/schema.rb 与 test/fixtures/*.yml 拷到开发机，然后
rake db:create && rake db:schema:load && rake db:fixtures:load
```

克隆的价值不只是"有数据"：它避免两套库在类型、日期表示上的行为差异，也保证 has_many / belongs_to 指向的记录真实存在——手工造数据很容易造出 `movie_id` 指向不存在电影的影评。

接着看 schema（`rake db:schema:dump` 生成 `db/schema.rb`），再看 `railroady` 之类工具产出的 UML 类图。图会很乱，但连接最多的类通常就是核心（教材例子里是 Customer 与 Voucher）。然后 `rake stats` 看每个文件多少行、测试代码多少行，跑一遍测试套件，读那些能帮你理解原意的测试，最后花一小时精读最重要、以及即将修改的类。需要更细的文档时，给这些类补 CRC 卡（class–responsibility–collaborator）。

## 3. 表征测试：把现状钉成 ground truth

待改代码没有测试，就先造"基准事实"。表征测试是事后写的、描述代码当前实际行为的测试，即使行为是错的。它不表达"应该怎样"，只表达"现在怎样"，作用相当于一层高层回归网。通常从集成层开始：一条 Cucumber scenario 对内部实现假设最少，只看用户可见行为。这个阶段用命令式步骤完全没问题，目标是覆盖率和基准线，等领域语言沉淀出来再重构场景。集成测试绿了之后，再往下写单元/功能层。

单元层的难点是"得先看懂实现才能写测试"。Feathers 的技巧是反着来：先写一条你猜会失败的断言，跑一遍，照报错把期望值改成实际值，重复到覆盖足够。教材的 `TimeSetter.convert` 是绝佳例子：它算从 1980 年 1 月 1 日起过了 `d` 天的年份，而循环里的 `if (d > 366)` 应该是 `>=`，否则 `d == 366` 时两个分支都不动，直接死循环。修掉这个 `>` 之后，三个数据点就能拿到 100% C0 覆盖；而在修之前，`366` 那条会一直转下去，正是它把 bug 逼出来的：

```ruby
require 'simplecov'
SimpleCov.start
require './time_setter'

describe TimeSetter do
  {365 => 1980, 366 => 1981, 900 => 1982}.each_pair do |arg, result|
    it "#{arg} days puts us in #{result}" do
      expect(TimeSetter.convert(arg)).to eq(result)
    end
  end
end
```

覆盖率目标定在 100% C0 是合理的：表征测试要尽量完整地捕获现状，任何改动破坏旧行为都会立刻变红。但它不保证没有 bug——它连 bug 一起钉住了。若套件里本来就有红用例，别急着修：用 RSpec 的 `pending` 标记并写备注，专注"保现状 + 提覆盖"。

## 4. 注释与提交信息

好注释只有两个性质：说了代码里看不出来的东西；抽象层次高于代码。反例是把代码翻译一遍——`i += 1` 上面写 `# Add one to i`，或在 `mutex = SpinLock.new` 上面写 `# Lock to protect against concurrent access`（这一行只是构造，锁还没用上）。正例是 `# Scan the array to see if the symbol exists`：它说的是意图，不是循环怎么写。真正值得写的是变量的单位、不变量、为什么必须这么绕、哪段代码是在绕某个 bug 或边界条件。读遗留代码时你做的正是逆向工程，想明白之后趁没忘赶紧写下来。

commit message 规则类似，但有一条重要分工：**历史信息**（为什么删掉这个函数）放 commit；**使用当前代码需要知道的信息**（前置条件、坑、单位）放注释。因为看 commit 要主动翻历史，而改代码的人一定会看到注释。若按此分工写下来发现注释全是警告，说明代码该重构了——这是代码在给你信号。

## 5. 度量、坏味道与 SOFA

判断"代码不美"有两条互补的路。定量的是软件度量（software metrics），多数建立在控制流图上：节点是基本块（basic block，总是一起执行的一组语句），边表示可能的跳转。两个常用的方法级指标是 cyclomatic complexity（线性无关路径条数，`E − N + 2P`）和 ABC score（Assignments、Branches、Conditionals 的加权和）。Ruby 里 `saikuro` 算简化版 cyclomatic，`flog` 算适合 Ruby 习惯的 ABC 变体，两者都在 `metric_fu` 里，`rake metrics` 一次跑完并高亮多项超标的代码。

| 指标 | 工具 | 目标 | 说明 |
|------|------|------|------|
| code-to-test ratio | `rake stats` | ≤ 1:2 | 测试代码至少是应用代码的两倍 |
| C0 coverage | SimpleCov | ≥ 90% | 低于此值说明有整片没跑过的代码 |
| ABC score | `flog` / `rake metrics` | < 20/方法 | 教材例子里 `convert` 是 23 |
| cyclomatic | `saikuro` / `rake metrics` | < 10/方法 | NIST 的建议阈值 |

定性的是代码坏味道（code smell）：度量抓不到、但人一眼觉得别扭的结构特征。Fowler 列了 22 种，Martin 的 Clean Code 列了 63 种。四个最常修的：

| 坏味道 | 症状 | 对应重构 |
|--------|------|----------|
| Shotgun Surgery | 改一处，散落在很多类里的小改动跟着来 | Move Method / Move Field |
| Data Clump | 三四个数据项总是一起传参、一起操作 | Extract Class / Preserve Whole Object |
| Inappropriate Intimacy | 一个类过度依赖另一个类的实现细节 | Move Method / Extract Class / Delegate |
| Repetitive Boilerplate | 多处代码几乎一样（不 DRY） | Extract Method；Ruby 里可用 `yield` |

方法层面还有 SOFA 四条：Short（短到一眼看懂目的）、One thing（只做一件事）、Few arguments（参数少，重要组合才测得完）、consistent level of Abstraction（不要一会儿说"做什么"一会儿说"怎么做"）。`TimeSetter#convert` 至少违反第一和第四条，`reek` 会报重复调用、方法过长，以及 `d`、`y` 这类无意义命名；`TimeSetter` 这个名字也没说清"把什么转成什么"。命名按词性来：变量用名词短语（`top_movies`），有副作用的方法用动词短语（`charge_credit_card!`），返回值的方法用名词短语（`actor_list`），布尔值用形容词短语（`already_rated?`）。

## 6. 方法级重构：用 seam 替换依赖

重构有目录（catalog），每条包含名字、适用问题，以及一串机械步骤，每步之后都跑测试。最关键的原则是尽量缩短"红"的时间：一步要小到改完测试很好修；如果从红回到绿比预想难，说明你对代码的理解有缺口，或者真的改坏了行为。

四个够用的入门重构：Extract Method（把能命名的片段提成方法）、Decompose Conditional（把复杂条件拆成方法）、Replace Method with Method Object（局部变量太多、没法提取时，把方法整体变成对象）、Replace Magic Number with Symbolic Constant（给有含义的字面量起名）。

对 `convert` 先做 Decompose Conditional：条件抽成 `leap_year?`，两个分支各抽成一个方法。副作用（改 `d`、`y`）要能被外层看见，所以局部变量升级成类变量并改名 `@@year`、`@@days_remaining`；`leap_year?` 因此不再需要传参。顺手用 `ORIGIN_YEAR` 替掉 1980，并把 `>` 修成 `>=`：

```ruby
class TimeSetter
  ORIGIN_YEAR = 1980

  def self.calculate_current_year(days_since_origin)
    @@year = ORIGIN_YEAR
    @@days_remaining = days_since_origin
    while (@@days_remaining > 365) do
      if leap_year?
        peel_off_leap_year!
      else
        peel_off_regular_year!
      end
    end
    return @@year
  end

  private
  def self.peel_off_leap_year!
    if (@@days_remaining >= 366)
      @@days_remaining -= 366; @@year += 1
    end
  end
  def self.peel_off_regular_year!
    @@days_remaining -= 365; @@year += 1
  end
  def self.leap_year?
    @@year % 400 == 0 || (@@year % 4 == 0 && @@year % 100 != 0)
  end
end
```

效果可以量化：ABC 从 23 降到 6.6，远低于阈值 10；`reek` 只剩两条警告。`leap_year?` 独立出来还多了一个好处——它成了 seam，测试 `convert` 时可以把闰年逻辑 stub 掉，只测循环。

抽方法、抽对象之外，最常用的一招是把"在方法内部自己 `new` 出协作者"改成"由调用方传进来"（依赖注入，dependency injection）：依赖从硬编码变成参数，测试就能塞进替身，这本身就是造 seam。再往上一层是 Replace Method with Method Object：把类变量换成实例变量，调用变成 `TimeSetter.new(367).calculate_current_year`。代码更干净，但它改了调用接口，所有调用点和测试都得跟着改。真实项目里要先算这笔账：可读性的收益是否值得这次破坏性变更。

## 7. 持续重构，而不是"重构阶段"

把上面的流程看成一次性项目就错了。重构应该是背景活动：每次加功能前，先判断现有方法是否还守得住 SOFA，需要时抽个小方法、改个名字、加个 seam，再写新代码。这样单次改动小到几乎不占注意力，测试也一直绿着。反过来，如果一直只往上堆功能，等不得不重构时，它就变成需要专门排期、需要先补表征测试和探索的"前台任务"。

计划-文档流程的维护期其实在做同一件事，只是角色和文档不同：维护经理接手项目、估算每条 change request 的成本，Change Control Board 按收益与成本决定做不做、放进哪个版本，QA 负责回归测试，紧急变更之后还要 backfill（把代码和文档重新对齐）。对不齐就会积累技术债务（technical debt）：代码越难改，越没人愿意重构，越难改。真正走不通时才考虑 reengineering（换 schema、逆向工程补文档、语言迁移），它和重构的区别是依赖自动工具、代价大得多。教材的观察是：既然维护占掉大约三分之二的成本，为什么不从一开始就用一种"维护友好"的流程？

## 常见坑

| 现象 | 原因 | 正确做法 |
|------|------|----------|
| 改一处，五个文件跟着改 | Shotgun Surgery，职责散落 | 用 Move Method/Field 把相关数据和行为收拢，再改 |
| 补测试时顺手"修"了几个小问题 | 把重构和增强混在一起 | 只做重构；功能改动单独一轮，先有绿测试再动 |
| 表征测试断言"正确的"值而不是实际值 | 把测试当需求写 | 照实际行为写（包括 bug），bug 单独记录、单独修 |
| 看到旧代码就想重写 | 以为 clean slate 更快 | 没理解系统就估不准工期，还丢掉"始终有可工作代码"的优势 |
| 注释写"i += 1 是加一" | 注释重复代码 | 写意图、单位、不变量，以及为什么必须这么写 |
| 类变量满天飞 | 提取方法时为共享副作用临时升级作用域 | 用 Method Object 换成实例变量，或把状态作为参数显式传递 |
| 为了指标好看而重构 | 把度量当目标 | 多个指标 + 坏味道一起看，只把热点当作"往哪里看"的提示 |

## 自测

1. 按 Feathers 的定义，什么样的代码算遗留代码？为什么"你三个月前写的代码"也可能是？
   <details><summary>答案</summary>

   缺少足够测试、让人不敢放心修改的代码。判断标准是测试覆盖与修改信心，不是年龄或作者。三个月前的代码你已经忘了当时的权衡，只要没有测试兜底，改起来和陌生人的代码一样危险。

   </details>

2. 写单元级表征测试时，如果不知道方法该返回什么，怎么办？
   <details><summary>答案</summary>

   先写一条故意断言错误结果的 spec，运行后根据失败信息里的实际值修改断言，重复到覆盖足够。目标是捕获当前行为，而不是判断它对不对；教材的 `TimeSetter` 例子正是这样拿到 100% C0 覆盖并发现 bug 的。

   </details>

3. 重构、修 bug、加功能三者的边界在哪？为什么不能混着做？
   <details><summary>答案</summary>

   重构只改结构、不改行为；修 bug 和加功能都会改变行为。混做时测试一旦变红，你分不清是重构破坏了旧行为还是新逻辑本身有问题，也失去了"小步快回绿"的节奏。正确顺序是：先补测试、再重构到好改，最后在新测试保护下改行为。

   </details>

4. 循环复杂度低、坏味道少，是否说明代码就没问题？
   <details><summary>答案</summary>

   不能这么说。度量是定量近似，动态语言里 `eval`、`before_action` 之类的元编程还会让控制流图失真；坏味道目录也只覆盖已知模式。两者都只是"往哪里看"的探照灯，最终仍要靠读代码、看测试和实际改动来判断。

   </details>

5. 为什么教材说"维护就是敏捷"，而不是两套流程？
   <details><summary>答案</summary>

   因为维护期的特征就是变化是常态、持续与客户接触、以新版本迭代交付，这正是敏捷的定义。change request 相当于用户故事，排优先级相当于点数与 backlog，发布相当于迭代。区别只在计划-文档流程多出维护经理、变更控制委员会和大量需要同步的文档。

   </details>

## 延伸

- 教材 §9.7 把计划-文档流程的维护讲全了：change request、Change Control Board、维护经理、IEEE 1219 维护计划，以及 reengineering 与 refactoring 的区别。
- Feathers 的原书 *Working Effectively with Legacy Code* 是这套方法的源头，"seam" 与 "characterization test" 都出自那里。
- 工具：reek <https://github.com/troessner/reek>、flog <https://github.com/seattlerb/flog>、metric_fu <https://github.com/metricfu/metric_fu>、railroady <https://github.com/preston/railroady>。
