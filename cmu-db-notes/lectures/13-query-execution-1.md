# 13 · Query Execution I（查询执行：处理模型 / 访问方法 / 表达式求值）

> CMU 15-445/645 · Fall 2025 · Lecture #13 · 2025-10-20
> 官方：[slides](https://15445.courses.cs.cmu.edu/fall2025/slides/13-queryexecution1.pdf) · [notes](https://15445.courses.cs.cmu.edu/fall2025/notes/13-queryexecution1.pdf) · [video](https://www.youtube.com/watch?v=E-UUd6cB57w)
> 本地原文：`raw/text/notes-clean/13.txt` → 逐字重排；字幕 `raw/text/transcript-clean/13.txt`

**一句话**：查询执行把逻辑计划变成算子树的调用：迭代器每条 tuple 付一次虚调用与分支，向量化用 batch 把开销摊薄，编译执行把表达式树烧成机器码；LIMIT 是 pull 模型几乎白送的优势。

## 1. 问题从哪来

SQL 是声明式的，DBMS 先把它变成算子组成的计划树（DAG，通常退化成树），数据从叶子流向根。第 12 讲选 join 算子，本讲讲算子间怎么递数据。

朴素实现有两笔隐藏成本：每条 tuple 一次函数调用（虚函数、间接跳转、分支预测失败，扫十亿行就是十亿次）；算子边界上的物化（`WHERE` 只留 1% 也要先把 100% 搬过去）。

两个术语：**pipeline** 是 tuple 连续流动、中途不落存储的算子序列；**pipeline breaker** 是必须等孩子吐完才能继续的算子（join 的 build 侧、子查询、`ORDER BY`），它把计划切成多段。处理模型回答两件事：控制流 pull 还是 push，数据流一次递一条、一批还是全部。

## 2. 核心机制

### 2.1 Iterator（Volcano）：每条 tuple 一次 Next()

每个算子实现 `Next()`：返回下一条 tuple 或 EOF，根被调用后一路向下触发。

```
class Operator {
  virtual void Open() = 0;          // 申请迭代器 / 文件句柄
  virtual Tuple Next() = 0;         // 返回一条或 EOF
  virtual void Close() = 0;
};
Tuple Filter::Next() {
  while (true) {
    Tuple t = child->Next();        // 一次虚调用
    if (t == EOF) return EOF;
    if (eval(pred, t)) return t;    // 一次分支
  }
}
```

开销来源明确：每条 tuple 一次虚调用加一次谓词分支，`Next()` 次数与行数同阶。好处是组合性强、内存只要一条 tuple，而且 **LIMIT 几乎免费**：拿到 N 条就不再调孩子。Top-N 同理（维护大小为 N 的堆）。行存 DBMS 与 BusTub Project #3 都如此。

### 2.2 Materialization：一次算完、一次交完

把 `Next()` 换成 `Output()`，一次算完、一次交完。调用次数从每 tuple 一次降到每算子一次，代价是中间结果整体驻留。OLTP 点查只出几行，很划算；OLAP 的中间结果上亿行，跨边界就溢写磁盘。缓解靠**算子融合**：把过滤、投影嵌进扫描循环，边扫边丢，但要求优化器知道上层只要部分数据。今天极少。

### 2.3 Vectorized：用 batch 摊薄调用开销

仍是 `Next()`，但一次返回一批 tuple，内部对数组做紧循环。批次由硬件与查询决定，课堂提到 DuckDB 约 1024，是 2 的幂附近、不会到百万级。

```
TupleBatch Scan::Next() {
  out.clear();
  for (t in page) { out.add(t); if (out.size() > BATCH) break; }
  return out;                        // 一次调用交 BATCH 条
}
```

收益有三：摊薄调用（一次虚调用服务 1024 条）、SIMD 与乱序执行（等长数组、无依赖、无分支）、缓存局部性。代价是每批带各列 null bitmap，过滤后变稀疏——补满还是直接交，是实现取舍。

### 2.4 编译执行：把表达式树烧成机器码

`WHERE` 是一棵表达式树：比较、`AND`/`OR`、算术、常量、属性引用。解释执行每条 tuple 都遍历树、按节点类型 switch，分支多且挡住编译器优化。编译执行把树生成机器码：

```
解释:  eval(node, tuple) -> switch(node.type) -> ...   // 每行都遍历
编译:  bool f(t) { return t.age >= 18 && t.dept == 3; } // 生成一次，调用 N 次
```

收益来自消除解释器、常量折叠、公共子表达式消除、寄存器分配。边界是编译延迟：短查询可能编译比执行还贵，由内部代价模型决定是否 codegen；跨 breaker 只能分段生成。

### 2.5 控制流方向：pull 与 push

pull：从根调 `Next()` 向下拉，简单、LIMIT 好控制，但父算子阻塞等孩子。push：叶子把数据推给父算子，调度器决定先跑哪段 pipeline，能把数据压在寄存器/缓存里，但难精确控制中间结果大小，`Sort-Merge Join` 这类算子不好写；Hyper/Umbra 一线常见。

### 2.6 访问方法：叶子节点怎么拿数据

访问方法描述物理取数，关系代数无对应算子。

**顺序扫描**是兜底：逐页读、逐 tuple 求值谓词，游标记住 page/slot。加速手段有压缩（RLE 一次取多条）、预取、**buffer pool bypass**（页放算子里，避免污染缓冲池）、并行化、延迟物化（只传 RID）、堆聚簇、结果缓存、代码特化，以及数据跳过：**zone map** 每页存 min/max，谓词 `value > 600` 而某页 max 只有 400 就整页跳过；**近似查询**在采样上算聚合，有损，必须显式请求。

**索引扫描**按谓词选索引，取决于索引列、查询引用列、值域、谓词组合、是否唯一键。例：100 条 tuple，99 人 age 小于 30 而只有 2 人在 CS，就该走 department，反之走 age。**多索引扫描**同时探测多个索引，对 RID 集合做交/并，再回表补剩余谓词；集合运算可用 bitmap、哈希或 Bloom filter。PostgreSQL 叫 bitmap scan，MySQL 叫 index merge。

### 2.7 修改查询与 Halloween 问题

`INSERT`/`UPDATE`/`DELETE` 还要维护约束与索引。`UPDATE`/`DELETE` 的孩子传 RID，算子要记住已处理的 RID，否则会重复改。**Halloween problem**：更新移动了 tuple 的物理位置（聚簇表或索引扫描），扫描算子又遇到它，同一行被反复更新；1976 年万圣节 IBM 在 System R 发现，解法是记录已改 RID 并跳过。

## 3. 对比与权衡

| 模型 | 每条 tuple 的 CPU 开销 | 中间结果内存 | LIMIT 提前停 | 什么时候选它 |
|---|---|---|---|---|
| Iterator | 一次虚调用加分支 | 一条 tuple | 天然支持 | 点查多、要快速首行、实现简单 |
| Materialization | 摊到每算子一次 | 全部输出 | 需下推提示 | 结果一定很小且算子可融合 |
| Vectorized | 约 1/batch 次调用 | 一个 batch | 支持（batch 粒度） | 大范围扫描、聚合、SIMD 可用 |
| Compiled | 近零解释开销 | 依 pipeline | 支持 | 同一查询反复执行、谓词复杂 |

| 访问路径 | IO 形态 | 什么时候选它 |
|---|---|---|
| 顺序扫描 | 顺序读全表 | 无可用索引、选择率高、表很小 |
| 索引扫描 | 随机回表 | 选择率低、谓词 sargable、覆盖索引 |
| 多索引扫描 | 多次索引探测加集合运算 | 多个低选择率谓词分属不同索引 |
| zone map 跳过 | 只读元数据页 | 数据按谓词列聚簇、范围窄 |

## 4. 关键数字

- 课堂提到 DuckDB 的 batch 约 **1024** 条，是 2 的幂、不到百万级。
- zone map 例子：页内 max 为 **400**，谓词 `> 600`，整页可跳过。
- 索引例子：表 **100** 条 tuple，`department` 命中 **2** 条，`age < 30` 命中 **99** 条。
- Halloween 问题发现于 **1976** 年万圣节的 System R。

## 5. 工程视角

- **PostgreSQL**：执行器是 pull 模型，`ExecProcNode` 每个 tuple 调一次，`EXPLAIN (ANALYZE)` 的 `actual rows` 与 `loops` 能反推调用量。表达式默认解释执行，`jit=on` 时用 LLVM 编译谓词，由 `jit_above_cost` 一类阈值决定是否值得；短查询关掉 JIT 往往更快。
- **MySQL**：8.0 起执行器是 `RowIterator` 的 `Next()` 接口，本质仍是 Volcano；`EXPLAIN FORMAT=JSON` 的 `rows_examined_per_scan` 就是逐层流量。
- **DuckDB / ClickHouse**：向量化执行，batch 是列式 vector；`LIMIT` 在小结果集上仍可能先算完一个 batch。
- **Parquet / Snowflake**：row group statistics（即 zone map）最能减少读放大，代价是每页多存元数据。
- **线上症状**：`actual rows` 很小但 `actual time` 很高、栈很深，通常是逐 tuple 的表达式解释在烧 CPU；先看 `EXPLAIN (ANALYZE, BUFFERS)` 里 rows 偏差与 `loops`。

## 6. 常见误区

1. **「Volcano 慢在函数调用本身」** → 单次不慢，慢在调用次数与行数同阶；batch 化把次数除了一个常数。
2. **「向量化一定比编译快」** → 编译省解释器，向量化省调用；短查询是编译延迟占主导。
3. **「物化模型没人用」** → 点查只出几行时它最省，问题只在大中间结果。
4. **「顺序扫描没优化空间」** → 预取、bypass、zone map、压缩能把有效 IO 降一个量级。
5. **「LIMIT 只是少返回几行」** → pull 模型里整条 pipeline 提前终止，push 必须显式传播。
6. **「UPDATE 不影响扫描」** → 更新会移动 tuple，不记 RID 就触发 Halloween。

## 7. 自测

**Q1**：`Next()` 的调用次数由什么决定？为什么它是 OLAP 的瓶颈？
<details>答案：由输出与被过滤的行数决定，每要一条调一次。扫上亿行时 CPU 花在调用与分支上，而不是计算。</details>

**Q2**：向量化摊薄了调用，为什么还有「batch 变稀疏」的问题？
<details>答案：过滤丢掉 batch 内部分行。补满再交要向孩子继续要数据、可能破坏流水线；直接交稀疏 batch 则 SIMD 效率下降。</details>

**Q3**：物化模型在什么查询上反而比迭代器快？
<details>答案：只出几行的 OLTP 点查：每算子一次调用，且无大中间结果。</details>

**Q4**：编译执行省掉了什么？为什么不能无条件加速？
<details>答案：省掉遍历表达式树、按节点 switch、重复求常量。但 codegen 有编译延迟，短查询可能编译比执行还贵。</details>

**Q5**：zone map 与 Bloom filter 的区别？
<details>答案：zone map 存每页 min/max，对范围谓词有效；Bloom filter 判断 key 不存在，只对等值有效且有假阳性。</details>

**Q6**：为什么 `UPDATE` 要记住已修改的 RID？
<details>答案：更新可能移动 tuple，扫描算子会再次遇到并重复更新，记录 RID 后跳过即可。</details>

## 8. 与其它讲的关系

- 依赖：[第 06 讲](06-storage-models-compression.md) 的 NSM/DSM、[第 11 讲](11-sorting-aggregation.md) 的 `ORDER BY`、[第 12 讲](12-join-algorithms.md) 的 hash join build 侧。
- 被谁用：第 14 讲把算子并行化（exchange 包住 pipeline）；第 15–16 讲为物理算子估代价、选访问路径。
- 对照：Project #3 用迭代器模型实现 executor。

## 9. 术语速查

- `processing model` — 处理模型 — 控制流与数据流怎么跨算子传。
- `pipeline / breaker` — 流水线 / 断流算子 — 能否边算边交。
- `iterator / volcano` — 迭代器模型 — 每条 tuple 一次 `Next()`。
- `materialization` — 物化模型 — 每算子一次 `Output()`。
- `vectorization` — 向量化 — 一次交一批。
- `code specialization` — 代码特化 — 表达式树编译成机器码。
- `access method` — 访问方法 — 顺序 / 索引 / 多索引扫描。
- `zone map` — 区域索引 — 每页 min/max 跳读。
- `Halloween problem` — 万圣节问题 — 更新移动 tuple 致重复访问。
