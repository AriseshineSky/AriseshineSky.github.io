/* e05：页表税——稀疏访问 64 GiB 地址空间（第 8 章 §8.6）
 * 每 2 MiB 只触碰一页，用户数据只有 128 MiB，但 VmPTE 也会是 128 MiB：
 * 每触到一个新的 2 MiB 区域，就至少要一张 4 KiB 的 PTE 页。
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

static long field(const char *path, const char *key) {
    char line[256];
    long v = -1;
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    while (fgets(line, sizeof line, f))
        if (!strncmp(line, key, strlen(key)))
            sscanf(line + strlen(key), " %ld", &v);
    fclose(f);
    return v;
}

int main(void) {
    printf("baseline : PageTables=%ld kB  VmPTE=%ld kB\n",
           field("/proc/meminfo", "PageTables:"), field("/proc/self/status", "VmPTE:"));

    const size_t SPAN = 64UL << 30, STEP = 2UL << 20;
    char *p = mmap(NULL, SPAN, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) { perror("mmap"); return 1; }
    madvise(p, SPAN, MADV_NOHUGEPAGE);          /* 排除 THP 干扰，只看 4 KiB 页 */

    long rss0 = field("/proc/self/status", "VmRSS:");
    long pte0 = field("/proc/self/status", "VmPTE:");
    for (size_t i = 0; i < SPAN; i += STEP) p[i] = 1;

    printf("touched  : %zu pages spread over %zu GiB\n", SPAN / STEP, SPAN >> 30);
    printf("          VmRSS %ld -> %ld kB, VmPTE %ld -> %ld kB\n",
           rss0, field("/proc/self/status", "VmRSS:"),
           pte0, field("/proc/self/status", "VmPTE:"));
    printf("system   : PageTables=%ld kB\n", field("/proc/meminfo", "PageTables:"));

    munmap(p, SPAN);
    printf("after munmap: VmPTE=%ld kB PageTables=%ld kB\n",
           field("/proc/self/status", "VmPTE:"), field("/proc/meminfo", "PageTables:"));
    return 0;
}