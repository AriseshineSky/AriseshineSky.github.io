# 01 · 事件量 ≠ 影响面：一条 partial 的隐式变量，三天吃掉一半事件

## 现象

商品列表页（PLP）开始 500。Sentry 上是一个很朴素的错误：

```
ActionView::Template::Error: undefined local variable or method 'sort_options'
... Did you mean?  sort_link
```

栈顶在控制器，第二帧是某个渲染分支的视图，第三帧落在**一个被多处共享的 PLP 工具栏 partial**：

```
at app/controllers/...  (show / by_country)
at app/views/.../<entry>.html.erb:46
at app/views/.../_plp_toolbar.html.erb:7      ← 就是这一行
```

## 数据

| | issue 数 | 事件数 | 窗口 |
| --- | --- | --- | --- |
| 同一根因（两个入口） | 2 | **209,397** | 10-28 → 10-30 |
| 同期未解决总量 | 478 | 345,242 | 90 天 |

也就是说：**一个 partial 里的一个变量名，三天里产生了全部未解决事件的 61%**，
平均每天 7 万次，而它只活了三天。

## 根因

那个 partial 被多个 PLP 入口共享，但它依赖的是**隐式局部变量**（`sort_options`）。
出问题的两个入口（店铺页 `show`、按国家筛选 `by_country`）在渲染前没有把它塞进视图上下文，
于是在 `_plp_toolbar.html.erb:7` 处 `NameError`。
**共享单元不知道自己需要什么，调用方也不知道自己该给什么**——这就是隐式契约。

三点让它变成了事故，而不是一条小错误：

1. **位置在高流量路径**：PLP 是爬虫和访客最爱打的页面，一次部署就能让每个请求都 500；
2. **共享单元依赖隐式契约**：partial 不知道自己需要什么，调用方也不知道自己该给什么，
   编译器/测试都发现不了——只有线上流量能发现；
3. **没有上报侧的成本控制**：每个 500 都完整上报一次，于是错误监控本身变成了流量放大器。

顺带一个信号：错误消息里的 `Did you mean? sort_link` 说明同一族 helper 里
存在 `sort_link` / `sort_options` 两个相似名字，命名不一致正是「隐式契约」的温床。

## 改法

**① partial 的输入显式化，并给安全缺省值。**

```erb
<%# _plp_toolbar.html.erb %>
<% options = local_assigns.fetch(:sort_options, []) %>
<% if options.any? %>
  <%= render "sort_links", options: options %>
<% end %>
```

`local_assigns.fetch(:x, default)` 让「没传」变成合法状态，而不是 500。
代价是可能静默少渲染一个控件——所以还要第 ②。

**② 把「这个 partial 需要什么」变成一个对象。**

```ruby
PlpToolbar.new(sort_options: ..., filters: ...)   # 一处构造，多处复用
```

partial 只读 `toolbar.sort_options`。缺字段会在构造函数或测试里炸，不会在渲染时炸。

**③ 每个渲染入口一条 request spec，断言 200。**

```ruby
%w[/products /vendors/x /collections/y ...].each do |path|
  it("renders #{path}") { get path; expect(response).to have_http_status(:ok) }
end
```

这类「多入口共享一个视图」的 bug，用一条参数化的 200 断言就能在 CI 拦下来——
比任何视图层的单元测试都便宜。

**④ 上报侧限流。** 同一个 issue 在 N 秒内已经报了 M 次就别再报，
或者对 5xx 页面做采样（Sentry 的 `sample_rate` / `traces_sampler` 之外的
`before_send` 也可以自己做令牌桶）。

## 检查项

- [ ] 共享 partial 是否全部用显式 `locals:`，且对可选输入用 `local_assigns.fetch`
- [ ] 「同一 partial 的 N 个入口」是否都有 200 断言
- [ ] 高流量页面（首页、PLP、PDP、购物车、结账）是否有上报限流或采样
- [ ] 视图相关的 helper 命名是否做过一致性清理（`sort_link` vs `sort_options` 这类）

## 一句话

**错误监控里的第一名，往往不是最严重的 bug，而是挂在高流量路径上的最蠢的 bug。**
看事件量之前先问一句：这条路径一天有多少请求？
