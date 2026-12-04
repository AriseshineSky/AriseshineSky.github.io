# 27 · 数据库系统

**一句话：** 关系模型把“对象和指针”变成“表和 join”，再用日志、锁或 MVCC 同时买到原子性、隔离性和崩溃恢复。

> 视频：[27 - 数据库系统](https://www.bilibili.com/video/BV1eqEA6JEZA/)
> 讲义：[lect27.md](https://jyywiki.cn/OS/2026/lect27.md)
> 专栏：[jyy 操作系统原理 2026](/learning/jyy-os/)

## TL;DR

- 文件系统给的是“原始” API：字节数组 + 目录。应用程序真正要的是对数据结构的 CRUD，于是要么用目录/文件硬凑，要么直接把数据结构 mmap 到磁盘上。
- 关系模型（Codd，1981 图灵奖）只有一条规则：everything is a table，每行一个对象，对象之间用 id 引用。`struct` 就是表的一行。
- ACID 里最难的是 A、I、D：长事务允许混合任意计算，还要 all-or-nothing、等价于串行执行、崩溃后不损坏。
- 实现上，查询是编译优化（语义等价的 rewriting），执行是超级复杂的并发程序：2PL 边执行边上锁 + 死锁检测回滚，或 MVCC 每次开一个 copy-on-write 分支、commit 时 merge。
- 数据库持久化仍然靠 write-ahead logging，和 26 讲的文件系统是同一套机制；差别是数据库把并发控制也一起做了。
- 做“国民级”应用时 SQL 的透明性变成负担，于是做减法：key-value store（Redis）、文档（MongoDB）、列（Cassandra）、分布式 SQL（Spanner、TiDB、CockroachDB），以及 AI 时代的 vector database。

## 1. 文件系统之上：应用数据怎么存

文件系统能给的只有文件和目录，好处是 UNIX 工具全能用：`find`、`grep`，甚至用 symlink 实现“引用”，还天然 agent friendly。代价是每次都要绕一圈系统调用，有隐藏的读写放大，而且崩溃一致性要自己小心。

课程主页就是一个合适的小规模选择：提交落在 `/var/www/filerecv/OS2026/M1/[stuid]`，`2026-04-04-19-26-43.tar.bz2` 是提交，同名的 `.result` 是结果。统计 Accepted 就是 `cat **/*.result | grep ... | wc -l`，rejudge 就是 `rm` 掉一批结果——因为数据结构就是目录名。

“直接用文件存数据结构” 也是一种 hack：在虚拟磁盘上放 superblock、`struct student`、`struct course`，然后 `enroll(s, c)`、`expel(s)` 直接操作它。

```c
struct superblock { struct student *s; struct course *c; };
struct student { char stuid[16]; ... };
```

可以直接 mmap 到内存，让指针真正指向磁盘。两个坑：mmap 区域不会自动 write back，需要 `msync(2)`；而 `msync` 并不保证 crash consistency，还要额外的 `fdatasync`。如果分配器总是从固定位置分配，就能把整个数据结构钉在磁盘上，甚至实现 WAL：

```c
struct superblock { u32 magic; char wal[256]; ... };
```

任何操作先把 side effect 写进 `wal`，再执行操作，最后清除 WAL。恭喜，这就是 single-level store（持久内存时代可能复活）。

## 2. 关系模型：一切皆表

我们的计算机是 pointer machine，`malloc` 常数大小就能拼出任意数据结构，指针就是对象之间的关系：

```c
struct node {
    char value[32];            // Record
    struct node *left, *right; // Pointers
};
```

Codd 的洞见是：用户不该知道机器里数据怎么组织。于是把指针显式化成 id 列，把解引用显式化成 join：

```sql
SELECT Courses.Title
FROM Student
JOIN Takes_Course ON Student.ID = Takes_Course.ID
JOIN Courses ON Takes_Course.ClassID = Courses.ClassID
WHERE Student.Name LIKE '张%';
```

这就是“指针配对”。选课系统里管理员、教务员、教师、学生看到不同的表和操作，本质是同一个关系模型的不同视图。

## 3. ACID：为什么需要“事务”

- **A**tomicity：要么全做，要么全不做。批量导入选课必须 all-or-nothing。
- **C**onsistency：事务把系统从一个合法状态带到另一个合法状态。
- **I**solation：并发执行的效果等价于某种串行执行（serializability）。
- **D**urability：commit 之后即使 crash 也不丢。

关键是事务可以任意长、可以混合任意计算：

```c
tx_begin();
if (user1.balance < m) tx_abort();   // 这里可以写 SQL，也可以写任意代码
user1.balance -= m;
user2.balance += m;
tx_commit();
```

这不只是一把大锁。粗粒度加锁能给出正确性，但全校一起选课时性能不可接受；数据库要在保持语义的前提下用细得多的锁、以及完全自动的崩溃恢复。学会《操作系统》之后，ACID 可以读成“并发控制 + 日志”这两章的组合。

## 4. 实现：查询优化 + 并发控制 + WAL

查询优化就是编译器：SQL 是声明式描述，优化器做语义等价的 rewriting，选出执行计划。

执行端是一个超级复杂的并发程序。每个 SQL 只操作数据库的一部分，用 write-ahead logging 维护磁盘上的数据结构（和 26 讲一样）。但并发控制比文件系统难得多，因为事务里能塞任意代码：

```text
T1: tx_begin(); x = 1; may_crash(); y = 2; tx_commit()
T2: tx_begin(); y = 1; sleep(100000); x = 2; tx_commit()
```

两种主流做法：

| 方案 | 机制 | 代价 |
| --- | --- | --- |
| 2PL（两阶段锁） | 边执行边上锁，commit 时统一释放；死锁靠 detection 发现后 rollback | 锁开销、死锁重试 |
| MVCC | 每次事务开一个新 branch（copy-on-write），commit 时往 main merge，冲突则 rollback | 版本存储、垃圾回收 |

MVCC 的说法就是“每次都开一个新的 git branch”，这个类比在 25 讲讨论快照时已经用过。

## 5. SQLite：一个文件就是一个数据库

SQLite 的官方定位是“一个实现了小型、快速、自包含、高可靠、功能完整的 SQL 数据库引擎的 C 库”，也是世界上使用最广的数据库引擎。它就是一个建立在文件之上、支持 SQL 的数据结构，Android、iOS、macOS、Chrome 里都内嵌了它。零配置、发行版自带 `libsqlite3.so`，适合“年轻人的第一个应用”。

对课程来说它的价值在于：把 26 讲的文件系统、本讲的 B+ Tree 索引、WAL 和事务放在一个能读懂的代码库里。

## 6. 从 SQL 到 NoSQL（NewSQL）

“国民级”应用里，透明的 SQL 变成负担。比如查两个人的聊天记录：

```sql
SELECT * FROM chat_records
WHERE (sender_id = @u1 AND receiver_id = @u2)
   OR (sender_id = @u2 AND receiver_id = @u1)
ORDER BY timestamp DESC LIMIT 10;
```

语句正确，但压力全给到引擎：分库、分表、读写分离、索引、缓存。你永远无法预知程序员会写出怎样的 query，提供了功能就等于允许被滥用，最终变成 performance bug——这是所有 systems 都逃不掉的 tech debt（`fork()` 也是例子）。

办法是做减法：只支持一个够用但能 scale out 的子集。key-value store 让应用自己用 key 组织数据（`user:{uid}`、`user:{uid}:like_history`），对 key 做 hash 做 load balance，再让一切 append-only（LSM-Tree、只支持 append 的 list），分布式高性能高可靠就完成了。

- **Redis**：everything is in-memory，GET/SET 之上支持 String、List、Set、Hash、Sorted Set、Stream，甚至 `MULTI/WATCH/EXEC` 事务；典型用法是当缓存，点赞写内存，再定期合成一条持久化插入。
- **MongoDB**：key → BSON（Binary JSON，比 JSON 类型多），document 是可变结构。
- **Cassandra**：column family，CQL 仍是 table 模型，但限制了滥用。
- **Spanner / TiDB / CockroachDB**：提供完整 SQL，靠分布式共识做副本。
- **Vector database**：embedding model 把 context 映射成高维向量，距离近即语义近；数据库存向量并做 ANN（Approximate Nearest Neighbor）检索，是 AI 应用的新基础设施。

## 自测

1. 为什么说“关系模型让用户不必知道数据在机器里怎么组织”？
   <details><summary>答案</summary>

   因为模型层只有表和列，对象间关系用 id 表达，解引用用 join 表达。物理上是否存在索引、数据是行存还是列存、有没有分区，都不影响 SQL 的语义。对比 `struct node { node *left, *right; }`：一旦把指针写进类型，物理布局就固定了。

   </details>

2. 事务里的 `tx_abort()` 和直接 `exit()` 有什么本质区别？
   <details><summary>答案</summary>

   `tx_abort()` 是模型内的操作：它回滚已经做过的写，让其他事务看到的状态等价于这个事务从未发生。`exit()` 是进程层面的终止，数据库只能靠连接断开检测到异常，然后回滚未 commit 的事务——效果类似，但 abort 是协议的一部分，可以携带错误原因并复用连接。

   </details>

3. 2PL 和 MVCC 各自如何避免“读到别人未提交的中间状态”？
   <details><summary>答案</summary>

   2PL 在读或写的对象上加锁，别人持有排他锁时只能等，因此读不到未提交的中间态。MVCC 给每个事务一个快照（或自己的写分支），读操作看快照，写只改自己的版本，commit 时才尝试合并；冲突就回滚。前者阻塞，后者靠版本和冲突检测。

   </details>

4. 为什么数据库的持久化还是 write-ahead logging，而不是直接改 B+ Tree？
   <details><summary>答案</summary>

   因为一次逻辑修改往往对应多个页的物理修改（叶子分裂、父节点指针、空闲页管理），直接改 B+ Tree 是 crash unsafe 的。先把操作写进日志并 flush，崩溃后 replay，才能把 multi-write 变成原子操作。B+ Tree 的页本身也需要类似 buffer pool 的缓存和 checkpoint 策略。

   </details>

5. 从“文件系统 + 自己定格式”搬到 SQLite，实际买到了什么？
   <details><summary>答案</summary>

   买到的是 ACID：不用再自己写 WAL、自己处理崩溃恢复、自己实现并发控制。代价是 API 变成 SQL（多一层解析和优化），以及可能的性能开销。对小规模应用，这个交换通常划算；到了“国民级”规模再考虑把 SQL 拆成 key-value。

   </details>

## 与实验 / 前后讲的关系

- 26 讲讲文件系统如何用日志保证一致性，本讲把“日志 + 恢复”抽出来做成通用产品，并加上并发控制；21 讲的那个 token 旅程最终也落在这一层。
- 与 lab：本讲对应 M9。M9 要求系统在任意时刻崩溃后仍能恢复到一致状态，讲义给的 WAL 三段式（`TxBegin` / operations / `TxEnd`，加 checkpoint）就是最小可用实现；如果还想让多线程并发访问，就要额外回答本讲的隔离性问题。
- 25 讲的持久化数据结构（Git、btrfs）与本讲的 LSM-Tree、MVCC 是同一族思想：不可变快照 + append-only 修改 + 定期合并。
- 讲义没有指定阅读材料，实现部分指向 CMU 15-445（Andy Pavlo）的课程。