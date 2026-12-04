# 02 · 学一门新语言：以 Ruby 为例

**一句话：** 这一章给出一套"如何快速吃掉一门新语言"的检查表，并用 Ruby 示范三个最容易卡住老手的点——一切皆对象、诗歌模式、以及靠 mix-in 和 block 实现的复用。

> 教材：[第 2 章 How to Learn a New Language](https://cs169.org/fa26/assets/textbook/02-how-to-learn-a-new-language.pdf)（ESaaS 2nd ed.）
> 课程模块：[Module 2](https://cs169.org/fa26/modules/02/)
> 专栏：[UC Berkeley CS169](/learning/cs169/)

## TL;DR

- 今天学语言多半是为了用某个框架：Ruby 诞生十年后才因 Rails 走红，所以"语言特性"要放在"框架结构"里学。
- 多数命令式 OO 语言的语法差异很小，真正决定你写得好不好的是 idioms：Ruby 的 block、mix-in、诗歌模式。
- Ruby 里没有"属性"，`person.age = 40` 是调用 `age=` 方法；把它当赋值语句读，会写出一堆看不懂的 bug。
- 结对编程的收益不在"两个人写得更快"，而在持续评审与知识转移；总工时其实会上升约 15%。
- 依赖管理的坑几乎都来自版本约束：Gemfile 写约束、Gemfile.lock 锁实际版本，两个都进版本库。

## 1. 先学"怎么学"，再学语言

教材用一句中国谚语定调：授人以鱼不如授人以渔。它把 stack 定义得很松——语言、框架、子系统的任意组合——并指出学习者真正需要的技术词汇只有三块：

1. 这门语言**哪里不一样**（类型、idioms、库管理方式）。
2. 框架**规定了什么应用结构**（有哪些 moving parts，怎么协作）。
3. 语言特性**如何暴露**这个结构（例如 Rails 靠 reflection 与 metaprogramming 实现 convention over configuration）。

于是有了这份 8 点清单：types and typing、primitives、methods、abstraction and encapsulation、idioms、libraries、debugging、testing。前四项在任何语言里都半天能过一遍；后四项才是决定生产力的地方——尤其是 libraries，教材直言"学库的时间通常远超学语言本身"。

这里有个反复出现的陷阱：**用旧语言的方式写新语言**。StackOverflow 的研究也证实，旧经验既是助力也是干扰——你以为在迁移概念，其实是在给新语言套上旧语言的天花板。看到 `person.age`，请读成"向 person 发送 age 消息"，而不是"读取 age 字段"。

## 2. 结对编程：把 code review 变成常态

XP 里最反直觉的实践是两个人在一台机器上写代码：

- **driver** 负责敲，边敲边把思路说出来，专注当下这一步怎么做。
- **observer / navigator** 逐行看，同时想"下一步会不会撞墙"，并随时打断。

关键在轮换。一个人长期开车、另一个人长期旁观，结果就是后者彻底掉线——教材把这列为明确的 pitfall。更健康的做法是 per-task 换搭档（promiscuous pairing），四个人能排出六种组合，知识扩散得最快。数据上：Cockburn 与 Williams 的研究显示开发时间下降 20%–40%，初次提交的测试失败率从 30% 降到 15%，但**总工时多了约 15%**。后续的元分析补充了一个条件：任务简单时结对更快，任务复杂时结对质量更高。所以别把结对当省人力的手段，它是拿工时换质量和知识扩散。

## 3. 一切皆对象，连加法都是消息

Ruby 的世界观是"extreme object orientation"。两条原则足够支撑阅读：

1. 每个值都是对象，每个操作都是方法调用，每个方法调用都有返回值。
2. 只有实例方法对外可见，实例变量永远不直接暴露。

于是这些表达式都成立：

```ruby
5.class              # => Fixnum（新版 Ruby 里是 Integer）
5.class.superclass   # => Integer，方法链
5.respond_to?(:+)    # => true，反射
5.send(:+, 3)        # => 8，与 5 + 3 等价
```

`a.b` 永远是"向 a 发送 b"。所以 `3 + 2` 调的是 `Fixnum#+`，`"foo" + "bar"` 调的是 `String#+`——同名方法，两套实现。这也是 Ruby 里很少谈"类型转换"的原因：行为由 receiver 的类（及其祖先、mix-in）决定。

## 4. 没有属性，只有 accessor

新手最容易误解的一段代码：

```ruby
class Movie
  attr_accessor :title   # 可读可写
  attr_reader   :year    # 只读

  def initialize(title, year)
    @title, @year = title, year
  end

  def full_title
    "#{@title} (#{@year})"
  end
end

beautiful = Movie.new('Life is Beautiful', 1997)
beautiful.title = 'La vita e bella'   # 调用 title= 方法，不是赋值
beautiful.full_title                  # => "La vita e bella (1997)"
beautiful.year = 1998                 # NoMethodError
```

三件事值得记住：

- `attr_accessor` 不是声明，它是一个**在运行时定义方法**的普通方法调用，属于 metaprogramming。
- 未赋值的实例变量读出来是 `nil`，不会报错。
- 调用方无法区分 `title` 是直接包了一层变量还是现场算出来的。这是 Uniform Access Principle：对象的内部实现不该泄漏到接口上。

## 5. 命名与真值：两件必须记住的事

| 种类 | 写法 | 约定 |
|------|------|------|
| 局部变量 | `movie_list` | snake_case，裸词 |
| 实例变量 | `@title` | 类内可见，靠 accessor 暴露 |
| 类变量 | `@@count` | 慎用，跨子类共享 |
| 常量 / 类名 | `Movie`、`MAX_ROWS` | 类名 UpperCamelCase，常量全大写 |
| 符号 | `:octocat` | 不可变 token，常用作枚举与关键字 |

真值规则更值得背下来：Ruby 里只有 `false` 和 `nil` 是 falsy，`0`、`""`、`[]` 全是 truthy。这跟 Python（`0` falsy）、JavaScript（`""` falsy）都不一样，跨语言迁移时最容易在这里翻车。

## 6. 诗歌模式与关键字参数

Ruby 允许在解析不歧义时省掉参数括号，也允许省掉最后一个 hash 参数的花括号。教材用 Rails 的 `link_to` 举例，下面两行语义完全相同：

```ruby
link_to('Edit', { controller: 'students', action: 'edit' })
link_to 'Edit', controller: 'students', action: 'edit'
```

第二行省掉的是括号和花括号，不是信息；老代码里还会看到 `:controller => 'students'` 这种 hash rocket，Ruby 1.9 之后可以换成 `controller:`。判断标准只有一条：省完之后仍然一眼能读出每个参数归谁，否则就把括号加回来——这种"省略到刚好能读"的风格就是 poetry mode。

Ruby 2.0 之后有了真正的关键字参数，可以给默认值、也可以乱序传：

```ruby
def greet(name, last_name: "", greeting: "Hi")
  "#{greeting}, #{name} #{last_name}!"
end

greet("Dave")                                    # => "Hi, Dave !"
greet("Dave", greeting: "Yo", last_name: "Fox")   # => "Yo, Dave Fox!"
```

好处是调用点自解释——`greet("Dave", "Fox")` 你得回去看定义，`last_name: "Fox"` 不用。

## 7. Block、Enumerable 与 duck typing

block 就是没有名字的方法（匿名 lambda），并且是 closure：执行时能看到定义处的整个词法作用域。

```ruby
def print_movies(movie_list)
  movie_list.each do |m|
    puts "#{m.title} (rated: #{m.rating})"
  end
end
```

`each` 是 internal iterator——遍历方式由 receiver 决定，调用方完全不需要知道 `movie_list` 到底是 Array 还是 IO。

关键在后面：`map`、`select`、`reject`、`sort_by`、`min` 这些方法**不在 Array 里**，而在 `Enumerable` 模块里，只要你的类实现了 `each`，`include Enumerable` 就能白拿一整族集合操作。这就是 mix-in：不需要像 Java interface 那样提前声明，只要"叫起来像鸭子"（duck typing）就行。

同理，定义了 `<=>` 再 `include Comparable`，就自动获得 `<`、`>`、`==`、`between?`。代价是没有静态类型检查：类没实现 `each` 却在 `map`，错误推迟到运行时才炸。

## 8. Gems 与 Bundler：把"能跑"变成"到哪都能跑"

Ruby 的外部库打包成 gem，`require "stripe"` 就能用。真正难的是依赖图——教材举的例子是 GitLab 直接依赖约 400 个 gem，加上传递依赖超过 800 个。

Bundler 的模型很干净：`Gemfile` 写**约束**，`Gemfile.lock` 记**实际解析结果**，两者都提交。别人 clone 下来第一件事是 `bundle install`；跑命令用 `bundle exec`，否则可能激活了机器上另一份同名 gem，出现本地能跑、CI 挂掉的诡异现象。

版本号遵循 semantic versioning：`major.minor.patch`，patch 修 bug、minor 加功能且向后兼容、major 可能破坏 API。`~> 2.4` 表示"锁到 2.4.x"，`~> 2` 表示"锁到 2.x"。

破坏性升级的正确姿势是分步走，而不是一步跳到最新：`2.7.3` → 升到 `2.8.1` → 清掉所有 deprecation warning → 升到 `3.0.0` → 再升 `3.1.0` → 最后 `3.1.5`。日常则用 `bundle update <gem>` 只升单个 gem，用 `bundle exec` 确保命令跑在锁定的版本上。在 major 之前把警告处理干净，迁移就从"猜测"变成了"照单执行"。

## 常见坑

| 现象 | 原因 | 正确做法 |
|------|------|----------|
| `person.age = 40` 以为在改字段 | Ruby 没有 public 字段，只有方法 | 读成"发送 `age=` 消息"，并在方法里做校验 |
| `['foo'].include?(:foo)` 返回 false | symbol 与 string 不是同一类型 | 明确 API 要哪一种，必要时 `to_sym` / `to_s` |
| 方法里写 `x = 3`，`x=` 没被调用 | 解析成了局部变量赋值 | 写 `self.x = 3`，把方法调用显式化 |
| `require` 与 `include` 混用 | 前者加载文件，后者混入模块 | 加载 gem 用 `require`，引入行为用 `include` |
| 手写 `for` 循环 | 拿不到 Enumerable 的复用 | 用 `each` / `map` / `select`，让集合自己管遍历 |
| 盲抄教程能跑，改需求就崩 | 不理解机制，只复制了结果 | 先弄清为什么，再改写成自己的场景 |

## 自测

1. `5.superclass` 为什么报 undefined method？
   <details><summary>答案</summary>

   `superclass` 是定义在类对象上的方法，而 `5` 是一个整数实例，不是类。要写成 `5.class.superclass`，先拿到 `Integer` 这个类对象再问它的父类。

   </details>

2. 给 `Movie` 加一个 `year=` 却不想让外面随便改年份，Ruby 里怎么做？
   <details><summary>答案</summary>

   什么也不做——只保留 `attr_reader :year`，把写操作收进一个有语义的方法（如 `remaster!(new_year)`）。Ruby 没有 public 字段，可见性完全由你暴露哪些 accessor 决定。

   </details>

3. 一个类 `include Enumerable` 但没实现 `each`，调用 `map` 会怎样？
   <details><summary>答案</summary>

   `Enumerable#map` 内部会向 receiver 发送 `each`，于是抛 `NoMethodError`。因为 Ruby 没有静态检查，这类契约只能靠文档和测试保证。

   </details>

4. `~> 2.4` 和 `>= 2.4` 在 Gemfile 里的差别是什么？
   <details><summary>答案</summary>

   `~> 2.4` 允许升到 2.4.x 的任意 patch，但不会进 2.5；`>= 2.4` 允许一路升到 3.x、4.x，等于放弃了 minor 级别的保护。生产项目通常用前者。

   </details>

## 延伸

- 教材 §2.3–2.4 的 Figure 2.2–2.11：语法速查、desugared 调用、集合方法表
- 教材 §2.7 Fallacies and Pitfalls，七个坑的完整说明
- Ruby 官方文档 Enumerable：<https://ruby-doc.org/core/Enumerable.html>
- Bundler 文档：<https://bundler.io/>
