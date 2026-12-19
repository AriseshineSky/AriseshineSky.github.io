# 樊登读书 · YouTube 视频分类笔记

把「樊登讀書」官方 YouTube 频道的 794 条视频重新按主题排了一遍，做成可以顺着读的目录 + 卡片。

- 频道：[樊登讀書](https://www.youtube.com/channel/UCFhKqw9UUe2neKk04eo4RRQ)（官方繁体频道，`UCFhKqw9UUe2neKk04eo4RRQ`）
- 快照：**794 条 / 125.4 小时**，抓取日期 **2026-12-14**（yt-dlp 2026.07.04，`youtube:lang=zh-TW`）
- 索引由 [`tools/fandeng_index.py`](../tools/fandeng_index.py) 从 [`data/videos.tsv`](./data/videos.tsv) 生成，**不手改**
- 博客导读：[樊登读书在 YouTube 上长什么样：794 条视频的主题地图](/posts/fandeng-reading-map/)

## 目录

| 文档 | 内容 |
| --- | --- |
| [00-channel.md](./00-channel.md) | 频道解剖：四种内容形态、繁简两种标题的分期、字幕实测（官方仅 6 条人工字幕）、本地转写与第三方搬运完整版、分类法、更新方法 |
| [01-self.md](./01-self.md) | 自我与心理（228 条）：我可能错了、快思慢想、自卑与超越、人性实验、活学、随他们去…… |
| [02-habit.md](./02-habit.md) | 习惯、能力与学习（40 条）：原子习惯、刻意练习、内在动机、反叛改变世界的力量 |
| [03-family.md](./03-family.md) | 亲子与教育（88 条）：家庭与教育系列、自驱型成长、原生家庭、青春期与手机 |
| [04-relation.md](./04-relation.md) | 关系与沟通（56 条）：人际系列、爱情系列、非暴力沟通、会道歉 |
| [05-business.md](./05-business.md) | 商业、投资与战略（85 条）：穷查理、反脆弱、纳瓦尔、大道至简、盖洛威、马斯克宝典、一如既往 |
| [06-humanities.md](./06-humanities.md) | 人文、历史与经典（41 条）：论语、国学、郭德纲讲三国、经纬华夏、袁隆平、相信 |
| [07-health.md](./07-health.md) | 健康与生活（32 条）：癌症密码、睡眠、跑步、边缘型人格障碍、抑郁与内耗 |
| [08-method.md](./08-method.md) | 读书方法与演讲对谈（22 条）：高效阅读 12 讲、年度演讲、刘润对谈、作者光临 |
| [09-reading-guide.md](./09-reading-guide.md) | **精选阅读指南**：四条路线、十部长片、按问题查主题、一本书三问模板与示例 |
| [90-video-index.md](./90-video-index.md) | **全量索引**：794 条按主题分组，带链接、时长、长片／切片标注（生成） |

## 四条阅读约定

1. **卡片标证据等级，四档不要混着信。**
   - `[字幕]` = 读过官方视频人工字幕，时间戳指向字幕分段起点（跳过去就是那几句话）；
   - `[转写]` = 用本地 `faster-whisper`（base 模型）转写**完整版视频音轨**（官方长片或第三方搬运）；
     时间戳是转写分段起点，专名/同音字可能有误，已按书名上下文校正，适合引用观点、不宜逐字引用；
   - `[转写·切片]` = 官方的这条书只有切片、YouTube 未找到可公开访问的完整版；转写的是切片音轨，
     只覆盖片段，**不能当整本书的摘要**；
   - `[目录]` = 只依据标题与 EP 分段重构（历史等级，2026-12-18 后已没有卡片使用）。
2. **第三方搬运会失效。** 完整版优先用官方长片/合集；标了「搬运完整版」的链接来自公开的第三方频道
   （主要是 `ksbook听书`，另有 `读·见·行` 等），不是官方发布，随时可能下架。
3. **卡片写的是「这组视频讲了什么」，不是「这本书的完整摘要」。** 樊登的解读有自己的取舍，
   卡片跟着视频走；书本身的结构只在对得上时才提。
4. **不搬运原文。** 所有卡片都是概括，直接引用不超过 20 字；字幕/转写文件不入库（在 `.cache/`，已被 gitignore）。

## 更新

```bash
python3 tools/fandeng_index.py --stats    # 看分类分布
python3 tools/fandeng_index.py            # 用 data/videos.tsv 重渲染索引
python3 tools/fandeng_index.py --fetch    # 重新采集频道快照（需要 yt-dlp + 网络）
```

`--fetch` 只刷新视频列表；播放列表归属（决定「这本书属于哪个主题」）要另采：

```bash
yt-dlp --flat-playlist --extractor-args "youtube:lang=zh-TW" \
  --print "%(id)s\t%(title)s" \
  "https://www.youtube.com/channel/UCFhKqw9UUe2neKk04eo4RRQ/playlists"
```
