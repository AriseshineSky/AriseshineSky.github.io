---
title: "CS336 第一讲：语言模型是从零搭出来的，先从 tokenizer 开始"
date: 2026-12-06 23:00:00 +0800
categories: [ai-foundations, llm]
tags: [ai, llm, tokenization, bpe, transformer, cs336]
description: >-
  CS336 把语言模型拆成五个部件：basics（tokenizer + 架构 + 训练）、系统、scaling laws、数据、对齐。
  第一讲用最后二十分钟专讲 tokenizer：字符级、字节级、词级三条路被三个具体数字否掉，留下 BPE——
  从字节开始，反复合并最频繁的相邻对。先弄清 token 怎么切出来，才谈得上模型与算力。
---

> 本栏目第 2 篇 · 素材：[Stanford CS336 Lecture 1: Overview and Tokenization](https://www.youtube.com/watch?v=SQ3fZ1sAqXI)，Stanford CS336 Lecture 1，Spring 2025。
> 专栏导航：[AI 与深度学习](/learning/ai/)。

79 分钟分两段：前 59 分钟讲这门课要造什么、五个部件怎么分工，最后 20 分钟只讲 tokenizer [59:00][60:28]。对没训过模型的后端工程师，前半段把"造模型"还原成一条可以逐段验收的流水线；后半段更直接——tokenizer 是整条流水线里唯一一个"看起来只是字符串处理、实际决定后面所有成本"的部件。

素材是人工英文字幕（有标点、有断句），不是自动识别轨；屏幕上代码的细节仍可能缺失。字幕没讲的，文中写"讲者未展开"，不替他补。

## TL;DR

- 五个 unit、五个作业 [23:21][27:24]：basics（tokenizer + 架构 + 训练）[27:43]、系统（kernel/并行/推理）[34:05]、scaling laws [40:50]、数据 [44:48]、对齐 [50:47]。
- 模型只在讲对齐前被定义过一次：预训练后你拿到"a model that can complete the next token"，讲者叫它 base model [50:32][50:37]。
- tokenizer 是"字符串 ↔ 整数序列"的编解码器，必须可逆 [61:09][62:14]；词表大小就是整数取值范围的大小 [61:16]。
- 三种粒度各有一个致命数字：字符级压缩率 1.5 bytes/token、每个 code point 均匀占一槽 [66:53][66:19]；字节级词表 256 项、压缩率 1 [67:59][68:36]；词级词表无界、新词只能拿 UNK [70:11][70:39]。
- BPE 只有两步：字符串先变字节，再反复合并最频繁的相邻 token 对 [72:46][72:54]；GPT-2 的压缩率 1.6 bytes/token [64:53]。
- 压缩率不是审美问题：序列长度进 attention 的二次项 [68:47]，讲者把 tokenization 直接叫"efficiency gain" [56:59]。

<details markdown="1">
<summary>English</summary>

The lecture splits in two: 59 minutes on what the course builds, then 20 minutes on tokenization alone [59:00][60:28]. The first half turns "building a model" into a pipeline you can verify stage by stage; the second half is more directly useful, because the tokenizer looks like string handling and sets every downstream cost.

- Five units, five assignments [23:21][27:24]: basics [27:43], systems (kernels/parallelism/inference) [34:05], scaling laws [40:50], data [44:48], alignment [50:47].
- The model is defined once, just before alignment: after pretraining you have "a model that can complete the next token", the base model [50:32][50:37].
- A tokenizer is a codec between strings and integer sequences, and reversible [61:09][62:14]; vocabulary size is the size of the integer range [61:16].
- Each granularity dies on one number: character-level 1.5 bytes/token with one slot per code point [66:53][66:19]; byte-level 256 entries and a ratio of 1 [67:59][68:36]; word-level unbounded and handing unseen words to UNK [70:11][70:39].
- BPE is two steps: bytes first, then merge the most frequent adjacent pair [72:46][72:54]; GPT-2's ratio is 1.6 [64:53].
- Compression is not aesthetic: sequence length enters attention's quadratic term [68:47]; the speaker calls tokenization an "efficiency gain" [56:59].

</details>

## 一、这门课在造什么：一条五段的流水线

Percy Liang 给的定位是整条 language modeling 流水线、端到端，包含 data systems 和 modeling [0:19]，不是某一个模型。他把可教的东西分三层：mechanics（transformer 是什么、怎么实现）[7:08][7:13]；mindset（榨干硬件效率、认真对待 scaling）[7:28][7:46]；intuitions（哪类数据和建模决策会得到好模型）[8:12][8:19]。第三层只能部分教——小规模上有效的架构和数据不一定在大规模上有效 [8:21][8:25][8:31]，他的说法是能拿到三分之二点五 [8:37]。

流水线按五个 unit 切，每个 unit 一个作业 [23:21][27:24]：

- **basics**：让一条最小流水线跑起来——tokenizer、架构、训练 [27:43][27:49]。作业 1 是 BPE + transformer + cross-entropy loss + AdamW + 训练循环 [32:24][32:43]；数据是 TinyStories 与 OpenWebText，排行榜按 OpenWebText perplexity 排，预算单卡 H100 90 分钟 [33:17][33:22]。
- **systems**：kernel、并行、推理 [34:05]。作业 2 写一个 kernel、做一种并行 [39:49]。
- **scaling laws**：小规模实验外推大模型超参 [40:50][40:56]。经验规则是参数量 ×20 等于该训的 token 数，1.4B → 28B [42:31][42:37]。
- **data**：评估、抓数据、HTML 转文本、过滤、去重 [44:48][46:03][49:43]；作业 4 直接发原始 Common Crawl [50:00]。
- **alignment**：SFT、偏好数据、verifier、PPO/DPO/GRPO [50:47][53:04][55:03]。

模型的定义只有一句，在讲对齐之前顺手给的：预训练之后你得到"a model that can complete the next token"，讲者叫它 base model [50:32][50:37]。推理那节说法一致：给一个 prompt 和一个训好的模型，任务是 generating tokens [37:27][37:30]。写成概率语言就是给定前文的下一个 token 分布——这个公式字幕里没出现，他两次都用了"补下一个 token"。规模差异他也点了一句：attention 与 MLP 的 FLOPs 在小模型里大致相当，到 175B 时 MLP 完全占主导 [5:39][5:47]，所以在小规模上优化 attention 可能是优化错对象 [5:55][6:02]。

贯穿五个 unit 的只有一个量：给定算力和数据，能造出的最好模型是什么 [11:42][11:44]。他把 accuracy 拆成 efficiency 乘以投入的资源 [10:01][10:03]，并举 2012–2019 年 ImageNet 训练时间上 44 倍的算法效率改进 [11:02][11:09]。这门课所在的区间是 compute-constrained：数据很多，算力不多 [56:26][56:33]。

<details markdown="1">
<summary>English</summary>

Percy Liang frames the class as the whole language modeling pipeline end to end, data systems and modeling included [0:19]. He splits what can be taught into mechanics (what a transformer is and how to implement one) [7:08][7:13], mindset (squeeze the hardware, take scaling seriously) [7:28][7:46], and intuitions (which data and modeling decisions produce good models) [8:12][8:19]. The third is only partly teachable, since what works at small scale need not work at large scale [8:21][8:25][8:31] — his estimate is two and a half out of three [8:37]. The pipeline is cut into five units, one assignment each [23:21][27:24]: **basics** gets a minimal pipeline running — tokenizer, architecture, training [27:43][27:49], with Assignment 1 covering BPE, a transformer, cross-entropy loss, AdamW and a training loop [32:24][32:43] on TinyStories and OpenWebText, ranked by OpenWebText perplexity with 90 minutes on one H100 [33:17][33:22]; **systems** covers kernels, parallelism and inference [34:05], with Assignment 2 writing a kernel and one form of parallelism [39:49]; **scaling laws** extrapolates hyperparameters from small runs [40:50][40:56], the rule of thumb being 20 tokens per parameter, so 1.4B → 28B [42:31][42:37]; **data** covers evaluation, acquisition, HTML-to-text, filtering and deduplication [44:48][46:03][49:43], with raw Common Crawl as Assignment 4 [50:00]; **alignment** covers SFT, preference data, verifiers, PPO/DPO/GRPO [50:47][53:04][55:03].

The model gets one definition, dropped in before alignment: after pretraining you have "a model that can complete the next token", the base model [50:32][50:37]. Inference agrees: given a prompt and a trained model, the task is generating tokens [37:27][37:30]. In probability terms that is the next-token distribution given the prefix; the formula never appears. On scale he adds one observation: attention and MLP FLOPs are comparable in small models, but at 175B the MLPs dominate [5:39][5:47], so optimising attention at small scale may optimise the wrong thing [5:55][6:02].

One quantity runs through all five units: given compute and data, what is the best model you can build [11:42][11:44]. He factors accuracy into efficiency times the resources you put in [10:01][10:03], citing a 44x algorithmic efficiency gain in ImageNet training time from 2012 to 2019 [11:02][11:09]. The class lives in the compute-constrained regime: much data, little compute [56:26][56:33].

</details>

## 二、为什么第一讲就讲 tokenizer

定义在课程总览里就给过：tokenizer 是字符串和整数序列之间的转换器 [27:57]。直观上，整数对应把字符串切段、每段映射成一个整数 [28:05][28:12]；进模型的是这个整数序列，而模型的输入维度固定 [28:18][28:20]。到 tokenization 那节说法更精确：raw text 通常是 Unicode 字符串，tokenization 把它变成一组整数，每个整数是一个 token [60:53][61:04]。所以需要一对过程：encode 从字符串到 token，decode 反过来 [61:09][61:12]；词表大小就是整数取值范围的大小 [61:16]。可逆性是硬要求，不是好习惯：这些操作 meant to be reversible [62:14]，他自己就用 encode→decode 的 round trip 当 sanity check [64:33][64:36]。对写惯了 JSON 编解码的人，这个定位很直接：tokenizer 是 codec，不是"分词器"；它决定同一段字节在模型里占多少个位置。

他明确把 tokenization 定位成效率手段，而不是清洗步骤："It's nice to have a model over bytes. That's very elegant. But it's very compute inefficient with today's model architectures. So we have to do tokenization as an efficiency gain." [56:51][56:55][56:59]。直接吃字节更干净，在今天的架构上更贵；tokenizer 存在的理由是用词表换序列长度。所以它排第一：它是后面所有成本的第一项。作业 1 也以它开头，讲者警告这部分看起来简单、实际最花时间 [32:30][32:33]；tokenizer-free 的方向他说 promising，但还没看到做到 frontier 规模 [28:56][28:58]，这门课先用 BPE [29:02]。

代价是模型能处理的最小单位既不是字符也不是词，而是词表里的一个 id：看起来一样的两段文本，切法不同就是不同的整数序列。

<details markdown="1">
<summary>English</summary>

The overview defines it: a tokenizer converts between strings and sequences of integers [27:57]. Integers correspond to cutting the string into segments and mapping each to an integer [28:05][28:12]; the model consumes that sequence, and its input has a fixed dimension [28:18][28:20]. Later the wording is sharper: raw text is usually Unicode strings, tokenization turns it into a set of integers, each an id [60:53][61:04]. Hence a pair of procedures — encode from string to tokens, decode back [61:09][61:12] — and vocabulary size is the size of that integer range [61:16]. Reversibility is a requirement: the operations are "meant to be reversible" [62:14], and he uses an encode/decode round trip as the sanity check [64:33][64:36]. A tokenizer is a codec, not a word splitter, and it decides how many positions a stretch of bytes occupies.

He frames tokenization as an efficiency device, not a cleaning step: "It's nice to have a model over bytes. That's very elegant. But it's very compute inefficient with today's model architectures. So we have to do tokenization as an efficiency gain." [56:51][56:55][56:59]. Bytes-only is cleaner and, today, more expensive; the tokenizer trades vocabulary for length. That is why it comes first: it is the first term in every downstream cost. Assignment 1 starts here, and he warns the part looks simple and is where people spend the most surprising time [32:30][32:33]; tokenizer-free approaches are "promising" but not yet scaled to the frontier [28:56][28:58], so the class uses BPE [29:02]. The price: the smallest unit is an id, and two strings that look the same become different integer sequences under different splits.

</details>

## 三、三种粒度：字符、字节、词

讲者按"越来越自适应"的顺序试了三种粒度，每一种都被一个具体问题否掉。**字符级。** 一个 Unicode 字符对应一个 code point，'A' 是 97，🌍 是 127,757 [65:24][65:29][65:32]。词表要覆盖所有 code point，压缩率 1.5 bytes/token，因为一个字符可能是多个字节 [66:53][67:04]。问题有两层：给每个字符均匀分配一个槽位 [66:19][66:25]，而字符频率差得极远 [66:27]，这是对词表预算的浪费 [66:30]；更大的问题是稀有字符 [66:45][66:49]。

**字节级。** Unicode 字符串可以表示成字节序列，UTF-8 下一个字符最多占 4 字节 [67:16][67:35][67:39]。于是所有 id 落在 0–255，词表很小 [67:59][68:01][68:06]，压缩率 1 [68:36]。问题是序列变长 [68:23]，而 naive attention 对序列长度是二次的 [68:47]，"you're just going to have a bad time in terms of efficiency" [68:50]。他说其实希望字节级能成立，那是最优雅的方案 [68:28]。

**词级。** 用正则把字符串切段，每段一个整数 [69:35][69:44]；GPT-2 用的那条正则就是它的 pre-tokenizer [69:40]。问题是词表大小不可知、近乎无界 [70:08][70:11]，新输入里可能出现训练时没见过的段 [70:18][70:20]。新词只能拿 UNK [70:39]，而 perplexity 若不小心处理它就是错的 [70:43]。他的评价是 word-based 抓住了"自适应"的直觉，但不是想要的东西 [70:55][70:58]。

**子词。** 剩下的路是让一部分 token 表示很多字节、另一部分表示很少 [69:11][69:14]，即自适应分配词表：常见的跨字符序列合成一个 token，罕见的序列用多个 token [72:14][72:25]。BPE 是这条路的实现。

| 粒度 | 词表大小 | 压缩率（bytes/token） | 讲者给的致命问题 |
| --- | --- | --- | --- |
| 字符 | 覆盖全部 code point（🌍=127,757）[65:32] | 1.5 [66:53] | 每个字符均匀占一槽，稀有字符浪费预算 [66:19][66:49] |
| 字节 | 256（0–255）[67:59][68:01] | 1 [68:36] | 序列长，attention 二次 [68:23][68:47] |
| 词 | 无界、不可知 [70:11] | 讲者未给 | 新词拿 UNK，perplexity 会算错 [70:39][70:43] |

<details markdown="1">
<summary>English</summary>

He tries three granularities in order of increasing adaptivity; each dies on one concrete problem. **Character-level**: one Unicode character is one code point ('A' is 97, 🌍 is 127,757) [65:24][65:29][65:32]; the vocabulary must cover every code point and the ratio is 1.5 bytes/token, since a character can take several bytes [66:53][67:04]. Every character gets one slot uniformly [66:19][66:25] although frequencies differ enormously [66:27], wasting the budget [66:30]; the bigger problem he names is rare characters [66:45][66:49].

**Byte-level**: Unicode strings are byte sequences under UTF-8, four bytes at most per character [67:16][67:35][67:39], so ids land in 0–255, the vocabulary is tiny [67:59][68:01][68:06], and the ratio is 1 [68:36]. Sequences get long [68:23], naive attention is quadratic [68:47], so "you're just going to have a bad time in terms of efficiency" [68:50]; he wishes byte-level worked, calling it the most elegant option [68:28]. **Word-level**: a regex cuts the string into segments, one integer each [69:35][69:44], GPT-2's regex being its pre-tokenizer [69:40]. Vocabulary size is unknown and nearly unbounded [70:08][70:11], since new input may contain an unseen segment [70:18][70:20]; unseen words get UNK [70:39] and careless perplexity computation is simply wrong [70:43]. Word-based captures adaptivity but is not what we want [70:55][70:58]. **Subword** is the remaining option, letting some tokens stand for many bytes and others for few [69:11][69:14] — adaptive allocation, where common multi-character sequences become one token and rare ones stay multiple [72:14][72:25]. BPE implements it.

| Granularity | Vocabulary | Ratio (bytes/token) | Fatal problem named |
| --- | --- | --- | --- |
| Character | every code point (🌍=127,757) [65:32] | 1.5 [66:53] | one slot per character, rare ones waste budget [66:19][66:49] |
| Byte | 256 (0–255) [67:59][68:01] | 1 [68:36] | long sequences, quadratic attention [68:23][68:47] |
| Word | unbounded [70:11] | not given | UNK for new words, broken perplexity [70:39][70:43] |

</details>

## 四、BPE 到底在做什么

BPE 是 1994 年 Phillip Gage 为数据压缩提出的算法 [71:08][71:11]，后来被引进 NLP 做神经机器翻译 [71:16][71:19]。在那之前这类工作基本都用词级切分，UNK 是真实痛点；BPE 让 tokenization 能 round trip，不必依赖 UNK [71:37][71:45]。它进入语言模型时代是经由 GPT-2 [71:53]。

基本思想不是预定义切法，而是在原始文本上训练 tokenizer [72:04][72:09]。工程细节：GPT-2 先用词级 tokenizer 预处理切段，再对每段跑 BPE [72:33][72:37]，这门课的作业也一样 [72:41]。

算法只有两步：字符串先变字节 [72:46][72:49]；然后反复合并出现最多的相邻 token 对 [72:52][72:54][72:58]。直觉是一对 token 经常一起出现，就值得为它单独开一个槽位 [72:59][73:02]。数据结构同样简单：`merges` 从两个整数（字节或已有 token）映射到新 token [73:27][73:32]，`vocab` 是 id 到 bytes 的查表 [73:39][73:43]。讲者用 cat/hat 走了一遍，`num_merges = 3` [73:10][73:56]：第一轮数相邻对 [74:02]，有并列，他随手挑了 `(116, 104)` [74:36][74:38]，它出现两次 [74:42]；新 id 是 256，因为 0–255 已被字节占满 [74:52][74:54]，把所有 `116, 104` 换成 256 [75:00][75:04]。第二轮 `(256, 101)` 合成 257 [75:33]；第三轮把 257 和它后面的一个字节合成 258 [76:00]——字幕把这个字节读成 "3"，数字不完整。每合并一轮，索引序列短一截 [75:44][75:49]。

手算一遍同类例子。语料两条：`b"the cat"` 与 `b"the hat"`，各 7 字节。下面是最小示例，不是讲座原文；破平局用"最早出现"，所以第一轮也选中 `(116, 104)`。

```python
# 最小示例，不是讲座原文
from collections import Counter

def apply(seq, pair, new_id):
    out, i = [], 0
    while i < len(seq):
        hit = tuple(seq[i:i + 2]) == pair
        out += [new_id] if hit else [seq[i]]
        i += 2 if hit else 1
    return out

corpus, merges, next_id = [b"the cat", b"the hat"], {}, 256
for _ in range(3):
    pairs = [(s[i], s[i + 1]) for s in corpus for i in range(len(s) - 1)]
    counts = Counter(pairs)
    pair = max(counts, key=lambda p: (counts[p], -pairs.index(p)))
    merges[next_id] = pair
    corpus = [apply(s, pair, next_id) for s in corpus]
    print(next_id, pair, [len(s) for s in corpus])
    next_id += 1
```

实测输出：

| 轮次 | 合并 | 新 id | 两条序列的 token 数 |
| --- | --- | --- | --- |
| 0 | 无，字节 | 0–255 | 7 / 7 |
| 1 | `(116, 104)` = `th` | 256 | 6 / 6 |
| 2 | `(256, 101)` = `the` | 257 | 5 / 5 |
| 3 | `(257, 32)` = `the ` | 258 | 4 / 4 |

第 3 轮合的是 `(257, 32)`：空格 32 被并进 `the`，两条序列共享同一个 4-token 前缀——讲者也说空格是 token 的一部分，而且放在前面 [62:04][62:23]。编码反着来：字符串变字节，然后按合并发生的顺序 replay merges [76:47][76:51]；顺序不能乱，否则同一段字节在训练和推理时切法不同。实现层面他承认演示版本很慢：encode 遍历了整张 merge 表，实际只需遍历有关的那些 [77:15][77:17][77:19]；此外还有 special tokens、pre-tokenization 这些"bells and whistles" [77:26]。作业要求把它做快，可以并行 [77:37][77:42]。

<details markdown="1">
<summary>English</summary>

BPE was published by Phillip Gage in 1994 for data compression [71:08][71:11] and later entered NLP for machine translation [71:16][71:19]. Until then such work used word-level splitting, where UNK was real pain; BPE made tokenization round-trip without UNK [71:37][71:45], and reached language modeling through GPT-2 [71:53].

The idea is not a preconceived split but training the tokenizer on raw text [72:04][72:09]; GPT-2 first pre-tokenizes word-style, then runs BPE per segment [72:33][72:37], as does the assignment [72:41]. Two steps: string to bytes [72:46][72:49], then repeatedly merge the most frequent adjacent pair [72:52][72:54][72:58]. If a pair appears often it earns its own slot [72:59][73:02]; `merges` maps two integers (bytes or existing tokens) to a new token [73:27][73:32], and `vocab` maps id back to bytes [73:39][73:43].

He walks cat/hat with `num_merges = 3` [73:10][73:56]: round one counts pairs [74:02], several tie and he picks `(116, 104)` arbitrarily [74:36][74:38] since it occurs twice [74:42]; the new id is 256 because 0–255 are taken [74:52][74:54], and every `116, 104` becomes 256 [75:00][75:04]. Round two merges `(256, 101)` into 257 [75:33]; round three merges 257 with the following byte into 258 [76:00], which the captions render as "3", so that number is incomplete. Each round shortens the sequence [75:44][75:49].

A same-shape example: two lines, `b"the cat"` and `b"the hat"`, 7 bytes each. Minimal illustration, not the lecture's code; ties break by earliest occurrence, so round one also picks `(116, 104)`.

```python
# minimal example, not the lecture's code
from collections import Counter

def apply(seq, pair, new_id):
    out, i = [], 0
    while i < len(seq):
        hit = tuple(seq[i:i + 2]) == pair
        out += [new_id] if hit else [seq[i]]
        i += 2 if hit else 1
    return out

corpus, merges, next_id = [b"the cat", b"the hat"], {}, 256
for _ in range(3):
    pairs = [(s[i], s[i + 1]) for s in corpus for i in range(len(s) - 1)]
    counts = Counter(pairs)
    pair = max(counts, key=lambda p: (counts[p], -pairs.index(p)))
    merges[next_id] = pair
    corpus = [apply(s, pair, next_id) for s in corpus]
    print(next_id, pair, [len(s) for s in corpus])
    next_id += 1
```

Actual output:

| Round | Merge | New id | Tokens per sequence |
| --- | --- | --- | --- |
| 0 | none, bytes | 0–255 | 7 / 7 |
| 1 | `(116, 104)` = `th` | 256 | 6 / 6 |
| 2 | `(256, 101)` = `the` | 257 | 5 / 5 |
| 3 | `(257, 32)` = `the ` | 258 | 4 / 4 |

Round three merges `(257, 32)`: space 32 folds into `the`, so both lines share a 4-token prefix — the space is part of the token and sits in front [62:04][62:23]. Encoding reverses it: bytes first, then replay the merges in the order learned [76:47][76:51]; wrong order means the same bytes split differently at training and inference. His demo is slow because encode loops over the whole merge table when only relevant merges matter [77:15][77:17][77:19]; special tokens and pre-tokenization are the "bells and whistles" [77:26]. The assignment asks for speed, and parallel if you like [77:37][77:42].

</details>

## 五、词表大小与序列长度的权衡

讲者只量化了曲线的一侧：槽位越多，"our compression ratio is getting better as we make room for more vocabulary items"，索引序列就越短 [75:44][75:46][75:49]。三个可互相比较的锚点，同一件事的三个刻度：

- 字节级：词表 256 项，压缩率 1 [67:59][68:36]。
- 字符级：词表覆盖全部 code point，压缩率 1.5 [65:32][66:53]。
- GPT-2 的 BPE：压缩率 1.6 [64:53][64:56]。

同一段英文，按字节切比按 GPT-2 的 BPE 切多出约 60% 的 token。这个换算是直接的（1.6 / 1.0），只是讲者没做这个除法，两个数字都是他给的。代价那一侧，本讲只有一句原则：给每个 code point 均匀分配一个槽位是对词表预算的浪费，因为字符频率差得远 [66:19][66:27][66:30]。词表变大对 embedding 和输出层参数量的影响，他没展开——没给 vocab size，没给 d_model，也没给这两层占参数的比重（讲者未展开）。所以这一节只能给方向：更大的词表换更短的序列，代价在别处，具体多少按模型维度自己算。方向性结论他给得明确：词表怎么分配应由语料统计决定 [78:08][78:10][78:13]，而不是由人预先规定"按字符切"或"按词切"。这也是 BPE 相对前三种粒度的唯一优势来源——它不是一种切法，而是一个在语料上拟合切法的过程。约束条件是算力：这门课处在数据多、算力少的区间 [56:26][56:33]，压缩率因此不是审美问题，而是"同一份字节要花多少 token 的算力"。

<details markdown="1">
<summary>English</summary>

Only one side is quantified: more slots means "our compression ratio is getting better as we make room for more vocabulary items", and the sequence gets shorter [75:44][75:46][75:49]. Three anchors on the same scale: byte-level, 256 entries and ratio 1 [67:59][68:36]; character-level, every code point and ratio 1.5 [65:32][66:53]; GPT-2's BPE, ratio 1.6 [64:53][64:56]. So the same English text costs about 60% more tokens under a byte split than under GPT-2's BPE — the arithmetic is direct (1.6 / 1.0), though the speaker never divides; both numbers are his.

On the cost side the lecture offers one principle: one slot per code point wastes the vocabulary budget, because frequencies differ by orders of magnitude [66:19][66:27][66:30]. What a larger vocabulary does to embedding and output-layer parameters is not covered — no vocab size, no d_model, no share of parameters (not discussed). The direction is all this section can give: a bigger vocabulary buys shorter sequences, and the cost lands elsewhere, at a size you compute from the model dimensions. The directional conclusion is explicit: allocation should be decided by corpus statistics [78:08][78:10][78:13], not by a human rule. That is BPE's only real advantage over the other granularities — not a splitting rule but a procedure that fits one to the corpus. The binding constraint is compute: lots of data, little compute [56:26][56:33], so compression is not aesthetic but "how much token-compute does this pile of bytes cost".

</details>

## 六、tokenization 影响下游的东西

**空格。** 空格算进 token，与经典 NLP 不同，那里空格直接消失 [62:04][62:08]，约定俗成放在 token 前面 [62:23]。所以 `hello` 和 ` hello` 是两个完全不同的 token [62:27]，讲者承认这会让人不舒服，而且"it can cause problems" [62:32][62:40]。这不是 BPE 事后补的规则：pre-tokenizer 就把空格放到了前面，是算法的一部分 [63:09][63:12]。

**数字与语言。** 数字被切成若干片 [63:32][63:39]，从左到右，明确不按千分位、不按任何语义分组 [63:43]；这会让算术、比较、日期解析变难，他没展开（讲者未展开）。训练数据里有别的语言 [48:05]，数据也决定能力：多语言数据才有 multilingual capabilities，代码数据才有代码能力 [45:24][45:27]。但"同一句话在不同语言或代码里占多少 token"这个对比，本讲没给（讲座未给），只能自己按第五节的比例量。

**算力、上下文与评估。** 序列长度直接进 attention 的二次项 [68:47]，字节级那一段的整个论证全靠这一条 [68:50]；上下文窗口在这 79 分钟里没出现（讲座未展开），能引的只有"序列越长越贵"。评估侧，词级的 UNK 处理不当，perplexity 就是错的 [70:43]；而这门课的排行榜恰恰按 OpenWebText perplexity 排 [33:17][33:19]，所以榜上的数字是在某个 tokenizer 下定义的。跨 tokenizer 比较 perplexity 他没讨论（讲座未给），但 UNK 那段已经把风险说清楚了。概括一句：tokenizer 不是预处理，它把"字节"翻译成"模型的计算单位"，之后每个数字——序列长度、attention 成本、perplexity、榜上名次——都建立在这个翻译之上。在数据多、算力少的区间里，过滤和 tokenization 都是为了不把算力浪费在坏数据或过长的序列上 [56:26][56:43][56:45]。

<details markdown="1">
<summary>English</summary>

**Spaces.** The space is part of the token, unlike classical NLP where it disappears [62:04][62:08], and by convention it precedes the token [62:23]. So `hello` and ` hello` are different tokens [62:27]; he admits it is squeamish and that "it can cause problems" [62:32][62:40]. It is not bolted on afterwards: the pre-tokenizer puts the space in front, so it is built into the algorithm [63:09][63:12].

**Numbers and languages.** Numbers are chopped into pieces [63:32][63:39], left to right, explicitly not grouped by thousands or semantics [63:43]; what it does to arithmetic or date parsing is not discussed (not covered). The training data contains other languages [48:05], and data determines capability: multilingual data for multilingual behaviour, code data for code behaviour [45:24][45:27]. How many tokens the same sentence costs across languages or code is not given (nothing in the talk); measure it with section five's ratios.

**Compute, context, evaluation.** Sequence length enters attention's quadratic term [68:47], and the whole byte-level argument rests on it [68:50]; the context window never appears in these 79 minutes (not discussed), leaving only "longer sequences cost more". On evaluation, mishandled UNK at word level makes perplexity wrong [70:43], and the leaderboard ranks OpenWebText perplexity [33:17][33:19], so the number is defined relative to a tokenizer. Comparing perplexity across tokenizers is not discussed (not given), but the UNK passage names the risk. In one line: the tokenizer is not preprocessing. It translates bytes into the model's unit of computation, and every number afterwards — sequence length, attention cost, perplexity, leaderboard rank — rests on that translation. With much data and little compute, filtering and tokenization both exist to avoid spending compute on bad data or over-long sequences [56:26][56:43][56:45].

</details>

## 七、这一讲能带走的工程直觉：你会想监控什么

压成可测量的量，都是 tokenizer 这一层就能拿到、而且直接进训练预算的：

- **压缩率（bytes/token）**：字节数除以 token 数 [64:44][64:48]，GPT-2 的参考值 1.6 [64:53]。反过来的 tokens/char 更贴近"每个字符花多少算力"。
- **序列长度分布**：p50 和 p99 都要看；均值掩盖长尾，而成本是二次的 [68:47]。
- **词表大小与 merge 数**：词表大小是整数取值范围 [61:16]，merge 数是训练时的超参，演示里是 3 [73:56]。
- **round-trip 率**：encode 后 decode 必须还原，他自己就是这么自检的 [64:33][64:36]；可逆性是设计前提而不是测试项 [62:14]。
- **replay 成本**：只 replay 相关的 merge，不遍历整张表 [77:17][77:19]；能并行再并行 [77:42]。
- **pre-tokenizer 的行为**：空格、数字、特殊 token 在预处理阶段就定了 [63:09][77:26]，这层错了，后面的统计全错。
- **UNK 比例**：词级的这条指标会直接污染 perplexity [70:39][70:43]。

讲者没给 tokenizer 的吞吐（tokens/s）或常驻内存数字（讲座未给）。他只说朴素实现慢、作业要求做快、可以并行 [77:15][77:37]，所以这一层的性能基线只能自己测。

<details markdown="1">
<summary>English</summary>

As measurable quantities, all available at the tokenizer layer and all entering the training budget:

- **Compression ratio (bytes/token)**: bytes over tokens [64:44][64:48], GPT-2's reference 1.6 [64:53]; the inverse, tokens per character, is closer to "compute per character".
- **Sequence length distribution**: p50 and p99; the mean hides the tail and cost is quadratic [68:47].
- **Vocabulary size and merge count**: vocabulary size is the integer range [61:16]; merge count is a hyperparameter, 3 in the demo [73:56].
- **Round-trip rate**: encode then decode must return the original, which is his own check [64:33][64:36]; reversibility is a premise, not a test [62:14].
- **Replay cost**: replay only the relevant merges [77:17][77:19], parallelise if you can [77:42].
- **Pre-tokenizer behaviour**: spaces, numbers, special tokens are fixed at preprocessing [63:09][77:26]; if that layer is wrong, every statistic is wrong.
- **UNK rate**: at word level this metric corrupts perplexity directly [70:39][70:43].

He gives no throughput (tokens/s) or resident-memory numbers for the tokenizer (nothing in the talk). He only says the naive version is slow, the assignment asks for speed, and parallelising is allowed [77:15][77:37], so the baseline is yours to measure.

</details>

## 八、要做什么

| 想干什么 | 具体动作 | 看什么指标 |
| --- | --- | --- |
| 判断现有 tokenizer 值不值得换 | 在目标语料上量压缩率，和 1.6 的 GPT-2 基线比 [64:53] | bytes/token、tokens/char、序列长度 p50/p99 |
| 自己实现一遍 BPE | 字符串先变字节；训练时数相邻对、按顺序存 merges；encode 时按发生顺序 replay [72:46][76:51] | merge 表大小、切分是否与训练时一致 |
| 让 encode 变快 | 只 replay 相关的 merge，不遍历全表；可以并行 [77:19][77:42] | encode 每秒 token 数、单文档耗时、峰值内存 |
| 检查预处理 | 看 pre-tokenizer 正则怎么处理空格和数字 [69:40][63:32] | 同一语义字符串的 token 数、数字被切成的段数 |
| 固定 tokenizer 再训 | 词表大小与 merge 数写进配置，训练与推理用同一份 [61:16] | vocab size、UNK 数（词级） |
| 估训练数据量 | 用 20 tokens/参数 把参数量换成 token 数，1.4B → 28B [42:31][42:37] | 计划 token 数 / 算力预算 |
| 让评估可比 | perplexity 计算里显式处理 UNK，并记录用的是哪个 tokenizer [70:43][33:17] | 同 tokenizer 下的 perplexity、UNK 比例 |

<details markdown="1">
<summary>English</summary>

| Goal | Action | Metric |
| --- | --- | --- |
| Decide whether to replace the tokenizer | Measure the ratio on your corpus against the 1.6 baseline [64:53] | bytes/token, tokens/char, length p50/p99 |
| Implement BPE once | Bytes first; count pairs, store merges in order; replay in order at encode [72:46][76:51] | merge table size, split matches training |
| Make encode fast | Replay only relevant merges; parallelise [77:19][77:42] | tokens per second, per-document time, peak memory |
| Check preprocessing | Read how the pre-tokenizer handles spaces and numbers [69:40][63:32] | tokens per meaning, pieces per number |
| Freeze the tokenizer | Vocabulary size and merge count in config; same file for training and inference [61:16] | vocab size, UNK count (word level) |
| Size the data | 20 tokens per parameter: 1.4B → 28B [42:31][42:37] | planned tokens vs compute budget |
| Keep evaluation comparable | Handle UNK explicitly, record the tokenizer [70:43][33:17] | perplexity under one tokenizer, UNK rate |

</details>

## 参考

- [Lecture 1: Overview and Tokenization](https://www.youtube.com/watch?v=SQ3fZ1sAqXI)，Stanford CS336: Language Modeling from Scratch，Spring 2025。Percy Liang 与 Tatsunori Hashimoto 合授，本讲由 Percy Liang 讲。关键段落：[27:43]–[56:59] 五个 unit 与效率主线，[60:28]–[78:30] tokenization。
- 课程网站与作业材料全部在线，讲者课上就是这么说的 [20:30][22:58]。
- 完整播放列表：<https://www.youtube.com/playlist?list=PLoROMvodv4rOY23Y0BoGoBGgQ1zmU_MT_>
- 字幕为人工英文轨（有标点与断句），引用一律以 `[分:秒]` 为准，回看录像即可核对。

<details markdown="1">
<summary>English</summary>

- [Lecture 1: Overview and Tokenization](https://www.youtube.com/watch?v=SQ3fZ1sAqXI), Stanford CS336: Language Modeling from Scratch, Spring 2025. Co-taught by Percy Liang and Tatsunori Hashimoto; this lecture by Percy Liang. Key stretches: [27:43]–[56:59] for the five units, [60:28]–[78:30] for tokenization.
- The course site and assignments are online, as stated in class [20:30][22:58].
- Full playlist: <https://www.youtube.com/playlist?list=PLoROMvodv4rOY23Y0BoGoBGgQ1zmU_MT_>
- The captions are a human-authored English track; citations use `[mm:ss]` and can be checked against the recording.

</details>