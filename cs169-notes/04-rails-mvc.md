# 04 · Rails 与 MVC

**一句话：** MVC 把「数据怎么存」「用户看到什么」「点一下之后发生什么」切成三块，Rails 再用约定优于配置把三者之间本来要手写的粘合代码全省掉。

> 教材：[第 4 章 SaaS Framework: Rails as a Model–View–Controller Framework](https://cs169.org/fa26/assets/textbook/04-saas-framework-rails-mvc.pdf)（ESaaS 2nd ed.）
> 课程模块：[Module 4](https://cs169.org/fa26/modules/04/)
> 专栏：[UC Berkeley CS169](/learning/cs169/)

## TL;DR

- Rails 应用的本质是一组 RESTful 资源，每个资源自带 model、controller 和一组 view，`resources :movies` 一行就给出七个动作的全部路由。
- 模型层靠 Active Record 落地：类名转下划线复数得到表名，列名与列类型在运行时被反射成属性，所以 `class Movie < ActiveRecord::Base; end` 就已经能增删改查。
- 控制器动作不返回值，它设置实例变量然后渲染同名模板；Rails 把控制器的实例变量「复制」进一个新造的 `ActionView::Base` 实例，这是刻意的 OOP 违规。
- REST 动作是七个而不是五个，因为浏览器需要先「显示一张表单」再「提交表单」，这两个中间态被命名为 `new` 和 `edit`。
- 坑：路由有匹配的模板却没有对应的控制器方法时 Rails 不报错，而是渲染模板并把所有实例变量当 `nil`——这种不一致最难查。

## 1. 三个角色，和一个被动视图

Model 管数据：怎么存、怎么算、怎么改；View 管展示与交互入口；Controller 管中介——用户点了一下，它去找 model 拿数据，决定下一个给用户看哪个 view，并把 view 需要的东西准备好。判断「哪块代码离用户最远」有个简单标尺：model 只会被 controller 调用，用户永远碰不到它，所以 model 最远。

Rails 的 view 严格说是模板视图（template view）：静态标记里插变量替换，交给一个通用引擎渲染。所以 Rails 其实是 MVC 的一个特例——MVP 把 UI 逻辑收进 presenter，MVVM 让 model 与 view 双向绑定（Angular、Vue 走的这条），而 MVC 假设视图是被动的、每一次交互都必须落到服务端某个控制器动作上。这个假设成立时 MVC 极省事；一旦页面里有一半交互由前端 JavaScript 自理，模型就该换成 MVP。

## 2. 约定优于配置：类名就是表名

Active Record 的设计要点是「模型自己知道怎么存自己」。你不需要写数据库连接、不需要写字段映射，只要遵守命名：

- `app/models/movie.rb` 里定义 `class Movie`，文件名是类名的 lower_snake_case 形式；
- 表名是类名转下划线后**复数化**，`AccountCode` 存进 `account_codes`；
- 属性名和类型来自表的列，`new` / `create` 这类类方法接受以列名为键的 hash；
- 每行有主键 `id`，删除后也不复用，所以「表名 + id」唯一确定一个实例，RESTful 路由就用它来引用对象。

`Create` 和 `Read` 是类方法（作用于整个集合），`Update` 和 `Delete` 是实例方法（作用于某一行）——这个区分不是学究气，它决定了你写 `Movie.find(id)` 还是 `movie.destroy`。

```ruby
# app/models/movie.rb
class Movie < ActiveRecord::Base
end

# db/migrate/20260101000000_create_movies.rb
class CreateMovies < ActiveRecord::Migration[7.1]
  def change
    create_table :movies do |t|
      t.string   :title
      t.string   :rating
      t.text     :description
      t.datetime :release_date
      t.timestamps          # 自动维护 created_at / updated_at
    end
  end
end
```

这个空类之所以能用，是因为 Rails 借 Ruby 的内省（introspection）与元编程在运行时读 schema、现场给你装上 getter/setter 和 CRUD 方法。代价是「魔法」：出事时你看不到任何一行显式代码。模型之间也还会有关系——一部电影有多条评论、一条评论属于某位观众——这靠外键与 `has_many`/`belongs_to` 表达，留到第 5 章。

## 3. 迁移，而不是手改数据库

`change` 方法只是描述「要改什么」，真正的执行交给 `bin/rails db:migrate`（教材用 `rake db:migrate`，Rails 5 起推荐 `bin/rails`）。为什么不能直接开 SQLite 命令行 `create table`？因为 Rails 有三个环境——development、production、test，各有独立的库，而 schema 必须三者一致。写一份迁移在三个库上各跑一次，比手敲三次 SQL 可靠得多；迁移文件还进版本库，谁什么时候改了什么一清二楚，也能按顺序回滚。Rails 自己记录哪些迁移已应用到哪个环境，所以重复跑 `db:migrate` 是无害的。

## 4. 路由：为什么是七条

| Helper | URI | 动词 → 动作 |
|---|---|---|
| `movies_path` | `/movies` | GET → `index` |
| `movies_path` | `/movies` | POST → `create` |
| `new_movie_path` | `/movies/new` | GET → `new` |
| `edit_movie_path(m)` | `/movies/1/edit` | GET → `edit` |
| `movie_path(m)` | `/movies/1` | GET → `show` |
| `movie_path(m)` | `/movies/1` | PUT → `update` |
| `movie_path(m)` | `/movies/1` | DELETE → `destroy` |

两个常见疑问。第一，浏览器只会发 GET 和 POST，PUT/DELETE 从哪来？`form_tag` 指定 `:method => :put` 时会插入隐藏字段，Rails 在派发前据此改写请求方法并抹掉该字段，于是「同一套路由同时服务于人和 SOA 里的另一个服务」这件事成立。第二，路由 helper 为什么要带参数？`movie_path(@movie)` 指向某部已存在的电影，`new_movie_path` 指向尚不存在的电影——前者需要 id 定位，后者没有可定位的对象。

helper 真正解决的是解耦：它把「做什么」和「URI 长什么样」分开。哪天你把资源名从 movie 改成 film，视图里所有 `movie_path` 一行都不用改。

## 5. 控制器动作与视图怎么接上

每个动作基本是四步：收参数（URI 里的 id、表单里的字段）、调 Active Record、给要展示的东西设实例变量、渲染。动作没有返回值，默认渲染 `app/views/movies/show.html.erb`——文件名就是动作名。

```ruby
class MoviesController < ApplicationController
  def index
    @movies = Movie.all
  end

  def show
    @movie = Movie.find(params[:id])   # params 由路由子系统准备好
  end
end
```

```erb
<h1><%= @movie.title %></h1>
<ul id="details">
  <li>Rating: <%= @movie.rating %></li>
  <li>Released on: <%= @movie.release_date.strftime('%F') %></li>
</ul>
<%= link_to 'Edit this movie', edit_movie_path(@movie), :class => 'btn' %>
```

`<%= %>` 输出（输出前会被 sanitize，挡 XSS），`<%- %>` 只求值不输出，用来跑循环。注意这个模板根本不是合法 HTML：没有 doctype、没有 `<html>` 和 `<body>`——那些在 `app/views/layouts/application.html.erb` 里，视图内容通过 `yield` 插进去。

至于 `@movie` 为什么能在视图里看见：Rails 为渲染新建一个 `ActionView::Base` 实例，再用元编程把控制器的实例变量复制过去。两个类毫无继承关系，纯属为了让写代码的人少传参数。

## 6. 表单：让字段名自己变成 hash

```erb
<%= form_tag movies_path, :method => :post, :class => 'form' do %>
  <%= label :movie, :title, 'Title' %>
  <%= text_field :movie, :title, :class => 'form-control' %>
  <%= select :movie, :rating, ['G', 'PG', 'PG-13', 'R', 'NC-17'] %>
  <%= date_select :movie, :release_date %>
  <%= submit_tag 'Save Changes' %>
<% end %>
```

关键在于 helper 生成的 `name` 属性是 `movie[title]`、`movie[rating]`，于是提交后 `params[:movie]` 本身就是一整个 hash，可以直接喂给 `Movie.create`。表单 helper 不是语法糖，而是约定：它替你把「视图里的输入框」和「控制器里的赋值」对上了。

但整包赋值（mass assignment）也意味着攻击者可以顺手塞进你不希望用户改的字段。所以 Rails 强制声明：

```ruby
private
def movie_params
  params.require(:movie).permit(:title, :rating, :release_date)
end
```

`require` 说「这个 key 必须在」，`permit` 说「只有这些字段允许赋值」，其余静默丢弃。这是最小权限原则在框架层面的落地。

## 7. redirect 与 flash

创建成功后没有 `create.html.erb` 可看，DRY 的做法是 `redirect_to movies_path` 让浏览器重新发一个请求去列表页。但 HTTP 无状态，新请求里原来的变量全没了，你没法在列表页说「刚加的是《Hamilton》」。`flash` 就是为此存在：写进去的内容只活到下一次请求，之后消失；惯例用 `flash[:notice]` 报成功、`flash[:alert]` 报失败。把它渲染在 layout 里，重定向到哪都能显示。`session` 是同一机制的持久版。

失败分支则相反，必须 `render 'new'` 而不是 redirect：只有 render 才保得住 `@movie` 里用户刚填的值，让表单带着内容重新显示。

## 8. 调试：从错误信息到断点

教材把调试拆成递进的四级，缩写恰好是 TIDE。**Trace**：认真读完整 backtrace，找到自己代码里最后出现的那一行；`undefined method 'title' for nil:NilClass` 的典型来源是控制器里 `Movie.where(...)` 查不到就继续往下走。**Instrument**：`<%= debug(@movie) %>`、`raise params.inspect`（把值当异常消息渲染成页面）、`Rails.logger.debug`。**Debug**：在怀疑处插 `byebug`，用 `n` 单步、`s` 进方法、`ps expr` 求值、`up`/`down` 上下栈帧、`where` 看当前栈位置。**Explore**：先花十五分钟搜旧帖，再考虑发问，问题里必须写清「期望什么、实际什么、怎么复现」。

生产环境只有 logger 可用——另外两种会打断真实用户。这也是为什么日志里要留下「收到什么请求、走了哪个动作、成败还是重定向、发了哪些 SQL」。

## 常见坑

| 现象 | 原因 | 正确做法 |
|------|------|----------|
| 页面能打开但变量全是 `nil` | 有路由、有模板、没有控制器动作，Rails 把它当空方法 | action 和模板要么一起加，要么都不加 |
| 别人拉下代码报 `no such column` | 直接改了数据库，没写迁移 | 一切 schema 变更走 migration + `db:migrate` |
| 视图里出现 `Movie.all` | 逻辑漏进视图，破坏 MVC 也影响缓存 | 控制器设 `@movies`，视图只负责显示 |
| `session` 越来越胖 | cookie 默认 4 KiB 上限；也说明动作不够 RESTful | 只存 id，对象留在表里 |
| 提交表单报 `ForbiddenAttributesError` | 没声明 strong parameters | `params.require(...).permit(...)` |
| 「我这个 gem 不工作」发上去没人理 | 问题里没有环境、复现步骤、期望与实际 | 按 Trace/Instrument 的结果组织提问 |

## 自测

1. 为什么 `movie_path(@movie)` 需要参数，而 `movies_path` 不需要？
   <details><summary>答案</summary>

   `movie_path` 指向某部已存在的电影，必须靠 id 才能定位；`movies_path` 指向整个集合（列表页），没有「哪一个」的问题。`new_movie_path` 也不要参数，但原因不同：它操作的是尚不存在的对象。

   </details>

2. 浏览器只实现 GET 和 POST，`PUT /movies/1` 这样的路由怎么工作？
   <details><summary>答案</summary>

   `form_tag` 指定 `:method => :put` 时会插入隐藏字段，Rails 在派发前据此改写请求方法并移除该字段，控制器看到的就是 PUT。因此同一套路由既服务浏览器，也服务程序化的 API 调用。

   </details>

3. 创建失败时为什么是 `render 'new'` 而不是 `redirect_to new_movie_path`？
   <details><summary>答案</summary>

   redirect 会开一个全新请求，`@movie` 连同用户填的值全部丢失，表单回到空白。render 复用当前请求的实例变量，表单能带着原内容重新显示；错误信息通过 `@movie.errors.full_messages` 拼进 `flash[:alert]`。

   </details>

4. 为什么说「模型是离用户最远的代码」？
   <details><summary>答案</summary>

   用户只和视图打交道，控制器处理用户的请求，而模型代码只在控制器需要时被调用，用户无法直接触达。这也是模型层最适合承载业务规则的原因：它不依赖任何展示细节。

   </details>

## 延伸

- 教材 §4.2 迁移与 schema、§4.4 路由与 helper、§4.6 表单与 flash、§4.8 调试
- [Rails Guides: Routing from the Outside In](https://guides.rubyonrails.org/routing.html)、[Form Helpers](https://guides.rubyonrails.org/form_helpers.html)
- 站内 [Ruby 源码研究](/learning/ruby/)：第 02 篇讲方法查找与 metaclass，正好对上本章「运行时给你加方法」的机制
