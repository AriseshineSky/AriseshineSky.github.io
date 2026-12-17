---
title: "互联网基础设施 2026 现状报告：云、CDN、DNS 与证书层的集中度"
date: 2026-12-16 16:00:00 -0600
categories: [engineering, scaling]
tags: [internet, infrastructure, cloud, aws, cloudflare, cdn, dns, ca, market-share, availability, report]
description: >-
  “大部分互联网应用都部署在 AWS/Cloudflare 等少数几家”这句话要分层面回答：云计算收入高度集中在 AWS/Azure/GCP，
  边缘反代/CDN 高度集中在 Cloudflare，TLS 证书集中在 Let's Encrypt，但直接托管网站其实很分散，DNS 与接入网也各有格局。
  本文整理 2026 年可查的公开数据、主要供应商、集中度风险与查询口径，附可复现的数据源与用量说明。
---

> 数据截止：**2026-12-16 / 12-17**。本报告只使用公开网页、公开新闻稿与公开调查；不同来源的口径不同，
> 文中会明确标注 **收入份额 / 网站数量占比 / 请求流量占比 / 抓取样本占比**，不要混成同一个“市场份额”。
> 相关：[计算机网络 · CS144](/learning/networking/)、[Linux 的阻塞/非阻塞 IO 与调度](/posts/linux-blocking-nonblocking-io-cpu-scheduling/)、
> [Rails 后端进阶地图](/learning/rails-backend/)。

## 0. 结论摘要

**不能笼统说“大部分互联网应用都部署在少数云厂商”，但基础设施确实在几个关键层面高度集中：**

| 层面 | 2026 年看到的集中度 | 最关键的玩家 |
| --- | --- | --- |
| **云计算基础设施支出**（IaaS/PaaS/托管私有云收入） | AWS + Microsoft + Google = **61%**（Q3 2026：26% / 19% / 16%，Synergy） | AWS、Microsoft Azure、Google Cloud；Oracle、阿里云、neoclouds |
| **网站边缘反代 / CDN** | Cloudflare 覆盖 **31.3% 的全网站**，占已知反代网站的 **87.1%**（W3Techs，2026-12）；移动 HTML 的 CDN 请求里 Cloudflare **58%**（Web Almanac 2025，抓取样本） | Cloudflare、Akamai、Amazon CloudFront、Fastly、Google、Azure Front Door |
| **直接 Web 托管** | 最分散：Shopify **5.6%**、Hostinger **5.4%**、Amazon **4.4%**、Wix **4.1%**、Vercel **2.8%**（W3Techs）——没有一家超过 6% | Shopify、Hostinger、Amazon、Wix、Vercel、OVH、GoDaddy、Hetzner |
| **Web 服务器（边缘/源站混合）** | Cloudflare Server **36%**（已知 web server 的网站，边缘响应）；Nginx **29.3%**、Apache **19.8%**、LiteSpeed **12.8%** | Cloudflare、Nginx、Apache、LiteSpeed、Node.js、IIS |
| **TLS 证书签发** | Let's Encrypt 覆盖 **64.9% 的全网站** / **67.7% 已知 CA**（W3Techs） | Let's Encrypt/ISRG、Google Trust Services、DigiCert、Amazon、Sectigo |
| **DNS 托管（网站权威 DNS）** | Cloudflare **20.4% 的全网站**（W3Techs）；其余 GoDaddy、Route 53、Google、Azure、Akamai 等 | Cloudflare、GoDaddy、Amazon Route 53、Google Cloud DNS、Azure DNS、Akamai |
| **接入网/ISP** | 各国差异大，且仍在变化：29/234 个国家/地区 2026 年换了流量第一的网络；Starlink 已是 114 个国家和地区的五大 ISP 之一 | 本地 ISP、移动运营商、Starlink 等 |

**我的判断：**

1. **云计算的“赚钱份额”集中**，但微软与 Google 都在增长；AWS 从 2025 年 Q3 的 29% 降到 2026 年 Q3 的 26%，
   市场本身因 AI 暴涨（Q3 2026 同比 +55%，季度 $167.7B）。前三大之外，Oracle、CoreWeave、Crusoe、Nebius、
   Fluidstack、Together AI、Nscale、SpaceX/SI 等正在改变二线格局。
2. **Web 入口（CDN/反代/WAF）比云计算更集中**：Cloudflare 在“已知反代”中占 87.1%，且 2026 年继续增长；
   一套 Cloudflare 配置/控制面事故可以同时影响大量网站。但注意 W3Techs 统计的是**网站数量**，不是流量；
   Cloudflare 的流量份额需要结合 Cloudflare Radar/第三方流量样本看，不能简单等同于 87% 的流量。
3. **网站直接托管其实高度分散**：Shopify/Hostinger/Amazon/Wix/Vercel 各占个位数，长尾有 1400+ 家托管商；
   但这不等于“基础设施分散”——它们很多跑在少数 hyperscale/colo/ISP 之上，只是最终用户看不出来。
4. **证书与 DNS 是更隐蔽的集中点**：Let's Encrypt 一家覆盖约 2/3 网站；Cloudflare 同时是反代 + DNS + CDN + WAF，
   这些层叠加后对单一供应商的依赖远大于“只是用了某个云主机”。
5. **AI 正在重塑 2026 的基础设施需求**：Synergy 说 AI 相关云服务已占市场约 1/3，云市场增速 55%；
   Cloudflare Radar 2026 显示其网络上 60% 的 HTML 请求来自 bot，AI 训练抓取和 AI agent 流量快速上升；
   GPU/电力/数据中心成为新的瓶颈，集中度风险也从“云区域故障”扩展到电力、战争与供应链。
6. **可用性风险不是假想**：2025-10 AWS us-east-1、2025-11/12 Cloudflare、2026-09/10 Azure 多区域、
   2026 年 Cloudflare Radar 记录的 137 次互联网中断中有 102 次与电网/战争/政府命令有关；
   Cloudflare Radar 还记录到对 AWS UAE 数据中心的袭击导致该区域中断 31 天。
7. **对开发者的直接含义**：把“某家云/某家 CDN 挂了”当作可预期故障来设计——多 DNS/多证书、可切换 CDN、
   跨区域/跨供应商部署、备份与恢复演练、把控制面故障纳入 runbook；不要把“业务在云上”当成高可用的充分条件。

## 1. 先讲清楚：四个不同的“份额”

“大部分互联网应用在少数云上”这句话至少有四种完全不同的度量：

| 度量 | 典型数据源 | 回答的问题 | 不代表什么 |
| --- | --- | --- | --- |
| **云计算收入份额** | Synergy Research、公司财报 | 企业花在 IaaS/PaaS/托管私有云上的钱进了谁的口袋 | 不代表网站数量、请求流量、CPU 核数 |
| **网站数量占比** | W3Techs、HTTP Archive、Netcraft | 有多少网站在 DNS/HTTP 头/服务器响应上用了某技术 | 小网站数量多但流量小；一个域名可以有多个子域 |
| **请求流量份额** | Cloudflare Radar、Akamai、Fastly、Ookla/ThousandEyes | 经过某网络的字节/请求比例 | Cloudflare Radar 只覆盖 Cloudflare 网络，不是全网；客户结构有偏 |
| **抓取样本占比** | HTTP Archive / Web Almanac、CrUX | 对爬取到的热门网站/页面统计的技术使用 | 样本偏向流行站点；CDN 检测靠 DNS/响应头，会漏掉多 CDN/Anycast |

本报告尽量把每个数字和它的口径一起写；没有统一口径的“互联网份额”是伪精确。

## 2. 云计算：Q3 2026，AI 把市场推到 $168B/季

**Synergy Research Group（2026-10-29 新闻稿）**：

- Q3 2026 全球云基础设施服务（IaaS + PaaS + hosted private cloud）收入 **$167.7B / 季**，同比 **+55%**；
  过去 12 个月 **$558B**；公共 IaaS/PaaS 增长 **59%**；
- 季度市场份额：**AWS 26%、Microsoft 19%、Google 16%**（合计 61%，按未四舍五入份额相加略有差异）；
- 市场仅用 8 个季度就翻倍；AI 相关云服务已约占市场的 **1/3**；
- 美国是最大市场且增速最高，占全球 **44%**；
- 二线高增长：**Oracle** 与 **neoclouds**（CoreWeave、Crusoe、Nebius、Fluidstack、Together AI、Nscale）；
  Anthropic/OpenAI 的平台业务、**SpaceX/SI** 已进入 top 10；传统二线（阿里、Salesforce、IBM）份额被侵蚀。

对比：2025 Q3 Synergy 给的是 **AWS 29%、Microsoft 20%、Google 13%**（当时季度 $106.9B）。
一年里 AWS 份额下降、Microsoft/Google 上升，市场总量暴涨——**不是“AWS 或其他两家不再重要”，而是 AI 增量把蛋糕做大、
同时二线/neocloud 拿到了更多增量**。

### 2.1 云基础设施的层次与主要供应商

| 层 | 玩家 | 备注 |
| --- | --- | --- |
| **Hyperscale IaaS/PaaS** | AWS、Microsoft Azure、Google Cloud | 全球三强，Q3 2026 合计 61% 收入份额 |
| **二线 + 区域云** | Oracle Cloud、Alibaba Cloud、Tencent Cloud、IBM Cloud、OVHcloud、Hetzner、Naver Cloud、NTT、Fujitsu 等 | 区域/主权/价格带不同；中国市场以阿里/腾讯/华为等为主 |
| **Neocloud / GPU cloud** | CoreWeave、Crusoe、Nebius、Fluidstack、Together AI、Nscale、Lambda 等 | AI 训练/推理需求推动，增长快、集中度仍在变化 |
| **AI 平台/模型侧云** | Anthropic、OpenAI、SpaceX/SI 等平台业务 | Synergy 已把它们计入云基础设施服务收入 |
| **数据中心与 colo** | Equinix、Digital Realty、各区域数据中心运营商；hyperscaler 自建 | 电力、土地、冷却、网络接入是瓶颈 |

**判断：** 云计算是“收入集中 + 增量多元”。如果按“应用运行在哪里”问，绝大多数中大型应用会在 AWS/Azure/GCP
或其中一家之上；但如果按“独立应用/网站”问，长尾大量在 Shopify/Wix/Hostinger/OVH/Hetzner/自建机房/区域云上。
2026 年 AI 让 neocloud/GPU 层成为不可忽略的第四股力量。

## 3. Web 入口：Cloudflare 比云厂商更集中

### 3.1 W3Techs（2026-12，按网站数量）

| 技术类别 | 数据 |
| --- | --- |
| **反代/边缘/CDN** | Cloudflare **31.3%** 全网站；在明确使用反代的网站中占 **87.1%**；64.1% 网站未使用 W3Techs 监测的任何反代；Amazon CloudFront 1.8% / 5.1%；Fastly 1.0% / 2.7%；Akamai 0.6% / 1.7%；DDoS-Guard 0.8% / 2.1% |
| **DNS 服务商** | Cloudflare **20.4%** 全网站；其后为 GoDaddy、Route 53、Google、Azure、Akamai 等 |
| **Web 服务器（已知）** | Cloudflare Server **36.0%**、Nginx **29.3%**、Apache **19.8%**、LiteSpeed **12.8%**、Node.js **8.1%**、IIS **2.7%**、Caddy **1.3%**、Google **1.1%**、Envoy **0.6%** |
| **TLS CA** | Let's Encrypt **64.9%** 全网站 / **67.7%** 已知 CA；其后为 Google Trust Services、DigiCert、Amazon、Sectigo 等 |
| **直接 Web 托管** | Shopify **5.6%**、Hostinger **5.4%**、Amazon **4.4%**、Wix **4.1%**、Vercel **2.8%**、United Internet 2.5%、Squarespace 2.4%、OVH 2.3%、GoDaddy 2.3%、Newfold 2.2%、Hetzner 2.1%、Google 1.9%、DigitalOcean 1.4%、Microsoft 0.8%、Alibaba 0.5%、Oracle 0.2% |

> 读法警告：
> - W3Techs 的 “31.3%” 是**网站数量**，且网站样本 >20M，偏向可访问的独立站点；不是请求流量份额；
> - “Cloudflare Server 36%” 是 CDN/边缘响应服务器，不等于源站用 Cloudflare 托管；
> - “已知反代网站中 87.1%” 的分母排除了 64.1% 没被检测到反代的网站；
> - 直接托管很分散，但托管商的底层可能仍集中在少数云/数据中心。

### 3.2 HTTP Archive / Web Almanac 2025（按抓取到的移动 HTML/资源）

Web Almanac 2025 CDN 章节（HTTP Archive 移动数据集）：

- **CDN 使用率随站点热度下降**：top 1,000 站点 **71%**、top 10,000 **70%**、top 100k **62%**、top 1M **49%**、top 10M **35%**；
- 资源类型：第三方资源 **71%** 走 CDN、子域资源 **52%**、HTML 文档 **35%**（2024 年 HTML 为 33%，略升）；
- **在走过 CDN 的移动 HTML 请求中**：Cloudflare **58%**、Google **21%**、Amazon CloudFront **7%**、Fastly **5%**、Akamai **2%**、Vercel **2%**；
- 子域请求：Cloudflare **46%**、CloudFront **28%**、Google **5%**、Akamai **4%**；
- 第三方请求：Google **53%**、Cloudflare **17%**、CloudFront **11%**、Fastly **5%**、Akamai/Facebook **4%**；
- 报告自己声明：这是**爬取样本**的 CDN 使用模式，不是全互联网真实市场份额；CDN 检测依赖 DNS/响应头，可能漏掉多 CDN/Anycast 隐藏的情况。

这说明：**在“热门站点 / 需要 CDN 的 HTML 请求”这个子集里，Cloudflare 的支配力比“31% 网站”更强**。
但 Google/Facebook 这种自有生态 CDN 在第三方资源中占很大比例，不能只看 HTML 文档。

### 3.3 CDN/边缘层的主要供应商

| 供应商 | 定位/证据 |
| --- | --- |
| **Cloudflare** | 反代 + CDN + WAF + DNS + 边缘计算；W3Techs 31.3% 全网站、87.1% 已知反代；Web Almanac HTML 请求 58%；Radar 2026 显示其网络 bot/AI 流量增长 |
| **Akamai** | 传统 CDN/安全/边缘；大型企业与媒体/流媒体；W3Techs 反代 0.6%/1.7% 但 Web Almanac 子域/热门资源仍有一席；收入体量大 |
| **Amazon CloudFront** | AWS 生态绑定；W3Techs 1.8%/5.1%；Web Almanac HTML 7%、子域 28% |
| **Fastly** | 开发者友好、可编程边缘；W3Techs 1.0%/2.7%；Web Almanac HTML 5% |
| **Google Cloud CDN / Google 自有边缘** | Web Almanac HTML 21%、第三方 53%；兼有 GCP CDN 与 Google 自有服务 |
| **Microsoft Azure Front Door / CDN** | 企业/Azure 生态；W3Techs 未进前几 |
| **区域/专门玩家** | Alibaba Cloud CDN、Tencent Cloud CDN、Imperva、Sucuri、DDoS-Guard、Bunny CDN、Vercel/Netlify 边缘、CloudFront 等 |
| **运营商/ISP CDN** | 大型 ISP/电信、区域性 CDN；在本地流量中常见但难被全球调查统一统计 |

**判断：** Web 入口层是**单点集中度最高**的一层：Cloudflare 同时占据反代、DNS、WAF、CDN，
且大量热门站点（W3Techs 列出的示例包括 microsoft.com、linkedin.com、x.com、spotify.com、chatgpt.com 等）
使用它。Akamai/CloudFront/Fastly/Google 加起来在“全网站数量”上远小于 Cloudflare，
但在高流量媒体、云原生和企业客户中仍有强势位置。

## 4. DNS、证书、服务器软件与接入网

### 4.1 DNS

- W3Techs（2026-12）：Cloudflare 作为 **DNS server provider** 覆盖 **20.4% 的网站**；
- DNS 的“集中度”要分**权威 DNS**（网站域名托管）与**递归解析器**（1.1.1.1、8.8.8.8、ISP resolver）：
  - 权威 DNS：Cloudflare、GoDaddy、Amazon Route 53、Google Cloud DNS、Azure DNS、Akamai、Namecheap 等；
  - 递归解析：Cloudflare 1.1.1.1、Google 8.8.8.8、ISP 本地 resolver、Cisco/OpenDNS、Quad9 等；
  - 根/TLD：ICANN/IANA 协调根区，Verisign 运营 .com/.net，各国 ccTLD 注册局；
- Cloudflare Radar 2026 使用 1.1.1.1 DNS 查询做事件/趋势分析，但这只代表其 resolver 的视角，不是全网 DNS 份额。

**含义：** 把 DNS 托管与 CDN/反代放在同一家（如 Cloudflare）会放大“单一控制面”风险；
生产上至少考虑**双 DNS 提供商/多 NS**、DNSSEC 与 TTL 策略、证书自动续期与备份。

### 4.2 TLS 证书与 CA

- W3Techs（2026-12）：**Let's Encrypt 64.9% 全网站 / 67.7% 已知 CA**；
- 其余主要 CA：Google Trust Services、DigiCert、Amazon、Sectigo、GlobalSign、ZeroSSL 等；
- Let's Encrypt 免费、自动化（ACME）把 HTTPS 普及率推高，也形成了新的集中依赖：
  - 如果 ACME 客户端/验证链/CA 出现配置问题，波及面是“数百万网站”级别；
  - 生产建议：多 CA 备用、监控证书到期、避免把证书续期绑死在单一路径、考虑 DNS-01/HTTP-01 双方案。

### 4.3 服务器软件

- W3Techs 已知 web server：Cloudflare Server 36.0%、Nginx 29.3%、Apache 19.8%、LiteSpeed 12.8%、Node.js 8.1%、IIS 2.7%、Caddy 1.3%、Google 1.1%、Envoy 0.6%；
- 这是**站点响应头视角**：CDN 边缘会掩盖源站软件（所以 Cloudflare Server 排第一不代表源站不用 Nginx）；
- 对应用开发者的含义：Nginx/Apache 仍是源站主流，Envoy 在服务网格/边缘网关中；Cloudflare 边缘已占“可见服务器”第一位。

### 4.4 接入网与互联网可达性

Cloudflare Radar 2026 的一些数据（仅代表其网络视角）：

- 约 **12% 的国家/地区**（29/234）在 2026 年出现了新的“流量第一”网络；变化集中在太平洋/加勒比/南大西洋岛屿、法国海外领地、撒哈拉以南非洲等；
- **Starlink** 是 **114 个国家和地区的五大 ISP 之一**（年初为 84 个），在 14 个国家和地区排第一；在慢网络国家替代有线，在快网络国家不占优；
- 2026 年 **137 次互联网中断中 102 次**源于电力故障、地缘冲突、政府命令，而不是网络设备本身；其中电力/电厂故障涉及 23 个国家的 30 次中断（24 次全国性）；对 AWS UAE 数据中心的袭击导致该区域中断 **31 天**；
- **73% 的 Cloudflare HTTPS 连接**使用后量子密钥协商（X25519MLKEM768，年初约 60%）；
- 其网络上 **60% 的 HTML 请求来自 bot**；人类全类型请求 +27%，自动请求 +94%；搜索爬虫约 19%、AI 训练爬虫约 18% 的已验证 bot 流量；Claude 在 Q4 平均占 AI agent 请求约 50%。

这些数据提醒：**互联网基础设施不只是“云厂商份额”，还包括电力、卫星、海缆、ISP、路由安全（ROA/ASPA）和证书/加密协议**；
AI 时代 bot/AI agent 流量正在成为带宽、抓取与安全的主要负载之一。

## 5. 集中度风险：几个真实案例（2025–2026）

| 事件 | 影响 | 原因/启示 |
| --- | --- | --- |
| **2025-10-20 AWS us-east-1 故障** | 大量依赖该区域的网站/服务报错、延迟升高，跨行业级联影响 | 区域级控制面/依赖服务故障；集中使用同一区域会同步失败 |
| **2025-11-18 Cloudflare 故障** | 大量网站 5xx/延迟升高 | 边缘/配置/机器人管理子系统问题；Cloudflare 作为 Web 入口的集中风险 |
| **2025-12-05 Cloudflare 故障** | 受影响站点返回 500 | 控制面/配置类故障的再次案例 |
| **2026-09-29 ~ 10-01 Azure 多区域故障** | 18 个区域的网关/管理服务受影响（Azure status history 可查） | 多云不是自动高可用；跨区域依赖控制面仍会一起失败 |
| **2026 年电网/战争/政府命令导致 102/137 次中断** | 全国性或区域性断网；AWS UAE 数据中心因袭击中断 31 天 | 基础设施风险已超出“软件 bug”：电力、地缘政治、物理安全 |
| **AI/GPU 需求推高云市场 +55%** | 云区域、电力、冷却、供应链压力；neocloud 崛起 | 容量规划从“买服务器”转向“拿电力/GPU/数据中心” |

**结论：** 集中度带来的不是“平均延迟变差”，而是**相关性故障（correlated failure）**：
一个配置变更、一个控制面 bug、一次 BGP/证书/区域故障，可能同时影响大量看似无关的应用。
对关键业务，多区域/多供应商/多 DNS/多 CA/降级方案不再是“大公司才做的事”。

## 6. 公开数据查询：有哪些、怎么查、口径是什么

### 6.1 直接可逛/可查的公开数据

| 数据源 | 覆盖什么 | 链接/查询方式 | 口径/坑 |
| --- | --- | --- | --- |
| **Cloudflare Radar** | 全球流量趋势、DNS、攻击、Bot/AI、互联网中断、国家/ASN 排名、年度回顾 | [radar.cloudflare.com](https://radar.cloudflare.com/) · [2026 Year in Review](https://radar.cloudflare.com/year-in-review/2026) · [API docs](https://developers.cloudflare.com/radar/) | 仅 Cloudflare 网络视角；API 需 token；客户结构有偏，不能当全网市场分额 |
| **W3Techs** | 网站使用的技术：反代、Web 服务器、托管、DNS、CA、CMS、CDN 等 | [w3techs.com/technologies](https://w3techs.com/technologies)（每日更新） | 样本 >20M 网站；区分“全网站 %”与“已知 X 的网站 %”；不按流量加权；CDN 检测可能漏多 CDN/Anycast |
| **HTTP Archive / Web Almanac** | 抓取的热门站点页面/请求/资源、CDN、协议（HTTP/2/3）、性能 | [almanac.httparchive.org/en/2025/cdn](https://almanac.httparchive.org/en/2025/cdn) · [BigQuery 指南](https://har.fyi/guides/getting-started/) · [httparchive.org](https://httparchive.org/) | 样本是爬取的网站（偏流行站点），不是全互联网；CDN 识别靠 DNS/响应头；BigQuery 公共数据集可写 SQL 复算 |
| **Netcraft Web Server Survey** | 每月响应的站点数、域名数、web-facing computers、服务器软件/托管商 | [netcraft.com/resources/web-server-survey](https://www.netcraft.com/resources/web-server-survey) | 站点/域名计数 ≠ 流量；响应站点并不代表活跃业务 |
| **Synergy Research Group** | 季度云基础设施服务收入/份额（IaaS/PaaS/托管私有云） | [srgresearch.com/research/cloud-infrastructure-services](https://www.srgresearch.com/research/cloud-infrastructure-services)（新闻稿公开，详细数据付费） | 收入份额，不是网站/流量；口径包含 IaaS+PaaS+hosted private cloud；只覆盖“企业云基础设施服务” |
| **公司财报/SEC filings** | AWS（Amazon 分部）、Azure/Microsoft Cloud、Google Cloud 收入与增速 | Amazon/Microsoft/Alphabet IR 与 10-Q/10-K | 财报分部口径与 Synergy 不同；可验证收入规模，但拿不到网站份额 |
| **Canalys / IDC / Gartner / Statista** | 云基础设施支出、PC/数据中心/IT 支出预测 | 各机构公开摘要/新闻稿 | 多为二手汇总，注意发布日期与口径 |
| **Cloudflare / Akamai / Google / Microsoft 事故与透明度报告** |  outages、攻击、路由/证书/后量子、性能 | Cloudflare Blog/Radar、Akamai SOTI、Azure/AWS status history、Google Transparency Report | 供应商自述有立场；用于事实时间线，不用于比较性份额 |
| **Ookla / ThousandEyes / Cisco ThousandEyes / Netscout** | 网络性能、应用可用性、云依赖故障分析 | 公开博客/报告（如 Ookla AWS outage 分析） | 采样/客户视角不同；适合看级联影响 |
| **Tranco / CrUX / Similarweb** | 网站流行度排名、真实用户体验数据 | Tranco list、Chrome UX Report、Similarweb 公开榜单 | 排名/样本偏差；W3Techs 也以 Tranco top sites 扩充样本 |
| **CT 日志 / CA 统计 / crt.sh** | 证书签发、CA 分布、证书透明度 | [crt.sh](https://crt.sh/)、Google/Cloudflare CT、Let's Encrypt stats | 按证书/域名计，不等同于活跃站点或流量；多证书/多域名会重复 |
| **PeeringDB / TeleGeography / APNIC / RIPE / BGPStream** | IXP、海缆、ASN、路由、BGP 事件 | PeeringDB、Telegeography 海缆地图、RIPEstat、BGPStream/Cloudflare Radar routing | 侧重网络互联/路由层；不直接告诉你云市场份额 |

### 6.2 查数据的实操建议

1. **先明确口径**：你要的是“网站数量、请求流量、收入、还是抓取样本？”——上面四个数字不能互相替代。
2. **用两个以上来源交叉验证**：例如 Cloudflare 的 W3Techs 网站份额（31.3%）与 Web Almanac 的移动 HTML CDN 请求（58%）不同，是口径差异不是矛盾。
3. **看日期与样本**：W3Techs 每日更新、Synergy 季度、Netcraft 月度、HTTP Archive 年度/月抓取；写报告时固定引用日期。
4. **自己写查询**：
   - HTTP Archive BigQuery：在 [BigQuery 指南](https://har.fyi/guides/getting-started/) 开通后查 `httparchive.crawl.pages` / `requests`（或历史 `httparchive.runs` 表）；
     按 `date`、`client`、`url`、响应头/DNS 数据聚合，注意表结构会随年份变化；
   - Cloudflare Radar API：在 [Make your first Radar API request](https://developers.cloudflare.com/radar/get-started/first-request/) 创建 token 后按地区/ASN/域名查流量与 DNS；
   - W3Techs：直接看 overview/details 页面，页面会区分 `absolute usage percentage` 与 `market share`；
   - Synergy：每季度新闻稿抓关键份额/收入，长期趋势看官方图表/新闻稿。
5. **不要把供应商自报当全网**：Cloudflare Radar/Akamai/Fastly 的数据都来自自己的网络；它们的增长速度也可能受客户结构影响。

## 7. 主要基础设施供应商地图

| 层 | 大型玩家 | 集中度判断 |
| --- | --- | --- |
| **云 IaaS/PaaS** | AWS、Microsoft Azure、Google Cloud、Oracle、Alibaba Cloud、Tencent Cloud、IBM、OVHcloud、Hetzner、Naver、NTT 等；neoclouds：CoreWeave、Crusoe、Nebius、Fluidstack、Together AI、Nscale、Lambda 等 | 三强 61%（Q3 2026 收入）；AI/GPU 层正在增加新玩家 |
| **CDN / 边缘 / WAF** | Cloudflare、Akamai、Amazon CloudFront、Fastly、Google Cloud CDN/Google 自有边缘、Azure Front Door、Alibaba/Tencent CDN、Imperva、Sucuri、Bunny、DDoS-Guard、Vercel/Netlify 等 | Cloudflare 在已知反代中 87.1%、全网站 31.3%；热门 HTML 请求 58% |
| **Web 托管 / SaaS** | Shopify、Hostinger、Amazon、Wix、Vercel、Squarespace、OVH、GoDaddy、Hetzner、Google、DigitalOcean、Microsoft、Alibaba、Tencent 等 | 高度分散，最大 Shopify 5.6% |
| **DNS** | Cloudflare、GoDaddy、Amazon Route 53、Google Cloud DNS、Azure DNS、Akamai、Namecheap、Cisco/OpenDNS、Quad9、ISP resolver | Cloudflare 权威 DNS 20.4% 网站；递归解析另算 |
| **TLS / CA** | Let's Encrypt（ISRG）、Google Trust Services、DigiCert、Amazon、Sectigo、GlobalSign、ZeroSSL 等 | Let's Encrypt 64.9% 网站；自动化免费证书主导 |
| **Web 服务器/代理软件** | Cloudflare Server、Nginx、Apache、LiteSpeed、Node.js、IIS、Caddy、Google、Envoy 等 | 边缘层 Cloudflare 36% 可见站点；源站 Nginx/Apache 仍主流 |
| **数据中心/硬件/网络/电力** | Equinix、Digital Realty、 hyperscaler 自建；NVIDIA/AMD/Broadcom/TSMC、Arista/Cisco、海缆运营商、电力公司、Starlink | 物理层集中且受电力/供应链/地缘影响；Starlink 在 114 个国家/地区为前五 ISP |

## 8. 对后端/架构师的建议

1. **区分“云收入集中”与“你的依赖集中”**：你的系统可能用 AWS RDS + Cloudflare + Let's Encrypt + Shopify 支付，
   这是四个不同的单点；给每个外部依赖画故障域。
2. **DNS/CA/CDN 做冗余**：至少双 DNS 提供商、备用 CA/ACME 路径、可切换 CDN/边缘；证书到期和配置错误纳入告警。
3. **数据与状态可迁移**：对象存储/数据库/队列避免深度绑定单一厂商专有能力；明确备份、恢复、迁出成本（egress/迁移时间）。
4. **按故障域设计**：多可用区是基线，关键业务评估多区域；理解“控制面故障”与“数据面故障”不同；
   区域故障时 DNS 切换、缓存降级、只读模式、静态降级页是否可行。
5. **容量规划看 AI/电力/Bot**：Radar 2026 显示 bot/AI 已占大量请求；带宽、抓取、限流、成本需要单独预算；
   云容量受电力/GPU 约束，提前锁定长期容量。
6. **用公开数据建立基线**：每季度查 Synergy + W3Techs + Web Almanac + 自己的 APM/依赖清单，
   记录“我们依赖了谁、如果它挂了影响什么”，而不是只看单次 Uptime 宣传。
7. **关注监管与合规**：云集中度正在成为监管议题（数据可迁移、切换成本、市场支配地位）；
   对欧洲/政府/金融客户，主权云/区域云/数据驻留要求会改变供应商选择。

## 9. 2026 数据快照（便于引用）

| 指标 | 数值 | 来源/日期 |
| --- | --- | --- |
| 全球云基础设施季度收入 | **$167.7B**，同比 **+55%** | Synergy，2026-10-29（Q3 2026） |
| 云基础设施份额 | **AWS 26% / Microsoft 19% / Google 16%** | Synergy，Q3 2026 |
| AI 相关云服务占比 | 约 **1/3** 市场 | Synergy，Q3 2026 |
| 美国占全球云市场 | **44%** | Synergy，Q3 2026 |
| Cloudflare 反代覆盖 | **31.3% 全网站 / 87.1% 已知反代** | W3Techs，2026-12 |
| Cloudflare DNS 托管 | **20.4% 全网站** | W3Techs，2026-12 |
| Cloudflare Server（已知 web server） | **36.0%** | W3Techs，2026-12 |
| Let's Encrypt CA | **64.9% 全网站 / 67.7% 已知 CA** | W3Techs，2026-12 |
| 最大直接 Web 托管商 | Shopify **5.6%**、Hostinger 5.4%、Amazon 4.4% | W3Techs，2026-12 |
| 移动 HTML 请求走 CDN 的份额 | 35%（top 1000 站点 71%） | Web Almanac 2025 / HTTP Archive |
| CDN 内 HTML 请求份额 | Cloudflare **58%**、Google 21%、CloudFront 7%、Fastly 5% | Web Almanac 2025（移动抓取样本） |
| Netcraft 响应站点 | 约 **14.9 亿 sites / 3.04 亿 domains / 1,465 万 web-facing computers**（2026-06） | Netcraft Web Server Survey |
| Cloudflare 网络 HTML bot 请求 | **60%** | Cloudflare Radar 2026 Year in Review |
| Starlink ISP 覆盖 | 114 个国家/地区前五、14 个第一 | Cloudflare Radar 2026 |
| 2026 互联网中断主因 | **102 / 137** 与电力、战争、政府命令有关 | Cloudflare Radar 2026 |

## 10. 参考链接

- Synergy：[Q3 2026 云市场 $168B / +55%](https://www.srgresearch.com/articles/cloud-market-growth-rate-surges-to-well-over-50-per-year-q3-revenues-reach-168-billion)（2026-10-29）
- W3Techs：[Web Hosting](https://w3techs.com/technologies/overview/web_hosting)、[Reverse Proxy](https://w3techs.com/technologies/overview/proxy)、[Web Servers](https://w3techs.com/technologies/overview/web_server)、[Cloudflare DNS](https://w3techs.com/technologies/details/dn-cloudflare)、[Let's Encrypt](https://w3techs.com/technologies/details/sc-letsencrypt)（2026-12）
- HTTP Archive / Web Almanac：[CDN 2025](https://almanac.httparchive.org/en/2025/cdn)、[BigQuery getting started](https://har.fyi/guides/getting-started/)
- Netcraft：[Web Server Survey](https://www.netcraft.com/resources/web-server-survey)
- Cloudflare：[2026 Radar Year in Review](https://blog.cloudflare.com/radar-2026-year-in-review/)（2026-12）、[2025-11-18 outage](https://blog.cloudflare.com/18-november-2025-outage/)、[2025-12-05 outage](https://blog.cloudflare.com/5-december-2025-outage/)
- Cloudflare Radar：[Dashboard](https://radar.cloudflare.com/)、[2026 Year in Review](https://radar.cloudflare.com/year-in-review/2026)、[API docs](https://developers.cloudflare.com/radar/)
- Azure status history：[azure.status.microsoft](https://azure.status.microsoft/en-us/status/history/)
- AWS outage analysis：[ThousandEyes 2025-10-20](https://www.thousandeyes.com/blog/aws-outage-analysis-october-20-2025)、[Ookla cascading impacts](https://www.ookla.com/articles/aws-outage-q4-2025)
- 站内：[Linux IO/CPU 调度](/posts/linux-blocking-nonblocking-io-cpu-scheduling/)、[计算机网络 CS144](/learning/networking/)、[Rails 后端进阶地图](/learning/rails-backend/)
