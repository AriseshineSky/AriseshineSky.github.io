# 03 · 从 HTTP 到 REST：SaaS 的接口长什么样

**一句话：** 这一章把"SaaS 之间怎么说话"拆开：客户端与服务端分工、HTTP 方法与 URI 组成 route、以及用 resource + CRUDI 这套 REST 约定把动词从路径里赶出去，最后落到 JSON 与状态码。

> 教材：[第 3 章 SaaS Application Architecture: Microservices, APIs, and REST](https://cs169.org/fa26/assets/textbook/03-saas-application-architecture.pdf)（ESaaS 2nd ed.）
> 课程模块：[Module 3](https://cs169.org/fa26/modules/03/)
> 专栏：[UC Berkeley CS169](/learning/cs169/)

## TL;DR

- 一个 HTTP route 是"方法 + URI"的二元组：`GET /movies/3` 和 `DELETE /movies/3` 是两条不同的路由，语义完全不同。
- HTTP 是无状态的，所以"登录态"从来不是协议给的，而是 cookie 这类应用层机制补出来的抽象。
- SOA 的核心约束是：子系统之间只能通过接口访问数据，不能直接读对方的库——这条约束才让"小团队各自演进"成立。
- REST 之所以赢，不是因为它更"正确"，而是因为它简单、贴合 HTTP、没有授权限制（SOAP/CORBA 那批都输了）。
- 最容易犯的错是按页面和用户动作设计 API，而不是按资源设计；前者会在"用户离开再回来"这类场景立刻露馅。

## 1. 客户端与服务端：两种专业化

每次你打开浏览器访问站点，或用一个天气 App 拉预报，你都在用 SaaS client 向 SaaS server 发请求。客户端专精于"让人和信息交互"，服务端专精于"同时高效地服务大量客户端"。

同一个 Google Maps，桌面浏览器、手机浏览器、原生 App 是三个不同客户端，界面和交互各不相同，但背后是同一个服务。这提醒我们：客户端的不同不构成服务端的复制理由。

"服务器"在物理上通常是一堆机器上的多个软件组件，但对客户端而言它只是**一个逻辑实体**——客户端不需要知道部署拓扑，也不需要知道请求最终落在哪台机器上。开发时你在自己电脑上跑一个 mini-server 就够，从客户端看它和云端上千台机器组成的服务没有区别。

对照 peer-to-peer（BitTorrent）：每个节点既是客户端又是服务端，灵活，但很难针对任一角色做到极致。client-server 因此成为本书第一个 design pattern——它把"会变的东西"（具体实现）和"不变的东西"（关注点分离）分开。

## 2. TCP/IP 是管道，HTTP 才是语法

TCP/IP 提供一条双向、有序的字节流，像打电话：双方能同时说和听，说出的字符串保证原样到达。它不关心谁是服务端，也不限制你传什么——那些规则由上层协议决定，Web 上就是 HTTP。

定位靠两样东西：IP 地址（四段十进制，如 128.32.244.172）和端口（1–65535）。DNS 负责把 `www.eecs.berkeley.edu` 翻译成 IP；`localhost` 恒等于 `127.0.0.1`，这就是你能在本机开发测试的原因。端口用来区分同一台机器上的不同程序：HTTP 默认 80，HTTPS 默认 443，Rails 开发服务器用 3000。

如果目标端口上没有进程在监听，客户端会立刻失败，浏览器显示 "This site can't be reached" 或 "Connection refused"。这条错误几乎总是"服务没起来"或"端口不对"，而不是网络问题。

## 3. 一次请求的形状

HTTP 很简单，因为它只有两个特征：请求-响应、无状态。请求由 route、若干 header、可选 body 组成；响应由协议版本、三位状态码、header、空行、payload 组成。

```http
GET /movies/3 HTTP/1.1
Host: localhost:3000
Accept: application/json
```

```http
HTTP/1.1 200 OK
Content-Type: application/json

{"id":3,"title":"2001: A Space Odyssey","year":1968}
```

URI 可以拆成 scheme、host、port、path、query string、fragment。`?q=cloud&lang=en` 是键值对，用 `&` 或 `;` 分隔。**方法 + URI 才构成 route**：浏览器地址栏输入只发 GET；提交表单可能发 GET 或 POST（取决于页面怎么写）；浏览器基本不会自己发 PUT/PATCH/DELETE，那要靠 JavaScript 或命令行工具。

无状态意味着每个请求都和之前无关。那登录态从哪来？cookie：服务端第一次响应时下发 `Set-Cookie:`，客户端此后每次请求都带 `Cookie:` 回去。它像存衣牌——应该防篡改、对客户端不可解释，但只要出示就能证明身份。协议因此简单了，应用反而更复杂，好在 Rails 这类框架把大部分复杂度挡掉了。

## 4. 从静态页面到 SOA

1990 年的 Web 服务器只发静态文件。1995 年 SaaS 出现后，服务器开始现跑程序、现场生成 HTML。AJAX 是转折点：页面里的 JavaScript 可以发请求，服务端返回的不是 HTML 而是数据（XML 或 JSON），页面局部更新。从此客户端不再只是"渲染引擎"，而是在**远程调用函数**。

这个视角一换，就有了 SOA：把站点看成一组可组合的独立服务。Amazon 在 2002 年由 Bezos 下过一道著名的内部命令，教材转述大意为——

> 所有子系统必须只通过服务接口暴露数据与功能；任何子系统不得直接访问别人"拥有"的数据；每个接口都要设计成将来可以开放给外部开发者。

对比一下两种结构：silo 版本里，reviews 子系统可以直接读 users 表；SOA 版本里，reviews 想更新用户信息，只能调用 User Profile Service 提供的操作，如果没这个操作，就得去和对方团队谈。**约束带来的是边界，边界带来的是独立演进。**

microservice 是这条路的极端形式。教材采用的定义是："一个可独立部署、范围有界、通过消息通信实现互操作的组件。" 关键不是"小"，而是"独立部署"——共享数据库的系统无论代码怎么切，都不算 micro。Twitter 2013 年把内部戏称 "the MonoRail" 的单体 Rails 应用拆成大量微服务（多为 Java/Scala/Clojure），就是典型样本。

| SOA 的收益 | 对应的代价 |
|------------|------------|
| 复用：别人能重组你的服务，各服务可选最合适的语言 | 性能：每次调用都要穿一层网络栈 |
| 好测：一个服务只做一件事 | 部分失败：有的服务挂了、有的还活着，依赖管理变难 |
| 对 Agile 友好：小团队建小服务，拼成大系统 | 工作量：每个服务都要设计并维护接口 |
| "you build it, you run it" | 团队必须同时懂开发与运维（dev/ops） |

## 5. REST：把动词赶出 URI

API 是"调用方与被调方之间的契约"。问题在于 HTTP 并没有规定"怎么命名远程函数""怎么传参数"——它本来不是为此设计的。2000 年 Fielding 在博士论文里提出 REST，作为一套**设计立场**（不是标准）：把应用操作的实体建模成 resource，让每个请求自带足够信息，指明"对哪个资源、做什么操作"。

判断一个 API 是否 RESTful，只要回答三个问题：主要影响哪个资源？执行什么操作、可能结果与副作用是什么？还需要哪些数据、怎么传？

比如"给《2001: A Space Odyssey》写一条影评"：资源是这条新影评；操作是创建，成功则产生一条新记录，失败（未授权、库里满了、该片不允许再评）则无副作用；额外数据是电影标识，通常放在 URI path 或 query 里。

纯 REST 对每种资源定义最多五个操作，合称 CRUDI：Create、Read、Update、Delete、Index（列表，可带过滤）。每个资源有唯一 ID，作为永久句柄，删除后也不复用。有副作用的用 POST/PUT/PATCH/DELETE，无副作用的用 GET。

RESTful 与非 RESTful 的差别，本质是"请求是否自包含"：

| 步骤 | 非 RESTful | RESTful |
|------|------------|---------|
| 登录 | `POST /login/dave` | `POST /login/dave` |
| 欢迎页 | `GET /welcome` | `GET /user/301/welcome` |
| 加购 | `POST /add/427` | `POST /user/301/add/427` |
| 看购物车 | `GET /cart` | `GET /user/301/cart` |
| 结账 | `POST /checkout` | `POST /user/301/checkout` |

右边每一行都带上了 user 301 这个事实，所以第三方客户端可以直接跳到第 4 步；左边必须先把 1–3 步"演"一遍，因为信息藏在会话里。

Rails 把这件事做成了一行声明（第 4 章展开）：

```ruby
# config/routes.rb
resources :movies do
  resources :reviews, only: [:index, :create]
end
# => GET/POST /movies、GET/PATCH/PUT/DELETE /movies/:id
# => GET/POST /movies/:movie_id/reviews
# （另有 new/edit 两条只用于返回表单页的 GET 路由，此处略）
```

路径结构本身还携带了关系信息：`GET /movies/35/reviews` 一眼能看出"一部电影有多条影评"。

## 6. JSON、curl 与状态码

参数有三个去处：URI（少量简单值，GET 的典型）、request body（复杂数据或 POST/PUT）、header（少数专用场景，如 `Content-Type: application/json`）。

body 的通用格式是 JSON：key 必须是双引号字符串，value 可以是标量、数组或嵌套对象。它和 JavaScript 对象字面量像但不完全一样，而且实际传输通常没有空白，所以调试时常用 `json_pp` 或 JSONView 还原缩进。

认证几乎每个 API 都要：最常见的是 API key，放在 URI 参数或 `Authorization:` header 里，通常还有每日调用上限。

```bash
export BASE=https://api.themoviedb.org/3
export KEY="my API key here"
# guest session 由 /authentication/guest_session/new 创建，取回后放进 SESSION
export SESSION="<guest session id>"

# 按关键词搜电影
curl "$BASE/search/movie?api_key=$KEY&query=Batman+Returns" | json_pp

# 提交评分：数据放在 body，类型由 header 声明
echo '{"rating": 6.5}' > myrating.json
curl -X POST -H "Content-Type: application/json" -d @myrating.json \
  "$BASE/movie/364/rating?api_key=$KEY&guest_session_id=$SESSION"
```

出错靠状态码分类：2xx 成功（`200 OK` 用于 GET，`201 Created` 用于创建类 POST）；3xx 需要客户端再动作（重定向）；4xx 是请求本身有问题（`400` 格式错、`401` 未授权、`402` 需付费）；5xx 是服务端基础设施出问题，连解释都给不出来。非 2xx 时响应体通常带一个 `message` 或 `error` 字段说明原因。

## 7. 四个想当然

- **"拆成微服务就降低了复杂度"**：复杂度只是被分布到服务之间的交互上。协调方式要么是 orchestration（上层编排、逻辑集中在组合层），要么是 choreography（服务之间自行协作、无中心）；不管哪种，模块边界仍要人想清楚。
- **"发布了 API 就是 RESTful"**：发布只代表允许外部调用，能否被采用取决于 API 好不好懂。REST 不是唯一好设计，但按它走能避开一批已知的坏设计。
- **"我没发 API，客户端就调不了"**：公开站点天然有 de facto API，客户端可以去爬 HTML（HTML scraping），只是脆得一碰就碎。
- **"按页面和用户动作设计就够了"**：于是你会写出"当前在第几步"的逻辑，然后被三个问题问住——用户离开再回来，购物车怎么保证没变？放弃支付后，什么时候删订单？支付失败，能不能只重试这一步？按资源思考才会逼你回答这些。

## 常见坑

| 现象 | 原因 | 正确做法 |
|------|------|----------|
| 用 GET 做删除，被爬虫/预取误触发 | 忽略了 GET 必须无副作用 | 有副作用的操作一律用 POST/PUT/PATCH/DELETE |
| 客户端拿到 400 却以为是"没权限" | 400 是格式错误，401 才是未授权 | 先校验请求体与参数名，再看认证 |
| 接口上线后无法改字段名 | 内部表示泄漏进了 API | 只暴露稳定契约，表示层可在内部替换 |
| 分页拿全量，接口越来越慢 | Index 返回了完整对象而非 ID | 列表默认轻量，详情按 ID 再取 |
| 服务拆分后链路超时成倍增加 | 一次请求扇出成多次网络调用 | 合并高频调用，明确超时与降级策略 |

## 自测

1. 为什么 `POST /movies/35` 和 `PUT /movies/35` 都能算"更新电影"，而 `GET /movies/35` 不行？
   <details><summary>答案</summary>

   三者 URI 相同、方法不同，因此是三条不同 route。GET 的语义是"取一份副本、不改变状态"，用它做更新会让缓存、代理、爬虫和预取都变成隐患。POST/PUT 有副作用，才适合更新。

   </details>

2. TMDb 的 base URI 里带 `/4/`，这个设计解决了什么问题？
   <details><summary>答案</summary>

   它把 API 版本放进 URI，于是服务端可以在推出不兼容变更时并行维护 v3 与 v4，老客户端继续工作。版本号在这里承担的是"兼容性隔离"，不是"文档编号"。

   </details>

3. 团队把单体拆成 12 个微服务，随后发现"下单失败"要查 6 个服务的日志。用这一章的概念解释。
   <details><summary>答案</summary>

   这是 SOA 的固有代价：部分失败。单体要么整体可用要么整体不可用，而微服务里某些服务失败、某些还在工作，故障是局部的、跨进程的。要么用 orchestration 把逻辑收到组合层并统一超时/降级，要么建立贯穿请求的追踪与关联 ID。

   </details>

4. 一个 API 的 `GET /movies/35/reviews` 直接返回了每条影评的全文，什么情况下这是坏设计？
   <details><summary>答案</summary>

   当一部电影有上千条影评、而客户端通常只需要挑几条看详情时，响应体会大到不可用。更纯的做法是 Index 只返回 ID 列表，再按 ID 取详情；是否返回内容取决于真实用例，而不是"顺手多给点"。

   </details>

## 延伸

- 教材 §3.2、§3.5、§3.6：HTTP route 的组成、CRUDI 与 JSON 请求的完整示例
- 教材 §3.8 Fallacies and Pitfalls，四条谬误的完整论述
- TMDb API 文档（教材指定的练习对象）：<https://developers.themoviedb.org/3/>
- MDN HTTP 概览：<https://developer.mozilla.org/en-US/docs/Web/HTTP>
- GitLab REST API（同样的 resource + 状态码约定）：<https://docs.gitlab.com/ee/api/rest/>
