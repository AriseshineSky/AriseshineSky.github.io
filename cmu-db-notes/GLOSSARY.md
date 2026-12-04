# 术语表（15-445 全课程）

中文笔记里的英文术语统一按本表翻译/解释，第一列是原文用词。表中「一句话辨析」只写最容易搞混的那条边界。

## 关系模型与查询语言

| 术语 | 中文 | 一句话辨析 |
|---|---|---|
| data model | 数据模型 | 描述数据的**概念集合**（关系 / key-value / 文档 / 图 / 向量）；schema 是它在某个库里的具体落地 |
| schema | 模式 | 用某个 data model 描述具体数据集合的结构 |
| relation / tuple | 关系 / 元组 | 关系是**无序集合**（所以 DBMS 可以自行决定物理顺序）；元组是其中一行 |
| attribute / domain | 属性 / 域 | 属性的取值范围；`NULL` 表示未定义，不等于 0 或空串 |
| primary key / foreign key | 主键 / 外键 | 主键唯一标识元组；外键是**引用**另一个关系主键的完整性约束 |
| relational algebra | 关系代数 | `σ` 选择、`π` 投影、`∪` 并、`∩` 交、`−` 差、`×` 笛卡尔积、`⋈` 连接；是 SQL 的执行语义基础 |
| declarative query | 声明式查询 | 只说「要什么」，不说「怎么拿」——这正是 DBMS 能做优化的前提 |
| data independence | 数据独立性 | 逻辑层与物理层解耦：改存储格式不破坏应用 |
| SQL / relational calculus | — | SQL 源自 relational calculus（说「什么是真」），不是 relational algebra（说「怎么算」） |
| window function | 窗口函数 | `OVER (PARTITION BY … ORDER BY …)`，在**不折叠行**的前提下算聚合 |
| CTE | 公共表表达式 | `WITH x AS (…)`；`WITH RECURSIVE` 可表达传递闭包 |
| lateral join | 相关子查询式 join | `JOIN LATERAL` / `CROSS APPLY`：右侧子查询可以引用左侧当前行 |
| NULL 三值逻辑 | — | `NULL = NULL` 是 `UNKNOWN` 而非 `TRUE`；`IS DISTINCT FROM` 才安全 |
| sargable | 可走索引 | 谓词形如 `col op const` 才能用索引；`func(col) = c` 一般不行 |

## 存储引擎

| 术语 | 中文 | 一句话辨析 |
|---|---|---|
| DBMS vs database | 数据库管理系统 vs 数据库 | 前者是软件，后者是被管理的数据集合 |
| page / block | 页 / 块 | 磁盘与内存之间搬数据的最小单位（教材里常用 4KB）；`page` 偏逻辑，`block` 偏设备 |
| buffer pool / frame | 缓冲池 / 帧 | 池子是内存里的一组 frame，每个 frame 装一页；page table 记录页号 → frame |
| page table / dirty bit / pin count | 页表 / 脏位 / 引用计数 | 三者合起来构成「这页在哪、要不要写回、能不能被换出」的全部状态 |
| replacement policy | 替换策略 | LRU / Clock / LRU-K / TinyLFU；顺序扫描污染缓存叫 **sequential flooding** |
| prefetch / scan sharing | 预取 / 扫描共享 | 预取靠上下文猜下一个页号；scan sharing 让多个查询共用一次顺序扫 |
| BPM (buffer pool manager) | 缓冲池管理器 | 负责换入换出、pin/unpin、flush；Project #1 实现的就是它 |
| slotted page | 槽页 | 页头 + slot array + 从尾部向前生长的 tuple 数据；支持变长记录与页内整理（compaction） |
| record id (RID) | 记录标识 | `(page_id, slot_num)`，索引叶子存的就是它 |
| heap file / page directory | 堆文件 / 页目录 | 无序存放 tuple 的文件 + 记录每页空闲空间的目录 |
| column store / row store | 列存 / 行存 | OLAP 扫描友好 vs OLTP 点查友好；PAX 是二者的块内混合 |
| DSM / NSM | 列式存储模型 / 行式存储模型 | 同一页内按列切还是按行切 |
| late materialization | 延迟物化 | 列存里先把需要的列 join/filter 完再拼整行，减少无关列 IO |
| compression: dictionary / RLE / bit-packing | 字典 / 游程 / 位压缩 | 字典适合低基数列；RLE 适合长游程；bit-packing 把整数压到最小位宽 |
| zone map / min-max index | 区域索引 | 记录每段数据的 min/max，用来跳读；ClickHouse、Parquet row group 都靠它 |
| LSM tree | 日志结构合并树 | 写在内存 MemTable，flush 成 SSTable，后台 compaction；写放大换顺序写 |
| SSTable / memtable / compaction | — | 顺序不可变的磁盘表 / 内存有序表 / 后台合并 |
| tombstone | 墓碑 | LSM 里表示删除的标记，直到 compaction 才真正消失 |
| write amplification / space amplification | 写放大 / 空间放大 | 一次逻辑写变成几次物理写；LSM 的固有代价 |
| fsync / fdatasync | — | 把页缓存刷到持久介质；DBMS 的 durability 边界几乎都由它决定 |
| mmap | 内存映射 | 让 OS 页缓存代管缓冲池；省一次拷贝，但失去对换出、fsync 的控制 |
| O_DIRECT | 直接 IO | 绕过 OS 页缓存，DBMS 自己管缓存 |
| checksum | 校验和 | 检测静默损坏；PostgreSQL 可 `data_checksums` 打开 |

## 索引

| 术语 | 中文 | 一句话辨析 |
|---|---|---|
| index | 索引 | 表数据某个子集的**副本**，为按位置查找而排序/组织；与表内容必须逻辑一致 |
| B+Tree | B+ 树 | 只在叶子存 value、叶子间有 sibling pointer、所有叶子同深度；fanout 高所以层数极浅 |
| B-Tree | B 树 | 内部节点也存 value；与 B+Tree 不是一回事 |
| fanout | 扇出 | 一个节点最多几个孩子；由 `(page_size − header) / (key+ptr)` 决定 |
| fill factor | 填充因子 | 页平均填充率；影响分裂频率与空间利用率 |
| split / merge / redistribute | 分裂 / 合并 / 再分配 | 写满要分裂，删空要合并或向兄弟借；根分裂时树高 +1 |
| latch crabbing / lock coupling | 螃蟹式加锁 | 子节点 latch 拿到后再放父节点，避免一路持有 |
| pessimistic / optimistic latching | 悲观 / 乐观闩 | 先锁后读 vs 先读后校验（optimistic lock coupling） |
| Blink-Tree | — | 加 sibling pointer + 高 key 的 B+Tree，允许无锁读、分裂期间不阻塞 |
| hash table | 哈希表 | 只支持等值查找，不支持范围扫描与部分键；静态 vs 动态（extendible / linear hashing） |
| extendible hashing | 可扩展哈希 | 全局目录按位数分裂，桶内再溢出链 |
| linear hashing | 线性哈希 | 不需要目录，按轮次渐进分裂，溢出链兜底 |
| skip list | 跳表 | 多层链表 + 随机层高，无锁实现友好（Redis zset、RocksDB memtable） |
| bloom filter | 布隆过滤器 | 只有假阳性没有假阴性；不支持删除（counting bloom 才有） |
| inverted index | 倒排索引 | 词 → 文档列表（posting list）；全文检索/ES 的基础 |
| vector index: IVF / HNSW | 向量索引 | IVF 先聚类再进桶搜；HNSW 分层可导航小世界图，近邻搜索的事实标准 |
| LSM vs B+Tree | — | 写优化 vs 读优化，写放大 vs 读放大 |
| index scan / covering index | 索引扫描 / 覆盖索引 | 覆盖索引要求查询列全在索引里，可免回表 |
| clustered index | 聚簇索引 | 表数据按索引顺序物理存放（InnoDB 主键）；SQL Server 有独立概念 |
| implicit index | 隐式索引 | 主键/唯一约束自动建的索引 |

## 查询执行与优化

| 术语 | 中文 | 一句话辨析 |
|---|---|---|
| query plan / operator | 查询计划 / 算子 | 一棵由算子组成的树；火山模型 `next()` 拉取式驱动 |
| tuple-at-a-time / vectorized / compiled | 元组式 / 向量化 / 编译执行 | 逐条函数调用 vs 批处理摊薄开销 vs 生成机器码（HyPer） |
| predicate pushdown | 谓词下推 | 把过滤尽量推到叶子，减少中间结果 |
| projection pushdown | 投影下推 | 只读需要的列 |
| external merge sort | 外部归并排序 | 内存不够时多路归并，两趟（2-way）还是 k 路取决于 buffer |
| aggregation: sorting vs hashing | 排序聚合 / 哈希聚合 | 有序输出来用排序；否则哈希通常更快 |
| join: nested loop / block NLJ / index NLJ | 嵌套循环 / 块嵌套 / 索引嵌套 | 复杂度从 `|R|·|S|` 降到 `|R|·blocks(S)` 或 `|R|·log|S|` |
| sort-merge join | 排序归并连接 | 双侧有序后一次归并；已经有序时最便宜 |
| hash join (grace / hybrid / partitioned) | 哈希连接 | build 侧建表、probe 侧探测；grace 分区溢出到磁盘 |
| pipelining / materialization | 流水线 / 物化 | 边算边交 vs 中间结果落盘/落内存 |
| cost model | 代价模型 | 用统计信息估 `CPU + IO` 代价，选计划 |
| selectivity / cardinality | 选择率 / 基数 | 结果行数比例；统计不准是烂计划的第一大来源 |
| histogram / equi-width / equi-depth | 直方图 | 近似分布；等深直方图对偏态更稳 |
| dynamic programming (Selinger) | 动态规划 | 自底向上枚举 join 顺序，Left-deep 树 |
| left-deep / bushy tree | 左深树 / 浓密树 | 左深便于流水线与哈希表复用；浓密树并行友好 |
| heuristic / rule-based | 启发式优化 | 谓词下推、投影裁剪、常量折叠，与代价无关 |
| join reordering | 连接重排 | 决定「先 join 谁」，通常比选算法更影响性能 |
| plan hint | — | 强制访问路径/连接算法；往往是统计信息或优化器缺陷的补丁 |

## 事务与并发控制

| 术语 | 中文 | 一句话辨析 |
|---|---|---|
| transaction / ACID | 事务 / ACID | 一组原子操作；ACID 是四个**性质**，不是实现 |
| atomicity / consistency / isolation / durability | 原子性/一致性/隔离性/持久性 | 原子性靠 undo，持久性靠 redo，隔离性靠并发控制 |
| schedule / serializability | 调度 / 可串行化 | 并发执行的结果等价于某个串行执行，才叫正确 |
| conflict / conflict serializability | 冲突 / 冲突可串行化 | 读写冲突（W-R、W-W、R-W）；用冲突图有无环判断 |
| strict vs non-strict | 严格调度 | 是否允许读到/写到未提交事务的数据 |
| recoverable / cascading abort | 可恢复 / 级联回滚 | 读未提交数据就会连带回滚 |
| view serializability | 视图可串行化 | 比冲突可串行化更宽松，不可判定（NP-hard），工程上只谈冲突 |
| 2PL (two-phase locking) | 两阶段锁 | growing 阶段只加锁、shrinking 阶段只放锁 |
| strict 2PL | 严格两阶段锁 | 所有排他锁持有到提交，避免级联回滚，最常用 |
| S/X lock, shared/exclusive | 共享锁 / 排他锁 | 读读兼容，读写/写写互斥 |
| lock manager | 锁管理器 | 维护锁表 + 等待队列 + 死锁检测 |
| deadlock / wait-die / wound-wait | 死锁 / 等待死亡 / 伤害等待 | 基于时间戳的两种防饥饿策略 |
| lock granularity / hierarchy | 锁粒度 / 层次锁 | 表-页-行多级锁，靠 intention lock 表达意图 |
| intention lock (IS/IX/SIX) | 意向锁 | 上层加意向锁，才能在下层加锁而不冲突 |
| lock escalation | 锁升级 | 行锁过多时升级为表锁；影响并发度 |
| timestamp ordering (TO) | 时间戳排序 | 按时间戳顺序强制冲突操作顺序，冲突即中止重启 |
| optimistic concurrency control (OCC) | 乐观并发控制 | 读阶段 / 验证阶段 / 写阶段，冲突在提交时才发现 |
| MVCC | 多版本并发控制 | 写不阻塞读：读旧版本快照，写产生新版本 |
| snapshot isolation (SI) | 快照隔离 | 事务看到开始时的快照；**允许 write skew** |
| write skew | 写偏斜 | SI 下两个事务各写一半、合起来破坏约束 |
| serializable snapshot isolation (SSI) | 可串行化快照隔离 | 在 SI 上加读写依赖检测，PostgreSQL 的 `SERIALIZABLE` |
| version storage: append-only / time-travel / delta | 版本存储三种方式 | 全量追加快照 / 只存时间戳区间 / 增量 delta（MySQL 用 undo log 拼旧版本） |
| vacuum / GC | 回收旧版本 | 快照过期后清理；长事务会阻止回收，导致膨胀 |
| epoch / hazard pointer | — | 无锁结构里的安全回收机制 |
| phantom read | 幻读 | 同一谓词两次查询行数不同；`SERIALIZABLE` 或谓词锁/间隙锁解决 |

## 日志与恢复

| 术语 | 中文 | 一句话辨析 |
|---|---|---|
| WAL (write-ahead logging) | 预写日志 | 日志先落盘，数据页后落盘，是 undo/redo 的前提 |
| redo / undo | 重做 / 撤销 | redo 保证已提交的修改不丢，undo 保证未提交的修改不残留 |
| LSN (log sequence number) | 日志序号 | 每条日志的单调递增地址；页头记 `pageLSN` |
| log record / log buffer | 日志记录 / 日志缓冲 | `[LSN][txn][type][page][before][after]` 之类 |
| flush / force | 刷盘 | 提交时至少刷日志（`force`），不一定刷数据页（`no-force`） |
| steal / no-steal, force / no-force | 窃取/不窃取、强制/非强制 | 缓存管理的两个策略维度，决定需要 redo 还是 undo |
| checkpoint | 检查点 | 从这条日志开始恢复；分 sharp/fuzzy，会带来 checkpoint 抖动 |
| fuzzy checkpoint | 模糊检查点 | 不阻塞事务的 checkpoint，需要记录 dirty page table |
| ARIES | — | 工业界恢复算法：analysis（重建 ATT/DPT）→ redo（repeat history）→ undo（回滚 loser） |
| CLR (compensation log record) | 补偿日志记录 | undo 过程中写下的「已撤销」记录，防止重启后重复 undo |
| ATT (active transaction table) / DPT (dirty page table) | 活动事务表 / 脏页表 | ARIES analysis 阶段重建的两张表 |
| shadow paging | 影子分页 | 用页表切换实现原子提交；无 redo，但提交成本高、碎片化 |

## 分布式

| 术语 | 中文 | 一句话辨析 |
|---|---|---|
| system-of-record vs cache | 记录系统 vs 缓存 | 谁是唯一真相来源 |
| shared memory / shared disk / shared nothing | 三种架构 | 单机多核 / 共享存储多实例 / 分区无共享（绝大多数分布式库） |
| partition / shard | 分区 / 分片 | 水平切分；range / hash / consistent hashing 决定数据落点 |
| consistent hashing | 一致性哈希 | 加删节点只影响邻居的 key 空间 |
| replication: leader-follower / multi-leader / leaderless | 主从 / 多主 / 无主 | 写路径不同，冲突处理需求不同 |
| single-master / multi-master | 单主 / 多主 | 多主必须解决写冲突（LWW、CRDT、版本向量） |
| log shipping / logical replication | 物理复制 / 逻辑复制 | 传 WAL 字节 vs 传行变更 |
| synchronous / asynchronous commit | 同步/异步提交 | 同步写多副本才返回，延迟换一致性 |
| quorum (R + W > N) | 法定人数 | 读集与写集必须相交 |
| CAP / PACELC | — | 分区时选 C 还是 A；否则在延迟与一致性间选 |
| 2PC / 3PC | 两阶段提交 | prepare → commit/abort；协调者单点问题 |
| distributed deadlock / global snapshot | 全局死锁 / 全局快照 | 需要跨节点视图 |
| Calvin / deterministic execution | 确定性执行 | 先定序再执行，避免分布式锁 |
| HTAP | 混合负载 | 同一份数据同时跑 OLTP 与 OLAP（TiDB、SingleStore） |
| newSQL / cloud-native DB | — | 分库分表 + 分布式事务的「自动挡」；存算分离 |

## 杂项与人物/系统

| 术语 | 中文 | 一句话辨析 |
|---|---|---|
| Andy Pavlo | — | 课程主讲；CMU 教授，OtterTune / NoisePage 作者，常年点评各 DBMS |
| BusTub | — | 课程用的教学 DBMS（C++），Project 就是往里填 buffer pool / index / executor |
| Project #0-#4 | 课程项目 | `#0` C++ primer、`#1` buffer pool、`#2` B+Tree、`#3` query execution、`#4` concurrency control |
| TPC-C / TPC-H | 基准测试 | OLTP 事务型 / OLAP 分析型 |
| OLTP / OLAP / HTAP | 事务型 / 分析型 / 混合 | 区分点是访问模式与数据量，不是产品名 |