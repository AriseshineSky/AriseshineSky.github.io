# 08 · Indexes & Filters I（B+Tree 索引）

> CMU 15-445/645 · Fall 2025 · Lecture #08 · 2025-09-22
> 官方：[slides](https://15445.courses.cs.cmu.edu/fall2025/slides/08-indexes1.pdf) · [notes](https://15445.courses.cs.cmu.edu/fall2025/notes/08-indexes1.pdf) · [video](https://www.youtube.com/watch?v=u7ii_Lvm9rM)
> 本地原文：`raw/text/notes-clean/08.txt` → 逐字重排；字幕 `raw/text/transcript-clean/08.txt`

**一句话**：B+Tree 是「只在叶子存 value、叶子之间有 sibling 指针、所有叶子同深度」的 m 路平衡树。它把一次索引查找压到「树高」次页读，把范围扫描变成叶子链表的顺序扫；代价是插入删除时的分裂与合并。Project #2 要你实现的就是它。

## 1. 问题从哪来

索引是表属性子集的副本，按某种顺序组织以快速定位 tuple，且必须与表**逻辑一致**。索引越多读越快，但占空间、写要维护、并发同步更复杂。

第 07 讲的哈希表只支持等值查找：不能范围扫描，也不能只给复合 key 的前缀。现实查询大量是 `WHERE ts BETWEEN ...`、`ORDER BY`、`WHERE a = 1`（索引 `(a,b)`），需要既支持点查又支持有序遍历。

## 2. 核心机制

### 2.1 结构：m 路、完美平衡、只在叶子存值

B+Tree 是 m 路搜索树，m 即 **fanout**（一个节点最多几个孩子）。三条不变量：

- **完美平衡**：每个叶子到根的深度相同。
- **除根外至少半满**：`m/2 - 1 ≤ #keys ≤ m - 1`，即至少 `m/2` 个孩子。
- **k 个 key 的内部节点有 k+1 个非空孩子**。

内部 entry 是 `(child_page_id, key)`，key 只是**路标**，不保证在叶子里存在（可能已删）。叶子 entry 是 `(key, value)`，value 是 RID 或整个 tuple（index-organized）。

```
              [ 9 | 16 ]                 内部节点：key 是路标
             /     |      \
      [1 3 5]  [9 10 13]  [16 19 20]     叶子：按 key 有序
         └────────┴─────────┘             sibling 指针（→ 单向或双向）
```

sibling 指针来自 Blink-Tree：范围扫描顺叶子链表走，不必回父节点。NULL 放最左或最右。复合索引按列顺序拼字节串比较，`(a,b,c)` 支持 `a`、`a,b`、`a,b,c` 前缀，只查 `b` 一般不行。重复 key：把 RID 拼进 key 唯一化，或让叶子溢出到 overflow 节点。

### 2.2 查找

从根开始：节点内找第一个 ≥ 目标 key 的位置，走左边孩子；到叶子后二分。代价是树高次页读，上层常驻 buffer pool 时磁盘 I/O 往往 1-2 次。

### 2.3 插入：分裂与「复制上去 / 推上去」

1. 沿查找路径找到目标叶子 L。
2. 按序插入；没满就结束。
3. 满了就新建右兄弟 L2、平均分 entry；**叶子分裂把中间 key 复制上去**（mid 仍留在 L2），父节点插入 `(L2, mid)`。
4. 父节点溢出就继续分裂；**内部节点分裂把中间 key 推上去**（mid 只留在父节点）。
5. 递归到根；根分裂时新建根，树高 +1。

```cpp
// 返回「要插到父节点的 (分隔 key, 新右兄弟)」；nullopt 表示没有分裂
std::optional<Split> Insert(Node* n, const Key& k, const RID& rid) {
  if (n->IsLeaf()) {
    n->InsertSorted(k, rid);
    if (!n->IsFull()) return std::nullopt;
    auto [sep, right] = n->SplitLeaf();    // 平均分；sep 复制上去，仍留在右叶
    return Split{sep, right};
  }
  Node* child = n->ChildFor(k);
  if (auto s = Insert(child, k, rid)) {
    n->InsertSorted(s->sep, s->right);
    if (!n->IsFull()) return std::nullopt;
    auto [sep, right] = n->SplitInner();   // sep 推上去，不留在本节点
    return Split{sep, right};
  }
  return std::nullopt;
}
```

例：叶子 `[5 9 10]` 满，插入 6 → 分成 `[5 6]` 与 `[9 10]`，9 复制到父节点；父节点 `[4 | 12]` 变成 `[4 | 9 | 12]`，满了就继续往上。

### 2.4 删除：先借，借不到再合并

1. 找到叶子 L 删除 entry。
2. 仍至少半满就结束。
3. 否则向相邻兄弟**借**一个 entry（只看左右各一个，避免多拿 latch），更新父节点分隔 key。
4. 借不到就**合并** L 与兄弟，删掉父节点指向被合并节点的 entry。
5. 父节点可能低于半满，继续借/合并；根只剩一个孩子时删根、孩子成为新根，树高 -1。

删除后内部节点可能残留已不存在的 key（路标失效但路由仍正确），查找仍要走到叶子确认；合并时可顺手清理。

### 2.5 fanout 与树高：一次具体算例

节点就是一页。设页 8 KB、页头 100 B，可用约 8000 B。

- 叶子 entry：4 B key + 6 B RID（page_id 4 + slot 2）= 10 B → 每叶约 **800 条**。
- 内部 entry：4 B key + 4 B child page_id = 8 B → 每个内部节点约 **1000 个孩子**。

| 树高 | 结构 | 能放的 tuple 数 | 点查页读次数 |
|---|---|---|---|
| 2 | root + 叶 | 1000 × 800 = 80 万 | 2 |
| 3 | root + 1 层内部 + 叶 | 1000² × 800 = 8 亿 | 3 |
| 4 | root + 2 层内部 + 叶 | 1000³ × 800 = 8000 亿 | 4 |

十亿行只要 4 层，一次点查 4 次页读；二叉搜索树要 `log2(10^9) ≈ 30` 次比较，每次都可能是一次页读。fanout 越大，树高按对数下降：`height ≈ log_fanout(N / leaf_entries) + 1`。叶子填充率约 70%，容量打七折，结论不变。

### 2.6 工程优化

- **prefix compression**：同节点 key 共享前缀，只存一次，各 entry 只留后缀（`robbed/robbing/robot` → `rob`）。
- **dedup / suffix truncation**：重复 key 只写一次、后跟多个 value；内部节点只存最短路由前缀。
- **pointer swizzling**：页被 pin 住时把 page_id 换成裸指针，省 page table 查找；换出前 deswizzle。
- **bulk insert**：先排序、自底向上建树，避免逐条插入的连续分裂，并可控制填充率。
- **Bε-tree**：把变更记在内部节点的 buffer 里、延迟下推，把随机写变批量写。

## 3. 对比与权衡

| 维度 | B+Tree | B-Tree | 哈希索引 |
|---|---|---|---|
| value 位置 | 只在叶子 | 内部和叶子都可能有 | 桶/槽 |
| 点查 | 必须走到叶子，树高次 | 可能提前命中 | 平均 O(1) |
| 范围扫描 | 叶子链表顺序扫，最优 | 要中序回溯，随机 I/O | 不支持 |
| 复合 key 前缀 | 支持（最左前缀） | 支持 | 要求全部 key |
| 空间 | 内部节点只存路标，略大 | 更紧凑 | 需预留槽位 |
| 什么时候选它 | 默认：点查 + 范围 + 排序 + 唯一 | 内存型、点查为主、在意空间 | 纯等值、临时表、page table |

| 设计维度 | 选项 | 什么时候选它 |
|---|---|---|
| 节点大小 | HDD ~1 MB / SSD ~10 KB / 内存 ~512 B | 设备越慢越大，摊薄寻道；内存里要小到进 CPU cache |
| 合并阈值 | 严格半满 / 延迟合并 | 写抖动大就延迟合并，用空间换稳定（Postgres 是非平衡 nbtree） |
| 变长 key | 指针 / 变长节点 / padding / key map | 生产多用 key map + overflow page |
| 节点内查找 | 线性（可 SIMD）/ 二分 / 插值 | 定长小节点用 SIMD 线性；通用用二分；插值只在学术原型 |

## 4. 关键数字

- 不变量：`m/2 - 1 ≤ #keys ≤ m - 1`；k 个 key 的内部节点有 k+1 个孩子。
- 平均占用率约 **69%**（严格半满合并的经验值），容量估算要打折。
- 节点大小：HDD 约 1 MB、SSD 约 10 KB、内存数据库可小到 512 B（slides）。
- 真实系统的 B+Tree 高度通常 4-5 层（字幕），因为 fanout 很大。
- PostgreSQL 页 8 KB，InnoDB 页 16 KB（前几讲的口径）。

## 5. 工程视角

- **InnoDB**：主键索引就是表（clustered index），叶子存整行；二级索引叶子存主键值，查整行要查两棵树（回表）。所以主键要短：每个二级索引都复制一份。
- **PostgreSQL**：heap + 独立索引，叶子存 CTID（page, offset），更新产生新版本和 CTID；`fillfactor` 留白给 HOT 更新，`nbtree` 允许低于半满的节点存在。大批 `DELETE` 后索引膨胀，是延迟合并的后果。
- **SQLite**：`rowid` 表就是 index-organized；`WITHOUT ROWID` 显式聚簇主键。
- **索引扫描的排序**：非聚簇索引按 key 顺序给 RID，回表就是随机 I/O。优化器先收集 RID、按 page_id 排序再取（Bitmap Heap Scan），每页只读一次。
- **线上症状**：`Index Scan` 多但 `Heap Fetches` 高，说明回表随机 I/O 是瓶颈；索引接近表大小，多半是重复索引或长主键。
- **可执行的一条**：批量删除后先看索引膨胀率再 `REINDEX`；点查 + 唯一用 B+Tree，纯等值才考虑哈希。

## 6. 常见误区

1. **「B+Tree 和 B-Tree 是一回事」** → B-Tree 内部也存 value，查到可提前返回；B+Tree 只在叶子存，换来更高 fanout 和顺序扫描。数据库说的「B-Tree」99.9% 是 B+Tree。
2. **「fanout 大所以树高一定小，层数无所谓」** → 高度是 `log_fanout`，fanout 从 100 提到 1000 只省一层；决定 I/O 的是上层是否常驻内存。
3. **「删除后必须把内部节点的 key 也删掉」** → 内部 key 是路标，允许残留；查找要到叶子确认。
4. **「分裂一定从正中间切」** → 追加型负载可偏右切，减少左叶空洞；代价是空间利用率下降。
5. **「fill factor 100% 最省空间」** → 页写满后任何插入都分裂；随机插入留 10-20% 空间更划算。

## 7. 自测

**Q1**：为什么内部节点不存 tuple，只存路标？
<details>答案：entry 越小 fanout 越大、树越矮；value 集中在叶子还能让叶子串成有序链表。代价是点查必须到叶子。</details>

**Q2**：叶子分裂「复制上去」与内部节点分裂「推上去」差在哪？
<details>答案：叶子分裂时 mid 仍属于叶子，复制一份到父节点；内部节点的 mid 只是路标，推上去后不留在孩子里。</details>

**Q3**：删除后节点低于半满，为什么先借再合并？
<details>答案：借只移一个 entry、改分隔 key；合并要删父节点 entry，可能级联到根、树高下降。</details>

**Q4**：8 KB 页、叶子 entry 10 B、内部 entry 8 B，十亿行几层？
<details>答案：叶子约 800 条、内部约 1000 个孩子；3 层约 8 亿，4 层约 8000 亿，所以十亿行 4 层。</details>

**Q5**：Postgres 为什么允许 B+Tree 不平衡？
<details>答案：严格半满合并会「删一条就合并、插一条又分裂」，写放大和 latch 争用都高；延迟合并把整理推到批量重建。</details>

**Q6**：复合索引 `(a,b,c)` 为什么支持 `a=1 AND b=2` 却不支持 `b=2`？
<details>答案：key 按 a、b、c 的字节序排，给定 a 后 b 仍局部有序；只给 b 时每个 a 分组都可能有 b=2，无法一次定位。</details>

## 8. 与其它讲的关系

- 依赖：[第 03 讲](03-database-storage-1.md) 的页与 RID，[第 05 讲](05-log-structured-storage.md) 的 index-organized storage，[第 06 讲](06-storage-models-compression.md) 的 key 编码与压缩。
- 被谁用：第 09 讲继续讲 Bloom filter、skip list、trie 等索引结构；第 10 讲讲 B+Tree 的并发控制（latch crabbing、Blink-Tree）；第 15 讲用索引统计信息做代价估算。
- 对照：Project #2 就是实现这棵树——查找、插入（含分裂）、删除（含借/合并）、迭代器，以及并发版。

## 9. 术语速查

- `fanout` — 扇出 — 一个节点最多几个孩子，由页大小和 entry 宽度定。
- `B+Tree` — B+ 树 — value 只在叶子、叶子有 sibling 指针、完美平衡。
- `B-Tree` — B 树 — 内部节点也存 value，与 B+Tree 不同。
- `split / merge / redistribute` — 分裂 / 合并 / 再分配 — 写满分裂，删空先借再并。
- `sibling pointer` — 兄弟指针 — 叶子链表，来自 Blink-Tree。
- `fill factor` — 填充因子 — 页的平均填充率。
- `clustered index` — 聚簇索引 — 表按索引顺序存放（InnoDB）。
- `key map / indirection` — 键映射 — 节点存 offset 指向独立 key 区，处理变长 key。
