# 05 · Rails 进阶：DRY、关联与第三方登录

**一句话：** 这一章把「同一段约束写在十处」和「表之间的外键要手写 join」这两类重复收回到一处，并顺手把登录外包给 OAuth 提供方。

> 教材：[第 5 章 SaaS Framework: Advanced Programming Abstractions for SaaS](https://cs169.org/fa26/assets/textbook/05-saas-framework-advanced-abstractions.pdf)（ESaaS 2nd ed.）
> 课程模块：[Module 5](https://cs169.org/fa26/modules/05/)
> 专栏：[UC Berkeley CS169](/learning/cs169/)

## TL;DR

- partial、validation、before-filter 是同一个思路的三种形态：把横切关注点（crosscutting concern）集中到一处，由框架在恰当时机自动调用，也就是 Rails 版的面向切面编程（AOP）。
- 验证只在 `valid?` 或写库前触发，不在 `new` 时触发——对象在装配过程中必然暂时非法，过早校验只会让你没法拼装它。
- 验证失败只是往 `errors` 里塞消息，不抛异常；「没人检查返回值」是 Rails 里最常见的静默丢数据方式，该用 `save!` 的地方就用。
- 关联的价值不在 SQL，而在命名：写 `review.movie` 而不是 `review.movie_id = ...`，外键名可以随迁移而变，关联名不会。
- 嵌套路由把「评论属于某部电影」写进 URI：`/movies/:movie_id/reviews/:id`；塞进 session 也能跑，但那就不再 RESTful，也做不成 API。

## 1. 三种重复，三种机制

DRY 在 Rails 里不是口号，而是三个具体部件：视图里同一段 HTML 反复出现，抽成 **partial**；模型里同一组约束散落多处，收成 **validation**；控制器每个动作开头都要问「登录了吗、有权吗」，收成 **before-filter**。

三者共享一个结构——你声明「在什么点做什么」，框架在运行时把它插进去。教材把它归为 AOP 的受限实现：Rails 不给你任意 pointcut，只预先开好「模型校验」和「控制器过滤器」两个口子。这个限制是刻意的，AOP 最大的抱怨是控制流不再能线性阅读：你看到一个动作，却没看到它先被谁拦下。第四个同类是模型的 lifecycle callback（`before_save`、`after_create`），它把「每次写库前都要做的那件事」也收到一处。

## 2. Partial：命名即参数

```erb
<!-- app/views/movies/index.html.erb -->
<%= render partial: 'movie', collection: @movies %>

<!-- app/views/movies/_movie.html.erb -->
<div class="col-8"><%= link_to movie.title, movie_path(movie) %></div>
<div class="col-2"><%= movie.rating %> · <%= movie.release_date.strftime('%F') %></div>
```

文件名带下划线 `_movie.html.erb`，引用时不带；`collection:` 对集合里每一项渲染一次，并且**用去掉下划线的文件名当局部变量名**，所以在 partial 里写 `movie` 而不是 `@movie`。partial 也能看见包含它的视图的实例变量，但跨视图复用的 partial 不该依赖它们——不同动作设的变量不同，依赖了就会在别处炸。它还是后文 AJAX 的基本单位：服务端返回一段 partial HTML，前端直接替换 DOM。

## 3. Validation：声明约束，而不是到处写 if

```ruby
class Movie < ActiveRecord::Base
  def self.all_ratings = %w[G PG PG-13 R NC-17]

  validates :title, presence: true
  validates :release_date, presence: true
  validate  :released_1930_or_later           # 自定义校验必须传符号
  validates :rating, inclusion: { in: Movie.all_ratings },
                     unless: :grandfathered?

  def released_1930_or_later
    return unless release_date
    errors.add(:release_date, 'must be 1930 or later') if release_date < Date.parse('1 Jan 1930')
  end

  def grandfathered? = release_date && release_date < Date.parse('1 Nov 1968')
end
```

三个容易忽略的点。第一，`validate :released_1930_or_later` 的参数必须是符号或字符串，写成裸方法名 Ruby 会**当场求值**再把结果传进去。第二，`presence: true` 必须排在自定义校验之前生效——`release_date` 为 `nil` 时去比较大小会直接崩。第三，校验结果只写进 `errors`，`valid?` 返回 false 就结束，不中断任何东西；`create`/`update` 返回 falsy 正是它，而 `create!`/`save!` 会抛 `ActiveRecord::RecordInvalid`。

`before_save` 这类生命周期回调与验证同源：所有写库操作最终都经过 `save`，所以一个 `before_save` 能拦住每一次修改，最适合做规范化——把 `STAR wars` 洗成 `Star Wars`。注意 `save` 与 `update` 在验证失败时都是返回 false 而非报错，典型的调用方写法是「成功就 redirect，失败就 render」，两边都不判断返回值的话，用户会以为保存成功了。

## 4. Filter：每个动作前的关卡

```ruby
class ApplicationController < ActionController::Base
  before_action :set_current_user

  protected   # 防止它被当成路由可达的动作

  def set_current_user
    @current_user ||= Moviegoer.find_by(id: session[:user_id])
    redirect_to login_path and return unless @current_user
  end
end
```

`and return` 不能省：`redirect_to` 只是「安排一个响应」，它不终止当前方法，不写 `return` 后面的代码照样执行。过滤器按声明顺序跑，可用 `:only`/`:except` 限定动作，还有 `after_action` 与 `around_action`（计时、审计）。子控制器用 `skip_before_action` 主动豁免——登录页本身当然不能要求已登录。

> 版本提示：教材写作 `before_filter` / `skip_before_filter`（Rails 4 时代）。Rails 5 起统一改名为 `before_action` / `skip_before_action`，语义不变；照抄旧代码会直接报 `NoMethodError`。

## 5. 单点登录：把密码这件事推给别人

SSO 的核心是「让 B 相信 A 已经验明你的身份，而密码从未离开 A」。流程涉及三方：你的应用（依赖方）把你重定向到提供方的登录页，你在那边授权，提供方再带一个 access token 回跳你的回调地址。token 是密码学产物，能证明登录确实发生过，还可能编码了你授予的权限范围。

要点是**认证不等于授权**：用 Twitter 登录成功，不代表你的应用获得了「替他发推」的权利，那要单独申请、由用户当场同意。OmniAuth 把整个流程压成三步：路由暴露 `auth/:provider/callback`，控制器读 `request.env['omniauth.auth']`，初始化器里放 API key 与 secret。自己的库里存 `provider` + `uid` 标识「Twitter 上的这个 Alice」——同一个人用 Facebook 登录会被当成另一个用户，所以支持多提供方的站点通常提供「关联账号」入口。一条安全线：`uid`、`provider` 绝不能出现在 `params.permit` 里，否则用户塞个隐藏字段就能冒充别人登录。至于「当前是谁」，别让控制器各自去读 `session`，而是在 `ApplicationController` 里一次性换成 `@current_user`——这样控制器和视图只依赖一个变量，将来把 session 换成 JWT 也不用改业务代码。

## 6. 关联：外键在最「多」的那一侧

```ruby
class CreateReviews < ActiveRecord::Migration
  def change
    create_table :reviews do |t|
      t.integer    :potatoes
      t.references :moviegoer   # 生成 moviegoer_id 列与索引
      t.references :movie
    end
  end
end
class Review < ActiveRecord::Base
  belongs_to :movie
  belongs_to :moviegoer
  validates :movie_id, presence: true
  validates_associated :movie     # 被引用的电影本身也必须合法
end
```

外键只加在 `reviews` 上，因为「一部电影有很多评论」只能由评论那侧的 `movie_id` 表达；反过来在 movies 表里存一串 id 就违反第一范式了。要取「Star Wars 的所有评论」，SQL 就是 `movies JOIN reviews ON movies.id = reviews.movie_id WHERE movies.id = 41`，关联方法做的事跟这条查询完全一样，只是把表名、列名、连接条件都替你写好了。

`has_many` 不是声明，是一次普通方法调用——它在运行时给 `Movie` 装上一批实例方法，名字由约定推出：

| 写法 | 作用 |
|---|---|
| `m.reviews` | 该电影的所有评论，可 `each`/`map`/`sort` |
| `m.reviews << r` | 把 r 的 `movie_id` 设成 `m.id` 并立即写库 |
| `m.reviews.build(potatoes: 5)` | 造未保存的评论，`movie_id` 已预填 |
| `m.reviews.create(potatoes: 5)` | 同上但立刻保存 |
| `r.movie` | 反向取所属电影，单个对象（belongs_to 至多一个） |

## 7. Through 关联与嵌套路由

评论同时连着电影和观众，于是电影与观众之间存在间接的多对多：

```ruby
class Moviegoer < ActiveRecord::Base
  has_many :reviews
  has_many :movies, through: :reviews
end
```

`alice.movies` 在 SQL 层是 movies、reviews、moviegoers 三表 join；数据库不会真物化那个笛卡尔积，Rails 会构造并优化 join。但 `alice.movies << some_movie` 是陷阱：中间的 Review 被自动创建、属性全 `nil`，一旦 Review 上有校验，整条操作就失败。至于创建评论时电影 id 从哪来——用 session 记住「当前正在看的电影」能跑，但那把关键信息藏进了服务端状态。REST 的做法是嵌套路由，让归属关系出现在 URI 里：

```ruby
resources :movies do
  resources :reviews
end

class ReviewsController < ApplicationController
  before_action :has_moviegoer_and_movie, only: [:new, :create]

  def create
    @current_user.reviews << @movie.reviews.build(review_params)
    redirect_to movie_path(@movie)
  end
  protected

  def review_params
    params.require(:review).permit(:potatoes, :review_text)
  end

  def has_moviegoer_and_movie
    redirect_to login_path and return unless @current_user
    @movie = Movie.find_by(id: params[:movie_id])
    redirect_to movies_path, alert: 'Review must be for an existing movie.' unless @movie
  end
end
```

URI 变成 `/movies/:movie_id/reviews/:id`，`params[:movie_id]` 是电影、`params[:id]` 是评论，两层 id 各就各位。过滤器在 `new`/`create` 之前把两个「所有者」都验一遍，动作本身就能假定它们成立。编辑与更新不必再传 `movie_id`——库里已经存了。

> 版本提示：教材的 `create` 直接把 `params[:review]` 喂给 `build`（Rails 3 时代）。Rails 4 起必须走 strong parameters，否则抛 `ActiveModel::ForbiddenAttributesError`；上面的 `review_params` 就是最小改法。

## 常见坑

| 现象 | 原因 | 正确做法 |
|------|------|----------|
| 保存「成功」但数据没变 | 没看 `save` 的返回值，或根本没看 | 关键路径用 `save!`，或显式检查 `valid?` |
| 过滤器重定向后仍继续执行 | `redirect_to` 不终止方法 | `redirect_to ... and return` |
| 校验里报 `NoMethodError` | 自定义校验拿 `nil` 做了比较 | 先 `presence: true`，校验内部再判空 |
| `alice.movies << m` 报校验错误 | 自动造了属性全 nil 的中间 Review | 显式 `Review.create(movie: m, moviegoer: alice, potatoes: 5)` |
| 用户能改自己的 `uid` | `uid` 被写进了 `permit` 列表 | 敏感字段永不进 strong parameters |

## 自测

1. 为什么 `validates :rating` 要加 `unless: :grandfathered?`？
   <details><summary>答案</summary>

   美国电影分级制度 1968 年 11 月才生效，更早的片子本就没有合法 rating 可选。这说明校验可以是条件式的：约束本身也依赖业务规则，所以 Rails 允许 `:if`/`:unless` 接收方法名或 lambda。

   </details>

2. 三个环境各有独立数据库，为什么这让「手改表结构」不可接受？
   <details><summary>答案</summary>

   手改只动了当下那一个库，test 与 production 的 schema 会静默漂移，测试通过、上线报 `no such column`。迁移是可重复执行、可回滚、进版本库的脚本，能在三个环境跑出同一结果。

   </details>

3. 嵌套路由相比把 movie_id 放进 session，好在哪？
   <details><summary>答案</summary>

   它让每个请求自包含：URI 里就有「哪部电影」，服务端不必记住上一次浏览状态。这样的请求可被缓存、被直接分享、被另一个服务调用，才符合 REST 与 SOA 的要求。

   </details>

4. `has_many :reviews` 是声明还是方法调用？这个区别为什么重要？
   <details><summary>答案</summary>

   它是普通方法调用，运行时通过元编程往类上添加 `reviews`、`reviews=`、`reviews<<` 等实例方法。重要之处是：关联的能力来自语言本身（元编程加约定），不是特殊语法，因此可以按条件动态建立。

   </details>

## 延伸

- 教材 §5.1 partial / validation / filter、§5.2 OAuth 与 OmniAuth、§5.4 关联与外键、§5.5 through、§5.6 嵌套路由、§5.8 其他类型的代码
- [Rails Guides: Active Record Associations](https://guides.rubyonrails.org/association_basics.html)、[Active Record Validations](https://guides.rubyonrails.org/active_record_validations.html)
- 站内 [Ruby 源码研究](/learning/ruby/)：第 01、02 篇讲类构建与方法查找，`has_many` 往类上装方法靠的就是这套机制
