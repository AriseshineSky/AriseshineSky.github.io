# 01 · Relational Model & Algebra（关系模型与关系代数）

> CMU 15-445/645 · Fall 2025 · Lecture #01 · 2025-08-25
> 官方：[slides](https://15445.courses.cs.cmu.edu/fall2025/slides/01-relationalmodel.pdf) · [notes](https://15445.courses.cs.cmu.edu/fall2025/notes/01-relationalmodel.pdf) · [video](https://www.youtube.com/watch?v=7NPIENPr-zk)
> 本地原文：`raw/text/notes-clean/01.txt` → 逐字重排；字幕 `raw/text/transcript-clean/01.txt`

**一句话**：这一讲定义 DBMS 的逻辑层契约——数据以 relation（无序集合）表达、约束由 schema 声明、查询用 declarative 的 relational algebra 描述，使 DBMS 能独立决定物理布局与执行顺序。后面的 buffer pool、B+Tree、优化器都在兑现这份契约。

## 1. 问题从哪来

朴素方案是把音乐商店存成 `artists.csv` 和 `albums.csv`，应用自己 `readline/split(',')`，找 GZA 的出道年份就遍历每行比较 `record[0]`。它把责任全推给应用：专辑里的 artist 字符串和 artists 文件写法对不上怎么办？一个字段装不下多个 artist 怎么办？删掉 artist 后专辑变成悬空引用怎么办？第二个应用要重写解析；两个线程同写一个文件谁赢？崩溃时文件可能停在半条记录；多机复制没有一致性机制。

更早的 1960 年代 DBMS（IDS、IMS、CODASYL）把「怎么找」写进查询：过程式代码显式指定访问路径与遍历顺序（`FIND ... WITHIN ...`）。致命点是执行顺序被硬编码进业务代码：今天先遍历 artists 更快，一年后数据量翻转，同一段代码就慢到不可用。数据分布会变，写死的计划不会变；Codd 在 IBM 看到的正是每次改物理层、上层应用就得重写。

## 2. 核心机制

关系模型的三根支柱（notes 明确列为 structure / integrity / manipulation）：

1. **Structure**：relation 是 attribute 的无序集合，每个 attribute 有一个 domain。无序是后面一切优化的法律依据——DBMS 可以按任意物理顺序存放 tuple，因为语义不承诺顺序。
2. **Integrity**：constraint 是任何实例都必须满足的用户定义条件，可作用于单条 tuple（`CHECK (year > 1900)`），也可跨 relation（foreign key）；DBMS 拒绝违反它的修改。最常见是 unique key 与 referential constraint。
3. **Manipulation**：通过 relation（集合）访问数据的 declarative API，程序员只说结果，DBMS 决定计划。

配套定义：tuple 是一组 attribute 取值；`NULL` 表示「未定义」，不是 0 也不是空串；primary key 唯一标识一条 tuple，未定义时有些 DBMS 自动建内部主键（`IDENTITY` / `SEQUENCE` / `AUTO_INCREMENT`）；foreign key 表示本 relation 的 attribute 映射到另一个 relation 的 tuple，通常等于对方主键。

data independence 是这套设计的回报，分三层：

```
Application            <- 只看到 external schema（views）
   |
External Schema        <- 视图：隐藏列、裁剪行
Logical Schema         <- 表、列、类型、约束
Physical Schema        <- 文件、页、extent、索引
   |
Database Storage
```

物理层换格式不破坏逻辑层，逻辑层加列不破坏视图。

### 其它 data model（notes §7）

notes 末尾还讲了两个模型：document 用 JSON 把嵌套对象放进一条记录，省掉 join，但会重蹈 flat file 的完整性问题；vector 是一维数组加 ANN 索引（HNSW、IVFFlat），关系库多用扩展（如 pgvector）支持。

## 3. 关系代数：把「要什么」写成算子链

每个算子吃一个或多个 relation，吐一个新 relation，可链式组合：

| 算子 | 语义 | SQL 对应 | 主要代价 | 什么时候选它 |
|---|---|---|---|---|
| σ 选择 | 按谓词过滤 tuple | `WHERE` | 全扫或走索引，取决于谓词是否 sargable | 谓词能落到 `col op const` 时优先下推到扫描层 |
| π 投影 | 只保留指定 attribute，可重排、可算派生值 | `SELECT` 列表 | 需重排字节，可能去重 | 宽表只取几列时必用；列存里直接决定读多少 |
| ∪ 并 | 出现在任一输入中的 tuple | `UNION` | 需去重（排序或哈希） | 多来源同构数据合并；确定无重复时用 `UNION ALL` 省去重 |
| ∩ 交 | 同时出现在两个输入 | `INTERSECT` | 去重 + 匹配 | 语义是「两边都存在」，实际常改写成 `EXISTS` 半连接 |
| − 差 | 在左不在右 | `EXCEPT` | 去重 + 反连接 | 找「没有对应记录」的集合，但反连接通常更快 |
| × 积 | 所有组合 | `CROSS JOIN` | 输出 `|R|*|S|`，爆炸 | 只在后面紧跟选择谓词、优化器能转成 join 时出现 |
| ⋈ 连接 | 共享 attribute 值相等的组合 | `JOIN ... ON/USING` | 取决于算法（NLJ/hash/sort-merge） | 多表查询的核心，代价由连接顺序与算法决定 |

`∪ / ∩ / −` 要求两边 attribute 按名字完全一致，这是 `UNION` 报错来源。slides 另列导出算子：rename `ρ`、assignment、duplicate elimination `δ`、aggregation `γ`、sorting `τ`、division `R / S`。

关键观察：关系代数只规定「先做哪个高层步骤」，不规定物理执行。`σ(b=102)(R ⋈ S)` 与 `R ⋈ (σ(b=102)(S))` 结果相同，但若 S 有十亿条而只有一条满足，后者快几个数量级。选哪个不该由写查询的人决定——他不知道当前数据分布。这就是 declarative 的意义。

在 BusTub 这类系统里，算子链最终变成 executor 树，每个节点暴露 `Next()`：

```cpp
// 结构示意：σ + π 的最小流水线，tuple-at-a-time
class FilterExecutor : public Executor {
  bool Next(Tuple *tuple, RID *rid) override {
    while (child_->Next(tuple, rid)) {              // 从孩子拉一条
      if (predicate_->Evaluate(tuple)) return true; // 谓词真才向上交付
    }
    return false;                                    // 孩子耗尽
  }
  std::unique_ptr<Executor> child_;
  std::unique_ptr<Predicate> predicate_;
};
```

两个事实：过滤逐条做（所以谓词下推收益巨大），投影是零 IO 的纯 CPU 操作（所以列裁剪只对列存和覆盖索引有 IO 收益）。

## 4. 关键数字

- 1969 年 Codd 提出关系模型；1974 年 5 月 Ann Arbor 的 ACM SIGFIDET 会议上，CODASYL 派与关系派正面辩论（notes 与 slides 都提到）。
- `n-ary relation` = n 列的表；关系代数有 7 个基本算子。
- SQL-92 是「声称支持 SQL」的最低门槛；当前标准是 SQL:2023。
- 页大小、fanout、扫描吞吐等具体性能数字本讲原文未展开，留给第 03 讲。

## 5. 工程视角

catalog 就是关系模型的自描述。PostgreSQL 把 schema 存成表：`pg_class` 一行一个表/索引，`pg_attribute` 一行一列（`attnum` 决定字节布局顺序），`pg_constraint` 存约束类型。`\d+` 不是魔法，是三条 join：

```sql
SELECT c.relname, a.attname, a.attnotnull
FROM pg_class c JOIN pg_attribute a ON a.attrelid = c.oid
WHERE c.relname = 'orders' AND a.attnum > 0;
```

external schema 就是 view。常见做法是物理表加列改名，靠 view 维持旧应用的列名顺序。风险是 view 会被内联展开，嵌套三层之后计划可能完全不同——排查慢查询要对基表语句做 `EXPLAIN`。

线上症状：谓词不 sargable。σ 在物理层只有 `col op const` 能走 B+Tree；`WHERE date(created_at) = '2025-08-25'` 或 `upper(name) = 'GZA'` 都会退化成全表扫描。PostgreSQL 用表达式索引 `CREATE INDEX ON t (date(created_at))`，MySQL 8 用函数索引；依据是 `EXPLAIN` 里出现 `Seq Scan`，以及 `pg_stat_user_tables.seq_scan` 上涨。

可执行建议：等价改写交给优化器，但用 `EXPLAIN (ANALYZE, BUFFERS)` 验证。若 `Filter` 挂在 `Seq Scan` 之上而非 `Index Cond`，说明 σ 没被下推成索引条件，此时才改 SQL 或加索引。

## 6. 常见误区

1. **「relation 就是表，所以行有顺序」** → relation 无序，SQL 结果无序，除非写 `ORDER BY`。后果：`LIMIT` 不带排序，翻页时记录重复或丢失。
2. **「NULL 等于空串/0」** → `NULL = NULL` 是 `UNKNOWN` 不是 `TRUE`。后果：`WHERE col != 'x'` 漏掉所有 `col IS NULL` 的行。
3. **「主键就是聚簇索引」** → 主键是逻辑约束；是否按它物理排序看引擎（InnoDB 聚簇，PostgreSQL 堆表不是，除非 `CLUSTER`）。
4. **「关系代数只是理论」** → 优化器每条规则（谓词下推、投影裁剪、join 重排）都是等价变换；看不懂计划往往因为没把 SQL 映射回算子树。
5. **「约束越多越安全」** → 外键每次写入回查父表，引入额外索引查找与锁，批量导入时成为瓶颈。

## 7. 自测

**Q1. relation 无序这一点给 DBMS 什么具体自由？**

<details>
答案：可任意决定 tuple 物理顺序，因此能按插入顺序堆放、按主键聚簇或按列切分；同时意味着 SQL 结果默认无序，依赖顺序的输出必须显式 `ORDER BY`。
</details>

**Q2. 两个 σ 位置不同的等价写法，为什么代价不同？**

<details>
答案：选择对连接满足分配律，结果集相同；差别在中间结果大小。前者先物化整个连接结果再过滤，后者先把 S 缩到 1 行。代价取决于 S 的基数与选择率，正是优化器用统计信息估的东西。
</details>

**Q3. 为什么 `∪ / ∩ / −` 要求两边 attribute 一致，而 `×` 不要求？**

<details>
答案：集合运算按 tuple 整体比较，必须同构才能定义「同一个 tuple」；笛卡尔积是拼接，输出是两边 attribute 的并集。
</details>

**Q4. data independence 隔离了什么？举例说明。**

<details>
答案：隔离逻辑 schema 与物理布局。例如把 heap file 改成按主键聚簇、或给某列加 B+Tree 索引，SQL 一字不改，只是计划从 Seq Scan 变成 Index Scan。
</details>

**Q5. 为什么 CODASYL 风格查询会随数据增长失效？**

<details>
答案：访问路径与遍历顺序硬编码在应用代码里。数据规模或分布变化后，原本最优的嵌套遍历变成最差，代码不会自动调整，只能人工重写。
</details>

**Q6. `NOT IN` 为什么会返回空？**

<details>
答案：子查询结果含 NULL 时，`x NOT IN (...)` 对每行可能是 `UNKNOWN`，过滤掉全部行。改用 `NOT EXISTS` 或确保列 `NOT NULL`。
</details>

## 8. 与其它讲的关系

- **依赖**：无，这是全课程地基，只用到「集合」与「声明式」两个概念。
- **被谁用**：第 02 讲把 relational algebra 落到 SQL 语法（聚合、窗口、CTE）；第 09-10 讲的 query execution 把算子树编译成 executor；第 11-12 讲的 optimizer 就是在等价表达式里挑代价最低的那个。
- **对照**：Project #3 实现 seq scan、filter、projection、join、aggregation，正是本讲算子表的落地；Project #1 的 buffer pool 决定算子每次 `Next()` 是否打磁盘。

## 9. 术语速查

- `data model` — 数据模型 — 描述数据的概念集合；schema 是它在某个库里的具体落地。
- `relation` — 关系 — 无序 tuple 集合，等价于表；无序性是优化自由度的来源。
- `tuple` — 元组 — 一行，是对 attribute 的一组取值。
- `domain` — 域 — 某个 attribute 的合法取值范围。
- `primary key` — 主键 — 唯一标识 tuple；逻辑约束，不等于物理聚簇。
- `foreign key` — 外键 — 跨 relation 的引用完整性约束，写入时要回查父表。
- `constraint` — 约束 — 任何实例都必须满足的条件，违反即拒绝修改。
- `relational algebra` — 关系代数 — σ π ∪ ∩ − × ⋈ 组成的算子代数，SQL 的执行语义基础。
- `data independence` — 数据独立性 — 物理层变动不破坏逻辑层与应用。
- `declarative query` — 声明式查询 — 只说结果不说步骤，是优化器存在的前提。
