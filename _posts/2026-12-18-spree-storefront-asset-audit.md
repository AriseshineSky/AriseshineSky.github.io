---
title: "百万 SKU 的 Spree 店铺前端资源体检：双管线、图片域与 New Relic 的验证闭环"
date: 2026-12-18 08:00:00 -0600
categories: [ruby, rails]
tags: [rails, spree, assets, sprockets, vite, tailwind, turbo, images, cdn, new-relic, core-web-vitals]
description: >-
  一个跑了多年的 Spree 店铺，CSS/JS 同时走 Sprockets 和 Vite 两条管线，图片分成"原图域"和"缩放域"。
  这篇只看前端资源：先列六个值得抄的做法（资产标签进程级缓存、指纹增量上传、URL 即参数的缩放服务……），
  再用公网实测的字节账找出八个提升点：首屏横幅 2.17 MB 的原图 PNG、每页内联 81 KB 的 New Relic 加载器、
  预加载与实际图片不是同一个 URL；再用 New Relic Browser 7 天的真实用户数据逐条印证，顺带揪出每天 42 万次的伪装爬虫。
---

> 口径：某生产 Rails 单体（Rails **8.1.4**、自维护的 Spree **3.9** 分支、商品量百万级）。
> 管线相关版本：`sprockets 3.7.5`、`sprockets-rails 3.5.2`、`vite_rails 3.0.20` / `vite_ruby 3.9.2`、
> Vite 5、Tailwind CSS 4 + daisyUI 5、`turbo-rails 2.0.12`、`newrelic_rpm 10.5.0`。
> 测量方式：2026-12-18 用 `curl` 拉公网首页与一个商品详情页（PDP），逐个请求资源记录响应头和字节数，再对照源码；
> 真实用户数据来自 New Relic Browser（NerdGraph 只读 NRQL，2026-12-11 至 12-18）。
> 和[前一篇 New Relic 文章](/posts/newrelic-rails-db/)一样，不写公司、域名与账号，自研代码不给链接；下文的 `assets.<site>`、`img.<site>` 是两个资源域名的代称。
> 站内相关：[Rails 资源管理全景](/posts/rails-asset-pipelines-2026/)（理论版）、[整页缓存](/posts/spree-full-page-cache/)（续篇）、[商品图管理](/posts/product-image-management/)（图片专题）、[Turbo 学习笔记](/learning/turbo/)。

[全景篇](/posts/rails-asset-pipelines-2026/)讲的是"该怎么选"，这篇讲的是"一个真实店铺选完以后长什么样"。
真实项目很少是教科书里的单一管线：Spree 3.x 的前台自带一套 jQuery + Sprockets 的 JS，新代码又想用 Vite、Tailwind 和 Stimulus，
结果就是**两条管线长期共存**。这本身不是问题，问题在于共存以后，哪些字节在每一页都被重复付费。

## TL;DR

- **架构是对的**：新代码全进 Vite（10 个入口），Sprockets 只剩一个 legacy 入口 `spree/frontend/all.js`；
  资源预编译进镜像，部署前由一个 Job 增量传到对象存储，前面挂 CDN，统一 `max-age=1 年` + Brotli。
- **值得抄的三件事**：资产标签做**进程级 HTML 片段缓存**；上传任务**跳过已存在的指纹文件、manifest 每次覆盖**；
  商品图走一个**URL 即参数**的缩放服务（`?width=&height=&format=`），AVIF/WebP 都已可用。
- **最大的一笔浪费在图片**：首页首屏横幅 `fetchpriority="high"` 指向的是 **2.17 MB 的原图 PNG**（1784×1004），
  同一张图经自家缩放服务转成同宽 WebP 只有 **113 KB**，手机宽度 38 KB。
- **第二笔在 HTML 里**：New Relic Browser 加载器被**内联进每一页**，81 KB 原文 / 28 KB gzip，
  占首页 HTML 传输量（56 KB gzip）的**一半**，而且每次 Turbo 导航都要重新下载。
- **其余六条**：商品卡固定 500×500 JPEG 无 `srcset`；PDP 预加载的图和实际渲染的图不是同一个 URL；
  全站 CSS 一个包（首页 380 KB 原文阻塞渲染）；`all.js` 394 KB 每页都下载；Vite 标签没有 `data-turbo-track`；以及几个运维小项。
- **New Relic 7 天 RUM**：首页八成以上访问的 LCP 元素就是那张 PNG，桌面 p90 7.4 秒，第二张横幅当 LCP 时 p75 **15.9 秒**；
  手机 PDP 的 CLS p75 0.199，被推动的是图库下方的信息区，推它的最可能是没写尺寸的首图和 `defer` 加载后才初始化的轮播；
  桌面 PDP 的 INP p75 0.266 秒，慢交互集中在加入购物车。
- **先清洗再看数**：每天约 42 万个"手机 Chrome 访客"来自两个机房网段、一会话一页，是执行 JS 的爬虫，
  混在"其他页面"里，让手机端这一组的 PageView p75 高达 5.9 秒（手机商品页只有 3.1 秒）。

## 一、全景：两条管线、两个图片域

先把"一个页面里的资源从哪来"列清楚。下表是首页的实际请求，按来源分组：

| 资源 | 管线 / 来源 | 进入页面的方式 | 体积（原文 / Brotli） |
| --- | --- | --- | --- |
| `spree/frontend/all.js` | Sprockets（jQuery 3.7.1 + Swiper + lightGallery + 各 Spree 扩展） | `javascript_include_tag ..., defer: true` | 394 KB / 110 KB |
| `turbo.js` | Sprockets（`turbo-rails` 自带） | `javascript_include_tag "turbo", type: "module"` | 115 KB / 29 KB |
| `frontend.js` | Vite（Stimulus 控制器、搜索、菜单） | `vite_javascript_tag` | 140 KB / 34 KB |
| `discover.js` + 一个分块 | Vite（首页专属） | `vite_javascript_tag` | 26 KB / 9 KB |
| `frontend.css` | Vite（SCSS 入口，`@import` 了 18 个文件） | `vite_stylesheet_tag` | 128 KB / 24 KB |
| `frontend_tailwind.css` | Vite（Tailwind 4 + daisyUI） | `vite_stylesheet_tag` | 199 KB / 32 KB |
| `discover.css` | Vite（首页专属） | `vite_stylesheet_tag` | 53 KB / 10 KB |
| 2 个 woff2 | Vite（`additionalEntrypoints` 收进 manifest） | `<link rel="preload" as="font">` | 63 KB + 32 KB |
| 运营图（横幅、入口图，13 张） | Active Storage 原 blob，`assets.<site>/<key>` | 直接 `<img src>` | 53 KB – 2.17 MB / 张 |
| 商品图（80+ 张） | 缩放服务，`img.<site>/<key>?width=500&height=500&format=jpg` | `<img loading="lazy">` | 约 20–30 KB / 张 |

两个图片域的分工很清楚：`assets.<site>` 是对象存储桶 + CDN，同时放**编译产物**（`/assets/`、`/vite/`）和**上传原图**（根路径下的 blob key）；
`img.<site>` 是一个按查询参数实时缩放、结果交给 CDN 长缓存的服务。问题出在第一类图片绕过了第二个域名，后面细说。

## 二、值得借鉴的六件事

### 1. 新旧管线按"入口"切，而不是按"文件"切

Vite 的 `sourceCodeDir` 直接指向 `app/assets`，和 Sprockets 共用一棵目录，但**入口是分开的**：

```text
app/assets/
├── config/manifest.js         # Sprockets：只 link images 和一个 checkout 入口
├── javascripts/spree/…        # Sprockets：legacy 前台 JS（all.js 的 require_tree）
├── entrypoints/               # Vite：10 个入口（frontend / discover / shop / campaign / sentry …）
├── javascripts/frontend/…     # Vite：被入口 import 的模块与 Stimulus 控制器
├── stylesheets/frontend/…     # Vite：被 SCSS/CSS 入口 @import
├── fonts/  images/            # Vite：additionalEntrypoints 收进 manifest
```

这样做的好处是迁移可以按页面推进：某个页面要换成 Tailwind 和 Stimulus，就加一个 Vite 入口，不必先把整个 `all.js` 拆掉。
从提交记录看，团队确实是这么推进的："Remove unused spree_frontend css"、"Use daisyUI for tracking page, remove foundation css"，
一页一页把 Spree 自带的 Foundation 样式换掉。代价是两套指纹、两份 manifest、两种 Turbo 追踪策略，后面第四节第 7 条会说到。

### 2. 资产标签做进程级片段缓存

每渲染一次 `vite_javascript_tag`，`vite_ruby` 都要查一次 manifest、拼出带 `modulepreload` 的一串标签；Sprockets 的 `javascript_include_tag` 也要查一次摘要。
在每小时百万级请求的量下，这是一笔纯 CPU 的重复劳动，而它的输出**只在部署时变化**。项目里的写法（略作抽象）：

```erb
<%# 资产标签只随部署变化：每个进程算一次 %>
<%= process_fragment_cache(static_assets_cache_key(:head_styles)) do %>
  <%= vite_client_tag %>
  <%= javascript_include_tag("turbo", type: "module") %>
  <%= vite_stylesheet_tag "frontend.scss" %>
  <%= vite_stylesheet_tag "frontend_tailwind.css" %>
<% end %>
```

```ruby
def static_assets_cache_key(name)
  return if ViteRuby.config.auto_build    # 开发环境按需编译时不缓存
  ["static-assets", name, request.protocol]
end

def process_fragment_cache(key, &block)
  return capture(&block) if key.nil? || !controller.perform_caching
  ProcessMemo.fetch(["fragment", *key]) { String.new(capture(&block).to_s) }.html_safe
end
```

三个细节值得注意：

- **存进程内存而不是 Redis**。片段只有几百字节，进程重启（也就是部署）时自然失效，不需要任何失效逻辑。
- **键里带 `request.protocol`**。`asset_host` 可能按协议生成 URL，少了这一项，HTTP 健康检查渲染出的片段会被 HTTPS 用户拿到。
- **`auto_build` 时直接旁路**。开发环境 Vite 按需编译，指纹会变，缓存反而会造成"改了没生效"。

### 3. 部署：预编译进镜像，增量上传，CDN 长缓存

流程是：Dockerfile 里 `ASSET_PRECOMPILE=1 rake assets:precompile`（Sprockets 和 Vite 一起出产物）→
Cloud Build 在滚动发布**之前**跑一个一次性 Job，把 `public/assets/` 和 `public/vite/` 传到对象存储 → `asset_host` 指向 CDN 域名。
上传任务里有三个讲究：

```ruby
always_upload = ->(key) {
  key.include?(".vite/manifest") ||
    File.basename(key).start_with?(".sprockets-manifest") ||
    File.basename(key).match?(/\Amanifest[^\/]*\.(json|js)\z/i)
}
# 已存在的指纹文件跳过；manifest 每次覆盖；ASSETS_GCS_PRUNE=1 才删孤儿
```

- 指纹文件名即内容，**存在就等于相同**，所以只做一次 list、不比 MD5，百万请求量级的站点每次部署也只传几十个新文件；
- manifest 不带指纹，必须每次覆盖；
- 删除旧文件是**显式开关**，默认不删。这一点很重要：蓝绿发布期间旧 Pod 还在输出引用旧指纹的 HTML，CDN 上也可能缓存着旧页面。

线上实测，两类产物的响应头都对：

```text
cache-control: public,max-age=31622400   # 366 天
content-encoding: br                     # JS/CSS 由 CDN 按 Accept-Encoding 压缩
age: 1402 … 1689753                      # 命中边缘缓存
```

### 4. 商品图：URL 即参数的缩放服务

商品图不走 Active Storage 的 variant，而是拼一个 URL：

```ruby
def image_resize_url(url, width:, height: nil, format: "jpg")
  "#{image_resize_endpoint}#{url}?width=#{width}&height=#{height}&format=#{format}"
end
```

尺寸档集中定义在 `Spree::Image.styles`（`mini: '48x48>'`、`large: '600x600>'`……），视图只调 `large_image(url)`、`small_image(url)`。
这正是[商品图管理](/posts/product-image-management/)里说的"百万级以后离开 Active Storage variant"的形态：
**不写 variant 记录、不在 Rails 进程里处理图片**，blob key 不变，所以 URL 永久不变，CDN 可以缓存一年（实测 `s-maxage=31622400`）。

实测同一张商品图在这个服务上的几种输出：

| 参数 | 字节 | 相对默认 |
| --- | ---: | ---: |
| `width=500&height=500&format=jpg`（当前默认） | 30,774 | — |
| `width=500&height=500&format=webp` | 20,824 | −32% |
| `width=500&height=500&format=avif` | 12,680 | **−59%** |
| `width=250&height=250&format=webp` | 7,000 | −77% |

也就是说，**能力已经有了，只是视图没用上**。这是第四节第 3 条。

### 5. Tailwind 4：`source(none)` + 显式 `@source`

```css
@import "tailwindcss" source(none);
@source "../../views";
@source "../../components";
@source "../../helpers";
@source "../../assets/javascripts";
@plugin "daisyui" { … }
```

Tailwind 4 默认会扫描整个项目（除 `.gitignore` 外）。在一个有 `node_modules`、`vendor`、上百个 CSV 报表和多个 Spree 扩展的仓库里，
这既慢，又会把无关字符串误判成类名。`source(none)` 关掉自动扫描、只列出真正写类名的目录，是对的。

同一个配置文件里还有一段注释写明了**为什么停用 PurgeCSS**：Tailwind 4 本来就按需生成，而 PurgeCSS 的默认提取器会把
`min-[1200px]:absolute`、`[&_img]:max-w-full` 这类任意值类名当成未使用的删掉。把停用原因写在配置旁边，比写进 wiki 有用得多。

### 6. 首屏提示：preconnect、字体 preload、PDP 首图 preload

```erb
<link rel="preconnect" href="https://assets.<site>" crossorigin>
<link rel="preconnect" href="https://img.<site>" crossorigin>
<link rel="preload" href="<%= vite_asset_path 'fonts/…woff2' %>" as="font" type="font/woff2" crossorigin="anonymous">
<% if @product&.dig(:images, 0) %>
  <link rel="preload" as="image" href="<%= large_image(...)[:url] %>" fetchpriority="high">
<% end %>
```

方向都对：两个资源域提前建连；字体自托管（不再用 Google Fonts），用 `vite_asset_path` 拿到带指纹的地址来 preload；
PDP 首图在 `<head>` 里就开始下载。不过 PDP 这条的实现有个 bug，见第四节第 4 条。

## 三、实测字节账

| 页面 | HTML（gzip） | 阻塞渲染的 CSS（Brotli） | JS（Brotli） | 首屏 LCP 图 |
| --- | ---: | ---: | ---: | --- |
| 首页 | 56 KB（原文 283 KB） | 3 个文件，66 KB（原文 380 KB） | 6 个文件，约 182 KB | **2.17 MB PNG** |
| PDP | 53 KB（原文 182 KB） | 3 个文件，66 KB | 7 个文件，约 182 KB | 600×600 JPEG，但另预加载了一张 800×800 |

首页 HTML 原文 283 KB 的构成：内联脚本 83 KB（其中 New Relic 加载器 81 KB）、内联 SVG 28 KB（81 个），其余是标记本身。

## 四、八个可提升点（按收益排序）

### 1. 首屏横幅绕过了缩放服务：2.17 MB → 113 KB

首页轮播、活动页头图、入口卡片这类**运营上传的图**，URL 是这样生成的：

```ruby
def build_url(blob)
  if ENV["ASSETS_URL"].present? && ActiveStorage::Blob.service.exist?(blob.key)
    File.join(ENV["ASSETS_URL"], blob.key)        # 直接给原图
  else
    rails_blob_path(blob, only_path: true)
  end
end
```

于是首页第一张横幅（带 `fetchpriority="high"`，也就是 LCP 元素）下载的是设计师导出的原始 PNG：

| 同一张横幅 | 字节 |
| --- | ---: |
| 原图 PNG 1784×1004（当前） | **2,173,698** |
| 缩放服务 `width=1784&format=jpg` | 186,312 |
| 缩放服务 `width=1784&format=webp` | 113,166（−95%） |
| 缩放服务 `width=1200&format=webp` | 64,790 |
| 缩放服务 `width=828&format=webp`（手机 2x） | 37,772（−98%） |

首页 13 张运营图里，超过 1 MB 的还有两张（1.65 MB、1.49 MB），其余在 50–460 KB。
在 4G 网络上，2 MB 的 LCP 图本身就要两三秒，再怎么调 JS 都救不回来。

改法很直接：`build_url` 返回 blob key，视图用和商品图同一套 `image_resize_url` 生成 `srcset`：

```erb
<% key = slide[:image_key] %>
<img class="dh-slide-media"
     src="<%= image_resize_url(key, width: 1200, format: 'webp') %>"
     srcset="<%= [640, 828, 1200, 1784].map { |w| "#{image_resize_url(key, width: w, format: 'webp')} #{w}w" }.join(', ') %>"
     sizes="(max-width: 768px) 100vw, 1660px"
     width="1784" height="1004"
     <%= 'fetchpriority="high"' if index.zero? %> alt="">
```

宽高写进标签（来自 blob metadata）同时解决 CLS。这类图数量少，不需要预生成，缩放服务第一次请求后 CDN 就缓存住了。

### 2. New Relic Browser 加载器内联：每页 28 KB gzip

`newrelic_rpm` 的 `browser_monitoring.auto_instrument` 默认开启，会把 Browser 加载器**整段内联**进 `<head>`。
这个站点在 New Relic 里选的是功能最全的加载器类型，实测内联脚本 **81,059 字节，gzip 后 27,976 字节**，
而整个首页 HTML gzip 后是 56,206 字节，也就是说**一半的 HTML 传输量是监控脚本**。

而且它在 HTML 里，就不能被浏览器缓存：Turbo Drive 每次导航都拉一整份 HTML，这 28 KB 每次都要重新下载；
它还排在所有 `<link rel="stylesheet">` 之前，解析它本身要占主线程时间。

可选的处理（按改动从小到大）：

1. 在 New Relic 的 Browser 应用设置里把加载器类型降一档（例如不需要 Session Replay 就别选带它的类型），再量一次内联体积；
2. 设 `browser_monitoring.auto_instrument: false`，在布局里用 `NewRelic::Agent.browser_timing_header` 手动插入，
   只在需要采集的 layout 里放（结账流程、PDP），后台和 API 渲染的页面不放；
3. 对采集做抽样：Browser 数据本来就是统计用的，不需要 100% 的页面都带完整加载器。

无论选哪个，改完都要回 New Relic 确认 `PageViewTiming` 的数据量没有断，见第五节。

### 3. 商品卡：固定 500×500 JPEG，没有 `srcset`

首页 109 个 `<img>` 中 80 多个是商品卡，全部是 `?width=500&height=500&format=jpg`，没有 `srcset`、没有 `<picture>`。
手机上一张卡片显示宽度大约 170 CSS 像素，2x 屏需要 340 像素，500 像素的 JPEG 多下了一倍多。

缩放服务支持 `format=avif|webp`，所以可以直接用 `<picture>` 交给浏览器选格式：

```erb
<picture>
  <source type="image/avif" srcset="<%= card_srcset(key, 'avif') %>" sizes="(max-width: 640px) 45vw, 250px">
  <source type="image/webp" srcset="<%= card_srcset(key, 'webp') %>" sizes="(max-width: 640px) 45vw, 250px">
  <img src="<%= image_resize_url(key, width: 500, height: 500, format: 'jpg') %>"
       width="500" height="500" loading="lazy" decoding="async" alt="…">
</picture>
```

```ruby
CARD_WIDTHS = [250, 360, 500].freeze
def card_srcset(key, format)
  CARD_WIDTHS.map { |w| "#{image_resize_url(key, width: w, height: w, format: format)} #{w}w" }.join(", ")
end
```

尺寸档要**少而固定**：每多一个宽度，缩放服务和 CDN 就多一份缓存。三档 × 两种格式，对百万商品来说也只是按访问量冷启动，不需要预生成。

顺带一提，缩放服务返回的 `content-type: image/jpg` 不是标准 MIME（应为 `image/jpeg`），浏览器能容忍，但部分爬虫和社交卡片抓取器不会。

### 4. PDP：预加载的图和渲染的图不是同一张

线上 PDP 的 `<head>` 里预加载的是 `?width=800&height=800`，而 `<picture>` 里实际渲染的 `<img>` 是 `?width=600&height=600`。
两个 URL 不同，浏览器就会**下载两次**，预加载不但没帮上忙，还和真正的 LCP 图抢带宽（本地 master 的代码里两处都是 600，说明线上版本或配置与代码库不一致，这本身也值得查）。

即使尺寸一致，结构上也有隐患：

- preload 用服务端的 `mobile?`（User-Agent 判断）选图，`<picture>` 用 `media="(max-width: 450px)"` 选图。
  平板、桌面窄窗口、UA 判断失误时，两边会选不同的 URL；
- 首图的 `<img>` 没有 `width`/`height`，图片到达前高度为 0，会产生 CLS。

改法是让**预加载和 `<picture>` 共用同一份 `srcset`/`sizes`**，不再在服务端猜设备：

```erb
<link rel="preload" as="image" fetchpriority="high"
      imagesrcset="<%= hero_srcset(key) %>" imagesizes="(max-width: 450px) 100vw, 600px">
…
<img src="<%= image_resize_url(key, width: 600, height: 600, format: 'webp') %>"
     srcset="<%= hero_srcset(key) %>" sizes="(max-width: 450px) 100vw, 600px"
     width="600" height="600" fetchpriority="high" alt="…">
```

`imagesrcset` + `imagesizes` 让浏览器用和 `<img>` 一样的规则挑候选，两边必然命中同一个 URL。

### 5. 全站 CSS 是一个包

`frontend.scss` 一个入口 `@import` 了 PDP、PLP、订单、账户、登录、评论、lightGallery、结账页脚……18 个文件；
`frontend_tailwind.css` 又是一整份。首页因此有 380 KB 原文、66 KB Brotli 的 CSS 在阻塞首次渲染，其中 lightGallery
的 668 行样式和它的图标字体（还带一份 base64 内联的 woff2）只有 PDP 用得到。

Vite 已经是多入口了，再往前走一步就行：

- 把 `frontend.scss` 按 layout 拆：公共（header/footer/flash/搜索）一份，PDP、账户、订单各一份，在对应的 view 里 `content_for :head`；
- lightGallery 的 CSS 和 JS 改成 PDP 上**点开大图时再动态 `import()`**；
- 拆完用 Chrome DevTools 的 Coverage 面板看首页 CSS 使用率，目标是首页的阻塞 CSS 低于 30 KB Brotli。

### 6. `all.js`：394 KB 的 legacy 包每页都下载

Sprockets 这个入口 `require` 了 jQuery 3.7.1、Spree 前台、`require_tree .`（Swiper、lightGallery 的压缩版都在目录里）以及五个扩展的 JS。
它带 `defer`，不阻塞解析，但仍然要下载、解析、执行；它初始化的 Swiper 还会改变图库高度，是手机端 CLS 的来源之一（见 5.3）。

- Swiper 只在 Sprockets 包里（Vite 那边只引了它的 CSS），通过 `window.Swiper` 全局使用。
  把轮播改成 Stimulus 控制器，在控制器里 `import("swiper")`，首页以外的页面就不用下载它；
- `require_tree .` 是最该先拆的：它让"往目录里放一个文件"等于"全站多一个依赖"；
- 长期目标是把 Spree 扩展的 JS 逐个迁进 Vite，最后删掉 Sprockets（这时可以换 Propshaft 只管图片和 `turbo.js`，或者让 Vite 连 `@hotwired/turbo` 一起打包）。

这一条工作量最大，RUM 里手机端 INP 并不差（见 5.1），收益主要在 CLS 和首次加载，所以放在第 6。

### 7. Vite 标签没有 `data-turbo-track`

只有 Sprockets 的 `all.js` 带了 `'data-turbo-track': 'reload'`，Vite 的几个入口没有。
Turbo Drive 只拿带这个属性的元素判断"资源变了，需要整页刷新"。只有 Vite 产物变化的那次部署，`all.js` 的指纹不变，
已经打开的标签页继续做 Turbo 导航，新的 HTML 会和旧的 `frontend.js` 一起运行，新加的 Stimulus 控制器不会注册，改过的 data 属性对不上旧代码。

`vite_javascript_tag` 和 `vite_stylesheet_tag` 都接受任意 HTML 属性，补上即可：

```erb
<%= vite_javascript_tag "frontend.js", type: "module", "data-turbo-track": "reload" %>
<%= vite_stylesheet_tag "frontend_tailwind.css", "data-turbo-track": "reload" %>
```

### 8. 运维小项

- **`config.assets.compile` 默认仍为 `true`**。代码里已经留了 `ASSETS_COMPILE=false` 的开关，说明团队知道风险：
  缺一个预编译产物时，Sprockets 会在 Web 进程里现场编译（3.x 还会加锁），表现为某个请求突然多出几秒。上传 Job 已经稳定，可以把默认值翻过来；
- **Sprockets 3.7.5** 是 2020 年以前的版本线，配 `sass-rails 6`。既然 CSS 已全部交给 Vite，Sprockets 只剩 JS 和图片，
  升级或替换的成本比看上去低；
- **Terser 的 `mangle.reserved` 列了一串 Stimulus action 名**，但 `reserved` 只作用于变量名，
  类方法是属性，在没开 `mangle.properties` 时本来就不会被改名。这段配置目前无害也无效，注释却会让人以为它在保护什么，
  哪天有人打开属性混淆，真正需要的是 `mangle.properties.reserved`；
- **清理旧产物**（`ASSETS_GCS_PRUNE=1`）要保留最近 N 个版本的指纹文件，而不是只保留当前版本：CDN 和浏览器里还有引用旧指纹的 HTML。

## 五、New Relic：线上真实用户怎么说

这个站点的 New Relic Browser 一直在采集（HTML 里的 `NREUM` 加载器，agent `1.324.1`），
`PageViewTiming` 每天大约 280 万条。下面的数字都来自 NerdGraph 只读 NRQL，**窗口为 2026-12-11 至 12-18 的 7 天**，
统一用 p75（Core Web Vitals 的判定口径）；LCP/INP 的单位是秒，CLS 无单位。

### 5.0 先清洗：每天 42 万个"手机用户"是爬虫

第一条 NRQL 就不对劲：手机端除商品页和首页之外的 PageView，7 天有 **700 万**次，是手机商品页的 25 倍。拆开看：

```sql
SELECT count(*), uniqueCount(session) FROM PageView
WHERE deviceType = 'Mobile'
FACET capture(pageUrl, r'https://[^/]+/(?P<p>[^?]{0,40}).*'), userAgentName
SINCE 1 day ago
```

一天里有约 42 万次落在 `/products`（搜索列表）上，**会话数和 PageView 数几乎相等**（每个会话只看一页），
按 `asnOrganization` 分组，前两名是两个数据中心网段，各占 28 万和 27 万，而 `webdriverDetected` 全是 `false`。
这是能执行 JS 的无头爬虫，伪装成手机 Chrome，绕过了 Browser agent 的自动化检测。

两个后果：

- **任何不分页面类型的 RUM 平均值都被它拖坏了**。手机端"其他页面"这一组的 PageView p75 是 5.9 秒，而手机商品页只有 3.1 秒；
- 它也在下载上面那些 JS、CSS 和图片，CDN 流量和 New Relic 的数据摄入量都在为它付费。

所以下文所有查询都**按页面类型拆**（`browserTransactionName`），不看全站平均。长期的做法是在 New Relic 里建一个过滤后的仪表盘，
用 `WHERE asnOrganization NOT IN (...)` 排掉已知机房网段，同时在边缘（WAF / Cloud Armor）限速。

### 5.1 基线：按页面类型 × 设备

```sql
SELECT percentile(largestContentfulPaint, 50, 75, 90), count(*)
FROM PageViewTiming
WHERE timingName = 'largestContentfulPaint'
FACET CASES(
  WHERE browserTransactionName LIKE '%/products/*' AS 'PDP',
  WHERE browserTransactionName LIKE '%:443/'       AS 'Home',
  WHERE browserTransactionName LIKE '%/*/products' AS 'PLP'
), deviceType
SINCE 7 days ago
```

INP、CLS 把 `timingName` 和字段换掉即可。结果（p75，括号里是 7 天样本数）：

| 页面 | 设备 | LCP | INP | CLS |
| --- | --- | ---: | ---: | ---: |
| PDP | Mobile（58 万） | 1.22 | 0.064 | **0.199** |
| PDP | Desktop（23 万） | 1.72 | **0.266** | 0.046 |
| Home | Mobile（8 千） | 1.59 | 0.096 | 0.038 |
| Home | Desktop（3.7 千） | 2.19（p90 **7.38**） | 0.104 | 0.003 |
| PLP | Mobile（4 千） | 1.28 | 0.096 | **0.246** |
| 单页结账 | 全部（3.8 万） | **2.56** | — | — |

对照 Google 的阈值（LCP ≤ 2.5 秒、INP ≤ 0.2 秒、CLS ≤ 0.1 为"良好"），这个站点的 LCP 中位水平不差，
真正的问题是三个：**桌面首页 LCP 的长尾**、**手机端 CLS**、**桌面 PDP 的 INP**。

### 5.2 首页 LCP：RUM 证实就是那张原图

```sql
SELECT count(*), percentile(largestContentfulPaint, 75, 90), average(elementSize)
FROM PageViewTiming
WHERE timingName = 'largestContentfulPaint' AND browserTransactionName LIKE '%:443/'
FACET deviceType, elementTagName, elementUrl
SINCE 7 days ago
```

| LCP 元素 | 设备 | 样本 | p75 | p90 |
| --- | --- | ---: | ---: | ---: |
| 第一张横幅（2.17 MB PNG） | Mobile | 7,070 | 1.34 | 2.19 |
| 第一张横幅（2.17 MB PNG） | Desktop | 3,048 | 1.53 | 3.19 |
| 第二张横幅（1.49 MB PNG） | Desktop | 141 | **15.9** | 21.3 |
| 活动区块背景图（原图） | Desktop | 105 | 4.31 | 6.19 |
| 第三方营销弹窗图片 | Mobile | 624 | **9.06** | 11.4 |

第四节第 1 条在 RUM 里得到了直接印证：首页八成以上的访问（手机 85%、桌面 81%），LCP 元素就是那张原图 PNG。p75 看着还行，是因为它有 `fetchpriority="high"`、
CDN 命中、多数用户网络好；但 p90 已经 3 秒以上。而在第二张横幅成为 LCP 元素的那些访问里，**1.49 MB 的 PNG 让 p75 涨到 16 秒**。
换成缩放服务的 WebP 之后，这两行应当落到和第一行同一个量级。

另一个意外是第三方营销弹窗（邮件订阅那类）的图片成了手机首页约 7% 访问的 LCP 元素，p75 9 秒。
它不在本文的资源管线里，但说明**第三方脚本插进来的图也会被算进 LCP**，弹窗应该延迟到 LCP 之后再出现。

### 5.3 手机 CLS：被推走的是信息区，推它的是图库

```sql
SELECT count(*), percentile(cumulativeLayoutShift, 75)
FROM PageViewTiming
WHERE timingName = 'cumulativeLayoutShift' AND deviceType = 'Mobile'
  AND cumulativeLayoutShift > 0.1
FACET largestShiftTarget
SINCE 7 days ago
```

| 偏移最大的元素 | 样本 | p75 |
| --- | ---: | ---: |
| `#product-details-tabs`（PDP 详情标签区） | 8,852 | 0.37 |
| `#info-section`（PDP 信息区） | 7,326 | 0.25 |
| 营销弹窗容器 | 1,864 | 0.25 |
| 支付组件 iframe（结账） | 1,343 | **0.74** |
| `picture`（PDP 首图） | 1,161 | 0.12 |
| 收货地址组件 iframe（结账） | 1,150 | 0.23 |
| `footer`（PDP 页脚） | 947 | 0.54 |
| `#similar-items-container`（相似商品） | 779 | 0.29 |

`largestShiftTarget` 记的是**被推动的元素**，不是推它的那个。`#info-section` 和 `#product-details-tabs` 都是服务端直接渲染的，
它们本身不会晚到；在手机的单列布局里，它们正好排在商品图库下面。图库有两个会改变高度的时刻：

- 首图 `<img>` 没有 `width`/`height`（第四节第 4 条），图片到达前高度为 0；
- 轮播靠 `all.js` 里的 Swiper 初始化，而 `all.js` 是 `defer` 的大包，初始化前后 `.swiper` 的高度不同。

所以图库下面的信息区、标签区、页脚整块往下移（`picture` 本身也以 1,161 次出现在榜上）。
修法是**给图库容器固定比例**（商品图是正方形，`aspect-ratio: 1` 加上 `max-height`），让高度不依赖图片和 JS 何时到达。
相似商品（`related.js` 异步拉取）和结账页的两个第三方 iframe 是真正的"后插内容"，同样用 `min-height` 占位。

对资源管线的启示是：`<img width height>` 是必要条件，不是充分条件；**`defer` 的 JS 改变布局，同样是 CLS**。

### 5.4 桌面 PDP 的 INP：加入购物车

```sql
SELECT count(*), percentile(interactionToNextPaint, 75)
FROM PageViewTiming
WHERE timingName = 'interactionToNextPaint' AND deviceType = 'Desktop'
  AND browserTransactionName LIKE '%/products/*' AND interactionToNextPaint > 0.2
FACET interactionType, interactionTarget
SINCE 7 days ago
```

超过 200 毫秒的交互里，排名靠前的目标是**加入购物车按钮**（两种写法合计约 1 万次，p75 0.79–0.96 秒）和
**购物车侧栏底部**（约 2 千次，p75 1.42 秒）。手机端同一页面的 INP p75 只有 0.064 秒，桌面反而差，说明问题不在设备性能，
而更可能在桌面独有的交互路径上（例如加购后打开的购物车侧栏）。下一步要用 DevTools Performance 面板在桌面布局下录一次加购，确认长任务落在哪段代码。

这类问题通常不是包体积造成的，而是点击处理器里的同步工作。常见的改法是让处理器先只做"按钮进入 loading 状态"这一件事，
网络请求和侧栏渲染放到下一帧（`requestAnimationFrame` 之后或 `scheduler.yield()`），用这条 NRQL 的 p75 做回归指标。

### 5.5 验证规则

1. **按页面类型拆，排掉爬虫网段**，不看全站平均；
2. **用 p75 比，按 `deviceType` 拆**，改动前后各取至少 7 天（覆盖周末流量结构）；
3. 改图片看 5.2 那条（LCP 元素的 `elementUrl` 应变成 `img.<site>/…&format=webp`），改布局看 5.3，改 JS 看 5.4；
4. Lighthouse 是实验室数据，用来调试；进周报的数字来自 RUM。

## 六、改进路线图

| 顺序 | 改动 | 工作量 | 预期收益 | 用哪条 NRQL 验证 |
| --- | --- | --- | --- | --- |
| 0 | 建排除机房网段的 RUM 仪表盘；边缘限速那批爬虫 | 小 | 数据可信；CDN 与摄入量下降 | 5.0 |
| 1 | 运营图改走缩放服务 + `srcset` + 宽高 | 小（一个方法、三个 partial） | 首页 LCP 图 −95% 字节，桌面 p90 7.4 秒应大幅回落 | 5.2 |
| 2 | PDP 图库容器 `aspect-ratio`，首图写宽高 | 小 | 手机 PDP CLS p75 0.199 → < 0.1 | 5.3 |
| 3 | PDP 预加载与 `<img>` 共用 `imagesrcset` | 小 | PDP 少一次 600–800 px 下载 | 5.1（LCP） |
| 4 | Vite 标签加 `data-turbo-track` | 极小 | 消除部署后的新旧代码混跑 | 无（看前端报错率） |
| 5 | New Relic 加载器降级或按 layout 注入 | 小 | 每页 HTML −28 KB gzip | `PageView` 的 `networkDuration` |
| 6 | 加购点击处理器让出主线程 | 小 | 桌面 PDP INP p75 0.266 → < 0.2 | 5.4 |
| 7 | 商品卡 `<picture>` + AVIF/WebP + 三档宽度 | 中 | 列表页图片字节 −50% 以上 | 5.1 |
| 8 | 拆 `frontend.scss`、lightGallery 按需加载 | 中 | 首页阻塞 CSS 减半 | 5.1（FCP/LCP） |
| 9 | `ASSETS_COMPILE=false` 设为默认 | 极小 | 消除运行时编译的长尾 | APM 慢事务 |
| 10 | Swiper/lightGallery 改 Stimulus + `import()`，拆 `require_tree` | 大 | 首次加载 JS −100 KB 原文以上 | 5.1、5.3 |

前六条加起来是两三天的工作，覆盖了 RUM 里三个超标指标（桌面首页 LCP 长尾、手机 CLS、桌面 INP）。

## 七、验收清单

- [ ] 首页 LCP 元素不再是 PNG 原图，`elementUrl` 指向缩放服务的 WebP/AVIF；
- [ ] 每个 `fetchpriority="high"` 的图片都有 `width`/`height`，且和 `<link rel="preload">` 是同一个候选集；
- [ ] `curl` 首页，内联脚本总量低于 10 KB；
- [ ] 所有 Vite 入口标签带 `data-turbo-track="reload"`；
- [ ] 首页阻塞 CSS（Brotli）低于 30 KB，Coverage 使用率高于 50%；
- [ ] 生产环境 `config.assets.compile == false`，上传 Job 失败时部署中止；
- [ ] 手机 PDP 的 CLS p75 < 0.1，桌面 PDP 的 INP p75 < 0.2 秒（5.3、5.4 的 NRQL，排除机房网段）；
- [ ] 5.1 那张表有改动前后各 7 天的对比。
