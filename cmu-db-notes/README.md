# CMU 15-445/645 · Intro to Database Systems 学习资料包

把 CMU 的数据库系统课（Andy Pavlo 主讲）整套搬到了本地：**25 讲官方 slides、24 讲官方 notes（第 25 讲只有 slides）、25 讲 YouTube 英文字幕、25 篇中文深度笔记**，外加一张把整门课串起来的知识地图。视频音频一概不存，只留文字。

- 课程：**15-445/645 Database Systems, Fall 2025**（<https://15445.courses.cs.cmu.edu/fall2025/>）
- 抓取日期：2026-12-04。之所以选 Fall 2025 而不是更新的 Fall 2026：**Fall 2026 的课堂视频只放在 Panopto 上，没有 YouTube 字幕**；Fall 2025 是「官方 PDF 齐全 + YouTube 有完整英文字幕」的最新一学期。
- 版权：slides / notes 版权归 CMU 与作者，这里仅为个人学习留档，不要转载分发。

## 目录结构

```
cmu-db-notes/
├── README.md              ← 你正在读：知识地图 + 25 讲索引 + 阅读路线
├── GLOSSARY.md            ← 全课程术语表（130 余条，中英对照 + 一句话辨析）
├── lectures/              ← 25 篇中文深度笔记（每篇 1.2k-2.2k 汉字，带自测题）
│   ├── 01-relational-model.md
│   ├── ...
│   └── 25-systems-potpourri.md
└── raw/                   ← 原始资料，公式化、可重跑
    ├── manifest.md        ← 每讲的官方链接 + 本地文本路径
    ├── lectures.json      ← 讲次元数据（标题/日期/slug/PDF/视频 ID/指定阅读章节）
    ├── schedule-fall2025.html
    ├── pdf/slides/NN.pdf  ← 官方 slides 原件
    ├── pdf/notes/NN.pdf   ← 官方 notes 原件（比 slides 更完整的文字版讲义）
    ├── text/slides-clean/NN.txt       ← slides 抽取 + 连字修复 + 段落重排
    ├── text/notes-clean/NN.txt        ← notes 同上（写笔记的事实来源）
    ├── text/transcript/NN.en.txt      ← 字幕原始 cue（带时间戳）
    ├── text/transcript-clean/NN.txt   ← 字幕去重叠 + 合并成 45 秒段（可 grep）
    ├── TEMPLATE.md                    ← 逐讲笔记的写作规范（文件髂架 + 质量门槛 + 自查表）
    ├── fetch_transcript.mjs           ← 抓字幕
    ├── clean_transcript.py            ← 字幕清洗
    └── fix_pdf_text.py                ← PDF 文本连字乱码修复
```

`raw/pdf/` 与 `raw/text/` 已被 `.gitignore` 忽略（总计约 85 MB，只留在本地）；`lectures/`、`GLOSSARY.md`、`raw/*.py|mjs|json|md` 进仓库，页面上点开就是 GitHub 上的原文。

## 知识地图：一条 SQL 的一生

把 25 讲按「数据在系统里怎么流动」重排，而不是按上课顺序：

```
                         ┌──────────────────────────────────────────────┐
   应用 / SQL 文本  ───▶ │ Parser → Binder → 逻辑计划 → 优化器 → 物理计划 │ 15 16
                         └───────────────────┬──────────────────────────┘
                                             │  算子树（迭代器 / 向量化 / 编译）
                         ┌───────────────────▼──────────────────────────┐
                         │      执行引擎：扫描 · 排序 · 聚合 · 连接      │ 11 12 13 14
                         └───────────────────┬──────────────────────────┘
                                             │  按 RID 取 tuple / 走索引
                         ┌───────────────────▼──────────────────────────┐
                         │  访问方法：heap scan · B+Tree · hash · 其他索引│ 07 08 09 10
                         └───────────────────┬──────────────────────────┘
                                             │  page_id
                         ┌───────────────────▼──────────────────────────┐
                         │  Buffer Pool：page table / dirty / pin / LRU  │ 04
                         └───────────────────┬──────────────────────────┘
                                             │  4KB-16KB page
                         ┌───────────────────▼──────────────────────────┐
                         │ 存储：slotted page · 行存/列存 · LSM · 压缩   │ 03 05 06
                         └───────────────────┬──────────────────────────┘
                                             │  fsync / O_DIRECT
                                        磁盘 / SSD / 对象存储
        ─────────────────────────────────────────────────────────────────
        横切关注点：
          事务与并发  ACID → 可串行化 → 2PL / TO / OCC / MVCC     17 18 19 20
          持久与恢复  WAL → checkpoint → ARIES 三阶段              21 22
          横向扩展    分区 · 复制 · 2PC · Paxos/Raft · HTAP         23 24
          底层模型    关系模型 / 关系代数 / SQL 语义               01 02
          系统总览    同一层里不同系统的取舍                       25
```

一句话版本：**01/02 定义「问什么」，03-06 定义「存在哪」，07-10 定义「怎么找」，11-14 定义「怎么算」，15/16 定义「怎么选方案」，17-22 定义「multiple 人/机器/崩溃同时来怎么办」，23/24 把这套东西摊到多机上，25 收网。**

## 25 讲索引

「难度」是理解难度，「必读」是对后端工程师的性价比（★ 必读 / ○ 值得读 / △ 可跳）。

| # | 主题 | 一句话 | 难度 | 必读 |
|---|---|---|---|---|
| [01](./lectures/01-relational-model.md) | Relational Model & Algebra | relation 是无序集合、schema 是声明、查询是声明式代数——DBMS 拿到自由裁量权 | 低 | ○ |
| [02](./lectures/02-modern-sql.md) | Modern SQL | bag 语义、聚合/窗口、CTE/LATERAL：语法怎么决定「扫几遍数据」 | 低 | ○ |
| [03](./lectures/03-database-storage-1.md) | Database Storage I | page / heap file / slotted page / RID：一个字节从磁盘到 CPU 穿过几层 | 中 | ★ |
| [04](./lectures/04-memory-management.md) | Memory Management | buffer pool：page table + dirty + pin + 替换策略，以及 LRU-K/CLOCK 为什么存在 | 中 | ★ |
| [05](./lectures/05-log-structured-storage.md) | Database Storage II | LSM：memtable → SSTable → compaction，写放大/读放大/空间放大三笔账 | 中 | ★ |
| [06](./lectures/06-storage-models-compression.md) | Storage Models & Compression | NSM / DSM / PAX 与 RLE / bitmap / delta / dictionary：列存为什么快 | 中 | ★ |
| [07](./lectures/07-hash-tables.md) | Hash Tables | 动态哈希（extendible / linear）在 DBMS 里当 page table、join build 侧、聚合中间表 | 中 | ○ |
| [08](./lectures/08-b-plus-trees.md) | Indexes & Filters I | B+Tree 不变量、分裂/合并、fanout 算例——Project #2 的题目 | 高 | ★ |
| [09](./lectures/09-index-families.md) | Indexes & Filters II | skip list、trie、inverted index、vector index（IVF/HNSW）、bloom filter | 中 | ○ |
| [10](./lectures/10-index-concurrency-control.md) | Index Concurrency Control | latch ≠ lock；latch crabbing、乐观/悲观、Blink-Tree | 高 | ★ |
| [11](./lectures/11-sorting-aggregation.md) | Sorting & Aggregation | 外部归并排序的趟数公式、排序聚合 vs 哈希聚合 | 中 | ★ |
| [12](./lectures/12-join-algorithms.md) | Joins Algorithms | NLJ / block NLJ / index NLJ / sort-merge / hash：IO 数量级差三到四位 | 高 | ★ |
| [13](./lectures/13-query-execution-1.md) | Query Execution I | 迭代器 vs 向量化 vs 编译执行，开销到底花在哪 | 中 | ★ |
| [14](./lectures/14-query-execution-2.md) | Query Execution II | 进程/线程模型、exchange 算子、morsel 调度、NUMA | 中 | ○ |
| [15](./lectures/15-query-optimization-1.md) | Optimization I | 逻辑计划 → 物理计划：启发式重写、代价模型、统计信息 | 高 | ★ |
| [16](./lectures/16-query-optimization-2.md) | Optimization II | Selinger DP、直方图/采样、三个假设一破就选错计划 | 高 | ★ |
| [17](./lectures/17-concurrency-control-theory.md) | Concurrency Control Theory | 冲突可串行化、依赖图判环、strict/recoverable 的准确定义 | 高 | ★ |
| [18](./lectures/18-two-phase-locking.md) | Two-Phase Locking | 2PL 四变体、wait-die/wound-wait、意向锁、InnoDB 行锁与间隙锁 | 高 | ★ |
| [19](./lectures/19-timestamp-ordering.md) | Timestamp Ordering | T/O 读写校验、Thomas Write Rule、OCC 三阶段 | 高 | ○ |
| [20](./lectures/20-mvcc.md) | MVCC | 三种版本存储、快照隔离、write skew 与 SSI | 高 | ★ |
| [21](./lectures/21-write-ahead-logging.md) | Database Logging | WAL 三条协议、LSN 水位、steal/force 四象限、checkpoint 抖动 | 高 | ★ |
| [22](./lectures/22-crash-recovery.md) | Database Recovery | ARIES：analysis → redo → undo，ATT/DPT/CLR 各管什么 | 很高 | ★ |
| [23](./lectures/23-distributed-databases-1.md) | Distributed DB I | 分区策略、一致性哈希、主从复制、同步 vs 异步 | 高 | ★ |
| [24](./lectures/24-distributed-databases-2.md) | Distributed DB II | 2PC 的阻塞与单点、Paxos/Raft、CAP/PACELC、Percolator/Calvin | 高 | ○ |
| [25](./lectures/25-systems-potpourri.md) | Final Review + Potpourri | 全课程层次图 + PG/MySQL/ClickHouse/Redis 的取舍对照 | 中 | ★ |

## 三条阅读路线

**A. 后端工程师的「够用」路线**（约 12 讲，2-3 个晚上）
`03 → 04 → 08 → 11 → 12 → 13 → 15 → 16 → 17 → 18 → 20 → 21 → 22`
目标：看懂 `EXPLAIN` 里每个算子的来历，知道慢查询是「选错计划」「buffer pool 不够」「锁等待」还是「checkpoint 抖动」，并能对着参数名讲出机制。

**B. 完整通读**（按上课顺序，01 → 25）
适合要动手做 BusTub Project，或者准备写存储引擎的人。每讲读完做 §7 自测，答不上来就回 §2。

**C. 专题深挖**
- 存储引擎：03 04 05 06 + 08 + 21 22（做 KV 存储、改 RocksDB 参数、自研引擎）
- 查询性能：07 08 09 10 11 12 13 14 15 16（做 OLAP、调大查询）
- 事务与正确性：17 18 19 20 21 22（做支付/账务、排查死锁与幻读）
- 分布式：03 04 + 17-22 + 23 24（做分库分表、TiDB/CockroachDB 类系统）

## 同一层上，不同系统的选择

读完前 22 讲，这张表应该能自己填出来；用来检验是否真的建立起了「层」的概念：

| 层 | PostgreSQL | MySQL / InnoDB | RocksDB / LSM 系 | 其它 |
|---|---|---|---|---|
| 页与缓冲 | 8 KB 页，clock sweep，`shared_buffers` | 16 KB 页，两段式 LRU（old/young） | block cache + bloom filter | Oracle：buffer cache + LRU 链 |
| 记录布局 | slotted page（item pointer + tuple） | 聚簇索引的 B+Tree 叶子即数据行，无 slot array | key-value，按 block 前缀压缩 | Parquet/ORC：列块 + min/max + 字典 |
| 主索引 | nbtree（Lehman-Yao，带 high key） | 聚簇主键索引 + 二级索引存主键 | 无（LSM 自身即索引） | SQLite：B-Tree 表 + 索引 |
| 并发控制 | MVCC（tuple 上 xmin/xmax）+ SSI | MVCC（undo log 拼旧版本）+ next-key lock | 单写者或外部锁 | VoltDB/H-Store：确定性 OCC |
| 日志与恢复 | WAL segment + checkpoint + `full_page_writes` | redo log 环形缓冲 + undo 回滚 + binlog | WAL + MANIFEST | Spanner：Paxos 组 + TrueTime |
| 分布式 | 逻辑复制 / Citus 扩展分片 | 半同步复制、组复制、Vitess 分片 | 只做单机引擎 | TiKV：Raft + Percolator；CockroachDB：Raft + 时间戳串行化 |
| 向量/全文 | pgvector（IVF/HNSW）、GIN/tsvector | 全文索引（倒排）、无原生向量 | 前缀 bloom | ES/Lucene：倒排 + posting 压缩 |

## 怎么用 `raw/` 里的原始资料

- **要核对某句结论**：`grep -n "关键词" raw/text/notes-clean/NN.txt`；notes 是文字版讲义，比 slides 更完整。
- **要看 Andy 的现场例子/吐槽**：`grep -rn "关键词" raw/text/transcript-clean/`；字幕是口语，只当补充，别当定义。
- **要看图**：`raw/pdf/slides/NN.pdf`（B+Tree 分裂、ARIES 三阶段、2PC 消息流都在 slides 图里）。
- **改完想重新生成文本**：

```bash
cd cmu-db-notes/raw
# 1) 官方 PDF（重新下载某一讲）
curl -o pdf/notes/08.pdf https://15445.courses.cs.cmu.edu/fall2025/notes/08-indexes1.pdf
pdftotext -layout pdf/notes/08.pdf text/notes/08.txt
python3 fix_pdf_text.py text/notes/08.txt text/notes-clean/08.txt   # 修连字 + 段落重排
# 2) YouTube 字幕
node fetch_transcript.mjs u7ii_Lvm9rM text/transcript/08.en.txt en
python3 clean_transcript.py text/transcript/08.en.txt text/transcript-clean/08.txt
```

`fix_pdf_text.py` 修的是 CMU notes 的一个特有问题：PDF 的 ToUnicode 映射把连字错位成 ASCII（`Th`→`!`、`tt`→`”`、`ffi`→`#`、`fi`→`$`、`ff`→`%`），不修的话 `grep "There"` 一条也搜不到。

## 这套笔记的定位

- 不是官方讲义翻译：**以官方 notes 为骨架重写**，补上「为什么这么设计」「线上会看到什么现象」「和哪个真实系统对应」。
- 每篇都有 §6 常见误区与 §7 自测（答案折叠），适合当复习卡片。
- 课程外的补充（如 Morsel 调度、Percolator 等 Fall 2025 课堂没展开的内容）在文中已显式标注来源边界。
- 与项目的关系：`#0` C++ primer、`#1` buffer pool（第 04 讲）、`#2` B+Tree（第 08 讲）、`#3` 查询执行（第 11-13 讲）、`#4` 并发控制（第 17-20 讲）。想动手就按这条线写代码，比看视频有效得多。