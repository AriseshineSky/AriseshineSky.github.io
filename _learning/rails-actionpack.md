---
title: Action Pack 请求生命周期研究
icon: fas fa-exchange-alt
blurb: 一个 HTTP 请求从 rack 入口到 controller 返回值：中间件栈、Journey 路由、Metal/Base 的 dispatch、Strong Parameters、rendering 与 executor，按 8.1.3 的源码顺序走一遍。
order: 10
group: rails
---

Action Pack 这个名字盖了三个东西：`ActionDispatch` 是 rack 层（`Request`/`Response`、中间件栈、Journey 路由、Executor），`ActionController` 是 MVC 层（`Metal`/`Base`、dispatch、参数、render、callbacks），`ActionView` 是模板层（`lookup_context`、`Renderer`、`ActionView::Base`）。本专栏只讲前两层，View 单独一篇；分层的地方只有一个方法——`render_to_body`，`ActionController::Base` 在 include `ActionView::Layouts` 的那一刻把 `ActionView::Rendering` 借了进来，交接面非常窄，值得单开一篇讲。

读 Action Pack 只需要沿一条线走：`call(env)` → 中间件 → 路由匹配 → dispatcher → controller#action → response body。整条线上只有两处"跳出普通 Ruby 方法调用"的地方：一是中间件栈的链式 `call`（每一层都能短路、能改 env、能包 body），二是 Journey 的匹配循环（一个 path 对多条 route 求候选，还没到 controller 就先决定 404）。其余全是普通的 `super` 链，适合按行号从上往下读。

8.1.3 有四处和旧文章不一致，读的时候要当心：路由在 local 环境是懒加载的（`Engine::LazyRouteSet`，由 `initializer :make_routes_lazy` 换掉 `route_set_class`），"路由已加载"不是 boot 的产物，而是 `routes.call` 的前置动作；Journey 的 `Recognizer` 已经不存在，匹配换成 GTG（generalized transition graph）上的状态集模拟，`nfa/` 目录只剩 `dot.rb`；`ActionDispatch::Flash` 中间件退化成 no-op（类里只剩 `def self.new(app) app; end`），flash 真正提交在 `Metal#dispatch` 的 `request.commit_flash`；参数被缓存进 env 的 `action_dispatch.request.parameters`，而 `path_parameters=` 会主动删掉这个 key，所以路由参数永远最后覆盖。

所以下文的行号不是"参考"，是断言：每个 `path:line` 都对着 8.1.3 的安装目录逐条核对过。读的时候建议在旁边开一个 `bin/rails runner`，把怀疑的那一层用 `Rack::MockRequest.env_for` 单独 `call` 一遍——Action Pack 的每一层都可以脱离整个应用单独调用，这是它比 ActiveRecord 好调试的地方。

对照版本：**Rails 8.1.3**，gem 路径 `~/.rbenv/versions/3.3.8/lib/ruby/gems/3.3.0/gems`。下文 `path:line` 的第一段是 gem 名（`actionpack` / `actionview` / `railties`），行号以 8.1.3 为准；`route_set.rb` 与 `default_middleware_stack.rb` 这类热点文件在小版本之间漂移很快，换版本必须重查。

## 分章

1. **`config.ru` 到 `Rails.application.call`** — 生成的 `config.ru` 只有一句 `run Rails.application`，而 `call` 不在 `application.rb` 里，它是 `Rails::Engine#call`：先 `build_request`（合并 `env_config`、包成 `ActionDispatch::Request`、把 `routes` 挂到 request 上），再把 `req.env` 交给 `app`——也就是 finisher 里 build 出来、终点为 `endpoint`（默认就是 `routes`）的中间件栈。8.1 里 local 环境的 routes 是 `Engine::LazyRouteSet`，它的 `call` 先 `reload_routes_unless_loaded` 再 `super`，而 `routes_reloader.execute_unless_loaded` 用 `FileUpdateChecker` 决定要不要 `reload!`；生产环境不换 `LazyRouteSet`，由 finisher 的 `reloader.execute_unless_loaded` 在 boot 时一次做完，所以"路由表在哪一刻进内存"开发和生产的答案不同。`env` 本身在整个栈里被原地修改，能指望的稳定入口只有 `REQUEST_METHOD`/`PATH_INFO`/`rack.input` 这几个 rack 原生 key，加上 Rails 逐层补的 `action_dispatch.request_id`、`action_dispatch.remote_ip`、`action_dispatch.request.parameters`、`action_dispatch.request.path_parameters`。（[已发布：config.ru 之后](/posts/actionpack-config-ru-engine-call/)）
   源码入口：`railties/lib/rails/engine.rb:532`、`railties/lib/rails/engine.rb:746`、`railties/lib/rails/application.rb:421`、`railties/lib/rails/engine/lazy_route_set.rb:58`

2. **默认中间件栈** — `build_stack` 是唯一把"Rails 应用"变成 Rack app 的地方：顺序 `use` 一串中间件，最后 `config.middleware.build(endpoint)` 把终点接到路由表，所以栈里每个位置都同时是"谁能看到异常/谁能写响应头/谁在 executor 里"的答案。下面这张表按 `default_middleware_stack.rb` 的行号排（省略了 SSL、Static、Rack::Cache 这类取决于配置的前置件）：

   | 行 | 中间件 | 在生命周期里的作用 |
   | --- | --- | --- |
   | 49 | `ActionDispatch::Executor` | `run!(reset: true)` 包住下游；响应 body 用 `Rack::BodyProxy` 包一层，body 关闭时才 `complete!` |
   | 51-53 | `ServerTiming` / `Rack::Runtime` / `MethodOverride` | 计时；`_method` 覆盖（`api_only` 不挂后者） |
   | 54 | `ActionDispatch::RequestId` | 读或生成 `X-Request-Id`，写 `action_dispatch.request_id` |
   | 55 | `ActionDispatch::RemoteIp` | 按可信代理链算真实 `remote_ip`，写回 request header |
   | 61 | `Rails::Rack::Logger` | 把 request id、`log_tags` 压进日志上下文 |
   | 62-63 | `ShowExceptions` / `DebugExceptions` | 前者接住所有异常并决定是否交给 `exceptions_app`；后者负责 404 与详细错误页 |
   | 74-84 | `Cookies` / session store / `Flash` | cookie jar、session 装载与返回时写回；`Flash` 在 8.1 已是 no-op，只占个位置 |
   | 89-91 | `Rack::Head` / `ConditionalGet` / `ETag` | HEAD 去 body；`If-None-Match` 命中变 304；给没有 ETag 的响应补一个（默认 `"no-cache"`） |

   `Executor` 之后的一切都在 executor 的 state 里跑，`ShowExceptions` 在 `DebugExceptions` 外侧，`Cookies`/session 在 `DebugExceptions` 内侧——所以异常页写不了 cookie，这条顺序比任何文档都可靠。（[已发布：一个请求穿过中间件栈](/posts/rails-request-through-middleware/)）
   源码入口：`railties/lib/rails/application/default_middleware_stack.rb:14`、`railties/lib/rails/application/default_middleware_stack.rb:49`、`railties/lib/rails/application/default_middleware_stack.rb:62`、`actionpack/lib/action_dispatch/middleware/flash.rb:312`

3. **路由表构建** — `RouteSet#draw` 只有三步：`clear!`（重载时清空 `named_routes`/`set`/formatter，但保留 `prepend` 的 block）、`eval_block`（`Mapper.new(self)` 后 `instance_exec` 执行 `config/routes.rb` 的 block）、`finalize!`（把 engine 用 `append` 追加的 block 补跑一遍，且只跑一次）。DSL 侧 `match`/`get`/`resources` 最终都落到 `Mapper#add_route`：拼 path、`Journey::Parser.parse` 成 AST、`Mapping.build` 成 `Journey::Route`，再交给 `RouteSet#add_route` 校验名字合法且不重复、登记进 `named_routes`、追加到 `Journey::Routes`。`named_routes` 是 `NamedRouteCollection`，每个名字生成 `xxx_path`/`xxx_url` 两个方法，`url_helpers` 再懒建一个 `Module.new` 把它们包成可 include 的 helper 模块——`ActionView::Rendering#build_view_context_class` 就是把这个模块 include 进 view context 的，所以模板里的 `posts_path` 和 controller 里的 `posts_path` 是同一份生成代码。（[已发布：routes.rb 是怎么被执行的](/posts/actionpack-routing-draw/)）
   源码入口：`actionpack/lib/action_dispatch/routing/route_set.rb:457`、`actionpack/lib/action_dispatch/routing/mapper.rb:2195`、`actionpack/lib/action_dispatch/routing/route_set.rb:643`、`actionpack/lib/action_dispatch/routing/route_set.rb:528`

4. **路由匹配** — `RouteSet#call` 先把 `PATH_INFO` 规范化，再交给 `Journey::Router#serve`；`serve` 本身没有匹配逻辑，只是"命中一条就 `req.path_parameters = ...`、`route.app.serve(req)`，返回里带 `X-Cascade: pass` 就继续下一条，全都不行就兜底 404"。`recognize` 做三件事：`filter_routes` 用 `simulator.memos(path)` 拿候选（返回的是 memo 下标数组，不是布尔）、用 verb 与 constraints 的 `route.matches?` 过滤、按 `precedence` 排序后逐条 `path.match(path_info)` 抽命名捕获。8.1 已经没有回溯式 `Recognizer`：`GTG::Builder#transition_table` 对 route AST 做 followpos 计算加子集构造，产出确定的 dstate 表，`GTG::Simulator#memos` 再按字节扫一遍、在每个接受态收集 memo；未锚定的 route（glob、`mount`）不进 GTG，走 `custom_routes` 的正则兜底，所以"路由优先级"实际由两部分决定——precedence 排序和 GTG 里 memo 的先后。（[已发布：Rails 8.1 的路由匹配：GTG 状态集](/posts/rails-routing-gtg/)）
   源码入口：`actionpack/lib/action_dispatch/journey/router.rb:43`、`actionpack/lib/action_dispatch/journey/router.rb:103`、`actionpack/lib/action_dispatch/journey/gtg/builder.rb:21`、`actionpack/lib/action_dispatch/journey/gtg/simulator.rb:31`

5. **从路由到 action** — `RouteSet::Dispatcher#serve` 只有四行：取 `req.path_parameters`、用 `req.controller_class` 把 `controller` 常量找出来（`path_parameters[:action]` 缺省补 `"index"`）、`controller.make_response!(req)`、`controller.dispatch(action, req, res)`。`Metal#dispatch` 是固定顺序：`set_request!`（顺手把 controller 反挂到 request 上）、`set_response!`、`process(name)`、`request.commit_flash`、`to_a`；`process` 定义在 `AbstractController::Base`，先由 `method_for_action` 找真正的 method 名（`action_methods` = 公开实例方法减去 `internal_methods`），找不到就抛 `ActionNotFound`。之后是 `process_action` 的覆盖链：callbacks 包 `super`、instrumentation 包 `super`、rescue 包 `super`、rendering 先设 `formats` 再 `super`，最里面才是 `send_action`（`alias send`）——这条链的方向决定了 `rescue_from` 只能看到 action 里的异常，看不到中间件的。（[已发布：从路由到 action](/posts/rails-route-to-action/)）
   源码入口：`actionpack/lib/action_dispatch/routing/route_set.rb:46`、`actionpack/lib/action_controller/metal.rb:249`、`actionpack/lib/abstract_controller/base.rb:145`、`actionpack/lib/abstract_controller/base.rb:281`

6. **参数** — `Request#parameters` 只做一次合并：`request_parameters.merge(query_parameters)` 再 `merge!(path_parameters)`，结果缓存进 `action_dispatch.request.parameters`；`path_parameters=` 会先删掉这个 key，所以路由参数永远最后覆盖同名的 body/query 参数，`?controller=admin` 这类注入在路由命中之后无效。`Metal` 里的 `params` 就是 `@_params ||= request.parameters`。Strong Parameters 有三个容易混的语义：`permit` 返回新的 `Parameters`（`permitted?` 变 true）并按 filter 递归裁剪、丢掉没声明的 key；`require` 只查存在性、不查类型，`false` 算存在，缺失抛 `ParameterMissing`；`permitted?` 只是"这个对象有没有被 permit 过"的标记，不是"参数是否合法"。unpermitted 记录发生在 `permit` 内部的 `unpermitted_parameters!`：`unpermitted_keys = keys - params.keys - always_permitted_parameters`，再按 `action_on_unpermitted_parameters` 选 `:log`（发 `unpermitted_parameters.action_controller` 通知）或 `:raise`；这个开关由 action_controller railtie 按 `Rails.env.local?` 设成 `:log` 或 `false`，所以生产默认静默，别指望日志里能看到。（[已发布：参数与 Strong Parameters](/posts/actionpack-params-strong-parameters/)）
   源码入口：`actionpack/lib/action_dispatch/http/parameters.rb:52`、`actionpack/lib/action_controller/metal/strong_parameters.rb:445`、`actionpack/lib/action_controller/metal/strong_parameters.rb:668`、`actionpack/lib/action_controller/metal/strong_parameters.rb:1272`

7. **渲染与响应** — `render` 的真正实现在 `AbstractController::Rendering#render`：`_normalize_render` 归一化参数、`render_to_body` 产出 body、`self.response_body = rendered_body`；`ActionController::Metal::Rendering#render` 只在前面加一道 `DoubleRenderError` 检查（`response_body` 已有值就炸）。`render_to_body` 在 `ActionController::Base` 的祖先链上被 `ActionView::Rendering` 覆盖（`base.rb` include `ActionView::Layouts`，`layouts.rb` 再 include `ActionView::Rendering`），它干三件事：`_process_options` 处理 `status`/`content_type`/`location`、`_render_template` 里 `view_context` + `lookup_context` + `ActionView::Renderer#render_to_object`、最后把 format 记到 `@_rendered_format`；ActionView 就是在这一个方法上被借进来的。`respond_to` 是另一条支线，只负责在 `Collector` 里协商 format 并调用对应 block，最终仍回到 `render`。没有显式 render 时，`ImplicitRender#method_for_action` 在 action 找不到时返回 `"default_render"`，`default_render` 再按四种情况分叉：有模板就渲染、有别的格式模板就抛 `UnknownFormat`、浏览器 GET 就抛 `MissingExactTemplate`、其余 `head :no_content`。（[已发布：render 的三层覆写](/posts/actionpack-rendering-response/)）
   源码入口：`actionpack/lib/action_controller/metal/rendering.rb:171`、`actionview/lib/action_view/rendering.rb:119`、`actionview/lib/action_view/rendering.rb:127`、`actionpack/lib/action_controller/metal/implicit_render.rb:37`

8. **外围设施** — `Executor` 是唯一"进出必须配对"的中间件：入口 `run!(reset: true)`，出口的 `state.complete!` 要么挂进 `rack.response_finished`，要么包进 `Rack::BodyProxy` 等 server 关掉 body 才执行——这就是流式响应期间连接和查询缓存还没还回去的原因。`ShowExceptions` 把异常包成 `ExceptionWrapper`、写 `action_dispatch.exception` 与 `action_dispatch.report_exception`，`wrapper.show?` 为真才交给 `exceptions_app`（默认 `PublicExceptions` 读 `public/404.html` 一类静态页），否则原样 re-raise；`DebugExceptions` 在它内侧，负责 404（下游回 `X-Cascade: pass` 就抛 `RoutingError`）和本地详细页。`rescue_from` 完全在 controller 内部（`Rescue#process_action` 就是 `super` 外面套一个 `rescue`），比任何中间件都靠里，所以它吃掉的异常不会到 `ShowExceptions`，也不会进 error reporter。CSRF 同样不是中间件：`protect_from_forgery` 只是 `before_action :verify_authenticity_token` 加 `append_after_action :verify_same_origin_request`，默认由 railtie 在 `:action_controller_base` 的 load hook 里用 `with: :exception` 打开；它依赖的 session/cookies 在栈里更外层（74-84），所以 before_action 读得到 session，写回却要等中间件返回路径上的 `commit_session`。（[已发布：异常与 CSRF](/posts/actionpack-exceptions-csrf/)）
   源码入口：`actionpack/lib/action_dispatch/middleware/executor.rb:13`、`actionpack/lib/action_dispatch/middleware/show_exceptions.rb:31`、`actionpack/lib/action_controller/metal/rescue.rb:35`、`actionpack/lib/action_controller/railtie.rb:106`

## 阅读顺序

依赖基本是单向的。**1 → 2 → 5** 是主干：1 给入口和 env，2 给"谁包着谁"，5 给 controller 侧的 dispatch；跳读 3、4 也能读懂 5，但 5 里的 `req.path_parameters` 会变成一个没有来源的 hash。**3 → 4** 必须连着读：3 讲路由怎么被写进 `Journey::Routes`，4 讲它怎么被读出来，中间只隔一个 `GTG::Builder`；单独读 4 会觉得 memo 是个实现细节，读过 3 才知道 memo 就是 `add_route` 时挂上去的那条 route。**6 → 7** 是 action 内部的两件事（拿参数、出响应），顺序不能反：`permit` 的返回值会进 `render json:`，而 `7` 里 `_process_options` 的 `status` 处理又会盖掉 action 里设过的 status。**8** 最后读：它同时解释 1 里的 env、2 里的位置和 5 里的异常边界；读完 8 再回头看 2 的栈序表，`Executor`/`ShowExceptions`/`Cookies` 的相对位置才不是死记。

两条自检命令，读完 2 和 3 就该跑得动：

```bash
bin/rails middleware
bin/rails routes
```

第一条的输出应该能和第 2 章的表逐行对上（`ActionDispatch::Flash` 那行虽然在，但它已经是 no-op）；第二条能正常打印，说明 3 的 `draw`/`finalize!` 和 4 的 GTG 都走通了。想在单条请求上验证 1 的 env，用 `Rack::MockRequest.env_for("/")` 造一个 env，再 `Rails.application.call(env)`，打印 `env.keys.grep(/^action_dispatch/)` 就是 Rails 加进去的全部约定。

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（Rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `railties/lib/rails/engine.rb` | L532、L746 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/engine.rb#L532) |
| `railties/lib/rails/application.rb` | L421 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application.rb#L421) |
| `railties/lib/rails/engine/lazy_route_set.rb` | L58 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/engine/lazy_route_set.rb#L58) |
| `railties/lib/rails/application/default_middleware_stack.rb` | L14、L49、L62 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application/default_middleware_stack.rb#L14) |
| `actionpack/lib/action_dispatch/middleware/flash.rb` | L312 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_dispatch/middleware/flash.rb#L312) |
| `actionpack/lib/action_dispatch/routing/route_set.rb` | L46、L457、L528、L643 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_dispatch/routing/route_set.rb#L46) |
| `actionpack/lib/action_dispatch/routing/mapper.rb` | L2195 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_dispatch/routing/mapper.rb#L2195) |
| `actionpack/lib/action_dispatch/journey/router.rb` | L43、L103 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_dispatch/journey/router.rb#L43) |
| `actionpack/lib/action_dispatch/journey/gtg/builder.rb` | L21 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_dispatch/journey/gtg/builder.rb#L21) |
| `actionpack/lib/action_dispatch/journey/gtg/simulator.rb` | L31 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_dispatch/journey/gtg/simulator.rb#L31) |
| `actionpack/lib/action_controller/metal.rb` | L249 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_controller/metal.rb#L249) |
| `actionpack/lib/abstract_controller/base.rb` | L145、L281 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/abstract_controller/base.rb#L145) |
| `actionpack/lib/action_dispatch/http/parameters.rb` | L52 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_dispatch/http/parameters.rb#L52) |
| `actionpack/lib/action_controller/metal/strong_parameters.rb` | L445、L668、L1272 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_controller/metal/strong_parameters.rb#L445) |
| `actionpack/lib/action_controller/metal/rendering.rb` | L171 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_controller/metal/rendering.rb#L171) |
| `actionview/lib/action_view/rendering.rb` | L119、L127 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/rendering.rb#L119) |
| `actionpack/lib/action_controller/metal/implicit_render.rb` | L37 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_controller/metal/implicit_render.rb#L37) |
| `actionpack/lib/action_dispatch/middleware/executor.rb` | L13 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_dispatch/middleware/executor.rb#L13) |
| `actionpack/lib/action_dispatch/middleware/show_exceptions.rb` | L31 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_dispatch/middleware/show_exceptions.rb#L31) |
| `actionpack/lib/action_controller/metal/rescue.rb` | L35 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_controller/metal/rescue.rb#L35) |
| `actionpack/lib/action_controller/railtie.rb` | L106 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/action_controller/railtie.rb#L106) |

<!-- source-index:end -->
