# 10 · 前端错误一半是后端的形状问题

## 现象

浏览器侧错误（同一项目的 JS SDK 上报）四十来个 issue，集中在结账页：
`/checkout`。按根因分四类：

| 类型 | 例子 | 真实原因 |
| --- | --- | --- |
| **把 HTML 当 JSON 解析** | `SyntaxError: Unexpected token '<', "<!doctype "… is not valid JSON`、`Unexpected token < in JSON at position 0` | 后端 502/500 返回了错误页 HTML，`fetch().json()` 直接崩 |
| **被重定向到 HTML 页** | `Error: Payment intent request was redirected to <store-domain>/...` | 支付接口被 WAF/鉴权重定向，前端拿到的是登录页或首页 |
| **Safari 老版本缺 API** | `TypeError: e.entries.at is not a function`、`q.findLast is not a function` | 构建目标没覆盖旧 Safari（`Array#at` / `findLast` 是新 API） |
| **脚本重复/顺序依赖** | `Identifier 'SpreeElement' has already been declared`、`ReferenceError: Spree is not defined`、`Can't find variable: addresses` | 老式全局脚本 + Turbo 局部导航混用，脚本被加载两次或加载顺序失控 |

还有一条后端形状问题被前端拦下来的：`ActiveStorage::Representations::Redirect`
上的 `TypeError: no implicit conversion to float from string` ——
图片变体参数（宽高）从 query string 进来时是字符串，服务端没转换就参与运算。

## 根因：前端是「所有后端故障的最终呈现层」

一个 500 在后端只算一条 issue，在前端会变成：

```
fetch → 拿到 HTML 错误页 → response.json() 抛 SyntaxError
     → 上层 await 没有 catch → unhandledrejection
     → 用户看到 "Load failed"（还是 Safari 的措辞）
```

于是同一个后端事故在前端裂成十几条不同的错误（`Load failed`、`Failed to fetch`、
`Unexpected token <`、`Cannot read properties of undefined`），既不利于归因，
也让前端看起来「错误很多」。

## 改法

**① API 层保证「错误也是 JSON」，并且前端校验 content-type。**

```ruby
# app/controllers/concerns/api_errors.rb
rescue_from StandardError do |e|
  Rails.logger.error(e)
  render json: { error: { code: "internal_error", message: "请稍后重试" } },
         status: :internal_server_error
end
```

```js
async function postJSON(url, body) {
  const res = await fetch(url, {
    method: "POST",
    headers: { "Content-Type": "application/json", "Accept": "application/json" },
    body: JSON.stringify(body),
  });
  const type = res.headers.get("content-type") || "";
  if (!type.includes("application/json")) {
    // 常见于网关/WAF 的错误页：明确归类，而不是让 JSON.parse 崩掉
    throw new ApiError("non_json_response", { status: res.status, type });
  }
  const data = await res.json();
  if (!res.ok) throw new ApiError(data.error?.code || "http_error", { status: res.status });
  return data;
}
```

这一段的价值在于把「十几条杂乱的 TypeError」收敛成**一条 `non_json_response`**，
并且带上 `status` 与 `content-type`，一眼能看出是网关还是应用返回的。

**② 构建目标对齐真实流量，而不是默认 browserslist。**

```jsonc
// package.json
"browserslist": [
  "> 0.5%",
  "last 2 versions",
  "not dead",
  "ios_saf >= 15.4"        // Array#at 从 15.4 才有；低于此版本需要 polyfill
]
```

配合在 SDK 里带上 `release`（见 [第 02 章](./02-release.md)）与 UA，
你才能回答「是旧版本客户端还是旧浏览器」这个二分问题。

**③ 用 Stimulus/Turbo 生命周期替代全局脚本。**

```js
// ✗ 旧写法：turbo:load 里重复初始化，导航两次就 "already been declared"
document.addEventListener("turbo:load", () => { new SpreeElement(...) });

// ✓ Stimulus：由 data-controller 决定挂载点，离开页面自动 disconnect
import { Controller } from "@hotwired/stimulus";
export default class extends Controller {
  connect() { this.bound = true; }
  disconnect() { this.bound = false; }
}
```

**④ 服务端参数先收敛类型，再参与计算。**

```ruby
class VariantParams
  def initialize(params)
    @width  = Integer(params[:width],  exception: false)
    @height = Integer(params[:height], exception: false)
  end

  def valid? = @width&.positive? && @height&.positive?
end
```

`no implicit conversion to float from string` 这类错误，正确位置在入口的参数对象，
而不是在 ActiveStorage 的渲染路径里。

## 检查项

- [ ] 所有 JSON 接口在异常路径也返回 JSON（网关错误页除外，前端要能识别）
- [ ] 前端 `fetch` 封装是否校验 `content-type` 与 `res.ok`
- [ ] `browserslist` 是否对齐真实 UA 分布，新 API 是否有 polyfill 或降级
- [ ] 全局脚本是否全部迁到 Stimulus controller（或至少幂等初始化）
- [ ] 前端 SDK 是否上报 `release` 与 `environment`
- [ ] 未捕获的 promise rejection 是否有统一 handler（`window.onunhandledrejection`）

## 一句话

**前端的错误数量，很大程度是后端错误「形状」的函数。**
后端返回一段 HTML 错误页，前端就会把它翻译成十种不同的崩溃；
后端返回一个结构化的 JSON 错误，前端只需要处理一种。
