# 11 · 设计模式：把会变的东西关进一个小盒子

**一句话：** 这一章不背模式目录，而是从 SOLID 五条原则和设计异味出发，说明模式解决的是什么问题——把"会变的部分"隔离出来，让加需求时改的是新代码而不是旧代码。

> 教材：[第 11 章 Design Patterns for SaaS Apps](https://cs169.org/fa26/assets/textbook/11-design-patterns-for-saas.pdf)（ESaaS 2nd ed.）
> 课程模块：[Module 11](https://cs169.org/fa26/modules/11/)
> 专栏：[UC Berkeley CS169](/learning/cs169/)

## TL;DR

- 模式的本质是"分离变化"：把可能变的部分放进独立的类或接口，稳定部分就不必跟着改。
- SOLID 是判断标准，设计异味是报警器，重构是手段，模式只是某些重构的落点——顺序反了就会为了用模式而用模式。
- Case Statement 异味指向 OCP 违规，Refused Bequest 指向 LSP 违规，Mock Trainwreck 指向 Demeter 违规；三个症状对应三种典型修法。
- Ruby 的动态特性让 Adapter、Observer、Iterator 这类模式写起来极短，但"写起来短"不代表"应该写"——过早引入模式会增加类和间接层。
- 最实用的自检不是问"用了几个模式"，而是问"下次改需求，我要动几个文件"。

## 1. 四个让代码变丑的机制

教材把 SOLID 想避免的问题归成四类，比背缩写有用：黏滞（viscosity）是明知 hack 不对但 hack 更快，于是大家都走捷径；不可移动（immobility）是想复用的功能被焊死在应用里；无谓重复（needless repetition）让改一处要动十处，即 shotgun surgery；无谓复杂（needless complexity）是为了"将来可能需要"提前塞进通用性。

第 9 章讲方法级异味，这一章讲类与类之间关系的异味。两者结构完全对称：SOFA 对方法、SOLID 对类架构，圈复杂度与 LCOM 分别是两级的定量报警器，提炼方法与提炼类（Extract Class）分别是两级的修法。区别只在于改完之后动的是"类之间的边界"，而不是"方法内部的语句"。

## 2. SRP：一个类只有一个改它的理由

单一职责原则（Single Responsibility Principle, SRP）说的是：一个类应该只有一个职责，也就是只有一个原因会让它改变。教材的例子很具体——把单点登录做成 `SessionsController`，而不是往 `MoviegoersController` 里加 action。因为"用户是谁"和"用户怎么登录"是两件事，后者会随认证方案变化，前者不会。

判断标准有个土办法：如果一个类的职责没法在 25 个词内说清，它大概不止一个职责。定量信号是 LCOM（Lack of Cohesion Of Methods）：方法之间不共享实例变量、也不互相调用，就说明这个类其实是几个类挤在一起。定性信号是 Data Clump——一组值总是成组地传进传出，说明它们该有自己的类。

```ruby
class Moviegoer
  attr_accessor :name, :street, :phone_number, :zipcode
  def format_address(street, phone_number, zipcode) # data clump
    "#{street} / #{format_phone_number(phone_number)} / #{check_zipcode(zipcode)}"
  end
end

# Extract Class 之后：Moviegoer 只剩"人"，地址有了自己的家
class Moviegoer
  attr_accessor :name
  has_one :address
end

class Address
  belongs_to :moviegoer
  attr_accessor :phone_number, :zipcode

  def format_address # 不再接收参数，操作的是 self
    "#{moviegoer.street} / #{format_phone_number} / #{check_zipcode}"
  end
end
```

注意最后一步：方法从"接收三个参数"变成"操作自己的状态"。参数列表缩短只是表象，真正的收益是职责边界清楚了。

## 3. OCP：加功能时不该改旧代码

开闭原则（Open/Closed Principle, OCP）要求类"对扩展开放，对修改关闭"。最典型的违规长这样：

```ruby
class Report
  def output
    formatter = case @format
                when :html then HtmlFormatter.new(self)
                when :pdf  then PdfFormatter.new(self)
                end
  end
end
```

每加一种输出格式就要改 `Report#output`，而且 `Report` 里其他类似的分支也得一起改。Case Statement 异味就是在提示这件事。Ruby 里最省事的修法是让约定代替分支：

```ruby
class Report
  def output
    formatter_class = @format.to_s.classify.constantize  # :pdf -> "PdfFormatter"
    formatter_class.new(self).output
  rescue NameError  # 处理非法的 formatter 类型，原版代码没有这一步
  end
end
```

三个模式的取舍点在于"共性在哪一层"：

| 模式 | 共性 | 变化点 | 实现方式 | 何时用 |
|------|------|--------|----------|--------|
| Template Method | 步骤集合相同（header/body/footer） | 每一步的实现 | 继承，父类定骨架 | 流程固定，只有步骤细节不同 |
| Strategy | 整个任务相同 | 步骤集合本身 | 组合，委托给策略对象 | 各实现的流程差别很大 |
| Decorator | 基础行为相同 | 附加的可选特性 | 组合，层层包裹 | 特性可任意叠加，子类会组合爆炸 |
| Abstract Factory | 创建接口相同 | 具体类要到运行时才知道 | 约定/注册表 + 反射 | 类型由配置或参数决定 |

Decorator 解决的是"子类排列组合爆炸"：PDF 要支持加密、支持水印，用继承就是四个子类加重复代码；用包装则是一个基础类加两个装饰器，`PdfWithWatermarkFormatter.new(PdfWithPasswordFormatter.new(PdfFormatter.new))` 按需叠加。Rack 的中间件栈就是这个模式在基础设施层的形态：每个 middleware 拿到 request、加工、再交给下一层，SSL、认证、性能计时、HTTP 缓存都是这样"贴"上去的——不改被装饰者的代码，这是 OCP 的直接兑现。

## 4. LSP：子类不能耍赖

里氏替换原则（Liskov Substitution Principle, LSP）说：为类型 T 写的方法，换成 T 的任何子类也必须正确工作。Square 继承 Rectangle 是经典反例——`make_twice_as_wide_as_high` 在正方形上无解，于是子类要么破坏父类契约，要么抛异常，后者叫 Refused Bequest：子类不想要父类的实现，那它凭什么是子类？修法是把继承换成组合：`Square` 内部持有一个 `Rectangle`，自己只暴露 `side=` 和 `area`。Ruby 的鸭子类型让它仍能出现在大多数需要 Rectangle 的地方；静态语言则要显式抽一个接口出来。

## 5. I（依赖注入）：把"用谁"推迟到运行时

教材把 SOLID 的 **I** 用来指依赖注入（dependency injection），**D** 指 Demeter——这是它对 Ruby 的调整：Ruby 没有编译期接口，接口隔离（ISP）很少成为问题，而越界访问（Demeter）反而常见。按更通用的命名，这里对应依赖倒置原则（Dependency Inversion Principle, DIP）：两个类互相依赖、而实现可能变时，应该让它们都依赖一个中间抽象，依赖注入是把具体实现传进去的常见做法。教材的例子是邮件营销：

```ruby
class EmailList
  delegate :send_email, to: :mailer
  def initialize(mailer_type) = @mailer = mailer_type.new  # 原来是 MailerMonkey.new
end

mailer = Config.has_amiko? ? AmikoAdapter : MailerMonkey
EmailList.new(mailer).send_email_to(moviegoers)
```

接上 Amiko 时冒出了第二个问题：它的 API 比 `send_email` 复杂得多。这时用 Adapter——把 Amiko 的 `authenticate` + `send_message` 包成调用方期待的 `send_email`。如果适配的同时还简化了 API（只暴露邮件相关的那一小块），就叫 Façade。Proxy 则相反，接口一模一样，但可能延迟、缓存或改变行为；ActiveRecord 的 `where` 返回的关系对象就是 Proxy，链式调用时根本没发查询。

还有一个更朴素的变体：要临时关掉某个功能，与其在调用点写满 `if enabled?`，不如注入一个 Null Object——方法都在，调用安全，什么也不做。条件没了，shotgun surgery 也没了。

## 6. Demeter：别伸手进别人的口袋

迪米特原则（Demeter Principle）要求：方法只能调用自己类的方法，以及自己实例变量所属类的方法；再远就是禁忌。违规写法是 `moviegoer.wallet.credit_balance -= due_amount`——`MovieTheater` 越过了 `Moviegoer` 直接操作 `Wallet` 的内部。Wallet 一旦把 `credit_balance` 改名，两个类之外的第三个类就得跟着改。

症状有两个：Inappropriate Intimacy（不当亲密）和测试里的 Mock Trainwreck（为了测一行代码要串三层 double）。解法还是委托，但要做到底——不是委托属性，而是委托行为：

```ruby
class Wallet
  attr_reader :credit_balance
  def withdraw(amount)
    raise InsufficientFundsError if amount > @credit_balance
    @credit_balance -= amount
  end
end

class Moviegoer
  def pay(amount) = wallet.withdraw(amount)
end

class MovieTheater
  def collect_money(moviegoer, amount) = @collected_amount += moviegoer.pay(amount)
end
```

支付失败该抛什么异常，这个决定也一并收进了 Wallet——因为它本来就属于那里。Observer 是另一种避免越界的方式：`EmailList` 观察 `Review` 和 `Moviegoer` 的创建事件，收到通知再发信，完全不需要知道对方内部怎么存数据。

## 7. 剩下的 GoF：Factory、Singleton、MVC

Factory（含 Abstract Factory / Factory Method）解决"创建哪个类要到运行时才知道"。教材提醒一个实现细节：别用 `initialize` 实现工厂，构造器按定义必须返回本类实例；命名成 `create`，用 `Object.const_get(subclass).send(:new, *args)` 去造对象。

Singleton 保证一个类只有一个实例并提供全局访问点。它属于创建型，但风险明确：全局状态让测试互相污染（顺序一变结果就变），也让依赖关系隐形。Rails 应用里真需要它的场景很少——配置对象、连接池已经由框架管了；手写之前先问"这是不是只是我想少传一个参数"。

MVC 在本书里是架构/结构模式，不是类级模式：把"数据与业务规则"（Model）、"渲染"（View）、"请求编排"（Controller）分开，让三者独立演化。Rails 把它做成框架骨架，所以你在 MVC 里写代码时，其实是在别人选好的模式里工作。

## 8. 模式什么时候有害

教材的立场比"要多用模式"克制得多：GoF 作者本人就反对用"用了多少模式"来衡量设计质量。太早用，你会为一个还不存在的需求实现完整通用性，多出一堆类、方法和间接层；太晚用，代码已经长成 antipattern，重构成本高。判断依据只能是经验，而经验的来源是反复做错。

给了一个可以直接照着走的检查清单 6S，从抽象到具体：Site（新代码放对位置了吗，该不该抽成 service object）、SOLID、SOFA（方法短、做一件事、参数少、单一抽象层）、Smells（异味与自动化工具）、Style（与代码库现有风格一致）、Sign-off（开 PR 让团队说 LGTM）。前五个自己能查，最后一个必须找人——这也是模式之外最有效的一步。

## 常见坑

| 现象 | 原因 | 正确做法 |
|------|------|----------|
| 一个类 800 行，LCOM 很难看 | 动态语言没有编译代价，类就慢慢长胖了 | 用 Extract Class 把成组的变量和方法搬出去 |
| 每加一种类型就改 `case` | Case Statement 异味，OCP 违规 | 用约定 + 反射，或 Strategy/Template Method |
| 子类重写父类方法后直接抛异常 | Refused Bequest | 改成组合 + 委托，不要继承 |
| 测试里要串三层 `double` | Demeter 违规的 Mock Trainwreck | 委托行为而非属性，让测试只需一层协作者 |
| Adapter 写了一堆，调用方还是要改 | 适配的是实现，而不是调用方期待的接口 | 以调用方的 API 为准，把复杂的那侧包进去 |

## 自测

1. 一个 `Report` 类既负责取数、又负责排版、还负责发邮件。用 SOLID 诊断，并说出最省事的第一步。
   <details><summary>答案</summary>

   违反 SRP：三个理由会让它改变。第一步是把"发邮件"抽成独立的类或 service object，因为它与报表内容无关，且依赖外部服务最容易变。取数与排版也应在第二次变化出现时再拆，避免一次拆过头。

   </details>

2. Template Method 和 Strategy 都能消除 `case`，怎么选？
   <details><summary>答案</summary>

   看共性在"步骤集合"还是"整个任务"。若所有变体都是 header→body→footer 三步，只是每步实现不同，用 Template Method（继承，父类定骨架）；若各变体的步骤数量与顺序都不同，用 Strategy（组合，整体委托出去）。

   </details>

3. 为什么教材说 Ruby 里很多模式"写起来短"，却不等于"应该写"？
   <details><summary>答案</summary>

   鸭子类型和开放类让 Adapter、Observer、Null Object 只要几行，省掉了静态语言里的接口与工厂样板。但模式的成本主要不是代码行数，而是多出来的间接层与阅读负担；问题不存在时引入模式，收益为零、成本为正。

   </details>

4. 有人用"这个项目用了 12 个设计模式"来证明架构好，怎么反驳？
   <details><summary>答案</summary>

   模式是对特定问题的解法，不是质量指标。GoF 原文就警告过这种衡量方式；模式数量多往往意味着提前引入了通用性（needless complexity）。更靠谱的指标是"加一个新需求要改几个文件"和"新人多久能看懂这块"。

   </details>

## 延伸

- 教材 §11.1 的 Figure 11.3（23 个 GoF 模式分类）与 Figure 11.4（SOLID 对照表）
- 教材 §11.9 的 6S 清单与 §11.10 Fallacies and Pitfalls
- Sandi Metz《Practical Object-Oriented Design in Ruby》：<https://poodr.com>
