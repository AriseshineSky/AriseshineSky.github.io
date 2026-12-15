---
title: Action Mailer 研究
icon: fas fa-envelope
blurb: Action Mailer 是 AbstractController 的一个子类：mail 方法如何变成 Mail::Message、视图怎么找到、deliver_now 与 deliver_later 各自走哪条路、以及投递方式与测试拦截器。
order: 13
group: rails
---

Action Mailer 在 8.1.3 里是 `actionmailer/lib/action_mailer` 下 21 个 `.rb`、约 2.6 千行——整个 gem 比 Active Record 的 `relation/query_methods.rb`（2290 行）
还短。但它短得有迷惑性：真正干活的模板编译、`lookup_context`、layout、helper 全在 Action View 里，
真正发信的 SMTP/编码/part 拼装全在 `mail` gem 里，Action Mailer 自己只是一层**胶水**，把这几个不认识彼此的组件焊在一起。
所以读它的正确姿势不是"顺着调用栈往下钻"，而是"找出它到底在哪些点把谁交给了谁"。

它复用了 Action View 的整套模板引擎，但**不经过 rack**：没有 `Request`、没有 `session`、没有中间件栈，
`ActionMailer::Base` 甚至显式告诉 Action View"我不支持相对路径"（`supports_path?` 返回 false），
所以 `url_for` 必须自带 `:host`。同一份 `.erb` 编译出来的方法、同一套 `LookupContext`、同一个 `ActionView::Base` 实例，
只是入口从 `ActionController::Metal#dispatch` 换成了 `Mailer#process`。

它同时是"控制器"和"邮件对象"的二合一：作为控制器，它有 `action_methods`、`before_action`、`render`、
`mailer_name`（别名就是 `controller_path`）；作为邮件对象，它持有 `@_message`（一个 `Mail::Message`），
暴露 `headers`、`attachments`、`message`。这两重身份之间的转换点只有两个：`process` 跑完 action，
`mail` 往 message 上填字段。谁先谁后搞反了，就会看不懂为什么 `attachments[]=` 在 `mail` 之后会抛异常。

因此读它的关键是看清 **AbstractController 那层到底提供了什么**：`Rendering` 给 `render`/`lookup_context`，
`Helpers` 给 `helper`，`Callbacks` 给 `before_action`，`UrlFor` 由 Railtie 在 `on_load` 时补进来。
把这些当成既成事实，剩下的 `base.rb` 就只剩"填 headers、收 responses、拼 part"三件事。

对照版本：**actionmailer 8.1.3**（本机 `/home/sky/.rbenv/versions/3.3.8/lib/ruby/gems/3.3.0/gems/actionmailer-8.1.3`，
Ruby 3.3.8）。文中所有 `path:line` 都按该版本用 `sed -n` 逐行核对过，路径前缀省略版本号：
`actionmailer/lib/...` 实际对应 `actionmailer-8.1.3/lib/...`。

## 分章

1. `ActionMailer::Base` 的继承链：一个空的控制器 —— `Base` 的类体是一份纯 include 清单，而且明显分成两段：
   先是 Action Mailer 自己的七个模块（`Callbacks` / `DeliveryMethods` / `QueuedDelivery` / `Rescuable` / `Parameterized` /
   `Previews` / `FormBuilder`），中间一句 `abstract!`，然后才是 `AbstractController` 的那七个（`Rendering` / `Logger` /
   `Helpers` / `Translation` / `AssetPaths` / `Callbacks` / `Caching`）加一个 `ActionView::Layouts`。
   `abstract!` 插在中间说明 `Base` 自己不能被当成 mailer 用，只能被继承。顺序本身没有魔法——
   include 只影响祖先链，**后 include 的模块优先**，所以 `ActionView::Layouts` 的 `render` 会盖住前面同名的方法；
   真正要记住的是这 20 行里哪七个名字来自 Action Mailer、哪八个来自 AbstractController/Action View。
   值得单独记一笔的是 `UrlFor`：它**不在**类体里，是 Railtie 在 `ActiveSupport.on_load(:action_mailer)` 里 include 的，
   所以裸 `require "action_mailer"` 时 mailer 里根本没有 `url_for`，"mailer 能用命名路由"完全是 railties 接线接出来的。
   `PROTECTED_IVARS` 那句也说明 layout 状态走的是控制器那套：`@_action_has_layout` 被加进受保护变量，视图里读不到它。（[已发布：Base 的继承链](/posts/actionmailer-base-inheritance/)）
   - `actionmailer/lib/action_mailer/base.rb:477` — `class Base < AbstractController::Base`，下面 20 行全是 include
   - `actionmailer/lib/action_mailer/base.rb:488` — `include AbstractController::Rendering`：`render`/`lookup_context` 从这里来
   - `actionmailer/lib/action_mailer/base.rb:497` — `include ActionView::Layouts`：layout 查找的唯一来源
   - `actionmailer/lib/action_mailer/base.rb:499` — `PROTECTED_IVARS` 追加 `:@_action_has_layout`
   - `actionmailer/lib/action_mailer/railtie.rb:38` — `include AbstractController::UrlFor`：`url_for` 是 Railtie 塞进来的

2. `mail` 方法：从 headers 到 `Mail::Message` —— `mail` 这个名字容易误解，它**不发送**，只往 `@_message` 上填东西。
   开头的短路很关键：`@_mail_was_called && headers.blank? && !block` 时直接返回已有 message，
   这样 action 里调两次 `mail` 不会造出两封信。真正的流程是五步：`apply_defaults` 把类级 `default` 里未被覆盖的键补进来
   （值是 `Proc` 就按 arity 用 `instance_exec` 求值，所以 `default to: -> { @invitee.email }` 能读到实例变量）；
   `wrap_delivery_behavior!` 只**决定**投递方式，不投递；`assign_headers_to_message` 先用 `except` 摘掉
   `:body`/`:template_name`/`:template_path`/`:delivery_method` 这些"不是 header 的键"，剩下的逐个 `message[k] = v`；
   然后 `collect_responses` 渲染模板；最后 `create_parts_from_responses` 决定单 part 还是 multipart。
   这里 `Collector` 的角色常被忽略：block 形式 `mail { |format| format.html { render "x" } }` 里，
   `Collector#custom` 调 `@context.formats = [mime]` 再执行 block 拿到 body，攒进 `responses` 数组——
   也就是说**渲染发生在 block 里，不在 `mail` 里**，`mail` 只负责收回结果。（[已发布：邮件模板与附件](/posts/actionmailer-templates-attachments/)）
   - `actionmailer/lib/action_mailer/base.rb:865` — `mail(headers = {}, &block)`，866 行是重复调用的短路
   - `actionmailer/lib/action_mailer/base.rb:942` — `apply_defaults`：`default.except(*headers.keys)` + `reverse_merge`
   - `actionmailer/lib/action_mailer/base.rb:962` — `assign_headers_to_message`：`except` 掉非 header 键后逐条 `message[k] = v`
   - `actionmailer/lib/action_mailer/collector.rb:28` — `options[:body] = block_given? ? yield : @default_render.call`
   - `actionmailer/lib/action_mailer/base.rb:1035` — `create_parts_from_responses`：单 part 直写，多 part 才建 `multipart/alternative`

3. 视图查找：`mailer_name` 就是模板目录名 —— mailer 的 "controller_path 等价物" 是 `mailer_name`：匿名类返回 `"anonymous"`，
   其余是 `name.underscore`，`NotifierMailer` → `notifier_mailer`，于是模板落在 `app/views/notifier_mailer/`。
   这个字符串被三处消费：`alias :controller_path :mailer_name` 让 AbstractController 的前缀解析直接复用；
   `collect_responses_from_templates` 用它当 `template_path` 的默认值；`default_i18n_subject` 把 `/` 换成 `.` 当 i18n scope。
   查找本身只有一行：`lookup_context.find_all(name, paths)` 返回**同一逻辑名下所有 format** 的模板，
   `templates.uniq(&:format)` 之后每个 format 渲染一次，`Mime[format].to_s` 直接成为该 part 的 content_type——
   `welcome.text.erb` + `welcome.html.erb` 因此天然变成两份 part，不需要任何显式声明。找不到时抛的是
   `ActionView::MissingTemplate`，但 details 里写的是 `"mailer"` 而不是 controller，这是唯一能区分两条查找路径的痕迹。
   layout 与 `text`/`html` 两份模板是两件独立的事：`ActionView::Layouts` 在 `render` 的外层再套一次模板，
   mailer 的 layout 通常写成 `layouts/mailer.text.erb` / `layouts/mailer.html.erb`，按 format 各取一份。（[已发布：mailer_name 与模板查找](/posts/actionmailer-mailer-name-lookup/)）
   - `actionmailer/lib/action_mailer/base.rb:571` — `mailer_name`：`anonymous? ? "anonymous" : name.underscore`
   - `actionmailer/lib/action_mailer/base.rb:576` — `alias :controller_path :mailer_name`：复用 AbstractController 的前缀逻辑
   - `actionmailer/lib/action_mailer/base.rb:992` — `collect_responses_from_templates`：`template_path` 默认值来自 `mailer_name`
   - `actionmailer/lib/action_mailer/base.rb:1006` — `lookup_context.find_all(name, paths)`，空结果抛 `MissingTemplate(..., "mailer")`

4. `MessageDelivery` 代理：三行方法的三种结局 —— `NotifierMailer.welcome(user)` 走的是类级 `method_missing`：
   名字在 `action_methods` 里就返回 `MessageDelivery.new(self, method_name, ...)`，一个 `Delegator` 子类。
   它的核心是 `__getobj__`——`@mail_message ||= processed_mailer.message` 这一行决定了**"延迟"到哪一刻**：
   `deliver_later` 全程碰不到它，`deliver_now` 则第一次调用 message 时才 `new` 出 mailer 并 `process`。
   `processed_mailer` 自己也是 `||=`，所以 `deliver_now` 之后再读 `.message` 不会重跑 action，
   `processed?` 就用这两个实例变量判断"代理是否已经加载过"。
   三个投递方法的差别小到只有一行：`deliver_now` 用 `message.deliver`，`deliver_now!` 用 `message.deliver!`
   （后者绕过 `perform_deliveries` 与 `raise_delivery_errors`），而 `deliver_later` 根本不投递，只把参数塞进 job。
   三者都包在 `processed_mailer.handle_exceptions` 与 `run_callbacks(:deliver)` 里，
   所以 `before_deliver` 对同步投递生效，但**不会**在入队时跑——它在 job 真正执行时才跑。（[已发布：MessageDelivery 的三种结局](/posts/actionmailer-message-delivery/)）
   - `actionmailer/lib/action_mailer/base.rb:624` — `method_missing`：`action_methods.include?` 就返回 `MessageDelivery`
   - `actionmailer/lib/action_mailer/message_delivery.rb:51` — `class MessageDelivery < Delegator`
   - `actionmailer/lib/action_mailer/message_delivery.rb:168` — `processed_mailer`：`new.tap { |m| m.process @action, *@args }`
   - `actionmailer/lib/action_mailer/message_delivery.rb:157` — `deliver_now`：`handle_exceptions` + `run_callbacks(:deliver)` + `message.deliver`
   - `actionmailer/lib/action_mailer/message_delivery.rb:145` — `deliver_now!`：同一层包装，只把 `deliver` 换成 `deliver!`

5. `deliver_later` → Active Job：只传参数，不传邮件 —— 入队的动作是 `enqueue_delivery(:deliver_now, options)`，
   而 `enqueue_delivery` 干的第一件事是**检查 `processed?` 并直接 raise**：因为 job 只带得走 mailer 类名、action 名、
   投递方法名和参数，任何在本地对 message 做的修改（改 headers、加附件）都会静默丢失。
   过了这道检查才 `delivery_job.set(options).perform_later(...)`，`set` 吃的是 `wait`/`wait_until`/`queue`/`priority`。
   job 端 `perform` 重新 `constantize` + `public_send`，再把返回的 `MessageDelivery` `send(delivery_method)`——
   所以队列里跑的永远是 `deliver_now` 或 `deliver_now!`，异步与同步共用同一条投递路径。
   队列名是个有意思的设计：`queue_as` 的 block 拿 `arguments.first`（mailer 类名）`constantize` 后问
   `deliver_later_queue_name`，于是队列由 **mailer 类**决定（默认 `:mailers`），而不是由 job 类决定；
   `self.delivery_job = ...` 换成自定义 job 时，队列名也跟着归那个 job 管。（[已发布：Action Mailer 的一条邮件](/posts/actionmailer-delivery-pipeline/)）
   - `actionmailer/lib/action_mailer/message_delivery.rb:174` — `enqueue_delivery`，175 行 `if processed?` 就 raise
   - `actionmailer/lib/action_mailer/message_delivery.rb:185` — `delivery_job.set(options).perform_later(class_name, action, method, args:)`
   - `actionmailer/lib/action_mailer/queued_delivery.rb:8` — `class_attribute :delivery_job, default: ::ActionMailer::MailDeliveryJob`
   - `actionmailer/lib/action_mailer/mail_delivery_job.rb:14` — `queue_as` 的 block：按 `deliver_later_queue_name` 选队列
   - `actionmailer/lib/action_mailer/mail_delivery_job.rb:21` — `perform`：`params` 存在就先 `.with(params)` 再 `public_send`

6. 投递方式与拦截器：`delivery_handler` 是把两半缝起来的那根线 —— 四种内置方式在 `included` 块里一次性注册完：
   `smtp`（默认，一整套 localhost:25 的 settings）、`file`（写 `tmp/mails`）、`sendmail`（`/usr/sbin/sendmail -i`）、
   `test`（`Mail::TestMailer`，`ActionMailer::Base.deliveries` 就是它的 class-level 委托）。
   `add_delivery_method` 同时做两件事：建一个 `<name>_settings` 的 `class_attribute` 存默认选项，
   再往 `delivery_methods` 哈希里塞 `symbol => klass`。所以 `config.action_mailer.smtp_settings=` 落到 Railtie 里就是一句
   `self.smtp_settings = ...`，投递时由 `wrap_delivery_behavior` 读出它并合并调用点传入的 `delivery_method_options`。
   这个方法最后两行是拼图的关键：`mail.delivery_handler = self`，于是 mail gem 在真正 `deliver` 时会回调
   `ActionMailer::Base.deliver_mail`，`deliver.action_mailer` 事件就在那里发——payload 里的 `mail`/`message_id`/`to`/`from`
   来自 `set_payload_for_mail`，`LogSubscriber#deliver` 消费它并区分"Delivered"/"Failed"/"Skipped"（`perform_deliveries` 为 false 时）。
   interceptor/observer 则是**纯转发**：`register_interceptor` 直接调 `Mail.register_interceptor`，
   ActionMailer 自己不维护列表也不跑它们——前者在发送前改 message，后者在发送后拿到 message 做记录。（[已发布：投递方式与拦截器](/posts/actionmailer-delivery-methods/)）
   - `actionmailer/lib/action_mailer/delivery_methods.rb:19` — `class_attribute :delivery_method, default: :smtp`
   - `actionmailer/lib/action_mailer/delivery_methods.rb:21` — `add_delivery_method :smtp, Mail::SMTP, ...`（30/33/37 行是 file/sendmail/test）
   - `actionmailer/lib/action_mailer/delivery_methods.rb:57` — `wrap_delivery_behavior`：`mail.delivery_handler = self` + 合并 settings
   - `actionmailer/lib/action_mailer/base.rb:548` — `register_interceptor`：一行 `Mail.register_interceptor`
   - `actionmailer/lib/action_mailer/base.rb:593` — `deliver_mail`：`instrument("deliver.action_mailer")` 包住 yield
   - `actionmailer/lib/action_mailer/log_subscriber.rb:8` — `deliver(event)`：三种结局的日志分支

7. `parameterized` 与 preview：两条"旁路" —— `with` 返回的不是 mailer 而是 `Parameterized::Mailer`，它的 `method_missing`
   造出 `Parameterized::MessageDelivery` 并把 `params` 一起存下；重写的 `processed_mailer` 在 `process` 之前先
   `mailer.params = @params`，所以 `before_action { @inviter = params[:inviter] }` 能正常工作，`params` 只是实例上的一层 hash，
   没有 Strong Parameters 那套过滤。重写 `enqueue_delivery` 是为了把 `params:` 作为**独立 kwarg** 传进 job，
   与 `args:` 分开序列化——这也是为什么 `MailDeliveryJob#perform` 的签名里两者并列。
   preview 是另一套：`ActionMailer::Preview` 子类的实例方法名就是"邮件名"，`call` 直接 `public_send` 拿到 message，
   再交给 `preview_interceptors`（默认 `InlinePreviewInterceptor`，把 `src="cid:..."` 换成 `data:` URL，
   因为浏览器里没有 `cid`）——注意它走的是 `previewing_email` 而不是 `delivering_email`，两套拦截器互不影响。
   `/rails/mailers` 路由不在 `config/routes.rb` 里：railtie 的 `after_initialize` 只在 `show_previews` 为真
   （development 默认）时 `prepend` 三条 `internal: true` 的路由，生产环境里这三条根本不存在。（[已发布：参数化 mailer](/posts/actionmailer-parameterized/)）
   - `actionmailer/lib/action_mailer/parameterized.rb:106` — `with(params)`：返回 `Parameterized::Mailer.new(self, params)`
   - `actionmailer/lib/action_mailer/parameterized.rb:130` — `Parameterized::MessageDelivery < ActionMailer::MessageDelivery`
   - `actionmailer/lib/action_mailer/parameterized.rb:144` — 重写 `enqueue_delivery`：多传一个 `params:`
   - `actionmailer/lib/action_mailer/preview.rb:88` — `Preview.call`：`public_send` + `inform_preview_interceptors`
   - `actionmailer/lib/action_mailer/railtie.rb:81` — `get "/rails/mailers" => "rails/mailers#index", internal: true`

## 阅读顺序

**从 1 开始，但不要停在 1**。继承链那一章的价值只在"知道有哪些能力可用"：看到 `Rendering` 才知道有 `lookup_context`，
看到 `ActionView::Layouts` 才知道 layout 从哪来，看到 Railtie 那句才明白裸 gem 里没有 `url_for`。
它本身没有执行流，单独读会觉得很空——读完就立刻进 2。

**2 与 3 是一组，顺序不能反**：2 里 `collect_responses` 只是个分派点，真正的"模板变字符串"发生在 3 的
`find_all` 与 `uniq(&:format)` 里。先把 `mail` 的五步走一遍，再回头看第 3 步渲染出了几个 response，
`text`/`html` 两份模板如何变成两个 part 就自然通了。反过来的话，你会以为 `mail` 自己会去查模板。

**4 和 5 必须连着读**：4 讲"代理什么时候加载"，5 讲"不加载时参数怎么过去"，两者被 `processed?` 这一个判断连起来——
`deliver_later` 里那个 raise 不是防御性编程，是这套"只传参数"设计的必然结果。读完 5 再回去看 4 的
`processed_mailer ||=`，才能解释为什么同一个 `MessageDelivery` 上先 `deliver_now` 再 `deliver_later` 会炸。

**6 可以提前，7 放最后**。6 是唯一讲"信怎么离开进程"的一章，和前面五章的构造过程正交，
只想排查"邮件没发出去"的话可以直接跳到 `wrap_delivery_behavior` 那两行。
7 的两条旁路（`parameterized` 与 `preview`）都建立在 4 的代理和 5 的 job 之上，
`with` 只是换了个代理子类，preview 只是换了个"谁来调 mailer 方法"，不先读 4/5 会觉得它们是新机制。

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（Rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `actionmailer/lib/action_mailer/base.rb` | L477、L488、L497、L499、L548、L571、L576、L593、L624、L865、L942、L962、L992、L1006、L1035 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/base.rb#L477) |
| `actionmailer/lib/action_mailer/railtie.rb` | L38、L81 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/railtie.rb#L38) |
| `actionmailer/lib/action_mailer/collector.rb` | L28 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/collector.rb#L28) |
| `actionmailer/lib/action_mailer/message_delivery.rb` | L51、L145、L157、L168、L174、L185 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/message_delivery.rb#L51) |
| `actionmailer/lib/action_mailer/queued_delivery.rb` | L8 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/queued_delivery.rb#L8) |
| `actionmailer/lib/action_mailer/mail_delivery_job.rb` | L14、L21 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/mail_delivery_job.rb#L14) |
| `actionmailer/lib/action_mailer/delivery_methods.rb` | L19、L21、L57 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/delivery_methods.rb#L19) |
| `actionmailer/lib/action_mailer/log_subscriber.rb` | L8 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/log_subscriber.rb#L8) |
| `actionmailer/lib/action_mailer/parameterized.rb` | L106、L130、L144 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/parameterized.rb#L106) |
| `actionmailer/lib/action_mailer/preview.rb` | L88 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailer/lib/action_mailer/preview.rb#L88) |

<!-- source-index:end -->
