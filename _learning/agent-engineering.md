---
title: Agent 工程精读
icon: fas fa-robot
blurb: 以 Lauren Tan（@poteto）的公开演讲与访谈为主线，读 agent 工程里真正能迁移的部分：验证优先于提示词、把规范写成确定性检查、agent 运行时的身份与调度，以及她做 React Compiler 时留下的同一条思路。
order: 35
group: tools
---

这个专栏只读一个人的公开材料：**Lauren Tan（X 上是 @poteto）**。她的路径很窄但对本博客很对症——Ember 时代写博客被社区捞出来讲第一场 talk（YC 场 `58:01`–`58:49`），Meta 期间做 React Compiler，之后做 Grok Bot（spaceXAI）的工程。

选她的理由不是"AI 氛围"，而是她讲的**全是机制和账本**：哪个约束写在代码里、哪个写在提示词里、验证一次烧多少 token、自动合并的前提是什么。这些都是 Rails 后端 + 运行时爱好者能直接搬走的东西；"AI 会改变一切"那种话一句都不用记。

## 怎么读这个专栏

三条线，按"离你的日常由近到远"排：

1. **验证与质量**（[把 slop 变成金子](/posts/lauren-tan-slop-into-gold/)）——四层 agent 环境、把每个补丁变成确定性检查、验证工件取代读 diff。落地物是 RuboCop cop、属性测试、TLA+ 建模。
2. **运行时架构**（[Grok Bot 的运行时](/posts/grok-bot-runtime/)）——一个 bot = 身份 + 自己的 Linux 机器 + skill 文件 + cron/webhook，权限从用户继承。落地物是 Solid Queue recurring、按 agent 隔离的容器与审计。**想直接上手就跳到那篇的第零节**：装客户端 → 登录 → 第一个 bot → 交任务 → 存 skill → 变 routine，每步有验收标准，依据官方文档核对。
3. **编译器视角**（[React Compiler 的《Forget About Memo》](/posts/react-compiler-forget-about-memo/)）——依赖分析、按属性粒度的记忆化、违反规则时安全放弃。"规则必须是可执行的"这条结论在这里第一次出现，后来被她带到 agent 工程里。

## 素材表

只登记**原始素材**（她本人出场、官方账号上传）。二手解说一律不看：这类内容把机制换成情绪，看完记不住任何一个数字。时长与日期抓自 YouTube 元数据，结论一列是取舍判断，不是内容摘要。

| 素材 | 形式 · 日期 · 时长 | 我的结论 | 状态 |
| --- | --- | --- | --- |
| [All Code Is Slop (Except Mine)](https://www.youtube.com/watch?v=O_zcc6Xl12g) | AI Engineer · 2026-11-14 · 17:31 | 最该看的一场：四层环境的取舍顺序 + Dune 的四条禁令 | 已精读（第 1 篇） |
| [SpaceX AI engineer Lauren Tan part 2](https://www.youtube.com/watch?v=vFYVF7IC8Zw) | Ai insider · 2026-09-11 · 55:04 | verification skill、feature map、pstack、evals、本地→云外循环、Dune 硬约束；逐条按原视频字幕标时间戳 | 已精读（第 7 篇） |
| [why your AI code is slop (and how to fix it)](https://www.youtube.com/watch?v=hlmqHG-KDtw) | 她本人重传 · 2026-11-17 · 17:31 | 同一场，字幕更干净；核对术语时用这条 | 备查 |
| [The Rise Of AI Coworkers](https://www.youtube.com/watch?v=y1-9yeYLJUo) | Y Combinator · 2026-11-14 · 1:00:06 | 运行时与成本那一侧最全：cycles、独立 VM、权限继承、token 账 | 已精读（第 2 篇） |
| [Forget About Memo](https://www.youtube.com/watch?v=lvhPq5chokM) | React Conf · 2024-07-25 · 33:21 | 编译器视角；`$` 缓存数组、依赖粒度、bail-out、eslint 插件 | 已精读（第 3 篇） |
| [Grok Bot Q&A with Lauren Tan](https://www.youtube.com/watch?v=doLKqG8TefU) | Matt Palmer · 2026-11-20 · 1:26:32 | 产品问答为主，机制密度低于前面几场 | 只登记 |
| [Why AI Agents Are Turning Into Bots](https://www.youtube.com/watch?v=wyM8cSv85hk) | Latent Space · 2026-12-04 · 1:02:38 | 讨论有意思，但自动字幕是机器翻译，术语与数字不可直接引用 | 只登记 |
| [We Built Grok Bot. Here Are Our 14 Best Bots](https://www.youtube.com/watch?v=xZ5TEaleUdg) | Peter Yang · 2026-09-27 · 45:04 | 具体 bot 配置清单，适合找灵感不适合找机制 | 只登记 |
| [Lauren Tan workshop (xAI Grokbot)](https://www.youtube.com/watch?v=ONeM6YDmvqA) | AI Agents for Business · 2026-09-11 · 59:41 | 实操工作坊，与上面几场内容重叠 | 只登记 |
| [SpaceX Engineer, Lauren Tan (Masterclass)](https://www.youtube.com/watch?v=kGXnNfmvhv4) | Get into AI · 2026-10-22 · 3:43:40 | 3 小时合集，非一手演讲 | 不看 |

<details markdown="1">
<summary>English · Material register</summary>

This column reads one person's public material: **Lauren Tan (@poteto)** — Ember-era blogger pulled into her first conference talk by the community (YC talk `58:01`–`58:49`), React Compiler at Meta, then engineering on Grok Bot.

She is worth reading because she talks in mechanisms and ledgers: which constraint belongs in code versus prose, what a verification pass costs in tokens, what has to be true before auto-merge. That's directly portable for a Rails/backend reader, with none of the "AI changes everything" fog.

Three lines: **verification and quality** (four-tier environment, turning every fix into a deterministic check, artifacts replacing diff review → RuboCop cops, property tests, TLA+ models); **runtime architecture** (a bot as identity + own Linux machine + skill files + cron/webhook, permissions inherited from a user → Solid Queue recurring tasks, per-agent containers, audit); **compiler perspective** (`$` cache array, per-property granularity, safe bail-out, the eslint plugin — where "rules must be executable" first appeared).

Only primary sources are registered; commentary channels are skipped because they trade mechanism for mood.

</details>

## 待整理（素材表之外）

素材表登记的是她本人的录像；下面这些是顺着机制往外找的材料——她自己的长文与 prompt、
同一场会议的邻居 talk、以及 agent 产品与安全边界这两侧。还没写成文章的都在这里排队。

{% assign ae = site.data["agent-engineering"] %}
{% assign todo = ae.sources | where: "status", "todo" %}
{% for s in todo limit: 8 %}
- {% if s.url != nil and s.url != "" %}[{{ s.title }}]({{ s.url }}){% else %}{{ s.title }}{% endif %} · {{ s.speaker }}，{{ s.published }} —— {{ s.note }}
{% endfor %}

共 {{ todo.size }} 条未成文，全部登记在 `_data/agent-engineering.yml`；写一篇就改
`status: done` + `post:`，本页的「分章」与这一节都会自动更新。

## 素材是怎么找的

YouTube 没有公开的"某人全部 talk"列表，所以是搜出来的，过程记在这里方便下次复现：

```bash
# 先用搜索找候选，再用官方频道的元数据核对日期与时长
yt-dlp "ytsearch20:Lauren Tan" --flat-playlist --print "%(title)s | %(channel)s | %(id)s"

# 字幕（纯网页/innertube 会 429，带 cookies + node 才稳）
yt-dlp --cookies-from-browser chrome --js-runtimes node --remote-components ejs:github \
       --skip-download --write-auto-subs --sub-langs "en.*" --sub-format vtt/srv3 \
       -o "subs/%(id)s.%(ext)s" "https://www.youtube.com/watch?v=<id>"
```

搜"Laura Tan"会得到一堆同名普通人（温哥华的一位前端开发者、若干社交账号），**她是 Lauren Tan**；确认身份靠三条交叉证据：Grok Bot 团队、React Compiler、"pstack" 作者。这件事本身值得记一笔：名字错一个字，搜到的就是一个不存在的讲者。

## 分章

{% assign posts_col = site.categories["agent-engineering"] %}
{% if posts_col %}
{% assign featured = posts_col | sort: "date" %}
{% for p in featured %}
- **{{ p.date | date: "%Y-%m-%d" }}** · [{{ p.title }}]({{ p.url | relative_url }})
{% endfor %}
{% else %}
- 暂无文章。
{% endif %}

## 与其它专栏的分工

- [Rails World 精读](/learning/rails-talks/)——Rails 官方频道的 talk，视角是"框架怎么长"。
- [Ruby Central 精读](/learning/rubycentral/)——RubyGems/Bundler 与 RubyConf 的技术演讲。
- [CRuby 源码笔记](/learning/cruby/)——运行时那一侧；本专栏第 3 篇用的正是这里的 ISeq / 内联缓存 / YJIT 对照。
- **Agent 工程精读**（本页）——不看某个框架，看"agent 跑在什么上、怎么被验证"。