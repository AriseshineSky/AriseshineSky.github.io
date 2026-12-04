/* e06：THP 把缺页次数压掉三个数量级（第 8 章 §8.4）
 * 同一段 64 MiB 的 memset，开/关 THP 各跑一次，对比 minflt 与 AnonHugePages。
 */
#define _GNU_SOURCE
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

static long minflt(void) {
    static char buf[8192];
    FILE *f = fopen("/proc/self/stat", "r");
    if (!f) return -1;
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    buf[n] = 0;
    fclose(f);

    long v[32] = {0};
    char *p = strrchr(buf, ')');
    int idx = 3;
    for (char *t = strtok(p + 2, " "); t && idx < 32; t = strtok(NULL, " "), idx++)
        v[idx] = atol(t);
    return v[10];
}

static long anon_huge_kb(void) {
    char line[256];
    long v = 0;
    FILE *f = fopen("/proc/self/smaps_rollup", "r");
    if (!f) return -1;
    while (fgets(line, sizeof line, f))
        if (!strncmp(line, "AnonHugePages:", 14))
            sscanf(line + 14, " %ld", &v);
    fclose(f);
    return v;
}

static void run(const char *tag, int nohuge) {
    const size_t SZ = 64UL << 20;
    char *p = mmap(NULL, SZ, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) { perror("mmap"); return; }
    if (nohuge) madvise(p, SZ, MADV_NOHUGEPAGE);

    long f0 = minflt();
    memset(p, 7, SZ);
    printf("%-12s faults=%-6ld AnonHugePages=%ld kB\n", tag, minflt() - f0, anon_huge_kb());
    munmap(p, SZ);
}

int main(void) {
    run("THP on", 0);
    run("NOHUGEPAGE", 1);
    return 0;
}