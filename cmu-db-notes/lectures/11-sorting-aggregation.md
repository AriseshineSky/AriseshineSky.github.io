# 11 · Sorting & Aggregation Algorithms（排序与聚合算法）

> CMU 15-445/645 · Fall 2025 · Lecture #11 · 2025-10-01
> 官方：[slides](https://15445.courses.cs.cmu.edu/fall2025/slides/11-sorting.pdf) · [notes](https://15445.courses.cs.cmu.edu/fall2025/notes/11-sorting.pdf) · [video](https://www.youtube.com/watch?v=LzyKTpeIgts)
> 本地原文：`raw/text/notes-clean/11.txt` → 逐字重排；字幕 `raw/text/transcript-clean/11.txt`

**一句话**：进入算子执行层后第一个瓶颈是「中间结果放不下内存」。外部归并排序用「排序趟 + k 路归并」把随机写变成顺序写，趟数由 `⌈log_{B−1}⌈N/B⌉⌉` 决定；聚合则在「排序后顺序扫」与「哈希表分组」之间二选一。

## 1. 问题从哪来

关系模型是无序集合，SQL 里唯一能要求顺序的是 `ORDER BY`；但即使没写 `ORDER BY`，`DISTINCT`、`GROUP BY`、`JOIN`、批量建索引也都可能借排序简化实现。问题是磁盘型 DBMS 不能假设表、更不能假设**中间结果**在内存里——一旦 spill，`quicksort` 就不再最优，因为每次比较都可能触发随机页读。

外部排序的目标因此不是「比较次数最少」，而是「**IO 次数最少、尽量顺序**」。这也是它必须自己管 buffer 而非交给 OS 的原因：只有执行器知道这一趟读哪几个 run、下一个 run 何时预取。

## 2. 核心机制

### 2.1 Top-N heap sort：只要前 N 个

`ORDER BY ... LIMIT N` 不需要全排序：顺序扫一遍，维护一个大小为 N 的堆（优先队列），比堆顶差就直接丢。带 `WITH TIES` 时堆要能按需扩容，把与第 N 名相等的行都留下。代价是 `O(全表扫描)`，好处是**数据量再大也只需要 N 个元素的内存**——这也是 `ORDER BY ... LIMIT` 在超大表上仍然可用的原因。

### 2.2 外部归并排序：两趟与 k 路

输入是 `N` 页数据、`B` 个可用 buffer frame。排序对象是 `(key, value)` 对：`key` 用于比较，`value` 可以是整行（early materialization）或 RID（late materialization，列存常用）。

```
Phase 1 排序:  每 B 页读进内存排好, 写回磁盘 -> ⌈N/B⌉ 个长度为 B 的 run
Phase 2 归并:  B-1 个 buffer 读 run, 1 个 buffer 写输出
               每趟把 B-1 个 run 合成 1 个, 直到只剩 1 个 run
```

**两趟（2-way）的推导。** 只有 3 个 buffer（2 读 1 写）时每趟只能合并 2 个 run，run 数按 `N → N/2 → N/4 → …` 收缩，需 `⌈log₂N⌉` 趟归并，加上 Phase 1：

```
passes = 1 + ⌈log₂ N⌉
IO     = 2N × passes        // 每趟每页读一次、写一次
```

**k 路的推导。** 有 `B` 个 buffer 就能合并 `B−1` 个 run：Phase 1 产出 `⌈N/B⌉` 个 run，之后每趟 run 数除以 `B−1`，故

```
passes = 1 + ⌈log_{B−1} ⌈N/B⌉⌉
IO     = 2N × passes
```

代入 notes 的例子 `N=108, B=5`：Phase 1 得 `⌈108/5⌉ = 22` 个 run；归并用 4 路，`22 → 6 → 2 → 1` 共 3 趟归并，总趟数 `1+3 = 4`，IO 为 `2×108×4 = 864`。同样数据用 2-way（B=3）则是 `1+⌈log₂108⌉ = 8` 趟、`1728` 次 IO——**buffer 从 3 加到 5，IO 直接减半**。这就是「排序慢先加内存」的定量依据，但也说明收益是对数级的：继续加 buffer 只在跨过 `B−1` 的幂次时省一趟。

**Double buffering**：处理当前 run 时后台预取下一个 run 到第二组 buffer，让 CPU 与 IO 重叠；代价是**可用 buffer 减半**，所以只在 IO 是瓶颈、且可异步 IO 时值得。

比较本身也可能很贵，三个常规优化：

- **code specialization**：比较器按具体 key 类型硬编码，不传函数指针。
- **suffix truncation**：长 VARCHAR 先比二进制前缀，相等才比全串。
- **key normalization**：变长 key 编码成保序定长串。

### 2.3 用 B+Tree 代替排序

如果待排序属性上已有 B+Tree，可以直接扫叶子拿有序结果，省掉全部排序计算。

**聚簇索引**（表按该 key 物理存放）下叶子顺序即数据顺序，全顺序 IO，几乎总是优于外部排序。

**非聚簇索引**下每个 RID 回表都是一次随机读，近似「一条记录一次 IO」，通常比外部排序差得多——唯一例外是 `Top-N` 且 N 相对总行数很小。

### 2.4 聚合：先排序还是先哈希

聚合把多行折叠成一个标量。**排序聚合**先按 group key 排序再顺序扫，边扫边维护「上一行的 key + 运行值」；`AVG` 存 `(COUNT, SUM)`，`MIN/MAX` 存当前极值，输出天然按 key 有序。要点是**先过滤再排序**：过滤放在排序之前能直接减少要排序的数据量。

**哈希聚合**边扫边建临时哈希表，命中就更新运行值，不命中就插入；输出无序。放不下时走**外部哈希聚合**：Phase 1 用 `h1` 把元组分到 `B−1` 个磁盘分区（1 个 buffer 读输入），Phase 2 逐分区读回、用**不同的** `h2` 建内存哈希表并输出结果；某个分区仍放不下就递归分区。

## 3. 对比与权衡

| 方案 | IO 量级 | 内存 | 输出顺序 | 什么时候选它 |
|---|---|---|---|---|
| Top-N heap | 扫描一遍（N 页） | O(N) | 有序 | 有 `LIMIT` 且 N 小 |
| 2-way 外部排序 | `2N·(1+⌈log₂N⌉)` | 3 页 | 有序 | 只有 3 个 buffer 的极端场景 |
| k 路外部排序 | `2N·(1+⌈log_{B−1}⌈N/B⌉⌉)` | B 页 | 有序 | 通用 spill 排序 |
| 聚簇索引扫描 | `N`（全顺序） | 少量 | 已有序 | 排序列就是聚簇 key |
| 非聚簇索引扫描 | 近似「一条记录一次 IO」 | 少量 | 已有序 | 只适合小 N 的 Top-N |
| 排序聚合 | 排序 + 一遍扫描 | B 页 | 按 key 有序 | 后续要 `ORDER BY`，或数据已有序 |
| 哈希聚合 | 一遍扫描（不 spill 时） | 哈希表 | 无序 | 只要分组结果，不要求顺序 |

## 4. 关键数字

- 2-way：`passes = 1 + ⌈log₂N⌉`，`IO = 2N × passes`，只需 3 个 buffer。
- k 路：`passes = 1 + ⌈log_{B−1}⌈N/B⌉⌉`，`IO = 2N × passes`。
- notes 的例子：`N=108, B=5` → Phase 1 得 22 个 run，归并 `22→6→2→1`，共 4 趟。
- Phase 1 每个 run 的长度是 `B` 页，run 数为 `⌈N/B⌉`。
- 外部哈希聚合：`B−1` 个分区 + 1 个输入 buffer，且 `h1 ≠ h2`。
- Double buffering 使可用 buffer 减半，用来换 CPU 与 IO 重叠。

## 5. 工程视角

- **PostgreSQL**：`work_mem` 是**每个排序 / 哈希节点**的上限，不是整条查询的总量；一条 SQL 里两个 Sort 各拿一份。超了就在 `EXPLAIN (ANALYZE)` 看到 `Sort Method: external merge  Disk: ...kB`。所以调大它要按并发折算总内存。
- **MySQL**：`EXPLAIN` 里的 `Using filesort` 是文件排序，`Using temporary` 还要叠加临时表；`Sort_merge_passes` 持续增长说明归并趟数在涨。`sort_buffer_size` 是每连接每排序一份。
- **InnoDB**：表就是聚簇索引，`ORDER BY` 主键通常直接顺序读叶子、不产生排序；按二级索引排且只取索引列时也能免回表，一旦取其他列就变成随机回表。
- **线上症状**：临时文件持续增长、`Sort_merge_passes` 单调上升、延迟随数据量阶跃（多了一趟归并），三者都指向「spill 趟数变了」而非 CPU 不够。
- **一条建议**：先确认是 disk sort 再决定加 `work_mem`；`ORDER BY` 后面带 `LIMIT` 时优先走索引序或 Top-N，而不是给排序加内存。

## 6. 常见误区

1. **「`work_mem` 是整条查询的预算」** → 每个算子一份，多个 Sort / Hash 各自分配，并发一高就爆。
2. **「`ORDER BY ... LIMIT` 一定便宜」** → 能走索引序或 N 很小时才便宜，否则仍要扫全表，N 大时退化成全排序。
3. **「数据翻倍就慢一倍」** → IO 是 `2N × passes`，`N` 翻倍只让 `passes` 偶尔加一，阶跃发生在跨过 `B−1` 的幂次时。
4. **「哈希聚合总比排序聚合快」** → 最终要按 key 有序时，哈希之后还得再排一次。
5. **「有索引就一定不用排序」** → 非聚簇索引按序给 RID，回表是随机 IO，行数一多就比外部排序慢。
6. **「哈希聚合不会 spill」** → 分组数超过内存同样要分区落盘，`h1` 用完再用 `h2` 递归分区。

## 7. 自测

**Q1**：写出 k 路外部归并排序的趟数与 IO 公式，并解释每个符号。
<details>答案：`passes = 1 + ⌈log_{B−1}⌈N/B⌉⌉`，`IO = 2N × passes`。`N` 是数据页数，`B` 是可用 buffer 数；Phase 1 每 B 页排成一个 run 得 `⌈N/B⌉` 个，之后每趟用 `B−1` 路归并；每趟每页读写各一次，故乘 `2N`。</details>

**Q2**：`N=108, B=5` 为什么是 4 趟？
<details>答案：Phase 1 产出 `⌈108/5⌉=22` 个 run；4 路归并 `22→6→2→1` 要 3 趟，加 Phase 1 共 4 趟。</details>

**Q3**：2-way 只要 3 个 buffer，为什么仍不该用它？
<details>答案：3 个是「2 读 1 写」的下限，多出来的 buffer 用不上；同样 N 下趟数 `1+⌈log₂N⌉` 远多于 k 路，IO 成倍增加。</details>

**Q4**：double buffering 为什么会让有效 buffer 减半？
<details>答案：一组 buffer 处理当前 run、另一组预取下一个，两组不能复用；换来 CPU 与 IO 重叠，只有 IO 是瓶颈时才划算。</details>

**Q5**：什么情况下用聚簇索引排序比外部排序好，什么情况下非聚簇索引反而更差？
<details>答案：聚簇索引叶子顺序即数据顺序，全顺序 IO 且无比较成本；非聚簇索引只给按 key 排好的 RID，回表随机读近似一条记录一次 IO，除小 N 的 Top-N 外都更差。</details>

**Q6**：外部哈希聚合为什么必须用两个不同的哈希函数？
<details>答案：`h1` 只保证「可能相同的 key 进同一分区」；分区读回后要按 `h2` 重新分桶，才能在一次内存扫描里把相同 key 聚到一起。若 `h2 = h1`，分区内分布不变，起不到再切分的作用。</details>

**Q7**：排序聚合相比哈希聚合，什么条件下反而更优？
<details>答案：输出要按 group key 有序（后面还有 `ORDER BY`），或输入已按 key 有序（走聚簇索引）时，排序代价已被摊掉。</details>

## 8. 与其它讲的关系

- 依赖：[第 04 讲](04-memory-management.md) 的 buffer pool 与 pin（排序要把页钉在内存里），[第 06 讲](06-storage-models-compression.md) 的 late materialization，[第 08 讲](08-b-plus-trees.md) 的聚簇 / 非聚簇索引。
- 被谁用：第 12 讲的 sort-merge join 直接复用这里的排序代价公式；第 13–14 讲讨论算子之间怎么传数据（tuple-at-a-time / 向量化）；第 15 讲用这些公式做代价估算。
- 对照：Project #3 的 sort 与 aggregation 算子就是本讲的两个算法，`ORDER BY` 走 Top-N 还是外部排序取决于有没有 `LIMIT`。

## 9. 术语速查

- `run` — 归并段 — Phase 1 排好序写回磁盘的一段连续页。
- `early / late materialization` — 提前 / 延迟物化 — 排序存整行还是只存 RID。
- `passes` — 趟数 — Phase 1 加若干趟归并，每趟全量读写一遍。
- `double buffering` — 双缓冲 — 一半 buffer 处理当前 run、一半预取下一个。
- `code specialization` — 代码特化 — 按 key 类型硬编码比较逻辑。
- `suffix truncation` — 后缀截断 — 长字符串先比前缀再比全串。
- `key normalization` — 键归一化 — 变长 key 编码成保序定长串。
- `external hash aggregate` — 外部哈希聚合 — `h1` 分区落盘、`h2` 分区内建表。
- `Top-N heap sort` — 堆排序取前 N — 一遍扫描 + 大小 N 的堆。
