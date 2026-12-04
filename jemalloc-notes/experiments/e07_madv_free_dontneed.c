/* e07：MADV_FREE 与 MADV_DONTNEED 的差别（第 8 章 §8.7）
 * 256 MiB 写满后：
 *   MADV_FREE    只打"可回收"标记，RSS 不动；
 *   MADV_DONTNEED 立刻丢页，RSS 掉到基线。
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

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
    const size_t SZ = 256UL << 20;
    char *p = mmap(NULL, SZ, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) { perror("mmap"); return 1; }

    memset(p, 1, SZ);
    printf("after memset      : RSS=%ld kB\n", rss_kb());

    madvise(p, SZ, MADV_FREE);
    printf("after MADV_FREE   : RSS=%ld kB\n", rss_kb());

    for (size_t i = 0; i < SZ; i += 4096) p[i] = 2;   /* 重新写一遍（触发重新分配页） */
    printf("after rewrite     : RSS=%ld kB\n", rss_kb());

    madvise(p, SZ, MADV_DONTNEED);
    printf("after DONTNEED    : RSS=%ld kB\n", rss_kb());

    mprotect(p, SZ, PROT_READ);                        /* PAGEOUT 要求可回收，这里直接演示 */
    madvise(p, SZ, MADV_PAGEOUT);
    printf("after PAGEOUT     : RSS=%ld kB\n", rss_kb());

    munmap(p, SZ);
    return 0;
}