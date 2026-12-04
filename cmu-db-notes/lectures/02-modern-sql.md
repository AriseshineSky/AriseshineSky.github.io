# 02 · Modern SQL（现代 SQL）

> CMU 15-445/645 · Fall 2025 · Lecture #02 · 2025-08-27
> 官方：[slides](https://15445.courses.cs.cmu.edu/fall2025/slides/02-modernsql.pdf) · [notes](https://15445.courses.cs.cmu.edu/fall2025/notes/02-modernsql.pdf) · [video](https://www.youtube.com/watch?v=O5gU9NQjCAs)
> 本地原文：`raw/text/notes-clean/02.txt` → 逐字重排；字幕 `raw/text/transcript-clean/02.txt`

**一句话**：SQL 是 relational algebra 的工程外壳，但外壳加了三样代数里没有的东西——bag 语义（允许重复）、聚合/窗口的分组计算、以及嵌套查询与 CTE 的组合能力。这一讲把这些语法逐个映射回「DBMS 要扫几遍数据、能不能重写」，因为线上 SQL 的写法直接决定优化器有没有腾挪空间。

## 1. 问题从哪来

第 01 讲只给了算子代数，没有语法。SQL 的历史就是「声明式」工业化的过程：1971 年 IBM 做出 SQUARE，1972 年为 System R 做出 SEQUEL（Structured English Query Language），1980 年代改名 SQL；商用产品是 System/38（1979）、SQL/DS（1981）、DB2（1983）。ANSI 1986、ISO 1987 标准化。之后每几年一版：SQL:1999 正则/触发器、SQL:2003 XML/窗口/序列、SQL:2008 截断与排序、SQL:2011 时态表、SQL:2016 JSON、SQL:2023 属性图与多维数组。最低兼容门槛是 SQL-92，各家都有私有扩展。

关键差异在语义基础：relational algebra 用 set，SQL 用 **bag**（允许重复）。原因很实在——去重要排序或建哈希表，代价高，而多数查询不关心重复。所以 `SELECT cid FROM enrolled` 会返回重复行，去重必须显式 `DISTINCT`；`UNION` 也因此天生比 `UNION ALL` 贵。

## 2. 核心机制

### 2.1 聚合与 GROUP BY：把 bag 折叠成标量

聚合函数吃一袋 tuple，吐一个标量：`AVG / MIN / MAX / SUM / COUNT`。它们几乎只能出现在 `SELECT` 输出列表里。三种等价写法说明「聚合的是行数还是非 NULL 值个数」：

```sql
SELECT COUNT(*)   FROM student WHERE login LIKE '%@cs';  -- 行数
SELECT COUNT(login) FROM student WHERE login LIKE '%@cs'; -- 非 NULL 的 login 个数
SELECT COUNT(1)   FROM student WHERE login LIKE '%@cs';  -- 常量，等于行数
```

`COUNT/SUM/AVG` 支持 `DISTINCT`。一个 `SELECT` 可有多个聚合，但**非聚合列的值未定义**：`SELECT AVG(gpa), cid FROM ...` 里 `cid` 没有意义，多数系统报错，SQLite 随便挑一个；SQL:2023 的 `ANY_VALUE()` 把这种「随便挑」显式化。正确做法是把它放进 `GROUP BY`。

`GROUPING SETS` 让一条语句同时算多个分组（课程+成绩、课程、总计），避免用 `UNION ALL` 扫三遍数据。

`HAVING` 是对分组结果再过滤，相当于 `GROUP BY` 的 `WHERE`：`WHERE` 过滤行，`HAVING` 过滤组。notes 特意提醒示例里 `FROM enrolled AS e, student AS s WHERE e.sid = s.sid` 是 legacy 隐式连接，应写显式 `JOIN`；而且标准不允许在 `HAVING` 里引用 `SELECT` 的别名，要重复写 `AVG(s.gpa) > 3.9`（很多系统放宽了）。

### 2.2 窗口函数：不折叠行的聚合

窗口函数在相关的一组 tuple 上做滑动计算，但**不把行折叠成一条**。概念执行顺序是：分区 → 分区内排序 → 为每行开一个窗口 → 逐窗口算输出。

```sql
SELECT cid, sid,
       ROW_NUMBER() OVER (PARTITION BY cid ORDER BY grade) AS rn,
       RANK()       OVER (PARTITION BY cid ORDER BY grade) AS rk
FROM enrolled;
```

notes 标了一个 IMPORTANT：**`RANK` 在窗口排序之后计算，`ROW_NUMBER` 在排序之前计算**。因此同分时 `RANK` 并列且跳号，`ROW_NUMBER` 永远连续唯一。求「每门课第二名」必须用 `RANK`（`WHERE rk = 2`），用 `ROW_NUMBER` 会在并列时随机丢掉一个。

`OVER` 里可以只有 `PARTITION BY`（组内编号），也可以加 `ORDER BY`（保证确定性）。除聚合函数外，可用的特殊函数是 `ROW_NUMBER` 与 `RANK`。

### 2.3 嵌套查询、LATERAL 与 CTE

嵌套查询可出现在 `SELECT` 输出、`FROM`、`WHERE` 几乎任何位置。作用域规则是单向的：**内层能看见外层，外层看不见内层**。结果表达式有 `ALL / ANY / IN / EXISTS`：`IN` 等价于 `=ANY()`，`EXISTS` 只看有没有行，所以 `NOT EXISTS` 是「找没有对应记录」且不受 NULL 影响的安全写法。

`LATERAL` 让右侧子查询引用左侧当前行，语义是对左表每行跑一次子查询：

```sql
SELECT * FROM course AS c,
  LATERAL (SELECT COUNT(*) AS cnt FROM enrolled WHERE enrolled.cid = c.cid) AS t1,
  LATERAL (SELECT AVG(gpa) AS avg FROM student s JOIN enrolled e ON s.sid = e.sid
           WHERE e.cid = c.cid) AS t2
ORDER BY cnt ASC;
```

CTE 是 `WITH name AS (...)` 绑定的临时结果，作用域限于该查询；可以绑定列名、声明多个、加 `RECURSIVE` 后可自引用（notes 指出这让 SQL 在可证明意义上 Turing-complete）。递归 CTE 的形态是「种子行 UNION 递归步」：

```sql
WITH RECURSIVE cteSource (counter) AS (
  (SELECT 1)
  UNION
  (SELECT counter + 1 FROM cteSource WHERE counter < 10)
)
SELECT * FROM cteSource;
```

### 2.4 字符串与结果重定向

`LIKE` 的 `%` 匹配任意子串、`_` 匹配单字符；字符串用 `||` 拼接（MySQL 用 `CONCAT`）；SQL-92 规定大小写敏感、只用单引号，MySQL 两者都放宽。结果重定向用 `SELECT ... INTO new_table` 或 `INSERT INTO t SELECT ...`；`ORDER BY` 定顺序，`LIMIT / FETCH FIRST ... OFFSET` 取一段，没有 `ORDER BY` 时 `LIMIT` 的结果不稳定。

## 3. 对比与权衡

同一个需求「每门课的选课人数与平均 GPA」，有五种写法，代价和可重写性差别很大：

| 写法 | 扫描/物化代价 | 优化器可重写性 | 可读性 | 什么时候选它 |
|---|---|---|---|---|
| 相关子查询 | 外层每行触发一次内层，逻辑上 N 次扫描 | 中，可能被改写成 semi-join，也可能真按 N 次执行 | 中 | 小结果集的存在性判断，或子查询能命中索引时 |
| JOIN + GROUP BY | 一次扫描 + 哈希聚合 | 高，连接顺序可重排 | 中 | 明细量大、需要同时输出多列聚合 |
| 窗口函数 | 一次扫描 + 按分区排序 | 中，多个不同 `OVER` 会各自排序 | 高 | 排名、累计、环比，避免自连接 |
| LATERAL | 外层每行驱动一次内层 | 低，计划基本锁定为 nested loop | 高 | 每组取 Top-N（如每个用户最新一单） |
| CTE | 默认内联；`MATERIALIZED` 则物化 | 中，物化会成为优化屏障 | 高 | 同一子结果被引用多次，或要强制只算一次 |

选择原则：先问「这份中间结果要被读几次」。读一次就用内联子查询或 CTE，让谓词推下去；读多次且重算昂贵才物化。LATERAL 不是性能工具，而是「必须逐行求值」时的表达手段。

## 4. 关键数字

- SQUARE 1971、SEQUEL 1972；System/38 1979、SQL/DS 1981、DB2 1983。
- ANSI 标准 1986，ISO 1987；当前标准 SQL:2023，最低兼容门槛 SQL-92。
- 窗口函数进入标准是 SQL:2003（slides 把 Windows 列在 SQL:2003）。
- 各系统的 `LIKE` 大小写行为、`OFFSET` 的实现代价，本讲原文未展开。

## 5. 工程视角

**窗口函数在 PostgreSQL 里是一个 `WindowAgg` 节点**，其下通常挂 `Sort`。

```
WindowAgg  (PARTITION BY cid ORDER BY grade)
  -> Sort  (cid, grade)
       -> Seq Scan on enrolled
```

就说明多了一次全量排序；若 `work_mem` 不够，`Sort` 会显示 `external merge Disk`。一条查询写五个不同 `OVER`，往往是五次排序。

**LATERAL 在计划里表现为 `Nested Loop`**，右侧是参数化子计划。它是「每个用户取最新一单」的正解（配合 `(user_id, created_at)` 索引），但左表百万行而索引缺失时会退化成百万次全表扫描；看 `loops` 是否爆炸即可定位。

**CTE 的物化是版本敏感行为**。PostgreSQL 12 之前 CTE 一律物化，等于强制优化屏障；12 之后默认可内联，需要旧行为要写 `MATERIALIZED`。这解释了「升级后同一条 SQL 突然变慢」。

**深分页是 OFFSET 的固有代价**：`LIMIT 20 OFFSET 100000` 必须先产生并丢弃前 100000 行；keyset 分页（`WHERE id > :last ORDER BY id LIMIT 20`）把它变成一次索引范围扫描。

**`LIKE '%x'` 用不上 B+Tree**（前缀不确定），`LIKE 'x%'` 才可以（C collation 下）；中缀匹配应上 trigram（`pg_trgm`）或全文索引。

可执行建议：把 `EXPLAIN (ANALYZE, BUFFERS)` 当 SQL 的单测，重点看 `Sort` 是否落盘、`Nested Loop` 的 `loops` 是否爆炸、`Rows Removed by Filter` 是否远大于输出行数。

## 6. 常见误区

1. **「`COUNT(1)` 比 `COUNT(*)` 快」** → 三者等价，优化器都改写成行计数；真正慢的是全表扫描。
2. **「`LIMIT` 能加速查询」** → 只有配合 `ORDER BY` 且能走索引时才是 early stop；否则仍要算完整个结果再截断。
3. **「`ROW_NUMBER` 和 `RANK` 可以互换」** → 有并列值时结果不同，且 notes 明确指出两者计算时机不同（排序前 vs 排序后）。
4. **「CTE 一定只算一次」** → 现代优化器默认内联，可能被重复计算；要只算一次需显式 `MATERIALIZED`（PostgreSQL 语法）。
5. **「`NOT IN` 和 `NOT EXISTS` 等价」** → 子查询含 NULL 时 `NOT IN` 返回空集，`NOT EXISTS` 不受影响。

## 7. 自测

**Q1. relational algebra 用 set，SQL 用 bag，这个选择带来什么后果？**

<details>
答案：默认不去重，省掉排序/哈希开销；代价是可能返回重复行、`UNION` 更贵，去重必须显式 `DISTINCT`。
</details>

**Q2. `SELECT AVG(gpa), cid FROM enrolled` 为什么不合法？**

<details>
答案：`cid` 不在聚合里也不在 `GROUP BY` 里，其输出值未定义。正确做法是 `GROUP BY cid`，或用 SQL:2023 的 `ANY_VALUE(cid)` 显式声明「随便取一个」。
</details>

**Q3. 「每门课第二名」为什么必须用 `RANK` 而不是 `ROW_NUMBER`？**

<details>
答案：`RANK` 在窗口排序后计算，并列名次相同且后续跳号；`ROW_NUMBER` 在排序前编号，永远连续唯一。用 `ROW_NUMBER` 在并列时会任意丢弃一个「第二名」。
</details>

**Q4. `WHERE` 和 `HAVING` 的分工是什么？**

<details>
答案：`WHERE` 在分组前过滤行，`HAVING` 在分组后过滤组。把聚合条件写进 `WHERE` 会直接报错；把行级条件写进 `HAVING` 会让更多行参与分组，白白多算。
</details>

**Q5. `LATERAL` 与普通子查询的本质区别？**

<details>
答案：普通 `FROM` 子查询不能引用同级左表的列；`LATERAL` 可以，语义是对左表每行执行一次右侧子查询，计划上通常是参数化 nested loop。
</details>

**Q6. `GROUPING SETS` 相比三条 `UNION ALL` 省了什么？**

<details>
答案：只扫一遍数据。三条查询要各扫一次表、各做一次聚合；`GROUPING SETS` 在一次扫描中按多套分组键输出，代价从 3 次扫描降到 1 次。
</details>

## 8. 与其它讲的关系

- **依赖**：第 01 讲的关系代数算子（σ π γ ⋈）是这些语法的语义底座。
- **被谁用**：第 09-10 讲的 executor 要实现 aggregation（hash/sort）与 window；第 11-12 讲的 optimizer 要处理子查询解耦（subquery unnesting）与 CTE 内联；第 13 讲之后的事务语义决定窗口函数看到哪个快照。
- **对照**：Project #3 的 aggregation executor 对应本节 `GROUP BY`；Homework #1 用 DuckDB 写分析查询，练的正是聚合、窗口、CTE 三件套。

## 9. 术语速查

- `bag` — 袋 — 允许重复的无序集合，SQL 的默认语义。
- `aggregate function` — 聚合函数 — 一袋 tuple 折叠成一个标量。
- `GROUP BY` — 分组 — 按列值把行分区，每组产出一行。
- `GROUPING SETS` — 分组集合 — 一条语句算多套分组，只扫一遍。
- `HAVING` — 组过滤 — 作用在聚合结果上的 `WHERE`。
- `window function` — 窗口函数 — 不折叠行的滑动聚合。
- `PARTITION BY` — 窗口分区 — 决定窗口函数的作用范围。
- `LATERAL` — 相关连接 — 右侧子查询可引用左侧当前行，逐行求值。
- `CTE` — 公共表表达式 — `WITH` 绑定的查询内临时结果。
- `RECURSIVE` — 递归 CTE — 自引用，可表达传递闭包。
