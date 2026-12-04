# 07 · Hash Tables（哈希表）

> CMU 15-445/645 · Fall 2025 · Lecture #07 · 2025-09-17
> 官方：[slides](https://15445.courses.cs.cmu.edu/fall2025/slides/07-hashtables.pdf) · [notes](https://15445.courses.cs.cmu.edu/fall2025/notes/07-hashtables.pdf) · [video](https://www.youtube.com/watch?v=nuNW8IfgPNU)
> 本地原文：`raw/text/notes-clean/07.txt` → 逐字重排；字幕 `raw/text/transcript-clean/07.txt`

**一句话**：哈希表在 DBMS 里主要不是索引，而是 page table、join 的构建侧、聚合的中间表这类「临时且只做等值查找」的结构。它把 key 打散成 O(1) 的定位，代价是彻底放弃顺序；重点不是「怎么写哈希表」，而是冲突方案与扩容策略如何取舍。

## 1. 问题从哪来

DBMS 到处需要「给 key 快速找值」：buffer pool 的 page table 把 page_id 映射到 frame；hash join 把 build 侧的行放进内存；`GROUP BY` 用哈希表累计；表索引也要等值查找。

B+Tree 也能做，但每次 O(log n) 且要维护顺序。纯等值查找不需要顺序，于是用哈希换常数：平均 O(1)，最坏 O(n)。代价是**没有顺序**——无法范围扫描，也无法只给复合 key 的前缀。这决定了它只能做内部结构和等值索引，不能取代 B+Tree（第 08 讲）。

## 2. 核心机制

### 2.1 两个设计维度

实现数据结构看两点：**数据组织**（布局决定访问成本；磁盘上顺序访问远比内存重要）与**并发**（共享时 latch 的粒度）。哈希表 = **hash function**（快 vs 冲突少）+ **hashing scheme**（多占空间 vs 冲突时多操作）。

### 2.2 哈希函数

输入任意 key，输出确定性整数。DBMS 不需要密码学哈希（SHA-256），key 不泄露、不怕构造碰撞，只看速度和冲突率；课程给出的当前最优是 XXHash3。哈希值本身是随机的，不能假设相邻 key 的哈希也相邻。

### 2.3 静态哈希：线性探查

静态方案尺寸固定，装不下就重建（通常 2 倍），很贵；槽位数通常取预期元素数的 2 倍。它依赖三个不成立的假设：元素数已知、key 唯一、哈希完美。

**linear probe** 用环形数组，冲突往后找空槽。查找从哈希位置线性扫，遇空槽或扫完一圈即不存在，所以槽里必须同时存 key 和 value。

```cpp
// 线性探查 + tombstone：删除不能直接清空槽
bool Insert(const Key& k, const Value& v) {
  size_t i = hash(k) % slots_.size();
  for (size_t n = 0; n < slots_.size(); ++n, i = (i + 1) % slots_.size()) {
    if (slots_[i].state == EMPTY || slots_[i].state == TOMB) {  // 墓碑可复用
      slots_[i] = {k, v, OCCUPIED};
      return true;
    }
    if (slots_[i].key == k) return false;                       // 已存在
  }
  return false;                                                 // 表满，需扩容
}
```

删除是唯一的坑：直接清空会截断「因冲突被放到后面」的 key。用 **tombstone**（最常用，插入可复用）或搬移后续元素（极贵，几乎没人用）。定长值内联；变长放独立页，槽里存 hash + RID。非唯一 key 可挂链表，也可重复存 key。

优化：专用表、页头 bitmap 记空槽/墓碑、版本号整体清空；`absl::flat_hash_map` 是工业级实现。

### 2.4 Cuckoo Hashing

多个哈希表（或一张表 + 多个 seed）。插入算多个位置挑空槽；全满就随机踢掉受害者，把它重哈希到另一个位置。踢出链成环时换 seed 或扩表重建。查找删除 O(1)，插入可能很贵；实践中常是一张表 + 多个函数，O(1) 有常数。

### 2.5 动态哈希：三条扩容路线

- **chained**：每槽挂桶链，冲突追加；查找先哈希再扫链，最坏 O(n)，桶指针处常放 Bloom filter。
- **extendible**：桶满就分裂。维护 global/local depth；local < global 只加目录项，否则目录翻倍。只搬被分裂桶。
- **linear hashing**：无目录，维护 split pointer。任何桶溢出都触发分裂，但分裂指针指向的桶；用 `key % n` 与 `key % 2n`，指针扫完一轮丢掉旧函数。

```
linear hashing：n=4，split 指向 0
  bucket[0] 分裂成 bucket[0] 与 bucket[4]（用 key % 8 重算）
  split 前进到 1；1..3 仍用 key % 4
  指针走到 n（=4）时，丢弃 key % 4，全部改用 key % 8
```

删除反向：指针上方的桶空了可合并回退，但通常延迟收缩，避免删完就插的抖动。

## 3. 对比与权衡

| 方案 | 查找 | 插入 | 空间 | 实现复杂度 | 什么时候选它 |
|---|---|---|---|---|---|
| linear probe | 快，cache 友好 | 快，可能触发扩容 | 省指针，高负载退化 | 低（删除要墓碑） | 内存中的 page table、join 构建表、批量构建 |
| chained | 中，要追指针 | 快，桶可无限长 | 有指针开销 | 低 | 元素数未知、删除频繁、实现要简单 |
| cuckoo | 最坏也是常数次 | 可能很贵，会成环 | 需要低负载因子 | 中 | 读远多于写、查找要有硬上界 |
| extendible | 快，目录定位 | 分裂局部化 | 目录可能翻倍 | 中高 | 磁盘上的动态哈希索引（早期系统） |
| linear hashing | 快，最多两次哈希 | 扩容摊平 | 无目录开销 | 中 | 渐进扩容、又不想维护目录 |

## 4. 关键数字

- 平均 O(1)、最坏 O(n)、空间 O(n)。
- 静态表扩容：新表通常是原来的 2 倍；槽位数通常取预期元素数的 2 倍。
- 线性探查用 tombstone 删除，墓碑槽可复用。
- extendible hashing 的目录在 local depth == global depth 时翻倍。
- linear hashing 的例子：n=4 分裂后按 `key % 8` 重算，指针扫完 8 个槽后丢掉旧函数。
- libcuckoo 默认 6 个哈希函数（字幕），这是「读快写贵」的具体代价。
- ClickHouse 按 key 类型分设约 20 张哈希表（字幕），说明「通用哈希表」在工程上并不存在。
- 哈希索引只支持等值查找，范围查询要回 B+Tree。

## 5. 工程视角

- **PostgreSQL**：默认索引是 B+Tree，哈希索引要显式 `CREATE INDEX ... USING hash`。它内部用的是 linear hashing（字幕），只支持等值查找，所以优化器只在等值谓词上考虑它；WAL 普及后哈希索引才变得可靠，这也是它长期不受推荐的原因之一。
- **`absl::flat_hash_map`**：线性探查 + SIMD 扫控制字节，是「内存里最快」这一档的代表；代价是删除靠墓碑、rehash 后迭代器失效、高负载因子时退化。
- **ClickHouse**：按 key 类型拆成多张专用哈希表（字符串、整数、大字符串各一套），因为通用实现要为「任意 key」付出分支和间接寻址。
- **hash join 构建侧**：build 表就是一张哈希表，key 是 join key，value 是行指针；build 侧放不下时分区溢出到磁盘（grace hash join，第 12 讲）。
- **线上症状**：join 内存暴涨或落盘，通常是 build 侧基数估计偏小；哈希索引在大量删除后变慢，先看墓碑比例和桶链长度，而不是重建整个索引。
- **可执行的一条**：给 join 预留内存时按 `build 行数 × 2 × (key + value)` 估，比「按行数估」稳；超出预算就让优化器选 grace hash 或 sort-merge，不要硬撑。

## 6. 常见误区

1. **「哈希表 O(1)，一定比 B+Tree 快」** → 只对单点等值查找成立；范围扫描、排序、前缀查找都做不了，常数项（哈希、探测、cache miss）也可能更大。
2. **「删除就是把槽清空」** → 会截断后续冲突元素的查找路径，必须用墓碑或搬移。
3. **「墓碑没有成本」** → 墓碑占槽位、拉长探测链，大量删除后表「假满」，要重建或后台清理。
4. **「哈希函数越复杂越安全」** → DBMS 不需要抗碰撞安全，XXHash3 这类快函数足够；SHA-256 只会白烧 CPU。
5. **「cuckoo 的插入也是 O(1)」** → 踢出链可能很长甚至成环，最坏要重建表；它的优势在查找，不在写入。

## 7. 自测

**Q1**：线性探查的槽里为什么必须存 key？
<details>答案：查找要从哈希位置向后扫，靠比较 key 判断是不是目标，遇到空槽才能停。只存 value 就无法区分「冲突过来的别的 key」和目标。</details>

**Q2**：墓碑和「搬移后续元素」各自的代价？
<details>答案：墓碑简单、插入可复用，但占槽位、拉长探测链，删除多了会假满；搬移能真正释放槽位，但必须精确找出原本因冲突而放在后面的元素并重算，极贵。</details>

**Q3**：extendible hashing 何时只加目录项、何时翻倍目录？
<details>答案：桶分裂后看 local depth：小于 global 时还有别的目录项指向同一个桶，只需新增一项指向新桶；等于 global 时必须目录翻倍、global 加一。</details>

**Q4**：linear hashing 为什么分裂「不一定溢出的那个桶」？
<details>答案：它要按 split pointer 顺序把旧哈希函数的地址空间迁到新函数，保证指针前用新函数、指针后用旧函数；只分裂溢出的桶就无法用两个函数一致定位。</details>

**Q5**：cuckoo hashing 成环怎么办？
<details>答案：踢出链回到起点或超过阈值就判成环，用新 seed 重建（少见）或扩表重建（常见）；重建后所有 key 重新分布。</details>

**Q6**：hash join 的 build 侧为什么怕基数估计错误？
<details>答案：build 侧大小由优化器估计，估小了会选错算法或分配不足，哈希表放不下、分区溢出到磁盘，延迟从内存级掉到磁盘级。</details>

## 8. 与其它讲的关系

- 依赖：[第 04 讲](04-memory-management.md) 的 page table（就是一张哈希表），[第 03 讲](03-database-storage-1.md) 的页与 RID。
- 被谁用：第 08 讲说明索引为什么最终选 B+Tree；第 11、12 讲的 hash aggregation 与 hash join 直接用本讲的表；第 10 讲的 latch 设计同样适用。
- 对照：Project #1 的 page table 是哈希表；Project #3 的 hash join 会实现一张临时哈希表。

## 9. 术语速查

- `hash function` — 哈希函数 — 把 key 映射为整数。
- `linear probe` — 线性探查 — 冲突后顺序找下一个空槽，环形数组。
- `tombstone` — 墓碑 — 防止截断探测链的删除标记。
- `cuckoo hashing` — 布谷鸟哈希 — 多个位置、踢出重放。
- `chained hashing` — 链地址法 — 每个槽挂一条桶链。
- `extendible hashing` — 可扩展哈希 — 目录位数 + 桶局部深度，分裂局部化。
- `linear hashing` — 线性哈希 — split pointer 渐进分裂，两个哈希函数交替。
- `load factor` — 负载因子 — 元素数 / 槽位数，决定冲突率和扩容时机。
