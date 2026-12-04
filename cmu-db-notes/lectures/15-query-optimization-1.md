# 15 · Query Planning & Optimization I（查询优化：逻辑重写 / 代价模型 / 计划搜索）

> CMU 15-445/645 · Fall 2025 · Lecture #15 · 2025-10-27
> 官方：[slides](https://15445.courses.cs.cmu.edu/fall2025/slides/15-optimization1.pdf) · [notes](https://15445.courses.cs.cmu.edu/fall2025/notes/15-optimization1.pdf) · [video](https://www.youtube.com/watch?v=b53huOGcsZ8)
> 本地原文：`raw/text/notes-clean/15.txt` → 逐字重排；字幕 `raw/text/transcript-clean/15.txt`

**一句话**：优化器把逻辑代数树翻译成带访问路径和算法的物理计划，先用启发式规则把查询改小，再用统计信息估每个算子的输出行数，最后在指数级的 join 顺序里搜一个代价最低的。它做的每个决定都建立在「数据均匀、谓词独立」这类经常不成立的假设上，所以选错是常态而不是 bug。

## 1. 问题从哪来

SQL 只说要什么，不说怎么算。同一个查询有大量等价计划：换 join 顺序、换 join 算法、换访问路径。n 表 join 的候选计划随 n 指数增长（notes 写作 4^n），穷举全部计划连优化器自己都跑不完。第一个优化器是 1970 年代 IBM 的 System R；此前很多人不信 DBMS 能比人选得好。

优化质量由三件事决定：**转换/枚举规则**、**搜索算法**、**代价模型**。任何一环不准，最后都落到烂计划上。

## 2. 核心机制

### 2.1 从 SQL 到物理计划

```
SQL -> parser -> AST -> binder -> logical plan -> rewriter -> optimizer -> physical plan
```

- **parser** 把 SQL 变成语法树。
- **binder** 查目录，把名字换成内部 ID（PostgreSQL 叫 OID）并做类型检查；嵌套查询与重名最复杂。
- **rewriter** 做与代价无关的树变换。
- **optimizer** 输出物理计划。

逻辑计划大致是关系代数表达式；物理计划给每个算子标注访问路径与算法（走哪个索引、hash 还是 merge join）。两者不总一一对应：一个逻辑 join 对应多种物理实现。

### 2.2 逻辑重写：不需要看数据的优化

两个表达式等价指产生相同 tuple 集合；基于等价的变换叫 query rewriting，全是启发式：

- **谓词下推**：过滤越早越好，先把行数降下来再 join，收益最大。
- **拆分合取谓词**：`a=1 AND b=2` 拆开，分别下推。
- **笛卡尔积变 join**：用 `WHERE` 里的等值条件把 `×` 改成 `⋈`。
- **谓词重排**：选择率高的先执行。
- **投影下推**（投影裁剪）：只留上层需要的列；宽表收益大，窄表可能白忙。

规则只查 catalog、不读数据，便宜可预测；但不知道分布。

表达式重写把 `WHERE` 化成最小集：常量折叠、`1=0` 直接短路成空、`x>=1 AND x<=150` 合并成区间；规则按模式反复匹配直到不动。

嵌套子查询同样在重写阶段处理：去相关/扁平化，把 `EXISTS`、`IN` 改写成 join；或物化成临时表再给外层用。前者通常更快，但相关子查询不一定能去相关。

### 2.3 代价模型：CPU 加 IO，单位是内部约定

代价通常分两类：

- **物理代价**：CPU 周期、IO 的 block transfer 数、内存、网络消息；依赖硬件与算法。
- **逻辑代价**：每个算子的输出行数，与算法无关，是向上传播的基数。

多数系统以 IO 为主、CPU 为辅。PostgreSQL 用「魔法常数」折算：内存处理一条 tuple 比磁盘读快 **400 倍**，顺序 IO 比随机快 **4 倍**。这些是相对权重，不可跨系统比较；调得离硬件太远会稳定选错。

### 2.4 统计信息与基数估计

对每个关系 R，catalog 至少维护：

- `N_R`：tuple 数；`V(A,R)`：属性 A 的不同值数。
- 选择基数 `SC(A,R) = N_R / V(A,R)`，即 A 取某值时平均多少条。

选择率 `sel(P)` 是满足谓词 P 的 tuple 比例。等值用 `1/V(A,R)`，范围按值域比例，否定用 `1 - sel`，合取在**独立假设**下相乘。公式建立在「均匀、独立」上；真实数据有倾斜与相关，误差从这里开始。

### 2.5 单表：选访问路径

单表难点是选访问方法。OLTP 谓词通常 sargable（`col op const`），有明显最好的索引，简单规则就能选对；函数包列、类型转换会让索引失效。要考虑：选择率、索引结构（B+Tree 能范围、hash 只等值）、排序顺序、`INCLUDE` 与 zone map、压缩。

顺序扫描是兜底：行存里通常最差，列存里可能唯一。

### 2.6 多表：自底向上还是自顶向下

- **Bottom-up**：从叶子拼计划；System R、DB2、MySQL、Postgres、DuckDB。
- **Top-down**：从结果反推物理算子；SQL Server、Greenplum、CockroachDB、Volcano。

System R 分三步：给每个表选访问路径；枚举 join 顺序；用 Selinger DP 选最便宜的 **left-deep** 树。右子树恒为基表，便于流水线，也把 bushy 的爆炸压到可管理。第 16 讲展开递推。

搜索必须有终止条件，否则优化时间超过执行时间：超时、代价阈值、枚举穷尽、变换次数上限。

### 2.7 为什么优化器会选错

- 统计过期（批量导入后没 `ANALYZE`）。
- 列相关：`city` 与 `zipcode` 同时过滤，独立假设把选择率乘小了。
- 数据倾斜：均匀假设对热点值失效。
- 代价常数与硬件不符（全内存库仍按磁盘权重算）。
- 搜索被剪枝或超时截断，最优计划没被枚举。
- 表达式挡住索引：课堂演示 `ORDER BY value + 0` 时 PostgreSQL 放弃 `value` 上的 B+Tree，而 `ORDER BY value` 会走索引；人知道 `+0` 可消，优化器只做模式匹配。

## 3. 对比与权衡

| 优化方式 | 需要看数据 | 速度 | 最坏情况 | 什么时候选它 |
|---|---|---|---|---|
| 启发式 / 规则 | 否，只看 catalog | 快且稳定 | 规则错就一路错 | 简单查询、OLTP 点查、代价搜索的前置步骤 |
| 代价搜索 | 是，依赖统计 | 慢，可能超时 | 统计烂时比人差 | 多表 join、路径不明显、OLAP |

| 访问路径 | IO 特征 | 什么时候选它 |
|---|---|---|
| 顺序扫描 | 顺序读全表 | 无索引可用、选择率高、表很小 |
| 索引扫描 | 随机回表 | 选择率低、谓词 sargable、覆盖索引 |
| 多索引扫描 | 多次探测加集合运算 | 多个低选择率谓词分属不同索引 |

## 4. 关键数字

- n 表 join 的候选顺序指数增长，notes 记作 **4^n**。
- PostgreSQL 默认代价常数：内存处理比磁盘读快 **400** 倍，顺序 IO 比随机 IO 快 **4** 倍。
- 统计信息至少两项：`N_R` 与 `V(A,R)`；`SC(A,R) = N_R / V(A,R)`。
- System R 的搜索被限制为 **left-deep** 树。

## 5. 工程视角

- **PostgreSQL**：`EXPLAIN` 的 `rows` 是估值，`EXPLAIN ANALYZE` 的 `actual rows` 是真实值；差一个数量级就说明统计或相关性有问题。代价参数 `seq_page_cost`、`random_page_cost`、`cpu_tuple_cost`；全 SSD 常调低 `random_page_cost`。`pg_statistic` 存直方图与 MCV。
- **pg_hint_plan**：PostgreSQL 默认无 hint，此扩展用注释强制 join 顺序或算法；分布一变，hint 从解药变毒药。
- **MySQL**：`EXPLAIN FORMAT=JSON` 给 `rows_examined_per_scan` 与 `cost_info`；`OPTIMIZER_TRACE` 能看每个候选的代价与淘汰原因，是查「为什么没走索引」最直接的工具。
- **线上症状**：同一条 SQL 平时 10 ms、数据涨到某点后变 10 s，通常是基数估计跨过阈值，计划从 index scan 翻成 seq scan；先看 rows 估计，再决定 `ANALYZE`、扩展统计还是改查询。
- **一条建议**：不要先加索引。先确认 `rows` 估计是否接近真实；估计错了，加索引只会换一个错误路径。

## 6. 常见误区

1. **「优化器选全局最优」** → 它在剪过的空间里选「见过的最好」，超时还会提前停。
2. **「启发式一定安全」** → 投影下推宽表收益大，窄表可能白付一次投影。
3. **「代价是秒」** → 它是内部相对单位，跨系统、跨参数不可比。
4. **「统计是精确的」** → 只是直方图与摘要，均匀、独立假设常不成立。
5. **「有索引一定走」** → 函数包列、类型转换、`+0` 会让 sargable 失效。
6. **「hint 是长期方案」** → 分布一变，写死的计划常比现算的更差。

## 7. 自测

**Q1**：逻辑计划与物理计划的区别？
<details>答案：逻辑计划说明算什么，物理计划指定访问路径与算法；一个逻辑算子可对应多个物理实现。</details>

**Q2**：谓词下推为什么几乎总是赚？
<details>答案：把过滤移到 join/聚合前，减少后续输入行数；规则只看语义等价，不需数据。</details>

**Q3**：`SC(A,R)` 怎么算？它依赖什么假设？
<details>答案：`N_R/V(A,R)`，即每个不同值平均多少条；依赖均匀分布假设。</details>

**Q4**：PostgreSQL 的 400 与 4 分别代表什么？
<details>答案：内存处理比磁盘读快 400 倍，顺序 IO 比随机快 4 倍；是相对权重，不是实测值。</details>

**Q5**：为什么优化器要限制成 left-deep 树？
<details>答案：bushy 搜索空间爆炸；left-deep 固定右子树为基表，计划数大降，且便于流水线与哈希复用。</details>

**Q6**：`ORDER BY value + 0` 为什么可能让索引失效？
<details>答案：优化器按模式匹配索引列，`value + 0` 不再直接对应索引列，无法证明有序，退回排序加扫描。</details>

## 8. 与其它讲的关系

- 依赖：[第 12 讲](12-join-algorithms.md) 的 join 代价公式、[第 13 讲](13-query-execution-1.md) 的访问方法与处理模型、[第 11 讲](11-sorting-aggregation.md) 的排序代价。
- 被谁用：第 16 讲展开代价模型、直方图与 Selinger DP；并发会让同一计划的实测代价漂移。
- 对照：Project #3 只实现执行器；优化器不属于课程项目。

## 9. 术语速查

- `logical / physical plan` — 逻辑 / 物理计划 — 算什么 vs 怎么算。
- `binder` — 绑定器 — 名字换内部 ID 并做语义检查。
- `predicate pushdown` — 谓词下推 — 过滤尽早执行。
- `projection pushdown` — 投影下推 — 只保留需要的列。
- `cost model` — 代价模型 — CPU 加 IO 的相对权重。
- `selectivity / cardinality` — 选择率 / 基数 — 满足比例 / 输出行数。
- `sargable` — 可走索引 — 谓词形如 `col op const`。
- `left-deep tree` — 左深树 — 右子树恒为基表。
- `search termination` — 搜索终止 — 超时、阈值、穷尽、变换次数。
