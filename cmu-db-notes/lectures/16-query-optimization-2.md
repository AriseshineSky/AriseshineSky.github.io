# 16 · Query Planning & Optimization II（计划搜索 / 统计信息 / 基数估计）

> CMU 15-445/645 · Fall 2025 · Lecture #16 · 2025-10-29
> 官方：[slides](https://15445.courses.cs.cmu.edu/fall2025/slides/16-optimization2.pdf) · [notes](https://15445.courses.cs.cmu.edu/fall2025/notes/16-optimization2.pdf) · [video](https://www.youtube.com/watch?v=azTHRpzl10o)
> 本地原文：`raw/text/notes-clean/16.txt` → 逐字重排；字幕 `raw/text/transcript-clean/16.txt`

**一句话**：优化器枚举计划再比代价，代价的核心是每个算子输出多少行；Selinger 用 DP 在 left-deep 空间剪枝，直方图与采样把分布压成摘要，但均匀、独立、包含三个假设一破，误差沿计划逐层放大，计划可能比人手写慢几个数量级。

## 1. 问题从哪来

多表 join 的候选计划随表数指数增长，穷举连优化器都跑不完（notes 记作 4^n）。比较计划要先估代价，而前提是知道每个算子输出多少行——这就是**基数估计**，也是优化器最薄弱的环节。

误差会级联：第一个 join 估错，后续选择率、哈希表大小、是否落盘都建立在错误输入上；一层差 10 倍，三层后差 1000 倍。

## 2. 核心机制

### 2.1 Selinger / System R：自底向上的动态规划

System R 分三步：选访问路径、枚举 join 顺序、用 DP 选最便宜的 **left-deep** 树。

DP 状态是「表子集」，每子集只留最优：join 满足结合律与交换律、代价可加，次优不影响上层最优。递推：

```
best[{R}] = 该表最便宜的访问路径
for size = 2..n:
  for 每个大小为 size 的子集 S:
    for 每表 B ∈ S:                 # 右侧单表 => left-deep
      A = S \ {B}
      best[S] = min(best[S], cost(best[A] ⋈ B))
```

子集数 `2^n`，每层再枚举右表与算法，比 `n!` 小但仍指数。三表例子先算三个二表最优，再算三表。

left-deep 让右子树恒为基表，可直接流水线，也砍掉 bushy 的搜索空间，代价是可能错过更优的浓密树。物理属性是另一细节：查询要 `ORDER BY`，逻辑计划里没有「有序」；System R 同时保留带/不带 sort 的最优计划再比较，Volcano 把有序、分区当一等公民。

### 2.2 Top-down / Volcano / Cascades：从目标反推

自顶向下从目标出发，用两类规则：logical→logical（join 交换）、logical→physical（join 换成 hash/merge）。搜索是 branch-and-bound：超过全局最优的分支剪掉。

它有两个关键结构：

- **Memo**：记录每个等价类已代价过的计划；没有它，规则会指数级重复展开。
- **Enforcer**：强制输入满足属性。上层要按 `b` 有序时，`INDEX_SCAN(b)` 天然满足；走 `INDEX_SCAN(a)` 就插一个 `SORT(b)`。

代表系统是 SQL Server、Greenplum、CockroachDB；Volcano 是这套思路的论文原型。

### 2.3 统计信息：直方图、sketch 与采样

逐值存计数太贵（15 个 key、每个 32 位就是 60 字节），要把分布压成摘要：

- **Equi-width**：桶宽相同、只存计数；最简单，但桶内仍假设均匀，长尾与空档误差大。
- **Equi-depth**：桶计数大致相同、桶宽可变；对偏态更稳，最坏与平均误差更小，是默认。
- **End-biased**：N−1 个桶存最高频 key 的精确计数，最后一桶存其余均值；热点多时最准。
- **Sketch**：Count-Min 估频率、HyperLogLog 估 distinct、t-digest 估分位；空间固定可合并，适合流式或分布式。
- **Sampling**：维护只读样本或直接采样，变化超过阈值时刷新；SQL Server 缺统计时先采样再优化。

统计存在 catalog 的普通表里，后台或手动重建。多列相关靠 extended statistics，但组合爆炸，只为索引列或人工指定列建。

### 2.4 选择率与 join 基数

catalog 存 `N_R` 与 `V(A,R)`，选择基数 `SC(A,R) = N_R / V(A,R)`；选择率是满足谓词的比例：

- 等值：`sel(A=v) = 1 / V(A,R)`
- 范围：按值域比例，桶内均匀摊
- 否定：`sel(NOT P) = 1 - sel(P)`
- 合取：`sel(P1 AND P2) = sel(P1) * sel(P2)`（独立假设）

join 的基数估计为：

```
|R ⋈ S| = N_R * N_S / max(V(A,R), V(A,S))
```

直觉：R 每行平均匹配 `N_S / V(A,S)` 行，乘 `N_R`；取 max 让不同值更多的一侧做分母。公式依赖**包含原则**：内层每个 join key 都能在外层找到匹配；有孤儿行或值域不重叠时会高估。

三个假设：**数据均匀**、**谓词独立**、**包含原则**；真实数据经常全破。

### 2.5 误差从哪来，为什么计划会选错

- **统计过期**：批量导入后没 `ANALYZE`，`N_R` 仍旧。
- **相关性**：`make='Honda' AND model='Accord'`。10 个 make、100 个 model，独立假设给 `1/10 × 1/100 = 0.001`，真值 `1/100 = 0.01`，差一个数量级。SQL Server 2014 后对多谓词做指数回退。
- **倾斜**：均匀假设对热点值失效；等深直方图只能缓解。
- **包含原则被破坏**：外键指向不存在的值，join 被高估。
- **误差级联**：低估 join 结果，优化器以为内存哈希够用，实际溢写磁盘。
- **代价模型与硬件脱节**：全内存库按磁盘权重算，`random_page_cost` 沿用 HDD 默认。
- **搜索被截断**：left-deep、剪枝、超时让最优计划没被枚举。
- **参数化查询**：prepared statement 不知道参数就选计划，换参数可能天差地别。

### 2.6 启发式、贪心与终止

不是所有系统都做完整 DP。**贪心**按选择率排序，每次接「当前结果最小」的表，`O(n^2)`，对星型模型不错。**启发式**直接规定「选择先做、投影尽早、笛卡尔积变 join」，不看代价。

终止有四种：超时、代价阈值、枚举穷尽、变换次数上限；生产系统组合使用，保证优化时间有上界。

## 3. 对比与权衡

| 直方图 | 空间 | 对偏态 | 什么时候选它 |
|---|---|---|---|
| Equi-width | 最小 | 差，长尾空档估不准 | 分布均匀、实现简单 |
| Equi-depth | 固定桶数 | 好，最坏误差更小 | 通用默认，尤其倾斜 |
| End-biased | N−1 热点加 1 平均桶 | 热点准、长尾粗 | 少数值占绝大多数流量 |
| Sketch | 固定可合并 | 概率误差界 | 流式、分布式、要近似 |

| 搜索方式 | 计划空间 | 代价 | 什么时候选它 |
|---|---|---|---|
| Selinger DP | left-deep | `2^n` 级，n 大爆炸 | 表数中等、计划要稳定 |
| Volcano/Cascades | 受规则约束，可含 bushy | memo 去重后可控 | 规则多、要处理物理属性 |
| 贪心 | 一条路径 | `O(n^2)` | 表多、星型、时间敏感 |

## 4. 关键数字

- n 表 join 的候选计划指数增长，notes 记作 **4^n**。
- 直方图开销：**15** 个 key、每个 **32** 位，共 **60** 字节；不同值一多就不可接受。
- PostgreSQL 默认：内存处理比磁盘读快 **400** 倍，顺序 IO 比随机快 **4** 倍。
- Honda/Accord：**10** 个 make、**100** 个 model，独立估计 **0.001**，真值 **0.01**。
- 采样刷新阈值：notes 举例变化超过 **10%** 的 tuple。

## 5. 工程视角

- **PostgreSQL**：`pg_statistic` 每列有 `n_distinct`、MCV、`histogram_bounds`；`default_statistics_target` 控制采样粒度。多列相关用 `CREATE STATISTICS (dependencies, ndistinct)`。`EXPLAIN` 的 `rows` 是估计，`EXPLAIN ANALYZE` 的 `actual rows` 是真实值，对比二者是排查第一步。
- **pg_hint_plan**：统计修好仍选错时，用注释强制 join 顺序或算法；分布一变，hint 可能比原计划更差。
- **MySQL**：`OPTIMIZER_TRACE` 输出每个候选的 `rows_estimation`、`cost_info` 与淘汰原因；`ANALYZE TABLE` 更新统计，8.0 支持直方图。
- **Spark**：CBO 用统计估 join 大小；AQE 按实际 shuffle 合并小分区、切换 join 策略，把估计推迟到有真实数据后。
- **Trino**：统计由 connector 提供；缺统计只能按默认选择率猜，join 顺序容易反。
- **一条建议**：计划变差先比对 `rows` 与 `actual rows` 差在哪个算子，再决定 `ANALYZE`、扩展统计、改写还是 hint 止血。

## 6. 常见误区

1. **「DP 找到全局最优」** → 只在 left-deep 子空间、剪枝与超时约束内最优。
2. **「统计越多越准」** → 桶数增加收益递减；相关性未解，误差仍在。
3. **「等深直方图能处理所有倾斜」** → 它均衡桶内计数，但桶内仍按均匀摊，热点值精度有限。
4. **「join 基数公式是精确的」** → 它依赖包含原则与独立假设，外键缺失或相关列会让它偏得很远。
5. **「优化器慢就加 hint」** → 先确认统计是否新鲜；hint 会把一次错误固化成长期负债。
6. **「AQE 能替代统计」** → 它只能在 shuffle 之后修正，扫描与 build 侧的选择已经发生。

## 7. 自测

**Q1**：Selinger DP 为何每个子集只留一个计划？
<details>答案：join 满足结合律与交换律、代价可加，最优子结构成立；次优子计划拼不出上层最优。</details>

**Q2**：left-deep 换来了什么，牺牲了什么？
<details>答案：换来更小搜索空间与天然流水线（右子树是基表）；牺牲部分 bushy 可能更优的机会。</details>

**Q3**：等深直方图为什么通常比等宽准？
<details>答案：等宽在稀疏或长尾处出现空桶/巨桶；等深让每桶计数接近，误差更小。</details>

**Q4**：`|R⋈S| = N_R·N_S / max(V(A,R),V(A,S))` 的直觉是什么？
<details>答案：R 每行平均匹配 `N_S/V(A,S)` 行，乘 `N_R`；分母取较大的不同值数，避免高估。</details>

**Q5**：为什么相关列会让选择率被低估？
<details>答案：独立假设把两谓词选择率相乘；强相关时真实交集远大于乘积，行数被估小。</details>

**Q6**：memo 与 enforcer 各解决什么问题？
<details>答案：memo 缓存等价类最优计划避免重复代价；enforcer 插排序等算子，让物理属性成为计划的一部分。</details>

## 8. 与其它讲的关系

- 依赖：[第 15 讲](15-query-optimization-1.md) 的逻辑重写与代价模型、[第 12 讲](12-join-algorithms.md) 的 join 公式、[第 13 讲](13-query-execution-1.md) 的访问方法。
- 被谁用：事务与并发不改变公式，但让统计与实测代价漂移；分布式数据库加上网络传输项。
- 对照：Project #3 不涉及优化器；理解 DP 与基数估计是读 `EXPLAIN` 的前提。

## 9. 术语速查

- `Selinger / System R` — 自底向上 DP — 按子集保留最优 left-deep。
- `memo` — 记忆表 — 缓存等价类已代价的计划。
- `enforcer` — 强制算子 — 插入排序以满足属性。
- `equi-width / equi-depth` — 等宽 / 等深 — 桶宽固定 vs 桶计数固定。
- `end-biased` — 端偏直方图 — 热点精确、其余取平均。
- `sketch` — 概率摘要 — Count-Min / HyperLogLog / t-digest。
- `containment principle` — 包含原则 — 内层 key 都能在外层找到。
- `cardinality` — 基数 — 算子输出行数。
- `error propagation` — 误差传播 — 上游错误逐层放大。
