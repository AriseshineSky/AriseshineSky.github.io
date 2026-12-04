# 06 · 客户端：JavaScript 与 AJAX

**一句话：** 浏览器给了你一棵可读可改的 DOM 树和一套事件循环，JavaScript 的全部工作就是「监听事件、改这棵树、必要时去服务端取数据」，而这个语言的难点在于所有等待都必须是异步的。

> 教材：[第 6 章 Client-Side Development](https://cs169.org/fa26/assets/textbook/06-mobile-desktop-clients-javascript.pdf)（ESaaS 2nd ed.，beta 稿）
> 课程模块：[Module 6](https://cs169.org/fa26/modules/06/)
> 专栏：[UC Berkeley CS169](/learning/cs169/)

## TL;DR

- 这一章有一半不是关于 JavaScript：能靠语义 HTML 与 CSS 实现的手风琴、tooltip、轮播就不要写脚本，浏览器是经过千万工程师小时优化的原生代码。
- JavaScript 没有并发设施，事件处理器一旦阻塞，整个页面（包括滚动和输入）就卡死；promise 与 `async/await` 不是性能优化，而是「不阻塞」的唯一出路。
- `fetch` 立即返回一个 promise，`await` 只是把后续代码挂到它上面；忘了处理超时，promise 可能永远悬着，资源一直占着。
- AJAX 的响应可以是 JSON 也可以是一段 HTML partial：前者把渲染逻辑复制到客户端（违反 DRY），后者让 Rails 的视图继续当唯一渲染源。
- 判断要不要上 React/Vue，看应用是「任务型」还是「内容型」；任务型应用用服务端渲染加一点 JavaScript 就已经够快够顺。

## 1. 先问「能不能不写 JavaScript」

教材给这条原则起了个名字叫 DReW——Don't Reinvent the Wheel。真正该先回答的问题不是「X 框架比 Y 好吗」，而是「在网速从 10 Mbps 到 1 Gbps、屏幕从 6 寸到 30 寸、输入从触屏到语音的差异下，什么机制能让这个页面又稳又顺手」。答案往往是语义 HTML 加 CSS：`<section>`、`<nav>`、`<form>` 让读屏软件和 AI 代理能正确理解页面，CSS transition 与 popover 属性接管了大量过去必须靠脚本做的动效。

历史上浏览器各自为政，于是出现了 polyfill——用 JavaScript 补上浏览器没实现的标准特性（HTML5 Shiv 让老 IE 认识 `<section>`，es5-shim 补上 `Array.forEach`）。理解这一点就理解了前端框架的演化史：它们的活儿基本就是读 DOM、改 DOM、发请求，剩下的都是包装。

## 2. ECMAScript 的骨架

原始类型只有 String、Number（一律 64 位双精度）、Boolean、`undefined`（未赋值）、`null`（一个明确的值）、BigInt、Symbol。变量本身没有类型，指向的对象才有。

```javascript
let potatoReview = {
  potatoes: 5,
  reviewer: "armandofox",
  movie: { title: "Casablanca", release_date: "1942-11-26T07:00:00Z" }
};
potatoReview.movie.title          // => "Casablanca"
potatoReview['blah']              // => undefined
for (let attr in potatoReview.movie) {
  console.log(`${attr} is ${potatoReview.movie[attr]}`);
}
```

对象就是无序的键值集合，键是字符串，因此它可以嵌套成层级结构——JSON 的语法就是从这来的。区别在于 JSON 要求所有键都带引号，且值不能是函数，所以「每个 JSON 对象都是合法 JavaScript 对象」成立，反过来不成立。

`var`、`let`、`const` 的差别不只是风格：`var` 声明的变量对内层嵌套代码块可见且会提升，`let` 不会，`const` 只是禁止重新赋值（对象内容仍可变）。类在语法上跟 Ruby 很像，但底层是原型继承（prototypal inheritance），`class` 只是语法糖。`this` 的取值按场景分四种：实例方法里是调用者、事件处理器里是触发事件的 DOM 元素、独立函数里是全局对象 `window`、箭头函数里继承外层。

## 3. DOM 与事件：把页面当数据结构

浏览器把 HTML 解析成一棵树，`document` 就是这棵树的入口。定位元素用 `document.querySelector('#main div')`（CSS 选择器，返回第一个）或 `querySelectorAll`（返回 NodeList）；改样式改的是 `classList`（`add`/`remove`/`toggle`），不是内联 style，这样 CSS 仍然是唯一的外观来源。

```javascript
document.body.addEventListener("click", (e) => {
  e.preventDefault();          // 取消浏览器默认行为，例如链接触发的跳转
});
```

这行的用途是拦掉页面上所有链接的跳转。能这么写是因为两件事：一是事件**冒泡**——任何节点上的点击都会一路冒到 `body`；二是监听器先于浏览器默认行为执行，所以 `preventDefault()` 能取消它。`e.target` 告诉你真正被点的是谁，`stopPropagation()` 则阻止继续往上冒。监听 `change` 或 `input` 而不是 `mousedown`/`keydown`：用语音输入或用读屏软件的人根本不会产生后者。

脚本的加载方式要注意：`defer` 表示文档解析完再执行（DOM 已经就绪），`async` 表示下载完立刻执行（此时 DOM 可能还没建好），`type="module"` 隐含 defer。把 `<script>` 塞进 body 里、用 `onclick` 属性绑事件、用 `javascript:` 伪协议，都属于教材说的「街头 JavaScript」。

## 4. 闭包、promise、async：同一个故事的三个版本

JavaScript 只有一个线程，没有语言层面的线程或协程。所以网络请求不能「等」——一等，滚动、输入、动画全停。1998 年 IE5 的 `XmlHttpRequest` 给出的解法是拆分：调用立即返回，响应到了再回调。回调之所以能「记得」当时的变量，是因为函数是闭包，它把定义时的环境一起带走了。

```javascript
// 1) XHR：手工装配回调
const showMoviePopup = function (targetUrl) {
  const apiCall = new XMLHttpRequest();
  apiCall.onload = function () { updatePage(apiCall.responseText); };
  apiCall.open('GET', targetUrl);
  apiCall.send();                 // 立即返回
};

// 2) fetch + then：把回调装进 promise
fetch(targetUrl)
  .then((response) => response.text())
  .then((html) => { updatePage(html); })
  .then(() => showAnimation())
  .catch((err) => console.error(err));

// 3) async/await：让代码按时间顺序读
async function getReview(url) {
  const response = await fetch(url, { signal: AbortSignal.timeout(5000) });
  if (!response.ok) throw new Error(`Response status: ${response.status}`);
  return await response.json();   // 注意 body 也要 await
}
```

promise 是「一个还没算完的结果」的抽象，`then` 注册成功回调、第二个参数注册失败回调。`async` 让函数立刻返回一个 promise，`await` 把后面那段代码挂到 promise 上，等它落了再继续。所以 `await` 只能写在 `async` 函数里——调用者必须准备好接一个 promise。

两个坑值得单独记：`response.ok` 只说明状态码在 200–299，不说明内容对不对；`response.json()` 和 `text()` 都是异步的，因为拿到响应头时 body 可能还在路上。另外 promise 默认没有超时，服务器不响应就永远悬着，要用 `AbortSignal.timeout` 把超时变成一次 rejection。

## 5. AJAX：要 JSON 还是要一段 HTML

一次 async fetch 在服务端看来跟普通请求没区别。响应体最常用两种：JSON 对象，或一段 HTML partial。

```ruby
class ReviewsController < ApplicationController
  def review_for
    @review = Review.find(params[:review_id])
    # 路线 A：返回数据，前端自己渲染
    render json: @review.to_json(except: [:updated_at])
    # 路线 B：返回 partial，前端直接塞进 DOM
    # render partial: 'show_popover'
  end
end
```

路线 A 看着自然——JSON 就是序列化后的 JavaScript 对象，`response.json()` 一解析就能用。代价是渲染逻辑要在客户端重写一遍：Rails 已经有一份 view 模板，JavaScript 里再来一份，两份必然漂移，这就是教材说的「JSON for everything 导致不 DRY」。路线 B 把 Rails 的 partial 直接当响应体，前端只做 `container.innerHTML = html`，视图仍然只有一处定义，代价是客户端不能离线拼装、每次都要问服务端。教材的建议是：全页加载和异步取数用不同的路由，别指望靠 `Accept` 头去猜客户端想要什么。

## 6. 客户端架构：任务型还是内容型

|  | 任务型（电商、新闻、问答） | 内容型（文档、设计工具、社媒） |
|---|---|---|
| 服务端渲染 + 少量 JS | 最佳选择：加载快、复杂度低 | 可用，但交互会显得钝 |
| REST-less（JSON API + 客户端渲染） | 只在需要补 UX 时才值得 | 最佳选择：离线可用、交互顺滑 |
| 原生 App / PWA | 套一层 webview 往往够了 | 值得单独做一个原生 App |

任务型应用的用户会话短、交互都是表单按钮对话框，服务端渲染 HTML 就是最优解；内容型应用要长时间沉浸、要离线可用，才值得付客户端渲染的代价。走客户端渲染时有两条延伸路线：PWA 靠 manifest（列出所有资源，让设备缓存）+ service worker（跑在独立线程里，能拦截 `fetch`、在断网时返回缓存、还能收推送），从而接近原生体验；原生 App 则能拿到生物识别、NFC 等硬件能力，但升级掌握在用户手里，你还得为旧系统版本维护兼容。React 这类框架把 HTML 抽象成 JSX 和渲染函数，同一份源码可以编译成 Web 或原生——代价是构建流程复杂化。

## 7. 测试客户端代码

`@javascript` 标签能让 Cucumber 场景跑在无头浏览器里，真正执行 JavaScript、发 AJAX、改 DOM，happy path 和明显的 sad path 用它覆盖最省事。但单元级测试仍然需要专门工具，因为客户端出错是**静默**的：服务端会抛异常写日志，客户端往往只是「没反应」。

| RSpec / Ruby | Jasmine / JavaScript |
|---|---|
| `obj.mock('method')` | `spyOn(obj, 'method')` |
| `and_return(value)` | `and.returnValue(value)` |
| `and_raise(e)` | `and.throwError(e)` |
| `spec/models/movie_spec.rb` | `spec/javascripts/movie_popup_spec.js` |
| `rake spec` | `rake jasmine` 或 `rake jasmine:ci` |

结构上也是同一套：`describe` 收集一组 spec，`it` 描述单条行为，`beforeEach`/`afterEach` 做装配与清理，`expect(x).toEqual(y)` 做断言。DOM 相关代码需要预设页面元素，用 `setFixtures('<p class="foo">text</p>')` 或 `loadFixtures('file.html')`，等价于服务端测试里的 fixture 与 factory。

AJAX 的测法值得单独说：把它拆成两条互不依赖的用例。第一条只验证「事件发生后，是否向正确的 URL 发了正确的请求」，把请求本身 stub 掉；第二条直接构造一份假响应、调用回调，验证「拿到响应后 DOM 是否变成预期」。这样测试不依赖网络，也不会因为服务端数据变化而随机失败。

## 8. 构建工具：从模块到打包

ES6 之后一个文件可以是 module，只有标了 `export` 的东西对外可见，别的一律私有——这解决了「所有顶层变量都变全局」的老问题。依赖从 npm 装，浏览器原生也认识 module 语法，所以开发时可以直接逐个加载。

问题出在部署：每个 module 一个 HTTP 请求，模块之间还有依赖链，于是出现「瀑布」——A 等 C、C 等 D，请求一个接一个串行。HTTP/2 的多路复用能缓解并行开销，但治不了串行。所以要在构建期加一步打包：读出所有模块、删掉不可达的死代码（tree shaking）、按依赖顺序拼成少数几个文件。Vite 做的就是这件事，Rails 7 则用 `jsbundling-rails`/`cssbundling-rails` 把这一步接进资产管线（`javascript_include_tag` 在开发与生产的行为不同）。

再往上还有 TypeScript（加可选类型，编译期抓拼写错误和类型错配）和 React 的 JSX（要 Babel 转译）。它们都能提质量，代价是构建更慢、调试更绕、依赖更多。教材的判断是：应用越是任务型，「少写点 JavaScript、多用浏览器」越是正确答案。

## 常见坑

| 现象 | 原因 | 正确做法 |
|------|------|----------|
| 事件绑不上，控制台报 null | 脚本在 DOM 之前执行 | `<script defer>`，或 `DOMContentLoaded` 后再绑 |
| 点击链接整页跳走，`preventDefault` 无效 | 绑在了具体元素上却没拦住冒泡到 body 的那次默认行为 | 在冒泡路径上的祖先绑定，或直接绑到目标元素 |
| `await` 写在普通函数里报语法错 | 只有 `async` 函数内才有挂起上下文 | 把函数声明为 `async`，调用方按 promise 处理 |
| 请求永远不结束，页面卡住 | promise 没有超时，一直悬着 | `AbortSignal.timeout(...)` 配合 `catch` |
| 拿到的 `response.body` 是空流 | body 要 `await response.text()`/`.json()` 才有内容 | 记住 headers 先到、body 后到 |
| 两份渲染逻辑对不上 | 服务端 ERB 与前端模板各写一遍 | 让服务端返回 partial，前端只做插入 |
| 上线首屏变慢 | 几十个 module 各自发请求形成瀑布 | 构建期打包 + tree shaking |
| Ruby 习惯写成 `if (obj)` 判空 | JS 里 `0`、`''`、`NaN` 都是 falsy | 显式判 `=== null` / `typeof x === 'undefined'` |

## 自测

1. 为什么 `await` 只能出现在 `async` 函数体内？
   <details><summary>答案</summary>

   `await` 的语义是「把当前执行状态挂起，立刻把控制权还给事件循环」。要做到这一点，函数必须被声明成会返回 promise 的形式，调用方才不会以为拿到的是最终结果。`async` 就是给函数的这个承诺。

   </details>

2. 用 JSON 响应做 AJAX，为什么说是「不 DRY」？
   <details><summary>答案</summary>

   服务端已经有 ERB 模板负责把模型渲染成 HTML，改用 JSON 后，同样的渲染逻辑要用 JavaScript 在客户端再写一遍。两份实现会随时间漂移，产生只在某条路径上出现的 bug；返回 HTML partial 则让视图只有一处定义。

   </details>

3. 每条 AJAX 交互为什么最好拆成两个测试用例？
   <details><summary>答案</summary>

   一个交互包含「发请求」和「处理响应」两段独立逻辑。把请求 stub 掉只验参数和 URL 是否正确，再单独喂一份假响应验证 DOM 更新，测试就不依赖网络和服务端数据，失败点也更明确。

   </details>

4. 既然 HTTP/2 能多路复用，为什么还需要打包？
   <details><summary>答案</summary>

   多路复用解决的是并行开销，解决不了串行依赖造成的瀑布：模块 A 依赖 C、C 依赖 D 时，浏览器必须先知道 A 才能发现 C。打包在构建期就把顺序算好、死代码删掉，一次请求拿到全部内容。

   </details>

## 延伸

- 教材 §6.2 语言基础、§6.4 闭包与 async、§6.5 AJAX、§6.6 客户端架构、§6.7 测试、§6.8 构建工具
- [MDN JavaScript 指南](https://developer.mozilla.org/en-US/docs/Web/JavaScript)、[Jasmine 文档](https://jasmine.github.io/)
- 站内 [Ruby 源码研究](/learning/ruby/)：第 06 篇讲 VM 的栈与对象，对照着看更容易理解为什么 JavaScript 的「单线程 + 事件循环」是一种取舍而不是缺陷
