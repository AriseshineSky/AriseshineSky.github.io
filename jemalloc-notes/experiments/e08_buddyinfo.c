/* e08：抹 4 GiB 前后的 buddy 分布（第 9 章 §9.4）
 * 打印 /proc/buddyinfo 的 11 列（order 0..10 的空闲块数），
 * 观察 THP 分配如何吃掉 order-9，以及 munmap 之后碎片长什么样。
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

static void buddy(const char *tag) {
    char line[512], zone[32];

    printf("== %s ==\n%9s ", tag, "zone");
    for (int i = 0; i < 11; i++) printf("o%-5d", i);
    printf("\n");

    FILE *f = fopen("/proc/buddyinfo", "r");
    if (!f) { perror("/proc/buddyinfo"); return; }
    while (fgets(line, sizeof line, f)) {
        zone[0] = 0;
        if (sscanf(line, "Node %*d, zone %31s", zone) != 1) continue;
        printf("%9s ", zone);
        char *p = strstr(line, zone) + strlen(zone);
        for (int i = 0; i < 11; i++) printf("%-6ld", strtol(p, &p, 10));
        printf("\n");
    }
    fclose(f);
}

int main(void) {
    buddy("baseline");

    const size_t SZ = 4UL << 30;                     /* 4 GiB 匿名映射 */
    char *p = mmap(NULL, SZ, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) { perror("mmap"); return 1; }

    memset(p, 1, SZ);                                /* THP=always 时每次要 2 MiB(order-9) */
    buddy("after touching 4 GiB");

    munmap(p, SZ);
    buddy("after munmap");
    return 0;
}