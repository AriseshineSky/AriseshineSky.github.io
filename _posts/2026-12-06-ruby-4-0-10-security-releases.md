---
title: "Ruby 4.0.10 / 3.4.13 / 3.3.14：7 个漏洞里有两个是大小写转换提权到 RCE"
date: 2026-12-06 20:40:00 +0800
categories: [rubycentral, ruby-core]
tags: [rubycentral, ruby-core, security, cve, upgrade]
description: >-
  2026-11-18 Ruby core 一天发了 4.0.10、3.4.13、3.3.14，修掉 7 个漏洞；受影响的是
  4.0.0–4.0.9、3.4.0–3.4.12、3.3.13 及更早（含已 EOL 的 3.2）。最扎人的两类是正则引擎
  的 4 个和字符串大小写转换的 2 个内存安全问题；公告没有 workaround，升级就是修复。
---

> 本栏目第 1 篇 · 素材：[Ruby Security Releases: Upgrade to 4.0.10, 3.4.13, or 3.3.14](https://rubycentral.org/news/ruby-security-releases-upgrade-to-4-0-10-3-4-13-or-3-3-14/)，2026-11-19。
> 专栏导航：[Ruby Central 精读](/learning/rubycentral/)。

2026 年 11 月 18 日，Ruby core team 同一天发出 4.0.10、3.4.13、3.3.14，修掉 7 个漏洞，
分布在正则引擎和字符串大小写转换两处。core team 已知有 PoC 能把其中几个打到远程代码执行。

Ruby Central 平时不为单个 Ruby 版本发公告，这次破例是为了触达"不看 ruby-lang.org 的人"。
但顺序要反过来：**这篇是扩散，ruby-lang.org 的官方安全公告才是 source of truth**。

<details markdown="1">
<summary>English</summary>

On November 18, 2026 Ruby core shipped 4.0.10, 3.4.13 and 3.3.14 on the same day, fixing seven
vulnerabilities in the regex engine and in case conversion of strings. Proof-of-concept exploits
reaching remote code execution are known for some of them.

Ruby Central rarely posts about a single release; it broke precedent to reach people who don't
watch ruby-lang.org. Read it in reverse: **this post is amplification, the official advisory on
ruby-lang.org is the source of truth**. Below: the seven bugs by mechanism, then a checklist.

</details>

## 一、受影响版本范围

公告按分支列，范围内没有"部分受影响"的例外：

| 你现在的 Ruby | 升到 |
| --- | --- |
| 4.0.0 – 4.0.9 | 4.0.10 |
| 3.4.0 – 3.4.12 | 3.4.13 |
| 3.3.13 及更早（含 3.2 与更老的 EOL 分支） | 3.3.14；3.2 及更早没有修复，需迁到受支持分支 |

<details markdown="1">
<summary>English</summary>

The advisory lists whole branches — there is no "partially affected" exception:

| Your Ruby | Upgrade to |
| --- | --- |
| 4.0.0 – 4.0.9 | 4.0.10 |
| 3.4.0 – 3.4.12 | 3.4.13 |
| 3.3.13 and earlier (incl. 3.2 and older EOL branches) | 3.3.14; 3.2 and older get no fix, move to a supported branch |

</details>

## 二、七个漏洞分三类

**正则引擎（4 个）。** 与上月那批 regex 修复同类：模式串能被外部输入影响——用户的搜索词、配置
或接口里的 pattern、喂给 `Regexp.new` 的分词与校验。只匹配固定字面量的代码不在这条路径上。

**字符串大小写转换的内存安全（2 个）。** 不是 regex 问题。公告直说：对构造过的字符串做大小写
转换可能导致远程代码执行。两条路径：某些单字节编码的字符串（公告举例 ISO-8859-1、
Windows-1252），以及转换结果超过 4 GiB 时。前置条件因此是"文本来自外部、编码不可控"——
邮件正文、导入的 CSV 或存档、老系统导出的 latin-1 文件。这些数据流进 `upcase` / `downcase` /
`capitalize` 的地方都是候选，一次普通转换就可能是触发点。

**第 7 个：大小写不敏感的反向引用。** 构造过的字符串匹配带 case-insensitive backreference
的模式（`/i` 配 `\1` 这类写法）时，可能泄露内存内容或让进程崩溃；前置条件是模式含此类反向
引用、且被匹配的字符串可控。两个后果都不需要写权限。

<details markdown="1">
<summary>English</summary>

**Regex engine (4).** Same class as last month's fixes, same precondition: the pattern is
influenced from outside — a search term, a pattern from config or an API, user input handed to
`Regexp.new`. Fixed literals are not on this path.

**Memory safety in case conversion (2).** Not regex bugs: changing the case of a crafted string may
allow remote code execution. Two paths — some single-byte encodings (ISO-8859-1, Windows-1252) and
results exceeding 4 GiB. The precondition is "text from outside with an uncontrolled encoding":
email bodies, imported CSV or archives, latin-1 exports. Anywhere that data reaches `upcase` /
`downcase` / `capitalize` is a candidate.

**The seventh.** Matching a crafted string against a pattern with a case-insensitive backreference
(`/i` plus something like `\1`) may disclose memory contents or crash the process — no write access needed.

</details>

## 三、为什么 case conversion 会出内存安全问题

大小写转换直觉上是"字符换字符"，实现上不是：要先算出结果（长度和编码都可能变），再写进一块
新缓冲。两条路径各戳这个部位一次：ISO-8859-1、Windows-1252 这类单字节编码里字符与字节不是
严格一一对应，转换映射可以让结果的字节数不同于输入——输入的字节数不能代表结果的字节数；而
4 GiB 这个门槛说的是结果规模跨过 32 位边界时，长度计算本身要小心。

公告没再往下讲实现，这里也不编函数名。能反推的只有一点：出错点在**转换结果**那一侧的缓冲与长度处理，不在输入是否合法。
合法文本同样能触发，"校验输入"不是防线。

<details markdown="1">
<summary>English</summary>

Conversion is not a character-for-character swap: it computes the result first (length and encoding
can change), then writes it into a fresh buffer. In ISO-8859-1 and Windows-1252, characters and bytes
are not strictly one-to-one, so the mapping can yield a different byte count than the input; the
4 GiB threshold is about the length arithmetic when the result crosses the 32-bit boundary.

The advisory stops there, so no function names here. The defensible inference: the fault is on the
**result** side — buffer and length handling — not in input validity, so validating input is no defense.

</details>

## 四、怎么确认自己中招

这是解释器漏洞，`bundle update` 修不了：问题在 CRuby 自身，gem 再新也没用。要查的是"真正跑
起来的那个 ruby 是谁"。

```bash
ruby -v                                    # expect >= 4.0.10 / 3.4.13 / 3.3.14
cat .ruby-version 2>/dev/null; grep -nE '^ruby ' Gemfile
docker run --rm "$IMAGE" ruby -v           # an image tag is not a Ruby version
rg -n 'ruby-version|ruby:' .github/workflows .gitlab-ci.yml 2>/dev/null
ruby -e 'need = {"4.0"=>"4.0.10","3.4"=>"3.4.13","3.3"=>"3.3.14"}[RUBY_VERSION.split(".")[0,2].join(".")]; abort("need #{need}, got #{RUBY_VERSION}") if need && Gem::Version.new(RUBY_VERSION) < Gem::Version.new(need)'
```

最后一行适合放进 CI：按当前分支选出该有的修复版本，低于就失败。托管平台单独查——平台给的
Ruby 由平台决定，改 `Gemfile` 不生效；盯住更新后的包或镜像，然后重建、重新部署。

<details markdown="1">
<summary>English</summary>

An interpreter bug: `bundle update` cannot fix it and no gem version helps. Establish which ruby
actually runs.

```bash
ruby -v                                    # expect >= 4.0.10 / 3.4.13 / 3.3.14
cat .ruby-version 2>/dev/null; grep -nE '^ruby ' Gemfile
docker run --rm "$IMAGE" ruby -v           # an image tag is not a Ruby version
rg -n 'ruby-version|ruby:' .github/workflows .gitlab-ci.yml 2>/dev/null
ruby -e 'need = {"4.0"=>"4.0.10","3.4"=>"3.4.13","3.3"=>"3.3.14"}[RUBY_VERSION.split(".")[0,2].join(".")]; abort("need #{need}, got #{RUBY_VERSION}") if need && Gem::Version.new(RUBY_VERSION) < Gem::Version.new(need)'
```

The last line belongs in CI: it derives the fixed version for the branch and fails below it. Hosting
platforms decide your Ruby themselves — watch for an updated package or image, then rebuild.

</details>

## 五、CVE 还未分配：扫描器可能还是绿的

公告写明：CVE 编号已申请但还没分配，每条问题先用 GitHub Security Advisory ID 指代。如果你的依赖
扫描、镜像扫描或漏洞台账按 CVE 号匹配，这几天它们不会报这些问题——不是"没有问题"，而是"还没有
它们认识的那个键"。应对：把 ruby-lang.org 的安全公告加进订阅源，把 GSA 编号当临时主键记进跟踪。

<details markdown="1">
<summary>English</summary>

CVE identifiers have been requested but not assigned, so each issue is referenced by its GitHub
Security Advisory ID for now. If your scanners or tracker match on CVE numbers, they will not flag
these yet — not because there is nothing to flag, but because the key they know doesn't exist.
Subscribe to the ruby-lang.org advisories and record the GSA IDs as temporary keys in your tracker.

</details>

## 六、为什么没有 workaround

公告不列缓解措施：4 个在正则引擎，2 个在每次 `upcase` 都可能走到的转换路径上，应用层没有可靠
判据区分"会不会踩到结果缓冲的问题"，关掉某个特性也不行——这些是解释器内部路径。EOL 分支同理：
3.2 及更早不再收补丁，留在上面不是"暂时不升"，而是"永久带着已知 RCE 运行"。

<details markdown="1">
<summary>English</summary>

No mitigations are listed because there are none: nothing at the application layer reliably tells
"this string hits the result-buffer bug" from "it doesn't", and disabling a feature doesn't help when
the path is interpreter-internal. EOL branches are the same: 3.2 and older get no patches, so staying
is not deferring an upgrade, it is running with a known RCE permanently.

</details>

## 七、要做什么

| 你的环境 | 动作 |
| --- | --- |
| 应用自己跑 4.0 / 3.4 / 3.3 | 升到 4.0.10 / 3.4.13 / 3.3.14，`bundle install` 后跑测试 |
| 容器镜像 | 等基础镜像出新 tag 或 digest，重建并重新部署，用 `docker run --rm <image> ruby -v` 复核 |
| 托管平台 | 查平台支持的 Ruby 版本与切换方式；改 `Gemfile` 无效 |
| CI 矩阵 | 把 `ruby-version` 换成修复版，加上第四节的版本卡口 |
| 3.2 及更早 / 已 EOL | 排期迁到受支持分支，用 Maintenance Branches 页确认支持窗口 |
| 只跑测试的机器 | 一起升：CI 回放的邮件、导入文件走同一段转换代码 |

<details markdown="1">
<summary>English</summary>

| Your environment | Action |
| --- | --- |
| App on 4.0 / 3.4 / 3.3 | Upgrade to 4.0.10 / 3.4.13 / 3.3.14, `bundle install`, run the tests |
| Container images | Wait for a new base image tag or digest, rebuild, redeploy, verify with `docker run --rm <image> ruby -v` |
| Hosting platform | Check supported Ruby versions and how it switches; editing `Gemfile` does nothing |
| CI matrix | Replace `ruby-version` with a fixed release and add the gate from section four |
| 3.2 and older / EOL | Schedule a move to a supported branch; confirm the window on the Maintenance Branches page |
| Test-only machines | Upgrade too: emails and imports replayed in CI take the same conversion path |

</details>

## 参考

- [Ruby Security Releases: Upgrade to 4.0.10, 3.4.13, or 3.3.14](https://rubycentral.org/news/ruby-security-releases-upgrade-to-4-0-10-3-4-13-or-3-3-14/)，Ruby Central，2026-11-19
- ruby-lang.org 的官方安全公告（[Security 页面](https://www.ruby-lang.org/en/security/)）——source of truth，细节以那里为准
- ruby-lang.org 的 Maintenance Branches 页面——确认哪些分支还在支持窗口内

<details markdown="1">
<summary>English</summary>

- [Ruby Security Releases: Upgrade to 4.0.10, 3.4.13, or 3.3.14](https://rubycentral.org/news/ruby-security-releases-upgrade-to-4-0-10-3-4-13-or-3-3-14/), Ruby Central, 2026-11-19
- The official ruby-lang.org security advisories (the [Security page](https://www.ruby-lang.org/en/security/)) — the source of truth
- The Maintenance Branches page — which branches are still supported, and for how long

</details>
