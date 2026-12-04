# 12 · DevOps：上线之后才开始的那些事

**一句话：** 这一章讲三件上线后才暴露的事——快不快（延迟、吞吐、Apdex）、怎么发（自动化部署、环境一致性、feature flag 与回滚）、会不会被人打穿（注入、XSS、CSRF、越权、密钥），并给出一个共同前提：不测量就没有优化。

> 教材：[第 12 章 Dev/Ops: Deployment, Performance, Reliability, and Practical Security](https://cs169.org/fa26/assets/textbook/12-devops.pdf)（ESaaS 2nd ed.）
> 课程模块：[Module 12](https://cs169.org/fa26/modules/12/)
> 专栏：[UC Berkeley CS169](/learning/cs169/)

## TL;DR

- 部署那一刻应用的行为就变了：有真实用户、有恶意流量、有开发环境里不存在的数据库与配置差异。
- 三层架构能水平扩展的前提是 shared-nothing，而数据库恰恰不是——所以性能优化的重心几乎总是"减少对数据库的请求"。
- 平均响应时间会骗人：10% 的请求慢到 850ms，平均值仍可能低于阈值；SLO 看分位数，Apdex 用一个 0–1 的分数替你说清"多少用户满意"。
- 需要停机才能做的迁移，等于把可用性押在一次操作上；feature flag 把一次大爆炸拆成若干步，每步都能单独回滚。
- Rails 默认挡住了大部分注入与 XSS，但 CSRF、越权调用、把敏感数据存下来这三件事仍然要你自己负责。

## 1. 从"能跑"到"能扛"

部署之前，应用只面对你和测试；部署之后，它面对的是真实用户的输入、突然的流量、以及扫描器。教材列了七个操作指标：响应性、发布管理、可用性、可扩展性、隐私、认证、数据完整性——前三个合称 performance stability，后三个是 security。它们都不是"做完一次就结束"的任务，而是每个迭代都要复查的系统属性。

用 PaaS（如 Heroku）的价值在于把这些指标里的基础设施部分外包出去：它跑在 IaaS 之上，替你管进程重启、滚动重启、部分水平扩展。但 PaaS 帮不到应用层：一个 N+1 查询、一次全表扫描、一个把整页 HTML 渲染十遍的视图，换成再贵的实例也救不回来。教材的目标很务实——让你的应用在 PaaS 友好区间里待得尽量久。

开发与生产的不一致（development–production parity）是事故的常见来源：SQLite 与 PostgreSQL 的差异、没写进 Gemfile 的 gem、手改过而没写进 migration 的 schema。处理原则只有一条：能在文件里描述的东西，就不要靠手工操作。

## 2. 三层架构：能加机器的只有两层

presentation tier 是 Web 服务器，负责静态资源和转发；logic tier 是应用服务器（Rack、Unicorn、Puma）跑你的 Rails 代码；persistence tier 是数据库。三层的边界在本地开发时也存在——`rails server` 加 SQLite 就是三层挤在一台机器上。

关键在于 HTTP 是无状态的，所以 presentation 与 logic 两层可以 shared-nothing：任何一台机器都能处理任何请求，加机器就等于扩容。数据库不行。主从复制只能分摊读，写仍然落在主库；分片要做应用层改造。Heroku 创始人 Adam Wiggins 的说法很直白：SQL 数据库本质上不可水平扩展，没有魔法粉尘。这就是为什么第 6、7 节比"多买几台服务器"重要得多。

| 层 | 典型组件 | 能否靠加机器扩容 | 主要瓶颈 |
|----|----------|------------------|----------|
| Presentation | Nginx / Apache / Heroku 路由 | 能，shared-nothing | 带宽、TLS 握手 |
| Logic | Rack / Puma / Unicorn | 能，shared-nothing | 单请求耗时、线程数 |
| Persistence | PostgreSQL / MySQL | 很难 | 每秒查询数、写放大 |

## 3. 响应性：延迟、吞吐与 Apdex

响应性由两部分组成：延迟（latency）是开始收到内容的时间，吞吐（throughput）是内容全部送完的时间。宽带时代，延迟比吞吐更决定体验——这也是 CDN、DNS、TCP 握手这些"应用之外"的因素影响巨大的原因。

人对延迟有三个经典阈值：100ms 内感觉是即时的；1s 内还能感知因果关系，但已经觉得卡；超过 8s 注意力就飘走了。所以"越快越好"并不完全成立，快过 100ms 的优化对感知没有回报。

平均值是最容易骗人的指标。教材的例子：10 次请求里 8 次 100ms、1 次 250ms、1 次 850ms，平均 190ms，看着达标；但有 20% 的请求体验很差。两种正确度量：

- SLO（service level objective）：分位数 + 时间窗口，例如"任意 5 分钟窗口内 95% 的请求延迟低于 100ms"。SLA 则是带赔付条款的合同，SLO 是内部目标。
- Apdex：给定阈值 T，T 内算满意，T 到 4T 算可容忍，超过算不满意，得分 =（满意数 + 0.5×可容忍数）/ 总数。上例 T=200ms 时是 (8 + 0.5×1)/10 = 0.85。

可用性用"几个九"表达：三个九是每月约 43 分钟不可用，五个九是每年 5 分钟，后者基本只有电话网能做到。提升可用性有两条路：减少故障，或更快恢复。代码这侧能做的是防御性编程——校验输入范围与类型、捕获异常；资源泄漏这类"跑久了才炸"的问题，靠软件回春（software rejuvenation）：进程老化到一定程度就主动退出，由新进程接替。PaaS 的滚动重启就是这个思路，配套手段是 n+1 过载预留。

## 4. 发布：自动、可回滚、可分段

Agile 的目标是让部署变成"非事件"：一条命令完成，中途失败能干净退出，且不改变正在服务的版本。判断标准很土但很准——假设生产上的每个操作第一次都会失败，你要能重跑一次脚本，而不是重放十步手工操作。

真正麻烦的是代码与 schema 同时变。改名 `name` 为 `first_name` + `last_name` 时，先改代码会找不到列，先改 schema 会让旧代码报错；停机迁移在几十万行上可能跑几十分钟。feature flag 把这件事拆成可回滚的多步：

```ruby
# 第 1 步：只加列，加一个迁移标记；旧代码继续读写 name
class AddNamesToMoviegoers < ActiveRecord::Migration[7.1]
  def change
    add_column :moviegoers, :first_name, :string
    add_column :moviegoers, :last_name, :string
    add_column :moviegoers, :names_migrated, :boolean, default: false
  end
end

# 第 2 步：读写两条路径都实现，由开关决定走哪条；开关存在数据库里，可运行中切换
class Moviegoer < ApplicationRecord
  before_save :backfill_names, if: -> { FeatureFlag.on?(:split_names) }
end
```

顺序是：加列 → 部署双路径代码 → 打开开关（记录被逐条迁移）→ 部署只留新路径的版本 → 迁移删除旧列。每一步都是非破坏的，中途出问题就关开关，回到上一版行为。同一机制还能做灰度（preflight）、A/B 测试、以及"代码全上了但界面先藏起来"。

## 5. 监控：内部看归因，外部看真相

监控分三个维度：主动还是被动（有没有外部探针在定时打请求）、内部还是外部（能不能 hook 进应用代码）、看性能还是看用户行为。内部监控能告诉你时间花在 controller、model、数据库还是视图渲染上；外部监控（Pingdom 这类）只能看到"从外面看很慢"，但正因为如此，它能发现应用之外的故障。

APM（application performance monitoring）关注的是直接影响业务的 KPI，例如"加入购物车"的耗时、搜索前 5 条被点中的比例。CPU 使用率虽然重要，但它不直接说明用户体验。工具层面，New Relic 用 Rails 的元编程能力无侵入地采集 controller 与 SQL 的耗时；`httperf` 可以对 staging 压测，逐步加并发直到某个资源成为瓶颈；更细的排查用请求追踪（request tracing），给一个请求在每个组件打时间戳。

监控也是性能优化的前提。教材专门点名一个反模式：应用慢就加 Web 服务器。如果瓶颈是缺索引或 N+1，加机器只会同时压垮数据库。

## 6. 缓存：命名与过期才是难点

缓存只有两个真问题：怎么命名（保证只有完全相同的计算才命中），什么时候过期（依赖变了要能失效）。Rails 提供五层，越靠近用户越省事：浏览器缓存、页面缓存（绕过 Rails）、action 缓存（跑 filter 但不再渲染）、fragment 缓存（缓存视图片段）、以及数据库自身的查询缓存。

```erb
<%# app/views/movies/_movie.html.erb：把一行包进 cache，键默认是 movies/23 %>
<% cache(movie) do %>
  <div class="row">
    <span><%= link_to movie.title, movie_path(movie) %></span>
    <span><%= movie.rating %></span>
  </div>
<% end %>
```

带 `updated_at` 列的 ActiveRecord 对象会自动带上版本，行更新后键就变了；没有这个列时，就得靠 sweeper 显式过期。教材给的实测数字很能说明量级：同一条查询无缓存 449ms，action 缓存 57ms（8 倍），页面缓存 21ms（21 倍）。fragment 缓存还有个容易忽略的收益——Rails 的查询是惰性的，`@top_5 = Movie.joins(...)` 只构造关系对象，视图里的 `each` 才真正发 SQL；如果 fragment 命中，`each` 根本不执行，数据库一次都没被打到。

## 7. 数据库：N+1 与索引

两个最常见的"虐待数据库"方式，都和 association 有关。

```ruby
# 反例：外层 1 次查询，循环里每人再查一次 movies，共 n+1 次
@fans = Moviegoer.where("zip = ?", code)
# 视图里 @fans.each { |f| f.movies.each { ... } }

# 正解：一次预加载，把 n 次小查询合成 1 次
@fans = Moviegoer.where("zip = ?", code).includes(:movies)
```

反过来，预加载了却不用同样是浪费——`includes(:movies)` 之后视图只打印 `fan.name`，那一次额外的查询就白花了。`bullet` gem 能同时检测这两种问题。

第二种是全表扫描：`where("zip = ?", code)` 在没有索引时是 O(n)，表越大越慢。索引是数据库额外维护的散列结构，把按该列的查找变成常数时间。经验规则是给所有外键列、以及高频查询里出现在 `where` 中的列建索引：

```ruby
class AddEmailIndexToMoviegoers < ActiveRecord::Migration[7.1]
  def change
    add_index :moviegoers, :email, unique: true  # unique 是承诺，需配 uniqueness 校验
    add_index :moviegoers, :zip
  end
end
```

索引不是免费的：占空间，且每次写入都要更新。教材的实测里，20 万条评论下读 100 条，无索引 5.28s、有外键索引 0.65s（8 倍）；而建 1000 条记录只慢了约 17%。读写比悬殊的 SaaS 应用，这笔交易几乎总是划算的。要看数据库到底用了哪个索引，用 `EXPLAIN`；Rails 开发模式下慢查询会自动 EXPLAIN 写进日志。

## 8. 安全：三条原则与六类攻击

三条原则比任何清单都耐用：最小权限（least privilege，进程只拿完成任务所需的权限）、失效即拒绝（fail-safe defaults，没显式授权就是拒绝，strong parameters 就是它的实现）、心理可接受（psychological acceptability，安全机制不能让应用更难用，否则用户会绕过它）。

| 攻击 | 原理 | Rails 侧防御 |
|------|------|--------------|
| 窃听 | 明文 HTTP 被中间人读取 | 装证书、`config.force_ssl = true` 全站跳 HTTPS |
| CSRF | 借用户已登录的 cookie 发跨站请求 | `csrf_meta_tags` + `protect_from_forgery`；GET 不得有副作用 |
| SQL 注入 | 用户输入被拼进 SQL 字符串 | 占位符 `where("name = ?", params[:title])`，不要字符串插值 |
| XSS | 用户输入被当成 HTML/JS 执行 | ERB 默认转义；`raw`/`html_safe` 前必须自己消毒 |
| 点击劫持 | 用透明 iframe 骗点击 | `X-Frame-Options: SAMEORIGIN`（Rails 4+ 默认） |
| 自伤式 DoS | 让服务器做昂贵操作 | 昂贵任务丢给后台 worker；上传交给 S3 这类外部服务 |

几个容易误解的点。HTTPS 只保证传输隐私与服务端身份，既挡不住 CSRF 也挡不住注入——两者都与信道无关。CSRF 也不能靠检查 `Referer` 挡，那个头可以伪造。控制器里不是 action 目标的方法应该 `protected`，再用 `rake routes` 确认没有通配路由把私有方法暴露成端点。

数据本身也要管：密码不要明文存，优先用第三方认证；信用卡号连"经手"都不要，PCI 审计每年成本数万美元级别，交给 Stripe/PayPal。密钥走环境变量，不要进仓库；敏感数据可用 PaaS 的 encryption at rest，或自己用 AES-128 加密。教材最后提醒：公开部署就等于成为目标，攻击者未必冲你的数据，可能只是拿你的站当跳板。

## 9. Plan-and-Document 视角

P&D 把性能当作非功能需求写进 SRS，再在验收测试里验证；发布是重大事件（属于配置管理），包含代码、配置、数据与文档。可靠性靠冗余——不留单点故障，但冗余很贵，得跟客户谈"到底要多可靠"。

这里有个很好用的公式：不可用率 ≈ MTTR / MTBF。提升可用性既可以拉长平均无故障时间（MTBF），也可以缩短平均修复时间（MTTR）。MTBF 要观察很久才知道有没有改善，MTTR 可以直接"崩一台看多久恢复"，所以后者往往性价比更高。安全则不同：可靠性可以按概率算，安全面对的是会主动找角落的对手，所以要用 tiger team 做渗透测试，把防御前移到开发流程里——即 DevSecOps，包括依赖漏洞自动扫描（GitHub Dependabot）与安全相关的自动化测试。

## 常见坑

| 现象 | 原因 | 正确做法 |
|------|------|----------|
| 本地一切正常，上线 500 | 环境差异：gem 没进 Gemfile、手改过 schema | 依赖与迁移全部写进文件，禁止手工改生产库 |
| 压测时加机器反而更慢 | 瓶颈在数据库 | 先查 N+1 与索引，再谈扩容 |
| 缓存上线后用户看到旧数据 | 命名冲突或 sweeper 漏了失效条件 | 缓存键带版本/`updated_at`，为失效逻辑写测试 |
| 功能要下线只能 revert | 代码已合进 main | 用 feature flag 控制入口，保留随时关掉的能力 |
| 迁移脚本跑了 40 分钟，站点全挂 | 停机式大迁移 | 分步迁移（加列→双写→回填→删列） |
| 加了 `includes` 反而变慢 | 预加载了视图里用不到的数据 | 只预加载真正会遍历的关联，用 bullet 检查 |
| 以为上了 HTTPS 就安全 | 混淆传输安全与应用层漏洞 | CSRF token、参数化查询、输出转义逐项检查 |

## 自测

1. 站点平均响应 190ms，SLO 要求 200ms 以内，能不能说达标？
   <details><summary>答案</summary>

   不能。平均值会掩盖长尾：如果 20% 的请求在 250ms 以上，这部分用户的体验已经不合格。SLO 应该写成"95% 的请求在 100ms 内"这类分位数表述；用 Apdex 的话本例是 0.85，说明还有明显改进空间。

   </details>

2. 为什么页面缓存能绕过 Rails，而 action 缓存不能完全绕过？
   <details><summary>答案</summary>

   页面缓存由 presentation tier 直接返回整页 HTML，请求根本到不了应用；action 缓存是应用层的 before-filter，仍要执行 filter（例如认证），只是跳过 action 与视图渲染。因此需要登录的页面不能页面缓存，只能 action 缓存。

   </details>

3. 加了 `includes(:movies)` 之后页面反而更慢，可能是什么原因？
   <details><summary>答案</summary>

   预加载了但没用到——视图只访问了 `fan.name`，那次额外的联表查询就纯属浪费。预加载要匹配实际遍历的关联；用 bullet gem 可以同时发现"该预加载"和"预加载了不用"两种情况。

   </details>

4. 站点已全站 HTTPS，还需要防 CSRF 吗？
   <details><summary>答案</summary>

   需要。CSRF 利用的是浏览器会自动带上目标站点的 cookie，与信道是否加密无关。防御靠两件事：GET 请求不产生副作用，以及表单携带 session 绑定的随机 token 并在服务端校验。

   </details>

## 延伸

- 教材 §12.6–12.7 的 Figure 12.4（多层缓存）与 Figure 12.10（索引收益实测）
- 教材 §12.11 Fallacies and Pitfalls：为什么"我们有防火墙"不是安全论证
- Michael Nygard《Release It!》关于超时、熔断与"意外的成功"的章节
