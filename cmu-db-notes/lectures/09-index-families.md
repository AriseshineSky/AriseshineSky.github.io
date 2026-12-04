# 09 · Indexes & Filters II（布隆过滤器 / 跳表 / Trie / 倒排 / 向量索引）

> CMU 15-445/645 · Fall 2025 · Lecture #09 · 2025-09-24
> 官方：[slides](https://15445.courses.cs.cmu.edu/fall2025/slides/09-indexes2.pdf) · [notes](https://15445.courses.cs.cmu.edu/fall2025/notes/09-indexes2.pdf) · [video](https://www.youtube.com/watch?v=PjST2n7abAY)
> 本地原文：`raw/text/notes-clean/09.txt` → 逐字重排；字幕 `raw/text/transcript-clean/09.txt`

**一句话**：B+Tree 回答「数据在哪」，本讲补上 filter（「在不在集合里」）与它覆盖不了的三类访问：skip list、trie、inverted / vector index。共同点是先用极小结构挡掉无效查找。

## 1. 问题从哪来

B+Tree 有两个盲点，都源于「走到叶子才知道答案」：

1. **内部节点不能证明 key 不存在。** 内部 key 只是路标，查不存在的 key 要走到叶子，等于每层一次 page miss。去重、唯一约束检查、join 探查 key，最贵的恰是「不存在」。
2. **只能按整列值比较。** `LIKE '%Pavlo%'` 的索引 key 是整个 column，不会拆词，只能顺序扫描；而「找关于逃避警察的歌词」连词面重合都不需要，倒排也无能为力。

所以要补三类**接口**：set membership、前缀有序、term → records，外加向量近邻。

## 2. 核心机制

### 2.1 Bloom filter：用位图换掉「不存在」的那次 IO

`m` 位 bitmap 加 `k` 个哈希函数。插入：每个哈希值对 `m` 取模、置 1。查询：**有一位为 0 就一定不在**；**全为 1 只能说「可能在」**，仍要回集合确认。

```
m = 16 bits, k = 2
Insert 'RZA':  h1 = 2222 % 16 = 6,  h2 = 4444 % 16 = 12
   idx:  0 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15
   bit:  0 0 0 0 0 0 1 0 0 0  0  0  1  0  0  0
Insert 'GZA':  落到 3 和 1
Lookup 'ODB':  落到 3 和 6,都在 -> 只能说"可能在"
Lookup 'XYZ':  命中 0 号位 -> 一定不在
```

**误判率口径。** 插 `n` 个 key 后某位仍为 0 的概率约 `(1 − 1/m)^(kn) ≈ e^(−kn/m)`，故

```
P(false positive) ≈ (1 − e^(−kn/m))^k
m/n 固定时最优 k = (m/n)·ln2  ->  P ≈ (1/2)^k ≈ 0.6185^(m/n)
```

口径是**理想独立均匀哈希**、置位概率当常数；真实系统还要叠加哈希相关性与 cache 代价。notes 只给 Calculator 链接，上式属标准推导。工程上反解它：先定误判率再算 `m/n` 与 `k`，所以 RocksDB 把 `bloom_bits` 暴露成参数。

**为什么删不了。** 删除唯一能做的动作是把某位置 0，但一个 bit 被所有映射到它的 key 共享：清掉后，别的真实存在的 key 会返回「不在」，产生**假阴性**，违反 filter 唯一的硬保证——设计上不可能。要删只能换结构：**Counting Bloom** 用计数器（+1 / −1），**Cuckoo filter** 存 fingerprint 靠踢位删除，**SuRF** 用不可变绕开删除。

### 2.2 Skip list：不动全局就能保持有序

多层链表，第 1 层含全部 key，第 2 层链接每两个，每层键数约为下一层一半；查找从最高层向右走，超过目标就下降。

插入靠**抛硬币**定层数，且必须**自底向上**，否则读线程先看到高层节点、下降时低层指针还没写好；单向链表时每层插入只是一次原子指针交换，**不需要 latch**。删除先打标记，后台再摘链，**先摘上层再摘下层**。

代价是**不优化 locality**：节点零散，磁盘与 cache 都不友好，所以只活在内存里：memtable、Redis zset。

### 2.3 Trie / Radix tree：靠前缀证明「不存在」

key 按 digit 逐位切开存成树，每节点 `n` 个分支。**span** 是每层吃掉的 bit 数，1-bit span 即 fanout 2。形状只由 key 集合与长度决定，**与插入顺序无关、无需 rebalance**，操作 `O(k)`；digit 不在即 null，第一层就能否掉不存在的 key。

```
keys: HELLO, HAT, HAVE          (字符 span)
              H
              |
              A
            /   \
           T     V
         (¤)    / \
               E   L
              (¤)  |
                   O
                  (¤)        ¤ = 该路径构成一个完整 key
```

压缩是可用前提：**水平压缩**把节点内 map 换成定长数组；**垂直压缩**塌缩单孩子路径，即 radix / Patricia tree。代价是**完整 key 不再嵌在结构里，会出现假阳性**——落到叶子只说明前缀存在，必须回 tuple 比对，故它也能当 filter。

### 2.4 Inverted index：term → posting list

存 `term → 含该 term 的记录列表`（posting list），字典常带 term frequency。**Lucene 的字典是 FST**：边的权重沿途累加即该 term 的 offset。权重预先算死，所以**不可变**——插 `jelly` 会改变其后所有 offset；写入因此是「批量建 segment + 新 key 进另一个 transducer + 后台合并」。

**posting list 压缩**是倒排能落地的关键。id 天然升序，于是存**差值**：`[11, 44, 47, 61]` 变 `[11, 33, 3, 14]`，数值小一个量级；再用 **bit-packing** 压到刚够的位宽。字典侧用同一套编码（notes 记在「不可变字典」一节，posting list 沿用属惯例）。收益不止省空间：list 变短，一次页读装更多 id。

**PostgreSQL GIN 走另一条路**：字典是现成 B+Tree，叶子里 posting list 按记录数分档——少则有序 record id 数组，多则**再建一棵 B+Tree**。增量更新太贵，于是另设 **pending list** 吸收小批量写入。倒排还能叠加排序（TF-IDF / BM25 按 term 频率加权）与分词（n-gram 支撑拼写模糊与自动补全）。

### 2.5 Vector index：IVF 是分区，HNSW 是图

embedding 是定长浮点数组，语义近则几何近；但近似最近邻没有唯一答案，只能按 recall 判好坏。业务还常要「先过滤再算近邻」，顺序也没标准答案。

**IVF**：先 k-means 得 centroid，向量挂到最近 centroid 的 posting list；查询把 query 归到最近 `nprobe` 个簇，扫簇内向量取 top-k。预算是 `nprobe × 平均簇大小`，**recall 由 nprobe 控制**；簇训练时定死，插入只让某些簇变胖。

**HNSW**：每节点连最近 M 个邻居，再叠多层稀疏图（层数抛硬币，同 skip list）。查询从顶层 entry point 起，每层贪心走向更近的邻居，走不动就下降，到第 0 层用宽度 `ef` 的候选队列扩张 top-k。代价是**图常驻内存、构建慢、删除只能打标记**。

漏召回时 IVF 加 nprobe，HNSW 加 `ef`。

### 2.6 索引层优化：partial index 与 INCLUDE

`CREATE INDEX ... WHERE c = 'x'` 只索引满足条件的子集：索引更小、维护更便宜；查询谓词与索引 WHERE 一致时，优化器比对一次目录就能省掉逐行复查（进这个索引的行必然满足条件）。按日期滚动建索引是典型用法。

`INCLUDE (col)` 把列挂在叶子上、不参与 key 比较，使查询所需列全在索引里以免回表（covering index）。代价是叶子变宽、fanout 下降。

## 3. 对比与权衡

| 结构 | 回答什么问题 | 空间 | 查询代价 | 更新 | 什么时候选它 |
|---|---|---|---|---|---|
| Bloom filter | 元素**是否可能**在集合里 | 每 key 几 bit | O(k) 次哈希，无 IO | 只增不删 | 挡「不存在」的 IO：SST、join probe |
| Skip list | 有序点查 / 范围 | 比 B+Tree 省 | 期望 O(log n)，cache 差 | 无需 rebalance、可无锁 | 内存有序结构：memtable、zset |
| Trie / radix | 前缀、点查、否掉不存在的 key | 压缩后接近下界 | O(k)，与数据量无关 | 无需 rebalance | 大 key、长前缀、negative lookup |
| Inverted index | 哪些记录**包含**某 term | 字典 + posting list | 字典查找 + list 求交 | 段不可变 + 后台合并 | 全文检索、日志检索、`LIKE '%x%'` 的替代 |
| Vector index | 哪些记录**语义近** | IVF 小、HNSW 大 | IVF 可控、HNSW log 级跳 | IVF 需重建、HNSW 删除难 | 语义搜索、RAG |

## 4. 关键数字

- Bloom 的 `m`、`k` 由目标误判率反解；`m/n` 固定时 `k = (m/n)·ln2` 最优，`P ≈ 0.6185^(m/n)`。
- 删一个 key 要清 `k` 位，每位平均被 `kn/m` 个 key 共享。
- Skip list 每层键数约为下一层一半；B+Tree 的 negative lookup 等于树高次数 page miss。

## 5. 工程视角

- **PostgreSQL GIN**：`fastupdate=on` 时写入先进 pending list，查询要连它一起扫。症状是「表没变大、GIN 查询越来越慢」，先看 `gin_pending_list_limit`，比调 `work_mem` 有效。
- **Elasticsearch / Lucene**：segment 不可变，写入进 buffer + translog，refresh 后才可搜索；段数暴涨说明 merge 跟不上写入。
- **pgvector**：`ivfflat` 的 `lists` 建索引时固定，插入只进已有簇；`hnsw` 用 `m` / `ef_construction` 建图，查询期 `ef_search` 换 recall。调参前先用同一批 query 对 exact scan 比 recall 作为基线。
- **建议**：negative lookup 多的列加 filter（`bloom_bits`、PG 的 `bloom` 索引）比加 B+Tree 有效。

## 6. 常见误区

1. **「Bloom filter 能删元素」** → bit 共享，清位会让别的 key 变假阴性。
2. **「说不在也可能在」** → 反了：只有假阳性。
3. **「trie 一定比 B+Tree 省空间」** → 未压缩 trie 每个 digit 都要留指针，省空间全靠压缩。
4. **「有倒排就不用 B+Tree」** → 倒排只解决 term 成员查询，取整行仍靠 B+Tree。
5. **「HNSW 一定比 IVF 好」** → HNSW 构建慢、图常驻内存、删除只能打标记。

## 7. 自测

**Q1**：为什么 Bloom filter 只允许假阳性？
<details>答案：查询只在「k 位中有一位为 0」时返回 negative，而插入过的 key 的 k 位必然全被置 1，所以不会漏；反之位可能被别人置过，positive 时无法区分。</details>

**Q2**：m/n = 10 时按最优 k 算，误判率什么量级？口径是什么？
<details>答案：k = 10·ln2 ≈ 7，P ≈ 0.6185^10 ≈ 0.008，口径是理想均匀哈希、置位概率近似 1−e^(−kn/m)。</details>

**Q3**：skip list 插入为何自底向上，删除为何自上而下？
<details>答案：插入若高层先可见，读者顺着新节点下降却读不到低层指针；删除若先摘低层，上层指针就指向不可达节点。</details>

**Q4**：trie 的假阳性怎么来？为什么它还能当 filter？
<details>答案：垂直压缩后完整 key 不在结构里，落到叶子只说明前缀匹配；「前缀可能存在」正是 filter 语义。</details>

**Q5**：FST 为什么必须不可变？怎么增量写入？
<details>答案：边权重是全局排序算出的 offset，插新 term 会改变其后所有 offset；所以批量建 segment 后冻结，新写入进新 transducer，后台合并。</details>

**Q6**：IVF 与 HNSW 的检索路径差在哪？各自动哪个旋钮？
<details>答案：IVF 是「定位 nprobe 个簇 + 簇内扫向量」，旋钮 nprobe；HNSW 是「顶层贪心下降 + 底层队列扩张」，旋钮 ef_search。</details>

## 8. 与其它讲的关系

- 依赖：[第 08 讲](08-b-plus-trees.md) 的 B+Tree 与「内部 key 不能证明不存在」，[第 07 讲](07-hash-tables.md) 的桶结构，[第 06 讲](06-storage-models-compression.md) 的编码压缩。
- 被谁用：第 12 讲 hash join 用它做 probe filter（挂在 build 侧哈希表前，negative 就不必探桶）；第 10 讲给这些结构加 latch。
- 对照：Project #2 只做 B+Tree 与迭代器；倒排与向量索引不要求实现。

## 9. 术语速查

- `filter` — 过滤器 — 只回答「在不在」，不回答「在哪」。
- `false positive / false negative` — 假阳性 / 假阴性 — filter 只允许前者。
- `Counting Bloom / Cuckoo filter` — 计数布隆 / 布谷鸟 — 支持删除的两个变体。
- `span` — 跨度 — trie 每层吃掉的 bit 数，决定 fanout。
- `posting list` — 倒排列表 — 含某 term 的 doc id，升序并做 delta 压缩。
- `FST` — 有限状态转换器 — Lucene 的不可变字典，边权重累加成 offset。
- `probe filter` — 探测过滤器 — join 先过 filter 再探表，即 sideways information passing。
