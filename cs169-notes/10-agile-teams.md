# 10 · 敏捷团队：两个人、一个分支、一件小事

**一句话：** 这一章把"团队怎么协作"拆成可执行的机制：两人份披萨的团队规模、Scrum 的三个角色与每日站会、用分支和 PR 把冲突挡在主线之外、用 CI 让"集成"每天发生一次，最后用五 R 管住 bug 的生命周期。

> 教材：[第 10 章 Agile Teams](https://cs169.org/fa26/assets/textbook/10-agile-teams.pdf)（ESaaS 2nd ed.）
> 课程模块：[Module 10](https://cs169.org/fa26/modules/10/)
> 专栏：[UC Berkeley CS169](/learning/cs169/)

## TL;DR

- 英雄程序员时代结束了：功能与质量的门槛让软件开发变成团队运动，团队输了，个人再强也没有意义。
- 团队规模的上限由沟通成本决定，而不是由任务量决定——这就是 two-pizza team 与 Brooks 定律的关系。
- 分支解决"同时改一个代码库"，PR 解决"合之前让别人看一眼"，CI 解决"合进来之后还是不是绿的"；三件事各管一段，缺一段就漏。
- 合并冲突的责任在开 PR 的人，不在主干维护者；rebase 换来线性历史，代价是重写历史，只在没人基于你的分支工作时才安全。
- 最容易犯的错是按技术栈分工（前端/后端/DBA）而不是按 feature 分工，前者会把架构知识锁死在个人身上。

## 1. 两人份披萨：规模先于流程

教材的判断很直接：能靠一个天才写出突破性软件的时代过去了。功能与质量的门槛一起抬升，于是"写得好"只是入场券，"能和别人一起把事做成"才是交付条件。所以项目的第一个动作不是选框架，而是组队。

团队多大？业界通行的说法是 two-pizza team——开会时两张披萨能喂饱的人数。教材访谈资深工程师后给出的典型区间是 4–9 人。这个数字不是玄学，它由 Brooks 定律反推出来：给一个已经延期的项目加人，只会让它更晚。原因有两条，一是新人要花时间了解项目，二是人越多，花在沟通上的时间越多，能写代码的时间反而越少。

Scrum 是目前最常见的组织方式，名字来自橄榄球里重新开球前的短会。它有三个角色：Team 负责交付；Scrum Lead 是团队与外部干扰之间的缓冲，负责让团队专注、执行规则（例如统一 coding standard）、清除障碍；Product Owner 代表客户的声音，给 user story 排优先级。这三个角色不是职位，教材建议按 sprint 轮换，尤其 Product Owner 应该每个迭代换人。

## 2. 站会与回顾：两种不同频率的反馈

站会（standup）每天同一时间、同一地点，15 分钟，站着开完。每个人只回答三个问题：

1. 昨天做完了什么？
2. 今天打算做什么？
3. 有什么障碍或卡点？

价值不在汇报，而在于别人听到之后能立刻发现"这件事我可以帮你快一点"。所以站会的产出应该是协调动作，而不是一份状态报告。Scrum 用 sprint 指代迭代，配上周或双周的迭代收口，整个循环就变成了"每天对齐、每周对客户"。

每个迭代结束有一次回顾会（retrospective，retro），典型格式是 Plus/Minus/Interesting（PMI）：每人写下这个迭代里做得好的、做得差的、以及不常见但值得说的事。教材举的例子大多与技术无关——"我跟 Armando 提了新代码的担心，他显得很不屑"、"Dave 这周帮我追了个 bug，还没让我觉得自己很蠢"。匿名收集、集体认领、和上一个迭代的 retro 对比，这三步让"持续改进"变成可追踪的动作。

PMI 能成立的前提是心理安全感（psychological safety）：说错话不会被羞辱。Google 做过一项为期两年的研究，结论是最有效的团队不是资历最老或最聪明的，而是心理安全感最高的。这解释了为什么 retro 要先写下来再公开——先降低开口的成本，再谈改进。

## 3. 计划、点数与可持续节奏

迭代计划会（Iteration Planning Meeting）决定这个迭代做什么、各值多少点。教材的态度很明确：会上的决定在迭代内要被执行，需要改也得是团队一起改，不能某个开发者单方面调优先级。

点数的意义在于让排期变准。团队跑完几个迭代后有了 velocity（每迭代稳定交付的点数），下一次承诺就有了依据，而不是拍脑袋。这也是"1 点故事"的价值：1 点意味着实现路径基本清楚，能快速、可预测地交付；万一做错，回滚的代价也很小。

比总点数更重要的是节奏。教材的建议是：不要在第 5 天一次交付 5 点，而是每天交付 1 点，让团队和客户在过程中就能看到、能评论。反过来，bug 修复故事在 Tracker 里记 0 点，因为"先把功能做错再修对"如果也算点数，velocity 就被虚高了。

## 4. 分支：让"并行"不变成"互相踩"

Git 里的提交不是一条快照序列，而是一张有向无环图。从任意提交切出分支，就等于复制了那一刻的代码库，之后两边互不影响。常用的分支有三类：

- feature branch：做一个功能，合回 main 之前不影响主线。Agile 里它应该短命。
- release branch：给已发布版本修 bug。SaaS 因为频繁部署，用得比传统软件少得多。
- scratch branch：只为试验（spike、升级框架大版本），从不打算合并。

```bash
git switch -c feature-search-by-rating      # 教材写作 git checkout -b，等价
git push -u origin feature-search-by-rating
git switch main && git pull origin main     # 先同步主线
git switch feature-search-by-rating
git pull origin main                        # 反向合并：把 main 合进分支
```

两边改了同一个文件的相邻几行时，Git 不会替你猜，而是把冲突标记写进文件：

```text
Roses are red,
<<<<<<< HEAD
I love GitHub,
=======
ProjectLocker rocks,
>>>>>>> 77976da3a11db4580b80ae27e8d65caf5208086
and so do you.
```

要手动改成想要的样子，`git add` 之后再提交，合并才算完成。教材还给了一张"合并搞砸了怎么退"的清单：`git reset --hard ORIG_HEAD` 回到合并前，`git revert <commit>` 抵消某次提交（包括一次合并），`git cherry-pick` 只挑单个提交——release 分支上打安全补丁就靠它。

## 5. PR：把 code review 做成日常

Agile 团队很少有正式的代码评审会，但代码被看得更频繁——这正是 XP"把好实践做到极端"的体现。做法是 pull request：功能分支不直接合并，而是发起 PR 请求合入 main，所有能看到仓库的人都参与判断"这次改动会不会影响我的部分"。

开 PR 之前要自己先过关：描述写清这次改了什么、覆盖了 story 的哪部分；测试齐全且全绿；commit message 能说明每一步；文档（README、wiki、Gemfile 变更）同步更新；临时文件从版本控制里清掉；尽量把冲突提前消化。评审顺序也有讲究：先读描述，再读测试（好的测试就是行为文档），最后读实现，客气地问"为什么这么写"。

冲突由开 PR 的人解决，这是礼节问题：把自己制造的冲突推给主干维护者，等于让别人替你的改动买单。两种解法各有代价：

| 做法 | 历史形态 | 风险 | 适用 |
|------|----------|------|------|
| 反向合并 `git pull origin main` | 多出 merge commit，`git log` 变乱 | 不重写历史，冲突一次性呈现 | 分支已推送、可能有他人在用 |
| rebase 到 main | 线性历史，像从最新 main 切出来 | 重写历史，需 `--force` 推送 | 分支只在本地，或确认没人基于它工作 |

## 6. CI 与 staging：把"集成"变成每天的事

持续集成（continuous integration, CI）的目标是压缩"写完"到"合进主线并可被客户看到"的时间。它由两个部件支撑：CI 服务在每次推送时跑全量测试；staging server 尽可能贴近生产但规模更小，有自己的测试数据库，专门让客户在真环境里验收。

```yaml
# .github/workflows/ci.yml —— 教材说的 CI 服务，2018 年后可以直接用 GitHub Actions
on: [push, pull_request]
jobs:
  test:
    runs-on: ubuntu-latest
    steps:
      - uses: actions/checkout@v4
      - run: bundle install --jobs 4
      - run: bin/rails db:test:prepare
      - run: bundle exec rspec
```

story 的状态跟着这条流水线走：Unstarted → Started（切分支）→ Finished（测试绿、开 PR）→ Delivered（CI 通过、部署到 staging，客户可试）→ Accepted（客户签字，上生产）。任何一个环节被打回，状态就退一格，重走一遍。分支短、故事小，这套循环才转得动。

如果团队开发的是别人的项目，就多一层 fork-and-pull：团队的 origin 叫 head repo，上游叫 base repo，最终 PR 是从 head 的 main 发到 base 的 main。上游的更新不能自动流回 fork，得有人先拉到本地再推上去。

## 7. Bug 的五 R

bug 的生命周期被拆成五步，缺一步就留下隐患：

1. Report：任何利益相关者都能报。
2. Reproduce：开发或 QA 复现，记录环境与步骤；也可能 Reclassify 成"不是 bug"（其实是增强需求、代码已下线、环境不受支持、或最新版已修）。
3. Regression test：先写一个在当前代码下必然失败的、尽可能小的测试。
4. Repair：改到测试变绿。
5. Release：随下一次部署发出去。

"没有测试就不能关 bug"是硬规则。测试越小越好：RSpec 就把 `before` 里的准备工作减到最少，Cucumber 就把 Given 减到最少。测试留在回归套件里，防止同一个 bug 再来一次。Agile 的高频发布把这条链路压得很短，这是它相对 Waterfall 的实际优势。

## 8. Plan-and-Document 视角与分布式团队

P&D 里项目由项目经理主导：写合同、招人、写绩效、当 Product Owner 和 Scrum Lead、估成本、排期、管风险，还要按 IEEE 16326 写项目管理计划。子团队仍然是 3–10 人，但可以叠成层级，每个小组有自己的 leader——规模是靠层级放大的，不是靠把一组人撑大。

沟通上有一条值得记住的实证：把团队放进开放空间，生产力可能翻倍；而一旦人不在视线内，协作收益就明显下降，超过 30 米几乎归零。教材的会议建议缩写成 SAMOSAS：准时开始结束、提前给议程（没有议程就取消）、有人记纪要、一次一个人说话、材料提前发、结尾列 action item、定下次时间。远程团队拿不到"抬头就能问"的红利，只能用更明确的书面约定、更短的 PR、更频繁的合并来补。

## 常见坑

| 现象 | 原因 | 正确做法 |
|------|------|----------|
| 项目延期就想加人 | 相信"人多力量大" | 先减范围或减依赖；加人只会增加沟通成本与上手时间 |
| "就改一行"直接推 main | 乐观估计改动范围 | 一律切 feature branch，真是一行再删分支 |
| 同事 pull 下来跑不起来 | 新文件没 `git add`，或被 .gitignore 挡掉 | 提交前 `git status` 检查 Untracked，及时补 .gitignore |
| 合并后代码莫名回退 | 编辑器里还是旧版本，保存就覆盖了合并结果 | 合并/切分支前先提交，之后重载文件或干脆关掉编辑器 |
| 按前端/后端分工 | 沿用旧的组织习惯 | 按 feature 纵切，让每人负责一个故事的端到端 |
| 分支各自为政，两周不合 | 以为分支隔离就不需要沟通 | 频繁合并 + 明确"谁在改哪块"，冲突成本随时间指数上升 |

## 自测

1. 团队 12 人，站会开成了 40 分钟的状态汇报。用这一章的概念诊断并给方案。
   <details><summary>答案</summary>

   规模已经超过 two-pizza 的上限，站会自然退化成汇报会。拆成两个 5–6 人小队，各自 15 分钟站会，跨队只同步接口与依赖；或者保留全员同步但只允许讲障碍，进度写进看板。核心是让沟通量与人数解耦。

   </details>

2. `git push` 报 "Non-fast-forward"，是不是说明有文件冲突？
   <details><summary>答案</summary>

   不一定。它只说明 origin 上有你本地没有的提交，必须先合并进来才能推。合并这些提交时可能产生冲突，但多数情况下不会——两者的区别是"缺提交"与"同一区域被改"。

   </details>

3. 为什么 rebase 之后推送常常要 `--force`？什么情况下不该用？
   <details><summary>答案</summary>

   因为 rebase 重写了提交对象，本地历史与远端不再一致，普通推送会被拒绝。当别人已经基于你的分支提交了工作时不该用：他们的历史会与共享仓库脱节。判断标准是"这条分支的提交是否已被他人引用"。

   </details>

4. 客户说"这个功能先别上线"，但代码已经合进 main 了。怎么处理最省事？
   <details><summary>答案</summary>

   用 feature flag 把入口藏起来，而不是 revert 或长期挂着一个分支。main 保持随时可部署，功能在代码里但用户看不见；等客户点头再打开开关，出问题也能立刻关掉。

   </details>

## 延伸

- 教材 §10.2–10.4 的 Git 命令表（Figure 10.4、10.7–10.9）与 fork-and-pull 流程图（Figure 10.11）
- 教材 §10.8 Fallacies and Pitfalls，八条团队协作的谬误与陷阱
- Atlassian 的 Git 教程：<https://www.atlassian.com/git/tutorials>
