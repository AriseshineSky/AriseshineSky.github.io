---
title: "Turbo Drive 源码：一个 Visit 状态机、十个观察者和一块 10 格的缓存"
date: 2026-12-12 21:30:00 -0600
categories: [hotwire-source, turbo]
tags: [hotwire, turbo, javascript, dom, history-api, custom-elements, source-reading]
description: >-
  Turbo 8.0.23 的 src/ 去掉测试是 6034 行纯 JS。Drive 的部分能讲清四件事：
  点击怎么被截获（捕获+冒泡双阶段）、Visit 的五个状态、为什么渲染要等一个 requestAnimationFrame、
  以及快照缓存为什么只有 10 格、clone 时为什么要清空密码框。
---

> 本栏目第 2 篇 · 素材：`hotwired/turbo` v8.0.23（commit `13fc0db0d017d7313ed0cb4729ce9729c2686cef`），JavaScript（无 TypeScript），`src/` 去掉测试 6034 行 / 61 个文件（含测试共 13149 行 / 97 个文件），其中 `src/core/drive` 1832 行。
> 专栏导航：[Hotwire 源码精读](/learning/hotwire/)。

上一篇的 Stimulus 用 MutationObserver 发现 `data-*`；Turbo 走的是完全相反的路：**它注册自定义元素、截获点击、接管 history**。同一个团队，两个库，两种世界观。这篇读 Drive——Turbo 里"把整页导航变成 fetch"的那一层。

语义层面的用法（什么时候用 Drive、什么时候用 Frame）[Turbo 学习笔记](/learning/turbo/) 已经写过，这里只讲源码怎么实现，以及顺手能学到的浏览器 API。

## TL;DR

- **import 就有副作用**：`core/index.js` 在模块顶层 `new Session(...)`，之后才由 `Turbo.start()` 打开十个观察器（`src/core/index.js:13`、`src/core/session.js:52-68`）。
- **点击被监听两次**：先 `click` 捕获阶段挂一个钩子，在里面把冒泡阶段的处理器**重新注册**一遍，保证它在所有应用处理器之后运行（`src/observers/link_click_observer.js:26-29`）。这是"我要最后说话"的标准解法。
- **每次导航是一个 `Visit` 对象**，状态只有 `initialized/started/canceled/failed/completed` 五个，任何状态迁移都靠 `if (this.state == ...)` 守卫（`src/core/drive/visit.js:26-32`、`src/core/drive/visit.js:115-153`）。
- **渲染前等一帧**：`render()` 用 `requestAnimationFrame` 把一个 Promise 推到下一帧；页面不可见时改用 `setTimeout(0)`（`src/core/drive/visit.js:392-400`）。这是为了让浏览器的进度条和 loading 状态先绘制出来，否则 fetch 太快会导致"什么都没发生"。
- **快照缓存是 10 格的 LRU**，缓存的是 `PageSnapshot`（克隆过的 body + head），命中时先渲染预览再发请求校正（`src/core/drive/page_view.js:10`、`src/core/lru_cache.js:3-63`、`src/core/drive/visit.js:245-265`）。

<details markdown="1">
<summary>English · TL;DR</summary>

- **Importing has side effects.** `core/index.js` constructs a `Session` at module scope; `Turbo.start()` later opens ten observers (`src/core/index.js:13`, `src/core/session.js:52-68`).
- **Clicks are intercepted twice.** A capture-phase listener re-registers the bubble handler so it always runs *after* the application's handlers (`src/observers/link_click_observer.js:26-29`) — the standard "I want the last word" trick.
- **Every navigation is a `Visit` object** with five states, and every transition guarded by `if (this.state == …)` (`src/core/drive/visit.js:26-32`, `:115-153`).
- **Rendering waits a frame.** `render()` resolves a Promise on the next `requestAnimationFrame`, or `setTimeout(0)` when the tab is hidden (`src/core/drive/visit.js:392-400`) — so the progress bar paints before the response lands.
- **The snapshot cache is a 10-entry LRU** of `PageSnapshot`s; a hit renders a preview immediately, then the request corrects it (`src/core/drive/page_view.js:10`, `src/core/lru_cache.js:3-63`, `src/core/drive/visit.js:245-265`).

</details>

## 一、启动：一个 Session 和十个观察者

`Session` 的字段列表就是 Turbo Drive 的架构图：navigator、history、view、adapter、pageObserver、cacheObserver、linkPrefetchObserver、linkClickObserver、formSubmitObserver、scrollObserver、streamObserver、formLinkClickObserver、frameRedirector、streamMessageRenderer、cache（`src/core/session.js:23-43`）。`start()` 把这十个观察器逐个打开（`src/core/session.js:52-68`）。

这种"一个中心对象 + 一堆观察器"的结构值得单独留意：**所有观察器都只做发现，不做决策**。它们回调 `Session` 的委托方法（`willFollowLinkToLocation`、`willSubmitForm`、`shouldPreloadLink`…），由 `Session` 统一判断"这个链接该不该走 Turbo"（`src/core/session.js:186-201`、`src/core/session.js:251-264`）。判断逻辑集中在一处，是它能在 Rails 里稳定工作多年的重要原因。

顺带一个容易踩的坑：因为 `session` 是模块加载时就创建的单例，SSR 或多次 import 的场景要注意它已经存在（`src/core/index.js:13`）；自定义元素注册同理，用 `customElements.get()` 先判断再 `define`（`src/elements/index.js:13-21`）。

<details markdown="1">
<summary>English · Boot: one Session, ten observers</summary>

The field list of `Session` *is* the architecture diagram, and `start()` opens all ten observers (`src/core/session.js:23-68`). The pattern matters: **observers only detect, never decide.** They call back into `Session` (`willFollowLinkToLocation`, `willSubmitForm`, `shouldPreloadLink`), which owns every judgement about whether a link is Turbo's business (`:186-201`, `:251-264`). Centralised decisions are why it has stayed stable across Rails versions.

One practical trap: the session is a module-scope singleton (`src/core/index.js:13`), and custom elements are registered behind a `customElements.get()` guard (`src/elements/index.js:13-21`).

</details>

## 二、点击：捕获阶段"排队"，冒泡阶段"发言"

`LinkClickObserver` 只用了 4 行就解决了"我怎么保证最后执行"这个问题：

```
start()          → addEventListener("click", clickCaptured, true)
clickCaptured    → removeEventListener("click", clickBubbled, false)
                 → addEventListener("click", clickBubbled, false)
```

`src/observers/link_click_observer.js:12-29`。捕获阶段必然先于冒泡阶段，所以在捕获时把冒泡处理器**摘掉再挂上**，它就排到了冒泡队列的末尾——此时应用自己的处理器（`preventDefault` 的、`stopPropagation` 的）都已经跑完，Turbo 只需要检查 `event.defaultPrevented`（`src/observers/link_click_observer.js:45-55`）。

剩下三处细节也值得抄：

- 用 `event.composedPath()[0]` 而不是 `event.target` 取真正被点的元素，这样 Shadow DOM 里的点击也能正确找到外层链接（`src/observers/link_click_observer.js:33`）。
- `findLinkFromClickTarget` 会从目标元素往上找 `<a>`，但遇到 `turbo-frame` 之类的边界就停（`src/util.js:247-258`）。
- 判断"能不能接管"缩在 `Session` 里：元素可导航、目标 URL 可访问、应用没有拦截（`src/core/session.js:251-257`）。

<details markdown="1">
<summary>English · Clicks: queue in capture, speak in bubble</summary>

Four lines solve "how do I run last": listen in the capture phase, and there re-register the bubble handler (`src/observers/link_click_observer.js:12-29`). Capture always precedes bubble, so removing and re-adding the handler puts it at the end of the bubble queue — application handlers (including `preventDefault`) have already run, and Turbo only has to check `event.defaultPrevented` (`:45-55`).

Three more details worth copying: use `event.composedPath()[0]` so Shadow DOM clicks still find the outer link (`:33`); `findLinkFromClickTarget` walks up to `<a>` but stops at boundaries like `turbo-frame` (`src/util.js:247-258`); and the go/no-go decision lives in one place (`src/core/session.js:251-257`).

</details>

## 三、Visit：五个状态，三件事

`Visit` 的字段把"一次导航"说得非常具体：`location`、`restorationIdentifier`、`action`、`snapshot`、`response`、`willRender`、`shouldCacheSnapshot`、`acceptsStreamResponse`、`timingMetrics`（`src/core/drive/visit.js:46-97`）。状态机只有五个（`src/core/drive/visit.js:26-32`），迁移函数都很短：

- `start()`：记 `visitStart` 时间戳，通知 adapter 与 delegate（`src/core/drive/visit.js:115-122`）。
- `cancel()`：取消请求、取消渲染帧，置 `canceled`（`src/core/drive/visit.js:124-132`）。
- `complete()` / `fail()`：记 `visitEnd`，`failed` 时也走 `visitCompleted` 以便 UI 收尾（`src/core/drive/visit.js:134-153`）。

三个真正干活的判断，构成了 Turbo 的"快与稳"：

1. **要不要发请求**：`restore`（前进/后退）只在没有缓存快照时发；其他动作看 `willRender`（`src/core/drive/visit.js:377-383`）。
2. **先渲染缓存还是先渲染响应**：命中缓存走 `loadCachedSnapshot()`，用 `isPreview = shouldIssueRequest()` 决定这次渲染算不算"预览"（`src/core/drive/visit.js:245-265`）。预览渲染会带 `data-turbo-preview` 属性，前端可以据此显示 skeleton（`src/core/view.js:99-105`）。
3. **重定向怎么跟**：`followRedirect()` 把重定向变成一个新的 replace visit，且 `willRender: false`（`src/core/drive/visit.js:267-277`）。

单例的约束来自 `Navigator`：每次 `startVisit` 先 `stop()` 上一个（`src/core/drive/navigator.js:18-25`、`src/core/drive/navigator.js:34-44`）。所以 Turbo 同一时刻只有一个 visit，快速连点不会出现两个页面互相覆盖——代价是"取消正在进行的导航"就是真的取消。

<details markdown="1">
<summary>English · Visit: five states, three decisions</summary>

`Visit`'s fields describe one navigation precisely (`src/core/drive/visit.js:46-97`); the machine has five states (`:26-32`) and short transitions: `start` records timing (`:115-122`), `cancel` aborts request and render frame (`:124-132`), `complete`/`fail` close out (`:134-153`).

Three decisions carry the design: whether to issue a request at all — `restore` only when uncached, otherwise `willRender` (`:377-383`); whether to render a cached snapshot first, with `isPreview` driving the `data-turbo-preview` marker (`:245-265`, `src/core/view.js:99-105`); and how to follow redirects, as a new replace visit with `willRender: false` (`:267-277`).

Singularity comes from `Navigator.startVisit` calling `stop()` first (`src/core/drive/navigator.js:18-25`, `:34-44`): one visit at a time, so rapid clicks can't interleave — and cancelling really cancels.

</details>

## 四、为什么渲染要等一帧

这是整个 Drive 里最"反直觉但有理由"的一段：

```
await new Promise((resolve) => {
  this.frame = document.visibilityState === "hidden"
    ? setTimeout(() => resolve(), 0)
    : requestAnimationFrame(() => resolve())
})
```

`src/core/drive/visit.js:392-400`。三个理由叠在一起：

1. **让加载状态先上屏**：进度条的默认延迟是 500ms（`src/core/config/drive.js:1-3`），如果响应在 10ms 内就到了，先等一帧能让浏览器有机会绘制"正在导航"的蛛丝马迹，避免闪烁。
2. **rAF 天然对齐重绘**：路由切换式的 DOM 大改在帧边界做，输入与动画不掉帧。
3. **隐藏标签页时 rAF 不触发**，所以必须退回 `setTimeout(0)`——不然后台标签页里的导航会永远挂住。

同一个工具函数在 `util.js` 里被复用了三次，名字很直白：`nextRepaint()` / `nextAnimationFrame()` / `nextEventLoopTick()`（`src/util.js:51-65`）。`stream_element.js` 里渲染 stream 前也会 await 一次 `nextRepaint()`（`src/elements/stream_element.js:43-52`）。

还有一层"串行化"：`view.renderPromise` 存在期间，新的渲染会先 await 它（`src/core/drive/visit.js:206-208`、`src/core/drive/visit.js:254`）。DOM 操作不是并发安全的，用一个 Promise 当锁是最省事的写法。

<details markdown="1">
<summary>English · Why rendering waits a frame</summary>

`render()` resolves on the next `requestAnimationFrame`, falling back to `setTimeout(0)` when the page is hidden (`src/core/drive/visit.js:392-400`). Three reasons stack up: let the loading state paint (the progress bar has its own delay), align big DOM swaps to the frame boundary, and avoid hanging forever in background tabs where rAF never fires.

The helpers are shared and plainly named — `nextRepaint`, `nextAnimationFrame`, `nextEventLoopTick` (`src/util.js:51-65`) — and `stream_element.js` awaits `nextRepaint()` before rendering a stream (`src/elements/stream_element.js:43-52`).

There is also serialisation: while `view.renderPromise` exists, later renders await it (`src/core/drive/visit.js:206-208`, `:254`). DOM work isn't concurrency-safe, and a Promise is the cheapest lock.

</details>

## 五、快照：clone 时为什么要做四件小事

`PageSnapshot` 是 Drive 的核心数据结构：body + head 快照，能从 HTML 字符串或当前 document 构造（`src/core/drive/page_snapshot.js:6-23`）。它的 `clone()` 只做了四件事，但每一件都是踩出来的（`src/core/drive/page_snapshot.js:25-46`）：

1. **`cloneNode(true)`** 克隆整个 body。
2. **手动同步 `<select>` 的选中项**——因为 `selected` 是属性而选中态是状态，克隆后丢失。
3. **清空 `input[type=password]` 的值**——安全考虑，快照会被放进缓存并在后退时重新渲染。
4. **删掉 `<noscript>`**——否则在启用 JS 的环境里也会被渲染出来影响布局。

缓存的粒度是 URL，容量 10（`src/core/drive/page_view.js:10`），实现是一个自己写的 LRU：`keys` 数组 + `entries` 对象，`touch()` 用 `unshift` 再 `trim`（`src/core/lru_cache.js:3-63`）。写入前会 `await nextEventLoopTick()`，让浏览器先完成当前这一帧再做一次 `cloneNode`（`src/core/drive/page_view.js:43-52`）——否则克隆的是"上一帧的 DOM"。

head 的处理比 body 复杂得多，因为不能整块替换（否则脚本、样式表会重复加载）。`HeadSnapshot` 按 `outerHTML` 给每个元素建索引，同一种元素可能有多份（`src/core/drive/head_snapshot.js:4-24`），然后：

- `trackedElementSignature` 把所有带 `data-turbo-track` 的元素拼成一个字符串，两个快照签名不同就**整页重载**而不是局部更新（`src/core/drive/head_snapshot.js:26-30`、`src/core/drive/page_renderer.js:97-99`）——这就是 Rails 里 `data-turbo-track="reload"` 的实现。
- 新快照里的样式表/脚本按"不在旧快照里"求差集再插入（`src/core/drive/head_snapshot.js:32-46`、`src/core/drive/page_renderer.js:101-117`）。
- 其余元素叫 provisional，按 `isEqualNode` 比对决定去留（`src/core/drive/page_renderer.js:125-160`）。

<details markdown="1">
<summary>English · Snapshots: why clone does four small things</summary>

`PageSnapshot` is Drive's core data structure — a body plus head snapshot, constructible from a string or the live document (`src/core/drive/page_snapshot.js:6-23`). Its `clone()` does exactly four things, each learned the hard way (`:25-46`): deep-clone the body; manually re-apply `<select>` selections (the attribute clones, the state doesn't); blank `input[type=password]` values because snapshots get cached and re-rendered; and strip `<noscript>`.

The cache is keyed by URL with capacity 10 (`src/core/drive/page_view.js:10`) via a hand-rolled LRU using a `keys` array and an `entries` object (`src/core/lru_cache.js:3-63`). Writes await `nextEventLoopTick()` so the clone happens after the current frame (`src/core/drive/page_view.js:43-52`).

Head handling is subtler because the head can't be swapped wholesale. `HeadSnapshot` indexes elements by `outerHTML` (`src/core/drive/head_snapshot.js:4-24`); `trackedElementSignature` joining all `data-turbo-track` elements decides full reload versus partial update (`:26-30`, `src/core/drive/page_renderer.js:97-99`); new stylesheets and scripts are diffed in (`:32-46`, `src/core/drive/page_renderer.js:101-117`); the rest are provisional elements compared with `isEqualNode` (`src/core/drive/page_renderer.js:125-160`).

</details>

## 六、换 body：`adoptNode` 与"让脚本重新执行"

真正替换 body 只是两行，但前后要做的事不少（`src/core/drive/page_renderer.js:90-95`、`src/core/drive/page_renderer.js:174-191`）：

- `document.adoptNode(this.newElement)`：把节点从临时 document（`DOMParser` 造出来的，见 `src/util.js:71-73`）收归当前文档。不 adopt 直接插入在现代浏览器里也可以，但显式 adopt 会把 `ownerDocument` 修正干净，避免自定义元素在错误文档里初始化。
- 遍历 body 里的 `<script>`，用 `activateScriptElement()` **重新造一个** script 元素再替换（`src/util.js:1-15`）。原因很实在：通过 innerHTML 或解析器插入的 script 是 inert 的，不会执行；重建时顺带补上 CSP nonce（`src/util.js:6-9`）。
- 新插入的样式表要 `waitForLoad()`（`load`/`error` 都 resolve，另有 2s 超时兜底，`src/util.js:136-148`），否则会在无样式状态下闪一帧。
- 渲染完成后，如果这次不是预览，就聚焦第一个 `autofocus` 元素（`src/core/drive/page_renderer.js:42-47`）——这是"局部导航也要保持无障碍行为"的细节。

<details markdown="1">
<summary>English · Swapping the body: adoptNode and re-running scripts</summary>

The swap itself is two lines with a lot around it (`src/core/drive/page_renderer.js:90-95`, `:174-191`): `document.adoptNode()` moves the parsed body into the live document so custom elements initialise against the right `ownerDocument`; every `<script>` is rebuilt via `activateScriptElement()` (`src/util.js:1-15`) because parser-inserted scripts are inert — and the rebuild reattaches the CSP nonce; new stylesheets are awaited with `waitForLoad` (2s timeout, `src/util.js:136-148`); and after a non-preview render the first `autofocus` element is focused (`src/core/drive/page_renderer.js:42-47`).

</details>

## 七、history 与滚动恢复

Turbo 不自己存历史，而是往 `history.state` 里塞一个命名空间（`src/core/drive/history.js:38-45`）：

```js
{ turbo: { restorationIdentifier, restorationIndex } }
```

`restorationIndex` 是它自己维护的栈深，用来在 `popstate` 时判断方向（`src/core/drive/history.js:80-94`）：索引变大是前进，变小是后退，浏览器本身不告诉你这个信息。`restorationIdentifier` 用于找回滚动位置（`restorationData` 按 id 存，`src/core/drive/history.js:49-60`），而 `scrollPositionChanged` 由 `ScrollObserver` 反调回来（`src/core/session.js:227-229`）。

为了避免两套滚动恢复打架，Turbo 会**接管** `history.scrollRestoration`：先记下原来的值，设成 `manual`，退出时再还原（`src/core/drive/history.js:64-76`）。这是"库临时接管浏览器默认行为"的标准姿势，值得记下来——比直接覆盖更安全。

<details markdown="1">
<summary>English · History and scroll restoration</summary>

Turbo namespaces `history.state` rather than keeping its own stack: `{ turbo: { restorationIdentifier, restorationIndex } }` (`src/core/drive/history.js:38-45`). The index is its own depth counter, used to infer direction on `popstate` (`:80-94`) — the browser doesn't tell you. Restoration data keyed by identifier holds the scroll position, filled by `ScrollObserver` (`:49-60`, `src/core/session.js:227-229`).

To avoid fighting the browser, it takes over `history.scrollRestoration`: remember the old value, set `manual`, restore on stop (`:64-76`). A pattern worth reusing whenever a library needs to borrow a browser default.

</details>

## 八、Frames 与 Streams：两个自定义元素

Drive 之外的部分，源码上其实很小：Frames 和 Streams 各是一个自定义元素，加一个控制器。

`FrameElement` 是最标准的自定义元素写法：`observedAttributes` 声明关心 `disabled`/`loading`/`src`，`connectedCallback`/`disconnectedCallback` 转发给 delegate，`attributeChangedCallback` 按名字分发（`src/elements/frame_element.js:22-56`）。有意思的是 delegate 不是 new 出来的，而是从静态槽里取的：`FrameElement.delegateConstructor = FrameController`（`src/elements/index.js:6`）。这样 `FrameController`（613 行）和 `FrameElement` 互不 import，绕开了循环依赖。

`StreamElement` 更极端：它只在被插入 DOM 的那一刻存在，渲染完自己删除（`src/elements/stream_element.js:33-41`、`src/elements/stream_element.js:54-59`）。渲染动作由 `<template>` 的内容 + 一张动作表完成（`actions` 里是 `after/append/before/prepend/remove/replace/update`，见 `src/core/streams/stream_actions.js:4-39`），而 `turbo:before-stream-render` 事件允许应用替换整个渲染函数（`src/elements/stream_element.js:180-186`）。这就是为什么你可以自定义 stream action 而不改 Turbo。

<details markdown="1">
<summary>English · Frames and Streams: two custom elements</summary>

`FrameElement` is textbook: `observedAttributes`, `connectedCallback`/`disconnectedCallback`, and a dispatcher in `attributeChangedCallback` (`src/elements/frame_element.js:22-56`). The delegate arrives through a static slot — `FrameElement.delegateConstructor = FrameController` (`src/elements/index.js:6`) — so the 613-line controller and the element never import each other, dodging a cycle.

`StreamElement` is more extreme: it exists only from insertion until it renders, then removes itself (`src/elements/stream_element.js:33-41`, `:54-59`). Rendering is `<template>` content plus an action table (`src/core/streams/stream_actions.js:4-39`), and `turbo:before-stream-render` lets applications replace the whole render function (`:180-186`) — which is why custom stream actions need no fork.

</details>

## 九、读 Turbo 的顺序建议

1. `core/index.js` → `session.js`：先看清"谁拥有决策权"。
2. `observers/link_click_observer.js`：4 行理解捕获/冒泡的排队技巧。
3. `core/drive/visit.js`：整个库最值得反复读的文件，状态机 + 时机 + 缓存判断都在这里。
4. `core/drive/page_view.js` + `core/lru_cache.js`：快照与锁。
5. `core/drive/page_renderer.js` + `core/drive/head_snapshot.js`：DOM 替换的真实成本。
6. `core/drive/history.js`：history API 的最小封装。
7. 最后再读 `core/frames/frame_controller.js`（613 行，最复杂），此时你已经有全部前置概念。

<!-- source-index:begin -->

## 源码索引

对照版本：[`hotwired/turbo@13fc0db0d017d7313ed0cb4729ce9729c2686cef`](https://github.com/hotwired/turbo/tree/13fc0db0d017d7313ed0cb4729ce9729c2686cef)（Turbo 8.0.23）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `src/core/index.js` | L13 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/index.js#L13) |
| `src/core/session.js` | L23-L43、L23-L68、L52-L68、L186-L201、L227-L229、L251-L257、L251-L264 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/session.js#L23-L43) |
| `src/observers/link_click_observer.js` | L12-L29、L26-L29、L33、L45-L55 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/observers/link_click_observer.js#L12-L29) |
| `src/core/drive/visit.js` | L26-L32、L46-L97、L115-L122、L115-L153、L124-L132、L134-L153、L206-L208、L245-L265、L254、L267-L277、L377-L383、L392-L400 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/drive/visit.js#L26-L32) |
| `src/core/drive/page_view.js` | L10、L43-L52 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/drive/page_view.js#L10) |
| `src/core/lru_cache.js` | L3-L63 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/lru_cache.js#L3-L63) |
| `src/elements/index.js` | L6、L13-L21 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/elements/index.js#L6) |
| `src/util.js` | L1-L15、L6-L9、L51-L65、L71-L73、L136-L148、L247-L258 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/util.js#L1-L15) |
| `src/core/view.js` | L99-L105 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/view.js#L99-L105) |
| `src/core/drive/navigator.js` | L18-L25、L34-L44 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/drive/navigator.js#L18-L25) |
| `src/core/config/drive.js` | L1-L3 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/config/drive.js#L1-L3) |
| `src/elements/stream_element.js` | L33-L41、L43-L52、L54-L59、L180-L186 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/elements/stream_element.js#L33-L41) |
| `src/core/drive/page_snapshot.js` | L6-L23、L25-L46 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/drive/page_snapshot.js#L6-L23) |
| `src/core/drive/head_snapshot.js` | L4-L24、L26-L30、L32-L46 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/drive/head_snapshot.js#L4-L24) |
| `src/core/drive/page_renderer.js` | L42-L47、L90-L95、L97-L99、L101-L117、L125-L160、L174-L191 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/drive/page_renderer.js#L42-L47) |
| `src/core/drive/history.js` | L38-L45、L49-L60、L64-L76、L80-L94 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/drive/history.js#L38-L45) |
| `src/elements/frame_element.js` | L22-L56 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/elements/frame_element.js#L22-L56) |
| `src/core/streams/stream_actions.js` | L4-L39 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/streams/stream_actions.js#L4-L39) |

<!-- source-index:end -->