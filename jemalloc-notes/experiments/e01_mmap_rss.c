/* e01：mmap → touch → memset → MADV_DONTNEED → munmap 的 RSS 曲线（第 8 章 §8.4）
 * 读 /proc/self/status 与 smaps_rollup，观察"虚拟内存先到、物理内存后到"的差别。 */
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

static void snapshot(const char *tag) {
    static const char *status_keys[] = {"VmSize:", "VmRSS:", "VmData:"};
    static const char *rollup_keys[] = {"Rss:", "Pss:", "Anonymous:", "AnonHugePages:"};
    char line[256];

    printf("[%-20s]", tag);

    FILE *f = fopen("/proc/self/status", "r");
    while (f && fgets(line, sizeof line, f))
        for (int i = 0; i < 3; i++)
            if (!strncmp(line, status_keys[i], strlen(status_keys[i])))
                printf(" %s", line + strlen(status_keys[i]));
    if (f) fclose(f);

    f = fopen("/proc/self/smaps_rollup", "r");
    while (f && fgets(line, sizeof line, f))
        for (int i = 0; i < 4; i++)
            if (!strncmp(line, rollup_keys[i], strlen(rollup_keys[i])))
                printf("  %s", line);
    if (f) fclose(f);
}

int main(void) {
    const size_t SZ = 512UL << 20;                  /* 512 MiB */
    snapshot("start");

    char *p = mmap(NULL, SZ, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) { perror("mmap"); return 1; }
    printf("mmap -> %p (%zu MiB)\n", (void *)p, SZ >> 20);
    snapshot("after mmap");

    for (size_t i = 0; i < SZ; i += 4096) p[i] = 1;  /* 每页写 1 字节：每次触碰触发一次缺页 */
    snapshot("after touch");

    memset(p, 2, SZ);                                /* 全写：THP 下不再新增缺页 */
    snapshot("after memset");

    madvise(p, SZ, MADV_DONTNEED);                    /* 立刻丢页，RSS 掉，VmSize 不变 */
    snapshot("after DONTNEED");

    munmap(p, SZ);
    snapshot("after munmap");
    return 0;
}