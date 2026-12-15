---
title: Action Mailbox 研究
icon: fas fa-inbox
blurb: 收邮件和发邮件的对称性：Ingress 端点 → raw_email 入库 → Router 匹配 → Mailbox#process。讲清路由 DSL、InboundEmail 的生命周期与 incinerate、以及各种邮件服务商的载荷差异。
order: 17
group: rails
---

发邮件这件事是**完全可控**的：模板在你自己的进程里、编码在你自己的进程里、连 SMTP 握手也在你自己的进程里，
Action Mailer 要做的只是把 `Mail::Message` 拼对（这就是它只有 2.6 千行的原因）。收邮件把这条链整个掉了个头：
起点不是你的代码，而是别人的服务器往你的 URL 上发的一个 POST，而这个 POST 长什么样，你说了不算。

上游不可控的地方很具体：relay 这条默认路径发的是裸的 `message/rfc822` body；Mailgun 把它塞进
`body-mime` 表单字段，还要求用 HMAC-SHA256(timestamp + token) 签名并用 signing key 校验；
Mandrill 一个请求里可能带**一整批**邮件（`mandrill_events` JSON 数组，每封在 `msg.raw_msg` 里），
签名是对整个 URL 加上排序后的表单参数做 HMAC-SHA1；Postmark 用 `RawEmail` 字段配 HTTP Basic；
SendGrid 用 `email` 字段，另附一个 JSON 形态的 `envelope`。这些差异不是靠"适配层"抽象掉的，
而是被**压平在一排 Ingress controller 里**：每个 controller 只负责两件事——怎么认出合法的调用方、
怎么把 raw source 从它那个古怪的字段里掏出来（顺手补一个 `X-Original-To` 头，因为真正的收件地址
常常只存在于信封里，不在这封信的 header 里）。掏出来之后就只有一句
`ActionMailbox::InboundEmail.create_and_extract_message_id!`，往后的路对所有邮局都是同一条。

这条同一的路是五个固定动作：原文进 Active Storage 变成 `raw_email` attachment；`message_id` 与
`message_checksum` 一起入库并靠唯一索引去重；`after_create_commit` 把一封 pending 的信丢给 `RoutingJob`；
`ApplicationMailbox` 的 Router 拿邮件的**收件人集合**（`to` + `cc` + `bcc` + `X-Original-To` + `X-Forwarded-To`）
去逐条匹配路由；命中后 `Mailbox::Base#perform_processing` 跑回调与 `process`，并沿途把状态从
`processing` 推到 `delivered`/`failed`/`bounced`。看懂这套东西的关键在于承认它其实是**两台状态机加一条队列**：
`InboundEmail` 的 status 管生命周期（含 `incinerate` 这条销毁尾巴），mailbox 的 `:process` 回调链管执行顺序，
Active Job 管"收"与"处理"之间的解耦——所以本章的读法不是顺着一个调用栈往下钻，而是把这三样各自定位清楚。

对照版本：**actionmailbox 8.1.3**（本机 `/home/sky/.rbenv/versions/3.3.8/lib/ruby/gems/3.3.0/gems/actionmailbox-8.1.3`，
Ruby 3.3.8），`app/` 加 `lib/` 一共 43 个 `.rb`、1536 行，另有 5 个 `.erb`（Conductor 的四个视图加一个 layout），是 Rails 全家桶里最小的一个框架。
文中所有 `path:line` 都按该版本用 `sed -n` 逐行核对过，路径前缀省略版本号：`actionmailbox/app/...` 实际对应
`actionmailbox-8.1.3/app/...`。另外三处"凭印象会写错"的地方先在这里纠正，对应章节不再重复：
8.1.3 **没有 SES ingress**（只有 relay / mailgun / mandrill / postmark / sendgrid 五个 controller，SES 从来不在框架里）；
Router 也**没有** `route_to_mailbox` / `route_to` 这种双终点 API（只有 `routing "addr" => :mailbox_name`，
终点是 mailbox 类名，不存在另一种"终点类型"）；`Mailbox::Base` 上同样**没有** `deliver` 方法，
只有状态方法 `delivered!` 和回复用的 `bounce_with` / `bounce_now_with`。

## 分章

1. 入站路径：五个端点是怎么挂上路由的 —— 先要破掉一个直觉：这些路由不是 Engine mount 出来的。
   `actionmailbox/config/routes.rb` 在 gem 内部直接对 `Rails.application.routes.draw` 开了一个
   `scope "/rails/action_mailbox", module: "action_mailbox/ingresses"`，所以最终路径是应用的**绝对路径**
   `/rails/action_mailbox/<ingress>/inbound_emails`，没有 mount point 可以改；Engine 那 40 行只做
   `isolate_namespace`、把 `ActionMailbox` 加进 `eager_load_namespaces`、给 `config.action_mailbox.*` 设默认值。
   进入 controller 后的第一道关不是认证而是**配置关**：`BaseController#ensure_configured` 拿
   `ActionMailbox.ingress` 和 `ingress_name` 比，不等就 `head :not_found`——所以"配了 mailgun 却打 relay 端点"
   得到的是 404 而不是 401；`ingress_name` 是从类名反推的（`ActionMailbox::Ingresses::Mailgun::InboundEmailsController`
   → `:mailgun`），新增一个 ingress 等于"加一个同名目录的 controller + 一个路由 + 一个 ingress 符号"，没有注册表。
   认证与取源各家不同：relay 要求 `request.media_type == "message/rfc822"` 且直接 `request.body.read`；
   Mailgun 读 `params.require("body-mime")`（并用 `param_encoding ... ASCII_8BIT` 阻止参数被当 UTF-8 处理而毁掉 8bit 内容），
   把 `recipient` 补成 `X-Original-To`；Postmark 读 `RawEmail` 补 `OriginalRecipient`；SendGrid 读 `email` 并把
   `envelope["to"]` 逐个补成 `X-Original-To`；Mandrill 读 `mandrill_events` 这个 JSON 数组，一封请求可入库多封信，
   还要为 webhook 注册额外提供一个 GET 的 `health_check`。方向反过来时用的是 `ActionMailbox::Relayer`：
   `Content-Type` 固定 `message/rfc822`、`Authorization` 是 Basic，返回值被翻译成 SMTP 四位状态码字符串
   （`2.0.0` / `4.7.0` / `4.4.2`），这就是 Postfix/Exim 那类 pipe 入口的对偶面。（[已发布：一封入站邮件怎么走到 process](/posts/actionmailbox-inbound-email/)）
   - `actionmailbox/config/routes.rb:4` — `scope "/rails/action_mailbox", module: "action_mailbox/ingresses"`，五条 POST 全在这个 scope 下
   - `actionmailbox/app/controllers/action_mailbox/base_controller.rb:12` — `unless ActionMailbox.ingress == ingress_name` 就 `head :not_found`
   - `actionmailbox/app/controllers/action_mailbox/ingresses/mailgun/inbound_emails_controller.rb:55` — `params.require("body-mime")`，缺 `recipient` 时还要 `prepend("X-Original-To: ", ...)`
   - `actionmailbox/lib/action_mailbox/relayer.rb:58` — `Authorization` 是 `Basic base64(username:password)`，与 `Content-Type: message/rfc822` 一起 POST 给 ingress

2. 入库：一封邮件怎么变成一行记录加一个 blob —— 所有 ingress 最后共享的那一句是
   `InboundEmail.create_and_extract_message_id!(source)`，它做三件事并且顺序有讲究：先算
   `OpenSSL::Digest::SHA1.hexdigest(source)` 得到 `message_checksum`，再从原文里 `Mail.from_source(source).message_id`
   ——解析失败或原文根本没写 Message-ID 时，用 checksum + 主机名**造一个**（并顺手打一条 `logger.warn`，
   因为 RFC 822 要求它有而你手上这封没有）；最后 `create!` 时把 `raw_email` 作为 Active Storage attachment
   一起上传（文件名固定 `message.eml`，content type 固定 `message/rfc822`，service 取 `ActionMailbox.storage_service`）。
   也就是说**邮件正文不在数据库里**，库里只有 status、`message_id`、`message_checksum` 和时间戳，
   正文在 blob 里，`#source` 是 `raw_email.download` 的记忆化结果、`#mail` 是 `Mail.from_source(source)` 的记忆化结果
   ——`mail` 的解析是**懒的**，而 `Mail.from_source` 并不只是 `Mail.new`，它先做 `binary_unsafe_to_crlf`，
   把 8bit 原文规范成 CRLF 再交给 Mail 解析，这是收信侧最容易踩的编码坑之一。
   去重的真相在迁移文件里：唯一索引是 `[message_id, message_checksum]` **复合**的，
   而且 `create_and_extract_message_id!` 明确 `rescue ActiveRecord::RecordNotUnique` 返回 `nil`。
   两件事合起来意味着"同一封邮件重复投递"被吃掉（checksum 相同），但"同一个 Message-ID 内容不同"是**两行**
   ——重发一封改了 body 的信不会覆盖旧记录，这既方便排查也可能让统计口径出错。
   这里还有一个顺序上的副作用：blob 是在 `create!` 的**参数求值时**就上传完成的，所以撞上唯一索引时
   记录没有写成、返回 `nil`，但刚上传的那个 blob 已经存在了——重复投递留下的是孤儿 blob，
   要靠 Active Storage 自己的未引用 blob 清理来收尾，而不是靠这行 `rescue`。
   另外 `processed?`（`delivered? || failed? || bounced?`）是后面所有清理逻辑的唯一判据。（[已发布：入站邮件入库](/posts/actionmailbox-ingress-persistence/)）
   - `actionmailbox/app/models/action_mailbox/inbound_email.rb:30` — `has_one_attached :raw_email, service: ActionMailbox.storage_service`
   - `actionmailbox/app/models/action_mailbox/inbound_email/message_id.rb:16` — `create_and_extract_message_id!(source, **options)`：checksum → message_id → `create!`
   - `actionmailbox/app/models/action_mailbox/inbound_email/message_id.rb:17` — `SHA1.hexdigest(source)` 先算，`extract_message_id` 失败才 `generate_missing_message_id`
   - `actionmailbox/db/migrate/20180917164000_create_action_mailbox_tables.rb:10` — 唯一索引 `[message_id, message_checksum]`，名字 `index_action_mailbox_inbound_emails_uniqueness`

3. 路由 DSL：一张表加五种地址 —— `ApplicationMailbox` 的 `routing` 就是往一个 `cattr_accessor :router` 的
   `ActionMailbox::Router` 实例里追加 `Route`；`routing "help@example.com" => :help` 在 `add_routes` 里被拆成
   `add_route address, to: mailbox_name`，`ensure_valid_address` 只放行 `Symbol`/`String`/`Regexp`/`Proc`
   以及任何 `respond_to?(:match?)` 的对象——换句话说 DSL 的地址位是个类型开关，不是一个字符串格式。
   `Route#match?` 就按这个类型分派：`:all` 恒真（这是 backstop 的写法）、`String` 用 `casecmp?` 做大小写不敏感比较、
   `Regexp` 用 `match?`、`Proc` 直接把 inbound_email 传进去、其余交给对象自己的 `match?`。
   所有分支匹配的对象都是 `inbound_email.mail.recipients`，而这个方法是 Action Mailbox 给 Mail 打的补丁：
   `to + cc + bcc + X-Original-To + X-Forwarded-To`——没有这两个 X- 头，"转发到你域名别名"的邮件永远匹配不上。
   终点只有一种：`mailbox_class` 把符号 camelize 再拼 `Mailbox` 然后 `constantize`，所以
   `:help` → `HelpMailbox`、`:forwards` → `ForwardsMailbox`，注册表是常量解析本身。
   那 `Router#route` 的两种结局是什么？命中就 `mailbox.receive(inbound_email)`；**没命中先把信标成 `bounced!`
   再抛 `RoutingError`**——异常是给日志和重试看的，状态是给数据库看的，这一步没有静默成功的可能，
   所以"忘了写 `routing :all`"在生产上表现为一堆 bounced 记录加一个 500。（[已发布：路由 DSL](/posts/actionmailbox-routing-dsl/)）
   - `actionmailbox/lib/action_mailbox/routing.rb:9` — `cattr_accessor :router, default: ActionMailbox::Router.new`：路由表挂在类属性上，`add_routes` 只追加
   - `actionmailbox/lib/action_mailbox/router.rb:25` — `route`：命中 `mailbox.receive`，否则 `inbound_email.bounced!` 再 `raise RoutingError`
   - `actionmailbox/lib/action_mailbox/router/route.rb:16` — `match?` 的 `case address`：`:all` / `String` / `Regexp` / `Proc` / 可 `match?` 对象
   - `actionmailbox/lib/action_mailbox/mail_ext/recipients.rb:6` — `recipients` = `to + cc + bcc + x_original_to + x_forwarded_to`

4. 执行：从队列到 `process` 的三层包裹 —— "收"和"处理"之间隔着一个 job，而这一步是**回调驱动的**：
   `Routable` 里 `after_create_commit :route_later, if: :pending?`——注意是 `after_create_commit` 不是 `after_create`，
   事务没提交就不会派单，且判据是 `pending?`，所以任何以非 pending 状态直接建出来的记录（测试助手就是这么干的）
   不会自动路由。`RoutingJob` 的 `perform` 只有一行 `inbound_email.route`，`route` 又只是
   `ApplicationMailbox.route self`，于是"异步"这件事到此为止，真正的执行是同步的。
   `Base.receive` 造一个 mailbox 实例调 `perform_processing`，那里叠了三层壳：最外面是
   `ActiveSupport::Notifications.instrument "process.action_mailbox"`（payload 里带 mailbox 与
   inbound_email 的 `instrumentation_payload`，后者正被 `InboundEmail#instrumentation_payload` 定义成 id/message_id/status 三元组）；
   中间是状态跟踪 `track_status_of_inbound_email`：先 `processing!`，yield 之后**除非已经 bounced** 否则 `delivered!`，
   `rescue` 里 `failed!` 再原样抛出；最里面才是 `run_callbacks :process` 包住 `process` 本体。
   回调链的终止条件写成了一个 `TERMINATOR` lambda：先 `chain.call` 再看 `finished_processing?`
   （即 `delivered? || bounced?`），再配上 `skip_after_callbacks_if_terminated: true`——效果是
   `before_processing` 里一旦 `bounce_with`（它先 `bounced!` 再 `deliver_later`），
   **`process` 与所有 `after_processing` 都不会跑**，这就是框架推荐的"前置条件不满足就弹回去"写法，
   也是为什么 `after_processing` 里放"清理/统计"是不可靠的。异常路径则由 `ActiveSupport::Rescuable` 兜：
   类级 `rescue_from` 命中就交给 handler（handler 里通常写 `bounced!`），没命中就继续往外抛给 Active Job 重试。（[已发布：从队列到 process](/posts/actionmailbox-queue-routing-incineration/)）
   - `actionmailbox/app/models/action_mailbox/inbound_email/routable.rb:12` — `after_create_commit :route_later, if: :pending?`
   - `actionmailbox/app/jobs/action_mailbox/routing_job.rb:10` — `perform` 只调 `inbound_email.route`，路由本身不再分派到别的 job
   - `actionmailbox/lib/action_mailbox/base.rb:83` — `perform_processing`：instrument → `track_status_of_inbound_email` → `run_callbacks :process`
   - `actionmailbox/lib/action_mailbox/base.rb:127` — `track_status_of_inbound_email` 的收尾：`delivered!` 加 `unless bounced?`，异常分支 `failed!`

5. 生命周期与清理：status 序列和那条销毁尾巴 —— 状态是数据库里的一个整数列加一个 `enum`：
   `pending`(0) → `processing`(1) → `delivered`(2) / `failed`(3) / `bounced`(4)，
   转移点一共只有四处：`processing!`（Base 里处理开始）、`delivered!`、`failed!`（Base 里的 rescue）、
   `bounced!`（Router 未命中或 mailbox 主动弹回），再加上 Conductor 的 reroute 会把它手动改回 `pending!` 并重新 `route_later`。
   清理不是"处理后删"，而是"处理后**预约**删"：`Incineratable` 用 `after_update_commit :incinerate_later`
   并挂三重条件——`ActionMailbox.incinerate` 为真、`status_previously_changed?`（必须是一次真实的**状态迁移**，
   单纯 `touch` 或改别的字段不算）、`processed?`。`incinerate_later` 交给 `IncinerationJob.schedule`，
   后者就是 `set(wait: ActionMailbox.incinerate_after).perform_later`，默认 `incinerate_after` 是 30 天
   （`engine.rb` 里 `config.action_mailbox.incinerate_after = 30.days`，也可以关掉整个机制：`incinerate = false`）。
   由于是"预约"而不是"定期扫表"，job 跑起来时那封信可能已经被删了，所以 `discard_on ActiveRecord::RecordNotFound`
   不是可选项；真正执行的 `Incineration#run` 也只做一件事：`due? && processed?` 都为真才 `destroy!`。
   `due?` 的边界值得单独记一笔：`updated_at < ActionMailbox.incinerate_after.ago.end_of_day`——它比的不是
   "30 天前的此刻"而是"30 天前那一天的**结束**"，所以实际保留期在 30 天到 31 天之间波动，
   而且**懒删除**：只有 job 真的跑到才会判断，积压的队列会让记录活得更久。
   销毁走 `destroy!`，而 `has_one_attached` 默认 `dependent: :purge_later`，所以 blob 会被一并清掉
   （实际是一个后台 purge 任务，不是同步删除）——这是"原文不进数据库"设计的必要配套。（[已发布：生命周期与清理](/posts/actionmailbox-lifecycle-cleanup/)）
   - `actionmailbox/app/models/action_mailbox/inbound_email.rb:31` — `enum :status, %i[ pending processing delivered failed bounced ]`
   - `actionmailbox/app/models/action_mailbox/inbound_email/incineratable.rb:10` — `after_update_commit :incinerate_later` 的三重条件 `incinerate && status_previously_changed? && processed?`
   - `actionmailbox/app/jobs/action_mailbox/incineration_job.rb:18` — `set(wait: ActionMailbox.incinerate_after).perform_later`，`discard_on ActiveRecord::RecordNotFound`
   - `actionmailbox/app/models/action_mailbox/inbound_email/incineratable/incineration.rb:19` — `due?`：`updated_at < incinerate_after.ago.end_of_day`

6. 安全：认证只有两种，兜底只有一层 —— 这一层的入口就放弃了 CSRF：`ActionMailbox::BaseController`
   `skip_forgery_protection`，因为上游永远不会带你的 token；所以认证完全靠各 ingress 自己的 `before_action`，
   而框架只提供两种模式。第一种是 HTTP Basic：`authenticate_by_password` 用户名固定 `actionmailbox`，
   密码从 `Rails.application.credentials.dig(:action_mailbox, :ingress_password)` 或
   `RAILS_INBOUND_EMAIL_PASSWORD` 取，**密码为空直接 `raise ArgumentError`**（不是 401，是 500）——
   这是有意为之：没配密码不是"拒绝一次请求"而是"部署错了"。relay、postmark、sendgrid 三个都走这条。
   第二种是签名：Mailgun 用 `ActiveSupport::SecurityUtils.secure_compare` 比 HMAC-SHA256(timestamp + token)，
   之后再判 `Time.at(timestamp) >= 2.minutes.ago`（**先比签名后判时间**，所以重放窗口是 2 分钟，
   靠 timestamp 而不是 nonce 防重放，同一组 timestamp+token 在窗口内可以重放）；Mandrill 则是
   `X-Mandrill-Signature` 与 Base64(HMAC-SHA1(key, request.url + 排序扁平化后的 POST 参数)) 比，
   签的是**整个请求**而不只是邮件，所以任何参数被改动都会失败，但它也因此对 URL 的 scheme/host 敏感
   （反向代理改写了 host 就会全 401）。`ActionMailbox::Relayer` 的口令侧同样只有 Basic。
   最后一句关于附件的实话：`mail_ext` 不是附件扩展，它只是给 `Mail::Message` 补了 `recipients` / `*_addresses` /
   `from_source` 的 CRLF 规范化、以及 `Mail::Address` 的 `==` 与 `wrap`——附件根本不需要"支持"，它就是原文里的 MIME part，
   跟着整封 `source` 一起进了 blob，`mail.attachments` 是 Mail gem 解析出来的视图。（[已发布：入站邮件的安全](/posts/actionmailbox-ingress-security/)）
   - `actionmailbox/app/controllers/action_mailbox/base_controller.rb:6` — `skip_forgery_protection`：上游不带 CSRF token
   - `actionmailbox/app/controllers/action_mailbox/base_controller.rb:22` — `authenticate_by_password`：用户名固定 `actionmailbox`，密码为空 `raise ArgumentError`
   - `actionmailbox/app/controllers/action_mailbox/ingresses/mailgun/inbound_emails_controller.rb:97` — `secure_compare signature, expected_signature`，随后才是 `recent?`
   - `actionmailbox/app/controllers/action_mailbox/ingresses/mandrill/inbound_emails_controller.rb:82` — `request.url + request.POST.sort.flatten.join`：签的是整个 URL 加全部表单参数

7. 测试：三个工厂方法加一个 status 默认值 —— `ActionMailbox::TestHelper` 的入口有层次：最底层是
   `create_inbound_email_from_source(source, status: :processing)`，它其实就是 `create_and_extract_message_id!`
   加一个可覆盖的 status；`create_inbound_email_from_fixture` 只是 `file_fixture(name).read` 之后转发，
   所以 fixture 要放在 `test/fixtures/files/`；`create_inbound_email_from_mail` 用 `Mail.new(**options, &block)`
   现造一封，且**特意补了一行** `mail[:bcc].include_in_headers = true`——Mail gem 默认不把 Bcc 写进头，
   而 `recipients` 是从 `header[:bcc]` 读的，不补的话"发给 bcc 的邮件该进哪个 mailbox"根本测不出来。
   第二个层次是 `receive_inbound_email_from_*` 三个方法，它们都是 `create_...` 之后 `.tap(&:route)`，
   也就是把第 4 章的 Router 同步跑一遍，用来断言语义（"这封信应该进 ForwardsMailbox"）而不是断言异步行为。
   最值得注意的默认值在第 72 行那个 `status: :processing`：因为 `Routable` 的钩子是
   `after_create_commit :route_later, if: :pending?`，**测试里造出来的信默认不是 pending**，
   所以不会往队列里塞 `RoutingJob`——这是为了测试不依赖 Active Job 适配器，代价是你不主动
   `route`/`receive_...` 就永远等不到处理；想测"入库即入队"那条路，必须显式传 `status: :pending`。
   自己写 `ActionMailbox::TestCase` 时 `include ActionMailbox::TestHelper` 已经做好，直接继承即可。（[已发布：测试入站邮件](/posts/actionmailbox-testing/)）
   - `actionmailbox/lib/action_mailbox/test_helper.rb:9` — `create_inbound_email_from_fixture(fixture_name, status: :processing)`：`file_fixture(...).read` 后转发
   - `actionmailbox/lib/action_mailbox/test_helper.rb:63` — `create_inbound_email_from_mail`：`Mail.new` 加 `mail[:bcc].include_in_headers = true`
   - `actionmailbox/lib/action_mailbox/test_helper.rb:72` — `create_inbound_email_from_source`：唯一真正落库的方法，`status` 默认 `:processing`
   - `actionmailbox/lib/action_mailbox/test_case.rb:8` — `include ActionMailbox::TestHelper`，所以继承 `TestCase` 就有全部工厂方法

## 阅读顺序

**1 与 2 是一组，先读 1**。1 只讲"邮件怎么被掏出来"，读完你会以为这框架就是五个 controller；
2 才把那个统一出口摊开——原文进 blob、库里只有元数据、去重靠复合唯一索引。这两章一起读完，
"收信其实是一次文件上传 + 一次插入"这个事实才立得住；跳过 2 直接看路由，会以为 `InboundEmail` 里存着邮件正文。

**3 是全局最短也最关键的一章**，因为路由的输入不是参数而是"这封信的所有收件人"，
`recipients` 里那两个 X- 头正是第 1 章各家 controller `prepend` 的结果——1 和 3 隔了三章却必须对着看。
**4 依赖 3**：`RoutingJob` 只是把 `route` 搬进队列，Router 抛 `RoutingError` 之后 Active Job 怎么重试，
决定了你会不会看到同一封信被处理两次（`delivered!` 之后再进来的重试会撞上 `finished_processing?` 的判断）。

**5 一定要在 4 之后读**，因为它的触发条件全是 4 里那几个状态方法留下的痕迹：
`status_previously_changed?` 要有人改 status、`processed?` 要 `delivered!`/`failed!`/`bounced!` 之一被调过。
5 里那个 `end_of_day` 的边界是本章唯一"读代码才能知道"的事实，别用文档里的 30 天去推算保留期。
**6 可以随时插入**，它就是一层薄薄的 `before_action`，排查 401/404 时可以直接跳到
`ensure_configured`（404）与 `authenticate_by_password`（401/500）两处，其余五章都不用读。
**7 放最后**，因为它的价值在于把 2-4 的路径压成三行调用；但在还没搞清 status 默认值之前用测试助手，
很容易写出"邮件没被处理"的假 bug——先读 4 的 `if: :pending?`，再读 7 的 `status: :processing`，两处对上就通了。

要在自己的应用里对着看，不用写脚本，几行 console 输出即可确认配置与生命周期都落在预期位置
（`ActionMailbox.ingress` 与 `incinerate_after` 都是 `mattr_accessor`，`InboundEmail` 上是真 enum）：

```ruby
# bin/rails console
ActionMailbox.ingress                       # => :relay / :mailgun / ... / nil（nil 时所有 ingress 都 404）
ActionMailbox.incinerate, ActionMailbox.incinerate_after   # => true, 30 days
e = ActionMailbox::InboundEmail.last
[e.status, e.processed?, e.message_id, e.message_checksum] # 正文不在这行里：e.source 才是 raw_email.download
ActionMailbox::InboundEmail.create_and_extract_message_id!(e.source)  # 同一份原文再投一次 => nil（唯一索引吃掉）
```

如果打印出的 `status` 是 `processing` 而不是 `delivered`，说明 4 里的状态跟踪没跑完（多半是 `process` 抛了异常）；
如果最后一行不是 `nil`，那这封信的 Message-ID 与 checksum 和你以为的不一致，回去看 2 的 `extract_message_id` 与 `generate_missing_message_id`。

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（Rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `actionmailbox/config/routes.rb` | L4 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/config/routes.rb#L4) |
| `actionmailbox/app/controllers/action_mailbox/base_controller.rb` | L6、L12、L22 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/app/controllers/action_mailbox/base_controller.rb#L6) |
| `actionmailbox/app/controllers/action_mailbox/ingresses/mailgun/inbound_emails_controller.rb` | L55、L97 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/app/controllers/action_mailbox/ingresses/mailgun/inbound_emails_controller.rb#L55) |
| `actionmailbox/lib/action_mailbox/relayer.rb` | L58 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/lib/action_mailbox/relayer.rb#L58) |
| `actionmailbox/app/models/action_mailbox/inbound_email.rb` | L30、L31 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/app/models/action_mailbox/inbound_email.rb#L30) |
| `actionmailbox/app/models/action_mailbox/inbound_email/message_id.rb` | L16、L17 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/app/models/action_mailbox/inbound_email/message_id.rb#L16) |
| `actionmailbox/db/migrate/20180917164000_create_action_mailbox_tables.rb` | L10 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/db/migrate/20180917164000_create_action_mailbox_tables.rb#L10) |
| `actionmailbox/lib/action_mailbox/routing.rb` | L9 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/lib/action_mailbox/routing.rb#L9) |
| `actionmailbox/lib/action_mailbox/router.rb` | L25 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/lib/action_mailbox/router.rb#L25) |
| `actionmailbox/lib/action_mailbox/router/route.rb` | L16 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/lib/action_mailbox/router/route.rb#L16) |
| `actionmailbox/lib/action_mailbox/mail_ext/recipients.rb` | L6 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/lib/action_mailbox/mail_ext/recipients.rb#L6) |
| `actionmailbox/app/models/action_mailbox/inbound_email/routable.rb` | L12 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/app/models/action_mailbox/inbound_email/routable.rb#L12) |
| `actionmailbox/app/jobs/action_mailbox/routing_job.rb` | L10 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/app/jobs/action_mailbox/routing_job.rb#L10) |
| `actionmailbox/lib/action_mailbox/base.rb` | L83、L127 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/lib/action_mailbox/base.rb#L83) |
| `actionmailbox/app/models/action_mailbox/inbound_email/incineratable.rb` | L10 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/app/models/action_mailbox/inbound_email/incineratable.rb#L10) |
| `actionmailbox/app/jobs/action_mailbox/incineration_job.rb` | L18 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/app/jobs/action_mailbox/incineration_job.rb#L18) |
| `actionmailbox/app/models/action_mailbox/inbound_email/incineratable/incineration.rb` | L19 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/app/models/action_mailbox/inbound_email/incineratable/incineration.rb#L19) |
| `actionmailbox/app/controllers/action_mailbox/ingresses/mandrill/inbound_emails_controller.rb` | L82 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/app/controllers/action_mailbox/ingresses/mandrill/inbound_emails_controller.rb#L82) |
| `actionmailbox/lib/action_mailbox/test_helper.rb` | L9、L63、L72 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/lib/action_mailbox/test_helper.rb#L9) |
| `actionmailbox/lib/action_mailbox/test_case.rb` | L8 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionmailbox/lib/action_mailbox/test_case.rb#L8) |

<!-- source-index:end -->
