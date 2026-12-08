---
title: "CS312 第一讲：把深度学习当成可以预测的工程问题"
date: 2026-12-06 22:30:00 +0800
categories: [ai-foundations, methodology]
tags: [ai, deep-learning, llm, scaling-laws, optimization, cs312]
description: >-
  Stanford CS312 的第一讲把深度学习当黑箱：数据、架构、目标、优化器四个旋钮进去，loss 曲线和
  内部指标出来，整门课只训练一件事——事前预测输出。默认值给得很硬：30M 参数、600M token、
  单卡 10 分钟、学习率 3e-3、终值 2.93；改架构必须先重扫学习率，否则结论会反过来。
---

> 本栏目第 1 篇 · 素材：[Deep Learning by Prediction](https://www.youtube.com/watch?v=JLcCYvUawsM)，Stanford CS312 Lecture 1，2026-11-23。
> 专栏导航：[AI 与深度学习](/learning/ai/)。
> 字幕由 YouTube 自动生成，术语与人名会有识别错误；引用一律以时间戳为准。

这门课的主张只有一句：先别急着解释深度学习为什么有效，先练习预测一次实验会得到什么。讲者说这是 Stanford 唯一的炼金课 [0:05]，而他的做法不是给炼金术补一套理论，是把"预测"本身当成可以练的技能。对写后端和系统代码的人，这一讲的价值在于它把训练写成了一条流水线：几个配置项进去，两个可观测量出来。

下面是按这条流水线拆的读法。所有技术结论都标了字幕时间戳；字幕没有讲到的机制，文中直接写"字幕没有"，不替讲者补（"Tatsuo" 是 Tatsunori Hashimoto 的口头简称，他自己就这么叫 [0:56]）。

## TL;DR

- 这门课自称 Stanford 唯一的炼金课 [0:05]，但不教理论：不讲 bias-variance、不讲收敛证明、不背论文现象，只做一件事——看实验、预测结果 [8:48][9:41]。
- 一次预训练是四个旋钮进、两个量出：数据 / 架构 / 目标 / 优化器 → loss 曲线 + 内部指标（activations、gradient norms）[41:57][13:57]。
- 默认实验台的预算是可手算的：30M 参数、600M token、单卡约 10 分钟、0.5–1 美元一次，一次作业要跑几百次 [43:36][43:56]。
- 学习率是第一个探针：默认 3e-3，扫一遍最优也在 3e-3 附近，终值 2.93 [49:26][49:31]。架构一改这个最优值就移动——去掉 pre-norm 要把学习率降到 1/3 才训得动 [65:53]。
- 架构结论必须先固定学习率再比：去掉 residual 什么都不训练 [66:21]，去掉 attention 比去掉 MLP 更伤 [55:23]；但把 residual 改成"前一层 + 前两层按 1/2 混合"，loss 差小于 0.01，等于没差 [66:44]。
- 可预测性来自 loss 这个量本身：它在 held-out 数据上算、噪声低、能跨算力外推，所以小实验的结论有机会活到大模型上 [38:32][38:58]。

<details markdown="1">
<summary>English</summary>

The course has one thesis: stop explaining why deep learning works and start predicting what an experiment will produce. The instructor calls it the only alchemy class at Stanford [0:05] and treats prediction as a trainable skill rather than bolting theory onto alchemy. For an engineer the framing is a pipeline: a few configuration knobs in, two observables out. Every claim below carries a caption timestamp; the captions are auto-generated and mangle names ("Tatsuo" is Tatsunori Hashimoto's own shorthand for himself [0:56]), and where the lecture does not cover a mechanism this article says so.

- The course is self-described alchemy [0:05] but teaches no theory: no bias-variance, no convergence proofs, no memorised phenomena — only experiments and predictions [8:48][9:41].
- One pre-training run is four knobs in, two quantities out: data / architecture / objective / optimiser → loss curve plus internal metrics such as activations and gradient norms [41:57][13:57].
- The default test bed is cheap enough to budget by hand: 30M parameters, 600M tokens, about 10 minutes on one GPU, $0.50–1 per run, hundreds of runs per assignment [43:36][43:56].
- The learning rate is the first probe: default 3e-3, the optimum sits near 3e-3, final loss 2.93 [49:26]. Change the architecture and the optimum moves — without pre-norm the model needs one third the learning rate to train at all [65:53].
- Architecture comparisons are only valid after re-sweeping the learning rate: removing residuals stops training [66:21], removing attention hurts far more than removing the MLP [55:23], yet mixing the previous two layers' hidden states at a 1/2 ratio changes loss by less than 0.01 [66:44].
- Predictability comes from the loss itself: held-out, low noise, extrapolable across compute, so small-scale findings can survive at scale [38:32][38:58].

</details>

## 一、这门课到底在教什么：把"调参像炼金"变成可预测

开场第一句是自嘲："Welcome to the only alchemy class at Stanford" [0:05]，接着是 "teaching deep learning alchemy" [0:15]。这个词不是随口说的。2017 年 Ali Rahimi 在 NeurIPS 拿 Test of Time Award 时讲，深度学习很好用，但整个领域像炼金——试一堆随机的东西，把有效的拼起来，呼吁走出炼金 [7:05]。三年后 Shazeer 那篇提出 GLU 的论文（就是现在语言模型里几乎处处都在用的门控线性单元 [7:50]）结尾写：我们无法解释架构为什么有效，我们把成功归因于神的恩慈 [8:01]。讲者的判断是 2026 年也没好多少 [8:13]。所以他明确不教什么：不讲经典理论（bias-variance、梯度下降收敛证明、泛化理论）[8:48]；不拿一堆论文现象当教材，因为现象很脆，换个设置就复现不出来，背下来等于对论文过拟合 [9:02]；也不做 project-based learning，理由是"现在是 2026 年，有 Claude Code"，那样做的话在学的是 Anthropic 的实例 [9:25]。

替代方案是 prediction quiz [9:41]：每道题附一个能直接 apply 到作业代码上的 diff [11:27]，你先预测 loss 会更好还是更差、内部指标会怎么动 [10:57][14:01]。讲者自己也不确定这是不是最好的教法，只说是个有意思的尝试 [10:22]。

为什么预测值得当主线：在没有理论之前，预测就是做科学的方法——开普勒的椭圆轨道赢在能更准地预测日食、而且不需要本轮 [12:04][12:10]。收益也很具体：能事前判断就不用烧算力。讲者列的现实判断是"这次训练稳不稳""放大 10 倍之后橙色是不是还输给蓝色""2.928 这个 loss 对这个 benchmark 合不合理" [24:50]，判断错了就是白烧 flops [25:11]。

边界同样明确：完整流水线是任务 → 收数据 → 训练 → 评测 → 部署 [34:32]，这门课只做训练，其它环节冻结，"80% 我们不做" [35:26]。它也不教工程实现——讲者的原话是实现功能和画图代码可以让模型去写，你的时间应该花在设计哪个实验、怎么可视化、为什么 [56:08]。

<details markdown="1">
<summary>English</summary>

The first line is a joke that is also the thesis: "Welcome to the only alchemy class at Stanford" [0:05], then "teaching deep learning alchemy" [0:15]. The word is earned: in 2017 Ali Rahimi argued at NeurIPS that deep learning works but the field behaves like alchemy, and called for moving past it [7:05]; three years later the GLU paper (the gated linear unit now used almost everywhere in language models [7:50]) closes by saying the authors offer no explanation for why architectures work and attribute their success to divine benevolence [8:01]. The verdict for 2026 is that little has changed [8:13]. So the course teaches no classical theory — bias-variance, convergence proofs, generalisation [8:48] — no catalogue of brittle phenomena that you memorise and thus overfit to [9:02], and no project-based learning: with Claude Code, the entity doing the learning would be Anthropic's instances [9:25].

The replacement is the prediction quiz [9:41]: each question ships a diff you could apply to your assignment code [11:27], and you first predict whether loss gets better or worse and how the internal metrics move [10:57][14:01]. The instructor does not claim this is the best pedagogy, only an interesting attempt [10:22]. Prediction is how science works before theory exists — Kepler's ellipses won by predicting eclipses better without epicycles [12:04][12:10] — and the payoff here is compute: is this run stable, will orange still lose to blue at 10x, is 2.928 a reasonable loss here [24:50], and getting it wrong burns flops [25:11].

The boundary is explicit. The pipeline is task → data → training → evaluation → deployment [34:32], and the course does only training, "we're not going to do 80% of this" [35:26]. It does not teach the engineering either: have a model write the feature and plotting code, and spend your time on which experiment, how to visualise it, and why [56:08].

</details>

## 二、一次训练到底在算什么

Suhas 给的图是这样的：模型是一堆权重，数据决定输入，架构决定输入怎么变成预测，目标函数决定预测差多远，优化决定这个差值怎么改权重 [41:57]-[42:24]。他管这叫四根柱子 [42:26]。注意这四项里没有"模型"——权重是被这四个东西推动的状态，不是能拧的旋钮。对写代码的人这一点很重要：recipe 是配置，权重是内存里的结果。

**数据。** DCLM 的互联网文本，先 tokenize 成 4096 个可能值，再把所有文档拼起来切成 1024 token 的序列 [47:37][48:00]。本课基本冻结它 [48:13]。动它会改变"要模仿的分布"，loss 的绝对值立刻不可比，所以这不是一个能随便拧的旋钮。

**架构。** Llama 派生的 8 层 [45:19][45:22]。每个 token 先 embed 成向量；每层做三件事——attention 在 token 之间混信息、MLP 逐 token 做非线性计算、residual 和 normalization 保证信号稳定传下去 [45:37][45:48]；最后一层 unembedding 出下一个 token 的分布 [45:58]。动它改变信号路径的长度和宽度，以及每步的 FLOPs。

**目标（损失）。** 自回归似然：整句概率拆成每个 token 在前缀条件下的概率，误差用 cross-entropy 量 [44:17][44:39]。动它改变"好"的定义——这是唯一一个能把"模型在优化什么"整个换掉的旋钮。

**优化。** 算梯度、沿负梯度走一步；实际用的是比这更复杂的 optimizer，batch 64，学习率先 warmup 再线性衰减 [46:45][47:01][47:27]。动它不改变"好"的定义，只改变能不能走到、走多快。

一句话：架构决定信号怎么流，损失定义"好"是什么，优化器决定怎么走过去，数据决定你在对谁好。这套东西的默认值也是可复现的：30M 参数、600M token、单卡约 10 分钟、一次 0.5 到 1 美元 [43:36][43:43]，所有实验都从这个 default run 分叉 [43:10]。

<details markdown="1">
<summary>English</summary>

The diagram Suhas draws: the model is a set of weights; data fixes the inputs; architecture turns inputs into a prediction; the objective measures how far off the prediction is; optimisation turns that error into a weight update [41:57]-[42:24]. He calls these the four pillars [42:26]. Note that "the model" is not one of them — the weights are the state those four things push around, not a knob. For a programmer that is the useful reading: the recipe is configuration, the weights are memory.

**Data.** DCLM internet text, tokenised into 4,096 possible values, all documents concatenated and cut into 1,024-token sequences [47:37][48:00]. The course freezes it [48:13]. Change it and the distribution being imitated changes, which makes absolute loss values incomparable — not a knob to twist casually.

**Architecture.** Llama-derived, eight layers [45:19][45:22]. Each token is embedded into a vector; each layer does three things — attention mixes information across tokens, the MLP does per-token non-linear computation, residual connections and normalisation keep the signal stable [45:37][45:48]; a final unembedding produces the next-token distribution [45:58]. Changing it changes the length and width of the signal path, and the FLOPs per step.

**Objective (loss) and optimisation.** Autoregressive likelihood decomposes the sequence probability into per-token probabilities conditioned on the prefix, scored with cross-entropy [44:17][44:39]; changing the objective replaces what "good" means. Optimisation computes the gradient and steps against it, with a slightly more sophisticated optimiser, batch 64, and a learning rate warmed up then linearly decayed [46:45][47:01][47:27]; it does not change what "good" means, only whether and how fast you get there.

One sentence: architecture decides how the signal flows, the loss defines what "good" is, the optimiser decides how to walk there, and the data decides who you are being good to. The defaults are reproducible: 30M parameters, 600M tokens, about 10 minutes on one GPU, $0.50–1 per run [43:36][43:43], and every experiment branches off this default run [43:10].

</details>

## 三、损失函数不是抽象评分

预训练的目标一句话说完：给一个数据分布（比如互联网文本），训练模型去模仿它；模仿的方式是对任意序列给一个 likelihood，希望数据里的序列高、不在数据里的低 [36:23][36:41]。工程上怎么算这个 likelihood：自回归分解——整句的 likelihood 拆成每个 token 在前缀条件下的 likelihood [44:17]，取负对数就是 cross-entropy；对真实样本算 `-log p_model(x)`，越低越好 [44:39][44:52]。所以 loss 不是"打分"，它是模型给真实数据的概率的负对数——2.93 的意思是平均每个 token 上，模型给正确答案分配的概率对应 2.93 的负对数 [45:04]。

背景补充（讲座没说，但能帮你校准尺度）：cross-entropy 用自然对数时单位是 nats，2.93 nats/token 约等于 4.2 bits/token；在 4096 词表上均匀猜是 12 bits。也就是说 2.93 远好于瞎猜，但远没有接近确定。这只是单位换算，不是讲座的结论。

为什么这个量值得当唯一的观测目标，讲者给了三条：

1. 它在 held-out 数据上算，叫 validation loss，噪声很低 [38:15][38:32]——低噪声意味着小实验之间的差异不是噪声。
2. 它对下游能力有预测力：讲者说这个指标"非常能预测预训练模型那些神奇性质" [38:26]。
3. 它能外推：scaling laws 就是在小算力上测、往大算力外推 [38:58]。

一个最小的训练循环（最小示例，不是讲座原文）。它只做两件事：把输入错一位当标签，把 per-token 的 cross-entropy 平均成一个数。故意不含 attention，因为这里要看的是循环的形状：

```python
import torch
from torch import nn

# 只有 embedding + 线性头，故意不含 attention；要看的是循环形状
model = nn.Sequential(nn.Embedding(4096, 128), nn.Linear(128, 4096))
opt = torch.optim.AdamW(model.parameters(), lr=3e-3)   # 讲座的默认学习率
tokens = torch.randint(0, 4096, (64, 1024))            # batch=64，序列长 1024
for _ in range(9_155):                                 # 600M / (64 * 1024)
    logits = model(tokens[:, :-1])                     # 用前 1023 个 token
    loss = nn.functional.cross_entropy(logits.reshape(-1, 4096), tokens[:, 1:].reshape(-1))
    opt.zero_grad(set_to_none=True)
    loss.backward()
    opt.step()
```

一个诚实的限制：讲者说 loss 低噪，但没给任何方差数字（字幕没有）。所以"两个 run 差 0.02 算不算真差异"这类问题，本讲回答不了。

<details markdown="1">
<summary>English</summary>

Pre-training in one sentence: given a data distribution such as internet text, train a model to imitate it by assigning a likelihood to any sequence, high for data and low for non-data [36:23][36:41]. The likelihood is computed autoregressively: the sequence splits into per-token likelihoods conditioned on the prefix [44:17], the negative log of that is cross-entropy, `-log p_model(x)` on real samples [44:39][44:52]. So the loss is not a score — it is the negative log probability the model assigns to real data; 2.93 means the average token receives a probability whose negative log is 2.93 [45:04].

Background, not from the lecture, to calibrate the number: cross-entropy in natural logarithms is measured in nats, and 2.93 nats/token is about 4.2 bits/token, against 12 bits for guessing uniformly over 4,096 tokens. So 2.93 is far better than guessing and far from certain. That is unit conversion, not a claim from the talk. Why this quantity can serve as the only target, in the instructor's three reasons:

1. It is computed on held-out data as validation loss, and it is low noise [38:15][38:32] — differences between small runs are not noise.
2. It predicts downstream ability: the metric is "very predictive of all the magical properties" of a pre-trained model [38:26].
3. It extrapolates: scaling laws mean measuring at small compute and projecting to large compute [38:58].

A minimal training loop (a minimal example, not the lecture's code). It does two things only: shift the input by one to form labels, and average per-token cross-entropy into one number. No attention on purpose, because the shape of the loop is the point:

```python
import torch
from torch import nn

# embedding plus a linear head, no attention on purpose; the loop is the point
model = nn.Sequential(nn.Embedding(4096, 128), nn.Linear(128, 4096))
opt = torch.optim.AdamW(model.parameters(), lr=3e-3)   # the lecture's default learning rate
tokens = torch.randint(0, 4096, (64, 1024))            # batch=64, sequence length 1024
for _ in range(9_155):                                 # 600M / (64 * 1024)
    logits = model(tokens[:, :-1])                     # predict from the first 1023 tokens
    loss = nn.functional.cross_entropy(logits.reshape(-1, 4096), tokens[:, 1:].reshape(-1))
    opt.zero_grad(set_to_none=True)
    loss.backward()
    opt.step()
```

An honest limit: the instructor calls the loss low-noise but gives no variance figures (the captions have none), so "is a 0.02 gap between two runs real" is not answered by this lecture.

</details>

## 四、学习率与 batch size：先看这两个旋钮

Batch 在这里只出现一次：每次取 64 个样本估计梯度 [47:01]。这是本讲给的全部 batch 信息——没有讲 batch size 如何影响最优学习率，也没有讲梯度累积。有学生问"这些结论怎么迁移到更大的模型、更大的 batch"，讲者的回答是"等第二次作业" [50:43]。

学习率的信息密度高得多。默认 3e-3 [48:42]，schedule 是先快速升上去、再线性衰减 [47:27]。在这个设置上扫一遍，约一万步，最优学习率就在 3e-3 附近，最终 loss 2.93 [49:01][49:26][49:31]。讲者说这些数字现在看着随意，等你跑过几百个 run，"2.91 是个好 run"会变成直觉 [49:34]。真正可迁移的不是 3e-3，而是"最优学习率是规模的函数"：把 8 层换成 12 层、24 层，各自重扫一遍，再把最优学习率对层数画出来 [51:00][51:10]——这是从"这个设置的最优值"升级到"一个关系"的最小步骤。

稳定性这一侧，讲者给了一个干净的对照：去掉 pre-norm 的模型在默认学习率下根本不训练，把学习率降到三分之一就和别的架构差不多 [65:53]；它并不是"更差的架构"，而是"能容忍的学习率区间更窄" [66:13]。这是全文最实用的判断之一：一个架构输给另一个，先确认它是不是只是没扫学习率。

发散长什么样：学习率太大时参数会到处乱跳，最后靠 schedule 把学习率降下来才落进盆地 [5:55][6:22]。讲者也承认有解释不了的现象：有学生指出高学习率叠加高噪声时两列的顺序翻转，讲者的回答是"我可以想象是高学习率对高噪声更不稳定，但我不知道答案" [58:46][58:52]。所以顺序是：先扫学习率，再比架构；先确认"能训练"，再谈"更好"。

<details markdown="1">
<summary>English</summary>

Batch size appears exactly once: 64 samples estimate each gradient [47:01]. That is all this lecture gives — no discussion of how batch size shifts the optimal learning rate, no gradient accumulation; asked how these findings transfer to larger models and batches, the instructor says wait for assignment two [50:43]. The learning rate carries far more signal. Default 3e-3 [48:42], warmed up quickly then linearly decayed [47:27]; sweeping it over roughly ten thousand steps puts the optimum near 3e-3 with a final loss of 2.93 [49:01][49:26], and after a few hundred runs "2.91 is a good run" becomes intuition [49:34]. What transfers is not 3e-3 but the statement that the optimal learning rate is a function of scale: rerun the sweep at 12 and 24 layers and plot the optimum against depth [51:00][51:10].

On stability there is a clean control: a model without pre-norm does not train at all at the default learning rate, and at one third the learning rate it is roughly on par with the others [65:53]. It is not a worse architecture, it is one with a narrower tolerance band [66:13]. That yields one of the most useful rules here: before declaring that architecture A loses to B, check whether A's learning rate was swept.

Divergence looks like this: too large a learning rate makes the parameters jump around, and only the schedule's decay drops them into the basin [5:55][6:22]. The instructor also admits an unexplained observation — a student notices that with a high learning rate plus high noise the ordering of two columns flips — and answers "I can imagine the higher learning rate is less stable with high noise, but I don't know the answer" [58:46][58:52]. So the order is: sweep the learning rate first, compare architectures second; establish that it trains, then argue about better.

</details>

## 五、怎么"看见"训练内部

这门课要你预测两样东西，不是一样：与 loss 有关的（更好还是更差），以及内部指标 [14:01]。讲者举的内部指标是 activations 和 gradient norms [13:57]，理由是"往盒子里瞄一眼"，才能推理盒子里发生了什么 [14:19]。具体到一次实验：当 residual 上加噪的结果反常时，讲者给的 follow-up 是 track hidden states，看加噪之后 hidden state 长什么样 [59:13]——这就是"看到一个解释不了的结果 → 加一个观测量 → 再跑一次"的完整循环。

这些量各自回答什么问题，按"它能区分哪两个假设"记：

- activations / hidden states：信号到第 k 层还剩多少、有没有被 normalization 压平或放大。回答"信号传不传得下去"。
- gradient norms：反向传回来的梯度有多大。回答"这一层还在不在学"。
- loss 曲线本身：回答"在学，但多快、什么时候平"。

背景补充（本讲没有讲，不要当成讲座结论）：gradient noise scale 回答"梯度估计里信号和噪声的比例，batch 该不该加大"；attention map 回答"这个 token 从哪里取信息"；residual stream 回答"各层往同一条加法总线上写了什么"。这三个都是标准工具，但这一讲没有给任何图或数值，字幕里连这几个词都没出现。

判据只有一条：一个观测量有用，当且仅当它能让你区分两个原本分不清的假设。否则它只是一张好看的图——讲者恰好说过，他见过太多"图很漂亮、换个设置就没了"的现象 [9:02]。

<details markdown="1">
<summary>English</summary>

The course asks you to predict two things, not one: something about loss (better or worse) and something about internal metrics [14:01]. The internal metrics named are activations and gradient norms [13:57], justified as "peeking inside the box" so you can reason about what happens in there [14:19]. In practice, when the noisy-residual result looks strange, the follow-up is to track the hidden states and see what they look like once noise is added [59:13] — the whole loop of an unexplained result, one more observable, another run.

- activations / hidden states: how much signal survives to layer k, and whether normalisation flattened or amplified it. Answers "does the signal propagate".
- gradient norms: how large the backward gradients are. Answers "is this layer still learning".
- the loss curve itself: answers "it is learning, but how fast and when does it flatten".

Background, not covered here and not to be attributed to the lecture: gradient noise scale answers "what is the signal-to-noise ratio of the gradient estimate, should the batch grow"; an attention map answers "where does this token read from"; the residual stream answers "what are the layers writing onto one additive bus". All three are standard tools, but this lecture shows no plot, no number, and the captions never use the terms.

One criterion: an observable is useful if and only if it separates two hypotheses you could not tell apart. Otherwise it is a nice picture — and the instructor has already said he has seen too many beautiful phenomena that vanish when the setting changes [9:02].

</details>

## 六、架构选择的实验设计

第一层是消融，一次只去掉一个组件，其余全用默认 [54:51]。baseline 是那条 2.93 的曲线 [58:03]；去掉 pre-norm、residual、MLP、attention、positional embedding 各跑一次 [54:51]。结果：baseline 最好；attention 比 MLP 重要得多，residual 特别重要 [55:23]；去掉 residual 是"什么都不训练" [66:21]。

第二层是敏感度，不是"去掉"，而是"扰动"。residual 每次乘一个常数 0.5 或 2.0；往 residual 里注入两个不同标准差的高斯噪声；每个配置再跑两个学习率 [57:06]-[57:29]。结果全部输给 2.93 [58:03]，但幅度差别很大：加噪只差 0.02 [66:52]，而"碰 residual"整体是危险区 [61:59]。

第三层是一个看起来更激进的改动：residual 同时取前一层和两层前，按 1/2 混合 [66:41]。答案是不影响，loss 差小于 0.01 [66:44]。这正是第 11 分钟那道 quiz 题 [10:57]——它在第 66 分钟被回答，中间隔着一整节课的测量。

第四层是换掉一个"组件名字"：去掉位置编码。结论是也能训，因为 causal mask 本身就泄漏了位置信息 [68:08]，有一篇叫 NoPE 的论文专门讲这个 [68:03]。所以"这个组件必需"这类结论，往往只说明"你还没找到它的替代来源"。

四层放在一起，能得出一个可操作的判断：架构实验的价值不在"哪个组件重要"这张排名表，而在"这个排名在换学习率、换深度之后还成不成立"。排名是表上的一个数，关系才是模型。

<details markdown="1">
<summary>English</summary>

Layer one is ablation: remove one component at a time, keep the rest at the default [54:51]. The baseline is the 2.93 curve [58:03]; drop pre-norm, residuals, the MLP, attention and positional embeddings, one run each [54:51]. Result: the baseline wins, attention matters far more than the MLP, and residuals matter a lot [55:23]; without residuals nothing trains at all [66:21].

Layer two is sensitivity rather than removal. Multiply each residual by 0.5 or 2.0; inject Gaussian noise at two standard deviations; run every configuration at two learning rates [57:06]-[57:29]. Everything loses to 2.93 [58:03], but by very different margins: the noise costs only 0.02 [66:52], while touching the residual at all is risky territory [61:59]. Layer three looks more radical — take the hidden state from the previous layer and from two layers back and mix them at a 1/2 ratio [66:41] — and the answer is that it does not matter, the loss difference is under 0.01 [66:44]. That is the quiz question from minute 11 [10:57], answered at minute 66 after a lecture's worth of measurement. Layer four replaces a component's name: drop positional embeddings and it still trains, because the causal mask already leaks positional information [68:08], the point of a paper called NoPE [68:03]. So a claim that a component is necessary often only means its substitute has not been found yet.

Together: the value of an architecture experiment is not the ranking table of which component matters, but whether that ranking survives a change of learning rate or depth. The ranking is a number on the table; the relationship is the model.

</details>

## 七、对非 AI 工程师的意义

把这一讲翻译成系统性能工程的语言，几乎是逐条对应。

**先有基线，才有实验。** default run 是所有实验的分叉点，换任何一个旋钮都相对它比 [43:10]。这和你先钉一个 commit、跑一套 benchmark，再改 allocator 是同一件事。**一次只动一个旋钮。** 扫学习率时其它全部默认 [55:03]。但下面这条更关键。

**"控制变量"在这里会局部失效。** 改架构必须重扫学习率，否则 no pre-norm 会被判成"更差"，其实只是"容忍区间更窄" [65:53]。准确的说法不是"锁住所有变量"，而是"锁住不耦合的变量，对耦合的那个重扫"。

**相对量比绝对量稳。** residual 加噪只差 0.02、混合两层差小于 0.01 [66:52][66:44]，讲者的解释是只要 residual 的相对幅度对，混法本身不敏感 [67:08]。这和你盯 cache 命中率、每请求分配次数，而不是绝对毫秒数，是同一种直觉。

**测量先于调参。** 讲者把这个设置叫黑箱：不知道内部，也能用学习率这个"外部探针"测出好学习率长什么样 [50:02]。**实验预算是设计的一部分。** 一次 10 分钟、几百次 run 的预算，逼你决定"剩下 30 次 run 花在 residual 上，还是补 30 个学习率" [59:58][60:07]。

**可复现靠复位，不变量靠等价。** 每次预训练都从随机权重开始，所以实验可复现、可推理 [39:38]，代价是随机性本身成了噪声源（字幕没有展开）。课程大纲还把初始化的缩放和优化中的不变性放在同一组主题 [15:27]：优化器对参数整体缩放应给出等价结果，这类不变量是判断实现对不对最便宜的手段——和你验证"换个单位结果不变"是同一种测试。

<details markdown="1">
<summary>English</summary>

Translated into performance engineering, the lecture maps almost item by item. **A baseline before an experiment.** The default run is the fork point; every knob change is compared against it [43:10]. Same as pinning a commit and a benchmark suite before touching an allocator. **One knob at a time.** Learning-rate sweeps hold everything else at the default [55:03]. The next point matters more.

**Holding variables fixed fails locally.** Changing the architecture requires re-sweeping the learning rate, or no pre-norm gets judged "worse" when it is merely "narrower tolerance" [65:53]. The accurate rule is not "fix every variable" but "fix the uncoupled ones and re-sweep the coupled one".

**Relative quantities are more stable than absolute ones.** Noise in the residual costs 0.02, mixing two layers costs less than 0.01 [66:52][66:44], and the instructor's reading is that the relative magnitude of the residual is what matters, not the mixing scheme [67:08]. The same instinct as tracking cache hit rate and allocations per request rather than absolute milliseconds. **Measure before tuning.** The setting is a black box; without seeing inside, the learning rate still serves as an external probe that reveals what a good value looks like [50:02]. **Experiment budget is part of the design.** Ten minutes and a few hundred runs force the choice of whether the last 30 runs go to the residual or to 30 more learning rates [59:58][60:07].

**Reproducibility comes from resetting, invariance from equivalence.** Every pre-training run starts from random weights, which is what makes experiments reproducible and reason-able [39:38]; the price is that randomness becomes a noise source, which this lecture does not discuss (nothing in the captions). The syllabus also groups scaled initialisation with invariance in optimisation [15:27]: an optimiser should behave equivalently under a global rescaling of parameters, and such invariants are the cheapest correctness test — the same test as "change the unit, the result should not move".

</details>

## 八、要做什么

如果只想复现一个最小实验，顺序是：先让默认值跑出 2.93，再一个旋钮一个旋钮地动。下面每一行都对应前面某一节的机制。

| 想干什么 | 具体动作 | 看什么指标 |
| --- | --- | --- |
| 复现基线 | 8 层、30M 参数、600M token、batch 64、学习率 3e-3、warmup 后线性衰减 [43:36][47:27] | 约 9.2k 步（600M/(64×1024)）后的终值，应在 2.93 附近 [49:31] |
| 找这个设置的学习率 | 其它全默认，按 3 倍间距扫 5–6 个点 [59:49] | loss 对 lr 的曲线；先确认是单峰，再谈最优点 |
| 判断组件是否必需 | 一次去掉一个：pre-norm / residual / MLP / attention / 位置编码 [54:51] | 终值相对 2.93 的差；residual 缺失时看"是否完全不训练" [66:21] |
| 判断架构改动是否真的好 | 改完重扫学习率，再和 baseline 比 [65:53] | 扫过之后的最好值，而不是默认 lr 下的单点 |
| 判断差异是不是噪声 | 用已知尺度校准：加噪 0.02、混合两层小于 0.01 [66:52][66:44] | 差值和 0.01 比，不和"看起来更低"比 |
| 从单点升级到关系 | 8 / 12 / 24 层各扫一遍，画最优 lr 对深度 [51:00] | 曲线的形状，不是某一个点 |
| 控制预算 | 先算单次成本：10 分钟、约 1 美元 [43:43] | 每个问题分到几次 run；哪几次信息量最大 [59:58] |

两条判定线：一个架构结论只有在学习率扫过之后才算结论；一个现象只有在换一个设置之后还活着才算规律。两条都不满足时，最值的动作是把 baseline 和学习率曲线量出来，而不是继续换架构。

<details markdown="1">
<summary>English</summary>

To reproduce one minimal experiment: get the default to 2.93 first, then move one knob at a time. Every row maps to a mechanism above.

| Goal | Do this | Watch this |
| --- | --- | --- |
| Reproduce the baseline | 8 layers, 30M parameters, 600M tokens, batch 64, learning rate 3e-3, warmup then linear decay [43:36][47:27] | Final loss after ~9.2k steps (600M/(64×1024)), expected near 2.93 [49:31] |
| Find the learning rate for this setting | Hold everything else at the default, sweep 5–6 points at 3x spacing [59:49] | Loss versus lr; confirm it is single-peaked before naming an optimum |
| Test whether a component is needed | Remove one at a time: pre-norm / residual / MLP / attention / positional encoding [54:51] | Final loss against 2.93; for residuals, whether it trains at all [66:21] |
| Test whether an architecture change is really better | Re-sweep the learning rate, then compare with the baseline [65:53] | The best value after the sweep, not the single point at the default lr |
| Test whether a gap is noise | Calibrate against known scales: 0.02 for injected noise, under 0.01 for the mixed residual [66:52][66:44] | The gap against 0.01, not against "looks lower" |
| Turn a point into a relationship | Sweep at 8 / 12 / 24 layers and plot optimal lr against depth [51:00] | The shape of the curve, not one point |
| Control the budget | Price one run first: ten minutes, about a dollar [43:43] | Runs allocated per question; which runs are most informative [59:58] |

Two decision lines: an architecture claim is a claim only after the learning rate has been swept; a phenomenon is a regularity only after it survives a change of setting. When neither holds, the highest-value action is to measure the baseline and the learning-rate curve, not to try another architecture.

</details>

## 参考

- [Deep Learning by Prediction](https://www.youtube.com/watch?v=JLcCYvUawsM)，Stanford CS312 Lecture 1，Tatsunori Hashimoto 与 Suhas Kotha，Stanford Online，2026-11-23。关键数字：[49:31] 的 2.93，[66:44] 的"小于 0.01"。
- 课程：Stanford CS312，全课程播放列表 <https://www.youtube.com/playlist?list=PLXRTcAYPI4AU>。本讲是第 1 讲；它给了“最优学习率随深度变”的方法（换深度重扫、看最优值怎么变）[51:10]，但没有给具体关系；batch size 与规模的关系则被推到第二次作业 [50:43]。
- 字幕由 YouTube 自动生成，术语与人名可能有个别识别错误（例如 Tatsunori 被识别成 "Tatsuo" [0:56]）；引用以时间戳为准，回看录像即可核对。

<details markdown="1">
<summary>English</summary>

- [Deep Learning by Prediction](https://www.youtube.com/watch?v=JLcCYvUawsM), Stanford CS312 Lecture 1, Tatsunori Hashimoto and Suhas Kotha, Stanford Online, 2026-11-23. Key numbers: 2.93 at [49:31], "less than 0.01" at [66:44].
- Course: Stanford CS312; full playlist at <https://www.youtube.com/playlist?list=PLXRTcAYPI4AU>. This is lecture 1; it gives the method for "how the optimal learning rate changes with depth" (re-sweep at each depth, compare optima) [51:10] but not the resulting relationship, and pushes batch size versus scale to assignment two [50:43].
- The captions are YouTube auto-generated, so terms and names may be misrecognised (Tatsunori appears as "Tatsuo" [0:56]); the timestamps are there so you can check against the recording.

</details>