---
title: "用一个不到一万行的前端代码库学 JS：Hotwire 里的 10 个模式"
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

下面 11 个模式，每个都给：源码位置 → 它解决了什么 → 对应哪个标准 API → 你在业务代码里该怎么用。

## TL;DR

- **三种"发现 DOM"的世界观**：Turbo 用自定义元素（`customElements.define`），Stimulus 用 `MutationObserver` 扫描属性，Strada 用 `document.dispatchEvent` 广播。选哪一种，取决于"谁先存在"。
- **最值钱的三个冷门 API**：`addEventListener(name, objectWithHandleEvent)`（省闭包）、`MutationObserver` 的 `pause`/`takeRecords`（防自激）、`requestAnimationFrame` 与 `setTimeout(0)` 的可见性分支（后台标签页）。
- **元编程的正确用法在 `blessing.ts`**：`Reflect.construct` + 能力探测 + 影子类，替换掉你类上的方法而不改你的类。
- **Strada 只有 250 行**，是"如何让网页和原生 App 通信"的最小完整实现：消息 id、pending callbacks、UA 探测。

<details markdown="1">
<summary>English · TL;DR</summary>

- **Three ways to discover the DOM:** Turbo uses custom elements (`customElements.define`), Stimulus scans attributes with `MutationObserver`, Strada broadcasts with `document.dispatchEvent`. Which one you pick depends on what exists first.
- **The three most valuable under-used APIs:** `addEventListener(name, objectWithHandleEvent)` (no closures), `MutationObserver`'s `pause`/`takeRecords` (no self-triggering), and the `requestAnimationFrame` vs `setTimeout(0)` visibility branch (background tabs).
- **Metaprogramming done right is `blessing.ts`:** `Reflect.construct`, a capability probe, and a shadow class, so you replace methods without mutating the user's class.
- **Strada is 250 lines**: a complete minimal web↔native bridge with message ids, pending callbacks and UA sniffing.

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
<summary>English · `DOMParser` and `<template>`</summary>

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

## 十一、给 JS 学习的练习清单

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

最后一个建议：**别从 `frame_controller.js`（613 行）开始**。它是全仓库耦合最重的文件，把 Drive 的 FormSubmission、Frames 的 renderer、morph 都串在一起；先读 Drive，再读 Frames，顺序反过来会劝退。

<!-- source-index:begin -->

## 源码索引

对照版本：[`hotwired/turbo@13fc0db0d017d7313ed0cb4729ce9729c2686cef`](https://github.com/hotwired/turbo/tree/13fc0db0d017d7313ed0cb4729ce9729c2686cef) · [`hotwired/stimulus@8cbca6db3b1b2ddb384deb3dd98397d3609d25a0`](https://github.com/hotwired/stimulus/tree/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0) · [`hotwired/strada-web@df1c2b40234286dad55815aaf78b31f8691693e9`](https://github.com/hotwired/strada-web/tree/df1c2b40234286dad55815aaf78b31f8691693e9)。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 仓库 | 文件 | 引用位置 | 源码 |
| --- | --- | --- | --- |
| hotwired/turbo | `src/elements/frame_element.js` | L22-L56、L31-L34 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/elements/frame_element.js#L22-L56) |
| hotwired/turbo | `src/elements/index.js` | L6、L13-L21 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/elements/index.js#L6) |
| hotwired/stimulus | `src/core/event_listener.ts` | L3-L44、L50-L56、L59-L72 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/event_listener.ts#L3-L44) |
| hotwired/stimulus | `src/mutation-observers/element_observer.ts` | L36-L48、L50-L56、L76-L91 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/mutation-observers/element_observer.ts#L36-L48) |
| hotwired/stimulus | `src/core/target_observer.ts` | L51-L56 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/target_observer.ts#L51-L56) |
| hotwired/stimulus | `src/core/binding.ts` | L70-L72 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/binding.ts#L70-L72) |
| hotwired/turbo | `src/util.js` | L1-L15、L23-L27、L29-L44、L51-L65、L71-L73、L150-L158 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/util.js#L1-L15) |
| hotwired/stimulus | `src/core/scope_observer.ts` | L17-L18、L60-L76 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/scope_observer.ts#L17-L18) |
| hotwired/stimulus | `src/core/module.ts` | L10-L17 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/module.ts#L10-L17) |
| hotwired/stimulus | `src/mutation-observers/value_list_observer.ts` | L17-L25 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/mutation-observers/value_list_observer.ts#L17-L25) |
| hotwired/turbo | `src/observers/stream_observer.js` | L5 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/observers/stream_observer.js#L5) |
| hotwired/stimulus | `src/core/dispatcher.ts` | L8 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/dispatcher.ts#L8) |
| hotwired/turbo | `src/core/drive/visit.js` | L392-L400 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/drive/visit.js#L392-L400) |
| hotwired/turbo | `src/core/drive/page_snapshot.js` | L6-L9 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/drive/page_snapshot.js#L6-L9) |
| hotwired/turbo | `src/elements/stream_element.js` | L43-L52 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/elements/stream_element.js#L43-L52) |
| hotwired/turbo | `src/core/drive/page_renderer.js` | L174-L178 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/drive/page_renderer.js#L174-L178) |
| hotwired/stimulus | `src/core/action_descriptor.ts` | L13-L33、L44-L45、L76-L80 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/action_descriptor.ts#L13-L33) |
| hotwired/stimulus | `src/core/action.ts` | L78-L90 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/action.ts#L78-L90) |
| hotwired/stimulus | `src/core/value_properties.ts` | L33-L58、L235-L283 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/value_properties.ts#L33-L58) |
| hotwired/turbo | `src/core/drive/history.js` | L38-L45 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/drive/history.js#L38-L45) |
| hotwired/stimulus | `src/core/blessing.ts` | L10-L19、L43-L54、L64-L92、L65-L76、L78-L92 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/blessing.ts#L10-L19) |
| hotwired/strada-web | `src/bridge.js` | L30-L47、L49-L58、L75-L97、L78-L88 | [查看](https://github.com/hotwired/strada-web/blob/df1c2b40234286dad55815aaf78b31f8691693e9/src/bridge.js#L30-L47) |
| hotwired/strada-web | `src/bridge_component.js` | L8-L10 | [查看](https://github.com/hotwired/strada-web/blob/df1c2b40234286dad55815aaf78b31f8691693e9/src/bridge_component.js#L8-L10) |
| hotwired/stimulus | `src/core/application.ts` | L56-L65 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/application.ts#L56-L65) |
| hotwired/strada-web | `src/helpers/user_agent.js` | L1-L3 | [查看](https://github.com/hotwired/strada-web/blob/df1c2b40234286dad55815aaf78b31f8691693e9/src/helpers/user_agent.js#L1-L3) |
| hotwired/strada-web | `src/bridge_element.js` | L8-L15、L52-L61 | [查看](https://github.com/hotwired/strada-web/blob/df1c2b40234286dad55815aaf78b31f8691693e9/src/bridge_element.js#L8-L15) |
| hotwired/turbo | `src/core/drive/page_view.js` | L10 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/drive/page_view.js#L10) |
| hotwired/turbo | `src/core/streams/stream_actions.js` | L4-L39 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/streams/stream_actions.js#L4-L39) |

<!-- source-index:end -->