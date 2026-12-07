---
title: "从 Ruby 到 Rails 中间的五层桥：Rack、Zeitwerk、ActiveSupport、ActiveRecord，和一次请求的旅程"
date: 2026-12-07 10:00:00 +0800
categories: [ruby, rails]
tags: [ruby, rails, rack, zeitwerk, activesupport, activerecord, autoloading]
description: >-
  学会 Ruby 的类、模块、块、异常之后，读 Rails 仍然"每个词都认识、连起来不懂"，缺的是中间的
  四层库和一套约定。这篇把 Ruby → Rails 之间的过渡拆成五层：语言特性用得更狠的地方、Rack 协议、
  Zeitwerk 自动加载、ActiveSupport 扩展、ActiveRecord 抽象；每层都给出不装 Rails 也能跑的
  最小实验，最后把它们钉到 Rails 的启动链路与一次请求的旅程上。
---

学 Ruby 时你写的是一段脚本：`ruby x.rb`，从上到下执行，`puts` 出结果。Rails 里你写的是
**一个进程 + 一套约定 + 一个 Rack 应用**：没有 `main` 被调用，`run` 由谁触发、`User` 这个常量
从哪来、`params` 是谁传的，全都不在语言层。

中间的四层东西，才是"过度"（过渡）真正发生的地方：

| 层 | 它解决什么 | 不装 Rails 也能验证 | 在 Rails 里的位置 |
| --- | --- | --- | --- |
| L1 Ruby 语言 | 模块/元编程/异常——Rails 把它们用到了极致 | `ruby -e` 十行 | 整个框架都是 Ruby 写的 |
| L2 Rack | HTTP 请求怎么变成一个方法调用 | `Rack::MockRequest` + lambda | `config.ru` 里的 `run Rails.application` |
| L3 Zeitwerk | 常量与文件路径的映射（不用 `require`） | `Zeitwerk::Loader` | `app/` 的自动加载 |
| L4 ActiveSupport | Ruby 标准库的"顺手化"补丁 | `require "active_support/all"` | `1.hour.ago`、`blank?`、`Concern` |
| L5 ActiveRecord | 表 → 对象、SQL → 方法 | `establish_connection` + sqlite 内存库 | 模型层的基类 |

下面每一层都给一个真跑过的实验，最后再看它们怎么串成一次请求。

## L1 Ruby：Rails 把语言特性用到了什么程度

| 语言特性 | 你会用它做什么 | Rails 用它做什么 |
| --- | --- | --- |
| `module` + `include` | 组织命名空间 | `ActiveSupport::Concern`、`has_many` 注入类方法 |
| `method_missing` / `define_method` | 玩具式 DSL | `ActiveRecord` 的属性读取、`find_by_*`、`scope` |
| `Symbol#to_proc`（`&:name`） | 写起来短 | 集合方法链、`map(&:id)` |
| 异常层级 | `rescue => e` | `rescue_from`、`ActionController::ParameterMissing` |
| `frozen_string_literal` | 省内存 | 全框架默认冻结字面量 |

一个最小的"Rails 风味"Ruby 例子——不用任何 gem：

```ruby
module Trackable
  def self.included(base)          # 相当于 Concern 的 included 块
    base.extend(ClassMethods)
  end
  module ClassMethods
    def tracked? = true
  end
  def trace = "traced"
end

class Order; include Trackable; end
Order.tracked?      # => true
Order.new.trace     # => "traced"
```

看懂这个，就理解了 `has_many :posts` 为什么能同时给你 `user.posts` 和 `User.reflect_on_association`。

## L2 Rack：一个应用就是"响应 `call(env)` 的对象"

这是 Ruby → Rails 最大的一次心智跳跃：**HTTP 不再是你自己解析的字符串，而是一个 Hash**。

```ruby
app = lambda do |env|
  [200, { "content-type" => "text/plain" },
   ["path=#{env["PATH_INFO"]} method=#{env["REQUEST_METHOD"]}\n"]]
end

class Timer                                    # 中间件就是"包一层"
  def initialize(app) = @app = app
  def call(env)
    t = Process.clock_gettime(Process::CLOCK_MONOTONIC)
    status, headers, body = @app.call(env)
    ms = ((Process.clock_gettime(Process::CLOCK_MONOTONIC) - t) * 1000).round(2)
    [status, headers.merge("x-runtime-ms" => ms.to_s), body]
  end
end

stack = Rack::Builder.new { use Timer; run app }.to_app
res = Rack::MockRequest.new(stack).get("/users/1")
```

本机实测输出：

```text
status=200
headers={"content-type"=>"text/plain", "x-runtime-ms"=>"0.0"}
body=path=/users/1 method=GET
```

三个概念一次到位：

- **契约**：返回值必须是 `[status, headers, body]`，`body` 只要能 `each` 就行（不一定是一次性字符串）；
- **中间件**：`use` 就是"包一层"，不改应用改环境——Rails 的 `ActionDispatch::MiddlewareStack` 全是这个形状；
- **`env`**：一个约定好的 Hash（`PATH_INFO`、`REQUEST_METHOD`、`rack.input`…）。`params` 不是魔法，
  它是这堆东西被 `ActionDispatch::Request` 解析后的结果。

Rails 项目的 `config.ru` 只有一句核心：

```ruby
run Rails.application      # 因为 Application 自己就实现了 #call
```

## L3 Zeitwerk：常量名就是文件路径

Ruby 的 `require` 是"按路径加载文件，执行它，然后忘掉"。Rails 用的是另一套：**你从不 `require`，
常量名与文件路径一一对应**，加载发生在第一次引用时（生产环境启动时 `eager_load` 全部加载）。

```ruby
# lib/acme/client.rb
module Acme
  class Client
    def hi = "hi from autoload"
  end
end
```

```ruby
loader = Zeitwerk::Loader.new
loader.push_dir("lib")
loader.setup
Acme::Client.new.hi      # => "hi from autoload"   ← 全程没有一个 require
loader.eager_load
```

**约定是硬约束，不是建议。** 文件名叫 `oops.rb`、里面却定义了别的类，本机实测直接抛：

```text
Zeitwerk::NameError: expected file /tmp/gap/lib3/acme/oops.rb
to define constant Acme::Oops, but didn't
```

这也解释了两个新手最常见的困惑：

- 为什么改了 `app/models/user.rb` 不用重启？因为 Zeitwerk 在开发环境支持卸载/重载常量
  （细节见[自动加载那篇](/posts/autoloading-and-reloading-constants/)）；
- 为什么 `lib/` 里的文件有时"找不到"？`app/` 的路径由框架管，`lib/` 默认**不在**自动加载路径里，
  要么显式 `require`，要么把它加进 autoload paths（不同版本 DSL 名称不同，用 `Rails.autoloaders`
  查当前状态）。

## L4 ActiveSupport：标准库的"顺手化"

ActiveSupport 是 Rails 的地基：它先给 Ruby 打一批补丁，别的组件才好写。

```ruby
require "active_support/all"

"".blank?                       # => true
" ".blank?                      # => true
1.hour.ago.class                # => Time
{ "a" => 1 }.with_indifferent_access[:a]   # => 1
```

本机实测输出：

```text
blank?: true  true  true
1.hour.ago 是 Time: Time
HashWithIndifferentAccess: 1
Concern: tracked?=true trace=traced
```

`ActiveSupport::Concern` 值得单独说：它是 L1 那个 `included` + `ClassMethods` 手写法的**官方版**，
多了依赖声明（`included do ... end`、`class_methods do ... end`），这也是 Rails 里 gem 常用
的"可复用行为"写法。

## L5 ActiveRecord：表 → 对象

ActiveRecord 既是**设计模式**（表行映射成对象）也是一个 gem。不装 Rails 也能跑——这段是本机实测：

```ruby
require "active_record"
ActiveRecord::Base.logger = Logger.new($stdout)
ActiveRecord::Base.establish_connection(adapter: "sqlite3", database: ":memory:")

ActiveRecord::Schema.define do
  create_table(:users) { |t| t.string :name }
  create_table(:posts) { |t| t.string :title; t.references :user }
end

class User < ActiveRecord::Base; has_many :posts; end
class Post < ActiveRecord::Base; belongs_to :user; end

u = User.create!(name: "sky")
u.posts.create!(title: "hello")
puts User.where(name: "sky").to_sql
puts u.posts.first.user.name
```

真实 SQL（日志原文，含 sqlite 的 `RETURNING`）：

```text
INSERT INTO "users" ("name") VALUES (?) RETURNING "id"
INSERT INTO "posts" ("title", "user_id") VALUES (?, ?) RETURNING "id"
SELECT "users".* FROM "users" WHERE "users"."name" = 'sky'
SELECT "posts".* FROM "posts" WHERE "posts"."user_id" = ? ORDER BY "posts"."id" ASC LIMIT ?
```

三个转变：

1. **`attr_accessor` → 列**：属性不是你在类里声明的，是 `Schema` 反射出来的；
2. **方法调用 → SQL**：`where(name:)` 只是拼 `WHERE`，不执行；`.first`/`.each` 才触发查询
   （想看清这层，见[一条 SQL 的完整往返](/posts/activerecord-sql-round-trip/)）；
3. **对象状态**：`User.new` 的 `persisted?` 是 `false`，`create!` 之后才是 `true`——"内存对象"
   与"数据库行"是两个状态，Rails 用 `new_record?`/`dirty` 把差异显式化。

## 这五层在 Rails 启动时的位置

`config/boot.rb` 之后，`Rails.application.initialize!` → `run_initializers`（railties 8.1.3）：

```ruby
def initialize!          # ->
  run_initializers(group, self)
end

def initializers
  Bootstrap.initializers_for(self) +
  railties_initializers(super) +
  Finisher.initializers_for(self)
end
```

三段各管什么（真实的 initializer 名字，按文件顺序）：

| 阶段 | 关键 initializer | 对应本篇哪层 |
| --- | --- | --- |
| Bootstrap | `:load_environment_hook` → `:load_active_support` → `:set_eager_load` → `:initialize_logger` → `:initialize_cache` → `:setup_once_autoloader` → `:bootstrap_hook` | **L4**（ActiveSupport 先加载）、**L3**（autoloader 就位） |
| railties / engine | 各 gem 的 `initializer`、`config/initializers/*` | L5（AR 连接、Active Storage…） |
| Finisher | `:setup_main_autoloader` → `:build_middleware_stack` → `:eager_load!` → `:finisher_hook` → `:set_routes_reloader_hook` | **L3**（主 autoloader）、**L2**（中间件栈）、生产环境全量加载 |

也就是说：**ActiveSupport 最早、Zeitwerk 贯穿、Rack 在 Finisher 里组装、ActiveRecord 在 engine 阶段
接上**。知道这个顺序，"为什么 initializer 里能用 `ActiveSupport` 但不能用某个 model"就有答案了。

## 一次请求的旅程（每一层各站一班岗）

```text
Puma 收到 HTTP
  → Rack env（L2）
  → 中间件栈（Logger / ShowExceptions / Session / Flash …，都是 L2 的对象）
  → 路由（Journey）按 path+verb 找到 controller#action
  → controller 实例化（这里的常量解析靠 L3）
  → params = ActionDispatch::Request 解析（L4 的 HashWithIndifferentAccess 在这里出现）
  → model 调用（L5 把方法翻成 SQL）
  → view 渲染（ERB → ActionView，`link_to` 等 helper 是 L4/L5 风格的方法）
  → 返回 [status, headers, body]（还是 L2 的契约）
```

## 十个"Ruby 会、Rails 蒙"的点

| # | 现象 | 底层原因 |
| --- | --- | --- |
| 1 | 从不 `require`，常量却处处可用 | Zeitwerk（L3） |
| 2 | 类体里的 `self` 是类，方法里的 `self` 是实例 | Ruby 语义，Rails 的 DSL 全靠它 |
| 3 | `has_many` 看起来像关键字 | 它就是 `ClassMethods` 里的一个方法（L1） |
| 4 | `User.find_by_name` 也能用 | `method_missing` + `define_method` |
| 5 | `1.hour.ago` 能用 | ActiveSupport core_ext（L4） |
| 6 | `params[:x]` 与 `params["x"]` 一样 | `HashWithIndifferentAccess` |
| 7 | 改了 model 文件不重启也生效 | 开发环境常量卸载/重载 |
| 8 | `lib/` 里的类找不到 | `lib` 默认不在 autoload paths |
| 9 | 多线程下连接会"串" | 连接池按线程租借（不是 Ruby 线程安全问题） |
| 9+1 | 异常页里的 `rescue_from` 没生效 | 它只捕获 controller 内的异常，Rack 中间件在更外层 |

## 三周过渡路径（每周有产物与验收）

| 周 | 目标 | 产物 | 验收 |
| --- | --- | --- | --- |
| 1 | 把 Rack 吃透 | 一个 50 行的 Rack 应用：路由 + 一个自己写的中间件（计时/日志） | 用 `Rack::MockRequest` 测 3 条路径；能解释 `env` 里每个键 |
| 2 | 把 Zeitwerk 与 ActiveSupport 吃透 | 一个只有 `lib/` + Zeitwerk 的小项目；一个 `Concern` 抽出的共享行为 | 故意写错文件名，看到 `Zeitwerk::NameError`；能说出 `Concern` 与手写 `included` 的差别 |
| 3 | 把 ActiveRecord 吃透 | 不用 Rails，只用 `active_record` + sqlite 做 CRUD + 一个 `has_many` | 打开 SQL 日志，能预测每条链式调用会生成什么 SQL |

三周之后再读 `github.com/rails/rails` 的 `railties`，你会发现启动链路只是"把上面五层按顺序接起来"。

## 自测

1. 为什么 Rails 应用里几乎看不到 `require`？`lib/` 为什么又是例外？
2. `config.ru` 的 `run Rails.application` 里，`Rails.application` 必须实现哪个方法？它的返回值形状是什么？
3. `User.where(name: "sky")` 会立刻发 SQL 吗？什么时候才发？
4. `rescue_from` 捕获不到中间件抛出的异常，为什么？该用哪一层处理？

## 相关

- [Autoloading 与常量重载](/posts/autoloading-and-reloading-constants/) — L3 的细节
- [一条 SQL 的完整往返](/posts/activerecord-sql-round-trip/) — L5 的源码级展开
- [Rails MVC 与控制器重构](/posts/refactor-rails-mvc/) — 控制器该薄到什么程度
- [UC Berkeley CS169 课程笔记](/posts/cs169-software-engineering-notes/) — 这套分层背后的工程约束
