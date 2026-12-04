# 06 · Storage Models & Compression（存储模型与压缩）

> CMU 15-445/645 · Fall 2025 · Lecture #06 · 2025-09-15
> 官方：[slides](https://15445.courses.cs.cmu.edu/fall2025/slides/06-storage3.pdf) · [notes](https://15445.courses.cs.cmu.edu/fall2025/notes/06-storage3.pdf) · [video](https://www.youtube.com/watch?v=yWnToWrskXE)
> 本地原文：`raw/text/notes-clean/06.txt` → 逐字重排；字幕 `raw/text/transcript-clean/06.txt`

**一句话**：关系模型只说「有哪些属性」，没说属性必须连续存放。OLTP 要一次拿整行，OLAP 只想扫少数列，于是有 NSM（行存）、DSM（列存）、PAX（页内混合）三种布局；列存再把同域数据压成 RLE、bitmap、delta、dictionary 等编码，让一次 I/O 带回更多有用行。

## 1. 问题从哪来

第 03、05 讲默认属性连续放一页，读一条记录搬整行。点查看起来划算，但分析查询往往只碰两三列，被迫读整行——100 字节宽的表只查 4 字节整数列，96% 的 I/O 浪费。

以 Wikipedia schema 为例：OLTP 是「按 pageID 取最新 revision」「更新 lastLogin」，每次只碰一两行；OLAP 是「统计 `.gov` 主机名按月的登录次数」，扫全部行、只用 `hostname` 和 `lastLogin`。同一 schema，最优布局相反。

## 2. 核心机制

### 2.1 先分清 workload

三种 workload：**OLTP** 短、重复、单实体，写多于读；**OLAP** 长、复杂、聚合，读大部分数据；**HTAP** 同一实例两者都跑，通常是妥协。判据是写重/读重 × 简单/复杂，模型由位置决定，不由产品名决定。

### 2.2 NSM：行存

所有属性按 tuple 连续放（row store），页是 4 KB 的常数倍。OLTP 友好：一次 fetch 拿整行，增删改只动一页，可配合 index-organized 做聚簇。扫描浪费：只读一列也搬整行，buffer pool 被污染；页内多值域，压缩难。

```
+--------------------------------------------------+
| header | slot array →                              |
|        | [tuple1: id|name|host|lastLogin]          |
|        | [tuple2: id|name|host|lastLogin]          |
|        | ...                       ← 从页尾向前长    |
+--------------------------------------------------+
```

### 2.3 DSM：列存

每列的值连续放（column store）。扫描只读需要的列，I/O 按投影裁剪；同列同值域，局部性好、压缩率高。代价是拼行：点查和更新要把各列片段缝回去。

两种缝合：**fixed-length offsets**（最常用）要求每列等长，第 i 个值在所有列都属于第 i 个 tuple，拼行只需相同 offset；**embedded tuple ids** 允许变长，但每个值多存一个 id、还要额外索引，课程说不要这么做。

```
列 A 页: [a0 a1 a2 a3 ...]   列 B 页: [b0 b1 b2 b3 ...]
            offset i 相同 ────────────┘   → 拼出 tuple i
```

### 2.4 PAX：页内混合

PAX 先横切成 row group，再在组内按列竖切成 column chunk。group 有自己的 header（chunk offset、编码、字典），文件有 global header 指向各 group。组内同列连续，压缩和扫描接近列存；同一行的列仍在同组，拼行只读几个 chunk。

### 2.5 压缩：前提与粒度

磁盘 I/O 是瓶颈，压缩让一次 I/O 带回更多 tuple，代价是 CPU。前提四条：**定长值**（否则无法用 offset 定位，例外是变长数据放独立 pool，如 TOAST）；尽量**延迟解压**（late materialization）；**无损**（有损只能由应用层决定）；**粒度**分 block、tuple、attribute、columnar，列存用第四级。

**朴素压缩**是 Deflate、LZ4、Snappy、Zstd 这类通用算法，工程上常选「压得稍差但快」的。MySQL 压缩整页、pad 到 2 KB 的幂后放进 buffer pool，读前解压，盲写先记进页头 mod log。它有两个死穴：范围受页大小限制，不懂语义、无法配合延迟物化。

### 2.6 列式编码

- **RLE**：连续相同值存 `(value, offset, length)`；要排序让相同值聚在一起，交替值反而变大。
- **bit-packing**：声明 32 位、实际只用 8 位的列按最小位宽存。**patching / mostly encoding** 是变体：多数值用 n 位，超出者进 patch 表，原位放哨兵（Redshift 叫 mostly-8）。
- **bitmap**：每个唯一值一张 bitmap，第 i 位表示第 i 个 tuple 是否等于它。基数低时极省，聚合可用位运算；基数高时比原数据还大，稀疏用 Roaring Bitmap。
- **delta**：只存与前值的差，基准放页首或全局（frame of reference）。时间戳这类单调列收益极大，还能再套 RLE。
- **dictionary**：最常用。值替换成定长 code，另存字典。范围查询要求**保序**，不能用普通哈希；新值插在中间要整块重编码，适合只读/批量导入。

```cpp
// code 必须与 value 同序，BETWEEN 才能直接比较 code
uint32_t Encode(const std::string& v) {
  auto it = dict_.lower_bound(v);              // dict_ 按 value 有序
  if (it != dict_.end() && it->first == v) return it->second;
  if (it != dict_.end()) return kNeedReencode; // 插在中间 → 整块重编
  dict_.push_back({v, next_code_++});          // 只有更大的值能拿新 code
  return next_code_ - 1;
}
```

## 3. 对比与权衡

| 维度 | NSM（行存） | DSM（列存） | PAX（页内混合） |
|---|---|---|---|
| 点查 | 一次 fetch 拿整行，最优 | 要拼多列，最差 | 读同 group 的几个 chunk |
| 大范围扫描 | 读入大量无关列 | 只读投影列，最优 | 接近列存 |
| 单行写入 | 改一页，最快 | 拆成 N 列写 N 处 | 改 group 内 N 个 chunk |
| 压缩 | 页内多值域，难 | 同值域，最容易 | 同 chunk 同值域 |
| 实现复杂度 | 低 | 中（拼行、更新） | 中高（两级元数据） |
| 什么时候选它 | OLTP、频繁更新、整行读取 | 只读分析、宽表只查少数列 | 要列存扫描又要能拼行（Parquet/ORC） |

| 编码 | 适合的数据 | 什么时候选它 |
|---|---|---|
| RLE | 长游程、已按该列排序 | 值重复率高且聚簇（状态、布尔、枚举） |
| bit-packing | 整数，实际值远小于声明宽度 | 自增 id、年龄、小范围计数 |
| patching / mostly | 绝大多数值很小、少量离群 | 有长尾但主体集中的列 |
| bitmap | 基数低的枚举 | 布尔标志、州/国家；基数高会膨胀 |
| delta | 单调或缓慢变化 | 时间戳、序列号、传感器读数 |
| dictionary | 重复字符串、低到中基数 | 通用首选；要求保序且数据基本不变 |

## 4. 关键数字

- 硬件页通常 4 KB；NSM 的页是 4 KB 的常数倍。
- 压缩页 pad 到 2 KB 的幂：1/2/4/8 KB（MySQL 例子，默认页 16 KB）。
- 压缩粒度四级：block、tuple、attribute、columnar。
- 字典的一个 code 是定长整数（实现里常见 32 位）。
- bitmap 大小与**基数**成线性关系，不是与行数。
- Parquet 的 row group 典型 100 万行，ORC 典型按 ~100 MB 切。

## 5. 工程视角

- **MySQL InnoDB**：默认 16 KB 页。`ROW_FORMAT=COMPRESSED` + `KEY_BLOCK_SIZE` 把页压到 1/2/4/8 KB；页头 modification log 吸收盲写，读时才解压回 16 KB。这是页级压缩，不是列式编码。
- **PostgreSQL**：没有页级压缩，只有属性级 TOAST——超长 `text`/`bytea` 挪到独立表单独压缩，主表留指针，查大字段因此多一次 I/O。
- **Parquet / ORC**：row group + column chunk + footer。footer 最后写，记录每个 chunk 的 offset、编码、字典和 min/max；查询先读 footer，用 min/max 跳过不相关的 group，再解压命中的 chunk。这是数据湖里列存加跳读的标准结构。
- **ClickHouse / Redshift**：`LowCardinality` 就是字典编码，Redshift 的 `mostly-8` 是 patching 的工业名。列存的排序键同时决定 RLE/delta 效果，选错压缩率会明显下降。
- **可执行的一条**：先算查询平均触及列宽 / 行宽；低于 20% 且几乎不更新，列存收益就确定。压缩率异常时先查排序键和字典基数，而不是换算法。

线上症状：行存跑分析查询，命中率掉、磁盘读升，多是无关列挤掉了缓存；列存做单行更新，延迟高且写放大。

## 6. 常见误区

1. **「列存一定更快」** → 只在「读少数列 + 大量行」时成立，点查和单行更新更慢。
2. **「压缩比越高越好」** → 解压要 CPU，块越大随机读放大越重；多数系统宁可选 LZ4/Snappy。
3. **「压缩一定省资源」** → 省 I/O、费 CPU，CPU 打满时开压缩可能更慢。
4. **「字典编码可以用哈希加速」** → 哈希打乱顺序，范围谓词无法在 code 上做，保序是硬约束。
5. **「PAX 就是列存」** → PAX 是组内列式，DSM 是整表列式；前者拼行便宜，后者扫描更彻底。

## 7. 自测

**Q1**：OLAP 在行存上浪费在哪？
<details>答案：行存按 tuple 连续放，读一列也要搬整行；宽表只查两列时，页空间和 buffer pool 被无关属性占掉，等于用 I/O 换不需要的字节。</details>

**Q2**：列存拼行的两种方式，各自代价？
<details>答案：fixed-length offsets 要求每列等长（变长先字典编码），拼行只需相同 offset；embedded tuple ids 允许变长，但每个值多存 id、还要额外索引。</details>

**Q3**：PAX 相对 DSM 的关键好处？
<details>答案：同一行的列在同一个 row group 内，拼行只读几个 chunk，不必跨文件跳；组内仍按列连续，保留压缩与扫描效率。</details>

**Q4**：压缩为什么要求定长值？
<details>答案：列存靠 offset 定位第 i 个值；长度不固定就无法用「base + i × width」算地址，只能退化成一值一索引。</details>

**Q5**：RLE 什么时候变大？
<details>答案：值交替、run length 都是 1 时，每个值要存 value + offset + length，比原数组还大；要先让相同值聚在一起，排序键选错就会踩坑。</details>

**Q6**：字典编码为什么不能用普通哈希？
<details>答案：哈希打乱 value 与 code 的顺序，`BETWEEN`、`<` 无法直接比较 code；必须用有序字典，必要时整块重编码。</details>

**Q7**：MySQL 的 mod log 解决什么矛盾？
<details>答案：压缩页读前要解压，但盲写不需要旧值；变更先记进页头 mod log、保持页压缩，等它满或需要读时再解压合并。</details>

## 8. 与其它讲的关系

- 依赖：[第 03 讲](03-database-storage-1.md) 的 page / slotted page，[第 05 讲](05-log-structured-storage.md) 的 tuple-oriented 与 index-organized。
- 被谁用：第 08 讲的 B+Tree 是行存上的索引；第 11、12 讲的排序与 join 在列存上代价完全不同；第 13、14 讲的向量化执行依赖列式批处理。
- 对照：Project #3 的 executor 处理行式 tuple，体会不到列存收益；想体验只能自己改 tuple 布局。

## 9. 术语速查

- `NSM` — 行式存储 — tuple 的属性连续。
- `DSM` — 列式存储 — 一列的值连续。
- `PAX` — 页内混合 — 行分组、组内按列。
- `row group / column chunk` — 行组 / 列块 — Parquet 的两级切分。
- `late materialization` — 延迟物化 — 先过滤，最后还原整行。
- `RLE` — 游程编码 — 相同值存 (值, 起点, 长度)。
- `bit-packing` — 位压缩 — 按实际位宽存整数。
- `patching` — 补丁编码 — 主体用窄位宽，离群值进 patch 表。
- `bitmap encoding` — 位图编码 — 每个唯一值一张位图，适合低基数。
- `delta encoding` — 差分编码 — 存与前值的差，适合单调列。
- `dictionary encoding` — 字典编码 — 值替换为定长且保序的 code。
