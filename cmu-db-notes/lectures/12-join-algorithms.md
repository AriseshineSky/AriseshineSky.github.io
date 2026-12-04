# 12 · Join Algorithms（连接算法：嵌套循环 / 排序归并 / 哈希）

> CMU 15-445/645 · Fall 2025 · Lecture #12 · 2025-10-06
> 官方：[slides](https://15445.courses.cs.cmu.edu/fall2025/slides/12-joins.pdf) · [notes](https://15445.courses.cs.cmu.edu/fall2025/notes/12-joins.pdf) · [video](https://www.youtube.com/watch?v=YIdIaPopfpk)
> 本地原文：`raw/text/notes-clean/12.txt` → 逐字重排；字幕 `raw/text/transcript-clean/12.txt`

**一句话**：连接把规范化拆开的表拼回去，代价只看 IO。嵌套循环是「外层元组数 × 内层页数」，排序归并是「两次外部排序 + 一遍归并」，哈希是「分区读写 2(M+N) + 探测 M+N」；朴素嵌套循环与后两者差三到四个数量级，选错算法的代价远超微调。

## 1. 问题从哪来

规范化把重复信息拆到不同表，查询时就得用 join 重建。最直白的做法是笛卡尔积再过滤：`R × S` 的中间结果是 `m × n` 条，即便过滤后只剩几条，代价也已经付掉了。所以连接算法的全部努力都围绕一件事：**避免对每一对元组都做比较**。

成本口径先定死：只算**磁盘 IO 次数**，忽略 CPU 与网络；不计算输出结果的 IO，因为所有算法输出一样多。给定 `R` 有 `M` 页、`m` 条元组，`S` 有 `N` 页、`n` 条元组，外层表通常是较小的那张。本讲只讨论二元 inner equijoin，其它连接形式都可以在它上面改。

## 2. 核心机制

### 2.1 算子输出：早物化还是晚物化

匹配的 `r` 与 `s` 拼成一条输出元组。**early materialization** 把两侧所有属性拷贝进新元组，好处是上层算子再也不必回基表，行存里通常这么做；**late materialization** 只拷 join key 加两侧 RID，列存更爱用，因为不必把用不到的列搬进内存。两种在真实系统里会混用，取决于元组宽度、列数和上层算子。

### 2.2 嵌套循环：从 m×N 到 m×C

```
for r in R:                 # 外层 (outer)
  for s in S:               # 内层 (inner)
    if match(r, s): emit
```

- **Naive NLJ**：对 `R` 的每条元组完整扫一遍 `S`，代价 `M + m·N`。完全没有缓存与局部性。
- **Block NLJ**：按页块比，`R` 的每个 block 扫一遍 `S`，代价 `M + ⌈M/(B−2)⌉·N`；`B−2` 是因为要留 1 页扫内层、1 页写输出。外层能整个装进内存时退化成 `M + N`。
- **Index NLJ**：内层有索引时，每条外层元组只做一次索引探测，代价 `M + m·C`，`C` 是一次探测的常数（树高次页读 + 回表），随索引类型与选择率变化，无法给统一数值。

三个变体的共同优化是「外层选小表、尽量把外层钉在内存里」。注意 block NLJ 的「小」按**页数**算，不是按元组数。

### 2.3 排序归并：排序代价 + 一遍归并

先按 join key 把两表排好（复用第 11 讲的外部归并排序），再用两个游标同时推进，相等就输出、小的那边前进、相等时可能需要回退。代价是

```
sort(R) = 2M · (1 + ⌈log_{B−1}⌈M/B⌉⌉)
sort(S) = 2N · (1 + ⌈log_{B−1}⌈N/B⌉⌉)
merge   = M + N            # key 基本唯一时的期望值
total   = sort(R) + sort(S) + merge
```

最坏情况是所有 key 都相同，归并退化成 `M·N`（每个外层页都要匹配整个内层），但真实数据里极少。它的独特价值是**输出天然按 join key 有序**，且两表已有序时排序代价为 0。

### 2.4 哈希连接：build 一次、probe 一遍

等值连接意味着匹配的元组 key 相同，哈希到同一个桶。**Basic hash join** 分两阶段：build 阶段扫外层建哈希表（key 是 join 属性，value 是整行或 RID），probe 阶段扫内层，用同一个 `h1` 定位后再比对原始 key（桶内可能有碰撞）。**只有 build 侧需要装进内存**，probe 侧多大都行。

一个便宜的优化是 **probe filter**：build 时顺带建 Bloom filter，probe 前先过滤，命中不了就不访问哈希表。filter 小到能进 CPU cache，所以比探测哈希表快；join 选择率高（大多行不匹配）时收益最大，也叫 sideways information passing。

```
build:  for r in R: H[h1(r.key)] += r ; BF.set(h1(r.key))
probe:  for s in S:
          if not BF.may_contain(h1(s.key)): continue   # 省一次哈希表访问
          for r in H[h1(s.key)]: if r.key == s.key: emit(r, s)
```

**Grace / partitioned hash join** 处理放不下的情况：用 `h1` 把 `R`、`S` 切成 `k` 个分区写盘，再逐对读回、在内存里做 basic hash join，代价 `2(M+N)` 加 `M+N` 等于 `3(M+N)`。分区仍放不下就用**不同的** `h2` 递归切；某个 key 的匹配多到一页都装不下（严重倾斜）就对它退化成 block NLJ。**Hybrid hash join** 把最热的分区留在内存直接完成，其余落盘——实现难、易错，实际少见。

## 3. 对比与权衡

| 算法 | IO 代价 | 内存要求 | 输出顺序 | 什么时候选它 |
|---|---|---|---|---|
| Naive NLJ | `M + m·N` | 3 页 | 无 | 几乎不用，只作教学对照 |
| Block NLJ | `M + ⌈M/(B−2)⌉·N` | B 页 | 无 | 无索引、无内存做哈希、外表能装进内存 |
| Index NLJ | `M + m·C` | 少量 | 无 | 内层 join key 有索引且外层选择性高 |
| Sort-Merge | `sort(R)+sort(S)+M+N` | B 页 | 按 join key | 两表已有序，或后续要 `ORDER BY` |
| Hash Join | `3(M+N)`（不递归） | build 侧装内存 | 无 | 等值连接、内存够、无有序要求（默认首选） |

| 输入特征 | 优化器该选谁 | 理由 |
|---|---|---|
| 两表都很大、等值连接、内存中等 | Hash Join | 线性 IO，与表大小无关的比较次数 |
| 一侧很小、另一侧 join 列有索引 | Index NLJ | `m·C` 远小于扫全表 |
| 两表已按 join key 有序 | Sort-Merge | 排序代价为 0，只剩 `M+N` |
| 查询还要 `ORDER BY` join key | Sort-Merge | 省掉一次额外排序 |
| 单 key 严重倾斜、分区切不开 | Block NLJ 兜底 | 避免递归分区与随机 IO |
| 非等值连接（`<`、`BETWEEN`） | Block NLJ / Sort-Merge | 哈希要求完整 key 相等 |

## 4. 关键数字

notes 给的基准：`M=1000, m=100000`，`N=500, n=40000`，`B=100`，每次 IO 计 `0.1 ms`。

- Naive NLJ：`1000 + 100000×500 = 50,001,000` 次 IO，约 **1.4 小时**。
- Block NLJ：`1000 + ⌈1000/98⌉×500 = 6500` 次 IO，约 `0.65 s`；若外层能整表装进内存则 `M+N=1500`，约 `0.15 s`。
- Index NLJ：`M + m·C`，随 `C` 变化（notes 标注为 varies）。
- Sort-Merge：`2000×(1+⌈log₉₉10⌉)=4000` 加 `1000×(1+⌈log₉₉5⌉)=2000`，再加 `1500`，共 `7500` 次 IO，约 `0.75 s`。
- Hash Join：`3×(1000+500)=4500` 次 IO，约 `0.45 s`。
- notes 的汇总表把 block NLJ 写成 6.5 秒，但按它自己给的公式复算是 6500 次 IO、0.65 秒，属于数量级笔误；结论不变——哈希仍然最快。

## 5. 工程视角

- **PostgreSQL**：`EXPLAIN (ANALYZE)` 的 `Hash Join` 会显示 `Batches`，大于 1 说明 build 侧装不下、走了分区路径；配合 `Buckets`、`Memory Usage` 能区分内存不足与倾斜。`Nested Loop` 下 `rows` 估值差一个量级，多半是选择率估错，先修统计信息。
- **MySQL**：8.0.18 起引入 hash join 替代等值连接上的 block nested loop。`Using join buffer (Block Nested Loop)` 与 `(hash join)` 分别对应两条路径，`join_buffer_size` 决定 BNL 一个 block 的大小。
- **InnoDB**：`EXPLAIN` 里的 `Using index` 表示走了覆盖索引的 index NLJ，此时回表次数为 0；一旦出现 `Using join buffer` 就说明内层没有可用索引。
- **线上症状**：`Batches` 很大、临时文件增长、延迟随 build 侧行数阶跃，都是「哈希表放不下」；`loops` 大则说明外层驱动行数估多了。
- **一条建议**：join 慢先确认驱动表与被驱动表是否搞反（`loops` × 内层代价），再决定加索引（走 Index NLJ）还是加 `work_mem`（让 Batches 回到 1）。

## 6. 常见误区

1. **「小表一定做外层」** → 对 NLJ 成立；对 hash join，小表该做 **build** 侧，probe 侧多大都行。
2. **「hash join 什么连接都能用」** → 只适用于完整 join key 的等值连接，`<`、`BETWEEN` 都得回落。
3. **「hash join 不会落盘」** → build 侧装不下就分区落盘，代价从 `M+N` 量级变成 `3(M+N)`。
4. **「sort-merge 永远比 hash 慢」** → 两表已有序或结果要按 key 排序时，它省掉的排序更值。
5. **「加了索引 join 就一定快」** → 外层行数很大时，Index NLJ 变成 `m` 次随机回表，可能比一次顺序哈希 join 慢得多。
6. **「block NLJ 已经完全过时」** → 单 key 严重倾斜、分区递归切不开时，它仍是兜底方案。

## 7. 自测

**Q1**：为什么 naive NLJ 的代价是 `m·N` 而不是 `m·n`？
<details>答案：内层按页读，一次页读能检查该页所有元组，所以内层扫一遍的成本是页数 `N`，只有缺缓存时才退化成按元组计。</details>

**Q2**：block NLJ 的 `B−2` 是怎么来的？外层装不下时如何估算趟数？
<details>答案：一个 buffer 扫内层、一个写输出，剩下 `B−2` 用来装外层的一个 block；外层要分 `⌈M/(B−2)⌉` 个 block，每个 block 扫一遍内层，所以总代价是 `M + ⌈M/(B−2)⌉·N`。</details>

**Q3**：sort-merge join 的最坏情况为什么是 `M·N`？现实中为什么不担心？
<details>答案：所有 key 相同时每个外层页都要与整个内层匹配，退化成块嵌套；真实数据 key 基本唯一，归并近似 `M+N`。</details>

**Q4**：hash join 的 probe filter 为什么能省 IO？什么情况下没用？
<details>答案：Bloom filter 能进 CPU cache，判「一定不在」时直接跳过哈希表访问；若大多数行都匹配，filter 很少返回否定，收益趋近于零。</details>

**Q5**：grace hash join 的 `3(M+N)` 每一项分别是什么？
<details>答案：分区阶段把两表各读一遍、写一遍，是 `2(M+N)`；探测阶段把对应分区读回来，是 `M+N`；合计 `3(M+N)`，不含递归分区与输出。</details>

**Q6**：给定两表都很大、内存有限、只要等值连接结果，优化器为什么选 hash 而不是 sort-merge？
<details>答案：hash 是 `3(M+N)`，sort-merge 要先付两次外部排序，通常多出一到两倍；只有输入已有序或需要有序输出时，它的排序成本才被摊掉。</details>

## 8. 与其它讲的关系

- 依赖：[第 11 讲](11-sorting-aggregation.md) 的外部归并排序代价公式（sort-merge 的排序阶段直接复用），[第 07 讲](07-hash-tables.md) 的哈希表（build 侧结构），[第 09 讲](09-index-families.md) 的 Bloom filter（probe filter）。
- 被谁用：第 13–14 讲讨论算子如何传数据（物化 vs 流水线），第 15–16 讲用这些代价公式枚举 join 顺序与算法，第 14 讲的并行 hash join 是它的多线程版本。
- 对照：Project #3 要实现 NLJ 与 hash join 两类 executor；`Index NLJ` 依赖 Project #2 的 B+Tree。

## 9. 术语速查

- `outer / inner table` — 外层 / 内层表 — 外层驱动，内层被反复扫或探测。
- `block NLJ` — 块嵌套循环 — 按页块比较，`B−2` 个 buffer 装外层。
- `index NLJ` — 索引嵌套循环 — 内层用索引探测，代价 `m·C`。
- `sort-merge join` — 排序归并连接 — 双侧排序后一次归并，输出有序。
- `grace / partitioned hash join` — 分区哈希连接 — `h1` 分区落盘，逐分区建表探测。
- `probe filter` — 探测过滤器 — build 侧建 Bloom filter，probe 前先否定。
- `early / late materialization` — 提前 / 延迟物化 — 输出整行还是 key + RID。
- `skew` — 倾斜 — 单个 key 的匹配数远超平均，破坏分区假设。
