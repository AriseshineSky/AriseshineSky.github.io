# 08 · 测试驱动开发：RSpec 与 Red–Green–Refactor

**一句话：** 测试驱动开发（test-driven development, TDD）把"写测试"从上线前的关卡挪到写代码的入口：先写一条注定失败的测试，再写刚好让它通过的最少代码，最后在测试的保护下重构。

> 教材：[第 8 章 Software Testing: Test-Driven Development](https://cs169.org/fa26/assets/textbook/08-testing-tdd.pdf)（ESaaS 2nd ed.）
> 课程模块：[Module 8](https://cs169.org/fa26/modules/08/)
> 专栏：[UC Berkeley CS169](/learning/cs169/)

## TL;DR

- TDD 的循环是 Red（写一条失败测试）→ Green（写最少代码让它过）→ Refactor（在绿的前提下清理结构），每一步都很小。
- 好测试要 FIRST：Fast、Independent、Repeatable、Self-checking、Timely。破坏 Independent 最常见的方式是 `before(:all)` 和全局 fixture。
- 单元测试的边界是"一个方法的一个行为"，结构永远是 Arrange–Act–Assert；断言让测试自己判断成败，不需要人看输出。
- 测试替身（test double）解决"被测代码有协作者、有副作用、不确定"三类问题；stub 控制返回值，mock 则额外要求调用真的发生。
- 覆盖率是探照灯不是奖杯：高覆盖不保证质量，低覆盖一定说明测试不足；单一类型的测试也不够，单元、功能、集成要混着用。

## 1. Red–Green–Refactor

第 1 章把软件保证分成两半：validation（是否做了对的东西）和 verification（是否把东西做对了）。本章只管后者，而手段是让测试成为开发流程的一部分，而不是开发完之后的一道闸门。

敏捷里没有"把代码扔过墙给 QA"这一步。开发者自己写绝大部分测试，QA 的职责转向改善测试基础设施、帮助开发者让代码更可测试、确认客户报的 bug 能复现。当然手工测试仍然有位置：用户验收测试看真实用户怎么用，运维验收测试补跑一些场景，视觉细节（比如两个元素挤在一起好不好看）也只能靠眼睛。但绝大多数测试必须能自动判定成败。

TDD 的四步，对每一条新测试重复：

1. 在写任何实现之前，先写一条测试，描述你期望新代码具有的某个行为。代码还不存在，所以这一步实际上是在"演练你希望拥有的代码"——它逼你先想清楚接口和协作方式。
2. **Red**：运行它，确认它失败，而且是因为"实现还不存在"而失败，不是因为测试自己写错。
3. **Green**：写能让这条测试通过的最简单代码，同时不弄坏任何已有测试。
4. **Refactor**：清理代码或测试里的重复与坏味道。测试是安全网，保证重构没有改变行为。

怎么知道测试写够了？如果上游有 BDD，答案很具体：新代码是为了让某个 Cucumber 步骤通过；一个 scenario 的所有步骤都绿了，就可以停。TDD 刚开始会觉得别扭，但正确使用它很难写出严重缺陷的代码——因为"先写测试"强迫你把依赖和边界想清楚，"可测试的代码通常是清晰的代码"这句话反过来也成立。

## 2. FIRST：好测试的五个性质

- **Fast**：跑当前任务相关的那一小撮测试要足够快，否则会打断思路。慢测试的典型原因是真的去调外部服务或起整个应用。
- **Independent**：测试之间的执行顺序不该影响结果。没有测试依赖别的测试造出来的前置状态，才可以只跑与本次改动相关的一个子集。
- **Repeatable**：结果不能依赖"今天几号"、随机数或某个会变的魔法常量。2000 年那批 Y2K 故障就是测试与代码都写死了两位年份。
- **Self-checking**：每条测试自己知道过没过，不靠人看输出比对。这也是断言存在的意义。
- **Timely**：测试和被测代码同时诞生；在 TDD 里，测试就在代码前面几分钟。

## 3. 一个测试用例的解剖：Arrange–Act–Assert

术语先对齐：被测对象叫 system under test（SUT），可以是一个方法、一组方法甚至整个应用，完全取决于这条测试的视角。一组测试叫 test suite。最细的单元测试里，SUT 通常是一个方法；如果它不调用任何其他方法来帮忙，就叫叶子方法（leaf method）。最容易测的是纯函数（pure function）：无副作用，同样输入永远同样输出。

每条测试都是三段式：Arrange（造前置条件，比如准备两个待合并的列表）、Act（调用 SUT）、Assert（检查结果或行为）。断言的一般形式是"期望某表达式满足某谓词"，RSpec 里可以用值、正则、对象属性，也可以对块断言抛异常或产生副作用：

```ruby
it 'raises when taking square root of negative number' do
  expect { Math.sqrt(-1) }.to raise_error(Math::DomainError)
end

it 'lowers the Defcon level by 1' do
  expect { post_alert("Hostile craft detected") }.
    to change { Defcon.level }.by(-1)
end
```

穷举输入不可行，所以按"会让代码走不同分支"来选值。以闰年判断 `leap?` 为例（能被 400 整除，或能被 4 整除但不能被 100 整除），四类输入就覆盖了全部分支：

| 类别 | 测试值 |
|------|--------|
| 不是 4 的倍数，也不是 100 的倍数 | 1973 |
| 是 4 的倍数，但不是 100 的倍数 | 2008 |
| 是 100 的倍数，但不是 400 的倍数 | 1900 |
| 是 400 的倍数 | 2000 |

每一类一条测试，一条测试只验一个行为。TDD 的做法是先写类别 1 的测试，红了再写刚好够的 `leap?`；然后类别 2，再改。对这么简单的叶子方法，你也可以一次写完再补四条测试——"纯 TDD"是理想，不必教条；但行为复杂的方法上，按类别推进是最省心的。

## 4. 隔离：double、stub、mock 与 seam

让单元测试变难的三件事：SUT 有依赖（调用别的方法或对象）、有副作用（改了测试之外的状态）、不是纯函数（结果取决于时间、随机数等隐式因素）。对策都是"在 Arrange 阶段把不确定的部分换成可控的替身"。

教材的例子是一个查 TMDb 的控制器动作：`Movie.find_in_tmdb` 可能返回空数组、一条、多条，或抛 `Movie::ConnectionError`；控制器对应四种行为，也就是四条测试。要分别触发这四条分支，就得控制 `find_in_tmdb` 的返回。Michael Feathers 把这种"不改源码就能改变行为的地方"叫 seam（接缝）：

```ruby
describe MoviesController do
  describe 'looking up movie' do
    it 'redirects to search page if no match' do
      allow(Movie).to receive(:find_in_tmdb).and_return([])
      post 'review_movie', { 'search_string' => 'I Am Big Bird' }
      expect(response).to redirect_to(review_movie_path)
    end
  end
end
```

读法是："允许 Movie 这个对象接收 `find_in_tmdb` 调用，并返回空数组。" RSpec 在每个 example 结束后会自动注销这些替身，所以替身只对这一条测试可见，Independence 得以保持。`allow` 与 `expect` 的区别很关键：`allow` 只规定"如果被调用就返回什么"，没调用不算错；`expect(Movie).to receive(...)` 则把它变成断言——没调用就失败，且 RSpec 会在 example 结束时自动校验。

术语上，替换单个方法叫 stub（方法桩），替身对象只模仿少数固定行为叫 mock；spy 则让真实调用照常发生，只是把参数和返回值记下来供事后检查。这些统称 test double。替身也有反噬：如果 mock 的协作者自己也有一串协作者，你会写出

```ruby
movie = double('Movie', :pics => [double('Picture', :format => 'gif')])
```

这就是 mock trainwreck，说明被测方法对 `Picture` 的内部知道得太多，是设计问题而不是测试问题。

## 5. 把互联网打桩

单元测试不该真的调外部 API：可能违反服务条款（教材提到有学校因为学生应用反复打测试请求而被封），更重要的是不再 Fast，也不一定 Repeatable。

桩打在哪里取决于测试目的。图 8.5 的做法是桩在模型层，模拟 gem 调 TMDb 的结果；更接近真实的是桩在更靠外的地方：用 Webmock 拦截 HTTP，返回预先存好的 JSON fixture。Webmock 相当于对整个 Web 做 `allow(...).to receive(...)`；VCR 更进一步，第一次真的发请求并把响应录成 cassette，之后重放。做 Cucumber 级别的集成测试时，桩应该打得越远越好，因为这时你关心的是"请求拼得对不对、整条链路通不通"；而单元测试里桩打得近一些反而更省事。

## 6. fixtures 与 factories

需要"真实对象"而不只是替身时，有两条路。若被测方法属于 `Movie` 自身（比如把标题和分级拼成 `name_with_rating`），用 double 去假装 Movie 就不合适——这不是隔离协作者，而是把被测类本身替换掉了。

工厂（factory）用一组合法默认值快速造出完整对象，只覆盖这条测试关心的属性：

```ruby
# spec/factories/movie.rb
FactoryBot.define do
  factory :movie do
    title 'A Fake Title'
    rating 'PG'
    release_date { 10.years.ago }
  end
end

# spec/models/movie_spec.rb
movie = FactoryBot.build(:movie, :title => 'Milk', :rating => 'R')
expect(movie.name_with_rating).to eq 'Milk (R)'
```

`build` 只构造不落库，`create` 会写库。工厂真正的价值出现在两种场景：对象有很多必填属性、而测试只关心其中两三个；以及对象之间有 belongs_to / has_many 关系，比如造一个合法 `Review` 必须先有 `Movie`，让工厂顺手把父对象也造好，测试代码就不用被关系细节淹没。

另一种是 fixture：一组在测试开始前自动加载进测试库的对象，写在 YAML 里，靠符号名取用（`movies(:milk_movie)`）。问题是所有测试都隐式依赖这份全局状态，改一行 fixture 可能让一批测试莫名其妙地红，Independence 被破坏。经验法则是：运行时会变的数据用工厂，运行期间不该变但必须存在的配置类数据（比如时区、语言偏好）才考虑 fixture。无论用哪种，RSpec 都会在每条 example 前把数据库清空并重载 fixture，保证测试看到干净的世界。

## 7. 覆盖率与测试层级

"测多少才算够"没有精确答案。比"尽量多测"更有用的几个视角：代码测试比（code-to-test ratio，`rake stats` 能算）、新 bug 报告率是否下降、以及代码覆盖率。

覆盖率也不止一种，教材用一段两分支的小代码（`foo` 调 `bar`）来区分它们：

| 级别 | 名字 | 要求 |
|------|------|------|
| S0 | method coverage | 每个方法至少被执行一次 |
| S1 | call coverage | 每个方法从每个可能的位置都被调用过 |
| C0 | statement coverage | 每条语句至少执行一次 |
| C1 | branch coverage | 每个分支的每个方向都走过 |
| C2 | path coverage | 每条可能路径都走过 |

C0 做到 100% 不算过分；C1 要精心设计用例；C2 最难，而且专家对"100% 路径覆盖是否值得"并无共识。Ruby 里用 SimpleCov 看 C0/C1，按文件浏览哪些行没被跑到。覆盖率最大的价值是指出"哪里没测"，而不是给你一个可以交差的数字。

不同层级的测试分工如下，任何一层单独用都不够：

| 类型 | 测什么 | 速度 | 定位错误 | 覆盖率 | 用替身 |
|------|--------|------|----------|--------|--------|
| 单元测试 | 一个方法或类 | 很快 | 极好 | 极好 | 经常 |
| 功能测试 | 若干方法/类 | 较快 | 中等 | 中等 | 偶尔 |
| 系统/集成测试 | 大块系统 | 慢 | 差 | 差 | 几乎不用 |

Cucumber scenario 同时是系统测试与验收测试：它像用户一样穿过浏览器到数据库，因此几乎不用替身。Google 的经验比例是 70–20–10：70% 小而专注的单元测试，20% 跨类的功能测试，10% 全栈测试。此外还有 smoke test（先确认首页能开、能登录，再谈别的）、兼容性测试（不同浏览器）、回归测试、性能/压力/安全测试、可访问性测试。更细的方法还有 define–use 覆盖、变异测试（改 `a+b` 为 `a-b`，看测试是否失败）、模糊测试（拿随机或半随机数据砸应用，ffmpeg 两年靠它找出上千个 bug）；黑盒测试只看外部规格，白盒测试利用实现知识挑边界值和最坏输入。

## 常见坑

| 现象 | 原因 | 正确做法 |
|------|------|----------|
| 测试单独跑能过，整组跑就挂 | `before(:all)` 造了共享状态，前面的测试改了它 | 一律用 `before(:each)` / `after(:each)`，必要时打乱顺序跑 |
| 改了 schema 之后测试全红 | 测试库没跟着迁移 | 迁移后跑 `bin/rails db:test:prepare` |
| 单元测试里真的去调外部 API | 图省事，没打桩 | 用 stub / Webmock / VCR，保住 Fast 与 Repeatable |
| 全绿但上线就炸 | 所有跨类调用都被 stub 掉了，接口从没真正对上 | 补功能测试与集成测试，别只在单元层打转 |
| 为了让覆盖率到 100% 写空断言 | 把指标当目标 | 用覆盖率找盲区，不设硬指标；混合多种测试手段 |
| 测试里出现 mock trainwreck | 被测方法知道太多协作者的内部 | 先改设计（提取方法/搬移职责），再写测试 |
| 以为 100% 覆盖就等于没 bug | 覆盖率不评价断言质量，也覆盖不到集成点 | 记住 Dijkstra 的话：测试能显示 bug 存在，但不能证明它不存在 |

## 自测

1. 严格 TDD 下，为什么 Cucumber 第 2 步失败后必然要经历若干轮 Red–Green–Refactor？
   <details><summary>答案</summary>

   因为第 2 步需要的代码还不存在。TDD 要求先为这段代码的某一个行为写一条聚焦的单元测试，看它失败（Red），再写最少代码让它通过（Green），然后重构。一个 scenario 步骤往往需要多轮这样的循环，直到该步骤变绿。

   </details>

2. 单元测试真的调用外部服务，通常破坏 FIRST 的哪两条？
   <details><summary>答案</summary>

   Fast 和 Repeatable。网络往返比本地计算慢得多；而且对方服务的可用性、返回内容都不由你控制，同一条测试今天过明天可能失败。

   </details>

3. `allow(...).to receive(...)` 和 `expect(...).to receive(...)` 的区别是什么？
   <details><summary>答案</summary>

   前者只设置桩：如果方法被调用就返回指定值，没被调用也不算失败。后者同时是断言：方法必须被调用，RSpec 会在 example 结束时自动校验，因此不需要额外写一行检查。

   </details>

4. 为什么 fixture 容易破坏测试的 Independence，而 factory 不会？
   <details><summary>答案</summary>

   fixture 是全局预加载的数据，所有测试共享同一份初始状态；改 fixture 就可能改变一批测试的前提，比如"表里本来有几条记录"。factory 按每条测试的需要现场造对象，不依赖任何全局初始状态。

   </details>

## 延伸

- 教材 §8.3 的 Elaboration 讲了 C、Java、Ruby 三种语言里 seam 的不同做法，能解释为什么 Ruby 的测试写起来最轻。
- RSpec 文档：<https://rspec.info/>；`within`、`have_selector` 等 Capybara matcher 见 <https://rubydoc.info/github/teamcapybara/capybara>。
- 工具链：FactoryBot <https://github.com/thoughtbot/factory_bot_rails>、SimpleCov <https://github.com/colszowka/simplecov>、Webmock <https://github.com/bblimke/webmock>、VCR <https://github.com/vcr/vcr>。
