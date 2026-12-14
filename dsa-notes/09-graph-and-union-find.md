# 09 · 图与并查集

**一句话：** 图就是“结点 + 边”，工程上只值得背两种存法（邻接矩阵 O(V²) 空间、邻接表 O(V+E) 空间）和两种建表写法（头插链表、CSR 连续数组）；在图上跑的无非四个套路——BFS 求无权最短路、DFS 求连通块、Kahn 拓扑判环、Dijkstra 求非负权最短路——其中 Dijkstra 的正确性完全建立在“边权非负”上，一有负权就得换 Bellman-Ford，而给它装上一个“朝目标看”的启发函数就成了 A*（关键从“边权非负”换成“`h` 不高估”）；并查集则是“只关心连通性”时的最优解：path compression + union by size 让每次操作均摊 O(α(n))，α 在可想象的输入规模下不超过 4，等于 O(1)。

> 专栏：[数据结构与算法 · C 实现](/learning/dsa/)
> 代码：[examples/ch09_graph_dsu.c](./examples/ch09_graph_dsu.c)

## TL;DR

- **存图先算账**：邻接矩阵固定吃 `V²` 个格子，好处是 `O(1)` 判"u 到 v 有没有边"、写 Floyd 极短；邻接表吃 `O(V + E)`，代价是判边要扫 u 的整条邻居链。`E` 远小于 `V²`（稀疏图）时矩阵里的绝大多数格子是浪费——`V = 10^5`、`E = 2×10^5` 时矩阵要 40 GB，表只要几 MB。
- **建表两种写法**：头插链表（`head[u]` + 每条边一个 `next`）好写、可动态加边，但遍历是"指针跳一次、缓存 miss 一次"；CSR（`start[]` + `to[]`）用一次计数排序把同一结点的出边压成连续数组，遍历是顺序扫内存，同样规模下通常快 2–5 倍，代价是建好后不能改。
- **两种遍历的分工**：BFS 按层扩展，第一次访问到某点的层数就是**无权图最短路**（每条边权重相同）；DFS 一路走到底再回溯，适合求连通块、判环（三色标记）、求拓扑序、做树形 DP。两者都是 `O(V + E)`，区别只在"先宽后深"和"先深后宽"。
- **网格图是隐式图**：每个格子是一个结点，四邻居是边，不需要真的建邻接表。把 `(r, c)` 拍平成 `r * cols + c`，用 `dr/dc` 数组代替四段 `if`，再把走过的格子**原地改成 `'0'`**，`visited` 数组就省了。
- **拓扑排序 = 反复删掉入度为 0 的点**。Kahn 用队列实现，出队计数 `== V` 说明所有点都被删掉（无环）；`< V` 说明剩下的点互相依赖，一定有环。注意：拓扑序不唯一，`Kahn` 的队列换成小顶堆就能得到**字典序最小**的那个。
- **Dijkstra 不能有负权**，原因是一句话：它靠"弹出堆顶即钉死"来保证每个点只处理一次，而负权边能让一个已经钉死的点变得更近，钉死的前提当场破裂。`A→B = 1`、`A→C = 5`、`B→C = -3` 就是最小反例：Dijkstra 先钉死 C = 5，从此不再回头看它，答案错成 5，正确值是 2。
- **Dijkstra + 二叉小顶堆 = `O((V + E) log V)`**：每条边最多触发一次松弛、每次松弛最多压一次堆，堆里最多 `E + 1` 个元素，每个元素进出各 `O(log E)`。堆里存 `(距离, 结点)` 的对，**不做 decrease-key**，而是懒删除：弹出时发现 `d > dist[u]` 就丢掉。
- **并查集只管"连不连通"**：`find` 找根、`union` 合并、再维护一个 `size`（或 `rank`）。两个优化叠加后均摊 `O(α(n))`；只做 path compression 是均摊 `O(log n)`，只做 union by size 是最坏 `O(log n)`（树高有界）。
- **A\* 不是新算法，是换了个堆键**：把 `g` 换成 `f = g + h`，`h ≡ 0` 时逐字退化成 Dijkstra。`h` 可采纳（不高估）保证解还最优，`h` 一致（`h(u) ≤ w(u,v) + h(v)`）才保证“弹出即钉死”仍然成立；一旦高估，最优性当场失效。示例代码在同一张 61×61 网格上，octile 启发的 A\* 展开 61 个点，Dijkstra 展开 2618 个——A\* 省的是**展开数**，不是空间。
- **五个高频坑**：把"入度"和"出度"方向搞反；网格用 `visited` 数组而不是原地标记导致重复计数；Dijkstra 用了 `INT_MAX` 还直接 `dist[u] + w`（溢出）；并查集 `find` 忘了压缩导致链式退化；无向图存边只加了一个方向。

## 本章要回答的问题

1. 邻接矩阵和邻接表各自的空间/时间账怎么算？什么规模下该选哪个？
2. 邻接表的两种写法（头插链表、CSR）差在哪？为什么工程代码偏爱 CSR？
3. BFS 为什么能求最短路？它求的是哪种"最短路"？换成带权图还成立吗？
4. 网格图怎么在不建图的情况下跑 DFS/BFS？`r * cols + c` 和 `c * rows + r` 有什么区别？
5. Kahn 算法为什么"出队数 < V"就等价于有环？拓扑序为什么可能不唯一？
6. Dijkstra 为什么不能处理负权边？给一个具体反例，并说明"钉死"论证在哪一步失效。
7. 用二叉小顶堆实现 Dijkstra，复杂度为什么是 `O((V + E) log V)` 而不是 `O(V log V)`？堆里的“过期条目”是怎么来的？
8. 并查集的 path compression 和 union by size 各解决什么问题？为什么合起来是 `O(α(n))` 而不是 `O(log n)`？
9. A\* 相对 Dijkstra 到底改了什么？`h` 的“可采纳”和“一致”各保证什么？给一个 `h` 高估导致答案变差的例子，并说明网格上 8 邻接为什么不该用 Manhattan 当 `h`。

## 1. 图的两种存法：邻接矩阵与邻接表

### 先把术语对齐

| 概念 | 含义 | 在代码里的样子 |
| --- | --- | --- |
| `V`、`E` | 结点数、边数 | 数组长度 |
| 有向 / 无向 | 边有没有方向 | 无向边要存两次：`u→v` 和 `v→u` |
| 度 | 与该点相连的边数 | 无向图叫度；有向图分入度、出度 |
| 权 | 边上带的数（距离、费用） | 邻接表里多存一个 `w` |
| 连通块 | 互相可达的点集（无向图） | DFS/BFS 一次扫掉的点 |
| 稠密 / 稀疏 | `E` 接近 `V²` / `E` 是 `O(V)` 量级 | 决定用矩阵还是表 |

无向图存成邻接表时**必须加两条边**（`u→v` 和 `v→u`），否则 DFS 走不回去；这是"图论题莫名其妙少了一半连通块"的第一嫌疑人。

### 邻接矩阵：一个二维数组

```c
/* V 个结点，w[u][v] 表示 u -> v 的边权；无边填 0 或无穷 */
int w[V][V];

/* 无向边 u - v，权重 7 */
w[u][v] = 7;
w[v][u] = 7;
```

- 空间 `O(V²)`：`V = 10^4` 时是 `10^8` 个 `int` = 400 MB，直接出局。
- 判边 `O(1)`：`w[u][v] != INF` 就是答案。
- 遍历 u 的所有邻居 `O(V)`：不管 u 实际有几个邻居，都得扫满一整行。
- Floyd 全源最短路的三重循环 `O(V³)` 天然长在矩阵上，`V ≤ 500` 时它是最好写的"全源"解法。

### 邻接表：只存真实存在的边

```c
/* 头插链表版：head[u] 是 u 的第一条出边，边用数组存，next 串起来 */
typedef struct {
    int to;
    int w;
    int next;
} Edge;

int head[V];      /* 全部初始化为 -1 */
Edge edges[E];    /* 无向图要开 2E */

/* 加边 u -> v（头插：新边永远插在链表头，O(1)） */
static void add_edge(int u, int v, int w, int *m)
{
    edges[*m].to = v;
    edges[*m].w = w;
    edges[*m].next = head[u];
    head[u] = (*m)++;
}
```

- 空间 `O(V + E)`：只存存在的边，`V = 10^5`、`E = 2×10^5` 也就几 MB。
- 判边 `O(deg(u))`：要扫 u 的邻居链。
- 遍历 u 的邻居 `O(deg(u))`：这是所有图算法的实际代价来源。

### 选型表

| 场景 | 选 | 理由 |
| --- | --- | --- |
| 稀疏图（`E = O(V)`，绝大多数真实图） | 邻接表 | 空间差一个量级 |
| 稠密图（`E ≈ V²`）、`V ≤ 1000` | 邻接矩阵 | 表反而多一层指针开销 |
| 要反复判"u、v 之间有没有边" | 邻接矩阵 | `O(1)` vs `O(deg)` |
| 要跑 Floyd | 邻接矩阵 | 三重循环直接读写 `w[i][j]` |
| 要跑 Dijkstra / BFS / DFS / Kahn | 邻接表（CSR） | 只关心出边 |

一句话：**矩阵是"查得快"，表是"存得省"**。图的规模一过万，矩阵基本就没得选了。

## 2. 建图的两种写法：头插链表与 CSR

同一张图，邻接表可以写成"链"也可以写成"块"。这不是风格问题，是缓存命中率问题。

### 写法一：头插链表

上一节那段 `add_edge` 就是。它的形状是：

```
head[0] -> e3 -> e1 -> e0 -> -1
head[1] -> e5 -> e4 -> -1
```

- 优点：`O(1)` 加边，可以边读输入边建图，不用知道 `E` 的精确分布。
- 缺点：**遍历一条邻居链 = 一串随机访存**。`edges[e].next` 指向哪里完全取决于加边顺序，CPU 预取器完全猜不到。图算法的时间几乎全花在这里。

### 写法二：CSR（compressed sparse row）

CSR 把同一结点的出边**压成连续的一段**，用两个数组表示：

- `start[i]`：结点 `i` 的出边在 `to[]` 里的起始下标；
- `start[i + 1]`：结束下标（左闭右开）；于是 `start` 有 `V + 1` 个元素。
- `to[]`：长度 `E`，装着所有出边的终点（有权图再加一个并行的 `w[]`）。

建法就是一次**计数排序**，三步：

```c
/*
 * 把边表 (a <- b，即 b -> a) 建成 CSR。
 * start[i]..start[i+1]-1 是结点 i 的出边在 to[] 里的区间。
 */
static bool build_csr(int n, int **prerequisites, int m, int **out_start, int **out_to)
{
    int *outdeg = calloc((size_t)n, sizeof *outdeg);      /* 1. 数出度 */
    int *start = malloc(((size_t)n + 1) * sizeof *start);
    int *to = malloc((size_t)m * sizeof *to);
    int *cursor = malloc((size_t)n * sizeof *cursor);

    if (!outdeg || !start || !to || !cursor) { /* 省略清理 */ return false; }

    for (int i = 0; i < m; i++) outdeg[prerequisites[i][1]]++;   /* b 的出度 */

    start[0] = 0;                                          /* 2. 前缀和 */
    for (int i = 0; i < n; i++) start[i + 1] = start[i] + outdeg[i];

    memcpy(cursor, start, (size_t)n * sizeof *cursor);      /* 3. 填终点 */
    for (int i = 0; i < m; i++) {
        int u = prerequisites[i][1];
        int v = prerequisites[i][0];
        to[cursor[u]++] = v;
    }

    free(cursor);
    free(outdeg);
    *out_start = start;
    *out_to = to;
    return true;
}
```

遍历时只剩一个 `for`，而且内存是连续的：

```c
for (int i = start[u]; i < start[u + 1]; i++) {
    int v = to[i];   /* 顺序读，预取器友好 */
}
```

| 维度 | 头插链表 | CSR |
| --- | --- | --- |
| 空间 | `O(V + E)` + 每条边一个 `next` | `O(V + E)`，无额外指针 |
| 建图 | `O(E)`，可增量 | `O(V + E)`，一次性 |
| 遍历一条邻居链 | 指针跳转，缓存不友好 | 连续扫描 |
| 追加边 | `O(1)` | 不支持（要重建） |
| 适用 | 边在运行时才知道、需要动态加点 | 静态图，算法跑很多遍 |

**结论**：LeetCode 上两种都能过；但凡是"图跑很多遍"的场景（编译器、图数据库、SPFA 反复松弛），CSR 是默认答案。本章的 Kahn 用 CSR，Dijkstra 用头插链表——两种写法都见一遍，之后按场景选。

## 3. 遍历：BFS 求最短路，DFS 求连通块

### BFS：按层扩散，第一次到达即最短

```c
/* 无权图：从 s 出发，dist[i] 是边数意义下的最短距离 */
static void bfs(int s, int n, const int *start, const int *to, int *dist)
{
    for (int i = 0; i < n; i++) dist[i] = -1;

    int *queue = malloc((size_t)n * sizeof *queue);
    int head = 0, tail = 0;

    dist[s] = 0;
    queue[tail++] = s;

    while (head < tail) {
        int u = queue[head++];
        for (int i = start[u]; i < start[u + 1]; i++) {
            int v = to[i];
            if (dist[v] != -1) continue;    /* 访问过就不再入队 */
            dist[v] = dist[u] + 1;
            queue[tail++] = v;
        }
    }
    free(queue);
}
```

正确性的关键是**入队时就把 `dist` 写好**，而不是出队时才写。BFS 的队列保证"所有距离为 k 的点都排在距离为 k+1 的点前面"，所以某点第一次被看到时，那个 `dist[u] + 1` 已经是它能拿到的最小值。

- 队列用数组 + 头尾下标即可，**出队不必真删元素**，`head++` 就够了。`V` 个点的队列最多长 `V`。
- BFS 求的是**边数最少**的路径，不是"权重最小"。带权图上 BFS 会给错答案，必须换 Dijkstra（非负权）或 Bellman-Ford（允许负权）。
- 一个常见变体是"多源 BFS"：把所有源点一次性入队，`dist` 全初始化为 0。腐烂的橘子、01 矩阵这类题都是这个套路，本质是"加一个超级源点"。

### DFS：一路到底，回头再试

三色标记是 DFS 判环的标准写法，也是"图论 DP"的骨架：

```c
/* 0 = 未访问，1 = 在栈上（灰），2 = 已完成（黑） */
static bool dfs_has_cycle(int u, const int *start, const int *to, int *color)
{
    color[u] = 1;
    for (int i = start[u]; i < start[u + 1]; i++) {
        int v = to[i];
        if (color[v] == 1) return true;                       /* 回边 = 环 */
        if (color[v] == 0 && dfs_has_cycle(v, start, to, color)) return true;
    }
    color[u] = 2;
    return false;
}
```

- 灰色表示"还在递归栈上"，撞到灰色就是撞到了自己的祖先，这条边是**回边**，等价于有环。只区分"访问过/没访问过"（两色）在有向图上是错的——那样会把 `a→b`、`a→c`、`b→c` 这种菱形当环。
- 求无向图的连通块更简单：外层循环对每个未访问点 `count++` 然后 DFS 一次，DFS 内部只管扩散。
- 递归深度最坏是 `V`。`V = 10^5` 的链状图在默认 8 MB 栈上会爆，工程里要么扩栈、要么改显式栈（本章示例代码就是显式栈，见下一节）。

### 网格图：把二维下标拍平

网格是最常见的"隐式图"：不需要建邻接表，`(r, c)` 的四个邻居就是 `(r±1, c)`、`(r, c±1)`。

```c
int cols = grid_col_size[0];
int idx = r * cols + c;       /* 拍平 */
int cr = idx / cols;          /* 还原 */
int cc = idx % cols;
```

三个要点：

1. **拍平公式是 `r * cols + c`**，不是 `c * rows + r`。前者只在 `r < rows && c < cols` 时双射；后者需要 `c < cols && r < rows` 反过来配 `% rows`，写混了就会有两个格子映射到同一个下标（静默错答案，不崩）。
2. **四个方向用数组**，别写四段 `if`：

   ```c
   static const int dr[4] = {-1, 1, 0, 0};
   static const int dc[4] = {0, 0, -1, 1};

   for (int k = 0; k < 4; k++) {
       int nr = cr + dr[k];
       int nc = cc + dc[k];
       if (nr < 0 || nr >= rows || nc < 0 || nc >= cols) continue;
       ...
   }
   ```
3. **原地标记省掉 `visited`**：走到的 `'1'` 直接改成 `'0'`。代价是**输入被破坏**，所以要确认题目允许改（LC 200 允许，且"淹没"比维护 `visited` 少一半访存）。

如果改成二分图染色（`0/1` 两种颜色互相排斥），`dr/dc` 的写法完全一样，只是标记从"淹没"变成"染成相反色"。

## 4. 拓扑排序：Kahn 算法与"有环"判定

### 入度就是这个点"还欠多少前置"

有向图 `b → a` 读作"先修 b 才能修 a"，`indeg[a]` 就是 a 还没满足的先修课数量。入度为 0 的点 = 没有任何前置 = 现在就能做。做完它，把它指向的点的入度减一（"这门先修课结清了"），减到 0 就也能做了。

### Kahn 的骨架

```c
bool can_finish(int num_courses, int **prerequisites, int prerequisites_size,
                int *prerequisites_col_size)
{
    (void)prerequisites_col_size;

    if (num_courses <= 0) return true;
    if (prerequisites == NULL || prerequisites_size <= 0) return true;

    int *start = NULL, *to = NULL;
    if (!build_csr(num_courses, prerequisites, prerequisites_size, &start, &to)) {
        return false;
    }

    int *indeg = calloc((size_t)num_courses, sizeof *indeg);
    int *queue = malloc((size_t)num_courses * sizeof *queue);
    if (indeg == NULL || queue == NULL) { /* 省略清理 */ return false; }

    for (int u = 0; u < num_courses; u++) {
        for (int i = start[u]; i < start[u + 1]; i++) {
            indeg[to[i]]++;                       /* 一条 u -> v，v 的入度 +1 */
        }
    }

    int head = 0, tail = 0;
    for (int i = 0; i < num_courses; i++) {
        if (indeg[i] == 0) queue[tail++] = i;     /* 入度为 0 的先进队 */
    }

    int studied = 0;
    while (head < tail) {
        int u = queue[head++];
        studied++;
        for (int i = start[u]; i < start[u + 1]; i++) {
            if (--indeg[to[i]] == 0) queue[tail++] = to[i];
        }
    }

    return studied == num_courses;                /* 全出队 = 无环 */
}
```

`studied == num_courses` 是**唯一**的判定标准。不要写"队列空了就是无环"——队列空只是因为没人能进队，剩下的点照样可能成环。

### 为什么"出队数 < V"等价于有环

把过程想成"剥叶子"：一个有限的有向图里，如果还有没被剥掉的点，那这些点里**一定能找出一个环**。证明用反证：假设剩下的子图无环，那它就是一个 DAG，DAG 至少有一个入度为 0 的点（取最长路径的起点），这个点早就该被剥掉了，矛盾。

于是：

- 无环 → 所有点都能被剥掉 → `studied == V`；
- 有环 → 环上的点入度永远 ≥ 1（环内互相提供前置）→ 永远进不了队 → `studied < V`。

举个最小例子：`numCourses = 2`，`prerequisites = [[1,0],[0,1]]`。初始 `indeg = [1, 1]`，队列空，`studied = 0 < 2`，返回 `false`。整个算法**一次循环都没进**，这就是"环上的点互相卡住"的最直观样子。

### 三个延伸

- **字典序最小的拓扑序**：把队列换成小顶堆，每次取编号最小的入度 0 点。`O((V + E) log V)`。
- **DFS 版拓扑序**：后序（`color[u] = 2` 那一刻）把 u 压栈，最后整体反转就是拓扑序。代价是递归深度，好处是不用存入度数组。
- **拓扑序 + DP**：DAG 上求"最长路 / 路径计数 / 方案数"时，按拓扑序递推就天然满足"用到的状态都算好了"。这也是"为什么拓扑排序是无环图上 DP 的前置"。

## 5. Dijkstra：负权禁令与小顶堆实现

### 松弛：最短路算法的共同动作

```c
if (dist[u] + w < dist[v]) {
    dist[v] = dist[u] + w;   /* 用 u 中转比现有路径更短，更新 */
}
```

所有最短路算法（BFS、Dijkstra、Bellman-Ford、SPFA、Floyd）都只是"按不同顺序做松弛"。区别在于**顺序**，而顺序决定了正确性前提。

### Dijkstra 的"钉死"论证，以及它为什么怕负权

Dijkstra 从源点开始，每次从"未确定集合"里取 `dist` 最小的点 `u`，宣布它的答案已经最优，然后用它去松弛邻居。

论证是这样的：设 `u` 是当前 `dist` 最小的未确定点，`d = dist[u]`。任何从源点到 `u` 的其他路径，都要先经过某个未确定点 `x`，那么这条路径的长度至少是 `dist[x] + (x 到 u 的那段) ≥ dist[x] ≥ d`。所以没有更短的路径了，`u` 可以钉死。**注意那个 `≥ dist[x]`**：它要求"经过 x 之后只会更长"，也就是**边权非负**。

反例（这也是本章自测要手算的）：`A→B = 1`、`A→C = 5`、`B→C = -3`。

- 初始 `dist = [A:0, B:∞, C:∞]`。弹出 A，松弛得 `B = 1`、`C = 5`。
- 未确定点里最小的是 B（1），钉死 `dist[B] = 1`，松弛 `C = min(5, 1 + (-3)) = -2`。
- 这一步就错了：C 已经被改小，说明"先弹出即最优"不成立。若按最短距离顺序，A 之后应该先处理 B 再处理 C 是对的，但**如果 C 原本更小**（比如 `A→C = 0`、`A→B = 1`、`B→C = -5`），C 会被先钉死在 0，而正确答案是 −4。

工程结论：**边权有负数就别用 Dijkstra**。可选：

| 场景 | 算法 | 复杂度 |
| --- | --- | --- |
| 非负权单源 | Dijkstra + 二叉堆 | `O((V + E) log V)` |
| 有负权、无负环 | Bellman-Ford | `O(VE)` |
| 有负权、稀疏、实践快 | SPFA（Bellman-Ford 的队列优化） | 平均快，最坏仍 `O(VE)` |
| 全源、`V ≤ 500` | Floyd | `O(V³)` |
| 全源、稀疏 | 对每个点跑一次 Dijkstra | `O(V(V + E) log V)` |

### 小顶堆版本：为什么是 `O((V + E) log V)`

关键在"堆里放什么"。放 `(当前距离, 结点)`，每次取距离最小的；**不做 decrease-key**，而是懒删除：

```c
while (heap_pop(&h, &cur)) {
    int u = cur.node, d = cur.dist;

    if (d > dist[u]) continue;          /* 过期条目：u 已被更短的路径钉死 */

    for (int e = head[u]; e != -1; e = edges[e].next) {
        int v = edges[e].to, w = edges[e].w;
        if (d + w < dist[v]) {
            dist[v] = d + w;
            heap_push(&h, d + w, v);    /* 直接压新条目，旧条目留着当垃圾 */
        }
    }
}
```

复杂度账：

- 每条边最多被扫描一次（每个点真正出堆一次），所以**成功松弛 ≤ E 次**，总压堆次数 ≤ `E + 1`。
- 每次压/弹都是 `O(log E)` = `O(log V²)` = `O(log V)`（因为 `E ≤ V²`）。
- 合计 `O((V + E) log V)`。`E` 是 `O(V)` 的稀疏图里，它退化成 `O(V log V)`；`E = O(V²)` 的稠密图里是 `O(V² log V)`，此时朴素 `O(V²)` 版反而更快——这就是"稠密图不用堆"的原因。

两个细节：

- **`d > dist[u]` 的跳过不能省**。省了不会错，但会把堆里所有过期条目都展开一遍，`O(E)` 次无意义扫描；更糟的是如果 `d` 已经是旧值，松弛会写出更差的 `dist`（不会，因为 `d + w < dist[v]` 会拦住）。总之省了就是白跑。
- **堆容量按 `1 + E` 预留**。压堆次数上界就是它，不需要动态扩容；实在不放心就写 `realloc` 版本。

## 6. 并查集，以及本章的易错点清单

### 三个操作

```c
typedef struct {
    int *parent;     /* parent[i] 是 i 的父亲，根满足 parent[root] == root */
    int *size;       /* 只在根上有意义：这个集合的结点数 */
    int n;           /* 两个数组长度都是 n + 1，下标 0 浪费：结点常从 1 开始 */
} DSU;

/* 查根：不走完到根不算结束 */
static int dsu_find(DSU *d, int x)
{
    int root = x;
    while (d->parent[root] != root) root = d->parent[root];

    while (d->parent[x] != root) {           /* 第二趟：路径压缩 */
        int next = d->parent[x];
        d->parent[x] = root;
        x = next;
    }
    return root;
}

/* 合并：小树挂大树，返回 false 表示本来就在同一集合 */
static bool dsu_union(DSU *d, int x, int y)
{
    int rx = dsu_find(d, x);
    int ry = dsu_find(d, y);

    if (rx == ry) return false;              /* 已经连通 —— 判环的钩子 */

    if (d->size[rx] < d->size[ry]) { int t = rx; rx = ry; ry = t; }
    d->parent[ry] = rx;
    d->size[rx] += d->size[ry];
    return true;
}
```

`dsu_union` 内部已经先 `find` 再挂，所以调用方不必"先查再合"；但要在加边前判断"会不会成环"，就得自己写 `find(u) == find(v)`。**`parent` 数组初始化成 `parent[i] = i`**（每个点自成一个集合），漏掉这步是"结果全错但程序不崩"的经典原因。

### path compression 在修什么

不优化时，`union` 可能把集合长成一条链：`1 ← 2 ← 3 ← ... ← n`，此时 `find(n)` 要 `O(n)`。

path compression 在 `find` 的返回路上**把路径上每个点直接挂到根**，于是第二次查同一个点基本是 `O(1)`。它是**摊还**优化：单次 `find` 最坏仍是 `O(n)`，但 `m` 次操作总共 `O(m log n)`（只做压缩时）——因为没有压缩的那一次把路径压扁了，后面的查都变便宜了。

### union by size 在修什么

合并时把**小树挂到大树**（`size` 小的是小树）。这样任何点的深度上界是 `log n`：每次它的深度 +1，都是因为它所在集合至少翻了一倍。

只做 union by size（不压缩）时，树高 `≤ log₂ n`，`find` 最坏 `O(log n)`，而且这个界是**每个操作**的，不是摊还的。

### 两个一起用：`O(α(n))`

| 优化组合 | 单次 `find` | `m` 次操作总计 |
| --- | --- | --- |
| 都不做 | `O(n)` | `O(mn)` |
| 只 union by size | `O(log n)` 最坏 | `O(m log n)` |
| 只 path compression | `O(n)` 最坏 | 摊还 `O(m log n)` |
| 两个都做 | `O(α(n))` 摊还 | `O(m α(n))` |

`α` 是反阿克曼函数，增长慢到荒唐：`α(n) ≤ 4` 对所有 `n < 10^600` 成立。所以工程上直接**当成 O(1)**，但写复杂度时写 `O(α(n))` 才是准确说法。

### 并查集能做什么，不能做什么

能：维护连通性、判环（加边即成环）、Kruskal 最小生成树、等价类合并、离线查询的"按时间倒序加边"、带权并查集（维护"到根的距离/相对关系"，如除法求值题）。

不能：**删边**（不支持拆分）、求最短路（它只记连通性，不记路径）、要求给出具体路径。要这些就换图算法或 Link-Cut Tree。

### 本章易错点清单

1. **无向图只加了一条边**。`add_edge(u, v)` 之后必须再 `add_edge(v, u)`；漏了会得到"一半的连通块"。
2. **入度/出度方向搞反**。`prerequisites[i] = {a, b}` 是 `b → a`（b 是先修）。建图时写成 `u = a, v = b` 就把整张图反向，Kahn 会给出"能修完"的错误答案（对偶图可能无环）。
3. **网格拍平公式配错**。`r * cols + c` 必须配 `idx / cols`、`idx % cols`；配成 `/ rows`、`% rows` 时只在方阵上正确。
4. **DFS 递归深度**。链状图 `V = 10^5` 时递归会爆栈，LeetCode 上表现为 `AddressSanitizer: stack-overflow` 或直接 RE，换显式栈。
5. **Dijkstra 里 `dist[u] + w` 溢出**。`dist[u] == INT_MAX` 时加法溢出成负数，`< dist[v]` 成立，于是"不可达"变成"距离 2×10⁹"。要么先判 `dist[u] != INT_MAX`，要么用 `long long`，要么只从堆里弹出过的点扩展（本章代码用的是最后一种：只有出过堆的 `u` 才有有限 `dist`）。
6. **忘了跳过期条目**。见上一节，性能问题。
7. **并查集 `find` 写成递归且不压缩**，或者忘了 `parent[i] = i` 初始化。
8. **以为拓扑序唯一**。`[[1,0],[2,0]]` 里 `[0,1,2]` 和 `[0,2,1]` 都对；题目要求"任意一个"时不要去找唯一解。
9. **BFS 出队时才标记访问**。同一个点会被多次入队，队列爆炸（严重时超时）；必须在**入队时**标记。

## 7. A*：给 Dijkstra 加方向感

### 只换一个排序键

Dijkstra 的堆键是 `g(u)`——从起点已经付掉的代价。它对“下一步往哪走”毫无偏好，所以是均匀地向四周摊开。A* 把键换成

```
f(u) = g(u) + h(u)
```

- `g(u)`：从起点到 `u` 已经确认的最短距离，就是 Dijkstra 的 `dist[u]`；
- `h(u)`：从 `u` 到终点的**估计**剩余代价，由调用方按问题给，叫启发函数（heuristic）。

`h ≡ 0` 时 `f ≡ g`，A* 逐字变成 Dijkstra。所以 A\* 不是“另一种最短路算法”，而是“给最短路算法换了个排序键”。相对第 5 节那段 Dijkstra，一共只改四处：

1. 堆元素从 `(dist, node)` 变成 `(f, g, node)`，按 `f` 排序；`f` 相等时让 `g` 大的先出（同一条等高线上优先深入，展开数更少）；
2. 压堆的键写 `g + h[v]`，不再是 `g`；
3. 过期条目的判据从 `d > dist[u]` 换成 `cur.g > dist[u]`；
4. 多一个 `done[]` 挡重复展开——Dijkstra 里“`dist` 只减不增”隐含了这件事，A* 里它得写出来。

### 可采纳与一致：两个前提管两件事

**可采纳（admissible）**：`h(u) ≤ 从 u 到终点的真实最短距离`，也就是**不许高估**。它管的是“解还对不对”。

**一致（consistent，也叫单调）**：`h(u) ≤ w(u,v) + h(v)`，且 `h(t) = 0`。就是三角不等式。它管的是“能不能弹出即钉死”：`f` 沿任意路径单调不减时，某点第一次被弹出时的 `g` 就是最优，之后永不用回看。

两者关系是单向的：**一致 ⇒ 可采纳**（沿最短路把三角不等式一路累加就得到），反过来不一定。工程上写 `h` 直接奔着“一致”去，因为绝大多数“看着合理”的几何距离天然一致。

高估会错成什么样？反例（示例文件里的 `astar_graph` 测试就是这个图）：`0→1` 权 1、`1→2` 权 1、`0→2` 权 5，求 0 到 2。

| `h` | 出堆顺序 | 答案 |
| --- | --- | --- |
| `{2, 1, 0}`，可采纳 | `0(f=2)` → `1(f=2)` → `2(f=2)` | 2 ✔ |
| `{2, 10, 0}`，1 号点高估 | `0(f=2)` → `2(f=5)` 就停 | 5 ✘ |
| `{0, 0, 0}`，即 Dijkstra | `0(f=0)` → `1(f=1)` → `2(f=2)` | 2 ✔ |

第三行值得盯一会儿：**`h ≡ 0` 也是可采纳的**，所以 Dijkstra 永远不会因为“启发函数写错”而错——它只是把该看的全看了。A* 用“可能写错一个数就变次优”换“少展开一批格子”，这就是它俩全部的交易。

> 更细的一层：只可采纳、不一致时，“树搜索”A* 仍然最优，但“图搜索”（带 closed 表、不重开已闭结点）会给出次优解。示例代码的 `astar_graph` 带 `done[]`，所以要求 `h` 一致；想放宽到只可采纳，就必须允许“重新打开”已闭合的点。

### 网格上的 h 怎么写

| 移动方式 | 每步代价 | 可采纳且一致的 `h` | 备注 |
| --- | --- | --- | --- |
| 4 邻接 | 1 | Manhattan：\|dr\| + \|dc\| | 无障碍时就是真实距离 |
| 8 邻接 | 1（斜行也是 1） | Chebyshev：max(\|dr\|, \|dc\|) | LC 1091 就是这种 |
| 8 邻接 | 直 1、斜 `√2` | octile `max + (√2 − 1) · min` | 游戏寻路的默认选择 |
| 任意 | 任意 | `0` | 退化成 Dijkstra |

三条经验：

- **用“无障碍时的精确距离”当 `h`**：天然一致，而且最紧（展开最少）。
- **欧氏距离在两种邻接上都能用，但比 Manhattan / octile 松**——`h` 越松，展开越多。同理，4 邻接上也可以用 Chebyshev（它不高估），只是白多展开一批。
- **别把 `h` 往大里调**：加权 A\*（`f = g + w·h`，`w > 1`）确实快得多，但只能保证“不超过最优的 `w` 倍”。而预先跑一遍 BFS 得到真距离表当 `h` 是合法的（那就是 exact `h`），代价换到了预处理阶段——地图导航里的 landmark / ALT 就是这么干的。

反过来，**8 邻接上写 Manhattan 是典型错误**：斜着走一步只花 1，Manhattan 却记 2，于是 `h` 高估。`3×3` 网格里 `(0,0) → (2,2)` 只需 2 步，Manhattan 却报 4——这就已经违反可采纳性了。

浮点要不要用？示例里直行记 1000、斜行记 1414（`√2` 放大取整），全程整数。理由很实际：`h` 要和真实距离反复比大小，`1.41421356 * 3` 与 `sqrt(18)` 不等会让“不高估”这条前提在最后一位上翻车。

### 代码：跟 Dijkstra 逐行对照

```c
typedef struct {
    int f;    /* g + h，堆的键 */
    int g;    /* 已经付出的代价，用来判过期条目 */
    int node;
} AStarItem;

while (astar_pop(&heap, &cur)) {
    int u = cur.node, g = cur.g;

    if (done[u] || g > dist[u]) continue;   /* 已钉死 / 过期条目 */
    done[u] = 1;
    if (u == t) return g;

    for (int e = head[u]; e != -1; e = edges[e].next) {
        int v = edges[e].to, ng = g + edges[e].w;

        if (ng < dist[v]) {
            dist[v] = ng;
            astar_push(&heap, ng + h[v], ng, v);   /* 键从 ng 变成 ng + h[v] */
        }
    }
}
```

完整实现（含 `astar_grid` 的两个网格版和两个 `h`）在示例文件第 5 节，和上一节的 Dijkstra 共用一个 `Edge` 邻接表结构。一个容易被忽略的工程细节：**A* 的堆容量不要照搬 Dijkstra 的 `1 + E` 预留**。Dijkstra 里“每条边最多成功松弛一次”的账在 A* 里不成立（允许重新打开时一个点能被压多次），示例代码的 `astar_push` 里做了 `realloc` 扩容。

### 复杂度：省的是展开数，不是空间

- **最坏时间仍是 `O((V + E) log V)`**：`h` 写得再烂，A* 也不会比 Dijkstra 慢一个量级，最坏就是把可达点全展开一遍（多一次加法，常数略大）。
- **好 `h` 下展开数常常少一到两个数量级**。示例代码在同一张 `61 × 61`、30% 障碍、8 邻接（直行 1000 / 斜行 1414）的图上跑：Dijkstra 展开 2618 个点（几乎整张图），octile 启发的 A* 只展开 61 个，而两者答案必须完全相同（否则就是 `h` 写错了）。
- **空间 `O(V + E)`**，和 Dijkstra 一模一样（多一个 `done[]`，每点 1 字节）。A* 不省空间，只省时间——这一点经常被说反。
- 面试里的正确说法是：**A\* 的复杂度取决于 `h` 的质量**；`h ≡ 0` 时它就是 Dijkstra，`h` 恰好等于真距离时（完全信息）它沿最短路直推，`O(d)`。

### 变体与工程形态

- **weighted A\***：`f = g + w·h`（`w > 1`），答案不超过最优的 `w` 倍，展开数大降。导航里的“实时”就是靠这个换出来的。
- **IDA\***：把堆换成“`f` 阈值 + 迭代加深的 DFS”，空间降到 `O(d)`，代价是重复展开。内存吃紧的棋盘类搜索（15-puzzle 这类）用它。
- **双向 A\***：两端各跑一个 A*，相遇即停；启发函数必须“各朝对面看”，否则两头都退化成 Dijkstra。
- **Jump Point Search**：均匀代价网格上成段直线可以直接跳过（“跳点”），等价于 A* 但少展开一个量级；前提是网格上没有权重变化。
- **landmark / ALT**：预处理出若干地标到每个点的距离，用三角不等式造 `h`——图上百万结点的导航靠它。

## LeetCode 实战

六道题对应本章六条主线：LC 200 是网格上的 DFS/BFS 连通块，LC 207 是 Kahn 拓扑判环，LC 743 是 Dijkstra + 小顶堆，LC 1091 与 LC 752 是 A\*（一个在显式网格上、一个在隐式状态图上），LC 684 是并查集判环。六道题都用同一套“图怎么存”的账，区别只在跑哪个算法。

### LC 200 · 岛屿数量（中等）

**题意**：`m × n` 的 `'1'`（陆地）/ `'0'`（水）网格，四个方向相连的陆地算一个岛屿，求岛屿数量。`1 ≤ m, n ≤ 300`。

**思路**：扫每个格子，遇到 `'1'` 就 `count++`，然后从这个格子出发把整块陆地**淹掉**（改成 `'0'`）。淹的过程就是一次 DFS/BFS。淹掉之后不会被同一个岛屿重复计数，也不需要 `visited` 数组。

**复杂度**：时间 `O(mn)`（每个格子最多被访问一次，四邻居是常数），空间 `O(mn)`（连通块最坏占满整张图）。

```c
/* 递归版：最贴题目，但网格 300×300 的蛇形岛屿深度能到 9*10^4，注意栈 */
static void sink(char **grid, int rows, int cols, int r, int c)
{
    if (r < 0 || r >= rows || c < 0 || c >= cols) return;
    if (grid[r][c] != '1') return;

    grid[r][c] = '0';                 /* 先淹自己，再扩散 */
    sink(grid, rows, cols, r - 1, c);
    sink(grid, rows, cols, r + 1, c);
    sink(grid, rows, cols, r, c - 1);
    sink(grid, rows, cols, r, c + 1);
}

int numIslands(char **grid, int gridSize, int *gridColSize)
{
    if (grid == NULL || gridSize <= 0 || gridColSize == NULL) return 0;

    int cols = gridColSize[0];
    int count = 0;

    for (int r = 0; r < gridSize; r++) {
        for (int c = 0; c < cols; c++) {
            if (grid[r][c] == '1') {
                count++;
                sink(grid, gridSize, cols, r, c);
            }
        }
    }
    return count;
}
```

本章示例文件里换成了**显式栈**版本（`stack[top++] = r * cols + c` + `dr/dc` 数组），因为那里带 `-fsanitize=address` 跑，递归会先炸；另外它还用并查集版计数做了交叉验证，50 张随机 6×6 网格两边必须一致。

**易错点**：

- **先淹再递归**，不是递归之后再淹。顺序反了会让同一个格子被两个方向重复展开，复杂度指数级。
- `grid[r][c] != '1'` 一个条件同时挡住了"水"和"已访问"，这是原地标记的精髓；如果改成 `visited` 数组，别忘了在**入队/入栈时**就置位。
- 边界判断必须在读 `grid[r][c]` **之前**，否则 `-1` 下标越界（`grid` 是 `char **`，越界往往不崩，只是读到脏数据）。
- `gridColSize` 每行可能不同（LeetCode 实际是同一个值），严格起来应该用 `gridColSize[r]`；本题用 `[0]` 是安全的。

### LC 207 · 课程表（中等）

**题意**：`numCourses` 门课，`prerequisites[i] = {a, b}` 表示"修 a 之前必须先修 b"。判断能否修完所有课。

**思路**：等价于"判断有向图有没有环"。Kahn：统计入度，入度 0 的进队，出队时把邻居入度减一，最后看**出队数是否等于课程数**。示例代码用 CSR 建图（`build_csr`），并用三色 DFS 做交叉验证。

**复杂度**：时间 `O(V + E)`，空间 `O(V + E)`。`V ≤ 2000`、`E ≤ 5000`。

```c
bool canFinish(int numCourses, int **prerequisites, int prerequisitesSize,
               int *prerequisitesColSize)
{
    (void)prerequisitesColSize;          /* 本题不需要，留着是因为签名由题目定 */

    if (numCourses <= 1) return true;
    if (prerequisites == NULL || prerequisitesSize == 0) return true;

    int *indeg = calloc((size_t)numCourses, sizeof *indeg);
    int **out = malloc((size_t)numCourses * sizeof *out);   /* 简单起见用动态数组 */
    int *outn = calloc((size_t)numCourses, sizeof *outn);
    if (!indeg || !out || !outn) { free(indeg); free(out); free(outn); return false; }

    for (int i = 0; i < numCourses; i++) {
        out[i] = malloc((size_t)prerequisitesSize * sizeof **out);
        if (out[i] == NULL) { /* 省略清理 */ return false; }
    }

    for (int i = 0; i < prerequisitesSize; i++) {
        int a = prerequisites[i][0];       /* 后修 */
        int b = prerequisites[i][1];       /* 先修 */
        out[b][outn[b]++] = a;             /* 边 b -> a */
        indeg[a]++;
    }

    int *queue = malloc((size_t)numCourses * sizeof *queue);
    if (queue == NULL) { /* 省略清理 */ return false; }

    int head = 0, tail = 0;
    for (int i = 0; i < numCourses; i++) {
        if (indeg[i] == 0) queue[tail++] = i;
    }

    int studied = 0;
    while (head < tail) {
        int u = queue[head++];
        studied++;
        for (int k = 0; k < outn[u]; k++) {
            if (--indeg[out[u][k]] == 0) queue[tail++] = out[u][k];
        }
    }

    for (int i = 0; i < numCourses; i++) free(out[i]);
    free(out);
    free(outn);
    free(indeg);
    free(queue);
    return studied == numCourses;
}
```

上面这版为了贴近 LeetCode 的签名用了"每个点一个 `malloc`"的朴素邻接表；本章示例文件改成了 CSR（`start[]` + `to[]`），少 `V` 次分配和一堆指针，实际更快——生产代码该写 CSR。

**易错点**：

- **方向反了**：`{a, b}` 里 `b` 是先修，边是 `b → a`，入度加在 `a` 上。写反了在"有环"用例上可能仍然返回 `false`（因为反向图的环还是环），但在"无环但有共享前置"的用例上会错。
- **判定写成"队列空即无环"**。队列空只说明没有新的入度 0 点，`studied < numCourses` 时剩下的点正在环里互相卡着。
- `numCourses == 1` 且 `prerequisitesSize == 0` 必须返回 `true`；`numCourses == 0` 一般不会出现，但返回 `true` 更稳。
- 自环 `{0, 0}`：`indeg[0]` 变成 1，没有任何点入度 0，`studied = 0 < 1`，正确判环。
- 数组在 LeetCode 上没必要 `free`（进程很快结束），但本地多次调用必须清干净，否则 ASAN 会报泄漏。

### LC 743 · 网络延迟时间（中等）

**题意**：`n` 个结点，`times[i] = {u, v, w}` 表示 `u → v` 耗时 `w`。从 `k` 发信号，求让所有结点都收到的**最少时间**；有结点收不到返回 `-1`。`1 ≤ k ≤ n ≤ 100`，`1 ≤ times.length ≤ 6000`，`1 ≤ w ≤ 100`。

**思路**：单源最短路，边权全正，Dijkstra。答案是 `max(dist[1..n])`，任一 `dist` 是 `∞` 就返回 `-1`。堆里存 `(dist, node)`，懒删除。

**复杂度**：时间 `O((V + E) log V)`，空间 `O(V + E)`。

```c
/*
 * 头插链表的邻接表：每条边一个 Edge，head[u] 指向 u 的第一条出边，
 * 新边插在链表头，所以遍历顺序与输入顺序相反 —— 对最短路没有影响。
 * 空间 O(V + E)，比 CSR 多了每条边一个 next 指针（4 字节）。
 */
typedef struct {
    int to;
    int w;
    int next;
} Edge;

typedef struct {
    int dist;
    int node;
} HeapItem;

/*
 * 小顶堆：只存 (距离, 结点)，按距离排。
 * Dijkstra 需要的是"未确定点里距离最小的那个"，正是小顶堆的堆顶。
 * 手写而不是用库，因为 C 标准库没有优先队列。
 */
typedef struct {
    HeapItem *a;
    int n;
    int cap;
} MinHeap;

static void heap_swap(HeapItem *x, HeapItem *y)
{
    HeapItem t = *x;
    *x = *y;
    *y = t;
}

static bool heap_push(MinHeap *h, int dist, int node)
{
    if (h->n == h->cap) {
        return false; /* 容量按 1 + E 预留，理论上不会满 */
    }

    int i = h->n++;

    h->a[i].dist = dist;
    h->a[i].node = node;

    while (i > 0) {
        int p = (i - 1) / 2;

        if (h->a[p].dist <= h->a[i].dist) {
            break;
        }
        heap_swap(&h->a[p], &h->a[i]);
        i = p;
    }
    return true;
}

static bool heap_pop(MinHeap *h, HeapItem *out)
{
    if (h->n == 0) {
        return false;
    }
    *out = h->a[0];
    h->a[0] = h->a[--h->n];

    int i = 0;

    for (;;) {
        int l = 2 * i + 1;
        int r = l + 1;
        int best = i;

        if (l < h->n && h->a[l].dist < h->a[best].dist) {
            best = l;
        }
        if (r < h->n && h->a[r].dist < h->a[best].dist) {
            best = r;
        }
        if (best == i) {
            break;
        }
        heap_swap(&h->a[i], &h->a[best]);
        i = best;
    }
    return true;
}

/*
 * Dijkstra 本体。返回值：从 k 出发能到达所有 n 个点的最小时间；有不可达点返回 -1。
 *
 * 关键在 dist[u] 的"钉死"语义：从堆里弹出 (d, u) 且 d == dist[u] 时，
 * 没有任何其它路径能让 u 更近，于是 u 的答案确定，之后不用再管它。
 * 负权边会打破这个结论，所以 Dijkstra 只允许 w >= 0。
 */
int network_delay_time(int **times, int times_size, int *times_col_size, int n, int k)
{
    (void)times_col_size; /* LeetCode 保证每行长度是 3 */

    if (n <= 0 || k < 1 || k > n) {
        return -1;
    }
    if (times == NULL || times_size <= 0) {
        return n == 1 ? 0 : -1; /* 无边的单点图：自己到自己耗时 0 */
    }

    int *head = malloc(((size_t)n + 1) * sizeof *head);
    Edge *edges = malloc((size_t)times_size * sizeof *edges);
    int *dist = malloc(((size_t)n + 1) * sizeof *dist);
    HeapItem *buf = malloc(((size_t)times_size + 2) * sizeof *buf);

    if (head == NULL || edges == NULL || dist == NULL || buf == NULL) {
        free(head);
        free(edges);
        free(dist);
        free(buf);
        return -1;
    }

    for (int i = 1; i <= n; i++) {
        head[i] = -1;
        dist[i] = INT_MAX;
    }
    for (int i = 0; i < times_size; i++) {
        int u = times[i][0];
        int v = times[i][1];

        edges[i].to = v;
        edges[i].w = times[i][2];
        edges[i].next = head[u];
        head[u] = i;
    }

    MinHeap h = {.a = buf, .n = 0, .cap = times_size + 2};

    dist[k] = 0;
    heap_push(&h, 0, k);

    HeapItem cur;

    while (heap_pop(&h, &cur)) {
        int u = cur.node;
        int d = cur.dist;

        if (d > dist[u]) {
            continue; /* 过期条目：u 已经被更短的路径钉死了 */
        }
        for (int e = head[u]; e != -1; e = edges[e].next) {
            int v = edges[e].to;
            int w = edges[e].w;

            if (d + w < dist[v]) {
                dist[v] = d + w;
                heap_push(&h, d + w, v);
            }
        }
    }

    int answer = 0;

    for (int i = 1; i <= n; i++) {
        if (dist[i] == INT_MAX) {
            answer = -1;
            break;
        }
        if (dist[i] > answer) {
            answer = dist[i];
        }
    }

    free(head);
    free(edges);
    free(dist);
    free(buf);
    return answer;
}
```

上面就是示例文件里的完整实现（名字按本文件的 `snake_case` 风格写，LeetCode 上改成 `networkDelayTime` 即可）：`Edge` + `head[]` 是头插链表邻接表，`MinHeap` 是第 07 章手写堆的直接复用（堆里只存 `(距离, 结点)`），`network_delay_time` 是 Dijkstra 本体。

**易错点**：

- **`n == 1` 且没有边**：答案 `0`（自己收到自己的信号耗时 0），不是 `-1`。这是最常见的边界失败。
- **有结点不可达**：`dist` 里留着 `INT_MAX`，必须返回 `-1`，别直接取 `max`（会得到 `INT_MAX`）。
- **平行边**：`u → v` 可能有多条不同权重的边。邻接表天然支持，遍历时都会被松弛，取最小的；邻接矩阵会覆盖（写矩阵时要取 `min`）。
- **答案是"最晚收到的时间"**，不是路径和、不是最短的那条——`max(dist)` 而不是 `dist[k]`。
- 用 `bellman_ford` 交叉验证时注意它也是 `O(VE)`，`n = 100` 时没问题，但别在真实题目里拿它当主解（`w ≤ 100`、`n ≤ 100` 刚好也能过，属于"能过但不对"）。

### LC 1091 · 二进制矩阵中的最短路径（中等）

**题意**：`n × n` 的 `0/1` 矩阵，`0` 可走、`1` 是障碍，允许 **8 个方向**移动（斜行也算一步），求 `(0,0)` 到 `(n-1,n-1)` 经过的**格子数**；走不到返回 `-1`。`1 ≤ n ≤ 100`。

**思路**：每步代价都是 1，所以这本质上是无权图最短路（BFS 能过），但它的 8 邻接结构与“已知终点”正好适合 A\* 演示：把矩阵拍平成 `blocked[]`，启发函数取 Chebyshev（每步代价 1 时的 octile）。示例文件里 A\* 与 BFS 两个版本都写了，`100` 张随机 `7×7` 网格上必须给出同一个答案（包括 `-1` 的情况）。

**复杂度**：时间最坏 `O(n² log n²)`（与 Dijkstra 同阶，好 `h` 下展开数远小于 `n²`），空间 `O(n²)`。

```c
int shortestPathBinaryMatrix(int **grid, int gridSize, int *gridColSize)
{
    if (grid == NULL || gridSize <= 0 || gridColSize == NULL) return -1;

    int rows = gridSize, cols = gridColSize[0];
    int n = rows * cols;

    /* 先把 int** 拍平成 blocked[]：A* 核心只认一维下标 r * cols + c */
    unsigned char *blocked = malloc((size_t)n);
    if (blocked == NULL) return -1;

    for (int r = 0; r < rows; r++) {
        for (int c = 0; c < cols; c++) {
            blocked[r * cols + c] = grid[r][c] != 0;
        }
    }

    /* 每步代价都是 1：h 取 Chebyshev，正是 octile 在 straight == diag == 1 时的样子 */
    int steps = astar_grid(blocked, rows, cols, 1, 1, h_octile, NULL);

    free(blocked);
    return steps < 0 ? -1 : steps + 1;   /* 题目数的是格子数，不是步数 */
}
```

`astar_grid` 本体在示例文件第 5 节，签名是 `astar_grid(blocked, rows, cols, straight, diag, h, &expanded)`：`diag > 0` 就用 8 邻接（斜行代价 `diag`），`diag == 0` 就用 4 邻接；`expanded` 回传展开数，专门用来和 Dijkstra 对比。

**易错点**：

- **答案是“格子数”不是“步数”**：`(0,0) → (n-1,n-1)` 一步斜走就到，答案是 `2`；`1×1` 且 `grid[0][0] == 0` 时答案是 `1`，不是 `0`。
- **斜行不要求两个直角邻居都空**。LC 1091 允许“穿墙角”斜走，所以 `[[0,1],[1,0]]` 一步就到。加了拐角限制就变成另一道题，而且会少解。
- **8 邻接别用 Manhattan 当 `h`**：斜行只花 1，Manhattan 记 2，直接高估，最优性就没了。
- **起点或终点是 `1`** 要直接 `-1`；示例代码在 `astar_grid` 入口统一判了。
- 不要为了“像图”去写 `int **dist` 二维数组：拍平后的 `dist[n * n]` 更快，也不用逐行 `malloc`。

### LC 752 · 打开转盘锁（中等）

**题意**：4 个拨轮，每个 0–9 循环（`9 + 1 = 0`、`0 - 1 = 9`），一次只能拨一位。初始 `0000`，给定 `deadends`（不能踩）与 `target`，求最少步数；走不到返回 `-1`。

**思路**：状态是 `0000..9999` 共 `10^4` 个，图是**隐式**的——邻居现算，不需要建邻接表。BFS 能过；这里用 A\*，启发函数取**每一位的环形差之和**：一次移动只改一位、且只改 1，所以它满足三角不等式（一致）；最大真距离是 20 步（`4 × 5`），所以它也远不高估。

**复杂度**：时间 `O(10^4 · log 10^4)`（每状态只展开一次，每次进出堆 `O(log)`；每状态 8 条边是常数），空间 `O(10^4)`。

```c
int openLock(char **deadends, int deadendsSize, const char *target)
{
    enum { STATES = 10000 };
    static const int POW[4] = {1, 10, 100, 1000};

    int goal = 0;
    for (int i = 0; i < 4; i++) goal = goal * 10 + (target[i] - '0');

    unsigned char *dead = calloc(STATES, 1);
    int *dist = malloc(STATES * sizeof *dist);
    unsigned char *done = calloc(STATES, 1);
    if (!dead || !dist || !done) { /* 省略清理 */ return -1; }

    for (int i = 0; i < deadendsSize; i++) {
        int v = 0;
        for (int k = 0; k < 4; k++) v = v * 10 + (deadends[i][k] - '0');
        dead[v] = 1;
    }
    for (int i = 0; i < STATES; i++) dist[i] = INT_MAX;

    int answer = -1;

    if (dead[0] == 0) {                      /* 起点本身就是 deadend 时无解，别漏 */
        AStarHeap heap = {.a = NULL, .n = 0, .cap = 0};

        dist[0] = 0;
        astar_push(&heap, lock_h(0, goal), 0, 0);

        AStarItem cur;
        while (astar_pop(&heap, &cur)) {
            int u = cur.node, g = cur.g;

            if (done[u] || g > dist[u]) continue;
            done[u] = 1;
            if (u == goal) { answer = g; break; }

            for (int i = 0; i < 4; i++) {
                int base = (u / POW[i]) % 10;

                for (int step = -1; step <= 1; step += 2) {
                    int digit = (base + step + 10) % 10;      /* 环回：9 + 1 = 0 */
                    int v = u + (digit - base) * POW[i];

                    if (dead[v] || done[v]) continue;
                    if (g + 1 < dist[v]) {
                        dist[v] = g + 1;
                        astar_push(&heap, g + 1 + lock_h(v, goal), g + 1, v);
                    }
                }
            }
        }
        free(heap.a);
    }

    free(dead); free(dist); free(done);
    return answer;
}
```

`lock_h` 就是“环形差之和”：

```c
/* 0..9 上的环形距离：9 与 0 的距离是 1，不是 9 */
static int ring(int a, int b)
{
    int d = a > b ? a - b : b - a;
    return d > 10 - d ? 10 - d : d;
}

static int lock_h(int state, int goal)
{
    static const int POW[4] = {1, 10, 100, 1000};
    int sum = 0;

    for (int i = 0; i < 4; i++) {
        sum += ring((state / POW[i]) % 10, (goal / POW[i]) % 10);
    }
    return sum;
}
```

**易错点**：

- **环回写错**：`9 + 1 = 0`、`0 - 1 = 9`。写成 `(base + step) % 10` 在 `-1` 上是错的（C 的 `%` 对负数返回负值），要么先 `+10` 再取模，要么单独判边界。
- **起点就是 deadend**（`deadends` 里有 `0000`）返回 `-1`；`target == "0000"` 且起点不 dead 时返回 `0`。两个分支都要有。
- **启发函数可以用“不同位数”，但“环形差之和”更紧**——同样的代码，后者展开少一截。两者都一致。
- **BFS 版别忘了入队时标记**（本章易错点 9）：本题每个状态有 8 个前驱，出队才标记会把队列涨到几千。
- 状态编码用 `int`（`0000..9999`）而不是字符串：`v = u + (digit - base) * POW[i]` 一步到位；字符串版要拼接 4 个字符再哈希，慢且易错。

### LC 684 · 冗余连接（中等）

**题意**：`n` 个结点（编号 1..n）、`n` 条边的无向图，本来应该是一棵树（`n-1` 条边），多加了恰好一条边形成一个环。找出这条可以删掉的边；有多条答案时返回**输入中靠后的**那条。`3 ≤ n ≤ 1000`。

**思路**：并查集。按输入顺序逐条加边，加之前查两个端点：**已经在同一集合 → 这条边就是环上多余的那条**，返回它。题目保证有解，所以一定能在过程中返回。

**复杂度**：时间 `O(n α(n))` ≈ `O(n)`，空间 `O(n)`。

```c
int *findRedundantConnection(int **edges, int edgesSize, int *edgesColSize, int *returnSize)
{
    (void)edgesColSize;

    *returnSize = 0;
    if (edges == NULL || edgesSize <= 0) return NULL;

    int n = edgesSize;                       /* n 个点、n 条边 */

    int *parent = malloc(((size_t)n + 1) * sizeof *parent);
    int *size = malloc(((size_t)n + 1) * sizeof *size);
    if (parent == NULL || size == NULL) { free(parent); free(size); return NULL; }

    for (int i = 0; i <= n; i++) { parent[i] = i; size[i] = 1; }

    int *answer = NULL;

    for (int i = 0; i < edgesSize; i++) {
        int u = edges[i][0], v = edges[i][1];

        /* find（带路径压缩，省略：见示例文件 dsu_find） */
        int ru = u, rv = v;
        while (parent[ru] != ru) ru = parent[ru];
        while (parent[rv] != rv) rv = parent[rv];
        for (int x = u; parent[x] != ru; ) { int nx = parent[x]; parent[x] = ru; x = nx; }
        for (int x = v; parent[x] != rv; ) { int nx = parent[x]; parent[x] = rv; x = nx; }

        if (ru == rv) {                      /* 已经连通 → 这条边制造了环 */
            answer = malloc(2 * sizeof *answer);
            if (answer != NULL) {
                answer[0] = u;
                answer[1] = v;
                *returnSize = 2;
            }
            break;
        }
        if (size[ru] < size[rv]) { int t = ru; ru = rv; rv = t; }
        parent[rv] = ru;                     /* 小树挂大树 */
        size[ru] += size[rv];
    }

    free(parent);
    free(size);
    return answer;
}
```

示例文件里把它包成了 `DSU` 结构（`dsu_init` / `dsu_find` / `dsu_union`），并且额外扫了一遍最大结点编号，好让"输入不合规（边数 ≠ 点数）"的调用也不越界。

**易错点**：

- **`parent` 忘了初始化成自身**：`parent[i] = i` 不做的话，`find` 会在野指针值上乱跳（`parent` 是 `malloc` 出来的未初始化内存）。
- **结点编号从 1 开始**：数组要开 `n + 1`，`parent[0]` 浪费。
- **返回的是"第一条成环的边"，不是"最后一条"**。题目说"多条答案返回靠后的"，恰好等价于"按顺序加边时第一条成环的边"——因为靠后的边要么本身成环，要么已经被前面的边覆盖了。不要真的倒着扫。
- **无向图**：这条边要同时加两个方向（并查集天然对称，所以这里不用管方向）。
- 自环 `{u, u}`：`find(u) == find(u)` 恒成立，返回 `{u, u}`，符合预期（示例文件里有这个用例）。

## 复杂度账本

`V` 是结点数，`E` 是边数，`m` 是操作次数，`α` 是反阿克曼函数。

| 算法 / 结构 / 题目 | 时间 | 空间 | 备注 |
| --- | --- | --- | --- |
| 邻接矩阵 | 建图 `O(V²)` | `O(V²)` | 判边 `O(1)`，遍历邻居 `O(V)` |
| 邻接表（链表） | 建图 `O(V + E)` | `O(V + E)` | 每条边多一个 `next` 指针 |
| 邻接表（CSR） | 建图 `O(V + E)` | `O(V + E)` | 无额外指针，遍历连续 |
| BFS | `O(V + E)` | `O(V)` | 队列 + `dist` |
| DFS（递归） | `O(V + E)` | `O(V)` 栈 | 深度可达 `V` |
| DFS（显式栈） | `O(V + E)` | `O(V)` | 不受栈大小限制 |
| 连通块计数 | `O(V + E)` | `O(V)` | 外层循环 + 一次遍历 |
| Kahn 拓扑排序 | `O(V + E)` | `O(V)` | 入度数组 + 队列 |
| Kahn（字典序最小） | `O((V + E) log V)` | `O(V)` | 队列换小顶堆 |
| DFS 拓扑排序 | `O(V + E)` | `O(V)` | 后序反转 |
| Dijkstra（朴素） | `O(V²)` | `O(V)` | 稠密图更快 |
| Dijkstra（二叉堆） | `O((V + E) log V)` | `O(V + E)` | 堆里最多 `E + 1` 条 |
| Dijkstra（斐波那契堆） | `O(E + V log V)` | `O(V + E)` | 理论最优，常数大 |
| A*（`h` 一致） | 最坏 `O((V + E) log V)`；好 `h` 下展开数少一到两个量级 | `O(V + E)` | `h ≡ 0` 即 Dijkstra |
| A*（`h` 高估） | 同上 | `O(V + E)` | 不再保证最优，只保证 `≤ w` 倍（weighted） |
| A*（完全信息 `h`） | `O(d)`，`d` 为路径长度 | `O(V + E)` | `h` = 真距离，沿最短路直推 |
| LC 1091 二进制矩阵最短路 | 最坏 `O(n² log n²)` | `O(n²)` | 8 邻接、每步代价 1，BFS 也能过 |
| LC 752 打开转盘锁 | `O(10^4 · 8 · log 10^4)` | `O(10^4)` | 状态空间只有 10^4，BFS 也能过 |
| Bellman-Ford | `O(VE)` | `O(V)` | 允许负权，可判负环 |
| SPFA | 平均 `O(kE)`，最坏 `O(VE)` | `O(V)` | 被特意构造的图能打爆 |
| Floyd | `O(V³)` | `O(V²)` | 全源，可判负环（对角） |
| 并查集（朴素） | `O(n)` 单次 | `O(n)` | 链式退化 |
| 并查集（仅 union by size） | `O(log n)` 最坏 | `O(n)` | 树高有界 |
| 并查集（仅 path compression） | 摊还 `O(log n)` | `O(n)` | 单次最坏 `O(n)` |
| 并查集（两者都做） | 摊还 `O(α(n))` | `O(n)` | `α ≤ 4` |
| LC 200 岛屿数量 | `O(mn)` | `O(mn)` 最坏 | 每格访问一次 |
| LC 207 课程表 | `O(V + E)` | `O(V + E)` | Kahn / 三色 DFS 同阶 |
| LC 743 网络延迟时间 | `O((V + E) log V)` | `O(V + E)` | 堆 + 邻接表 |
| LC 684 冗余连接 | `O(n α(n))` | `O(n)` | 并查集逐条加边 |

## 自测

1. `V = 5000`、`E = 10^4` 的稀疏图，用邻接矩阵还是邻接表？如果这题还要跑 Floyd 呢？
   <details><summary>答案</summary>

   用邻接表：矩阵要 `5000² = 2.5×10^7` 个 `int` = 100 MB，而表只要 `V + E` 规模（几十 KB），遍历邻居还是 `O(deg)` 而不是 `O(V)`。但如果题目要求**全源最短路**并指定 Floyd，那就是 `O(V³) = 1.25×10^11` 次操作，`V = 5000` 根本跑不动——不是"矩阵还是表"的问题，是算法选错了，应该对每个点跑 Dijkstra（`O(V(V+E) log V)`）或换更小的 `V`。选型的第一问永远是"算法的复杂度能不能过"，存法服从算法。

   </details>

2. BFS 求出的 `dist` 为什么是"边数最少"？如果边上带权（比如 1 和 100 混着），BFS 会错在哪？
   <details><summary>答案</summary>

   BFS 的队列保证队列里所有点的 `dist` 单调不减，且距离 `k` 的点全部排在距离 `k+1` 的点之前。于是某点第一次被看到时，看到它的那个 `u` 一定是"能用最少边数到达的邻居之一"，`dist[u] + 1` 就是全局最小值。带权时这个论证崩了：一条 100 权重的单边路径比两条 1 权重路径更"短"（边数少），BFS 会选前者。带权必须用 Dijkstra（非负）或 Bellman-Ford。**BFS 等价于"所有边权都相等"的 Dijkstra**，这句话值得记住。

   </details>

3. 网格 3 行 4 列，`(r, c) = (2, 3)` 拍平成什么？`idx = 7` 还原成哪个格子？如果误写成 `c * rows + r`，`(1, 2)` 和 `(2, 1)` 会怎样？
   <details><summary>答案</summary>

   `cols = 4`，`idx = 2 * 4 + 3 = 11`（0-based 的最后一个格子）。`idx = 7` → `r = 7 / 4 = 1`、`c = 7 % 4 = 3`，即 `(1, 3)`。误写成 `c * rows + r`（`rows = 3`）时：`(1, 2) → 2 * 3 + 1 = 7`，`(2, 1) → 1 * 3 + 2 = 5`，恰好不冲突；但如果把还原公式也一起写错成 `/ cols`、`% cols`，`idx = 7` 会还原成 `(1, 3)`，而它本来属于 `(1, 2)`——两个格子共享一个下标，`visited` 直接把另一块陆地标掉，答案偏小且**不崩溃**。

   </details>

4. `numCourses = 3`，`prerequisites = [[1,0],[2,1]]`，Kahn 的队列与 `indeg` 每一步是什么？如果再加一条 `[0,2]` 呢？
   <details><summary>答案</summary>

   边是 `0→1`、`1→2`，`indeg = [0, 1, 1]`。初始队列 `[0]`；出 0，`indeg[1]` 减到 0，队列 `[1]`；出 1，`indeg[2]` 减到 0，队列 `[2]`；出 2。`studied = 3 == 3`，无环。加上 `[0,2]` 后边变成 `0→1`、`1→2`、`2→0`，`indeg = [1, 1, 1]`，初始队列空，`studied = 0`，返回 `false`。注意这时**一次循环都没进**——环上每个点的入度都由环内其它点提供，没有任何"入口"。

   </details>

5. 手工跑 Dijkstra：`A→B = 1`、`A→C = 5`、`B→C = -3`，起点 A。每一步堆里有什么？正确答案是多少，Dijkstra 给出多少？
   <details><summary>答案</summary>

   初始堆 `[(0,A)]`。弹 A（0），松弛得 `B = 1`、`C = 5`，堆 `[(1,B), (5,C)]`。弹 B（1），松弛 `C = min(5, 1 − 3) = −2`，堆 `[(5,C), (-2,C)]`。弹 `(-2, C)`，`-2 < 5 = dist[C]` 成立，所以真实实现里这一步**会**把 C 修成 −2——但前提是 C 还没被弹出。如果顺序换成 `A→C = 0`、`A→B = 1`、`B→C = −5`：弹 A（0），`B = 1`、`C = 0`，堆 `[(0,C), (1,B)]`；弹 C（0）**钉死**；弹 B（1），松弛得 `C = −4 < 0`，但 C 已经出堆，不会再被处理。答案错成 `C = 0`，正确是 `−4`。**"弹出即钉死"就是负权失效的那一刻。**

   </details>

6. 依次 `union(1,2)`、`union(3,4)`、`union(2,3)`，写出 `parent` 和 `size` 的每一步（union by size，带路径压缩），最后 `find(4)` 走几步？
   <details><summary>答案</summary>

   初始 `parent = [1,2,3,4]`、`size = [1,1,1,1]`。`union(1,2)`：大小相等，`1` 当根，`parent[2] = 1`、`size[1] = 2`。`union(3,4)`：`parent[4] = 3`、`size[3] = 2`。`union(2,3)`：`find(2) = 1`（路径上只有 2 本身）、`find(3) = 3`，`size[1] = 2`、`size[3] = 2` 相等，取 `1` 为根：`parent[3] = 1`、`size[1] = 4`。最后 `find(4)`：`4 → 3 → 1`，两跳；第二趟压缩把 `4` 和 `3` 都挂到 `1`，之后再查 `find(4)` 是 `1` 跳。这就是"摊还"：**第一次贵，后面白送**。

   </details>

7. Dijkstra 的堆里为什么会有"过期条目"？如果不做 `d > dist[u]` 的跳过，结果会错吗？性能差多少？
   <details><summary>答案</summary>

   因为堆不支持 `decrease-key`（二叉堆里找"某个结点在数组里的位置"需要额外的 `pos` 数组）。我们选择"压新条目、留旧条目"，于是同一个结点可能在堆里出现多次，旧的 `(d_old, u)` 满足 `d_old > dist[u]`。不跳过**结果不会错**（后续松弛仍然用 `dist[u]` 的正确值，`d_old + w` 只会更大，`< dist[v]` 拦住它），但会把每条过期条目都展开一次邻居链，浪费 `O(deg(u))`；堆里最多 `E` 条过期条目，最坏多花 `O(E)` 的时间（常数上的浪费，不是数量级）。另外 `d` 若真的是 `INT_MAX`，`d + w` 会溢出——跳过这一条同时也挡住了溢出。

   </details>

8. 4 邻接网格上把 `h` 从 Manhattan 换成 Chebyshev，会发生什么？答案会错吗？展开数怎么变？
   <details><summary>答案</summary>

   Chebyshev `max(dr, dc)` 永远不大于 Manhattan `dr + dc`，所以它仍然可采纳（不高估），**答案不会错**。代价是更松：`h` 变小 ⇒ 堆里大量结点的 `f` 挤在同一条等高线上 ⇒ 目标被弹出前要展开更多点，表现向 Dijkstra 靠。反过来在 8 邻接上用 Manhattan 就是高估（斜行实际只花 1，Manhattan 记 2），那才会出错。一句话：**`h` 只能“偏小”，不能“偏大”；偏小只会变慢。**

   </details>

9. `6×6` 无障碍网格、8 邻接、直行代价 1、斜行 `√2`，从 `(0,0)` 到 `(5,5)`：Manhattan / octile / Chebyshev 三个 `h` 各是多少？哪个不能当 `h`？
   <details><summary>答案</summary>

   `dr = dc = 5`，真实最优是 5 步斜走 = `5√2 ≈ 7.07`。Manhattan = `10`，**大于真距离，高估，不能用**；octile = `5√2 ≈ 7.07`，恰等于真距离，可采纳且最紧；Chebyshev = `5`，小于真距离，可采纳但更松（它相当于“假设斜行不要钱”）。工程上选 `h` 的优先级就是：**先要“不高估”，再要“尽量大”。**

   </details>

## 延伸

- **并查集的变体**：带权并查集维护"到根的相对距离"，能回答"两点之间的关系"（除法求值、等式方程可满足性）；可持久化并查集用可持久化数组支持历史版本查询；可撤销并查集（按秩合并 + 不压缩）用于线段树分治。压缩和可撤销是互斥的——路径压缩会改历史，撤销不回来。
- **最小生成树**：Kruskal 就是"按权重排序 + 并查集判环"，`O(E log E)`，本质是本章 684 的推广（把"多余的边"换成"接不通就选它"）。Prim 是"从一个点开始，每次用堆取最小的出边"，`O(E log V)`。稠密图 Prim 用朴素 `O(V²)` 版，稀疏图 Kruskal 更简单。
- **最短路家族**：Dijkstra（非负）、Bellman-Ford（负权、判负环）、SPFA（BF 的队列版）、Floyd（全源、可判负环）、Johnson（重赋权 + 对每个点 Dijkstra，稀疏图全源 `O(V E log V)`）。面试里"有负权怎么办"的标准答案是 BF/SPFA，"`V` 小怎么办"是 Floyd，"要判负环"是 BF 第 `V` 轮还能松弛。
- **0-1 BFS 与 Dial 算法**：边权只有 0/1 时，把队列换成双端队列（0 权边压队头、1 权边压队尾）就得到 `O(V + E)`；边权是小整数时用桶（Dial）把堆换掉，`O(E + V·C)`。这是"堆不是唯一选择"的例子。
- **强连通分量**：Tarjan 用一次 DFS 的 `dfn/low` 求 SCC，Kosaraju 用"两次 DFS + 反图"。SCC 缩点之后图变成 DAG，接着就能拓扑排序 + DP——这是很多"图上计数"题的固定套路。
- **双向 BFS**：起点和终点同时扩散，相遇即停，状态数从 `b^d` 降到 `2b^{d/2}`。单词接龙的标准优化，本质还是 BFS 求无权最短路。
- **A\* 与启发式**：已在第 7 节展开（`f = g + h`、可采纳与一致、网格三种 `h`、展开数对比）。想再往深走一步：IDA\*（迭代加深 + `f` 阈值，空间 `O(d)`）、双向 A\*、Jump Point Search（均匀代价网格上跳过整段直线）、以及图上的 landmark / ALT，都是同一个“换个排序键”的思路在不同约束下的变形。
- **图算法的工程形态**：编译器用 CSR 存控制流图做支配树/数据流分析；数据库用 CSR 做 join 图；社交网络用"分块 + 压缩邻接表"（degree-aware）处理十亿级边。共同点是"图很大、只读、要顺序访存"——这就是 CSR 赢的地方。
- **下一章：动态规划**。图的 BFS/DFS 是"沿边递推"，DP 是"沿状态递推"；拓扑排序 + DP 就是 DAG 上的通用解法，而记忆化搜索不过是"把递归的 DFS 加一张表"。本章的"状态转移要按拓扑序"会直接变成下一章的"填表顺序不能错"。
