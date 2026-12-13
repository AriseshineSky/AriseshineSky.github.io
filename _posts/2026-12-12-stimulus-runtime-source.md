---
title: "Stimulus 的 3600 行：HTML 是状态，MutationObserver 是调度器"
date: 2026-12-12 21:00:00 -0600
categories: [hotwire-source, stimulus]
tags: [hotwire, stimulus, javascript, dom, mutation-observer, source-reading]
description: >-
  Stimulus 3.2.2 去掉测试只有 3611 行（src/core 2763 行 + 观察器与 Multimap 843 行），是读前端的理想样本：
  没有虚拟 DOM、没有编译期，只有 MutationObserver、WeakMap 和一套把 HTML 属性解释成对象的观察者栈。
  按"发现 → 标识 → 接线 → 分发 → 取值"的顺序读一遍源码，每一层都给出 file:line。
---

> 本栏目第 1 篇 · 素材：`hotwired/stimulus` v3.2.2（commit `8cbca6db3b1b2ddb384deb3dd98397d3609d25a0`），TypeScript，去掉测试 3611 行（`src/core` 2763 行，`src/mutation-observers` 与 `src/multimap` 843 行），含测试共 7564 行 / 97 个文件。
> 专栏导航：[Hotwire 源码精读](/learning/hotwire/)。

Stimulus 的定位经常被误会成"轻量版 React"。它其实解决的是另一个问题：**HTML 已经是状态的存放处了，只缺一层把 DOM 属性翻译成对象行为的胶水**。整个框架没有虚拟 DOM、没有模板编译、没有组件树，启动时只做一件事——盯着 `data-*` 属性，变了就重建相应的对象。

这种"少"正是它适合拿来学 JS 的原因：每一个文件都只有一个主题，每个主题都对应一个原生的浏览器 API。下面按数据流读一遍。

## TL;DR

- **只有一个全局观察者**：`Router.start()` 只启动一个 `ScopeObserver`，它底下是一条 `ValueListObserver → TokenListObserver → AttributeObserver → ElementObserver` 的委托链，最底下才是唯一的 `MutationObserver`（`src/core/router.ts:46-52`、`src/mutation-observers/element_observer.ts:25`）。
- **"标识符"是字符串 token，不是对象**：`data-controller="a b"` 被切成 token，每个 token 对应一个 `Scope`；`Scope` 缓存在 `WeakMap<Element, Map<string, Scope>>` 里，并用引用计数决定 connect/disconnect（`src/core/scope_observer.ts:17-18`、`src/core/scope_observer.ts:60-76`）。
- **动作是属性解析出来的**：一条 `data-action` 用一个带 7 个捕获组的正则拆成 eventName / keyFilter / eventTarget / identifier / methodName / eventOptions（`src/core/action_descriptor.ts:44-66`）。
- **监听器按 (target, event, options) 去重**：`Dispatcher` 用 `eventName:options...` 作 cacheKey，同一种事件在一个目标上只挂一个真实的监听器，多个 binding 复用它；监听器本身是个带 `handleEvent` 的对象（`src/core/dispatcher.ts:113-121`、`src/core/event_listener.ts:3-18`）。
- **值是属性描述符生成的**：`static values = {...}` 被 `Object.defineProperty` 翻译成 `xxxValue` getter/setter 加 `hasXxx`，类型转换由表驱动的 reader/writer 完成（`src/core/value_properties.ts:33-58`、`src/core/value_properties.ts:235-283`）。

<details markdown="1">
<summary>English · TL;DR</summary>

- **One global observer.** `Router.start()` starts a single `ScopeObserver`; below it a delegation chain runs `ValueListObserver → TokenListObserver → AttributeObserver → ElementObserver`, and only the bottom one owns a `MutationObserver` (`src/core/router.ts:46-52`, `src/mutation-observers/element_observer.ts:25`).
- **Identifiers are string tokens.** `data-controller="a b"` is split into tokens, each mapping to a `Scope`, cached in `WeakMap<Element, Map<string, Scope>>` and reference-counted to decide connect/disconnect (`src/core/scope_observer.ts:17-18`, `src/core/scope_observer.ts:60-76`).
- **Actions are parsed from an attribute.** One `data-action` string is decomposed by a seven-group regex into eventName / keyFilter / eventTarget / identifier / methodName / eventOptions (`src/core/action_descriptor.ts:44-66`).
- **Listeners are deduplicated per (target, event, options).** `Dispatcher` keys them by `eventName:options…`, so many bindings share one real listener — which is an object with `handleEvent` (`src/core/dispatcher.ts:113-121`, `src/core/event_listener.ts:3-18`).
- **Values are generated property descriptors.** `static values` becomes `xxxValue` getters/setters plus `hasXxx`, with table-driven readers and writers (`src/core/value_properties.ts:33-58`, `src/core/value_properties.ts:235-283`).

</details>

## 一、启动：两个对象，一条观察链

`Application` 是唯一的入口。构造函数里只做三件事：存 element 与 schema、建 `Dispatcher`、建 `Router`（`src/core/application.ts:25-31`）。`start()` 先等 DOM 就绪（`src/core/application.ts:110-118`），然后依次启动 dispatcher 和 router（`src/core/application.ts:33-39`）。

`Router` 自己几乎不干活，它是"标识符 → Module"的登记处，真正的发现工作全部交给 `ScopeObserver`（`src/core/router.ts:15-20`、`src/core/router.ts:46-52`）。有两处设计值得注意：

1. **schema 是注入的**。所有属性名（`data-controller`、`data-action`、`data-target`）都由 `defaultSchema` 提供，替换 schema 就能换一套命名（`src/core/schema.ts:10-34`）。这不是配置洁癖——它是让 `Scope`、`Dispatcher`、`BindingObserver` 都不直接写死属性名的前提。
2. **`load()` 有门槛**：`controllerConstructor.shouldLoad` 为假的控制器不会被注册（`src/core/application.ts:56-65`）。Strada 后来就用这个钩子做"只在原生壳里加载"（本栏目第 3 篇会讲到）。

<details markdown="1">
<summary>English · Boot: two objects and one observer chain</summary>

`Application` is the only entry point: it stores the element and schema, builds a `Dispatcher` and a `Router` (`src/core/application.ts:25-31`), waits for the DOM (`src/core/application.ts:110-118`), then starts both (`src/core/application.ts:33-39`).

`Router` is little more than a registry from identifier to `Module`; discovery belongs to `ScopeObserver` (`src/core/router.ts:15-20`, `src/core/router.ts:46-52`). Two details matter: the **schema is injected**, so no component hard-codes attribute names (`src/core/schema.ts:10-34`), and **`load()` has a gate** — controllers whose `shouldLoad` is false are never registered (`src/core/application.ts:56-65`), a hook Strada later uses to load only inside a native shell.

</details>

## 二、发现：四层委托，一个 MutationObserver

这是整个框架最值得读的一段，因为它把一个复杂需求（"DOM 里任何位置出现 `data-controller` 都要知道"）拆成了四层单职责对象：

| 层 | 职责 | 关心的输入 |
| --- | --- | --- |
| `ElementObserver` | 维护"哪些元素匹配"的集合，处理增删与属性变化 | 一个 `matchElement` 谓词 |
| `AttributeObserver` | 只看某一个属性名 | 属性名 |
| `TokenListObserver` | 把属性值切成 token，算出"哪些 token 是新的" | 以空格分隔的列表 |
| `ValueListObserver` | 把 token 解析成对象（Scope / Action / Value） | 解析函数 |

四层的接缝在 `ElementObserver.refresh()`：它把"当前匹配集合"和"已知集合"做差，先删后加（`src/mutation-observers/element_observer.ts:58-72`）。这个"先算集合差、再收敛"的写法，是后面所有增量逻辑的基础。

三个容易被忽略但很实用的细节：

- **`elementIsActive`**：元素虽然被创建，但如果和观察根不在同一个 document（比如在另一个 `DocumentFragment` 里），就不算匹配（`src/mutation-observers/element_observer.ts:145-151`）。
- **`pause(callback)`**：回调执行期间先 `disconnect()` 观察器，执行完再重新 `observe()`（`src/mutation-observers/element_observer.ts:36-48`）。这就是为什么你在 `connect()` 里改 DOM 不会触发自己（死循环）——`TargetObserver` 把 connect 回调包在 `pause` 里（`src/core/target_observer.ts:51-56`）。
- **`takeRecords()`**：`stop()` 时先丢掉未处理的记录再断开（`src/mutation-observers/element_observer.ts:50-56`），避免停止后又被旧快照回调一次。

`TokenListObserver` 里还有一个漂亮的细节：属性值变化时不是全部重算，而是用 `zip` 找到第一个不同的位置，只把后半段算作 unmatched/matched（`src/mutation-observers/token_list_observer.ts:89-101`、`src/mutation-observers/token_list_observer.ts:118-125`）。所以把 `data-controller="a b"` 改成 `data-controller="b a"` 会让两个 token 都先断开再连回（顺序变了），而改成 `data-controller="a b c"` 只处理新增的那个 `c`。

<details markdown="1">
<summary>English · Discovery: four delegations, one MutationObserver</summary>

The most instructive stretch of the codebase turns one requirement — notice `data-controller` wherever it appears — into four single-purpose layers: `ElementObserver` (the matched set plus diffs), `AttributeObserver` (one attribute), `TokenListObserver` (split into tokens, compute what changed), `ValueListObserver` (parse tokens into objects).

The seam is `ElementObserver.refresh()`, which diffs the matched set against the known set and converges by removing then adding (`src/mutation-observers/element_observer.ts:58-72`).

Three easy-to-miss details: `elementIsActive` rejects elements outside the observed document (`:145-151`); `pause(callback)` disconnects during a callback so your `connect()` can't re-trigger itself (`:36-48`, used at `src/core/target_observer.ts:51-56`); `takeRecords()` drops stale queued records before stopping (`:50-56`).

And `TokenListObserver` only recomputes from the first differing index (`src/mutation-observers/token_list_observer.ts:89-101`, `:118-125`), so reordering tokens disconnects and reconnects, while appending one connects only that one.

</details>

## 三、标识：Scope、引用计数与"多重身份"

一个元素可以同时是多个控制器的作用域，`data-controller="a b"` 就是两个 `Scope`。`ScopeObserver` 用两个 WeakMap 管理这件事：`WeakMap<Element, Map<identifier, Scope>>` 负责同一元素上的多个 scope，`WeakMap<Scope, number>` 记录引用计数（`src/core/scope_observer.ts:17-18`）。

计数只在 0→1 和 1→0 时通知 `Router`（`src/core/scope_observer.ts:60-76`）。为什么需要计数？因为 token 可能被反复匹配/取消匹配；如果不计数，`data-controller="a a"`（或属性被临时改写）就会让同一个 scope 反复 connect。而用 WeakMap 是保证元素被移除后 scope 能被回收——这是"伴生数据"的标准解法。

`Router` 侧也是两个容器：`Multimap<string, Scope>` 存"还没人接管的 scope"，`Map<string, Module>` 存"已注册的控制器"（`src/core/router.ts:12-19`）。这两者的交汇点是 `connectModule`：注册一个控制器时，回头把已经存在的 scope 全部接上（`src/core/router.ts:118-122`）。也就是说，**控制器注册晚于 DOM 出现也没关系**。

`Scope` 本身是"装饰器容器"：`TargetSet`、`ClassMap`、`DataMap`、`OutletSet` 都是在构造时挂上去的（`src/core/scope.ts:10-26`）。判断"这个元素属不属于我"用的是 `closest`：

```
containsElement = (element) => element.closest(this.controllerSelector) === this.element
```

`src/core/scope.ts:39-41`。这一行的含义是：从元素往上找最近的、带同名 `data-controller` 的祖先，如果就是我自己，那我才是它的作用域——嵌套控制器因此**不会**互相抢 target。

<details markdown="1">
<summary>English · Identity: Scope, reference counting, multiple roles</summary>

One element can be the scope of several controllers. `ScopeObserver` keeps two WeakMaps: one mapping element to identifier-to-`Scope`, another counting references (`src/core/scope_observer.ts:17-18`), notifying the router only on 0→1 and 1→0 (`:60-76`). Counting prevents repeated connect/disconnect when a token is matched and unmatched in sequence; WeakMaps make the whole thing collectable when the element goes away.

The router mirrors this with `Multimap<string, Scope>` for unclaimed scopes and `Map<string, Module>` for registered controllers (`src/core/router.ts:12-19`); `connectModule` replays existing scopes into a newly registered controller (`:118-122`), so registration order doesn't matter.

`Scope` is a container of decorators composed in its constructor (`src/core/scope.ts:10-26`), and ownership is decided by one line using `closest` (`:39-41`): walk up to the nearest same-identifier ancestor and check it's me — which is exactly why nested controllers don't steal each other's targets.

</details>

## 四、接线：一条 `data-action` 是怎么变成函数的

解析发生在 `parseActionDescriptorString`。正则的注释直接标了捕获组编号，是整个仓库最坦白的一段代码（`src/core/action_descriptor.ts:44-45`）：

```
/^(?:(?:([^.]+?)\+)?(.+?)(?:\.(.+?))?(?:@(window|document))?->)?(.+?)(?:#([^:]+?))(?::(.+))?$/
```

按组读出来就是 `keyFilter + eventName . eventFilter @eventTarget -> identifier #methodName : options`。有两处特判：keyFilter 只对 `keydown` / `keyup` / `keypress` 有效，否则会被并入事件名当作 `eventName.keyFilter`（`src/core/action_descriptor.ts:53-56`）；options 用 `token.replace(/^!/, "")` 加 `!/^!/.test(token)` 把 `!prevent` 翻译成 `{ prevent: false }`（`src/core/action_descriptor.ts:76-80`）。

解析结果装进 `Action`，它顺便算好了默认事件名（`click`、`submit`、`keydown` 等，见文件末尾的 `defaultEventNames` 表）。参数不在这里解析——`Action.params` 是 getter，每次访问都用 `^data-<identifier>-(.+)-param$` 扫一遍元素属性（`src/core/action.ts:78-90`）。这意味着参数是"用的时候才读"，所以 agent/人在运行时改 `data-xxx-param` 会立刻生效。

修饰符（`stop`、`prevent`、`self`）不是硬编码的，而是一张可扩展的表：`defaultActionDescriptorFilters` 里每个过滤器的签名都是 `({ event, value, element, controller }) => boolean`，`application.registerActionOption()` 可以再注册（`src/core/action_descriptor.ts:13-33`、`src/core/application.ts:52-54`）。运行时由 `Binding.applyEventModifiers` 依次调用，任意一个返回 false 就不执行方法（`src/core/binding.ts:50-68`）。

<details markdown="1">
<summary>English · Wiring: from a `data-action` string to a function call</summary>

Parsing lives in `parseActionDescriptorString`, whose regex is annotated with capture-group numbers (`src/core/action_descriptor.ts:44-45`). Groups read as `keyFilter + eventName . eventFilter @eventTarget -> identifier #methodName : options`, with two special cases: the key filter only applies to `keydown`/`keyup`/`keypress` (`:53-56`), and options parse `!prevent` into `{ prevent: false }` via `!/^!/.test(token)` (`:76-80`).

The result becomes an `Action`, which also resolves a default event name per tag. Params are *not* parsed here: `Action.params` is a getter that scans attributes with `^data-<identifier>-(.+)-param$` on each access (`src/core/action.ts:78-90`), so runtime attribute changes take effect immediately.

Modifiers are an extensible table rather than hard-coded branches: each filter is `({ event, value, element, controller }) => boolean`, and `application.registerActionOption()` adds more (`src/core/action_descriptor.ts:13-33`, `src/core/application.ts:52-54`). `Binding.applyEventModifiers` runs them in order (`src/core/binding.ts:50-68`).

</details>

## 五、分发：一个事件只挂一次

`Dispatcher` 的结构是 `Map<EventTarget, Map<cacheKey, EventListener>>`（`src/core/dispatcher.ts:8`）。cacheKey 由事件名加排序后的 options 拼成，false 用 `!` 前缀区分（`src/core/dispatcher.ts:113-121`）：

```
["click", "capture", "!once"]  →  "click:capture:!once"
```

于是 100 个 controller 在 document 上都监听 `click` 时，真正调用 `addEventListener` 只有一次。

真正挂上去的东西值得单独看：`EventListener implements EventListenerObject`，把 `this` 作为第二个参数传给 `addEventListener`（`src/core/event_listener.ts:16-22`）。浏览器会调用它的 `handleEvent(event)`——这是 DOM 里最冷门但最省内存的监听器写法：不需要为每个绑定创建闭包。

`handleEvent` 里对每个 binding 按 `index` 排序后依次调用（`src/core/event_listener.ts:34-56`）。index 是 token 在属性里的位置，这就保证了 `data-action="a#one b#two"` 的执行顺序与书写顺序一致，而不是与注册顺序一致。

三个"事件被改造"的地方，读源码时最容易错过：

- `prepareActionEvent` 用 `Object.assign(event, { params })` 把参数挂到原生事件对象上（`src/core/binding.ts:70-72`），所以 `event.params.id` 能用。
- `extendEvent` 动态补一个 `immediatePropagationStopped` 标志并重写 `stopImmediatePropagation`（`src/core/event_listener.ts:59-72`），因为 DOM 没有暴露这个状态，而 Stimulus 需要它来在多个 binding 之间中断。
- `willBeInvokedByEvent` 负责"不是我就别管"：键盘/鼠标过滤器、`this.element === eventTarget`、以及 `scope.containsElement` 三重判断（`src/core/binding.ts:86-104`）。

<details markdown="1">
<summary>English · Dispatch: one listener per event</summary>

`Dispatcher` keeps `Map<EventTarget, Map<cacheKey, EventListener>>` (`src/core/dispatcher.ts:8`); the key is the event name plus sorted options, with `!` marking false (`:113-121`), so a hundred controllers listening for `click` on document still produce a single `addEventListener`.

What gets registered is an `EventListener` implementing `EventListenerObject`, passing `this` to `addEventListener` (`src/core/event_listener.ts:16-22`). The browser calls `handleEvent` — the least-known, lowest-allocation listener form, since no per-binding closure is created.

Inside, bindings run sorted by `index` (`:34-56`), where index is the token position inside the attribute, so `data-action="a#one b#two"` executes in written order.

Three places rewrite the event: `prepareActionEvent` merges params onto the event with `Object.assign` (`src/core/binding.ts:70-72`); `extendEvent` adds and overrides `immediatePropagationStopped` / `stopImmediatePropagation` because the DOM doesn't expose them (`src/core/event_listener.ts:59-72`); and `willBeInvokedByEvent` decides ownership via filters and `containsElement` (`src/core/binding.ts:86-104`).

</details>

## 六、取值：属性描述符当编译器用

`static values = { count: Number }` 这种写法不是语法糖，它就是"在类上生成 getter/setter"。`ValuePropertiesBlessing` 返回一个 `PropertyDescriptorMap`，里面 `[name].get/set` 直接读写 `data-*-value` 属性（`src/core/value_properties.ts:33-58`）。

类型系统是一张表加两个函数表：`readers` 把字符串转成目标类型，`writers` 反向（`src/core/value_properties.ts:235-283`）。三个细节能解释你遇到的怪现象：

- `number` reader 先 `replace(/_/g, "")`（`src/core/value_properties.ts:250-252`）——所以 `data-x-count-value="1_000"` 是合法的。
- `boolean` 的唯一假值是 `"0"` 和 `"false"`（大小写不敏感）（`src/core/value_properties.ts:246-248`），`""` 是 true。
- `array` / `object` 走 `JSON.parse`，解析失败会在 `xxxValueChanged` 里抛错，错误消息被包上控制器与值名（`src/core/value_observer.ts:82-105`）。

默认值的触发时机也值得记：`ValueObserver.start()` 会主动为"有默认值且属性不存在"的值调用一次 `xxxChanged`（`src/core/value_observer.ts:74-80`）。这就是为什么 `static values = { open: { type: Boolean, default: false } }` 在 `connect()` 之前就能收到 `openValueChanged(false, undefined)`。

最后一层是 `blessing.ts`：它把上面这些 `PropertyDescriptorMap` 合并后应用到构造函数上，并且**不修改你的类**，而是造一个影子类：

- 用 `Reflect.construct(constructor, arguments, new.target)` 转发构造（`src/core/blessing.ts:65-76`）——这是在不丢 `new.target` 的前提下包装构造函数的正解；
- 先跑一个 `testReflectExtension()` 做能力探测，失败则退回 `class extends` 写法（`src/core/blessing.ts:78-92`）；
- 合并描述符时保留你手写的 getter/setter（`src/core/blessing.ts:43-54`）。

<details markdown="1">
<summary>English · Values: property descriptors as a poor man's compiler</summary>

`static values = { count: Number }` generates getters and setters. `ValuePropertiesBlessing` returns a `PropertyDescriptorMap` whose `get`/`set` read and write `data-*-value` (`src/core/value_properties.ts:33-58`).

Types are a table plus two function tables (`:235-283`). Three details explain odd behaviour: `number` strips underscores (`:250-252`), so `"1_000"` parses; `boolean` is false only for `"0"` and `"false"` (`:246-248`), so `""` is true; `array`/`object` go through `JSON.parse` and failures are re-thrown with controller and value names attached (`src/core/value_observer.ts:82-105`).

Defaults fire eagerly: `ValueObserver.start()` invokes `xxxChanged` for values that have a default but no attribute (`:74-80`), which is why you see `openValueChanged(false, undefined)` before `connect()`.

Finally `blessing.ts` merges those descriptor maps into a **shadow class** rather than mutating yours: `Reflect.construct(constructor, arguments, new.target)` forwards construction (`src/core/blessing.ts:65-76`), a `testReflectExtension()` capability probe falls back to `class extends` (`:78-92`), and your own getters/setters win when descriptors are merged (`:43-54`).

</details>

## 七、怎么读这 3600 行

推荐顺序（每步都能独立跑起来）：

1. `application.ts` → `router.ts`：先把"谁是唯一入口"钉死。
2. `element_observer.ts`：只读这一个文件，理解集合差分与 `pause`。
3. `token_list_observer.ts` → `value_list_observer.ts`：理解 token 身份与解析缓存（`WeakMap<Token, ParseResult>`，`src/mutation-observers/value_list_observer.ts:17-25`）。
4. `scope.ts` + `target_set.ts`：理解"归属"这件事只靠 `closest`。
5. `action_descriptor.ts` → `action.ts` → `binding.ts` → `dispatcher.ts` → `event_listener.ts`：完整走一条事件。
6. `value_properties.ts` → `blessing.ts`：最后读元编程，因为它们最"魔法"，也最容易劝退。

读的时候建议把 `Multimap`（`src/multimap/multimap.ts:3-55`）和 `selectors.ts`（一个 3 行的文件，`src/core/selectors.ts:1-3`）也看掉——它们是理解 `scope` 与 target 查找的钥匙，而 `[attr~="token"]` 这个选择器语法很多人从没用过。

如果要对照，本博客的 [Turbo 学习笔记](/learning/turbo/) 讲的是语义层（Drive / Frames / Streams 在 Rails 里怎么用）；本栏目第 2 篇则读 Turbo 的 Drive，那里是**纯 JS + 自定义元素**的另一套组织方式，读完可以对照"同一个作者团队为什么在两个库里选了完全不同的发现机制"。

<!-- source-index:begin -->

## 源码索引

对照版本：[`hotwired/stimulus@8cbca6db3b1b2ddb384deb3dd98397d3609d25a0`](https://github.com/hotwired/stimulus/tree/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0)（Stimulus 3.2.2）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `src/core/router.ts` | L12-L19、L15-L20、L46-L52、L118-L122 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/router.ts#L12-L19) |
| `src/mutation-observers/element_observer.ts` | L25、L36-L48、L50-L56、L58-L72、L145-L151 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/mutation-observers/element_observer.ts#L25) |
| `src/core/scope_observer.ts` | L17-L18、L60-L76 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/scope_observer.ts#L17-L18) |
| `src/core/action_descriptor.ts` | L13-L33、L44-L45、L44-L66、L53-L56、L76-L80 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/action_descriptor.ts#L13-L33) |
| `src/core/dispatcher.ts` | L8、L113-L121 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/dispatcher.ts#L8) |
| `src/core/event_listener.ts` | L3-L18、L16-L22、L34-L56、L59-L72 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/event_listener.ts#L3-L18) |
| `src/core/value_properties.ts` | L33-L58、L235-L283、L246-L248、L250-L252 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/value_properties.ts#L33-L58) |
| `src/core/application.ts` | L25-L31、L33-L39、L52-L54、L56-L65、L110-L118 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/application.ts#L25-L31) |
| `src/core/schema.ts` | L10-L34 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/schema.ts#L10-L34) |
| `src/core/target_observer.ts` | L51-L56 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/target_observer.ts#L51-L56) |
| `src/mutation-observers/token_list_observer.ts` | L89-L101、L118-L125 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/mutation-observers/token_list_observer.ts#L89-L101) |
| `src/core/scope.ts` | L10-L26、L39-L41 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/scope.ts#L10-L26) |
| `src/core/action.ts` | L78-L90 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/action.ts#L78-L90) |
| `src/core/binding.ts` | L50-L68、L70-L72、L86-L104 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/binding.ts#L50-L68) |
| `src/core/value_observer.ts` | L74-L80、L82-L105 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/value_observer.ts#L74-L80) |
| `src/core/blessing.ts` | L43-L54、L65-L76、L78-L92 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/blessing.ts#L43-L54) |
| `src/mutation-observers/value_list_observer.ts` | L17-L25 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/mutation-observers/value_list_observer.ts#L17-L25) |
| `src/multimap/multimap.ts` | L3-L55 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/multimap/multimap.ts#L3-L55) |
| `src/core/selectors.ts` | L1-L3 | [查看](https://github.com/hotwired/stimulus/blob/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0/src/core/selectors.ts#L1-L3) |

<!-- source-index:end -->