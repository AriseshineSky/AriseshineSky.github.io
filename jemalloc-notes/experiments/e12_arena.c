/* e12：多线程小对象的分配器开销（第 10 章 §10.4、§10.6）
 * 每个线程分配 200k × 128 B = 25 MiB 小对象，观察：
 *   ./e12 <threads> <free_at_end 0|1>
 * 用法示例：
 *   ./e12 8 0                                     # 8 线程，全部存活（geometric 增长场景）
 *   ./e12 8 1                                     # 8 线程，线程结束前全部 free
 *   MALLOC_ARENA_MAX=2 ./e12 8 0                  # 限制 glibc arena 数
 *   LD_PRELOAD=/usr/lib/libjemalloc.so ./e12 8 0  # 换 jemalloc 对比
 */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int K = 200000;                 /* 每线程对象数 */
static int FREE_AT_END = 0;

static long rss_kb(void) {
    char line[256];
    long v = -1;
    FILE *f = fopen("/proc/self/status", "r");
    if (!f) return -1;
    while (fgets(line, sizeof line, f))
        if (!strncmp(line, "VmRSS:", 6))
            sscanf(line + 6, " %ld", &v);
    fclose(f);
    return v;
}

static void *worker(void *arg) {
    (void)arg;
    char **v = malloc(K * sizeof *v);
    for (int i = 0; i < K; i++) v[i] = malloc(128);
    for (int i = 0; i < K; i++) memset(v[i], 1, 128);
    if (FREE_AT_END)
        for (int i = 0; i < K; i++) free(v[i]);
    return v;                          /* 故意不释放数组本身：保持存活以便观察 */
}

int main(int argc, char **argv) {
    int n = argc > 1 ? atoi(argv[1]) : 8;
    if (argc > 2) FREE_AT_END = atoi(argv[2]);
    if (n <= 0 || n > 64) { fprintf(stderr, "threads 1..64\n"); return 1; }

    pthread_t t[64];
    printf("before: RSS=%ld kB\n", rss_kb());
    for (int i = 0; i < n; i++) pthread_create(&t[i], NULL, worker, NULL);
    for (int i = 0; i < n; i++) pthread_join(t[i], NULL);
    printf("threads=%2d free_at_end=%d: RSS=%ld kB (user data ~%d MiB)\n",
           n, FREE_AT_END, rss_kb(), n * (K * 128 >> 20));
    return 0;
}