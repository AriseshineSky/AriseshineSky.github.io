---
title: "用一个不到一万行的前端代码库学 JS：Hotwire 里的 15 个模式"
date: 2026-12-12 22:00:00 -0600
categories: [hotwire-source, js]
tags: [hotwire, javascript, dom-api, custom-elements, mutation-observer, source-reading]
description: >-
  Turbo（6034 行纯 JS）、Stimulus（TS，去掉测试 3611 行）、Strada（250 行）放在一起，
  刚好覆盖了现代浏览器 API 的主干：自定义元素、MutationObserver、事件监听器对象、
  requestAnimationFrame、DOMParser、WeakMap 伴生状态、属性描述符元编程。
  每个模式给出源码位置、它替代了什么写法，以及"抄它 / 别抄它"的判断。
---

> 本栏目第 3 篇 · 素材：同一批版本——`hotwired/turbo` v8.0.23（`13fc0db0d017d7313ed0cb4729ce9729c2686cef`）、`hotwired/stimulus` v3.2.2（`8cbca6db3b1b2ddb384deb3dd98397d3609d25a0`）、`hotwired/strada-web` v1.0.0-beta1（`df1c2b40234286dad55815aaf78b31f8691693e9`）。
> 专栏导航：[Hotwire 源码精读](/learning/hotwire/)。

前两篇分别读了 Stimulus 和 Turbo Drive 的机制。这一篇换个角度：**把它们当教材**。

理由很实际。学前端最难的不是语法，是"什么时候该用哪个浏览器 API"。React 那种框架把这些都藏起来了；Hotwire 反而全部摊开——它没有虚拟 DOM，也没有自己的调度器，所有行为都直接落在 DOM 上。三个库加起来约 9900 行，正好是"一个人两周能读完"的体量。

下面 15 个模式，每个都给：源码位置 → 它解决了什么 → 对应哪个标准 API → 你在业务代码里该怎么用。第 11–14 节是前三节代码读完才能回答的那类问题：**事件什么时候发、回调按什么顺序跑、哪个开关我以为开了其实没开**，最后一节把这些易错点收成一张表。

## TL;DR

- **三种"发现 DOM"的世界观**：Turbo 用自定义元素（`customElements.define`），Stimulus 用 `MutationObserver` 扫描属性，Strada 用 `document.dispatchEvent` 广播。选哪一种，取决于"谁先存在"。
- **最值钱的三个冷门 API**：`addEventListener(name, objectWithHandleEvent)`（省闭包）、`MutationObserver` 的 `pause`/`takeRecords`（防自激）、`requestAnimationFrame` 与 `setTimeout(0)` 的可见性分支（后台标签页）。
- **元编程的正确用法在 `blessing.ts`**：`Reflect.construct` + 能力探测 + 影子类，替换掉你类上的方法而不改你的类。
- **Strada 只有 250 行**，是"如何让网页和原生 App 通信"的最小完整实现：消息 id、pending callbacks、UA 探测。
- **事件与回调的顺序是最大的坑源**：Turbo 的 `turbo:*` 事件发在"元素（连着文档时）或 `documentElement`"上；Stimulus 的 `xxxValueChanged` / `xxxTargetConnected` 跑在 `connect()` **之前**，`xxxTargetDisconnected` 跑在 `disconnect()` **之后**。
- **三个"以为开了其实没开"**：`loading="lazy"` 没有可调的提前量；链接预取是**默认开启**（要关得显式关）；表单能不能收到 stream 响应看 `Content-Type`，跟 422 这个状态码无关。

<details markdown="1">
<summary>English · TL;DR</summary>

- **Three ways to discover the DOM:** Turbo uses custom elements (`customElements.define`), Stimulus scans attributes with `MutationObserver`, Strada broadcasts with `document.dispatchEvent`. Which one you pick depends on what exists first.
- **The three most valuable under-used APIs:** `addEventListener(name, objectWithHandleEvent)` (no closures), `MutationObserver`'s `pause`/`takeRecords` (no self-triggering), and the `requestAnimationFrame` vs `setTimeout(0)` visibility branch (background tabs).
- **Metaprogramming done right is `blessing.ts`:** `Reflect.construct`, a capability probe, and a shadow class, so you replace methods without mutating the user's class.
- **Strada is 250 lines**: a complete minimal web↔native bridge with message ids, pending callbacks and UA sniffing.
- **Ordering is the biggest source of bugs**: Turbo's `turbo:*` events fire on the element (when connected) or on `documentElement`; Stimulus runs `xxxValueChanged`/`xxxTargetConnected` **before** `connect()` and `xxxTargetDisconnected` **after** `disconnect()`.
- **Three switches you think you flipped:** `loading="lazy"` has no tunable offset; link prefetch is **on by default** (you must opt out); whether a form gets a stream response depends on the response `Content-Type`, not on 422.

</details>

## 一、自定义元素：Turbo 的 `turbo-frame`

```js
export class FrameElement extends HTMLElement {
  static get observedAttributes() { return ["disabled", "loading", "src"] }
  connectedCallback() { this.delegate.connect() }
  disconnectedCallback() { this.delegate.disconnect() }
  attributeChangedCallback(name) { /* 按名字分发 */ }
}
```

`turbo/src/elements/frame_element.js:22-56`。四个要点：

1. **`observedAttributes` 是白名单**。不写进去的属性变化不会触发 `attributeChangedCallback`——这既省性能，也意味着"忘记声明"是新手最常见的 bug。
2. **注册要幂等**：`if (customElements.get("turbo-frame") === undefined) customElements.define(...)`，防止被打包两次时抛 `NotSupportedError`（`turbo/src/elements/index.js:13-21`）。
3. **自定义元素不能自己 `new`**：只有在文档里出现时浏览器才会构造它，所以所有初始化必须放在 `connectedCallback`，不能在构造函数里查 DOM（`turbo/src/elements/frame_element.js:31-34` 里构造只做了 delegate）。
4. **`delegateConstructor` 静态槽**：`FrameElement.delegateConstructor = FrameController`（`turbo/src/elements/index.js:6`）。元素只负责生命周期，逻辑在控制器里；用静态属性注入而不是 import，绕开了两个大文件互相 import 的循环依赖。这个技巧在任何"元素 + 控制器"分层里都能用。

Stimulus 团队在这里做了相反的取舍：它**不用**自定义元素。因为 Rails 应用里 `data-controller` 可能出现在服务器渲染的任意片段上，用自定义元素意味着每种控制器都要注册一个 tag；而用一个全局 `MutationObserver` 扫描属性，只需要一次注册。两种选择的分界线是：**新元素是"你的组件"还是"用户的 HTML"**。

<details markdown="1">
<summary>English · Custom elements: Turbo's `turbo-frame`</summary>

`turbo/src/elements/frame_element.js:22-56` shows the contract: `observedAttributes` is a whitelist (forgetting it is the classic bug); registration must be idempotent via `customElements.get(...) === undefined` (`turbo/src/elements/index.js:13-21`); the constructor runs only when the browser creates the element, so all initialisation belongs in `connectedCallback` (`:31-34`); and the controller arrives through a static slot, `FrameElement.delegateConstructor = FrameController` (`:6`), which dodges a circular import.

Stimulus chose the opposite: no custom elements, one global `MutationObserver` over attributes. The dividing line is whether the markup is *your component* or *the user's HTML*.

</details>

## 二、事件监听器对象：不用闭包也能带状态

```ts
export class EventListener implements EventListenerObject {
  connect() { this.eventTarget.addEventListener(this.eventName, this, this.eventOptions) }
  handleEvent(event) { for (const binding of this.bindings) binding.handleEvent(event) }
}
```

`stimulus/src/core/event_listener.ts:3-44`。`addEventListener` 的第二个参数除了函数，还可以是**带 `handleEvent` 方法的对象**——这是 DOM 标准里最被忽视的一格。它的好处：

- 一个对象可以同时挂到多个 target/事件上，`removeEventListener` 时不需要保留函数引用；
- 不需要闭包，也就没有"闭包捕获了旧值"的问题；
- `this` 稳定，`handleEvent` 里直接读实例字段。

Stimulus 用它把"同一事件的所有 binding"装在 `Set` 里，再用 `index` 排序保证执行顺序（`stimulus/src/core/event_listener.ts:50-56`）。如果你写的是原生组件、微前端或库，这个模式比 `addEventListener(name, () => {...})` 更干净。

<details markdown="1">
<summary>English · Listener objects: state without closures</summary>

`stimulus/src/core/event_listener.ts:3-44`: `addEventListener`'s second argument may be an object with `handleEvent` — the least-known slot in the DOM standard. It lets one object serve many targets, removes the need to keep a function reference for `removeEventListener`, avoids closure staleness, and keeps `this` stable. Stimulus stores all bindings for one event in a `Set` and sorts them by `index` for ordering (`:50-56`).

</details>

## 三、MutationObserver：批处理、暂停与丢弃

三个库只有一个地方真正用 `MutationObserver`，就是 Stimulus。三个细节可以直接搬：

**批量而非逐个**：回调一次拿到 `MutationRecord[]`，`processMutations` 循环处理（`stimulus/src/mutation-observers/element_observer.ts:76-91`）。观察配置 `{ attributes: true, childList: true, subtree: true }` 决定了它能同时看到属性变化和节点增删。

**防自激的 `pause`**：

```js
pause(callback) {
  if (this.started) { this.mutationObserver.disconnect(); this.started = false }
  callback()
  if (!this.started) { this.mutationObserver.observe(this.element, this.mutationObserverInit); this.started = true }
}
```

`stimulus/src/mutation-observers/element_observer.ts:36-48`。它的用途是"我要改 DOM，但我不想被自己的改动触发"——比如在 `connect()` 里插入一个空状态元素。`TargetObserver.connectTarget` 就是这么包的（`stimulus/src/core/target_observer.ts:51-56`）。

**停止时 `takeRecords()`**：断开前先把已排队但未投递的记录取出来丢掉（`stimulus/src/mutation-observers/element_observer.ts:50-56`），否则停止后还会收到一次旧快照。

补一个容易忽略的语义：观察器回调是**微任务**，在本次 DOM 操作的同一次任务结束时批量投递；想让自己的改动在下一帧被看到，不要用 `setTimeout(..., 0)` 硬等，先理解这个时序。

<details markdown="1">
<summary>English · MutationObserver: batching, pausing, discarding</summary>

Only Stimulus uses it. Three transferable details: records arrive as a batch (`stimulus/src/mutation-observers/element_observer.ts:76-91`); `pause(callback)` disconnects, runs the callback, then re-observes, so your own mutations don't re-enter you (`:36-48`, used at `stimulus/src/core/target_observer.ts:51-56`); and `takeRecords()` before `disconnect()` throws away already-queued records (`:50-56`).

Remember the delivery model: callbacks land as a microtask checkpoint, batched after the task that mutated the DOM.

</details>

## 四、事件对象增强：`Object.assign(event, ...)`

两处，都值得学：

```js
// Stimulus：把解析好的 params 挂到原生事件上
return Object.assign(event, { params: this.action.params })
```

`stimulus/src/core/binding.ts:70-72`，于是 `event.params.id` 可以直接用。另一处更猛：给事件动态补一个 DOM 没暴露的状态

```js
const { stopImmediatePropagation } = event
return Object.assign(event, {
  immediatePropagationStopped: false,
  stopImmediatePropagation() { this.immediatePropagationStopped = true; stopImmediatePropagation.call(this) }
})
```

`stimulus/src/core/event_listener.ts:59-72`。这是合法但不常见的写法（事件对象是可扩展的普通对象）。它解决的是"多个处理器共享同一个 `click`，我需要知道前一个有没有中断"。

Turbo 这边用的是更规范的姿势：`new CustomEvent(name, { bubbles: true, composed: true, detail })`，并且 `composed: true` 让事件能穿过 Shadow DOM 边界（`turbo/src/util.js:29-44`）。**给库用的事件记得带 `composed`**，否则用了 web component 的下游收不到。

<details markdown="1">
<summary>English · Augmenting events</summary>

Two examples: `Object.assign(event, { params })` so `event.params` is readable (`stimulus/src/core/binding.ts:70-72`), and a dynamic `immediatePropagationStopped` flag with a wrapped `stopImmediatePropagation` (`stimulus/src/core/event_listener.ts:59-72`) for the "did an earlier handler bail" question. Turbo prefers proper `CustomEvent`s with `bubbles` and `composed: true` (`turbo/src/util.js:29-44`) — the `composed` flag is what lets library events cross Shadow DOM boundaries.

</details>

## 五、WeakMap 当"伴生字段"

Stimulus 大量用 WeakMap 给 DOM 元素和内部对象挂数据，因为这些对象都不是你创造的，不能随便加属性：

| 用途 | 源码 |
| --- | --- |
| 元素 → 该元素上所有 Scope | `stimulus/src/core/scope_observer.ts:17-18` |
| Scope → 引用计数 | `stimulus/src/core/scope_observer.ts:60-76` |
| Scope → Controller 实例 | `stimulus/src/core/module.ts:10-17` |
| Token → 解析结果（避免重复解析） | `stimulus/src/mutation-observers/value_list_observer.ts:17-25` |

关键收益：元素被移除后，条目自动消失，不需要手写清理逻辑——这正是 Stimulus 不用 `disconnect` 里遍历一堆 Map 的原因。配合 `Set<Context>` 只放"已连接"的对象（`stimulus/src/core/module.ts:10-17`），"已连接集合"与"缓存"职责就分开了。

Turbo 在别的地方用同类技巧：`StreamObserver.sources` 是 `Set`（`turbo/src/observers/stream_observer.js:5`），`Dispatcher` 用 `Map<EventTarget, Map<...>>`（`stimulus/src/core/dispatcher.ts:8`）。

<details markdown="1">
<summary>English · WeakMap as an attached field</summary>

Stimulus attaches data to objects it doesn't own with WeakMaps: element → scopes, scope → reference count, scope → controller, token → parse result (`stimulus/src/core/scope_observer.ts:17-18`, `:60-76`, `stimulus/src/core/module.ts:10-17`, `stimulus/src/mutation-observers/value_list_observer.ts:17-25`). Entries vanish with the element, so no teardown code — and a separate `Set` holds only connected contexts, keeping cache and connection state apart.

</details>

## 六、`requestAnimationFrame` 还是 `setTimeout(0)`

```js
export function nextRepaint() {
  return document.visibilityState === "hidden" ? nextEventLoopTick() : nextAnimationFrame()
}
```

`turbo/src/util.js:51-65`。这 15 行是"什么时候该等一帧"的完整答案：

- `requestAnimationFrame` 只在页面可见时触发；后台标签页里它会被节流到几乎不执行，用它会挂死逻辑。
- `setTimeout(0)` 只是让出当前任务，不保证绘制。
- 混用两者时，先判断 `document.visibilityState`。

`Visit.render()` 内联了同样的分支（`turbo/src/core/drive/visit.js:392-400`），说明这不是工具函数洁癖，而是踩过坑的结论。业务里凡是有"先显示 loading、再做重活"的地方都适用。

<details markdown="1">
<summary>English · `requestAnimationFrame` or `setTimeout(0)`</summary>

`turbo/src/util.js:51-65` answers when to wait for a frame: rAF only fires when visible, `setTimeout(0)` doesn't guarantee paint, so decide on `document.visibilityState`. `Visit.render()` inlines the same branch (`turbo/src/core/drive/visit.js:392-400`) — evidence that this was learned the hard way.

</details>

## 七、`DOMParser` 与 `<template>`

两个"把 HTML 字符串变成节点"的正确工具，Turbo 各用一处：

```js
export function parseHTMLDocument(html = "") { return new DOMParser().parseFromString(html, "text/html") }
export function createDocumentFragment(html) { const t = document.createElement("template"); t.innerHTML = html; return t.content }
```

`turbo/src/util.js:23-27`、`turbo/src/util.js:71-73`。区别很关键：

- `DOMParser` 造的是**另一个 document**，其中的脚本不执行、图片不请求；适合解析整页 HTML（Drive 就是这么把响应变成 `PageSnapshot` 的，`turbo/src/core/drive/page_snapshot.js:6-9`）。
- `<template>` 的 `content` 是惰性文档片段，插入时才"活"；适合片段操作，也是 stream 渲染的载体（`turbo/src/elements/stream_element.js:43-52` 用 `templateContent`）。

还有一个安全细节：Drive 拿到的新 body 必须 `document.adoptNode()` 才能安全插入（`turbo/src/core/drive/page_renderer.js:174-178`），而 `<script>` 必须重建才执行（`turbo/src/util.js:1-15`）。如果你以为"设 `innerHTML` 就等于执行脚本"，这两个函数会纠正你。

<details markdown="1">
<summary>English · DOMParser and the &lt;template&gt; element</summary>

Two correct ways to turn HTML into nodes: `DOMParser` creates a separate document where scripts don't run and images don't fetch — right for whole-page parsing (`turbo/src/util.js:71-73`, used at `turbo/src/core/drive/page_snapshot.js:6-9`) — while `template.content` is an inert fragment that comes alive on insertion (`turbo/src/util.js:23-27`). And scripts only execute after being rebuilt (`turbo/src/util.js:1-15`), which is why `innerHTML` alone never runs them.

</details>

## 八、字符串解析：正则捕获组 + 表驱动

Stimulus 把 `data-action` 当小语言解析，两个文件就是完整的"写解析器"教学：

**带注释的捕获组**（`stimulus/src/core/action_descriptor.ts:44-45`）：

```
/^(?:(?:([^.]+?)\+)?(.+?)(?:\.(.+?))?(?:@(window|document))?->)?(.+?)(?:#([^:]+?))(?::(.+))?$/
```

它把 `ctrl+keydown.enter@window->search#focus:prevent` 这样的字符串一次拆成 7 段。写法要点：全部用 `?` 可选，`(.+?)` 非贪婪，`^...$` 锚定——比手写 `split` 链稳得多。

**表驱动的后续处理**：`parseEventOptions` 用 `split(":").reduce(...)` 把 `capture:!once` 变对象（`stimulus/src/core/action_descriptor.ts:76-80`）；参数扫描用 `attributes` + `match(pattern)`（`stimulus/src/core/action.ts:78-90`）；类型转换用 `readers`/`writers` 两张函数表（`stimulus/src/core/value_properties.ts:235-283`）。

Turbo 也有同类小工具：`getHistoryMethodForAction` 用 `switch` 返回 `history.pushState` 之类的**函数引用**（`turbo/src/util.js:150-158`），调用处写成 `method.call(history, ...)`（`turbo/src/core/drive/history.js:38-45`）——比传字符串再判断干净。

<details markdown="1">
<summary>English · String parsing: capture groups and tables</summary>

Stimulus treats `data-action` as a small language: one annotated regex with seven optional groups (`stimulus/src/core/action_descriptor.ts:44-45`), then table-driven post-processing — `split/reduce` for options (`:76-80`), attribute scanning for params (`stimulus/src/core/action.ts:78-90`), and reader/writer tables for types (`stimulus/src/core/value_properties.ts:235-283`). Turbo's counterpart returns function references from a `switch` (`turbo/src/util.js:150-158`, used at `turbo/src/core/drive/history.js:38-45`).

</details>

## 九、属性描述符元编程：`blessing.ts`

这是全仓库最"高级"的 60 行，也是最该读的 60 行——因为它演示了**如何在不动用户类的前提下改写它的行为**：

```js
function shadow(constructor, properties) {
  const shadowConstructor = extend(constructor)
  return Object.defineProperties(shadowConstructor.prototype, getShadowProperties(constructor.prototype, properties)), shadowConstructor
}
```

`stimulus/src/core/blessing.ts:10-19`。三个技术点：

1. `extend` 用 `Reflect.construct(constructor, arguments, new.target)` 转发构造（`stimulus/src/core/blessing.ts:65-76`），这样 `new.target`、构造参数、继承链都保持正确——比自己 call/apply 安全。
2. **能力探测**：先 `testReflectExtension()` 真造一个对象试试，失败才退回 `class extends`（`stimulus/src/core/blessing.ts:78-92`）。这是处理老浏览器的正确姿势：不要 `if (navigator.userAgent...)`，而是"试一次，catch 后退"。
3. 合并属性时**保留用户自己的 getter/setter**（`stimulus/src/core/blessing.ts:43-54`），否则 `static values` 会覆盖掉手写属性。

对应到 TypeScript 的世界观：Stimulus 用运行时描述符实现"声明式 API"，而现代 TS 会用装饰器；两者目的相同。`value_properties.ts` 里 `Object.defineProperty` 生成的 `xxxValue` / `hasXxx` 就是这个思路的业务版本（`stimulus/src/core/value_properties.ts:33-58`）。

<details markdown="1">
<summary>English · Descriptor metaprogramming: `blessing.ts`</summary>

`stimulus/src/core/blessing.ts:10-19` is the most advanced 60 lines in the repo and the ones to read: it wraps a class without mutating it. `extend` forwards construction through `Reflect.construct(constructor, arguments, new.target)` (`:65-76`); a `testReflectExtension()` probe falls back to `class extends` on failure (`:78-92`) — capability detection instead of UA sniffing; and merging preserves user-defined getters/setters (`:43-54`). The business-level version is `Object.defineProperty`-generated `xxxValue`/`hasXxx` in `stimulus/src/core/value_properties.ts:33-58`.

</details>

## 十、strada-web：250 行的桥

Strada 让网页和 iOS/Android 原生壳通信。全部代码 250 行，值得整体读完。

`Bridge` 是消息层：`send()` 生成递增 id、调 adapter、把 callback 存进 `Map`（`strada-web/src/bridge.js:30-47`）；`receive()` 按 id 找回 callback 执行（`strada-web/src/bridge.js:49-58`）。adapter 还没就绪时消息先排队，`setAdapter()` 时补发（`strada-web/src/bridge.js:75-97`），同时往 `<html>` 上写两个 `data-` 属性当作"能力宣告"（`strada-web/src/bridge.js:78-88`）。

`BridgeComponent` 直接继承 Stimulus 的 `Controller`，只用了一个钩子就实现"只在原生壳里加载"：

```js
static get shouldLoad() { return isStradaNativeApp }
```

`strada-web/src/bridge_component.js:8-10`，指回 Stimulus 的 `application.load()` 判断（`stimulus/src/core/application.ts:56-65`）。UA 探测就一行正则：`/bridge-components: \[.+\]/`（`strada-web/src/helpers/user_agent.js:1-3`）。

`BridgeElement` 则是"把 DOM 元素翻译成原生能理解的描述"：标题回退链 `data-bridge-title → aria-label → textContent → value`（`strada-web/src/bridge_element.js:8-15`），以及一个 Android WebView 的 workaround——点击前先去掉 `target`，否则拿不到 URL（`strada-web/src/bridge_element.js:52-61`）。

这三层结构（消息总线 / 组件 / 元素适配）在任何"web 嵌进原生"或"web 与 iframe 通信"的场景都能直接复用。

<details markdown="1">
<summary>English · strada-web: a 250-line bridge</summary>

`Bridge` is the message layer: `send()` increments an id, calls the adapter, stores the callback in a `Map` (`strada-web/src/bridge.js:30-47`); `receive()` looks it up by id (`:49-58`); messages queue until `setAdapter()` flushes them and publishes capabilities as `data-` attributes on `<html>` (`:75-97`).

`BridgeComponent` extends Stimulus's `Controller` and gates loading with a single hook — `static get shouldLoad() { return isStradaNativeApp }` (`strada-web/src/bridge_component.js:8-10`), which Stimulus honours in `application.load()` (`stimulus/src/core/application.ts:56-65`). UA detection is one regex (`strada-web/src/helpers/user_agent.js:1-3`).

`BridgeElement` translates a node into something native can read: a title fallback chain (`data-bridge-title → aria-label → textContent → value`, `strada-web/src/bridge_element.js:8-15`) and an Android WebView workaround that strips `target` before clicking (`:52-61`). Message bus / component / element adapter is a shape you can reuse for any web-in-native or iframe channel.

</details>

## 十一、Turbo 的事件：谁发、发在哪、能不能拦

前面十节都在读"某个机制怎么实现"，但真正会写错代码的地方在更外层：**你在哪个时刻挂钩子**。Turbo 的钩子就是一组 `turbo:*` 事件，它们全部由同一个 `dispatch()` 发出：

```js
// turbo/src/util.js:29-44
export function dispatch(eventName, { target, cancelable, detail } = {}) {
  const event = new CustomEvent(eventName, { cancelable, bubbles: true, composed: true, detail })
  if (target && target.isConnected) target.dispatchEvent(event)
  else document.documentElement.dispatchEvent(event)
  return event
}
```

两个结论直接来自这 16 行：

1. **事件发自"元素自己"（当它还在文档里），否则发自 `document.documentElement`**——不是 `document`。`document.addEventListener` 之所以照样能收到，是因为 `documentElement` 是 `document` 的子节点、事件冒泡上去；但如果你把监听器挂在**一个已被移除的元素**上，就什么也收不到。
2. **`composed: true` 是给 web component 用的**。你的应用如果把某块区域塞进 Shadow DOM，事件仍能穿出来；自己给库发事件时忘了这个标志，下游就收不到（第四节末尾提过同一件事）。

主要事件与它们的发出位置：

| 事件 | 发出位置 | 时机 | 可拦 |
| --- | --- | --- | --- |
| `turbo:click` | `turbo/src/core/session.js:385-389` | 点击通过可导航性检查之后 | 是（`cancelable`） |
| `turbo:before-visit` | `turbo/src/core/session.js:390-394` | 每次 visit 真正开始之前 | 是 |
| `turbo:visit` | `turbo/src/core/session.js:397-400` | visit 已创建、还没请求 | 否 |
| `turbo:before-cache` | `turbo/src/core/session.js:402-404` | 快照进缓存**之前** | 否 |
| `turbo:before-render` | `turbo/src/core/session.js:406-410` | DOM 替换之前 | 是（配合 `resume`） |
| `turbo:before-fetch-request` | `turbo/src/http/fetch_request.js:184-197` | `fetch` 真正发出前 | 是 |
| `turbo:fetch-request-error` | `turbo/src/http/fetch_request.js:200-205` | 网络层失败（非 HTTP 错误码） | 是 |
| `turbo:before-stream-render` | `turbo/src/elements/stream_element.js:43-52` | 每条 `<turbo-stream>` 渲染前 | 是（可换掉 render） |
| `turbo:frame-missing` | `turbo/src/core/frames/frame_controller.js:419` | 响应的整页 HTML 里找不到目标 frame | 否 |

`turbo:before-render` 的 `detail` 是本篇最值得抄的一段——它在 `turbo/src/core/view.js:72` 构造：

```js
const options = {
  resume: this.#resolveInterceptionPromise,
  render: this.renderer.renderElement,
  renderMethod: this.renderer.renderMethod
}
```

也就是说 `event.detail` 里是 `{ newBody, resume, render, renderMethod }`，**没有 `layout`**（这篇稿子写完时我在 `src/` 里 grep 过 `layout`，0 命中）。想在渲染前后做动画的人要的是 `resume`：`preventDefault()` 之后自己决定什么时候调 `event.detail.resume()`，DOM 替换才继续。`render` 允许你换掉"把新 body 换上去"的那个函数本身——这是 Turbo 留给 View Transition 的那道门。

<details markdown="1">
<summary>English · Turbo's events: who fires, where, and what you can cancel</summary>

All `turbo:*` events go through one `dispatch()` (`turbo/src/util.js:29-44`) that sends a `CustomEvent` with `bubbles`/`composed` to **the element if it is still connected, otherwise `document.documentElement`** — not `document`. `document.addEventListener` still works by bubbling; a listener on a detached element gets nothing.

The table maps each event to its dispatch site. The interesting one is `turbo:before-render`: its `detail` is built at `turbo/src/core/view.js:72` as `{ newBody, resume, render, renderMethod }`. There is **no `layout`** key (`layout` has zero occurrences in `src/`). `resume` is the interception promise you call after `preventDefault()`; `render` lets you replace the DOM-swapping function itself, which is the hook view transitions need.

</details>

## 十二、Stimulus 的生命周期：`connect()` 不是第一个

这是全篇最容易写错的顺序。`Context.connect()` 的顺序是这样的：

```ts
// stimulus/src/core/context.ts:40-52
connect() {
  this.bindingObserver.start()
  this.valueObserver.start()
  this.targetObserver.start()
  this.outletObserver.start()

  try {
    this.controller.connect()
  }
}
```

四个 observer 先启动，**然后**才调 `controller.connect()`。所以对"页面加载时就存在"的控制器，实际顺序是：

```text
initialize → xxxValueChanged → xxxTargetConnected → xxxOutletConnected → connect
```

拆卸是反过来的（`stimulus/src/core/context.ts:58-70`）：

```text
disconnect → xxxOutletDisconnected → xxxTargetDisconnected →（value/binding 停止，不再有 xxxValueChanged）
```

三个直接可用的推论：

- **`initialize` 里读不到 target**。`targetObserver` 还没启动，`this.fooTarget` 会抛 "missing target element"。要读 target 就放 `connect()` 或 `fooTargetConnected()`。
- **`xxxValueChanged` 跑在 `connect` 之前**。如果你的 `connect()` 又按"初始状态"覆盖了一遍，就白丢了一次变化通知；正确写法是把"值变了要做什么"只写在 `xxxValueChanged` 里，`connect` 只做与值无关的装配。
- **清理要在 `disconnect`，而不是 `xxxTargetDisconnected`**。后者在 `disconnect` 之后才跑，那时你已经把定时器/订阅拆了，再用它去访问依赖这些资源的东西就会拿到半死状态。反过来，如果某个 DOM 标记是挂在 target 上的，用 `xxxTargetDisconnected` 清最准——它保证 target 已经不在 scope 里了。

属性命名也有三个必须记全的后缀，少一个就静默失效：

| 声明 | 写法 | 少写了会怎样 |
| --- | --- | --- |
| target | `data-<identifier>-target="name"` | 当成普通 data 属性，`this.nameTarget` 抛错 |
| value | `data-<identifier>-<name>-value="1"` | 值为默认（`0`/`false`），`xxxValueChanged` 不触发 |
| outlet | `data-<controller>-<outlet>-outlet="selector"` | `this.xxxOutlet` 为 `undefined` |

还有一个版本相关的细节：`target` 的观察在 v3.2.2 里是**硬编码**的字符串拼接（`stimulus/src/core/target_observer.ts:76` 直接拼 `` `data-${identifier}-target` ``），并没有走 schema 的 `targetAttributeForScope`。所以自定义 schema 能改 value/outlet 的属性名，改不动 target——踩过一次就知道这不是文档里那张对称的表。

<details markdown="1">
<summary>English · Stimulus lifecycle: `connect()` is not first</summary>

`Context.connect()` starts the binding, value, target and outlet observers *before* calling `controller.connect()` (`stimulus/src/core/context.ts:40-52`), so for a controller present at load the real order is `initialize → xxxValueChanged → xxxTargetConnected → xxxOutletConnected → connect`. Teardown is inverted (`:58-70`): `disconnect` runs first, then `xxxOutletDisconnected`, then `xxxTargetDisconnected`; no `xxxValueChanged` fires while tearing down.

Consequences: targets are unreadable in `initialize`; `xxxValueChanged` runs before `connect`, so re-initialising state in `connect` discards the first change; and cleanup that needs a live target belongs in `disconnect`, while DOM markers tied to a target belong in `xxxTargetDisconnected`.

The three attribute suffixes (`-target`, `-value`, `-outlet`) all fail silently if omitted. And in v3.2.2 target observation hardcodes `data-${identifier}-target` (`stimulus/src/core/target_observer.ts:76`) instead of going through the schema, so a custom schema cannot rename targets — unlike values and outlets.

</details>

## 十三、四个"以为开了、其实没开"的开关

**1. `loading="lazy"` 的 frame 没有可调的提前量。** Frame 的懒加载走 `AppearanceObserver`（`turbo/src/core/frames/frame_controller.js:42`、`:54`），而它是**裸的** `new IntersectionObserver(this.intersect)`（`turbo/src/observers/appearance_observer.js:7`）——没有 `rootMargin`、没有 `threshold` 参数。也就是说"出现在视口里（哪怕 1px）"就开始加载，想提前 200px 预取没有开关；能做的只有换 `loading="eager"`（`:82`）或自己写 observer。另外 `loadingStyle` 读的是元素自己的 `loading` 属性（`:539-540`），挂在父容器上不生效。

**2. 链接预取是默认开，不是默认关。** 很多文章写"加 `data-turbo-prefetch` 开启预取"，在 v8.0.23 里恰好相反：唯一的判断是"meta `turbo-prefetch` 是不是 `false`"（`turbo/src/observers/link_prefetch_observer.js:61`），关闭才需要显式写 `data-turbo-prefetch="false"` 或那条 meta。触发是 `mouseenter` 之后等 `PREFETCH_DELAY = 100` 毫秒（`turbo/src/core/drive/prefetch_cache.js:4`），缓存 `cacheTtl = 10 * 1000`（`:49`）。它不用 `IntersectionObserver`，也不用 `requestIdleCallback`——所以"页面里有一百个链接"不会因为可见性而自动预取一百个，只有鼠标划过的那一个。

**3. 自定义 stream action 必须写进那个对象。** `Turbo.StreamActions` 不是类，是 `src/core/streams/stream_actions.js` 里导出的普通对象；`src/index.js:8` 把它挂到 `window.Turbo` 上，`StreamElement#performAction` 再用 `StreamActions[this.action]` 查表（`turbo/src/elements/stream_element.js:98-107`）。所以注册就是赋值，函数里的 `this` 是那个 `<turbo-stream>` 元素（能读 `this.targetElements`、`this.templateContent`）。名字拼错不会有编译期错误，只会在运行时抛 `unknown action`。

**4. 表单能不能收到 stream 响应，看 `Content-Type`，不看 422。** `requestAcceptsTurboStreamResponse` 的条件只有两条（`turbo/src/core/drive/form_submission.js:210-212`）：**非 GET**，或者表单/提交按钮上带 `data-turbo-stream`。满足时 `Accept` 里会追加 `text/vnd.turbo-stream.html`（`:117-119`、`turbo/src/http/fetch_request.js:179-181`）。而 `422` 在 `src/` 里**一次都没出现**——Turbo 只判断 `fetchResponse.succeeded`（`:157-160`），一个 422 的响应体如果 `Content-Type: text/vnd.turbo-stream.html`，照样会被当作 stream 渲染；如果是 `text/html`，它就是一个"失败的页面"。**状态码决定语义的是你的 Rails 控制器，不是 Turbo**。

<details markdown="1">
<summary>English · Four switches you think you flipped</summary>

1. **`loading="lazy"` has no early trigger distance.** Frame laziness uses a bare `new IntersectionObserver(this.intersect)` (`turbo/src/observers/appearance_observer.js:7`, wired at `turbo/src/core/frames/frame_controller.js:42`/`:54`) — no `rootMargin`, no `threshold`. One visible pixel starts the fetch; the only alternative is `loading="eager"` (`:82`). `loadingStyle` reads the element's own `loading` attribute (`:539-540`), so putting it on a wrapper does nothing.
2. **Link prefetch is opt-out.** The only gate is `<meta name="turbo-prefetch" content="false">` or `data-turbo-prefetch="false"` (`turbo/src/observers/link_prefetch_observer.js:61`). It fires 100 ms after `mouseenter` (`turbo/src/core/drive/prefetch_cache.js:4`) and caches for 10 s (`:49`); no `IntersectionObserver`, no `requestIdleCallback`.
3. **Custom stream actions register by assignment.** `Turbo.StreamActions` is a plain exported object (`src/core/streams/stream_actions.js`, exposed at `src/index.js:8`); `performAction` looks up `StreamActions[this.action]` (`turbo/src/elements/stream_element.js:98-107`) with `this` bound to the `<turbo-stream>` element. A typo fails at runtime as `unknown action`.
4. **Stream responses are decided by `Content-Type`, not by 422.** `requestAcceptsTurboStreamResponse` is `!request.isSafe || data-turbo-stream` (`turbo/src/core/drive/form_submission.js:210-212`), which appends `text/vnd.turbo-stream.html` to `Accept` (`:117-119`, `turbo/src/http/fetch_request.js:179-181`). `422` appears nowhere in `src/`; only `fetchResponse.succeeded` is checked (`:157-160`), so a 422 with a turbo-stream body renders as streams, and a 422 with HTML is a failed page. The status code is your controller's decision, not Turbo's.

</details>

## 十四、易错点速查

前面十一节铺完，把"看起来该那样、实际不那样"的点收成一张表。每行都能点回源码。

| # | 易错点 | 实际行为 | 正确做法 | 源码 |
| --- | --- | --- | --- | --- |
| 1 | 在自定义元素构造函数里查 DOM | 元素还没插入文档，查不到子节点 | 初始化全放 `connectedCallback` | `turbo/src/elements/frame_element.js:31-34` |
| 2 | 忘了 `observedAttributes` | `attributeChangedCallback` 不触发，且不报错 | 把要监听的属性列全 | `turbo/src/elements/frame_element.js:28-30` |
| 3 | 以为 `turbo:*` 都发在 `document` 上 | 有目标元素时发在元素上，脱离文档时发在 `documentElement` | 监听取 `document`（冒泡可达）或确认元素还连着 | `turbo/src/util.js:37-41` |
| 4 | 给库发的事件没写 `composed` | Shadow DOM 内外的监听器收不到 | `new CustomEvent(n, { bubbles: true, composed: true })` | `turbo/src/util.js:29-35` |
| 5 | 在 `turbo:before-render` 里读 `detail.layout` | 没有这个键 | 用 `detail.resume` / `detail.render` / `detail.renderMethod` | `turbo/src/core/view.js:72` |
| 6 | 在 `turbo:load` 里绑事件 | 首次加载和每次渲染都会触发，重复绑定 | 用 `{ once: true }`、先移除再添加，或绑在 controller 生命周期上 | `turbo/src/core/session.js:416`、`:420` |
| 7 | 缓存快照前不清理第三方组件 | 返回上一页时图表/编辑器状态"复活"或叠加 | 在 `turbo:before-cache` 里销毁，或给节点加 `data-turbo-temporary` | `turbo/src/core/session.js:402-404`、`turbo/src/observers/cache_observer.js:20-21` |
| 8 | 以为 `data-turbo-refresh-method` 生效 | v8.0.23 只读 `<meta name="turbo-refresh-method">` 与 frame 的 `refresh="morph"` | 写到 `<head>` 的 meta 上 | `turbo/src/core/drive/page_snapshot.js:86-87`、`turbo/src/core/drive/page_view.js:19` |
| 9 | 以为 lazy frame 能调提前量 | 裸 `IntersectionObserver`，无 `threshold`/`rootMargin` | 想控制距离自己写 observer，或改 `eager` | `turbo/src/observers/appearance_observer.js:7` |
| 10 | 把 `loading` 写在 frame 的父容器上 | `loadingStyle` 只读 frame 元素自身属性 | 写在 `<turbo-frame>` 上 | `turbo/src/core/frames/frame_controller.js:539-540` |
| 11 | 以为预取要先开启 | 默认开，只有显式 `false` 才关 | 要关写 `data-turbo-prefetch="false"` 或 meta | `turbo/src/observers/link_prefetch_observer.js:61` |
| 12 | 自定义 stream action 写错名字 | 运行时抛 `unknown action` | 赋值给 `Turbo.StreamActions.xxx`，与 `action=` 完全一致 | `turbo/src/elements/stream_element.js:98-107` |
| 13 | GET 表单期待 stream 响应 | GET 默认不带 `text/vnd.turbo-stream.html` | 加 `data-turbo-stream` | `turbo/src/core/drive/form_submission.js:210-212` |
| 14 | 期待 Turbo 对 422 特殊处理 | `src/` 里没有 422 分支，只看 `succeeded` | 由控制器决定状态码与 `Content-Type` | `turbo/src/http/fetch_request.js:157-160` |
| 15 | 在 `initialize` 里读 `this.xxxTarget` | target observer 尚未启动，直接抛错 | 放 `connect()` 或 `xxxTargetConnected()` | `stimulus/src/core/context.ts:40-52` |
| 16 | 在 `connect()` 里重置 `xxxValue` 相关状态 | `xxxValueChanged` 先于 `connect` 跑，重置会丢掉第一次通知 | 状态初始化写在 `xxxValueChanged` | `stimulus/src/core/context.ts:42` |
| 17 | 在 `disconnect()` 之后还想用 target | `xxxTargetDisconnected` 在 `disconnect` **之后**才跑 | 依赖资源清理放 `disconnect`，DOM 标记清理放 target 回调 | `stimulus/src/core/context.ts:58-70` |
| 18 | value 属性少写 `-value` 后缀 | 静默取默认值，`xxxValueChanged` 不触发 | `data-<id>-<name>-value="..."` | `stimulus/src/core/value_properties.ts:204` |
| 19 | 以为自定义 schema 能改 target 属性名 | target 观察硬编码 `data-<id>-target` | 只有 value/outlet 走 schema | `stimulus/src/core/target_observer.ts:76` |
| 20 | 以为 `once`/`capture`/`passive` 和 `prevent` 一样是过滤器 | 前三个是 `addEventListener` 选项，`prevent`/`stop`/`self` 才是过滤器 | 自定义过滤器用 `Application#registerActionOption` 注册 | `stimulus/src/core/action_descriptor.ts:13-33`、`:76-81` |
| 21 | `MutationObserver` 回调里改 DOM | 触发自身，形成自激循环 | 用 `pause(callback)` 包住改动 | `stimulus/src/mutation-observers/element_observer.ts:36-48` |
| 22 | 后台标签页里用 `requestAnimationFrame` 等一帧 | rAF 被节流到几乎不执行，逻辑挂死 | 先看 `document.visibilityState` | `turbo/src/util.js:51-65` |
| 23 | 以为 `innerHTML` 里的 `<script>` 会执行 | 不会，必须重建节点 | 用 Turbo 的 `activateScriptElement` 那套做法 | `turbo/src/util.js:1-15` |
| 24 | 直接把 `DOMParser` 的结果插进当前文档 | 属于另一个 document | `document.adoptNode()` 后再插 | `turbo/src/core/drive/page_renderer.js:174-178` |

数一下，二十四个坑里只有 3 个（#1、#2、#21）是"不知道就没法治"，其余 21 个都是**知道但记岔了**——这正是把源码当成教材的理由：这些规则在文档里是分散的句子，在代码里是同一条 `dispatch()`、同一个 observer 的启动顺序。

<details markdown="1">
<summary>English · Pitfall cheat sheet</summary>

Twenty-four failure modes, each resolving to a line of source. The interesting split is that only three of them (#1, #2, #21) are "you couldn't have known"; the other 21 are "you knew but misremembered" — a whitelist you forgot to declare, an event that fires on the element rather than `document`, a `detail` key that doesn't exist, a `loading` attribute read from the element rather than its parent, a `-value` suffix you dropped, a teardown order that is the reverse of setup.

Three deserve highlighting because documentation usually states them the other way round: link prefetch is **on by default** (opt out with `data-turbo-prefetch="false"`); `data-turbo-refresh-method` on an element does nothing in v8.0.23 (only the `<meta>` is read); and Turbo has **no 422 branch at all**, so whether a failed form submission renders as streams depends purely on the response `Content-Type`.

</details>

## 十五、给 JS 学习的练习清单

读完不动手，等于没读。按难度排：

| 练习 | 改哪里 | 你会学到 |
| --- | --- | --- |
| 给 Stimulus 加一个 action 修饰符 | `stimulus/src/core/action_descriptor.ts:13-33` | 过滤器签名、`registerActionOption` 的扩展点 |
| 让 `data-action` 支持 `@document` | 同上 `:68-74` 与正则 | 正则捕获组、`eventTarget` 语义 |
| 关掉 MutationObserver 的 `pause`，写一个自激的 controller | 你的应用里 | 为什么需要 `pause`、微任务时序 |
| 把 Turbo 的快照缓存从 10 改成 1，观察后退行为 | `turbo/src/core/drive/page_view.js:10` | 缓存与预览渲染的关系 |
| 在 `head` 里放一个 `data-turbo-track="reload"` 的元素 | 你的 Rails 布局 | tracked signature 触发整页重载 |
| 写一个自定义 stream action | `turbo/src/core/streams/stream_actions.js:4-39` | custom element + 事件替换渲染函数 |
| 把 `blessing.ts` 的 `extend` 换成 `class extends` | `stimulus/src/core/blessing.ts:64-92` | `new.target` 与 `Reflect.construct` 的差别 |
| 用 `turbo:before-render` 的 `detail.resume` 做一次淡出淡入 | 你的应用（配 `detail.render`） | 拦截渲染与"谁负责调 resume" |
| 把 `AppearanceObserver` 换成带 `rootMargin: "200px"` 的版本 | `turbo/src/observers/appearance_observer.js:7` | 裸 IntersectionObserver 与可调提前量的差别 |
| 注册一个 `morph` 风格的 stream action | `Turbo.StreamActions` + `stream_element.js:98-107` | 查表调用、`this` 绑定到元素 |

最后一个建议：**别从 `frame_controller.js`（613 行）开始**。它是全仓库耦合最重的文件，把 Drive 的 FormSubmission、Frames 的 renderer、morph 都串在一起；先读 Drive，再读 Frames，顺序反过来会劝退。

<!-- source-index:begin -->
## 源码索引

对照版本：[`hotwired/turbo@13fc0db0d017d7313ed0cb4729ce9729c2686cef`](https://github.com/hotwired/turbo/tree/13fc0db0d017d7313ed0cb4729ce9729c2686cef) · [`hotwired/stimulus@8cbca6db3b1b2ddb384deb3dd98397d3609d25a0`](https://github.com/hotwired/stimulus/tree/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0) · [`hotwired/strada-web@df1c2b40234286dad55815aaf78b31f8691693e9`](https://github.com/hotwired/strada-web/tree/df1c2b40234286dad55815aaf78b31f8691693e9)。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 仓库 | 文件 | 引用位置 | 源码 |
| --- | --- | --- | --- |
| hotwired/turbo | `src/core/drive/form_submission.js` | L117-L119、L210-L212 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/drive/form_submission.js#L117-L119) |
| hotwired/turbo | `src/core/drive/history.js` | L38-L45 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/drive/history.js#L38-L45) |
| hotwired/turbo | `src/core/drive/page_renderer.js` | L174-L178 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/drive/page_renderer.js#L174-L178) |
| hotwired/turbo | `src/core/drive/page_snapshot.js` | L6-L9、L86-L87 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/drive/page_snapshot.js#L6-L9) |
| hotwired/turbo | `src/core/drive/page_view.js` | L10、L19 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/drive/page_view.js#L10) |
| hotwired/turbo | `src/core/drive/prefetch_cache.js` | L4、L49-L50 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/drive/prefetch_cache.js#L4) |
| hotwired/turbo | `src/core/drive/visit.js` | L392-L400 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/drive/visit.js#L392-L400) |
| hotwired/turbo | `src/core/frames/frame_controller.js` | L42、L54、L82、L419、L539-L540 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/frames/frame_controller.js#L42) |
| hotwired/turbo | `src/core/session.js` | L385-L389、L390-L394、L397-L400、L402-L404、L406-L410、L416、L420 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/session.js#L385-L389) |
| hotwired/turbo | `src/core/streams/stream_actions.js` | L4-L39 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/streams/stream_actions.js#L4-L39) |
| hotwired/turbo | `src/core/view.js` | L72 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/view.js#L72) |
| hotwired/turbo | `src/elements/frame_element.js` | L22-L56 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/elements/frame_element.js#L22-L56) |
| hotwired/turbo | `src/elements/index.js` | L6、L13-L21 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/elements/index.js#L6) |
| hotwired/turbo | `src/elements/stream_element.js` | L43-L52、L98-L107 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/elements/stream_element.js#L43-L52) |
| hotwired/turbo | `src/http/fetch_request.js` | L157-L160、L179-L181、L184-L197、L200-L205 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/http/fetch_request.js#L157-L160) |
| hotwired/turbo | `src/index.js` | L8 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/index.js#L8) |
| hotwired/turbo | `src/observers/appearance_observer.js` | L7 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/observers/appearance_observer.js#L7) |
| hotwired/turbo | `src/observers/cache_observer.js` | L20-L21 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/observers/cache_observer.js#L20-L21) |
| hotwired/turbo | `src/observers/link_prefetch_observer.js` | L61 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/observers/link_prefetch_observer.js#L61) |
| hotwired/turbo | `src/observers/stream_observer.js` | L5 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/observers/stream_observer.js#L5) |
| hotwired/turbo | `src/util.js` | L1-L15、L23-L27、L29-L44、L51-L65、L71-L73、L150-L158 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/util.js#L1-L15) |
| hotwired/stimulus | `src/core/action.ts` | L78-L90 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/action.ts#L78-L90) |
| hotwired/stimulus | `src/core/action_descriptor.ts` | L13-L33、L44-L45、L76-L81 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/action_descriptor.ts#L13-L33) |
| hotwired/stimulus | `src/core/application.ts` | L52-L54、L56-L65 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/application.ts#L52-L54) |
| hotwired/stimulus | `src/core/binding.ts` | L70-L72 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/binding.ts#L70-L72) |
| hotwired/stimulus | `src/core/blessing.ts` | L10-L19、L43-L54、L64-L92 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/blessing.ts#L10-L19) |
| hotwired/stimulus | `src/core/context.ts` | L40-L52、L58-L70 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/context.ts#L40-L52) |
| hotwired/stimulus | `src/core/dispatcher.ts` | L8 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/dispatcher.ts#L8) |
| hotwired/stimulus | `src/core/event_listener.ts` | L3-L44、L50-L56、L59-L72 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/event_listener.ts#L3-L44) |
| hotwired/stimulus | `src/core/module.ts` | L10-L17 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/module.ts#L10-L17) |
| hotwired/stimulus | `src/core/scope_observer.ts` | L17-L18、L60-L76 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/scope_observer.ts#L17-L18) |
| hotwired/stimulus | `src/core/target_observer.ts` | L51-L56、L76 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/target_observer.ts#L51-L56) |
| hotwired/stimulus | `src/core/value_properties.ts` | L33-L58、L204、L235-L283 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/value_properties.ts#L33-L58) |
| hotwired/stimulus | `src/mutation-observers/element_observer.ts` | L36-L48、L50-L56、L76-L91 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/mutation-observers/element_observer.ts#L36-L48) |
| hotwired/stimulus | `src/mutation-observers/value_list_observer.ts` | L17-L25 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/mutation-observers/value_list_observer.ts#L17-L25) |
| hotwired/strada-web | `src/bridge.js` | L30-L47、L49-L58、L75-L97 | [查看](https://github.com/hotwired/strada-web/blob/df1c2b40234286dad55815aaf78b31f8691693e9/src/bridge.js#L30-L47) |
| hotwired/strada-web | `src/bridge_component.js` | L8-L10 | [查看](https://github.com/hotwired/strada-web/blob/df1c2b40234286dad55815aaf78b31f8691693e9/src/bridge_component.js#L8-L10) |
| hotwired/strada-web | `src/bridge_element.js` | L8-L15、L52-L61 | [查看](https://github.com/hotwired/strada-web/blob/df1c2b40234286dad55815aaf78b31f8691693e9/src/bridge_element.js#L8-L15) |
| hotwired/strada-web | `src/helpers/user_agent.js` | L1-L3 | [查看](https://github.com/hotwired/strada-web/blob/df1c2b40234286dad55815aaf78b31f8691693e9/src/helpers/user_agent.js#L1-L3) |

<!-- source-index:end -->