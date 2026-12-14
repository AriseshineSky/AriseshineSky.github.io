/*
 * ch09_graph_dsu.c —— 图与并查集：网格淹没、Kahn 拓扑、Dijkstra、DSU。
 *
 * 本章要建立的肌肉记忆：
 *   1. 图只有两种存法值得背：邻接矩阵 O(V^2) 空间、邻接表 O(V+E) 空间。
 *      稠密图 / 要 O(1) 判边才用矩阵，其余一律用表；
 *   2. 建表有两种写法：头插链表（每条边一个 next 指针）和 CSR（一次
 *      counting sort 把出边压进连续数组）。CSR 缓存友好，是工程默认；
 *   3. 网格图把 (r, c) 拍平成 r * cols + c，四个方向用手写数组而不是
 *      四段 if；访问过的格子原地改成 '0'，visited 数组就省了；
 *   4. Kahn：入度为 0 的进队列，出队时把邻居入度减一，减到 0 就入队。
 *      出队结点数 == V 才无环，否则说明有环把某些结点"卡住"了；
 *   5. Dijkstra 的正确性依赖"边权非负"：它一旦弹出堆顶就把该点钉死，
 *      负权边能在之后把已钉死的距离改小，钉死的前提当场破裂；
 *   6. 并查集 = parent 数组 + path compression + union by size，两个
 *      优化叠加后的均摊代价是 O(alpha(n))，alpha 在 n < 10^600 时不超过 4；
 *   7. A* 只把 Dijkstra 的堆键从 g 换成 f = g + h。h 一致（consistent）
 *      时"弹出即钉死"照旧成立；h 只要不大（admissible）就仍然最优；
 *      h 一旦高估，最优性当场失效 —— 这就是它比 Dijkstra 多出来的那条约束。
 *
 * 编译运行：make ch09_graph_dsu && ./ch09_graph_dsu
 */
#include "ds.h"

/* ================= 0. 工具 ================= */

/* 确定性 LCG：不依赖 rand() 的实现，每次跑的数据一样，断言才可复现。 */
static unsigned int g_seed = 20250909u;

static int rand_int(int lo, int hi) /* 闭区间 [lo, hi] */
{
    g_seed = g_seed * 1103515245u + 12345u;
    return lo + (int)((g_seed >> 16) % (unsigned int)(hi - lo + 1));
}

/* ================= 1. 并查集（本章的地基，684 和交叉验证都用它） ================= */

/*
 * parent[i] 是 i 的父亲，根满足 parent[root] == root。
 * size[i] 只在根上有意义，表示这棵树的结点数（union by size 的依据）。
 * 两个数组长度都是 n + 1，下标 0 浪费掉，因为 LeetCode 的结点从 1 开始编号。
 */
typedef struct {
    int *parent;
    int *size;
    int n;
} DSU;

static bool dsu_init(DSU *d, int n)
{
    d->n = n;
    d->parent = malloc(((size_t)n + 1) * sizeof *d->parent);
    d->size = malloc(((size_t)n + 1) * sizeof *d->size);
    if (d->parent == NULL || d->size == NULL) {
        free(d->parent);
        free(d->size);
        d->parent = NULL;
        d->size = NULL;
        return false;
    }
    for (int i = 0; i <= n; i++) {
        d->parent[i] = i;
        d->size[i] = 1;
    }
    return true;
}

static void dsu_destroy(DSU *d)
{
    free(d->parent);
    free(d->size);
    d->parent = NULL;
    d->size = NULL;
}

/*
 * 查根。两趟循环：第一趟找到根，第二趟把路径上每个点直接挂到根上。
 * 不用递归，是因为路径可能很长（虽然 union by size 已保证 O(log n)）。
 */
static int dsu_find(DSU *d, int x)
{
    int root = x;

    while (d->parent[root] != root) {
        root = d->parent[root];
    }
    while (d->parent[x] != root) {
        int next = d->parent[x];
        d->parent[x] = root;
        x = next;
    }
    return root;
}

/*
 * 合并两个集合，小树挂到大树下面，树高因此被压到 O(log n)。
 * 返回 false 表示 x 和 y 本来就在同一个集合 —— 这正是"检测环"的钩子。
 */
static bool dsu_union(DSU *d, int x, int y)
{
    int rx = dsu_find(d, x);
    int ry = dsu_find(d, y);

    if (rx == ry) {
        return false;
    }
    if (d->size[rx] < d->size[ry]) {
        int t = rx;
        rx = ry;
        ry = t;
    }
    d->parent[ry] = rx;
    d->size[rx] += d->size[ry];
    return true;
}

/* ================= 2. LC 200 · 岛屿数量（网格 DFS，原地淹没） ================= */

/*
 * 把 r * cols + c 压进一个显式栈，而不是写递归。
 * 理由很实在：300x300 的蛇形岛屿递归深度能到 9*10^4，LeetCode 的栈够用，
 * 但本文件带 -fsanitize=address 跑，8MB 默认栈会先炸。显式栈的大小
 * rows*cols 是连通块大小的上界，一次 malloc 就够。
 */
int num_islands(char **grid, int grid_size, int *grid_col_size)
{
    if (grid == NULL || grid_size <= 0 || grid_col_size == NULL) {
        return 0;
    }

    int cols = grid_col_size[0];

    if (cols <= 0) {
        return 0;
    }

    int total = grid_size * cols;
    int *stack = malloc((size_t)total * sizeof *stack);

    if (stack == NULL) {
        return -1; /* 分配失败：示例里直接放弃，真实工程要上报 */
    }

    static const int dr[4] = {-1, 1, 0, 0};
    static const int dc[4] = {0, 0, -1, 1};
    int count = 0;

    for (int r = 0; r < grid_size; r++) {
        for (int c = 0; c < cols; c++) {
            if (grid[r][c] != '1') {
                continue;
            }
            count++;
            grid[r][c] = '0'; /* 起点先淹掉，避免自己再被压栈 */
            int top = 0;
            stack[top++] = r * cols + c;

            while (top > 0) {
                int idx = stack[--top];
                int cr = idx / cols;
                int cc = idx % cols;

                for (int k = 0; k < 4; k++) {
                    int nr = cr + dr[k];
                    int nc = cc + dc[k];

                    if (nr < 0 || nr >= grid_size || nc < 0 || nc >= cols) {
                        continue;
                    }
                    if (grid[nr][nc] != '1') {
                        continue;
                    }
                    grid[nr][nc] = '0'; /* 入栈即标记，不是出栈才标记 */
                    stack[top++] = nr * cols + nc;
                }
            }
        }
    }
    free(stack);
    return count;
}

/* 交叉验证用的并查集版计数：不修改 grid，只看"右/下"两个方向。 */
static int num_islands_dsu(char **grid, int rows, int cols)
{
    DSU d;

    if (rows <= 0 || cols <= 0) {
        return 0;
    }
    if (!dsu_init(&d, rows * cols)) {
        return -1;
    }

    int islands = 0;

    for (int r = 0; r < rows; r++) {
        for (int c = 0; c < cols; c++) {
            if (grid[r][c] != '1') {
                continue;
            }
            islands++; /* 先当成独立岛屿，每成功合并一次就减一 */
            if (r + 1 < rows && grid[r + 1][c] == '1' &&
                dsu_union(&d, r * cols + c, (r + 1) * cols + c)) {
                islands--;
            }
            if (c + 1 < cols && grid[r][c + 1] == '1' &&
                dsu_union(&d, r * cols + c, r * cols + c + 1)) {
                islands--;
            }
        }
    }
    dsu_destroy(&d);
    return islands;
}

/* ================= 3. LC 207 · 课程表（Kahn + CSR 建图） ================= */

/*
 * 把"边表"建成 CSR：start[i]..start[i+1]-1 是结点 i 的出边在 to[] 里的区间。
 * 做三件事：数出度 → 前缀和得到每段起点 → 按游标把终点填进去。
 * 全程两次线性扫描、无指针追逐，比头插链表快。
 *
 * 输入约定与 LeetCode 一致：prerequisites[i] = {a, b} 表示"先修 b 再修 a"，
 * 即图中有一条 b -> a 的边。
 */
static bool build_csr(int n, int **prerequisites, int m, int **out_start, int **out_to)
{
    int *outdeg = calloc((size_t)(n > 0 ? n : 1), sizeof *outdeg);
    int *start = malloc(((size_t)n + 1) * sizeof *start);
    int *to = malloc((size_t)(m > 0 ? m : 1) * sizeof *to);
    int *cursor = malloc((size_t)(n > 0 ? n : 1) * sizeof *cursor);

    if (outdeg == NULL || start == NULL || to == NULL || cursor == NULL) {
        free(outdeg);
        free(start);
        free(to);
        free(cursor);
        return false;
    }

    for (int i = 0; i < m; i++) {
        outdeg[prerequisites[i][1]]++;
    }
    start[0] = 0;
    for (int i = 0; i < n; i++) {
        start[i + 1] = start[i] + outdeg[i];
    }
    memcpy(cursor, start, (size_t)n * sizeof *cursor);
    for (int i = 0; i < m; i++) {
        int u = prerequisites[i][1]; /* 边从 b 出发 */
        int v = prerequisites[i][0]; /* 指向 a */
        to[cursor[u]++] = v;
    }

    free(cursor);
    free(outdeg);
    *out_start = start;
    *out_to = to;
    return true;
}

/*
 * Kahn：把"入度 0"当成唯一的入场券。
 * 队列用数组 + 头尾下标，出队不出数组，省掉 free/malloc 和环形取模。
 */
bool can_finish(int num_courses, int **prerequisites, int prerequisites_size,
                int *prerequisites_col_size)
{
    (void)prerequisites_col_size; /* LeetCode 保证每行长度是 2 */

    if (num_courses <= 0) {
        return true;
    }
    if (prerequisites == NULL || prerequisites_size <= 0) {
        return true; /* 没有先修约束，一定无环 */
    }

    int *start = NULL;
    int *to = NULL;

    if (!build_csr(num_courses, prerequisites, prerequisites_size, &start, &to)) {
        return false;
    }

    int *indeg = calloc((size_t)num_courses, sizeof *indeg);
    int *queue = malloc((size_t)num_courses * sizeof *queue);

    if (indeg == NULL || queue == NULL) {
        free(start);
        free(to);
        free(indeg);
        free(queue);
        return false;
    }

    for (int u = 0; u < num_courses; u++) {
        for (int i = start[u]; i < start[u + 1]; i++) {
            indeg[to[i]]++;
        }
    }

    int head = 0;
    int tail = 0;

    for (int i = 0; i < num_courses; i++) {
        if (indeg[i] == 0) {
            queue[tail++] = i;
        }
    }

    int studied = 0;

    while (head < tail) {
        int u = queue[head++];
        studied++;
        for (int i = start[u]; i < start[u + 1]; i++) {
            if (--indeg[to[i]] == 0) {
                queue[tail++] = to[i];
            }
        }
    }

    free(start);
    free(to);
    free(indeg);
    free(queue);
    return studied == num_courses;
}

/* 参考实现：三色 DFS 判环。0 未访问、1 在栈上（灰）、2 已完成（黑）。 */
static bool dfs_has_cycle(int u, const int *start, const int *to, int *color)
{
    color[u] = 1;
    for (int i = start[u]; i < start[u + 1]; i++) {
        int v = to[i];

        if (color[v] == 1) {
            return true; /* 撞到还在栈上的祖先，就是回边 */
        }
        if (color[v] == 0 && dfs_has_cycle(v, start, to, color)) {
            return true;
        }
    }
    color[u] = 2;
    return false;
}

static bool can_finish_dfs(int num_courses, int **prerequisites, int prerequisites_size)
{
    if (num_courses <= 0 || prerequisites == NULL || prerequisites_size <= 0) {
        return true;
    }

    int *start = NULL;
    int *to = NULL;

    if (!build_csr(num_courses, prerequisites, prerequisites_size, &start, &to)) {
        return false;
    }

    int *color = calloc((size_t)num_courses, sizeof *color);
    bool ok = color != NULL;

    for (int u = 0; ok && u < num_courses; u++) {
        if (color[u] == 0 && dfs_has_cycle(u, start, to, color)) {
            ok = false;
        }
    }

    free(start);
    free(to);
    free(color);
    return ok;
}

/* ================= 4. LC 743 · 网络延迟时间（邻接表 + 手写小顶堆） ================= */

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
    CHECK(heap_push(&h, 0, k));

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
                CHECK(heap_push(&h, d + w, v));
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

/* 参考实现：Bellman-Ford，O(VE)，只用来交叉验证 Dijkstra。 */
static int bellman_ford(int **times, int times_size, int n, int k)
{
    if (n <= 0 || k < 1 || k > n) {
        return -1;
    }

    int *dist = malloc(((size_t)n + 1) * sizeof *dist);

    if (dist == NULL) {
        return -1;
    }

    for (int i = 1; i <= n; i++) {
        dist[i] = INT_MAX;
    }
    dist[k] = 0;

    for (int round = 0; round < n - 1; round++) {
        bool changed = false;

        for (int i = 0; i < times_size; i++) {
            int u = times[i][0];
            int v = times[i][1];
            int w = times[i][2];

            if (dist[u] != INT_MAX && dist[u] + w < dist[v]) {
                dist[v] = dist[u] + w;
                changed = true;
            }
        }
        if (!changed) {
            break;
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
    free(dist);
    return answer;
}

/* ================= 5. A*：给 Dijkstra 加方向感（正文第 7 节） ================= */

/*
 * A* 相对 Dijkstra 只改一件事：堆的键从 g 换成 f = g + h。
 *   g(u)：从起点走到 u 已经付出的代价，就是 Dijkstra 的 dist[u]；
 *   h(u)：u 到终点的"估计剩余代价"，由调用方按问题给，叫启发函数。
 * h ≡ 0 时 f ≡ g，A* 逐字退化成 Dijkstra —— 这是理解 A* 的起点：
 * 它不是新算法，是给 Dijkstra 装了一个"朝目标看"的排序键。
 *
 * 两个前提，各管一件事：
 *   admissible（不高估）h(u) <= 真实剩余代价  —— 管"解还是最优的"；
 *   consistent（一致）  h(u) <= w(u,v) + h(v) —— 管"弹出的点可以钉死"。
 * 一致 ⇒ 可采纳（沿最短路把三角不等式累加就得到），反过来不一定。
 * 本文件的 astar_graph 维护 done[]，所以只在 h 一致时才保证最优。
 */
typedef struct {
    int f;   /* g + h，堆的键 */
    int g;   /* 已经付出的代价，用来判过期条目 */
    int node;
} AStarItem;

typedef struct {
    AStarItem *a;
    int n;
    int cap;
} AStarHeap;

/* 键 f 小的先出；f 相等时让 g 大的先出（同一个 f 等高线上优先深入，展开数更少）。 */
static bool astar_less(const AStarItem *x, const AStarItem *y)
{
    if (x->f != y->f) {
        return x->f < y->f;
    }
    return x->g > y->g;
}

static void astar_swap(AStarItem *x, AStarItem *y)
{
    AStarItem t = *x;
    *x = *y;
    *y = t;
}

/*
 * A* 的堆比 Dijkstra 的堆多存一个字段：f 是排序键，g 用来判过期
 * （对应 Dijkstra 里的 d > dist[u]）。
 * 容量这里做 realloc 扩容，而不是像 Dijkstra 那样按 1 + E 预留：
 * "每条边最多成功松弛一次"那条账在 A* 里不成立（还点能被重新打开）。
 */
static bool astar_push(AStarHeap *h, int f, int g, int node)
{
    if (h->n == h->cap) {
        int cap = h->cap ? h->cap * 2 : 16;
        AStarItem *p = realloc(h->a, (size_t)cap * sizeof *p);

        if (p == NULL) {
            return false;
        }
        h->a = p;
        h->cap = cap;
    }

    int i = h->n++;

    h->a[i].f = f;
    h->a[i].g = g;
    h->a[i].node = node;

    while (i > 0) {
        int p = (i - 1) / 2;

        if (!astar_less(&h->a[i], &h->a[p])) {
            break;
        }
        astar_swap(&h->a[p], &h->a[i]);
        i = p;
    }
    return true;
}

static bool astar_pop(AStarHeap *h, AStarItem *out)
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

        if (l < h->n && astar_less(&h->a[l], &h->a[best])) {
            best = l;
        }
        if (r < h->n && astar_less(&h->a[r], &h->a[best])) {
            best = r;
        }
        if (best == i) {
            break;
        }
        astar_swap(&h->a[i], &h->a[best]);
        i = best;
    }
    return true;
}

/* 测试用：往头插链表邻接表里加一条 u -> v（权 w）。 */
static void graph_add_edge(int u, int v, int w, Edge *edges, int *head, int *m)
{
    edges[*m].to = v;
    edges[*m].w = w;
    edges[*m].next = head[u];
    head[u] = (*m)++;
}

/*
 * 图上的 A*：返回 s -> t 的最短距离，不可达返回 -1；
 * *expanded 记真正展开（出堆且未过期）的结点数，用来和 Dijkstra 比。
 * h 必须满足 h(t) == 0，否则"终点一弹出就返回"的判据会偏。
 */
static int astar_graph(int n, const int *head, const Edge *edges, int s, int t,
                       const int *h, int *expanded)
{
    if (expanded != NULL) {
        *expanded = 0;
    }
    if (n <= 0 || s < 0 || t < 0 || s >= n || t >= n) {
        return -1;
    }

    int *dist = malloc((size_t)n * sizeof *dist);
    unsigned char *done = calloc((size_t)n, 1);

    if (dist == NULL || done == NULL) {
        free(dist);
        free(done);
        return -1;
    }
    for (int i = 0; i < n; i++) {
        dist[i] = INT_MAX;
    }

    AStarHeap heap = {.a = NULL, .n = 0, .cap = 0};
    int answer = -1;
    int count = 0;

    dist[s] = 0;
    CHECK(astar_push(&heap, h[s], 0, s));

    AStarItem cur;

    while (astar_pop(&heap, &cur)) {
        int u = cur.node;
        int g = cur.g;

        if (done[u] || g > dist[u]) {
            continue; /* 已钉死 / 过期条目 */
        }
        done[u] = 1;
        count++;

        if (u == t) {
            answer = g;
            break;
        }
        for (int e = head[u]; e != -1; e = edges[e].next) {
            int v = edges[e].to;
            int ng = g + edges[e].w;

            if (ng < dist[v]) {
                dist[v] = ng;
                CHECK(astar_push(&heap, ng + h[v], ng, v));
            }
        }
    }

    free(heap.a);
    free(dist);
    free(done);

    if (expanded != NULL) {
        *expanded = count;
    }
    return answer;
}

/*
 * 网格上的启发函数：给当前格 (r, c)、目标 (rows-1, cols-1) 和两种步长代价，
 * 返回"到终点的估计代价"。铁律只有一条：只能写小，不能写大。
 */
typedef int (*GridHeuristic)(int r, int c, int rows, int cols, int straight, int diag);

/* h ≡ 0：A* 退化成 Dijkstra，只用来对比展开数。 */
static int h_zero(int r, int c, int rows, int cols, int straight, int diag)
{
    (void)r;
    (void)c;
    (void)rows;
    (void)cols;
    (void)straight;
    (void)diag;
    return 0;
}

/* 4 邻接专用：Manhattan。无障碍时它就是真实距离，所以既不高估也一致。 */
static int h_manhattan(int r, int c, int rows, int cols, int straight, int diag)
{
    (void)diag;
    return straight * ((rows - 1 - r) + (cols - 1 - c));
}

/*
 * 8 邻接专用：octile。先斜着走 min 步，剩下的直着走。
 * 它是"无障碍时从 (r, c) 到终点的确切代价"，因此可采纳且一致。
 * straight == diag == 1 时它退化成 Chebyshev：max(dr, dc)。
 */
static int h_octile(int r, int c, int rows, int cols, int straight, int diag)
{
    int dr = rows - 1 - r;
    int dc = cols - 1 - c;
    int lo = dr < dc ? dr : dc;
    int hi = dr < dc ? dc : dr;

    return straight * (hi - lo) + diag * lo;
}

static const int GRID_DR[8] = {1, -1, 0, 0, 1, 1, -1, -1};
static const int GRID_DC[8] = {0, 0, 1, -1, 1, -1, 1, -1};

/*
 * 网格 A*：blocked[i] != 0 表示第 i 格不可通行（i = r * cols + c）。
 * 8 邻接时 diag > 0 给出斜行代价；4 邻接时传 diag = 0，只用前四个方向。
 * 返回 (0,0) -> (rows-1, cols-1) 的最小总代价，不可达返回 -1。
 *
 * 代价故意用整数（直行 1000、斜行 1414 近似 sqrt(2)）而不是浮点：
 * h 要和真实距离反复比大小，浮点误差会让"不高估"这条前提变成碰运气。
 * 用 1000/1414 时 octile 仍然是无障碍图上的确切代价，所以 h 一致。
 */
static int astar_grid(const unsigned char *blocked, int rows, int cols, int straight,
                      int diag, GridHeuristic h, int *expanded)
{
    if (expanded != NULL) {
        *expanded = 0;
    }
    if (blocked == NULL || rows <= 0 || cols <= 0) {
        return -1;
    }

    int n = rows * cols;
    int goal = n - 1;

    if (blocked[0] != 0 || blocked[goal] != 0) {
        return -1;
    }
    if (goal == 0) {
        return 0;
    }

    int *dist = malloc((size_t)n * sizeof *dist);
    unsigned char *done = calloc((size_t)n, 1);

    if (dist == NULL || done == NULL) {
        free(dist);
        free(done);
        return -1;
    }
    for (int i = 0; i < n; i++) {
        dist[i] = INT_MAX;
    }

    AStarHeap heap = {.a = NULL, .n = 0, .cap = 0};
    int answer = -1;
    int count = 0;
    int dirs = diag > 0 ? 8 : 4;

    dist[0] = 0;
    CHECK(astar_push(&heap, h(0, 0, rows, cols, straight, diag), 0, 0));

    AStarItem cur;

    while (astar_pop(&heap, &cur)) {
        int u = cur.node;
        int g = cur.g;

        if (done[u] || g > dist[u]) {
            continue;
        }
        done[u] = 1;
        count++;

        if (u == goal) {
            answer = g;
            break;
        }

        int r = u / cols;
        int c = u % cols;

        for (int k = 0; k < dirs; k++) {
            int nr = r + GRID_DR[k];
            int nc = c + GRID_DC[k];

            if (nr < 0 || nr >= rows || nc < 0 || nc >= cols) {
                continue;
            }
            int v = nr * cols + nc;

            if (blocked[v] != 0 || done[v]) {
                continue;
            }
            int ng = g + (k < 4 ? straight : diag);

            if (ng < dist[v]) {
                dist[v] = ng;
                CHECK(astar_push(&heap, ng + h(nr, nc, rows, cols, straight, diag), ng, v));
            }
        }
    }

    free(heap.a);
    free(dist);
    free(done);

    if (expanded != NULL) {
        *expanded = count;
    }
    return answer;
}

/*
 * LC 1091 · 二进制矩阵中的最短路径：0 可走、1 是障碍，8 邻接，
 * 求 (0,0) -> (m-1, n-1) 经过的格子数；走不到返回 -1。
 * 本题每步代价都是 1（斜着走也是 1），此时 octile 退化成 Chebyshev：
 * h = max(dr, dc)，正是无障碍时的最少步数，所以可采纳且一致。
 */
int shortest_path_binary_matrix(int **grid, int grid_size, int *grid_col_size)
{
    if (grid == NULL || grid_size <= 0 || grid_col_size == NULL) {
        return -1;
    }

    int rows = grid_size;
    int cols = grid_col_size[0];

    if (cols <= 0) {
        return -1;
    }

    int n = rows * cols;
    unsigned char *blocked = malloc((size_t)n);

    if (blocked == NULL) {
        return -1;
    }
    for (int r = 0; r < rows; r++) {
        for (int c = 0; c < cols; c++) {
            blocked[r * cols + c] = grid[r][c] != 0;
        }
    }

    int steps = astar_grid(blocked, rows, cols, 1, 1, h_octile, NULL);

    free(blocked);
    return steps < 0 ? -1 : steps + 1; /* 题目数的是格子数，不是步数 */
}

/* LC 1091 的 BFS 版（每步代价 1、8 邻接），只用来交叉验证 A*。 */
static int shortest_path_bfs(int **grid, int grid_size, int *grid_col_size)
{
    if (grid == NULL || grid_size <= 0 || grid_col_size == NULL) {
        return -1;
    }

    int rows = grid_size;
    int cols = grid_col_size[0];
    int n = rows * cols;

    if (cols <= 0 || grid[0][0] != 0 || grid[rows - 1][cols - 1] != 0) {
        return -1;
    }

    int *dist = malloc((size_t)n * sizeof *dist);
    int *queue = malloc((size_t)n * sizeof *queue);

    if (dist == NULL || queue == NULL) {
        free(dist);
        free(queue);
        return -1;
    }
    for (int i = 0; i < n; i++) {
        dist[i] = -1;
    }

    int head = 0, tail = 0;

    dist[0] = 0;
    queue[tail++] = 0;

    while (head < tail) {
        int u = queue[head++];
        int r = u / cols;
        int c = u % cols;

        if (u == n - 1) {
            break;
        }
        for (int k = 0; k < 8; k++) {
            int nr = r + GRID_DR[k];
            int nc = c + GRID_DC[k];

            if (nr < 0 || nr >= rows || nc < 0 || nc >= cols) {
                continue;
            }
            int v = nr * cols + nc;

            if (grid[nr][nc] != 0 || dist[v] != -1) {
                continue;
            }
            dist[v] = dist[u] + 1;
            queue[tail++] = v;
        }
    }

    int steps = dist[n - 1];

    free(dist);
    free(queue);
    return steps < 0 ? -1 : steps + 1;
}

/*
 * LC 752 · 打开转盘锁：状态是 4 位数字 0000..9999，一步把某一位 +1 或 -1
 * （9 -> 0、0 -> 9），不能踩 deadends，求到 target 的最少步数，走不到返回 -1。
 *
 * 状态空间只有 10^4，所以直接开 dist[10000]；图是隐式的，邻居现算。
 * 启发函数取"每一位的环形差之和"：一次移动只改一位、且只改 1，
 * 于是 h 满足三角不等式（一致）；从 0000 到目标最多 20 步，也远不高估。
 */
static const int LOCK_POW[4] = {1, 10, 100, 1000};

static int digit_ring_distance(int a, int b) /* a、b 都是 0..9 */
{
    int d = a > b ? a - b : b - a;

    return d > 10 - d ? 10 - d : d;
}

static int lock_h(int state, int target)
{
    int sum = 0;

    for (int i = 0; i < 4; i++) {
        int a = (state / LOCK_POW[i]) % 10;
        int b = (target / LOCK_POW[i]) % 10;

        sum += digit_ring_distance(a, b);
    }
    return sum;
}

static int encode_lock(const char *s)
{
    int v = 0;

    for (int i = 0; i < 4; i++) {
        v = v * 10 + (s[i] - '0');
    }
    return v;
}

/* 与 encode_lock 互逆：测试里造 deadends 字符串用，避免 snprintf 的截断告警。 */
static void decode_lock(int v, char out[5])
{
    for (int i = 3; i >= 0; i--) {
        out[i] = (char)('0' + v % 10);
        v /= 10;
    }
    out[4] = '\0';
}

/*
 * A* 版。用堆弹出顺序而不是 BFS 层级，终点第一次出堆即答案。
 * 注意：dead 判断要在"入堆前"做，否则 deadend 会先被压进去再被丢掉，
 * 白跑一次不致命，但会多占堆空间。
 */
static int open_lock(char **deadends, int deadends_size, const char *target)
{
    enum { STATES = 10000 };

    if (target == NULL || strlen(target) != 4) {
        return -1;
    }

    int goal = encode_lock(target);
    unsigned char *dead = calloc(STATES, 1);
    int *dist = malloc(STATES * sizeof *dist);
    unsigned char *done = calloc(STATES, 1);

    if (dead == NULL || dist == NULL || done == NULL) {
        free(dead);
        free(dist);
        free(done);
        return -1;
    }
    for (int i = 0; i < deadends_size; i++) {
        if (deadends[i] != NULL && strlen(deadends[i]) == 4) {
            dead[encode_lock(deadends[i])] = 1;
        }
    }
    for (int i = 0; i < STATES; i++) {
        dist[i] = INT_MAX;
    }

    int answer = -1;

    if (dead[0] == 0) {
        AStarHeap heap = {.a = NULL, .n = 0, .cap = 0};

        dist[0] = 0;
        CHECK(astar_push(&heap, lock_h(0, goal), 0, 0));

        AStarItem cur;

        while (astar_pop(&heap, &cur)) {
            int u = cur.node;
            int g = cur.g;

            if (done[u] || g > dist[u]) {
                continue;
            }
            done[u] = 1;

            if (u == goal) {
                answer = g;
                break;
            }
            for (int i = 0; i < 4; i++) {
                int base = (u / LOCK_POW[i]) % 10;

                for (int step = -1; step <= 1; step += 2) {
                    int digit = (base + step + 10) % 10;
                    int v = u + (digit - base) * LOCK_POW[i];

                    if (dead[v] != 0 || done[v] != 0) {
                        continue;
                    }
                    if (g + 1 < dist[v]) {
                        dist[v] = g + 1;
                        CHECK(astar_push(&heap, g + 1 + lock_h(v, goal), g + 1, v));
                    }
                }
            }
        }
        free(heap.a);
    }

    free(dead);
    free(dist);
    free(done);
    return answer;
}

/* LC 752 的 BFS 版，只用来交叉验证 A*：两者必须给出同样的步数。 */
static int open_lock_bfs(char **deadends, int deadends_size, const char *target)
{
    enum { STATES = 10000 };

    if (target == NULL || strlen(target) != 4) {
        return -1;
    }

    int goal = encode_lock(target);
    unsigned char *dead = calloc(STATES, 1);
    int *dist = malloc(STATES * sizeof *dist);
    int *queue = malloc(STATES * sizeof *queue);

    if (dead == NULL || dist == NULL || queue == NULL) {
        free(dead);
        free(dist);
        free(queue);
        return -1;
    }
    for (int i = 0; i < deadends_size; i++) {
        if (deadends[i] != NULL && strlen(deadends[i]) == 4) {
            dead[encode_lock(deadends[i])] = 1;
        }
    }
    for (int i = 0; i < STATES; i++) {
        dist[i] = -1;
    }

    int head = 0, tail = 0;

    if (dead[0] == 0) {
        dist[0] = 0;
        queue[tail++] = 0;
    }

    while (head < tail) {
        int u = queue[head++];

        for (int i = 0; i < 4; i++) {
            int base = (u / LOCK_POW[i]) % 10;

            for (int step = -1; step <= 1; step += 2) {
                int digit = (base + step + 10) % 10;
                int v = u + (digit - base) * LOCK_POW[i];

                if (dead[v] != 0 || dist[v] != -1) {
                    continue;
                }
                dist[v] = dist[u] + 1;
                queue[tail++] = v;
            }
        }
    }

    int answer = dist[goal];

    free(dead);
    free(dist);
    free(queue);
    return answer;
}

/* ================= 6. LC 684 · 冗余连接（并查集找第一条成环的边） ================= */

/*
 * 一棵 n 结点的树有 n-1 条边；题目给 n 个结点、n 条边，所以恰好有一个环。
 * 逐条加边：两端点已经在同一集合里 → 这条边就是环上"多余"的那条。
 * 返回 malloc 出来的 {u, v}，*return_size = 2；无环时返回 NULL、置 0
 * （防御性分支，题目保证一定有解）。
 */
int *find_redundant_connection(int **edges, int edges_size, int *edges_col_size,
                               int *return_size)
{
    (void)edges_col_size;

    *return_size = 0;
    if (edges == NULL || edges_size <= 0) {
        return NULL;
    }

    /* LC 约定：n 个结点、n 条边，所以结点数就是 edges_size。
     * 这里再扫一遍最大标号兜底，好让"输入不合规"的调用也不会越界。 */
    int n = edges_size;

    for (int i = 0; i < edges_size; i++) {
        if (edges[i][0] > n) {
            n = edges[i][0];
        }
        if (edges[i][1] > n) {
            n = edges[i][1];
        }
    }

    DSU d;

    if (!dsu_init(&d, n)) {
        return NULL;
    }

    int *answer = NULL;

    for (int i = 0; i < edges_size; i++) {
        if (!dsu_union(&d, edges[i][0], edges[i][1])) {
            answer = malloc(2 * sizeof *answer);
            if (answer != NULL) {
                answer[0] = edges[i][0];
                answer[1] = edges[i][1];
                *return_size = 2;
            }
            break;
        }
    }

    dsu_destroy(&d);
    return answer;
}

/* ================= 7. 测试辅助与断言 ================= */

/* 建一个可写的测试网格：把固定的行内容拷进独立缓冲区。 */
static void copy_row(char *dst, const char *src)
{
    memcpy(dst, src, strlen(src) + 1);
}

int main(void)
{
    /* ---------- LC 200：岛屿数量 ---------- */
    {
        char r0[6], r1[6], r2[6], r3[6];

        copy_row(r0, "11110");
        copy_row(r1, "11010");
        copy_row(r2, "11000");
        copy_row(r3, "00000");

        char *grid[4] = {r0, r1, r2, r3};
        int cols[4] = {5, 5, 5, 5};

        CHECK_EQ_INT(num_islands(grid, 4, cols), 1);

        /* 被淹没之后必须全是 '0'：原地修改的副作用是可观测的 */
        for (int i = 0; i < 4; i++) {
            CHECK_EQ_STR(grid[i], "00000");
        }
    }
    {
        char r0[6], r1[6], r2[6], r3[6];

        copy_row(r0, "11000");
        copy_row(r1, "11000");
        copy_row(r2, "00100");
        copy_row(r3, "00011");

        char *grid[4] = {r0, r1, r2, r3};
        int cols[4] = {5, 5, 5, 5};

        CHECK_EQ_INT(num_islands(grid, 4, cols), 3);
    }
    { /* 单点 */
        char r0[2];

        copy_row(r0, "1");
        char *grid[1] = {r0};
        int cols[1] = {1};

        CHECK_EQ_INT(num_islands(grid, 1, cols), 1);
    }
    { /* 全水 */
        char r0[4], r1[4];

        copy_row(r0, "000");
        copy_row(r1, "000");
        char *grid[2] = {r0, r1};
        int cols[2] = {3, 3};

        CHECK_EQ_INT(num_islands(grid, 2, cols), 0);
    }
    { /* 空图 */
        CHECK_EQ_INT(num_islands(NULL, 0, NULL), 0);
    }
    { /* 一行交替 */
        char r0[8];

        copy_row(r0, "1010101");
        char *grid[1] = {r0};
        int cols[1] = {7};

        CHECK_EQ_INT(num_islands(grid, 1, cols), 4);
    }

    /* 随机网格：原地淹没版 与 并查集版 必须一致 */
    for (int t = 0; t < 50; t++) {
        enum { ROWS = 6, COLS = 6 };
        char buf[ROWS][COLS + 1];
        char flood[ROWS][COLS + 1];
        char *grid[ROWS];
        char *ref[ROWS];
        int cols[ROWS];

        for (int r = 0; r < ROWS; r++) {
            for (int c = 0; c < COLS; c++) {
                buf[r][c] = rand_int(0, 2) == 0 ? '1' : '0';
            }
            buf[r][COLS] = '\0';
            memcpy(flood[r], buf[r], COLS + 1);
            grid[r] = flood[r];
            ref[r] = buf[r];
            cols[r] = COLS;
        }
        int want = num_islands_dsu(ref, ROWS, COLS);
        int got = num_islands(grid, ROWS, cols);

        CHECK_EQ_INT(got, want);
    }

    /* ---------- LC 207：课程表 ---------- */
    {
        int e0[2] = {1, 0};
        int *pre[1] = {e0};
        int cols[1] = {2};

        CHECK(can_finish(2, pre, 1, cols));
        CHECK(can_finish_dfs(2, pre, 1));
    }
    {
        int e0[2] = {1, 0};
        int e1[2] = {0, 1};
        int *pre[2] = {e0, e1};
        int cols[2] = {2, 2};

        CHECK(!can_finish(2, pre, 2, cols)); /* 互相依赖 = 环 */
        CHECK(!can_finish_dfs(2, pre, 2));
    }
    { /* 单结点、无先修 */
        CHECK(can_finish(1, NULL, 0, NULL));
        CHECK(can_finish_dfs(1, NULL, 0));
    }
    { /* 单结点自环 */
        int e0[2] = {0, 0};
        int *pre[1] = {e0};
        int cols[1] = {2};

        CHECK(!can_finish(1, pre, 1, cols));
        CHECK(!can_finish_dfs(1, pre, 1));
    }
    { /* 长链 0 -> 1 -> 2 -> 3，无环 */
        int e0[2] = {1, 0};
        int e1[2] = {2, 1};
        int e2[2] = {3, 2};
        int *pre[3] = {e0, e1, e2};
        int cols[3] = {2, 2, 2};

        CHECK(can_finish(4, pre, 3, cols));
        CHECK(can_finish_dfs(4, pre, 3));
    }
    { /* 长链 + 一条回边 3 -> 0 */
        int e0[2] = {1, 0};
        int e1[2] = {2, 1};
        int e2[2] = {3, 2};
        int e3[2] = {0, 3};
        int *pre[4] = {e0, e1, e2, e3};
        int cols[4] = {2, 2, 2, 2};

        CHECK(!can_finish(4, pre, 4, cols));
        CHECK(!can_finish_dfs(4, pre, 4));
    }

    /* 随机有向图：Kahn 与三色 DFS 必须给出同样的"有没有环" */
    for (int t = 0; t < 100; t++) {
        int n = rand_int(1, 6);
        int m = rand_int(0, 8);
        int flat[8][2];
        int *rows[8];
        int cols[8];

        for (int i = 0; i < m; i++) {
            flat[i][0] = rand_int(0, n - 1);
            flat[i][1] = rand_int(0, n - 1);
            rows[i] = flat[i];
            cols[i] = 2;
        }
        CHECK_EQ_INT(can_finish(n, rows, m, cols) ? 1 : 0,
                     can_finish_dfs(n, rows, m) ? 1 : 0);
    }

    /* ---------- LC 743：网络延迟时间 ---------- */
    {
        int e0[3] = {2, 1, 1};
        int e1[3] = {2, 3, 1};
        int e2[3] = {3, 4, 1};
        int *times[3] = {e0, e1, e2};
        int cols[3] = {3, 3, 3};

        CHECK_EQ_INT(network_delay_time(times, 3, cols, 4, 2), 2);
    }
    { /* 单点，无边 */
        CHECK_EQ_INT(network_delay_time(NULL, 0, NULL, 1, 1), 0);
    }
    { /* 单点，自环 */
        int e0[3] = {1, 1, 7};
        int *times[1] = {e0};
        int cols[1] = {3};

        CHECK_EQ_INT(network_delay_time(times, 1, cols, 1, 1), 0);
    }
    { /* 不可达 */
        int e0[3] = {1, 2, 1};
        int *times[1] = {e0};
        int cols[1] = {3};

        CHECK_EQ_INT(network_delay_time(times, 1, cols, 2, 2), -1);
        CHECK_EQ_INT(network_delay_time(times, 1, cols, 2, 1), 1);
    }
    { /* 平行边：必须取更短的那条 */
        int e0[3] = {1, 2, 5};
        int e1[3] = {1, 2, 2};
        int *times[2] = {e0, e1};
        int cols[2] = {3, 3};

        CHECK_EQ_INT(network_delay_time(times, 2, cols, 2, 1), 2);
    }
    { /* 一条链，答案为总和 */
        int e0[3] = {1, 2, 3};
        int e1[3] = {2, 3, 4};
        int e2[3] = {3, 4, 5};
        int *times[3] = {e0, e1, e2};
        int cols[3] = {3, 3, 3};

        CHECK_EQ_INT(network_delay_time(times, 3, cols, 4, 1), 12);
    }

    /* 随机正权图：Dijkstra 与 Bellman-Ford 必须一致 */
    for (int t = 0; t < 100; t++) {
        int n = rand_int(1, 6);
        int m = rand_int(0, 8);
        int flat[8][3];
        int *rows[8];
        int cols[8];

        for (int i = 0; i < m; i++) {
            int u = rand_int(1, n);
            /* u % n + 1 一定 != u，且仍在 [1, n] 内：n == 1 时也没有自环，
             * 否则用 while 重抽会在 n == 1 上死循环。 */
            int v = u % n + 1;
            flat[i][0] = u;
            flat[i][1] = v;
            flat[i][2] = rand_int(1, 9);
            rows[i] = flat[i];
            cols[i] = 3;
        }
        int k = rand_int(1, n);

        CHECK_EQ_INT(network_delay_time(rows, m, cols, n, k), bellman_ford(rows, m, n, k));
    }

    /* ---------- LC 684：冗余连接 ---------- */
    {
        int e0[2] = {1, 2};
        int e1[2] = {1, 3};
        int e2[2] = {2, 3};
        int *edges[3] = {e0, e1, e2};
        int cols[3] = {2, 2, 2};
        int size = -1;
        int *got = find_redundant_connection(edges, 3, cols, &size);

        CHECK_EQ_INT(size, 2);
        CHECK(got != NULL);
        CHECK_EQ_INT(got[0], 2);
        CHECK_EQ_INT(got[1], 3);
        free(got);
    }
    {
        int e0[2] = {1, 2};
        int e1[2] = {2, 3};
        int e2[2] = {3, 4};
        int e3[2] = {1, 4};
        int e4[2] = {1, 5};
        int *edges[5] = {e0, e1, e2, e3, e4};
        int cols[5] = {2, 2, 2, 2, 2};
        int size = -1;
        int *got = find_redundant_connection(edges, 5, cols, &size);

        CHECK_EQ_INT(size, 2);
        CHECK(got != NULL);
        CHECK_EQ_INT(got[0], 1);
        CHECK_EQ_INT(got[1], 4);
        free(got);
    }
    { /* 自环：第一条边就成环 */
        int e0[2] = {1, 1};
        int *edges[1] = {e0};
        int cols[1] = {2};
        int size = -1;
        int *got = find_redundant_connection(edges, 1, cols, &size);

        CHECK_EQ_INT(size, 2);
        CHECK(got != NULL);
        CHECK_EQ_INT(got[0], 1);
        CHECK_EQ_INT(got[1], 1);
        free(got);
    }
    { /* 重复边：第二条 1-2 就是答案 */
        int e0[2] = {1, 2};
        int e1[2] = {1, 2};
        int *edges[2] = {e0, e1};
        int cols[2] = {2, 2};
        int size = -1;
        int *got = find_redundant_connection(edges, 2, cols, &size);

        CHECK_EQ_INT(size, 2);
        CHECK(got != NULL);
        CHECK_EQ_INT(got[0], 1);
        CHECK_EQ_INT(got[1], 2);
        free(got);
    }
    { /* 无环图（2 条边、3 个结点，不合 LC 约定）：防御性返回 NULL、size 0 */
        int e0[2] = {1, 2};
        int e1[2] = {2, 3};
        int *edges[2] = {e0, e1};
        int cols[2] = {2, 2};
        int size = -1;
        int *got = find_redundant_connection(edges, 2, cols, &size);

        CHECK_EQ_INT(size, 0);
        CHECK(got == NULL);
        free(got);
    }
    { /* 空输入 */
        int size = -1;

        CHECK(find_redundant_connection(NULL, 0, NULL, &size) == NULL);
        CHECK_EQ_INT(size, 0);
    }

    /* 随机树 + 一条额外边：必须报告那条额外边 */
    for (int t = 0; t < 50; t++) {
        int n = rand_int(2, 7);
        int flat[16][2];
        int *rows[16];
        int cols[16];
        int m = 0;

        for (int v = 2; v <= n; v++) {
            flat[m][0] = v;
            flat[m][1] = rand_int(1, v - 1); /* 只连更小的结点 → 前 n-1 条边必成树 */
            rows[m] = flat[m];
            cols[m] = 2;
            m++;
        }
        flat[m][0] = rand_int(1, n);
        flat[m][1] = rand_int(1, n);
        while (flat[m][1] == flat[m][0]) {
            flat[m][1] = rand_int(1, n);
        }
        rows[m] = flat[m];
        cols[m] = 2;
        int extra_u = flat[m][0];
        int extra_v = flat[m][1];
        m++;

        int size = -1;
        int *got = find_redundant_connection(rows, m, cols, &size);

        CHECK_EQ_INT(size, 2);
        CHECK(got != NULL);
        CHECK_EQ_INT(got[0], extra_u);
        CHECK_EQ_INT(got[1], extra_v);
        free(got);
    }

    /* ---------- 第 7 节：A* ---------- */
    { /* h 可采纳：0->1 权 1、1->2 权 1、0->2 权 5，h = {2,1,0} */
        int head[3] = {-1, -1, -1};
        Edge edges[3];
        int m = 0;
        int expanded = 0;

        graph_add_edge(0, 1, 1, edges, head, &m);
        graph_add_edge(1, 2, 1, edges, head, &m);
        graph_add_edge(0, 2, 5, edges, head, &m);

        int h_ok[3] = {2, 1, 0};    /* 一个都不高估 */
        int h_bad[3] = {2, 10, 0};  /* 1 号点高估了 */
        int h_nil[3] = {0, 0, 0};   /* h ≡ 0：退化成 Dijkstra */

        CHECK_EQ_INT(astar_graph(3, head, edges, 0, 2, h_ok, &expanded), 2);
        CHECK_EQ_INT(astar_graph(3, head, edges, 0, 2, h_nil, &expanded), 2);
        /* 高估之后终点的 f = 5 先出堆，答案错成 5 —— 可采纳性失效的代价就是这个 3 */
        CHECK_EQ_INT(astar_graph(3, head, edges, 0, 2, h_bad, &expanded), 5);
    }
    { /* 不可达：只有 0->1 一条边 */
        int head[2] = {-1, -1};
        Edge edges[1];
        int m = 0;
        int expanded = 0;

        graph_add_edge(0, 1, 1, edges, head, &m);

        int h[2] = {1, 0};

        CHECK_EQ_INT(astar_graph(2, head, edges, 0, 1, h, &expanded), 1);
        CHECK_EQ_INT(astar_graph(2, head, edges, 1, 0, h, &expanded), -1);
        CHECK_EQ_INT(astar_graph(2, head, edges, 0, 0, h, &expanded), 0);
    }
    { /* 单点网格：起点就是终点 */
        unsigned char blocked[1] = {0};
        int expanded = 0;

        CHECK_EQ_INT(astar_grid(blocked, 1, 1, 1, 1, h_octile, &expanded), 0);
    }
    { /* 4 邻接随机网格：Manhattan 只能改展开数，不能改答案 */
        enum { R = 9, C = 9 };

        for (int t = 0; t < 100; t++) {
            unsigned char blocked[R * C];
            int ea = 0, ed = 0;

            for (int i = 0; i < R * C; i++) {
                blocked[i] = rand_int(0, 3) == 0 ? 1 : 0;
            }
            blocked[0] = 0;
            blocked[R * C - 1] = 0;

            int with_h = astar_grid(blocked, R, C, 1, 0, h_manhattan, &ea);
            int no_h = astar_grid(blocked, R, C, 1, 0, h_zero, &ed);

            CHECK_EQ_INT(with_h, no_h);
            CHECK(ea <= ed); /* 一致的 h 只会把无关格子挡在堆外 */
        }
    }
    { /* 展开数对比：61×61、30% 障碍、8 邻接、斜行 1414，对角走廊保证连通 */
        enum { R = 61, C = 61 };
        unsigned char blocked[R * C];
        int ea = 0, ed = 0;

        for (int i = 0; i < R * C; i++) {
            blocked[i] = rand_int(0, 99) < 30 ? 1 : 0;
        }
        for (int i = 0; i < R; i++) {
            blocked[i * C + i] = 0; /* 主对角线清空：一定有路 */
        }
        int da = astar_grid(blocked, R, C, 1000, 1414, h_octile, &ea);
        int dd = astar_grid(blocked, R, C, 1000, 1414, h_zero, &ed);

        CHECK(da > 0);
        CHECK_EQ_INT(da, dd); /* 同一张图、同一套代价：答案必须一模一样 */
        CHECK(ea < ed);
        printf("  A* expanded %d nodes, Dijkstra expanded %d (grid %dx%d)\n", ea, ed, R, C);
    }

    /* ---------- LC 1091：二进制矩阵中的最短路径 ---------- */
    {
        int r0[3] = {0, 0, 0};
        int r1[3] = {1, 1, 0};
        int r2[3] = {1, 1, 0};
        int *grid[3] = {r0, r1, r2};
        int cols[3] = {3, 3, 3};

        CHECK_EQ_INT(shortest_path_binary_matrix(grid, 3, cols), 4);
        CHECK_EQ_INT(shortest_path_bfs(grid, 3, cols), 4);
    }
    { /* 2×2 全通：斜着一步到位，答案 2 格 */
        int r0[2] = {0, 0};
        int r1[2] = {0, 0};
        int *grid[2] = {r0, r1};
        int cols[2] = {2, 2};

        CHECK_EQ_INT(shortest_path_binary_matrix(grid, 2, cols), 2);
    }
    { /* 起点是墙 / 终点是墙 */
        int r0[2] = {1, 0};
        int r1[2] = {0, 0};
        int *grid[2] = {r0, r1};
        int cols[2] = {2, 2};

        CHECK_EQ_INT(shortest_path_binary_matrix(grid, 2, cols), -1);

        int s0[2] = {0, 1};
        int s1[2] = {0, 1};
        int *g2[2] = {s0, s1};

        CHECK_EQ_INT(shortest_path_binary_matrix(g2, 2, cols), -1);
    }
    { /* 中心堵死，只能绕：3×3 的十字，答案 4 格 */
        int r0[3] = {0, 0, 0};
        int r1[3] = {0, 1, 0};
        int r2[3] = {0, 0, 0};
        int *grid[3] = {r0, r1, r2};
        int cols[3] = {3, 3, 3};

        CHECK_EQ_INT(shortest_path_binary_matrix(grid, 3, cols), 4);
        CHECK_EQ_INT(shortest_path_bfs(grid, 3, cols), 4);
    }
    { /* 斜着走不要求两个直角邻居都空：[[0,1],[1,0]] 一步就到 */
        int r0[2] = {0, 1};
        int r1[2] = {1, 0};
        int *grid[2] = {r0, r1};
        int cols[2] = {2, 2};

        CHECK_EQ_INT(shortest_path_binary_matrix(grid, 2, cols), 2);
    }
    { /* 空输入 */
        CHECK_EQ_INT(shortest_path_binary_matrix(NULL, 0, NULL), -1);
        CHECK_EQ_INT(shortest_path_bfs(NULL, 0, NULL), -1);
    }

    /* 随机网格：A* 与 BFS 必须一致（含 −1 的情况） */
    for (int t = 0; t < 100; t++) {
        enum { R = 7, C = 7 };
        int buf[R][C];
        int *grid[R];
        int cols[R];

        for (int r = 0; r < R; r++) {
            for (int c = 0; c < C; c++) {
                buf[r][c] = rand_int(0, 4) == 0 ? 1 : 0;
            }
            grid[r] = buf[r];
            cols[r] = C;
        }
        CHECK_EQ_INT(shortest_path_binary_matrix(grid, R, cols), shortest_path_bfs(grid, R, cols));
    }

    /* ---------- LC 752：打开转盘锁 ---------- */
    {
        char *dead[5] = {"0201", "0101", "0102", "1212", "2002"};

        CHECK_EQ_INT(open_lock(dead, 5, "0202"), 6);
        CHECK_EQ_INT(open_lock_bfs(dead, 5, "0202"), 6);
    }
    { /* 目标就是起点 */
        CHECK_EQ_INT(open_lock(NULL, 0, "0000"), 0);
        CHECK_EQ_INT(open_lock_bfs(NULL, 0, "0000"), 0);
    }
    { /* 八邻接全堵：无解 */
        char *dead[8] = {"8887", "8889", "8878", "8898", "8788", "8988", "7888", "9888"};

        CHECK_EQ_INT(open_lock(dead, 8, "8888"), -1);
        CHECK_EQ_INT(open_lock_bfs(dead, 8, "8888"), -1);
    }
    { /* 一步可达；起点本身是 deadend 时无解 */
        char *dead[1] = {"8888"};
        char *start_dead[1] = {"0000"};

        CHECK_EQ_INT(open_lock(dead, 1, "0009"), 1);
        CHECK_EQ_INT(open_lock(start_dead, 1, "0009"), -1);
    }

    /* 随机 deadends：A* 的环形差启发必须与 BFS 给出同样的步数 */
    for (int t = 0; t < 30; t++) {
        char buf[12][5];
        char *dead[12];
        char target[5];
        int nd = rand_int(1, 12);

        for (int i = 0; i < nd; i++) {
            int v = rand_int(0, 9999);

            decode_lock(v, buf[i]);
            dead[i] = buf[i];
        }
        decode_lock(rand_int(0, 9999), target);
        CHECK_EQ_INT(open_lock(dead, nd, target), open_lock_bfs(dead, nd, target));
    }

    puts("ch09 ok");
    return 0;
}
