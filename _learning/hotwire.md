---
title: Hotwire 源码精读
icon: fas fa-code
blurb: 把 hotwired 的三个 JS 库当教材读：Turbo 的自定义元素与 Visit 状态机、Stimulus 的 MutationObserver 观察者栈、Strada 的 250 行原生桥。版本锁到 commit，每个结论都给 file:line，目的是借一个约 9900 行的代码库补齐前端与浏览器 API。
order: 22
group: rails
---

这个专栏只做一件事：**读 hotwired 那几个 JS 库的源码**，把它们当教材来补前端。

它和 [Turbo 学习笔记](/learning/turbo/) 的分工是明确的——那边讲语义与用法（Drive / Frames / Streams 在 Rails 里怎么用、有哪些 data 属性），这边讲实现（`src/` 里到底发生了什么、用了哪些浏览器 API、为什么这么设计）。两边都用同一套版本口径，可以对着读。

## 为什么用不到一万行的库学前端

1. **没有框架魔法可以躲**。Hotwire 没有虚拟 DOM、没有自己的调度器、没有编译期，所有行为都直接落在 DOM 与 History API 上。读它就是读标准 API。
2. **体量刚好**。三个库去掉测试共约 9900 行：Turbo 6034 行纯 JS，Stimulus 3611 行 TS，Strada 250 行。一个人两周能读完，而且每个文件只有一个主题。
3. **两种世界观并存**。Turbo 用自定义元素 + 拦截事件；Stimulus 用 `MutationObserver` + 属性扫描。同一个团队为什么做两种相反的选择，是这套代码最值得想的问题。
4. **它是 Rails 应用的默认前端**。读完之后，`data-turbo-track`、`data-action`、`turbo-frame` 这些你每天都在写的东西，会从"约定"变成"机制"。

<details markdown="1">
<summary>English · Why learn front-end from an 8,000-line library</summary>

This column reads the source of the hotwired JS libraries as a textbook, complementing [Turbo 学习笔记](/learning/turbo/), which covers semantics and usage. Here it's implementation: what `src/` actually does, which browser APIs it leans on, and why.

Four reasons to use it as teaching material: nothing hides behind framework magic (everything lands on the DOM and the History API); the size is right (Turbo 6,034 lines of plain JS, Stimulus core under 2,000 lines of TS, Strada 250); two opposing worldviews coexist (custom elements plus event interception in Turbo, `MutationObserver` plus attribute scanning in Stimulus); and it is the default front-end of a Rails app.

</details>

## 版本与体量

三个库都锁到具体 commit，正文里的 `file:line` 与文末「源码索引」的 permalink 都以这张表为准。**Strada 至今没有正式 tag**（npm 上还是 `1.0.0-beta1`），所以对它是按 commit 钉的。

| 库 | 版本 | commit | 语言 | `src/` 去掉测试 |
| --- | --- | --- | --- | --- |
| [hotwired/turbo](https://github.com/hotwired/turbo) | v8.0.23 | `13fc0db0d017d7313ed0cb4729ce9729c2686cef` | JavaScript（ES2017，rollup 打包成 UMD + ESM） | 6034 行 / 61 个文件（含测试 13149 行 / 97 个文件） |
| [hotwired/stimulus](https://github.com/hotwired/stimulus) | v3.2.2 | `8cbca6db3b1b2ddb384deb3dd98397d3609d25a0` | TypeScript（`strict`，target es2017） | 3611 行 / 50 个文件（含测试 7564 行 / 97 个文件） |
| [hotwired/strada-web](https://github.com/hotwired/strada-web) | v1.0.0-beta1 | `df1c2b40234286dad55815aaf78b31f8691693e9` | JavaScript（esbuild） | 250 行，5 个文件 |

复现这三份源码（不需要全量 clone）：

```bash
git clone --depth 1 --branch v8.0.23      https://github.com/hotwired/turbo      turbo
git clone --depth 1 --branch v3.2.2       https://github.com/hotwired/stimulus   stimulus
git clone --depth 1 --branch v1.0.0-beta1 https://github.com/hotwired/strada-web strada-web
```

文末的源码索引由 `tools/source_index.py` 生成，引用多仓库时可以一次声明：

```bash
python3 tools/source_index.py \
  --repos turbo=hotwired/turbo@13fc0db0d017d7313ed0cb4729ce9729c2686cef \
  --repos stimulus=hotwired/stimulus@8cbca6db3b1b2ddb384deb3dd98397d3609d25a0 \
  --repos strada-web=hotwired/strada-web@df1c2b40234286dad55815aaf78b31f8691693e9 \
  --write _posts/xxx.md
```

## 三个库各自回答什么问题

- **Turbo**：怎样让一次整页导航只更新需要更新的部分？答案是一个 `Visit` 状态机、一个 10 格的快照 LRU、一套 head 合并规则，加上两个自定义元素（`turbo-frame`、`turbo-stream`）。
- **Stimulus**：怎样把散落在 HTML 属性里的行为接起来？答案是一条 `ValueListObserver → TokenListObserver → AttributeObserver → ElementObserver` 的委托链，底下只有一个 `MutationObserver`。
- **Strada**：网页和原生壳怎么对话？答案是一个带消息 id 和 pending callback 的桥，250 行。

## 分章

{% assign posts_col = site.categories["hotwire-source"] %}
{% if posts_col %}
{% assign featured = posts_col | sort: "date" %}
{% for p in featured %}
- **{{ p.date | date: "%Y-%m-%d" }}** · [{{ p.title }}]({{ p.url | relative_url }})
{% endfor %}
{% else %}
- 暂无文章。
{% endif %}

建议顺序：先读 Stimulus 那篇（结构最干净，是"读源码入门"），再读 Turbo Drive（状态机与时机），最后读 JS 模式那篇（横向对比 + 练习清单）。

## 还没写的

- `turbo/src/core/frames/frame_controller.js`（613 行，全仓库耦合最重）：Frames 的请求生命周期与 `data-turbo-frame` 的委派规则。
- 构建链：Turbo 的 rollup 配置、Stimulus 的 `tsc --declaration` 与 rollup、Strada 的 esbuild——三个库三种打包策略，值得单独一篇。
- 测试方式：Turbo 用 `@web/test-runner` + Playwright，Stimulus 用自建的 `dom_test_case.ts`。想学前端测试可以顺这条路读。

## 与其它专栏的关系

- [Turbo 学习笔记](/learning/turbo/) —— 语义层与用法；本栏目是它的实现层。
- [Rails 启动与装配研究](/learning/rails-railties/) —— Turbo 的服务器端一半（`turbo-rails` 的 stream 生成、broadcast）要从 Action Cable 与 Railtie 那条线看。
- [Agent 工程精读](/learning/agent-engineering/) —— 如果关心"agent 写前端代码为什么容易翻车"，那篇里的验证工件思路正好接在这批源码之后。