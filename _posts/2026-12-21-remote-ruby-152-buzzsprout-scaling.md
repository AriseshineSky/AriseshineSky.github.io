---
title: "600 ms、几十万 RSS feed 与一个会变身的 variant URL：Buzzsprout 的扩容复盘"
date: 2026-12-21 04:30:00 -0600
categories: [ruby, notes]
tags: [remote-ruby, ruby, rails, active-storage, cdn, rss, scaling, s3]
description: >-
  Buzzsprout 早期用 Active Storage 的 redirect 模式发 MP3，每个下载请求都要过一次应用：
  一次验签、一次 blobs 表查询、一次存储层签名，口播是 600 ms（@00:18:01）。
  这篇把这条路径拆开看，再讲绕过 `/rails/storage` 直连资产 URL 的修法、代理模式 CDN
  为什么在 PB 级失效，以及升级 Rails Edge 改掉 variant URL 后几十万 RSS feed 一起炸的过程。
---

> 素材：Remote Ruby #152 — Scaling Buzzsprout（Tom Rossi），[remoteruby.com/2260490/episodes/14003768](https://www.remoteruby.com/2260490/episodes/14003768)。
> 原文摘录：[Remote Ruby 技术摘录](/posts/remote-ruby-technical-notes/) · 源码对照：`rails/rails` v8.1.3（仅当引用 Rails 源码）。
> 说明：本文是单期精读；节目里的数字均为口播、未复现，正文标「口播」。

这期不是性能课，是一份**事故复盘**。Buzzsprout 是播客托管服务，音频就是产品本身，所以他们踩的
两个坑都不是「代码写得慢」，而是「请求路径上多了一层」和「URL 被第三方当成了协议」。前者能改代码，
后者只能承认现实：写进 RSS 的东西就是公开契约。

素材说明：这期在 RSS 里没有期号，按发布时间（2023-12-08）与站内序号记为 #152。下文所有引号和
`@hh:mm:ss` 都取自这一期；技术摘录同节还有 #369 的基础设施经济学，属于另一期，本文不引用。

## TL;DR

- 早期音频直接从应用服务器发，几乎没缓存没 CDN（@00:14:35）；文件在应用机上只留 ~90 天，之后进 S3 冷归档（@00:14:44）。
- 一个病毒式传播的播客跑在 **$9/月** 套餐上，带来 **$10k+** 带宽账单（口播，@00:15:47）——CDN 从 CloudFront 换到 Cloudflare、迁 Kubernetes 都是被这笔账单逼出来的。
- 最扎人的路径：「Then our server would check S3 to see if the asset exists」（@00:17:52），「that request, I wanna say, took 600 milliseconds. Made no sense.」（口播，@00:18:01）。
- redirect 模式的本质是「应用先确认、再 302」：`activestorage/app/controllers/active_storage/blobs/redirect_controller.rb:12-15` 里一次验签加一次 `@blob.url`，而 302 自身只能缓存 `service_urls_expire_in`（默认 5 分钟，`activestorage/lib/active_storage.rb:357`）。
- 修法很土但正确：绕过 `/rails/storage`，直接链到资产 URL（@00:18:15）。代价是接受「URL 永久公开」——而这正好是 RSS 要的。
- 代理模式 CDN（字节先拉到 web server 再吐）在 PB 级存储上直接不可用（@00:19:38）。
- 升级 Rails Edge 改了 variant URL，几十万条 feed 的图片地址一起变（@00:24:34），Amazon 在 24 小时内停止摄入（@00:25:11），因为主流目录就是每 5 分钟轮询一次（@00:26:20）。

<details markdown="1">
<summary>English</summary>

This episode is not a performance lecture but an **incident review**. Buzzsprout hosts podcasts, so audio is the product; neither problem they hit was "slow code", but "an extra layer on the request path" and "a third party treating a URL as a protocol". The first is fixable in code. The second only by admitting reality: anything written into an RSS feed is a public contract.

Sourcing: this episode has no number in the feed; it is called #152 here by publish date (2023-12-08) and site ordering. Every quote and `@hh:mm:ss` below comes from this episode. The dossier section also carries #369 infrastructure economics, a different episode, not used here.

- Early audio came straight from app servers with almost no caching or CDN (@00:14:35); files stayed ~90 days then moved to S3 cold storage (@00:14:44).
- A viral podcast on a **$9/month** plan produced a **$10k+** bandwidth bill (spoken, @00:15:47) — the move from CloudFront to Cloudflare and to Kubernetes was forced by that bill.
- The sharpest path: "Then our server would check S3 to see if the asset exists" (@00:17:52), "that request, I wanna say, took 600 milliseconds. Made no sense." (spoken, @00:18:01).
- Redirect mode is "app confirms, then 302": one signature check plus one `@blob.url` in `activestorage/app/controllers/active_storage/blobs/redirect_controller.rb:12-15`, and the 302 itself is only cacheable for `service_urls_expire_in` (5 minutes by default, `activestorage/lib/active_storage.rb:357`).
- The fix is crude but right: bypass `/rails/storage` and link the asset URL directly (@00:18:15). The price is a permanently public URL — exactly what RSS needs.
- A proxy-mode CDN (pull bytes through the web server) is unusable at petabyte scale (@00:19:38).
- Upgrading Rails Edge changed variant URLs, rewriting image URLs in hundreds of thousands of feeds at once (@00:24:34); Amazon stopped ingesting within 24 hours (@00:25:11), because mainstream directories poll every 5 minutes (@00:26:20).

</details>

## 一、背景：字节不该经过应用进程

音频一开始就是从应用服务器本地磁盘发出去的，几乎没有缓存，也没有 CDN（@00:14:35）。文件在
应用服务器上留约 90 天，更老的进 S3 冷归档（@00:14:44）。小规模时这完全合理：文件在本地，
`send_file` 一行就出门。

问题是播客流量极不均匀：一个播客突然火了，下载量几小时内涨几个数量级，请求全打到那几台机器上。

> 一个病毒式传播的播客跑在 $9/月的套餐上，带来 $10k+ 的带宽账单 —— 口播，@00:15:47

这笔账单买来的教训一句话：**字节不该经过应用进程**。之后他们做了两件事——CDN 从 CloudFront 换到
Cloudflare，服务迁到 Kubernetes。前者解决「谁发字节」，后者解决「应用怎么扛住控制面请求」。

<details markdown="1">
<summary>English</summary>

Audio started out served from app server local disks, with almost no caching and no CDN (@00:14:35). Files stayed about 90 days, then moved to S3 cold storage (@00:14:44). At small scale this is perfectly reasonable: the file is local and `send_file` is one line.

The problem is that podcast traffic is extremely uneven: one show goes viral, downloads jump by orders of magnitude within hours, and every request lands on those few machines.

> A viral podcast on a $9/month plan produced a $10k+ bandwidth bill — spoken, @00:15:47

The lesson in one sentence: **bytes should not pass through the application process**. They then did two things — switched the CDN from CloudFront to Cloudflare, and moved to Kubernetes. The first answers "who sends the bytes", the second "how the app survives control-plane traffic".

</details>

## 二、600 ms 在花什么：redirect 模式的一条请求路径

> "Then our server would check S3 to see if the asset exists" —— @00:17:52
>
> "that request, I wanna say, took 600 milliseconds. Made no sense." —— 口播，@00:18:01

对上 Active Storage 的源码就明白了。默认 `url_for(attachment)` 给的不是存储层地址，而是一个
**指向应用**的地址，由控制器再 302 到真正的资产：

```ruby
# activestorage/config/routes.rb:5-12（节选）
get "/blobs/redirect/:signed_id/*filename" => "active_storage/blobs/redirect#show", as: :rails_service_blob
get "/representations/redirect/:signed_blob_id/:variation_key/*filename" => "active_storage/representations/redirect#show"
```

控制器只有四行：

```ruby
# activestorage/app/controllers/active_storage/blobs/redirect_controller.rb:12-15
def show
  expires_in ActiveStorage.service_urls_expire_in
  redirect_to @blob.url(disposition: params[:disposition]), allow_other_host: true
end
```

这四行背后是三件事，全部在应用进程里做：**解签名**（`:signed_id` 由 `ActiveStorage.verifier` 签过）、
**查库**（拿 id 点查 `active_storage_blobs`）、**签存储 URL**（公有桶给永久 URL，私有桶给带过期时间的
签名 URL，`activestorage/lib/active_storage/service.rb:119-131`）。

也就是说每次下载音频，数据库就多一次点查。600 ms 单看不算灾难，被机器人轮询就是另一回事
（@00:18:10）。更麻烦的是 302 天生不适合长缓存：

```ruby
# activestorage/lib/active_storage.rb:357
mattr_accessor :service_urls_expire_in, default: 5.minutes
```

`expires_in 5.minutes` 意味着这个 302 最多缓存 5 分钟。一个每 5 分钟轮询的目录（@00:26:20）刚好
卡在边界上，几乎每次轮询都穿透到应用——「600 ms 一个请求」变成「应用被打塌」的机制就在这里。

一个需要标清的细节：v8.1.3 的 `RedirectController` 里**看不到** S3 存在性请求，能确定的是验签、
查库、签名三步都在请求路径上。口播说的「检查 S3」更可能来自当时更早的版本或他们自加的一层；
这不影响结论，600 ms 用数据库点查加签名已经能解释。

<details markdown="1">
<summary>English</summary>

> "Then our server would check S3 to see if the asset exists" — @00:17:52
>
> "that request, I wanna say, took 600 milliseconds. Made no sense." — spoken, @00:18:01

The Active Storage source explains it. By default `url_for(attachment)` does not return a storage URL but one **pointing at the app**, and a controller redirects to the real asset:

```ruby
# activestorage/config/routes.rb:5-12（节选）
get "/blobs/redirect/:signed_id/*filename" => "active_storage/blobs/redirect#show", as: :rails_service_blob
get "/representations/redirect/:signed_blob_id/:variation_key/*filename" => "active_storage/representations/redirect#show"
```

The controller is four lines:

```ruby
# activestorage/app/controllers/active_storage/blobs/redirect_controller.rb:12-15
def show
  expires_in ActiveStorage.service_urls_expire_in
  redirect_to @blob.url(disposition: params[:disposition]), allow_other_host: true
end
```

Behind them sit three jobs, all inside the app process: **verify the signature** (`:signed_id` is signed by `ActiveStorage.verifier`), **query the database** (look the id up in `active_storage_blobs`), and **sign the storage URL** (permanent for a public bucket, expiring for a private one, `activestorage/lib/active_storage/service.rb:119-131`).

So every audio download costs one database point lookup. 600 ms alone is survivable; with bots polling it is not (@00:18:10). Worse, a 302 is inherently not long-cacheable:

```ruby
# activestorage/lib/active_storage.rb:357
mattr_accessor :service_urls_expire_in, default: 5.minutes
```

`expires_in 5.minutes` caps the 302's cache life at five minutes. A directory polling every five minutes (@00:26:20) lands exactly on that boundary, so nearly every poll reaches the app — that is how "600 ms per request" becomes "the app collapses".

One detail to label: the v8.1.3 `RedirectController` contains **no** S3 existence check; what is certain is signature verification, the database lookup and signing. The spoken "check S3" likely comes from an earlier version or a custom layer; the conclusion is unchanged, since a point lookup plus signing already explains 600 ms.

</details>

## 三、修法：绕过 `/rails/storage`，直连资产 URL

> "绕过 `/rails/storage`，直接链到资产 URL" —— @00:18:15

改动把三步砍掉两步：不再验签、不再查库，客户端直接去对象存储或 CDN 取字节。代价是所有链接
都变成「不可撤销的公开地址」，所以要先想清楚 URL 从此代表什么。Rails 里这对应两种行为完全不同的 URL：

`ActiveStorage::Blob#url`（`activestorage/app/models/active_storage/blob.rb:235-238`）把 `expires_in` 透传给 service，
service 再按桶的公开性二选一：

```ruby
# activestorage/lib/active_storage/service.rb:119-131（公有桶 / 私有桶分叉）
def url(key, **options)
  public? ? public_url(key, **options) : private_url(key, **options)
end
```

```ruby
# app/models/episode.rb
class Episode < ApplicationRecord
  has_one_attached :artwork

  # 公有桶：public_url，永久；私有桶：presigned，expires_in 到期即失效
  def artwork_url
    artwork.blob&.url(expires_in: 1.year)
  end
end
```

三个必须接受的后果：

| 事实 | 后果 | 应对 |
| --- | --- | --- |
| URL 里没有签名 | 谁拿到谁能读 | 只对公开资产直连；私有附件继续走 redirect |
| URL 绑定 `blob.key` | 换文件会换 key，旧链接 404 | 换文件时保持 key，或接受死链 |
| 没有 302 就没有 `expires_in` | 缓存策略归你 | CDN 长 TTL + 版本化文件名 |

这是本文最想强调的一条：**绕过 redirect 不是性能小优化，它把 URL 的语义从「受控的临时跳转」
改成「永久公开标识」**。改完之后缓存、鉴权、失效三件事全归你自己管。

<details markdown="1">
<summary>English</summary>

> "Bypass `/rails/storage` and link the asset URL directly" — @00:18:15

The change removes two of three steps: no signature check, no database lookup, and clients fetch bytes straight from object storage or the CDN. The price is that every link becomes an irrevocable public address, so decide what the URL now means. In Rails this maps to two URL kinds with completely different behaviour:

`ActiveStorage::Blob#url` (`activestorage/app/models/active_storage/blob.rb:235-238`) passes `expires_in` down to the service,
which then picks one of two branches based on whether the bucket is public:

```ruby
# activestorage/lib/active_storage/service.rb:119-131（公有桶 / 私有桶分叉）
def url(key, **options)
  public? ? public_url(key, **options) : private_url(key, **options)
end
```

```ruby
# app/models/episode.rb
class Episode < ApplicationRecord
  has_one_attached :artwork

  # 公有桶：public_url，永久；私有桶：presigned，expires_in 到期即失效
  def artwork_url
    artwork.blob&.url(expires_in: 1.year)
  end
end
```

Three consequences you must accept:

| Fact | Consequence | Response |
| --- | --- | --- |
| No signature in the URL | Anyone holding it can read | Direct links only for public assets; keep redirect for private attachments |
| URL bound to `blob.key` | Replacing a file changes the key and 404s old links | Keep the key when replacing, or accept dead links |
| No 302 means no `expires_in` | Caching is your problem | Long CDN TTLs plus versioned filenames |

The point this post wants to land: **bypassing the redirect is not a micro-optimisation — it redefines the URL from "controlled temporary detour" to "permanent public identifier"**. After that, caching, authorisation and invalidation are all yours.

</details>

## 四、被否掉的路：代理模式 CDN 在 PB 级不可用

另一条看起来更干净的方案是代理模式：应用去存储拉字节再吐给客户端，让 CDN 缓存「应用 URL」。
官方指南推荐这条路做 CDN，因为代理控制器会主动声明可缓存：

```ruby
# activestorage/app/controllers/active_storage/blobs/proxy_controller.rb:18
http_cache_forever public: true do
  response.headers["Accept-Ranges"] = "bytes"
  send_blob_stream @blob, disposition: params[:disposition]
end
```

`http_cache_forever public: true` 比 redirect 的 5 分钟友好得多。但字节仍然得穿过应用服务器，
CDN 只是挡在前面。Buzzsprout 的结论很干脆：

> 代理模式 CDN 在 PB 级存储上直接不可用 —— 口播，@00:19:38

推一下原因：平时命中率高，一切正常；热门播客发新一期时缓存集体失效，回源流量以「整个热门节目的
体量」为单位同时打到应用集群。这不是加机器能解决的，只是把带宽成本搬回自己的机房。

<details markdown="1">
<summary>English</summary>

The other clean-looking option is proxy mode: the app pulls bytes from storage and streams them out, letting the CDN cache an "application URL". The official guide recommends this for CDNs, because the proxy controller declares cacheability:

```ruby
# activestorage/app/controllers/active_storage/blobs/proxy_controller.rb:18
http_cache_forever public: true do
  response.headers["Accept-Ranges"] = "bytes"
  send_blob_stream @blob, disposition: params[:disposition]
end
```

`http_cache_forever public: true` is far friendlier than the redirect's five minutes. But bytes still flow through app servers, with the CDN merely in front. Buzzsprout's verdict is blunt:

> A proxy-mode CDN is simply unusable on petabyte-scale storage — spoken, @00:19:38

The reason: with a high hit rate everything looks fine; when a popular show publishes, caches miss together and origin traffic arrives in units of "one entire popular show" against the app cluster. More machines do not fix that; it just moves the bandwidth bill back into your own data centre.

</details>

## 五、variant URL 是公开契约：几十万 feed 一起炸

> "it changed the variant URL. So when we deployed it, all of our RSS feeds, hundreds of thousands of RSS feeds" —— @00:24:34

起因是升级 Rails Edge：variant（缩略图、封面尺寸）的 URL 格式变了。部署后，几十万条 feed 里的
图片地址**同时**变化，连锁反应按分钟计：

| 时间 | 发生什么 |
| --- | --- |
| T+0 | 部署完成，feed 里的图片 URL 全部换成新形状 |
| T+0 ~ 5 min | 所有「轮询 + diff」的下游目录发现内容变了 |
| T+5 min ~ | 目录按新 URL 重抓图片，量按 feed 数放大 |
| 24 小时内 | Amazon 停止摄入 Buzzsprout 的 feed（@00:25:11） |

两个背景让情况更糟：**没有推送，只有轮询**——Podping / pub-sub-hub 这类推送方案存在（@00:25:50），
但 Amazon、Apple、Spotify 都不用，主流目录就是每 5 分钟抓一次（@00:26:20）；而且**URL 变更被当成
内容变更**，enclosure URL 一变就等于「这一期更新了」。

variant URL 为什么这么脆？因为路径里嵌着两份编码：

```ruby
# activestorage/config/routes.rb:9
get "/representations/redirect/:signed_blob_id/:variation_key/*filename" => "active_storage/representations/redirect#show"
```

`:signed_blob_id` 是 blob id 的签名（换签名器配置就变），`:variation_key` 是变换集合的编码——
`ActiveStorage::Variation` 用 digest 区分变换（`activestorage/app/models/active_storage/variation.rb:79-81` 是
`OpenSSL::Digest::SHA1.base64digest Marshal.dump(transformations)`），所以**改 resize 参数也换 URL**。

于是升级框架、改图片尺寸、换签名密钥，三件事都会静默改写几十万个公开 URL。这就是「URL 是契约」
的具体形状。

<details markdown="1">
<summary>English</summary>

> "it changed the variant URL. So when we deployed it, all of our RSS feeds, hundreds of thousands of RSS feeds" — @00:24:34

The trigger was upgrading Rails Edge: the URL format for variants (thumbnails, cover sizes) changed. After deploy, image URLs in hundreds of thousands of feeds changed **at once**, and the chain reaction is measured in minutes:

| Time | What happens |
| --- | --- |
| T+0 | Deploy finishes; image URLs in every feed take a new shape |
| T+0–5 min | Every downstream directory that polls and diffs sees the content change |
| T+5 min onward | Directories refetch images at the new URLs; volume multiplies by feed count |
| Within 24 hours | Amazon stops ingesting Buzzsprout feeds (@00:25:11) |

Two background facts make it worse: **no push, only polling** — push schemes like Podping / pub-sub-hub exist (@00:25:50) but Amazon, Apple and Spotify do not use them, so directories fetch every five minutes (@00:26:20); and **a URL change is read as a content change**, so a new enclosure URL means "this episode was updated".

Why are variant URLs so brittle? The path embeds two encodings:

```ruby
# activestorage/config/routes.rb:9
get "/representations/redirect/:signed_blob_id/:variation_key/*filename" => "active_storage/representations/redirect#show"
```

`:signed_blob_id` is a signature over the blob id (rotate the verifier and it changes), and `:variation_key` encodes the transformation set — `ActiveStorage::Variation` distinguishes transformations by digest (`activestorage/app/models/active_storage/variation.rb:79-81` is `OpenSSL::Digest::SHA1.base64digest Marshal.dump(transformations)`), so **changing resize parameters changes the URL too**.

Upgrading the framework, tweaking sizes and rotating a signing secret therefore all silently rewrite hundreds of thousands of public URLs. That is what "a URL is a contract" means concretely.

</details>

## 六、三条能进代码审查的规则

**一、写进 feed / 邮件 / 导出的 URL 不能依赖应用状态。** 带 `signed_id` 的 redirect URL 依赖你的
签名密钥，私有桶 URL 会过期，两者都不合格。合格的只有自建稳定路径或公有桶的永久 URL。

**二、URL 形状要用测试钉住。** 今天 `url_for` 的输出被当内部实现随便重构；进了 RSS 就该按 API 测：

```ruby
# spec/models/episode_url_spec.rb
it "keeps the enclosure URL shape stable" do
  url = episode.artwork_url
  expect(url).to match(%r{\Ahttps://cdn\.example\.com/audio/[0-9a-f]{64}\.mp3\z})
  expect(url).not_to include("/rails/active_storage")
end
```

**三、变更前先算「谁在轮询我」。** 升级框架、改图片尺寸、换 CDN、换域名，四个动作都会改 URL。
动手前回答：多少条 feed、多少第三方缓存里存着旧 URL，改完靠什么兜底（永久 301？保留旧路径？）。

这期真正稀缺的地方在于，它把一个「看起来无关紧要的图片 URL」和「租户级的目录收录」连起来了。
代码审查普遍会问「这个 URL 会不会泄露签名」，很少有人问「这个 URL 变了会不会让 Amazon 停止收录我」。

<details markdown="1">
<summary>English</summary>

**One: URLs written into feeds, email or exports must not depend on application state.** A redirect URL with `signed_id` depends on your signing secret; a private-bucket URL expires. Neither qualifies. Only a stable path you own, or a permanent public-bucket URL, does.

**Two: pin the URL shape with a test.** Today `url_for` output is refactored freely as an internal detail; once it is in RSS it deserves an API-style test:

```ruby
# spec/models/episode_url_spec.rb
it "keeps the enclosure URL shape stable" do
  url = episode.artwork_url
  expect(url).to match(%r{\Ahttps://cdn\.example\.com/audio/[0-9a-f]{64}\.mp3\z})
  expect(url).not_to include("/rails/active_storage")
end
```

**Three: count who polls you before changing anything.** Upgrading the framework, changing image sizes, switching CDNs and changing domains all rewrite URLs. Before any of them, answer: how many feeds and third-party caches hold the old URL, and what is the fallback (permanent 301? keep the old path alive?).

What makes this episode rare is that it connects "an image URL nobody cares about" to "tenant-level directory ingestion". Code review asks "does this URL leak a signature"; very few ask "if this URL changes, will Amazon stop indexing me".

</details>

## 要做什么

| 场景 | 动作 |
| --- | --- |
| 音频/视频/大图从应用发出 | 先把字节挪出应用进程：对象存储 + CDN，应用只生成 URL |
| RSS / 邮件 / 导出里要放附件 URL | 公有桶永久 URL 或自建稳定路径；不要放 `signed_id` 的 redirect URL |
| `/rails/active_storage` 命中量高 | 判断是爬虫还是用户：302 只能缓存 `service_urls_expire_in`（默认 5 分钟） |
| 想用 CDN 缓存 Active Storage | 只有代理模式能给出可缓存头（`http_cache_forever`），但字节穿过应用；PB 级别走 |
| 升级 Rails 或改图片尺寸 | 先加 golden-URL 测试，再评估下游轮询方；variant URL 里嵌着 `signed_blob_id` 与 `variation_key` |
| 私有附件必须可撤销 | 保留 redirect 模式，接受每请求一次验签 + 一次查库 |
| 想验证私有桶直连的后果 | staging 把 `service_urls_expire_in` 调到 30 秒，看 feed 里的链接多久后 403 |

<details markdown="1">
<summary>English</summary>

| Case | Action |
| --- | --- |
| Audio/video/large images served from the app | Move bytes out of the app first: object storage + CDN, the app only generates URLs |
| Attachment URLs in RSS, email or exports | Permanent public-bucket URL or a stable path you own; never a `signed_id` redirect URL |
| `/rails/active_storage` hit rate looks high | Decide whether it is crawlers or users: the 302 is cacheable only for `service_urls_expire_in` (5 minutes by default) |
| Want a CDN to cache Active Storage | Only proxy mode emits cacheable headers (`http_cache_forever`), but bytes traverse the app; do not do it at petabyte scale |
| Upgrading Rails or changing image sizes | Add a golden-URL test first, then assess downstream pollers; variant URLs embed `signed_blob_id` and `variation_key` |
| Private attachments must be revocable | Keep redirect mode and accept one signature check plus one query per request |
| Want to see the cost of direct links on a private bucket | In staging set `service_urls_expire_in` to 30 seconds and watch how soon feed links 403 |

</details>

## 参考

- [Remote Ruby #152 — Scaling Buzzsprout（Tom Rossi）](https://www.remoteruby.com/2260490/episodes/14003768)（2023-12-08）
- [Active Storage Overview（Rails Guides）](https://guides.rubyonrails.org/active_storage_overview.html)：redirect / proxy 两种模式、`resolve_model_to_route`、把 CDN 放在 Active Storage 前面、控制器默认公开可访问
- 站内：[Remote Ruby 技术摘录](/posts/remote-ruby-technical-notes/)

<details markdown="1">
<summary>English</summary>

- [Remote Ruby #152 — Scaling Buzzsprout (Tom Rossi)](https://www.remoteruby.com/2260490/episodes/14003768) (2023-12-08)
- [Active Storage Overview (Rails Guides)](https://guides.rubyonrails.org/active_storage_overview.html): redirect vs proxy mode, `resolve_model_to_route`, putting a CDN in front of Active Storage, controllers publicly accessible by default
- On this site: [Remote Ruby technical notes](/posts/remote-ruby-technical-notes/)

</details>

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（Rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activestorage/app/controllers/active_storage/blobs/redirect_controller.rb` | L12-L15 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/app/controllers/active_storage/blobs/redirect_controller.rb#L12-L15) |
| `activestorage/lib/active_storage.rb` | L357 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/lib/active_storage.rb#L357) |
| `activestorage/lib/active_storage/service.rb` | L119-L131 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/lib/active_storage/service.rb#L119-L131) |
| `activestorage/app/models/active_storage/blob.rb` | L235-L238 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/app/models/active_storage/blob.rb#L235-L238) |
| `activestorage/app/models/active_storage/variation.rb` | L79-L81 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/app/models/active_storage/variation.rb#L79-L81) |

<!-- source-index:end -->
