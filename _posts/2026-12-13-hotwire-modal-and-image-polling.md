---
title: "Hotwire 里的模态框与图片轮询：把 frame 当状态机用"
date: 2026-12-13 09:00:00 -0600
categories: [hotwire-source, turbo]
tags: [hotwire, turbo, stimulus, dialog, modal, polling, turbo-frame]
description: >-
  模态框和"等图片处理完"看起来是两件事，在 Hotwire 里其实是同一个机制：一个 turbo-frame 的请求生命周期。
  模态框是"打开时发起一次 frame 导航、关闭时把它的内容清掉"；轮询是"同一个 frame 反复导航，直到响应里说停"。
  给出可直接抄的 Rails + ERB + Stimulus 实现，以及六个模态框的坑、五个轮询的坑。
---

> 本栏目第 4 篇 · 素材：`hotwired/turbo` v8.0.23（`13fc0db0d017d7313ed0cb4729ce9729c2686cef`）、`hotwired/stimulus` v3.2.2（`8cbca6db3b1b2ddb384deb3dd98397d3609d25a0`）。
> 专栏导航：[Hotwire 源码精读](/learning/hotwire/)。

模态框和"图片处理好了没有"是 Rails 应用里最常见的两个交互，也最容易被写成两坨互相不认识的 JS。在 Hotwire 里它们其实是**同一个东西**：一个 `turbo-frame` 的请求生命周期。

按这个视角看：

- **模态框** = 点击时让 frame 导航到 `edit` 页 → 打开 `<dialog>` → 表单提交后 frame 再导航一次，响应里写着"已关闭" → `<dialog>` 关掉、内容清空。
- **轮询** = frame 已经有 `src`，每隔 N 秒让它对自己再导航一次（`reload()`）→ 响应里写着 `pending` 就继续、写着 `ready` 就停。

两者的状态都存在 HTML 里（frame 里那个 `data-*`），JS 只负责"读状态、决定下一跳"。这就是为什么它可以只用一个 Stimulus controller 写完，而不需要引一个状态库。

## TL;DR

- **打开用导航，关闭用内容**：`<a data-turbo-frame="modal">` 让 frame 去取内容；`<dialog>` 在 `turbo:frame-load` 时才 `showModal()`，避免弹出一个空框。关闭不是"调 JS 关"，而是"下一次响应里带 `data-modal-state="closed"`"。
- **frame 渲染只替换子节点**：`FrameRenderer.renderElement` 用 `selectNodeContents` + `appendChild`（`turbo/src/core/frames/frame_renderer.js:7-17`），所以**状态必须放在 frame 的子元素上**，写在 frame 自己的属性上会被丢掉。
- **`reload()` 是轮询的唯一原语**：它读 `refresh` 与 `src`，先删 `complete` 再重设 `src`，返回 `element.loaded`（`turbo/src/core/frames/frame_controller.js:103-113`）。没有 `src` 的 frame，`reload()` 什么也不做。
- **`complete` 是并发闸门**：`get complete() { return !this.delegate.isLoading }`（`turbo/src/elements/frame_element.js:161-163`），上一次还没回来就别发下一次。

<details markdown="1">
<summary>English · TL;DR</summary>

Modals and "is the image ready yet" look unrelated but are the same Hotwire mechanism: one `turbo-frame` request lifecycle. A modal opens by navigating a frame and closes by having the next response say so; polling is the same frame navigating to itself until the response says stop.

Four rules make it work: open on `turbo:frame-load` (not on click) so you never `showModal()` an empty box; put state on a **child** element, because `FrameRenderer.renderElement` only swaps children (`turbo/src/core/frames/frame_renderer.js:7-17`); drive polling with `reload()`, which deletes `complete` and re-sets `src` and returns `element.loaded` (`turbo/src/core/frames/frame_controller.js:103-113`); and gate concurrency on `complete` (`turbo/src/elements/frame_element.js:161-163`).

</details>

## 一、职责划分：`<dialog>` 管表现，frame 管内容

浏览器的 `<dialog>` 已经给了你要的一半：`showModal()` 进 top layer、`::backdrop`、ESC 触发 `cancel`、关闭后焦点自动回到触发元素。这些**不要自己实现**。Hotwire 只负责另一半：内容从哪来、什么时候关。

| 你想要的 | 谁来管 | 怎么做 |
| --- | --- | --- |
| 遮罩、层级、ESC、焦点回归 | `<dialog>` | `showModal()` / `close()` |
| 内容从服务端来 | Turbo frame | `<a data-turbo-frame="modal">` |
| 打开时机 | Stimulus | 监听 `turbo:frame-load` |
| 关闭时机 | 服务端 + Stimulus | 响应里带 `data-modal-state="closed"` |
| 表单错误回显 | Turbo frame | 同一 frame 渲染带错误的 partial |

<details markdown="1">
<summary>English · Division of labour</summary>

`<dialog>` already provides the presentation half — top layer, `::backdrop`, ESC via the `cancel` event, focus restoration — so don't reimplement it. Hotwire owns the other half: where content comes from (a frame navigation), when to open (on `turbo:frame-load`), when to close (a response that says so), and how validation errors come back (re-render the same frame).

</details>

## 二、一个完整的模态框

### 1. 入口：一次 frame 导航

```erb
<%# app/views/posts/index.html.erb %>
<%= link_to "编辑", edit_post_path(post),
      data: { turbo_frame: "modal" } %>
```

`data-turbo-frame="modal"` 让 Turbo 去找 `id="modal"` 的 frame，把这次点击变成**该 frame 的导航**，而不是整页跳转（目标解析在 `turbo/src/core/frames/frame_controller.js:447`）。

### 2. 布局里那个"空壳"

```erb
<%# app/views/layouts/application.html.erb %>
<dialog class="app-modal"
        data-controller="modal"
        data-action="click->modal#backdrop close->modal#reset">
  <turbo-frame id="modal"
               data-action="turbo:frame-load->modal#frameLoaded"></turbo-frame>
</dialog>
```

两个细节：

- 事件挂在 **frame** 上而不是 `document` 上。`turbo:frame-load` 是以 frame 为 target 发出的（`turbo/src/core/frames/frame_controller.js:330` → `turbo/src/core/session.js:425-426`），Stimulus 用事件委托，所以写在这里既能收到、又天然只关心这一个 frame。
- 空 frame 不是错误。它只在有 `src` 或被导航时才发请求，平时就是个占位符。

### 3. Stimulus：只做"读状态 → 开/关"

```js
// app/javascript/controllers/modal_controller.js
import { Controller } from "@hotwired/stimulus"

export default class extends Controller {
  static targets = ["frame"]

  // 从 Turbo 缓存恢复页面时，控制器会重新 connect；把上一轮的残留清掉
  connect() {
    this.reset()
  }

  frameLoaded(event) {
    const state = event.target.querySelector("[data-modal-state]")?.dataset.modalState

    if (state === "closed") {
      this.element.close()
      this.reset()
      return
    }

    if (!this.element.open) this.element.showModal()
  }

  backdrop(event) {
    if (event.target === this.element) this.element.close()
  }

  // ESC / 遮罩关闭后也要清内容，否则下次打开会先闪一下旧 DOM
  reset() {
    this.frameTarget.innerHTML = ""
    this.frameTarget.removeAttribute("src")
  }
}
```

`event.target` 就是那个 frame（`turbo:frame-load` 的 target），`querySelector("[data-modal-state]")` 读的是**子元素**上的状态——因为 frame 只替换子节点，见第三节。

### 4. 服务端：渲染一个能"被提取"的 frame

frame 导航的响应可以是整页 HTML，Turbo 会从中抽出同名 frame；也可以直接返回 frame 片段（更快）。两种都行，但**响应里必须有那个 frame**，否则会触发 `turbo:frame-missing`。

```ruby
# app/controllers/posts_controller.rb
class PostsController < ApplicationController
  def edit
    @post = Post.find(params[:id])
    render layout: false if turbo_frame_request?   # turbo-rails 提供的判断
  end

  def update
    @post = Post.find(params[:id])

    if @post.update(post_params)
      flash.now[:notice] = "已保存"       # 表单提交走 frame，页面不会刷新
      render :updated, layout: false      # app/views/posts/updated.html.erb
    else
      render :edit, status: :unprocessable_content, layout: false
    end
  end
end
```

```erb
<%# app/views/posts/edit.html.erb %>
<turbo-frame id="modal">
  <%= form_with model: @post do |f| %>
    <%= f.text_field :title %>
    <%= f.submit "保存" %>
  <% end %>
</turbo-frame>
```

```erb
<%# app/views/posts/updated.html.erb —— 这就是"关闭指令" %>
<turbo-frame id="modal">
  <div data-modal-state="closed">已保存</div>
</turbo-frame>
```

注意这里**没有一行 JS 在关闭对话框**。服务端说"这次导航的结果是 closed"，客户端照做。表单校验失败时走 `edit` 分支，返回的是带错误的 frame，`frameLoaded` 读不到 `closed`，对话框保持打开、内容换成了错误提示——这就是完整的"打开 / 失败 / 成功关闭"三段。

### 5. 一点必要的 CSS

```css
.app-modal { border: 0; padding: 0; background: transparent; }
.app-modal::backdrop { background: rgb(0 0 0 / 0.5); }
```

`<dialog>` 默认是 `display: none`，`showModal()` 之后才显示，所以不需要自己写显隐类。

<details markdown="1">
<summary>English · A complete modal, end to end</summary>

The entry point is a plain link with `data-turbo-frame="modal"`, which turns the click into a navigation of that frame (`turbo/src/core/frames/frame_controller.js:447`). The layout holds an empty `<dialog>` wrapping an empty `<turbo-frame id="modal">`; `turbo:frame-load` is bound on the frame, which works because that event targets the frame (`turbo/src/core/frames/frame_controller.js:330`, `turbo/src/core/session.js:425-426`).

The Stimulus controller only reads state and decides: if the loaded content contains `data-modal-state="closed"`, close the dialog and clear the frame; otherwise `showModal()`. Cleanup on `connect()` and on `close` clears the frame so a cached page can't flash stale content.

On the server, `edit` renders a `<turbo-frame id="modal">` fragment and `update` renders `updated.html.erb`, whose whole payload is `<div data-modal-state="closed">`. Validation failures render the form again with errors, so the dialog stays open. No line of client JS closes the dialog — the server says what the navigation means.

</details>

## 三、为什么"关闭"必须靠内容，而不是 `turbo_stream.remove`

直觉写法是成功时 `turbo_stream.remove("modal")`。它有个具体的毛病：`modal` 是 `<dialog>` 的**子元素**，删掉 frame 之后对话框还开着、遮罩还在，只是里面空了。你仍然需要一个 JS 钩子去 `dialog.close()`，等于把状态又搬回 JS。

如果坚持用 stream（比如要同时更新列表和 flash），正确的做法是注册一个自定义 action，把"关对话框"变成服务端可表达的动作：

```js
// app/javascript/turbo_stream_actions.js
Turbo.StreamActions.close_modal = function () {
  this.targetElements.forEach((el) => {
    el.closest("dialog")?.close()
    el.innerHTML = ""
    el.removeAttribute("src")
  })
}
```

`this` 是那个 `<turbo-stream>` 元素，`targetElements` 是它指向的目标；查表发生在 `turbo/src/elements/stream_element.js:98-107`（上一篇讲过注册方式）。这种写法的好处是"服务端能说所有话"：`remove` 清列表、`append` 加 flash、`close_modal` 关框。

**但注意 frame 渲染只换子节点**（`turbo/src/core/frames/frame_renderer.js:7-17`）：

```js
static renderElement(currentElement, newElement) {
  const destinationRange = document.createRange()
  destinationRange.selectNodeContents(currentElement)
  destinationRange.deleteContents()
  // ……把 newElement 的子节点搬进 currentElement
}
```

所以如果响应里给 frame 加了 `data-modal-state="closed"` 这类**属性**，它不会出现在当前 frame 上——只有子节点会被搬过去。这也是第二节把状态写在 `<div data-modal-state>` 里、而不是写在 `<turbo-frame data-modal-state>` 上的原因。

<details markdown="1">
<summary>English · Why closing must be content, not `turbo_stream.remove`</summary>

`turbo_stream.remove("modal")` deletes the frame, which is a child of the `<dialog>`: the dialog stays open with its backdrop, just empty, so you still need a JS hook. If you do want streams (to update a list and a flash at once), register a custom action — `Turbo.StreamActions.close_modal`, resolved at `turbo/src/elements/stream_element.js:98-107` — so the server can express "close" declaratively.

Either way, remember that `FrameRenderer.renderElement` swaps only children (`turbo/src/core/frames/frame_renderer.js:7-17`). Attributes you put on the `<turbo-frame>` in the response are discarded; state must live on a child, which is why the example uses `<div data-modal-state="closed">`.

</details>

## 四、模态框的六个坑

| 坑 | 现象 | 原因 | 处理 |
| --- | --- | --- | --- |
| 点开先闪一个空框 | 对话框立刻出现，内容是空的 | 在点击时 `showModal()`，导航还没回来 | 在 `turbo:frame-load` 里开 |
| 关掉再进，看到上次的旧表单 | 旧数据闪一下再被替换 | 关闭时没清 frame 子节点 | `close` 里清，或在 `connect()` 里清 |
| 从缓存后退，框"半开" | 遮罩在、内容是旧的 | Turbo 恢复了 DOM 快照 | `turbo:before-cache` 关掉，或给 dialog 加 `data-turbo-temporary` |
| 表单里写了 `data-turbo-frame="_top"` | 整页被替换、对话框消失 | `_top` 明确要求"跳出 frame"（`turbo/src/core/frames/frame_controller.js:489`） | 要么接受整页导航，要么去掉它 |
| 直接打开 `/posts/1/edit` 得到裸片段 | 浏览器里只有一个表单，没有导航和样式 | `layout: false` 对所有请求生效 | 用 `turbo_frame_request?` 判断，而不是无条件关掉 layout |
| 关闭后焦点没回到按钮 | 用户按 Tab 从头开始 | 整页/大区域被替换，浏览器记不住原焦点 | 关闭前 `element.returnValue` 记触发元素，`close` 后手动 `focus()` |

<details markdown="1">
<summary>English · Six modal pitfalls</summary>

Opening on click shows an empty box (open on `turbo:frame-load` instead). Not clearing the frame on close makes the next open flash stale markup. Restoring a Turbo cache snapshot can revive a half-open dialog (close on `turbo:before-cache`, or mark the dialog `data-turbo-temporary`). A `data-turbo-frame="_top"` inside the form replaces the whole page by design (`turbo/src/core/frames/frame_controller.js:489`). Dropping the layout for every request breaks direct visits — gate it on `turbo_frame_request?`. And focus restoration needs manual help when the triggering element itself gets replaced.

</details>

## 五、轮询：三种做法，成本差一个数量级

图片处理是异步的（生成变体、上传到对象存储、扫毒），页面需要一个"还没好"的状态。Hotwire 里有三种做法：

| 做法 | 请求量 | 延迟 | 适用 |
| --- | --- | --- | --- |
| **frame 定时 `reload()`** | 每个组件每 N 秒 1 次 | ≤ N 秒 | 默认选择；不需要任何基础设施 |
| **服务端广播 `turbo_stream.replace`** | 0 次轮询 | 实时 | 已经有 Action Cable / Solid Cable；处理完成能回调 |
| **`<turbo-stream action="refresh">`** | 每次广播 1 次**整页**请求 | 实时 | 处理完成后**整页**都该更新时 |

第三种容易被误用：`StreamActions.refresh()` 调的是 `session.refresh(this.baseURI, …)`（`turbo/src/core/streams/stream_actions.js:54-60`），也就是说它刷新的是**当前页面**，不是某个 frame。只想更新一张缩略图时用它，会把整页重新拉一遍。

<details markdown="1">
<summary>English · Three polling strategies</summary>

Frame `reload()` on a timer costs one request per component per interval and needs no infrastructure. A server broadcast of `turbo_stream.replace` costs zero polls and is real-time, if you already have Action Cable or Solid Cable. `<turbo-stream action="refresh">` looks similar but calls `session.refresh(this.baseURI, …)` (`turbo/src/core/streams/stream_actions.js:54-60`) — it refreshes the **whole page**, so don't reach for it to update one thumbnail.

</details>

## 六、frame 轮询的实现

### 1. 视图：状态在 HTML 里，不在 JS 里

```erb
<%# app/views/images/_image.html.erb %>
<turbo-frame id="<%= dom_id(image) %>"
             src="<%= image_path(image) %>"
             refresh="morph"
             loading="eager"
             data-controller="poll"
             data-poll-interval-value="2000"
             data-poll-max-value="30">
  <%= render "images/state", image: image %>
</turbo-frame>
```

`refresh="morph"` 在 frame 上是真的生效的——`sourceURLReloaded()` 里读的就是 frame 的 `refresh` 属性（`turbo/src/core/frames/frame_controller.js:103-106`），重新加载时走 `MorphingFrameRenderer` 而不是整块替换。对"缩略图和进度条要平滑更新"的场景，这比默认替换少一次闪烁。

```erb
<%# app/views/images/_state.html.erb %>
<div data-state="<%= image.processed? ? "ready" : "pending" %>">
  <% if image.processed? %>
    <%= image_tag image.variant(:thumb) %>
  <% else %>
    <span class="spinner">处理中… <%= image.progress %>%</span>
  <% end %>
</div>
```

### 2. Stimulus：定时器 + 并发闸门 + 可见性

```js
// app/javascript/controllers/poll_controller.js
import { Controller } from "@hotwired/stimulus"

export default class extends Controller {
  static values = {
    interval: { type: Number, default: 2000 },
    max:      { type: Number, default: 30 }
  }

  connect() {
    this.attempts = 0
    this.schedule()
  }

  disconnect() {
    this.stop()
  }

  get state() {
    return this.element.querySelector("[data-state]")?.dataset.state
  }

  get finished() {
    return this.state === "ready" || this.state === "failed"
  }

  schedule() {
    this.stop()
    if (this.finished) return

    if (document.visibilityState === "hidden") {
      this.onVisible = () => {
        if (document.visibilityState === "visible") this.schedule()
      }
      document.addEventListener("visibilitychange", this.onVisible)
      return
    }

    this.timer = setTimeout(() => this.tick(), this.intervalValue)
  }

  async tick() {
    if (this.finished) return

    if (this.attempts++ >= this.maxValue) {
      this.element.dataset.poll = "give-up"
      return
    }

    // 上一次还没回来就跳过这一轮，不要叠请求
    if (this.element.complete) {
      await this.element.reload()
    }

    this.schedule()
  }

  stop() {
    clearTimeout(this.timer)
    if (this.onVisible) {
      document.removeEventListener("visibilitychange", this.onVisible)
      this.onVisible = null
    }
  }
}
```

三个关键点都能对回源码：

- `this.element.complete` 是 `!delegate.isLoading`（`turbo/src/elements/frame_element.js:161-163`），`reload()` 返回 `element.loaded`（`turbo/src/core/frames/frame_controller.js:111`），所以 `await` 之后才开始下一轮，天然串行。
- `reload()` 的实现是"删掉 `complete` 属性 → `src = null` → `src = 原值`"（`turbo/src/core/frames/frame_controller.js:103-113`），因此**frame 上必须有 `src`**；靠表单提交塞进去的内容没法 `reload()`。
- `setTimeout` 链而不是 `setInterval`：间隔从"上一次回来"开始算，慢响应时不会越积越多。

停止条件是 `data-state`，由服务端渲染。JS 里没有任何 `if (image.ready)` 的知识——这条规则很重要，见下一节。

<details markdown="1">
<summary>English · Implementing frame polling</summary>

The view puts the state in HTML (`<div data-state="pending|ready">`) and gives the frame a `src`, `refresh="morph"` and the controller. `refresh` on a frame is real: `sourceURLReloaded()` reads it (`turbo/src/core/frames/frame_controller.js:103-106`) and picks `MorphingFrameRenderer` instead of a full swap.

The controller uses a `setTimeout` chain (so the interval starts when the previous request finishes), gates on `this.element.complete` (`turbo/src/elements/frame_element.js:161-163`), awaits `reload()`'s `element.loaded` promise (`turbo/src/core/frames/frame_controller.js:111`), pauses when `document.visibilityState === "hidden"`, and stops purely on the server-rendered `data-state`.

</details>

## 七、轮询的五个坑

| 坑 | 现象 | 原因 | 处理 |
| --- | --- | --- | --- |
| 用 `setInterval` | 慢接口时请求越积越多 | 固定间隔不关心上一次是否回来 | `setTimeout` 链 + `complete` 闸门 |
| 定时器不清理 | 离开页面后仍在请求 | `disconnect` 没 `clearTimeout` | 在 `disconnect` 里停，并把 `visibilitychange` 监听一并移除 |
| 后台标签页空转 | 切回来瞬间一堆请求 | 浏览器把定时器节流到 ~1 次/分钟，但不会告诉你 | 监听 `visibilitychange`，隐藏时停、显示时重新排 |
| 停止条件写在 JS 里 | 服务端改流程后前端还在轮询 | JS 与业务状态耦合 | 停止条件从 DOM 读（`data-state`） |
| 失败也按原速重试 | 500 的接口被打穿 | 没有退避 | 计数到 `max` 就放弃并暴露状态，或监听 `turbo:fetch-request-error` 拉长间隔 |

补一个和模态框共通的坑：**frame 在 Turbo 缓存里会连内容一起被存下来**。用户从列表页进详情页再后退，恢复的快照里可能还是 `pending` 的 DOM。要么在 `turbo:before-cache` 时把这类 frame 清掉，要么让页面进入缓存前它们已经 `ready`——否则你会看到"明明是好的图片，却显示正在处理"。

<details markdown="1">
<summary>English · Five polling pitfalls</summary>

A fixed `setInterval` stacks requests behind slow responses — use a `setTimeout` chain gated on `complete`. Timers must be cleared in `disconnect`, together with the `visibilitychange` listener. Background tabs throttle timers to roughly once a minute, so pause explicitly and reschedule on visibility. Never encode the stop condition in JS; read it from the DOM. And add backoff on failure (count against `max`, or lengthen the interval when `turbo:fetch-request-error` fires).

The modal-shaped trap applies here too: Turbo's snapshot cache stores the frame's markup, so a restored page can show a stale `pending` state. Clear those frames on `turbo:before-cache`, or ensure they are `ready` before the page is cached.

</details>

## 八、什么时候不该轮询

轮询的账很好算：一个页面 20 张图 × 每 2 秒一次 = 10 QPS，只为等其中 1 张。当"完成"这件事发生在服务端、而且服务端知道该通知谁时，广播更便宜：

```ruby
# app/jobs/process_image_job.rb
class ProcessImageJob < ApplicationJob
  def perform(image)
    image.variant(:thumb).processed

    Turbo::StreamsChannel.broadcast_replace_to(
      image,                       # 频道
      target: ActionView::RecordIdentifier.dom_id(image),
      partial: "images/state",
      locals: { image: image }
    )
  end
end
```

这条路径下 frame 的 `src` 只在首屏用一次，之后全是服务端推送；代价是你需要一条长连接（Action Cable / Solid Cable），以及注意广播目标在页面里不存在时的静默失败。**判断标准**：轮询窗口是"秒级且短"（上传后十几秒）就用 frame；是"分钟级或不确定"（后台转码、人工审核）就用广播。

<details markdown="1">
<summary>English · When not to poll</summary>

Twenty images polled every two seconds is 10 QPS to wait for one. When the server knows when work finishes, a broadcast is cheaper: `Turbo::StreamsChannel.broadcast_replace_to` with the record as the channel, targeting the frame's DOM id. The frame's `src` is then used once, and everything after is pushed — at the cost of a persistent connection and the silent failure mode when the target isn't on the page. Rule of thumb: short, seconds-scale windows (right after an upload) → poll; long or unpredictable (transcoding queues, human review) → broadcast.

</details>

## 九、本机验证

两个交互都不需要搭后端也能验证前半段——把 frame 指向一个静态文件，把 `data-modal-state` 换进去即可：

```bash
rails new modal-demo && cd modal-demo
bin/rails g scaffold Post title:string
# 把第二节的 dialog / frame / controller 贴进 layout 与 index
bin/rails s
```

要看轮询的停止逻辑，把 `_state.html.erb` 临时改成"第一次渲染 `pending`、第二次 `ready`"的计数器，就能在 Network 面板里看到请求在第 3 跳后停止。

<!-- source-index:begin -->

## 源码索引

对照版本：[`hotwired/turbo@13fc0db0d017d7313ed0cb4729ce9729c2686cef`](https://github.com/hotwired/turbo/tree/13fc0db0d017d7313ed0cb4729ce9729c2686cef) · [`hotwired/stimulus@8cbca6db3b1b2ddb384deb3dd98397d3609d25a0`](https://github.com/hotwired/stimulus/tree/8cbca6db3b1b2ddb384deb3dd98397d3609d25a0)。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 仓库 | 文件 | 位置 | 源码 |
| --- | --- | --- | --- |
| hotwired/turbo | `src/core/frames/frame_renderer.js` | L7-L17 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/frames/frame_renderer.js#L7-L17) |
| hotwired/turbo | `src/core/frames/frame_controller.js` | L103-L106 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/frames/frame_controller.js#L103-L106) |
| hotwired/turbo | `src/core/frames/frame_controller.js` | L103-L113 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/frames/frame_controller.js#L103-L113) |
| hotwired/turbo | `src/core/frames/frame_controller.js` | L111 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/frames/frame_controller.js#L111) |
| hotwired/turbo | `src/core/frames/frame_controller.js` | L330 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/frames/frame_controller.js#L330) |
| hotwired/turbo | `src/core/frames/frame_controller.js` | L447 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/frames/frame_controller.js#L447) |
| hotwired/turbo | `src/core/frames/frame_controller.js` | L489 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/frames/frame_controller.js#L489) |
| hotwired/turbo | `src/elements/frame_element.js` | L161-L163 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/elements/frame_element.js#L161-L163) |
| hotwired/turbo | `src/core/session.js` | L425-L426 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/session.js#L425-L426) |
| hotwired/turbo | `src/elements/stream_element.js` | L98-L107 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/elements/stream_element.js#L98-L107) |
| hotwired/turbo | `src/core/streams/stream_actions.js` | L54-L60 | [查看](https://github.com/hotwired/turbo/blob/13fc0db0d017d7313ed0cb4729ce9729c2686cef/src/core/streams/stream_actions.js#L54-L60) |

<!-- source-index:end -->
