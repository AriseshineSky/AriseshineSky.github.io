/* e11："free 了 RSS 不降"的经典复现（第 10 章 §10.3、§10.4）
 * 6400 × 64 KiB = 400 MiB，全部低于 glibc 的 M_MMAP_THRESHOLD，因此走堆而不是 mmap。
 * 对比三种运行方式：
 *   ./e11                                                   # glibc：不 trim 就不还
 *   LD_PRELOAD=/usr/lib/libjemalloc.so ./e11                # jemalloc：走衰减
 *   LD_PRELOAD=... MALLOC_CONF=dirty_decay_ms:0 ./e11       # 立刻衰减
 */
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

int main(void) {
    enum { N = 6400 };
    const size_t SZ = 64UL << 10;                 /* 400 MiB 总计 */
    char **v = malloc(N * sizeof *v);

    for (int i = 0; i < N; i++) {
        v[i] = malloc(SZ);
        memset(v[i], 1, SZ);
    }
    printf("allocated 400 MiB : RSS=%ld kB\n", rss_kb());

    for (int i = 0; i < N; i++) free(v[i]);
    printf("all freed         : RSS=%ld kB\n", rss_kb());

    int trimmed = malloc_trim(0);                 /* glibc 专有；jemalloc 返回 0（no-op） */
    printf("malloc_trim(0)    : %d\n", trimmed);
    printf("after trim        : RSS=%ld kB\n", rss_kb());
    return 0;
}